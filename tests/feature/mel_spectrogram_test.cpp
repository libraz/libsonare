/// @file mel_spectrogram_test.cpp
/// @brief Tests for MelSpectrogram class.

#include "feature/mel_spectrogram.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <chrono>
#include <cmath>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include "feature/inverse.h"
#include "util/constants.h"
#include "util/exception.h"

using namespace sonare;
using namespace sonare::constants;
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;

namespace {

/// @brief Creates a simple test signal (440 Hz sine wave).
Audio create_test_audio(int sr = 22050, float duration = 0.5f) {
  int n_samples = static_cast<int>(sr * duration);
  std::vector<float> samples(n_samples);

  float freq = 440.0f;
  for (int i = 0; i < n_samples; ++i) {
    float t = static_cast<float>(i) / static_cast<float>(sr);
    samples[i] = std::sin(2.0f * sonare::constants::kPiD * freq * t);
  }

  return Audio::from_vector(std::move(samples), sr);
}

/// @brief The edge-clamped delta regression summed term by term over every offset.
std::vector<float> direct_clamped_delta(const std::vector<float>& row, int width) {
  const int n_frames = static_cast<int>(row.size());
  const int half_width = width / 2;
  float denom = 0.0f;
  for (int i = 1; i <= half_width; ++i) denom += static_cast<float>(i) * static_cast<float>(i);
  denom *= 2.0f;
  std::vector<float> out(row.size());
  for (int t = 0; t < n_frames; ++t) {
    float sum = 0.0f;
    for (int i = 1; i <= half_width; ++i) {
      sum += static_cast<float>(i) * (row[std::min(t + i, n_frames - 1)] - row[std::max(t - i, 0)]);
    }
    out[static_cast<size_t>(t)] = sum / denom;
  }
  return out;
}

}  // namespace

TEST_CASE("MelSpectrogram compute basic", "[mel_spectrogram]") {
  Audio audio = create_test_audio();

  MelConfig config;
  config.n_mels = 40;
  config.n_fft = 1024;
  config.hop_length = 256;

  MelSpectrogram mel = MelSpectrogram::compute(audio, config);

  REQUIRE(!mel.empty());
  REQUIRE(mel.n_mels() == 40);
  REQUIRE(mel.n_frames() > 0);
  REQUIRE(mel.sample_rate() == 22050);
  REQUIRE(mel.hop_length() == 256);
}

TEST_CASE("MelSpectrogram entry points name their required inputs",
          "[mel_spectrogram][validation]") {
  CHECK_THROWS_WITH(MelSpectrogram::compute(Audio(), MelConfig()), "audio must not be empty");
  CHECK_THROWS_WITH(MelSpectrogram::from_spectrogram(Spectrogram(), 22050, MelFilterConfig()),
                    "spec must not be empty");

  const Audio audio = create_test_audio();
  const Spectrogram spec = Spectrogram::compute(audio, StftConfig());
  CHECK_THROWS_WITH(MelSpectrogram::from_spectrogram(spec, 0, MelFilterConfig()),
                    Catch::Matchers::ContainsSubstring("sample_rate must be an integer"));
}

