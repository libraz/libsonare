/// @file flute_voice_test.cpp
/// @brief Air-jet flute waveguide (midi/synth/flute_voice): fundamental tuning
///        (the jet locking the first register), the octave-rich open-flue-pipe
///        spectrum (a flute radiates a prominent 2nd harmonic, unlike the odd-
///        only clarinet), prompt speech + steady sustain, note-off ring-down,
///        unconditional stability across the keyboard, dynamics and parameter
///        extremes, and deterministic rendering.

#include "midi/synth/flute_voice.h"

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <complex>
#include <sstream>
#include <vector>

#include "core/fft.h"
#include "midi/midi_event.h"
#include "midi/synth/gm_fallback_map.h"
#include "midi/synth/native_synth.h"
#include "midi/synth/pitch.h"
#include "midi/ump.h"
#include "support/audio_fixtures.h"
#include "support/golden_hash.h"
#include "support/midi_render.h"
#include "util/constants.h"

namespace {

using sonare::midi::MidiEvent;
using sonare::midi::Velocity16;
using sonare::midi::synth::FlutePatchParams;
using sonare::midi::synth::FluteVoiceCore;
using sonare::midi::synth::gm_fallback_patch;
using sonare::midi::synth::NativeSynth;
using sonare::midi::synth::NativeSynthConfig;
using sonare::midi::synth::NativeSynthPatch;
using sonare::midi::synth::SynthEngineMode;

using sonare::test::event;
using sonare::test::kFft;
using sonare::test::kRate;
using sonare::test::render_left;

std::vector<float> render_patch(const NativeSynthPatch& patch, uint8_t note, uint8_t velocity,
                                int num_samples, int note_off_at = -1) {
  NativeSynthConfig cfg;
  cfg.patch = patch;
  NativeSynth synth(cfg);
  synth.prepare(kRate, 256);
  synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, note, velocity)));
  if (note_off_at < 0) return render_left(synth, num_samples);
  std::vector<float> head(static_cast<size_t>(note_off_at));
  std::vector<float> head_r(static_cast<size_t>(note_off_at));
  float* chans[2] = {head.data(), head_r.data()};
  synth.process(chans, 2, note_off_at);
  synth.on_event(0, event(sonare::midi::make_midi1_note_off(0, 0, note, 0)));
  std::vector<float> tail = render_left(synth, num_samples - note_off_at);
  head.insert(head.end(), tail.begin(), tail.end());
  return head;
}

std::vector<float> render_cc_change(const NativeSynthPatch& patch, uint8_t note, uint8_t velocity,
                                    int pre, int post, uint8_t cc, uint8_t value) {
  NativeSynthConfig cfg;
  cfg.patch = patch;
  NativeSynth synth(cfg);
  synth.prepare(kRate, 256);
  synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, note, velocity)));
  std::vector<float> head = render_left(synth, pre);
  synth.on_event(0, event(sonare::midi::make_midi1_control_change(0, 0, cc, value)));
  std::vector<float> tail = render_left(synth, post);
  head.insert(head.end(), tail.begin(), tail.end());
  return head;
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

float peak(const std::vector<float>& buf) {
  float p = 0.0f;
  for (float s : buf) p = std::max(p, std::fabs(s));
  return p;
}

/// Sends @p cc = @p value BEFORE the note-on (so the note is seeded at that
/// controller position), then renders @p num samples.
std::vector<float> render_with_initial_cc(const NativeSynthPatch& patch, uint8_t note,
                                          uint8_t velocity, int num, uint8_t cc, uint8_t value) {
  NativeSynthConfig cfg;
  cfg.patch = patch;
  NativeSynth synth(cfg);
  synth.prepare(kRate, 256);
  synth.on_event(0, event(sonare::midi::make_midi1_control_change(0, 0, cc, value)));
  synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, note, velocity)));
  return render_left(synth, num);
}

/// Loudest 10 ms of the first 150 ms over the 0.2-0.4 s held level, in dB.
double onset_lift_db(const std::vector<float>& buf) {
  const size_t win = static_cast<size_t>(0.010 * kRate);
  double top = 0.0;
  for (size_t i = 0; i + win <= static_cast<size_t>(0.150 * kRate); i += win / 2) {
    top = std::max(top, static_cast<double>(rms(buf, i, i + win)));
  }
  const double held = rms(buf, static_cast<size_t>(0.2 * kRate), static_cast<size_t>(0.4 * kRate));
  return 20.0 * std::log10(top / held);
}

using sonare::test::fft_fundamental;
using sonare::test::harmonic_power;
using sonare::test::power_spectrum;

double note_hz(uint8_t note) { return 440.0 * std::pow(2.0, (static_cast<int>(note) - 69) / 12.0); }

/// A filter-bypassed flute test patch (raw bore, no body resonance so the pitch
/// and harmonic measurements read the air column directly).
NativeSynthPatch flute_base_patch() {
  NativeSynthPatch p;
  p.mode = SynthEngineMode::kFlute;
  p.cutoff_hz = 20000.0f;
  p.amp_env.attack_ms = 5.0f;
  p.amp_env.sustain = 1.0f;
  p.amp_env.release_ms = 100.0f;
  p.flute.breath_pressure = 0.6f;
  p.flute.vel_to_breath = 0.5f;
  p.flute.jet_ratio = 0.5f;
  p.flute.jet_reflection = 0.5f;
  p.flute.end_reflection = 0.5f;
  p.flute.brightness = 0.5f;
  p.flute.damping = 0.35f;
  return p;
}

}  // namespace

TEST_CASE("flute rendering is deterministic", "[midi][synth][flute]") {
  const NativeSynthPatch patch = flute_base_patch();
  const std::vector<float> first = render_patch(patch, 72, 100, 16384);
  const std::vector<float> second = render_patch(patch, 72, 100, 16384);
  REQUIRE(peak(first) > 0.01f);
  REQUIRE(first == second);
}

TEST_CASE("flute is unconditionally stable", "[midi][synth][flute]") {
  // Across the keyboard and dynamics the air-jet loop must stay bounded and
  // finite (self-oscillating but self-limiting through the jet cubic).
  for (uint8_t note : {48, 60, 72, 84, 96}) {
    for (uint8_t velocity : {40, 100, 127}) {
      const std::vector<float> tone = render_patch(flute_base_patch(), note, velocity, 48000);
      REQUIRE(peak(tone) < 4.0f);
      REQUIRE(std::isfinite(tone.back()));
    }
  }
}

TEST_CASE("flute is stable at parameter extremes", "[midi][synth][flute]") {
  // Brightest / least-damped / highest-reflection / hardest-blown corner is the
  // hardest to hold bounded; the pump-bounded loop must not run away.
  for (float bright : {0.0f, 1.0f}) {
    for (float refl : {0.2f, 1.0f}) {
      for (float breath : {0.1f, 1.0f}) {
        NativeSynthPatch patch = flute_base_patch();
        patch.flute.brightness = bright;
        patch.flute.damping = 0.0f;
        patch.flute.jet_reflection = refl;
        patch.flute.end_reflection = refl;
        patch.flute.breath_pressure = breath;
        const std::vector<float> tone = render_patch(patch, 72, 120, 48000);
        REQUIRE(peak(tone) < 4.0f);
        REQUIRE(std::isfinite(tone.back()));
      }
    }
  }
}

TEST_CASE("flute tuning is accurate", "[midi][synth][flute]") {
  // The jet locks the first register; the played fundamental lands within a
  // couple of percent across the flute range.
  for (uint8_t note : {55, 60, 67, 72, 79, 84, 91, 96}) {
    const double f0 = note_hz(note);
    const std::vector<float> tone = render_patch(flute_base_patch(), note, 100, 24000);
    const double measured = fft_fundamental(tone, 12000, f0);
    const double cents = 1200.0 * std::log2(measured / f0);
    REQUIRE(std::fabs(cents) < 40.0);
  }
}

