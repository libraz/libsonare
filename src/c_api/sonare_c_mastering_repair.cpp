#include <sonare/sonare_c.h>

#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "analysis/acoustic_analyzer.h"
#include "c_api/mastering_input_domains.h"
#include "c_api/struct_extent.h"
#include "core/audio.h"
#include "mastering/assistant/repair_session.h"
#include "mastering/common/noise_profile.h"
#include "mastering/repair/declick.h"
#include "mastering/repair/declip.h"
#include "mastering/repair/decrackle.h"
#include "mastering/repair/dehum.h"
#include "mastering/repair/denoise_classical.h"
#include "mastering/repair/dereverb_classical.h"
#include "mastering/repair/trim_silence.h"
#include "sonare_c_internal.h"
#include "sonare_c_mastering_helpers.h"
#include "sonare_c_mastering_init_defaults.h"
#include "util/db.h"
#include "util/exception.h"
#include "util/math_utils.h"
#include "util/parameter_checks.h"

using namespace sonare;
using namespace sonare_c_detail;
using sonare_c_mastering_detail::copy_stereo_channels;
using sonare_c_mastering_detail::validate_stereo_audio_params;

namespace {

sonare::mastering::repair::DeclickConfig to_cpp_declick_config(
    const std::optional<SonareDeclickConfig>& config) {
  sonare::mastering::repair::DeclickConfig cpp;
  if (!config) return cpp;
  cpp.threshold = config->threshold;
  cpp.neighbor_ratio = config->neighbor_ratio;
  cpp.max_click_samples = config->max_click_samples;
  cpp.lpc_order = config->lpc_order;
  cpp.residual_ratio = config->residual_ratio;
  return cpp;
}

sonare::mastering::repair::DenoiseMode to_cpp_denoise_mode(int mode) {
  switch (mode) {
    case SONARE_DENOISE_MODE_MMSE_STSA:
      return sonare::mastering::repair::DenoiseMode::MmseStsa;
    case SONARE_DENOISE_MODE_SPECTRAL_SUBTRACTION:
      return sonare::mastering::repair::DenoiseMode::SpectralSubtraction;
    case SONARE_DENOISE_MODE_LOG_MMSE:
      return sonare::mastering::repair::DenoiseMode::LogMmse;
  }
  throw sonare::SonareException(sonare::ErrorCode::InvalidParameter, "unknown denoise mode");
}

sonare::mastering::repair::DenoiseNoiseEstimator to_cpp_denoise_noise_estimator(int estimator) {
  switch (estimator) {
    case SONARE_DENOISE_NOISE_ESTIMATOR_MCRA:
      return sonare::mastering::repair::DenoiseNoiseEstimator::Mcra;
    case SONARE_DENOISE_NOISE_ESTIMATOR_IMCRA:
      return sonare::mastering::repair::DenoiseNoiseEstimator::Imcra;
    case SONARE_DENOISE_NOISE_ESTIMATOR_QUANTILE:
      return sonare::mastering::repair::DenoiseNoiseEstimator::Quantile;
    case SONARE_DENOISE_NOISE_ESTIMATOR_SPP:
      return sonare::mastering::repair::DenoiseNoiseEstimator::Spp;
  }
  throw sonare::SonareException(sonare::ErrorCode::InvalidParameter,
                                "unknown denoise noise estimator");
}

// A hop above INT_MAX saturates there, so the core's own range check refuses it rather than a
// wrapped, in-domain value.
int saturate_to_int(size_t value) {
  constexpr size_t kMax = static_cast<size_t>(std::numeric_limits<int>::max());
  return static_cast<int>(value > kMax ? kMax : value);
}

sonare::mastering::repair::DenoiseClassicalConfig to_cpp_denoise_config(
    const std::optional<SonareDenoiseClassicalConfig>& config) {
  sonare::mastering::repair::DenoiseClassicalConfig cpp;
  if (!config) return cpp;
  cpp.mode = to_cpp_denoise_mode(config->mode);
  cpp.noise_estimator = to_cpp_denoise_noise_estimator(config->noise_estimator);
  cpp.n_fft = config->n_fft;
  cpp.hop_length = saturate_to_int(config->hop_length);
  cpp.dd_alpha = config->dd_alpha;
  cpp.reduction_db = config->reduction_db;
  cpp.over_subtraction = config->over_subtraction;
  cpp.spectral_floor = config->spectral_floor;
  cpp.noise_estimation_quantile = config->noise_estimation_quantile;
  cpp.speech_presence_gain = config->speech_presence_gain != 0;
  cpp.gain_smoothing = config->gain_smoothing != 0;
  return cpp;
}

/// @param multichannel false for the mono entry point, which refuses link_channels.
sonare::mastering::repair::DeclipConfig to_cpp_declip_config(
    const std::optional<SonareDeclipConfig>& config, bool multichannel) {
  sonare::mastering::repair::DeclipConfig cpp;
  if (!config) return cpp;
  cpp.clip_threshold = sonare::mastering::repair::clip_threshold_from_db(config->clip_threshold_db,
                                                                         "clip_threshold_db");
  cpp.lpc_order = config->lpc_order;
  cpp.iterations = config->iterations;
  if (config->link_channels != 0 && config->link_channels != 1) {
    throw sonare::SonareParameterRefusal::predicate(sonare::ErrorCode::InvalidParameter,
                                                    "link_channels", "must be 0 or 1");
  }
  if (config->link_channels == 1 && !multichannel) {
    throw sonare::SonareParameterRefusal::predicate(sonare::ErrorCode::InvalidParameter,
                                                    "link_channels",
                                                    "applies to a multichannel entry point");
  }
  cpp.link_channels = config->link_channels == 1;
  return cpp;
}

sonare::mastering::repair::DecrackleMode to_cpp_decrackle_mode(int mode) {
  switch (mode) {
    case SONARE_DECRACKLE_MODE_WAVELET_SHRINKAGE:
      return sonare::mastering::repair::DecrackleMode::WaveletShrinkage;
    case SONARE_DECRACKLE_MODE_MEDIAN:
      return sonare::mastering::repair::DecrackleMode::Median;
  }
  throw sonare::SonareException(sonare::ErrorCode::InvalidParameter, "unknown decrackle mode");
}

sonare::mastering::repair::DecrackleConfig to_cpp_decrackle_config(
    const std::optional<SonareDecrackleConfig>& config) {
  sonare::mastering::repair::DecrackleConfig cpp;
  if (!config) return cpp;
  cpp.threshold = config->threshold;
  cpp.mode = to_cpp_decrackle_mode(config->mode);
  cpp.levels = config->levels;
  return cpp;
}

sonare::mastering::repair::DehumMode to_cpp_dehum_mode(int mode) {
  switch (mode) {
    case SONARE_DEHUM_MODE_SUBTRACT:
      return sonare::mastering::repair::DehumMode::Subtract;
    case SONARE_DEHUM_MODE_NOTCH:
      return sonare::mastering::repair::DehumMode::Notch;
  }
  throw sonare::SonareException(sonare::ErrorCode::InvalidParameter, "unknown dehum mode");
}

sonare::mastering::repair::DehumConfig to_cpp_dehum_config(
    const std::optional<SonareDehumConfig>& config) {
  sonare::mastering::repair::DehumConfig cpp;
  if (!config) return cpp;
  cpp.fundamental_hz = config->fundamental_hz;
  cpp.harmonics = config->harmonics;
  cpp.q = config->q;
  cpp.adaptive = config->adaptive != 0;
  cpp.search_range_hz = config->search_range_hz;
  cpp.adaptation = config->adaptation;
  cpp.mode = to_cpp_dehum_mode(config->mode);
  cpp.frame_size = config->frame_size;
  cpp.pll_bandwidth = config->pll_bandwidth;
  return cpp;
}

sonare::mastering::repair::DereverbClassicalConfig to_cpp_dereverb_config(
    const std::optional<SonareDereverbClassicalConfig>& config) {
  sonare::mastering::repair::DereverbClassicalConfig cpp;
  if (!config) return cpp;
  cpp.threshold = config->threshold;
  cpp.attenuation = config->attenuation;
  cpp.n_fft = config->n_fft;
  cpp.hop_length = saturate_to_int(config->hop_length);
  cpp.t60_sec = config->t60_sec;
  cpp.late_delay_ms = config->late_delay_ms;
  cpp.over_subtraction = config->over_subtraction;
  cpp.spectral_floor = config->spectral_floor;
  cpp.wpe_enabled = config->wpe_enabled != 0;
  cpp.wpe_iterations = config->wpe_iterations;
  cpp.wpe_taps = config->wpe_taps;
  cpp.wpe_strength = config->wpe_strength;
  return cpp;
}

sonare::mastering::repair::TrimSilenceMode to_cpp_trim_silence_mode(int mode) {
  switch (mode) {
    case SONARE_TRIM_SILENCE_MODE_LUFS_GATED:
      return sonare::mastering::repair::TrimSilenceMode::LufsGated;
    case SONARE_TRIM_SILENCE_MODE_PEAK:
      return sonare::mastering::repair::TrimSilenceMode::Peak;
  }
  throw sonare::SonareException(sonare::ErrorCode::InvalidParameter, "unknown trim silence mode");
}

sonare::mastering::repair::TrimSilenceConfig to_cpp_trim_silence_config(
    const std::optional<SonareTrimSilenceConfig>& config) {
  sonare::mastering::repair::TrimSilenceConfig cpp;
  if (!config) return cpp;
  cpp.threshold =
      sonare::mastering::repair::trim_threshold_from_db(config->threshold_db, "threshold_db");
  cpp.padding_samples = config->padding_samples;
  cpp.mode = to_cpp_trim_silence_mode(config->mode);
  cpp.gate_lufs = config->gate_lufs;
  cpp.window_ms = config->window_ms;
  return cpp;
}

SonareClickDetection to_c_click_detection(const sonare::mastering::repair::ClickDetection& cpp) {
  SonareClickDetection c{};
  c.count = cpp.count;
  c.rejected = cpp.rejected;
  c.longest_run_samples = cpp.longest_run_samples;
  c.per_second = cpp.per_second;
  return c;
}

SonareDeclickReport to_c_declick_report(const sonare::mastering::repair::DeclickReport& cpp) {
  SonareDeclickReport c{};
  c.detected = to_c_click_detection(cpp.detected);
  c.repaired_runs = cpp.repaired_runs;
  c.repaired_samples = cpp.repaired_samples;
  c.linked_runs = cpp.linked_runs;
  c.lpc_model_used = cpp.lpc_model_used ? 1 : 0;
  return c;
}

SonareClipDetection to_c_clip_detection(const sonare::mastering::repair::ClipDetection& cpp) {
  SonareClipDetection c{};
  c.clipped_samples = cpp.sample_count;
  c.clipped_ratio = cpp.sample_fraction;
  c.run_count = cpp.run_count;
  c.longest_run_samples = cpp.longest_run_samples;
  c.flat_run_count = cpp.flat_run_count;
  c.longest_flat_run_samples = cpp.longest_flat_run_samples;
  c.flat_sample_count = cpp.flat_sample_count;
  c.flat_level = cpp.flat_level;
  return c;
}

SonareDeclipReport to_c_declip_report(const sonare::mastering::repair::DeclipReport& cpp) {
  SonareDeclipReport c{};
  c.detected = to_c_clip_detection(cpp.detected);
  c.lpc_reconstructed_runs = cpp.lpc_reconstructed_runs;
  c.unreconstructed_runs = cpp.unreconstructed_runs;
  c.repaired_samples = cpp.repaired_samples;
  c.linked_runs = cpp.linked_runs;
  return c;
}

SonareCrackleDetection to_c_crackle_detection(
    const sonare::mastering::repair::CrackleDetection& cpp) {
  SonareCrackleDetection c{};
  c.sample_count = cpp.sample_count;
  c.sample_fraction = cpp.sample_fraction;
  c.per_second = cpp.per_second;
  return c;
}

SonareDecrackleReport to_c_decrackle_report(const sonare::mastering::repair::DecrackleReport& cpp) {
  SonareDecrackleReport c{};
  c.detected = to_c_crackle_detection(cpp.detected);
  c.replaced_samples = cpp.replaced_samples;
  c.detail_coefficients = cpp.detail_coefficients;
  c.shrunk_coefficients = cpp.shrunk_coefficients;
  c.noise_sigma = cpp.noise_sigma;
  return c;
}

SonareHumDetection to_c_hum_detection(const sonare::mastering::repair::HumDetection& cpp) {
  SonareHumDetection c{};
  c.fundamental_hz = cpp.fundamental_hz;
  c.fundamental_prominence = cpp.fundamental_prominence;
  c.harmonics = cpp.harmonics;
  static_assert(SONARE_DEHUM_MAX_HARMONICS == sonare::mastering::repair::kDehumMaxHarmonics,
                "C harmonic level array must match the core's harmonic bound");
  std::memcpy(c.harmonic_dbfs, cpp.harmonic_dbfs, sizeof(c.harmonic_dbfs));
  return c;
}

SonareDehumReport to_c_dehum_report(const sonare::mastering::repair::DehumReport& cpp) {
  SonareDehumReport c{};
  c.detected = to_c_hum_detection(cpp.detected);
  c.notched_harmonics = cpp.notched_harmonics;
  c.applied_fundamental_hz = cpp.applied_fundamental_hz;
  c.fundamental_drift_hz = cpp.fundamental_drift_hz;
  return c;
}

SonareNoiseDetection to_c_noise_detection(const sonare::mastering::repair::NoiseDetection& cpp) {
  SonareNoiseDetection c{};
  c.floor_dbfs = cpp.floor_dbfs;
  static_assert(static_cast<std::size_t>(SONARE_REPAIR_NOISE_BAND_COUNT) ==
                    sonare::mastering::repair::kRepairNoiseBandCount,
                "C band level array must match the core's band count");
  // A band no analysis bin lands in is NaN in the core; the C record leaves it out.
  for (std::size_t band = 0; band < sonare::mastering::repair::kRepairNoiseBandCount; ++band) {
    if (std::isnan(cpp.band_floor_dbfs[band])) continue;
    c.band_floor_dbfs[c.band_count] = cpp.band_floor_dbfs[band];
    c.band_floor_band[c.band_count] = static_cast<int32_t>(band);
    ++c.band_count;
  }
  return c;
}

SonareDenoiseReport to_c_denoise_report(const sonare::mastering::repair::DenoiseReport& cpp) {
  SonareDenoiseReport c{};
  c.detected = to_c_noise_detection(cpp.detected);
  c.mean_reduction_db = cpp.mean_reduction_db;
  c.max_reduction_db = cpp.max_reduction_db;
  c.floor_limited_fraction = cpp.floor_limited_fraction;
  return c;
}

SonareReverbDetection to_c_reverb_detection(const sonare::mastering::repair::ReverbDetection& cpp) {
  SonareReverbDetection c{};
  c.has_late_decay_ratio_db = cpp.late_decay_ratio_db.has_value() ? 1u : 0u;
  c.late_decay_ratio_db = cpp.late_decay_ratio_db.value_or(0.0f);
  c.has_late_predictability = cpp.late_predictability.has_value() ? 1u : 0u;
  c.late_predictability = cpp.late_predictability.value_or(0.0f);
  return c;
}

SonareDereverbReport to_c_dereverb_report(const sonare::mastering::repair::DereverbReport& cpp) {
  SonareDereverbReport c{};
  c.detected = to_c_reverb_detection(cpp.detected);
  c.mean_reduction_db = cpp.mean_reduction_db;
  c.suppressed_fraction = cpp.suppressed_fraction;
  c.wpe_predictor_norm = cpp.wpe_predictor_norm;
  return c;
}

SonareTrimRange to_c_trim_range(const sonare::mastering::repair::TrimRange& cpp) {
  SonareTrimRange c{};
  c.first = cpp.first;
  c.last_exclusive = cpp.last_exclusive;
  return c;
}

SonareTrimReport to_c_trim_report(const sonare::mastering::repair::TrimReport& cpp) {
  SonareTrimReport c{};
  c.range = to_c_trim_range(cpp.range);
  c.removed_head_samples = cpp.removed_head_samples;
  c.removed_tail_samples = cpp.removed_tail_samples;
  return c;
}

/// Reads the config with @p read, then runs a pre-check that throws on a refusal, naming the
/// offending member under the C parameter "config" ("threshold" is refused as
/// "config.threshold").
template <typename Read, typename Check>
SonareError check_config(Read read, Check check) {
  if (const SonareError err = run_validation(read); err != SONARE_OK) return err;
  return run_validation_under("config", check);
}

/// Validates a core config with the core's own rule. Found by ADL in the repair namespace.
template <typename CppConfig>
void validate_cpp(const CppConfig& cpp) {
  validate_config(cpp);
}

/// Shared body of the detection entry points, which differ only in their config
/// type and the core call they wrap. @p config_ok is the config pre-check, applied after
/// the audio is validated, where the config sits in the signature.
template <typename CDetection, typename Read, typename Check, typename Fn>
SonareError run_detection(const char* name, const float* samples, size_t length, int sample_rate,
                          Read read, Check config_ok, CDetection* out, Fn detect) {
  // Cleared before any validation return, so a rejected call hands back a zero
  // detection rather than whatever the caller's stack slot held.
  SONARE_C_ZERO_OUTS(out);

  const SonareError err = validate_audio_params(name, samples, length, sample_rate);
  if (err != SONARE_OK) return err;
  const SonareError config_err = check_config(read, config_ok);
  if (config_err != SONARE_OK) return config_err;
  SONARE_C_REQUIRE_NONNULL(out);

  SONARE_C_TRY
  *out = detect();
  return SONARE_OK;
  SONARE_C_CATCH
}

/// Refuses a zero channel count, named as the header spells it.
SonareError require_channel_count(size_t channel_count) {
  return run_validation([&] {
    util::check::integer_within(channel_count, sonare_c_detail::kRepairChannelCountDomain,
                                "num_channels");
  });
}

/// Refuses a channel count the containers cannot represent.
SonareError refuse_channel_count_too_large(size_t max_count) {
  return run_validation(
      [&] { util::check::refuse("num_channels", "must be at most " + std::to_string(max_count)); });
}

/// Refuses the first NULL plane among the first @p channel_count entries of @p out_channels.
SonareError require_output_planes(float* const* out_channels, size_t channel_count) {
  return run_validation([&] {
    for (size_t c = 0; c < channel_count; ++c) {
      const std::string subject = "out_channels[" + std::to_string(c) + "]";
      util::check::non_null(out_channels[c], subject.c_str());
    }
  });
}

/// Shared body of the channel-linked entry points, which differ only in their
/// result type and the core call they wrap. @p process returns the C report.
template <typename CResult, typename Read, typename Check, typename Fn>
SonareError run_linked(const char* name, const float* const* channels, size_t channel_count,
                       size_t length, int sample_rate, Read read, Check config_ok, CResult* out,
                       Fn process) {
  // Cleared before any validation return, so a rejected call hands back an empty
  // result rather than whatever the caller's stack slot held.
  SONARE_C_ZERO_OUTS(out);
  SONARE_C_REQUIRE_NONNULL(channels);
  if (const SonareError err = require_channel_count(channel_count); err != SONARE_OK) return err;

  SONARE_C_TRY
  std::vector<Audio> inputs;
  // The API accepts arbitrary positive counts; reject only counts the containers
  // cannot represent before indexing caller pointers, preserving the C error
  // contract instead of exposing vector::length_error.
  if (channel_count > inputs.max_size()) return refuse_channel_count_too_large(inputs.max_size());
  for (size_t c = 0; c < channel_count; ++c) {
    const std::string channel_name = std::string(name) + "[" + std::to_string(c) + "]";
    const SonareError err =
        validate_audio_params(channel_name.c_str(), channels[c], length, sample_rate);
    if (err != SONARE_OK) return err;
  }
  const SonareError config_err = check_config(read, config_ok);
  if (config_err != SONARE_OK) return config_err;
  SONARE_C_REQUIRE_NONNULL(out);
  inputs.reserve(channel_count);
  for (size_t c = 0; c < channel_count; ++c) {
    inputs.push_back(Audio::from_buffer(channels[c], length, sample_rate));
  }
  std::vector<const Audio*> pointers;
  if (channel_count > pointers.max_size())
    return refuse_channel_count_too_large(pointers.max_size());
  pointers.reserve(channel_count);
  for (const Audio& channel : inputs) pointers.push_back(&channel);

  std::vector<Audio> produced;
  const auto report = process(pointers.data(), &produced);
  if (produced.size() != channel_count) {
    return sonare_c_detail::refuse_with(SONARE_ERROR_INVALID_STATE,
                                        "repair produced a different channel count");
  }
  // The core resynthesizes every channel to the first one's input length, so
  // this agrees with `length` by construction; checking is what keeps the copy
  // from depending on that.
  for (const Audio& channel : produced) {
    if (channel.size() != length) {
      return sonare_c_detail::refuse_with(SONARE_ERROR_INVALID_STATE,
                                          "repair produced a channel of a different length");
    }
  }
  // Allocate everything before publishing any field.
  std::unique_ptr<float*[]> planes(new float*[channel_count]());
  struct PlaneGuard {
    float** planes;
    size_t count;
    ~PlaneGuard() {
      if (planes == nullptr) return;
      for (size_t c = 0; c < count; ++c) delete[] planes[c];
    }
  } guard{planes.get(), channel_count};
  for (size_t c = 0; c < channel_count; ++c) {
    planes[c] = new float[length];
    std::memcpy(planes[c], produced[c].data(), length * sizeof(float));
  }
  guard.planes = nullptr;
  out->channels = planes.release();
  out->num_channels = channel_count;
  out->length = length;
  out->report = report;
  return SONARE_OK;
  SONARE_C_CATCH
}

/// Shared body of the stereo repair entry points, which differ only in their
/// result type and the core call. @p process receives both channels and fills
/// @p out; @p config_ok is the caller's config pre-check, applied after the
/// audio is validated, where the config sits in the signature.
template <typename CResult, typename Read, typename Check, typename Fn>
SonareError run_stereo(const char* left_name, const char* right_name, Read read, Check config_ok,
                       const float* left, const float* right, size_t length, int sample_rate,
                       CResult* out, Fn process) {
  // Defined before any validation return, so a rejected call hands back an empty
  // result rather than whatever the caller's stack slot held.
  SONARE_C_ZERO_OUTS(out);

  const SonareError err =
      validate_stereo_audio_params(left_name, right_name, left, right, length, sample_rate);
  if (err != SONARE_OK) return err;
  const SonareError config_err = check_config(read, config_ok);
  if (config_err != SONARE_OK) return config_err;
  SONARE_C_REQUIRE_NONNULL(out);

  SONARE_C_TRY
  process(Audio::from_buffer(left, length, sample_rate),
          Audio::from_buffer(right, length, sample_rate));
  return SONARE_OK;
  SONARE_C_CATCH
}

/// Shared body of the mono repair entry points, which differ only in their
/// result type and the core call. @p process returns the repaired audio and its
/// C report; nothing reaches @p out until both exist.
template <typename CResult, typename Read, typename Check, typename Fn>
SonareError run_mono(const char* name, Read read, Check config_ok, const float* samples,
                     size_t length, int sample_rate, CResult* out, Fn process) {
  SONARE_C_ZERO_OUTS(out);

  const SonareError err = validate_audio_params(name, samples, length, sample_rate);
  if (err != SONARE_OK) return err;
  const SonareError config_err = check_config(read, config_ok);
  if (config_err != SONARE_OK) return config_err;
  SONARE_C_REQUIRE_NONNULL(out);

  SONARE_C_TRY
  auto produced = process(Audio::from_buffer(samples, length, sample_rate));
  float* data = nullptr;
  size_t data_length = 0;
  const SonareError copied = copy_audio_result(produced.first, &data, &data_length);
  if (copied != SONARE_OK) return copied;
  out->samples = data;
  out->length = data_length;
  out->report = produced.second;
  return SONARE_OK;
  SONARE_C_CATCH
}

/// Release a mono repair result's samples and empty it, so a second release is a no-op.
template <typename CResult>
void free_mono_samples(CResult* result) {
  if (result == nullptr) return;
  delete[] result->samples;
  *result = {};
}

/// Release a channel-linked result's planes and empty it, so a second release is a no-op.
template <typename CResult>
void free_linked_channels(CResult* result) {
  if (result == nullptr) return;
  if (result->channels != nullptr) {
    for (size_t c = 0; c < result->num_channels; ++c) delete[] result->channels[c];
  }
  delete[] result->channels;
  *result = {};
}

/// Copy a stereo core result's channels into @p out and record the length.
template <typename StereoResult, typename CResult>
void fill_stereo_channels(const StereoResult& result, CResult* out) {
  copy_stereo_channels(result.left.data(), result.right.data(), result.left.size(), &out->left,
                       &out->right, &out->length);
}

}  // namespace

