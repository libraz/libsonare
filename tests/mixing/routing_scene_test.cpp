/// @file routing_scene_test.cpp
/// @brief Routed mixer scene topology tests.

#include "routing_test_helpers.h"
#include "support/c_diagnostics.h"

#if defined(SONARE_WITH_MIXING) && defined(SONARE_WITH_GRAPH)

#include <algorithm>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <catch2/matchers/catch_matchers_vector.hpp>

#include "mastering/api/insert_factory.h"
#include "mastering/eq/eq_band.h"
#include "mixing/api/presets.h"
#include "mixing/api/scene.h"
#include "mixing/meter.h"
#include "util/exception.h"
#include "util/json.h"

#if defined(SONARE_WITH_ARRANGEMENT)
#include "arrangement/retained_bytes.h"
#endif

// The vocalReverbSend preset routes through a plate reverb return strip, so
// this case additionally needs the FX suite.
#if defined(SONARE_WITH_FX)
TEST_CASE("Routed mixer scene round-trip preserves topology", "[mixing][routing]") {
  // from_scene_json(vocalReverbSend) -> to_scene_json must preserve buses,
  // strips, sends (with destination_bus_id), and connections, including the
  // bus -> return edge that makes the send audible.
  constexpr int kSr = 48000;
  constexpr int kBlock = 512;

  char* preset_json = nullptr;
  REQUIRE(sonare_mixing_scene_preset_json("vocalReverbSend", &preset_json) == SONARE_OK);
  REQUIRE(preset_json != nullptr);

  SonareMixer* mixer = sonare_mixer_from_scene_json(preset_json, kSr, kBlock);
  sonare_free_string(preset_json);
  REQUIRE(mixer != nullptr);

  char* round_trip = nullptr;
  REQUIRE(sonare_mixer_to_scene_json(mixer, &round_trip) == SONARE_OK);
  REQUIRE(round_trip != nullptr);
  const std::string scene(round_trip);
  sonare_free_string(round_trip);

  // Buses: master plus the vocal-verb aux.
  REQUIRE(scene.find("\"id\":\"master\"") != std::string::npos);
  REQUIRE(scene.find("\"role\":\"master\"") != std::string::npos);
  REQUIRE(scene.find("\"vocal-verb\"") != std::string::npos);

  // Strips: the vocal source and the reverb return.
  REQUIRE(scene.find("\"id\":\"vocal\"") != std::string::npos);
  REQUIRE(scene.find("\"id\":\"vocal-verb-return\"") != std::string::npos);

  // Send survives with its destination bus and timing.
  REQUIRE(scene.find("\"destinationBusId\":\"vocal-verb\"") != std::string::npos);
  REQUIRE(scene.find("\"timing\":\"postFader\"") != std::string::npos);

  // Connections survive, including the bus -> return edge that routes the send.
  // Key order follows the alphabetic ordering of util::json::Object (std::map),
  // so "destination" precedes "source" in the serialized JSON.
  REQUIRE(scene.find("\"destination\":\"vocal-verb-return\",\"source\":\"vocal-verb\"") !=
          std::string::npos);
  REQUIRE(scene.find("\"destination\":\"master\",\"source\":\"vocal-verb-return\"") !=
          std::string::npos);
  REQUIRE(scene.find("\"destination\":\"master\",\"source\":\"vocal\"") != std::string::npos);

  // Re-parsing the round-tripped JSON must rebuild a working mixer.
  SonareMixer* restored = sonare_mixer_from_scene_json(scene.c_str(), kSr, kBlock);
  REQUIRE(restored != nullptr);
  REQUIRE(sonare_mixer_compile(restored) == SONARE_OK);
  sonare_mixer_destroy(restored);

  sonare_mixer_destroy(mixer);
}
#endif  // SONARE_WITH_FX

TEST_CASE("Routed mixer applies scene bus inserts", "[mixing][routing]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 64;

  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip lead;
  lead.id = "lead";
  scene.strips.push_back(lead);
  sonare::mixing::api::Bus master("master", "master");
  master.inserts.push_back(
      {sonare::mixing::api::InsertSlot::PostFader, "saturation.hardClipper", "{\"ceiling\":0.25}"});
  scene.buses.push_back(master);
  scene.connections.push_back({"lead", "master"});

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  SonareMixer* mixer = sonare_mixer_from_scene_json(json.c_str(), kSr, kBlock);
  REQUIRE(mixer != nullptr);

  std::array<float, kBlock> input{};
  input.fill(1.0f);
  const float* in_l[] = {input.data()};
  const float* in_r[] = {input.data()};
  std::array<float, kBlock> out_l{};
  std::array<float, kBlock> out_r{};
  REQUIRE(sonare_mixer_process_stereo(mixer, in_l, in_r, 1, out_l.data(), out_r.data(), kBlock) ==
          SONARE_OK);

  REQUIRE_THAT(out_l[0], WithinAbs(0.25f, 0.001f));
  REQUIRE_THAT(out_r[0], WithinAbs(0.25f, 0.001f));
  sonare_mixer_destroy(mixer);
}

TEST_CASE("Removing a bus drops connections that referenced it", "[mixing][routing]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 64;

  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip lead;
  lead.id = "lead";
  scene.strips.push_back(lead);
  scene.buses.push_back({"master", "master"});
  scene.buses.push_back({"reverb", "aux"});
  scene.connections.push_back({"lead", "master"});
  scene.connections.push_back({"reverb", "master"});  // bus -> master edge

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  SonareMixer* mixer = sonare_mixer_from_scene_json(json.c_str(), kSr, kBlock);
  REQUIRE(mixer != nullptr);

  // Removing the bus must also drop the reverb->master edge; otherwise the next
  // compile would try to wire an edge from a node that no longer exists.
  REQUIRE(sonare_mixer_remove_bus(mixer, "reverb") == SONARE_OK);
  REQUIRE(sonare_mixer_compile(mixer) == SONARE_OK);

  std::array<float, kBlock> input{};
  input.fill(0.5f);
  const float* in_l[] = {input.data()};
  const float* in_r[] = {input.data()};
  std::array<float, kBlock> out_l{};
  std::array<float, kBlock> out_r{};
  REQUIRE(sonare_mixer_process_stereo(mixer, in_l, in_r, 1, out_l.data(), out_r.data(), kBlock) ==
          SONARE_OK);
  sonare_mixer_destroy(mixer);
}

TEST_CASE("Removing a bus drops strip sends that targeted it", "[mixing][routing]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 64;

  SonareMixer* mixer = nullptr;
  REQUIRE(sonare_mixer_create(kSr, kBlock, &mixer) == SONARE_OK);
  REQUIRE(mixer != nullptr);
  REQUIRE(sonare_mixer_add_bus(mixer, "reverb", "aux") == SONARE_OK);
  SonareStrip* lead = sonare_mixer_add_strip(mixer, "lead", nullptr);
  REQUIRE(lead != nullptr);
  size_t send_index = 999;
  REQUIRE(sonare_strip_add_send(lead, "lead-to-verb", "reverb", -6.0f,
                                SONARE_SEND_TIMING_POST_FADER, &send_index) == SONARE_OK);

  // Removing the reverb bus must also drop the strip send that fed it, instead of
  // leaving it dangling to be re-materialized as an implicit aux bus to master.
  REQUIRE(sonare_mixer_remove_bus(mixer, "reverb") == SONARE_OK);

  char* json = nullptr;
  REQUIRE(sonare_mixer_to_scene_json(mixer, &json) == SONARE_OK);
  REQUIRE(json != nullptr);
  const std::string scene_json(json);
  sonare_free_string(json);
  REQUIRE(scene_json.find("\"lead-to-verb\"") == std::string::npos);
  REQUIRE(scene_json.find("\"reverb\"") == std::string::npos);

  // The strip's send was removed, so index 0 is now out of range.
  REQUIRE(sonare_strip_set_send_db(lead, 0, -3.0f) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_mixer_compile(mixer) == SONARE_OK);
  sonare_mixer_destroy(mixer);
}

TEST_CASE("Removing a bus that keys inserts leaves a processable mixer", "[mixing][routing]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 128;
  const char* router = R"({"thresholdDb":-10,"rangeDb":18,"attackMs":0,"releaseMs":50})";
  enum class Keyed { None, StripInsert, BusInsert };
  const auto build = [&](Keyed keyed) {
    sonare::mixing::api::Scene scene;
    sonare::mixing::api::Bus master{"master", "master"};
    if (keyed == Keyed::BusInsert) {
      master.inserts.push_back({sonare::mixing::api::InsertSlot::PostFader,
                                "dynamics.sidechainRouter", router, "keybus"});
    }
    scene.buses.push_back(master);
    scene.buses.push_back({"keybus", "aux"});
    sonare::mixing::api::Strip host;
    host.id = "host";
    sonare::mixing::api::Strip bed;
    bed.id = "bed";
    if (keyed == Keyed::StripInsert) {
      bed.inserts.push_back({sonare::mixing::api::InsertSlot::PostFader, "dynamics.sidechainRouter",
                             router, "keybus"});
    }
    scene.strips = {host, bed};
    scene.connections.push_back({"host", "keybus"});
    scene.connections.push_back({"bed", "master"});
    const std::string json = sonare::mixing::api::scene_to_json(scene);
    SonareMixer* mixer = sonare_mixer_from_scene_json(json.c_str(), kSr, kBlock);
    REQUIRE(mixer != nullptr);
    return mixer;
  };
  std::vector<float> in(kBlock, 0.1f);
  const float* inputs[] = {in.data(), in.data()};
  std::vector<float> out_l(kBlock);
  std::vector<float> out_r(kBlock);
  const auto process = [&](SonareMixer* mixer) {
    return sonare_mixer_process_stereo(mixer, inputs, inputs, 2, out_l.data(), out_r.data(),
                                       kBlock);
  };
  const auto exported = [](SonareMixer* mixer) {
    char* json = nullptr;
    REQUIRE(sonare_mixer_to_scene_json(mixer, &json) == SONARE_OK);
    const std::string text(json);
    sonare_free_string(json);
    return text;
  };

  for (const Keyed keyed : {Keyed::None, Keyed::StripInsert, Keyed::BusInsert}) {
    INFO("keyed " << static_cast<int>(keyed));
    SonareMixer* mixer = build(keyed);
    REQUIRE(process(mixer) == SONARE_OK);
    // An unrelated bus leaves the key in place.
    REQUIRE(sonare_mixer_add_bus(mixer, "unrelated", "aux") == SONARE_OK);
    REQUIRE(sonare_mixer_remove_bus(mixer, "unrelated") == SONARE_OK);
    REQUIRE(process(mixer) == SONARE_OK);
    CHECK((exported(mixer).find("sidechainKey") != std::string::npos) == (keyed != Keyed::None));

    REQUIRE(sonare_mixer_remove_bus(mixer, "keybus") == SONARE_OK);
    CHECK(sonare_mixer_compile(mixer) == SONARE_OK);
    CHECK(process(mixer) == SONARE_OK);
    for (const float sample : out_l) CHECK(std::isfinite(sample));
    CHECK(exported(mixer).find("keybus") == std::string::npos);
    CHECK(exported(mixer).find("sidechainKey") == std::string::npos);
    sonare_mixer_destroy(mixer);
  }
}

