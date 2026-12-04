#include "mastering/maximizer/maximizer.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <cmath>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "mastering/api/internal_processor_runner.h"
#include "mastering/api/named_processor.h"
#include "mastering/dynamics/lookahead_validation.h"
#include "mastering/dynamics/sidechain_router.h"
#include "mastering/dynamics/transient_shaper.h"
#include "mastering/maximizer/adaptive_release.h"
#include "mastering/maximizer/loudness_optimize.h"
#include "mastering/maximizer/soft_knee_max.h"
#include "mastering/maximizer/streaming_preview.h"
#include "mastering/maximizer/true_peak_limiter.h"
#include "metering/lufs.h"
#include "metering/true_peak.h"
#include "rt/oversampler.h"
#include "rt/true_peak_fir.h"
#include "support/alloc_guard.h"
#include "support/audio_fixtures.h"
#include "support/float_roundoff.h"
#include "util/constants.h"

using Catch::Matchers::WithinAbs;
using namespace sonare;
using namespace sonare::mastering::maximizer;

namespace {
using sonare::test::generate_sine_samples;
using sonare::test::peak_abs;
using sonare::test::process;

Audio sine_audio(float amplitude, int sample_rate = 48000, float duration_sec = 1.0f) {
  const int samples = static_cast<int>(duration_sec * static_cast<float>(sample_rate));
  return Audio::from_vector(generate_sine_samples(1000.0f, sample_rate, samples, amplitude),
                            sample_rate);
}

class OfflineChunkTrackingProcessor final : public rt::ProcessorBase {
 public:
  void prepare(double, int max_block_size) override {
    largest_prepared_block = std::max(largest_prepared_block, max_block_size);
  }
  void prepare(double sample_rate, int max_block_size, int max_channels) override {
    largest_requested_channels = std::max(largest_requested_channels, max_channels);
    prepare(sample_rate, max_block_size);
  }
  void process(float* const*, int num_channels, int num_samples) override {
    largest_processed_block = std::max(largest_processed_block, num_samples);
    largest_processed_channels = std::max(largest_processed_channels, num_channels);
  }
  void reset() override {}

  int largest_prepared_block = 0;
  int largest_processed_block = 0;
  int largest_requested_channels = 0;
  int largest_processed_channels = 0;
};

}  // namespace

TEST_CASE("offline processor runner bounds work blocks and passes channel capacity",
          "[mastering][maximizer]") {
  using sonare::mastering::api::internal::kOfflineProcessorBlockSize;
  constexpr int kSamples = 2 * kOfflineProcessorBlockSize + 17;

  std::vector<float> mono(static_cast<size_t>(kSamples), 0.25f);
  OfflineChunkTrackingProcessor mono_processor;
  sonare::mastering::api::internal::run_processor_mono(mono_processor, mono, 48000);
  REQUIRE(mono_processor.largest_prepared_block == kOfflineProcessorBlockSize);
  REQUIRE(mono_processor.largest_processed_block == kOfflineProcessorBlockSize);
  REQUIRE(mono_processor.largest_requested_channels == 1);
  REQUIRE(mono_processor.largest_processed_channels == 1);

  std::vector<float> left(static_cast<size_t>(kSamples), 0.25f);
  std::vector<float> right(static_cast<size_t>(kSamples), -0.25f);
  OfflineChunkTrackingProcessor stereo_processor;
  sonare::mastering::api::internal::run_processor_stereo(stereo_processor, left, right, 48000);
  REQUIRE(stereo_processor.largest_prepared_block == kOfflineProcessorBlockSize);
  REQUIRE(stereo_processor.largest_processed_block == kOfflineProcessorBlockSize);
  REQUIRE(stereo_processor.largest_requested_channels == 2);
  REQUIRE(stereo_processor.largest_processed_channels == 2);
}

TEST_CASE("TruePeakLimiter supports bounded offline mono and stereo scratch capacity",
          "[mastering][maximizer]") {
  using sonare::mastering::api::internal::kOfflineProcessorBlockSize;
  TruePeakLimiter limiter({-1.0f, 1.0f, 20.0f, 4});
  limiter.prepare(48000.0, kOfflineProcessorBlockSize, 2);

  std::vector<float> left(kOfflineProcessorBlockSize, 0.25f);
  std::vector<float> right(kOfflineProcessorBlockSize, -0.25f);
  float* stereo[] = {left.data(), right.data()};
  REQUIRE_NOTHROW(limiter.process(stereo, 2, kOfflineProcessorBlockSize));

  float* too_many_channels[] = {left.data(), right.data(), left.data()};
  REQUIRE_THROWS_AS(limiter.process(too_many_channels, 3, 1), SonareException);
}

TEST_CASE("TruePeakLimiter retains program gain reduction across a silent drain block",
          "[mastering][maximizer]") {
  TruePeakLimiter limiter({-12.0f, 1.0f, 20.0f, 4});
  limiter.prepare(48000.0, 64, 1);
  std::vector<float> hot(64, 2.0f);
  float* channels[] = {hot.data()};
  limiter.process(channels, 1, 64);
  const float program_reduction = limiter.minimum_gain_reduction_db();
  REQUIRE(program_reduction < -1.0f);

  std::vector<float> silence(64, 0.0f);
  channels[0] = silence.data();
  limiter.process(channels, 1, 64);
  REQUIRE(limiter.minimum_gain_reduction_db() <= program_reduction);

  limiter.prepare(48000.0, 64, 1);
  REQUIRE(limiter.minimum_gain_reduction_db() == 0.0f);
}

TEST_CASE("TruePeakLimiter processes a three-minute stereo master within bounded work buffers",
          "[.][slow][memory][mastering][maximizer]") {
  constexpr int kSampleRate = 44100;
  constexpr int kDurationSeconds = 3 * 60;
  constexpr int kSamples = kSampleRate * kDurationSeconds;
  std::vector<float> left = generate_sine_samples(440.0f, kSampleRate, kSamples, 0.75f);
  std::vector<float> right = generate_sine_samples(880.0f, kSampleRate, kSamples, 0.65f);

  TruePeakLimiter limiter({-1.0f, 1.0f, 50.0f, 4});
  sonare::mastering::api::internal::run_processor_stereo(limiter, left, right, kSampleRate);

  REQUIRE(left.size() == static_cast<size_t>(kSamples));
  REQUIRE(right.size() == static_cast<size_t>(kSamples));
  REQUIRE(
      std::all_of(left.begin(), left.end(), [](float sample) { return std::isfinite(sample); }));
  REQUIRE(
      std::all_of(right.begin(), right.end(), [](float sample) { return std::isfinite(sample); }));
}

TEST_CASE("Maximizer applies input gain and respects ceiling", "[mastering][maximizer]") {
  Maximizer maximizer({12.0f, -6.0f, 0.0f, 0.0f});
  maximizer.prepare(48000.0, 512);

  auto signal = generate_sine_samples(1000.0f, 48000, 2048, 0.5f);
  process(maximizer, signal);

  REQUIRE(peak_abs(signal) <= 0.502f);
  REQUIRE(maximizer.last_gain_reduction_db() < -5.5f);
}

TEST_CASE("TruePeakLimiter enforces interpolated ceiling", "[mastering][maximizer]") {
  TruePeakLimiter limiter({-6.0f, 0.0f, 0.0f, 4});
  limiter.prepare(48000.0, 64);

  std::vector<float> signal(64, 1.0f);
  process(limiter, signal);

  REQUIRE(peak_abs(signal) <= 0.502f);
  REQUIRE(limiter.last_gain_reduction_db() < -5.5f);
}

TEST_CASE("TruePeakLimiter catches sinc-estimated inter-sample overs", "[mastering][maximizer]") {
  TruePeakLimiter limiter({-1.0f, 0.0f, 0.0f, 8});
  limiter.prepare(48000.0, 64);

  std::vector<float> signal = {0.0f, 0.99f, 0.99f, 0.0f, -0.99f, -0.99f, 0.0f};
  process(limiter, signal);

  const Audio limited = Audio::from_buffer(signal.data(), signal.size(), 48000);
  REQUIRE(metering::true_peak_db(limited, 8) <= -0.99f);
}

namespace {

// Full-scale white noise: every inter-sample position is a candidate peak and
// the gain never rests, which is the content that rings the most through a
// decimation filter.
std::vector<float> white_noise(int samples) {
  std::vector<float> signal(static_cast<size_t>(samples));
  std::mt19937 rng(99);
  std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
  for (float& s : signal) s = dist(rng);
  return signal;
}

// Amplitude-modulated tone at 0.45 fs: its true peak sits well above its
// sample peak, and it lies inside a decimation filter's transition band.
std::vector<float> near_nyquist_tone(int samples, int sample_rate) {
  std::vector<float> signal(static_cast<size_t>(samples));
  for (int i = 0; i < samples; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    const float carrier = std::sin(2.0f * sonare::constants::kPi * 0.45f * sample_rate * t);
    const float envelope = 0.7f + 0.3f * std::sin(2.0f * sonare::constants::kPi * 3.0f * t);
    signal[static_cast<size_t>(i)] = 0.99f * carrier * envelope;
  }
  return signal;
}

// Sustained low tone with periodic transients, driven 14 dB into the limiter.
std::vector<float> transient_program(int samples, int sample_rate) {
  std::vector<float> signal(static_cast<size_t>(samples));
  for (int i = 0; i < samples; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    float value = 0.18f * std::sin(2.0f * sonare::constants::kPi * 110.0f * t);
    const int local = i % (sample_rate / 4);
    if (local < 96) value += 0.75f * (1.0f - static_cast<float>(local) / 96.0f);
    signal[static_cast<size_t>(i)] = value * 5.0f;
  }
  return signal;
}

}  // namespace

// The ceiling is a statement about the output's true peak as metering::true_peak
// reads it at the limiter's own oversample factor, whatever the input, the block
// size or the gain-application mode. The tolerance is float rounding of the
// final correction, not a design residue.
TEST_CASE("TruePeakLimiter holds the ceiling as metered at its own oversample factor",
          "[mastering][maximizer]") {
  constexpr int kSampleRate = 48000;
  constexpr int kSamples = kSampleRate / 2;
  constexpr float kCeilingDb = -1.0f;
  constexpr float kToleranceDb = 0.01f;

  const int factor = GENERATE(1, 2, 4, 8, 16);
  const int block_size = GENERATE(1, 7, 512);
  const bool apply_gain_at_input_rate = GENERATE(false, true);
  const auto material =
      GENERATE(as<std::string>{}, "white noise", "near-Nyquist tone", "transient program");
  CAPTURE(factor, block_size, apply_gain_at_input_rate, material);

  std::vector<float> signal = material == "white noise" ? white_noise(kSamples)
                              : material == "near-Nyquist tone"
                                  ? near_nyquist_tone(kSamples, kSampleRate)
                                  : transient_program(kSamples, kSampleRate);

  TruePeakLimiter limiter({kCeilingDb, 1.0f, 50.0f, factor, apply_gain_at_input_rate});
  limiter.prepare(static_cast<double>(kSampleRate), block_size);
  // Flush the reported latency so the meter sees the whole program.
  signal.resize(signal.size() + static_cast<size_t>(limiter.latency_samples()), 0.0f);
  const int total = static_cast<int>(signal.size());
  for (int offset = 0; offset < total; offset += block_size) {
    float* block = signal.data() + offset;
    limiter.process(&block, 1, std::min(block_size, total - offset));
  }

  const Audio limited = Audio::from_buffer(signal.data(), signal.size(), kSampleRate);
  const float measured = metering::true_peak_db(limited, factor);
  CAPTURE(measured);
  REQUIRE(measured <= kCeilingDb + kToleranceDb);
}

