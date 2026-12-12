// A parameter the caller spells must reach the processor. The failure this file
// guards against is silent: the value is dropped, the factory default runs, and
// nothing is raised, so only an assertion on the built config can see it. Three
// shapes have occurred and each has a case below — a field the named-processor
// branch never read, a per-band group populated only down to the crossover, and
// fields absent from the flat and JSON mappings alike, so no binding could
// reach them and a round-trip lost them.
//
// These assert on the resulting config struct rather than on audio, so a
// failure names the field instead of a spectrum.

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "core/audio.h"
#include "mastering/api/chain.h"
#include "mastering/api/insert_construction.h"
#include "mastering/api/insert_factory.h"
#include "mastering/api/named_processor.h"
#include "mastering/api/param_map.h"
#include "mastering/api/processor_params.h"
#include "mastering/api/repair_params.h"
#include "mastering/dynamics/compressor.h"
#include "mastering/dynamics/sidechain_router.h"
#include "mastering/maximizer/loudness_optimize.h"
#include "mastering/maximizer/true_peak_limiter.h"
#include "mastering/multiband/multiband_compressor.h"
#include "mastering/multiband/multiband_expander.h"
#include "mastering/multiband/multiband_limiter.h"
#include "mastering/multiband/multiband_saturation.h"
#include "mastering/repair/declip.h"
#include "mastering/saturation/exciter.h"
#include "mastering/saturation/hard_clipper.h"
#include "mastering/saturation/pedal.h"
#include "mastering/saturation/soft_clipper.h"
#include "mastering/saturation/tape.h"
#include "mastering/saturation/waveshaper.h"
#include "mastering/spectral/presence_enhancer.h"
#include "rt/aliasing_control.h"
#include "support/audio_fixtures.h"
#include "support/float_roundoff.h"
#include "util/constants.h"
#include "util/exception.h"
#include "util/json.h"

namespace {

using sonare::mastering::api::apply_named_processor_stereo;
using sonare::mastering::api::chain_config_from_json;
using sonare::mastering::api::chain_config_to_json;
using sonare::mastering::api::make_insert;
using sonare::mastering::api::MasteringChainConfig;
using sonare::mastering::api::Param;
using sonare::mastering::api::parse_chain_config_params;
using sonare::mastering::api::detail::f;
using sonare::mastering::api::detail::i;
using sonare::mastering::api::detail::make_map;
using sonare::mastering::api::detail::populate_compressor_bands;

}  // namespace

TEST_CASE("mastering flat parameters reject non-finite and unrepresentable values",
          "[mastering][params][numeric]") {
  using sonare::SonareException;

  const double invalid_values[] = {std::numeric_limits<double>::quiet_NaN(),
                                   std::numeric_limits<double>::infinity(),
                                   -std::numeric_limits<double>::infinity(), 1.0e300, -1.0e300};
  for (double value : invalid_values) {
    INFO("value=" << value);
    REQUIRE_THROWS_AS(make_map({{"delayMs", value}}), SonareException);
    REQUIRE_THROWS_AS(
        parse_chain_config_params(std::vector<Param>{{"stereo.imager.width", value}}.data(), 1),
        SonareException);
  }

  REQUIRE_THROWS_AS(make_insert("stereo.haasEnhancer", R"({"delayMs":1e300})"), SonareException);
}

TEST_CASE("mastering integer parameters refuse a fractional value instead of rounding it",
          "[mastering][params][numeric]") {
  using sonare::SonareException;

  // Returns what a call refused with, or "" when it did not refuse — which is
  // the case this guards against: 512.7 used to arrive as 513, in range and
  // indistinguishable downstream from a value the caller actually wrote.
  const auto refusal = [](auto&& call) -> std::string {
    try {
      call();
    } catch (const SonareException& error) {
      return error.what();
    }
    return {};
  };

  const std::string named_key = refusal([] {
    parse_chain_config_params(std::vector<Param>{{"repair.denoise.hopLength", 512.7}}.data(), 1);
  });
  CAPTURE(named_key);
  CHECK(named_key.find("repair.denoise.hopLength") != std::string::npos);
  CHECK(named_key.find("whole number") != std::string::npos);

  // The table dispatch names the key it was handed.
  const std::string table_field = refusal([] {
    parse_chain_config_params(std::vector<Param>{{"saturation.tape.oversampleFactor", 2.5}}.data(),
                              1);
  });
  CAPTURE(table_field);
  CHECK(table_field.find("saturation.tape.oversampleFactor") != std::string::npos);
  CHECK(table_field.find("whole number") != std::string::npos);

  // Fractional and out-of-range stay separable: a caller can only act on the
  // one they made, and one message for both sent them after the wrong mistake.
  const std::string too_large = refusal([] {
    parse_chain_config_params(std::vector<Param>{{"repair.denoise.hopLength", 1.0e18}}.data(), 1);
  });
  CAPTURE(too_large);
  CHECK(too_large.find("out of range") != std::string::npos);
  CHECK(too_large.find("whole number") == std::string::npos);

  // The per-processor path spells its own keys and carries them too.
  const std::string processor_key =
      refusal([] { i(make_map(std::vector<Param>{{"lpcOrder", 24.5}}), "lpcOrder", 16); });
  CAPTURE(processor_key);
  CHECK(processor_key.find("lpcOrder") != std::string::npos);
  CHECK(processor_key.find("whole number") != std::string::npos);

  // An enum selector indexes a closed set, so a fractional one names no
  // enumerator; rounding it used to pick a neighbour the caller never asked for.
  const std::string enum_selector =
      refusal([] { make_insert("saturation.hardClipper", R"({"aliasing":1.5})"); });
  CAPTURE(enum_selector);
  CHECK(enum_selector.find("whole number") != std::string::npos);
}

// --- a removed field is refused, not ignored ---------------------------------

TEST_CASE("repair.declip refuses the removed lpcBlend on every path",
          "[mastering][repair][declip][param_wiring]") {
  using sonare::SonareException;
  const auto refusal = [](auto&& call) -> std::string {
    try {
      call();
    } catch (const SonareException& error) {
      return error.what();
    }
    return {};
  };

  const std::string flat = refusal([] {
    parse_chain_config_params(std::vector<Param>{{"repair.declip.lpcBlend", 0.65}}.data(), 1);
  });
  CAPTURE(flat);
  CHECK(flat.find("repair.declip.lpcBlend") != std::string::npos);

  const std::vector<float> silence(256, 0.0f);
  const std::string named = refusal([&] {
    sonare::mastering::api::apply_named_processor("repair.declip", silence.data(), silence.size(),
                                                  48000, {{"lpcBlend", 0.65}});
  });
  CAPTURE(named);
  CHECK(named.find("lpcBlend") != std::string::npos);
}

// --- per-band groups populated only down to the crossover -------------------

TEST_CASE("multiband per-band params populate via the shared helper",
          "[mastering][multiband][param_wiring]") {
  // The named-processor path calls populate_compressor_bands() after building
  // the crossover. Distinct band0 vs band1 thresholds must survive (not all
  // collapse to the factory default of -18 dB).
  sonare::mastering::multiband::MultibandCompressorConfig config;
  const float default_threshold = config.bands.at(0).threshold_db;
  REQUIRE(default_threshold == -18.0f);

  const std::vector<Param> params{{"band0.thresholdDb", -30.0},
                                  {"band0.ratio", 4.0},
                                  {"band1.thresholdDb", -12.0},
                                  {"band2.thresholdDb", -6.0}};
  populate_compressor_bands(config, make_map(params));

  REQUIRE(config.bands.at(0).threshold_db == -30.0f);
  REQUIRE(config.bands.at(0).ratio == 4.0f);
  REQUIRE(config.bands.at(1).threshold_db == -12.0f);
  REQUIRE(config.bands.at(2).threshold_db == -6.0f);
  REQUIRE(config.bands.at(0).threshold_db != config.bands.at(1).threshold_db);
}

TEST_CASE("multiband inserts reflect per-band thresholdDb via insert_factory",
          "[mastering][multiband][insert_factory][param_wiring]") {
  using sonare::mastering::multiband::MultibandCompressor;
  using sonare::mastering::multiband::MultibandExpander;
  using sonare::mastering::multiband::MultibandLimiter;
  using sonare::mastering::multiband::MultibandSaturation;

  SECTION("compressor") {
    auto processor =
        make_insert("multiband.compressor",
                    R"({"band0.thresholdDb":-30,"band1.thresholdDb":-12,"band2.thresholdDb":-6})");
    auto* mb = dynamic_cast<MultibandCompressor*>(processor.get());
    REQUIRE(mb != nullptr);
    REQUIRE(mb->config().bands.at(0).threshold_db == -30.0f);
    REQUIRE(mb->config().bands.at(1).threshold_db == -12.0f);
    REQUIRE(mb->config().bands.at(2).threshold_db == -6.0f);
    REQUIRE(mb->config().bands.at(0).threshold_db != mb->config().bands.at(1).threshold_db);
  }

  SECTION("expander") {
    auto processor =
        make_insert("multiband.expander", R"({"band0.thresholdDb":-50,"band1.thresholdDb":-30})");
    auto* mb = dynamic_cast<MultibandExpander*>(processor.get());
    REQUIRE(mb != nullptr);
    REQUIRE(mb->config().bands.at(0).threshold_db == -50.0f);
    REQUIRE(mb->config().bands.at(1).threshold_db == -30.0f);
    REQUIRE(mb->config().bands.at(0).threshold_db != mb->config().bands.at(1).threshold_db);
  }

  SECTION("limiter") {
    auto processor =
        make_insert("multiband.limiter", R"({"band0.thresholdDb":-3,"band1.thresholdDb":-1})");
    auto* mb = dynamic_cast<MultibandLimiter*>(processor.get());
    REQUIRE(mb != nullptr);
    REQUIRE(mb->config().bands.at(0).threshold_db == -3.0f);
    REQUIRE(mb->config().bands.at(1).threshold_db == -1.0f);
    REQUIRE(mb->config().bands.at(0).threshold_db != mb->config().bands.at(1).threshold_db);
  }

  SECTION("saturation") {
    // SaturationBandConfig has no thresholdDb; driveDb is its per-band gain.
    auto processor =
        make_insert("multiband.saturation", R"({"band0.driveDb":6,"band1.driveDb":12})");
    auto* mb = dynamic_cast<MultibandSaturation*>(processor.get());
    REQUIRE(mb != nullptr);
    REQUIRE(mb->config().bands.at(0).drive_db == 6.0f);
    REQUIRE(mb->config().bands.at(1).drive_db == 12.0f);
    REQUIRE(mb->config().bands.at(0).drive_db != mb->config().bands.at(1).drive_db);
  }
}

