#pragma once

/// @file chain.h
/// @brief High-level mastering chain composition (multi-module ordered processing).

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mastering/api/named_processor.h"
#include "mastering/dynamics/compressor.h"
#include "mastering/dynamics/deesser.h"
#include "mastering/dynamics/transient_shaper.h"
#include "mastering/maximizer/true_peak_limiter.h"
#include "mastering/multiband/multiband_compressor.h"
#include "mastering/repair/declick.h"
#include "mastering/repair/declip.h"
#include "mastering/repair/decrackle.h"
#include "mastering/repair/dehum.h"
#include "mastering/repair/denoise_classical.h"
#include "mastering/repair/dereverb_classical.h"
#include "mastering/saturation/exciter.h"
#include "mastering/saturation/tape.h"
#include "mastering/spectral/air_band.h"
#include "mastering/stereo/imager.h"
#include "mastering/stereo/mono_maker.h"
#include "streaming/realtime_limits.h"
#include "util/constants.h"
#include "util/db.h"
#include "util/exception.h"
#include "util/parameter_checks.h"

namespace sonare::mastering::api {

// ---------------------------------------------------------------------------
// Per-module sub-configurations
// Each carries an `enabled` flag; when false the module is skipped.
// ---------------------------------------------------------------------------

struct DeclickStage {
  bool enabled = false;
  mastering::repair::DeclickConfig config{};
};

struct DeclipStage {
  bool enabled = false;
  mastering::repair::DeclipConfig config{};
};

struct DecrackleStage {
  bool enabled = false;
  mastering::repair::DecrackleConfig config{};
};

struct DehumStage {
  bool enabled = false;
  mastering::repair::DehumConfig config{};
};

struct DereverbStage {
  bool enabled = false;
  mastering::repair::DereverbClassicalConfig config{};
};

struct DenoiseStage {
  bool enabled = false;
  mastering::repair::DenoiseClassicalConfig config{};
};

struct RepairChainConfig {
  DeclickStage declick{};
  DeclipStage declip{};
  DecrackleStage decrackle{};
  DehumStage dehum{};
  DereverbStage dereverb{};
  DenoiseStage denoise{};
};

struct TiltStage {
  bool enabled = false;
  float tilt_db = 0.0f;
  float pivot_hz = 1000.0f;
};

struct EqChainConfig {
  TiltStage tilt{};
};

struct CompressorStage {
  bool enabled = false;
  mastering::dynamics::CompressorConfig config{};
};

struct DeEsserStage {
  bool enabled = false;
  mastering::dynamics::DeEsserConfig config{};
};

struct TransientShaperStage {
  bool enabled = false;
  mastering::dynamics::TransientShaperConfig config{};
};

struct MultibandCompStage {
  bool enabled = false;
  mastering::multiband::MultibandCompressorConfig config{};
};

struct DynamicsChainConfig {
  DeEsserStage deesser{};
  TransientShaperStage transient_shaper{};
  CompressorStage compressor{};
  MultibandCompStage multiband_comp{};
};

struct TapeStage {
  bool enabled = false;
  mastering::saturation::TapeConfig config{};
};

struct ExciterStage {
  bool enabled = false;
  mastering::saturation::ExciterConfig config{};
};

struct SaturationChainConfig {
  TapeStage tape{};
  ExciterStage exciter{};
};

struct AirBandStage {
  bool enabled = false;
  mastering::spectral::AirBandConfig config{};
};

struct SpectralChainConfig {
  AirBandStage air_band{};
};

struct ImagerStage {
  bool enabled = false;
  mastering::stereo::ImagerConfig config{};
};

struct MonoMakerStage {
  bool enabled = false;
  mastering::stereo::MonoMakerConfig config{};
};

struct StereoChainConfig {
  ImagerStage imager{};
  MonoMakerStage mono_maker{};
};

struct TruePeakLimiterStage {
  bool enabled = false;
  mastering::maximizer::TruePeakLimiterConfig config{};
};

struct MaximizerChainConfig {
  TruePeakLimiterStage true_peak_limiter{};
};

struct LoudnessStage {
  bool enabled = false;
  float target_lufs = -14.0f;
  float ceiling_dbtp = -1.0f;
  int true_peak_oversample = 4;
  /// Post true-peak limiter release in ms; finite and greater than 0.
  float release_ms = mastering::maximizer::kDefaultLoudnessReleaseMs;
  bool apply_gain_at_input_rate = false;
  /// @brief How deep (dB, >= 0) the stage may drive its post-gain true-peak
  ///        limiter to reach @ref target_lufs.
  /// @details The static normalization gain may exceed the peak headroom toward
  ///          @ref ceiling_dbtp by this much. 0 restores a strict headroom clamp,
  ///          under which a peak-normalized input (headroom ~0 dB) keeps its
  ///          input loudness no matter what target is asked for. The ceiling
  ///          itself is never exceeded: the limiter enforces it after the gain.
  float max_limiter_gain_reduction_db =
      mastering::maximizer::kDefaultLoudnessMaxLimiterGainReductionDb;
};

/// @brief Full chain configuration.
/// Modules execute in the fixed order: repair → eq → dynamics → saturation →
/// spectral → stereo (stereo path only) → maximizer → loudness.
struct MasteringChainConfig {
  RepairChainConfig repair{};
  EqChainConfig eq{};
  DynamicsChainConfig dynamics{};
  SaturationChainConfig saturation{};
  SpectralChainConfig spectral{};
  StereoChainConfig stereo{};
  MaximizerChainConfig maximizer{};
  LoudnessStage loudness{};
};

/// @brief Validates cross-stage invariants before any audio stage executes.
/// @details Covers every configuration a later stage would reject at process
///          time using only rate-independent information. The rate-dependent
///          half is @ref validate_chain_config_for_rate, which the chain runs
///          before its first stage.
void validate_mastering_chain_config(const MasteringChainConfig& config);

/// @brief Rate-dependent half of @ref validate_mastering_chain_config.
/// @details Constructing a chain does not fix a sample rate, so the constraints
///          that are expressed against Nyquist can only be checked once the
///          rate is known. Run before the first stage so a configuration that
///          would throw mid-render is rejected while the audio is untouched.
/// @throws SonareException (InvalidParameter) naming the offending stage.
void validate_chain_config_for_rate(const MasteringChainConfig& config, int sample_rate);

/// @brief Rate-dependent validation for a prepared (possibly fractional) rate.
/// @details The streaming chain accepts a double sample rate so hosts can keep
///          the exact rate supplied by their device. Keep that value intact
///          when validating Nyquist-dependent parameters; converting it to an
///          integer can reject a configuration that the prepared stages accept.
/// @throws SonareException (InvalidParameter) if @p sample_rate is not finite,
///         not positive, or the configuration is outside its Nyquist bounds.
void validate_chain_config_for_rate(const MasteringChainConfig& config, double sample_rate);

/// Most bands the chain's multiband stage carries. The multiband insert's own limit is lower
/// (nine bands); the two are different processors and keep different limits.
inline constexpr std::size_t kMaxMultibandBands = 64u;
/// Fewest bands the chain's multiband stage carries; one band is the compressor stage.
inline constexpr std::size_t kMinMultibandBands = 2u;
/// Largest crossover FIR kernel the chain's multiband stage carries: the crossover's own bound.
using multiband::kMaxFirKernelSize;

/// @brief Structural check of the chain's multiband stage: band count against the cutoff
///        count, @ref kMinMultibandBands and @ref kMaxMultibandBands, ascending positive
///        cutoffs, slope / mode / FIR kernel ranges, and each band's finite in-range fields.
/// @details The one validator the flat parameters, the JSON reader and the JSON writer
///          share, run whether or not the stage is enabled. Its messages carry no stage
///          path, so every caller reports the same text.
/// @throws SonareException (InvalidParameter) naming the violated rule.
void validate_chain_multiband_config(const mastering::multiband::MultibandCompressorConfig& config);

// ---------------------------------------------------------------------------
// Chain results
// ---------------------------------------------------------------------------
// MonoChainResult / StereoChainResult inherit both the common audio-output
// fields (`samples` / `left+right`, `sample_rate`, LUFS, applied gain,
// latency) via @ref MonoAudioResult / @ref StereoAudioResult and the
// chain-specific measurement fields (`output_true_peak_dbtp`, `output_loudness_range_lu`,
// `stages`, `stage_gain_reductions`) via @ref ChainMetrics, so callers can
// access them flat on the result without going through a nested struct.
//
// @ref StageGainReduction and @ref ChainMetrics are declared in
// @ref result_types.h.
//
// @ref MonoAudioResult::non_finite_substitution_count here: only the
// true-peak limiters replace anything, so with the maximizer's limiter and
// the loudness stage both disabled a zero means no stage was able to replace
// anything rather than that nothing needed replacing.

struct MonoChainResult : public MonoAudioResult, public ChainMetrics {};

struct StereoChainResult : public StereoAudioResult, public ChainMetrics {};

// ---------------------------------------------------------------------------
// MasteringChain
// One-shot composition of a mastering chain. Construct once per configuration
// and call process_mono / process_stereo per audio buffer.
// ---------------------------------------------------------------------------

class MasteringChain {
 public:
  /// @brief Block size a streaming chain is prepared with when a caller names none.
  static constexpr int kDefaultMaxBlock = 128;
  /// @brief Progress callback. `stage` is the stage identifier just completed
  /// (e.g. "dynamics.compressor").
  ///
  /// `progress` is the fraction of the ENABLED DSP STAGES that have run, not of
  /// the call's wall time: it is `completed / enabled` and therefore reaches 1.0
  /// as the last enabled stage returns. The input measurement that precedes the
  /// first stage and the output measurement, spectrum and band-delta that follow
  /// the last one are not stages and report no progress, so a host driving a
  /// progress bar from this value sees it sit at 1.0 for the length of one
  /// loudness-plus-spectrum pass over the track before the call returns. A
  /// config with no enabled stage reports 1.0 with the stage name "complete" and
  /// nothing else.
  using ProgressCallback = std::function<void(float progress, const char* stage)>;
  /// @brief Cooperative cancellation callback for offline processing.
  using CancelCallback = std::function<bool()>;