void StructTraits<SonareDeclickConfig>::init_defaults(SonareDeclickConfig* config) noexcept {
  sonare_c_mastering_defaults::init_defaults(config);
}

void sonare_declick_config_init(SonareDeclickConfig* config) {
  if (config == nullptr) return;
  init_prefix(config, StructTraits<SonareDeclickConfig>::kReleased[0]);
}

void StructTraits<SonareDenoiseClassicalConfig>::init_defaults(
    SonareDenoiseClassicalConfig* config) noexcept {
  sonare_c_mastering_defaults::init_defaults(config);
}

void sonare_denoise_classical_config_init(SonareDenoiseClassicalConfig* config) {
  if (config == nullptr) return;
  init_prefix(config, StructTraits<SonareDenoiseClassicalConfig>::kReleased[0]);
}

void StructTraits<SonareDeclipConfig>::init_defaults(SonareDeclipConfig* config) noexcept {
  sonare_c_mastering_defaults::init_defaults(config);
}

void sonare_declip_config_init(SonareDeclipConfig* config) {
  if (config == nullptr) return;
  init_prefix(config, StructTraits<SonareDeclipConfig>::kReleased[0]);
}

void StructTraits<SonareDecrackleConfig>::init_defaults(SonareDecrackleConfig* config) noexcept {
  sonare_c_mastering_defaults::init_defaults(config);
}

