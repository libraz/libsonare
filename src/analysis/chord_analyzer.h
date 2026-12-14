#pragma once

/// @file chord_analyzer.h
/// @brief Chord detection and progression analysis.

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "analysis/chord_hmm.h"
#include "analysis/chord_templates.h"
#include "core/audio.h"
#include "core/spectrum.h"
#include "feature/chroma.h"
#include "util/exception.h"
#include "util/numeric_validation.h"
#include "util/parameter_checks.h"
#include "util/types.h"

namespace sonare {

/// @brief Constants for chord analysis algorithm.
/// @details Parameters match bpm-detector Python implementation.
namespace chord_constants {
/// @brief Default smoothing window in seconds (2-second moving average).
constexpr float kSmoothingWindowSec = 2.0f;

/// @brief Threshold for preferring tetrad over triad (0.05 higher correlation required).
constexpr float kTetradThreshold = 0.05f;

/// @brief Minimum duration for chord segments in seconds.
constexpr float kMinDurationSec = 0.3f;

/// @brief Default correlation threshold for chord detection.
constexpr float kCorrelationThreshold = 0.5f;

/// @brief Extra correlation an extended-vocabulary quality must beat the triad by.
/// @details Wider than @ref kTetradThreshold because the extended qualities are
/// the confusable ones: a sixth chord spells the same pitch classes as a
/// seventh rooted a third away, and an altered dominant adds one tone to a
/// chord a plain seventh already explains.
constexpr float kExtendedQualityThreshold = 0.09f;

/// @brief Weight of the bass-register root evidence in template selection.
/// @details Scales a [-1, 1] salience term — the candidate root's share of the
/// low-register energy, centred on the share an evenly spread bass would give
/// it — added to the template correlation when choosing between candidates.
/// Folding 12 pitch classes into one vector leaves a chord
/// and its relative — A and F#m share two of three tones — with almost the same
/// chroma evidence and no cue for which note is the root; the bass register
/// carries that cue.
///
/// Deliberately a tie-breaker rather than an override. The bass names the root
/// only in root position, so a weight large enough to overturn a clear chroma
/// decision would relabel every inversion after its own bass note. Zero
/// disables the term.
constexpr float kBassRootWeight = 0.15f;

/// @brief Ratio of the constant-Q chord chroma hop to @ref ChordConfig::hop_length.
constexpr int kChordChromaHopMultiplier = 4;

/// @brief HMM emission weight on the beat path.
/// @details Puts a keyless chord change at (2.1 - 0.05) / 17 = 0.12 score units, inside the
/// measured plateau (0.08-0.16); the frame path keeps the decoder's default weight.
constexpr float kBeatChordEmissionWeight = 17.0f;

/// @brief Frames this far below the chord-chroma reference level are treated as silence.
/// @details Constant-Q leakage into a rest sits near -45 dB; frame normalisation would
/// otherwise lift it to the level of a sounding chord.
constexpr float kChordChromaFloorDb = -40.0f;

}  // namespace chord_constants

/// @brief Chroma front-end used for chord recognition.
enum class ChromaMethod {
  STFT,
  NNLS,
  CQT,  ///< @ref chord_chroma at @ref chord_constants::kChordChromaHopMultiplier times the hop
};

/// @brief Front-end settings of @ref chord_chroma.
struct ChordChromaConfig {
  int hop_length = 2048;      ///< Samples at the input rate
  float tuning = 0.0f;        ///< Fractions of a semitone, in [-0.5, 0.5)
  bool use_hpss = false;      ///< HPSS (margin 3) before everything else
  int hpss_n_fft = 2048;      ///< HPSS STFT window at 22050 Hz, rescaled to the input rate
  int hpss_hop_length = 512;  ///< HPSS STFT hop, samples at the input rate
  float highpass_hz = 80.0f;  ///< 4th-order Butterworth high-pass, zero-phase; 0 disables
  bool bass_weighted = true;  ///< 50 % blend with a pre-emphasised 4-octave chroma
};

/// @brief Constant-Q chromagram used for chord recognition.
/// @details Optional HPSS, then the high-pass, then `chroma_cqt` at 36 bins per octave over
/// 7 octaves from C1 (tuning applied to fmin), optionally averaged frame by frame with the
/// same transform of the pre-emphasised signal over the lowest 4 octaves. Frames below
/// @ref chord_constants::kChordChromaFloorDb of the reference level, or below
/// constants::kEpsilon, are zero. The reference is the highest local peak of the frame peaks
/// once the @ref kReferenceIgnoredTopEvents largest are set aside (the loudest frame when there
/// are no more peaks than that), so a single transient does not set it.
/// @throws SonareException(InvalidParameter) on empty audio, a non-positive hop, a tuning
///         outside [-0.5, 0.5) or a negative or non-finite high-pass cutoff.
Chroma chord_chroma(const Audio& audio, const ChordChromaConfig& config = ChordChromaConfig());

/// @brief Detected chord with timing information.
struct Chord {
  PitchClass root;                  ///< Root pitch class
  ChordQuality quality;             ///< Chord quality
  float start;                      ///< Start time in seconds
  float end;                        ///< End time in seconds
  float confidence;                 ///< Detection confidence [0, 1]
  PitchClass bass = PitchClass::C;  ///< Bass pitch class for inversion notation

