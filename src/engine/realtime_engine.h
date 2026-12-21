#pragma once

/// @file realtime_engine.h
/// @brief Pass-through realtime engine skeleton.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "automation/automation_engine.h"
#include "engine/boundary_splitter.h"
#include "engine/capture.h"
#include "engine/clip_player.h"
#include "engine/metronome.h"
#include "engine/parameter_base_table.h"
#include "engine/telemetry.h"
#include "rt/bounded_staging.h"
#include "rt/command.h"
#include "rt/overflow_counter.h"
#include "rt/param_smoother.h"
#include "rt/rt_publisher.h"
#include "rt/seqlock_cell.h"
#include "rt/spsc_queue.h"
#include "transport/marker.h"
#include "transport/tempo_map.h"
#include "transport/transport.h"
#include "util/constants.h"

#if defined(SONARE_WITH_ARRANGEMENT)
#include "engine/channel_delay.h"
#include "engine/instrument_automation_destinations.h"
#include "engine/instrument_rack.h"
#include "engine/instrument_swap_tail.h"
#include "host/midi_io.h"
#include "midi/cc_map.h"
#include "midi/clock_sync.h"
#include "midi/instrument.h"
#include "midi/midi_clip.h"
#include "midi/sequencer.h"
#endif
#if defined(SONARE_WITH_GRAPH)
#include "engine/graph_runtime.h"
#endif
#if defined(SONARE_WITH_MIXING)
#include "engine/insert_automation_targets.h"
#include "engine/meter_telemetry.h"
#include "engine/mixing_runtime.h"
#include "engine/monitor_runtime.h"
#include "engine/scope_telemetry.h"
#include "engine/track_mixer.h"
#endif

namespace sonare::engine {

/// Device callback that drives a realtime engine; the engine holds it without owning it.
class LiveDriver {
 public:
  virtual ~LiveDriver() = default;
  virtual void stop() noexcept = 0;
};

#if defined(SONARE_WITH_ARRANGEMENT)
/// One received channel-voice message placed on the musical timeline.
struct CapturedMidiEvent {
  midi::Ump ump{};
  double ppq = 0.0;
};
#endif

/// Result of resolving and enqueueing an insert-parameter change.
///
/// An unknown strip/insert/key is a permanent caller error, while a full
/// realtime command queue is temporary back-pressure that callers can retry.
enum class InsertParamSetResult : uint8_t {
  kQueued,
  kInvalidTarget,
  kQueueFull,
};

/// Result of @ref RealtimeEngine::set_track_sends and
/// @ref RealtimeEngine::set_track_output_bus.
///
/// kUnknownTrack: the track has no lane in the published lane list.
/// kRefused: set_track_lanes refused the edited lane list for its own content.
/// kStateRefused: set_track_lanes refused it for configuration earlier calls left
/// (see MixerEditStatus::kInvalidState).
/// kOutOfMemory: an allocation failed while set_track_lanes staged it.
enum class TrackLaneEditResult : uint8_t {
  kApplied,
  kUnknownTrack,
  kRefused,
  kStateRefused,
  kOutOfMemory,
};

/// Diagnostic retained by the most recent mixer configuration call
/// (@ref RealtimeEngine::set_track_lanes, set_track_buses, set_track_strip,
/// set_bus_strip, set_master_strip, and the three EQ band setters), read on the
/// control thread immediately after it. kInvalidArgument: the call's own
/// arguments were refused. kInvalidState: the arguments are acceptable, but
/// configuration earlier calls left refuses them -- the shared
/// insert-automation table or the owned-strip table is full, a retained delay,
/// pan or lane routing forbids the change, or the combined latency passes the
/// alignment ceiling. kOutOfMemory: an allocation failed while the call staged
/// its change; nothing was applied. The exact cause is
/// @ref RealtimeEngine::last_mixer_edit_fault.
enum class MixerEditStatus : uint8_t {
  kNotAttempted,
  kApplied,
  kInvalidArgument,
  kInvalidState,
  kOutOfMemory,
};

#if defined(SONARE_WITH_MIXING)
/// The coarse status a refusal for @p cause falls under.
constexpr MixerEditStatus mixer_edit_status_of(MixerEditCause cause) noexcept {
  if (cause == MixerEditCause::kOutOfMemory) return MixerEditStatus::kOutOfMemory;
  return cause >= MixerEditCause::kInsertAutomationTableFull ? MixerEditStatus::kInvalidState
                                                             : MixerEditStatus::kInvalidArgument;
}
#endif

/// Result of @ref RealtimeEngine::push_midi_ump.
///
/// A malformed or unsupported message is a permanent caller error; a full slot
/// ring or command queue is temporary back-pressure that callers can retry.
enum class MidiUmpPushResult : uint8_t {
  kQueued,
  kInvalidMessage,
  kSlotsFull,
  kQueueFull,
};

/// Diagnostic retained by the most recent @ref RealtimeEngine::push_midi_sysex
/// call. Callers that need to distinguish retryable slot or queue pressure from
/// a permanent preparation failure read this control-thread status immediately
/// after the call.
enum class MidiSysExPushStatus : uint8_t {
  kNotAttempted,
  kAccepted,
  kInvalidPayload,
  kPreparationFailed,
  kPayloadSlotsFull,
  kQueueFull,
  kOutOfMemory,
};

/// Diagnostic retained by the most recent @ref RealtimeEngine::set_midi_instrument
/// call, read on the control thread immediately after it. kAlreadyBoundElsewhere
/// and kInstrumentPrepareFailed (the instrument's own prepare() threw) refuse the
/// instrument itself. kPreparationFailed (the instrument refused a SysEx already
/// scheduled in a clip or queued live) and kRackFull (the rack or the instrument
/// automation table is full) are refusals from state earlier calls left.
/// kOutOfMemory is a resource failure.
enum class MidiInstrumentBindStatus : uint8_t {
  kNotAttempted,
  kBound,
  kAlreadyBoundElsewhere,
  kRackFull,
  kPreparationFailed,
  kOutOfMemory,
  kInstrumentPrepareFailed,
};

enum class CaptureSource {
  kOutput = 0,
  kInput = 1,
};

/// Internal/offline seam for collecting source-track-aware instrument output
/// before it enters the engine lane mixer. This is deliberately not a C ABI.
class InstrumentSourceRenderSink {
 public:
  virtual ~InstrumentSourceRenderSink() = default;
  virtual void on_instrument_source_audio(uint32_t destination_id, uint32_t source_track_id,
                                          float* const* channels, int num_channels, int num_frames,
                                          int64_t render_frame) noexcept = 0;
};

/// @brief Realtime audio engine.
///
/// @par Thread-safety contract
/// RealtimeEngine has two callers: a single **audio thread** that drives
/// @c process / @c process_with_monitor / @c render_offline, and a single
/// **control thread** (host UI/scripting) that issues parameter changes and
/// configuration mutations. The two threads must never enter the same
/// non-noexcept method concurrently.
/// - **Audio-thread-safe (RT-safe, noexcept, allocation-free after prepare):**
///   @c process, @c process_with_monitor, @c push_command (lock-free SPSC
///   producer; control-thread is the sole writer in normal flow but the
///   underlying queue is wait-free), @c pop_telemetry,
///   @c pop_clip_page_request, @c pop_meter_telemetry, @c set_loop (publishes
///   the loop region through a seqlock so the audio thread reads a torn-free
///   {start, end, enabled} snapshot),
///   @c marker_by_index/id, @c seek_marker, @c set_loop_from_markers,
///   @c set_mixing_enabled, @c set_monitoring_enabled (atomic flags),
///   @c set_param_smoothing_ms, @c set_graph_latency_samples_q8,
///   @c transport, @c automation accessors, all @c *_count noexcept getters.
/// - **Control-thread seqlock publishers (single writer):** @c set_capture_*,
///   @c reset_capture, @c set_instrument_controller_profile and
///   @c set_instrument_articulation (the instrument adopts the edit at the next
///   block; their read-backs answer the control copy). Noexcept, allocation-free and safe alongside
///   @c process (the audio thread is the torn-free reader), but sole-writer, so
///   never from the audio thread.
/// - **Control-thread-preferred (lock-free but NOT torn-read-safe):**
///   @c set_metronome_config copies a plain non-atomic struct the audio thread
///   reads field-by-field, so a concurrent read may see a partial config for one
///   block. Call it between blocks or route it through @c push_command.
/// - **Control-thread-only (NOT RT-safe; may allocate or take time):**
///   @c prepare, @c render_offline (offline use), @c set_tempo,
///   @c set_tempo_segments, @c set_time_signature,
///   @c set_time_signature_segments, @c set_markers, @c set_clips,
///   @c set_track_lanes, @c set_track_buses, @c set_lane_sidechain,
///   @c bind_mixing_strip, @c set_master_strip, @c set_track_strip,
///   @c set_bus_strip, @c bind_track_strip, @c add_monitor_strip,
///   @c remove_monitor_strip, @c configure_scope_telemetry, @c swap_graph,
///   @c bind_graph_parameter. Call these between blocks from the thread that
///   owns engine lifecycle, never from the audio callback and never concurrently
///   with a render. The strip binders are the sharpest case: they rebind a raw
///   ChannelStrip pointer the audio thread dereferences and destroy the previous
///   strip immediately, so unlike the graph / clip / automation swaps (which
///   reclaim through an @c rt::RtPublisher off the audio thread) they rely
///   entirely on this contract rather than on deferred reclaim.
/// Cross-thread state changes that must reach the audio thread (e.g. tempo,
/// parameter automation) flow through @c push_command and the SPSC command
/// queue, drained inside @c process at sub-block boundaries.
class RealtimeEngine : private ClipPageRequestSink {
 public:
  static constexpr size_t kMaxCommandsPerBlock = 64;
  static constexpr size_t kMaxPendingCommands = 64;
  /// @brief Builds an unprepared engine. With mixing compiled in it owns a
  /// default master strip from here on, bound and enabled, so a master fader,
  /// pan or width edit always has a strip to reach.
  RealtimeEngine();
  /// @brief Upper bound @ref prepare clamps @p command_capacity to.
  static constexpr size_t kMaxCommandCapacity = 65536;
  /// @brief Upper bound @ref prepare clamps @p telemetry_capacity to.
  /// @details The telemetry capacity fans out internally: the meter tap sizes
  /// its own queue at this many records per metered lane (every track and bus
  /// lane plus master and monitor), so the allocation prepare() drives grows by
  /// nearly two orders of magnitude beyond the number the caller supplies. The
  /// bound keeps a generous host request from turning into a multi-gigabyte
  /// reserve, and keeps the fan-out multiply well inside size_t.
  static constexpr size_t kMaxTelemetryCapacity = 16384;
  /// @brief Largest @p max_channels @ref prepare accepts, and the width of every
  /// pre-allocated channel-pointer scratch row. Distinct from
  /// @c kMaxClipPageChannels, which currently holds the same value for an
  /// unrelated reason.
  static constexpr size_t kMaxAudioChannels = 64;
  /// @brief Library defaults for what a caller leaves out of @ref prepare.
  static constexpr int kDefaultMaxBlock = 128;
  static constexpr size_t kDefaultCommandCapacity = 1024;
  static constexpr size_t kDefaultTelemetryCapacity = 1024;
  static constexpr int kDefaultMaxChannels = 64;
  /// CONTROL thread, before a device starts; fails when another driver owns the slot.
  bool try_attach_live_driver(LiveDriver* driver) noexcept;
  /// CONTROL thread, after the device has stopped and joined; owner must match.
  bool detach_live_driver(LiveDriver* driver) noexcept;
  LiveDriver* live_driver() const noexcept { return live_driver_.load(std::memory_order_acquire); }
  /// Throws while a live device owns the engine.
  void require_quiescent() const;
  /// @brief Offline render, bounce and freeze block when a caller names none,
  /// capped at the prepared max block.
  static constexpr int kDefaultOfflineBlock = 128;
  /// @brief Records a telemetry, meter, scope or external-MIDI drain asks for
  /// when a caller names no count.
  static constexpr size_t kDefaultDrainRecords = 1024;
  /// @brief Largest SysEx frame @ref push_midi_sysex accepts, in bytes.
  /// @details Sizes the bounded, allocation-free payload slot the control thread
  /// copies into, so it is also the ceiling the C ABI rejects against rather
  /// than a second hand-copied limit.
  static constexpr size_t kMaxSysExPayloadBytes = 512;
  /// @brief Depth of the slot ring @ref push_midi_ump stages multi-word UMPs in.
  static constexpr size_t kMidiUmpSlots = 256;
  /// @brief Upper bound @ref set_warp_voice_capacity accepts.
  static constexpr uint32_t kMaxWarpVoices = 64;

#if defined(SONARE_WITH_ARRANGEMENT)
  class MidiSyncSink {
   public:
    virtual ~MidiSyncSink() = default;
    virtual void on_midi_sync_byte(int64_t render_frame, uint8_t byte) noexcept = 0;
  };
#endif

