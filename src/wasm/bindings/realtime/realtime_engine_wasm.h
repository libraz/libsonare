/// @file realtime_engine_wasm.h
/// @brief Shared declaration of the embind realtime-engine facade.
///
/// The facade is large enough that its method implementations are split across
/// several translation units (realtime_engine.cpp + realtime_engine_*.cpp), one
/// per domain. They all define members of the single RealtimeEngineWasm class
/// declared here, and each contributes its slice of the embind class_<> via a
/// registerRealtimeEngine*() helper that the core TU calls while building the
/// one class_ handle. Splitting the registration this way keeps every domain's
/// JS-facing surface unchanged (same class name, same method names).

#pragma once

#ifdef __EMSCRIPTEN__

#include <algorithm>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "rt/command.h"
#include "wasm/bindings/common/common.h"
#if defined(SONARE_WITH_ARRANGEMENT)
#include "arrangement/edit_compiler.h"
#include "midi/synth/sf2_player.h"
#include "midi/ump.h"
#endif

// Canonical AutomationCurve ordinals (Linear=0, Exp=1, Hold=2, SCurve=3) are
// shared with the C ABI and other bindings; conversion is a direct cast.
sonare::automation::CurveType automationCurveFromInt(int curve);
int automationCurveToInt(sonare::automation::CurveType curve);
/// Respells a direct engine refusal under the WASM caller's names for the C entry.
[[noreturn]] void throwDirectCEntryRefusal(const sonare::SonareParameterRefusal& refusal,
                                           const char* entry, const char* root);

/// Runs @p body and respells a parameter refusal it throws under the wasm caller's names for C
/// entry @p entry; every other exception passes through unchanged.
template <typename Body>
decltype(auto) withCEntryRefusal(const char* entry, Body&& body, const char* root = "") {
  try {
    return body();
  } catch (const sonare::SonareParameterRefusal& refusal) {
    throwDirectCEntryRefusal(refusal, entry, root);
  }
}

/// Throws OutOfMemory (transient command-queue back-pressure, as the C ABI codes it) when
/// @p queued is false.
inline void requireEngineCommandQueued(bool queued, const char* message) {
  if (!queued) throw sonare::SonareException(sonare::ErrorCode::OutOfMemory, message);
}

/// Queues @p command on @p engine, or throws OutOfMemory with @p message.
template <typename Engine>
void pushEngineCommand(Engine& engine, const sonare::rt::Command& command, const char* message) {
  requireEngineCommandQueued(engine.push_command(command), message);
}

// Return a sample position in the JS safe-integer range.
double checkedSampleResult(int64_t value, const char* subject);

class RealtimeEngineWasm {
 public:
  // Mirror the C-ABI guard (sonare_engine_prepare): reject a non-positive
  // sample_rate / max_block_size instead of silently falling back to a default,
  // which would leave the engine's sample-rate state internally inconsistent.
  static void validatePrepare(double sample_rate);

  RealtimeEngineWasm(double sample_rate, const emscripten::val& max_block_size,
                     const emscripten::val& command_capacity,
                     const emscripten::val& telemetry_capacity);
  RealtimeEngineWasm(double sample_rate, const emscripten::val& max_block_size,
                     const emscripten::val& command_capacity,
                     const emscripten::val& telemetry_capacity,
                     const emscripten::val& max_channels);
  /// @param max_channels undefined/null takes the engine default.
  void prepare(double sample_rate, const emscripten::val& max_block_size,
               const emscripten::val& command_capacity, const emscripten::val& telemetry_capacity,
               const emscripten::val& max_channels);

