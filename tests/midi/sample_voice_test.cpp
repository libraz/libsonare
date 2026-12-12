/// @file sample_voice_test.cpp
/// @brief Host-PCM sample engine (midi/synth/sample_bank, sample_voice,
///        sample_reader): bank validation and the loop invariant it enforces,
///        root-key and source-rate tuning, loop modes, zone selection, and the
///        NativeSynth path that puts a host sample behind the voice's own
///        filter and envelopes.

#include "midi/synth/sample_voice.h"

#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

#include "midi/midi_event.h"
#include "midi/synth/native_synth.h"
#include "midi/synth/sample_bank.h"
#include "midi/ump.h"
#include "support/alloc_guard.h"
#include "support/midi_render.h"
#include "util/constants.h"

namespace {

using sonare::midi::MidiEvent;
using sonare::midi::synth::NativeSynth;
using sonare::midi::synth::NativeSynthConfig;
using sonare::midi::synth::SampleBank;
using sonare::midi::synth::SampleDesc;
using sonare::midi::synth::SamplePatchParams;
using sonare::midi::synth::SampleVoiceCore;
using sonare::midi::synth::SampleZone;
using sonare::midi::synth::SampleZoneDesc;
using sonare::midi::synth::SynthEngineMode;

constexpr double kOutRate = 48000.0;

using sonare::test::event;

/// A sine at @p hz, long enough to measure.
std::vector<float> sine(double hz, double rate, size_t n) {
  std::vector<float> out(n);
  for (size_t i = 0; i < n; ++i) {
    out[i] = static_cast<float>(
        std::sin(sonare::constants::kTwoPiD * hz * static_cast<double>(i) / rate));
  }
  return out;
}

/// Frequency from positive-going zero crossings.
double estimate_frequency(const std::vector<float>& buf, double rate) {
  std::vector<double> crossings;
  for (size_t i = 1; i < buf.size(); ++i) {
    if (buf[i - 1] < 0.0f && buf[i] >= 0.0f) {
      const double denom = static_cast<double>(buf[i]) - static_cast<double>(buf[i - 1]);
      const double frac = denom != 0.0 ? -static_cast<double>(buf[i - 1]) / denom : 0.0;
      crossings.push_back(static_cast<double>(i - 1) + frac);
    }
  }
  if (crossings.size() < 2) return 0.0;
  return rate * static_cast<double>(crossings.size() - 1) / (crossings.back() - crossings.front());
}

/// Renders @p n samples of a started core at unmodulated pitch.
std::vector<float> pull(SampleVoiceCore& core, size_t n, bool key_down = true) {
  std::vector<float> out(n);
  for (size_t i = 0; i < n; ++i) out[i] = core.render(1.0f, key_down);
  return out;
}

SampleBank one_shot_bank(size_t n_frames, uint8_t root_key = 60) {
  SampleBank bank;
  const std::vector<float> data(n_frames, 0.5f);
  SampleDesc desc;
  desc.root_key = root_key;
  uint32_t index = 0;
  REQUIRE(bank.add_sample(data.data(), data.size(), desc, &index));
  SampleZoneDesc zone;
  zone.sample_index = index;
  REQUIRE(bank.add_zone(0, zone));
  return bank;
}

}  // namespace

TEST_CASE("Native sample loop tail follows the one-shot release contract",
          "[midi][synth][sample][tail-physical]") {
  SampleBank bank;
  const auto data = sine(600.0, kOutRate, 80);
  SampleDesc desc;
  desc.loop_mode = 1;
  desc.loop_end = static_cast<uint32_t>(data.size());
  uint32_t index = 0;
  REQUIRE(bank.add_sample(data.data(), data.size(), desc, &index));
  SampleZoneDesc zone;
  zone.sample_index = index;
  REQUIRE(bank.add_zone(0, zone));

  const auto check = [&bank](bool one_shot) {
    NativeSynthConfig cfg;
    cfg.patch.mode = SynthEngineMode::kSample;
    cfg.patch.one_shot = one_shot;
    cfg.patch.amp_env = {0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f};
    NativeSynth synth(cfg);
    synth.set_sample_bank(&bank);
    synth.prepare(kOutRate, 256);
    synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 60, 127)));
    sonare::test::render_left(synth, 512);
    synth.on_event(0, event(sonare::midi::make_midi1_note_off(0, 0, 60, 0)));
    // Fixed-size rendering witnesses the sustained loop without attempting to
    // render a potentially unbounded advertised tail.
    const auto after_release = sonare::test::render_left(synth, 8192);
    float peak = 0.0f;
    for (float sample : after_release) peak = std::max(peak, std::fabs(sample));
    if (one_shot) {
      REQUIRE(peak > 1.0e-3f);
      REQUIRE(synth.active_voice_count() == 1);
      CHECK(synth.tail_samples() == std::numeric_limits<int>::max());
    } else {
      CHECK(synth.active_voice_count() == 0);
      CHECK(synth.tail_samples() < std::numeric_limits<int>::max());
    }
  };
  SECTION("one-shot ignores note-off and keeps looping") { check(true); }
  SECTION("ordinary voices release despite continuous sample looping") { check(false); }
}

