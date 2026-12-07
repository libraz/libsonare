#include "midi/sequencer.h"

#include <algorithm>
#include <cassert>
#include <iterator>
#include <limits>
#include <memory>
#include <utility>

#include "midi/channel_voice_decode.h"
#include "midi/clip_chase.h"
#include "midi/control_value.h"
#include "midi/controller_numbers.h"
#include "midi/ump.h"
#include "util/constants.h"
#include "util/exception.h"
#include "util/numeric_validation.h"

namespace sonare::midi {

using detail::build_chase_index;
using detail::chase_pass;
using detail::chased_event;
using detail::is_reset_key;
using detail::kChaseKindMask;
using detail::kChaseKindReset;
using detail::kChaseKindSystemReset;
using detail::kChasePasses;
using detail::loop_phase;
using detail::reset_covers;
using detail::saturating_clip_end;

namespace {

bool is_channel_mode_reset(const Ump& ump) noexcept {
  if (!is_channel_voice(ump) ||
      ump.status_nibble() != static_cast<uint8_t>(UmpStatus::kControlChange)) {
    return false;
  }
  const uint8_t controller = ump.note_number();
  return controller == cc::kAllSoundOff ||
         (controller >= cc::kAllNotesOff && controller <= cc::kPolyModeOn);
}

bool clip_contains_frame(const MidiClipSchedule& clip, int64_t frame) noexcept {
  return frame >= clip.start_sample && frame < saturating_clip_end(clip);
}

/// Device frame -> the MIDI-FX chain's frame domain: ppq * kMidiFxPpqScale through the
/// clock's tempo map, or the device frame itself without one. While stopped the timeline
/// is extrapolated from the held position, so live input keeps its spacing.
int64_t to_fx_frame(int64_t device, const SequencerClock& clock) noexcept {
  if (clock.tempo_map == nullptr) return device;
  const int64_t timeline = numeric::saturating_add(
      clock.timeline.value, numeric::saturating_sub(device, clock.device.value));
  const double scaled =
      clock.tempo_map->sample_to_ppq(timeline) * static_cast<double>(kMidiFxPpqScale);
  int64_t out = 0;
  return numeric::checked_round_cast(scaled, &out) ? out
         : scaled > 0.0                            ? std::numeric_limits<int64_t>::max()
                                                   : std::numeric_limits<int64_t>::min();
}

/// The inverse of to_fx_frame.
int64_t from_fx_frame(int64_t fx_frame, const SequencerClock& clock) noexcept {
  if (clock.tempo_map == nullptr) return fx_frame;
  const int64_t timeline = clock.tempo_map->ppq_to_sample(static_cast<double>(fx_frame) /
                                                          static_cast<double>(kMidiFxPpqScale));
  return numeric::saturating_add(clock.device.value,
                                 numeric::saturating_sub(timeline, clock.timeline.value));
}

/// First event of @p clip at or after @p frame; clip events are sorted by render_frame.
std::vector<MidiEvent>::const_iterator first_event_at(const MidiClipSchedule& clip,
                                                      int64_t frame) noexcept {
  return std::lower_bound(
      clip.events.begin(), clip.events.end(), frame,
      [](const MidiEvent& event, int64_t value) noexcept { return event.render_frame < value; });
}

/// First event of a looping @p clip that lands at or after @p frame in the iteration
/// starting at @p iter_start.
std::vector<MidiEvent>::const_iterator first_loop_event_at(const MidiClipSchedule& clip,
                                                           int64_t iter_start,
                                                           int64_t frame) noexcept {
  const int64_t local =
      std::clamp<int64_t>(numeric::saturating_sub(frame, iter_start), 0, clip.loop_length_samples);
  return first_event_at(clip, numeric::saturating_add(clip.start_sample, local));
}

}  // namespace

SequencerClock SequencerClock::advanced(int64_t frames) const noexcept {
  SequencerClock next = *this;
  next.device.value = numeric::saturating_add(device.value, frames);
  if (rolling) next.timeline.value = numeric::saturating_add(timeline.value, frames);
  return next;
}

DeviceFrame timeline_to_device(TimelineFrame frame, const SequencerClock& clock) noexcept {
  return DeviceFrame{numeric::saturating_add(
      clock.device.value, numeric::saturating_sub(frame.value, clock.timeline.value))};
}

TimelineFrame device_to_timeline(DeviceFrame frame, const SequencerClock& clock) noexcept {
  if (!clock.rolling) return clock.timeline;
  return TimelineFrame{numeric::saturating_add(
      clock.timeline.value, numeric::saturating_sub(frame.value, clock.device.value))};
}

void MidiSequencer::prepare(double /*sample_rate*/) {
  // Allocated once before any state changes, so a failure leaves the sequencer intact.
  if (runtime_storage_ == nullptr) {
    auto next_storage = std::make_unique<RuntimeStorage>();
    runtime_storage_ = std::move(next_storage);
  }
  reset();
}

void MidiSequencer::reset() noexcept {
  active_count_ = 0;
  pending_fx_count_ = 0;
  pending_fx_live_ = 0;
  if (runtime_storage_ != nullptr) {
    for (DestinationFx& fx : runtime_storage_->midi_fx) {
      fx.chain.reset();
      fx.buffer.clear();
      fx.next_input_ordinal = 0;
    }
  }
  for (RetainedChannelState& state : retained_channels_) state = RetainedChannelState{};
  chase_pending_ = true;
  last_clips_ = nullptr;
  last_midi_fx_snapshot_ = nullptr;
  dispatched_event_count_.store(0, std::memory_order_relaxed);
}

void MidiSequencer::set_midi_clips(std::vector<MidiClipSchedule> clips) {
  // Bring every incoming event into the one group basis before it is published.
  // Ump::group is a cache of word[0] bits 24..27, and the two halves are read by
  // different consumers: routing, active-note tracking and MIDI FX read the
  // cached field, while the bytes that reach a device or an SMF2 file come from
  // word0. A caller that supplies them separately -- which the binding surfaces
  // do, with the group defaulting to 0 while word0 is authored -- can hand over
  // a pair that disagrees, and every consumer downstream would then see a
  // different group for the same message. word0 wins because it is the form that
  // leaves the process. Doing it here rather than in a binding covers every
  // entry point in one place: the C ABI, the WASM wrappers that call the core
  // directly, and the arrangement compiler all publish through this function.
  //
  // This loop is the ENFORCING site for that invariant. The C ABI and the WASM
  // wrapper each derive the group again at their own boundary, but only so their
  // local conversion is self-consistent; removing either leaves the tests green,
  // while removing this one turns them red. Anything relying on the group being
  // normalized is relying on this loop.
  for (MidiClipSchedule& clip : clips) {
    for (MidiEvent& event : clip.events) {
      event.ump.group = ump_group_from_word0(event.ump.words[0]);
    }
  }
  // The schedule walk binary-searches each clip by frame, so an unordered list must not reach it.
  for (MidiClipSchedule& clip : clips) {
    const auto by_frame = [](const MidiEvent& a, const MidiEvent& b) noexcept {
      return a.render_frame < b.render_frame;
    };
    if (!std::is_sorted(clip.events.begin(), clip.events.end(), by_frame)) {
      std::stable_sort(clip.events.begin(), clip.events.end(), by_frame);
    }
  }
  for (MidiClipSchedule& clip : clips) clip.chase_index = build_chase_index(clip);
  MidiSysExPayloadError payload_error = MidiSysExPayloadError::kNone;
  if (!own_sysex_payloads(clips, &payload_error)) {
    throw SonareException(payload_error == MidiSysExPayloadError::kOutOfMemory
                              ? ErrorCode::OutOfMemory
                              : ErrorCode::InvalidParameter,
                          describe(payload_error));
  }
  const size_t count = clips.size();
  auto snapshot = std::make_shared<const std::vector<MidiClipSchedule>>(std::move(clips));
  if (clips_.publish(std::move(snapshot))) {
    clip_count_.store(count, std::memory_order_relaxed);
  }
}

bool MidiSequencer::track_note_on(uint8_t group, uint8_t channel, uint8_t note,
                                  uint32_t destination_id, uint32_t source_track_id, bool from_clip,
                                  uint32_t origin_id) noexcept {
  if (active_count_ >= kMaxActiveNotes) {
    active_note_overflow_count_.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  active_[active_count_] =
      ActiveNote{group, channel, note, destination_id, source_track_id, origin_id, from_clip};
  ++active_count_;
  return true;
}

void MidiSequencer::track_note_off(uint8_t group, uint8_t channel, uint8_t note,
                                   uint32_t destination_id, uint32_t source_track_id,
                                   bool from_clip, uint32_t origin_id) noexcept {
  size_t fallback = kMaxActiveNotes;
  for (size_t i = 0; i < active_count_; ++i) {
    if (active_[i].group == group && active_[i].channel == channel && active_[i].note == note &&
        active_[i].destination_id == destination_id) {
      if (active_[i].source_track_id == source_track_id && active_[i].from_clip == from_clip &&
          active_[i].origin_id == origin_id) {
        // Swap-remove (order of sounding notes is not significant).
        active_[i] = active_[active_count_ - 1];
        --active_count_;
        return;
      }
      // Fallback match only within the same source track; never steal another track's note.
      if (active_[i].source_track_id == source_track_id && fallback == kMaxActiveNotes) {
        fallback = i;
      }
    }
  }
  if (fallback != kMaxActiveNotes) {
    active_[fallback] = active_[active_count_ - 1];
    --active_count_;
  }
}

bool MidiSequencer::retain_channel_state(uint32_t destination_id, uint8_t group, uint8_t channel,
                                         bool from_clip, bool* inserted) noexcept {
  if (inserted != nullptr) *inserted = false;
  for (RetainedChannelState& state : retained_channels_) {
    if (state.active && state.destination_id == destination_id && state.group == group &&
        state.channel == channel) {
      (from_clip ? state.from_clip : state.from_live) = true;
      return true;
    }
  }
  for (RetainedChannelState& state : retained_channels_) {
    if (state.active) continue;
    state.active = true;
    state.destination_id = destination_id;
    state.group = group;
    state.channel = channel;
    state.from_clip = from_clip;
    state.from_live = !from_clip;
    if (inserted != nullptr) *inserted = true;
    return true;
  }
  retained_channel_overflow_count_.fetch_add(1, std::memory_order_relaxed);
  return false;
}

void MidiSequencer::release_retained_channel_state(uint32_t destination_id, uint8_t group,
                                                   uint8_t channel, bool inserted) noexcept {
  if (!inserted) return;
  for (RetainedChannelState& state : retained_channels_) {
    if (!state.active || state.destination_id != destination_id || state.group != group ||
        state.channel != channel) {
      continue;
    }
    state = RetainedChannelState{};
    return;
  }
}

void MidiSequencer::clear_retained_channel_states(bool single_destination,
                                                  uint32_t destination_id) noexcept {
  for (RetainedChannelState& state : retained_channels_) {
    if (!state.active || (single_destination && state.destination_id != destination_id)) continue;
    state = RetainedChannelState{};
  }
}

uint64_t MidiSequencer::take_midi_fx_generation() noexcept {
  const uint64_t generation = next_midi_fx_generation_++;
  if (next_midi_fx_generation_ == 0) next_midi_fx_generation_ = 1;
  return generation;
}

MidiEvent MidiSequencer::note_off_for(const ActiveNote& note, int64_t frame) noexcept {
  MidiEvent off;
  off.render_frame = frame;
  off.ump = make_midi1_note_off(note.group, note.channel, note.note, 0);
  off.source_track_id = note.source_track_id;
  return off;
}

MidiSequencer::DestinationFx* MidiSequencer::find_midi_fx(uint32_t destination_id) noexcept {
  return const_cast<DestinationFx*>(std::as_const(*this).find_midi_fx(destination_id));
}

const MidiSequencer::DestinationFx* MidiSequencer::find_midi_fx(
    uint32_t destination_id) const noexcept {
  if (runtime_storage_ == nullptr) return nullptr;
  for (const DestinationFx& fx : runtime_storage_->midi_fx) {
    if (fx.active && fx.destination_id == destination_id) return &fx;
  }
  return nullptr;
}

bool MidiSequencer::set_midi_fx(uint32_t destination_id, const MidiFxChain& chain) noexcept {
  try {
    auto next = std::make_shared<MidiFxSnapshot>();
    if (const std::shared_ptr<const MidiFxSnapshot>& current =
            midi_fx_snapshots_.control_current()) {
      *next = *current;
    }
    DestinationFxConfig* slot = nullptr;
    for (DestinationFxConfig& candidate : next->destinations) {
      if (candidate.active && candidate.destination_id == destination_id) {
        slot = &candidate;
        break;
      }
    }
    if (slot == nullptr) {
      for (DestinationFxConfig& candidate : next->destinations) {
        if (!candidate.active) {
          slot = &candidate;
          break;
        }
      }
    }
    if (slot == nullptr) return false;
    slot->active = true;
    slot->destination_id = destination_id;
    slot->generation = take_midi_fx_generation();
    slot->transpose = chain.transpose();
    slot->quantize = chain.quantize();
    slot->velocity = chain.velocity_curve();
    slot->chord = chain.chord();
    slot->arpeggiator = chain.arpeggiator();
    slot->humanize = chain.humanize();
    return midi_fx_snapshots_.publish(std::shared_ptr<const MidiFxSnapshot>(std::move(next)));
  } catch (...) {
    return false;
  }
}

bool MidiSequencer::midi_fx_table_full(uint32_t destination_id) const noexcept {
  const std::shared_ptr<const MidiFxSnapshot>& current = midi_fx_snapshots_.control_current();
  if (!current) return false;
  for (const DestinationFxConfig& slot : current->destinations) {
    if (!slot.active || slot.destination_id == destination_id) return false;
  }
  return true;
}

void MidiSequencer::clear_midi_fx(uint32_t destination_id) noexcept {
  try {
    const std::shared_ptr<const MidiFxSnapshot>& current = midi_fx_snapshots_.control_current();
    if (!current) return;
    auto next = std::make_shared<MidiFxSnapshot>(*current);
    for (DestinationFxConfig& slot : next->destinations) {
      if (!slot.active || slot.destination_id != destination_id) continue;
      slot.active = false;
      slot.destination_id = 0;
      slot.generation = take_midi_fx_generation();
      midi_fx_snapshots_.publish(std::shared_ptr<const MidiFxSnapshot>(std::move(next)));
      return;
    }
  } catch (...) {
    // Keep the current published configuration on allocation failure.
  }
}

void MidiSequencer::acquire_midi_fx(DeviceFrame render_frame) noexcept {
  if (runtime_storage_ == nullptr) return;
  midi_fx_snapshots_.acquire();
  const MidiFxSnapshot* snapshot = midi_fx_snapshots_.current();
  if (snapshot == last_midi_fx_snapshot_) return;

  // Flush every live destination whose exact configuration generation is not
  // present in the new snapshot. Unchanged destinations stay in place so their
  // pending note timings and input ordinals survive an unrelated destination
  // edit. This runs on the audio thread, so sink calls are correctly ordered
  // before the replacement becomes visible.
  for (DestinationFx& live : runtime_storage_->midi_fx) {
    if (!live.active) continue;
    bool unchanged = false;
    if (snapshot != nullptr) {
      for (const DestinationFxConfig& config : snapshot->destinations) {
        if (config.active && config.destination_id == live.destination_id &&
            config.generation == live.generation) {
          unchanged = true;
          break;
        }
      }
    }
    if (unchanged) continue;
    all_notes_off_for_destination(live.destination_id, render_frame);
    live.chain.reset();
    live.active = false;
    live.destination_id = 0;
    live.generation = 0;
    live.buffer.clear();
    live.next_input_ordinal = 0;
  }

  if (snapshot != nullptr) {
    for (const DestinationFxConfig& config : snapshot->destinations) {
      if (!config.active) continue;

      DestinationFx* live = nullptr;
      for (DestinationFx& candidate : runtime_storage_->midi_fx) {
        if (candidate.active && candidate.destination_id == config.destination_id &&
            candidate.generation == config.generation) {
          live = &candidate;
          break;
        }
      }
      if (live != nullptr) continue;

      for (DestinationFx& candidate : runtime_storage_->midi_fx) {
        if (!candidate.active) {
          live = &candidate;
          break;
        }
      }
      if (live == nullptr) continue;
      live->active = true;
      live->destination_id = config.destination_id;
      live->generation = config.generation;
      live->chain.set_transpose(config.transpose);
      live->chain.set_quantize(config.quantize);
      live->chain.set_velocity_curve(config.velocity);
      live->chain.set_chord(config.chord);
      live->chain.set_arpeggiator(config.arpeggiator);
      live->chain.set_humanize(config.humanize);
      live->chain.prepare();
      live->buffer.clear();
      live->next_input_ordinal = 0;
    }
  }
  last_midi_fx_snapshot_ = snapshot;
}

void MidiSequencer::dispatch(uint32_t destination_id, const MidiEvent& event) noexcept {
  dispatched_event_count_.fetch_add(1, std::memory_order_relaxed);
  if (sink_ != nullptr) {
    sink_->on_event(destination_id, event);
  }
}

void MidiSequencer::clear_active_notes_for_channel(uint32_t destination_id, uint8_t group,
                                                   uint8_t channel) noexcept {
  size_t i = 0;
  while (i < active_count_) {
    if (active_[i].destination_id != destination_id || active_[i].group != group ||
        active_[i].channel != channel) {
      ++i;
      continue;
    }
    active_[i] = active_[active_count_ - 1];
    --active_count_;
  }
}

void MidiSequencer::clear_note_tracking_for_event(uint32_t destination_id, const MidiEvent& event,
                                                  bool from_clip, uint32_t origin_id) noexcept {
  if (!is_channel_voice(event.ump) || (!event.ump.is_note_on() && !event.ump.is_note_off())) {
    return;
  }
  DestinationFx* fx = find_midi_fx(destination_id);
  if (fx != nullptr) {
    fx->chain.clear_note_tracking(event.ump.group, event.ump.channel(), event.ump.note_number(),
                                  event.source_track_id, from_clip, origin_id);
  }
}

void MidiSequencer::clear_pending_note_tracking_for_event(const PendingFxEvent& pending) noexcept {
  DestinationFx* fx = find_midi_fx(pending.destination_id);
  if (fx != nullptr) {
    MidiEvent shaped = pending.event;
    shaped.render_frame = pending.fx_frame;
    fx->chain.clear_pending_note_tracking(shaped, pending.from_clip, pending.origin_id);
  }
}

template <typename Pred>
void MidiSequencer::cancel_pending_if(Pred&& pred) noexcept {
  if (runtime_storage_ == nullptr) return;
  size_t i = 0;
  while (i < pending_fx_count_) {
    const PendingFxEvent& pending = runtime_storage_->pending_fx[i];
    if (pending.dead || !pred(pending)) {
      ++i;
      continue;
    }
    clear_pending_note_tracking_for_event(pending);
    cancel_pending(i++);
  }
}

void MidiSequencer::clear_pending_note_events_for_channel(uint32_t destination_id, uint8_t group,
                                                          uint8_t channel) noexcept {
  cancel_pending_if([&](const PendingFxEvent& pending) noexcept {
    return pending.destination_id == destination_id && pending.event.ump.group == group &&
           pending.event.ump.channel() == channel && is_channel_voice(pending.event.ump) &&
           (pending.event.ump.is_note_on() || pending.event.ump.is_note_off());
  });
}

void MidiSequencer::retire_channel_mode_reset(uint32_t destination_id, uint8_t group,
                                              uint8_t channel) noexcept {
  clear_active_notes_for_channel(destination_id, group, channel);
  clear_pending_note_events_for_channel(destination_id, group, channel);
  DestinationFx* fx = find_midi_fx(destination_id);
  if (fx != nullptr) fx->chain.clear_note_tracking(group, channel);
  // Keep retained_channels_: a later seek, stop or route change still owes the full reset.
}

void MidiSequencer::dispatch_transformed(uint32_t destination_id, const MidiEvent& event,
                                         bool from_clip, uint32_t origin_id) noexcept {
  const bool channel_voice = is_channel_voice(event.ump);
  const bool semantic_note_off = channel_voice && event.ump.is_note_off();
  bool inserted_channel_state = false;
  if (channel_voice && !semantic_note_off &&
      !retain_channel_state(destination_id, event.ump.group, event.ump.channel(), from_clip,
                            &inserted_channel_state)) {
    // Ledger full: forwarding would leave a channel no later reset can reach.
    return;
  }
  if (event.ump.is_note_on()) {
    if (!track_note_on(event.ump.group, event.ump.channel(), event.ump.note_number(),
                       destination_id, event.source_track_id, from_clip, origin_id)) {
      release_retained_channel_state(destination_id, event.ump.group, event.ump.channel(),
                                     inserted_channel_state);
      return;
    }
  } else if (event.ump.is_note_off()) {
    track_note_off(event.ump.group, event.ump.channel(), event.ump.note_number(), destination_id,
                   event.source_track_id, from_clip, origin_id);
  }
  if (is_channel_mode_reset(event.ump)) {
    retire_channel_mode_reset(destination_id, event.ump.group, event.ump.channel());
  }
  if (channel_voice && !semantic_note_off) {
    note_held_control(destination_id, event.ump, from_clip, origin_id);
  }
  dispatch(destination_id, event);
}

void MidiSequencer::note_held_control(uint32_t destination_id, const Ump& ump, bool from_clip,
                                      uint32_t origin_id) noexcept {
  ChannelVoiceEvent decoded;
  if (!decode_channel_voice(ump, &decoded)) return;
  size_t index = kHeldControlCount;  // Reset All Controllers: every held control back at rest.
  bool held = false;
  if (decoded.kind == ChannelVoiceKind::ControlChange) {
    switch (decoded.note) {
      case cc::kDamperPedal:
        index = kHeldDamper;
        break;
      case cc::kSostenuto:
        index = kHeldSostenuto;
        break;
      case cc::kSoftPedal:
        index = kHeldSoft;
        break;
      case cc::kResetAllControllers:
        break;
      default:
        return;
    }
    held = decoded.value.u7() >= cc::kSwitchOnValue;
  } else if (decoded.kind == ChannelVoiceKind::PitchBend) {
    index = kHeldBend;
    held = decoded.bend.u14() != kBend14Center;
  } else {
    return;
  }
  for (RetainedChannelState& state : retained_channels_) {
    if (!state.active || state.destination_id != destination_id || state.group != ump.group ||
        state.channel != decoded.channel) {
      continue;
    }
    if (index == kHeldControlCount) {
      state.held = {};
    } else {
      state.held[index] = held ? HeldControl{origin_id, from_clip, true} : HeldControl{};
    }
    return;
  }
}

bool MidiSequencer::enqueue_pending(uint32_t destination_id, const MidiEvent& event, bool from_clip,
                                    uint32_t origin_id, int64_t fx_frame) noexcept {
  if (runtime_storage_ == nullptr || pending_fx_live_ >= kMaxPendingFxEvents) {
    midi_fx_pending_overflow_count_.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  if (pending_fx_count_ >= kMaxPendingFxEvents) compact_pending();
  runtime_storage_->pending_fx[pending_fx_count_++] =
      PendingFxEvent{destination_id, event, origin_id, from_clip, fx_frame};
  ++pending_fx_live_;
  return true;
}

bool is_release_message(const Ump& ump) noexcept {
  if (ump.is_note_off()) return true;
  // Both protocols decode to MIDI 2.0 width, so a pedal is up below the widened 64.
  ChannelVoiceEvent decoded;
  if (!decode_channel_voice(ump, &decoded)) return false;
  if (decoded.kind == ChannelVoiceKind::PitchBend) {
    return decoded.bend.raw == Bend32::center().raw;
  }
  if (decoded.kind != ChannelVoiceKind::ControlChange) return false;
  const uint8_t controller = decoded.note;
  return ((controller == cc::kDamperPedal || controller == cc::kSostenuto) &&
          decoded.value.raw < Control32::from7(64).raw) ||
         controller == cc::kAllSoundOff || controller == cc::kResetAllControllers ||
         controller == cc::kAllNotesOff;
}

void ReleaseSet::add(uint8_t route, uint32_t destination_id, const MidiEvent& event) noexcept {
  for (size_t i = 0; i < size_; ++i) {
    const Entry& entry = entries_[i];
    if (entry.route == route && entry.destination_id == destination_id &&
        std::equal(std::begin(event.ump.words), std::end(event.ump.words),
                   std::begin(entry.event.ump.words))) {
      return;
    }
  }
  // The producers' own bounds keep the distinct keys within the capacity.
  assert(size_ < kCapacity);
  if (size_ < kCapacity) entries_[size_++] = Entry{route, destination_id, event};
}

void MidiSequencer::cancel_pending(size_t index) noexcept {
  if (runtime_storage_ == nullptr || index >= pending_fx_count_) return;
  PendingFxEvent& slot = runtime_storage_->pending_fx[index];
  if (slot.dead) return;
  slot.dead = true;
  --pending_fx_live_;
}

void MidiSequencer::compact_pending() noexcept {
  if (runtime_storage_ == nullptr || pending_fx_live_ == pending_fx_count_) return;
  auto* events = runtime_storage_->pending_fx.data();
  size_t kept = 0;
  for (size_t i = 0; i < pending_fx_count_; ++i) {
    if (!events[i].dead) events[kept++] = events[i];
  }
  pending_fx_count_ = kept;
}

void MidiSequencer::clear_pending_for_destination(uint32_t destination_id) noexcept {
  cancel_pending_if([destination_id](const PendingFxEvent& pending) noexcept {
    return pending.destination_id == destination_id;
  });
}

void MidiSequencer::clear_pending_for_clip(uint32_t clip_id) noexcept {
  cancel_pending_if([clip_id](const PendingFxEvent& pending) noexcept {
    return pending.from_clip && pending.origin_id == clip_id;
  });
}

void MidiSequencer::release_notes_for_clip(uint32_t clip_id, DeviceFrame render_frame,
                                           bool clear_pending) noexcept {
  size_t i = 0;
  while (i < active_count_) {
    if (!active_[i].from_clip || active_[i].origin_id != clip_id) {
      ++i;
      continue;
    }
    const ActiveNote note = active_[i];
    const MidiEvent off = note_off_for(note, render_frame.value);
    clear_note_tracking_for_event(note.destination_id, off, note.from_clip, note.origin_id);
    active_[i] = active_[active_count_ - 1];
    --active_count_;
    dispatch(note.destination_id, off);
  }
  if (clear_pending) {
    clear_pending_for_clip(clip_id);
  }
}

void MidiSequencer::release_notes_for_absent_clips(const std::vector<MidiClipSchedule>* clips,
                                                   const SequencerClock& clock) noexcept {
  const auto present = [clips](uint32_t clip_id, uint32_t destination_id, uint32_t source_track_id,
                               int64_t frame) noexcept -> bool {
    if (clips == nullptr) return false;
    for (const MidiClipSchedule& c : *clips) {
      if (c.id == clip_id && c.destination_id == destination_id && c.track_id == source_track_id &&
          clip_contains_frame(c, frame)) {
        return true;
      }
    }
    return false;
  };
  size_t i = 0;
  while (i < active_count_) {
    if (!active_[i].from_clip || present(active_[i].origin_id, active_[i].destination_id,
                                         active_[i].source_track_id, clock.timeline.value)) {
      ++i;
      continue;
    }
    const ActiveNote note = active_[i];
    const MidiEvent off = note_off_for(note, clock.device.value);
    clear_note_tracking_for_event(note.destination_id, off, note.from_clip, note.origin_id);
    active_[i] = active_[active_count_ - 1];
    --active_count_;
    dispatch(note.destination_id, off);
  }
  cancel_pending_if([&](const PendingFxEvent& pending) noexcept {
    return pending.from_clip &&
           !present(pending.origin_id, pending.destination_id, pending.event.source_track_id,
                    device_to_timeline(DeviceFrame{pending.event.render_frame}, clock).value);
  });
}

void MidiSequencer::process_event(uint32_t destination_id, const MidiEvent& event, bool from_clip,
                                  uint32_t origin_id) noexcept {
  // SysEx bypasses MIDI FX: its borrowed views are valid for this dispatch only.
  if (is_sysex_event(event)) {
    dispatch_transformed(destination_id, event, from_clip, origin_id);
    return;
  }
  DestinationFx* fx = find_midi_fx(destination_id);
  if (fx == nullptr) {
    dispatch_transformed(destination_id, event, from_clip, origin_id);
    return;
  }
  // The quantize grid is musical: its line 0 is timeline zero, which is ppq 0 in the
  // PPQ-scaled domain and the device frame of timeline zero otherwise.
  MidiEvent input = event;
  input.render_frame = to_fx_frame(event.render_frame, clock_);
  const int64_t grid_origin =
      clock_.tempo_map != nullptr ? 0 : timeline_to_device(TimelineFrame{0}, clock_).value;
  fx->chain.process_chunk(&input, 1, fx->next_input_ordinal++, &fx->buffer, from_clip, origin_id,
                          grid_origin);
  for (size_t i = 0; i < fx->buffer.size; ++i) {
    const int64_t fx_frame = fx->buffer.events[i].render_frame;
    MidiEvent transformed = fx->buffer.events[i];
    // An event the chain left in place keeps its exact frame rather than a round trip.
    transformed.render_frame =
        fx_frame == input.render_frame ? event.render_frame : from_fx_frame(fx_frame, clock_);
    // Generated future events rejoin the chronological merge through pending_fx, so an
    // arpeggiator step cannot leapfrog an earlier event from another clip.
    if (transformed.render_frame > event.render_frame) {
      if (enqueue_pending(destination_id, transformed, from_clip, origin_id, fx_frame)) continue;
      // With the pending list full, a note-off releases its note now rather than never,
      // and a still-pending note-on it would have ended is withdrawn so it cannot hang.
      if (!transformed.ump.is_note_off()) continue;
      cancel_pending_if([&](const PendingFxEvent& pending) noexcept {
        return pending.destination_id == destination_id && pending.event.ump.is_note_on() &&
               pending.event.ump.group == transformed.ump.group &&
               pending.event.ump.channel() == transformed.ump.channel() &&
               pending.event.ump.note_number() == transformed.ump.note_number();
      });
      MidiEvent release = transformed;
      release.render_frame = event.render_frame;
      dispatch_transformed(destination_id, release, from_clip, origin_id);
      continue;
    }
    dispatch_transformed(destination_id, transformed, from_clip, origin_id);
  }
}

template <typename Visitor>
void MidiSequencer::visit_scheduled(const std::vector<MidiClipSchedule>& clips, int64_t from,
                                    int64_t last, Visitor&& visitor) const noexcept {
  for (const MidiClipSchedule& clip : clips) {
    // Nothing is due from a clip that starts later and holds no event placed before its start.
    if (clip.start_sample > last &&
        (clip.events.empty() || clip.events.front().render_frame > last)) {
      continue;
    }
    if (clip.loop_mode == MidiLoopMode::kLoop && clip.loop_length_samples > 0) {
      const int64_t loop_len = clip.loop_length_samples;
      const bool finite = clip.length_samples > 0;
      const int64_t clip_end_frame =
          finite ? saturating_clip_end(clip) : std::numeric_limits<int64_t>::max();
      // Events play strictly before the clip end; the end itself is a release.
      const int64_t scan_start = std::max(from, clip.start_sample);
      const int64_t scan_last = std::min(last, clip_end_frame - 1);
      if (scan_start <= scan_last) {
        for (int64_t iter_start = scan_start - loop_phase(clip, scan_start);
             iter_start <= scan_last; iter_start = numeric::saturating_add(iter_start, loop_len)) {
          // An iteration start past the clip start is also the previous iteration's end.
          if (iter_start > clip.start_sample && iter_start >= from) {
            visitor(clip, nullptr, iter_start, false);
          }
          const auto events_end = clip.events.end();
          for (auto it = first_loop_event_at(clip, iter_start, from); it != events_end; ++it) {
            const MidiEvent& event = *it;
            const int64_t local = numeric::saturating_sub(event.render_frame, clip.start_sample);
            if (local < 0) continue;
            if (local >= loop_len) break;
            const int64_t frame = numeric::saturating_add(iter_start, local);
            if (frame < from) continue;
            if (frame > scan_last) break;
            visitor(clip, &event, frame, false);
          }
        }
      }
      if (finite && clip_end_frame >= from && clip_end_frame <= last) {
        visitor(clip, nullptr, clip_end_frame, true);
      }
      continue;
    }

    const bool finite_one_shot =
        clip.loop_mode == MidiLoopMode::kOneShot && clip.length_samples > 0;
    const int64_t clip_end_frame = saturating_clip_end(clip);
    if (finite_one_shot && clip_end_frame < from) continue;
    // A loop compiled out into events still releases at each repeat, ahead of its events.
    for (auto it = std::lower_bound(clip.loop_iteration_starts.begin(),
                                    clip.loop_iteration_starts.end(), from);
         it != clip.loop_iteration_starts.end() && *it <= last && *it < clip_end_frame; ++it) {
      visitor(clip, nullptr, *it, false);
    }
    const auto events_end = clip.events.end();
    for (auto it = first_event_at(clip, from); it != events_end; ++it) {
      const MidiEvent& event = *it;
      if (event.render_frame > last) break;
      if (finite_one_shot && event.render_frame >= clip_end_frame) break;
      visitor(clip, &event, event.render_frame, false);
    }
    if (finite_one_shot && clip_end_frame <= last) {
      visitor(clip, nullptr, clip_end_frame, true);
    }
  }
}

void MidiSequencer::dispatch_due(const SequencerClock& clock) noexcept {
  clock_ = clock;
  const std::vector<MidiClipSchedule>* clips = clips_.current();
  if (clips != last_clips_) {
    // The published clip set changed (a live mute, clip delete, or edit
    // recompiled and republished). Release notes still sounding from clips that
    // are no longer present -- and drop their pending FX events -- so a muted or
    // deleted MIDI clip does not hang a note. Idempotent when nothing was removed.
    release_notes_for_absent_clips(clips, clock);
    last_clips_ = clips;
  }
  const int64_t now = clock.device.value;

  // Pending output due at @p frame (clamped up to now) at one rank, in insertion order.
  auto dispatch_pending_at_rank = [&](int64_t frame, int rank) noexcept {
    if (runtime_storage_ == nullptr) return;
    size_t i = 0;
    while (i < pending_fx_count_) {
      const PendingFxEvent& slot = runtime_storage_->pending_fx[i];
      if (slot.dead || std::max(slot.event.render_frame, now) != frame ||
          same_time_rank(slot.event.ump) != rank) {
        ++i;
        continue;
      }
      const PendingFxEvent pending = slot;
      // Retire before dispatch, since a channel-mode reset may clear other pending slots.
      cancel_pending(i++);
      MidiEvent event = pending.event;
      event.render_frame = std::max(event.render_frame, now);
      dispatch_transformed(pending.destination_id, event, pending.from_clip, pending.origin_id);
    }
  };

  // Overdue pending output first, oldest frame first, each frame by rank.
  if (runtime_storage_ != nullptr) {
    for (;;) {
      int64_t earliest = now;
      for (size_t i = 0; i < pending_fx_count_; ++i) {
        if (runtime_storage_->pending_fx[i].dead) continue;
        earliest = std::min(earliest, runtime_storage_->pending_fx[i].event.render_frame);
      }
      if (earliest == now) break;
      for (int rank = 0; rank <= kMaxSameTimeRank; ++rank) {
        size_t i = 0;
        while (i < pending_fx_count_) {
          const PendingFxEvent& slot = runtime_storage_->pending_fx[i];
          if (slot.dead || slot.event.render_frame != earliest ||
              same_time_rank(slot.event.ump) != rank) {
            ++i;
            continue;
          }
          const PendingFxEvent pending = slot;
          cancel_pending(i++);
          MidiEvent event = pending.event;
          event.render_frame = now;
          dispatch_transformed(pending.destination_id, event, pending.from_clip, pending.origin_id);
        }
      }
    }
  }

  if (clock.rolling && chase_pending_) {
    chase_pending_ = false;
    if (clips != nullptr) chase_clip_state(*clips, clock);
  }

  // After any prelude, pending output and clip events merge by same_time_rank.
  const int64_t timeline = clock.timeline.value;
  constexpr int kPreludeRank = -1;
  const bool has_prelude =
      timeline == 0 && clock.rolling && clips != nullptr &&
      std::any_of(clips->begin(), clips->end(),
                  [](const MidiClipSchedule& clip) { return clip.frame_zero_prelude; });
  for (int rank = has_prelude ? kPreludeRank : 0; rank <= kMaxSameTimeRank; ++rank) {
    dispatch_pending_at_rank(now, rank);
    if (!clock.rolling || clips == nullptr) continue;
    visit_scheduled(
        *clips, timeline, timeline,
        [&](const MidiClipSchedule& clip, const MidiEvent* event, int64_t frame,
            bool clear_pending) noexcept {
          int scheduled_rank = 0;
          if (event != nullptr) {
            scheduled_rank =
                has_prelude && clip.frame_zero_prelude ? kPreludeRank : same_time_rank(event->ump);
          }
          if (scheduled_rank != rank) return;
          if (event == nullptr) {
            release_notes_for_clip(clip.id, clock.device, clear_pending);
            return;
          }
          MidiEvent scheduled = *event;
          // The one timeline-to-device conversion a clip event goes through.
          scheduled.render_frame = timeline_to_device(TimelineFrame{frame}, clock).value;
          scheduled.source_track_id = clip.track_id;
          process_event(clip.destination_id, scheduled, /*from_clip=*/true, clip.id);
        });
  }
  compact_pending();
}

int MidiSequencer::frames_until_next_event(const SequencerClock& clock,
                                           int max_frames) const noexcept {
  if (max_frames <= 0) return 0;
  int64_t next = max_frames;
  if (runtime_storage_ != nullptr) {
    for (size_t i = 0; i < pending_fx_count_; ++i) {
      if (runtime_storage_->pending_fx[i].dead) continue;
      const int64_t distance = numeric::saturating_sub(
          runtime_storage_->pending_fx[i].event.render_frame, clock.device.value);
      if (distance >= 1 && distance < next) next = distance;
    }
  }
  const std::vector<MidiClipSchedule>* clips = clips_.current();
  const int64_t timeline = clock.timeline.value;
  if (clock.rolling && clips != nullptr && timeline < std::numeric_limits<int64_t>::max()) {
    visit_scheduled(*clips, timeline + 1, numeric::saturating_add(timeline, next - 1),
                    [&](const MidiClipSchedule&, const MidiEvent*, int64_t frame, bool) noexcept {
                      next = std::min(next, frame - timeline);
                    });
  }
  return static_cast<int>(next);
}

void MidiSequencer::process_block(const SequencerClock& clock, int num_frames) noexcept {
  SequencerClock span_clock = clock;
  int remaining = num_frames;
  while (remaining > 0) {
    dispatch_due(span_clock);
    const int span = frames_until_next_event(span_clock, remaining);
    span_clock = span_clock.advanced(span);
    remaining -= span;
  }
}

void MidiSequencer::chase_clip_state(const std::vector<MidiClipSchedule>& clips,
                                     const SequencerClock& clock) noexcept {
  if (runtime_storage_ == nullptr) return;
  auto& table = runtime_storage_->chased;
  auto& order = runtime_storage_->chased_order;
  size_t found = 0;
  bool overflowed = false;
  constexpr size_t kMask = kMaxChasedStates - 1;
  static_assert((kMaxChasedStates & kMask) == 0, "kMaxChasedStates must be a power of two");
  const auto home_slot = [](uint32_t destination_id, uint32_t key) noexcept -> size_t {
    return (key * 2654435761u ^ destination_id * 40503u) & kMask;
  };
  for (const MidiClipSchedule& clip : clips) {
    if (clip.chase_index == nullptr) continue;
    const MidiClipChaseIndex& index = *clip.chase_index;
    for (const MidiClipChaseIndex::Run& run : index.runs) {
      int64_t frame = 0;
      const MidiEvent* event =
          chased_event(clip, index.event_indices.data() + run.begin,
                       index.event_indices.data() + run.end, clock.timeline.value, &frame);
      if (event == nullptr) continue;
      size_t slot = home_slot(clip.destination_id, run.key);
      while (table[slot].event != nullptr &&
             (table[slot].destination_id != clip.destination_id || table[slot].key != run.key)) {
        slot = (slot + 1) & kMask;
        if (found == kMaxChasedStates) break;
      }
      ChasedState& state = table[slot];
      if (state.event == nullptr) {
        if (found == kMaxChasedStates) {
          overflowed = true;
          continue;
        }
        order[found++] = static_cast<uint16_t>(slot);
      } else if (state.destination_id != clip.destination_id || state.key != run.key) {
        overflowed = true;
        continue;
      } else if (frame < state.frame) {
        continue;  // A later clip at the same frame wins, as it would dispatch last.
      }
      state = ChasedState{clip.destination_id, run.key, clip.id, clip.track_id, frame, event};
    }
  }
  if (overflowed) chase_overflow_count_.fetch_add(1, std::memory_order_relaxed);
  // The newest reset of one (destination, key) the chase found, or nullptr.
  const auto reset_of = [&](uint32_t destination_id, uint32_t key) noexcept -> const ChasedState* {
    size_t slot = home_slot(destination_id, key);
    for (size_t probes = 0; probes < kMaxChasedStates && table[slot].event != nullptr; ++probes) {
      if (table[slot].destination_id == destination_id && table[slot].key == key) {
        return &table[slot];
      }
      slot = (slot + 1) & kMask;
    }
    return nullptr;
  };
  // A state set before a reset covering it is not what continuous playback holds.
  const auto superseded = [&](const ChasedState& state) noexcept {
    if (!reset_covers(state.key)) return false;
    const uint32_t channel_reset = (state.key & ~kChaseKindMask) | kChaseKindReset;
    for (const uint32_t reset_key : {channel_reset, kChaseKindSystemReset}) {
      const ChasedState* reset = reset_of(state.destination_id, reset_key);
      if (reset != nullptr && reset->frame > state.frame) return true;
    }
    return false;
  };
  for (int pass = 0; pass < kChasePasses; ++pass) {
    for (size_t i = 0; i < found; ++i) {
      const ChasedState& state = table[order[i]];
      if (is_reset_key(state.key) || chase_pass(state.key) != pass) continue;
      if (superseded(state)) continue;
      MidiEvent event = *state.event;
      event.render_frame = clock.device.value;
      event.source_track_id = state.track_id;
      dispatch_transformed(state.destination_id, event, /*from_clip=*/true, state.clip_id);
    }
  }
  for (size_t i = 0; i < found; ++i) table[order[i]] = ChasedState{};
}

void MidiSequencer::emit_controller_reset(uint32_t destination_id, uint8_t group, uint8_t channel,
                                          DeviceFrame render_frame) noexcept {
  // Standard MIDI reset on a playback discontinuity: damper off, reset all
  // controllers, all notes off, plus a pitch-bend recenter. Dispatched raw (not through MIDI FX) at
  // render_frame.
  MidiEvent ev;
  ev.render_frame = render_frame.value;
  ev.ump = make_midi1_control_change(group, channel, cc::kDamperPedal, 0);
  dispatch(destination_id, ev);
  ev.ump = make_midi1_control_change(group, channel, cc::kResetAllControllers, 0);
  dispatch(destination_id, ev);
  ev.ump = make_midi1_control_change(group, channel, cc::kAllNotesOff, 0);
  dispatch(destination_id, ev);
  ev.ump = make_midi1_pitch_bend(group, channel, kBend14Center);
  dispatch(destination_id, ev);
}

void MidiSequencer::emit_active_controller_resets(bool single_destination, uint32_t destination_id,
                                                  DeviceFrame render_frame) noexcept {
  // The retained table outlives note-offs, so it covers sounding and released channels alike.
  for (const RetainedChannelState& state : retained_channels_) {
    if (!state.active || (single_destination && state.destination_id != destination_id)) {
      continue;
    }
    emit_controller_reset(state.destination_id, state.group, state.channel, render_frame);
  }
}

void MidiSequencer::all_notes_off(DeviceFrame render_frame) noexcept {
  // Emit a note-off for every sounding note, then clear the table. Iterate a
  // snapshot of the count because dispatch() does not mutate active_, and we
  // clear at the end; no allocation.
  for (size_t i = 0; i < active_count_; ++i) {
    const ActiveNote& note = active_[i];
    const MidiEvent off = note_off_for(note, render_frame.value);
    dispatch(note.destination_id, off);
  }
  // Controller reset AFTER the note-offs (so a note under a held damper is first
  // told to stop, then the damper is lifted). Table is still intact here.
  emit_active_controller_resets(/*single_destination=*/false, 0, render_frame);
  active_count_ = 0;
  drop_clip_pending();
  if (runtime_storage_ != nullptr) {
    for (DestinationFx& fx : runtime_storage_->midi_fx) {
      if (fx.active) fx.chain.clear_note_tracking();
    }
  }
  clear_retained_channel_states(/*single_destination=*/false, 0);
  chase_pending_ = true;
}

void MidiSequencer::release_clip_playback(DeviceFrame render_frame) noexcept {
  // Swap-remove, re-checking the same slot after a swap; same order as all_notes_off().
  size_t i = 0;
  while (i < active_count_) {
    if (!active_[i].from_clip) {
      ++i;
      continue;
    }
    const ActiveNote note = active_[i];
    const MidiEvent off = note_off_for(note, render_frame.value);
    active_[i] = active_[active_count_ - 1];
    --active_count_;
    dispatch(note.destination_id, off);
  }
  for (RetainedChannelState& state : retained_channels_) {
    if (!state.active || !state.from_clip || state.from_live) continue;
    emit_controller_reset(state.destination_id, state.group, state.channel, render_frame);
    state = RetainedChannelState{};
  }
  drop_clip_pending();
  if (runtime_storage_ != nullptr) {
    for (DestinationFx& fx : runtime_storage_->midi_fx) {
      if (fx.active) fx.chain.clear_clip_note_tracking();
    }
  }
  chase_pending_ = true;
}

void MidiSequencer::drop_clip_pending() noexcept {
  if (runtime_storage_ == nullptr) return;
  size_t kept = 0;
  for (size_t i = 0; i < pending_fx_count_; ++i) {
    if (!runtime_storage_->pending_fx[i].dead && !runtime_storage_->pending_fx[i].from_clip) {
      runtime_storage_->pending_fx[kept++] = runtime_storage_->pending_fx[i];
    }
  }
  pending_fx_count_ = kept;
  pending_fx_live_ = kept;
}

void MidiSequencer::all_notes_off_for_destination(uint32_t destination_id,
                                                  DeviceFrame render_frame) noexcept {
  // Release only the notes sounding on `destination_id` (hang-note safety when a
  // single instrument is swapped or cleared on its destination, leaving notes on
  // other destinations untouched). Swap-remove keeps the table compact; iterate
  // by index and re-check the same slot after a swap. No allocation.
  size_t i = 0;
  while (i < active_count_) {
    if (active_[i].destination_id != destination_id) {
      ++i;
      continue;
    }
    const ActiveNote note = active_[i];
    const MidiEvent off = note_off_for(note, render_frame.value);
    // Drop the entry first so dispatch (and any re-entrant query) sees a
    // consistent table, then emit the note-off.
    active_[i] = active_[active_count_ - 1];
    --active_count_;
    dispatch(destination_id, off);
  }
  // Controller reset after the note-offs, in the same order as all_notes_off().
  emit_active_controller_resets(/*single_destination=*/true, destination_id, render_frame);
  clear_pending_for_destination(destination_id);
  if (DestinationFx* fx = find_midi_fx(destination_id); fx != nullptr) {
    fx->chain.clear_note_tracking();
  }
  clear_retained_channel_states(/*single_destination=*/true, destination_id);
}

void MidiSequencer::inject_event(uint32_t destination_id, DeviceFrame render_frame, const Ump& ump,
                                 uint32_t origin_id) noexcept {
  // Mirror the clip path's active-note bookkeeping so a live note-on/off keeps
  // the hang-note table consistent, then dispatch at the requested render frame.
  MidiEvent event;
  event.render_frame = render_frame.value;
  event.ump = ump;
  process_event(destination_id, event, /*from_clip=*/false, origin_id);
}

void MidiSequencer::release_live_origin(uint32_t destination_id, uint32_t origin_id,
                                        DeviceFrame render_frame) noexcept {
  assert(origin_id != 0);
  const auto held_by_origin = [origin_id](bool from_clip, uint32_t id) noexcept {
    return !from_clip && id == origin_id;
  };
  size_t i = 0;
  while (i < active_count_) {
    const ActiveNote& candidate = active_[i];
    if (candidate.destination_id != destination_id ||
        !held_by_origin(candidate.from_clip, candidate.origin_id)) {
      ++i;
      continue;
    }
    const ActiveNote note = candidate;
    const MidiEvent off = note_off_for(note, render_frame.value);
    clear_note_tracking_for_event(destination_id, off, note.from_clip, note.origin_id);
    active_[i] = active_[active_count_ - 1];
    --active_count_;
    dispatch(destination_id, off);
  }
  cancel_pending_if([&](const PendingFxEvent& pending) noexcept {
    return pending.destination_id == destination_id &&
           held_by_origin(pending.from_clip, pending.origin_id);
  });
  constexpr std::array<uint8_t, kHeldControlCount - 1> kHeldControllers = {
      cc::kDamperPedal, cc::kSostenuto, cc::kSoftPedal};
  for (RetainedChannelState& state : retained_channels_) {
    if (!state.active || state.destination_id != destination_id) continue;
    for (size_t index = 0; index < kHeldControlCount; ++index) {
      HeldControl& control = state.held[index];
      if (!control.held || !held_by_origin(control.from_clip, control.origin_id)) continue;
      control = HeldControl{};
      MidiEvent rest;
      rest.render_frame = render_frame.value;
      rest.ump =
          index == kHeldBend
              ? make_midi1_pitch_bend(state.group, state.channel, kBend14Center)
              : make_midi1_control_change(state.group, state.channel, kHeldControllers[index], 0);
      dispatch(destination_id, rest);
    }
  }
}

void MidiSequencer::inject_event(uint32_t destination_id, DeviceFrame render_frame, const Ump& ump,
                                 const uint8_t* sysex_payload, size_t sysex_payload_size,
                                 const PreparedMidiSysEx* prepared_sysex) noexcept {
  MidiEvent event;
  event.render_frame = render_frame.value;
  event.ump = ump;
  event.sysex_payload = sysex_payload;
  event.sysex_payload_size = sysex_payload_size;
  event.prepared_sysex = prepared_sysex;
  process_event(destination_id, event, /*from_clip=*/false, 0);
}

}  // namespace sonare::midi