TEST_CASE("Mel filterbank entry points validate both resolved bounds", "[domain-signal]") {
  const auto require_refusal = [](auto&& operation, const std::string& message) {
    try {
      operation();
      FAIL_CHECK("invalid Mel bounds were accepted");
    } catch (const SonareException& error) {
      CHECK(error.code() == ErrorCode::InvalidParameter);
      CHECK(error.what() == message);
    }
  };

  MelFilterConfig config;
  config.n_mels = 8;
  constexpr const char* invalid_rate = "sample_rate must be an integer in [1, 2147483647]";
  require_refusal([&] { (void)create_mel_filterbank(0, 1024, config); }, invalid_rate);
  require_refusal([&] { (void)get_mel_filterbank_cached(0, 1024, config); }, invalid_rate);
  config.fmin = -1.0f;
  require_refusal([&] { (void)create_mel_filterbank(22050, 1024, config); },
                  "fmin must be finite and at least 0");
  require_refusal([&] { (void)get_mel_filterbank_cached(22050, 1024, config); },
                  "fmin must be finite and at least 0");

  MelConfig mel_config;
  mel_config.n_fft = 128;
  mel_config.hop_length = 32;
  mel_config.n_mels = 8;
  mel_config.fmin = config.fmin;
  const Audio audio = create_test_audio();
  const Spectrogram spec = Spectrogram::compute(audio, StftConfig());
  const std::vector<float> mel(8 * 4, 1.0f);
  const std::vector<float> mfcc(4 * 4, 0.0f);
  require_refusal([&] { (void)MelSpectrogram::compute(audio, mel_config); },
                  "fmin must be finite and at least 0");
  require_refusal([&] { (void)mel_to_audio(mel.data(), 8, 4, mel_config, 1, 22050); },
                  "fmin must be finite and at least 0");
  require_refusal([&] { (void)mfcc_to_audio(mfcc.data(), 4, 4, mel_config, 1, 22050); },
                  "fmin must be finite and at least 0");

  config.fmin = 0.0f;
  for (const float invalid_fmax :
       {-1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity()}) {
    config.fmax = invalid_fmax;
    require_refusal([&] { (void)create_mel_filterbank(22050, 1024, config); },
                    "fmax must be finite and at least 0");
    require_refusal([&] { (void)get_mel_filterbank_cached(22050, 1024, config); },
                    "fmax must be finite and at least 0");
    require_refusal([&] { (void)MelSpectrogram::from_spectrogram(spec, 22050, config); },
                    "fmax must be finite and at least 0");
  }

  config.fmax = 0.0f;
  const auto default_range = create_mel_filterbank(22050, 1024, config);
  MelFilterConfig nyquist_config = config;
  nyquist_config.fmax = 11025.0f;
  CHECK(get_mel_filterbank_cached(22050, 1024, config) ==
        get_mel_filterbank_cached(22050, 1024, nyquist_config));
  CHECK(MelSpectrogram::from_spectrogram(spec, 22050, config).n_mels() == 8);

  config.fmin = 11025.0f;
  require_refusal([&] { (void)create_mel_filterbank(22050, 1024, config); },
                  "fmax must be greater than fmin");
  require_refusal([&] { (void)get_mel_filterbank_cached(22050, 1024, config); },
                  "fmax must be greater than fmin");

  config.fmin = 0.0f;
  config.fmax = 22050.0f;
  const std::string over_nyquist = "fmax must be finite and at most 11025";
  require_refusal([&] { (void)create_mel_filterbank(22050, 1024, config); }, over_nyquist);
  require_refusal([&] { (void)get_mel_filterbank_cached(22050, 1024, config); }, over_nyquist);
  require_refusal([&] { (void)MelSpectrogram::from_spectrogram(spec, 22050, config); },
                  over_nyquist);
  mel_config.fmin = 0.0f;
  mel_config.fmax = config.fmax;
  require_refusal([&] { (void)MelSpectrogram::compute(audio, mel_config); }, over_nyquist);
  require_refusal([&] { (void)mel_to_audio(mel.data(), 8, 4, mel_config, 1, 22050); },
                  over_nyquist);
  require_refusal([&] { (void)mfcc_to_audio(mfcc.data(), 4, 4, mel_config, 1, 22050); },
                  over_nyquist);
  CHECK(default_range == *get_mel_filterbank_cached(22050, 1024, nyquist_config));
}

TEST_CASE("MelSpectrogram from_spectrogram", "[mel_spectrogram]") {
  Audio audio = create_test_audio();

  StftConfig stft_config;
  stft_config.n_fft = 1024;
  stft_config.hop_length = 256;

  Spectrogram spec = Spectrogram::compute(audio, stft_config);

  MelFilterConfig mel_config;
  mel_config.n_mels = 64;

  MelSpectrogram mel = MelSpectrogram::from_spectrogram(spec, audio.sample_rate(), mel_config);

  REQUIRE(!mel.empty());
  REQUIRE(mel.n_mels() == 64);
  REQUIRE(mel.n_frames() == spec.n_frames());
}

