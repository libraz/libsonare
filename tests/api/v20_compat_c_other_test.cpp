/// @file v20_compat_c_other_test.cpp
/// @brief Effects, assist, project edit and insert parameter entries keep their v2.0.0 behaviour.

#include <sonare/sonare_c.h>

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include "mixing/api/scene.h"
#include "util/constants.h"

namespace {

using sonare::constants::kTwoPi;

/// Owns a project handle for the duration of a scope.
struct Project {
  SonareProject* p = nullptr;
  Project() { REQUIRE(sonare_project_create(&p) == SONARE_OK); }
  ~Project() { sonare_project_destroy(p); }
  Project(const Project&) = delete;
  Project& operator=(const Project&) = delete;
};

std::string serialize(const SonareProject* project) {
  char* json = nullptr;
  size_t len = 0;
  REQUIRE(sonare_project_serialize(project, &json, &len) == SONARE_OK);
  std::string out(json, len);
  sonare_free_string(json);
  return out;
}

/// The code and message of every diagnostic the last call published.
std::vector<std::pair<std::string, std::string>> last_diagnostics() {
  std::vector<std::pair<std::string, std::string>> out;
  for (size_t i = 0; i < sonare_last_diagnostic_count(); ++i) {
    SonareDiagnostic diagnostic;
    sonare_diagnostic_init(&diagnostic);
    REQUIRE(sonare_last_diagnostic(i, &diagnostic) == SONARE_OK);
    out.emplace_back(diagnostic.code, diagnostic.message);
  }
  return out;
}

sonare::mixing::api::Scene scene_with_insert(const char* processor, const char* params_json) {
  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip lead;
  lead.id = "lead";
  sonare::mixing::api::Insert insert;
  insert.slot = sonare::mixing::api::InsertSlot::PreFader;
  insert.processor_name = processor;
  insert.params_json = params_json;
  lead.inserts.push_back(insert);
  scene.strips.push_back(lead);
  scene.buses.push_back({"master", "master"});
  return scene;
}

sonare::mixing::api::Scene cyclic_scene() {
  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip lead;
  lead.id = "lead";
  scene.strips.push_back(lead);
  scene.buses.push_back({"master", "master"});
  scene.buses.push_back({"sub", "submix"});
  scene.buses.push_back({"sub2", "submix"});
  scene.connections.push_back({"sub", "sub2"});
  scene.connections.push_back({"sub2", "sub"});
  return scene;
}

}  // namespace

TEST_CASE("phase_vocoder sizes its output from the float quotient",
          "[v20_compat][c_api][phase_vocoder]") {
  // 1001 / 0.7f is 1430.00002 exactly; the float division rounds it to 1430.
  std::vector<float> samples(1001);
  for (size_t i = 0; i < samples.size(); ++i) {
    samples[i] =
        0.2f * std::sin(static_cast<float>(kTwoPi) * 440.0f * static_cast<float>(i) / 22050.0f);
  }
  float* out = nullptr;
  size_t out_length = 0;
  REQUIRE(sonare_phase_vocoder(samples.data(), samples.size(), 22050, 0.7f, 256, 64, &out,
                               &out_length) == SONARE_OK);
  CHECK(out_length == 1430);
  sonare_free_floats(out);
}

TEST_CASE("an assist request ignores keys it does not read", "[v20_compat][c_api][assist]") {
  Project project;
  uint32_t track = 0;
  uint32_t clip = 0;
  REQUIRE(sonare_project_add_midi_clip(project.p, 0.0, 4.0, &track, &clip) == SONARE_OK);
  const std::string request =
      "{\"sead\": 1, \"scope\": {\"start_ppq\": 0}, \"budget\": "
      "{\"maxTime\": 5}, \"params\": {\"target_clip_id\": " +
      std::to_string(clip) + ", \"lowNote\": 60}}";
  char* preview = nullptr;
  CHECK(sonare_project_assist_preview_json(project.p, request.c_str(), &preview) == SONARE_OK);
  sonare_free_string(preview);
}

TEST_CASE("a project stores a mixer scene whose routing closes a cycle",
          "[v20_compat][c_api][project][mixing]") {
  Project project;
  const std::string cyclic = sonare::mixing::api::scene_to_json(cyclic_scene());
  REQUIRE(sonare_project_set_mixer_scene_json(project.p, cyclic.c_str()) == SONARE_OK);
  const std::string stored = serialize(project.p);
  CHECK(stored.find("sub2") != std::string::npos);
}

TEST_CASE("a mixer built from a cyclic scene fails to compile as an invalid state",
          "[v20_compat][c_api][mixing]") {
  const std::string cyclic = sonare::mixing::api::scene_to_json(cyclic_scene());
  SonareMixer* mixer = sonare_mixer_from_scene_json(cyclic.c_str(), 48000, 64);
  CHECK(mixer == nullptr);
  CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_STATE);
  sonare_mixer_destroy(mixer);
}