  explicit MasteringChain(MasteringChainConfig config);

  /// @brief Set callback invoked after each enabled stage completes.
  void set_progress_callback(ProgressCallback callback);

  /// @brief Set callback checked after each completed stage by cancellable calls.
  void set_cancel_callback(CancelCallback should_cancel);

  /// @brief Process mono audio through the configured chain.
  MonoChainResult process_mono(const float* samples, std::size_t length, int sample_rate);

  /// @brief Process stereo audio through the configured chain.
  StereoChainResult process_stereo(const float* left, const float* right, std::size_t length,
                                   int sample_rate);

  /// @brief Process mono audio and return no result when cooperatively cancelled.
  std::optional<MonoChainResult> process_mono_cancellable(const float* samples, std::size_t length,
                                                          int sample_rate);

  /// @brief Process stereo audio and return no result when cooperatively cancelled.
  std::optional<StereoChainResult> process_stereo_cancellable(const float* left, const float* right,
                                                              std::size_t length, int sample_rate);

  /// @brief Returns the active configuration.
  const MasteringChainConfig& config() const noexcept { return config_; }

 private:
  std::optional<MonoChainResult> process_mono_impl(const float* samples, std::size_t length,
                                                   int sample_rate, bool check_cancel);
  std::optional<StereoChainResult> process_stereo_impl(const float* left, const float* right,
                                                       std::size_t length, int sample_rate,
                                                       bool check_cancel);