// --- fields missing from both the flat and the JSON mapping -----------------

TEST_CASE("chain compressor advanced fields survive flat-param apply",
          "[mastering][chain][compressor][param_wiring]") {
  const std::vector<Param> params{
      {"dynamics.compressor.enabled", 1.0},
      {"dynamics.compressor.detector", 2.0},  // LogRms
      {"dynamics.compressor.sidechainHighPassHz", 250.0},
      {"dynamics.compressor.pdrTimeMs", 30.0},
      {"dynamics.compressor.pdrReleaseScale", 1.5},
  };
  const MasteringChainConfig cfg = parse_chain_config_params(params.data(), params.size());
  const auto& c = cfg.dynamics.compressor.config;

  REQUIRE(cfg.dynamics.compressor.enabled);
  REQUIRE(c.detector == sonare::mastering::dynamics::DetectorMode::LogRms);
  REQUIRE(c.sidechain_high_pass_hz == 250.0f);
  REQUIRE(c.pdr_time_ms == 30.0f);
  REQUIRE(c.pdr_release_scale == 1.5f);
}

TEST_CASE("chain compressor advanced fields round-trip through JSON",
          "[mastering][chain_json][compressor][param_wiring]") {
  MasteringChainConfig cfg;
  cfg.dynamics.compressor.enabled = true;
  cfg.dynamics.compressor.config.detector = sonare::mastering::dynamics::DetectorMode::Peak;
  cfg.dynamics.compressor.config.sidechain_high_pass_hz = 180.0f;
  cfg.dynamics.compressor.config.pdr_time_ms = 22.0f;
  cfg.dynamics.compressor.config.pdr_release_scale = 2.25f;

  const MasteringChainConfig restored = chain_config_from_json(chain_config_to_json(cfg));
  const auto& c = restored.dynamics.compressor.config;

  REQUIRE(restored.dynamics.compressor.enabled);
  REQUIRE(c.detector == sonare::mastering::dynamics::DetectorMode::Peak);
  REQUIRE(c.sidechain_high_pass_hz == 180.0f);
  REQUIRE(c.pdr_time_ms == 22.0f);
  REQUIRE(c.pdr_release_scale == 2.25f);
}

// --- stereo dither decorrelation --------------------------------------------

TEST_CASE("final.dither decorrelates stereo channels", "[mastering][final][param_wiring]") {
  // Both channels start identical (silent). With correlated dither the two
  // channels would receive bit-identical noise (collapsing to a mono phantom
  // centre); the per-channel seed salt must make the right channel differ while
  // the left channel stays bit-identical to the mono path.
  const std::vector<float> silence(256, 0.0f);
  const auto result =
      apply_named_processor_stereo("final.dither", silence.data(), silence.data(), silence.size(),
                                   48000, {{"type", 2.0}, {"targetBits", 16.0}});

  REQUIRE(result.left.size() == silence.size());
  REQUIRE(result.right.size() == silence.size());

  // The left channel matches the mono dither output bit-for-bit.
  const auto mono = sonare::mastering::api::apply_named_processor(
      "final.dither", silence.data(), silence.size(), 48000, {{"type", 2.0}, {"targetBits", 16.0}});
  REQUIRE(result.left == mono.samples);

  // The right channel must differ from the left at some sample.
  bool channels_differ = false;
  for (size_t i = 0; i < silence.size(); ++i) {
    if (result.left[i] != result.right[i]) channels_differ = true;
  }
  REQUIRE(channels_differ);
}

TEST_CASE("final.dither seed spans the uint32 domain and refuses a negative",
          "[mastering][final][param_wiring]") {
  using sonare::mastering::api::apply_named_processor;
  const std::vector<float> silence(256, 0.0f);
  const auto run = [&](double seed) {
    return apply_named_processor("final.dither", silence.data(), silence.size(), 48000,
                                 {{"type", 2.0}, {"targetBits", 16.0}, {"seed", seed}})
        .samples;
  };
  // Seeds 0 and 2^32 - 1 both run, and reach the generator as distinct seeds rather than as
  // the wrapped or clamped neighbour of either.
  const auto low = run(0.0);
  const auto high = run(4294967295.0);
  REQUIRE(low.size() == silence.size());
  REQUIRE(high.size() == silence.size());
  REQUIRE(low != high);
  REQUIRE(high != run(2147483647.0));

  for (const double bad : {-1.0, 4294967296.0, 0.5}) {
    try {
      run(bad);
      FAIL("seed " << bad << " was accepted");
    } catch (const sonare::SonareException& error) {
      REQUIRE(error.code() == sonare::ErrorCode::InvalidParameter);
      REQUIRE(std::string(error.what()).find("seed") != std::string::npos);
    }
  }
}

TEST_CASE("final.outputChain decorrelates stereo channels", "[mastering][final][param_wiring]") {
  // outputChain dithers then quantizes; with NoiseShaped dither the per-channel
  // seed must decorrelate L and R the same way final.dither does. Use a low-bit
  // target so the dither noise is large enough to survive quantization.
  const std::vector<float> silence(256, 0.0f);
  const auto result = apply_named_processor_stereo("final.outputChain", silence.data(),
                                                   silence.data(), silence.size(), 48000,
                                                   {{"ditherType", 2.0}, {"targetBits", 8.0}});

  REQUIRE(result.left.size() == silence.size());
  REQUIRE(result.right.size() == silence.size());

  bool channels_differ = false;
  for (size_t i = 0; i < silence.size(); ++i) {
    if (result.left[i] != result.right[i]) channels_differ = true;
  }
  REQUIRE(channels_differ);
}

TEST_CASE("final.dither rejects an out-of-range dither type", "[mastering][final][param_wiring]") {
  // final::DitherType has 4 members (None, Rpdf, Tpdf, NoiseShaped). Before the
  // fix an out-of-range int silently fell through the DSP's if-chain tail and
  // ran as NoiseShaped instead of raising InvalidParameter.
  const std::vector<float> silence(256, 0.0f);
  REQUIRE_THROWS_AS(
      sonare::mastering::api::apply_named_processor("final.dither", silence.data(), silence.size(),
                                                    48000, {{"type", 4.0}, {"targetBits", 16.0}}),
      sonare::SonareException);
}

TEST_CASE("final.outputChain rejects an out-of-range dither type",
          "[mastering][final][param_wiring]") {
  const std::vector<float> silence(256, 0.0f);
  REQUIRE_THROWS_AS(sonare::mastering::api::apply_named_processor(
                        "final.outputChain", silence.data(), silence.size(), 48000,
                        {{"ditherType", 4.0}, {"targetBits", 8.0}}),
                    sonare::SonareException);
}

TEST_CASE("the final quantizing processors take no clamp parameter",
          "[mastering][final][param_wiring]") {
  // The code range bounds the output on its own, so the key is undeclared like any other.
  const std::vector<float> silence(256, 0.0f);
  for (const char* name : {"final.bitDepth", "final.outputChain"}) {
    CAPTURE(name);
    try {
      (void)sonare::mastering::api::apply_named_processor(name, silence.data(), silence.size(),
                                                          48000, {{"clamp", 1.0}});
      FAIL("clamp was accepted");
    } catch (const sonare::SonareParameterRefusal& e) {
      CHECK(e.form() == sonare::SonareParameterRefusal::Form::UnknownKey);
      CHECK(e.shape_error());
      CHECK(e.subject() == "clamp");
      CHECK(std::string(e.expected()).find("targetBits") != std::string::npos);
    }
  }
}

TEST_CASE("the final quantizing processors count the samples past full scale they held",
          "[mastering][final][param_wiring]") {
  using sonare::mastering::api::apply_named_processor;
  using sonare::mastering::api::apply_named_processor_stereo;
  const std::vector<float> over = {0.5f, 1.0f, 1.5f, -2.0f, 0.0f, -1.0f, 0.25f, 0.0f};
  const std::vector<float> quiet(over.size(), 0.25f);

  for (const char* name : {"final.bitDepth", "final.outputChain"}) {
    CAPTURE(name);
    const auto mono = apply_named_processor(name, over.data(), over.size(), 48000, {});
    REQUIRE(mono.quantize_clipped_samples.has_value());
    CHECK(*mono.quantize_clipped_samples == 2);
    // Summed over the channels: the left carries two, the right none.
    const auto stereo =
        apply_named_processor_stereo(name, over.data(), quiet.data(), over.size(), 48000, {});
    REQUIRE(stereo.quantize_clipped_samples.has_value());
    CHECK(*stereo.quantize_clipped_samples == 2);
    const auto clean = apply_named_processor(name, quiet.data(), quiet.size(), 48000, {});
    REQUIRE(clean.quantize_clipped_samples.has_value());
    CHECK(*clean.quantize_clipped_samples == 0);
  }
  const auto dithered =
      apply_named_processor("final.dither", over.data(), over.size(), 48000, {{"type", 2.0}});
  REQUIRE(dithered.quantize_clipped_samples.has_value());
  CHECK(*dithered.quantize_clipped_samples == 2);
  // A None dither quantizes nothing, and a stage that does not quantize leaves the count absent.
  const auto passed =
      apply_named_processor("final.dither", over.data(), over.size(), 48000, {{"type", 0.0}});
  CHECK_FALSE(passed.quantize_clipped_samples.has_value());
  const auto gained = apply_named_processor("utility.gain", over.data(), over.size(), 48000, {});
  CHECK_FALSE(gained.quantize_clipped_samples.has_value());
}