void sonare_decrackle_config_init(SonareDecrackleConfig* config) {
  if (config == nullptr) return;
  init_prefix(config, StructTraits<SonareDecrackleConfig>::kReleased[0]);
}

void StructTraits<SonareDehumConfig>::init_defaults(SonareDehumConfig* config) noexcept {
  sonare_c_mastering_defaults::init_defaults(config);
}

void sonare_dehum_config_init(SonareDehumConfig* config) {
  if (config == nullptr) return;
  init_prefix(config, StructTraits<SonareDehumConfig>::kReleased[0]);
}

void StructTraits<SonareDereverbClassicalConfig>::init_defaults(
    SonareDereverbClassicalConfig* config) noexcept {
  sonare_c_mastering_defaults::init_defaults(config);
}

void sonare_dereverb_classical_config_init(SonareDereverbClassicalConfig* config) {
  if (config == nullptr) return;
  init_prefix(config, StructTraits<SonareDereverbClassicalConfig>::kReleased[0]);
}

void StructTraits<SonareTrimSilenceConfig>::init_defaults(
    SonareTrimSilenceConfig* config) noexcept {
  sonare_c_mastering_defaults::init_defaults(config);
}

void sonare_trim_silence_config_init(SonareTrimSilenceConfig* config) {
  if (config == nullptr) return;
  init_prefix(config, StructTraits<SonareTrimSilenceConfig>::kReleased[0]);
}