TEST_CASE("an unlooped one-shot sample is bounded by the sample it plays",
          "[midi][synth][sample][tail-physical]") {
  constexpr size_t kFrames = 4800;
  const SampleBank bank = one_shot_bank(kFrames);
  NativeSynthConfig cfg;
  cfg.patch.mode = SynthEngineMode::kSample;
  cfg.patch.one_shot = true;
  cfg.patch.amp_env = {0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f};

  NativeSynth synth(cfg);
  synth.prepare(kOutRate, 256);
  // The bank arrives after prepare(), as a host binding may hand it over.
  synth.set_sample_bank(&bank);
  const int64_t tail = synth.tail_samples();
  CHECK(tail < std::numeric_limits<int>::max());
  CHECK(tail >= static_cast<int64_t>(kFrames));

  synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 60, 127)));
  sonare::test::render_left(synth, 256);
  synth.on_event(0, event(sonare::midi::make_midi1_note_off(0, 0, 60, 0)));
  int64_t rendered = 256;
  while (synth.active_voice_count() > 0 && rendered <= tail) {
    sonare::test::render_left(synth, 256);
    rendered += 256;
  }
  CHECK(synth.active_voice_count() == 0);
}

TEST_CASE("SampleBank rejects data and zones it cannot play", "[midi][sample]") {
  SampleBank bank;
  const std::vector<float> data(16, 0.25f);
  SampleDesc desc;

  CHECK_FALSE(bank.add_sample(nullptr, 16, desc, nullptr));
  CHECK_FALSE(bank.add_sample(data.data(), 0, desc, nullptr));
  CHECK(bank.sample_count() == 0);

  uint32_t index = 99;
  REQUIRE(bank.add_sample(data.data(), data.size(), desc, &index));
  CHECK(index == 0);

  SampleZoneDesc zone;
  zone.sample_index = 1;  // not in the bank
  CHECK_FALSE(bank.add_zone(0, zone));

  zone.sample_index = 0;
  zone.key_lo = 60;
  zone.key_hi = 59;  // empty range
  CHECK_FALSE(bank.add_zone(0, zone));

  zone.key_hi = 127;
  zone.key_lo = 0;
  CHECK(bank.add_zone(0, zone));
  CHECK(bank.set_count() == 1);
}

TEST_CASE("SampleBank rejects non-finite zone values before changing state", "[midi][sample]") {
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  const float max = std::numeric_limits<float>::max();

  SampleBank bank;
  const std::vector<float> data(16, 0.25f);
  uint32_t sample_index = 0;
  REQUIRE(bank.add_sample(data.data(), data.size(), SampleDesc{}, &sample_index));
  SampleDesc max_tune_sample;
  max_tune_sample.fine_tune_cents = max;
  uint32_t overflow_sample_index = 0;
  REQUIRE(bank.add_sample(data.data(), data.size(), max_tune_sample, &overflow_sample_index));

  struct InvalidField {
    float SampleZoneDesc::*field;
    float value;
  };
  const std::array<InvalidField, 9> invalid_fields = {{
      {&SampleZoneDesc::tune_cents, nan},
      {&SampleZoneDesc::tune_cents, inf},
      {&SampleZoneDesc::tune_cents, -inf},
      {&SampleZoneDesc::gain, nan},
      {&SampleZoneDesc::gain, inf},
      {&SampleZoneDesc::gain, -inf},
      {&SampleZoneDesc::pan_units, nan},
      {&SampleZoneDesc::pan_units, inf},
      {&SampleZoneDesc::pan_units, -inf},
  }};

  constexpr uint32_t kAbsentSet = 7;
  for (const InvalidField& invalid : invalid_fields) {
    SampleZoneDesc zone;
    zone.sample_index = sample_index;
    zone.*(invalid.field) = invalid.value;
    CHECK_FALSE(bank.add_zone(kAbsentSet, zone));
    CHECK(bank.set_count() == 0);
    CHECK(bank.zone_count(kAbsentSet) == 0);
  }

  SampleZoneDesc overflow;
  overflow.sample_index = overflow_sample_index;
  overflow.tune_cents = max;
  CHECK_FALSE(bank.add_zone(kAbsentSet, overflow));
  CHECK(bank.set_count() == 0);
  CHECK(bank.zone_count(kAbsentSet) == 0);

  SampleZoneDesc negative;
  negative.sample_index = sample_index;
  negative.tune_cents = -25.0f;
  negative.gain = -0.5f;
  negative.pan_units = -125.0f;
  REQUIRE(bank.add_zone(0, negative));
  REQUIRE(bank.set_count() == 1);
  REQUIRE(bank.zone_count(0) == 1);
  const SampleZone& stored = bank.zone_at(0, 0);
  CHECK(stored.tune_cents == negative.tune_cents);
  CHECK(stored.gain == negative.gain);
  CHECK(stored.pan_units == negative.pan_units);

  SampleZoneDesc existing_set_bad = negative;
  existing_set_bad.gain = nan;
  CHECK_FALSE(bank.add_zone(0, existing_set_bad));
  CHECK(bank.set_count() == 1);
  CHECK(bank.zone_count(0) == 1);
}