TEST_CASE("named-processor enum params reject a value past the enum's cardinality",
          "[mastering][params][param_wiring]") {
  // One call per checked_enum<Enum>() site in named_processor.cpp. Each site's
  // out-of-range value is one past the enum's last member; a negative value
  // exercises the other bound. EnumDomain<Enum> (named_processor.cpp) is what
  // derives "out-of-range" for each enum, so this is what would go red if a
  // specialization's kCount silently drifted from its enum.
  using sonare::SonareException;

  const auto refusal = [](auto&& call) -> std::string {
    try {
      call();
    } catch (const SonareException& error) {
      return error.what();
    }
    return {};
  };

  const std::vector<float> silence(256, 0.0f);
  const auto mono = [&](const char* id, const char* field, double value) {
    return refusal([&] {
      sonare::mastering::api::apply_named_processor(id, silence.data(), silence.size(), 48000,
                                                    {{field, value}});
    });
  };
  const auto pair = [&](const char* id, const char* field, double value) {
    return refusal([&] {
      sonare::mastering::api::apply_named_pair_processor(id, silence.data(), silence.data(),
                                                         silence.size(), 48000, {{field, value}});
    });
  };

  // The repair enums are read through the field tables, whose enum reader names every
  // declared enumerator, so they share its refusal.
  CHECK(mono("repair.decrackle", "mode", 2.0) == "mode is out of range");
  CHECK(mono("repair.decrackle", "mode", -1.0) == "mode is out of range");
  CHECK(mono("repair.dehum", "mode", 2.0) == "mode is out of range");
  CHECK(mono("repair.denoiseClassical", "mode", 3.0) == "mode is out of range");
  CHECK(mono("repair.denoiseClassical", "noiseEstimator", 4.0) == "noiseEstimator is out of range");
  CHECK(mono("repair.trimSilence", "mode", 2.0) == "mode is out of range");

  CHECK(pair("match.applyMatchEq", "phase", 2.0) == "invalid match EQ FIR phase");
  CHECK(pair("match.abSwitch", "selection", 2.0) == "invalid A/B selection");
}

// --- custom crossover band count ---------------------------------------------

TEST_CASE("multiband custom cutoff count builds and processes",
          "[mastering][multiband][param_wiring]") {
  using sonare::mastering::multiband::MultibandCompressor;
  using sonare::mastering::multiband::MultibandExpander;
  using sonare::mastering::multiband::MultibandLimiter;
  using sonare::mastering::multiband::MultibandSaturation;

  // A 3-cutoff crossover implies 4 bands; before the fix the bands vector kept
  // its 3-band default and validate_config threw "band count must match
  // crossover". Each insert must now build without throwing and expose 4 bands.
  SECTION("compressor") {
    auto processor = make_insert(
        "multiband.compressor",
        R"({"cutoff0Hz":120,"cutoff1Hz":1000,"cutoff2Hz":6000,"band3.thresholdDb":-9})");
    auto* mb = dynamic_cast<MultibandCompressor*>(processor.get());
    REQUIRE(mb != nullptr);
    REQUIRE(mb->config().bands.size() == 4);
    REQUIRE(mb->config().bands.at(3).threshold_db == -9.0f);
  }

  SECTION("expander") {
    auto processor =
        make_insert("multiband.expander", R"({"cutoff0Hz":120,"cutoff1Hz":1000,"cutoff2Hz":6000})");
    auto* mb = dynamic_cast<MultibandExpander*>(processor.get());
    REQUIRE(mb != nullptr);
    REQUIRE(mb->config().bands.size() == 4);
  }

  SECTION("limiter") {
    auto processor =
        make_insert("multiband.limiter", R"({"cutoff0Hz":120,"cutoff1Hz":1000,"cutoff2Hz":6000})");
    auto* mb = dynamic_cast<MultibandLimiter*>(processor.get());
    REQUIRE(mb != nullptr);
    REQUIRE(mb->config().bands.size() == 4);
  }

  SECTION("saturation") {
    auto processor = make_insert("multiband.saturation",
                                 R"({"cutoff0Hz":120,"cutoff1Hz":1000,"cutoff2Hz":6000})");
    auto* mb = dynamic_cast<MultibandSaturation*>(processor.get());
    REQUIRE(mb != nullptr);
    REQUIRE(mb->config().bands.size() == 4);
  }
}

// --- standalone loudnessOptimize reads its whole parameter set ---------------
//
// The per-processor maximizer.loudnessOptimize branch (mono and stereo) dropped
// releaseMs / applyGainAtInputRate, so the standalone optimizer limited with the
// factory defaults while the identical settings inside a chain used the supplied
// values. All three loudness-stage call sites (standalone mono, standalone
// stereo, in-chain) now build the true-peak limiter through the shared
// loudness_limiter_config() helper, so they stay in lockstep on every field.

TEST_CASE("loudness_limiter_config maps all four loudness limiter fields",
          "[mastering][maximizer][param_wiring]") {
  const auto cfg = sonare::mastering::maximizer::loudness_limiter_config(-2.5f, 8, 173.0f, true);
  REQUIRE(cfg.ceiling_dbtp == -2.5f);
  REQUIRE(cfg.oversample_factor == 8);
  REQUIRE(cfg.release_ms == 173.0f);  // dropped by the standalone path before the fix
  REQUIRE(cfg.apply_gain_at_input_rate == true);
}

TEST_CASE("maximizer.loudnessOptimize standalone paths pass every loudness param through",
          "[mastering][maximizer][param_wiring]") {
  constexpr int sr = 48000;
  constexpr std::size_t n = 4096;
  // Quiet sine so loudness normalization applies positive gain and the true-peak
  // limiter actually runs (its release / input-rate path is what release_ms and
  // applyGainAtInputRate select).
  std::vector<float> left(n);
  std::vector<float> right(n);
  for (std::size_t k = 0; k < n; ++k) {
    const float t = static_cast<float>(k) / static_cast<float>(sr);
    left[k] = 0.05f * std::sin(2.0f * 3.14159265358979323846f * 220.0f * t);
    right[k] = 0.05f * std::sin(2.0f * 3.14159265358979323846f * 221.0f * t);
  }

  // Non-default everything, including a release time and the detect-only path
  // the old standalone branch ignored.
  const std::vector<Param> params{{"targetLufs", -16.0},
                                  {"ceilingDbtp", -1.5},
                                  {"truePeakOversample", 4.0},
                                  {"releaseMs", 200.0},
                                  {"applyGainAtInputRate", 1.0}};

  SECTION("mono path matches a direct loudness_optimize() with the same config") {
    sonare::mastering::maximizer::LoudnessOptimizeConfig config;
    config.target_lufs = -16.0f;
    config.ceiling_dbtp = -1.5f;
    config.true_peak_oversample = 4;
    config.release_ms = 200.0f;
    config.apply_gain_at_input_rate = true;
    const auto direct = sonare::mastering::maximizer::loudness_optimize(
        sonare::Audio::from_buffer(left.data(), n, sr), config);
    const std::vector<float> expected(direct.audio.data(),
                                      direct.audio.data() + direct.audio.size());

    const auto dispatched = sonare::mastering::api::apply_named_processor(
        "maximizer.loudnessOptimize", left.data(), n, sr, params);
    REQUIRE(sonare::test::ranges_within_roundoff(dispatched.samples, expected));
    REQUIRE(dispatched.latency_samples == direct.latency_samples);
    REQUIRE(dispatched.latency_samples > 0);
  }

  SECTION("stereo path matches the identical in-chain loudness stage") {
    const auto standalone = apply_named_processor_stereo("maximizer.loudnessOptimize", left.data(),
                                                         right.data(), n, sr, params);

    MasteringChainConfig cfg;
    cfg.loudness.enabled = true;
    cfg.loudness.target_lufs = -16.0f;
    cfg.loudness.ceiling_dbtp = -1.5f;
    cfg.loudness.true_peak_oversample = 4;
    cfg.loudness.release_ms = 200.0f;
    cfg.loudness.apply_gain_at_input_rate = true;
    sonare::mastering::api::MasteringChain chain(cfg);
    const auto chained = chain.process_stereo(left.data(), right.data(), n, sr);

    REQUIRE(standalone.left.size() == chained.left.size());
    REQUIRE(sonare::test::ranges_within_roundoff(standalone.left, chained.left));
    REQUIRE(sonare::test::ranges_within_roundoff(standalone.right, chained.right));
    REQUIRE(standalone.latency_samples > 0);
  }
}

// --- Nonlinear stage controls the parameter surface has to carry --------------
//
// The clippers' antialiasing mode, the tape core's oversampling factor and the
// multiband saturator's per-band algorithm and bypass switch are config fields
// the DSP already honours. The flat parameter surface is the only configuration
// path every binding funnels through, so a field it does not read is a field no
// caller can set. These cases drive each field from that surface and check both
// the resulting config and the processed audio.

