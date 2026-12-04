#pragma once

#include <cmath>
#include <string>

#include "core/audio.h"
#include "util/exception.h"
#include "util/parameter_checks.h"

namespace sonare::mastering::dynamics {

/// Longest lookahead a dynamics stage admits. Lookahead is latency a host compensates, and 5 s
/// lies past the 4 s the engine aligns at 48 kHz, so every compensable lookahead fits.
inline constexpr double kMaxLookaheadMs = 5000.0;
/// The lookahead_ms domain every dynamics stage validates its config through.
inline constexpr util::check::NumericDomain kLookaheadMsDomain =
    util::check::real_domain(0.0, kMaxLookaheadMs);
/// Longest delay line a lookahead sizes per channel: kMaxLookaheadMs at kMaxAudioSampleRate.
inline constexpr int kMaxLookaheadSamples =
    static_cast<int>(kMaxLookaheadMs * kMaxAudioSampleRate / 1000.0);

// Validate the derived buffer length before a floating-point-to-int conversion or any mutation
// of a prepared processor, so no sample rate stretches the delay line past kMaxLookaheadSamples.
inline int checked_lookahead_samples(double sample_rate, float lookahead_ms) {
  if (!std::isfinite(sample_rate) || sample_rate <= 0.0) {
    throw SonareException(ErrorCode::InvalidParameter, "sample_rate must be finite and positive");
  }
  util::check::within(lookahead_ms, kLookaheadMsDomain, "lookahead_ms");
  const double samples = std::round(sample_rate * static_cast<double>(lookahead_ms) * 0.001);
  if (!std::isfinite(samples) || samples > kMaxLookaheadSamples) {
    util::check::refuse_relation({"lookahead_ms", "sample_rate"},
                                 "{0} must keep the lookahead at most " +
                                     std::to_string(kMaxLookaheadSamples) + " samples at {1}");
  }
  return static_cast<int>(samples);
}

}  // namespace sonare::mastering::dynamics
