#ifndef SONARE_C_MASTERING_HELPERS_H_
#define SONARE_C_MASTERING_HELPERS_H_

#include <sonare/sonare_c.h>

#include <array>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "core/audio.h"
#include "mastering/api/chain.h"
#include "mastering/api/master_audio_selector.h"
#include "mastering/api/named_processor.h"
#include "mastering/api/presets.h"
#include "mastering/assistant/config_from_params.h"
#include "mastering/assistant/suggester.h"
#include "mastering/maximizer/loudness_optimize.h"
#include "sonare_c_internal.h"
#include "util/parameter_bag_keys.h"
#include "util/parameter_checks.h"

namespace sonare_c_mastering_detail {

/// Respells a structured bag refusal using the declared keys of the C entry.
template <typename Call>
decltype(auto) with_c_bag_keys(std::string_view entry, Call&& call) {
  try {
    return call();
  } catch (const sonare::SonareParameterRefusal& refusal) {
    if (refusal.form() == sonare::SonareParameterRefusal::Form::UnknownKey) throw;
    throw refusal.respelled(
        refusal.code(),
        [entry](const std::string& subject) {
          const auto key = sonare::util::parameter_bag_key(entry, subject);
          if (key != subject || sonare::util::parameter_bag_subject(entry, subject) != subject) {
            return "params." + std::string(key);
          }
          return subject;
        },
        refusal.caller_spelled());
  }
}

/// @brief Canonical field paths the capability catalog emits.
/// @details Rooted at the catalog object. The `processors` interior repeats
/// sonare::mastering::api::processor_catalog_schema_paths() under a prefix; a
/// test holds the two to each other, because the list is written out literally
/// so that a reader outside this language can parse it.
const std::vector<std::string>& capability_catalog_schema_paths();

inline sonare::mastering::maximizer::LoudnessOptimizeConfig to_cpp_config(
    const SonareMasteringConfig* config) {
  sonare::mastering::maximizer::LoudnessOptimizeConfig cpp;
  if (config) {
    sonare_c_detail::require_struct_size(config->struct_size, sizeof(SonareMasteringConfig),
                                         "config", "sonare_mastering_config_init");
    cpp.target_lufs = config->target_lufs;
    cpp.ceiling_dbtp = config->ceiling_dbtp;
    // The loudness validator refuses an oversample outside {1, 2, 4, 8, 16} and a
    // non-positive release.
    cpp.true_peak_oversample = config->true_peak_oversample;
    cpp.release_ms = config->release_ms;
    cpp.apply_gain_at_input_rate = config->apply_gain_at_input_rate != 0;
  }
  return cpp;
}

inline std::vector<sonare::mastering::api::Param> to_params(const SonareMasteringParam* params,
                                                            size_t count) {
  std::vector<sonare::mastering::api::Param> out;
  out.reserve(count);
  for (size_t index = 0; index < count; ++index) {
    if (params[index].key) {
      out.push_back({params[index].key, params[index].value});
    }
  }
  return out;
}

inline sonare::mastering::assistant::AssistantConfig to_assistant_config(
    const SonareMasteringParam* params, size_t count) {
  const std::vector<sonare::mastering::api::Param> parsed = to_params(params, count);
  return sonare::util::check::under_member("params", [&] {
    return sonare::mastering::assistant::assistant_config_from_params(parsed.data(), parsed.size());
  });
}

inline sonare::mastering::assistant::AudioProfileConfig to_audio_profile_config(
    const SonareMasteringParam* params, size_t count) {
  const std::vector<sonare::mastering::api::Param> parsed = to_params(params, count);
  return sonare::util::check::under_member("params", [&] {
    return sonare::mastering::assistant::audio_profile_config_from_params(parsed.data(),
                                                                          parsed.size());
  });
}

// Copy the optional stage counts of a core mastering result into a C result struct; a count the
// core left absent reads as 0 with its has_ flag clear.
template <typename CoreResultT, typename CResultT>
inline void set_declip_count(const CoreResultT& result, CResultT* out) {
  out->declip_unreconstructed_runs = result.declip_unreconstructed_runs.value_or(0);
  out->has_declip_unreconstructed_runs = result.declip_unreconstructed_runs ? 1 : 0;
}

// Both counts of a named-processor result; a chain result carries only the declip one.
template <typename CoreResultT, typename CResultT>
inline void set_stage_counts(const CoreResultT& result, CResultT* out) {
  set_declip_count(result, out);
  out->quantize_clipped_samples = result.quantize_clipped_samples.value_or(0);
  out->has_quantize_clipped_samples = result.quantize_clipped_samples ? 1 : 0;
}

inline void set_mastering_result(const sonare::mastering::api::MonoResult& result,
                                 SonareMasteringResult* out) {
  out->length = result.samples.size();
  out->sample_rate = result.sample_rate;
  out->input_lufs = result.input_lufs;
  out->output_lufs = result.output_lufs;
  out->applied_gain_db = result.applied_gain_db;
  out->latency_samples = result.latency_samples;
  out->loudness_target_limited = result.loudness_target_limited ? 1 : 0;
  out->non_finite_substitution_count = result.non_finite_substitution_count;
  set_stage_counts(result, out);
  std::unique_ptr<float[]> processed(new float[out->length]);
  std::memcpy(processed.get(), result.samples.data(), out->length * sizeof(float));
  out->samples = sonare_c_detail::release_array(processed);
}

inline char** copy_stage_array(const std::vector<std::string>& stages) {
  if (stages.empty()) return nullptr;
  std::unique_ptr<char*[]> out(new char*[stages.size()]);
  for (size_t i = 0; i < stages.size(); ++i) {
    out[i] = nullptr;
  }
  // Free the partially-copied strings if a copy_string throws (bad_alloc):
  // the unique_ptr above only releases the pointer array, not its elements.
  try {
    for (size_t i = 0; i < stages.size(); ++i) {
      out[i] = sonare_c_detail::copy_string(stages[i]);
    }
  } catch (...) {
    for (size_t i = 0; i < stages.size(); ++i) {
      delete[] out[i];
    }
    throw;
  }
  return out.release();
}

// Zero the chain-metric fields (true peak, LRA, per-stage gain reductions) so a
// validation-failure early return leaves them safe to pass to the matching free
// function. Works for both mono and stereo chain-result structs (identical
// field names). @c stages / @c stages_count are zeroed separately by callers.
template <typename ChainResultT>
inline void zero_chain_metrics(ChainResultT* out) {
  out->output_true_peak_dbtp = 0.0f;
  out->output_loudness_range_lu = 0.0f;
  out->loudness_target_limited = 0;
  out->non_finite_substitution_count = 0;
  out->loudness_gain_db = 0.0f;
  out->declip_unreconstructed_runs = 0;
  out->has_declip_unreconstructed_runs = 0;
  out->stage_gain_reduction_stages = nullptr;
  out->stage_gain_reduction_values = nullptr;
  out->stage_gain_reductions_count = 0;
  std::memset(&out->report, 0, sizeof(out->report));
}

inline SonareError validate_reference_audio(const float* reference, size_t reference_length,
                                            int reference_sample_rate, const char* subject) {
  return sonare_c_detail::run_validation([&] {
    constexpr std::array<sonare_c_detail::CName, 1> kNames{
        {{"sample_rate", "reference_sample_rate"}}};
    sonare_c_detail::with_c_names(kNames, [&] {
      sonare::validate_offline_audio_input(subject, reference, reference_length,
                                           reference_sample_rate);
    });
  });
}

// Validate both channels of a stereo pair, left first.
inline SonareError validate_stereo_audio_params(const char* left_name, const char* right_name,
                                                const float* left, const float* right,
                                                size_t length, int sample_rate) {
  SonareError err = sonare_c_detail::validate_audio_params(left_name, left, length, sample_rate);
  if (err != SONARE_OK) return err;
  return sonare_c_detail::validate_audio_params(right_name, right, length, sample_rate);
}

// Copy a stereo pair into two freshly allocated arrays and release them to the
// caller. Both arrays are allocated before the pointers or the length are written.
inline void copy_stereo_channels(const float* left, const float* right, size_t length,
                                 float** out_left, float** out_right, size_t* out_length) {
  std::unique_ptr<float[]> left_out(new float[length]);
  std::unique_ptr<float[]> right_out(new float[length]);
  std::memcpy(left_out.get(), left, length * sizeof(float));
  std::memcpy(right_out.get(), right, length * sizeof(float));
  *out_left = sonare_c_detail::release_array(left_out);
  *out_right = sonare_c_detail::release_array(right_out);
  *out_length = length;
}

// Release the two channels copy_stereo_channels handed out and empty the pair, so a
// second release is a no-op.
template <typename StereoResult>
void free_stereo_channels(StereoResult* result) {
  if (result == nullptr) return;
  delete[] result->left;
  delete[] result->right;
  *result = {};
}

// Define a chain result before any validation return, so a rejected call hands
// back a defined struct rather than the caller's untouched stack slot.
inline void clear_chain_result(SonareMasteringChainResult* out, int sample_rate) {
  out->samples = nullptr;
  out->length = 0;
  out->sample_rate = sample_rate;
  out->input_lufs = 0.0f;
  out->output_lufs = 0.0f;
  out->applied_gain_db = 0.0f;
  out->stages = nullptr;
  out->stages_count = 0;
  zero_chain_metrics(out);
}

inline void clear_chain_result(SonareMasteringChainStereoResult* out, int sample_rate) {
  out->left = nullptr;
  out->right = nullptr;
  out->length = 0;
  out->sample_rate = sample_rate;
  out->input_lufs = 0.0f;
  out->output_lufs = 0.0f;
  out->applied_gain_db = 0.0f;
  out->stages = nullptr;
  out->stages_count = 0;
  zero_chain_metrics(out);
}

/// @brief Resolves the chain from a preset, an overrides object, or both.
inline sonare::mastering::api::MasteringChainConfig preset_chain_config(
    const char* preset, const char* overrides_json) {
  namespace api = sonare::mastering::api;
  constexpr std::string_view kRoot = "overrides";
  api::require_master_audio_selector(preset != nullptr, overrides_json != nullptr,
                                     "overrides_json");
  if (preset == nullptr) {
    return api::chain_config_from_json(api::chain_params_document(overrides_json, kRoot),
                                       api::chain_params_argument(kRoot));
  }
  auto config = api::preset_config(api::preset_from_string(preset));
  if (overrides_json == nullptr) return config;
  return api::chain_config_overrides_from_json(std::move(config),
                                               api::chain_params_document(overrides_json, kRoot),
                                               api::chain_params_argument(kRoot));
}

/// @brief The streaming chain the caller's @p config_json object describes (its defaults when
///        NULL), refused under the root `config`.
inline sonare::mastering::api::MasteringChainConfig streaming_chain_config(
    const char* config_json) {
  namespace api = sonare::mastering::api;
  constexpr std::string_view kRoot = "config";
  return api::streaming_chain_config_from_json(config_json == nullptr
                                                   ? std::string("{\"params\":{}}")
                                                   : api::chain_params_document(config_json, kRoot),
                                               api::chain_params_argument(kRoot));
}

inline void attach_chain_callbacks(sonare::mastering::api::MasteringChain& chain,
                                   SonareMasteringProgressCallback callback, void* user_data,
                                   SonareCancelCallback cancel_cb, void* cancel_user_data) {
  if (callback) {
    chain.set_progress_callback([callback, user_data](float progress, const char* stage) {
      callback(progress, stage, user_data);
    });
  }
  if (cancel_cb) {
    chain.set_cancel_callback(
        [cancel_cb, cancel_user_data]() { return cancel_cb(cancel_user_data) != 0; });
  }
}

inline void set_mastering_loudness_summary(
    const sonare::mastering::api::MasteringLoudnessSummary& summary,
    SonareMasteringLoudnessSummary* out) {
  out->integrated_lufs = summary.integrated_lufs;
  out->max_momentary_lufs = summary.max_momentary_lufs;
  out->max_short_term_lufs = summary.max_short_term_lufs;
  out->true_peak_dbtp = summary.true_peak_dbtp;
  out->loudness_range_lu = summary.loudness_range_lu;
}

template <typename ChainResultT>
inline void set_mastering_report(const sonare::mastering::api::MasteringReport& report,
                                 ChainResultT* out) {
  set_mastering_loudness_summary(report.before, &out->report.before);
  set_mastering_loudness_summary(report.after, &out->report.after);
  out->report.applied_gain_db = report.applied_gain_db;
  out->report.max_gain_reduction_db = report.max_gain_reduction_db;
  out->report.loudness_target_limited = report.loudness_target_limited ? 1 : 0;
  static_assert(
      sonare::mastering::api::kMasteringReportBandCount == SONARE_MASTERING_REPORT_BAND_COUNT,
      "C report band count must match the C++ report");
  std::memcpy(out->report.band_energy_delta_db, report.band_energy_delta_db.data(),
              sizeof(out->report.band_energy_delta_db));
  out->report.loudness_gain_db = report.loudness_gain_db;
}

// Copy the chain-metric fields from the C++ result into the C struct. The
// per-stage gain reductions become two parallel arrays (stage names + dB
// values) mirroring @ref sonare::mastering::api::ChainMetrics::stage_gain_reductions.
template <typename ChainResultT>
inline void set_chain_metrics(const sonare::mastering::api::ChainMetrics& metrics,
                              ChainResultT* out) {
  out->output_true_peak_dbtp = metrics.output_true_peak_dbtp;
  out->output_loudness_range_lu = metrics.output_loudness_range_lu;
  out->loudness_target_limited = metrics.loudness_target_limited ? 1 : 0;
  out->loudness_gain_db = metrics.loudness_gain_db;
  set_mastering_report(metrics.report, out);
  const auto& reductions = metrics.stage_gain_reductions;
  out->stage_gain_reductions_count = reductions.size();
  if (reductions.empty()) {
    out->stage_gain_reduction_stages = nullptr;
    out->stage_gain_reduction_values = nullptr;
    return;
  }
  std::vector<std::string> names;
  names.reserve(reductions.size());
  std::unique_ptr<float[]> values(new float[reductions.size()]);
  for (size_t i = 0; i < reductions.size(); ++i) {
    names.push_back(reductions[i].stage);
    values[i] = reductions[i].gain_reduction_db;
  }
  // copy_stage_array may throw (bad_alloc); do it before releasing values so a
  // throw does not leak the float array.
  out->stage_gain_reduction_stages = copy_stage_array(names);
  out->stage_gain_reduction_values = sonare_c_detail::release_array(values);
}

// Release the parallel per-stage gain-reduction arrays and reset the metric
// fields. Safe to call on a zero-initialized struct.
template <typename ChainResultT>
inline void free_chain_metrics(ChainResultT* out) {
  if (out->stage_gain_reduction_stages) {
    for (size_t i = 0; i < out->stage_gain_reductions_count; ++i) {
      delete[] out->stage_gain_reduction_stages[i];
    }
    delete[] out->stage_gain_reduction_stages;
  }
  delete[] out->stage_gain_reduction_values;
  out->stage_gain_reduction_stages = nullptr;
  out->stage_gain_reduction_values = nullptr;
  out->stage_gain_reductions_count = 0;
  std::memset(&out->report, 0, sizeof(out->report));
}

inline void fill_mono_chain_result(const sonare::mastering::api::MonoChainResult& result,
                                   SonareMasteringChainResult* out) {
  sonare_c_detail::StagedOutput<SonareMasteringChainResult, &sonare_free_mastering_chain_result>
      staged;
  staged->length = result.samples.size();
  staged->sample_rate = result.sample_rate;
  staged->input_lufs = result.input_lufs;
  staged->output_lufs = result.output_lufs;
  staged->applied_gain_db = result.applied_gain_db;

  if (staged->length > 0) {
    std::unique_ptr<float[]> processed(new float[staged->length]);
    std::memcpy(processed.get(), result.samples.data(), staged->length * sizeof(float));
    staged->samples = sonare_c_detail::release_array(processed);
  }
  staged->stages = copy_stage_array(result.stages);
  staged->stages_count = result.stages.size();
  staged->non_finite_substitution_count = result.non_finite_substitution_count;
  set_declip_count(result, &staged.value());
  set_chain_metrics(result, &staged.value());
  staged.publish(out);
}

inline void fill_stereo_chain_result(const sonare::mastering::api::StereoChainResult& result,
                                     SonareMasteringChainStereoResult* out) {
  sonare_c_detail::StagedOutput<SonareMasteringChainStereoResult,
                                &sonare_free_mastering_chain_stereo_result>
      staged;
  staged->sample_rate = result.sample_rate;
  staged->input_lufs = result.input_lufs;
  staged->output_lufs = result.output_lufs;
  staged->applied_gain_db = result.applied_gain_db;

  if (!result.left.empty()) {
    copy_stereo_channels(result.left.data(), result.right.data(), result.left.size(), &staged->left,
                         &staged->right, &staged->length);
  }
  staged->stages = copy_stage_array(result.stages);
  staged->stages_count = result.stages.size();
  staged->non_finite_substitution_count = result.non_finite_substitution_count;
  set_declip_count(result, &staged.value());
  set_chain_metrics(result, &staged.value());
  staged.publish(out);
}

inline SonareError process_mastering_chain_mono(sonare::mastering::api::MasteringChain& chain,
                                                const float* samples, size_t length,
                                                int sample_rate, SonareCancelCallback cancel_cb,
                                                SonareMasteringChainResult* out) {
  if (cancel_cb) {
    auto result = chain.process_mono_cancellable(samples, length, sample_rate);
    if (!result)
      return sonare_c_detail::refuse_with(SONARE_ERROR_CANCELLED, "mastering was cancelled");
    fill_mono_chain_result(*result, out);
    return SONARE_OK;
  }
  auto result = chain.process_mono(samples, length, sample_rate);
  fill_mono_chain_result(result, out);
  return SONARE_OK;
}

inline SonareError process_mastering_chain_stereo(sonare::mastering::api::MasteringChain& chain,
                                                  const float* left, const float* right,
                                                  size_t length, int sample_rate,
                                                  SonareCancelCallback cancel_cb,
                                                  SonareMasteringChainStereoResult* out) {
  if (cancel_cb) {
    auto result = chain.process_stereo_cancellable(left, right, length, sample_rate);
    if (!result)
      return sonare_c_detail::refuse_with(SONARE_ERROR_CANCELLED, "mastering was cancelled");
    fill_stereo_chain_result(*result, out);
    return SONARE_OK;
  }
  auto result = chain.process_stereo(left, right, length, sample_rate);
  fill_stereo_chain_result(result, out);
  return SONARE_OK;
}

}  // namespace sonare_c_mastering_detail

#endif  // SONARE_C_MASTERING_HELPERS_H_
