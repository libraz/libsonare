/// @file modal_voice_test.cpp
/// @brief Modal / additive / percussion NativeSynth modes (midi/synth/
///        modal_voice, additive_voice, percussion_voice): physical
///        partial-ratio checks (glockenspiel vs marimba bars, drawbar
///        pitches, membrane Rayleigh modes), mallet velocity -> brightness,
///        organ key click, the descending drum pitch and one-shot drum
///        determinism through the GM fallback kit.

#include "midi/synth/modal_voice.h"

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <complex>
#include <vector>

#include "core/fft.h"
#include "midi/midi_event.h"
#include "midi/synth/gm_fallback_map.h"
#include "midi/synth/native_synth.h"
#include "midi/synth/pitch.h"
#include "midi/synth/sf2_player.h"
#include "midi/ump.h"
#include "support/audio_fixtures.h"
#include "support/midi_render.h"

namespace {

using sonare::midi::MidiEvent;
using sonare::midi::synth::contact_spectrum;
using sonare::midi::synth::contact_spectrum_gaussian;
using sonare::midi::synth::ContactShape;
using sonare::midi::synth::gm_fallback_drum_patch;
using sonare::midi::synth::gm_fallback_patch;
using sonare::midi::synth::LfoShape;
using sonare::midi::synth::ModalPatchParams;
using sonare::midi::synth::ModalVoiceCore;
using sonare::midi::synth::ModDestination;
using sonare::midi::synth::ModSource;
using sonare::midi::synth::NativeSynth;
using sonare::midi::synth::NativeSynthConfig;
using sonare::midi::synth::NativeSynthPatch;
using sonare::midi::synth::Sf2Player;
using sonare::midi::synth::Sf2PlayerConfig;
using sonare::midi::synth::SynthEngineMode;

using sonare::test::event;
using sonare::test::kFft;
using sonare::test::kRate;
using sonare::test::render_left;

/// Sf2Player with no SoundFont: every note resolves through the GM fallback.
Sf2Player make_fallback_player() {
  Sf2PlayerConfig cfg;
  cfg.gain = 1.0f;
  Sf2Player player(cfg);
  player.prepare(kRate, 256);
  return player;
}

std::vector<float> render_patch(const NativeSynthPatch& patch, uint8_t note, uint8_t velocity,
                                int num_samples, uint8_t channel = 0) {
  NativeSynthConfig cfg;
  cfg.patch = patch;
  NativeSynth synth(cfg);
  synth.prepare(kRate, 256);
  synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, channel, note, velocity)));
  return render_left(synth, num_samples);
}

float rms(const std::vector<float>& buf, size_t from, size_t to) {
  double acc = 0.0;
  size_t n = 0;
  for (size_t i = from; i < to && i < buf.size(); ++i) {
    acc += static_cast<double>(buf[i]) * buf[i];
    ++n;
  }
  return n > 0 ? static_cast<float>(std::sqrt(acc / static_cast<double>(n))) : 0.0f;
}

using sonare::test::power_spectrum;

/// Refines the strongest bin near @p freq_hz (+-4 bins) to a parabolic peak
/// frequency; returns 0 when the local peak carries no energy.
double refine_peak_hz(const std::vector<double>& power, double freq_hz) {
  const int centre = static_cast<int>(std::lround(freq_hz / kRate * kFft));
  int best = -1;
  double best_power = 0.0;
  for (int b = centre - 4; b <= centre + 4; ++b) {
    if (b > 1 && b < static_cast<int>(power.size()) - 1 &&
        power[static_cast<size_t>(b)] > best_power) {
      best_power = power[static_cast<size_t>(b)];
      best = b;
    }
  }
  if (best < 0 || best_power <= 0.0) return 0.0;
  // Parabolic interpolation on log power.
  const double l = std::log(power[static_cast<size_t>(best - 1)] + 1.0e-30);
  const double c = std::log(power[static_cast<size_t>(best)] + 1.0e-30);
  const double r = std::log(power[static_cast<size_t>(best + 1)] + 1.0e-30);
  const double denom = l - 2.0 * c + r;
  const double delta = denom != 0.0 ? 0.5 * (l - r) / denom : 0.0;
  return (static_cast<double>(best) + delta) * kRate / kFft;
}

/// Total power within +-3 bins of @p freq_hz.
double band_power(const std::vector<double>& power, double freq_hz) {
  const int centre = static_cast<int>(std::lround(freq_hz / kRate * kFft));
  double acc = 0.0;
  for (int b = centre - 3; b <= centre + 3; ++b) {
    if (b > 0 && b < static_cast<int>(power.size())) acc += power[static_cast<size_t>(b)];
  }
  return acc;
}

/// Fraction of spectral power above @p freq_hz.
double high_band_fraction(const std::vector<float>& buf, size_t from, double freq_hz) {
  const std::vector<double> power = power_spectrum(buf, from);
  const int split = static_cast<int>(std::lround(freq_hz / kRate * kFft));
  double low = 0.0;
  double high = 0.0;
  for (int b = 1; b < static_cast<int>(power.size()); ++b) {
    (b >= split ? high : low) += power[static_cast<size_t>(b)];
  }
  const double total = low + high;
  return total > 0.0 ? high / total : 0.0;
}

ModalPatchParams single_modal_mode(float ratio) {
  ModalPatchParams params;
  params.num_modes = 1;
  params.modes[0].ratio = ratio;
  params.modes[0].gain = 1.0f;
  params.modes[0].decay_scale = 1.0f;
  params.decay_s = 4.0f;
  params.decay_stretch = 0.0f;
  params.strike_brightness = 1.0f;
  params.vel_to_brightness = 0.0f;
  params.release_damp_s = 0.15f;
  return params;
}

std::vector<float> render_modal_core_at_rate(const ModalPatchParams& params, double sample_rate,
                                             uint8_t note, float pitch_ratio, size_t num_samples,
                                             bool vibrato = false);

std::vector<float> render_modal_core(const ModalPatchParams& params, uint8_t note,
                                     float pitch_ratio, size_t num_samples) {
  return render_modal_core_at_rate(params, kRate, note, pitch_ratio, num_samples);
}

std::vector<float> render_modal_core_at_rate(const ModalPatchParams& params, double sample_rate,
                                             uint8_t note, float pitch_ratio, size_t num_samples,
                                             bool vibrato) {
  ModalVoiceCore core;
  core.start(params, sample_rate, note, sonare::midi::Velocity16::from_f7(127), 0x4d4f44414cULL);
  std::vector<float> out;
  out.reserve(num_samples);
  for (size_t i = 0; i < num_samples; ++i) {
    const float ratio =
        vibrato
            ? static_cast<float>(std::exp2(
                  50.0 * std::sin(2.0 * 3.14159265358979323846 * 8.0 * i / sample_rate) / 1200.0))
            : pitch_ratio;
    out.push_back(core.render(ratio));
  }
  return out;
}