TEST_CASE("SampleBank drops a loop mode whose loop is empty", "[midi][sample]") {
  // SampleReader reads both taps unchecked, so a loop that survives the clamp
  // as an empty span must come back as "no loop" rather than as a wrap over
  // zero samples.
  SampleBank bank;
  const std::vector<float> data(8, 1.0f);
  SampleDesc desc;
  desc.loop_mode = 1;
  desc.loop_start = 4;
  desc.loop_end = 4;
  uint32_t index = 0;
  REQUIRE(bank.add_sample(data.data(), data.size(), desc, &index));
  SampleZoneDesc zone;
  zone.sample_index = index;
  REQUIRE(bank.add_zone(0, zone));

  const auto* resolved = bank.find(0, 60, sonare::midi::Velocity16::from7(100));
  REQUIRE(resolved != nullptr);
  CHECK(resolved->region.loop_mode == 0);
}

TEST_CASE("SampleBank clamps a loop past the end of its sample", "[midi][sample]") {
  SampleBank bank;
  const std::vector<float> data(8, 1.0f);
  SampleDesc desc;
  desc.loop_mode = 1;
  desc.loop_start = 2;
  desc.loop_end = 400;
  uint32_t index = 0;
  REQUIRE(bank.add_sample(data.data(), data.size(), desc, &index));
  SampleZoneDesc zone;
  zone.sample_index = index;
  REQUIRE(bank.add_zone(0, zone));

  const auto* resolved = bank.find(0, 60, sonare::midi::Velocity16::from7(100));
  REQUIRE(resolved != nullptr);
  CHECK(resolved->region.loop_end == resolved->region.end);
  CHECK(resolved->region.loop_mode == 1);
}

TEST_CASE("SampleBank selects a zone by key and velocity", "[midi][sample]") {
  SampleBank bank;
  const std::vector<float> soft(8, 0.1f);
  const std::vector<float> loud(8, 0.9f);
  uint32_t soft_index = 0;
  uint32_t loud_index = 0;
  REQUIRE(bank.add_sample(soft.data(), soft.size(), SampleDesc{}, &soft_index));
  REQUIRE(bank.add_sample(loud.data(), loud.size(), SampleDesc{}, &loud_index));

  SampleZoneDesc soft_zone;
  soft_zone.sample_index = soft_index;
  soft_zone.vel_lo = 1;
  soft_zone.vel_hi = 63;
  REQUIRE(bank.add_zone(0, soft_zone));

  SampleZoneDesc loud_zone;
  loud_zone.sample_index = loud_index;
  loud_zone.vel_lo = 64;
  loud_zone.vel_hi = 127;
  loud_zone.key_lo = 60;
  loud_zone.key_hi = 72;
  REQUIRE(bank.add_zone(0, loud_zone));

  CHECK(bank.find(0, 64, sonare::midi::Velocity16::from7(30)) != nullptr);
  CHECK(bank.find(0, 64, sonare::midi::Velocity16::from7(100)) != nullptr);
  CHECK(bank.find(0, 64, sonare::midi::Velocity16::from7(30)) !=
        bank.find(0, 64, sonare::midi::Velocity16::from7(100)));
  // Above the loud zone's key range the soft zone still covers a soft note,
  // but a loud one falls through every rectangle and gets nothing.
  CHECK(bank.find(0, 90, sonare::midi::Velocity16::from7(30)) != nullptr);
  CHECK(bank.find(0, 90, sonare::midi::Velocity16::from7(100)) == nullptr);
  CHECK(bank.find(1, 64, sonare::midi::Velocity16::from7(100)) == nullptr);  // no such set
  CHECK(bank.find(-1, 64, sonare::midi::Velocity16::from7(100)) ==
        nullptr);  // the no-keymap sentinel
}