SonareError sonare_mastering_repair_declick(const float* samples, size_t length, int sample_rate,
                                            const SonareDeclickConfig* config,
                                            SonareDeclickResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDeclickConfig> given;
  return run_mono(
      "samples",
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_declick_config(given)); }, samples, length, sample_rate, out,
      [&](const Audio& audio) {
        sonare::mastering::repair::DeclickReport report;
        Audio result =
            sonare::mastering::repair::declick(audio, to_cpp_declick_config(given), &report);
        return std::make_pair(std::move(result), to_c_declick_report(report));
      });
}

SonareError sonare_mastering_repair_declick_stereo(const float* left, const float* right,
                                                   size_t length, int sample_rate,
                                                   const SonareDeclickConfig* config,
                                                   SonareDeclickStereoResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDeclickConfig> given;
  SONARE_C_TRY
  return run_stereo(
      "left", "right",
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_declick_config(given)); }, left, right, length, sample_rate, out,
      [&](const Audio& l, const Audio& r) {
        const auto result =
            sonare::mastering::repair::declick_stereo(l, r, to_cpp_declick_config(given));
        out->left_report = to_c_declick_report(result.left_report);
        out->right_report = to_c_declick_report(result.right_report);
        fill_stereo_channels(result, out);
      });
  SONARE_C_CATCH
}