TEST_CASE("flute sustains a steady tone", "[midi][synth][flute]") {
  // An air-jet flute is a driven, sustained oscillator: the note holds at a
  // steady level rather than decaying like a plucked string.
  const std::vector<float> tone = render_patch(flute_base_patch(), 72, 100, 48000);
  const float early = rms(tone, 8000, 16000);
  const float late = rms(tone, 36000, 44000);
  REQUIRE(early > 0.01f);
  REQUIRE(late > 0.5f * early);
}

TEST_CASE("flute voices the octave-rich open-pipe spectrum", "[midi][synth][flute]") {
  // A flute is open at both ends (full harmonic series) and its asymmetric jet
  // drive voices a PROMINENT octave (2nd harmonic) — the open-flue-pipe colour,
  // unlike the odd-only clarinet. Assert the octave carries real energy and the
  // 3rd harmonic is present too (not a bare sine, not odd-only).
  const uint8_t note = 67;
  const double f0 = note_hz(note);
  const std::vector<float> tone = render_patch(flute_base_patch(), note, 100, 32000);
  const std::vector<double> ps = power_spectrum(tone, 16000);
  const double h1 = harmonic_power(ps, f0, 1);
  const double h2 = harmonic_power(ps, f0, 2);
  const double h3 = harmonic_power(ps, f0, 3);
  REQUIRE(h1 > 0.0);
  // The octave is a substantial partial (amplitude at least ~10% of the
  // fundamental => power at least ~1%).
  REQUIRE(h2 > 0.01 * h1);
  // A full (not odd-only) series: the 3rd harmonic is present as well.
  REQUIRE(h3 > 0.0002 * h1);
  // The fundamental still dominates (a flute is not a rich reed).
  REQUIRE(h1 > h2);
}

TEST_CASE("flute responds to live breath and brightness CCs", "[midi][synth][flute]") {
  // CC2 (breath) and CC74 (reflection brightness) colour the sounding note; the
  // tone after the controller move must differ from the untouched tone.
  const NativeSynthPatch patch = flute_base_patch();
  const std::vector<float> ref = render_patch(patch, 72, 100, 24000);
  for (uint8_t cc : {uint8_t{2}, uint8_t{74}}) {
    const std::vector<float> moved = render_cc_change(patch, 72, 100, 8000, 16000, cc, 10);
    // The post-move region differs from the same region of the untouched note.
    double diff = 0.0;
    for (size_t i = 12000; i < 24000 && i < moved.size(); ++i) {
      diff += std::fabs(static_cast<double>(moved[i]) - ref[i]);
    }
    REQUIRE(diff > 1.0);
    REQUIRE(std::isfinite(moved.back()));
  }
}

TEST_CASE("flute rings down after note-off", "[midi][synth][flute]") {
  // Stopping the breath cuts the jet drive; the bore rings down to near silence.
  const std::vector<float> tone = render_patch(flute_base_patch(), 72, 100, 48000, 20000);
  const float sounding = rms(tone, 12000, 20000);
  const float after = rms(tone, 40000, 48000);
  REQUIRE(sounding > 0.01f);
  REQUIRE(after < 0.25f * sounding);
}

TEST_CASE("flute kill silences subsequent rendering and permits restart", "[midi][synth][flute]") {
  FlutePatchParams params;
  params.breath_noise = 0.0f;
  params.chiff = 0.0f;
  const double sample_rate = 48000.0;
  const int capacity = sonare::midi::synth::flute_buffer_capacity(sample_rate);
  std::vector<float> slab(
      static_cast<size_t>(sonare::midi::synth::flute_slab_capacity(sample_rate)));
  FluteVoiceCore core;
  core.attach(slab.data(), capacity);
  core.start(params, sample_rate, 72, Velocity16::from7(110), 0x4b494c4cULL);

  std::vector<float> sounding;
  sounding.reserve(12000);
  for (int i = 0; i < 12000; ++i) sounding.push_back(core.render(1.0f));
  REQUIRE(peak(sounding) > 0.01f);

  core.kill();
  bool silent = true;
  for (int i = 0; i < 4 * capacity; ++i) silent = (core.render(1.0f) == 0.0f) && silent;
  REQUIRE(silent);

  core.start(params, sample_rate, 72, Velocity16::from7(110), 0x4b494c4dULL);
  std::vector<float> restarted;
  restarted.reserve(12000);
  for (int i = 0; i < 12000; ++i) restarted.push_back(core.render(1.0f));
  REQUIRE(peak(restarted) > 0.01f);
}

TEST_CASE("flute advanced-physics gates are off by default (bit-identical)",
          "[midi][synth][flute]") {
  // The Phase-4 gates (overblow / jet turbulence / edge hysteresis / vortex) all
  // default to 0 and are skipped entirely, so a base flute renders exactly the
  // same whether or not the gate fields exist (the base patch leaves them 0).
  const std::vector<float> base = render_patch(flute_base_patch(), 72, 100, 16384);
  NativeSynthPatch zeroed = flute_base_patch();
  zeroed.flute.overblow = 0.0f;
  zeroed.flute.jet_turbulence = 0.0f;
  zeroed.flute.edge_hysteresis = 0.0f;
  zeroed.flute.vortex = 0.0f;
  zeroed.flute.radiation_hz = 0.0f;
  const std::vector<float> also = render_patch(zeroed, 72, 100, 16384);
  REQUIRE(base == also);
}

TEST_CASE("flute advanced-physics gates change the tone and stay bounded", "[midi][synth][flute]") {
  // Each gate on must alter the sounding tone (proving it is wired) and keep the
  // loop bounded / finite; all gates on together must also stay bounded.
  const std::vector<float> base = render_patch(flute_base_patch(), 72, 100, 24000);
  struct Gate {
    const char* name;
    float FlutePatchParams::*field;
  };
  const Gate gates[] = {
      {"overblow", &FlutePatchParams::overblow},
      {"jet_turbulence", &FlutePatchParams::jet_turbulence},
      {"edge_hysteresis", &FlutePatchParams::edge_hysteresis},
      {"vortex", &FlutePatchParams::vortex},
  };
  for (const Gate& g : gates) {
    NativeSynthPatch patch = flute_base_patch();
    patch.flute.*(g.field) = 1.0f;
    const std::vector<float> tone = render_patch(patch, 72, 100, 24000);
    REQUIRE(peak(tone) < 4.0f);
    REQUIRE(std::isfinite(tone.back()));
    // Against the difference of the two renders, not the difference of their
    // levels: a gate that reshapes the tone without moving its energy is still
    // wired, and one whose level reading happens to land on the base's is not
    // evidence that it is not. The four measure 0.9 % to 112 % of the base's own
    // level here, so the bound sits an order under the weakest of them.
    std::vector<float> delta(tone.size());
    for (size_t i = 0; i < tone.size(); ++i) delta[i] = tone[i] - base[i];
    REQUIRE(rms(delta, 12000, 24000) > 1.0e-5f);
  }
  // All gates on simultaneously across the keyboard: still bounded.
  for (uint8_t note : {48, 72, 96}) {
    NativeSynthPatch patch = flute_base_patch();
    patch.flute.overblow = 1.0f;
    patch.flute.jet_turbulence = 1.0f;
    patch.flute.edge_hysteresis = 1.0f;
    patch.flute.vortex = 1.0f;
    const std::vector<float> tone = render_patch(patch, note, 120, 48000);
    REQUIRE(peak(tone) < 4.0f);
    REQUIRE(std::isfinite(tone.back()));
  }
}

