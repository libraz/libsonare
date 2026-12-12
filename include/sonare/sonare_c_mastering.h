#pragma once

#include <stddef.h>
#include <stdint.h>

#include "sonare_c_acoustic.h"
#include "sonare_c_types.h"

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// Mastering
// ============================================================================

/// @brief Settings of the one-shot @ref sonare_mastering_normalize_loudness loudness helper.
/// @details To combine loudness optimization with other processors use
///   @ref sonare_mastering_apply_processor with "maximizer.loudnessOptimize" or the full chain API.
///   Start from @ref sonare_mastering_config_init. The ceiling is held on the true peak read at the
///   configured oversample factor (4x by default); a finer meter can read up to about 0.15 dB
///   higher. Where peak headroom cannot supply the gain the target needs, the helper drives its
///   true-peak limiter up to 12 dB to close the distance and stops there, so peaky or
///   peak-normalized input can finish below the target with @c loudness_target_limited set.
typedef struct {
  uint32_t struct_size;  ///< sizeof of this struct; set by sonare_mastering_config_init.
  float target_lufs;     ///< Target integrated loudness, LUFS; finite. Default -14.
  float ceiling_dbtp;    ///< True-peak ceiling, dBTP; at most 0. Default -1.
  /// True-peak oversample factor, one of 1, 2, 4, 8, 16. Default 4.
  int true_peak_oversample;
  /// Release time of the post true-peak limiter in ms (one time constant, about 63% of the way
  /// at the set time); greater than 0. Default 50. The limiter runs whenever peak headroom alone
  /// cannot reach the target, so this shapes the result on low-headroom input.
  float release_ms;
  /// Non-zero applies the static loudness gain at the input (pre-oversample) rate; 0 (default) off.
  int apply_gain_at_input_rate;
} SonareMasteringConfig;

/// @brief With mastering support enabled, writes the library defaults and @c sizeof(*config)
///        to @p config. Without mastering support, it zeroes the fields and sets @c struct_size.
///        A NULL @p config is ignored.
void sonare_mastering_config_init(SonareMasteringConfig* config);

/// @brief Mono audio and loudness measurements from the one-shot and named-processor entries.
/// @details @c samples is heap-allocated; release the result with
///   @ref sonare_free_mastering_result.
typedef struct {
  float* samples;  ///< Mono output, heap-allocated; release with @ref sonare_free_mastering_result.
  size_t length;   ///< Output length in samples.
  int sample_rate;    ///< Output sample rate in Hz.
  float input_lufs;   ///< Integrated loudness of the input, LUFS.
  float output_lufs;  ///< Integrated loudness achieved on the output, LUFS.
  /// Sum of the static gains the stages applied, in dB; limiter gain reduction is not included.
  float applied_gain_db;
  /// The processor's own latency in samples. The returned audio is already
  /// compensated for it and is time-aligned with the input, so do not trim it.
  int latency_samples;
  /// Non-zero when the true-peak ceiling prevented reaching target_lufs.
  int loudness_target_limited;
  /// Samples a stage replaced with a finite in-domain one, keeping the output
  /// finite and in range. A non-finite sample supplied by the caller is
  /// rejected before any stage runs, so a replacement is always of a value a
  /// stage itself produced.
  ///
  /// Which stages can contribute depends on the call that filled this result,
  /// so what a zero means is stated on each of them rather than here.
  size_t non_finite_substitution_count;
  /// Clipped runs a declip stage left as they were because they are longer than it reconstructs,
  /// summed over the channels. Read only when @c has_declip_unreconstructed_runs is non-zero,
  /// which it is exactly when a declip stage ran.
  size_t declip_unreconstructed_runs;
  int has_declip_unreconstructed_runs;  ///< Non-zero when a declip stage ran.
  /// The count of samples whose value before quantization and dither has |x| > 1.0, summed over
  /// channels; 0 when none clipped. Set by final.bitDepth, final.dither and final.outputChain, and
  /// read only when @c has_quantize_clipped_samples is non-zero, which it is exactly when one of
  /// them quantized (final.dither type none leaves it absent). The chain has no such stage.
  size_t quantize_clipped_samples;
  int has_quantize_clipped_samples;  ///< Non-zero when a quantizing stage ran.
} SonareMasteringResult;

/// @brief One flat key/value processor or chain parameter.
typedef struct {
  const char* key;  ///< Parameter key, NUL-terminated.
  double value;     ///< Parameter value.
} SonareMasteringParam;

/// @brief Stereo audio and loudness measurements returned by the named-processor stereo entry.
/// @details @c left and @c right are heap-allocated; release the result with
///   @ref sonare_free_mastering_stereo_result.
typedef struct {
  float* left;        ///< Left output channel, heap-allocated.
  float* right;       ///< Right output channel, heap-allocated.
  size_t length;      ///< Samples per channel.
  int sample_rate;    ///< Output sample rate in Hz.
  float input_lufs;   ///< Integrated loudness of the input, LUFS.
  float output_lufs;  ///< Integrated loudness achieved on the output, LUFS.
  /// Sum of the static gains the stages applied, in dB; limiter gain reduction is not included.
  float applied_gain_db;
  /// The processor's own latency in samples. The returned audio is already
  /// compensated for it and is time-aligned with the input, so do not trim it.
  int latency_samples;
  /// Non-zero when the true-peak ceiling prevented reaching target_lufs.
  int loudness_target_limited;
  /// See @c SonareMasteringResult::non_finite_substitution_count. Aggregated
  /// over both channels.
  size_t non_finite_substitution_count;
  /// @copydoc SonareMasteringResult::declip_unreconstructed_runs
  size_t declip_unreconstructed_runs;
  int has_declip_unreconstructed_runs;  ///< Non-zero when a declip stage ran.
  /// @copydoc SonareMasteringResult::quantize_clipped_samples
  size_t quantize_clipped_samples;
  int has_quantize_clipped_samples;  ///< Non-zero when a quantizing stage ran.
} SonareMasteringStereoResult;

/// @brief Progress callback type. Called per chain stage completion.
/// @param progress Progress value (0.0 to 1.0).
/// @param stage    Stage identifier C string (e.g. "dynamics.compressor"). Valid
///                 only during the callback invocation; copy if needed later.
/// @param user_data Opaque pointer passed at registration.
typedef void (*SonareMasteringProgressCallback)(float progress, const char* stage, void* user_data);

/// Number of compact logarithmic spectral-energy bins in a mastering report.
#define SONARE_MASTERING_REPORT_BAND_COUNT 32

/// Whole-program loudness values used by @ref SonareMasteringReport.
typedef struct {
  float integrated_lufs;      ///< Integrated loudness, LUFS.
  float max_momentary_lufs;   ///< Highest momentary loudness over the program, LUFS.
  float max_short_term_lufs;  ///< Highest short-term loudness over the program, LUFS.
  float true_peak_dbtp;       ///< True peak, dBTP.
  float loudness_range_lu;    ///< Loudness range, LU.
} SonareMasteringLoudnessSummary;

/// Explanation-oriented before/after measurements for an offline mastering run.
/// @c band_energy_delta_db is after-minus-before, from 20 Hz to Nyquist.
typedef struct {
  SonareMasteringLoudnessSummary before;  ///< Measurements of the input.
  SonareMasteringLoudnessSummary after;   ///< Measurements of the output.
  /// Sum of the static gains the stages applied, in dB; limiter gain reduction is not included.
  float applied_gain_db;
  /// Most negative gain reduction any stage reported, dB; 0 when none ran.
  float max_gain_reduction_db;
  /// Non-zero when the true-peak ceiling prevented reaching the loudness target.
  int loudness_target_limited;
  /// Output-minus-input long-term spectral energy per band, dB.
  float band_energy_delta_db[SONARE_MASTERING_REPORT_BAND_COUNT];
  /// Static gain the loudness stage applied, dB; 0 when the input already sat at the
  /// target. NaN when it was not measured: the stage is disabled, or the input is
  /// too quiet for an integrated loudness (silence is not measured, never 0).
  float loudness_gain_db;
} SonareMasteringReport;

/// @brief Result of running the mastering chain on a mono buffer.
/// @details The audio is latency-compensated, so there is no separate latency field. The audio,
///   the stage identifier strings and the gain-reduction arrays are allocated by libsonare with
///   @c new[]; release the whole result with @ref sonare_free_mastering_chain_result.
typedef struct {
  float* samples;     ///< Mono output, heap-allocated.
  size_t length;      ///< Output length in samples.
  int sample_rate;    ///< Output sample rate in Hz.
  float input_lufs;   ///< Integrated loudness of the input, LUFS.
  float output_lufs;  ///< Integrated loudness achieved on the output, LUFS.
  /// Sum of the static gains the stages applied, in dB; limiter gain reduction is not included.
  float applied_gain_db;
  char** stages;        ///< newline-free stage identifiers, e.g. "dynamics.compressor"
  size_t stages_count;  ///< Number of entries in stages.
  /// ITU-R BS.1770-4 true peak of the output (dBTP). Lets callers verify a
  /// preset ceiling was met without a second oversampled scan.
  ///
  /// The oversample factor follows the peak-limiting stage the chain actually
  /// applied, so it is not fixed: the loudness stage's true-peak oversample
  /// (default 4x) when loudness is enabled, and the maximizer true-peak
  /// limiter's own oversample factor when loudness is disabled but that stage
  /// ran. The two disagree by roughly 0.02 dB between 4x and 8x, so a caller
  /// comparing this against an independently measured peak must use the same
  /// factor the chain used.
  float output_true_peak_dbtp;
  /// EBU Tech 3342 Loudness Range of the output (LU).
  float output_loudness_range_lu;
  /// Non-zero when the requested LUFS gain was reduced to respect the true-peak
  /// ceiling. output_lufs is the achieved value, not the requested target.
  int loudness_target_limited;
  /// Per-stage gain reductions for the dynamics / maximizer stages that report
  /// one (a subset of @c stages). @c stage_gain_reduction_stages holds the stage
  /// identifiers and @c stage_gain_reduction_values the matching dB values
  /// (<= 0), both of length @c stage_gain_reductions_count. Every entry is the
  /// most-negative reduction reported anywhere in the whole render, not an
  /// instantaneous or final-block value -- consistent across every stage that
  /// can appear here (dynamics.deesser, dynamics.compressor,
  /// dynamics.multibandComp, maximizer.truePeakLimiter, loudness.optimize).
  /// Memory is allocated by libsonare and released by
  /// @c sonare_free_mastering_chain_result.
  char** stage_gain_reduction_stages;
  float* stage_gain_reduction_values;  ///< Matching reductions in dB (<= 0), one per identifier.
  size_t stage_gain_reductions_count;  ///< Length of both arrays.
  /// Aggregated before/after measurements for UI and artifact reporting.
  SonareMasteringReport report;
  /// Samples a stage replaced with a finite in-domain one, keeping the output
  /// finite and in range. A non-finite sample supplied by the caller is
  /// rejected before any stage runs, so a replacement is always of a value a
  /// stage itself produced.
  ///
  /// Only the true-peak limiters replace anything, so with the maximizer's
  /// limiter and the loudness stage both disabled a zero here means no stage
  /// was able to replace anything rather than that nothing needed replacing.
  size_t non_finite_substitution_count;
  /// The same value as @c report.loudness_gain_db, kept here beside the other
  /// whole-run fields because the report is also returned on its own.
  float loudness_gain_db;
  /// @copydoc SonareMasteringResult::declip_unreconstructed_runs
  size_t declip_unreconstructed_runs;
  int has_declip_unreconstructed_runs;  ///< Non-zero when a declip stage ran.
} SonareMasteringChainResult;

/// @brief Result of running the mastering chain on a stereo pair.
/// @details Same latency compensation and ownership as @ref SonareMasteringChainResult; release
///   with @ref sonare_free_mastering_chain_stereo_result.
typedef struct {
  float* left;        ///< Left output channel, heap-allocated.
  float* right;       ///< Right output channel, heap-allocated.
  size_t length;      ///< Samples per channel.
  int sample_rate;    ///< Output sample rate in Hz.
  float input_lufs;   ///< Integrated loudness of the input, LUFS.
  float output_lufs;  ///< Integrated loudness achieved on the output, LUFS.
  /// Sum of the static gains the stages applied, in dB; limiter gain reduction is not included.
  float applied_gain_db;
  char** stages;        ///< Stage identifiers, as in the mono result.
  size_t stages_count;  ///< Number of entries in stages.
  /// See @c SonareMasteringChainResult for field semantics. Released by
  /// @c sonare_free_mastering_chain_stereo_result.
  float output_true_peak_dbtp;     ///< True peak of the output, dBTP.
  float output_loudness_range_lu;  ///< Loudness range of the output, LU.
  /// Non-zero when the loudness target was not reached because of the true-peak ceiling.
  int loudness_target_limited;
  char** stage_gain_reduction_stages;  ///< Stage identifiers that reported a gain reduction.
  float* stage_gain_reduction_values;  ///< Matching reductions in dB (<= 0).
  size_t stage_gain_reductions_count;  ///< Length of both arrays.
  SonareMasteringReport report;        ///< Before/after measurements of the whole run.
  /// @copydoc SonareMasteringChainResult::non_finite_substitution_count
  size_t non_finite_substitution_count;
  /// @copydoc SonareMasteringChainResult::loudness_gain_db
  float loudness_gain_db;
  /// @copydoc SonareMasteringResult::declip_unreconstructed_runs
  size_t declip_unreconstructed_runs;
  int has_declip_unreconstructed_runs;  ///< Non-zero when a declip stage ran.
} SonareMasteringChainStereoResult;

/// @details This call always runs exactly one true-peak limiter, so
///   @ref SonareMasteringResult::non_finite_substitution_count is non-zero
///   only when that limiter had a non-finite sample to replace.
/// @param out Receives heap-owned buffers; free with sonare_free_mastering_result.
SonareError sonare_mastering_normalize_loudness(const float* samples, size_t length,
                                                int sample_rate,
                                                const SonareMasteringConfig* config,
                                                SonareMasteringResult* out);
/// @brief The earlier spelling of @ref sonare_mastering_normalize_loudness; same arguments and
/// result.
SonareError sonare_mastering_process(const float* samples, size_t length, int sample_rate,
                                     const SonareMasteringConfig* config,
                                     SonareMasteringResult* out);
/// @details @ref SonareMasteringResult::non_finite_substitution_count here:
///   whether this can be non-zero depends on which processor was named. One
///   that does not substitute reports zero because it has nothing to replace
///   with, not because nothing needed replacing.
/// @param params For @c effects.gsEfx, give @c typeMsb and @c typeLsb together.
///               Omit both to use the default pair (0, 0).
/// @param out Receives heap-owned buffers; free with sonare_free_mastering_result.
SonareError sonare_mastering_apply_processor(const char* processor, const float* samples,
                                             size_t length, int sample_rate,
                                             const SonareMasteringParam* params, size_t param_count,
                                             SonareMasteringResult* out);
/// @details See @c sonare_mastering_apply_processor for
///   @c non_finite_substitution_count semantics.
/// @param out Receives heap-owned buffers; free with sonare_free_mastering_stereo_result.
SonareError sonare_mastering_apply_processor_stereo(
    const char* processor, const float* left, const float* right, size_t length, int sample_rate,
    const SonareMasteringParam* params, size_t param_count, SonareMasteringStereoResult* out);

/// @brief Returns built-in preset identifiers, separated by '\n'.
/// @details Backed by thread-local storage filled on first use; the pointer is
///   valid for the calling thread's lifetime (and stays valid across later API
///   calls on that thread, unlike @ref sonare_mastering_insert_param_names). Do
///   NOT cache it across threads or use it after the producing thread exits, and
///   do NOT free it. Returns NULL if the name table cannot be built.
const char* sonare_mastering_preset_names(void);

/// @brief Returns a built-in preset's chain configuration document.
/// @details The document is `{"version":2,"params":{...}}` (the shape of the
/// @c chainConfig block of @ref sonare_mastering_assistant_suggest), flat dot-notation keys plus
/// the structured `dynamics.multibandComp` object, with every enum value by name. Flattened (nested
/// members as
/// `.<member>`, list elements as `.<index>`, names as their values), the keys are the ones
/// @c sonare_master_audio accepts as overrides.
/// @param preset e.g. "pop", "aiMusic". See @c sonare_mastering_preset_names().
///   Unknown names return @c SONARE_ERROR_INVALID_PARAMETER.
/// The returned string must be released with sonare_free_string().
SonareError sonare_mastering_preset_params_json(const char* preset, char** json_out);

/// @brief Validate a chain configuration document and return it in canonical form.
/// @details Reads @p document as the native CLI's `--chain-config` reads it and returns the
///   chain it describes in the shape of @ref sonare_mastering_preset_params_json, so its
///   @c params object feeds @c sonare_master_audio as overrides as a preset's does. A
///   document that is malformed, carries a version other than 2 (it may be left out), an unknown
///   or earlier key spelling, a path given twice, a null, an enum given as a number or an unknown
///   name, or a value outside its domain returns @c SONARE_ERROR_INVALID_FORMAT and names the
///   field.
/// @param document NUL-terminated chain configuration JSON; NULL returns
///   @c SONARE_ERROR_INVALID_PARAMETER.
/// The returned string must be released with sonare_free_string().
SonareError sonare_mastering_chain_config_from_json(const char* document, char** json_out);

