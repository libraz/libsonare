/// @file struct_extent_project_test.cpp
/// @brief Project, vocal and note entries read growable structs at every released size.

#include <sonare/sonare_c.h>
#include <sonare/sonare_c_vocal_edit.h>
#include <sonare/sonare_c_vocal_project.h>

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "util/constants.h"

namespace {

constexpr size_t kMaxStructSize = 4096;
constexpr unsigned char kSentinel = 0xA5;

std::string last_message() { return sonare_last_error_message(); }
std::string last_subject() {
  const char* subject = sonare_last_refusal_subject(0);
  return subject == nullptr ? std::string() : std::string(subject);
}

std::string excess_predicate(size_t size) {
  return "must leave bytes past " + std::to_string(size) + " zero: this library does not read them";
}

/// Caller memory for one struct of any accepted size, aligned for every member.
struct Region {
  alignas(std::max_align_t) unsigned char bytes[kMaxStructSize + 64];

  template <typename T>
  T* as() {
    return reinterpret_cast<T*>(bytes);
  }
  void set_size(uint32_t n) { std::memcpy(bytes, &n, sizeof n); }
  uint32_t size() const {
    uint32_t n = 0;
    std::memcpy(&n, bytes, sizeof n);
    return n;
  }
};

/// Starts @p region as an initialized T with every byte past sizeof(T) zero.
template <typename T>
std::unique_ptr<Region> initialized(void (*init)(T*)) {
  auto region = std::make_unique<Region>();
  std::memset(region->bytes, 0, sizeof region->bytes);
  init(region->as<T>());
  return region;
}

/// Runs @p call on a T at every boundary size of the caller-filled struct rule. Each T here
/// shipped at one size, so the first released size is sizeof(T).
template <typename T, typename Call>
void check_input_extent(void (*init)(T*), const std::string& subject, const std::string& init_name,
                        Call call) {
  constexpr size_t kS = sizeof(T);
  const std::string size_subject = subject + ".struct_size";
  const std::string refused = size_subject + " must be set by " + init_name;

  for (const uint32_t n :
       {0u, 1u, 2u, 3u, static_cast<uint32_t>(kS - 1), static_cast<uint32_t>(kMaxStructSize + 1)}) {
    INFO("struct_size " << n);
    std::unique_ptr<Region> region = initialized(init);
    region->set_size(n);
    CHECK(call(region->as<T>()) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(last_message() == refused);
    CHECK(last_subject() == size_subject);
  }

  for (const size_t n : {kS, kS + 1, kS + 7, kS + 8, kMaxStructSize}) {
    INFO("struct_size " << n);
    std::unique_ptr<Region> region = initialized(init);
    region->set_size(static_cast<uint32_t>(n));
    CHECK(call(region->as<T>()) == SONARE_OK);
  }

  for (const size_t at : {kS, kS + 7}) {
    INFO("nonzero excess byte at " << at);
    std::unique_ptr<Region> region = initialized(init);
    region->set_size(static_cast<uint32_t>(kS + 8));
    region->bytes[at] = 1;
    CHECK(call(region->as<T>()) == SONARE_ERROR_NOT_SUPPORTED);
    CHECK(last_message() == size_subject + " " + excess_predicate(kS));
    CHECK(last_subject() == size_subject);
  }
}

/// Applies @p init to a region of exactly sizeof(T) bytes followed by a sentinel.
template <typename T>
void check_init_stays_within(void (*init)(T*)) {
  Region region;
  std::memset(region.bytes, kSentinel, sizeof region.bytes);
  init(region.as<T>());
  CHECK(region.size() == sizeof(T));
  for (size_t i = sizeof(T); i < sizeof(T) + 32; ++i) {
    INFO("byte " << i);
    CHECK(region.bytes[i] == kSentinel);
  }
}

}  // namespace

TEST_CASE("project, vocal and note init functions write their first released size and stop",
          "[struct_extent]") {
  check_init_stays_within(sonare_project_bounce_options_init);
  check_init_stays_within(sonare_project_instrument_init);
  check_init_stays_within(sonare_project_tempo_options_init);
  check_init_stays_within(sonare_project_snap_to_grid_options_init);
  check_init_stays_within(sonare_take_align_config_init);
  check_init_stays_within(sonare_midi_route_config_init);
  check_init_stays_within(sonare_external_stem_import_request_init);
  check_init_stays_within(sonare_automation_lane_desc_init);
  check_init_stays_within(sonare_builtin_synth_config_init);
  check_init_stays_within(sonare_sf2_instrument_config_init);
  check_init_stays_within(sonare_transcribe_config_init);
  check_init_stays_within(sonare_polyphonic_config_init);
  check_init_stays_within(sonare_note_edit_init);
  check_init_stays_within(sonare_note_extractor_config_init);
  check_init_stays_within(sonare_note_render_config_init);
  check_init_stays_within(sonare_note_target_assign_config_init);
  check_init_stays_within(sonare_pitch_correction_config_init);
  check_init_stays_within(sonare_percussive_event_config_init);
  check_init_stays_within(sonare_percussive_render_config_init);
  check_init_stays_within(sonare_vocal_analysis_init);
  check_init_stays_within(sonare_vocal_create_options_init);
  check_init_stays_within(sonare_vocal_restore_options_init);
  check_init_stays_within(sonare_vocal_note_edit_init);
  check_init_stays_within(sonare_vocal_operation_init);
  check_init_stays_within(sonare_vocal_error_detail_init);
  check_init_stays_within(sonare_project_vocal_edit_apply_desc_init);
  check_init_stays_within(sonare_project_vocal_edit_apply_result_init);
  check_init_stays_within(sonare_project_vocal_edit_dependencies_result_init);
  check_init_stays_within(sonare_project_vocal_original_source_init);
  check_init_stays_within(sonare_project_vocal_rehydrate_result_init);
}

#if defined(SONARE_WITH_ARRANGEMENT)

TEST_CASE("midi routing reads its config at every accepted size", "[struct_extent]") {
  size_t count = 0;
  check_input_extent(sonare_midi_route_config_init, "config", "sonare_midi_route_config_init",
                     [&](const SonareMidiRouteConfig* config) {
                       return sonare_midi_route_events(nullptr, 0, config, nullptr, 0, &count,
                                                       nullptr, nullptr);
                     });
}

TEST_CASE("midi routing reads a NULL config as every default", "[struct_extent]") {
  const std::vector<SonareMidiEventPod> events = [] {
    std::vector<SonareMidiEventPod> pods(2);
    std::memset(static_cast<void*>(pods.data()), 0, pods.size() * sizeof(SonareMidiEventPod));
    pods[0].ppq = 0.0;
    pods[0].word0 = 0x20903C64u;
    pods[1].ppq = 1.0;
    pods[1].word0 = 0x20803C00u;
    return pods;
  }();
  std::vector<SonareMidiEventPod> by_default(events.size());
  std::vector<SonareMidiEventPod> extended(events.size());
  size_t default_count = 0;
  size_t extended_count = 0;
  REQUIRE(sonare_midi_route_events(events.data(), events.size(), nullptr, by_default.data(),
                                   by_default.size(), &default_count, nullptr,
                                   nullptr) == SONARE_OK);
  auto region = initialized(sonare_midi_route_config_init);
  region->set_size(static_cast<uint32_t>(sizeof(SonareMidiRouteConfig) + 8));
  REQUIRE(sonare_midi_route_events(
              events.data(), events.size(), region->as<SonareMidiRouteConfig>(), extended.data(),
              extended.size(), &extended_count, nullptr, nullptr) == SONARE_OK);
  REQUIRE(extended_count == default_count);
  for (size_t i = 0; i < default_count; ++i) {
    CHECK(extended[i].ppq == by_default[i].ppq);
    CHECK(extended[i].word0 == by_default[i].word0);
    CHECK(extended[i].word1 == by_default[i].word1);
  }
}

TEST_CASE("snap to grid reads its options at every accepted size", "[struct_extent]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  double snapped = 0.0;
  check_input_extent(sonare_project_snap_to_grid_options_init, "options",
                     "sonare_project_snap_to_grid_options_init",
                     [&](const SonareProjectSnapToGridOptions* options) {
                       return sonare_project_snap_to_grid(project, 1.25, 1.0, options, &snapped);
                     });
  sonare_project_destroy(project);
}

TEST_CASE("project bounce reads its metronome member under its own subject", "[struct_extent]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  SonareProjectBounceOptions options;
  sonare_project_bounce_options_init(&options);
  options.total_frames = 256;
  SonareEngineMetronomeConfig metronome;
  sonare_engine_metronome_config_init(&metronome);
  options.metronome = &metronome;
  float* out = nullptr;
  size_t frames = 0;
  int channels = 0;

  REQUIRE(sonare_project_bounce(project, &options, &out, &frames, &channels) == SONARE_OK);
  sonare_free_floats(out);
  out = nullptr;

  metronome.struct_size = 0;
  CHECK(sonare_project_bounce(project, &options, &out, &frames, &channels) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last_message() ==
        "options.metronome.struct_size must be set by sonare_engine_metronome_config_init");
  CHECK(out == nullptr);
  sonare_project_destroy(project);
}

TEST_CASE("project bounce reads its options at every accepted size", "[struct_extent]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  const auto init = [](SonareProjectBounceOptions* options) {
    sonare_project_bounce_options_init(options);
    options->total_frames = 256;
  };
  check_input_extent(+init, "options", "sonare_project_bounce_options_init",
                     [&](const SonareProjectBounceOptions* options) {
                       float* out = nullptr;
                       size_t frames = 0;
                       int channels = 0;
                       const SonareError err =
                           sonare_project_bounce(project, options, &out, &frames, &channels);
                       sonare_free_floats(out);
                       return err;
                     });
  sonare_project_destroy(project);
}

