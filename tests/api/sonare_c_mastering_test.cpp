/// @file sonare_c_mastering_test.cpp
/// @brief Mastering C API tests.

#include <algorithm>
#include <array>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <climits>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "c_api/eq_band_json.h"
#include "c_api/mastering_eq_internal.h"
#include "c_api/mastering_streaming_internal.h"
#include "c_api/sonare_c_last_refusal.h"
#include "c_api/sonare_c_mastering_helpers.h"
#include "core/audio.h"
#include "core/spectrum.h"
#include "mastering/api/audio_utils.h"
#include "mastering/api/chain.h"
#include "mastering/api/insert_factory.h"
#include "mastering/api/named_processor.h"
#include "mastering/api/param_field_tables.h"
#include "mastering/common/loudness_measure.h"
#include "mastering/maximizer/loudness_optimize.h"
#include "mastering/maximizer/true_peak_limiter.h"
#include "mastering/saturation/amp_presets.h"
#include "sonare_c_test_helpers.h"
#include "support/alloc_guard.h"
#include "support/c_strings.h"
#include "support/float_roundoff.h"
#include "support/json_roundoff.h"
#include "support/processor_discard_test_access.h"
#include "support/schema_paths.h"
#include "util/db.h"
#include "util/json.h"

#ifdef SONARE_WITH_MASTERING
namespace {

std::string unknown_eq_band_key(const char* key) {
  return std::string("unknown key band.") + key +
         " (expected attackMs, autoThreshold, bypassed, coeffMode, detectorDelayMs, dynamic, "
         "enabled, externalSidechain, frequencyHz, gainDb, phase, placement, proportionalQ, "
         "proportionalQStrength, q, rangeDb, ratio, releaseMs, sidechainFreqHz, sidechainQ, "
         "slopeDbOct, soloed, thresholdDb, type)";
}

SonareError create_chain_with_gain(const char* config, float static_gain_db, float peak_dbtp,
                                   SonareStreamingMasteringChain** out) {
  SonareStreamingMasteringChainOptions options;
  sonare_streaming_mastering_chain_options_init(&options);
  options.loudness_static_gain_db = static_gain_db;
  options.loudness_static_gain_peak_dbtp = peak_dbtp;
  return sonare_streaming_mastering_chain_create(config, &options, out);
}

}  // namespace

TEST_CASE("Master audio requires a preset or overrides object",
          "[c_api][mastering][master_audio_selector]") {
  const std::vector<float> samples(64, 0.25f);
  constexpr int sample_rate = 48000;
  const auto check_refusal = [] {
    CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(std::string(sonare_last_error_message()) == "give preset or overrides_json");
    REQUIRE(sonare_last_refusal_subject_count() == 2);
    CHECK(std::string(sonare_last_refusal_subject(0)) == "preset");
    CHECK(std::string(sonare_last_refusal_subject(1)) == "overrides_json");
  };

  SECTION("mono") {
    SonareMasteringChainResult out = {};
    REQUIRE(sonare_master_audio(nullptr, samples.data(), samples.size(), sample_rate, nullptr,
                                nullptr, &out) == SONARE_ERROR_INVALID_PARAMETER);
    check_refusal();
    CHECK(out.samples == nullptr);
    CHECK(out.length == 0);
    REQUIRE(sonare_master_audio(nullptr, samples.data(), samples.size(), sample_rate, "{}", nullptr,
                                &out) == SONARE_OK);
    CHECK(out.stages_count == 0);
    REQUIRE(out.length == samples.size());
    CHECK(std::equal(samples.begin(), samples.end(), out.samples));
    sonare_free_mastering_chain_result(&out);
  }

  SECTION("stereo") {
    SonareMasteringChainStereoResult out = {};
    REQUIRE(sonare_master_audio_stereo(nullptr, samples.data(), samples.data(), samples.size(),
                                       sample_rate, nullptr, nullptr,
                                       &out) == SONARE_ERROR_INVALID_PARAMETER);
    check_refusal();
    CHECK(out.left == nullptr);
    CHECK(out.right == nullptr);
    CHECK(out.length == 0);
    REQUIRE(sonare_master_audio_stereo(nullptr, samples.data(), samples.data(), samples.size(),
                                       sample_rate, "{}", nullptr, &out) == SONARE_OK);
    CHECK(out.stages_count == 0);
    REQUIRE(out.length == samples.size());
    CHECK(std::equal(samples.begin(), samples.end(), out.left));
    CHECK(std::equal(samples.begin(), samples.end(), out.right));
    sonare_free_mastering_chain_stereo_result(&out);
  }
}

