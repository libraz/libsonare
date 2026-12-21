#include "engine/realtime_engine.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "engine/insert_automation_id.h"
#include "engine/realtime_engine_internal.h"
#include "midi/midi_clip_envelope.h"
#include "midi/ump.h"
#include "rt/scoped_no_denormals.h"
#include "util/exception.h"
#include "util/insertion_sort.h"
#include "util/math_utils.h"
#include "util/numeric_validation.h"

namespace sonare::engine {

namespace {

/// Frames from @p position to the next control-grid line (1 .. period).
int frames_to_control_edge(int64_t position, int period) noexcept {
  const int64_t phase = ((position % period) + period) % period;
  return period - static_cast<int>(phase);
}

#if defined(SONARE_WITH_ARRANGEMENT) || defined(SONARE_WITH_MIXING)
/// out[i] += src[i] over @p frames samples.
void add_into(float* out, const float* src, int frames) noexcept {
  for (int i = 0; i < frames; ++i) out[i] += src[i];
}
#endif

/// Zero-fills @p frames samples.
void zero_fill(float* dst, int frames) noexcept { std::fill(dst, dst + frames, 0.0f); }

}  // namespace

bool RealtimeEngine::try_attach_live_driver(LiveDriver* driver) noexcept {
  if (driver == nullptr) return false;
  LiveDriver* expected = nullptr;
  return live_driver_.compare_exchange_strong(expected, driver, std::memory_order_acq_rel,
                                              std::memory_order_acquire);
}

bool RealtimeEngine::detach_live_driver(LiveDriver* driver) noexcept {
  if (driver == nullptr) return false;
  LiveDriver* expected = driver;
  return live_driver_.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel,
                                              std::memory_order_acquire);
}

void RealtimeEngine::require_quiescent() const {
  if (live_driver() != nullptr) {
    throw SonareParameterRefusal::predicate_with_reason(ErrorCode::InvalidState, "engine",
                                                        "is driven by a live device",
                                                        ErrorReason::EngineDeviceDriven);
  }
}

#if defined(SONARE_WITH_ARRANGEMENT)
RealtimeEngine::MidiInputBinding RealtimeEngine::midi_input_binding() const noexcept {
  return {midi_input_source_.load(std::memory_order_acquire),
          midi_input_destination_id_.load(std::memory_order_relaxed), midi_input_source_owner_};
}

std::vector<midi::CcBinding> RealtimeEngine::midi_cc_bindings() const {
  std::vector<midi::CcBinding> bindings;
  const auto& current = midi_cc_maps_.control_current();
  if (!current) return bindings;
  const size_t count = current->binding_count();
  bindings.reserve(count);
  for (size_t i = 0; i < count; ++i) bindings.push_back(current->binding_at(i));
  return bindings;
}

void RealtimeEngine::start_midi_capture() {
  midi_capture_enabled_.store(false, std::memory_order_release);
  captured_midi_events_.reserve(kCapturedMidiCapacity);
  dropped_midi_events_.store(0, std::memory_order_relaxed);
  stopped_midi_anchor_valid_ = false;
  stopped_midi_anchor_render_frame_ = 0;
  stopped_midi_anchor_sample_ = 0;
  midi_capture_enabled_.store(true, std::memory_order_release);
}

void RealtimeEngine::stop_midi_capture() noexcept {
  midi_capture_enabled_.store(false, std::memory_order_release);
}

size_t RealtimeEngine::drain_captured_midi(CapturedMidiEvent* out, size_t capacity) noexcept {
  if (out == nullptr || capacity == 0 || captured_midi_events_.capacity() == 0) return 0;
  size_t count = 0;
  while (count < capacity && captured_midi_events_.pop(out[count])) ++count;
  return count;
}
#endif

bool RealtimeEngine::is_pushable_midi_ump(const uint32_t* words, size_t count) noexcept {
  if (words == nullptr || count == 0 || count > 4) return false;
  if (count != midi::ump_word_count_for_word0(words[0])) return false;
  const auto type = static_cast<midi::UmpMessageType>((words[0] >> 28) & 0x0Fu);
  return type != midi::UmpMessageType::kData64 && type != midi::UmpMessageType::kData128;
}

void RealtimeEngine::process(float* const* io, int num_channels, int num_frames) noexcept {
  process_impl(io, nullptr, num_channels, num_frames, true);
}

void RealtimeEngine::process_with_monitor(float* const* io, float* const* monitor_out,
                                          int num_channels, int num_frames) noexcept {
  process_impl(io, monitor_out, num_channels, num_frames, false);
}

void RealtimeEngine::advance_without_render(int frames) noexcept {
  control_resume_.valid = false;
#if defined(SONARE_WITH_ARRANGEMENT)
  const transport::TempoMap& tempo_map = *active_tempo_map_;
  int remaining = frames;
  while (remaining > 0) {
    if (transport_.fold_into_loop()) {
      midi_sequencer_.release_clip_playback(midi::DeviceFrame{transport_.render_frame()});
    }
    // MIDI dispatches only up to the loop end, so no clip event sounds past it.
    int chunk = remaining;
    const auto now = transport_.snapshot();
    if (now.playing && now.looping && now.loop_end_ppq > now.loop_start_ppq) {
      const int64_t distance =
          numeric::saturating_sub(tempo_map.ppq_to_sample(now.loop_end_ppq), now.sample_position);
      if (distance > 0 && distance < chunk) chunk = static_cast<int>(distance);
    }
    dispatch_midi_without_render(chunk);
    const bool rolling = transport_.playing();
    const int64_t left_position =
        numeric::saturating_add(transport_.sample_position(), int64_t{chunk});
    transport_.advance(chunk);
    if (rolling && transport_.sample_position() != left_position) {
      midi_sequencer_.release_clip_playback(midi::DeviceFrame{transport_.render_frame()});
    }
    remaining -= chunk;
  }
#else
  transport_.advance(frames);
#endif
}

