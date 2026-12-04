#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "c_api/engine_config_domains.h"
#include "engine/common.h"
#include "engine/realtime_engine.h"
#include "sonare_wrap_engine.h"
#include "sonare_wrap_options.h"
#include "sonare_wrap_utils.h"
#include "util/error_reason.h"

using namespace sonare_node::engine;

namespace {

/// Records pulled from the engine per C-ABI call. The drains are destructive but
/// lossless per chunk (every drained record is emitted), so chunking only caps
/// the working buffer — it never drops a record.
constexpr size_t kTelemetryDrainChunk = 256;

/// @brief Shared body of the four telemetry drains.
/// @details `maxRecords` is a record budget, not an allocation request: the
///   working buffer is capped at kTelemetryDrainChunk so a legitimately huge
///   budget cannot reserve gigabytes up front, and an unvalidated negative value
///   can no longer wrap to SIZE_MAX and raise a std::length_error across the
///   N-API boundary (which terminates the process under
///   NAPI_DISABLE_CPP_EXCEPTIONS). Anything that is not a finite non-negative
///   integer is rejected before a single record is drained.
template <typename Record, typename Convert>
Napi::Value DrainTelemetryInto(const Napi::CallbackInfo& info, SonareEngine* engine,
                               SonareError (*drain)(SonareEngine*, Record*, size_t, size_t*),
                               Convert convert) {
  Napi::Env env = info.Env();
  size_t budget = ::sonare::engine::RealtimeEngine::kDefaultDrainRecords;
  if (info.Length() > 0 && !info[0].IsUndefined() && !info[0].IsNull()) {
    if (!NonNegativeSizeTArg(env, info, 0, "maxRecords", &budget)) return env.Undefined();
  }
  Napi::Array out = Napi::Array::New(env);
  if (budget == 0) return out;

  std::vector<Record> records(std::min(budget, kTelemetryDrainChunk));
  uint32_t out_index = 0;
  while (budget > 0) {
    const size_t want = std::min(records.size(), budget);
    size_t written = 0;
    ThrowIfError(env, drain(engine, records.data(), want, &written));
    if (env.IsExceptionPending()) return env.Undefined();
    if (written == 0) break;
    // Defensive: the C ABI promises written <= want, but clamp anyway so a
    // misreporting drain cannot read past the buffer or wrap the budget.
    written = std::min(written, want);
    for (size_t i = 0; i < written; ++i) {
      out.Set(out_index++, convert(env, records[i]));
    }
    budget -= written;
  }
  return out;
}

}  // namespace

