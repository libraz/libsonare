/// @file struct_extent_engine_test.cpp
/// @brief Engine, mixing and mastering entries read growable structs at every released size.

#include <sonare/sonare_c.h>

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

/// The SonareEngineClip layout v2.0.0 shipped: 120 bytes, ending at page_provider.
struct ClipV200 {
  uint32_t struct_size;
  uint32_t id;
  uint32_t track_id;
  const float* const* channels;
  int num_channels;
  int64_t num_samples;
  double start_ppq;
  int64_t clip_offset_samples;
  int64_t length_samples;
  int loop;
  float gain;
  int64_t fade_in_samples;
  int64_t fade_out_samples;
  int warp_mode;
  const SonareEngineWarpAnchor* warp_anchors;
  size_t warp_anchor_count;
  SonareClipPageProvider* page_provider;
};

constexpr size_t kClipMin = 120;
constexpr size_t kClipS = sizeof(SonareEngineClip);
constexpr size_t kMaxStructSize = 4096;
static_assert(sizeof(ClipV200) == kClipMin, "the v2.0.0 clip was 120 bytes");
static_assert(offsetof(ClipV200, page_provider) == offsetof(SonareEngineClip, page_provider),
              "the 2.1 clip keeps the v2.0.0 prefix");
static_assert(kClipS > kClipMin, "the clip grew past its first release");

constexpr int kSampleRate = 48000;
constexpr int kBlockSize = 128;
constexpr int64_t kSourceFrames = 1024;
constexpr int64_t kRenderFrames = 4096;
constexpr uint32_t kTrack = 1;

std::string last_message() { return sonare_last_error_message(); }
std::string last_subject() {
  const char* subject = sonare_last_refusal_subject(0);
  return subject == nullptr ? std::string() : std::string(subject);
}

const std::string kClipInitPredicate = "must be set by sonare_engine_clip_init";
std::string excess_predicate(size_t size) {
  return "must leave bytes past " + std::to_string(size) + " zero: this library does not read them";
}

/// A ramp both channels of every clip point at.
struct Source {
  Source() : plane(static_cast<size_t>(kSourceFrames)), channels{plane.data(), plane.data()} {
    for (size_t i = 0; i < plane.size(); ++i) plane[i] = static_cast<float>(i % 64) / 64.0f;
  }
  std::vector<float> plane;
  const float* channels[2];
};

/// A valid clip at this header's size, started from the init macro.
SonareEngineClip valid_clip(const Source& source, uint32_t id) {
  SonareEngineClip clip;
  sonare_engine_clip_init(&clip);
  clip.id = id;
  clip.track_id = kTrack;
  clip.channels = source.channels;
  clip.num_channels = 2;
  clip.num_samples = kSourceFrames;
  clip.start_ppq = 0.25 * static_cast<double>(id - 1);
  clip.gain = 0.5f;
  clip.fade_in_samples = 32;
  return clip;
}

/// 8-byte aligned caller memory holding @p count clip images of @p stride bytes each.
class ClipImages {
 public:
  ClipImages(size_t stride, size_t count, unsigned char fill)
      : stride_(stride), storage_((stride * count + 64) / 8 + 1) {
    std::memset(storage_.data(), fill, storage_.size() * sizeof(uint64_t));
  }
  unsigned char* bytes() { return reinterpret_cast<unsigned char*>(storage_.data()); }
  unsigned char* at(size_t index) { return bytes() + index * stride_; }
  const SonareEngineClip* clips() { return reinterpret_cast<const SonareEngineClip*>(bytes()); }
  /// Copies the first min(stride, sizeof) bytes of @p clip into element @p index and sets its
  /// struct_size to @p size.
  void put(size_t index, const SonareEngineClip& clip, uint32_t size) {
    std::memcpy(at(index), &clip, stride_ < kClipS ? stride_ : kClipS);
    std::memcpy(at(index), &size, sizeof size);
  }
  size_t byte_count() const { return storage_.size() * sizeof(uint64_t); }

 private:
  size_t stride_;
  std::vector<uint64_t> storage_;
};