  /// @brief Returns chord name as string (e.g., "C", "Am").
  std::string to_string() const;

  /// @brief Returns duration in seconds.
  float duration() const { return end - start; }
};

/// @brief Spells a chord from raw root / quality ordinals, as @ref Chord::to_string does.
/// @param root Pitch class 0-11 (C-B); anything else means no chord
/// @param quality @ref ChordQuality ordinal
/// @return Chord symbol (e.g., "C", "C#m"), or "N.C." for no chord
/// @note Never throws and never indexes outside the pitch-class table.
std::string chord_symbol(int root, int quality);

/// @brief Configuration for chord analysis.
struct ChordConfig {
  float min_duration = chord_constants::kMinDurationSec;  ///< Minimum chord duration in seconds
  float smoothing_window =
      chord_constants::kSmoothingWindowSec;                  ///< Smoothing window (2.0s default)
  float threshold = chord_constants::kCorrelationThreshold;  ///< Minimum correlation [0, 1]
  bool use_triads_only = true;                               ///< Use only triads (no 7th chords)
  /// @brief STFT window length in samples at 22050 Hz, rescaled to the input rate.
  /// @details The audio constructor's STFT chroma keeps the window's duration (and so its
  /// frequency resolution) fixed across sample rates, zero-padding to a power-of-two FFT.
  int n_fft = 2048;
  /// @brief Hop length in samples; the CQT front end runs at
  /// @ref chord_constants::kChordChromaHopMultiplier times it.
  int hop_length = 512;
  ChromaMethod chroma_method = ChromaMethod::CQT;  ///< Chroma extraction method
  /// @brief Use beat-synchronized chord detection.
  /// @details The audio constructor tracks beats itself (one extra onset/beat pass) and
  /// falls back to frame-level detection when none are found.
  bool use_beat_sync = true;
  bool use_hmm = true;           ///< Use Viterbi HMM smoothing over chord candidates
  int hmm_beam_width = 24;       ///< Candidate beam width for HMM smoothing
  bool use_key_context = false;  ///< Bias HMM transitions by key context
  PitchClass key_root = PitchClass::C;
  Mode key_mode = Mode::Major;
  bool detect_inversions = false;  ///< Estimate bass pitch class and emit slash chords
  /// @brief Weight of the bass-register root cue in template selection.
  /// @details Applied only when a bass chromagram is available — either
  /// supplied through the four-argument constructor or computed by the audio
  /// constructor when @ref use_bass_chroma is set. Set to 0 to select purely on
  /// the harmonic chroma. The term biases *which* template is selected; the
  /// reported @ref Chord::confidence stays the selected template's plain chroma
  /// correlation, so the threshold keeps comparing like with like.
  float bass_root_weight = chord_constants::kBassRootWeight;
  /// @brief Compute a low-register chromagram in the audio constructor.
  /// @details Costs one extra bass-band CQT. The constructor also computes one
  /// when @ref detect_inversions is set, and the two share it.
  bool use_bass_chroma = true;
  /// @brief Recording tuning offset in fractions of a semitone, in [-0.5, 0.5); 0 is concert A440.
  /// @details Unset measures it from the audio (@ref measure_tuning); tuning() reports the value
  /// used. Read only by the audio constructor, which builds its own chromagrams; a supplied
  /// chromagram already carries its tuning.
  std::optional<float> tuning;
};

/// @brief Domain of ChordConfig::hop_length: the chord chroma runs at
///        @ref chord_constants::kChordChromaHopMultiplier times it, which has to stay a constant-Q
///        hop.
inline constexpr util::check::NumericDomain kChordHopLengthDomain =
    util::check::integer_domain(1, kMaxCqtHopLength / chord_constants::kChordChromaHopMultiplier);
/// @brief Domain of ChordConfig::hmm_beam_width.
inline constexpr util::check::NumericDomain kChordBeamWidthDomain =
    util::check::integer_domain_of<int>(0);

/// @brief Refuses a ChordConfig outside the argument domain every public surface shares.
/// @throws SonareException(InvalidParameter) unless min_duration is finite and at least 0,
///         smoothing_window is finite and at least 0 (one hop or less, 0 included, smooths
///         nothing), threshold is finite in [0, 1], n_fft is in @ref kStftNFftDomain and even,
///         hop_length is in
///         @ref kChordHopLengthDomain, and
///         hmm_beam_width is at least 0.
inline void validate_chord_config(const ChordConfig& config) {
  util::check::at_least(config.min_duration, 0.0, "min_duration");
  util::check::at_least(config.smoothing_window, 0.0, "smoothing_window");
  util::check::in_range(config.threshold, 0.0, 1.0, "threshold");
  util::check::even_within(config.n_fft, kStftNFftDomain, "n_fft");
  util::check::integer_within<int>(config.hop_length, kChordHopLengthDomain, "hop_length");
  util::check::integer_within<int>(config.hmm_beam_width, kChordBeamWidthDomain, "hmm_beam_width");
}

/// @brief Chord analyzer for detecting chords from audio.
/// @details Analyzes chroma features to detect chord progressions.
class ChordAnalyzer {
 public:
  /// @brief Constructs chord analyzer from audio.
  /// @param audio Input audio
  /// @param config Chord configuration
  explicit ChordAnalyzer(const Audio& audio, const ChordConfig& config = ChordConfig());