TEST_CASE("MelSpectrogram power matrix view", "[mel_spectrogram]") {
  Audio audio = create_test_audio();

  MelConfig config;
  config.n_mels = 40;
  config.n_fft = 1024;
  config.hop_length = 256;

  MelSpectrogram mel = MelSpectrogram::compute(audio, config);

  MatrixView<float> power = mel.power();
  REQUIRE(power.rows() == 40);
  REQUIRE(static_cast<int>(power.cols()) == mel.n_frames());

  // Check that values are non-negative
  for (size_t m = 0; m < power.rows(); ++m) {
    for (size_t t = 0; t < power.cols(); ++t) {
      REQUIRE(power.at(static_cast<int>(m), static_cast<int>(t)) >= 0.0f);
    }
  }
}

TEST_CASE("MelSpectrogram to_db", "[mel_spectrogram]") {
  Audio audio = create_test_audio();

  MelConfig config;
  config.n_mels = 40;
  config.n_fft = 1024;
  config.hop_length = 256;

  MelSpectrogram mel = MelSpectrogram::compute(audio, config);

  std::vector<float> db = mel.to_db();

  REQUIRE(db.size() == static_cast<size_t>(mel.n_mels() * mel.n_frames()));

  // dB values should be finite
  for (float val : db) {
    REQUIRE(std::isfinite(val));
  }
}

TEST_CASE("MelSpectrogram mfcc basic", "[mel_spectrogram]") {
  Audio audio = create_test_audio();

  MelConfig config;
  config.n_mels = 40;
  config.n_fft = 1024;
  config.hop_length = 256;

  MelSpectrogram mel = MelSpectrogram::compute(audio, config);

  int n_mfcc = 13;
  std::vector<float> mfcc = mel.mfcc(n_mfcc);

  REQUIRE(mfcc.size() == static_cast<size_t>(n_mfcc * mel.n_frames()));

  // MFCC values should be finite
  for (float val : mfcc) {
    REQUIRE(std::isfinite(val));
  }
}

TEST_CASE("MelSpectrogram mfcc with liftering", "[mel_spectrogram]") {
  Audio audio = create_test_audio();

  MelConfig config;
  config.n_mels = 40;
  config.n_fft = 1024;
  config.hop_length = 256;

  MelSpectrogram mel = MelSpectrogram::compute(audio, config);

  const int n_mfcc = 13;
  const float lifter = 22.0f;
  std::vector<float> mfcc_no_lift = mel.mfcc(n_mfcc, 0.0f);
  std::vector<float> mfcc_lift = mel.mfcc(n_mfcc, lifter);

  // Liftering should change values
  bool different = false;
  for (size_t i = 0; i < mfcc_no_lift.size(); ++i) {
    if (std::abs(mfcc_no_lift[i] - mfcc_lift[i]) > 1e-6f) {
      different = true;
      break;
    }
  }
  REQUIRE(different);

  // Verify the lifter formula matches librosa: 1 + (L/2) * sin(pi * (k+1) / L)
  // The DC coefficient (k=0) must receive a nonzero lift (regression test for
  // an off-by-one bug where the lift factor was computed with k instead of k+1).
  const int n_frames = mel.n_frames();
  for (int k = 0; k < n_mfcc; ++k) {
    const float expected_lift =
        1.0f +
        (lifter / 2.0f) * std::sin(sonare::constants::kPi * static_cast<float>(k + 1) / lifter);
    for (int t = 0; t < n_frames; ++t) {
      const float base = mfcc_no_lift[k * n_frames + t];
      const float expected = base * expected_lift;
      // Use absolute tolerance scaled by magnitude so zero values don't break WithinRel.
      const float tol = std::max(1e-4f, std::abs(expected) * 1e-5f);
      REQUIRE_THAT(mfcc_lift[k * n_frames + t], WithinAbs(expected, tol));
    }
  }
}

