/// @file sonare_c_features_extra_test.cpp
/// @brief Tests for the spectral-contrast / poly-features / zero-crossings /
///        tuning C API functions added on top of the core feature wrappers.

#include <sonare/sonare_c.h>

#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "support/audio_fixtures.h"
#if defined(SONARE_WITH_MIXING)
#include "support/alloc_guard.h"
#endif
#include "util/constants.h"
#include "util/db.h"

namespace {

constexpr int kSampleRate = 22050;

// Returns a non-null sentinel so we can assert the wrapper clears outputs.
float* non_null_floats() { return reinterpret_cast<float*>(static_cast<std::uintptr_t>(0x1)); }
int* non_null_ints() { return reinterpret_cast<int*>(static_cast<std::uintptr_t>(0x1)); }

}  // namespace

TEST_CASE("sonare_note_segments validates and returns frame-accurate regions",
          "[c_api][features]") {
  const std::vector<float> f0 = {440.0f, 445.0f, 435.0f, 444.0f, 436.0f, 0.0f, 0.0f,
                                 660.0f, 666.0f, 654.0f, 665.0f, 655.0f, 0.0f};
  const std::vector<float> voiced = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f,
                                     1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f};
  SonareNoteSegmentsResult out{};
  SonareNoteSegmenterConfig config;
  sonare_note_segmenter_config_init(&config);

  REQUIRE(sonare_note_segments(f0.data(), voiced.data(), nullptr, f0.size(), 100.0f, &config,
                               &out) == SONARE_OK);
  REQUIRE(out.count == 2);
  REQUIRE(out.segments != nullptr);
  REQUIRE(out.segments[0].frame_start == 0);
  REQUIRE(out.segments[0].frame_end == 5);
  REQUIRE(out.segments[0].start_sec == Catch::Approx(0.0f));
  REQUIRE(out.segments[0].end_sec == Catch::Approx(0.05f));
  REQUIRE(out.segments[1].frame_start == 7);
  REQUIRE(out.segments[1].frame_end == 12);
  REQUIRE(out.segments[1].start_sec == Catch::Approx(0.07f));
  REQUIRE(out.segments[1].end_sec == Catch::Approx(0.12f));
  sonare_free_note_segments_result(&out);
  REQUIRE(out.segments == nullptr);
  REQUIRE(out.count == 0);

  out.segments = reinterpret_cast<SonareNoteSegment*>(static_cast<std::uintptr_t>(0x1));
  out.count = 7;
  // Exactly one of voiced_prob and voiced: both and neither are refused, naming both.
  const std::vector<int32_t> flags(voiced.size(), 1);
  REQUIRE(sonare_note_segments(f0.data(), voiced.data(), flags.data(), f0.size(), 100.0f, &config,
                               &out) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) ==
        "voiced must be NULL when voiced_prob is not NULL");
  REQUIRE(out.segments == nullptr);
  REQUIRE(out.count == 0);
  out.segments = reinterpret_cast<SonareNoteSegment*>(static_cast<std::uintptr_t>(0x1));
  out.count = 7;
  REQUIRE(sonare_note_segments(f0.data(), nullptr, nullptr, f0.size(), 100.0f, &config, &out) ==
          SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) == "voiced_prob and voiced must not both be NULL");
  REQUIRE(out.segments == nullptr);
  REQUIRE(out.count == 0);

  // A frame carrying no pitch is spelled zero, negative or non-finite, and the
  // segmenter reads all three as unvoiced rather than refusing the track.
  const float non_finite = std::numeric_limits<float>::quiet_NaN();
  REQUIRE(sonare_note_segments(&non_finite, voiced.data(), nullptr, 1, 100.0f, &config, &out) ==
          SONARE_OK);
  sonare_free_note_segments_result(&out);

  // The voicing probability is still checked, because it is compared against a
  // threshold and a non-finite one would lose that comparison silently. This is
  // what keeps the acceptance above from reading as a dropped check.
  const float bad_prob = std::numeric_limits<float>::quiet_NaN();
  const float good_f0 = 220.0f;
  REQUIRE(sonare_note_segments(&good_f0, &bad_prob, nullptr, 1, 100.0f, &config, &out) ==
          SONARE_ERROR_INVALID_PARAMETER);
}

TEST_CASE("sonare_note_segments reads voiced flags as 0/1 probabilities", "[c_api][features]") {
  const std::vector<float> f0 = {440.0f, 445.0f, 435.0f, 444.0f, 436.0f, 0.0f, 0.0f,
                                 660.0f, 666.0f, 654.0f, 665.0f, 655.0f, 0.0f};
  const std::vector<int32_t> flags = {1, 1, 1, 1, 1, 0, 0, 1, 1, 1, 1, 1, 0};
  const std::vector<float> probabilities(flags.begin(), flags.end());
  SonareNoteSegmenterConfig config;
  sonare_note_segmenter_config_init(&config);

  SonareNoteSegmentsResult from_flags{};
  SonareNoteSegmentsResult from_probabilities{};
  REQUIRE(sonare_note_segments(f0.data(), nullptr, flags.data(), f0.size(), 100.0f, &config,
                               &from_flags) == SONARE_OK);
  REQUIRE(sonare_note_segments(f0.data(), probabilities.data(), nullptr, f0.size(), 100.0f, &config,
                               &from_probabilities) == SONARE_OK);
  REQUIRE(from_flags.count == 2);
  REQUIRE(from_flags.count == from_probabilities.count);
  for (size_t i = 0; i < from_flags.count; ++i) {
    CHECK(from_flags.segments[i].frame_start == from_probabilities.segments[i].frame_start);
    CHECK(from_flags.segments[i].frame_end == from_probabilities.segments[i].frame_end);
    CHECK(from_flags.segments[i].start_sec == from_probabilities.segments[i].start_sec);
    CHECK(from_flags.segments[i].end_sec == from_probabilities.segments[i].end_sec);
    CHECK(from_flags.segments[i].median_cents == from_probabilities.segments[i].median_cents);
  }
  sonare_free_note_segments_result(&from_flags);
  sonare_free_note_segments_result(&from_probabilities);
}

TEST_CASE("sonare_note_segments treats an oversized finite duration as empty",
          "[c_api][features]") {
  const std::vector<float> f0 = {440.0f, 440.0f, 440.0f};
  const std::vector<float> voiced = {1.0f, 1.0f, 1.0f};
  SonareNoteSegmenterConfig config;
  sonare_note_segmenter_config_init(&config);
  config.min_note_ms = std::numeric_limits<float>::max();

  SonareNoteSegmentsResult out;
  out.segments = reinterpret_cast<SonareNoteSegment*>(static_cast<std::uintptr_t>(0x1));
  out.count = 9;
  REQUIRE(sonare_note_segments(f0.data(), voiced.data(), nullptr, f0.size(), 100.0f, &config,
                               &out) == SONARE_OK);
  REQUIRE(out.segments == nullptr);
  REQUIRE(out.count == 0);
}

