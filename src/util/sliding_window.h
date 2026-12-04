#pragma once

/// @file sliding_window.h
/// @brief Linear-time sliding-window maximum and exact sliding-window sum.
/// @details Both serve windows whose edges only move forward, so a scan over n positions costs
///          O(n) whatever the window width. The sum is exact: every term is accumulated into a
///          fixed-point register wide enough for any float or product of two floats, so a term
///          leaving the window leaves no residue, and a window sum equals the sequential double
///          sum wherever that sum was itself exact.

#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace sonare {

/// @brief Exact running sum of finite terms that are floats or products of two floats.
/// @details Such a term has at most 48 significant bits between 2^-298 and 2^256, so a
///          704-bit two's-complement register holds any sum of up to 2^64 of them exactly.
class ExactFloatProductSum {
 public:
  void clear() noexcept {
    for (int64_t& limb : limbs_) limb = 0;
    pending_ = 0;
  }

  /// @pre @p term is finite and is a float or the exact product of two floats.
  void add(double term) noexcept { accumulate(term, false); }
  /// @pre As for add().
  void subtract(double term) noexcept { accumulate(term, true); }

  /// @brief The sum as a double: exact when representable, otherwise within a few ulps.
  double value() noexcept {
    normalize();
    const bool negative = limbs_[kLimbs - 1] < 0;
    int64_t magnitude[kLimbs];
    for (int i = 0; i < kLimbs; ++i) magnitude[i] = negative ? -limbs_[i] : limbs_[i];
    if (negative) normalize_limbs(magnitude);
    int top = kLimbs - 1;
    while (top >= 0 && magnitude[top] == 0) --top;
    // Each partial value truncates the magnitude, so a representable sum is formed exactly.
    double v = 0.0;
    for (int i = top; i >= 0; --i) v = v * kLimbBase + static_cast<double>(magnitude[i]);
    return std::ldexp(negative ? -v : v, kLsbExponent);
  }

 private:
  static constexpr int kLimbs = 22;
  static constexpr int kLimbBits = 32;
  static constexpr int kLsbExponent = -351;  // weight of register bit 0, below 2^-298 / 2^53
  static constexpr double kLimbBase = 4294967296.0;
  static constexpr uint64_t kLimbMask = 0xffffffffu;
  // Each pending operation adds under 2^32 to a limb, so 2^30 of them stay inside int64.
  static constexpr uint32_t kMaxPending = 1u << 30;

  void accumulate(double term, bool negate) noexcept {
    assert(std::isfinite(term));
    if (term == 0.0) return;
    int exponent = 0;
    const double mantissa = std::frexp(term, &exponent);
    const auto scaled = static_cast<int64_t>(std::ldexp(mantissa, 53));
    const int shift = exponent - 53 - kLsbExponent;
    assert(shift >= 0 && shift / kLimbBits + 2 < kLimbs);
    const bool minus = (scaled < 0) != negate;
    const uint64_t magnitude = static_cast<uint64_t>(scaled < 0 ? -scaled : scaled);
    const int limb = shift / kLimbBits;
    const int bit = shift % kLimbBits;
    const uint64_t low = magnitude << bit;
    const uint64_t high = bit == 0 ? 0 : magnitude >> (64 - bit);
    const int64_t chunks[3] = {static_cast<int64_t>(low & kLimbMask),
                               static_cast<int64_t>(low >> kLimbBits), static_cast<int64_t>(high)};
    for (int c = 0; c < 3; ++c) limbs_[limb + c] += minus ? -chunks[c] : chunks[c];
    if (++pending_ >= kMaxPending) normalize();
  }

  // Carries every limb into [0, 2^32), leaving the sign in the top limb.
  static void normalize_limbs(int64_t* limbs) noexcept {
    for (int i = 0; i + 1 < kLimbs; ++i) {
      const auto low = static_cast<int64_t>(static_cast<uint64_t>(limbs[i]) & kLimbMask);
      limbs[i + 1] += (limbs[i] - low) / static_cast<int64_t>(kLimbBase);
      limbs[i] = low;
    }
  }

