#pragma once

/// @file piano_voice_math.h
/// @brief Private pure math helpers for the piano voice.

#include <algorithm>
#include <cmath>

namespace sonare::midi::synth::piano_detail {

/// Drive gain that makes a unit impulse ring at the modal loop's normalized
/// amplitude after its period is bent by @p ratio.
inline float piano_modal_drive_gain(float weight, float ratio, float omega,
                                    float base_period) noexcept {
  return weight * 2.0f * ratio * std::sin(omega) / base_period;
}

/// Approximate the portion of a strike's felt loading that overlaps its
/// near-end string reflection. The speed term bounds the trim by the blow's
/// incident kinetic energy relative to the mezzo-forte reference.
inline float piano_reflection_weight(float return_samples, float contact_samples,
                                     float hammer_speed) noexcept {
  const float u = std::clamp(return_samples / std::max(1.0f, contact_samples), 0.0f, 1.0f);
  const float overlap = 4.0f * u * (1.0f - u);
  const float overlap_squared = overlap * overlap;
  const float overlap_fourth = overlap_squared * overlap_squared;
  const float overlap_eighth = overlap_fourth * overlap_fourth;
  return overlap_eighth * std::min(1.0f, hammer_speed * hammer_speed);
}

}  // namespace sonare::midi::synth::piano_detail