  // ---- Transport & timing (realtime_engine_transport.cpp) --------------
  void play(const emscripten::val& render_frame_val);
  void stop(const emscripten::val& render_frame_val);
  void resetMasterLoudnessMeter(const emscripten::val& render_frame_val);
  void settleParameters();
  /// Matches sonare_engine_prime_offline_parameters.
  void primeOfflineParameters(const emscripten::val& num_channels_val,
                              const emscripten::val& block_size_val);
  /// Matches sonare_engine_reset_processor_state.
  void resetProcessorState(const emscripten::val& render_frame_val);
  void settleInsertParameters();
  void applyCommandsDueNowPreservingFuture();
  void flushControlCommands();
  void seekSample(int64_t timeline_sample, const emscripten::val& render_frame_val);
  void seekPpq(double ppq, const emscripten::val& render_frame_val);
  void setTempo(const emscripten::val& bpm);
  void setTempoSegments(emscripten::val segments);
  void setTimeSignature(const emscripten::val& numerator_val,
                        const emscripten::val& denominator_val);
  void setTimeSignatureSegments(emscripten::val segments);
  double sampleAtPpq(double ppq);
  void setLoop(double start_ppq, double end_ppq, bool enabled);
  void setMarkers(emscripten::val markers);
  int markerCount() const;
  emscripten::val markerByIndex(const emscripten::val& index_val) const;
  emscripten::val marker(const emscripten::val& id_val) const;
  void seekMarker(const emscripten::val& id_val, const emscripten::val& render_frame_val);
  void setLoopFromMarkers(const emscripten::val& start_marker_id_val,
                          const emscripten::val& end_marker_id_val);
  void setMetronome(emscripten::val config);
  emscripten::val metronome() const;
  double countInEndSample(int64_t start_sample, const emscripten::val& bars_val) const;
  emscripten::val getTransportState() const;
  double renderFrame() const;

  // ---- Parameters & automation (realtime_engine_params.cpp) ------------
  void addParameter(emscripten::val info);
  int parameterCount() const;
  emscripten::val parameterInfoByIndex(const emscripten::val& index_val) const;
  emscripten::val parameterInfo(double id) const;
  void setAutomationLane(double param_id, emscripten::val points);
  int automationLaneCount() const;
  /// @param smoothed_val undefined/null (or false) queues a step; true queues a ramp.
  void setParameter(double param_id, const emscripten::val& value_val,
                    const emscripten::val& render_frame_val, const emscripten::val& smoothed_val);
  void setParamSmoothingMs(const emscripten::val& smoothing_ms_val);
  void setSoloMute(const emscripten::val& lane_index_val, bool solo, bool mute,
                   const emscripten::val& render_frame_val);
  void setTrackMonitorMode(const emscripten::val& lane_index_val, const emscripten::val& mode_val,
                           const emscripten::val& render_frame_val);
  void clearParameters();