TEST_CASE("SampleVoiceCore is silent without a bank or a covering zone", "[midi][sample]") {
  SamplePatchParams params;
  SampleVoiceCore core;
  CHECK_FALSE(core.start(params, kOutRate, 60, sonare::midi::Velocity16::from7(100)));
  CHECK(core.finished());
  CHECK(core.render(1.0f, true) == 0.0f);

  SampleBank bank = one_shot_bank(16);
  core.attach(&bank);
  params.set_index = 7;  // no such set
  CHECK_FALSE(core.start(params, kOutRate, 60, sonare::midi::Velocity16::from7(100)));

  params.set_index = 0;
  CHECK(core.start(params, kOutRate, 60, sonare::midi::Velocity16::from7(100)));
  CHECK_FALSE(core.finished());
}

TEST_CASE("A one-shot region ends after its own length", "[midi][sample]") {
  SampleBank bank = one_shot_bank(32);
  SamplePatchParams params;
  SampleVoiceCore core;
  core.attach(&bank);
  REQUIRE(core.start(params, kOutRate, 60, sonare::midi::Velocity16::from7(100)));

  const std::vector<float> out = pull(core, 40);
  CHECK(core.finished());
  for (size_t i = 0; i < 32; ++i) CHECK(out[i] > 0.0f);
  for (size_t i = 32; i < out.size(); ++i) CHECK(out[i] == 0.0f);
}

TEST_CASE("Key tracking steps the region at the played note", "[midi][sample]") {
  // An octave up doubles the increment, so the same region runs out in half
  // the frames.
  SampleBank bank = one_shot_bank(64, 60);
  SamplePatchParams params;

  SampleVoiceCore at_root;
  at_root.attach(&bank);
  REQUIRE(at_root.start(params, kOutRate, 60, sonare::midi::Velocity16::from7(100)));
  pull(at_root, 33);
  CHECK_FALSE(at_root.finished());

  SampleVoiceCore octave_up;
  octave_up.attach(&bank);
  REQUIRE(octave_up.start(params, kOutRate, 72, sonare::midi::Velocity16::from7(100)));
  pull(octave_up, 33);
  CHECK(octave_up.finished());
}

TEST_CASE("Key tracking off plays every key at the recorded pitch", "[midi][sample]") {
  SampleBank bank = one_shot_bank(64, 60);
  SamplePatchParams params;
  params.key_track = false;

  SampleVoiceCore high;
  high.attach(&bank);
  REQUIRE(high.start(params, kOutRate, 96, sonare::midi::Velocity16::from7(100)));
  pull(high, 33);
  CHECK_FALSE(high.finished());
}

TEST_CASE("A sample carries its own rate into the increment", "[midi][sample]") {
  // A 24 kHz sample rendered at 48 kHz steps half a frame at a time, so it
  // sounds at the pitch it was recorded at rather than an octave up.
  SampleBank bank;
  const std::vector<float> data(64, 0.5f);
  SampleDesc desc;
  desc.source_rate = kOutRate / 2.0;
  uint32_t index = 0;
  REQUIRE(bank.add_sample(data.data(), data.size(), desc, &index));
  SampleZoneDesc zone;
  zone.sample_index = index;
  REQUIRE(bank.add_zone(0, zone));

  SampleVoiceCore core;
  core.attach(&bank);
  REQUIRE(core.start(SamplePatchParams{}, kOutRate, 60, sonare::midi::Velocity16::from7(100)));
  pull(core, 100);
  CHECK_FALSE(core.finished());
  pull(core, 40);
  CHECK(core.finished());
}

TEST_CASE("A continuous loop outlives its region", "[midi][sample]") {
  SampleBank bank;
  const std::vector<float> data = {0.0f, 1.0f, -1.0f, 0.5f, 0.25f, 0.75f, -0.5f, -0.25f};
  SampleDesc desc;
  desc.loop_mode = 1;
  desc.loop_start = 2;
  desc.loop_end = 6;
  uint32_t index = 0;
  REQUIRE(bank.add_sample(data.data(), data.size(), desc, &index));
  SampleZoneDesc zone;
  zone.sample_index = index;
  REQUIRE(bank.add_zone(0, zone));

  SampleVoiceCore core;
  core.attach(&bank);
  REQUIRE(core.start(SamplePatchParams{}, kOutRate, 60, sonare::midi::Velocity16::from7(100)));
  pull(core, 4096);
  CHECK_FALSE(core.finished());
}

TEST_CASE("A key-down loop runs out once the key lifts", "[midi][sample]") {
  SampleBank bank;
  const std::vector<float> data(32, 0.5f);
  SampleDesc desc;
  desc.loop_mode = 3;
  desc.loop_start = 8;
  desc.loop_end = 16;
  uint32_t index = 0;
  REQUIRE(bank.add_sample(data.data(), data.size(), desc, &index));
  SampleZoneDesc zone;
  zone.sample_index = index;
  REQUIRE(bank.add_zone(0, zone));

  SampleVoiceCore core;
  core.attach(&bank);
  REQUIRE(core.start(SamplePatchParams{}, kOutRate, 60, sonare::midi::Velocity16::from7(100)));
  pull(core, 256, /*key_down=*/true);
  CHECK_FALSE(core.finished());
  pull(core, 64, /*key_down=*/false);
  CHECK(core.finished());
}