SonareError sonare_mastering_repair_detect_clicks(const float* samples, size_t length,
                                                  int sample_rate,
                                                  const SonareDeclickConfig* config,
                                                  SonareClickDetection* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDeclickConfig> given;
  return run_detection(
      "samples", samples, length, sample_rate,
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_declick_config(given)); }, out,
      [&] {
        return to_c_click_detection(sonare::mastering::repair::detect_clicks(
            samples, length, sample_rate, to_cpp_declick_config(given)));
      });
}

SonareError sonare_mastering_repair_denoise_classical(const float* samples, size_t length,
                                                      int sample_rate,
                                                      const SonareDenoiseClassicalConfig* config,
                                                      SonareDenoiseResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDenoiseClassicalConfig> given;
  return run_mono(
      "samples",
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_denoise_config(given)); }, samples, length, sample_rate, out,
      [&](const Audio& audio) {
        sonare::mastering::repair::DenoiseReport report;
        Audio result = sonare::mastering::repair::denoise_classical(
            audio, to_cpp_denoise_config(given), &report);
        return std::make_pair(std::move(result), to_c_denoise_report(report));
      });
}

SonareError sonare_mastering_repair_denoise_classical_stereo(
    const float* left, const float* right, size_t length, int sample_rate,
    const SonareDenoiseClassicalConfig* config, SonareDenoiseStereoResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDenoiseClassicalConfig> given;
  SONARE_C_TRY
  // Mirrors the mono entry's pre-check so the two agree on which configs they
  // reject before the core ever sees them.
  return run_stereo(
      "left", "right",
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_denoise_config(given)); }, left, right, length, sample_rate, out,
      [&](const Audio& l, const Audio& r) {
        const auto result =
            sonare::mastering::repair::denoise_classical_stereo(l, r, to_cpp_denoise_config(given));
        out->report = to_c_denoise_report(result.report);
        fill_stereo_channels(result, out);
      });
  SONARE_C_CATCH
}

SonareError sonare_mastering_repair_denoise_classical_linked(
    const float* const* channels, size_t num_channels, size_t length, int sample_rate,
    const SonareDenoiseClassicalConfig* config, SonareDenoiseLinkedResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDenoiseClassicalConfig> given;
  // Mirrors the mono and stereo entries' pre-check so the three agree on which
  // configs they reject before the core ever sees them.
  return run_linked(
      "channels", channels, num_channels, length, sample_rate,
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_denoise_config(given)); }, out,
      [&](const Audio* const* inputs, std::vector<Audio>* produced) {
        return to_c_denoise_report(sonare::mastering::repair::denoise_classical_linked(
            inputs, num_channels, produced, to_cpp_denoise_config(given)));
      });
}

SonareError sonare_mastering_repair_detect_noise_floor(const float* samples, size_t length,
                                                       int sample_rate,
                                                       const SonareDenoiseClassicalConfig* config,
                                                       SonareNoiseDetection* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDenoiseClassicalConfig> given;
  return run_detection(
      "samples", samples, length, sample_rate,
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_denoise_config(given)); }, out,
      [&] {
        return to_c_noise_detection(sonare::mastering::repair::detect_noise_floor(
            samples, length, sample_rate, to_cpp_denoise_config(given)));
      });
}