TEST_CASE("Routed mixer delivers scene sidechain keys to strip inserts", "[mixing][routing]") {
  static constexpr int kSr = 48000;
  static constexpr int kBlock = 512;

  auto render = [&](bool with_key) {
    sonare::mixing::api::Scene scene;
    scene.buses.push_back({"master", "master"});
    scene.buses.push_back({"discard", "aux"});

    sonare::mixing::api::Strip host;
    host.id = "host";
    scene.strips.push_back(host);

    sonare::mixing::api::Strip bed;
    bed.id = "bed";
    bed.inserts.push_back({sonare::mixing::api::InsertSlot::PostFader, "dynamics.sidechainRouter",
                           "{\"thresholdDb\":-10,\"rangeDb\":18,\"attackMs\":0,\"releaseMs\":50}",
                           with_key ? "host" : ""});
    scene.strips.push_back(bed);
    scene.connections.push_back({"host", "discard"});
    scene.connections.push_back({"bed", "master"});

    const std::string json = sonare::mixing::api::scene_to_json(scene);
    SonareMixer* mixer = sonare_mixer_from_scene_json(json.c_str(), kSr, kBlock);
    REQUIRE(mixer != nullptr);

    std::array<float, kBlock> host_l{};
    std::array<float, kBlock> host_r{};
    std::array<float, kBlock> bed_l{};
    std::array<float, kBlock> bed_r{};
    host_l.fill(1.0f);
    host_r.fill(1.0f);
    bed_l.fill(0.05f);
    bed_r.fill(0.05f);

    const float* in_l[] = {host_l.data(), bed_l.data()};
    const float* in_r[] = {host_r.data(), bed_r.data()};
    std::array<float, kBlock> out_l{};
    std::array<float, kBlock> out_r{};
    REQUIRE(sonare_mixer_process_stereo(mixer, in_l, in_r, 2, out_l.data(), out_r.data(), kBlock) ==
            SONARE_OK);

    SonareStrip* bed_strip = sonare_mixer_strip_by_id(mixer, "bed");
    REQUIRE(bed_strip != nullptr);
    SonareMixMeterSnapshot meter{};
    REQUIRE(sonare_strip_meter(bed_strip, SONARE_METER_TAP_POST_FADER, &meter) == SONARE_OK);
    const double energy = block_energy({out_l.begin(), out_l.end()}, {out_r.begin(), out_r.end()});
    sonare_mixer_destroy(mixer);
    return std::pair<double, float>{energy, meter.gain_reduction_db};
  };

  const auto without_key = render(false);
  const auto with_key = render(true);
  REQUIRE(with_key.first < without_key.first * 0.35);
  REQUIRE(with_key.second < -3.0f);
  REQUIRE(without_key.second > -0.5f);
}

TEST_CASE("Routed mixer delivers scene sidechain keys to bus inserts", "[mixing][routing]") {
  static constexpr int kSr = 48000;
  static constexpr int kBlock = 512;

  auto render = [&](bool with_key) {
    sonare::mixing::api::Scene scene;
    sonare::mixing::api::Bus master("master", "master");
    master.inserts.push_back(
        {sonare::mixing::api::InsertSlot::PostFader, "dynamics.sidechainRouter",
         "{\"thresholdDb\":-10,\"rangeDb\":18,\"attackMs\":0,\"releaseMs\":50}",
         with_key ? "host" : ""});
    scene.buses.push_back(master);
    scene.buses.push_back({"discard", "aux"});

    sonare::mixing::api::Strip host;
    host.id = "host";
    scene.strips.push_back(host);
    sonare::mixing::api::Strip bed;
    bed.id = "bed";
    scene.strips.push_back(bed);
    scene.connections.push_back({"host", "discard"});
    scene.connections.push_back({"bed", "master"});

    const std::string json = sonare::mixing::api::scene_to_json(scene);
    SonareMixer* mixer = sonare_mixer_from_scene_json(json.c_str(), kSr, kBlock);
    REQUIRE(mixer != nullptr);

    std::array<float, kBlock> host_l{};
    std::array<float, kBlock> host_r{};
    std::array<float, kBlock> bed_l{};
    std::array<float, kBlock> bed_r{};
    host_l.fill(1.0f);
    host_r.fill(1.0f);
    bed_l.fill(0.05f);
    bed_r.fill(0.05f);

    const float* in_l[] = {host_l.data(), bed_l.data()};
    const float* in_r[] = {host_r.data(), bed_r.data()};
    std::array<float, kBlock> out_l{};
    std::array<float, kBlock> out_r{};
    REQUIRE(sonare_mixer_process_stereo(mixer, in_l, in_r, 2, out_l.data(), out_r.data(), kBlock) ==
            SONARE_OK);

    const double energy = block_energy({out_l.begin(), out_l.end()}, {out_r.begin(), out_r.end()});
    sonare_mixer_destroy(mixer);
    return energy;
  };

  const double without_key = render(false);
  const double with_key = render(true);
  REQUIRE(with_key < without_key * 0.35);
}

TEST_CASE("Scene-loaded mixer exposes strip meter and goniometer snapshots", "[mixing][routing]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 512;
  constexpr int kBlocks = 96;  // > 1 second, enough for momentary/integrated LUFS.

  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip vocal;
  vocal.id = "vocal";
  vocal.input_trim_db = 3.0f;
  vocal.inserts.push_back({sonare::mixing::api::InsertSlot::PreFader, "dynamics.compressor",
                           "{\"thresholdDb\":-30,\"ratio\":4,\"attackMs\":0,\"releaseMs\":50}"});
  scene.strips.push_back(vocal);
  scene.buses.push_back({"master", "master"});
  scene.connections.push_back({"vocal", "master"});

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  SonareMixer* mixer = sonare_mixer_from_scene_json(json.c_str(), kSr, kBlock);
  REQUIRE(mixer != nullptr);
  SonareStrip* strip = sonare_mixer_strip_by_id(mixer, "vocal");
  REQUIRE(strip != nullptr);

  std::array<float, kBlock> in_l{};
  std::array<float, kBlock> in_r{};
  const float* inputs_l[] = {in_l.data()};
  const float* inputs_r[] = {in_r.data()};
  std::array<float, kBlock> out_l{};
  std::array<float, kBlock> out_r{};
  for (int block = 0; block < kBlocks; ++block) {
    for (int i = 0; i < kBlock; ++i) {
      const int n = block * kBlock + i;
      const float s = 0.7f * std::sin(sonare::constants::kTwoPi * 1000.0f * static_cast<float>(n) /
                                      static_cast<float>(kSr));
      in_l[static_cast<size_t>(i)] = s;
      in_r[static_cast<size_t>(i)] = -0.5f * s;
    }
    REQUIRE(sonare_mixer_process_stereo(mixer, inputs_l, inputs_r, 1, out_l.data(), out_r.data(),
                                        kBlock) == SONARE_OK);
  }

  SonareMixMeterSnapshot meter{};
  REQUIRE(sonare_strip_meter(strip, SONARE_METER_TAP_POST_FADER, &meter) == SONARE_OK);
  REQUIRE(meter.seq >= static_cast<uint64_t>(kBlocks));
  REQUIRE(meter.gain_reduction_db < -0.1f);
  REQUIRE(meter.max_true_peak_dbtp > sonare::constants::kFloorDb);
  REQUIRE(std::isfinite(meter.momentary_lufs));
  REQUIRE(meter.momentary_lufs > -70.0f);
  REQUIRE(std::isfinite(meter.integrated_lufs));
  REQUIRE(meter.integrated_lufs > -70.0f);

  std::array<SonareMixGoniometerPoint, 8> points{};
  const size_t count = sonare_strip_read_goniometer_latest(strip, points.data(), points.size());
  REQUIRE(count == points.size());
  REQUIRE(std::isfinite(points[0].left));
  REQUIRE(std::isfinite(points[0].right));
  REQUIRE(std::abs(points[0].left) > 0.0f);
  REQUIRE(std::abs(points[0].right) > 0.0f);

  sonare_mixer_destroy(mixer);
}

TEST_CASE("Scene bus layout and strip source layout round-trip", "[mixing][routing]") {
  using sonare::ChannelLayout;

  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip src;
  src.id = "src";
  scene.strips.push_back(src);
  sonare::mixing::api::Bus master("master", "master");
  master.layout = ChannelLayout::SevenPointOne;
  scene.buses.push_back(master);
  scene.connections.push_back({"src", "master"});

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  REQUIRE(json.find("sourceLayout") == std::string::npos);
  REQUIRE(json.find("\"layout\":\"7.1\"") != std::string::npos);

  const auto restored = sonare::mixing::api::scene_from_json(json);
  REQUIRE(restored.strips.size() == 1);
  REQUIRE(restored.strips[0].source_layout == ChannelLayout::Stereo);
  REQUIRE(restored.buses.size() == 1);
  REQUIRE(restored.buses[0].layout == ChannelLayout::SevenPointOne);

  const auto stereo = sonare::mixing::api::scene_from_json(
      R"({"version":2,"strips":[{"id":"a","sourceLayout":"stereo"}]})");
  REQUIRE(stereo.strips[0].source_layout == ChannelLayout::Stereo);
  const std::pair<const char*, ChannelLayout> layouts[] = {{"mono", ChannelLayout::Mono},
                                                           {"5.1", ChannelLayout::FivePointOne},
                                                           {"7.1", ChannelLayout::SevenPointOne}};
  for (const auto& [layout, expected] : layouts) {
    CAPTURE(layout);
    const std::string document =
        std::string(R"({"version":2,"strips":[{"id":"a","sourceLayout":")") + layout + "\"}]}";
    const auto parsed = sonare::mixing::api::scene_from_json(document);
    REQUIRE(parsed.strips[0].source_layout == expected);
    const auto again =
        sonare::mixing::api::scene_from_json(sonare::mixing::api::scene_to_json(parsed));
    REQUIRE(again.strips[0].source_layout == expected);
  }
}