// A delivery check reads true peak at 4x (BS.1770) whatever factor the limiter
// ran at. The 8x and 16x FIRs are different designs, so bounding only their own
// interpolation left a 4x reading up to +0.034 dB over the ceiling.
TEST_CASE("TruePeakLimiter above 4x holds the ceiling on a BS.1770 4x meter",
          "[mastering][maximizer]") {
  constexpr float kCeilingDb = -1.0f;
  constexpr float kToleranceDb = 0.002f;

  const int sample_rate = GENERATE(44100, 48000);
  const int factor = GENERATE(8, 16);
  const bool apply_gain_at_input_rate = GENERATE(false, true);
  CAPTURE(sample_rate, factor, apply_gain_at_input_rate);

  // Noise bursts driven 12 dB over full scale, separated by silence.
  const int samples = sample_rate / 2;
  std::vector<float> signal(static_cast<size_t>(samples), 0.0f);
  std::mt19937 rng(1770);
  std::uniform_real_distribution<float> dist(-4.0f, 4.0f);
  for (int i = 0; i < samples; ++i) {
    if ((i / 2000) % 2 == 0) signal[static_cast<size_t>(i)] = dist(rng);
  }

  TruePeakLimiter limiter({kCeilingDb, 1.0f, 50.0f, factor, apply_gain_at_input_rate});
  limiter.prepare(static_cast<double>(sample_rate), 512);
  signal.resize(signal.size() + static_cast<size_t>(limiter.latency_samples()), 0.0f);
  const int total = static_cast<int>(signal.size());
  for (int offset = 0; offset < total; offset += 512) {
    float* block = signal.data() + offset;
    limiter.process(&block, 1, std::min(512, total - offset));
  }

  const Audio limited = Audio::from_buffer(signal.data(), signal.size(), sample_rate);
  const float at_four = metering::true_peak_db(limited, 4);
  const float at_own = metering::true_peak_db(limited, factor);
  CAPTURE(at_four, at_own);
  REQUIRE(at_four <= kCeilingDb + kToleranceDb);
  REQUIRE(at_own <= kCeilingDb + kToleranceDb);
}

// The offline runner trims the reported latency off the front of the render,
// and with it the pre-ring the limiter bounded its first samples against. A
// meter reads silence there instead, so a program starting at full level can
// read over within its first stencil; a program that starts from silence cannot.
TEST_CASE("TruePeakLimiter offline render holds the ceiling past a full-level first sample",
          "[mastering][maximizer]") {
  constexpr int kSampleRate = 24000;
  constexpr float kCeilingDb = -0.3f;
  const int leading_silence = GENERATE(0, 6);
  CAPTURE(leading_silence);

  std::vector<float> signal(static_cast<size_t>(leading_silence), 0.0f);
  const auto program = transient_program(kSampleRate / 2, kSampleRate);
  signal.insert(signal.end(), program.begin(), program.end());

  TruePeakLimiter limiter({kCeilingDb, 1.0f, 50.0f, 4});
  sonare::mastering::api::internal::run_processor_mono(limiter, signal, kSampleRate);

  const Audio limited = Audio::from_buffer(signal.data(), signal.size(), kSampleRate);
  const float measured = metering::true_peak_db(limited, 4);
  CAPTURE(measured);
  REQUIRE(measured <= kCeilingDb + (leading_silence == 0 ? 0.1f : 0.01f));
}

TEST_CASE("TruePeakLimiter supports 4x detection with input-rate gain fallback",
          "[mastering][maximizer]") {
  TruePeakLimiter limiter({-6.0f, 0.0f, 0.0f, 4, true});
  limiter.prepare(48000.0, 64);

  // mastering-009: detect-only now delays the base-rate signal by
  // true_peak_filter_'s own group delay (see latency_samples()) before
  // applying the derived gain, so the transient's effect on the output no
  // longer lands at the same index it arrived at -- the tail must be long
  // enough for it to propagate through that delay first.
  std::vector<float> signal = {0.0f, 1.2f, 0.3f, -1.1f, 0.0f};
  signal.resize(signal.size() + static_cast<size_t>(limiter.latency_samples()), 0.0f);
  process(limiter, signal);

  REQUIRE(peak_abs(signal) <= 0.502f);
  REQUIRE(limiter.last_gain_reduction_db() < -5.5f);
}

// Below threshold the limiter is a delay: the two gain-application modes differ
// in latency, not in what they do to the spectrum.
TEST_CASE("TruePeakLimiter modes agree below threshold across the audio band",
          "[mastering][maximizer]") {
  constexpr int kSampleRate = 48000;
  constexpr int kSamples = 16384;
  constexpr int kBlock = 512;
  constexpr int kSettle = 4096;
  const double frequency = GENERATE(0.1, 0.3, 0.4, 0.45);
  CAPTURE(frequency);

  float gain_db[2] = {0.0f, 0.0f};
  for (const bool detect_only : {false, true}) {
    std::vector<float> signal(static_cast<size_t>(kSamples));
    for (int i = 0; i < kSamples; ++i) {
      signal[static_cast<size_t>(i)] =
          0.0316f * static_cast<float>(std::sin(sonare::constants::kTwoPiD * frequency * i));
    }
    const float input_rms = sonare::test::rms(signal, kSettle);
    TruePeakLimiter limiter({-1.0f, 1.0f, 50.0f, 4, detect_only});
    limiter.prepare(static_cast<double>(kSampleRate), kBlock);
    for (int offset = 0; offset < kSamples; offset += kBlock) {
      float* block = signal.data() + offset;
      limiter.process(&block, 1, std::min(kBlock, kSamples - offset));
    }
    gain_db[detect_only ? 1 : 0] =
        20.0f * std::log10(sonare::test::rms(signal, kSettle) / input_rms);
  }
  CAPTURE(gain_db[0], gain_db[1]);
  REQUIRE(std::abs(gain_db[0]) <= 0.1f);
  REQUIRE(std::abs(gain_db[1]) <= 0.1f);
}

TEST_CASE("TruePeakLimiter reports effective polyphase latency", "[mastering][maximizer]") {
  TruePeakLimiter limiter({-1.0f, 1.0f, 10.0f, 4});
  limiter.prepare(48000.0, 64);

  // Lookahead (1 ms), the oversampler's interpolation and decimation group
  // delays, and the output guard's three stencil reaches (one to complete a
  // position, two of recheck lookahead). The oversampler's prototype has the
  // same length at every factor, so the total is too.
  const int lookahead = 48;
  const int guard = 3 * (rt::true_peak_fir_for(4).taps_per_phase - 1);
  const int expected =
      lookahead + rt::Oversampler(4).streaming_round_trip_latency_samples() + guard;
  REQUIRE(expected == 129);
  REQUIRE(limiter.latency_samples() == expected);

  limiter.set_config({-1.0f, 1.0f, 10.0f, 2});
  REQUIRE(rt::Oversampler(2).streaming_round_trip_latency_samples() ==
          rt::Oversampler(4).streaming_round_trip_latency_samples());
  REQUIRE(limiter.latency_samples() == expected);
  REQUIRE_THROWS(TruePeakLimiter({-1.0f, 1.0f, 10.0f, 3}));
}

TEST_CASE("TruePeakLimiter accepts meter-supported oversample factors", "[mastering][maximizer]") {
  for (int factor : {1, 2, 4, 8, 16}) {
    TruePeakLimiter limiter({-1.0f, 0.0f, 10.0f, factor});
    limiter.prepare(48000.0, 64);
    auto signal = generate_sine_samples(1000.0f, 48000, 64, 0.25f);
    float* channels[] = {signal.data()};
    REQUIRE_NOTHROW(limiter.process(channels, 1, static_cast<int>(signal.size())));
    REQUIRE(std::all_of(signal.begin(), signal.end(),
                        [](float sample) { return std::isfinite(sample); }));
  }
}

TEST_CASE("TruePeakLimiter rejects blocks larger than prepared capacity",
          "[mastering][maximizer]") {
  for (bool detect_only : {false, true}) {
    TruePeakLimiter limiter({-1.0f, 0.0f, 10.0f, 4, detect_only});
    limiter.prepare(48000.0, 64);
    std::vector<float> signal(65, 0.0f);
    float* channels[] = {signal.data()};
    REQUIRE_THROWS_AS(limiter.process(channels, 1, static_cast<int>(signal.size())),
                      SonareException);
  }
}

TEST_CASE("TruePeakLimiter set_config applies scalar changes without wiping running state",
          "[mastering][maximizer]") {
  TruePeakLimiter limiter({-6.0f, 1.0f, 25.0f, 4});
  limiter.prepare(48000.0, 256);

  auto hot = generate_sine_samples(1000.0f, 48000, 256, 0.95f);
  float* channel[] = {hot.data()};
  limiter.process(channel, 1, 256);
  const float reduction_db = limiter.last_gain_reduction_db();
  REQUIRE(reduction_db < -1.0f);

  // Scalar change (ceiling / release only): applied in place, the running
  // state — including the gain-reduction telemetry — must survive.
  limiter.set_config({-3.0f, 1.0f, 50.0f, 4});
  REQUIRE(limiter.last_gain_reduction_db() == reduction_db);

  // Structural change (lookahead) re-prepares and resets, and the new
  // lookahead is reflected in the reported latency.
  limiter.set_config({-3.0f, 2.0f, 50.0f, 4});
  REQUIRE(limiter.last_gain_reduction_db() == 0.0f);
  // 2 ms lookahead plus the oversampling round trip and the guard's delay.
  REQUIRE(limiter.latency_samples() ==
          96 + rt::Oversampler(4).streaming_round_trip_latency_samples() +
              3 * (rt::true_peak_fir_for(4).taps_per_phase - 1));

  // The updated -3 dB ceiling (0.708) is in effect on subsequent processing:
  // the 0.95 sine is limited near the NEW ceiling — clearly above the stale
  // -6 dB ceiling (0.5) and clearly below the unlimited input peak.
  auto follow_up = generate_sine_samples(1000.0f, 48000, 4800, 0.95f);
  for (size_t offset = 0; offset < follow_up.size(); offset += 256) {
    float* follow_channel[] = {follow_up.data() + offset};
    const int block = static_cast<int>(std::min<size_t>(256, follow_up.size() - offset));
    limiter.process(follow_channel, 1, block);
  }
  REQUIRE(peak_abs(follow_up) > 0.52f);
  REQUIRE(peak_abs(follow_up) <= 0.75f);
  REQUIRE(limiter.last_gain_reduction_db() < 0.0f);
}