  // ---- MIDI instruments, control & events (realtime_engine_midi.cpp) ---
  void setBuiltinInstrument(const emscripten::val& destination_id_val, emscripten::val config);
  void setMidiClips(emscripten::val clips_val);
  void setSynthInstrument(const emscripten::val& destination_id_val, emscripten::val patch);
  double resolveInstrumentAutomationId(const emscripten::val& destination_id_val,
                                       const std::string& param_name);
  void loadSoundFont(emscripten::val data);
  void setSf2Instrument(const emscripten::val& destination_id_val, emscripten::val config);
#if defined(SONARE_WITH_ARRANGEMENT)
  void bindInstrument(uint32_t destination_id,
                      std::unique_ptr<sonare::midi::MidiInstrument> instrument);
#endif
  void clearMidiInstrument(const emscripten::val& destination_id_val);
  size_t midiInstrumentCount() const;
  void bindMidiCc(emscripten::val binding);
  void clearMidiCcBindings();
  emscripten::val midiCcBindings() const;
  void setControllerProfile(const emscripten::val& destination_id_val,
                            const std::string& preset_name);
  void bindController(const emscripten::val& destination_id_val, emscripten::val binding);
  void clearControllerBindings(const emscripten::val& destination_id_val);
  size_t controllerBindingCount(const emscripten::val& destination_id_val) const;
  void setControllerVelocityMeaningful(const emscripten::val& destination_id_val, bool meaningful);
  bool controllerVelocityMeaningful(const emscripten::val& destination_id_val) const;
  void setControllerNoteTracking(const emscripten::val& destination_id_val,
                                 emscripten::val dimension, emscripten::val tracking);
  emscripten::val controllerNoteTracking(const emscripten::val& destination_id_val,
                                         emscripten::val dimension) const;
  void setArticulation(const emscripten::val& destination_id_val,
                       const emscripten::val& channel_val, emscripten::val articulation);
  emscripten::val articulation(const emscripten::val& destination_id_val,
                               const emscripten::val& channel_val) const;
  uint32_t legatoFallbackCount(const emscripten::val& destination_id_val) const;
  void setPartRig(const emscripten::val& destination_id_val, const emscripten::val& part_val,
                  emscripten::val mode, emscripten::val inserts_json);
  void setMidiFx(const emscripten::val& destination_id_val, const std::string& config_json);
  void clearMidiFx(const emscripten::val& destination_id_val);
  void setMidiInputSource(const emscripten::val& destination_id_val);
  void clearMidiInputSource();
  size_t midiInputPendingCount() const;
  void setMidiDestinationExternal(const emscripten::val& destination_id_val, bool external);
  void setExternalMidiClockEnabled(bool enabled);
  double externalMidiDroppedCount() const;
  size_t externalMidiPendingCount() const;
  emscripten::val drainExternalMidi(const emscripten::val& max_records_val);
  // Scalar scratch drain for the AudioWorklet external-MIDI SAB path. This
  // avoids embind materialising JS arrays/objects in the render callback.
  bool popExternalMidiToScratch();
  uint32_t externalMidiScratchDestinationId() const;
  double externalMidiScratchRenderFrame() const;
  uint32_t externalMidiScratchByteWord() const;
  uint32_t externalMidiScratchByteCount() const;
  void consumeExternalMidiScratch();
  void pushMidiInputNoteOn(const emscripten::val& group_val, const emscripten::val& channel_val,
                           const emscripten::val& note_val, const emscripten::val& velocity_val,
                           const emscripten::val& offset_in_block_samples_val);
  void pushMidiInputNoteOff(const emscripten::val& group_val, const emscripten::val& channel_val,
                            const emscripten::val& note_val, const emscripten::val& velocity_val,
                            const emscripten::val& offset_in_block_samples_val);
  void pushMidiInputCc(const emscripten::val& group_val, const emscripten::val& channel_val,
                       const emscripten::val& controller_val, const emscripten::val& value_val,
                       const emscripten::val& offset_in_block_samples_val);
  void pushMidiNoteOn(const emscripten::val& destination_id_val, const emscripten::val& group_val,
                      const emscripten::val& channel_val, const emscripten::val& note_val,
                      const emscripten::val& velocity_val, const emscripten::val& render_frame_val);
  void pushMidiNoteOff(const emscripten::val& destination_id_val, const emscripten::val& group_val,
                       const emscripten::val& channel_val, const emscripten::val& note_val,
                       const emscripten::val& velocity_val,
                       const emscripten::val& render_frame_val);
  void pushMidiInputPitchBend(const emscripten::val& group_val, const emscripten::val& channel_val,
                              const emscripten::val& bend_val,
                              const emscripten::val& offset_in_block_samples_val);
  void pushMidiInputChannelPressure(const emscripten::val& group_val,
                                    const emscripten::val& channel_val,
                                    const emscripten::val& pressure_val,
                                    const emscripten::val& offset_in_block_samples_val);
  void pushMidiInputPolyPressure(const emscripten::val& group_val,
                                 const emscripten::val& channel_val,
                                 const emscripten::val& note_val,
                                 const emscripten::val& pressure_val,
                                 const emscripten::val& offset_in_block_samples_val);
  void pushMidiCc(const emscripten::val& destination_id_val, const emscripten::val& group_val,
                  const emscripten::val& channel_val, const emscripten::val& controller_val,
                  const emscripten::val& value_val, const emscripten::val& render_frame_val);
  void pushMidiPitchBend(const emscripten::val& destination_id_val,
                         const emscripten::val& group_val, const emscripten::val& channel_val,
                         const emscripten::val& bend_val, const emscripten::val& render_frame_val);
  void pushMidiChannelPressure(const emscripten::val& destination_id_val,
                               const emscripten::val& group_val, const emscripten::val& channel_val,
                               const emscripten::val& pressure_val,
                               const emscripten::val& render_frame_val);
  void pushMidiPolyPressure(const emscripten::val& destination_id_val,
                            const emscripten::val& group_val, const emscripten::val& channel_val,
                            const emscripten::val& note_val, const emscripten::val& pressure_val,
                            const emscripten::val& render_frame_val);
  void pushMidiUmp(const emscripten::val& destination_id_val, const emscripten::val& words_val,
                   const emscripten::val& render_frame_val);
  void pushMidiInputUmp(const emscripten::val& words_val,
                        const emscripten::val& offset_in_block_samples_val);
  void pushMidiInputUmpAtRenderFrame(const emscripten::val& words_val,
                                     const emscripten::val& render_frame_val);
  void pushMidiProgram(const emscripten::val& destination_id_val, const emscripten::val& group_val,
                       const emscripten::val& channel_val, const emscripten::val& program_val,
                       const emscripten::val& bank_valid_val, const emscripten::val& bank_msb_val,
                       const emscripten::val& bank_lsb_val,
                       const emscripten::val& render_frame_val);
  void pushMidiInputProgram(const emscripten::val& group_val, const emscripten::val& channel_val,
                            const emscripten::val& program_val,
                            const emscripten::val& bank_valid_val,
                            const emscripten::val& bank_msb_val,
                            const emscripten::val& bank_lsb_val,
                            const emscripten::val& offset_in_block_samples_val);
  void pushMidiSysex(const emscripten::val& destination_id_val, emscripten::val data,
                     const emscripten::val& render_frame_val);
  void pushMidiPanic(const emscripten::val& render_frame_val);