TEST_CASE("mfcc_to_mel refuses a lifter whose window reaches zero", "[mel_spectrogram][inverse]") {
  const int n_frames = 3;
  const std::vector<float> mfcc(static_cast<size_t>(4) * n_frames, 1.0f);
  // lifter 2: the window 1 + sin(pi * (k + 1) / 2) is zero at k = 2.
  CHECK_THROWS_AS(mfcc_to_mel(mfcc.data(), 4, n_frames, 8, 2.0f), SonareException);
  CHECK_THROWS_AS(mfcc_to_mel(mfcc.data(), 4, n_frames, 8, std::nanf("")), SonareException);
  // Below the zero the window is invertible and the result is finite.
  const std::vector<float> mel = mfcc_to_mel(mfcc.data(), 2, n_frames, 8, 2.0f);
  REQUIRE(mel.size() == static_cast<size_t>(8) * n_frames);
  for (const float v : mel) REQUIRE(std::isfinite(v));
}

TEST_CASE("mfcc_to_mel inverts MFCC liftering when the lifter is passed back",
          "[mel_spectrogram][inverse]") {
  Audio audio = create_test_audio();

  MelConfig config;
  config.n_mels = 40;
  config.n_fft = 1024;
  config.hop_length = 256;

  MelSpectrogram mel = MelSpectrogram::compute(audio, config);

  const int n_mfcc = 13;
  const float lifter = 22.0f;
  const int n_frames = mel.n_frames();

  std::vector<float> mfcc_no_lift = mel.mfcc(n_mfcc, 0.0f);
  std::vector<float> mfcc_lift = mel.mfcc(n_mfcc, lifter);

  // Dividing the lift window back out must recover the unliftered inversion
  // exactly, so the liftered MFCC round-trips to the same mel power.
  std::vector<float> mel_from_lift =
      mfcc_to_mel(mfcc_lift.data(), n_mfcc, n_frames, config.n_mels, lifter);
  std::vector<float> mel_from_no_lift =
      mfcc_to_mel(mfcc_no_lift.data(), n_mfcc, n_frames, config.n_mels, 0.0f);

  REQUIRE(mel_from_lift.size() == mel_from_no_lift.size());
  for (size_t i = 0; i < mel_from_lift.size(); ++i) {
    const float tol = std::max(1e-4f, std::abs(mel_from_no_lift[i]) * 1e-4f);
    REQUIRE_THAT(mel_from_lift[i], WithinAbs(mel_from_no_lift[i], tol));
  }

  // If the lifter is NOT passed back, the liftered MFCC inverts incorrectly,
  // diverging from the unliftered reference. This confirms the lifter argument
  // is actually doing something.
  std::vector<float> mel_lift_unrecovered =
      mfcc_to_mel(mfcc_lift.data(), n_mfcc, n_frames, config.n_mels, 0.0f);
  bool diverges = false;
  for (size_t i = 0; i < mel_lift_unrecovered.size(); ++i) {
    if (std::abs(mel_lift_unrecovered[i] - mel_from_no_lift[i]) >
        std::max(1e-3f, std::abs(mel_from_no_lift[i]) * 1e-2f)) {
      diverges = true;
      break;
    }
  }
  REQUIRE(diverges);
}

TEST_CASE("MelSpectrogram delta", "[mel_spectrogram]") {
  Audio audio = create_test_audio();

  MelConfig config;
  config.n_mels = 40;
  config.n_fft = 1024;
  config.hop_length = 256;

  MelSpectrogram mel = MelSpectrogram::compute(audio, config);

  std::vector<float> mfcc = mel.mfcc(13);
  std::vector<float> delta = MelSpectrogram::delta(mfcc.data(), 13, mel.n_frames(), 9);

  REQUIRE(delta.size() == mfcc.size());

  // Delta values should be finite
  for (float val : delta) {
    REQUIRE(std::isfinite(val));
  }
}