TEST_CASE("TruePeakLimiter mode changes start the new topology with fresh history",
          "[mastering][maximizer][mode]") {
  const bool input_rate = GENERATE(false, true);
  TruePeakLimiterConfig config{-6.0f, 1.0f, 25.0f, 4, input_rate};
  TruePeakLimiter limiter(config);
  limiter.prepare(48000.0, 256, 1);
  for (int block = 0; block < 10; ++block) {
    auto hot = generate_sine_samples(1000.0f, 48000, 256, 0.95f);
    float* channels[] = {hot.data()};
    limiter.process(channels, 1, 256);
  }
  REQUIRE(limiter.last_gain_reduction_db() < -1.0f);
  config.apply_gain_at_input_rate = !input_rate;
  limiter.set_config(config);
  CHECK(limiter.last_gain_reduction_db() == 0.0f);
  TruePeakLimiter fresh(config);
  fresh.prepare(48000.0, 256, 1);
  CHECK(limiter.latency_samples() == fresh.latency_samples());
  for (int block = 0; block < 4; ++block) {
    std::vector<float> actual(256, 0.2f);
    auto expected = actual;
    float* actual_channels[] = {actual.data()};
    float* expected_channels[] = {expected.data()};
    limiter.process(actual_channels, 1, 256);
    fresh.process(expected_channels, 1, 256);
    CHECK(actual == expected);
  }
}

TEST_CASE("TruePeakLimiter ceiling automation is realtime-safe and preserves state",
          "[mastering][maximizer][ceiling]") {
  const bool apply_at_input_rate = GENERATE(false, true);
  constexpr int kBlockSize = 128;
  constexpr float kCeilingDb = -12.0f;

  TruePeakLimiterConfig config{-1.0f, 1.0f, 25.0f, 4, apply_at_input_rate};
  TruePeakLimiter limiter(config);
  TruePeakLimiter reference(config);
  limiter.prepare(48000.0, kBlockSize, 1);
  reference.prepare(48000.0, kBlockSize, 1);

  // Establish a non-zero detector, smoother, and delay-line state before the
  // live parameter update. The reference applies the same scalar change through
  // the control-thread API, which is the numerical state-preservation oracle.
  for (int block = 0; block < 4; ++block) {
    auto actual_input = generate_sine_samples(1000.0f, 48000, kBlockSize, 0.95f);
    auto reference_input = actual_input;
    float* actual_channels[] = {actual_input.data()};
    float* reference_channels[] = {reference_input.data()};
    limiter.process(actual_channels, 1, kBlockSize);
    reference.process(reference_channels, 1, kBlockSize);
  }
  const float reduction_before = limiter.last_gain_reduction_db();
  REQUIRE(reduction_before < -0.1f);

  {
    sonare::test::AllocationGuard guard;
    REQUIRE(limiter.set_parameter(0, kCeilingDb));
    CHECK(guard.count() == 0);
  }
  CHECK(limiter.parameter_is_realtime_safe(0));
  CHECK(limiter.parameter_is_realtime_safe(1));
  CHECK_FALSE(limiter.parameter_is_realtime_safe(2));
  CHECK(limiter.config().ceiling_dbtp == kCeilingDb);
  CHECK(limiter.last_gain_reduction_db() == reduction_before);

  config.ceiling_dbtp = kCeilingDb;
  reference.set_config(config);
  const float ceiling = std::pow(10.0f, kCeilingDb / 20.0f);
  for (int block = 0; block < 4; ++block) {
    auto actual_input = generate_sine_samples(1000.0f, 48000, kBlockSize, 0.95f);
    auto reference_input = actual_input;
    float* actual_channels[] = {actual_input.data()};
    float* reference_channels[] = {reference_input.data()};
    limiter.process(actual_channels, 1, kBlockSize);
    reference.process(reference_channels, 1, kBlockSize);
    CAPTURE(peak_abs(actual_input),
            metering::true_peak(actual_input.data(), actual_input.size(), 4), ceiling);
    if (block >= 2) {
      CHECK(peak_abs(actual_input) <= ceiling + 0.01f);
      CHECK(peak_abs(reference_input) <= ceiling + 0.01f);
    }
    float max_difference = 0.0f;
    for (size_t i = 0; i < actual_input.size(); ++i) {
      max_difference = std::max(max_difference, std::abs(actual_input[i] - reference_input[i]));
    }
    CHECK(max_difference < 1.0e-6f);
  }
}

TEST_CASE("Maximizer AdaptiveRelease and SoftKneeMax ceiling automation is realtime-safe",
          "[mastering][maximizer][ceiling]") {
  constexpr int kBlockSize = 128;
  constexpr float kCeilingDb = -12.0f;

  const auto check = [&](rt::ProcessorBase& processor, unsigned int ceiling_id) {
    processor.prepare(48000.0, kBlockSize);
    for (int block = 0; block < 4; ++block) {
      auto input = generate_sine_samples(1000.0f, 48000, kBlockSize, 0.95f);
      float* channels[] = {input.data()};
      processor.process(channels, 1, kBlockSize);
    }
    CHECK(processor.parameter_is_realtime_safe(ceiling_id));
    sonare::test::AllocationGuard guard;
    REQUIRE(processor.set_parameter(ceiling_id, kCeilingDb));
    CHECK(guard.count() == 0);
  };

  SECTION("Maximizer") {
    Maximizer maximizer({0.0f, -1.0f, 1.0f, 50.0f});
    check(maximizer, 1);
  }
  SECTION("AdaptiveRelease") {
    AdaptiveRelease adaptive({});
    check(adaptive, 0);
  }
  SECTION("SoftKneeMax") {
    SoftKneeMax soft_knee({});
    check(soft_knee, 1);
  }
}

TEST_CASE("TruePeakLimiter keeps polyphase detector state across blocks",
          "[mastering][maximizer]") {
  TruePeakLimiter full({-6.0f, 1.0f, 25.0f, 4});
  TruePeakLimiter split({-6.0f, 1.0f, 25.0f, 4});
  full.prepare(48000.0, 128);
  split.prepare(48000.0, 32);

  auto split_signal = generate_sine_samples(6000.0f, 48000, 256, 0.95f);
  // Flushed through the latency: a render cut mid-tone reads an edge overshoot.
  split_signal.resize(split_signal.size() + static_cast<size_t>(split.latency_samples()), 0.0f);
  for (size_t offset = 0; offset < split_signal.size(); offset += 16) {
    float* channel[] = {split_signal.data() + offset};
    split.process(channel, 1, static_cast<int>(std::min<size_t>(16, split_signal.size() - offset)));
  }

  const Audio limited = Audio::from_buffer(split_signal.data(), split_signal.size(), 48000);
  REQUIRE(metering::true_peak_db(limited, 4) <= -5.9f);
  REQUIRE(split.last_gain_reduction_db() < -1.0f);
}

TEST_CASE("TruePeakLimiter keeps mono channel state across stereo alternation",
          "[mastering][maximizer]") {
  TruePeakLimiter limiter({-6.0f, 1.0f, 0.0f, 4, true});
  limiter.prepare(1000.0, 1);

  float first_left[] = {1.0f};
  float* first_mono[] = {first_left};
  limiter.process(first_mono, 1, 1);
  REQUIRE_THAT(first_left[0], WithinAbs(0.0f, 0.0001f));

  // mastering-009: detect-only's own group delay (true_peak_filter_.latency_
  // samples(), folded into latency_samples() below) now adds to the
  // lookahead_ms-derived delay, so the loud sample surfaces later than the
  // very next call -- everything up to that point must stay silent, still on
  // the stereo channel count this case is about switching to.
  const int total_delay = limiter.latency_samples();
  float second_left = 0.0f;
  float second_right = 0.0f;
  for (int i = 1; i < total_delay; ++i) {
    float* silent_stereo[] = {&second_left, &second_right};
    limiter.process(silent_stereo, 2, 1);
    REQUIRE_THAT(second_left, WithinAbs(0.0f, 0.0001f));
  }
  float* second_stereo[] = {&second_left, &second_right};
  limiter.process(second_stereo, 2, 1);

  REQUIRE(second_left > 0.2f);
  REQUIRE(second_left <= 0.502f);
}

TEST_CASE("TruePeakLimiter release time constant is independent of oversample factor",
          "[mastering][maximizer]") {
  // Regression: the gain-smoother loop advances once per OVERSAMPLED sample, so
  // its release time constant must be converted to a one-pole coefficient at the
  // oversampled rate (base rate * oversample factor). Computing it at the base
  // rate made the release run `oversample_factor` times too fast, so the
  // recovery slope in BASE samples depended on the oversample factor (e.g. the
  // factor-8 limiter released ~4x faster than the factor-2 limiter). With the
  // fix the base-sample recovery is essentially factor-independent.
  const int sample_rate = 48000;
  const float ceiling_dbtp = -6.0f;
  const float release_ms = 50.0f;

  auto recovery_samples = [&](int factor) {
    TruePeakLimiter limiter({ceiling_dbtp, 0.0f, release_ms, factor});
    limiter.prepare(static_cast<double>(sample_rate), 1);
    // Drive the gain hard down with a loud burst longer than the interpolator's
    // group delay, one base sample per block so last_gain_reduction_db() tracks
    // the base-rate gain envelope.
    for (int i = 0; i < limiter.latency_samples() + 8; ++i) {
      float sample = 4.0f;
      float* channel[] = {&sample};
      limiter.process(channel, 1, 1);
    }
    const float start_gr = limiter.last_gain_reduction_db();
    REQUIRE(start_gr < -3.0f);
    // Feed a long sub-ceiling tail one base sample at a time and count the base
    // samples until the gain reduction recovers halfway (in dB) back toward 0.
    const float half = start_gr * 0.5f;
    int crossing = -1;
    for (int i = 0; i < sample_rate; ++i) {
      float sample = 0.1f;
      float* channel[] = {&sample};
      limiter.process(channel, 1, 1);
      if (limiter.last_gain_reduction_db() >= half) {
        crossing = i;
        break;
      }
    }
    REQUIRE(crossing > 0);
    return crossing;
  };

  const int r2 = recovery_samples(2);
  const int r4 = recovery_samples(4);
  const int r8 = recovery_samples(8);
  const int lo = std::min({r2, r4, r8});
  const int hi = std::max({r2, r4, r8});
  // A one-pole release half-life is amplitude-independent, so with the fix the
  // three factors recover in an essentially identical number of base samples.
  REQUIRE(static_cast<float>(hi) <= 1.2f * static_cast<float>(lo));
}

