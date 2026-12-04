#include "metering/stereo.h"

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <cmath>
#include <limits>
#include <memory>
#include <type_traits>
#include <vector>

#include "mastering/stereo/auto_pan.h"
#include "mastering/stereo/binaural_panner.h"
#include "mastering/stereo/haas_enhancer.h"
#include "mastering/stereo/imager.h"
#include "mastering/stereo/mid_side.h"
#include "mastering/stereo/mono_compat_check.h"
#include "mastering/stereo/mono_maker.h"
#include "mastering/stereo/phase_align.h"
#include "mastering/stereo/stereo_balance.h"
#include "support/audio_fixtures.h"
#include "util/constants.h"
#include "util/exception.h"

using Catch::Matchers::WithinAbs;
using namespace sonare::mastering::stereo;
using sonare::constants::kPi;

namespace {
using sonare::test::generate_sine_samples;
using sonare::test::process_stereo;
using sonare::test::rms_tail;

std::vector<float> side_signal(const std::vector<float>& left, const std::vector<float>& right) {
  std::vector<float> side(left.size());
  for (size_t i = 0; i < left.size(); ++i) {
    side[i] = 0.5f * (left[i] - right[i]);
  }
  return side;
}

float stereo_rms_tail(const std::vector<float>& left, const std::vector<float>& right,
                      size_t skip) {
  double sum = 0.0;
  size_t count = 0;
  for (size_t i = std::min(skip, left.size()); i < left.size() && i < right.size(); ++i) {
    sum +=
        0.5 * (static_cast<double>(left[i]) * left[i] + static_cast<double>(right[i]) * right[i]);
    ++count;
  }
  return count == 0 ? 0.0f : static_cast<float>(std::sqrt(sum / static_cast<double>(count)));
}

float projected_amplitude(const std::vector<float>& samples, float frequency_hz, int sample_rate) {
  double sin_sum = 0.0;
  double cos_sum = 0.0;
  for (size_t i = 0; i < samples.size(); ++i) {
    const double phase =
        2.0 * static_cast<double>(kPi) * frequency_hz * static_cast<double>(i) / sample_rate;
    sin_sum += static_cast<double>(samples[i]) * std::sin(phase);
    cos_sum += static_cast<double>(samples[i]) * std::cos(phase);
  }
  return samples.empty()
             ? 0.0f
             : static_cast<float>(2.0 * std::sqrt(sin_sum * sin_sum + cos_sum * cos_sum) /
                                  static_cast<double>(samples.size()));
}

}  // namespace

TEST_CASE("MidSide encode and decode round-trips stereo buffers", "[mastering][stereo]") {
  std::vector<float> left = {1.0f, 0.25f, -0.5f, 0.0f};
  std::vector<float> right = {0.25f, -0.75f, -0.5f, 1.0f};
  std::vector<float> mid(left.size());
  std::vector<float> side(left.size());
  std::vector<float> decoded_left(left.size());
  std::vector<float> decoded_right(left.size());

  encode_buffer(left.data(), right.data(), mid.data(), side.data(), left.size());
  decode_buffer(mid.data(), side.data(), decoded_left.data(), decoded_right.data(), left.size());

  for (size_t i = 0; i < left.size(); ++i) {
    REQUIRE_THAT(decoded_left[i], WithinAbs(left[i], 0.000001f));
    REQUIRE_THAT(decoded_right[i], WithinAbs(right[i], 0.000001f));
  }
}

TEST_CASE("MidSide encode preserves total energy (AES convention)", "[mastering][stereo]") {
  // A pair of decorrelated sines (different frequency + amplitude per channel)
  // exercises both the sum (mid) and difference (side) paths.
  constexpr int kSampleRate = 48000;
  constexpr int kSamples = 4096;
  auto left = generate_sine_samples(440.0f, kSampleRate, kSamples, 0.42f);
  auto right = generate_sine_samples(660.0f, kSampleRate, kSamples, 0.17f);
  // Inject a phase offset on right to create non-trivial side content.
  for (int i = 0; i < kSamples; ++i) {
    right[static_cast<size_t>(i)] +=
        0.11f * static_cast<float>(std::cos(2.0 * kPi * 880.0 * i / kSampleRate));
  }

  std::vector<float> mid(left.size());
  std::vector<float> side(left.size());
  encode_buffer(left.data(), right.data(), mid.data(), side.data(), left.size());

  double lr_energy = 0.0;
  double ms_energy = 0.0;
  for (size_t i = 0; i < left.size(); ++i) {
    lr_energy += static_cast<double>(left[i]) * left[i] + static_cast<double>(right[i]) * right[i];
    ms_energy += static_cast<double>(mid[i]) * mid[i] + static_cast<double>(side[i]) * side[i];
  }

  // Energy preservation: M^2 + S^2 == L^2 + R^2 within float round-off.
  REQUIRE(lr_energy > 0.0);
  const double ratio_db = 10.0 * std::log10(ms_energy / lr_energy);
  REQUIRE(std::abs(ratio_db) < 0.05);  // tighter than 0.1 dB target
}

TEST_CASE("MidSide buffer roundtrip is bit-near-exact", "[mastering][stereo]") {
  // Stress the round-trip with a longer, mixed signal.
  constexpr int kSampleRate = 48000;
  constexpr int kSamples = 2048;
  auto left = generate_sine_samples(523.25f, kSampleRate, kSamples, 0.31f);
  auto right = generate_sine_samples(783.99f, kSampleRate, kSamples, 0.27f);
  const auto original_left = left;
  const auto original_right = right;

  std::vector<float> mid(left.size());
  std::vector<float> side(left.size());
  encode_buffer(left.data(), right.data(), mid.data(), side.data(), left.size());
  decode_buffer(mid.data(), side.data(), left.data(), right.data(), left.size());

  for (size_t i = 0; i < left.size(); ++i) {
    REQUIRE_THAT(left[i], WithinAbs(original_left[i], 1.0e-6f));
    REQUIRE_THAT(right[i], WithinAbs(original_right[i], 1.0e-6f));
  }
}

TEST_CASE("MidSide preserves loudness when side gain is applied", "[mastering][stereo]") {
  // Real-world scenario: encode -> apply +6 dB to side -> decode. With the
  // energy-preserving convention the predicted L/R energy after a +g_side dB
  // boost equals 0.5 * (1 + g_side^2) * (L^2 + R^2) for an uncorrelated pair,
  // and matches the analytic expression exactly for a mid+side decomposition.
  constexpr int kSampleRate = 48000;
  constexpr int kSamples = 4096;
  auto left = generate_sine_samples(330.0f, kSampleRate, kSamples, 0.22f);
  auto right = generate_sine_samples(495.0f, kSampleRate, kSamples, 0.14f);

  std::vector<float> mid(left.size());
  std::vector<float> side(left.size());
  encode_buffer(left.data(), right.data(), mid.data(), side.data(), left.size());

  // Energy in M and S separately before gain.
  double pre_mid = 0.0;
  double pre_side = 0.0;
  for (size_t i = 0; i < mid.size(); ++i) {
    pre_mid += static_cast<double>(mid[i]) * mid[i];
    pre_side += static_cast<double>(side[i]) * side[i];
  }

  // Apply +6 dB to side only (linear gain 2.0).
  constexpr float kSideGain = 2.0f;
  for (size_t i = 0; i < side.size(); ++i) {
    side[i] *= kSideGain;
  }

  std::vector<float> out_left(left.size());
  std::vector<float> out_right(left.size());
  decode_buffer(mid.data(), side.data(), out_left.data(), out_right.data(), left.size());

  double post_energy = 0.0;
  for (size_t i = 0; i < out_left.size(); ++i) {
    post_energy += static_cast<double>(out_left[i]) * out_left[i] +
                   static_cast<double>(out_right[i]) * out_right[i];
  }
  // Predicted energy: pre_mid + kSideGain^2 * pre_side (since decode is
  // unitary up to round-off and total energy equals M^2 + S^2).
  const double predicted =
      pre_mid + static_cast<double>(kSideGain) * static_cast<double>(kSideGain) * pre_side;
  REQUIRE(predicted > 0.0);
  const double err_db = 10.0 * std::log10(post_energy / predicted);
  REQUIRE(std::abs(err_db) < 0.05);  // within 0.05 dB
}