SonareEngine* make_engine() {
  SonareEngine* engine = nullptr;
  REQUIRE(sonare_engine_create(&engine) == SONARE_OK);
  REQUIRE(sonare_engine_prepare(engine, kSampleRate, kBlockSize, 64, 16, 0) == SONARE_OK);
  REQUIRE(sonare_engine_set_tempo(engine, 120.0) == SONARE_OK);
  const SonareEngineTrackLane lane{kTrack, nullptr, 0, 0,
                                   static_cast<uint8_t>(SONARE_CHANNEL_LAYOUT_STEREO)};
  REQUIRE(sonare_engine_set_track_lanes(engine, &lane, 1) == SONARE_OK);
  return engine;
}

std::vector<float> render(SonareEngine* engine) {
  REQUIRE(sonare_engine_settle_parameters(engine) == SONARE_OK);
  std::vector<float> left(static_cast<size_t>(kRenderFrames));
  std::vector<float> right(static_cast<size_t>(kRenderFrames));
  float* planes[2] = {left.data(), right.data()};
  REQUIRE(sonare_engine_render_offline(engine, planes, 2, kRenderFrames, kBlockSize, nullptr) ==
          SONARE_OK);
  left.insert(left.end(), right.begin(), right.end());
  return left;
}

/// The render of @p clips published through set_clips on a fresh engine.
std::vector<float> render_set(const SonareEngineClip* clips, size_t count) {
  SonareEngine* engine = make_engine();
  REQUIRE(sonare_engine_set_clips(engine, clips, count) == SONARE_OK);
  std::vector<float> out = render(engine);
  sonare_engine_destroy(engine);
  return out;
}

bool all_equal(const unsigned char* bytes, size_t count, unsigned char value) {
  for (size_t i = 0; i < count; ++i) {
    if (bytes[i] != value) return false;
  }
  return true;
}

uint32_t size_of(const unsigned char* image) {
  uint32_t size = 0;
  std::memcpy(&size, image, sizeof size);
  return size;
}

}  // namespace

TEST_CASE("a v2.0.0 clip binary initializes and publishes 120-byte clips",
          "[struct_extent][engine]") {
  const Source source;
  const SonareEngineClip full = valid_clip(source, 1);
  const std::vector<float> reference = render_set(&full, 1);

  // A 120-byte struct with a sentinel straight after it, initialized by the exported function.
  struct Probe {
    ClipV200 clip;
    unsigned char sentinel[32];
  } probe;
  std::memset(&probe, 0xFF, sizeof probe);
  (sonare_engine_clip_init)(reinterpret_cast<SonareEngineClip*>(&probe.clip));
  CHECK(probe.clip.struct_size == kClipMin);
  CHECK(all_equal(probe.sentinel, sizeof probe.sentinel, 0xFF));
  CHECK(probe.clip.gain == 1.0f);
  CHECK(probe.clip.length_samples == SONARE_ENGINE_CLIP_LENGTH_TO_END);
  probe.clip.id = 1;
  probe.clip.track_id = kTrack;
  probe.clip.channels = source.channels;
  probe.clip.num_channels = 2;
  probe.clip.num_samples = kSourceFrames;
  probe.clip.gain = 0.5f;
  probe.clip.fade_in_samples = 32;

  // The 0xFF sentinel would be a negative fade window if it were read as the trailing fields.
  const auto* as_clip = reinterpret_cast<const SonareEngineClip*>(&probe.clip);
  CHECK(render_set(as_clip, 1) == reference);
  CHECK(all_equal(probe.sentinel, sizeof probe.sentinel, 0xFF));

  SonareEngine* engine = make_engine();
  REQUIRE(sonare_engine_upsert_clip(engine, as_clip) == SONARE_OK);
  CHECK(render(engine) == reference);
  sonare_engine_destroy(engine);
  CHECK(all_equal(probe.sentinel, sizeof probe.sentinel, 0xFF));

  SECTION("three elements at the 120-byte stride") {
    struct ArrayProbe {
      ClipV200 clips[3];
      unsigned char sentinel[32];
    } array;
    std::memset(&array, 0xFF, sizeof array);
    SonareEngineClip expected[3];
    for (uint32_t i = 0; i < 3; ++i) {
      (sonare_engine_clip_init)(reinterpret_cast<SonareEngineClip*>(&array.clips[i]));
      expected[i] = valid_clip(source, i + 1);
      std::memcpy(&array.clips[i], &expected[i], kClipMin);
      array.clips[i].struct_size = kClipMin;
    }
    CHECK(render_set(reinterpret_cast<const SonareEngineClip*>(array.clips), 3) ==
          render_set(expected, 3));
    CHECK(all_equal(array.sentinel, sizeof array.sentinel, 0xFF));
  }

  SECTION("a 0xFF-filled stack region") {
    alignas(8) unsigned char stack[kClipS + 16];
    std::memset(stack, 0xFF, sizeof stack);
    (sonare_engine_clip_init)(reinterpret_cast<SonareEngineClip*>(stack));
    CHECK(size_of(stack) == kClipMin);
    CHECK(all_equal(stack + kClipMin, sizeof stack - kClipMin, 0xFF));
    std::memcpy(stack, &full, kClipMin);
    const uint32_t size = kClipMin;
    std::memcpy(stack, &size, sizeof size);
    CHECK(render_set(reinterpret_cast<const SonareEngineClip*>(stack), 1) == reference);
  }
}

