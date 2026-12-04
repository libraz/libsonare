#pragma once

/// @file binaural.h
/// @brief Headphone output stage (stage [7b]): per-slot HRIR convolution with
///        head tracking, an 8-direction room-fixed reflection ring rendered
///        through the same HRIR path, and a two-ear late reverberation.
///
/// Each virtual speaker is convolved with the HRIR interpolated at its
/// head-relative direction; the ITD is applied to the far ear only, as a
/// fractional delay, so the near ear has zero latency. When a slot's filter
/// changes between blocks, the old and new filter outputs cross-fade linearly
/// over the block. The direct-ear bus planes (the LFE fold-down) bypass the
/// HRIR, reflection and reverberation paths.

#include <memory>
#include <vector>

#include "playback/config.h"
#include "playback/hrtf_set.h"
#include "playback/room_presets.h"
#include "playback/speaker_geometry.h"

namespace sonare::playback {

/// Listener head orientation in degrees. Right-handed: positive yaw turns
/// right, positive pitch looks up, positive roll lowers the right ear. Applied
/// intrinsically in yaw, pitch, roll order.
struct HeadPose {
  float yaw_deg = 0.0f;
  float pitch_deg = 0.0f;
  float roll_deg = 0.0f;
};

/// Head-relative direction of a room-fixed direction under @p pose.
SpeakerDirection head_relative_direction(SpeakerDirection world, const HeadPose& pose) noexcept;

/// Partition of the late-reverberation convolver, and so the depth of its FIFO.
inline constexpr int kLateTailPartition = 128;

/// One ear's late-reverberation IR as the renderer loads it. Lags below one
/// partition are read by a direct FIR (@p head) and the rest by the partitioned
/// convolver (@p tail), so the path adds no latency and drops no sample at or
/// after the mixing time.
struct LateTailIr {
  std::vector<float> reference;  ///< normalised synthesized IR, indexed by lag
  int mixing_sample = 0;         ///< first lag the late tail occupies
  std::vector<float> head;       ///< lags [0, kLateTailPartition), zero before mixing_sample
  std::vector<float> tail;       ///< tail[n] is lag n + kLateTailPartition
};

/// Synthesizes the late tail of @p spec at @p sample_rate for @p ear (0 left, 1 right).
/// Throws SonareException when the synthesis fails.
LateTailIr synthesize_late_tail(const RoomPresetSpec& spec, int sample_rate, int ear);

/// Realtime parameters (`room.*`, `headTracking.enabled`).
struct BinauralParams {
  bool room_enabled = true;
  float room_mix_db = -6.0f;
  bool head_tracking_enabled = true;
};

class BinauralRenderer {
 public:
  BinauralRenderer();
  ~BinauralRenderer();
  BinauralRenderer(const BinauralRenderer&) = delete;
  BinauralRenderer& operator=(const BinauralRenderer&) = delete;

  /// Control thread. Resamples @p hrtf to @p sample_rate when the rates
  /// differ, builds the reflection ring from the image sources of @p room and
  /// synthesizes the late-reverberation IRs. @p slots is the bus slot set.
  /// @p sample_rate must round into [1, kMaxAudioSampleRate] and @p max_block_size lie in
  /// [1, kMaxRealtimeBlockSize] (InvalidParameter); an HRTF whose ITD exceeds 5 ms at
  /// @p sample_rate is refused as InvalidFormat. Either refusal keeps the prior preparation.
  void prepare(double sample_rate, int max_block_size, const HrtfSet& hrtf,
               const HeadphoneSlotSet& slots, RoomPreset room);
  /// Realtime.
  void set_params(const BinauralParams& params) noexcept;
  /// Realtime; adopted by the next process() call.
  void set_head_pose(const HeadPose& pose) noexcept;
  /// @p bus holds `slots.count` slot planes then the direct left and right
  /// planes. Writes both ears (overwrites).
  void process(const float* const* bus, float* left, float* right, int frames) noexcept;
  void reset() noexcept;
  /// Near-ear latency (0).
  int latency_samples() const noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace sonare::playback
