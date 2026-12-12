#pragma once

#include <stddef.h>
#include <stdint.h>

#include "sonare_c_types.h"

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// Detailed analysis primitives
// ============================================================================

/// @brief Tempo analysis with an explicit search range and framing.
/// @details Analyses at the caller's @p sample_rate. @ref sonare_detect_bpm
///          resamples to the shared analysis rate first, so the two can report
///          slightly different tempi for the same recording -- measured against
///          synthesized click trains, this entry is the closer of the two at
///          rates above the analysis rate. @p n_fft is the analysis window
///          length in samples at 22050 Hz, rescaled to @p sample_rate;
///          @p hop_length is in samples of the caller's buffer. A range other than 60-200 BPM
///          is searched as given, and the 60-200 estimate is kept when it lies inside it.
/// @param out Receives heap-owned arrays; free with sonare_free_bpm_analysis_result.
SonareError sonare_analyze_bpm(const float* samples, size_t length, int sample_rate, float bpm_min,
                               float bpm_max, int n_fft, size_t hop_length, int max_candidates,
                               SonareBpmAnalysisResult* out);
/// @brief Options for @ref sonare_analyze_impulse_response.
/// @details Fill with @ref sonare_analyze_impulse_response_options_init before setting fields.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_analyze_impulse_response_options_init.
  uint32_t struct_size;
  /// Decay-fit range in dB; finite and positive. Default 30.
  float min_decay_db;
} SonareAnalyzeImpulseResponseOptions;

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_analyze_impulse_response_options_init(SonareAnalyzeImpulseResponseOptions* options);

/// @brief Analyzes an impulse response.
/// @details A NULL @p options takes the defaults.
/// @param out Receives heap-owned arrays; free with sonare_free_acoustic_result.
SonareError sonare_analyze_impulse_response(const float* samples, size_t length, int sample_rate,
                                            int n_octave_bands,
                                            const SonareAnalyzeImpulseResponseOptions* options,
                                            SonareAcousticResult* out);
/// @param out Receives heap-owned arrays; free with sonare_free_acoustic_result.
SonareError sonare_detect_acoustic(const float* samples, size_t length, int sample_rate,
                                   int n_octave_bands, int n_third_octave_subbands,
                                   float min_decay_db, float noise_floor_margin_db,
                                   SonareAcousticResult* out);
/// @brief Rhythm analysis: tempo, beat positions, meter and groove together.
/// @details Its @c bpm is the beat tracker's own estimate, refined from the
///          local beat period, and is a third figure rather than either tempo
///          entry's -- measured against synthesized click trains it differs
///          from both at every rate tested, including the shared analysis rate
///          where nothing resamples, and lands closer to the known tempo than
///          either. Analyses at the caller's @p sample_rate. @p n_fft is the
///          analysis window length in samples at 22050 Hz, rescaled to
///          @p sample_rate; @p hop_length is in samples of the caller's buffer.
/// @param start_bpm Finite, positive BPM prior that seeds beat tracking if the tempo search
///                  finds none. The result reports measured tempo or NaN.
/// @param out Receives heap-owned arrays; free with sonare_free_rhythm_result.
SonareError sonare_analyze_rhythm(const float* samples, size_t length, int sample_rate,
                                  float bpm_min, float bpm_max, float start_bpm, int n_fft,
                                  size_t hop_length, SonareRhythmResult* out);
/// @param hop_length Hop in samples of the caller's buffer, at @p sample_rate.
/// @param out Receives heap-owned arrays; free with sonare_free_dynamics_result.
SonareError sonare_analyze_dynamics(const float* samples, size_t length, int sample_rate,
                                    float window_sec, size_t hop_length,
                                    float compression_threshold_db, SonareDynamicsResult* out);
/// @param n_fft Analysis window length in samples at 22050 Hz, rescaled to
///   @p sample_rate; @p hop_length is in samples of the caller's buffer.
/// @param out Receives heap-owned arrays; free with sonare_free_timbre_result.
SonareError sonare_analyze_timbre(const float* samples, size_t length, int sample_rate, int n_fft,
                                  size_t hop_length, int n_mels, int n_mfcc, float window_sec,
                                  SonareTimbreResult* out);
/// @brief Fills @p options with sizeof and the library defaults. A NULL @p options is ignored.
void sonare_chord_detection_options_init(SonareChordDetectionOptions* options);
/// @brief Detects a continuous chord/N.C. timeline.
/// @details Final correlations below @c options->threshold (which must be in [0, 1])
///   produce @c SONARE_CHORD_UNKNOWN segments instead of a guessed chord.
/// @param options NULL for the defaults; start from @ref sonare_chord_detection_options_init.
///   @c n_fft is the STFT chroma window in samples at 22050 Hz, rescaled to the input rate
///   so its duration is the same at every rate; @c hop_length is in samples of the caller's
///   buffer, at @p sample_rate.
/// @param out Receives heap-owned arrays; free with sonare_free_chord_analysis_result.
SonareError sonare_detect_chords(const float* samples, size_t length, int sample_rate,
                                 const SonareChordDetectionOptions* options,
                                 SonareChordAnalysisResult* out);
/// @brief Functional (Roman-numeral) harmony analysis of detected chords.
/// @details Detects chords with @p options (same algorithm as
///   sonare_detect_chords), then labels each detected chord relative to the supplied key
///   exactly as sonare_chord_functions does: @p chords is the timed detection result, @p roman
///   the numeral of each chord ("I", "V7", "vi", "N.C.") and @p functions its harmonic function
///   ("tonic", "subdominant", "dominant", "chromatic", "none"). Both string arrays have one
///   entry per chord, in chord order.
/// @param options NULL for the defaults; start from @ref sonare_chord_detection_options_init.
/// @param key_root Tonic pitch class of the analysis key.
/// @param key_mode Mode of the analysis key (major/minor/...).
/// @param chords Receives the detection result; free with sonare_free_chord_analysis_result.
/// @param roman Receives a heap-owned string array; free with sonare_free_string_array.
/// @param functions Receives a heap-owned string array; free with sonare_free_string_array.
/// @return SONARE_ERROR_INVALID_PARAMETER for empty @p samples or invalid options.
SonareError sonare_chord_functional_analysis(const float* samples, size_t length, int sample_rate,
                                             const SonareChordDetectionOptions* options,
                                             SonarePitchClass key_root, SonareMode key_mode,
                                             SonareChordAnalysisResult* chords,
                                             SonareStringArray* roman,
                                             SonareStringArray* functions);
/// @brief Roman numeral and harmonic function of chords that are already known.
/// @details Labels each entry of @p chords relative to the key without analysing any audio:
///   @p roman receives the numeral ("I", "V7", "vi", "N.C." for an unknown chord) and
///   @p functions the harmonic function ("tonic", "subdominant", "dominant", "chromatic" for a
///   root outside the key's scale, "none" for an unknown chord). Both arrays have @p count
///   entries in chord order; only root and quality are read. Every mode other than minor reads
///   the major scale.
/// @param chords Chords, e.g. the result of sonare_detect_chords; may be NULL when @p count is 0.
/// @param key_root Tonic pitch class of the key.
/// @param key_mode Mode of the key.
/// @param roman Receives a heap-owned string array; free with sonare_free_string_array.
/// @param functions Receives a heap-owned string array; free with sonare_free_string_array.
SonareError sonare_chord_functions(const SonareChord* chords, size_t count,
                                   SonarePitchClass key_root, SonareMode key_mode,
                                   SonareStringArray* roman, SonareStringArray* functions);
/// @brief Fills @p options with sizeof and the library defaults. A NULL @p options is ignored.
void sonare_section_options_init(SonareSectionOptions* options);
/// @brief Detects song-structure sections (intro/verse/chorus/...).
/// @param options NULL for the defaults; start from @ref sonare_section_options_init. A threshold
///   that is negative or not finite is refused with SONARE_ERROR_INVALID_PARAMETER.
/// @param out Receives heap-owned arrays; free with sonare_free_section_result.
SonareError sonare_analyze_sections(const float* samples, size_t length, int sample_rate,
                                    const SonareSectionOptions* options, SonareSectionResult* out);

/// @brief Fills @p options with sizeof and the library defaults. A NULL @p options is ignored.
void sonare_boundary_options_init(SonareBoundaryOptions* options);
/// @brief Detects structural boundaries and returns the novelty curve they came
///   from.
/// @details The unlabelled layer under @ref sonare_analyze_sections, not a view
///   of its output: a caller applying its own threshold needs the curve, which a
///   section list cannot supply.
/// @param options NULL for the defaults; start from @ref sonare_boundary_options_init.
/// @param out Receives heap-owned arrays; free with sonare_free_boundary_result.
SonareError sonare_detect_boundaries(const float* samples, size_t length, int sample_rate,
                                     const SonareBoundaryOptions* options,
                                     SonareBoundaryResult* out);
/// @brief Options for @ref sonare_analyze_melody.
/// @details Fill with @ref sonare_analyze_melody_options_init before setting fields.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_analyze_melody_options_init.
  uint32_t struct_size;
  /// Non-zero selects the pYIN tracker (Viterbi-smoothed, less octave-jumpy) instead of plain
  /// per-frame YIN. Default 0.
  int32_t use_pyin;
  /// When @c use_pyin is set, non-zero zero-pads by frame_length/2 so frame i is centered at
  /// i*hop_length (matches librosa.pyin(center=True)); zero left-aligns. Ignored when
  /// @c use_pyin is 0 (plain YIN is always left-aligned). Default 1.
  int32_t center;
} SonareAnalyzeMelodyOptions;

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_analyze_melody_options_init(SonareAnalyzeMelodyOptions* options);

/// @brief Extracts the melody contour from monophonic audio.
/// @details A NULL @p options takes the defaults: plain YIN, left-aligned, no Viterbi smoothing.
/// @param frame_length Analysis window length in samples at 22050 Hz, rescaled
///   to @p sample_rate.
/// @param hop_length Hop in samples of the caller's buffer.
/// @param threshold Aperiodicity cutoff on the cumulative mean normalized
///   difference function, NOT a level in the units of @p samples. The CMNDF is
///   normalized by construction, so this is scale-free: the same value behaves
///   the same on quiet and loud input, and it does not need calibrating against
///   the caller's own data. Must be within (0, 1]; anything else is rejected
///   with @c SONARE_ERROR_INVALID_PARAMETER. 0.1 is the library default and
///   librosa's. Lower accepts only strongly periodic frames, raising the
///   unvoiced count; higher admits noisier ones. Its meaning depends on
///   @c options->use_pyin: for plain YIN it is the single cutoff a frame's CMNDF
///   minimum must fall below, while for pYIN it is the UPPER BOUND of the swept
///   threshold distribution -- see @ref sonare_pitch_pyin.
/// @param out Receives heap-owned arrays; free with sonare_free_melody_result.
/// @note A @p hop_length that would make the observation matrix pass 500000000 elements is refused
/// with @c SONARE_ERROR_INVALID_PARAMETER naming it.
SonareError sonare_analyze_melody(const float* samples, size_t length, int sample_rate,
                                  float f0_min_hz, float f0_max_hz, size_t frame_length,
                                  size_t hop_length, float threshold,
                                  const SonareAnalyzeMelodyOptions* options,
                                  SonareMelodyResult* out);
