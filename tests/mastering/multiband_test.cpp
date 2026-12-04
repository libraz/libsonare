#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cmath>
#include <complex>
#include <cstddef>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "mastering/multiband/crossover.h"
#include "mastering/multiband/multiband_compressor.h"
#include "mastering/multiband/multiband_dynamic_eq.h"
#include "mastering/multiband/multiband_expander.h"
#include "mastering/multiband/multiband_imager.h"
#include "mastering/multiband/multiband_limiter.h"
#include "mastering/multiband/multiband_saturation.h"
#include "mastering/saturation/multiband_exciter.h"
#include "support/alloc_guard.h"
#include "support/audio_fixtures.h"
#include "util/constants.h"

using namespace sonare::mastering::multiband;

using sonare::constants::kPi;
using sonare::constants::kTwoPiD;
using sonare::test::AllocationGuard;

namespace {
using sonare::test::process;
using sonare::test::process_stereo;
using sonare::test::rms_tail;

std::vector<float> sine(float frequency_hz, int sample_rate, int samples, float amplitude = 0.25f) {
  std::vector<float> out(static_cast<size_t>(samples));
  for (int i = 0; i < samples; ++i) {
    out[static_cast<size_t>(i)] =
        amplitude * static_cast<float>(std::sin(kTwoPiD * frequency_hz * i / sample_rate));
  }
  return out;
}

std::vector<float> four_tone_signal(int sample_rate, int samples) {
  auto signal = sine(60.0f, sample_rate, samples, 0.12f);
  auto low_mid = sine(400.0f, sample_rate, samples, 0.10f);
  auto high_mid = sine(2500.0f, sample_rate, samples, 0.08f);
  auto high = sine(12000.0f, sample_rate, samples, 0.06f);
  for (size_t i = 0; i < signal.size(); ++i) {
    signal[i] += low_mid[i] + high_mid[i] + high[i];
  }
  return signal;
}

float projected_tone_amplitude(const std::vector<float>& samples, float frequency_hz,
                               int sample_rate, size_t skip) {
  double sin_sum = 0.0;
  double cos_sum = 0.0;
  size_t count = 0;
  for (size_t i = std::min(skip, samples.size()); i < samples.size(); ++i) {
    const double phase = 2.0 * kPi * frequency_hz * static_cast<double>(i) / sample_rate;
    sin_sum += samples[i] * std::sin(phase);
    cos_sum += samples[i] * std::cos(phase);
    ++count;
  }
  if (count == 0) {
    return 0.0f;
  }
  return static_cast<float>(2.0 * std::sqrt(sin_sum * sin_sum + cos_sum * cos_sum) /
                            static_cast<double>(count));
}

std::vector<float> side_signal(const std::vector<float>& left, const std::vector<float>& right) {
  std::vector<float> side(left.size());
  for (size_t i = 0; i < left.size(); ++i) {
    side[i] = 0.5f * (left[i] - right[i]);
  }
  return side;
}

std::vector<float> reconstruct_mono(const CrossoverOutput& output) {
  std::vector<float> reconstructed(static_cast<size_t>(output.num_samples()), 0.0f);
  for (int band = 0; band < output.num_bands(); ++band) {
    const auto& samples = output.bands[static_cast<size_t>(band)][0];
    for (size_t i = 0; i < reconstructed.size(); ++i) {
      reconstructed[i] += samples[i];
    }
  }
  return reconstructed;
}

float max_abs_difference_tail(const std::vector<float>& a, const std::vector<float>& b,
                              size_t skip) {
  float max_error = 0.0f;
  for (size_t i = std::min(skip, a.size()); i < a.size() && i < b.size(); ++i) {
    max_error = std::max(max_error, std::abs(a[i] - b[i]));
  }
  return max_error;
}

void require_projected_amplitude_near(const std::vector<float>& samples, float frequency_hz,
                                      int sample_rate, float expected_amplitude,
                                      float tolerance_ratio) {
  const float amplitude = projected_tone_amplitude(samples, frequency_hz, sample_rate, 8192);
  REQUIRE(amplitude > expected_amplitude * (1.0f - tolerance_ratio));
  REQUIRE(amplitude < expected_amplitude * (1.0f + tolerance_ratio));
}

void require_projected_amplitude_near(const std::vector<float>& samples, float frequency_hz,
                                      float expected_amplitude, float tolerance_ratio) {
  require_projected_amplitude_near(samples, frequency_hz, 48000, expected_amplitude,
                                   tolerance_ratio);
}

void require_four_tone_amplitudes_near(const std::vector<float>& samples, float tolerance_ratio) {
  require_projected_amplitude_near(samples, 60.0f, 0.12f, tolerance_ratio);
  require_projected_amplitude_near(samples, 400.0f, 0.10f, tolerance_ratio);
  require_projected_amplitude_near(samples, 2500.0f, 0.08f, tolerance_ratio);
  require_projected_amplitude_near(samples, 12000.0f, 0.06f, tolerance_ratio);
}

}  // namespace

TEST_CASE("Crossover uses matched bands with stable recombined level", "[mastering][multiband]") {
  Crossover crossover({{200.0f, 2000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley});
  crossover.prepare(48000.0, 1024);

  auto signal = sine(100.0f, 48000, 48000, 0.2f);
  auto high = sine(6000.0f, 48000, 48000, 0.1f);
  for (size_t i = 0; i < signal.size(); ++i) {
    signal[i] += high[i];
  }
  float* channels[] = {signal.data()};

  const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));
  const auto reconstructed = reconstruct_mono(output);

  REQUIRE(output.num_bands() == 3);
  REQUIRE(output.num_channels() == 1);
  REQUIRE(rms_tail(output.bands[0][0], 4096) > rms_tail(output.bands[2][0], 4096));
  REQUIRE(rms_tail(reconstructed, 4096) > rms_tail(signal, 4096) * 0.8f);
  REQUIRE(rms_tail(reconstructed, 4096) < rms_tail(signal, 4096) * 1.2f);
}

TEST_CASE("Crossover recombines three-way tones with flat projected amplitude",
          "[mastering][multiband]") {
  Crossover crossover({{200.0f, 2000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley});
  crossover.prepare(48000.0, 65536);

  for (const float frequency_hz : {100.0f, 1000.0f, 8000.0f}) {
    auto signal = sine(frequency_hz, 48000, 65536, 0.25f);
    float* channels[] = {signal.data()};
    const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));
    const auto reconstructed = reconstruct_mono(output);
    const float gain = projected_tone_amplitude(reconstructed, frequency_hz, 48000, 8192) / 0.25f;

    REQUIRE(gain > 0.985f);
    REQUIRE(gain < 1.015f);
    crossover.reset();
  }
}

TEST_CASE("Crossover recombines four-way tones with flat projected amplitude",
          "[mastering][multiband]") {
  Crossover crossover(
      {{120.0f, 1000.0f, 6000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley});
  crossover.prepare(48000.0, 65536);

  for (const float frequency_hz : {60.0f, 400.0f, 2500.0f, 12000.0f}) {
    auto signal = sine(frequency_hz, 48000, 65536, 0.25f);
    float* channels[] = {signal.data()};
    const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));
    const auto reconstructed = reconstruct_mono(output);
    const float gain = projected_tone_amplitude(reconstructed, frequency_hz, 48000, 8192) / 0.25f;

    REQUIRE(gain > 0.985f);
    REQUIRE(gain < 1.015f);
    crossover.reset();
  }
}

TEST_CASE("Crossover LR8 recombines three-way tones with flat projected amplitude",
          "[mastering][multiband]") {
  Crossover crossover({{200.0f, 2000.0f}, CrossoverSlope::LR8, CrossoverMode::LinkwitzRiley});
  crossover.prepare(48000.0, 65536);

  for (const float frequency_hz : {100.0f, 1000.0f, 8000.0f}) {
    auto signal = sine(frequency_hz, 48000, 65536, 0.25f);
    float* channels[] = {signal.data()};
    const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));
    const auto reconstructed = reconstruct_mono(output);
    const float gain = projected_tone_amplitude(reconstructed, frequency_hz, 48000, 8192) / 0.25f;

    REQUIRE(gain > 0.985f);
    REQUIRE(gain < 1.015f);
    crossover.reset();
  }
}

TEST_CASE("Crossover recombines near every close Linkwitz-Riley cutoff without notches",
          "[mastering][multiband]") {
  constexpr int kSampleRate = 48000;
  constexpr int kSamples = 32768;
  constexpr float kAmplitude = 0.25f;
  const std::vector<float> frequencies_hz = {140.0f, 200.0f, 280.0f, 400.0f, 560.0f};

  for (const CrossoverSlope slope :
       {CrossoverSlope::LR2, CrossoverSlope::LR4, CrossoverSlope::LR8}) {
    Crossover crossover({{200.0f, 400.0f}, slope, CrossoverMode::LinkwitzRiley});
    crossover.prepare(kSampleRate, kSamples);

    for (const float frequency_hz : frequencies_hz) {
      auto signal = sine(frequency_hz, kSampleRate, kSamples, kAmplitude);
      float* channels[] = {signal.data()};
      const auto reconstructed =
          reconstruct_mono(crossover.split(channels, 1, static_cast<int>(signal.size())));
      const float gain =
          projected_tone_amplitude(reconstructed, frequency_hz, kSampleRate, 8192) / kAmplitude;

      CAPTURE(static_cast<int>(slope), frequency_hz, gain);
      REQUIRE(gain > 0.985f);
      REQUIRE(gain < 1.015f);
      crossover.reset();
    }
  }
}