  /// @param max_channels Maximum simultaneous audio planes. Supplying the real
  /// channel count avoids reserving 64-channel capture/instrument/PDC scratch;
  /// callers must not later process more planes without preparing again.
  /// @param command_capacity Clamped to @ref kMaxCommandCapacity.
  /// @param telemetry_capacity Clamped to @ref kMaxTelemetryCapacity.
  /// @throws Whatever the underlying acquisition threw — most often
  ///         @c std::bad_alloc, or an exception from a bound instrument's own
  ///         @c prepare.
  ///
  /// @par Failure contract
  /// A prepare that throws leaves the engine **unprepared**, not restored to the
  /// configuration that preceded it. The engine holds no scratch, reports zero
  /// from @ref prepared_scratch_bytes, and every audio entry point refuses:
  /// @c process and @c process_with_monitor silence their buffers and report
  /// @c TelemetryErrorCode::kNotPrepared, and @c render_offline returns without
  /// writing to the caller's buffer. A later @c prepare starts over and commits
  /// fully, so recovery is one more call and needs no other cleanup.
  ///
  /// One refusal is reported without that rollback: when a bound instrument
  /// cannot prepare a SysEx in the scheduled MIDI clips, prepare completes, the
  /// clip schedule is cleared (all or none), and a @c SonareException with
  /// @c ErrorCode::InvalidParameter is thrown. The engine stays prepared with
  /// its instruments bound and prepared.
  ///
  /// The previous configuration is deliberately NOT restored. Preparing rebuilds
  /// sub-objects in place and re-prepares every bound instrument, so undoing a
  /// partial run would mean re-running those same fallible steps in reverse —
  /// each able to fail again, and none of them required to be reversible by an
  /// instrument the engine does not own. Rolling forward to a state the engine
  /// can always reach is honest where a rollback would only sometimes work.
  void prepare(double sample_rate, int max_block_size,
               size_t command_capacity = kDefaultCommandCapacity,
               size_t telemetry_capacity = kDefaultTelemetryCapacity,
               int max_channels = kDefaultMaxChannels);
  double sample_rate() const noexcept { return sample_rate_; }
  /// @brief The command capacity, telemetry capacity and channel bound of the last committed
  ///        @ref prepare, after clamping; the library defaults while the engine is unprepared.
  struct PreparedCapacities {
    size_t command_capacity = kDefaultCommandCapacity;
    size_t telemetry_capacity = kDefaultTelemetryCapacity;
    int max_channels = kDefaultMaxChannels;
  };
  PreparedCapacities prepared_capacities() const noexcept {
    return {prepared_command_capacity_, prepared_telemetry_capacity_, prepared_channels_};
  }
  /// Sample rate of the currently installed compiled timeline, or 0 when no
  /// timeline rate is locking preparation. Set by a successful apply; cleared by
  /// a timeline clear or once both clip domains are emptied.
  double applied_timeline_sample_rate() const noexcept { return applied_timeline_sample_rate_; }
  void set_applied_timeline_sample_rate(double sample_rate) noexcept {
    applied_timeline_sample_rate_ = sample_rate;
  }
  int prepared_channels() const noexcept { return prepared_channels_; }
  /// Bytes in the channel-planar scratch buffers, active PDC delay storage and
  /// instrument-swap fade tails allocated by prepare()/instrument binding. This
  /// intentionally excludes fixed engine state and queue capacity, so hosts can
  /// account for the memory saved by declaring their actual channel count.
  size_t prepared_scratch_bytes() const noexcept {
    size_t samples = input_capture_storage_.size();
#if defined(SONARE_WITH_ARRANGEMENT)
    samples += midi_instrument_storage_.size();
    samples += clip_scratch_storage_.size();
    samples += clip_pdc_delay_.reserved_samples();
    for (size_t i = 0; i < pdc_instrument_count_; ++i) {
      samples += instrument_pdc_delays_[i].reserved_samples();
    }
    samples += instrument_swap_tails_.reserved_samples();
#endif
#if defined(SONARE_WITH_MIXING)
    samples += monitor_bus_storage_.size();
#endif
    return samples * sizeof(float);
  }

#if defined(SONARE_WITH_ARRANGEMENT)
  /// @brief Total number of times any PDC delay bank reallocated its storage.
  /// @details The observable form of the contract that an instrument bind which
  ///          does not change a source's compensation must not disturb the delay
  ///          history that compensation is carrying: an unchanged value across a
  ///          bind/unbind/swap means no bank threw away audio in flight.
  ///          Reallocating a bank zero-fills it, so a spurious bump is a dropout
  ///          the length of the compensation delay -- on every MIDI track, not
  ///          just the one the bind named.
  uint64_t pdc_storage_generation() const noexcept {
    uint64_t total = clip_pdc_delay_.storage_generation();
    for (const ChannelDelay<kMaxAudioChannels>& delay : instrument_pdc_delays_) {
      total += delay.storage_generation();
    }
    return total;
  }
#endif

  void process(float* const* io, int num_channels, int num_frames) noexcept;
  void process_with_monitor(float* const* io, float* const* monitor_out, int num_channels,
                            int num_frames) noexcept;
  /// @brief Renders @p total_frames of output offline from the CURRENT transport
  /// position. The transport is rolled for the duration of the render (and the
  /// prior play/stop state restored), so clips and sequenced MIDI render even
  /// when called while stopped. NOT idempotent: it advances the transport like
  /// @c process, so a second call renders the NEXT span, not a re-render of the
  /// same one. To bounce the same span again, seek the transport back to 0 (push
  /// a kTransportSeekSample command with arg 0) before re-calling.
  /// @throws SonareException(InvalidParameter) when @p num_channels exceeds
  ///         @c prepared_channels(); the render would otherwise produce silence
  ///         that reads as a successful result.
  /// @throws SonareException(InvalidParameter) when @p block_size exceeds
  ///         @c max_block_size(); the render would otherwise run at a smaller
  ///         block than the one requested.
  /// @throws SonareException(InvalidState) when a streamed clip read a page its
  ///         provider did not hold, after the render: that span is silence, not
  ///         the clip. Supply the pages before rendering.
  /// @param finalize Whether this call ENDS the timeline. True — the default,
  ///        and what a one-shot bounce wants — releases every sounding note and
  ///        flushes the PDC delay lines through @c finish_offline_render. False
  ///        renders one CHUNK: held notes, the active-note table and the delay
  ///        lines all carry into the next call, so chunks concatenate to exactly
  ///        one continuous render, and @c finish_offline_render is called once
  ///        after the last. Sample-exact concatenation needs every chunk to share
  ///        a @p block_size and a @p total_frames that is a whole number of
  ///        blocks, because each call restarts the block grid at its own frame 0
  ///        and freezes the clip / automation snapshots once per block — a chunk
  ///        ending mid-block shifts every later boundary. Audio stays continuous
  ///        either way; only bit-identity is lost. A @p total_frames of 0 renders
  ///        nothing and, when finalizing, only ends the timeline.
  void render_offline(float* const* out, int num_channels, int64_t total_frames, int block_size,
                      bool finalize = true);

  /// @brief Ends an offline render: releases every note the sequencer still
  /// holds and flushes the PDC / alignment delay lines.
  ///
  /// @c render_offline runs this itself unless it was asked not to finalize, so
  /// a single-call bounce never needs it. A chunked render calls it once after
  /// its last chunk; calling it between chunks is what breaks the chunking, and
  /// that is exactly the difference the @c finalize flag controls. Idempotent
  /// on an engine with nothing sounding and empty delay lines.
  ///
  /// Skipping it after a chunked render leaves every note still sounding held.
  /// On an engine-internal instrument the tail simply never releases; on a
  /// destination marked external the note-ons already left through the external
  /// MIDI queue, so the note-offs emitted here are the only ones the receiving
  /// device will get and the notes otherwise hang outside the engine.
  void finish_offline_render() noexcept;

  /// @brief Renders @p total_frames from the playhead aligned to the timeline.
  /// @details Renders the latency of the layers being rendered ahead of the span
  ///          and drops it, so output frame 0 holds the playhead's timeline sample:
  ///          the reported latency, or only the source layer's share (instrument
  ///          PDC plus the track mixer) during a freeze. Finalizes like a one-shot
  ///          render_offline(), and advances the transport by the span plus that
  ///          latency (whole samples; a fractional remainder stays in the output).
  ///          Streamed clip pages are needed for the span only: a read past it
  ///          feeds audio the trim drops, so its miss is not refused.
  /// @throws SonareException for an empty shape and the shapes render_offline() refuses.
  std::vector<std::vector<float>> render_offline_aligned(int num_channels, int64_t total_frames,
                                                         int block_size);

  /// @brief Freezes the source layer: renders it offline and installs the result
  ///        as the engine's only clip.
  /// @details The render covers every audio clip and hosted MIDI instrument through
  ///          the lane strips, lane inserts and group buses, and stops before the
  ///          master strip, the monitor bus, the engine graph, capture and the
  ///          metronome. Those stay live, so replaying the frozen clip runs them
  ///          once. In one control-thread step the frozen clip then replaces the
  ///          whole clip set and every MIDI clip is withdrawn, so no source sounds
  ///          twice; live MIDI input still reaches the instruments. Renders from
  ///          the current playhead like render_offline() and has its thread rules.
  ///          The clip holds the span timeline-aligned (see render_offline_aligned),
  ///          because replay passes it through the source layer's latency again.
  /// @return The installed clip (id @p clip_id, or 1 when it is 0); its storage
  ///         owns the frozen audio.
  /// @throws SonareException for the shapes render_offline() refuses.
  ClipSchedule freeze_offline(int num_channels, int64_t total_frames, int block_size,
                              uint32_t clip_id, double start_ppq, float gain);

  bool push_command(const rt::Command& command) noexcept;
  bool pop_telemetry(Telemetry& out) noexcept;
  bool pop_clip_page_request(ClipPageRequest& out) noexcept { return clip_page_requests_.pop(out); }
  /// Cumulative number of page-miss requests the bounded SPSC queue could not retain.
  /// Reset by prepare(). The audio thread increments this without allocating or blocking.
  uint64_t clip_page_request_overflow_count() const noexcept {
    return clip_page_request_overflow_count_.load(std::memory_order_relaxed);
  }
  /// Cumulative number of blocks in which a time-stretched clip could not claim
  /// a stretcher voice and fell back to resampled (pitch-shifted) playback.
  /// Reset by prepare(). Only @ref warp_voice_capacity voices exist, so a
  /// project with more overlapping warped clips degrades silently without this
  /// count -- except at capacity 0, a deliberate "stretch disabled" choice that
  /// never counts as overflow. Forwarded from the player, which owns the
  /// counter; the audio thread increments it without allocating or blocking.
  uint64_t warp_stretch_overflow_count() const noexcept {
    return clip_player_.warp_stretch_overflow_count();
  }
  /// @brief Sets the number of concurrent time-stretch voices.
  /// @details @p voices must be in `[0, 64]` (@ref kMaxWarpVoices); a larger
  ///   value returns false and leaves the capacity unchanged. The core rejects
  ///   the bound directly (rather than clamping) so WASM, which calls this
  ///   without going through the C ABI, refuses the same values Node and
  ///   Python do via it. Default is 8. Capacity 0 disables time-stretch, so
  ///   every warped clip plays resampled instead and none of that counts
  ///   toward @ref warp_stretch_overflow_count. Rebuilds and publishes the
  ///   voice pool immediately when the engine is already prepared; any clip
  ///   streaming through a voice at that moment restarts its WSOLA state
  ///   rather than carrying it over. Control thread only.
  bool set_warp_voice_capacity(uint32_t voices) noexcept {
    if (voices > kMaxWarpVoices) return false;
    clip_player_.set_warp_voice_capacity(voices, max_block_size_);
    return true;
  }
  /// Capacity most recently accepted by @ref set_warp_voice_capacity, or the
  /// default (8) if never called.
  uint32_t warp_voice_capacity() const noexcept { return clip_player_.warp_voice_capacity(); }
  /// Timeline frames of clip-page look-ahead. The player reports the pages it is
  /// about to read that are not resident yet, so a streaming host can service
  /// them BEFORE the audio thread reaches them. Without look-ahead a page miss
  /// is only reported after the read already produced silence, which costs one
  /// block of silence at every page boundary the host has not primed.
  ///
  /// prepare() defaults this to half a second at the engine's sample rate.
  /// 0 disables the look-ahead and restores the historical read-then-miss-only
  /// reporting. A provider that cannot answer a residency query (the default
  /// ClipPagedAudioProvider::page_resident) never produces look-ahead requests
  /// regardless of this setting. Safe to change while audio runs.
  void set_clip_page_prefetch_frames(int64_t frames) noexcept {
    clip_player_.set_page_prefetch_frames(frames);
  }
  int64_t clip_page_prefetch_frames() const noexcept { return clip_player_.page_prefetch_frames(); }
#if defined(SONARE_WITH_MIXING)
  bool pop_meter_telemetry(MeterTelemetryRecord& out) noexcept { return meter_tap_.pop(out); }
  /// Reads the per-insert gain reduction (dB <= 0) of the meter target @p target_id
  /// (meter record encoding) from the last rendered block. Copies min(@p capacity,
  /// count) entries and sets @p out_count to the full count. Returns false only for a
  /// target id outside the encoded range. Safe while process() runs on another thread.
  bool read_meter_target_insert_gain_reduction(uint32_t target_id, float* out, size_t capacity,
                                               size_t* out_count) const noexcept;
  /// Enqueues an audio-thread-safe reset of the master meter's integrated
  /// loudness history. @p render_frame follows command sample-time semantics:
  /// -1 applies at the next block head; a non-negative value applies at that
  /// render-frame boundary. The short-term, momentary, and true-peak windows
  /// are deliberately retained. Returns false only when the command queue is
  /// full.
  bool reset_master_meter_integrated(int64_t render_frame = -1) noexcept;
  bool pop_scope_telemetry(ScopeTelemetryRecord& out) noexcept { return scope_tap_.pop(out); }
  // Enables per-target spectrum + vectorscope capture. @p interval_frames is the
  // minimum render-frame gap between published snapshots per block (0 disables
  // capture). @p band_count (1..ScopeTelemetryRecord::kMaxBands) is the FFT band
  // resolution; changing it re-prepares the tap, so call from the control thread
  // while process() is not running. Returns the clamped band count; before
  // prepare(), that value is applied when the tap is prepared.
  uint32_t configure_scope_telemetry(int interval_frames, uint32_t band_count);
  uint32_t scope_band_count() const noexcept { return scope_tap_.band_count(); }
#endif
  transport::TransportState transport_state_control() const noexcept;
  /// Replaces the tempo map with a finite BPM in [1e-6, 100000].
  void set_tempo(double bpm);
  /// Each BPM and nonzero ramp target must be finite and in [1e-6, 100000].
  void set_tempo_segments(std::vector<transport::TempoSegment> segments);
  /// Throws the capture refusal installing @p segments would throw, naming @p subject and changing
  /// nothing, so a caller can refuse a tempo before its first mutation. The segments must already
  /// be valid.
  void check_tempo_segments(const std::vector<transport::TempoSegment>& segments,
                            const char* subject) const;
  void set_time_signature(int numerator, int denominator);
  void set_time_signature_segments(std::vector<transport::TimeSignatureSegment> segments);
  int64_t sample_at_ppq(double ppq) const noexcept;
  double bpm_at_sample(int64_t sample) const noexcept {
    return control_tempo_map()->bpm_at_sample(sample);
  }
  transport::TimeSignature time_signature_at_ppq(double ppq) const noexcept {
    return control_tempo_map()->time_signature_at_ppq(ppq);
  }
  /// Throws InvalidParameter when an enabled loop would be shorter than the record offset of an
  /// armed punch capture (see set_record_offset_samples).
  void set_loop(double start_ppq, double end_ppq, bool enabled);
  void set_markers(std::vector<transport::Marker> markers);
  size_t marker_count() const noexcept { return markers_.marker_count(); }
  bool marker_by_index(size_t index, transport::Marker* out) const noexcept;
  bool marker_by_id(uint32_t id, transport::Marker* out) const noexcept;
  bool seek_marker(uint32_t marker_id) noexcept;
  /// Returns false when either marker is unknown or the end marker is not after the start one;
  /// throws InvalidParameter on the record-offset refusal set_loop() makes.
  bool set_loop_from_markers(uint32_t start_marker_id, uint32_t end_marker_id);
  void set_metronome_config(MetronomeConfig config) noexcept;
  const MetronomeConfig& metronome_config() const noexcept { return metronome_.config(); }
  /// End of a @p bars-bar count-in from @p start_sample; see Metronome::count_in_end_sample for
  /// the bar-start and meter rule.
  int64_t count_in_end_sample(int64_t start_sample, int bars) const noexcept;
  void set_clips(std::vector<ClipSchedule> clips);
  /// Replaces the clip with @p clip's id, or adds it, leaving every other clip as published.
  void upsert_clip(ClipSchedule clip);
  /// Removes the clip @p clip_id. False when no clip has that id.
  bool remove_clip(uint32_t clip_id);
  size_t clip_count() const noexcept { return clip_player_.clip_count(); }
  /// @brief Whether @p words / @p count form a UMP the live path accepts.
  /// @details @p count must equal the word count the message type of
  ///   `words[0]` fixes, and the type must not be Data (MT 0x3 SysEx7, MT 0x5
  ///   128-bit data): those arrive as payloads (@ref push_midi_sysex), never as
  ///   raw packets. Utility (0x0), Flex Data (0xD) and UMP Stream (0xF) are
  ///   accepted here and discarded at the destination, see
  ///   @ref midi_ump_discarded_count.
  ///
  /// This validator is available in builds without the arrangement subsystem
  /// because the C API validates raw UMP arguments before returning its
  /// feature-gated result.
  static bool is_pushable_midi_ump(const uint32_t* words, size_t count) noexcept;
#if defined(SONARE_WITH_ARRANGEMENT)
  // Control-thread direct-setter: publishes a compiled MIDI clip set through the
  // sequencer's RtPublisher (NOT an rt::Command, no ABI bump). The audio thread
  // adopts it at block start and fires sample-accurate UMP events. Available
  // only when the arrangement subsystem (and thus the MidiSequencer member) is
  // compiled in.
  void set_midi_clips(std::vector<midi::MidiClipSchedule> clips);

