/// @file insert_automation_c_api_test.cpp
/// @brief Tests for the C-API that schedules sample-accurate insert-parameter
///        automation on a scene-loaded mixer's channel strips.

#if defined(SONARE_WITH_MIXING) && defined(SONARE_WITH_GRAPH)

#include <sonare/sonare_c.h>

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <utility>
#include <vector>

#include "mixing/api/scene.h"

namespace {

// A scene with a single strip carrying a pre-fader compressor insert. The
// compressor's threshold defaults high (-3 dB) so the baseline pass barely
// compresses; lowering threshold_db (param 0) via automation forces heavy gain
// reduction, which is easy to observe at the master output.
std::string make_compressor_scene() {
  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip strip;
  strip.id = "comp";
  sonare::mixing::api::Insert insert;
  insert.slot = sonare::mixing::api::InsertSlot::PreFader;
  insert.processor_name = "dynamics.compressor";
  // High threshold, high ratio, fast attack/release for a prompt, observable
  // gain change when the threshold is automated down.
  insert.params_json = "{\"thresholdDb\":-3.0,\"ratio\":8.0,\"attackMs\":1.0,\"releaseMs\":20.0}";
  strip.inserts.push_back(insert);
  scene.strips.push_back(strip);
  scene.buses.push_back({"master", "master"});
  scene.connections.push_back({"comp", "master"});
  return sonare::mixing::api::scene_to_json(scene);
}

std::string make_repeated_insert_scene(const std::string& processor_name, int count) {
  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip strip;
  strip.id = "inserts";
  for (int index = 0; index < count; ++index) {
    sonare::mixing::api::Insert insert;
    insert.slot = sonare::mixing::api::InsertSlot::PreFader;
    insert.processor_name = processor_name;
    insert.params_json = "{}";
    strip.inserts.push_back(std::move(insert));
  }
  scene.strips.push_back(std::move(strip));
  scene.buses.push_back({"master", "master"});
  scene.connections.push_back({"inserts", "master"});
  return sonare::mixing::api::scene_to_json(scene);
}

// Total energy across both stereo channels of a processed block.
double block_energy(const std::vector<float>& left, const std::vector<float>& right) {
  double sum = 0.0;
  for (size_t i = 0; i < left.size(); ++i) {
    sum += static_cast<double>(left[i]) * left[i] + static_cast<double>(right[i]) * right[i];
  }
  return sum;
}

// Processes `blocks` blocks of a constant loud tone through the mixer and
// returns the summed master-output energy.
double run_mixer_energy(SonareMixer* mixer, int block, int blocks) {
  std::vector<float> in_l(static_cast<size_t>(block), 0.8f);
  std::vector<float> in_r(static_cast<size_t>(block), 0.8f);
  double energy = 0.0;
  for (int b = 0; b < blocks; ++b) {
    const float* il[] = {in_l.data()};
    const float* ir[] = {in_r.data()};
    std::vector<float> out_l(static_cast<size_t>(block), 0.0f);
    std::vector<float> out_r(static_cast<size_t>(block), 0.0f);
    REQUIRE(sonare_mixer_process_stereo(mixer, il, ir, 1, out_l.data(), out_r.data(),
                                        static_cast<size_t>(block)) == SONARE_OK);
    energy += block_energy(out_l, out_r);
  }
  return energy;
}

}  // namespace

TEST_CASE("C-API schedules insert-parameter automation on a scene-loaded mixer",
          "[mixing][automation]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 256;
  constexpr int kBlocks = 8;

  const std::string scene_json = make_compressor_scene();

  // Baseline: no automation. The compressor barely engages at -3 dB threshold,
  // so a loud tone passes through with high energy.
  SonareMixer* baseline = sonare_mixer_from_scene_json(scene_json.c_str(), kSr, kBlock);
  REQUIRE(baseline != nullptr);
  REQUIRE(sonare_mixer_strip_count(baseline) > 0);
  const double baseline_energy = run_mixer_energy(baseline, kBlock, kBlocks);
  sonare_mixer_destroy(baseline);

  // Automated: drop the compressor threshold (param 0) to -48 dB at sample 0,
  // forcing heavy gain reduction and substantially lower output energy.
  SonareMixer* automated = sonare_mixer_from_scene_json(scene_json.c_str(), kSr, kBlock);
  REQUIRE(automated != nullptr);

  SonareStrip* strip = sonare_mixer_strip_by_id(automated, "comp");
  REQUIRE(strip != nullptr);
  REQUIRE(sonare_mixer_strip_at(automated, 0) == strip);

  REQUIRE(sonare_strip_schedule_insert_automation(strip, /*insert_index=*/0, /*param_id=*/0,
                                                  /*sample_pos=*/0, /*value=*/-48.0f,
                                                  /*curve=*/0) == SONARE_OK);
  REQUIRE(sonare_mixer_compile(automated) == SONARE_OK);
  const double automated_energy = run_mixer_energy(automated, kBlock, kBlocks);
  sonare_mixer_destroy(automated);

  // The automation must take effect: heavy compression yields clearly lower
  // master energy than the un-automated baseline.
  REQUIRE(baseline_energy > 0.0);
  REQUIRE(automated_energy < 0.5 * baseline_energy);
}