TEST_CASE("Four-way Linkwitz-Riley recombination stays flat around every cutoff",
          "[mastering][multiband]") {
  constexpr int kSampleRate = 48000;
  constexpr int kSamples = 32768;
  constexpr float kAmplitude = 0.25f;
  Crossover crossover(
      {{200.0f, 400.0f, 800.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley});
  crossover.prepare(kSampleRate, kSamples);

  for (const float frequency_hz : {140.0f, 200.0f, 280.0f, 400.0f, 560.0f, 800.0f, 1120.0f}) {
    auto signal = sine(frequency_hz, kSampleRate, kSamples, kAmplitude);
    float* channels[] = {signal.data()};
    const auto reconstructed =
        reconstruct_mono(crossover.split(channels, 1, static_cast<int>(signal.size())));
    const float gain =
        projected_tone_amplitude(reconstructed, frequency_hz, kSampleRate, 8192) / kAmplitude;

    CAPTURE(frequency_hz, gain);
    REQUIRE(gain > 0.985f);
    REQUIRE(gain < 1.015f);
    crossover.reset();
  }
}

TEST_CASE("Crossover bands sum without cancelling for every slope and mode",
          "[mastering][multiband]") {
  // A pair far from in-phase at its cutoff must have its high band inverted, and
  // a lower band must follow every later split; either defect notches the sum.
  constexpr int kSampleRate = 48000;
  constexpr int kSamples = 32768;
  constexpr size_t kSkip = 8192;
  constexpr float kToneAmplitude = 0.02f;
  const std::vector<float> third_octaves = {
      63.0f,   80.0f,   100.0f,  125.0f,  160.0f,   200.0f,   250.0f,  315.0f,  400.0f,
      500.0f,  630.0f,  800.0f,  1000.0f, 1250.0f,  1600.0f,  2000.0f, 2500.0f, 3150.0f,
      4000.0f, 5000.0f, 6300.0f, 8000.0f, 10000.0f, 12500.0f, 16000.0f};
  // Hann-weighted projection, so neighbouring tones a third of an octave apart do not leak.
  const auto tone_gain_db = [&](const std::vector<float>& samples, float frequency_hz) {
    double sin_sum = 0.0;
    double cos_sum = 0.0;
    double weight_sum = 0.0;
    const size_t span = samples.size() - kSkip;
    for (size_t i = kSkip; i < samples.size(); ++i) {
      const double w = 0.5 - 0.5 * std::cos(kTwoPiD * static_cast<double>(i - kSkip) / span);
      const double phase = kTwoPiD * frequency_hz * static_cast<double>(i) / kSampleRate;
      sin_sum += w * samples[i] * std::sin(phase);
      cos_sum += w * samples[i] * std::cos(phase);
      weight_sum += w;
    }
    const double amplitude = 2.0 * std::hypot(sin_sum, cos_sum) / weight_sum;
    return 20.0 * std::log10(amplitude / kToneAmplitude);
  };

  for (const std::vector<float>& cutoffs :
       {std::vector<float>{120.0f, 2000.0f}, std::vector<float>{200.0f, 400.0f, 800.0f}}) {
    std::vector<float> tones = cutoffs;
    for (const float f : third_octaves) {
      const bool near_cutoff = std::any_of(cutoffs.begin(), cutoffs.end(),
                                           [f](float c) { return std::abs(f / c - 1.0f) < 0.1f; });
      if (!near_cutoff) tones.push_back(f);
    }
    std::vector<float> signal(static_cast<size_t>(kSamples), 0.0f);
    for (const float f : tones) {
      const auto tone = sine(f, kSampleRate, kSamples, kToneAmplitude);
      for (size_t i = 0; i < signal.size(); ++i) signal[i] += tone[i];
    }

    for (const CrossoverMode mode : {CrossoverMode::LinkwitzRiley, CrossoverMode::Butterworth,
                                     CrossoverMode::Bessel, CrossoverMode::FirLinearPhase}) {
      for (const CrossoverSlope slope :
           {CrossoverSlope::LR2, CrossoverSlope::LR4, CrossoverSlope::LR8}) {
        Crossover crossover({cutoffs, slope, mode});
        crossover.prepare(kSampleRate, kSamples);
        auto input = signal;
        float* channels[] = {input.data()};
        const auto reconstructed = reconstruct_mono(crossover.split(channels, 1, kSamples));
        const bool flat =
            mode == CrossoverMode::LinkwitzRiley || mode == CrossoverMode::FirLinearPhase;
        for (const float f : tones) {
          const double gain_db = tone_gain_db(reconstructed, f);
          CAPTURE(cutoffs.size(), static_cast<int>(mode), static_cast<int>(slope), f, gain_db);
          // Butterworth and Bessel pairs peak by up to 3 dB at each cutoff and
          // stack where cutoffs sit an octave apart; they must never dip.
          REQUIRE(gain_db > -1.5);
          REQUIRE(gain_db < 7.0);
          if (flat) REQUIRE(std::abs(gain_db) < 0.2);
        }
      }
    }
  }
}

TEST_CASE("Crossover routes low and high tones to expected bands", "[mastering][multiband]") {
  Crossover crossover({{1000.0f}, CrossoverSlope::LR2, CrossoverMode::LinkwitzRiley});
  crossover.prepare(48000.0, 1024);

  auto low = sine(100.0f, 48000, 48000, 0.4f);
  auto high = sine(8000.0f, 48000, 48000, 0.4f);

  float* low_channels[] = {low.data()};
  const auto low_split = crossover.split(low_channels, 1, static_cast<int>(low.size()));
  crossover.reset();
  float* high_channels[] = {high.data()};
  const auto high_split = crossover.split(high_channels, 1, static_cast<int>(high.size()));

  REQUIRE(rms_tail(low_split.bands[0][0], 4096) > rms_tail(low_split.bands[1][0], 4096) * 4.0f);
  REQUIRE(rms_tail(high_split.bands[1][0], 4096) > rms_tail(high_split.bands[0][0], 4096) * 4.0f);
}

TEST_CASE("Crossover Butterworth and Bessel route low and high tones to expected bands",
          "[mastering][multiband]") {
  for (const CrossoverMode mode : {CrossoverMode::Butterworth, CrossoverMode::Bessel}) {
    Crossover crossover({{1000.0f}, CrossoverSlope::LR4, mode});
    crossover.prepare(48000.0, 1024);

    auto low = sine(100.0f, 48000, 48000, 0.4f);
    auto high = sine(8000.0f, 48000, 48000, 0.4f);

    float* low_channels[] = {low.data()};
    const auto low_split = crossover.split(low_channels, 1, static_cast<int>(low.size()));
    crossover.reset();
    float* high_channels[] = {high.data()};
    const auto high_split = crossover.split(high_channels, 1, static_cast<int>(high.size()));

    REQUIRE(rms_tail(low_split.bands[0][0], 4096) > rms_tail(low_split.bands[1][0], 4096) * 4.0f);
    REQUIRE(rms_tail(high_split.bands[1][0], 4096) > rms_tail(high_split.bands[0][0], 4096) * 4.0f);
  }
}

TEST_CASE("Crossover has Linkwitz-Riley half-gain bands at the cutoff", "[mastering][multiband]") {
  Crossover crossover({{1000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley});
  crossover.prepare(48000.0, 65536);

  auto signal = sine(1000.0f, 48000, 65536, 0.4f);
  float* channels[] = {signal.data()};
  const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));

  const float low_gain = projected_tone_amplitude(output.bands[0][0], 1000.0f, 48000, 8192) / 0.4f;
  const float high_gain = projected_tone_amplitude(output.bands[1][0], 1000.0f, 48000, 8192) / 0.4f;
  const auto reconstructed = reconstruct_mono(output);
  const float combined_gain = projected_tone_amplitude(reconstructed, 1000.0f, 48000, 8192) / 0.4f;

  REQUIRE(low_gain > 0.485f);
  REQUIRE(low_gain < 0.515f);
  REQUIRE(high_gain > 0.485f);
  REQUIRE(high_gain < 0.515f);
  REQUIRE(combined_gain > 0.985f);
  REQUIRE(combined_gain < 1.015f);
}

TEST_CASE("Crossover LR2 has half-gain bands at the cutoff", "[mastering][multiband]") {
  Crossover crossover({{1000.0f}, CrossoverSlope::LR2, CrossoverMode::LinkwitzRiley});
  crossover.prepare(48000.0, 65536);

  auto signal = sine(1000.0f, 48000, 65536, 0.4f);
  float* channels[] = {signal.data()};
  const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));

  const float low_gain = projected_tone_amplitude(output.bands[0][0], 1000.0f, 48000, 8192) / 0.4f;
  const float high_gain = projected_tone_amplitude(output.bands[1][0], 1000.0f, 48000, 8192) / 0.4f;
  const auto reconstructed = reconstruct_mono(output);
  const float combined_gain = projected_tone_amplitude(reconstructed, 1000.0f, 48000, 8192) / 0.4f;

  REQUIRE(low_gain > 0.485f);
  REQUIRE(low_gain < 0.515f);
  REQUIRE(high_gain > 0.485f);
  REQUIRE(high_gain < 0.515f);
  REQUIRE(combined_gain > 0.985f);
  REQUIRE(combined_gain < 1.015f);
}

TEST_CASE("Crossover LR8 has half-gain bands at the cutoff", "[mastering][multiband]") {
  Crossover crossover({{1000.0f}, CrossoverSlope::LR8, CrossoverMode::LinkwitzRiley});
  crossover.prepare(48000.0, 65536);

  auto signal = sine(1000.0f, 48000, 65536, 0.4f);
  float* channels[] = {signal.data()};
  const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));

  const float low_gain = projected_tone_amplitude(output.bands[0][0], 1000.0f, 48000, 8192) / 0.4f;
  const float high_gain = projected_tone_amplitude(output.bands[1][0], 1000.0f, 48000, 8192) / 0.4f;
  const auto reconstructed = reconstruct_mono(output);
  const float combined_gain = projected_tone_amplitude(reconstructed, 1000.0f, 48000, 8192) / 0.4f;

  REQUIRE(low_gain > 0.485f);
  REQUIRE(low_gain < 0.515f);
  REQUIRE(high_gain > 0.485f);
  REQUIRE(high_gain < 0.515f);
  REQUIRE(combined_gain > 0.985f);
  REQUIRE(combined_gain < 1.015f);
}

TEST_CASE("Crossover Butterworth has minus-three-db bands at the cutoff",
          "[mastering][multiband]") {
  for (const CrossoverSlope slope :
       {CrossoverSlope::LR2, CrossoverSlope::LR4, CrossoverSlope::LR8}) {
    Crossover crossover({{1000.0f}, slope, CrossoverMode::Butterworth});
    crossover.prepare(48000.0, 65536);

    auto signal = sine(1000.0f, 48000, 65536, 0.4f);
    float* channels[] = {signal.data()};
    const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));

    const float low_gain =
        projected_tone_amplitude(output.bands[0][0], 1000.0f, 48000, 8192) / 0.4f;
    const float high_gain =
        projected_tone_amplitude(output.bands[1][0], 1000.0f, 48000, 8192) / 0.4f;

    REQUIRE(low_gain > 0.69f);
    REQUIRE(low_gain < 0.725f);
    REQUIRE(high_gain > 0.69f);
    REQUIRE(high_gain < 0.725f);
  }
}