TEST_CASE("scene_from_json reads a bus role only from the closed role set", "[mixing][routing]") {
  using Catch::Matchers::ContainsSubstring;
  namespace api = sonare::mixing::api;
  for (const char* role : {R"("bogus")", R"("Master")", R"("")", "1"}) {
    INFO(role);
    const std::string doc =
        std::string(R"({"version":2,"buses":[{"id":"b","role":)") + role + "}]}";
    try {
      (void)api::scene_from_json(doc);
      FAIL("an undeclared bus role was accepted");
    } catch (const sonare::SonareException& e) {
      CHECK(e.code() == sonare::ErrorCode::InvalidFormat);
      CHECK_THAT(e.what(), ContainsSubstring("buses[0].role must be one of master, aux, submix"));
    }
  }
  for (const char* role : {"master", "aux", "submix"}) {
    INFO(role);
    const auto scene = api::scene_from_json(
        std::string(R"({"version":2,"buses":[{"id":"b","role":")") + role + R"("}]})");
    REQUIRE(scene.buses.size() == 1);
    CHECK(scene.buses[0].role == role);
  }
}

TEST_CASE("scene_from_json refuses a string with an embedded NUL", "[mixing][routing]") {
  using Catch::Matchers::ContainsSubstring;
  namespace api = sonare::mixing::api;
  const struct {
    const char* json;
    const char* path;
  } cases[] = {
      {R"({"version":2,"strips":[{"id":"a\u0000b"}]})", "strips[0].id"},
      {R"({"version":2,"buses":[{"id":"b","role":"aux\u0000"}]})", "buses[0].role"},
      {R"({"version":2,"strips":[{"id":"a","sends":[{"id":"s","destinationBusId":"b\u0000"}]}]})",
       "strips[0].sends[0].destinationBusId"},
      {R"({"version":2,"vcaGroups":[{"id":"g","members":["a\u0000"]}]})",
       "vcaGroups[0].members[0]"},
  };
  for (const auto& c : cases) {
    INFO(c.path);
    try {
      (void)api::scene_from_json(c.json);
      FAIL("a string with an embedded NUL was accepted");
    } catch (const sonare::SonareException& e) {
      CHECK(e.code() == sonare::ErrorCode::InvalidFormat);
      CHECK_THAT(e.what(),
                 ContainsSubstring(std::string(c.path) + " must not contain an embedded NUL"));
    }
  }
}

TEST_CASE("scene_from_json rejects out-of-range strip enums like the project walker",
          "[mixing][routing]") {
  // The project-embedded scene walker (project_serializer_decode.cpp) already
  // rejects these; this canonical loader must reject the same JSON so a strip
  // spec is not accepted through one path and refused through the other.
  using Catch::Matchers::ContainsSubstring;
  REQUIRE_THROWS_WITH(
      sonare::mixing::api::scene_from_json(R"({"version":2,"strips":[{"id":"a","panMode":5}]})"),
      ContainsSubstring("panMode"));
  REQUIRE_THROWS_WITH(
      sonare::mixing::api::scene_from_json(R"({"version":2,"strips":[{"id":"a","panLaw":9}]})"),
      ContainsSubstring("panLaw"));
  REQUIRE_THROWS_WITH(sonare::mixing::api::scene_from_json(
                          R"({"version":2,"strips":[{"id":"a","channelDelaySamples":-3}]})"),
                      ContainsSubstring("channelDelaySamples"));
  REQUIRE_THROWS_WITH(sonare::mixing::api::scene_from_json(
                          R"({"version":2,"strips":[{"id":"a","panMode":"stereo"}]})"),
                      ContainsSubstring("strips[0].panMode"));
  REQUIRE_THROWS_WITH(sonare::mixing::api::scene_from_json(
                          R"({"version":2,"strips":[{"id":"a","panLaw":"equal"}]})"),
                      ContainsSubstring("strips[0].panLaw"));
  // A valid strip still loads.
  const auto tokens = sonare::mixing::api::scene_from_json(
      R"({"version":2,"strips":[{"id":"a","panMode":"dualPan","panLaw":"linear0Db"}]})");
  REQUIRE(tokens.strips[0].pan_mode == 2);
  REQUIRE(tokens.strips[0].pan_law == 3);
}

TEST_CASE("scene_from_json refuses a document exceeding the JSON byte budget",
          "[mixing][routing][resource]") {
  using Catch::Matchers::ContainsSubstring;
  // One JSON string value past the 64 MiB scene budget. The refusal has to
  // come from the byte precheck, not from the parser walking a document this
  // size into json::Value nodes first.
  const std::string oversized =
      "{\"pad\": \"" + std::string(64u * 1024u * 1024u + 1024u, 'a') + "\"}";
  REQUIRE_THROWS_WITH(sonare::mixing::api::scene_from_json(oversized),
                      ContainsSubstring("byte budget"));

  // An ordinary scene still loads, so the refusal above is the size and not
  // some other change to scene parsing.
  const auto ok = sonare::mixing::api::scene_from_json(R"({"version":2,"strips":[{"id":"a"}]})");
  REQUIRE(ok.strips.size() == 1);
}

TEST_CASE("scene_to_json refuses an insert params_json exceeding the JSON byte budget",
          "[mixing][routing][resource]") {
  using Catch::Matchers::ContainsSubstring;
  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip strip;
  strip.id = "a";
  sonare::mixing::api::Insert insert;
  insert.processor_name = "eq.tilt";
  // One JSON string value past the 64 MiB params budget, stored as the legacy
  // raw-string params form (insert_from_value's "params_json" key), which
  // insert_params_to_value() re-parses on every write.
  insert.params_json = "{\"pad\": \"" + std::string(64u * 1024u * 1024u + 1024u, 'a') + "\"}";
  strip.inserts.push_back(insert);
  scene.strips.push_back(strip);

  REQUIRE_THROWS_WITH(sonare::mixing::api::scene_to_json(scene), ContainsSubstring("byte budget"));

  // An ordinary params_json still writes out, so the refusal above is the size
  // and not some other change to insert params handling.
  scene.strips[0].inserts[0].params_json = R"({"tiltDb":3})";
  const std::string json = sonare::mixing::api::scene_to_json(scene);
  REQUIRE(json.find("tiltDb") != std::string::npos);
}

TEST_CASE("Scene omits the layout fields when stereo (byte-compat)", "[mixing][routing]") {
  using sonare::ChannelLayout;

  // Default (stereo) layouts must not emit the new fields, so existing stereo
  // scenes serialize byte-identically and absent fields parse back as stereo.
  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip src;
  src.id = "src";
  scene.strips.push_back(src);
  scene.buses.push_back({"master", "master"});
  scene.connections.push_back({"src", "master"});

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  REQUIRE(json.find("sourceLayout") == std::string::npos);
  REQUIRE(json.find("\"layout\"") == std::string::npos);

  const auto restored = sonare::mixing::api::scene_from_json(json);
  REQUIRE(restored.strips[0].source_layout == ChannelLayout::Stereo);
  REQUIRE(restored.buses[0].layout == ChannelLayout::Stereo);
}

TEST_CASE("Scene surround pan round-trips and omits at the default", "[mixing][routing]") {
  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip moved;
  moved.id = "moved";
  moved.surround_pan.azimuth = -45.0f;
  moved.surround_pan.divergence = 0.25f;
  moved.surround_pan.lfe = 0.5f;
  scene.strips.push_back(moved);
  sonare::mixing::api::Strip centered;  // all defaults -> must not emit the object
  centered.id = "centered";
  scene.strips.push_back(centered);

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  REQUIRE(json.find("surroundPan") != std::string::npos);

  const auto restored = sonare::mixing::api::scene_from_json(json);
  REQUIRE(restored.strips.size() == 2);
  REQUIRE(restored.strips[0].surround_pan.azimuth == -45.0f);
  REQUIRE(restored.strips[0].surround_pan.divergence == 0.25f);
  REQUIRE(restored.strips[0].surround_pan.lfe == 0.5f);
  // The centered strip carries no surroundPan and parses back to the default.
  REQUIRE(restored.strips[1].surround_pan.azimuth == 0.0f);
  REQUIRE(restored.strips[1].surround_pan.divergence == 0.0f);
  REQUIRE(restored.strips[1].surround_pan.lfe == 0.0f);
}

// The scene document is the read-back mechanism a host actually uses, so a
// value that comes out of it has to be the value the mix is running. Pan, width
// and the surround scalars outside their domains are refused with the field named.
TEST_CASE("Scene refuses out-of-domain pan, width and surround scalars", "[mixing][routing]") {
  using Catch::Matchers::ContainsSubstring;
  const auto scene = sonare::mixing::api::scene_from_json(
      R"({"version":2,"strips":[{"id":"a","pan":-1.0,"width":2.0,"dualPanLeft":-1.0,)"
      R"("dualPanRight":1.0,"surroundPan":{"azimuth":-180.0,"divergence":1.0,"lfe":0.0}}]})");
  REQUIRE(scene.strips.size() == 1);
  const auto& strip = scene.strips[0];
  CHECK(strip.pan == -1.0f);
  CHECK(strip.width == 2.0f);
  CHECK(strip.dual_pan_left == -1.0f);
  CHECK(strip.dual_pan_right == 1.0f);
  CHECK(strip.surround_pan.azimuth == -180.0f);
  CHECK(strip.surround_pan.divergence == 1.0f);
  CHECK(strip.surround_pan.lfe == 0.0f);

  const auto restored =
      sonare::mixing::api::scene_from_json(sonare::mixing::api::scene_to_json(scene));
  CHECK(restored.strips[0].pan == -1.0f);
  CHECK(restored.strips[0].width == 2.0f);
  CHECK(restored.strips[0].surround_pan.lfe == 0.0f);

  const auto load = [](const char* fields) {
    return sonare::mixing::api::scene_from_json(
        std::string(R"({"version":2,"strips":[{"id":"a",)") + fields + "}]}");
  };
  REQUIRE_THROWS_WITH(load(R"("pan":1.5)"), ContainsSubstring("strips[0].pan"));
  REQUIRE_THROWS_WITH(load(R"("pan":-1.5)"), ContainsSubstring("[-1, 1]"));
  REQUIRE_THROWS_WITH(load(R"("width":4.0)"), ContainsSubstring("strips[0].width"));
  REQUIRE_THROWS_WITH(load(R"("width":-0.5)"), ContainsSubstring("[0, 2]"));
  REQUIRE_THROWS_WITH(load(R"("dualPanLeft":-9.0)"), ContainsSubstring("dualPanLeft"));
  REQUIRE_THROWS_WITH(load(R"("dualPanRight":9.0)"), ContainsSubstring("dualPanRight"));
  REQUIRE_THROWS_WITH(load(R"("surroundPan":{"azimuth":181.0})"),
                      ContainsSubstring("surroundPan.azimuth"));
  REQUIRE_THROWS_WITH(load(R"("surroundPan":{"divergence":1.5})"),
                      ContainsSubstring("surroundPan.divergence"));
  REQUIRE_THROWS_WITH(load(R"("surroundPan":{"lfe":-0.25})"), ContainsSubstring("surroundPan.lfe"));
  // A non-finite number never reaches the range check: the JSON parser refuses it.
  REQUIRE_THROWS(load(R"("pan":1e999)"));
}

// A bus carries a width too, through a StereoWidthProcessor that refuses a
// factor outside [0, 2], so the scene walker refuses the same values.
TEST_CASE("Scene refuses an out-of-domain bus width", "[mixing][routing]") {
  using Catch::Matchers::ContainsSubstring;
  REQUIRE_THROWS_WITH(
      sonare::mixing::api::scene_from_json(R"({"version":2,"buses":[{"id":"wide","width":4.0}]})"),
      ContainsSubstring("buses[0].width"));
  REQUIRE_THROWS_WITH(sonare::mixing::api::scene_from_json(
                          R"({"version":2,"buses":[{"id":"narrow","width":-1.0}]})"),
                      ContainsSubstring("[0, 2]"));

  // The bounds themselves and a value inside the range are carried through exactly.
  const auto scene = sonare::mixing::api::scene_from_json(
      R"({"version":2,"buses":[{"id":"lo","width":0.0},{"id":"hi","width":2.0},)"
      R"({"id":"shaped","width":1.5}]})");
  REQUIRE(scene.buses.size() == 3);
  CHECK(scene.buses[0].width == 0.0f);
  CHECK(scene.buses[1].width == 2.0f);
  CHECK(scene.buses[2].width == 1.5f);

  // What the scene accepts is what the processor stores.
  sonare::mixing::StereoWidthProcessor live;
  REQUIRE(live.set_width(2.0f));
  CHECK(scene.buses[1].width == live.width());
}

// A strip's meters size their buffers when the strip is built, so the scene is
// where the choice has to travel. Absent means the full historical default and
// serializes nothing, so existing scenes are byte-identical.
TEST_CASE("Scene metering round-trips and omits at the default", "[mixing][routing]") {
  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip light;
  light.id = "light";
  light.metering.lufs = false;
  light.metering.true_peak_oversample = 8;
  scene.strips.push_back(light);
  sonare::mixing::api::Strip standard;  // all defaults -> must not emit the object
  standard.id = "standard";
  scene.strips.push_back(standard);

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  REQUIRE(json.find("metering") != std::string::npos);

  const auto restored = sonare::mixing::api::scene_from_json(json);
  REQUIRE(restored.strips.size() == 2);
  CHECK(restored.strips[0].metering.enabled);
  CHECK_FALSE(restored.strips[0].metering.lufs);
  CHECK(restored.strips[0].metering.true_peak);
  CHECK(restored.strips[0].metering.true_peak_oversample == 8);
  CHECK(restored.strips[1].metering.enabled);
  CHECK(restored.strips[1].metering.lufs);
  CHECK(restored.strips[1].metering.true_peak);
  CHECK(restored.strips[1].metering.true_peak_oversample == 4);

  // A scene with only default metering carries no object at all.
  sonare::mixing::api::Scene plain;
  sonare::mixing::api::Strip only;
  only.id = "only";
  plain.strips.push_back(only);
  CHECK(sonare::mixing::api::scene_to_json(plain).find("metering") == std::string::npos);

  // The scene accepts exactly the factors the realtime meter runs, the rule configureMeter shares.
  using Catch::Matchers::ContainsSubstring;
  for (int factor = -1; factor <= 17; ++factor) {
    CAPTURE(factor);
    const std::string json =
        R"({"version":2,"strips":[{"id":"a","metering":{"truePeakOversample":)" +
        std::to_string(factor) + "}}]}";
    if (sonare::mixing::is_realtime_true_peak_oversample(factor)) {
      const auto parsed = sonare::mixing::api::scene_from_json(json);
      CHECK(parsed.strips[0].metering.true_peak_oversample == factor);
    } else {
      REQUIRE_THROWS_WITH(sonare::mixing::api::scene_from_json(json),
                          ContainsSubstring("truePeakOversample"));
    }
  }
}

TEST_CASE("Scene arrays refuse a wrong-typed container or element with InvalidFormat",
          "[mixing][routing]") {
  using Catch::Matchers::ContainsSubstring;
  struct Case {
    const char* json;
    const char* path;
  };
  const Case cases[] = {
      {R"({"version":2,"strips":[{"id":"a"},3]})", "strips[1]"},
      {R"({"version":2,"strips":[{"id":"a","inserts":[null]}]})", "inserts[0]"},
      {R"({"version":2,"strips":[{"id":"a","sends":["x"]}]})", "sends[0]"},
      {R"({"version":2,"buses":[true]})", "buses[0]"},
      {R"({"version":2,"buses":[{"id":"m","role":"master","inserts":[[]]}]})", "inserts[0]"},
      {R"({"version":2,"vcaGroups":[1]})", "vcaGroups[0]"},
      {R"({"version":2,"connections":[null]})", "connections[0]"},
      // A present container of the wrong type is refused rather than read as empty.
      {R"({"version":2,"strips":{}})", "strips must be an array"},
      {R"({"version":2,"strips":[{"id":"a","inserts":"x"}]})", "inserts must be an array"},
      {R"({"version":2,"strips":[{"id":"a","sends":3}]})", "sends must be an array"},
      {R"({"version":2,"buses":null})", "buses must be an array"},
      {R"({"version":2,"buses":[{"id":"m","role":"master","inserts":{}}]})",
       "inserts must be an array"},
      {R"({"version":2,"vcaGroups":true})", "vcaGroups must be an array"},
      {R"({"version":2,"connections":"a"})", "connections must be an array"},
  };
  for (const auto& c : cases) {
    CAPTURE(c.json);
    try {
      (void)sonare::mixing::api::scene_from_json(c.json);
      FAIL("a non-object scene array element was accepted");
    } catch (const sonare::SonareException& e) {
      CHECK(e.code() == sonare::ErrorCode::InvalidFormat);
      CHECK_THAT(std::string(e.what()), ContainsSubstring(c.path));
    }
  }
  // Control: object elements parse, and an absent container still defaults to empty.
  CHECK_NOTHROW(sonare::mixing::api::scene_from_json(R"({"version":2,"strips":[{"id":"a"}]})"));
  CHECK(sonare::mixing::api::scene_from_json(R"({"version":2})").strips.empty());
}

TEST_CASE("Scene scalar and nested-object fields refuse a wrong type, naming the field path",
          "[mixing][routing]") {
  using Catch::Matchers::ContainsSubstring;
  struct Case {
    const char* json;
    const char* path;
  };
  const Case cases[] = {
      {R"({"version":2,"strips":[{"id":"a","faderDb":"loud"}]})", "strips[0].faderDb"},
      {R"({"version":2,"strips":[{"id":"a","pan":null}]})", "strips[0].pan"},
      {R"({"version":2,"strips":[{"id":"a"},{"id":"b","muted":1}]})", "strips[1].muted"},
      {R"({"version":2,"strips":[{"id":"a","soloSafe":"yes"}]})", "strips[0].soloSafe"},
      {R"({"version":2,"strips":[{"id":"a","panLaw":[]}]})", "strips[0].panLaw"},
      {R"({"version":2,"strips":[{"id":7}]})", "strips[0].id"},
      {R"({"version":2,"strips":[{"id":"a","metering":{"truePeakOversample":"8"}}]})",
       "strips[0].metering.truePeakOversample"},
      {R"({"version":2,"strips":[{"id":"a","metering":3}]})", "strips[0].metering"},
      {R"({"version":2,"strips":[{"id":"a","surroundPan":{"azimuth":true}}]})",
       "strips[0].surroundPan.azimuth"},
      {R"({"version":2,"strips":[{"id":"a","eq":{"enabled":"on"}}]})", "strips[0].eq.enabled"},
      {R"({"version":2,"strips":[{"id":"a","eq":[]}]})", "strips[0].eq"},
      {R"({"version":2,"strips":[{"id":"a","eq":{"bands":{}}}]})", "strips[0].eq.bands"},
      {R"({"version":2,"strips":[{"id":"a","sends":[{"sendDb":"x"}]}]})",
       "strips[0].sends[0].sendDb"},
      {R"({"version":2,"strips":[{"id":"a","inserts":[{"processor":5}]}]})",
       "strips[0].inserts[0].processor"},
      {R"({"version":2,"buses":[{"id":"m","role":"master","width":"wide"}]})", "buses[0].width"},
      {R"({"version":2,"vcaGroups":[{"id":"g","gainDb":[]}]})", "vcaGroups[0].gainDb"},
      {R"({"version":2,"vcaGroups":[{"id":"g","members":["a",2]}]})", "vcaGroups[0].members[1]"},
      {R"({"version":2,"vcaGroups":[{"id":"g","members":"a"}]})", "vcaGroups[0].members"},
      {R"({"version":"1"})", "version"},
      {R"({"version":2,"connections":[{"source":1}]})", "connections[0].source"},
  };
  for (const auto& c : cases) {
    CAPTURE(c.json);
    try {
      (void)sonare::mixing::api::scene_from_json(c.json);
      FAIL("a wrong-typed scene field was accepted");
    } catch (const sonare::SonareException& e) {
      CHECK(e.code() == sonare::ErrorCode::InvalidFormat);
      CHECK_THAT(std::string(e.what()), ContainsSubstring(c.path));
    }
  }
  // Control: right types parse to their values, and absent keys keep their defaults.
  const auto scene = sonare::mixing::api::scene_from_json(
      R"({"version":2,"strips":[{"id":"a","faderDb":-6,"muted":true},{"id":"b"}]})");
  CHECK(scene.strips[0].fader_db == -6.0f);
  CHECK(scene.strips[0].muted);
  CHECK(scene.strips[1].fader_db == sonare::mixing::api::Strip{}.fader_db);
}

TEST_CASE("Scene bus trim/width/polarity round-trip and omit at defaults", "[mixing][routing]") {
  // A bus that engages its output trim, width, and polarity serializes those
  // fields and parses them back; a default bus emits none of them so an existing
  // stereo scene stays byte-identical.
  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip src;
  src.id = "src";
  scene.strips.push_back(src);

  sonare::mixing::api::Bus shaped("group", "aux");
  shaped.input_trim_db = -4.5f;
  shaped.width = 1.5f;
  shaped.polarity_invert_left = true;
  scene.buses.push_back(shaped);
  scene.buses.push_back({"master", "master"});  // all defaults -> no extra keys
  scene.connections.push_back({"src", "group"});
  scene.connections.push_back({"group", "master"});

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  // The bus-specific values appear (strips emit their own defaults, so only these
  // distinctive values pin the bus serialization).
  REQUIRE(json.find("\"inputTrimDb\":-4.5") != std::string::npos);
  REQUIRE(json.find("\"width\":1.5") != std::string::npos);
  REQUIRE(json.find("\"polarityInvertLeft\":true") != std::string::npos);

  const auto restored = sonare::mixing::api::scene_from_json(json);
  REQUIRE(restored.buses.size() == 2);
  REQUIRE(restored.buses[0].id == "group");
  REQUIRE_THAT(restored.buses[0].input_trim_db, WithinAbs(-4.5f, 0.001f));
  REQUIRE_THAT(restored.buses[0].width, WithinAbs(1.5f, 0.001f));
  REQUIRE(restored.buses[0].polarity_invert_left);
  REQUIRE_FALSE(restored.buses[0].polarity_invert_right);
  // The master bus parses back to neutral output processing.
  REQUIRE(restored.buses[1].id == "master");
  REQUIRE(restored.buses[1].input_trim_db == 0.0f);
  REQUIRE(restored.buses[1].width == 1.0f);
  REQUIRE_FALSE(restored.buses[1].polarity_invert_left);
  REQUIRE_FALSE(restored.buses[1].polarity_invert_right);
}

TEST_CASE("Scene omits bus trim/width/polarity at defaults (byte-compat)", "[mixing][routing]") {
  // A strip-free scene isolates the bus serialization: a default bus must not
  // emit any of the new output-processing keys, so a pre-existing scene stays
  // byte-identical.
  sonare::mixing::api::Scene scene;
  scene.buses.push_back({"master", "master"});

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  REQUIRE(json.find("inputTrimDb") == std::string::npos);
  REQUIRE(json.find("width") == std::string::npos);
  REQUIRE(json.find("polarityInvert") == std::string::npos);
}

TEST_CASE("Scene JSON rejects an unknown channel layout string", "[mixing][routing]") {
  const std::string bad_bus = R"({
    "version": 2,
    "buses": [{"id": "master", "role": "master", "layout": "9.2"}],
    "strips": [{"id": "vocal"}],
    "connections": [{"source": "vocal", "destination": "master"}]
  })";
  REQUIRE_THROWS_AS(sonare::mixing::api::scene_from_json(bad_bus), sonare::SonareException);

  const std::string bad_type = R"({
    "version": 2,
    "buses": [{"id": "master", "role": "master", "layout": 6}],
    "strips": [{"id": "vocal"}],
    "connections": [{"source": "vocal", "destination": "master"}]
  })";
  REQUIRE_THROWS_AS(sonare::mixing::api::scene_from_json(bad_type), sonare::SonareException);
}