SonareError sonare_mastering_repair_noise_band_bins(int n_fft, int sample_rate, int* out_bins) {
  SONARE_C_API_ENTRY;
  static_assert(SONARE_REPAIR_NOISE_BAND_EDGE_COUNT ==
                    static_cast<int>(sonare::mastering::common::kRepairNoiseBandCount) + 1,
                "C band edge array must match the core's band count");
  // Zeroed before any validation return, so a caller that ignores the error code
  // reads empty bands rather than whatever its stack slot held.
  if (out_bins != nullptr) {
    std::memset(out_bins, 0, SONARE_REPAIR_NOISE_BAND_EDGE_COUNT * sizeof(int));
  }
  if (const SonareError err = run_validation([&] {
        util::check::power_of_two_within(n_fft, sonare_c_detail::kNoiseBandFftSizeDomain, "n_fft");
        util::check::integer_within(sample_rate, sonare_c_detail::kNoiseBandSampleRateDomain,
                                    "sample_rate");
      });
      err != SONARE_OK) {
    return err;
  }
  SONARE_C_REQUIRE_NONNULL(out_bins);

  SONARE_C_TRY
  sonare::mastering::common::repair_noise_band_bins(n_fft, sample_rate, out_bins);
  return SONARE_OK;
  SONARE_C_CATCH
}

SonareError sonare_mastering_repair_declip(const float* samples, size_t length, int sample_rate,
                                           const SonareDeclipConfig* config,
                                           SonareDeclipResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDeclipConfig> given;
  return run_mono(
      "samples",
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_declip_config(given, false)); }, samples, length, sample_rate, out,
      [&](const Audio& audio) {
        sonare::mastering::repair::DeclipReport report;
        Audio result =
            sonare::mastering::repair::declip(audio, to_cpp_declip_config(given, false), &report);
        return std::make_pair(std::move(result), to_c_declip_report(report));
      });
}

SonareError sonare_mastering_repair_declip_stereo(const float* left, const float* right,
                                                  size_t length, int sample_rate,
                                                  const SonareDeclipConfig* config,
                                                  SonareDeclipStereoResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDeclipConfig> given;
  SONARE_C_TRY
  return run_stereo(
      "left", "right",
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_declip_config(given, true)); }, left, right, length, sample_rate,
      out,
      [&](const Audio& l, const Audio& r) {
        const auto result =
            sonare::mastering::repair::declip_stereo(l, r, to_cpp_declip_config(given, true));
        out->left_report = to_c_declip_report(result.left_report);
        out->right_report = to_c_declip_report(result.right_report);
        fill_stereo_channels(result, out);
      });
  SONARE_C_CATCH
}

SonareError sonare_mastering_repair_detect_clipping(const float* samples, size_t length,
                                                    int sample_rate,
                                                    const SonareDeclipConfig* config,
                                                    SonareClipDetection* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDeclipConfig> given;
  return run_detection(
      "samples", samples, length, sample_rate,
      // link_channels does not reach a detection, so only its 0/1 domain is checked.
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_declip_config(given, true)); }, out,
      [&] {
        return to_c_clip_detection(sonare::mastering::repair::detect_clipping(
            samples, length, sample_rate, to_cpp_declip_config(given, true)));
      });
}

SonareError sonare_mastering_repair_decrackle(const float* samples, size_t length, int sample_rate,
                                              const SonareDecrackleConfig* config,
                                              SonareDecrackleResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDecrackleConfig> given;
  return run_mono(
      "samples",
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_decrackle_config(given)); }, samples, length, sample_rate, out,
      [&](const Audio& audio) {
        sonare::mastering::repair::DecrackleReport report;
        Audio result =
            sonare::mastering::repair::decrackle(audio, to_cpp_decrackle_config(given), &report);
        return std::make_pair(std::move(result), to_c_decrackle_report(report));
      });
}

SonareError sonare_mastering_repair_decrackle_stereo(const float* left, const float* right,
                                                     size_t length, int sample_rate,
                                                     const SonareDecrackleConfig* config,
                                                     SonareDecrackleStereoResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDecrackleConfig> given;
  SONARE_C_TRY
  return run_stereo(
      "left", "right",
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_decrackle_config(given)); }, left, right, length, sample_rate, out,
      [&](const Audio& l, const Audio& r) {
        const auto result =
            sonare::mastering::repair::decrackle_stereo(l, r, to_cpp_decrackle_config(given));
        out->left_report = to_c_decrackle_report(result.left_report);
        out->right_report = to_c_decrackle_report(result.right_report);
        fill_stereo_channels(result, out);
      });
  SONARE_C_CATCH
}

SonareError sonare_mastering_repair_detect_crackle(const float* samples, size_t length,
                                                   int sample_rate,
                                                   const SonareDecrackleConfig* config,
                                                   SonareCrackleDetection* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDecrackleConfig> given;
  return run_detection(
      "samples", samples, length, sample_rate,
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_decrackle_config(given)); }, out,
      [&] {
        return to_c_crackle_detection(sonare::mastering::repair::detect_crackle(
            samples, length, sample_rate, to_cpp_decrackle_config(given)));
      });
}

SonareError sonare_mastering_repair_dehum(const float* samples, size_t length, int sample_rate,
                                          const SonareDehumConfig* config, SonareDehumResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDehumConfig> given;
  return run_mono(
      "samples",
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_dehum_config(given)); }, samples, length, sample_rate, out,
      [&](const Audio& audio) {
        sonare::mastering::repair::DehumReport report;
        Audio result = sonare::mastering::repair::dehum(audio, to_cpp_dehum_config(given), &report);
        return std::make_pair(std::move(result), to_c_dehum_report(report));
      });
}

SonareError sonare_mastering_repair_dehum_stereo(const float* left, const float* right,
                                                 size_t length, int sample_rate,
                                                 const SonareDehumConfig* config,
                                                 SonareDehumStereoResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDehumConfig> given;
  SONARE_C_TRY
  return run_stereo(
      "left", "right",
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_dehum_config(given)); }, left, right, length, sample_rate, out,
      [&](const Audio& l, const Audio& r) {
        const auto result =
            sonare::mastering::repair::dehum_stereo(l, r, to_cpp_dehum_config(given));
        out->left_report = to_c_dehum_report(result.left_report);
        out->right_report = to_c_dehum_report(result.right_report);
        fill_stereo_channels(result, out);
      });
  SONARE_C_CATCH
}