TEST_CASE("A loop override replaces what the bank recorded", "[midi][sample]") {
  SampleBank bank;
  const std::vector<float> data(32, 0.5f);
  SampleDesc desc;
  desc.loop_mode = 1;
  desc.loop_start = 8;
  desc.loop_end = 16;
  uint32_t index = 0;
  REQUIRE(bank.add_sample(data.data(), data.size(), desc, &index));
  SampleZoneDesc zone;
  zone.sample_index = index;
  REQUIRE(bank.add_zone(0, zone));

  SamplePatchParams params;
  params.loop_override = 0;
  SampleVoiceCore core;
  core.attach(&bank);
  REQUIRE(core.start(params, kOutRate, 60, sonare::midi::Velocity16::from7(100)));
  pull(core, 64);
  CHECK(core.finished());
}

TEST_CASE("A start offset skips into the region", "[midi][sample]") {
  SampleBank bank = one_shot_bank(64);
  SamplePatchParams params;
  params.start_offset01 = 0.5f;
  SampleVoiceCore core;
  core.attach(&bank);
  REQUIRE(core.start(params, kOutRate, 60, sonare::midi::Velocity16::from7(100)));

  pull(core, 31);
  CHECK_FALSE(core.finished());
  pull(core, 4);
  CHECK(core.finished());
}

TEST_CASE("NativeSynth plays a host sample at the note it was asked for", "[midi][sample]") {
  // The whole point of the engine: PCM the host prepared, tuned by the keymap
  // and stepped by the voice's own pitch chain.
  const double kSampleHz = 440.0;
  const std::vector<float> data = sine(kSampleHz, kOutRate, 48000);

  SampleBank bank;
  SampleDesc desc;
  desc.root_key = 69;  // A4, the pitch the sample was recorded at
  desc.source_rate = kOutRate;
  desc.loop_mode = 1;
  desc.loop_start = 0;
  desc.loop_end = static_cast<uint32_t>(data.size());
  uint32_t index = 0;
  REQUIRE(bank.add_sample(data.data(), data.size(), desc, &index));
  SampleZoneDesc zone;
  zone.sample_index = index;
  REQUIRE(bank.add_zone(0, zone));

  NativeSynthConfig config;
  config.patch.mode = SynthEngineMode::kSample;
  config.patch.sample.set_index = 0;
  config.patch.amp_env.attack_ms = 1.0f;
  config.patch.amp_env.sustain = 1.0f;
  config.patch.gain = 1.0f;
  config.gain = 1.0f;

  auto render_note = [&](uint8_t note) {
    NativeSynth synth(config);
    synth.set_sample_bank(&bank);
    synth.prepare(kOutRate, 512);
    synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, note, 100)));
    std::vector<float> left(8192, 0.0f);
    std::vector<float> right(8192, 0.0f);
    float* chans[2] = {left.data(), right.data()};
    synth.process(chans, 2, 8192);
    return left;
  };

  const std::vector<float> a4 = render_note(69);
  const std::vector<float> a5 = render_note(81);

  // Skip the attack so the envelope's ramp does not bias the crossings.
  const std::vector<float> a4_body(a4.begin() + 1024, a4.end());
  const std::vector<float> a5_body(a5.begin() + 1024, a5.end());

  CHECK(estimate_frequency(a4_body, kOutRate) == Catch::Approx(kSampleHz).epsilon(0.02));
  CHECK(estimate_frequency(a5_body, kOutRate) == Catch::Approx(2.0 * kSampleHz).epsilon(0.02));
}

TEST_CASE("A keymap zone places its sample in the stereo field", "[midi][sample]") {
  const std::vector<float> data = sine(440.0, kOutRate, 4800);

  SampleBank bank;
  SampleDesc desc;
  desc.root_key = 69;
  desc.source_rate = kOutRate;
  desc.loop_mode = 1;
  desc.loop_start = 0;
  desc.loop_end = static_cast<uint32_t>(data.size());
  uint32_t index = 0;
  REQUIRE(bank.add_sample(data.data(), data.size(), desc, &index));
  SampleZoneDesc zone;
  zone.sample_index = index;
  zone.pan_units = -500.0f;  // hard left
  REQUIRE(bank.add_zone(0, zone));

  NativeSynthConfig config;
  config.patch.mode = SynthEngineMode::kSample;
  config.patch.sample.set_index = 0;
  config.patch.amp_env.attack_ms = 1.0f;
  config.patch.amp_env.sustain = 1.0f;
  config.gain = 1.0f;

  NativeSynth synth(config);
  synth.set_sample_bank(&bank);
  synth.prepare(kOutRate, 512);
  synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 69, 100)));
  std::vector<float> left(4096, 0.0f);
  std::vector<float> right(4096, 0.0f);
  float* chans[2] = {left.data(), right.data()};
  synth.process(chans, 2, 4096);

  float lp = 0.0f;
  float rp = 0.0f;
  for (size_t i = 1024; i < left.size(); ++i) {
    lp = std::max(lp, std::fabs(left[i]));
    rp = std::max(rp, std::fabs(right[i]));
  }
  CHECK(lp > 0.05f);
  CHECK(rp < lp * 0.25f);
}

