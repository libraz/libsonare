#include <algorithm>
#include <cctype>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "core/audio.h"
#include "effects/repair_common.h"
#include "mastering/api/chain.h"
#include "mastering/api/master_audio_selector.h"
#include "mastering/api/named_processor.h"
#include "mastering/api/presets.h"
#include "mastering/maximizer/loudness_optimize.h"
#include "sonare_wrap.h"
#include "sonare_wrap_options.h"
#include "sonare_wrap_utils.h"
#include "util/error_classification.h"
#include "util/error_reason.h"
#include "util/parameter_checks.h"
#include "util/zero_is_default.h"

using namespace sonare_node;

namespace {

// The core summary carries no unit in the field name; the surface does.
float LoudnessRangeLu(const sonare::mastering::api::MasteringLoudnessSummary& summary) {
  return summary.loudness_range_lu;
}

template <typename Summary>
Napi::Object MasteringLoudnessSummaryToObject(Napi::Env env, const Summary& summary) {
  Napi::Object out = Napi::Object::New(env);
  out.Set("integratedLufs", Napi::Number::New(env, summary.integrated_lufs));
  SetMeasured(out, "maxMomentaryLufs", summary.max_momentary_lufs);
  SetMeasured(out, "maxShortTermLufs", summary.max_short_term_lufs);
  out.Set("truePeakDbtp", Napi::Number::New(env, summary.true_peak_dbtp));
  SetMeasured(out, "loudnessRangeLu", LoudnessRangeLu(summary));
  return out;
}

template <typename Report>
void SetMasteringReport(Napi::Env env, Napi::Object out, const Report& report) {
  Napi::Object report_object = Napi::Object::New(env);
  report_object.Set("before", MasteringLoudnessSummaryToObject(env, report.before));
  report_object.Set("after", MasteringLoudnessSummaryToObject(env, report.after));
  report_object.Set("appliedGainDb", Napi::Number::New(env, report.applied_gain_db));
  report_object.Set("maxGainReductionDb", Napi::Number::New(env, report.max_gain_reduction_db));
  report_object.Set("loudnessTargetLimited",
                    Napi::Boolean::New(env, report.loudness_target_limited != 0));
  SetMeasured(report_object, "loudnessGainDb", report.loudness_gain_db);
  Napi::Float32Array band_energy = Napi::Float32Array::New(env, SONARE_MASTERING_REPORT_BAND_COUNT);
  for (size_t index = 0; index < SONARE_MASTERING_REPORT_BAND_COUNT; ++index) {
    band_energy[index] = report.band_energy_delta_db[index];
  }
  report_object.Set("bandEnergyDeltaDb", band_energy);
  out.Set("report", report_object);
}

// Append the chain-metric fields (output true peak, LRA, per-stage gain
// reductions, substitution count) shared by every mastering-chain result
// object. Takes the whole result rather than its ChainMetrics base: the
// substitution count lives on the audio-result base instead, and a builder
// given only one of the two bases would silently drop whichever it cannot see.
template <typename Result>
void SetChainMetrics(Napi::Env env, Napi::Object out, const Result& metrics) {
  out.Set("outputTruePeakDbtp", Napi::Number::New(env, metrics.output_true_peak_dbtp));
  SetMeasured(out, "outputLoudnessRangeLu", metrics.output_loudness_range_lu);
  SetMeasured(out, "loudnessGainDb", metrics.loudness_gain_db);
  out.Set("loudnessTargetLimited", Napi::Boolean::New(env, metrics.loudness_target_limited));
  out.Set("nonFiniteSubstitutionCount",
          Napi::Number::New(env, metrics.non_finite_substitution_count));
  SetOptionalCount(out, "declipUnreconstructedRuns", metrics.declip_unreconstructed_runs);
  Napi::Array reductions = Napi::Array::New(env, metrics.stage_gain_reductions.size());
  for (size_t i = 0; i < metrics.stage_gain_reductions.size(); ++i) {
    Napi::Object entry = Napi::Object::New(env);
    entry.Set("stage", Napi::String::New(env, metrics.stage_gain_reductions[i].stage));
    entry.Set("gainReductionDb",
              Napi::Number::New(env, metrics.stage_gain_reductions[i].gain_reduction_db));
    reductions.Set(static_cast<uint32_t>(i), entry);
  }
  out.Set("stageGainReductions", reductions);
  SetMasteringReport(env, out, metrics.report);
}

namespace mastering_api = sonare::mastering::api;

bool IsDocumentOrAbsent(const Napi::Value& value) {
  return value.IsString() || value.IsUndefined() || value.IsNull();
}

// A caller's chain config object, refused under the request key @p root it was given as.
mastering_api::MasteringChainConfig OfflineChainConfig(const std::optional<std::string>& document,
                                                       std::string_view root = "config") {
  return document ? mastering_api::chain_config_from_json(
                        *document, mastering_api::chain_params_argument(root))
                  : mastering_api::MasteringChainConfig{};
}

mastering_api::MasteringChainConfig StreamingChainConfig(
    const std::optional<std::string>& document) {
  return mastering_api::streaming_chain_config_from_json(
      document ? *document : std::string("{\"params\":{}}"),
      mastering_api::chain_params_argument("config"));
}

// A preset's config with the overrides document applied; no preset reads the document alone.
mastering_api::MasteringChainConfig PresetChainConfig(const std::optional<std::string>& preset_name,
                                                      const std::optional<std::string>& overrides) {
  mastering_api::require_master_audio_selector(preset_name.has_value(), overrides.has_value());
  if (!preset_name) return OfflineChainConfig(overrides, "overrides");
  auto config = mastering_api::preset_config(mastering_api::preset_from_string(*preset_name));
  return overrides
             ? mastering_api::chain_config_overrides_from_json(
                   std::move(config), *overrides, mastering_api::chain_params_argument("overrides"))
             : config;
}

struct ProgressContext {
  Napi::Env env;
  Napi::Function callback;
  std::optional<Napi::Function> cancel;
};

// A JS callback that throws leaves an exception pending; every further N-API
// call must be skipped, and the chain is cancelled so the throw surfaces
// promptly instead of after the whole render has run. Mirrors progress.cpp's
// c_progress/c_cancel.
void ReportProgress(float progress, const char* stage, void* user_data) {
  auto* context = static_cast<ProgressContext*>(user_data);
  if (context->env.IsExceptionPending()) return;
  context->callback.Call({Napi::Number::New(context->env, progress),
                          Napi::String::New(context->env, stage != nullptr ? stage : "")});
  sonare_node::MarkPendingForeign(context->env);
}

int CancellationRequested(void* user_data) {
  auto* context = static_cast<ProgressContext*>(user_data);
  if (context->env.IsExceptionPending()) return 1;
  if (!context->cancel) return 0;
  const Napi::Value result = context->cancel->Call({});
  sonare_node::MarkPendingForeign(context->env);
  if (context->env.IsExceptionPending()) return 1;
  return result.IsBoolean() && result.As<Napi::Boolean>().Value() ? 1 : 0;
}

Napi::Object MonoResultToObject(Napi::Env env, const mastering_api::MonoChainResult& result);
Napi::Object StereoResultToObject(Napi::Env env, const mastering_api::StereoChainResult& result);

// Stands in for onProgress when a caller supplies only cancel.
Napi::Function NoopProgressCallback(Napi::Env env) {
  return Napi::Function::New(env, [](const Napi::CallbackInfo&) {});
}

// Runs a mono or stereo chain with the JS callbacks; a pending JS exception wins over cancellation.
template <typename Process, typename Emit>
Napi::Value RunChainWithCallbacks(Napi::Env env, mastering_api::MasteringChain& chain,
                                  ProgressContext& progress, Process process, Emit emit) {
  chain.set_progress_callback([&progress](float fraction, const char* stage) {
    ReportProgress(fraction, stage, &progress);
  });
  chain.set_cancel_callback([&progress] { return CancellationRequested(&progress) != 0; });
  auto result = process();
  // The pending-exception check comes first: throwing a SonareError on top of a
  // callback's exception would abort the process under NAPI_DISABLE_CPP_EXCEPTIONS.
  if (env.IsExceptionPending()) return env.Undefined();
  if (!result) {
    ThrowSonareErrorMessage(env, SONARE_ERROR_CANCELLED,
                            ErrorMessageForCode(SONARE_ERROR_CANCELLED));
    return env.Undefined();
  }
  return emit(*result);
}

}  // namespace