SonareError sonare_mastering_repair_detect_hum(const float* samples, size_t length, int sample_rate,
                                               const SonareDehumConfig* config,
                                               SonareHumDetection* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDehumConfig> given;
  return run_detection(
      "samples", samples, length, sample_rate,
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_dehum_config(given)); }, out,
      [&] {
        return to_c_hum_detection(sonare::mastering::repair::detect_hum(
            samples, length, sample_rate, to_cpp_dehum_config(given)));
      });
}

SonareError sonare_mastering_repair_dereverb_classical(const float* samples, size_t length,
                                                       int sample_rate,
                                                       const SonareDereverbClassicalConfig* config,
                                                       SonareDereverbResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDereverbClassicalConfig> given;
  return run_mono(
      "samples",
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_dereverb_config(given)); }, samples, length, sample_rate, out,
      [&](const Audio& audio) {
        sonare::mastering::repair::DereverbReport report;
        Audio result = sonare::mastering::repair::dereverb_classical(
            audio, to_cpp_dereverb_config(given), &report);
        return std::make_pair(std::move(result), to_c_dereverb_report(report));
      });
}

SonareError sonare_mastering_repair_dereverb_classical_stereo(
    const float* left, const float* right, size_t length, int sample_rate,
    const SonareDereverbClassicalConfig* config, SonareDereverbStereoResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDereverbClassicalConfig> given;
  SONARE_C_TRY
  // Mirrors the mono entry's pre-check, which bounds hop_length by n_fft where
  // the denoise pair only requires it positive.
  return run_stereo(
      "left", "right",
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_dereverb_config(given)); }, left, right, length, sample_rate, out,
      [&](const Audio& l, const Audio& r) {
        const auto result = sonare::mastering::repair::dereverb_classical_stereo(
            l, r, to_cpp_dereverb_config(given));
        out->report = to_c_dereverb_report(result.report);
        fill_stereo_channels(result, out);
      });
  SONARE_C_CATCH
}

SonareError sonare_mastering_repair_dereverb_classical_linked(
    const float* const* channels, size_t num_channels, size_t length, int sample_rate,
    const SonareDereverbClassicalConfig* config, SonareDereverbLinkedResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDereverbClassicalConfig> given;
  // Mirrors the mono and stereo entries' pre-check so the three agree on which
  // configs they reject before the core ever sees them.
  return run_linked(
      "channels", channels, num_channels, length, sample_rate,
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_dereverb_config(given)); }, out,
      [&](const Audio* const* inputs, std::vector<Audio>* produced) {
        return to_c_dereverb_report(sonare::mastering::repair::dereverb_classical_linked(
            inputs, num_channels, produced, to_cpp_dereverb_config(given)));
      });
}

SonareError sonare_mastering_repair_detect_reverb(const float* samples, size_t length,
                                                  int sample_rate,
                                                  const SonareDereverbClassicalConfig* config,
                                                  SonareReverbDetection* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareDereverbClassicalConfig> given;
  return run_detection(
      "samples", samples, length, sample_rate,
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_dereverb_config(given)); }, out,
      [&] {
        return to_c_reverb_detection(sonare::mastering::repair::detect_reverb(
            samples, length, sample_rate, to_cpp_dereverb_config(given)));
      });
}

SonareError sonare_mastering_repair_trim_silence(const float* samples, size_t length,
                                                 int sample_rate,
                                                 const SonareTrimSilenceConfig* config,
                                                 SonareTrimSilenceResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareTrimSilenceConfig> given;
  return run_mono(
      "samples",
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_trim_silence_config(given)); }, samples, length, sample_rate, out,
      [&](const Audio& audio) {
        sonare::mastering::repair::TrimReport report;
        Audio result = sonare::mastering::repair::trim_silence(
            audio, to_cpp_trim_silence_config(given), &report);
        return std::make_pair(std::move(result), to_c_trim_report(report));
      });
}

SonareError sonare_mastering_repair_trim_silence_stereo(const float* left, const float* right,
                                                        size_t length, int sample_rate,
                                                        const SonareTrimSilenceConfig* config,
                                                        SonareTrimSilenceStereoResult* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareTrimSilenceConfig> given;
  SONARE_C_TRY
  return run_stereo(
      "left", "right",
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_trim_silence_config(given)); }, left, right, length, sample_rate,
      out,
      [&](const Audio& l, const Audio& r) {
        const auto result =
            sonare::mastering::repair::trim_silence_stereo(l, r, to_cpp_trim_silence_config(given));
        out->report = to_c_trim_report(result.report);
        out->left_range = to_c_trim_range(result.left_range);
        out->right_range = to_c_trim_range(result.right_range);
        // A trimmed pair can come back empty, which no other repair stereo entry can
        // produce. Hand back (NULL, 0) rather than a zero-length allocation, matching
        // the empty-result policy the mono entries take through copy_audio_result.
        if (!result.left.empty()) fill_stereo_channels(result, out);
      });
  SONARE_C_CATCH
}

SonareError sonare_mastering_repair_detect_trim_range(const float* samples, size_t length,
                                                      int sample_rate,
                                                      const SonareTrimSilenceConfig* config,
                                                      SonareTrimRange* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareTrimSilenceConfig> given;
  return run_detection(
      "samples", samples, length, sample_rate,
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_trim_silence_config(given)); }, out,
      [&] {
        return to_c_trim_range(sonare::mastering::repair::detect_trim_range(
            samples, length, sample_rate, to_cpp_trim_silence_config(given)));
      });
}

SonareError sonare_mastering_repair_detect_trim_range_stereo(const float* left, const float* right,
                                                             size_t length, int sample_rate,
                                                             const SonareTrimSilenceConfig* config,
                                                             SonareTrimRange* out) {
  SONARE_C_API_ENTRY;
  std::optional<SonareTrimSilenceConfig> given;
  // Cleared before any validation return, so a rejected call hands back a zero
  // range rather than whatever the caller's stack slot held.
  SONARE_C_ZERO_OUTS(out);

  SonareError err = validate_stereo_audio_params("left", "right", left, right, length, sample_rate);
  if (err != SONARE_OK) return err;
  err = check_config(
      [&] {
        if (config != nullptr) given = read_struct(config, "config");
      },
      [&] { validate_cpp(to_cpp_trim_silence_config(given)); });
  if (err != SONARE_OK) return err;
  SONARE_C_REQUIRE_NONNULL(out);

  SONARE_C_TRY
  *out = to_c_trim_range(sonare::mastering::repair::detect_trim_range_stereo(
      left, right, length, sample_rate, to_cpp_trim_silence_config(given)));
  return SONARE_OK;
  SONARE_C_CATCH
}

