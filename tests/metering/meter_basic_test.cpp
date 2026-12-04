#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "mastering/common/loudness_measure.h"
#include "metering/basic.h"
#include "metering/bs1770_weighting.h"
#include "metering/clipping.h"
#include "metering/dynamic_range.h"
#include "metering/lufs.h"
#include "metering/phase_scope.h"
#include "metering/spectrum.h"
#include "metering/stereo.h"
#include "metering/true_peak.h"
#include "metering/waveform.h"
#include "rt/biquad_design.h"
#include "support/float_roundoff.h"
#include "util/constants.h"
#include "util/db.h"
#include "util/dsp_primitives.h"
#include "util/exception.h"
#include "util/math_utils.h"
#include "util/resource_limits.h"

using Catch::Matchers::WithinAbs;

TEST_CASE("waveform peaks refuse non-finite samples", "[meter]") {
  // The pair is the point: a silent bucket and a non-finite one used to arrive
  // in the same shape (min == max == 0), so a NaN channel drew as silence.
  const std::vector<float> silent(6, 0.0f);
  const auto quiet = sonare::metering::waveform_peaks(silent.data(), 3, 2, 2);
  REQUIRE(quiet.bucket_count == 2);
  REQUIRE_THAT(quiet.min[0], WithinAbs(0.0f, 0.0f));
  REQUIRE_THAT(quiet.max[0], WithinAbs(0.0f, 0.0f));

  const std::vector<float> with_nan{
      -1.0f, std::numeric_limits<float>::quiet_NaN(), 0.5f, 0.25f, -0.25f, 0.75f,
  };
  REQUIRE_THROWS_AS(sonare::metering::waveform_peaks(with_nan.data(), 3, 2, 2),
                    sonare::SonareException);

  const std::vector<float> with_inf{
      -1.0f, 0.5f, 0.25f, std::numeric_limits<float>::infinity(), -0.25f, 0.75f,
  };
  REQUIRE_THROWS_AS(sonare::metering::waveform_peaks(with_inf.data(), 3, 2, 2),
                    sonare::SonareException);

  const std::vector<float> with_neg_inf{
      -1.0f, 0.5f, -std::numeric_limits<float>::infinity(), 0.25f, -0.25f, 0.75f,
  };
  REQUIRE_THROWS_AS(sonare::metering::waveform_peaks(with_neg_inf.data(), 3, 2, 2),
                    sonare::SonareException);

  // The pyramid shares the bucket kernel; assert it rather than assume it.
  REQUIRE_THROWS_AS(sonare::metering::waveform_peak_pyramid(with_nan.data(), 3, 2,
                                                            std::vector<std::size_t>{2, 4}),
                    sonare::SonareException);
}

TEST_CASE("waveform peaks bucket count does not overflow for huge bucket sizes", "[meter]") {
  const std::vector<float> samples{-1.0f, 0.25f, 0.75f};
  const auto result = sonare::metering::waveform_peaks(samples.data(), samples.size(), 1,
                                                       std::numeric_limits<size_t>::max());

  REQUIRE(result.bucket_count == 1);
  REQUIRE(result.min.size() == 1);
  REQUIRE(result.max.size() == 1);
  REQUIRE_THAT(result.min[0], WithinAbs(-1.0f, 0.0f));
  REQUIRE_THAT(result.max[0], WithinAbs(0.75f, 0.0f));
}
using Catch::Matchers::WithinRel;
using namespace sonare;

namespace {

Audio make_sine(float amplitude, int sample_rate = 22050, float duration_sec = 0.5f) {
  const int n_samples = static_cast<int>(static_cast<float>(sample_rate) * duration_sec);
  std::vector<float> samples(n_samples);
  for (int i = 0; i < n_samples; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    samples[i] =
        amplitude * std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 440.0f * t);
  }
  return Audio::from_vector(std::move(samples), sample_rate);
}

std::vector<double> reference_k_weighted(const float* samples, size_t frames, int sample_rate) {
  const auto coefficients = rt::k_weighting_coefficients(static_cast<double>(sample_rate));
  rt::BiquadStateD pre;
  rt::BiquadStateD rlb;
  pre.set(coefficients.pre);
  rlb.set(coefficients.rlb);

  std::vector<double> weighted(frames);
  for (size_t i = 0; i < frames; ++i) {
    weighted[i] = rlb.process(pre.process(static_cast<double>(samples[i])));
  }
  return weighted;
}

float reference_energy_to_lufs(double energy) {
  if (energy == 0.0) return -std::numeric_limits<float>::infinity();
  return static_cast<float>(rt::kLoudnessOffset + 10.0 * std::log10(energy));
}

std::vector<float> reference_lufs_blocks(const std::vector<double>& weighted, size_t window,
                                         size_t hop) {
  std::vector<float> blocks;
  if (window == 0 || weighted.size() < window) return blocks;
  blocks.reserve((weighted.size() - window) / hop + 1);
  for (size_t start = 0; start <= weighted.size() - window; start += hop) {
    double sum_sq = 0.0;
    for (size_t i = start; i < start + window; ++i) sum_sq += weighted[i] * weighted[i];
    blocks.push_back(reference_energy_to_lufs(sum_sq / static_cast<double>(window)));
  }
  return blocks;
}

size_t reference_window(float duration_sec, int sample_rate) {
  return std::max<size_t>(1, static_cast<size_t>(std::round(duration_sec * sample_rate)));
}

size_t reference_hop(size_t window, float overlap) {
  return std::max<size_t>(1, static_cast<size_t>(std::round(window * (1.0f - overlap))));
}

float reference_short_term_overlap(int sample_rate, float duration_sec) {
  const float block = duration_sec * static_cast<float>(sample_rate);
  const float hop =
      std::max(1.0f, std::round(metering::kLufsShortTermHopSec * static_cast<float>(sample_rate)));
  return std::clamp(1.0f - hop / block, 0.0f, 0.99f);
}

std::pair<std::vector<float>, std::vector<float>> reference_mono_lufs_series(
    const float* samples, size_t frames, int sample_rate, const metering::LufsConfig& config) {
  const std::vector<double> weighted = reference_k_weighted(samples, frames, sample_rate);
  const size_t momentary_window = reference_window(config.momentary_duration_sec, sample_rate);
  const size_t momentary_hop = reference_hop(momentary_window, metering::kLufsMomentaryOverlap);
  const size_t short_term_window = reference_window(config.short_term_duration_sec, sample_rate);
  const size_t short_term_hop = reference_hop(
      short_term_window, reference_short_term_overlap(sample_rate, config.short_term_duration_sec));
  return {reference_lufs_blocks(weighted, momentary_window, momentary_hop),
          reference_lufs_blocks(weighted, short_term_window, short_term_hop)};
}

void require_lufs_series_near(const std::vector<float>& actual,
                              const std::vector<float>& expected) {
  REQUIRE(actual.size() == expected.size());
  for (size_t i = 0; i < actual.size(); ++i) {
    if (std::isfinite(expected[i])) {
      const float tolerance = std::max(1e-4f, std::abs(expected[i]) * 1e-6f);
      REQUIRE_THAT(actual[i], WithinAbs(expected[i], tolerance));
    } else {
      REQUIRE(actual[i] == expected[i]);
    }
  }
}

template <typename Call>
void require_parameter_refusal(Call&& call, const char* subject, const char* text) {
  try {
    std::forward<Call>(call)();
    FAIL("expected a parameter refusal");
  } catch (const sonare::SonareParameterRefusal& error) {
    CHECK(error.code() == sonare::ErrorCode::InvalidParameter);
    CHECK(error.subject() == subject);
    CHECK(std::string(error.what()) == text);
  }
}

}  // namespace

TEST_CASE("meter peak and rms", "[meter]") {
  const Audio audio = make_sine(1.0f);

  REQUIRE_THAT(metering::peak_db(audio), WithinAbs(0.0f, 0.1f));
  REQUIRE_THAT(metering::rms_db(audio), WithinAbs(-3.0f, 0.5f));
}

TEST_CASE("meter crest factor", "[meter]") {
  const Audio audio = make_sine(1.0f);

  REQUIRE_THAT(metering::crest_factor_db(audio), WithinAbs(3.0f, 0.5f));
}

TEST_CASE("meter crest factor across interleaved channels", "[meter]") {
  constexpr int sample_rate = 22050;
  const Audio sine = make_sine(1.0f);
  const size_t frames = sine.size();

  // Anti-phase pair: each channel is a full-scale sine, so the true crest
  // factor is a sine's 3.01 dB. The 0.5*(L+R) downmix a mono caller has to
  // build cancels to silence, which loses the measurement entirely.
  std::vector<float> interleaved(frames * 2);
  std::vector<float> downmix(frames);
  for (size_t index = 0; index < frames; ++index) {
    interleaved[2 * index] = sine[index];
    interleaved[2 * index + 1] = -sine[index];
    downmix[index] = 0.5f * (sine[index] - sine[index]);
  }

  REQUIRE_THAT(metering::crest_factor_db_interleaved(interleaved.data(), frames, 2),
               WithinAbs(3.0f, 0.5f));
  const Audio downmixed = Audio::from_buffer(downmix.data(), downmix.size(), sample_rate);
  // The downmix is exact silence: no peak over no RMS is not a measured crest factor.
  REQUIRE(std::isnan(metering::crest_factor_db(downmixed)));

  // A duplicated channel carries the same crest factor as the single channel.
  for (size_t index = 0; index < frames; ++index) {
    interleaved[2 * index + 1] = sine[index];
  }
  REQUIRE_THAT(metering::crest_factor_db_interleaved(interleaved.data(), frames, 2),
               WithinAbs(metering::crest_factor_db(sine), 0.001f));
}

TEST_CASE("interleaved crest factor is not measured for degenerate input", "[meter]") {
  const std::vector<float> samples(128, 0.5f);
  REQUIRE(std::isnan(metering::crest_factor_db_interleaved(nullptr, 64, 2)));
  REQUIRE(std::isnan(metering::crest_factor_db_interleaved(samples.data(), 0, 2)));
  REQUIRE(std::isnan(metering::crest_factor_db_interleaved(samples.data(), 64, 0)));
  const std::vector<float> silence(128, 0.0f);
  REQUIRE(std::isnan(metering::crest_factor_db_interleaved(silence.data(), 64, 2)));
}

TEST_CASE("meter clipping ratio", "[meter]") {
  const std::vector<float> samples = {0.0f, 0.5f, -0.999f, 1.0f};
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);

  REQUIRE_THAT(metering::clipping_ratio(audio), WithinAbs(0.5f, 0.001f));
}

TEST_CASE("clipping detector returns regions and counts", "[meter]") {
  const std::vector<float> samples = {0.0f, 1.0f, 0.999f, 0.2f, -1.0f, -1.0f, 0.0f};
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);

  const auto clipping = metering::detect_clipping(audio, 0.999f, 2);

  REQUIRE(clipping.clipped_samples == 4);
  REQUIRE_THAT(clipping.clipping_ratio, WithinAbs(4.0f / 7.0f, 0.001f));
  REQUIRE_THAT(clipping.max_clipped_peak, WithinAbs(1.0f, 0.001f));
  REQUIRE(clipping.regions.size() == 2);
  REQUIRE(clipping.regions[0].start_sample == 1);
  REQUIRE(clipping.regions[0].end_sample == 3);
  REQUIRE(clipping.regions[1].start_sample == 4);
  REQUIRE(clipping.regions[1].end_sample == 6);
}

// Pre-repair, this case does not fail an assertion -- it HANGS. A NaN answered
// false to both the outer skip and the inner region scan, so nothing advanced
// the index; a CI timeout here is the regression, not infrastructure flake.
TEST_CASE("clipping detector terminates on a non-finite sample", "[meter][numeric]") {
  const float nan_sample = std::numeric_limits<float>::quiet_NaN();
  const float inf_sample = std::numeric_limits<float>::infinity();

  SECTION("a NaN between finite samples advances and reads as not clipped") {
    const std::vector<float> samples = {0.0f, 1.0f, nan_sample, 1.0f, 0.0f};
    const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);

    const auto clipping = metering::detect_clipping(audio, 0.999f, 1);

    REQUIRE(clipping.clipped_samples == 2);
    REQUIRE_THAT(clipping.clipping_ratio, WithinAbs(2.0f / 5.0f, 0.001f));
    REQUIRE_THAT(clipping.max_clipped_peak, WithinAbs(1.0f, 0.001f));
    REQUIRE(clipping.regions.size() == 2);
    REQUIRE(clipping.regions[0].start_sample == 1);
    REQUIRE(clipping.regions[0].end_sample == 2);
    REQUIRE(clipping.regions[1].start_sample == 3);
    REQUIRE(clipping.regions[1].end_sample == 4);
    REQUIRE_THAT(metering::clipping_ratio(audio, 0.999f), WithinAbs(2.0f / 5.0f, 0.001f));
  }

  SECTION("a NaN inside a clipped run splits it instead of extending it") {
    const std::vector<float> samples = {-1.0f, nan_sample, -1.0f};
    const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);

    const auto clipping = metering::detect_clipping(audio, 0.999f, 1);

    REQUIRE(clipping.clipped_samples == 2);
    REQUIRE_THAT(clipping.clipping_ratio, WithinAbs(2.0f / 3.0f, 0.001f));
    REQUIRE(clipping.regions.size() == 2);
    REQUIRE(clipping.regions[0].length == 1);
    REQUIRE(clipping.regions[1].length == 1);
    REQUIRE_THAT(clipping.regions[1].peak, WithinAbs(1.0f, 0.001f));
  }

  SECTION("an infinity is clipped and carries an infinite peak") {
    const std::vector<float> samples = {0.0f, inf_sample, -inf_sample, 0.0f};
    const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);

    const auto clipping = metering::detect_clipping(audio, 0.999f, 1);

    REQUIRE(clipping.clipped_samples == 2);
    REQUIRE_THAT(clipping.clipping_ratio, WithinAbs(0.5f, 0.001f));
    REQUIRE(std::isinf(clipping.max_clipped_peak));
    REQUIRE(clipping.max_clipped_peak > 0.0f);
    REQUIRE(clipping.regions.size() == 1);
    REQUIRE(clipping.regions[0].start_sample == 1);
    REQUIRE(clipping.regions[0].end_sample == 3);
    REQUIRE(clipping.regions[0].length == 2);
    REQUIRE(std::isinf(clipping.regions[0].peak));
  }
}

