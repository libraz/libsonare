#include "sonare_wrap_sample_bank.h"

#include <cstddef>
#include <cstdint>
#include <string>

#include "c_api/daw_config_domains.h"
#include "c_api/synth_enum_names.h"
#include "sonare_wrap_options.h"
#include "sonare_wrap_utils.h"

using sonare_node::DoubleProperty;
using sonare_node::FloatProperty;
using sonare_node::OptionalUint32Arg;
using sonare_node::ThrowIfError;
using sonare_node::ThrowIfErrorFlattening;
using sonare_node::Uint32Property;

namespace {

// The class constructor, kept so a JS value can be checked with InstanceOf
// before it is unwrapped. Persistent and deliberately never released: the
// addon is loaded once per process and the reference dies with it.
Napi::FunctionReference* g_sample_bank_constructor = nullptr;

// SonareSampleDesc.loop_mode carries SoundFont sampleModes, so a NUMBER passes
// through as the raw SF2 value and SF2-derived data needs no translation. The
// names are the C ABI's own table, mapped onto that scale.
// Reads SonareSampleDesc.loop_mode from either spelling. An absent value keeps
// the caller's zero-initialized default (no loop).
bool ReadSampleLoopMode(Napi::Env env, const Napi::Value& value, int* out) {
  if (env.IsExceptionPending() || out == nullptr) return false;
  if (value.IsUndefined() || value.IsNull()) return true;
  if (value.IsNumber()) {
    *out = sonare_node::node_narrow_int(env, value, "loopMode");
    return !env.IsExceptionPending();
  }
  if (!value.IsString()) {
    Napi::TypeError::New(env, "loopMode must be a number or string").ThrowAsJavaScriptException();
    return false;
  }
  const std::string name = sonare_node::node_narrow_string(env, value, "loopMode");
  if (env.IsExceptionPending()) return false;
  const int mapped = sonare::c_api::synth_names::sample_desc_loop_value(name);
  if (mapped >= 0) {
    *out = mapped;
    return true;
  }
  Napi::RangeError::New(
      env, "Unknown sample loop mode name: '" + name + "' (expected none, continuous or keyDown)")
      .ThrowAsJavaScriptException();
  return false;
}

// True when @p value is a usable options bag. An absent bag leaves the C struct
// zero-initialized, which the C ABI documents as the neutral descriptor; a
// present one that is not a plain object is a caller mistake, not a default.
bool ReadOptionsBag(Napi::Env env, const Napi::Value& value, const char* what, Napi::Object* out) {
  if (env.IsExceptionPending()) return false;
  if (value.IsUndefined() || value.IsNull()) return true;
  if (!value.IsObject() || value.IsArray()) {
    Napi::TypeError::New(env, std::string(what) + " must be an object")
        .ThrowAsJavaScriptException();
    return false;
  }
  *out = value.As<Napi::Object>();
  return true;
}

}  // namespace

Napi::Object SampleBankWrap::Init(Napi::Env env, Napi::Object exports) {
  Napi::Function func = DefineClass(
      env, "SampleBank",
      {
          InstanceMethod<&SampleBankWrap::AddSample>("addSample", napi_default_method),
          InstanceMethod<&SampleBankWrap::AddZone>("addZone", napi_default_method),
          InstanceMethod<&SampleBankWrap::SampleCount>("sampleCount", napi_default_method),
          InstanceMethod<&SampleBankWrap::SetCount>("setCount", napi_default_method),
          InstanceMethod<&SampleBankWrap::Destroy>("destroy", napi_default_method),
      });
  g_sample_bank_constructor = new Napi::FunctionReference();
  *g_sample_bank_constructor = Napi::Persistent(func);
  g_sample_bank_constructor->SuppressDestruct();
  exports.Set("SampleBank", func);
  return exports;
}