TEST_CASE("Imager increases and collapses stereo width", "[mastering][stereo]") {
  auto mid = generate_sine_samples(1000.0f, 48000, 48000, 0.25f);
  auto side = generate_sine_samples(1500.0f, 48000, 48000, 0.25f);
  auto left = mid;
  auto right = mid;
  for (size_t i = 0; i < left.size(); ++i) {
    left[i] += side[i];
    right[i] -= side[i];
  }
  const float side_before = rms_tail(side_signal(left, right), 4096);
  const float energy_before = stereo_rms_tail(left, right, 4096);

  Imager wide({2.0f, 0.0f});
  wide.prepare(48000.0, 1024);
  process_stereo(wide, left, right);
  REQUIRE(rms_tail(side_signal(left, right), 4096) > side_before * 1.25f);
  REQUIRE(stereo_rms_tail(left, right, 4096) > energy_before * 0.98f);
  REQUIRE(stereo_rms_tail(left, right, 4096) < energy_before * 1.02f);

  Imager mono({0.0f, 0.0f});
  mono.prepare(48000.0, 1024);
  process_stereo(mono, left, right);
  REQUIRE(rms_tail(side_signal(left, right), 4096) < 0.000001f);
}

TEST_CASE("Imager preserves energy when narrowing", "[mastering][stereo]") {
  // preserve_energy used to gate on width > 1 only, so narrowing (width < 1)
  // shrank the side and dropped total energy uncompensated. It must now hold
  // total energy roughly constant for any width != 1.
  auto mid = generate_sine_samples(1000.0f, 48000, 48000, 0.2f);
  auto side = generate_sine_samples(1500.0f, 48000, 48000, 0.2f);
  auto left = mid;
  auto right = mid;
  for (size_t i = 0; i < left.size(); ++i) {
    left[i] += side[i];
    right[i] -= side[i];
  }
  const float side_before = rms_tail(side_signal(left, right), 4096);
  const float energy_before = stereo_rms_tail(left, right, 4096);

  Imager narrow({0.5f, 0.0f, 0.0f, true});  // width < 1, preserve_energy = true
  narrow.prepare(48000.0, 1024);
  process_stereo(narrow, left, right);

  // The side genuinely narrowed, yet total energy is preserved.
  REQUIRE(rms_tail(side_signal(left, right), 4096) < side_before);
  REQUIRE(stereo_rms_tail(left, right, 4096) > energy_before * 0.97f);
  REQUIRE(stereo_rms_tail(left, right, 4096) < energy_before * 1.03f);
}

TEST_CASE("Imager constant-power compensation does not create two-tone intermodulation",
          "[mastering][stereo]") {
  constexpr int kSampleRate = 48000;
  constexpr int kSamples = 96000;
  auto mid = generate_sine_samples(1000.0f, kSampleRate, kSamples, 0.25f);
  auto side = generate_sine_samples(1500.0f, kSampleRate, kSamples, 0.2f);
  auto left = mid;
  auto right = mid;
  for (size_t i = 0; i < left.size(); ++i) {
    left[i] += side[i];
    right[i] -= side[i];
  }

  Imager imager({1.3f, 0.0f, 0.0f, true});
  imager.prepare(kSampleRate, kSamples);
  process_stereo(imager, left, right);

  const float fundamental = std::max(projected_amplitude(left, 1000.0f, kSampleRate),
                                     projected_amplitude(left, 1500.0f, kSampleRate));
  float largest_im_product = 0.0f;
  for (const float frequency_hz : {500.0f, 2000.0f, 3000.0f, 3500.0f, 4000.0f, 4500.0f}) {
    largest_im_product =
        std::max(largest_im_product, projected_amplitude(left, frequency_hz, kSampleRate));
  }
  const float imd_db = 20.0f * std::log10(largest_im_product / fundamental);

  CAPTURE(fundamental, largest_im_product, imd_db);
  REQUIRE(imd_db < -80.0f);
}

TEST_CASE("Imager decorrelates widened side signal", "[mastering][stereo]") {
  auto left = generate_sine_samples(1000.0f, 48000, 48000, 0.25f);
  auto right = generate_sine_samples(1000.0f, 48000, 48000, -0.25f);

  Imager dry({1.5f, 0.0f, 0.0f, false});
  Imager decorated({1.5f, 0.0f, 1.0f, false});
  dry.prepare(48000.0, 1024);
  decorated.prepare(48000.0, 1024);

  auto dry_left = left;
  auto dry_right = right;
  process_stereo(dry, dry_left, dry_right);
  process_stereo(decorated, left, right);

  REQUIRE(rms_tail(side_signal(left, right), 4096) >
          rms_tail(side_signal(dry_left, dry_right), 4096) * 0.85f);
  REQUIRE(std::abs(left[4096] - dry_left[4096]) > 0.001f);
}

TEST_CASE("Imager decorrelator stays stable across sample rates", "[mastering][stereo]") {
  // The allpass break frequencies are anchored at the historical 48 kHz tuning
  // and re-derived per rate (clamped below Nyquist), so the decorrelation path
  // must stay finite and energy-sane even at extreme sample rates where the
  // upper anchors exceed Nyquist.
  for (double sr : {8000.0, 44100.0, 96000.0, 192000.0}) {
    const int n = static_cast<int>(sr);
    auto left = generate_sine_samples(440.0f, static_cast<int>(sr), n, 0.25f);
    auto right = generate_sine_samples(440.0f, static_cast<int>(sr), n, -0.25f);

    Imager imager({1.5f, 0.0f, 1.0f, false});
    imager.prepare(sr, 1024);
    process_stereo(imager, left, right);

    bool all_finite = true;
    for (int i = 0; i < n; ++i) {
      all_finite = all_finite && std::isfinite(left[static_cast<size_t>(i)]) &&
                   std::isfinite(right[static_cast<size_t>(i)]);
    }
    REQUIRE(all_finite);
    REQUIRE(stereo_rms_tail(left, right, 4096) > 0.0f);
  }
}

TEST_CASE("Imager validates width", "[mastering][stereo]") {
  REQUIRE_THROWS(Imager({-1.0f, 0.0f}));
  REQUIRE_THROWS(Imager({std::numeric_limits<float>::quiet_NaN(), 0.0f}));
  REQUIRE_THROWS(Imager({1.0f, 0.0f, 1.1f}));
}