  // ---- Mixer: tracks, buses, strips (realtime_engine_mixer.cpp) --------
  void setTrackLanes(emscripten::val lanes);
  /// Replaces one lane's sends / sets its output bus, leaving the rest of the lane
  /// list unchanged. Match sonare_engine_set_track_sends / _set_track_output_bus.
  void setTrackSends(const emscripten::val& track_id_val, const emscripten::val& sends_val);
  void setTrackOutputBus(const emscripten::val& track_id_val, const emscripten::val& bus_id_val);
  /// Routes the live input into a lane, stops routing it, and reads which lane it feeds
  /// (undefined for none). Match sonare_engine_set_input_track / _clear_ / _input_track.
  void setInputTrack(const emscripten::val& track_id_val);
  void clearInputTrack();
  emscripten::val inputTrack() const;
#if defined(SONARE_WITH_ARRANGEMENT)
  /// Installs the compiled timeline registered under @p timeline_id (a
  /// ProjectTimeline handle's id) into the stopped engine, all or nothing.
  /// Matches sonare_engine_apply_project_timeline.
  void applyProjectTimeline(const emscripten::val& timeline_id_val);
#endif
  void setLaneSidechain(const emscripten::val& track_id_val,
                        const emscripten::val& insert_index_val,
                        const emscripten::val& source_track_id_val);
  void setTrackBuses(emscripten::val buses);
  /// Keys one insert of a bus strip from a track lane or another bus. Matches
  /// sonare_engine_set_bus_sidechain (busId, insertIndex, sourceKind, sourceId);
  /// sourceKind is a SonareSidechainSourceKind ordinal (0 track / 1 bus).
  void setBusSidechain(const emscripten::val& bus_id_val, const emscripten::val& insert_index_val,
                       const emscripten::val& source_kind_val,
                       const emscripten::val& source_id_val);
  /// Keys one insert of the master strip from a track lane or a bus. Matches
  /// sonare_engine_set_master_sidechain.
  void setMasterSidechain(const emscripten::val& insert_index_val,
                          const emscripten::val& source_kind_val,
                          const emscripten::val& source_id_val);
  /// Matches sonare_engine_can_set_lane_sidechain; returns a SonareSidechainRefusal ordinal.
  int canSetLaneSidechain(const emscripten::val& track_id_val,
                          const emscripten::val& insert_index_val,
                          const emscripten::val& source_track_id_val) const;
  /// Matches sonare_engine_can_set_bus_sidechain.
  int canSetBusSidechain(const emscripten::val& bus_id_val, const emscripten::val& insert_index_val,
                         const emscripten::val& source_kind_val,
                         const emscripten::val& source_id_val) const;
  /// Matches sonare_engine_can_set_master_sidechain.
  int canSetMasterSidechain(const emscripten::val& insert_index_val,
                            const emscripten::val& source_kind_val,
                            const emscripten::val& source_id_val) const;
  void setBusStripJson(const emscripten::val& bus_id_val, const std::string& settings_json);
  void setTrackStripJson(const emscripten::val& track_id_val, const std::string& settings_json);
  void setTrackStripEqBandJson(const emscripten::val& track_id_val,
                               const emscripten::val& band_index_val, const std::string& band_json);
  void setBusStripEqBandJson(const emscripten::val& bus_id_val,
                             const emscripten::val& band_index_val, const std::string& band_json);
  void setTrackStripInsertBypassed(const emscripten::val& track_id_val,
                                   const emscripten::val& insert_index_val, bool bypassed,
                                   bool reset_on_bypass);
  void setMasterStripJson(const std::string& settings_json);
  void setMasterStripEqBandJson(const emscripten::val& band_index_val,
                                const std::string& band_json);
  void setMasterStripInsertBypassed(const emscripten::val& insert_index_val, bool bypassed,
                                    bool reset_on_bypass);
  void setTrackStripInsertParamByName(const emscripten::val& track_id_val,
                                      const emscripten::val& insert_index_val,
                                      const std::string& param_name,
                                      const emscripten::val& value_val);
  bool applyTrackStripInsertParamByNameNow(const emscripten::val& track_id_val,
                                           const emscripten::val& insert_index_val,
                                           const std::string& param_name,
                                           const emscripten::val& value_val);
  void restoreTrackStripInsertParamByName(const emscripten::val& track_id_val,
                                          const emscripten::val& insert_index_val,
                                          const std::string& param_name,
                                          const emscripten::val& value_val);
  void clearTrackStripInsertParameterBases(const emscripten::val& track_id_val);
  void setMasterStripInsertParamByName(const emscripten::val& insert_index_val,
                                       const std::string& param_name,
                                       const emscripten::val& value_val);
  bool applyMasterStripInsertParamByNameNow(const emscripten::val& insert_index_val,
                                            const std::string& param_name,
                                            const emscripten::val& value_val);
  void restoreMasterStripInsertParamByName(const emscripten::val& insert_index_val,
                                           const std::string& param_name,
                                           const emscripten::val& value_val);
  void clearMasterStripInsertParameterBases();
  void setBusStripInsertParamByName(const emscripten::val& bus_id_val,
                                    const emscripten::val& insert_index_val,
                                    const std::string& param_name,
                                    const emscripten::val& value_val);
  bool applyBusStripInsertParamByNameNow(const emscripten::val& bus_id_val,
                                         const emscripten::val& insert_index_val,
                                         const std::string& param_name,
                                         const emscripten::val& value_val);
  void restoreBusStripInsertParamByName(const emscripten::val& bus_id_val,
                                        const emscripten::val& insert_index_val,
                                        const std::string& param_name,
                                        const emscripten::val& value_val);
  void clearBusStripInsertParameterBases(const emscripten::val& bus_id_val);
  void setBusStripInsertBypassed(const emscripten::val& bus_id_val,
                                 const emscripten::val& insert_index_val, bool bypassed,
                                 bool reset_on_bypass);
  double resolveTrackInsertAutomationId(const emscripten::val& track_id_val,
                                        const emscripten::val& insert_index_val,
                                        const std::string& param_name);
  double resolveTrackLaneAutomationId(const emscripten::val& track_id_val,
                                      const std::string& param_name);
  double resolveBusAutomationId(const emscripten::val& bus_id_val, const std::string& param_name);
  double resolveMasterAutomationId(const std::string& param_name);
  double resolveMasterInsertAutomationId(const emscripten::val& insert_index_val,
                                         const std::string& param_name);
  double resolveBusInsertAutomationId(const emscripten::val& bus_id_val,
                                      const emscripten::val& insert_index_val,
                                      const std::string& param_name);
  float insertParameterConstructedValue(const emscripten::val& param_id_val);
  void setTrackStripPan(const emscripten::val& track_id_val, const emscripten::val& pan_val);
  void setTrackStripPanLaw(const emscripten::val& track_id_val, const emscripten::val& pan_law_val);
  void setTrackStripPanMode(const emscripten::val& track_id_val,
                            const emscripten::val& pan_mode_val);
  void setTrackStripDualPan(const emscripten::val& track_id_val,
                            const emscripten::val& left_pan_val,
                            const emscripten::val& right_pan_val);
  void setTrackStripSurroundPan(const emscripten::val& track_id_val,
                                const emscripten::val& pan_val);
  void setBusStripPan(const emscripten::val& bus_id_val, const emscripten::val& pan_val);
  void setBusStripPanLaw(const emscripten::val& bus_id_val, const emscripten::val& pan_law_val);
  void setBusStripPanMode(const emscripten::val& bus_id_val, const emscripten::val& pan_mode_val);
  void setBusStripDualPan(const emscripten::val& bus_id_val, const emscripten::val& left_pan_val,
                          const emscripten::val& right_pan_val);
  void setTrackStripChannelDelaySamples(const emscripten::val& track_id_val,
                                        const emscripten::val& delay_samples_val);