/// @brief Options for @ref sonare_master_audio and @ref sonare_master_audio_stereo. Start from
///        @ref sonare_master_audio_options_init.
/// @details No callback or user pointer is retained past the call: both callbacks run on the
///          calling thread and nothing is stored once it returns.
/// @note Pointer members stay the caller's; the call does not transfer ownership.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_master_audio_options_init.
  uint32_t struct_size;
  /// Called with per-stage progress; NULL (the default) reports nothing.
  SonareMasteringProgressCallback progress_callback;
  /// Passed back to @c progress_callback unchanged. Default NULL.
  void* progress_user_data;
  /// Polled after each progress report; nonzero stops the run with SONARE_ERROR_CANCELLED and no
  /// output buffers allocated. NULL (the default) never cancels.
  SonareCancelCallback cancel_callback;
  /// Passed back to @c cancel_callback unchanged. Default NULL.
  void* cancel_user_data;
} SonareMasterAudioOptions;

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_master_audio_options_init(SonareMasterAudioOptions* options);

/// @brief Apply a mastering chain to mono audio.
/// Supply @p preset or @p overrides_json, using NULL and `"{}"` respectively for identity
/// mastering. Restoration presets' repair stages, like every classical denoise configuration, can
/// mistake a steady tone -- a calibration tone, a drone, a long held note -- for noise and pull it
/// down by the configured reduction depth. Check for musical sustained tones before applying one.
/// @param preset e.g. "pop", "aiMusic" (see @c sonare_mastering_preset_names()), or NULL to use
///   @p overrides_json alone.
/// @param overrides_json NULL, or one JSON object overriding the chain @p preset names. A refusal
///   names the key under the root `overrides` and returns @c SONARE_ERROR_INVALID_PARAMETER.
/// @param options NULL for the defaults (@ref sonare_master_audio_options_init): no progress, no
///   cancellation.
/// @details @p overrides_json is one JSON object, a flat (key/value) view of the
///   @c MasteringChainConfig hierarchy using dot-notation keys (see
///   @c parse_chain_config_params). Unknown keys cause
///   @c SONARE_ERROR_INVALID_PARAMETER.
///   The multiband compressor takes `dynamics.multibandComp.crossover.cutoffsHz.<i>`
///   (indices exactly 0..n-1), which replaces the cutoff list and sets the band count
///   to n + 1, keeping existing bands by index; `dynamics.multibandComp.cutoff<i>Hz`,
///   which edits one cutoff in place; `dynamics.multibandComp.bands.<i>.<field>`, a
///   band's compressor field (the `dynamics.compressor.<field>` names); and
///   `dynamics.multibandComp.crossover.{slope,mode,firKernelSize}`, the crossover settings. Key
///   order does not matter. The cutoff list beside a `cutoff<i>Hz` is refused; at
///   most 64 bands. The stage's structure is checked whether or not it is enabled. A
///   retired spelling (`band<i>.<field>`, a bare `slope`, `lowCutoffHz`,
///   `low|mid|high{ThresholdDb,Ratio,AttackMs,ReleaseMs}`, `repair.nFft`, `eq.tiltDb`, ...)
///   is refused as an unknown key with the accepted-key list appended.
SonareError sonare_master_audio(const char* preset, const float* samples, size_t length,
                                int sample_rate, const char* overrides_json,
                                const SonareMasterAudioOptions* options,
                                SonareMasteringChainResult* out);

/// @brief Apply a mastering chain to stereo audio.
/// Supply @p preset or @p overrides_json, using NULL and `"{}"` respectively for identity
/// mastering.
SonareError sonare_master_audio_stereo(const char* preset, const float* left, const float* right,
                                       size_t length, int sample_rate, const char* overrides_json,
                                       const SonareMasterAudioOptions* options,
                                       SonareMasteringChainStereoResult* out);

/// @brief The mono processor ids this build supports, separated by '\n'.
/// @details Backed by thread-local storage built once on first use; the pointer
///          is valid for the calling thread's lifetime and stays valid across
///          later API calls on that thread. Do NOT cache it across threads, use
///          it after the producing thread exits, or free it. Returns NULL if the
///          name table cannot be built. Same contract as
///          @ref sonare_mastering_insert_names. NOTE the mixing header's
///          `*_names` getters look alike but differ: theirs are rebuilt on every
///          call and are valid only until the next call on the same thread.
const char* sonare_mastering_processor_names(void);
/// @brief The pair (L/R) processor ids, separated by '\n'.
/// @details Backed by thread-local storage built once on first use; the pointer is valid for the
///          calling thread's lifetime and stays valid across later API calls on that thread. Do NOT
///          cache it across threads, use it after the producing thread exits, or free it. Returns
///          NULL if the name table cannot be built.
const char* sonare_mastering_pair_processor_names(void);
/// @brief The pair analysis ids, separated by '\n'.
/// @details Backed by thread-local storage built once on first use; the pointer is valid for the
///          calling thread's lifetime and stays valid across later API calls on that thread. Do NOT
///          cache it across threads, use it after the producing thread exits, or free it. Returns
///          NULL if the name table cannot be built.
const char* sonare_mastering_pair_analysis_names(void);
/// @brief The stereo analysis ids, separated by '\n'.
/// @details Backed by thread-local storage built once on first use; the pointer is valid for the
///          calling thread's lifetime and stays valid across later API calls on that thread. Do NOT
///          cache it across threads, use it after the producing thread exits, or free it. Returns
///          NULL if the name table cannot be built.
const char* sonare_mastering_stereo_analysis_names(void);

/// @brief Machine-readable classification catalog for every named processor id.
/// @details A JSON array whose entries contain `id`, `kind`,
///   `realtimeInsertable`, `forms`, `stereoOnly`, `latencySamples`, `tailSamples`,
///   `realtimeCost`,
///   `channelPolicy`, `category`, `causal`, `params` and `slots`, plus `offlineParams` where it
///   applies (UTF-8). `forms` names the registries that run the id, `"realtime"` before
///   `"offline"`. `params` describes every listed form unless `offlineParams` is present, which it
///   is exactly when the offline form reads another set (`repair.decrackle`,
///   `repair.denoiseClassical` and `saturation.ampSim`); `offlineParams` then has the shape of
///   `params`. `causal` is
///   false for `repair.declick`, `repair.declip` and `repair.trimSilence`, which need
///   the far side of a defect or the whole signal, and true for the other repair
///   stages and every insert. A `repair.*` entry's `params` are measured through the
///   stage's configuration validation, so each numeric parameter's bounds are the
///   ones the stage enforces. `kind` is one of
///   "realtime" / "offline" / "pair"
///   (pair > realtime > offline precedence); `realtimeInsertable` is true exactly
///   for the ids in @ref sonare_mastering_insert_names, which are usable as live inserts.
///   `realtimeCost` is `"low"`, `"moderate"`, or `"high"` for those ids and JSON null
///   otherwise; it is a coarse algorithmic estimate, not a hardware benchmark. `slots` lists, in
///   declaration order, the key groups that exist only under a condition,
///   each `{"name","parent","activation","minCrossoverCutoffs"}`: `name` is the
///   key prefix (`"midBand3"`, `"band1.dyn2"`) a parameter's `slot` names;
///   `parent` the enclosing slot, listed earlier, or null; `activation`
///   `"anyKey"` when supplying any one of its keys creates it, `"always"`
///   otherwise; and `minCrossoverCutoffs` the crossover cutoffs needed in
///   effect for it to exist (0 for none). Empty for non-insert ids. Timing values come from
///   one prepared default 48 kHz / 512-sample probe; for a configuration that
///   changes them, ask @ref sonare_mastering_insert_timing. Offline entries
///   report zero. The id
///   universe is the union of @ref sonare_mastering_processor_names, the insert
///   set, and @ref sonare_mastering_pair_processor_names, so realtime-only and
///   pair-only ids are still reported.
/// @param[out] out_json Receives the document; the caller releases it with
///   @ref sonare_free_string. Set to NULL on failure.
SonareError sonare_mastering_processor_catalog(char** out_json);

/// @brief Returns the built-in amp-sim rig catalog as a UTF-8 JSON array.
/// @details One entry per rig, in `saturation.ampSim` `presetIndex` order:
///   `{"index": int, "name": string, "params": {...}}`. `params` holds the rig's
///   resolved starting values under the insert's camelCase keys (`drive`,
///   `bassDb`, `ampModel`, ...), with enum-valued keys as their choice tokens.
///   Read-only metadata for an editor positioning inherited controls; the DSP
///   is still driven by `presetIndex` plus sparse overrides.
/// @param[out] out_json Receives the document; the caller releases it with
///   @ref sonare_free_string. Set to NULL on failure.
SonareError sonare_mastering_amp_preset_catalog(char** out_json);

/// @brief Returns the complete host-facing capability catalog as UTF-8 JSON.
/// @details Aggregates the processor catalog (including existing parameter
///   descriptors) with the built-in mastering, synth, mixing-scene, and
///   realtime voice-changer preset name lists. `version` and `abi` use the same
///   values as @ref sonare_capabilities_json. Parameter metadata follows @ref
///   sonare_mastering_insert_param_info.
/// @param[out] out_json Receives the document; the caller releases it with
///   @ref sonare_free_string. Set to NULL on failure.
SonareError sonare_capability_catalog_json(char** out_json);

/// @brief Returns the channel-strip insert / FX processor names that
///        sonare_mixing scene inserts can build, separated by '\n'. Includes the
///        creative effects.* reverbs / modulation / delay when the build has FX
///        support. Use these to discover valid insert names instead of
///        hardcoding magic strings.
/// @details Backed by thread-local storage filled on first use; the pointer is
///          valid for the calling thread's lifetime and stays valid across later
///          API calls on that thread. Do NOT cache it across threads or use it
///          after the producing thread exits, and do NOT free it (mirrors
///          @ref sonare_mastering_processor_names). Returns NULL if the name
///          table cannot be built.
const char* sonare_mastering_insert_names(void);

/// @brief Returns the camelCase parameter names a given insert / FX processor
///        reads, separated by '\n'.
/// @details For tools/UIs that want to validate a scene insert's params before
///   loading it: an unread parameter is refused and the error lists the accepted keys.
///   Band/sub-band processors enumerate their indexed
///   `band{i}.<field>` keys. Unlike @ref sonare_mastering_insert_names (which
///   stays valid across later API calls on the calling thread), this pointer is
///   thread-local valid only until the next API call on the same thread; the
///   caller must NOT free it. Returns NULL if the name list cannot be built.
/// @param insert Insert processor name (see @ref sonare_mastering_insert_names).
///   With mastering enabled, NULL or an undeclared insert returns NULL with
///   SONARE_ERROR_INVALID_PARAMETER.
/// @return NULL with SONARE_ERROR_NOT_SUPPORTED when mastering is compiled out.
const char* sonare_mastering_insert_param_names(const char* insert);

/// @brief Parameter descriptors for an insert processor: every key its
///        construction reads, plus every realtime automation target.
/// @details A JSON array
///   `[{"name","id","rtSafe","type","min","max","minExclusive","maxExclusive","maxRelativeTo","domainMin","domainMinExclusive","domainMax","domainMaxExclusive","default","unit","uiMin","uiMax","scale","choices","slot","dependsOn","coupledWith","integer","step","exclusiveWith","requires"},
///   ...]` (UTF-8).
///
///   Entries come in two runs. The first lists the processor's realtime
///   automation targets in id order: `id` is the integer used by @ref
///   sonare_engine_set_track_strip_insert_param_by_name (and the master variant),
///   and `rtSafe` says whether the param can be changed live from the audio
///   thread. The second lists, sorted by name, the keys construction reads that
///   are not automation targets: their `id` is null and `rtSafe` false, so they
///   take effect only when the insert is built. For insert processors these descriptors
///   include construction keys and automation targets. An offline repair stage with no insert form
///   (`repair.declick`, `repair.declip`, `repair.trimSilence`) is served too: every
///   id of @ref sonare_mastering_processor_catalog answers with that entry's `params`,
///   and every row of a repair stage has a null `id` and a false `rtSafe`.
///   @ref sonare_mastering_insert_param_names accepts only insert factory IDs.
///
///   `type` is `"number"`, `"boolean"`, `"enum"`, `"string"` or `"array"`, taken
///   from the C++ type the processor's config builder reads the key as. An
///   `"enum"` value is sent as the number in its `choices` entry. A `"string"`
///   or `"array"` key (an embedded impulse response, a per-band list) is
///   construction-only and reports null for `default`, `min`, `max` and
///   `choices`. `default` is the value the processor
///   uses when the key is absent — the config struct's own field initializer,
///   an enum as its number — and is JSON null for an automation target with no
///   construction key and for a key construction reads with no fallback (a
///   crossover cutoff beyond the default split count, or a decay time a reverb
///   reads only when it is supplied).
///
///   `choices` is null unless the accepted values are a closed set, and then
///   lists them as `[{"name","value","excludes"}]` in value order: every declared value of
///   an enum that construction accepts, or the accepted integers of a whole-
///   number parameter whose accepted set has holes (named by their decimal
///   text). Only the listed values build, and `min` and `max` are then null.
///
///   Otherwise `min` and `max` are the range construction ACCEPTS, measured by
///   handing candidate values to the same code path a caller would use. They
///   are a hard constraint, not a recommended UI range: a value outside them is
///   an error, while an unvalidated control (most gains) reports null on both,
///   meaning "this catalog states no limit" rather than "unknown". Properties a
///   host should plan for:
///     - bounds and choices are measured with every OTHER parameter at its
///       default, so a constraint between two parameters that is not one of
///       `dependsOn` shows up as the other's default (`saturation.waveshaper`
///       refuses `aliasing` adaa1 once `curve` is asymmetric). A bound that is
///       only a `dependsOn` entry read at the sibling's default (`hopLength` at
///       most half of `nFft`) is not published: `min` or `max` is null and the
///       dependency carries it. The choices of a size that a sibling bounds from
///       below (`nFft`) are measured with that sibling at 1, so every value the
///       stage takes at some valid sibling value is listed;
///     - a sample-rate-derived bound reflects the un-prepared processor and
///       rises once the insert is prepared at a higher rate;
///     - an exclusive bound is reported as its limit value and flagged: a
///       control requiring `> 0` reports `min` 0 with `minExclusive` true, and
///       the limit itself is rejected exactly when its flag is true (both flags
///       are false for a null bound). A bound is rounded to 6 significant
///       digits toward the accepted side, so a published inclusive bound builds;
///     - `maxRelativeTo` is `"nyquist"` for a ceiling that follows the processing
///       rate (an EQ band frequency), and null for every other key. `max` is
///       then the number measured at the catalog's probe rate, and the
///       effective ceiling is the LOWER of `max` and the host's Nyquist
///       frequency (half the rate the insert is prepared at), both exclusive;
///     - a whole-number parameter whose accepted values have holes and run
///       past the measured window (a kernel size that must be odd) reports its
///       `min` and a null `max`, and not every value above `min` builds;
///     - a key in a crossover band past the default split is measured with
///       enough cutoffs supplied for that band to exist.
///
///   `slot` names the conditional key group the key belongs to (an EQ band, a
///   crossover band, a dynamic sub-band), or is null for a key that always
///   exists; @ref sonare_mastering_processor_catalog's `slots` says when each
///   group exists.
///
///   `unit`, `uiMin`, `uiMax`, `scale`, `dependsOn` and `coupledWith` are declared where the
///   processor reads the key, not measured. `unit` is null for a non-number and,
///   for a number, one of `dB`, `dBFS`, `LUFS`, `Hz`, `ms`, `s`, `samples`, `m`,
///   `cm`, `mm`, `deg`, `percent`, `degC`, `V`, `inPerSec`, `dBPerOct`, `semitones`,
///   `cents`, `ratio`, `bits`, `count`, `N`, `midiNote`, `bpm` or `none` (a fraction, a selector
///   index or a seed). `uiMin` and `uiMax` are a display range inside `[min, max]`, or null where
///   the accepted range is also the display range. `scale` is `"linear"` or
///   `"log"`, the axis a control draws the key on. `dependsOn` lists
///   `[{"key","relation","factor"}]`, each naming a sibling whose live value bounds this
///   key (`relation` `lt`, `le`, `gt` or `ge` reads as `this <relation> factor * sibling`,
///   `factor` a positive multiplier, 1 for a plain ordering) and is
///   empty for an independent key; it is how a control narrows `min` and `max`,
///   and a bound that merely restates it is left null (see above). `coupledWith` lists the
///   other siblings whose value moves this key's accepted range in a way `dependsOn` cannot
///   state (a receiver spacing against the room geometry), empty for an independent key;
///   `min` and `max` are measured with them at their defaults, so each bound builds there. A
///   number with a non-empty `coupledWith` and no `choices` also carries the key's own limits:
///   `domainMin` / `domainMax`, each with its `domainMinExclusive` / `domainMaxExclusive` flag,
///   measured with the relation to the coupled siblings set aside (a receiver spacing's
///   `domainMax` is 4 while `max` is the default room's 2.5). A value inside them can still be
///   refused by that relation. A side the key does not bound on its own is `null` with its flag
///   false, as for `min` / `max`, meaning the relation is its only limit; every other key carries
///   none of the four. A `domainMax` follows `maxRelativeTo` as `max` does. A coupled number
///   that no bound constrains at its siblings' defaults takes its `domain*` and `step` from the
///   first choice (in value order) of a coupled enum sibling under which it is bounded (a
///   crossover `firKernelSize` under the FIR mode). A host checks a change to a coupled key with
///   @ref sonare_mastering_insert_timing before applying it. All of these describe
///   what construction accepts; the realtime parameter path clamps instead of
///   refusing.
///
///   `integer` is true when only whole numbers are accepted (every enum included). `step` is
///   set only on an `integer` key without `choices`: the accepted values are `base + k * step`
///   for whole `k >= 0`, `base` being `min`, else `domainMin`, else 0; it is null elsewhere.
///   `exclusiveWith` lists keys naming the same quantity in another spelling (symmetric). When
///   both are given the insert reads one (`decaySec` over `decay` and over `reverbTimeSec`,
///   `damping` over `hfDamping`) and ignores the other, reporting it as a warning: code
///   `insert_param_ignored` in a project load's diagnostics, `mastering.insert_param_ignored` on
///   the structured diagnostic channel. `requires` lists keys a caller giving this one must
///   give with it. Each choice's `excludes` lists `[{"key","value"}]`, the sibling values
///   (a number, or a JSON boolean for a boolean sibling) that construction refuses beside that
///   choice when the two are given alone; a refused pair is listed on each side that has
///   choices. It is measured for the realtime `params` only and is empty elsewhere. A boolean
///   whose `true` a realtime build refuses as unsupported is left out of the realtime list and
///   kept under the catalog entry's `offlineParams`.
///   Every key whose `maxRelativeTo` is `"nyquist"` reports, as `max` and `maxExclusive`,
///   the bound accepted when the insert is built and prepared at @p sample_rate: an EQ
///   band frequency reaches 48000 for a 96000 Hz host. With @p sample_rate 0 those keys
///   keep the 24000 cap of the 48 kHz probe, independent of earlier calls here.
/// @param insert Processor ID (see @ref sonare_mastering_processor_catalog).
///   With mastering enabled, NULL or an undeclared insert is refused with
///   SONARE_ERROR_INVALID_PARAMETER.
/// @param sample_rate Host rate in Hz, an integer in [8000, 384000], or 0 for the rate-less
///   query; anything else is refused with SONARE_ERROR_INVALID_PARAMETER at subject
///   `sample_rate`, after an undeclared @p insert.
/// @param[out] out_json Receives the document; the caller
///   releases it with @ref sonare_free_string. Set to NULL on failure.
SonareError sonare_mastering_insert_param_info(const char* insert, int sample_rate,
                                               char** out_json);