Napi::Value SonareWrap::Mastering(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();

  if (!RequireMonoArgs(info)) return env.Undefined();

  SONARE_NODE_TRY
  auto typed = info[0].As<Napi::Float32Array>();
  const float* data = sonare_node::ElementData(typed);
  size_t length = typed.ElementLength();
  int sr = node_sample_rate(info[1], "sampleRate");
  // Re-apply the C-ABI input validation this direct core call would otherwise bypass.
  sonare::validate_offline_audio_input("samples", data, length, sr);

  sonare::mastering::maximizer::LoudnessOptimizeConfig config;
  if (!OptionalFloatArg(env, info, 2, "targetLufs", -14.0f, &config.target_lufs) ||
      !OptionalFloatArg(env, info, 3, "ceilingDbtp", -1.0f, &config.ceiling_dbtp)) {
    return env.Undefined();
  }
  // The facade passes 0 for an omitted option and refuses an explicit 0; any other value reaches
  // the loudness validator instead of being replaced by the default.
  int oversample = 0;
  float release_ms = 0.0f;
  bool apply_gain_at_input_rate = false;
  if (!OptionalIntArg(env, info, 4, "oversampleFactor", kZeroIsSentinel, &oversample) ||
      !OptionalFloatArg(env, info, 5, "releaseMs", 0.0f, &release_ms) ||
      !OptionalBoolArg(env, info, 6, "applyGainAtInputRate", false, &apply_gain_at_input_rate)) {
    return env.Undefined();
  }
  if (oversample != 0) config.true_peak_oversample = oversample;
  // A release of 0 is the facade's spelling of an omitted releaseMs, which keeps the default.
  config.release_ms = sonare::ZeroIsDefault(release_ms).or_default(config.release_ms);
  config.apply_gain_at_input_rate = apply_gain_at_input_rate;

  sonare::Audio audio = sonare::Audio::from_buffer(data, length, sr);
  auto result = sonare::mastering::maximizer::loudness_optimize(audio, config);

  Napi::Object out = Napi::Object::New(env);
  out.Set("samples", Float32ArrayFrom(env, result.audio.data(), result.audio.size()));
  out.Set("sampleRate", Napi::Number::New(env, result.audio.sample_rate()));
  out.Set("inputLufs", Napi::Number::New(env, result.input_lufs));
  out.Set("outputLufs", Napi::Number::New(env, result.output_lufs));
  out.Set("appliedGainDb", Napi::Number::New(env, result.applied_gain_db));
  out.Set("loudnessTargetLimited", Napi::Boolean::New(env, result.loudness_target_limited));
  out.Set("latencySamples", Napi::Number::New(env, result.latency_samples));
  out.Set("nonFiniteSubstitutionCount",
          Napi::Number::New(env, result.non_finite_substitution_count));
  return out;
  SONARE_NODE_CATCH(env)
}