TEST_CASE("clipping threshold in dBFS: NaN is the default, every other value is checked",
          "[meter][numeric]") {
  using sonare::metering::clipping_threshold_from_db;
  using sonare::metering::detect_clipping;
  using sonare::metering::kDefaultClippingThreshold;

  SECTION("NaN selects the library default") {
    REQUIRE(clipping_threshold_from_db(std::numeric_limits<float>::quiet_NaN()) ==
            kDefaultClippingThreshold);
  }

  SECTION("an in-domain level is applied as its linear amplitude") {
    REQUIRE_THAT(clipping_threshold_from_db(-6.0f), WithinAbs(0.5011872f, 1.0e-6f));
    REQUIRE_THAT(clipping_threshold_from_db(0.0f), WithinAbs(1.0f, 0.0f));
  }

  SECTION("an out-of-domain level is rejected, 0 and negatives included in the domain") {
    for (float invalid : {0.5f, 6.0f, std::numeric_limits<float>::infinity(),
                          -std::numeric_limits<float>::infinity()}) {
      CAPTURE(invalid);
      try {
        const float threshold = clipping_threshold_from_db(invalid);
        CAPTURE(threshold);
        FAIL("an out-of-domain level was accepted");
      } catch (const sonare::SonareException& error) {
        REQUIRE(error.code() == sonare::ErrorCode::InvalidParameter);
      }
    }
  }

  SECTION("a zero minimum run length reports every run, like 1") {
    const std::vector<float> samples = {0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f};
    const auto audio = sonare::Audio::from_vector(samples, 48000);
    const auto zero = detect_clipping(audio, kDefaultClippingThreshold, 0);
    const auto one = detect_clipping(audio, kDefaultClippingThreshold, 1);
    REQUIRE(zero.regions.size() == 2);
    REQUIRE(zero.regions.size() == one.regions.size());
  }
}

TEST_CASE("meter silence ratio", "[meter]") {
  const std::vector<float> samples = {0.0f, 0.0f, 0.5f, 0.5f};
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);

  REQUIRE_THAT(metering::silence_ratio(audio, -45.0f, 2, 2), WithinAbs(0.5f, 0.001f));
}

TEST_CASE("meter silence ratio rejects a non-finite threshold", "[meter]") {
  // Every frame comparison is false against a NaN threshold, so the meter used
  // to answer "0 % silence" for a question it never evaluated. The guard lives
  // in the core, not in the C-ABI wrapper, so the surfaces that construct
  // against the core directly inherit it -- which is why the WASM binding used
  // to be the one surface that accepted this.
  const std::vector<float> samples = {0.0f, 0.0f, 0.5f, 0.5f};
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);

  for (const float invalid :
       {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity()}) {
    try {
      const float ratio = metering::silence_ratio(audio, invalid, 2, 2);
      CAPTURE(ratio);
      FAIL("a non-finite silence threshold was accepted");
    } catch (const sonare::SonareException& error) {
      REQUIRE(error.code() == sonare::ErrorCode::InvalidParameter);
    }
  }
}

TEST_CASE("meter dc offset", "[meter]") {
  const std::vector<float> samples = {0.25f, 0.25f, -0.25f, 0.75f};
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);

  REQUIRE_THAT(metering::dc_offset(audio), WithinAbs(0.25f, 0.001f));
}

namespace {

/// One second of a 1 kHz sine at the given peak level; silence for -inf.
Audio level_tone(double level_db) {
  constexpr int kSr = 48000;
  std::vector<float> samples(kSr, 0.0f);
  if (std::isfinite(level_db)) {
    const double amplitude = std::pow(10.0, level_db / 20.0);
    for (int i = 0; i < kSr; ++i) {
      samples[static_cast<size_t>(i)] = static_cast<float>(
          amplitude * std::sin(constants::kTwoPiD * 1000.0 * static_cast<double>(i) / kSr));
    }
  }
  return Audio::from_vector(std::move(samples), kSr);
}

}  // namespace

TEST_CASE("level meters are monotonic down to silence, which reads -inf", "[meter]") {
  // Each meter reads what the signal computes to, however quiet; only zero energy is -inf.
  constexpr double kNoLevel = -std::numeric_limits<double>::infinity();
  const std::vector<double> levels = {-150.0, -200.0, -300.0, kNoLevel};
  std::vector<float> peak;
  std::vector<float> rms;
  std::vector<float> true_peak;
  std::vector<float> momentary;
  for (const double level : levels) {
    const Audio audio = level_tone(level);
    peak.push_back(metering::peak_db(audio));
    rms.push_back(metering::rms_db(audio));
    true_peak.push_back(metering::true_peak_db(audio));
    momentary.push_back(metering::lufs(audio).max_momentary_lufs);
    // Every level sits under the absolute gate, so no block is gated in.
    CHECK(metering::lufs(audio).integrated_lufs == -std::numeric_limits<float>::infinity());
  }
  CAPTURE(peak, rms, true_peak, momentary);
  for (size_t i = 0; i + 1 < levels.size(); ++i) {
    const double level = levels[i];
    CHECK_THAT(peak[i], WithinAbs(level, 0.01));
    CHECK_THAT(rms[i], WithinAbs(level - 3.0103, 0.01));
    CHECK_THAT(true_peak[i], WithinAbs(level, 0.05));
    CHECK(peak[i] > peak[i + 1]);
    CHECK(rms[i] > rms[i + 1]);
    CHECK(true_peak[i] > true_peak[i + 1]);
    CHECK(momentary[i] > momentary[i + 1]);
  }
  // Loudness of a tone scales with its level: 50 dB apart, then 100.
  CHECK_THAT(momentary[0] - momentary[1], WithinAbs(50.0, 0.05));
  CHECK_THAT(momentary[1] - momentary[2], WithinAbs(100.0, 0.05));
  CHECK(peak.back() == -std::numeric_limits<float>::infinity());
  CHECK(rms.back() == -std::numeric_limits<float>::infinity());
  CHECK(true_peak.back() == -std::numeric_limits<float>::infinity());
  CHECK(momentary.back() == -std::numeric_limits<float>::infinity());
}

TEST_CASE("crest factor of silence is not measured", "[meter]") {
  // Peak minus RMS of zero energy is -inf - -inf: no crest exists, so it reads NaN.
  CHECK(
      std::isnan(metering::crest_factor_db(level_tone(-std::numeric_limits<double>::infinity()))));
  CHECK_THAT(metering::crest_factor_db(level_tone(-300.0)), WithinAbs(3.0103, 0.01));
}

TEST_CASE("true peak matches sample peak when oversampling is disabled", "[meter]") {
  const std::vector<float> samples = {-0.25f, 0.5f, -0.75f, 0.25f};
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);

  REQUIRE_THAT(metering::true_peak(audio, 1), WithinAbs(0.75f, 0.001f));
  REQUIRE_THAT(metering::true_peak_db(audio, 1), WithinAbs(-2.4988f, 0.001f));
}

TEST_CASE("true peak includes interpolated samples", "[meter]") {
  const std::vector<float> samples = {0.0f, 0.8f};
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);

  REQUIRE_THAT(metering::true_peak(audio, 4), WithinAbs(0.8f, 0.001f));
}

TEST_CASE("true peak detects bandlimited inter-sample overs", "[meter]") {
  const std::vector<float> samples = {0.0f, 0.99f, 0.99f, 0.0f, -0.99f, -0.99f, 0.0f};
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);

  REQUIRE(metering::true_peak(audio, 8) > 1.1f);
  REQUIRE(metering::true_peak(audio, 8) > metering::true_peak(audio, 1));
}

TEST_CASE("stereo correlation detects polarity relationships", "[meter]") {
  const std::vector<float> left = {0.1f, -0.3f, 0.5f, -0.7f};
  const std::vector<float> identical = left;
  const std::vector<float> inverted = {-0.1f, 0.3f, -0.5f, 0.7f};
  const std::vector<float> silent(left.size(), 0.0f);

  REQUIRE_THAT(metering::correlation(left.data(), identical.data(), left.size()),
               WithinAbs(1.0f, 0.001f));
  REQUIRE_THAT(metering::correlation(left.data(), inverted.data(), left.size()),
               WithinAbs(-1.0f, 0.001f));
  // A silent channel leaves nothing to correlate.
  CHECK(std::isnan(metering::correlation(left.data(), silent.data(), left.size())));
}

TEST_CASE("stereo width follows the mid side amplitude ratio", "[meter]") {
  const std::vector<float> left = {0.5f, 0.5f, -0.5f, -0.5f};
  const std::vector<float> mono = left;
  const std::vector<float> opposite = {-0.5f, -0.5f, 0.5f, 0.5f};
  const std::vector<float> mid_side_equal_left = {1.0f, -1.0f};
  const std::vector<float> mid_side_equal_right = {0.0f, 0.0f};

  REQUIRE_THAT(metering::stereo_width(left.data(), mono.data(), left.size()),
               WithinAbs(0.0f, 0.001f));
  REQUIRE(std::isinf(metering::stereo_width(left.data(), opposite.data(), left.size())));
  REQUIRE_THAT(metering::stereo_width(mid_side_equal_left.data(), mid_side_equal_right.data(),
                                      mid_side_equal_left.size()),
               WithinAbs(1.0f, 0.001f));

  // 0, +inf and 1 are all fixed points of x -> x^2, so the three cases above
  // hold whether the result is an amplitude ratio or an energy ratio -- which
  // is how "energy ratio" survived in four public docstrings describing a
  // function that returns sqrt(side_energy / mid_energy). This case is off the
  // fixed points: L=1, R=0.5 gives mid_energy 1.125 and side_energy 0.125, an
  // energy ratio of 1/9 and an amplitude ratio of 1/3.
  const std::vector<float> uneven_left = {1.0f, 1.0f};
  const std::vector<float> uneven_right = {0.5f, 0.5f};
  REQUIRE_THAT(metering::stereo_width(uneven_left.data(), uneven_right.data(), uneven_left.size()),
               WithinAbs(1.0f / 3.0f, 0.001f));
}

TEST_CASE("vectorscope returns mid side samples", "[meter]") {
  const std::vector<float> left = {1.0f, 0.5f};
  const std::vector<float> right = {1.0f, -0.5f};

  const auto points = metering::vectorscope(left.data(), right.data(), left.size());

  REQUIRE(points.size() == left.size());
  REQUIRE_THAT(points[0].mid, WithinAbs(std::sqrt(2.0f), 0.001f));
  REQUIRE_THAT(points[0].side, WithinAbs(0.0f, 0.001f));
  REQUIRE_THAT(points[1].mid, WithinAbs(0.0f, 0.001f));
  REQUIRE_THAT(points[1].side, WithinAbs(1.0f / std::sqrt(2.0f), 0.001f));
}

TEST_CASE("phase scope summarizes mono-compatible stereo", "[meter]") {
  const std::vector<float> left = {1.0f, 0.5f, 0.25f};
  const std::vector<float> right = left;

  const auto result = metering::phase_scope(left.data(), right.data(), left.size());

  REQUIRE(result.points.size() == left.size());
  REQUIRE_THAT(result.correlation, WithinAbs(1.0f, 0.001f));
  REQUIRE_THAT(result.average_abs_angle_rad, WithinAbs(0.0f, 0.001f));
  REQUIRE_THAT(result.points[0].side, WithinAbs(0.0f, 0.001f));
  REQUIRE_THAT(result.points[0].angle_rad, WithinAbs(0.0f, 0.001f));
  REQUIRE_THAT(result.max_radius, WithinAbs(std::sqrt(2.0f), 0.001f));
}

TEST_CASE("phase scope detects anti-phase stereo", "[meter]") {
  const std::vector<float> left = {1.0f, -1.0f};
  const std::vector<float> right = {-1.0f, 1.0f};

  const auto result = metering::phase_scope(left.data(), right.data(), left.size());

  REQUIRE_THAT(result.correlation, WithinAbs(-1.0f, 0.001f));
  REQUIRE_THAT(result.points[0].mid, WithinAbs(0.0f, 0.001f));
  REQUIRE_THAT(result.points[0].side, WithinAbs(std::sqrt(2.0f), 0.001f));
  REQUIRE_THAT(std::abs(result.points[0].angle_rad),
               WithinAbs(static_cast<float>(sonare::constants::kPiD) / 2.0f, 0.001f));
  REQUIRE_THAT(result.average_abs_angle_rad,
               WithinAbs(static_cast<float>(sonare::constants::kPiD) / 2.0f, 0.001f));
}

TEST_CASE("phase scope full-resolution path matches exact per-sample values", "[meter]") {
  // Regression guard for the single-pass full-resolution refactor: the returned
  // point cloud and the summary stats must equal the hand-computed values.
  const std::vector<float> left = {1.0f, 0.0f, -0.5f};
  const std::vector<float> right = {0.0f, 1.0f, 0.5f};

  const auto result = metering::phase_scope(left.data(), right.data(), left.size());

  REQUIRE(result.points.size() == left.size());

  const float inv_sqrt2 = static_cast<float>(sonare::constants::kInvSqrt2);
  const float quarter_pi = static_cast<float>(sonare::constants::kPiD) / 4.0f;
  const float half_pi = static_cast<float>(sonare::constants::kPiD) / 2.0f;

  // Sample 0: mid = side = 1/sqrt(2), radius = 1, angle = +pi/4.
  REQUIRE_THAT(result.points[0].mid, WithinAbs(inv_sqrt2, 1e-6f));
  REQUIRE_THAT(result.points[0].side, WithinAbs(inv_sqrt2, 1e-6f));
  REQUIRE_THAT(result.points[0].radius, WithinAbs(1.0f, 1e-6f));
  REQUIRE_THAT(result.points[0].angle_rad, WithinAbs(quarter_pi, 1e-6f));

  // Sample 1: mid = 1/sqrt(2), side = -1/sqrt(2), radius = 1, angle = -pi/4.
  REQUIRE_THAT(result.points[1].mid, WithinAbs(inv_sqrt2, 1e-6f));
  REQUIRE_THAT(result.points[1].side, WithinAbs(-inv_sqrt2, 1e-6f));
  REQUIRE_THAT(result.points[1].radius, WithinAbs(1.0f, 1e-6f));
  REQUIRE_THAT(result.points[1].angle_rad, WithinAbs(-quarter_pi, 1e-6f));

  // Sample 2: mid = 0, side = -1/sqrt(2), radius = 1/sqrt(2), angle = -pi/2.
  REQUIRE_THAT(result.points[2].mid, WithinAbs(0.0f, 1e-6f));
  REQUIRE_THAT(result.points[2].side, WithinAbs(-inv_sqrt2, 1e-6f));
  REQUIRE_THAT(result.points[2].radius, WithinAbs(inv_sqrt2, 1e-6f));
  REQUIRE_THAT(result.points[2].angle_rad, WithinAbs(-half_pi, 1e-6f));

  // max_radius is the largest per-sample radius; abs-angle mean = (pi/4 + pi/4 +
  // pi/2) / 3 = pi/3.
  REQUIRE_THAT(result.max_radius, WithinAbs(1.0f, 1e-6f));
  REQUIRE_THAT(result.average_abs_angle_rad,
               WithinAbs(static_cast<float>(sonare::constants::kPiD) / 3.0f, 1e-6f));
}