  MasteringChainConfig config_;
  ProgressCallback progress_callback_;
  CancelCallback cancel_callback_;
};

// ---------------------------------------------------------------------------
// StreamingMasteringChain
// Block-by-block streaming variant of MasteringChain. Maintains processor
// state across process_block() calls. Supports only ProcessorBase-based
// stages: repair.denoise, eq.tilt, dynamics.deesser, dynamics.transientShaper,
// dynamics.compressor, dynamics.multibandComp, saturation.tape,
// saturation.exciter, spectral.airBand, stereo.imager (stereo only),
// stereo.monoMaker (stereo only), maximizer.truePeakLimiter, loudness.
// The constructor throws InvalidParameter if the config enables any of the five
// whole-signal repair stages (repair.declick, repair.declip, repair.decrackle,
// repair.dehum, repair.dereverb). loudness runs as loudness.optimize with the static gain
// StreamingMasteringChainOptions supplies, or none when it is NaN (the default).
// repair.denoise runs here, but only with a noise estimator that is recursive in
// time. A config parsed with parse_streaming_chain_config_params() defaults to spp;
// quantile, which ranks every frame of the whole signal by energy, is refused by
// name; mcra, imcra and spp are accepted. The two minimum-tracking
// estimators seed their floor from the first frame they see and hold it for the
// half second their minimum window spans, so a stream opened mid-programme is
// over-suppressed until it turns over; spp tracks no minimum and is unaffected.
// Prefer spp beyond that opening: mcra and imcra over-report the floor for as
// long as the programme stays intermittent, and on a gated tone they leave the
// result below the untreated input.
// This list is pinned against prepare() and the constructor by
// "StreamingMasteringChain supported and rejected stages match the
// implementation" in tests/mastering/chain_test.cpp, which derives both sets by
// probing every stage the config surface exposes.
// ---------------------------------------------------------------------------

/// @brief Optional construction parameters for StreamingMasteringChain.
///
/// The streaming chain cannot measure whole-signal integrated LUFS, so the
/// loudness stage (which every built-in preset enables) normally cannot run in
/// a realtime preview. To let a preset's streaming preview match its offline
/// render, the caller precomputes the loudness normalization gain offline and
/// supplies it here; @ref streaming_loudness_gain_mono produces it, measured at
/// the loudness stage's input (after every earlier stage) like the offline
/// chain, not on the source. When
/// provided and `config.loudness.enabled` is set, the chain applies that fixed
/// gain per block before the loudness stage's true-peak limiter; without one the stage applies
/// no gain and its limiter still runs. The true-peak ceiling is still enforced live by the loudness
/// stage's own true-peak limiter, built at `prepare()` from
/// `loudness.ceiling_dbtp` / `true_peak_oversample` / `release_ms`; the
/// standalone `maximizer.truePeakLimiter` stage stays off, since limiting on
/// both sides of the loudness gain pumps transients for no ceiling benefit.
struct StreamingMasteringChainOptions {
  /// Precomputed static loudness gain in dB (@ref StreamingLoudnessGain::loudness_static_gain_db).
  /// NaN (the default) is the not-measured gain of a stage input with no measurable loudness:
  /// the stage applies no gain and its limiter still runs, as in the offline chain. An infinite
  /// value is refused.
  float loudness_static_gain_db = std::numeric_limits<float>::quiet_NaN();