Napi::Value SonareWrap::MasteringProcess(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  if (!info[0].IsString()) {
    Napi::TypeError::New(env, "processorName must be a string").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!IsFloat32Array(info[1])) {
    Napi::TypeError::New(env, "samples must be a Float32Array").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[2].IsNumber()) {
    Napi::TypeError::New(env, "sampleRate must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }

  SONARE_NODE_TRY
  auto name = node_narrow_string(env, info[0], "name");
  auto typed = info[1].As<Napi::Float32Array>();
  // Re-apply the C-ABI input validation this direct core call would otherwise bypass.
  sonare::validate_offline_audio_input("samples", sonare_node::ElementData(typed),
                                       typed.ElementLength(),
                                       node_sample_rate(info[2], "sampleRate"));
  std::vector<sonare::mastering::api::Param> params;
  if (info.Length() >= 4 && info[3].IsObject()) {
    params = ParamsFromObject(info[3].As<Napi::Object>());
  }
  const int sample_rate = node_sample_rate(info[2], "sampleRate");
  auto result = sonare::util::check::under_member("params", [&] {
    return sonare::mastering::api::apply_named_processor(
        name, sonare_node::ElementData(typed), typed.ElementLength(), sample_rate, params);
  });
  Napi::Object out = Napi::Object::New(env);
  out.Set("samples", Float32ArrayFrom(env, result.samples));
  out.Set("sampleRate", Napi::Number::New(env, result.sample_rate));
  out.Set("inputLufs", Napi::Number::New(env, result.input_lufs));
  out.Set("outputLufs", Napi::Number::New(env, result.output_lufs));
  out.Set("appliedGainDb", Napi::Number::New(env, result.applied_gain_db));
  out.Set("latencySamples", Napi::Number::New(env, result.latency_samples));
  out.Set("loudnessTargetLimited", Napi::Boolean::New(env, result.loudness_target_limited));
  out.Set("nonFiniteSubstitutionCount",
          Napi::Number::New(env, result.non_finite_substitution_count));
  SetOptionalCount(out, "declipUnreconstructedRuns", result.declip_unreconstructed_runs);
  SetOptionalCount(out, "quantizeClippedSamples", result.quantize_clipped_samples);
  return out;
  SONARE_NODE_CATCH(env)
}

Napi::Value SonareWrap::MasteringProcessStereo(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  if (!info[0].IsString()) {
    Napi::TypeError::New(env, "processorName must be a string").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!IsFloat32Array(info[1])) {
    Napi::TypeError::New(env, "left must be a Float32Array").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!IsFloat32Array(info[2])) {
    Napi::TypeError::New(env, "right must be a Float32Array").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[3].IsNumber()) {
    Napi::TypeError::New(env, "sampleRate must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }

  SONARE_NODE_TRY
  auto name = node_narrow_string(env, info[0], "name");
  auto left = info[1].As<Napi::Float32Array>();
  auto right = info[2].As<Napi::Float32Array>();
  if (left.ElementLength() != right.ElementLength()) {
    Napi::RangeError::New(env, "left and right must have the same length")
        .ThrowAsJavaScriptException();
    return env.Undefined();
  }
  // Re-apply the C-ABI input validation this direct core call would otherwise bypass.
  const int sr = node_sample_rate(info[3], "sampleRate");
  sonare::validate_offline_audio_input("left", sonare_node::ElementData(left), left.ElementLength(),
                                       sr);
  sonare::validate_offline_audio_input("right", sonare_node::ElementData(right),
                                       right.ElementLength(), sr);
  std::vector<sonare::mastering::api::Param> params;
  if (info.Length() >= 5 && info[4].IsObject()) {
    params = ParamsFromObject(info[4].As<Napi::Object>());
  }
  auto result = sonare::util::check::under_member("params", [&] {
    return sonare::mastering::api::apply_named_processor_stereo(
        name, sonare_node::ElementData(left), sonare_node::ElementData(right), left.ElementLength(),
        sr, params);
  });
  Napi::Object out = Napi::Object::New(env);
  out.Set("left", Float32ArrayFrom(env, result.left));
  out.Set("right", Float32ArrayFrom(env, result.right));
  out.Set("sampleRate", Napi::Number::New(env, result.sample_rate));
  out.Set("inputLufs", Napi::Number::New(env, result.input_lufs));
  out.Set("outputLufs", Napi::Number::New(env, result.output_lufs));
  out.Set("appliedGainDb", Napi::Number::New(env, result.applied_gain_db));
  out.Set("latencySamples", Napi::Number::New(env, result.latency_samples));
  out.Set("loudnessTargetLimited", Napi::Boolean::New(env, result.loudness_target_limited));
  out.Set("nonFiniteSubstitutionCount",
          Napi::Number::New(env, result.non_finite_substitution_count));
  SetOptionalCount(out, "declipUnreconstructedRuns", result.declip_unreconstructed_runs);
  SetOptionalCount(out, "quantizeClippedSamples", result.quantize_clipped_samples);
  return out;
  SONARE_NODE_CATCH(env)
}

Napi::Value SonareWrap::MasteringChain(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  if (!RequireMonoArgs(info)) return env.Undefined();
  SONARE_NODE_TRY
  auto typed = info[0].As<Napi::Float32Array>();
  // Re-apply the C-ABI input validation this direct core call would otherwise bypass.
  sonare::validate_offline_audio_input("samples", sonare_node::ElementData(typed),
                                       typed.ElementLength(),
                                       node_sample_rate(info[1], "sampleRate"));
  std::optional<std::string> document;
  if (!OptionalStringArg(env, info, 2, "configJson", &document)) {
    return env.Undefined();
  }
  sonare::mastering::api::MasteringChain chain(OfflineChainConfig(document));
  const int sr = node_sample_rate(info[1], "sampleRate");
  std::optional<Napi::Function> on_progress;
  std::optional<Napi::Function> cancel;
  if (!OptionalFunctionArg(env, info, 3, "onProgress", &on_progress) ||
      !OptionalFunctionArg(env, info, 4, "cancel", &cancel)) {
    return env.Undefined();
  }
  if (on_progress || cancel) {
    // The TypedArray's pointer is lent across the progress/cancel callbacks on
    // purpose: the chain copies the whole input before the first callback
    // (pinned by "MasteringChain copies its input before the first progress
    // callback" in tests/mastering/chain_test.cpp).
    ProgressContext progress{env, on_progress ? *on_progress : NoopProgressCallback(env), cancel};
    return RunChainWithCallbacks(
        env, chain, progress,
        [&] {
          return chain.process_mono_cancellable(sonare_node::ElementData(typed),
                                                typed.ElementLength(), sr);
        },
        [&](const sonare::mastering::api::MonoChainResult& result) -> Napi::Value {
          return MonoResultToObject(env, result);
        });
  }
  auto result = chain.process_mono(sonare_node::ElementData(typed), typed.ElementLength(), sr);
  Napi::Object out = Napi::Object::New(env);
  out.Set("samples", Float32ArrayFrom(env, result.samples));
  out.Set("sampleRate", Napi::Number::New(env, result.sample_rate));
  out.Set("inputLufs", Napi::Number::New(env, result.input_lufs));
  out.Set("outputLufs", Napi::Number::New(env, result.output_lufs));
  out.Set("appliedGainDb", Napi::Number::New(env, result.applied_gain_db));
  Napi::Array stages = Napi::Array::New(env, result.stages.size());
  for (size_t i = 0; i < result.stages.size(); ++i) {
    stages.Set(static_cast<uint32_t>(i), Napi::String::New(env, result.stages[i]));
  }
  out.Set("stages", stages);
  SetChainMetrics(env, out, result);
  return out;
  SONARE_NODE_CATCH(env)
}

Napi::Value SonareWrap::MasteringChainStereo(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  if (!IsFloat32Array(info[0])) {
    Napi::TypeError::New(env, "left must be a Float32Array").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!IsFloat32Array(info[1])) {
    Napi::TypeError::New(env, "right must be a Float32Array").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[2].IsNumber()) {
    Napi::TypeError::New(env, "sampleRate must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  SONARE_NODE_TRY
  auto left = info[0].As<Napi::Float32Array>();
  auto right = info[1].As<Napi::Float32Array>();
  if (left.ElementLength() != right.ElementLength()) {
    Napi::RangeError::New(env, "left and right must have the same length")
        .ThrowAsJavaScriptException();
    return env.Undefined();
  }
  // Re-apply the C-ABI input validation this direct core call would otherwise bypass.
  const int sr = node_sample_rate(info[2], "sampleRate");
  sonare::validate_offline_audio_input("left", sonare_node::ElementData(left), left.ElementLength(),
                                       sr);
  sonare::validate_offline_audio_input("right", sonare_node::ElementData(right),
                                       right.ElementLength(), sr);
  std::optional<std::string> document;
  if (!OptionalStringArg(env, info, 3, "configJson", &document)) {
    return env.Undefined();
  }
  sonare::mastering::api::MasteringChain chain(OfflineChainConfig(document));
  std::optional<Napi::Function> on_progress;
  std::optional<Napi::Function> cancel;
  if (!OptionalFunctionArg(env, info, 4, "onProgress", &on_progress) ||
      !OptionalFunctionArg(env, info, 5, "cancel", &cancel)) {
    return env.Undefined();
  }
  if (on_progress || cancel) {
    // Pointers lent across the callbacks for the same reason as the mono variant.
    ProgressContext progress{env, on_progress ? *on_progress : NoopProgressCallback(env), cancel};
    return RunChainWithCallbacks(
        env, chain, progress,
        [&] {
          return chain.process_stereo_cancellable(sonare_node::ElementData(left),
                                                  sonare_node::ElementData(right),
                                                  left.ElementLength(), sr);
        },
        [&](const sonare::mastering::api::StereoChainResult& result) -> Napi::Value {
          return StereoResultToObject(env, result);
        });
  }
  auto result = chain.process_stereo(sonare_node::ElementData(left),
                                     sonare_node::ElementData(right), left.ElementLength(), sr);
  Napi::Object out = Napi::Object::New(env);
  out.Set("left", Float32ArrayFrom(env, result.left));
  out.Set("right", Float32ArrayFrom(env, result.right));
  out.Set("sampleRate", Napi::Number::New(env, result.sample_rate));
  out.Set("inputLufs", Napi::Number::New(env, result.input_lufs));
  out.Set("outputLufs", Napi::Number::New(env, result.output_lufs));
  out.Set("appliedGainDb", Napi::Number::New(env, result.applied_gain_db));
  Napi::Array stages = Napi::Array::New(env, result.stages.size());
  for (size_t i = 0; i < result.stages.size(); ++i) {
    stages.Set(static_cast<uint32_t>(i), Napi::String::New(env, result.stages[i]));
  }
  out.Set("stages", stages);
  SetChainMetrics(env, out, result);
  return out;
  SONARE_NODE_CATCH(env)
}

namespace {

Napi::Object StreamingLoudnessGainToObject(
    Napi::Env env, const sonare::mastering::api::StreamingLoudnessGain& gain) {
  Napi::Object out = Napi::Object::New(env);
  SetMeasured(out, "loudnessStaticGainDb", gain.loudness_static_gain_db);
  SetMeasured(out, "truePeakDb", gain.true_peak_db);
  SetMeasured(out, "integratedLufs", gain.integrated_lufs);
  return out;
}

}  // namespace

Napi::Value SonareWrap::MasteringStreamingLoudnessGain(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  if (!RequireMonoArgs(info)) return env.Undefined();
  SONARE_NODE_TRY
  auto typed = info[0].As<Napi::Float32Array>();
  const int sample_rate = node_sample_rate(info[1], "sampleRate");
  // Re-apply the C-ABI input validation this direct core call would otherwise bypass.
  sonare::validate_offline_audio_input("samples", sonare_node::ElementData(typed),
                                       typed.ElementLength(), sample_rate);
  std::optional<std::string> document;
  if (!OptionalStringArg(env, info, 2, "configJson", &document)) {
    return env.Undefined();
  }
  const auto config = StreamingChainConfig(document);
  return StreamingLoudnessGainToObject(
      env, sonare::mastering::api::streaming_loudness_gain_mono(
               config, sonare_node::ElementData(typed), typed.ElementLength(), sample_rate));
  SONARE_NODE_CATCH(env)
}

Napi::Value SonareWrap::MasteringStreamingLoudnessGainStereo(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  if (!IsFloat32Array(info[0])) {
    Napi::TypeError::New(env, "left must be a Float32Array").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!IsFloat32Array(info[1])) {
    Napi::TypeError::New(env, "right must be a Float32Array").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[2].IsNumber()) {
    Napi::TypeError::New(env, "sampleRate must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  SONARE_NODE_TRY
  auto left = info[0].As<Napi::Float32Array>();
  auto right = info[1].As<Napi::Float32Array>();
  if (left.ElementLength() != right.ElementLength()) {
    Napi::RangeError::New(env, "left and right must have the same length")
        .ThrowAsJavaScriptException();
    return env.Undefined();
  }
  const int sample_rate = node_sample_rate(info[2], "sampleRate");
  sonare::validate_offline_audio_input("left", sonare_node::ElementData(left), left.ElementLength(),
                                       sample_rate);
  sonare::validate_offline_audio_input("right", sonare_node::ElementData(right),
                                       right.ElementLength(), sample_rate);
  std::optional<std::string> document;
  if (!OptionalStringArg(env, info, 3, "configJson", &document)) {
    return env.Undefined();
  }
  const auto config = StreamingChainConfig(document);
  return StreamingLoudnessGainToObject(
      env, sonare::mastering::api::streaming_loudness_gain_stereo(
               config, sonare_node::ElementData(left), sonare_node::ElementData(right),
               left.ElementLength(), sample_rate));
  SONARE_NODE_CATCH(env)
}

Napi::Value SonareWrap::MasterAudio(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  if (!IsDocumentOrAbsent(info[0])) {
    Napi::TypeError::New(env, "presetName must be a string or null").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!IsFloat32Array(info[1])) {
    Napi::TypeError::New(env, "samples must be a Float32Array").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[2].IsNumber()) {
    Napi::TypeError::New(env, "sampleRate must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  SONARE_NODE_TRY
  std::optional<std::string> preset_name;
  if (info[0].IsString()) preset_name = node_narrow_string(env, info[0], "presetName");
  auto typed = info[1].As<Napi::Float32Array>();
  // Re-apply the C-ABI input validation this direct core call would otherwise bypass.
  sonare::validate_offline_audio_input("samples", sonare_node::ElementData(typed),
                                       typed.ElementLength(),
                                       node_sample_rate(info[2], "sampleRate"));
  std::optional<std::string> overrides;
  if (!OptionalStringArg(env, info, 3, "overridesJson", &overrides)) {
    return env.Undefined();
  }
  sonare::mastering::api::MasteringChain chain(PresetChainConfig(preset_name, overrides));
  const int sr = node_sample_rate(info[2], "sampleRate");
  std::optional<Napi::Function> on_progress;
  std::optional<Napi::Function> cancel;
  if (!OptionalFunctionArg(env, info, 4, "onProgress", &on_progress) ||
      !OptionalFunctionArg(env, info, 5, "cancel", &cancel)) {
    return env.Undefined();
  }
  if (on_progress || cancel) {
    // The TypedArray's pointer is lent across the progress/cancel callbacks on
    // purpose: the chain copies the whole input before the first callback
    // (pinned by "MasteringChain copies its input before the first progress
    // callback" in tests/mastering/chain_test.cpp).
    ProgressContext progress{env, on_progress ? *on_progress : NoopProgressCallback(env), cancel};
    return RunChainWithCallbacks(
        env, chain, progress,
        [&] {
          return chain.process_mono_cancellable(sonare_node::ElementData(typed),
                                                typed.ElementLength(), sr);
        },
        [&](const sonare::mastering::api::MonoChainResult& result) -> Napi::Value {
          return MonoResultToObject(env, result);
        });
  }
  auto result = chain.process_mono(sonare_node::ElementData(typed), typed.ElementLength(), sr);
  Napi::Object out = Napi::Object::New(env);
  out.Set("samples", Float32ArrayFrom(env, result.samples));
  out.Set("sampleRate", Napi::Number::New(env, result.sample_rate));
  out.Set("inputLufs", Napi::Number::New(env, result.input_lufs));
  out.Set("outputLufs", Napi::Number::New(env, result.output_lufs));
  out.Set("appliedGainDb", Napi::Number::New(env, result.applied_gain_db));
  Napi::Array stages = Napi::Array::New(env, result.stages.size());
  for (size_t i = 0; i < result.stages.size(); ++i) {
    stages.Set(static_cast<uint32_t>(i), Napi::String::New(env, result.stages[i]));
  }
  out.Set("stages", stages);
  SetChainMetrics(env, out, result);
  return out;
  SONARE_NODE_CATCH(env)
}

namespace {

// Helper: serialise a MonoChainResult into a JS object on the main thread.
Napi::Object MonoResultToObject(Napi::Env env,
                                const sonare::mastering::api::MonoChainResult& result) {
  Napi::Object out = Napi::Object::New(env);
  out.Set("samples", Float32ArrayFrom(env, result.samples));
  out.Set("sampleRate", Napi::Number::New(env, result.sample_rate));
  out.Set("inputLufs", Napi::Number::New(env, result.input_lufs));
  out.Set("outputLufs", Napi::Number::New(env, result.output_lufs));
  out.Set("appliedGainDb", Napi::Number::New(env, result.applied_gain_db));
  Napi::Array stages = Napi::Array::New(env, result.stages.size());
  for (size_t i = 0; i < result.stages.size(); ++i) {
    stages.Set(static_cast<uint32_t>(i), Napi::String::New(env, result.stages[i]));
  }
  out.Set("stages", stages);
  SetChainMetrics(env, out, result);
  return out;
}

// Helper: serialise a StereoChainResult into a JS object on the main thread.
Napi::Object StereoResultToObject(Napi::Env env,
                                  const sonare::mastering::api::StereoChainResult& result) {
  Napi::Object out = Napi::Object::New(env);
  out.Set("left", Float32ArrayFrom(env, result.left));
  out.Set("right", Float32ArrayFrom(env, result.right));
  out.Set("sampleRate", Napi::Number::New(env, result.sample_rate));
  out.Set("inputLufs", Napi::Number::New(env, result.input_lufs));
  out.Set("outputLufs", Napi::Number::New(env, result.output_lufs));
  out.Set("appliedGainDb", Napi::Number::New(env, result.applied_gain_db));
  Napi::Array stages = Napi::Array::New(env, result.stages.size());
  for (size_t i = 0; i < result.stages.size(); ++i) {
    stages.Set(static_cast<uint32_t>(i), Napi::String::New(env, result.stages[i]));
  }
  out.Set("stages", stages);
  SetChainMetrics(env, out, result);
  return out;
}

// Off-main-thread mono master_audio. Copies samples + overrides into the
// worker so the JS thread can release its Float32Array view.
class MasterAudioAsyncWorker : public Napi::AsyncWorker {
 public:
  MasterAudioAsyncWorker(Napi::Env env, std::optional<std::string> preset_name,
                         std::vector<float> samples, int sample_rate,
                         std::optional<std::string> overrides)
      : Napi::AsyncWorker(env),
        deferred_(Napi::Promise::Deferred::New(env)),
        preset_name_(std::move(preset_name)),
        samples_(std::move(samples)),
        sample_rate_(sample_rate),
        overrides_(std::move(overrides)) {}

  void Execute() override {
    try {
      // Re-apply the C-ABI input validation this direct core call would otherwise bypass.
      sonare::validate_offline_audio_input("samples", samples_.data(), samples_.size(),
                                           sample_rate_);
      // An absent preset runs the overrides document alone, as the synchronous entry does.
      sonare::mastering::api::MasteringChain chain(PresetChainConfig(preset_name_, overrides_));
      result_ = chain.process_mono(samples_.data(), samples_.size(), sample_rate_);
    } catch (const sonare::SonareException& e) {
      error_code_ = sonare_node::CErrorFromException(e);
      shape_refusal_ = sonare_node::IsShapeRefusal(e);
      reason_ = e.reason() ? sonare::error_reason_token(*e.reason()) : nullptr;
      if (const auto* refusal = dynamic_cast<const sonare::SonareParameterRefusal*>(&e)) {
        refusal_ = sonare::util::check::camel_spelled(*refusal);
      }
      SetError(sonare_node::ExceptionMessage(e));
    } catch (const std::bad_alloc&) {
      error_code_ = SONARE_ERROR_OUT_OF_MEMORY;
      SetError("Out of memory");
    } catch (const std::exception& e) {
      // Classified as the synchronous path's ThrowStdException classifies it.
      error_code_ = static_cast<SonareError>(sonare::error_code_for_std_exception(e));
      SetError(sonare_node::ExceptionMessage(e));
    }
  }

  void OnOK() override {
    Napi::HandleScope scope(Env());
    deferred_.Resolve(MonoResultToObject(Env(), result_));
  }

  void OnError(const Napi::Error& error) override {
    Napi::HandleScope scope(Env());
    sonare_node::DecorateSonareError(Env(), error.Value(), error_code_, shape_refusal_, refusal_,
                                     "", reason_);
    deferred_.Reject(error.Value());
  }

  Napi::Promise GetPromise() { return deferred_.Promise(); }

 private:
  Napi::Promise::Deferred deferred_;
  std::optional<std::string> preset_name_;
  std::vector<float> samples_;
  int sample_rate_;
  std::optional<std::string> overrides_;
  sonare::mastering::api::MonoChainResult result_;
  SonareError error_code_ = SONARE_ERROR_UNKNOWN;
  bool shape_refusal_ = false;
  const char* reason_ = nullptr;
  std::optional<sonare::SonareParameterRefusal> refusal_;
};

class MasterAudioStereoAsyncWorker : public Napi::AsyncWorker {
 public:
  MasterAudioStereoAsyncWorker(Napi::Env env, std::optional<std::string> preset_name,
                               std::vector<float> left, std::vector<float> right, int sample_rate,
                               std::optional<std::string> overrides)
      : Napi::AsyncWorker(env),
        deferred_(Napi::Promise::Deferred::New(env)),
        preset_name_(std::move(preset_name)),
        left_(std::move(left)),
        right_(std::move(right)),
        sample_rate_(sample_rate),
        overrides_(std::move(overrides)) {}

  void Execute() override {
    try {
      // Re-apply the C-ABI input validation this direct core call would otherwise bypass.
      sonare::validate_offline_audio_input("left", left_.data(), left_.size(), sample_rate_);
      sonare::validate_offline_audio_input("right", right_.data(), right_.size(), sample_rate_);
      sonare::mastering::api::MasteringChain chain(PresetChainConfig(preset_name_, overrides_));
      result_ = chain.process_stereo(left_.data(), right_.data(), left_.size(), sample_rate_);
    } catch (const sonare::SonareException& e) {
      error_code_ = sonare_node::CErrorFromException(e);
      shape_refusal_ = sonare_node::IsShapeRefusal(e);
      reason_ = e.reason() ? sonare::error_reason_token(*e.reason()) : nullptr;
      if (const auto* refusal = dynamic_cast<const sonare::SonareParameterRefusal*>(&e)) {
        refusal_ = sonare::util::check::camel_spelled(*refusal);
      }
      SetError(sonare_node::ExceptionMessage(e));
    } catch (const std::bad_alloc&) {
      error_code_ = SONARE_ERROR_OUT_OF_MEMORY;
      SetError("Out of memory");
    } catch (const std::exception& e) {
      // Classified as the synchronous path's ThrowStdException classifies it.
      error_code_ = static_cast<SonareError>(sonare::error_code_for_std_exception(e));
      SetError(sonare_node::ExceptionMessage(e));
    }
  }

  void OnOK() override {
    Napi::HandleScope scope(Env());
    deferred_.Resolve(StereoResultToObject(Env(), result_));
  }

  void OnError(const Napi::Error& error) override {
    Napi::HandleScope scope(Env());
    sonare_node::DecorateSonareError(Env(), error.Value(), error_code_, shape_refusal_, refusal_,
                                     "", reason_);
    deferred_.Reject(error.Value());
  }

  Napi::Promise GetPromise() { return deferred_.Promise(); }

 private:
  Napi::Promise::Deferred deferred_;
  std::optional<std::string> preset_name_;
  std::vector<float> left_;
  std::vector<float> right_;
  int sample_rate_;
  std::optional<std::string> overrides_;
  sonare::mastering::api::StereoChainResult result_;
  SonareError error_code_ = SONARE_ERROR_UNKNOWN;
  bool shape_refusal_ = false;
  const char* reason_ = nullptr;
  std::optional<sonare::SonareParameterRefusal> refusal_;
};

}  // namespace

Napi::Value SonareWrap::MasterAudioAsync(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  // A Promise-returning entry point must reject rather than throw synchronously,
  // so invalid input never escapes a caller's `.catch()`.
  const bool preset_absent = info.Length() >= 1 && (info[0].IsUndefined() || info[0].IsNull());
  if (!(info[0].IsString() || preset_absent)) {
    auto deferred = Napi::Promise::Deferred::New(env);
    deferred.Reject(Napi::TypeError::New(env, "presetName must be a string or null").Value());
    return deferred.Promise();
  }
  if (!IsFloat32Array(info[1])) {
    auto deferred = Napi::Promise::Deferred::New(env);
    deferred.Reject(Napi::TypeError::New(env, "samples must be a Float32Array").Value());
    return deferred.Promise();
  }
  if (!info[2].IsNumber()) {
    auto deferred = Napi::Promise::Deferred::New(env);
    deferred.Reject(Napi::TypeError::New(env, "sampleRate must be an integer").Value());
    return deferred.Promise();
  }
  std::optional<std::string> preset_name;
  if (!preset_absent) preset_name = node_narrow_string(env, info[0], "presetName");
  auto typed = info[1].As<Napi::Float32Array>();
  std::vector<float> samples(sonare_node::ElementData(typed),
                             sonare_node::ElementData(typed) + typed.ElementLength());
  int sample_rate = node_sample_rate(info[2], "sampleRate");
  std::optional<std::string> overrides;
  if (!OptionalStringArg(env, info, 3, "overridesJson", &overrides)) {
    return sonare_node::RejectedFromPending(env);
  }
  auto* worker = new MasterAudioAsyncWorker(env, std::move(preset_name), std::move(samples),
                                            sample_rate, std::move(overrides));
  Napi::Promise promise = worker->GetPromise();
  worker->Queue();
  return promise;
  SONARE_NODE_CATCH_REJECT(env)
}

Napi::Value SonareWrap::MasterAudioStereoAsync(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  // A Promise-returning entry point must reject rather than throw synchronously,
  // so invalid input never escapes a caller's `.catch()`.
  const bool preset_absent = info.Length() >= 1 && (info[0].IsUndefined() || info[0].IsNull());
  if (!(info[0].IsString() || preset_absent)) {
    auto deferred = Napi::Promise::Deferred::New(env);
    deferred.Reject(Napi::TypeError::New(env, "presetName must be a string or null").Value());
    return deferred.Promise();
  }
  if (!IsFloat32Array(info[1])) {
    auto deferred = Napi::Promise::Deferred::New(env);
    deferred.Reject(Napi::TypeError::New(env, "left must be a Float32Array").Value());
    return deferred.Promise();
  }
  if (!IsFloat32Array(info[2])) {
    auto deferred = Napi::Promise::Deferred::New(env);
    deferred.Reject(Napi::TypeError::New(env, "right must be a Float32Array").Value());
    return deferred.Promise();
  }
  if (!info[3].IsNumber()) {
    auto deferred = Napi::Promise::Deferred::New(env);
    deferred.Reject(Napi::TypeError::New(env, "sampleRate must be an integer").Value());
    return deferred.Promise();
  }
  std::optional<std::string> preset_name;
  if (!preset_absent) preset_name = node_narrow_string(env, info[0], "presetName");
  auto left_typed = info[1].As<Napi::Float32Array>();
  auto right_typed = info[2].As<Napi::Float32Array>();
  if (left_typed.ElementLength() != right_typed.ElementLength()) {
    auto deferred = Napi::Promise::Deferred::New(env);
    deferred.Reject(Napi::RangeError::New(env, "left and right must have the same length").Value());
    return deferred.Promise();
  }
  std::vector<float> left(sonare_node::ElementData(left_typed),
                          sonare_node::ElementData(left_typed) + left_typed.ElementLength());
  std::vector<float> right(sonare_node::ElementData(right_typed),
                           sonare_node::ElementData(right_typed) + right_typed.ElementLength());
  int sample_rate = node_sample_rate(info[3], "sampleRate");
  std::optional<std::string> overrides;
  if (!OptionalStringArg(env, info, 4, "overridesJson", &overrides)) {
    return sonare_node::RejectedFromPending(env);
  }
  auto* worker =
      new MasterAudioStereoAsyncWorker(env, std::move(preset_name), std::move(left),
                                       std::move(right), sample_rate, std::move(overrides));
  Napi::Promise promise = worker->GetPromise();
  worker->Queue();
  return promise;
  SONARE_NODE_CATCH_REJECT(env)
}

Napi::Value SonareWrap::MasterAudioStereo(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  if (!IsDocumentOrAbsent(info[0])) {
    Napi::TypeError::New(env, "presetName must be a string or null").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!IsFloat32Array(info[1])) {
    Napi::TypeError::New(env, "left must be a Float32Array").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!IsFloat32Array(info[2])) {
    Napi::TypeError::New(env, "right must be a Float32Array").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[3].IsNumber()) {
    Napi::TypeError::New(env, "sampleRate must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  SONARE_NODE_TRY
  std::optional<std::string> preset_name;
  if (info[0].IsString()) preset_name = node_narrow_string(env, info[0], "presetName");
  auto left = info[1].As<Napi::Float32Array>();
  auto right = info[2].As<Napi::Float32Array>();
  if (left.ElementLength() != right.ElementLength()) {
    Napi::RangeError::New(env, "left and right must have the same length")
        .ThrowAsJavaScriptException();
    return env.Undefined();
  }
  // Re-apply the C-ABI input validation this direct core call would otherwise bypass.
  const int sr = node_sample_rate(info[3], "sampleRate");
  sonare::validate_offline_audio_input("left", sonare_node::ElementData(left), left.ElementLength(),
                                       sr);
  sonare::validate_offline_audio_input("right", sonare_node::ElementData(right),
                                       right.ElementLength(), sr);
  std::optional<std::string> overrides;
  if (!OptionalStringArg(env, info, 4, "overridesJson", &overrides)) {
    return env.Undefined();
  }
  sonare::mastering::api::MasteringChain chain(PresetChainConfig(preset_name, overrides));
  std::optional<Napi::Function> on_progress;
  std::optional<Napi::Function> cancel;
  if (!OptionalFunctionArg(env, info, 5, "onProgress", &on_progress) ||
      !OptionalFunctionArg(env, info, 6, "cancel", &cancel)) {
    return env.Undefined();
  }
  if (on_progress || cancel) {
    // Pointers lent across the callbacks for the same reason as the mono variant.
    ProgressContext progress{env, on_progress ? *on_progress : NoopProgressCallback(env), cancel};
    return RunChainWithCallbacks(
        env, chain, progress,
        [&] {
          return chain.process_stereo_cancellable(sonare_node::ElementData(left),
                                                  sonare_node::ElementData(right),
                                                  left.ElementLength(), sr);
        },
        [&](const sonare::mastering::api::StereoChainResult& result) -> Napi::Value {
          return StereoResultToObject(env, result);
        });
  }
  auto result = chain.process_stereo(sonare_node::ElementData(left),
                                     sonare_node::ElementData(right), left.ElementLength(), sr);
  Napi::Object out = Napi::Object::New(env);
  out.Set("left", Float32ArrayFrom(env, result.left));
  out.Set("right", Float32ArrayFrom(env, result.right));
  out.Set("sampleRate", Napi::Number::New(env, result.sample_rate));
  out.Set("inputLufs", Napi::Number::New(env, result.input_lufs));
  out.Set("outputLufs", Napi::Number::New(env, result.output_lufs));
  out.Set("appliedGainDb", Napi::Number::New(env, result.applied_gain_db));
  Napi::Array stages = Napi::Array::New(env, result.stages.size());
  for (size_t i = 0; i < result.stages.size(); ++i) {
    stages.Set(static_cast<uint32_t>(i), Napi::String::New(env, result.stages[i]));
  }
  out.Set("stages", stages);
  SetChainMetrics(env, out, result);
  return out;
  SONARE_NODE_CATCH(env)
}

Napi::Value SonareWrap::MasteringRepairAnalyze(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  if (!info[0].IsArray()) {
    Napi::TypeError::New(env, "channels must be an array").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[1].IsNumber()) {
    Napi::TypeError::New(env, "sampleRate must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[2].IsString()) {
    Napi::TypeError::New(env, "requestJson must be a string").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  SONARE_NODE_TRY
  repair_detail::LinkedPlanes planes;
  if (!repair_detail::ReadLinkedPlanes(env, info[0], &planes)) {
    return env.Undefined();
  }
  const int sr = node_sample_rate(info[1], "sampleRate");
  const std::string request = node_narrow_string(env, info[2], "requestJson");
  char* json = nullptr;
  const SonareError err = sonare_mastering_repair_analyze(sonare_node::ElementData(planes.in.ptrs),
                                                          planes.in.ptrs.size(), planes.in.length,
                                                          sr, request.c_str(), &json);
  if (err != SONARE_OK) {
    ThrowSonareError(env, err);
    return env.Undefined();
  }
  Napi::String out = Napi::String::New(env, json);
  sonare_free_string(json);
  return out;
  SONARE_NODE_CATCH(env)
}

Napi::Value SonareWrap::MasteringRepairApply(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  if (!info[0].IsArray()) {
    Napi::TypeError::New(env, "channels must be an array").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[1].IsNumber()) {
    Napi::TypeError::New(env, "sampleRate must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[2].IsString()) {
    Napi::TypeError::New(env, "stagesJson must be a string").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[3].IsFunction()) {
    Napi::TypeError::New(env, "onProgress must be a function").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[4].IsFunction()) {
    Napi::TypeError::New(env, "cancel must be a function").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  SONARE_NODE_TRY
  repair_detail::LinkedPlanes planes;
  if (!repair_detail::ReadLinkedPlanes(env, info[0], &planes)) {
    return env.Undefined();
  }
  const int sr = node_sample_rate(info[1], "sampleRate");
  const std::string stages = node_narrow_string(env, info[2], "stagesJson");
  // The input planes are lent across the callbacks: the core copies them before the first one.
  ProgressContext progress{env, info[3].As<Napi::Function>(),
                           std::optional<Napi::Function>(info[4].As<Napi::Function>())};
  char* reports = nullptr;
  const SonareError err = sonare_mastering_repair_apply(
      sonare_node::ElementData(planes.in.ptrs), planes.in.ptrs.size(), planes.in.length, sr,
      stages.c_str(), ReportProgress, &progress, sonare_node::ElementData(planes.out_ptrs),
      &reports, CancellationRequested, &progress);
  // A callback's pending exception wins over the error code it caused.
  if (env.IsExceptionPending()) {
    sonare_free_string(reports);
    return env.Undefined();
  }
  if (err != SONARE_OK) {
    ThrowSonareError(env, err);
    return env.Undefined();
  }
  Napi::Object out = Napi::Object::New(env);
  out.Set("channels", repair_detail::EmitLinkedChannels(env, planes));
  out.Set("reportsJson", Napi::String::New(env, reports));
  sonare_free_string(reports);
  return out;
  SONARE_NODE_CATCH(env)
}
