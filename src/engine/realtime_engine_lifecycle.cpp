#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "engine/realtime_engine.h"
#include "engine/realtime_engine_internal.h"
#include "engine/strip_spec.h"
#include "util/constants.h"
#include "util/exception.h"
#include "util/math_utils.h"
#include "util/numeric_validation.h"
#include "util/parameter_checks.h"
#include "util/resource_limits.h"

namespace sonare::engine {

using constants::kDefaultDawSampleRate;

RealtimeEngine::RealtimeEngine() {
#if defined(SONARE_WITH_MIXING)
  owned_master_strip_ = make_channel_strip_from_spec(master_strip_spec_, sample_rate_);
  mixing_runtime_.bind(owned_master_strip_.get());
  TrackMixerRuntime::PreparedMasterStripUpdate update;
  track_mixer_runtime_.prepare_master_strip_update(owned_master_strip_.get(), 0, &update);
  track_mixer_runtime_.commit_master_strip_update(owned_master_strip_.get(), update);
#endif
}

void RealtimeEngine::prepare(double sample_rate, int max_block_size, size_t command_capacity,
                             size_t telemetry_capacity, int max_channels) {
  // Installed timeline clips are frame-addressed; refuse a new rate before any teardown.
  const double effective_sample_rate =
      numeric::finite_positive(sample_rate) ? sample_rate : kDefaultDawSampleRate;
  if (applied_timeline_sample_rate_ > 0.0 &&
      effective_sample_rate != applied_timeline_sample_rate_) {
    throw SonareException(ErrorCode::InvalidState,
                          "sample rate differs from the installed project timeline");
  }
  {
    // The loop is held in quarter notes, so a new rate moves its length in samples.
    CaptureLoop state = current_capture_loop();
    const auto map =
        build_tempo_map(effective_sample_rate, control_tempo_segments_, control_single_tempo_bpm_);
    state.map = map.get();
    check_capture_loop(state, {"sample_rate"});
  }

  bool clip_sysex_prepared = true;
  try {
    clip_sysex_prepared = prepare_impl(effective_sample_rate, max_block_size, command_capacity,
                                       telemetry_capacity, max_channels);
  } catch (...) {
    // Roll forward rather than back. The sequence below adopts the new sample
    // rate, block size and channel count before it sizes the scratch that
    // addresses them, so an engine that kept them after a partial run would let
    // process() stride past buffers still sized for the previous configuration.
    // Restoring the previous configuration instead is not available: preparing
    // rebuilds sub-objects in place and re-prepares bound instruments the engine
    // does not own, so undoing it would re-run the same fallible steps.
    reset_to_unprepared();
    throw;
  }
  // Raised only after prepare_impl() committed, so the engine stays prepared.
  if (!clip_sysex_prepared) {
    throw SonareException(ErrorCode::InvalidState,
                          "a bound instrument refused a scheduled MIDI SysEx; the MIDI "
                          "clip schedule was cleared");
  }
}

void RealtimeEngine::reset_to_unprepared() noexcept {
  // max_block_size_ == 0 is the unprepared sentinel process(),
  // process_with_monitor() and render_offline() all test before anything else,
  // so clearing it is what turns every audio entry point into a clean refusal.
  max_block_size_ = 0;
  prepared_channels_ = static_cast<int>(kMaxAudioChannels);
  prepared_command_capacity_ = kDefaultCommandCapacity;
  prepared_telemetry_capacity_ = kDefaultTelemetryCapacity;
  sample_rate_ = constants::kDefaultDawSampleRate;

  // Release the channel-planar scratch and drop every pointer into it. A vector
  // whose assign() threw is left valid but unspecified, so a previously computed
  // channel pointer can address freed storage; nothing may keep one.
  input_capture_storage_.clear();
  input_capture_channels_.fill(nullptr);
#if defined(SONARE_WITH_ARRANGEMENT)
  for (SysExPayloadSlot& slot : sysex_payload_slots_) {
    // Quiescent CONTROL: no AUDIO command can still borrow these tokens.
    slot.prepared.reset();
    slot.destination_id = 0;
    slot.accepted_order = 0;
    slot.released.store(slot.generation.load(std::memory_order_relaxed), std::memory_order_release);
  }
  sysex_accepted_order_ = 0;
  midi_instrument_storage_.clear();
  midi_instrument_channels_.fill(nullptr);
#if defined(SONARE_WITH_MIXING)
  for (auto& source : midi_instrument_source_channels_) {
    source.fill(nullptr);
  }
#endif
  instrument_swap_tails_.release_storage();
  instrument_swap_fade_frames_ = 0;
  clip_scratch_storage_.clear();
  clip_scratch_channels_.fill(nullptr);
  // configure(0, 0) swaps in an empty bank, which is how the delay lines give
  // their storage back; it allocates nothing and cannot throw.
  clip_pdc_delay_.configure(0, 0);
  for (size_t i = 0; i < pdc_instrument_count_; ++i) {
    instrument_pdc_delays_[i].configure(0, 0);
  }
  pdc_instrument_count_ = 0;
  pdc_total_q8_ = 0;
#endif
#if defined(SONARE_WITH_MIXING)
  monitor_bus_storage_.clear();
  monitor_bus_channels_.fill(nullptr);
#endif
  graph_latency_samples_q8_.store(0, std::memory_order_relaxed);

  // The command and telemetry queues keep whatever capacity they had. Telemetry
  // in particular must stay pushable: reporting kNotPrepared to the host is how
  // a refused block is visible, and the next prepare() re-reserves both.
}

bool RealtimeEngine::prepare_impl(double sample_rate, int max_block_size, size_t command_capacity,
                                  size_t telemetry_capacity, int max_channels) {
  bool clip_sysex_prepared = true;
  // Clamp the queue capacities the same way max_block_size and max_channels are
  // clamped below. The telemetry number is multiplied by the metered lane count
  // before the meter tap reserves, so an unbounded value here is an unbounded
  // allocation rather than merely a deep queue.
  command_capacity = std::min(command_capacity, kMaxCommandCapacity);
  telemetry_capacity = std::min(telemetry_capacity, kMaxTelemetryCapacity);
  max_block_size_ = std::max(max_block_size, 1);
  prepared_channels_ = std::clamp(max_channels, 1, static_cast<int>(kMaxAudioChannels));
  prepared_command_capacity_ = command_capacity;
  prepared_telemetry_capacity_ = telemetry_capacity;
  sample_rate_ = sample_rate;
  tempo_map_.prepare(sample_rate);
  publish_tempo_map_snapshot();
  tempo_map_snapshot_.acquire();
  active_tempo_map_ = tempo_map_snapshot_.current();
  if (active_tempo_map_ == nullptr) active_tempo_map_ = &tempo_map_;
  transport_.prepare(sample_rate, active_tempo_map_);
  clip_player_.prepare(sample_rate, max_block_size_);
  clip_player_.set_tempo_map(active_tempo_map_);
#if defined(SONARE_WITH_GRAPH)
  // An installed graph renders at the engine's rate and block size from here on.
  if (graph::Graph* graph = graph_runtime_.active_graph()) {
    graph->prepare(sample_rate_, max_block_size_);
  }
#endif
  clip_player_.set_page_request_sink(this);
  // Half a second of clip-page look-ahead by default: enough for a streaming
  // host to fetch and supply the next pages before the audio thread reads them
  // at any sane page size, and inert for a fully resident (or non-paged) clip.
  clip_player_.set_page_prefetch_frames(static_cast<int64_t>(sample_rate_ * 0.5));
  // Reserve every offset of the block so AUDIO boundary collection never allocates.
  boundary_splitter_.prepare(static_cast<size_t>(max_block_size_) + 1u);
#if defined(SONARE_WITH_ARRANGEMENT)
  midi_sequencer_.prepare(sample_rate);
  midi_sequencer_.set_tempo_map(active_tempo_map_);
  midi_clock_.prepare(active_tempo_map_);
  // Pre-size the host-instrument render scratch (channel-planar) so the audio
  // path never allocates when an instrument is registered. Re-prepare an
  // already-registered instrument so it matches the new block size.
  size_t instrument_source_outputs = 1;
#if defined(SONARE_WITH_MIXING)
  instrument_source_outputs = kMaxInstrumentSourceOutputs;
#endif
  midi_instrument_storage_.assign(static_cast<size_t>(max_block_size_) *
                                      static_cast<size_t>(prepared_channels_) *
                                      instrument_source_outputs,
                                  0.0f);
  for (int ch = 0; ch < prepared_channels_; ++ch) {
    midi_instrument_channels_[ch] =
        midi_instrument_storage_.data() + ch * static_cast<size_t>(max_block_size_);
  }
#if defined(SONARE_WITH_MIXING)
  const size_t source_stride =
      static_cast<size_t>(prepared_channels_) * static_cast<size_t>(max_block_size_);
  for (size_t source = 0; source < kMaxInstrumentSourceOutputs; ++source) {
    for (int ch = 0; ch < prepared_channels_; ++ch) {
      midi_instrument_source_channels_[source][ch] = midi_instrument_storage_.data() +
                                                     source * source_stride +
                                                     ch * static_cast<size_t>(max_block_size_);
    }
  }
#endif
  // A fade rendered at the previous rate or channel layout no longer fits.
  instrument_swap_tails_.discard_tails();
  instrument_swap_fade_frames_ =
      std::max(1, static_cast<int>(std::lround(kInstrumentSwapFadeMs * sample_rate_ / 1000.0)));
  // PDC clip-bus scratch: the clip player renders here first when an instrument
  // reports latency, so the clip bus can be delayed (phase-aligned with the
  // instruments) before being summed into the source layer.
  clip_scratch_storage_.assign(
      static_cast<size_t>(max_block_size_) * static_cast<size_t>(prepared_channels_), 0.0f);
  for (int ch = 0; ch < prepared_channels_; ++ch) {
    clip_scratch_channels_[ch] =
        clip_scratch_storage_.data() + ch * static_cast<size_t>(max_block_size_);
  }
  // The dispatch tee is the sequencer's permanent sink: it demuxes events to
  // the instrument rack and optionally mirrors them to a live MIDI output seam.
  // Re-prepare every already-registered instrument to the new block size.
  midi_dispatch_sink_.rack = &instrument_rack_;
  midi_dispatch_sink_.external = &external_midi_queue_;
  external_clock_sync_sink_.queue = &external_midi_queue_;
  midi_sequencer_.set_sink(&midi_dispatch_sink_);
  instrument_rack_.for_each([&](uint32_t destination_id, midi::MidiInstrument* instrument) {
    instrument->prepare(sample_rate_, max_block_size_);
    // Preparing resets the instrument's channel state, which the control copy has to follow.
    sync_instrument_control(destination_id, instrument);
  });
  // Re-prepare clip SysEx against the freshly prepared instruments, all or none.
  midi_sequencer_.acquire_midi_clips_control_quiescent();
  if (const auto& current = midi_sequencer_.control_clips()) {
    std::vector<midi::MidiClipSchedule> refreshed = *current;
    midi::MidiSysExPayloadError error = midi::MidiSysExPayloadError::kNone;
    if (midi::own_sysex_payloads(refreshed, &error, rack_sysex_preparer())) {
      midi_sequencer_.set_midi_clips(std::move(refreshed));
    } else if (error == midi::MidiSysExPayloadError::kOutOfMemory) {
      throw SonareException(ErrorCode::OutOfMemory, "could not allocate MIDI SysEx operations");
    } else {
      midi_sequencer_.set_midi_clips({});
      clip_sysex_prepared = false;
    }
    midi_sequencer_.acquire_midi_clips_control_quiescent();
  }
  // Size the PDC delays from whatever instruments are already bound (their
  // latency is known now that they have been prepared). A failure here is an
  // allocation failure like any other in prepare(): report it the same way, so
  // the caller does not get a prepared engine that silently renders its
  // instruments out of phase with the clip bus.
  SONARE_CHECK_MSG(recompute_pdc(), ErrorCode::OutOfMemory,
                   "could not allocate the latency compensation delays");
#endif
  metronome_.prepare(sample_rate, active_tempo_map_);
#if defined(SONARE_WITH_MIXING)
  // The master meter measures true peak as well as LUFS, so the true_peak_db /
  // max_true_peak_db fields of every telemetry record carry an ITU-R BS.1770-4
  // inter-sample reading instead of resting at the dB floor. 4x oversampling is
  // the standard's minimum and the same configuration the mixer channel strips
  // meter with, so the engine and the mixer report one quantity rather than two.
  // The oversampling buffers are sized here (non-RT); the per-block path stays
  // allocation-free.
  meter_tap_.prepare(sample_rate, max_block_size_, 0,
                     telemetry_capacity *
                         (TrackMixerRuntime::kMaxTrackLanes + TrackMixerRuntime::kMaxBusLanes + 2),
                     mixing::kPublishedMeterConfig);
  // Spectrum/vectorscope snapshots are interval-gated, so a shallower per-target
  // ring depth than the meter tap suffices.
  prepare_scope_tap();
#endif
  automation_.prepare(sample_rate, active_tempo_map_);
  // Audio-thread base-value table (manual-value restore on lane
  // release): sized here so record_parameter_base()/release_parameter_base()
  // never (re)allocate on the audio thread. Unconditional -- reserved and
  // host-registered targets are tracked identically.
  parameter_base_table_.prepare(kParameterBaseTableSlots, kParameterBaseTableMaxEntries);
  parameter_base_overflow_count_ = 0;
  parameter_base_overflow_reported_ = 0;
  automation_.set_lane_release_callback(&RealtimeEngine::release_parameter_base_thunk, this);
#if defined(SONARE_WITH_GRAPH)
  automation_.set_external_target_resolver(&RealtimeEngine::resolve_graph_parameter_thunk, this);
#endif
#if defined(SONARE_WITH_MIXING) || defined(SONARE_WITH_ARRANGEMENT)
  // Route reserved engine-namespace automation lanes (mixer fader/pan) straight
  // to the mixer runtimes instead of the bound-processor table.
  automation_.set_engine_param_router(&RealtimeEngine::route_engine_parameter_thunk, this,
                                      kEngineParamNamespaceMask, kEngineParamNamespace);
  // The router claims three disjoint id namespaces (mixer fader/pan, strip
  // inserts, hosted-instrument params), which a single mask/match cannot
  // express, so gate it on parameter_target_reserved (static and pure: safe as
  // an audio-thread fn ptr).
  automation_.set_engine_param_gate(&RealtimeEngine::parameter_target_reserved);
#endif
  input_capture_storage_.assign(
      static_cast<size_t>(max_block_size_) * static_cast<size_t>(prepared_channels_), 0.0f);
  for (int ch = 0; ch < prepared_channels_; ++ch) {
    input_capture_channels_[ch] =
        input_capture_storage_.data() + ch * static_cast<size_t>(max_block_size_);
  }
#if defined(SONARE_WITH_MIXING)
  mixing_runtime_.prepare(sample_rate_, max_block_size_, prepared_channels_);
  monitor_runtime_.prepare(sample_rate_, max_block_size_);
  track_mixer_runtime_.prepare(sample_rate_, max_block_size_);
  track_mixer_runtime_.prepare_input_routing(static_cast<int>(std::lround(
      sample_rate_ * static_cast<double>(rt::kClickGuardMs) / constants::kMsPerSecondD)));
  update_reported_graph_latency();
  monitor_bus_storage_.assign(
      static_cast<size_t>(max_block_size_) * static_cast<size_t>(prepared_channels_), 0.0f);
  for (int ch = 0; ch < prepared_channels_; ++ch) {
    monitor_bus_channels_[ch] =
        monitor_bus_storage_.data() + ch * static_cast<size_t>(max_block_size_);
  }
#endif
  commands_.reserve(next_power_of_2(std::max<size_t>(command_capacity, 2)));
  // Telemetry is a single-producer queue with the audio thread as its only
  // producer; reserve it here so process()/enqueue_telemetry never push to an
  // unreserved (capacity 0) queue and silently drop records.
  telemetry_.reserve(next_power_of_2(std::max<size_t>(telemetry_capacity, 2)));
  clip_page_requests_.reserve(next_power_of_2(std::max<size_t>(telemetry_capacity, 2)));
  clip_page_request_overflow_count_.store(0, std::memory_order_relaxed);
  pending_.clear();
#if defined(SONARE_WITH_ARRANGEMENT)
  // The commands dropped above can no longer release their slots; hand them all back.
  for (UmpSlot& slot : ump_slots_) {
    slot.released.store(slot.generation.load(std::memory_order_relaxed), std::memory_order_release);
  }
  for (SysExPayloadSlot& slot : sysex_payload_slots_) {
    slot.prepared.reset();
    slot.destination_id = 0;
    slot.accepted_order = 0;
    slot.released.store(slot.generation.load(std::memory_order_relaxed), std::memory_order_release);
  }
  sysex_payload_cursor_ = 0;
  sysex_accepted_order_ = 0;
  last_midi_sysex_push_status_.store(MidiSysExPushStatus::kNotAttempted, std::memory_order_relaxed);
#endif
  // Pre-size the engine-level smoothers so kSetParamSmoothed never allocates on
  // the audio thread; mark all slots inactive.
  applied_param_smoothing_ms_ = param_smoothing_ms_.load(std::memory_order_relaxed);
  for (SmoothedParam& slot : smoothed_params_) {
    slot.active = false;
    slot.assigned = false;
    slot.target_id = 0;
    slot.smoother.prepare(sample_rate_, applied_param_smoothing_ms_);
    slot.smoother.reset(0.0f);
  }
#if defined(SONARE_WITH_MIXING)
  for (MasterInsertAutoSlot& slot : master_insert_auto_slots_) {
    slot.active = false;
    slot.assigned = false;
    slot.insert_index = 0;
    slot.param_id = 0;
    slot.smoother.prepare(sample_rate_, rt::kClickGuardMs);
    slot.smoother.reset(0.0f);
  }
  master_insert_automation_overflow_count_ = 0;
#endif
#if defined(SONARE_WITH_ARRANGEMENT)
  for (InstrumentAutoSlot& slot : instrument_auto_slots_) {
    slot.active = false;
    slot.assigned = false;
    slot.destination_id = 0;
    slot.param_id = 0;
    slot.smoother.prepare(sample_rate_, rt::kClickGuardMs);
    slot.smoother.reset(0.0f);
  }
  instrument_automation_overflow_count_.reset();
  // The destination table is NOT cleared here: reserved ids handed out before a
  // re-prepare must keep resolving to the destination they were minted for.
#endif
  insert_automation_overflow_reported_ = 0;
  telemetry_overflow_count_ = 0;
  automation_bind_overflow_reported_ = automation_.bind_target_overflow_count();
  automation_stale_lane_reported_ = automation_.stale_lane_apply_count();
  return clip_sysex_prepared;
}

std::shared_ptr<transport::TempoMap> RealtimeEngine::build_tempo_map(
    double sample_rate, const std::vector<transport::TempoSegment>& segments,
    double single_bpm) const {
  auto map = std::make_shared<transport::TempoMap>();
  map->prepare(sample_rate);
  if (!segments.empty()) {
    map->set_segments(segments);
  } else {
    // Empty map: fall back to the last single tempo (default 120 BPM), not a
    // hardcoded default that would discard an earlier set_tempo().
    map->set_segments({{0.0, single_bpm, 0.0}});
  }
  return map;
}

RealtimeEngine::CaptureLoop RealtimeEngine::current_capture_loop() const noexcept {
  const transport::TransportState transport = transport_.snapshot_control();
  const transport::TempoMap* snapshot = control_tempo_map();
  CaptureLoop state;
  state.offset_samples = record_offset_samples_.load(std::memory_order_acquire);
  state.armed = capture_sink_.armed();
  state.punch = capture_sink_.punch_enabled();
  state.looping = transport.looping;
  state.loop_start_ppq = transport.loop_start_ppq;
  state.loop_end_ppq = transport.loop_end_ppq;
  state.map = snapshot;
  return state;
}

void RealtimeEngine::check_capture_loop(const CaptureLoop& state,
                                        std::initializer_list<const char*> subjects,
                                        CaptureLoopBound bound) {
  if (!state.armed || !state.punch || !state.looping ||
      !(state.loop_end_ppq > state.loop_start_ppq)) {
    return;
  }
  // The wrap carries input back onto the pass just played, and only that one.
  const int64_t pass = numeric::saturating_sub(state.map->ppq_to_sample(state.loop_end_ppq),
                                               state.map->ppq_to_sample(state.loop_start_ppq));
  if (state.offset_samples <= pass) return;

  std::vector<std::string> recorded_subjects;
  for (const char* subject : subjects) recorded_subjects.emplace_back(subject);
  if (bound == CaptureLoopBound::kOffsetWithinLoop) {
    util::check::refuse_relation(std::move(recorded_subjects),
                                 "{0} must be at most the loop length, " + std::to_string(pass) +
                                     " samples, while capture is armed with punch on");
  }
  const std::string positions = subjects.size() == 2 ? "{0} and {1}" : "{0}";
  util::check::refuse_relation(std::move(recorded_subjects),
                               positions + " must keep the loop at least " +
                                   std::to_string(state.offset_samples) +
                                   " samples long while capture is armed with punch on");
}

void RealtimeEngine::publish_tempo_map_snapshot() {
  auto map = build_tempo_map(sample_rate_, control_tempo_segments_, control_single_tempo_bpm_);
  if (!control_time_signatures_.empty()) {
    map->set_time_signatures(control_time_signatures_);
  } else {
    map->set_time_signatures({{0.0, control_single_time_sig_}});
  }
  tempo_map_snapshot_.publish(std::move(map));
}

void RealtimeEngine::adopt_tempo_map_snapshot() noexcept {
  tempo_map_snapshot_.acquire();
  const transport::TempoMap* map = tempo_map_snapshot_.current();
  if (map == nullptr || map == active_tempo_map_) return;
  active_tempo_map_ = map;
  transport_.set_tempo_map(active_tempo_map_);
  clip_player_.set_tempo_map(active_tempo_map_);
  automation_.set_tempo_map(active_tempo_map_);
  metronome_.set_tempo_map(active_tempo_map_);
#if defined(SONARE_WITH_ARRANGEMENT)
  midi_clock_.prepare(active_tempo_map_);
  // The superseded snapshot may be reclaimed by the next publish, so live
  // injections must not keep converting through it.
  midi_sequencer_.set_tempo_map(active_tempo_map_);
#endif
}

void RealtimeEngine::prime_offline_parameters(int num_channels, int block_size) {
  // An unprepared engine has nothing to settle; the offline entry points reject
  // it separately.
  if (max_block_size_ <= 0 || num_channels <= 0) return;
  if (block_size > max_block_size_) {
    throw SonareException(ErrorCode::InvalidParameter,
                          "block size exceeds the prepared block size");
  }
  const int frames = std::max(1, block_size);

  // Apply the queued commands first; they set the smoother targets this call
  // exists to snap.
  flush_control_commands();
  reset_processing_now();

  const bool was_playing = transport_.playing();
  transport_.stop();
  // Resolve what one block would set -- published snapshots, automation at the
  // start position, lane gate targets -- without rendering: any processor
  // advanced here would make the bounce diverge from a plain render_offline().
  adopt_tempo_map_snapshot();
#if defined(SONARE_WITH_GRAPH)
  graph_runtime_.acquire();
#endif
  automation_.acquire_lanes();
#if defined(SONARE_WITH_MIXING)
  track_mixer_runtime_.prime_lane_controls();
#endif
  automation_.apply(transport_.snapshot(), 0, frames);
  settle_parameters();
  if (was_playing) transport_.play();
}

void RealtimeEngine::set_meter_taps_enabled(bool enabled) noexcept {
  meter_taps_enabled_ = enabled;
#if defined(SONARE_WITH_MIXING)
  track_mixer_runtime_.set_input_peak_capture(enabled);
#endif
}

void RealtimeEngine::render_offline(float* const* out, int num_channels, int64_t total_frames,
                                    int block_size, bool finalize) {
  render_offline_span(out, num_channels, total_frames, block_size, finalize, total_frames);
}

void RealtimeEngine::render_offline_span(float* const* out, int num_channels, int64_t total_frames,
                                         int block_size, bool finalize, int64_t promised_frames) {
  if (out == nullptr || num_channels <= 0 || total_frames < 0) {
    return;
  }
  // Not prepared: max_block_size_ is still 0. Emit a single kNotPrepared record
  // instead of looping one frame at a time and flooding telemetry per frame.
  if (max_block_size_ <= 0) {
    enqueue_error(TelemetryErrorCode::kNotPrepared, transport_.render_frame(),
                  transport_.sample_position(), 0);
    return;
  }
  // An empty last chunk still ends the timeline when asked to.
  if (total_frames == 0) {
    if (finalize) finish_offline_render();
    return;
  }
  // Requesting more planes than prepare() reserved scratch for makes process()
  // silence every block and report through telemetry, which an offline caller
  // reads as a completed render of pure silence. This is a control-thread entry
  // point, so the precondition is reported here instead — every surface calls
  // render_offline, so none of them can render past the prepared width.
  if (num_channels > prepared_channels_) {
    throw SonareException(ErrorCode::InvalidParameter,
                          "requested channel count exceeds the prepared channel "
                          "count");
  }

  if (block_size > max_block_size_) {
    throw SonareException(ErrorCode::InvalidParameter,
                          "block size exceeds the prepared block size");
  }
  const int frames_per_block = std::max(1, block_size);
  // Reuse the member scratch: size it once here, before any state changes, so a
  // failed allocation leaves the transport and metronome as they were.
  render_block_channels_.assign(static_cast<size_t>(num_channels), nullptr);
  // Clips and sequenced MIDI only render (and the playhead only advances)
  // while the transport is rolling, so roll it for the duration of the render
  // and restore the prior state afterwards.
  const bool was_playing = transport_.playing();
  const uint64_t read_misses_before = clip_page_read_misses_.load(std::memory_order_relaxed);
  const MetronomeConfig metronome_config = metronome_.config();
  if (metronome_config.enabled) {
    MetronomeConfig disabled = metronome_config;
    disabled.enabled = false;
    metronome_.set_config(disabled);
  }
  if (!was_playing) {
    transport_.play();
  }
  uint64_t promised_misses = 0;
  for (int64_t frame = 0; frame < total_frames;) {
    int64_t limit = std::min<int64_t>(frames_per_block, total_frames - frame);
    // A block ends at the promised span, so a page read after it is told apart.
    if (frame < promised_frames) limit = std::min(limit, promised_frames - frame);
    const int frames = static_cast<int>(limit);
    for (int ch = 0; ch < num_channels; ++ch) {
      render_block_channels_[static_cast<size_t>(ch)] = out[ch] ? out[ch] + frame : nullptr;
    }
    // The program output only: a bounce never depends on PFL/AFL listening state.
    process_impl(render_block_channels_.data(), nullptr, num_channels, frames, false);
    frame += frames;
    if (frame == promised_frames) {
      promised_misses = clip_page_read_misses_.load(std::memory_order_relaxed) - read_misses_before;
    }
  }
  if (!was_playing) {
    transport_.stop();
  }
  if (metronome_config.enabled) {
    metronome_.set_config(metronome_config);
  }
  // Only a render that ENDS the timeline releases what is still sounding. Doing
  // it unconditionally is what made a chunked bounce lose every note held across
  // a chunk boundary (the note-off fires at the end of chunk N and no note-on is
  // re-sent in chunk N+1) and drop out at every boundary from the cleared delay
  // lines.
  if (finalize) {
    finish_offline_render();
  }
  if (promised_misses != 0) {
    throw SonareException(ErrorCode::InvalidState,
                          "a streamed clip page was not resident, so part of "
                          "the render is silence");
  }
}

ClipSchedule RealtimeEngine::freeze_offline(int num_channels, int64_t total_frames, int block_size,
                                            uint32_t clip_id, double start_ppq, float gain) {
  if (num_channels <= 0 || total_frames <= 0) {
    throw SonareException(ErrorCode::InvalidParameter, "empty render shape");
  }
  auto owned = std::make_shared<ClipAudioStorage>();
  {
    struct SourceLayerScope {
      bool& flag;
      explicit SourceLayerScope(bool& f) : flag(f) { flag = true; }
      ~SourceLayerScope() { flag = false; }
    } scope(source_layer_render_);
    // Timeline-aligned, because replay runs the frozen clip through the same latency again.
    owned->channels = render_offline_aligned(num_channels, total_frames, block_size);
  }

  for (const auto& channel : owned->channels) owned->channel_ptrs.push_back(channel.data());
  owned->refresh_content_signature();
  ClipSchedule schedule{};
  schedule.id = clip_id == 0 ? 1 : clip_id;
  schedule.buffer = {owned->channel_ptrs.data(), num_channels, total_frames};
  schedule.storage = owned;
  schedule.start_ppq = start_ppq;
  schedule.clip_offset_samples = 0;
  schedule.length_samples = total_frames;
  schedule.loop = false;
  schedule.gain = gain;
  schedule.fade_in_samples = 0;
  schedule.fade_out_samples = 0;
  // The frozen clip stands for every source it baked: install it and withdraw
  // the MIDI clips together, so nothing plays both baked and live.
  set_clips({schedule});
#if defined(SONARE_WITH_ARRANGEMENT)
  publish_midi_clips(prepare_midi_clips({}));
#endif
  return schedule;
}

std::vector<std::vector<float>> RealtimeEngine::render_offline_aligned(int num_channels,
                                                                       int64_t total_frames,
                                                                       int block_size) {
  if (num_channels <= 0 || total_frames <= 0) {
    throw SonareException(ErrorCode::InvalidParameter, "empty render shape");
  }
  const int64_t latency = static_cast<int64_t>(render_latency_q8(source_layer_render_) >> 8);
  // The latency tail is rendered and trimmed, so it counts against the offline budget too.
  const std::size_t render_length = util::check::element_total(
      static_cast<std::uint64_t>(total_frames), static_cast<std::uint64_t>(latency),
      resource::kMaxOfflineAudioSamples, "total_frames", "the offline render");
  util::check::element_count(render_length, static_cast<std::uint64_t>(num_channels),
                             resource::kMaxOfflineAudioSamples, "total_frames",
                             "the offline render");
  const int64_t render_frames = static_cast<int64_t>(render_length);
  std::vector<std::vector<float>> channels(static_cast<size_t>(num_channels),
                                           std::vector<float>(render_length, 0.0f));
  std::vector<float*> ptrs;
  ptrs.reserve(channels.size());
  for (auto& channel : channels) ptrs.push_back(channel.data());
  // Clip reads past the span only feed audio the trim drops, so a page the host
  // never supplied for them is not a miss.
  render_offline_span(ptrs.data(), num_channels, render_frames, block_size, true, total_frames);
  for (auto& channel : channels) {
    channel.erase(channel.begin(), channel.begin() + static_cast<std::ptrdiff_t>(latency));
  }
  return channels;
}

void RealtimeEngine::finish_offline_render() noexcept {
#if defined(SONARE_WITH_ARRANGEMENT)
  midi_sequencer_.all_notes_off(midi::DeviceFrame{transport_.render_frame()});
  // The render has ended, so a later swap has no output left to fade into.
  instrument_swap_tails_.end_stream();
#endif
  flush_pdc_delays();
#if defined(SONARE_WITH_MIXING)
  // The true-peak readings run a reconstruction delay behind the audio; end the
  // signal so the last samples' inter-sample peaks reach the reported meters.
  track_mixer_runtime_.flush_meters();
  if (mixing::ChannelStrip* master = mixing_runtime_.strip()) master->flush_meters();
  meter_tap_.flush(transport_.render_frame());
#endif
}

transport::TransportState RealtimeEngine::transport_state_control() const noexcept {
  transport::TransportState state = transport_.snapshot_control();
  const transport::TempoMap& map = *control_tempo_map();
  state.ppq_position = map.sample_to_ppq(state.sample_position);
  state.bpm = map.bpm_at_sample(state.sample_position);
  // Bar fields classify the sample, not the exact ppq it was rounded from.
  const double bar_ppq = map.sample_to_ppq_classify(state.sample_position);
  state.bar_start_ppq = map.bar_start_ppq(bar_ppq);
  state.bar_count = map.ppq_to_bar_beat(bar_ppq).bar;
  state.time_sig = map.time_signature_at_ppq(bar_ppq);
  return state;
}

void RealtimeEngine::set_tempo(double bpm) {
  util::check::within(bpm, transport::kTempoBpmDomain, "bpm");
  std::vector<transport::TempoSegment> segments{{0.0, bpm, 0.0}};
  check_tempo_segments(segments, "bpm");
  control_single_tempo_bpm_ = bpm;
  control_tempo_segments_ = std::move(segments);
  publish_tempo_map_snapshot();
}

void RealtimeEngine::set_tempo_segments(std::vector<transport::TempoSegment> segments) {
  constexpr auto ppq_domain = util::check::real_domain(0.0, transport::kMaxPublicPpq);
  for (size_t i = 0; i < segments.size(); ++i) {
    const auto& segment = segments[i];
    if (!transport::valid_public_ppq(segment.start_ppq)) {
      util::check::refuse_outside(ppq_domain,
                                  util::check::indexed_subject("segments", i, "start_ppq").c_str());
    }
    transport::check_public_tempo_segment(segment, i);
  }
  check_tempo_segments(segments, "segments");
  control_tempo_segments_ = std::move(segments);
  publish_tempo_map_snapshot();
}

void RealtimeEngine::check_tempo_segments(const std::vector<transport::TempoSegment>& segments,
                                          const char* subject) const {
  CaptureLoop state = current_capture_loop();
  const auto map = build_tempo_map(sample_rate_, segments, control_single_tempo_bpm_);
  state.map = map.get();
  check_capture_loop(state, {subject});
}

void RealtimeEngine::set_time_signature(int numerator, int denominator) {
  SONARE_CHECK_MSG(numerator > 0 && denominator > 0, ErrorCode::InvalidParameter,
                   "time signature values must be positive");
  control_single_time_sig_ = {numerator, denominator};
  control_time_signatures_ = {{0.0, {numerator, denominator}}};
  publish_tempo_map_snapshot();
}

void RealtimeEngine::set_time_signature_segments(
    std::vector<transport::TimeSignatureSegment> segments) {
  for (const transport::TimeSignatureSegment& segment : segments) {
    SONARE_CHECK_MSG(transport::valid_public_time_signature_segment(segment),
                     ErrorCode::InvalidParameter,
                     "time signature segments contain invalid timeline or signature values");
  }
  control_time_signatures_ = std::move(segments);
  publish_tempo_map_snapshot();
}

int64_t RealtimeEngine::sample_at_ppq(double ppq) const noexcept {
  const transport::TempoMap& map = *control_tempo_map();
  return map.ppq_to_sample(ppq);
}

void RealtimeEngine::set_loop(double start_ppq, double end_ppq, bool enabled) {
  CaptureLoop state = current_capture_loop();
  state.looping = enabled;
  state.loop_start_ppq = start_ppq;
  state.loop_end_ppq = end_ppq;
  check_capture_loop(state, {"start_ppq", "end_ppq"});
  transport_.set_loop(start_ppq, end_ppq, enabled);
}

void RealtimeEngine::set_markers(std::vector<transport::Marker> markers) {
  markers_.set_markers(std::move(markers));
}

bool RealtimeEngine::marker_by_index(size_t index, transport::Marker* out) const noexcept {
  return markers_.marker_by_index(index, out);
}

bool RealtimeEngine::marker_by_id(uint32_t id, transport::Marker* out) const noexcept {
  return markers_.marker_by_id(id, out);
}

void RealtimeEngine::set_graph_latency_samples_q8(int latency_q8) noexcept {
  graph_latency_samples_q8_.store(std::max(latency_q8, 0), std::memory_order_relaxed);
}

int RealtimeEngine::render_latency_q8(bool source_layer_only) const noexcept {
  int latency_q8 = 0;
#if defined(SONARE_WITH_ARRANGEMENT)
  latency_q8 += pdc_total_q8_;
#endif
#if defined(SONARE_WITH_MIXING)
  latency_q8 += track_mixer_runtime_.latency_samples_q8();
#endif
  if (source_layer_only) return latency_q8;
#if defined(SONARE_WITH_GRAPH)
  latency_q8 += graph_runtime_.latency_samples_q8();
#endif
#if defined(SONARE_WITH_MIXING)
  if (mixing_enabled_.load(std::memory_order_relaxed)) {
    latency_q8 += mixing_runtime_.latency_samples_q8();
  }
#endif
  return latency_q8;
}

void RealtimeEngine::update_reported_graph_latency() noexcept {
  set_graph_latency_samples_q8(render_latency_q8(false));
}

int64_t RealtimeEngine::audible_timeline_sample(int64_t timeline_sample) const noexcept {
  return audible_timeline_sample(timeline_sample,
                                 graph_latency_samples_q8_.load(std::memory_order_relaxed));
}

bool RealtimeEngine::seek_marker(uint32_t marker_id) noexcept {
  return transport_.seek_marker(marker_id, markers_);
}

bool RealtimeEngine::set_loop_from_markers(uint32_t start_marker_id, uint32_t end_marker_id) {
  transport::Marker start{};
  transport::Marker end{};
  if (markers_.marker_by_id(start_marker_id, &start) &&
      markers_.marker_by_id(end_marker_id, &end)) {
    CaptureLoop state = current_capture_loop();
    state.looping = true;
    state.loop_start_ppq = start.ppq;
    state.loop_end_ppq = end.ppq;
    check_capture_loop(state, {"start_marker_id", "end_marker_id"});
  }
  return transport_.set_loop_from_markers(start_marker_id, end_marker_id, markers_);
}

void RealtimeEngine::set_metronome_config(MetronomeConfig config) noexcept {
  metronome_.set_config(config);
}

int64_t RealtimeEngine::count_in_end_sample(int64_t start_sample, int bars) const noexcept {
  return Metronome::count_in_end_sample(*control_tempo_map(), start_sample, bars);
}

void RealtimeEngine::set_clips(std::vector<ClipSchedule> clips) {
  clip_player_.set_clips(std::move(clips), control_tempo_map());
#if defined(SONARE_WITH_ARRANGEMENT)
  maybe_unlock_applied_timeline_rate();
#endif
}

void RealtimeEngine::upsert_clip(ClipSchedule clip) {
  clip_player_.upsert_clip(std::move(clip), control_tempo_map());
#if defined(SONARE_WITH_ARRANGEMENT)
  maybe_unlock_applied_timeline_rate();
#endif
}

bool RealtimeEngine::remove_clip(uint32_t clip_id) {
  if (!clip_player_.remove_clip(clip_id, control_tempo_map())) return false;
#if defined(SONARE_WITH_ARRANGEMENT)
  maybe_unlock_applied_timeline_rate();
#endif
  return true;
}

void RealtimeEngine::set_capture_segment(CaptureSegment segment) noexcept {
  capture_sink_.prepare(segment);
}

void RealtimeEngine::set_capture_armed(bool armed) {
  CaptureLoop state = current_capture_loop();
  state.armed = armed;
  check_capture_loop(state, {"armed"});
  capture_sink_.arm(armed);
}

void RealtimeEngine::set_capture_punch(int64_t start_sample, int64_t end_sample, bool enabled) {
  CaptureLoop state = current_capture_loop();
  state.punch = enabled;
  check_capture_loop(state, {"enabled"});
  capture_sink_.set_punch(start_sample, end_sample, enabled);
}

void RealtimeEngine::set_capture_timing(int64_t offset_samples, int64_t punch_start_sample,
                                        int64_t punch_end_sample, bool punch_enabled) {
  CaptureLoop state = current_capture_loop();
  state.offset_samples = offset_samples;
  state.punch = punch_enabled;
  check_capture_loop(state, {"record_offset_samples"}, CaptureLoopBound::kOffsetWithinLoop);
  capture_sink_.set_punch(punch_start_sample, punch_end_sample, punch_enabled);
  record_offset_samples_.store(offset_samples, std::memory_order_release);
}

void RealtimeEngine::set_record_offset_samples(int64_t offset_samples) {
  CaptureLoop state = current_capture_loop();
  state.offset_samples = offset_samples;
  check_capture_loop(state, {"record_offset_samples"}, CaptureLoopBound::kOffsetWithinLoop);
  record_offset_samples_.store(offset_samples, std::memory_order_release);
}

void RealtimeEngine::reset_capture() noexcept { capture_sink_.reset(); }

void RealtimeEngine::reset_processing_now() noexcept {
  // Instruments are left alone: their reset() is a power-on reset that allocates
  // and discards host-set programs.
#if defined(SONARE_WITH_MIXING)
  track_mixer_runtime_.reset_processing();
  mixing_runtime_.reset_processing();
  monitor_runtime_.reset_processing();
#endif
#if defined(SONARE_WITH_GRAPH)
  graph_runtime_.reset_processing();
#endif
#if defined(SONARE_WITH_ARRANGEMENT)
  // The mixer's reset_processing above already flushed its own PDC banks.
  flush_instrument_pdc_delays();
  instrument_swap_tails_.discard_tails();
#endif
}

}  // namespace sonare::engine