  /// True peak (dBTP) of the loudness stage's input, measured offline with the
  /// static gain (@ref StreamingLoudnessGain::true_peak_db). When finite, the static gain is
  /// clamped to
  /// `(loudness.ceiling_dbtp - loudness_static_gain_peak_dbtp) +
  /// max(loudness.max_limiter_gain_reduction_db, 0)` so the streaming preview
  /// does not drive the loudness limiter harder than the offline chain (which
  /// applies the same clamp via `bound_loudness_gain_db`).
  /// NaN (the default) applies the static gain verbatim.
  float loudness_static_gain_peak_dbtp = std::numeric_limits<float>::quiet_NaN();
};

/// @brief What StreamingMasteringChain::prepare accepts as a channel count: mono or stereo.
inline constexpr util::check::NumericDomain kStreamingChainChannelCountDomain =
    util::check::integer_domain(1, 2);

/// Validates the streaming stages before a chain object is allocated.
void validate_streaming_chain_config(const MasteringChainConfig& config);

/// Resolves the linear gain for a streaming chain and validates its gain options.
float streaming_chain_static_gain(const MasteringChainConfig& config,
                                  const StreamingMasteringChainOptions& options);

class StreamingMasteringChain {
 public:
  /// @brief Construct with a configuration and streaming options. When the
  /// configuration enables loudness, the chain applies @p options.loudness_static_gain_db per
  /// block, or no gain when it is NaN, the default (see @ref StreamingMasteringChainOptions).
  /// Throws SonareException if the configuration enables a non-streaming repair stage.
  explicit StreamingMasteringChain(MasteringChainConfig config,
                                   StreamingMasteringChainOptions options = {});
  ~StreamingMasteringChain();

  StreamingMasteringChain(const StreamingMasteringChain&) = delete;
  StreamingMasteringChain& operator=(const StreamingMasteringChain&) = delete;
  StreamingMasteringChain(StreamingMasteringChain&&) noexcept;
  StreamingMasteringChain& operator=(StreamingMasteringChain&&) noexcept;