double crossing_frequency(const std::vector<float>& samples, double sample_rate, size_t from,
                          size_t to) {
  size_t crossings = 0;
  double first = 0.0;
  double last = 0.0;
  for (size_t i = from + 1; i < to && i < samples.size(); ++i) {
    if (samples[i - 1] <= 0.0f && samples[i] > 0.0f) {
      const double y0 = samples[i - 1];
      const double y1 = samples[i];
      const double position =
          y1 != y0 ? static_cast<double>(i - 1) - y0 / (y1 - y0) : static_cast<double>(i - 1);
      if (crossings == 0) first = position;
      last = position;
      ++crossings;
    }
  }
  return crossings > 1 ? sample_rate * static_cast<double>(crossings - 1) / (last - first) : 0.0;
}

std::vector<float> render_modal_reference(double sample_rate, uint8_t note, float mode_ratio,
                                          float decay_s, size_t num_samples) {
  const double f0 = static_cast<double>(sonare::midi::synth::note_to_hz(note));
  const double omega = 2.0 * 3.14159265358979323846 * f0 * mode_ratio / sample_rate;
  const double radius =
      std::exp(-6.9077552789821370521 / (sample_rate * static_cast<double>(decay_s)));
  double phase = 0.0;
  double amplitude = 1.0;
  std::vector<float> out;
  out.reserve(num_samples);
  for (size_t i = 0; i < num_samples; ++i) {
    const float ratio = static_cast<float>(std::exp2(
        50.0 * std::sin(2.0 * 3.14159265358979323846 * 8.0 * static_cast<double>(i) / sample_rate) /
        1200.0));
    const double w = omega * ratio;
    if (i == 0) {
      phase = w;
    } else {
      amplitude *= radius;
      phase += w;
    }
    out.push_back(static_cast<float>(amplitude * std::sin(phase)));
  }
  return out;
}

float peak_abs(const std::vector<float>& buf) {
  float peak = 0.0f;
  for (const float sample : buf) peak = std::max(peak, std::fabs(sample));
  return peak;
}

}  // namespace

TEST_CASE("low modal notes keep their pitch across render sample rates",
          "[midi][synth][modal][boundary]") {
  ModalPatchParams params = single_modal_mode(1.0f);
  params.decay_s = 2.0f;
  for (const uint8_t note : {0, 24, 36}) {
    for (const double sample_rate : {48000.0, 96000.0, 192000.0, 384000.0}) {
      const size_t samples = static_cast<size_t>(sample_rate * 2.0);
      const std::vector<float> tone =
          render_modal_core_at_rate(params, sample_rate, note, 1.0f, samples);
      const double measured =
          crossing_frequency(tone, sample_rate, static_cast<size_t>(sample_rate * 0.1),
                             static_cast<size_t>(sample_rate * 1.9));
      const double expected =
          static_cast<double>(sonare::midi::synth::note_to_hz(static_cast<float>(note)));
      REQUIRE(measured > 0.0);
      INFO("note = " << static_cast<int>(note) << ", sample rate = " << sample_rate
                     << ", measured = " << measured);
      CHECK(std::abs(1200.0 * std::log2(measured / expected)) < 1.0);
      CHECK(std::all_of(tone.begin(), tone.end(),
                        [](float sample) { return std::isfinite(sample); }));
    }
  }
}

TEST_CASE("low modal vibrato follows a damped phase reference without pumping",
          "[midi][synth][modal][boundary]") {
  constexpr double sample_rate = 96000.0;
  constexpr size_t sample_count = 6 * 96000;
  ModalPatchParams params = single_modal_mode(0.25f);
  params.decay_s = 5.0f;
  const std::vector<float> actual =
      render_modal_core_at_rate(params, sample_rate, 24, 1.0f, sample_count, true);
  const std::vector<float> reference =
      render_modal_reference(sample_rate, 24, 0.25f, 5.0f, sample_count);
  const float actual_first = std::fabs(actual.front());
  const float reference_first = std::fabs(reference.front());
  REQUIRE(actual_first > 1.0e-5f);
  REQUIRE(reference_first > 1.0e-5f);
  const float actual_rms = rms(actual, 5 * 96000, 6 * 96000);
  const float reference_rms = rms(reference, 5 * 96000, 6 * 96000);
  REQUIRE(reference_rms > 1.0e-7f);
  INFO("actual late RMS = " << actual_rms << ", reference late RMS = " << reference_rms);
  const double normalized_ratio = (static_cast<double>(actual_rms) / actual_first) /
                                  (static_cast<double>(reference_rms) / reference_first);
  CHECK(std::abs(normalized_ratio - 1.0) < 1.0e-4);
  CHECK(std::all_of(actual.begin(), actual.end(),
                    [](float sample) { return std::isfinite(sample); }));
}

TEST_CASE("modal excitation stays normalized over ordinary live pitch ratios",
          "[midi][synth][modal]") {
  const ModalPatchParams params = single_modal_mode(1.0f);
  const std::array<float, 3> ratios = {0.5f, 1.0f, 2.0f};
  std::array<float, 3> peaks{};
  for (size_t i = 0; i < ratios.size(); ++i) {
    peaks[i] = peak_abs(render_modal_core(params, 60, ratios[i], 4096));
    INFO("pitch ratio = " << ratios[i] << ", peak = " << peaks[i]);
    REQUIRE(peaks[i] > 0.01f);
  }

  // A two-pole impulse is normalized by sin(w). Changing the live pitch must
  // therefore preserve the measured strike level over this ordinary range.
  const float reference = peaks[1];
  for (const float peak : peaks) {
    CHECK(peak > 0.75f * reference);
    CHECK(peak < 1.25f * reference);
  }
}

TEST_CASE("a nominally ultrasonic modal partial becomes audible after a downward bend",
          "[midi][synth][modal]") {
  // At note 100 the 8.933 partial starts above the 0.45-sample-rate admission
  // limit, while a downward bend of 0.5 brings it safely into the audible band.
  const std::vector<float> tone = render_modal_core(single_modal_mode(8.933f), 100, 0.5f, 4096);
  INFO("down-bent high partial peak = " << peak_abs(tone));
  REQUIRE(peak_abs(tone) > 0.01f);
}