  /// @brief Constructs chord analyzer from pre-computed chroma.
  /// @param chroma Chromagram
  /// @param config Chord configuration
  ChordAnalyzer(const Chroma& chroma, const ChordConfig& config = ChordConfig());

  /// @brief Constructs chord analyzer with beat synchronization.
  /// @param chroma Chromagram
  /// @param beat_times Beat times in seconds
  /// @param config Chord configuration
  ChordAnalyzer(const Chroma& chroma, const std::vector<float>& beat_times,
                const ChordConfig& config = ChordConfig());

  /// @brief Constructs chord analyzer with beat synchronization and a dedicated
  /// bass chromagram for inversion detection.
  /// @param chroma Chromagram used for chord-quality matching
  /// @param beat_times Beat times in seconds
  /// @param bass_chroma Low-register chromagram used to estimate the bass pitch
  ///   class when @c config.detect_inversions is enabled. Pass an empty Chroma to
  ///   fall back to @p chroma.
  /// @param signal_duration Length in seconds of the signal the chromagrams were computed from;
  ///   the last chord ends there rather than at the frame grid's overhang past it.
  /// @param config Chord configuration
  ChordAnalyzer(const Chroma& chroma, const std::vector<float>& beat_times,
                const Chroma& bass_chroma, float signal_duration,
                const ChordConfig& config = ChordConfig());

  /// @brief Returns detected chords with timing.
  const std::vector<Chord>& chords() const { return chords_; }

  /// @brief Returns the tuning the audio constructor used, in fractions of a semitone.
  /// @details The configured value, or the measured one when the audio constructor was given
  ///          none; for a chromagram constructor, which does not apply it, the configured one
  ///          with unset read as 0.
  float tuning() const { return config_.tuning.value_or(0.0f); }

  /// @brief Returns number of detected chords.
  size_t count() const { return chords_.size(); }

  /// @brief Returns chord progression as string (e.g., "C - G - Am - F").
  std::string progression_pattern() const;