  /// Clip set whose SysEx payloads are owned and prepared but not yet published.
  /// Each SysEx is prepared for the instrument bound to its destination at
  /// staging time, and the set stays valid only while those bindings do: a
  /// set_midi_instrument() on any of its destinations leaves a staged set holding
  /// operations the new instrument ignores. Re-stage after such a swap, then
  /// publish. (Clips already published and queued live SysEx are re-prepared by
  /// the swap itself; a staged set is not.)
  class PreparedMidiClips {
   public:
    PreparedMidiClips() = default;
    PreparedMidiClips(PreparedMidiClips&&) noexcept = default;
    PreparedMidiClips& operator=(PreparedMidiClips&&) noexcept = default;
    PreparedMidiClips(const PreparedMidiClips&) = delete;
    PreparedMidiClips& operator=(const PreparedMidiClips&) = delete;

   private:
    friend class RealtimeEngine;
    std::vector<midi::MidiClipSchedule> clips_;
  };
  /// Owns and prepares every SysEx payload without publishing. Throws SonareException on failure.
  PreparedMidiClips prepare_midi_clips(std::vector<midi::MidiClipSchedule> clips);
  /// Publishes a staged clip set to the sequencer; cannot fail on validation
  /// grounds. Publication does not re-check the set against the current
  /// bindings, so it presumes the instruments it was staged for are still bound.
  void publish_midi_clips(PreparedMidiClips&& prepared);
  size_t midi_clip_count() const noexcept { return midi_sequencer_.clip_count(); }
  /// Installs @p chain on @p destination_id. Its frame-denominated lengths (grid,
  /// arpeggiator step and gate, humanize) are in the PPQ-scaled domain
  /// (ppq * midi::kMidiFxPpqScale): the sequencer converts each event through the
  /// active tempo map, so a length keeps its musical value at every tempo and rate.
  bool set_midi_fx(uint32_t destination_id, const midi::MidiFxChain& chain) noexcept;
  void clear_midi_fx(uint32_t destination_id) noexcept;
  /// Replacing, clearing or retargeting the source releases what the previous
  /// stream holds on its destination (its notes, and each pedal or bend it wrote
  /// last), since that stream's own releases will never arrive.
  /// Control-thread only, while processing is stopped. This raw registration
  /// retains no lifetime; the caller must keep the source alive until replaced.
  void set_midi_input_source(host::MidiInputSource* source, uint32_t destination_id = 0) noexcept {
    midi_input_destination_id_.store(destination_id, std::memory_order_relaxed);
    // Bumped before the source is published, so the audio thread that adopts the
    // source also sees a new generation and drops the old stream's partial gestures.
    midi_input_source_generation_.fetch_add(1, std::memory_order_relaxed);
    midi_input_source_.store(source, std::memory_order_release);
    if (source != midi_input_source_owner_.get()) midi_input_source_owner_.reset();
  }
  /// Control-thread registration for a source whose lifetime the engine must retain.
  /// Processing must be stopped while changing the binding; unlike the raw
  /// overload, this retains the source so a live session can restore it safely.
  void set_midi_input_source_owned(std::shared_ptr<host::MidiInputSource> source,
                                   uint32_t destination_id = 0) noexcept {
    host::MidiInputSource* const raw_source = source.get();
    midi_input_source_owner_ = std::move(source);
    midi_input_destination_id_.store(destination_id, std::memory_order_relaxed);
    midi_input_source_generation_.fetch_add(1, std::memory_order_relaxed);
    midi_input_source_.store(raw_source, std::memory_order_release);
  }
  struct MidiInputBinding {
    host::MidiInputSource* source = nullptr;
    uint32_t destination_id = 0;
    std::shared_ptr<host::MidiInputSource> owner;
  };
  /// Reads the binding on the control thread while processing and source changes are stopped.
  MidiInputBinding midi_input_binding() const noexcept;
  /// Audio-side source pointer snapshot for control helpers; does not copy its owner.
  host::MidiInputSource* active_midi_input_source() const noexcept {
    return midi_input_source_.load(std::memory_order_acquire);
  }
  // Control-thread: enqueue a live MIDI SysEx message for `destination_id`. The
  // bytes are copied into a bounded payload slot (preparation may allocate) and a
  // kMidiSysExImmediate command carrying only a scalar slot reference is pushed,
  // so no pointer crosses the SharedArrayBuffer-shared command queue. The audio
  // thread resolves the slot, dispatches a MidiEvent viewing the slot bytes
  // (consumed synchronously by the destination instrument inside apply_command),
  // and never allocates. `data`/`size` are the full SysEx frame (leading 0xF0 /
  // trailing 0xF7 included, as the GS layer expects). Returns false when the
  // arguments are invalid, preparation fails, the slot ring is full, or the
  // command queue is full. All CONTROL writers that prepare or replace MIDI
  // tokens must be serialized with this call; it is not safe to run alongside
  // set_midi_instrument(), set_midi_clips(), prepare(), or reset().
  // @ref last_midi_sysex_push_status() reports the reason for the most recent
  // call. render_frame < 0 fires at the block head.
  bool push_midi_sysex(uint32_t destination_id, const uint8_t* data, size_t size,
                       int64_t render_frame) noexcept;
  MidiSysExPushStatus last_midi_sysex_push_status() const noexcept {
    return last_midi_sysex_push_status_.load(std::memory_order_relaxed);
  }
  /// @brief Control-thread: enqueue one live UMP of 1 to 4 words for
  ///   @p destination_id.
  /// @details A single-word message rides kMidiUmpImmediate inline. A longer
  ///   one is copied into the bounded slot ring (@ref kMidiUmpSlots) and a
  ///   kMidiUmpSlotImmediate command carrying only the slot reference is
  ///   queued, so no pointer crosses the command queue and nothing allocates.
  ///   A slot is reused only after the audio thread has consumed it; when the
  ///   next one is still in flight the push fails with kSlotsFull and
  ///   @ref midi_ump_slot_overflow_count grows. render_frame < 0 fires at the
  ///   block head.
  MidiUmpPushResult push_midi_ump(uint32_t destination_id, const uint32_t* words, size_t count,
                                  int64_t render_frame) noexcept;
  /// @brief Pushes refused because the next UMP slot was still in flight.
  uint32_t midi_ump_slot_overflow_count() const noexcept {
    return ump_slot_overflow_count_.load(std::memory_order_relaxed);
  }
  /// @brief Live Utility, Flex Data and UMP Stream messages discarded at
  ///   @p destination_id, from every live path (queued UMP and input source).
  /// @details Tracked for the first InstrumentRack::kMaxInstruments distinct
  ///   destinations that discard anything; later ones count only toward
  ///   @ref midi_ump_discarded_total. Cumulative for the engine's lifetime.
  uint32_t midi_ump_discarded_count(uint32_t destination_id) const noexcept;
  /// @brief Live Utility, Flex Data and UMP Stream messages discarded at any
  ///   destination.
  uint32_t midi_ump_discarded_total() const noexcept {
    return ump_discarded_total_.load(std::memory_order_relaxed);
  }
  bool bind_midi_cc(uint8_t controller, uint8_t channel, uint32_t param_id, float min_value,
                    float max_value) noexcept;
  bool bind_midi_cc(const midi::CcBinding& binding) noexcept;
  void clear_midi_cc_bindings();
  /// Returns an owned snapshot in unspecified order. Control thread only.
  std::vector<midi::CcBinding> midi_cc_bindings() const;
  size_t midi_cc_binding_count() const noexcept;
  void set_midi_output_sink(host::MidiOutputSink* sink) noexcept {
    midi_dispatch_sink_.output.store(sink, std::memory_order_release);
  }
  void set_midi_sync_sink(MidiSyncSink* sink) noexcept {
    midi_sync_sink_.store(sink, std::memory_order_release);
  }
  // Control-thread: route the MIDI of `destination_id` to the external output
  // queue INSTEAD of the internal instrument rack, so the track plays an
  // external device rather than a built-in synth. Clearing it (external=false)
  // restores internal-rack routing. At most InstrumentRack::kMaxInstruments
  // destinations may be external at once; excess requests are ignored. Routing
  // a destination external does not by itself produce audio, so no internal
  // synth voices are stolen for it (the rack never receives its events).
  // The requested table becomes effective at the next process() block boundary;
  // a route change releases notes and resets controllers through the old route
  // and drops pending MIDI-FX events before the new route is used.
  // Returns false when enabling a new external destination would exceed the
  // kMaxExternalDestinations slot table; true otherwise (idempotent enable/disable).
  bool set_midi_destination_external(uint32_t destination_id, bool external) noexcept;
  // Control/host thread: drain up to `capacity` queued external-MIDI records
  // (channel-voice events tagged with their destination, plus transport/clock
  // bytes tagged host::kTransportDestination when external clock is enabled).
  // RT-safe on the producer side; this consumer side removes drained records.
  //
  // render_frame coordinate: every record -- sequenced channel-voice events,
  // live-input injection, and clock/transport bytes -- carries the monotonic
  // DEVICE render frame, absolute rather than an offset within a block. Compiled clips are stamped
  // in timeline samples and the sequencer converts each event once as it is dispatched, so the
  // drained order stays monotonic across a loop wrap or seek (where the timeline jumps but the
  // device clock keeps rising): note and transport records of a frame are queued
  // before the clock bytes that follow them. A host can schedule directly against
  // the device clock without reconciling coordinates.
  size_t drain_external_midi(host::ExternalMidiRecord* out, size_t capacity) noexcept;
  // Control-thread: enable/disable forwarding MIDI clock (0xF8) and transport
  // (start/continue/stop) bytes to the external output queue so external gear
  // can be tempo-synced to the transport. Off by default.
  void set_external_midi_clock_enabled(bool enabled) noexcept;
  // Number of external-MIDI events dropped because the output queue was full
  // (advisory telemetry; cleared by reset).
  uint64_t external_midi_dropped_count() const noexcept {
    return external_midi_queue_.dropped_count();
  }
  size_t external_midi_pending_count() const noexcept {
    return external_midi_queue_.pending_count();
  }
  midi::MidiSequencer& midi_sequencer() noexcept { return midi_sequencer_; }
  const midi::MidiSequencer& midi_sequencer() const noexcept { return midi_sequencer_; }