TEST_CASE("a struck modal partial is silenced outside the audible band", "[midi][synth][modal]") {
  // The mode is valid at its nominal ratio (8.0 * note 100), then a live bend
  // moves it above 0.45 * sample_rate. It must be suppressed rather than
  // pinned to an unrelated frequency near Nyquist.
  ModalVoiceCore core;
  core.start(single_modal_mode(8.0f), kRate, 100, sonare::midi::Velocity16::from_f7(127),
             0x4d4f44414cULL);
  float nominal_peak = 0.0f;
  for (int i = 0; i < 512; ++i) {
    nominal_peak = std::max(nominal_peak, std::fabs(core.render(1.0f)));
  }
  INFO("nominal in-band peak = " << nominal_peak);
  REQUIRE(nominal_peak > 0.01f);

  float out_of_band_peak = 0.0f;
  for (int i = 0; i < 512; ++i) {
    out_of_band_peak = std::max(out_of_band_peak, std::fabs(core.render(1.5f)));
  }
  INFO("out-of-band peak = " << out_of_band_peak);
  REQUIRE(out_of_band_peak < 1.0e-5f);

  // Returning to the old ratio must not retrigger the already struck mode.
  float returned_peak = 0.0f;
  for (int i = 0; i < 512; ++i) {
    returned_peak = std::max(returned_peak, std::fabs(core.render(1.0f)));
  }
  INFO("returned-ratio peak = " << returned_peak);
  REQUIRE(returned_peak < 1.0e-5f);
}

TEST_CASE("glockenspiel and marimba bars ring at their physical mode ratios",
          "[midi][synth][modal]") {
  const double f0 = 440.0;

  // Uniform bar: 1 : 2.756 : 5.404.
  const NativeSynthPatch& glock = gm_fallback_patch(0, 9);
  REQUIRE(glock.mode == SynthEngineMode::kModal);
  const std::vector<float> glock_tone = render_patch(glock, 69, 120, 16384);
  const std::vector<double> glock_power = power_spectrum(glock_tone, 1024);
  for (const double ratio : {1.0, 2.756, 5.404}) {
    const double peak = refine_peak_hz(glock_power, f0 * ratio);
    REQUIRE(peak > 0.0);
    REQUIRE(std::fabs(peak / (f0 * ratio) - 1.0) < 0.01);
  }

  // Deep-arch tuned bar: 1 : 4 : 10.
  const NativeSynthPatch& marimba = gm_fallback_patch(0, 12);
  REQUIRE(marimba.mode == SynthEngineMode::kModal);
  const std::vector<float> mar_tone = render_patch(marimba, 57, 120, 16384);
  const std::vector<double> mar_power = power_spectrum(mar_tone, 512);
  const double mar_f0 = 220.0;
  for (const double ratio : {1.0, 4.0, 10.0}) {
    const double peak = refine_peak_hz(mar_power, mar_f0 * ratio);
    REQUIRE(peak > 0.0);
    REQUIRE(std::fabs(peak / (mar_f0 * ratio) - 1.0) < 0.01);
  }
  // The marimba bar must NOT carry the uniform-bar 2.756 partial.
  REQUIRE(band_power(mar_power, mar_f0 * 2.756) < 0.02 * band_power(mar_power, mar_f0));
}

TEST_CASE("mallet velocity controls strike brightness", "[midi][synth][modal]") {
  const NativeSynthPatch& vibes = gm_fallback_patch(0, 11);
  REQUIRE(vibes.mode == SynthEngineMode::kModal);
  const std::vector<float> hard = render_patch(vibes, 69, 127, 12000);
  const std::vector<float> soft = render_patch(vibes, 69, 25, 12000);
  // Upper-mode (>= 4*f0) energy share grows with velocity.
  const double hard_high = high_band_fraction(hard, 512, 440.0 * 3.0);
  const double soft_high = high_band_fraction(soft, 512, 440.0 * 3.0);
  REQUIRE(hard_high > 2.0 * soft_high);
}

TEST_CASE("a sloped modal mode falls against the key and a flat one holds its ratio",
          "[midi][synth][modal]") {
  // A short bar's untuned third mode: 8 f0 at A4, a quarter octave per octave below it.
  ModalPatchParams params = single_modal_mode(1.0f);
  params.num_modes = 2;
  params.modes[1] = {8.0f, 1.0f, 1.0f, -0.25f};
  for (const uint8_t note : {uint8_t{57}, uint8_t{81}}) {
    const double f0 = sonare::midi::synth::note_to_hz(note);
    const double octaves_above_a4 = (static_cast<double>(note) - 69.0) / 12.0;
    const double expected = 8.0 * std::exp2(-0.25 * octaves_above_a4);
    const std::vector<float> sloped = render_modal_core(params, note, 1.0f, 48000);
    const std::vector<double> power = power_spectrum(sloped, 2048);
    const double peak = refine_peak_hz(power, f0 * expected);
    INFO("note " << int(note) << " expected ratio " << expected);
    REQUIRE(std::abs(peak / f0 - expected) < 0.01 * expected);
    // The flat ratio sits at 8 f0 on both keys, and the sloped one has left it.
    params.modes[1].key_slope = 0.0f;
    const std::vector<float> flat = render_modal_core(params, note, 1.0f, 48000);
    const double flat_peak = refine_peak_hz(power_spectrum(flat, 2048), f0 * 8.0);
    REQUIRE(std::abs(flat_peak / f0 - 8.0) < 0.08);
    REQUIRE(band_power(power, f0 * 8.0) < 0.01 * band_power(power, f0 * expected));
    params.modes[1].key_slope = -0.25f;
  }
}

TEST_CASE("the Gaussian contact force has no null where the raised cosine does",
          "[midi][synth][modal]") {
  // Both pass unity at DC and half at x = 1; the raised cosine nulls at x = 2.
  REQUIRE(contact_spectrum(0.0f) == 1.0f);
  REQUIRE(contact_spectrum_gaussian(0.0f) == 1.0f);
  REQUIRE(contact_spectrum(1.0f) == 0.5f);
  REQUIRE(contact_spectrum_gaussian(1.0f) == 0.5f);
  REQUIRE(contact_spectrum(2.0f) < 1.0e-6f);
  REQUIRE(contact_spectrum_gaussian(2.0f) == 0.0625f);
  REQUIRE(contact_spectrum(2.0f, ContactShape::kRaisedCosine) == contact_spectrum(2.0f));
  REQUIRE(contact_spectrum(2.0f, ContactShape::kGaussian) == contact_spectrum_gaussian(2.0f));

  // A bar whose one mode sits exactly on that null: struck by the raised cosine
  // it stays silent, by the Gaussian it rings.
  ModalPatchParams params = single_modal_mode(1.0f);
  const double f0 = sonare::midi::synth::note_to_hz(uint8_t{69});
  params.mallet_ms = static_cast<float>(2000.0 / f0);
  params.mallet_vel_exp = 0.0f;
  const std::vector<float> nulled = render_modal_core(params, 69, 1.0f, 24000);
  params.mallet_shape = ContactShape::kGaussian;
  const std::vector<float> rings = render_modal_core(params, 69, 1.0f, 24000);
  const double nulled_power = band_power(power_spectrum(nulled, 1024), f0);
  const double ringing_power = band_power(power_spectrum(rings, 1024), f0);
  REQUIRE(ringing_power > 0.0);
  REQUIRE(nulled_power < 1.0e-6 * ringing_power);
}