void RealtimeEngine::process_impl(float* const* io, float* const* monitor_out, int num_channels,
                                  int num_frames, bool fold_monitor_to_main) noexcept {
  rt::ScopedNoDenormals no_denormals;

  const int frames = std::max(num_frames, 0);
  if (max_block_size_ <= 0) {
    silence(io, num_channels, frames);
    silence(monitor_out, num_channels, frames);
    enqueue_error(TelemetryErrorCode::kNotPrepared, 0, 0, static_cast<uint32_t>(frames));
    return;
  }
  if (frames > max_block_size_) {
    const auto state = transport_.snapshot();
    silence(io, num_channels, frames);
    silence(monitor_out, num_channels, frames);
    advance_without_render(frames);
    enqueue_error(TelemetryErrorCode::kMaxBlockExceeded, state.render_frame, state.sample_position,
                  static_cast<uint32_t>(frames));
    return;
  }
  if (num_channels > prepared_channels_) {
    const auto state = transport_.snapshot();
    silence(io, num_channels, frames);
    silence(monitor_out, num_channels, frames);
    advance_without_render(frames);
    enqueue_error(TelemetryErrorCode::kMaxChannelsExceeded, state.render_frame,
                  state.sample_position, static_cast<uint32_t>(num_channels));
    return;
  }

  adopt_tempo_map_snapshot();
  const transport::TempoMap& tempo_map = *active_tempo_map_;
  // A playhead left at or past loop_end (a loop set behind it, a seek or a new
  // tempo map) wraps before anything reads it, not after the first sub-block.
  [[maybe_unused]] const bool wrapped_at_block_start = transport_.fold_into_loop();
  const auto state = transport_.snapshot();
#if defined(SONARE_WITH_ARRANGEMENT)
  const bool capture_midi = midi_capture_enabled_.load(std::memory_order_acquire);
#endif
  clip_page_underrun_reported_this_block_ = false;
#if defined(SONARE_WITH_MIXING)
  meter_tap_.begin_block();
  master_insert_gr_board_.begin_block();
  track_mixer_runtime_.begin_insert_gain_reduction_block();
  // Gate scope capture once for the host block. Automation may split this block
  // into many sub-blocks, but those splits must not accelerate the interval
  // counter or change whether the block is due.
  scope_tap_.begin_block(scope_interval_frames_.load(std::memory_order_relaxed), frames);
#endif
  // Adopt the latest published clip / automation snapshots exactly once at
  // block start. Every per-sub-block read below then sees a stable set, so a
  // control-thread publish can never swap data mid-block.
  clip_player_.acquire_clips();
#if defined(SONARE_WITH_GRAPH)
  // Graph topology and its automation target table share one immutable
  // snapshot, adopted before automation so both remain aligned for this block.
  graph_runtime_.acquire();
#endif
  automation_.acquire_lanes();
#if defined(SONARE_WITH_ARRANGEMENT)
  // Releases a full output refused earlier go out before anything new.
  midi_dispatch_sink_.retry_refused_releases(state.render_frame);
  midi_sequencer_.acquire_midi_clips();
  midi_sequencer_.acquire_midi_fx(midi::DeviceFrame{state.render_frame});
  // Adopt routes after MIDI-FX cleanup (old route) and before any event dispatches this block.
  adopt_midi_destination_routes(state.render_frame);
  midi_cc_maps_.acquire();
  adopt_instrument_controls();
  host::MidiInputSource* midi_input_source = midi_input_source_.load(std::memory_order_acquire);
  const uint64_t source_generation = midi_input_source_generation_.load(std::memory_order_relaxed);
  if (source_generation != adopted_midi_input_source_generation_) {
    // A new input stream never completes a controller gesture the old one began,
    // nor sends the old one's note-offs and pedal releases.
    adopted_midi_input_source_generation_ = source_generation;
    if (const midi::CcMap* cc_map = midi_cc_maps_.current()) cc_map->reset_live_decode();
    if (live_midi_input_origin_ != 0) {
      midi_sequencer_.release_live_origin(live_midi_input_destination_id_, live_midi_input_origin_,
                                          midi::DeviceFrame{state.render_frame});
    }
    live_midi_input_origin_ = 0;
    if (midi_input_source != nullptr) {
      live_midi_input_origin_ = next_midi_input_origin_;
      if (++next_midi_input_origin_ == 0) next_midi_input_origin_ = 1;
    }
  }
  live_midi_input_destination_id_ = midi_input_destination_id_.load(std::memory_order_relaxed);
  live_midi_input_count_ = midi_input_source != nullptr
                               ? midi_input_source->drain_block(live_midi_input_events_.data(),
                                                                live_midi_input_events_.size(),
                                                                state.render_frame, frames)
                               : 0;
  insertion_sort(
      live_midi_input_events_.begin(),
      live_midi_input_events_.begin() + static_cast<std::ptrdiff_t>(live_midi_input_count_),
      [](const midi::MidiEvent& a, const midi::MidiEvent& b) {
        return a.render_frame < b.render_frame;
      });
#endif
  drain_commands(state.render_frame, frames);
  const uint32_t unknown_target_count_before = automation_.unknown_target_count();
  const uint32_t non_rt_rejection_count_before = automation_.non_realtime_safe_rejection_count();

  // Device-framed edges are known up front: queued commands, live input and the
  // control-period cadence. Edges derived from the timeline (loop wrap, clip and
  // punch edges, automation breakpoints, MIDI events) are found span by span from
  // the transport state in effect, so an in-block Play, seek or wrap moves them.
  BoundaryBuildContext boundary_context{};
  boundary_context.block_render_frame = state.render_frame;
  boundary_context.block_timeline_sample = state.sample_position;
  boundary_context.num_frames = frames;
  boundary_splitter_.begin(boundary_context);
  bool command_at_block_start = false;
  for (const rt::Command& command : pending_) {
    const auto sample_time = command.sample_time;
    if (command_belongs_to_block(sample_time, state.render_frame, frames)) {
      boundary_splitter_.add_command(static_cast<int>(sample_time - state.render_frame));
      command_at_block_start = command_at_block_start || sample_time <= state.render_frame;
    }
  }
#if defined(SONARE_WITH_ARRANGEMENT)
  live_midi_input_cursor_ = 0;
  for (size_t i = 0; i < live_midi_input_count_; ++i) {
    const int64_t event_frame = live_midi_input_events_[i].render_frame;
    if (command_belongs_to_block(event_frame, state.render_frame, frames)) {
      boundary_splitter_.add_midi(static_cast<int>(event_frame - state.render_frame));
    }
  }
#endif
  // Control-period edges re-evaluate automation lanes and engine-level smoothers
  // at a bounded cadence. Boundary storage covers every offset of the prepared
  // block (prepare_impl), so the cadence cannot evict command or MIDI edges.
  // The grid is anchored to the timeline while rolling (the device clock when
  // stopped), so how the host splits the stream does not move it.
  if (automation_.lane_count() > 0 || any_smoothed_param_active()) {
    const int64_t grid_base = state.playing ? state.sample_position : state.render_frame;
    for (int offset = frames_to_control_edge(grid_base, kControlPeriod); offset < frames;
         offset += kControlPeriod) {
      boundary_splitter_.add_automation(offset);
    }
  }

  // The first frame on the timeline that changes what the next span renders,
  // capped at @p max_frames: loop end, clip and punch edges, automation breakpoints.
  const auto timeline_span = [&](int max_frames) noexcept {
    if (!transport_.playing()) return max_frames;
    const auto now = transport_.snapshot();
    const int64_t position = now.sample_position;
    int span = max_frames;
    const auto cap = [&](int64_t frame) noexcept {
      const int64_t distance = numeric::saturating_sub(frame, position);
      if (distance > 0 && distance < span) span = static_cast<int>(distance);
    };
    if (now.looping && now.loop_end_ppq > now.loop_start_ppq) {
      cap(tempo_map.ppq_to_sample(now.loop_end_ppq));
    }
    ClipBoundaryList clip_boundaries;
    clip_player_.collect_boundaries(position, span, &clip_boundaries);
    for (size_t i = 0; i < clip_boundaries.size; ++i) {
      cap(numeric::saturating_add(position, static_cast<int64_t>(clip_boundaries.offsets[i])));
    }
    const CaptureSink::PunchState punch = capture_sink_.punch_state_rt();
    if (punch.armed && punch.punch_enabled) {
      const int64_t record_offset = record_offset_samples_.load(std::memory_order_acquire);
      cap(numeric::saturating_add(punch.punch_start_sample, record_offset));
      cap(numeric::saturating_add(punch.punch_end_sample, record_offset));
    }
    if (automation_.lane_count() > 0) {
      automation::AutomationBoundaryList automation_boundaries;
      automation_.collect_boundaries(
          now.ppq_position,
          tempo_map.sample_to_ppq(numeric::saturating_add(position, static_cast<int64_t>(span))),
          &automation_boundaries);
      for (size_t i = 0; i < automation_boundaries.size; ++i) {
        cap(tempo_map.ppq_to_sample(automation_boundaries.ppq[i]));
      }
    }
    return span;
  };

  const uint64_t dropped_frames_before = capture_sink_.dropped_frames();
  const BoundaryList& boundaries = boundary_splitter_.finish();
  clip_player_.begin_page_miss_block();
  size_t next_boundary = 0;
  bool wrapped = wrapped_at_block_start;
  int offset = 0;
  while (offset < frames) {
    while (next_boundary < boundaries.size() && boundaries[next_boundary].offset <= offset) {
      ++next_boundary;
    }
    const int64_t render_frame = transport_.render_frame();
#if defined(SONARE_WITH_ARRANGEMENT)
    // Hang-note safety: clip notes of the iteration a wrap left are released
    // before this frame's commands, so a note-on queued for the wrap frame
    // belongs to the new iteration. Live-input notes are not the loop's to end.
    if (wrapped) {
      publish_instrument_transport();
      midi_sequencer_.release_clip_playback(midi::DeviceFrame{render_frame});
    }
    // Commands of this span must see its transport first.
    publish_instrument_transport();
    if (capture_midi && stopped_midi_anchor_valid_) {
      for (const rt::Command& command : pending_) {
        if (command.sample_time > render_frame) continue;
        if (command.type == rt::CommandType::kTransportPlay ||
            command.type == rt::CommandType::kTransportStop) {
          stopped_midi_anchor_valid_ = false;
          break;
        }
      }
    }
#endif
    apply_due_commands(render_frame);
    int span = next_boundary < boundaries.size() ? boundaries[next_boundary].offset - offset
                                                 : frames - offset;
    span = timeline_span(span);
    // A smoother a command started inside this block has no up-front boundary.
    if (any_smoothed_param_active()) {
      const int64_t grid_position =
          transport_.playing() ? transport_.sample_position() : render_frame;
      span = std::min(span, frames_to_control_edge(grid_position, kControlPeriod));
    }
    // Automation is evaluated at the span start with the transport the commands left. A
    // span that continues a control period the previous block's end cut keeps that period's
    // evaluation point, so the lanes read the same however the host split the stream.
    const auto span_state = transport_.snapshot();
    int eval_offset = 0;
    if (offset == 0 && control_resume_.valid && span_state.playing &&
        span_state.sample_position == control_resume_.position && !command_at_block_start) {
      eval_offset = static_cast<int>(control_resume_.eval_sample - span_state.sample_position);
    }
    control_resume_.valid = false;
    automation_.apply(span_state, eval_offset, span);
    const int64_t eval_sample = span_state.sample_position + eval_offset;
#if defined(SONARE_WITH_ARRANGEMENT)
    publish_instrument_transport();
    const size_t capture_cursor_start = live_midi_input_cursor_;
    span = dispatch_midi_span(render_frame, state.render_frame, span);
    if (capture_midi) {
      for (size_t index = capture_cursor_start; index < live_midi_input_cursor_; ++index) {
        const midi::MidiEvent& event = live_midi_input_events_[index];
        if (event.render_frame < state.render_frame || !midi::is_channel_voice(event.ump)) continue;

        double ppq = 0.0;
        if (span_state.playing) {
          const int64_t event_offset = numeric::saturating_sub(event.render_frame, render_frame);
          const int64_t event_sample =
              numeric::saturating_add(span_state.sample_position, event_offset);
          ppq = active_tempo_map_->sample_to_ppq(event_sample);
        } else {
          if (!stopped_midi_anchor_valid_) {
            stopped_midi_anchor_valid_ = true;
            stopped_midi_anchor_render_frame_ = event.render_frame;
            stopped_midi_anchor_sample_ = span_state.sample_position;
          }
          const int64_t elapsed =
              numeric::saturating_sub(event.render_frame, stopped_midi_anchor_render_frame_);
          const int64_t virtual_sample =
              numeric::saturating_add(stopped_midi_anchor_sample_, elapsed);
          ppq = active_tempo_map_->sample_to_ppq(virtual_sample);
        }

        const CapturedMidiEvent captured{event.ump, ppq};
        if (!captured_midi_events_.push(captured)) {
          dropped_midi_events_.fetch_add(1, std::memory_order_relaxed);
        }
      }
    }
#endif
    // Advance engine-level smoothing ramps by this span and push the
    // interpolated values to their bound parameters at the same cadence.
    tick_smoothed_params(span);
    const bool rolling = transport_.playing();
    const int64_t position = transport_.sample_position();
#if defined(SONARE_WITH_ARRANGEMENT)
    // Clock bytes follow this span's dispatches, so the external queue stays in time order.
    if (rolling) emit_midi_clock_block(position, render_frame, span);
#endif
    process_subblock(io, monitor_out, num_channels, offset, span, fold_monitor_to_main);
    const bool cut_by_block_end =
        rolling && offset + span == frames && timeline_span(span + 1) > span;
    transport_.advance(span);
    // advance() folds a playhead reaching loop_end, which is the wrap.
    const int64_t left_position = numeric::saturating_add(position, int64_t{span});
    wrapped = rolling && transport_.sample_position() != left_position;
    if (wrapped) {
      last_loop_wrap_ = {true, transport_.render_frame(), left_position,
                         transport_.sample_position()};
    } else if (cut_by_block_end && automation_.lane_count() > 0 &&
               left_position - eval_sample < kControlPeriod &&
               frames_to_control_edge(left_position, kControlPeriod) != kControlPeriod) {
      control_resume_ = {true, left_position, eval_sample};
    }
    offset += span;
  }
#if defined(SONARE_WITH_ARRANGEMENT)
  if (wrapped) {
    publish_instrument_transport();
    midi_sequencer_.release_clip_playback(midi::DeviceFrame{transport_.render_frame()});
  }
#else
  (void)wrapped;
#endif
  clip_player_.end_page_miss_block();
#if defined(SONARE_WITH_MIXING)
  meter_tap_.end_block();
  master_insert_gr_board_.end_block();
  track_mixer_runtime_.end_insert_gain_reduction_block();
  scope_tap_.end_block();
#endif

  const auto end_state = transport_.snapshot();
  const uint32_t unknown_target_delta =
      automation_.unknown_target_count() - unknown_target_count_before;
  const uint32_t non_rt_rejection_delta =
      automation_.non_realtime_safe_rejection_count() - non_rt_rejection_count_before;
  if (unknown_target_delta > 0) {
    enqueue_error(TelemetryErrorCode::kUnknownTarget, state.render_frame, state.sample_position,
                  unknown_target_delta);
  }
  if (non_rt_rejection_delta > 0) {
    enqueue_error(TelemetryErrorCode::kNonRealtimeSafeParameter, state.render_frame,
                  state.sample_position, non_rt_rejection_delta);
  }
  // Reports the growth of a monotonic counter since the last block as one error.
  const auto report_counter_delta = [&](TelemetryErrorCode code, uint32_t total,
                                        uint32_t& reported) noexcept {
    if (total == reported) return;
    const uint32_t delta = total - reported;
    reported = total;
    enqueue_error(code, state.render_frame, state.sample_position, delta);
  };
  report_counter_delta(TelemetryErrorCode::kAutomationBindTargetOverflow,
                       automation_.bind_target_overflow_count(),
                       automation_bind_overflow_reported_);
  report_counter_delta(TelemetryErrorCode::kStaleAutomationLanes,
                       automation_.stale_lane_apply_count(), automation_stale_lane_reported_);
  // Base-value table record drops: surface the per-block delta the same
  // way as the other audio-thread counters above. Unconditional, like the
  // table itself.
  report_counter_delta(TelemetryErrorCode::kParameterBaseOverflow, parameter_base_overflow_count_,
                       parameter_base_overflow_reported_);
#if defined(SONARE_WITH_MIXING)
  // Insert-parameter automation that could not claim a smoother slot (master or
  // per-lane/bus table full) is dropped silently in the audio path; surface the
  // per-block delta so the host can see automation targets going unheard.
  report_counter_delta(TelemetryErrorCode::kInsertAutomationOverflow,
                       insert_automation_overflow_count(), insert_automation_overflow_reported_);
#endif
  if (boundaries.overflowed()) {
    enqueue_error(TelemetryErrorCode::kBoundaryOverflow, state.render_frame, state.sample_position,
                  boundaries.dropped_count());
  }
  // The capture status and block telemetry read the same dropped-frame tally.
  const uint64_t dropped_frames_delta = capture_sink_.dropped_frames() - dropped_frames_before;
  if (dropped_frames_delta > 0) {
    enqueue_error(TelemetryErrorCode::kCaptureOverflow, state.render_frame, state.sample_position,
                  static_cast<uint32_t>(dropped_frames_delta));
  }
  const int latency_q8 = graph_latency_samples_q8_.load(std::memory_order_relaxed);
  enqueue_telemetry({TelemetryType::kProcessBlock, TelemetryErrorCode::kNone, state.render_frame,
                     end_state.sample_position,
                     audible_timeline_sample(end_state.sample_position, latency_q8), latency_q8,
                     static_cast<uint32_t>(frames)});
}