  // Control-thread: register (or clear, with nullptr) the host instrument node
  // whose audio is summed at the CLIP/source-merge stage of process_subblock —
  // the same source layer as the clip player, BEFORE the mixing strip stage —
  // so instrument output flows through channel strips + monitor/graph normally
  // and its PDC/latency matches clips. Default nullptr: when absent the engine
  // behaves EXACTLY as before (opt-in; no audio-path side effects).
  //
  // The instrument IS-A midi::MidiEventSink, so registering it also makes it the
  // MidiSequencer's sink: dispatched MIDI events reach the instrument at
  // sample-accurate render frames during the block, and the instrument renders
  // them into its prepared scratch buffer. Clearing it restores a null sink.
  //
  // RT contract: the engine never allocates for the instrument on the audio
  // thread; the per-block scratch buffer is sized in prepare(). The instrument's
  // own prepare()/process()/on_event() must honor the rt::ProcessorBase contract.
  void set_midi_instrument(midi::MidiInstrument* instrument);
  // Per-destination registration: bind (or clear, with nullptr) the host
  // instrument that renders MIDI routed to `destination_id` (the compiler stamps
  // each MidiClipSchedule with its track's Track.midi_destination_id). The
  // single-argument overload above binds the default destination 0, preserving
  // the prior single-instrument behavior. Each instrument instance may be bound
  // to one destination. Returns false if the instance is already bound elsewhere,
  // the rack is full, or instrument/token/PDC preparation fails;
  // @ref last_midi_instrument_bind_status() reports which. Failure preserves the
  // previous destination binding and any binding of the incoming instance at
  // another destination. Control-thread only, with process() stopped; may
  // prepare() the instrument and allocate. Swapping or clearing releases the
  // notes sounding on that destination, then renders the outgoing instrument's
  // next 10 ms with a fade to silence, which the following blocks mix into the
  // destination's output, so a swap during playback does not click. The engine
  // never touches the outgoing instrument after this returns, so the caller may
  // destroy it at once. The fade is rendered only when the outgoing instrument
  // has rendered since it was bound and the output stream has not ended
  // (finish_offline_render ends it). The incoming instrument starts from its own
  // default channel state: the engine does not replay program, bank or
  // controller state, so a host that needs it resends it.
  bool set_midi_instrument(uint32_t destination_id, midi::MidiInstrument* instrument);
  MidiInstrumentBindStatus last_midi_instrument_bind_status() const noexcept {
    return last_midi_instrument_bind_status_.load(std::memory_order_relaxed);
  }
  midi::MidiInstrument* midi_instrument() const noexcept { return instrument_rack_.get(0); }
  midi::MidiInstrument* midi_instrument(uint32_t destination_id) const noexcept {
    return instrument_rack_.get(destination_id);
  }
  size_t midi_instrument_count() const noexcept { return instrument_rack_.size(); }
  /// Outcome of an instrument control call: it took, nothing is bound to the
  /// destination, or the bound instrument has no such control.
  enum class InstrumentControlStatus : uint8_t { kOk, kNoInstrument, kNotSupported };
  /// CONTROL thread, safe alongside process(): installs @p profile on the
  /// instrument bound to @p destination_id, adopted at the next block. The
  /// control thread never writes the instrument's voice or channel state.
  InstrumentControlStatus set_instrument_controller_profile(
      uint32_t destination_id, const midi::ControllerProfile& profile) noexcept;
  /// CONTROL thread, safe alongside process(): the profile last installed,
  /// including one the audio thread has not adopted yet.
  InstrumentControlStatus instrument_controller_profile(
      uint32_t destination_id, midi::ControllerProfile* out) const noexcept;
  /// CONTROL thread, safe alongside process(): sets @p channel's articulation
  /// (0..15) on the instrument bound to @p destination_id, adopted at the next block.
  InstrumentControlStatus set_instrument_articulation(uint32_t destination_id, uint8_t channel,
                                                      midi::ArticulationMode mode) noexcept;
  /// CONTROL thread, safe alongside process(): the articulation last set on @p channel.
  InstrumentControlStatus instrument_articulation(uint32_t destination_id, uint8_t channel,
                                                  midi::ArticulationMode* out) const noexcept;
  /// CONTROL thread / offline only: directs source-aware instrument buffers to
  /// @p sink instead of the live lane mixer.
  void set_instrument_source_render_sink(InstrumentSourceRenderSink* sink) noexcept {
    instrument_source_render_sink_ = sink;
  }
  // Highest instrument latency (samples) across all registered instruments (0
  // when none). Fed into the arrangement compiler's CompiledTimeline PDC /
  // latency summary.
  int midi_instrument_latency_samples() const noexcept {
    return instrument_rack_.max_latency_samples();
  }
  /// Resolves a hosted instrument's continuous parameter (JSON-key name, e.g.
  /// "cutoffHz") to the reserved instrument-automation id used by
  /// setAutomationLane / setParameter. The id encodes (destination slot,
  /// instrument param id) in the reserved instrument namespace (see
  /// instrument_automation_id.h). Returns -1 when no instrument is bound to
  /// @p destination_id, when the instrument exposes no automatable parameters,
  /// or when the key is unknown.
  ///
  /// Control-thread only; touches no audio state. The id stays valid across an
  /// unbind/rebind of the same destination_id, and applies nothing while that
  /// destination has no instrument bound.
  int64_t resolve_instrument_automation_id(uint32_t destination_id,
                                           const std::string& key) noexcept;
  /// Slot-table overflows for instrument-parameter automation since prepare().
  uint32_t instrument_automation_overflow_count() const noexcept {
    return instrument_automation_overflow_count_.load();
  }
#endif
#if defined(SONARE_WITH_MIXING) || defined(SONARE_WITH_ARRANGEMENT)
  /// @brief Metadata (name/range/default/unit) for a reserved-namespace
  ///   automation id -- an instrument parameter, a mixer fader/pan/width
  ///   target, or a channel-strip insert parameter -- answering exactly the
  ///   ids route_engine_parameter accepts under this same feature gate.
  /// @details Control thread; reads static defaults and retained specs rather
  ///   than live audio-thread state (see NativeSynth::describe_parameter and
  ///   insert_param_info_json). Returns false for an id no reserved namespace
  ///   resolves, including an insert id on an externally bound strip (no
  ///   retained spec to read a name/range from).
  bool describe_reserved_parameter(uint32_t id, automation::ParameterDescription* out) const;
#endif
  void set_capture_segment(CaptureSegment segment) noexcept;
  /// Arming and turning the punch on throw InvalidParameter on the record-offset refusal.
  void set_capture_armed(bool armed);
  void set_capture_punch(int64_t start_sample, int64_t end_sample, bool enabled);
  /// Sets the punch window and the record offset together, checking the state they produce and
  /// applying both or neither, so a setup does not depend on which half is set first.
  void set_capture_timing(int64_t offset_samples, int64_t punch_start_sample,
                          int64_t punch_end_sample, bool punch_enabled);
  void set_capture_source(CaptureSource source) noexcept {
    capture_source_.store(source, std::memory_order_release);
  }
  CaptureSource capture_source() const noexcept {
    return capture_source_.load(std::memory_order_acquire);
  }
  /// Shift the capture window on the engine timeline. A positive offset delays
  /// capture, so output index 0 corresponds to punch_start + offset; it has effect only with
  /// the punch on. While looping with an armed punch capture the offset may span at most one
  /// loop pass: this, and every loop, tempo, rate, arm or punch edit that would break it, throws
  /// InvalidParameter naming record_offset_samples and leaves the engine unchanged.
  void set_record_offset_samples(int64_t offset_samples);
  int64_t record_offset_samples() const noexcept {
    return record_offset_samples_.load(std::memory_order_acquire);
  }
  /// The dry input monitor: the live input passed straight to the output ahead of the master,
  /// switched on and off in one step. Independent of the input track; with both on, dry and wet
  /// sound together.
  struct InputMonitorState {
    bool enabled = true;
    float gain = 1.0f;
  };
  void set_input_monitor(bool enabled, float gain) noexcept {
    input_monitor_.store(InputMonitorState{enabled, gain});
  }
  /// Both fields as one write left them.
  InputMonitorState input_monitor() const noexcept { return input_monitor_.load(); }
  void reset_capture() noexcept;
  int64_t captured_frames() const noexcept { return capture_sink_.captured_frames(); }
  uint64_t capture_dropped_frames() const noexcept { return capture_sink_.dropped_frames(); }
  bool capture_armed() const noexcept { return capture_sink_.armed(); }
  bool capture_punch_enabled() const noexcept { return capture_sink_.punch_enabled(); }
#if defined(SONARE_WITH_ARRANGEMENT)
  /// CONTROL thread with producer and consumer stopped; reserves and enables the tap.
  void start_midi_capture();
  /// CONTROL thread between callbacks; preserves queued events and the drop count.
  void stop_midi_capture() noexcept;
  /// Single consumer thread; drains up to @p capacity captured events.
  size_t drain_captured_midi(CapturedMidiEvent* out, size_t capacity) noexcept;
  uint64_t dropped_midi_events() const noexcept {
    return dropped_midi_events_.load(std::memory_order_relaxed);
  }
#endif
#if defined(SONARE_WITH_MIXING)
  /// @brief Total insert-parameter automation slot-table overflows since prepare().
  /// Sums the master-strip table and the per-lane/bus tables. The same delta is
  /// surfaced on the telemetry channel as kInsertAutomationOverflow so a host can
  /// observe dropped automation targets without polling.
  uint32_t insert_automation_overflow_count() const noexcept {
    return master_insert_automation_overflow_count_ +
           track_mixer_runtime_.insert_automation_overflow_count();
  }
#endif
  static bool parameter_target_reserved(uint32_t target_id) noexcept;
  /// @brief True when @p target_id lies in the reserved mixer namespace
  /// (0x4D58xxxx) but names no strip: only the master ids are live there, since
  /// track and bus controls are issued per strip from the insert namespace. A
  /// control-thread setter refuses such an id instead of queueing a command the
  /// audio thread can only count as an unknown target.
  static bool mixer_parameter_names_no_strip(uint32_t target_id) noexcept;
  automation::AutomationEngine& automation() noexcept { return automation_; }
  const automation::AutomationEngine& automation() const noexcept { return automation_; }

  // Mixing channel-strip insert stage. bind_mixing_strip binds a control-thread
  // ChannelStrip whose process_at runs per sub-block when mixing is enabled;
  // nullptr rebinds the engine's own master strip.
  // A successful bind re-prepares the strip, which allocates on the control
  // thread, so this is intentionally NOT noexcept (a throwing allocation
  // propagates rather than terminating the process).
#if defined(SONARE_WITH_MIXING)
  bool bind_mixing_strip(mixing::ChannelStrip* strip);
  void set_mixing_enabled(bool enabled) noexcept;
  bool mixing_enabled() const noexcept { return mixing_enabled_.load(std::memory_order_relaxed); }
  MixingRuntime& mixing() noexcept { return mixing_runtime_; }
  bool set_master_strip(const mixing::api::Strip& strip);
  /// True while the engine owns its master strip, which it does from construction.
  /// Why the most recent mixer configuration call refused; see MixerEditStatus.
  MixerEditStatus last_mixer_edit_status() const noexcept {
    return last_mixer_edit_status_.load(std::memory_order_relaxed);
  }
  /// The cause, and the lane, bus or send it names, of the most recent refusal by the calls
  /// MixerEditStatus covers. Read on the control thread right after the call; kNone while the
  /// last call applied.
  MixerEditFault last_mixer_edit_fault() const noexcept {
    return last_mixer_edit_fault_.load(std::memory_order_relaxed);
  }
  /// CONTROL thread, const: insert count of the master strip (0 with none configured).
  size_t master_insert_count() const noexcept;
  /// CONTROL thread, const: the processor at @p insert_index of the master strip, or nullptr
  /// when the strip is missing or the index is past its inserts.
  const rt::ProcessorBase* master_insert_processor(unsigned int insert_index) const noexcept;
  /// CONTROL thread, const: the processor parameter id @p key names on master insert
  /// @p insert_index, or -1 when the strip, the insert or the key is unknown.
  int master_insert_parameter_id(unsigned int insert_index, const std::string& key) const noexcept;
  bool set_track_lanes(std::vector<TrackLaneConfig> lanes);
  /// Routes the live input into @p track_id's lane, ahead of its strip, sends and fader, ramping
  /// over 5 ms; moving it crossfades the two lanes. CONTROL thread; may be set before prepare and
  /// survives it. The first two input channels feed the lane; the rest stay out.
  /// The input is delayed like any lane source; master insert latency is not compensated.
  /// Refuses (InvalidParameter, subject track_id) an id no lane carries, leaving the state as it
  /// was.
  void set_input_track(uint32_t track_id);
  /// Stops routing the live input into a lane, ramping out over 5 ms. CONTROL thread.
  void clear_input_track() noexcept;
  /// The track the live input is routed into, or none. set_track_lanes dropping that track's lane
  /// clears it, without a ramp.
  std::optional<uint32_t> input_track() const noexcept;
  /// Replaces @p track_id's lane sends (empty clears them) and republishes the
  /// rest of the lane list unchanged through set_track_lanes, so an unchanged
  /// send list keeps its in-flight ramps. CONTROL thread only, like set_track_lanes.
  TrackLaneEditResult set_track_sends(uint32_t track_id, std::vector<TrackLaneConfig::Send> sends);
  /// Sets @p track_id's lane output bus (0 = master mix), otherwise as set_track_sends.
  TrackLaneEditResult set_track_output_bus(uint32_t track_id, uint32_t output_bus_id);
  /// Pure, const: true exactly when set_track_lanes would not refuse @p lanes on validation
  /// grounds.
  bool validate_track_lanes(const std::vector<TrackLaneConfig>& lanes) const;
  /// Pure, const: true when set_track_strip would accept the EQ and build @p strip (built, then
  /// discarded).
  bool validate_track_strip(const mixing::api::Strip& strip) const;
  bool set_track_buses(std::vector<TrackBusConfig> buses);
  /// Keys one insert of a lane strip from another lane's post-strip audio
  /// (see TrackMixerRuntime::set_lane_sidechain). source_track_id 0 clears.
  /// CONTROL thread only, not concurrent with process(): a binding reorders the
  /// lanes and re-derives their delays.
  bool set_lane_sidechain(uint32_t track_id, unsigned int insert_index,
                          uint32_t source_track_id) noexcept;
  /// Keys insert @p insert_index of bus @p bus_id (its scene `inserts` order) from
  /// a track or another bus (see TrackMixerRuntime::set_bus_sidechain).
  /// source_id 0 clears. CONTROL thread only, not concurrent with process():
  /// a bus source reorders the bus graph and re-derives its delays.
  bool set_bus_sidechain(uint32_t bus_id, unsigned int insert_index, SidechainSourceKind kind,
                         uint32_t source_id);
  /// Keys insert @p insert_index of the owned master strip (the combined
  /// pre-then-post order the other master insert setters address) from a track
  /// or a bus. source_id 0 clears. CONTROL thread only, like set_bus_sidechain.
  bool set_master_sidechain(unsigned int insert_index, SidechainSourceKind kind,
                            uint32_t source_id);
  /// What set_lane_sidechain / set_bus_sidechain / set_master_sidechain would
  /// answer for the same arguments, without changing anything. CONTROL thread
  /// only, like the setters.
  SidechainRefusal can_set_lane_sidechain(uint32_t track_id, unsigned int insert_index,
                                          uint32_t source_track_id) const noexcept;
  SidechainRefusal can_set_bus_sidechain(uint32_t bus_id, unsigned int insert_index,
                                         SidechainSourceKind kind,
                                         uint32_t source_id) const noexcept;
  SidechainRefusal can_set_master_sidechain(unsigned int insert_index, SidechainSourceKind kind,
                                            uint32_t source_id) const noexcept;
  bool bind_track_strip(uint32_t track_id, mixing::ChannelStrip* strip);
  /// Unbinds @p track_id's lane and destroys its owned strip and binding record.
  /// CONTROL thread only, not concurrent with process(). True when nothing was bound.
  bool release_track_strip(uint32_t track_id);
  bool set_track_strip(uint32_t track_id, const mixing::api::Strip& strip);
  bool set_bus_strip(uint32_t bus_id, const mixing::api::Bus& bus);
  bool set_track_insert_bypassed(uint32_t track_id, unsigned int insert_index, bool bypassed,
                                 bool reset_on_bypass = false) noexcept;
  bool set_master_insert_bypassed(unsigned int insert_index, bool bypassed,
                                  bool reset_on_bypass = false) noexcept;
  bool set_bus_insert_bypassed(uint32_t bus_id, unsigned int insert_index, bool bypassed,
                               bool reset_on_bypass = false) noexcept;
  // Realtime change of one channel-strip insert parameter, addressed by the
  // processor's JSON-key parameter name (the same key used in scene JSON). The
  // name is resolved to the integer param_id on the control thread, then applied
  // at the next block head via the command queue. The detailed variants
  // distinguish an unknown/non-RT-safe target from queue back-pressure.
  // lane/insert/param indices must each fit in 8 bits.
  InsertParamSetResult set_track_insert_param_detailed(uint32_t track_id, unsigned int insert_index,
                                                       const std::string& key,
                                                       float value) noexcept;
  bool set_track_insert_param(uint32_t track_id, unsigned int insert_index, const std::string& key,
                              float value) noexcept;
  /// Applies a track insert edit directly on the engine's owning thread. This
  /// retargets the insert smoother without enqueueing a command; a value the
  /// processor refuses returns false and moves nothing.
  bool apply_track_insert_param_by_name_now(uint32_t track_id, unsigned int insert_index,
                                            const std::string& key, float value) noexcept;
  /// Restores a retained track insert value exactly, clearing any matching
  /// smoother target first.
  bool restore_track_insert_param_by_name(uint32_t track_id, unsigned int insert_index,
                                          const std::string& key, float value) noexcept;
  /// Drops remembered manual bases for every insert parameter on the current
  /// track selector and discards its queued insert edits. Never implied by
  /// set_track_strip: a queued edit may already target the replacement chain.
  bool clear_track_insert_parameter_bases(uint32_t track_id) noexcept;
  InsertParamSetResult set_master_insert_param_detailed(unsigned int insert_index,
                                                        const std::string& key,
                                                        float value) noexcept;
  bool set_master_insert_param(unsigned int insert_index, const std::string& key,
                               float value) noexcept;
  bool apply_master_insert_param_by_name_now(unsigned int insert_index, const std::string& key,
                                             float value) noexcept;
  bool restore_master_insert_param_by_name(unsigned int insert_index, const std::string& key,
                                           float value) noexcept;
  /// Drops remembered manual bases for every master insert parameter.
  void clear_master_insert_parameter_bases() noexcept;
  // Realtime change of one BUS insert parameter, addressed by JSON-key name. The
  // name is resolved to the integer param_id on the control thread, then applied
  // at the next block head. insert/param must fit in 8 bits.
  InsertParamSetResult set_bus_insert_param_detailed(uint32_t bus_id, unsigned int insert_index,
                                                     const std::string& key, float value) noexcept;
  bool set_bus_insert_param(uint32_t bus_id, unsigned int insert_index, const std::string& key,
                            float value) noexcept;
  bool apply_bus_insert_param_by_name_now(uint32_t bus_id, unsigned int insert_index,
                                          const std::string& key, float value) noexcept;
  bool restore_bus_insert_param_by_name(uint32_t bus_id, unsigned int insert_index,
                                        const std::string& key, float value) noexcept;
  /// Drops remembered manual bases for every insert parameter on a bus identity.
  /// The selector remains stable even when the bus was already tombstoned.
  bool clear_bus_insert_parameter_bases(uint32_t bus_id) noexcept;
  // Resolves a track-lane / master / bus insert parameter (JSON-key name) to the
  // reserved insert-automation id used by setAutomationLane / setParameter. The
  // returned id encodes (strip selector, insert index, processor param id) in the
  // reserved insert namespace (see insert_automation_id.h). Returns -1 when the
  // strip, insert, or key is unknown, or the parameter is not realtime-safe.
  // Control-thread; touches no audio state.
  int64_t resolve_track_insert_automation_id(uint32_t track_id, unsigned int insert_index,
                                             const std::string& key) noexcept;
  int64_t resolve_master_insert_automation_id(unsigned int insert_index,
                                              const std::string& key) noexcept;
  int64_t resolve_bus_insert_automation_id(uint32_t bus_id, unsigned int insert_index,
                                           const std::string& key) noexcept;
  // Resolves a track lane's fader ("faderDb") or pan ("pan") to its reserved id,
  // which shares the insert ids' table and lifetime. -1 when the track has no
  // lane or the key is neither. Control-thread; touches no audio state.
  int64_t resolve_track_lane_automation_id(uint32_t track_id, const std::string& key) noexcept;
  // Resolves the reserved track-lane id for TrackMixerRuntime::kFaderDb, kPan or kWidth.
  int64_t track_lane_automation_id(uint32_t track_id, unsigned int param_id) const noexcept;
  // Resolves a bus's fader ("faderDb") to its reserved id, which shares the insert
  // ids' table and lifetime. -1 when the bus is not configured or the key is not
  // "faderDb". Control-thread; touches no audio state.
  int64_t resolve_bus_automation_id(uint32_t bus_id, const std::string& key) noexcept;
  // Resolves the master strip's "faderDb", "pan" or "width" to its reserved id in
  // the engine mixer namespace. -1 for any other key. Control-thread; touches no
  // audio state.
  int64_t resolve_master_automation_id(const std::string& key) const noexcept;
  /// Reads the immutable construction value captured by the resolved insert
  /// parameter. This never allocates or mutates live DSP state, so the audio
  /// thread's manual-base fallback reads it too. Returns false for a null
  /// output, an unknown target, or a target whose processor no longer exists.
  bool insert_parameter_constructed_value(uint32_t target_id, float* out_value) const noexcept;
  bool set_track_eq_band(uint32_t track_id, size_t band_index,
                         const mastering::eq::EqBand& band) noexcept;
  bool set_master_eq_band(size_t band_index, const mastering::eq::EqBand& band) noexcept;
  // Granular realtime panner/channel-delay updates for a track lane strip.
  // Control-thread only. pan/pan-law/pan-mode/dual-pan are glitch-free atomic
  // writes resolved read-only on the control thread, so they are safe during
  // playback; channel delay moves the lane relative to the others without
  // changing PDC or the reported graph latency (structural -- not concurrent with
  // process()). Each returns false if the track has no bound lane strip.
  bool set_track_pan(uint32_t track_id, float pan) noexcept;
  bool set_track_pan_law(uint32_t track_id, mixing::PanLaw law) noexcept;
  bool set_track_pan_mode(uint32_t track_id, mixing::PanMode mode) noexcept;
  bool set_track_dual_pan(uint32_t track_id, float left_pan, float right_pan) noexcept;
  // Surround placement for the lane on a >2-channel destination; glitch-free
  // (strip atomics, 5 ms parameter glide). False for a non-finite field.
  bool set_track_surround_pan(uint32_t track_id, const mixing::SurroundPanParams& params) noexcept;
  bool set_track_channel_delay_samples(uint32_t track_id, int delay_samples) noexcept;
  // Bus output pan and dedicated EQ (see the TrackMixerRuntime setters). The pan
  // setters are glitch-free atomic writes, safe during playback, and return
  // false for an unknown bus or one wider than two channels. The EQ setter keeps
  // the track EQ setter's control-thread contract and refreshes the reported
  // graph latency.
  bool set_bus_pan(uint32_t bus_id, float pan) noexcept;
  bool set_bus_pan_law(uint32_t bus_id, mixing::PanLaw law) noexcept;
  bool set_bus_pan_mode(uint32_t bus_id, mixing::PanMode mode) noexcept;
  bool set_bus_dual_pan(uint32_t bus_id, float left_pan, float right_pan) noexcept;
  bool set_bus_eq_band(uint32_t bus_id, size_t band_index,
                       const mastering::eq::EqBand& band) noexcept;
  TrackMixerRuntime& track_mixer() noexcept { return track_mixer_runtime_; }