TEST_CASE("the vane phase moves where the modal tremolo starts and a full turn is no move",
          "[midi][synth][modal]") {
  NativeSynthPatch patch{};
  patch.mode = SynthEngineMode::kModal;
  patch.modal = single_modal_mode(1.0f);
  patch.cutoff_hz = 20000.0f;
  patch.amp_env.attack_ms = 0.5f;
  patch.amp_env.decay_ms = 0.0f;
  patch.amp_env.sustain = 1.0f;
  patch.amp_env.release_ms = 350.0f;
  patch.lfo_shape = LfoShape::kSine;
  patch.lfo2_rate_hz = 4.0f;
  patch.mod_matrix.routes[0] = {ModSource::kLfo2, ModDestination::kAmpGain, 0.3f};
  const std::vector<float> from_zero = render_patch(patch, 69, 100, 24000);
  patch.modal.tremolo_phase_deg = 180.0f;
  const std::vector<float> from_half = render_patch(patch, 69, 100, 24000);
  // At a quarter of the 4 Hz cycle the sine from 0 is at its crest and the one
  // from a half turn at its trough: 1.3 against 0.7.
  const size_t quarter = static_cast<size_t>(0.25 * kRate / 4.0);
  const float crest = rms(from_zero, quarter - 200, quarter + 200);
  const float trough = rms(from_half, quarter - 200, quarter + 200);
  REQUIRE(crest > 0.0f);
  REQUIRE(std::abs(crest / trough - 1.3f / 0.7f) < 0.1f);
  // 360 degrees wraps onto the LFO's own start, sample for sample.
  patch.modal.tremolo_phase_deg = 360.0f;
  REQUIRE(render_patch(patch, 69, 100, 24000) == from_zero);
}

TEST_CASE("modal rendering is deterministic and damps at note-off", "[midi][synth][modal]") {
  const NativeSynthPatch& glock = gm_fallback_patch(0, 9);
  const std::vector<float> first = render_patch(glock, 76, 100, 8192);
  const std::vector<float> second = render_patch(glock, 76, 100, 8192);
  float peak = 0.0f;
  for (float s : first) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak > 0.005f);
  REQUIRE(first == second);

  // Held vs released at 0.25 s: the damp + release must kill the ring.
  NativeSynthConfig cfg;
  cfg.patch = glock;
  NativeSynth held_synth(cfg);
  held_synth.prepare(kRate, 256);
  held_synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 76, 100)));
  const std::vector<float> held = render_left(held_synth, 48000);

  NativeSynth damped_synth(cfg);
  damped_synth.prepare(kRate, 256);
  damped_synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 76, 100)));
  std::vector<float> head(12000, 0.0f);
  std::vector<float> head_r(12000, 0.0f);
  float* chans[2] = {head.data(), head_r.data()};
  damped_synth.process(chans, 2, 12000);
  damped_synth.on_event(0, event(sonare::midi::make_midi1_note_off(0, 0, 76, 0)));
  const std::vector<float> tail = render_left(damped_synth, 36000);

  const float held_late = rms(held, 38400, 48000);
  const float damped_late = rms(tail, 26400, 36000);  // same absolute window
  REQUIRE(held_late > 0.0f);
  REQUIRE(damped_late < 0.1f * held_late);
}

TEST_CASE("the drawbar organ stacks its registration partials with a key click",
          "[midi][synth][additive]") {
  const NativeSynthPatch& organ = gm_fallback_patch(0, 16);
  REQUIRE(organ.mode == SynthEngineMode::kAdditive);
  const double f0 = 220.0;
  const std::vector<float> tone = render_patch(organ, 57, 100, 24000);

  // Registration pitches present (16' = 0.5, 5-1/3' = 1.5, 8' = 1, 4' = 2,
  // 2-2/3' = 3); unpulled drawbars (1-3/5' = 5, 1' = 8) carry no energy.
  const std::vector<double> power = power_spectrum(tone, 8192);
  REQUIRE(band_power(power, f0 * 0.5) > 0.01 * band_power(power, f0));
  REQUIRE(band_power(power, f0 * 1.5) > 0.01 * band_power(power, f0));
  REQUIRE(band_power(power, f0 * 2.0) > 0.005 * band_power(power, f0));
  REQUIRE(band_power(power, f0 * 3.0) > 0.005 * band_power(power, f0));
  REQUIRE(band_power(power, f0 * 5.0) < 0.002 * band_power(power, f0));
  REQUIRE(band_power(power, f0 * 8.0) < 0.002 * band_power(power, f0));

  // Tonewheels sustain: no decay between 0.2 s and 0.45 s.
  REQUIRE(rms(tone, 9600, 12000) > 0.7f * rms(tone, 4800, 7200));

  // Key click: rendering the same patch with key_click = 0 leaves identical
  // partials (same seed), so the difference isolates the click — a clear
  // transient in the first 10 ms that has died out by 50 ms.
  NativeSynthPatch no_click = organ;
  no_click.additive.key_click = 0.0f;
  const std::vector<float> clean = render_patch(no_click, 57, 100, 24000);
  std::vector<float> click(tone.size());
  for (size_t i = 0; i < tone.size(); ++i) click[i] = tone[i] - clean[i];
  REQUIRE(rms(click, 0, 480) > 0.002f);
  REQUIRE(rms(click, 0, 480) > 10.0f * rms(click, 2400, 2880));
}

TEST_CASE("drawbar percussion is switched off by the harmonic, not by its level",
          "[midi][synth][additive]") {
  // The off value has to reproduce the render exactly, or every value fitted
  // with the percussion in place is measured against a moved baseline.
  const NativeSynthPatch& organ = gm_fallback_patch(0, 16);
  REQUIRE(organ.additive.percussion_harmonic == 0);
  NativeSynthPatch loud = organ;
  loud.additive.percussion_level = 1.0f;
  loud.additive.percussion_decay_ms = 4000.0f;

  const std::vector<float> base = render_patch(organ, 57, 100, 24000);
  const std::vector<float> unchanged = render_patch(loud, 57, 100, 24000);
  REQUIRE(base == unchanged);
}