TEST_CASE("sonare_mastering stereo analysis parameter admission", "[c_api][mastering][stereo]") {
  constexpr const char* log_bands = "stereo.monoCompatCheckLogBands";
  constexpr const char* bands_refusal = "params.bandsPerOctave must be an integer in [1, 131072]";
  const SonareMasteringParam bad_count[] = {{"bandsPerOctave", 0.0}};
  CHECK(sonare_validate_mastering_stereo_analysis_params(nullptr, nullptr, 0) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()).find("analysis") != std::string::npos);
  CHECK(sonare_validate_mastering_stereo_analysis_params("unknown", nullptr, 0) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) == "unknown mastering stereo analysis: unknown");
  CHECK(sonare_validate_mastering_stereo_analysis_params(log_bands, nullptr, 0) == SONARE_OK);
  CHECK(sonare_validate_mastering_stereo_analysis_params("stereo.monoCompatCheck", bad_count, 1) ==
        SONARE_OK);
  CHECK(sonare_validate_mastering_stereo_analysis_params(log_bands, bad_count, 1) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) == bands_refusal);
  const SonareMasteringParam at_ceiling[] = {{"bandsPerOctave", 131072.0}};
  CHECK(sonare_validate_mastering_stereo_analysis_params(log_bands, at_ceiling, 1) == SONARE_OK);
  const SonareMasteringParam past_ceiling[] = {{"bandsPerOctave", 131073.0}};
  CHECK(sonare_validate_mastering_stereo_analysis_params(log_bands, past_ceiling, 1) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) == bands_refusal);

  constexpr int sample_rate = 48000;
  const std::vector<float> samples(512, 0.25f);
  char sentinel[] = "cleared on refusal";
  char* out = sentinel;
  CHECK(sonare_mastering_analyze_stereo(log_bands, samples.data(), samples.data(), samples.size(),
                                        sample_rate, bad_count, 1,
                                        &out) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(out == nullptr);
  CHECK(std::string(sonare_last_error_message()) == bands_refusal);
  if (out != sentinel) sonare_free_string(out);

  for (const char* key : {"lowHz", "highHz"}) {
    const SonareMasteringParam bad_frequency[] = {{key, 0.0}};
    out = sentinel;
    CHECK(sonare_mastering_analyze_stereo(log_bands, samples.data(), samples.data(), samples.size(),
                                          sample_rate, bad_frequency, 1,
                                          &out) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(out == nullptr);
    CHECK(std::string(sonare_last_error_message()).find(std::string("params.") + key) == 0);
    if (out != sentinel) sonare_free_string(out);
  }
}

TEST_CASE("sonare_mastering_normalize_loudness", "[c_api][mastering]") {
  SECTION("streaming EQ handle processes JSON bands and exposes spectrum") {
    SonareEq* eq = nullptr;
    REQUIRE(sonare_eq_create(48000, 512, &eq) == SONARE_OK);
    REQUIRE(eq != nullptr);
    REQUIRE(sonare_eq_set_band(eq, 0,
                               "{\"type\":\"peak\",\"frequencyHz\":1000,\"gainDb\":9,"
                               "\"q\":1,\"enabled\":true,\"coeffMode\":\"vicanek\","
                               "\"proportionalQ\":true}") == SONARE_OK);
    // A refused band document, malformed or carrying a bad field, is
    // INVALID_PARAMETER, like every other argument bag a C-ABI entry point parses.
    REQUIRE(sonare_eq_set_band(eq, 0, "not json") == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_eq_set_band(eq, 0, "{\"type\":\"peak\",\"enabled\":truish}") ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_eq_set_band(eq, 0, "{\"type\":\"peak\" \"enabled\":true}") ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_eq_set_band(eq, 0, "{\"type\":\"peak\",\"type\":\"notch\"}") ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_eq_set_band(eq, 0, "{\"type\":\"Unknown\",\"enabled\":true}") ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_eq_set_band(eq, 0, "{\"type\":7,\"enabled\":true}") ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_eq_set_band(eq, 0, "{\"type\":\"peak\",\"coeffMode\":\"unknown\"}") ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_eq_set_band(eq, 0,
                               "{\"x-note\":\"\\\"type\\\":\\\"Unknown\\\"\","
                               "\"type\":\"peak\",\"frequencyHz\":1000,\"gainDb\":9,"
                               "\"q\":1,\"enabled\":true,\"coeffMode\":\"vicanek\","
                               "\"proportionalQ\":true}") == SONARE_OK);
    // An earlier snake_case spelling is refused, not read.
    REQUIRE(sonare_eq_set_band(eq, 0,
                               "{\"type\":\"peak\",\"frequency_hz\":1000,\"gainDb\":9,"
                               "\"q\":1,\"enabled\":true}") == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE_THAT(sonare_last_error_message(),
                 Catch::Matchers::ContainsSubstring(unknown_eq_band_key("frequency_hz")));
    REQUIRE(sonare_eq_latency_samples(eq) == 0);
    sonare_eq_set_auto_gain(eq, 1);
    REQUIRE(sonare_eq_set_gain_scale(eq, 0.5f) == SONARE_OK);
    for (const float scale : {-0.1f, 2.1f}) {
      REQUIRE(sonare_eq_set_gain_scale(eq, scale) == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(std::string(sonare_last_error_message()) == "scale must be finite and in [0, 2]");
    }
    REQUIRE(sonare_eq_set_output_gain_db(eq, -1000.0f) == SONARE_OK);
    REQUIRE(sonare_eq_set_output_gain_db(eq, 3.0f) == SONARE_OK);
    for (const float gain : {771.0f, std::numeric_limits<float>::quiet_NaN()}) {
      REQUIRE(sonare_eq_set_output_gain_db(eq, gain) == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(std::string(sonare_last_error_message()) == "gain_db must be finite and at most 770");
    }
    REQUIRE(sonare_eq_set_output_pan(eq, 0.25f) == SONARE_OK);
    for (const float pan : {-1.5f, 1.5f}) {
      REQUIRE(sonare_eq_set_output_pan(eq, pan) == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(std::string(sonare_last_error_message()) == "pan must be finite and in [-1, 1]");
    }

    std::vector<float> left = generate_sine(1000.0f, 48000, 512.0f / 48000.0f);
    std::vector<float> right = left;
    for (auto& sample : left) sample *= 0.2f;
    for (auto& sample : right) sample *= 0.2f;
    float* channels[] = {left.data(), right.data()};

    REQUIRE(sonare_eq_process(eq, channels, 2, static_cast<int>(left.size())) == SONARE_OK);
    REQUIRE(sonare_eq_last_auto_gain_db(eq) < 0.0f);

    SonareEqSnapshot snapshot{};
    REQUIRE(sonare_eq_spectrum(eq, &snapshot) == SONARE_OK);
    REQUIRE(snapshot.seq == 1);
    REQUIRE(snapshot.pre_count == SONARE_EQ_SPECTRUM_STREAM_CAPACITY);
    REQUIRE(snapshot.post_count == SONARE_EQ_SPECTRUM_STREAM_CAPACITY);
    REQUIRE(snapshot.band_gain_db[0] > 4.0f);
    REQUIRE(snapshot.band_gain_db[0] < 5.0f);
    REQUIRE(snapshot.last_auto_gain_db < 0.0f);

    REQUIRE(sonare_eq_set_phase_mode(eq, SONARE_EQ_PHASE_ZERO_LATENCY) == SONARE_OK);
    REQUIRE(sonare_eq_set_phase_mode(eq, SONARE_EQ_PHASE_LINEAR) == SONARE_OK);
    REQUIRE(sonare_eq_latency_samples(eq) > 0);
    for (const int mode : {SONARE_EQ_PHASE_ZERO_LATENCY - 1, SONARE_EQ_PHASE_LINEAR + 1}) {
      REQUIRE(sonare_eq_set_phase_mode(eq, mode) == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(std::string(sonare_last_error_message()) == "mode must be an integer in [1, 3]");
    }

    const float frequency_hz = 1000.0f;
    float response_db = 0.0f;
    for (const int placement : {0, 4}) {
      CHECK(sonare_eq_magnitude_response(eq, placement, &frequency_hz, 1, &response_db) ==
            SONARE_OK);
    }
    for (const int placement : {-1, 5}) {
      REQUIRE(sonare_eq_magnitude_response(eq, placement, &frequency_hz, 1, &response_db) ==
              SONARE_ERROR_INVALID_PARAMETER);
      CHECK(std::string(sonare_last_error_message()) == "placement must be an integer in [0, 4]");
    }

    sonare_eq_clear(eq);
    REQUIRE(sonare_eq_latency_samples(eq) == 0);
    sonare_eq_destroy(eq);
  }

  SECTION("streaming EQ match configures live bands from source and reference") {
    auto source = generate_sine(1000.0f, 48000, 1.0f);
    auto reference = source;
    SonareEq* eq = nullptr;
    REQUIRE(sonare_eq_create(48000, static_cast<int>(source.size()), &eq) == SONARE_OK);
    REQUIRE(eq != nullptr);

    for (auto& sample : source) sample *= 0.12f;
    for (auto& sample : reference) sample *= 0.45f;

    REQUIRE(sonare_eq_match(eq, source.data(), source.size(), 48000, reference.data(),
                            source.size(), 48000, 4) == SONARE_OK);

    std::vector<float> left = source;
    std::vector<float> right = source;
    float* channels[] = {left.data(), right.data()};
    REQUIRE(sonare_eq_process(eq, channels, 2, static_cast<int>(left.size())) == SONARE_OK);

    SonareEqSnapshot snapshot{};
    REQUIRE(sonare_eq_spectrum(eq, &snapshot) == SONARE_OK);
    bool has_positive_band = false;
    for (size_t i = 0; i < SONARE_EQ_MAX_BANDS; ++i) {
      has_positive_band = has_positive_band || snapshot.band_gain_db[i] > 0.5f;
    }
    REQUIRE(has_positive_band);

    REQUIRE(sonare_eq_match(eq, source.data(), source.size(), 48000, reference.data(),
                            source.size(), 48000, 0) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_eq_match(eq, source.data(), source.size(), 48000, reference.data(),
                            source.size(), 48000,
                            SONARE_EQ_MAX_BANDS + 1) == SONARE_ERROR_INVALID_PARAMETER);
    sonare_eq_destroy(eq);
  }

  SECTION("returns processed samples and loudness metadata") {
    auto samples = generate_sine(440.0f, 22050, 1.0f);
    for (auto& sample : samples) {
      sample *= 0.2f;
    }

    SonareMasteringConfig config;

    sonare_mastering_config_init(&config);
    config.target_lufs = -18.0f;
    config.ceiling_dbtp = -1.0f;
    config.true_peak_oversample = 4;

    SonareMasteringResult result{};
    SonareError err = sonare_mastering_normalize_loudness(samples.data(), samples.size(), 22050,
                                                          &config, &result);

    REQUIRE(err == SONARE_OK);
    REQUIRE(result.samples != nullptr);
    REQUIRE(result.length == samples.size());
    REQUIRE(result.sample_rate == 22050);
    REQUIRE(std::isfinite(result.input_lufs));
    REQUIRE(std::isfinite(result.output_lufs));
    REQUIRE(std::isfinite(result.applied_gain_db));
    // The offline helper returns time-aligned audio (it compensates the internal
    // true-peak limiter's look-ahead itself) and reports that look-ahead.
    REQUIRE(result.latency_samples > 0);
    REQUIRE(result.output_lufs > -18.2f);
    REQUIRE(result.output_lufs < -17.8f);
    REQUIRE(result.loudness_target_limited == 0);

    sonare_free_mastering_result(&result);
    REQUIRE(result.samples == nullptr);
    REQUIRE(result.length == 0);

    config.target_lufs = -2.0f;
    REQUIRE(sonare_mastering_normalize_loudness(samples.data(), samples.size(), 22050, &config,
                                                &result) == SONARE_OK);
    REQUIRE(result.loudness_target_limited == 1);
    sonare_free_mastering_result(&result);
  }

  SECTION("accepts release_ms / apply_gain_at_input_rate and init writes the defaults") {
    // These appended fields complete the simple helper's coverage of the
    // maximizer config (release_ms / apply_gain_at_input_rate already exist on
    // the chain and named-processor paths). The single-pass helper pre-clamps the
    // static gain to the ceiling, so the limiter rarely reduces gain and the
    // knobs are near-inert here; the contract verified is that they are accepted,
    // produce valid output, and that init writes the library default (50 ms
    // release, input-rate gain off).
    auto samples = generate_sine(440.0f, 22050, 0.5f);
    for (auto& sample : samples) sample *= 0.2f;

    auto run = [&](float release_ms, int apply_gain_at_input_rate) {
      SonareMasteringConfig config;
      sonare_mastering_config_init(&config);
      config.target_lufs = -14.0f;
      config.ceiling_dbtp = -1.0f;
      config.true_peak_oversample = 4;
      config.release_ms = release_ms;
      config.apply_gain_at_input_rate = apply_gain_at_input_rate;
      SonareMasteringResult result{};
      REQUIRE(sonare_mastering_normalize_loudness(samples.data(), samples.size(), 22050, &config,
                                                  &result) == SONARE_OK);
      std::vector<float> out(result.samples, result.samples + result.length);
      sonare_free_mastering_result(&result);
      return out;
    };

    // Non-default values must still produce valid, finite, full-length output.
    const std::vector<float> tuned = run(250.0f, 1);
    REQUIRE(tuned.size() == samples.size());
    for (float value : tuned) REQUIRE(std::isfinite(value));

    // The init-written release (50 ms) is the explicit library default.
    SonareMasteringConfig defaults;
    sonare_mastering_config_init(&defaults);
    REQUIRE(defaults.release_ms == 50.0f);
    const std::vector<float> fifty = run(defaults.release_ms, 0);
    REQUIRE(fifty.size() == samples.size());
  }

  SECTION("an out-of-domain oversample or release is refused, not defaulted") {
    auto samples = generate_sine(440.0f, 22050, 0.5f);
    for (auto& sample : samples) sample *= 0.2f;

    auto run = [&](int oversample, float release_ms) {
      SonareMasteringConfig config;
      sonare_mastering_config_init(&config);
      config.target_lufs = -14.0f;
      config.ceiling_dbtp = -1.0f;
      config.true_peak_oversample = oversample;
      config.release_ms = release_ms;
      SonareMasteringResult result{};
      const SonareError err = sonare_mastering_normalize_loudness(samples.data(), samples.size(),
                                                                  22050, &config, &result);
      if (err == SONARE_OK) sonare_free_mastering_result(&result);
      return err;
    };

    // The positive control the refusals are read against: an in-range invalid
    // oversample is refused, so the validator is live and reachable on this
    // path and a negative reaching the default is a substitution rather than a
    // check happening somewhere else.
    REQUIRE(run(3, 50.0f) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(run(4, 50.0f) == SONARE_OK);
    REQUIRE(run(0, 50.0f) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(run(4, 0.0f) == SONARE_ERROR_INVALID_PARAMETER);

    REQUIRE(run(-1, 50.0f) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(run(-4, 50.0f) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(run(4, -1.0f) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(run(4, std::numeric_limits<float>::quiet_NaN()) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(run(4, std::numeric_limits<float>::infinity()) == SONARE_ERROR_INVALID_PARAMETER);
  }

  SECTION("rejects invalid parameters") {
    auto samples = generate_sine(440.0f, 22050, 1.0f);
    SonareMasteringConfig config;
    sonare_mastering_config_init(&config);
    config.target_lufs = -18.0f;
    config.ceiling_dbtp = -1.0f;
    config.true_peak_oversample = 4;
    SonareMasteringResult result{};

    REQUIRE(sonare_mastering_normalize_loudness(nullptr, samples.size(), 22050, &config, &result) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_mastering_normalize_loudness(samples.data(), samples.size(), 22050, &config,
                                                nullptr) == SONARE_ERROR_INVALID_PARAMETER);

    config.target_lufs = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(sonare_mastering_normalize_loudness(samples.data(), samples.size(), 22050, &config,
                                                &result) == SONARE_ERROR_INVALID_PARAMETER);
    config.target_lufs = -18.0f;
    config.ceiling_dbtp = std::numeric_limits<float>::infinity();
    REQUIRE(sonare_mastering_normalize_loudness(samples.data(), samples.size(), 22050, &config,
                                                &result) == SONARE_ERROR_INVALID_PARAMETER);

    config.ceiling_dbtp = -1.0f;
    REQUIRE(sonare_mastering_normalize_loudness(samples.data(), samples.size(), 22050, &config,
                                                &result) == SONARE_OK);
    for (size_t i = 0; i < result.length; ++i) REQUIRE(std::isfinite(result.samples[i]));
    sonare_free_mastering_result(&result);
  }

  SECTION("applies named mono and stereo processors") {
    auto samples = generate_sine(440.0f, 22050, 0.5f);
    for (auto& sample : samples) sample *= 0.2f;

    SonareMasteringParam params[] = {{"thresholdDb", -24.0}, {"ratio", 1.5}};
    SonareMasteringResult mono{};
    REQUIRE(sonare_mastering_apply_processor("dynamics.compressor", samples.data(), samples.size(),
                                             22050, params, 2, &mono) == SONARE_OK);
    REQUIRE(mono.samples != nullptr);
    REQUIRE(mono.length == samples.size());
    REQUIRE(std::isfinite(mono.output_lufs));
    sonare_free_mastering_result(&mono);

    SonareMasteringParam stereo_params[] = {{"width", 1.1}};
    SonareMasteringStereoResult stereo{};
    REQUIRE(sonare_mastering_apply_processor_stereo("stereo.imager", samples.data(), samples.data(),
                                                    samples.size(), 22050, stereo_params, 1,
                                                    &stereo) == SONARE_OK);
    REQUIRE(stereo.left != nullptr);
    REQUIRE(stereo.right != nullptr);
    REQUIRE(stereo.length == samples.size());
    REQUIRE(std::isfinite(stereo.output_lufs));
    sonare_free_mastering_stereo_result(&stereo);

    const char* names = sonare_mastering_processor_names();
    REQUIRE(names != nullptr);
    REQUIRE(std::strstr(names, "dynamics.compressor") != nullptr);
    REQUIRE(std::strstr(names, "eq.equalizer") != nullptr);
    REQUIRE(std::strstr(names, "stereo.imager") != nullptr);

    SonareMasteringParam eq_params[] = {{"band0.enabled", 1.0}, {"band0.frequencyHz", 440.0},
                                        {"band0.gainDb", 6.0},  {"band0.q", 1.0},
                                        {"autoGain", 1.0},      {"gainScale", 0.5},
                                        {"outputGainDb", 1.0},  {"outputPan", 0.0}};
    SonareMasteringResult eq_result{};
    REQUIRE(sonare_mastering_apply_processor("eq.equalizer", samples.data(), samples.size(), 22050,
                                             eq_params, 8, &eq_result) == SONARE_OK);
    REQUIRE(eq_result.samples != nullptr);
    REQUIRE(eq_result.length == samples.size());
    sonare_free_mastering_result(&eq_result);

    auto high_tone = generate_sine(8000.0f, 22050, 0.5f);
    SonareMasteringParam type_only_eq_params[] = {{"band0.type", 3.0}, {"band0.coeffMode", 1.0}};
    SonareMasteringResult type_only_eq{};
    REQUIRE(sonare_mastering_apply_processor("eq.equalizer", high_tone.data(), high_tone.size(),
                                             22050, type_only_eq_params, 2,
                                             &type_only_eq) == SONARE_OK);
    REQUIRE(type_only_eq.samples != nullptr);
    REQUIRE(max_abs(type_only_eq.samples, type_only_eq.length) <
            max_abs(high_tone.data(), high_tone.size()) * 0.6f);
    sonare_free_mastering_result(&type_only_eq);

    SonareMasteringParam left_eq_params[] = {{"band0.enabled", 1.0},
                                             {"band0.frequencyHz", 440.0},
                                             {"band0.gainDb", 12.0},
                                             {"band0.q", 1.0},
                                             {"band0.placement", 1.0}};
    SonareMasteringStereoResult left_eq{};
    REQUIRE(sonare_mastering_apply_processor_stereo("eq.equalizer", samples.data(), samples.data(),
                                                    samples.size(), 22050, left_eq_params, 5,
                                                    &left_eq) == SONARE_OK);
    REQUIRE(left_eq.left != nullptr);
    REQUIRE(left_eq.right != nullptr);
    REQUIRE(left_eq.length == samples.size());
    REQUIRE(max_abs(left_eq.left, left_eq.length) > max_abs(left_eq.right, left_eq.length) * 1.5f);
    sonare_free_mastering_stereo_result(&left_eq);

    SonareMasteringParam linear_eq_params[] = {{"phaseMode", 3.0},     {"resolution", 1.0},
                                               {"band0.enabled", 1.0}, {"band0.frequencyHz", 440.0},
                                               {"band0.gainDb", 3.0},  {"band0.q", 1.0}};
    SonareMasteringStereoResult linear_eq{};
    REQUIRE(sonare_mastering_apply_processor_stereo("eq.equalizer", samples.data(), samples.data(),
                                                    samples.size(), 22050, linear_eq_params, 6,
                                                    &linear_eq) == SONARE_OK);
    REQUIRE(linear_eq.latency_samples == 512);
    sonare_free_mastering_stereo_result(&linear_eq);
  }

  SECTION("stereo chain rejects non-finite samples like the mono path") {
    auto samples = generate_sine(440.0f, 22050, 0.3f);
    const char* overrides = R"({"loudness.targetLufs":-14})";
    SonareMasteringChainStereoResult bad{};
    auto nan_samples = samples;
    nan_samples[10] = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(sonare_master_audio_stereo(nullptr, nan_samples.data(), samples.data(), samples.size(),
                                       22050, overrides, nullptr,
                                       &bad) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_master_audio_stereo(nullptr, samples.data(), nan_samples.data(), samples.size(),
                                       22050, overrides, nullptr,
                                       &bad) == SONARE_ERROR_INVALID_PARAMETER);
    // Out-of-range sample rate is rejected too.
    REQUIRE(sonare_master_audio_stereo(nullptr, samples.data(), samples.data(), samples.size(), 0,
                                       overrides, nullptr, &bad) == SONARE_ERROR_INVALID_PARAMETER);

    SonareMasteringChainStereoResult ok{};
    REQUIRE(sonare_master_audio_stereo(nullptr, samples.data(), samples.data(), samples.size(),
                                       22050, "{}", nullptr, &ok) == SONARE_OK);
    sonare_free_mastering_chain_stereo_result(&ok);
  }

  SECTION("streaming mastering chain rejects non-finite blocks") {
    constexpr int kSampleRate = 48000;
    constexpr int kBlockSize = 128;

    SonareStreamingMasteringChain* mono_chain = nullptr;
    REQUIRE(create_chain_with_gain(nullptr, 0.0f, 0.0f, &mono_chain) == SONARE_OK);
    REQUIRE(mono_chain != nullptr);
    REQUIRE(sonare_streaming_mastering_chain_prepare(mono_chain, kSampleRate, kBlockSize, 1) ==
            SONARE_OK);

    std::vector<float> mono(kBlockSize, 0.0f);
    mono[7] = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(sonare_streaming_mastering_chain_process_mono(mono_chain, mono.data(), mono.size()) ==
            SONARE_ERROR_INVALID_PARAMETER);
    std::fill(mono.begin(), mono.end(), 0.0f);
    REQUIRE(sonare_streaming_mastering_chain_process_mono(mono_chain, mono.data(), mono.size()) ==
            SONARE_OK);
    sonare_streaming_mastering_chain_destroy(mono_chain);

    SonareStreamingMasteringChain* stereo_chain = nullptr;
    REQUIRE(create_chain_with_gain(nullptr, 0.0f, 0.0f, &stereo_chain) == SONARE_OK);
    REQUIRE(stereo_chain != nullptr);
    REQUIRE(sonare_streaming_mastering_chain_prepare(stereo_chain, kSampleRate, kBlockSize, 2) ==
            SONARE_OK);

    std::vector<float> left(kBlockSize, 0.0f);
    std::vector<float> right(kBlockSize, 0.0f);
    right[11] = std::numeric_limits<float>::infinity();
    REQUIRE(sonare_streaming_mastering_chain_process_stereo(stereo_chain, left.data(), right.data(),
                                                            left.size()) ==
            SONARE_ERROR_INVALID_PARAMETER);
    std::fill(right.begin(), right.end(), 0.0f);
    REQUIRE(sonare_streaming_mastering_chain_process_stereo(stereo_chain, left.data(), right.data(),
                                                            left.size()) == SONARE_OK);
    sonare_streaming_mastering_chain_destroy(stereo_chain);
  }

  SECTION("streaming mastering chain rejects an oversized block without reading it") {
    // The non-finite scan below runs over the caller's buffer before the core
    // sees it, so the block bound has to be enforced first: an oversized
    // num_samples must be refused without dereferencing a single sample past
    // the buffer. The buffers here are sized to exactly the prepared block, so
    // an unbounded scan reads out of bounds (ASan-visible). The observable
    // signal that the rejection happened at the boundary rather than inside the
    // core is the detailed-error channel: the boundary records its own
    // num_samples refusal, which the core's what() text would not match.
    constexpr int kSampleRate = 48000;
    constexpr int kBlockSize = 128;

    SonareStreamingMasteringChain* chain = nullptr;
    REQUIRE(create_chain_with_gain(nullptr, 0.0f, 0.0f, &chain) == SONARE_OK);
    REQUIRE(chain != nullptr);

    std::vector<float> mono(kBlockSize, 0.0f);
    REQUIRE(sonare_streaming_mastering_chain_prepare(chain, kSampleRate, kBlockSize, 1) ==
            SONARE_OK);
    REQUIRE(sonare_streaming_mastering_chain_process_mono(chain, mono.data(), mono.size()) ==
            SONARE_OK);
    REQUIRE(sonare_streaming_mastering_chain_process_mono(chain, mono.data(), mono.size() + 1) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(std::string(sonare_last_error_message()) ==
            "num_samples must be an integer in [0, 128]");
    sonare_streaming_mastering_chain_destroy(chain);

    // Never prepared: rejected as a state error, again without reading input.
    SonareStreamingMasteringChain* unprepared = nullptr;
    REQUIRE(create_chain_with_gain(nullptr, 0.0f, 0.0f, &unprepared) == SONARE_OK);
    REQUIRE(unprepared != nullptr);
    REQUIRE(sonare_streaming_mastering_chain_process_mono(unprepared, mono.data(), mono.size()) ==
            SONARE_ERROR_INVALID_STATE);
    REQUIRE(std::string(sonare_last_error_message()) == "the chain has not been prepared");
    sonare_streaming_mastering_chain_destroy(unprepared);

    SonareStreamingMasteringChain* stereo_chain = nullptr;
    REQUIRE(create_chain_with_gain(nullptr, 0.0f, 0.0f, &stereo_chain) == SONARE_OK);
    REQUIRE(stereo_chain != nullptr);
    REQUIRE(sonare_streaming_mastering_chain_prepare(stereo_chain, kSampleRate, kBlockSize, 2) ==
            SONARE_OK);
    std::vector<float> left(kBlockSize, 0.0f);
    std::vector<float> right(kBlockSize, 0.0f);
    REQUIRE(sonare_streaming_mastering_chain_process_stereo(stereo_chain, left.data(), right.data(),
                                                            left.size() + 1) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(std::string(sonare_last_error_message()) ==
            "num_samples must be an integer in [0, 128]");
    sonare_streaming_mastering_chain_destroy(stereo_chain);
  }

  SECTION("streaming mastering chain flush drains delayed samples once") {
    constexpr int kSampleRate = 48000;
    constexpr int kBlockSize = 64;
    const char* config = R"({"maximizer.truePeakLimiter.enabled":1})";
    SonareStreamingMasteringChain* chain = nullptr;
    REQUIRE(sonare_streaming_mastering_chain_create(config, nullptr, &chain) == SONARE_OK);
    REQUIRE(chain != nullptr);
    REQUIRE(sonare_streaming_mastering_chain_prepare(chain, kSampleRate, kBlockSize, 1) ==
            SONARE_OK);
    REQUIRE(sonare_streaming_mastering_chain_latency_samples(chain) > 0);

    std::vector<float> block(kBlockSize, 0.0f);
    block[0] = 0.5f;
    REQUIRE(sonare_streaming_mastering_chain_process_mono(chain, block.data(), block.size()) ==
            SONARE_OK);

    size_t written = 0;
    size_t total = 0;
    do {
      std::fill(block.begin(), block.end(), -1.0f);
      REQUIRE(sonare_streaming_mastering_chain_flush_mono(chain, block.data(), block.size(),
                                                          &written) == SONARE_OK);
      total += written;
    } while (written > 0);
    REQUIRE(total >= static_cast<size_t>(sonare_streaming_mastering_chain_latency_samples(chain)));
    REQUIRE(sonare_streaming_mastering_chain_flush_mono(chain, block.data(), block.size(),
                                                        &written) == SONARE_OK);
    REQUIRE(written == 0);
    sonare_streaming_mastering_chain_destroy(chain);
  }

  SECTION("named processor validation names the parameter by its key") {
    auto samples = generate_sine(440.0f, 22050, 0.5f);
    SonareMasteringParam params[] = {{"width", 3.5}};
    SonareMasteringStereoResult stereo{};

    REQUIRE(sonare_mastering_apply_processor_stereo("stereo.imager", samples.data(), samples.data(),
                                                    samples.size(), 22050, params, 1,
                                                    &stereo) == SONARE_ERROR_INVALID_PARAMETER);
    const char* msg = sonare_last_error_message();
    REQUIRE(msg != nullptr);
    REQUIRE(std::string(msg).find("width must be finite and in [0, 2]") != std::string::npos);
    sonare_free_mastering_stereo_result(&stereo);
  }

  SECTION("an audio validation failure replaces a stale detailed error message") {
    auto samples = generate_sine(440.0f, 22050, 0.5f);
    SonareMasteringParam params[] = {{"width", 3.5}};
    SonareMasteringStereoResult stereo{};

    REQUIRE(sonare_mastering_apply_processor_stereo("stereo.imager", samples.data(), samples.data(),
                                                    samples.size(), 22050, params, 1,
                                                    &stereo) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(std::strlen(sonare_last_error_message()) > 0);

    SonareMasteringResult mono{};
    REQUIRE(sonare_mastering_apply_processor("dynamics.compressor", nullptr, samples.size(), 22050,
                                             nullptr, 0, &mono) == SONARE_ERROR_INVALID_PARAMETER);
    const std::string message = sonare_last_error_message();
    CHECK(message.find("width") == std::string::npos);
    CHECK(message == "samples must be a non-empty buffer");
  }

  SECTION("applies pair processors and analyses") {
    auto source = generate_sine(440.0f, 44100, 0.25f);
    auto reference = generate_sine(880.0f, 44100, 0.25f);
    for (auto& sample : source) sample *= 0.18f;
    for (auto& sample : reference) sample *= 0.12f;

    SonareMasteringParam pair_params[] = {{"mix", 0.25}};
    SonareMasteringResult paired{};
    REQUIRE(sonare_mastering_apply_pair_processor("match.abCrossfade", source.data(), source.size(),
                                                  reference.data(), source.size(), 44100, 44100,
                                                  pair_params, 1, &paired) == SONARE_OK);
    REQUIRE(paired.samples != nullptr);
    REQUIRE(paired.length == source.size());
    sonare_free_mastering_result(&paired);

    char* pair_json = nullptr;
    REQUIRE(sonare_mastering_analyze_pair("match.referenceLoudness", source.data(), source.size(),
                                          reference.data(), source.size(), 44100, 44100, nullptr, 0,
                                          &pair_json) == SONARE_OK);
    REQUIRE(pair_json != nullptr);
    REQUIRE(std::strstr(pair_json, "sourceLufs") != nullptr);
    REQUIRE(std::strstr(pair_json, "referenceLufs") != nullptr);
    sonare_free_string(pair_json);

    char* stereo_json = nullptr;
    REQUIRE(sonare_mastering_analyze_stereo("stereo.monoCompatCheck", source.data(),
                                            reference.data(), source.size(), 44100, nullptr, 0,
                                            &stereo_json) == SONARE_OK);
    REQUIRE(stereo_json != nullptr);
    REQUIRE(std::strstr(stereo_json, "correlation") != nullptr);
    sonare_free_string(stereo_json);

    REQUIRE(std::strstr(sonare_mastering_pair_processor_names(), "match.abCrossfade") != nullptr);
    REQUIRE(std::strstr(sonare_mastering_pair_analysis_names(), "match.referenceLoudness") !=
            nullptr);
    REQUIRE(std::strstr(sonare_mastering_stereo_analysis_names(), "stereo.monoCompatCheck") !=
            nullptr);
  }

  SECTION("streaming preview is reachable through the C API") {
    auto samples = generate_sine(1000.0f, 48000, 1.0f);
    for (auto& sample : samples) sample *= 0.2f;
    SonareStreamingPlatform platforms[] = {{"Unit Test", 0.0f, -6.0f}};

    char* json = nullptr;
    REQUIRE(sonare_mastering_streaming_preview(samples.data(), samples.size(), 48000, platforms, 1,
                                               &json) == SONARE_OK);
    REQUIRE(json != nullptr);
    REQUIRE(std::strstr(json, "\"platforms\"") != nullptr);
    REQUIRE(std::strstr(json, "\"name\":\"Unit Test\"") != nullptr);
    REQUIRE(std::strstr(json, "\"normalizationGainDb\"") != nullptr);
    REQUIRE(std::strstr(json, "\"ceilingRisk\":true") != nullptr);
    sonare_free_string(json);

    json = nullptr;
    REQUIRE(sonare_mastering_streaming_preview(samples.data(), samples.size(), 48000, nullptr, 0,
                                               &json) == SONARE_OK);
    REQUIRE(json != nullptr);
    REQUIRE(std::strstr(json, "\"Spotify\"") != nullptr);
    sonare_free_string(json);
  }

  SECTION("assistant suggestion is reachable through the C API") {
    auto samples = generate_sine(220.0f, 48000, 3.0f);
    for (auto& sample : samples) sample *= 0.2f;
    SonareMasteringParam params[] = {{"targetLufs", -13.0}, {"ceilingDbtp", -0.8}};

    char* json = nullptr;
    REQUIRE(sonare_mastering_assistant_suggest(samples.data(), samples.size(), 48000, params, 2,
                                               &json) == SONARE_OK);
    REQUIRE(json != nullptr);
    REQUIRE(std::strstr(json, "\"chainConfig\"") != nullptr);
    REQUIRE(std::strstr(json, "\"explanation\"") != nullptr);
    REQUIRE(std::strstr(json, "\"loudness.targetLufs\":-13") != nullptr);
    REQUIRE(std::strstr(json, "\"loudness.ceilingDbtp\":-0.8") != nullptr);
    sonare_free_string(json);
  }

  SECTION("assistant suggestion follows the requested delivery target") {
    auto samples = generate_sine(220.0f, 48000, 3.0f);
    for (auto& sample : samples) sample *= 0.2f;

    const char* names = sonare_mastering_platform_names();
    REQUIRE(names != nullptr);
    REQUIRE(std::strstr(names, "broadcast") != nullptr);
    REQUIRE(std::strstr(names, "club") != nullptr);
    REQUIRE(sonare_mastering_platform_from_name("not-a-platform") == -1);
    REQUIRE(sonare_mastering_platform_from_name(nullptr) == -1);

    const int broadcast = sonare_mastering_platform_from_name("broadcast");
    REQUIRE(broadcast >= 0);
    SonareMasteringParam broadcast_params[] = {{"targetPlatform", static_cast<double>(broadcast)}};
    char* json = nullptr;
    REQUIRE(sonare_mastering_assistant_suggest(samples.data(), samples.size(), 48000,
                                               broadcast_params, 1, &json) == SONARE_OK);
    REQUIRE(json != nullptr);
    // Without the target the assistant returns the streaming default of -14.
    REQUIRE(std::strstr(json, "\"loudness.targetLufs\":-23") != nullptr);
    sonare_free_string(json);

    // Only a loud delivery format moves the ceiling: broadcast and podcast ask
    // for the ceiling the default already carries.
    const int club = sonare_mastering_platform_from_name("club");
    REQUIRE(club >= 0);
    SonareMasteringParam club_params[] = {{"targetPlatform", static_cast<double>(club)}};
    json = nullptr;
    REQUIRE(sonare_mastering_assistant_suggest(samples.data(), samples.size(), 48000, club_params,
                                               1, &json) == SONARE_OK);
    REQUIRE(json != nullptr);
    REQUIRE(std::strstr(json, "\"loudness.targetLufs\":-9") != nullptr);
    REQUIRE(std::strstr(json, "\"loudness.ceilingDbtp\":-0.3") != nullptr);
    sonare_free_string(json);

    // An index naming no target, and a fractional index, are rejected rather
    // than truncated toward a neighbouring target.
    SonareMasteringParam unknown[] = {{"targetPlatform", 4096.0}};
    json = nullptr;
    REQUIRE(sonare_mastering_assistant_suggest(samples.data(), samples.size(), 48000, unknown, 1,
                                               &json) == SONARE_ERROR_INVALID_PARAMETER);
    SonareMasteringParam fractional[] = {{"targetPlatform", static_cast<double>(broadcast) + 0.25}};
    REQUIRE(sonare_mastering_assistant_suggest(samples.data(), samples.size(), 48000, fractional, 1,
                                               &json) == SONARE_ERROR_INVALID_PARAMETER);
  }

  SECTION("assistant suggestion starts from the preset the caller names") {
    auto samples = generate_sine(220.0f, 48000, 3.0f);
    for (auto& sample : samples) sample *= 0.2f;

    REQUIRE(sonare_mastering_preset_from_name("not-a-preset") == -1);
    REQUIRE(sonare_mastering_preset_from_name(nullptr) == -1);

    const int classical = sonare_mastering_preset_from_name("classical");
    REQUIRE(classical >= 0);
    SonareMasteringParam classical_params[] = {{"preset", static_cast<double>(classical)}};
    char* json = nullptr;
    REQUIRE(sonare_mastering_assistant_suggest(samples.data(), samples.size(), 48000,
                                               classical_params, 1, &json) == SONARE_OK);
    REQUIRE(json != nullptr);
    REQUIRE(std::strstr(json, "base preset: classical") != nullptr);
    sonare_free_string(json);

    json = nullptr;
    REQUIRE(sonare_mastering_assistant_suggest(samples.data(), samples.size(), 48000, nullptr, 0,
                                               &json) == SONARE_OK);
    REQUIRE(json != nullptr);
    REQUIRE(std::strstr(json, "base preset: streaming") != nullptr);
    sonare_free_string(json);

    // A restoration preset leaves level alone, which the suggestion never does.
    const int vinyl = sonare_mastering_preset_from_name("vinyl");
    REQUIRE(vinyl >= 0);
    SonareMasteringParam restoration[] = {{"preset", static_cast<double>(vinyl)}};
    json = nullptr;
    REQUIRE(sonare_mastering_assistant_suggest(samples.data(), samples.size(), 48000, restoration,
                                               1, &json) == SONARE_ERROR_INVALID_PARAMETER);
    SonareMasteringParam unknown[] = {{"preset", 4096.0}};
    REQUIRE(sonare_mastering_assistant_suggest(samples.data(), samples.size(), 48000, unknown, 1,
                                               &json) == SONARE_ERROR_INVALID_PARAMETER);
    SonareMasteringParam fractional[] = {{"preset", static_cast<double>(classical) + 0.5}};
    REQUIRE(sonare_mastering_assistant_suggest(samples.data(), samples.size(), 48000, fractional, 1,
                                               &json) == SONARE_ERROR_INVALID_PARAMETER);
  }

  SECTION("assistant audio profile is reachable through the C API") {
    auto samples = generate_sine(330.0f, 48000, 2.0f);
    for (auto& sample : samples) sample *= 0.2f;
    SonareMasteringParam params[] = {{"nFft", 1024.0}, {"hopLength", 256.0}};

    char* json = nullptr;
    REQUIRE(sonare_mastering_audio_profile(samples.data(), samples.size(), 48000, params, 2,
                                           &json) == SONARE_OK);
    REQUIRE(json != nullptr);
    REQUIRE(std::strstr(json, "\"durationSec\"") != nullptr);
    REQUIRE(std::strstr(json, "\"loudness\"") != nullptr);
    REQUIRE(std::strstr(json, "\"integratedLufs\"") != nullptr);
    REQUIRE(std::strstr(json, "\"spectral\"") != nullptr);
    REQUIRE(std::strstr(json, "\"centroidHz\"") != nullptr);
    REQUIRE(std::strstr(json, "\"dynamics\"") != nullptr);
    sonare_free_string(json);
  }

  SECTION("defect detection is reachable through the C API and stays off by default") {
    // The defects block is left out unless a param asks for detection, which is
    // what separates "nothing looked" from "nothing there".
    auto samples = generate_sine(330.0f, 48000, 2.0f);
    for (auto& sample : samples) sample *= 0.2f;
    for (size_t index = 4096; index + 1 < samples.size(); index += 4096) {
      samples[index] = 0.9f;
    }

    auto profile_of = [&samples](const SonareMasteringParam* params, size_t count) {
      char* json = nullptr;
      REQUIRE(sonare_mastering_audio_profile(samples.data(), samples.size(), 48000, params, count,
                                             &json) == SONARE_OK);
      auto root = sonare::util::json::parse(json);
      sonare_free_string(json);
      return root;
    };

    const auto unasked = profile_of(nullptr, 0);
    REQUIRE(unasked.find("defects") == nullptr);

    const SonareMasteringParam params[] = {{"detectDefects", 1.0}};
    const auto asked = profile_of(params, 1);
    const auto* defects = asked.find("defects");
    REQUIRE(defects != nullptr);
    REQUIRE(defects->find("click")->find("count")->as_number() > 0.0);
  }

  SECTION("stereo analysis entry points measure the pair, not a downmix") {
    auto left = generate_sine(1000.0f, 48000, 4.0f);
    auto right = generate_sine(1731.0f, 48000, 4.0f);
    for (auto& sample : left) sample *= 0.2f;
    for (auto& sample : right) sample *= 0.2f;
    std::vector<float> downmix(left.size());
    for (size_t index = 0; index < left.size(); ++index) {
      downmix[index] = 0.5f * (left[index] + right[index]);
    }

    auto integrated_lufs = [](const char* json) {
      const auto root = sonare::util::json::parse(json);
      const auto* platforms = root.find("platforms");
      REQUIRE(platforms != nullptr);
      return platforms->as_array().at(0).find("integratedLufs")->as_number();
    };

    char* stereo_json = nullptr;
    REQUIRE(sonare_mastering_streaming_preview_stereo(left.data(), right.data(), left.size(), 48000,
                                                      nullptr, 0, &stereo_json) == SONARE_OK);
    char* mono_json = nullptr;
    REQUIRE(sonare_mastering_streaming_preview(downmix.data(), downmix.size(), 48000, nullptr, 0,
                                               &mono_json) == SONARE_OK);
    REQUIRE(std::strstr(stereo_json, "\"Spotify\"") != nullptr);
    // BS.1770 sums the channel powers; the downmix quarters them, so the pair
    // reads 6.02 dB above what a mono caller can measure.
    REQUIRE(integrated_lufs(stereo_json) - integrated_lufs(mono_json) > 5.5);
    REQUIRE(integrated_lufs(stereo_json) - integrated_lufs(mono_json) < 6.5);
    sonare_free_string(stereo_json);
    sonare_free_string(mono_json);

    SonareMasteringParam params[] = {{"nFft", 1024.0}, {"hopLength", 256.0}};
    char* profile_json = nullptr;
    REQUIRE(sonare_mastering_audio_profile_stereo(left.data(), right.data(), left.size(), 48000,
                                                  params, 2, &profile_json) == SONARE_OK);
    REQUIRE(std::strstr(profile_json, "\"integratedLufs\"") != nullptr);
    REQUIRE(std::strstr(profile_json, "\"centroidHz\"") != nullptr);
    sonare_free_string(profile_json);

    char* suggest_json = nullptr;
    REQUIRE(sonare_mastering_assistant_suggest_stereo(left.data(), right.data(), left.size(), 48000,
                                                      nullptr, 0, &suggest_json) == SONARE_OK);
    REQUIRE(std::strstr(suggest_json, "\"chainConfig\"") != nullptr);
    REQUIRE(std::strstr(suggest_json, "\"explanation\"") != nullptr);
    sonare_free_string(suggest_json);

    float stereo_crest = 0.0f;
    float mono_crest = 0.0f;
    REQUIRE(sonare_metering_crest_factor_db_stereo(left.data(), right.data(), left.size(), 48000,
                                                   &stereo_crest) == SONARE_OK);
    REQUIRE(sonare_metering_crest_factor_db(downmix.data(), downmix.size(), 48000, &mono_crest) ==
            SONARE_OK);
    REQUIRE(std::isfinite(stereo_crest));
    REQUIRE(std::isfinite(mono_crest));
  }

  SECTION("stereo analysis entry points reject invalid input") {
    auto left = generate_sine(440.0f, 48000, 0.25f);
    auto right = generate_sine(660.0f, 48000, 0.25f);
    char* json = nullptr;
    float value = 0.0f;

    REQUIRE(sonare_mastering_streaming_preview_stereo(left.data(), right.data(), left.size(), 48000,
                                                      nullptr, 0,
                                                      nullptr) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_mastering_streaming_preview_stereo(nullptr, right.data(), left.size(), 48000,
                                                      nullptr, 0,
                                                      &json) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_mastering_streaming_preview_stereo(left.data(), nullptr, left.size(), 48000,
                                                      nullptr, 0,
                                                      &json) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_mastering_streaming_preview_stereo(left.data(), right.data(), left.size(), 0,
                                                      nullptr, 0,
                                                      &json) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_mastering_audio_profile_stereo(nullptr, right.data(), left.size(), 48000,
                                                  nullptr, 0,
                                                  &json) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_mastering_assistant_suggest_stereo(left.data(), nullptr, left.size(), 48000,
                                                      nullptr, 0,
                                                      &json) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_metering_crest_factor_db_stereo(left.data(), right.data(), left.size(), 48000,
                                                   nullptr) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_metering_crest_factor_db_stereo(nullptr, right.data(), left.size(), 48000,
                                                   &value) == SONARE_ERROR_INVALID_PARAMETER);
  }

  SECTION("all listed processors execute through the shared stereo entrypoint") {
    auto left = generate_sine(440.0f, 44100, 0.25f);
    auto right = generate_sine(660.0f, 44100, 0.25f);
    for (auto& sample : left) sample *= 0.18f;
    for (auto& sample : right) sample *= 0.12f;

    const auto names = split_lines(sonare_mastering_processor_names());
    REQUIRE_FALSE(names.empty());
    for (const auto& name : names) {
      INFO("processor: " << name);
      SonareMasteringStereoResult result{};
      REQUIRE(sonare_mastering_apply_processor_stereo(name.c_str(), left.data(), right.data(),
                                                      left.size(), 44100, nullptr, 0,
                                                      &result) == SONARE_OK);
      REQUIRE(result.left != nullptr);
      REQUIRE(result.right != nullptr);
      if (name == "repair.trimSilence") {
        REQUIRE(result.length <= left.size());
        REQUIRE(result.length > 0);
      } else {
        REQUIRE(result.length == left.size());
      }
      REQUIRE(std::isfinite(result.output_lufs));
      sonare_free_mastering_stereo_result(&result);
    }
  }

  SECTION("all listed pair processors and analyses execute") {
    auto source = generate_sine(440.0f, 44100, 0.25f);
    auto reference = generate_sine(880.0f, 44100, 0.25f);
    for (auto& sample : source) sample *= 0.18f;
    for (auto& sample : reference) sample *= 0.12f;

    const auto processors = split_lines(sonare_mastering_pair_processor_names());
    REQUIRE_FALSE(processors.empty());
    for (const auto& name : processors) {
      INFO("pair processor: " << name);
      SonareMasteringResult result{};
      REQUIRE(sonare_mastering_apply_pair_processor(name.c_str(), source.data(), source.size(),
                                                    reference.data(), source.size(), 44100, 44100,
                                                    nullptr, 0, &result) == SONARE_OK);
      REQUIRE(result.samples != nullptr);
      REQUIRE(result.length == source.size());
      sonare_free_mastering_result(&result);
    }

    const auto pair_analyses = split_lines(sonare_mastering_pair_analysis_names());
    REQUIRE_FALSE(pair_analyses.empty());
    for (const auto& name : pair_analyses) {
      INFO("pair analysis: " << name);
      // Only the log-band analysis reads the band ceiling; the others refuse it.
      SonareMasteringParam params[] = {{"highHz", 18000.0}};
      const size_t param_count = name == "match.tonalBalanceLogBands" ? 1 : 0;
      char* json = nullptr;
      REQUIRE(sonare_mastering_analyze_pair(name.c_str(), source.data(), source.size(),
                                            reference.data(), source.size(), 44100, 44100, params,
                                            param_count, &json) == SONARE_OK);
      REQUIRE(json != nullptr);
      REQUIRE(std::strlen(json) > 2);
      sonare_free_string(json);
    }

    const auto stereo_analyses = split_lines(sonare_mastering_stereo_analysis_names());
    REQUIRE_FALSE(stereo_analyses.empty());
    for (const auto& name : stereo_analyses) {
      INFO("stereo analysis: " << name);
      SonareMasteringParam params[] = {{"highHz", 18000.0}};
      const size_t param_count = name == "stereo.monoCompatCheckLogBands" ? 1 : 0;
      char* json = nullptr;
      REQUIRE(sonare_mastering_analyze_stereo(name.c_str(), source.data(), reference.data(),
                                              source.size(), 44100, params, param_count,
                                              &json) == SONARE_OK);
      REQUIRE(json != nullptr);
      REQUIRE(std::strlen(json) > 2);
      sonare_free_string(json);
    }
  }
}

TEST_CASE("mastering profile rescale relations use C caller names",
          "[c_api][mastering][rescale-boundary]") {
  constexpr int kHighRate = 96000;
  constexpr int kReferenceRate = 48000;
  constexpr int kHopPastHalfInt = INT_MAX / 2 + 1;
  const std::array<float, 1> samples{0.125f};

  const auto check_refusal = [&](bool stereo, const char* key, double value,
                                 const char* expected_message) {
    const SonareMasteringParam params[] = {{key, value}};
    char sentinel = 'x';
    char* json = &sentinel;
    const SonareError error =
        stereo ? sonare_mastering_audio_profile_stereo(samples.data(), samples.data(),
                                                       samples.size(), kHighRate, params, 1, &json)
               : sonare_mastering_audio_profile(samples.data(), samples.size(), kHighRate, params,
                                                1, &json);
    CHECK(error == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(std::string(sonare_last_error_message()) == expected_message);
    CHECKED_IF(sonare_last_refusal_subject_count() == 2) {
      CHECK(std::string(sonare_last_refusal_subject(0)) == std::string("params.") + key);
      CHECK(std::string(sonare_last_refusal_subject(1)) == "sample_rate");
    }
    CHECK(json == nullptr);
    if (json != nullptr && json != &sentinel) sonare_free_string(json);
  };

  SECTION("mono and stereo refuse an oversized rescaled FFT under nFft") {
    const std::string message = "params.nFft rescaled to sample_rate must fit the largest FFT size";
    check_refusal(false, "nFft", sonare::kMaxStftNFft, message.c_str());
    check_refusal(true, "nFft", sonare::kMaxStftNFft, message.c_str());
  }

  SECTION("mono and stereo refuse an oversized rescaled hop under hopLength") {
    const std::string message =
        "params.hopLength rescaled to sample_rate must fit the largest hop length";
    check_refusal(false, "hopLength", kHopPastHalfInt, message.c_str());
    check_refusal(true, "hopLength", kHopPastHalfInt, message.c_str());
  }

  SECTION("the largest reference windows remain accepted at their reference rate") {
    const SonareMasteringParam params[] = {
        {"nFft", static_cast<double>(sonare::kMaxStftNFft)},
        {"hopLength", static_cast<double>(kHopPastHalfInt)},
    };
    char* mono_json = nullptr;
    REQUIRE(sonare_mastering_audio_profile(samples.data(), samples.size(), kReferenceRate, params,
                                           2, &mono_json) == SONARE_OK);
    REQUIRE(mono_json != nullptr);
    sonare_free_string(mono_json);

    char* stereo_json = nullptr;
    REQUIRE(sonare_mastering_audio_profile_stereo(samples.data(), samples.data(), samples.size(),
                                                  kReferenceRate, params, 2,
                                                  &stereo_json) == SONARE_OK);
    REQUIRE(stereo_json != nullptr);
    sonare_free_string(stereo_json);
  }
}

TEST_CASE("mastering profile refuses an odd caller nFft before the rescale at every rate",
          "[c_api][mastering][rescale-boundary]") {
  const std::array<float, 1> samples{0.125f};
  const SonareMasteringParam params[] = {{"nFft", 1023.0}};
  for (const int rate : {48000, 96000}) {
    for (const bool stereo : {false, true}) {
      CAPTURE(rate, stereo);
      char sentinel = 'x';
      char* json = &sentinel;
      const SonareError error =
          stereo ? sonare_mastering_audio_profile_stereo(samples.data(), samples.data(),
                                                         samples.size(), rate, params, 1, &json)
                 : sonare_mastering_audio_profile(samples.data(), samples.size(), rate, params, 1,
                                                  &json);
      CHECK(error == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(std::string(sonare_last_error_message()) ==
            "params.nFft must be an even integer in [2, 524288]");
      CHECKED_IF(sonare_last_refusal_subject_count() == 1) {
        CHECK(std::string(sonare_last_refusal_subject(0)) == "params.nFft");
      }
      CHECK(json == nullptr);
      if (json != nullptr && json != &sentinel) sonare_free_string(json);
    }
  }
}

TEST_CASE("band_json exceeding the JSON byte budget is refused, not parsed",
          "[c_api][mastering][eq][resource]") {
  using sonare::c_api::parse_eq_band_json;

  // One JSON string value past the 64 MiB band_json budget. The refusal has to
  // come from the byte precheck, not from the parser walking a document this
  // size into json::Value nodes first.
  const std::string oversized =
      "{\"pad\": \"" + std::string(64u * 1024u * 1024u + 1024u, 'a') + "\"}";
  REQUIRE_THROWS_WITH(parse_eq_band_json(oversized.c_str()),
                      Catch::Matchers::ContainsSubstring("byte budget"));

  // An ordinary band still parses, so the refusal above is the size and not
  // some other change to band_json handling.
  const auto ordinary = parse_eq_band_json(R"({"type":"peak","frequencyHz":1000})");
  REQUIRE(ordinary.frequency_hz == Catch::Approx(1000.0));
}

TEST_CASE("sonare_eq_set_band reads detectorDelayMs and refuses its earlier lookaheadMs spelling",
          "[c_api][mastering][eq]") {
  using Catch::Matchers::ContainsSubstring;
  using sonare::c_api::parse_eq_band_json;

  const auto with_new =
      parse_eq_band_json(R"({"type":"peak","dynamic":true,"detectorDelayMs":12})");
  REQUIRE(with_new.dyn.detector_delay_ms == 12.0f);

  REQUIRE_THROWS_WITH(parse_eq_band_json(R"({"type":"peak","dynamic":true,"lookaheadMs":8})"),
                      unknown_eq_band_key("lookaheadMs"));
  REQUIRE_THROWS_WITH(parse_eq_band_json(R"({"type":"peak","dynamic":true,"lookahead_ms":6})"),
                      unknown_eq_band_key("lookahead_ms"));
  REQUIRE_THROWS_WITH(
      parse_eq_band_json(R"({"type":"peak","dynamic":true,"lookaheadMs":8,"detectorDelayMs":12})"),
      unknown_eq_band_key("lookaheadMs"));

  SonareEq* eq = nullptr;
  REQUIRE(sonare_eq_create(48000, 512, &eq) == SONARE_OK);
  REQUIRE(eq != nullptr);
  REQUIRE(sonare_eq_set_band(eq, 0, "{\"type\":\"peak\",\"dynamic\":true,\"detectorDelayMs\":8}") ==
          SONARE_OK);
  REQUIRE(sonare_eq_set_band(eq, 0, "{\"type\":\"peak\",\"dynamic\":true,\"lookaheadMs\":8}") ==
          SONARE_ERROR_INVALID_PARAMETER);
  sonare_eq_destroy(eq);
}

TEST_CASE(
    "sonare_eq_set_band refuses earlier snake_case keys, numeric booleans and non-lowerCamel "
    "tokens",
    "[c_api][mastering][eq]") {
  using Catch::Matchers::ContainsSubstring;
  using sonare::c_api::parse_eq_band_json;

  const std::pair<const char*, const char*> earlier_keys[] = {
      {R"({"frequency_hz":1000})", "frequency_hz"},
      {R"({"gain_db":3})", "gain_db"},
      {R"({"coeff_mode":"rbj"})", "coeff_mode"},
      {R"({"slope_db_oct":12})", "slope_db_oct"},
      {R"({"proportional_q":true})", "proportional_q"},
      {R"({"proportional_q_strength":0.1})", "proportional_q_strength"},
      {R"({"threshold_db":-20})", "threshold_db"},
      {R"({"auto_threshold":true})", "auto_threshold"},
      {R"({"range_db":-6})", "range_db"},
      {R"({"attack_ms":5})", "attack_ms"},
      {R"({"release_ms":50})", "release_ms"},
      {R"({"detector_delay_ms":5})", "detector_delay_ms"},
      {R"({"sidechain_freq_hz":100})", "sidechain_freq_hz"},
      {R"({"sidechain_q":1})", "sidechain_q"},
      {R"({"external_sidechain":true})", "external_sidechain"},
      {R"({"dyn_enabled":true})", "dyn_enabled"},
      {R"({"dynEnabled":true})", "dynEnabled"},
  };
  for (const auto& [json, key] : earlier_keys) {
    INFO(json);
    REQUIRE_THROWS_WITH(parse_eq_band_json(json), unknown_eq_band_key(key));
  }

  REQUIRE_THROWS_WITH(parse_eq_band_json(R"({"enabled":1})"),
                      ContainsSubstring("enabled must be a boolean"));
  REQUIRE_THROWS_WITH(parse_eq_band_json(R"({"dynamic":1})"),
                      ContainsSubstring("dynamic must be a boolean"));

  const char* earlier_tokens[] = {
      R"({"type":"Peak"})",     R"({"type":"Bell"})",         R"({"type":"bell"})",
      R"({"type":"HighCut"})",  R"({"type":"lowCut"})",       R"({"type":"LowShelf"})",
      R"({"coeffMode":"Rbj"})", R"({"coeffMode":"RBJ"})",     R"({"coeffMode":"Vicanek"})",
      R"({"placement":"Mid"})", R"({"phase":"ZeroLatency"})", R"({"phase":"LinearPhase"})",
  };
  for (const char* json : earlier_tokens) {
    INFO(json);
    REQUIRE_THROWS_WITH(parse_eq_band_json(json), ContainsSubstring("must be one of "));
  }
  REQUIRE_THROWS_WITH(parse_eq_band_json(R"({"type":"Bell"})"),
                      ContainsSubstring("peak, lowShelf, highShelf, lowPass, highPass, bandPass"));

  const auto lower = parse_eq_band_json(
      R"({"type":"lowShelf","coeffMode":"vicanek","placement":"mid","phase":"linearPhase"})");
  REQUIRE(lower.type == sonare::mastering::eq::EqBandType::LowShelf);
  REQUIRE(lower.coeff_mode == sonare::mastering::eq::BiquadCoeffMode::Vicanek);
  REQUIRE(lower.placement == sonare::mastering::eq::StereoPlacement::Mid);
  REQUIRE(lower.phase == sonare::mastering::eq::PhaseMode::LinearPhase);
}

TEST_CASE("sonare_mastering name getters return a stable pointer across calls",
          "[c_api][mastering]") {
  // The header promises the returned pointer stays valid across later API calls
  // on the thread. Immutable thread-local initialization keeps even an empty
  // name cache from being recomputed or reassigned on later calls.
  REQUIRE(sonare_mastering_processor_names() == sonare_mastering_processor_names());
  REQUIRE(sonare_mastering_pair_processor_names() == sonare_mastering_pair_processor_names());
  REQUIRE(sonare_mastering_pair_analysis_names() == sonare_mastering_pair_analysis_names());
  REQUIRE(sonare_mastering_stereo_analysis_names() == sonare_mastering_stereo_analysis_names());
  REQUIRE(sonare_mastering_insert_names() == sonare_mastering_insert_names());
  REQUIRE(sonare_mastering_preset_names() == sonare_mastering_preset_names());
  const char* presets = sonare_mastering_preset_names();
  REQUIRE(presets != nullptr);
  REQUIRE(std::strlen(presets) > 0);
  const std::string catalog = sonare_test::c_string(sonare_mastering_processor_catalog);
  REQUIRE(catalog.find("\"latencySamples\":") != std::string::npos);
  REQUIRE(catalog.find("\"tailSamples\":") != std::string::npos);
  REQUIRE(catalog.find("\"realtimeCost\":") != std::string::npos);
}

TEST_CASE("sonare_mastering_amp_preset_catalog reports each rig's resolved config",
          "[c_api][mastering]") {
  namespace sat = sonare::mastering::saturation;
  const std::string raw = sonare_test::c_string(sonare_mastering_amp_preset_catalog);
  const auto catalog = sonare::util::json::parse_strict(raw);
  const auto names = sat::amp_preset_names();
  REQUIRE(catalog.as_array().size() == names.size());
  for (size_t i = 0; i < names.size(); ++i) {
    const auto& entry = catalog[i];
    const sat::AmpSimConfig config = sat::amp_preset_config(static_cast<sat::AmpPreset>(i));
    REQUIRE(entry["index"].as_number() == static_cast<double>(i));
    REQUIRE(entry["name"].as_string() == names[i]);
    const auto& params = entry["params"];
    REQUIRE(params["drive"].as_number() == static_cast<double>(config.drive));
    REQUIRE(params["bassDb"].as_number() == static_cast<double>(config.bass_db));
    REQUIRE(params["ampModel"].as_string() ==
            sonare::mastering::api::detail::enum_choice_name(config.amp_model));
    REQUIRE(params["powerTube"].as_string() ==
            sonare::mastering::api::detail::enum_choice_name(config.power_tube));
    REQUIRE(params["preampStages"].as_number() == static_cast<double>(config.preamp_stages));
    REQUIRE(params["cab"].as_bool() == config.cab);
    REQUIRE(params["micBInvert"].as_bool() == config.mic_b_invert);
  }
}

TEST_CASE("sonare_capability_catalog_json aggregates processors and presets",
          "[c_api][mastering]") {
  const std::string json = sonare_test::c_string(sonare_capability_catalog_json);
  const auto catalog = sonare::util::json::parse_strict(json);

  REQUIRE(catalog["version"].as_string() == sonare_version());
  REQUIRE(catalog["abi"]["project"].as_int() == SONARE_PROJECT_ABI_VERSION);
  REQUIRE(catalog["abi"]["engine"].as_int() == static_cast<int>(sonare_engine_abi_version()));
  REQUIRE(catalog["processors"].is_array());
  REQUIRE_FALSE(catalog["processors"].as_array().empty());
  REQUIRE(catalog["presets"].is_object());
  for (const char* name : {"mastering", "synth", "mixingScene", "voiceChanger"}) {
    REQUIRE(catalog["presets"].contains(name));
    REQUIRE(catalog["presets"][name].is_array());
  }

  const auto processor = std::find_if(
      catalog["processors"].as_array().begin(), catalog["processors"].as_array().end(),
      [](const auto& entry) { return entry["id"].as_string() == "dynamics.compressor"; });
  REQUIRE(processor != catalog["processors"].as_array().end());
  REQUIRE((*processor)["category"].as_string() == "dynamics");
  REQUIRE((*processor)["params"].is_array());
  REQUIRE_FALSE((*processor)["params"].as_array().empty());
  const auto& param = (*processor)["params"][0];
  REQUIRE(param.contains("name"));
  REQUIRE(param.contains("type"));
  REQUIRE(param.contains("min"));
  REQUIRE(param.contains("max"));
  REQUIRE(param.contains("default"));
  REQUIRE(param.contains("unit"));
}

TEST_CASE("sonare_capability_catalog_json exposes masteringPresets", "[c_api][mastering]") {
  const std::string json = sonare_test::c_string(sonare_capability_catalog_json);
  const auto catalog = sonare::util::json::parse_strict(json);
  REQUIRE(catalog["masteringPresets"].is_array());
  const auto& entries = catalog["masteringPresets"].as_array();
  REQUIRE(entries.size() == 30);

  std::size_t restoration_count = 0;
  for (const auto& entry : entries) {
    REQUIRE(entry.contains("name"));
    REQUIRE(entry.contains("kind"));
    const auto& kind = entry["kind"].as_string();
    REQUIRE((kind == "mastering" || kind == "restoration"));
    const bool is_restoration = kind == "restoration";
    if (is_restoration) ++restoration_count;
    for (const char* key : {"targetLufs", "truePeakCeilingDbtp", "maxLimiterGainReductionDb"}) {
      const auto* value = entry.find(key);
      REQUIRE(value != nullptr);
      REQUIRE(value->is_null() == is_restoration);
    }
  }
  REQUIRE(restoration_count == 5);
}

TEST_CASE("sonare_mastering_preset_params_json returns each preset's chain config",
          "[c_api][mastering]") {
  char* json = nullptr;
  REQUIRE(sonare_mastering_preset_params_json("pop", &json) == SONARE_OK);
  REQUIRE(json != nullptr);
  const auto root = sonare::util::json::parse_strict(json);
  REQUIRE(root["version"].as_int() == 2);
  REQUIRE(root["params"].contains("loudness.enabled"));
  REQUIRE(root["params"]["loudness.enabled"].as_bool());
  REQUIRE(root["params"]["loudness.targetLufs"].as_number() == -14.0);
  sonare_free_string(json);

  json = nullptr;
  REQUIRE(sonare_mastering_preset_params_json("vinyl", &json) == SONARE_OK);
  REQUIRE(json != nullptr);
  const auto vinyl_root = sonare::util::json::parse_strict(json);
  REQUIRE(vinyl_root["params"]["loudness.enabled"].as_bool() == false);
  sonare_free_string(json);

  json = nullptr;
  REQUIRE(sonare_mastering_preset_params_json("not-a-real-preset", &json) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(json == nullptr);

  json = nullptr;
  REQUIRE(sonare_mastering_preset_params_json(nullptr, &json) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(json == nullptr);
}

TEST_CASE("sonare_mastering_chain_config_from_json returns a document in canonical form",
          "[c_api][mastering]") {
  char* preset_json = nullptr;
  REQUIRE(sonare_mastering_preset_params_json("pop", &preset_json) == SONARE_OK);
  char* json = nullptr;
  REQUIRE(sonare_mastering_chain_config_from_json(preset_json, &json) == SONARE_OK);
  REQUIRE(json != nullptr);
  REQUIRE(std::string(json) == std::string(preset_json));
  sonare_free_string(json);
  sonare_free_string(preset_json);

  json = nullptr;
  REQUIRE(sonare_mastering_chain_config_from_json(
              R"({"version":2,"params":{"loudness.targetLufs":-9}})", &json) == SONARE_OK);
  REQUIRE(sonare::util::json::parse_strict(json)["params"]["loudness.targetLufs"].as_number() ==
          -9.0);
  sonare_free_string(json);
}

TEST_CASE("sonare_mastering_chain_config_from_json refuses a document as InvalidFormat",
          "[c_api][mastering]") {
  const char* refused[] = {
      "{",
      R"({"version":3,"params":{"loudness.targetLufs":-9}})",
      R"({"version":2,"params":{"loudness.bogusKey":1}})",
      R"({"version":2,"params":{"eq.tiltDb":1}})",
  };
  for (const char* document : refused) {
    CAPTURE(document);
    char* json = nullptr;
    REQUIRE(sonare_mastering_chain_config_from_json(document, &json) ==
            SONARE_ERROR_INVALID_FORMAT);
    REQUIRE(json == nullptr);
  }
  char* json = nullptr;
  REQUIRE(sonare_mastering_chain_config_from_json(R"({"version":2,"params":{"eq.tiltDb":1}})",
                                                  &json) == SONARE_ERROR_INVALID_FORMAT);
  REQUIRE(std::string(sonare_last_error_message()) ==
          "unknown key params.eq.tiltDb (expected " +
              sonare::mastering::api::chain_expected_keys() + ")");
  REQUIRE(sonare_mastering_chain_config_from_json(nullptr, &json) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(json == nullptr);
}

TEST_CASE("the capability catalog schema list matches what the writer emits",
          "[c_api][mastering][catalog]") {
  const std::string json = sonare_test::c_string(sonare_capability_catalog_json);
  const auto actual = sonare::test::schema_paths_of(json);
  const auto& expected_paths = sonare_c_mastering_detail::capability_catalog_schema_paths();
  const std::set<std::string> expected(expected_paths.begin(), expected_paths.end());
  REQUIRE(actual == expected);

  // The processors interior is the processor catalog schema under a prefix.
  // Both lists are written out literally so a reader outside this language can
  // parse them, which is exactly what lets the two copies drift.
  std::set<std::string> prefixed;
  for (const auto& path : sonare::mastering::api::processor_catalog_schema_paths()) {
    prefixed.insert("processors" + path);
  }
  std::set<std::string> interior;
  for (const auto& path : expected) {
    if (path.rfind("processors[]", 0) == 0) interior.insert(path);
  }
  REQUIRE(interior == prefixed);
}

TEST_CASE("the capability catalog's chain lists bound the multiband lists", "[c_api][mastering]") {
  namespace api = sonare::mastering::api;
  const auto catalog =
      sonare::util::json::parse_strict(sonare_test::c_string(sonare_capability_catalog_json));
  const auto& chain = catalog["chain"];
  REQUIRE(chain.find("aliases") == nullptr);

  const auto& lists = chain["lists"].as_array();
  REQUIRE(lists.size() == 3);
  REQUIRE(lists[0]["minItems"].as_int() == static_cast<int>(api::kMinMultibandBands - 1));
  REQUIRE(lists[0]["maxItems"].as_int() == static_cast<int>(api::kMaxMultibandBands - 1));
  REQUIRE(lists[1]["minItems"].as_int() == static_cast<int>(api::kMinMultibandBands));
  REQUIRE(lists[1]["maxItems"].as_int() == static_cast<int>(api::kMaxMultibandBands));
  REQUIRE(lists[2]["key"].as_string() == "dynamics.multibandComp.cutoff{i}Hz");
  REQUIRE(lists[2]["minItems"].as_int() == static_cast<int>(api::kMinMultibandBands - 1));
  REQUIRE(lists[2]["maxItems"].as_int() == static_cast<int>(api::kMaxMultibandBands - 1));
}

TEST_CASE("the capability catalog's chain-only params are measured through the chain",
          "[c_api][mastering]") {
  const auto catalog =
      sonare::util::json::parse_strict(sonare_test::c_string(sonare_capability_catalog_json));
  const auto& chain = catalog["chain"];
  const auto find = [&](const std::string& name) -> const sonare::util::json::Value& {
    for (const auto& param : chain["params"].as_array()) {
      if (param["name"].as_string() == name) return param;
    }
    FAIL("no chain param " << name);
    return chain;
  };
  REQUIRE(chain["stages"].as_array().size() == 18);
  for (const auto& stage : chain["stages"].as_array()) {
    const auto& enabled = find(stage["enabledKey"].as_string());
    REQUIRE(enabled["type"].as_string() == "boolean");
    REQUIRE(enabled["default"].is_bool());
    REQUIRE_FALSE(enabled["default"].as_bool());
  }
  // Each bound below is the chain's own refusal, not a value written beside it.
  const auto& oversample = find("loudness.truePeakOversample");
  REQUIRE(oversample["choices"].as_array().size() == 5);
  REQUIRE(find("loudness.ceilingDbtp")["max"].as_number() == 0.0);
  REQUIRE(find("loudness.maxLimiterGainReductionDb")["min"].as_number() == 0.0);
  REQUIRE(find("loudness.targetLufs")["unit"].as_string() == "LUFS");
  const auto& fir = find("dynamics.multibandComp.crossover.firKernelSize");
  REQUIRE(fir["min"].as_number() == 1.0);
  REQUIRE(fir["max"].as_number() == static_cast<double>(sonare::mastering::api::kMaxFirKernelSize));
  const auto& cutoff = find("dynamics.multibandComp.crossover.cutoffsHz");
  REQUIRE(cutoff["min"].as_number() == 0.0);
  REQUIRE(cutoff["minExclusive"].as_bool());
}

TEST_CASE("sonare_mastering named-processor rejects out-of-range repair modes",
          "[c_api][mastering]") {
  // The one-shot named-processor path must validate repair enum params the same
  // way the dedicated repair C-ABI does, instead of silently passing audio
  // through on an out-of-range mode.
  std::vector<float> samples(2048, 0.1f);
  SonareMasteringResult out{};

  SonareMasteringParam bad_mode[] = {{"mode", 99.0}};
  REQUIRE(sonare_mastering_apply_processor("repair.denoiseClassical", samples.data(),
                                           samples.size(), 44100, bad_mode, 1,
                                           &out) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_mastering_apply_processor("repair.decrackle", samples.data(), samples.size(),
                                           44100, bad_mode, 1,
                                           &out) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_mastering_apply_processor("repair.trimSilence", samples.data(), samples.size(),
                                           44100, bad_mode, 1,
                                           &out) == SONARE_ERROR_INVALID_PARAMETER);

  SonareMasteringStereoResult stereo_out{};
  REQUIRE(sonare_mastering_apply_processor_stereo(
              "repair.trimSilence", samples.data(), samples.data(), samples.size(), 44100, bad_mode,
              1, &stereo_out) == SONARE_ERROR_INVALID_PARAMETER);

  SonareMasteringParam negative_padding[] = {{"paddingSamples", -1.0}};
  REQUIRE(sonare_mastering_apply_processor("repair.trimSilence", samples.data(), samples.size(),
                                           44100, negative_padding, 1,
                                           &out) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_mastering_apply_processor_stereo(
              "repair.trimSilence", samples.data(), samples.data(), samples.size(), 44100,
              negative_padding, 1, &stereo_out) == SONARE_ERROR_INVALID_PARAMETER);

  // A valid mode still succeeds.
  SonareMasteringParam good_mode[] = {{"mode", 0.0}};
  REQUIRE(sonare_mastering_apply_processor("repair.denoiseClassical", samples.data(),
                                           samples.size(), 44100, good_mode, 1, &out) == SONARE_OK);
  sonare_free_mastering_result(&out);
}

TEST_CASE("sonare_mastering named-processor refuses an undeclared enum value",
          "[c_api][mastering]") {
  // The detector selector has three modes; a fourth used to reach the
  // compressor as an unnamed enum value.
  std::vector<float> samples(2048, 0.1f);
  SonareMasteringResult out{};
  SonareMasteringParam undeclared[] = {{"detector", 7.0}};
  REQUIRE(sonare_mastering_apply_processor("dynamics.compressor", samples.data(), samples.size(),
                                           44100, undeclared, 1,
                                           &out) == SONARE_ERROR_INVALID_PARAMETER);

  SonareMasteringParam declared[] = {{"detector", 2.0}};
  REQUIRE(sonare_mastering_apply_processor("dynamics.compressor", samples.data(), samples.size(),
                                           44100, declared, 1, &out) == SONARE_OK);
  sonare_free_mastering_result(&out);
}

TEST_CASE("sonare_mastering_insert_timing answers for the configured instance",
          "[c_api][mastering]") {
  int latency = -1;
  int tail = -1;
  REQUIRE(sonare_mastering_insert_timing("saturation.softClipper", "{\"aliasing\":3}", 48000,
                                         &latency, &tail) == SONARE_OK);
  CHECK(latency > 0);
  CHECK(tail >= 0);

  // NULL params is the empty object.
  int default_latency = -1;
  int default_tail = -1;
  REQUIRE(sonare_mastering_insert_timing("saturation.softClipper", nullptr, 48000, &default_latency,
                                         &default_tail) == SONARE_OK);
  CHECK(default_latency < latency);

  // At defaults and 48 kHz it is the catalog's own figure, for every insert.
  const auto catalog =
      sonare::util::json::parse_strict(sonare_test::c_string(sonare_mastering_processor_catalog));
  int compared = 0;
  for (const auto& entry : catalog.as_array()) {
    if (!entry["realtimeInsertable"].as_bool()) continue;
    const std::string& id = entry["id"].as_string();
    CAPTURE(id);
    REQUIRE(sonare_mastering_insert_timing(id.c_str(), "{}", 48000, &latency, &tail) == SONARE_OK);
    CHECK(latency == entry["latencySamples"].as_int());
    CHECK(tail == entry["tailSamples"].as_int());
    ++compared;
  }
  CHECK(compared > 0);
}

TEST_CASE("sonare_mastering_insert_timing refuses what it cannot answer for",
          "[c_api][mastering]") {
  int latency = -1;
  int tail = -1;
  const auto message = [] { return std::string(sonare_last_error_message()); };

  SECTION("unknown insert") {
    REQUIRE(sonare_mastering_insert_timing("saturation.noSuchThing", "{}", 48000, &latency,
                                           &tail) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message().find("unknown insert processor: saturation.noSuchThing") != std::string::npos);
    CHECK(latency == 0);
    CHECK(tail == 0);
  }
  SECTION("a key the insert does not read") {
    REQUIRE(sonare_mastering_insert_timing("saturation.softClipper",
                                           "{\"aliasing\":3,\"zeta\":1,\"alpha\":2}", 48000,
                                           &latency, &tail) == SONARE_ERROR_INVALID_PARAMETER);
    // The first unread key, sorted, with the keys the insert reads.
    CHECK(message() == "unknown key params.alpha (expected aliasing, ceiling, driveDb, mix)");
    CHECK(latency == 0);
    CHECK(tail == 0);
  }
  SECTION("a value construction refuses") {
    REQUIRE(sonare_mastering_insert_timing("saturation.softClipper", "{\"aliasing\":2}", 48000,
                                           &latency, &tail) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK_FALSE(message().empty());
  }
  SECTION("sample rate out of range") {
    for (int rate : {0, -48000, sonare::kMinAudioSampleRate - 1, sonare::kMaxAudioSampleRate + 1}) {
      CAPTURE(rate);
      latency = -1;
      tail = -1;
      REQUIRE(sonare_mastering_insert_timing("saturation.softClipper", "{}", rate, &latency,
                                             &tail) == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(message() == "sample_rate must be an integer in [8000, 384000]");
      CHECK(latency == 0);
      CHECK(tail == 0);
    }
    REQUIRE(sonare_mastering_insert_timing("saturation.softClipper", "{}",
                                           sonare::kMaxAudioSampleRate, &latency,
                                           &tail) == SONARE_OK);
  }
  SECTION("NULL outputs") {
    REQUIRE(sonare_mastering_insert_timing("saturation.softClipper", "{}", 48000, nullptr, &tail) ==
            SONARE_ERROR_INVALID_PARAMETER);
    CHECK_FALSE(message().empty());
    REQUIRE(sonare_mastering_insert_timing("saturation.softClipper", "{}", 48000, &latency,
                                           nullptr) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK_FALSE(message().empty());
  }
}

TEST_CASE("sonare_mastering trimSilence measures an all-silent empty result safely",
          "[c_api][mastering][trim_silence][empty]") {
  constexpr int sample_rate = 48000;
  std::vector<float> silence(2048, 0.0f);

  SonareMasteringResult mono{};
  REQUIRE(sonare_mastering_apply_processor("repair.trimSilence", silence.data(), silence.size(),
                                           sample_rate, nullptr, 0, &mono) == SONARE_OK);
  REQUIRE(mono.length == 0);
  REQUIRE(std::isinf(mono.output_lufs));
  REQUIRE(mono.output_lufs < 0.0f);
  sonare_free_mastering_result(&mono);

  SonareMasteringStereoResult stereo{};
  REQUIRE(sonare_mastering_apply_processor_stereo("repair.trimSilence", silence.data(),
                                                  silence.data(), silence.size(), sample_rate,
                                                  nullptr, 0, &stereo) == SONARE_OK);
  REQUIRE(stereo.length == 0);
  REQUIRE(std::isinf(stereo.output_lufs));
  REQUIRE(stereo.output_lufs < 0.0f);
  sonare_free_mastering_stereo_result(&stereo);
}

TEST_CASE("sonare_mastering pair processors reject invalid enums consistently",
          "[c_api][mastering][match]") {
  std::vector<float> source(2048, 0.1f);
  std::vector<float> reference(2048, 0.2f);
  SonareMasteringResult out{};

  SonareMasteringParam bad_phase[] = {{"phase", 2.0}};
  REQUIRE(sonare_mastering_apply_pair_processor(
              "match.applyMatchEq", source.data(), source.size(), reference.data(), source.size(),
              44100, 44100, bad_phase, 1, &out) == SONARE_ERROR_INVALID_PARAMETER);

  SonareMasteringParam bad_selection[] = {{"selection", -1.0}};
  REQUIRE(sonare_mastering_apply_pair_processor(
              "match.abSwitch", source.data(), source.size(), reference.data(), source.size(),
              44100, 44100, bad_selection, 1, &out) == SONARE_ERROR_INVALID_PARAMETER);
}

TEST_CASE("sonare_mastering pair entries accept differing reference length", "[c_api][mastering]") {
  // Reference masters are commonly a different length than the source; the pair
  // entries take an independent reference_length.
  std::vector<float> source(4096, 0.2f);
  std::vector<float> reference(1024, 0.3f);  // intentionally shorter

  SonareMasteringParam pair_params[] = {{"mix", 0.5}};
  SonareMasteringResult paired{};
  REQUIRE(sonare_mastering_apply_pair_processor("match.abCrossfade", source.data(), source.size(),
                                                reference.data(), reference.size(), 44100, 44100,
                                                pair_params, 1, &paired) == SONARE_OK);
  REQUIRE(paired.samples != nullptr);
  sonare_free_mastering_result(&paired);

  char* json = nullptr;
  REQUIRE(sonare_mastering_analyze_pair("match.referenceLoudness", source.data(), source.size(),
                                        reference.data(), reference.size(), 44100, 44100, nullptr,
                                        0, &json) == SONARE_OK);
  REQUIRE(json != nullptr);
  REQUIRE(std::strstr(json, "referenceLufs") != nullptr);
  sonare_free_string(json);
}

TEST_CASE("mastering chain C result includes the before and after report", "[c_api][mastering]") {
  constexpr int sample_rate = 22050;
  auto samples = generate_sine(440.0f, sample_rate, 4.0f);
  for (auto& sample : samples) sample *= 0.2f;
  const char* overrides = R"({"loudness.targetLufs":-14,"loudness.ceilingDbtp":-1})";
  SonareMasteringChainResult result{};
  REQUIRE(sonare_master_audio(nullptr, samples.data(), samples.size(), sample_rate, overrides,
                              nullptr, &result) == SONARE_OK);
  REQUIRE(result.report.before.integrated_lufs == result.input_lufs);
  REQUIRE(result.report.after.integrated_lufs == result.output_lufs);
  REQUIRE(result.report.after.true_peak_dbtp == result.output_true_peak_dbtp);
  REQUIRE(std::isfinite(result.report.before.max_momentary_lufs));
  REQUIRE(std::isfinite(result.report.after.max_short_term_lufs));
  REQUIRE(SONARE_MASTERING_REPORT_BAND_COUNT == 32);
  REQUIRE(result.report.max_gain_reduction_db <= 0.0f);
  sonare_free_mastering_chain_result(&result);
  REQUIRE(result.samples == nullptr);
  REQUIRE(result.report.band_energy_delta_db[0] == 0.0f);
}

TEST_CASE("loudness_target_limited agrees across the mastering entry points",
          "[c_api][mastering]") {
  constexpr int sample_rate = 22050;
  auto samples = generate_sine(440.0f, sample_rate, 2.0f);
  for (auto& sample : samples) sample *= 0.5f;

  // Drives all three entry points that normalize loudness and publish the flag,
  // with the same material and the same target / ceiling, and returns their
  // reported values. The chain stands in for master_audio: a preset chain runs
  // the same loudness stage, just with preset-chosen values.
  const auto run_all = [&](float target_lufs, float ceiling_dbtp) {
    SonareMasteringConfig config;
    sonare_mastering_config_init(&config);
    config.target_lufs = target_lufs;
    config.ceiling_dbtp = ceiling_dbtp;
    config.true_peak_oversample = 4;
    SonareMasteringResult simple{};
    REQUIRE(sonare_mastering_normalize_loudness(samples.data(), samples.size(), sample_rate,
                                                &config, &simple) == SONARE_OK);

    const SonareMasteringParam params[] = {{"targetLufs", target_lufs},
                                           {"ceilingDbtp", ceiling_dbtp}};
    SonareMasteringResult named{};
    REQUIRE(sonare_mastering_apply_processor("maximizer.loudnessOptimize", samples.data(),
                                             samples.size(), sample_rate, params, 2,
                                             &named) == SONARE_OK);

    const std::string chain_overrides =
        "{\"loudness.targetLufs\":" + std::to_string(target_lufs) +
        ",\"loudness.ceilingDbtp\":" + std::to_string(ceiling_dbtp) + "}";
    SonareMasteringChainResult chain{};
    REQUIRE(sonare_master_audio(nullptr, samples.data(), samples.size(), sample_rate,
                                chain_overrides.c_str(), nullptr, &chain) == SONARE_OK);

    const std::array<int, 4> reported = {
        simple.loudness_target_limited, named.loudness_target_limited,
        chain.loudness_target_limited, chain.report.loudness_target_limited};
    sonare_free_mastering_result(&simple);
    sonare_free_mastering_result(&named);
    sonare_free_mastering_chain_result(&chain);
    return reported;
  };

  SECTION("a ceiling that provably blocks the target reports true everywhere") {
    // The ceiling sits below the material's true peak while the target asks for
    // a large boost, so the normalization gain is clamped on every path.
    const auto reported = run_all(-6.0f, -12.0f);
    for (int value : reported) REQUIRE(value == 1);
  }

  SECTION("a reachable target reports false everywhere") {
    const auto reported = run_all(-20.0f, -1.0f);
    for (int value : reported) REQUIRE(value == 0);
  }
}

TEST_CASE("cancellation-capable mastering C APIs leave outputs empty", "[c_api][mastering]") {
  auto samples = generate_sine(440.0f, 22050, 1.0f);
  struct CancelState {
    float last_progress = -1.0f;
    bool should_cancel = false;
  } state;
  const auto progress = [](float value, const char* /*stage*/, void* user_data) {
    auto* current = static_cast<CancelState*>(user_data);
    current->last_progress = value;
    current->should_cancel = value > 0.5f;
  };
  const auto cancel = [](void* user_data) {
    return static_cast<CancelState*>(user_data)->should_cancel ? 1 : 0;
  };
  const char* chain_overrides =
      R"({"eq.tilt.enabled":1,"dynamics.compressor.enabled":1,"saturation.tape.enabled":1})";

  SonareMasterAudioOptions options;
  sonare_master_audio_options_init(&options);
  options.progress_callback = progress;
  options.progress_user_data = &state;
  options.cancel_callback = cancel;
  options.cancel_user_data = &state;

  SonareMasteringChainResult chain_mono{};
  REQUIRE(sonare_master_audio(nullptr, samples.data(), samples.size(), 22050, chain_overrides,
                              &options, &chain_mono) == SONARE_ERROR_CANCELLED);
  CHECK(std::string(sonare_last_error_message()) == "mastering was cancelled");
  REQUIRE(state.last_progress > 0.5f);
  REQUIRE(chain_mono.samples == nullptr);
  REQUIRE(chain_mono.stages == nullptr);

  state = {};
  SonareMasteringChainStereoResult chain_stereo{};
  REQUIRE(sonare_master_audio_stereo(nullptr, samples.data(), samples.data(), samples.size(), 22050,
                                     chain_overrides, &options,
                                     &chain_stereo) == SONARE_ERROR_CANCELLED);
  CHECK(std::string(sonare_last_error_message()) == "mastering was cancelled");
  REQUIRE(state.last_progress > 0.5f);
  REQUIRE(chain_stereo.left == nullptr);
  REQUIRE(chain_stereo.right == nullptr);
  REQUIRE(chain_stereo.stages == nullptr);

  state = {};
  SonareMasteringChainResult preset_mono{};
  REQUIRE(sonare_master_audio("pop", samples.data(), samples.size(), 22050, nullptr, &options,
                              &preset_mono) == SONARE_ERROR_CANCELLED);
  CHECK(std::string(sonare_last_error_message()) == "mastering was cancelled");
  REQUIRE(state.last_progress > 0.5f);
  REQUIRE(preset_mono.samples == nullptr);
  REQUIRE(preset_mono.stages == nullptr);

  state = {};
  SonareMasteringChainStereoResult preset_stereo{};
  REQUIRE(sonare_master_audio_stereo("pop", samples.data(), samples.data(), samples.size(), 22050,
                                     nullptr, &options, &preset_stereo) == SONARE_ERROR_CANCELLED);
  CHECK(std::string(sonare_last_error_message()) == "mastering was cancelled");
  REQUIRE(state.last_progress > 0.5f);
  REQUIRE(preset_stereo.left == nullptr);
  REQUIRE(preset_stereo.right == nullptr);
  REQUIRE(preset_stereo.stages == nullptr);
}

TEST_CASE("a peak-normalized source under a blocking ceiling reports limited on every path",
          "[c_api][mastering][loudness]") {
  // Peak-normalized material asked for -6 LUFS under a -3 dBTP ceiling: the
  // requested boost is far larger than the remaining headroom, so no path can
  // honestly claim it reached the target. Complements the entry-point agreement
  // case above by adding the CLI-facing helper and by pinning the direction of
  // the value rather than only that the paths agree.
  constexpr int kSampleRate = 48000;
  constexpr float kTargetLufs = -6.0f;
  constexpr float kCeilingDb = -3.0f;
  std::vector<float> samples = generate_sine(440.0f, kSampleRate, 1.0f);
  const float peak = *std::max_element(samples.begin(), samples.end());
  REQUIRE(peak > 0.0f);
  for (float& sample : samples) sample /= peak;

  // The named-processor route the header points detect-only / chain-composing
  // callers at. Its result type had no field to carry the flag, so this path
  // used to report a confident false.
  const SonareMasteringParam processor_params[] = {
      {"targetLufs", kTargetLufs},
      {"ceilingDbtp", kCeilingDb},
      {"truePeakOversample", 4.0},
  };
  SonareMasteringResult named{};
  REQUIRE(sonare_mastering_apply_processor("maximizer.loudnessOptimize", samples.data(),
                                           samples.size(), kSampleRate, processor_params,
                                           std::size(processor_params), &named) == SONARE_OK);
  REQUIRE(named.loudness_target_limited == 1);
  REQUIRE(named.output_lufs < kTargetLufs);
  sonare_free_mastering_result(&named);

  // The chain shape master_audio and the CLI --report path return.
  const std::string chain_overrides =
      "{\"loudness.enabled\":1,\"loudness.targetLufs\":" + std::to_string(kTargetLufs) +
      ",\"loudness.ceilingDbtp\":" + std::to_string(kCeilingDb) + "}";
  SonareMasteringChainResult chain{};
  REQUIRE(sonare_master_audio(nullptr, samples.data(), samples.size(), kSampleRate,
                              chain_overrides.c_str(), nullptr, &chain) == SONARE_OK);
  REQUIRE(chain.loudness_target_limited == 1);
  REQUIRE(chain.report.loudness_target_limited == chain.loudness_target_limited);
  sonare_free_mastering_chain_result(&chain);

  // The C++ helper whose result the native CLI prints verbatim in its default
  // JSON payload, so this pins the value that CLI reports.
  sonare::mastering::maximizer::LoudnessOptimizeConfig cpp_config;
  cpp_config.target_lufs = kTargetLufs;
  cpp_config.ceiling_dbtp = kCeilingDb;
  cpp_config.true_peak_oversample = 4;
  const auto direct = sonare::mastering::maximizer::loudness_optimize(
      sonare::Audio::from_buffer(samples.data(), samples.size(), kSampleRate), cpp_config);
  REQUIRE(direct.loudness_target_limited);
}

TEST_CASE("the stereo named-processor path reports loudness_target_limited like the mono path",
          "[c_api][mastering][loudness]") {
  // A peak-normalized source whose program loudness sits far below the -6 LUFS
  // target: the -3 dBTP ceiling leaves no headroom for the requested boost, so
  // both entry points are blocked by a margin far wider than the 3 dB BS.1770
  // channel-summing offset between the mono measurement and the dual-mono
  // stereo one. The stereo result type had no field to carry the flag, so this
  // path used to report a confident false while the core computed true.
  constexpr int kSampleRate = 48000;
  constexpr float kTargetLufs = -6.0f;
  constexpr float kCeilingDb = -3.0f;
  std::vector<float> samples = generate_sine(440.0f, kSampleRate, 1.0f);
  for (float& sample : samples) sample *= 0.05f;
  // A lone full-scale transient normalizes the peak without lifting the program
  // loudness, which is what makes the ceiling the binding constraint.
  samples[samples.size() / 2] = 1.0f;

  const SonareMasteringParam params[] = {
      {"targetLufs", kTargetLufs},
      {"ceilingDbtp", kCeilingDb},
      {"truePeakOversample", 4.0},
  };

  SonareMasteringResult mono{};
  REQUIRE(sonare_mastering_apply_processor("maximizer.loudnessOptimize", samples.data(),
                                           samples.size(), kSampleRate, params, std::size(params),
                                           &mono) == SONARE_OK);
  REQUIRE(mono.loudness_target_limited == 1);
  REQUIRE(mono.output_lufs < kTargetLufs);

  SonareMasteringStereoResult stereo{};
  REQUIRE(sonare_mastering_apply_processor_stereo("maximizer.loudnessOptimize", samples.data(),
                                                  samples.data(), samples.size(), kSampleRate,
                                                  params, std::size(params), &stereo) == SONARE_OK);
  REQUIRE(stereo.loudness_target_limited == mono.loudness_target_limited);
  REQUIRE(stereo.output_lufs < kTargetLufs);

  sonare_free_mastering_result(&mono);
  sonare_free_mastering_stereo_result(&stereo);
}

TEST_CASE("EQ band JSON narrows every numeric field through a checked cast",
          "[c_api][mastering][eq]") {
  struct NumericField {
    const char* key;
    bool gain_db;  // reaches the biquad design as a dB gain
  };
  // Every numeric field parse_eq_band_json reads. A table rather than a hand-picked sample, so a
  // field added to the parser without a row here shows up as an uncovered name.
  const NumericField fields[] = {
      {"frequencyHz", false},
      {"gainDb", true},
      {"q", false},
      {"slopeDbOct", false},
      {"proportionalQStrength", false},
      {"thresholdDb", true},
      {"ratio", false},
      {"rangeDb", true},
      {"attackMs", false},
      {"releaseMs", false},
      {"detectorDelayMs", false},
      {"sidechainFreqHz", false},
      {"sidechainQ", false},
  };
  // Value classes crossed with every field above. `accepted` says whether the
  // narrowing guard must let the literal through, not whether the value is
  // musically sensible: parse_eq_band_json does not domain-validate.
  struct ValueClass {
    const char* literal;
    bool accepted;
    bool accepted_for_gain_db;
  };
  const ValueClass classes[] = {
      {"1", true, true},        // finite, in float range
      {"20000", true, false},   // finite, but 10^(dB/40) overflows
      {"1e39", false, false},   // finite double, out of float range
      {"-1e39", false, false},  // likewise, negative
      {"1e400", false, false},  // out of double range
      {"\"1\"", false, false},  // wrong type: string
      {"true", false, false},   // wrong type: bool
      {"null", false, false},   // wrong type: null
      {"{}", false, false},     // wrong type: object
      {"[]", false, false},     // wrong type: array
  };

  const auto parses = [](const std::string& json) {
    try {
      (void)sonare::c_api::parse_eq_band_json(json.c_str());
      return true;
    } catch (const sonare::SonareException&) {
      return false;
    }
  };

  // Positive controls. Without these a parser that rejects unconditionally
  // satisfies every rejection row below.
  REQUIRE(parses("{\"type\":\"peak\"}"));
  REQUIRE(
      parses("{\"type\":\"peak\",\"frequencyHz\":1000,\"gainDb\":6,\"q\":1.2,\"slopeDbOct\":12,"
             "\"proportionalQStrength\":0.5,\"dynamic\":true,\"thresholdDb\":-24,\"ratio\":4,"
             "\"rangeDb\":12,\"attackMs\":5,\"releaseMs\":80,\"detectorDelayMs\":2,"
             "\"sidechainFreqHz\":800,\"sidechainQ\":0.7}"));

  // Axis 1: every field x every class, with every other field left at its
  // default, so nothing else in the object can raise before the injected value
  // is read.
  for (const NumericField& field : fields) {
    for (const ValueClass& value : classes) {
      const bool expected = field.gain_db ? value.accepted_for_gain_db : value.accepted;
      const std::string json =
          std::string("{\"type\":\"peak\",\"") + field.key + "\":" + value.literal + "}";
      INFO(json);
      REQUIRE(parses(json) == expected);
      // Every accepted row must survive the whole C ABI, not just the parser.
      if (!expected) continue;
      SonareEq* eq = nullptr;
      REQUIRE(sonare_eq_create(48000, 512, &eq) == SONARE_OK);
      REQUIRE(eq != nullptr);
      const SonareError err = sonare_eq_set_band(eq, 0, json.c_str());
      REQUIRE((err == SONARE_OK || err == SONARE_ERROR_INVALID_PARAMETER));
      sonare_eq_destroy(eq);
    }
  }

  // Axis 2: masking. frequencyHz and q are caught downstream (design_eq_biquad
  // and checked_q) while gainDb, ratio, attackMs, releaseMs and
  // detectorDelayMs are admitted, so a document poisoning one of each could
  // pass for the wrong reason — the caught field raising before the admitting
  // one is read. Pin that both orderings still reject.
  for (const char* admitting : {"gainDb", "ratio", "attackMs", "releaseMs", "detectorDelayMs"}) {
    for (const char* caught : {"frequencyHz", "q"}) {
      const std::string caught_first =
          std::string("{\"type\":\"peak\",\"") + caught + "\":1e39,\"" + admitting + "\":1e39}";
      const std::string admitting_first =
          std::string("{\"type\":\"peak\",\"") + admitting + "\":1e39,\"" + caught + "\":1e39}";
      INFO(caught_first << " | " << admitting_first);
      REQUIRE_FALSE(parses(caught_first));
      REQUIRE_FALSE(parses(admitting_first));
      // And the admitting field alone still rejects, so the pair above cannot
      // be passing only because of its partner.
      REQUIRE_FALSE(parses(std::string("{\"type\":\"peak\",\"") + admitting + "\":1e39}"));
    }
  }
}

TEST_CASE("sonare_eq_set_band refuses a band that would design non-finite taps",
          "[c_api][mastering][eq]") {
  SonareEq* eq = nullptr;
  REQUIRE(sonare_eq_create(48000, 512, &eq) == SONARE_OK);
  REQUIRE(eq != nullptr);

  const char* good =
      "{\"type\":\"peak\",\"frequencyHz\":1000,\"gainDb\":6,\"q\":1,"
      "\"enabled\":true}";
  REQUIRE(sonare_eq_set_band(eq, 0, good) == SONARE_OK);

  // An out-of-float-range double and a finite-but-unrealizable dB value both
  // have to be refused before the band is installed, not absorbed as +inf.
  REQUIRE(sonare_eq_set_band(eq, 0,
                             "{\"type\":\"peak\",\"frequencyHz\":1000,\"gainDb\":1e39,\"q\":1,"
                             "\"enabled\":true}") == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_eq_set_band(eq, 0,
                             "{\"type\":\"peak\",\"frequencyHz\":1000,\"gainDb\":20000,\"q\":1,"
                             "\"enabled\":true}") == SONARE_ERROR_INVALID_PARAMETER);

  CHECK_THAT(std::string(sonare_last_error_message()), Catch::Matchers::StartsWith("band.gainDb "));

  // The refused bands left no infinite tap behind: the still-installed band
  // must produce finite audio.
  std::vector<float> left = generate_sine(1000.0f, 48000, 512.0f / 48000.0f);
  std::vector<float> right = left;
  float* channels[] = {left.data(), right.data()};
  REQUIRE(sonare_eq_process(eq, channels, 2, static_cast<int>(left.size())) == SONARE_OK);
  for (size_t i = 0; i < left.size(); ++i) {
    REQUIRE(std::isfinite(left[i]));
    REQUIRE(std::isfinite(right[i]));
  }

  sonare_eq_destroy(eq);
}

TEST_CASE("sonare_eq_set_band names a refused field after reading the band",
          "[c_api][mastering][eq]") {
  SonareEq* eq = nullptr;
  REQUIRE(sonare_eq_create(48000, 512, &eq) == SONARE_OK);
  const std::unique_ptr<SonareEq, decltype(&sonare_eq_destroy)> owned(eq, sonare_eq_destroy);

  struct RefusedBand {
    const char* key;
    const char* band;
  };
  constexpr RefusedBand bands[] = {
      {"frequencyHz", R"({"enabled":true,"frequencyHz":0})"},
      {"gainDb", R"({"enabled":true,"gainDb":770.25})"},
      {"slopeDbOct", R"({"enabled":true,"type":"lowPass","slopeDbOct":5})"},
      {"ratio", R"({"enabled":true,"dynamic":true,"ratio":0.5})"},
      {"thresholdDb", R"({"enabled":true,"dynamic":true,"thresholdDb":770.25})"},
      {"rangeDb", R"({"enabled":true,"dynamic":true,"rangeDb":770.25})"},
      {"sidechainQ", R"({"enabled":true,"dynamic":true,"sidechainQ":0})"},
      {"attackMs", R"({"enabled":true,"dynamic":true,"attackMs":-1})"},
      {"releaseMs", R"({"enabled":true,"dynamic":true,"releaseMs":-1})"},
      {"detectorDelayMs", R"({"enabled":true,"dynamic":true,"detectorDelayMs":-1})"},
      {"sidechainFreqHz", R"({"enabled":true,"dynamic":true,"sidechainFreqHz":0})"},
      {"q", R"({"enabled":true,"q":0})"},
  };
  for (const auto& [key, band] : bands) {
    INFO(band);
    REQUIRE(sonare_eq_set_band(eq, 0, band) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK_THAT(std::string(sonare_last_error_message()),
               Catch::Matchers::StartsWith(std::string("band.") + key + " "));
    REQUIRE(sonare_c_detail::last_refusal_subject_count() == 1);
    CHECK(std::string(sonare_c_detail::last_refusal_subject(0)) == std::string("band.") + key);
  }
}

TEST_CASE("mastering name getters keep independent stable storage", "[c_api][mastering]") {
  const std::array<const char* (*)(), 7> getters = {
      sonare_mastering_processor_names,     sonare_mastering_pair_processor_names,
      sonare_mastering_pair_analysis_names, sonare_mastering_stereo_analysis_names,
      sonare_mastering_insert_names,        sonare_mastering_preset_names,
      sonare_mastering_platform_names,
  };
  std::array<const char*, 7> pointers{};
  std::array<std::string, 7> contents{};

  for (size_t i = 0; i < getters.size(); ++i) {
    pointers[i] = getters[i]();
    REQUIRE(pointers[i] != nullptr);
    contents[i] = pointers[i];
  }
  // A catalog call in between hands out its own string and leaves the names in place.
  const std::string processor_catalog = sonare_test::c_string(sonare_mastering_processor_catalog);
  const std::string amp_preset_catalog = sonare_test::c_string(sonare_mastering_amp_preset_catalog);

  for (size_t i = 0; i < getters.size(); ++i) {
    REQUIRE(getters[i]() == pointers[i]);
  }
  REQUIRE(sonare_test::c_string(sonare_mastering_processor_catalog) == processor_catalog);
  REQUIRE(sonare_test::c_string(sonare_mastering_amp_preset_catalog) == amp_preset_catalog);

  for (size_t i = 0; i < getters.size(); ++i) {
    REQUIRE(pointers[i] == contents[i]);
  }
}

TEST_CASE("an unrealizable dynamic EQ gain never reaches the audio as NaN",
          "[c_api][mastering][eq]") {
  // The composed path the per-field guards cannot cover on their own: the
  // detector delta is added to the static gain, so values that are each
  // realizable can still sum past the overflow point. normalize() is the
  // backstop, so drive several blocks and require the output stays finite.
  SonareEq* eq = nullptr;
  REQUIRE(sonare_eq_create(48000, 512, &eq) == SONARE_OK);
  REQUIRE(eq != nullptr);
  REQUIRE(sonare_eq_set_band(eq, 0,
                             "{\"type\":\"peak\",\"frequencyHz\":1000,\"gainDb\":700,\"q\":1,"
                             "\"enabled\":true,\"dynamic\":true,\"thresholdDb\":-60,"
                             "\"ratio\":20,\"rangeDb\":300,\"attackMs\":1,\"releaseMs\":10}") ==
          SONARE_OK);
  // 700 dB is realizable on its own (its float linear gain is finite) so the
  // per-field guard admits it; adding the 300 dB range crosses the overflow point.

  std::vector<float> left = generate_sine(1000.0f, 48000, 512.0f / 48000.0f);
  std::vector<float> right = left;
  for (int block = 0; block < 8; ++block) {
    std::vector<float> l = left;
    std::vector<float> r = right;
    float* channels[] = {l.data(), r.data()};
    REQUIRE(sonare_eq_process(eq, channels, 2, static_cast<int>(l.size())) == SONARE_OK);
    for (size_t i = 0; i < l.size(); ++i) {
      INFO("block " << block << " sample " << i);
      REQUIRE(std::isfinite(l[i]));
      REQUIRE(std::isfinite(r[i]));
    }
  }

  sonare_eq_destroy(eq);
}
TEST_CASE("the true-peak limiter's residual guard is channel-linked", "[mastering][maximizer]") {
  constexpr int kSr = 48000;
  constexpr int kBlock = 512;
  constexpr float kCeilingDb = -1.0f;

  // A burst out of silence with no lookahead: the smoothed gain can only catch up
  // after the fact, so the post-gain sample still sits over the ceiling and the
  // residual guard runs. The right channel is an eighth of the left and stays
  // under the ceiling throughout, so a per-channel guard scales only the left and
  // destroys the ratio while a linked one preserves it.
  std::vector<float> left(kBlock, 0.0f);
  std::vector<float> right(kBlock, 0.0f);
  for (int i = 128; i < kBlock; ++i) {
    const float phase = 2.0f * static_cast<float>(sonare::constants::kPi) * 1000.0f *
                        static_cast<float>(i) / static_cast<float>(kSr);
    left[static_cast<size_t>(i)] = 4.0f * std::sin(phase);
    right[static_cast<size_t>(i)] = 0.125f * left[static_cast<size_t>(i)];
  }

  sonare::mastering::maximizer::TruePeakLimiterConfig config;
  config.ceiling_dbtp = kCeilingDb;
  config.lookahead_ms = 0.0f;
  sonare::mastering::maximizer::TruePeakLimiter limiter(config);
  limiter.prepare(static_cast<double>(kSr), kBlock, 2);

  float* channels[2] = {left.data(), right.data()};
  limiter.process(channels, 2, kBlock);

  // Exact ==: every gain factor is applied to both channels, and 0.125 scales a
  // float without rounding, so a linked chain reproduces the input ratio bit for
  // bit. A per-channel residual gain differs by whole dB, not by an ulp.
  for (int i = 0; i < kBlock; ++i) {
    CAPTURE(i);
    CHECK(right[static_cast<size_t>(i)] == 0.125f * left[static_cast<size_t>(i)]);
  }

  // Non-vacuity at the assertion: a run where nothing was pulled to the ceiling
  // would satisfy the ratio without ever exercising the guard.
  const float ceiling = sonare::db_to_linear(kCeilingDb);
  int at_ceiling = 0;
  for (int i = 0; i < kBlock; ++i) {
    if (std::abs(std::abs(left[static_cast<size_t>(i)]) - ceiling) < 1.0e-6f) ++at_ceiling;
  }
  CHECK(at_ceiling > 0);
}

TEST_CASE("planar stereo true peak matches the Audio-copy path exactly", "[mastering][loudness]") {
  constexpr int kSr = 48000;
  constexpr int kFrames = 2048;
  constexpr int kOversample = 4;

  std::vector<float> left(kFrames);
  std::vector<float> right(kFrames);
  for (int i = 0; i < kFrames; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(kSr);
    left[static_cast<size_t>(i)] =
        0.8f * std::sin(2.0f * static_cast<float>(sonare::constants::kPi) * 997.0f * t);
    // A quieter, differently phased right channel so the maximum comes from one
    // channel rather than from both at once.
    right[static_cast<size_t>(i)] =
        0.3f * std::sin(2.0f * static_cast<float>(sonare::constants::kPi) * 311.0f * t + 0.7f);
  }

  const auto copied = [&](const std::vector<float>& l, const std::vector<float>& r) {
    const sonare::Audio la = sonare::Audio::from_buffer(l.data(), l.size(), kSr);
    const sonare::Audio ra = sonare::Audio::from_buffer(r.data(), r.size(), kSr);
    return std::max(sonare::mastering::common::measure_true_peak_dbtp(la, kOversample),
                    sonare::mastering::common::measure_true_peak_dbtp(ra, kOversample));
  };

  SECTION("loud program") {
    CHECK(sonare::mastering::common::measure_true_peak_dbtp_stereo_planar(
              left.data(), right.data(), left.size(), kOversample) == copied(left, right));
    CHECK(sonare::mastering::api::detail::stereo_true_peak_dbtp(left, right, kOversample) ==
          copied(left, right));
  }

  SECTION("the louder channel on either side") {
    CHECK(sonare::mastering::common::measure_true_peak_dbtp_stereo_planar(
              right.data(), left.data(), left.size(), kOversample) == copied(right, left));
  }

  SECTION("both channels under the silence floor report the shared dB floor") {
    const std::vector<float> quiet(kFrames, 0.0f);
    CHECK(sonare::mastering::common::measure_true_peak_dbtp_stereo_planar(
              quiet.data(), quiet.data(), quiet.size(), kOversample) == copied(quiet, quiet));
  }
}

TEST_CASE("sonare_mastering_ab_match_loudness", "[c_api][mastering]") {
  constexpr int kSampleRate = 48000;
  // The two takes are deliberately a different tone AND a different duration.
  // Scaled copies of one tone would make the matched result numerically equal to
  // the reference, and every assertion below would then also hold for a call
  // that returned the reference instead of the matched take.
  std::vector<float> reference = generate_sine(1000.0f, kSampleRate, 2.0f);
  std::vector<float> source = generate_sine(220.0f, kSampleRate, 1.5f);
  for (auto& sample : reference) sample *= 0.5f;
  for (auto& sample : source) sample *= 0.05f;

  SECTION("the matched take measures at the reference's loudness") {
    float* out = nullptr;
    size_t out_length = 0;
    SonareLoudnessMatch match{};
    REQUIRE(sonare_mastering_ab_match_loudness(source.data(), source.size(), reference.data(),
                                               reference.size(), kSampleRate, kSampleRate, &out,
                                               &out_length, &match) == SONARE_OK);
    REQUIRE(out != nullptr);
    REQUIRE(out_length == source.size());

    // The reported gain is reference - source by construction, so asserting that
    // relation would only restate the struct. What has to hold is that applying
    // it landed the take where it was aimed: re-measure the output and compare
    // it against the reference's own loudness.
    const sonare::Audio matched = sonare::Audio::from_buffer(out, out_length, kSampleRate);
    CHECK(sonare::mastering::common::measure_lufs(matched) ==
          Catch::Approx(match.reference_lufs).margin(0.05));

    // Landing at the right loudness does not say which take got there. The
    // output has to be the source with the reported gain on it, sample for
    // sample, or a call that returned the reference would satisfy the line above.
    const float gain = sonare::db_to_linear(match.applied_gain_db);
    for (size_t i = 0; i < source.size(); i += source.size() / 8) {
      CHECK(out[i] == Catch::Approx(source[i] * gain).margin(1e-5));
    }

    // The fixture is only a witness if the two takes really differed; at equal
    // loudness the assertions above pass for a function that does nothing.
    CHECK(match.source_lufs < match.reference_lufs - 5.0f);
    CHECK(match.applied_gain_db > 0.0f);

    sonare_free_floats(out);
  }

  SECTION("the measurement struct is optional") {
    float* out = nullptr;
    size_t out_length = 0;
    REQUIRE(sonare_mastering_ab_match_loudness(source.data(), source.size(), reference.data(),
                                               reference.size(), kSampleRate, kSampleRate, &out,
                                               &out_length, nullptr) == SONARE_OK);
    REQUIRE(out_length == source.size());
    sonare_free_floats(out);
  }

  SECTION("a refused call leaves no measurement behind to be read as one") {
    float* out = nullptr;
    size_t out_length = 0;
    SonareLoudnessMatch match{};
    match.applied_gain_db = 99.0f;
    CHECK(sonare_mastering_ab_match_loudness(source.data(), source.size(), reference.data(),
                                             reference.size(), kSampleRate, 0, &out, &out_length,
                                             &match) != SONARE_OK);
    CHECK(match.applied_gain_db == 0.0f);
    CHECK(out == nullptr);
    CHECK(out_length == 0);

    match.applied_gain_db = 99.0f;
    CHECK(sonare_mastering_ab_match_loudness(nullptr, source.size(), reference.data(),
                                             reference.size(), kSampleRate, kSampleRate, &out,
                                             &out_length, &match) != SONARE_OK);
    CHECK(match.applied_gain_db == 0.0f);

    // The audio-output check comes after the struct is cleared, so refusing on a
    // missing output buffer must still not leave a stale measurement readable.
    match.applied_gain_db = 99.0f;
    CHECK(sonare_mastering_ab_match_loudness(
              source.data(), source.size(), reference.data(), reference.size(), kSampleRate,
              kSampleRate, nullptr, &out_length, &match) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(match.applied_gain_db == 0.0f);
  }
}

TEST_CASE("sonare_mastering_ab_match_loudness_stereo preserves the pair",
          "[c_api][mastering][stereo][ab-match]") {
  constexpr int kSampleRate = 48000;
  constexpr size_t kSourceLength = 48000;
  constexpr size_t kReferenceLength = 96000;
  std::vector<float> source_left(kSourceLength);
  std::vector<float> source_right(kSourceLength);
  std::vector<float> reference_left(kReferenceLength);
  std::vector<float> reference_right(kReferenceLength);
  for (size_t index = 0; index < kReferenceLength; ++index) {
    const float t = static_cast<float>(index) / static_cast<float>(kSampleRate);
    reference_left[index] = 0.3f * std::sin(2.0f * sonare::constants::kPi * 440.0f * t);
    reference_right[index] = 0.3f * std::sin(2.0f * sonare::constants::kPi * 660.0f * t);
    if (index < kSourceLength) {
      source_left[index] = 0.05f * std::sin(2.0f * sonare::constants::kPi * 220.0f * t);
      source_right[index] = -source_left[index];
    }
  }

  float* out_left = nullptr;
  float* out_right = nullptr;
  size_t out_length = 0;
  SonareLoudnessMatch match{};
  REQUIRE(sonare_mastering_ab_match_loudness_stereo(
              source_left.data(), source_right.data(), source_left.size(), reference_left.data(),
              reference_right.data(), reference_left.size(), kSampleRate, kSampleRate, &out_left,
              &out_right, &out_length, &match) == SONARE_OK);
  REQUIRE(out_left != nullptr);
  REQUIRE(out_right != nullptr);
  REQUIRE(out_length == source_left.size());
  REQUIRE(match.applied_gain_db > 5.0f);

  const size_t probe = 1234;
  REQUIRE(out_left[probe] != 0.0f);
  REQUIRE(out_right[probe] == Catch::Approx(-out_left[probe]).margin(1.0e-5));
  const float measured_peak = sonare::mastering::common::measure_true_peak_dbtp_stereo_planar(
      out_left, out_right, out_length);
  std::vector<float> out_interleaved(out_length * 2);
  for (size_t i = 0; i < out_length; ++i) {
    out_interleaved[2 * i] = out_left[i];
    out_interleaved[2 * i + 1] = out_right[i];
  }
  const float output_lufs = sonare::mastering::common::measure_lufs_interleaved(
      out_interleaved.data(), out_length, 2, kSampleRate);
  REQUIRE(output_lufs == Catch::Approx(match.reference_lufs).margin(0.2));
  REQUIRE(match.matched_true_peak_dbtp == Catch::Approx(measured_peak).margin(1.0e-5));
  sonare_free_floats(out_left);
  sonare_free_floats(out_right);
}

TEST_CASE("A/B loudness matching follows the documented silence refusal",
          "[c_api][mastering][ab-match]") {
  constexpr int kSampleRate = 48000;
  const auto tone = generate_sine(440.0f, kSampleRate, 1.0f);
  const std::vector<float> silence(tone.size(), 0.0f);
  for (const auto& sides :
       {std::pair{true, false}, std::pair{false, true}, std::pair{true, true}}) {
    const auto& source = sides.first ? silence : tone;
    const auto& reference = sides.second ? silence : tone;
    float* left = nullptr;
    float* right = nullptr;
    size_t length = 9;
    SonareLoudnessMatch match{1.0f, 2.0f, 3.0f, 4.0f};
    CHECK(sonare_mastering_ab_match_loudness(source.data(), source.size(), reference.data(),
                                             reference.size(), kSampleRate, kSampleRate, &left,
                                             &length, &match) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(std::string(sonare_last_error_message()) == (sides.second
                                                           ? "reference has no measurable loudness"
                                                           : "source has no measurable loudness"));
    CHECK(left == nullptr);
    CHECK(length == 0);
    CHECK(match.applied_gain_db == 0.0f);
    length = 9;
    match.applied_gain_db = 3.0f;
    CHECK(sonare_mastering_ab_match_loudness_stereo(
              source.data(), source.data(), source.size(), reference.data(), reference.data(),
              reference.size(), kSampleRate, kSampleRate, &left, &right, &length,
              &match) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(left == nullptr);
    CHECK(right == nullptr);
    CHECK(length == 0);
    CHECK(match.applied_gain_db == 0.0f);
  }
}

TEST_CASE("sonare_mastering_apply_pair_processor_stereo crossfades both planes",
          "[c_api][mastering][stereo][ab-match]") {
  constexpr int kSampleRate = 48000;
  const std::vector<float> source_left(8, 1.0f);
  const std::vector<float> source_right(8, -1.0f);
  const std::vector<float> reference_left(5, 3.0f);
  const std::vector<float> reference_right(5, -3.0f);
  const SonareMasteringParam mix[] = {{"mix", 0.25}};
  SonareMasteringStereoResult out{};
  REQUIRE(sonare_mastering_apply_pair_processor_stereo(
              "match.abCrossfade", source_left.data(), source_right.data(), source_left.size(),
              reference_left.data(), reference_right.data(), reference_left.size(), kSampleRate,
              kSampleRate, mix, 1, &out) == SONARE_OK);
  REQUIRE(out.length == reference_left.size());
  REQUIRE(out.left[0] == Catch::Approx(1.5f).margin(1.0e-6));
  REQUIRE(out.right[0] == Catch::Approx(-1.5f).margin(1.0e-6));
  sonare_free_mastering_stereo_result(&out);

  SonareMasteringStereoResult rejected{};
  REQUIRE(sonare_mastering_apply_pair_processor_stereo(
              "match.abSwitch", source_left.data(), source_right.data(), source_left.size(),
              reference_left.data(), reference_right.data(), reference_left.size(), kSampleRate,
              kSampleRate, nullptr, 0, &rejected) == SONARE_ERROR_NOT_SUPPORTED);
  REQUIRE(rejected.left == nullptr);
  REQUIRE(rejected.right == nullptr);
  REQUIRE(rejected.length == 0);
}

TEST_CASE("stereo A/B C API clears results on invalid calls",
          "[c_api][mastering][stereo][ab-match]") {
  constexpr int kSampleRate = 48000;
  const std::vector<float> samples(48000, 0.1f);
  SonareMasteringStereoResult out{};
  float* match_left = nullptr;
  float* match_right = nullptr;
  size_t match_length = 0;
  SonareLoudnessMatch match{};
  match.applied_gain_db = 99.0f;

  REQUIRE(sonare_mastering_ab_match_loudness_stereo(samples.data(), samples.data(), samples.size(),
                                                    samples.data(), samples.data(), samples.size(),
                                                    kSampleRate, 0, &match_left, &match_right,
                                                    &match_length, &match) != SONARE_OK);
  REQUIRE(match_left == nullptr);
  REQUIRE(match_right == nullptr);
  REQUIRE(match_length == 0);
  REQUIRE(match.applied_gain_db == 0.0f);

  match.applied_gain_db = 99.0f;
  REQUIRE(sonare_mastering_ab_match_loudness_stereo(
              nullptr, samples.data(), samples.size(), samples.data(), samples.data(),
              samples.size(), kSampleRate, kSampleRate, &match_left, &match_right, &match_length,
              &match) != SONARE_OK);
  REQUIRE(match.applied_gain_db == 0.0f);

  const SonareMasteringParam out_of_range[] = {{"mix", 1.5}};
  REQUIRE(sonare_mastering_apply_pair_processor_stereo(
              "match.abCrossfade", samples.data(), samples.data(), samples.size(), samples.data(),
              samples.data(), samples.size(), kSampleRate, kSampleRate, out_of_range, 1,
              &out) != SONARE_OK);
  REQUIRE(out.left == nullptr);
  REQUIRE(out.right == nullptr);
  REQUIRE(sonare_mastering_apply_pair_processor_stereo(
              "match.abCrossfade", samples.data(), samples.data(), samples.size(), samples.data(),
              samples.data(), samples.size(), kSampleRate, kSampleRate, nullptr, 1,
              &out) == SONARE_ERROR_INVALID_PARAMETER);
}

TEST_CASE("stereo A/B C API keeps outputs empty when allocation fails",
          "[c_api][mastering][stereo][ab-match][allocation]") {
  constexpr int kSampleRate = 48000;
  const std::vector<float> source(4096, 0.1f);
  const std::vector<float> reference(4096, 0.2f);
  constexpr std::size_t kMaxFailurePoint = 256;

  std::size_t pair_failures = 0;
  bool pair_succeeded = false;
  for (std::size_t failure_point = 1; failure_point <= kMaxFailurePoint; ++failure_point) {
    SonareMasteringStereoResult out{};
    out.input_lufs = 99.0f;
    out.output_lufs = 99.0f;
    SonareError err;
    {
      sonare::test::AllocationFailureAtGuard guard(failure_point);
      err = sonare_mastering_apply_pair_processor_stereo(
          "match.abCrossfade", source.data(), source.data(), source.size(), reference.data(),
          reference.data(), reference.size(), kSampleRate, kSampleRate, nullptr, 0, &out);
    }

    if (err == SONARE_ERROR_OUT_OF_MEMORY) {
      ++pair_failures;
      REQUIRE(out.left == nullptr);
      REQUIRE(out.right == nullptr);
      REQUIRE(out.length == 0);
      REQUIRE(out.input_lufs == 0.0f);
      REQUIRE(out.output_lufs == 0.0f);
      REQUIRE(out.applied_gain_db == 0.0f);
    } else {
      REQUIRE(err == SONARE_OK);
      sonare_free_mastering_stereo_result(&out);
      pair_succeeded = true;
      break;
    }
  }
  REQUIRE(pair_failures > 0);
  REQUIRE(pair_succeeded);

  std::size_t match_failures = 0;
  bool match_succeeded = false;
  for (std::size_t failure_point = 1; failure_point <= kMaxFailurePoint; ++failure_point) {
    float* out_left = nullptr;
    float* out_right = nullptr;
    size_t out_length = 99;
    SonareLoudnessMatch match{99.0f, 99.0f, 99.0f, 99.0f};
    SonareError err;
    {
      sonare::test::AllocationFailureAtGuard guard(failure_point);
      err = sonare_mastering_ab_match_loudness_stereo(
          source.data(), source.data(), source.size(), reference.data(), reference.data(),
          reference.size(), kSampleRate, kSampleRate, &out_left, &out_right, &out_length, &match);
    }

    if (err == SONARE_ERROR_OUT_OF_MEMORY) {
      ++match_failures;
      REQUIRE(out_left == nullptr);
      REQUIRE(out_right == nullptr);
      REQUIRE(out_length == 0);
      REQUIRE(match.reference_lufs == 0.0f);
      REQUIRE(match.source_lufs == 0.0f);
      REQUIRE(match.applied_gain_db == 0.0f);
      REQUIRE(match.matched_true_peak_dbtp == 0.0f);
    } else {
      REQUIRE(err == SONARE_OK);
      sonare_free_floats(out_left);
      sonare_free_floats(out_right);
      match_succeeded = true;
      break;
    }
  }
  REQUIRE(match_failures > 0);
  REQUIRE(match_succeeded);
}

TEST_CASE("sonare_eq_non_finite_discard_count reports the state the EQ discarded",
          "[c_api][mastering][non_finite]") {
  SonareEq* eq = nullptr;
  REQUIRE(sonare_eq_create(48000, 512, &eq) == SONARE_OK);
  REQUIRE(eq != nullptr);
  // Without an enabled band the EQ holds no recursive state, so its count would
  // stay at zero for a reason unrelated to the entry.
  REQUIRE(sonare_eq_set_band(eq, 0,
                             "{\"type\":\"peak\",\"frequencyHz\":1000,\"gainDb\":9,"
                             "\"q\":2,\"enabled\":true}") == SONARE_OK);

  // Pre-set to a value the entry must overwrite, so a read that never writes
  // cannot pass as a zero count.
  size_t count = 0xDEADu;
  REQUIRE(sonare_eq_non_finite_discard_count(eq, &count) == SONARE_OK);
  REQUIRE(count == 0u);

  constexpr int kBlock = 64;
  std::vector<float> left(kBlock, 0.25f);
  std::vector<float> right(kBlock, 0.25f);
  float* channels[] = {left.data(), right.data()};

  // Control: an ordinary block counts nothing, so the increment below is
  // attributable to the poison rather than to processing at all.
  REQUIRE(sonare_eq_process(eq, channels, 2, kBlock) == SONARE_OK);
  REQUIRE(sonare_eq_non_finite_discard_count(eq, &count) == SONARE_OK);
  REQUIRE(count == 0u);

  // This entry scrubs nothing, unlike the mixer's block entry, so the poison
  // goes in as supplied and the recursive cells behind the band take it.
  left[8] = std::numeric_limits<float>::quiet_NaN();
  right[8] = std::numeric_limits<float>::quiet_NaN();
  REQUIRE(sonare_eq_process(eq, channels, 2, kBlock) == SONARE_OK);
  REQUIRE(sonare_eq_non_finite_discard_count(eq, &count) == SONARE_OK);
  // Both channels lost their cells and the block still adds one. Moving by two
  // here would report a stereo stream as twice as degraded as a mono one for the
  // same defect, over a width the caller passed rather than asked for.
  REQUIRE(count == 1u);

  REQUIRE(sonare_eq_non_finite_discard_count(nullptr, &count) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(count == 0u);
  REQUIRE(sonare_eq_non_finite_discard_count(eq, nullptr) == SONARE_ERROR_INVALID_PARAMETER);

  sonare_eq_destroy(eq);
}

TEST_CASE("C EQ discard reader retains counts beyond UINT32_MAX",
          "[c_api][mastering][non_finite][discard_width]") {
  if (std::numeric_limits<size_t>::max() <= UINT32_MAX) return;
  SonareEq* raw = nullptr;
  REQUIRE(sonare_eq_create(48000, 512, &raw) == SONARE_OK);
  std::unique_ptr<SonareEq, decltype(&sonare_eq_destroy)> eq(raw, sonare_eq_destroy);
  REQUIRE(
      sonare_eq_set_band(eq.get(), 0,
                         R"({"type":"peak","frequencyHz":1000,"gainDb":9,"q":2,"enabled":true})") ==
      SONARE_OK);
  sonare::rt::ProcessorDiscardTestAccess::add(eq->processor, UINT32_MAX);

  std::array<float, 64> samples{};
  samples[8] = std::numeric_limits<float>::quiet_NaN();
  float* channels[] = {samples.data()};
  REQUIRE(sonare_eq_process(eq.get(), channels, 1, samples.size()) == SONARE_OK);

  size_t count = 0;
  REQUIRE(sonare_eq_non_finite_discard_count(eq.get(), &count) == SONARE_OK);
  CHECK(count == size_t{UINT32_MAX} + 1);
}

TEST_CASE("C streaming chain discard reader retains counts beyond UINT32_MAX",
          "[c_api][mastering][non_finite][discard_width]") {
  if (std::numeric_limits<size_t>::max() <= UINT32_MAX) return;
  SonareStreamingMasteringChain* raw = nullptr;
  REQUIRE(create_chain_with_gain(R"({"eq.tilt.tiltDb":24})", 0.0f, 0.0f, &raw) == SONARE_OK);
  std::unique_ptr<SonareStreamingMasteringChain,
                  decltype(&sonare_streaming_mastering_chain_destroy)>
      chain(raw, sonare_streaming_mastering_chain_destroy);
  REQUIRE(sonare_streaming_mastering_chain_prepare(chain.get(), 48000, 128, 1) == SONARE_OK);
  seed_non_finite_discards(*chain->chain, UINT32_MAX);

  std::array<float, 128> samples;
  samples.fill(3.0e38f);
  REQUIRE(sonare_streaming_mastering_chain_process_mono(chain.get(), samples.data(),
                                                        samples.size()) == SONARE_OK);

  size_t count = 0;
  REQUIRE(sonare_streaming_mastering_chain_non_finite_discard_count(chain.get(), &count) ==
          SONARE_OK);
  CHECK(count == size_t{UINT32_MAX} + 1);
}

TEST_CASE("sonare_streaming_mastering_chain_non_finite_discard_count reports a lost stage",
          "[c_api][mastering][non_finite]") {
  constexpr int kSampleRate = 48000;
  constexpr int kBlockSize = 128;
  // A tilt shelf keeps recursive cells, which is what a discard is about. The
  // default chain has no such stage, so its count could stay at zero for a
  // reason unrelated to the entry.
  const char* config = R"({"eq.tilt.tiltDb":24})";
  SonareStreamingMasteringChain* chain = nullptr;
  REQUIRE(create_chain_with_gain(config, 0.0f, 0.0f, &chain) == SONARE_OK);
  REQUIRE(chain != nullptr);
  REQUIRE(sonare_streaming_mastering_chain_prepare(chain, kSampleRate, kBlockSize, 1) == SONARE_OK);

  // Pre-set to a value the entry must overwrite, so a read that never writes
  // cannot pass as a zero count.
  size_t count = 0xDEADu;
  REQUIRE(sonare_streaming_mastering_chain_non_finite_discard_count(chain, &count) == SONARE_OK);
  REQUIRE(count == 0u);

  // Control: an ordinary block counts nothing, so the increment below is
  // attributable to the level rather than to processing at all.
  std::vector<float> mono(kBlockSize, 0.25f);
  REQUIRE(sonare_streaming_mastering_chain_process_mono(chain, mono.data(), mono.size()) ==
          SONARE_OK);
  REQUIRE(sonare_streaming_mastering_chain_non_finite_discard_count(chain, &count) == SONARE_OK);
  REQUIRE(count == 0u);

  // Finite, so the entry accepts it, and large enough that the shelf's own
  // multiply leaves float range -- the chain refuses a non-finite sample, so
  // what a stage discards is always something the chain produced.
  std::fill(mono.begin(), mono.end(), 3.0e38f);
  REQUIRE(sonare_streaming_mastering_chain_process_mono(chain, mono.data(), mono.size()) ==
          SONARE_OK);
  REQUIRE(sonare_streaming_mastering_chain_non_finite_discard_count(chain, &count) == SONARE_OK);
  REQUIRE(count == 1u);

  REQUIRE(sonare_streaming_mastering_chain_non_finite_discard_count(nullptr, &count) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(count == 0u);
  REQUIRE(sonare_streaming_mastering_chain_non_finite_discard_count(chain, nullptr) ==
          SONARE_ERROR_INVALID_PARAMETER);

  sonare_streaming_mastering_chain_destroy(chain);
}

TEST_CASE("sonare_master_audio refuses a zero options.struct_size", "[c_api][mastering]") {
  const std::vector<float> samples(2048, 0.1f);
  SonareMasterAudioOptions options;
  sonare_master_audio_options_init(&options);
  REQUIRE(options.struct_size == sizeof(SonareMasterAudioOptions));
  options.struct_size = 0;

  SonareMasteringChainResult mono{};
  REQUIRE(sonare_master_audio(nullptr, samples.data(), samples.size(), 22050, nullptr, &options,
                              &mono) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()).find("options.struct_size") != std::string::npos);
  CHECK(mono.samples == nullptr);

  SonareMasteringChainStereoResult stereo{};
  REQUIRE(sonare_master_audio_stereo(nullptr, samples.data(), samples.data(), samples.size(), 22050,
                                     nullptr, &options, &stereo) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()).find("options.struct_size") != std::string::npos);
  CHECK(stereo.left == nullptr);
}

TEST_CASE("sonare_streaming_mastering_chain_create refuses a zero options.struct_size",
          "[c_api][mastering]") {
  SonareStreamingMasteringChainOptions options;
  sonare_streaming_mastering_chain_options_init(&options);
  REQUIRE(options.struct_size == sizeof(SonareStreamingMasteringChainOptions));
  CHECK(std::isnan(options.loudness_static_gain_db));
  CHECK(std::isnan(options.loudness_static_gain_peak_dbtp));
  options.struct_size = 0;

  SonareStreamingMasteringChain* chain = nullptr;
  REQUIRE(sonare_streaming_mastering_chain_create(nullptr, &options, &chain) ==
          SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()).find("options.struct_size") != std::string::npos);
  CHECK(chain == nullptr);
}

TEST_CASE("sonare_streaming_mastering_chain_create takes NULL options as the initialised ones",
          "[c_api][mastering]") {
  SonareStreamingMasteringChainOptions options;
  sonare_streaming_mastering_chain_options_init(&options);

  SonareStreamingMasteringChain* from_null = nullptr;
  SonareStreamingMasteringChain* from_init = nullptr;
  REQUIRE(sonare_streaming_mastering_chain_create(nullptr, nullptr, &from_null) == SONARE_OK);
  REQUIRE(sonare_streaming_mastering_chain_create(nullptr, &options, &from_init) == SONARE_OK);
  sonare_streaming_mastering_chain_destroy(from_null);
  sonare_streaming_mastering_chain_destroy(from_init);

  SonareStreamingMasteringChain* refused_null = nullptr;
  SonareStreamingMasteringChain* refused_init = nullptr;
  REQUIRE(sonare_streaming_mastering_chain_create("{", nullptr, &refused_null) ==
          SONARE_ERROR_INVALID_PARAMETER);
  const std::string null_message = sonare_last_error_message();
  REQUIRE(sonare_streaming_mastering_chain_create("{", &options, &refused_init) ==
          SONARE_ERROR_INVALID_PARAMETER);
  CHECK(null_message == sonare_last_error_message());
}

TEST_CASE("mastering chain entry points define the result on a rejected call",
          "[c_api][mastering]") {
  const std::vector<float> samples(2048, 0.1f);
  SonareMasteringChainResult mono;
  std::memset(&mono, 0xA5, sizeof(mono));
  REQUIRE(sonare_master_audio(nullptr, samples.data(), samples.size(), 0, nullptr, nullptr,
                              &mono) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(mono.samples == nullptr);
  CHECK(mono.length == 0);
  CHECK(mono.stages == nullptr);
  CHECK(mono.stages_count == 0);

  SonareMasteringChainStereoResult stereo;
  std::memset(&stereo, 0xA5, sizeof(stereo));
  REQUIRE(sonare_master_audio_stereo(nullptr, samples.data(), samples.data(), samples.size(), 0,
                                     nullptr, nullptr, &stereo) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(stereo.left == nullptr);
  CHECK(stereo.right == nullptr);
  CHECK(stereo.length == 0);
  CHECK(stereo.stages == nullptr);
}

TEST_CASE("every mastering chain entry point reports the true non-finite substitution count",
          "[c_api][mastering][non_finite]") {
  constexpr int kSampleRate = 48000;
  // A constant level whose makeup multiply overflows on every sample: the
  // compressor emits non-finite samples and the true-peak limiter replaces them.
  const std::vector<float> samples(4800, 1.0e4f);
  const char* overrides =
      R"({"dynamics.compressor.enabled":1,"dynamics.compressor.makeupGainDb":760,)"
      R"("maximizer.truePeakLimiter.enabled":1,"maximizer.truePeakLimiter.ceilingDbtp":-20,)"
      R"("maximizer.truePeakLimiter.oversampleFactor":1})";
  const auto never_cancel = [](void*) { return 0; };

  SonareMasteringChainResult reference{};
  REQUIRE(sonare_master_audio(nullptr, samples.data(), samples.size(), kSampleRate, overrides,
                              nullptr, &reference) == SONARE_OK);
  const size_t expected = reference.non_finite_substitution_count;
  REQUIRE(expected > 0);
  sonare_free_mastering_chain_result(&reference);

  SonareMasterAudioOptions defaults;
  sonare_master_audio_options_init(&defaults);
  SonareMasteringChainResult mono{};
  REQUIRE(sonare_master_audio(nullptr, samples.data(), samples.size(), kSampleRate, overrides,
                              &defaults, &mono) == SONARE_OK);
  CHECK(mono.non_finite_substitution_count == expected);
  sonare_free_mastering_chain_result(&mono);

  SonareMasterAudioOptions with_cancel = defaults;
  with_cancel.cancel_callback = never_cancel;

  SonareMasteringChainResult mono_cancel{};
  REQUIRE(sonare_master_audio(nullptr, samples.data(), samples.size(), kSampleRate, overrides,
                              &with_cancel, &mono_cancel) == SONARE_OK);
  CHECK(mono_cancel.non_finite_substitution_count == expected);
  sonare_free_mastering_chain_result(&mono_cancel);

  SonareMasteringChainStereoResult stereo{};
  REQUIRE(sonare_master_audio_stereo(nullptr, samples.data(), samples.data(), samples.size(),
                                     kSampleRate, overrides, nullptr, &stereo) == SONARE_OK);
  CHECK(stereo.non_finite_substitution_count > 0);
  const size_t stereo_expected = stereo.non_finite_substitution_count;
  sonare_free_mastering_chain_stereo_result(&stereo);

  SonareMasteringChainStereoResult stereo_defaults{};
  REQUIRE(sonare_master_audio_stereo(nullptr, samples.data(), samples.data(), samples.size(),
                                     kSampleRate, overrides, &defaults,
                                     &stereo_defaults) == SONARE_OK);
  CHECK(stereo_defaults.non_finite_substitution_count == stereo_expected);
  sonare_free_mastering_chain_stereo_result(&stereo_defaults);

  SonareMasteringChainStereoResult stereo_cancel{};
  REQUIRE(sonare_master_audio_stereo(nullptr, samples.data(), samples.data(), samples.size(),
                                     kSampleRate, overrides, &with_cancel,
                                     &stereo_cancel) == SONARE_OK);
  CHECK(stereo_cancel.non_finite_substitution_count == stereo_expected);
  sonare_free_mastering_chain_stereo_result(&stereo_cancel);
}

namespace {

// A deterministic broadband signal, so a resampled copy differs from a reinterpreted one.
std::vector<float> rate_test_noise(size_t length, uint32_t seed, float gain) {
  std::vector<float> out(length);
  uint32_t state = seed;
  for (auto& sample : out) {
    state = state * 1664525u + 1013904223u;
    sample = gain * (static_cast<float>(state >> 8) / static_cast<float>(1u << 24) - 0.5f);
  }
  return out;
}

std::vector<float> resampled_by_c_abi(const std::vector<float>& samples, int src_sr,
                                      int target_sr) {
  float* out = nullptr;
  size_t out_length = 0;
  REQUIRE(sonare_resample(samples.data(), samples.size(), src_sr, target_sr, &out, &out_length) ==
          SONARE_OK);
  std::vector<float> result(out, out + out_length);
  sonare_free_floats(out);
  return result;
}

std::vector<float> pair_process(const std::vector<float>& source, const std::vector<float>& ref,
                                int reference_sample_rate, int sample_rate) {
  const SonareMasteringParam params[] = {{"mix", 0.5}};
  SonareMasteringResult out{};
  REQUIRE(sonare_mastering_apply_pair_processor("match.abCrossfade", source.data(), source.size(),
                                                ref.data(), ref.size(), reference_sample_rate,
                                                sample_rate, params, 1, &out) == SONARE_OK);
  REQUIRE(out.sample_rate == sample_rate);
  std::vector<float> samples(out.samples, out.samples + out.length);
  sonare_free_mastering_result(&out);
  return samples;
}

std::vector<float> pair_process_stereo(const std::vector<float>& source,
                                       const std::vector<float>& ref, int reference_sample_rate,
                                       int sample_rate) {
  const SonareMasteringParam params[] = {{"mix", 0.25}};
  SonareMasteringStereoResult out{};
  REQUIRE(sonare_mastering_apply_pair_processor_stereo(
              "match.abCrossfade", source.data(), source.data(), source.size(), ref.data(),
              ref.data(), ref.size(), reference_sample_rate, sample_rate, params, 1,
              &out) == SONARE_OK);
  std::vector<float> samples(out.left, out.left + out.length);
  samples.insert(samples.end(), out.right, out.right + out.length);
  sonare_free_mastering_stereo_result(&out);
  return samples;
}

std::string pair_analyze(const char* name, const std::vector<float>& source,
                         const std::vector<float>& ref, int reference_sample_rate,
                         int sample_rate) {
  char* json = nullptr;
  REQUIRE(sonare_mastering_analyze_pair(name, source.data(), source.size(), ref.data(), ref.size(),
                                        reference_sample_rate, sample_rate, nullptr, 0,
                                        &json) == SONARE_OK);
  std::string text(json);
  sonare_free_string(json);
  return text;
}

struct LoudnessMatchOutput {
  std::vector<float> samples;
  SonareLoudnessMatch match{};
};

LoudnessMatchOutput ab_match(const std::vector<float>& source, const std::vector<float>& ref,
                             int reference_sample_rate, int sample_rate) {
  LoudnessMatchOutput result;
  float* out = nullptr;
  size_t out_length = 0;
  REQUIRE(sonare_mastering_ab_match_loudness(source.data(), source.size(), ref.data(), ref.size(),
                                             reference_sample_rate, sample_rate, &out, &out_length,
                                             &result.match) == SONARE_OK);
  result.samples.assign(out, out + out_length);
  sonare_free_floats(out);
  return result;
}

LoudnessMatchOutput ab_match_stereo(const std::vector<float>& source, const std::vector<float>& ref,
                                    int reference_sample_rate, int sample_rate) {
  LoudnessMatchOutput result;
  std::vector<float> right(source.size());
  for (size_t i = 0; i < source.size(); ++i) right[i] = -0.5f * source[i];
  float* out_left = nullptr;
  float* out_right = nullptr;
  size_t out_length = 0;
  REQUIRE(sonare_mastering_ab_match_loudness_stereo(
              source.data(), right.data(), source.size(), ref.data(), ref.data(), ref.size(),
              reference_sample_rate, sample_rate, &out_left, &out_right, &out_length,
              &result.match) == SONARE_OK);
  result.samples.assign(out_left, out_left + out_length);
  result.samples.insert(result.samples.end(), out_right, out_right + out_length);
  sonare_free_floats(out_left);
  sonare_free_floats(out_right);
  return result;
}

bool same_match(const SonareLoudnessMatch& a, const SonareLoudnessMatch& b) {
  return a.reference_lufs == b.reference_lufs && a.source_lufs == b.source_lufs &&
         a.applied_gain_db == b.applied_gain_db &&
         a.matched_true_peak_dbtp == b.matched_true_peak_dbtp;
}

// Matches a fresh equalizer with sonare_eq_match and returns a probe signal run through it.
std::vector<float> eq_matched_probe(const std::vector<float>& source, const std::vector<float>& ref,
                                    int reference_sample_rate, int sample_rate) {
  constexpr int kBlock = 4096;
  SonareEq* eq = nullptr;
  REQUIRE(sonare_eq_create(48000, kBlock, &eq) == SONARE_OK);
  REQUIRE(eq != nullptr);
  REQUIRE(sonare_eq_match(eq, source.data(), source.size(), sample_rate, ref.data(), ref.size(),
                          reference_sample_rate, 6) == SONARE_OK);
  std::vector<float> left = rate_test_noise(kBlock, 99u, 0.5f);
  std::vector<float> right = left;
  float* channels[] = {left.data(), right.data()};
  REQUIRE(sonare_eq_process(eq, channels, 2, kBlock) == SONARE_OK);
  sonare_eq_destroy(eq);
  return left;
}

}  // namespace

TEST_CASE("pair entries resample a reference at another rate onto the source rate",
          "[c_api][mastering][pair-rate]") {
  constexpr int kSourceRate = 48000;
  constexpr int kReferenceRate = 32000;
  const std::vector<float> source = rate_test_noise(24000, 7u, 0.4f);
  const std::vector<float> reference = rate_test_noise(16000, 11u, 0.6f);
  const std::vector<float> resampled = resampled_by_c_abi(reference, kReferenceRate, kSourceRate);
  REQUIRE(resampled.size() != reference.size());

  SECTION("mono processor") {
    const auto expected = pair_process(source, resampled, kSourceRate, kSourceRate);
    CHECK(sonare::test::ranges_within_roundoff(
        pair_process(source, reference, kReferenceRate, kSourceRate), expected));
    // Control: the raw reference read at the source rate is a different signal.
    CHECK_FALSE(sonare::test::ranges_within_roundoff(
        pair_process(source, reference, kSourceRate, kSourceRate), expected));
  }

  SECTION("stereo processor") {
    const auto expected = pair_process_stereo(source, resampled, kSourceRate, kSourceRate);
    CHECK(sonare::test::ranges_within_roundoff(
        pair_process_stereo(source, reference, kReferenceRate, kSourceRate), expected));
    CHECK_FALSE(sonare::test::ranges_within_roundoff(
        pair_process_stereo(source, reference, kSourceRate, kSourceRate), expected));
  }

  SECTION("analyses") {
    for (const char* name : {"match.referenceLoudness", "match.matchEqCurve"}) {
      INFO(name);
      const std::string expected = pair_analyze(name, source, resampled, kSourceRate, kSourceRate);
      CHECK(sonare::test::json_within_roundoff(
          sonare::util::json::parse_strict(
              pair_analyze(name, source, reference, kReferenceRate, kSourceRate)),
          sonare::util::json::parse_strict(expected)));
      CHECK_FALSE(sonare::test::json_within_roundoff(
          sonare::util::json::parse_strict(
              pair_analyze(name, source, reference, kSourceRate, kSourceRate)),
          sonare::util::json::parse_strict(expected)));
    }
  }

  SECTION("equal rates are the base form bit for bit") {
    const SonareMasteringParam params[] = {{"mix", 0.5}};
    SonareMasteringResult base{};
    REQUIRE(sonare_mastering_apply_pair_processor("match.abCrossfade", source.data(), source.size(),
                                                  source.data(), source.size(), kSourceRate,
                                                  kSourceRate, params, 1, &base) == SONARE_OK);
    CHECK(std::vector<float>(base.samples, base.samples + base.length) ==
          pair_process(source, source, kSourceRate, kSourceRate));
    sonare_free_mastering_result(&base);

    char* json = nullptr;
    REQUIRE(sonare_mastering_analyze_pair("match.referenceLoudness", source.data(), source.size(),
                                          source.data(), source.size(), kSourceRate, kSourceRate,
                                          nullptr, 0, &json) == SONARE_OK);
    CHECK(std::string(json) ==
          pair_analyze("match.referenceLoudness", source, source, kSourceRate, kSourceRate));
    sonare_free_string(json);
  }

  SECTION("a reference rate <= 0 is refused") {
    for (const int bad_rate : {0, -1}) {
      SonareMasteringResult out{};
      CHECK(sonare_mastering_apply_pair_processor("match.abCrossfade", source.data(), source.size(),
                                                  reference.data(), reference.size(), bad_rate,
                                                  kSourceRate, nullptr, 0,
                                                  &out) == SONARE_ERROR_INVALID_PARAMETER);
      SonareMasteringStereoResult stereo{};
      CHECK(sonare_mastering_apply_pair_processor_stereo(
                "match.abCrossfade", source.data(), source.data(), source.size(), reference.data(),
                reference.data(), reference.size(), bad_rate, kSourceRate, nullptr, 0,
                &stereo) == SONARE_ERROR_INVALID_PARAMETER);
      char* json = nullptr;
      CHECK(sonare_mastering_analyze_pair("match.referenceLoudness", source.data(), source.size(),
                                          reference.data(), reference.size(), bad_rate, kSourceRate,
                                          nullptr, 0, &json) == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(json == nullptr);
    }
  }
}

TEST_CASE("pair delay estimate is in source-rate samples", "[c_api][mastering][pair-rate]") {
  constexpr int kSourceRate = 48000;
  constexpr int kReferenceRate = 32000;
  constexpr size_t kDelay = 100;
  const std::vector<float> signal = rate_test_noise(16000, 23u, 0.5f);
  std::vector<float> reference(kDelay, 0.0f);
  reference.insert(reference.end(), signal.begin(), signal.end());
  const std::vector<float> source = resampled_by_c_abi(signal, kReferenceRate, kSourceRate);

  const auto json = sonare::util::json::parse_strict(pair_analyze(
      "match.estimateReferenceDelaySamples", source, reference, kReferenceRate, kSourceRate));
  const double expected = static_cast<double>(kDelay) * kSourceRate / kReferenceRate;
  CHECK(std::fabs(json["delaySamples"].as_number() - expected) <= 1.0);
}

TEST_CASE("A/B loudness match resamples a reference at another rate",
          "[c_api][mastering][pair-rate][ab-match]") {
  constexpr int kSourceRate = 48000;
  constexpr int kReferenceRate = 32000;
  const std::vector<float> source = generate_sine(220.0f, kSourceRate, 1.0f);
  std::vector<float> reference = rate_test_noise(48000, 5u, 0.8f);
  const std::vector<float> resampled = resampled_by_c_abi(reference, kReferenceRate, kSourceRate);

  SECTION("mono") {
    const auto expected = ab_match(source, resampled, kSourceRate, kSourceRate);
    const auto actual = ab_match(source, reference, kReferenceRate, kSourceRate);
    CHECK(actual.samples == expected.samples);
    CHECK(same_match(actual.match, expected.match));
    CHECK_FALSE(
        same_match(ab_match(source, reference, kSourceRate, kSourceRate).match, expected.match));
  }

  SECTION("stereo") {
    const auto expected = ab_match_stereo(source, resampled, kSourceRate, kSourceRate);
    const auto actual = ab_match_stereo(source, reference, kReferenceRate, kSourceRate);
    CHECK(actual.samples == expected.samples);
    CHECK(same_match(actual.match, expected.match));
    CHECK_FALSE(same_match(ab_match_stereo(source, reference, kSourceRate, kSourceRate).match,
                           expected.match));
  }

  SECTION("a reference rate <= 0 is refused") {
    for (const int bad_rate : {0, -1}) {
      float* out = nullptr;
      size_t out_length = 0;
      CHECK(sonare_mastering_ab_match_loudness(
                source.data(), source.size(), reference.data(), reference.size(), bad_rate,
                kSourceRate, &out, &out_length, nullptr) == SONARE_ERROR_INVALID_PARAMETER);
      float* stereo_left = nullptr;
      float* stereo_right = nullptr;
      size_t stereo_length = 0;
      CHECK(sonare_mastering_ab_match_loudness_stereo(
                source.data(), source.data(), source.size(), reference.data(), reference.data(),
                reference.size(), bad_rate, kSourceRate, &stereo_left, &stereo_right,
                &stereo_length, nullptr) == SONARE_ERROR_INVALID_PARAMETER);
    }
  }
}

TEST_CASE("EQ match resamples a reference at another rate", "[c_api][mastering][pair-rate][eq]") {
  constexpr int kSourceRate = 48000;
  constexpr int kReferenceRate = 32000;
  std::vector<float> source = generate_sine(1000.0f, kSourceRate, 1.0f);
  for (auto& sample : source) sample *= 0.1f;
  const std::vector<float> reference = rate_test_noise(20000, 31u, 0.7f);
  const std::vector<float> resampled = resampled_by_c_abi(reference, kReferenceRate, kSourceRate);

  const auto expected = eq_matched_probe(source, resampled, kSourceRate, kSourceRate);
  CHECK(sonare::test::ranges_within_roundoff(
      eq_matched_probe(source, reference, kReferenceRate, kSourceRate), expected));
  CHECK_FALSE(sonare::test::ranges_within_roundoff(
      eq_matched_probe(source, reference, kSourceRate, kSourceRate), expected));

  SECTION("equal rates are the base form bit for bit") {
    constexpr int kBlock = 4096;
    SonareEq* eq = nullptr;
    REQUIRE(sonare_eq_create(48000, kBlock, &eq) == SONARE_OK);
    REQUIRE(eq != nullptr);
    REQUIRE(sonare_eq_match(eq, source.data(), source.size(), kSourceRate, source.data(),
                            source.size(), kSourceRate, 6) == SONARE_OK);
    std::vector<float> left = rate_test_noise(kBlock, 99u, 0.5f);
    std::vector<float> right = left;
    float* channels[] = {left.data(), right.data()};
    REQUIRE(sonare_eq_process(eq, channels, 2, kBlock) == SONARE_OK);
    sonare_eq_destroy(eq);
    CHECK(left == eq_matched_probe(source, source, kSourceRate, kSourceRate));
  }

  SECTION("a reference rate <= 0 is refused") {
    SonareEq* eq = nullptr;
    REQUIRE(sonare_eq_create(48000, 512, &eq) == SONARE_OK);
    REQUIRE(eq != nullptr);
    for (const int bad_rate : {0, -1}) {
      REQUIRE(sonare_eq_match(eq, source.data(), source.size(), kSourceRate, reference.data(),
                              reference.size(), bad_rate, 6) == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(std::string(sonare_last_error_message()) ==
            "reference_sample_rate must be an integer in [8000, 384000]");
    }
    sonare_eq_destroy(eq);
  }
}

#endif

TEST_CASE("sonare_mastering_apply_processor runs eq.shelving with no params at a low rate",
          "[c_api][mastering]") {
  for (const int rate : {8000, 16000}) {
    INFO("rate " << rate);
    auto samples = generate_sine(440.0f, rate, 0.25f);
    SonareMasteringResult result{};
    REQUIRE(sonare_mastering_apply_processor("eq.shelving", samples.data(), samples.size(), rate,
                                             nullptr, 0, &result) == SONARE_OK);
    REQUIRE(result.samples != nullptr);
    REQUIRE(result.length == samples.size());
    sonare_free_mastering_result(&result);
  }
}

TEST_CASE("an unknown insert key is kept as a shape refusal and a later domain refusal replaces it",
          "[c_api][mastering]") {
  int latency = -1;
  int tail = -1;
  REQUIRE(sonare_mastering_insert_timing("saturation.softClipper", "{\"alpha\":2}", 48000, &latency,
                                         &tail) == SONARE_ERROR_INVALID_PARAMETER);
  const sonare::SonareParameterRefusal* unknown = sonare_c_detail::last_parameter_refusal();
  REQUIRE(unknown != nullptr);
  CHECK(unknown->shape_error());

  // A domain refusal on the same thread carries no shape over from the one before it.
  REQUIRE(sonare_mastering_insert_timing("saturation.softClipper", "{\"driveDb\":1e9}", 48000,
                                         &latency, &tail) == SONARE_ERROR_INVALID_PARAMETER);
  const sonare::SonareParameterRefusal* domain = sonare_c_detail::last_parameter_refusal();
  REQUIRE(domain != nullptr);
  CHECK_FALSE(domain->shape_error());

  // Nor does a failure that is no parameter refusal at all.
  REQUIRE(sonare_mastering_insert_timing("saturation.softClipper", "{\"alpha\":2}", 48000, &latency,
                                         &tail) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_mastering_insert_timing("saturation.noSuchThing", "{}", 48000, &latency, &tail) ==
          SONARE_ERROR_INVALID_PARAMETER);
  CHECK(sonare_c_detail::last_parameter_refusal() == nullptr);
}

TEST_CASE("chain results carry the loudness stage gain, NaN where it was not measured",
          "[c_api][mastering][loudness]") {
  constexpr int kSampleRate = 22050;
  const auto tone = generate_sine(440.0f, kSampleRate, 2.0f);
  const std::vector<float> silence(tone.size(), 0.0f);
  const char* enabled = "{\"loudness.enabled\":1,\"loudness.targetLufs\":-14}";
  const char* disabled = "{\"loudness.enabled\":0}";

  auto mono = [&](const std::vector<float>& input, const char* overrides) {
    SonareMasteringChainResult out{};
    REQUIRE(sonare_master_audio(nullptr, input.data(), input.size(), kSampleRate, overrides,
                                nullptr, &out) == SONARE_OK);
    const std::pair<float, float> gains{out.loudness_gain_db, out.report.loudness_gain_db};
    sonare_free_mastering_chain_result(&out);
    return gains;
  };
  auto stereo = [&](const std::vector<float>& input, const char* overrides) {
    SonareMasteringChainStereoResult out{};
    REQUIRE(sonare_master_audio_stereo(nullptr, input.data(), input.data(), input.size(),
                                       kSampleRate, overrides, nullptr, &out) == SONARE_OK);
    const std::pair<float, float> gains{out.loudness_gain_db, out.report.loudness_gain_db};
    sonare_free_mastering_chain_stereo_result(&out);
    return gains;
  };

  auto check = [&](auto run) {
    const auto applied = run(tone, enabled);
    CHECK(std::isfinite(applied.first));
    CHECK(applied.first != 0.0f);
    CHECK(applied.second == applied.first);

    const auto off = run(tone, disabled);
    CHECK(std::isnan(off.first));
    CHECK(std::isnan(off.second));

    const auto silent = run(silence, enabled);
    CHECK(std::isnan(silent.first));
    CHECK(std::isnan(silent.second));
  };
  check(mono);
  check(stereo);
}

#ifdef SONARE_WITH_MASTERING
namespace {

// A tone clipped flat at 0.5, with one held run longer than declip reconstructs.
std::vector<float> clipped_tone_with_long_run() {
  std::vector<float> samples = generate_sine(220.0f, 48000, 0.25f);
  for (float& sample : samples) sample = std::clamp(sample * 2.0f, -0.5f, 0.5f);
  std::fill(samples.begin() + 2000, samples.begin() + 2800, 0.5f);
  return samples;
}

}  // namespace

TEST_CASE("a C mastering result carries each stage count only when its stage ran",
          "[c_api][mastering]") {
  const std::vector<float> clipped = clipped_tone_with_long_run();
  const SonareMasteringParam declip_params[] = {{"clipThresholdDb", -6.5}};
  const auto expected = sonare::mastering::api::apply_named_processor(
      "repair.declip", clipped.data(), clipped.size(), 48000, {{"clipThresholdDb", -6.5}});
  REQUIRE(expected.declip_unreconstructed_runs.has_value());
  REQUIRE(*expected.declip_unreconstructed_runs > 0);

  SonareMasteringResult declipped{};
  REQUIRE(sonare_mastering_apply_processor("repair.declip", clipped.data(), clipped.size(), 48000,
                                           declip_params, 1, &declipped) == SONARE_OK);
  CHECK(declipped.has_declip_unreconstructed_runs == 1);
  CHECK(declipped.declip_unreconstructed_runs == *expected.declip_unreconstructed_runs);
  CHECK(declipped.has_quantize_clipped_samples == 0);
  CHECK(declipped.quantize_clipped_samples == 0);
  sonare_free_mastering_result(&declipped);

  // Two of the four samples sit past full scale; exactly 1.0 is not counted.
  const std::vector<float> hot = {0.25f, 1.5f, -2.0f, 1.0f};
  const SonareMasteringParam bits[] = {{"targetBits", 16}};
  SonareMasteringResult quantized{};
  REQUIRE(sonare_mastering_apply_processor("final.bitDepth", hot.data(), hot.size(), 48000, bits, 1,
                                           &quantized) == SONARE_OK);
  CHECK(quantized.has_quantize_clipped_samples == 1);
  CHECK(quantized.quantize_clipped_samples == 2);
  CHECK(quantized.has_declip_unreconstructed_runs == 0);
  sonare_free_mastering_result(&quantized);

  // A None dither quantizes nothing, so it leaves the count absent rather than 0.
  const SonareMasteringParam no_dither[] = {{"type", 0}};
  SonareMasteringResult undithered{};
  REQUIRE(sonare_mastering_apply_processor("final.dither", hot.data(), hot.size(), 48000, no_dither,
                                           1, &undithered) == SONARE_OK);
  CHECK(undithered.has_quantize_clipped_samples == 0);
  sonare_free_mastering_result(&undithered);

  const std::vector<float> quiet = {0.25f, -0.5f, 0.75f, 1.0f};
  SonareMasteringStereoResult stereo{};
  REQUIRE(sonare_mastering_apply_processor_stereo("final.bitDepth", hot.data(), quiet.data(),
                                                  hot.size(), 48000, bits, 1,
                                                  &stereo) == SONARE_OK);
  CHECK(stereo.has_quantize_clipped_samples == 1);
  CHECK(stereo.quantize_clipped_samples == 2);
  CHECK(stereo.has_declip_unreconstructed_runs == 0);
  sonare_free_mastering_stereo_result(&stereo);
}

TEST_CASE("a C mastering chain result carries the declip count only when declip ran",
          "[c_api][mastering]") {
  const std::vector<float> clipped = clipped_tone_with_long_run();
  SonareMasteringChainResult with_declip{};
  REQUIRE(sonare_master_audio(nullptr, clipped.data(), clipped.size(), 48000,
                              R"({"repair":{"declip":{"enabled":true}}})", nullptr,
                              &with_declip) == SONARE_OK);
  CHECK(with_declip.has_declip_unreconstructed_runs == 1);
  sonare_free_mastering_chain_result(&with_declip);

  SonareMasteringChainStereoResult without{};
  REQUIRE(sonare_master_audio_stereo(nullptr, clipped.data(), clipped.data(), clipped.size(), 48000,
                                     "{}", nullptr, &without) == SONARE_OK);
  CHECK(without.has_declip_unreconstructed_runs == 0);
  CHECK(without.declip_unreconstructed_runs == 0);
  sonare_free_mastering_chain_stereo_result(&without);
}
#endif

TEST_CASE("mastering processors refuse a sizing parameter past its ceiling by name and bound",
          "[c_api][mastering][size-admission]") {
  using Catch::Matchers::ContainsSubstring;
  const std::vector<float> samples(256, 0.125f);
  struct Case {
    const char* processor;
    bool stereo;
    std::vector<SonareMasteringParam> params;
    const char* key;
    const char* bound;
  };
  const std::vector<Case> cases = {
      {"dynamics.limiter", false, {{"lookaheadMs", 1.0e6}}, "lookaheadMs", "5000"},
      {"maximizer.truePeakLimiter", false, {{"lookaheadMs", 5000.5}}, "lookaheadMs", "5000"},
      {"multiband.compressor",
       false,
       {{"mode", 3.0}, {"firKernelSize", 2147483647.0}},
       "firKernelSize",
       "65535"},
      {"eq.linearPhase", false, {{"fftSize", 1048576.0}}, "fftSize", "524288"},
      {"stereo.phaseAlign", true, {{"delaySamples", 192001.0}}, "delaySamples", "192000"},
  };
  for (const Case& c : cases) {
    CAPTURE(c.processor);
    SonareError error = SONARE_OK;
    if (c.stereo) {
      SonareMasteringStereoResult out{};
      error = sonare_mastering_apply_processor_stereo(c.processor, samples.data(), samples.data(),
                                                      samples.size(), 48000, c.params.data(),
                                                      c.params.size(), &out);
      CHECK(out.left == nullptr);
      if (error == SONARE_OK) sonare_free_mastering_stereo_result(&out);
    } else {
      SonareMasteringResult out{};
      error = sonare_mastering_apply_processor(c.processor, samples.data(), samples.size(), 48000,
                                               c.params.data(), c.params.size(), &out);
      CHECK(out.samples == nullptr);
      if (error == SONARE_OK) sonare_free_mastering_result(&out);
    }
    CHECK(error == SONARE_ERROR_INVALID_PARAMETER);
    const std::string message = sonare_last_error_message();
    CHECK_THAT(message, ContainsSubstring(c.key));
    CHECK_THAT(message, ContainsSubstring(c.bound));
  }
}