TEST_CASE("flute radiation filters only the bore, leaving direct breath and feedback intact",
          "[midi][synth][flute]") {
  struct Case {
    double rate;
    uint8_t note;
    float corner;
  };
  for (const auto& [rate, note, corner] : {Case{24000, 72, 1800}, Case{48000, 72, 1800},
                                           Case{96000, 72, 1800}, Case{48000, 36, 20000}}) {
    CAPTURE(rate, note, corner);
    const int capacity = sonare::midi::synth::flute_buffer_capacity(rate);
    std::vector<float> slab(static_cast<size_t>(sonare::midi::synth::flute_slab_capacity(rate)));
    FluteVoiceCore core;
    core.attach(slab.data(), capacity);
    const auto render = [&core, rate = rate, note = note](float hz, float breath) {
      FlutePatchParams params;
      params.radiation_hz = hz;
      params.breath_radiation = breath;
      core.start(params, rate, note, Velocity16::from7(100), 1234);
      std::vector<float> tone(static_cast<size_t>(0.4 * rate));
      for (float& sample : tone) sample = core.render(1.0f);
      return tone;
    };
    const auto bore = render(0, 0);
    const auto direct = render(0, 0.1f);
    const auto emitted = render(corner, 0.1f);
    core.kill();
    REQUIRE(render(corner, 0.1f) == emitted);
    REQUIRE(peak(bore) > 0.01f);
    REQUIRE(direct != bore);

    // These notes run at the host rate. Reconstruct the full waveform from the
    // dry tap using the bilinear transform of s/(s + wc), with capped makeup at f0.
    const double k = std::tan(sonare::constants::kPiD * corner / rate);
    const double u = std::tan(sonare::constants::kPiD * note_hz(note) / rate);
    const double scale = std::min(8.0, std::hypot(k, u) / u);
    double prev = 0.0, filtered = 0.0, error = 0.0;
    for (size_t i = 0; i < bore.size(); ++i) {
      filtered = (bore[i] - prev + (1.0 - k) * filtered) / (1.0 + k);
      prev = bore[i];
      const double expected = scale * filtered + (direct[i] - bore[i]);
      error = std::max(error, std::abs(expected - emitted[i]));
    }
    REQUIRE(std::all_of(emitted.begin(), emitted.end(), [](float x) { return std::isfinite(x); }));
    CHECK(error < 2.0e-5 * peak(emitted));
  }
}

TEST_CASE("flute zero-mean jet follows pitch bends without adding inharmonic energy",
          "[midi][synth][flute]") {
  constexpr int kWindow = 32768;
  constexpr size_t kFrom = static_cast<size_t>(kRate);
  FlutePatchParams params = gm_fallback_patch(0, 73).flute;
  REQUIRE(params.jet_drive);
  REQUIRE(params.jet_cycle_mean);
  params.breath_noise = 0.0f;
  params.breath_radiation = 0.0f;
  params.chiff = 0.0f;

  // A fixed note-on clock periodically recentres an incomplete wave after a bend.
  // Its sidebands remain after the attack and even with the turbulence silenced.
  // The wider bend at C6 also exercises the phase delay of the tone-hole lattice.
  struct Bend {
    uint8_t note;
    int semitones;
  };
  for (const auto& [note, semitones] : {Bend{72, -2}, Bend{72, 2}, Bend{84, 5}}) {
    CAPTURE(note, semitones);
    const float ratio = std::exp2(static_cast<float>(semitones) / 12.0f);
    std::vector<float> slab(static_cast<size_t>(sonare::midi::synth::flute_slab_capacity(kRate)));
    FluteVoiceCore core;
    core.attach(slab.data(), sonare::midi::synth::flute_buffer_capacity(kRate));
    core.start(params, kRate, note, Velocity16::from7(100), 1234);
    std::vector<float> tone(kFrom + kWindow);
    for (size_t i = 0; i < tone.size(); ++i) tone[i] = core.render(i < kFrom / 4 ? 1.0f : ratio);

    const double expected = note_hz(note) * ratio;
    const double f0 = fft_fundamental(tone, kFrom, expected);
    REQUIRE(std::fabs(1200.0 * std::log2(f0 / expected)) < 3.0);
    const auto spectrum = power_spectrum(tone, kFrom, kWindow);
    double total = 0.0;
    double outside = 0.0;
    for (size_t bin = 0; bin < spectrum.size(); ++bin) {
      const double hz = static_cast<double>(bin) * kRate / kWindow;
      total += spectrum[bin];
      if (hz < 0.5 * f0 || std::abs(std::remainder(hz, f0)) > 10.0) outside += spectrum[bin];
    }
    REQUIRE(total > 0.0);
    // Allow -30 dB of power outside the harmonic bands. The fixed clock left about -20 dB.
    CHECK(outside < 0.001 * total);
  }
}

TEST_CASE("flute onset overshoot is off by default (bit-identical)", "[midi][synth][flute]") {
  // At 0 dB the settle and the velocity slope have nothing to shape, so neither
  // reaches the render.
  NativeSynthPatch base = gm_fallback_patch(0, 73);  // Flute
  base.flute.onset_breath_overshoot_db = 0.0f;
  NativeSynthPatch same = base;
  same.flute.onset_breath_settle_ms = 120.0f;
  same.flute.onset_breath_overshoot_vel_db = 4.0f;
  REQUIRE(render_patch(base, 72, 100, 24000) == render_patch(same, 72, 100, 24000));
}

TEST_CASE("a flute onset overshoot lifts the onset, more at ff when it slopes with velocity",
          "[midi][synth][flute]") {
  NativeSynthPatch off = gm_fallback_patch(0, 73);  // Flute
  off.flute.onset_breath_overshoot_db = 0.0f;
  // The patch's slow VCA attack would hide the onset the contour shapes.
  off.amp_env.attack_ms = 5.0f;
  NativeSynthPatch on = off;
  // The jet takes ~30 ms to speak, so the overshoot has to outlast it to be heard.
  on.flute.onset_breath_overshoot_db = 6.0f;
  on.flute.onset_breath_settle_ms = 150.0f;
  on.flute.onset_breath_overshoot_vel_db = 3.0f;
  const int n = static_cast<int>(0.45 * kRate);
  const double soft_gain =
      onset_lift_db(render_patch(on, 72, 32, n)) - onset_lift_db(render_patch(off, 72, 32, n));
  const double hard_gain =
      onset_lift_db(render_patch(on, 72, 127, n)) - onset_lift_db(render_patch(off, 72, 127, n));
  INFO("onset lift added at velocity 32: " << soft_gain << " dB, at 127: " << hard_gain << " dB");
  REQUIRE(hard_gain > 0.5);
  REQUIRE(hard_gain > soft_gain);
}

TEST_CASE("a streamed breath holds the flute onset overshoot", "[midi][synth][flute]") {
  // CC2 seeds the force axis before the note, so the player's breath is the
  // onset and the synthesized tonguing must not play over it.
  NativeSynthPatch off = gm_fallback_patch(0, 73);  // Flute
  off.flute.onset_breath_overshoot_db = 0.0f;
  NativeSynthPatch on = off;
  on.flute.onset_breath_overshoot_db = 6.0f;
  REQUIRE(render_with_initial_cc(on, 72, 100, 24000, 2, 90) ==
          render_with_initial_cc(off, 72, 100, 24000, 2, 90));
  REQUIRE(render_patch(on, 72, 100, 24000) != render_patch(off, 72, 100, 24000));
}