#if defined(SONARE_WITH_ARRANGEMENT)
void RealtimeEngine::publish_instrument_transport() noexcept {
  if (instrument_rack_.empty()) return;
  const transport::TransportState state = transport_.snapshot();
  instrument_rack_.for_each([&](uint32_t, midi::MidiInstrument* instrument) noexcept {
    instrument->set_transport(state);
  });
}
#endif

void RealtimeEngine::process_subblock(float* const* io, float* const* monitor_out, int num_channels,
                                      int offset, int num_frames,
                                      bool fold_monitor_to_main) noexcept {
#if !defined(SONARE_WITH_MIXING)
  (void)fold_monitor_to_main;
#endif
  std::array<float*, kMaxAudioChannels> sub_channels{};
  int channels = 0;
  const bool capture_input = capture_source() == CaptureSource::kInput;
#if defined(SONARE_WITH_MIXING)
  // The input track, read once for the block; the lane lookup uses this block's snapshot.
  const uint64_t input_track_state = input_track_.load(std::memory_order_acquire);
  const bool input_track_set = (input_track_state & kInputTrackSet) != 0;
  const bool route_input = track_mixer_runtime_.input_routing_active(input_track_set);
#else
  const bool route_input = false;
#endif
  const int scratch_channels = std::min(
      {std::max(num_channels, 0), prepared_channels_, static_cast<int>(sub_channels.size())});
#if defined(SONARE_WITH_MIXING)
  std::array<float, mixing::kMaxMeterChannels> master_input_peak_db =
      mixing::detail::meter_unmeasured_array();
  float master_gain_reduction_db = 0.0f;
  bool master_gr_published = false;
  MeterTelemetryTap* const meter_tap = meter_taps_enabled_ ? &meter_tap_ : nullptr;
  ScopeTelemetryTap* const scope_tap = meter_taps_enabled_ ? &scope_tap_ : nullptr;
#endif
  if (monitor_out && num_frames > 0 && offset >= 0) {
    for (int ch = 0; ch < scratch_channels; ++ch) {
      if (monitor_out[ch]) {
        zero_fill(monitor_out[ch] + offset, num_frames);
      }
    }
  }
  if (io && num_channels > 0 && num_frames > 0 && offset >= 0) {
    channels = scratch_channels;
    for (int ch = 0; ch < channels; ++ch) {
      sub_channels[static_cast<size_t>(ch)] = io[ch] ? io[ch] + offset : nullptr;
    }
    // The raw input is copied ahead of the dry monitor's gate, for capture and the input track.
    if (capture_input || route_input) {
      for (int ch = 0; ch < channels; ++ch) {
        float* dst = input_capture_channels_[static_cast<size_t>(ch)];
        const float* src = sub_channels[static_cast<size_t>(ch)];
        if (!dst) continue;
        if (src) {
          std::copy(src, src + num_frames, dst);
        } else {
          zero_fill(dst, num_frames);
        }
      }
#if defined(SONARE_WITH_MIXING)
      if (capture_input && meter_tap != nullptr) {
        meter_tap->process_lightweight(input_capture_channels_.data(), channels, num_frames,
                                       transport_.render_frame(), 0xFFFFu);
      }
#endif
    }
    const InputMonitorState monitor = input_monitor_reader_.try_load();
    if (!monitor.enabled || monitor.gain != 1.0f) {
      for (int ch = 0; ch < channels; ++ch) {
        float* channel = sub_channels[static_cast<size_t>(ch)];
        if (!channel) continue;
        if (!monitor.enabled) {
          zero_fill(channel, num_frames);
        } else {
          for (int i = 0; i < num_frames; ++i) {
            channel[i] *= monitor.gain;
          }
        }
      }
    }
#if defined(SONARE_WITH_MIXING)
    // Lane-owned PFL/AFL taps and the legacy raw-strip monitor path share the
    // one prepared monitor bus. Clear it before source/lane rendering so the
    // TrackMixer can accumulate PFL (post-strip) and AFL (post lane fader/gate/
    // pan/scatter) samples without a second per-block buffer or allocation.
    const bool lane_monitor_active = track_mixer_runtime_.monitor_active();
    const bool legacy_monitor_active = monitoring_enabled_.load(std::memory_order_relaxed);
    const bool monitor_active = lane_monitor_active || legacy_monitor_active;
    if (monitor_active) {
      for (int ch = 0; ch < channels; ++ch) {
        zero_fill(monitor_bus_channels_[static_cast<size_t>(ch)], num_frames);
      }
    }
    track_mixer_runtime_.set_monitor_bus(
        lane_monitor_active ? monitor_bus_channels_.data() : nullptr, channels);
#endif
    // Clip audio and sequenced MIDI are both gated on the transport rolling.
    // While stopped, advance() freezes sample_position, so rendering clips
    // would replay the same clip window every block as a sustained buzz.
    const bool transport_rolling = transport_.playing();
#if defined(SONARE_WITH_ARRANGEMENT)
#if defined(SONARE_WITH_MIXING)
    // Block-level bus aggregation. Clip audio and hosted-instrument audio are
    // two contributors to the same buses, so they share ONE begin/finish pair:
    // otherwise each bus insert chain runs twice per block, once over the clip
    // contribution and once over the instrument contribution, and a non-linear
    // insert (compressor, saturation) acts on two partial signals instead of the
    // summed bus. Every strip/lane smoother would also advance twice.
    //
    // The decision has to be made BEFORE the clip pass, and whether the rack
    // actually renders is only known after this block's MIDI dispatch (a live
    // note-on arriving on a stopped transport starts an instrument mid-block).
    // A configured mixer opens every block, even stopped or with an empty rack, so tails advance.
    const bool block_open = track_mixer_runtime_.begin_block(channels, num_frames);
#endif
    if (pdc_total_q8_ > 0) {
      // PDC: direct clips are delayed by total instrument latency; lane clips get a per-lane delay.
      for (int ch = 0; ch < channels; ++ch) {
        if (clip_scratch_channels_[static_cast<size_t>(ch)]) {
          zero_fill(clip_scratch_channels_[static_cast<size_t>(ch)], num_frames);
        }
      }
#if defined(SONARE_WITH_MIXING)
      if (block_open) {
        if (transport_rolling) {
          track_mixer_runtime_.render_clips_into_lanes(
              clip_player_, clip_scratch_channels_.data(), channels, num_frames,
              transport_.sample_position(), clip_scratch_channels_.data());
        } else {
          // A stopped transport does not scan clips, but every opened lane
          // still advances its raw clip delay with zeros so stale clip audio
          // cannot reappear after a stop/resume transition.
          track_mixer_runtime_.drain_clip_pdc_delays(channels, num_frames);
        }
      } else if (transport_rolling && !track_mixer_runtime_.render_clips(
                                          clip_player_, clip_scratch_channels_.data(), channels,
                                          num_frames, transport_.sample_position(), meter_tap,
                                          transport_.render_frame(), scope_tap)) {
        clip_player_.process_at(clip_scratch_channels_.data(), channels, num_frames,
                                transport_.sample_position());
      }
#else
      if (transport_rolling) {
        clip_player_.process_at(clip_scratch_channels_.data(), channels, num_frames,
                                transport_.sample_position());
      }
#endif
      clip_pdc_delay_.process(clip_scratch_channels_.data(), channels, num_frames);
#if defined(SONARE_WITH_MIXING)
      if (block_open) {
        // Stage the PDC-aligned unmatched clips into the mixer's direct bank.
        bool routed_through_lane = false;
        track_mixer_runtime_.mix_source_into_lane(
            0, clip_scratch_channels_.data(), sub_channels.data(), channels, num_frames,
            routed_through_lane, meter_tap, transport_.render_frame(), scope_tap);
      } else
#endif
      {
        for (int ch = 0; ch < channels; ++ch) {
          float* out = sub_channels[static_cast<size_t>(ch)];
          const float* clip = clip_scratch_channels_[static_cast<size_t>(ch)];
          if (!out) continue;
          add_into(out, clip, num_frames);
        }
      }
    } else if (transport_rolling) {
#if defined(SONARE_WITH_MIXING)
      if (block_open) {
        // Aggregated block: accumulate the clip audio into the lanes now; the
        // strips, sends and bus chains run once in finish_block() after the
        // instrument rack has accumulated too.
        track_mixer_runtime_.render_clips_into_lanes(clip_player_, sub_channels.data(), channels,
                                                     num_frames, transport_.sample_position());
      } else if (!track_mixer_runtime_.render_clips(clip_player_, sub_channels.data(), channels,
                                                    num_frames, transport_.sample_position(),
                                                    meter_tap, transport_.render_frame(),
                                                    scope_tap)) {
        clip_player_.process_at(sub_channels.data(), channels, num_frames,
                                transport_.sample_position());
      }
#else
      clip_player_.process_at(sub_channels.data(), channels, num_frames,
                              transport_.sample_position());
#endif
#if defined(SONARE_WITH_MIXING)
    } else if (block_open) {
      // Keep configured lane strips and their tails advancing over a stopped
      // block. The lane buffers are silent because begin_block() cleared them;
      // drain_clip_pdc_delays() also marks each lane for the single finish pass.
      track_mixer_runtime_.drain_clip_pdc_delays(channels, num_frames);
#endif
    }
#else
    if (transport_rolling) {
#if defined(SONARE_WITH_MIXING)
      if (!track_mixer_runtime_.render_clips(clip_player_, sub_channels.data(), channels,
                                             num_frames, transport_.sample_position(), meter_tap,
                                             transport_.render_frame(), scope_tap)) {
        clip_player_.process_at(sub_channels.data(), channels, num_frames,
                                transport_.sample_position());
      }
#else
      clip_player_.process_at(sub_channels.data(), channels, num_frames,
                              transport_.sample_position());
#endif
    }
#endif
#if defined(SONARE_WITH_ARRANGEMENT)
    // Host-instrument audio injection: sum the instrument's render into the
    // SAME source layer as the clip player, AFTER clip playback + MIDI dispatch
    // and BEFORE the metronome / mixing-strip / monitor / graph stages. This is
    // the PINNED clip/source-merge injection point: instrument output therefore
    // flows through channel strips + monitoring + the graph exactly like clip
    // audio, and PDC/latency matches clips. Opt-in: nullptr leaves the chain and
    // the output bit-identical to the no-instrument path. RT-safe: the scratch
    // is sized in prepare(); the audio thread only zero-fills and sums it.
    // Instruments render whenever bound, rolling or not: a release, a held pedal or
    // a reverb tail outlives the last note-off and the transport alike.
    // A swapped-out or cleared instrument's fade tail keeps its destination rendering.
    const bool swap_tails_pending = instrument_swap_tails_.any_pending();
    if (!instrument_rack_.empty() || swap_tails_pending) {
      // A tempo-synced delay / arpeggiator / LFO follows the transport snapshot
      // published above instead of free-running. Each instrument renders into the
      // shared scratch (zero, process) and is summed into the sub-block, so
      // multitrack MIDI routed to distinct destinations mixes here.
#if defined(SONARE_WITH_MIXING)
      // The lane accumulators and buses were cleared once for the whole block
      // (begin_block above, shared with the clip pass when it ran). Each
      // instrument accumulates into its lane/sends via mix_source_into_lane (no
      // bus processing); finish_block runs every strip and bus chain once
      // afterwards. With PDC, raw clips are delayed within those same lane
      // accumulators before instruments join them.
      const bool lane_mix_ready =
          block_open || track_mixer_runtime_.begin_source_mix(channels, num_frames);
      bool any_lane_routed = false;
      std::array<uint32_t, TrackMixerRuntime::kMaxTrackLanes> source_track_ids{};
      const size_t source_track_count = lane_mix_ready
                                            ? track_mixer_runtime_.copy_lane_track_ids(
                                                  source_track_ids.data(), source_track_ids.size())
                                            : 0;
#endif
      // Renders one destination; a null instrument renders only its fade tail.
      const auto render_destination = [&](uint32_t destination_id,
                                          midi::MidiInstrument* instrument) noexcept {
        InstrumentSwapTails::Entry* swap_entry = instrument_swap_tails_.find(destination_id);
        InstrumentSwapTails::Entry* tail =
            swap_tails_pending && swap_entry != nullptr && swap_entry->tail_pending() ? swap_entry
                                                                                      : nullptr;
        // MIDI clip gain/fade, resolved once and applied to every buffer this
        // destination writes in either branch below.
        const std::vector<midi::MidiClipSchedule>* clip_schedule = midi_sequencer_.current_clips();
        const bool has_clip_envelope = clip_schedule != nullptr && !clip_schedule->empty();
        midi::MidiClipEnvelopeBlock envelope_block;
        if (has_clip_envelope) {
          midi::resolve_midi_clip_envelope(*clip_schedule, destination_id,
                                           transport_.sample_position(), num_frames,
                                           &envelope_block);
        }
#if defined(SONARE_WITH_MIXING)
        // Source-aware render is valid only before PDC: a destination has
        // one legacy delay line, while each source needs independent delay
        // history. Latency-bearing instruments keep the established
        // destination path until the source-PDC bank is configured.
        if (lane_mix_ready && pdc_total_q8_ == 0 &&
            (instrument != nullptr || (tail != nullptr && tail->tail_source_aware))) {
          std::array<midi::MidiInstrumentSourceOutput, kMaxInstrumentSourceOutputs> outputs{};
          for (size_t source = 0; source <= source_track_count; ++source) {
            const uint32_t track_id = source == 0 ? 0 : source_track_ids[source - 1];
            outputs[source] = {track_id, midi_instrument_source_channels_[source].data()};
            for (int ch = 0; ch < channels; ++ch) {
              zero_fill(midi_instrument_source_channels_[source][static_cast<size_t>(ch)],
                        num_frames);
            }
          }
          if (instrument == nullptr ||
              instrument->process_source_tracks(outputs.data(), source_track_count + 1, channels,
                                                num_frames)) {
            if (instrument != nullptr) {
              InstrumentSwapTails::mark_rendered(swap_entry, true, channels);
            }
            if (tail != nullptr) {
              if (tail->tail_source_aware) {
                // Each plane joins the output of the same source track; others are dropped.
                for (size_t plane = 0; plane < tail->tail_planes(); ++plane) {
                  for (size_t source = 0; source <= source_track_count; ++source) {
                    if (outputs[source].source_track_id != tail->tail_track_ids[plane]) continue;
                    InstrumentSwapTails::add_plane(*tail, plane, outputs[source].channels, channels,
                                                   num_frames);
                    break;
                  }
                }
                InstrumentSwapTails::advance(*tail, num_frames);
              } else {
                tail->drop_tail();
              }
            }
            if (has_clip_envelope) {
              for (size_t source = 0; source <= source_track_count; ++source) {
                midi::apply_midi_clip_envelope(envelope_block, *clip_schedule, destination_id,
                                               transport_.sample_position(),
                                               outputs[source].channels, channels, num_frames);
              }
            }
            if (instrument_source_render_sink_ != nullptr) {
              for (size_t source = 0; source <= source_track_count; ++source) {
                instrument_source_render_sink_->on_instrument_source_audio(
                    destination_id, outputs[source].source_track_id, outputs[source].channels,
                    channels, num_frames, transport_.sample_position());
              }
              return;
            }
            for (size_t source = 0; source <= source_track_count; ++source) {
              bool routed_through_lane = false;
              if (track_mixer_runtime_.mix_source_into_lane(
                      outputs[source].source_track_id, outputs[source].channels,
                      sub_channels.data(), channels, num_frames, routed_through_lane, meter_tap,
                      transport_.render_frame(), scope_tap)) {
                any_lane_routed = any_lane_routed || routed_through_lane;
                continue;
              }
              for (int ch = 0; ch < channels; ++ch) {
                float* out = sub_channels[static_cast<size_t>(ch)];
                const float* source_audio = outputs[source].channels[static_cast<size_t>(ch)];
                if (!out || !source_audio) continue;
                add_into(out, source_audio, num_frames);
              }
            }
            return;
          }
        }
#endif
        for (int ch = 0; ch < channels; ++ch) {
          zero_fill(midi_instrument_channels_[static_cast<size_t>(ch)], num_frames);
        }
        if (instrument != nullptr) {
          instrument->process(midi_instrument_channels_.data(), channels, num_frames);
          InstrumentSwapTails::mark_rendered(swap_entry, false, channels);
        }
        if (tail != nullptr) {
          if (!tail->tail_source_aware) {
            InstrumentSwapTails::add_plane(*tail, 0, midi_instrument_channels_.data(), channels,
                                           num_frames);
            InstrumentSwapTails::advance(*tail, num_frames);
          } else {
            tail->drop_tail();
          }
        }
        if (has_clip_envelope) {
          midi::apply_midi_clip_envelope(envelope_block, *clip_schedule, destination_id,
                                         transport_.sample_position(),
                                         midi_instrument_channels_.data(), channels, num_frames);
        }
        // PDC: an instrument faster than the project's slowest is delayed by the
        // remainder (total - its own latency) so it stays aligned with the clip
        // bus and the other instruments. The slowest instrument's delay is 0.
        if (pdc_total_q8_ > 0) {
          for (size_t k = 0; k < pdc_instrument_count_; ++k) {
            if (instrument_pdc_dest_[k] == destination_id) {
              instrument_pdc_delays_[k].process(midi_instrument_channels_.data(), channels,
                                                num_frames);
              break;
            }
          }
        }
#if defined(SONARE_WITH_MIXING)
        if (lane_mix_ready) {
          bool routed_through_lane = false;
          if (track_mixer_runtime_.mix_source_into_lane(
                  destination_id, midi_instrument_channels_.data(), sub_channels.data(), channels,
                  num_frames, routed_through_lane, meter_tap, transport_.render_frame(),
                  scope_tap)) {
            any_lane_routed = any_lane_routed || routed_through_lane;
            return;
          }
        }
#endif
        for (int ch = 0; ch < channels; ++ch) {
          float* out = sub_channels[static_cast<size_t>(ch)];
          const float* inst = midi_instrument_channels_[static_cast<size_t>(ch)];
          if (!out) continue;
          add_into(out, inst, num_frames);
        }
      };
      instrument_rack_.for_each(render_destination);
      if (swap_tails_pending) {
        instrument_swap_tails_.for_each_unbound_pending(
            [&](uint32_t destination_id) noexcept { render_destination(destination_id, nullptr); });
      }
#if defined(SONARE_WITH_MIXING)
      if (!block_open && lane_mix_ready && any_lane_routed) {
        // No block pass opened, so the rack-only source mix is closed here.
        track_mixer_runtime_.finish_source_mix(sub_channels.data(), channels, num_frames, meter_tap,
                                               transport_.render_frame(), scope_tap);
      }
#endif
    }
#if defined(SONARE_WITH_MIXING)
    if (block_open && route_input) {
      // Live input joins its lane like an instrument source, rolling or not.
      track_mixer_runtime_.mix_input_into_lanes(
          input_track_set, static_cast<uint32_t>(input_track_state),
          reinterpret_cast<const float* const*>(input_capture_channels_.data()), channels,
          num_frames);
    }
    if (block_open) {
      // Aggregated block: run every lane that received audio through its strip /
      // sends / fader, and every bus chain, exactly once over the summed clip +
      // instrument contributions. Runs outside the rack branch so a block whose
      // rack ended up silent still closes the pass the clips opened.
      track_mixer_runtime_.finish_block(sub_channels.data(), channels, num_frames,
                                        transport_.sample_position(), meter_tap,
                                        transport_.render_frame(), scope_tap);
    }
#endif
#endif
    // A freeze bakes the source layer only; master, monitor, graph and capture stay live.
    if (source_layer_render_) return;
#if defined(SONARE_WITH_MIXING)
    // The input meter reads the master's input, ahead of the master strip.
    if (meter_tap != nullptr) {
      capture_input_peak_db(sub_channels.data(), channels, num_frames, master_input_peak_db);
    }
    // Mixing channel-strip insert stage (fader/pan/width/EQ/inserts) runs
    // sample-accurately at the sub-block's timeline position when enabled.
    if (mixing_enabled_.load(std::memory_order_relaxed)) {
      if (mixing_runtime_.strip() == owned_master_strip_.get()) {
        // Master insert keys the track mixer aligned to the master input this block.
        track_mixer_runtime_.deliver_master_sidechains(owned_master_strip_.get(), num_frames);
        // Nothing reads the owned strip's taps or goniometer, so a block at rest skips it.
        owned_master_strip_->process_at_skipping_rest(sub_channels.data(), channels, num_frames,
                                                      transport_.sample_position());
      } else {
        mixing_runtime_.process_at(sub_channels.data(), channels, num_frames,
                                   transport_.sample_position());
      }
      if (const auto* strip = mixing_runtime_.strip()) {
        master_gain_reduction_db = strip->last_gain_reduction_db();
        master_insert_gr_board_.publish(*strip);
        master_gr_published = true;
      }
    }
    if (!master_gr_published) master_insert_gr_board_.clear();
    // Legacy raw-strip solo/mute + PFL/AFL remains an independent producer of
    // the same monitor bus. Lane-owned monitor modes were accumulated above;
    // neither path is registered in the other, so each source is summed once.
    if (legacy_monitor_active) {
      const size_t strip_count = monitor_runtime_.size();
      for (size_t s = 0; s < strip_count; ++s) {
        monitor_runtime_.process_strip(s, sub_channels.data(), channels, num_frames,
                                       transport_.sample_position(), monitor_bus_channels_.data());
      }
    }
    // process() folds the complete cue bus into the main output because its
    // caller has a single output to carry it. process_with_monitor() and
    // render_offline() leave the program output unchanged; the former copies the
    // cue to monitor_out, the latter discards it. Lane mode itself enables this stage even when the
    // legacy monitoring flag is off.
    if (monitor_active) {
      for (int ch = 0; ch < channels; ++ch) {
        float* out = sub_channels[static_cast<size_t>(ch)];
        const float* monitor = monitor_bus_channels_[static_cast<size_t>(ch)];
        float* cue = monitor_out && monitor_out[ch] ? monitor_out[ch] + offset : nullptr;
        if (cue) {
          std::copy(monitor, monitor + num_frames, cue);
        }
        if (!fold_monitor_to_main || !out || !monitor) continue;
        add_into(out, monitor, num_frames);
      }
    }
#endif
  }
#if defined(SONARE_WITH_GRAPH)
  graph_runtime_.process(io, num_channels, offset, num_frames);
#else
  (void)io;
  (void)offset;
#endif
  if (channels > 0 && num_frames > 0) {
#if defined(SONARE_WITH_MIXING)
    if (meter_tap != nullptr) {
      meter_tap->process(sub_channels.data(), channels, num_frames, transport_.render_frame(),
                         master_input_peak_db.data(), master_gain_reduction_db);
    }
#endif
    const float* const* capture_channels =
        capture_input ? reinterpret_cast<const float* const*>(input_capture_channels_.data())
                      : reinterpret_cast<const float* const*>(sub_channels.data());
    if (!capture_sink_.punch_state_rt().punch_enabled || transport_.playing()) {
      capture_subblock(capture_channels, channels, num_frames);
    }
#if defined(SONARE_WITH_MIXING)
    if (scope_tap != nullptr) {
      scope_tap->append_master_pre_metronome(sub_channels.data(), channels, num_frames,
                                             transport_.render_frame());
    }
#endif
    // The metronome is a monitor/cue signal: render it after master metering,
    // scope capture, graph processing, and output capture so it remains audible
    // to the player without being committed to recorded program audio.
    if (transport_.playing() && !metronome_.process(sub_channels.data(), channels, num_frames,
                                                    transport_.sample_position())) {
      enqueue_error(TelemetryErrorCode::kMetronomeOverflow, transport_.render_frame(),
                    transport_.sample_position(), 1);
    }
  }
}