TEST_CASE("MonoMaker collapses low-frequency side while preserving high-frequency width",
          "[mastering][stereo]") {
  auto left = generate_sine_samples(20.0f, 48000, 48000, 0.3f);
  auto right = generate_sine_samples(20.0f, 48000, 48000, 0.1f);

  MonoMaker mono_maker({1.0f});
  mono_maker.prepare(48000.0, 1024);
  process_stereo(mono_maker, left, right);

  REQUIRE(rms_tail(side_signal(left, right), 4096) < 0.005f);

  left = generate_sine_samples(2000.0f, 48000, 48000, 0.3f);
  right = generate_sine_samples(2000.0f, 48000, 48000, 0.1f);
  const float side_before = rms_tail(side_signal(left, right), 4096);
  mono_maker.reset();
  process_stereo(mono_maker, left, right);
  REQUIRE(rms_tail(side_signal(left, right), 4096) > side_before * 0.9f);
}

TEST_CASE("MonoMaker validates amount", "[mastering][stereo]") {
  REQUIRE_THROWS(MonoMaker({-0.1f}));
  REQUIRE_THROWS(MonoMaker({1.1f}));
  REQUIRE_THROWS(MonoMaker({1.0f, 0.0f}));
}

TEST_CASE("StereoBalance attenuates the opposite side", "[mastering][stereo]") {
  std::vector<float> left(48000, 0.5f);
  std::vector<float> right(48000, 0.5f);
  const float left_before = rms_tail(left, 0);
  const float right_before = rms_tail(right, 0);

  StereoBalance balance({0.5f, false});
  balance.prepare(48000.0, 1024);
  process_stereo(balance, left, right);

  REQUIRE(rms_tail(left, 0) < left_before * 0.55f);
  REQUIRE(rms_tail(right, 0) == right_before);
}

TEST_CASE("StereoBalance validates balance", "[mastering][stereo]") {
  REQUIRE_THROWS(StereoBalance({-1.1f, true}));
  REQUIRE_THROWS(StereoBalance({1.1f, true}));
}

TEST_CASE("AutoPan modulates stereo gains over time", "[mastering][stereo]") {
  std::vector<float> left(1000, 1.0f);
  std::vector<float> right(1000, 1.0f);

  AutoPan pan({1.0f, 1.0f, 0.0f});
  pan.prepare(1000.0, 1000);
  process_stereo(pan, left, right);

  // The LFO starts centered, where a centre-unity panner is a pass-through, and
  // reaches hard right a quarter cycle in — where the near channel carries the
  // pair's whole energy at sqrt(2).
  REQUIRE_THAT(left[0], WithinAbs(1.0f, 0.0001f));
  REQUIRE_THAT(right[0], WithinAbs(1.0f, 0.0001f));
  REQUIRE(left[250] < 0.01f);
  REQUIRE_THAT(right[250], WithinAbs(sonare::constants::kSqrt2, 0.001f));
}

TEST_CASE("AutoPan at zero depth passes the input through", "[mastering][stereo]") {
  const std::vector<float> source = generate_sine_samples(220.0f, 1000, 1000, 0.5f);
  std::vector<float> left = source;
  std::vector<float> right = source;

  AutoPan pan({1.0f, 0.0f, 0.0f});
  pan.prepare(1000.0, 1000);
  process_stereo(pan, left, right);

  for (size_t i = 0; i < source.size(); ++i) {
    REQUIRE_THAT(left[i], WithinAbs(source[i], 1e-6f));
    REQUIRE_THAT(right[i], WithinAbs(source[i], 1e-6f));
  }
}

TEST_CASE("AutoPan holds total stereo energy across an LFO cycle", "[mastering][stereo]") {
  // A steady signal on both channels: the panner moves the image without
  // changing how much energy the pair carries, so merely inserting it costs
  // nothing. A raw constant-power law would read 1.0 here instead of 2.0 — a
  // flat 3 dB of insertion loss.
  std::vector<float> left(1000, 1.0f);
  std::vector<float> right(1000, 1.0f);

  AutoPan pan({1.0f, 1.0f, 0.0f});
  pan.prepare(1000.0, 1000);
  process_stereo(pan, left, right);

  for (size_t i = 0; i < left.size(); ++i) {
    REQUIRE_THAT(left[i] * left[i] + right[i] * right[i], WithinAbs(2.0f, 0.001f));
  }
}

TEST_CASE("AutoPan validates configuration", "[mastering][stereo]") {
  REQUIRE_THROWS(AutoPan({-1.0f, 1.0f, 0.0f}));
  REQUIRE_THROWS(AutoPan({1.0f, 1.1f, 0.0f}));
}

TEST_CASE("HaasEnhancer delays one side from the opposite channel", "[mastering][stereo]") {
  std::vector<float> left = {1.0f, 0.0f, 0.0f, 0.0f};
  std::vector<float> right(4, 0.0f);

  HaasEnhancer haas({0.125f, 1.0f, true});
  haas.prepare(8000.0, 4);
  process_stereo(haas, left, right);

  REQUIRE(haas.delay_samples() == 1);
  REQUIRE(haas.tail_samples() == 1);
  REQUIRE_THAT(right[0], WithinAbs(0.0f, 0.000001f));
  REQUIRE_THAT(right[1], WithinAbs(1.0f, 0.000001f));
}

TEST_CASE("HaasEnhancer tail follows wet prepared delay and reprepare",
          "[mastering][stereo][tail]") {
  HaasEnhancer haas({1000.0f, 0.0f, true});
  REQUIRE(haas.tail_samples() == 0);

  haas.prepare(8000.0, 64);
  REQUIRE(haas.delay_samples() == 8000);
  REQUIRE(haas.tail_samples() == 0);

  haas.set_config({1000.0f, 1.0f, true});
  REQUIRE(haas.tail_samples() == 8000);
  std::vector<float> left(static_cast<size_t>(haas.tail_samples() + 2), 0.0f);
  std::vector<float> right(left.size(), 0.0f);
  left[0] = 1.0f;
  process_stereo(haas, left, right);
  REQUIRE_THAT(right[8000], WithinAbs(1.0f, 0.000001f));
  REQUIRE_THAT(right[8001], WithinAbs(0.0f, 0.000001f));

  haas.prepare(16000.0, 64);
  REQUIRE(haas.delay_samples() == 16000);
  REQUIRE(haas.tail_samples() == 16000);
}

TEST_CASE("HaasEnhancer validates configuration", "[mastering][stereo]") {
  REQUIRE_THROWS(HaasEnhancer({-1.0f, 1.0f, true}));
  REQUIRE_THROWS(HaasEnhancer({1.0f, 1.5f, true}));
  REQUIRE_THROWS(HaasEnhancer({std::numeric_limits<float>::quiet_NaN(), 1.0f, true}));
  REQUIRE_THROWS(HaasEnhancer({1.0f, std::numeric_limits<float>::infinity(), true}));

  HaasEnhancer haas;
  REQUIRE_FALSE(haas.set_parameter(0, std::numeric_limits<float>::quiet_NaN()));
  REQUIRE_FALSE(haas.set_parameter(1, std::numeric_limits<float>::infinity()));
  REQUIRE_FALSE(haas.set_parameter(0, 1001.0f));
  REQUIRE_THROWS(haas.prepare(std::numeric_limits<double>::infinity(), 64));
  REQUIRE_THROWS(haas.prepare(1.0e300, 64));
}