/// @brief Latency and tail of one insert built from @p params_json and prepared at
///        @p sample_rate.
/// @details What a host needs for delay compensation of a slot whose
///   configuration changes the processor's delay — an oversampled saturation
///   path, a linear-phase crossover, a lookahead. The insert is built exactly as
///   a scene or strip would build it and asked after `prepare`, so the answer is
///   the one that instance will report. The capability catalog's
///   `latencySamples` and `tailSamples` are this query at default parameters and
///   48 kHz. An insert that takes an impulse response
///   (`effects.reverb.convolution`) answers for its configuration without one;
///   its latency is its fixed partition size and does not depend on the IR.
///
///   A key the insert does not read is refused rather than ignored, because an
///   ignored key would answer for a configuration the caller did not ask for.
///   Both outputs are zeroed on entry and written only on success.
/// @param insert Insert processor name (see @ref sonare_mastering_insert_names).
/// @param params_json JSON object of flat parameter values, keyed as in @ref
///   sonare_mastering_insert_param_info. NULL is the empty object. A refusal names the key
///   under the root `params`.
/// @param sample_rate Rate the insert is prepared at, an integer in [8000, 384000] Hz; any other
///   rate is refused at subject `sample_rate`, after @p insert and @p params_json.
/// @param out_latency_samples Receives the latency in samples at @p sample_rate.
/// @param out_tail_samples Receives the tail in samples at @p sample_rate: an upper bound on
///   the time after the last input until the insert's response to a unit impulse stays
///   below 1e-5 (-100 dB re the unit input). It may exceed the measured time, never fall short.
/// @return SONARE_ERROR_INVALID_PARAMETER for an unknown @p insert, a key the
///   insert does not read, a value its construction refuses, a sample rate
///   outside the supported range, or a NULL output pointer.
SonareError sonare_mastering_insert_timing(const char* insert, const char* params_json,
                                           int sample_rate, int* out_latency_samples,
                                           int* out_tail_samples);

/// @brief The number an enum-valued mastering parameter carries for one of its names.
/// @details Every flat parameter list is numbers, so a facade that lets a caller write
///   `noiseEstimator: 'mcra'` resolves the name here and sends the ordinal. The names
///   are the `choices` names of @ref sonare_mastering_insert_param_info, plus any value the
///   offline stage takes and the realtime insert refuses (`quantile`).
/// @param processor Processor id (an insert or a repair stage) whose parameter @p key is, or
///   NULL or "" when @p key is a flat mastering chain key (`repair.denoise.noiseEstimator`,
///   `repair.dehum.mode`, `dynamics.compressor.detector`,
///   `dynamics.multibandComp.crossover.slope`, `dynamics.multibandComp.bands.<i>.detector`,
///   in any spelling the chain accepts).
/// @param key Parameter key, as published by the parameter info or the chain schema.
/// @param name The choice name, matched exactly.
/// @param out_is_enum Receives 1 when @p key is an enum parameter and 0 for a non-enum key
///   or an unknown processor ID. A caller that was handed a name for a number-valued key
///   owns the wrong-type refusal. Zeroed on entry.
/// @param out_value Receives the value of @p name when @p out_is_enum is 1. Zeroed on entry.
/// @return SONARE_OK for a resolved name, a non-enum key or an unknown processor ID.
/// @return SONARE_ERROR_INVALID_PARAMETER for a retired flat chain key, an unknown choice
///   of a recognized enum, or a NULL @p key, @p name, @p out_is_enum or @p out_value.
///   A retired spelling records @p key; an unknown choice records @p name and lists the
///   accepted choices.
SonareError sonare_mastering_enum_value(const char* processor, const char* key, const char* name,
                                        int* out_is_enum, double* out_value);

/// @brief Apply a two-input "match.*" processor; source and reference each at their own length
///        and rate, since a reference master is commonly neither.
/// @details A reference at another rate is resampled onto @p sample_rate before processing
///   (equal rates take no resample pass), so the output is at @p sample_rate.
///   @ref SonareMasteringResult::non_finite_substitution_count depends on which processor was
///   named: one that does not substitute reports zero because it has nothing to replace with,
///   not because nothing needed replacing.
/// @param reference_sample_rate Rate of @p reference.
/// @param sample_rate Rate of @p source and of the output.
/// @param out Receives heap-owned buffers; free with sonare_free_mastering_result.
SonareError sonare_mastering_apply_pair_processor(const char* processor, const float* source,
                                                  size_t source_length, const float* reference,
                                                  size_t reference_length,
                                                  int reference_sample_rate, int sample_rate,
                                                  const SonareMasteringParam* params,
                                                  size_t param_count, SonareMasteringResult* out);

/// @brief Validates a processor name for planar stereo pair processing.
/// @param processor Registered pair processor name.
/// @return SONARE_OK for a supported processor, SONARE_ERROR_INVALID_PARAMETER for an
///         unknown name, or SONARE_ERROR_NOT_SUPPORTED when stereo pairs are unsupported.
SonareError sonare_validate_mastering_stereo_pair_processor(const char* processor);

/// @brief Stereo counterpart of @ref sonare_mastering_apply_pair_processor.
/// @details Supports @c match.abCrossfade. An unknown name is refused with
///   @c SONARE_ERROR_INVALID_PARAMETER. A registered pair processor with no
///   stereo implementation is refused with @c SONARE_ERROR_NOT_SUPPORTED. The same
///   linear mix is applied to both channels. Each stereo input must have equally sized
///   left and right planes. A reference at another rate is resampled onto
///   @p sample_rate first. Checks run in a fixed order: the processor name, then the
///   source and reference audio, then the parameter values.
/// @note Free @p out with @ref sonare_free_mastering_stereo_result.
SonareError sonare_mastering_apply_pair_processor_stereo(
    const char* processor, const float* source_left, const float* source_right,
    size_t source_length, const float* reference_left, const float* reference_right,
    size_t reference_length, int reference_sample_rate, int sample_rate,
    const SonareMasteringParam* params, size_t param_count, SonareMasteringStereoResult* out);

/// @brief Analyze a two-input "match.*" analysis; source and reference each at their own length
///        and rate, as @ref sonare_mastering_apply_pair_processor.
/// @details A reference at another rate is resampled onto @p sample_rate first, so
///   @c match.estimateReferenceDelaySamples reports a delay in source-rate samples.
/// @note Free @p json_out with @ref sonare_free_string.
SonareError sonare_mastering_analyze_pair(const char* analysis, const float* source,
                                          size_t source_length, const float* reference,
                                          size_t reference_length, int reference_sample_rate,
                                          int sample_rate, const SonareMasteringParam* params,
                                          size_t param_count, char** json_out);
/// @brief Stereo counterpart of @ref sonare_mastering_analyze_pair.
/// @details Measures source and reference as separate planar stereo pairs. A reference at
///          another rate is resampled onto @p sample_rate first, so a delay estimate is in
///          source-rate samples. Each left/right pair shares its own frame count.
/// @note Free @p json_out with @ref sonare_free_string.
SonareError sonare_mastering_analyze_pair_stereo(
    const char* analysis, const float* source_left, const float* source_right, size_t source_length,
    const float* reference_left, const float* reference_right, size_t reference_length,
    int reference_sample_rate, int sample_rate, const SonareMasteringParam* params,
    size_t param_count, char** json_out);
/// @brief Validates stereo-analysis parameters that do not depend on decoded audio.
/// @details For @c stereo.monoCompatCheckLogBands, @c params.bandsPerOctave must be an integer
///          in [1, 131072]. The lowHz and highHz bounds remain with the analysis call because they
///          depend on its sample rate. This entry reads no audio and allocates no result.
SonareError sonare_validate_mastering_stereo_analysis_params(const char* analysis,
                                                             const SonareMasteringParam* params,
                                                             size_t param_count);
/// @note Free @p json_out with @ref sonare_free_string.
SonareError sonare_mastering_analyze_stereo(const char* analysis, const float* left,
                                            const float* right, size_t length, int sample_rate,
                                            const SonareMasteringParam* params, size_t param_count,
                                            char** json_out);

/// @brief What gain-matching one take to another's loudness took, and produced.
typedef struct {
  float reference_lufs;          ///< the reference take's BS.1770 integrated loudness
  float source_lufs;             ///< the matched take's, before the gain
  float applied_gain_db;         ///< gain landing the remeasured source on reference_lufs; equal to
                                 ///< reference_lufs - source_lufs unless the gain moves blocks
                                 ///< across the absolute gate
  float matched_true_peak_dbtp;  ///< the matched take's true peak after the gain
} SonareLoudnessMatch;

/// @brief Gain-matches @p source to @p reference's integrated loudness, so an
///        A/B between them is not decided by level.
/// @details The gain is applied with no upper bound and @c matched_true_peak_dbtp
///          reports where that left the peak, rather than the call capping it:
///          a headroom clamp would return @p source at its own loudness whenever
///          it started near full scale, which is the one thing a match must not
///          do. If either take has no measurable integrated loudness, the call
///          returns @c SONARE_ERROR_INVALID_PARAMETER naming that input.
///          A @p reference at another rate is resampled onto @p sample_rate and measured there.
/// @param reference_sample_rate Rate of @p reference in Hz, in [8000, 384000].
/// @param sample_rate Rate of @p source and of @p out in Hz, in [8000, 384000].
/// @param out Receives @p source at @p reference's loudness. Heap-allocated;
///            release with @ref sonare_free_floats.
/// @param out_match Pass NULL to take only the audio.
SonareError sonare_mastering_ab_match_loudness(const float* source, size_t source_length,
                                               const float* reference, size_t reference_length,
                                               int reference_sample_rate, int sample_rate,
                                               float** out, size_t* out_length,
                                               SonareLoudnessMatch* out_match);

/// @brief Match stereo source loudness using one gain shared by both channels.
/// @details BS.1770 stereo channel summing preserves phase-cancelling material.
/// The output keeps the source length and stereo image. Gain is not capped;
/// out_match reports the maximum true peak across both matched channels.
/// A source or reference pair with no measurable integrated loudness is refused
/// with @c SONARE_ERROR_INVALID_PARAMETER. A reference at another sample rate is
/// resampled onto @p sample_rate and measured there. Both channels are heap-allocated and
/// released with sonare_free_floats. out_match may be NULL.
SonareError sonare_mastering_ab_match_loudness_stereo(
    const float* source_left, const float* source_right, size_t source_length,
    const float* reference_left, const float* reference_right, size_t reference_length,
    int reference_sample_rate, int sample_rate, float** out_left, float** out_right,
    size_t* out_length, SonareLoudnessMatch* out_match);

/// @brief One delivery platform: a loudness target and a true-peak ceiling.
typedef struct {
  const char* name;    ///< Platform name, NUL-terminated; must not be NULL.
  float target_lufs;   ///< Target integrated loudness, LUFS.
  float ceiling_dbtp;  ///< True-peak ceiling, dBTP.
} SonareStreamingPlatform;

/// @brief The loudness numbers a streaming mastering chain is constructed with,
///        measured the way the offline chain measures them.
typedef struct {
  /// Static gain (dB) the offline loudness stage applies, ceiling-headroom bound
  /// included. NaN for a silent or below-gate stage input, which has no loudness to
  /// derive a gain from; the chain reads NaN as no gain.
  float loudness_static_gain_db;
  /// True peak (dBTP) of the loudness stage's input; -inf for digital silence.
  float true_peak_dbtp;
  /// Integrated loudness (LUFS) of the loudness stage's input; -inf below the
  /// absolute gate.
  float integrated_lufs;
} SonareStreamingLoudnessGain;

/// @brief Preview platform normalization gain and ceiling risk as JSON.
/// @details Pass NULL/0 for @p platforms to use the built-in platform list.
/// The returned string must be released with sonare_free_string().
SonareError sonare_mastering_streaming_preview(const float* samples, size_t length, int sample_rate,
                                               const SonareStreamingPlatform* platforms,
                                               size_t platform_count, char** json_out);

/// @brief Stereo counterpart of @ref sonare_mastering_streaming_preview.
/// @details Measures the integrated loudness with BS.1770 channel summing and
/// reports the larger of the two channel true peaks. Both the normalization
/// gain and the ceiling-risk flag follow from that loudness, so passing a
/// @c 0.5*(L+R) downmix to the mono entry point reads roughly 6 dB low on
/// decorrelated stereo and understates the risk by the same amount.
/// Pass NULL/0 for @p platforms to use the built-in platform list.
/// The returned string must be released with sonare_free_string().
SonareError sonare_mastering_streaming_preview_stereo(const float* left, const float* right,
                                                      size_t length, int sample_rate,
                                                      const SonareStreamingPlatform* platforms,
                                                      size_t platform_count, char** json_out);

/// @brief Computes the loudness numbers for a streaming mastering chain.
/// @details Runs the offline chain described by @p config_json up to its loudness
/// stage and measures there, so @c loudness_static_gain_db equals the gain the
/// offline chain applies (ceiling clamp included) and @c true_peak_dbtp is the
/// peak that clamp used. Pass them as the @c loudness_static_gain_db and
/// @c loudness_static_gain_peak_dbtp members of @ref SonareStreamingMasteringChainOptions.
/// The gain is computed from
/// the @c loudness.* params whether or not the stage is enabled.
/// @param config_json NULL for the streaming chain's defaults, or one JSON object over them with
///   the keys @ref sonare_master_audio takes as overrides. A refusal names the key under the root
///   `config` and returns @c SONARE_ERROR_INVALID_PARAMETER.
SonareError sonare_streaming_loudness_gain(const float* samples, size_t length, int sample_rate,
                                           const char* config_json,
                                           SonareStreamingLoudnessGain* out);

/// @brief Stereo counterpart of @ref sonare_streaming_loudness_gain.
/// @details Measures the integrated loudness with BS.1770 channel summing and
/// reports the larger of the two channel true peaks.
SonareError sonare_streaming_loudness_gain_stereo(const float* left, const float* right,
                                                  size_t length, int sample_rate,
                                                  const char* config_json,
                                                  SonareStreamingLoudnessGain* out);

/// @brief Returns the delivery-target identifiers the mastering assistant
///        accepts, separated by '\n'.
/// @details These are the values @c targetPlatform selects between. Backed by thread-local storage
///   built once on first use: valid for the calling thread's lifetime and across later API calls on
///   it, not to be cached across threads, used after that thread exits, or freed. Returns NULL if
///   the name table cannot be built.
const char* sonare_mastering_platform_names(void);

/// @brief Converts a delivery-target identifier to the index @c targetPlatform
///        carries.
/// @details Accepts the names returned by @ref sonare_mastering_platform_names.
///   Returns -1 for NULL or an unknown name. The index is resolved by the same
///   library that consumes it, so callers must look it up rather than embed it.
int sonare_mastering_platform_from_name(const char* name);