TEST_CASE("drawbar percussion is a decaying tone at the harmonic it names",
          "[midi][synth][additive]") {
  const NativeSynthPatch& organ = gm_fallback_patch(0, 16);
  const double f0 = 220.0;  // note 57
  const std::vector<float> plain = render_patch(organ, 57, 100, 24000);

  // Same seed, same registration, so subtracting the plain render leaves the
  // percussion alone — the registration's own energy at the same harmonic
  // cancels with it.
  auto shot = [&](int harmonic) {
    NativeSynthPatch p = organ;
    p.additive.percussion_harmonic = harmonic;
    p.additive.percussion_decay_ms = 100.0f;
    const std::vector<float> tone = render_patch(p, 57, 100, 24000);
    std::vector<float> diff(tone.size());
    for (size_t i = 0; i < tone.size(); ++i) diff[i] = tone[i] - plain[i];
    return diff;
  };

  const std::vector<float> second = shot(2);
  const std::vector<float> third = shot(3);
  const std::vector<double> second_power = power_spectrum(second, 0);
  const std::vector<double> third_power = power_spectrum(third, 0);
  REQUIRE(band_power(second_power, f0 * 2.0) > 100.0 * band_power(second_power, f0 * 3.0));
  REQUIRE(band_power(third_power, f0 * 3.0) > 100.0 * band_power(third_power, f0 * 2.0));

  // Four time constants of 100 ms is 35 dB, and the tonewheels under it do not
  // decay at all — so a shot that did not decay would read as no shot.
  REQUIRE(rms(second, 0, 2400) > 0.01f);
  REQUIRE(rms(second, 19200, 21600) < 0.05f * rms(second, 0, 2400));
}

TEST_CASE("the drawbar organ barely moves with velocity, as a tonewheel does not",
          "[midi][synth][additive]") {
  // A key closes contacts on wheels that are already turning, so the instrument
  // has no velocity response to spend. Two reference registrations give it 4.0
  // and 4.4 dB anyway; the SoundFont curve on its own would give 16.9.
  const NativeSynthPatch& organ = gm_fallback_patch(0, 16);
  const int n = static_cast<int>(kRate) / 2;
  const size_t from = static_cast<size_t>(kRate) / 10;
  auto level_db = [&](uint8_t v) {
    return 20.0f * std::log10(rms(render_patch(organ, 57, v, n), from, static_cast<size_t>(n)));
  };
  const float span = level_db(127) - level_db(48);
  const float sampler_curve_db = 40.0f * std::log10(127.0f / 48.0f);
  REQUIRE(span < 0.4f * sampler_curve_db);
  REQUIRE(span > 3.4f);
  REQUIRE(span < 5.0f);
}

TEST_CASE("the shipped percussive organ's ping is spent inside a beat", "[midi][synth][additive]") {
  // Every other case here sets its own decay, so none of them sees the bank's.
  // Reading the field as a time to inaudibility rather than as a time constant
  // stretches the ping sevenfold, and at that length it is still within 6 dB of
  // its peak 200 ms in, where the reference's is 33 dB down.
  const NativeSynthPatch shipped = gm_fallback_patch(0, 17);
  NativeSynthPatch plain = shipped;
  plain.additive.percussion_harmonic = 0;
  const int n = static_cast<int>(kRate) / 2;
  const std::vector<float> with = render_patch(shipped, 57, 100, n);
  const std::vector<float> without = render_patch(plain, 57, 100, n);
  std::vector<float> shot(with.size());
  for (size_t i = 0; i < with.size(); ++i) shot[i] = with[i] - without[i];

  const size_t window = static_cast<size_t>(kRate) / 100;  // 10 ms
  const size_t late = static_cast<size_t>(kRate) / 5;      // 200 ms in
  const float first = rms(shot, 0, window);
  REQUIRE(first > 0.01f);
  REQUIRE(rms(shot, late, late + window) < 0.05f * first);
}

TEST_CASE("drawbar percussion sounds once per phrase and recharges when the keys are up",
          "[midi][synth][additive]") {
  NativeSynthConfig cfg;
  cfg.patch = gm_fallback_patch(0, 16);
  cfg.patch.additive.percussion_harmonic = 2;
  cfg.patch.additive.percussion_decay_ms = 150.0f;
  cfg.patch.additive.percussion_level = 0.8f;
  const int hold = static_cast<int>(kRate) / 2;  // the second key arrives 0.5 s in

  // Two notes half a second apart, the second either struck under the first or
  // after it. The percussion is the difference against the same phrase with the
  // percussion off, which shares every seed with it.
  auto phrase = [&](bool legato, bool percussion) {
    NativeSynthConfig c = cfg;
    if (!percussion) c.patch.additive.percussion_harmonic = 0;
    NativeSynth synth(c);
    synth.prepare(kRate, 256);
    synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 57, 100)));
    std::vector<float> out = render_left(synth, hold);
    if (!legato) synth.on_event(0, event(sonare::midi::make_midi1_note_off(0, 0, 57, 0)));
    synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 64, 100)));
    const std::vector<float> tail = render_left(synth, hold);
    out.insert(out.end(), tail.begin(), tail.end());
    return out;
  };
  auto shot = [&](bool legato) {
    const std::vector<float> with = phrase(legato, true);
    const std::vector<float> without = phrase(legato, false);
    std::vector<float> diff(with.size());
    for (size_t i = 0; i < with.size(); ++i) diff[i] = with[i] - without[i];
    return diff;
  };

  const size_t window = static_cast<size_t>(kRate) / 20;  // 50 ms after each key
  const std::vector<float> under = shot(true);
  const std::vector<float> after = shot(false);
  const float first = rms(under, 0, window);
  REQUIRE(first > 0.01f);
  REQUIRE(rms(after, 0, window) == first);  // the phrases share their first key

  // Held under the first key the charge is spent, so what is left at the second
  // key is only the first shot's tail — three time constants down. Released and
  // struck again it recharges, and the second key sounds like the first.
  const size_t second_key = static_cast<size_t>(hold);
  REQUIRE(rms(under, second_key, second_key + window) < 0.2f * first);
  REQUIRE(rms(after, second_key, second_key + window) > 0.8f * first);
}