  void normalize() noexcept {
    normalize_limbs(limbs_);
    pending_ = 0;
  }

  int64_t limbs_[kLimbs] = {};
  uint32_t pending_ = 0;
};

/// @brief Sum of `term_at(k)` over a half-open window `[begin, end)` whose edges only advance.
/// @details Each index enters and leaves the window once, so a scan costs O(n) whatever the
///          width. Finite terms (floats or products of two floats) are summed exactly; a NaN
///          term, or a +inf beside a -inf, makes the sum NaN, and a lone infinity makes it that
///          infinity, as a sequential double sum over the window would.
template <typename TermAt>
class SlidingWindowSum {
 public:
  explicit SlidingWindowSum(TermAt term_at) : term_at_(std::move(term_at)) {}

  /// @pre `begin <= end`, and neither edge is below its value in the previous call.
  double sum(std::size_t begin, std::size_t end) {
    assert(begin <= end && begin >= begin_ && end >= end_);
    if (begin >= end_) {
      exact_.clear();
      nan_ = positive_infinite_ = negative_infinite_ = 0;
      end_ = begin;
    } else {
      for (std::size_t k = begin_; k < begin; ++k) update(term_at_(k), -1);
    }
    for (std::size_t k = end_; k < end; ++k) update(term_at_(k), 1);
    begin_ = begin;
    end_ = end;
    if (nan_ > 0 || (positive_infinite_ > 0 && negative_infinite_ > 0)) {
      return std::numeric_limits<double>::quiet_NaN();
    }
    if (positive_infinite_ > 0) return std::numeric_limits<double>::infinity();
    if (negative_infinite_ > 0) return -std::numeric_limits<double>::infinity();
    return exact_.value();
  }

 private:
  void update(double term, int direction) noexcept {
    if (std::isnan(term)) {
      nan_ += direction;
    } else if (std::isinf(term)) {
      (term > 0.0 ? positive_infinite_ : negative_infinite_) += direction;
    } else if (direction > 0) {
      exact_.add(term);
    } else {
      exact_.subtract(term);
    }
  }

  TermAt term_at_;
  ExactFloatProductSum exact_;
  std::size_t begin_ = 0;
  std::size_t end_ = 0;
  std::ptrdiff_t nan_ = 0;
  std::ptrdiff_t positive_infinite_ = 0;
  std::ptrdiff_t negative_infinite_ = 0;
};

/// @brief Maximum of `value_at(k)` over the clipped inclusive window `[i - before, i + after]`,
///        for every i in [0, n).
/// @details O(n) monotonic deque compared with `<=`, so a NaN value is not ordered against its
///          neighbours; a caller that needs NaN set aside maps it before returning it.
template <typename ValueAt>
std::vector<float> sliding_window_max(std::size_t n, std::size_t before, std::size_t after,
                                      ValueAt value_at) {
  std::vector<float> y(n);
  if (n == 0) return y;
  // Indices whose values are decreasing, from window[head]; the head is the window maximum.
  // Each index is pushed once, so a vector with a moving head is the whole queue.
  std::vector<std::size_t> window;
  window.reserve(n);
  std::size_t head = 0;
  std::size_t next = 0;  // next index to push
  for (std::size_t i = 0; i < n; ++i) {
    const std::size_t hi = (after >= n - 1 - i) ? n - 1 : i + after;
    for (; next <= hi; ++next) {
      const float incoming = value_at(next);
      while (window.size() > head && value_at(window.back()) <= incoming) window.pop_back();
      window.push_back(next);
    }
    const std::size_t lo = (i > before) ? i - before : 0;
    while (window[head] < lo) ++head;
    y[i] = value_at(window[head]);
  }
  return y;
}

}  // namespace sonare