  // ---- Clips & paged providers (realtime_engine_clips.cpp) -------------
  void setClips(emscripten::val clips);
  /// Replaces every published clip carrying `clip.id` with `clip`, or adds it;
  /// other clips keep their storage. Mirrors sonare_engine_upsert_clip.
  void upsertClip(emscripten::val clip);
  /// Removes the clips carrying the id; a RangeError when none does.
  void removeClip(const emscripten::val& clip_id_val);
  emscripten::val prebakedClipChannels(const emscripten::val& clip_id_val) const;
  int clipCount() const;
  emscripten::val popClipPageRequest();
  // Allocation-free scalar variant for the AudioWorklet SAB request ring.
  // popClipPageRequest() remains for public/control-plane callers that need an
  // embind object; process() must use this scratch-backed API instead.
  bool popClipPageRequestToScratch();
  uint32_t clipPageRequestScratchClipId() const;
  double clipPageRequestScratchSample() const;
  double clipPageRequestOverflowCount() const;
  double warpStretchOverflowCount() const;
  void setWarpVoiceCapacity(const emscripten::val& voices_val);
  uint32_t warpVoiceCapacity() const;
  void setClipPagePrefetchFrames(double frames);
  double clipPagePrefetchFrames() const;

  // ---- Capture / recording (realtime_engine_capture.cpp) ---------------
  /// Refuses a capture buffer shape setCaptureBuffer would refuse, without touching the engine.
  void checkCaptureBuffer(const emscripten::val& num_channels_val,
                          const emscripten::val& capacity_frames_val) const;
  void setCaptureBuffer(const emscripten::val& num_channels_val,
                        const emscripten::val& capacity_frames_val);
  void armCapture(bool armed);
  void setCapturePunch(int64_t start_sample, int64_t end_sample, bool enabled);
  void setCaptureSource(emscripten::val source);
  void setRecordOffsetSamples(int64_t offset_samples);
  void setCaptureTiming(int64_t record_offset_samples, int64_t punch_start_sample,
                        int64_t punch_end_sample, bool punch_enabled);
  void setInputMonitor(bool enabled, const emscripten::val& gain_val);
  /// The dry input monitor as one write left it: `{ enabled, gain }`.
  emscripten::val inputMonitor() const;
  void resetCapture();
  emscripten::val captureStatus() const;
  emscripten::val capturedAudio() const;

