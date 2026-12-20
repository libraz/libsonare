#pragma once

/// @file rest_level.h
/// @brief The short-time level a rest is read from, shared by the steps that
///        open a rest between two monophonic notes.
///
/// A rest is a run of levels under a fraction of a reference level. The window,
/// its step, the fraction and the run length are held here so every caller
/// reads a rest the same way; each caller supplies its own reference. Every
/// quantity is a time, so the reading agrees across input rates.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/audio.h"
#include "util/constants.h"

namespace sonare::editing::note_model::detail {

/// Levels are taken over 20 ms windows every 5 ms.
constexpr double kLevelWindowSec = 0.020;
constexpr int kLevelHopMs = 5;
/// A rest is a run of at least four levels under half the reference level.
constexpr double kRestLevelRatio = 0.5;
constexpr int kRestMinimumFrames = 4;
/// A reference level at or under this floor has no rest read against it.
constexpr double kRestRmsFloor = 1.0e-8;

inline int64_t samples_of(double seconds, int sample_rate) {
  return std::llround(seconds * sample_rate);
}

/// Samples of the shortest note, rounded up and held at one past @p sample_count:
/// no note outlasts the input, and a larger minimum would overflow the cast.
inline int64_t min_note_samples(float min_note_ms, int sample_rate, int64_t sample_count) {
  return static_cast<int64_t>(
      std::min(std::ceil(static_cast<double>(min_note_ms) * sample_rate / 1000.0),
               static_cast<double>(sample_count) + 1.0));
}

/// Symmetric Hann of @p n points, end points zero.
inline std::vector<double> hann(int64_t n) {
  std::vector<double> window(static_cast<size_t>(std::max<int64_t>(n, 0)), 0.0);
  if (n < 2) return window;
  for (int64_t i = 0; i < n; ++i) {
    window[static_cast<size_t>(i)] =
        0.5 -
        0.5 * std::cos(constants::kTwoPiD * static_cast<double>(i) / static_cast<double>(n - 1));
  }
  return window;
}

/// Level over the 20 ms window centred on a sample, the squared samples
/// weighted by a squared Hann taper of unit sum.
class RestLevel {
 public:
  explicit RestLevel(const Audio& audio)
      : data_(audio.data()),
        size_(static_cast<int64_t>(audio.size())),
        radius_(samples_of(kLevelWindowSec / 2.0, audio.sample_rate())) {
    const std::vector<double> taper = hann(2 * radius_);
    double sum_squares = 0.0;
    for (const double w : taper) sum_squares += w * w;
    weights_.resize(taper.size());
    for (size_t i = 0; i < taper.size(); ++i) {
      weights_[i] = sum_squares > 0.0 ? taper[i] * taper[i] / sum_squares : 0.0;
    }
  }

  /// Half the window, in samples.
  int64_t radius() const { return radius_; }

  /// Level centred on @p center, or a negative value when the window does not
  /// fit inside the audio.
  double at(int64_t center) const {
    const int64_t begin = center - radius_;
    const int64_t end = center + radius_;
    if (begin < 0 || end > size_ || end <= begin) return -1.0;
    double sum = 0.0;
    for (int64_t i = begin; i < end; ++i) {
      const double v = data_[i];
      sum += v * v * weights_[static_cast<size_t>(i - begin)];
    }
    const double value = std::sqrt(sum);
    return std::isfinite(value) ? value : -1.0;
  }

 private:
  const float* data_;
  int64_t size_;
  int64_t radius_;
  std::vector<double> weights_;
};

}  // namespace sonare::editing::note_model::detail