TEST_CASE("sonare_note_segments rejects invalid timing controls and clears outputs",
          "[c_api][features]") {
  const std::vector<float> f0 = {440.0f, 440.0f};
  const std::vector<float> voiced = {1.0f, 1.0f};
  SonareNoteSegmenterConfig config;
  sonare_note_segmenter_config_init(&config);
  SonareNoteSegmentsResult out{};

  const float negative_neighbor = std::nextafter(0.0f, -1.0f);
  const float nan = std::numeric_limits<float>::quiet_NaN();
  for (const float bad_threshold : {negative_neighbor, nan}) {
    config.segmentation_threshold_cents = bad_threshold;
    config.min_note_ms = 0.0f;
    out.segments = reinterpret_cast<SonareNoteSegment*>(static_cast<std::uintptr_t>(0x1));
    out.count = 7;
    REQUIRE(sonare_note_segments(f0.data(), voiced.data(), nullptr, f0.size(), 100.0f, &config,
                                 &out) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(out.segments == nullptr);
    REQUIRE(out.count == 0);
  }
  for (const float bad_min_note_ms : {negative_neighbor, nan}) {
    config.segmentation_threshold_cents = 50.0f;
    config.min_note_ms = bad_min_note_ms;
    out.segments = reinterpret_cast<SonareNoteSegment*>(static_cast<std::uintptr_t>(0x1));
    out.count = 7;
    REQUIRE(sonare_note_segments(f0.data(), voiced.data(), nullptr, f0.size(), 100.0f, &config,
                                 &out) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(out.segments == nullptr);
    REQUIRE(out.count == 0);
  }

  // 0 is not a segmentation threshold or a reference pitch, and a zeroed struct was never
  // started from its init function.
  for (const int field : {0, 1}) {
    sonare_note_segmenter_config_init(&config);
    (field == 0 ? config.segmentation_threshold_cents : config.reference_hz) = 0.0f;
    REQUIRE(sonare_note_segments(f0.data(), voiced.data(), nullptr, f0.size(), 100.0f, &config,
                                 &out) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(std::string(sonare_last_error_message())
              .find(field == 0 ? "config.segmentation_threshold_cents" : "config.reference_hz") ==
          0);
  }
  SonareNoteSegmenterConfig zeroed{};
  REQUIRE(sonare_note_segments(f0.data(), voiced.data(), nullptr, f0.size(), 100.0f, &zeroed,
                               &out) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) ==
        "config.struct_size must be set by sonare_note_segmenter_config_init");
}

TEST_CASE("sonare_spectral_contrast", "[c_api][features]") {
  auto samples = sonare::test::generate_sine_samples(
      440.0f, kSampleRate, static_cast<int>(static_cast<float>(kSampleRate) * 1.0f), 1.0f);

  SECTION("returns [(n_bands + 1) x n_frames] matrix") {
    const int n_bands = 6;
    float* out = nullptr;
    int rows = 0;
    int cols = 0;
    size_t length = 0;
    REQUIRE(sonare_spectral_contrast(samples.data(), samples.size(), kSampleRate, 2048, 512,
                                     n_bands, 200.0f, 0.02f, &out, &length, &rows,
                                     &cols) == SONARE_OK);
    REQUIRE(out != nullptr);
    REQUIRE(rows == n_bands + 1);
    REQUIRE(cols > 0);
    const size_t total = static_cast<size_t>(rows) * static_cast<size_t>(cols);
    REQUIRE(length == total);
    for (size_t i = 0; i < total; ++i) {
      REQUIRE(std::isfinite(out[i]));
    }
    sonare_free_floats(out);
  }

  SECTION("rejects null outputs without writing") {
    float* out = non_null_floats();
    int rows = 7;
    int cols = 7;
    size_t length = 7;
    REQUIRE(sonare_spectral_contrast(samples.data(), samples.size(), kSampleRate, 2048, 512, 6,
                                     200.0f, 0.02f, nullptr, &length, &rows,
                                     &cols) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_spectral_contrast(samples.data(), samples.size(), kSampleRate, 2048, 512, 6,
                                     200.0f, 0.02f, &out, nullptr, &rows,
                                     &cols) == SONARE_ERROR_INVALID_PARAMETER);
  }

  SECTION("invalid params clear outputs") {
    float* out = non_null_floats();
    int rows = 7;
    int cols = 7;
    size_t length = 7;
    // Null samples is an invalid parameter; outputs must be cleared.
    REQUIRE(sonare_spectral_contrast(nullptr, samples.size(), kSampleRate, 2048, 512, 6, 200.0f,
                                     0.02f, &out, &length, &rows,
                                     &cols) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(out == nullptr);
    REQUIRE(length == 0);
    REQUIRE(rows == 0);
    REQUIRE(cols == 0);

    // n_bands <= 0 propagates as invalid parameter from the C++ layer.
    out = non_null_floats();
    rows = 7;
    cols = 7;
    length = 7;
    REQUIRE(sonare_spectral_contrast(samples.data(), samples.size(), kSampleRate, 2048, 512, 0,
                                     200.0f, 0.02f, &out, &length, &rows,
                                     &cols) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(out == nullptr);
    REQUIRE(length == 0);
    REQUIRE(rows == 0);
    REQUIRE(cols == 0);
  }
}

TEST_CASE("sonare_poly_features", "[c_api][features]") {
  auto samples = sonare::test::generate_sine_samples(
      440.0f, kSampleRate, static_cast<int>(static_cast<float>(kSampleRate) * 1.0f), 1.0f);

  SECTION("returns [(order + 1) x n_frames] matrix") {
    const int order = 2;
    float* out = nullptr;
    int rows = 0;
    int cols = 0;
    size_t length = 0;
    REQUIRE(sonare_poly_features(samples.data(), samples.size(), kSampleRate, 2048, 512, order,
                                 &out, &length, &rows, &cols) == SONARE_OK);
    REQUIRE(out != nullptr);
    REQUIRE(rows == order + 1);
    REQUIRE(cols > 0);
    const size_t total = static_cast<size_t>(rows) * static_cast<size_t>(cols);
    REQUIRE(length == total);
    for (size_t i = 0; i < total; ++i) {
      REQUIRE(std::isfinite(out[i]));
    }
    sonare_free_floats(out);
  }

  SECTION("rejects null outputs without writing") {
    float* out = non_null_floats();
    int rows = 7;
    int cols = 7;
    size_t length = 7;
    REQUIRE(sonare_poly_features(samples.data(), samples.size(), kSampleRate, 2048, 512, 1, nullptr,
                                 &length, &rows, &cols) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_poly_features(samples.data(), samples.size(), kSampleRate, 2048, 512, 1, &out,
                                 &length, &rows, nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  }

  SECTION("invalid params clear outputs") {
    float* out = non_null_floats();
    int rows = 7;
    int cols = 7;
    size_t length = 7;
    REQUIRE(sonare_poly_features(nullptr, samples.size(), kSampleRate, 2048, 512, 1, &out, &length,
                                 &rows, &cols) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(out == nullptr);
    REQUIRE(length == 0);
    REQUIRE(rows == 0);
    REQUIRE(cols == 0);
  }
}

TEST_CASE("sonare_zero_crossings", "[c_api][features]") {
  // Alternating-sign signal: a sign change occurs on every sample.
  std::vector<float> signal(16);
  for (size_t i = 0; i < signal.size(); ++i) {
    signal[i] = (i % 2 == 0) ? 1.0f : -1.0f;
  }

  SECTION("returns sorted crossing indices") {
    int* out = nullptr;
    size_t count = 0;
    REQUIRE(sonare_zero_crossings(signal.data(), signal.size(), sonare::constants::kEpsilon, 0, 1,
                                  1, &out, &count) == SONARE_OK);
    REQUIRE(count > 0);
    REQUIRE(out != nullptr);
    // pad=1 reports index 0; an alternating signal crosses on every later index.
    REQUIRE(out[0] == 0);
    for (size_t i = 1; i < count; ++i) {
      REQUIRE(out[i] > out[i - 1]);
    }
    sonare_free_ints(out);
  }

  SECTION("rejects null outputs without writing") {
    int* out = non_null_ints();
    size_t count = 7;
    REQUIRE(sonare_zero_crossings(signal.data(), signal.size(), sonare::constants::kEpsilon, 0, 1,
                                  1, nullptr, &count) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_zero_crossings(signal.data(), signal.size(), sonare::constants::kEpsilon, 0, 1,
                                  1, &out, nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  }

  SECTION("invalid params clear outputs") {
    int* out = non_null_ints();
    size_t count = 7;
    // Negative threshold is invalid.
    REQUIRE(sonare_zero_crossings(signal.data(), signal.size(), -1.0f, 0, 1, 1, &out, &count) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(out == nullptr);
    REQUIRE(count == 0);

    // Null samples with non-zero length is invalid.
    out = non_null_ints();
    count = 7;
    REQUIRE(sonare_zero_crossings(nullptr, signal.size(), sonare::constants::kEpsilon, 0, 1, 1,
                                  &out, &count) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(out == nullptr);
    REQUIRE(count == 0);
  }
}

TEST_CASE("sonare_rms_energy follows empty-output C ABI contract", "[c_api][features]") {
  SECTION("empty input clears stale outputs") {
    float* out = non_null_floats();
    size_t count = 7;
    REQUIRE(sonare_rms_energy(nullptr, 0, kSampleRate, 2048, 512, &out, &count) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(out == nullptr);
    REQUIRE(count == 0);
  }

  SECTION("invalid params clear outputs") {
    auto samples = sonare::test::generate_sine_samples(
        440.0f, kSampleRate, static_cast<int>(static_cast<float>(kSampleRate) * 0.1f), 1.0f);
    float* out = non_null_floats();
    size_t count = 7;
    REQUIRE(sonare_rms_energy(nullptr, samples.size(), kSampleRate, 2048, 512, &out, &count) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(out == nullptr);
    REQUIRE(count == 0);
  }
}

#if defined(SONARE_WITH_MIXING)
TEST_CASE("RMS feature output remains null on final allocation failure",
          "[c_api][features][allocation]") {
  const auto samples = sonare::test::generate_sine_samples(
      440.0f, kSampleRate, static_cast<int>(static_cast<float>(kSampleRate) * 0.5f), 1.0f);

  const auto measure_success = [&]() {
    float* out = nullptr;
    size_t count = 0;
    SonareError error = SONARE_ERROR_UNKNOWN;
    size_t allocations = 0;
    {
      sonare::test::AllocationGuard guard;
      error =
          sonare_rms_energy(samples.data(), samples.size(), kSampleRate, 1024, 256, &out, &count);
      allocations = guard.count();
    }
    REQUIRE(error == SONARE_OK);
    REQUIRE(out != nullptr);
    REQUIRE(count > 0);
    sonare_free_floats(out);
    return allocations;
  };

  (void)measure_success();
  const size_t allocations = measure_success();
  const size_t repeated_allocations = measure_success();
  REQUIRE(allocations > 0);
  REQUIRE(allocations == repeated_allocations);

  float* out = non_null_floats();
  size_t count = 99;
  SonareError error = SONARE_OK;
  {
    sonare::test::AllocationFailureAtGuard fail_output_copy(allocations);
    error = sonare_rms_energy(samples.data(), samples.size(), kSampleRate, 1024, 256, &out, &count);
  }
  REQUIRE(error == SONARE_ERROR_OUT_OF_MEMORY);
  REQUIRE(out == nullptr);
  REQUIRE(count == 0);
  sonare_free_floats(out);
}
#endif

TEST_CASE("C cyclic tempogram validates the window for an empty envelope",
          "[c_api][features][domain-signal]") {
  float unused = 0.0f;
  float* out = &unused;
  size_t count = 99;
  int frames = 99;
  CHECK(sonare_cyclic_tempogram(&unused, 0, kSampleRate, 1, 0, 30.0f, 12, &out, &count, &frames) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) == "win_length must be an integer in [2, 12288]");
  CHECK(out == nullptr);
  CHECK(count == 0);
  CHECK(frames == 0);

  REQUIRE(sonare_cyclic_tempogram(&unused, 0, kSampleRate, 1, 2, 30.0f, 12, &out, &count,
                                  &frames) == SONARE_OK);
  CHECK(out == nullptr);
  CHECK(count == 0);
  CHECK(frames == 0);
}

TEST_CASE("sonare_pitch_tuning", "[c_api][features]") {
  SECTION("returns a tuning offset in [-0.5, 0.5)") {
    // Frequencies exactly on equal-tempered pitches -> tuning near 0.
    std::vector<float> freqs = {440.0f, 880.0f, 220.0f};
    float tuning = -1.0f;
    REQUIRE(sonare_pitch_tuning(freqs.data(), freqs.size(), 0.01f, 12, &tuning) == SONARE_OK);
    REQUIRE(std::isfinite(tuning));
    // The interval is half-open at the TOP: a residual of +0.5 folds to -0.5,
    // so -0.5 is attainable and +0.5 is not. Asserting the mirror image of that
    // (> -0.5 and <= 0.5) is exactly the mistake the old docs invited -- it
    // passes here only because these frequencies are in tune, and would reject
    // the legitimate -0.5 a pitch half a bin flat produces.
    REQUIRE(tuning >= -0.5f);
    REQUIRE(tuning < 0.5f);
    REQUIRE(tuning == Catch::Approx(0.0f).margin(0.02f));
  }

  SECTION("accepts the -0.5 end of the interval") {
    // A pitch half a bin flat is the input that produces the boundary value.
    const float half_bin_flat = 440.0f * std::pow(2.0f, -0.5f / 12.0f);
    float tuning = 0.0f;
    REQUIRE(sonare_pitch_tuning(&half_bin_flat, 1, 0.01f, 12, &tuning) == SONARE_OK);
    REQUIRE(tuning == Catch::Approx(-0.5f).margin(1e-6f));
  }

  SECTION("NaN is unvoiced, while both infinities refuse by index and clear output") {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float half_bin_flat = 440.0f * std::pow(2.0f, -0.5f / 12.0f);
    const float mixed[] = {half_bin_flat, nan, 0.0f, -1.0f};
    float tuning = 0.25f;
    REQUIRE(sonare_pitch_tuning(mixed, 4, 0.01f, 12, &tuning) == SONARE_OK);
    CHECK(tuning == Catch::Approx(-0.5f).margin(1.0e-6f));

    for (const float infinity :
         {std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()}) {
      const float invalid[] = {440.0f, infinity};
      tuning = 0.25f;
      CHECK(sonare_pitch_tuning(invalid, 2, 0.01f, 12, &tuning) == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(std::string(sonare_last_error_message()) ==
            "frequencies contains a non-finite sample at index 1");
      CHECK(tuning == 0.0f);
    }
  }

  SECTION("rejects null out and invalid params") {
    std::vector<float> freqs = {440.0f};
    float tuning = 0.25f;
    REQUIRE(sonare_pitch_tuning(freqs.data(), freqs.size(), 0.01f, 12, nullptr) ==
            SONARE_ERROR_INVALID_PARAMETER);

    tuning = 0.25f;
    REQUIRE(sonare_pitch_tuning(freqs.data(), freqs.size(), 0.0f, 12, &tuning) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(tuning == 0.0f);

    tuning = 0.25f;
    REQUIRE(sonare_pitch_tuning(freqs.data(), freqs.size(), 0.01f, 0, &tuning) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(tuning == 0.0f);
  }
}

TEST_CASE("sonare_estimate_tuning", "[c_api][features]") {
  auto samples = sonare::test::generate_sine_samples(
      440.0f, kSampleRate, static_cast<int>(static_cast<float>(kSampleRate) * 1.0f), 1.0f);

  SECTION("returns a finite tuning offset") {
    float tuning = -1.0f;
    REQUIRE(sonare_estimate_tuning(samples.data(), samples.size(), kSampleRate, 2048, 512, 0.01f,
                                   12, &tuning) == SONARE_OK);
    REQUIRE(std::isfinite(tuning));
    REQUIRE(tuning > -0.5f);
    REQUIRE(tuning <= 0.5f);
  }

  SECTION("rejects null out and invalid params") {
    REQUIRE(sonare_estimate_tuning(samples.data(), samples.size(), kSampleRate, 2048, 512, 0.01f,
                                   12, nullptr) == SONARE_ERROR_INVALID_PARAMETER);

    float tuning = 0.25f;
    REQUIRE(sonare_estimate_tuning(samples.data(), samples.size(), kSampleRate, 2048, 512, 0.0f, 12,
                                   &tuning) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(tuning == 0.0f);

    tuning = 0.25f;
    REQUIRE(sonare_estimate_tuning(nullptr, samples.size(), kSampleRate, 2048, 512, 0.01f, 12,
                                   &tuning) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(tuning == 0.0f);
  }
}

// Like librosa.yin, YIN returns its global-minimum fallback for unvoiced frames.
TEST_CASE("sonare_pitch_yin keeps a finite fallback on unvoiced frames", "[c_api][features]") {
  std::vector<float> silence(static_cast<size_t>(kSampleRate), 0.0f);
  SonarePitchResult result{};
  REQUIRE(sonare_pitch_yin(silence.data(), silence.size(), kSampleRate, 2048, 512, 65.0f, 2093.0f,
                           0.3f, &result) == SONARE_OK);
  REQUIRE(result.n_frames > 0);
  bool any_unvoiced = false;
  for (int i = 0; i < result.n_frames; ++i) {
    REQUIRE(std::isfinite(result.f0[i]));
    if (result.voiced_flag[i] == 0) any_unvoiced = true;
  }
  REQUIRE(any_unvoiced);
  sonare_free_pitch_result(&result);
}

TEST_CASE("sonare_pitch_pyin fill_na", "[c_api][features]") {
  std::vector<float> silence(static_cast<size_t>(kSampleRate), 0.0f);

  SonarePitchResult nan_result{};
  REQUIRE(sonare_pitch_pyin(silence.data(), silence.size(), kSampleRate, 2048, 512, 65.0f, 2093.0f,
                            0.3f, /*fill_na=*/0, &nan_result) == SONARE_OK);
  REQUIRE(nan_result.n_frames > 0);
  bool any_nan = false;
  for (int i = 0; i < nan_result.n_frames; ++i) {
    if (std::isnan(nan_result.f0[i])) any_nan = true;
  }
  REQUIRE(any_nan);
  sonare_free_pitch_result(&nan_result);

  SonarePitchResult filled{};
  REQUIRE(sonare_pitch_pyin(silence.data(), silence.size(), kSampleRate, 2048, 512, 65.0f, 2093.0f,
                            0.3f, /*fill_na=*/1, &filled) == SONARE_OK);
  for (int i = 0; i < filled.n_frames; ++i) {
    REQUIRE(std::isfinite(filled.f0[i]));
  }
  sonare_free_pitch_result(&filled);
}

TEST_CASE("sonare_analyze_timbre exposes timbre_over_time", "[c_api][features]") {
  auto samples = sonare::test::generate_sine_samples(
      440.0f, kSampleRate, static_cast<int>(static_cast<float>(kSampleRate) * 2.0f), 1.0f);

  SonareTimbreResult result{};
  REQUIRE(sonare_analyze_timbre(samples.data(), samples.size(), kSampleRate, 2048, 512, 128, 13,
                                0.5f, &result) == SONARE_OK);

  // A 2s signal with a 0.5s window must yield at least one per-window snapshot,
  // and the pointer/count pair must be consistent.
  REQUIRE(result.timbre_over_time_count > 0);
  REQUIRE(result.timbre_over_time != nullptr);
  for (size_t i = 0; i < result.timbre_over_time_count; ++i) {
    const SonareTimbreFrame& frame = result.timbre_over_time[i];
    REQUIRE(std::isfinite(frame.brightness));
    REQUIRE(std::isfinite(frame.warmth));
    REQUIRE(std::isfinite(frame.density));
    REQUIRE(std::isfinite(frame.roughness));
    REQUIRE(std::isfinite(frame.complexity));
  }

  sonare_free_timbre_result(&result);

  // Double-free / free-after-clear must be safe (pointers nulled on free).
  sonare_free_timbre_result(&result);
  REQUIRE(result.timbre_over_time == nullptr);
  REQUIRE(result.timbre_over_time_count == 0);
}

TEST_CASE("sonare_trim_silence and sonare_split_silence reject an empty input",
          "[c_api][features][edge]") {
  // 0.1 s of silence framed by 0.1 s tones, so a real trim has to move both edges.
  const int quarter = kSampleRate / 10;
  const auto tone = sonare::test::generate_sine_samples(440.0f, kSampleRate, quarter, 1.0f);
  // Sized up front: GCC 15 at -O2 flags the growth path of a range insert with -Warray-bounds.
  std::vector<float> samples(2 * tone.size() + static_cast<size_t>(quarter), 0.0f);
  std::copy(tone.begin(), tone.end(), samples.begin());
  std::copy(tone.begin(), tone.end(), samples.end() - static_cast<std::ptrdiff_t>(tone.size()));

  const std::vector<float> silence(static_cast<size_t>(kSampleRate), 0.0f);

  SECTION("trim: normal, all-silent and empty are three distinct outcomes") {
    float* out = nullptr;
    size_t count = 0;
    int64_t start = -1;
    int64_t end = -1;

    REQUIRE(sonare_trim_silence(samples.data(), samples.size(), 60.0f, 2048, 512, &out, &count,
                                &start, &end) == SONARE_OK);
    REQUIRE(count > 0);
    REQUIRE(out != nullptr);
    REQUIRE(end > start);
    sonare_free_floats(out);

    // All-silent still succeeds and reports the zero range.
    out = nullptr;
    count = 7;
    start = -1;
    end = -1;
    REQUIRE(sonare_trim_silence(silence.data(), silence.size(), 60.0f, 2048, 512, &out, &count,
                                &start, &end) == SONARE_OK);
    REQUIRE(out == nullptr);
    REQUIRE(count == 0);
    REQUIRE(start == 0);
    REQUIRE(end == 0);

    // Empty no longer shares that result: it is an error, with a message.
    REQUIRE(sonare_trim_silence(nullptr, 0, 60.0f, 2048, 512, &out, &count, &start, &end) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(std::string(sonare_last_error_message()).find("empty") != std::string::npos);
  }

  SECTION("split: normal, all-silent and empty are three distinct outcomes") {
    int* intervals = nullptr;
    size_t interval_count = 0;

    REQUIRE(sonare_split_silence(samples.data(), samples.size(), 60.0f, 2048, 512, &intervals,
                                 &interval_count) == SONARE_OK);
    REQUIRE(interval_count > 0);
    REQUIRE(intervals != nullptr);
    sonare_free_ints(intervals);

    intervals = nullptr;
    interval_count = 7;
    REQUIRE(sonare_split_silence(silence.data(), silence.size(), 60.0f, 2048, 512, &intervals,
                                 &interval_count) == SONARE_OK);
    REQUIRE(intervals == nullptr);
    REQUIRE(interval_count == 0);

    REQUIRE(sonare_split_silence(nullptr, 0, 60.0f, 2048, 512, &intervals, &interval_count) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(std::string(sonare_last_error_message()).find("empty") != std::string::npos);
  }
}

TEST_CASE("sonare_split_silence_common keeps what any one signal sounds through",
          "[c_api][features]") {
  // Two takes of one part sounding in disjoint halves. What they share is the
  // silence outside both, so neither sounding region may be cut.
  const size_t tenth = static_cast<size_t>(kSampleRate) / 10;
  const auto tone = sonare::test::generate_sine_samples(440.0f, kSampleRate, tenth, 1.0f);
  std::vector<float> early(static_cast<size_t>(kSampleRate), 0.0f);
  std::vector<float> late(static_cast<size_t>(kSampleRate), 0.0f);
  std::copy(tone.begin(), tone.end(), early.begin());
  std::copy(tone.begin(), tone.end(), late.begin() + static_cast<long>(5 * tenth));

  const auto intervals_of = [](const std::vector<const float*>& signals,
                               const std::vector<size_t>& lengths) {
    int* flat = nullptr;
    size_t count = 7;
    REQUIRE(sonare_split_silence_common(signals.data(), signals.size(), lengths.data(), 60.0f, 2048,
                                        512, &flat, &count, nullptr) == SONARE_OK);
    std::vector<int> out(flat, flat + count);
    if (flat != nullptr) sonare_free_ints(flat);
    return out;
  };

  SECTION("one signal answers exactly as sonare_split_silence does") {
    int* single = nullptr;
    size_t single_count = 0;
    REQUIRE(sonare_split_silence(early.data(), early.size(), 60.0f, 2048, 512, &single,
                                 &single_count) == SONARE_OK);
    const std::vector<int> expected(single, single + single_count);
    sonare_free_ints(single);

    REQUIRE(intervals_of({early.data()}, {early.size()}) == expected);
  }

  SECTION("the union is kept, and the order of the signals does not change it") {
    const std::vector<int> ab =
        intervals_of({early.data(), late.data()}, {early.size(), late.size()});
    const std::vector<int> ba =
        intervals_of({late.data(), early.data()}, {late.size(), early.size()});
    REQUIRE(ab == ba);

    // Two intervals, one per take: an intersection would have produced none.
    REQUIRE(ab.size() == 4);
    REQUIRE(ab[0] < ab[1]);
    REQUIRE(ab[1] < ab[2]);
    REQUIRE(ab[2] < ab[3]);
    REQUIRE(static_cast<size_t>(ab[2]) > 4 * tenth);
  }

  SECTION("all-silent and empty stay the two distinct outcomes they are alone") {
    const std::vector<float> silence(static_cast<size_t>(kSampleRate), 0.0f);
    REQUIRE(
        intervals_of({silence.data(), silence.data()}, {silence.size(), silence.size()}).empty());

    const std::vector<const float*> with_empty{early.data(), nullptr};
    const std::vector<size_t> lengths{early.size(), 0};
    int* flat = nullptr;
    size_t count = 7;
    REQUIRE(sonare_split_silence_common(with_empty.data(), with_empty.size(), lengths.data(), 60.0f,
                                        2048, 512, &flat, &count,
                                        nullptr) == SONARE_ERROR_INVALID_PARAMETER);

    REQUIRE(sonare_split_silence_common(nullptr, 0, nullptr, 60.0f, 2048, 512, &flat, &count,
                                        nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  }
}

TEST_CASE("sonare_split_silence_common report separates the three ways one interval happens",
          "[c_api][features]") {
  // One interval covering everything is the answer to three different
  // situations. Each section builds one of them and reads the pair of figures
  // that is supposed to tell it apart from the other two.
  const size_t tenth = static_cast<size_t>(kSampleRate) / 10;
  const auto report_of = [](const std::vector<const float*>& signals,
                            const std::vector<size_t>& lengths, float top_db) {
    int* flat = nullptr;
    size_t count = 7;
    SonareSilenceCommonReport report{};
    REQUIRE(sonare_split_silence_common(signals.data(), signals.size(), lengths.data(), top_db,
                                        2048, 512, &flat, &count, &report) == SONARE_OK);
    const size_t intervals = count / 2;
    if (flat != nullptr) sonare_free_ints(flat);
    return std::make_pair(intervals, report);
  };

  SECTION("a part that never stops: no threshold can open a gap") {
    const auto tone = sonare::test::generate_sine_samples(440.0f, kSampleRate, tenth * 10, 1.0f);
    const auto [intervals, report] = report_of({tone.data()}, {tone.size()}, 60.0f);
    REQUIRE(intervals == 1);
    REQUIRE(report.max_signal_intervals == 1);
    REQUIRE(report.min_signal_intervals == 1);
    // A steady tone's frames sit within a hair of each other, so the deepest dip
    // is nowhere near any usable threshold. That is what says "not the setting".
    REQUIRE(report.silence_ceiling_db < 6.0f);
  }

  SECTION("takes that each go quiet, but never together") {
    // The quiet halves sit on a floor rather than exact zeros, so the ceiling is a
    // finite depth rather than the +inf an exactly-zero frame reports.
    constexpr float kQuietFloor = 1e-6f;
    std::vector<float> early(tenth * 10, kQuietFloor);
    std::vector<float> late(tenth * 10, kQuietFloor);
    const auto tone = sonare::test::generate_sine_samples(440.0f, kSampleRate, tenth * 5, 1.0f);
    // Each take is silent for half its length and the halves do not overlap, so
    // the union covers everything while each take has silence of its own.
    std::copy(tone.begin(), tone.end(), early.begin());
    std::copy(tone.begin(), tone.end(), late.begin() + static_cast<long>(tenth * 5));
    const float top_db = 60.0f;
    const auto [intervals, report] =
        report_of({early.data(), late.data()}, {early.size(), late.size()}, top_db);
    REQUIRE(intervals == 1);
    // The ceiling at or above the threshold in use is what names this case: the
    // silence is there at this very setting, so a single interval means the takes
    // do not share it. The interval counts do NOT say so -- a take that sounds
    // once and stops counts 1, the same as a take with no silence at all, which
    // is why the ceiling and not the count carries the verdict.
    REQUIRE(report.silence_ceiling_db >= top_db);
    REQUIRE(report.min_signal_intervals == 1);
    REQUIRE(report.max_signal_intervals == 1);
  }

  SECTION("a shared dip the threshold was too loose to see, and the figure that fixes it") {
    // A dip 40 dB down in both takes, at the same place. At top_db 60 the frames
    // stay above the line and nothing is cut; the ceiling says 60 was too loose,
    // and a threshold under it splits the very same input.
    std::vector<float> take(tenth * 10, 0.0f);
    const auto loud = sonare::test::generate_sine_samples(440.0f, kSampleRate, tenth * 10, 1.0f);
    std::copy(loud.begin(), loud.end(), take.begin());
    const float quiet_gain = sonare::db_to_linear(-40.0f);
    for (size_t i = tenth * 4; i < tenth * 6; ++i) take[i] *= quiet_gain;
    const std::vector<float> other = take;

    const float loose_top_db = 60.0f;
    const auto [loose_intervals, loose] =
        report_of({take.data(), other.data()}, {take.size(), other.size()}, loose_top_db);
    REQUIRE(loose_intervals == 1);
    REQUIRE(loose.max_signal_intervals == 1);
    // Below the threshold in use, which is the signature of this case and what
    // separates it from the section above, where the ceiling sits at or over it.
    REQUIRE(loose.silence_ceiling_db < loose_top_db);
    REQUIRE(loose.silence_ceiling_db > 30.0f);

    // The figure is actionable, not merely different: a threshold below it cuts.
    const auto [tight_intervals, tight] = report_of(
        {take.data(), other.data()}, {take.size(), other.size()}, loose.silence_ceiling_db - 5.0f);
    REQUIRE(tight_intervals == 2);
    REQUIRE(tight.min_signal_intervals == 2);
  }

  SECTION("the plain entry point answers identically and takes no report") {
    std::vector<float> take(tenth * 10, 0.0f);
    const auto tone = sonare::test::generate_sine_samples(440.0f, kSampleRate, tenth * 3, 1.0f);
    std::copy(tone.begin(), tone.end(), take.begin());
    int* plain = nullptr;
    size_t plain_count = 0;
    const float* signal = take.data();
    const size_t length = take.size();
    REQUIRE(sonare_split_silence_common(&signal, 1, &length, 60.0f, 2048, 512, &plain, &plain_count,
                                        nullptr) == SONARE_OK);
    const std::vector<int> expected(plain, plain + plain_count);
    if (plain != nullptr) sonare_free_ints(plain);

    int* with_report = nullptr;
    size_t with_report_count = 0;
    SonareSilenceCommonReport report{};
    REQUIRE(sonare_split_silence_common(&signal, 1, &length, 60.0f, 2048, 512, &with_report,
                                        &with_report_count, &report) == SONARE_OK);
    const std::vector<int> got(with_report, with_report + with_report_count);
    if (with_report != nullptr) sonare_free_ints(with_report);
    REQUIRE(got == expected);
  }
}

TEST_CASE("sonare_fix_frames rejects an empty frame list", "[c_api][features][edge]") {
  const std::vector<int> frames{2, 4};
  int* out = nullptr;
  size_t count = 0;

  REQUIRE(sonare_fix_frames(frames.data(), frames.size(), 0, 5, 1, &out, &count) == SONARE_OK);
  REQUIRE(count == 4);
  REQUIRE(out != nullptr);
  REQUIRE(out[0] == 0);
  REQUIRE(out[3] == 5);
  sonare_free_ints(out);

  // Previously this padded an empty list into the single element {x_min}.
  out = nullptr;
  count = 7;
  REQUIRE(sonare_fix_frames(nullptr, 0, 0, -1, 1, &out, &count) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(std::string(sonare_last_error_message()).find("empty") != std::string::npos);
}

TEST_CASE("vector-output features define the output pair on a rejected call", "[c_api][features]") {
  const std::vector<float> signal(2048, 0.25f);
  alignas(float) static float poison_storage[1];
  float* const poison = poison_storage;

  float* out = poison;
  size_t count = 7;
  REQUIRE(sonare_spectral_flatness(nullptr, signal.size(), 22050, 512, 128, &out, &count) ==
          SONARE_ERROR_INVALID_PARAMETER);
  CHECK(out == nullptr);
  CHECK(count == 0);

  out = poison;
  count = 7;
  REQUIRE(sonare_spectral_flux(signal.data(), signal.size(), 22050, 512, 128, 0, &out, &count) ==
          SONARE_ERROR_INVALID_PARAMETER);
  CHECK(out == nullptr);
  CHECK(count == 0);

  out = poison;
  count = 7;
  REQUIRE(sonare_zero_crossing_rate(nullptr, signal.size(), 22050, 512, 128, &out, &count) ==
          SONARE_ERROR_INVALID_PARAMETER);
  CHECK(out == nullptr);
  CHECK(count == 0);

  int* ints = reinterpret_cast<int*>(poison);
  count = 7;
  REQUIRE(sonare_zero_crossings(nullptr, 4, 0.0f, 0, 1, 1, &ints, &count) ==
          SONARE_ERROR_INVALID_PARAMETER);
  CHECK(ints == nullptr);
  CHECK(count == 0);

  ints = reinterpret_cast<int*>(poison);
  count = 7;
  REQUIRE(sonare_onset_backtrack(nullptr, 2, nullptr, 0, &ints, &count) ==
          SONARE_ERROR_INVALID_PARAMETER);
  CHECK(ints == nullptr);
  CHECK(count == 0);
}

TEST_CASE("Mel and cyclic tempogram admit compound-invalid inputs in argument order",
          "[c_api][features][refusal]") {
  constexpr int kSampleRate = 22050;
  constexpr int kNFft = 512;
  constexpr int kHop = 128;
  constexpr int kMelBands = 16;
  constexpr int kFrames = 4;
  constexpr float kAboveNyquist = kSampleRate / 2 + 1;
  constexpr int kOddFft = 3;
  const std::array<float, kNFft> samples{};
  SonareMelSpectrogramOptions mel_options;
  sonare_mel_spectrogram_options_init(&mel_options);
  mel_options.fmax_hz = kAboveNyquist;
  SonareMelResult mel{};
  CHECK(sonare_mel_spectrogram(samples.data(), samples.size(), kSampleRate, kOddFft, kHop,
                               kMelBands, &mel_options, &mel) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) ==
        "options.fmax_hz must be finite and at most 11025");
  CHECK(mel.power == nullptr);
  sonare_free_mel_result(&mel);

  const std::array<float, kMelBands * kFrames> power{};
  float* out = nullptr;
  size_t length = 0;
  CHECK(sonare_mel_to_audio(power.data(), power.size(), kMelBands, kFrames, kSampleRate, kNFft,
                            kHop, 0.0f, kAboveNyquist, 0, nullptr, &out,
                            &length) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) == "fmax_hz must be finite and at most 11025");
  CHECK(out == nullptr);
  CHECK(length == 0);
  sonare_free_floats(out);

  const std::array<float, 2> envelope{0.0f, std::numeric_limits<float>::quiet_NaN()};
  int frames = 0;
  CHECK(sonare_cyclic_tempogram(envelope.data(), envelope.size(), kSampleRate, kHop, 0, -1.0f,
                                kMelBands, &out, &length,
                                &frames) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) ==
        "onset_envelope contains a non-finite sample at index 1");
  CHECK(out == nullptr);
  CHECK(length == 0);
  CHECK(frames == 0);
  sonare_free_floats(out);
}

#if defined(SONARE_WITH_MIXING)
TEST_CASE("a bad Mel edge is refused before allocating audio storage",
          "[c_api][features][refusal]") {
  constexpr int kSampleRate = sonare::constants::kDefaultSampleRate;
  constexpr int kFftSize = 512;
  constexpr int kHop = 128;
  constexpr int kMelBands = 16;
  const std::array<float, 4096> samples{};
  SonareMelSpectrogramOptions options;
  sonare_mel_spectrogram_options_init(&options);
  options.fmax_hz = kSampleRate / 2 + 1;
  SonareMelResult result{};
  SonareError error;
  {
    sonare::test::AllocationFailureGuard fail_audio_copy(sizeof(samples));
    error = sonare_mel_spectrogram(samples.data(), samples.size(), kSampleRate, kFftSize, kHop,
                                   kMelBands, &options, &result);
  }
  CHECK(error == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) ==
        "options.fmax_hz must be finite and at most 11025");
  CHECK(result.power == nullptr);
  sonare_free_mel_result(&result);
}
#endif

TEST_CASE("C MFCC routes refuse a nonfinite or negative lifter before publishing outputs",
          "[c_api][mfcc][refusal]") {
  constexpr int kRate = sonare::constants::kDefaultSampleRate;
  constexpr int kFft = 512;
  constexpr int kHop = 128;
  constexpr int kMelBands = 16;
  constexpr int kMfcc = 8;
  constexpr int kFrames = 4;
  const std::array<float, kFft> samples{};
  const std::array<float, kMfcc * kFrames> coefficients{};
  constexpr const char* kMessage = "options.lifter must be finite and at least 0";

  SonareMfccOptions forward;
  SonareMfccToMelOptions mel;
  SonareMfccToAudioOptions audio;
  sonare_mfcc_options_init(&forward);
  sonare_mfcc_to_mel_options_init(&mel);
  sonare_mfcc_to_audio_options_init(&audio);

  const float infinity = std::numeric_limits<float>::infinity();
  for (float lifter : {std::numeric_limits<float>::quiet_NaN(), infinity, -infinity, -1.0f}) {
    CAPTURE(lifter);
    forward.lifter = mel.lifter = audio.lifter = lifter;

    SonareMfccResult mfcc_result{};
    mfcc_result.n_mfcc = kMfcc;
    const SonareError forward_error = sonare_mfcc(samples.data(), samples.size(), kRate, kFft, kHop,
                                                  kMelBands, kMfcc, &forward, &mfcc_result);
    CHECK(forward_error == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(std::string(sonare_last_error_message()) == kMessage);
    CHECK(mfcc_result.coefficients == nullptr);
    CHECK(mfcc_result.n_mfcc == 0);
    sonare_free_mfcc_result(&mfcc_result);

    SonareInverseResult mel_result{};
    mel_result.rows = kMelBands;
    CHECK(sonare_mfcc_to_mel(coefficients.data(), coefficients.size(), kMfcc, kFrames, kMelBands,
                             &mel, &mel_result) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(std::string(sonare_last_error_message()) == kMessage);
    CHECK(mel_result.data == nullptr);
    CHECK(mel_result.rows == 0);
    sonare_free_inverse_result(&mel_result);

    float* out = non_null_floats();
    size_t length = kFrames;
    CHECK(sonare_mfcc_to_audio(coefficients.data(), coefficients.size(), kMfcc, kFrames, kMelBands,
                               kRate, kFft, kHop, 0.0f, 0.0f, 1, &audio, &out,
                               &length) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(std::string(sonare_last_error_message()) == kMessage);
    CHECK(out == nullptr);
    CHECK(length == 0);
    sonare_free_floats(out);
  }

  forward.lifter = std::numeric_limits<float>::quiet_NaN();
  forward.fmax_hz = kRate;
  SonareMfccResult rejected_forward{};
  REQUIRE(sonare_mfcc(samples.data(), samples.size(), kRate, kFft, kHop, kMelBands, kMfcc, &forward,
                      &rejected_forward) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) ==
        "options.fmax_hz must be finite and at most 11025");
  CHECK(rejected_forward.coefficients == nullptr);
  // A missing output still wins before the forward input domain.
  CHECK(sonare_mfcc(samples.data(), samples.size(), kRate, kFft, kHop, kMelBands, kMfcc, &forward,
                    nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) == "out must not be NULL");
  forward.fmax_hz = 0.0f;
  auto invalid_samples = samples;
  invalid_samples[1] = std::numeric_limits<float>::quiet_NaN();
  CHECK(sonare_mfcc(invalid_samples.data(), invalid_samples.size(), kRate, kFft, kHop, kMelBands,
                    kMfcc, &forward, &rejected_forward) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) == kMessage);
  CHECK(rejected_forward.coefficients == nullptr);

  mel.lifter = std::numeric_limits<float>::quiet_NaN();
  SonareInverseResult mel_result{};
  CHECK(sonare_mfcc_to_mel(coefficients.data(), coefficients.size() - 1, kMfcc, kFrames, kMelBands,
                           &mel, &mel_result) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) == "input_length must equal n_mfcc * n_frames");
  CHECK(mel_result.data == nullptr);

  CHECK(sonare_mfcc_to_mel(coefficients.data(), coefficients.size(), kMfcc, kFrames, kMelBands,
                           &mel, nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) == "out must not be NULL");

  forward.lifter = mel.lifter = audio.lifter = 0.0f;
  SonareMfccResult mfcc_result{};
  REQUIRE(sonare_mfcc(samples.data(), samples.size(), kRate, kFft, kHop, kMelBands, kMfcc, &forward,
                      &mfcc_result) == SONARE_OK);
  CHECK(mfcc_result.n_mfcc == kMfcc);
  sonare_free_mfcc_result(&mfcc_result);
  REQUIRE(sonare_mfcc_to_mel(coefficients.data(), coefficients.size(), kMfcc, kFrames, kMelBands,
                             &mel, &mel_result) == SONARE_OK);
  CHECK(mel_result.rows == kMelBands);
  sonare_free_inverse_result(&mel_result);
  float* out = nullptr;
  size_t length = 0;
  REQUIRE(sonare_mfcc_to_audio(coefficients.data(), coefficients.size(), kMfcc, kFrames, kMelBands,
                               kRate, kFft, kHop, 0.0f, 0.0f, 1, &audio, &out,
                               &length) == SONARE_OK);
  CHECK(length > 0);
  sonare_free_floats(out);
}

TEST_CASE("MFCC routes keep the smallest positive float lifter finite", "[c_api][mfcc]") {
  constexpr int kRate = sonare::constants::kDefaultSampleRate;
  constexpr int kFft = 512;
  constexpr int kHop = 128;
  constexpr int kMels = 16;
  constexpr int kMfcc = 8;
  constexpr int kFrames = 4;
  const std::array<float, kFft> samples{};
  const std::array<float, kMfcc * kFrames> coefficients{};
  const float lifter = std::numeric_limits<float>::denorm_min();

  SonareMfccOptions forward;
  sonare_mfcc_options_init(&forward);
  forward.lifter = lifter;
  SonareMfccResult mfcc{};
  REQUIRE(sonare_mfcc(samples.data(), samples.size(), kRate, kFft, kHop, kMels, kMfcc, &forward,
                      &mfcc) == SONARE_OK);
  CHECK(std::all_of(mfcc.coefficients, mfcc.coefficients + mfcc.n_mfcc * mfcc.n_frames,
                    [](float value) { return std::isfinite(value); }));
  sonare_free_mfcc_result(&mfcc);

  SonareMfccToMelOptions mel_options;
  sonare_mfcc_to_mel_options_init(&mel_options);
  mel_options.lifter = lifter;
  SonareInverseResult mel{};
  REQUIRE(sonare_mfcc_to_mel(coefficients.data(), coefficients.size(), kMfcc, kFrames, kMels,
                             &mel_options, &mel) == SONARE_OK);
  CHECK(std::all_of(mel.data, mel.data + mel.rows * mel.n_frames,
                    [](float value) { return std::isfinite(value); }));
  sonare_free_inverse_result(&mel);

  SonareMfccToAudioOptions audio_options;
  sonare_mfcc_to_audio_options_init(&audio_options);
  audio_options.lifter = lifter;
  float* out = nullptr;
  size_t length = 0;
  REQUIRE(sonare_mfcc_to_audio(coefficients.data(), coefficients.size(), kMfcc, kFrames, kMels,
                               kRate, kFft, kHop, 0.0f, 0.0f, 1, &audio_options, &out,
                               &length) == SONARE_OK);
  REQUIRE(length > 0);
  CHECK(std::all_of(out, out + length, [](float value) { return std::isfinite(value); }));
  sonare_free_floats(out);
}

#if defined(SONARE_WITH_MIXING)
TEST_CASE("C MFCC-to-Mel output stays empty on the final allocation failure",
          "[c_api][mfcc][allocation]") {
  constexpr int kMfcc = 8;
  constexpr int kFrames = 4;
  constexpr int kMels = 16;
  const std::array<float, kMfcc * kFrames> coefficients{};
  auto convert = [&](SonareInverseResult* out) {
    return sonare_mfcc_to_mel(coefficients.data(), coefficients.size(), kMfcc, kFrames, kMels,
                              nullptr, out);
  };
  auto count_allocations = [&] {
    SonareInverseResult out{};
    SonareError status;
    size_t allocations;
    {
      sonare::test::AllocationGuard guard;
      status = convert(&out);
      allocations = guard.count();
    }
    REQUIRE(status == SONARE_OK);
    REQUIRE(out.data != nullptr);
    sonare_free_inverse_result(&out);
    return allocations;
  };
  (void)count_allocations();
  const auto allocations = count_allocations();
  REQUIRE(allocations > 0);
  REQUIRE(count_allocations() == allocations);

  SonareInverseResult out{};
  out.data = non_null_floats();
  out.rows = 17;
  out.n_frames = 23;
  SonareError status;
  {
    sonare::test::AllocationFailureAtGuard fail_output_copy(allocations);
    status = convert(&out);
  }
  REQUIRE(status == SONARE_ERROR_OUT_OF_MEMORY);
  CHECK(out.data == nullptr);
  CHECK(out.rows == 0);
  CHECK(out.n_frames == 0);
}
#endif

TEST_CASE("freeing stream frames keeps the error record of the failed read", "[c_api][streaming]") {
  const auto expect_record_kept = [](const auto& free_frames) {
    const std::string message = sonare_last_error_message();
    const SonareError code = sonare_last_error_code();
    const size_t subjects = sonare_last_refusal_subject_count();
    REQUIRE(code == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(subjects == 1);
    const std::string subject = sonare_last_refusal_subject(0);
    const char* entry = sonare_last_refusal_entry();
    REQUIRE(entry != nullptr);
    const std::string entry_key = entry;
    free_frames();
    CHECK(sonare_last_error_message() == message);
    CHECK(sonare_last_error_code() == code);
    REQUIRE(sonare_last_refusal_subject_count() == subjects);
    CHECK(sonare_last_refusal_subject(0) == subject);
    REQUIRE(sonare_last_refusal_entry() != nullptr);
    CHECK(sonare_last_refusal_entry() == entry_key);
  };

  SonareStreamFrames floats{};
  REQUIRE(sonare_stream_analyzer_read_frames(nullptr, 1, &floats) ==
          SONARE_ERROR_INVALID_PARAMETER);
  expect_record_kept([&] { sonare_free_stream_frames(&floats); });

  SonareStreamFramesU8 u8{};
  REQUIRE(sonare_stream_analyzer_read_quantized_frames_u8(nullptr, nullptr, 1, &u8) ==
          SONARE_ERROR_INVALID_PARAMETER);
  expect_record_kept([&] { sonare_free_stream_frames_u8(&u8); });

  SonareStreamFramesI16 i16{};
  REQUIRE(sonare_stream_analyzer_read_quantized_frames_i16(nullptr, nullptr, 1, &i16) ==
          SONARE_ERROR_INVALID_PARAMETER);
  expect_record_kept([&] { sonare_free_stream_frames_i16(&i16); });
}