  // ---- Audio processing, graph & offline (realtime_engine_processing.cpp)
  void setGraph(emscripten::val spec);
  int graphNodeCount() const;
  int graphConnectionCount() const;
  /// @param with_monitor_val undefined/null (or false) returns the program planes; true returns
  ///        `{ output, monitor }` with the cue bus kept out of the program output.
  emscripten::val process(emscripten::val channels_val, const emscripten::val& with_monitor_val);
  void prepareChannels(const emscripten::val& num_channels_val,
                       const emscripten::val& max_frames_val);
  emscripten::val getChannelBuffer(const emscripten::val& channel_val,
                                   const emscripten::val& num_frames_val);
  /// @param with_monitor_val true writes the cue bus into the prepared monitor planes instead of
  ///        folding it into the program planes.
  void processPrepared(const emscripten::val& num_frames_val,
                       const emscripten::val& with_monitor_val);
  void prepareMonitorChannels(const emscripten::val& num_channels_val,
                              const emscripten::val& max_frames_val);
  emscripten::val getMonitorChannelBuffer(const emscripten::val& channel_val,
                                          const emscripten::val& num_frames_val);
  emscripten::val renderOffline(emscripten::val channels_val, const emscripten::val& block_size_val,
                                bool finalize);
  void finishOfflineRender();
  emscripten::val bounceOffline(emscripten::val options_val);
  emscripten::val freezeOffline(emscripten::val options_val);

  // ---- Telemetry & metering (realtime_engine_telemetry.cpp) ------------
  emscripten::val drainTelemetry(const emscripten::val& max_records_val);
  // Scalar scratch drain for the AudioWorklet SAB path. Unlike drainTelemetry,
  // this never materializes JS arrays or objects per render quantum.
  bool popTelemetryToScratch();
  uint32_t telemetryScratchType() const;
  uint32_t telemetryScratchError() const;
  double telemetryScratchRenderFrame() const;
  double telemetryScratchTimelineSample() const;
  double telemetryScratchAudibleTimelineSample() const;
  int32_t telemetryScratchGraphLatencySamplesQ8() const;
  /// Matches sonare_engine_tail_samples; 2147483647 means unbounded.
  int tailSamples() const;
  int maxBlockSize() const;
  /// Matches sonare_engine_graph_latency_samples_q8.
  int graphLatencySamplesQ8() const;
  uint32_t telemetryScratchValue() const;
  emscripten::val drainMeterTelemetry(const emscripten::val& max_records_val);
  bool popMeterTelemetryToScratch();
  uint32_t meterScratchTargetId() const;
  double meterScratchRenderFrame() const;
  float meterScratchValue(const emscripten::val& field_val) const;
  float meterScratchInputPeakDbL() const;
  float meterScratchInputPeakDbR() const;
  // Per-insert gain reduction (dB <= 0, pre->post order) of a meter target's strip
  // from the last rendered block. Throws on a target id outside the encoded range.
  emscripten::val meterTargetInsertGainReduction(const emscripten::val& target_id_val) const;
  unsigned int configureScopeTelemetry(const emscripten::val& interval_frames_val,
                                       const emscripten::val& band_count_val);
  emscripten::val drainScopeTelemetry(const emscripten::val& max_records_val);
  bool popScopeTelemetryToScratch();
  uint32_t scopeScratchTargetId() const;
  double scopeScratchRenderFrame() const;
  uint32_t scopeScratchBandCount() const;
  float scopeScratchBand(const emscripten::val& index_val) const;
  uint32_t scopeScratchPointCount() const;
  float scopeScratchPointLeft(const emscripten::val& index_val) const;
  float scopeScratchPointRight(const emscripten::val& index_val) const;