TEST_CASE("SoftKneeMax softens drive and respects ceiling", "[mastering][maximizer]") {
  SoftKneeMax maximizer({6.0f, -3.0f, 6.0f, 0.0f});
  maximizer.prepare(48000.0, 512);

  auto signal = generate_sine_samples(1000.0f, 48000, 2048, 0.9f);
  process(maximizer, signal);

  REQUIRE(peak_abs(signal) <= 0.708f);
  REQUIRE(maximizer.last_gain_reduction_db() <= 0.0f);
}

TEST_CASE("SoftKneeMax keeps knee and limiting in the same time reference",
          "[mastering][maximizer]") {
  // Regression for the knee/lookahead alignment fix: the soft-knee shaping is a
  // full pre-stage applied to the whole block before the maximizer runs, so the
  // maximizer's lookahead delay and detector both observe the knee-shaped
  // signal. The output must stay within the ceiling with no spurious overs that
  // a knee-vs-envelope timing skew would produce. The lookahead is non-zero so
  // any skew would be observable.
  SoftKneeMax maximizer({12.0f, -1.0f, 6.0f, 50.0f});
  maximizer.prepare(48000.0, 512);

  // A signal with sharp periodic transients exercises the lookahead alignment.
  std::vector<float> signal(2048, 0.0f);
  for (size_t i = 0; i < signal.size(); i += 64) {
    signal[i] = 0.95f;
  }
  process(maximizer, signal);

  const float ceiling = std::pow(10.0f, -1.0f / 20.0f);
  for (float s : signal) {
    REQUIRE(std::isfinite(s));
    REQUIRE(std::abs(s) <= ceiling + 0.01f);
  }
}

TEST_CASE("TruePeakLimiter detect-only forces base samples down for inter-sample overs",
          "[mastering][maximizer]") {
  // Regression for the detect-only (apply_gain_at_input_rate) min-over-window
  // mapping: the gain applied to each base sample is the minimum gain across the
  // oversampled subsamples of that base sample, so any inter-sample over forces
  // the corresponding base sample down. The base-rate peak must therefore be
  // pulled below the ceiling even though gain is applied at the input rate.
  TruePeakLimiter limiter({-6.0f, 0.0f, 0.0f, 4, /*apply_gain_at_input_rate=*/true});
  limiter.prepare(48000.0, 64);

  // Alternating extreme samples create strong inter-sample peaks between bases.
  // mastering-009: padded with true_peak_filter_'s own group delay (see
  // latency_samples()) so the transient's effect on the output has time to
  // propagate through detect-only's now-delayed base-rate signal path.
  std::vector<float> signal = {0.0f, 1.2f, -1.2f, 1.1f, -1.1f, 0.0f};
  signal.resize(signal.size() + static_cast<size_t>(limiter.latency_samples()), 0.0f);
  process(limiter, signal);

  REQUIRE(peak_abs(signal) <= 0.502f);
  REQUIRE(limiter.last_gain_reduction_db() < -5.5f);
}

TEST_CASE("AdaptiveRelease limits peaks and adapts release", "[mastering][maximizer]") {
  AdaptiveRelease limiter({-6.0f, 0.0f, 10.0f, 120.0f});
  // Prepare for the largest block processed below; process() must never be
  // handed more samples than the prepared maximum block size.
  constexpr int kBurstSamples = 8192;
  limiter.prepare(48000.0, kBurstSamples);

  // Sustained sine -> low crest factor -> release should approach max_release_ms.
  auto signal = generate_sine_samples(1000.0f, 48000, 2048, 1.0f);
  process(limiter, signal);
  REQUIRE(peak_abs(signal) <= 0.502f);
  REQUIRE(limiter.current_crest_factor() < 2.0f);
  REQUIRE(limiter.current_release_ms() >= 100.0f);

  // Transient burst -> high crest -> release should drop toward min. The crest
  // detector is a sliding window (crest_window_ms), not a per-block statistic,
  // so the burst has to outlast both that window and the release smoothing
  // before the running RMS reflects the new material rather than the sine
  // that came before it.
  std::vector<float> burst(kBurstSamples, 0.0f);
  for (int i = 0; i < kBurstSamples; i += 512) {
    burst[static_cast<std::size_t>(i)] = 1.0f;
  }
  process(limiter, burst);
  REQUIRE(limiter.current_crest_factor() > 5.0f);
  REQUIRE(limiter.current_release_ms() < 60.0f);
}

TEST_CASE("Maximizer-family configs refuse a non-finite value in every field",
          "[mastering][maximizer]") {
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  const auto refuses = [](const auto& build, const auto& set) {
    sonare::ErrorCode built = sonare::ErrorCode::Ok;
    try {
      build();
    } catch (const sonare::SonareException& exception) {
      built = exception.code();
    }
    CHECK(built == sonare::ErrorCode::InvalidParameter);
    sonare::ErrorCode updated = sonare::ErrorCode::Ok;
    try {
      set();
    } catch (const sonare::SonareException& exception) {
      updated = exception.code();
    }
    CHECK(updated == sonare::ErrorCode::InvalidParameter);
  };

  using AdaptiveField = float AdaptiveReleaseConfig::*;
  for (const AdaptiveField field :
       {&AdaptiveReleaseConfig::ceiling_dbtp, &AdaptiveReleaseConfig::lookahead_ms,
        &AdaptiveReleaseConfig::min_release_ms, &AdaptiveReleaseConfig::max_release_ms,
        &AdaptiveReleaseConfig::crest_window_ms, &AdaptiveReleaseConfig::crest_low,
        &AdaptiveReleaseConfig::crest_high, &AdaptiveReleaseConfig::release_smoothing_ms}) {
    for (const float bad : {nan, inf}) {
      AdaptiveReleaseConfig config;
      config.*field = bad;
      AdaptiveRelease live({});
      refuses([&] { (void)AdaptiveRelease{config}; }, [&] { live.set_config(config); });
      CHECK(live.config().max_release_ms == AdaptiveReleaseConfig{}.max_release_ms);
    }
  }
  using SoftKneeField = float SoftKneeMaxConfig::*;
  for (const SoftKneeField field :
       {&SoftKneeMaxConfig::input_gain_db, &SoftKneeMaxConfig::ceiling_db,
        &SoftKneeMaxConfig::knee_db, &SoftKneeMaxConfig::release_ms}) {
    for (const float bad : {nan, inf}) {
      SoftKneeMaxConfig config;
      config.*field = bad;
      SoftKneeMax live({});
      refuses([&] { (void)SoftKneeMax{config}; }, [&] { live.set_config(config); });
    }
  }
  using MaximizerField = float MaximizerConfig::*;
  for (const MaximizerField field :
       {&MaximizerConfig::input_gain_db, &MaximizerConfig::ceiling_db,
        &MaximizerConfig::lookahead_ms, &MaximizerConfig::release_ms}) {
    for (const float bad : {nan, inf}) {
      MaximizerConfig config;
      config.*field = bad;
      Maximizer live({});
      refuses([&] { (void)Maximizer{config}; }, [&] { live.set_config(config); });
    }
  }

  // Live automation never sees a non-finite value on any of the three.
  AdaptiveRelease adaptive({});
  SoftKneeMax soft_knee({});
  Maximizer maximizer({});
  for (unsigned int id = 0; id < 8; ++id) {
    CHECK_FALSE(adaptive.set_parameter(id, nan));
    CHECK_FALSE(soft_knee.set_parameter(id, nan));
    CHECK_FALSE(maximizer.set_parameter(id, nan));
  }
}

TEST_CASE("AdaptiveRelease sizes itself and its inner limiter by the prepared channel count",
          "[mastering][maximizer]") {
  const AdaptiveReleaseConfig config{-6.0f, 0.0f, 10.0f, 120.0f};
  constexpr int kBlock = 512;
  for (const int rate : {44100, 48000}) {
    CAPTURE(rate);
    const auto left_in = generate_sine_samples(220.0f, rate, kBlock * 8, 1.0f);
    const auto right_in = generate_sine_samples(330.0f, rate, kBlock * 8, 0.8f);
    const auto render = [&](AdaptiveRelease& processor) {
      std::vector<float> left = left_in;
      std::vector<float> right = right_in;
      for (int offset = 0; offset < static_cast<int>(left.size()); offset += kBlock) {
        float* block[] = {left.data() + offset, right.data() + offset};
        processor.process(block, 2, kBlock);
      }
      return std::make_pair(left, right);
    };

    AdaptiveRelease realtime(config);
    realtime.prepare(rate, kBlock);
    AdaptiveRelease stereo(config);
    stereo.prepare(rate, kBlock, 2);
    const auto [stereo_left, stereo_right] = render(stereo);
    const auto [default_left, default_right] = render(realtime);
    CHECK(sonare::test::ranges_within_roundoff(stereo_left, default_left));
    CHECK(sonare::test::ranges_within_roundoff(stereo_right, default_right));

    // A third channel is outside the stereo bound, for the chunk pointers and the limiter alike.
    std::vector<std::vector<float>> wide(3, std::vector<float>(kBlock, 0.5f));
    const auto wide_before = wide;
    float* wide_block[] = {wide[0].data(), wide[1].data(), wide[2].data()};
    sonare::ErrorCode error = sonare::ErrorCode::Ok;
    try {
      stereo.process(wide_block, 3, kBlock);
    } catch (const sonare::SonareException& exception) {
      error = exception.code();
    }
    CHECK(error == sonare::ErrorCode::InvalidParameter);
    CHECK(wide == wide_before);
    CHECK_NOTHROW(realtime.process(wide_block, 3, kBlock));
  }
}

namespace {

// Sustained low tone under periodic transients, driven hard enough that the
// limiter under the adaptive release is working continuously.
std::vector<float> adaptive_release_program(int samples, int sample_rate) {
  std::vector<float> out(static_cast<std::size_t>(samples), 0.0f);
  const int period = sample_rate / 8;
  for (int i = 0; i < samples; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    float value = 0.35f * std::sin(2.0f * sonare::constants::kPi * 110.0f * t);
    const int local = i % period;
    if (local < 96) {
      value += 1.2f * (1.0f - static_cast<float>(local) / 96.0f);
    }
    out[static_cast<std::size_t>(i)] = value;
  }
  return out;
}

// Renders @p input through one AdaptiveRelease instance, handing it @p blocks
// samples at a time (cycling through the list; the last chunk is what is left).
std::vector<float> run_adaptive_release(const std::vector<float>& input,
                                        const AdaptiveReleaseConfig& config,
                                        const std::vector<int>& blocks, int prepared_block,
                                        int sample_rate) {
  std::vector<float> output = input;
  AdaptiveRelease processor(config);
  processor.prepare(sample_rate, prepared_block);
  const int total = static_cast<int>(output.size());
  int offset = 0;
  std::size_t index = 0;
  while (offset < total) {
    const int count = std::min(blocks[index % blocks.size()], total - offset);
    float* channels[] = {output.data() + offset};
    processor.process(channels, 1, count);
    offset += count;
    ++index;
  }
  return output;
}

float max_abs_difference(const std::vector<float>& a, const std::vector<float>& b) {
  REQUIRE(a.size() == b.size());
  float worst = 0.0f;
  for (std::size_t i = 0; i < a.size(); ++i) {
    worst = std::max(worst, std::abs(a[i] - b[i]));
  }
  return worst;
}

}  // namespace