  // Solo/mute + PFL/AFL monitoring stage applied to a registered set of strips.
  bool add_monitor_strip(mixing::ChannelStrip* strip) noexcept;
  bool remove_monitor_strip(mixing::ChannelStrip* strip) noexcept {
    return monitor_runtime_.remove_strip(strip);
  }
  void set_monitoring_enabled(bool enabled) noexcept {
    monitoring_enabled_.store(enabled, std::memory_order_relaxed);
  }
  bool monitoring_enabled() const noexcept {
    return monitoring_enabled_.load(std::memory_order_relaxed);
  }
  MonitorRuntime& monitor() noexcept { return monitor_runtime_; }
#endif

  /// The value @p target_id's owner holds now -- a fader, pan or width, an insert parameter,
  /// an instrument parameter or a bound processor parameter -- which is where a smoothed set
  /// with no recorded base starts its ramp. Reads audio-side state without allocating: call it
  /// on the audio thread or while process() is not running. False for an unknown target.
  bool current_parameter_value(uint32_t target_id, float* out_value) const noexcept;
  // True for a track, bus or master fader, whose engine ramp runs on the linear gain.
  bool smooths_linear_gain(uint32_t target_id) const noexcept;
  // Ramp time of kSetParamSmoothed on every target, reserved ones included, in ms; it retimes
  // running ramps, and 0 makes a smoothed set a step. kSetParam is a step on every target. A
  // mixer, insert or instrument target keeps its rt::kClickGuardMs glide under both. A ramp runs
  // in the domain of that glide: a track, bus or master fader ramps its linear gain while its
  // value stays in dB, so a fade's audible length does not depend on the dB floor and a
  // complementary swap sums to a constant; every other target ramps in its own unit.
  void set_param_smoothing_ms(float smoothing_ms) noexcept;
  /// Snaps every in-flight parameter ramp to its target: engine-level smoothed
  /// parameters are pushed at their final value and retired, and the track
  /// mixer's lane fader, pan, width and gate smoothers jump to their targets,
  /// along with the bus gain smoothers.
  /// Part of @ref prime_offline_parameters; on its own it neither applies
  /// automation nor touches processor state. Not safe concurrently with a
  /// running audio thread.
  void settle_parameters() noexcept;
  /// Enqueues a reset of every mixer and effect processor (lane, bus, master,
  /// monitor and graph, host-bound strips included) to its prepared state,
  /// followed by the same lane-gate, automation and settle steps
  /// @ref prime_offline_parameters runs. @p render_frame follows command
  /// sample-time semantics. Instruments keep their state. Returns false only
  /// when the command queue is full.
  bool reset_processor_state(int64_t render_frame = -1) noexcept;
  void settle_insert_parameters() noexcept;
  /// Applies only commands due at the current render frame while keeping
  /// future commands in their original FIFO order. Control-thread/offline
  /// mirror helper; unlike flush_control_commands it never drains a future
  /// event or overfills the pending bank.
  void apply_commands_due_now_preserving_future() noexcept;
  /// Runs the offline pre-roll a one-shot render needs before its first audible
  /// block: applies every queued command, returns the mixer and effect
  /// processors to their prepared state (instruments excluded), adopts the
  /// published lane, graph, automation and tempo snapshots, resolves automation
  /// and lane gates at the start position, then calls @ref settle_parameters.
  /// Nothing is rendered, so the render that follows starts from the same state
  /// on a fresh and on a long-running engine. The transport is held stopped and
  /// restored afterwards, so the playhead does not move.
  ///
  /// Every offline entry point that renders a whole span in one call (the
  /// engine's bounce and freeze) runs this; @ref render_offline does not, because
  /// a chunked render would re-prime on every chunk. A host driving
  /// @ref render_offline itself calls this once before its first chunk.
  /// Control-thread only.
  /// @throws SonareException(InvalidParameter) when @p block_size exceeds
  ///         @c max_block_size().
  void prime_offline_parameters(int num_channels, int block_size);
  /// Off stops the master, lane and bus meter and scope taps and the input-peak
  /// captures that feed them, so neither telemetry stream publishes; the rendered
  /// audio is unchanged. For an engine whose telemetry nobody reads, such as a
  /// project bounce's. Control-thread only, not concurrent with process().
  void set_meter_taps_enabled(bool enabled) noexcept;
  /// Applies commands queued on an offline/control-only engine immediately.
  /// @warning Not safe concurrently with @ref process. This exists for hosts
  ///          that maintain a non-audio-thread mirror and must not let its
  ///          bounded realtime command ring accumulate between offline renders.
  void flush_control_commands() noexcept;
  float param_smoothing_ms() const noexcept {
    return param_smoothing_ms_.load(std::memory_order_relaxed);
  }
  void set_graph_latency_samples_q8(int latency_q8) noexcept;
  int graph_latency_samples_q8() const noexcept {
    return graph_latency_samples_q8_.load(std::memory_order_relaxed);
  }
  /// Upper bound of the audible tail after the last input, in samples: the
  /// longest instrument tail plus the longest route through the track mixer,
  /// the graph and the master strip. INT_MAX means unbounded. Control-thread
  /// only, not concurrent with process().
  int tail_samples() const noexcept;
  int64_t audible_timeline_sample(int64_t timeline_sample) const noexcept;
  /// The audible position of @p timeline_sample under one read of the latency.
  static int64_t audible_timeline_sample(int64_t timeline_sample, int latency_q8) noexcept {
    return timeline_sample - (latency_q8 >> 8);
  }
#if defined(SONARE_WITH_GRAPH)
  // Control-thread graph hot-swap. Allocates a new binding internally, so this
  // is intentionally NOT noexcept (a throwing allocation propagates).
  bool swap_graph(std::unique_ptr<graph::Graph> graph, const char* input_node_id,
                  const char* output_node_id, int num_channels,
                  std::vector<GraphRuntime::ParameterBinding> parameter_bindings = {});
  /// Why the most recent swap_graph refused, and the parameter binding the cause names when it
  /// names one. Read on the control thread right after the call; kNone while it swapped.
  const GraphSwapFault& last_graph_swap_fault() const noexcept { return last_graph_swap_fault_; }
  bool has_graph() const noexcept { return graph_runtime_.active_graph() != nullptr; }
  size_t graph_node_count() const noexcept;
  size_t graph_connection_count() const noexcept;
  bool bind_graph_parameter(uint32_t param_id, const char* node_id) noexcept;
#endif

  const transport::Transport& transport() const noexcept { return transport_; }
  int max_block_size() const noexcept { return max_block_size_; }

 private:
  friend struct ClipPageLossTestAccess;

  static rt::ProcessorBase* resolve_graph_parameter_thunk(void* context,
                                                          uint32_t param_id) noexcept;
  void drain_commands(int64_t block_render_frame, int num_frames) noexcept;
  // Store a command in the pending bank. When @p prefer_current is true (the
  // command is due in the current block) and the bank is full, evict the
  // furthest-future pending command to make room, so current-block commands are
  // never starved by a backlog of far-future ones.
  void store_pending(const rt::Command& command, bool prefer_current) noexcept;
  void apply_due_commands(int64_t boundary_render_frame) noexcept;
  void apply_command(const rt::Command& command) noexcept;
  void process_impl(float* const* io, float* const* monitor_out, int num_channels, int num_frames,
                    bool fold_monitor_to_main) noexcept;
  void process_subblock(float* const* io, float* const* monitor_out, int num_channels, int offset,
                        int num_frames, bool fold_monitor_to_main) noexcept;
  void silence(float* const* io, int num_channels, int num_frames) noexcept;
  // Captures one sub-block at the record-offset-compensated timeline position.
  void capture_subblock(const float* const* channels, int num_channels, int num_frames) noexcept;
  // Returns true whenever @p value took effect on @p target_id -- a smoother
  // slot claimed (retargeted, reactivated, or newly assigned), or, when the
  // slot table was full, the immediate fallback apply via automation_ (see
  // the kSmoothedParameterCapacity path below), whose own result is what gets
  // returned. False only when the value reached no target at all (target_id
  // == 0, or automation_.set_parameter itself rejected it as unknown /
  // non-RT-safe). The caller records a base value exactly when this
  // returns true, so it must track "took effect", not "got a slot".
  bool start_smoothed_param(uint32_t target_id, float value) noexcept;
  // Stops any ramp on @p target_id and makes @p value its starting point.
  void reseed_smoothed_param(uint32_t target_id, float value) noexcept;
  void tick_smoothed_params(int num_steps) noexcept;
  bool any_smoothed_param_active() const noexcept;
  // Audio-thread base-value table: records the target value of every
  // successfully routed kSetParam / kSetParamSmoothed so it can be restored
  // once the automation lane driving that id empties. See
  // release_parameter_base() and AutomationEngine::LaneReleaseCallback.
  void record_parameter_base(uint32_t target_id, float value) noexcept;
  // Records @p value as the base of a resolved insert automation id; a negative id is skipped.
  void record_insert_base(int64_t automation_id, float value) noexcept;
  // Queues a block-head kSetParam for a resolved insert automation id.
  InsertParamSetResult push_insert_param_command(int64_t automation_id, float value) noexcept;
  // Sizes the spectrum/vectorscope tap for the current rate, block size and band count.
  void prepare_scope_tap();
  bool parameter_base_lookup(uint32_t target_id, float* out_value) const noexcept;
  void release_parameter_base(uint32_t target_id) noexcept;
  static void release_parameter_base_thunk(void* context, uint32_t param_id) noexcept;
#if defined(SONARE_WITH_MIXING) || defined(SONARE_WITH_ARRANGEMENT)
  bool route_engine_parameter(uint32_t target_id, float value) noexcept;
  // The read side of route_engine_parameter: the value the routed owner holds now.
  bool reserved_parameter_value(uint32_t target_id, float* out_value) const noexcept;
  // AutomationEngine::EngineParamRouter trampoline: forwards reserved-namespace
  // automation lane values to route_engine_parameter on @p context.
  static bool route_engine_parameter_thunk(void* context, uint32_t param_id, float value) noexcept;
#endif
#if defined(SONARE_WITH_ARRANGEMENT)
  // CONTROL thread: an installed timeline's rate lock is no longer needed
  // once both timeline-owned clip domains have been cleared.
  void maybe_unlock_applied_timeline_rate() noexcept;
  // Sets the smoothed target of one hosted-instrument parameter from a reserved
  // automation lane. Instruments live outside the mixer runtimes, so they get
  // their own slot table, advanced once per sub-block by tick_smoothed_params
  // (the same cadence as the master/lane/bus insert slots).
  bool route_instrument_param_smoothed(uint32_t destination_id, unsigned int param_id,
                                       float value) noexcept;
  // Decodes a reserved instrument-param id and forwards it to the slot table.
  bool route_instrument_parameter(uint32_t target_id, float value) noexcept;
  // Decodes a reserved instrument-param id and reads the instrument's current value.
  bool instrument_parameter_value(uint32_t target_id, float* out_value) const noexcept;
  // Decodes a reserved instrument-param id and forwards it to the destination
  // instrument's own describe_parameter. Control thread; the read side of
  // route_instrument_parameter.
  bool describe_instrument_reserved_parameter(uint32_t target_id,
                                              automation::ParameterDescription* out) const;
  void advance_instrument_automations(int num_steps) noexcept;
  void settle_instrument_automations() noexcept;
  void clear_instrument_automations() noexcept;
  // Retires every automation slot bound to @p destination_id (instrument swap /
  // unbind). The destination's reserved ids stay valid; only the in-flight
  // smoothers are dropped.
  void release_instrument_automations(uint32_t destination_id) noexcept;