TEST_CASE("Routed mixer scene round-trip preserves VCA groups", "[mixing][routing]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 64;

  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip lead;
  lead.id = "lead";
  scene.strips.push_back(lead);
  scene.buses.push_back({"master", "master"});
  scene.connections.push_back({"lead", "master"});
  scene.vca_groups.push_back({"lead-vca", -6.0f, {"lead"}});

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  SonareMixer* mixer = sonare_mixer_from_scene_json(json.c_str(), kSr, kBlock);
  REQUIRE(mixer != nullptr);

  char* round_trip = nullptr;
  REQUIRE(sonare_mixer_to_scene_json(mixer, &round_trip) == SONARE_OK);
  REQUIRE(round_trip != nullptr);
  const std::string restored_json(round_trip);
  sonare_free_string(round_trip);
  sonare_mixer_destroy(mixer);

  const auto restored = sonare::mixing::api::scene_from_json(restored_json);
  REQUIRE(restored.vca_groups.size() == 1);
  REQUIRE(restored.vca_groups[0].id == "lead-vca");
  REQUIRE_THAT(restored.vca_groups[0].gain_db, WithinAbs(-6.0f, 0.001f));
  REQUIRE(restored.vca_groups[0].members == std::vector<std::string>{"lead"});
}

TEST_CASE("Routed mixer applies scene solo to audio output", "[mixing][routing]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 64;

  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip solo;
  solo.id = "solo";
  solo.soloed = true;
  sonare::mixing::api::Strip muted_by_solo;
  muted_by_solo.id = "muted-by-solo";
  scene.strips.push_back(solo);
  scene.strips.push_back(muted_by_solo);
  scene.buses.push_back({"master", "master"});
  scene.connections.push_back({"solo", "master"});
  scene.connections.push_back({"muted-by-solo", "master"});

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  SonareMixer* mixer = sonare_mixer_from_scene_json(json.c_str(), kSr, kBlock);
  REQUIRE(mixer != nullptr);

  std::array<float, kBlock> silent{};
  std::array<float, kBlock> loud{};
  loud.fill(1.0f);
  const float* in_l[] = {silent.data(), loud.data()};
  const float* in_r[] = {silent.data(), loud.data()};
  std::array<float, kBlock> out_l{};
  std::array<float, kBlock> out_r{};
  REQUIRE(sonare_mixer_process_stereo(mixer, in_l, in_r, 2, out_l.data(), out_r.data(), kBlock) ==
          SONARE_OK);

  REQUIRE_THAT(
      static_cast<float>(block_energy({out_l.begin(), out_l.end()}, {out_r.begin(), out_r.end()})),
      WithinAbs(0.0f, 1.0e-6f));
  sonare_mixer_destroy(mixer);
}