TEST_CASE("C-API insert-automation handles bad arguments", "[mixing][automation]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 256;

  const std::string scene_json = make_compressor_scene();
  SonareMixer* mixer = sonare_mixer_from_scene_json(scene_json.c_str(), kSr, kBlock);
  REQUIRE(mixer != nullptr);

  const size_t count = sonare_mixer_strip_count(mixer);
  REQUIRE(count == 1);

  // Lookups that must fail.
  REQUIRE(sonare_mixer_strip_by_id(mixer, "nonexistent") == nullptr);
  REQUIRE(sonare_mixer_strip_at(mixer, count) == nullptr);

  SonareStrip* strip = sonare_mixer_strip_at(mixer, 0);
  REQUIRE(strip != nullptr);

  // NULL strip handle.
  REQUIRE(sonare_strip_schedule_insert_automation(nullptr, 0, 0, 0, 0.0f, 0) ==
          SONARE_ERROR_INVALID_PARAMETER);
  // Out-of-range insert index (only one insert on this strip).
  REQUIRE(sonare_strip_schedule_insert_automation(strip, /*insert_index=*/5, 0, 0, -24.0f, 0) ==
          SONARE_ERROR_INVALID_PARAMETER);
  // Unknown curve value.
  REQUIRE(sonare_strip_schedule_insert_automation(strip, 0, 0, 0, -24.0f, /*curve=*/99) ==
          SONARE_ERROR_INVALID_PARAMETER);
  // Unknown and outlandish ids are invalid rather than accepted silent no-ops.
  REQUIRE(sonare_strip_schedule_insert_automation(strip, 0, 12u, 0, -24.0f, /*curve=*/0) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_strip_schedule_insert_automation(strip, 0, 1000000u, 0, -24.0f, /*curve=*/0) ==
          SONARE_ERROR_INVALID_PARAMETER);
  // Valid linear, exponential, hold, and s-curve curves all succeed.
  REQUIRE(sonare_strip_schedule_insert_automation(strip, 0, 0, 0, -24.0f, /*curve=*/0) ==
          SONARE_OK);
  REQUIRE(sonare_strip_schedule_insert_automation(strip, 0, 0, 128, -24.0f, /*curve=*/1) ==
          SONARE_OK);
  REQUIRE(sonare_strip_schedule_insert_automation(strip, 0, 0, 256, -24.0f, /*curve=*/2) ==
          SONARE_OK);
  REQUIRE(sonare_strip_schedule_insert_automation(strip, 0, 0, 384, -24.0f, /*curve=*/3) ==
          SONARE_OK);

  sonare_mixer_destroy(mixer);
}