  // Controller profile and articulation of one bound instrument, handed to the
  // audio thread whole. A serial moves when its half carries a new edit.
  struct InstrumentControlState {
    midi::MidiInstrument* instrument = nullptr;
    uint32_t profile_serial = 0;
    uint32_t articulation_serial = 0;
    midi::ControllerProfile profile{};
    std::array<midi::ArticulationMode, 16> articulation{};
  };
  struct InstrumentControlSlot {
    // CONTROL thread: what the host installed, and which controls the instrument has.
    uint32_t destination_id = 0;
    bool has_profile = false;
    bool has_articulation = false;
    InstrumentControlState desired{};
    rt::SeqlockCell<InstrumentControlState> published{};
    std::atomic<uint32_t> published_generation{0};
    // AUDIO thread, reset only by sync_instrument_control (never alongside process()).
    rt::SeqlockCell<InstrumentControlState>::Reader reader{published.reader()};
    uint32_t adopted_generation = 0;
    uint32_t applied_profile_serial = 0;
    uint32_t applied_articulation_serial = 0;
  };
  // CONTROL thread, not alongside process(): reads the controls of the instrument
  // just bound to (or prepared at) @p destination_id; nullptr frees the slot.
  void sync_instrument_control(uint32_t destination_id, midi::MidiInstrument* instrument) noexcept;
  InstrumentControlSlot* find_instrument_control(uint32_t destination_id) noexcept;
  const InstrumentControlSlot* find_instrument_control(uint32_t destination_id) const noexcept;
  void publish_instrument_control(InstrumentControlSlot& slot) noexcept;
  // AUDIO thread, block head: applies the control edits published since the last block.
  void adopt_instrument_controls() noexcept;
#endif
#if defined(SONARE_WITH_MIXING)
  // Which insert edits a purge reaches: ids whose entry belongs to one strip
  // (live or retired), or every id whose entry is retired; plus, optionally, the
  // positional legacy track command for one lane or the legacy master command.
  struct InsertPurge {
    bool retired_only = false;
    InsertStripKind strip = InsertStripKind::kTrack;
    uint32_t owner_id = 0;
    int legacy_track_lane = -1;
    bool legacy_master = false;
  };
  bool insert_id_purged(uint32_t target_id, const InsertPurge& purge) const noexcept;
  // Control-thread-only, not concurrent with process(): removes queued and
  // already-staged insert edits the purge reaches, then their manual bases.
  void purge_insert_edits(const InsertPurge& purge) noexcept;
  // Control thread, not concurrent with process(): retires entries whose strip
  // left the mixer or whose slot changed processor layout, mints entries for
  // every configured lane, bus and slot in canonical order (each lane's control
  // entry then its slots, each bus's fader entry then its slots, master; slots in
  // index order), then purges the edits and bases of any id it retired.
  void sync_insert_automation_targets() noexcept;
  // Control thread: true when @p needed more entries fit in the table.
  bool insert_automation_room(size_t needed) const noexcept {
    return needed <= insert_automation_targets_.remaining();
  }
  // Control thread: retains an applied edit for last_mixer_edit_status(); always true.
  bool report_mixer_applied() noexcept {
    last_mixer_edit_status_.store(MixerEditStatus::kApplied, std::memory_order_relaxed);
    last_mixer_edit_fault_.store(MixerEditFault{}, std::memory_order_relaxed);
    return true;
  }
  // Control thread: retains a refusal and its cause; always false.
  bool report_mixer_fault(MixerEditFault fault) noexcept {
    last_mixer_edit_status_.store(mixer_edit_status_of(fault.cause), std::memory_order_relaxed);
    last_mixer_edit_fault_.store(fault, std::memory_order_relaxed);
    return false;
  }
  bool report_mixer_fault(MixerEditCause cause) noexcept {
    return report_mixer_fault(MixerEditFault{cause});
  }
  // Control thread: maps set_track_lanes' outcome for the single-track lane edits.
  TrackLaneEditResult track_lane_edit_result(bool applied) const noexcept;
  // Control thread: reports a track-mixer setter's outcome, classifying a refusal by its cause.
  bool report_track_mixer_edit(bool applied) noexcept {
    if (applied) return report_mixer_applied();
    return report_mixer_fault(track_mixer_runtime_.last_fault());
  }
  // Control thread: the processor a target's slot holds now, or nullptr.
  const rt::ProcessorBase* current_insert_processor(
      const InsertAutomationTarget& target) const noexcept;
  // Any thread: the live entry an insert id names, or nullptr when it is retired
  // or its insert field disagrees with the entry.
  const InsertAutomationTarget* live_insert_target(uint32_t target_id) const noexcept;
  // Audio-thread safe: true while the entry's slot still holds its processor layout.
  bool insert_target_holds(const InsertAutomationTarget& target) const noexcept;
  // Control thread: the reserved id for (live entry of @p target, @p param_id), or -1.
  int64_t insert_automation_id(const InsertAutomationTarget& target,
                               unsigned int param_id) const noexcept;
  // Fallback for a track-lane fader, pan or width id with no manual base: it has no
  // construction value, so it returns to the lane's rest value.
  bool restore_track_lane_parameter(uint32_t target_id) noexcept;
  // Control thread: true while @p target's track or bus is configured and its slot
  // holds the entry's processor layout.
  bool insert_target_current(const InsertAutomationTarget& target) const noexcept;
  // Sets the smoothed target of a master-strip insert parameter from a reserved
  // automation lane. The master insert chain lives outside TrackMixerRuntime, so
  // its automated params get a parallel slot table here, advanced once per
  // sub-block by tick_smoothed_params (same cadence as the lane/bus slots).
  // A fresh slot ramps from the value the insert last applied.
  bool route_master_insert_param_smoothed(unsigned int insert_index, unsigned int param_id,
                                          float value) noexcept;
  // Whether a master strip holds an insert at @p insert_index taking @p param_id live.
  bool master_insert_target_resolves(unsigned int insert_index,
                                     unsigned int param_id) const noexcept;
  void advance_master_insert_automations(int num_steps) noexcept;
  void settle_master_insert_automations() noexcept;
  void clear_master_insert_automations() noexcept;
#endif
  // render_offline that refuses a streamed-page miss only within its first
  // @p promised_frames, ending a block there so a later read is told apart.
  void render_offline_span(float* const* out, int num_channels, int64_t total_frames,
                           int block_size, bool finalize, int64_t promised_frames);
  // Latency (Q8.8 samples) of the full render chain, or of the source layer alone
  // (instrument PDC plus the track mixer) when @p source_layer_only.
  int render_latency_q8(bool source_layer_only) const noexcept;
  void update_reported_graph_latency() noexcept;
  void enqueue_telemetry(Telemetry telemetry) noexcept;
  void enqueue_error(TelemetryErrorCode code, int64_t render_frame, int64_t timeline_sample,
                     uint32_t value) noexcept;
  void on_clip_page_miss(const ClipPageRequest& request) noexcept override;
  // Returns every mixer and effect processor to its prepared state; see
  // reset_processor_state. Not concurrent with process().
  void reset_processing_now() noexcept;
  // AUDIO thread: flush every PDC delay line once on a transport discontinuity so
  // no stale clip/instrument/lane audio rings out across a stop/seek/loop.
  void flush_pdc_delays() noexcept;
#if defined(SONARE_WITH_ARRANGEMENT)
  // CONTROL thread: refresh the PDC delays from the current instrument rack and
  // report the resulting graph latency. Called from prepare() and whenever an
  // instrument binding changes. Returns false when a replacement bank could not
  // be allocated. Preparation leaves the live banks unchanged; a successful
  // binding commits the staged banks together, so a rejected binding retains
  // the previous compensation. The caller must propagate a preparation failure.
  struct PreparedPdc {
    static constexpr size_t kSlots = InstrumentRack::kMaxInstruments;
    int total_q8 = 0;
    ChannelDelay<kMaxAudioChannels> clip{};
    std::array<ChannelDelay<kMaxAudioChannels>, kSlots> instruments{};
    std::array<uint32_t, kSlots> destinations{};
    std::array<size_t, kSlots> reuse_from{};
    size_t count = 0;
    bool reuse_clip = false;
#if defined(SONARE_WITH_MIXING)
    TrackMixerRuntime::ClipPdcPlan clip_lanes{};
#endif
  };
  [[nodiscard]] bool prepare_pdc_for(bool replace_destination, uint32_t destination_id,
                                     midi::MidiInstrument* replacement,
                                     PreparedPdc& out) const noexcept;
  void commit_pdc(PreparedPdc& prepared) noexcept;
  [[nodiscard]] bool recompute_pdc();
  // AUDIO thread: flush the engine-owned clip/instrument PDC delay lines.
  void flush_instrument_pdc_delays() noexcept;
  // AUDIO thread: applies any resolved CC value and returns whether to suppress injection.
  bool observe_live_cc_for_automation(const midi::Ump& ump) noexcept;
  // AUDIO thread: the single live UMP delivery. Utility, Flex Data and UMP
  // Stream messages are counted against the destination and dropped; anything
  // else runs the live CC decode and, unless consumed, is injected under
  // @p origin_id (the input stream, or 0 for a host command).
  void deliver_live_ump(uint32_t destination_id, int64_t render_frame, const midi::Ump& ump,
                        uint32_t origin_id) noexcept;
  // AUDIO thread: returns the slot a kMidiUmpSlotImmediate command references to
  // the control thread when the command is dropped rather than applied.
  void release_midi_ump_slot(const rt::Command& command) noexcept;
  // AUDIO thread: returns the slot a kMidiSysExImmediate command references to
  // the control thread when the command is consumed or dropped.
  void release_midi_sysex_slot(const rt::Command& command) noexcept;
  // CONTROL thread: releases strong token owners for slots whose AUDIO command
  // has handed the generation back. AUDIO only publishes that hand-back; it
  // never destroys the prepared operation.
  void reclaim_released_sysex_slots() noexcept;
  // CONTROL thread: prepares @p payload for @p instrument (a null instrument
  // accepts with no token). Returns false on refusal; rethrows only bad_alloc.
  static bool prepare_instrument_sysex(midi::MidiInstrument* instrument, const uint8_t* payload,
                                       size_t size,
                                       std::shared_ptr<const midi::PreparedMidiSysEx>& prepared);
  // CONTROL thread: a preparer resolving each destination through the rack.
  midi::MidiSysExPreparer rack_sysex_preparer() const;
  // AUDIO thread: hands the current transport snapshot to every bound instrument.
  void publish_instrument_transport() noexcept;
  // CONTROL thread, process() stopped: renders @p outgoing's faded tail for
  // @p destination_id after its notes were released, summing in any tail still
  // pending there. Renders nothing unless @p outgoing rendered since its bind.
  void render_instrument_swap_tail(uint32_t destination_id,
                                   midi::MidiInstrument* outgoing) noexcept;
  void emit_midi_transport_command(uint8_t status, int64_t render_frame) noexcept;
  void emit_midi_clock_block(int64_t timeline_start_sample, int64_t render_start_frame,
                             int num_frames) noexcept;
  // AUDIO thread: dispatches the MIDI due at @p render_frame -- sequenced events,
  // pending MIDI-FX output and live input -- and returns how many frames, at most
  // @p max_frames, render before the next MIDI event.
  int dispatch_midi_span(int64_t render_frame, int64_t block_render_frame, int max_frames) noexcept;
  // AUDIO thread: a block refused for its size or channel count still moves the
  // timeline, so its MIDI dispatches without audio and no release inside it is lost.
  void dispatch_midi_without_render(int num_frames) noexcept;
#endif
  // AUDIO thread: moves the timeline over a refused block, dispatching MIDI up to
  // each loop end and releasing clip notes at every wrap.
  void advance_without_render(int frames) noexcept;
#if defined(SONARE_WITH_ARRANGEMENT)
  // AUDIO thread: adopt one coherent external-routing snapshot at the block
  // boundary. Changed destinations are released through the old route before
  // the fixed active table is committed.
  void adopt_midi_destination_routes(int64_t render_frame) noexcept;
#endif
  void publish_tempo_map_snapshot();
  /// A tempo map of @p segments (or the single tempo @p single_bpm when empty) at @p sample_rate.
  std::shared_ptr<transport::TempoMap> build_tempo_map(
      double sample_rate, const std::vector<transport::TempoSegment>& segments,
      double single_bpm) const;
  /// What the record-offset refusal reads: the capture and loop state, and the map the loop is
  /// measured through. A route edits its own field of current_capture_loop() and checks it.
  struct CaptureLoop {
    int64_t offset_samples = 0;
    bool armed = false;
    bool punch = false;
    bool looping = false;
    double loop_start_ppq = 0.0;
    double loop_end_ppq = 0.0;
    const transport::TempoMap* map = nullptr;
  };
  CaptureLoop current_capture_loop() const noexcept;
  enum class CaptureLoopBound { kOffsetWithinLoop, kLoopAtLeastOffset };
  /// Throws InvalidParameter when the armed punch capture cannot fit the proposed loop.
  static void check_capture_loop(const CaptureLoop& state,
                                 std::initializer_list<const char*> subjects,
                                 CaptureLoopBound bound = CaptureLoopBound::kLoopAtLeastOffset);
  void adopt_tempo_map_snapshot() noexcept;
  // The whole of prepare()'s acquisition sequence. prepare() wraps it so a
  // throw from any step lands in one place. Returns false when a bound
  // instrument refused a scheduled SysEx and the clip schedule was cleared.
  [[nodiscard]] bool prepare_impl(double sample_rate, int max_block_size, size_t command_capacity,
                                  size_t telemetry_capacity, int max_channels);
  // Puts the engine back into the state a freshly constructed one is in as far
  // as rendering is concerned: no scratch, no configuration claimed, and no
  // pointer left addressing a buffer a partial prepare may have reallocated.
  // Must not throw — it runs while an exception is in flight.
  void reset_to_unprepared() noexcept;