SonareError sonare_mastering_repair_dereverb_apply_room_estimate(
    const SonareRoomEstimate* estimate, SonareDereverbClassicalConfig* config) {
  SONARE_C_API_ENTRY;
  SONARE_C_REQUIRE_NONNULL(estimate);
  SONARE_C_REQUIRE_NONNULL(config);
  SONARE_C_TRY
  std::vector<float> bands;
  if (estimate->rt60_bands != nullptr && estimate->band_count > 0) {
    bands.assign(estimate->rt60_bands, estimate->rt60_bands + estimate->band_count);
  }
  // Round-trips through the C++ config so the mapping lives in one place; only
  // the two fields a measurement determines are written back.
  const SonareDereverbClassicalConfig given = read_struct(config, "config");
  sonare::mastering::repair::DereverbClassicalConfig cpp = to_cpp_dereverb_config(given);
  sonare::mastering::repair::apply_room_measurement(cpp, sonare::mid_frequency_rt60(bands),
                                                    estimate->volume);
  config->t60_sec = cpp.t60_sec;
  config->late_delay_ms = cpp.late_delay_ms;
  return SONARE_OK;
  SONARE_C_CATCH
}

SonareError sonare_mastering_repair_analyze(const float* const* channels, size_t num_channels,
                                            size_t length, int sample_rate,
                                            const char* request_json, char** json_out) {
  SONARE_C_API_ENTRY;
  SONARE_C_ZERO_OUTS(json_out);
  SONARE_C_REQUIRE_NONNULL(channels);
  if (const SonareError err = require_channel_count(num_channels); err != SONARE_OK) return err;
  for (size_t c = 0; c < num_channels; ++c) {
    const SonareError err = validate_audio_params("channels", channels[c], length, sample_rate);
    if (err != SONARE_OK) return err;
  }
  SONARE_C_REQUIRE_NONNULL(json_out);

  SONARE_C_TRY
  *json_out = copy_string(sonare::mastering::assistant::repair_analyze_json(
      channels, num_channels, length, sample_rate, request_json ? request_json : ""));
  return SONARE_OK;
  SONARE_C_CATCH
}

SonareError sonare_mastering_repair_apply(const float* const* channels, size_t num_channels,
                                          size_t length, int sample_rate, const char* stages_json,
                                          SonareMasteringProgressCallback callback, void* user_data,
                                          float* const* out_channels, char** reports_json_out,
                                          SonareCancelCallback cancel_cb, void* cancel_user_data) {
  SONARE_C_API_ENTRY;
  SONARE_C_ZERO_OUTS(reports_json_out);
  SONARE_C_REQUIRE_NONNULL(channels);
  if (const SonareError err = require_channel_count(num_channels); err != SONARE_OK) return err;
  for (size_t c = 0; c < num_channels; ++c) {
    const SonareError err = validate_audio_params("channels", channels[c], length, sample_rate);
    if (err != SONARE_OK) return err;
  }
  SONARE_C_REQUIRE_NONNULL(out_channels);
  if (const SonareError err = require_output_planes(out_channels, num_channels); err != SONARE_OK) {
    return err;
  }
  SONARE_C_REQUIRE_NONNULL(reports_json_out);

  SONARE_C_TRY
  sonare::mastering::assistant::RepairProgressCallback progress;
  if (callback) {
    progress = [callback, user_data](float done, const char* stage) {
      callback(done, stage, user_data);
    };
  }
  sonare::mastering::assistant::RepairCancelCallback cancel;
  if (cancel_cb) {
    cancel = [cancel_cb, cancel_user_data] { return cancel_cb(cancel_user_data) != 0; };
  }
  std::string reports;
  std::unique_ptr<char[]> staged_report;
  if (!sonare::mastering::assistant::repair_apply_json(
          channels, num_channels, length, sample_rate, stages_json ? stages_json : "", out_channels,
          &reports, progress, cancel,
          [&](const std::string& report) { staged_report.reset(copy_string(report)); })) {
    sonare_c_detail::set_last_error_static(SONARE_ERROR_CANCELLED, "repair was cancelled");
    return SONARE_ERROR_CANCELLED;
  }
  *reports_json_out = staged_report.release();
  return SONARE_OK;
  SONARE_C_CATCH
}

void sonare_free_declick_result(SonareDeclickResult* result) { free_mono_samples(result); }

void sonare_free_declick_stereo_result(SonareDeclickStereoResult* result) {
  sonare_c_mastering_detail::free_stereo_channels(result);
}

void sonare_free_denoise_result(SonareDenoiseResult* result) { free_mono_samples(result); }

void sonare_free_denoise_linked_result(SonareDenoiseLinkedResult* result) {
  free_linked_channels(result);
}

void sonare_free_denoise_stereo_result(SonareDenoiseStereoResult* result) {
  sonare_c_mastering_detail::free_stereo_channels(result);
}

void sonare_free_declip_result(SonareDeclipResult* result) { free_mono_samples(result); }

void sonare_free_declip_stereo_result(SonareDeclipStereoResult* result) {
  sonare_c_mastering_detail::free_stereo_channels(result);
}

void sonare_free_decrackle_result(SonareDecrackleResult* result) { free_mono_samples(result); }

void sonare_free_decrackle_stereo_result(SonareDecrackleStereoResult* result) {
  sonare_c_mastering_detail::free_stereo_channels(result);
}

void sonare_free_dehum_result(SonareDehumResult* result) { free_mono_samples(result); }

void sonare_free_dehum_stereo_result(SonareDehumStereoResult* result) {
  sonare_c_mastering_detail::free_stereo_channels(result);
}

void sonare_free_dereverb_result(SonareDereverbResult* result) { free_mono_samples(result); }

void sonare_free_dereverb_linked_result(SonareDereverbLinkedResult* result) {
  free_linked_channels(result);
}

void sonare_free_dereverb_stereo_result(SonareDereverbStereoResult* result) {
  sonare_c_mastering_detail::free_stereo_channels(result);
}

void sonare_free_trim_silence_result(SonareTrimSilenceResult* result) { free_mono_samples(result); }

void sonare_free_trim_silence_stereo_result(SonareTrimSilenceStereoResult* result) {
  sonare_c_mastering_detail::free_stereo_channels(result);
}
