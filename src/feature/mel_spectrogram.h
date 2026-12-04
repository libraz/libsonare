#pragma once

/// @file mel_spectrogram.h
/// @brief Mel spectrogram and MFCC computation.

#include <cmath>
#include <limits>
#include <vector>

#include "core/audio.h"
#include "core/spectrum.h"
#include "filters/mel.h"
#include "util/constants.h"
#include "util/exception.h"
#include "util/numeric_validation.h"
#include "util/parameter_checks.h"
#include "util/types.h"

namespace sonare {

/// @brief Default MFCC coefficient count of @ref MelSpectrogram::mfcc.
inline constexpr int kMfccDefaultCount = 20;

/// @brief The finite, nonnegative lifter shared by forward and inverse MFCC.
inline constexpr util::check::NumericDomain kMfccLifterDomain =
    util::check::real_domain_above(0.0, true);

inline void validate_mfcc_lifter(double lifter) {
  if (!util::check::in_domain(lifter, kMfccLifterDomain) ||
      lifter > std::numeric_limits<float>::max()) {
    util::check::refuse_outside(kMfccLifterDomain, "lifter");
  }
}

/// @brief Gain applied to one MFCC coefficient. A tiny gain rounds to unity.
inline float mfcc_lift_at(float lifter, int coefficient) {
  if (lifter < std::numeric_limits<float>::epsilon() / 2.0f) return 1.0f;
  return 1.0f +
         (lifter / 2.0f) * std::sin(constants::kPi * static_cast<float>(coefficient + 1) / lifter);
}

/// @brief The delta smoothing widths of @ref MelSpectrogram::delta: odd integers from 3.
inline constexpr util::check::NumericDomain kMelDeltaWidthDomain =
    util::check::integer_domain(3, std::numeric_limits<int>::max());

/// @brief The MFCC coefficient counts of @ref MelSpectrogram::mfcc.
inline constexpr util::check::NumericDomain kMfccCountDomain =
    util::check::integer_domain_of<int>(1);

/// @brief Configuration for Mel spectrogram computation.
struct MelConfig {
  // Mel filterbank settings
  int n_mels = constants::kDefaultNMels;  ///< Number of Mel bands
  float fmin = 0.0f;                      ///< Minimum frequency in Hz
  float fmax = 0.0f;               ///< Maximum frequency in Hz, at most Nyquist (0 = Nyquist).
  bool htk = false;                ///< Use HTK formula instead of Slaney
  MelNorm norm = MelNorm::Slaney;  ///< Normalization type

  // STFT settings
  int n_fft = 2048;                      ///< FFT size
  int hop_length = 512;                  ///< Hop length between frames
  int win_length = 0;                    ///< Window length (0 = n_fft)
  WindowType window = WindowType::Hann;  ///< Window function
  bool center = true;                    ///< Pad signal to center frames

  /// @brief The upper band edge that applies at @p sample_rate: @ref fmax, or the Nyquist when 0.
  constexpr float resolved_fmax(int sample_rate) const {
    return fmax > 0.0f ? fmax : static_cast<float>(sample_rate) / 2.0f;
  }

  /// @brief Converts to StftConfig for STFT computation.
  /// @details Every field is bound by name. A StftConfig member that is added or reordered can
  ///          then not silently rebind this conversion to a different field, which a positional
  ///          initializer of three consecutive ints does without a diagnostic.
  constexpr StftConfig to_stft_config() const {
    StftConfig config;
    config.n_fft = n_fft;
    config.hop_length = hop_length;
    config.win_length = win_length;
    config.window = window;
    config.center = center;
    // Stated rather than inherited, even though it is the StftConfig default: a mel analysis
    // pads with zeros.
    config.pad_mode = PadMode::Constant;
    return config;
  }