TEST_CASE("PhaseAlign delays the selected channel by integer samples", "[mastering][stereo]") {
  std::vector<float> left(5, 0.0f);
  std::vector<float> right = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f};

  PhaseAlign align({2, true});
  align.prepare(48000.0, 5);
  process_stereo(align, left, right);

  REQUIRE(align.tail_samples() == 2);
  REQUIRE_THAT(right[0], WithinAbs(0.0f, 0.000001f));
  REQUIRE_THAT(right[1], WithinAbs(0.0f, 0.000001f));
  REQUIRE_THAT(right[2], WithinAbs(1.0f, 0.000001f));
}

TEST_CASE("PhaseAlign supports fractional sample delay", "[mastering][stereo]") {
  std::vector<float> left(8, 0.0f);
  std::vector<float> right = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};

  PhaseAlign align({2, true, 0.5f});
  align.prepare(48000.0, 8);
  process_stereo(align, left, right);

  REQUIRE(align.tail_samples() == 6);
  REQUIRE(std::abs(right[2]) > 0.1f);
  REQUIRE(std::abs(right[3]) > std::abs(right[2]));
  REQUIRE(std::abs(right[6]) > 0.0001f);
  REQUIRE_THAT(right[7], WithinAbs(0.0f, 0.000001f));
}

TEST_CASE("PhaseAlign tail follows fractional stencil and reconfiguration",
          "[mastering][stereo][tail]") {
  PhaseAlign align;
  REQUIRE(align.tail_samples() == 0);
  align.prepare(48000.0, 64);
  REQUIRE(align.tail_samples() == 0);

  align.set_config({64, false, 0.25f});
  REQUIRE(align.tail_samples() == 68);
  align.prepare(96000.0, 128);
  REQUIRE(align.tail_samples() == 68);

  REQUIRE(align.set_parameter(0, 0.0f));
  REQUIRE(align.tail_samples() == 64);
  REQUIRE_FALSE(align.set_parameter(0, std::numeric_limits<float>::quiet_NaN()));
  REQUIRE(align.tail_samples() == 64);
}

TEST_CASE("PhaseAlign estimates relative delay by cross-correlation", "[mastering][stereo]") {
  std::vector<float> reference(256, 0.0f);
  std::vector<float> delayed(256, 0.0f);
  for (size_t i = 0; i < reference.size(); ++i) {
    reference[i] = static_cast<float>(std::sin(0.17 * static_cast<double>(i)) +
                                      0.3 * std::sin(0.031 * static_cast<double>(i * i)));
  }
  for (size_t i = 0; i + 3 < delayed.size(); ++i) {
    delayed[i + 3] = reference[i];
  }

  const float estimate = PhaseAlign::estimate_delay_samples(reference.data(), delayed.data(),
                                                            static_cast<int>(reference.size()), 12);

  REQUIRE_THAT(estimate, WithinAbs(3.0f, 0.1f));
}

TEST_CASE("PhaseAlign validates configuration", "[mastering][stereo]") {
  REQUIRE_THROWS(PhaseAlign({-1, true}));
  REQUIRE_THROWS(PhaseAlign({0, true, -0.1f}));
  REQUIRE_THROWS(PhaseAlign({0, true, 1.0f}));
  REQUIRE_THROWS(PhaseAlign({0, true, std::numeric_limits<float>::quiet_NaN()}));
}

TEST_CASE("PhaseAlign refuses a delay past the alignment ceiling and prepares one at it",
          "[mastering][stereo][size-admission]") {
  for (const int delay :
       {sonare::mixing::kMaxAlignmentDelaySamples + 1, std::numeric_limits<int>::max()}) {
    CAPTURE(delay);
    try {
      PhaseAlign align({delay, true});
      FAIL("a delay past the ceiling was accepted");
    } catch (const sonare::SonareException& error) {
      CHECK(error.code() == sonare::ErrorCode::InvalidParameter);
      CHECK(std::string(error.what()) == "delay_samples must be an integer in [0, 192000]");
    }
    PhaseAlign prepared({0, true});
    prepared.prepare(48000.0, 64);
    CHECK_THROWS_AS(prepared.set_config({delay, true}), sonare::SonareException);
    CHECK(prepared.config().delay_samples == 0);
  }
  PhaseAlign at_ceiling({sonare::mixing::kMaxAlignmentDelaySamples, true});
  at_ceiling.prepare(48000.0, 64);
  CHECK(at_ceiling.tail_samples() >= sonare::mixing::kMaxAlignmentDelaySamples);
}

TEST_CASE("PhaseAlign delay estimation stays finite without usable neighboring lags",
          "[mastering][stereo][delay-estimation-regression]") {
  SECTION("silence has no relative delay") {
    std::vector<float> silence(16, 0.0f);
    REQUIRE(PhaseAlign::estimate_delay_samples(silence.data(), silence.data(), 16, 4) == 0.0f);
  }
  SECTION("a single sample has only the zero lag") {
    const float sample = 1.0f;
    REQUIRE(PhaseAlign::estimate_delay_samples(&sample, &sample, 1, 4) == 0.0f);
  }
  SECTION("the search bound cannot exceed available samples") {
    const float samples[] = {0.0f, 1.0f, 0.0f};
    REQUIRE(PhaseAlign::estimate_delay_samples(samples, samples, 3,
                                               std::numeric_limits<int>::max()) == 0.0f);
  }
  SECTION("identical signals have zero delay whatever the search bound") {
    // A one-sample overlap at the edge lag is perfectly correlated with itself;
    // it must not outscore the full overlap at lag 0.
    const float samples[] = {0.125f, 0.25f, 0.375f};
    REQUIRE(PhaseAlign::estimate_delay_samples(samples, samples, 3, 1) == 0.0f);
    REQUIRE(PhaseAlign::estimate_delay_samples(samples, samples, 3, 2) == 0.0f);
  }
  SECTION("an isolated impulse has no finite adjacent correlation") {
    std::vector<float> reference(16, 0.0f);
    std::vector<float> target(16, 0.0f);
    reference[0] = 1.0f;
    target[3] = 1.0f;
    REQUIRE(PhaseAlign::estimate_delay_samples(reference.data(), target.data(), 16, 8) == 3.0f);
    REQUIRE(PhaseAlign::estimate_delay_samples(target.data(), reference.data(), 16, 8) == -3.0f);
  }
}

TEST_CASE("MonoCompatCheck detects anti-phase stereo risk", "[mastering][stereo]") {
  auto left = generate_sine_samples(1000.0f, 48000, 48000, 0.5f);
  auto right = left;
  for (auto& sample : right) {
    sample = -sample;
  }

  const auto result = mono_compat_check(left.data(), right.data(), left.size(), 0.0f);

  REQUIRE(result.correlation < -0.99f);
  REQUIRE(result.width > 100.0f);
  REQUIRE(result.mono_peak < 0.000001f);
  REQUIRE(!result.likely_mono_compatible);
}

