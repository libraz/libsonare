#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "c_api/engine_config_domains.h"
#include "engine/common.h"
#include "sonare_wrap_clip_page_provider.h"
#include "sonare_wrap_engine.h"
#include "sonare_wrap_options.h"
#include "sonare_wrap_project_timeline.h"
#include "sonare_wrap_utils.h"

using namespace sonare_node::engine;

namespace {

SonareEngineCaptureSource ParseCaptureSource(Napi::Env env, const Napi::Value& value) {
  if (value.IsString()) {
    const std::string source = sonare_node::node_narrow_string(env, value, "source");
    if (source == "output") return SONARE_ENGINE_CAPTURE_SOURCE_OUTPUT;
    if (source == "input") return SONARE_ENGINE_CAPTURE_SOURCE_INPUT;
  } else if (value.IsNumber()) {
    const int source = node_narrow_int(value.Env(), value, "source");
    if (source == SONARE_ENGINE_CAPTURE_SOURCE_OUTPUT) return SONARE_ENGINE_CAPTURE_SOURCE_OUTPUT;
    if (source == SONARE_ENGINE_CAPTURE_SOURCE_INPUT) return SONARE_ENGINE_CAPTURE_SOURCE_INPUT;
  }
  Napi::TypeError::New(env, "capture source must be 'output' or 'input'")
      .ThrowAsJavaScriptException();
  return SONARE_ENGINE_CAPTURE_SOURCE_OUTPUT;
}

int ParseWarpMode(Napi::Env env, const Napi::Value& value) {
  if (value.IsUndefined() || value.IsNull()) return SONARE_ENGINE_WARP_MODE_OFF;
  if (value.IsString()) {
    const std::string mode = sonare_node::node_narrow_string(env, value, "warpMode");
    if (mode == "off") return SONARE_ENGINE_WARP_MODE_OFF;
    if (mode == "repitch") return SONARE_ENGINE_WARP_MODE_REPITCH;
    if (mode == "tempo-sync") return SONARE_ENGINE_WARP_MODE_TEMPO_SYNC;
    if (mode == "time-stretch") return SONARE_ENGINE_WARP_MODE_TIME_STRETCH;
  } else if (value.IsNumber()) {
    const int mode = node_narrow_int(value.Env(), value, "mode");
    if (mode == SONARE_ENGINE_WARP_MODE_OFF || mode == SONARE_ENGINE_WARP_MODE_REPITCH ||
        mode == SONARE_ENGINE_WARP_MODE_TEMPO_SYNC ||
        mode == SONARE_ENGINE_WARP_MODE_TIME_STRETCH) {
      return mode;
    }
  }
  Napi::TypeError::New(env, "warpMode must be 'off', 'repitch', 'tempo-sync', or 'time-stretch'")
      .ThrowAsJavaScriptException();
  return SONARE_ENGINE_WARP_MODE_OFF;
}

const char* CaptureSourceName(int source) {
  return source == SONARE_ENGINE_CAPTURE_SOURCE_INPUT ? "input" : "output";
}

// Reads a JS array of sends into SonareEngineTrackSend, the one shape lanes,
// buses and the positional per-lane op share. Returns false with a pending JS
// exception on a malformed entry.
bool ReadSends(Napi::Env env, const Napi::Array& sends, const std::string& subject,
               std::vector<SonareEngineTrackSend>* out_sends) {
  const uint32_t send_count = sonare_node::node_list_length(sends, subject);
  out_sends->reserve(send_count);
  for (uint32_t send_index = 0; send_index < send_count; ++send_index) {
    Napi::Object send_obj;
    std::string at;
    if (!sonare_node::RequiredElementObject(env, sends, send_index, subject.c_str(), &send_obj,
                                            &at)) {
      return false;
    }
    SonareEngineTrackSend send{};
    if (!sonare_node::RequiredUint32Value(env, send_obj.Get("busId"), at + ".busId",
                                          &send.bus_id)) {
      return false;
    }
    send.level_db = FloatProperty(send_obj, "levelDb", send.level_db, at);
    send.enabled = BoolProperty(send_obj, "enabled", true, at) ? 1 : 0;
    // Default to post-fader when sendTiming is absent to preserve the
    // historical behavior before the field existed (post-fader is the zero
    // value of SonareSendTiming).
    send.send_timing = IntProperty(send_obj, "sendTiming", send.send_timing, at);
    if (env.IsExceptionPending()) return false;
    out_sends->push_back(send);
  }
  return true;
}

// Reads a lane's or bus's optional `sends` value named @p subject. Absent/null
// leaves *out_sends empty and returns true. Returns false with a pending JS
// exception on a malformed entry.
bool ReadOptionalSends(Napi::Env env, const Napi::Value& sends_value, const std::string& subject,
                       std::vector<SonareEngineTrackSend>* out_sends) {
  if (sends_value.IsUndefined() || sends_value.IsNull()) {
    return true;
  }
  if (!sends_value.IsArray()) {
    Napi::TypeError::New(env, subject + " must be an array").ThrowAsJavaScriptException();
    return false;
  }
  return ReadSends(env, sends_value.As<Napi::Array>(), subject, out_sends);
}

// Backing storage a SonareEngineClip read from JS points into.
struct ClipStorage {
  std::vector<std::vector<float>> samples;
  std::vector<const float*> pointers;
  std::vector<SonareEngineWarpAnchor> warp_anchors;
};

// Reads one JS clip object into @p out_clip, whose pointers land in @p out_storage.
// Returns false with a pending JS exception on a malformed clip.
bool ReadClip(Napi::Env env, const Napi::Value& entry, const std::string& label,
              ClipStorage* out_storage, SonareEngineClip* out_clip) {
  if (!entry.IsObject()) {
    Napi::TypeError::New(env, "clip must be an object").ThrowAsJavaScriptException();
    return false;
  }
  Napi::Object obj = entry.As<Napi::Object>();
  const Napi::Value page_provider_value = obj.Get("pageProvider");
  const bool has_page_provider =
      !page_provider_value.IsUndefined() && !page_provider_value.IsNull();
  Napi::Array channels = Napi::Array::New(env);
  if (!has_page_provider) {
    const Napi::Value channel_value = obj.Get("channels");
    if (!channel_value.IsArray() ||
        sonare_node::node_list_length(channel_value.As<Napi::Array>(), "channels") == 0) {
      Napi::TypeError::New(env, "clip requires non-empty channels or a pageProvider")
          .ThrowAsJavaScriptException();
      return false;
    }
    channels = channel_value.As<Napi::Array>();
  }
  auto& clip_storage = out_storage->samples;
  auto& clip_ptrs = out_storage->pointers;
  auto& clip_warp_anchors = out_storage->warp_anchors;
  const uint32_t channel_count = sonare_node::node_list_length(channels, "channels");
  clip_storage.reserve(channel_count);
  clip_ptrs.reserve(channel_count);
  size_t num_samples = 0;
  for (uint32_t ch = 0; ch < channel_count; ++ch) {
    Napi::Value value = channels.Get(ch);
    if (!sonare_node::IsFloat32Array(value)) {
      Napi::TypeError::New(env, "clip channel must be a Float32Array").ThrowAsJavaScriptException();
      return false;
    }
    Napi::Float32Array channel = value.As<Napi::Float32Array>();
    if (ch == 0) {
      num_samples = channel.ElementLength();
    } else if (channel.ElementLength() != num_samples) {
      Napi::RangeError::New(env, "all clip channels must have the same length")
          .ThrowAsJavaScriptException();
      return false;
    }
    clip_storage.emplace_back(sonare_node::ElementData(channel),
                              sonare_node::ElementData(channel) + channel.ElementLength());
    clip_ptrs.push_back(clip_storage.back().data());
  }

  SonareEngineClip& clip = *out_clip;
  sonare_engine_clip_init(&clip);
  if (!RequiredUint32Property(env, obj, "id", &clip.id)) return false;
  clip.track_id = Uint32Property(obj, "trackId", 0);
  if (env.IsExceptionPending()) return false;
  if (has_page_provider) {
    SonareClipPageProvider* provider = nullptr;
    if (!ClipPageProviderWrap::ReadHandle(env, page_provider_value, &provider)) return false;
    clip.page_provider = provider;
    clip.channels = nullptr;
    clip.num_channels = 0;
    clip.num_samples = 0;
  } else {
    clip.channels = sonare_node::ElementData(clip_ptrs);
    clip.num_channels = static_cast<int>(clip_ptrs.size());
    clip.num_samples = static_cast<int64_t>(num_samples);
  }
  if (!RequiredDoubleProperty(env, obj, "startPpq", &clip.start_ppq)) return false;
  clip.clip_offset_samples = Int64Property(obj, "clipOffsetSamples", clip.clip_offset_samples);
  clip.length_samples =
      Int64Property(obj, "lengthSamples", AbsentIsSentinel<int64_t>{clip.length_samples});
  clip.loop = BoolProperty(obj, "loop", clip.loop != 0) ? 1 : 0;
  clip.gain = FloatProperty(obj, "gain", clip.gain);
  clip.fade_in_samples = Int64Property(obj, "fadeInSamples", clip.fade_in_samples);
  clip.fade_out_samples = Int64Property(obj, "fadeOutSamples", clip.fade_out_samples);
  clip.fade_reference_offset_samples =
      Int64Property(obj, "fadeReferenceOffsetSamples", clip.fade_reference_offset_samples);
  if (env.IsExceptionPending()) return false;
  const Napi::Value fade_window_value = obj.Get("fadeReferenceLengthSamples");
  if (!fade_window_value.IsUndefined() && !fade_window_value.IsNull()) {
    const std::string window_subject = label + ".fadeReferenceLengthSamples";
    if (!sonare_node::RequiredInt64Value(env, fade_window_value, window_subject.c_str(),
                                         &clip.fade_reference_length_samples)) {
      return false;
    }
    if (clip.fade_reference_length_samples == 0) {
      sonare::util::check::refuse_outside(sonare_c_detail::kEngineClipFadeReferenceLengthDomain,
                                          window_subject.c_str());
    }
  }
  // A wrong-typed optional field left one pending JS exception; stop before
  // ParseWarpMode can throw a second one on top of it (a fatal abort).
  if (env.IsExceptionPending()) return false;
  clip.warp_mode = obj.Has("warpMode") ? ParseWarpMode(env, obj.Get("warpMode")) : clip.warp_mode;
  if (env.IsExceptionPending()) return false;
  const Napi::Value anchors_value = obj.Get("warpAnchors");
  if (!anchors_value.IsUndefined()) {
    if (!anchors_value.IsArray()) {
      Napi::TypeError::New(env, "warpAnchors must be an array").ThrowAsJavaScriptException();
      return false;
    }
    Napi::Array anchors = anchors_value.As<Napi::Array>();
    const uint32_t anchor_count = sonare_node::node_list_length(anchors, "warpAnchors");
    clip_warp_anchors.reserve(anchor_count);
    for (uint32_t anchor_index = 0; anchor_index < anchor_count; ++anchor_index) {
      Napi::Value anchor_value = anchors.Get(anchor_index);
      if (!anchor_value.IsObject()) {
        Napi::TypeError::New(env, "warp anchor must be an object").ThrowAsJavaScriptException();
        return false;
      }
      Napi::Object anchor = anchor_value.As<Napi::Object>();
      SonareEngineWarpAnchor out{};
      if (!RequiredDoubleProperty(env, anchor, "warpSample", &out.warp_sample)) {
        return false;
      }
      if (!RequiredDoubleProperty(env, anchor, "sourceSample", &out.source_sample)) {
        return false;
      }
      clip_warp_anchors.push_back(out);
    }
    clip.warp_anchors = sonare_node::ElementData(clip_warp_anchors);
    clip.warp_anchor_count = clip_warp_anchors.size();
  }
  return true;
}

}  // namespace