  transport::TempoMap tempo_map_{};
  rt::RtPublisher<transport::TempoMap> tempo_map_snapshot_{};
  /// The control-thread tempo map: the published snapshot, else the engine's own map.
  const transport::TempoMap* control_tempo_map() const noexcept {
    const transport::TempoMap* map = tempo_map_snapshot_.control_current().get();
    return map ? map : &tempo_map_;
  }
  const transport::TempoMap* active_tempo_map_ = &tempo_map_;
  std::vector<transport::TempoSegment> control_tempo_segments_{};
  std::vector<transport::TimeSignatureSegment> control_time_signatures_{};
  // The single-value tempo / time signature last set via set_tempo() /
  // set_time_signature(). Clearing a piecewise map with an empty segment list
  // reverts to these (as documented) rather than the hardcoded default.
  double control_single_tempo_bpm_ = sonare::constants::kDefaultBpm;
  transport::TimeSignature control_single_time_sig_ = transport::kDefaultTimeSignature;
  transport::Transport transport_{};
  transport::MarkerMap markers_{};
  ClipPlayer clip_player_{};
#if defined(SONARE_WITH_ARRANGEMENT)
  // Capacity of the destination-tagged external MIDI output queue (events +
  // clock/transport bytes buffered between audio blocks until the host drains).
  static constexpr size_t kExternalMidiQueueCapacity = 1024;
  using ExternalMidiQueue = host::FixedExternalMidiOutputQueue<kExternalMidiQueueCapacity>;

  struct MidiDispatchSink final : midi::MidiEventSink {
    static constexpr size_t kMaxExternalDestinations = InstrumentRack::kMaxInstruments;
    InstrumentRack* rack = nullptr;
    std::atomic<host::MidiOutputSink*> output{nullptr};
    // Destination-tagged external output queue (set once in prepare(); nullptr
    // until then). Events whose destination is marked external are routed here
    // INSTEAD of the instrument rack, so the track drives an external device
    // rather than a built-in synth.
    ExternalMidiQueue* external = nullptr;
    // AUDIO thread: releases a route refused, retried every block until accepted.
    static constexpr uint8_t kExternalRoute = 0;
    static constexpr uint8_t kOutputRoute = 1;
    midi::ReleaseSet refused_releases{};
    void retry_refused_releases(int64_t render_frame) noexcept {
      refused_releases.retry(render_frame, [this](uint8_t route, uint32_t destination_id,
                                                  const midi::MidiEvent& event) noexcept {
        if (route == kExternalRoute) {
          return external != nullptr && external->send(destination_id, event);
        }
        host::MidiOutputSink* sink = output.load(std::memory_order_acquire);
        return sink == nullptr || sink->send(event);
      });
    }
    // CONTROL-owned requested set of destinations routed externally. Each slot
    // is 0 (empty) or ((1<<32) | destination_id); the high marker bit keeps
    // destination 0 representable. SeqlockCell publishes the complete table
    // so AUDIO never adopts a half-updated route set.
    struct ExternalRouteTable {
      std::array<uint64_t, kMaxExternalDestinations> slots{};
    };
    rt::SeqlockCell<ExternalRouteTable> requested_external_routes{};
    rt::SeqlockCell<ExternalRouteTable>::Reader requested_external_routes_reader =
        requested_external_routes.reader();
    // AUDIO-owned route used by on_event. Keeping this table separate from the
    // requested table prevents a control-thread slot write from exposing a
    // half-updated routing set to one MIDI event.
    std::array<uint64_t, kMaxExternalDestinations> active_external_destinations{};
    static constexpr uint64_t encode(uint32_t destination_id) noexcept {
      return (uint64_t{1} << 32) | destination_id;
    }
    bool is_external(uint32_t destination_id) const noexcept {
      const uint64_t want = encode(destination_id);
      for (const uint64_t slot : active_external_destinations) {
        if (slot == want) return true;
      }
      return false;
    }
    // CONTROL thread: mark/unmark a destination as externally routed. Returns
    // false only when enabling a new destination and all kMaxExternalDestinations
    // slots are already taken (so the caller can surface the overflow instead of
    // silently routing the track to the internal rack); enabling an
    // already-external destination and any disable are idempotent and return true.
    // Single writer: the control thread only.
    bool set_external(uint32_t destination_id, bool on) noexcept {
      const uint64_t want = encode(destination_id);
      ExternalRouteTable next = requested_external_routes.load();
      if (on) {
        for (const uint64_t slot : next.slots) {
          if (slot == want) return true;
        }
        size_t empty_index = next.slots.size();
        for (size_t i = 0; i < next.slots.size(); ++i) {
          if (next.slots[i] == 0) {
            empty_index = i;
            break;
          }
        }
        if (empty_index == next.slots.size()) return false;
        next.slots[empty_index] = want;
        requested_external_routes.store(next);
        return true;
      }
      size_t found_index = next.slots.size();
      for (size_t i = 0; i < next.slots.size(); ++i) {
        if (next.slots[i] == want) {
          found_index = i;
          break;
        }
      }
      if (found_index == next.slots.size()) return true;
      next.slots[found_index] = 0;
      requested_external_routes.store(next);
      return true;
    }

    void on_event(uint32_t destination_id, const midi::MidiEvent& event) noexcept override {
      // A SysEx event borrows its payload and token only for this synchronous
      // callback, while both output queues retain the record. The merged sink
      // receives the UMP alone, whose store handle the device backend resolves,
      // unless the bytes exist only in the borrowed view; the external drain
      // cannot lower SysEx at all, so it drops every SysEx event.
      const bool sysex = midi::is_sysex_event(event);
      const bool view_only = sysex && event.ump.sysex_handle == 0 &&
                             (event.sysex_payload != nullptr || event.sysex_payload_size != 0);
      // The sequencer hands every route DEVICE render frames already.
      midi::MidiEvent device_event = event;
      if (is_external(destination_id)) {
        // An external destination drives its own device queue only -- it is
        // routed there INSTEAD of the rack and is not also mirrored to the
        // merged output sink, otherwise a host using both would emit the event
        // twice to the device path.
        if (!sysex && external != nullptr && !external->send(destination_id, device_event) &&
            midi::is_release_message(device_event.ump)) {
          refused_releases.add(kExternalRoute, destination_id, device_event);
        }
        return;
      }
      if (rack != nullptr) rack->on_event(destination_id, device_event);
      host::MidiOutputSink* sink = output.load(std::memory_order_acquire);
      if (sink == nullptr || view_only) return;
      if (sysex) {
        device_event.sysex_payload = nullptr;
        device_event.sysex_payload_size = 0;
        device_event.prepared_sysex = nullptr;
      }
      if (!sink->send(device_event) && midi::is_release_message(device_event.ump)) {
        refused_releases.add(kOutputRoute, destination_id, device_event);
      }
    }
  };

  // Engine-internal MIDI sync sink: encodes each clock/transport byte as a
  // single-word UMP System message (MT 0x1) and enqueues it into the external
  // output queue tagged host::kTransportDestination. Registered only while
  // external clock is enabled.
  struct ExternalClockSyncSink final : MidiSyncSink {
    ExternalMidiQueue* queue = nullptr;
    void on_midi_sync_byte(int64_t render_frame, uint8_t byte) noexcept override {
      if (queue == nullptr) return;
      midi::Ump ump{};
      ump.words[0] = (uint32_t{0x1u} << 28) | (static_cast<uint32_t>(byte) << 16);
      ump.word_count = 1;
      midi::MidiEvent event{};
      event.render_frame = render_frame;
      event.ump = ump;
      queue->send(host::kTransportDestination, event);
    }
  };

  midi::MidiSequencer midi_sequencer_{};
  midi::ClockGenerator midi_clock_{};
  std::atomic<MidiSyncSink*> midi_sync_sink_{nullptr};
  std::atomic<host::MidiInputSource*> midi_input_source_{nullptr};
  std::shared_ptr<host::MidiInputSource> midi_input_source_owner_;
  std::atomic<uint64_t> midi_input_source_generation_{0};
  // AUDIO thread: the source generation whose controller decode state is live.
  uint64_t adopted_midi_input_source_generation_ = 0;
  std::atomic<uint32_t> midi_input_destination_id_{0};
  uint32_t live_midi_input_destination_id_ = 0;
  // AUDIO thread: the sequencer origin of the adopted input stream (0 while none is
  // adopted), and the next one to hand out. Every change releases the previous
  // stream, so at most one origin holds anything and a wrapped id aliases nothing.
  uint32_t live_midi_input_origin_ = 0;
  uint32_t next_midi_input_origin_ = 1;
  mutable rt::RtPublisher<midi::CcMap> midi_cc_maps_{};
  static constexpr size_t kMaxLiveMidiInputEvents = 256;
  std::array<midi::MidiEvent, kMaxLiveMidiInputEvents> live_midi_input_events_{};
  size_t live_midi_input_count_ = 0;
  // Next live input event dispatch_midi_span has not delivered this block.
  size_t live_midi_input_cursor_ = 0;
#if defined(SONARE_WITH_ARRANGEMENT)
  static constexpr size_t kCapturedMidiCapacity = 65536;
  rt::SpscQueue<CapturedMidiEvent> captured_midi_events_{};
  std::atomic<bool> midi_capture_enabled_{false};
  std::atomic<uint64_t> dropped_midi_events_{0};
  bool stopped_midi_anchor_valid_ = false;
  int64_t stopped_midi_anchor_render_frame_ = 0;
  int64_t stopped_midi_anchor_sample_ = 0;
#endif
  // Bounded SysEx payload store for live (queued) SysEx commands. The control
  // thread (push_midi_sysex) prepares a token and copies bytes into a bounded
  // slot, then enqueues a kMidiSysExImmediate command carrying the slot index +
  // generation. The audio thread borrows the token through the event and also
  // dispatches a torn-free local byte view for instruments that read the raw
  // payload fields; it never allocates or destroys the token. Each slot is
  // published as a seqlock and handed back after its command is consumed or
  // dropped. A slot whose released generation has not caught up is still in
  // flight, so the control thread refuses the push rather than recycling its
  // payload. Each slot's generation is an even/odd sequence where an ODD value
  // marks a write in progress and an EVEN value a completed payload. The writer
  // marks the slot odd, writes the bytes, then release-stores the even (done)
  // generation; the audio thread brackets its payload copy with two acquire
  // loads of the generation and accepts only a stable even value matching the
  // command's generation.
  static constexpr size_t kSysExPayloadSlots = 64;
  struct SysExPayloadSlot {
    // The generation seqlock (release/acquire) supplies all cross-thread
    // ordering, but a guard does not make a concurrent plain-POD access race-free
    // in the C++ memory model. So the payload itself lives in relaxed atomic
    // words, mirroring rt::SeqlockCell's packing; the generation still gates
    // torn/recycled slots. size and bytes are packed together: word 0 is the byte
    // count, the rest are the payload bytes.
    static constexpr size_t kPayloadWords =
        (kMaxSysExPayloadBytes + sizeof(uint32_t) - 1) / sizeof(uint32_t);
    std::atomic<uint32_t> size{0};
    std::array<std::atomic<uint32_t>, kPayloadWords> byte_words{};
    std::atomic<uint32_t> generation{0};
    std::atomic<uint32_t> released{0};
    // CONTROL-thread ownership. The audio path only borrows this token through
    // MidiEvent::prepared_sysex while dispatching the command synchronously;
    // release_midi_sysex_slot() never resets it.
    std::shared_ptr<const midi::PreparedMidiSysEx> prepared;
    uint32_t destination_id = 0;
    // CONTROL-only order of successful queue acceptance. It lets a rebind
    // replay null-token operations in their original push order.
    uint64_t accepted_order = 0;

    /// Control-thread writer: pack @p n bytes into the relaxed word store.
    /// Callers guarantee n <= kMaxSysExPayloadBytes.
    void store_payload(const uint8_t* data, uint32_t n) noexcept {
      std::array<uint32_t, kPayloadWords> packed{};
      std::memcpy(packed.data(), data, n);
      const size_t words = (n + sizeof(uint32_t) - 1) / sizeof(uint32_t);
      for (size_t i = 0; i < words; ++i) {
        byte_words[i].store(packed[i], std::memory_order_relaxed);
      }
      size.store(n, std::memory_order_relaxed);
    }