TEST_CASE("MonoCompatCheck reports log-band phase correlation", "[mastering][stereo]") {
  // The band-projected analysis picks up energy at the band's own log-center
  // frequency (sqrt(low_hz * high_hz)), not just anywhere inside [low_hz,
  // high_hz), so the probe tone is placed exactly there for a strong readout.
  constexpr float kLowHz = 700.0f;
  constexpr float kHighHz = 1400.0f;
  const float band_center_hz = std::sqrt(kLowHz * kHighHz);
  auto left = generate_sine_samples(band_center_hz, 48000, 48000, 0.5f);
  auto right = left;
  for (auto& sample : right) {
    sample = -sample;
  }

  const auto bands = mono_compat_check_log_bands(left.data(), right.data(), left.size(), 48000.0, 1,
                                                 kLowHz, kHighHz);

  REQUIRE(bands.size() == 1);
  REQUIRE(bands[0].correlation < -0.99f);
  REQUIRE(bands[0].side_rms > 0.3f);
}

TEST_CASE("MonoCompatCheck leaves a band's correlation unmeasured where a channel is silent",
          "[mastering][stereo]") {
  const std::vector<float> silent(4800, 0.0f);
  auto tone = generate_sine_samples(1000.0f, 48000, 4800, 0.5f);

  // Silent in both channels: no band has anything to correlate, and none has side energy.
  for (const auto& band :
       mono_compat_check_log_bands(silent.data(), silent.data(), silent.size(), 48000.0)) {
    CHECK(std::isnan(band.correlation));
    CHECK(band.side_rms == 0.0f);
  }
  // Silent in one channel: as the broadband reading, every band is unmeasured.
  const auto one_sided =
      mono_compat_check_log_bands(tone.data(), silent.data(), tone.size(), 48000.0);
  REQUIRE_FALSE(one_sided.empty());
  for (const auto& band : one_sided) CHECK(std::isnan(band.correlation));
  CHECK(std::isnan(mono_compat_check(tone.data(), silent.data(), tone.size()).correlation));
  // A default-constructed readout has measured nothing.
  CHECK(std::isnan(MonoCompatBandResult{}.correlation));
  CHECK(std::isnan(MonoCompatResult{}.correlation));
}

TEST_CASE("MonoCompatCheck log bands have frequency-dependent side energy", "[mastering][stereo]") {
  // A side component confined to a single low band must not smear into a flat,
  // broadband side_rms profile across every band.
  constexpr int kSampleRate = 48000;
  constexpr int kSamples = 12000;  // 0.25 s
  constexpr float kSideFreqHz = 350.0f;
  auto side = generate_sine_samples(kSideFreqHz, kSampleRate, kSamples, 0.5f);
  std::vector<float> left(side.size());
  std::vector<float> right(side.size());
  for (size_t i = 0; i < side.size(); ++i) {
    left[i] = side[i];
    right[i] = -side[i];
  }

  const auto bands = mono_compat_check_log_bands(
      left.data(), right.data(), left.size(), static_cast<double>(kSampleRate), 1, 250.0f, 8000.0f);
  REQUIRE(bands.size() > 1);

  const auto low_band =
      std::find_if(bands.begin(), bands.end(), [](const MonoCompatBandResult& band) {
        return kSideFreqHz >= band.low_hz && kSideFreqHz < band.high_hz;
      });
  REQUIRE(low_band != bands.end());
  const auto& high_band = bands.back();

  // The band containing the side tone must report far more side energy than
  // the highest band, which contains none of it.
  REQUIRE(low_band->side_rms > high_band.side_rms * 3.0f);

  // A flat per-band profile (every side_rms equal to the broadband value) is
  // exactly the bug this test guards against.
  bool all_equal = true;
  for (const auto& band : bands) {
    if (std::abs(band.side_rms - bands.front().side_rms) > 1.0e-6f) {
      all_equal = false;
      break;
    }
  }
  REQUIRE(!all_equal);
}

TEST_CASE("MonoCompatCheck log bands see an anti-phase sample wherever it sits",
          "[mastering][stereo]") {
  // An anti-phase impulse is broadband side energy with correlation -1 in every
  // band; the first and last samples count as much as any other.
  constexpr size_t kLength = 4096;
  for (const size_t position : {size_t{0}, size_t{1}, kLength / 2, kLength - 1}) {
    CAPTURE(position);
    std::vector<float> left(kLength, 0.0f);
    std::vector<float> right(kLength, 0.0f);
    left[position] = 1.0f;
    right[position] = -1.0f;
    const auto bands = mono_compat_check_log_bands(left.data(), right.data(), kLength, 48000.0);
    REQUIRE(bands.size() == 30);
    for (const auto& band : bands) {
      CAPTURE(band.low_hz);
      CHECK(band.side_rms > 0.0f);
      CHECK_THAT(band.correlation, Catch::Matchers::WithinAbs(-1.0f, 1.0e-5f));
    }
  }
}

TEST_CASE("MonoCompatCheck validates buffers", "[mastering][stereo]") {
  REQUIRE_THROWS(mono_compat_check(nullptr, nullptr, 0));
  std::vector<float> left(4, 0.0f);
  std::vector<float> right(4, 0.0f);
  REQUIRE_THROWS(mono_compat_check_log_bands(left.data(), right.data(), left.size(), 48000.0, 0));
}

TEST_CASE("MonoCompatCheck log bands default the upper edge to Nyquist below 40 kHz",
          "[mastering][stereo]") {
  std::vector<float> left(4096, 0.0f);
  std::vector<float> right(4096, 0.0f);
  left[100] = 1.0f;
  right[100] = -1.0f;

  const auto bands = mono_compat_check_log_bands(left.data(), right.data(), left.size(), 32000.0);
  REQUIRE_FALSE(bands.empty());
  CHECK(bands.back().high_hz == 16000.0f);
  const auto at_48k = mono_compat_check_log_bands(left.data(), right.data(), left.size(), 48000.0);
  CHECK(at_48k.back().high_hz == 20000.0f);
  // Nyquist itself is a valid given edge.
  CHECK_NOTHROW(mono_compat_check_log_bands(left.data(), right.data(), left.size(), 32000.0, 3,
                                            20.0f, 16000.0f));

  try {
    (void)mono_compat_check_log_bands(left.data(), right.data(), left.size(), 32000.0, 3, 20.0f,
                                      17000.0f);
    FAIL("a given edge above Nyquist was accepted");
  } catch (const sonare::SonareParameterRefusal& e) {
    CHECK(e.subject() == "high_hz");
  }
}