TEST_CASE("C-API insert-automation distinguishes non-RT parameters and full lanes",
          "[mixing][automation]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 256;

  const std::string haas_json = make_repeated_insert_scene("stereo.haasEnhancer", 1);
  SonareMixer* haas = sonare_mixer_from_scene_json(haas_json.c_str(), kSr, kBlock);
  REQUIRE(haas != nullptr);
  SonareStrip* haas_strip = sonare_mixer_strip_by_id(haas, "inserts");
  REQUIRE(haas_strip != nullptr);
  // HaasEnhancer delayMs (id 0) reallocates its delay line and is known,
  // but deliberately unavailable to audio-thread automation.
  REQUIRE(sonare_strip_schedule_insert_automation(haas_strip, 0, 0, 0, 10.0f, 0) ==
          SONARE_ERROR_NOT_SUPPORTED);
  CHECK(std::string(sonare_last_error_message()) ==
        "param_id names a parameter that is not realtime-safe");
  sonare_mixer_destroy(haas);

  const std::string compressors_json = make_repeated_insert_scene("dynamics.compressor", 6);
  SonareMixer* compressors = sonare_mixer_from_scene_json(compressors_json.c_str(), kSr, kBlock);
  REQUIRE(compressors != nullptr);
  SonareStrip* compressor_strip = sonare_mixer_strip_by_id(compressors, "inserts");
  REQUIRE(compressor_strip != nullptr);

  size_t scheduled = 0;
  for (unsigned int insert = 0; insert < 6 && scheduled < 64; ++insert) {
    for (unsigned int param = 0; param < 11 && scheduled < 64; ++param) {
      REQUIRE(sonare_strip_schedule_insert_automation(compressor_strip, insert, param, 0, 0.5f,
                                                      0) == SONARE_OK);
      ++scheduled;
    }
  }
  REQUIRE(scheduled == 64);
  // The 65th distinct target is valid and RT-safe, so only lane capacity can
  // reject it; the C ABI must preserve that as OutOfMemory.
  REQUIRE(sonare_strip_schedule_insert_automation(compressor_strip, 5, 9, 0, 0.5f, 0) ==
          SONARE_ERROR_OUT_OF_MEMORY);
  sonare_mixer_destroy(compressors);
}

// Same split as the fader/pan/width/send paths: an out-of-order time is a bad
// argument, only a full event ring is capacity exhaustion.
TEST_CASE("C-API insert-automation separates out-of-order time from a full lane",
          "[mixing][automation]") {
  const std::string scene_json = make_compressor_scene();
  SonareMixer* mixer = sonare_mixer_from_scene_json(scene_json.c_str(), 48000, 256);
  REQUIRE(mixer != nullptr);
  SonareStrip* strip = sonare_mixer_strip_at(mixer, 0);
  REQUIRE(strip != nullptr);

  REQUIRE(sonare_strip_schedule_insert_automation(strip, 0, 0, 100, -24.0f, 0) == SONARE_OK);
  REQUIRE(sonare_strip_schedule_insert_automation(strip, 0, 0, 50, -24.0f, 0) ==
          SONARE_ERROR_INVALID_PARAMETER);
  // The rejected push left the lane usable at a later time.
  REQUIRE(sonare_strip_schedule_insert_automation(strip, 0, 0, 101, -24.0f, 0) == SONARE_OK);

  SonareError last = SONARE_OK;
  for (int64_t pos = 102; pos < 102 + 4096 && last == SONARE_OK; ++pos) {
    last = sonare_strip_schedule_insert_automation(strip, 0, 0, pos, -24.0f, 0);
  }
  REQUIRE(last == SONARE_ERROR_OUT_OF_MEMORY);
  sonare_mixer_destroy(mixer);
}

TEST_CASE("C-API automation event lane capacity refusals include diagnostics",
          "[mixing][automation][capi][refusal]") {
  SonareMixer* mixer = nullptr;
  REQUIRE(sonare_mixer_create(48000, 64, &mixer) == SONARE_OK);
  REQUIRE(mixer != nullptr);
  SonareStrip* strip = sonare_mixer_add_strip(mixer, "source", nullptr);
  REQUIRE(strip != nullptr);
  size_t send_index = 0;
  REQUIRE(sonare_strip_add_send(strip, "send", "aux", 0.0f, SONARE_SEND_TIMING_POST_FADER,
                                &send_index) == SONARE_OK);

  const auto require_full = [](auto schedule, const char* expected_message) {
    SonareError error = SONARE_OK;
    for (int64_t sample_pos = 0; sample_pos < 10000 && error == SONARE_OK; ++sample_pos) {
      error = schedule(sample_pos);
    }
    REQUIRE(error == SONARE_ERROR_OUT_OF_MEMORY);
    CHECK(sonare_last_error_code() == SONARE_ERROR_OUT_OF_MEMORY);
    CHECK(std::string(sonare_last_error_message()) == expected_message);
  };

  require_full(
      [&](int64_t pos) { return sonare_strip_schedule_fader_automation(strip, pos, -6.0f, 0); },
      "the automation event lane is full");
  require_full(
      [&](int64_t pos) { return sonare_strip_schedule_pan_automation(strip, pos, 0.5f, 0); },
      "the automation event lane is full");
  require_full(
      [&](int64_t pos) { return sonare_strip_schedule_width_automation(strip, pos, 1.5f, 0); },
      "the automation event lane is full");
  require_full(
      [&](int64_t pos) {
        return sonare_strip_schedule_send_automation(strip, send_index, pos, -6.0f, 0);
      },
      "the automation event lane is full");

  sonare_mixer_destroy(mixer);
}