TEST_CASE("MelSpectrogram delta matches Savitzky-Golay mode=interp on edges", "[mel_spectrogram]") {
  // For a perfectly linear feature y[t] = a + b*t, the first-order Savitzky-Golay
  // derivative (librosa's delta with mode='interp') is exactly the slope b at
  // EVERY frame, including the first/last width/2 frames. Edge-clamped regression
  // would under-estimate the boundary frames; mode='interp' fits the boundary
  // window and recovers the true slope.
  const int n_frames = 20;
  const int width = 9;
  const float a = 3.0f;
  const float b = 0.7f;
  std::vector<float> feature(n_frames);
  for (int t = 0; t < n_frames; ++t) {
    feature[t] = a + b * static_cast<float>(t);
  }

  std::vector<float> d = MelSpectrogram::delta(feature.data(), 1, n_frames, width);
  REQUIRE(d.size() == feature.size());
  for (int t = 0; t < n_frames; ++t) {
    CAPTURE(t, d[t]);
    REQUIRE_THAT(d[t], WithinAbs(b, 1e-4f));
  }
}

TEST_CASE("MelSpectrogram duration", "[mel_spectrogram]") {
  int sr = 22050;
  float expected_duration = 0.5f;
  Audio audio = create_test_audio(sr, expected_duration);

  MelConfig config;
  config.n_fft = 1024;
  config.hop_length = 256;

  MelSpectrogram mel = MelSpectrogram::compute(audio, config);

  // Duration should be approximately equal to audio duration
  REQUIRE_THAT(mel.duration(), WithinRel(expected_duration, 0.1f));
}

TEST_CASE("MelSpectrogram at accessor", "[mel_spectrogram]") {
  Audio audio = create_test_audio();

  MelConfig config;
  config.n_mels = 40;

  MelSpectrogram mel = MelSpectrogram::compute(audio, config);

  // at() should match power view
  MatrixView<float> power = mel.power();
  for (int m = 0; m < std::min(5, mel.n_mels()); ++m) {
    for (int t = 0; t < std::min(5, mel.n_frames()); ++t) {
      REQUIRE_THAT(mel.at(m, t), WithinAbs(power.at(m, t), 1e-10f));
    }
  }
  CHECK_THROWS_WITH(mel.at(-1, 0), Catch::Matchers::ContainsSubstring("mel must be an integer"));
  CHECK_THROWS_WITH(mel.at(0, mel.n_frames()),
                    Catch::Matchers::ContainsSubstring("frame must be an integer"));
}

TEST_CASE("MelConfig binds its converted fields by name", "[mel][config]") {
  // Both conversions used to be positional initializers, and StftConfig opens with three
  // consecutive ints: reordering two of them rebound the conversion to different fields with
  // no diagnostic and no failing test, moving the framing of every mel analysis. The
  // assertions below are compile-time, so such a reorder now fails the build here.
  constexpr MelConfig mel = [] {
    MelConfig config;
    config.n_mels = 40;
    config.fmin = 50.0f;
    config.fmax = 7000.0f;
    config.htk = true;
    config.norm = MelNorm::None;
    config.n_fft = 512;
    config.hop_length = 128;
    config.win_length = 256;
    config.window = WindowType::Hamming;
    config.center = false;
    return config;
  }();

  constexpr StftConfig stft = mel.to_stft_config();
  static_assert(stft.n_fft == 512, "n_fft must come from MelConfig::n_fft");
  static_assert(stft.hop_length == 128, "hop_length must come from MelConfig::hop_length");
  static_assert(stft.win_length == 256, "win_length must come from MelConfig::win_length");
  static_assert(stft.window == WindowType::Hamming, "window must come from MelConfig::window");
  static_assert(!stft.center, "center must come from MelConfig::center");
  static_assert(stft.pad_mode == PadMode::Constant, "the mel path pads with zeros");

  constexpr MelFilterConfig bank = mel.to_mel_filter_config();
  static_assert(bank.n_mels == 40, "n_mels must come from MelConfig::n_mels");
  static_assert(bank.fmin == 50.0f, "fmin and fmax are adjacent floats and must not exchange");
  static_assert(bank.fmax == 7000.0f, "fmin and fmax are adjacent floats and must not exchange");
  static_assert(bank.htk, "htk must come from MelConfig::htk");
  static_assert(bank.norm == MelNorm::None, "norm must come from MelConfig::norm");

  // The same bindings off a value the compiler has not folded, so the case also asserts at
  // runtime rather than reporting as a test with no assertions.
  MelConfig runtime = mel;
  runtime.n_fft = 1024;
  runtime.hop_length = 64;
  const StftConfig runtime_stft = runtime.to_stft_config();
  REQUIRE(runtime_stft.n_fft == runtime.n_fft);
  REQUIRE(runtime_stft.hop_length == runtime.hop_length);
  REQUIRE(runtime_stft.win_length == runtime.win_length);
  REQUIRE(runtime_stft.window == runtime.window);
  REQUIRE(runtime_stft.center == runtime.center);
  REQUIRE(runtime_stft.pad_mode == PadMode::Constant);
}