    /// Audio-thread reader: copy the payload into @p out and return its clamped
    /// size. Called inside the generation bracket; a torn size is clamped so the
    /// word loop never overruns before the generation mismatch drops the slot.
    uint32_t load_payload(std::array<uint8_t, kMaxSysExPayloadBytes>& out) const noexcept {
      uint32_t n = size.load(std::memory_order_relaxed);
      if (n > kMaxSysExPayloadBytes) n = kMaxSysExPayloadBytes;
      std::array<uint32_t, kPayloadWords> packed{};
      const size_t words = (n + sizeof(uint32_t) - 1) / sizeof(uint32_t);
      for (size_t i = 0; i < words; ++i) {
        packed[i] = byte_words[i].load(std::memory_order_relaxed);
      }
      std::memcpy(out.data(), packed.data(), n);
      return n;
    }
  };
  std::array<SysExPayloadSlot, kSysExPayloadSlots> sysex_payload_slots_{};
  uint32_t sysex_payload_cursor_ = 0;  // control-thread only
  uint64_t sysex_accepted_order_ = 0;  // control-thread only
  std::atomic<MidiSysExPushStatus> last_midi_sysex_push_status_{MidiSysExPushStatus::kNotAttempted};
  std::atomic<MidiInstrumentBindStatus> last_midi_instrument_bind_status_{
      MidiInstrumentBindStatus::kNotAttempted};
  // Slot ring for live multi-word UMPs (push_midi_ump). Same seqlock as the
  // SysEx store, plus a hand-back: the audio thread stores the generation it
  // consumed (or dropped) into `released`, and the control thread writes a slot
  // only when `released` has caught up with `generation`. A full ring therefore
  // refuses the push instead of recycling a slot still in flight. A consumed
  // reference no longer matches, so a replayed command delivers nothing.
  struct UmpSlot {
    std::array<std::atomic<uint32_t>, 4> words{};
    std::atomic<uint32_t> generation{0};
    std::atomic<uint32_t> released{0};
  };
  std::array<UmpSlot, kMidiUmpSlots> ump_slots_{};
  uint32_t ump_slot_cursor_ = 0;  // control-thread only
  std::atomic<uint32_t> ump_slot_overflow_count_{0};
  // Per-destination discard counters, written by the audio thread only. A key is
  // 0 (unclaimed) or (1 << 32) | destination_id.
  struct UmpDiscardCounter {
    std::atomic<uint64_t> key{0};
    std::atomic<uint32_t> count{0};
  };
  std::array<UmpDiscardCounter, InstrumentRack::kMaxInstruments> ump_discard_counters_{};
  std::atomic<uint32_t> ump_discarded_total_{0};
  // Per-destination host-instrument rack (default empty / opt-in). It is the
  // sequencer's dispatch sink (so routed MIDI reaches the instrument bound to
  // each clip's destination) and the engine sums every bound instrument's audio
  // at the clip/source stage. Owned by the engine; each slot borrows a
  // caller-owned instrument pointer.
  InstrumentRack instrument_rack_{};
  std::array<InstrumentControlSlot, InstrumentRack::kMaxInstruments> instrument_controls_{};
  MidiDispatchSink midi_dispatch_sink_{};
  // Destination-tagged external MIDI output queue (audio thread produces via the
  // dispatch sink / clock sink; the host drains with drain_external_midi()).
  ExternalMidiQueue external_midi_queue_{};
  ExternalClockSyncSink external_clock_sync_sink_{};
  // Per-block instrument render scratch, allocated in prepare() (channel-planar:
  // kMaxAudioChannels rows of max_block_size_). The audio thread only points
  // into it, never allocates.
#if defined(SONARE_WITH_MIXING)
  static constexpr size_t kMaxInstrumentSourceOutputs = TrackMixerRuntime::kMaxTrackLanes + 1;
#endif
  std::vector<float> midi_instrument_storage_{};
  std::array<float*, 64> midi_instrument_channels_{};
#if defined(SONARE_WITH_MIXING)
  // Source-track-aware instrument render targets. Slot 0 is the default / live
  // fallback; slots 1..N correspond to the current track-mixer lanes. Storage
  // is fully prepared off the audio thread and reused for each rack entry.
  std::array<std::array<float*, 64>, kMaxInstrumentSourceOutputs>
      midi_instrument_source_channels_{};
#endif
  InstrumentSourceRenderSink* instrument_source_render_sink_ = nullptr;
  // Fade an instrument swap renders for the outgoing instrument, held as time
  // and converted to frames in prepare().
  static constexpr double kInstrumentSwapFadeMs = 10.0;
  int instrument_swap_fade_frames_ = 0;
  // Pending fade-out tails of swapped or cleared instruments, per destination.
  InstrumentSwapTails instrument_swap_tails_{};
  // Automated instrument parameters. Each destination table entry pins one
  // destination_id (never reused for a different destination while the engine
  // lives), so a reserved instrument id keeps pointing at its destination even
  // across an unbind/rebind of the rack -- the rack's own slot table hands out
  // the first free slot and would otherwise silently retarget the lane.
  static constexpr size_t kMaxInstrumentAutomations = 32;
  struct InstrumentAutoSlot {
    bool active = false;
    bool assigned = false;
    uint32_t destination_id = 0;
    unsigned int param_id = 0;
    rt::ParamSmoother smoother{};
  };
  // Minted when an instrument is bound (see instrument_automation_destinations.h).
  InstrumentAutomationDestinationTable instrument_auto_destinations_{};
  std::array<InstrumentAutoSlot, kMaxInstrumentAutomations> instrument_auto_slots_{};
  // Bumped on the audio thread by route_instrument_param_smoothed. Atomic is
  // PRECAUTIONARY rather than required: no cross-thread reader exists in tree
  // today, so the strict audio-write/other-thread-read rule does not reach it.
  // A public accessor on an audio-thread counter is the anomaly (the purely
  // internal telemetry_overflow_count_ has none), and a relaxed atomic costs
  // nothing, so back the accessor rather than leave a sibling of the same
  // shape raw.
  rt::OverflowCounter instrument_automation_overflow_count_{};
#endif
  CaptureSink capture_sink_{};
  std::atomic<LiveDriver*> live_driver_{nullptr};
  std::atomic<CaptureSource> capture_source_{CaptureSource::kOutput};
  std::atomic<int64_t> record_offset_samples_{0};
  // Audio-thread only: the last loop wrap, so input delayed by the record offset
  // across it is placed at the end of the pass it was played in.
  struct LoopWrap {
    bool valid = false;
    int64_t render_frame = 0;
    int64_t left_position = 0;
    int64_t resumed_position = 0;
  };
  LoopWrap last_loop_wrap_{};
  rt::SeqlockCell<InputMonitorState> input_monitor_{InputMonitorState{}};
  // The one audio-thread reader of the cell above; the control-thread getters
  // next to set_input_monitor() take the spinning load() path instead.
  rt::SeqlockCell<InputMonitorState>::Reader input_monitor_reader_ = input_monitor_.reader();
  Metronome metronome_{};
#if defined(SONARE_WITH_MIXING)
  MeterTelemetryTap meter_tap_{};
  InsertGainReductionBoard master_insert_gr_board_{};
  ScopeTelemetryTap scope_tap_{};
  std::atomic<int> scope_interval_frames_{0};
  uint32_t scope_band_count_ = 48;
#endif
  automation::AutomationEngine automation_{};
#if defined(SONARE_WITH_MIXING)
  MixingRuntime mixing_runtime_{};
  std::unique_ptr<mixing::ChannelStrip> owned_master_strip_{};
  std::atomic<MixerEditStatus> last_mixer_edit_status_{MixerEditStatus::kNotAttempted};
  std::atomic<MixerEditFault> last_mixer_edit_fault_{MixerEditFault{}};
  static_assert(std::atomic<MixerEditFault>::is_always_lock_free);
  // Last spec passed to set_master_strip(), read by describe_reserved_parameter
  // while owned_master_strip_ is still the bound strip.
  mixing::api::Strip master_strip_spec_{};
  // False until the first set_master_strip: that call builds a fresh strip, whose smoothers start
  // on its values, as a track's first set_track_strip does; later calls edit it in place.
  bool master_strip_specified_ = false;
  MonitorRuntime monitor_runtime_{};
  TrackMixerRuntime track_mixer_runtime_{};
  // Snapshot used only by the control-thread lane-transition fix-up above.
  // TrackMixerRuntime owns the live lane state and remains the source of truth
  // for rendering; these ids let queued positional commands retain identity
  // when a host reorders or replaces lanes before the next process block.
  std::array<uint32_t, TrackMixerRuntime::kMaxTrackLanes> track_lane_ids_{};
  size_t track_lane_count_ = 0;
  // The input track as the audio thread reads it once per block: bit 32 set when a track is
  // routed, its id in the low 32 bits.
  static constexpr uint64_t kInputTrackSet = uint64_t{1} << 32;
  std::atomic<uint64_t> input_track_{0};
  // Automated master-strip insert parameters. The master insert chain is not part
  // of TrackMixerRuntime, so its smoothers live here and are advanced once per
  // sub-block by tick_smoothed_params, mirroring the lane/bus slot table.
  static constexpr size_t kMaxMasterInsertAutomations = 16;
  struct MasterInsertAutoSlot {
    bool active = false;
    bool assigned = false;
    unsigned int insert_index = 0;
    unsigned int param_id = 0;
    rt::ParamSmoother smoother{};
  };
  std::array<MasterInsertAutoSlot, kMaxMasterInsertAutomations> master_insert_auto_slots_{};
  uint32_t master_insert_automation_overflow_count_ = 0;
  // Entries behind the strip field of every reserved insert id.
  InsertAutomationTargetTable insert_automation_targets_{};
#endif
  rt::SpscQueue<rt::Command> commands_{};
  rt::SpscQueue<Telemetry> telemetry_{};
  rt::SpscQueue<ClipPageRequest> clip_page_requests_{};
  static_assert(std::atomic<uint64_t>::is_always_lock_free);
  std::atomic<uint64_t> clip_page_request_overflow_count_{0};
  // Reads that found no resident page and produced silence; render_offline refuses on any.
  std::atomic<uint64_t> clip_page_read_misses_{0};
  BoundarySplitter boundary_splitter_{};
  // Set for the duration of freeze_offline(): process_subblock() stops after the
  // source layer (track mixer) and leaves master, monitor, graph and capture out.
  bool source_layer_render_ = false;
  bool meter_taps_enabled_ = true;
  // Packed in acceptance order, so same-time commands fire in the order they arrived.
  rt::BoundedStaging<rt::Command, kMaxPendingCommands> pending_{};
#if defined(SONARE_WITH_GRAPH)
  GraphRuntime graph_runtime_{};
  GraphSwapFault last_graph_swap_fault_{};
#endif

  // Engine-level parameter smoothing for kSetParamSmoothed. Each active slot ramps one target,
  // bound or reserved, from its recorded base (or, for a target with none, from its first
  // value) over param_smoothing_ms_ and is ticked once per control period. Fixed-size: no
  // audio-thread allocation.
  static constexpr size_t kMaxSmoothedParams = 64;
  static constexpr int kControlPeriod = 64;
  // Audio-thread only: where a control period cut by the end of a block resumes and
  // the timeline sample its automation was evaluated at.
  struct ControlResume {
    bool valid = false;
    int64_t position = 0;
    int64_t eval_sample = 0;
  };
  ControlResume control_resume_{};
  struct SmoothedParam {
    uint32_t target_id = 0;
    bool active = false;
    bool assigned = false;
    // The smoother holds the target's linear gain rather than its dB value. Its ramp then
    // pushes dB values clamped to [kFloorDb, upper], upper being the highest dB value the ramp
    // has started from or been sent to, and lands on the requested dB value exactly.
    bool linear_gain = false;
    float requested = 0.0f;
    float upper = 0.0f;
    rt::ParamSmoother smoother{};
  };
  std::array<SmoothedParam, kMaxSmoothedParams> smoothed_params_{};
  // Puts @p slot at @p value (the parameter's unit) without a ramp, or ramps it toward @p value.
  static void reseed_smoothed_slot(SmoothedParam& slot, float value) noexcept;
  static void retarget_smoothed_slot(SmoothedParam& slot, float value) noexcept;

  // Audio-thread base-value table (see record_parameter_base() /
  // release_parameter_base()), sized and allocated once in prepare() so the
  // audio thread never (re)allocates. kParameterBaseTableSlots must stay a
  // power of two (ParameterBaseTable masks the probe index).
  static constexpr uint32_t kParameterBaseTableSlots = 8192;
  // 4096: distinct target ids accumulate over a whole session (entries are
  // never evicted, only overwritten), well above what any single routing
  // path can currently reach in one prepare() lifetime (~128 host targets,
  // ~128 graph parameter bindings, ~150 reserved mixer/insert ids combined).
  static constexpr uint32_t kParameterBaseTableMaxEntries = 4096;
  static_assert((kParameterBaseTableSlots & (kParameterBaseTableSlots - 1)) == 0,
                "kParameterBaseTableSlots must be a power of two");
  ParameterBaseTable parameter_base_table_{};
  // Cumulative record drops since prepare() (table already at capacity);
  // reported as a per-block delta on the telemetry channel (kParameterBaseOverflow),
  // mirroring insert_automation_overflow_reported_ below.
  uint32_t parameter_base_overflow_count_ = 0;
  uint32_t parameter_base_overflow_reported_ = 0;

  // Pre-allocated channel pointer scratch reused by render_offline so the
  // per-block loop performs no heap allocation.
  std::vector<float*> render_block_channels_{};
  int prepared_channels_ = static_cast<int>(kMaxAudioChannels);
  size_t prepared_command_capacity_ = kDefaultCommandCapacity;
  size_t prepared_telemetry_capacity_ = kDefaultTelemetryCapacity;
  std::vector<float> input_capture_storage_{};
  std::array<float*, kMaxAudioChannels> input_capture_channels_{};
#if defined(SONARE_WITH_ARRANGEMENT)
  // Plugin-delay compensation (PDC). A hosted instrument reports an internal
  // latency: its audio for a note dispatched at frame F emerges latency_samples
  // later. To keep clip audio and every instrument mutually phase-aligned, the
  // engine delays the clip bus by pdc_total_samples_ (the maximum instrument
  // latency) and each instrument by (pdc_total_samples_ - its own latency), so
  // all sources reach the source-merge point coincident at +pdc_total_samples_.
  // Recomputed on the control thread whenever an instrument binding changes;
  // a value of 0 (no latency-bearing instrument) leaves the render path
  // bit-identical to the non-PDC path. The clip bus renders into clip_scratch_
  // first so it can be delayed before summing. Tracked in Q8.8 samples so
  // sub-sample instrument latency is compensated (fractional PDC).
  int pdc_total_q8_ = 0;
  ChannelDelay<kMaxAudioChannels> clip_pdc_delay_{};
  std::array<ChannelDelay<kMaxAudioChannels>, InstrumentRack::kMaxInstruments>
      instrument_pdc_delays_{};
  std::array<uint32_t, InstrumentRack::kMaxInstruments> instrument_pdc_dest_{};
  size_t pdc_instrument_count_ = 0;
  std::vector<float> clip_scratch_storage_{};
  std::array<float*, kMaxAudioChannels> clip_scratch_channels_{};
#endif
#if defined(SONARE_WITH_MIXING)
  std::vector<float> monitor_bus_storage_{};
  std::array<float*, kMaxAudioChannels> monitor_bus_channels_{};

  // Toggled from the control thread (@c set_mixing_enabled /
  // @c set_monitoring_enabled) and read on the audio thread in process(). Atomic
  // with relaxed ordering: only the flag itself crosses the boundary, so a
  // single aligned load/store per access is sufficient (no companion state to
  // publish).
  std::atomic<bool> mixing_enabled_{true};
  std::atomic<bool> monitoring_enabled_{false};
#endif
  std::atomic<float> param_smoothing_ms_{20.0f};
  float applied_param_smoothing_ms_ = 20.0f;  // audio thread only
  double sample_rate_ = constants::kDefaultDawSampleRate;
  double applied_timeline_sample_rate_ = 0.0;
  uint32_t telemetry_overflow_count_ = 0;
  bool clip_page_underrun_reported_this_block_ = false;
  // Written by the control thread, read by the audio thread once per record.
  std::atomic<int> graph_latency_samples_q8_{0};
  int max_block_size_ = 0;

  // Command-queue overflow accounting. push_command (control thread) is the
  // sole writer of command_overflow_count_; pop_telemetry (consumer thread)
  // tracks how many it has reported and synthesizes a kCommandQueueOverflow
  // record for any unreported delta. This keeps the control thread off the
  // audio-thread-owned telemetry_ SPSC queue (no producer-side race) while
  // still surfacing dropped commands without requiring a process() call.
  std::atomic<uint32_t> command_overflow_count_{0};
  uint32_t command_overflow_reported_ = 0;
  uint32_t automation_bind_overflow_reported_ = 0;
  uint32_t automation_stale_lane_reported_ = 0;
  uint32_t insert_automation_overflow_reported_ = 0;
};

}  // namespace sonare::engine
