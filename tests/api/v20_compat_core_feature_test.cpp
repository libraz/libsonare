/// @file v20_compat_core_feature_test.cpp
/// @brief Earlier feature and audio-IO behaviours that stay supported.

#include <sonare/sonare_c.h>

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "support/audio_fixtures.h"

namespace {

constexpr int kSampleRate = 22050;

}  // namespace

TEST_CASE("The segment matrices bound their element count at the int range",
          "[v20_compat][c_api][segment]") {
  const int cols = 50000;
  std::vector<float> features(static_cast<size_t>(cols), 1.0f);
  SonareSegmentMatrix out{};
  REQUIRE(sonare_segment_cross_similarity(features.data(), 1, cols, features.data(), 1, cols, 0,
                                          "cosine", "affinity",
                                          &out) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()).find("2147483647") != std::string::npos);
}

TEST_CASE("segment path enhance takes a window longer than the matrix",
          "[v20_compat][c_api][segment]") {
  const int n = 4;
  std::vector<float> recurrence(static_cast<size_t>(n) * n, 0.0f);
  for (int i = 0; i < n; ++i) recurrence[static_cast<size_t>(i) * n + i] = 1.0f;
  SonareSegmentMatrix out{};
  REQUIRE(sonare_segment_path_enhance(recurrence.data(), n, 100, 2, 0, 3, &out) == SONARE_OK);
  CHECK(out.rows == n);
  CHECK(out.cols == n);
  for (int i = 0; i < n * n; ++i) CHECK(std::isfinite(out.values[i]));
  sonare_free_segment_matrix(&out);
}

TEST_CASE("poly_features fits an order beyond the bin count", "[v20_compat][c_api][features]") {
  auto samples = sonare::test::generate_sine_samples(440.0f, kSampleRate, kSampleRate, 1.0f);
  const int n_fft = 16;
  const int order = 12;
  float* out = nullptr;
  size_t length = 0;
  int rows = 0;
  int cols = 0;
  REQUIRE(sonare_poly_features(samples.data(), samples.size(), kSampleRate, n_fft, 8, order, &out,
                               &length, &rows, &cols) == SONARE_OK);
  CHECK(rows == order + 1);
  REQUIRE(cols > 0);
  for (size_t i = 0; i < length; ++i) CHECK(std::isfinite(out[i]));
  sonare_free_floats(out);
}

TEST_CASE("An empty tag buffer is an invalid format", "[v20_compat][c_api][audio_tags]") {
  const uint8_t byte = 0;
  SonareAudioTags tags{};
  CHECK(sonare_read_audio_tags(&byte, 0, &tags) == SONARE_ERROR_INVALID_FORMAT);
}

#if !defined(SONARE_WITH_FFMPEG) && !defined(__EMSCRIPTEN__)
TEST_CASE("The channel count of a format without a decoder is an invalid format",
          "[v20_compat][c_api][audio_io]") {
  const auto path = std::filesystem::temp_directory_path() / "sonare_v20_compat_channels.flac";
  {
    std::ofstream file(path, std::ios::binary);
    const char bytes[16] = {'f', 'L', 'a', 'C'};
    file.write(bytes, sizeof(bytes));
  }
  int channels = 7;
  CHECK(sonare_audio_file_num_channels(path.string().c_str(), &channels) ==
        SONARE_ERROR_INVALID_FORMAT);
  CHECK(channels == 0);
  std::remove(path.string().c_str());
}
#endif

// v2.0.0 hands these counts to the encoder; an Opus encoder that cannot map one fails there.
TEST_CASE("Opus and m4a take three, four, five and seven channels to the encoder",
          "[v20_compat][c_api][codec]") {
  const char* formats[] = {"opus", "m4a"};
  const int counts[] = {3, 4, 5, 7};
  for (const char* format : formats) {
    for (const int channels : counts) {
      CAPTURE(format, channels);
      const size_t frames = 4800;
      std::vector<float> planar(frames * static_cast<size_t>(channels), 0.1f);
      SonareEncodeOptions options;
      sonare_encode_options_init(&options);
      options.format = format;
      uint8_t* encoded = nullptr;
      size_t encoded_size = 0;
      const SonareError rc = sonare_encode_audio(planar.data(), frames, channels, 48000, &options,
                                                 &encoded, &encoded_size);
      if (rc == SONARE_ERROR_NOT_SUPPORTED) continue;
      if (std::string(format) == "opus" && rc == SONARE_ERROR_ENCODE_FAILED) continue;
      REQUIRE(rc == SONARE_OK);
      CHECK(encoded_size > 0);
      sonare_free_bytes(encoded);
    }
  }
}
