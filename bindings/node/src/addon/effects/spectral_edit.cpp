#include "effects/spectral_edit.h"

#include <cstring>
#include <string>
#include <vector>

#include "c_api/effects_config_domains.h"
#include "core/spectrum.h"
#include "sonare_wrap.h"
#include "sonare_wrap_options.h"
#include "sonare_wrap_utils.h"

using namespace sonare_node;

namespace {

constexpr NodeChoice<int> kWindowChoices[] = {{"hann", SONARE_WINDOW_HANN},
                                              {"hamming", SONARE_WINDOW_HAMMING},
                                              {"blackman", SONARE_WINDOW_BLACKMAN},
                                              {"rectangular", SONARE_WINDOW_RECTANGULAR},
                                              {"rect", SONARE_WINDOW_RECTANGULAR}};

constexpr NodeChoice<int> kEditModeChoices[] = {{"gain", SONARE_SPECTRAL_EDIT_MODE_GAIN},
                                                {"attenuate", SONARE_SPECTRAL_EDIT_MODE_ATTENUATE},
                                                {"mute", SONARE_SPECTRAL_EDIT_MODE_MUTE},
                                                {"heal", SONARE_SPECTRAL_EDIT_MODE_HEAL}};

/// @brief Resolve a window given as a name or as a @ref SonareWindowType ordinal.
/// @details Both spellings reach the same rejection, matching the C ABI and the
///   WASM reader. Validating only the name leaves the numeric form -- the one a
///   generated binding produces -- as a type error, and the ordinal is bounded
///   by the enumerators rather than by a literal, so a member added later
///   widens the accepted set instead of silently changing what 4 means.
/// @throws SonareException(InvalidParameter) for a value that is neither, or an
///   ordinal outside the enum.
int read_window_type(Napi::Env env, const Napi::Value& value) {
  if (value.IsNumber()) {
    // An ordinal is a member, not a magnitude, so the fraction is refused here
    // rather than truncated: the positional readers let 31.5 reach a callee as
    // 31 because that does not change what was asked for, but 1.5 selecting
    // hamming is a window the caller never named. A domain check, not a
    // narrowing one -- node_narrow_int has already accepted the value.
    if (sonare_node::node_is_fraction(value)) {
      throw sonare::SonareException(sonare::ErrorCode::InvalidParameter,
                                    "window ordinal must be an integer, not " +
                                        std::to_string(value.As<Napi::Number>().DoubleValue()));
    }
    const int ordinal = sonare_node::node_narrow_int(env, value, "window");
    constexpr int kWindowCount = SONARE_WINDOW_RECTANGULAR + 1;
    if (ordinal < SONARE_WINDOW_HANN || ordinal >= kWindowCount) {
      throw sonare::SonareException(
          sonare::ErrorCode::InvalidParameter,
          "window must be a name or an ordinal in [0, " + std::to_string(kWindowCount) + ")");
    }
    return ordinal;
  }
  if (!value.IsString()) {
    throw sonare::SonareException(sonare::ErrorCode::InvalidParameter,
                                  "window must be a window name or a window ordinal");
  }
  return node_narrow_choice(env, value, "window", kWindowChoices);
}

}  // namespace

Napi::Value SonareWrap::SpectralEdit(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();

  // (samples: Float32Array, sampleRate: number, ops: object[], options?: object)
  if (!RequireMonoArgs(info)) return env.Undefined();
  if (!info[2].IsArray()) {
    Napi::TypeError::New(env, "ops must be an array").ThrowAsJavaScriptException();
    return env.Undefined();
  }

  SONARE_NODE_TRY
  auto typed = info[0].As<Napi::Float32Array>();
  const float* data = sonare_node::ElementData(typed);
  size_t length = typed.ElementLength();
  int sr = node_sample_rate(info[1], "sampleRate");

  // Build config (optional fourth argument).
  SonareSpectralEditConfig config;
  sonare_spectral_edit_config_init(&config);
  const SonareSpectralEditConfig* config_ptr = nullptr;
  if (info.Length() >= 4 && info[3].IsObject()) {
    Napi::Object opts = info[3].As<Napi::Object>();
    config.n_fft = FormedProperty(opts, "nFft", config.n_fft, sonare::kSpectralEditNFftDomain,
                                  IntegerForm::kPowerOfTwo);
    config.hop_length = static_cast<size_t>(DomainProperty<int>(
        opts, "hopLength", static_cast<int>(config.hop_length), sonare::kStftHopDomain));
    config.heal_radius_frames =
        DomainProperty<int>(opts, "healRadiusFrames", config.heal_radius_frames,
                            sonare_c_detail::kSpectralEditHealRadiusDomain);

    // Optional window, by name or by ordinal.
    Napi::Value win_val = opts.Get("window");
    if (!win_val.IsUndefined() && !win_val.IsNull()) {
      config.window = read_window_type(env, win_val);
    }
    config_ptr = &config;
  }

  // Build ops array from the JS array of plain objects.
  auto js_ops = info[2].As<Napi::Array>();
  const uint32_t n_ops = node_list_length(js_ops, "ops");
  std::vector<SonareSpectralRegionOp> ops(n_ops);
  for (uint32_t i = 0; i < n_ops; ++i) {
    Napi::Value item = js_ops.Get(i);
    if (!item.IsObject()) {
      throw Napi::TypeError::New(env, "each op must be a plain object");
    }
    Napi::Object op = item.As<Napi::Object>();
    sonare_spectral_region_op_init(&ops[i]);
    // Every field in this bag now refuses a wrong-typed value by name, matching
    // nFft/hopLength/healRadiusFrames in the config object above. The WASM
    // binding reads every one of them through int64Property/floatProperty,
    // which coerce rather than refuse -- an accepted, tracked divergence
    // (reader-family-scope.test.ts), not something this reader can close.
    ops[i].start_sample = Int64Property(op, "startSample", 0);
    ops[i].end_sample = Int64Property(op, "endSample", static_cast<int64_t>(length));
    ops[i].low_hz = FloatProperty(op, "lowHz", 0.0f);
    ops[i].high_hz = FloatProperty(op, "highHz", ops[i].high_hz);
    ops[i].gain_db = FloatProperty(op, "gainDb", ops[i].gain_db);

    // Resolve mode: required string field.
    Napi::Value mode_val = op.Get("mode");
    if (mode_val.IsUndefined() || mode_val.IsNull()) {
      ops[i].mode = SONARE_SPECTRAL_EDIT_MODE_GAIN;
    } else {
      ops[i].mode = node_narrow_choice(env, mode_val, "op.mode", kEditModeChoices);
    }
  }

  float* out = nullptr;
  size_t out_length = 0;
  SonareError err = sonare_spectral_edit(data, length, sr, config_ptr,
                                         n_ops > 0 ? sonare_node::ElementData(ops) : nullptr, n_ops,
                                         &out, &out_length);
  if (err != SONARE_OK) {
    sonare_node::ThrowSonareError(env, err);
    return env.Undefined();
  }

  auto result = TakeCFloats(env, out, out_length);
  return result;
  SONARE_NODE_CATCH(env)
}