  /// @brief Initialize processors for the given sample rate and max block size.
  /// Must be called before process_block(). @p num_channels must be 1 or 2 and
  /// determines whether stereo-only stages (stereo.imager, stereo.monoMaker)
  /// participate (they are skipped for mono).
  /// @throws SonareException (InvalidParameter) for a @p sample_rate that is not an integer
  ///         in [kMinAudioSampleRate, kMaxAudioSampleRate], a @p max_block_size outside
  ///         [1, kMaxRealtimeBlockSize], or a @p num_channels other than 1 or 2.
  void prepare(double sample_rate, int max_block_size, int num_channels);

  /// @brief Process one block in place. @p num_channels must match the value
  /// passed to prepare(). @p num_samples must be <= max_block_size from prepare().
  void process_block(float* const* channels, int num_channels, int num_samples);

  /// @brief Emit delayed audio and finite processor tails after the final input
  /// block.
  /// @return Number of samples written to each channel; call repeatedly until
  ///         this returns zero. @p max_samples must be <= max_block_size passed
  ///         to prepare(). A zero-capacity call returns zero even when a stage
  ///         has an unbounded tail.
  /// @details Output includes the chain's reported latency at its start. Hosts
  /// that need time-aligned audio should concatenate normal output and flush
  /// output, then discard @ref latency_samples leading samples. A nonempty call
  /// throws when any enabled stage has an unbounded tail; to generate a chosen
  /// finite duration in that case, pass a bounded number of silent blocks to
  /// @ref process_block.
  /// @throws SonareException (NotSupported) when a stage reports an unbounded
  ///         tail and @p max_samples is nonzero.
  int flush(float* const* channels, int num_channels, int max_samples);

  /// @brief Reset all processor state without rebuilding.
  void reset();

  /// @brief Change one realtime-safe parameter of an enabled, prepared stage.
  /// @details @p full_key uses the chain's dot notation, for example
  /// `maximizer.truePeakLimiter.ceilingDbtp`. Calls must be serialized with
  /// processing, flushing, reset and prepare, at a block boundary. Existing
  /// DSP instances and audio history are retained. Structural, disabled-stage,
  /// unknown, non-realtime-safe, non-finite and non-representable parameters
  /// are rejected before the live processor is changed.
  /// @throws SonareException(InvalidState) when the chain has not been prepared.
  /// @throws SonareException(InvalidParameter) for an unsupported key or value.
  void set_parameter(const std::string& key, double value);

  /// @brief Total reported latency in samples across all active processors.
  int latency_samples() const noexcept;
  /// @brief Largest block process() and flush() accept; 0 before prepare().
  int max_block_size() const noexcept { return max_block_size_; }

  /// @brief Returns the active configuration.
  const MasteringChainConfig& config() const noexcept { return config_; }

  /// @brief Returns the ordered stage names that will run (e.g. "eq.tilt").
  /// Populated after prepare().
  const std::vector<std::string>& stage_names() const noexcept { return stage_names_; }

  /// @brief Samples a stage replaced with a finite in-domain one, keeping the
  ///        output finite and in range.
  /// @details A non-finite sample supplied by the caller is rejected before any
  ///          stage runs, so a replacement is always of a value a stage itself
  ///          produced.
  ///
  ///          Only the true-peak limiters replace anything, so with the
  ///          maximizer's limiter and the loudness stage both disabled a zero
  ///          here means no stage was able to replace anything rather than that
  ///          nothing needed replacing.
  ///
  ///          Cumulative over every block since prepare(), which rebuilds the
  ///          stages and so clears it; the stages persist across blocks.
  std::uint32_t non_finite_substitution_count() const noexcept;