 private:
  // Maps a JS-supplied queue depth to the engine's size_t capacity. 0 selects
  // @p default_value; a negative depth is refused by the caller before reaching this.
  static size_t capacity(int requested, size_t default_value);

  // 0 selects the default offline block, capped at the prepared maximum block size.
  int resolveOfflineBlock(int block_size) const {
    return block_size == 0 ? std::min(sonare::engine::RealtimeEngine::kDefaultOfflineBlock,
                                      engine_.max_block_size())
                           : block_size;
  }

  // Refuses an offline run on a never-prepared engine, as the C ABI does, before any count is read.
  void requirePrepared() const {
    if (engine_.max_block_size() <= 0) {
      throw sonare::SonareException(sonare::ErrorCode::InvalidState,
                                    "the engine has not been prepared");
    }
  }

  // Refuses a channel count outside [1, prepared channels], the one range an offline run renders.
  void checkRenderChannels(int num_channels, const char* subject) const {
    sonare::util::check::integer_in_range(num_channels, 1, engine_.prepared_channels(), subject);
  }

  // Refuses a resolved offline block larger than the prepared one.
  void checkPreparedBlock(int block_size, const char* subject) const {
    sonare::util::check::integer_in_range(block_size, 1, engine_.max_block_size(), subject);
  }

  // Record budget of a drain: undefined or null selects the library default.
  struct ChannelBlock {
    std::vector<std::vector<float>> storage;
    std::vector<float*> pointers;
    int frames = 0;
  };

  static ChannelBlock readChannels(emscripten::val channels_val);
  static emscripten::val channelsToJs(const ChannelBlock& block);
  emscripten::val processBlockWithMonitor(ChannelBlock& block);
  void processPreparedWithMonitor(int num_frames);
  static std::vector<float> interleave(const std::vector<std::vector<float>>& channels);
  static mastering::final::DitherType ditherTypeFromInt(int value);
  static emscripten::val parameterToVal(const sonare::automation::ParameterInfo& info);
  // A reserved-namespace description carries no id of its own (the id is the
  // query, not a stored field), so it is echoed back from @p id rather than
  // read off @p description -- same split as the C ABI's fill_c_parameter_description.
  static emscripten::val describedParameterToVal(
      uint32_t id, const sonare::automation::ParameterDescription& description);
  static emscripten::val markerToVal(const sonare::transport::Marker& marker);
  void publishParameterMetadata();
  bool registeredParameterRejectsRealtime(uint32_t param_id) const;
  void pushMidiNote(uint32_t destination_id, int group, int channel, int note, int velocity,
                    int64_t render_frame, sonare::rt::CommandType type);
  void pushMidiInputEvent(int group, int channel, int note, int velocity,
                          int64_t offset_in_block_samples, bool note_on);
  /// Queues one single-word MIDI 1.0 UMP to a destination. Takes the raw word
  /// rather than a Ump so it stays compilable with the arrangement feature off,
  /// where the MIDI headers are not included.
  void queueMidiUmp(uint32_t destination_id, uint32_t word0, int64_t render_frame);
#if defined(SONARE_WITH_ARRANGEMENT)
  /// Enqueues one UMP message (one or more words) on the live input source.
  void pushMidiInputUmpInternal(const sonare::midi::Ump& ump, int64_t offset_in_block_samples);
#endif