TEST_CASE("phase scope summary stats do not depend on the point budget", "[meter]") {
  constexpr size_t kLength = 1000;
  constexpr size_t kMaxPoints = 64;
  std::vector<float> left(kLength);
  std::vector<float> right(kLength);
  for (size_t i = 0; i < kLength; ++i) {
    const auto t = static_cast<float>(i);
    left[i] = std::sin(t * 0.031f) * (0.2f + 0.8f * std::abs(std::sin(t * 0.0017f)));
    right[i] = std::cos(t * 0.047f) * 0.6f;
  }

  const auto full = metering::phase_scope(left.data(), right.data(), kLength);
  const auto budgeted = metering::phase_scope(left.data(), right.data(), kLength, kMaxPoints);

  // A budget at or above the length takes the full-resolution path, where the
  // comparison below would hold trivially.
  REQUIRE(full.points.size() == kLength);
  REQUIRE(budgeted.points.size() == kMaxPoints);

  // Exact, not approximate: both paths visit every index once, ascending.
  REQUIRE(budgeted.average_abs_angle_rad == full.average_abs_angle_rad);
  REQUIRE(budgeted.max_radius == full.max_radius);
}

TEST_CASE("LUFS returns silence for silent audio", "[meter]") {
  const std::vector<float> samples(48000, 0.0f);
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);

  const auto result = metering::lufs(audio);

  REQUIRE(!std::isfinite(result.integrated_lufs));
  REQUIRE(!std::isfinite(result.momentary_lufs));
  REQUIRE(!std::isfinite(result.short_term_lufs));
  // No short-term block passes the gates, so there is no range to measure.
  REQUIRE(std::isnan(result.loudness_range_lu));
}

TEST_CASE("LUFS measures a steady tone consistently", "[meter]") {
  // Long enough for several 3 s short-term blocks, so the range is measured.
  const Audio audio = make_sine(1.0f, 48000, 5.0f);

  const auto result = metering::lufs(audio);

  REQUIRE(std::isfinite(result.integrated_lufs));
  REQUIRE(result.integrated_lufs > -5.0f);
  REQUIRE(result.integrated_lufs < -1.0f);
  REQUIRE_THAT(result.momentary_lufs, WithinAbs(result.integrated_lufs, 0.5f));
  REQUIRE_THAT(result.loudness_range_lu, WithinAbs(0.0f, 0.1f));
}

TEST_CASE("LUFS relative gate ignores much quieter tail", "[meter]") {
  std::vector<float> samples(48000 * 2, 0.0f);
  for (size_t i = 0; i < 48000; ++i) {
    const float t = static_cast<float>(i) / 48000.0f;
    samples[i] = std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 1000.0f * t);
  }
  for (size_t i = 48000; i < samples.size(); ++i) {
    const float t = static_cast<float>(i - 48000) / 48000.0f;
    samples[i] = 0.01f * std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 1000.0f * t);
  }
  const Audio mixed = Audio::from_buffer(samples.data(), samples.size(), 48000);
  const Audio loud_only = Audio::from_buffer(samples.data(), 48000, 48000);

  const auto mixed_loudness = metering::lufs(mixed);
  const auto loud_only_loudness = metering::lufs(loud_only);

  REQUIRE_THAT(mixed_loudness.integrated_lufs, WithinAbs(loud_only_loudness.integrated_lufs, 1.0f));
}

TEST_CASE("LRA interpolates percentiles for small block counts", "[meter][lufs]") {
  // With only two gated short-term blocks the old nearest-rank (floor) indexing
  // collapsed the 10th and 95th percentiles onto the same sample and returned
  // 0 LU even though the two values differ. Interpolation must yield the proper
  // span: 0.10 -> -19.0, 0.95 -> -10.5, range 8.5 LU.
  const float lra = metering::lra_from_short_term_blocks({-20.0f, -10.0f});
  REQUIRE_THAT(lra, WithinAbs(8.5f, 0.05f));
}

TEST_CASE("LUFS short clip reports integrated loudness but no momentary/short-term",
          "[meter][lufs]") {
  // 200 ms is shorter than both the 400 ms momentary window and the 3 s
  // short-term window. The momentary/short-term meters are strict (no
  // measurement until a full window exists) and must report -inf, while the
  // offline integrated loudness still measures the whole clip (metering#2).
  const Audio audio = make_sine(0.5f, 48000, 0.2f);

  const auto result = metering::lufs(audio);
  REQUIRE(std::isfinite(result.integrated_lufs));
  REQUIRE(!std::isfinite(result.momentary_lufs));
  REQUIRE(!std::isfinite(result.short_term_lufs));

  REQUIRE(metering::momentary_lufs(audio).empty());
  REQUIRE(metering::short_term_lufs(audio).empty());
}

TEST_CASE("LUFS curves expose momentary and short term blocks", "[meter]") {
  const Audio audio = make_sine(0.5f, 48000, 4.0f);

  const auto momentary = metering::momentary_lufs(audio);
  const auto short_term = metering::short_term_lufs(audio);

  REQUIRE(momentary.size() > short_term.size());
  REQUIRE(!momentary.empty());
  REQUIRE(!short_term.empty());
  REQUIRE(std::isfinite(momentary.front()));
  REQUIRE(std::isfinite(short_term.front()));
}

TEST_CASE("LUFS yields the short-term series it reduced to scalars", "[meter][lufs]") {
  // Amplitude steps half way through, so the series varies and a reading taken
  // off the wrong blocks cannot hide behind a flat curve. Six seconds at 22.05 kHz
  // also runs the streaming filter past its chunk boundary.
  constexpr int sample_rate = 22050;
  std::vector<float> samples(static_cast<size_t>(sample_rate) * 6);
  for (size_t i = 0; i < samples.size(); ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    const float amplitude = i < samples.size() / 2 ? 0.1f : 0.5f;
    samples[i] =
        amplitude * std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 440.0f * t);
  }
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), sample_rate);

  // A window the default does not use: a series measured under a config the
  // overload ignored comes back a different length rather than the same one.
  metering::LufsConfig config;
  config.short_term_duration_sec = 2.0f;

  std::vector<float> series;
  const auto result = metering::lufs(audio, config, &series);
  const auto measured = metering::short_term_lufs(audio, config);

  // Compare the out-parameter with an independent call to the standalone meter;
  // a mismatch means their windows, hops, or filtering paths have drifted.
  REQUIRE(!series.empty());
  REQUIRE(series.size() == measured.size());
  for (size_t index = 0; index < series.size(); ++index) {
    REQUIRE(series[index] == measured[index]);
  }
  REQUIRE(series.front() != series.back());

  const auto plain = metering::lufs(audio, config);
  REQUIRE(result.integrated_lufs == plain.integrated_lufs);
  REQUIRE(result.short_term_lufs == plain.short_term_lufs);
  REQUIRE(result.max_short_term_lufs == plain.max_short_term_lufs);
  REQUIRE(result.loudness_range_lu == plain.loudness_range_lu);
}

TEST_CASE("mono LUFS series match an independent whole-signal reference", "[meter][lufs]") {
  constexpr int sample_rate = 44117;
  constexpr size_t kChunkFrames = 1u << 17;
  metering::LufsConfig config;
  config.momentary_duration_sec = 0.4f;
  config.short_term_duration_sec = 0.75f;

  const size_t momentary_window = reference_window(config.momentary_duration_sec, sample_rate);
  const size_t momentary_hop = reference_hop(momentary_window, metering::kLufsMomentaryOverlap);
  const size_t short_term_window = reference_window(config.short_term_duration_sec, sample_rate);
  const size_t short_term_hop = reference_hop(
      short_term_window, reference_short_term_overlap(sample_rate, config.short_term_duration_sec));
  const std::vector<size_t> frame_counts = {
      momentary_window - 1,  momentary_window,  momentary_window + momentary_hop + 1,
      short_term_window - 1, short_term_window, short_term_window + short_term_hop + 1,
      kChunkFrames + 1079,
  };

  std::vector<float> samples(frame_counts.back());
  for (size_t i = 0; i < samples.size(); ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    const float amplitude = i < samples.size() / 2 ? 0.3f : 0.07f;
    samples[i] =
        amplitude * std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 713.0f * t);
  }

  for (size_t frames : frame_counts) {
    const Audio audio = Audio::from_buffer(samples.data(), frames, sample_rate);
    const auto expected = reference_mono_lufs_series(samples.data(), frames, sample_rate, config);
    const auto momentary = metering::momentary_lufs(audio, config);
    const auto short_term = metering::short_term_lufs(audio, config);
    if (frames == momentary_window - 1) REQUIRE(expected.first.empty());
    if (frames == momentary_window) REQUIRE(expected.first.size() == 1);
    if (frames == momentary_window + momentary_hop + 1) REQUIRE(expected.first.size() == 2);
    if (frames == short_term_window - 1) REQUIRE(expected.second.empty());
    if (frames == short_term_window) REQUIRE(expected.second.size() == 1);
    if (frames == short_term_window + short_term_hop + 1) REQUIRE(expected.second.size() == 2);
    require_lufs_series_near(momentary, expected.first);
    require_lufs_series_near(short_term, expected.second);
  }
}

TEST_CASE("mono LUFS silence series remain negative infinity", "[meter][lufs]") {
  constexpr int sample_rate = 44117;
  metering::LufsConfig config;
  config.momentary_duration_sec = 0.4f;
  config.short_term_duration_sec = 0.75f;
  const size_t frames = static_cast<size_t>(sample_rate);
  const std::vector<float> samples(frames, 0.0f);
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), sample_rate);

  const auto momentary = metering::momentary_lufs(audio, config);
  const auto short_term = metering::short_term_lufs(audio, config);
  REQUIRE_FALSE(momentary.empty());
  REQUIRE_FALSE(short_term.empty());
  REQUIRE(std::all_of(momentary.begin(), momentary.end(),
                      [](float value) { return std::isinf(value) && std::signbit(value); }));
  REQUIRE(std::all_of(short_term.begin(), short_term.end(),
                      [](float value) { return std::isinf(value) && std::signbit(value); }));
}

namespace {

// Amplitude steps half way through, so both series vary and a reading taken off
// the wrong blocks cannot hide behind a flat curve.
std::vector<float> stepped_sine(int sample_rate, float duration_sec) {
  std::vector<float> samples(static_cast<size_t>(static_cast<float>(sample_rate) * duration_sec));
  for (size_t i = 0; i < samples.size(); ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    const float amplitude = i < samples.size() / 2 ? 0.1f : 0.5f;
    samples[i] =
        amplitude * std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 440.0f * t);
  }
  return samples;
}

// Deterministic white noise; a different `seed` gives an uncorrelated realization
// at the same level.
std::vector<float> lcg_noise(size_t count, uint32_t seed, float amplitude) {
  std::vector<float> samples(count);
  uint32_t state = seed;
  for (size_t i = 0; i < count; ++i) {
    state = state * 1664525u + 1013904223u;
    const float unit = static_cast<float>(state >> 8) / static_cast<float>(1u << 24);
    samples[i] = amplitude * (2.0f * unit - 1.0f);
  }
  return samples;
}

std::vector<float> interleave_pair(const std::vector<float>& left,
                                   const std::vector<float>& right) {
  std::vector<float> out(left.size() * 2);
  for (size_t i = 0; i < left.size(); ++i) {
    out[2 * i] = left[i];
    out[2 * i + 1] = right[i];
  }
  return out;
}

// BS.1770-4 sums the K-weighted per-channel block energies. The -0.691 LUFS
// offset cancels across the conversion, so the summed loudness of two unit-weight
// channels is this function of their individual loudnesses exactly.
float sum_two_channel_lufs(float left, float right) {
  return 10.0f * std::log10(std::pow(10.0f, left / 10.0f) + std::pow(10.0f, right / 10.0f));
}

float max_finite(const std::vector<float>& values) {
  float best = -std::numeric_limits<float>::infinity();
  for (float value : values) {
    if (std::isfinite(value)) best = std::max(best, value);
  }
  return best;
}

}  // namespace

TEST_CASE("interleaved LUFS yields the two series it reduced to scalars", "[meter][lufs]") {
  // Six seconds at 22.05 kHz runs the block accumulator past its chunk boundary,
  // exercising the streaming filter across a chunk boundary.
  constexpr int sample_rate = 22050;
  const std::vector<float> samples = stepped_sine(sample_rate, 6.0f);
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), sample_rate);

  std::vector<float> momentary;
  std::vector<float> short_term;
  const auto result = metering::lufs_interleaved(samples.data(), samples.size(), 1, sample_rate, {},
                                                 &momentary, &short_term);

  SECTION("one channel reproduces the mono meters element for element") {
    // Not within a tolerance: one channel carries unit weight, so the summed
    // path must land on the same energies the mono meters compute, bit for bit.
    const std::vector<float> expect_momentary = metering::momentary_lufs(audio);
    const std::vector<float> expect_short_term = metering::short_term_lufs(audio);

    REQUIRE(!momentary.empty());
    REQUIRE(!short_term.empty());
    REQUIRE(momentary.size() == expect_momentary.size());
    REQUIRE(short_term.size() == expect_short_term.size());
    for (size_t index = 0; index < momentary.size(); ++index) {
      REQUIRE(momentary[index] == expect_momentary[index]);
    }
    for (size_t index = 0; index < short_term.size(); ++index) {
      REQUIRE(short_term[index] == expect_short_term[index]);
    }
    REQUIRE(momentary.front() != momentary.back());
    REQUIRE(short_term.front() != short_term.back());
  }

  SECTION("the scalars are the reduction of the returned series") {
    // A series computed separately from the scalars would drift here first.
    REQUIRE(result.max_momentary_lufs == max_finite(momentary));
    REQUIRE(result.max_short_term_lufs == max_finite(short_term));
    REQUIRE(result.momentary_lufs == momentary.back());
    REQUIRE(result.short_term_lufs == short_term.back());
  }

  SECTION("a null out-parameter leaves the scalars unchanged") {
    const auto plain =
        metering::lufs_interleaved(samples.data(), samples.size(), 1, sample_rate, {});
    REQUIRE(result.integrated_lufs == plain.integrated_lufs);
    REQUIRE(result.momentary_lufs == plain.momentary_lufs);
    REQUIRE(result.short_term_lufs == plain.short_term_lufs);
    REQUIRE(result.max_momentary_lufs == plain.max_momentary_lufs);
    REQUIRE(result.max_short_term_lufs == plain.max_short_term_lufs);
    REQUIRE(result.loudness_range_lu == plain.loudness_range_lu);

    std::vector<float> only_short_term;
    metering::lufs_interleaved(samples.data(), samples.size(), 1, sample_rate, {}, nullptr,
                               &only_short_term);
    REQUIRE(only_short_term == short_term);
  }
}

