#pragma once

/// @file midi_clip.h
/// @brief PPQ-timed MIDI clip (control-thread) + the RT-facing MidiClipSchedule
///        compiled from it.
///
/// Layering: this header depends ONLY on midi/ump, midi/midi_event and
/// transport/. It does NOT depend on arrangement/ or engine/ (those depend on
/// midi, never the reverse), so it can be linked into sonare_engine without a
/// dependency cycle.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "core/fade_curve.h"
#include "midi/midi_event.h"
#include "midi/ump.h"
#include "transport/tempo_map.h"

namespace sonare::midi {

/// One MIDI event positioned in musical time (PPQ, quarter-note units, matching
/// transport::TempoMap). Control-thread value data.
struct MidiClipEvent {
  /// Position within the clip's source timeline (PPQ, quarter notes).
  double ppq = 0.0;
  Ump ump{};
  /// Optional control-thread-resolved payload view for SysEx-handle UMPs.
  const uint8_t* sysex_payload = nullptr;
  size_t sysex_payload_size = 0;

  bool operator==(const MidiClipEvent& o) const noexcept {
    return ppq == o.ppq && ump == o.ump && sysex_payload == o.sysex_payload &&
           sysex_payload_size == o.sysex_payload_size;
  }
};

/// Result of validating a clip's note pairing.
struct NotePairValidation {
  /// True when every note-on has a matching note-off (and vice versa).
  bool ok = true;
  /// Count of note-ons that never received a matching note-off.
  uint32_t unmatched_note_ons = 0;
  /// Count of note-offs with no preceding matching note-on.
  uint32_t unmatched_note_offs = 0;
};

/// A PPQ-timed MIDI event list. Control-thread only; never read by RT directly
/// (the compiler bakes it into a MidiClipSchedule).
class MidiClip {
 public:
  MidiClip() = default;

  void set_events(std::vector<MidiClipEvent> events);
  void add_event(const MidiClipEvent& event);
  const std::vector<MidiClipEvent>& events() const noexcept { return events_; }

  /// Stable sort by (ppq, then note-off before note-on at the SAME ppq, then a
  /// stable tiebreak on note/channel/word so identical timestamps are ordered
  /// deterministically). Controllers and the other @ref kGeneralRank messages
  /// keep the order they were added in instead, because that order is the
  /// gesture. Idempotent. No clock/random.
  void sort_stable();

  /// Validates that every note-on has a matching note-off (per
  /// group+channel+note, FIFO matching). Reports unmatched counts; does not
  /// mutate the clip.
  NotePairValidation validate_note_pairs() const;

  /// Converts the (sorted) PPQ events to absolute render-frame MidiEvents via
  /// `tempo_map`, offsetting each by `clip_start_ppq` so a clip placed at a
  /// musical position fires at the right sample. Appends to `out`.
  void to_render_events(const transport::TempoMap& tempo_map, double clip_start_ppq,
                        std::vector<MidiEvent>* out) const;