TEST_CASE("a polyphonic note edit render would refuse is stored, and render refuses it",
          "[v20_compat][c_api][polyphony]") {
  constexpr int kRate = 44100;
  std::vector<float> samples(22050, 0.0f);
  for (int h = 1; h <= 10; ++h) {
    for (size_t i = 0; i < samples.size(); ++i) {
      samples[i] += 0.25f / static_cast<float>(h) *
                    std::sin(static_cast<float>(kTwoPi) * 329.6276f * static_cast<float>(h) *
                             static_cast<float>(i) / static_cast<float>(kRate));
    }
  }
  SonarePolyphonicAnalysis* analysis = nullptr;
  REQUIRE(sonare_polyphonic_analyze(samples.data(), samples.size(), kRate, nullptr, &analysis) ==
          SONARE_OK);
  size_t count = 0;
  REQUIRE(sonare_polyphonic_note_count(analysis, &count) == SONARE_OK);
  REQUIRE(count >= 1);

  SonareNoteEdit edit;
  sonare_note_edit_init(&edit);
  edit.gain_db = std::numeric_limits<float>::quiet_NaN();
  CHECK(sonare_polyphonic_set_note_edit(analysis, 0, &edit, nullptr, 0) == SONARE_OK);
  float* out = nullptr;
  size_t length = 0;
  CHECK(sonare_polyphonic_render(analysis, nullptr, &out, &length) != SONARE_OK);
  CHECK(out == nullptr);
  sonare_polyphonic_analysis_destroy(analysis);
}

TEST_CASE("a project document loads a synth patch the bounce would refuse, with a warning",
          "[v20_compat][c_api][project]") {
  const std::string doc =
      R"({"version":7,"instruments":[{"destinationId":3,"kind":"synth","synth":)"
      R"({"preset":"nope","fields":{},"engineParams":{},"modRoutings":[],"useGmPrograms":false}}]})";
  SonareProject* project = nullptr;
  char* diag = nullptr;
  CHECK(sonare_project_deserialize(doc.data(), doc.size(), &project, &diag) == SONARE_OK);
  const std::string diagnostics = diag != nullptr ? diag : "";
  CHECK(diagnostics.find("invalid_synth_patch: instruments[0].synth") != std::string::npos);
  sonare_free_string(diag);
  sonare_project_destroy(project);
}

TEST_CASE("add_clip stores a clip whose source kind its track does not hold",
          "[v20_compat][c_api][project]") {
  Project project;
  SonareProjectTrackDesc track_desc{};
  track_desc.kind = SONARE_TRACK_AUDIO;
  uint32_t audio_track = 0;
  REQUIRE(sonare_project_add_track(project.p, &track_desc, &audio_track) == SONARE_OK);
  SonareProjectClipDesc desc{};
  desc.track_id = audio_track;
  desc.is_midi = 1;
  desc.length_ppq = 1.0;
  desc.gain = 1.0f;
  uint32_t clip = 0;
  CHECK(sonare_project_add_clip(project.p, &desc, &clip) == SONARE_OK);
  CHECK(clip != 0);
  CHECK(sonare_project_remove_clip(project.p, clip) == SONARE_OK);
}

TEST_CASE("an insert given both spellings of one setting reads the preferred one and warns",
          "[v20_compat][c_api][mastering][project]") {
  const auto expect_warning = [](const std::string& message) {
    const auto diagnostics = last_diagnostics();
    REQUIRE(diagnostics.size() == 1);
    CHECK(diagnostics[0].first == "mastering.insert_param_ignored");
    CHECK(diagnostics[0].second == message);
  };

  SECTION("a mixer scene set on a project") {
    Project project;
    const std::string scene = sonare::mixing::api::scene_to_json(
        scene_with_insert("effects.reverb.plate", R"({"decaySec":2,"decay":0.5})"));
    REQUIRE(sonare_project_set_mixer_scene_json(project.p, scene.c_str()) == SONARE_OK);
    expect_warning(
        "strips[0].inserts[0].params.decay is ignored because "
        "strips[0].inserts[0].params.decaySec is given");
  }

  SECTION("a project document carrying that scene") {
    Project source;
    const std::string scene = sonare::mixing::api::scene_to_json(
        scene_with_insert("effects.reverb.velvet", R"({"decaySec":2,"reverbTimeSec":1})"));
    REQUIRE(sonare_project_set_mixer_scene_json(source.p, scene.c_str()) == SONARE_OK);
    const std::string doc = serialize(source.p);
    SonareProject* loaded = nullptr;
    char* diag = nullptr;
    REQUIRE(sonare_project_deserialize(doc.data(), doc.size(), &loaded, &diag) == SONARE_OK);
    const std::string message =
        "scene.strips[0].inserts[0].params.reverbTimeSec is ignored because "
        "scene.strips[0].inserts[0].params.decaySec is given";
    REQUIRE(diag != nullptr);
    CHECK(std::string(diag).find("insert_param_ignored: " + message) != std::string::npos);
    expect_warning(message);
    sonare_free_string(diag);
    sonare_project_destroy(loaded);
  }

  SECTION("a part rig chain") {
    Project project;
    REQUIRE(
        sonare_project_set_part_rig(
            project.p, 5, 2, SONARE_PART_RIG_CHAIN,
            R"([{"processor":"saturation.softClipper","params":{}},)"
            R"({"processor":"effects.reverb.fdn","params":{"damping":0.3,"hfDamping":0.7}}])") ==
        SONARE_OK);
    expect_warning(
        "inserts[1].params.hfDamping is ignored because inserts[1].params.damping is given");
  }
}