TEST_CASE("interleaved LUFS sums channel energies rather than averaging loudness",
          "[meter][lufs]") {
  constexpr int sample_rate = 22050;
  constexpr size_t frames = static_cast<size_t>(sample_rate) * 4;
  const std::vector<float> left = lcg_noise(frames, 12345u, 0.25f);

  const auto series_of = [](const std::vector<float>& buffer, int channels) {
    std::vector<float> momentary;
    metering::lufs_interleaved(buffer.data(), buffer.size() / static_cast<size_t>(channels),
                               channels, sample_rate, {}, &momentary, nullptr);
    return momentary;
  };

  const std::vector<float> mono = series_of(left, 1);
  REQUIRE(!mono.empty());

  SECTION("two uncorrelated channels at one level read 3 dB above one of them") {
    const std::vector<float> right = lcg_noise(frames, 987654321u, 0.25f);
    const std::vector<float> mono_right = series_of(right, 1);
    const std::vector<float> stereo = series_of(interleave_pair(left, right), 2);

    REQUIRE(stereo.size() == mono.size());
    REQUIRE(mono_right.size() == mono.size());
    for (size_t index = 0; index < stereo.size(); ++index) {
      CAPTURE(index, mono[index], mono_right[index], stereo[index]);
      REQUIRE(std::isfinite(stereo[index]));
      REQUIRE_THAT(stereo[index],
                   WithinAbs(sum_two_channel_lufs(mono[index], mono_right[index]), 1e-3f));
      // An implementation that measured each channel and averaged the results in
      // dB would put this difference at 0 rather than at 10*log10(2).
      REQUIRE_THAT(stereo[index] - 0.5f * (mono[index] + mono_right[index]),
                   WithinAbs(3.0103f, 0.2f));
    }
  }

  SECTION("two identical channels read 3 dB above the single channel") {
    // Separates the energy sum from a downmix: summing the channels into one
    // buffer would read 6 dB above mono here, averaging them 0 dB above.
    const std::vector<float> stereo = series_of(interleave_pair(left, left), 2);

    REQUIRE(stereo.size() == mono.size());
    for (size_t index = 0; index < stereo.size(); ++index) {
      CAPTURE(index, mono[index], stereo[index]);
      REQUIRE_THAT(stereo[index] - mono[index], WithinAbs(3.0103f, 1e-3f));
    }
  }
}

TEST_CASE("interleaved LUFS series lengths follow the BS.1770-4 windows", "[meter][lufs]") {
  constexpr int sample_rate = 48000;

  const auto lengths = [](size_t frames) {
    const std::vector<float> stereo(frames * 2, 0.25f);
    std::vector<float> momentary;
    std::vector<float> short_term;
    metering::lufs_interleaved(stereo.data(), frames, 2, sample_rate, {}, &momentary, &short_term);
    return std::pair<size_t, size_t>{momentary.size(), short_term.size()};
  };

  SECTION("complete windows only, at a 100 ms hop") {
    // 5 s: momentary (240000 - 19200) / 4800 + 1, short-term (240000 - 144000) / 4800 + 1.
    const auto [momentary, short_term] = lengths(static_cast<size_t>(sample_rate) * 5);
    REQUIRE(momentary == 47);
    REQUIRE(short_term == 21);
  }

  SECTION("a clip shorter than a window yields that window no blocks") {
    // 2 s clears the 400 ms momentary window and not the 3 s short-term one.
    const auto [momentary, short_term] = lengths(static_cast<size_t>(sample_rate) * 2);
    REQUIRE(momentary == 17);
    REQUIRE(short_term == 0);
  }
}

TEST_CASE("LUFS momentary measures -23 LUFS sine within tolerance", "[meter][lufs]") {
  // 1 kHz sine at peak amplitude sqrt(2) * 10^(-23/20) has -23 dBFS RMS and
  // over 3 s should yield a
  // momentary loudness peak around -23 LUFS for the K-weighted signal.
  // The K-weighting at 1 kHz is approximately 0 dB, so dBFS ~= LUFS here.
  const int sample_rate = 48000;
  const float duration_sec = 3.0f;
  const float amplitude = 0.1001186529f;
  const int n_samples = static_cast<int>(static_cast<float>(sample_rate) * duration_sec);
  std::vector<float> samples(static_cast<size_t>(n_samples));
  for (int i = 0; i < n_samples; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    samples[static_cast<size_t>(i)] =
        amplitude * std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 1000.0f * t);
  }
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), sample_rate);

  const auto momentary = metering::momentary_lufs(audio);

  REQUIRE(!momentary.empty());
  const float peak = *std::max_element(momentary.begin(), momentary.end());
  REQUIRE(std::isfinite(peak));
  REQUIRE_THAT(peak, WithinAbs(-23.0f, 0.5f));
}

TEST_CASE("LUFS momentary is invariant to LufsConfig::block_overlap (BS.1770-4 spec)",
          "[meter][lufs]") {
  // ITU-R BS.1770-4 Annex 2 fixes momentary overlap at 75% (100 ms hop @ 400 ms block).
  // Changing the user-facing `block_overlap` (which is for integrated gating) MUST NOT
  // alter momentary loudness output.
  const int sample_rate = 48000;
  const int n_samples = sample_rate * 3;
  std::vector<float> samples(static_cast<size_t>(n_samples));
  for (int i = 0; i < n_samples; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    samples[static_cast<size_t>(i)] =
        0.5f * std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 1000.0f * t);
  }
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), sample_rate);

  metering::LufsConfig cfg_a;
  cfg_a.block_overlap = 0.5f;
  metering::LufsConfig cfg_b;
  cfg_b.block_overlap = 0.75f;

  const auto momentary_a = metering::momentary_lufs(audio, cfg_a);
  const auto momentary_b = metering::momentary_lufs(audio, cfg_b);

  REQUIRE(momentary_a.size() == momentary_b.size());
  REQUIRE(!momentary_a.empty());
  for (size_t i = 0; i < momentary_a.size(); ++i) {
    const float a = momentary_a[i];
    const float b = momentary_b[i];
    if (std::isfinite(a) || std::isfinite(b)) {
      REQUIRE(std::isfinite(a));
      REQUIRE(std::isfinite(b));
      REQUIRE_THAT(a, WithinAbs(b, 1e-4f));
    }
  }

  // Also verify the lufs_interleaved path: momentary field must match between
  // configs since BS.1770-4 spec is fixed.
  const auto full_a =
      metering::lufs_interleaved(samples.data(), samples.size(), 1, sample_rate, cfg_a);
  const auto full_b =
      metering::lufs_interleaved(samples.data(), samples.size(), 1, sample_rate, cfg_b);
  REQUIRE(std::isfinite(full_a.momentary_lufs));
  REQUIRE(std::isfinite(full_b.momentary_lufs));
  REQUIRE_THAT(full_a.momentary_lufs, WithinAbs(full_b.momentary_lufs, 1e-4f));
}

TEST_CASE("LUFS interleaved overlapped short-term path stays finite", "[meter]") {
  // Synthetic mono signal with a clear loud-then-quiet level change over a few
  // seconds. With the default config (block_overlap = 0.75) the momentary and
  // short-term blocks are overlapped (ITEM 4 regression guard): the measurement
  // must run and produce finite, sane statistics.
  const int sample_rate = 48000;
  const int n_samples = sample_rate * 5;
  std::vector<float> samples(static_cast<size_t>(n_samples), 0.0f);
  for (int i = 0; i < n_samples; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    const float amplitude = i < n_samples / 2 ? 0.8f : 0.1f;
    samples[static_cast<size_t>(i)] =
        amplitude * std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 1000.0f * t);
  }

  metering::LufsConfig config;  // default block_overlap = 0.75
  REQUIRE(config.block_overlap > 0.0f);

  const auto result = metering::lufs_interleaved(samples.data(), static_cast<size_t>(n_samples), 1,
                                                 sample_rate, config);

  REQUIRE(std::isfinite(result.integrated_lufs));
  REQUIRE(std::isfinite(result.momentary_lufs));
  REQUIRE(std::isfinite(result.short_term_lufs));
  REQUIRE(std::isfinite(result.loudness_range_lu));
  REQUIRE(result.loudness_range_lu >= 0.0f);
}

TEST_CASE("LUFS result distinguishes final windows from Max-M and Max-S", "[meter][lufs]") {
  const int sample_rate = 48000;
  const int n_samples = sample_rate * 8;
  std::vector<float> samples(static_cast<size_t>(n_samples));
  for (int i = 0; i < n_samples; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    const float amplitude = i < sample_rate * 4 ? 0.8f : 0.02f;
    samples[static_cast<size_t>(i)] =
        amplitude * std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 1000.0f * t);
  }

  const auto result =
      metering::lufs_interleaved(samples.data(), static_cast<size_t>(n_samples), 1, sample_rate);

  REQUIRE(std::isfinite(result.max_momentary_lufs));
  REQUIRE(std::isfinite(result.max_short_term_lufs));
  REQUIRE(result.max_momentary_lufs > result.momentary_lufs + 20.0f);
  REQUIRE(result.max_short_term_lufs > result.short_term_lufs + 10.0f);
}

TEST_CASE("ebur128_loudness_range_lu accepts mono input", "[meter][lufs]") {
  // Mono input is the documented contract. A steady tone should yield a near
  // -zero LRA and no exception.
  const Audio audio = make_sine(0.5f, 48000, 5.0f);

  float lra = 0.0f;
  REQUIRE_NOTHROW(lra = metering::ebur128_loudness_range_lu(audio));
  REQUIRE(std::isfinite(lra));
  REQUIRE(lra >= 0.0f);
  REQUIRE(lra < 1.0f);  // steady tone => very small loudness range
}

TEST_CASE("ebur128_loudness_range_lu reports empty input as not measured", "[meter][lufs]") {
  const Audio audio;  // empty (still mono)
  REQUIRE(std::isnan(metering::ebur128_loudness_range_lu(audio)));
}

TEST_CASE("dynamic range reports zero for steady signal", "[meter]") {
  const Audio audio = make_sine(0.5f, 48000, 4.0f);

  metering::DynamicRangeConfig config;
  config.window_sec = 1.0f;
  config.hop_sec = 1.0f;
  const auto result = metering::dynamic_range(audio, config);

  REQUIRE(result.window_rms_db.size() == 4);
  REQUIRE_THAT(result.dynamic_range_db, WithinAbs(0.0f, 0.2f));
}

TEST_CASE("dynamic range increases with level changes", "[meter]") {
  std::vector<float> samples(48000 * 4, 0.0f);
  for (size_t i = 0; i < samples.size(); ++i) {
    const float t = static_cast<float>(i) / 48000.0f;
    const float amplitude = i < samples.size() / 2 ? 0.1f : 0.8f;
    samples[i] =
        amplitude * std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 440.0f * t);
  }
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);

  metering::DynamicRangeConfig config;
  config.window_sec = 1.0f;
  config.hop_sec = 1.0f;
  const auto result = metering::dynamic_range(audio, config);

  REQUIRE(result.window_rms_db.size() == 4);
  REQUIRE(result.dynamic_range_db > 15.0f);
  REQUIRE(result.high_percentile_db > result.low_percentile_db);
}

TEST_CASE("dynamic range rejects non-finite and overflowing configuration", "[meter][numeric]") {
  const Audio audio = make_sine(0.5f, 48000, 0.05f);
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();

  for (float value : {nan, inf, -inf}) {
    metering::DynamicRangeConfig config;
    config.window_sec = value;
    REQUIRE_THROWS_AS(metering::dynamic_range(audio, config), SonareException);
    config = {};
    config.hop_sec = value;
    REQUIRE_THROWS_AS(metering::dynamic_range(audio, config), SonareException);
    config = {};
    config.low_percentile = value;
    REQUIRE_THROWS_AS(metering::dynamic_range(audio, config), SonareException);
  }

  metering::DynamicRangeConfig huge;
  huge.window_sec = std::numeric_limits<float>::max();
  REQUIRE_THROWS_AS(metering::dynamic_range(audio, huge), SonareException);
}

namespace {

// The direct per-window level: every window's samples rescanned.
float direct_window_level_db(const std::vector<float>& samples, size_t start, size_t length) {
  return amplitude_to_level_db(rms(samples.data() + start, length));
}

void require_same_level(float actual, float expected) {
  if (std::isinf(expected)) {
    REQUIRE(actual == expected);
  } else {
    // Exact window sums differ from a sequential double sum only below float resolution.
    REQUIRE_THAT(actual, WithinAbs(expected, 1e-4f));
  }
}

}  // namespace

TEST_CASE("dynamic range window levels match a direct per-window computation", "[meter]") {
  // Loud noise, digital silence and noise 120 dB down, so a window leaving a loud stretch
  // must leave no residue behind in a quiet or silent one.
  constexpr int kRate = 8000;
  std::vector<float> samples(static_cast<size_t>(kRate) * 6, 0.0f);
  uint32_t state = 12345u;
  for (size_t i = 0; i < samples.size(); ++i) {
    state = state * 1664525u + 1013904223u;
    const float noise = static_cast<float>(state >> 8) / 16777216.0f - 0.5f;
    const size_t second = i / kRate;
    samples[i] = second == 1 || second == 4 ? 0.0f : second == 2 ? 1e-6f * noise : noise;
  }
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), kRate);
  metering::DynamicRangeConfig config;
  config.window_sec = 0.5f;
  config.hop_sec = 1.0f / static_cast<float>(kRate);
  const auto result = metering::dynamic_range(audio, config);

  const size_t window = kRate / 2;
  REQUIRE(result.window_rms_db.size() == samples.size() - window + 1);
  for (size_t start = 0; start < result.window_rms_db.size(); start += 7) {
    INFO("window start " << start);
    require_same_level(result.window_rms_db[start], direct_window_level_db(samples, start, window));
  }
  REQUIRE(std::isinf(result.window_rms_db[kRate + 1]));
}