TEST_CASE("a clip's struct_size is accepted at a released size or above sizeof with zero excess",
          "[struct_extent][engine]") {
  const Source source;
  const SonareEngineClip clip = valid_clip(source, 1);
  SonareEngine* engine = make_engine();

  for (const uint32_t size : {0u, 1u, 2u, 3u, static_cast<uint32_t>(kClipMin - 1), 124u, 128u,
                              static_cast<uint32_t>(kMaxStructSize + 1)}) {
    CAPTURE(size);
    ClipImages image(kClipS, 1, 0);
    image.put(0, clip, size);
    CHECK(sonare_engine_upsert_clip(engine, image.clips()) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(last_message() == "clip.struct_size " + kClipInitPredicate);
  }

  for (const size_t size : {kClipMin, kClipS, kClipS + 1, kClipS + 7, kMaxStructSize}) {
    CAPTURE(size);
    ClipImages image(size, 1, 0);
    image.put(0, clip, static_cast<uint32_t>(size));
    CHECK(sonare_engine_upsert_clip(engine, image.clips()) == SONARE_OK);
  }

  for (const size_t excess_at : {kClipS, kClipS + 7}) {
    CAPTURE(excess_at);
    ClipImages image(kClipS + 8, 1, 0);
    image.put(0, clip, static_cast<uint32_t>(kClipS + 8));
    image.bytes()[excess_at] = 1;
    CHECK(sonare_engine_upsert_clip(engine, image.clips()) == SONARE_ERROR_NOT_SUPPORTED);
    CHECK(last_subject() == "clip.struct_size");
    CHECK(last_message() == "clip.struct_size " + excess_predicate(kClipS));
  }

  // Bisecting struct_size over zero excess finds 4096 as the largest accepted size.
  uint32_t low = static_cast<uint32_t>(kClipS);
  uint32_t high = 1u << 16;
  ClipImages wide(high, 1, 0);
  while (high - low > 1) {
    const uint32_t mid = low + (high - low) / 2;
    wide.put(0, clip, mid);
    (sonare_engine_upsert_clip(engine, wide.clips()) == SONARE_OK ? low : high) = mid;
  }
  CHECK(low == kMaxStructSize);

  CHECK(sonare_engine_upsert_clip(engine, nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last_message() == "clip must not be NULL");
  sonare_engine_destroy(engine);
}

TEST_CASE("sonare_engine_clip_init writes only the size it was asked for",
          "[struct_extent][engine]") {
  SECTION("the function form fills the first released size") {
    void (*init)(SonareEngineClip*) = &sonare_engine_clip_init;
    SonareEngineClip clip;
    std::memset(&clip, 0xFF, sizeof clip);
    init(&clip);
    CHECK(clip.struct_size == kClipMin);
    CHECK(all_equal(reinterpret_cast<const unsigned char*>(&clip) + kClipMin, kClipS - kClipMin,
                    0xFF));

    const Source source;
    const SonareEngineClip full = valid_clip(source, 1);
    std::memcpy(&clip, &full, kClipMin);
    clip.struct_size = kClipMin;
    CHECK(render_set(&clip, 1) == render_set(&full, 1));
  }

  SECTION("the macro fills the caller's sizeof") {
    SonareEngineClip clip;
    std::memset(&clip, 0xFF, sizeof clip);
    sonare_engine_clip_init(&clip);
    CHECK(clip.struct_size == kClipS);
    CHECK(clip.fade_reference_offset_samples == 0);
    CHECK(clip.fade_reference_length_samples == 0);
  }

  SECTION("init_sized at released and larger sizes") {
    for (const size_t size : {kClipMin, kClipS, kClipS + 8}) {
      CAPTURE(size);
      ClipImages image(size, 1, 0xFF);
      sonare_engine_clip_init_sized(reinterpret_cast<SonareEngineClip*>(image.bytes()), size);
      CHECK(sonare_last_error_code() == SONARE_OK);
      CHECK(size_of(image.bytes()) == size);
      if (size > kClipS) CHECK(all_equal(image.bytes() + kClipS, size - kClipS, 0));
      CHECK(all_equal(image.bytes() + size, image.byte_count() - size, 0xFF));
    }
  }

  SECTION("init_sized at a size no entry accepts") {
    for (const size_t size : {size_t{124}, kMaxStructSize + 1}) {
      CAPTURE(size);
      ClipImages image(kClipS, 1, 0xFF);
      sonare_engine_clip_init_sized(reinterpret_cast<SonareEngineClip*>(image.bytes()), size);
      CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(size_of(image.bytes()) == 0);
    }
    sonare_engine_clip_init_sized(nullptr, kClipS);
    CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(last_message() == "clip must not be NULL");
  }
}

TEST_CASE("sonare_engine_set_clips strides by element 0's struct_size", "[struct_extent][engine]") {
  const Source source;
  SonareEngine* engine = make_engine();
  const SonareEngineClip clip = valid_clip(source, 1);

  SECTION("an empty set reads no element") {
    CHECK(sonare_engine_set_clips(engine, nullptr, 0) == SONARE_OK);
    ClipImages garbage(kClipS, 1, 0xFF);
    CHECK(sonare_engine_set_clips(engine, garbage.clips(), 0) == SONARE_OK);
  }

  SECTION("a NULL array with a count") {
    CHECK(sonare_engine_set_clips(engine, nullptr, 1) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(last_message() == "clips must not be NULL when clip_count is not 0");
  }

  SECTION("element 0 below the first released size") {
    ClipImages image(kClipS, 2, 0);
    image.put(0, clip, static_cast<uint32_t>(kClipMin - 1));
    CHECK(sonare_engine_set_clips(engine, image.clips(), 2) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(last_message() == "clips[0].struct_size " + kClipInitPredicate);
  }

  SECTION("an element whose struct_size differs from element 0") {
    for (const uint32_t other :
         {static_cast<uint32_t>(kClipMin), static_cast<uint32_t>(kClipS + 8)}) {
      CAPTURE(other);
      ClipImages image(kClipS, 3, 0);
      image.put(0, clip, static_cast<uint32_t>(kClipS));
      image.put(1, valid_clip(source, 2), static_cast<uint32_t>(kClipS));
      image.put(2, valid_clip(source, 3), other);
      CHECK(sonare_engine_set_clips(engine, image.clips(), 3) == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(last_message() == "clips[2].struct_size must equal clips[0].struct_size");
    }
  }

  SECTION("a stride above sizeof with nonzero excess in a later element") {
    const size_t stride = kClipS + 8;
    ClipImages image(stride, 3, 0);
    for (uint32_t i = 0; i < 3; ++i) image.put(i, valid_clip(source, i + 1), stride);
    REQUIRE(sonare_engine_set_clips(engine, image.clips(), 3) == SONARE_OK);
    image.at(2)[kClipS + 3] = 7;
    CHECK(sonare_engine_set_clips(engine, image.clips(), 3) == SONARE_ERROR_NOT_SUPPORTED);
    CHECK(last_subject() == "clips[2].struct_size");
  }

  SECTION("a stride that is not a multiple of the alignment") {
    const size_t stride = kClipS + 1;
    ClipImages image(stride, 2, 0);
    for (uint32_t i = 0; i < 2; ++i) image.put(i, valid_clip(source, i + 1), stride);
    const SonareEngineClip expected[2] = {valid_clip(source, 1), valid_clip(source, 2)};
    const std::vector<float> unaligned = render_set(image.clips(), 2);
    CHECK(unaligned == render_set(expected, 2));
  }

  SECTION("a count whose span overflows") {
    ClipImages image(kClipS, 1, 0);
    image.put(0, clip, static_cast<uint32_t>(kClipS));
    const size_t count = std::numeric_limits<size_t>::max() / kClipS + 1;
    CHECK(sonare_engine_set_clips(engine, image.clips(), count) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(last_subject() == "clips");
  }

  sonare_engine_destroy(engine);
}

TEST_CASE("engine option structs accept a larger zero-excess size", "[struct_extent][engine]") {
  SonareEngine* engine = make_engine();

  SECTION("metronome") {
    ClipImages image(sizeof(SonareEngineMetronomeConfig) + 8, 1, 0);
    auto* config = reinterpret_cast<SonareEngineMetronomeConfig*>(image.bytes());
    sonare_engine_metronome_config_init(config);
    config->struct_size = static_cast<uint32_t>(sizeof(SonareEngineMetronomeConfig) + 8);
    CHECK(sonare_engine_set_metronome(engine, config) == SONARE_OK);
    image.bytes()[sizeof(SonareEngineMetronomeConfig)] = 1;
    CHECK(sonare_engine_set_metronome(engine, config) == SONARE_ERROR_NOT_SUPPORTED);
    CHECK(last_subject() == "config.struct_size");
  }

  SECTION("render offline options: NULL is every default") {
    std::vector<float> plane(kBlockSize);
    float* planes[2] = {plane.data(), plane.data()};
    CHECK(sonare_engine_render_offline(engine, planes, 2, kBlockSize, kBlockSize, nullptr) ==
          SONARE_OK);
    SonareEngineRenderOfflineOptions options;
    sonare_engine_render_offline_options_init(&options);
    options.struct_size = 0;
    CHECK(sonare_engine_render_offline(engine, planes, 2, kBlockSize, kBlockSize, &options) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(last_message() ==
          "options.struct_size must be set by sonare_engine_render_offline_options_init");
  }

#if defined(SONARE_WITH_GRAPH)
  SECTION("graph nodes at a stride above sizeof") {
    constexpr size_t kNodeS = sizeof(SonareEngineGraphNode);
    const size_t stride = kNodeS + 8;
    ClipImages image(stride, 2, 0);
    const char* ids[2] = {"in", "out"};
    for (size_t i = 0; i < 2; ++i) {
      SonareEngineGraphNode node;
      sonare_engine_graph_node_init(&node);
      std::strncpy(node.id, ids[i], sizeof(node.id) - 1);
      node.num_ports = 1;
      node.struct_size = static_cast<uint32_t>(stride);
      std::memcpy(image.at(i), &node, kNodeS);
    }
    SonareEngineGraphConnection connection{};
    std::strncpy(connection.source_node, "in", sizeof(connection.source_node) - 1);
    std::strncpy(connection.dest_node, "out", sizeof(connection.dest_node) - 1);
    SonareEngineGraphSpec spec{};
    spec.nodes = reinterpret_cast<const SonareEngineGraphNode*>(image.bytes());
    spec.node_count = 2;
    spec.connections = &connection;
    spec.connection_count = 1;
    std::strncpy(spec.input_node, "in", sizeof(spec.input_node) - 1);
    std::strncpy(spec.output_node, "out", sizeof(spec.output_node) - 1);
    spec.num_channels = 1;
    CHECK(sonare_engine_set_graph(engine, &spec) == SONARE_OK);
    image.at(1)[kNodeS] = 1;
    CHECK(sonare_engine_set_graph(engine, &spec) == SONARE_ERROR_NOT_SUPPORTED);
    CHECK(last_subject() == "spec.nodes[1].struct_size");
  }
#endif

  sonare_engine_destroy(engine);
}

#if defined(SONARE_WITH_MIXING)
TEST_CASE("mixer option structs accept NULL, released and larger zero-excess sizes",
          "[struct_extent][mixing]") {
  SonareMixer* mixer = nullptr;
  REQUIRE(sonare_mixer_create(kSampleRate, kBlockSize, &mixer) == SONARE_OK);
  REQUIRE(sonare_mixer_add_strip(mixer, "a", nullptr) != nullptr);
  CHECK(sonare_mixer_configure_master_meter(mixer, nullptr) == SONARE_OK);

  ClipImages image(sizeof(SonareMixerAddStripOptions) + 8, 1, 0);
  auto* options = reinterpret_cast<SonareMixerAddStripOptions*>(image.bytes());
  sonare_mixer_add_strip_options_init(options);
  CHECK(options->struct_size == sizeof(SonareMixerAddStripOptions));
  options->struct_size = static_cast<uint32_t>(sizeof(SonareMixerAddStripOptions) + 8);
  CHECK(sonare_mixer_add_strip(mixer, "b", options) != nullptr);
  image.bytes()[sizeof(SonareMixerAddStripOptions) + 7] = 1;
  CHECK(sonare_mixer_add_strip(mixer, "c", options) == nullptr);
  CHECK(sonare_last_error_code() == SONARE_ERROR_NOT_SUPPORTED);
  CHECK(last_subject() == "options.struct_size");

  SonareMixerMasterMeterConfig meter;
  sonare_mixer_master_meter_config_init(&meter);
  meter.struct_size = 3;
  CHECK(sonare_mixer_configure_master_meter(mixer, &meter) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last_message() ==
        "config.struct_size must be set by sonare_mixer_master_meter_config_init");
  sonare_mixer_destroy(mixer);
}
#endif

#if defined(SONARE_WITH_MASTERING)
TEST_CASE("mastering configs keep the excess refusal NotSupported", "[struct_extent][mastering]") {
  std::vector<float> samples(4800, 0.0f);
  for (size_t i = 0; i < samples.size(); ++i) samples[i] = (i % 100 == 0) ? 0.5f : 0.01f;

  SECTION("compressor") {
    ClipImages image(sizeof(SonareCompressorConfig) + 8, 1, 0);
    auto* config = reinterpret_cast<SonareCompressorConfig*>(image.bytes());
    sonare_compressor_config_init(config);
    config->struct_size = static_cast<uint32_t>(sizeof(SonareCompressorConfig) + 8);
    float* out = nullptr;
    size_t out_length = 0;
    REQUIRE(sonare_mastering_dynamics_compressor(samples.data(), samples.size(), kSampleRate,
                                                 config, &out, &out_length, nullptr) == SONARE_OK);
    sonare_free_floats(out);
    image.bytes()[sizeof(SonareCompressorConfig)] = 1;
    CHECK(sonare_mastering_dynamics_compressor(samples.data(), samples.size(), kSampleRate, config,
                                               &out, &out_length,
                                               nullptr) == SONARE_ERROR_NOT_SUPPORTED);
    CHECK(last_subject() == "config.struct_size");
  }

  SECTION("declick, whose field checks are rooted under config") {
    ClipImages image(sizeof(SonareDeclickConfig) + 8, 1, 0);
    auto* config = reinterpret_cast<SonareDeclickConfig*>(image.bytes());
    sonare_declick_config_init(config);
    config->struct_size = static_cast<uint32_t>(sizeof(SonareDeclickConfig) + 8);
    SonareDeclickResult result{};
    REQUIRE(sonare_mastering_repair_declick(samples.data(), samples.size(), kSampleRate, config,
                                            &result) == SONARE_OK);
    sonare_free_declick_result(&result);
    image.bytes()[sizeof(SonareDeclickConfig) + 7] = 1;
    CHECK(sonare_mastering_repair_declick(samples.data(), samples.size(), kSampleRate, config,
                                          &result) == SONARE_ERROR_NOT_SUPPORTED);
    CHECK(last_subject() == "config.struct_size");
    config->struct_size = 0;
    CHECK(sonare_mastering_repair_declick(samples.data(), samples.size(), kSampleRate, config,
                                          &result) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(last_message() == "config.struct_size must be set by sonare_declick_config_init");
  }
}
#endif