TEST_CASE("Crossover Bessel has minus-three-db bands at the cutoff", "[mastering][multiband]") {
  for (const CrossoverSlope slope :
       {CrossoverSlope::LR2, CrossoverSlope::LR4, CrossoverSlope::LR8}) {
    Crossover crossover({{1000.0f}, slope, CrossoverMode::Bessel});
    crossover.prepare(48000.0, 65536);

    auto signal = sine(1000.0f, 48000, 65536, 0.4f);
    float* channels[] = {signal.data()};
    const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));

    const float low_gain =
        projected_tone_amplitude(output.bands[0][0], 1000.0f, 48000, 8192) / 0.4f;
    const float high_gain =
        projected_tone_amplitude(output.bands[1][0], 1000.0f, 48000, 8192) / 0.4f;

    REQUIRE(low_gain > 0.69f);
    REQUIRE(low_gain < 0.725f);
    REQUIRE(high_gain > 0.69f);
    REQUIRE(high_gain < 0.725f);
  }
}

TEST_CASE("Crossover cutoff gain is normalized across sample rates and cutoffs",
          "[mastering][multiband]") {
  struct Case {
    CrossoverMode mode;
    float expected_gain;
    float tolerance;
  };

  for (const int sample_rate : {44100, 48000, 96000}) {
    for (const float cutoff_hz : {150.0f, 1000.0f, 8000.0f}) {
      for (const auto test_case : {Case{CrossoverMode::LinkwitzRiley, 0.5f, 0.02f},
                                   Case{CrossoverMode::Butterworth, 0.70710677f, 0.025f},
                                   Case{CrossoverMode::Bessel, 0.70710677f, 0.025f}}) {
        Crossover crossover({{cutoff_hz}, CrossoverSlope::LR4, test_case.mode});
        crossover.prepare(static_cast<double>(sample_rate), 65536);

        auto signal = sine(cutoff_hz, sample_rate, 65536, 0.4f);
        float* channels[] = {signal.data()};
        const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));

        require_projected_amplitude_near(output.bands[0][0], cutoff_hz, sample_rate,
                                         0.4f * test_case.expected_gain, test_case.tolerance);
        require_projected_amplitude_near(output.bands[1][0], cutoff_hz, sample_rate,
                                         0.4f * test_case.expected_gain, test_case.tolerance);
      }
    }
  }
}

TEST_CASE("Crossover LR2 recombines three-way tones with flat projected amplitude",
          "[mastering][multiband]") {
  Crossover crossover({{200.0f, 2000.0f}, CrossoverSlope::LR2, CrossoverMode::LinkwitzRiley});
  crossover.prepare(48000.0, 65536);

  for (const float frequency_hz : {100.0f, 1000.0f, 8000.0f}) {
    auto signal = sine(frequency_hz, 48000, 65536, 0.25f);
    float* channels[] = {signal.data()};
    const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));
    const auto reconstructed = reconstruct_mono(output);
    const float gain = projected_tone_amplitude(reconstructed, frequency_hz, 48000, 8192) / 0.25f;

    REQUIRE(gain > 0.985f);
    REQUIRE(gain < 1.015f);
    crossover.reset();
  }
}

TEST_CASE("Crossover FIR linear-phase mode recombines to delayed input", "[mastering][multiband]") {
  Crossover crossover({{200.0f, 2000.0f}, CrossoverSlope::LR4, CrossoverMode::FirLinearPhase, 257});
  crossover.prepare(48000.0, 65536);

  auto signal = four_tone_signal(48000, 65536);
  auto input = signal;
  float* channels[] = {signal.data()};
  const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));
  const auto reconstructed = reconstruct_mono(output);
  const int delay = 128;

  float max_error = 0.0f;
  for (size_t i = 8192; i < reconstructed.size(); ++i) {
    max_error = std::max(max_error, std::abs(reconstructed[i] - input[i - delay]));
  }

  REQUIRE(output.num_bands() == 3);
  REQUIRE(max_error < 0.00001f);
}

TEST_CASE("Crossover FIR history walk keeps tap order across the ring wrap",
          "[mastering][multiband][fir-ring]") {
  constexpr int kKernel = 65;
  constexpr int kLength = 8 * kKernel + 11;
  CrossoverConfig config{{1000.0f}, CrossoverSlope::LR4, CrossoverMode::FirLinearPhase, kKernel};
  Crossover one_shot(config);
  Crossover chunked(config);
  one_shot.prepare(48000.0, kLength);
  chunked.prepare(48000.0, kLength);

  std::vector<float> impulse(kLength, 0.0f);
  impulse[0] = 1.0f;
  auto whole_input = impulse;
  float* whole_channels[] = {whole_input.data()};
  const auto whole = one_shot.split(whole_channels, 1, kLength);

  // The low band's impulse response is the symmetric kernel, so a tap read from the wrong ring
  // slot breaks the mirror around the centre.
  const auto& low = whole.bands[0][0];
  for (int i = 0; i < kKernel; ++i) {
    REQUIRE(low[static_cast<size_t>(i)] ==
            Catch::Approx(low[static_cast<size_t>(kKernel - 1 - i)]).margin(1.0e-6));
  }

  // Block boundaries that fall at every ring position leave the output unchanged.
  std::vector<float> pieces;
  auto input = impulse;
  int offset = 0;
  for (int chunk : {1, 7, 64, 65, 66, 3, 130}) {
    float* channels[] = {input.data() + offset};
    const auto part = chunked.split(channels, 1, chunk);
    pieces.insert(pieces.end(), part.bands[0][0].begin(), part.bands[0][0].end());
    offset += chunk;
  }
  float* rest[] = {input.data() + offset};
  const auto tail = chunked.split(rest, 1, kLength - offset);
  pieces.insert(pieces.end(), tail.bands[0][0].begin(), tail.bands[0][0].end());
  REQUIRE(pieces.size() == low.size());
  for (size_t i = 0; i < pieces.size(); ++i) {
    REQUIRE(pieces[i] == low[i]);
  }
}