TEST_CASE("The sample engine's audio path is allocation-free", "[midi][sample]") {
  // Zone lookup walks the bank's own vectors and start() copies what it needs,
  // so note-on and render must not reach the allocator on the audio thread.
  const std::vector<float> data = sine(440.0, kOutRate, 4800);

  SampleBank bank;
  SampleDesc desc;
  desc.root_key = 69;
  desc.source_rate = kOutRate;
  desc.loop_mode = 1;
  desc.loop_start = 0;
  desc.loop_end = static_cast<uint32_t>(data.size());
  uint32_t index = 0;
  REQUIRE(bank.add_sample(data.data(), data.size(), desc, &index));
  SampleZoneDesc zone;
  zone.sample_index = index;
  REQUIRE(bank.add_zone(0, zone));

  NativeSynthConfig config;
  config.patch.mode = SynthEngineMode::kSample;
  config.patch.sample.set_index = 0;
  NativeSynth synth(config);
  synth.set_sample_bank(&bank);
  synth.prepare(kOutRate, 256);

  std::vector<float> left(256, 0.0f);
  std::vector<float> right(256, 0.0f);
  float* chans[2] = {left.data(), right.data()};
  // Warm the pool before measuring: prepare() is the allocation site.
  synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 69, 100)));
  synth.process(chans, 2, 256);
  synth.on_event(0, event(sonare::midi::make_midi1_note_off(0, 0, 69, 0)));
  synth.process(chans, 2, 256);

  {
    sonare::test::AllocationGuard guard;
    synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 72, 100)));
    synth.process(chans, 2, 256);
    synth.on_event(0, event(sonare::midi::make_midi1_note_off(0, 0, 72, 0)));
    synth.process(chans, 2, 256);
    REQUIRE(guard.count() == 0);
  }
}

TEST_CASE("The voice filter colours a host sample", "[midi][sample]") {
  // The reason the engine lives inside the subtractive voice rather than
  // beside it: a host sample reaches the resonant multi-mode filter.
  const std::vector<float> data = sine(4000.0, kOutRate, 24000);

  SampleBank bank;
  SampleDesc desc;
  desc.root_key = 60;
  desc.source_rate = kOutRate;
  desc.loop_mode = 1;
  desc.loop_start = 0;
  desc.loop_end = static_cast<uint32_t>(data.size());
  uint32_t index = 0;
  REQUIRE(bank.add_sample(data.data(), data.size(), desc, &index));
  SampleZoneDesc zone;
  zone.sample_index = index;
  REQUIRE(bank.add_zone(0, zone));

  auto peak_at_cutoff = [&](float cutoff_hz) {
    NativeSynthConfig config;
    config.patch.mode = SynthEngineMode::kSample;
    config.patch.sample.set_index = 0;
    config.patch.cutoff_hz = cutoff_hz;
    config.patch.amp_env.attack_ms = 1.0f;
    config.patch.amp_env.sustain = 1.0f;
    config.patch.gain = 1.0f;
    config.gain = 1.0f;

    NativeSynth synth(config);
    synth.set_sample_bank(&bank);
    synth.prepare(kOutRate, 512);
    synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 60, 100)));
    std::vector<float> left(4096, 0.0f);
    std::vector<float> right(4096, 0.0f);
    float* chans[2] = {left.data(), right.data()};
    synth.process(chans, 2, 4096);
    float p = 0.0f;
    for (size_t i = 2048; i < left.size(); ++i) p = std::max(p, std::fabs(left[i]));
    return p;
  };

  const float open = peak_at_cutoff(20000.0f);
  const float closed = peak_at_cutoff(300.0f);
  CHECK(open > 0.05f);
  CHECK(closed < open * 0.5f);
}

