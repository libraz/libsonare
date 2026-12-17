#pragma once

/// @file click_pattern.h
/// @brief Synthetic click patterns whose accents differ in level only.

#include <cmath>
#include <vector>

#include "core/audio.h"
#include "util/constants.h"

namespace sonare::test {

/// @brief One click of a repeating pattern: its place as a fraction of the period, and its level.
struct ClickHit {
  double at;
  float amplitude;
};

/// @brief Repeats @p hits every @p period_sec from 0.35 s.
/// @details The click is a 6 ms decaying blend of 1.3, 2.7 and 4.1 kHz partials normalised to its
///          peak; @p gain scales the whole signal.
inline Audio make_click_pattern(double period_sec, const std::vector<ClickHit>& hits, int sr,
                                float gain = 1.0f, float duration = 12.0f) {
  const auto n_samples = static_cast<size_t>(std::lround(duration * static_cast<float>(sr)));
  const auto click_length = static_cast<size_t>(std::lround(0.006 * sr));
  std::vector<float> click(click_length);
  float peak = 0.0f;
  for (size_t i = 0; i < click_length; ++i) {
    const double t = static_cast<double>(i) / sr;
    const double phase = constants::kTwoPiD * t;
    click[i] = static_cast<float>(std::exp(-650.0 * t) *
                                  (std::sin(1300.0 * phase) + 0.55 * std::sin(2700.0 * phase) +
                                   0.25 * std::sin(4100.0 * phase)));
    peak = std::max(peak, std::abs(click[i]));
  }
  std::vector<float> samples(n_samples, 0.0f);
  for (double onset = 0.35; onset < duration - 0.006; onset += period_sec) {
    for (const ClickHit& hit : hits) {
      const double at = onset + hit.at * period_sec;
      if (hit.amplitude <= 0.0f || at >= duration - 0.006) continue;
      const auto start = static_cast<size_t>(std::lround(at * sr));
      for (size_t i = 0; i < click_length && start + i < n_samples; ++i) {
        samples[start + i] += gain * hit.amplitude * click[i] / peak;
      }
    }
  }
  return Audio::from_vector(std::move(samples), sr);
}

/// @brief A click on every beat at 0.9 with an optional click halfway between beats.
inline Audio make_offbeat_click(float bpm, float offbeat, int sr, float gain = 1.0f,
                                float duration = 12.0f) {
  return make_click_pattern(60.0 / bpm, {{0.0, 0.9f}, {0.5, offbeat}}, sr, gain, duration);
}

/// @brief 12/8 at @p beat_bpm: the beat at 0.9, its second triplet eighth at 0.2, its third at 0.5.
inline Audio make_twelve_eight_click(float beat_bpm, int sr, float gain = 1.0f) {
  return make_click_pattern(60.0 / beat_bpm, {{0.0, 0.9f}, {1.0 / 3.0, 0.2f}, {2.0 / 3.0, 0.5f}},
                            sr, gain);
}

}  // namespace sonare::test