TEST_CASE("flute control hashes", "[.][midi][synth][flute][golden]") {
  // The eight GM flute programs and a breath / brightness gesture; the flute (73) runs the
  // jet-drive source and the other seven the cubic jet.
  INFO(sonare::test::kGoldenDigestProvenance);
  struct Row {
    uint8_t program;
    uint8_t note;
    uint8_t velocity;
    uint64_t hash;
  };
  static const Row kRows[] = {
      {72, 84, 100, 0x0a196d744ed30e6dull}, {73, 72, 100, 0xd32c873857bb3f3bull},
      {74, 72, 64, 0x3df2051ab4242745ull},  {75, 67, 127, 0x9c057fa59c8506b8ull},
      {76, 72, 100, 0xe5e294eb0dd6a65cull}, {77, 60, 90, 0xc312b1585f7ceb02ull},
      {78, 79, 110, 0x1c1a94c0020b5b51ull}, {79, 72, 80, 0x68c20546092696c8ull},
  };
  for (const Row& r : kRows) {
    const NativeSynthPatch& patch = gm_fallback_patch(0, r.program);
    REQUIRE(patch.mode == SynthEngineMode::kFlute);
    REQUIRE(patch.flute.jet_drive == (r.program == 73));
    INFO("program " << int(r.program));
    CHECK(sonare::test::fnv1a_quantized(render_patch(patch, r.note, r.velocity, 24000)) == r.hash);
  }
  const NativeSynthPatch& flute = gm_fallback_patch(0, 73);
  CHECK(sonare::test::fnv1a_quantized(render_cc_change(flute, 72, 100, 8000, 16000, 2, 20)) ==
        0x52b072c16299af9aull);
  CHECK(sonare::test::fnv1a_quantized(render_cc_change(flute, 72, 100, 8000, 16000, 74, 110)) ==
        0x402ec588eb188251ull);
  CHECK(sonare::test::fnv1a_quantized(render_patch(flute_base_patch(), 60, 100, 24000)) ==
        0x5f90049eacc9ed68ull);
}

namespace {

/// Held level in dBFS over 0.4-0.8 s of a 0.8 s render.
double held_db(const std::vector<float>& tone) {
  const float level = rms(tone, static_cast<size_t>(0.4 * kRate), static_cast<size_t>(0.8 * kRate));
  return 20.0 * std::log10(std::max(1.0e-12, static_cast<double>(level)));
}

/// Harmonic @p k over the fundamental (dB) of a held tone sounding @p f0.
double harmonic_db(const std::vector<float>& tone, double f0, int k) {
  const std::vector<double> ps = power_spectrum(tone, static_cast<size_t>(0.5 * kRate));
  return 10.0 * std::log10(std::max(1.0e-30, harmonic_power(ps, f0, k)) /
                           std::max(1.0e-30, harmonic_power(ps, f0, 1)));
}

/// Sounds the played fundamental: above -60 dBFS, within @p max_cents, and neither
/// the octave nor the twelfth outweighs it (a register jump or a squeal reads as false).
bool speaks_at(const std::vector<float>& tone, uint8_t note, double max_cents = 50.0) {
  if (held_db(tone) < -60.0) return false;
  const double f = fft_fundamental(tone, static_cast<size_t>(0.5 * kRate), note_hz(note));
  const double cents = 1200.0 * std::log2(f / note_hz(note));
  return std::fabs(cents) < max_cents && harmonic_db(tone, f, 2) < 0.0 &&
         harmonic_db(tone, f, 3) < 0.0;
}

/// Jet-drive flute whose breath is the patch's own, so the jet delay sits at
/// jet_ratio of the period.
NativeSynthPatch jet_drive_patch() {
  NativeSynthPatch p = flute_base_patch();
  p.flute.jet_drive = true;
  p.flute.jet_offset = 0.15f;
  p.flute.vel_to_breath = 0.0f;
  p.flute.breath_noise = 0.0f;
  p.flute.chiff = 0.0f;
  return p;
}

}  // namespace

TEST_CASE("flute jet-drive held level follows the breath", "[midi][synth][flute]") {
  // Above the jet-drive threshold at its shipped gain.
  constexpr float kSoftBreath = 0.4f;
  // The cubic jet settles where its loop gain reaches one, so its held level does
  // not move with the breath; the jet-drive source scales with the jet speed.
  const int n = static_cast<int>(0.8 * kRate);
  double spread[2] = {0.0, 0.0};
  for (int path = 0; path < 2; ++path) {
    double db[2] = {0.0, 0.0};
    for (int i = 0; i < 2; ++i) {
      NativeSynthPatch patch = path == 0 ? flute_base_patch() : jet_drive_patch();
      patch.flute.vel_to_breath = 0.0f;
      patch.flute.breath_pressure = i == 0 ? kSoftBreath : 0.9f;
      const std::vector<float> tone = render_patch(patch, 72, 100, n);
      INFO("path " << path << " breath " << patch.flute.breath_pressure);
      CHECK(speaks_at(tone, 72));
      db[i] = held_db(tone);
    }
    spread[path] = db[1] - db[0];
    INFO("path " << path << ": breath " << kSoftBreath << " " << db[0] << " dBFS, 0.9 " << db[1]
                 << " dBFS");
    CHECK(std::isfinite(spread[path]));
  }
  INFO("cubic spread " << spread[0] << " dB, jet-drive spread " << spread[1] << " dB");
  CHECK(std::fabs(spread[0]) < 1.0);
  // Uj ~ sqrt(P) alone scales the source by 3.5 dB between the two breaths.
  CHECK(spread[1] > 3.0);
}

TEST_CASE("GM73 radiated jet changes its harmonic colour while pitch stays steady",
          "[midi][synth][flute]") {
  constexpr uint8_t kNote = 72;
  constexpr uint8_t kVelocity = 92;
  constexpr int kDuration = static_cast<int>(2.5 * kRate);
  const NativeSynthPatch& patch = gm_fallback_patch(0, 73);
  REQUIRE(patch.flute.jet_drive);
  REQUIRE(patch.flute.radiation_hz > 0.0f);

  // The offset wander belongs to the radiated jet colour: it should move the octave
  // against the fundamental across short Hann windows without moving the bore pitch.
  const std::vector<float> tone = render_patch(patch, kNote, kVelocity, kDuration);
  // Fresh identical synths derive the same deterministic note/voice seed.
  const std::vector<float> repeated = render_patch(patch, kNote, kVelocity, kDuration);
  REQUIRE(tone == repeated);

  std::vector<double> h2_h1_db;
  std::vector<double> pitch_cents;
  for (int i = 0; i <= 8; ++i) {
    const size_t from = static_cast<size_t>(400 + 200 * i) * static_cast<size_t>(kRate) / 1000;
    const double f0 = fft_fundamental(tone, from, note_hz(kNote));
    REQUIRE(f0 > 0.0);
    const std::vector<double> ps = power_spectrum(tone, from, kFft);
    const double h1 = harmonic_power(ps, f0, 1);
    const double h2 = harmonic_power(ps, f0, 2);
    REQUIRE(h1 > 0.0);
    REQUIRE(h2 > 0.0);
    h2_h1_db.push_back(10.0 * std::log10(h2 / h1));
    const double cents = 1200.0 * std::log2(f0 / note_hz(kNote));
    REQUIRE(std::fabs(cents) < 50.0);
    pitch_cents.push_back(cents);
  }

  const auto [h2_min, h2_max] = std::minmax_element(h2_h1_db.begin(), h2_h1_db.end());
  const auto [pitch_min, pitch_max] = std::minmax_element(pitch_cents.begin(), pitch_cents.end());
  const double colour_range = *h2_max - *h2_min;
  const double pitch_range = *pitch_max - *pitch_min;
  INFO("GM73 H2/H1 range " << colour_range << " dB, pitch range " << pitch_range << " cents");
  CHECK(colour_range > 0.12);
  CHECK(colour_range < 10.0);
  CHECK(pitch_range < 2.0);
}

TEST_CASE("GM73 centred jet retains a radiated octave in the upper register",
          "[midi][synth][flute]") {
  constexpr uint8_t kNote = 86;
  const auto& patch = gm_fallback_patch(0, 73);
  const auto tone = render_patch(patch, kNote, 92, static_cast<int>(kRate));
  REQUIRE(speaks_at(tone, kNote));
  const double f0 = fft_fundamental(tone, static_cast<size_t>(0.5 * kRate), note_hz(kNote));
  const double octave = harmonic_db(tone, f0, 2);
  INFO("D6 octave relative to fundamental " << octave << " dB");
  // With the split centred, the bore alone all but loses its even harmonics.
  CHECK(octave > -40.0);
  CHECK(octave < -6.0);
}