  /// @brief Returns functional analysis with Roman numerals.
  /// @param key The key for analysis
  /// @return Vector of Roman numeral strings (e.g., "I", "V", "vi", "IV")
  std::vector<std::string> functional_analysis(PitchClass key_root, Mode mode = Mode::Major) const;

  /// @brief Roman numeral of one chord relative to a key (e.g. "V7", "bVII", "vi").
  /// @return "N.C." for an Unknown chord.
  static std::string chord_to_roman_numeral(const Chord& chord, PitchClass key_root, Mode mode);

  /// @brief Harmonic function of one chord relative to a key.
  /// @details Classifies the root's scale degree: "tonic" (I, iii, vi; i, bIII), "subdominant"
  ///          (ii, IV; ii, iv, bVI) or "dominant" (V, vii; v, bVII). A root outside the key's
  ///          scale is "chromatic" and an Unknown chord is "none". Every mode other than Minor
  ///          reads the major scale, as @ref chord_to_roman_numeral does.
  static std::string chord_function(const Chord& chord, PitchClass key_root, Mode mode);

  /// @brief Returns chord at a specific time.
  /// @param time Time in seconds
  /// @return Chord at the given time (empty chord if none)
  Chord chord_at(float time) const;

  /// @brief Returns the most common chord.
  Chord most_common_chord() const;

  /// @brief Returns frame-level chord sequence.
  /// @return Vector of chord-template indices for each frame; @c -1 denotes
  ///   N.C. (the final selected template correlation was below @c threshold).
  ///   Empty when the chords were detected beat-synchronised.
  const std::vector<int>& frame_chords() const { return frame_chords_; }

  /// @brief Returns the chord templates used.
  const std::vector<ChordTemplate>& templates() const { return templates_; }

 private:
  /// @brief Result from chord matching.
  struct ChordMatch {
    int index;         ///< Template index
    float confidence;  ///< Correlation score
  };

  /// @brief Selects the template set for the validated configuration.
  void init_templates();
  void analyze_chords();
  void analyze_chords_beat_sync(const std::vector<float>& beat_times);
  void merge_short_segments();
  ChordMatch find_best_chord_with_confidence(const float* chroma,
                                             const std::array<float, 12>* bass = nullptr) const;
  ChordHmmObservation chord_observation(const float* chroma,
                                        const std::array<float, 12>* bass = nullptr) const;

  /// @brief Mean bass-chromagram energy over a span of @c chroma_ frame indices.
  /// @param start_frame First frame, in @c chroma_'s frame space
  /// @param end_frame One past the last frame, in @c chroma_'s frame space
  /// @param out Receives the mean bass chroma
  /// @return @c false when no bass chromagram is available or the span is empty,
  ///         in which case @p out is left untouched.
  bool bass_energy(int start_frame, int end_frame, std::array<float, 12>& out) const;

  /// @brief Salience of @p root in a bass chroma vector, in [-1, 1].
  /// @details 1 when the root is the strongest bass pitch class, 0 for a flat
  /// bass that names no root, negative when the root is weaker than average.
  float bass_root_salience(const std::array<float, 12>& bass, PitchClass root) const;

  /// @brief Selection score for one template: chroma correlation plus the bass cue.
  float template_score(const ChordTemplate& chord_template, const float* chroma,
                       const std::array<float, 12>* bass) const;
  /// @param beat_path Selects @ref chord_constants::kBeatChordEmissionWeight over the default.
  ChordHmmConfig hmm_config(bool beat_path) const;
  PitchClass estimate_bass_pitch_class(int start_frame, int end_frame,
                                       const ChordTemplate& chord) const;

  std::vector<Chord> chords_;
  std::vector<int> frame_chords_;
  std::vector<ChordTemplate> templates_;
  Chroma chroma_;
  Chroma bass_chroma_;
  ChordConfig config_;
  /// Input signal length in seconds; 0 when built from a chromagram alone (the frame grid's end
  /// then).
  float signal_duration_ = 0.0f;
  /// Analysis end in seconds: the signal's, never the centered frame grid's overhang past it.
  float analysis_end() const;
};

/// @brief Quick chord detection function.
/// @param audio Input audio
/// @param config Chord configuration
/// @return Vector of detected chords
std::vector<Chord> detect_chords(const Audio& audio, const ChordConfig& config = ChordConfig());

}  // namespace sonare