// A host's buffer size is an arbitrary choice: a 0.5 s preview rendered in
// 512-sample callbacks and the same material rendered in one offline block must
// come out identical. Every envelope AdaptiveRelease keeps (crest peak, running
// RMS, release smoothing) advances per sample at a rate fixed by the sample
// rate and the configured milliseconds, and the release it hands the inner
// limiter is published on a grid anchored to the stream position, so nothing
// here may be derived from num_samples.
TEST_CASE("AdaptiveRelease output does not depend on the caller's block size",
          "[mastering][maximizer][block_invariance]") {
  using sonare::mastering::api::internal::kOfflineProcessorBlockSize;
  constexpr int kSampleRate = 48000;
  // One whole offline block plus a ragged tail, so the reference render also
  // exercises a short final chunk.
  const int total = kOfflineProcessorBlockSize + 1024;
  const auto input = adaptive_release_program(total, kSampleRate);
  const AdaptiveReleaseConfig config;  // defaults: 30 ms crest, 20 ms smoothing

  const auto offline = run_adaptive_release(input, config, {kOfflineProcessorBlockSize},
                                            kOfflineProcessorBlockSize, kSampleRate);

  // A typical host callback, prepared at its own block size the way a live
  // host would.
  CHECK(sonare::test::ranges_within_roundoff(
      run_adaptive_release(input, config, {512}, 512, kSampleRate), offline));
  // A ragged split that lands mid-transient and inside the control grid.
  CHECK(sonare::test::ranges_within_roundoff(
      run_adaptive_release(input, config, {17, 31, 64, 512, 3000}, 4096, kSampleRate), offline));
}

// crestWindowMs and releaseSmoothingMs are published, automatable parameters.
// Both set the speed of a per-sample envelope, so both must still shape the
// render when the whole signal arrives as one offline block. Deriving their
// coefficients from num_samples instead made the exponent underflow (a 65536
// sample block against a 30 ms window is exp(-45)), pinning both rates at
// "instantaneous" and rendering the two knobs bit-for-bit inert.
TEST_CASE("AdaptiveRelease crest window and release smoothing shape a single-block render",
          "[mastering][maximizer][block_invariance]") {
  constexpr int kSampleRate = 48000;
  constexpr int kTotal = 32768;  // one block, far longer than either time constant
  const auto input = adaptive_release_program(kTotal, kSampleRate);

  auto render = [&](float crest_window_ms, float release_smoothing_ms) {
    AdaptiveReleaseConfig config;
    config.crest_window_ms = crest_window_ms;
    config.release_smoothing_ms = release_smoothing_ms;
    return run_adaptive_release(input, config, {kTotal}, kTotal, kSampleRate);
  };

  const AdaptiveReleaseConfig defaults;
  const auto reference = render(defaults.crest_window_ms, defaults.release_smoothing_ms);
  const float crest_delta =
      max_abs_difference(render(1.0f, defaults.release_smoothing_ms), reference);
  const float smoothing_delta =
      max_abs_difference(render(defaults.crest_window_ms, 0.0f), reference);
  CAPTURE(crest_delta, smoothing_delta);
  CHECK(crest_delta > 1.0e-3f);
  CHECK(smoothing_delta > 1.0e-3f);
}

TEST_CASE("AdaptiveRelease preserves lookahead state across release updates",
          "[mastering][maximizer]") {
  AdaptiveRelease limiter({-6.0f, 1.0f, 10.0f, 120.0f});
  limiter.prepare(1000.0, 1);

  std::vector<float> first = {1.0f};
  process(limiter, first);
  REQUIRE_THAT(first[0], WithinAbs(0.0f, 0.0001f));

  float released_sample = 0.0f;
  for (int i = 0; i < limiter.latency_samples(); ++i) {
    std::vector<float> block = {0.0f};
    process(limiter, block);
    released_sample = std::max(released_sample, block[0]);
  }

  REQUIRE(released_sample > 0.2f);
  REQUIRE(released_sample <= 0.502f);
}

TEST_CASE("AdaptiveRelease accepts realtime automation on every parameter",
          "[mastering][maximizer]") {
  AdaptiveRelease limiter;
  for (unsigned int id = 0; id <= 6u; ++id) {
    CAPTURE(id);
    REQUIRE(limiter.parameter_is_realtime_safe(id));
  }
}

TEST_CASE("LoudnessOptimize moves loudness toward target without exceeding ceiling",
          "[mastering][maximizer]") {
  const Audio input = sine_audio(0.05f);
  const auto result = loudness_optimize(input, {-20.0f, -1.0f, 4});

  REQUIRE(result.audio.size() == input.size());
  REQUIRE(result.applied_gain_db > 0.0f);
  REQUIRE(std::isfinite(result.input_lufs));
  REQUIRE(std::isfinite(result.output_lufs));
  REQUIRE(std::abs(result.output_lufs + 20.0f) < std::abs(result.input_lufs + 20.0f));
  REQUIRE(metering::true_peak_db(result.audio, 4) <= -0.99f);
}

TEST_CASE("LoudnessOptimize drives its limiter toward a target the headroom cannot reach",
          "[mastering][maximizer]") {
  // A 0 LUFS target at a -6 dB ceiling asks for more gain than the peak headroom
  // has: the limiter is what closes the distance, so the static gain goes up and
  // the ceiling is enforced afterwards.
  const Audio input = sine_audio(0.8f);
  LoudnessOptimizeConfig config;
  config.target_lufs = 0.0f;
  config.ceiling_dbtp = -6.0f;
  const auto result = loudness_optimize(input, config);

  REQUIRE(result.applied_gain_db > 0.0f);
  // Never more than the requested target - input gain, whatever the allowance.
  REQUIRE(result.applied_gain_db <= config.target_lufs - result.input_lufs + 1e-3f);
  REQUIRE(metering::true_peak_db(result.audio, 4) <= -5.99f);
  // A steady sine cannot be limited into loudness, so the target is missed and
  // the result has to say so.
  REQUIRE(result.loudness_target_limited);
}

TEST_CASE("LoudnessOptimize clamps to the bare headroom at zero limiter allowance",
          "[mastering][maximizer]") {
  const Audio input = sine_audio(0.8f);
  LoudnessOptimizeConfig config;
  config.target_lufs = 0.0f;
  config.ceiling_dbtp = -6.0f;
  config.max_limiter_gain_reduction_db = 0.0f;
  const auto result = loudness_optimize(input, config);

  REQUIRE(result.applied_gain_db < 0.0f);
  REQUIRE(metering::true_peak_db(result.audio, 4) <= -5.99f);
  REQUIRE(result.loudness_target_limited);
}

TEST_CASE("LoudnessOptimize rejects a negative limiter allowance", "[mastering][maximizer]") {
  LoudnessOptimizeConfig config;
  config.max_limiter_gain_reduction_db = -1.0f;
  REQUIRE_THROWS(loudness_optimize(sine_audio(0.5f), config));
}

namespace {

// A loud half followed by a quiet one, so the post-gain limiter is driven into
// gain reduction and then recovers: the release time governs that recovery, and
// two different releases cannot produce the same samples.
std::vector<float> limiter_driving_signal(int sample_rate, float duration_sec) {
  const int total = static_cast<int>(duration_sec * static_cast<float>(sample_rate));
  std::vector<float> samples = generate_sine_samples(1000.0f, sample_rate, total, 0.9f);
  for (int index = total / 2; index < total; ++index) {
    samples[static_cast<size_t>(index)] *= 0.05f;
  }
  return samples;
}

sonare::mastering::api::MonoResult loudness_mono(
    const std::vector<float>& samples, int sample_rate,
    const std::vector<sonare::mastering::api::Param>& params) {
  return sonare::mastering::api::apply_named_processor("maximizer.loudnessOptimize", samples.data(),
                                                       samples.size(), sample_rate, params);
}

sonare::mastering::api::StereoResult loudness_stereo(
    const std::vector<float>& samples, int sample_rate,
    const std::vector<sonare::mastering::api::Param>& params) {
  return sonare::mastering::api::apply_named_processor_stereo("maximizer.loudnessOptimize",
                                                              samples.data(), samples.data(),
                                                              samples.size(), sample_rate, params);
}

}  // namespace

TEST_CASE("maximizer.loudnessOptimize validates one parameter map identically on both entry points",
          "[mastering][maximizer]") {
  constexpr int kSampleRate = 48000;
  const std::vector<float> samples = limiter_driving_signal(kSampleRate, 0.25f);

  struct Case {
    const char* key;
    double value;
    bool accepted;
  };
  const Case cases[] = {
      {"releaseMs", 0.0, false},
      {"releaseMs", -1.0, false},
      {"releaseMs", std::numeric_limits<double>::quiet_NaN(), false},
      {"releaseMs", std::numeric_limits<double>::infinity(), false},
      {"releaseMs", 50.0, true},
      {"maxLimiterGainReductionDb", -3.0, false},
      {"maxLimiterGainReductionDb", -0.0001, false},
      {"maxLimiterGainReductionDb", 0.0, true},
      {"maxLimiterGainReductionDb", 6.0, true},
  };

  for (const Case& test_case : cases) {
    CAPTURE(test_case.key, test_case.value);
    const std::vector<sonare::mastering::api::Param> params = {{test_case.key, test_case.value}};
    if (test_case.accepted) {
      CHECK_NOTHROW(loudness_mono(samples, kSampleRate, params));
      CHECK_NOTHROW(loudness_stereo(samples, kSampleRate, params));
    } else {
      CHECK_THROWS_AS(loudness_mono(samples, kSampleRate, params), SonareException);
      CHECK_THROWS_AS(loudness_stereo(samples, kSampleRate, params), SonareException);
    }
  }
}

TEST_CASE("maximizer.loudnessOptimize releaseMs is a plain value and 0 is refused",
          "[mastering][maximizer]") {
  constexpr int kSampleRate = 48000;
  const std::vector<float> samples = limiter_driving_signal(kSampleRate, 0.25f);
  // A target the peak headroom cannot reach, so the limiter is doing the work
  // and its release is audible in the output.
  const std::vector<sonare::mastering::api::Param> base = {{"targetLufs", 0.0},
                                                           {"ceilingDbtp", -6.0}};
  auto with_release = [&](double release_ms) {
    std::vector<sonare::mastering::api::Param> params = base;
    params.push_back({"releaseMs", release_ms});
    return params;
  };

  CHECK_THROWS_AS(loudness_mono(samples, kSampleRate, with_release(0.0)), SonareException);
  CHECK_THROWS_AS(loudness_stereo(samples, kSampleRate, with_release(0.0)), SonareException);
  const auto library_default = loudness_mono(samples, kSampleRate, base);
  const auto explicit_default = loudness_mono(samples, kSampleRate, with_release(50.0));
  const auto immediate = loudness_mono(samples, kSampleRate, with_release(1.0));
  CHECK(explicit_default.samples == library_default.samples);
  CHECK(explicit_default.samples != immediate.samples);
}