TEST_CASE("Routed mixer rejects duplicate scene connections", "[mixing][routing]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 64;

  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip lead;
  lead.id = "lead";
  scene.strips.push_back(lead);
  scene.buses.push_back({"master", "master"});
  scene.connections.push_back({"lead", "master"});
  scene.connections.push_back({"lead", "master"});

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  SonareMixer* mixer = sonare_mixer_from_scene_json(json.c_str(), kSr, kBlock);
  REQUIRE(mixer == nullptr);
}

TEST_CASE("Routed mixer does not auto-route explicit unpatched aux buses", "[mixing][routing]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 64;

  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip lead;
  lead.id = "lead";
  lead.fader_db = -120.0f;
  lead.sends.push_back(
      {"lead-to-aux", "explicit-aux", 0.0f, sonare::mixing::api::SendTiming::PreFader});
  scene.strips.push_back(lead);
  scene.buses.push_back({"master", "master"});
  scene.buses.push_back({"explicit-aux", "aux"});
  scene.connections.push_back({"lead", "explicit-aux"});

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  SonareMixer* mixer = sonare_mixer_from_scene_json(json.c_str(), kSr, kBlock);
  REQUIRE(mixer != nullptr);

  std::array<float, kBlock> input{};
  input.fill(1.0f);
  const float* in_l[] = {input.data()};
  const float* in_r[] = {input.data()};
  std::array<float, kBlock> out_l{};
  std::array<float, kBlock> out_r{};
  REQUIRE(sonare_mixer_process_stereo(mixer, in_l, in_r, 1, out_l.data(), out_r.data(), kBlock) ==
          SONARE_OK);

  REQUIRE(block_energy({out_l.begin(), out_l.end()}, {out_r.begin(), out_r.end()}) < 1.0e-8);
  sonare_mixer_destroy(mixer);
}

TEST_CASE("Scene JSON rejects non-string insert slot and send timing", "[mixing][routing]") {
  // `slot` and `timing` are string enums ("pre"/"post"). A wrong-typed value
  // must fail the parse instead of silently falling back to the default.
  const std::string bad_slot = R"({
    "version": 2,
    "buses": [{"id": "master", "role": "master"}],
    "strips": [{"id": "vocal", "inserts": [{"slot": 1, "processor": "eq.tilt"}]}],
    "connections": [{"source": "vocal", "destination": "master"}]
  })";
  REQUIRE_THROWS_AS(sonare::mixing::api::scene_from_json(bad_slot), sonare::SonareException);

  const std::string bad_timing = R"({
    "version": 2,
    "buses": [{"id": "master", "role": "master"}, {"id": "verb", "role": "aux"}],
    "strips": [{"id": "vocal", "sends": [
      {"id": "to-verb", "destinationBusId": "verb", "sendDb": -12, "timing": 1}
    ]}],
    "connections": [{"source": "vocal", "destination": "master"}]
  })";
  REQUIRE_THROWS_AS(sonare::mixing::api::scene_from_json(bad_timing), sonare::SonareException);

  // The string forms still parse.
  const std::string good = R"({
    "version": 2,
    "buses": [{"id": "master", "role": "master"}],
    "strips": [{"id": "vocal", "inserts": [{"slot": "post", "processor": "eq.tilt"}]}],
    "connections": [{"source": "vocal", "destination": "master"}]
  })";
  const auto scene = sonare::mixing::api::scene_from_json(good);
  REQUIRE(scene.strips.size() == 1);
  REQUIRE(scene.strips[0].inserts.size() == 1);
  REQUIRE(scene.strips[0].inserts[0].slot == sonare::mixing::api::InsertSlot::PostFader);
}

TEST_CASE("Scene insert params load from an object and refuse a string", "[mixing][routing]") {
  using Catch::Matchers::ContainsSubstring;
  const std::string embedded = R"({
    "version": 2,
    "buses": [{"id": "master", "role": "master"}],
    "strips": [{"id": "vocal", "inserts": [
      {"slot": "pre", "processor": "dynamics.compressor",
       "params": {"ratio": 3.25, "thresholdDb": -22}}
    ]}],
    "connections": [{"source": "vocal", "destination": "master"}]
  })";
  const std::string stringified = R"({
    "version": 2,
    "buses": [{"id": "master", "role": "master"}],
    "strips": [{"id": "vocal", "inserts": [
      {"slot": "pre", "processor": "dynamics.compressor",
       "params": "{\"ratio\":3.25,\"thresholdDb\":-22}"}
    ]}],
    "connections": [{"source": "vocal", "destination": "master"}]
  })";

  const auto from_object = sonare::mixing::api::scene_from_json(embedded);
  REQUIRE(from_object.strips.size() == 1);
  REQUIRE(from_object.strips[0].inserts.size() == 1);
  CHECK(from_object.strips[0].inserts[0].params_json == "{\"ratio\":3.25,\"thresholdDb\":-22}");
  REQUIRE_THROWS_WITH(sonare::mixing::api::scene_from_json(stringified),
                      ContainsSubstring("params must be an object"));

  // And the writer emits the bag as a real object, so a consumer reads one
  // document rather than parsing a field out of it a second time.
  const auto written = sonare::util::json::parse(sonare::mixing::api::scene_to_json(from_object));
  const auto& params = written["strips"].as_array()[0]["inserts"].as_array()[0]["params"];
  REQUIRE(params.is_object());
  CHECK(params["ratio"].as_number() == 3.25);

  // An insert that never carried params still writes a bag, so the field has one
  // type on every document.
  const auto bare = sonare::mixing::api::scene_from_json(R"({
    "version": 2,
    "strips": [{"id": "vocal", "inserts": [{"slot": "pre", "processor": "eq.tilt"}]}]
  })");
  const auto bare_written = sonare::util::json::parse(sonare::mixing::api::scene_to_json(bare));
  CHECK(bare_written["strips"].as_array()[0]["inserts"].as_array()[0]["params"].is_object());
}

TEST_CASE("Scene JSON refuses an insert params bag that is not an object", "[mixing][routing]") {
  // A number where the bag belongs is neither of the two accepted forms.
  REQUIRE_THROWS_AS(sonare::mixing::api::scene_from_json(R"({
    "version": 2,
    "strips": [{"id": "vocal", "inserts": [
      {"slot": "pre", "processor": "eq.tilt", "params": 4}
    ]}]
  })"),
                    sonare::SonareException);

  // Text that does not parse, and text that parses to something other than an
  // object, are both refused where the scene is written -- the point of the
  // embedded form is that such a blob cannot reach insert construction.
  sonare::mixing::api::Scene malformed;
  sonare::mixing::api::Strip strip;
  strip.id = "vocal";
  strip.inserts.push_back(
      {sonare::mixing::api::InsertSlot::PreFader, "dynamics.compressor", "{\"ratio\":"});
  malformed.strips.push_back(strip);
  REQUIRE_THROWS_WITH(sonare::mixing::api::scene_to_json(malformed),
                      Catch::Matchers::ContainsSubstring("dynamics.compressor"));

  sonare::mixing::api::Scene not_an_object;
  sonare::mixing::api::Strip array_strip;
  array_strip.id = "vocal";
  array_strip.inserts.push_back(
      {sonare::mixing::api::InsertSlot::PreFader, "dynamics.compressor", "[1,2]"});
  not_an_object.strips.push_back(array_strip);
  REQUIRE_THROWS_AS(sonare::mixing::api::scene_to_json(not_an_object), sonare::SonareException);
}

