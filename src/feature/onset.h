#pragma once

/// @file onset.h
/// @brief Onset strength computation for rhythm analysis.

#include <vector>

#include "feature/mel_spectrogram.h"

namespace sonare {

/// @brief Default band count of @ref onset_strength_multi.
inline constexpr int kOnsetStrengthMultiDefaultBands = 3;

/// @brief The positive counts of the onset functions (lag, n_bands).
inline constexpr util::check::NumericDomain kOnsetCountDomain =
    util::check::integer_domain_of<int>(1);

/// @brief Configuration for onset strength computation.
struct OnsetConfig {
  int lag = 1;           ///< Time lag for computing differences (frames)
  bool detrend = false;  ///< Mean-subtract the onset curve. Default false to match
                         ///< librosa.onset.onset_strength (detrend=False); the internal
                         ///< beat/tempo analyzers opt in explicitly.
  bool center = true;    ///< Pad frames so each onset value is aligned to the frame center
  /// Keep the log floor under the 80 dB cut below the loudest band, so the envelope is the same at
  /// every input gain. False keeps librosa's absolute floor, which shortens the range of quiet
  /// input; the internal analyzers opt in.
  bool level_invariant_floor = false;
};

/// @brief Computes onset strength envelope from Mel spectrogram.
/// @details Uses half-wave rectified first-order difference of log Mel spectrogram.
/// @param mel_spec Mel spectrogram
/// @param config Onset configuration
/// @return Onset strength envelope [n_frames]
std::vector<float> compute_onset_strength(const MelSpectrogram& mel_spec,
                                          const OnsetConfig& config = OnsetConfig());

/// @brief Aligns an onset envelope with centered STFT frame times.
/// @details Keeps the envelope length fixed by dropping trailing frames shifted
///          past the end. Callers that compute a Mel spectrogram outside the
///          Audio overload must use the same @p n_fft and @p hop_length.
std::vector<float> center_onset_strength(std::vector<float> onset_env, int n_fft, int hop_length,
                                         bool center);

/// @brief Aligns an onset envelope with the frame times of the STFT @p geometry produced it.
/// @details The shift follows the window: the default window (`win_length` 0) floors half of
///          `n_fft` to frames as the integer overload does; an explicit, rate-converted window
///          rounds half of `win_length`.
std::vector<float> center_onset_strength(std::vector<float> onset_env, const StftConfig& geometry,
                                         bool center);

/// @brief Frames by which center_onset_strength(@p geometry, @p center) right-shifts the envelope.
/// @return 0 when not centered; otherwise floor(win / (2 hop)) for the default window and
///         round(win / (2 hop)) for an explicit one.
int onset_center_shift_frames(const StftConfig& geometry, bool center);

/// @brief Computes onset strength envelope from audio.
/// @param audio Input audio
/// @param mel_config Mel spectrogram configuration
/// @param onset_config Onset configuration
/// @return Onset strength envelope [n_frames]
std::vector<float> compute_onset_strength(const Audio& audio,
                                          const MelConfig& mel_config = MelConfig(),
                                          const OnsetConfig& onset_config = OnsetConfig());

/// @brief Refuses a multi-band onset band count below one, naming n_bands.
/// @throws SonareParameterRefusal(InvalidParameter).
void validate_onset_n_bands(int n_bands);

/// @brief Computes multi-band onset strength (separate strength for different frequency bands).
/// @param mel_spec Mel spectrogram
/// @param n_bands Number of frequency bands (divides Mel bands evenly)
/// @param config Onset configuration
/// @return Multi-band onset strength [n_bands x n_frames]
std::vector<float> onset_strength_multi(const MelSpectrogram& mel_spec,
                                        int n_bands = kOnsetStrengthMultiDefaultBands,
                                        const OnsetConfig& config = OnsetConfig());

/// @brief Backtracks each onset event to the most recent local minimum of an
///        energy-like signal (librosa.onset.onset_backtrack).
/// @param events Indices of detected onsets (frame indices)
/// @param energy Reference energy curve aligned with @p events (typically the
///        onset envelope or short-time energy)
/// @return Adjusted onset indices, each shifted to the nearest local minimum at
///         or before it. An index is a local minimum when the curve is
///         non-increasing into it and strictly rising out of it
///         (@c energy[i] <= @c energy[i-1] and @c energy[i] < @c energy[i+1]),
///         which places it at the LAST sample of a flat run rather than the
///         first; index 0 is always a candidate, so an event with no preceding
///         minimum resolves to 0. Returned values are clipped to
///         [0, energy.size()).
std::vector<int> onset_backtrack(const std::vector<int>& events, const std::vector<float>& energy);

/// @brief Computes spectral flux (unsigned L1 norm of spectral difference).
/// @param spec Spectrogram
/// @param lag Time lag for computing differences
/// @return Spectral flux envelope [n_frames]
std::vector<float> spectral_flux(const Spectrogram& spec, int lag = 1);

/// @brief Spectral flux over a caller-supplied magnitude buffer.
/// @details The pointer form its siblings in spectral.h already have, so a consumer
///          holding a magnitude tile can run flux on it without a Spectrogram. Flux
///          is the one descriptor that reads two frames, so a tiled caller must
///          supply @p lag frames of overlap ahead of the frames it wants and drop
///          that many leading outputs; frames [0, lag) of the result are zero by
///          construction, which is correct only at the start of the signal.
/// @param magnitude Magnitude spectrum [n_bins x n_frames], row-major
/// @param n_bins Number of frequency bins
/// @param n_frames Number of frames in @p magnitude
/// @param lag Time lag for computing differences
/// @return Spectral flux envelope [n_frames]
std::vector<float> spectral_flux(const float* magnitude, int n_bins, int n_frames, int lag = 1);

}  // namespace sonare