void RealtimeEngine::capture_subblock(const float* const* channels, int num_channels,
                                      int num_frames) noexcept {
  const int64_t record_offset = record_offset_samples_.load(std::memory_order_acquire);
  const int64_t position = transport_.sample_position();
  int carried = 0;
  // Input arriving within record_offset frames of a wrap was played at the end of the
  // previous pass; the position check drops a wrap a seek or stop has since overtaken.
  const LoopWrap& wrap = last_loop_wrap_;
  if (wrap.valid && record_offset > 0 &&
      record_offset <= numeric::saturating_sub(wrap.left_position, wrap.resumed_position)) {
    const int64_t since = numeric::saturating_sub(transport_.render_frame(), wrap.render_frame);
    if (since >= 0 && since < record_offset &&
        position == numeric::saturating_add(wrap.resumed_position, since)) {
      carried = static_cast<int>(std::min<int64_t>(num_frames, record_offset - since));
      capture_sink_.process(channels, num_channels, carried,
                            wrap.left_position - (record_offset - since));
    }
  }
  if (carried == num_frames) return;
  std::array<const float*, kMaxAudioChannels> rest{};
  const int count = std::min(num_channels, static_cast<int>(rest.size()));
  for (int ch = 0; ch < count; ++ch) {
    rest[static_cast<size_t>(ch)] = channels[ch] ? channels[ch] + carried : nullptr;
  }
  capture_sink_.process(
      rest.data(), count, num_frames - carried,
      numeric::saturating_sub(numeric::saturating_add(position, int64_t{carried}), record_offset));
}

void RealtimeEngine::silence(float* const* io, int num_channels, int num_frames) noexcept {
  if (!io || num_channels <= 0 || num_frames <= 0) return;
  for (int ch = 0; ch < num_channels; ++ch) {
    if (!io[ch]) continue;
    zero_fill(io[ch], num_frames);
  }
}

}  // namespace sonare::engine