TEST_CASE("Scene load refuses an unread strip insert parameter", "[mixing][routing][refusal]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 512;

  const std::string with_unknown = R"({
    "version": 2,
    "buses": [{"id": "master", "role": "master"}],
    "strips": [{"id": "vocal", "inserts": [
      {"slot": "post", "processor": "saturation.softClipper",
       "params": {"unreadKey":1}}
    ]}],
    "connections": [{"source": "vocal", "destination": "master"}]
  })";
  REQUIRE(sonare_mixer_from_scene_json(with_unknown.c_str(), kSr, kBlock) == nullptr);
  CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_FORMAT);
  CHECK(std::string(sonare_last_error_message()) ==
        "unknown key strips[0].inserts[0].params.unreadKey (expected aliasing, ceiling, driveDb, "
        "mix)");

  // The same route still loads with supported parameters.
  const std::string all_known = R"({
    "version": 2,
    "buses": [{"id": "master", "role": "master"}],
    "strips": [{"id": "vocal", "inserts": [
      {"slot": "post", "processor": "saturation.softClipper",
       "params": {"driveDb":3,"mix":1}}
    ]}],
    "connections": [{"source": "vocal", "destination": "master"}]
  })";
  SonareMixer* clean = sonare_mixer_from_scene_json(all_known.c_str(), kSr, kBlock);
  REQUIRE(clean != nullptr);
  REQUIRE(sonare_last_diagnostic_count() == 0);
  sonare_mixer_destroy(clean);
}

TEST_CASE("Scene load warns about a send to an undeclared bus and still routes it",
          "[mixing][routing][warning]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 512;
  auto scene_with_destination = [](const std::string& destination) {
    return R"({
      "version": 2,
      "buses": [{"id": "master", "role": "master"}, {"id": "aux1", "role": "aux"}],
      "strips": [{"id": "a", "sends": [
        {"id": "s", "destinationBusId": ")" +
           destination + R"(", "sendDb": 0}
      ]}],
      "connections": [{"source": "a", "destination": "master"}]
    })";
  };

  const std::string typo = scene_with_destination("aux1typo");
  SonareMixer* mixer = sonare_mixer_from_scene_json(typo.c_str(), kSr, kBlock);
  REQUIRE(mixer != nullptr);
  CHECK(sonare_test::diagnostic_messages("mixing.undeclared_send") ==
        std::vector<std::string>{
            "send 'a' targets undeclared bus 'aux1typo'; created as implicit aux"});
  CHECK(sonare_last_diagnostic_count() == 1);
  sonare_mixer_destroy(mixer);

  const std::string declared = scene_with_destination("aux1");
  mixer = sonare_mixer_from_scene_json(declared.c_str(), kSr, kBlock);
  REQUIRE(mixer != nullptr);
  CHECK(sonare_last_diagnostic_count() == 0);
  sonare_mixer_destroy(mixer);
}

TEST_CASE("Scene load refuses an unread bus insert parameter", "[mixing][routing][refusal]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 512;

  const std::string with_unknown = R"({
    "version": 2,
    "buses": [{"id": "master", "role": "master", "inserts": [
      {"slot": "post", "processor": "saturation.softClipper",
       "params": {"unreadKey":1}}
    ]}],
    "strips": [{"id": "vocal"}],
    "connections": [{"source": "vocal", "destination": "master"}]
  })";
  REQUIRE(sonare_mixer_from_scene_json(with_unknown.c_str(), kSr, kBlock) == nullptr);
  CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_FORMAT);
  CHECK(std::string(sonare_last_error_message()) ==
        "unknown key buses[0].inserts[0].params.unreadKey (expected aliasing, ceiling, driveDb, "
        "mix)");
}

namespace {

// The refusal message of a scene load, or empty when it loads.
std::string scene_refusal(const std::string& json) {
  try {
    (void)sonare::mixing::api::scene_from_json(json);
  } catch (const sonare::SonareException& error) {
    CHECK(error.code() == sonare::ErrorCode::InvalidFormat);
    return error.what();
  }
  return {};
}

}  // namespace

TEST_CASE("Scene load refuses an unknown key at every nesting level, naming its path",
          "[mixing][routing]") {
  struct Case {
    const char* document;
    const char* path;
  };
  const Case cases[] = {
      {R"({"version":2,"bogus":1})", "bogus"},
      {R"({"version":2,"strips":[{"id":"b","faderDB":-3}]})", "strips[0].faderDB"},
      {R"({"version":2,"buses":[{"id":"master","roel":"master"}]})", "buses[0].roel"},
      {R"({"version":2,"strips":[{"id":"a","inserts":[{"processor":"dynamics.compressor","sidechainkey":"k"}]}]})",
       "strips[0].inserts[0].sidechainkey"},
      {R"({"version":2,"strips":[{"id":"a","eq":{"bands":[{"freqHz":1000}]}}]})",
       "strips[0].eq.bands[0].freqHz"},
      {R"({"version":2,"strips":[{"id":"a","eq":{"bogus":1}}]})", "strips[0].eq.bogus"},
      {R"({"version":2,"strips":[{"id":"a","sends":[{"id":"s","bogus":1}]}]})",
       "strips[0].sends[0].bogus"},
      {R"({"version":2,"strips":[{"id":"a","surroundPan":{"bogus":1}}]})",
       "strips[0].surroundPan.bogus"},
      {R"({"version":2,"strips":[{"id":"a","metering":{"bogus":1}}]})", "strips[0].metering.bogus"},
      {R"({"version":2,"vcaGroups":[{"id":"g","bogus":1}]})", "vcaGroups[0].bogus"},
      {R"({"version":2,"connections":[{"source":"a","destination":"master","dest":"master"}]})",
       "connections[0].dest"},
  };
  for (const Case& c : cases) {
    CAPTURE(c.document);
    CHECK(
        scene_refusal(c.document).rfind(std::string("unknown key ") + c.path + " (expected ", 0) ==
        0);
  }
}

TEST_CASE(
    "Scene load refuses an unknown key under its original array index and escapes control "
    "characters",
    "[mixing][routing]") {
  CHECK(scene_refusal(R"({"version":2,"strips":[{"id":"a"},{"id":"b"},{"id":"c","bogus":1}]})")
            .rfind("unknown key strips[2].bogus (expected ", 0) == 0);
  // A non-object element is refused too.
  CHECK_THROWS_AS(
      sonare::mixing::api::scene_from_json(R"({"version":2,"strips":[1,{"id":"b","bogus":1}]})"),
      sonare::SonareException);

  const auto forged = scene_refusal(
      "{\"version\":2,\"strips\":[{\"id\":\"a\",\"x\\nunknown scene key 'strips[9].fake'\":1}]}");
  REQUIRE_FALSE(forged.empty());
  CHECK(forged.find('\n') == std::string::npos);
  CHECK(forged.find("\\x0a") != std::string::npos);
}

TEST_CASE("Scene load exempts $ and x- keys at every level", "[mixing][routing]") {
  const std::string annotated = R"({
    "$schema": "https://libraz.net/schemas/libsonare/mixer-scene.schema.json",
    "x-note": "top",
    "version": 2,
    "strips": [{"id": "a", "x-color": "red", "$comment": "c",
      "surroundPan": {"x-a": 1}, "metering": {"$m": 1},
      "inserts": [{"processor": "dynamics.compressor", "x-i": 1}],
      "sends": [{"id": "s", "x-s": 1}],
      "eq": {"x-e": 1, "bands": [{"x-b": 1}]}}],
    "buses": [{"id": "m", "x-bus": 1}],
    "vcaGroups": [{"id": "g", "x-g": 1}],
    "connections": [{"source": "a", "destination": "m", "x-c": 1}]
  })";
  CHECK_NOTHROW(sonare::mixing::api::scene_from_json(annotated));
  CHECK(scene_refusal(R"({"version":2,"xnote":1})") ==
        "unknown key xnote (expected buses, connections, strips, vcaGroups, version)");
}

TEST_CASE("Scene load refuses a snake_case spelling as an unknown key", "[mixing][routing]") {
  const auto message = scene_refusal(R"({"version":2,"strips":[{"id":"a","fader_db":-1}]})");
  CHECK(message.rfind("unknown key strips[0].fader_db (expected ", 0) == 0);
  CHECK(message.find("faderDb") != std::string::npos);
  CHECK(message.find("earlier spelling") == std::string::npos);
}

TEST_CASE("Scene load refuses every snake_case spelling, listing the accepted key",
          "[mixing][routing]") {
  using Catch::Matchers::ContainsSubstring;
  struct Case {
    const char* document;
    const char* path;
    const char* current;
  };
  const Case cases[] = {
      {R"({"version":2,"strips":[{"id":"a","input_trim_db":1}]})", "strips[0].input_trim_db",
       "inputTrimDb"},
      {R"({"version":2,"strips":[{"id":"a","fader_db":-1}]})", "strips[0].fader_db", "faderDb"},
      {R"({"version":2,"strips":[{"id":"a","vca_offset_db":0}]})", "strips[0].vca_offset_db",
       "vcaOffsetDb"},
      {R"({"version":2,"strips":[{"id":"a","solo_safe":true}]})", "strips[0].solo_safe",
       "soloSafe"},
      {R"({"version":2,"strips":[{"id":"a","pan_mode":"stereoPan"}]})", "strips[0].pan_mode",
       "panMode"},
      {R"({"version":2,"strips":[{"id":"a","dual_pan_left":-0.5}]})", "strips[0].dual_pan_left",
       "dualPanLeft"},
      {R"({"version":2,"strips":[{"id":"a","dual_pan_right":0.5}]})", "strips[0].dual_pan_right",
       "dualPanRight"},
      {R"({"version":2,"strips":[{"id":"a","polarity_invert_left":true}]})",
       "strips[0].polarity_invert_left", "polarityInvertLeft"},
      {R"({"version":2,"strips":[{"id":"a","polarity_invert_right":true}]})",
       "strips[0].polarity_invert_right", "polarityInvertRight"},
      {R"({"version":2,"strips":[{"id":"a","pan_law":"const6Db"}]})", "strips[0].pan_law",
       "panLaw"},
      {R"({"version":2,"strips":[{"id":"a","channel_delay_samples":4}]})",
       "strips[0].channel_delay_samples", "channelDelaySamples"},
      {R"({"version":2,"strips":[{"id":"a","inserts":[{"processor_name":"dynamics.compressor"}]}]})",
       "strips[0].inserts[0].processor_name", "processor"},
      {R"({"version":2,"strips":[{"id":"a","inserts":[{"processor":"dynamics.compressor","params_json":"{}"}]}]})",
       "strips[0].inserts[0].params_json", "params"},
      {R"({"version":2,"strips":[{"id":"a","inserts":[{"processor":"dynamics.compressor","sidechain_key":"k"}]}]})",
       "strips[0].inserts[0].sidechain_key", "sidechainKey"},
      {R"({"version":2,"strips":[{"id":"a","sends":[{"id":"s","destination_bus_id":"m"}]}]})",
       "strips[0].sends[0].destination_bus_id", "destinationBusId"},
      {R"({"version":2,"strips":[{"id":"a","sends":[{"id":"s","send_db":-6}]}]})",
       "strips[0].sends[0].send_db", "sendDb"},
      {R"({"version":2,"buses":[{"id":"m","input_trim_db":1}]})", "buses[0].input_trim_db",
       "inputTrimDb"},
      {R"({"version":2,"buses":[{"id":"m","pan_mode":"stereoPan"}]})", "buses[0].pan_mode",
       "panMode"},
      {R"({"version":2,"buses":[{"id":"m","pan_law":"const6Db"}]})", "buses[0].pan_law", "panLaw"},
      {R"({"version":2,"vca_groups":[]})", "vca_groups", "vcaGroups"},
      {R"({"version":2,"vcaGroups":[{"id":"g","gain_db":-2}]})", "vcaGroups[0].gain_db", "gainDb"},
  };
  for (const Case& c : cases) {
    CAPTURE(c.document);
    REQUIRE_THROWS_WITH(sonare::mixing::api::scene_from_json(c.document),
                        ContainsSubstring(std::string("unknown key ") + c.path + " (expected ") &&
                            ContainsSubstring(c.current));
  }
}