/// @brief Releases the arrays of a BPM-analysis result and resets its pointers and counts.
/// @details NULL is a no-op.
void sonare_free_bpm_analysis_result(SonareBpmAnalysisResult* result);
/// @brief Releases the band arrays of an acoustic result and resets its pointers and counts.
/// @details NULL is a no-op.
void sonare_free_acoustic_result(SonareAcousticResult* result);
/// @brief Releases the arrays of a rhythm result and resets its pointers and counts.
/// @details NULL is a no-op.
void sonare_free_rhythm_result(SonareRhythmResult* result);
/// @brief Releases the arrays of a dynamics result and resets its pointers and counts.
/// @details NULL is a no-op.
void sonare_free_dynamics_result(SonareDynamicsResult* result);
/// @brief Releases the arrays of a timbre result and resets its pointers and counts.
/// @details NULL is a no-op.
void sonare_free_timbre_result(SonareTimbreResult* result);
/// @brief Releases the array of a chord-analysis result and resets its pointers and counts.
/// @details NULL is a no-op.
void sonare_free_chord_analysis_result(SonareChordAnalysisResult* result);
/// @brief Releases every string and the item array of a string array and resets it.
/// @details NULL is a no-op.
void sonare_free_string_array(SonareStringArray* result);
/// @brief Releases the array of a section result and resets its pointers and counts.
/// @details NULL is a no-op.
void sonare_free_section_result(SonareSectionResult* result);
/// @brief Releases the arrays of a boundary result and resets its pointers and counts.
/// @details NULL is a no-op.
void sonare_free_boundary_result(SonareBoundaryResult* result);
/// @brief Releases the array of a melody result and resets its pointers and counts.
/// @details NULL is a no-op.
void sonare_free_melody_result(SonareMelodyResult* result);

// ============================================================================
// Core - Synthetic audio generation
// ============================================================================

/// @brief Generates a sine tone. Free @p out with sonare_free_floats.
SonareError sonare_tone(float frequency_hz, int sample_rate, float duration_sec, float phase,
                        float amplitude, float** out, size_t* out_length);
/// @brief Generates a linear or exponential chirp. Free @p out with sonare_free_floats.
/// @param fmin_hz Finite starting frequency, at least 0 for a linear sweep and greater than 0
///        for an exponential sweep.
/// @param fmax_hz Finite ending frequency greater than 0.
SonareError sonare_chirp(float fmin_hz, float fmax_hz, int sample_rate, float duration_sec,
                         int linear, float** out, size_t* out_length);
/// @brief Generates decaying sine clicks at times in seconds. Free @p out with sonare_free_floats.
SonareError sonare_clicks(const float* times, size_t time_count, int sample_rate, size_t length,
                          float frequency_hz, float click_duration_sec, float** out,
                          size_t* out_length);

// ============================================================================
// Features - Constant-Q / Variable-Q transforms
// ============================================================================

/// @brief Forward CQT/VQT magnitude result.
/// @details @c magnitude is [n_bins x n_frames] row-major and @c frequencies has @c n_bins
///   center frequencies (Hz). Free both arrays with @ref sonare_free_cqt_result.
typedef struct {
  int n_bins;          ///< Number of frequency bins.
  int n_frames;        ///< Number of time frames.
  size_t hop_length;   ///< Hop between frames, in samples.
  int sample_rate;     ///< Sample rate of the analysed audio (Hz).
  float* magnitude;    ///< Magnitude matrix, n_bins * n_frames, row-major.
  float* frequencies;  ///< Bin center frequencies in Hz, n_bins entries.
  /// Bandwidth offset in Hz the transform ran with: the resolved value for @ref sonare_vqt
  /// (the ERB-derived one when the call gave NaN), 0 for the three constant-Q transforms.
  float gamma;
} SonareCqtResult;

/// @brief Computes the Constant-Q Transform magnitude.
/// @param filter_scale Filter length scale factor, finite and > 0 (librosa default 1).
/// @note A @p hop_length that would make the output pass 500000000 elements, or an @p n_bins whose
/// filter kernel would pass 33554432 elements, is refused with @c SONARE_ERROR_INVALID_PARAMETER
/// naming it.
SonareError sonare_cqt(const float* samples, size_t length, int sample_rate, size_t hop_length,
                       float fmin_hz, int n_bins, int bins_per_octave, float filter_scale,
                       SonareCqtResult* out);
/// @brief Computes a faster pseudo-CQT magnitude approximation.
/// @param filter_scale As @ref sonare_cqt.
/// @note The work-size limits of @ref sonare_cqt apply to @p hop_length and @p n_bins.
SonareError sonare_pseudo_cqt(const float* samples, size_t length, int sample_rate,
                              size_t hop_length, float fmin_hz, int n_bins, int bins_per_octave,
                              float filter_scale, SonareCqtResult* out);
/// @brief Computes a hybrid CQT magnitude.
/// @param filter_scale As @ref sonare_cqt.
/// @note The work-size limits of @ref sonare_cqt apply to @p hop_length and @p n_bins.
SonareError sonare_hybrid_cqt(const float* samples, size_t length, int sample_rate,
                              size_t hop_length, float fmin_hz, int n_bins, int bins_per_octave,
                              float filter_scale, SonareCqtResult* out);
/// @brief Computes the Variable-Q Transform magnitude (gamma controls Q).
/// @param filter_scale As @ref sonare_cqt.
/// @param gamma Optional bandwidth offset in Hz, finite and >= 0. NaN (not given) selects the
/// librosa-compatible ERB-derived automatic value; 0 is the constant-Q bandwidth; a negative
/// or infinite value is refused. The value the transform ran with is @c out->gamma.
/// @note The work-size limits of @ref sonare_cqt apply to @p hop_length and @p n_bins.
SonareError sonare_vqt(const float* samples, size_t length, int sample_rate, size_t hop_length,
                       float fmin_hz, int n_bins, int bins_per_octave, float filter_scale,
                       float gamma, SonareCqtResult* out);
/// @brief Releases the magnitude and frequency arrays of a CQT/VQT result and sets them to NULL.
/// @details NULL is a no-op.
void sonare_free_cqt_result(SonareCqtResult* result);

/// @brief Reconstructs mono audio from row-major CQT magnitude with Griffin-Lim.
/// @details @p input_length must equal @p n_bins * @p n_frames, otherwise the call returns
///   @c SONARE_ERROR_INVALID_PARAMETER. Iterations must be in [1, 256]. The output is owned
///   by the caller and released with @ref sonare_free_floats.
/// @note A @p hop_length that would make the reconstructed signal, or an @p n_frames that would
/// make its STFT magnitude, pass 500000000 elements is refused with
/// @c SONARE_ERROR_INVALID_PARAMETER naming it.
SonareError sonare_cqt_to_audio(const float* magnitude, size_t input_length, int n_bins,
                                int n_frames, int sample_rate, size_t hop_length, float fmin_hz,
                                int bins_per_octave, int n_iter, float** out, size_t* out_length);

/// @brief Reconstructs mono audio from row-major VQT magnitude with Griffin-Lim.
/// @details Shape, ownership, and iteration rules match @ref sonare_cqt_to_audio.
/// @param gamma Bandwidth offset in Hz, read exactly as @ref sonare_vqt reads it: finite and
/// >= 0, NaN (not given) selecting the ERB-derived automatic value and 0 the constant-Q
/// bandwidth; a negative or infinite value is refused with @c SONARE_ERROR_INVALID_PARAMETER.
/// @note Free @p out with @ref sonare_free_floats.
/// @note The work-size limits of @ref sonare_cqt_to_audio apply to @p hop_length and @p n_frames.
SonareError sonare_vqt_to_audio(const float* magnitude, size_t input_length, int n_bins,
                                int n_frames, int sample_rate, size_t hop_length, float fmin_hz,
                                int bins_per_octave, float gamma, int n_iter, float** out,
                                size_t* out_length);

// ============================================================================
// Features - Spectrogram
// ============================================================================

/// @brief Options for @ref sonare_stft.
/// @details Fill with @ref sonare_stft_options_init before setting fields.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_stft_options_init.
  uint32_t struct_size;
  /// Non-zero also fills SonareStftResult::db with the magnitude in dB. Default 0.
  int32_t db;
  /// Non-zero also fills SonareStftResult::phase with the phase in radians. Default 0.
  int32_t phase;
} SonareStftOptions;

#ifdef __cplusplus
static_assert(sizeof(SonareStftOptions) == 3u * sizeof(uint32_t), "SonareStftOptions layout");
#endif

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_stft_options_init(SonareStftOptions* options);

/// @details A NULL @p options takes the defaults (no dB or phase plane).
/// @param out Receives heap-owned arrays; free with sonare_free_stft_result.
SonareError sonare_stft(const float* samples, size_t length, int sample_rate, int n_fft,
                        size_t hop_length, const SonareStftOptions* options, SonareStftResult* out);

/// @brief Options for @ref sonare_istft.
/// @details Fill with @ref sonare_istft_options_init before setting fields.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_istft_options_init.
  uint32_t struct_size;
  /// Reserved for future use; initialized to 0.
  uint32_t reserved;
  /// Requested output length in samples; 0 uses the natural centered reconstruction length.
  /// Values above 500000000 are refused.
  size_t length_samples;
} SonareIstftOptions;

#ifdef __cplusplus
static_assert(offsetof(SonareIstftOptions, length_samples) == 8u,
              "SonareIstftOptions length_samples offset");
static_assert(sizeof(SonareIstftOptions) == 8u + sizeof(size_t), "SonareIstftOptions layout");
#endif

/// @brief Writes defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_istft_options_init(SonareIstftOptions* options);