  /// @brief Converts to MelFilterConfig for filterbank generation.
  /// @details Bound by name for the same reason; fmin and fmax are adjacent floats.
  constexpr MelFilterConfig to_mel_filter_config() const {
    MelFilterConfig config;
    config.n_mels = n_mels;
    config.fmin = fmin;
    config.fmax = fmax;
    config.htk = htk;
    config.norm = norm;
    return config;
  }
};

/// @brief Mel spectrogram representation with optional MFCC computation.
/// @details Computes and caches Mel spectrogram from audio or STFT.
/// Provides views for power, dB, and MFCC coefficients.
class MelSpectrogram {
 public:
  /// @brief Default constructor creates empty Mel spectrogram.
  MelSpectrogram();

  /// @brief Computes Mel spectrogram from audio signal.
  /// @param audio Input audio
  /// @param config Mel spectrogram configuration
  /// @return MelSpectrogram object
  static MelSpectrogram compute(const Audio& audio, const MelConfig& config = MelConfig());

  /// @brief Computes Mel spectrogram from existing spectrogram.
  /// @param spec Spectrogram (STFT result)
  /// @param sr Sample rate in Hz
  /// @param mel_config Mel filterbank configuration
  /// @return MelSpectrogram object
  static MelSpectrogram from_spectrogram(const Spectrogram& spec, int sr,
                                         const MelFilterConfig& mel_config = MelFilterConfig());

  /// @brief Returns number of Mel bands.
  int n_mels() const { return n_mels_; }

  /// @brief Returns number of time frames.
  int n_frames() const { return n_frames_; }

  /// @brief Returns sample rate.
  int sample_rate() const { return sample_rate_; }

  /// @brief Returns hop length used.
  int hop_length() const { return hop_length_; }

  /// @brief Returns true if Mel spectrogram is empty.
  bool empty() const { return n_frames_ == 0 || n_mels_ == 0; }

  /// @brief Returns duration in seconds.
  float duration() const;

  /// @brief Returns Mel power spectrogram [n_mels x n_frames].
  MatrixView<float> power() const;

  /// @brief Returns pointer to power data.
  const float* power_data() const { return power_.data(); }

  /// @brief Returns Mel spectrogram in decibels [n_mels x n_frames].
  /// @param ref Reference value (default 1.0)
  /// @param amin Minimum amplitude to avoid log(0) (default constants::kEpsilon)
  /// @param top_db Threshold below max dB to clamp (default constants::kDefaultTopDb, +inf to
  /// disable; negative or NaN is refused)
  /// @return dB values (computed fresh, not cached)
  std::vector<float> to_db(float ref = 1.0f, float amin = constants::kEpsilon,
                           float top_db = constants::kDefaultTopDb) const;

  /// @brief Computes MFCC coefficients [n_mfcc x n_frames].
  /// @param n_mfcc Number of MFCC coefficients to return
  /// @param lifter Finite nonnegative liftering coefficient (0 = no liftering)
  /// @return MFCC coefficients
  /// @details Applies DCT-II to log Mel spectrogram.
  std::vector<float> mfcc(int n_mfcc = kMfccDefaultCount, float lifter = 0.0f) const;

  /// @brief Computes delta (first derivative) of features.
  /// @param features Input features [n_features x n_frames]
  /// @param n_features Number of features per frame
  /// @param width Window width for delta computation
  /// @return Delta features [n_features x n_frames]
  /// @details A @p width above @p n_frames clamps reads to the edge frames; offsets past
  ///          `n_frames - 1` are summed in closed form, so the work per element is at most
  ///          @p n_frames whatever the width.
  /// @throw sonare::SonareException (InvalidParameter) on a null @p features, a
  ///        non-positive dimension, an even or under-3 @p width, or any
  ///        non-finite element of @p features. The finiteness precondition
  ///        lives here so every surface reports it identically.
  static std::vector<float> delta(const float* features, int n_features, int n_frames,
                                  int width = 9);

  /// @brief Access value at (mel, frame).
  float at(int mel, int frame) const;

 private:
  MelSpectrogram(std::vector<float> power, int n_mels, int n_frames, int sample_rate,
                 int hop_length);

  std::vector<float> power_;  ///< Mel power spectrogram [n_mels * n_frames]
  int n_mels_;
  int n_frames_;
  int sample_rate_;
  int hop_length_;
};

}  // namespace sonare