namespace {

using sonare::mastering::api::apply_named_processor;
using sonare::mastering::api::insert_param_names;
using sonare::mastering::multiband::MultibandSaturation;
using sonare::mastering::multiband::SaturationType;
using sonare::rt::AliasingControl;

constexpr int kNonlinearSampleRate = 22050;
constexpr std::size_t kNonlinearFrames = 5512;

// One tone per band of the default 120 / 2000 Hz crossover, hot enough that a
// saturating stage moves the output well clear of numeric noise.
std::vector<float> three_band_signal() {
  std::vector<float> out(kNonlinearFrames);
  for (std::size_t k = 0; k < kNonlinearFrames; ++k) {
    const float t = static_cast<float>(k) / static_cast<float>(kNonlinearSampleRate);
    out[k] = 0.3f * std::sin(sonare::constants::kTwoPi * 60.0f * t) +
             0.3f * std::sin(sonare::constants::kTwoPi * 800.0f * t) +
             0.3f * std::sin(sonare::constants::kTwoPi * 6000.0f * t);
  }
  return out;
}

std::vector<float> run_insert(const std::string& name, const std::string& json_params,
                              const std::vector<float>& input) {
  auto processor = make_insert(name, json_params);
  REQUIRE(processor != nullptr);
  processor->prepare(static_cast<double>(kNonlinearSampleRate), static_cast<int>(input.size()), 1);
  std::vector<float> out = input;
  float* channels[] = {out.data()};
  processor->process(channels, 1, static_cast<int>(out.size()));
  return out;
}

// Params selecting one antialiasing mode, spelled as the enum's ordinal.
std::string aliasing_json(AliasingControl mode) {
  return R"({"aliasing":)" + std::to_string(static_cast<int>(mode)) + "}";
}

// A declared mode must either configure the processor or be rejected outright.
// Quietly keeping the default — what happened while `aliasing` was absent from
// the parameter surface — is the failure this guards against.
template <typename Processor>
void require_aliasing_reaches(const char* name, AliasingControl mode) {
  CAPTURE(name);
  CAPTURE(static_cast<int>(mode));
  const std::string json = aliasing_json(mode);
  std::unique_ptr<sonare::rt::ProcessorBase> processor;
  try {
    processor = make_insert(name, json);
  } catch (const sonare::SonareException&) {
    return;  // the processor does not implement this mode and says so
  }
  auto* typed = dynamic_cast<Processor*>(processor.get());
  REQUIRE(typed != nullptr);
  REQUIRE(typed->config().aliasing == mode);
}

}  // namespace

TEST_CASE("nonlinear stage controls appear in the published parameter names",
          "[mastering][saturation][multiband][param_wiring]") {
  // insert_param_names() is the discovery surface every binding exposes; a key
  // missing from it is a key no caller can find, whatever the DSP supports.
  const auto contains = [](const std::vector<std::string>& names, const std::string& key) {
    return std::find(names.begin(), names.end(), key) != names.end();
  };

  REQUIRE(contains(insert_param_names("saturation.tape"), "oversampleFactor"));
  REQUIRE(contains(insert_param_names("saturation.hardClipper"), "aliasing"));
  REQUIRE(contains(insert_param_names("saturation.softClipper"), "aliasing"));
  REQUIRE(contains(insert_param_names("saturation.waveshaper"), "aliasing"));
  REQUIRE(contains(insert_param_names("saturation.exciter"), "aliasing"));
  REQUIRE(contains(insert_param_names("spectral.presenceEnhancer"), "aliasing"));

  const auto multiband = insert_param_names("multiband.saturation");
  REQUIRE(contains(multiband, "band0.type"));
  REQUIRE(contains(multiband, "band0.enabled"));
}

TEST_CASE("saturation.tape oversampleFactor is reachable from the parameter surface",
          "[mastering][saturation][param_wiring]") {
  using sonare::mastering::saturation::Tape;

  const auto input = three_band_signal();
  std::vector<std::vector<float>> outputs;
  for (const int factor : {1, 2, 4}) {
    CAPTURE(factor);
    const std::string json = R"({"driveDb":18,"oversampleFactor":)" + std::to_string(factor) + "}";
    auto processor = make_insert("saturation.tape", json);
    auto* tape = dynamic_cast<Tape*>(processor.get());
    REQUIRE(tape != nullptr);
    REQUIRE(tape->config().oversample_factor == factor);

    const auto result = apply_named_processor(
        "saturation.tape", input.data(), input.size(), kNonlinearSampleRate,
        {{"driveDb", 18.0}, {"oversampleFactor", static_cast<double>(factor)}});
    REQUIRE(result.samples.size() == input.size());
    outputs.push_back(result.samples);
  }

  // Latency-compensated by the offline runner, so the difference is the
  // oversampled core, not an alignment shift.
  REQUIRE(outputs.at(0) != outputs.at(1));
  REQUIRE(outputs.at(1) != outputs.at(2));
  REQUIRE(outputs.at(0) != outputs.at(2));
}

TEST_CASE("saturation.tape rejects an oversample factor its core cannot run",
          "[mastering][saturation][param_wiring]") {
  REQUIRE_THROWS_AS(make_insert("saturation.tape", R"({"oversampleFactor":3})"),
                    sonare::SonareException);
}

TEST_CASE("pedal gain, tone and level reach the processor from both parameter surfaces",
          "[mastering][saturation][param_wiring][pedal]") {
  using sonare::mastering::saturation::Distortion;
  using sonare::mastering::saturation::Overdrive;

  struct Probe {
    const char* name;
    float gain_db;
    float tone_hz;
    float level_db;
  };
  const Probe probes[] = {{"saturation.overdrive", 12.0f, 2500.0f, -3.0f},
                          {"saturation.distortion", 45.0f, 6000.0f, -6.0f}};
  const auto input = three_band_signal();
  for (const Probe& probe : probes) {
    CAPTURE(probe.name);
    const std::string json = R"({"gainDb":)" + std::to_string(probe.gain_db) + R"(,"toneHz":)" +
                             std::to_string(probe.tone_hz) + R"(,"levelDb":)" +
                             std::to_string(probe.level_db) + "}";
    auto processor = make_insert(probe.name, json);
    REQUIRE(processor != nullptr);
    float gain_db = 0.0f;
    float tone_hz = 0.0f;
    float level_db = 0.0f;
    if (const auto* overdrive = dynamic_cast<const Overdrive*>(processor.get())) {
      gain_db = overdrive->config().gain_db;
      tone_hz = overdrive->config().tone_hz;
      level_db = overdrive->config().level_db;
    } else {
      const auto* distortion = dynamic_cast<const Distortion*>(processor.get());
      REQUIRE(distortion != nullptr);
      gain_db = distortion->config().gain_db;
      tone_hz = distortion->config().tone_hz;
      level_db = distortion->config().level_db;
    }
    CHECK(gain_db == probe.gain_db);
    CHECK(tone_hz == probe.tone_hz);
    CHECK(level_db == probe.level_db);

    // The flat surface builds the same processor: its latency-trimmed render
    // matches the JSON-built insert's, and differs from the defaults'.
    const auto inserted = run_insert(probe.name, json, input);
    const auto latency = static_cast<std::size_t>(processor->latency_samples());
    const auto flat =
        apply_named_processor(probe.name, input.data(), input.size(), kNonlinearSampleRate,
                              {{"gainDb", static_cast<double>(probe.gain_db)},
                               {"toneHz", static_cast<double>(probe.tone_hz)},
                               {"levelDb", static_cast<double>(probe.level_db)}});
    const auto defaults =
        apply_named_processor(probe.name, input.data(), input.size(), kNonlinearSampleRate, {});
    REQUIRE(flat.samples.size() == input.size());
    float deviation = 0.0f;
    for (std::size_t i = 0; i + latency < input.size(); ++i) {
      deviation = std::max(deviation, std::abs(flat.samples[i] - inserted[i + latency]));
    }
    CAPTURE(deviation);
    CHECK(deviation < 1.0e-5f);
    CHECK(flat.samples != defaults.samples);
  }
}

TEST_CASE("saturation clippers see every declared antialiasing mode",
          "[mastering][saturation][param_wiring]") {
  using sonare::mastering::saturation::HardClipper;
  using sonare::mastering::saturation::SoftClipper;
  using sonare::mastering::saturation::Waveshaper;

  const AliasingControl modes[] = {AliasingControl::None, AliasingControl::Adaa1,
                                   AliasingControl::Adaa2, AliasingControl::Oversample4x};
  for (const AliasingControl mode : modes) {
    require_aliasing_reaches<HardClipper>("saturation.hardClipper", mode);
    require_aliasing_reaches<SoftClipper>("saturation.softClipper", mode);
    require_aliasing_reaches<Waveshaper>("saturation.waveshaper", mode);
  }
}

TEST_CASE("saturation clippers reject an antialiasing mode outside the declared set",
          "[mastering][saturation][param_wiring]") {
  const std::string undeclared =
      std::to_string(static_cast<int>(AliasingControl::Oversample4x) + 1);
  for (const char* name :
       {"saturation.hardClipper", "saturation.softClipper", "saturation.waveshaper"}) {
    CAPTURE(name);
    REQUIRE_THROWS_AS(make_insert(name, R"({"aliasing":)" + undeclared + "}"),
                      sonare::SonareException);
    REQUIRE_THROWS_AS(make_insert(name, R"({"aliasing":-1})"), sonare::SonareException);
  }
}

TEST_CASE("saturation clipper antialiasing mode changes the processed audio",
          "[mastering][saturation][param_wiring]") {
  const auto input = three_band_signal();

  const auto soft_direct =
      run_insert("saturation.softClipper", R"({"driveDb":18,"aliasing":0})", input);
  const auto soft_adaa1 =
      run_insert("saturation.softClipper", R"({"driveDb":18,"aliasing":1})", input);
  REQUIRE(soft_direct != soft_adaa1);

  // A ceiling below the signal peak so the hard clipper actually clips.
  const auto hard_direct =
      run_insert("saturation.hardClipper", R"({"ceiling":0.2,"aliasing":0})", input);
  const auto hard_adaa2 =
      run_insert("saturation.hardClipper", R"({"ceiling":0.2,"aliasing":2})", input);
  REQUIRE(hard_direct != hard_adaa2);
}