TEST_CASE("project bounce accepts an embedded instrument config only at its own sizeof",
          "[struct_extent]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  SonareBuiltinInstrumentBinding binding;
  std::memset(&binding, 0, sizeof binding);
  binding.destination_id = 1;
  sonare_builtin_synth_config_init(&binding.config);
  SonareProjectBounceOptions options;
  sonare_project_bounce_options_init(&options);
  options.total_frames = 256;
  options.builtin_instruments = &binding;
  options.builtin_instrument_count = 1;
  for (const uint32_t n : {static_cast<uint32_t>(sizeof(SonareBuiltinSynthConfig) - 8),
                           static_cast<uint32_t>(sizeof(SonareBuiltinSynthConfig) + 8)}) {
    INFO("config.struct_size " << n);
    binding.config.struct_size = n;
    float* out = nullptr;
    size_t frames = 0;
    int channels = 0;
    CHECK(sonare_project_bounce(project, &options, &out, &frames, &channels) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(last_subject() == "options.builtin_instruments[0].config.struct_size");
    CHECK(out == nullptr);
  }
  sonare_project_destroy(project);
}

TEST_CASE("project instrument reads its config members under their own subjects",
          "[struct_extent]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  SonareProjectTrackDesc track{};
  track.kind = SONARE_TRACK_MIDI;
  uint32_t track_id = 0;
  REQUIRE(sonare_project_add_track(project, &track, &track_id) == SONARE_OK);
  REQUIRE(sonare_project_set_track_midi_destination(project, track_id, 1) == SONARE_OK);

  SonareBuiltinSynthConfig builtin;
  sonare_builtin_synth_config_init(&builtin);
  auto region = initialized(sonare_project_instrument_init);
  auto* instrument = region->as<SonareProjectInstrument>();
  instrument->kind = SONARE_PROJECT_INSTRUMENT_BUILTIN;
  instrument->builtin = &builtin;
  region->set_size(static_cast<uint32_t>(sizeof(SonareProjectInstrument) + 8));
  CHECK(sonare_project_set_destination_instrument(project, 1, instrument) == SONARE_OK);

  builtin.struct_size = 0;
  CHECK(sonare_project_set_destination_instrument(project, 1, instrument) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last_message() ==
        "instrument.builtin.struct_size must be set by "
        "sonare_builtin_synth_config_init");

  builtin.struct_size = static_cast<uint32_t>(sizeof(SonareBuiltinSynthConfig));
  region->bytes[sizeof(SonareProjectInstrument)] = 1;
  CHECK(sonare_project_set_destination_instrument(project, 1, instrument) ==
        SONARE_ERROR_NOT_SUPPORTED);
  CHECK(last_subject() == "instrument.struct_size");
  sonare_project_destroy(project);
}

TEST_CASE("vocal edit dependencies write a caller-sized result within its struct_size",
          "[struct_extent]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  using Result = SonareProjectVocalEditDependenciesResult;
  constexpr size_t kS = sizeof(Result);

  SECTION("the first released size leaves the bytes after it untouched") {
    Region region;
    std::memset(region.bytes, kSentinel, sizeof region.bytes);
    region.set_size(static_cast<uint32_t>(kS));
    REQUIRE(sonare_project_get_vocal_edit_dependencies(project, region.as<Result>()) == SONARE_OK);
    CHECK(region.size() == kS);
    CHECK(region.as<Result>()->dependency_count == 0);
    for (size_t i = kS; i < kS + 32; ++i) CHECK(region.bytes[i] == kSentinel);
  }

  SECTION("a larger struct_size with a nonzero excess is accepted and its excess untouched") {
    Region region;
    std::memset(region.bytes, kSentinel, sizeof region.bytes);
    region.set_size(static_cast<uint32_t>(kS + 16));
    REQUIRE(sonare_project_get_vocal_edit_dependencies(project, region.as<Result>()) == SONARE_OK);
    CHECK(region.size() == kS + 16);
    CHECK(region.as<Result>()->dependencies == nullptr);
    for (size_t i = kS; i < kS + 16; ++i) CHECK(region.bytes[i] == kSentinel);
  }

  SECTION("a struct_size below the first release is refused with nothing written") {
    Region region;
    std::memset(region.bytes, kSentinel, sizeof region.bytes);
    region.set_size(static_cast<uint32_t>(kS - 1));
    REQUIRE(sonare_project_get_vocal_edit_dependencies(project, region.as<Result>()) ==
            SONARE_ERROR_INVALID_PARAMETER);
    CHECK(last_subject() == "result.struct_size");
    CHECK(region.size() == kS - 1);
    for (size_t i = sizeof(uint32_t); i < kS + 32; ++i) CHECK(region.bytes[i] == kSentinel);
  }
  sonare_project_destroy(project);
}

#endif  // SONARE_WITH_ARRANGEMENT

TEST_CASE("vocal last error detail leaves a short struct untouched", "[struct_extent]") {
  Region region;
  std::memset(region.bytes, kSentinel, sizeof region.bytes);
  region.set_size(static_cast<uint32_t>(sizeof(SonareVocalErrorDetail) - 1));
  sonare_vocal_last_error_detail(region.as<SonareVocalErrorDetail>());
  CHECK(region.size() == sizeof(SonareVocalErrorDetail) - 1);
  for (size_t i = sizeof(uint32_t); i < sizeof(SonareVocalErrorDetail) + 16; ++i) {
    CHECK(region.bytes[i] == kSentinel);
  }
}

#if defined(SONARE_WITH_ARRANGEMENT) && defined(SONARE_WITH_PITCH_EDITOR)

TEST_CASE("transcription reads its config at every accepted size", "[struct_extent]") {
  check_input_extent(sonare_transcribe_config_init, "config", "sonare_transcribe_config_init",
                     [](const SonareTranscribeConfig* config) {
                       return sonare_validate_transcribe_config(config);
                     });
  CHECK(sonare_validate_transcribe_config(nullptr) == SONARE_OK);
}

TEST_CASE("vocal rehydrate reads its originals at the caller's stride", "[struct_extent]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  using Original = SonareProjectVocalOriginalSource;
  constexpr size_t kS = sizeof(Original);
  constexpr size_t kStride = kS + 8;
  std::vector<float> mono(64, 0.0f);
  auto storage = std::make_unique<Region>();
  std::memset(storage->bytes, 0, sizeof storage->bytes);
  const auto element = [&](size_t i) {
    return reinterpret_cast<Original*>(storage->bytes + i * kStride);
  };
  for (size_t i = 0; i < 2; ++i) {
    Original value;
    sonare_project_vocal_original_source_init(&value);
    value.source_id = static_cast<uint32_t>(i + 1);
    value.mono = mono.data();
    value.sample_count = mono.size();
    value.sample_rate = 48000;
    value.struct_size = static_cast<uint32_t>(kStride);
    std::memcpy(element(i), &value, kS);
  }
  SonareProjectVocalRehydrateResult result;
  sonare_project_vocal_rehydrate_result_init(&result);
  const auto rehydrate = [&] {
    return sonare_project_rehydrate_vocal_edits(project, element(0), 2, nullptr, nullptr, &result);
  };

  SECTION("a nonzero excess on element 1 is read at element 0's stride") {
    storage->bytes[kStride + kS] = 1;
    CHECK(rehydrate() == SONARE_ERROR_NOT_SUPPORTED);
    CHECK(last_subject() == "originals[1].struct_size");
  }
  SECTION("element 1 must carry element 0's struct_size") {
    element(1)->struct_size = static_cast<uint32_t>(kS);
    CHECK(rehydrate() == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(last_subject() == "originals[1].struct_size");
  }
  SECTION("element 0 below the first release is refused by index") {
    element(0)->struct_size = static_cast<uint32_t>(kS - 1);
    CHECK(rehydrate() == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(last_subject() == "originals[0].struct_size");
  }
  SECTION("a nonzero count with NULL originals is refused") {
    CHECK(sonare_project_rehydrate_vocal_edits(project, nullptr, 1, nullptr, nullptr, &result) ==
          SONARE_ERROR_INVALID_PARAMETER);
  }
  sonare_free_project_vocal_rehydrate_result(&result);
  sonare_project_destroy(project);
}

TEST_CASE("vocal session creation reads its analysis member under its own subject",
          "[struct_extent]") {
  constexpr int kSampleRate = 16000;
  std::vector<float> samples(1600);
  for (size_t i = 0; i < samples.size(); ++i) {
    samples[i] = static_cast<float>(
        0.2 * std::sin(sonare::constants::kTwoPiD * sonare::constants::kA4Hz * i / kSampleRate));
  }
  SonareVocalAnalysis analysis;
  sonare_vocal_analysis_init(&analysis);
  analysis.struct_size = 0;
  SonareVocalCreateOptions options;
  sonare_vocal_create_options_init(&options);
  options.analysis = &analysis;
  SonareVocalSession* session = nullptr;
  CHECK(sonare_vocal_session_create(samples.data(), static_cast<int64_t>(samples.size()), 1,
                                    kSampleRate, &options,
                                    &session) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last_message() == "options.analysis.struct_size must be set by sonare_vocal_analysis_init");
  CHECK(session == nullptr);

  options.analysis = nullptr;
  auto region = initialized(sonare_vocal_create_options_init);
  std::memcpy(region->bytes, &options, sizeof options);
  region->set_size(static_cast<uint32_t>(sizeof(SonareVocalCreateOptions) + 8));
  REQUIRE(sonare_vocal_session_create(samples.data(), static_cast<int64_t>(samples.size()), 1,
                                      kSampleRate, region->as<SonareVocalCreateOptions>(),
                                      &session) == SONARE_OK);
  sonare_vocal_session_destroy(session);

  session = nullptr;
  region->bytes[sizeof(SonareVocalCreateOptions) + 7] = 1;
  CHECK(sonare_vocal_session_create(samples.data(), static_cast<int64_t>(samples.size()), 1,
                                    kSampleRate, region->as<SonareVocalCreateOptions>(),
                                    &session) == SONARE_ERROR_NOT_SUPPORTED);
  CHECK(last_subject() == "options.struct_size");
  SonareVocalErrorDetail detail;
  sonare_vocal_error_detail_init(&detail);
  sonare_vocal_last_error_detail(&detail);
  CHECK(detail.reason == SONARE_VOCAL_REASON_UNSUPPORTED);
  CHECK(std::string(detail.field) == "options.struct_size");
}

#endif  // SONARE_WITH_ARRANGEMENT && SONARE_WITH_PITCH_EDITOR