 private:
  std::vector<MidiClipEvent> events_;
};

/// Deterministic ordering rank for events at the SAME timestamp: note-off (0)
/// before bank-select (1) / program-change (3) / other CC (4) before note-on
/// (5). Shared by the clip and live render-event sorts so every path breaks
/// same-timestamp ties identically.
int same_time_rank(const Ump& ump) noexcept;

/// The rank every message that is not a note, a bank select or a program change
/// falls into. Two events sharing it are ordered by the stream and never by
/// their own bytes: see @ref render_event_before.
constexpr int kGeneralRank = 4;

/// The highest rank @ref same_time_rank returns, held by a note-on.
constexpr int kMaxSameTimeRank = 5;

/// Strict-weak ordering used by every render-event sort: ascending render_frame,
/// then same_time_rank (note-off before note-on), then a deterministic
/// note/channel/first-word tiebreak. Exposed so fixed-capacity buffers (e.g.
/// MidiFxBuffer) can sort in place with the same contract.
///
/// The tiebreak is deliberately NOT applied inside @ref kGeneralRank. A
/// multi-message controller gesture — RPN / NRPN, a 14-bit MSB/LSB pair — is
/// normally written at one timestamp, and its meaning is the order: an RPN is
/// CC101, CC100, then Data Entry. Sorting those by controller number delivers
/// 6, 100, 101, so the value arrives before the selector that gives it meaning
/// and the receiver discards the whole edit. Stream order is what a sort here
/// has to preserve, which stability already gives.
bool render_event_before(const MidiEvent& a, const MidiEvent& b) noexcept;

/// Stable-sorts absolute render-frame MidiEvents ascending by render_frame, then
/// by same_time_rank (note-off before note-on) and a deterministic
/// note/channel/word tiebreak. The live/realtime clip paths call this so their
/// same-frame ordering matches the offline MidiClip::sort_stable contract
/// (MidiClipSchedule::events documents off-before-on at the same frame).
void sort_render_events_stable(std::vector<MidiEvent>& events);

/// Pointer-range overload for fixed-capacity buffers that are not std::vector.
/// Allocation-free, so it is safe to call on the audio thread -- unlike the
/// std::vector overload, which uses std::stable_sort and may request a temporary
/// heap buffer. Same order as that overload; O(n log n) up to 1024 events (an
/// index sort over a stack array), O(n log^2 n) beyond (in-place run merges).
void sort_render_events_stable(MidiEvent* events, size_t count);

/// Loop policy for a scheduled MIDI clip.
enum class MidiLoopMode : uint8_t {
  kOneShot = 0,
  kLoop = 1,
};

/// Immutable control-thread storage for the SysEx byte spans referenced by a
/// published MIDI schedule. MidiEvent stays a trivially-copyable pointer view
/// for the audio thread; this bank owns the pointed-to bytes for the complete
/// lifetime of the schedule snapshot.
struct MidiSysExPayloadBank {
  std::vector<std::vector<uint8_t>> payloads;
  /// One optional prepared operation per non-empty payload, in the same order
  /// as payloads. Shared ownership keeps the raw pointer carried by MidiEvent
  /// valid until the complete published schedule is retired.
  std::vector<std::shared_ptr<const PreparedMidiSysEx>> prepared_operations;
};

enum class MidiSysExPayloadError : uint8_t {
  kNone = 0,
  kNullPayload = 1,
  kPreparationFailed = 2,
  kOutOfMemory = 3,
};

/// Human-readable reason for @p error, shared by every caller that reports a
/// rejected SysEx schedule.
const char* describe(MidiSysExPayloadError error) noexcept;

/// Control-thread hook used by an instrument to turn one raw SysEx payload
/// into immutable state that can be consumed synchronously on the audio path.
using MidiSysExPreparer =
    std::function<bool(uint32_t destination, const uint8_t* payload, size_t size,
                       std::shared_ptr<const PreparedMidiSysEx>& prepared)>;

/// Where each channel state a clip sets -- a controller, the program, channel
/// pressure, pitch bend, a MIDI 2.0 registered or assignable controller -- sits in
/// its `events`, so a chase can find the value in force at a frame by binary search.
/// Derived by MidiSequencer::set_midi_clips when the clip set is published.
struct MidiClipChaseIndex {
  /// One state: its key and its events as the range [begin, end) of event_indices.
  struct Run {
    uint32_t key = 0;
    uint32_t begin = 0;
    uint32_t end = 0;
  };
  std::vector<Run> runs;
  /// Indices into MidiClipSchedule::events, ascending within each run.
  std::vector<uint32_t> event_indices;
};

/// The RT-facing compiled MIDI clip. Owned value data handed to the engine via
/// the RtPublisher path (like engine::ClipSchedule). Events are already in
/// absolute render frames (PPQ->frame baked by the compiler). The RT sequencer
/// scans `events` for the current block and dispatches them.
///
/// No per-track gain/pan fields: a MIDI clip carries UMP events, not a sample
/// level, so a source track's continuous gain/pan are applied downstream on the
/// rendered audio (SONARE_WITH_MIXING) — at the track's channel strip, or on its
/// track lane when that strip is shared — and are not represented here. Builds
/// without the mixing runtime honor only the track's mute/solo silence gate for
/// MIDI (the compiler drops the clip entirely when the track is silenced);
/// continuous gain and pan for MIDI require SONARE_WITH_MIXING.
struct MidiClipSchedule {
  /// Stable clip id (mirrors the EditClip id).
  uint32_t id = 0;
  /// Source-track id (mirrors the EditClip's track_id). The sequencer stamps it
  /// onto dispatched events, including MIDI-FX output and synthetic clip-end
  /// note-offs. This preserves lane identity while the destination continues to
  /// select the shared instrument / voice pool. 0 = unset.
  uint32_t track_id = 0;
  /// Clip start on the render timeline (samples), baked from PPQ.
  int64_t start_sample = 0;
  /// Clip start in musical time (PPQ); carried for diagnostics / re-baking.
  double start_ppq = 0.0;
  /// Clip length on the render timeline (samples). 0 = open-ended.
  int64_t length_samples = 0;
  /// Loop policy.
  MidiLoopMode loop_mode = MidiLoopMode::kOneShot;
  /// At frame zero, dispatch this schedule in stream order before ordinary clips.
  bool frame_zero_prelude = false;
  /// Loop length in samples (used when loop_mode == kLoop and > 0).
  int64_t loop_length_samples = 0;
  /// Repeat starts (render frames, ascending, first repeat excluded) of a loop
  /// already written out into `events`, as the arrangement compiler does when the
  /// tempo changes inside the clip. A one-shot clip releases its sounding notes at
  /// each, exactly as a kLoop clip does at its iteration starts.
  std::vector<int64_t> loop_iteration_starts;
  /// Destination / route id the sequencer dispatches this clip's events to. 0 =
  /// default/null destination.
  uint32_t destination_id = 0;
  /// Absolute render-frame events, sorted ascending by render_frame. Note-off
  /// before note-on at the same frame (inherited from MidiClip::sort_stable).
  std::vector<MidiEvent> events;

