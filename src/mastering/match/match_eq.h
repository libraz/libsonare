#pragma once

/// @file match_eq.h
/// @brief Convert source/reference spectrum differences into EQ bands.

#include <cstddef>
#include <vector>

#include "core/audio.h"
#include "mastering/eq/equalizer.h"
#include "mastering/eq/parametric.h"
#include "mastering/match/reference_spectrum.h"

namespace sonare::mastering::match {

struct MatchEqConfig {
  size_t max_bands = 8;
  /// Bound on each curve gain. A band where the source has no energy gets 0 dB, one where only
  /// the reference has none gets -max_gain_db, and the decision precedes smoothing.
  float max_gain_db = 12.0f;
  float min_frequency_hz = 40.0f;
  float max_frequency_hz = 18000.0f;
  float q = 1.0f;
  int smoothing_bins = 2;
};

enum class MatchEqFirPhase {
  LinearPhase,
  MinimumPhase,
};

struct MatchEqCurve {
  std::vector<float> frequencies;
  std::vector<float> gain_db;
  /// Rate the curve was measured at. Band solving designs digital biquads, so it
  /// needs the rate; 0 means unknown and falls back to the DAW default.
  int sample_rate = 0;
};

struct MatchEqFirConfig {
  int fft_size = 2048;    ///< A power of two in [1, sonare::kMaxStftNFft].
  int kernel_size = 513;  ///< Odd, in [1, fft_size].
  MatchEqFirPhase phase = MatchEqFirPhase::LinearPhase;
  /// 0 selects a reasonable default for offline partitioned convolution; at most
  /// sonare::rt::kMaxFirPartitionSize.
  int partition_size = 0;
};

void validate_config(const MatchEqConfig& config);
void validate_config(const MatchEqFirConfig& config);

/// @brief The per-frequency gain taking @p source toward @p reference.
/// @throw SonareParameterRefusal when either side has no measurable level in any bin.
MatchEqCurve match_eq_curve(const ReferenceSpectrum& source, const ReferenceSpectrum& reference,
                            const MatchEqConfig& config = {});
std::vector<float> match_eq_fir_kernel(const MatchEqCurve& curve, int sample_rate,
                                       const MatchEqFirConfig& config = {});
Audio apply_match_eq(const Audio& audio, const ReferenceSpectrum& source,
                     const ReferenceSpectrum& reference, const MatchEqConfig& match_config = {},
                     const MatchEqFirConfig& fir_config = {});
float estimate_reference_delay_samples(const Audio& source, const Audio& reference,
                                       int max_abs_delay);
float estimate_reference_delay_samples(const Audio& source_left, const Audio& source_right,
                                       const Audio& reference_left, const Audio& reference_right,
                                       int max_abs_delay);
Audio align_reference_to_source(const Audio& source, const Audio& reference, int max_abs_delay);
/// @brief Peaking bands whose composite response follows the source/reference difference.
/// @details Overlapping RBJ peaking sections add in log magnitude, so band gains
///          are solved against the summed response of the whole band set rather
///          than assigned independently, and @c max_gain_db bounds that summed
///          response at every curve frequency instead of bounding one section.
std::vector<eq::EqBand> match_eq_bands(const ReferenceSpectrum& source,
                                       const ReferenceSpectrum& reference,
                                       const MatchEqConfig& config = {});
/// @copydoc match_eq_bands
std::vector<eq::EqBand> match_eq_bands_from_curve(const MatchEqCurve& curve,
                                                  const MatchEqConfig& config = {});
void configure_equalizer_from_match(eq::EqualizerProcessor& equalizer,
                                    const ReferenceSpectrum& source,
                                    const ReferenceSpectrum& reference,
                                    const MatchEqConfig& config = {});
/// @brief Configures @p equalizer from the spectra of two buffers.
/// @details The buffers may differ in length and rate; a @p reference at another
///          rate is resampled onto @p source's first, and equal rates take no
///          resample pass.
void configure_equalizer_from_audio(eq::EqualizerProcessor& equalizer, const Audio& source,
                                    const Audio& reference, const MatchEqConfig& config = {});

}  // namespace sonare::mastering::match