/// @brief Reconstructs centered audio from its one-sided STFT magnitude and phase.
/// @details Uses the same periodic Hann analysis and centered framing as @ref sonare_stft. A
///          NULL @p options uses the natural output length. @p hop_length must be positive and
///          the n_fft / hop_length pair must pass the shared Hann COLA validator.
/// @param magnitude n_bins * n_frames magnitudes at index bin * n_frames + frame, as sonare_stft
/// writes them.
/// @param phase Phase in radians, with the same shape and order as @p magnitude.
/// @param options NULL for the natural output length; otherwise start from
///   @ref sonare_istft_options_init. A requested length is limited to 500000000 samples.
/// @param out Receives a heap-owned array; free with @ref sonare_free_floats.
/// @param out_length Receives the number of output samples.
SonareError sonare_istft(const float* magnitude, const float* phase, int n_bins, int n_frames,
                         int n_fft, size_t hop_length, const SonareIstftOptions* options,
                         float** out, size_t* out_length);

// ============================================================================
// Features - Mel
// ============================================================================

/// @brief Options for @ref sonare_mel_spectrogram.
/// @details Fill with @ref sonare_mel_spectrogram_options_init before setting fields.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_mel_spectrogram_options_init.
  uint32_t struct_size;
  /// Minimum Mel frequency in Hz (0.0 keeps the librosa default). A negative or non-finite
  /// bound is rejected with @c SONARE_ERROR_INVALID_PARAMETER rather than resolving to the
  /// default. Default 0.
  float fmin_hz;
  /// Maximum Mel frequency in Hz (0.0 = sample_rate / 2, Nyquist). Must be finite and at
  /// most sample_rate / 2; values above Nyquist are refused. After resolving 0, it
  /// must exceed @c fmin_hz. Default 0.
  float fmax_hz;
  /// Non-zero uses the HTK Mel formula instead of Slaney. Default 0.
  int32_t htk;
} SonareMelSpectrogramOptions;

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_mel_spectrogram_options_init(SonareMelSpectrogramOptions* options);

/// @brief Mel spectrogram; an explicit Mel range lets a forward transform round-trip with the
///        inverse API (sonare_mel_to_stft / _to_audio).
/// @details A NULL @p options takes the defaults (fmin 0, fmax @p sample_rate / 2, Slaney).
///          A finite fmax above Nyquist is refused.
/// @param out Receives heap-owned arrays; free with sonare_free_mel_result.
SonareError sonare_mel_spectrogram(const float* samples, size_t length, int sample_rate, int n_fft,
                                   size_t hop_length, int n_mels,
                                   const SonareMelSpectrogramOptions* options,
                                   SonareMelResult* out);

/// @brief Options for @ref sonare_mel_filterbank.
/// @details Fill with @ref sonare_mel_filterbank_options_init before setting fields.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_mel_filterbank_options_init.
  uint32_t struct_size;
  /// Lower edge of the lowest band in Hz; finite and at least 0. Default 0.
  float fmin_hz;
  /// Upper edge of the highest band in Hz; finite and at least 0, where 0 reads as sample_rate
  /// / 2 (Nyquist). The resolved edge must exceed @c fmin_hz and be at most Nyquist; values above
  /// Nyquist are refused. Default 0.
  float fmax_hz;
  /// Non-zero uses the HTK mel formula instead of Slaney's. Default 0.
  int32_t htk;
  /// A @ref SonareMelNorm. Default @c SONARE_MEL_NORM_SLANEY.
  int32_t norm;
} SonareMelFilterbankOptions;

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_mel_filterbank_options_init(SonareMelFilterbankOptions* options);

/// @brief The mel filterbank that maps an STFT power spectrum onto @p n_mels bands.
/// @details Band @c m is a triangle over the FFT bins rising from mel point @c m to its peak at
///          point @c m+1 and falling to point @c m+2, where the points are
///          @ref sonare_mel_frequencies of @p n_mels + 2 over the resolved range.
/// @param sample_rate Sample rate in Hz the spectrum was taken at.
/// @param n_fft FFT size; the filterbank spans its n_fft / 2 + 1 bins.
/// @param n_mels Number of bands, in [1, 4096].
/// @param options NULL for the defaults (@ref sonare_mel_filterbank_options_init).
/// @param out Receives the [n_mels x n_bins] filterbank row-major; free with
///        @ref sonare_free_floats.
/// @param out_length Receives n_mels * n_bins.
/// @param out_n_mels Receives the band count.
/// @param out_n_bins Receives the FFT bin count, n_fft / 2 + 1.
/// @return SONARE_ERROR_INVALID_PARAMETER for an argument outside its domain, or a range whose
///         resolved upper edge is not above @c fmin_hz.
SonareError sonare_mel_filterbank(int sample_rate, int n_fft, int n_mels,
                                  const SonareMelFilterbankOptions* options, float** out,
                                  size_t* out_length, int* out_n_mels, int* out_n_bins);

/// @brief @p n_mels frequencies equally spaced on the mel scale from @p fmin_hz to @p fmax_hz,
///        both included; one point is @p fmin_hz alone.
/// @param n_mels Number of points, at least 1.
/// @param fmin_hz First point in Hz; finite and at least 0.
/// @param fmax_hz Last point in Hz; finite and greater than @p fmin_hz. No value stands for the
///        Nyquist here, since no sample rate is given.
/// @param htk Non-zero uses the HTK mel formula instead of Slaney's.
/// @param out Receives the points in Hz; free with @ref sonare_free_floats.
/// @param out_length Receives @p n_mels.
/// @return SONARE_ERROR_INVALID_PARAMETER when @p n_mels is below 1, @p fmin_hz is not finite or
///         is negative, or @p fmax_hz is not finite or not greater than @p fmin_hz.
SonareError sonare_mel_frequencies(int n_mels, float fmin_hz, float fmax_hz, int32_t htk,
                                   float** out, size_t* out_length);

/// @brief Options for @ref sonare_mfcc.
/// @details Fill with @ref sonare_mfcc_options_init before setting fields.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_mfcc_options_init.
  uint32_t struct_size;
  /// Minimum Mel frequency in Hz; as @ref SonareMelSpectrogramOptions. Default 0.
  float fmin_hz;
  /// Maximum Mel frequency in Hz; as @ref SonareMelSpectrogramOptions. Default 0.
  float fmax_hz;
  /// Non-zero uses the HTK Mel formula instead of Slaney. Default 0.
  int32_t htk;
  /// Finite, nonnegative cepstral lifter (0.0 = no liftering). The inverses
  /// (@ref sonare_mfcc_to_mel, @ref sonare_mfcc_to_audio) undo it when given the same value,
  /// which the result carries as @c lifter. Default 0.
  float lifter;
} SonareMfccOptions;

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_mfcc_options_init(SonareMfccOptions* options);

/// @brief MFCC with an optional explicit Mel range (see @ref sonare_mel_spectrogram).
/// @details A NULL @p options takes the defaults.
///          The Mel frequency bounds are checked before the FFT geometry, and the
///          samples are scanned for non-finite values after both.
/// @param out Receives heap-owned arrays; free with sonare_free_mfcc_result.
SonareError sonare_mfcc(const float* samples, size_t length, int sample_rate, int n_fft,
                        size_t hop_length, int n_mels, int n_mfcc, const SonareMfccOptions* options,
                        SonareMfccResult* out);

/// @brief Computes first-order delta features from a row-major feature matrix.
/// @details Mirrors @c MelSpectrogram::delta and librosa.feature.delta with a
///          first-order regression. @p features is [n_features x n_frames].
///          @p width must be odd and at least 3. The returned matrix has the
///          same shape and is released with @ref sonare_free_floats.
SonareError sonare_mel_delta(const float* features, int n_features, int n_frames, int width,
                             float** out);

// ============================================================================
// Features - Inverse reconstruction (Mel/MFCC -> spectrogram -> audio)
// ============================================================================

/// @brief Result of an inverse spectrogram reconstruction.
/// @details @c data is a row-major [rows x n_frames] matrix (rows = n_bins for mel_to_stft,
///   n_mels for mfcc_to_mel). Free @c data with @ref sonare_free_inverse_result.
typedef struct {
  int rows;      ///< Number of rows (frequency or Mel bins).
  int n_frames;  ///< Number of time frames.
  float* data;   ///< Matrix values, rows * n_frames, row-major.
} SonareInverseResult;

/* LENGTH CONTRACT (the inverse functions below):
   each takes an explicit input_length (number of floats actually present in the
   input matrix) and returns SONARE_ERROR_INVALID_PARAMETER when it does not
   exactly match the size implied by the declared dimensions (n_mels * n_frames
   for the mel_* forms, n_mfcc * n_frames for the mfcc_* forms). The size product
   is also bounded so a 32-bit (WASM) size_t cannot overflow before the
   comparison. NaN/Inf cells are rejected uniformly before reconstruction so they
   cannot poison the inverse pipeline. */

/// @brief Options for @ref sonare_mel_to_stft.
/// @details Fill with @ref sonare_mel_to_stft_options_init before setting fields.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_mel_to_stft_options_init.
  uint32_t struct_size;
  /// Non-zero rebuilds the inverse Mel filterbank with HTK Mel spacing; zero is Slaney.
  /// Default 0.
  int32_t htk;
} SonareMelToStftOptions;

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_mel_to_stft_options_init(SonareMelToStftOptions* options);

/// @brief Approximate inverse of a Mel filterbank (Mel power -> STFT magnitude).
/// @param mel Mel power spectrogram [n_mels x n_frames] row-major.
/// @param input_length Number of floats in @p mel; must equal n_mels * n_frames.
/// @param n_mels Number of Mel bands.
/// @param n_frames Number of time frames.
/// @param sample_rate Sample rate of the audio that produced @p mel (Hz).
/// @param n_fft FFT size of the source STFT (sets output bins = n_fft/2 + 1).
/// @param fmin_hz Minimum Mel frequency in Hz (0.0 for librosa default).
/// @param fmax_hz Maximum Mel frequency in Hz (0.0 = @p sample_rate / 2, Nyquist), finite and
///        at most Nyquist; values above Nyquist are refused. The resolved edge must
///        exceed @p fmin_hz.
/// @param options NULL takes the defaults (Slaney).
/// @param out Receives an [(n_fft/2 + 1) x n_frames] STFT magnitude matrix (not squared).
SonareError sonare_mel_to_stft(const float* mel, size_t input_length, int n_mels, int n_frames,
                               int sample_rate, int n_fft, float fmin_hz, float fmax_hz,
                               const SonareMelToStftOptions* options, SonareInverseResult* out);