TEST_CASE("MonoCompatCheck log bands measure the whole interval, not its centre",
          "[mastering][stereo]") {
  // The result documents an interval, so it has to be measured over one. Two
  // partials of equal energy inside a single band, one in phase and one
  // anti-phase, sum in mono to the in-phase one alone — the band is genuinely
  // half-cancelling, and the readout has to say so. A single-frequency probe at
  // the band's log centre sees whichever of the two happens to sit nearer it and
  // reports the band as fully correlated or fully anti-correlated.
  constexpr int kSampleRate = 48000;
  constexpr int kSamples = 48000;  // 1 s: the main lobe of a full-length probe
                                   // is ~1 Hz wide, which is what let the two
                                   // partials hide from each other.
  constexpr float kLowHz = 700.0f;
  constexpr float kHighHz = 1400.0f;
  // Two partials well inside the band and well away from its log centre (990 Hz)
  // in opposite directions.
  const auto in_phase = generate_sine_samples(780.0f, kSampleRate, kSamples, 0.5f);
  const auto anti_phase = generate_sine_samples(1240.0f, kSampleRate, kSamples, 0.5f);

  std::vector<float> left(static_cast<size_t>(kSamples));
  std::vector<float> right(static_cast<size_t>(kSamples));
  for (size_t i = 0; i < left.size(); ++i) {
    left[i] = in_phase[i] + anti_phase[i];
    right[i] = in_phase[i] - anti_phase[i];
  }

  const auto bands = mono_compat_check_log_bands(
      left.data(), right.data(), left.size(), static_cast<double>(kSampleRate), 1, kLowHz, kHighHz);
  REQUIRE(bands.size() == 1);
  // Equal energy either side of the phase relationship cancels to roughly zero
  // correlation; the old single-bin probe reported this band at +-1.
  CHECK(std::abs(bands[0].correlation) < 0.2f);

  // Non-vacuity: the same measurement still separates a fully correlated band
  // from a fully anti-correlated one, so the near-zero above is a measurement
  // rather than an inability to resolve anything.
  std::vector<float> corr_right(left.size());
  std::vector<float> anti_right(left.size());
  for (size_t i = 0; i < left.size(); ++i) {
    corr_right[i] = left[i];
    anti_right[i] = -left[i];
  }
  const auto correlated =
      mono_compat_check_log_bands(left.data(), corr_right.data(), left.size(),
                                  static_cast<double>(kSampleRate), 1, kLowHz, kHighHz);
  const auto opposed =
      mono_compat_check_log_bands(left.data(), anti_right.data(), left.size(),
                                  static_cast<double>(kSampleRate), 1, kLowHz, kHighHz);
  CHECK(correlated[0].correlation > 0.99f);
  CHECK(opposed[0].correlation < -0.99f);

  // The band's side energy is the interval's, so it accounts for both partials:
  // the side signal here is the 1240 Hz partial at amplitude 0.5, RMS 0.354.
  CHECK(bands[0].side_rms > 0.3f);
  CHECK(bands[0].side_rms < 0.4f);
}

TEST_CASE("MonoCompatCheck log bands hold up on a long buffer", "[mastering][stereo]") {
  // The regression case that predates this ran on 0.25 s, where a full-length
  // single-frequency probe has a main lobe wide enough to catch most of its
  // band by accident. A long buffer narrows that lobe to about 1/duration Hz,
  // which is where a per-band measurement and a per-centre-frequency one part
  // company, so the long case is the one worth pinning.
  constexpr int kSampleRate = 48000;
  constexpr int kSamples = 48000 * 4;  // 4 s -> a ~0.25 Hz main lobe
  constexpr float kLowHz = 250.0f;
  constexpr float kHighHz = 8000.0f;

  // A side component at 350 Hz, deliberately off every band's log centre.
  const auto side = generate_sine_samples(350.0f, kSampleRate, kSamples, 0.5f);
  std::vector<float> left(side.begin(), side.end());
  std::vector<float> right(left.size());
  for (size_t i = 0; i < left.size(); ++i) right[i] = -left[i];

  const auto bands = mono_compat_check_log_bands(
      left.data(), right.data(), left.size(), static_cast<double>(kSampleRate), 3, kLowHz, kHighHz);
  REQUIRE(bands.size() > 3);

  const auto containing =
      std::find_if(bands.begin(), bands.end(), [](const MonoCompatBandResult& band) {
        return 350.0f >= band.low_hz && 350.0f < band.high_hz;
      });
  REQUIRE(containing != bands.end());
  // The band holding the tone reports it as fully anti-phase and carrying
  // essentially all of the side energy (0.5 amplitude -> 0.354 RMS).
  CHECK(containing->correlation < -0.99f);
  CHECK(containing->side_rms > 0.3f);

  // Every other band is effectively empty rather than smeared with leakage.
  for (const auto& band : bands) {
    if (&band == &*containing) continue;
    CAPTURE(band.low_hz, band.high_hz);
    CHECK(band.side_rms < 0.05f);
  }
}

namespace {

template <typename Processor, typename Config>
std::unique_ptr<Processor> prepared(const Config& config) {
  auto processor = std::make_unique<Processor>(config);
  processor->prepare(48000.0, 256);
  return processor;
}

// An identical config applied mid-stream, against a copy that never sees it.
template <typename Processor, typename Config>
float reapply_divergence(const Config& config) {
  return sonare::test::divergence_after([&] { return prepared<Processor>(config); },
                                        [&](Processor& p) { p.set_config(config); });
}

}  // namespace

TEST_CASE("Re-applying a stereo config keeps its running state", "[mastering][stereo]") {
  CHECK(reapply_divergence<HaasEnhancer>(HaasEnhancerConfig{}) == 0.0f);
  CHECK(reapply_divergence<PhaseAlign>(PhaseAlignConfig{12, true, 0.3f}) == 0.0f);
  CHECK(reapply_divergence<MonoMaker>(MonoMakerConfig{}) == 0.0f);
  CHECK(reapply_divergence<Imager>(ImagerConfig{}) == 0.0f);
  CHECK(reapply_divergence<AutoPan>(AutoPanConfig{}) == 0.0f);
  CHECK(reapply_divergence<StereoBalance>(StereoBalanceConfig{}) == 0.0f);
}

TEST_CASE("A delay keeps its buffered audio when only the mix or fraction changes",
          "[mastering][stereo]") {
  // Changed mid-stream, a processor matches one built with the new value from
  // the start: the delay line it carried over holds exactly what that one holds.
  const auto tail_after = [](auto processor, auto touch) {
    std::vector<float> out;
    for (int b = 0; b < 40; ++b) {
      if (b == 20) touch(*processor);
      std::vector<float> left(256);
      std::vector<float> right(256);
      for (int i = 0; i < 256; ++i) {
        const double t = (b * 256 + i) / 48000.0;
        left[static_cast<size_t>(i)] = static_cast<float>(0.4 * std::sin(2.0 * kPi * 220.0 * t));
        right[static_cast<size_t>(i)] = static_cast<float>(0.3 * std::sin(2.0 * kPi * 330.0 * t));
      }
      process_stereo(*processor, left, right);
      if (b >= 20) {
        out.insert(out.end(), left.begin(), left.end());
        out.insert(out.end(), right.begin(), right.end());
      }
    }
    return out;
  };
  const auto nothing = [](auto&) {};

  HaasEnhancerConfig haas{12.0f, 1.0f, true};
  HaasEnhancerConfig haas_mix = haas;
  haas_mix.mix = 0.5f;
  const auto haas_changed =
      tail_after(prepared<HaasEnhancer>(haas), [&](HaasEnhancer& p) { p.set_config(haas_mix); });
  REQUIRE(sonare::test::max_abs_difference(
              haas_changed, tail_after(prepared<HaasEnhancer>(haas_mix), nothing)) == 0.0f);

  PhaseAlignConfig align{12, true, 0.0f};
  PhaseAlignConfig align_fraction = align;
  align_fraction.fractional_delay_samples = 0.5f;
  const auto align_changed =
      tail_after(prepared<PhaseAlign>(align), [&](PhaseAlign& p) { p.set_config(align_fraction); });
  REQUIRE(sonare::test::max_abs_difference(
              align_changed, tail_after(prepared<PhaseAlign>(align_fraction), nothing)) == 0.0f);
}