TEST_CASE("harmonic generators reach the antialiasing modes they implement",
          "[mastering][saturation][spectral][param_wiring]") {
  using sonare::mastering::saturation::Exciter;
  using sonare::mastering::spectral::PresenceEnhancer;

  for (const AliasingControl mode : {AliasingControl::None, AliasingControl::Oversample4x}) {
    CAPTURE(static_cast<int>(mode));
    const std::string json = aliasing_json(mode);

    auto exciter_insert = make_insert("saturation.exciter", json);
    auto* exciter = dynamic_cast<Exciter*>(exciter_insert.get());
    REQUIRE(exciter != nullptr);
    REQUIRE(exciter->config().aliasing == mode);

    auto presence_insert = make_insert("spectral.presenceEnhancer", json);
    auto* presence = dynamic_cast<PresenceEnhancer*>(presence_insert.get());
    REQUIRE(presence != nullptr);
    REQUIRE(presence->config().aliasing == mode);
  }

  auto adaa_insert =
      make_insert("spectral.presenceEnhancer", aliasing_json(AliasingControl::Adaa1));
  auto* adaa_presence = dynamic_cast<PresenceEnhancer*>(adaa_insert.get());
  REQUIRE(adaa_presence != nullptr);
  REQUIRE(adaa_presence->config().aliasing == AliasingControl::Adaa1);
}

TEST_CASE("harmonic generators reject the antialiasing modes they do not implement",
          "[mastering][saturation][spectral][param_wiring]") {
  // The exciter has no ADAA antiderivative wired up, so unlike the clippers both
  // Adaa1 and Adaa2 must be refused rather than run as None; the presence
  // enhancer implements Adaa1 and refuses Adaa2. The refusal has to arrive as a
  // SonareException, which is what every facade knows how to translate.
  const std::string undeclared =
      std::to_string(static_cast<int>(AliasingControl::Oversample4x) + 1);
  for (const char* name : {"saturation.exciter", "spectral.presenceEnhancer"}) {
    CAPTURE(name);
    if (std::string(name) != "spectral.presenceEnhancer") {
      REQUIRE_THROWS_AS(make_insert(name, aliasing_json(AliasingControl::Adaa1)),
                        sonare::SonareException);
    }
    REQUIRE_THROWS_AS(make_insert(name, aliasing_json(AliasingControl::Adaa2)),
                      sonare::SonareException);
    REQUIRE_THROWS_AS(make_insert(name, R"({"aliasing":)" + undeclared + "}"),
                      sonare::SonareException);
    REQUIRE_THROWS_AS(make_insert(name, R"({"aliasing":-1})"), sonare::SonareException);
  }
}

TEST_CASE("harmonic generator oversampling changes the processed audio",
          "[mastering][saturation][spectral][param_wiring]") {
  const auto input = three_band_signal();

  const auto exciter_direct =
      run_insert("saturation.exciter", R"({"amount":1,"driveDb":18,"aliasing":0})", input);
  const auto exciter_oversampled =
      run_insert("saturation.exciter", R"({"amount":1,"driveDb":18,"aliasing":3})", input);
  REQUIRE(exciter_direct != exciter_oversampled);

  const auto presence_direct =
      run_insert("spectral.presenceEnhancer", R"({"amount":1,"drive":8,"aliasing":0})", input);
  const auto presence_oversampled =
      run_insert("spectral.presenceEnhancer", R"({"amount":1,"drive":8,"aliasing":3})", input);
  REQUIRE(presence_direct != presence_oversampled);
}

// --- Alias suppression measured through the surfaces callers reach -----------
//
// saturation_test.cpp and spectral_test.cpp measure the same suppression on the
// processors themselves, but they build the config struct in C++ -- a path no
// binding has. The cases below repeat the measurement across the two surfaces a
// caller does reach, the insert JSON params string and the flat Param[] list,
// so a mode that stops at the parameter layer fails here while the DSP cases
// stay green. Both surfaces are driven at 44.1 and 48 kHz because the folded
// harmonic lands at a different frequency in each.

namespace {

using sonare::test::generate_sine_samples;

// The probe tone sits high enough that its third harmonic is well above
// Nyquist at both rates, so an unfiltered harmonic generator has to fold it
// back into the audible band.
constexpr float kAliasProbeToneRatio = 0.36f;
constexpr float kAliasProbeAmplitude = 0.5f;
// Skips the oversampler ramp-up and the bandpass settling, which are transient
// broadband energy rather than steady-state alias products.
constexpr std::size_t kAliasSkipSamples = 4096;

/// Folds a synthesized-harmonic frequency back into [0, sample_rate/2], the
/// same reflection a real-valued sampler applies to content above Nyquist.
float fold_alias_hz(float source_hz, float sample_rate) {
  float folded = std::fmod(source_hz, sample_rate);
  if (folded < 0.0f) folded += sample_rate;
  if (folded > sample_rate * 0.5f) folded = sample_rate - folded;
  return folded;
}

float projected_amplitude(const std::vector<float>& samples, float frequency_hz, int sample_rate) {
  double sin_sum = 0.0;
  double cos_sum = 0.0;
  std::size_t count = 0;
  for (std::size_t i = std::min(kAliasSkipSamples, samples.size()); i < samples.size(); ++i) {
    const double phase =
        sonare::constants::kTwoPiD * frequency_hz * static_cast<double>(i) / sample_rate;
    sin_sum += static_cast<double>(samples[i]) * std::sin(phase);
    cos_sum += static_cast<double>(samples[i]) * std::cos(phase);
    ++count;
  }
  return count == 0 ? 0.0f
                    : static_cast<float>(2.0 * std::sqrt(sin_sum * sin_sum + cos_sum * cos_sum) /
                                         static_cast<double>(count));
}

/// Level of the folded third harmonic against the harmonic content the stage
/// added at the fundamental -- the ratio the AirBand oversampling regression
/// asserts, applied to the same residual signal.
float alias_level_db(const std::vector<float>& residual, float input_hz, int sample_rate) {
  const float folded = fold_alias_hz(3.0f * input_hz, static_cast<float>(sample_rate));
  const float fundamental = projected_amplitude(residual, input_hz, sample_rate);
  const float alias = projected_amplitude(residual, folded, sample_rate);
  CAPTURE(folded, fundamental, alias);
  REQUIRE(fundamental > 0.0f);
  return 20.0f * std::log10(alias / fundamental);
}

float alias_probe_tone_hz(int sample_rate) {
  return static_cast<float>(sample_rate) * kAliasProbeToneRatio;
}

/// Harmonic content one insert added, time-aligned against the dry input, with
/// the insert built from the JSON params string every binding hands to
/// make_insert().
std::vector<float> harmonic_residual_from_json(const std::string& name, const std::string& json,
                                               int sample_rate) {
  const auto dry = generate_sine_samples(alias_probe_tone_hz(sample_rate), sample_rate, sample_rate,
                                         kAliasProbeAmplitude);
  auto processor = make_insert(name, json);
  REQUIRE(processor != nullptr);
  processor->prepare(static_cast<double>(sample_rate), sample_rate, 1);
  std::vector<float> wet = dry;
  float* channels[] = {wet.data()};
  processor->process(channels, 1, static_cast<int>(wet.size()));

  // The oversampled path reports a round-trip latency the direct path does not,
  // so the dry signal is subtracted at the delay the processor declares.
  const auto latency = static_cast<std::size_t>(processor->latency_samples());
  REQUIRE(latency < kAliasSkipSamples);
  for (std::size_t i = wet.size(); i-- > latency;) wet[i] -= dry[i - latency];
  std::fill(wet.begin(), wet.begin() + static_cast<std::ptrdiff_t>(latency), 0.0f);
  return wet;
}

/// Same residual, from the flat Param[] surface instead. The offline runner
/// already latency-compensates, so the dry signal subtracts sample for sample.
std::vector<float> harmonic_residual_from_params(const std::string& name,
                                                 const std::vector<Param>& params,
                                                 int sample_rate) {
  const auto dry = generate_sine_samples(alias_probe_tone_hz(sample_rate), sample_rate, sample_rate,
                                         kAliasProbeAmplitude);
  const auto result = apply_named_processor(name, dry.data(), dry.size(), sample_rate, params);
  REQUIRE(result.samples.size() == dry.size());
  std::vector<float> residual = result.samples;
  for (std::size_t i = 0; i < residual.size(); ++i) residual[i] -= dry[i];
  // Compensation pads the tail with zeros, which reads as inverted dry signal
  // in the residual; that padding is dropped rather than measured.
  residual.resize(residual.size() - static_cast<std::size_t>(result.latency_samples));
  return residual;
}

// Drive and amount are pushed well past their defaults so the residual is the
// harmonic generator's own output rather than numeric noise, and the excited
// band is centred on the probe tone so that tone is what gets excited.
std::string exciter_json(int sample_rate, AliasingControl mode) {
  return R"({"frequencyHz":)" + std::to_string(alias_probe_tone_hz(sample_rate)) +
         R"(,"driveDb":24,"amount":1,"q":1,"evenOddMix":1,"aliasing":)" +
         std::to_string(static_cast<int>(mode)) + "}";
}

std::vector<Param> exciter_params(int sample_rate, AliasingControl mode) {
  return {{"frequencyHz", alias_probe_tone_hz(sample_rate)},
          {"driveDb", 24.0},
          {"amount", 1.0},
          {"q", 1.0},
          {"evenOddMix", 1.0},
          {"aliasing", static_cast<double>(static_cast<int>(mode))}};
}

std::string presence_json(int sample_rate, AliasingControl mode) {
  return R"({"amount":1,"drive":24,"centerFrequencyHz":)" +
         std::to_string(alias_probe_tone_hz(sample_rate)) + R"(,"q":1,"aliasing":)" +
         std::to_string(static_cast<int>(mode)) + "}";
}

std::vector<Param> presence_params(int sample_rate, AliasingControl mode) {
  return {{"amount", 1.0},
          {"drive", 24.0},
          {"centerFrequencyHz", alias_probe_tone_hz(sample_rate)},
          {"q", 1.0},
          {"aliasing", static_cast<double>(static_cast<int>(mode))}};
}

// A clipper distorts by reshaping the probe tone rather than by adding a band
// of harmonics beside it, so each one is pushed past its own shaping control --
// a ceiling below the probe amplitude, or a drive well past unity -- instead of
// past a generator's drive/amount pair. The residual measured afterwards is the
// same quantity either way: what the stage added to the tone it was given.
struct ClipperProbe {
  const char* name;
  std::vector<Param> shaping;
};

const std::vector<ClipperProbe>& clipper_probes() {
  static const std::vector<ClipperProbe> kProbes = {
      {"saturation.hardClipper", {{"ceiling", 0.2}}},
      {"saturation.softClipper", {{"driveDb", 24.0}, {"ceiling", 0.2}}},
      {"saturation.waveshaper", {{"driveDb", 24.0}}},
  };
  return kProbes;
}

std::string clipper_json(const ClipperProbe& probe, AliasingControl mode) {
  std::string json = "{";
  for (const Param& field : probe.shaping) {
    json += '"' + field.key + "\":" + std::to_string(field.value) + ',';
  }
  return json + R"("aliasing":)" + std::to_string(static_cast<int>(mode)) + "}";
}

std::vector<Param> clipper_params(const ClipperProbe& probe, AliasingControl mode) {
  std::vector<Param> params = probe.shaping;
  params.push_back({"aliasing", static_cast<double>(static_cast<int>(mode))});
  return params;
}

// Alias energy the repository treats as inaudible, and the margin an
// unsuppressed baseline has to stay above for the suppressed measurement to
// mean anything.
constexpr float kAliasSuppressedDb = -40.0f;
constexpr float kAliasAudibleDb = -20.0f;
constexpr float kAliasMinimumGainDb = 40.0f;

// One processor at one sample rate: the mode that oversamples has to clear the
// suppression bar, the mode that does not has to stay audibly above it, and the
// gap between them is what would collapse if `aliasing` stopped reaching the
// DSP.
void require_aliasing_suppression(const char* label, const std::vector<float>& oversampled,
                                  const std::vector<float>& direct, int sample_rate) {
  CAPTURE(label, sample_rate);
  const float input_hz = alias_probe_tone_hz(sample_rate);
  const float oversampled_db = alias_level_db(oversampled, input_hz, sample_rate);
  const float direct_db = alias_level_db(direct, input_hz, sample_rate);
  CAPTURE(oversampled_db, direct_db);
  REQUIRE(oversampled_db < kAliasSuppressedDb);
  REQUIRE(direct_db > kAliasAudibleDb);
  REQUIRE(direct_db - oversampled_db > kAliasMinimumGainDb);
}

}  // namespace

