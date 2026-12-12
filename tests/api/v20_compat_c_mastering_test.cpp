/// @file v20_compat_c_mastering_test.cpp
/// @brief Earlier C spellings and ABI counter values that stay supported.

#include <sonare/sonare_c.h>

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <vector>

#include "util/constants.h"

namespace {

using sonare::constants::kTwoPi;

std::vector<float> quiet_sine(int sample_rate) {
  std::vector<float> samples(static_cast<size_t>(sample_rate));
  for (size_t i = 0; i < samples.size(); ++i) {
    samples[i] = 0.2f * std::sin(static_cast<float>(kTwoPi) * 440.0f * static_cast<float>(i) /
                                 static_cast<float>(sample_rate));
  }
  return samples;
}

}  // namespace

TEST_CASE("sonare_mastering_process keeps its earlier spelling", "[v20_compat][c_api][mastering]") {
  const auto samples = quiet_sine(22050);
  SonareMasteringConfig config;
  sonare_mastering_config_init(&config);
  config.target_lufs = -18.0f;
  config.ceiling_dbtp = -1.0f;

  SonareMasteringResult old_result{};
  SonareMasteringResult new_result{};
  REQUIRE(sonare_mastering_process(samples.data(), samples.size(), 22050, &config, &old_result) ==
          SONARE_OK);
  REQUIRE(sonare_mastering_normalize_loudness(samples.data(), samples.size(), 22050, &config,
                                              &new_result) == SONARE_OK);

  REQUIRE(old_result.length == new_result.length);
  REQUIRE(old_result.sample_rate == new_result.sample_rate);
  REQUIRE(old_result.output_lufs == new_result.output_lufs);
  REQUIRE(old_result.applied_gain_db == new_result.applied_gain_db);
  for (size_t i = 0; i < old_result.length; ++i) {
    REQUIRE(old_result.samples[i] == new_result.samples[i]);
  }
  sonare_free_mastering_result(&old_result);
  sonare_free_mastering_result(&new_result);

  SonareMasteringResult refused{};
  REQUIRE(sonare_mastering_process(nullptr, samples.size(), 22050, &config, &refused) ==
          SONARE_ERROR_INVALID_PARAMETER);
}

TEST_CASE("The ABI counters hold their earlier values", "[v20_compat][c_api]") {
  STATIC_REQUIRE(SONARE_FEATURE_ABI_VERSION == 8u);
  STATIC_REQUIRE(SONARE_ENGINE_ABI_VERSION == 4u);
  REQUIRE(sonare_abi_version() == 0x06040308u);
  REQUIRE(sonare_engine_abi_version() == 4u);
}