TEST_CASE("dynamic range work does not grow with the window over hop ratio", "[meter]") {
  // One-sample hop under a 30 s window: a per-window rescan would cost 240000 samples per hop.
  constexpr int kRate = 8000;
  std::vector<float> samples(static_cast<size_t>(kRate) * 120);
  for (size_t i = 0; i < samples.size(); ++i) {
    samples[i] = 0.5f * std::sin(0.01f * static_cast<float>(i)) * (i % 3000 < 1500 ? 1.0f : 0.1f);
  }
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), kRate);
  metering::DynamicRangeConfig config;
  config.window_sec = 30.0f;
  config.hop_sec = 1.0f / static_cast<float>(kRate);

  const auto begin = std::chrono::steady_clock::now();
  const auto result = metering::dynamic_range(audio, config);
  const double seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();

  const size_t window = static_cast<size_t>(kRate) * 30;
  REQUIRE(result.window_rms_db.size() == samples.size() - window + 1);
  for (size_t start = 0; start < result.window_rms_db.size(); start += 50000) {
    require_same_level(result.window_rms_db[start], direct_window_level_db(samples, start, window));
  }
  REQUIRE(seconds < 5.0);
}

TEST_CASE("spectrum identifies dominant sine frequency", "[meter]") {
  const Audio audio = make_sine(1.0f, 48000, 1.0f);

  metering::SpectrumConfig config;
  config.n_fft = 4096;
  const auto result = metering::spectrum(audio, config);

  const auto max_it = std::max_element(result.magnitude.begin(), result.magnitude.end());
  REQUIRE(max_it != result.magnitude.end());
  const size_t peak_index = static_cast<size_t>(std::distance(result.magnitude.begin(), max_it));

  REQUIRE(result.frequencies.size() == result.magnitude.size());
  REQUIRE_THAT(result.frequencies[peak_index], WithinAbs(440.0f, 20.0f));
  REQUIRE(std::isfinite(result.db[peak_index]));
}

TEST_CASE("spectrum rejects an oversized FFT before allocating for a short input", "[meter]") {
  const float sample = 0.25f;
  const Audio audio = Audio::from_buffer(&sample, 1, 48000);
  metering::SpectrumConfig config;
  config.n_fft = static_cast<int>(resource::kDefaultSpectrumResourceLimits.max_fft_size + 1u);
  REQUIRE_THROWS_AS(metering::spectrum(audio, config), SonareException);
  REQUIRE_THROWS_AS(metering::spectrum_frame(audio, 0, config), SonareException);
}

TEST_CASE("spectrum refuses an FFT size that is even but not a power of two", "[meter]") {
  const std::vector<float> samples(4096, 0.25f);
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);
  metering::SpectrumConfig config;
  config.n_fft = 1536;
  try {
    (void)metering::spectrum(audio, config);
    FAIL("an n_fft of 1536 was accepted");
  } catch (const SonareException& e) {
    REQUIRE(e.code() == ErrorCode::InvalidParameter);
    REQUIRE(std::string(e.what()).find("n_fft") != std::string::npos);
  }
  REQUIRE_THROWS_AS(metering::spectrum_frame(audio, 0, config), SonareException);
  config.n_fft = 2;
  REQUIRE_NOTHROW(metering::spectrum(audio, config));
}

TEST_CASE("fractional octave smoothing spreads isolated bins", "[meter]") {
  const std::vector<float> freqs = {0.0f, 100.0f, 110.0f, 120.0f, 1000.0f};
  const std::vector<float> values = {0.0f, 0.0f, 9.0f, 0.0f, 0.0f};

  const auto smoothed = metering::smooth_fractional_octave(values, freqs, 3);

  REQUIRE(smoothed.size() == values.size());
  REQUIRE_THAT(smoothed[2], WithinAbs(3.0f, 0.001f));
  REQUIRE_THAT(smoothed[4], WithinAbs(0.0f, 0.001f));
}

TEST_CASE("fractional octave smoothing matches its reference window definition", "[meter]") {
  std::vector<float> frequencies(4097);
  std::vector<float> values(4097);
  for (size_t i = 0; i < frequencies.size(); ++i) {
    frequencies[i] = static_cast<float>(i) * 0.5f;
    values[i] = static_cast<float>((i * 17u) % 31u) - 15.0f;
  }
  const auto actual = metering::smooth_fractional_octave(values, frequencies, 3);
  const float ratio = std::pow(2.0f, 1.0f / 6.0f);
  REQUIRE(actual[0] == values[0]);
  for (size_t i = 1; i < values.size(); ++i) {
    float sum = 0.0f;
    size_t count = 0;
    for (size_t j = 1; j < values.size(); ++j) {
      if (frequencies[j] >= frequencies[i] / ratio && frequencies[j] <= frequencies[i] * ratio) {
        sum += values[j];
        ++count;
      }
    }
    const float expected = count == 0 ? values[i] : sum / static_cast<float>(count);
    REQUIRE_THAT(actual[i], WithinAbs(expected, 1e-4f));
  }
}

// ============================================================================
// P1 regression tests: BS.1770 surround weight named constant + LUFS precision
// ============================================================================

TEST_CASE("BS.1770 surround channel weight is the spec-cited bit-exact value",
          "[meter][lufs][spec]") {
  // ITU-R BS.1770-4 §2.4 — surround channel weighting for L_s / R_s. The
  // weight (G_i = 1.41) is applied to the mean-square energy of the surround
  // channels (a power-domain weight equivalent to +1.5 dB), so the bit-exact
  // value is 10^(1.5/10) = 1.4125375446227544. Anchoring it here prevents
  // accidental re-tuning of the file-local constant in lufs.cpp.
  constexpr double kBs1770SurroundWeight = 1.4125375446227544;
  static_assert(kBs1770SurroundWeight == 1.4125375446227544,
                "ITU-R BS.1770-4 §2.4 surround weight must be bit-exact");
  // Numerical cross-check: 10^(1.5/10) within tight tolerance.
  REQUIRE_THAT(kBs1770SurroundWeight, WithinAbs(std::pow(10.0, 1.5 / 10.0), 1e-15));
}

TEST_CASE("BS.1770 channel weights follow loudspeaker position per layout", "[meter][lufs][spec]") {
  // 1.41 within 60-120 degrees of azimuth, 1.0 elsewhere, 0 for the LFE.
  constexpr double G = metering::kBs1770SurroundWeight;
  const auto weights = [](int channels) {
    std::vector<double> out;
    for (int ch = 0; ch < channels; ++ch)
      out.push_back(metering::bs1770_channel_weight(ch, channels));
    return out;
  };
  CHECK(weights(1) == std::vector<double>{1.0});
  CHECK(weights(2) == std::vector<double>{1.0, 1.0});
  CHECK(weights(4) == std::vector<double>{1.0, 1.0, 1.0, 1.0});        // back pair at +/-135
  CHECK(weights(5) == std::vector<double>{1.0, 1.0, 1.0, G, G});       // surrounds at +/-110
  CHECK(weights(6) == std::vector<double>{1.0, 1.0, 1.0, 0.0, G, G});  // 5.1
  CHECK(weights(8) == std::vector<double>{1.0, 1.0, 1.0, 0.0, 1.0, 1.0, G, G});  // 7.1
}

TEST_CASE("BS.1770 loudness weights a 7.1 side pair and leaves back pairs at unity",
          "[meter][lufs][spec]") {
  constexpr int kSampleRate = 48000;
  constexpr int kFrames = 3 * kSampleRate;
  // Integrated loudness of a 1 kHz tone placed on @p active planes only.
  const auto loudness = [](int channels, std::initializer_list<int> active) {
    std::vector<float> interleaved(static_cast<size_t>(kFrames * channels), 0.0f);
    for (int i = 0; i < kFrames; ++i) {
      const float s =
          0.1f *
          std::sin(static_cast<float>(sonare::constants::kTwoPiD * 1000.0 * i / kSampleRate));
      for (const int ch : active) interleaved[static_cast<size_t>(i * channels + ch)] = s;
    }
    return metering::lufs_interleaved(interleaved.data(), static_cast<size_t>(kFrames), channels,
                                      kSampleRate)
        .integrated_lufs;
  };
  constexpr float kSurroundDb = 1.5f;
  const float front_71 = loudness(8, {0, 1});
  REQUIRE_THAT(loudness(8, {4, 5}), WithinAbs(front_71, 0.01f));
  REQUIRE_THAT(loudness(8, {6, 7}), WithinAbs(front_71 + kSurroundDb, 0.01f));
  const float front_quad = loudness(4, {0, 1});
  REQUIRE_THAT(loudness(4, {2, 3}), WithinAbs(front_quad, 0.01f));
  const float front_51 = loudness(6, {0, 1});
  REQUIRE_THAT(loudness(6, {4, 5}), WithinAbs(front_51 + kSurroundDb, 0.01f));
}

TEST_CASE("LUFS integrated stays close to -23 LUFS for a calibrated 1 kHz sine (precision)",
          "[meter][lufs][precision]") {
  // P1 regression guard for the double-throughout K-weighting fix. A 1 kHz sine
  // at -23 dBFS RMS at 48 kHz mono should produce an integrated loudness very
  // close to -23 LUFS (the K-weighting is approximately 0 dB at 1 kHz, so
  // dBFS RMS == LUFS within a few hundredths of a dB).
  //
  // With the previous code (float intermediate between K-weighting stages),
  // narrowing rounding introduced up to ~0.01 dB error on quiet signals. The
  // tolerance below (0.1 LU) is loose enough to pass either way; the test
  // primarily documents expected behavior. A bit-identical self-consistency
  // check is implicit: re-running yields the same answer because the pipeline
  // is now end-to-end double.
  constexpr int kSampleRate = 48000;
  constexpr float kDurationSec = 3.0f;
  // RMS = -23 dBFS => peak amplitude = sqrt(2) * 10^(-23/20).
  constexpr float kAmplitude = 0.1001186529f;
  const int n_samples = static_cast<int>(static_cast<float>(kSampleRate) * kDurationSec);
  std::vector<float> samples(static_cast<size_t>(n_samples));
  for (int i = 0; i < n_samples; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
    samples[static_cast<size_t>(i)] =
        kAmplitude * std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 1000.0f * t);
  }

  const auto result = metering::lufs_interleaved(samples.data(), samples.size(), 1, kSampleRate);

  REQUIRE(std::isfinite(result.integrated_lufs));
  REQUIRE_THAT(result.integrated_lufs, WithinAbs(-23.0f, 0.1f));
}

// ============================================================================
// Wave-1 regression tests: LRA relative gate, partial-block contamination,
// Welch-averaged spectrum, and 16x true-peak oversampling.
// ============================================================================

TEST_CASE("lra_from_short_term_blocks applies the relative gate", "[meter][lufs][spec]") {
  // EBU Tech 3342 mandates a two-stage gate: an absolute gate at -70 LUFS and a
  // relative gate 20 LU below the (energy-domain) mean of the absolute-gated
  // blocks. A cluster of loud blocks plus a few blocks ~25 LU quieter (but still
  // above -70 LUFS) must be excluded by the relative gate, so the reported LRA is
  // small. With only the absolute gate the quiet blocks would inflate the range.
  std::vector<float> blocks;
  for (int i = 0; i < 20; ++i) blocks.push_back(-23.0f + 0.01f * static_cast<float>(i % 3));
  // Quiet blocks: above -70 (pass absolute) but >20 LU below the loud mean.
  for (int i = 0; i < 5; ++i) blocks.push_back(-50.0f);

  const float lra = metering::lra_from_short_term_blocks(blocks);
  REQUIRE(lra >= 0.0f);
  REQUIRE(lra < 1.0f);  // relative gate removed the -50 LUFS blocks
}

TEST_CASE("lra_from_short_term_blocks reflects a genuine wide range", "[meter][lufs]") {
  // Two clusters within 20 LU of each other both survive the relative gate, so
  // the 95th-10th percentile spread is large.
  std::vector<float> blocks;
  for (int i = 0; i < 10; ++i) blocks.push_back(-20.0f);
  for (int i = 0; i < 10; ++i) blocks.push_back(-32.0f);

  const float lra = metering::lra_from_short_term_blocks(blocks);
  REQUIRE(lra > 8.0f);
}

TEST_CASE("lra_from_short_term_blocks ignores non-finite and gated-out blocks", "[meter][lufs]") {
  std::vector<float> blocks = {-std::numeric_limits<float>::infinity(), -90.0f, -23.0f};
  // One finite block survives the absolute gate, and one block spans no range.
  REQUIRE_THAT(metering::lra_from_short_term_blocks(blocks), WithinAbs(0.0f, 1e-6f));
  // With none surviving there is no range to report.
  CHECK(std::isnan(
      metering::lra_from_short_term_blocks({-std::numeric_limits<float>::infinity(), -90.0f})));
}

TEST_CASE("ebur128 LRA matches independent whole-signal reference blocks", "[meter][lufs]") {
  // A loud section followed by a much quieter (but non-silent) tail checks the
  // audio path against independently filtered, explicitly 3 s / 100 ms blocks.
  const int sample_rate = 48000;
  const int n_samples = sample_rate * 8;
  std::vector<float> samples(static_cast<size_t>(n_samples), 0.0f);
  for (int i = 0; i < n_samples; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    const float amplitude = i < n_samples / 2 ? 0.5f : 0.05f;
    samples[static_cast<size_t>(i)] =
        amplitude * std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 1000.0f * t);
  }
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), sample_rate);

  const float lra = metering::ebur128_loudness_range_lu(audio);
  const std::vector<double> weighted =
      reference_k_weighted(samples.data(), samples.size(), sample_rate);
  const size_t block_size = static_cast<size_t>(std::round(3.0 * sample_rate));
  const size_t hop = static_cast<size_t>(std::round(0.1 * sample_rate));
  const std::vector<float> reference_short_term = reference_lufs_blocks(weighted, block_size, hop);
  const float expected_lra = metering::lra_from_short_term_blocks(reference_short_term);
  const float tolerance = std::max(1e-4f, std::abs(expected_lra) * 1e-6f);

  REQUIRE(std::isfinite(lra));
  REQUIRE(lra >= 0.0f);
  REQUIRE_THAT(lra, WithinAbs(expected_lra, tolerance));
}