TEST_CASE("harmonic generator alias suppression is reachable from the insert JSON params surface",
          "[mastering][saturation][spectral][param_wiring]") {
  for (const int sample_rate : {44100, 48000}) {
    require_aliasing_suppression(
        "saturation.exciter",
        harmonic_residual_from_json("saturation.exciter",
                                    exciter_json(sample_rate, AliasingControl::Oversample4x),
                                    sample_rate),
        harmonic_residual_from_json("saturation.exciter",
                                    exciter_json(sample_rate, AliasingControl::None), sample_rate),
        sample_rate);

    require_aliasing_suppression(
        "spectral.presenceEnhancer",
        harmonic_residual_from_json("spectral.presenceEnhancer",
                                    presence_json(sample_rate, AliasingControl::Oversample4x),
                                    sample_rate),
        harmonic_residual_from_json("spectral.presenceEnhancer",
                                    presence_json(sample_rate, AliasingControl::None), sample_rate),
        sample_rate);
  }
}

TEST_CASE("harmonic generator alias suppression is reachable from the flat parameter surface",
          "[mastering][saturation][spectral][param_wiring]") {
  for (const int sample_rate : {44100, 48000}) {
    require_aliasing_suppression(
        "saturation.exciter",
        harmonic_residual_from_params("saturation.exciter",
                                      exciter_params(sample_rate, AliasingControl::Oversample4x),
                                      sample_rate),
        harmonic_residual_from_params(
            "saturation.exciter", exciter_params(sample_rate, AliasingControl::None), sample_rate),
        sample_rate);

    require_aliasing_suppression(
        "spectral.presenceEnhancer",
        harmonic_residual_from_params("spectral.presenceEnhancer",
                                      presence_params(sample_rate, AliasingControl::Oversample4x),
                                      sample_rate),
        harmonic_residual_from_params("spectral.presenceEnhancer",
                                      presence_params(sample_rate, AliasingControl::None),
                                      sample_rate),
        sample_rate);
  }
}

TEST_CASE("clipper alias suppression is reachable from the insert JSON params surface",
          "[mastering][saturation][param_wiring]") {
  // The clippers' antialiasing is measured the way the harmonic generators' is:
  // through the params surface a caller actually has, so a mode that stopped
  // reaching the DSP would show up as the unsuppressed baseline rather than as
  // a config field nothing reads.
  for (const int sample_rate : {44100, 48000}) {
    for (const ClipperProbe& probe : clipper_probes()) {
      require_aliasing_suppression(
          probe.name,
          harmonic_residual_from_json(
              probe.name, clipper_json(probe, AliasingControl::Oversample4x), sample_rate),
          harmonic_residual_from_json(probe.name, clipper_json(probe, AliasingControl::None),
                                      sample_rate),
          sample_rate);
    }
  }
}

TEST_CASE("clipper alias suppression is reachable from the flat parameter surface",
          "[mastering][saturation][param_wiring]") {
  for (const int sample_rate : {44100, 48000}) {
    for (const ClipperProbe& probe : clipper_probes()) {
      require_aliasing_suppression(
          probe.name,
          harmonic_residual_from_params(
              probe.name, clipper_params(probe, AliasingControl::Oversample4x), sample_rate),
          harmonic_residual_from_params(probe.name, clipper_params(probe, AliasingControl::None),
                                        sample_rate),
          sample_rate);
    }
  }
}

TEST_CASE("spectral.presenceEnhancer aliasing survives an insert params JSON round trip",
          "[mastering][spectral][param_wiring]") {
  // The presence enhancer is not a chain stage, so its serialized form is the
  // insert params JSON string a scene or a GS effect slot stores verbatim.
  // Round-tripping through that string is what the exciter's chain JSON round
  // trip is for the chain: a dropped key would silently reset it to None.
  using sonare::mastering::spectral::PresenceEnhancer;

  for (const AliasingControl mode : {AliasingControl::None, AliasingControl::Oversample4x}) {
    CAPTURE(static_cast<int>(mode));
    std::vector<std::string> unknown_keys;
    auto processor =
        make_insert("spectral.presenceEnhancer", presence_json(48000, mode), &unknown_keys);
    auto* presence = dynamic_cast<PresenceEnhancer*>(processor.get());
    REQUIRE(presence != nullptr);
    REQUIRE(unknown_keys.empty());
    REQUIRE(presence->config().aliasing == mode);
  }
}

TEST_CASE("dynamics.sidechainRouter lookaheadMs is reachable from the parameter surface",
          "[mastering][dynamics][param_wiring]") {
  // Found by the table coverage guard: SidechainRouterConfig::lookahead_ms had
  // no table row, so the router's lookahead -- and the latency it reports --
  // could not be set from any binding, while the sibling ducking processor
  // exposed the same field.
  using sonare::mastering::dynamics::SidechainRouter;

  auto processor = make_insert("dynamics.sidechainRouter", R"({"lookaheadMs":8})");
  auto* router = dynamic_cast<SidechainRouter*>(processor.get());
  REQUIRE(router != nullptr);
  REQUIRE(router->config().lookahead_ms == 8.0f);

  // The lookahead has to reach the DSP, not just the config: it is what the
  // stage reports as latency.
  processor->prepare(static_cast<double>(kNonlinearSampleRate), 1024, 1);
  REQUIRE(processor->latency_samples() > 0);

  auto without = make_insert("dynamics.sidechainRouter", "{}");
  REQUIRE(without != nullptr);
  without->prepare(static_cast<double>(kNonlinearSampleRate), 1024, 1);
  REQUIRE(without->latency_samples() == 0);
}

TEST_CASE("saturation.exciter aliasing survives a chain JSON round trip",
          "[mastering][chain_json][saturation][param_wiring]") {
  // The exciter is a chain stage, so its key has to survive serialization as
  // well as construction; a dropped key would silently reset it to None.
  MasteringChainConfig cfg;
  cfg.saturation.exciter.enabled = true;
  cfg.saturation.exciter.config.aliasing = AliasingControl::Oversample4x;

  const MasteringChainConfig restored = chain_config_from_json(chain_config_to_json(cfg));
  REQUIRE(restored.saturation.exciter.config.aliasing == AliasingControl::Oversample4x);

  const std::vector<Param> params{
      {"saturation.exciter.enabled", 1.0},
      {"saturation.exciter.aliasing", static_cast<int>(AliasingControl::Oversample4x)}};
  const MasteringChainConfig parsed = parse_chain_config_params(params.data(), params.size());
  REQUIRE(parsed.saturation.exciter.config.aliasing == AliasingControl::Oversample4x);
}

TEST_CASE("multiband.saturation per-band type reaches each band",
          "[mastering][multiband][param_wiring]") {
  auto processor =
      make_insert("multiband.saturation", R"({"band0.type":1,"band1.type":2,"band2.type":3})");
  auto* mb = dynamic_cast<MultibandSaturation*>(processor.get());
  REQUIRE(mb != nullptr);
  REQUIRE(mb->config().bands.at(0).type == SaturationType::Tape);
  REQUIRE(mb->config().bands.at(1).type == SaturationType::Tube);
  REQUIRE(mb->config().bands.at(2).type == SaturationType::Exciter);

  auto defaulted = make_insert("multiband.saturation", "{}");
  auto* mb_default = dynamic_cast<MultibandSaturation*>(defaulted.get());
  REQUIRE(mb_default != nullptr);
  REQUIRE(mb_default->config().bands.at(0).type == SaturationType::SoftClip);
}

