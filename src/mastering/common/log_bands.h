#pragma once

/// @file log_bands.h
/// @brief Bound on the log-band split shared by the analyses that measure per-band levels.

#include "core/spectrum.h"
#include "util/parameter_checks.h"

namespace sonare::mastering {

/// Most log bands per octave an analysis splits into. A kMaxStftNFft transform holds
/// kMaxStftNFft / 4 bins in its top octave, so no finer split can give each band a bin.
inline constexpr int kMaxLogBandsPerOctave = kMaxStftNFft / 4;
/// The bands_per_octave domain every log-band analysis validates through.
inline constexpr util::check::NumericDomain kLogBandsPerOctaveDomain =
    util::check::integer_domain(1, kMaxLogBandsPerOctave);

}  // namespace sonare::mastering