/// @brief Converts a preset identifier to the index the assistant's @c preset
///        param carries.
/// @details Accepts the names returned by @ref sonare_mastering_preset_names.
///   Returns -1 for NULL or an unknown name. The index is resolved by the same
///   library that consumes it, so callers must look it up rather than embed it.
int sonare_mastering_preset_from_name(const char* name);

/// @brief Analyze audio and suggest a mastering chain as JSON.
/// @details @p params accepts targetLufs, ceilingDbtp, enableRepair,
/// preferStreamingSafe, speechMonoAmount, targetPlatform and preset. The last
/// two carry the index from @ref sonare_mastering_platform_from_name and
/// @ref sonare_mastering_preset_from_name, because a param value is a number;
/// an out-of-range or non-integral value is rejected. @c preset names the
/// catalogue preset the suggestion starts from (default "streaming") and must
/// be a mastering preset, not a restoration one. The returned string must be
/// released with sonare_free_string().
SonareError sonare_mastering_assistant_suggest(const float* samples, size_t length, int sample_rate,
                                               const SonareMasteringParam* params,
                                               size_t param_count, char** json_out);

/// @brief Stereo counterpart of @ref sonare_mastering_assistant_suggest.
/// @details Profiles the pair through @ref sonare_mastering_audio_profile_stereo,
/// so the loudness stage of the suggested chain is built on the channel-summed
/// program rather than a downmix that reads roughly 6 dB low.
/// The returned string must be released with sonare_free_string().
SonareError sonare_mastering_assistant_suggest_stereo(const float* left, const float* right,
                                                      size_t length, int sample_rate,
                                                      const SonareMasteringParam* params,
                                                      size_t param_count, char** json_out);

/// @brief Analyze audio and return mastering assistant profile JSON.
/// @details @p params accepts nFft, hopLength, truePeakOversample, and
/// detectDefects. @c nFft and @c hopLength are the window length and hop in
/// samples at 48000 Hz, rescaled to @p sample_rate. When @c detectDefects is true,
/// six repair detectors run and their results appear in @c defects. The default
/// is false and omits that block.
/// The returned string must be released with sonare_free_string().
SonareError sonare_mastering_audio_profile(const float* samples, size_t length, int sample_rate,
                                           const SonareMasteringParam* params, size_t param_count,
                                           char** json_out);

/// @brief Stereo counterpart of @ref sonare_mastering_audio_profile.
/// @details The @c loudness block is measured from the two channels:
/// integrated LUFS and LRA come from the channel-summed program and the true
/// peak is the larger of the two, so decorrelated stereo is not read roughly
/// 6 dB low the way a @c 0.5*(L+R) downmix reads it. The spectral, dynamics and
/// tempo fields describe shape and timing rather than absolute level and are
/// measured on the downmix, which keeps them comparable with the mono entry
/// point. Defect detectors run on each channel and their results are aggregated.
/// @p params accepts the same keys as the mono entry point.
/// The returned string must be released with sonare_free_string().
SonareError sonare_mastering_audio_profile_stereo(const float* left, const float* right,
                                                  size_t length, int sample_rate,
                                                  const SonareMasteringParam* params,
                                                  size_t param_count, char** json_out);

/// @brief Latest equalizer waveform streams, per-band gains and magnitude profile.
/// @details @c pre_* and @c post_* hold uniformly decimated time-domain samples
/// of the block as it entered and left the equalizer, valid up to @c pre_count
/// and @c post_count entries. They are a scope feed and are not a spectral
/// estimate. @c band_gain_db reports the gain each configured band applied.
/// @c profile_db is the frequency-domain view: the post-equalizer signal is
/// Hann-windowed, transformed, and its bin powers summed into
/// @c SONARE_EQ_SPECTRUM_PROFILE_BANDS geometrically spaced bands covering
/// 20 Hz to 20 kHz. Values are amplitude decibels relative to full scale, so a
/// full-scale sine reads roughly 0 dB in the band containing it; the profile
/// rises immediately and falls smoothly. Bands that no analysis bin reaches
/// (above Nyquist) read the numerical floor.
typedef struct {
  /// Decimated left samples entering the equalizer.
  float pre_left[SONARE_EQ_SPECTRUM_STREAM_CAPACITY];
  /// Decimated right samples entering the equalizer.
  float pre_right[SONARE_EQ_SPECTRUM_STREAM_CAPACITY];
  /// Decimated left samples leaving the equalizer.
  float post_left[SONARE_EQ_SPECTRUM_STREAM_CAPACITY];
  /// Decimated right samples leaving the equalizer.
  float post_right[SONARE_EQ_SPECTRUM_STREAM_CAPACITY];
  size_t pre_count;   ///< Valid entries in pre_left and pre_right.
  size_t post_count;  ///< Valid entries in post_left and post_right.
  /// Gain each band applies, dB; 0 for a disabled or bypassed band.
  float band_gain_db[SONARE_EQ_MAX_BANDS];
  /// Post-equalizer level per spectrum band, dB relative to full scale.
  float profile_db[SONARE_EQ_SPECTRUM_PROFILE_BANDS];
  /// Auto-gain compensation currently applied, dB; 0 when auto-gain is off.
  float last_auto_gain_db;
  uint64_t seq;  ///< Increases by one with each snapshot the equalizer publishes.
} SonareEqSnapshot;

/// @brief Creates a prepared equalizer handle.
/// @param sample_rate Processing sample rate in Hz, an integer within [8000, 384000].
/// @param max_block_size Maximum number of frames accepted by @ref sonare_eq_process; 0 selects
///   the library default (512 frames); otherwise it must be within [1, 1048576].
/// @param out Receives the handle on success, NULL on failure; destroy with
///   @ref sonare_eq_destroy, which is what invalidates it; no other call does.
/// @return SONARE_OK, or SONARE_ERROR_INVALID_PARAMETER when the arguments are invalid (or
///   @p out is NULL), or another error code when allocation fails.
SonareError sonare_eq_create(int sample_rate, int max_block_size, SonareEq** out);
/// @brief Destroys an equalizer handle. Accepts NULL.
void sonare_eq_destroy(SonareEq* eq);
/// @brief Sets one of the @c SONARE_EQ_MAX_BANDS equalizer bands from JSON.
/// @details @p index is in [0, SONARE_EQ_MAX_BANDS). Accepted fields are
/// @c type (peak, lowShelf, highShelf, lowPass, highPass, bandPass, notch,
/// tiltShelf, flatTilt, or allPass), @c frequencyHz, @c gainDb, @c q, @c enabled,
/// @c coeffMode (rbj or vicanek), @c slopeDbOct, @c placement (stereo, left,
/// right, mid, or side), @c phase (inherit, zeroLatency, naturalPhase, or
/// linearPhase), @c soloed, @c bypassed, @c proportionalQ, and
/// @c proportionalQStrength. Dynamic-band fields are @c dynamic,
/// @c thresholdDb, @c autoThreshold, @c ratio, @c rangeDb, @c attackMs,
/// @c releaseMs, @c detectorDelayMs, @c sidechainFreqHz, @c sidechainQ, and
/// @c externalSidechain. Omitted fields use the default @c EqBand values.
/// @p band_json is the shape of @c $defs/eqBand in schemas/mixer-scene.schema.json.
/// Every refusal of it, malformed JSON and any other key included, is
/// @c SONARE_ERROR_INVALID_PARAMETER naming its path under @c band; an
/// undeclared key is refused with the sorted list of accepted keys
/// (`unknown key band.gain (expected attackMs, …, type)`); keys starting with
/// @c $ or @c x- are ignored.
/// @c detectorDelayMs delays the detector's view of the signal, so a larger
/// value makes the band react later; it is not look-ahead and adds no latency
/// to the audio path.
/// @c phase == naturalPhase forces @c coeffMode = vicanek for the band. Vicanek
/// has no Q/S parameter, so @c q is ignored on lowShelf and highShelf, though it
/// is still stored and read back verbatim; peak, pass and notch bands honour
/// @c q in both coefficient modes.
SonareError sonare_eq_set_band(SonareEq* eq, int index, const char* band_json);
/// @brief Removes all configured bands and restores zero-latency processing.
void sonare_eq_clear(SonareEq* eq);
/// @brief Sets the global phase mode.
/// @param mode One of @c SONARE_EQ_PHASE_ZERO_LATENCY,
/// @c SONARE_EQ_PHASE_NATURAL, or @c SONARE_EQ_PHASE_LINEAR.
SonareError sonare_eq_set_phase_mode(SonareEq* eq, int mode);
/// @brief Configures bands that match @p source to @p reference, each buffer at its own length
///        and rate.
/// @details A @p reference at another rate is resampled onto @p sample_rate before its spectrum
/// is taken; equal rates take no resample pass. @p max_bands must be in
/// [1, SONARE_EQ_MAX_BANDS].
SonareError sonare_eq_match(SonareEq* eq, const float* source, size_t source_length,
                            int sample_rate, const float* reference, size_t reference_length,
                            int reference_sample_rate, int max_bands);
/// @brief Enables or disables automatic output-gain compensation. Accepts NULL.
void sonare_eq_set_auto_gain(SonareEq* eq, int enabled);
/// @brief Returns the automatic gain applied by the latest process call, or zero for NULL.
float sonare_eq_last_auto_gain_db(const SonareEq* eq);
/// @brief Sets the finite multiplier for all configured band gains, in [0, 2].
SonareError sonare_eq_set_gain_scale(SonareEq* eq, float scale);
/// @brief Sets the final output gain in dB.
SonareError sonare_eq_set_output_gain_db(SonareEq* eq, float gain_db);
/// @brief Sets final output pan in [-1, 1].
SonareError sonare_eq_set_output_pan(SonareEq* eq, float pan);
/// @brief Returns processing latency in samples, or zero for NULL.
int sonare_eq_latency_samples(const SonareEq* eq);
/// @brief Reports the largest block @ref sonare_eq_process accepts: the @p max_block_size given
///        at creation, or the library default when 0 was given.
/// @details @p out_max_block_size is written 0 first.
SonareError sonare_eq_max_block_size(const SonareEq* eq, int* out_max_block_size);
/// @brief Number of blocks in which the equalizer discarded recursive state
///        because a non-finite value had reached it.
/// @details Advisory telemetry, and the only thing that separates a degraded
///   EQ from a clean one. A discard returns the affected filter cells to their
///   post-reset value, so the EQ recovers in silence and the output stays
///   finite and in range while carrying samples unrelated to the input;
///   nothing else reports that this happened.
///   The count covers every IIR plane the band layout uses -- stereo, per
///   channel, and mid/side -- together with the automatic output gain and the
///   detector state the dynamic bands drive. Linear-phase bands are not
///   included and have nothing to include: an FIR keeps no recursive state, so
///   a non-finite sample leaves its history on its own.
///   The unit is one processed block, never a channel and never a plane, so a
///   stereo block that discards on both adds one and the number does not depend
///   on a dimension the caller did not choose. Cumulative since the handle was
///   created and never cleared, so two readings bracket a span of audio.
///   Returns @c SONARE_ERROR_INVALID_PARAMETER if eq or out_count is NULL.
///   A supplied count is set to zero on failure. Realtime-safe.
SonareError sonare_eq_non_finite_discard_count(const SonareEq* eq, size_t* out_count);
/// @brief Sets an external detector sidechain for dynamic bands.
/// @details @p num_samples must not exceed the next @ref sonare_eq_process
/// block; a shorter key (including zero samples) stays bound and reads as
/// silence past its end. A zero @p num_channels clears the key. It is used only
/// by bands with @c externalSidechain enabled.
///
/// BORROWED, NOT COPIED. The @p channels pointer array and every buffer it
/// names must outlive the next @ref sonare_eq_process call and must not be
/// freed, reallocated or moved until @ref sonare_eq_clear_sidechain or another
/// @ref sonare_eq_set_sidechain replaces them; the processor dereferences them
/// on the audio thread. This is the same borrow contract
/// @ref sonare_engine_set_capture_buffer states in sonare_c_engine.h.
SonareError sonare_eq_set_sidechain(SonareEq* eq, const float* const* channels, int num_channels,
                                    int num_samples);
/// @brief Clears the external sidechain. Accepts NULL.
void sonare_eq_clear_sidechain(SonareEq* eq);
/// @brief Processes one in-place planar audio block.
/// @details @p num_samples must not exceed the @p max_block_size supplied to
/// @ref sonare_eq_create; all @p channels must contain @p num_samples frames.
SonareError sonare_eq_process(SonareEq* eq, float* const* channels, int num_channels,
                              int num_samples);
/// @brief Copies the latest waveform, per-band gain, magnitude profile, and
/// meter snapshot to @p out.
/// @details Refreshed by every @ref sonare_eq_process call; see
/// @ref SonareEqSnapshot for what each field holds.
SonareError sonare_eq_spectrum(const SonareEq* eq, SonareEqSnapshot* out);
/// @brief Writes the composite magnitude of the equalizer's bands, in dB, at
/// each of @p count frequencies.
/// @details The curve to draw over an analyzer. Built from the same coefficient
/// design, tilt expansion and cut-slope cascade the audio path uses, so it
/// states what the equalizer does rather than what its settings look like, and
/// it carries the output gain, the gain scale, and whatever each dynamic band is
/// applying at the moment of the call. Disabled, bypassed and — when anything is
/// soloed — unsoloed bands drop out, and a soloed band is drawn as the band pass
/// it is heard as. Linear-phase bands are included: the phase mode changes the
/// phase, not the magnitude.
/// @param placement Which signal path the curve is for: 0 Stereo, 1 Left,
/// 2 Right, 3 Mid, 4 Side. A band placed on Stereo is on every path; one placed
/// elsewhere appears only on its own, a mid band having no per-channel magnitude
/// to fold into a left or right curve.
/// @param frequencies_hz @p count frequencies in [0 Hz, Nyquist]. Every value must be
/// finite; an invalid value is refused by its index before @p out_db is written.
/// @param out_db Receives @p count values; may alias nothing else.
SonareError sonare_eq_magnitude_response(const SonareEq* eq, int placement,
                                         const float* frequencies_hz, size_t count, float* out_db);

/// @brief Releases the audio of a @ref SonareMasteringResult and empties it. NULL is a no-op.
void sonare_free_mastering_result(SonareMasteringResult* result);
/// @brief Releases both channels of a @ref SonareMasteringStereoResult and empties it.
/// @details NULL is a no-op.
void sonare_free_mastering_stereo_result(SonareMasteringStereoResult* result);
/// @brief Releases the audio, stage identifiers and gain-reduction arrays of a
///        @ref SonareMasteringChainResult and empties it.
/// @details NULL is a no-op.
void sonare_free_mastering_chain_result(SonareMasteringChainResult* result);
/// @brief Releases both channels, stage identifiers and gain-reduction arrays of a
///        @ref SonareMasteringChainStereoResult and empties it.
/// @details NULL is a no-op.
void sonare_free_mastering_chain_stereo_result(SonareMasteringChainStereoResult* result);

// ----------------------------------------------------------------------------
// Streaming mastering chain
// ----------------------------------------------------------------------------

/// @brief Opaque streaming mastering chain handle.
typedef struct SonareStreamingMasteringChain SonareStreamingMasteringChain;

/// @brief Options for @ref sonare_streaming_mastering_chain_create. Start from
///        @ref sonare_streaming_mastering_chain_options_init.
typedef struct {
  /// Size of this struct in bytes, written by @ref sonare_streaming_mastering_chain_options_init.
  uint32_t struct_size;
  /// Static gain (dB) applied per block before the loudness stage's true-peak limiter, measured
  /// at the loudness stage's input (@ref sonare_streaming_loudness_gain returns it). NaN (the
  /// default) is no gain: the loudness stage's limiter still runs. The streaming chain cannot
  /// measure whole-signal integrated LUFS, so a loudness target takes effect only through this.
  float loudness_static_gain_db;
  /// True peak (dBTP) of the loudness stage's input the static gain was computed for. When
  /// given, the static gain is clamped to `(ceiling_dbtp - peak_dbtp) +
  /// max(max_limiter_gain_reduction_db, 0)`, the clamp the offline chain applies, so the
  /// preview does not overdrive the loudness limiter. NaN (the default) applies the static gain
  /// verbatim.
  float loudness_static_gain_peak_dbtp;
} SonareStreamingMasteringChainOptions;

/// @brief Writes the defaults and @c struct_size into @p options; a NULL @p options is ignored.
void sonare_streaming_mastering_chain_options_init(SonareStreamingMasteringChainOptions* options);

/// @brief Create a streaming chain from a configuration object.
/// @param config_json NULL for the streaming chain's defaults, or one JSON object over them with
///   the keys @ref sonare_master_audio takes as overrides. Invalid configuration returns
///   @c SONARE_ERROR_INVALID_PARAMETER with the refused path under @c config.
/// @details A stage or estimator unavailable for streaming returns @c SONARE_ERROR_NOT_SUPPORTED.
///   A config enabling loudness applies the static gain in @p options, or no gain when it is NaN.
/// @param options NULL for the defaults (@ref sonare_streaming_mastering_chain_options_init).
/// @param out Receives the handle on success, NULL on failure; destroy with
///        @ref sonare_streaming_mastering_chain_destroy, which must be called exactly once.
/// @return SONARE_OK, or the error code describing the failure.
SonareError sonare_streaming_mastering_chain_create(
    const char* config_json, const SonareStreamingMasteringChainOptions* options,
    SonareStreamingMasteringChain** out);