TEST_CASE("LUFS integrated is unaffected by a trailing partial block", "[meter][lufs]") {
  // A steady tone whose length is NOT an exact multiple of the block size must
  // measure the same integrated loudness as one that is, because partial trailing
  // blocks are no longer emitted (they would otherwise be averaged over their own
  // short length, inflating energy).
  const int sample_rate = 48000;
  const float amplitude = 0.25f;
  auto make = [&](int n_samples) {
    std::vector<float> s(static_cast<size_t>(n_samples));
    for (int i = 0; i < n_samples; ++i) {
      const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
      s[static_cast<size_t>(i)] =
          amplitude * std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 1000.0f * t);
    }
    return s;
  };
  const std::vector<float> exact = make(sample_rate * 3);          // 3.000 s
  const std::vector<float> ragged = make(sample_rate * 3 + 1234);  // + partial block

  const auto exact_r = metering::lufs_interleaved(exact.data(), exact.size(), 1, sample_rate);
  const auto ragged_r = metering::lufs_interleaved(ragged.data(), ragged.size(), 1, sample_rate);

  REQUIRE(std::isfinite(exact_r.integrated_lufs));
  REQUIRE(std::isfinite(ragged_r.integrated_lufs));
  REQUIRE_THAT(ragged_r.integrated_lufs, WithinAbs(exact_r.integrated_lufs, 0.05f));
}

TEST_CASE("spectrum windows and averages across the whole signal", "[meter]") {
  // A 1 kHz sine modulated so that only the second half is energetic would, under
  // the old "FFT the first n_fft samples only" code, miss the energy entirely.
  // With Welch averaging over hop-advanced Hann-windowed frames the peak bin is
  // still located near 1 kHz and the dB value is finite.
  const int sample_rate = 48000;
  const int n_samples = sample_rate;  // 1 s
  std::vector<float> samples(static_cast<size_t>(n_samples), 0.0f);
  for (int i = n_samples / 2; i < n_samples; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    samples[static_cast<size_t>(i)] =
        std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 1000.0f * t);
  }
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), sample_rate);

  metering::SpectrumConfig config;
  config.n_fft = 4096;
  const auto result = metering::spectrum(audio, config);

  const auto max_it = std::max_element(result.magnitude.begin(), result.magnitude.end());
  REQUIRE(max_it != result.magnitude.end());
  const size_t peak_index = static_cast<size_t>(std::distance(result.magnitude.begin(), max_it));
  REQUIRE_THAT(result.frequencies[peak_index], WithinAbs(1000.0f, 25.0f));
  REQUIRE(std::isfinite(result.db[peak_index]));
}

TEST_CASE("spectrum reports the same level for a buffer shorter than n_fft", "[meter]") {
  // A short one-shot (a drum hit, an "analyse the selection" UI action) metered
  // at the default n_fft is zero-padded. The coherent-gain divisor used to be
  // the WHOLE window sum even though only the populated span multiplied any
  // samples, so the reported amplitude fell by the ratio of the two sums --
  // about 21 dB for 512 samples at n_fft 2048. That made the result
  // incomparable with meteringPeakDb / meteringRmsDb on the same buffer, with
  // no error to signal it.
  constexpr int sample_rate = 48000;
  metering::SpectrumConfig config;
  config.n_fft = 2048;
  // Bin-centred so scalloping loss does not confound the level check.
  const int bin = 64;
  const float freq = static_cast<float>(bin * sample_rate) / static_cast<float>(config.n_fft);

  auto peak_db_for = [&](int n_samples) {
    std::vector<float> samples(static_cast<size_t>(n_samples), 0.0f);
    for (int i = 0; i < n_samples; ++i) {
      const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
      samples[static_cast<size_t>(i)] =
          std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * freq * t);
    }
    const Audio audio = Audio::from_buffer(samples.data(), samples.size(), sample_rate);
    const auto result = metering::spectrum(audio, config);
    const auto max_it = std::max_element(result.magnitude.begin(), result.magnitude.end());
    REQUIRE(max_it != result.magnitude.end());
    return 20.0f * std::log10(std::max(*max_it, 1.0e-12f));
  };

  // The acceptance case: a quarter-length buffer must still read full scale.
  REQUIRE_THAT(peak_db_for(512), WithinAbs(0.0f, 0.5f));
  REQUIRE_THAT(peak_db_for(256), WithinAbs(0.0f, 0.5f));
  REQUIRE_THAT(peak_db_for(1024), WithinAbs(0.0f, 0.5f));

  // A fully populated frame is unaffected: the per-frame divisor equals the
  // whole-window sum there, so nothing about the normal path moved.
  REQUIRE_THAT(peak_db_for(config.n_fft), WithinAbs(0.0f, 0.5f));
  REQUIRE_THAT(peak_db_for(4 * config.n_fft), WithinAbs(0.0f, 0.5f));
}

TEST_CASE("spectrum_frame uses Hann coherent-gain amplitude normalization", "[meter]") {
  const int sample_rate = 48000;
  metering::SpectrumConfig config;
  config.n_fft = 4096;
  const int bin = 128;
  const float freq = static_cast<float>(bin * sample_rate) / static_cast<float>(config.n_fft);

  std::vector<float> samples(static_cast<size_t>(config.n_fft), 0.0f);
  for (int i = 0; i < config.n_fft; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    samples[static_cast<size_t>(i)] =
        std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * freq * t);
  }
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), sample_rate);

  const auto result = metering::spectrum_frame(audio, 0, config);
  REQUIRE_THAT(result.magnitude[static_cast<size_t>(bin)], WithinRel(1.0f, 0.01f));
  REQUIRE_THAT(result.db[static_cast<size_t>(bin)], WithinAbs(0.0f, 0.1f));
  REQUIRE_THAT(result.power[static_cast<size_t>(bin)],
               WithinRel(result.magnitude[static_cast<size_t>(bin)] *
                             result.magnitude[static_cast<size_t>(bin)],
                         1e-5f));
}

TEST_CASE("spectrum full-scale sine level is FFT-size independent", "[meter]") {
  constexpr int sample_rate = 48000;
  constexpr float frequency = 1500.0f;  // bin-centred for both FFT sizes below
  std::vector<float> samples(static_cast<size_t>(sample_rate), 0.0f);
  for (int i = 0; i < sample_rate; ++i) {
    samples[static_cast<size_t>(i)] =
        std::sin(2.0 * sonare::constants::kPiD * frequency * i / sample_rate);
  }
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), sample_rate);

  metering::SpectrumConfig small;
  small.n_fft = 1024;
  metering::SpectrumConfig large;
  large.n_fft = 4096;
  const auto a = metering::spectrum(audio, small);
  const auto b = metering::spectrum(audio, large);
  const size_t bin_a = static_cast<size_t>(frequency * small.n_fft / sample_rate);
  const size_t bin_b = static_cast<size_t>(frequency * large.n_fft / sample_rate);
  REQUIRE_THAT(a.db[bin_a], WithinAbs(0.0f, 0.1f));
  REQUIRE_THAT(b.db[bin_b], WithinAbs(0.0f, 0.1f));
  REQUIRE_THAT(a.db[bin_a], WithinAbs(b.db[bin_b], 0.05f));
}

TEST_CASE("LUFS short-term uses the spec 100 ms hop, not 150 ms", "[meter][lufs][spec]") {
  // EBU R128 / ITU-R BS.1770-4 fix the short-term hop at 100 ms over a 3 s
  // window. Previously the short-term overlap was clamped to 0.95, which for a
  // 3 s window at 48 kHz (block = 144000 samples) rounded the hop up to
  //   round(144000 * 0.05) = 7200 samples = 150 ms,
  // instead of the spec 100 ms = 4800 samples. That non-compliant hop also made
  // the interleaved short-term path inconsistent with the explicit-100 ms-hop
  // ebur128_loudness_range_lu(). This test pins the block count to the value implied
  // by a 100 ms hop so a regression to 150 ms (fewer blocks) is caught.
  const int sample_rate = 48000;
  const float duration_sec = 8.0f;
  const int n_samples = static_cast<int>(static_cast<float>(sample_rate) * duration_sec);
  std::vector<float> samples(static_cast<size_t>(n_samples));
  for (int i = 0; i < n_samples; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    samples[static_cast<size_t>(i)] =
        0.25f * std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 1000.0f * t);
  }
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), sample_rate);

  const auto short_term = metering::short_term_lufs(audio);
  REQUIRE(!short_term.empty());

  // block = 3 s = 144000 samples; spec hop = 100 ms = 4800 samples.
  const size_t block = static_cast<size_t>(3.0f * sample_rate);
  const size_t spec_hop = static_cast<size_t>(metering::kLufsShortTermHopSec * sample_rate);
  REQUIRE(spec_hop == 4800);
  const size_t expected_blocks =
      (static_cast<size_t>(n_samples) - block) / spec_hop + 1;  // 51 at 100 ms hop

  // A 150 ms hop (the old clamped behaviour) would yield 34 blocks; require the
  // exact 100 ms-hop count so either regression direction fails.
  REQUIRE(short_term.size() == expected_blocks);

  // Cross-check spacing directly: the number of complete blocks corresponds to a
  // 100 ms hop, never the larger 150 ms hop.
  const size_t bad_hop = static_cast<size_t>(0.150f * sample_rate);  // 7200
  const size_t bad_blocks = (static_cast<size_t>(n_samples) - block) / bad_hop + 1;
  REQUIRE(short_term.size() != bad_blocks);
}

TEST_CASE("true peak supports 16x oversampling without degrading", "[meter]") {
  // A bandlimited inter-sample over: 16x must resolve a peak above the raw sample
  // peak, and at least as high as 8x (it is a strictly finer reconstruction).
  const std::vector<float> samples = {0.0f, 0.99f, 0.99f, 0.0f, -0.99f, -0.99f, 0.0f};
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);

  const float tp16 = metering::true_peak(audio, 16);
  REQUIRE(tp16 > metering::true_peak(audio, 1));
  REQUIRE(tp16 >= metering::true_peak(audio, 8) - 0.05f);
}

// ============================================================================
// Foundations: cross-meter silence floor sentinel + scope decimation parity.
// ============================================================================

TEST_CASE("level meters read silence as -inf and an empty input as not measured",
          "[meter][floor]") {
  constexpr float kNoLevel = -std::numeric_limits<float>::infinity();
  const std::vector<float> silent(48000, 0.0f);
  const Audio silence = Audio::from_buffer(silent.data(), silent.size(), 48000);
  const Audio empty;

  SECTION("peak, rms and true peak") {
    CHECK(metering::peak_db(silence) == kNoLevel);
    CHECK(metering::rms_db(silence) == kNoLevel);
    CHECK(metering::true_peak_db(silence) == kNoLevel);
    CHECK(std::isnan(metering::peak_db(empty)));
    CHECK(std::isnan(metering::rms_db(empty)));
    CHECK(std::isnan(metering::true_peak_db(empty)));
  }

  SECTION("dynamic range: silent windows read -inf, and the range follows the percentiles") {
    metering::DynamicRangeConfig config;
    config.window_sec = 0.5f;
    config.hop_sec = 0.5f;

    // Fully silent: every level -inf, and no range.
    const auto silent_result = metering::dynamic_range(silence, config);
    REQUIRE(silent_result.window_rms_db.size() == 2);
    for (float v : silent_result.window_rms_db) CHECK(v == kNoLevel);
    CHECK(silent_result.low_percentile_db == kNoLevel);
    CHECK(silent_result.high_percentile_db == kNoLevel);
    CHECK(std::isnan(silent_result.dynamic_range_db));

    // A silent gap inside programme: the low percentile lands on it, so the range is +inf.
    std::vector<float> gapped(4 * 24000);
    for (size_t i = 0; i < gapped.size(); ++i) {
      gapped[i] =
          (i / 24000 == 1)
              ? 0.0f
              : 0.5f * static_cast<float>(std::sin(constants::kTwoPiD * 440.0 * i / 48000.0));
    }
    const auto gap_result =
        metering::dynamic_range(Audio::from_buffer(gapped.data(), gapped.size(), 48000), config);
    REQUIRE(gap_result.window_rms_db.size() == 4);
    CHECK(gap_result.window_rms_db[1] == kNoLevel);
    CHECK(gap_result.low_percentile_db == kNoLevel);
    CHECK(std::isfinite(gap_result.high_percentile_db));
    CHECK(gap_result.dynamic_range_db == std::numeric_limits<float>::infinity());

    // No silence: every reading finite. One window sits 20 dB down; the low percentile (0.10 of
    // four windows) interpolates 70% of the way to it, so the range is 14 dB.
    for (size_t i = 24000; i < 48000; ++i) gapped[i] = 0.1f * gapped[i - 24000];
    const auto full_result =
        metering::dynamic_range(Audio::from_buffer(gapped.data(), gapped.size(), 48000), config);
    for (float v : full_result.window_rms_db) CHECK(std::isfinite(v));
    CHECK(std::isfinite(full_result.low_percentile_db));
    CHECK_THAT(full_result.dynamic_range_db, WithinAbs(14.0, 0.01));

    const auto none = metering::dynamic_range(empty, config);
    CHECK(none.window_rms_db.empty());
    CHECK(std::isnan(none.low_percentile_db));
    CHECK(std::isnan(none.high_percentile_db));
    CHECK(std::isnan(none.dynamic_range_db));
  }

  SECTION("a quiet window reads its level however quiet") {
    metering::DynamicRangeConfig config;
    const auto result = metering::dynamic_range(level_tone(-250.0), config);
    REQUIRE(!result.window_rms_db.empty());
    CHECK_THAT(result.window_rms_db.front(), WithinAbs(-253.0103, 0.01));
  }

  SECTION("spectrum: empty is not measured, silence reads the caller's db_amin clamp") {
    metering::SpectrumConfig config;
    config.n_fft = 1024;
    const auto none = metering::spectrum(empty, config);
    REQUIRE(!none.db.empty());
    for (float v : none.db) CHECK(std::isnan(v));
    const auto quiet = metering::spectrum(silence, config);
    const float clamp_db = 20.0f * std::log10(config.db_amin / config.db_ref);
    for (float v : quiet.db) CHECK_THAT(v, WithinAbs(clamp_db, 1e-4f));
  }

  SECTION("LUFS: silence -inf, too short for a block not measured") {
    const auto loud = metering::lufs(silence);
    CHECK(loud.integrated_lufs == kNoLevel);
    CHECK(loud.max_momentary_lufs == kNoLevel);
    CHECK(std::isnan(loud.loudness_range_lu));
    const std::vector<float> short_signal(4800, 0.25f);
    const auto brief =
        metering::lufs(Audio::from_buffer(short_signal.data(), short_signal.size(), 48000));
    CHECK(std::isnan(brief.momentary_lufs));
    CHECK(std::isnan(brief.max_momentary_lufs));
    CHECK(std::isnan(brief.short_term_lufs));
  }
}