TEST_CASE("flute jet-drive delay shortens as the breath rises", "[midi][synth][flute]") {
  FlutePatchParams params;
  params.breath_noise = 0.0f;
  params.chiff = 0.0f;
  params.breath_pressure = 0.5f;
  params.vel_to_breath = 1.0f;
  const double sample_rate = 48000.0;
  const int capacity = sonare::midi::synth::flute_buffer_capacity(sample_rate);
  std::vector<float> slab(
      static_cast<size_t>(sonare::midi::synth::flute_slab_capacity(sample_rate)));
  const auto held_delay = [&](bool jet_drive, uint8_t velocity) {
    params.jet_drive = jet_drive;
    FluteVoiceCore core;
    core.attach(slab.data(), capacity);
    core.start(params, sample_rate, 72, Velocity16::from7(velocity), 0x4a455444ULL);
    for (int i = 0; i < 12000; ++i) core.render(1.0f);
    return core.jet_delay_samples();
  };
  // The cubic jet's delay is the jet ratio of the period whatever the breath.
  CHECK(held_delay(false, 40) == held_delay(false, 120));
  const float soft = held_delay(true, 40);
  const float hard = held_delay(true, 120);
  INFO("jet delay at velocity 40: " << soft << " samples, at 120: " << hard);
  // Uj ~ sqrt(P) puts the delay on the inverse root of the breath; the player cancels 0.99 of it.
  CHECK(hard < soft);
  CHECK(hard / soft == Catch::Approx(std::pow(40.0 / 120.0, 0.5 * (1.0 - 0.99))).epsilon(0.001));
}

TEST_CASE("flute jet offset voices the even harmonics", "[midi][synth][flute]") {
  // A centred jet splits the flow symmetrically and its source is odd; an offset
  // jet's is not.
  const uint8_t note = 67;
  const int n = static_cast<int>(0.8 * kRate);
  NativeSynthPatch centred = jet_drive_patch();
  centred.flute.jet_offset = 0.0f;
  NativeSynthPatch offset = jet_drive_patch();
  offset.flute.jet_offset = 0.3f;
  const std::vector<float> c = render_patch(centred, note, 100, n);
  const std::vector<float> o = render_patch(offset, note, 100, n);
  const double fc = fft_fundamental(c, static_cast<size_t>(0.5 * kRate), note_hz(note));
  const double fo = fft_fundamental(o, static_cast<size_t>(0.5 * kRate), note_hz(note));
  CHECK(speaks_at(c, note));
  CHECK(speaks_at(o, note));
  const double h2c = harmonic_db(c, fc, 2);
  const double h2o = harmonic_db(o, fo, 2);
  INFO("h2/h1 centred " << h2c << " dB, offset 0.3 " << h2o << " dB");
  CHECK(h2o > h2c + 6.0);
}

TEST_CASE("the concert flute with a near-centred jet speaks at every note and velocity",
          "[.][slow][midi][synth][flute]") {
  // The shipped jet sits at offset 0.787; the shipped patch itself is swept in wind_rate_law_test.
  NativeSynthPatch patch = gm_fallback_patch(0, 73);  // Flute
  patch.flute.jet_drive = true;
  patch.flute.jet_offset = 0.15f;
  const int n = static_cast<int>(0.8 * kRate);
  for (uint8_t note = 60; note <= 96; note += 4) {
    for (uint8_t velocity : {uint8_t{32}, uint8_t{80}, uint8_t{127}}) {
      const std::vector<float> tone = render_patch(patch, note, velocity, n);
      const double f = fft_fundamental(tone, static_cast<size_t>(0.5 * kRate), note_hz(note));
      INFO("note " << int(note) << " velocity " << int(velocity) << ": "
                   << 1200.0 * std::log2(f / note_hz(note)) << " cents, " << held_db(tone)
                   << " dBFS");
      // The jet delay's breath law pulls v32 about 75 cents flat and v127 about 60 sharp.
      CHECK(speaks_at(tone, note, 100.0));
    }
  }
}

TEST_CASE("the shipped concert flute speaks at every note of its top octave and velocity",
          "[midi][synth][flute]") {
  // The tone-hole lattice and the reflection pole once sat under the note here, and the jet gave
  // out from C7 at velocity 20 and from D7 at 127.
  const NativeSynthPatch patch = gm_fallback_patch(0, 73);  // Flute
  const int n = static_cast<int>(0.8 * kRate);
  for (uint8_t note = 84; note <= 98; ++note) {
    for (uint8_t velocity : {uint8_t{20}, uint8_t{60}, uint8_t{127}}) {
      const std::vector<float> tone = render_patch(patch, note, velocity, n);
      INFO("note " << int(note) << " velocity " << int(velocity) << ": " << held_db(tone)
                   << " dBFS");
      CHECK(speaks_at(tone, note));
    }
  }
}

TEST_CASE("flute tone-hole lattice is off by default (bit-identical)", "[midi][synth][flute]") {
  // At 0 Hz the lattice sections are never built and the loop compensation gains an exact zero.
  const std::vector<float> base = render_patch(flute_base_patch(), 84, 100, 16384);
  NativeSynthPatch zeroed = flute_base_patch();
  zeroed.flute.lattice_cutoff_hz = 0.0f;
  REQUIRE(render_patch(zeroed, 84, 100, 16384) == base);
}

TEST_CASE("flute jet centring is off by default (bit-identical)", "[midi][synth][flute]") {
  const std::vector<float> base = render_patch(flute_base_patch(), 84, 100, 16384);
  NativeSynthPatch zeroed = flute_base_patch();
  zeroed.flute.jet_centring_per_octave = 0.0f;
  REQUIRE(render_patch(zeroed, 84, 100, 16384) == base);
}

TEST_CASE("flute receptivity window and zero-mean deflection are off by default (bit-identical)",
          "[midi][synth][flute]") {
  // Both gates belong to the jet-drive branch: zero on that path and any value on the cubic one
  // leave the render untouched.
  const std::vector<float> jet = render_patch(jet_drive_patch(), 72, 100, 16384);
  NativeSynthPatch zeroed = jet_drive_patch();
  zeroed.flute.jet_receptivity_window = 0.0f;
  zeroed.flute.jet_cycle_mean = false;
  REQUIRE(render_patch(zeroed, 72, 100, 16384) == jet);
  const std::vector<float> cubic = render_patch(flute_base_patch(), 72, 100, 16384);
  NativeSynthPatch gated = flute_base_patch();
  gated.flute.jet_receptivity_window = 0.5f;
  gated.flute.jet_cycle_mean = true;
  REQUIRE(render_patch(gated, 72, 100, 16384) == cubic);
}

namespace {

/// Fundamental (cents from equal temperament) and the third harmonic (dB over the
/// fundamental) of a 0.8 s render, read over its second half.
struct PitchAndThird {
  double cents;
  double h3;
};

PitchAndThird pitch_and_third(const NativeSynthPatch& patch, uint8_t note) {
  const std::vector<float> tone = render_patch(patch, note, 100, static_cast<int>(0.8 * kRate));
  REQUIRE(speaks_at(tone, note));
  const double f = fft_fundamental(tone, static_cast<size_t>(0.4 * kRate), note_hz(note));
  return {1200.0 * std::log2(f / note_hz(note)), harmonic_db(tone, f, 3)};
}

}  // namespace