/// @brief Prepare with sample rate, max block size, and channel count (1 or 2).
/// @details @p max_block_size 0 selects the library default (128 frames); a negative value
///          is refused with SONARE_ERROR_INVALID_PARAMETER. A failed prepare preserves any
///          previously prepared chain.
SonareError sonare_streaming_mastering_chain_prepare(SonareStreamingMasteringChain* handle,
                                                     int sample_rate, int max_block_size,
                                                     int num_channels);

/// @brief Process one mono block in place. @p samples length must be <= max_block_size.
/// @details A @p num_samples above the prepared max block size returns
/// SONARE_ERROR_INVALID_PARAMETER, and a chain that has never been prepared
/// returns SONARE_ERROR_INVALID_STATE, in both cases without reading @p samples
/// at all. A zero @p num_samples is a no-op success.
SonareError sonare_streaming_mastering_chain_process_mono(SonareStreamingMasteringChain* handle,
                                                          float* samples, size_t num_samples);

/// @brief Process one stereo block in place. @p left, @p right same length.
/// @details Same block-size and prepared-state rejections as
/// @ref sonare_streaming_mastering_chain_process_mono.
SonareError sonare_streaming_mastering_chain_process_stereo(SonareStreamingMasteringChain* handle,
                                                            float* left, float* right,
                                                            size_t num_samples);

/// @brief Emit delayed audio and finite processor tails after the final mono
/// input block.
/// @param capacity Maximum samples available in @p samples (must not exceed the
///        max block size supplied to prepare).
/// @param samples_written Receives the number of samples written. Call again
///        until it receives zero.
/// @details The first emitted samples include @ref
/// sonare_streaming_mastering_chain_latency_samples leading delayed samples.
/// Concatenate process and flush output, then discard that many leading samples
/// when a time-aligned result is required. A zero-capacity call on a prepared mono chain
/// succeeds with @p samples_written set to zero. A nonempty call with an unbounded processor
/// tail returns @c SONARE_ERROR_NOT_SUPPORTED, sets @p samples_written to zero,
/// and leaves the output buffer unchanged. To generate a chosen finite duration
/// in that case, pass a bounded number of silent blocks to
/// @ref sonare_streaming_mastering_chain_process_mono.
SonareError sonare_streaming_mastering_chain_flush_mono(SonareStreamingMasteringChain* handle,
                                                        float* samples, size_t capacity,
                                                        size_t* samples_written);

/// @brief Stereo counterpart of @ref sonare_streaming_mastering_chain_flush_mono.
/// @details Requires a prepared stereo chain, including for zero capacity.
/// Has the same finite-tail and zero-capacity behavior as the mono entry. To generate a
///          chosen finite duration for an unbounded tail, pass silent blocks to
///          @ref sonare_streaming_mastering_chain_process_stereo.
SonareError sonare_streaming_mastering_chain_flush_stereo(SonareStreamingMasteringChain* handle,
                                                          float* left, float* right,
                                                          size_t capacity, size_t* samples_written);

/// @brief Reset processor state without rebuilding.
SonareError sonare_streaming_mastering_chain_reset(SonareStreamingMasteringChain* handle);

/// @brief Change one realtime-safe parameter of an enabled, prepared stage.
/// @details key uses the chain's full dot notation, for example
/// "maximizer.truePeakLimiter.ceilingDbtp". Calls must be serialized with processing,
/// flushing, reset and prepare, at a block boundary. Existing DSP instances and
/// audio history are retained. Structural, disabled-stage and unknown parameters
/// are rejected before mutation. Realtime-safe does not guarantee a click-free
/// transition for every processor parameter. The multiband stage takes
/// "dynamics.multibandComp.bands.<i>.{thresholdDb,ratio,attackMs,releaseMs,makeupGainDb}"
/// for every band; its cutoffs, slope, mode, kernel and band count are structural.
SonareError sonare_streaming_mastering_chain_set_parameter(SonareStreamingMasteringChain* handle,
                                                           const char* key, double value);

/// @brief Returns total latency in samples (0 if not prepared).
int sonare_streaming_mastering_chain_latency_samples(const SonareStreamingMasteringChain* handle);

/// @brief Reports the largest block the process and flush entries accept: the prepared
///        @p max_block_size, or the library default when 0 was passed.
/// @details @p out_max_block_size is written 0 first, and stays 0 before the handle is prepared.
SonareError sonare_streaming_mastering_chain_max_block_size(
    const SonareStreamingMasteringChain* handle, int* out_max_block_size);

/// @brief Returns the realized stage names in processing order, separated by
///        '\n' (empty string when @p handle is NULL or the chain has not been
///        prepared yet — stage selection happens in
///        @ref sonare_streaming_mastering_chain_prepare, since stereo-only
///        stages depend on the channel count).
/// @details For tools/UIs that want to introspect which stages a config
///   actually realizes. The returned pointer is thread-local valid only until
///   the next API call on the same thread; the caller must NOT free it.
const char* sonare_streaming_mastering_chain_stage_names(
    const SonareStreamingMasteringChain* handle);

/// @brief Number of samples the chain's stages replaced with a finite in-domain
///        one, keeping the output finite and in range.
/// @details A non-finite sample supplied by the caller is rejected before any
///   stage runs, so a replacement is always of a value a stage itself produced.
///
///   Only the true-peak limiters replace anything, so with the maximizer's
///   limiter and the loudness stage both disabled a zero here means no stage was
///   able to replace anything rather than that nothing needed replacing.
///
///   Aggregated over every substituting stage, so a caller learns it happened
///   without having to ask which stage produced it. Cumulative over every block
///   since @ref sonare_streaming_mastering_chain_prepare, which rebuilds the
///   stages and so clears it. Realtime-safe.
/// @param out_count Receives the count; must not be NULL.
SonareError sonare_streaming_mastering_chain_non_finite_substitution_count(
    const SonareStreamingMasteringChain* handle, size_t* out_count);
/// @brief Processing calls in which a stage discarded its own recursive state
///        because a non-finite value had reached it.
/// @details The companion to
///   @ref sonare_streaming_mastering_chain_non_finite_substitution_count, and
///   not the same measurement: that one counts SAMPLES a stage replaced and so
///   sums across stages, while a discard is a whole stage returning to its
///   post-reset value and is counted once per call however many stages did it.
///   A stage may run more than once per call, which is why the number is a
///   delta over the call and never a sum.
///
///   Non-finite input is rejected before any stage runs, so what a stage
///   discards is always state it produced itself -- a finite sample large
///   enough to overflow inside a filter, most often. Unlike the substitution
///   count every stage can contribute, so a zero here means no stage discarded
///   rather than that none could.
///
///   Both process and flush entries count, since a flush drives the same
///   stages. Cumulative since
///   @ref sonare_streaming_mastering_chain_prepare, which clears it, so the two
///   counters on one handle share an epoch.
///   @ref sonare_streaming_mastering_chain_reset returns the stages' audio state
///   but neither count: the numbers describe what has happened, which resetting
///   does not undo. Realtime-safe.
/// @param out_count Receives the count, or zero on failure; must not be NULL.
SonareError sonare_streaming_mastering_chain_non_finite_discard_count(
    const SonareStreamingMasteringChain* handle, size_t* out_count);

/// @brief Destroy and free the handle.
void sonare_streaming_mastering_chain_destroy(SonareStreamingMasteringChain* handle);

// ----------------------------------------------------------------------------
// Mastering: offline repair processors (declick, denoise_classical)
// ----------------------------------------------------------------------------

// Algorithm modes for sonare_mastering_repair_denoise_classical.
#define SONARE_DENOISE_MODE_LOG_MMSE 0              ///< Ephraim-Malah LSA (1985)
#define SONARE_DENOISE_MODE_MMSE_STSA 1             ///< Ephraim-Malah STSA (1984)
#define SONARE_DENOISE_MODE_SPECTRAL_SUBTRACTION 2  ///< Berouti spectral subtraction (1979)

// Noise PSD estimators for sonare_mastering_repair_denoise_classical.
#define SONARE_DENOISE_NOISE_ESTIMATOR_QUANTILE 0  ///< Quietest-frames quantile
#define SONARE_DENOISE_NOISE_ESTIMATOR_MCRA 1      ///< Minimum-controlled recursive averaging
#define SONARE_DENOISE_NOISE_ESTIMATOR_IMCRA 2     ///< Improved MCRA with SPP gating
/// Speech-presence-probability PSD; tracks no minima, so carries no minimum-statistics correction.
#define SONARE_DENOISE_NOISE_ESTIMATOR_SPP \
  3  // Speech-presence-probability PSD,
     // tracking no minima and so carrying
     // no minimum-statistics bias correction

/// @brief Flat POD mirror of @c mastering::repair::DeclickConfig.
/// @details Pass NULL to @ref sonare_mastering_repair_declick to use library defaults.
typedef struct {
  uint32_t struct_size;      ///< sizeof of this struct; set by sonare_declick_config_init.
  float threshold;           ///< amplitude threshold vs LPC prediction (default 0.8)
  float neighbor_ratio;      ///< ratio vs neighbour amplitude (default 4.0)
  size_t max_click_samples;  ///< max click run length in samples (default 8)
  int lpc_order;             ///< LPC order used for prediction (default 20)
  float residual_ratio;      ///< residual / signal threshold (default 8.0)
} SonareDeclickConfig;

/// @brief With mastering support enabled, writes the library defaults and @c sizeof(*config)
///        to @p config. Without mastering support, it zeroes the fields and sets @c struct_size.
///        A NULL @p config is ignored.
void sonare_declick_config_init(SonareDeclickConfig* config);

/// @brief Flat POD mirror of @c mastering::repair::DenoiseClassicalConfig.
/// @details Pass NULL to @ref sonare_mastering_repair_denoise_classical to use library
///          defaults. The library validates @c n_fft (must be a power of two) and
///          @c hop_length (in (0, n_fft / 2]); other fields are clamped by the underlying
///          processor.
typedef struct {
  uint32_t struct_size;    ///< sizeof of this struct; set by sonare_denoise_classical_config_init.
  int mode;                ///< SONARE_DENOISE_MODE_* (default LOG_MMSE)
  int noise_estimator;     ///< SONARE_DENOISE_NOISE_ESTIMATOR_* (default QUANTILE)
  int n_fft;               ///< STFT size (default 1024, power of two)
  size_t hop_length;       ///< hop in samples (default 256)
  float dd_alpha;          ///< decision-directed SNR smoothing (default 0.98)
  float reduction_db;      ///< deepest attenuation in dB, >= 0 (default 26)
  float over_subtraction;  ///< Berouti alpha (SpectralSubtraction only; default 2)
  float spectral_floor;    ///< Berouti beta (SpectralSubtraction only; default 0.05)
  float noise_estimation_quantile;  ///< noise-only frame fraction (default 0.1)
  int speech_presence_gain;         ///< 0/1 (default 1)
  int gain_smoothing;               ///< 0/1 (default 1)
} SonareDenoiseClassicalConfig;

/// @brief With mastering support enabled, writes the library defaults and @c sizeof(*config)
///        to @p config. Without mastering support, it zeroes the fields and sets @c struct_size.
///        A NULL @p config is ignored.
void sonare_denoise_classical_config_init(SonareDenoiseClassicalConfig* config);

/// @brief Flat POD mirror of @c mastering::repair::ClickDetection. Counts runs,
///        not samples.
typedef struct {
  size_t count;                ///< runs meeting the repair criteria whose steepest
                               ///< edge also stands well above the level beside
                               ///< them; a run inside a drum hit is not counted
  size_t rejected;             ///< runs the criteria excluded as outliers
  size_t longest_run_samples;  ///< over the counted runs
  float per_second;            ///< count divided by the input duration
} SonareClickDetection;

/// @brief Measures clicks without repairing.
/// @details Runs the same LPC analysis the repair runs, so a run counted here is
///   one the repair would act on; a cheaper threshold-only scan would report runs
///   it leaves alone. The repair also acts on runs inside a transient, which are
///   not counted here.
/// @param samples Nonempty input buffer.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_detect_clicks(const float* samples, size_t length,
                                                  int sample_rate,
                                                  const SonareDeclickConfig* config,
                                                  SonareClickDetection* out);

/// @brief What one channel's declick pass found and what it did to it.
/// @details A large @c detected.rejected says the configured run length or
///   neighbour ratio is too tight for this material, not that the material is
///   clean.
typedef struct {
  SonareClickDetection detected;  ///< this channel's own analysis of the input
  size_t repaired_runs;           ///< runs interpolated, including runs inside a
                                  ///< transient that detected.count leaves out
  size_t repaired_samples;        ///< samples overwritten by interpolation
  size_t linked_runs;             ///< of repaired_runs, those this channel's own
                                  ///< detection did not produce; always 0 from
                                  ///< the mono entry point
  int lpc_model_used;             ///< 0 when the input was too short for lpc_order,
                                  ///< which reduces every fill to linear
} SonareDeclickReport;

/// @brief A declicked stereo pair and what each channel's pass did.
/// @details @c left and @c right are heap-allocated; release the pair with
///   @ref sonare_free_declick_stereo_result.
typedef struct {
  float* left;                       ///< Declicked left channel, heap-allocated.
  float* right;                      ///< Declicked right channel, heap-allocated.
  size_t length;                     ///< Samples per channel.
  SonareDeclickReport left_report;   ///< What the left channel's own pass found and repaired.
  SonareDeclickReport right_report;  ///< What the right channel's own pass found and repaired.
} SonareDeclickStereoResult;

/// @brief Declicks a stereo pair, repairing the union of both channels' runs.
/// @details A common-mode click repaired on one side only moves the image, so a
///   run either channel selects is repaired in both. Only the selection is
///   shared: each channel's fill comes from its own samples and its own model,
///   which is why the two reports can differ. Merged runs can leave a repaired
///   region longer than @c max_click_samples -- that cap governs what may be
///   selected, not how far a selection reaches once both channels agree.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_declick_stereo(const float* left, const float* right,
                                                   size_t length, int sample_rate,
                                                   const SonareDeclickConfig* config,
                                                   SonareDeclickStereoResult* out);

/// @brief Release both channels of a @ref SonareDeclickStereoResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_declick_stereo_result(SonareDeclickStereoResult* result);

/// @brief A repaired mono buffer and the report of the pass that produced it.
/// @details @c samples is heap-allocated; release it with
///   @ref sonare_free_declick_result.
typedef struct {
  float* samples;              ///< Repaired audio, heap-allocated.
  size_t length;               ///< Length in samples.
  SonareDeclickReport report;  ///< What the pass found and repaired.
} SonareDeclickResult;

/// @brief Offline LPC-based declicker.
/// @details @c out->samples is heap-allocated; release it with @ref sonare_free_declick_result.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_declick(const float* samples, size_t length, int sample_rate,
                                            const SonareDeclickConfig* config,
                                            SonareDeclickResult* out);

/// @brief Release the samples of a @ref SonareDeclickResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_declick_result(SonareDeclickResult* result);

/// Bands a denoise noise floor is reported in, and the capacity of
/// SonareNoiseDetection::band_floor_dbfs. A geometric grid from 20 Hz to Nyquist,
/// the same axis the mastering report's band_energy_delta_db uses.
#define SONARE_REPAIR_NOISE_BAND_COUNT 32

/// Indices sonare_mastering_repair_noise_band_bins writes: the first bin of every
/// band plus the one-past-the-end bin of the last.
#define SONARE_REPAIR_NOISE_BAND_EDGE_COUNT (SONARE_REPAIR_NOISE_BAND_COUNT + 1)

/// @brief Flat POD mirror of @c mastering::repair::NoiseDetection.
/// @details These are absolute levels, which makes them the one part of a stereo
///   denoise report that depends on how many channels were passed: the estimator
///   runs on the channel-summed power, so two identical channels read about 3 dB
///   above the same material through the mono entry point. Compare a stereo floor
///   against another stereo floor, never against a mono one.
///   A band no analysis bin lands in (the lowest bands of a short n_fft) has no
///   level and is left out, so only the first @c band_count entries of the two
///   arrays are meaningful; the entries after them are zero and are not levels.
typedef struct {
  float floor_dbfs;   ///< broadband estimated noise floor; NaN when not measured
  size_t band_count;  ///< bands that carry a level, in [0, SONARE_REPAIR_NOISE_BAND_COUNT]
  /// Level of each measured band, low to high; [0, band_count) is valid.
  float band_floor_dbfs[SONARE_REPAIR_NOISE_BAND_COUNT];
  /// Band index, in [0, SONARE_REPAIR_NOISE_BAND_COUNT), of each level, ascending.
  int32_t band_floor_band[SONARE_REPAIR_NOISE_BAND_COUNT];
} SonareNoiseDetection;

/// @brief Measures the noise floor without denoising.
/// @details Runs the STFT and the configured noise estimator -- the two stages the
///   repair runs -- and stops before the gain mask, which is why the attenuation
///   figures live on @ref SonareDenoiseReport rather than here. A buffer shorter
///   than @c config.n_fft is padded for analysis, as the repair pads it.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_detect_noise_floor(const float* samples, size_t length,
                                                       int sample_rate,
                                                       const SonareDenoiseClassicalConfig* config,
                                                       SonareNoiseDetection* out);