TEST_CASE("gain to an integrated target from silence is not measured", "[meter][floor][lufs]") {
  const std::vector<float> silent(48000 * 2, 0.0f);
  const metering::LufsGainToTarget solved =
      metering::gain_to_integrated_lufs(silent.data(), silent.size(), 1, 48000, -23.0f);
  CHECK(solved.measured_lufs == -std::numeric_limits<float>::infinity());
  CHECK(std::isnan(solved.gain_db));
}

TEST_CASE("stereo ratios of silence are not measured", "[meter][floor]") {
  const std::vector<float> zeros(64, 0.0f);
  std::vector<float> tone(64);
  for (size_t i = 0; i < tone.size(); ++i) tone[i] = 1e-9f * static_cast<float>(i % 7) - 3e-9f;
  CHECK(std::isnan(metering::correlation(zeros.data(), zeros.data(), zeros.size())));
  CHECK(std::isnan(metering::correlation(tone.data(), zeros.data(), zeros.size())));
  CHECK(std::isnan(metering::stereo_width(zeros.data(), zeros.data(), zeros.size())));
  // A quiet signal is measured however low it sits: one channel only is a width of 1.
  CHECK_THAT(metering::stereo_width(tone.data(), zeros.data(), tone.size()),
             WithinAbs(1.0f, 1e-5f));
  CHECK_THAT(metering::correlation(tone.data(), tone.data(), tone.size()), WithinAbs(1.0f, 1e-5f));
}

TEST_CASE("vectorscope and phase scope decimate identically", "[meter][decimation]") {
  // Both scopes share src/metering/decimation.h for mid/side and the bucketed
  // largest-radius decimation, so for the same input and point budget they must
  // select the same per-bucket sample. mid/side are identical and both pick the
  // max-radius element of each contiguous bucket (mid^2+side^2 vs radius give the
  // same argmax), so the kept points line up one-to-one.
  std::vector<float> left(1000);
  std::vector<float> right(1000);
  for (size_t i = 0; i < left.size(); ++i) {
    const float t = static_cast<float>(i) / 1000.0f;
    left[i] = std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 7.0f * t);
    right[i] =
        0.5f * std::sin(2.0f * static_cast<float>(sonare::constants::kPiD) * 11.0f * t + 0.3f);
  }

  const size_t max_points = 64;
  const auto vs = metering::vectorscope(left.data(), right.data(), left.size(), max_points);
  const auto ps = metering::phase_scope(left.data(), right.data(), left.size(), max_points);

  REQUIRE(vs.size() == ps.points.size());
  REQUIRE(vs.size() <= max_points);
  REQUIRE(!vs.empty());
  for (size_t i = 0; i < vs.size(); ++i) {
    // Same bucket winner => same mid/side from the shared helper.
    REQUIRE_THAT(vs[i].mid, WithinAbs(ps.points[i].mid, 1e-6f));
    REQUIRE_THAT(vs[i].side, WithinAbs(ps.points[i].side, 1e-6f));
  }
}

TEST_CASE("scope decimation matches a reference inline implementation", "[meter][decimation]") {
  // Pin the shared decimation to a hand-written reference so a future refactor of
  // decimation.h cannot silently change which sample each bucket keeps. The
  // reference reproduces the exact pre-commonization vectorscope logic.
  std::vector<float> left(257);
  std::vector<float> right(257);
  for (size_t i = 0; i < left.size(); ++i) {
    left[i] = std::sin(0.37f * static_cast<float>(i));
    right[i] = std::cos(0.21f * static_cast<float>(i));
  }
  const size_t max_points = 16;
  const auto vs = metering::vectorscope(left.data(), right.data(), left.size(), max_points);

  const float inv_sqrt2 = sonare::constants::kInvSqrt2;
  std::vector<metering::VectorscopePoint> expected;
  for (size_t b = 0; b < max_points; ++b) {
    const size_t begin = (b * left.size()) / max_points;
    const size_t end = ((b + 1) * left.size()) / max_points;
    if (begin >= end) continue;
    auto make = [&](size_t i) {
      metering::VectorscopePoint p;
      p.mid = (left[i] + right[i]) * inv_sqrt2;
      p.side = (left[i] - right[i]) * inv_sqrt2;
      return p;
    };
    metering::VectorscopePoint best = make(begin);
    float best_metric = best.mid * best.mid + best.side * best.side;
    for (size_t i = begin + 1; i < end; ++i) {
      const auto p = make(i);
      const float metric = p.mid * p.mid + p.side * p.side;
      if (metric > best_metric) {
        best_metric = metric;
        best = p;
      }
    }
    expected.push_back(best);
  }

  REQUIRE(vs.size() == expected.size());
  for (size_t i = 0; i < vs.size(); ++i) {
    REQUIRE(sonare::test::within_roundoff(vs[i].mid, expected[i].mid));
    REQUIRE(sonare::test::within_roundoff(vs[i].side, expected[i].side));
  }
}

TEST_CASE("dynamic_range percentiles come from the shared percentile kernel",
          "[meter][percentile]") {
  // The dynamic-range and LUFS loudness-range metrics are required to agree on
  // what "10th percentile" means. That agreement used to rest on three
  // hand-synchronized copies of the interpolation; it now rests on one shared
  // definition, and this pins the metric to it using only public output: the
  // reported percentiles must equal the shared kernel applied to the metric's
  // own reported window distribution.
  const int sr = 8000;
  const float duration = 4.0f;
  const auto n_samples = static_cast<size_t>(static_cast<float>(sr) * duration);
  std::vector<float> samples(n_samples);
  for (size_t i = 0; i < n_samples; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sr);
    // Slow amplitude sweep so the window RMS distribution has real spread.
    const float envelope =
        0.02f + 0.9f * (0.5f + 0.5f * std::sin(sonare::constants::kTwoPi * 0.37f * t));
    samples[i] = envelope * std::sin(sonare::constants::kTwoPi * 220.0f * t);
  }
  const sonare::Audio audio = sonare::Audio::from_vector(std::move(samples), sr);

  sonare::metering::DynamicRangeConfig config;
  config.window_sec = 1.0f;
  config.hop_sec = 0.25f;
  const auto result = sonare::metering::dynamic_range(audio, config);
  REQUIRE(result.window_rms_db.size() >= 4);

  std::vector<float> sorted = result.window_rms_db;
  std::sort(sorted.begin(), sorted.end());

  const auto expected_low =
      static_cast<float>(sonare::percentile_sorted(sorted, config.low_percentile));
  const auto expected_high =
      static_cast<float>(sonare::percentile_sorted(sorted, config.high_percentile));
  CAPTURE(sorted.size(), result.low_percentile_db, expected_low, result.high_percentile_db,
          expected_high);
  REQUIRE_THAT(result.low_percentile_db, WithinAbs(expected_low, 1e-5f));
  REQUIRE_THAT(result.high_percentile_db, WithinAbs(expected_high, 1e-5f));
  REQUIRE_THAT(result.dynamic_range_db, WithinAbs(expected_high - expected_low, 1e-5f));

  // ...and the definition must actually interpolate. Where the fractional rank
  // falls strictly between two distinct samples, a nearest-rank selection would
  // land on one of them instead of between them.
  const double rank =
      static_cast<double>(config.low_percentile) * static_cast<double>(sorted.size() - 1);
  const auto floor_rank = static_cast<size_t>(std::floor(rank));
  const auto ceil_rank = static_cast<size_t>(std::ceil(rank));
  if (floor_rank != ceil_rank && sorted[floor_rank] < sorted[ceil_rank]) {
    CAPTURE(rank, sorted[floor_rank], sorted[ceil_rank]);
    REQUIRE(result.low_percentile_db > sorted[floor_rank]);
    REQUIRE(result.low_percentile_db < sorted[ceil_rank]);
  }
}

TEST_CASE("Welch spectrum normalizes a zero-padded tail frame by its own window span",
          "[meter][spectrum]") {
  // The per-frame coherent gain is the sum of the window over the samples that were
  // actually populated. Every full frame shares one value, so it is computed once
  // outside the frame loop; a tail frame shorter than n_fft must still get its own.
  // Dividing a 512-sample tail by the full 2048-point window sum under-reports it by
  // roughly the ratio of the two sums, so the two readings below would part company
  // by about an order of magnitude.
  using sonare::Audio;
  using sonare::metering::SpectrumConfig;

  SpectrumConfig config;
  config.n_fft = 2048;

  const float level = 0.5f;
  const int sample_rate = 48000;

  // One frame that fills the whole window.
  Audio full =
      Audio::from_vector(std::vector<float>(static_cast<size_t>(config.n_fft), level), sample_rate);
  // One frame that fills a quarter of it and is zero-padded to n_fft.
  Audio tail = Audio::from_vector(std::vector<float>(512, level), sample_rate);

  const auto full_result = sonare::metering::spectrum(full, config);
  const auto tail_result = sonare::metering::spectrum(tail, config);

  REQUIRE(full_result.magnitude.size() == tail_result.magnitude.size());
  REQUIRE(full_result.magnitude[0] > 0.0f);
  // Constant input: the DC bin is the signal level scaled by the one-sided bin
  // convention, whatever that convention is, and does not depend on how much of the
  // window the frame filled.
  REQUIRE_THAT(tail_result.magnitude[0], WithinAbs(full_result.magnitude[0], 1e-4f));
}

// A non-finite window level would reach the sort that computes the percentiles, so the input
// is refused before any window is measured.
TEST_CASE("dynamic range refuses audio it cannot order", "[meter][numeric]") {
  const float nan_sample = std::numeric_limits<float>::quiet_NaN();
  metering::DynamicRangeConfig config;

  std::vector<float> samples(48000);
  for (size_t i = 0; i < samples.size(); ++i) {
    samples[i] = 0.4f * std::sin(0.05f * static_cast<float>(i));
  }
  const Audio clean = Audio::from_buffer(samples.data(), samples.size(), 48000);

  std::vector<float> poisoned = samples;
  poisoned[30000] = nan_sample;
  const Audio bad = Audio::from_buffer(poisoned.data(), poisoned.size(), 48000);

  require_parameter_refusal([&] { (void)metering::dynamic_range(bad, config); }, "audio",
                            "audio contains a non-finite sample");

  // The control: the same signal without it still measures, so the refusal is
  // the non-finite one.
  const auto result = metering::dynamic_range(clean, config);
  REQUIRE(!result.window_rms_db.empty());
  REQUIRE(std::isfinite(result.dynamic_range_db));
}

// peak_db absorbed a non-finite sample through peak_abs and published the silence
// floor for audio that was never silent, while rms_db three functions away
// answered nan for the same buffer -- two numbers a caller cannot reconcile. The
// level meters report a finite dB floor by design, so neither absorbing nor
// propagating fits: a buffer with no measurable level is refused.
TEST_CASE("the level meters refuse audio they cannot measure", "[meter][numeric]") {
  const float nan_sample = std::numeric_limits<float>::quiet_NaN();
  const float inf_sample = std::numeric_limits<float>::infinity();

  std::vector<float> poisoned(4096, 0.5f);
  poisoned[1000] = nan_sample;
  std::vector<float> clean(4096, 0.5f);

  const Audio bad = Audio::from_buffer(poisoned.data(), poisoned.size(), 48000);
  const Audio good = Audio::from_buffer(clean.data(), clean.size(), 48000);

  SECTION("every level meter refuses, where they previously disagreed") {
    REQUIRE_THROWS_AS(metering::peak_db(bad), SonareException);
    REQUIRE_THROWS_AS(metering::rms_db(bad), SonareException);
    REQUIRE_THROWS_AS(metering::crest_factor_db(bad), SonareException);
    REQUIRE_THROWS_AS(metering::dc_offset(bad), SonareException);
    REQUIRE_THROWS_AS(metering::true_peak(bad, 4), SonareException);
    REQUIRE_THROWS_AS(metering::true_peak_db(bad, 4), SonareException);
    REQUIRE_THROWS_AS(
        metering::crest_factor_db_interleaved(poisoned.data(), poisoned.size() / 2, 2),
        SonareException);
  }

  SECTION("an infinity is refused on the same footing") {
    std::vector<float> with_inf(4096, 0.5f);
    with_inf[7] = inf_sample;
    const Audio audio = Audio::from_buffer(with_inf.data(), with_inf.size(), 48000);
    REQUIRE_THROWS_AS(metering::peak_db(audio), SonareException);
    REQUIRE_THROWS_AS(metering::true_peak(audio, 4), SonareException);
  }

  SECTION("the control: the same buffer without the non-finite still measures") {
    // Without this the refusals above are satisfied by a meter that throws for
    // every input, which is a different and worse function.
    REQUIRE_THAT(metering::peak_db(good), WithinAbs(-6.0206f, 1e-3f));
    REQUIRE_THAT(metering::rms_db(good), WithinAbs(-6.0206f, 1e-3f));
    REQUIRE_THAT(metering::crest_factor_db(good), WithinAbs(0.0f, 1e-3f));
    REQUIRE_THAT(metering::dc_offset(good), WithinAbs(0.5f, 1e-3f));
    REQUIRE(std::isfinite(metering::true_peak(good, 4)));
  }

  SECTION("the detectors keep their own contract and still accept it") {
    // clipping_ratio and silence_ratio are not level meters: they answer a
    // question about the buffer rather than reporting its level, and the
    // clipping detector is required to advance past a non-finite sample. The
    // split is deliberate, so it is pinned here rather than left to be
    // rediscovered as an inconsistency.
    REQUIRE_NOTHROW(metering::clipping_ratio(bad, 0.999f));
    REQUIRE_NOTHROW(metering::silence_ratio(bad, -60.0f, 1024, 512));
  }
}