TEST_CASE("Scene load refuses the earlier pan and send-timing values, naming the tokens",
          "[mixing][routing]") {
  using Catch::Matchers::ContainsSubstring;
  REQUIRE_THROWS_WITH(
      sonare::mixing::api::scene_from_json(R"({"version":2,"strips":[{"id":"a","panMode":1}]})"),
      ContainsSubstring("strips[0].panMode") && ContainsSubstring("stereoPan"));
  REQUIRE_THROWS_WITH(
      sonare::mixing::api::scene_from_json(R"({"version":2,"buses":[{"id":"b","panLaw":0}]})"),
      ContainsSubstring("buses[0].panLaw") && ContainsSubstring("const3Db"));
  for (const char* earlier : {"pre", "post"}) {
    CAPTURE(earlier);
    const std::string document =
        std::string(R"({"version":2,"strips":[{"id":"a","sends":[{"id":"s","timing":")") + earlier +
        R"("}]}]})";
    REQUIRE_THROWS_WITH(sonare::mixing::api::scene_from_json(document),
                        ContainsSubstring("preFader") && ContainsSubstring("postFader"));
  }
  REQUIRE_THROWS_WITH(
      sonare::mixing::api::scene_from_json(
          R"({"version":2,"strips":[{"id":"a","inserts":[{"processor":"dynamics.compressor","params":"{}"}]}]})"),
      ContainsSubstring("strips[0].inserts[0].params must be an object"));
}

TEST_CASE("Scene writer output loads without an unknown key", "[mixing][routing]") {
  // A maximal document: every field the writer can emit, at a non-default value.
  const std::string maximal = R"({
    "version": 2,
    "strips": [{"id": "a", "inputTrimDb": 1, "faderDb": -1, "vcaOffsetDb": 1, "pan": 0.2,
      "width": 0.8, "muted": true, "soloed": true, "soloSafe": true, "panMode": "stereoPan",
      "dualPanLeft": -0.5, "dualPanRight": 0.5, "polarityInvertLeft": true,
      "polarityInvertRight": true, "panLaw": "const4.5Db", "channelDelaySamples": 3,
      "sourceLayout": "5.1",
      "surroundPan": {"azimuth": 30, "divergence": 0.2, "lfe": 0.1},
      "metering": {"enabled": false, "lufs": false, "truePeak": false,
                   "truePeakOversample": 8},
      "inserts": [{"slot": "post", "processor": "dynamics.compressor", "params": {},
                   "sidechainKey": "k"}],
      "sends": [{"id": "s", "destinationBusId": "m", "sendDb": -6, "timing": "preFader"}],
      "eq": {"enabled": false, "bands": [{"type": "highShelf", "frequencyHz": 5000,
        "gainDb": 3, "q": 1.2, "enabled": true, "coeffMode": "vicanek", "slopeDbOct": 24,
        "placement": "mid", "phase": "zeroLatency", "soloed": true, "bypassed": true,
        "proportionalQ": true, "proportionalQStrength": 0.5, "dynamic": true,
        "thresholdDb": -30, "autoThreshold": true, "ratio": 3, "rangeDb": -9,
        "attackMs": 3, "releaseMs": 80, "detectorDelayMs": 2, "externalSidechain": true,
        "sidechainFreqHz": 2000, "sidechainQ": 2}]}}],
    "buses": [{"id": "m", "role": "master", "inputTrimDb": 1, "width": 0.5,
      "polarityInvertLeft": true, "polarityInvertRight": true, "pan": 0.3, "panMode": "stereoPan",
      "dualPanLeft": -0.5, "dualPanRight": 0.5, "panLaw": "const4.5Db",
      "inserts": [{"slot": "pre", "processor": "dynamics.compressor", "params": {},
                   "sidechainKey": "k"}],
      "eq": {"bands": [{"type": "notch", "frequencyHz": 400}]}},
      {"id": "surround", "role": "aux", "layout": "7.1"}],
    "vcaGroups": [{"id": "g", "gainDb": -2, "members": ["a"]}],
    "connections": [{"source": "a", "destination": "m"}]
  })";
  const auto scene = sonare::mixing::api::scene_from_json(maximal);
  CHECK_NOTHROW(sonare::mixing::api::scene_from_json(sonare::mixing::api::scene_to_json(scene)));
}

TEST_CASE("Built-in scene presets load without an unknown key", "[mixing][routing]") {
  for (const auto& name : sonare::mixing::api::scene_preset_names()) {
    DYNAMIC_SECTION(name) {
      const auto preset =
          sonare::mixing::api::scene_preset(sonare::mixing::api::scene_preset_from_string(name));
      CHECK_NOTHROW(
          sonare::mixing::api::scene_from_json(sonare::mixing::api::scene_to_json(preset)));
    }
  }
}

TEST_CASE("sonare_mixer_from_scene_json refuses an unknown scene key", "[mixing][routing]") {
  const std::string typo = R"({
    "version": 2,
    "buses": [{"id": "master", "role": "master"}],
    "strips": [{"id": "vocal", "faderDB": -3}],
    "connections": [{"source": "vocal", "destination": "master"}]
  })";
  CHECK(sonare_mixer_from_scene_json(typo.c_str(), 48000, 512) == nullptr);
  CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_FORMAT);
  CHECK(std::string(sonare_last_error_message()).find("unknown key strips[0].faderDB") !=
        std::string::npos);
  CHECK(sonare_last_diagnostic_count() == 0);
}

TEST_CASE("sonare_mastering_insert_param_names enumerates an insert's keys",
          "[mixing][routing][mastering]") {
  const std::string comp = sonare_mastering_insert_param_names("dynamics.compressor");
  REQUIRE(comp.find("thresholdDb") != std::string::npos);
  REQUIRE(comp.find("ratio") != std::string::npos);

  // Band-indexed processors enumerate their band{i}.<field> keys.
  const std::string parametric = sonare_mastering_insert_param_names("eq.parametric");
  REQUIRE(parametric.find("band0.frequencyHz") != std::string::npos);

  REQUIRE(sonare_mastering_insert_param_names("not.a.real.processor") == nullptr);
  CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_PARAMETER);
}

// -- U1: scene EQ and bus pan ------------------------------------------------

TEST_CASE("EqBand equality compares every field", "[mixing][routing]") {
  using sonare::mastering::eq::EqBand;
  const EqBand a;
  EqBand b;
  REQUIRE(a == b);
  REQUIRE_FALSE(a != b);
  b.gain_db = 3.0f;
  REQUIRE_FALSE(a == b);
  REQUIRE(a != b);
}

TEST_CASE("Scene strip and bus EQ round-trips and omits at the default", "[mixing][routing]") {
  using sonare::mastering::eq::EqBand;
  using sonare::mastering::eq::EqBandType;

  EqBand band;
  band.type = EqBandType::Peak;
  band.frequency_hz = 2500.0f;
  band.gain_db = -3.0f;
  band.enabled = true;

  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip lead;
  lead.id = "lead";
  lead.eq.enabled = false;
  lead.eq.bands.push_back(band);
  scene.strips.push_back(lead);

  sonare::mixing::api::Strip plain;  // all default -> no "eq" key
  plain.id = "plain";
  scene.strips.push_back(plain);

  sonare::mixing::api::Bus master("master", "master");
  master.eq.bands.push_back(band);
  scene.buses.push_back(master);
  scene.connections.push_back({"lead", "master"});
  scene.connections.push_back({"plain", "master"});

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  REQUIRE(json.find("\"eq\"") != std::string::npos);

  const auto restored = sonare::mixing::api::scene_from_json(json);
  REQUIRE(restored.strips.size() == 2);
  CHECK_FALSE(restored.strips[0].eq.enabled);
  REQUIRE(restored.strips[0].eq.bands.size() == 1);
  CHECK(restored.strips[0].eq.bands[0] == band);
  CHECK(restored.strips[1].eq.enabled);
  CHECK(restored.strips[1].eq.bands.empty());
  REQUIRE(restored.buses.size() == 1);
  REQUIRE(restored.buses[0].eq.bands.size() == 1);
  CHECK(restored.buses[0].eq.bands[0] == band);

  // A scene that never touches EQ carries neither key.
  sonare::mixing::api::Scene plain_scene;
  sonare::mixing::api::Strip only;
  only.id = "only";
  plain_scene.strips.push_back(only);
  CHECK(sonare::mixing::api::scene_to_json(plain_scene).find("\"eq\"") == std::string::npos);
}

TEST_CASE("Scene EQ preserves an interior default band's slot", "[mixing][routing]") {
  using sonare::mastering::eq::EqBand;
  EqBand configured;
  configured.gain_db = 4.5f;
  configured.enabled = true;

  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip s;
  s.id = "s";
  s.eq.bands.push_back(configured);  // slot 0: configured
  s.eq.bands.push_back({});          // slot 1: default, in the interior
  s.eq.bands.push_back(configured);  // slot 2: configured again
  scene.strips.push_back(s);

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  const auto restored = sonare::mixing::api::scene_from_json(json);
  REQUIRE(restored.strips.size() == 1);
  REQUIRE(restored.strips[0].eq.bands.size() == 3);
  CHECK(restored.strips[0].eq.bands[0] == configured);
  CHECK(restored.strips[0].eq.bands[1] == EqBand{});
  CHECK(restored.strips[0].eq.bands[2] == configured);
}