TEST_CASE("LoudnessOptimize returns time-aligned output and reports the latency it removed",
          "[mastering][maximizer]") {
  // The helper pads by the internal true-peak limiter's look-ahead, processes,
  // and drops the leading delayed samples, so the returned audio is already
  // time-aligned. The reported latency is that look-ahead, as it is for every
  // other processor, and is not to be trimmed again.
  const Audio input = sine_audio(0.05f);
  const auto result = loudness_optimize(input, {-20.0f, -1.0f, 4});

  REQUIRE(result.audio.size() == input.size());
  REQUIRE(result.latency_samples > 0);
}

TEST_CASE("LoudnessOptimize accepts meter-supported true-peak oversample factors",
          "[mastering][maximizer]") {
  const Audio input = sine_audio(0.05f, 48000, 0.1f);
  for (int factor : {1, 2, 4, 8, 16}) {
    const auto result = loudness_optimize(input, {-20.0f, -1.0f, factor});
    REQUIRE(result.audio.size() == input.size());
    REQUIRE(std::isfinite(result.output_lufs));
  }
}

TEST_CASE("LoudnessOptimize rejects unsupported true-peak oversample factors",
          "[mastering][maximizer]") {
  const Audio input = sine_audio(0.05f, 48000, 0.1f);
  for (int factor : {0, 3, 5, 6, 7, 32}) {
    REQUIRE_THROWS(loudness_optimize(input, {-20.0f, -1.0f, factor}));
  }
}

TEST_CASE("StreamingPreview reports platform normalization and ceiling risk",
          "[mastering][maximizer]") {
  const Audio input = sine_audio(0.2f);
  const std::vector<StreamingPlatform> platforms = {{"Test", 0.0f, -6.0f}};

  const auto result = streaming_preview(input, platforms);

  REQUIRE(result.size() == 1);
  REQUIRE(result[0].name == "Test");
  REQUIRE(std::isfinite(result[0].integrated_lufs));
  REQUIRE(std::isfinite(result[0].true_peak_db));
  REQUIRE_THAT(result[0].normalization_gain_db,
               WithinAbs(0.0f - result[0].integrated_lufs, 0.001f));
  REQUIRE(result[0].ceiling_risk);
}

TEST_CASE("StreamingPreview reads silence as -inf levels and an unmeasured gain",
          "[mastering][maximizer]") {
  const Audio silence = Audio::from_vector(std::vector<float>(48000 * 2, 0.0f), 48000);
  const auto result = streaming_preview(silence);

  REQUIRE_FALSE(result.empty());
  for (const auto& platform : result) {
    CHECK((std::isinf(platform.integrated_lufs) && platform.integrated_lufs < 0.0f));
    CHECK((std::isinf(platform.true_peak_db) && platform.true_peak_db < 0.0f));
    CHECK(std::isnan(platform.normalization_gain_db));
    CHECK_FALSE(platform.ceiling_risk);
  }
  const std::string text = streaming_preview_to_json(result);
  CHECK(text.find("normalizationGainDb") == std::string::npos);
  CHECK(text.find("\"truePeakDbtp\":null") != std::string::npos);
}

TEST_CASE("StreamingPreview measures a stereo pair with channel summing",
          "[mastering][maximizer]") {
  constexpr int sample_rate = 48000;
  constexpr int frames = sample_rate * 4;
  const std::vector<float> left = generate_sine_samples(1000.0f, sample_rate, frames, 0.2f);
  const std::vector<float> right = generate_sine_samples(1731.0f, sample_rate, frames, 0.2f);

  std::vector<float> interleaved(static_cast<size_t>(frames) * 2);
  std::vector<float> downmix(static_cast<size_t>(frames));
  for (size_t index = 0; index < static_cast<size_t>(frames); ++index) {
    interleaved[2 * index] = left[index];
    interleaved[2 * index + 1] = right[index];
    downmix[index] = 0.5f * (left[index] + right[index]);
  }

  const std::vector<StreamingPlatform> platforms = {{"Test", -14.0f, -1.0f}};
  const auto stereo =
      streaming_preview_interleaved(interleaved.data(), frames, 2, sample_rate, platforms);
  const auto mono = streaming_preview(Audio::from_vector(downmix, sample_rate), platforms);

  const float expected =
      metering::lufs_interleaved(interleaved.data(), frames, 2, sample_rate).integrated_lufs;
  REQUIRE_THAT(stereo[0].integrated_lufs, WithinAbs(expected, 0.01f));

  // BS.1770 sums the channel powers while the 0.5*(L+R) downmix a mono caller
  // has to build quarters them, so a decorrelated pair reads 6.02 dB low. The
  // normalization gain is target minus that measurement, so the error passes
  // straight through to the gain and to the ceiling-risk verdict built on it.
  REQUIRE_THAT(stereo[0].integrated_lufs - mono[0].integrated_lufs, WithinAbs(6.02f, 0.3f));
  REQUIRE_THAT(stereo[0].normalization_gain_db,
               WithinAbs(-14.0f - stereo[0].integrated_lufs, 0.001f));
  REQUIRE_THAT(mono[0].normalization_gain_db - stereo[0].normalization_gain_db,
               WithinAbs(6.02f, 0.3f));
}

TEST_CASE("StreamingPreview keeps a measurement where a downmix cancels",
          "[mastering][maximizer]") {
  constexpr int sample_rate = 48000;
  constexpr int frames = sample_rate * 4;
  const std::vector<float> left = generate_sine_samples(1000.0f, sample_rate, frames, 0.5f);

  // Anti-phase pair: the downmix is silence, so the mono path falls below the
  // absolute gate and reports a non-finite loudness with a gain that is not measured, while
  // the program itself is loud.
  std::vector<float> interleaved(static_cast<size_t>(frames) * 2);
  std::vector<float> downmix(static_cast<size_t>(frames));
  for (size_t index = 0; index < static_cast<size_t>(frames); ++index) {
    interleaved[2 * index] = left[index];
    interleaved[2 * index + 1] = -left[index];
    downmix[index] = 0.5f * (left[index] - left[index]);
  }

  const std::vector<StreamingPlatform> platforms = {{"Test", -14.0f, -1.0f}};
  const auto stereo =
      streaming_preview_interleaved(interleaved.data(), frames, 2, sample_rate, platforms);
  const auto mono = streaming_preview(Audio::from_vector(downmix, sample_rate), platforms);

  REQUIRE(!std::isfinite(mono[0].integrated_lufs));
  REQUIRE(std::isnan(mono[0].normalization_gain_db));
  REQUIRE(std::isfinite(stereo[0].integrated_lufs));
  REQUIRE_THAT(
      stereo[0].integrated_lufs,
      WithinAbs(
          metering::lufs_interleaved(interleaved.data(), frames, 2, sample_rate).integrated_lufs,
          0.01f));
  REQUIRE(stereo[0].normalization_gain_db != 0.0f);
}

TEST_CASE("StreamingPreview rejects invalid interleaved input", "[mastering][maximizer]") {
  const std::vector<float> samples(128, 0.1f);
  REQUIRE_THROWS(streaming_preview_interleaved(nullptr, 64, 2, 48000));
  REQUIRE_THROWS(streaming_preview_interleaved(samples.data(), 0, 2, 48000));
  REQUIRE_THROWS(streaming_preview_interleaved(samples.data(), 64, 0, 48000));
  REQUIRE_THROWS(streaming_preview_interleaved(samples.data(), 64, 2, 0));
  REQUIRE_THROWS(streaming_preview_interleaved(samples.data(), 64, 2, 48000, {}));
}

TEST_CASE("Maximizer processors validate configuration and state", "[mastering][maximizer]") {
  REQUIRE_THROWS(Maximizer({0.0f, -1.0f, -1.0f, 10.0f}));
  REQUIRE_THROWS(TruePeakLimiter({-1.0f, 1.0f, 10.0f, 0}));
  REQUIRE_THROWS(AdaptiveRelease({-1.0f, 1.0f, 20.0f, 10.0f}));
  REQUIRE_THROWS(AdaptiveRelease({-1.0f, 1.0f, 20.0f, 100.0f, 30.0f, 2.0f, 10.0f, -1.0f}));
  REQUIRE_THROWS(SoftKneeMax({0.0f, -1.0f, -1.0f, 10.0f}));

  Maximizer unprepared;
  std::vector<float> signal(4, 0.0f);
  float* channels[] = {signal.data()};
  REQUIRE_THROWS(unprepared.process(channels, 1, 4));

  const Audio empty;
  REQUIRE_THROWS(loudness_optimize(empty));
  REQUIRE_THROWS(streaming_preview(empty));
}

TEST_CASE("Limiter configurations reject nonfinite values before changing live state",
          "[maximizer][limiter][nonfinite]") {
  const float invalid =
      GENERATE(std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
               -std::numeric_limits<float>::infinity());
  const int field = GENERATE(0, 1, 2);
  TruePeakLimiterConfig bad;
  if (field == 0) bad.ceiling_dbtp = invalid;
  if (field == 1) bad.lookahead_ms = invalid;
  if (field == 2) bad.release_ms = invalid;
  CHECK_THROWS(TruePeakLimiter{bad});
  TruePeakLimiter limiter;
  if (field != 1) limiter.prepare(48000.0, 32, 1);
  const int latency = limiter.latency_samples();
  CHECK_THROWS(limiter.set_config(bad));
  CHECK(limiter.config().ceiling_dbtp == -1.0f);
  CHECK(limiter.config().lookahead_ms == 1.0f);
  CHECK(limiter.config().release_ms == 50.0f);
  CHECK(limiter.latency_samples() == latency);

  sonare::mastering::dynamics::BrickwallLimiterConfig brick_bad;
  if (field == 0) brick_bad.ceiling_db = invalid;
  if (field == 1) brick_bad.lookahead_ms = invalid;
  if (field == 2) brick_bad.release_ms = invalid;
  CHECK_THROWS(sonare::mastering::dynamics::BrickwallLimiter{brick_bad});
  sonare::mastering::dynamics::BrickwallLimiter brick;
  CHECK_THROWS(brick.set_config(brick_bad));
  CHECK(brick.config().ceiling_db == -1.0f);
  CHECK(brick.config().lookahead_ms == 1.0f);
  CHECK(brick.config().release_ms == 50.0f);
  sonare::mastering::dynamics::LimiterConfig inner_bad;
  if (field == 0) inner_bad.threshold_db = invalid;
  if (field == 1) inner_bad.lookahead_ms = invalid;
  if (field == 2) inner_bad.release_ms = invalid;
  CHECK_THROWS(sonare::mastering::dynamics::Limiter{inner_bad});
  sonare::mastering::dynamics::Limiter inner;
  const auto inner_original = inner.config();
  CHECK_THROWS(inner.set_config(inner_bad));
  CHECK(inner.config().threshold_db == inner_original.threshold_db);
  CHECK(inner.config().lookahead_ms == inner_original.lookahead_ms);
  CHECK(inner.config().release_ms == inner_original.release_ms);
}