TEST_CASE("Crossover streaming output matches single block processing", "[mastering][multiband]") {
  CrossoverConfig config{{250.0f, 2200.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  Crossover one_shot(config);
  Crossover streaming(config);
  one_shot.prepare(48000.0, 4096);
  streaming.prepare(48000.0, 2048);

  auto signal = sine(120.0f, 48000, 4096, 0.2f);
  auto mid = sine(1200.0f, 48000, 4096, 0.12f);
  auto high = sine(9000.0f, 48000, 4096, 0.08f);
  for (size_t i = 0; i < signal.size(); ++i) {
    signal[i] += mid[i] + high[i];
  }

  auto full_signal = signal;
  float* full_channels[] = {full_signal.data()};
  const auto full = one_shot.split(full_channels, 1, static_cast<int>(full_signal.size()));

  std::vector<std::vector<float>> streamed_bands(3, std::vector<float>(signal.size(), 0.0f));
  float* first_channels[] = {signal.data()};
  const auto first = streaming.split(first_channels, 1, 2048);
  float* second_channels[] = {signal.data() + 2048};
  const auto second = streaming.split(second_channels, 1, 2048);
  for (int band = 0; band < 3; ++band) {
    std::copy(first.bands[static_cast<size_t>(band)][0].begin(),
              first.bands[static_cast<size_t>(band)][0].end(),
              streamed_bands[static_cast<size_t>(band)].begin());
    std::copy(second.bands[static_cast<size_t>(band)][0].begin(),
              second.bands[static_cast<size_t>(band)][0].end(),
              streamed_bands[static_cast<size_t>(band)].begin() + 2048);
    REQUIRE(max_abs_difference_tail(full.bands[static_cast<size_t>(band)][0],
                                    streamed_bands[static_cast<size_t>(band)], 0) < 0.000001f);
  }
}

TEST_CASE("Crossover Butterworth and Bessel streaming output matches single block processing",
          "[mastering][multiband]") {
  for (const CrossoverMode mode : {CrossoverMode::Butterworth, CrossoverMode::Bessel}) {
    CrossoverConfig config{{250.0f, 2200.0f}, CrossoverSlope::LR4, mode};
    Crossover one_shot(config);
    Crossover streaming(config);
    one_shot.prepare(48000.0, 4096);
    streaming.prepare(48000.0, 2048);

    auto signal = sine(120.0f, 48000, 4096, 0.2f);
    auto mid = sine(1200.0f, 48000, 4096, 0.12f);
    auto high = sine(9000.0f, 48000, 4096, 0.08f);
    for (size_t i = 0; i < signal.size(); ++i) {
      signal[i] += mid[i] + high[i];
    }

    auto full_signal = signal;
    float* full_channels[] = {full_signal.data()};
    const auto full = one_shot.split(full_channels, 1, static_cast<int>(full_signal.size()));

    std::vector<std::vector<float>> streamed_bands(3, std::vector<float>(signal.size(), 0.0f));
    float* first_channels[] = {signal.data()};
    const auto first = streaming.split(first_channels, 1, 2048);
    float* second_channels[] = {signal.data() + 2048};
    const auto second = streaming.split(second_channels, 1, 2048);
    for (int band = 0; band < 3; ++band) {
      std::copy(first.bands[static_cast<size_t>(band)][0].begin(),
                first.bands[static_cast<size_t>(band)][0].end(),
                streamed_bands[static_cast<size_t>(band)].begin());
      std::copy(second.bands[static_cast<size_t>(band)][0].begin(),
                second.bands[static_cast<size_t>(band)][0].end(),
                streamed_bands[static_cast<size_t>(band)].begin() + 2048);
      REQUIRE(max_abs_difference_tail(full.bands[static_cast<size_t>(band)][0],
                                      streamed_bands[static_cast<size_t>(band)], 0) < 0.000001f);
    }
  }
}

TEST_CASE("Crossover reset clears split and compensation state", "[mastering][multiband]") {
  Crossover crossover({{250.0f, 2200.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley});
  crossover.prepare(48000.0, 4096);

  auto signal = sine(120.0f, 48000, 4096, 0.2f);
  auto mid = sine(1200.0f, 48000, 4096, 0.12f);
  auto high = sine(9000.0f, 48000, 4096, 0.08f);
  for (size_t i = 0; i < signal.size(); ++i) {
    signal[i] += mid[i] + high[i];
  }

  auto first_signal = signal;
  float* first_channels[] = {first_signal.data()};
  const auto first = crossover.split(first_channels, 1, static_cast<int>(first_signal.size()));

  crossover.reset();

  auto second_signal = signal;
  float* second_channels[] = {second_signal.data()};
  const auto second = crossover.split(second_channels, 1, static_cast<int>(second_signal.size()));

  for (int band = 0; band < first.num_bands(); ++band) {
    REQUIRE(max_abs_difference_tail(first.bands[static_cast<size_t>(band)][0],
                                    second.bands[static_cast<size_t>(band)][0], 0) < 0.000001f);
  }
}

TEST_CASE("Crossover rebuilds state when channel count changes", "[mastering][multiband]") {
  Crossover crossover({{1000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley});
  crossover.prepare(48000.0, 1024);

  auto mono = sine(100.0f, 48000, 2048, 0.2f);
  float* mono_channels[] = {mono.data()};
  const auto mono_split = crossover.split(mono_channels, 1, static_cast<int>(mono.size()));
  REQUIRE(mono_split.num_channels() == 1);

  auto left = sine(100.0f, 48000, 48000, 0.4f);
  auto right = sine(8000.0f, 48000, 48000, 0.4f);
  float* stereo_channels[] = {left.data(), right.data()};
  const auto stereo_split = crossover.split(stereo_channels, 2, static_cast<int>(left.size()));

  REQUIRE(stereo_split.num_channels() == 2);
  REQUIRE(rms_tail(stereo_split.bands[0][0], 4096) >
          rms_tail(stereo_split.bands[1][0], 4096) * 4.0f);
  REQUIRE(rms_tail(stereo_split.bands[1][1], 4096) >
          rms_tail(stereo_split.bands[0][1], 4096) * 4.0f);
}

TEST_CASE("Crossover bounded prepare rejects wider channels and retains its bound",
          "[mastering][multiband]") {
  Crossover crossover({{1000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley});
  crossover.prepare(48000.0, 64, 2);

  std::array<std::vector<float>, 3> storage{
      std::vector<float>(64, 0.0f), std::vector<float>(64, 0.0f), std::vector<float>(64, 0.0f)};
  std::array<float*, 3> channels{storage[0].data(), storage[1].data(), storage[2].data()};
  REQUIRE_THROWS_AS(crossover.split(channels.data(), 3, 64), sonare::SonareException);

  crossover.prepare(48000.0, 64, 3);
  REQUIRE_NOTHROW(crossover.split(channels.data(), 3, 64));
  crossover.set_config({{1200.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley});
  REQUIRE_NOTHROW(crossover.split(channels.data(), 3, 64));
  crossover.prepare(48000.0, 64, 1);
  REQUIRE_THROWS_AS(crossover.split(channels.data(), 2, 64), sonare::SonareException);

  Crossover legacy({{1000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley});
  legacy.prepare(48000.0, 64);
  REQUIRE_NOTHROW(legacy.split(channels.data(), 3, 64));
}

TEST_CASE("MultibandCompressor bounded process is allocation-free after prepare",
          "[mastering][multiband]") {
  MultibandCompressor compressor;
  compressor.prepare(48000.0, 64, 2);
  std::array<std::vector<float>, 2> storage{std::vector<float>(64, 0.0f),
                                            std::vector<float>(64, 0.0f)};
  std::array<float*, 2> channels{storage[0].data(), storage[1].data()};

  AllocationGuard guard;
  compressor.process(channels.data(), 2, 64);
  REQUIRE(guard.count() == 0);
}

TEST_CASE("Crossover without cutoffs returns a single unchanged band", "[mastering][multiband]") {
  for (const CrossoverMode mode :
       {CrossoverMode::LinkwitzRiley, CrossoverMode::Butterworth, CrossoverMode::Bessel}) {
    Crossover crossover({{}, CrossoverSlope::LR4, mode});
    crossover.prepare(48000.0, 1024);

    auto signal = four_tone_signal(48000, 4096);
    float* channels[] = {signal.data()};
    const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));

    REQUIRE(output.num_bands() == 1);
    REQUIRE(output.num_channels() == 1);
    REQUIRE(max_abs_difference_tail(output.bands[0][0], signal, 0) < 0.000001f);
  }
}

TEST_CASE("Crossover set_config updates mode-specific coefficients", "[mastering][multiband]") {
  Crossover crossover({{1000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley});
  crossover.prepare(48000.0, 1024);

  crossover.set_config({{1000.0f}, CrossoverSlope::LR4, CrossoverMode::Bessel});

  auto signal = sine(1000.0f, 48000, 65536, 0.4f);
  float* channels[] = {signal.data()};
  const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));

  const float low_gain = projected_tone_amplitude(output.bands[0][0], 1000.0f, 48000, 8192) / 0.4f;
  const float high_gain = projected_tone_amplitude(output.bands[1][0], 1000.0f, 48000, 8192) / 0.4f;

  REQUIRE(low_gain > 0.69f);
  REQUIRE(low_gain < 0.725f);
  REQUIRE(high_gain > 0.69f);
  REQUIRE(high_gain < 0.725f);
}

TEST_CASE("Crossover set_config rebuilds state when cutoff count changes",
          "[mastering][multiband]") {
  Crossover crossover({{1000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley});
  crossover.prepare(48000.0, 4096);

  auto warmup = four_tone_signal(48000, 4096);
  float* warmup_channels[] = {warmup.data()};
  static_cast<void>(crossover.split(warmup_channels, 1, static_cast<int>(warmup.size())));

  crossover.set_config(
      {{120.0f, 1000.0f, 6000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley});

  auto signal = four_tone_signal(48000, 65536);
  float* channels[] = {signal.data()};
  const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));
  const auto reconstructed = reconstruct_mono(output);

  REQUIRE(output.num_bands() == 4);
  require_four_tone_amplitudes_near(reconstructed, 0.015f);
}

TEST_CASE("Crossover set_config updates slope-specific coefficients with existing state",
          "[mastering][multiband]") {
  Crossover crossover({{1000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley});
  crossover.prepare(48000.0, 65536);

  auto warmup = sine(100.0f, 48000, 2048, 0.2f);
  float* warmup_channels[] = {warmup.data()};
  static_cast<void>(crossover.split(warmup_channels, 1, static_cast<int>(warmup.size())));

  crossover.set_config({{1000.0f}, CrossoverSlope::LR2, CrossoverMode::LinkwitzRiley});

  auto signal = sine(1000.0f, 48000, 65536, 0.4f);
  float* channels[] = {signal.data()};
  const auto output = crossover.split(channels, 1, static_cast<int>(signal.size()));
  const auto reconstructed = reconstruct_mono(output);

  require_projected_amplitude_near(output.bands[0][0], 1000.0f, 0.4f * 0.5f, 0.03f);
  require_projected_amplitude_near(output.bands[1][0], 1000.0f, 0.4f * 0.5f, 0.03f);
  require_projected_amplitude_near(reconstructed, 1000.0f, 0.4f, 0.02f);
}

TEST_CASE("Crossover validates cutoff configuration", "[mastering][multiband]") {
  REQUIRE_THROWS(Crossover({{1000.0f, 500.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley}));
  REQUIRE_NOTHROW(Crossover({{1000.0f}, CrossoverSlope::LR4, CrossoverMode::Butterworth}));
  REQUIRE_NOTHROW(Crossover({{1000.0f}, CrossoverSlope::LR4, CrossoverMode::Bessel}));

  Crossover crossover({{30000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley});
  REQUIRE_THROWS(crossover.prepare(48000.0, 1024));
}

TEST_CASE("MultibandCompressor compresses only the configured low band", "[mastering][multiband]") {
  MultibandCompressorConfig config;
  config.crossover = {{1000.0f}, CrossoverSlope::LR2, CrossoverMode::LinkwitzRiley};
  config.bands = {
      {-30.0f, 8.0f, 0.0f, 20.0f, 0.0f, 0.0f, false,
       sonare::mastering::dynamics::DetectorMode::Rms},
      {0.0f, 1.0f, 0.0f, 20.0f, 0.0f, 0.0f, false, sonare::mastering::dynamics::DetectorMode::Rms},
  };
  MultibandCompressor compressor(config);
  compressor.prepare(48000.0, 48000);

  auto signal = sine(100.0f, 48000, 48000, 0.6f);
  auto high = sine(8000.0f, 48000, 48000, 0.1f);
  for (size_t i = 0; i < signal.size(); ++i) {
    signal[i] += high[i];
  }

  auto before = signal;
  process(compressor, signal);

  Crossover analyzer(config.crossover);
  analyzer.prepare(48000.0, 48000);
  float* before_channels[] = {before.data()};
  auto before_split = analyzer.split(before_channels, 1, static_cast<int>(before.size()));
  analyzer.reset();
  float* after_channels[] = {signal.data()};
  auto after_split = analyzer.split(after_channels, 1, static_cast<int>(signal.size()));

  REQUIRE(rms_tail(after_split.bands[0][0], 4096) <
          rms_tail(before_split.bands[0][0], 4096) * 0.6f);
  REQUIRE(rms_tail(after_split.bands[1][0], 4096) >
          rms_tail(before_split.bands[1][0], 4096) * 0.65f);
  REQUIRE(compressor.last_gain_reductions_db().size() == 2);
  REQUIRE(compressor.last_gain_reductions_db()[0] < -6.0f);
}

TEST_CASE("MultibandCompressor neutral bands preserve tone amplitudes", "[mastering][multiband]") {
  MultibandCompressorConfig config;
  config.crossover = {
      {120.0f, 1000.0f, 6000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands = {
      {0.0f, 1.0f, 0.0f, 20.0f, 0.0f, 0.0f, false, sonare::mastering::dynamics::DetectorMode::Rms},
      {0.0f, 1.0f, 0.0f, 20.0f, 0.0f, 0.0f, false, sonare::mastering::dynamics::DetectorMode::Rms},
      {0.0f, 1.0f, 0.0f, 20.0f, 0.0f, 0.0f, false, sonare::mastering::dynamics::DetectorMode::Rms},
      {0.0f, 1.0f, 0.0f, 20.0f, 0.0f, 0.0f, false, sonare::mastering::dynamics::DetectorMode::Rms},
  };
  MultibandCompressor compressor(config);
  compressor.prepare(48000.0, 65536);

  auto signal = four_tone_signal(48000, 65536);

  process(compressor, signal);

  require_four_tone_amplitudes_near(signal, 0.015f);
}

TEST_CASE("MultibandCompressor validates band count", "[mastering][multiband]") {
  MultibandCompressorConfig config;
  config.crossover = {{1000.0f, 4000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands.resize(2);
  REQUIRE_THROWS(MultibandCompressor(config));
}

TEST_CASE("MultibandLimiter limits only the configured high band", "[mastering][multiband]") {
  MultibandLimiterConfig config;
  config.crossover = {{1000.0f}, CrossoverSlope::LR2, CrossoverMode::LinkwitzRiley};
  config.bands = {
      {0.0f, 0.0f, 20.0f},
      {-18.0f, 0.0f, 20.0f},
  };
  MultibandLimiter limiter(config);
  limiter.prepare(48000.0, 48000);

  auto low = sine(100.0f, 48000, 48000, 0.1f);
  auto high = sine(8000.0f, 48000, 48000, 0.8f);
  const float low_before = rms_tail(low, 4096);
  const float high_before = rms_tail(high, 4096);

  process(limiter, low);
  limiter.reset();
  process(limiter, high);

  REQUIRE(rms_tail(high, 4096) < high_before * 0.45f);
  REQUIRE(rms_tail(low, 4096) > low_before * 0.7f);
  REQUIRE(limiter.last_gain_reductions_db().size() == 2);
  REQUIRE(limiter.last_gain_reductions_db()[1] < -6.0f);
}

TEST_CASE("MultibandLimiter neutral bands preserve tone amplitudes", "[mastering][multiband]") {
  MultibandLimiterConfig config;
  config.crossover = {
      {120.0f, 1000.0f, 6000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands = {
      {0.0f, 0.0f, 20.0f},
      {0.0f, 0.0f, 20.0f},
      {0.0f, 0.0f, 20.0f},
      {0.0f, 0.0f, 20.0f},
  };
  MultibandLimiter limiter(config);
  limiter.prepare(48000.0, 65536);

  auto signal = four_tone_signal(48000, 65536);

  process(limiter, signal);

  require_four_tone_amplitudes_near(signal, 0.015f);
}

TEST_CASE("MultibandLimiter aligns bands whose lookahead differs",
          "[mastering][multiband][latency]") {
  const auto make = [](float low_lookahead_ms, float high_lookahead_ms) {
    MultibandLimiterConfig config;
    config.crossover = {{1000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
    // A 0 dB threshold on a -20 dBFS signal: every band is a pure lookahead delay.
    config.bands = {{0.0f, low_lookahead_ms, 20.0f}, {0.0f, high_lookahead_ms, 20.0f}};
    return MultibandLimiter(config);
  };
  for (const int rate : {44100, 48000}) {
    CAPTURE(rate);
    MultibandLimiter mixed = make(0.0f, 2.0f);
    MultibandLimiter uniform = make(2.0f, 2.0f);
    mixed.prepare(rate, 8192);
    uniform.prepare(rate, 8192);
    sonare::mastering::dynamics::Limiter probe({0.0f, 2.0f, 20.0f});
    probe.prepare(rate, 8192);
    const int lookahead = probe.latency_samples();
    REQUIRE(lookahead > 0);
    REQUIRE(uniform.latency_samples() == lookahead);
    REQUIRE(mixed.latency_samples() == uniform.latency_samples());

    auto mixed_out = sine(1000.0f, rate, 8192, 0.1f);
    auto uniform_out = mixed_out;
    process(mixed, mixed_out);
    process(uniform, uniform_out);
    // Unaligned, the bands would sum 2 ms apart and comb around the cutoff.
    REQUIRE(sonare::test::max_abs_difference(mixed_out, uniform_out) < 1.0e-6f);
  }
}

TEST_CASE("MultibandLimiter validates band count", "[mastering][multiband]") {
  MultibandLimiterConfig config;
  config.crossover = {{1000.0f, 4000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands.resize(2);
  REQUIRE_THROWS(MultibandLimiter(config));
}

TEST_CASE("MultibandExpander reduces only the configured low noise band",
          "[mastering][multiband]") {
  MultibandExpanderConfig config;
  config.crossover = {{1000.0f}, CrossoverSlope::LR2, CrossoverMode::LinkwitzRiley};
  config.bands = {
      {-20.0f, 3.0f, 0.0f, 20.0f, -50.0f},
      {-80.0f, 1.0f, 0.0f, 20.0f, -50.0f},
  };
  MultibandExpander expander(config);
  expander.prepare(48000.0, 48000);

  auto low = sine(100.0f, 48000, 48000, 0.02f);
  auto high = sine(8000.0f, 48000, 48000, 0.3f);
  const float low_before = rms_tail(low, 4096);
  const float high_before = rms_tail(high, 4096);

  process(expander, low);
  expander.reset();
  process(expander, high);

  REQUIRE(rms_tail(low, 4096) < low_before * 0.35f);
  REQUIRE(rms_tail(high, 4096) > high_before * 0.75f);
  REQUIRE(expander.last_gain_reductions_db().size() == 2);
  REQUIRE(expander.last_gain_reductions_db()[1] == 0.0f);
}

TEST_CASE("MultibandExpander neutral bands preserve tone amplitudes", "[mastering][multiband]") {
  MultibandExpanderConfig config;
  config.crossover = {
      {120.0f, 1000.0f, 6000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands = {
      {0.0f, 1.0f, 0.0f, 20.0f, -60.0f},
      {0.0f, 1.0f, 0.0f, 20.0f, -60.0f},
      {0.0f, 1.0f, 0.0f, 20.0f, -60.0f},
      {0.0f, 1.0f, 0.0f, 20.0f, -60.0f},
  };
  MultibandExpander expander(config);
  expander.prepare(48000.0, 65536);

  auto signal = four_tone_signal(48000, 65536);

  process(expander, signal);

  require_four_tone_amplitudes_near(signal, 0.015f);
}

TEST_CASE("MultibandExpander validates band count", "[mastering][multiband]") {
  MultibandExpanderConfig config;
  config.crossover = {{1000.0f, 4000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands.resize(2);
  REQUIRE_THROWS(MultibandExpander(config));
}

TEST_CASE("MultibandSaturation saturates only the configured high band", "[mastering][multiband]") {
  MultibandSaturationConfig config;
  config.crossover = {{1000.0f}, CrossoverSlope::LR2, CrossoverMode::LinkwitzRiley};
  config.bands = {
      {0.0f, 0.0f, 0.0f, true},
      {12.0f, 1.0f, -12.0f, true},
  };
  MultibandSaturation saturation(config);
  saturation.prepare(48000.0, 48000);

  auto low = sine(100.0f, 48000, 48000, 0.4f);
  auto high = sine(8000.0f, 48000, 48000, 0.8f);
  const auto low_before = low;
  const auto high_before = high;

  process(saturation, low);
  saturation.reset();
  process(saturation, high);

  REQUIRE(rms_tail(low, 4096) > rms_tail(low_before, 4096) * 0.9f);
  REQUIRE(rms_tail(high, 4096) < rms_tail(high_before, 4096) * 0.75f);
  REQUIRE(high[48000 / 32] != high_before[48000 / 32]);
}

TEST_CASE("MultibandSaturation disabled bands preserve tone amplitudes", "[mastering][multiband]") {
  MultibandSaturationConfig config;
  config.crossover = {
      {120.0f, 1000.0f, 6000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands = {
      {0.0f, 1.0f, 0.0f, false},
      {0.0f, 1.0f, 0.0f, false},
      {0.0f, 1.0f, 0.0f, false},
      {0.0f, 1.0f, 0.0f, false},
  };
  MultibandSaturation saturation(config);
  saturation.prepare(48000.0, 65536);

  auto signal = four_tone_signal(48000, 65536);

  process(saturation, signal);

  require_four_tone_amplitudes_near(signal, 0.015f);
}

TEST_CASE("MultibandSaturation counts a block its crossover or a band discarded",
          "[mastering][multiband][non_finite]") {
  MultibandSaturationConfig config;
  config.crossover = {{1000.0f}, CrossoverSlope::LR2, CrossoverMode::LinkwitzRiley};
  config.bands = {
      {0.0f, 0.0f, 0.0f, true},
      {12.0f, 1.0f, -12.0f, true},
  };
  MultibandSaturation saturation(config);
  constexpr int kBlock = 256;
  saturation.prepare(48000.0, kBlock);

  std::vector<float> left(kBlock, 0.25f);
  std::vector<float> right(kBlock, 0.25f);
  float* channels[] = {left.data(), right.data()};

  // Control: an ordinary block counts nothing, so the increment below is
  // attributable to the poison rather than to processing at all.
  saturation.process(channels, 2, kBlock);
  REQUIRE(saturation.non_finite_discard_count() == 0u);

  left[8] = std::numeric_limits<float>::quiet_NaN();
  right[8] = std::numeric_limits<float>::quiet_NaN();
  saturation.process(channels, 2, kBlock);
  std::fill(left.begin(), left.end(), 0.25f);
  std::fill(right.begin(), right.end(), 0.25f);
  saturation.process(channels, 2, kBlock);

  // Both the crossover and the band processors are owned here and reachable
  // from outside only as a count, so a discard inside one is observable nowhere
  // unless this processor records it. Both channels and several members carried
  // it and the count still moves by blocks, never by member or by channel.
  const std::size_t discards = saturation.non_finite_discard_count();
  REQUIRE(discards > 0u);
  REQUIRE(discards <= 2u);
}

TEST_CASE("MultibandExpander and MultibandLimiter count a block a member discarded once",
          "[mastering][multiband][non_finite]") {
  const auto check = [](auto& processor) {
    constexpr int kBlock = 256;
    processor.prepare(48000.0, kBlock);
    std::vector<float> left(kBlock, 0.25f);
    std::vector<float> right(kBlock, 0.25f);
    float* channels[] = {left.data(), right.data()};

    // Control: an ordinary block adds nothing.
    processor.process(channels, 2, kBlock);
    REQUIRE(processor.non_finite_discard_count() == 0u);

    left[8] = std::numeric_limits<float>::quiet_NaN();
    right[8] = std::numeric_limits<float>::quiet_NaN();
    processor.process(channels, 2, kBlock);
    // Every band and both channels see the poison; the parent still counts one block.
    REQUIRE(processor.non_finite_discard_count() == 1u);

    std::fill(left.begin(), left.end(), 0.25f);
    std::fill(right.begin(), right.end(), 0.25f);
    processor.process(channels, 2, kBlock);
    REQUIRE(processor.non_finite_discard_count() <= 2u);
  };
  MultibandExpander expander;
  MultibandLimiter limiter;
  check(expander);
  check(limiter);
}

TEST_CASE("MultibandSaturation applies a Tape band's mix to its audio", "[mastering][multiband]") {
  const auto render = [](float mix, bool enabled, bool automate) {
    MultibandSaturationConfig config;
    config.bands.back() = {12.0f, automate ? 1.0f : mix, 0.0f, enabled, SaturationType::Tape};
    MultibandSaturation saturation(config);
    saturation.prepare(48000.0, 4096);
    if (automate) {
      REQUIRE(saturation.set_parameter(
          static_cast<unsigned int>((config.bands.size() - 1) * MultibandSaturation::kBandStride +
                                    1),
          mix));
      REQUIRE(saturation.config().bands.back().mix == mix);
    }
    auto signal = sine(8000.0f, 48000, 4096, 0.5f);
    process(saturation, signal);
    return signal;
  };
  const auto bypassed = render(1.0f, false, false);
  const auto dry = render(0.0f, true, false);
  const auto wet = render(1.0f, true, false);
  // mix 0 is the band unprocessed; mix 1 is the tape.
  REQUIRE(sonare::test::max_abs_difference(dry, bypassed) < 1.0e-6f);
  REQUIRE(sonare::test::max_abs_difference(wet, bypassed) > 1.0e-2f);
  REQUIRE(sonare::test::max_abs_difference(render(0.0f, true, true), dry) < 1.0e-6f);
  const auto half = render(0.5f, true, false);
  for (size_t n = 0; n < half.size(); ++n) {
    REQUIRE(std::abs(half[n] - 0.5f * (dry[n] + wet[n])) < 1.0e-5f);
  }
}

TEST_CASE("MultibandSaturation validates configuration", "[mastering][multiband]") {
  MultibandSaturationConfig config;
  config.crossover = {{1000.0f, 4000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands.resize(2);
  REQUIRE_THROWS(MultibandSaturation(config));

  config.crossover = {{1000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands = {{}, {0.0f, 1.5f, 0.0f, true}};
  REQUIRE_THROWS(MultibandSaturation(config));
}

TEST_CASE("MultibandSaturation forwards the offline channel bound to its Tube band",
          "[mastering][multiband]") {
  // MultibandSaturation delegates each band to a real per-band processor (Tube
  // here); prepare(sr, block, 2) must forward that same channel bound down to
  // the band processor instead of always preparing it at Tube's realtime
  // default, or an offline mono/stereo caller still pays for 64 channels of
  // Tube oversampler scratch per band that it can never use.
  MultibandSaturationConfig config;
  config.crossover = {{1000.0f}, CrossoverSlope::LR2, CrossoverMode::LinkwitzRiley};
  config.bands = {
      {0.0f, 1.0f, 0.0f, true, SaturationType::Tube},
      {12.0f, 1.0f, 0.0f, true, SaturationType::Tube},
  };
  MultibandSaturation saturation(config);
  saturation.prepare(48000.0, 256, 2);

  std::vector<float> left(256, 0.25f);
  std::vector<float> right(256, -0.25f);
  float* stereo[] = {left.data(), right.data()};
  REQUIRE_NOTHROW(saturation.process(stereo, 2, 256));

  std::vector<float> extra(256, 0.1f);
  float* too_many_channels[] = {left.data(), right.data(), extra.data()};
  REQUIRE_THROWS_AS(saturation.process(too_many_channels, 3, 256), sonare::SonareException);
}

TEST_CASE("MultibandDynamicEq applies dynamic EQ inside selected band", "[mastering][multiband]") {
  MultibandDynamicEqConfig config;
  config.crossover = {{1000.0f}, CrossoverSlope::LR2, CrossoverMode::LinkwitzRiley};
  config.bands = {
      {{sonare::mastering::eq::EqBandType::Peak, 100.0f, 0.0f, 1.0f, -36.0f, 4.0f, -12.0f, true}},
      {},
  };
  MultibandDynamicEq dynamic_eq(config);
  dynamic_eq.prepare(48000.0, 48000);

  auto low = sine(100.0f, 48000, 48000, 0.5f);
  auto high = sine(8000.0f, 48000, 48000, 0.5f);
  const float low_before = rms_tail(low, 4096);
  const float high_before = rms_tail(high, 4096);

  process(dynamic_eq, low);
  const float low_applied_gain_db = dynamic_eq.last_applied_gain_db()[0][0];
  dynamic_eq.reset();
  process(dynamic_eq, high);

  REQUIRE(rms_tail(low, 4096) < low_before * 0.75f);
  REQUIRE(rms_tail(high, 4096) > high_before * 0.75f);
  REQUIRE(dynamic_eq.last_applied_gain_db().size() == 2);
  REQUIRE(low_applied_gain_db < -6.0f);
}

TEST_CASE("MultibandDynamicEq empty bands preserve tone amplitudes", "[mastering][multiband]") {
  MultibandDynamicEqConfig config;
  config.crossover = {
      {120.0f, 1000.0f, 6000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands = {{}, {}, {}, {}};
  MultibandDynamicEq dynamic_eq(config);
  dynamic_eq.prepare(48000.0, 65536);

  auto signal = four_tone_signal(48000, 65536);

  process(dynamic_eq, signal);

  require_four_tone_amplitudes_near(signal, 0.015f);
}

TEST_CASE("MultibandDynamicEq validates band count and dynamic band count",
          "[mastering][multiband]") {
  MultibandDynamicEqConfig config;
  config.crossover = {{1000.0f, 4000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands.resize(2);
  REQUIRE_THROWS(MultibandDynamicEq(config));

  config.crossover = {{1000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands = {{},
                  std::vector<sonare::mastering::eq::DynamicEqBand>(
                      sonare::mastering::eq::DynamicEq::kMaxBands + 1)};
  REQUIRE_THROWS(MultibandDynamicEq(config));
}

TEST_CASE("MultibandImager widens only the configured high band", "[mastering][multiband]") {
  MultibandImagerConfig config;
  config.crossover = {{1000.0f}, CrossoverSlope::LR2, CrossoverMode::LinkwitzRiley};
  config.bands = {
      {1.0f, true},
      {2.0f, true},
  };
  MultibandImager imager(config);
  imager.prepare(48000.0, 48000);

  auto low_left = sine(100.0f, 48000, 48000, 0.3f);
  auto low_right = low_left;
  auto high_left = sine(8000.0f, 48000, 48000, 0.2f);
  auto high_right = high_left;
  for (size_t i = 0; i < high_right.size(); ++i) {
    high_right[i] *= 0.25f;
  }

  const float low_side_before = rms_tail(side_signal(low_left, low_right), 4096);
  const float high_side_before = rms_tail(side_signal(high_left, high_right), 4096);

  process_stereo(imager, low_left, low_right);
  imager.reset();
  process_stereo(imager, high_left, high_right);

  const float low_side_after = rms_tail(side_signal(low_left, low_right), 4096);
  const float high_side_after = rms_tail(side_signal(high_left, high_right), 4096);

  REQUIRE(low_side_after <= low_side_before + 0.000001f);
  REQUIRE(high_side_after > high_side_before * 1.15f);
}

TEST_CASE("MultibandImager mono input preserves level", "[mastering][multiband]") {
  MultibandImagerConfig config;
  config.crossover = {{1000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands = {{0.0f, true}, {2.0f, true}};
  MultibandImager imager(config);
  imager.prepare(48000.0, 48000);

  auto mono = sine(500.0f, 48000, 48000, 0.3f);
  auto before = mono;
  process(imager, mono);

  REQUIRE(rms_tail(mono, 4096) > rms_tail(before, 4096) * 0.95f);
  REQUIRE(rms_tail(mono, 4096) < rms_tail(before, 4096) * 1.05f);
}

TEST_CASE("MultibandImager neutral bands preserve stereo tone amplitudes",
          "[mastering][multiband]") {
  MultibandImagerConfig config;
  config.crossover = {
      {120.0f, 1000.0f, 6000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands = {
      {1.0f, true},
      {1.0f, true},
      {1.0f, true},
      {1.0f, true},
  };
  MultibandImager imager(config);
  imager.prepare(48000.0, 65536);

  auto left = four_tone_signal(48000, 65536);
  auto right = left;

  process_stereo(imager, left, right);

  require_four_tone_amplitudes_near(left, 0.015f);
  require_four_tone_amplitudes_near(right, 0.015f);
}

TEST_CASE("MultibandImager constant-power compensation avoids two-tone intermodulation",
          "[mastering][multiband]") {
  constexpr int kSampleRate = 48000;
  constexpr int kSamples = 96000;
  MultibandImagerConfig config;
  config.crossover.cutoffs_hz.clear();
  config.bands = {{1.3f, true, 0.0f, true}};
  MultibandImager imager(config);
  imager.prepare(kSampleRate, kSamples);

  auto mid = sine(1000.0f, kSampleRate, kSamples, 0.25f);
  auto side = sine(1500.0f, kSampleRate, kSamples, 0.2f);
  auto left = mid;
  auto right = mid;
  for (size_t i = 0; i < left.size(); ++i) {
    left[i] += side[i];
    right[i] -= side[i];
  }
  process_stereo(imager, left, right);

  const float fundamental = std::max(projected_tone_amplitude(left, 1000.0f, kSampleRate, 0),
                                     projected_tone_amplitude(left, 1500.0f, kSampleRate, 0));
  float largest_im_product = 0.0f;
  for (const float frequency_hz : {500.0f, 2000.0f, 3000.0f, 3500.0f, 4000.0f, 4500.0f}) {
    largest_im_product =
        std::max(largest_im_product, projected_tone_amplitude(left, frequency_hz, kSampleRate, 0));
  }
  const float imd_db = 20.0f * std::log10(largest_im_product / fundamental);

  CAPTURE(fundamental, largest_im_product, imd_db);
  REQUIRE(imd_db < -80.0f);
}

TEST_CASE("MultibandImager validates configuration", "[mastering][multiband]") {
  MultibandImagerConfig config;
  config.crossover = {{1000.0f, 4000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands.resize(2);
  REQUIRE_THROWS(MultibandImager(config));

  config.crossover = {{1000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands = {{1.0f, true}, {-1.0f, true}};
  REQUIRE_THROWS_WITH(MultibandImager(config), "bands[1].width must be finite and at least 0");

  config.bands = {{1.0f, true}, {std::numeric_limits<float>::quiet_NaN(), true}};
  REQUIRE_THROWS_WITH(MultibandImager(config), "bands[1].width must be finite and at least 0");

  config.bands = {{1.0f, true}, {1.0f, true, 1.1f}};
  REQUIRE_THROWS_WITH(MultibandImager(config),
                      "bands[1].decorrelation_amount must be finite and in [0, 1]");
}

TEST_CASE("MultibandImager rejects non-finite decorrelation and preserves its configuration",
          "[mastering][multiband][validation]") {
  MultibandImagerConfig baseline;
  MultibandImager imager(baseline);
  const auto original = imager.config();

  for (const float value :
       {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity()}) {
    auto invalid = original;
    invalid.bands.front().decorrelation_amount = value;
    REQUIRE_THROWS(imager.set_config(invalid));
    CHECK(imager.config().bands.size() == original.bands.size());
    CHECK(imager.config().bands.front().width == original.bands.front().width);
    CHECK(imager.config().bands.front().decorrelation_amount ==
          original.bands.front().decorrelation_amount);
    CHECK(imager.config().bands.front().enabled == original.bands.front().enabled);
    CHECK(imager.config().bands.front().preserve_energy == original.bands.front().preserve_energy);
  }
}

TEST_CASE("MultibandImager publishes band-prefixed descriptors for every band",
          "[mastering][multiband]") {
  MultibandImagerConfig config;
  config.crossover = {{1000.0f, 4000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands.resize(3);
  MultibandImager imager(config);

  const auto descriptors = imager.parameter_descriptors();
  // Two automatable parameters (width, decorrelationAmount) per band, for all
  // three configured bands, not just band 0.
  REQUIRE(descriptors.size() == config.bands.size() * MultibandImager::kBandStride);

  for (unsigned int band = 0; band < config.bands.size(); ++band) {
    const std::string prefix = "band" + std::to_string(band) + ".";
    const auto& width = descriptors[band * MultibandImager::kBandStride + 0];
    const auto& decorrelation = descriptors[band * MultibandImager::kBandStride + 1];
    REQUIRE(width.key == prefix + "width");
    REQUIRE(decorrelation.key == prefix + "decorrelationAmount");
    // Descriptor ids must match the block layout set_parameter accepts.
    REQUIRE(width.id == band * MultibandImager::kBandStride + 0);
    REQUIRE(decorrelation.id == band * MultibandImager::kBandStride + 1);
    REQUIRE(imager.set_parameter(width.id, 1.5f));
    REQUIRE(imager.set_parameter(decorrelation.id, 0.5f));
  }
}

TEST_CASE("Crossover validates FIR linear-phase kernel size", "[mastering][multiband]") {
  REQUIRE_THROWS(Crossover({{1000.0f}, CrossoverSlope::LR4, CrossoverMode::FirLinearPhase, 128}));
  REQUIRE_THROWS(Crossover({{1000.0f}, CrossoverSlope::LR4, CrossoverMode::FirLinearPhase, 1}));
}

TEST_CASE("Crossover refuses a FIR kernel past the shared ceiling and builds one at it",
          "[mastering][multiband][size-admission]") {
  REQUIRE(kMaxFirKernelSize == 65535);
  for (const int kernel : {kMaxFirKernelSize + 2, std::numeric_limits<int>::max()}) {
    CAPTURE(kernel);
    try {
      Crossover crossover({{1000.0f}, CrossoverSlope::LR4, CrossoverMode::FirLinearPhase, kernel});
      FAIL("a kernel past the ceiling was accepted");
    } catch (const sonare::SonareException& error) {
      CHECK(error.code() == sonare::ErrorCode::InvalidParameter);
      CHECK(std::string(error.what()) == "fir_kernel_size must be an odd integer in [3, 65535]");
    }
  }
  Crossover at_ceiling(
      {{1000.0f}, CrossoverSlope::LR4, CrossoverMode::FirLinearPhase, kMaxFirKernelSize});
  at_ceiling.prepare(48000.0, 64, 1);
  CHECK(at_ceiling.latency_samples() == kMaxFirKernelSize / 2);
}

namespace {

template <typename Processor>
using ConfigOf = std::decay_t<decltype(std::declval<Processor>().config())>;

// Same band settings, re-split at @p cutoffs with a linear-phase FIR.
template <typename Config>
Config with_fir_split(Config config, std::vector<float> cutoffs, int kernel = 257) {
  config.crossover.cutoffs_hz = std::move(cutoffs);
  config.crossover.mode = CrossoverMode::FirLinearPhase;
  config.crossover.fir_kernel_size = kernel;
  config.bands.resize(config.crossover.cutoffs_hz.size() + 1, config.bands.front());
  return config;
}

template <typename Processor>
std::vector<float> render_stereo_blocks(Processor& processor) {
  constexpr int kFrames = 4096;
  constexpr int kBlock = 128;
  std::vector<float> left(kFrames);
  std::vector<float> right(kFrames);
  for (int i = 0; i < kFrames; ++i) {
    left[static_cast<size_t>(i)] = 0.1f * std::sin(0.131f * i) + 0.05f * std::cos(0.017f * i);
    right[static_cast<size_t>(i)] = 0.08f * std::sin(0.071f * i + 0.4f);
  }
  for (int start = 0; start < kFrames; start += kBlock) {
    float* planes[] = {left.data() + start, right.data() + start};
    processor.process(planes, 2, kBlock);
  }
  left.insert(left.end(), right.begin(), right.end());
  return left;
}

}  // namespace

TEMPLATE_TEST_CASE("Multiband setters adopt the crossover whatever the prepare state",
                   "[mastering][multiband]", MultibandCompressor, MultibandSaturation,
                   MultibandLimiter, MultibandExpander, MultibandDynamicEq, MultibandImager) {
  using Config = ConfigOf<TestType>;
  const Config three = with_fir_split(Config{}, {600.0f, 4000.0f});

  TestType constructed(three);
  constructed.prepare(48000.0, 128, 2);
  const std::vector<float> expected = render_stereo_blocks(constructed);
  REQUIRE(constructed.latency_samples() >= 128);

  SECTION("set before prepare") {
    TestType configured;
    configured.set_config(three);
    configured.prepare(48000.0, 128, 2);
    CHECK(configured.latency_samples() == constructed.latency_samples());
    CHECK(render_stereo_blocks(configured) == expected);
  }

  SECTION("set after prepare") {
    TestType configured;
    configured.prepare(48000.0, 128, 2);
    configured.set_config(three);
    configured.reset();
    CHECK(configured.latency_samples() == constructed.latency_samples());
    CHECK(render_stereo_blocks(configured) == expected);
  }

  SECTION("band count grows and shrinks with the split") {
    for (const std::vector<float>& cutoffs :
         {std::vector<float>{300.0f, 1500.0f, 6000.0f}, std::vector<float>{2000.0f}}) {
      const Config changed = with_fir_split(Config{}, cutoffs);
      TestType fresh(changed);
      fresh.prepare(48000.0, 128, 2);
      TestType moved(three);
      moved.prepare(48000.0, 128, 2);
      moved.set_config(changed);
      moved.reset();
      CAPTURE(cutoffs.size());
      CHECK(moved.config().bands.size() == cutoffs.size() + 1);
      CHECK(moved.latency_samples() == fresh.latency_samples());
      CHECK(render_stereo_blocks(moved) == render_stereo_blocks(fresh));
    }
  }
}

TEST_CASE("MultibandImager decorrelation keeps its phase anchors in Hz at every rate",
          "[mastering][multiband]") {
  // Each first-order stage's -90 degree point, in Hz.
  constexpr double kAnchorsHz[] = {3133.0, 17645.0, 5443.0, 15626.0};
  const auto render = [](int rate, float decorrelation, double tone_hz) {
    MultibandImagerConfig config;
    config.crossover = {{1000.0f}, CrossoverSlope::LR2, CrossoverMode::LinkwitzRiley};
    config.bands = {{2.0f, true, decorrelation, false}, {2.0f, true, decorrelation, false}};
    MultibandImager imager(config);
    imager.prepare(rate, rate);
    // Pure side: the decorrelated path is the all-pass cascade of the plain one.
    auto left = sine(static_cast<float>(tone_hz), rate, rate, 0.2f);
    auto right = left;
    for (auto& x : right) x = -x;
    process_stereo(imager, left, right);
    std::complex<double> sum{0.0, 0.0};
    const size_t start = left.size() / 2;
    for (size_t n = start; n < left.size(); ++n) {
      const double phase = -kTwoPiD * tone_hz * static_cast<double>(n) / rate;
      sum += static_cast<double>(left[n]) * std::complex<double>(std::cos(phase), std::sin(phase));
    }
    return sum;
  };
  for (const int rate : {44100, 48000, 96000}) {
    for (const double tone_hz : {700.0, 2500.0, 6000.0, 12000.0}) {
      double expected = 0.0;
      for (const double anchor : kAnchorsHz) {
        const double corner = std::min(anchor, 0.49 * rate);
        expected -= 2.0 * std::atan(std::tan(0.5 * kTwoPiD * tone_hz / rate) /
                                    std::tan(0.5 * kTwoPiD * corner / rate));
      }
      const std::complex<double> ratio = render(rate, 1.0f, tone_hz) / render(rate, 0.0f, tone_hz);
      const double error = std::arg(ratio * std::polar(1.0, -expected));
      INFO("rate " << rate << ", tone " << tone_hz << " Hz, phase error " << error << " rad");
      REQUIRE(std::abs(error) < 0.02);
      REQUIRE(std::abs(std::abs(ratio) - 1.0) < 0.01);
    }
  }
}

namespace {

// An identical config applied mid-stream, against a copy that never sees it.
template <typename Processor>
float reapply_divergence(const ConfigOf<Processor>& config) {
  return sonare::test::divergence_after(
      [&] {
        auto processor = std::make_unique<Processor>(config);
        processor->prepare(48000.0, 256, 2);
        return processor;
      },
      [&](Processor& processor) { processor.set_config(config); });
}

}  // namespace

TEMPLATE_TEST_CASE("Re-applying a multiband config keeps every band's running state",
                   "[mastering][multiband]", MultibandCompressor, MultibandSaturation,
                   MultibandLimiter, MultibandExpander, MultibandDynamicEq, MultibandImager) {
  using Config = ConfigOf<TestType>;
  // Each band given state a reset would lose: lookahead buffers, oversampler
  // history, detector filters, decorrelation stages.
  Config config{};
  if constexpr (std::is_same_v<TestType, MultibandImager>) {
    for (auto& band : config.bands) {
      band.width = 1.5f;
      band.decorrelation_amount = 0.5f;
    }
  } else if constexpr (std::is_same_v<TestType, MultibandLimiter>) {
    for (auto& band : config.bands) band = {-12.0f, 1.0f, 50.0f};
  } else if constexpr (std::is_same_v<TestType, MultibandSaturation>) {
    for (auto& band : config.bands) band = {6.0f, 1.0f, 0.0f, true, SaturationType::Tube};
  } else if constexpr (std::is_same_v<TestType, MultibandDynamicEq>) {
    sonare::mastering::eq::DynamicEqBand band;
    band.frequency_hz = 300.0f;
    band.threshold_db = -40.0f;
    band.enabled = true;
    for (auto& bands : config.bands) bands = {band};
  }
  REQUIRE(reapply_divergence<TestType>(config) == 0.0f);
}

TEST_CASE("Changing one multiband band leaves the other bands' processors alone",
          "[mastering][multiband]") {
  // The low band's output is the same whether or not the high band's drive moves:
  // a 110 Hz tone sits wholly below a 2 kHz split.
  MultibandSaturationConfig config;
  config.crossover = {{2000.0f}, CrossoverSlope::LR4, CrossoverMode::LinkwitzRiley};
  config.bands = {{6.0f, 1.0f, 0.0f, true, SaturationType::Tube},
                  {6.0f, 1.0f, 0.0f, true, SaturationType::Tube}};
  MultibandSaturationConfig changed = config;
  changed.bands[1].drive_db = 12.0f;
  const auto make = [&] {
    auto processor = std::make_unique<MultibandSaturation>(config);
    processor->prepare(48000.0, 256, 2);
    return processor;
  };
  // Silence above the split: only the untouched low band carries signal.
  const auto render = [&](bool touch) {
    auto processor = make();
    std::vector<float> out;
    for (int b = 0; b < 40; ++b) {
      if (touch && b == 20) processor->set_config(changed);
      std::vector<float> left(256);
      for (int i = 0; i < 256; ++i) {
        left[static_cast<size_t>(i)] =
            0.3f * static_cast<float>(std::sin(kTwoPiD * 110.0 * (b * 256 + i) / 48000.0));
      }
      std::vector<float> right = left;
      process_stereo(*processor, left, right);
      if (b >= 20) out.insert(out.end(), left.begin(), left.end());
    }
    return out;
  };
  const auto control = render(false);
  const auto touched = render(true);
  // The high band rebuilt from silence and still sees only the split's leakage.
  REQUIRE(sonare::test::max_abs_difference(control, touched) < 1.0e-3f);
}

TEST_CASE("MultibandSaturation output gain keeps same-band history",
          "[mastering][multiband][config-history][boundary]") {
  for (const int sample_rate : {44100, 48000, 96000}) {
    for (const SaturationType type : {SaturationType::Tube, SaturationType::Tape}) {
      for (const float mix : {0.0f, 1.0f}) {
        const auto render = [&](bool use_config) {
          MultibandSaturationConfig config;
          config.crossover.cutoffs_hz.clear();
          config.bands = {{6.0f, mix, 0.0f, true, type}};
          auto changed = config;
          changed.bands[0].output_gain_db = -6.0f;
          MultibandSaturation processor(config);
          processor.prepare(static_cast<double>(sample_rate), 256, 1);
          std::vector<float> output;
          for (int block = 0; block < 40; ++block) {
            if (block == 24) {
              if (use_config) {
                processor.set_config(changed);
              } else {
                REQUIRE(processor.set_parameter(2, -6.0f));
              }
            }
            std::vector<float> samples(256);
            for (int i = 0; i < 256; ++i) {
              const int sample = block * 256 + i;
              samples[static_cast<size_t>(i)] =
                  0.2f * static_cast<float>(std::sin(kTwoPiD * 1000.0 * sample / sample_rate)) +
                  0.05f * static_cast<float>(std::cos(kTwoPiD * 137.0 * sample / sample_rate));
            }
            float* channels[] = {samples.data()};
            processor.process(channels, 1, 256);
            if (block >= 24) output.insert(output.end(), samples.begin(), samples.end());
          }
          return output;
        };

        const auto config_path = render(true);
        const auto scalar_path = render(false);
        const float peak =
            *std::max_element(scalar_path.begin(), scalar_path.end(),
                              [](float a, float b) { return std::abs(a) < std::abs(b); });
        CAPTURE(sample_rate, type == SaturationType::Tape ? "tape" : "tube", mix);
        REQUIRE(std::abs(peak) > 1.0e-3f);
        REQUIRE(sonare::test::max_abs_difference(config_path, scalar_path) < 1.0e-6f);
      }
    }
  }
}

TEMPLATE_TEST_CASE("A multiband dynamics processor leaves the excluded plane out of every band",
                   "[mastering][multiband]", MultibandCompressor, MultibandLimiter,
                   MultibandExpander, MultibandDynamicEq) {
  using Config = ConfigOf<TestType>;
  Config config{};
  if constexpr (std::is_same_v<TestType, MultibandDynamicEq>) {
    sonare::mastering::eq::DynamicEqBand band;
    band.frequency_hz = 60.0f;
    band.threshold_db = -40.0f;
    band.ratio = 4.0f;
    band.range_db = -12.0f;
    band.enabled = true;
    config.bands.front() = {band};
  }
  REQUIRE(sonare::test::excluded_plane_influence([&] {
            auto processor = std::make_unique<TestType>(config);
            processor->prepare(48000.0, 256, 6);
            return processor;
          }) == 0.0f);
}

namespace {

/// @brief Drives @p processor with two unrelated tones, applies @p take_out, feeds one second
///        of silence, applies @p put_back, and returns the peak of the next 2048 silent samples.
template <typename Processor, typename TakeOut, typename PutBack>
float multiband_peak_after_reengage(Processor& processor, TakeOut take_out, PutBack put_back) {
  std::vector<float> left(4800);
  std::vector<float> right(4800);
  for (size_t i = 0; i < left.size(); ++i) {
    left[i] = 0.7f * static_cast<float>(std::sin(0.031 * static_cast<double>(i)));
    right[i] = 0.7f * static_cast<float>(std::sin(0.193 * static_cast<double>(i) + 1.0));
  }
  float* channels[] = {left.data(), right.data()};
  processor.process(channels, 2, 4800);
  take_out();
  for (int block = 0; block < 10; ++block) {
    std::fill(left.begin(), left.end(), 0.0f);
    std::fill(right.begin(), right.end(), 0.0f);
    processor.process(channels, 2, 4800);
  }
  put_back();
  std::fill(left.begin(), left.end(), 0.0f);
  std::fill(right.begin(), right.end(), 0.0f);
  processor.process(channels, 2, 2048);
  float peak = 0.0f;
  for (size_t i = 0; i < 2048; ++i)
    peak = std::max({peak, std::fabs(left[i]), std::fabs(right[i])});
  return peak;
}

}  // namespace

TEST_CASE("Multiband imager decorrelation switched back in starts from rest",
          "[mastering][multiband]") {
  MultibandImagerConfig config;
  for (auto& band : config.bands) {
    band.width = 1.5f;
    band.decorrelation_amount = 0.8f;
  }
  MultibandImager imager(config);
  imager.prepare(48000.0, 4800);
  const auto set_decorrelation = [&](float amount) {
    for (unsigned int band = 0; band < config.bands.size(); ++band) {
      REQUIRE(imager.set_parameter(band * MultibandImager::kBandStride + 1, amount));
    }
  };
  // The crossover rings out over the silent second; only a frozen allpass could exceed this.
  REQUIRE(multiband_peak_after_reengage(
              imager, [&] { set_decorrelation(0.0f); }, [&] { set_decorrelation(0.8f); }) <
          1.0e-7f);
}

TEST_CASE("Multiband imager live parameters refuse out-of-domain values",
          "[mastering][multiband][live_domain]") {
  MultibandImagerConfig config;
  for (auto& band : config.bands) {
    band.width = 1.25f;
    band.decorrelation_amount = 0.5f;
  }
  struct Row {
    unsigned int field;
    float refused;
    float accepted;
  };
  const Row rows[] = {
      {0, -0.0625f, 0.0f}, {1, -0.0625f, 0.0f}, {1, 1.0625f, 1.0f}, {0, 4.0f, 4.0f}};
  for (const Row& row : rows) {
    INFO("field " << row.field << " refused " << row.refused);
    MultibandImager imager(config);
    imager.prepare(48000.0, 512);
    if (row.refused != row.accepted) {
      REQUIRE_FALSE(imager.set_parameter(row.field, row.refused));
      REQUIRE(imager.config().bands[0].width == 1.25f);
      REQUIRE(imager.config().bands[0].decorrelation_amount == 0.5f);
    }
    REQUIRE(imager.set_parameter(row.field, row.accepted));
    const auto& band = imager.config().bands[0];
    REQUIRE((row.field == 0 ? band.width : band.decorrelation_amount) == row.accepted);
  }
}

TEST_CASE("Multiband saturation mix refuses out-of-domain values for every algorithm",
          "[mastering][multiband][live_domain]") {
  for (const SaturationType type : {SaturationType::SoftClip, SaturationType::Tube,
                                    SaturationType::Exciter, SaturationType::Tape}) {
    INFO("type " << static_cast<int>(type));
    MultibandSaturationConfig config;
    config.bands.front() = {6.0f, 0.5f, 0.0f, true, type};
    MultibandSaturation saturation(config);
    saturation.prepare(48000.0, 512);
    for (const float refused : {-0.0625f, 1.0625f}) {
      REQUIRE_FALSE(saturation.set_parameter(1, refused));
      REQUIRE(saturation.config().bands.front().mix == 0.5f);
    }
    for (const float accepted : {0.0f, 1.0f}) {
      REQUIRE(saturation.set_parameter(1, accepted));
      REQUIRE(saturation.config().bands.front().mix == accepted);
    }
  }
}

TEMPLATE_TEST_CASE("Multiband prepare refused above Nyquist leaves the prior prepared state",
                   "[mastering][multiband][prepare_atomic]", MultibandCompressor,
                   MultibandDynamicEq, MultibandExpander, MultibandImager, MultibandLimiter,
                   MultibandSaturation, sonare::mastering::saturation::MultibandExciter) {
  constexpr int kBlock = 256;
  const std::vector<float> input = sine(440.0f, 48000, kBlock, 0.5f);

  // A first prepare that is refused leaves process() refusing as unprepared.
  TestType never_prepared;
  REQUIRE_THROWS(never_prepared.prepare(3000.0, kBlock));
  std::vector<float> scratch = input;
  float* scratch_channel = scratch.data();
  REQUIRE_THROWS(never_prepared.process(&scratch_channel, 1, kBlock));

  // A refused re-prepare keeps the 48 kHz state: output matches an untouched twin.
  TestType refused;
  TestType twin;
  refused.prepare(48000.0, kBlock);
  twin.prepare(48000.0, kBlock);
  REQUIRE_THROWS(refused.prepare(3000.0, kBlock / 2));
  std::vector<float> a = input;
  std::vector<float> b = input;
  float* a_channel = a.data();
  float* b_channel = b.data();
  refused.process(&a_channel, 1, kBlock);
  twin.process(&b_channel, 1, kBlock);
  REQUIRE(a == b);
  std::vector<float> oversized(static_cast<size_t>(kBlock) * 2, 0.1f);
  float* oversized_channel = oversized.data();
  REQUIRE_THROWS(refused.process(&oversized_channel, 1, kBlock * 2));
}