  /// @brief Processing calls in which a stage discarded its own recursive state
  ///        because a non-finite value had reached it.
  /// @details The companion to @ref non_finite_substitution_count, and not the
  ///          same measurement: that one counts SAMPLES a stage replaced and so
  ///          sums across stages, while a discard is a whole stage returning to
  ///          its post-reset value and is counted once per call however many
  ///          stages did it. A stage may run more than once per call, which is
  ///          why the number is a delta over the call and never a sum.
  ///
  ///          Non-finite input is rejected before any stage runs, so what a
  ///          stage discards is always state it produced itself -- a finite
  ///          sample large enough to overflow inside a filter, most often.
  ///          Unlike the substitution count every stage can contribute, so a
  ///          zero here means no stage discarded rather than that none could.
  ///
  ///          Both process_block() and flush() count, since a flush drives the
  ///          same stages. Cumulative since prepare(), which clears it, so the
  ///          two counters on one handle share an epoch. reset() returns the
  ///          stages' audio state but neither count: the numbers describe what
  ///          has happened, which resetting does not undo.
  std::size_t non_finite_discard_count() const noexcept;

 private:
  friend void seed_non_finite_discards(StreamingMasteringChain&, std::size_t) noexcept;
  void process_prevalidated(float* const* channels, int num_channels, int num_samples);
  int tail_samples() const noexcept;