TEST_CASE("flute zero-mean deflection and receptivity window leave the jet branch a pure delay",
          "[midi][synth][flute]") {
  // With the leak, the receptivity pole and the DC blocker gone from the branch, every harmonic
  // sees the same delay, so the loop locks where the lines say and not where the one-poles'
  // f0-only compensation left the harmonics' phases. The ungated branch sits 9 cents under C4.
  NativeSynthPatch on = jet_drive_patch();
  on.flute.jet_receptivity_window = 0.5f;
  on.flute.jet_cycle_mean = true;
  for (uint8_t note : {uint8_t{60}, uint8_t{72}, uint8_t{84}}) {
    const PitchAndThird off = pitch_and_third(jet_drive_patch(), note);
    const PitchAndThird gated = pitch_and_third(on, note);
    INFO("note " << int(note) << " f0 " << off.cents << " -> " << gated.cents << " c");
    CHECK(std::fabs(gated.cents) < 2.0);
    if (note == 60) CHECK(std::fabs(off.cents) > 5.0);
  }
}

TEST_CASE("flute receptivity window sets the third harmonic without moving the pitch",
          "[midi][synth][flute]") {
  // The window's -3 dB Strouhal corner is 1/(pi * share): widening it from 0.25 to 0.5 takes the
  // jet's regeneration of the twelfth down while the fundamental stays on the delay.
  NativeSynthPatch narrow = jet_drive_patch();
  narrow.flute.jet_cycle_mean = true;
  narrow.flute.jet_receptivity_window = 0.25f;
  NativeSynthPatch wide = narrow;
  wide.flute.jet_receptivity_window = 0.5f;
  const PitchAndThird a = pitch_and_third(narrow, 60);
  const PitchAndThird b = pitch_and_third(wide, 60);
  INFO("C4 h3/h1 " << a.h3 << " -> " << b.h3 << " dB, f0 " << a.cents << " -> " << b.cents << " c");
  CHECK(b.h3 < a.h3 - 3.0);
  CHECK(std::fabs(b.cents - a.cents) < 1.0);
}

TEST_CASE("flute jet-drive bore reflects above the cubic path's cap", "[midi][synth][flute]") {
  // The cap guards the cubic's register; the jet-drive loop is bounded by its split and vortex
  // loss, so its bore may keep more of the returning wave, which the held level shows.
  const int n = static_cast<int>(0.8 * kRate);
  NativeSynthPatch cubic_capped = flute_base_patch();
  cubic_capped.flute.end_reflection = 0.62f;
  NativeSynthPatch cubic_over = flute_base_patch();
  cubic_over.flute.end_reflection = 0.9f;
  REQUIRE(render_patch(cubic_over, 72, 100, n) == render_patch(cubic_capped, 72, 100, n));
  NativeSynthPatch jet_capped = jet_drive_patch();
  jet_capped.flute.end_reflection = 0.62f;
  NativeSynthPatch jet_over = jet_drive_patch();
  jet_over.flute.end_reflection = 0.9f;
  const std::vector<float> capped = render_patch(jet_capped, 72, 100, n);
  const std::vector<float> over = render_patch(jet_over, 72, 100, n);
  REQUIRE(speaks_at(over, 72));
  INFO("held " << held_db(capped) << " -> " << held_db(over) << " dBFS");
  CHECK(held_db(over) > held_db(capped) + 4.0);
}

TEST_CASE("flute deflection limit is off by default (bit-identical)", "[midi][synth][flute]") {
  // The limit reads the period peak the cycle mean walks, so it belongs to that branch: zero
  // there, and any value on the cubic path or on the jet-drive path without the cycle mean, leave
  // the render untouched.
  NativeSynthPatch mean = jet_drive_patch();
  mean.flute.jet_cycle_mean = true;
  const std::vector<float> jet = render_patch(mean, 72, 100, 16384);
  NativeSynthPatch zeroed = mean;
  zeroed.flute.jet_deflection_limit = 0.0f;
  REQUIRE(render_patch(zeroed, 72, 100, 16384) == jet);
  NativeSynthPatch leaky = jet_drive_patch();
  leaky.flute.jet_deflection_limit = 1.6f;
  REQUIRE(render_patch(leaky, 72, 100, 16384) == render_patch(jet_drive_patch(), 72, 100, 16384));
  NativeSynthPatch cubic = flute_base_patch();
  cubic.flute.jet_deflection_limit = 1.6f;
  REQUIRE(render_patch(cubic, 72, 100, 16384) == render_patch(flute_base_patch(), 72, 100, 16384));
}

TEST_CASE("flute deflection limit hands the octave to the offset's share of the swing",
          "[midi][synth][flute]") {
  // Unbounded, the jet swings far past its offset and the split's duty sits near a half: the
  // twelfth leads the octave by 17 dB. Held at 1.6 half-widths against an offset of 1, the duty
  // follows y0/A and the octave comes up over the twelfth, within two cents of the same pitch and
  // at every velocity, since the swing the labium sees no longer grows with the drive.
  const int n = static_cast<int>(0.8 * kRate);
  NativeSynthPatch open = jet_drive_patch();
  open.flute.jet_cycle_mean = true;
  open.flute.jet_receptivity_window = 0.34f;
  open.flute.end_reflection = 0.9f;
  open.flute.jet_offset = 1.0f;
  open.flute.vel_to_breath = 0.5f;
  NativeSynthPatch held = open;
  held.flute.jet_deflection_limit = 1.6f;
  struct Ladder {
    double cents;
    double h2;
    double h3;
  };
  const auto ladder = [&](const NativeSynthPatch& patch, uint8_t note, uint8_t velocity) {
    const std::vector<float> tone = render_patch(patch, note, velocity, n);
    REQUIRE(speaks_at(tone, note));
    const double f = fft_fundamental(tone, static_cast<size_t>(0.4 * kRate), note_hz(note));
    return Ladder{1200.0 * std::log2(f / note_hz(note)), harmonic_db(tone, f, 2),
                  harmonic_db(tone, f, 3)};
  };
  for (uint8_t note : {uint8_t{60}, uint8_t{72}}) {
    const Ladder a = ladder(open, note, 100);
    const Ladder b = ladder(held, note, 100);
    INFO("note " << int(note) << " h2 " << a.h2 << " -> " << b.h2 << " dB, h3 " << a.h3 << " -> "
                 << b.h3 << " dB, f0 " << a.cents << " -> " << b.cents << " c");
    CHECK(a.h3 > a.h2 + 6.0);
    CHECK(b.h2 > a.h2 + 6.0);
    CHECK(b.h2 > b.h3);
    CHECK(std::fabs(b.cents - a.cents) < 2.0);
  }
  const Ladder soft = ladder(held, 60, 32);
  const Ladder loud = ladder(held, 60, 127);
  INFO("C4 h2/h1 " << soft.h2 << " dB at v32, " << loud.h2 << " dB at v127");
  CHECK(std::fabs(soft.h2 - loud.h2) < 3.0);
}

TEST_CASE("flute loop phase servo is off by default (bit-identical)", "[midi][synth][flute]") {
  // The servo belongs to the cubic source: off there, and on on the jet-drive path, leave the
  // render untouched.
  NativeSynthPatch cubic = flute_base_patch();
  cubic.flute.loop_phase_servo = false;
  REQUIRE(render_patch(cubic, 72, 100, 16384) == render_patch(flute_base_patch(), 72, 100, 16384));
  NativeSynthPatch jet = jet_drive_patch();
  jet.flute.loop_phase_servo = true;
  REQUIRE(render_patch(jet, 72, 100, 16384) == render_patch(jet_drive_patch(), 72, 100, 16384));
}