TEST_CASE("Limiter release setters reject nonfinite values", "[maximizer][limiter][nonfinite]") {
  const float invalid =
      GENERATE(std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
               -std::numeric_limits<float>::infinity());
  TruePeakLimiter peak;
  CHECK_THROWS(peak.set_release_ms(invalid));
  CHECK(peak.config().release_ms == 50.0f);
  sonare::mastering::dynamics::BrickwallLimiter brick;
  CHECK_THROWS(brick.set_release_ms(invalid));
  CHECK(brick.config().release_ms == 50.0f);
  sonare::mastering::dynamics::Limiter inner;
  const float original = inner.config().release_ms;
  CHECK_THROWS(inner.set_release_ms(invalid));
  CHECK(inner.config().release_ms == original);
}

TEST_CASE("Limiter preparation rejects unsafe sample rates without changing latency",
          "[maximizer][limiter][sample_rate]") {
  const double invalid =
      GENERATE(std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
               -std::numeric_limits<double>::infinity(), 1.0e300);
  TruePeakLimiter peak;
  peak.prepare(48000.0, 32, 1);
  const int peak_latency = peak.latency_samples();
  CHECK_THROWS(peak.prepare(invalid, 32, 1));
  CHECK(peak.latency_samples() == peak_latency);
  sonare::mastering::dynamics::BrickwallLimiter brick;
  brick.prepare(48000.0, 32);
  const int brick_latency = brick.latency_samples();
  CHECK_THROWS(brick.prepare(invalid, 32));
  CHECK(brick.latency_samples() == brick_latency);
  sonare::mastering::dynamics::Limiter inner;
  inner.prepare(48000.0, 32);
  const int inner_latency = inner.latency_samples();
  CHECK_THROWS(inner.prepare(invalid, 32));
  CHECK(inner.latency_samples() == inner_latency);
}

TEST_CASE("Prepared limiters reject unrepresentable lookahead without changing config",
          "[maximizer][limiter][lookahead]") {
  auto check = [](auto& limiter) {
    limiter.prepare(48000.0, 32);
    const auto original = limiter.config();
    const int latency = limiter.latency_samples();
    auto invalid = original;
    invalid.lookahead_ms = 1.0e8f;
    CHECK_THROWS(limiter.set_config(invalid));
    CHECK(limiter.config().lookahead_ms == original.lookahead_ms);
    CHECK(limiter.latency_samples() == latency);
  };
  TruePeakLimiter peak;
  check(peak);
  sonare::mastering::dynamics::BrickwallLimiter brick;
  check(brick);
  sonare::mastering::dynamics::Limiter inner;
  check(inner);
}

namespace {

// Runs @p operation and returns the refusal text, or an empty string when nothing was refused
// as InvalidParameter.
template <typename Operation>
std::string invalid_parameter_text(Operation&& operation) {
  try {
    operation();
  } catch (const SonareException& error) {
    if (error.code() == ErrorCode::InvalidParameter) return error.what();
  }
  return {};
}

}  // namespace

TEST_CASE("Every lookahead stage refuses a lookahead past the shared ceiling",
          "[maximizer][limiter][lookahead]") {
  namespace dyn = sonare::mastering::dynamics;
  using dyn::kMaxLookaheadMs;
  const std::string expected = "lookahead_ms must be finite and in [0, 5000]";
  REQUIRE(kMaxLookaheadMs == 5000.0);
  for (const float lookahead_ms : {5000.5f, 1.0e6f}) {
    CAPTURE(lookahead_ms);
    // Construction refuses before any prepare() has sized a delay line.
    dyn::LimiterConfig limiter;
    limiter.lookahead_ms = lookahead_ms;
    CHECK(invalid_parameter_text([&] { (void)dyn::Limiter{limiter}; }) == expected);
    dyn::BrickwallLimiterConfig brick;
    brick.lookahead_ms = lookahead_ms;
    CHECK(invalid_parameter_text([&] { (void)dyn::BrickwallLimiter{brick}; }) == expected);
    dyn::TransientShaperConfig shaper;
    shaper.lookahead_ms = lookahead_ms;
    CHECK(invalid_parameter_text([&] { (void)dyn::TransientShaper{shaper}; }) == expected);
    dyn::SidechainRouterConfig router;
    router.lookahead_ms = lookahead_ms;
    CHECK(invalid_parameter_text([&] { (void)dyn::SidechainRouter{router}; }) == expected);
    MaximizerConfig maximizer;
    maximizer.lookahead_ms = lookahead_ms;
    CHECK(invalid_parameter_text([&] { (void)Maximizer{maximizer}; }) == expected);
    TruePeakLimiterConfig peak;
    peak.lookahead_ms = lookahead_ms;
    CHECK(invalid_parameter_text([&] { (void)TruePeakLimiter{peak}; }) == expected);
    AdaptiveReleaseConfig adaptive;
    adaptive.lookahead_ms = lookahead_ms;
    CHECK(invalid_parameter_text([&] { (void)AdaptiveRelease{adaptive}; }) == expected);

    // A prepared stage refuses the same value in set_config and keeps its delay line.
    dyn::Limiter prepared;
    prepared.prepare(48000.0, 32, 1);
    const int latency = prepared.latency_samples();
    dyn::LimiterConfig changed = prepared.config();
    changed.lookahead_ms = lookahead_ms;
    CHECK(invalid_parameter_text([&] { prepared.set_config(changed); }) == expected);
    CHECK(prepared.latency_samples() == latency);
  }
}

TEST_CASE("A lookahead at the shared ceiling prepares, and no sample rate stretches it further",
          "[maximizer][limiter][lookahead]") {
  namespace dyn = sonare::mastering::dynamics;
  using dyn::kMaxLookaheadMs;
  using dyn::kMaxLookaheadSamples;
  dyn::LimiterConfig config;
  config.lookahead_ms = static_cast<float>(kMaxLookaheadMs);
  dyn::Limiter limiter(config);
  limiter.prepare(8000.0, 32, 1);
  CHECK(limiter.latency_samples() == 40000);

  TruePeakLimiterConfig peak_config;
  peak_config.lookahead_ms = static_cast<float>(kMaxLookaheadMs);
  TruePeakLimiter peak(peak_config);
  peak.prepare(8000.0, 32, 1);
  CHECK(peak.latency_samples() >= 40000);

  // Past kMaxAudioSampleRate the prepare refuses the rate, and the sample ceiling refuses alone.
  REQUIRE(kMaxLookaheadSamples == 1920000);
  dyn::Limiter fast(config);
  CHECK(invalid_parameter_text([&] { fast.prepare(768000.0, 32, 1); }) ==
        "sample_rate must round into [1, 384000]");
  CHECK(fast.latency_samples() == 0);
  CHECK(invalid_parameter_text([&] {
          (void)dyn::checked_lookahead_samples(768000.0, static_cast<float>(kMaxLookaheadMs));
        }) == "lookahead_ms must keep the lookahead at most 1920000 samples at sample_rate");
}

#if defined(SONARE_WITH_MIXING)
TEST_CASE("TruePeakLimiter sizes its lookahead delay lines by the prepared channel count",
          "[maximizer][lookahead]") {
  TruePeakLimiterConfig config;
  config.lookahead_ms = 100.0f;
  config.oversample_factor = 16;
  // One channel of the oversampled lookahead line: 100 ms at 48 kHz, 16x, as float.
  constexpr long long kOversampledLineBytes = 4800LL * 16LL * 4LL;
  const auto prepared_peak = [&](int channels) {
    TruePeakLimiter limiter(config);
    sonare::test::PeakLiveBytesGuard guard;
    limiter.prepare(48000.0, 64, channels);
    return guard.peak();
  };
  const long long one_channel_peak = prepared_peak(1);
  const long long eight_channel_peak = prepared_peak(8);
  CHECK(one_channel_peak > kOversampledLineBytes);
  // Lines sized for a fixed 64 channels would make both prepares hold the same footprint.
  CHECK(eight_channel_peak - one_channel_peak > 6 * kOversampledLineBytes);
}
#endif

namespace {

struct ParameterWrite {
  unsigned int id;
  float value;
};

// Renders the adaptive-release program after applying @p writes, in order,
// between construction with @p start and prepare().
std::vector<float> render_adaptive_release_after(const AdaptiveReleaseConfig& start,
                                                 const std::vector<ParameterWrite>& writes,
                                                 float* final_release_ms = nullptr) {
  constexpr int kRate = 48000;
  constexpr int kBlock = 512;
  AdaptiveRelease processor(start);
  for (const auto& write : writes) REQUIRE(processor.set_parameter(write.id, write.value));
  processor.prepare(kRate, kBlock);
  auto output = adaptive_release_program(kRate / 2, kRate);
  for (std::size_t offset = 0; offset < output.size(); offset += kBlock) {
    const int count = static_cast<int>(std::min<std::size_t>(kBlock, output.size() - offset));
    float* channels[] = {output.data() + offset};
    processor.process(channels, 1, count);
  }
  if (final_release_ms != nullptr) *final_release_ms = processor.current_release_ms();
  return output;
}

}  // namespace