  struct Impl;
  std::unique_ptr<Impl> impl_;
  MasteringChainConfig config_;
  std::vector<std::string> stage_names_;
  int prepared_channels_ = 0;
  int max_block_size_ = 0;
  int flush_samples_remaining_ = 0;
  bool flush_started_ = false;
  // Precomputed loudness normalization gain (linear). 1.0 when the loudness
  // stage is disabled or no static gain was supplied. Applied per block before
  // the true-peak limiter so a preset's streaming preview can match its
  // offline-rendered loudness without measuring whole-signal LUFS live.
  float loudness_static_gain_linear_ = 1.0f;
};

// ---------------------------------------------------------------------------
// Streaming loudness gain
// ---------------------------------------------------------------------------

/// @brief The two numbers a StreamingMasteringChain needs for its loudness
///        stage, plus the integrated loudness behind the gain.
/// @details Measured at the loudness stage's input, i.e. on the signal after
///          every earlier enabled stage, which is where the offline chain
///          measures. Pass @ref loudness_static_gain_db and @ref true_peak_db as
///          StreamingMasteringChainOptions::loudness_static_gain_db and
///          loudness_static_gain_peak_dbtp.
struct StreamingLoudnessGain {
  /// Static gain (dB) the offline loudness stage would apply, ceiling-headroom
  /// bound included; NaN (not measured) when the stage input is silent or below the absolute
  /// gate, which the streaming chain reads as "apply no gain", as the offline chain does.
  float loudness_static_gain_db = ::sonare::kNotMeasured;
  /// True peak (dBTP) of the stage input, at `loudness.true_peak_oversample`.
  /// -inf for digital silence; NaN until measured.
  float true_peak_db = ::sonare::kNotMeasured;
  /// Integrated loudness (LUFS) of the stage input; -inf below the absolute gate.
  float integrated_lufs = -std::numeric_limits<float>::infinity();
};

/// @brief Computes the streaming loudness gain for mono audio.
/// @details Renders the offline chain with its loudness stage switched off,
///          then solves the loudness stage's gain on that output with the
///          stage's own target, ceiling and limiter-depth settings, so the
///          result equals the gain MasteringChain::process_mono applies. The
///          gain is computed from `config.loudness` whether or not the stage is
///          enabled. Throws like MasteringChain on an invalid configuration or
///          input.
StreamingLoudnessGain streaming_loudness_gain_mono(const MasteringChainConfig& config,
                                                   const float* samples, std::size_t length,
                                                   int sample_rate);

/// @brief Stereo counterpart of @ref streaming_loudness_gain_mono, measuring
///        with BS.1770 channel summing and the larger of the two channel peaks.
StreamingLoudnessGain streaming_loudness_gain_stereo(const MasteringChainConfig& config,
                                                     const float* left, const float* right,
                                                     std::size_t length, int sample_rate);

// ---------------------------------------------------------------------------
// Flat-params config bridge (used by C / Python / Node bindings).
// Param keys use dot notation matching the JS object schema:
//   "repair.declick.enabled"       (0 = off, non-zero = on)
//   "repair.declick.threshold"
//   "repair.dereverb.enabled"
//   "repair.dereverb.threshold"
//   "repair.denoise.enabled"
//   "repair.denoise.nFft"          (int)
//   "eq.tilt.tiltDb"               (float)
//   "dynamics.deesser.enabled"
//   "dynamics.deesser.frequencyHz"
//   "dynamics.transientShaper.enabled"
//   "dynamics.transientShaper.attackGainDb"
//   "dynamics.compressor.thresholdDb"
//   "dynamics.multibandComp.enabled"
//   "dynamics.multibandComp.cutoff<i>Hz"          (edits one cutoff in place)
//   "dynamics.multibandComp.crossover.cutoffsHz.<i>" (replaces the list; bands = n + 1)
//   "dynamics.multibandComp.bands.<i>.<field>"    (field of dynamics.compressor)
//   "dynamics.multibandComp.crossover.{slope,mode,firKernelSize}"
//   "saturation.tape.driveDb"
//   "saturation.exciter.amount"
//   "spectral.airBand.amount"
//   "stereo.imager.width"          (stereo path only)
//   "stereo.monoMaker.amount"      (stereo path only)
//   "maximizer.truePeakLimiter.ceilingDbtp"
//   "loudness.enabled"             (0 = off; setting any loudness.* field also enables it)
//   "loudness.targetLufs"
//   "loudness.ceilingDbtp"
//   "loudness.truePeakOversample"
// Setting any field under a module also implicitly enables that module unless
// "<module>.enabled" is explicitly set to 0. The color stages (tape and
// exciter) are the exception when applying overrides: a parameter-only
// override preserves a preset's existing enabled state, and only an explicit
// `enabled` override changes it. Unknown keys throw
// SonareException(InvalidParameter).
// Multiband keys are applied in two phases so key order never matters: a
// `crossover.cutoffsHz.<i>` set (indices exactly 0..n-1, never beside a scalar
// cutoff spelling) first replaces the cutoff list and resizes the bands to
// n + 1, keeping existing bands by index and starting new ones from
// CompressorConfig{}; every other key then applies in order. Two different
// spellings of one multiband field in one call are refused.
// ---------------------------------------------------------------------------

/// @brief The internal spelling of a flat chain key.
/// @details `bands.<i>.<field>` becomes `band<i>.<field>`; every other current key is returned
///          as given. A retired spelling (`repair.nFft`, `eq.tiltDb`, a bare `slope`,
///          `band<i>.<field>`, `lowCutoffHz`, the low/mid/high shorthand, ...) is refused as an
///          unknown key with the accepted-key list appended. Whether the result names a field
///          is decided where it is applied.
/// @param storage Holds a rewritten key; the return refers to it or to @p key.
/// @throws SonareException (InvalidParameter) for a retired spelling.
const std::string& canonical_chain_param_key(const std::string& key, std::string* storage);

/// @brief Reads one field of the multiband stage named by a canonical key.
/// @return The value, or @c std::nullopt when @p canonical_key names no multiband field
///         or indexes past the stage's cutoff or band list.
std::optional<double> multiband_parameter_value(const MultibandCompStage& stage,
                                                const std::string& canonical_key);

MasteringChainConfig parse_chain_config_params(const Param* params, std::size_t count);

/// @brief parse_chain_config_params() for a config that will run in a StreamingMasteringChain
///        (or have its streaming loudness gain measured).
/// @details Starts from the defaults a stream can run: `repair.denoise.noiseEstimator` is the
///          causal one the realtime denoise insert defaults to (spp, ordinal 3) instead of the
///          offline quantile estimator, so `repair.denoise.enabled` alone prepares. An
///          explicit `noiseEstimator` still wins, and quantile is still refused by name.
MasteringChainConfig parse_streaming_chain_config_params(const Param* params, std::size_t count);

/// @brief Apply flat-params on top of an existing config (in-place).
/// Same key schema as parse_chain_config_params. Setting any field under a
/// module also implicitly enables that module unless "<module>.enabled" is
/// also set to 0. Parameter-only overrides for the tape and exciter color
/// stages intentionally preserve the existing enabled state; only an explicit
/// `enabled` override changes it. Unknown keys throw
/// SonareException(InvalidParameter), and so does a multiband stage the result
/// leaves structurally invalid (@ref validate_chain_multiband_config); no other
/// stage is validated here.
void apply_chain_config_overrides(MasteringChainConfig& config, const Param* params,
                                  std::size_t count);

/// @brief Serialize a chain configuration as its canonical document.
/// The document is {"version":2,"params":{...}}: flat dotted keys, the multiband stage as the
/// structured object params["dynamics.multibandComp"], and every enum value by name.
std::string chain_config_to_json(const MasteringChainConfig& config);

/// @brief Read one numeric field from the canonical flat chain configuration.
/// @details This control-side helper intentionally does not serialize JSON or
///          apply document-size limits. Streaming automation uses it to detect
///          a repeated value before asking a realtime-safe processor to refresh
///          coefficients. @p key may be any key canonical_chain_param_key
///          accepts, so every multiband band and cutoff is readable.
/// @return The field value, or @c std::nullopt when the key is not a numeric
///         flat field.
std::optional<double> chain_config_parameter_value(const MasteringChainConfig& config,
                                                   const std::string& key);

/// @brief Who wrote a chain document's `params` block, which decides how its refusals read.
/// @details A loaded document is refused under `params` as InvalidFormat. A binding that wraps a
///          caller's parameter object as the block passes the name the caller gave it, so a
///          refusal names that root and stays the caller's argument (InvalidParameter).
struct ChainParamsOrigin {
  std::string_view root;
  ErrorCode code;
};

/// @brief A chain document the caller handed over as a document.
inline constexpr ChainParamsOrigin kChainDocument{"params", ErrorCode::InvalidFormat};

/// @brief A binding's parameter object named @p root, wrapped as the document's `params`.
constexpr ChainParamsOrigin chain_params_argument(std::string_view root) {
  return ChainParamsOrigin{root, ErrorCode::InvalidParameter};
}

/// @brief The chain document whose `params` block is the caller's parameter object
///        @p params_json, for the loaders below with chain_params_argument(@p root).
/// @throws SonareParameterRefusal(InvalidParameter) naming @p root when @p params_json is not
///         one JSON object.
std::string chain_params_document(const std::string& params_json, std::string_view root);

/// @brief Parse a chain configuration document.
/// `version` may be left out and otherwise must be 2. Under `params`, a dotted key and the nested
/// objects and lists spelling the same path are interchangeable.
/// Throws SonareException(InvalidFormat) for malformed JSON, an unsupported version or a missing
/// `params`. Throws a SonareParameterRefusal rooted and coded by @p origin for an unknown or
/// earlier key spelling, a path given twice, a null leaf, an enum given as a number or by an
/// unknown name, a positive declip threshold, or a value outside its domain.
MasteringChainConfig chain_config_from_json(const std::string& json,
                                            const ChainParamsOrigin& origin = kChainDocument);

/// @brief As chain_config_from_json, over the streaming chain's defaults
///        (parse_streaming_chain_config_params).
MasteringChainConfig streaming_chain_config_from_json(
    const std::string& json, const ChainParamsOrigin& origin = kChainDocument);

/// @brief @p base with a chain document's params applied as overrides
///        (apply_chain_config_overrides); refusals as chain_config_from_json.
MasteringChainConfig chain_config_overrides_from_json(
    MasteringChainConfig base, const std::string& json,
    const ChainParamsOrigin& origin = kChainDocument);

/// @brief One leaf of a chain config document's `params` block, in flat spelling.
struct ChainFlatParam {
  std::string key;       ///< Dotted key parse_chain_config_params accepts.
  double value = 0.0;    ///< The number, or 1.0 / 0.0 for a boolean.
  bool is_bool = false;  ///< True when the document wrote a boolean.
};

/// @brief The leaves of a chain config document's `params` block, in flat spelling.
/// @details Nested object members become `.<member>` and array elements `.<index>`, so the
///          structured multiband stage becomes `dynamics.multibandComp.crossover.cutoffsHz.<i>`
///          and `dynamics.multibandComp.bands.<i>.<field>`; an enum name becomes its value. The
///          document is refused as chain_config_from_json refuses it, an undeclared key included,
///          except that out-of-domain values are left to whoever applies the leaves.
/// @throws SonareException (InvalidFormat).
std::vector<ChainFlatParam> chain_config_flat_params(const std::string& chain_config_json);

namespace detail {
/// @brief True when @p key is a flat chain key the catalog's key grammar declares.
bool is_declared_chain_key(std::string_view key);
}  // namespace detail

}  // namespace sonare::mastering::api