TEST_CASE("flute loop phase servo locks the cubic loop on the period", "[midi][synth][flute]") {
  // Off the half period the jet line's phase at f0 pulls the pitch (0.46 reads +6 c at C5, 0.56
  // -13 c), and the clipped jet's own lead adds a residual of its own; the servo measures what the
  // whole injection leads the returning pressure by and lengthens the bore by it, so the loop sits
  // on the period whatever the jet ratio.
  for (float jet_ratio : {0.46f, 0.56f}) {
    NativeSynthPatch off = flute_base_patch();
    off.flute.jet_ratio = jet_ratio;
    NativeSynthPatch on = off;
    on.flute.loop_phase_servo = true;
    for (uint8_t note : {uint8_t{60}, uint8_t{72}, uint8_t{84}}) {
      const PitchAndThird free = pitch_and_third(off, note);
      const PitchAndThird held = pitch_and_third(on, note);
      INFO("jet ratio " << jet_ratio << " note " << int(note) << " f0 " << free.cents << " -> "
                        << held.cents << " c");
      CHECK(std::fabs(held.cents) < 1.0);
      if (note == 72) CHECK(std::fabs(free.cents) > 3.0);
    }
  }
}

TEST_CASE("flute breath radiation is off by default (bit-identical)", "[midi][synth][flute]") {
  // No radiation share means no draw beyond the jet's own, on the cubic path and the jet-drive one.
  NativeSynthPatch cubic = flute_base_patch();
  cubic.flute.breath_radiation = 0.0f;
  REQUIRE(render_patch(cubic, 72, 100, 16384) == render_patch(flute_base_patch(), 72, 100, 16384));
  NativeSynthPatch jet = jet_drive_patch();
  jet.flute.breath_radiation = 0.0f;
  REQUIRE(render_patch(jet, 72, 100, 16384) == render_patch(jet_drive_patch(), 72, 100, 16384));
}

namespace {

/// Mean power per bin re the fundamental band (dB) over @p lo..@p hi Hz of @p ps, keeping the bins
/// more than 0.3 f0 from every harmonic: the floor between the partials.
double gap_floor_db(const std::vector<double>& ps, int fft, double f0, double lo, double hi) {
  const double bin_hz = kRate / static_cast<double>(fft);
  double acc = 0.0;
  double h1 = 0.0;
  int bins = 0;
  for (size_t b = 1; b < ps.size(); ++b) {
    const double f = static_cast<double>(b) * bin_hz;
    if (f >= 0.8 * f0 && f < 1.25 * f0) h1 += ps[b];
    if (f < lo || f >= hi) continue;
    const double k = f / f0;
    if (std::fabs(k - std::round(k)) <= 0.3) continue;
    acc += ps[b];
    ++bins;
  }
  return 10.0 * std::log10(std::max(1.0e-30, acc / std::max(1, bins)) / std::max(1.0e-30, h1));
}

}  // namespace

TEST_CASE("GM73 radiates jet air before the C5 tone has fully spoken", "[midi][synth][flute]") {
  constexpr uint8_t kNote = 72;
  constexpr uint8_t kVelocity = 92;
  constexpr int kWindow = 1024;
  const auto& patch = gm_fallback_patch(0, 73);
  const auto tone = render_patch(patch, kNote, kVelocity, static_cast<int>(0.6 * kRate));
  const size_t held_from = static_cast<size_t>(0.4 * kRate);
  const double f0 = fft_fundamental(tone, held_from, note_hz(kNote));
  REQUIRE(f0 > 0.0);

  // Compare absolute interharmonic power in equal Hann windows. Normalizing by
  // each window's fundamental would also reward a delayed or missing attack.
  const auto air_power = [&](size_t from) {
    const auto ps = power_spectrum(tone, from, kWindow);
    double sum = 0.0;
    for (size_t bin = 1; bin < ps.size(); ++bin) {
      const double hz = static_cast<double>(bin) * kRate / kWindow;
      const double order = hz / f0;
      if (hz >= 2000.0 && hz < 6000.0 && std::fabs(order - std::round(order)) > 0.3) {
        sum += ps[bin];
      }
    }
    return sum;
  };
  const double early = air_power(static_cast<size_t>(0.012 * kRate));
  const double held = air_power(held_from);
  REQUIRE(held > 0.0);
  CHECK(early > 10.0 * held);
  CHECK(early < 1000.0 * held);
}

TEST_CASE("flute onset stays continuous as direct breath radiation tends to zero",
          "[midi][synth][flute]") {
  NativeSynthPatch dry = gm_fallback_patch(0, 73);
  dry.flute.breath_radiation = 0.0f;
  NativeSynthPatch trace = dry;
  trace.flute.breath_radiation = 1.0e-6f;
  const int length = static_cast<int>(0.06 * kRate);
  const auto a = render_patch(dry, 72, 92, length);
  const auto b = render_patch(trace, 72, 92, length);
  const size_t start = static_cast<size_t>(0.04 * kRate);
  const double baseline = rms(a, start, a.size());
  REQUIRE(baseline > 0.0);
  CHECK(std::fabs(rms(b, start, b.size()) - baseline) < 0.001 * baseline);
}

TEST_CASE("GM73 C5 rises into its held level by 100 ms", "[midi][synth][flute]") {
  constexpr uint8_t kNote = 72;
  constexpr uint8_t kVelocity = 92;
  const NativeSynthPatch& patch = gm_fallback_patch(0, 73);
  const std::vector<float> tone =
      render_patch(patch, kNote, kVelocity, static_cast<int>(0.6 * kRate));
  const size_t at_40_ms = static_cast<size_t>(0.040 * kRate);
  const size_t at_50_ms = static_cast<size_t>(0.050 * kRate);
  const size_t at_100_ms = static_cast<size_t>(0.100 * kRate);
  const size_t at_110_ms = static_cast<size_t>(0.110 * kRate);
  const size_t at_400_ms = static_cast<size_t>(0.400 * kRate);
  const size_t at_500_ms = static_cast<size_t>(0.500 * kRate);
  const double early = rms(tone, at_40_ms, at_50_ms);
  const double recovered = rms(tone, at_100_ms, at_110_ms);
  const double held = rms(tone, at_400_ms, at_500_ms);
  REQUIRE(held > 0.0);

  INFO("GM73 C5 RMS: 40–50 ms " << early << ", 100–110 ms " << recovered << ", held " << held);
  CHECK(early > 0.12 * held);
  CHECK(early < 0.35 * held);
  CHECK(recovered > 0.9 * held);
  CHECK(recovered < 1.2 * held);
}

TEST_CASE("GM73 C5 releases a 50 ms note without masking the bore or prolonging the tail",
          "[midi][synth][flute]") {
  constexpr uint8_t kNote = 72;
  constexpr uint8_t kVelocity = 92;
  const int note_off_at = static_cast<int>(0.050 * kRate);
  const int length = static_cast<int>(0.6 * kRate);
  const NativeSynthPatch& patch = gm_fallback_patch(0, 73);
  const std::vector<float> held_tone = render_patch(patch, kNote, kVelocity, length);
  const std::vector<float> released_tone =
      render_patch(patch, kNote, kVelocity, length, note_off_at);
  REQUIRE(
      std::equal(released_tone.begin(), released_tone.begin() + note_off_at, held_tone.begin()));

  const double held =
      rms(held_tone, static_cast<size_t>(0.4 * kRate), static_cast<size_t>(0.5 * kRate));
  const double useful =
      rms(released_tone, static_cast<size_t>(0.055 * kRate), static_cast<size_t>(0.065 * kRate));
  const double ring =
      rms(released_tone, static_cast<size_t>(0.120 * kRate), static_cast<size_t>(0.140 * kRate));
  REQUIRE(held > 0.0);
  INFO("GM73 C5 release RMS ratios: 55–65 ms " << useful / held << ", 120–140 ms " << ring / held);
  CHECK(useful > 0.45 * held);
  CHECK(useful < 0.9 * held);
  CHECK(ring < 0.06 * held);
}