/// @brief Options for @ref sonare_mel_to_audio.
/// @details Fill with @ref sonare_mel_to_audio_options_init before setting fields.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_mel_to_audio_options_init.
  uint32_t struct_size;
  /// Non-zero rebuilds the inverse Mel filterbank with HTK Mel spacing; zero is Slaney.
  /// Default 0.
  int32_t htk;
} SonareMelToAudioOptions;

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_mel_to_audio_options_init(SonareMelToAudioOptions* options);

/// @brief Reconstructs audio from a Mel spectrogram via Griffin-Lim.
/// @param mel Mel power spectrogram [n_mels x n_frames] row-major.
/// @param input_length Number of floats in @p mel; must equal n_mels * n_frames.
/// @param n_mels Number of Mel bands.
/// @param n_frames Number of time frames.
/// @param sample_rate Sample rate of the original audio (Hz).
/// @param n_fft FFT size used for reconstruction.
/// @param hop_length Hop length used for reconstruction, or 0 for a
/// quarter of @p n_fft (at least 1).
/// @param fmin_hz Minimum Mel frequency in Hz (0.0 for librosa default).
/// @param fmax_hz Maximum Mel frequency in Hz (0.0 = @p sample_rate / 2, Nyquist), finite and
///        at most Nyquist; values above Nyquist are refused. The resolved edge must
///        exceed @p fmin_hz.
/// @param n_iter Griffin-Lim iterations (e.g. 32).
/// @param options NULL takes the defaults (Slaney).
/// @param out Receives the reconstructed audio samples (caller frees with
///        sonare_free_floats).
/// @param out_length Receives the number of reconstructed samples.
SonareError sonare_mel_to_audio(const float* mel, size_t input_length, int n_mels, int n_frames,
                                int sample_rate, int n_fft, size_t hop_length, float fmin_hz,
                                float fmax_hz, int n_iter, const SonareMelToAudioOptions* options,
                                float** out, size_t* out_length);
/// @brief Reconstruct mono audio from an STFT magnitude matrix with Griffin-Lim.
/// @details @p magnitude is row-major [n_bins x n_frames]; @p input_length must
///   equal n_bins * n_frames, n_bins must equal n_fft / 2 + 1, and momentum is in [0, 1).
///   A @p hop_length of 0 is a quarter of @p n_fft (at least 1).
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_griffin_lim(const float* magnitude, size_t input_length, int n_bins,
                               int n_frames, int n_fft, size_t hop_length, int sample_rate,
                               int n_iter, float momentum, float** out, size_t* out_length);

/// @brief Options for @ref sonare_mfcc_to_mel.
/// @details Fill with @ref sonare_mfcc_to_mel_options_init before setting fields.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_mfcc_to_mel_options_init.
  uint32_t struct_size;
  /// Finite, nonnegative lifter used by forward MFCC. Zero means no liftering; positive values undo
  /// the matching sinusoidal lift. Default 0.
  float lifter;
} SonareMfccToMelOptions;

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_mfcc_to_mel_options_init(SonareMfccToMelOptions* options);

/// @brief Inverts MFCC coefficients back to a Mel power spectrogram.
/// @param coefficients MFCC matrix [n_mfcc x n_frames] row-major.
/// @param input_length Number of floats in @p coefficients; must equal n_mfcc * n_frames.
/// @param n_mfcc Number of MFCCs.
/// @param n_frames Number of time frames.
/// @param n_mels Number of Mel bins to reconstruct.
/// @param options NULL takes the defaults (no lifter).
/// @param out Receives an [n_mels x n_frames] Mel power matrix. Cleared on entry, so release a
///        previous result with @ref sonare_free_inverse_result before passing it again.
SonareError sonare_mfcc_to_mel(const float* coefficients, size_t input_length, int n_mfcc,
                               int n_frames, int n_mels, const SonareMfccToMelOptions* options,
                               SonareInverseResult* out);

/// @brief Options for @ref sonare_mfcc_to_audio.
/// @details Fill with @ref sonare_mfcc_to_audio_options_init before setting fields.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_mfcc_to_audio_options_init.
  uint32_t struct_size;
  /// Non-zero rebuilds the intermediate inverse Mel filterbank with HTK Mel spacing; zero is
  /// Slaney. Default 0.
  int32_t htk;
  /// Finite, nonnegative lifter used by forward MFCC (0 = none). Default 0.
  float lifter;
} SonareMfccToAudioOptions;

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_mfcc_to_audio_options_init(SonareMfccToAudioOptions* options);

/// @brief Reconstructs audio directly from MFCC via Mel inversion + Griffin-Lim.
/// @param coefficients MFCC matrix [n_mfcc x n_frames] row-major.
/// @param input_length Number of floats in @p coefficients; must equal n_mfcc * n_frames.
/// @param n_mfcc Number of MFCCs.
/// @param n_frames Number of time frames.
/// @param n_mels Number of Mel bins (must match the MFCC source config).
/// @param sample_rate Sample rate of the original audio (Hz).
/// @param n_fft FFT size used for reconstruction.
/// @param hop_length Hop length used for reconstruction, or 0 for a
/// quarter of @p n_fft (at least 1).
/// @param fmin_hz Minimum Mel frequency in Hz (0.0 for librosa default).
/// @param fmax_hz Maximum Mel frequency in Hz (0.0 = @p sample_rate / 2, Nyquist), finite and
///        at most Nyquist; values above Nyquist are refused. The resolved edge must
///        exceed @p fmin_hz.
/// @param n_iter Griffin-Lim iterations (e.g. 32).
/// @param options NULL takes the defaults (Slaney, no lifter).
/// @param out Receives the reconstructed audio samples (caller frees with
///        sonare_free_floats).
/// @param out_length Receives the number of reconstructed samples.
SonareError sonare_mfcc_to_audio(const float* coefficients, size_t input_length, int n_mfcc,
                                 int n_frames, int n_mels, int sample_rate, int n_fft,
                                 size_t hop_length, float fmin_hz, float fmax_hz, int n_iter,
                                 const SonareMfccToAudioOptions* options, float** out,
                                 size_t* out_length);

/// @brief Frees the matrix held by a SonareInverseResult.
void sonare_free_inverse_result(SonareInverseResult* result);

// ============================================================================
// Features - Chroma
// ============================================================================

/// @brief STFT chromagram (librosa.feature.chroma_stft).
/// @details The chroma filterbank uses a fixed tuning of 0 (concert A440). Unlike
///   librosa.feature.chroma_stft, which estimates tuning from the signal when
///   none is supplied, this entry point does NOT auto-estimate and takes no
///   tuning argument. A tuning offset in cents (@ref sonare_estimate_tuning
///   returns a fraction of a bin; 100 cents at 12 bins per octave per unit) is
///   applied through SonareMusicAnalyzeOptions.tuning_cents (analysis) and
///   SonareChordDetectionOptions.tuning_cents (chord detection); both also
///   measure it themselves under @c tuning_auto.
/// @param out Receives heap-owned arrays; free with sonare_free_chroma_result.
SonareError sonare_chroma(const float* samples, size_t length, int sample_rate, int n_fft,
                          size_t hop_length, SonareChromaResult* out);
/// @brief Options for @ref sonare_chroma_cens.
/// @details Fill with @ref sonare_chroma_cens_options_init before setting fields.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_chroma_cens_options_init.
  uint32_t struct_size;
  /// CQT resolution; a positive multiple of @c n_chroma. Default 36.
  int32_t bins_per_octave;
} SonareChromaCensOptions;

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_chroma_cens_options_init(SonareChromaCensOptions* options);

/// @brief CENS chromagram with configurable CQT resolution.
/// @details A NULL @p options takes the defaults. @c options->bins_per_octave must be a
///   positive multiple of @p n_chroma.
/// @param out Receives heap-owned arrays; free with sonare_free_chroma_result.
SonareError sonare_chroma_cens(const float* samples, size_t length, int sample_rate,
                               size_t hop_length, int n_chroma,
                               const SonareChromaCensOptions* options, SonareChromaResult* out);
/// @brief Options for @ref sonare_chroma_cqt.
/// @details Fill with @ref sonare_chroma_cqt_options_init before setting fields.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_chroma_cqt_options_init.
  uint32_t struct_size;
  /// CQT resolution; a positive multiple of @c n_chroma. Default 36.
  int32_t bins_per_octave;
} SonareChromaCqtOptions;

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_chroma_cqt_options_init(SonareChromaCqtOptions* options);

/// @brief Constant-Q chromagram (librosa.feature.chroma_cqt).
/// @details Fixed tuning of 0 (concert A440); no auto-tuning estimation, matching
///   the other chroma entry points. A tuning offset in cents
///   (@ref sonare_estimate_tuning returns a fraction of a bin; 100 cents at 12
///   bins per octave per unit) is applied through
///   SonareMusicAnalyzeOptions.tuning_cents (analysis) and
///   SonareChordDetectionOptions.tuning_cents (chord detection); both also
///   measure it themselves under @c tuning_auto. A NULL @p options takes the defaults;
///   @c options->bins_per_octave must be a positive multiple of @p n_chroma.
/// @param out Receives heap-owned arrays; free with sonare_free_chroma_result.
SonareError sonare_chroma_cqt(const float* samples, size_t length, int sample_rate,
                              size_t hop_length, int n_chroma,
                              const SonareChromaCqtOptions* options, SonareChromaResult* out);
/// @details The CQT resolution is the library's own rather than a parameter, and
///   every pitch class takes the mean of a whole number of its bins, so
///   @p n_chroma must divide 36.
/// @param out Receives heap-owned arrays; free with sonare_free_chroma_result.
SonareError sonare_bass_chroma(const float* samples, size_t length, int sample_rate,
                               size_t hop_length, int n_chroma, SonareChromaResult* out);

// ============================================================================
// Features - Spectral (each returns a float array of per-frame values)
// ============================================================================

/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_spectral_centroid(const float* samples, size_t length, int sample_rate,
                                     int n_fft, size_t hop_length, float** out, size_t* out_count);
/// @brief Options for @ref sonare_spectral_bandwidth.
/// @details Fill with @ref sonare_spectral_bandwidth_options_init before setting fields.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_spectral_bandwidth_options_init.
  uint32_t struct_size;
  /// Minkowski exponent; finite and positive. Default 2.
  float p;
} SonareSpectralBandwidthOptions;

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_spectral_bandwidth_options_init(SonareSpectralBandwidthOptions* options);