SampleBankWrap::SampleBankWrap(const Napi::CallbackInfo& info)
    : Napi::ObjectWrap<SampleBankWrap>(info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  const SonareError create_err = sonare_sample_bank_create(&bank_);
  if (create_err != SONARE_OK) {
    sonare_node::ThrowSonareError(env, create_err);
  }
  SONARE_NODE_CATCH_VOID(env)
}

SampleBankWrap::~SampleBankWrap() {
  if (bank_ != nullptr) {
    sonare_sample_bank_destroy(bank_);
    bank_ = nullptr;
  }
}

bool SampleBankWrap::ReadHandle(Napi::Env env, const Napi::Value& value, SonareSampleBank** out) {
  if (env.IsExceptionPending() || out == nullptr) return false;
  *out = nullptr;
  if (value.IsUndefined() || value.IsNull()) return true;
  if (g_sample_bank_constructor == nullptr || !value.IsObject() ||
      !value.As<Napi::Object>().InstanceOf(g_sample_bank_constructor->Value())) {
    Napi::TypeError::New(env, "sampleBank must be a SampleBank instance")
        .ThrowAsJavaScriptException();
    return false;
  }
  SampleBankWrap* wrap = SampleBankWrap::Unwrap(value.As<Napi::Object>());
  if (wrap == nullptr || wrap->bank_ == nullptr) {
    sonare_node::ThrowHandleClosed(env, "SampleBank");
    return false;
  }
  *out = wrap->bank_;
  return true;
}

// addSample(data, desc?) -> the new sample's index. `data` is mono float frames
// (copied into the bank, so the caller may reuse the array afterwards).
Napi::Value SampleBankWrap::AddSample(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  if (bank_ == nullptr) {
    sonare_node::ThrowHandleClosed(env, "SampleBank");
    return env.Undefined();
  }
  if (!sonare_node::RequireFloat32Array(info, 0, "data must be a Float32Array")) {
    return env.Undefined();
  }
  Napi::Float32Array data = info[0].As<Napi::Float32Array>();

  SonareSampleDesc desc{};
  Napi::Object obj;
  if (!ReadOptionsBag(env, info[1], "desc", &obj)) return env.Undefined();
  if (!obj.IsEmpty()) {
    if (!sonare_node::OptionalDomainProperty(env, obj, "rootKey", "rootKey",
                                             sonare_c_detail::kSampleBankDefaultedMidiByteDomain,
                                             &desc.root_key)) {
      return env.Undefined();
    }
    desc.fine_tune_cents = FloatProperty(obj, "fineTuneCents", 0.0f);
    // Absent plays at the render's rate; a written 0 or negative rate is refused.
    if (!sonare_node::OptionalDomainProperty(env, obj, "sourceRate", "sourceRate",
                                             sonare::util::check::real_domain_above(0.0, false),
                                             &desc.source_rate)) {
      return env.Undefined();
    }
    desc.loop_start = Uint32Property(obj, "loopStart", 0u);
    desc.loop_end = Uint32Property(obj, "loopEnd", 0u);
    if (env.IsExceptionPending()) return env.Undefined();
    if (!ReadSampleLoopMode(env, obj.Get("loopMode"), &desc.loop_mode)) return env.Undefined();
  }

  uint32_t index = 0;
  ThrowIfErrorFlattening(env,
                         sonare_sample_bank_add_sample(bank_, sonare_node::ElementData(data),
                                                       data.ElementLength(), &desc, &index),
                         "desc");
  if (env.IsExceptionPending()) return env.Undefined();
  return Napi::Number::New(env, index);
  SONARE_NODE_CATCH(env)
}