TEST_CASE("AdaptiveRelease bound pairs refuse a crossing write and accept the ordered one",
          "[mastering][maximizer][adaptive_release]") {
  constexpr float kTolerance = 1.0e-6f;
  const bool release_pair = GENERATE(true, false);
  const bool upward = GENERATE(true, false);
  INFO((release_pair ? "release pair" : "crest pair") << (upward ? ", upward" : ", downward"));

  AdaptiveReleaseConfig low_config;
  AdaptiveReleaseConfig high_config;
  low_config.min_release_ms = 10.0f;
  low_config.max_release_ms = 100.0f;
  high_config.min_release_ms = 200.0f;
  high_config.max_release_ms = 400.0f;
  low_config.crest_low = 2.0f;
  low_config.crest_high = 10.0f;
  high_config.crest_low = 20.0f;
  high_config.crest_high = 30.0f;
  const AdaptiveReleaseConfig& start = upward ? low_config : high_config;
  const AdaptiveReleaseConfig& target = upward ? high_config : low_config;

  const unsigned int low_id = release_pair ? 1u : 4u;
  const unsigned int high_id = release_pair ? 2u : 5u;
  const float low_value = release_pair ? target.min_release_ms : target.crest_low;
  const float high_value = release_pair ? target.max_release_ms : target.crest_high;

  // Moving up, the upper bound has to go first; moving down, the lower one.
  const std::vector<ParameterWrite> ordered =
      upward ? std::vector<ParameterWrite>{{high_id, high_value}, {low_id, low_value}}
             : std::vector<ParameterWrite>{{low_id, low_value}, {high_id, high_value}};
  AdaptiveRelease refused(start);
  CHECK_FALSE(refused.set_parameter(upward ? low_id : high_id, upward ? low_value : high_value));
  CHECK(refused.config().min_release_ms == start.min_release_ms);
  CHECK(refused.config().max_release_ms == start.max_release_ms);
  CHECK(refused.config().crest_low == start.crest_low);
  CHECK(refused.config().crest_high == start.crest_high);

  AdaptiveReleaseConfig written = start;
  if (release_pair) {
    written.min_release_ms = target.min_release_ms;
    written.max_release_ms = target.max_release_ms;
  } else {
    written.crest_low = target.crest_low;
    written.crest_high = target.crest_high;
  }
  float release_ordered = 0.0f;
  float release_expected = 0.0f;
  const auto rendered = render_adaptive_release_after(start, ordered, &release_ordered);
  const auto expected = render_adaptive_release_after(written, {}, &release_expected);
  CHECK_THAT(release_ordered, WithinAbs(release_expected, kTolerance));
  CHECK(max_abs_difference(rendered, expected) <= kTolerance);
}

TEST_CASE("AdaptiveRelease live parameters refuse the values set_config refuses",
          "[mastering][maximizer][adaptive_release]") {
  AdaptiveReleaseConfig start;
  start.min_release_ms = 10.0f;
  start.max_release_ms = 100.0f;
  start.crest_low = 2.0f;
  start.crest_high = 10.0f;

  struct Row {
    const char* name;
    unsigned int id;
    float refused;
    float accepted;
  };
  const Row rows[] = {
      {"ceiling above zero", 0u, 0.25f, 0.0f},       {"min release negative", 1u, -0.5f, 0.0f},
      {"min release above max", 1u, 100.5f, 100.0f}, {"max release below min", 2u, 9.5f, 10.0f},
      {"crest window zero", 3u, 0.0f, 1.0e-3f},      {"crest low zero", 4u, 0.0f, 1.0e-3f},
      {"crest low above high", 4u, 10.5f, 10.0f},    {"crest high below low", 5u, 1.5f, 2.0f},
      {"smoothing negative", 6u, -0.5f, 0.0f},
  };
  for (const bool prepared : {false, true}) {
    for (const Row& row : rows) {
      INFO(row.name << (prepared ? " (prepared)" : " (unprepared)"));
      AdaptiveRelease processor(start);
      if (prepared) processor.prepare(48000.0, 256);
      CHECK_FALSE(processor.set_parameter(row.id, row.refused));
      const auto& config = processor.config();
      CHECK(config.ceiling_dbtp == start.ceiling_dbtp);
      CHECK(config.min_release_ms == start.min_release_ms);
      CHECK(config.max_release_ms == start.max_release_ms);
      CHECK(config.crest_window_ms == start.crest_window_ms);
      CHECK(config.crest_low == start.crest_low);
      CHECK(config.crest_high == start.crest_high);
      CHECK(config.release_smoothing_ms == start.release_smoothing_ms);

      CHECK(processor.set_parameter(row.id, row.accepted));
      const auto& applied = processor.config();
      const float stored[] = {applied.ceiling_dbtp,        applied.min_release_ms,
                              applied.max_release_ms,      applied.crest_window_ms,
                              applied.crest_low,           applied.crest_high,
                              applied.release_smoothing_ms};
      CHECK(stored[row.id] == row.accepted);
    }
  }
}

namespace {

// A refused live value changes neither the configuration nor the rendered audio; the
// value just inside the bound is stored exactly.
template <typename Make, typename Read>
void check_live_domain(const char* name, Make make, unsigned int id, float refused, float accepted,
                       Read read) {
  INFO(name);
  auto processor = make();
  auto pristine = make();
  processor.prepare(48000.0, 2048);
  pristine.prepare(48000.0, 2048);
  const float before = read(processor);
  CHECK_FALSE(processor.set_parameter(id, refused));
  CHECK(read(processor) == before);

  auto left = generate_sine_samples(1000.0f, 48000, 2048, 0.9f);
  auto right = left;
  process(processor, left);
  process(pristine, right);
  CHECK(max_abs_difference(left, right) == 0.0f);

  CHECK(processor.set_parameter(id, accepted));
  CHECK(read(processor) == accepted);
}

}  // namespace

TEST_CASE("Limiter family live parameters refuse out-of-domain values",
          "[mastering][maximizer][live_domain]") {
  const auto true_peak = [] { return TruePeakLimiter(); };
  check_live_domain("TruePeakLimiter ceiling", true_peak, 0u, 0.125f, 0.0f,
                    [](const TruePeakLimiter& p) { return p.config().ceiling_dbtp; });
  check_live_domain("TruePeakLimiter release", true_peak, 1u, -0.125f, 0.0f,
                    [](const TruePeakLimiter& p) { return p.config().release_ms; });

  const auto maximizer = [] { return Maximizer(); };
  check_live_domain("Maximizer ceiling", maximizer, 1u, 0.125f, 0.0f,
                    [](const Maximizer& p) { return p.config().ceiling_db; });
  check_live_domain("Maximizer release", maximizer, 2u, -0.125f, 0.0f,
                    [](const Maximizer& p) { return p.config().release_ms; });

  const auto soft_knee = [] { return SoftKneeMax(); };
  check_live_domain("SoftKneeMax ceiling", soft_knee, 1u, 0.125f, 0.0f,
                    [](const SoftKneeMax& p) { return p.config().ceiling_db; });
  check_live_domain("SoftKneeMax knee", soft_knee, 2u, -0.125f, 0.0f,
                    [](const SoftKneeMax& p) { return p.config().knee_db; });
  check_live_domain("SoftKneeMax release", soft_knee, 3u, -0.125f, 0.0f,
                    [](const SoftKneeMax& p) { return p.config().release_ms; });
}

TEST_CASE("AdaptiveRelease and SoftKneeMax refuse a ceiling before forwarding it",
          "[mastering][maximizer][live_domain]") {
  AdaptiveRelease adaptive;
  adaptive.prepare(48000.0, 512);
  CHECK_FALSE(adaptive.set_parameter(0, 3.0f));
  CHECK(adaptive.config().ceiling_dbtp <= 0.0f);

  SoftKneeMax soft_knee;
  soft_knee.prepare(48000.0, 512);
  CHECK_FALSE(soft_knee.set_parameter(1, 3.0f));
  CHECK(soft_knee.config().ceiling_db <= 0.0f);
}

TEST_CASE("TruePeakLimiter bounds queued output to a lowered ceiling", "[mastering][maximizer]") {
  constexpr double kRateHz = 48000.0;
  constexpr float kNewCeilingDb = -6.0f;
  const float new_ceiling = std::pow(10.0f, kNewCeilingDb / 20.0f);
  for (const int factor : {1, 2, 4, 8, 16}) {
    for (const bool input_rate_gain : {false, true}) {
      for (const bool via_config : {false, true}) {
        for (const int block : {64, 137}) {
          for (const int channels : {1, 2}) {
            CAPTURE(factor, input_rate_gain, via_config, block, channels);
            TruePeakLimiterConfig config;
            config.ceiling_dbtp = -1.0f;
            config.oversample_factor = factor;
            config.apply_gain_at_input_rate = input_rate_gain;
            TruePeakLimiter limiter(config);
            limiter.prepare(kRateHz, block);

            // A periodic signal under the old ceiling but over the new one.
            const auto next = [&](int& n) {
              return 0.8f *
                     std::sin(static_cast<float>(sonare::constants::kTwoPiD * 997.0 * n / kRateHz));
            };
            int n = 0;
            std::vector<std::vector<float>> buf(static_cast<size_t>(channels),
                                                std::vector<float>(static_cast<size_t>(block)));
            std::vector<float*> ptr(static_cast<size_t>(channels));
            const auto run_block = [&] {
              for (int i = 0; i < block; ++i, ++n) {
                for (auto& ch : buf) ch[static_cast<size_t>(i)] = next(n);
              }
              for (int c = 0; c < channels; ++c) ptr[static_cast<size_t>(c)] = buf[c].data();
              limiter.process(ptr.data(), channels, block);
            };
            for (int b = 0; b < 40; ++b) run_block();

            if (via_config) {
              config.ceiling_dbtp = kNewCeilingDb;
              limiter.set_config(config);
            } else {
              REQUIRE(limiter.set_parameter(0, kNewCeilingDb));
            }
            float worst = 0.0f;
            for (int b = 0; b < 20; ++b) {
              run_block();
              for (const auto& ch : buf) {
                for (const float s : ch) worst = std::max(worst, std::abs(s));
              }
            }
            REQUIRE(worst <= new_ceiling * 1.00001f);
          }
        }
      }
    }
  }
}

TEST_CASE("Loudness operations whose request is a target refuse audio with no measurable loudness",
          "[maximizer][loudness]") {
  constexpr int kRate = 48000;
  const std::vector<float> silence(static_cast<std::size_t>(kRate) * 2, 0.0f);
  std::vector<float> below_gate(silence.size());
  for (std::size_t i = 0; i < below_gate.size(); ++i) {
    below_gate[i] = 1.0e-4f * std::sin(constants::kTwoPi * 997.0f * static_cast<float>(i) / kRate);
  }
  const std::vector<float>& below_gate_input = below_gate;
  const auto refused = [](auto&& call) {
    try {
      call();
    } catch (const SonareException& error) {
      CHECK(error.code() == ErrorCode::InvalidParameter);
      CHECK(std::string(error.what()) == "audio has no measurable loudness");
      return true;
    }
    return false;
  };
  for (const std::vector<float>* input : {&silence, &below_gate_input}) {
    INFO((input == &silence ? "silence" : "below the absolute gate"));
    const Audio audio = Audio::from_buffer(input->data(), input->size(), kRate);
    CHECK(refused([&] { (void)loudness_optimize(audio); }));
    CHECK(refused([&] {
      (void)mastering::api::apply_named_processor("maximizer.loudnessOptimize", input->data(),
                                                  input->size(), kRate, {});
    }));
    CHECK(refused([&] {
      (void)mastering::api::apply_named_processor_stereo(
          "maximizer.loudnessOptimize", input->data(), input->data(), input->size(), kRate, {});
    }));
  }
  // Control: a measurable signal of the same shape is normalized.
  std::vector<float> tone(below_gate);
  for (float& sample : tone) sample *= 1000.0f;
  const auto result = loudness_optimize(Audio::from_buffer(tone.data(), tone.size(), kRate));
  CHECK(std::isfinite(result.applied_gain_db));
}