/// @brief Spectral bandwidth with a configurable Minkowski exponent.
/// @details A NULL @p options takes the defaults (p = 2).
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_spectral_bandwidth(const float* samples, size_t length, int sample_rate,
                                      int n_fft, size_t hop_length,
                                      const SonareSpectralBandwidthOptions* options, float** out,
                                      size_t* out_count);
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_spectral_rolloff(const float* samples, size_t length, int sample_rate, int n_fft,
                                    size_t hop_length, float roll_percent, float** out,
                                    size_t* out_count);
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_spectral_flatness(const float* samples, size_t length, int sample_rate,
                                     int n_fft, size_t hop_length, float** out, size_t* out_count);
/// @brief Unsigned L1 spectral flux envelope with a positive frame lag.
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_spectral_flux(const float* samples, size_t length, int sample_rate, int n_fft,
                                 size_t hop_length, int lag, float** out, size_t* out_count);
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_zero_crossing_rate(const float* samples, size_t length, int sample_rate,
                                      size_t frame_length, size_t hop_length, float** out,
                                      size_t* out_count);
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_rms_energy(const float* samples, size_t length, int sample_rate,
                              size_t frame_length, size_t hop_length, float** out,
                              size_t* out_count);

/// @brief Spectral contrast: peak-to-valley energy difference per band per frame.
/// @details Mirrors librosa.feature.spectral_contrast. Output is a row-major
///   matrix [(@p n_bands + 1) x n_frames]; the extra row is the residual band.
///   Free @p out with sonare_free_floats.
///
///   Band 0 spans [0, @p fmin_hz], so an @p fmin_hz below one analysis bin
///   (@p sample_rate / @p n_fft) leaves it empty after the band trim. Its row is
///   still finite, but comes from the other bands' extremes rather than from
///   itself, and is neither level-invariant nor confined to the band. Keep
///   @p fmin_hz at or above one bin width for row 0 to mean anything.
/// @param out Receives the freshly allocated [(n_bands + 1) * n_frames] matrix.
/// @param out_length Receives the value count, (n_bands + 1) * n_frames.
/// @param out_n_subbands Receives the row count, @p n_bands + 1: every band, band 0 included.
/// @param out_n_frames Receives the column count, the number of analysis frames.
SonareError sonare_spectral_contrast(const float* samples, size_t length, int sample_rate,
                                     int n_fft, size_t hop_length, int n_bands, float fmin_hz,
                                     float quantile, float** out, size_t* out_length,
                                     int* out_n_subbands, int* out_n_frames);

/// @brief Polynomial coefficients fit to each frame's spectrum.
/// @details Mirrors librosa.feature.poly_features. Output is a row-major matrix
///   [(@p order + 1) x n_frames] with coefficients ordered high-to-low. Free
///   @p out with sonare_free_floats.
/// @param out Receives the freshly allocated [(order + 1) * n_frames] matrix.
/// @param out_length Receives the value count, (order + 1) * n_frames.
/// @param out_n_coefficients Receives the row count, @p order + 1.
/// @param out_n_frames Receives the column count, the number of analysis frames.
/// @note An @p order of @p n_fft / 2 + 1 or more has fewer frequency bins than coefficients; the
/// fit is then underdetermined and the minimum-norm coefficients are returned.
SonareError sonare_poly_features(const float* samples, size_t length, int sample_rate, int n_fft,
                                 size_t hop_length, int order, float** out, size_t* out_length,
                                 int* out_n_coefficients, int* out_n_frames);

/// @brief Raw zero-crossing indices of a signal (librosa.zero_crossings).
/// @details Unlike sonare_zero_crossing_rate (a per-frame rate), this returns the
///   sample indices @c i where the sign of @c y[i] differs from @c y[i-1]. Free
///   @p out with sonare_free_ints.
/// @param threshold Magnitudes <= threshold are treated as zero.
/// @param ref_magnitude Non-zero scales @p threshold by max(|y|).
/// @param pad Non-zero reports index 0 as a crossing when the input has samples.
/// @param zero_pos Non-zero treats the sign of zero as positive.
/// @param out Receives the freshly allocated array of zero-crossing indices.
/// @param out_count Receives the number of indices.
SonareError sonare_zero_crossings(const float* samples, size_t length, float threshold,
                                  int ref_magnitude, int pad, int zero_pos, int** out,
                                  size_t* out_count);

/// @brief Backtrack onset event indices to local minima in an energy curve.
/// @details Mirrors librosa.onset.onset_backtrack. Free @p out with sonare_free_ints.
SonareError sonare_onset_backtrack(const int* events, size_t event_count, const float* energy,
                                   size_t energy_count, int** out, size_t* out_count);

/// @brief Per-octave tuning offset estimated from a list of detected pitches.
/// @details Mirrors librosa.pitch_tuning. NaN represents an unvoiced pitch and is ignored;
///          finite non-positive frequencies are ignored, while either infinity is refused by index.
/// @param frequencies Detected pitch frequencies in Hz.
/// @param length Number of frequencies.
/// @param resolution Tuning resolution in fractions of a bin (e.g. 0.01 = 1 cent).
/// @param bins_per_octave Number of pitch bins per octave (e.g. 12).
/// @param out_tuning Receives the tuning offset in fractions of a bin
///        [-0.5, 0.5). -0.5 is attainable (a pitch half a bin flat); +0.5 is
///        not, because a residual of +0.5 wraps to -0.5.
SonareError sonare_pitch_tuning(const float* frequencies, size_t length, float resolution,
                                int bins_per_octave, float* out_tuning);

/// @brief Global tuning offset of an audio signal (librosa.estimate_tuning).
/// @details Uses piptrack to find spectral peaks, then aggregates via pitch_tuning.
///          A librosa mirror: the offset is in fractions of a bin of
///          @p bins_per_octave, not the cents the analysis options and
///          @ref sonare_tuning_to_reference_hz take; multiply by
///          1200 / @p bins_per_octave to get cents.
/// @param resolution Tuning resolution in fractions of a bin (e.g. 0.01 = 1 cent).
/// @param bins_per_octave Number of pitch bins per octave (e.g. 12).
/// @param out_tuning Receives the tuning offset in fractions of a bin
///        [-0.5, 0.5). -0.5 is attainable (a pitch half a bin flat); +0.5 is
///        not, because a residual of +0.5 wraps to -0.5.
SonareError sonare_estimate_tuning(const float* samples, size_t length, int sample_rate, int n_fft,
                                   size_t hop_length, float resolution, int bins_per_octave,
                                   float* out_tuning);

/// @brief Reference frequency of an A4 raised by @p tuning_cents.
/// @details The converter from the analysis unit (cents, in [-50, 50) for the
///          analysis options) to the Hz a pitch reference is stated in:
///          @p a4_hz * 2^(@p tuning_cents / 1200). Not range-checked beyond
///          finiteness, so a streaming reference several semitones from A440
///          converts exactly.
/// @param tuning_cents Finite tuning in cents.
/// @param a4_hz Concert pitch the tuning is measured from, finite and positive
///        (440 for the library's default).
/// @param out_hz Receives the frequency in Hz.
SonareError sonare_tuning_to_reference_hz(float tuning_cents, float a4_hz, float* out_hz);

/// @brief Tuning, in cents, of a recording whose A4 sits at @p reference_hz.
/// @details Inverse of @ref sonare_tuning_to_reference_hz: 1200 * log2(
///          @p reference_hz / @p a4_hz). The live streaming reference
///          (@c reference_hz) and the transcription reference (@c reference_hz)
///          stay in Hz; this is the bridge to the analysis options' unit.
/// @param reference_hz Finite positive reference frequency.
/// @param a4_hz Finite positive concert pitch (440 for the library's default).
/// @param out_tuning_cents Receives the tuning in cents.
SonareError sonare_reference_hz_to_tuning(float reference_hz, float a4_hz, float* out_tuning_cents);

/// @brief Detects per-frame spectral pitch peaks (librosa.piptrack).
/// @details @p out_pitches and @p out_magnitudes are row-major [n_bins x n_frames]
///          matrices and must each be released with @ref sonare_free_floats.
/// @param out_length Receives the value count of each of the two matrices, n_bins * n_frames.
/// @param out_n_bins Receives the row count, the FFT bin count n_fft / 2 + 1.
/// @param out_n_frames Receives the column count, the number of analysis frames.
SonareError sonare_piptrack(const float* samples, size_t length, int sample_rate, int n_fft,
                            size_t hop_length, float fmin_hz, float fmax_hz, float threshold,
                            float** out_pitches, float** out_magnitudes, size_t* out_length,
                            int* out_n_bins, int* out_n_frames);

/// @brief Owned result of @ref sonare_reassigned_spectrogram.
/// @details All three arrays are row-major [n_bins x n_frames] and are released
///          together with @ref sonare_free_reassigned_spectrogram_result.
typedef struct SonareReassignedSpectrogramResult {
  int n_bins;          ///< Number of frequency bins (n_fft / 2 + 1).
  int n_frames;        ///< Number of time frames.
  float* magnitude;    ///< STFT magnitude, [n_bins x n_frames] row-major.
  float* times;        ///< Reassigned time of each cell in seconds, same layout.
  float* frequencies;  ///< Reassigned frequency of each cell in Hz, same layout.
} SonareReassignedSpectrogramResult;

/// @brief Computes an Auger-Flandrin reassigned spectrogram.
/// @param ref_power Bins with lower power use ordinary bin coordinates, or NaN
///        when @p fill_nan is non-zero.
SonareError sonare_reassigned_spectrogram(const float* samples, size_t length, int sample_rate,
                                          int n_fft, size_t hop_length, float ref_power,
                                          int fill_nan, SonareReassignedSpectrogramResult* out);
/// @brief Releases all arrays in a reassigned-spectrogram result and clears it.
void sonare_free_reassigned_spectrogram_result(SonareReassignedSpectrogramResult* result);

// ============================================================================
// Features - Segmentation
// ============================================================================

/// @brief Heap-owned row-major float matrix returned by segmentation APIs.
typedef struct SonareSegmentMatrix {
  int rows;       ///< Number of rows.
  int cols;       ///< Number of columns.
  float* values;  ///< Matrix values, rows * cols, row-major.
} SonareSegmentMatrix;

/// @brief Heap-owned integer vector returned by segmentation APIs.
typedef struct SonareSegmentIndices {
  int* values;   ///< Index values.
  size_t count;  ///< Number of entries in @c values.
} SonareSegmentIndices;