  /// Linear playback gain applied to this clip's destination while it is the
  /// active clip (1.0 = unity). Folded from the EditClip the same way an audio
  /// clip's gain is; see midi_clip_envelope.h for how overlapping clips on one
  /// destination combine.
  float gain = 1.0f;
  int64_t fade_in_samples = 0;
  int64_t fade_out_samples = 0;
  FadeCurve fade_in_curve = FadeCurve::Linear;
  FadeCurve fade_out_curve = FadeCurve::Linear;

  /// Shared immutable owner for this schedule's SysEx event payload views.
  /// The sequencer replaces it with a fresh bank when publishing, which also
  /// makes direct caller-created schedules independent of their source buffers.
  std::shared_ptr<const MidiSysExPayloadBank> sysex_payload_bank;
  /// Derived from `events` on publication, so it takes no part in comparison.
  std::shared_ptr<const MidiClipChaseIndex> chase_index;

  bool operator==(const MidiClipSchedule& o) const noexcept {
    return id == o.id && track_id == o.track_id && start_sample == o.start_sample &&
           start_ppq == o.start_ppq && length_samples == o.length_samples &&
           loop_mode == o.loop_mode && frame_zero_prelude == o.frame_zero_prelude &&
           loop_length_samples == o.loop_length_samples &&
           loop_iteration_starts == o.loop_iteration_starts && destination_id == o.destination_id &&
           events == o.events && gain == o.gain && fade_in_samples == o.fade_in_samples &&
           fade_out_samples == o.fade_out_samples && fade_in_curve == o.fade_in_curve &&
           fade_out_curve == o.fade_out_curve;
  }
};

/// Validates and deep-copies every non-empty SysEx view in @p schedules into a
/// fresh immutable bank. This is CONTROL-thread-only and must run before a
/// schedule vector is handed to an RT publisher. On failure, no publication is
/// possible and @p error identifies the rejected shape. Zero-length views are
/// canonicalized to a null pointer. @p prepare, when set, builds each event's
/// token; without it a token survives only if a bank in @p schedules owns it.
bool own_sysex_payloads(std::vector<MidiClipSchedule>& schedules,
                        MidiSysExPayloadError* error = nullptr,
                        const MidiSysExPreparer& prepare = {});

}  // namespace sonare::midi