namespace {

/// @brief Drives @p processor with decorrelated noise-like stereo, applies @p take_out,
///        feeds one second of silence, applies @p put_back, and returns the peak of the
///        next 2048 silent samples.
template <typename TakeOut, typename PutBack>
float stereo_peak_after_reengage(sonare::rt::ProcessorBase& processor, TakeOut take_out,
                                 PutBack put_back) {
  std::vector<float> left(4800);
  std::vector<float> right(4800);
  for (size_t i = 0; i < left.size(); ++i) {
    left[i] = 0.7f * static_cast<float>(std::sin(0.031 * static_cast<double>(i)));
    right[i] = 0.7f * static_cast<float>(std::sin(0.047 * static_cast<double>(i) + 1.0));
  }
  process_stereo(processor, left, right);
  take_out();
  for (int block = 0; block < 10; ++block) {
    std::fill(left.begin(), left.end(), 0.0f);
    std::fill(right.begin(), right.end(), 0.0f);
    process_stereo(processor, left, right);
  }
  put_back();
  left.assign(2048, 0.0f);
  right.assign(2048, 0.0f);
  process_stereo(processor, left, right);
  float peak = 0.0f;
  for (size_t i = 0; i < left.size(); ++i) {
    peak = std::max({peak, std::fabs(left[i]), std::fabs(right[i])});
  }
  return peak;
}

}  // namespace

TEST_CASE("Stereo stages switched off and on again start from rest", "[mastering][stereo]") {
  SECTION("mono maker") {
    MonoMaker mono;
    mono.prepare(48000.0, 4800);
    REQUIRE(stereo_peak_after_reengage(
                mono, [&] { mono.set_parameter(0, 0.0f); }, [&] { mono.set_parameter(0, 1.0f); }) ==
            0.0f);
  }
  SECTION("haas enhancer") {
    HaasEnhancer haas;
    haas.prepare(48000.0, 4800);
    REQUIRE(stereo_peak_after_reengage(
                haas, [&] { haas.set_parameter(1, 0.0f); }, [&] { haas.set_parameter(1, 1.0f); }) ==
            0.0f);
  }
}

TEST_CASE("Constant-power balance keeps its power while it glides", "[mastering][stereo]") {
  StereoBalance balance({0.0f, true});
  balance.prepare(48000.0, 4096);
  std::vector<float> left(4096, 1.0f);
  std::vector<float> right(4096, 1.0f);
  process_stereo(balance, left, right);
  const float settled_power = left.back() * left.back() + right.back() * right.back();

  balance.set_parameter(0, 1.0f);
  std::fill(left.begin(), left.end(), 1.0f);
  std::fill(right.begin(), right.end(), 1.0f);
  process_stereo(balance, left, right);
  // 5 ms at 48 kHz: sample 120 is the middle of the glide.
  const float mid_power = left[120] * left[120] + right[120] * right[120];
  const float end_power = left.back() * left.back() + right.back() * right.back();
  REQUIRE_THAT(end_power, WithinAbs(settled_power, 1e-4));
  REQUIRE_THAT(mid_power, WithinAbs(settled_power, 1e-3));
}

TEST_CASE("Stereo balance gain scales both laws without a parameter step",
          "[mastering][stereo][boundary]") {
  for (const double rate : {48000.0, 96000.0}) {
    for (const bool raw : {false, true}) {
      StereoBalanceConfig config;
      config.gain = 0.75f;
      config.law = raw ? StereoBalanceLaw::kRawConstantPower : StereoBalanceLaw::kNormalized;
      StereoBalance balance(config);
      balance.prepare(rate, 4096);
      std::vector<float> left(4096, 1.0f);
      std::vector<float> right(4096, 1.0f);
      process_stereo(balance, left, right);
      const float center_pair = raw ? std::sqrt(0.5f) : 1.0f;
      const float settled_gain = 0.75f * center_pair;
      CAPTURE(rate, raw);
      REQUIRE(left.back() == Catch::Approx(settled_gain).margin(1e-6f));
      REQUIRE(right.back() == Catch::Approx(settled_gain).margin(1e-6f));
      REQUIRE_FALSE(balance.set_parameter(2, -1.0f));
      REQUIRE_FALSE(balance.set_parameter(2, std::numeric_limits<float>::quiet_NaN()));
      REQUIRE(balance.set_parameter(2, 0.5f));
      const float previous_left = left.back();
      const float previous_right = right.back();
      std::fill(left.begin(), left.end(), 1.0f);
      std::fill(right.begin(), right.end(), 1.0f);
      process_stereo(balance, left, right);
      const int ramp = static_cast<int>(std::lround(0.005 * rate));
      const float step_bound = 1.0f / static_cast<float>(ramp);
      REQUIRE(std::abs(left.front() - previous_left) <= step_bound);
      REQUIRE(std::abs(right.front() - previous_right) <= step_bound);
      const float final_gain = 0.5f * center_pair;
      REQUIRE(left.back() == Catch::Approx(final_gain).margin(1e-5f));
      REQUIRE(right.back() == Catch::Approx(final_gain).margin(1e-5f));
    }
  }
}

TEST_CASE("A law change interrupted mid-glide continues from the gains in force",
          "[mastering][stereo]") {
  for (const double rate : {44100.0, 48000.0, 96000.0}) {
    for (const double fraction : {0.25, 0.5, 0.75}) {
      StereoBalance balance({0.5f, true});
      balance.prepare(rate, 4096);
      const int ramp = static_cast<int>(std::lround(0.005 * rate));
      std::vector<float> left(4096, 1.0f);
      std::vector<float> right(4096, 1.0f);
      process_stereo(balance, left, right);

      // Law 0 -> 1, interrupted at `fraction` of the glide and sent back to law 0.
      balance.set_parameter(1, 1.0f);
      const int cut = static_cast<int>(fraction * ramp);
      std::vector<float> l1(static_cast<size_t>(cut), 1.0f);
      std::vector<float> r1(static_cast<size_t>(cut), 1.0f);
      process_stereo(balance, l1, r1);
      const float applied_left = l1.back();
      const float applied_right = r1.back();

      balance.set_parameter(1, 0.0f);
      std::vector<float> l2(4096, 1.0f);
      std::vector<float> r2(4096, 1.0f);
      process_stereo(balance, l2, r2);

      // The first sample after the retarget moves by one ramp increment of the
      // outstanding difference, never by the distance to either law's endpoint.
      const float step_bound = 1.0f / static_cast<float>(ramp);
      CAPTURE(rate, fraction);
      REQUIRE(std::abs(l2.front() - applied_left) <= step_bound);
      REQUIRE(std::abs(r2.front() - applied_right) <= step_bound);
      float max_step = 0.0f;
      for (size_t i = 1; i < l2.size(); ++i) {
        max_step = std::max(max_step, std::abs(l2[i] - l2[i - 1]));
      }
      REQUIRE(max_step <= step_bound);
      // It settles on the law it was last sent to.
      StereoBalance settled({0.5f, true});
      settled.prepare(rate, 4096);
      std::vector<float> ls(4096, 1.0f);
      std::vector<float> rs(4096, 1.0f);
      process_stereo(settled, ls, rs);
      REQUIRE_THAT(l2.back(), WithinAbs(ls.back(), 1e-5));
      REQUIRE_THAT(r2.back(), WithinAbs(rs.back(), 1e-5));
    }
  }
}