/// @brief Cross-similarity of column-feature matrices. `metric` is `cosine` or
/// `euclidean`; `mode` is `connectivity` or `affinity`; any other token is refused.
/// @param out Receives a heap-owned matrix; free with sonare_free_segment_matrix.
/// @note An @p x_cols that would make the similarity matrix pass 2147483647 elements is refused
/// with @c SONARE_ERROR_INVALID_PARAMETER naming it.
SonareError sonare_segment_cross_similarity(const float* x, int x_rows, int x_cols, const float* y,
                                            int y_rows, int y_cols, int k, const char* metric,
                                            const char* mode, SonareSegmentMatrix* out);
/// @brief Recurrence matrix of a column-feature matrix. `metric` is `cosine` or `euclidean`;
/// `mode` is `connectivity` or `affinity`; any other token is refused.
/// @param out Receives a heap-owned matrix; free with sonare_free_segment_matrix.
/// @note A @p cols whose cols x cols matrix would pass 2147483647 elements is refused with
/// @c SONARE_ERROR_INVALID_PARAMETER naming it.
SonareError sonare_segment_recurrence_matrix(const float* data, int rows, int cols, int k,
                                             int width, int sym, const char* metric,
                                             const char* mode, SonareSegmentMatrix* out);
/// @brief Lag matrix of an n x n recurrence matrix (librosa.segment.recurrence_to_lag).
/// @details Lag-by-time: `lag[l][i] = rec[(i + l) mod n_lags][i]`, with the recurrence zero-padded
/// to 2n rows when @p pad is 1, so the result is 2n x n (rows n..2n-1 hold the negative lags);
/// with @p pad 0 it is n x n and the lags wrap. @p pad must be 0 or 1.
/// @param out Receives a heap-owned matrix; free with sonare_free_segment_matrix.
SonareError sonare_segment_recurrence_to_lag(const float* recurrence, int n, int pad,
                                             SonareSegmentMatrix* out);
/// @brief Inverse of sonare_segment_recurrence_to_lag: @p lag is n_lags x n_rows with
/// @p n_lags equal to n_rows (unpadded) or 2 * n_rows (padded); any other value is refused.
/// @param out Receives a heap-owned matrix; free with sonare_free_segment_matrix.
SonareError sonare_segment_lag_to_recurrence(const float* lag, int n_rows, int n_lags,
                                             SonareSegmentMatrix* out);
/// @param out Receives a heap-owned index vector; free with sonare_free_segment_indices.
SonareError sonare_segment_subsegment(const float* data, int rows, int cols, const int* boundaries,
                                      size_t boundary_count, int n_segments,
                                      SonareSegmentIndices* out);
/// @param out Receives a heap-owned index vector; free with sonare_free_segment_indices.
SonareError sonare_segment_agglomerative(const float* data, int rows, int cols, int k,
                                         const char* linkage, SonareSegmentIndices* out);
/// @param out Receives a heap-owned matrix; free with sonare_free_segment_matrix.
/// @note A @p win longer than 2 * @p n - 1 is taken as given; its taps beyond that span never land
/// inside the matrix. A @p win above 500000000 or an @p n_filters above 1024 is refused with
/// @c SONARE_ERROR_INVALID_PARAMETER naming it.
SonareError sonare_segment_path_enhance(const float* recurrence, int n, int win, int max_ratio,
                                        int min_ratio, int n_filters, SonareSegmentMatrix* out);
/// @brief Releases the value array of a segment matrix and zeroes the struct; NULL is a no-op.
void sonare_free_segment_matrix(SonareSegmentMatrix* result);
/// @brief Releases the value array of an index vector and zeroes the struct; NULL is a no-op.
void sonare_free_segment_indices(SonareSegmentIndices* result);

// ============================================================================
// Features - Pitch
// ============================================================================

/// @brief Estimate f0 with YIN.
/// @details Like librosa.yin, every complete frame receives a finite frequency estimate;
/// voiced_flag reports whether the threshold was crossed. Periods are searched from
/// floor(sample_rate / fmax) to min(ceil(sample_rate / fmin), frame_length - 1), and
/// the librosa ParameterError cases are rejected with @c SONARE_ERROR_INVALID_PARAMETER:
/// @p f0_max_hz above Nyquist, and an @p f0_min_hz whose period does not fit the frame
/// (sample_rate / fmin >= frame_length - 1).
/// @param threshold Aperiodicity cutoff on the cumulative mean normalized
///   difference function: a frame is voiced when its first CMNDF minimum falls
///   below this. NOT a level in the units of @p samples -- the CMNDF is
///   normalized by construction, so this is scale-free and needs no calibration
///   against the caller's own data. Must be within (0, 1]; anything else is
///   rejected with @c SONARE_ERROR_INVALID_PARAMETER. 0.1 is the library
///   default and librosa's.
/// @param out Receives heap-owned arrays; free with sonare_free_pitch_result.
SonareError sonare_pitch_yin(const float* samples, size_t length, int sample_rate,
                             size_t frame_length, size_t hop_length, float f0_min_hz,
                             float f0_max_hz, float threshold, SonarePitchResult* out);
/// @brief Estimate f0 with probabilistic YIN (librosa.pyin).
/// @param threshold UPPER BOUND of pYIN's swept threshold distribution, not a
///   single cutoff: the tracker sweeps a ladder of CMNDF thresholds from 0 to
///   this value and weights each by a Beta(2, 18) prior, so raising it widens
///   the range of aperiodicity the observation model considers rather than
///   moving one decision boundary. Plain YIN uses the same parameter as a
///   single cutoff (@ref sonare_pitch_yin), so the value does not transfer
///   between the two with the same meaning. NOT a level in the units of
///   @p samples: the CMNDF is normalized by construction, so this is
///   scale-free. Must be within (0, 1]; anything else is rejected with
///   @c SONARE_ERROR_INVALID_PARAMETER. 0.1 is the library default and
///   librosa's.
/// @param fill_na If non-zero, return 0 for unvoiced pYIN f0 frames; otherwise keep NaN.
/// @details The period range and the rejected @p f0_min_hz / @p f0_max_hz combinations are
///   those of @ref sonare_pitch_yin (librosa.pyin's).
/// @note @c out->voiced_flag is the voicing decision — the Viterbi path's
///       voiced/unvoiced state — and is what a consumer should gate on.
///
///       @c out->voiced_prob is NOT a signal-quality confidence. It is pYIN's
///       per-frame voiced OBSERVATION MASS (the same quantity librosa returns):
///       the summed probability of the frame's voiced pitch hypotheses. That
///       mass depends on how many periods of the pitch fit inside
///       @p frame_length, because the CMNDF troughs of a long period computed
///       over a short frame are shallower. For a fixed @p frame_length it
///       therefore rises monotonically with f0 even when the signal quality is
///       identical: a steady three-harmonic tone measured at 2048 samples /
///       48 kHz averages well under 0.1 at C2 and around 0.5 at C5, with every
///       frame flagged voiced throughout.
///
///       Two consequences worth designing around:
///        - a fixed 0.5 threshold on @c voiced_prob (the default in
///          @ref sonare_note_segments) drops entire low registers. Pass
///          @c voiced_flag as the @c voiced_flags argument there, or set the
///          config's @c voiced_threshold.
///        - @c voiced_prob is not a correction weight.
///          @ref sonare_pitch_correct_timevarying does not scale its correction
///          by it; it uses it only to derive voicing when no explicit @c voiced
///          array is supplied.
/// @param out Receives heap-owned arrays; free with sonare_free_pitch_result.
/// @note A @p hop_length that would make the observation matrix pass 500000000 elements is refused
/// with @c SONARE_ERROR_INVALID_PARAMETER naming it.
SonareError sonare_pitch_pyin(const float* samples, size_t length, int sample_rate,
                              size_t frame_length, size_t hop_length, float f0_min_hz,
                              float f0_max_hz, float threshold, int fill_na,
                              SonarePitchResult* out);

/// @brief Configuration for @ref sonare_note_segments.
/// @details Prepare one with @ref sonare_note_segmenter_config_init (50 cents, 30 ms,
///          A4 = 440 Hz, voiced threshold 0.5); every field is then read literally.
typedef struct {
  uint32_t struct_size;  ///< sizeof(SonareNoteSegmenterConfig); set by the init function.
  /// Pitch change in cents that starts a new note; finite and > 0, default 50.
  float segmentation_threshold_cents;
  float min_note_ms;   ///< Shortest note in milliseconds, finite and >= 0; default 30.
  float reference_hz;  ///< Reference pitch in Hz for median_cents, finite and > 0; default 440.
  /// Value of voiced_prob at or above which a frame counts as voiced, in [0, 1]; default 0.5.
  ///
  /// Raise or lower this when the caller's probability track is not a 0/1 flag.
  /// In particular, pYIN's voiced_prob is a frame's voiced observation mass and
  /// rises with F0 for a fixed frame_length, so the 0.5 default silently drops
  /// low-register material: see sonare_pitch_pyin. Passing the pYIN voiced_flag
  /// through the @c voiced argument is the recommended form and needs no
  /// threshold change.
  float voiced_threshold;
} SonareNoteSegmenterConfig;

/// @brief Fills @p config with sizeof and the library defaults. A NULL @p config is ignored.
void sonare_note_segmenter_config_init(SonareNoteSegmenterConfig* config);

/// One monophonic note region detected from an F0 track. Frame bounds are
/// half-open (@c [frame_start, frame_end)); seconds use the supplied frame rate.
typedef struct {
  int frame_start;     ///< First frame of the note (inclusive).
  int frame_end;       ///< One past the last frame of the note.
  float start_sec;     ///< Note start in seconds.
  float end_sec;       ///< Note end in seconds.
  float median_cents;  ///< Median pitch of the voiced frames, in cents above the reference pitch.
} SonareNoteSegment;

/// Heap-owned note-segmentation output. Release with
/// @ref sonare_free_note_segments_result.
typedef struct {
  SonareNoteSegment* segments;  ///< Note array, @c count entries; NULL when empty.
  size_t count;                 ///< Number of notes.
} SonareNoteSegmentsResult;