TEST_CASE("the GM percussive organ carries its percussion through the fallback bank",
          "[midi][sf2][synth][additive]") {
  // The GM path runs through Sf2Player rather than NativeSynth, so the channel
  // bit exists on both hosts: wiring only NativeSynth leaves the percussion
  // silent for every MIDI file.
  const NativeSynthPatch& percussive = gm_fallback_patch(0, 17);
  REQUIRE(percussive.mode == SynthEngineMode::kAdditive);
  REQUIRE(percussive.additive.percussion_harmonic == 3);

  auto phrase = [](bool legato) {
    Sf2Player player = make_fallback_player();
    player.on_event(0, event(sonare::midi::make_midi1_program_change(0, 0, 17)));
    player.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 57, 100)));
    std::vector<float> out = render_left(player, static_cast<int>(kRate) / 2);
    if (!legato) player.on_event(0, event(sonare::midi::make_midi1_note_off(0, 0, 57, 0)));
    player.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 64, 100)));
    const std::vector<float> tail = render_left(player, static_cast<int>(kRate) / 2);
    out.insert(out.end(), tail.begin(), tail.end());
    return out;
  };

  // The percussion is the only thing that differs between the two phrases at
  // the second key: same patch, same registration, same note.
  const std::vector<float> under = phrase(true);
  const std::vector<float> after = phrase(false);
  const size_t second_key = static_cast<size_t>(kRate) / 2;
  const size_t window = static_cast<size_t>(kRate) / 20;
  const double at_second_key = band_power(power_spectrum(after, second_key), 3.0 * 329.6);
  const double under_first = band_power(power_spectrum(under, second_key), 3.0 * 329.6);
  REQUIRE(rms(after, second_key, second_key + window) > 0.0f);
  REQUIRE(at_second_key > 4.0 * under_first);
}

TEST_CASE("the GM kick pitch falls after the strike", "[midi][synth][percussion]") {
  const NativeSynthPatch& kick = gm_fallback_drum_patch(36);
  REQUIRE(kick.mode == SynthEngineMode::kPercussion);
  REQUIRE(kick.one_shot);
  const std::vector<float> hit = render_patch(kick, 36, 127, 16384, /*channel=*/9);
  float peak = 0.0f;
  for (float s : hit) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak > 0.05f);

  // Compare the strongest low partial early vs late: the tension-release
  // envelope must land the late pitch noticeably below the early pitch.
  auto window_peak_hz = [&](size_t from) {
    std::vector<float> window(hit.begin() + static_cast<long>(from),
                              hit.begin() + static_cast<long>(from) + 4096);
    window.resize(kFft, 0.0f);
    const std::vector<double> power = power_spectrum(window, 0);
    double best_power = 0.0;
    int best = 0;
    // Search below 200 Hz.
    const int limit = static_cast<int>(std::lround(200.0 / kRate * kFft));
    for (int b = 2; b < limit; ++b) {
      if (power[static_cast<size_t>(b)] > best_power) {
        best_power = power[static_cast<size_t>(b)];
        best = b;
      }
    }
    return static_cast<double>(best) * kRate / kFft;
  };
  const double early = window_peak_hz(0);
  const double late = window_peak_hz(6000);
  REQUIRE(early > 1.15 * late);
}

TEST_CASE("the GM snare layers shell modes under the wire band", "[midi][synth][percussion]") {
  const NativeSynthPatch& snare = gm_fallback_drum_patch(38);
  REQUIRE(snare.mode == SynthEngineMode::kPercussion);
  const std::vector<float> hit = render_patch(snare, 38, 127, 16384, /*channel=*/9);
  const std::vector<double> power = power_spectrum(hit, 0);
  // The batter head's pinned fundamental shows up against the noise floor (the
  // pitch drop has settled within the analysis window)...
  REQUIRE(band_power(power, 250.0) > 4.0 * band_power(power, 120.0));

  // ...and the wires are the piece's own high band, asserted by taking them
  // away rather than against a number.
  //
  // This half used to read `high_band_fraction(hit, 0, 1000.0) > 0.3`, which
  // could not fail for the reason it was written: it is satisfied by any bright
  // snare, and the wire gate was shut on every kit note that carried one — 30 of
  // 33 — while the assertion stayed green on the noise burst alone. The two
  // reference kits put that fraction at 0.13 and 0.44 on the same hit, so no
  // threshold on it states a property of a snare rather than of one recording.
  NativeSynthPatch unstrung = snare;
  unstrung.percussion.wire_buzz = 0.0f;
  const std::vector<float> dry = render_patch(unstrung, 38, 127, 16384, /*channel=*/9);
  REQUIRE(high_band_fraction(hit, 0, 1000.0) > 1.3 * high_band_fraction(dry, 0, 1000.0));
}

TEST_CASE("GM drum strikes are one-shot and deterministic", "[midi][synth][percussion]") {
  for (const uint8_t note : {36, 38, 42, 49}) {
    const NativeSynthPatch& patch = gm_fallback_drum_patch(note);
    REQUIRE(patch.mode == SynthEngineMode::kPercussion);
    REQUIRE(patch.one_shot);
    const std::vector<float> first = render_patch(patch, note, 110, 8192, /*channel=*/9);
    const std::vector<float> second = render_patch(patch, note, 110, 8192, /*channel=*/9);
    REQUIRE(first == second);

    // One-shot: an immediate note-off must not choke the strike.
    NativeSynthConfig cfg;
    cfg.patch = patch;
    NativeSynth synth(cfg);
    synth.prepare(kRate, 256);
    synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 9, note, 110)));
    synth.on_event(0, event(sonare::midi::make_midi1_note_off(0, 9, note, 0)));
    const std::vector<float> choked = render_left(synth, 8192);
    REQUIRE(rms(choked, 0, 4096) > 0.8f * rms(first, 0, 4096));
  }
}