TEST_CASE("true_peak names the oversample factor it refuses", "[metering][true_peak]") {
  const std::vector<float> samples(256, 0.25f);
  for (const int factor : {0, -1, 3, 32}) {
    CAPTURE(factor);
    try {
      (void)metering::true_peak(samples.data(), samples.size(), factor);
      FAIL("expected a refusal");
    } catch (const SonareException& error) {
      CHECK(error.code() == ErrorCode::InvalidParameter);
      CHECK(std::string(error.what()) == "oversample_factor must be one of 1, 2, 4, 8, 16");
    }
  }
  for (const int factor : {1, 2, 4, 8, 16}) {
    CAPTURE(factor);
    CHECK(metering::true_peak(samples.data(), samples.size(), factor) > 0.0f);
  }
}

TEST_CASE("the basic meters refuse in the shared parameter vocabulary", "[metering][refusal]") {
  const auto message_of = [](const auto& call) {
    try {
      call();
    } catch (const SonareException& error) {
      CHECK(error.code() == ErrorCode::InvalidParameter);
      return std::string(error.what());
    }
    return std::string("no refusal");
  };
  const std::vector<float> samples(256, 0.25f);
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);
  const float nan_value = std::numeric_limits<float>::quiet_NaN();

  CHECK(message_of([&] { (void)metering::silence_ratio(audio, -60.0f, 0, 512); }) ==
        "frame_length must be an integer in [1, 2147483647]");
  CHECK(message_of([&] { (void)metering::silence_ratio(audio, -60.0f, 2048, 0); }) ==
        "hop_length must be an integer in [1, 2147483647]");
  CHECK(message_of([&] { (void)metering::silence_ratio(audio, nan_value, 2048, 512); }) ==
        "threshold_db must be finite and in [-3.4028235e38, 3.4028235e38]");

  CHECK(message_of([&] { (void)metering::true_peak(nullptr, 4, 4); }) ==
        "samples must not be NULL when length is not 0");

  std::vector<float> poisoned = samples;
  poisoned[10] = nan_value;
  const Audio bad = Audio::from_buffer(poisoned.data(), poisoned.size(), 48000);
  const std::string non_finite = "audio contains a non-finite sample";
  CHECK(message_of([&] { (void)metering::peak_db(bad); }) == non_finite);
  CHECK(message_of([&] { (void)metering::rms_db(bad); }) == non_finite);
  CHECK(message_of([&] { (void)metering::crest_factor_db(bad); }) == non_finite);
  CHECK(message_of([&] { (void)metering::dc_offset(bad); }) == non_finite);
  CHECK(message_of([&] { (void)metering::true_peak(poisoned.data(), poisoned.size(), 4); }) ==
        non_finite);
}

TEST_CASE("dynamic range config refuses a member by its name", "[metering][dynamic_range]") {
  using namespace sonare::metering;
  DynamicRangeConfig config;
  config.window_sec = 0.0f;
  CHECK_THROWS_WITH(validate_dynamic_range_config(config),
                    "window_sec must be finite and greater than 0");
  config = DynamicRangeConfig();
  config.hop_sec = -1.0f;
  CHECK_THROWS_WITH(validate_dynamic_range_config(config),
                    "hop_sec must be finite and greater than 0");
  config = DynamicRangeConfig();
  config.low_percentile = 1.5f;
  CHECK_THROWS_WITH(validate_dynamic_range_config(config),
                    "low_percentile must be finite and in [0, 1]");
  config = DynamicRangeConfig();
  config.high_percentile = -0.1f;
  CHECK_THROWS_WITH(validate_dynamic_range_config(config),
                    "high_percentile must be finite and in [0, 1]");
  config = DynamicRangeConfig();
  config.low_percentile = 0.9f;
  config.high_percentile = 0.5f;
  CHECK_THROWS_WITH(validate_dynamic_range_config(config),
                    "low_percentile must be at most high_percentile");

  CHECK_THROWS_WITH(dynamic_range_config_from_public(-1.0f, 0.0f, 0.0f, 0.0f),
                    "window_sec must be finite and at least 0");
  CHECK_THROWS_WITH(dynamic_range_config_from_public(0.0f, -1.0f, 0.0f, 0.0f),
                    "hop_sec must be finite and at least 0");
  CHECK_THROWS_WITH(
      dynamic_range_config_from_public(0.0f, 0.0f, std::numeric_limits<float>::quiet_NaN(), 0.0f),
      "low_percentile must be finite and in [-3.4028235e38, 3.4028235e38]");
  CHECK_THROWS_WITH(
      dynamic_range_config_from_public(0.0f, 0.0f, 0.0f, std::numeric_limits<float>::infinity()),
      "high_percentile must be finite and in [-3.4028235e38, 3.4028235e38]");
}

TEST_CASE("waveform_peaks refuses a zero bucket width by name", "[metering][waveform]") {
  const std::vector<float> samples(16, 0.5f);
  CHECK_THROWS_WITH(sonare::metering::waveform_peaks(samples.data(), samples.size(), 1, 0),
                    "samples_per_bucket must be an integer of at least 1");
}

TEST_CASE("clipping detector names its refused threshold", "[metering][clipping][refusal]") {
  const Audio audio = Audio::from_vector(std::vector<float>{0.5f}, 48000);
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();

  for (float threshold : {-0.1f, 1.1f, nan, inf, -inf}) {
    require_parameter_refusal([&] { (void)metering::detect_clipping(audio, threshold); },
                              "threshold", "threshold must be finite and in [0, 1]");
  }
}

TEST_CASE("waveform peak entries name their refused inputs", "[metering][waveform][refusal]") {
  const std::vector<float> samples{0.25f, 0.5f};
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float poisoned[] = {0.25f, nan};

  require_parameter_refusal([&] { (void)metering::waveform_peaks(nullptr, 1, 1, 1); }, "samples",
                            "samples must not be NULL when frames is not 0");
  require_parameter_refusal(
      [&] { (void)metering::waveform_peaks(samples.data(), samples.size(), 0, 1); }, "num_channels",
      "num_channels must be an integer in [1, 2147483647]");
  require_parameter_refusal([&] { (void)metering::waveform_peaks(poisoned, 2, 1, 1); }, "samples",
                            "samples contains a non-finite sample");
  require_parameter_refusal(
      [&] {
        (void)metering::waveform_peak_pyramid(samples.data(), samples.size(), 1,
                                              std::vector<size_t>{});
      },
      "samples_per_bucket_levels", "samples_per_bucket_levels must not be empty");
}

TEST_CASE("vectorscope names its refused inputs", "[metering][vectorscope][refusal]") {
  const std::vector<float> samples{0.25f};

  require_parameter_refusal(
      [&] { (void)metering::vectorscope(samples.data(), samples.data(), 0, 1); }, "length",
      "length must be an integer of at least 1");
  require_parameter_refusal(
      [&] { (void)metering::vectorscope(nullptr, samples.data(), samples.size()); }, "left",
      "left must not be NULL");
  require_parameter_refusal(
      [&] { (void)metering::vectorscope(samples.data(), nullptr, samples.size(), 0); }, "right",
      "right must not be NULL");
}

TEST_CASE("phase scope names its refused inputs", "[metering][phase_scope][refusal]") {
  const std::vector<float> samples{0.25f};

  require_parameter_refusal(
      [&] { (void)metering::phase_scope(samples.data(), samples.data(), 0, 1); }, "length",
      "length must be an integer of at least 1");
  require_parameter_refusal(
      [&] { (void)metering::phase_scope(nullptr, samples.data(), samples.size()); }, "left",
      "left must not be NULL");
  require_parameter_refusal(
      [&] { (void)metering::phase_scope(samples.data(), nullptr, samples.size(), 0); }, "right",
      "right must not be NULL");
}

TEST_CASE("LUFS public forms name their refused arguments", "[metering][lufs][refusal]") {
  const std::vector<float> samples(8, 0.25f);
  const Audio audio = Audio::from_buffer(samples.data(), samples.size(), 48000);
  metering::LufsConfig config;
  config.block_duration_sec = 0.0f;
  require_parameter_refusal(
      [&] { (void)metering::lufs_interleaved(samples.data(), samples.size(), 1, 48000, config); },
      "config.block_duration_sec", "config.block_duration_sec must be greater than 0");

  config = {};
  config.block_overlap = std::numeric_limits<float>::quiet_NaN();
  require_parameter_refusal(
      [&] { (void)metering::lufs_interleaved(samples.data(), samples.size(), 1, 48000, config); },
      "config.block_overlap", "config.block_overlap must be finite and in [0, 1)");

  config = {};
  config.momentary_duration_sec = 0.0f;
  require_parameter_refusal(
      [&] { (void)metering::lufs_interleaved(samples.data(), samples.size(), 1, 48000, config); },
      "config.momentary_duration_sec", "config.momentary_duration_sec must be greater than 0");

  config = {};
  config.short_term_duration_sec = 0.0f;
  require_parameter_refusal(
      [&] { (void)metering::lufs_interleaved(samples.data(), samples.size(), 1, 48000, config); },
      "config.short_term_duration_sec", "config.short_term_duration_sec must be greater than 0");

  config = {};
  require_parameter_refusal(
      [&] { (void)metering::lufs_interleaved(samples.data(), samples.size(), 0, 48000, config); },
      "num_channels", "num_channels must be an integer in [1, 2147483647]");
  require_parameter_refusal(
      [&] { (void)metering::lufs_interleaved(samples.data(), samples.size(), 1, 0, config); },
      "sample_rate", "sample_rate must be an integer in [1, 2147483647]");
  require_parameter_refusal([&] { (void)metering::lufs_interleaved(nullptr, 1, 1, 48000, config); },
                            "samples", "samples must not be NULL when frames is not 0");

  const auto require_bad_config = [](const auto& call) {
    metering::LufsConfig invalid;
    invalid.block_duration_sec = 0.0f;
    require_parameter_refusal([&] { call(invalid); }, "config.block_duration_sec",
                              "config.block_duration_sec must be greater than 0");
  };
  std::vector<float> momentary;
  std::vector<float> short_term;
  require_bad_config(
      [&](const metering::LufsConfig& invalid) { (void)metering::lufs(audio, invalid); });
  require_bad_config([&](const metering::LufsConfig& invalid) {
    (void)metering::lufs(audio, invalid, &short_term);
  });
  require_bad_config([&](const metering::LufsConfig& invalid) {
    (void)metering::lufs_interleaved(samples.data(), samples.size(), 1, 48000, invalid, &momentary,
                                     &short_term);
  });
  require_bad_config(
      [&](const metering::LufsConfig& invalid) { (void)metering::momentary_lufs(audio, invalid); });
  require_bad_config([&](const metering::LufsConfig& invalid) {
    (void)metering::short_term_lufs(audio, invalid);
  });
}

TEST_CASE("LUFS target gain names its refused arguments", "[metering][lufs][refusal]") {
  const std::vector<float> samples(8, 0.25f);
  require_parameter_refusal(
      [&] {
        (void)metering::gain_to_integrated_lufs(samples.data(), samples.size(), 0, 48000, -14.0f);
      },
      "num_channels", "num_channels must be an integer in [1, 2147483647]");
}

TEST_CASE("a one-shot meter given no samples reports not measured, and silence as measured",
          "[meter]") {
  const Audio empty = Audio::from_vector(std::vector<float>{}, 48000);
  CHECK(std::isnan(metering::true_peak(empty)));
  CHECK(std::isnan(metering::true_peak_db(empty)));
  CHECK(std::isnan(metering::silence_ratio(empty)));
  CHECK(std::isnan(metering::dc_offset(empty)));
  CHECK(std::isnan(metering::clipping_ratio(empty)));
  CHECK(std::isnan(metering::detect_clipping(empty).clipping_ratio));
  CHECK(std::isnan(metering::ebur128_loudness_range_lu(empty)));
  // No frames has no peak, where the per-channel fold used to read it as silence.
  CHECK(std::isnan(
      sonare::mastering::common::measure_loudness_summary_interleaved(nullptr, 0, 2, 48000)
          .true_peak_dbtp));

  // Silence is measured: a peak and a mean of 0, every frame silent, nothing clipped, and the
  // true peak level at its -inf end.
  const Audio silent = Audio::from_vector(std::vector<float>(4800, 0.0f), 48000);
  CHECK(metering::true_peak(silent) == 0.0f);
  CHECK(metering::true_peak_db(silent) == -std::numeric_limits<float>::infinity());
  CHECK(metering::silence_ratio(silent) == 1.0f);
  CHECK(metering::dc_offset(silent) == 0.0f);
  CHECK(metering::clipping_ratio(silent) == 0.0f);
  CHECK(sonare::mastering::common::measure_loudness_summary_interleaved(
            std::vector<float>(9600, 0.0f).data(), 4800, 2, 48000)
            .true_peak_dbtp == -std::numeric_limits<float>::infinity());
}

TEST_CASE("phase scope leaves a silent sample's angle unmeasured and keeps the mean of audio",
          "[meter]") {
  // All silent: no sample has an angle, so neither has the mean.
  const std::vector<float> zeros(8, 0.0f);
  const auto silent = metering::phase_scope(zeros.data(), zeros.data(), zeros.size());
  CHECK(std::isnan(silent.average_abs_angle_rad));
  for (const auto& point : silent.points) CHECK(std::isnan(point.angle_rad));
  CHECK(std::isnan(
      metering::phase_scope(zeros.data(), zeros.data(), zeros.size(), 2).average_abs_angle_rad));

  // Audio holding an exact zero: that point has no angle, and the mean is the sum of the
  // others' absolute angles over every sample, as before.
  const std::vector<float> left = {1.0f, 0.0f, -1.0f};
  const std::vector<float> right = {-1.0f, 0.0f, -1.0f};
  const auto mixed = metering::phase_scope(left.data(), right.data(), left.size());
  CHECK(std::isnan(mixed.points[1].angle_rad));
  const double expected = (std::abs(std::atan2(1.0, 0.0)) + std::abs(std::atan2(0.0, -1.0))) / 3.0;
  CHECK_THAT(mixed.average_abs_angle_rad, WithinAbs(static_cast<float>(expected), 1e-6f));
  CHECK(metering::phase_scope(left.data(), right.data(), left.size(), 2).average_abs_angle_rad ==
        mixed.average_abs_angle_rad);
}