/// @brief Bin boundaries of the grid @c SonareNoiseDetection::band_floor_dbfs is
///        reported on.
/// @details Band @c k covers the one-sided STFT bins @c [out_bins[k], out_bins[k+1]),
///   and bin @c b sits at @c b * sample_rate / n_fft Hz. The geometric edges are
///   rounded to bins, so a band narrower than the bin spacing comes out empty --
///   @c out_bins[k] equals @c out_bins[k+1]. The detector omits an empty band.
///   A measured band with zero energy has a level of negative infinity.
///
///   @c SonareMasteringReport::band_energy_delta_db shares these 32 cells but not
///   these bins: it samples each cell's centre out of a long-term spectrum rather
///   than aggregating STFT bins, so it has no bin-narrower-than-a-band case.
/// @param n_fft FFT size the bins belong to; any positive power of two.
///   The grid calculation has no dependency on the detector configuration.
/// @param sample_rate Sample rate the bins belong to; positive.
/// @param out_bins Receives @c SONARE_REPAIR_NOISE_BAND_EDGE_COUNT indices, low to
///   high. Zeroed before a rejected call returns.
SonareError sonare_mastering_repair_noise_band_bins(int n_fft, int sample_rate, int* out_bins);

/// @brief What a denoise pass found and what it removed.
typedef struct {
  SonareNoiseDetection detected;  ///< analysis of the input, before the mask
  float mean_reduction_db;        ///< mean attenuation the gain mask applied. Zero
                                  ///< reads the same whether the mask was
                                  ///< transparent or no mask ran at all
  float max_reduction_db;         ///< deepest attenuation any cell applied; at
                                  ///< config.reduction_db the floor set the depth
  float floor_limited_fraction;   ///< cells sitting on that floor. Always 0 for
                                  ///< SONARE_DENOISE_MODE_SPECTRAL_SUBTRACTION,
                                  ///< which floors on spectral_floor instead, so 0
                                  ///< from that mode is the mode and not a
                                  ///< measurement
} SonareDenoiseReport;

/// @brief A denoised stereo pair and the one mask that produced it.
/// @details @c left and @c right are heap-allocated; release the pair with
///   @ref sonare_free_denoise_stereo_result.
typedef struct {
  float* left;                 ///< Denoised left channel, heap-allocated.
  float* right;                ///< Denoised right channel, heap-allocated.
  size_t length;               ///< Samples per channel.
  SonareDenoiseReport report;  ///< The one report for the channel-linked mask.
} SonareDenoiseStereoResult;

/// @brief Denoises a stereo pair with one channel-linked gain mask.
/// @details The mask is built from the channel-summed power and applied unchanged
///   to both channels, so the pass cannot move an interchannel level or phase
///   difference. That is also why there is one report rather than one per
///   channel: a pair would be two copies of one measurement and would read as
///   though the two could differ.
///
///   An input shorter than @c config->n_fft is padded for analysis and the output
///   trimmed back to @p length, as the dereverb pair does.
///
///   Which config fields are live depends on @c mode: @c over_subtraction and
///   @c spectral_floor are read only by SONARE_DENOISE_MODE_SPECTRAL_SUBTRACTION,
///   and @c speech_presence_gain and @c gain_smoothing only by the other two, so
///   at the default mode the first pair does nothing.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_denoise_classical_stereo(
    const float* left, const float* right, size_t length, int sample_rate,
    const SonareDenoiseClassicalConfig* config, SonareDenoiseStereoResult* out);

/// @brief Release both channels of a @ref SonareDenoiseStereoResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_denoise_stereo_result(SonareDenoiseStereoResult* result);

/// @brief A repaired mono buffer and the report of the pass that produced it.
/// @details @c samples is heap-allocated; release it with
///   @ref sonare_free_denoise_result.
typedef struct {
  float* samples;              ///< Denoised audio, heap-allocated.
  size_t length;               ///< Length in samples.
  SonareDenoiseReport report;  ///< What the pass found and removed.
} SonareDenoiseResult;

/// @brief Offline STFT-domain classical denoiser
///        (LogMMSE / MMSE-STSA / SpectralSubtraction).
/// @details @c out->samples is heap-allocated; release it with @ref sonare_free_denoise_result. An
///   input shorter than @c config->n_fft is padded for analysis and the output
///   trimmed back to @p length.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_denoise_classical(const float* samples, size_t length,
                                                      int sample_rate,
                                                      const SonareDenoiseClassicalConfig* config,
                                                      SonareDenoiseResult* out);

/// @brief Release the samples of a @ref SonareDenoiseResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_denoise_result(SonareDenoiseResult* result);

/// @brief The channels of a channel-linked denoise pass and the one report they share.
/// @details @c channels and every plane in it are heap-allocated; release with
///   @ref sonare_free_denoise_linked_result.
typedef struct {
  float** channels;     ///< @c num_channels planes of @c length samples each, heap-allocated.
  size_t num_channels;  ///< Number of channels.
  size_t length;        ///< Samples per channel.
  SonareDenoiseReport report;  ///< The one report for the channel-linked mask.
} SonareDenoiseLinkedResult;

/// @brief Denoises any number of channels with one channel-linked gain mask.
/// @details The N-channel form of
///   @ref sonare_mastering_repair_denoise_classical_stereo, carrying the same
///   guarantee for the whole set: one mask over the channel-summed power, applied
///   unchanged to every channel, so no interchannel level or phase difference
///   moves however many channels there are. A @p num_channels of 1 reproduces
///   @ref sonare_mastering_repair_denoise_classical bit for bit.
///
///   An input shorter than @c config->n_fft is padded for analysis and the output
///   trimmed back to @p length, as the dereverb entry does.
///
///   @ref SonareNoiseDetection carries absolute levels, and they are the SET's:
///   the floor is referred to the summed mean square of every channel, so the
///   same material as a pair reads about 3 dB above the same material as one
///   channel. The attenuation figures on @ref SonareDenoiseReport are fractions
///   and do not move.
/// @param channels @p num_channels buffers of @p length samples each; none NULL.
/// @param num_channels Number of channels; at least one.
/// @param length Samples per channel. One length for the set: the C form has no
///        way to express the disagreement the core rejects.
/// @param sample_rate Sample rate in Hz, shared by every channel.
/// @param config Pass NULL to use library defaults.
/// @param out Receives the channels and the one report the set shares;
///        release with @ref sonare_free_denoise_linked_result.
SonareError sonare_mastering_repair_denoise_classical_linked(
    const float* const* channels, size_t num_channels, size_t length, int sample_rate,
    const SonareDenoiseClassicalConfig* config, SonareDenoiseLinkedResult* out);

/// @brief Release every channel of a @ref SonareDenoiseLinkedResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_denoise_linked_result(SonareDenoiseLinkedResult* result);

/// @brief Flat POD mirror of @c mastering::repair::DeclipConfig.
typedef struct {
  uint32_t struct_size;     ///< sizeof of this struct; set by sonare_declip_config_init.
  float clip_threshold_db;  ///< level in dBFS at or above which a sample counts as clipped
                            ///< (default 20*log10(0.98), about -0.175 dBFS)
  int lpc_order;            ///< LPC order used for prediction (default 36)
  int iterations;           ///< LPC reconstruction iterations (default 2)
  /// 1 links the channels of a multichannel entry point: each channel repairs every
  /// run any channel clipped that it has at least one clipped sample in, so their
  /// repair errors agree, at the cost of re-estimating unclipped samples in the
  /// quieter channel; use on near-mono material. 0 (default): each channel repairs
  /// its own runs. Other values are refused, and so is 1 on the mono entry point.
  int32_t link_channels;
} SonareDeclipConfig;

/// @brief With mastering support enabled, writes the library defaults and @c sizeof(*config)
///        to @p config. Without mastering support, it zeroes the fields and sets @c struct_size.
///        A NULL @p config is ignored.
void sonare_declip_config_init(SonareDeclipConfig* config);

/// @brief Flat POD mirror of @c mastering::repair::ClipDetection.
typedef struct {
  size_t clipped_samples;      ///< samples at or past clip_threshold_db
  float clipped_ratio;         ///< clipped_samples divided by the input length
  size_t run_count;            ///< runs of consecutive clipped samples
  size_t longest_run_samples;  ///< a run past the 512-sample cap is left clipped
  /// Flat tops: runs of bit-identical samples at the channel's flat level (the
  /// largest run level once the two highest runs are set aside; candidates are
  /// at least -40 dBFS). These answer
  /// a different question from the four fields above, which are read against
  /// clip_threshold_db and therefore both count the apex of any waveform that
  /// reaches it and miss material clipped before it was attenuated.
  size_t flat_run_count;
  size_t longest_flat_run_samples;  ///< Longest flat-top run, in samples.
  size_t flat_sample_count;         ///< Samples inside the flat-top runs.
  float flat_level;  ///< magnitude the counted runs sit at (largest run level once the two
                     ///< highest runs are set aside); 0 when there are none
} SonareClipDetection;

/// @brief Measures clipping without repairing.
/// @details Counts samples at or past @c config.clip_threshold_db; no other config
///   field reaches the result, and @p sample_rate is validated without being read,
///   since no field here is a rate. The flat-top fields do not read
///   @c clip_threshold_db at all, so they report clipping that a later gain change
///   has carried below it -- and, in the other direction, do not fire on an
///   unclipped waveform whose peak merely reaches the threshold. A genuinely
///   flat-topped waveform, such as a square or pulse train, counts as clipped
///   here and cannot be told apart from it in the time domain. The reverse error
///   matters more: anything that moves samples independently erases a real flat
///   top, so zero is not proof the material was never clipped. Resampling and
///   lossy coding do it, and so does a stereo downmix -- detect each channel
///   before mixing them, not after.
/// @param samples Nonempty input buffer.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_detect_clipping(const float* samples, size_t length,
                                                    int sample_rate,
                                                    const SonareDeclipConfig* config,
                                                    SonareClipDetection* out);

/// @brief What one channel's declip pass found and what it did to it.
typedef struct {
  SonareClipDetection detected;   ///< this channel's own analysis of the input
  size_t lpc_reconstructed_runs;  ///< runs the solver filled
  size_t unreconstructed_runs;    ///< runs left as they were: past the 512-sample
                                  ///< gap cap, without a usable solve, or
                                  ///< reconstructed past threshold +20 dB
  size_t repaired_samples;        ///< samples of the reconstructed runs
  size_t linked_runs;             ///< of the repaired runs, those reaching past
                                  ///< this channel's own clipped samples because
                                  ///< the other channel's run was wider; always 0
                                  ///< unless link_channels is set on a
                                  ///< multichannel entry point
} SonareDeclipReport;

/// @brief A declipped stereo pair and what each channel's pass did.
/// @details @c left and @c right are heap-allocated; release the pair with
///   @ref sonare_free_declip_stereo_result.
typedef struct {
  float* left;                      ///< Declipped left channel, heap-allocated.
  float* right;                     ///< Declipped right channel, heap-allocated.
  size_t length;                    ///< Samples per channel.
  SonareDeclipReport left_report;   ///< What the left channel's own pass found and repaired.
  SonareDeclipReport right_report;  ///< What the right channel's own pass found and repaired.
} SonareDeclipStereoResult;

/// @brief Declips a stereo pair.
/// @details By default each channel reconstructs its own clipped runs and
///   leaves every sample it did not clip bit-identical. With
///   @c config.link_channels set, each channel reconstructs the whole of every
///   run either channel clipped that it has at least one clipped sample in, so
///   a plateau ending one sample apart on the two sides is repaired alike; a
///   channel with no clipped sample in a run is left untouched there.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_declip_stereo(const float* left, const float* right,
                                                  size_t length, int sample_rate,
                                                  const SonareDeclipConfig* config,
                                                  SonareDeclipStereoResult* out);

/// @brief Release both channels of a @ref SonareDeclipStereoResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_declip_stereo_result(SonareDeclipStereoResult* result);

/// @brief A repaired mono buffer and the report of the pass that produced it.
/// @details @c samples is heap-allocated; release it with
///   @ref sonare_free_declip_result.
typedef struct {
  float* samples;             ///< Repaired audio, heap-allocated.
  size_t length;              ///< Length in samples.
  SonareDeclipReport report;  ///< What the pass found and repaired.
} SonareDeclipResult;

/// @brief Offline LPC-based declipper.
/// @details @c out->samples is heap-allocated; release it with @ref sonare_free_declip_result.
///
/// Only clipped runs of at most 512 consecutive samples are reconstructed with the LPC
/// solver. The cap is a fixed sample count: it is not derived from @c lpc_order, from
/// @c sample_rate, or from any other field, so its duration depends on the rate
/// (~10.7 ms at 48 kHz), and it keeps the solver's dense matrices bounded by the cap
/// rather than by the input. A longer run, a run with no usable solve, and a run whose
/// reconstruction would rise more than 20 dB above the threshold are left clipped and
/// counted in @c unreconstructed_runs; the call still returns @c SONARE_OK.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_declip(const float* samples, size_t length, int sample_rate,
                                           const SonareDeclipConfig* config,
                                           SonareDeclipResult* out);

/// @brief Release the samples of a @ref SonareDeclipResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_declip_result(SonareDeclipResult* result);

// Algorithm modes for sonare_mastering_repair_decrackle.
/// Median filter replaces samples deviating from the local median.
#define SONARE_DECRACKLE_MODE_MEDIAN 0
/// Wavelet-domain shrinkage of detail coefficients.
#define SONARE_DECRACKLE_MODE_WAVELET_SHRINKAGE 1

/// @brief Flat POD mirror of @c mastering::repair::DecrackleConfig.
typedef struct {
  uint32_t struct_size;  ///< sizeof of this struct; set by sonare_decrackle_config_init.
  float threshold;       ///< crackle detection threshold (default 0.4)
  int mode;              ///< SONARE_DECRACKLE_MODE_* (default MEDIAN)
  int levels;            ///< wavelet decomposition levels (default 4)
} SonareDecrackleConfig;

/// @brief With mastering support enabled, writes the library defaults and @c sizeof(*config)
///        to @p config. Without mastering support, it zeroes the fields and sets @c struct_size.
///        A NULL @p config is ignored.
void sonare_decrackle_config_init(SonareDecrackleConfig* config);

/// @brief Flat POD mirror of @c mastering::repair::CrackleDetection.
/// @details Measured by the median criterion whatever mode is configured:
///   wavelet shrinkage removes crackle without ever deciding a sample is
///   crackle, so these counts do not describe what wavelet mode repaired.
///   A sample inside the broadband body of a drum hit is not counted: its
///   deviation must also stand well above the level of the few milliseconds
///   beside it.
typedef struct {
  size_t sample_count;    ///< samples deviating from the local median by more
                          ///< than threshold, above the transient level beside
                          ///< them
  float sample_fraction;  ///< sample_count divided by the input length
  float per_second;
} SonareCrackleDetection;

/// @brief Measures crackle without repairing.
/// @param samples Nonempty input buffer.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_detect_crackle(const float* samples, size_t length,
                                                   int sample_rate,
                                                   const SonareDecrackleConfig* config,
                                                   SonareCrackleDetection* out);

/// @brief What one channel's decrackle pass found and what it did to it.
/// @details The two modes report through different fields; the other mode's
///   fields read zero because that mode did not run, which the caller knows
///   from the config it passed rather than from the value.
typedef struct {
  SonareCrackleDetection detected;  ///< this channel's own analysis of the input
  size_t replaced_samples;          ///< median mode: samples the filter overwrote,
                                    ///< at least detected.sample_count since the
                                    ///< filter also acts inside the transients
                                    ///< the detector sets aside
  size_t detail_coefficients;       ///< wavelet mode: detail coefficients examined by
                                    ///< the unshifted pass, not by every pass the
                                    ///< mode averages
  size_t shrunk_coefficients;       ///< wavelet mode: of those, driven to zero
  float noise_sigma;                ///< wavelet mode: the MAD noise estimate that
                                    ///< set every level's threshold, which the
                                    ///< configured threshold only caps
} SonareDecrackleReport;

/// @brief A decrackled stereo pair and what each channel's pass did.
/// @details @c left and @c right are heap-allocated; release the pair with
///   @ref sonare_free_decrackle_stereo_result.
typedef struct {
  float* left;                         ///< Decrackled left channel, heap-allocated.
  float* right;                        ///< Decrackled right channel, heap-allocated.
  size_t length;                       ///< Samples per channel.
  SonareDecrackleReport left_report;   ///< What the left channel's own pass found and repaired.
  SonareDecrackleReport right_report;  ///< What the right channel's own pass found and repaired.
} SonareDecrackleStereoResult;

/// @brief Decrackles a stereo pair, each channel on its own.
/// @details Crackle is surface damage: the two channels carry different
///   scratches at different instants, so there is no common event for a shared
///   decision to agree about, and neither mode carries state across channels.
///   Unlike the declicker and the declipper, no run is ever widened to match
///   the other side and no report field counts such a widening.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_decrackle_stereo(const float* left, const float* right,
                                                     size_t length, int sample_rate,
                                                     const SonareDecrackleConfig* config,
                                                     SonareDecrackleStereoResult* out);

/// @brief Release both channels of a @ref SonareDecrackleStereoResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_decrackle_stereo_result(SonareDecrackleStereoResult* result);

/// @brief A repaired mono buffer and the report of the pass that produced it.
/// @details @c samples is heap-allocated; release it with
///   @ref sonare_free_decrackle_result.
typedef struct {
  float* samples;                ///< Repaired audio, heap-allocated.
  size_t length;                 ///< Length in samples.
  SonareDecrackleReport report;  ///< What the pass found and repaired.
} SonareDecrackleResult;