TEST_CASE("GM timbales release short strokes and ring while held", "[midi][synth][percussion]") {
  constexpr int kShortGateSamples = kRate * 50 / 1000;
  constexpr int kHeldGateSamples = kRate * 450 / 1000;
  constexpr int kObservationSamples = kHeldGateSamples + kRate * 50 / 1000;
  constexpr size_t kAttackStart = static_cast<size_t>(kRate * 10 / 1000);
  constexpr size_t kAttackEnd = static_cast<size_t>(kRate * 40 / 1000);
  constexpr size_t kLateStart = static_cast<size_t>(kRate * 150 / 1000);
  constexpr size_t kLateEnd = static_cast<size_t>(kRate * 200 / 1000);

  for (const uint8_t note : {65, 66}) {
    const NativeSynthPatch& patch = gm_fallback_drum_patch(note);
    REQUIRE(patch.mode == SynthEngineMode::kPercussion);
    REQUIRE_FALSE(patch.one_shot);

    const auto render_released = [&](int gate_samples) {
      NativeSynthConfig cfg;
      cfg.patch = patch;
      NativeSynth synth(cfg);
      synth.prepare(kRate, 256);
      synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 9, note, 100)));

      std::vector<float> output = render_left(synth, gate_samples);
      synth.on_event(0, event(sonare::midi::make_midi1_note_off(0, 9, note, 0)));
      std::vector<float> tail = render_left(synth, kObservationSamples - gate_samples);
      output.insert(output.end(), tail.begin(), tail.end());
      return output;
    };

    const std::vector<float> short_hit = render_released(kShortGateSamples);
    const std::vector<float> held_hit = render_released(kHeldGateSamples);
    const float short_attack = rms(short_hit, kAttackStart, kAttackEnd);
    const float held_attack = rms(held_hit, kAttackStart, kAttackEnd);
    REQUIRE(short_attack > 0.0f);
    REQUIRE(held_attack > 0.0f);
    REQUIRE(short_attack > 0.8f * held_attack);
    REQUIRE(short_attack < 1.2f * held_attack);

    const float short_late = rms(short_hit, kLateStart, kLateEnd);
    const float held_late = rms(held_hit, kLateStart, kLateEnd);
    INFO("GM timbale note " << static_cast<int>(note) << ": short late RMS " << short_late
                            << ", held late RMS " << held_late);
    REQUIRE(held_late > 0.0f);
    REQUIRE(short_late < 0.2f * held_late);
  }
}

TEST_CASE("the promoted chromatic-percussion programs voice their physical cores",
          "[midi][synth][modal]") {
  // Celesta (8), Music Box (10), Tubular Bells (14) resolve to the modal bank;
  // Dulcimer (15) is a hammered (Karplus-Strong) string.
  REQUIRE(gm_fallback_patch(0, 8).mode == SynthEngineMode::kModal);
  REQUIRE(gm_fallback_patch(0, 10).mode == SynthEngineMode::kModal);
  REQUIRE(gm_fallback_patch(0, 14).mode == SynthEngineMode::kModal);
  REQUIRE(gm_fallback_patch(0, 15).mode == SynthEngineMode::kKarplusStrong);

  // Each lands its fundamental on the played key and rings audibly. The chime
  // is not among them and is checked below: a tube has no partial at its own
  // strike note.
  for (const uint8_t program : {uint8_t{8}, uint8_t{10}, uint8_t{15}}) {
    const NativeSynthPatch& patch = gm_fallback_patch(0, program);
    const std::vector<float> tone = render_patch(patch, 69, 110, 24000);
    float peak = 0.0f;
    for (float s : tone) peak = std::max(peak, std::fabs(s));
    REQUIRE(peak > 0.01f);
    const std::vector<double> power = power_spectrum(tone, 1024);
    const double f0 = refine_peak_hz(power, 440.0);
    REQUIRE(f0 > 0.0);
    REQUIRE(std::fabs(f0 / 440.0 - 1.0) < 0.03);
    // Deterministic bounce.
    REQUIRE(render_patch(patch, 69, 110, 8192) == render_patch(patch, 69, 110, 8192));
  }
}

TEST_CASE("the chime's strike note is the fundamental its partials imply, not one it sounds",
          "[midi][synth][modal]") {
  // A founder tunes a chime so three of its partials fall in 2:3:4, and the
  // pitch heard is the fundamental that triple implies. Measured on a reference
  // chime at three notes an octave apart, the played pitch itself carries no
  // partial at all: the line at it lasts under a tenth of a second where every
  // real mode rings for nine or more. So this voice is right exactly when the
  // triple is there and the key's own frequency is not.
  const double f0 = 440.0;
  const NativeSynthPatch& bells = gm_fallback_patch(0, 14);
  REQUIRE(bells.mode == SynthEngineMode::kModal);
  const std::vector<float> tone = render_patch(bells, 69, 110, 24000);
  float peak = 0.0f;
  for (float s : tone) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak > 0.01f);
  const std::vector<double> power = power_spectrum(tone, 1024);

  for (const double ratio : {2.01, 2.94, 4.01}) {
    const double found = refine_peak_hz(power, f0 * ratio);
    REQUIRE(found > 0.0);
    REQUIRE(std::fabs(found / (f0 * ratio) - 1.0) < 0.01);
  }
  // The triple carries the sound and the played pitch does not. Both halves
  // matter: a bar series would pass the first check by putting a fundamental
  // and its own partials nearby, and only the second says this is a tube.
  const double strike = band_power(power, f0);
  for (const double ratio : {2.01, 2.94}) {
    REQUIRE(band_power(power, f0 * ratio) > 100.0 * strike);
  }
  REQUIRE(render_patch(bells, 69, 110, 8192) == render_patch(bells, 69, 110, 8192));
}

TEST_CASE("tubular bells ring on after note-off", "[midi][synth][modal]") {
  const NativeSynthPatch& bells = gm_fallback_patch(0, 14);
  NativeSynthConfig cfg;
  cfg.patch = bells;
  NativeSynth synth(cfg);
  synth.prepare(kRate, 256);
  synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 69, 110)));
  std::vector<float> head(6000, 0.0f);
  std::vector<float> head_r(6000, 0.0f);
  float* chans[2] = {head.data(), head_r.data()};
  synth.process(chans, 2, 6000);
  synth.on_event(0, event(sonare::midi::make_midi1_note_off(0, 0, 69, 0)));
  // A struck bell keeps sounding well after the key is lifted (a glockenspiel's
  // short damper would kill it within ~0.1 s).
  const std::vector<float> tail = render_left(synth, 48000);
  REQUIRE(rms(tail, 24000, 48000) > 0.05f * rms(head, 0, 6000));
}