Napi::Value RealtimeEngineWrap::SetClips(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  if (info.Length() <= 0 || !info[0].IsArray()) {
    Napi::TypeError::New(env, "expected an array of clips").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  Napi::Array input = info[0].As<Napi::Array>();
  const uint32_t input_count = sonare_node::node_list_length(input, "clips");
  std::vector<ClipStorage> storage(input_count);
  std::vector<SonareEngineClip> clips(input_count);
  for (uint32_t i = 0; i < input_count; ++i) {
    if (!ReadClip(env, input.Get(i), "clips[" + std::to_string(i) + "]", &storage[i], &clips[i])) {
      return env.Undefined();
    }
  }
  ThrowIfError(env,
               sonare_engine_set_clips(engine_, sonare_node::ElementData(clips), clips.size()));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::UpsertClip(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  if (info.Length() <= 0) {
    Napi::TypeError::New(env, "expected a clip").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  ClipStorage storage;
  SonareEngineClip clip{};
  if (!ReadClip(env, info[0], "clip", &storage, &clip)) return env.Undefined();
  ThrowIfError(env, sonare_engine_upsert_clip(engine_, &clip));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::RemoveClip(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  uint32_t clip_id = 0;
  if (!RequiredUint32Arg(env, info, 0, "clipId", &clip_id)) return env.Undefined();
  ThrowIfError(env, sonare_engine_remove_clip(engine_, clip_id));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetTrackLanes(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  if (info.Length() <= 0 || !info[0].IsArray()) {
    Napi::TypeError::New(env, "expected an array of track lanes").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  Napi::Array input = info[0].As<Napi::Array>();
  std::vector<SonareEngineTrackLane> lanes;
  std::vector<std::vector<SonareEngineTrackSend>> send_storage;
  const uint32_t input_count = sonare_node::node_list_length(input, "track lanes");
  lanes.reserve(input_count);
  send_storage.reserve(input_count);
  for (uint32_t i = 0; i < input_count; ++i) {
    Napi::Value value = input.Get(i);
    SonareEngineTrackLane lane{};
    // Zero-init leaves source_channel_layout at 0 (mono); default to stereo so
    // existing callers that omit it keep the prior stereo behavior.
    lane.source_channel_layout = SONARE_CHANNEL_LAYOUT_STEREO;
    if (value.IsNumber()) {
      lane.track_id = node_narrow_uint32(value.Env(), value, "trackId");
    } else if (value.IsObject()) {
      Napi::Object obj = value.As<Napi::Object>();
      if (!sonare_node::RequiredUint32Value(env, obj.Get("trackId"),
                                            "lanes[" + std::to_string(i) + "].trackId",
                                            &lane.track_id)) {
        return env.Undefined();
      }
      lane.output_bus_id = Uint32Property(obj, "outputBusId", lane.output_bus_id);
      // The full-range value is checked BEFORE narrowing to the uint8_t C-ABI
      // field: narrowing first would let e.g. 257 wrap to 1 (a valid Stereo)
      // and arrive at the C ABI already inside the range its own check
      // accepts.
      const uint32_t source_channel_layout_raw =
          Uint32Property(obj, "sourceChannelLayout", lane.source_channel_layout);
      if (env.IsExceptionPending()) return env.Undefined();
      if (source_channel_layout_raw > 255) {
        Napi::RangeError::New(env, "sourceChannelLayout must be an integer in [0, 255]")
            .ThrowAsJavaScriptException();
        return env.Undefined();
      }
      if (source_channel_layout_raw != SONARE_CHANNEL_LAYOUT_STEREO) {
        sonare_node::MakeSonareError(env, SONARE_ERROR_NOT_SUPPORTED,
                                     "lanes[" + std::to_string(i) +
                                         "].sourceChannelLayout other than stereo is not supported")
            .ThrowAsJavaScriptException();
        return env.Undefined();
      }
      lane.source_channel_layout = static_cast<uint8_t>(source_channel_layout_raw);
      std::vector<SonareEngineTrackSend> lane_sends;
      if (!ReadOptionalSends(env, obj.Get("sends"), "lanes[" + std::to_string(i) + "].sends",
                             &lane_sends)) {
        return env.Undefined();
      }
      if (!lane_sends.empty()) {
        send_storage.push_back(std::move(lane_sends));
        lane.sends = send_storage.back().data();
        lane.send_count = send_storage.back().size();
      }
    } else {
      Napi::TypeError::New(env, "lanes[" + std::to_string(i) + "] must be an object")
          .ThrowAsJavaScriptException();
      return env.Undefined();
    }
    lanes.push_back(lane);
  }
  ThrowIfError(
      env, sonare_engine_set_track_lanes(engine_, sonare_node::ElementData(lanes), lanes.size()));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetTrackSends(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  uint32_t track_id = 0;
  if (!RequiredUint32Arg(env, info, 0, "trackId", &track_id)) return env.Undefined();
  if (info.Length() <= 1 || !info[1].IsArray()) {
    Napi::TypeError::New(env, "sends must be an array").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  std::vector<SonareEngineTrackSend> sends;
  if (!ReadSends(env, info[1].As<Napi::Array>(), "sends", &sends)) return env.Undefined();
  const SonareError err = sonare_engine_set_track_sends(
      engine_, track_id, sonare_node::ElementData(sends), sends.size());
  if (err != SONARE_OK) {
    sonare_node::ThrowLastSonareError(env, "", err);
  }
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetTrackOutputBus(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  uint32_t track_id = 0;
  uint32_t bus_id = 0;
  if (!RequiredUint32Arg(env, info, 0, "trackId", &track_id)) return env.Undefined();
  if (!RequiredUint32Arg(env, info, 1, "busId", &bus_id)) return env.Undefined();
  const SonareError err = sonare_engine_set_track_output_bus(engine_, track_id, bus_id);
  if (err != SONARE_OK) {
    sonare_node::ThrowLastSonareError(env, "", err);
  }
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetInputTrack(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  uint32_t track_id = 0;
  if (!RequiredUint32Arg(env, info, 0, "trackId", &track_id)) return env.Undefined();
  const SonareError err = sonare_engine_set_input_track(engine_, track_id);
  if (err != SONARE_OK) {
    sonare_node::ThrowLastSonareError(env, "", err);
  }
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::ClearInputTrack(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  ThrowIfError(env, sonare_engine_clear_input_track(engine_));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::InputTrack(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  uint32_t track_id = 0;
  int has_track = 0;
  if (const SonareError err = sonare_engine_input_track(engine_, &track_id, &has_track);
      err != SONARE_OK) {
    ThrowIfError(env, err);
    return env.Undefined();
  }
  return has_track != 0 ? Napi::Number::New(env, track_id) : env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetLaneSidechain(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  if (!info[0].IsNumber()) {
    Napi::TypeError::New(env, "ref must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[1].IsNumber()) {
    Napi::TypeError::New(env, "insertIndex must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[2].IsNumber()) {
    Napi::TypeError::New(env, "source.id must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  const uint32_t track_id = sonare_node::node_narrow_uint32(env, info[0], "ref");
  const uint32_t insert_index = sonare_node::node_narrow_uint32(env, info[1], "insertIndex");
  const uint32_t source_track_id = sonare_node::node_narrow_uint32(env, info[2], "source.id");
  ThrowIfError(env,
               sonare_engine_set_lane_sidechain(engine_, track_id, insert_index, source_track_id));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::ApplyProjectTimeline(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  const SonareProjectTimeline* timeline = nullptr;
  if (!ProjectTimelineWrap::ReadHandle(env, info[0], &timeline)) return env.Undefined();
  ThrowIfError(env, sonare_engine_apply_project_timeline(engine_, timeline));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetTrackBuses(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  if (info.Length() <= 0 || !info[0].IsArray()) {
    Napi::TypeError::New(env, "expected an array of track buses").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  Napi::Array input = info[0].As<Napi::Array>();
  std::vector<SonareEngineBus> buses;
  std::vector<std::vector<SonareEngineTrackSend>> send_storage;
  const uint32_t input_count = sonare_node::node_list_length(input, "track buses");
  buses.reserve(input_count);
  send_storage.reserve(input_count);
  for (uint32_t i = 0; i < input_count; ++i) {
    Napi::Object obj;
    std::string at;
    if (!sonare_node::RequiredElementObject(env, input, i, "buses", &obj, &at)) {
      return env.Undefined();
    }
    SonareEngineBus bus{};
    if (!sonare_node::RequiredUint32Value(env, obj.Get("busId"), at + ".busId", &bus.bus_id)) {
      return env.Undefined();
    }
    bus.gain_db = FloatProperty(obj, "gainDb", bus.gain_db);
    // Zero-init leaves channel_layout at 0 (mono); default to stereo so existing
    // callers that omit it keep the prior stereo behavior. The full-range
    // value is checked BEFORE narrowing to the uint8_t C-ABI field, the same
    // way the track lane's sourceChannelLayout above does.
    const uint32_t channel_layout_raw =
        Uint32Property(obj, "channelLayout", SONARE_CHANNEL_LAYOUT_STEREO);
    if (env.IsExceptionPending()) return env.Undefined();
    if (channel_layout_raw > 255) {
      Napi::RangeError::New(env, "channelLayout must be an integer in [0, 255]")
          .ThrowAsJavaScriptException();
      return env.Undefined();
    }
    bus.channel_layout = static_cast<uint8_t>(channel_layout_raw);
    // Bus this bus's output sums into instead of the master mix; 0 (the
    // zero-init default) keeps the bus on the master mix.
    bus.output_bus_id = Uint32Property(obj, "outputBusId", bus.output_bus_id);
    if (env.IsExceptionPending()) return env.Undefined();
    std::vector<SonareEngineTrackSend> bus_sends;
    if (!ReadOptionalSends(env, obj.Get("sends"), at + ".sends", &bus_sends))
      return env.Undefined();
    if (!bus_sends.empty()) {
      send_storage.push_back(std::move(bus_sends));
      bus.sends = send_storage.back().data();
      bus.send_count = send_storage.back().size();
    }
    buses.push_back(bus);
  }
  ThrowIfError(
      env, sonare_engine_set_track_buses(engine_, sonare_node::ElementData(buses), buses.size()));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetBusSidechain(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  if (!info[0].IsNumber()) {
    Napi::TypeError::New(env, "busId must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[1].IsNumber()) {
    Napi::TypeError::New(env, "insertIndex must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[2].IsNumber()) {
    Napi::TypeError::New(env, "source.kind must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[3].IsNumber()) {
    Napi::TypeError::New(env, "source.id must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  const uint32_t bus_id = sonare_node::node_narrow_uint32(env, info[0], "busId");
  const uint32_t insert_index = sonare_node::node_narrow_uint32(env, info[1], "insertIndex");
  const int source_kind = sonare_node::node_narrow_int(env, info[2], "source.kind");
  const uint32_t source_id = sonare_node::node_narrow_uint32(env, info[3], "source.id");
  ThrowIfError(
      env, sonare_engine_set_bus_sidechain(engine_, bus_id, insert_index, source_kind, source_id));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetMasterSidechain(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  if (!info[0].IsNumber()) {
    Napi::TypeError::New(env, "insertIndex must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[1].IsNumber()) {
    Napi::TypeError::New(env, "source.kind must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[2].IsNumber()) {
    Napi::TypeError::New(env, "source.id must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  const uint32_t insert_index = sonare_node::node_narrow_uint32(env, info[0], "insertIndex");
  const int source_kind = sonare_node::node_narrow_int(env, info[1], "source.kind");
  const uint32_t source_id = sonare_node::node_narrow_uint32(env, info[2], "source.id");
  ThrowIfError(env,
               sonare_engine_set_master_sidechain(engine_, insert_index, source_kind, source_id));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::CanSetLaneSidechain(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  if (!info[0].IsNumber()) {
    Napi::TypeError::New(env, "ref must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[1].IsNumber()) {
    Napi::TypeError::New(env, "insertIndex must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[2].IsNumber()) {
    Napi::TypeError::New(env, "source.id must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  const uint32_t track_id = sonare_node::node_narrow_uint32(env, info[0], "ref");
  const uint32_t insert_index = sonare_node::node_narrow_uint32(env, info[1], "insertIndex");
  const uint32_t source_track_id = sonare_node::node_narrow_uint32(env, info[2], "source.id");
  int refusal = 0;
  ThrowIfError(env, sonare_engine_can_set_lane_sidechain(engine_, track_id, insert_index,
                                                         source_track_id, &refusal));
  if (env.IsExceptionPending()) return env.Undefined();
  return Napi::Number::New(env, static_cast<double>(refusal));
  SONARE_NODE_CATCH(env)
}
Napi::Value RealtimeEngineWrap::CanSetBusSidechain(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  if (!info[0].IsNumber()) {
    Napi::TypeError::New(env, "busId must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[1].IsNumber()) {
    Napi::TypeError::New(env, "insertIndex must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[2].IsNumber()) {
    Napi::TypeError::New(env, "source.kind must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[3].IsNumber()) {
    Napi::TypeError::New(env, "source.id must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  const uint32_t bus_id = sonare_node::node_narrow_uint32(env, info[0], "busId");
  const uint32_t insert_index = sonare_node::node_narrow_uint32(env, info[1], "insertIndex");
  const int source_kind = sonare_node::node_narrow_int(env, info[2], "source.kind");
  const uint32_t source_id = sonare_node::node_narrow_uint32(env, info[3], "source.id");
  int refusal = 0;
  ThrowIfError(env, sonare_engine_can_set_bus_sidechain(engine_, bus_id, insert_index, source_kind,
                                                        source_id, &refusal));
  if (env.IsExceptionPending()) return env.Undefined();
  return Napi::Number::New(env, static_cast<double>(refusal));
  SONARE_NODE_CATCH(env)
}
Napi::Value RealtimeEngineWrap::CanSetMasterSidechain(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  if (!info[0].IsNumber()) {
    Napi::TypeError::New(env, "insertIndex must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[1].IsNumber()) {
    Napi::TypeError::New(env, "source.kind must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  if (!info[2].IsNumber()) {
    Napi::TypeError::New(env, "source.id must be an integer").ThrowAsJavaScriptException();
    return env.Undefined();
  }
  const uint32_t insert_index = sonare_node::node_narrow_uint32(env, info[0], "insertIndex");
  const int source_kind = sonare_node::node_narrow_int(env, info[1], "source.kind");
  const uint32_t source_id = sonare_node::node_narrow_uint32(env, info[2], "source.id");
  int refusal = 0;
  ThrowIfError(env, sonare_engine_can_set_master_sidechain(engine_, insert_index, source_kind,
                                                           source_id, &refusal));
  if (env.IsExceptionPending()) return env.Undefined();
  return Napi::Number::New(env, static_cast<double>(refusal));
  SONARE_NODE_CATCH(env)
}
Napi::Value RealtimeEngineWrap::ClipCount(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  size_t count = 0;
  ThrowIfError(env, sonare_engine_clip_count(engine_, &count));
  if (env.IsExceptionPending()) return env.Undefined();
  return Napi::Number::New(env, static_cast<double>(count));
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::PopClipPageRequest(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  SonareClipPageRequest request{};
  int has_request = 0;
  ThrowIfError(env, sonare_engine_pop_clip_page_request(engine_, &request, &has_request));
  if (!has_request) return env.Undefined();
  Napi::Object out = Napi::Object::New(env);
  out.Set("clipId", Napi::Number::New(env, request.clip_id));
  out.Set("channel", Napi::Number::New(env, request.channel));
  out.Set("sample", Napi::Number::New(env, static_cast<double>(request.sample)));
  return out;
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetClipPagePrefetchFrames(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  int64_t frames = 0;
  if (!OptionalDomainArg<int64_t>(env, info, 0, "frames", 0,
                                  sonare_c_detail::kEnginePrefetchFramesDomain, &frames)) {
    return env.Undefined();
  }
  ThrowIfError(env, sonare_engine_set_clip_page_prefetch_frames(engine_, frames));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::ClipPagePrefetchFrames(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  int64_t frames = 0;
  ThrowIfError(env, sonare_engine_clip_page_prefetch_frames(engine_, &frames));
  if (env.IsExceptionPending()) return env.Undefined();
  return Napi::Number::New(env, static_cast<double>(frames));
  SONARE_NODE_CATCH(env)
}

void RealtimeEngineWrap::InstallCaptureBuffers(Napi::Env env,
                                               std::vector<std::vector<float>>&& buffers,
                                               int64_t frames) {
  // Move storage into its final owner before sharing pointers with the C engine.
  // A pointer into the local vector would become invalid if the move assignment
  // cannot steal its allocation.
  capture_buffers_ = std::move(buffers);
  capture_ptrs_.clear();
  capture_ptrs_.reserve(capture_buffers_.size());
  for (auto& buffer : capture_buffers_) capture_ptrs_.push_back(buffer.data());

  SonareEngineCaptureBuffer buffer{};
  buffer.channels = sonare_node::ElementData(capture_ptrs_);
  buffer.num_channels = static_cast<int>(capture_ptrs_.size());
  buffer.capacity_frames = frames;
  ThrowIfError(env, sonare_engine_set_capture_buffer(engine_, &buffer));
  if (env.IsExceptionPending()) return;
  capture_capacity_frames_ = frames;
}

// Canonical form: the addon sizes the capture planes itself. Routing this
// through the channel-array form would make the caller build a full-size JS
// Float32Array per channel purely to be copied in and dropped, doubling the
// peak footprint of a long capture.
namespace {

// Reads and checks the extent arguments; false when a reader refused one. The planes are
// allocated ahead of the C entry, so the domain is read here.
bool ReadCaptureExtent(Napi::Env env, const Napi::CallbackInfo& info, int* num_channels,
                       int64_t* capacity_frames) {
  if (!RequiredDomainArg<int>(env, info, 0, "numChannels",
                              sonare_c_detail::kEngineCaptureChannelsDomain, num_channels) ||
      !RequiredDomainArg<int64_t>(env, info, 1, "capacityFrames",
                                  sonare_c_detail::kEngineCaptureCapacityFramesDomain,
                                  capacity_frames)) {
    return false;
  }
  sonare_c_detail::check_capture_samples_fit(*num_channels, *capacity_frames, "numChannels",
                                             "capacityFrames");
  return true;
}

}  // namespace

Napi::Value RealtimeEngineWrap::CheckCaptureBuffer(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  int num_channels = 0;
  int64_t capacity_frames = 0;
  ReadCaptureExtent(env, info, &num_channels, &capacity_frames);
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetCaptureBufferExtent(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  int num_channels = 0;
  int64_t capacity_frames = 0;
  if (!ReadCaptureExtent(env, info, &num_channels, &capacity_frames)) return env.Undefined();

  std::vector<std::vector<float>> buffers(static_cast<size_t>(num_channels));
  // Size each plane in place: constructing one sized plane and copying it per
  // channel would hold a full extra plane live for the length of the loop.
  for (std::vector<float>& plane : buffers) {
    plane.assign(static_cast<size_t>(capacity_frames), 0.0f);
  }
  InstallCaptureBuffers(env, std::move(buffers), capacity_frames);
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetCaptureBuffer(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  // Two arities: an array of caller-owned planes, or the addon-owned extent.
  // Anything else lands in the extent form and is reported against its named
  // arguments rather than as a generic "expected an array".
  if (!info[0].IsArray()) return SetCaptureBufferExtent(info);

  Napi::Array channels = info[0].As<Napi::Array>();
  const uint32_t channel_count = sonare_node::node_list_length(channels, "capture channels");
  if (channel_count == 0) {
    Napi::TypeError::New(env, "capture channels must not be empty").ThrowAsJavaScriptException();
    return env.Undefined();
  }

  std::vector<std::vector<float>> buffers;
  buffers.reserve(channel_count);
  int64_t frames = 0;
  for (uint32_t ch = 0; ch < channel_count; ++ch) {
    Napi::Value value = channels.Get(ch);
    if (!sonare_node::IsFloat32Array(value)) {
      Napi::TypeError::New(env, "capture channel must be a Float32Array")
          .ThrowAsJavaScriptException();
      return env.Undefined();
    }
    Napi::Float32Array channel = value.As<Napi::Float32Array>();
    if (sonare_node::ElementData(channel) == nullptr) {
      Napi::TypeError::New(env, "capture channel must not be detached")
          .ThrowAsJavaScriptException();
      return env.Undefined();
    }
    if (ch == 0) {
      frames = static_cast<int64_t>(channel.ElementLength());
      if (frames <= 0) {
        Napi::TypeError::New(env, "capture channels must not be empty")
            .ThrowAsJavaScriptException();
        return env.Undefined();
      }
    } else if (static_cast<int64_t>(channel.ElementLength()) != frames) {
      Napi::RangeError::New(env, "all capture channels must have the same length")
          .ThrowAsJavaScriptException();
      return env.Undefined();
    }
    buffers.emplace_back(sonare_node::ElementData(channel),
                         sonare_node::ElementData(channel) + channel.ElementLength());
  }

  InstallCaptureBuffers(env, std::move(buffers), frames);
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::ArmCapture(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  bool armed = true;
  if (!OptionalBoolArg(env, info, 0, "armed", true, &armed)) return env.Undefined();
  ThrowIfError(env, sonare_engine_arm_capture(engine_, armed ? 1 : 0));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetCapturePunch(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  int64_t start_sample = 0;
  int64_t end_sample = 0;
  bool enabled = true;
  if (!OptionalInt64Arg(env, info, 0, "startSample", 0, &start_sample) ||
      !OptionalInt64Arg(env, info, 1, "endSample", 0, &end_sample) ||
      !OptionalBoolArg(env, info, 2, "enabled", true, &enabled)) {
    return env.Undefined();
  }
  ThrowIfError(env,
               sonare_engine_set_capture_punch(engine_, start_sample, end_sample, enabled ? 1 : 0));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetCaptureSource(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  if (info.Length() <= 0 || info[0].IsUndefined()) {
    Napi::TypeError::New(env, "capture source must be 'output' or 'input'")
        .ThrowAsJavaScriptException();
    return env.Undefined();
  }
  const SonareEngineCaptureSource source = ParseCaptureSource(env, info[0]);
  if (env.IsExceptionPending()) return env.Undefined();
  ThrowIfError(env, sonare_engine_set_capture_source(engine_, source));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetRecordOffsetSamples(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  int64_t offset_samples = 0;
  if (!OptionalInt64Arg(env, info, 0, "offsetSamples", 0, &offset_samples)) return env.Undefined();
  ThrowIfError(env, sonare_engine_set_record_offset_samples(engine_, offset_samples));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetCaptureTiming(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  int64_t offset_samples = 0;
  int64_t start_sample = 0;
  int64_t end_sample = 0;
  bool enabled = false;
  if (!OptionalInt64Arg(env, info, 0, "recordOffsetSamples", 0, &offset_samples) ||
      !OptionalInt64Arg(env, info, 1, "punchStartSample", 0, &start_sample) ||
      !OptionalInt64Arg(env, info, 2, "punchEndSample", 0, &end_sample) ||
      !OptionalBoolArg(env, info, 3, "punchEnabled", false, &enabled)) {
    return env.Undefined();
  }
  ThrowIfError(env, sonare_engine_set_capture_timing(engine_, offset_samples, start_sample,
                                                     end_sample, enabled ? 1 : 0));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::SetInputMonitor(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  bool enabled = true;
  float gain = 1.0f;
  if (!OptionalBoolArg(env, info, 0, "enabled", true, &enabled) ||
      !OptionalFloatArg(env, info, 1, "gain", 1.0f, &gain)) {
    return env.Undefined();
  }
  ThrowIfError(env, sonare_engine_set_input_monitor(engine_, enabled ? 1 : 0, gain));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::InputMonitor(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  int enabled = 0;
  float gain = 0.0f;
  if (const SonareError err = sonare_engine_input_monitor(engine_, &enabled, &gain);
      err != SONARE_OK) {
    ThrowIfError(env, err);
    return env.Undefined();
  }
  Napi::Object out = Napi::Object::New(env);
  out.Set("enabled", Napi::Boolean::New(env, enabled != 0));
  out.Set("gain", Napi::Number::New(env, gain));
  return out;
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::ResetCapture(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  ThrowIfError(env, sonare_engine_reset_capture(engine_));
  return env.Undefined();
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::CaptureStatus(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  SonareEngineCaptureStatus status{};
  ThrowIfError(env, sonare_engine_capture_status(engine_, &status));
  if (env.IsExceptionPending()) return env.Undefined();
  Napi::Object out = Napi::Object::New(env);
  out.Set("capturedFrames", Napi::Number::New(env, static_cast<double>(status.captured_frames)));
  out.Set("droppedFrames", Napi::Number::New(env, static_cast<double>(status.dropped_frames)));
  out.Set("armed", Napi::Boolean::New(env, status.armed != 0));
  out.Set("punchEnabled", Napi::Boolean::New(env, status.punch_enabled != 0));
  out.Set("source", Napi::String::New(env, CaptureSourceName(status.source)));
  out.Set("recordOffsetSamples",
          Napi::Number::New(env, static_cast<double>(status.record_offset_samples)));
  return out;
  SONARE_NODE_CATCH(env)
}

Napi::Value RealtimeEngineWrap::CapturedAudio(const Napi::CallbackInfo& info) {
  Napi::Env env = info.Env();
  SONARE_NODE_TRY
  SONARE_NODE_REQUIRE_OPEN(env, engine_, "RealtimeEngine");
  SonareEngineCaptureStatus status{};
  ThrowIfError(env, sonare_engine_capture_status(engine_, &status));
  if (env.IsExceptionPending()) return env.Undefined();

  // Clamp the captured frame count to the installed capacity so that we never
  // read past the planes setCaptureBuffer() allocated.
  int64_t frames = status.captured_frames;
  if (frames < 0) frames = 0;
  if (frames > capture_capacity_frames_) frames = capture_capacity_frames_;

  Napi::Array out = Napi::Array::New(env, capture_buffers_.size());
  for (size_t ch = 0; ch < capture_buffers_.size(); ++ch) {
    const std::vector<float>& source = capture_buffers_[ch];
    const size_t count = static_cast<size_t>(frames);
    out.Set(static_cast<uint32_t>(ch), sonare_node::Float32ArrayFrom(env, source.data(), count));
  }
  return out;
  SONARE_NODE_CATCH(env)
}