TEST_CASE("repeated flute releases preserve the initial pressure at tongue-off",
          "[midi][synth][flute]") {
  const auto& params = gm_fallback_patch(0, 73).flute;
  const int capacity = sonare::midi::synth::flute_buffer_capacity(kRate);
  std::vector<float> slab(static_cast<size_t>(sonare::midi::synth::flute_slab_capacity(kRate)));
  FluteVoiceCore core;
  core.attach(slab.data(), capacity);
  const auto render = [&](bool repeat) {
    core.start(params, kRate, 84, Velocity16::from7(92), 0x464c5554ULL);
    std::vector<float> tone(static_cast<size_t>(0.1 * kRate));
    for (size_t i = 0; i < tone.size(); ++i) {
      if (i == static_cast<size_t>(0.020 * kRate) ||
          (repeat && i == static_cast<size_t>(0.024 * kRate))) {
        core.release();
      }
      tone[i] = core.render(1.0f);
    }
    return tone;
  };
  const auto once = render(false);
  REQUIRE(peak(once) > 0.001f);
  CHECK(once == render(true));
}

TEST_CASE("flute breath radiation lays a flat floor under the fundamental that rolls off above",
          "[midi][synth][flute]") {
  // The jet-drive source is the time difference of a per-period zero-mean deflection, so the
  // turbulence it reads reaches the bore with nothing under the fundamental. The radiated share
  // puts the floor there at the level of the inter-partial gaps, its corner keeps the 2-8 kHz
  // gaps under them, and because it never enters the loop the pitch and the ladder do not move.
  const int n = static_cast<int>(0.8 * kRate);
  const int fft = 16384;
  const size_t from = static_cast<size_t>(0.3 * kRate);
  NativeSynthPatch dry = jet_drive_patch();
  dry.flute.jet_cycle_mean = true;
  NativeSynthPatch wet = dry;
  wet.flute.breath_radiation = 0.1f;
  for (uint8_t note : {uint8_t{60}, uint8_t{72}}) {
    const std::vector<float> a = render_patch(dry, note, 100, n);
    const std::vector<float> b = render_patch(wet, note, 100, n);
    REQUIRE(speaks_at(a, note));
    REQUIRE(speaks_at(b, note));
    const double fa = fft_fundamental(a, from, note_hz(note));
    const double fb = fft_fundamental(b, from, note_hz(note));
    const std::vector<double> pa = power_spectrum(a, from, fft);
    const std::vector<double> pb = power_spectrum(b, from, fft);
    const double under_dry = gap_floor_db(pa, fft, fa, 40.0, 0.7 * fa);
    const double under = gap_floor_db(pb, fft, fb, 40.0, 0.7 * fb);
    const double mid = gap_floor_db(pb, fft, fb, 125.0, 1000.0);
    const double high = gap_floor_db(pb, fft, fb, 2000.0, 8000.0);
    INFO("note " << int(note) << " under f0 " << under_dry << " -> " << under << " dB, gaps 125-1k "
                 << mid << " dB, gaps 2-8k " << high << " dB");
    CHECK(under > under_dry + 20.0);
    CHECK(std::fabs(under - mid) < 4.0);
    CHECK(high < mid - 4.0);
    CHECK(std::fabs(1200.0 * std::log2(fb / fa)) < 1.0);
    CHECK(std::fabs(harmonic_db(b, fb, 2) - harmonic_db(a, fa, 2)) < 1.0);
  }
}

TEST_CASE("flute jet centring takes the even harmonics off the overblown registers",
          "[midi][synth][flute]") {
  // The first register spans the octave over the home note, so C4 keeps its offset to the sample;
  // 1.2 per octave above it leaves C6 with a centred jet on both paths and its octave falls. The
  // cubic path's fundamental moves a few cents with it, since the octave it loses was feeding f0
  // back through the cubic; that is the operating point, not a tuning error to bound here. The
  // held level stays, since a centred split's steeper slope is taken back out of the drive.
  const int n = static_cast<int>(0.8 * kRate);
  const auto measure = [&](const NativeSynthPatch& patch, uint8_t note, double* level_db) {
    const std::vector<float> tone = render_patch(patch, note, 100, n);
    REQUIRE(speaks_at(tone, note));
    const double f = fft_fundamental(tone, static_cast<size_t>(0.5 * kRate), note_hz(note));
    *level_db = held_db(tone);
    return harmonic_db(tone, f, 2);
  };
  for (int path = 0; path < 2; ++path) {
    const NativeSynthPatch off = path == 0 ? flute_base_patch() : jet_drive_patch();
    NativeSynthPatch on = off;
    on.flute.jet_centring_per_octave = 1.2f;
    REQUIRE(render_patch(on, 60, 100, n) == render_patch(off, 60, 100, n));
    double level_off = 0.0;
    double level_on = 0.0;
    const double h2_off = measure(off, 84, &level_off);
    const double h2_on = measure(on, 84, &level_on);
    INFO("path " << path << " C6 h2/h1 " << h2_off << " -> " << h2_on << " dB, held " << level_off
                 << " -> " << level_on << " dBFS");
    // The cubic test patch's octave falls 6 dB, the jet-drive one's tens of dB.
    CHECK(h2_on < h2_off - 4.0);
    CHECK(std::fabs(level_on - level_off) < 3.0);
  }
}

TEST_CASE("flute tone-hole lattice cutoff withdraws the bore from the partials above it",
          "[midi][synth][flute]") {
  // One corner for every note. C6's twelfth (3140 Hz) sits above an 1800 Hz lattice and loses the
  // bore's regeneration on both jet paths; its octave (2093 Hz) falls only on the cubic path, since
  // the jet-drive source remakes the even harmonics from its offset every cycle and the bore's
  // passive gain at 2f0 is all the lattice can take away. C4's ladder up to h6 (1570 Hz) sits
  // below the corner and keeps its octave. The section's phase delay at f0 comes off the bore, so
  // neither note moves in pitch.
  constexpr float kCutoffHz = 1800.0f;
  const int n = static_cast<int>(0.8 * kRate);
  struct Ladder {
    double cents;
    double h2;
    double h3;
  };
  const auto measure = [&](const NativeSynthPatch& patch, uint8_t note) {
    const std::vector<float> tone = render_patch(patch, note, 100, n);
    REQUIRE(speaks_at(tone, note));
    const double f = fft_fundamental(tone, static_cast<size_t>(0.5 * kRate), note_hz(note));
    return Ladder{1200.0 * std::log2(f / note_hz(note)), harmonic_db(tone, f, 2),
                  harmonic_db(tone, f, 3)};
  };
  for (int path = 0; path < 2; ++path) {
    const NativeSynthPatch off = path == 0 ? flute_base_patch() : jet_drive_patch();
    NativeSynthPatch on = off;
    on.flute.lattice_cutoff_hz = kCutoffHz;
    const Ladder top_off = measure(off, 84);
    const Ladder top_on = measure(on, 84);
    INFO("path " << path << " C6 h2/h1 " << top_off.h2 << " -> " << top_on.h2 << " dB, h3/h1 "
                 << top_off.h3 << " -> " << top_on.h3 << " dB, f0 " << top_off.cents << " -> "
                 << top_on.cents << " c");
    CHECK(top_on.h3 < top_off.h3 - 2.0);
    if (path == 0) CHECK(top_on.h2 < top_off.h2 - 3.0);
    CHECK(std::fabs(top_on.cents - top_off.cents) < 10.0);
    const Ladder low_off = measure(off, 60);
    const Ladder low_on = measure(on, 60);
    INFO("path " << path << " C4 h2/h1 " << low_off.h2 << " -> " << low_on.h2 << " dB, f0 "
                 << low_off.cents << " -> " << low_on.cents << " c");
    if (path == 0) CHECK(std::fabs(low_on.h2 - low_off.h2) < 2.0);
    CHECK(std::fabs(low_on.cents - low_off.cents) < 10.0);
  }
}
