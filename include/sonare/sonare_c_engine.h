#pragma once

#include <stddef.h>
#include <stdint.h>

#include "sonare_c_mixing.h"
#include "sonare_c_sample_bank.h"
#include "sonare_c_types.h"
// Realtime tempo / time-signature ramps reuse the shared segment descriptors
// SonareProjectTempoSegment / SonareProjectTimeSignatureSegment.
#include "sonare_c_project_core.h"
#include "sonare_c_project_instruments.h"
#include "sonare_c_project_midi.h"

#ifdef __cplusplus
extern "C" {
#endif

/// @section engine_threading Thread safety (RealtimeEngine)
/// @details Every handle has one AUDIO thread (the render callback) and one
/// CONTROL thread; more than one control thread needs external serialization.
///
/// AUDIO-thread functions (no allocation, no lock, no throw):
/// - `sonare_engine_process`. It does not
///   touch the thread-local `sonare_last_error_message()` /
///   `sonare_last_diagnostic()` channels, because first-touch TLS setup is
///   not realtime-safe — validate and read diagnostics on the control thread.
///
/// CONTROL-thread, realtime-safe hand-off (lock-free, safe alongside
/// `sonare_engine_process` on the same handle, adopted at the next block):
/// - Transport / tempo / loop: `sonare_engine_play`, `sonare_engine_stop`,
///   `sonare_engine_seek_sample`, `sonare_engine_seek_ppq`,
///   `sonare_engine_set_tempo`, `sonare_engine_set_time_signature`,
///   `sonare_engine_set_tempo_segments`, `sonare_engine_set_time_signature_segments`,
///   `sonare_engine_set_loop`, `sonare_engine_seek_marker`,
///   `sonare_engine_set_loop_from_markers`. A loop wrap or seek sends note-offs
///   for the clip notes still sounding, plus CC64=0, CC121, CC123 and pitch-bend
///   centre on every channel only clip playback has touched since the last
///   reset, so controller values set before a loop region are not restored at
///   the wrap; live-input notes and channels keep their state. A stop releases
///   every note and resets every played channel, live ones included.
/// - Live parameter / MIDI: `sonare_engine_set_parameter` (jump or smoothed
///   ramp), and the live MIDI push family
///   (`sonare_engine_push_midi_*`, `sonare_engine_push_midi_input_*`; see the
///   MIDI section below for the full list).
/// - Instrument controls: `sonare_engine_set_controller_profile`,
///   `sonare_engine_bind_controller`, `sonare_engine_clear_controller_bindings`,
///   `sonare_engine_set_controller_velocity_meaningful`,
///   `sonare_engine_set_controller_note_tracking`, `sonare_engine_set_articulation`
///   and their read-backs. A change is adopted at the next block; a read-back
///   answers what was set, including a change not yet adopted.
/// - Capture control: `sonare_engine_set_capture_buffer`,
///   `sonare_engine_arm_capture`, `sonare_engine_set_capture_punch`,
///   `sonare_engine_set_record_offset_samples`, `sonare_engine_set_capture_timing`,
///   `sonare_engine_reset_capture`. The buffer given to `set_capture_buffer`
///   must outlive capture and must not be freed while armed; a buffer it
///   replaces must stay valid until the next `sonare_engine_process` returns.
///   `set_capture_buffer` and `reset_capture` start a new take: frames from the
///   next block land at index 0 and the frame count restarts from 0.
///
/// CONTROL-thread, NON realtime-safe (they allocate — issue them between renders
/// or while stopped, never concurrently with `sonare_engine_process`):
/// - Lifecycle: `sonare_engine_create`, `sonare_engine_destroy`,
///   `sonare_engine_prepare`.
/// - Topology / registration: `sonare_engine_set_graph`,
///   `sonare_engine_set_clips`, `sonare_engine_add_parameter`,
///   `sonare_engine_set_automation_lane`, `sonare_engine_set_markers`,
///   `sonare_engine_set_metronome`, `sonare_engine_set_track_lanes`,
///   `sonare_engine_set_track_strip_json`,
///   `sonare_engine_set_master_strip_json`.
/// - Live MIDI configuration: `sonare_engine_set_midi_fx`,
///   `sonare_engine_clear_midi_fx`, `sonare_engine_bind_midi_cc`,
///   `sonare_engine_clear_midi_cc_bindings`, `sonare_engine_set_part_rig`. These
///   publish immutable state adopted at the next block (the part rig's chains
///   are built here and handed over whole), so they MAY run while `process` is
///   active; callbacks and note flushes stay on the audio thread.
/// - Live SysEx: `sonare_engine_push_midi_sysex` may allocate while preparing
///   instrument state and MAY run while `process` is active. Call it from the
///   serialized control thread; dispatch at the requested frame remains
///   allocation-free.
/// - Offline render: `sonare_engine_render_offline`,
///   `sonare_engine_bounce_offline`, `sonare_engine_freeze_offline`. They own
///   the audio role internally, so never call them from a render callback.
///
/// CONTROL-thread read-back (concurrent-safe, consistent, may lag by one block):
/// - `sonare_engine_get_transport_state`, `sonare_engine_capture_status`,
///   `sonare_engine_parameter_*`, `sonare_engine_*_count`,
///   `sonare_engine_marker*`, `sonare_engine_metronome`,
///   `sonare_engine_drain_telemetry`, `sonare_engine_drain_meter_telemetry`.
///   The drain functions are single-consumer: drive them from one thread only.
SonareError sonare_engine_create(SonareEngine** out);
/// @brief Destroys an engine and everything it owns. NULL is a no-op. Neither thread may still be
///        using the handle.
void sonare_engine_destroy(SonareEngine* engine);

/// @brief Largest @p command_capacity the prepare entry points accept.
#define SONARE_ENGINE_MAX_COMMAND_CAPACITY 65536u
/// @brief Largest @p telemetry_capacity the prepare entry points accept.
/// @details Considerably lower than the command bound because the engine fans
///   this number out internally: the meter tap reserves this many records for
///   every metered lane (each track and bus lane plus master and monitor), so
///   the memory prepare() reserves grows by nearly two orders of magnitude
///   beyond the number supplied here. Sizing this for a host's drain interval
///   rather than for headroom is the intent; the default both other bindings
///   use is 1024.
#define SONARE_ENGINE_MAX_TELEMETRY_CAPACITY 16384u

/// @brief Prepares an engine, bounding its internal channel-planar scratch.
/// @details 0 is the library-default sentinel for every sized argument:
///          @p max_block_size 0 selects 128, @p command_capacity 0 selects 1024,
///          @p telemetry_capacity 0 selects 1024 and @p max_channels 0 selects 64.
///          A negative @p max_block_size or @p max_channels is refused. An
///          explicit capacity is rounded up to a power of two internally, so the
///          smallest queue is reached by passing a small explicit value such as
///          1 or 2.
///          @p command_capacity must not exceed @ref
///          SONARE_ENGINE_MAX_COMMAND_CAPACITY and @p telemetry_capacity must
///          not exceed @ref SONARE_ENGINE_MAX_TELEMETRY_CAPACITY; a larger
///          value returns SONARE_ERROR_INVALID_PARAMETER and leaves the engine
///          untouched.
///          Capture, instrument, PDC and monitor scratch is reserved for
///          @p max_channels (1..64) only: the host must not pass more channels
///          to process/render until it prepares again with a larger bound.
///          @p sample_rate must be in [8000, 384000] Hz; a rate outside it
///          returns SONARE_ERROR_INVALID_PARAMETER, as does a
///          @p max_block_size outside [1, 1048576] after the sentinel is applied.
/// @return SONARE_ERROR_INVALID_STATE when a bound instrument cannot prepare a
///         SysEx in the MIDI clips scheduled earlier; the engine is then
///         prepared, but its MIDI clip schedule has been cleared.
/// @return SONARE_ERROR_INVALID_STATE when an applied project timeline locks the
///         sample rate and @p sample_rate differs from it; the engine is left
///         untouched until the timeline's clips are cleared.
/// An attached live driver causes SONARE_ERROR_INVALID_STATE.
SonareError sonare_engine_prepare(SonareEngine* engine, int sample_rate, int max_block_size,
                                  size_t command_capacity, size_t telemetry_capacity,
                                  int max_channels);
/// @brief Queues a transport start at @p render_frame (-1 or a past nonnegative frame: the next
/// block head).
/// @return SONARE_ERROR_OUT_OF_MEMORY when the command queue is full.
/// Pass -1 for the next block head. Values below -1 are refused.
SonareError sonare_engine_play(SonareEngine* engine, int64_t render_frame);
/// @brief Queues a transport stop at @p render_frame (-1 or a past nonnegative frame: the next
/// block head).
/// @return SONARE_ERROR_OUT_OF_MEMORY when the command queue is full.
/// Pass -1 for the next block head. Values below -1 are refused.
SonareError sonare_engine_stop(SonareEngine* engine, int64_t render_frame);
/// @brief Queues a playhead move to @p timeline_sample.
/// @return @ref SONARE_ERROR_INVALID_PARAMETER for a negative @p timeline_sample.
/// Pass -1 for the next block head. Values below -1 are refused.
SonareError sonare_engine_seek_sample(SonareEngine* engine, int64_t timeline_sample,
                                      int64_t render_frame);
/// @brief Queues a playhead move to @p ppq quarter notes, applied at @p render_frame.
/// @return @ref SONARE_ERROR_INVALID_PARAMETER for a non-finite @p ppq or one outside [0, 1e12].
/// Pass -1 for the next block head. Values below -1 are refused.
SonareError sonare_engine_seek_ppq(SonareEngine* engine, double ppq, int64_t render_frame);
/// @brief Queues an integrated-loudness reset for the master meter.
/// @details The command clears integrated loudness at @p render_frame while
///   retaining momentary, short-term, and true-peak history.
/// Pass -1 for the next block head. Values below -1 are refused.
SonareError sonare_engine_reset_master_loudness_meter(SonareEngine* engine, int64_t render_frame);
/// @brief Queues a reset of every mixer and effect processor to its prepared state.
/// @details At @p render_frame (-1: the next block head) the lane, bus,
///   master, monitor and graph processors drop their tails, delay lines and
///   envelopes; automation is then applied at the transport position and every
///   smoother is snapped to its target, so playback queued after it starts from
///   the state an offline bounce starts from. Strips the host bound to the
///   engine are reset too. Instruments keep their state. Called while playing,
///   it cuts the running tails like a seek does.
/// @return @c SONARE_ERROR_OUT_OF_MEMORY when the command queue is full.
/// Pass -1 for the next block head. Values below -1 are refused.
SonareError sonare_engine_reset_processor_state(SonareEngine* engine, int64_t render_frame);
/// @brief Snaps every in-flight parameter ramp (engine-level smoothed params,
///   mixer lane fader/pan/gate, bus gains) to its target value.
/// @details Part of sonare_engine_prime_offline_parameters. On its own it only
///   snaps smoothers; it neither applies automation nor touches processor state.
///   Not safe concurrently with a running audio thread.
SonareError sonare_engine_settle_parameters(SonareEngine* engine);
/// @brief Runs the offline pre-roll that bounce and freeze run before rendering.
/// @details Applies every queued command, resets the mixer and effect processors
///   to their prepared state, adopts the published snapshots, resolves
///   automation and lane gates at the transport position and snaps every
///   smoother, all without rendering. A host driving sonare_engine_render_offline
///   calls it once before the first chunk. Not safe concurrently with a running
///   audio thread. @p block_size 0 selects the default offline block: 128, capped at the prepared
///   maximum block size; a negative value is refused.
/// @return @c SONARE_ERROR_INVALID_PARAMETER for a NULL engine or a channel
///   count or block size above the prepared maximum, @c SONARE_ERROR_INVALID_STATE when
///   the engine was never prepared.
/// An attached live driver causes SONARE_ERROR_INVALID_STATE.
SonareError sonare_engine_prime_offline_parameters(SonareEngine* engine, int num_channels,
                                                   int block_size);
/// @brief Reports the engine's processing latency in 1/256 samples.
/// @details The value the telemetry records carry as graph_latency_samples_q8.
SonareError sonare_engine_graph_latency_samples_q8(SonareEngine* engine, int* out_latency_q8);
/// @brief Reports the largest block sonare_engine_process accepts: the prepared
///        @p max_block_size, or the library default when 0 was passed.
/// @details @p out_max_block_size is written 0 first, and stays 0 before the engine is prepared.
SonareError sonare_engine_max_block_size(const SonareEngine* engine, int* out_max_block_size);
/// @brief Reports the longest audible tail after the last input, in samples.
/// @details An upper bound: the longest instrument tail plus the longest route
///   through lane strips (channel delay included), buses, sends, the graph and
///   the master strip. Insert terms end where a unit impulse stays below 1e-5;
///   instrument terms where the voice envelope falls below 1e-4.
///   An instrument lane whose patch is not known yet (a drum-kit lane or a
///   General MIDI program lane before any note sounds) contributes a conservative
///   worst-case bound; it narrows once a patch has sounded.
///   2147483647 means the tail is unbounded. Control-thread
///   only; must not run concurrently with process().
SonareError sonare_engine_tail_samples(SonareEngine* engine, int* out_tail_samples);
/// @brief Applies commands queued on an offline/control-only engine immediately.
/// @details For hosts that never call @ref sonare_engine_process (e.g. a
///   control-only mirror driving transport/automation state without rendering
///   audio): the realtime command ring is bounded, so queued commands must be
///   drained explicitly instead of relying on the next process() call to do it.
/// @warning Not safe concurrently with a running @ref sonare_engine_process.
SonareError sonare_engine_flush_control_commands(SonareEngine* engine);
/// @brief Snaps only the in-flight strip insert parameter ramps (track, bus and
///   master inserts) to their targets, leaving fader/pan ramps untouched.
/// @details For use after a structural replay (strip replacement followed by
///   restored insert values). Not safe concurrently with a running audio thread.
SonareError sonare_engine_settle_insert_parameters(SonareEngine* engine);
/// @brief Applies the queued commands already due at the current render frame,
///   keeping future-dated commands queued in their original order.
/// @details Control-only mirror counterpart of
///   @ref sonare_engine_flush_control_commands, which drains future commands too.
/// @warning Not safe concurrently with a running @ref sonare_engine_process.
SonareError sonare_engine_apply_commands_due_now_preserving_future(SonareEngine* engine);
/// @brief Sets a finite tempo in the range [1e-6, 100000] BPM.
/// @return @ref SONARE_ERROR_INVALID_PARAMETER when @p bpm is not finite or is outside that range.
SonareError sonare_engine_set_tempo(SonareEngine* engine, double bpm);
/// @brief Sets the time signature; @p numerator and @p denominator must be positive.
SonareError sonare_engine_set_time_signature(SonareEngine* engine, int numerator, int denominator);
/// @brief Installs a tempo map from @p segment_count ramp segments (control
///   thread only). Each segment needs a @c start_ppq in [0, 1e12] and a
///   @c bpm in [1e-6, 100000]; a non-zero @c end_bpm ramps to a value in the same
///   range. Passing zero as @c end_bpm keeps the segment constant. Passing zero
///   segments clears the map back to the single-tempo value. Sample positions are
///   derived internally. Of two segments at one @c start_ppq, the later-supplied
///   one takes effect.
SonareError sonare_engine_set_tempo_segments(SonareEngine* engine,
                                             const SonareProjectTempoSegment* segments,
                                             size_t segment_count);
/// @brief Installs a time-signature map from @p segment_count segments (control
///   thread only). Each segment needs a @c start_ppq in [0, 1e12] and a
///   positive @c numerator / @c denominator. Of two segments at one
///   @c start_ppq, the later-supplied one takes effect.
SonareError sonare_engine_set_time_signature_segments(
    SonareEngine* engine, const SonareProjectTimeSignatureSegment* segments, size_t segment_count);
/// @brief Converts a position in quarter notes to a timeline sample through the tempo map.
/// @return @ref SONARE_ERROR_INVALID_PARAMETER for a NULL @p out_sample, or a non-finite @p ppq or
///         one outside [0, 1e12].
SonareError sonare_engine_sample_at_ppq(SonareEngine* engine, double ppq, int64_t* out_sample);
/// @brief Sets the loop region in quarter notes and turns looping on (@p enabled non-zero) or off.
/// @return @ref SONARE_ERROR_INVALID_PARAMETER for a non-finite position or one outside [0, 1e12],
///         or for an enabled region whose @p end_ppq is not after @p start_ppq.
SonareError sonare_engine_set_loop(SonareEngine* engine, double start_ppq, double end_ppq,
                                   int enabled);
/// @brief Registers a parameter's metadata for automation UIs.
/// @details Control-thread only (allocates the name/unit string copies). Returns
///   @c SONARE_ERROR_INVALID_PARAMETER if @p info is NULL, the value range is
///   inverted, @c default_curve is outside [0, 3], @c id falls in the engine's
///   internally reserved parameter-id namespace (the engine-param and
///   insert-param automation ids), or a parameter with the same id is already
///   registered (duplicate ids are rejected, not replaced — clear and
///   re-register to change metadata). On rejection no backing strings are
///   retained, so repeated re-registration does not leak.
SonareError sonare_engine_add_parameter(SonareEngine* engine, const SonareParameterInfo* info);
/// @brief Removes all registered parameters and releases their backing strings.
/// @details Control-thread only. Use before re-registering a parameter id to
///   change its metadata (add() rejects duplicate ids). Automation lanes are
///   left in place, as they are by @ref sonare_engine_add_parameter: neither call
///   removes a lane. Not realtime-safe; do not call concurrently with
///   @ref sonare_engine_process.
SonareError sonare_engine_clear_parameters(SonareEngine* engine);
/// @brief Number of host-registered parameters (see @ref sonare_engine_add_parameter).
SonareError sonare_engine_parameter_count(SonareEngine* engine, size_t* out_count);
/// @brief Reads the metadata of the host-registered parameter at @p index.
/// @return @ref SONARE_ERROR_INVALID_PARAMETER for an out-of-range @p index.
SonareError sonare_engine_parameter_info_by_index(SonareEngine* engine, size_t index,
                                                  SonareParameterInfo* out);
/// @brief Reads metadata for @p id: a host-registered parameter (see
///   sonare_engine_add_parameter), or, when none matches, one of the engine's
///   reserved automation ids -- a hosted-instrument parameter, a mixer
///   fader/pan/width target, or a channel-strip insert parameter -- the same
///   ids setAutomationLane / setParameter accept in that namespace.
/// @details Reserved-id metadata is read from compiled-in defaults and the
///   insert catalog on the control thread, not from live audio-thread state:
///   an instrument's default is its unloaded patch, not whatever preset is
///   currently sounding. @c SONARE_ERROR_INVALID_PARAMETER for an id neither
///   table resolves, including an insert id on a strip bound externally
///   (bindTrackStrip / bindMixingStrip) rather than through
///   setTrackStrip / setMasterStrip, which carries no retained spec to
///   describe. @ref sonare_engine_parameter_count and
///   @ref sonare_engine_parameter_info_by_index enumerate host-registered
///   parameters only; reserved ids are answered here but never enumerated.
SonareError sonare_engine_parameter_info(SonareEngine* engine, uint32_t id,
                                         SonareParameterInfo* out);
/// @brief Replaces the automation lane driving @p param_id (control thread).
/// @details An empty lane (@p point_count == 0) leaves the target
///   undriven rather than snapping it to 0 or a default: once the audio
///   thread adopts the change, the target reverts to the last value
///   explicitly sent through @ref sonare_engine_set_parameter, or is left unchanged if no
///   such value was ever sent for @p param_id. This holds regardless of
///   whether the manual value or the lane clear reaches the audio thread
///   first. A mixer-namespace id (0x4D58xxxx) other than a master id names no
///   strip and is refused with @c SONARE_ERROR_INVALID_PARAMETER, as by
///   @ref sonare_engine_set_parameter; resolve ids with the
///   `sonare_engine_resolve_*_automation_id` functions (the master fader, pan and
///   width through @ref sonare_engine_resolve_master_automation_id).
SonareError sonare_engine_set_automation_lane(SonareEngine* engine, uint32_t param_id,
                                              const SonareAutomationPoint* points,
                                              size_t point_count);
/// @brief Number of automation lanes currently installed.
SonareError sonare_engine_automation_lane_count(SonareEngine* engine, size_t* out_count);
/// @brief Atomically replaces all realtime-engine markers.
/// @details Marker ids must be positive and unique, and PPQ positions must be
///   finite and non-negative. Key-signature markers read @c key_fifths, in
///   [-7, 7], and @c key_minor; a nonzero value in either field on another kind returns
///   @c SONARE_ERROR_INVALID_PARAMETER. An empty list clears the marker map. Any
///   invalid entry rejects the whole list and leaves the previous markers
///   byte-for-byte unchanged.
SonareError sonare_engine_set_markers(SonareEngine* engine, const SonareEngineMarker* markers,
                                      size_t marker_count);
/// @brief Number of markers currently set.
SonareError sonare_engine_marker_count(SonareEngine* engine, size_t* out_count);
/// @brief Reads the marker at @p index in the marker map.
/// @return @ref SONARE_ERROR_INVALID_PARAMETER for an out-of-range @p index.
SonareError sonare_engine_marker_by_index(SonareEngine* engine, size_t index,
                                          SonareEngineMarker* out);
/// @brief Reads the marker with id @p id.
/// @return @ref SONARE_ERROR_INVALID_PARAMETER when no marker has that id.
SonareError sonare_engine_marker(SonareEngine* engine, uint32_t id, SonareEngineMarker* out);
/// @brief Queues a playhead move to the marker @p marker_id, applied at @p render_frame.
/// Pass -1 for the next block head. Values below -1 are refused.
SonareError sonare_engine_seek_marker(SonareEngine* engine, uint32_t marker_id,
                                      int64_t render_frame);
/// @brief Enables looping between two markers.
/// @return @ref SONARE_ERROR_INVALID_PARAMETER when either marker is unknown or the end marker is
///         not after the start marker.
SonareError sonare_engine_set_loop_from_markers(SonareEngine* engine, uint32_t start_marker_id,
                                                uint32_t end_marker_id);
/// @brief Fills @p config with sizeof and the library defaults. A NULL @p config is ignored.
void sonare_engine_metronome_config_init(SonareEngineMetronomeConfig* config);
/// @brief Sets the metronome configuration.
/// @details @p config is started from @ref sonare_engine_metronome_config_init. Explicit click
///          lengths are limited to 384000 samples or one second. The engine clamps accepted
///          values further to one second at the prepared sample rate.
/// @return @ref SONARE_ERROR_INVALID_PARAMETER for a struct_size the init function did not set,
///         non-finite or negative gains, or a click length outside the documented ranges.
SonareError sonare_engine_set_metronome(SonareEngine* engine,
                                        const SonareEngineMetronomeConfig* config);
/// @brief Reads the current metronome configuration, struct_size included.
SonareError sonare_engine_metronome(SonareEngine* engine, SonareEngineMetronomeConfig* out);
/// @brief Returns the sample at which a count-in of @p bars bars starting at @p start_sample ends.
/// @details Counting starts at the beginning of the bar containing @p start_sample, so a
///          mid-bar start gets a short first bar. Every counted bar has the length of the time
///          signature in effect at @p start_sample; tempo changes apply through the tempo map.
///          Writes @p start_sample when @p bars <= 0.
/// @return @ref SONARE_ERROR_INVALID_PARAMETER for a negative @p start_sample.
SonareError sonare_engine_count_in_end_sample(SonareEngine* engine, int64_t start_sample, int bars,
                                              int64_t* out_sample);
/// @brief Fills @p clip with the library defaults: no source, gain 1, the length to the end of
///        the source, no fades, no warp. A NULL @p clip is ignored.
/// @details Allocates nothing and does not transfer ownership; every pointer it writes is NULL.
///          Through the macro below, which C and C++ callers reach by default, it initializes
///          sizeof(*clip) bytes with @ref sonare_engine_clip_init_sized. Called as a function (a
///          function pointer, or a binding that looks the symbol up by name) it fills the first
///          released size, 120 bytes, and sets struct_size to 120; the fields past it read as
///          their defaults. A binding that cannot expand the macro calls
///          sonare_engine_clip_init_sized(clip, sizeof) instead, as an array element must carry
///          the size of the element stride.
void sonare_engine_clip_init(SonareEngineClip* clip);
/// @brief Fills the first @p size bytes at @p clip as a clip with struct_size @p size: the
///        defaults up to the library's sizeof, zero past it.
/// @details Allocates nothing and does not transfer ownership; every pointer it writes is NULL.
///          @p size is a released size of SonareEngineClip, or above this header's sizeof up to
///          4096. Any other size writes struct_size 0 when @p size is at least 4, so the next
///          entry refuses the struct, and records SONARE_ERROR_INVALID_PARAMETER as the last
///          error; a NULL @p clip writes nothing and records the same.
void sonare_engine_clip_init_sized(SonareEngineClip* clip, size_t size);
/// Initializes the struct at @p p at the size the caller compiled against. @p p must point to a
/// SonareEngineClip; the macro does not apply to a void pointer.
#define sonare_engine_clip_init(p) sonare_engine_clip_init_sized((p), sizeof(*(p)))
/// @brief Replaces the whole clip set with @p clip_count clips (control thread).
/// @details Each clip is validated and its audio copied unless it names a page provider. A refused
///   clip returns its error and leaves the published set unchanged. @p clips may be NULL only when
///   @p clip_count is 0, which clears the set. The array's stride is clips[0].struct_size, and
///   every element must carry the same struct_size.
SonareError sonare_engine_set_clips(SonareEngine* engine, const SonareEngineClip* clips,
                                    size_t clip_count);
/// @brief Replaces the clip whose id is @p clip->id, or adds it when no clip has
///   that id, leaving every other clip as it was published.
/// @details Validates @p clip exactly as @ref sonare_engine_set_clips validates
///   each entry and copies its audio the same way; a refused clip leaves the
///   published set unchanged. Control-thread only.
SonareError sonare_engine_upsert_clip(SonareEngine* engine, const SonareEngineClip* clip);
/// @brief Removes the clip @p clip_id, leaving every other clip as it was published.
/// @return @ref SONARE_ERROR_INVALID_PARAMETER when no clip has that id.
SonareError sonare_engine_remove_clip(SonareEngine* engine, uint32_t clip_id);
/// @brief Number of clips in the published set.
SonareError sonare_engine_clip_count(SonareEngine* engine, size_t* out_count);
/// @brief Most lanes @ref sonare_engine_set_track_lanes accepts.
#define SONARE_ENGINE_MAX_TRACK_LANES 32u
/// @brief Replaces the configured track-lane order and membership.
/// @details A successful call may reorder existing track ids, remove track ids,
///   or add new ones. Track fader/pan and insert automation ids keep naming
///   their track across a reorder (see
///   @ref sonare_engine_resolve_track_lane_automation_id and
///   @ref sonare_engine_resolve_track_insert_automation_id); the ids of a
///   removed track stop applying, and its queued edits under them are dropped.
///   Positional lane targets -- the @p lane_index of
///   @ref sonare_engine_set_solo_mute -- address whichever track holds that
///   position after the call. Control-thread only; do not call concurrently
///   with @ref sonare_engine_process.
/// @return SONARE_ERROR_INVALID_PARAMETER for an invalid lane list (an unknown
///   output or send bus included; more than @ref SONARE_ENGINE_MAX_TRACK_LANES
///   lanes sets the last-error message "lane_count must be an integer in [0, 32]");
///   SONARE_ERROR_INVALID_STATE when the list is
///   valid but earlier configuration refuses it: added tracks whose fader/pan and
///   insert ids would not fit the automation id table, a retained clip delay past
///   the lane alignment ceiling, or a combined latency the lanes cannot align;
///   SONARE_ERROR_OUT_OF_MEMORY when an allocation fails (state unchanged);
///   SONARE_ERROR_NOT_SUPPORTED when mixing support is disabled or a lane's
///   declared source_channel_layout is not stereo. An undeclared layout value is invalid.
SonareError sonare_engine_set_track_lanes(SonareEngine* engine, const SonareEngineTrackLane* lanes,
                                          size_t lane_count);
/// @brief Replaces one track lane's sends, leaving its output bus, layout and
///   every other lane as published.
/// @details @p send_count 0 clears the lane's sends. The edited lane list goes
///   through @ref sonare_engine_set_track_lanes, so it is validated the same
///   way, automation ids keep naming their track, and a call with an unchanged
///   send list keeps the sends' in-flight level ramps (a changed list restarts
///   every send ramp on the lane). Control-thread only; do not call
///   concurrently with @ref sonare_engine_process.
/// @return SONARE_ERROR_INVALID_PARAMETER when @p track_id has no lane in the
///   published lane list (the last error names @p track_id),
///   or for a send list sonare_engine_set_track_lanes would refuse as invalid;
///   SONARE_ERROR_INVALID_STATE or SONARE_ERROR_OUT_OF_MEMORY where
///   sonare_engine_set_track_lanes would;
///   SONARE_ERROR_NOT_SUPPORTED when mixing support is disabled.
SonareError sonare_engine_set_track_sends(SonareEngine* engine, uint32_t track_id,
                                          const SonareEngineTrackSend* sends, size_t send_count);
/// @brief Sets one track lane's output bus, leaving its sends, layout and every
///   other lane as published.
/// @details @p output_bus_id 0 returns the lane to the master mix; any other
///   value must name a declared bus. Same validation, automation and threading
///   contract as @ref sonare_engine_set_track_sends.
/// @return As for @ref sonare_engine_set_track_sends.
SonareError sonare_engine_set_track_output_bus(SonareEngine* engine, uint32_t track_id,
                                               uint32_t output_bus_id);
/// @brief Routes the live input into @p track_id's lane, ahead of its strip, sends and fader.
/// @details The input reaches the lane as an instrument does: through the lane's strip inserts,
///   sends and fader, delayed to the compensated lane latency; master insert latency is not
///   compensated on this path. The first two input channels feed a stereo lane and the first
///   feeds a mono engine's lane; further channels stay out of it. Setting, clearing or moving
///   the input ramps its contribution over 5 ms (a move crossfades the two lanes). The dry input
///   monitor (@ref sonare_engine_set_input_monitor) is separate: with both on, dry and wet are
///   both heard. May be called before @ref sonare_engine_prepare and survives it; dropping the
///   track's lane through @ref sonare_engine_set_track_lanes clears it without a ramp.
///   Control-thread only; do not call concurrently with @ref sonare_engine_process.
/// @return SONARE_ERROR_INVALID_PARAMETER (subject track_id) when no published lane carries
///   @p track_id, leaving the input track as it was; SONARE_ERROR_NOT_SUPPORTED when mixing
///   support is disabled.
SonareError sonare_engine_set_input_track(SonareEngine* engine, uint32_t track_id);
/// @brief Stops routing the live input into a lane, ramping it out over 5 ms.
/// @details Clearing with no input track set is a no-op. Same threading contract as
///   @ref sonare_engine_set_input_track.
/// @return SONARE_ERROR_NOT_SUPPORTED when mixing support is disabled.
SonareError sonare_engine_clear_input_track(SonareEngine* engine);
/// @brief Reads the track the live input is routed into.
/// @param out_track_id Receives the track id, or 0 when none is set.
/// @param out_has_track Receives 1 when an input track is set, else 0.
/// @return SONARE_ERROR_NOT_SUPPORTED when mixing support is disabled (outputs zeroed).
SonareError sonare_engine_input_track(const SonareEngine* engine, uint32_t* out_track_id,
                                      int* out_has_track);
/// @brief Keys one insert of a lane strip from another lane's post-strip audio.
/// @details Sidechain for ducking/sidechainRouter inserts: the source lane's
///   post-strip, pre-fader audio feeds the insert's key input. Lanes are
///   processed in key order and the key is delay-compensated to the
///   destination strip input, so the result depends on neither the lane order
///   nor the block size. @p source_track_id 0 removes the binding. Rejects
///   (SONARE_ERROR_INVALID_PARAMETER, bindings unchanged) a source track that is
///   not declared, an @p insert_index the target strip does not have, a lane
///   keying itself and a binding that would close a cycle over the lane bindings;
///   rejects with SONARE_ERROR_INVALID_STATE (bindings unchanged) a full binding
///   table and a key latency past the alignment ceiling, and with
///   SONARE_ERROR_OUT_OF_MEMORY an allocation failure while planning the
///   delays. Control-thread only; must
///   not be called concurrently with @ref sonare_engine_process.
SonareError sonare_engine_set_lane_sidechain(SonareEngine* engine, uint32_t track_id,
                                             unsigned int insert_index, uint32_t source_track_id);
/// @brief Reports whether sonare_engine_set_lane_sidechain would accept a binding.
/// @details Changes nothing. @p out_refusal receives a SonareSidechainRefusal;
///   SONARE_SIDECHAIN_REFUSAL_NONE means the setter would accept it. Same
///   threading contract as the setter.
/// @return @c SONARE_ERROR_NOT_SUPPORTED when mixing support is disabled, with
///   @p out_refusal set to SONARE_SIDECHAIN_REFUSAL_INVALID_TARGET.
SonareError sonare_engine_can_set_lane_sidechain(SonareEngine* engine, uint32_t track_id,
                                                 unsigned int insert_index,
                                                 uint32_t source_track_id, int* out_refusal);

/// @brief Configure realtime engine buses: layout, fader, output and sends.
/// @details Replaces the whole bus list. Rejects (SONARE_ERROR_INVALID_PARAMETER,
///   state unchanged) an output or send naming an undeclared bus or the bus
///   itself, and a cycle through outputs, sends or bus-sourced sidechain keys.
///   Rejects with SONARE_ERROR_INVALID_STATE (state unchanged) a surround layout
///   for a bus whose earlier pan or width is not the default, the removal of a bus
///   a track lane's output or send still names, added buses whose fader ids would
///   not fit the automation id table, and a combined latency past the alignment
///   ceiling. SONARE_ERROR_OUT_OF_MEMORY when an allocation fails (state
///   unchanged). Bus fader and insert automation ids keep naming their
///   bus across a reorder (see @ref sonare_engine_resolve_bus_automation_id and
///   @ref sonare_engine_resolve_bus_insert_automation_id); the ids of a removed
///   bus stop applying, and its queued edits under them are dropped.
///   Control-thread only; must not run concurrently with process().
SonareError sonare_engine_set_track_buses(SonareEngine* engine, const SonareEngineBus* buses,
                                          size_t bus_count);

/// @brief Keys one insert of a bus strip from a track lane or another bus.
/// @details @p source_kind is a SonareSidechainSourceKind; @p source_id is a
///   track id or bus id, and 0 removes the binding. The key is taken before the
///   source's lane fader or bus gain_db and is delay-compensated to the keyed
///   bus. Rejects (SONARE_ERROR_INVALID_PARAMETER) an undeclared bus or source,
///   an out-of-range insert index, a bus keying itself, and a bus source that
///   would form a cycle; rejects with SONARE_ERROR_INVALID_STATE a full binding
///   table and a key latency past the alignment ceiling, and with
///   SONARE_ERROR_OUT_OF_MEMORY an allocation failure while planning the
///   delays. Control-thread only; must not
///   run concurrently with process().
SonareError sonare_engine_set_bus_sidechain(SonareEngine* engine, uint32_t bus_id,
                                            unsigned int insert_index, int source_kind,
                                            uint32_t source_id);

/// @brief Keys one insert of the master strip from a track lane or a bus.
/// @details @p insert_index counts the master strip's pre-fader inserts first,
///   then its post-fader inserts, as the other master insert setters do. Same
///   source rules, return codes and threading contract as
///   sonare_engine_set_bus_sidechain. The setter acts on the engine's default
///   master strip; a later sonare_engine_set_master_strip_json replaces it
///   wholesale and the first one starts on its values.
SonareError sonare_engine_set_master_sidechain(SonareEngine* engine, unsigned int insert_index,
                                               int source_kind, uint32_t source_id);
/// @brief Reports whether sonare_engine_set_bus_sidechain would accept a binding.
/// @details Changes nothing; see sonare_engine_can_set_lane_sidechain.
SonareError sonare_engine_can_set_bus_sidechain(SonareEngine* engine, uint32_t bus_id,
                                                unsigned int insert_index, int source_kind,
                                                uint32_t source_id, int* out_refusal);
/// @brief Reports whether sonare_engine_set_master_sidechain would accept a binding.
/// @details Changes nothing; see sonare_engine_can_set_lane_sidechain.
SonareError sonare_engine_can_set_master_sidechain(SonareEngine* engine, unsigned int insert_index,
                                                   int source_kind, uint32_t source_id,
                                                   int* out_refusal);

/// @brief Configure a bus strip from one bus's settings.
/// @details The bus must already exist via sonare_engine_set_track_buses. @p settings_json is
///          one bare bus object, the shape a mixer scene holds at `buses[i]`
///          (`$defs/bus` in schemas/mixer-scene.schema.json), so an element taken from what
///          @ref sonare_mixer_to_scene_json writes can be handed back. Every refusal of it,
///          malformed JSON and an unknown key included, is SONARE_ERROR_INVALID_PARAMETER
///          naming its path under `settings`, e.g. `unknown key settings.faderDB`; a whole
///          scene is refused by its own keys (`unknown key settings.buses`).
/// @return SONARE_ERROR_INVALID_PARAMETER for an unknown bus or settings the bus
///   cannot take; SONARE_ERROR_INVALID_STATE when a rebuilt insert chain would not
///   fit the automation id table or its latency cannot be aligned;
///   SONARE_ERROR_OUT_OF_MEMORY when an allocation fails (state unchanged).
SonareError sonare_engine_set_bus_strip_json(SonareEngine* engine, uint32_t bus_id,
                                             const char* settings_json);
/// @brief Builds an engine-owned ChannelStrip for @p track_id from one strip's settings.
/// @details @p settings_json is one bare strip object, the shape a mixer scene holds at
///          `strips[i]` (`$defs/strip` in schemas/mixer-scene.schema.json), refused as for
///          @ref sonare_engine_set_bus_strip_json. This is a control-thread structural
///          mutation; do not call concurrently with @ref sonare_engine_process.
/// @return SONARE_ERROR_INVALID_PARAMETER for settings that cannot be built;
///   SONARE_ERROR_INVALID_STATE when the strip table is full, a rebuilt insert
///   chain would not fit the automation id table, or the lanes cannot align the
///   new latency; SONARE_ERROR_OUT_OF_MEMORY when an allocation fails (state
///   unchanged).
SonareError sonare_engine_set_track_strip_json(SonareEngine* engine, uint32_t track_id,
                                               const char* settings_json);
/// @brief Sets one embedded EQ band on an engine-owned track strip.
/// @details @p band_json is one band object, refused as @ref sonare_eq_set_band refuses it.
///          Control-thread mutation; do not call concurrently with @ref sonare_engine_process.
SonareError sonare_engine_set_track_strip_eq_band_json(SonareEngine* engine, uint32_t track_id,
                                                       int band_index, const char* band_json);
/// @brief Toggles bypass for a track strip insert by combined pre/post insert index.
/// @details Control-thread mutation; do not call concurrently with @ref sonare_engine_process.
SonareError sonare_engine_set_track_strip_insert_bypassed(SonareEngine* engine, uint32_t track_id,
                                                          unsigned int insert_index, int bypassed,
                                                          int reset_on_bypass);
/// @brief Builds an engine-owned master ChannelStrip from one strip's settings.
/// @details @p settings_json is one bare strip object, as for
///          @ref sonare_engine_set_track_strip_json. This is a control-thread structural
///          mutation; do not call concurrently with @ref sonare_engine_process.
/// @return SONARE_ERROR_INVALID_PARAMETER for settings that cannot be built;
///   SONARE_ERROR_INVALID_STATE when a rebuilt insert chain would not fit the
///   automation id table or the mixer cannot align its latency;
///   SONARE_ERROR_OUT_OF_MEMORY when an allocation fails (state unchanged).
SonareError sonare_engine_set_master_strip_json(SonareEngine* engine, const char* settings_json);
/// @brief Sets one embedded EQ band on an engine-owned master strip.
/// @details @p band_json is one band object, refused as @ref sonare_eq_set_band refuses it.
///          Control-thread mutation; do not call concurrently with @ref sonare_engine_process.
///          The setter acts on the engine's default master strip; a later
///          @ref sonare_engine_set_master_strip_json replaces it wholesale and the first one
///          starts on its values.
SonareError sonare_engine_set_master_strip_eq_band_json(SonareEngine* engine, int band_index,
                                                        const char* band_json);
/// @brief Toggles bypass for a master strip insert by combined pre/post insert index.
/// @details Control-thread mutation; do not call concurrently with @ref sonare_engine_process.
///   The setter acts on the engine's default master strip; a later
///   @ref sonare_engine_set_master_strip_json replaces it wholesale and the first one
///   starts on its values.
SonareError sonare_engine_set_master_strip_insert_bypassed(SonareEngine* engine,
                                                           unsigned int insert_index, int bypassed,
                                                           int reset_on_bypass);
/// @brief Sets one embedded EQ band on an engine-owned bus strip.
/// @details @p band_json is one band object, refused as @ref sonare_eq_set_band refuses it.
///   @p bus_id must already exist via sonare_engine_set_track_buses. Control-thread
///   mutation; do not call concurrently with @ref sonare_engine_process.
SonareError sonare_engine_set_bus_strip_eq_band_json(SonareEngine* engine, uint32_t bus_id,
                                                     int band_index, const char* band_json);
/// @brief Toggles bypass for a bus strip insert by insert index.
/// @details @p bus_id must already exist via sonare_engine_set_track_buses and
///   carry a strip configured by sonare_engine_set_bus_strip_json. Control-thread
///   mutation; do not call concurrently with @ref sonare_engine_process. Returns
///   SONARE_ERROR_INVALID_PARAMETER if the bus or insert is unknown.
SonareError sonare_engine_set_bus_strip_insert_bypassed(SonareEngine* engine, uint32_t bus_id,
                                                        unsigned int insert_index, int bypassed,
                                                        int reset_on_bypass);
/// @brief Realtime change of one track-strip insert parameter, addressed by the
///        processor's JSON-key parameter name.
/// @details @p param_name is the key of an entry @ref sonare_mastering_insert_param_info
///   returns with a non-null `id` (the entry also gives the param's `rtSafe` flag;
///   an entry with a null `id` is construction-only and is refused here). The name is resolved to
///   the integer param_id on the control thread and applied at the next block head via the realtime
///   command queue, so this is safe to call during playback without rebuilding the strip. @p
///   insert_index addresses the combined pre/post insert sequence. Returns
///   SONARE_ERROR_INVALID_PARAMETER if the track, insert, or name is unknown, or the param is not
///   realtime-safe. Returns SONARE_ERROR_OUT_OF_MEMORY when the command queue is full (temporary
///   back-pressure); track/insert/param indices must each fit in 8 bits.
SonareError sonare_engine_set_track_strip_insert_param_by_name(SonareEngine* engine,
                                                               uint32_t track_id,
                                                               unsigned int insert_index,
                                                               const char* param_name, float value);
/// @brief Realtime change of one master-strip insert parameter by JSON-key name.
/// @details Master-strip counterpart of @ref sonare_engine_set_track_strip_insert_param_by_name.
///   The setter acts on the engine's default master strip; a later
///   @ref sonare_engine_set_master_strip_json replaces it wholesale and the first one
///   starts on its values.
SonareError sonare_engine_set_master_strip_insert_param_by_name(SonareEngine* engine,
                                                                unsigned int insert_index,
                                                                const char* param_name,
                                                                float value);
/// @brief Realtime change of one bus-strip insert parameter by JSON-key name.
/// @details Bus-strip counterpart of @ref sonare_engine_set_track_strip_insert_param_by_name.
///   @p bus_id must already exist via sonare_engine_set_track_buses and carry a
///   strip configured by sonare_engine_set_bus_strip_json. Returns
///   SONARE_ERROR_INVALID_PARAMETER if the bus, insert, or name is unknown;
///   SONARE_ERROR_OUT_OF_MEMORY if the command queue is full.
SonareError sonare_engine_set_bus_strip_insert_param_by_name(SonareEngine* engine, uint32_t bus_id,
                                                             unsigned int insert_index,
                                                             const char* param_name, float value);
/// @brief Applies one track-strip insert parameter by JSON-key name on the
///        calling (engine-owning) thread, bypassing the command queue.
/// @details The value retargets the insert's parameter smoother exactly as a
///   queued edit would, and is recorded as the parameter's manual base. An
///   unresolved well-formed target or construction-only parameter returns success with
///   @p out_applied set to 0. A zero track or bus id, an empty name or a non-finite
///   value is invalid. Not safe concurrently with
///   @ref sonare_engine_process.
SonareError sonare_engine_apply_track_strip_insert_param_by_name_now(SonareEngine* engine,
                                                                     uint32_t track_id,
                                                                     unsigned int insert_index,
                                                                     const char* param_name,
                                                                     float value, int* out_applied);
/// @brief Master-strip counterpart of
///        @ref sonare_engine_apply_track_strip_insert_param_by_name_now.
SonareError sonare_engine_apply_master_strip_insert_param_by_name_now(SonareEngine* engine,
                                                                      unsigned int insert_index,
                                                                      const char* param_name,
                                                                      float value,
                                                                      int* out_applied);
/// @brief Bus-strip counterpart of
///        @ref sonare_engine_apply_track_strip_insert_param_by_name_now.
SonareError sonare_engine_apply_bus_strip_insert_param_by_name_now(SonareEngine* engine,
                                                                   uint32_t bus_id,
                                                                   unsigned int insert_index,
                                                                   const char* param_name,
                                                                   float value, int* out_applied);
/// @brief Restores a retained track-strip insert value exactly, without a ramp.
/// @details Retires any in-flight smoother for the parameter, applies @p value
///   directly, and records it as the manual base. Used to replay retained edits
///   after @ref sonare_engine_set_track_strip_json replaced the strip. Returns
///   SONARE_ERROR_INVALID_PARAMETER if the track, insert, or name is unknown.
///   Not safe concurrently with @ref sonare_engine_process.
SonareError sonare_engine_restore_track_strip_insert_param_by_name(SonareEngine* engine,
                                                                   uint32_t track_id,
                                                                   unsigned int insert_index,
                                                                   const char* param_name,
                                                                   float value);
/// @brief Master-strip counterpart of
///        @ref sonare_engine_restore_track_strip_insert_param_by_name.
/// @details The setter acts on the engine's default master strip; a later
///   @ref sonare_engine_set_master_strip_json replaces it wholesale and the first one
///   starts on its values.
SonareError sonare_engine_restore_master_strip_insert_param_by_name(SonareEngine* engine,
                                                                    unsigned int insert_index,
                                                                    const char* param_name,
                                                                    float value);
/// @brief Bus-strip counterpart of
///        @ref sonare_engine_restore_track_strip_insert_param_by_name.
SonareError sonare_engine_restore_bus_strip_insert_param_by_name(SonareEngine* engine,
                                                                 uint32_t bus_id,
                                                                 unsigned int insert_index,
                                                                 const char* param_name,
                                                                 float value);
/// @brief Forgets the remembered manual insert-parameter values of one track
///        strip and discards its queued insert edits.
/// @details Call before @ref sonare_engine_set_track_strip_json replaces the
///   strip when its old values must not carry over; afterwards a released
///   automation lane returns to the value the insert was built with. The strip
///   setter never does this itself, because a queued edit may already target
///   the new chain and only the caller knows which chain it was resolved on.
///   Returns
///   SONARE_ERROR_INVALID_PARAMETER if the track is not a published lane. Not
///   safe concurrently with @ref sonare_engine_process.
SonareError sonare_engine_clear_track_insert_parameter_bases(SonareEngine* engine,
                                                             uint32_t track_id);
/// @brief Master-strip counterpart of
///        @ref sonare_engine_clear_track_insert_parameter_bases.
SonareError sonare_engine_clear_master_insert_parameter_bases(SonareEngine* engine);
/// @brief Bus-strip counterpart of @ref sonare_engine_clear_track_insert_parameter_bases.
/// @details Also accepts a bus identity that was already removed, covering
///   every selector the identity held across remove/re-add.
SonareError sonare_engine_clear_bus_insert_parameter_bases(SonareEngine* engine, uint32_t bus_id);
/// @brief Reads the immutable construction value of a resolved insert parameter.
/// @details Control-thread read-only query. The output is untouched when the
///   engine, id, or processor is invalid.
SonareError sonare_engine_insert_parameter_constructed_value(SonareEngine* engine,
                                                             uint32_t param_id, float* out_value);
/// @brief Resolves a track-lane insert parameter to its reserved automation id.
/// @details The returned id can be driven over time with
///   @ref sonare_engine_set_automation_lane (a PPQ breakpoint lane) or set once
///   with @ref sonare_engine_set_parameter.
///   Track fader/pan ids, bus fader ids and track, bus and master insert ids
///   share one lifetime rule: an id names the strip by identity and, for an insert, the
///   kind of processor in its slot (for `effects.gsEfx`, its EFX type too), so
///   it survives lane and bus reorders and the removal of other strips, and
///   stays valid until its track or bus is removed or its slot comes to hold
///   another kind of processor. After that it applies nothing (an unknown
///   target), its queued edits and stored bases are dropped, and it is never
///   reissued; resolve again for the new track, bus or processor. Every
///   configured track lane, bus and slot gets its id when the mixer is
///   configured, so resolving never allocates; the id table holds 8192 entries
///   (one per track lane, one per bus and one per slot) for the engine's
///   lifetime, and a strip, bus or lane change that would exceed it is refused
///   with SONARE_ERROR_INVALID_STATE (a rebuild that keeps every slot's kind
///   needs no new entry). Returns SONARE_ERROR_INVALID_PARAMETER if the
///   track, insert, or name is unknown (and sets @p out_id to 0).
///
///   This trio is how a mastering processor gets time-varying automation: the
///   `eq.*`, `dynamics.*`, `saturation.*`, `spectral.*`, `stereo.*`,
///   `maximizer.*` and `multiband.*` processors are all available as strip
///   inserts, so placing one on a strip and resolving its parameter here drives
///   it at audio-block precision, live and offline alike. The whole-signal stages of the offline
///   mastering chain that have no insert form (`repair.declick`, `repair.declip`,
///   `repair.trimSilence`, `loudness`, and the match stages) have no automation id: they buffer the
///   entire signal by construction and do not run on the realtime path. The four realtime repair
///   inserts (`repair.decrackle`, `repair.dehum`, `repair.denoiseClassical`,
///   `repair.dereverbClassical`) load into a strip, but every one of their parameters is
///   construction-only and an edit needs a strip replacement.
/// @return SONARE_ERROR_INVALID_PARAMETER for an unresolved target. A resolved target
///   returns SONARE_OK and writes its id in @p out_id. Failure clears a supplied output to 0.
SonareError sonare_engine_resolve_track_insert_automation_id(SonareEngine* engine,
                                                             uint32_t track_id,
                                                             unsigned int insert_index,
                                                             const char* param_name,
                                                             uint32_t* out_id);
/// @brief Resolves a track lane's fader or pan to its reserved automation id.
/// @details @p param_name is `faderDb` (dB) or `pan` (-1..1). Same lifetime
///   rule as @ref sonare_engine_resolve_track_insert_automation_id: the id
///   names the track, not its lane position, so it keeps driving that track
///   across @ref sonare_engine_set_track_lanes reorders and fails as an unknown
///   target once the track is removed. Returns SONARE_ERROR_INVALID_PARAMETER
///   if the track has no lane or the name is neither (and sets @p out_id to 0);
///   SONARE_ERROR_NOT_SUPPORTED when mixing support is disabled.
SonareError sonare_engine_resolve_track_lane_automation_id(SonareEngine* engine, uint32_t track_id,
                                                           const char* param_name,
                                                           uint32_t* out_id);
/// @brief Resolves a bus's fader to its reserved automation id.
/// @details @p param_name is `faderDb` (dB). Same lifetime rule as
///   @ref sonare_engine_resolve_track_insert_automation_id: the id names the
///   bus, not its position in the bus list, so it keeps driving that bus across
///   @ref sonare_engine_set_track_buses reorders and the removal of other buses,
///   and fails as an unknown target once the bus is removed. Returns
///   SONARE_ERROR_INVALID_PARAMETER if the bus is not configured or the name is
///   not `faderDb` (and sets @p out_id to 0); SONARE_ERROR_NOT_SUPPORTED when
///   mixing support is disabled.
SonareError sonare_engine_resolve_bus_automation_id(SonareEngine* engine, uint32_t bus_id,
                                                    const char* param_name, uint32_t* out_id);
/// @brief Resolves a master-strip control to its reserved automation id.
/// @details @p param_name is `faderDb` (dB), `pan` (-1..1) or `width` (0..2). The
///   id names the master strip, which always exists, so it never goes stale.
///   Returns SONARE_ERROR_INVALID_PARAMETER if the name is none of the three (and
///   sets @p out_id to 0); SONARE_ERROR_NOT_SUPPORTED when mixing support is
///   disabled.
SonareError sonare_engine_resolve_master_automation_id(SonareEngine* engine, const char* param_name,
                                                       uint32_t* out_id);
/// @brief Resolves a master-strip insert parameter to its reserved automation id.
/// @details Master-strip counterpart of
///   @ref sonare_engine_resolve_track_insert_automation_id. It resolves against the
///   engine's default master strip until sonare_engine_set_master_strip_json replaces it.
/// An unresolved target returns SONARE_ERROR_INVALID_PARAMETER and clears a supplied @p out_id to
/// 0.
SonareError sonare_engine_resolve_master_insert_automation_id(SonareEngine* engine,
                                                              unsigned int insert_index,
                                                              const char* param_name,
                                                              uint32_t* out_id);
/// @brief Resolves a bus-strip insert parameter to its reserved automation id.
/// @details Bus-strip counterpart of
///   @ref sonare_engine_resolve_track_insert_automation_id.
/// An unresolved target returns SONARE_ERROR_INVALID_PARAMETER and clears a supplied @p out_id to
/// 0.
SonareError sonare_engine_resolve_bus_insert_automation_id(SonareEngine* engine, uint32_t bus_id,
                                                           unsigned int insert_index,
                                                           const char* param_name,
                                                           uint32_t* out_id);
/// @brief Realtime change of a track lane strip's pan position.
/// @details Control-thread mutation; glitch-free (atomic). Returns
///   SONARE_ERROR_INVALID_PARAMETER if @p track_id has no bound lane strip or
///   @p pan is not finite or outside [-1, 1]. The pan mode is unchanged; use
///   @ref sonare_engine_set_track_strip_pan_mode to switch modes.
SonareError sonare_engine_set_track_strip_pan(SonareEngine* engine, uint32_t track_id, float pan);
/// @brief Realtime change of a track lane strip's pan law.
/// @details @p pan_law uses SonarePanLaw (0=-3 dB, 1=-4.5 dB, 2=-6 dB, 3=linear).
///   Control-thread mutation; glitch-free. Returns SONARE_ERROR_INVALID_PARAMETER
///   if the track has no bound lane strip or @p pan_law is unknown.
SonareError sonare_engine_set_track_strip_pan_law(SonareEngine* engine, uint32_t track_id,
                                                  int pan_law);
/// @brief Realtime change of a track lane strip's pan mode.
/// @details @p pan_mode uses SonarePanMode (0=balance, 1=stereo pan, 2=dual pan).
///   Control-thread mutation; glitch-free. Returns SONARE_ERROR_INVALID_PARAMETER
///   if the track has no bound lane strip or @p pan_mode is unknown.
SonareError sonare_engine_set_track_strip_pan_mode(SonareEngine* engine, uint32_t track_id,
                                                   int pan_mode);
/// @brief Realtime change of a track lane strip's dual-pan left/right positions.
/// @details Both positions are in [-1, 1]. Takes effect under pan mode dual pan.
///   Control-thread mutation; glitch-free. Returns SONARE_ERROR_INVALID_PARAMETER
///   if the track has no bound lane strip or a position is not finite.
SonareError sonare_engine_set_track_strip_dual_pan(SonareEngine* engine, uint32_t track_id,
                                                   float left_pan, float right_pan);
/// @brief Realtime change of a track lane strip's surround pan position.
/// @details Applies when the lane feeds a destination wider than two channels
///   (5.1 / 7.1 bus or master); a stereo destination ignores it. Fields follow
///   @ref SonareSurroundPan: azimuth must be in [-180, 180] and divergence and lfe in
///   [0, 1] (refused, never clamped). Control-thread
///   mutation; glitch-free (atomic; a constant-power 5 ms one-pole glide). Returns
///   SONARE_ERROR_INVALID_PARAMETER if @p track_id has no bound lane strip,
///   @p pan is NULL, a field is not finite, or azimuth / divergence / lfe is out of range.
SonareError sonare_engine_set_track_strip_surround_pan(SonareEngine* engine, uint32_t track_id,
                                                       const SonareSurroundPan* pan);
/// @brief Realtime change of a bus strip's pan position.
/// @details Control-thread mutation; glitch-free (atomic). Returns
///   SONARE_ERROR_INVALID_PARAMETER if @p bus_id is unknown, the bus carries
///   more than two channels, or @p pan is not finite or outside [-1, 1]. The pan mode is
///   unchanged; use @ref sonare_engine_set_bus_strip_pan_mode to switch modes.
SonareError sonare_engine_set_bus_strip_pan(SonareEngine* engine, uint32_t bus_id, float pan);
/// @brief Realtime change of a bus strip's pan law.
/// @details @p pan_law uses SonarePanLaw (0=-3 dB, 1=-4.5 dB, 2=-6 dB, 3=linear).
///   Control-thread mutation; glitch-free. Returns SONARE_ERROR_INVALID_PARAMETER
///   if @p bus_id is unknown, the bus carries more than two channels, or
///   @p pan_law is unknown.
SonareError sonare_engine_set_bus_strip_pan_law(SonareEngine* engine, uint32_t bus_id, int pan_law);
/// @brief Realtime change of a bus strip's pan mode.
/// @details @p pan_mode uses SonarePanMode (0=balance, 1=stereo pan, 2=dual pan).
///   Control-thread mutation; glitch-free. Returns SONARE_ERROR_INVALID_PARAMETER
///   if @p bus_id is unknown, the bus carries more than two channels, or
///   @p pan_mode is unknown.
SonareError sonare_engine_set_bus_strip_pan_mode(SonareEngine* engine, uint32_t bus_id,
                                                 int pan_mode);
/// @brief Realtime change of a bus strip's dual-pan left/right positions.
/// @details Both positions are in [-1, 1]. Takes effect under pan mode dual pan.
///   Control-thread mutation; glitch-free. Returns SONARE_ERROR_INVALID_PARAMETER
///   if @p bus_id is unknown, the bus carries more than two channels, or a
///   position is not finite.
SonareError sonare_engine_set_bus_strip_dual_pan(SonareEngine* engine, uint32_t bus_id,
                                                 float left_pan, float right_pan);
/// @brief Realtime change of a track lane strip's alignment delay.
/// @details @p delay_samples is a non-negative whole-sample delay that moves this
///   lane later relative to every other lane. It is not latency: PDC does not
///   compensate it and the reported graph latency is unchanged. Treat it as a
///   structural change (do not call concurrently with @ref sonare_engine_process).
///   Returns SONARE_ERROR_INVALID_PARAMETER if the track has no bound lane strip or
///   @p delay_samples is outside [0, 192000].
SonareError sonare_engine_set_track_strip_channel_delay_samples(SonareEngine* engine,
                                                                uint32_t track_id,
                                                                int delay_samples);
/// @brief Creates a provider of audio pages for a clip whose samples the host streams in.
/// @param num_channels Channel count of the source audio.
/// @param num_samples Length of the source audio in frames.
/// @param page_frames Frames per page.
/// @note Release @p out_provider with @ref sonare_clip_page_provider_destroy; it is a handle, not a
///       sonare_free_* buffer.
SonareError sonare_clip_page_provider_create(int num_channels, int64_t num_samples,
                                             int64_t page_frames,
                                             SonareClipPageProvider** out_provider);
/// @brief Destroys a page provider and the pages it holds. NULL is a no-op.
void sonare_clip_page_provider_destroy(SonareClipPageProvider* provider);
/// @brief Copies one page of source audio into the provider, replacing any page already resident.
/// @details @p num_channels must equal the provider's channel count and @p frames the page's length
///   (the full page length, or the remainder for the last page). Every channel pointer must be
///   non-NULL. The data is copied, so @p channels may be freed after the call.
/// @return SONARE_ERROR_INVALID_PARAMETER for a NULL provider or channel, a page outside the
///   source, or a mismatched channel or frame count.
SonareError sonare_clip_page_provider_supply(SonareClipPageProvider* provider, int64_t page_index,
                                             const float* const* channels, int num_channels,
                                             int64_t frames);
/// @brief Drops one resident page so the audio thread reports it missing again.
/// @return SONARE_ERROR_INVALID_PARAMETER for a NULL provider or a page outside the source.
SonareError sonare_clip_page_provider_clear(SonareClipPageProvider* provider, int64_t page_index);
/// @brief Takes the oldest queued clip-page request, if any (control thread).
/// @param out_request Receives the request; zeroed when none is queued.
/// @param out_has_request Receives 1 when a request was taken, else 0.
SonareError sonare_engine_pop_clip_page_request(SonareEngine* engine,
                                                SonareClipPageRequest* out_request,
                                                int* out_has_request);
/// @brief Number of clip-page requests dropped because the bounded queue was full.
/// @details Advisory telemetry; monotonic within a prepared session and reset by
///   @ref sonare_engine_prepare. A non-zero count means the host is draining
///   @ref sonare_engine_pop_clip_page_request too slowly and some pages were
///   never asked for, so their reads produced silence.
SonareError sonare_engine_clip_page_request_overflow_count(const SonareEngine* engine,
                                                           uint64_t* out_count);
/// @brief Number of failed time-stretch voice acquisitions that fell back to resampling.
/// @details Advisory telemetry; monotonic within a prepared session and reset by
///   @ref sonare_engine_prepare. Only @ref sonare_engine_warp_voice_capacity
///   stretcher voices exist, so a project with more overlapping @c kTimeStretch
///   clips than voices plays some of them pitch-shifted instead -- except at
///   capacity 0, a deliberate "stretch disabled" choice that never counts here.
///   A non-zero count is the only way to detect that degradation.
SonareError sonare_engine_warp_stretch_overflow_count(const SonareEngine* engine,
                                                      uint64_t* out_count);
/// @brief Largest @p voices @ref sonare_engine_set_warp_voice_capacity accepts.
#define SONARE_ENGINE_MAX_WARP_VOICES 64u
/// @brief Sets the number of concurrent time-stretch voices.
/// @details Voices must be in `[0, 64]` (@ref SONARE_ENGINE_MAX_WARP_VOICES); a
///   larger value returns @ref SONARE_ERROR_INVALID_PARAMETER and leaves the
///   capacity unchanged. Default is 8. Capacity 0 disables time-stretch, so
///   every warped clip plays resampled instead and none of that counts toward
///   @ref sonare_engine_warp_stretch_overflow_count. A change applied while
///   @ref sonare_engine_process is running rebuilds the voice pool immediately;
///   any clip stretching through a voice at that moment restarts its WSOLA
///   state rather than carrying it over. Control thread only.
SonareError sonare_engine_set_warp_voice_capacity(SonareEngine* engine, uint32_t voices);
/// @brief Reads the current time-stretch voice capacity.
/// @details Returns the value most recently accepted by
///   @ref sonare_engine_set_warp_voice_capacity, or the default (8) if it was
///   never called. Control thread.
SonareError sonare_engine_warp_voice_capacity(SonareEngine* engine, uint32_t* out_voices);
/// @brief Sets the clip-page look-ahead window in timeline frames.
/// @details The clip player reports the pages it is ABOUT TO read that are not
///   resident yet, so a streaming host can service them before the audio thread
///   reaches them. Without look-ahead a page miss is only reported after the
///   read already produced silence, which costs one block of silence at every
///   page boundary the host has not primed — the reason a sliding-window
///   streamer cannot keep a live playhead fed by miss reports alone.
///
///   Look-ahead requests are drained through the same
///   @ref sonare_engine_pop_clip_page_request queue and are queued AFTER the
///   block's genuine misses, so a host that keeps only the newest request per
///   clip tracks the look-ahead frontier.
///
///   @ref sonare_engine_prepare defaults this to half a second at the engine's
///   sample rate. 0 disables the look-ahead. A clip whose pages are all
///   resident produces no requests at all, with or without look-ahead.
///   Safe to call while audio is running.
SonareError sonare_engine_set_clip_page_prefetch_frames(SonareEngine* engine, int64_t frames);
/// @brief Reads back the clip-page look-ahead window in timeline frames.
SonareError sonare_engine_clip_page_prefetch_frames(SonareEngine* engine, int64_t* out_frames);
/// @brief Sets the caller-owned buffer capture records into.
/// @return SONARE_ERROR_INVALID_PARAMETER for a NULL buffer or channel, a channel count outside
///         [1, 64], or a non-positive capacity.
SonareError sonare_engine_set_capture_buffer(SonareEngine* engine,
                                             const SonareEngineCaptureBuffer* buffer);
/// @brief Arms (non-zero) or disarms (0) capture into the buffer set by
///        @ref sonare_engine_set_capture_buffer.
SonareError sonare_engine_arm_capture(SonareEngine* engine, int armed);
/// @brief Sets the half-open capture punch window [@p start_sample, @p end_sample).
/// @return @ref SONARE_ERROR_INVALID_PARAMETER for a negative @p start_sample, an
///         @p end_sample before it, or an enabled window with no frames in it
///         (@p end_sample == @p start_sample).
SonareError sonare_engine_set_capture_punch(SonareEngine* engine, int64_t start_sample,
                                            int64_t end_sample, int enabled);
/// @brief Chooses which signal capture records.
/// @param source A @ref SonareEngineCaptureSource; any other value is refused.
SonareError sonare_engine_set_capture_source(SonareEngine* engine,
                                             SonareEngineCaptureSource source);
/** Shift the recording window in timeline samples. A positive value delays
 * capture: output frame 0 corresponds to punch_start + offset_samples. Input
 * arriving within the offset after a loop wrap belongs to the end of the pass
 * played before it, so every pass captures the whole loop range. Has effect
 * only with the punch on; while looping with an armed punch capture the offset
 * may span at most one loop pass, and an edit that would break that is refused
 * with SONARE_ERROR_INVALID_PARAMETER. */
SonareError sonare_engine_set_record_offset_samples(SonareEngine* engine, int64_t offset_samples);
/// @brief Sets the record offset and the capture punch window together, checking the state they
///        produce once and applying both or neither.
/// @details The window and the offset mean what they do in @ref sonare_engine_set_capture_punch
///          and @ref sonare_engine_set_record_offset_samples: the offset may be negative and has
///          effect only with @p punch_enabled non-zero. Setting them here does not depend on
///          which half is set first, so a looped punch setup cannot be refused halfway; the two
///          single setters stay for an edit of one half.
/// @return @ref SONARE_ERROR_INVALID_PARAMETER for a negative @p punch_start_sample, a
///         @p punch_end_sample before it, an enabled window with no frames in it, or, while an
///         armed punch capture loops, a @p record_offset_samples longer than one loop pass; the
///         engine is left as it was.
SonareError sonare_engine_set_capture_timing(SonareEngine* engine, int64_t record_offset_samples,
                                             int64_t punch_start_sample, int64_t punch_end_sample,
                                             int punch_enabled);
/// @brief Turns the live input monitor on (@p enabled non-zero) or off with the given @p gain.
/// @details The monitor is the dry input added ahead of the master; it switches without a ramp.
///   Configuring capture does not touch it, and capture source "input" records the input ahead
///   of it, so what is recorded does not depend on the monitor.
/// @return SONARE_ERROR_INVALID_PARAMETER for a non-finite @p gain.
SonareError sonare_engine_set_input_monitor(SonareEngine* engine, int enabled, float gain);
/// @brief Reads the live input monitor, both fields from one write.
/// @param out_enabled Receives 1 when the monitor is on, else 0.
/// @param out_gain Receives the monitor gain.
SonareError sonare_engine_input_monitor(const SonareEngine* engine, int* out_enabled,
                                        float* out_gain);
/// @brief Clears the captured-frame and overflow counters; the next block writes from index 0.
SonareError sonare_engine_reset_capture(SonareEngine* engine);
/// @brief Reads capture state, including frames recorded and frames dropped.
SonareError sonare_engine_capture_status(const SonareEngine* engine,
                                         SonareEngineCaptureStatus* out);
/// @brief Fills @p node with sizeof and the library defaults: an empty id, a pass-through node,
///        0 dB and @ref SONARE_ENGINE_GRAPH_PORTS_FROM_SPEC. A NULL @p node is ignored.
void sonare_engine_graph_node_init(SonareEngineGraphNode* node);
/// @brief Replaces the engine's processing graph from @p spec (control thread, allocates).
/// @return SONARE_ERROR_INVALID_PARAMETER for a NULL or empty spec, a non-positive channel count,
/// an
///         unknown node type, id or connection, or a graph that does not compile;
///         SONARE_ERROR_NOT_SUPPORTED when the graph feature is compiled out.
SonareError sonare_engine_set_graph(SonareEngine* engine, const SonareEngineGraphSpec* spec);
/// @brief Number of nodes in the installed graph. SONARE_ERROR_NOT_SUPPORTED when the graph
///        feature is compiled out.
SonareError sonare_engine_graph_node_count(SonareEngine* engine, size_t* out_count);
/// @brief Number of connections in the installed graph. SONARE_ERROR_NOT_SUPPORTED when the graph
///        feature is compiled out.
SonareError sonare_engine_graph_connection_count(SonareEngine* engine, size_t* out_count);
/// @brief Renders one block in place, adding engine audio to @p channels.
/// @details The input contents are preserved and engine sources are mixed with
/// @c +=. Zero every output plane before this call when no upstream audio is
/// intended. Audio-thread only; @p num_frames must not exceed the prepared
/// block size. If @p num_channels exceeds the channel bound supplied to
/// sonare_engine_prepare, the engine silences and advances the
/// block, returns @c SONARE_OK, and publishes a telemetry error with
/// @c error == SONARE_ENGINE_TELEMETRY_ERROR_MAX_CHANNELS_EXCEEDED and
/// @c value == @p num_channels. A block-size violation takes precedence when
/// both limits are exceeded and remains
/// @c SONARE_ENGINE_TELEMETRY_ERROR_MAX_BLOCK_EXCEEDED.
/// @param monitor_out NULL folds the cue (monitor) bus into @p channels. Non-NULL copies the cue
///   bus to @p monitor_out instead of folding it: @p num_channels planes of @p num_frames
///   floats, a NULL plane skipped.
/// @return SONARE_ERROR_INVALID_STATE only when a live device drives the engine
///   (engineDeviceDriven). This realtime call leaves the thread-local error record untouched.
SonareError sonare_engine_process(SonareEngine* engine, float* const* channels,
                                  float* const* monitor_out, int num_channels, int num_frames);
/// @brief Fills @p options with sizeof and the defaults for sonare_engine_render_offline
///        (@c finalize 1). A NULL @p options is ignored.
void sonare_engine_render_offline_options_init(SonareEngineRenderOfflineOptions* options);
/// @brief Renders @p total_frames offline from the current transport position; by default
///        ends the timeline: notes still sounding are released and the PDC / alignment delay
///        lines are flushed before returning.
/// @details @p block_size 0 selects the default offline block: 128, capped at the prepared maximum
///   block size; a negative value is refused. A NULL @p options renders with the defaults of
///   @ref sonare_engine_render_offline_options_init.
///
///   @c options->finalize 0 renders one CHUNK of a longer timeline: a note held
///   across the chunk boundary keeps sounding into the next call and the delay
///   lines carry their history over, so consecutive chunks concatenate to
///   exactly what one continuous render of the same span produces. Non-zero
///   ends the timeline, which is what a one-shot bounce wants. A chunked caller
///   passes 0 for every chunk and calls sonare_engine_finish_offline_render once at the end.
///
///   Sample-exact concatenation requires every chunk to use the same
///   @p block_size and a @p total_frames that is a whole number of blocks. Each
///   call restarts the block grid at its own frame 0 and renders a short final
///   block for the remainder, and the clip / automation / MIDI-clip snapshots
///   are frozen once per block, so a chunk that ends mid-block shifts every
///   later block boundary relative to a continuous render. Such a split still
///   renders continuous audio -- no note is cut and no delay line is cleared --
///   but it is not bit-identical to the one-call result.
///
///   A @p total_frames of 0 renders nothing; with @c finalize non-zero it still
///   ends the timeline, exactly as sonare_engine_finish_offline_render does.
///
/// @return @c SONARE_ERROR_INVALID_PARAMETER when @p block_size exceeds the
///   block size the engine was prepared with, or @p num_channels exceeds the
///   prepared channel count; @c SONARE_ERROR_INVALID_STATE when the engine was
///   never prepared.
/// An attached live driver causes SONARE_ERROR_INVALID_STATE.
SonareError sonare_engine_render_offline(SonareEngine* engine, float* const* out, int num_channels,
                                         int64_t total_frames, int block_size,
                                         const SonareEngineRenderOfflineOptions* options);
/// @brief Ends an offline render: releases every note the sequencer still holds,
///        flushes the PDC / alignment delay lines, and ends the signal for the
///        track, bus and master meters, publishing one master meter record whose
///        true peak includes the render's last samples.
/// @details Required after a chunked render (sonare_engine_render_offline
///   with @c finalize 0); the finalizing forms run it themselves, so a one-shot
///   bounce never calls it. Idempotent.
///
///   Skipping it leaves the sequencer holding every note still sounding at the
///   last chunk. For an engine-internal instrument that only means the tail is
///   never released. For a destination marked external
///   (sonare_engine_set_midi_destination_external) the note-ons have already
///   left through the external MIDI queue, so the note-offs this call emits are
///   the only ones the receiving device will ever get: without them the notes
///   hang on hardware, outside the engine, where nothing later clears them.
/// @return @c SONARE_ERROR_INVALID_PARAMETER when @p engine is NULL,
///         @c SONARE_ERROR_INVALID_STATE when the engine was never prepared.
/// An attached live driver causes SONARE_ERROR_INVALID_STATE.
SonareError sonare_engine_finish_offline_render(SonareEngine* engine);
/// @brief Renders the whole span in one call and returns the interleaved mix.
/// @details Runs sonare_engine_prime_offline_parameters before the first
///   audible block, without rendering: queued commands are applied, the mixer
///   and effect processors return to their prepared state, automation and lane
///   gates resolve at the start position and every smoother is snapped to its
///   target. A lane sitting at a static -12 dB therefore bounces at -12 dB from
///   sample 0 instead of ramping in over the first block.
///   sonare_engine_render_offline skips pre-roll, because a chunked
///   render would re-prime on every chunk; a host driving it directly calls
///   sonare_engine_prime_offline_parameters once itself.
///
///   The result is aligned to the timeline: the engine renders its reported
///   latency (sonare_engine_graph_latency_samples_q8, whole samples) ahead of the
///   span and drops it, so frame 0 holds the playhead's timeline sample and the
///   source span is @c total_frames at the prepared rate. Returned frames are counted at
///   the target rate. The transport advances by the source span plus latency.
///   sonare_engine_render_offline is not aligned; its output
///   carries the latency as live output does.
///
///   The whole result is held in memory, so the span is capped by a 1 GiB peak
///   budget over the full-size float buffers a bounce holds at once. The cap is
///   a FRAME count: inversely proportional to @c num_channels, and independent
///   of the sample rate. Stereo refuses past 44,739,242 frames, or past
///   33,554,432 frames when @c dither is non-zero, which adds one more copy;
///   5.1 refuses past a third of each. Read as a DURATION those two stereo
///   counts are 15 min 32 s and 11 min 39 s at 48 kHz, and half that at 96 kHz.
///   When the rates differ both the source and the resampled length are checked,
///   so the longer of the two is what binds. Longer material renders in chunks
///   through sonare_engine_render_offline with @c finalize 0.
///   Pre-roll may consume pending commands and reset processor state. If rendering or a
///   later step fails, the engine retains any changes already made, including transport advance.
/// @param options Started from @ref sonare_engine_bounce_options_init.
/// @param out Cleared on entry. On success, free the owned buffer with
///   @ref sonare_free_engine_bounce_result. On failure, @c interleaved is NULL.
///   Failure on the final allocation can leave @c sample_count, @c frames,
///   @c num_channels, @c sample_rate and @c integrated_lufs populated. The dither
///   count and its presence flag can be populated once dithering completes.
/// @return @c SONARE_ERROR_INVALID_PARAMETER when the requested span exceeds the
///         cap above, when @c source_sample_rate is neither
///         @ref SONARE_ENGINE_SAMPLE_RATE_PREPARED nor the prepared rate, when a rate is
///         otherwise not positive, or when @c block_size exceeds the prepared block size,
///         among the other option validations;
///         @c SONARE_ERROR_INVALID_STATE when the engine was never prepared.
/// An attached live driver causes SONARE_ERROR_INVALID_STATE.
SonareError sonare_engine_bounce_offline(SonareEngine* engine,
                                         const SonareEngineBounceOptions* options,
                                         SonareEngineBounceResult* out);
/// @brief Fills @p options with sizeof and the library defaults for sonare_engine_bounce_offline.
/// @details @c num_channels and @c total_frames are required and are left at 0, so the struct is
///   refused until the caller sets them. A NULL @p options is ignored.
void sonare_engine_bounce_options_init(SonareEngineBounceOptions* options);
/// @brief Free the heap-allocated buffer held by a bounce result.
/// @param result Result whose @c interleaved buffer is deleted and nulled.
void sonare_free_engine_bounce_result(SonareEngineBounceResult* result);
/// @brief Fills @p options with sizeof and the library defaults for sonare_engine_freeze_offline.
/// @details @c total_frames, @c num_channels and @c clip_id are left at 0 for the caller to set.
///   A NULL @p options is ignored.
void sonare_engine_freeze_options_init(SonareEngineFreezeOptions* options);
/// @brief Renders the source layer over the span and installs it as the only clip.
/// @details Bakes every audio clip and hosted MIDI instrument through the lane
///   strips, lane inserts and group buses. The master strip, the monitor bus, the
///   engine graph, capture and the metronome are not baked; they stay live and
///   process the frozen clip on playback, once. In the same call the frozen clip
///   replaces the whole clip set and every MIDI clip is withdrawn, so no baked
///   source plays twice; live MIDI input still reaches the instruments. Renders
///   from the current playhead and runs the same offline pre-roll as
///   sonare_engine_bounce_offline, so the frozen clip captures the lanes at their
///   settled values instead of carrying a fade-in the live lanes never had.
///   The clip holds the span aligned to the timeline: the source layer's latency
///   (instrument PDC plus the lane and bus alignment) is rendered ahead and
///   dropped, because playback passes the clip through that latency again.
/// @details @p options is started from @ref sonare_engine_freeze_options_init;
///   @c num_channels is required and must be positive.
/// @return @c SONARE_ERROR_INVALID_PARAMETER when @c block_size exceeds the
///   prepared block size or @c num_channels the prepared channel count;
///   @c SONARE_ERROR_INVALID_STATE when the engine was never prepared.
/// An attached live driver causes SONARE_ERROR_INVALID_STATE.
SonareError sonare_engine_freeze_offline(SonareEngine* engine,
                                         const SonareEngineFreezeOptions* options,
                                         SonareEngineFreezeResult* out);
/// @brief Drains process and error telemetry records from the realtime engine.
/// @details The @c error field uses SonareEngineTelemetryError ordinals; core
/// reserves ordinal 19 for the WASM worklet and publishes the channel-bound
/// diagnostic at ordinal 20. The SonareEngineTelemetry POD layout is unchanged.
/// @param out Receives up to @p max_records records; written only on success.
/// @param max_records Capacity of @p out; 0 drains nothing.
/// @param written Receives the number of records written; set to 0 on entry.
SonareError sonare_engine_drain_telemetry(SonareEngine* engine, SonareEngineTelemetry* out,
                                          size_t max_records, size_t* written);
/// @brief Drains meter telemetry as per-plane records with pre-trim input peaks.
/// @details In each SonareMeterTelemetryRecord, only the first num_channels entries of peak_db,
///   rms_db, true_peak_dbtp and input_peak_db carry measurements. Entries past num_channels stay
///   at -120. A stereo target's L/R are planes 0 and 1. Every meter drain pops from one shared
///   queue and consumes the records of all targets.
/// @param out Caller-owned array receiving up to @p max_records entries; written only on success.
/// @param max_records Capacity of @p out. May be 0, which is a safe no-op:
///   nothing is copied or drained and @p out_count is always set to 0. This
///   does NOT report the number of pending records — draining is destructive
///   (each returned record is removed from the queue), so there is no way to
///   learn the backlog size without consuming it; drain into a buffer sized
///   for the expected batch instead of probing with max_records == 0.
/// @param out_count Receives the number of records written.
SonareError sonare_engine_drain_meter_telemetry(SonareEngine* engine,
                                                SonareMeterTelemetryRecord* out, size_t max_records,
                                                size_t* out_count);
/// Upper bound on the inserts one meter target's strip carries: a track or master
/// strip's pre-fader plus post-fader inserts. A bus strip carries at most half.
#define SONARE_METER_MAX_INSERTS 128u
/// @brief Reads the gain reduction of each insert on one meter target's strip.
/// @details @p target_id uses the meter record encoding (see
///   SONARE_TELEMETRY_TARGET_MASTER). Entries follow the combined insert index the
///   insert setters use -- pre-fader inserts first, then post-fader -- and hold
///   the reduction in dB (<= 0) from the most recently rendered block, taken as
///   the deepest value across that block's automation segments. A bypassed insert,
///   an insert without dynamics and a muted strip read 0. The meter record's
///   gain_reduction_db for the same block is the minimum of these entries. Reads
///   values the audio thread publishes; safe while sonare_engine_process runs.
/// @param out_db Receives min(@p capacity, *@p out_count) entries; may be NULL
///   when @p capacity is 0.
/// @param out_count Receives the insert count of the strip as of the most recently
///   rendered block; 0 before the first block, for the input-monitor target and
///   for an unused lane/bus slot.
/// @return SONARE_ERROR_INVALID_PARAMETER for a target id outside the encoded range.
SonareError sonare_engine_meter_target_insert_gain_reduction(SonareEngine* engine,
                                                             uint32_t target_id, float* out_db,
                                                             size_t capacity, size_t* out_count);
/// @brief Enables/configures per-target spectrum + vectorscope telemetry.
/// @param interval_frames Nonnegative minimum render-frame gap between published snapshots
///   (0 disables capture). @param band_count Requested FFT band resolution
///   (1..SONARE_SCOPE_MAX_BANDS); changing it re-prepares the tap, so call from
///   the control thread while @ref sonare_engine_process is not running.
/// @param out_band_count Optional. Receives the band count applied, or 0 on failure.
/// @return SONARE_ERROR_INVALID_PARAMETER for a negative interval or band count outside
///   [1, SONARE_SCOPE_MAX_BANDS]. Invalid values leave the active configuration unchanged.
///   If allocating memory while re-preparing the tap fails, returns SONARE_ERROR_OUT_OF_MEMORY.
///   The new interval and band count are already stored and the tap may be partially prepared.
SonareError sonare_engine_configure_scope_telemetry(SonareEngine* engine, int interval_frames,
                                                    size_t band_count, size_t* out_band_count);
/// @brief Drains pending spectrum + vectorscope telemetry records.
/// @param out Caller-owned array receiving up to @p max_records entries.
/// @param max_records Capacity of @p out. May be 0, which is a safe no-op:
///   nothing is copied or drained and @p out_count is always set to 0. This
///   does NOT report the number of pending records — draining is destructive
///   (each returned record is removed from the queue), so there is no way to
///   learn the backlog size without consuming it; drain into a buffer sized
///   for the expected batch instead of probing with max_records == 0.
/// @param out_count Receives the number of records written. Each record carries
///   band_count FFT bands and point_count interleaved left/right goniometer pairs.
SonareError sonare_engine_drain_scope_telemetry(SonareEngine* engine,
                                                SonareScopeTelemetryRecord* out, size_t max_records,
                                                size_t* out_count);
/// @brief Pushes a live parameter value to the engine, as a jump or a smoothed ramp.
/// @param param_id Target parameter id.
/// @param value New value.
/// @param render_frame Render-frame time to apply, or -1 for the next block head.
///         Values below -1 are refused.
/// @param smoothed 0 jumps to @p value; non-zero ramps to it over the engine smoother's time
///   (@ref sonare_engine_set_param_smoothing_ms).
/// @return @c SONARE_ERROR_INVALID_PARAMETER for a reserved mixer id
///   (0x4D58xxxx) that is not a master id: the retired positional track and bus
///   encoding names no strip. Ids resolved for a strip that was later removed
///   are still accepted and apply nothing.
/// @details This value also becomes @p param_id's base value (for a ramp, the ramp's target, not
///   its in-flight position): if an automation lane later starts (and stops) driving
///   @p param_id, the target reverts to this value once that lane empties -- see
///   @ref sonare_engine_set_automation_lane.
SonareError sonare_engine_set_parameter(SonareEngine* engine, uint32_t param_id, float value,
                                        int64_t render_frame, int smoothed);
/// @brief Sets the ramp time (ms) of the engine-level smoother.
/// @details The time is one time constant: about 63% of the way at the set time.
///          Governs every smoothed @ref sonare_engine_set_parameter push, reserved
///          fader, pan, insert and instrument targets included; 0 makes a smoothed
///          set a step. A smoothed set on a reserved target ramps over this time,
///          feeding the target's fixed 5 ms click guard, which a stepped set passes
///          through too; changing it retimes ramps already running. A target with
///          no recorded value ramps from the value its owner currently holds. A track,
///          bus or master fader ramps its linear gain while its value stays in dB, so
///          a fade's length does not depend on how far below audibility it starts;
///          every other target ramps in its own unit.
///          MIDI-CC mappings apply their values directly. The default is 20 ms.
///          @p smoothing_ms must be finite and >= 0.
SonareError sonare_engine_set_param_smoothing_ms(SonareEngine* engine, float smoothing_ms);
/// @brief Queues a lane's solo/mute state.
/// @details @p lane_index is a lane position in the order of the last
///   @ref sonare_engine_set_track_lanes call, not an automation id: after a
///   reorder it addresses whichever track now holds that position. A command
///   already queued when the lanes change keeps its track. An armed PFL/AFL cue
///   (@ref sonare_engine_set_track_monitor_mode) is folded into the program
///   output by @ref sonare_engine_process and kept separate when its
///   @c monitor_out is given; offline renders, bounces and freezes never include it.
/// Pass -1 for the next block head. Values below -1 are refused.
SonareError sonare_engine_set_solo_mute(SonareEngine* engine, uint32_t lane_index, int solo,
                                        int mute, int64_t render_frame);
/// @brief Schedules a per-track-lane PFL/AFL monitor tap.
/// @details @p lane_index addresses the currently configured track-lane array;
///          the audio thread applies the mode at @p render_frame (or at the
///          next block head for -1). PFL taps after the lane strip and
///          before lane fader/gate/pan; AFL taps after those lane stages. The
///          monitor bus is folded into @ref sonare_engine_process output, or returned separately
///          through its @c monitor_out.
///          Offline renders, bounces and freezes never include the cue.
/// @return @c SONARE_ERROR_INVALID_PARAMETER for a NULL engine or unknown mode,
///         @c SONARE_ERROR_NOT_SUPPORTED when mixing is disabled, and
///         @c SONARE_ERROR_OUT_OF_MEMORY when the realtime command queue is full.
/// Pass -1 for the next block head. Values below -1 are refused.
SonareError sonare_engine_set_track_monitor_mode(SonareEngine* engine, uint32_t lane_index,
                                                 SonareEngineTrackMonitorMode mode,
                                                 int64_t render_frame);

/// @brief One render-frame MIDI event for @ref sonare_engine_set_midi_clips.
/// @details Mirrors midi::MidiEvent with a fixed UMP payload. `render_frame` is
///          an absolute sample position on the engine timeline. `word_count` is
///          the number of active UMP words (1..4). Set it to 0 to infer the count:
///          the larger of the count the message type of `word0` implies and the
///          count up to the last nonzero word. Counts greater than 4 are invalid.
///
///          `group` is REDUNDANT: a UMP already carries its group in `word0`
///          bits 24..27, and that is the copy the engine uses, because it is the
///          form that reaches a device or a file. Packing the group into `word0`
///          (as this header's `word0` packing describes) is sufficient and is
///          the recommended form; a `group` that contradicts `word0` is ignored
///          rather than honoured, so the two can never be read as different
///          groups by different parts of the engine. The field is still
///          range-checked: a value above 15 makes the struct malformed and
///          @ref sonare_engine_set_midi_clips returns
///          @c SONARE_ERROR_INVALID_PARAMETER, exactly as a non-zero `reserved`
///          does.
///
///          Two message types have no group at all and are read as group 0
///          whatever `word0` bits 24..27 hold: Utility (type nibble `0x0`),
///          where that nibble is Reserved, and UMP Stream (`0xF`), where those
///          bits are the `form` field and the top of the `status` field. Both
///          address the endpoint rather than a group, so packing a group into
///          them has no effect.
typedef struct {
  int64_t render_frame;   ///< Absolute sample position of the event on the engine timeline
  uint32_t word0;         ///< First UMP word
  uint32_t word1;         ///< Second UMP word, used when @c word_count is at least 2
  uint32_t word2;         ///< Third UMP word, used when @c word_count is at least 3
  uint32_t word3;         ///< Fourth UMP word, used when @c word_count is 4
  uint8_t word_count;     ///< Number of UMP words in use, 1..4; 0 infers it from word0's type
                          ///< and the non-zero words
  uint8_t group;          ///< Redundant with @c word0 bits 24..27 and not read; at most 15
  uint16_t reserved;      ///< Must be 0
  uint32_t sysex_handle;  ///< Handle identifying the event's SysEx payload, carried into the UMP
} SonareEngineMidiEvent;

/// The MIDI clip has no end: it plays until the schedule is replaced. Outside the length's real
/// domain (a positive sample count), so it never reads as a length.
#define SONARE_ENGINE_MIDI_CLIP_OPEN_ENDED (-1)

/// @brief One compiled realtime MIDI clip schedule. Start each element from
///        @ref sonare_engine_midi_clip_schedule_init.
/// @details Direct bindings expose the same RT-facing shape as
///          midi::MidiClipSchedule: PPQ has already been compiled to absolute
///          sample frames in @ref SonareEngineMidiEvent.render_frame.
typedef struct {
  uint32_t struct_size;  ///< sizeof(SonareEngineMidiClipSchedule); set by the init function.
  uint32_t id;           ///< Stable clip id
  uint32_t track_id;     ///< Id of the source track; 0 is unset
  int64_t start_sample;  ///< Clip start on the render timeline, in samples
  double start_ppq;      ///< Clip start in quarter notes, in [0, 1e12]; informational
  /// Clip length in samples; positive. Default @ref SONARE_ENGINE_MIDI_CLIP_OPEN_ENDED.
  int64_t length_samples;
  int loop;  ///< Non-zero loops the clip; negative is refused. Default 0
  /// Loop period in samples, read when @c loop is set; positive. Default 0, so a looping clip
  /// must set it and a one-shot clip must leave it at 0.
  int64_t loop_length_samples;
  uint32_t destination_id;  ///< Id of the instrument destination the events are sent to
  const SonareEngineMidiEvent*
      events;          ///< Events of the clip; may be NULL when @c event_count is 0
  size_t event_count;  ///< Number of entries in @c events
  /// Linear gain applied to the destination instrument's rendered audio while
  /// this clip is the most recently started active clip on it; finite, >= 0. Default 1.
  float gain;
  /// Linear fade length in samples over the clip's full length (not per internal loop); >= 0.
  int64_t fade_in_samples;
  /// Fade-out length in samples, over the clip's full length; >= 0, and 0 when the clip is
  /// open-ended.
  int64_t fade_out_samples;
} SonareEngineMidiClipSchedule;

/// @brief Fills @p clip with sizeof and the library defaults: open-ended, one-shot, gain 1, no
///        events and no fades. A NULL @p clip is ignored.
/// @details Allocates nothing and does not transfer ownership; every pointer it writes is NULL.
void sonare_engine_midi_clip_schedule_init(SonareEngineMidiClipSchedule* clip);

/// @brief Replaces the engine's realtime MIDI clip schedule snapshot.
/// @details Copies SysEx payloads and prepares instrument operations on the
///          serialized control thread before publishing the snapshot. Failure
///          leaves the previously accepted schedule in place.
/// @return SONARE_ERROR_INVALID_PARAMETER if a bound instrument cannot prepare a
///         scheduled SysEx; SONARE_ERROR_OUT_OF_MEMORY if allocation fails.
SonareError sonare_engine_set_midi_clips(SonareEngine* engine,
                                         const SonareEngineMidiClipSchedule* clips,
                                         size_t clip_count);

/// @brief Built-in realtime synth patch for @ref sonare_engine_set_builtin_instrument.
/// @details Same contract as the project bounce built-in instruments: start from
///          @ref sonare_engine_builtin_synth_config_init; every field is then read literally and
///          refused outside its domain with SONARE_ERROR_INVALID_PARAMETER.
typedef struct {
  uint32_t struct_size;  ///< sizeof(SonareEngineBuiltinSynthConfig); set by the init function.
  /// A @ref SonareSynthWaveform: 0=sine, 1=saw, 2=square, 3=triangle. Default 0.
  /// Anything else fails with SONARE_ERROR_INVALID_PARAMETER.
  int waveform;
  float gain;       ///< Linear output gain; in (0, 4]. Default 0.2
  float attack_ms;  ///< Attack in ms; in (0, 20000]. Default 5. Linear ramp, full level at the set
                    ///< time
  float decay_ms;   ///< Decay in ms; in (0, 20000]. Default 60. Linear ramp: the set time is a full
                    ///< 0 to 1 sweep
  float sustain;    ///< Sustain level; in (0, 1]. Default 0.7
  float release_ms;  ///< Release in ms; in (0, 20000]. Default 120. Linear ramp, as decay
  int polyphony;     ///< Maximum simultaneous voices; in [1, 64]. Default 16
} SonareEngineBuiltinSynthConfig;

/// @brief Fills @p config with sizeof and the library defaults: a sine patch with gain 0.2,
///        attack 5 ms, decay 60 ms, sustain 0.7, release 120 ms and 16 voices. A NULL @p config
///        is ignored.
/// @details Allocates nothing and does not transfer ownership; every pointer it writes is NULL.
void sonare_engine_builtin_synth_config_init(SonareEngineBuiltinSynthConfig* config);

/// @brief Binds/replaces a built-in synth on a realtime MIDI destination.
/// @details Control-thread API. The engine owns the synth instance. Live MIDI
///          note/CC commands and scheduled MIDI clips routed to @p destination_id
///          render through this instrument. This is a control-thread structural
///          mutation; do not call concurrently with @ref sonare_engine_process.
///          Replacing an instrument releases the destination's sounding notes
///          and fades the outgoing instrument out over 10 ms in the following
///          blocks, so a swap during playback does not click; the replacement
///          starts from its own default channel state (program, bank and
///          controller state are not carried over). A binding is applied at a
///          block boundary; for a frame-exact switch, bind both instruments
///          ahead of time and switch with timed MIDI, or use a timed program
///          change.
/// @return SONARE_ERROR_INVALID_PARAMETER if @p config has a struct_size its init function did not
///         set or a field outside its domain, or the instrument cannot prepare at the engine's
///         sample rate and block size; SONARE_ERROR_INVALID_STATE if the rack is full or the
///         instrument cannot prepare a SysEx already scheduled or queued for @p destination_id;
///         SONARE_ERROR_OUT_OF_MEMORY if allocation fails. Either way the previous binding stays in
///         place.
SonareError sonare_engine_set_builtin_instrument(SonareEngine* engine, uint32_t destination_id,
                                                 const SonareEngineBuiltinSynthConfig* config);

/// @brief Binds/replaces the patch-driven NativeSynth on a realtime MIDI
///        destination (the full synthesizer: every @ref SonareSynthEngineMode
///        engine, enumerable at runtime via @ref sonare_synth_enum_names with
///        SONARE_SYNTH_ENUM_ENGINE_MODE) from a @ref SonareSynthInstrumentBinding,
///        the record the project bounce takes, so live playback and a bounce
///        resolve one binding identically.
/// @details Reads destination_id, patch and use_gm_programs as the bounce does.
///        The patch resolves through the preset catalog base + field overrides;
///        a patch struct_size other than sizeof(SonareSynthPatch) or an unknown preset name
///        fails with SONARE_ERROR_INVALID_PARAMETER. The engine takes a share of
///        sample_bank (the bounce only borrows it), so the caller may destroy
///        its handle afterwards; a NULL sample_bank binds none, and a sample
///        patch bound without a bank is accepted and renders silence. Control-
///        thread API; the engine owns the synth. Live MIDI input and scheduled
///        MIDI clips routed to destination_id render through it. This is a
///        control-thread structural mutation; do not call concurrently with
///        @ref sonare_engine_process. Replacing an instrument releases the
///        destination's sounding notes and fades the outgoing instrument out
///        over 10 ms in the following blocks, so a swap during playback does
///        not click; the replacement starts from its own default channel state
///        (program, bank and controller state are not carried over). A binding
///        is applied at a block boundary; for a frame-exact switch, bind both
///        instruments ahead of time and switch with timed MIDI, or use a timed
///        program change.
/// @return SONARE_ERROR_INVALID_PARAMETER if the synth cannot prepare at the engine's
///         sample rate and block size; SONARE_ERROR_INVALID_STATE if the rack is full or the
///         synth cannot prepare a SysEx already scheduled or queued for destination_id;
///         SONARE_ERROR_OUT_OF_MEMORY if allocation fails.
///         Either way the previous binding stays in place.
SonareError sonare_engine_set_synth_instrument(SonareEngine* engine,
                                               const SonareSynthInstrumentBinding* binding);

/// @brief Resolves a hosted instrument's continuous parameter to its reserved
///        automation id.
/// @details Instrument counterpart of
///   @ref sonare_engine_resolve_track_insert_automation_id: the returned id is
///   driven over time with @ref sonare_engine_set_automation_lane (a PPQ
///   breakpoint lane) or set once with @ref sonare_engine_set_parameter, and reaches the instrument
///   at audio-block precision, live and offline alike.
///
///   @p param_name is the instrument's JSON-key parameter name. For the
///   NativeSynth (@ref sonare_engine_set_synth_instrument) these are the
///   continuous @ref SonareSynthPatch fields spelled exactly as the bindings
///   spell them: `gain`, `busDrive`, `cutoffHz`, `resonanceQ`, `drive`,
///   `keyTrack`, `envToCutoffCents`, `velToCutoffCents`, `ampAttackMs`,
///   `ampDecayMs`, `ampSustain`, `ampReleaseMs`, `filterAttackMs`,
///   `filterDecayMs`, `filterSustain`, `filterReleaseMs`, `lfoRateHz`,
///   `lfoToPitchCents`, `lfo2RateHz`, `glideMs`, `bodyMix`, `stereoSpread`,
///   `detuneCents`, `driftCents`, `pitchOffsetCents`, `hpCutoffHz`,
///   `sampleHoldHz`, `bitDepth`, `driftRateHz`, `ampDelayMs`, `ampHoldMs`,
///   `filterDelayMs`, `filterHoldMs`.
///
///   Structural patch fields (preset, engine mode, waveform, filter model,
///   unison, polyphony, body type, mod routings) are NOT automatable and fail
///   with SONARE_ERROR_INVALID_PARAMETER: they resize voice pools or swap DSP
///   topology, which is not audio-thread safe. Change them by rebinding the
///   instrument with a new patch.
///
///   All automatable parameters of a NativeSynth reach voices that are already
///   sounding from the next processed block. Voices using GM program patches are
///   unaffected; parameters apply to NativeSynth's own patch only.
///
///   Returns SONARE_ERROR_INVALID_PARAMETER when no instrument is bound to
///   @p destination_id, when the bound instrument exposes no automatable
///   parameters (the SF2 player and the built-in synth do not), or when the
///   name is unknown. Failure clears a supplied @p out_id to 0. The id survives an
///   unbind/rebind of the same destination and applies nothing while that
///   destination is unbound, so a stale lane is inert rather than dangling.
///   Its number is assigned when an instrument is first bound to
///   @p destination_id, so engines given the same bindings in the same order
///   number it identically; an engine numbers 8192 destinations for its
///   lifetime, and a bind to a further one is refused with
///   SONARE_ERROR_INVALID_STATE, as a full instrument rack is.
SonareError sonare_engine_resolve_instrument_automation_id(SonareEngine* engine,
                                                           uint32_t destination_id,
                                                           const char* param_name,
                                                           uint32_t* out_id);
/// @brief Loads (parses) SF2 bytes into the realtime engine so SoundFont
///        instruments can be bound to destinations with
///        @ref sonare_engine_set_sf2_instrument. Control-thread API; replaces
///        any previously loaded SoundFont (already-bound SF2 instruments keep
///        the SoundFont they were created with). The bytes are copied/decoded,
///        so @p data may be freed after the call. Resource limits are
///        268,435,456 input bytes, 67,108,864 sample points, 536,870,912 peak
///        input-plus-decoded bytes, and 65,536 records per pdta table. A
///        resource-limit failure returns SONARE_ERROR_INVALID_FORMAT and leaves
///        the previously loaded SoundFont unchanged.
SonareError sonare_engine_load_sound_font(SonareEngine* engine, const uint8_t* data, size_t size);

/// @brief SF2 player patch for @ref sonare_engine_set_sf2_instrument.
/// @details Same contract as the project-bounce SF2 instruments: start from
///          @ref sonare_engine_sf2_instrument_config_init; every field is then read literally and
///          refused outside its domain with SONARE_ERROR_INVALID_PARAMETER.
typedef struct {
  uint32_t struct_size;  ///< sizeof(SonareEngineSf2InstrumentConfig); set by the init function.
  /// Master output gain (linear); finite, in [0, 4]. Default 0.5; 0 is silence.
  float gain;
  /// Maximum simultaneous voices; in [1, 64]. Default 48.
  int polyphony;
  /// Non-zero selects the dedicated model for covered melodic GM programs; drums stay SF2-first;
  /// negative refused. Default 0.
  int prefer_model_for_modeled_families;
  /// Non-zero renders the instrument alone, without the amplifier the bank binds after an
  /// electric guitar's voice; 0 keeps it, so a file that asks for nothing still sounds complete;
  /// negative refused. Default 0.
  int clear_bank_rig;
  /// How the GS insertion effects are realised -- 0 modern (the library's own inserts),
  /// 1 classic (the measured hardware models); any other value is refused. Default 0.
  int gs_efx_realization;
} SonareEngineSf2InstrumentConfig;

/// @brief Fills @p config with sizeof and the library defaults: gain 0.5, 48 voices, models not
///        preferred, the bank's rig kept and the modern GS insertion effects. A NULL @p config is
///        ignored.
/// @details Allocates nothing and does not transfer ownership; every pointer it writes is NULL.
void sonare_engine_sf2_instrument_config_init(SonareEngineSf2InstrumentConfig* config);

/// @brief Binds/replaces a GS-compatible SoundFont player on a realtime MIDI
///        destination, fed by the engine's loaded SoundFont
///        (@ref sonare_engine_load_sound_font). Without a loaded SoundFont —
///        or for programs the SoundFont does not cover — notes play through
///        the built-in synthesizer GM fallback bank (the data-free floor).
///        Control-thread API; the engine owns the player. Live MIDI input
///        (`sonare_engine_push_midi_input_*` / `sonare_engine_push_midi_note_*`)
///        and scheduled MIDI clips routed to @p destination_id render through
///        the player (16 MIDI channels; channel 10 and GM2 CC0=120 rhythm
///        parts as drums; GS NRPN part edits,
///        GS/GM SysEx resets). This is a control-thread structural mutation;
///        do not call concurrently with @ref sonare_engine_process. Replacing
///        an instrument releases the destination's sounding notes and fades the
///        outgoing instrument out over 10 ms in the following blocks, so a swap
///        during playback does not click; the replacement starts from its own
///        default channel state (program, bank and controller state are not
///        carried over). A binding is applied at a block boundary; for a
///        frame-exact switch, bind both instruments ahead of time and switch
///        with timed MIDI, or use a timed program change.
/// @return SONARE_ERROR_INVALID_PARAMETER if @p config has a struct_size its init function did not
///         set or a field outside its domain, or the player cannot prepare at the engine's
///         sample rate and block size; SONARE_ERROR_INVALID_STATE if the rack is full or the player
///         cannot prepare a SysEx already scheduled or queued for
///         @p destination_id; SONARE_ERROR_OUT_OF_MEMORY if allocation fails.
///         Either way the previous binding stays in place.
SonareError sonare_engine_set_sf2_instrument(SonareEngine* engine, uint32_t destination_id,
                                             const SonareEngineSf2InstrumentConfig* config);

/// @brief Clears any realtime instrument bound to @p destination_id.
/// @details This is a control-thread structural mutation; do not call
///          concurrently with @ref sonare_engine_process. The destination's
///          sounding notes are released and the instrument's output fades out
///          over 10 ms in the following blocks rather than stopping dead.
///          If preparation of the replacement state fails, the existing
///          instrument remains bound and owned by the engine.
/// @return SONARE_ERROR_OUT_OF_MEMORY if restaging the clip schedule fails to
///         allocate.
SonareError sonare_engine_clear_midi_instrument(SonareEngine* engine, uint32_t destination_id);
/// @brief Number of MIDI instruments currently bound. SONARE_ERROR_NOT_SUPPORTED when the
///        arrangement feature is compiled out.
SonareError sonare_engine_midi_instrument_count(SonareEngine* engine, size_t* out_count);

/// @brief Controller-profile input ordinals. Mirrors midi::ControllerInput.
/// @details Aftertouch, velocity and bend sit in the same enumeration as a
///          controller number because a device assigns them to the slot a CC
///          would take.
typedef enum SONARE_ENUM_BASE {
  SONARE_CONTROLLER_INPUT_CONTROL_CHANGE = 0,
  SONARE_CONTROLLER_INPUT_CHANNEL_PRESSURE = 1,
  SONARE_CONTROLLER_INPUT_POLY_PRESSURE = 2,
  SONARE_CONTROLLER_INPUT_PITCH_BEND = 3,
  SONARE_CONTROLLER_INPUT_VELOCITY = 4
} SonareControllerInput;

/// @brief Controller-profile axis ordinals. Mirrors midi::ControllerAxis.
/// @details What a gesture MEANS, so an engine is reached by the meaning rather
///          than by the controller number that carried it. The first four are
///          the engine's own exciter; the last three are channel-level state.
typedef enum SONARE_ENUM_BASE {
  SONARE_CONTROLLER_AXIS_NONE = 0,
  SONARE_CONTROLLER_AXIS_EXCITATION = 1,
  SONARE_CONTROLLER_AXIS_POSITION = 2,
  SONARE_CONTROLLER_AXIS_BRIGHTNESS = 3,
  SONARE_CONTROLLER_AXIS_MORPH = 4,
  SONARE_CONTROLLER_AXIS_LOUDNESS = 5,
  SONARE_CONTROLLER_AXIS_PITCH_CENTS = 6,
  SONARE_CONTROLLER_AXIS_VIBRATO_DEPTH = 7
} SonareControllerAxis;

/// @brief Number of values in @ref SonareControllerInput.
#define SONARE_CONTROLLER_INPUT_COUNT 5
/// @brief Number of values in @ref SonareControllerAxis.
#define SONARE_CONTROLLER_AXIS_COUNT 8
/// @brief Bindings one profile holds. Binding past it is refused rather than
///        grown, so the audio thread scans a fixed table.
#define SONARE_MAX_CONTROLLER_BINDINGS 32

/// @brief One device gesture bound to one expression axis.
/// @details Binding the same input twice with different axes is how a single
///          gesture reaches two of them, which is what a breath controller
///          driving both excitation and loudness needs.
typedef struct {
  /// A @ref SonareControllerInput naming the gesture's source.
  uint8_t input;
  /// CC number 0-127 for SONARE_CONTROLLER_INPUT_CONTROL_CHANGE. Every other
  /// input is identified by its message status alone and ignores this.
  uint8_t index;
  /// A @ref SonareControllerAxis naming the axis it drives. SONARE_CONTROLLER_AXIS_NONE is refused:
  /// a binding that means nothing is a caller mistake, not an empty slot.
  uint8_t axis;
  uint8_t reserved;  ///< Padding; ignored.
  /// Axis value at zero deflection, in the axis's own unit — normalized [0,1]
  /// for the excitation axes and loudness, cents for pitch and vibrato depth.
  float lo;
  /// Axis value at full deflection. lo > hi inverts the gesture.
  float hi;
  /// Exponent applied to the normalized input before the range maps it; finite and positive. 1 is
  /// linear and is the default a caller should keep: a wind controller has
  /// already applied the curve its player chose, and a second one on this side
  /// bends a gesture that was already shaped.
  float curve;
} SonareControllerBinding;

#ifdef __cplusplus
static_assert(offsetof(SonareControllerBinding, input) == 0, "ControllerBinding.input offset");
static_assert(offsetof(SonareControllerBinding, index) == 1, "ControllerBinding.index offset");
static_assert(offsetof(SonareControllerBinding, axis) == 2, "ControllerBinding.axis offset");
static_assert(offsetof(SonareControllerBinding, lo) == 4, "ControllerBinding.lo offset");
static_assert(offsetof(SonareControllerBinding, hi) == 8, "ControllerBinding.hi offset");
static_assert(offsetof(SonareControllerBinding, curve) == 12, "ControllerBinding.curve offset");
static_assert(sizeof(SonareControllerBinding) == 16, "SonareControllerBinding layout drift");
#endif

/// @brief Returns the controller-profile preset names separated by '\n'.
/// @details Pointer is owned by libsonare and remains valid for the program
///          lifetime; the caller must NOT free it. Never NULL: a build without
///          arrangement support returns the empty string.
const char* sonare_controller_profile_names(void);

/// @brief Replaces the instrument's controller profile with a named preset.
/// @details Control-thread API. An unknown name is refused rather than resolved
///          to a default, because a default that silently replaced the device's
///          spelling would still play — just not the gestures that were sent.
///          Replacing the profile drops every channel's accumulated axis value:
///          the new bindings say nothing about what the old ones had reached.
///          Returns SONARE_ERROR_NOT_SUPPORTED for a destination whose
///          instrument has nowhere to put a profile.
SonareError sonare_engine_set_controller_profile(SonareEngine* engine, uint32_t destination_id,
                                                 const char* preset_name);

/// @brief Adds one binding on top of the instrument's current profile.
/// @details Control-thread API. Refused with SONARE_ERROR_INVALID_PARAMETER,
///          adding nothing, when the axis is SONARE_CONTROLLER_AXIS_NONE or when
///          a poly-pressure binding names an axis that is not one of the four
///          excitation axes: loudness, pitch and vibrato depth are channel-level
///          state here, and applying a per-note value to them channel-wide would
///          be indistinguishable to the caller from a binding that took. Refused
///          with SONARE_ERROR_INVALID_STATE, adding nothing, when the profile's
///          binding table is already full.
SonareError sonare_engine_bind_controller(SonareEngine* engine, uint32_t destination_id,
                                          const SonareControllerBinding* binding);

/// @brief Drops every binding of the instrument's controller profile.
/// @details Control-thread API. The instrument keeps a profile; it resolves
///          nothing until something is bound again.
SonareError sonare_engine_clear_controller_bindings(SonareEngine* engine, uint32_t destination_id);

/// @brief Bindings the instrument's controller profile currently holds.
SonareError sonare_engine_controller_binding_count(SonareEngine* engine, uint32_t destination_id,
                                                   size_t* out_count);

/// @brief Whether note-on velocity is expression for this instrument.
/// @details No fixed default is possible: a wind controller ships sending
///          breath-derived velocity on one model and a constant on the next, so
///          each preset states it and a host building its own profile sets it.
///          When zero the synth takes every note at full scale and the bound
///          axes carry the dynamics alone.
SonareError sonare_engine_set_controller_velocity_meaningful(SonareEngine* engine,
                                                             uint32_t destination_id,
                                                             int meaningful);

/// @brief Reads back @ref sonare_engine_set_controller_velocity_meaningful.
SonareError sonare_engine_controller_velocity_meaningful(SonareEngine* engine,
                                                         uint32_t destination_id,
                                                         int* out_meaningful);

/// @brief The three dimensions MPE carries per note. Mirrors midi::MpeDimension.
typedef enum SONARE_ENUM_BASE {
  SONARE_MPE_DIMENSION_BEND = 0,
  SONARE_MPE_DIMENSION_PRESSURE = 1,
  /// Carried on CC#74.
  SONARE_MPE_DIMENSION_TIMBRE = 2
} SonareMpeDimension;

/// @brief Values in @ref SonareMpeDimension.
#define SONARE_MPE_DIMENSION_COUNT 3

/// @brief Which note a channel-addressed value belongs to when several are
///        sounding on one channel. Mirrors midi::NoteTracking.
/// @details MPE poses the question and declines to answer it — "When there is
///          more than one concurrent Active Note on a Member Channel,
///          implementation of how controllers affect the notes is up to the
///          Device" — so this is a choice a host makes rather than a rule it
///          follows. A released note is never selected, whatever the rule and
///          however long a pedal keeps it sounding.
typedef enum SONARE_ENUM_BASE {
  /// The most recently started. The default.
  SONARE_NOTE_TRACKING_LAST = 0,
  SONARE_NOTE_TRACKING_LOWEST = 1,
  SONARE_NOTE_TRACKING_HIGHEST = 2,
  /// Every sounding note, which is the rule under which the ambiguity does not
  /// arise.
  SONARE_NOTE_TRACKING_ALL = 3
} SonareNoteTracking;

/// @brief Values in @ref SonareNoteTracking.
#define SONARE_NOTE_TRACKING_COUNT 4

/// @brief Sets the note-attribution rule for one per-note dimension.
/// @details Control-thread API. Set per dimension because the useful answers
///          differ: pressure following the newest note while bend reaches every
///          one is a real configuration, not a mistake. It is read only inside
///          an MPE zone — outside one a channel-addressed value is channel-wide
///          by definition — and only while more than one note is sounding on
///          the channel, which an MPE sender avoids by giving each note its own
///          member channel. Returns SONARE_ERROR_NOT_SUPPORTED for a
///          destination whose instrument has nowhere to put a profile.
SonareError sonare_engine_set_controller_note_tracking(SonareEngine* engine,
                                                       uint32_t destination_id, int dimension,
                                                       int tracking);

/// @brief Reads back @ref sonare_engine_set_controller_note_tracking.
SonareError sonare_engine_controller_note_tracking(SonareEngine* engine, uint32_t destination_id,
                                                   int dimension, int* out_tracking);

/// @brief Sets how one channel of a destination's instrument treats a note-on
///        while another note on that channel is still held.
/// @details Control-thread API. Returns SONARE_ERROR_NOT_SUPPORTED for a
///          destination whose instrument has no articulation of its own, rather
///          than succeeding quietly: a discarded mode is indistinguishable from
///          one that took until two notes overlap.
///
///          SONARE_ARTICULATION_MONO_LEGATO is a request, not a guarantee. An
///          engine whose exciter is spent at the onset — anything struck or
///          plucked — and a target pitch below what the engine's delay line can
///          hold both fall back to an ordinary note, which
///          @ref sonare_engine_legato_fallback_count counts.
///
///          The setting belongs to the bound instrument: binding another one to
///          the destination replaces it with that instrument's own (poly for a
///          new one) and starts the legato fallback count from zero.
SonareError sonare_engine_set_articulation(SonareEngine* engine, uint32_t destination_id,
                                           uint8_t channel, int articulation);

/// @brief Reads back @ref sonare_engine_set_articulation.
SonareError sonare_engine_articulation(SonareEngine* engine, uint32_t destination_id,
                                       uint8_t channel, int* out_articulation);

/// @brief How many times a legato continuation was asked for and refused, so
///        the note started a voice of its own instead.
/// @details Counted rather than inferred: a refusal sounds like an ordinary
///          note, so nothing in the audio separates "this engine declines
///          legato" from "the mode was never set".
///
///          Refuses on the same terms as the two calls above rather than
///          answering zero: an instrument that never had an articulation has
///          refused nothing, and a host reading that zero would read it as
///          "every slur took" — the reading this counter exists to prevent.
/// @param out_count Receives the count on success and is zeroed on entry.
SonareError sonare_engine_legato_fallback_count(SonareEngine* engine, uint32_t destination_id,
                                                size_t* out_count);

/// @brief Sets the rig of one part, or of the destination default, on a
///        destination's instrument.
/// @details Control-thread API. The rig is what sits between the part's voices
///          and the mix: the instrument's default for the part's program
///          (mode 0), nothing (mode 1, the voice's direct output), or an
///          explicit chain of inserts (mode 2) that replaces the default.
///          Takes the same arguments as @ref sonare_project_set_part_rig, so a
///          project entry can be pushed to a live engine unchanged. The
///          instrument rebuilds its chains at once; a note already sounding
///          keeps its tail.
/// @param destination_id MIDI destination id of the bound instrument.
/// @param part GS part slot 0-15, or 0xFF for the destination default.
/// @param mode 0 bank, 1 none, 2 chain (the project's SonarePartRigMode).
/// @param inserts_json Required for mode 2, NULL otherwise; the format and
///        limits of @ref sonare_project_set_part_rig.
/// @return SONARE_ERROR_INVALID_PARAMETER for an out-of-range part or mode,
///         inserts that do not match the mode, malformed @p inserts_json, an
///         invalid chain, or a destination with no instrument;
///         SONARE_ERROR_NOT_SUPPORTED for an
///         instrument without part rigs (the built-in synth, a callback
///         instrument) or a chain in a build without mastering.
SonareError sonare_engine_set_part_rig(SonareEngine* engine, uint32_t destination_id, uint8_t part,
                                       int mode, const char* inserts_json);

/// @brief Binds a full 7-bit/14-bit CC, RPN, or NRPN descriptor to the live engine.
/// @details Control-thread API. Uses the same descriptor and validation as project MIDI
///          learn/conversion. After binding, @ref sonare_engine_push_midi_cc still routes the
///          MIDI event to the destination instrument by default and maps the controller value into
///          [min_value, max_value] for the bound parameter. A matching accepted binding with
///          consume enabled suppresses forwarding to the instrument.
/// @return SONARE_ERROR_INVALID_STATE when the binding table is full (a rebind of
///         a bound controller and channel replaces it and always fits);
///         SONARE_ERROR_OUT_OF_MEMORY if allocation fails.
SonareError sonare_engine_bind_midi_cc(SonareEngine* engine, const SonareMidiCcBinding* binding);
/// @brief Clears all live MIDI CC to parameter bindings.
/// @return SONARE_ERROR_OUT_OF_MEMORY if the empty table cannot be allocated.
///         On failure, the old bindings stay in place.
SonareError sonare_engine_clear_midi_cc_bindings(SonareEngine* engine);
/// @brief Installs/replaces a live non-destructive MIDI-FX insert for one destination.
/// @details Control-thread API. The JSON accepts the same fields as
///          @ref sonare_project_bake_midi_fx, but scheduled/live MIDI events are
///          transformed at dispatch time and clip contents are not modified.
SonareError sonare_engine_set_midi_fx(SonareEngine* engine, uint32_t destination_id,
                                      const char* config_json);
/// @brief Clears the live MIDI-FX insert on one destination.
SonareError sonare_engine_clear_midi_fx(SonareEngine* engine, uint32_t destination_id);
/// @brief Enables the engine-owned live MIDI input source for a destination.
/// @details Hosts can push input events with
///          `sonare_engine_push_midi_input_*`; the engine drains them at block
///          start through the same `set_midi_input_source` path used by native
///          C++ hosts. `destination_id` selects the realtime MIDI destination.
///          Each push takes an offset into the next block drained, not a clock
///          position: an absolute timestamp from a running clock lands every
///          event on the last frame of that block.
///          A live device session selects its own source. Source registration
///          and clearing require any live device session to be stopped.
SonareError sonare_engine_set_midi_input_source(SonareEngine* engine, uint32_t destination_id);
/// @brief Clears the engine-owned live MIDI input source.
SonareError sonare_engine_clear_midi_input_source(SonareEngine* engine);
/// @brief Number of queued events in the engine-owned live MIDI input source.
SonareError sonare_engine_midi_input_pending_count(SonareEngine* engine, size_t* out_count);
/// @brief Pushes a live MIDI note-on to the engine-owned MIDI input source.
/// @param note Key (0..127).
/// @param velocity 7-bit velocity (0..127).
/// @param offset_in_block_samples Offset in samples into the next block drained; clamped to that
///        block's last frame, negative reads as 0. Not an absolute clock position.
/// @return SONARE_ERROR_INVALID_PARAMETER for a NULL engine or an argument outside
///         its MIDI range (the last error names the argument and its range);
///         SONARE_ERROR_NOT_SUPPORTED in a build without the MIDI engine;
///         SONARE_ERROR_INVALID_STATE when the input source is not enabled;
///         SONARE_ERROR_OUT_OF_MEMORY when the input queue is full (retry after a
///         processed block). Arguments are judged before the source state.
SonareError sonare_engine_push_midi_input_note_on(SonareEngine* engine, uint8_t group,
                                                  uint8_t channel, uint8_t note, uint8_t velocity,
                                                  int64_t offset_in_block_samples);
/// @brief Pushes a live MIDI note-off to the engine-owned MIDI input source.
/// @param note Key (0..127).
/// @param velocity 7-bit release velocity (0..127).
/// @param offset_in_block_samples Offset in samples into the next block drained; clamped to that
///        block's last frame, negative reads as 0. Not an absolute clock position.
/// @return SONARE_ERROR_INVALID_PARAMETER for a NULL engine or an argument outside
///         its MIDI range (the last error names the argument and its range);
///         SONARE_ERROR_NOT_SUPPORTED in a build without the MIDI engine;
///         SONARE_ERROR_INVALID_STATE when the input source is not enabled;
///         SONARE_ERROR_OUT_OF_MEMORY when the input queue is full (retry after a
///         processed block). Arguments are judged before the source state.
SonareError sonare_engine_push_midi_input_note_off(SonareEngine* engine, uint8_t group,
                                                   uint8_t channel, uint8_t note, uint8_t velocity,
                                                   int64_t offset_in_block_samples);
/// @brief Pushes a live MIDI control change to the engine-owned MIDI input source.
/// @param controller Controller number (0..127).
/// @param value 7-bit controller value (0..127).
/// @param offset_in_block_samples Offset in samples into the next block drained; clamped to that
///        block's last frame, negative reads as 0. Not an absolute clock position.
/// @return SONARE_ERROR_INVALID_PARAMETER for a NULL engine or an argument outside
///         its MIDI range (the last error names the argument and its range);
///         SONARE_ERROR_NOT_SUPPORTED in a build without the MIDI engine;
///         SONARE_ERROR_INVALID_STATE when the input source is not enabled;
///         SONARE_ERROR_OUT_OF_MEMORY when the input queue is full (retry after a
///         processed block). Arguments are judged before the source state.
SonareError sonare_engine_push_midi_input_cc(SonareEngine* engine, uint8_t group, uint8_t channel,
                                             uint8_t controller, uint8_t value,
                                             int64_t offset_in_block_samples);
/// @brief Pushes a live MIDI pitch bend to the engine-owned MIDI input source.
/// @param bend14 Unsigned 14-bit bend, centre 8192 (0..16383).
/// @param offset_in_block_samples Offset in samples into the next block drained; clamped to that
///        block's last frame, negative reads as 0. Not an absolute clock position.
/// @return SONARE_ERROR_INVALID_PARAMETER for a NULL engine or an argument outside
///         its MIDI range (the last error names the argument and its range);
///         SONARE_ERROR_NOT_SUPPORTED in a build without the MIDI engine;
///         SONARE_ERROR_INVALID_STATE when the input source is not enabled;
///         SONARE_ERROR_OUT_OF_MEMORY when the input queue is full (retry after a
///         processed block). Arguments are judged before the source state.
SonareError sonare_engine_push_midi_input_pitch_bend(SonareEngine* engine, uint8_t group,
                                                     uint8_t channel, uint16_t bend14,
                                                     int64_t offset_in_block_samples);
/// @brief Pushes a live MIDI channel pressure to the engine-owned MIDI input source.
/// @param pressure 7-bit channel pressure (0..127).
/// @param offset_in_block_samples Offset in samples into the next block drained; clamped to that
///        block's last frame, negative reads as 0. Not an absolute clock position.
/// @return SONARE_ERROR_INVALID_PARAMETER for a NULL engine or an argument outside
///         its MIDI range (the last error names the argument and its range);
///         SONARE_ERROR_NOT_SUPPORTED in a build without the MIDI engine;
///         SONARE_ERROR_INVALID_STATE when the input source is not enabled;
///         SONARE_ERROR_OUT_OF_MEMORY when the input queue is full (retry after a
///         processed block). Arguments are judged before the source state.
SonareError sonare_engine_push_midi_input_channel_pressure(SonareEngine* engine, uint8_t group,
                                                           uint8_t channel, uint8_t pressure,
                                                           int64_t offset_in_block_samples);
/// @brief Pushes a live MIDI polyphonic key pressure to the engine-owned MIDI input source.
/// @param note Key the pressure belongs to (0..127).
/// @param pressure 7-bit key pressure (0..127).
/// @param offset_in_block_samples Offset in samples into the next block drained; clamped to that
///        block's last frame, negative reads as 0. Not an absolute clock position.
/// @return SONARE_ERROR_INVALID_PARAMETER for a NULL engine or an argument outside
///         its MIDI range (the last error names the argument and its range);
///         SONARE_ERROR_NOT_SUPPORTED in a build without the MIDI engine;
///         SONARE_ERROR_INVALID_STATE when the input source is not enabled;
///         SONARE_ERROR_OUT_OF_MEMORY when the input queue is full (retry after a
///         processed block). Arguments are judged before the source state.
SonareError sonare_engine_push_midi_input_poly_pressure(SonareEngine* engine, uint8_t group,
                                                        uint8_t channel, uint8_t note,
                                                        uint8_t pressure,
                                                        int64_t offset_in_block_samples);
/// @brief Queues an immediate live MIDI note-on to a MIDI destination.
/// Pass -1 for the next block head. Values below -1 are refused.
SonareError sonare_engine_push_midi_note_on(SonareEngine* engine, uint32_t destination_id,
                                            uint8_t group, uint8_t channel, uint8_t note,
                                            uint8_t velocity, int64_t render_frame);
/// @brief Queues an immediate live MIDI note-off to a MIDI destination.
/// Pass -1 for the next block head. Values below -1 are refused.
SonareError sonare_engine_push_midi_note_off(SonareEngine* engine, uint32_t destination_id,
                                             uint8_t group, uint8_t channel, uint8_t note,
                                             uint8_t velocity, int64_t render_frame);
/// @brief Queues an immediate (live) MIDI control change to a MIDI destination.
/// @details Routed through the engine's queueable scalar MIDI command path; the
///          synthesized MIDI 1.0 CC reaches the registered host instrument at
///          @p render_frame. Values are 7-bit; channel 0..15, group 0..15.
/// @param destination_id MIDI destination id (clip/instrument destination).
/// @param group UMP group (0..15).
/// @param channel MIDI channel (0..15).
/// @param controller Controller number (0..127).
/// @param value 7-bit controller value (0..127).
/// @param render_frame Render-frame time to apply, or -1 for the next block head.
///         Values below -1 are refused.
SonareError sonare_engine_push_midi_cc(SonareEngine* engine, uint32_t destination_id, uint8_t group,
                                       uint8_t channel, uint8_t controller, uint8_t value,
                                       int64_t render_frame);
/// @brief Queues an immediate (live) MIDI pitch bend to a MIDI destination.
/// @details The three per-note expression dimensions travel as a single-word
///          MIDI 1.0 UMP on the engine's queueable command path, which is what
///          carries them unchanged at their own width: a bend is 14-bit and no
///          7-bit scalar command can spell it.
/// @param destination_id MIDI destination id (clip/instrument destination).
/// @param group UMP group (0..15).
/// @param channel MIDI channel (0..15).
/// @param bend14 Unsigned 14-bit bend, centre 8192 (0..16383).
/// @param render_frame Render-frame time to apply, or -1 for the next block head.
///         Values below -1 are refused.
SonareError sonare_engine_push_midi_pitch_bend(SonareEngine* engine, uint32_t destination_id,
                                               uint8_t group, uint8_t channel, uint16_t bend14,
                                               int64_t render_frame);
/// @brief Queues an immediate (live) MIDI channel pressure to a MIDI destination.
/// @param pressure 7-bit channel pressure (0..127).
/// @param render_frame Render-frame time to apply, or -1 for the next block head.
///         Values below -1 are refused.
SonareError sonare_engine_push_midi_channel_pressure(SonareEngine* engine, uint32_t destination_id,
                                                     uint8_t group, uint8_t channel,
                                                     uint8_t pressure, int64_t render_frame);
/// @brief Queues an immediate (live) MIDI polyphonic key pressure to a MIDI destination.
/// @param note Key the pressure belongs to (0..127).
/// @param pressure 7-bit key pressure (0..127).
/// @param render_frame Render-frame time to apply, or -1 for the next block head.
///         Values below -1 are refused.
SonareError sonare_engine_push_midi_poly_pressure(SonareEngine* engine, uint32_t destination_id,
                                                  uint8_t group, uint8_t channel, uint8_t note,
                                                  uint8_t pressure, int64_t render_frame);
/// @brief Queues a MIDI panic (all-notes-off) releasing every sounding note.
/// @param render_frame Render-frame time to apply, or -1 for the next block head.
///         Values below -1 are refused.
SonareError sonare_engine_push_midi_panic(SonareEngine* engine, int64_t render_frame);
/// @brief Queues an immediate (live) MIDI SysEx message to a MIDI destination.
/// @details Instrument state is prepared on the control thread, then the bytes
///          are copied into a bounded engine store and
///          a scalar-only command referencing the store slot is enqueued (no
///          pointer crosses the realtime queue, keeping it WASM
///          SharedArrayBuffer-safe). The audio thread dispatches the SysEx to the
///          destination instrument at @p render_frame, where a SoundFont/GS
///          instrument feeds it to the GS layer (GS Reset / GM System On /
///          insertion-effect config). @p data is the full SysEx frame including
///          the leading 0xF0 and trailing 0xF7.
/// @param destination_id MIDI destination id (clip/instrument destination).
/// @param data SysEx bytes (0xF0..0xF7 frame). Must be non-NULL.
/// @param size Byte count; must be 1..512.
/// @param render_frame Render-frame time to apply, or -1 for the next block head.
///         Values below -1 are refused.
/// @return SONARE_ERROR_INVALID_PARAMETER if the payload is malformed or the
///         destination instrument cannot prepare it (permanent);
///         SONARE_ERROR_OUT_OF_MEMORY if allocation fails or the bounded payload
///         store or command queue is full (retry after a processed block).
SonareError sonare_engine_push_midi_sysex(SonareEngine* engine, uint32_t destination_id,
                                          const uint8_t* data, size_t size, int64_t render_frame);
/// @brief Queues one immediate (live) raw UMP message to a MIDI destination.
/// @details Carries a MIDI 2.0 channel-voice message (MT 0x4) at its full width,
///          as well as any other packet of 1 to 4 words. A multi-word message is
///          copied into a bounded, allocation-free engine slot ring and a
///          scalar-only command referencing the slot is enqueued. Utility (MT 0x0),
///          Flex Data (MT 0xD) and UMP Stream (MT 0xF) messages are accepted and
///          discarded at the destination. Data messages (MT 0x3 SysEx7, MT 0x5)
///          are refused: SysEx goes through @ref sonare_engine_push_midi_sysex.
/// @param destination_id MIDI destination id (clip/instrument destination).
/// @param words UMP words, most significant word first. Must be non-NULL.
/// @param word_count Must equal the word count the message type of `words[0]`
///        fixes (1, 2, 3 or 4).
/// @param render_frame Render-frame time to apply, or -1 for the next block head.
///         Values below -1 are refused.
/// @return SONARE_ERROR_INVALID_PARAMETER for a NULL pointer, a word count that
///         does not match the message type, or MT 0x3 / 0x5;
///         SONARE_ERROR_OUT_OF_MEMORY when the slot ring or command queue is
///         full (transient back-pressure; retry after a process block).
SonareError sonare_engine_push_midi_ump(SonareEngine* engine, uint32_t destination_id,
                                        const uint32_t* words, size_t word_count,
                                        int64_t render_frame);
/// @brief Pushes one raw UMP message to the engine-owned MIDI input source.
/// @details The input-source counterpart of @ref sonare_engine_push_midi_ump,
///          delivered through the same block-start drain as
///          `sonare_engine_push_midi_input_*`. The message type rules are the
///          same: MT 0x3 / 0x5 are refused, MT 0x0 / 0xD / 0xF are accepted and
///          discarded at the destination.
/// @param words UMP words, most significant word first. Must be non-NULL.
/// @param word_count Must equal the word count the message type of `words[0]`
///        fixes (1, 2, 3 or 4).
/// @param offset_in_block_samples Offset in samples into the next block drained; clamped to that
///        block's last frame, negative reads as 0. Not an absolute clock position.
/// @return SONARE_ERROR_INVALID_PARAMETER for a NULL engine or a malformed or
///         refused message (last error "words do not form a pushable
///         UMP message"); SONARE_ERROR_NOT_SUPPORTED in a build without the MIDI
///         engine; SONARE_ERROR_INVALID_STATE when the input source is not enabled;
///         SONARE_ERROR_OUT_OF_MEMORY when the input queue is full. Words are
///         judged before the source state.
SonareError sonare_engine_push_midi_input_ump(SonareEngine* engine, const uint32_t* words,
                                              size_t word_count, int64_t offset_in_block_samples);
/// @brief Queues a live MIDI 2.0 program change, with an optional bank, to a MIDI destination.
/// @details Packs one MIDI 2.0 Program Change (bank and program in a single message)
///          and hands it to the same path as @ref sonare_engine_push_midi_ump, so
///          the receiver's own gates apply (for a GS instrument, RX PROGRAM CHANGE
///          and RX BANK SELECT). Which receivers select programs: the SoundFont
///          player (@ref sonare_engine_set_sf2_instrument) selects bank and program
///          under its own RX PROGRAM CHANGE / RX BANK SELECT gates; a NativeSynth
///          bound with use_gm_programs
///          (@ref sonare_engine_set_synth_instrument) resolves each
///          channel's voice from the bank and program; a NativeSynth whose patch
///          plays the GM kit (the `drumKit` preset, or a percussion patch with
///          gm_kit on) takes the program as the GS drum-set select on every
///          channel. Every other receiver accepts the message and ignores it: the
///          built-in synth, any other NativeSynth patch, a part with RX PROGRAM
///          CHANGE off, and an MPE member channel. A future-dated op can be evicted by the
///          pending-command bank like any future command. Selection only: no preset is loaded.
/// @param destination_id MIDI destination id (clip/instrument destination).
/// @param group UMP group (0..15).
/// @param channel MIDI channel (0..15).
/// @param program Program number (0..127).
/// @param bank_valid Non-zero to select @p bank_msb / @p bank_lsb with the program;
///        zero keeps the receiver's bank.
/// @param bank_msb Bank select MSB (0..127); must be 0 when @p bank_valid is zero.
/// @param bank_lsb Bank select LSB (0..127); must be 0 when @p bank_valid is zero.
/// @param render_frame Render-frame time to apply, or -1 for the next block head.
///         Values below -1 are refused.
/// @return SONARE_ERROR_INVALID_PARAMETER for an out-of-range argument or a
///         non-zero bank with @p bank_valid zero;
///         SONARE_ERROR_OUT_OF_MEMORY when the slot ring or command queue is
///         full (transient back-pressure; retry after a process block).
SonareError sonare_engine_push_midi_program(SonareEngine* engine, uint32_t destination_id,
                                            uint8_t group, uint8_t channel, uint8_t program,
                                            int bank_valid, uint8_t bank_msb, uint8_t bank_lsb,
                                            int64_t render_frame);
/// @brief Pushes a live MIDI 2.0 program change (optional bank) to the engine-owned MIDI input
///        source.
/// @details The input-source counterpart of @ref sonare_engine_push_midi_program;
///          the receiver rules and argument domains are the same.
/// @param offset_in_block_samples Offset in samples into the next block drained; clamped to that
///        block's last frame, negative reads as 0. Not an absolute clock position.
/// @return SONARE_ERROR_INVALID_PARAMETER for a NULL engine, an out-of-range
///         argument or a non-zero bank with @p bank_valid zero (last error names
///         the argument); SONARE_ERROR_NOT_SUPPORTED in a build without the MIDI
///         engine; SONARE_ERROR_INVALID_STATE when the input source is not enabled;
///         SONARE_ERROR_OUT_OF_MEMORY when the input queue is full. Arguments are
///         judged before the source state.
SonareError sonare_engine_push_midi_input_program(SonareEngine* engine, uint8_t group,
                                                  uint8_t channel, uint8_t program, int bank_valid,
                                                  uint8_t bank_msb, uint8_t bank_lsb,
                                                  int64_t offset_in_block_samples);
/// @brief Marks a MIDI destination for external routing (or clears it).
/// @details A destination marked external bypasses the internal instrument rack:
///   its sequenced events are buffered in the engine's external-MIDI output queue
///   for the host to drain with @ref sonare_engine_drain_external_midi and deliver
///   to an external device. Control-thread only. The change takes effect at the
///   next processed block; switching a destination's route first releases its
///   notes and resets its controllers through the old route, and drops its pending
///   MIDI-FX events. Single writer. @p external != 0 marks, 0 clears.
///   At most 16 destinations can be external at once; marking a 17th distinct
///   destination returns @ref SONARE_ERROR_INVALID_STATE instead of silently
///   routing it to the internal rack.
SonareError sonare_engine_set_midi_destination_external(SonareEngine* engine,
                                                        uint32_t destination_id, int external);
/// @brief Enables forwarding MIDI clock/transport bytes to the external queue.
/// @details When enabled, MIDI clock (0xF8) and transport (start/continue/stop)
///   bytes are enqueued tagged with destination 0xFFFFFFFF so external gear can be
///   tempo-synced. Control-thread only; off by default.
SonareError sonare_engine_set_external_midi_clock_enabled(SonareEngine* engine, int enabled);
/// @brief Number of external-MIDI events dropped because the queue was full.
/// @details Advisory telemetry; monotonic within a prepared session.
SonareError sonare_engine_external_midi_dropped_count(const SonareEngine* engine,
                                                      uint64_t* out_count);
/// @brief Drains queued external-MIDI events, lowered to MIDI 1.0 byte messages.
/// @details Each output slot is a @ref SonareExternalMidiEvent. A single queued
///   channel-voice event may lower to more than one output event (e.g. a MIDI 2.0
///   program change with bank select). The engine pops a queue record only while at least
///   four output slots remain, so a record may stay queued even if its lowered messages fit.
///   UMP types that do not lower to MIDI 1.0 (SysEx/Data, Utility, per-note controllers) are
///   skipped. Writes the number
///   of output events to @p out_count. @p max_events must be at least 4 (the most
///   one record can lower to: a MIDI 2.0 registered or assignable controller
///   becomes CC 101/100 or 99/98 plus Data Entry 6/38); call repeatedly until
///   @p out_count is 0 to fully drain. @p max_events 0 is a safe no-op that
///   drains nothing and writes 0 to @p out_count (@p out may then be NULL);
///   1..3 is refused. A supplied @p out_count is zeroed on entry. Host/control-thread only.
SonareError sonare_engine_drain_external_midi(SonareEngine* engine, SonareExternalMidiEvent* out,
                                              size_t max_events, size_t* out_count);
/// @brief Reads the current engine transport state (playing/position/ppq/tempo).
SonareError sonare_engine_get_transport_state(SonareEngine* engine, SonareTransportState* out);

/// @brief Manages a running CoreAudio or CoreMIDI connection to an engine.
typedef struct SonareLiveSession SonareLiveSession;

/// @brief Returns 1 when the live-device family is compiled in and 0 otherwise.
/// @details Callable without a handle. Facades report it as @c features.liveDevices
///          or @c features.live_devices.
int32_t sonare_has_live_devices(void);

/// @brief Audio device identified by its stable UID.
typedef struct {
  char uid[256];               ///< NUL-terminated device UID.
  char name[256];              ///< UTF-8 display name, shortened at a character boundary.
  int32_t input_channels;      ///< Available input channels.
  int32_t output_channels;     ///< Available output channels.
  int32_t is_default_input;    ///< Nonzero for the current default input.
  int32_t is_default_output;   ///< Nonzero for the current default output.
  double nominal_sample_rate;  ///< Nominal device rate in Hz.
} SonareLiveAudioDevice;

/// @brief Snapshot of available audio devices.
typedef struct {
  SonareLiveAudioDevice* items;  ///< Owned array, or NULL when empty.
  size_t count;                  ///< Number of audio devices.
} SonareLiveAudioDeviceList;

/// @brief MIDI source identified by its stable CoreMIDI UID.
typedef struct {
  char uid[256];   ///< Unique ID in decimal, NUL terminated.
  char name[256];  ///< UTF-8 display name, shortened at a character boundary.
} SonareLiveMidiDevice;

/// @brief Snapshot of available MIDI sources.
typedef struct {
  SonareLiveMidiDevice* items;  ///< Owned array, or NULL when empty.
  size_t count;                 ///< Number of MIDI sources.
} SonareLiveMidiDeviceList;

/// @brief Enumerates audio devices. Release with @ref sonare_free_live_audio_device_list.
SonareError sonare_live_audio_devices(SonareLiveAudioDeviceList* out);
/// @brief Enumerates MIDI sources. Release with @ref sonare_free_live_midi_device_list.
SonareError sonare_live_midi_sources(SonareLiveMidiDeviceList* out);
/// @brief Frees and empties an audio device list. NULL is ignored.
void sonare_free_live_audio_device_list(SonareLiveAudioDeviceList* list);
/// @brief Frees and empties a MIDI device list. NULL is ignored.
void sonare_free_live_midi_device_list(SonareLiveMidiDeviceList* list);

/// @brief Selects a device for one leg of a live session.
typedef enum SONARE_ENUM_BASE {
  SONARE_LIVE_DEVICE_NONE = 0,     ///< Leave this leg disconnected.
  SONARE_LIVE_DEVICE_DEFAULT = 1,  ///< Resolve the default audio device at creation.
  SONARE_LIVE_DEVICE_BY_UID = 2,   ///< Resolve the supplied stable UID.
} SonareLiveDeviceSelect;

/// @brief Live session settings. Start with @ref sonare_live_session_config_init.
typedef struct {
  uint32_t struct_size;                 ///< sizeof(SonareLiveSessionConfig).
  SonareLiveDeviceSelect audio_output;  ///< Output selection.
  const char* audio_output_uid;         ///< Nonempty UID for BY_UID, NULL otherwise.
  SonareLiveDeviceSelect audio_input;   ///< Input selection.
  const char* audio_input_uid;          ///< Nonempty UID for BY_UID, NULL otherwise.
  SonareLiveDeviceSelect midi_input;    ///< MIDI selection. DEFAULT is unavailable for MIDI.
  const char* midi_input_uid;           ///< Nonempty UID for BY_UID, NULL otherwise.
  int sample_rate;                      ///< Rate in Hz, or 0 for the device's nominal rate.
  int block_size;                       ///< Requested block size in frames. Default 128.
  uint32_t destination_id;              ///< Engine destination for received MIDI.
} SonareLiveSessionConfig;

/// @brief Current state and counters of a live session.
typedef struct {
  int32_t running;                 ///< Nonzero while a device is driving the engine.
  int32_t device_lost;             ///< Nonzero if an audio device disappeared.
  int32_t rate_changed;            ///< Nonzero if an audio device changed its nominal rate.
  int sample_rate;                 ///< Negotiated sample rate in Hz.
  int output_block_size;           ///< Negotiated output frames per block, or 0.
  int input_block_size;            ///< Negotiated input frames per block, or 0.
  double output_latency_ms;        ///< Device-reported output latency.
  double input_latency_ms;         ///< Device-reported input latency.
  uint64_t xrun_count;             ///< Audio device dropouts.
  uint64_t input_overrun_frames;   ///< Input frames discarded at capacity or at high water.
  uint64_t input_underrun_frames;  ///< Low-water repeats and missing output frames after startup.
  uint64_t dropped_midi_events;    ///< MIDI events dropped because capture was full.
} SonareLiveSessionStatus;

#ifdef __cplusplus
static_assert(offsetof(SonareLiveAudioDevice, nominal_sample_rate) == 528,
              "SonareLiveAudioDevice layout drift");
static_assert(offsetof(SonareLiveSessionConfig, audio_output) == sizeof(uint32_t),
              "SonareLiveSessionConfig selector layout drift");
static_assert(offsetof(SonareLiveSessionConfig, sample_rate) ==
                  offsetof(SonareLiveSessionConfig, midi_input_uid) + sizeof(const char*),
              "SonareLiveSessionConfig format layout drift");
static_assert(offsetof(SonareLiveSessionStatus, output_latency_ms) == 6u * sizeof(int32_t),
              "SonareLiveSessionStatus layout drift");
#endif

/// @brief Initializes all selectors to NONE and writes the default block size.
/// @details Initializes caller-provided storage and does not transfer ownership.
void sonare_live_session_config_init(SonareLiveSessionConfig* config);
/// @brief Opens selected devices and starts driving @p engine.
/// @details Requires audio input or output. MIDI capture requires audio output.
///   Default devices are resolved once. Opening re-prepares the engine at the negotiated
///   rate and block size only: the command and telemetry capacities and channel bound of
///   the host's last @ref sonare_engine_prepare stay, the clip-page look-ahead keeps its
///   duration, and the tempo and time-signature maps carry over. If startup fails after
///   engine preparation, the negotiated format and reset transport remain on the engine.
///   If the engine refuses preparation, the error preserves the engine's cause.
///   macOS provides CoreAudio and CoreMIDI. Other platforms report NOT_SUPPORTED.
///   Destroy the engine and its session on the control thread, without concurrent calls.
/// @param out Receives the owned session. Release it with @ref sonare_live_session_destroy.
SonareError sonare_live_session_create(SonareEngine* engine, const SonareLiveSessionConfig* config,
                                       SonareLiveSession** out);
/// @brief Stops and frees the session. NULL is ignored.
/// @details May block while closing devices. Never call from a device callback.
void sonare_live_session_destroy(SonareLiveSession* session);
/// @brief Reads session status. A session whose engine was destroyed reports stopped.
SonareError sonare_live_session_status(const SonareLiveSession* session,
                                       SonareLiveSessionStatus* out);
/// @brief Drains captured channel-voice MIDI. Release with @ref sonare_free_midi_event_list.
SonareError sonare_live_session_captured_midi(SonareLiveSession* session, SonareMidiEventList* out);

#ifdef __cplusplus
}
#endif