  sonare::engine::RealtimeEngine engine_{};
  /// Engine-owned instrument per destination (built-in synth or SF2 player).
  std::vector<std::pair<uint32_t, std::unique_ptr<sonare::midi::MidiInstrument>>>
      builtin_instruments_{};
#if defined(SONARE_WITH_ARRANGEMENT)
  /// Loaded SoundFont (loadSoundFont); shared read-only with the SF2 players
  /// bound through setSf2Instrument.
  std::shared_ptr<const sonare::midi::synth::Sf2File> soundfont_;
#endif
  sonare::host::FixedMidiInputSource<512> midi_input_source_{};
  bool midi_input_source_enabled_ = false;
  sonare::automation::ParameterRegistry parameters_{};
  std::vector<sonare::automation::AutomationLane> automation_lanes_;
  std::deque<std::string> parameter_strings_;
  std::deque<std::string> marker_strings_;
#if defined(SONARE_WITH_ARRANGEMENT)
  /// Timeline last applied; keeps the marker names the engine points into alive.
  std::shared_ptr<const sonare::arrangement::CompiledTimeline> applied_timeline_;
#endif
  sonare::engine::ClipPageRequest clip_page_request_scratch_{};
  sonare::engine::Telemetry telemetry_scratch_{};
  sonare::engine::MeterTelemetryRecord meter_telemetry_scratch_{};
  sonare::engine::ScopeTelemetryRecord scope_telemetry_scratch_{};
  sonare::host::ExternalMidiRecord external_midi_record_scratch_{};
  sonare::host::ExternalMidi1Lowered external_midi_lowered_scratch_{};
  uint8_t external_midi_lowered_index_ = 0;
  // One validated clip schedule and the storage its buffer points into.
  struct BuiltClip {
    sonare::engine::ClipSchedule schedule;
    std::shared_ptr<const sonare::engine::ClipAudioStorage> storage;
    bool tempo_baked = false;
  };
  BuiltClip buildClipSchedule(emscripten::val clip_val, uint32_t default_id,
                              const std::string& path);
  std::vector<std::shared_ptr<const sonare::engine::ClipAudioStorage>> clip_storage_;
  std::vector<uint32_t> clip_ids_;
  std::vector<uint8_t> clip_tempo_baked_;
  // Sizes @p storage to @p num_channels zeroed planes of @p num_frames and points
  // @p ptrs at them; shared by the capture, prepared and monitor planes.
  static void allocatePlanes(std::vector<std::vector<float>>& storage, std::vector<float*>& ptrs,
                             int num_channels, int num_frames);

  std::vector<std::vector<float>> capture_storage_;
  std::vector<float*> capture_ptrs_;
  // Persistent per-channel scratch for the zero-copy prepared process() path.
  std::vector<std::vector<float>> prepared_storage_;
  std::vector<float*> prepared_ptrs_;
  int prepared_channels_ = 0;
  int prepared_capacity_ = 0;
  // Second plane for the cue (PFL/AFL) bus on the prepared path. Kept separate
  // from prepared_storage_ so a host that never monitors pays nothing.
  std::vector<std::vector<float>> monitor_storage_;
  std::vector<float*> monitor_ptrs_;
  int monitor_channels_ = 0;
  int monitor_capacity_ = 0;
};

// Each domain TU registers its slice of the single RealtimeEngine class_ handle.
// The core TU (realtime_engine.cpp) creates the handle, registers lifecycle, and
// calls these in turn from registerRealtimeEngineBindings().
void registerRealtimeEngineTransport(emscripten::class_<RealtimeEngineWasm>& cls);
void registerRealtimeEngineParams(emscripten::class_<RealtimeEngineWasm>& cls);
void registerRealtimeEngineMidi(emscripten::class_<RealtimeEngineWasm>& cls);
void registerRealtimeEngineMidiControl(emscripten::class_<RealtimeEngineWasm>& cls);
void registerRealtimeEngineMidiIo(emscripten::class_<RealtimeEngineWasm>& cls);
void registerRealtimeEngineMixer(emscripten::class_<RealtimeEngineWasm>& cls);
void registerRealtimeEngineClips(emscripten::class_<RealtimeEngineWasm>& cls);
/// @brief Registers ClipPageProvider, the paged clip source a clip names as pageProvider.
void registerClipPageProvider();
void registerRealtimeEngineCapture(emscripten::class_<RealtimeEngineWasm>& cls);
void registerRealtimeEngineProcessing(emscripten::class_<RealtimeEngineWasm>& cls);
void registerRealtimeEngineTelemetry(emscripten::class_<RealtimeEngineWasm>& cls);

#endif  // __EMSCRIPTEN__