TEST_CASE("multiband.saturation rejects a band type outside the declared set",
          "[mastering][multiband][param_wiring]") {
  const std::string undeclared = std::to_string(static_cast<int>(SaturationType::Exciter) + 1);
  REQUIRE_THROWS_AS(make_insert("multiband.saturation", R"({"band0.type":)" + undeclared + "}"),
                    sonare::SonareException);
  REQUIRE_THROWS_AS(make_insert("multiband.saturation", R"({"band0.type":-1})"),
                    sonare::SonareException);
}

TEST_CASE("multiband.saturation band algorithms each produce a different output",
          "[mastering][multiband][param_wiring]") {
  const auto input = three_band_signal();
  std::vector<std::vector<float>> outputs;
  for (int type = 0; type <= static_cast<int>(SaturationType::Exciter); ++type) {
    outputs.push_back(
        run_insert("multiband.saturation",
                   R"({"band1.driveDb":18,"band1.type":)" + std::to_string(type) + "}", input));
  }

  for (std::size_t a = 0; a + 1 < outputs.size(); ++a) {
    for (std::size_t b = a + 1; b < outputs.size(); ++b) {
      CAPTURE(a, b);
      REQUIRE(outputs.at(a) != outputs.at(b));
    }
  }
}

TEST_CASE("multiband.saturation band enabled=false keeps the band out of the sum",
          "[mastering][multiband][param_wiring]") {
  auto processor = make_insert("multiband.saturation", R"({"band0.enabled":0})");
  auto* mb = dynamic_cast<MultibandSaturation*>(processor.get());
  REQUIRE(mb != nullptr);
  REQUIRE_FALSE(mb->config().bands.at(0).enabled);
  REQUIRE(mb->config().bands.at(1).enabled);

  // A disabled band contributes nothing of its own: its drive cannot reach the
  // output at all, while the same drive on the enabled band does.
  const auto input = three_band_signal();
  const auto off_driven =
      run_insert("multiband.saturation", R"({"band1.enabled":0,"band1.driveDb":24})", input);
  const auto off_clean =
      run_insert("multiband.saturation", R"({"band1.enabled":0,"band1.driveDb":0})", input);
  const auto on_driven =
      run_insert("multiband.saturation", R"({"band1.enabled":1,"band1.driveDb":24})", input);

  REQUIRE(off_driven == off_clean);
  REQUIRE(off_driven != on_driven);
}

namespace {

// Message of the SonareException @p call throws, or empty when it returns.
template <typename Fn>
std::string refusal_of(Fn&& call) {
  try {
    call();
  } catch (const sonare::SonareException& error) {
    return error.what();
  }
  return {};
}

// Whether @p message refuses @p key as an unknown key.
bool names_unread_key(const std::string& message, const std::string& key) {
  const std::string lead = "unknown key " + key;
  return message.compare(0, lead.size(), lead) == 0 &&
         (message.size() == lead.size() || message[lead.size()] == ' ');
}

// Whether @p message refuses @p key with the accepted list naming @p current, and no successor.
bool lists_current_key(const std::string& message, const std::string& key,
                       const std::string& current) {
  const std::string lead = "unknown key " + key + " (expected ";
  return message.compare(0, lead.size(), lead) == 0 &&
         message.find(current, lead.size()) != std::string::npos &&
         message.find("renamed") == std::string::npos;
}

}  // namespace

TEST_CASE("the named-processor entry points refuse a key the processor does not read",
          "[mastering][param_wiring]") {
  namespace api = sonare::mastering::api;
  constexpr int kRate = 48000;
  const std::vector<float> a(4800, 0.1f);
  const std::vector<float> b(4800, 0.05f);
  const std::vector<Param> typo{{"gainDb", -6.0}};

  SECTION("mono") {
    const std::string message = refusal_of(
        [&] { api::apply_named_processor("utility.gain", a.data(), a.size(), kRate, typo); });
    CHECK(message == "unknown key gainDb (expected levelDb)");
    const auto result =
        api::apply_named_processor("utility.gain", a.data(), a.size(), kRate, {{"levelDb", -6.0}});
    CHECK(result.samples.at(100) < 0.06f);
  }
  SECTION("stereo") {
    CHECK(names_unread_key(refusal_of([&] {
                             apply_named_processor_stereo("dynamics.compressor", a.data(), b.data(),
                                                          a.size(), kRate, {{"bogus", 1.0}});
                           }),
                           "bogus"));
  }
  SECTION("effects insert, mono and stereo") {
    CHECK(names_unread_key(refusal_of([&] {
                             api::apply_named_processor("effects.modulation.chorus", a.data(),
                                                        a.size(), kRate, {{"bogus", 1.0}});
                           }),
                           "bogus"));
    CHECK(names_unread_key(refusal_of([&] {
                             apply_named_processor_stereo("effects.modulation.chorus", a.data(),
                                                          b.data(), a.size(), kRate,
                                                          {{"bogus", 1.0}});
                           }),
                           "bogus"));
  }
  SECTION("pair processors and analyses") {
    CHECK(names_unread_key(refusal_of([&] {
                             api::apply_named_pair_processor("match.abCrossfade", a.data(),
                                                             b.data(), a.size(), kRate,
                                                             {{"mixx", 0.5}});
                           }),
                           "params.mixx"));
    CHECK(names_unread_key(refusal_of([&] {
                             api::apply_named_pair_processor_stereo(
                                 "match.abCrossfade", a.data(), a.data(), b.data(), b.data(),
                                 a.size(), kRate, {{"mixx", 0.5}});
                           }),
                           "params.mixx"));
    CHECK(names_unread_key(refusal_of([&] {
                             api::analyze_named_pair("match.referenceLoudness", a.data(), b.data(),
                                                     a.size(), kRate, {{"bogus", 1.0}});
                           }),
                           "params.bogus"));
    CHECK(names_unread_key(refusal_of([&] {
                             api::analyze_named_stereo("stereo.monoCompatCheck", a.data(), b.data(),
                                                       a.size(), kRate, {{"bogus", 1.0}});
                           }),
                           "params.bogus"));
  }
}

TEST_CASE("an unknown insert key lists the keys the insert reads, indices collapsed",
          "[mastering][param_wiring]") {
  namespace api = sonare::mastering::api;
  CHECK(sonare::util::json::schema::expected_keys({"mix", "band1.gainDb", "band0.gainDb",
                                                   "cutoff0Hz", "band12.dyn3.q", "band0.dyn0.q"}) ==
        "band{i}.dyn{i}.q, band{i}.gainDb, cutoff0Hz, mix");

  const std::string multiband = refusal_of(
      [&] { (void)api::insert_timing("multiband.compressor", R"({"bogus":1})", 48000.0); });
  CHECK(names_unread_key(multiband, "params.bogus"));
  CHECK(multiband.find("band{i}.attackMs") != std::string::npos);
  CHECK(multiband.find("band0.") == std::string::npos);
  // Only the first unread key (sorted) is named.
  const std::string two = refusal_of([&] {
    (void)api::insert_timing("multiband.compressor", R"({"zeta":1,"alpha":1})", 48000.0);
  });
  CHECK(names_unread_key(two, "params.alpha"));
  CHECK(two.find("zeta") == std::string::npos);
}

TEST_CASE("every key the catalog publishes for an offline processor is one it reads",
          "[mastering][param_wiring]") {
  namespace api = sonare::mastering::api;
  namespace json = sonare::util::json;
  constexpr int kRate = 48000;
  const std::vector<float> left =
      sonare::test::generate_sine_samples(440.0f, kRate, kRate / 4, 0.3f);
  const std::vector<float> right =
      sonare::test::generate_sine_samples(660.0f, kRate, kRate / 4, 0.3f);
  const auto stereo_only = api::stereo_processor_names();
  const json::Value catalog = json::parse_strict(api::processor_catalog_json());
  std::vector<std::string> defects;
  std::size_t ran = 0;
  for (const std::string& id : api::processor_names()) {
    std::vector<Param> params;
    for (const json::Value& entry : catalog.as_array()) {
      if (entry["id"].as_string() != id) continue;
      // A slot is live only from the crossover count it declares, so its keys go in only then.
      double cutoffs = 0.0;
      for (const json::Value& param : entry["params"].as_array()) {
        const std::string& name = param["name"].as_string();
        if (name.rfind("cutoff", 0) == 0 && param["default"].is_number()) ++cutoffs;
      }
      std::set<std::string> dormant_slots;
      for (const json::Value& slot : entry["slots"].as_array()) {
        const json::Value& needed = slot["minCrossoverCutoffs"];
        const json::Value& parent = slot["parent"];
        if ((needed.is_number() && needed.as_number() > cutoffs) ||
            (parent.is_string() && dormant_slots.count(parent.as_string()) != 0)) {
          dormant_slots.insert(slot["name"].as_string());
        }
      }
      for (const json::Value& param : entry["params"].as_array()) {
        const std::string& name = param["name"].as_string();
        if (param["slot"].is_string() && dormant_slots.count(param["slot"].as_string()) != 0) {
          continue;
        }
        // Read only beside a cabinet impulse response, which the offline path cannot carry.
        if (name == "cabIrSampleRate") continue;
        const json::Value& fallback = param["default"];
        if (fallback.is_number()) params.push_back({name, fallback.as_number()});
        if (fallback.is_bool()) params.push_back({name, fallback.as_bool() ? 1.0 : 0.0});
      }
    }
    const bool stereo = std::find(stereo_only.begin(), stereo_only.end(), id) != stereo_only.end();
    const std::string message = refusal_of([&] {
      if (stereo) {
        apply_named_processor_stereo(id, left.data(), right.data(), left.size(), kRate, params);
      } else {
        api::apply_named_processor(id, left.data(), left.size(), kRate, params);
      }
    });
    if (message.rfind("unknown key ", 0) == 0) defects.push_back(message);
    if (message.empty()) ++ran;
  }
  for (const std::string& defect : defects) UNSCOPED_INFO(defect.substr(0, 160));
  CHECK(defects.empty());
  CHECK(ran >= 60);
}