/// @brief Offline crackle suppressor (median or wavelet-shrinkage).
/// @details @c out->samples is heap-allocated; release it with @ref sonare_free_decrackle_result.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_decrackle(const float* samples, size_t length, int sample_rate,
                                              const SonareDecrackleConfig* config,
                                              SonareDecrackleResult* out);

/// @brief Release the samples of a @ref SonareDecrackleResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_decrackle_result(SonareDecrackleResult* result);

#define SONARE_DEHUM_MODE_SUBTRACT 0  ///< Subtracts the tracked harmonic series
#define SONARE_DEHUM_MODE_NOTCH 1     ///< Cascaded RBJ notches, hum or programme

/// @brief Flat POD mirror of @c mastering::repair::DehumConfig.
typedef struct {
  uint32_t struct_size;   ///< sizeof of this struct; set by sonare_dehum_config_init.
  float fundamental_hz;   ///< mains-hum fundamental (default 50 Hz)
  int harmonics;          ///< notch count including fundamental (default 4)
  float q;                ///< notch Q (default 20)
  int adaptive;           ///< 0/1; enable adaptive tracking (default 0)
  float search_range_hz;  ///< tracking search range in Hz (default 2); detection and adaptive
                          ///< tracking refuse a window missing [1 Hz, 0.49 x sample rate]
  float adaptation;       ///< tracking step size (default 0.25)
  int frame_size;         ///< analysis frame size (default 2048, must be >= 16)
  float pll_bandwidth;    ///< PLL bandwidth (default 0.01)
  int mode;               ///< SONARE_DEHUM_MODE_* (default SUBTRACT)
} SonareDehumConfig;

/// @brief With mastering support enabled, writes the library defaults and @c sizeof(*config)
///        to @p config. Without mastering support, it zeroes the fields and sets @c struct_size.
///        A NULL @p config is ignored.
void sonare_dehum_config_init(SonareDehumConfig* config);

/// Longest harmonic series a dehum pass tracks, and the length of
/// SonareHumDetection::harmonic_dbfs. 16 harmonics reach 800 Hz from a 50 Hz
/// fundamental, past where mains hum carries energy worth notching.
#define SONARE_DEHUM_MAX_HARMONICS 16

/// @brief Flat POD mirror of @c mastering::repair::HumDetection.
/// @details Always measured through the estimation path, whatever
///   @c SonareDehumConfig::adaptive says: the fixed path notches the configured
///   frequency without ever looking for hum, so a detector following the flag
///   would hand back its own input.
typedef struct {
  float fundamental_hz;          ///< tracked fundamental; the configured value
                                 ///< when adaptive tracking is off
  float fundamental_prominence;  ///< winning candidate's projected energy over the
                                 ///< median candidate, a linear energy ratio, not
                                 ///< dB; 1.0 means no peak: none was found, or the
                                 ///< winner was not a stationary line in at least
                                 ///< half the one-second frames (a repeating kick
                                 ///< reads 1.0). Not a lock flag
  int harmonics;                 ///< harmonics above the floor, 0 whenever
                                 ///< fundamental_prominence is 1.0; not necessarily
                                 ///< a contiguous run from the first
  float harmonic_dbfs[SONARE_DEHUM_MAX_HARMONICS];  ///< input level at each k*f0,
                                                    ///< k ascending. Measured for
                                                    ///< every k the sample rate
                                                    ///< carries, not only the
                                                    ///< notched ones; a k*f0 at or
                                                    ///< past Nyquist reads the dB
                                                    ///< floor because nothing is
                                                    ///< there to measure
} SonareHumDetection;

/// @brief Measures hum without filtering.
/// @param samples Nonempty input buffer.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_detect_hum(const float* samples, size_t length, int sample_rate,
                                               const SonareDehumConfig* config,
                                               SonareHumDetection* out);

/// @brief What one channel's dehum pass found and what it did to it.
typedef struct {
  SonareHumDetection detected;   ///< this channel's own analysis, before filtering
  int notched_harmonics;         ///< harmonics the cascade reached; fewer than
                                 ///< config.harmonics once k*f0 hits Nyquist
  float applied_fundamental_hz;  ///< frequency the last notch refresh used
  float fundamental_drift_hz;    ///< largest excursion of the tracked frequency
                                 ///< from the configured one. Zero without
                                 ///< adaptive tracking, which is the measurement
                                 ///< rather than an unset field. Bounded by
                                 ///< config.search_range_hz, and a hum inside a
                                 ///< narrow range drives it to that bound
                                 ///< exactly, so at small ranges the value
                                 ///< reports the range rather than the signal
} SonareDehumReport;

/// @brief A dehummed stereo pair and what each channel's pass did.
/// @details @c left and @c right are heap-allocated; release the pair with
///   @ref sonare_free_dehum_stereo_result.
typedef struct {
  float* left;                     ///< Dehummed left channel, heap-allocated.
  float* right;                    ///< Dehummed right channel, heap-allocated.
  size_t length;                   ///< Samples per channel.
  SonareDehumReport left_report;   ///< What the left channel's own pass found and repaired.
  SonareDehumReport right_report;  ///< What the right channel's own pass found and repaired.
} SonareDehumStereoResult;

/// @brief Dehums a stereo pair, sharing the tracked fundamental when tracking is on.
/// @details Mains hum is one physical source, so with @c config->adaptive set the
///   tracker reads the channel mean and both cascades follow the one frequency it
///   finds: tracking the channels apart would put the notches at two frequencies
///   differing by whatever each channel's programme material pulled its own search
///   to, an image shift the hum itself never had. Only the frequency is shared --
///   each channel keeps its own filter state, so neither channel's transient rings
///   through the other, and each report's @c detected measures that channel's own
///   input. With @c adaptive clear, which is the default, nothing is shared and
///   the two channels are filtered independently at the configured frequency.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_dehum_stereo(const float* left, const float* right,
                                                 size_t length, int sample_rate,
                                                 const SonareDehumConfig* config,
                                                 SonareDehumStereoResult* out);

/// @brief Release both channels of a @ref SonareDehumStereoResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_dehum_stereo_result(SonareDehumStereoResult* result);

/// @brief A repaired mono buffer and the report of the pass that produced it.
/// @details @c samples is heap-allocated; release it with
///   @ref sonare_free_dehum_result.
typedef struct {
  float* samples;            ///< Repaired audio, heap-allocated.
  size_t length;             ///< Length in samples.
  SonareDehumReport report;  ///< What the pass found and filtered.
} SonareDehumResult;

/// @brief Offline mains-hum remover (cascaded notch filters with optional PLL tracking).
/// @details @c out->samples is heap-allocated; release it with @ref sonare_free_dehum_result.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_dehum(const float* samples, size_t length, int sample_rate,
                                          const SonareDehumConfig* config, SonareDehumResult* out);

/// @brief Release the samples of a @ref SonareDehumResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_dehum_result(SonareDehumResult* result);

/// @brief Flat POD mirror of @c mastering::repair::DereverbClassicalConfig.
typedef struct {
  uint32_t struct_size;    ///< sizeof of this struct; set by sonare_dereverb_classical_config_init.
  float threshold;         ///< late-reverb detection threshold (default 0, no gate)
  float attenuation;       ///< suppression amount, linear (default 1, full)
  int n_fft;               ///< STFT size (default 1024, power of two)
  size_t hop_length;       ///< hop in samples, at most n_fft / 2 (default 256)
  float t60_sec;           ///< estimated T60 (default 0.4)
  float late_delay_ms;     ///< late-reverb onset relative to direct (default 50)
  float over_subtraction;  ///< Berouti alpha (default 1.0)
  float spectral_floor;    ///< Berouti beta (default 0.08)
  int wpe_enabled;         ///< 0/1; enable WPE pre-stage (default 0)
  int wpe_iterations;      ///< WPE EM iterations (default 2)
  int wpe_taps;            ///< WPE filter taps (default 3)
  float wpe_strength;      ///< WPE blend weight (default 0.7)
} SonareDereverbClassicalConfig;

/// @brief With mastering support enabled, writes the library defaults and @c sizeof(*config)
///        to @p config. Without mastering support, it zeroes the fields and sets @c struct_size.
///        A NULL @p config is ignored.
void sonare_dereverb_classical_config_init(SonareDereverbClassicalConfig* config);

/// @brief Flat POD mirror of @c mastering::repair::ReverbDetection.
/// @details NOT an ISO 3382 reverberation time: no Schroeder integration, no
///   noise-floor truncation, STFT bins rather than octave bands, and music is not
///   a free decay. Use @ref sonare_detect_acoustic for a graded RT60; this reports
///   what the module itself measured while deciding how much to subtract.
typedef struct {
  float late_decay_ratio_db;         ///< decay across the module's own late lag. Less
                                     ///< negative means the material sustains across it,
                                     ///< which a late tail does and a dry offset does not,
                                     ///< so a reverberant input reads HIGHER here than the
                                     ///< same material dry; read it only when
                                     ///< has_late_decay_ratio_db is set
  uint32_t has_late_decay_ratio_db;  ///< 1 when a cell pair above the power floor spanned
                                     ///< the lag; 0 (and the value 0) on silence or input
                                     ///< shorter than the lag
  float late_predictability;         ///< mean WPE predictor norm before the clamp; read it
                                     ///< only when has_late_predictability is set
  uint32_t has_late_predictability;  ///< 1 when the WPE stage ran and measured
                                     ///< late_predictability; 0 (and the value 0)
                                     ///< whenever config.wpe_enabled is clear -- the
                                     ///< default
} SonareReverbDetection;

/// @brief Measures reverberation without dereverberating.
/// @details Runs the STFT and the module's own late-lag decay statistic. A buffer
///   shorter than @c config.n_fft is padded for analysis, as the repair pads it.
///   The WPE analysis runs only under @c config.wpe_enabled, and then only its
///   covariance and solve -- the prediction is never subtracted.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_detect_reverb(const float* samples, size_t length,
                                                  int sample_rate,
                                                  const SonareDereverbClassicalConfig* config,
                                                  SonareReverbDetection* out);

/// @brief What a dereverb pass found and what it removed.
typedef struct {
  SonareReverbDetection detected;  ///< analysis of the input
  float mean_reduction_db;         ///< mean attenuation the subtraction applied
  float suppressed_fraction;       ///< cells the config.threshold gate admitted as
                                   ///< late reverberation. The only observation of
                                   ///< that knob: 0 alongside a nonzero mean says
                                   ///< the gate admitted nothing
  float wpe_predictor_norm;        ///< mean predictor norm actually applied, after
                                   ///< the clamp. Below detected.late_predictability
                                   ///< says the clamp acted, an otherwise silent
                                   ///< branch. Zero when the WPE stage did not run
} SonareDereverbReport;

/// @brief A dereverberated stereo pair and the one mask that produced it.
/// @details @c left and @c right are heap-allocated; release the pair with
///   @ref sonare_free_dereverb_stereo_result.
typedef struct {
  float* left;                  ///< Dereverberated left channel, heap-allocated.
  float* right;                 ///< Dereverberated right channel, heap-allocated.
  size_t length;                ///< Samples per channel.
  SonareDereverbReport report;  ///< The one report for the channel-linked mask.
} SonareDereverbStereoResult;

/// @brief Dereverberates a stereo pair with one channel-linked mask.
/// @details The mask is built from the channel-summed power, and the WPE stage
///   accumulates over both channels and applies one predictor set to each, so
///   neither stage can move an interchannel level or phase difference. That is
///   also why there is one report rather than one per channel.
///
///   Every field of that report is a ratio or a fraction, so unlike
///   @ref SonareNoiseDetection nothing here shifts with the channel count and a
///   stereo figure is comparable against a mono one.
///
///   An input shorter than @c config->n_fft is padded for analysis rather than
///   rejected, which is the opposite of the denoise pair.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_dereverb_classical_stereo(
    const float* left, const float* right, size_t length, int sample_rate,
    const SonareDereverbClassicalConfig* config, SonareDereverbStereoResult* out);

/// @brief Release both channels of a @ref SonareDereverbStereoResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_dereverb_stereo_result(SonareDereverbStereoResult* result);

/// @brief A repaired mono buffer and the report of the pass that produced it.
/// @details @c samples is heap-allocated; release it with
///   @ref sonare_free_dereverb_result.
typedef struct {
  float* samples;               ///< Dereverberated audio, heap-allocated.
  size_t length;                ///< Length in samples.
  SonareDereverbReport report;  ///< What the pass found and removed.
} SonareDereverbResult;

/// @brief Offline classical dereverberator (spectral subtraction + optional WPE pre-stage).
/// @details @c out->samples is heap-allocated; release it with @ref sonare_free_dereverb_result.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_dereverb_classical(const float* samples, size_t length,
                                                       int sample_rate,
                                                       const SonareDereverbClassicalConfig* config,
                                                       SonareDereverbResult* out);

/// @brief Release the samples of a @ref SonareDereverbResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_dereverb_result(SonareDereverbResult* result);

/// @brief The channels of a channel-linked dereverb pass and the one report they share.
/// @details @c channels and every plane in it are heap-allocated; release with
///   @ref sonare_free_dereverb_linked_result.
typedef struct {
  float** channels;     ///< @c num_channels planes of @c length samples each, heap-allocated.
  size_t num_channels;  ///< Number of channels.
  size_t length;        ///< Samples per channel.
  SonareDereverbReport report;  ///< The one report for the channel-linked mask.
} SonareDereverbLinkedResult;

/// @brief Dereverberates any number of channels with one channel-linked mask.
/// @details The N-channel form of
///   @ref sonare_mastering_repair_dereverb_classical_stereo. Both stages are
///   shared across the whole set rather than just a pair: one mask over the
///   channel-summed power, and one WPE predictor set fitted over every channel's
///   statistics, so neither can move an interchannel level or phase difference
///   however many channels there are. A @p num_channels of 1 reproduces
///   @ref sonare_mastering_repair_dereverb_classical bit for bit.
///
///   An input shorter than @c config->n_fft is padded for analysis rather than
///   rejected, which is the opposite of
///   @ref sonare_mastering_repair_denoise_classical_linked.
///
///   Every field of the report is a ratio or a fraction, so unlike the denoise
///   entry nothing here shifts with @p num_channels and a figure measured over
///   a set is comparable against a mono one.
/// @param channels @p num_channels buffers of @p length samples each; none NULL.
/// @param num_channels Number of channels; at least one.
/// @param length Samples per channel. One length for the set: the C form has no
///        way to express the disagreement the core rejects.
/// @param sample_rate Sample rate in Hz, shared by every channel.
/// @param config Pass NULL to use library defaults.
/// @param out Receives the channels and the one report the set shares;
///        release with @ref sonare_free_dereverb_linked_result.
SonareError sonare_mastering_repair_dereverb_classical_linked(
    const float* const* channels, size_t num_channels, size_t length, int sample_rate,
    const SonareDereverbClassicalConfig* config, SonareDereverbLinkedResult* out);

/// @brief Release every channel of a @ref SonareDereverbLinkedResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_dereverb_linked_result(SonareDereverbLinkedResult* result);

/// @brief Applies a room estimate to a dereverb config IN PLACE: overwrites the
///        two fields a measurement determines and leaves the rest alone.
/// @details The pair to @ref sonare_estimate_room, which measures a recording
///   blind. What the room decides is WHERE the tail is -- @c t60_sec from the
///   mid-frequency reverberation time (the 500 Hz and 1 kHz octave average an
///   ISO 3382 room is quoted by) and @c late_delay_ms from Polack's mixing
///   time, sqrt(V) in milliseconds, past which the response is a diffuse tail
///   rather than separable reflections. How MUCH to remove is taste rather
///   than measurement, so @c attenuation, @c threshold, @c over_subtraction
///   and @c spectral_floor are left as the caller set them.
///
///   Only three fields of @p estimate are read: @c volume, @c rt60_bands and
///   @c band_count. @c confidence, @c drr_db, @c band_absorption and the
///   three dimensions are ignored, so a caller assembling an estimate by hand
///   rather than passing one @ref sonare_estimate_room produced may leave them
///   zero.
///
///   When NEITHER mid band is usable, @c t60_sec falls back to the average of
///   whatever bands did converge, so a low-band-only estimate configures
///   something rather than nothing. That is no longer a mid-frequency figure,
///   and a caller that needs one should check @c band_count and the finiteness
///   of bands 2 and 3 itself -- band @c b is centred at 125 * 2^b Hz.
///
///   @p config is read AND written, and every field of it is taken literally:
///   it must come from @ref sonare_dereverb_classical_config_init (a struct_size
///   that function did not set is refused). Fill in what the render needs first, then call
///   this to point it at the room.
///
///   A field whose measurement did not converge is left alone, so a partial
///   estimate still configures the half it measured -- and an estimate whose
///   @c confidence is low is still applied, because whether to trust it is the
///   caller's call and this reports no opinion on it.
/// @return SONARE_ERROR_INVALID_PARAMETER for a NULL @p estimate or @p config or a
///         @p config whose struct_size was not set, or SONARE_ERROR_OUT_OF_MEMORY
///         if the band copy it takes fails.
SonareError sonare_mastering_repair_dereverb_apply_room_estimate(
    const SonareRoomEstimate* estimate, SonareDereverbClassicalConfig* config);