TEST_CASE("mfcc and delta refuse a member by its name", "[mel_spectrogram]") {
  MelConfig config;
  config.n_mels = 40;
  const Audio audio = Audio::from_vector(std::vector<float>(22050, 0.1f), 22050);
  const MelSpectrogram mel = MelSpectrogram::compute(audio, config);
  CHECK_THROWS_WITH(mel.mfcc(0), "n_mfcc must be an integer in [1, 2147483647]");
  CHECK_THROWS_WITH(mel.mfcc(41), "n_mfcc must be at most n_mels");

  const std::vector<float> features(4 * 8, 1.0f);
  const char* expected = "width must be an odd integer in [3, 2147483647]";
  CHECK_THROWS_WITH(MelSpectrogram::delta(features.data(), 4, 8, 1), expected);
  CHECK_THROWS_WITH(MelSpectrogram::delta(features.data(), 4, 8, 4), expected);
  CHECK_THROWS_WITH(MelSpectrogram::delta(nullptr, 4, 8, 3), "features must not be NULL");
  CHECK_THROWS_WITH(MelSpectrogram::delta(features.data(), 0, 8, 3),
                    "n_features must be an integer in [1, 2147483647]");
  CHECK_THROWS_WITH(MelSpectrogram::delta(features.data(), 4, 0, 3),
                    "n_frames must be an integer in [1, 2147483647]");
}

TEST_CASE("MelSpectrogram delta with a width past the signal clamps every offset to the edges",
          "[mel_spectrogram]") {
  std::mt19937 rng(17);
  std::uniform_real_distribution<float> value(-4.0f, 4.0f);
  for (int n_frames : {1, 2, 5, 12}) {
    std::vector<float> row(static_cast<size_t>(n_frames));
    for (float& v : row) v = value(rng);
    for (int width = n_frames + 1 + (n_frames % 2); width <= 6 * n_frames + 7; width += 2) {
      CAPTURE(n_frames, width);
      if (width < 3) continue;
      const auto got = MelSpectrogram::delta(row.data(), 1, n_frames, width);
      const auto expected = direct_clamped_delta(row, width);
      for (int t = 0; t < n_frames; ++t) {
        CAPTURE(t);
        if (width <= 2 * n_frames - 1) {
          // No offset reaches past both edges, so the regression is summed term by term.
          CHECK(got[static_cast<size_t>(t)] == expected[static_cast<size_t>(t)]);
        } else {
          CHECK_THAT(got[static_cast<size_t>(t)],
                     WithinAbs(expected[static_cast<size_t>(t)], 1e-5));
        }
      }
    }
  }
}

TEST_CASE("MelSpectrogram delta work does not grow with the width", "[mel_spectrogram]") {
  std::vector<float> row(100);
  for (size_t t = 0; t < row.size(); ++t) row[t] = static_cast<float>(t % 7) - 3.0f;
  const auto start = std::chrono::steady_clock::now();
  const auto d = MelSpectrogram::delta(row.data(), 1, 100, std::numeric_limits<int>::max());
  const double seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  CHECK(seconds < 5.0);
  REQUIRE(d.size() == row.size());
  for (float v : d) CHECK(std::isfinite(v));
}