namespace {

// Primes a delay on the old source plane only, flips the side, then renders silence.
// Returns the peak of the newly delayed channel.
template <typename Processor, typename Config>
float side_change_peak(Config config, bool initial_right, bool change_side) {
  constexpr double kSr = 48000.0;
  constexpr int kPrime = 1024;
  constexpr int kTail = 256;
  config.delay_right = initial_right;
  Processor proc(config);
  proc.prepare(kSr, kPrime);

  const std::vector<float> tone =
      generate_sine_samples(440.0f, static_cast<int>(kSr), kPrime, 0.1f);
  std::vector<float> zeros(kPrime, 0.0f);
  std::vector<float> a = tone;
  std::vector<float> b = zeros;
  // The old source is the left plane for Haas and the delayed (right) plane for PhaseAlign.
  const bool haas = std::is_same<Processor, HaasEnhancer>::value;
  const bool tone_left = haas ? initial_right : !initial_right;
  float* planes[2] = {tone_left ? a.data() : b.data(), tone_left ? b.data() : a.data()};
  proc.process(planes, 2, kPrime);

  if (change_side) {
    config.delay_right = !initial_right;
    proc.set_config(config);
  }
  std::vector<float> l(kTail, 0.0f), r(kTail, 0.0f);
  float* silent[2] = {l.data(), r.data()};
  proc.process(silent, 2, kTail);
  const std::vector<float>& new_delayed = (change_side ? !initial_right : initial_right) ? r : l;
  float peak = 0.0f;
  for (float v : new_delayed) peak = std::max(peak, std::abs(v));
  return peak;
}

}  // namespace

TEST_CASE("Delay side change does not move old history into the opposite channel",
          "[mastering][stereo][delay_routing]") {
  PhaseAlignConfig pa;
  pa.delay_samples = 64;
  HaasEnhancerConfig haas;
  haas.delay_ms = 1.0f;
  haas.mix = 1.0f;

  for (bool initial_right : {true, false}) {
    SECTION(initial_right ? "right to left" : "left to right") {
      REQUIRE(side_change_peak<PhaseAlign>(pa, initial_right, true) <= 1e-7f);
      REQUIRE(side_change_peak<HaasEnhancer>(haas, initial_right, true) <= 1e-7f);
    }
  }
}

TEST_CASE("Delay routing-unrelated updates preserve the buffered tail",
          "[mastering][stereo][delay_routing]") {
  PhaseAlignConfig pa;
  pa.delay_samples = 64;
  HaasEnhancerConfig haas;
  haas.delay_ms = 1.0f;
  haas.mix = 1.0f;

  // Same side re-applied: the tail written just before the update still emerges.
  REQUIRE(side_change_peak<PhaseAlign>(pa, true, false) > 0.01f);
  REQUIRE(side_change_peak<HaasEnhancer>(haas, true, false) > 0.01f);
}

namespace {

/// Applies each refused value to a fresh processor (it must return false and leave the config as
/// it was) and each accepted value (it must land unclamped).
template <typename Processor, typename Get>
void check_live_domain(Get get, unsigned int id, const std::vector<float>& refused,
                       const std::vector<float>& accepted) {
  for (const float value : refused) {
    INFO("param " << id << " refused " << value);
    Processor processor;
    processor.prepare(48000.0, 256);
    const float before = get(processor);
    CHECK_FALSE(processor.set_parameter(id, value));
    CHECK(get(processor) == before);
  }
  for (const float value : accepted) {
    INFO("param " << id << " accepted " << value);
    Processor processor;
    processor.prepare(48000.0, 256);
    REQUIRE(processor.set_parameter(id, value));
    CHECK(get(processor) == value);
  }
}

float below(float v) { return std::nextafter(v, -std::numeric_limits<float>::infinity()); }
float above(float v) { return std::nextafter(v, std::numeric_limits<float>::infinity()); }

}  // namespace

TEST_CASE("AutoPan live parameters refuse exactly what the config refuses", "[mastering][stereo]") {
  using P = AutoPan;
  check_live_domain<P>([](P& p) { return p.config().rate_hz; }, 0, {below(0.0f), -1.0f},
                       {0.0f, 20.0f});
  check_live_domain<P>([](P& p) { return p.config().depth; }, 1, {below(0.0f), above(1.0f)},
                       {0.0f, 1.0f, below(1.0f)});
}

TEST_CASE("BinauralPanner live parameters refuse exactly what the config refuses",
          "[mastering][stereo]") {
  using P = BinauralPanner;
  check_live_domain<P>([](P& p) { return p.config().turn_rate_hz; }, 2,
                       {below(0.0f), above(10.0f), 11.0f}, {0.0f, 10.0f, below(10.0f)});
  check_live_domain<P>([](P& p) { return p.config().dry_wet; }, 5, {below(0.0f), above(1.0f)},
                       {0.0f, 1.0f, below(1.0f)});
}

TEST_CASE("HaasEnhancer live parameters refuse exactly what the config refuses",
          "[mastering][stereo]") {
  using P = HaasEnhancer;
  check_live_domain<P>([](P& p) { return p.config().delay_ms; }, 0,
                       {below(0.0f), above(1000.0f), 1001.0f}, {0.0f, 1000.0f, below(1000.0f)});
  check_live_domain<P>([](P& p) { return p.config().mix; }, 1, {below(0.0f), above(1.0f)},
                       {0.0f, 1.0f, below(1.0f)});
}

TEST_CASE("Imager live parameters refuse exactly what the config refuses", "[mastering][stereo]") {
  using P = Imager;
  check_live_domain<P>([](P& p) { return p.config().width; }, 0, {below(0.0f), -1.0f},
                       {0.0f, 4.0f});
  // A gain whose linear value overflows a float is refused.
  check_live_domain<P>([](P& p) { return p.config().output_gain_db; }, 1, {1000.0f},
                       {-24.0f, 24.0f});
  check_live_domain<P>([](P& p) { return p.config().decorrelation_amount; }, 2,
                       {below(0.0f), above(1.0f)}, {0.0f, 1.0f, below(1.0f)});
}

TEST_CASE("MonoMaker live parameters refuse exactly what the config refuses",
          "[mastering][stereo]") {
  using P = MonoMaker;
  check_live_domain<P>([](P& p) { return p.config().amount; }, 0, {below(0.0f), above(1.0f)},
                       {0.0f, 1.0f, below(1.0f)});
  check_live_domain<P>([](P& p) { return p.config().frequency_hz; }, 1, {0.0f, -1.0f},
                       {1.0e-3f, 500.0f});
}

TEST_CASE("PhaseAlign live fraction refuses exactly what the config refuses",
          "[mastering][stereo]") {
  using P = PhaseAlign;
  check_live_domain<P>([](P& p) { return p.config().fractional_delay_samples; }, 0,
                       {below(0.0f), 1.0f, 1.5f}, {0.0f, 0.5f, below(1.0f)});
}

TEST_CASE("StereoBalance live parameters refuse exactly what the config refuses",
          "[mastering][stereo]") {
  using P = StereoBalance;
  check_live_domain<P>([](P& p) { return p.config().balance; }, 0,
                       {above(1.0f), below(-1.0f), -1.5f, 2.0f}, {-1.0f, 1.0f, 0.3f, below(1.0f)});
  check_live_domain<P>([](P& p) { return p.config().gain; }, 2, {below(0.0f), -1.0f}, {0.0f, 2.0f});
}