TEST_CASE("a renamed processor parameter is refused with the keys the processor reads",
          "[mastering][param_wiring]") {
  namespace api = sonare::mastering::api;
  const std::vector<float> samples(2048, 0.25f);

  SECTION("declip reads its threshold in dBFS") {
    const std::vector<Param> params{{"clipThresholdDb", -0.5}};
    const auto config = api::detail::declip_config(make_map(params));
    CHECK(config.clip_threshold == Catch::Approx(std::pow(10.0f, -0.5f / 20.0f)).margin(1e-6));
    CHECK(api::detail::declip_config(make_map({})).clip_threshold == 0.98f);

    const std::string message = refusal_of([&] {
      api::apply_named_processor("repair.declip", samples.data(), samples.size(), 48000,
                                 {{"clipThreshold", 0.9}});
    });
    CHECK(names_unread_key(message, "clipThreshold"));
    CHECK(message.find("clipThresholdDb") != std::string::npos);
  }

  SECTION("an insert key renamed for 2.0 is refused with the keys that insert reads") {
    const std::vector<std::vector<std::string>> rows = {
        {"dynamics.deesser", "bandpassQ", "bandPassQ"},
        {"effects.acoustic.roomMorph", "maxSeconds", "maxSec"},
        {"effects.reverb.room", "maxSeconds", "maxSec"},
        {"effects.modulation.pitchShifter", "semitones", "pitchSemitones"},
        {"effects.modulation.pitchShifter", "semitones2", "pitchSemitones2"},
        {"effects.modulation.pitchShifter", "cents", "pitchCents"},
        {"effects.modulation.pitchShifter", "cents2", "pitchCents2"},
        {"effects.modulation.rotary", "accelTauS", "accelTauSec"},
        {"effects.modulation.rotary", "decelTauS", "decelTauSec"},
        {"effects.reverb.velvet", "reverbTimeS", "reverbTimeSec"},
        {"voice.changer", "eqHighpassHz", "eqHighPassHz"},
        {"voice.changer", "retuneSemitones", "retunePitchSemitones"},
        {"voice.changer", "retuneGrainSize", "retuneGrainSizeSamples"},
    };
    for (const auto& row : rows) {
      CAPTURE(row[0], row[1]);
      const std::string message =
          refusal_of([&] { (void)api::insert_timing(row[0], "{\"" + row[1] + "\":1}", 48000.0); });
      CHECK(lists_current_key(message, "params." + row[1], row[2]));
    }
    // The old spelling is a live key elsewhere, so another insert lists its own keys.
    const std::string elsewhere = refusal_of(
        [&] { (void)api::insert_timing("effects.reverb.velvet", "{\"semitones\":1}", 48000.0); });
    CHECK(names_unread_key(elsewhere, "params.semitones"));
    CHECK(elsewhere.find("renamed") == std::string::npos);

    const std::string trim = refusal_of([&] {
      api::apply_named_processor("repair.trimSilence", samples.data(), samples.size(), 48000,
                                 {{"threshold", 0.001}});
    });
    CHECK(lists_current_key(trim, "threshold", "thresholdDb"));
  }

  SECTION("the true-peak ceilings are named in dBTP") {
    for (const char* processor :
         {"maximizer.truePeakLimiter", "maximizer.adaptiveRelease", "maximizer.loudnessOptimize"}) {
      CAPTURE(processor);
      const std::string message = refusal_of([&] {
        api::apply_named_processor(processor, samples.data(), samples.size(), 48000,
                                   {{"ceilingDb", -1.0}});
      });
      CHECK(lists_current_key(message, "ceilingDb", "ceilingDbtp"));
    }
  }

  SECTION("compressor and router keep their indices under the new names") {
    sonare::mastering::dynamics::Compressor compressor;
    unsigned int hz_id = 99;
    for (const auto& descriptor : compressor.parameter_descriptors()) {
      if (descriptor.key == "sidechainHighPassHz") hz_id = descriptor.id;
      CHECK(descriptor.key.find("Hpf") == std::string::npos);
      CHECK(descriptor.key != "sidechainHighPassEnabled");
    }
    CHECK(hz_id == 8);

    std::vector<std::string> unknown;
    REQUIRE(make_insert("dynamics.compressor", R"({"sidechainHighPassHz":200})", &unknown) !=
            nullptr);
    CHECK(unknown.empty());
    for (const char* old_key : {"sidechainHpfHz"}) {
      const std::string message = refusal_of([&] {
        api::apply_named_processor("dynamics.compressor", samples.data(), samples.size(), 48000,
                                   {{old_key, 1.0}});
      });
      CAPTURE(message);
      CHECK(names_unread_key(message, old_key));
      CHECK(message.find("sidechainHighPass") != std::string::npos);
    }

    std::vector<std::string> router_unknown;
    REQUIRE(make_insert("dynamics.sidechainRouter", R"({"sidechainHighPassHz":200})",
                        &router_unknown) != nullptr);
    CHECK(router_unknown.empty());
    REQUIRE(make_insert("dynamics.sidechainRouter", R"({"sidechainHpfHz":200})", &router_unknown) !=
            nullptr);
    CHECK(router_unknown == std::vector<std::string>{"sidechainHpfHz"});
  }
}

TEST_CASE("a reverb key given beside its alias is ignored for the alias the insert prefers",
          "[mastering][param_wiring]") {
  namespace api = sonare::mastering::api;
  namespace detail = sonare::mastering::api::detail;
  struct Alias {
    const char* name;
    const char* first;
    const char* second;
    double first_value;
    double second_value;
  };
  const Alias aliases[] = {
      {"effects.reverb.plate", "decaySec", "decay", 2.0, 0.5},
      {"effects.reverb.fdn", "decaySec", "decay", 2.0, 0.5},
      {"effects.reverb.fdn", "damping", "hfDamping", 0.3, 0.7},
      {"effects.reverb.velvet", "decaySec", "reverbTimeSec", 2.0, 1.0},
  };
  const auto json_of = [](const std::vector<std::pair<std::string, double>>& keys) {
    std::string json = "{";
    for (const auto& [key, value] : keys) {
      if (json.size() > 1) json += ",";
      json += "\"" + key + "\":" + std::to_string(value);
    }
    return json + "}";
  };
  const auto constructed = [](const sonare::rt::ProcessorBase& processor) {
    std::vector<std::pair<std::string, float>> values;
    for (const auto& descriptor : processor.parameter_descriptors()) {
      float value = 0.0f;
      if (processor.constructed_parameter_value(descriptor.id, &value)) {
        values.emplace_back(descriptor.key, value);
      }
    }
    return values;
  };
  for (const Alias& alias : aliases) {
    CAPTURE(alias.name, alias.first, alias.second);

    detail::ParamMap probe;
    REQUIRE(detail::build_insert(alias.name, probe) != nullptr);
    const auto& exclusive = probe.probed_exclusive();
    REQUIRE(exclusive.count(alias.first) == 1);
    REQUIRE(exclusive.count(alias.second) == 1);
    const auto& of_first = exclusive.at(alias.first);
    const auto& of_second = exclusive.at(alias.second);
    CHECK(std::find(of_first.begin(), of_first.end(), alias.second) != of_first.end());
    CHECK(std::find(of_second.begin(), of_second.end(), alias.first) != of_second.end());

    const auto first_alone = make_insert(alias.name, json_of({{alias.first, alias.first_value}}));
    REQUIRE(first_alone != nullptr);
    const std::string both =
        json_of({{alias.first, alias.first_value}, {alias.second, alias.second_value}});
    for (const bool report_unknown : {false, true}) {
      CAPTURE(report_unknown);
      std::vector<std::string> unknown;
      detail::IgnoredParamScope scope;
      const auto processor = make_insert(alias.name, both, report_unknown ? &unknown : nullptr);
      REQUIRE(processor != nullptr);
      CHECK(unknown.empty());
      REQUIRE(scope.params().size() == 1);
      CHECK(scope.params()[0].key == alias.second);
      CHECK(scope.params()[0].used == alias.first);
      CHECK(constructed(*processor) == constructed(*first_alone));
    }

    const std::vector<float> samples(4800, 0.1f);
    CHECK_NOTHROW(api::apply_named_processor(
        alias.name, samples.data(), samples.size(), 48000,
        {{alias.first, alias.first_value}, {alias.second, alias.second_value}}));

    for (const auto& [key, value] :
         {std::pair<const char*, double>{alias.first, alias.first_value},
          std::pair<const char*, double>{alias.second, alias.second_value}}) {
      CAPTURE(key);
      std::vector<std::string> unknown;
      detail::IgnoredParamScope scope;
      CHECK(make_insert(alias.name, json_of({{key, value}}), &unknown) != nullptr);
      CHECK(unknown.empty());
      CHECK(scope.params().empty());
    }
  }
}

TEST_CASE("waveshaper refuses an unimplemented antialiasing mode in the published tokens",
          "[mastering][saturation][param_wiring]") {
  using sonare::mastering::saturation::WaveshaperCurve;
  const auto json = [](AliasingControl aliasing, WaveshaperCurve curve) {
    return R"({"aliasing":)" + std::to_string(static_cast<int>(aliasing)) + R"(,"curve":)" +
           std::to_string(static_cast<int>(curve)) + "}";
  };
  const std::string adaa1 = refusal_of([&] {
    make_insert("saturation.waveshaper", json(AliasingControl::Adaa1, WaveshaperCurve::Asymmetric));
  });
  CHECK(adaa1 == "aliasing adaa1 is not supported when curve is asymmetric");
  const std::string adaa2 = refusal_of([&] {
    make_insert("saturation.waveshaper", json(AliasingControl::Adaa2, WaveshaperCurve::Tanh));
  });
  CHECK(adaa2 == "aliasing adaa2 is not supported");
  for (const std::string& message : {adaa1, adaa2}) {
    CHECK(message.find("::") == std::string::npos);
  }
  CHECK(make_insert("saturation.waveshaper", json(AliasingControl::Adaa1, WaveshaperCurve::Tanh)) !=
        nullptr);
}