Napi::Value RealtimeEngineWrap::SetGraph(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  if (info.Length() <= 0 || !info[0].IsObject()) {
    Napi::TypeError::New(env, "expected a graph spec object").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  Napi::Object spec_obj = info[0].As<Napi::Object>();
  const Napi::Value nodes_value = spec_obj.Get("nodes");
  if (!nodes_value.IsArray()) {
    Napi::TypeError::New(env, "graph spec nodes must be an array").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  const Napi::Value connections_value = spec_obj.Get("connections");
  if (!connections_value.IsArray()) {
    Napi::TypeError::New(env, "graph spec connections must be an array")
        .ThrowAsJavaScriptException();
    return env.Undefined();
  }
  Napi::Array node_input = nodes_value.As<Napi::Array>();
  Napi::Array connection_input = connections_value.As<Napi::Array>();

  std::string text;
  std::vector<SonareEngineGraphNode> nodes;
  const uint32_t node_count = sonare_node::node_list_length(node_input, "spec.nodes");
  nodes.reserve(node_count);
  for (uint32_t i = 0; i < node_count; ++i) {
    Napi::Object obj;
    std::string at;
    if (!RequiredElementObject(env, node_input, i, "nodes", &obj, &at)) {
      return env.Undefined();
    }
    SonareEngineGraphNode node{};
    sonare_engine_graph_node_init(&node);
    if (!RequiredStringValue(env, obj.Get("id"), at + ".id", &text)) return env.Undefined();
    if (!CopyString(env, node.id, sizeof(node.id), text, "graph node id")) return env.Undefined();
    node.type = IntProperty(obj, "type", node.type);
    node.gain_db = FloatProperty(obj, "gainDb", node.gain_db);
    const Napi::Value ports = obj.Get("numPorts");
    if (!ports.IsUndefined() && !ports.IsNull()) {
      const std::string ports_subject = "spec." + at + ".numPorts";
      if (!sonare_node::RequiredDomainValue(env, ports, ports_subject.c_str(),
                                            sonare_c_detail::kEngineGraphNodePortsDomain,
                                            &node.num_ports)) {
        return env.Undefined();
      }
    }
    // A wrong-typed optional field left one pending JS exception; stop here so
    // no further N-API throw lands on top of it (that would be a fatal abort).
    if (env.IsExceptionPending()) return env.Undefined();
    nodes.push_back(node);
  }

  std::vector<SonareEngineGraphConnection> connections;
  const uint32_t connection_count =
      sonare_node::node_list_length(connection_input, "spec.connections");
  connections.reserve(connection_count);
  for (uint32_t i = 0; i < connection_count; ++i) {
    Napi::Object obj;
    std::string at;
    if (!RequiredElementObject(env, connection_input, i, "connections", &obj, &at)) {
      return env.Undefined();
    }
    SonareEngineGraphConnection connection{};
    if (!RequiredStringValue(env, obj.Get("sourceNode"), at + ".sourceNode", &text)) {
      return env.Undefined();
    }
    if (!CopyString(env, connection.source_node, sizeof(connection.source_node), text,
                    "graph connection sourceNode")) {
      return env.Undefined();
    }
    if (!sonare_node::RequiredIntValue(env, obj.Get("sourcePort"), at + ".sourcePort",
                                       &connection.source_port)) {
      return env.Undefined();
    }
    if (!RequiredStringValue(env, obj.Get("destNode"), at + ".destNode", &text)) {
      return env.Undefined();
    }
    if (!CopyString(env, connection.dest_node, sizeof(connection.dest_node), text,
                    "graph connection destNode")) {
      return env.Undefined();
    }
    if (!sonare_node::RequiredIntValue(env, obj.Get("destPort"), at + ".destPort",
                                       &connection.dest_port)) {
      return env.Undefined();
    }
    connection.mix = IntProperty(obj, "mix", 1);
    if (env.IsExceptionPending()) return env.Undefined();
    connections.push_back(connection);
  }

  std::vector<SonareEngineGraphParameterBinding> parameter_bindings;
  const Napi::Value bindings_value = spec_obj.Get("parameterBindings");
  if (!bindings_value.IsUndefined() && !bindings_value.IsNull()) {
    if (!bindings_value.IsArray()) {
      Napi::TypeError::New(env, "graph spec parameterBindings must be an array")
          .ThrowAsJavaScriptException();
      return env.Undefined();
    }
    Napi::Array binding_input = bindings_value.As<Napi::Array>();
    const uint32_t binding_count =
        sonare_node::node_list_length(binding_input, "spec.parameterBindings");
    parameter_bindings.reserve(binding_count);
    for (uint32_t i = 0; i < binding_count; ++i) {
      Napi::Object obj;
      std::string at;
      if (!RequiredElementObject(env, binding_input, i, "parameterBindings", &obj, &at)) {
        return env.Undefined();
      }
      SonareEngineGraphParameterBinding binding{};
      if (!sonare_node::RequiredUint32Value(env, obj.Get("paramId"), at + ".paramId",
                                            &binding.param_id)) {
        return env.Undefined();
      }
      if (!RequiredStringValue(env, obj.Get("nodeId"), at + ".nodeId", &text)) {
        return env.Undefined();
      }
      if (!CopyString(env, binding.node_id, sizeof(binding.node_id), text,
                      "graph parameter binding nodeId")) {
        return env.Undefined();
      }
      parameter_bindings.push_back(binding);
    }
  }

  SonareEngineGraphSpec spec{};
  spec.nodes = sonare_node::ElementData(nodes);
  spec.node_count = nodes.size();
  spec.connections = sonare_node::ElementData(connections);
  spec.connection_count = connections.size();
  spec.parameter_bindings = sonare_node::ElementData(parameter_bindings);
  spec.parameter_binding_count = parameter_bindings.size();
  if (!RequiredStringProperty(env, spec_obj, "inputNode", &text)) return env.Undefined();
  if (!CopyString(env, spec.input_node, sizeof(spec.input_node), text, "graph spec inputNode")) {
    return env.Undefined();
  }
  if (!RequiredStringProperty(env, spec_obj, "outputNode", &text)) return env.Undefined();
  if (!CopyString(env, spec.output_node, sizeof(spec.output_node), text, "graph spec outputNode")) {
    return env.Undefined();
  }
  spec.num_channels = IntProperty(spec_obj, "numChannels", 2);
  if (env.IsExceptionPending()) return env.Undefined();
  ThrowIfError(env, sonare_engine_set_graph(engine_, &spec));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::GraphNodeCount(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  size_t count = 0;
  ThrowIfError(env, sonare_engine_graph_node_count(engine_, &count));
  if (env.IsExceptionPending()) return env.Undefined();
  return Napi::Number::New(env, static_cast<double>(count));
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::GraphConnectionCount(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  size_t count = 0;
  ThrowIfError(env, sonare_engine_graph_connection_count(engine_, &count));
  if (env.IsExceptionPending()) return env.Undefined();
  return Napi::Number::New(env, static_cast<double>(count));
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::Process(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  ChannelBlock block = ReadChannels(info, 0);
  if (env.IsExceptionPending()) return env.Undefined();
  bool with_monitor = false;
  if (!OptionalBoolArg(env, info, 1, "withMonitor", false, &with_monitor)) {
    return env.Undefined();
  }

  ChannelBlock monitor;
  if (with_monitor) {
    monitor.frames = block.frames;
    monitor.storage.resize(block.storage.size());
    monitor.pointers.reserve(block.storage.size());
    for (size_t ch = 0; ch < block.storage.size(); ++ch) {
      monitor.storage[ch].assign(static_cast<size_t>(block.frames), 0.0f);
      monitor.pointers.push_back(monitor.storage[ch].data());
    }
  }

  // Audio-thread entry point: its failure carries no detail message of its own,
  // so it must not be reported through the thread-local one (see
  // ThrowIfRealtimeError).
  ThrowIfRealtimeError(
      env,
      sonare_engine_process(engine_, sonare_node::ElementData(block.pointers),
                            with_monitor ? sonare_node::ElementData(monitor.pointers) : nullptr,
                            static_cast<int>(block.pointers.size()), block.frames),
      sonare::error_reason_token(sonare::ErrorReason::EngineDeviceDriven));
  if (env.IsExceptionPending()) return env.Undefined();
  if (!with_monitor) return sonare_node::Float32ArraysFrom(env, block.storage);

  Napi::Object result = Napi::Object::New(env);
  result.Set("output", sonare_node::Float32ArraysFrom(env, block.storage));
  result.Set("monitor", sonare_node::Float32ArraysFrom(env, monitor.storage));
  return result;
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::RenderOffline(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  ChannelBlock block = ReadChannels(info, 0);
  if (env.IsExceptionPending()) return env.Undefined();
  int block_size = 0;  // C value 0 = library default offline block
  bool finalize = true;
  if (!OptionalDomainArg(env, info, 1, "blockSize", 0,
                         sonare_c_detail::kEngineRenderBlockSizeDomain, &block_size) ||
      !OptionalBoolArg(env, info, 2, "finalize", true, &finalize)) {
    return env.Undefined();
  }
  SonareEngineRenderOfflineOptions render_options;
  sonare_engine_render_offline_options_init(&render_options);
  render_options.finalize = finalize ? 1 : 0;
  ThrowIfError(env, sonare_engine_render_offline(engine_, sonare_node::ElementData(block.pointers),
                                                 static_cast<int>(block.pointers.size()),
                                                 block.frames, block_size, &render_options));
  if (env.IsExceptionPending()) return env.Undefined();
  return sonare_node::Float32ArraysFrom(env, block.storage);
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::FinishOfflineRender(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  ThrowIfError(env, sonare_engine_finish_offline_render(engine_));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::BounceOffline(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  if (info.Length() <= 0 || !info[0].IsObject()) {
    Napi::TypeError::New(env, "expected a bounce options object").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  Napi::Object obj = info[0].As<Napi::Object>();
  SonareEngineBounceOptions options{};
  sonare_engine_bounce_options_init(&options);
  if (!sonare_node::RequiredInt64Property(env, obj, "totalFrames", &options.total_frames)) {
    return env.Undefined();
  }
  options.block_size = IntProperty(obj, "blockSize", AbsentIsSentinel<int>{options.block_size});
  if (!RequiredIntProperty(env, obj, "numChannels", &options.num_channels)) {
    return env.Undefined();
  }
  options.target_sample_rate = sonare_node::DomainProperty(
      obj, "targetSampleRate", AbsentIsSentinel<int>{options.target_sample_rate},
      sonare_c_detail::kEngineSampleRateDomain);
  options.source_sample_rate = sonare_node::DomainProperty(
      obj, "sourceSampleRate", AbsentIsSentinel<int>{options.source_sample_rate},
      sonare_c_detail::kEngineSampleRateDomain);
  options.normalize_lufs = BoolProperty(obj, "normalizeLufs", options.normalize_lufs != 0) ? 1 : 0;
  options.target_lufs = sonare_node::FloatProperty(obj, "targetLufs", options.target_lufs);
  options.dither = IntProperty(obj, "dither", options.dither);
  options.dither_bits = IntProperty(obj, "ditherBits", options.dither_bits);
  options.dither_seed = Uint32Property(obj, "ditherSeed", options.dither_seed);
  SonareEngineBounceResult result{};
  ThrowIfError(env, sonare_engine_bounce_offline(engine_, &options, &result));
  if (env.IsExceptionPending()) return env.Undefined();
  Napi::Float32Array interleaved = Napi::Float32Array::New(env, result.sample_count);
  if (result.sample_count > 0 && result.interleaved != nullptr) {
    std::memcpy(sonare_node::ElementData(interleaved), result.interleaved,
                result.sample_count * sizeof(float));
  }
  // Capture scalars before freeing: the free contract only promises to release
  // the owned buffers, not to keep scalar fields readable afterwards.
  const int64_t frames = result.frames;
  const int num_channels = result.num_channels;
  const int sample_rate = result.sample_rate;
  const float integrated_lufs = result.integrated_lufs;
  const int has_quantize_clipped_samples = result.has_quantize_clipped_samples;
  const size_t quantize_clipped_samples = result.quantize_clipped_samples;
  sonare_free_engine_bounce_result(&result);
  Napi::Object out = Napi::Object::New(env);
  out.Set("interleaved", interleaved);
  out.Set("frames", Napi::Number::New(env, static_cast<double>(frames)));
  out.Set("numChannels", Napi::Number::New(env, num_channels));
  out.Set("sampleRate", Napi::Number::New(env, sample_rate));
  out.Set("integratedLufs", Napi::Number::New(env, integrated_lufs));
  sonare_node::SetOptionalCount(out, "quantizeClippedSamples", has_quantize_clipped_samples,
                                quantize_clipped_samples);
  return out;
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::FreezeOffline(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  if (info.Length() <= 0 || !info[0].IsObject()) {
    Napi::TypeError::New(env, "expected a freeze options object").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  Napi::Object obj = info[0].As<Napi::Object>();
  SonareEngineFreezeOptions options{};
  sonare_engine_freeze_options_init(&options);
  if (!sonare_node::RequiredInt64Property(env, obj, "totalFrames", &options.total_frames)) {
    return env.Undefined();
  }
  options.block_size = IntProperty(obj, "blockSize", AbsentIsSentinel<int>{options.block_size});
  if (!RequiredIntProperty(env, obj, "numChannels", &options.num_channels)) {
    return env.Undefined();
  }
  options.clip_id = Uint32Property(obj, "clipId", 1);
  options.start_ppq = sonare_node::DoubleProperty(obj, "startPpq", options.start_ppq);
  options.gain = FloatProperty(obj, "gain", options.gain);
  SonareEngineFreezeResult result{};
  ThrowIfError(env, sonare_engine_freeze_offline(engine_, &options, &result));
  if (env.IsExceptionPending()) return env.Undefined();
  Napi::Object out = Napi::Object::New(env);
  out.Set("clipId", Napi::Number::New(env, result.clip_id));
  out.Set("frames", Napi::Number::New(env, static_cast<double>(result.frames)));
  out.Set("numChannels", Napi::Number::New(env, result.num_channels));
  return out;
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::DrainTelemetry(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  return DrainTelemetryInto<SonareEngineTelemetry>(info, engine_, sonare_engine_drain_telemetry,
                                                   TelemetryToObject);
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::DrainMeterTelemetry(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  return DrainTelemetryInto<SonareMeterTelemetryRecord>(
      info, engine_, sonare_engine_drain_meter_telemetry, MeterTelemetryToObject);
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::MeterTargetInsertGainReduction(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  uint32_t target_id = 0;
  if (!RequiredUint32Arg(env, info, 0, "targetId", &target_id)) return env.Undefined();
  float db[SONARE_METER_MAX_INSERTS];
  size_t count = 0;
  ThrowIfError(env, sonare_engine_meter_target_insert_gain_reduction(
                        engine_, target_id, db, SONARE_METER_MAX_INSERTS, &count));
  if (env.IsExceptionPending()) return env.Undefined();
  count = std::min<size_t>(count, SONARE_METER_MAX_INSERTS);
  Napi::Array out = Napi::Array::New(env, count);
  for (size_t i = 0; i < count; ++i) {
    out.Set(static_cast<uint32_t>(i), Napi::Number::New(env, db[i]));
  }
  return out;
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::ConfigureScopeTelemetry(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  if (!info[0].IsNumber()) {
    Napi::TypeError::New(env, "intervalFrames must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[1].IsNumber()) {
    Napi::TypeError::New(env, "bandCount must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  int interval_frames = 0;
  size_t band_count = 0;
  if (!RequiredDomainValue(env, info[0], "intervalFrames",
                           sonare_c_detail::kEngineScopeIntervalDomain, &interval_frames) ||
      !RequiredDomainValue(env, info[1], "bandCount", sonare_c_detail::kEngineScopeBandCountDomain,
                           &band_count)) {
    return env.Undefined();
  }
  size_t applied = 0;
  ThrowIfError(
      env, sonare_engine_configure_scope_telemetry(engine_, interval_frames, band_count, &applied));
  if (env.IsExceptionPending()) return env.Undefined();
  return Napi::Number::New(env, static_cast<double>(applied));
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::DrainScopeTelemetry(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  return DrainTelemetryInto<SonareScopeTelemetryRecord>(
      info, engine_, sonare_engine_drain_scope_telemetry, ScopeTelemetryToObject);
  SONARE_NODE_CATCH(env)
}