TEST_CASE("the promoted pitched-percussion programs track the key and honour note-off",
          "[midi][synth][percussion]") {
  // Tinkle Bell (112) .. Reverse Cymbal (119) voice a struck core as melodic
  // programs — key-tracked (except the unpitched reverse cymbal), never
  // one-shot. All of them are membranes but the agogo and the steel pan, which
  // are checked below on the core the two of them need instead.
  for (uint8_t program = 112; program <= 119; ++program) {
    const NativeSynthPatch& patch = gm_fallback_patch(0, program);
    if (program != 113 && program != 114) REQUIRE(patch.mode == SynthEngineMode::kPercussion);
    REQUIRE_FALSE(patch.one_shot);
    const std::vector<float> tone = render_patch(patch, 69, 110, 24000);
    float peak = 0.0f;
    for (float s : tone) peak = std::max(peak, std::fabs(s));
    REQUIRE(peak > 0.01f);
    REQUIRE(render_patch(patch, 69, 110, 8192) == render_patch(patch, 69, 110, 8192));
  }

  // Steel Drums (114) is a melodic lead: its tone tracks the struck key.
  const NativeSynthPatch& steel = gm_fallback_patch(0, 114);
  const std::vector<float> low = render_patch(steel, 57, 110, 24000);   // A3 = 220 Hz
  const std::vector<float> high = render_patch(steel, 69, 110, 24000);  // A4 = 440 Hz
  const double low_f0 = refine_peak_hz(power_spectrum(low, 512), 220.0);
  const double high_f0 = refine_peak_hz(power_spectrum(high, 512), 440.0);
  REQUIRE(low_f0 > 0.0);
  REQUIRE(high_f0 > 0.0);
  REQUIRE(std::fabs(low_f0 / 220.0 - 1.0) < 0.05);
  REQUIRE(std::fabs(high_f0 / 440.0 - 1.0) < 0.05);
}

TEST_CASE("reverse cymbal swells with pitch, ends naturally, and remains cuttable",
          "[midi][synth][percussion]") {
  const NativeSynthPatch& patch = gm_fallback_patch(0, 119);
  REQUIRE(patch.reverse_swell);
  REQUIRE_FALSE(patch.one_shot);
  REQUIRE(patch.amp_env.sustain == 0.0f);
  constexpr std::array<uint8_t, 3> notes{48, 60, 72};
  constexpr std::array<double, 3> expected_ms{900.0, 615.0, 430.0};

  for (const double rate : {44100.0, 48000.0}) {
    for (size_t index = 0; index < notes.size(); ++index) {
      NativeSynthConfig cfg;
      cfg.patch = patch;
      NativeSynth synth(cfg);
      synth.prepare(rate, 256);
      synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, notes[index], 100)));

      const int total = static_cast<int>(std::lround(rate * 1.5));
      std::vector<float> rendered;
      rendered.reserve(static_cast<size_t>(total));
      for (int remaining = total; remaining > 0;) {
        const int count = std::min(remaining, 256);
        std::vector<float> block = render_left(synth, count);
        rendered.insert(rendered.end(), block.begin(), block.end());
        remaining -= count;
      }

      const size_t window = static_cast<size_t>(std::lround(rate * 0.01));
      std::vector<float> levels;
      for (size_t start = 0; start + window <= rendered.size(); start += window) {
        levels.push_back(rms(rendered, start, start + window));
      }
      const size_t search_end =
          std::min(levels.size(), static_cast<size_t>(std::lround(rate * 1.3)) / window);
      const auto search_limit = levels.begin() + static_cast<std::ptrdiff_t>(search_end);
      const auto peak_it = std::max_element(levels.begin(), search_limit);
      REQUIRE(peak_it != search_limit);
      const float threshold = *peak_it * static_cast<float>(std::sqrt(0.5));
      const auto arrival_it = std::find_if(levels.begin(), peak_it + 1,
                                           [threshold](float value) { return value >= threshold; });
      REQUIRE(arrival_it != peak_it + 1);
      const double arrival_ms =
          1000.0 * static_cast<double>(arrival_it - levels.begin()) * window / rate;
      CHECK(std::fabs(arrival_ms - expected_ms[index]) < 100.0);
      CHECK(rms(rendered, static_cast<size_t>(rate * 1.25), rendered.size()) < 1.0e-8f);
    }
  }

  NativeSynthConfig cut_cfg;
  cut_cfg.patch = patch;
  NativeSynth cut(cut_cfg);
  cut.prepare(kRate, 256);
  cut.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 60, 100)));
  const std::vector<float> before_release = render_left(cut, static_cast<int>(0.2 * kRate));
  cut.on_event(0, event(sonare::midi::make_midi1_note_off(0, 0, 60, 0)));
  const std::vector<float> after_release = render_left(cut, static_cast<int>(0.8 * kRate));
  REQUIRE(rms(before_release, 0, before_release.size()) > 0.0f);
  CHECK(rms(after_release, static_cast<size_t>(0.5 * kRate), after_release.size()) < 1.0e-8f);
}

TEST_CASE("the steel pan's tuned octave is louder than the note under it", "[midi][synth][modal]") {
  // A pan note is hammered until its octave and its twelfth are true, and the
  // octave then radiates harder than the fundamental — a reference reads it 1
  // to 2 dB over at every note of the compass. That is what the pan does NOT
  // share with the membranes around it in the GM map, and it is why this one
  // program is voiced on the modal core: the membrane core weights its modes
  // 1/(k+1) in the mode index, fixed, so its second mode starts 8 dB under the
  // first and no strike position reaches past that.
  const double f0 = 440.0;
  const NativeSynthPatch& pan = gm_fallback_patch(0, 114);
  REQUIRE(pan.mode == SynthEngineMode::kModal);
  const std::vector<float> tone = render_patch(pan, 69, 127, 24000);
  float peak = 0.0f;
  for (float s : tone) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak > 0.01f);
  const std::vector<double> power = power_spectrum(tone, 1024);
  REQUIRE(band_power(power, 2.0 * f0) > band_power(power, f0));
  // The twelfth is present and well under both, which is the other half of the
  // tuning: a plain harmonic stack would not put it 15 dB down.
  const double twelfth = band_power(power, 3.0 * f0);
  REQUIRE(twelfth > 0.0);
  REQUIRE(twelfth < 0.1 * band_power(power, f0));
  REQUIRE(render_patch(pan, 69, 127, 8192) == render_patch(pan, 69, 127, 8192));
}

TEST_CASE("the agogo sounds an octave over the key it is played on", "[midi][synth][modal]") {
  // Two independent GM sources put this program's loudest line at twice the
  // played key with nothing at the key itself, so the octave is a convention
  // the program carries rather than one library's mapping. Nothing in the
  // pitch metrics sees it — they measure inharmonicity and cents, both of
  // which agree with themselves an octave out — so it is asserted here.
  const double f0 = 440.0;
  const NativeSynthPatch& agogo = gm_fallback_patch(0, 113);
  REQUIRE(agogo.mode == SynthEngineMode::kModal);
  const std::vector<float> tone = render_patch(agogo, 69, 127, 24000);
  float peak = 0.0f;
  for (float s : tone) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak > 0.01f);
  const std::vector<double> power = power_spectrum(tone, 1024);
  REQUIRE(band_power(power, 2.0 * f0) > 100.0 * band_power(power, f0));
  REQUIRE(render_patch(agogo, 69, 127, 8192) == render_patch(agogo, 69, 127, 8192));
}