TEST_CASE("Mixer and strip entries name the refused argument", "[mixing][capi][refusal]") {
  const auto last = [] { return std::string(sonare_last_error_message()); };

  SonareMixer* created = reinterpret_cast<SonareMixer*>(&created);
  CHECK(sonare_mixer_create(0, 64, &created) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(created == nullptr);
  CHECK(last() == "sample_rate must be an integer in [8000, 384000]");
  CHECK(sonare_mixer_create(48000, -1, &created) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last() == "max_block_size must be an integer in [1, 1048576]");
  CHECK(sonare_mixer_create(48000, 64, nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last() == "out must not be NULL");
  // A bad scalar before a NULL out names the scalar: header order.
  CHECK(sonare_mixer_create(0, 64, nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last() == "sample_rate must be an integer in [8000, 384000]");

  const std::string scene_json = make_compressor_scene();
  SonareMixer* mixer = sonare_mixer_from_scene_json(scene_json.c_str(), 48000, 256);
  REQUIRE(mixer != nullptr);
  SonareStrip* strip = sonare_mixer_strip_at(mixer, 0);
  REQUIRE(strip != nullptr);

  CHECK(sonare_mixer_add_strip(mixer, "comp", nullptr) == nullptr);
  CHECK(last() == "id must not be the id of a strip already in this mixer");
  SonareMixerAddStripOptions bad_options;
  sonare_mixer_add_strip_options_init(&bad_options);
  bad_options.true_peak_oversample = 3;
  CHECK(sonare_mixer_add_strip(mixer, "other", &bad_options) == nullptr);
  CHECK(last() == "options.true_peak_oversample must be one of 4, 8");

  CHECK(sonare_strip_set_fader_db(nullptr, 0.0f) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last() == "strip must not be NULL");
  CHECK(sonare_strip_set_send_db(strip, 0, 0.0f) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last() == "index must be the index of a send in this strip, which has none");

  SonareMixMeterSnapshot snapshot{};
  CHECK(sonare_strip_meter(strip, 5, &snapshot) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last() == "tap must be an integer in [0, 1]");
  CHECK(sonare_strip_meter(strip, 5, nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last() == "tap must be an integer in [0, 1]");

  CHECK(sonare_strip_schedule_insert_automation(strip, 5, 0, 0, -24.0f, 0) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last() == "insert_index must be an integer in [0, 0]");
  CHECK(sonare_strip_schedule_insert_automation(strip, 0, 1000000u, 0, -24.0f, 0) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last() == "param_id must be an integer in [0, 65535]");
  CHECK(sonare_strip_schedule_insert_automation(strip, 0, 12u, 0, -24.0f, 0) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last() == "param_id must be the id of a parameter in this insert");
  CHECK(sonare_strip_schedule_insert_automation(strip, 0, 0, 0, -24.0f, 99) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last() == "curve must be an integer in [0, 3]");
  REQUIRE(sonare_strip_schedule_insert_automation(strip, 0, 0, 100, -24.0f, 0) == SONARE_OK);
  CHECK(sonare_strip_schedule_insert_automation(strip, 0, 0, 50, -24.0f, 0) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last() == "sample_pos must not be earlier than the last event scheduled for this target");

  CHECK(sonare_strip_schedule_width_automation(strip, 0, 3.0f, 0) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last() == "width must be finite and in [0, 2]");
  CHECK(sonare_strip_schedule_pan_automation(strip, 0, 2.0f, 0) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last() == "pan must be finite and in [-1, 1]");
  CHECK(sonare_strip_schedule_send_automation(strip, 0, 0, 0.0f, 0) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(last() == "send_index must be the index of a send in this strip, which has none");

  sonare_mixer_destroy(mixer);
}

#endif  // SONARE_WITH_MIXING && SONARE_WITH_GRAPH
