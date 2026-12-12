/// @file v20_compat_core_doc_test.cpp
/// @brief Earlier document, transport, vocal-state and catalog behaviours that stay supported.

#include <sonare/sonare_c.h>
#include <sonare/sonare_c_vocal_edit.h>

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "mastering/api/insert_factory.h"
#include "mixing/api/scene.h"
#include "serialize/project_serializer.h"
#include "transport/tempo_map.h"
#include "transport/transport.h"
#include "util/constants.h"

namespace {

bool has_diagnostic(const sonare::serialize::DeserializeResult& result, const char* code) {
  return std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                     [code](const sonare::serialize::Diagnostic& d) { return d.code == code; });
}

}  // namespace

TEST_CASE("A scene strip keeps a surround sourceLayout through a round trip",
          "[v20_compat][scene]") {
  for (const char* layout : {"mono", "5.1", "7.1"}) {
    INFO(layout);
    const std::string json =
        std::string(R"({"version":2,"strips":[{"id":"a","sourceLayout":")") + layout + "\"}]}";
    const auto scene = sonare::mixing::api::scene_from_json(json);
    const std::string written = sonare::mixing::api::scene_to_json(scene);
    CHECK(written.find(std::string("\"sourceLayout\":\"") + layout + "\"") != std::string::npos);
  }
  const auto stereo = sonare::mixing::api::scene_to_json(
      sonare::mixing::api::scene_from_json(R"({"version":2,"strips":[{"id":"a"}]})"));
  CHECK(stereo.find("sourceLayout") == std::string::npos);
}

TEST_CASE("A scene whose routing closes a cycle loads", "[v20_compat][scene]") {
  const std::string json =
      R"({"version":2,"strips":[{"id":"a"},{"id":"b"}],)"
      R"("connections":[{"source":"a","destination":"b"},{"source":"b","destination":"a"}]})";
  CHECK_NOTHROW(sonare::mixing::api::scene_from_json(json));
}

TEST_CASE("A project position beyond 1e12 ppq loads with a warning", "[v20_compat][project]") {
  const auto result = sonare::serialize::project_from_json(
      R"({"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1}],)"
      R"("clips":[{"id":1,"trackId":1,"sourceId":1,"startPpq":2e12,"lengthPpq":3e12}]})");
  REQUIRE(result.ok());
  REQUIRE(result.project->clips().size() == 1);
  CHECK(result.project->clips()[0].start_ppq == 2e12);
  CHECK(has_diagnostic(result, "ppq_beyond_public_range"));
}

TEST_CASE("A MIDI event word outside the uint32 range is clamped with a warning",
          "[v20_compat][project]") {
  const auto result = sonare::serialize::project_from_json(
      R"({"version":7,"sources":[{"id":1,"kind":"midi","name":""}],)"
      R"("tracks":[{"id":1,"kind":"midi"}],)"
      R"("clips":[{"id":3,"trackId":1,"sourceId":1,"lengthPpq":1}],)"
      R"("midiContent":{"3":[{"ppq":0.0,"word0":-1.0,"word1":5000000000.0}]}})");
  CHECK(has_diagnostic(result, "midi_word_out_of_range"));
}

TEST_CASE("Transport::set_loop zeroes a loop whose end does not follow its start",
          "[v20_compat][transport]") {
  sonare::transport::TempoMap map;
  map.prepare(48000.0);
  sonare::transport::Transport transport;
  transport.prepare(48000.0, &map);
  transport.set_loop(8.0, 4.0, false);
  const auto state = transport.snapshot();
  CHECK_FALSE(state.looping);
  CHECK(state.loop_start_ppq == 0.0);
  CHECK(state.loop_end_ppq == 0.0);
}

#if defined(SONARE_WITH_PITCH_EDITOR)
TEST_CASE("Restoring a vocal state against other audio reports an invalid state",
          "[v20_compat][vocal_c_api]") {
  constexpr int kSampleRate = 16000;
  constexpr int kFrames = 1600;
  std::vector<float> samples(kFrames);
  for (int i = 0; i < kFrames; ++i) {
    samples[static_cast<size_t>(i)] = static_cast<float>(
        0.2 * std::sin(sonare::constants::kTwoPiD * sonare::constants::kA4Hz * i / kSampleRate));
  }
  std::array<float, 10> f0;
  f0.fill(sonare::constants::kA4Hz);
  std::array<uint8_t, 10> voiced;
  voiced.fill(1);
  SonareVocalAnalysis analysis;
  sonare_vocal_analysis_init(&analysis);
  analysis.samples_per_frame = 160.0;
  analysis.frame_length_samples = 320;
  analysis.f0_hz = f0.data();
  analysis.voiced = voiced.data();
  analysis.frame_count = f0.size();
  SonareVocalCreateOptions options;
  sonare_vocal_create_options_init(&options);
  options.analysis = &analysis;
  SonareVocalSession* session = nullptr;
  REQUIRE(sonare_vocal_session_create(samples.data(), samples.size(), 1, kSampleRate, &options,
                                      &session) == SONARE_OK);
  SonareVocalStateBytes state;
  sonare_vocal_state_bytes_init(&state);
  REQUIRE(sonare_vocal_session_export_state(session, &state) == SONARE_OK);

  samples[0] += 0.5f;
  SonareVocalSession* restored = nullptr;
  CHECK(sonare_vocal_session_restore(samples.data(), kFrames, 1, kSampleRate, state.data,
                                     state.size, nullptr, &restored) == SONARE_ERROR_INVALID_STATE);
  CHECK(restored == nullptr);
  sonare_free_vocal_state_bytes(&state);
  sonare_vocal_session_destroy(session);
}
#endif

TEST_CASE("The realtime dereverb insert lists wpeEnabled", "[v20_compat][mastering]") {
  const std::string info =
      sonare::mastering::api::insert_param_info_json("repair.dereverbClassical");
  CHECK(info.find("\"name\":\"wpeEnabled\"") != std::string::npos);
}