// Trimming modes for sonare_mastering_repair_trim_silence.
#define SONARE_TRIM_SILENCE_MODE_PEAK 0        ///< Trim by peak level against threshold_db.
#define SONARE_TRIM_SILENCE_MODE_LUFS_GATED 1  ///< Trim by windowed RMS level against gate_lufs.

/// @brief Flat POD mirror of @c mastering::repair::TrimSilenceConfig.
typedef struct {
  uint32_t struct_size;    ///< sizeof of this struct; set by sonare_trim_silence_config_init.
  float threshold_db;      ///< peak threshold in dBFS, in [-890, 0] (default -60 for Peak mode)
  size_t padding_samples;  ///< leading/trailing samples to retain (default 0)
  int mode;                ///< SONARE_TRIM_SILENCE_MODE_* (default PEAK)
  float gate_lufs;         ///< LUFS gate threshold (default -60 for LufsGated mode)
  float window_ms;         ///< analysis window in milliseconds (default 400)
} SonareTrimSilenceConfig;

/// @brief With mastering support enabled, writes the library defaults and @c sizeof(*config)
///        to @p config. Without mastering support, it zeroes the fields and sets @c struct_size.
///        A NULL @p config is ignored.
void sonare_trim_silence_config_init(SonareTrimSilenceConfig* config);

/// @brief One half-open sample range, in input-buffer coordinates.
typedef struct {
  size_t first;           ///< first kept sample
  size_t last_exclusive;  ///< one past the last kept sample
} SonareTrimRange;

/// @brief Measures the range a trim pass would keep, without trimming.
/// @details The padding @c config.padding_samples asks for is already inside the
///   returned range, so this is the range the repair would cut to rather than the
///   detected extent of the signal. A buffer with nothing above the threshold
///   reports (length, length).
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_detect_trim_range(const float* samples, size_t length,
                                                      int sample_rate,
                                                      const SonareTrimSilenceConfig* config,
                                                      SonareTrimRange* out);

/// @brief Measures the one range a stereo trim pass would cut both channels to.
/// @details Each channel is scanned on its own and the two ranges are unioned, so
///   the pair keeps whatever either channel calls signal. A channel with nothing
///   above the threshold contributes no edge at all rather than an edge at the
///   buffer's end, so one silent channel does not widen the range. A downmix is
///   not read: summing to mono halves material carried by one channel alone and
///   cancels an antiphase pair outright, either of which would read full-level
///   audio as silence.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_detect_trim_range_stereo(const float* left, const float* right,
                                                             size_t length, int sample_rate,
                                                             const SonareTrimSilenceConfig* config,
                                                             SonareTrimRange* out);

/// @brief What a trim pass kept and what it dropped.
/// @details A pass that kept nothing reports the range (length, length), which
///   counts the whole buffer as removed head and leaves removed tail at 0. The
///   two still sum to the input length, so a caller reporting how much went
///   reads the right total; only the split between the ends is arbitrary there.
typedef struct {
  SonareTrimRange range;        ///< the kept range, padding included
  size_t removed_head_samples;  ///< samples dropped before range.first
  size_t removed_tail_samples;  ///< samples dropped after range.last_exclusive
} SonareTrimReport;

/// @brief A trimmed stereo pair, the range both channels were cut to, and the
///        two per-channel ranges that range is the union of.
/// @details @c left and @c right are heap-allocated; release the pair with
///   @ref sonare_free_trim_silence_stereo_result.
///
///   @c length is an OUTPUT length here, not an echo of the call's @c length
///   argument as it is on the other repair stereo entries: trimming shortens the
///   pair, so this field is the only thing that says how much came back.
///
///   When neither channel carries signal both pointers are NULL and @c length is
///   0 -- no zero-length allocation is made. The releaser accepts that empty
///   result, so a caller can still free unconditionally.
typedef struct {
  float* left;  ///< Trimmed left channel, heap-allocated; NULL when neither channel carries signal.
  /// Trimmed right channel, heap-allocated; NULL when neither channel carries signal.
  float* right;
  size_t length;                ///< Output length in samples, per channel.
  SonareTrimReport report;      ///< The range both channels were cut to and what was removed.
  SonareTrimRange left_range;   ///< Range the left channel's own scan kept.
  SonareTrimRange right_range;  ///< Range the right channel's own scan kept.
} SonareTrimSilenceStereoResult;

/// @brief Trims a stereo pair to one shared range.
/// @details Each channel is scanned on its own and the two ranges are unioned,
///   so the pair keeps whatever EITHER channel calls signal and both outputs
///   come back the same length. The scan never reads a downmix: 0.5 * (left +
///   right) halves material carried by one channel alone, which can drop it
///   under the gate, and cancels an antiphase pair to exactly zero, which would
///   read full-level audio in both channels as silence. Trimming is destructive,
///   so the rule errs toward keeping.
///
///   @c report.range is the union that was applied. @c left_range and
///   @c right_range are the per-channel scans it was formed from, so a caller
///   can see which channel decided each edge. A channel carrying nothing reports
///   an empty range and contributes nothing to the union.
///
///   Which config fields are live depends on @c mode: @c threshold_db is read only
///   by SONARE_TRIM_SILENCE_MODE_PEAK, and @c gate_lufs and @c window_ms only by
///   SONARE_TRIM_SILENCE_MODE_LUFS_GATED.
///
///   That gated mode compares an UNWEIGHTED RMS over a window centred on each
///   sample against @c gate_lufs, so the figure it gates on is dBFS rather than
///   a BS.1770 loudness, and @c window_ms sizes that window and does nothing
///   else. The window is clipped at the buffer ends, so a sample near either
///   edge is judged on a shorter one.
///
///   @c padding_samples widens the kept range in both directions and is clamped
///   to the buffer, so it can never reach past either end; a pass that kept
///   nothing is not padded. A count above 960000 (5 s at 192 kHz) is rejected,
///   which is also where a negative one that crossed a language boundary lands.
/// @param left Nonempty left channel.
/// @param right Nonempty right channel.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_trim_silence_stereo(const float* left, const float* right,
                                                        size_t length, int sample_rate,
                                                        const SonareTrimSilenceConfig* config,
                                                        SonareTrimSilenceStereoResult* out);

/// @brief Release both channels of a @ref SonareTrimSilenceStereoResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_trim_silence_stereo_result(SonareTrimSilenceStereoResult* result);

/// @brief A trimmed mono buffer and the report of the pass that produced it.
/// @details @c samples is heap-allocated; release it with
///   @ref sonare_free_trim_silence_result.
///   @c length is the OUTPUT length. A pass that kept nothing leaves @c samples
///   NULL and @c length 0; the releaser accepts that result.
typedef struct {
  float* samples;           ///< Trimmed audio, heap-allocated; NULL when nothing was kept.
  size_t length;            ///< Output length in samples.
  SonareTrimReport report;  ///< The kept range and what was removed.
} SonareTrimSilenceResult;

/// @brief Offline silence trimmer (peak threshold or LUFS-gated).
/// @details @c out->samples is heap-allocated; release it with @ref
/// sonare_free_trim_silence_result.
/// @param samples Nonempty input buffer.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_repair_trim_silence(const float* samples, size_t length,
                                                 int sample_rate,
                                                 const SonareTrimSilenceConfig* config,
                                                 SonareTrimSilenceResult* out);

/// @brief Release the samples of a @ref SonareTrimSilenceResult and empty it.
/// @details NULL and an already-released result are no-ops.
void sonare_free_trim_silence_result(SonareTrimSilenceResult* result);

// ============================================================================
// Mastering: one repair analysis and one repair application, any channel count
// ----------------------------------------------------------------------------
// The per-stage entries above stay the low-level layer. These two take planar
// channels and speak JSON: a stage's settings are its catalog parameters
// (`repair.declip`, `repair.declick`, `repair.decrackle`, `repair.dehum`,
// `repair.denoiseClassical`, `repair.dereverbClassical`), enums by choice name
// or wire value.
// ============================================================================

/// @brief Measures every channel's repair defects and recommends stages.
/// @details Runs the audio profile's six detectors on each channel and
///   aggregates them as @ref sonare_mastering_audio_profile_stereo does, then
///   applies the assistant's repair-stage selection. The result is
///   `{ defects, channels, declipThresholdSafe, integratedLufs, recommended,
///   explanation }`: the aggregate and per-channel defect blocks in the profile's
///   shape; whether a declip at the flat level leaves louder audio alone (when
///   false, declip is withheld from `recommended`); the programme loudness the
///   noise rule compares against; the recommended stages in application order as
///   `{ stage, ...settings }` objects carrying every setting, ready to pass to
///   @ref sonare_mastering_repair_apply; and why each stage was or was not
///   chosen. Dereverb is never recommended: its statistic does not separate a
///   sustaining dry signal from a reverberant one.
/// @param channels @p num_channels non-null planes of @p length samples.
/// @param request_json NULL for defaults, or a JSON object. Key:
///   `preferStreamingSafe` (boolean, default true) makes a recommended denoise
///   track its noise frame by frame.
/// @param json_out Receives the analysis; release with @ref sonare_free_string.
///   Set to NULL before any validation.
/// @note A @p num_channels that would make the interleaved audio pass 500000000 samples is refused
/// with @c SONARE_ERROR_INVALID_PARAMETER naming it.
SonareError sonare_mastering_repair_analyze(const float* const* channels, size_t num_channels,
                                            size_t length, int sample_rate,
                                            const char* request_json, char** json_out);

/// @brief Applies a repair stage list to every channel.
/// @details @p stages_json is an array of `{ stage, ...settings }` objects with
///   `stage` one of `declip`, `declick`, `decrackle`, `dehum`, `denoise`,
///   `dereverb`. The stages run in that fixed order whatever order the array
///   gives; a stage named twice, an unknown stage and an unknown setting are
///   refused with @c SONARE_ERROR_INVALID_PARAMETER, named under the root
///   `stages` (`stages[1].stage`, `unknown key stages[0].lpcOdrer`), as are
///   malformed JSON and a value of the wrong type. Declip, declick and dehum
///   decide over the whole channel set and report per channel, decrackle runs
///   each channel alone, and denoise and dereverb apply one linked mask. The
///   reports are `[{ stage, scope, reports }]` in application order, `scope`
///   being `"channel"` with one report per channel or `"linked"` with exactly
///   one for the set, each report in the per-stage entry's field names.
///
///   @p callback is called after each stage with the fraction done and
///   `repair.<stage>`; when @p cancel_cb then returns nonzero the call returns
///   @c SONARE_ERROR_CANCELLED. The input is copied before the first callback.
/// @param out_channels @p num_channels caller-owned planes of @p length
///   samples, written only on success, so they may alias @p channels.
/// @param reports_json_out Receives the reports; release with
///   @ref sonare_free_string. Set to NULL before any validation.
/// @param user_data Passed back to @p callback unchanged, as @p cancel_user_data
///   is to @p cancel_cb. Either callback may be NULL; neither is retained.
SonareError sonare_mastering_repair_apply(const float* const* channels, size_t num_channels,
                                          size_t length, int sample_rate, const char* stages_json,
                                          SonareMasteringProgressCallback callback, void* user_data,
                                          float* const* out_channels, char** reports_json_out,
                                          SonareCancelCallback cancel_cb, void* cancel_user_data);

// ============================================================================
// Mastering: offline dynamics processors (compressor, gate, transient_shaper)
// ----------------------------------------------------------------------------
// These are dedicated offline entry points for the most-used dynamics modules.
// They run the streaming processor (prepare + single-block process) over the
// full input buffer and return a heap-allocated mono output buffer. For
// other dynamics flavours (deesser, expander, parallel_comp, etc.) use
// sonare_mastering_normalize_loudness / apply_named_processor with the canonical name.
// ============================================================================

// Detector modes for sonare_mastering_dynamics_compressor.
#define SONARE_COMPRESSOR_DETECTOR_PEAK 0     ///< Peak level detector.
#define SONARE_COMPRESSOR_DETECTOR_RMS 1      ///< RMS level smoothed over 10 ms.
#define SONARE_COMPRESSOR_DETECTOR_LOG_RMS 2  ///< RMS level smoothed over 50 ms.

/// @brief Flat POD mirror of @c mastering::dynamics::CompressorConfig.
/// @details attack_ms and release_ms are one time constant: about 63% of the way at the set time.
typedef struct {
  uint32_t struct_size;  ///< sizeof of this struct; set by sonare_compressor_config_init.
  float threshold_db;    ///< Level above which gain reduction starts, dB; default -18.
  float ratio;           ///< Compression ratio, at least 1; default 2.0.
  float attack_ms;       ///< Attack time constant, ms; default 10.
  float release_ms;      ///< Release time constant, ms; default 100.
  float knee_db;         ///< Soft-knee width around the threshold, dB; default 0.
  float makeup_gain_db;  ///< Fixed gain added after compression, dB; default 0.
  int auto_makeup;  ///< Non-zero compensates the average gain reduction automatically; default 0.
  int detector;     ///< Level detector, SONARE_COMPRESSOR_DETECTOR_*; default RMS.
  /// Detector high-pass corner, Hz; at least 0. 0 passes everything, the same as off (default).
  float sidechain_high_pass_hz;
  float pdr_time_ms;        ///< Program-dependent release time, ms; default 0.
  float pdr_release_scale;  ///< Program-dependent release multiplier; default 1.0.
} SonareCompressorConfig;

/// @brief With mastering support enabled, writes the library defaults and @c sizeof(*config)
///        to @p config. Without mastering support, it zeroes the fields and sets @c struct_size.
///        A NULL @p config is ignored.
void sonare_compressor_config_init(SonareCompressorConfig* config);

/// @brief Offline feed-forward compressor. Processes the buffer in place
///        (after copying) and returns a new heap-allocated output. Release
///        with @ref sonare_free_floats. @p out_latency_samples may be NULL.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_dynamics_compressor(const float* samples, size_t length,
                                                 int sample_rate,
                                                 const SonareCompressorConfig* config, float** out,
                                                 size_t* out_length, int* out_latency_samples);

/// @brief Flat POD mirror of @c mastering::dynamics::GateConfig.
/// @details attack_ms and release_ms are one time constant: about 63% of the way at the set time.
typedef struct {
  uint32_t struct_size;  ///< sizeof of this struct; set by sonare_gate_config_init.
  float threshold_db;    ///< Level above which the gate opens, dB; default -50.
  float attack_ms;       ///< Attack time constant, ms; default 2.
  float release_ms;      ///< Release time constant, ms; default 80.
  float range_db;        ///< Attenuation while closed, dB; default -80.
  float hold_ms;         ///< Minimum time the gate stays open, ms; default 0.
  /// Level below which the gate closes, dB; must be finite and at most threshold_db. Default -50.
  float close_threshold_db;
  float key_high_pass_hz;  ///< Detector high-pass corner, Hz; 0 disables it (default).
} SonareGateConfig;

/// @brief With mastering support enabled, writes the library defaults and @c sizeof(*config)
///        to @p config. Without mastering support, it zeroes the fields and sets @c struct_size.
///        A NULL @p config is ignored.
void sonare_gate_config_init(SonareGateConfig* config);

/// @brief Offline noise gate. Output buffer is heap-allocated; release with
///        @ref sonare_free_floats. @p out_latency_samples may be NULL.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_dynamics_gate(const float* samples, size_t length, int sample_rate,
                                           const SonareGateConfig* config, float** out,
                                           size_t* out_length, int* out_latency_samples);

/// @brief Flat POD mirror of @c mastering::dynamics::TransientShaperConfig.
typedef struct {
  uint32_t struct_size;     ///< sizeof of this struct; set by sonare_transient_shaper_config_init.
  float attack_gain_db;     ///< Gain on the attack portion, dB; default +3.
  float sustain_gain_db;    ///< Gain on the sustain portion, dB; default 0.
  float fast_attack_ms;     ///< Fast envelope attack, ms; default 0.
  float fast_release_ms;    ///< Fast envelope release, ms; default 20.
  float slow_attack_ms;     ///< Slow envelope attack, ms; default 15.
  float slow_release_ms;    ///< Slow envelope release, ms; default 200.
  float sensitivity;        ///< Scales the envelope difference; finite and at least 0. Default 1.
  float max_gain_db;        ///< Largest gain change either way, dB; default 12.
  float gain_smoothing_ms;  ///< Gain smoothing time, ms; 0 disables it (default).
  float lookahead_ms;       ///< Lookahead delay, ms; 0 disables it (default).
} SonareTransientShaperConfig;

/// @brief With mastering support enabled, writes the library defaults and @c sizeof(*config)
///        to @p config. Without mastering support, it zeroes the fields and sets @c struct_size.
///        A NULL @p config is ignored.
void sonare_transient_shaper_config_init(SonareTransientShaperConfig* config);

/// @brief Offline transient shaper (envelope-difference based). Output buffer
///        is heap-allocated; release with @ref sonare_free_floats.
///        @p out_latency_samples may be NULL.
/// @param config Pass NULL to use library defaults.
SonareError sonare_mastering_dynamics_transient_shaper(const float* samples, size_t length,
                                                       int sample_rate,
                                                       const SonareTransientShaperConfig* config,
                                                       float** out, size_t* out_length,
                                                       int* out_latency_samples);

#ifdef __cplusplus
}
#endif