namespace {

/// Two velocity zones over one key, each a DC level, so a rendered sample reads
/// the crossfade weight directly. Zone A (level +1) covers 1..80 and zone B
/// (level -1) covers 40..127, overlapping across 40..80.
SampleBank crossfade_bank(size_t a_frames = 1000, size_t b_frames = 1000) {
  SampleBank bank;
  SampleDesc desc;
  desc.root_key = 60;

  const std::vector<float> a(a_frames, 1.0f);
  uint32_t a_index = 0;
  REQUIRE(bank.add_sample(a.data(), a.size(), desc, &a_index));
  SampleZoneDesc za;
  za.sample_index = a_index;
  za.vel_lo = 1;
  za.vel_hi = 80;
  REQUIRE(bank.add_zone(0, za));

  const std::vector<float> b(b_frames, -1.0f);
  uint32_t b_index = 0;
  REQUIRE(bank.add_sample(b.data(), b.size(), desc, &b_index));
  SampleZoneDesc zb;
  zb.sample_index = b_index;
  zb.vel_lo = 40;
  zb.vel_hi = 127;
  REQUIRE(bank.add_zone(0, zb));
  return bank;
}

}  // namespace

TEST_CASE("A single covering zone resolves without a crossfade partner", "[midi][sample]") {
  const SampleBank bank = one_shot_bank(100);
  const auto mix = bank.find_mix(0, 60, sonare::midi::Velocity16::from7(100));
  REQUIRE(mix.low != nullptr);
  CHECK(mix.high == nullptr);
  CHECK(mix.high_weight == 0.0f);
  // A set that does not exist stays empty rather than resolving to anything.
  CHECK(bank.find_mix(1, 60, sonare::midi::Velocity16::from7(100)).low == nullptr);
  CHECK(bank.find_mix(-1, 60, sonare::midi::Velocity16::from7(100)).low == nullptr);
}

TEST_CASE("Overlapping velocity zones resolve to a weighted pair", "[midi][sample]") {
  const SampleBank bank = crossfade_bank();

  // Below the overlap only the lower zone covers the note.
  const auto under = bank.find_mix(0, 60, sonare::midi::Velocity16::from7(20));
  REQUIRE(under.low != nullptr);
  CHECK(under.high == nullptr);

  // Across the overlap the upper zone fades in linearly.
  const auto at_floor = bank.find_mix(0, 60, sonare::midi::Velocity16::from7(40));
  REQUIRE(at_floor.high != nullptr);
  CHECK(at_floor.high_weight == Catch::Approx(0.0f));
  CHECK(bank.find_mix(0, 60, sonare::midi::Velocity16::from7(60)).high_weight ==
        Catch::Approx(0.5f));
  CHECK(bank.find_mix(0, 60, sonare::midi::Velocity16::from7(80)).high_weight ==
        Catch::Approx(1.0f));

  // Above the overlap only the upper zone covers the note.
  const auto over = bank.find_mix(0, 60, sonare::midi::Velocity16::from7(120));
  REQUIRE(over.low != nullptr);
  CHECK(over.high == nullptr);
}

TEST_CASE("Zones with equal or nested velocity ranges crossfade like staggered layers",
          "[midi][sample]") {
  SampleBank bank;
  const std::vector<float> over(8, 1.0f);
  const std::vector<float> fallback(8, -1.0f);
  uint32_t over_index = 0;
  uint32_t fallback_index = 0;
  REQUIRE(bank.add_sample(over.data(), over.size(), SampleDesc{}, &over_index));
  REQUIRE(bank.add_sample(fallback.data(), fallback.size(), SampleDesc{}, &fallback_index));

  SampleZoneDesc override_zone;
  override_zone.sample_index = over_index;
  override_zone.key_lo = 60;
  override_zone.key_hi = 60;
  REQUIRE(bank.add_zone(0, override_zone));
  SampleZoneDesc fallback_zone;
  fallback_zone.sample_index = fallback_index;
  REQUIRE(bank.add_zone(0, fallback_zone));

  for (const int velocity : {1, 40, 100, 127}) {
    const auto mix = bank.find_mix(0, 60, sonare::midi::Velocity16::from7(velocity));
    REQUIRE(mix.low != nullptr);
    REQUIRE(mix.high != nullptr);
    CHECK(mix.low == bank.find(0, 60, sonare::midi::Velocity16::from7(velocity)));
    CHECK(mix.high_weight == Catch::Approx(static_cast<float>(velocity - 1) / 126.0f));
  }
  // Off the override's key only the fallback covers the note.
  CHECK(bank.find_mix(0, 61, sonare::midi::Velocity16::from7(100)).high == nullptr);
}