TEST_CASE("Scene EQ trims trailing default bands", "[mixing][routing]") {
  using sonare::mastering::eq::EqBand;
  EqBand configured;
  configured.gain_db = 4.5f;
  configured.enabled = true;

  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip s;
  s.id = "s";
  s.eq.bands.push_back(configured);
  s.eq.bands.push_back({});
  s.eq.bands.push_back({});
  scene.strips.push_back(s);

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  const auto restored = sonare::mixing::api::scene_from_json(json);
  REQUIRE(restored.strips.size() == 1);
  REQUIRE(restored.strips[0].eq.bands.size() == 1);
  CHECK(restored.strips[0].eq.bands[0] == configured);
}

TEST_CASE("Scene EQ rejects more than 24 bands", "[mixing][routing]") {
  using Catch::Matchers::ContainsSubstring;
  std::string bands_json = "[";
  for (int i = 0; i < 25; ++i) {
    if (i > 0) bands_json += ",";
    bands_json += "{}";
  }
  bands_json += "]";
  const std::string document =
      R"({"version":2,"strips":[{"id":"s","eq":{"bands":)" + bands_json + "}}]}";
  REQUIRE_THROWS_WITH(sonare::mixing::api::scene_from_json(document), ContainsSubstring("24"));
}

TEST_CASE("Scene EQ rejects tiltShelf/flatTilt band types", "[mixing][routing]") {
  // ParametricEq, which a strip/bus EQ ultimately runs on, has no coefficient
  // design for these types (parametric.cpp's design_eq_biquad throws for both);
  // the scene walker rejects them up front rather than letting the failure
  // surface later, downstream of the EQ apply path.
  using Catch::Matchers::ContainsSubstring;
  REQUIRE_THROWS_WITH(
      sonare::mixing::api::scene_from_json(
          R"({"version":2,"strips":[{"id":"s","eq":{"bands":[{"type":"tiltShelf"}]}}]})"),
      ContainsSubstring("tiltShelf"));
  REQUIRE_THROWS_WITH(
      sonare::mixing::api::scene_from_json(
          R"({"version":2,"buses":[{"id":"b","eq":{"bands":[{"type":"flatTilt"}]}}]})"),
      ContainsSubstring("flatTilt"));
}

TEST_CASE("Scene bus pan round-trips and omits at the default", "[mixing][routing]") {
  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Bus shaped("shaped", "aux");
  shaped.pan = 0.5f;
  shaped.pan_mode = 2;
  shaped.pan_law = 3;
  shaped.dual_pan_left = -0.75f;
  shaped.dual_pan_right = 0.75f;
  scene.buses.push_back(shaped);
  scene.buses.push_back({"master", "master"});  // all default -> no pan keys

  const std::string json = sonare::mixing::api::scene_to_json(scene);
  REQUIRE(json.find("\"pan\":0.5") != std::string::npos);
  REQUIRE(json.find("\"panMode\":\"dualPan\"") != std::string::npos);
  REQUIRE(json.find("\"panLaw\":\"linear0Db\"") != std::string::npos);
  REQUIRE(json.find("\"dualPanLeft\":-0.75") != std::string::npos);
  REQUIRE(json.find("\"dualPanRight\":0.75") != std::string::npos);

  const auto restored = sonare::mixing::api::scene_from_json(json);
  REQUIRE(restored.buses.size() == 2);
  CHECK(restored.buses[0].pan == 0.5f);
  CHECK(restored.buses[0].pan_mode == 2);
  CHECK(restored.buses[0].pan_law == 3);
  CHECK(restored.buses[0].dual_pan_left == -0.75f);
  CHECK(restored.buses[0].dual_pan_right == 0.75f);
  CHECK(restored.buses[1].pan == 0.0f);
  CHECK(restored.buses[1].pan_mode == 0);

  // A scene with only default bus pan carries none of the new keys.
  const sonare::mixing::api::Scene plain_scene;
  CHECK(sonare::mixing::api::scene_to_json(plain_scene).find("\"pan\"") == std::string::npos);
}

TEST_CASE("Scene refuses out-of-domain bus pan and dual pan", "[mixing][routing]") {
  using Catch::Matchers::ContainsSubstring;
  const auto load = [](const char* fields) {
    return sonare::mixing::api::scene_from_json(std::string(R"({"version":2,"buses":[{"id":"b",)") +
                                                fields + "}]}");
  };
  REQUIRE_THROWS_WITH(load(R"("pan":1.5)"), ContainsSubstring("buses[0].pan"));
  REQUIRE_THROWS_WITH(load(R"("dualPanLeft":-9.0)"), ContainsSubstring("buses[0].dualPanLeft"));
  REQUIRE_THROWS_WITH(load(R"("dualPanRight":9.0)"), ContainsSubstring("buses[0].dualPanRight"));

  const auto edge = load(R"("pan":-1.0,"dualPanLeft":-1.0,"dualPanRight":1.0)");
  REQUIRE(edge.buses.size() == 1);
  CHECK(edge.buses[0].pan == -1.0f);
  CHECK(edge.buses[0].dual_pan_left == -1.0f);
  CHECK(edge.buses[0].dual_pan_right == 1.0f);
}

TEST_CASE("Scene rejects an out-of-range bus panMode/panLaw", "[mixing][routing]") {
  using Catch::Matchers::ContainsSubstring;
  REQUIRE_THROWS_WITH(
      sonare::mixing::api::scene_from_json(R"({"version":2,"buses":[{"id":"b","panMode":5}]})"),
      ContainsSubstring("panMode"));
  REQUIRE_THROWS_WITH(
      sonare::mixing::api::scene_from_json(R"({"version":2,"buses":[{"id":"b","panLaw":9}]})"),
      ContainsSubstring("panLaw"));
}

TEST_CASE("Scene rejects a non-default pan on a surround bus, naming the field",
          "[mixing][routing]") {
  using Catch::Matchers::ContainsSubstring;
  const std::string surround_pan = R"({"version":2,"buses":[
      {"id":"surround-verb","layout":"5.1","pan":0.5}]})";
  REQUIRE_THROWS_WITH(sonare::mixing::api::scene_from_json(surround_pan),
                      ContainsSubstring("buses[0].pan"));

  // A surround bus at the default pan still loads.
  const auto ok = sonare::mixing::api::scene_from_json(
      R"({"version":2,"buses":[{"id":"surround-verb","layout":"5.1"}]})");
  REQUIRE(ok.buses.size() == 1);
}

#if defined(SONARE_WITH_ARRANGEMENT)
TEST_CASE("dynamic_bytes accounts a strip's EQ bands", "[mixing][routing]") {
  using sonare::arrangement::retained::dynamic_bytes;
  sonare::mixing::api::Strip empty;
  empty.id = "s";
  sonare::mixing::api::Strip with_eq = empty;
  with_eq.eq.bands.assign(3, sonare::mastering::eq::EqBand{});
  CHECK(dynamic_bytes(with_eq) > dynamic_bytes(empty));
}
#endif  // defined(SONARE_WITH_ARRANGEMENT)

TEST_CASE("VocalReverbSend return insert is wet only", "[mixing][scene]") {
  const auto scene =
      sonare::mixing::api::scene_preset(sonare::mixing::api::ScenePreset::VocalReverbSend);
  const auto strip = std::find_if(scene.strips.begin(), scene.strips.end(),
                                  [](const auto& s) { return s.id == "vocal-verb-return"; });
  REQUIRE(strip != scene.strips.end());
  REQUIRE(strip->inserts.size() == 1);
  auto reverb = sonare::mastering::api::make_insert(strip->inserts[0].processor_name,
                                                    strip->inserts[0].params_json);
  REQUIRE(reverb != nullptr);
  reverb->prepare(48000.0, 512);

  // An aux return carries only the effect: nothing reaches it before the 25 ms pre-delay.
  std::vector<float> left(512, 0.0f);
  std::vector<float> right(512, 0.0f);
  left[0] = 1.0f;
  right[0] = 1.0f;
  float* channels[] = {left.data(), right.data()};
  reverb->process(channels, 2, 512);
  for (size_t i = 0; i < 512; ++i) {
    REQUIRE(left[i] == 0.0f);
    REQUIRE(right[i] == 0.0f);
  }
}

TEST_CASE("Scene with a former processor id or amp preset is refused naming the current one",
          "[mixing][scene][retired]") {
  using Catch::Matchers::ContainsSubstring;
  struct Case {
    const char* insert;
    const char* current;
  };
  for (
      const Case c : {
          Case{R"({"slot":"pre","processor":"eq.pultec","params":{}})", "eq.passiveTube"},
          Case{R"({"slot":"post","processor":"eq.apiStyle","params":{}})",
               "eq.steppedProportionalQ"},
          Case{
              R"({"slot":"post","processor":"saturation.ampSim","params":{"preset":"tweedGrind"}})",
              "vintageGrind"},
          Case{R"({"slot":"post","processor":"saturation.ampSim","params":{"preset":"britStack"}})",
               "crunchStack"},
      }) {
    INFO(c.insert);
    const std::string saved =
        std::string(R"({"version":2,"strips":[{"id":"gtr","inserts":[)") + c.insert + "]}]}";
    // The scene document keeps the name it was given; nothing folds it onto the current one.
    const auto scene = sonare::mixing::api::scene_from_json(saved);
    REQUIRE(scene.strips.at(0).inserts.size() == 1);
    CHECK(sonare::mixing::api::scene_to_json(scene).find(c.current) == std::string::npos);

    SonareMixer* mixer = sonare_mixer_from_scene_json(saved.c_str(), 48000, 512);
    CHECK(mixer == nullptr);
    CHECK_THAT(std::string(sonare_last_error_message()), ContainsSubstring(c.current));
    sonare_mixer_destroy(mixer);
  }
}

TEST_CASE("A scene routing loop is refused under the caller's root path",
          "[mixing][routing][routing_cycle]") {
  namespace api = sonare::mixing::api;
  const api::Scene looped = api::scene_from_json(
      R"({"version":2,"buses":[{"id":"master","role":"master"},{"id":"x","role":"submix"},)"
      R"({"id":"y","role":"submix"}],"connections":[{"source":"x","destination":"y"},)"
      R"({"source":"y","destination":"x"}]})");
  try {
    api::refuse_scene_routing_cycle(looped, "scene");
    FAIL("a routing loop was accepted");
  } catch (const sonare::SonareParameterRefusal& error) {
    CHECK(error.code() == sonare::ErrorCode::InvalidFormat);
    CHECK(std::string(error.what()) == "scene.connections[1] must not close a routing cycle");
  }
  const api::Scene open = api::scene_from_json(
      R"({"version":2,"buses":[{"id":"master","role":"master"},{"id":"x","role":"submix"}],)"
      R"("connections":[{"source":"x","destination":"master"}]})");
  CHECK_NOTHROW(api::refuse_scene_routing_cycle(open));
}

#endif  // SONARE_WITH_MIXING && SONARE_WITH_GRAPH
