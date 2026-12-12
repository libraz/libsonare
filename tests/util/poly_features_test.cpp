/// @file poly_features_test.cpp
/// @brief Unit tests for spectral polynomial features.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_predicate.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include "core/audio.h"
#include "core/spectrum.h"
#include "feature/spectral.h"
#include "util/constants.h"
#include "util/exception.h"

using namespace sonare;
using namespace sonare::constants;
using Catch::Matchers::WithinAbs;

namespace {

Audio make_tone(float freq, int sr, float duration) {
  const size_t n = static_cast<size_t>(duration * sr);
  std::vector<float> y(n);
  for (size_t i = 0; i < n; ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(sr);
    y[i] = static_cast<float>(
        std::sin(static_cast<double>(constants::kTwoPi) * static_cast<double>(freq) * t));
  }
  return Audio::from_vector(std::move(y), sr);
}

}  // namespace

TEST_CASE("poly_features returns expected shape", "[poly_features][unit]") {
  Audio audio = make_tone(440.0f, 22050, 0.5f);
  StftConfig cfg;
  cfg.n_fft = 2048;
  cfg.hop_length = 512;
  Spectrogram spec = Spectrogram::compute(audio, cfg);

  const int order = 1;
  auto coeffs = poly_features(spec, audio.sample_rate(), order);
  REQUIRE(coeffs.size() == static_cast<size_t>((order + 1) * spec.n_frames()));
}

TEST_CASE("poly_features higher order returns more coefficients", "[poly_features][unit]") {
  Audio audio = make_tone(440.0f, 22050, 0.5f);
  StftConfig cfg;
  cfg.n_fft = 1024;
  cfg.hop_length = 256;
  Spectrogram spec = Spectrogram::compute(audio, cfg);

  auto c0 = poly_features(spec, audio.sample_rate(), 0);
  auto c1 = poly_features(spec, audio.sample_rate(), 1);
  auto c2 = poly_features(spec, audio.sample_rate(), 2);
  REQUIRE(c0.size() == static_cast<size_t>(spec.n_frames()));
  REQUIRE(c1.size() == static_cast<size_t>(2 * spec.n_frames()));
  REQUIRE(c2.size() == static_cast<size_t>(3 * spec.n_frames()));
}

TEST_CASE("poly_features raw-pointer overload matches", "[poly_features][unit]") {
  Audio audio = make_tone(440.0f, 22050, 0.5f);
  StftConfig cfg;
  cfg.n_fft = 1024;
  cfg.hop_length = 256;
  Spectrogram spec = Spectrogram::compute(audio, cfg);

  auto c_obj = poly_features(spec, audio.sample_rate(), 1);
  auto c_raw = poly_features(spec.magnitude().data(), spec.n_bins(), spec.n_frames(),
                             audio.sample_rate(), spec.n_fft(), 1);
  REQUIRE(c_obj.size() == c_raw.size());
  for (size_t i = 0; i < c_obj.size(); ++i) {
    REQUIRE_THAT(c_obj[i], WithinAbs(c_raw[i], 1e-5f));
  }
}

TEST_CASE("poly_features fits a minimum-norm solution when order exceeds the bins",
          "[poly_features][unit]") {
  // n_fft = 8 gives 5 bins, so a degree-4 fit is determined and a degree-5 fit is not.
  const int n_bins = 5;
  const int n_frames = 3;
  std::vector<float> magnitude(static_cast<size_t>(n_bins * n_frames));
  for (size_t i = 0; i < magnitude.size(); ++i) magnitude[i] = 0.5f + 0.1f * static_cast<float>(i);
  const auto fit = poly_features(magnitude.data(), n_bins, n_frames, 22050, 8, n_bins - 1);
  REQUIRE(fit.size() == static_cast<size_t>(n_bins * n_frames));
  for (float v : fit) CHECK(std::isfinite(v));
  for (int order : {n_bins, n_bins + 3}) {
    CAPTURE(order);
    const auto under = poly_features(magnitude.data(), n_bins, n_frames, 22050, 8, order);
    REQUIRE(under.size() == static_cast<size_t>((order + 1) * n_frames));
    for (float v : under) CHECK(std::isfinite(v));
  }
  CHECK_THROWS_MATCHES(
      poly_features(magnitude.data(), n_bins, n_frames, 22050, 8, std::numeric_limits<int>::max()),
      SonareException,
      Catch::Matchers::Predicate<SonareException>([](const SonareException& error) {
        return error.code() == ErrorCode::InvalidParameter &&
               std::string(error.what()).find("order") != std::string::npos;
      }));

  Audio audio = make_tone(440.0f, 22050, 0.05f);
  StftConfig cfg;
  cfg.n_fft = 16;
  cfg.hop_length = 8;
  Spectrogram spec = Spectrogram::compute(audio, cfg);
  CHECK(poly_features(spec, audio.sample_rate(), 8).size() ==
        static_cast<size_t>(9 * spec.n_frames()));
  CHECK(poly_features(spec, audio.sample_rate(), 9).size() ==
        static_cast<size_t>(10 * spec.n_frames()));
}
