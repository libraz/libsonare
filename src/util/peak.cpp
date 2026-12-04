/// @file peak.cpp
/// @brief Implementation of peak picking.

#include "util/peak.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

#include "util/exception.h"
#include "util/sliding_window.h"

namespace sonare {

std::vector<int> peak_pick(const float* x, std::size_t n, int pre_max, int post_max, int pre_avg,
                           int post_avg, float delta, int wait) {
  if (pre_max < 0 || post_max <= 0 || pre_avg < 0 || post_avg <= 0 || wait < 0) {
    throw SonareException(ErrorCode::InvalidParameter,
                          "post windows must be positive and other windows non-negative");
  }
  if (n > 0 && x == nullptr) {
    throw SonareException(ErrorCode::InvalidParameter, "null input with non-zero length");
  }
  std::vector<int> peaks;
  if (n == 0) return peaks;
  if (n > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    throw SonareException(ErrorCode::InvalidParameter, "input length exceeds the peak index range");
  }

  const int N = static_cast<int>(n);
  // librosa's x[i - pre_max : i + post_max] slice (high end exclusive); a NaN neighbour never
  // exceeds x[i], so it is mapped below every ordered value.
  const std::vector<float> window_max =
      sliding_window_max(n, static_cast<std::size_t>(pre_max),
                         static_cast<std::size_t>(post_max) - 1, [x](std::size_t k) {
                           return std::isnan(x[k]) ? -std::numeric_limits<float>::infinity() : x[k];
                         });
  SlidingWindowSum average_window([x](std::size_t k) { return static_cast<double>(x[k]); });
  // Wide so the distance i - last_peak from the -wait-1 sentinel cannot overflow int.
  int64_t last_peak = -static_cast<int64_t>(wait) - 1;  // allows the first candidate
  for (int i = 0; i < N; ++i) {
    // A NaN x[i] has no ordered value above it, so it stays a candidate.
    if (window_max[static_cast<std::size_t>(i)] > x[i]) continue;

    // Moving average baseline over librosa's x[i - pre_avg : i + post_avg] slice
    // (high end exclusive -> inclusive i + post_avg - 1).
    const int avg_lo = pre_avg >= i ? 0 : i - pre_avg;
    const int avg_remaining = N - 1 - i;
    const int avg_hi = post_avg - 1 >= avg_remaining ? N - 1 : i + post_avg - 1;
    const double sum =
        average_window.sum(static_cast<std::size_t>(avg_lo), static_cast<std::size_t>(avg_hi) + 1);
    const int avg_count = avg_hi - avg_lo + 1;
    const float avg = static_cast<float>(sum / static_cast<double>(avg_count));

    if (x[i] < avg + delta) continue;
    if (static_cast<int64_t>(i) - last_peak <= static_cast<int64_t>(wait)) continue;
    peaks.push_back(i);
    last_peak = i;
  }
  return peaks;
}

std::vector<int> peak_pick(const std::vector<float>& x, int pre_max, int post_max, int pre_avg,
                           int post_avg, float delta, int wait) {
  return peak_pick(x.data(), x.size(), pre_max, post_max, pre_avg, post_avg, delta, wait);
}

std::vector<float> sliding_max(const float* x, std::size_t n, std::size_t radius) {
  if (n > 0 && x == nullptr) {
    throw SonareException(ErrorCode::InvalidParameter, "null input with non-zero length");
  }
  return sliding_window_max(n, radius, radius, [x](std::size_t k) { return x[k]; });
}

std::vector<float> sliding_max_without_lone_peaks(const float* x, std::size_t n, std::size_t radius,
                                                  const std::vector<int>& events, float ratio) {
  std::vector<float> y = sliding_max(x, n, radius);
  std::vector<float> heights;
  std::size_t prev_lo = 0;
  std::size_t prev_hi = 0;
  float prev_ref = 0.0f;
  for (std::size_t i = 0; i < n; ++i) {
    const auto lo_value = static_cast<long long>(i) - static_cast<long long>(radius);
    const auto hi_value =
        (radius >= n - 1 - i) ? static_cast<long long>(n - 1) : static_cast<long long>(i + radius);
    const auto lo = std::lower_bound(events.begin(), events.end(), lo_value,
                                     [](int e, long long v) { return e < v; });
    const auto hi = std::upper_bound(events.begin(), events.end(), hi_value,
                                     [](long long v, int e) { return v < e; });
    if (lo == hi) continue;
    const auto lo_index = static_cast<std::size_t>(lo - events.begin());
    const auto hi_index = static_cast<std::size_t>(hi - events.begin());
    // The event set only changes when the window crosses an event.
    if (lo_index != prev_lo || hi_index != prev_hi || heights.empty()) {
      heights.clear();
      for (auto it = lo; it != hi; ++it) heights.push_back(x[*it]);
      // Ascending reuses the shared float sort; walk down from the largest.
      std::sort(heights.begin(), heights.end());
      std::size_t k = heights.size() - 1;
      while (k > 0 && heights[k - 1] < ratio * heights[k]) --k;
      prev_lo = lo_index;
      prev_hi = hi_index;
      prev_ref = heights[k];
    }
    y[i] = prev_ref;
  }
  return y;
}

std::vector<int> select_peaks_min_distance(const std::vector<int>& candidates, const float* values,
                                           int min_distance) {
  std::vector<int> by_frame(candidates);
  std::sort(by_frame.begin(), by_frame.end());
  if (min_distance <= 1) return by_frame;

  // Stable descending order by value: a candidate's slot is the count of larger values plus
  // the earlier frames sharing its value. Reuses the shared float sort instead of a stable sort.
  const std::size_t n = by_frame.size();
  std::vector<float> sorted_values(n);
  for (std::size_t i = 0; i < n; ++i) {
    sorted_values[i] = values[by_frame[i]];
    // An unordered value would send the slot arithmetic below out of range.
    SONARE_CHECK_MSG(!std::isnan(sorted_values[i]), ErrorCode::InvalidParameter,
                     "NaN candidate value");
  }
  std::sort(sorted_values.begin(), sorted_values.end());
  std::vector<std::size_t> filled(n, 0);
  std::vector<int> order(n);
  for (int c : by_frame) {
    const auto not_larger =
        std::upper_bound(sorted_values.begin(), sorted_values.end(), values[c]) -
        sorted_values.begin();
    const std::size_t larger = n - static_cast<std::size_t>(not_larger);
    order[larger + filled[larger]++] = c;
  }
  std::vector<int> accepted;
  for (int c : order) {
    bool ok = true;
    for (int j : accepted) {
      if (std::abs(c - j) < min_distance) {
        ok = false;
        break;
      }
    }
    if (ok) accepted.push_back(c);
  }
  std::sort(accepted.begin(), accepted.end());
  return accepted;
}

float max_excluding_top(std::vector<float> values, std::size_t ignored) {
  if (values.empty()) return 0.0f;
  if (values.size() <= ignored) return *std::max_element(values.begin(), values.end());
  // Ascending reuses the shared nth_element; the ignored largest sit above nth.
  const auto nth = values.end() - 1 - static_cast<std::ptrdiff_t>(ignored);
  std::nth_element(values.begin(), nth, values.end());
  return *nth;
}

}  // namespace sonare