/// @brief Segment a monophonic F0 track into stable note regions.
/// @param f0_hz F0 values in Hz. A frame carrying no pitch is spelled as zero, a
///        negative value or a non-finite one -- sonare_pitch_pyin emits NaN
///        there unless asked to fill it -- and all three read the same: that
///        frame contributes no measurement.
/// @param voiced_prob Per-frame voicing values in [0, 1] (@p n_frames entries),
///        or NULL. A value below the config's @c voiced_threshold (default 0.5)
///        is treated as unvoiced. Passing @ref sonare_pitch_pyin's
///        @c voiced_prob returns no segments at all for low-register material,
///        because that value is a frame's voiced observation mass and rises with
///        F0 rather than with signal quality; pass @p voiced instead.
/// @param voiced Per-frame voiced flags (@p n_frames entries, non-zero = voiced),
///        or NULL; @ref sonare_pitch_pyin's @c voiced_flag goes here. A flag of
///        1 reads as a voiced_prob of 1.0 and 0 as 0.0, so flags give the same
///        segments as the same values passed as 0/1 probabilities. Exactly one
///        of @p voiced_prob and @p voiced is given; both or neither is
///        INVALID_PARAMETER.
/// @param n_frames Number of F0 frames; must be non-zero.
/// @param frame_rate Number of F0 frames per second; must be finite and > 0.
/// @param config Optional configuration started from @ref sonare_note_segmenter_config_init;
///        NULL selects the same defaults.
/// @param out Receives a heap-owned result, cleared before validation. Empty
///        segmentation is returned as (@c NULL, 0).
SonareError sonare_note_segments(const float* f0_hz, const float* voiced_prob,
                                 const int32_t* voiced, size_t n_frames, float frame_rate,
                                 const SonareNoteSegmenterConfig* config,
                                 SonareNoteSegmentsResult* out);
/// @brief Releases the segment array of a note-segmentation result and clears it; NULL is a no-op.
void sonare_free_note_segments_result(SonareNoteSegmentsResult* result);

// ============================================================================
// Core - Conversion
// ============================================================================

/// @brief Converts Hz to Mel (Slaney formula: linear below 1000 Hz, logarithmic above).
float sonare_hz_to_mel(float hz);
/// @brief Converts Mel (Slaney formula) to Hz.
float sonare_mel_to_hz(float mel);
/// @brief Converts Hz to a MIDI note number (A4 = 440 Hz = 69); non-positive Hz gives -infinity.
float sonare_hz_to_midi(float hz);
/// @brief Converts a MIDI note number to Hz.
float sonare_midi_to_hz(float midi);
/// @brief Nearest note name for @p hz (e.g. "A4", "C#5").
/// @param[out] out_string Receives the name; the caller releases it with
///   @ref sonare_free_string. Set to NULL on failure.
/// @return SONARE_OK, or SONARE_ERROR_INVALID_PARAMETER when @p hz is not
///   finite and positive or has no representable note name.
SonareError sonare_hz_to_note(float hz, char** out_string);
/// @brief Frequency in Hz of a note name (e.g. "A4", "C#5", "Db3"; octave defaults to 4).
/// @details Returns NaN when @p note is NULL, does not parse, or names an octave
///   outside the representable range; @ref sonare_last_error_code is then
///   SONARE_ERROR_INVALID_PARAMETER (detail in @ref sonare_last_error_message).
float sonare_note_to_hz(const char* note);
/// @brief Frame index to seconds. Returns NaN when @p sample_rate or @p hop_length is not positive
///   (detail in @ref sonare_last_error_message).
float sonare_frames_to_time(int frames, int sample_rate, size_t hop_length);
/// @brief Seconds to frame index. Returns 0 when @p sample_rate or @p hop_length is not positive
///   (detail in @ref sonare_last_error_message).
int sonare_time_to_frames(float time_sec, int sample_rate, size_t hop_length);

/// @brief Frame index to sample index; a positive @p n_fft is the offset of n_fft / 2 samples.
/// @details A zero @p n_fft omits centring. For a negative @p n_fft or @p hop_length outside
/// [1, INT_MAX], returns 0 and sets @ref sonare_last_error_code to SONARE_ERROR_INVALID_PARAMETER.
int sonare_frames_to_samples(int frames, size_t hop_length, int n_fft);
/// @brief Sample index to frame index (floor); a positive @p n_fft subtracts n_fft / 2 first.
/// @details A zero @p n_fft omits centring. For a negative @p n_fft or @p hop_length outside
/// [1, INT_MAX], returns 0 and sets @ref sonare_last_error_code to SONARE_ERROR_INVALID_PARAMETER.
int sonare_samples_to_frames(int samples, size_t hop_length, int n_fft);

/* INPUT-BUFFER POLICY for the compat / transform functions below
   (power_to_db, amplitude_to_db, db_to_power, db_to_amplitude, preemphasis,
   deemphasis, frame_signal, pad_center, fix_length, peak_pick,
   vector_normalize, pcen, tonnetz, and the tempogram/plp family):

   - EMPTY input (length == 0) is ALLOWED and yields an empty result
     (*out == NULL, *out_length == 0). This differs from the offline
     audio-analysis entry points (validate_audio_params), where empty audio is
     rejected, because these are pure array transforms with a well-defined empty
     result.
   - A NULL buffer with length > 0 is rejected with SONARE_ERROR_INVALID_PARAMETER.
   - NON-FINITE samples (NaN / Inf) are rejected with
     SONARE_ERROR_INVALID_PARAMETER, matching validate_audio_params, so a NaN can
     never silently propagate through these transforms.

   EMPTY-INPUT EXCEPTIONS: sonare_trim_silence, sonare_split_silence,
   sonare_fix_frames and sonare_tempogram_ratio reject an empty input with
   SONARE_ERROR_INVALID_PARAMETER. For each of them the empty result is already
   the encoding of a real measurement (an all-silent signal, an empty frame list,
   a ratio with no autocorrelation energy), so accepting an empty input would
   make "no data was supplied" indistinguishable from that measurement. Their
   individual contracts are documented at each declaration below. */

/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_power_to_db(const float* values, size_t length, float ref, float amin,
                               float top_db, float** out, size_t* out_length);
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_amplitude_to_db(const float* values, size_t length, float ref, float amin,
                                   float top_db, float** out, size_t* out_length);
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_db_to_power(const float* values, size_t length, float ref, float** out,
                               size_t* out_length);
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_db_to_amplitude(const float* values, size_t length, float ref, float** out,
                                   size_t* out_length);

/// @note Free @p out with @ref sonare_free_floats.
/// @details @p coef must be finite. When @p use_zi is non-zero, @p zi must be
///   finite; when it is zero, @p zi is ignored. Empty input remains a valid
///   empty transform after parameter validation.
SonareError sonare_preemphasis(const float* samples, size_t length, float coef, float zi,
                               int use_zi, float** out, size_t* out_length);
/// @note Free @p out with @ref sonare_free_floats.
/// @details @p coef must be finite. When @p use_zi is non-zero, @p zi must be
///   finite; when it is zero, @p zi is ignored. Empty input remains a valid
///   empty transform after parameter validation.
SonareError sonare_deemphasis(const float* samples, size_t length, float coef, float zi, int use_zi,
                              float** out, size_t* out_length);

/// @brief Trims leading and trailing silence (librosa.effects.trim).
/// @details An entirely silent input succeeds and reports the all-silent result:
///   @c *out == NULL, @c *out_length == 0, @c *start_sample == @c *end_sample == 0.
///   An EMPTY input (@p length == 0) is rejected with
///   SONARE_ERROR_INVALID_PARAMETER so it cannot be confused with that result.
///   @p top_db must be finite and strictly positive.
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_trim_silence(const float* samples, size_t length, float top_db,
                                size_t frame_length, size_t hop_length, float** out,
                                size_t* out_length, int64_t* start_sample, int64_t* end_sample);
/// @brief Lists non-silent intervals as flattened (start, end) pairs.
/// @details An entirely silent input succeeds with zero intervals
///   (@c *out_intervals == NULL, @c *out_interval_count == 0). An EMPTY input
///   (@p length == 0) is rejected with SONARE_ERROR_INVALID_PARAMETER so it
///   cannot be confused with that result. @p top_db must be finite and
///   strictly positive.
/// @note Free @p out_intervals with @ref sonare_free_ints.
SonareError sonare_split_silence(const float* samples, size_t length, float top_db,
                                 size_t frame_length, size_t hop_length, int** out_intervals,
                                 size_t* out_interval_count);

/// @brief Why @ref sonare_split_silence_common found the gaps it did.
/// @details One interval covering everything is the answer to three different
///   situations and the interval list cannot separate them: no take has a quiet
///   moment at all, the takes each have one but not in the same place, or
///   @p top_db was set too loose to see the ones they have.
///
///   **Read @p silence_ceiling_db against the @p top_db that was passed**, which
///   is the whole decision:
///   - ceiling near 0 — a take is sounding continuously. No threshold helps, and
///     a cut point has to come from somewhere other than silence.
///   - ceiling below @p top_db — the threshold was too loose to see the quiet
///     these takes do have. A @p top_db under the reported ceiling finds it.
///   - ceiling at or above @p top_db, and still one interval — every take shows
///     silence at this setting and they do not share any of it. That is the
///     alignment case, and it is what @ref sonare_align_take_to_reference is for.
///
///   The figures come from the same RMS pass the intervals do, so they can never
///   describe a different measurement, and the caller does not re-derive the
///   detector's threshold rule from a second pass of its own.
typedef struct {
  /// @brief The largest @p top_db at which EVERY signal still shows silence.
  /// @details A frame counts as silent when it sits at least @p top_db under its
  ///   own signal's peak RMS, so each signal's deepest dip decides whether any
  ///   threshold can find silence in it, and the union needs all of them quiet at
  ///   once — hence the minimum across the signals. A signal with no peak is
  ///   silent everywhere and constrains nothing; +inf when every signal that has
  ///   a level holds an exactly-zero frame, which every threshold calls silent;
  ///   NaN (not measured) when every signal is silent.
  float silence_ceiling_db;
  /// @brief How many intervals the most and least fragmented signal produced alone.
  /// @details Counted before the union merges anything, and a measure of shape
  ///   rather than of cause: 1 is a take that sounds once and stops, so a take
  ///   that is loud then silent counts 1 exactly as a take with no silence does.
  ///   Use @p silence_ceiling_db to tell those apart; use these to see whether any
  ///   take has an interior gap at all (>= 2) and whether the takes differ in how
  ///   broken up they are (max != min).
  int32_t max_signal_intervals;
  int32_t min_signal_intervals;  ///< Intervals the least fragmented signal produced alone.
} SonareSilenceCommonReport;