TEST_CASE("A velocity crossfade blends both zones into one voice", "[midi][sample]") {
  const SampleBank bank = crossfade_bank();
  SamplePatchParams p;

  auto level_at = [&](uint8_t velocity) {
    SampleVoiceCore core;
    core.attach(&bank);
    REQUIRE(core.start(p, kOutRate, 60, sonare::midi::Velocity16::from7(velocity)));
    return pull(core, 8).back();
  };

  // +1 and -1 cancel exactly at the midpoint, which no hard switch can produce.
  CHECK(level_at(40) == Catch::Approx(1.0f));
  CHECK(level_at(50) == Catch::Approx(0.5f));
  CHECK(level_at(60) == Catch::Approx(0.0f).margin(1.0e-6));
  CHECK(level_at(70) == Catch::Approx(-0.5f));
  CHECK(level_at(80) == Catch::Approx(-1.0f));
}

TEST_CASE("An end of the crossfade travel plays one layer, not two", "[midi][sample]") {
  const SampleBank bank = crossfade_bank();
  SamplePatchParams p;

  auto layers_at = [&](uint8_t velocity) {
    SampleVoiceCore core;
    core.attach(&bank);
    REQUIRE(core.start(p, kOutRate, 60, sonare::midi::Velocity16::from7(velocity)));
    return core.layer_count();
  };
  // A layer at a weight of zero would still step its region and end the voice
  // when it ran out, so the ends of the travel take one layer.
  CHECK(layers_at(40) == 1);
  CHECK(layers_at(60) == 2);
  CHECK(layers_at(80) == 1);
  CHECK(layers_at(20) == 1);
}

TEST_CASE("A crossfade lives until its longer region ends", "[midi][sample]") {
  // 100 frames against 400: cutting the voice at the shorter one would drop
  // three quarters of the layer still sounding.
  const SampleBank bank = crossfade_bank(100, 400);
  SamplePatchParams p;
  SampleVoiceCore core;
  core.attach(&bank);
  REQUIRE(core.start(p, kOutRate, 60, sonare::midi::Velocity16::from7(60)));
  REQUIRE(core.layer_count() == 2);

  const std::vector<float> early = pull(core, 200);
  CHECK_FALSE(core.finished());
  // Past the short layer only the long one is left, at its own half weight.
  CHECK(early.back() == Catch::Approx(-0.5f));

  pull(core, 300);
  CHECK(core.finished());
}

TEST_CASE("a sampled kit piece takes part in its mute group", "[midi][sample]") {
  // A drum machine voices its hi-hats from PCM and its kick from a model, and
  // the open hat still has to be cut by the closed one. The choke compared the
  // engine as well as the group, which no sampled piece could ever satisfy.
  const std::vector<float> data = sine(440.0, kOutRate, 4800);
  SampleBank bank;
  SampleDesc desc;
  desc.root_key = 60;
  desc.source_rate = kOutRate;
  desc.loop_mode = 1;  // sustains, so a voice that was not choked never ends
  desc.loop_start = 0;
  desc.loop_end = static_cast<uint32_t>(data.size());
  uint32_t index = 0;
  REQUIRE(bank.add_sample(data.data(), data.size(), desc, &index));
  SampleZoneDesc zone;
  zone.sample_index = index;
  REQUIRE(bank.add_zone(0, zone));

  NativeSynthConfig config;
  config.patch.mode = SynthEngineMode::kSample;
  config.patch.sample.set_index = 0;
  config.patch.amp_env.attack_ms = 0.5f;
  config.patch.amp_env.sustain = 1.0f;
  config.patch.amp_env.release_ms = 2.0f;
  config.patch.percussion.exclusive_class = 1;

  NativeSynth synth(config);
  synth.set_sample_bank(&bank);
  synth.prepare(kOutRate, 512);

  std::vector<float> left(512, 0.0f);
  std::vector<float> right(512, 0.0f);
  float* chans[2] = {left.data(), right.data()};

  synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 60, 100)));
  synth.process(chans, 2, 512);
  REQUIRE(synth.active_voice_count() == 1);

  synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 62, 100)));
  synth.process(chans, 2, 512);  // past the 2 ms release the choke starts
  CHECK(synth.active_voice_count() == 1);
}

TEST_CASE("a sampled voice outside any mute group is left alone", "[midi][sample]") {
  // exclusive_class 0 means "no group", and dropping the engine comparison must
  // not turn that into "every voice on the channel".
  SampleBank bank = one_shot_bank(48000);
  NativeSynthConfig config;
  config.patch.mode = SynthEngineMode::kSample;
  config.patch.sample.set_index = 0;
  config.patch.amp_env.attack_ms = 0.5f;
  config.patch.amp_env.sustain = 1.0f;

  NativeSynth synth(config);
  synth.set_sample_bank(&bank);
  synth.prepare(kOutRate, 512);

  std::vector<float> left(512, 0.0f);
  std::vector<float> right(512, 0.0f);
  float* chans[2] = {left.data(), right.data()};

  synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 60, 100)));
  synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 62, 100)));
  synth.process(chans, 2, 512);
  CHECK(synth.active_voice_count() == 2);
}