// addZone(setIndex?, zone?) — appends a key/velocity rectangle to a keymap set.
// The C ABI defaults every bound on its own, so a zero left here is a real
// "unset" for that edge alone.
Napi::Value SampleBankWrap::AddZone(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  if (bank_ == nullptr) {
    sonare_node::ThrowHandleClosed(env, "SampleBank");
    return env.Undefined();
  }
  uint32_t set_index = 0;
  if (!OptionalUint32Arg(env, info, 0, "setIndex", 0u, &set_index)) return env.Undefined();

  SonareSampleZoneDesc zone{};
  Napi::Object obj;
  if (!ReadOptionsBag(env, info[1], "zone", &obj)) return env.Undefined();
  // An absent zone still has to name its sample.
  if (obj.IsEmpty()) obj = Napi::Object::New(env);
  {
    const auto& defaulted = sonare_c_detail::kSampleBankDefaultedMidiByteDomain;
    if (!sonare_node::OptionalDomainProperty(env, obj, "keyLo", "zone.keyLo",
                                             sonare_c_detail::kMidiDataByteDomain, &zone.key_lo) ||
        !sonare_node::OptionalDomainProperty(env, obj, "keyHi", "zone.keyHi", defaulted,
                                             &zone.key_hi) ||
        !sonare_node::OptionalDomainProperty(env, obj, "velLo", "zone.velLo", defaulted,
                                             &zone.vel_lo) ||
        !sonare_node::OptionalDomainProperty(env, obj, "velHi", "zone.velHi", defaulted,
                                             &zone.vel_hi)) {
      return env.Undefined();
    }
    // A zone names its sample; an absent sampleIndex is refused, never read as 0.
    if (!sonare_node::RequiredDomainValue(env, obj.Get("sampleIndex"), "zone.sampleIndex",
                                          sonare::util::check::integer_domain_of<uint32_t>(0),
                                          &zone.sample_index)) {
      return env.Undefined();
    }
    zone.tune_cents = FloatProperty(obj, "tuneCents", 0.0f);
    // Absent is unity gain; the C field reads 0 as absent, so a written 0 is
    // refused instead of being accepted as that sentinel.
    const Napi::Value gain_value = obj.Get("gain");
    if (!sonare_node::OptionalDomainProperty(env, obj, "gain", "zone.gain",
                                             sonare::util::check::float_domain(), &zone.gain)) {
      return env.Undefined();
    }
    if (!gain_value.IsUndefined() && !gain_value.IsNull() && zone.gain == 0.0f) {
      sonare_node::node_read_or_pending(env, [] {
        throw sonare::SonareParameterRefusal::predicate(
            sonare::ErrorCode::InvalidParameter, "zone.gain", "must not be 0; omit it for 1.0");
      });
      return env.Undefined();
    }
    zone.pan_units = FloatProperty(obj, "panUnits", zone.pan_units);
    if (env.IsExceptionPending()) return env.Undefined();
  }

  ThrowIfError(env, sonare_sample_bank_add_zone(bank_, set_index, &zone));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value SampleBankWrap::SampleCount(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  if (bank_ == nullptr) {
    sonare_node::ThrowHandleClosed(env, "SampleBank");
    return env.Undefined();
  }
  size_t count = 0;
  ThrowIfError(env, sonare_sample_bank_sample_count(bank_, &count));
  if (env.IsExceptionPending()) return env.Undefined();
  return Napi::Number::New(env, static_cast<double>(count));
  SONARE_NODE_CATCH(env)
}

Napi::Value SampleBankWrap::SetCount(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  if (bank_ == nullptr) {
    sonare_node::ThrowHandleClosed(env, "SampleBank");
    return env.Undefined();
  }
  size_t count = 0;
  ThrowIfError(env, sonare_sample_bank_set_count(bank_, &count));
  if (env.IsExceptionPending()) return env.Undefined();
  return Napi::Number::New(env, static_cast<double>(count));
  SONARE_NODE_CATCH(env)
}

void SampleBankWrap::Destroy(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY(void) info;
  if (bank_ != nullptr) {
    sonare_sample_bank_destroy(bank_);
    bank_ = nullptr;
  }
  SONARE_NODE_CATCH_VOID(env)
}