/// @brief Lists the intervals where ANY of @p signals is sounding, so every gap
///        between them is silent in all of them.
/// @details What several takes of one part share is the silence, not the sound,
///   and a cut has to fall where every take is quiet or it lands mid-phrase in
///   one of them. The result is therefore the union of what
///   @ref sonare_split_silence reports for each signal, merged where the
///   intervals touch, with each signal judged by that same rule. A signal
///   shorter than the longest contributes nothing past its end, which is the
///   same as being silent there, so takes of unequal length need no padding.
///   @p signal_count == 1 returns exactly what @ref sonare_split_silence does.
///   Signals that are all silent succeed with zero intervals
///   (@c *out_intervals == NULL, @c *out_interval_count == 0); an EMPTY signal
///   is rejected, as there.
/// @param out_report When non-NULL, receives the diagnosis described by
///   @ref SonareSilenceCommonReport; a caller cutting takes has no use for it and passes NULL.
/// @note On failure, all provided output slots are cleared.
/// @note Free @p out_intervals with @ref sonare_free_ints.
SonareError sonare_split_silence_common(const float* const* signals, size_t signal_count,
                                        const size_t* lengths, float top_db, size_t frame_length,
                                        size_t hop_length, int** out_intervals,
                                        size_t* out_interval_count,
                                        SonareSilenceCommonReport* out_report);

/// @note Free @p out with @ref sonare_free_floats.
/// @note A @p hop_length that would make the framed output pass 500000000 elements is refused with
/// @c SONARE_ERROR_INVALID_PARAMETER naming it.
/// @note On failure, all provided output slots are cleared.
SonareError sonare_frame_signal(const float* samples, size_t length, size_t frame_length,
                                size_t hop_length, float** out, size_t* out_length,
                                int* out_n_frames);
/// @brief Centres @p values inside @p target_size, filling both sides with
///        @p pad_value.
/// @param pad_value The literal value written into every added element; must be
/// finite. It carries no sentinel, so a non-finite one is out of domain rather
/// than a request for a default.
/// @note Free @p out with @ref sonare_free_floats.
/// @note A @p target_size above 500000000 elements is refused with
/// @c SONARE_ERROR_INVALID_PARAMETER naming it.
SonareError sonare_pad_center(const float* values, size_t length, size_t target_size,
                              float pad_value, float** out, size_t* out_length);
/// @brief Pads with @p pad_value on the right, or truncates, to @p target_size.
/// @param pad_value As in @ref sonare_pad_center; must be finite.
/// @note Free @p out with @ref sonare_free_floats.
/// @note A @p target_size above 500000000 elements is refused with
/// @c SONARE_ERROR_INVALID_PARAMETER naming it.
SonareError sonare_fix_length(const float* values, size_t length, size_t target_size,
                              float pad_value, float** out, size_t* out_length);
/// @brief Clamps, pads and de-duplicates frame indices (librosa.util.fix_frames).
/// @details An EMPTY @p frames (@p length == 0) is rejected with
///   SONARE_ERROR_INVALID_PARAMETER. With @p pad set, the padded result would be
///   just the bounds (@p x_min, and @p x_max when >= 0) — values a caller cannot
///   tell apart from real detected frames, so an empty onset or beat list would
///   silently gain a frame at @p x_min. The result is never empty.
/// @note Free @p out with @ref sonare_free_ints.
SonareError sonare_fix_frames(const int* frames, size_t length, int x_min, int x_max, int pad,
                              int** out, size_t* out_length);
/// @brief Picks local peaks above an adaptive threshold (librosa.util.peak_pick).
/// @details @p delta is an absolute offset added to the running mean, expressed
///   in the units of @p values — not a normalized or dB quantity. @p values is
///   typically an onset envelope, which this library does not normalize, so the
///   usable range of @p delta depends entirely on the magnitudes the caller's
///   own envelope happens to carry and cannot be derived from the signature.
///   Read a starting value off your own data: run @ref sonare_onset_strength on
///   representative audio and take a small fraction of the envelope's mean or
///   median, then adjust. The remaining windows are in frames.
/// @note Free @p out with @ref sonare_free_ints.
SonareError sonare_peak_pick(const float* values, size_t length, int pre_max, int post_max,
                             int pre_avg, int post_avg, float delta, int wait, int** out,
                             size_t* out_length);
/// @brief Normalizes a vector by the selected norm (librosa.util.normalize).
/// @details @p threshold is compared against the computed norm of @p values, so
///   it is in the units of the caller's own array and not a normalized or dB
///   quantity -- a vector whose norm falls below it is returned unchanged
///   rather than scaled (librosa's @c fill=None). There is no usable range
///   independent of the caller's data; read one off the norm your own input
///   produces. Values at or below @c 1e-10 are raised to that floor, so passing
///   0 means "normalize everything that is not numerically zero". @p norm
///   is a @ref SonareNormType; any other value is refused with
///   SONARE_ERROR_INVALID_PARAMETER.
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_vector_normalize(const float* values, size_t length, SonareNormType norm,
                                    float threshold, float** out, size_t* out_length);

/// @brief Applies PCEN to a row-major spectrogram with positive bin and frame counts.
/// @note The matrix is limited to 500000000 elements. Non-finite values in @p values are
///       refused by index.
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_pcen(const float* values, int n_bins, int n_frames, int sample_rate,
                        size_t hop_length, float time_constant, float gain, float bias, float power,
                        float eps, float** out, size_t* out_length);
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_tonnetz(const float* chromagram, int n_chroma, int n_frames, float** out,
                           size_t* out_length);
/// @note Free @p out with @ref sonare_free_floats.
/// @note A @p win_length that would make the tempogram pass 500000000 elements is refused with
/// @c SONARE_ERROR_INVALID_PARAMETER naming it.
SonareError sonare_tempogram(const float* onset_envelope, size_t length, int sample_rate,
                             size_t hop_length, size_t win_length, int center, int norm, int mode,
                             float** out, size_t* out_length, int* out_n_frames);
/// @note Free @p out with @ref sonare_free_floats.
/// @note The first non-finite onset sample is refused by index before the tempo or
///       window settings are checked. The window length is checked even for an empty envelope.
/// @note A @p win_length or @p n_bins that would make the tempogram pass 500000000 elements is
/// refused with @c SONARE_ERROR_INVALID_PARAMETER naming it.
SonareError sonare_cyclic_tempogram(const float* onset_envelope, size_t length, int sample_rate,
                                    size_t hop_length, size_t win_length, float bpm_min, int n_bins,
                                    float** out, size_t* out_length, int* out_n_frames);
/// @note Free @p out with @ref sonare_free_floats.
/// @note A @p win_length that would make the tempogram pass 500000000 elements is refused with
/// @c SONARE_ERROR_INVALID_PARAMETER naming it.
SonareError sonare_plp(const float* onset_envelope, size_t length, int sample_rate,
                       size_t hop_length, float bpm_min, float bpm_max, size_t win_length,
                       float** out, size_t* out_length);

/// @brief Onset strength envelope from audio (librosa.onset.onset_strength).
/// @details Builds a Mel spectrogram from @p samples and returns the half-wave
///   rectified onset strength envelope. Output length is the number of frames.
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_onset_strength(const float* samples, size_t length, int sample_rate, int n_fft,
                                  size_t hop_length, int n_mels, float** out, size_t* out_length);
/// @brief Multi-band onset strength envelope from audio.
/// @details Output is [n_bands x n_frames] row-major. @p out_n_frames receives
///   the frame count so callers can derive the matrix shape.
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_onset_strength_multi(const float* samples, size_t length, int sample_rate,
                                        int n_fft, size_t hop_length, int n_mels, int n_bands,
                                        float** out, size_t* out_length, int* out_n_frames);

/// @brief Fourier (FFT-based) tempogram of an onset envelope.
/// @details Returns a magnitude matrix [n_bins x n_frames] row-major, where
///   n_bins = win_length / 2 + 1 using integer division. An empty envelope
///   yields zero frames.
/// @note Free @p out with @ref sonare_free_floats.
/// @note A @p win_length that would make the tempogram pass 500000000 elements is refused with
/// @c SONARE_ERROR_INVALID_PARAMETER naming it.
SonareError sonare_fourier_tempogram(const float* onset_envelope, size_t length, int sample_rate,
                                     size_t hop_length, size_t win_length, int center, int norm,
                                     float** out, size_t* out_length, int* out_n_frames);

/// @brief Aggregated tempogram values at integer tempo ratios of a reference tempo.
/// @details A zero @p n_factors selects the library default factors {0.5, 1, 2, 3, 4};
///   @p factors may be NULL or non-NULL in that case. A positive @p n_factors requires a non-NULL
///   @p factors array. The output contains one value per effective factor.
///
///   Rejected with SONARE_ERROR_INVALID_PARAMETER: an EMPTY @p tempogram
///   (@p length == 0), a @p length below @p win_length (fewer than one frame),
///   and any @p factors entry that is not finite and > 0. A zero in the output
///   means "no autocorrelation energy at that lag", so none of these cases may
///   answer with a zero-filled vector. Supplying fewer factors than requested is
///   not possible: the output length always equals the effective factor count.
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_tempogram_ratio(const float* tempogram, size_t length, size_t win_length,
                                   int sample_rate, size_t hop_length, const float* factors,
                                   size_t n_factors, float** out, size_t* out_length);

/// @brief Options for @ref sonare_nnls_chroma.
/// @details Fill with @ref sonare_nnls_chroma_options_init before setting fields.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_nnls_chroma_options_init.
  uint32_t struct_size;
  /// Non-zero blends the STFT chroma into the NNLS chroma. Default 1.
  int32_t enable_stft_blend;
  /// Weight of the STFT chroma in the blend. Default 0.55.
  float stft_blend_weight;
  /// STFT window of the blended chroma, in samples. Default 4096.
  int32_t stft_blend_n_fft;
  /// CQT hop length in samples. Default 512.
  size_t hop_length;
} SonareNnlsChromaOptions;

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_nnls_chroma_options_init(SonareNnlsChromaOptions* options);

/// @brief NNLS chroma from audio (12 x n_frames row-major).
/// @details A NULL @p options takes the defaults.
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_nnls_chroma(const float* samples, size_t length, int sample_rate,
                               const SonareNnlsChromaOptions* options, float** out,
                               size_t* out_length, int* out_n_frames);

/// @brief Integrated/momentary/short-term LUFS and loudness range (offline meter).
SonareError sonare_lufs(const float* samples, size_t length, int sample_rate,
                        SonareLufsResult* out);

/// @brief Per-block momentary LUFS time series.
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_momentary_lufs(const float* samples, size_t length, int sample_rate, float** out,
                                  size_t* out_length);

/// @brief Per-block short-term LUFS time series.
/// @note Free @p out with @ref sonare_free_floats.
SonareError sonare_short_term_lufs(const float* samples, size_t length, int sample_rate,
                                   float** out, size_t* out_length);

#ifdef __cplusplus
}
#endif
