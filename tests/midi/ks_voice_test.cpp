/// @file ks_voice_test.cpp
/// @brief Karplus-Strong string (midi/synth/ks_voice): fractional-delay
///        tuning accuracy, decay stretching down the keyboard, pick-position
///        comb notches, velocity -> brightness, note-off damping and
///        deterministic rendering through the GM guitar/harp fallbacks.

#include "midi/synth/ks_voice.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <complex>
#include <sstream>
#include <tuple>
#include <utility>
#include <vector>

#include "core/fft.h"
#include "midi/midi_event.h"
#include "midi/synth/contact_force.h"
#include "midi/synth/gm_fallback_map.h"
#include "midi/synth/native_synth.h"
#include "midi/synth/patch_tuning.h"
#include "midi/synth/piano_resonance.h"
#include "midi/synth/pitch.h"
#include "midi/synth/synth_presets.h"
#include "midi/ump.h"
#include "support/alloc_guard.h"
#include "support/audio_fixtures.h"
#include "support/harmonic_peak.h"
#include "support/midi_render.h"
#include "util/constants.h"

namespace {

using sonare::midi::MidiEvent;
using sonare::midi::synth::gm_fallback_patch;
using sonare::midi::synth::ks_buffer_capacity;
using sonare::midi::synth::ks_slab_capacity;
using sonare::midi::synth::KsPatchParams;
using sonare::midi::synth::KsVoiceCore;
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

float rms(const std::vector<float>& buf, size_t from, size_t to) {
  double acc = 0.0;
  size_t n = 0;
  for (size_t i = from; i < to && i < buf.size(); ++i) {
    acc += static_cast<double>(buf[i]) * buf[i];
    ++n;
  }
  return n > 0 ? static_cast<float>(std::sqrt(acc / static_cast<double>(n))) : 0.0f;
}

/// Interpolated zero-crossing frequency estimate over buf[from, to). The
/// buffer is first isolated to its fundamental with eight one-pole lowpass
/// passes at @p f0_hint * 1.3 (harmonic wiggles would otherwise add spurious
/// crossings), then full cycles are counted between the first and last upward
/// crossing with linear sub-sample interpolation at both ends. The one-pole
/// phase shift is constant across the window, so it cancels in the period.
double estimate_frequency(const std::vector<float>& buf, size_t from, size_t to, double f0_hint) {
  std::vector<float> lp(buf.begin(), buf.end());
  const float alpha =
      1.0f - static_cast<float>(std::exp(-2.0 * 3.14159265358979 * f0_hint * 1.3 / kRate));
  for (int pass = 0; pass < 8; ++pass) {
    float state = 0.0f;
    for (float& s : lp) {
      state += alpha * (s - state);
      s = state;
    }
  }
  // Remove the window mean so a residual DC offset cannot hide crossings.
  double mean = 0.0;
  size_t count = 0;
  for (size_t i = from; i < to && i < lp.size(); ++i) {
    mean += lp[i];
    ++count;
  }
  if (count > 0) {
    mean /= static_cast<double>(count);
    for (size_t i = from; i < to && i < lp.size(); ++i) lp[i] -= static_cast<float>(mean);
  }
  double first = -1.0;
  double last = -1.0;
  int cycles = 0;
  for (size_t i = from + 1; i < to && i < lp.size(); ++i) {
    if (lp[i - 1] < 0.0f && lp[i] >= 0.0f) {
      const double frac = static_cast<double>(lp[i - 1]) / (static_cast<double>(lp[i - 1]) - lp[i]);
      const double t = static_cast<double>(i - 1) + frac;
      if (first < 0.0) {
        first = t;
      } else {
        last = t;
        ++cycles;
      }
    }
  }
  if (cycles < 1 || last <= first) return 0.0;
  return static_cast<double>(cycles) * kRate / (last - first);
}

using sonare::test::harmonic_power;
using sonare::test::power_spectrum;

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

/// Interpolated frequency (Hz) of the strongest spectral bin within
/// +-search_hz of target_hz (parabolic peak interpolation).
double peak_freq_near(const std::vector<double>& power, double target_hz, double search_hz) {
  const int lo = std::max(1, static_cast<int>(std::lround((target_hz - search_hz) / kRate * kFft)));
  const int hi = std::min(static_cast<int>(power.size()) - 2,
                          static_cast<int>(std::lround((target_hz + search_hz) / kRate * kFft)));
  int best = lo;
  for (int b = lo; b <= hi; ++b)
    if (power[static_cast<size_t>(b)] > power[static_cast<size_t>(best)]) best = b;
  const double ym1 = power[static_cast<size_t>(best - 1)];
  const double y0 = power[static_cast<size_t>(best)];
  const double yp1 = power[static_cast<size_t>(best + 1)];
  const double denom = ym1 - 2.0 * y0 + yp1;
  const double delta = denom != 0.0 ? 0.5 * (ym1 - yp1) / denom : 0.0;
  return (static_cast<double>(best) + delta) * kRate / kFft;
}

/// Largest detrended peak-to-peak, in dB, of harmonics 2-4 of a held note's envelopes: each
/// envelope is read every 10 ms over 16 periods and a quadratic fit taken off, so what remains
/// is the beat a second string line puts on the partial rather than the note's own decay.
double partial_am_depth_db(const std::vector<float>& x, double f0, double from_s, double to_s) {
  constexpr int kPeriods = 16;
  const size_t window = static_cast<size_t>(std::lround(kPeriods * kRate / f0));
  const size_t hop = static_cast<size_t>(kRate / 100.0);
  double worst = 0.0;
  for (int n = 2; n <= 4; ++n) {
    std::vector<double> t, db;
    const auto end = static_cast<size_t>(to_s * kRate);
    for (auto at = static_cast<size_t>(from_s * kRate); at + window <= end; at += hop) {
      // Centred time keeps the quadratic's normal equations well conditioned.
      t.push_back(static_cast<double>(at) / kRate - 0.5 * (from_s + to_s));
      const double amp = sonare::test::harmonic_peak(x, at, kPeriods, f0, n, kRate);
      db.push_back(20.0 * std::log10(std::max(1.0e-12, amp)));
    }
    // Least-squares quadratic through (t, db), solved by Cramer's rule on the normal equations.
    double s[5] = {}, r[3] = {};
    for (size_t i = 0; i < t.size(); ++i) {
      double p = 1.0;
      for (int k = 0; k < 5; ++k) {
        s[k] += p;
        if (k < 3) r[k] += p * db[i];
        p *= t[i];
      }
    }
    const double m[3][3] = {{s[0], s[1], s[2]}, {s[1], s[2], s[3]}, {s[2], s[3], s[4]}};
    auto det3 = [](const double a[3][3]) {
      return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) -
             a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
             a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    };
    const double d = det3(m);
    double c[3];
    for (int k = 0; k < 3; ++k) {
      double mk[3][3];
      for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) mk[i][j] = j == k ? r[i] : m[i][j];
      }
      c[k] = det3(mk) / d;
    }
    double lo = 1.0e30, hi = -1.0e30;
    for (size_t i = 0; i < t.size(); ++i) {
      const double e = db[i] - (c[0] + c[1] * t[i] + c[2] * t[i] * t[i]);
      lo = std::min(lo, e);
      hi = std::max(hi, e);
    }
    worst = std::max(worst, hi - lo);
  }
  return worst;
}

/// Partial AM the clavinet's held C4 may carry: its second plane at 11 c reads 5.4 dB, at
/// 0.5 c 0.4 dB, and with no second plane 0.1 dB.
constexpr double kClavAmCeilingDb = 1.5;

/// A bright filter-bypassed KS test patch.
NativeSynthPatch ks_base_patch() {
  NativeSynthPatch p;
  p.mode = SynthEngineMode::kKarplusStrong;
  p.cutoff_hz = 20000.0f;
  p.amp_env.attack_ms = 1.0f;
  p.amp_env.sustain = 1.0f;
  return p;
}

std::vector<float> render_ks_core(const KsPatchParams& params, uint8_t note, float pitch_ratio,
                                  int num_samples) {
  KsVoiceCore core;
  const int per_line = ks_buffer_capacity(kRate);
  std::vector<float> slab(static_cast<size_t>(ks_slab_capacity(kRate)), 0.0f);
  core.attach(slab.data(), per_line);
  core.start(params, kRate, note, sonare::midi::Velocity16::from7(110), 0x4B53504Bull);
  std::vector<float> out(static_cast<size_t>(num_samples));
  for (float& sample : out) sample = core.render(pitch_ratio);
  return out;
}

}  // namespace

TEST_CASE("KS rendering is deterministic", "[midi][synth][ks]") {
  const NativeSynthPatch& patch = gm_fallback_patch(0, 25);  // steel guitar (KS family)
  REQUIRE(patch.mode == SynthEngineMode::kKarplusStrong);
  const std::vector<float> first = render_patch(patch, 52, 100, 4096);
  const std::vector<float> second = render_patch(patch, 52, 100, 4096);
  float peak = 0.0f;
  for (float s : first) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak > 0.01f);
  REQUIRE(first == second);
}

TEST_CASE("KS fractional-delay tuning is accurate", "[midi][synth][ks]") {
  NativeSynthPatch patch = ks_base_patch();
  patch.ks.brightness = 0.7f;
  patch.ks.pick_position = 0.18f;
  // A4 (440 Hz) and A2 (110 Hz): the sounding fundamental must match the note
  // within 5 cents (|ratio - 1| < 0.29%).
  for (const auto& [note, expected] :
       {std::pair<uint8_t, double>{69, 440.0}, std::pair<uint8_t, double>{45, 110.0}}) {
    const std::vector<float> tone = render_patch(patch, note, 110, 48000);
    const double estimated = estimate_frequency(tone, 8000, 44000, expected);
    REQUIRE(estimated > 0.0);
    REQUIRE(std::fabs(estimated / expected - 1.0) < 0.0029);
  }
}

TEST_CASE("decay stretching: low strings ring longer", "[midi][synth][ks]") {
  NativeSynthPatch patch = ks_base_patch();
  patch.ks.decay_s = 2.0f;
  patch.ks.decay_stretch = 0.7f;
  auto decay_ratio = [](const std::vector<float>& buf) {
    const float early = rms(buf, 2000, 8000);
    const float late = rms(buf, 38400, 48000);  // 0.8-1.0 s
    return early > 0.0f ? late / early : 0.0f;
  };
  const std::vector<float> low_note = render_patch(patch, 40, 110, 48000);
  const std::vector<float> high_note = render_patch(patch, 76, 110, 48000);
  REQUIRE(decay_ratio(low_note) > 1.5f * decay_ratio(high_note));
}

TEST_CASE("a plucked string keeps its ring into the treble", "[midi][synth][ks]") {
  // The loop's loss filter is solved against two decay targets, and above about
  // f'' the second one is out of reach: the reference frequency is barely clear
  // of the fundamental, so no single pole tilts that far. What must not happen
  // then is the note paying for it — the top octave and a half of every plucked
  // program once fell to a tenth of a second of a requested three, and nothing
  // reported it, because the string still tuned, still sounded and still decayed.
  NativeSynthPatch patch = ks_base_patch();
  patch.ks.decay_s = 3.0f;
  patch.ks.decay_stretch = 0.0f;  // one target for every note, so the notes compare
  for (uint8_t note : {60, 72, 84, 96}) {
    const std::vector<float> tone = render_patch(patch, note, 110, 48000);
    const float early = rms(tone, 2400, 7200);   // 50-150 ms
    const float late = rms(tone, 38400, 48000);  // 0.8-1.0 s
    REQUIRE(early > 0.0f);
    const float fall_db = 20.0f * std::log10(late / early);
    INFO("note " << static_cast<int>(note) << " falls " << fall_db << " dB by 0.9 s");
    // A 3 s t60 is 20 dB a second; the window and the pluck's own shape put the
    // measured fall somewhat past that, and the bound sits clear of both.
    REQUIRE(fall_db > -30.0f);
  }
}

TEST_CASE("pick-position comb notches the matching harmonic", "[midi][synth][ks]") {
  // Picking at the middle of the string (0.5) puts a node at every even
  // harmonic; picking near the bridge (0.1) keeps them strong.
  NativeSynthPatch middle = ks_base_patch();
  middle.ks.brightness = 0.85f;
  middle.ks.pick_position = 0.5f;
  NativeSynthPatch bridge = middle;
  bridge.ks.pick_position = 0.1f;

  const double f0 = 220.0;
  const std::vector<float> mid_tone = render_patch(middle, 57, 110, 24000);
  const std::vector<float> bridge_tone = render_patch(bridge, 57, 110, 24000);
  const std::vector<double> mid_power = power_spectrum(mid_tone, 2048);
  const std::vector<double> bridge_power = power_spectrum(bridge_tone, 2048);

  // Second-harmonic level relative to the fundamental, per pick position.
  const double mid_h2 = harmonic_power(mid_power, f0, 2) / harmonic_power(mid_power, f0, 1);
  const double bridge_h2 =
      harmonic_power(bridge_power, f0, 2) / harmonic_power(bridge_power, f0, 1);
  REQUIRE(bridge_h2 > 8.0 * mid_h2);
}

TEST_CASE("velocity opens the excitation lowpass (brightness)", "[midi][synth][ks]") {
  NativeSynthPatch patch = ks_base_patch();
  patch.ks.vel_to_brightness = 0.8f;
  const std::vector<float> loud = render_patch(patch, 52, 127, 16000);
  const std::vector<float> soft = render_patch(patch, 52, 30, 16000);
  const double loud_high = high_band_fraction(loud, 1024, 1200.0);
  const double soft_high = high_band_fraction(soft, 1024, 1200.0);
  REQUIRE(loud_high > 1.5 * soft_high);
}

TEST_CASE("pick and excitation key tracks are off by default and quoted at A2",
          "[midi][synth][ks]") {
  const KsPatchParams defaults;
  REQUIRE(defaults.pick_position_per_octave == 0.0f);
  REQUIRE(defaults.exc_brightness_per_octave == 0.0f);

  // At the quote note (A2, 110 Hz) any slope leaves the render untouched.
  KsPatchParams tracked = defaults;
  tracked.pick_position = 0.3f;
  tracked.pick_position_per_octave = 2.5f;
  tracked.exc_brightness_per_octave = 1.5f;
  KsPatchParams flat = tracked;
  flat.pick_position_per_octave = 0.0f;
  flat.exc_brightness_per_octave = 0.0f;
  REQUIRE(render_ks_core(tracked, 45, 1.0f, 12000) == render_ks_core(flat, 45, 1.0f, 12000));
  REQUIRE(render_ks_core(tracked, 57, 1.0f, 12000) != render_ks_core(flat, 57, 1.0f, 12000));
}

TEST_CASE("pick key track moves the pluck toward the midpoint up the compass",
          "[midi][synth][ks]") {
  // Quoted at 0.25 on A2, one octave of slope puts A3's pluck at the midpoint (h2 notched),
  // where a flat law keeps it at a quarter (h4 notched, h2 at its strongest).
  KsPatchParams flat;
  flat.brightness = 0.85f;
  flat.hf_decay_s = 2.0f;
  flat.pick_position = 0.25f;
  KsPatchParams tracked = flat;
  tracked.pick_position_per_octave = 1.0f;

  const double f0 = 220.0;
  const std::vector<double> flat_power =
      power_spectrum(render_ks_core(flat, 57, 1.0f, 24000), 2048);
  const std::vector<double> tracked_power =
      power_spectrum(render_ks_core(tracked, 57, 1.0f, 24000), 2048);
  const auto ratio = [&](const std::vector<double>& p, int n) {
    return harmonic_power(p, f0, n) / harmonic_power(p, f0, 1);
  };
  REQUIRE(ratio(flat_power, 2) > 8.0 * ratio(tracked_power, 2));
  REQUIRE(ratio(tracked_power, 4) < ratio(tracked_power, 3));

  // The position is capped at the midpoint: further up it stays there.
  KsPatchParams steep = tracked;
  steep.pick_position_per_octave = 3.0f;
  REQUIRE(render_ks_core(steep, 69, 1.0f, 12000) == render_ks_core(tracked, 69, 1.0f, 12000));
}

TEST_CASE("excitation key track darkens the bass and brightens the treble", "[midi][synth][ks]") {
  KsPatchParams flat;
  flat.exc_brightness = 0.6f;
  flat.hf_decay_s = 2.0f;
  KsPatchParams tracked = flat;
  tracked.exc_brightness_per_octave = 1.0f;

  // Above the A2 quote the corner rises with the note, below it falls.
  const double treble_flat = high_band_fraction(render_ks_core(flat, 69, 1.0f, 12000), 0, 4000.0);
  const double treble_tracked =
      high_band_fraction(render_ks_core(tracked, 69, 1.0f, 12000), 0, 4000.0);
  REQUIRE(treble_tracked > 2.0 * treble_flat);
  const double bass_flat = high_band_fraction(render_ks_core(flat, 33, 1.0f, 12000), 0, 1000.0);
  const double bass_tracked =
      high_band_fraction(render_ks_core(tracked, 33, 1.0f, 12000), 0, 1000.0);
  REQUIRE(bass_tracked < 0.7 * bass_flat);
}

TEST_CASE("note-off damps the string", "[midi][synth][ks]") {
  NativeSynthPatch patch = ks_base_patch();
  patch.ks.decay_s = 6.0f;
  patch.ks.release_damp_s = 0.05f;
  patch.amp_env.release_ms = 400.0f;
  // Same note, held vs released at 0.25 s; compare the 0.6-0.8 s window.
  const std::vector<float> held = render_patch(patch, 52, 110, 38400);
  const std::vector<float> damped = render_patch(patch, 52, 110, 38400, /*note_off_at=*/12000);
  const float held_late = rms(held, 28800, 38400);
  const float damped_late = rms(damped, 28800, 38400);
  REQUIRE(held_late > 0.0f);
  REQUIRE(damped_late < 0.1f * held_late);
}

TEST_CASE("KS audio path is allocation-free", "[midi][synth][ks]") {
  NativeSynthConfig cfg;
  cfg.patch = ks_base_patch();
  NativeSynth synth(cfg);
  synth.prepare(kRate, 256);

  std::vector<float> left(256, 0.0f);
  std::vector<float> right(256, 0.0f);
  float* chans[2] = {left.data(), right.data()};
  {
    sonare::test::AllocationGuard guard;
    synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 40, 100)));
    synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 52, 100)));
    synth.process(chans, 2, 256);
    synth.on_event(0, event(sonare::midi::make_midi1_note_off(0, 0, 40, 0)));
    synth.process(chans, 2, 256);
    REQUIRE(guard.count() == 0);
  }
}

TEST_CASE("bass presets are voiced Karplus-Strong strings", "[midi][synth][ks]") {
  using sonare::midi::synth::find_synth_preset;
  // Low E on a 4-string bass (E2 = MIDI 40, 82.41 Hz) exercises the long delay
  // line: every bass voicing must be a KS string, stay bounded and non-silent.
  for (const char* name : {"bassAcoustic", "bassFingered", "bassPicked", "bassFretless"}) {
    const auto* preset = find_synth_preset(name);
    REQUIRE(preset != nullptr);
    const NativeSynthPatch& patch = preset->config.patch;
    REQUIRE(patch.mode == SynthEngineMode::kKarplusStrong);
    const std::vector<float> tone = render_patch(patch, 40, 100, 48000);
    float peak = 0.0f;
    for (float s : tone) peak = std::max(peak, std::fabs(s));
    REQUIRE(peak > 0.01f);
    REQUIRE(peak < 2.0f);  // bounded, not diverging
  }
  // Pitch sanity on the clean electric voicing (no body colouration to bias the
  // fundamental estimate): E2 within 10 cents.
  const std::vector<float> fingered =
      render_patch(find_synth_preset("bassFingered")->config.patch, 40, 100, 48000);
  const double estimated = estimate_frequency(fingered, 8000, 44000, 82.4069);
  REQUIRE(estimated > 0.0);
  REQUIRE(std::fabs(estimated / 82.4069 - 1.0) < 0.0058);
}

TEST_CASE("GM bass programs 32-37 resolve to Karplus-Strong strings", "[midi][synth][ks]") {
  for (uint8_t program : {32, 33, 34, 35, 36, 37}) {
    REQUIRE(gm_fallback_patch(0, program).mode == SynthEngineMode::kKarplusStrong);
  }
  // The slap programs engage the fret-slap limiter; the plucked members do not.
  REQUIRE(gm_fallback_patch(0, 36).ks.slap > 0.0f);
  REQUIRE(gm_fallback_patch(0, 33).ks.slap == 0.0f);
  // The sustained members carry the two-polarization beat; the percussive slap
  // keeps it off.
  REQUIRE(gm_fallback_patch(0, 33).ks.polarization > 0.0f);
  REQUIRE(gm_fallback_patch(0, 36).ks.polarization == 0.0f);
  // Synth Bass (38-39) keeps the subtractive family voicing by design.
  REQUIRE(gm_fallback_patch(0, 38).mode == SynthEngineMode::kSubtractive);
}

TEST_CASE("two-polarization coupling engages, stays bounded, off by default", "[midi][synth][ks]") {
  NativeSynthPatch base = ks_base_patch();
  base.ks.decay_s = 5.0f;
  base.ks.brightness = 0.5f;
  base.gain = 0.8f;
  NativeSynthPatch on = base;
  on.ks.polarization = 0.6f;
  const std::vector<float> off_tone = render_patch(base, 40, 110, 48000);  // 1 s, pol == 0
  const std::vector<float> on_tone = render_patch(on, 40, 110, 48000);
  // The detuned second plane reshapes the tone, yet the added feedback loop
  // stays bounded and the string is still ringing after one second.
  REQUIRE(on_tone != off_tone);
  float peak = 0.0f;
  for (float s : on_tone) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak > 0.01f);
  REQUIRE(peak < 2.0f);
  REQUIRE(rms(on_tone, 40000, 48000) > 1.0e-4f);
}

TEST_CASE("the clavinet's held partials carry no polarization beat", "[midi][synth][ks]") {
  // A second plane mistuned by cents beats on every partial; one string splits by well under one.
  const NativeSynthPatch& clav = gm_fallback_patch(0, 7);
  REQUIRE(clav.mode == SynthEngineMode::kKarplusStrong);
  REQUIRE(clav.ks.polarization > 0.0f);
  constexpr uint8_t kNote = 60;
  const std::vector<float> tone = render_patch(clav, kNote, 80, static_cast<int>(1.5 * kRate));
  const double depth = partial_am_depth_db(tone, sonare::midi::synth::note_to_hz(kNote), 0.1, 1.5);
  CAPTURE(depth);
  CHECK(depth < kClavAmCeilingDb);
}

TEST_CASE("the second plane stays inside its span at either end of its detune range",
          "[midi][synth][ks]") {
  // With the 4' line off its span is unused, so a sentinel there and past the slab sees any
  // write the second plane makes beyond its own span, lengthened (-50 c) or shortened (+50 c).
  constexpr float kSentinel = 12345.0f;
  for (const double rate : {44100.0, 48000.0}) {
    const int per_line = ks_buffer_capacity(rate);
    for (const float detune : {-50.0f, 50.0f}) {
      for (const uint8_t note : {0, 15, 16, 21, 28, 108}) {
        CAPTURE(rate, detune, note);
        KsPatchParams params;
        params.polarization = 1.0f;
        params.pol_detune_cents = detune;
        std::vector<float> slab(static_cast<size_t>(ks_slab_capacity(rate)) + 64, 0.0f);
        std::fill(slab.begin() + 2 * per_line, slab.end(), kSentinel);
        KsVoiceCore core;
        core.attach(slab.data(), per_line);
        core.start(params, rate, note, sonare::midi::Velocity16::from7(110), 0x4B53504Bull);
        bool finite = true;
        for (int i = 0; i < static_cast<int>(0.25 * rate); ++i) {
          finite = finite && std::isfinite(core.render(1.0f));
        }
        CHECK(finite);
        CHECK(std::all_of(slab.begin() + 2 * per_line, slab.end(),
                          [](float v) { return v == kSentinel; }));
      }
    }
  }
}

TEST_CASE("bridge coupling engages, stays bounded, off by default", "[midi][synth][ks]") {
  NativeSynthPatch base = ks_base_patch();
  base.ks.decay_s = 5.0f;
  base.ks.brightness = 0.5f;
  base.gain = 0.8f;
  base.ks.polarization = 0.6f;  // the second plane is present in every variant
  NativeSynthPatch coupled = base;
  coupled.ks.body_coupling = 0.8f;
  const std::vector<float> off_tone = render_patch(base, 40, 110, 48000);  // body_coupling == 0
  const std::vector<float> on_tone = render_patch(coupled, 40, 110, 48000);
  // body_coupling == 0 must leave the summed-polarization path bit-identical.
  const std::vector<float> off_again = render_patch(base, 40, 110, 48000);
  REQUIRE(off_tone == off_again);
  // The bridge trades energy between the planes, so the tone changes, yet the
  // coupled 2x2 loop stays inside the unit circle (bounded) and keeps ringing.
  REQUIRE(on_tone != off_tone);
  float peak = 0.0f;
  for (float s : on_tone) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak > 0.01f);
  REQUIRE(peak < 2.0f);
  REQUIRE(rms(on_tone, 40000, 48000) > 1.0e-4f);
}

TEST_CASE("bridge coupling exchanges both string planes at the same sample", "[midi][synth][ks]") {
  // At A4 and 44 kHz the vertical loop delay is 99 samples. Normalize the
  // calculated period so float note-frequency roundoff cannot move its first
  // return across the integer boundary. The horizontal line keeps its normal
  // detune and loss-pole phase delay.
  constexpr double kRate = 44000.0;
  const int kPerLine = ks_buffer_capacity(kRate);
  constexpr uint8_t kNote = 69;
  constexpr uint64_t kSeed = 0x4B534252u;
  const float period = static_cast<float>(kRate) / sonare::midi::synth::note_to_hz(kNote);
  const float pitch_ratio = period / 100.0f;
  KsPatchParams independent;
  independent.brightness = 1.0f;
  independent.decay_s = 0.5f;
  independent.hf_decay_s = 0.0f;
  independent.polarization = 0.6f;
  independent.pol_detune_cents = sonare::midi::synth::kKsPolDetuneCents;

  KsPatchParams coupled = independent;
  coupled.body_coupling = 1.0f;
  std::vector<float> independent_slab(static_cast<size_t>(ks_slab_capacity(kRate)), 0.0f);
  std::vector<float> coupled_slab(static_cast<size_t>(ks_slab_capacity(kRate)), 0.0f);
  KsVoiceCore independent_core;
  KsVoiceCore coupled_core;
  independent_core.attach(independent_slab.data(), kPerLine);
  coupled_core.attach(coupled_slab.data(), kPerLine);
  independent_core.start(independent, kRate, kNote, sonare::midi::Velocity16::from7(110), kSeed);
  coupled_core.start(coupled, kRate, kNote, sonare::midi::Velocity16::from7(110), kSeed);

  for (int frame = 0; frame <= 100; ++frame) {
    static_cast<void>(independent_core.render(pitch_ratio));
    static_cast<void>(coupled_core.render(pitch_ratio));
    const auto index = static_cast<size_t>(kPerLine + frame);
    const float delta = std::fabs(coupled_slab[index] - independent_slab[index]);
    if (frame == 99) {
      // The delayed first sample has returned to the vertical line, but the
      // horizontal input must use the state from before this frame's commit.
      REQUIRE(delta < 1.0e-7f);
    } else if (frame == 100) {
      // The prior frame's vertical output now crosses the bridge into the
      // horizontal line, after both lines have advanced once.
      REQUIRE(delta > 1.0e-6f);
    }
  }
}

TEST_CASE("bridge coupling stays bounded at the near-degenerate detune across the keyboard",
          "[midi][synth][ks]") {
  // Long t60 low notes push both loop gains close to 1; with the ~11-cent detune
  // the 2x2 system is near-degenerate, the worst case for the eigenvalue bound.
  NativeSynthPatch p = ks_base_patch();
  p.ks.decay_s = 8.0f;
  p.ks.decay_stretch = 0.8f;
  p.ks.brightness = 0.7f;
  p.ks.polarization = 0.9f;
  p.ks.body_coupling = 1.0f;
  p.gain = 0.9f;
  for (uint8_t note : {28, 40, 52, 64, 76, 88}) {
    const std::vector<float> tone = render_patch(p, note, 120, 48000);
    float peak = 0.0f;
    for (float s : tone) peak = std::max(peak, std::fabs(s));
    REQUIRE(peak > 0.01f);
    REQUIRE(peak < 4.0f);  // eigenvalue-bounded: no runaway even fully coupled
  }
}

TEST_CASE("shipped steel guitar never grows on a held treble note", "[midi][synth][ks]") {
  // GM 25 couples its two planes through the bridge with a tilted loop filter,
  // whose sub-fundamental gain sits above the decay target. The runaway parks at
  // DC, where the host's DC blocker hides it, so the loop is read directly.
  const NativeSynthPatch& steel = gm_fallback_patch(0, 25);
  REQUIRE(steel.ks.body_coupling > 0.0f);
  REQUIRE(steel.ks.polarization > 0.0f);
  constexpr size_t kSeconds = 30;
  const size_t sr = static_cast<size_t>(kRate);
  const auto window_peak = [](const std::vector<float>& x, size_t from, size_t to) {
    float m = 0.0f;
    for (size_t i = from; i < to && i < x.size(); ++i) m = std::max(m, std::fabs(x[i]));
    return m;
  };
  std::vector<float> slab(static_cast<size_t>(sonare::midi::synth::ks_slab_capacity(kRate)));
  for (uint8_t note = 76; note <= 100; note += 8) {
    sonare::midi::synth::KsVoiceCore core;
    core.attach(slab.data(), sonare::midi::synth::ks_buffer_capacity(kRate));
    core.start(steel.ks, kRate, note, sonare::midi::Velocity16::from7(100), 0x25u + note);
    std::vector<float> tone(kSeconds * sr);
    for (float& s : tone) s = core.render(1.0f);
    const float early = window_peak(tone, sr / 2, 3 * sr / 2);
    const float late = window_peak(tone, (kSeconds - 1) * sr, kSeconds * sr);
    INFO("note " << static_cast<int>(note) << " early peak " << early << " late peak " << late);
    REQUIRE(std::isfinite(late));
    REQUIRE(early > 1.0e-4f);  // non-vacuity: the note sounded
    REQUIRE(late <= early);
  }
}

TEST_CASE("sympathetic bank rings, stays bounded, off by default", "[midi][synth][ks]") {
  NativeSynthPatch dry = ks_base_patch();
  dry.ks.decay_s = 3.0f;
  dry.gain = 0.7f;
  NativeSynthPatch halo = dry;
  halo.ks.sympathetic = true;
  // E4 (MIDI 64) is a standard-tuning open string, so the note's partials line
  // up with the shared bank modes and drive the sound halo.
  const std::vector<float> dry_tone = render_patch(dry, 64, 110, 48000);
  const std::vector<float> halo_tone = render_patch(halo, 64, 110, 48000);
  const std::vector<float> halo_again = render_patch(halo, 64, 110, 48000);
  // The halo reshapes the tone deterministically and adds ringing energy, yet
  // the shared bank is a weak, unity-peak-normalized coupling so it stays bounded.
  REQUIRE(halo_tone != dry_tone);
  REQUIRE(halo_tone == halo_again);
  float peak = 0.0f;
  for (float s : halo_tone) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak > 0.01f);
  REQUIRE(peak < 2.0f);
  // The sympathetic strings ring behind the note: total energy with the halo on
  // exceeds the plain string alone.
  REQUIRE(rms(halo_tone, 0, 48000) > rms(dry_tone, 0, 48000));
}

TEST_CASE("sympathetic bank is off by default and does not perturb plain KS voicings",
          "[midi][synth][ks]") {
  // A patch that does not opt into the sympathetic bank renders on the original
  // path. The base patch and the bass voicings (which keep the halo off) are
  // representative; they render deterministically without the shared bank.
  NativeSynthPatch plain = ks_base_patch();
  REQUIRE(plain.ks.sympathetic == false);
  REQUIRE(gm_fallback_patch(0, 33).ks.sympathetic == false);  // electric bass, unchanged
  const std::vector<float> a = render_patch(plain, 52, 100, 8192);
  const std::vector<float> b = render_patch(plain, 52, 100, 8192);
  REQUIRE(a == b);
}

TEST_CASE("activated guitar presets engage the dedicated physics and stay bounded",
          "[midi][synth][ks]") {
  using sonare::midi::synth::find_synth_preset;
  // classical-guitar: the sympathetic halo, coupled polarization and physical
  // finger pluck, but no dispersion (nylon plain strings are not inharmonic).
  const auto* classical = find_synth_preset("classicalGuitar");
  REQUIRE(classical != nullptr);
  REQUIRE(classical->config.patch.ks.sympathetic == true);
  REQUIRE(classical->config.patch.ks.body_coupling > 0.0f);
  REQUIRE(classical->config.patch.ks.polarization > 0.0f);
  REQUIRE(classical->config.patch.ks.pluck_style > 0.0f);
  REQUIRE(classical->config.patch.ks.dispersion == 0.0f);
  // steel-guitar adds the steel dispersion and keeps the halo; the electric
  // guitar swaps the halo for the magnetic pickup.
  const auto* steel = find_synth_preset("steelGuitar");
  REQUIRE(steel != nullptr);
  REQUIRE(steel->config.patch.ks.dispersion > 0.0f);
  REQUIRE(steel->config.patch.ks.sympathetic == true);
  const auto* electric = find_synth_preset("electricGuitar");
  REQUIRE(electric != nullptr);
  REQUIRE(electric->config.patch.ks.pickup_pos > 0.0f);
  REQUIRE(electric->config.patch.ks.sympathetic == false);
  // With every plane engaged at once (coupled double-decay + halo + physical
  // pluck + tension) the standalone instrument stays bounded, audible and in
  // tune: A4 within ~14 cents.
  const std::vector<float> tone = render_patch(classical->config.patch, 69, 100, 48000);
  float peak = 0.0f;
  for (float s : tone) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak > 0.01f);
  REQUIRE(peak < 2.0f);
  const double f0 = estimate_frequency(tone, 8000, 44000, 440.0);
  REQUIRE(std::fabs(f0 / 440.0 - 1.0) < 0.008);
}

TEST_CASE("sympathetic halo extends the reported tail", "[midi][synth][ks]") {
  NativeSynthConfig dry_cfg;
  dry_cfg.patch = ks_base_patch();
  NativeSynth dry(dry_cfg);
  dry.prepare(kRate, 256);

  NativeSynthConfig halo_cfg;
  halo_cfg.patch = ks_base_patch();
  halo_cfg.patch.ks.sympathetic = true;
  NativeSynth halo(halo_cfg);
  halo.prepare(kRate, 256);

  // The ringing bank must lengthen tail_samples() so a bounce keeps the halo.
  REQUIRE(halo.tail_samples() > dry.tail_samples());
}

TEST_CASE("physical pluck reshapes the attack and stays off by default", "[midi][synth][ks]") {
  NativeSynthPatch noise = ks_base_patch();
  noise.ks.brightness = 0.6f;
  noise.ks.exc_brightness = 0.85f;
  noise.gain = 0.8f;
  NativeSynthPatch pluck = noise;
  pluck.ks.pluck_style = 1.0f;
  pluck.ks.nail = 0.5f;
  const std::vector<float> noise_tone = render_patch(noise, 52, 110, 24000);  // pluck_style == 0
  const std::vector<float> pluck_tone = render_patch(pluck, 52, 110, 24000);
  const std::vector<float> pluck_again = render_patch(pluck, 52, 110, 24000);
  // The deterministic pluck doublet replaces the noisy attack, deterministically,
  // yet the string stays bounded and rings.
  REQUIRE(pluck_tone != noise_tone);
  REQUIRE(pluck_tone == pluck_again);
  float peak = 0.0f;
  for (float s : pluck_tone) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak > 0.01f);
  REQUIRE(peak < 2.0f);
}

TEST_CASE("odd physical pluck doublets have zero signed area", "[midi][synth][ks]") {
  // At 44.1 kHz the 100-sample A4 excitation gives a 71-sample doublet at
  // nail=.25. Its unmatched centre must not leave a DC impulse. At 48 kHz the
  // same width law is exercised across a second rate.
  for (const double rate : {44100.0, 48000.0}) {
    KsPatchParams params;
    params.brightness = 1.0f;
    params.decay_s = 0.5f;
    params.hf_decay_s = 0.0f;
    params.pick_position = 0.0f;
    params.exc_brightness = 1.0f;
    params.vel_to_brightness = 0.0f;
    params.pluck_style = 1.0f;
    params.nail = 0.25f;

    const int per_line = ks_buffer_capacity(rate);
    std::vector<float> slab(static_cast<size_t>(ks_slab_capacity(rate)), 0.0f);
    KsVoiceCore core;
    core.attach(slab.data(), per_line);
    core.start(params, rate, 69, sonare::midi::Velocity16::from7(110), 0x4B53504Bull);
    for (int frame = 0; frame < 99; ++frame) {
      static_cast<void>(core.render(1.0f));
    }

    double signed_area = 0.0;
    for (int frame = 0; frame < 99; ++frame) {
      signed_area += slab[static_cast<size_t>(frame)];
    }
    INFO("sample rate " << rate);
    REQUIRE(std::fabs(signed_area) < 1.0e-5);
  }
}

TEST_CASE("nail/pick pluck is brighter than a fingertip", "[midi][synth][ks]") {
  // Same physical pluck, opposite edge: the nail/pick releases through a narrow,
  // bright lobe; the fingertip through a wide, round one. Measured over the
  // attack, the nail keeps more high-frequency energy.
  NativeSynthPatch flesh = ks_base_patch();
  flesh.ks.brightness = 0.7f;
  flesh.ks.exc_brightness = 0.9f;
  flesh.ks.pluck_style = 1.0f;
  flesh.ks.nail = 0.0f;  // fingertip: wide/round lobe
  NativeSynthPatch nail = flesh;
  nail.ks.nail = 1.0f;  // nail/pick: narrow/bright lobe
  const std::vector<float> flesh_tone = render_patch(flesh, 52, 110, 24000);
  const std::vector<float> nail_tone = render_patch(nail, 52, 110, 24000);
  REQUIRE(high_band_fraction(nail_tone, 1024, 1500.0) >
          high_band_fraction(flesh_tone, 1024, 1500.0));
}

TEST_CASE("magnetic pickup colours the output and stays off by default", "[midi][synth][ks]") {
  NativeSynthPatch clean = ks_base_patch();
  clean.ks.brightness = 0.7f;
  clean.ks.decay_s = 4.0f;
  clean.gain = 0.7f;
  NativeSynthPatch pickup = clean;
  pickup.ks.pickup_pos = 0.15f;
  const std::vector<float> off_tone = render_patch(clean, 45, 110, 24000);  // pickup_pos == 0
  const std::vector<float> on_tone = render_patch(pickup, 45, 110, 24000);
  const std::vector<float> on_again = render_patch(pickup, 45, 110, 24000);
  // The pickup combs and shapes the output deterministically, staying bounded.
  REQUIRE(on_tone != off_tone);
  REQUIRE(on_tone == on_again);
  float peak = 0.0f;
  for (float s : on_tone) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak > 0.01f);
  REQUIRE(peak < 2.0f);
}

TEST_CASE("pickup position places a comb node on the matching harmonic", "[midi][synth][ks]") {
  // A pickup at 1/4 of the string senses a node of the 4th harmonic, so the
  // output comb notches it. Measured against the (boosted) 2nd harmonic, the
  // 4th collapses relative to the plain string.
  NativeSynthPatch plain = ks_base_patch();
  plain.ks.brightness = 0.85f;
  plain.ks.pick_position = 0.12f;  // keep every harmonic present to be notched
  NativeSynthPatch pickup = plain;
  pickup.ks.pickup_pos = 0.25f;
  const double f0 = 110.0;  // A2
  const std::vector<float> plain_tone = render_patch(plain, 45, 110, 24000);
  const std::vector<float> pickup_tone = render_patch(pickup, 45, 110, 24000);
  const std::vector<double> plain_power = power_spectrum(plain_tone, 2048);
  const std::vector<double> pickup_power = power_spectrum(pickup_tone, 2048);
  const double plain_h4 = harmonic_power(plain_power, f0, 4) / harmonic_power(plain_power, f0, 2);
  const double pickup_h4 =
      harmonic_power(pickup_power, f0, 4) / harmonic_power(pickup_power, f0, 2);
  REQUIRE(pickup_h4 < 0.25 * plain_h4);
}

TEST_CASE("magnetic pickup comb follows a bent string", "[midi][synth][ks]") {
  // The pickup is at a quarter-string position, so its fourth harmonic is a
  // node. The node must move with the propagating string period when pitch
  // bend changes the loop ratio; a fixed note-on tap leaves the notch behind.
  KsPatchParams plain;
  plain.brightness = 0.85f;
  plain.decay_s = 4.0f;
  plain.pick_position = 0.12f;  // leave the harmonics present in the pluck
  KsPatchParams pickup = plain;
  pickup.pickup_pos = 0.25f;

  constexpr uint8_t kNote = 45;  // A2 = 110 Hz
  constexpr double kF0 = 110.0;
  const float ratios[] = {1.35f, 0.72f};  // positive and downward bends
  for (const float ratio : ratios) {
    const std::vector<float> dry = render_ks_core(plain, kNote, ratio, 24000);
    const std::vector<float> sensed = render_ks_core(pickup, kNote, ratio, 24000);
    const std::vector<double> dry_power = power_spectrum(dry, 2048);
    const std::vector<double> sensed_power = power_spectrum(sensed, 2048);
    const double bent_f0 = kF0 * ratio;
    const double dry_h4 = harmonic_power(dry_power, bent_f0, 4);
    const double sensed_h4 = harmonic_power(sensed_power, bent_f0, 4);
    const double dry_h2 = harmonic_power(dry_power, bent_f0, 2);
    const double sensed_h2 = harmonic_power(sensed_power, bent_f0, 2);
    REQUIRE(dry_h4 > 1.0e-8);
    REQUIRE(dry_h2 > 1.0e-8);
    REQUIRE(sensed_h2 > 1.0e-8);
    INFO("ratio " << ratio << " dry h4/h2 " << dry_h4 / dry_h2 << " pickup h4/h2 "
                  << sensed_h4 / sensed_h2);
    CHECK(sensed_h4 / sensed_h2 < 0.30 * (dry_h4 / dry_h2));
  }
}

TEST_CASE("a pickup near the string's end leaves no trough across the register",
          "[midi][synth][ks]") {
  // The comb's delay is a fraction of the period, so its cut follows the harmonics at every
  // pitch. Placed against the nominal period rather than the loop's own read, it lost the
  // delay the loss filter and dispersion carry, by an amount that varies with the note.
  KsPatchParams plain;
  plain.brightness = 0.8f;
  plain.decay_s = 6.0f;
  plain.pick_position = 0.1f;
  plain.dispersion = 0.3f;
  plain.hf_decay_s = 1.5f;
  KsPatchParams pickup = plain;
  pickup.pickup_pos = 0.03f;

  const auto energy = [](const std::vector<float>& x) {
    double sum = 0.0;
    for (const float v : x) sum += static_cast<double>(v) * v;
    return sum;
  };
  // The cost may drift with register as the string's own spectrum does; what the misplaced
  // tap made was a trough, a run of notes far under the ones on either side of it.
  double lowest_below = 1.0e30;
  double worst_recovery = 0.0;
  std::ostringstream per_note;
  for (uint8_t note = 44; note <= 84; note += 2) {
    const double cost_db = 10.0 * std::log10(energy(render_ks_core(pickup, note, 1.0f, 16000)) /
                                             energy(render_ks_core(plain, note, 1.0f, 16000)));
    per_note << " n" << int{note} << " " << cost_db;
    worst_recovery = std::max(worst_recovery, cost_db - lowest_below);
    lowest_below = std::min(lowest_below, cost_db);
  }
  INFO("level of the pickup against none (dB):" << per_note.str());
  CHECK(worst_recovery < 1.5);
}

TEST_CASE("steel dispersion stretches the partials and stays off by default", "[midi][synth][ks]") {
  NativeSynthPatch nylon = ks_base_patch();
  nylon.ks.brightness = 0.85f;
  nylon.ks.pick_position = 0.1f;  // keep the upper partials strong
  nylon.gain = 0.7f;
  NativeSynthPatch steel = nylon;
  steel.ks.dispersion = 1.0f;
  const std::vector<float> nylon_tone = render_patch(nylon, 69, 110, 48000);  // A4, dispersion == 0
  const std::vector<float> steel_tone = render_patch(steel, 69, 110, 48000);
  const std::vector<float> steel_again = render_patch(steel, 69, 110, 48000);
  // Dispersion reshapes the tone deterministically and stays bounded.
  REQUIRE(steel_tone != nylon_tone);
  REQUIRE(steel_tone == steel_again);
  float peak = 0.0f;
  for (float s : steel_tone) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak > 0.01f);
  REQUIRE(peak < 2.0f);
  // The fundamental tuning is preserved (the allpass phase delay is compensated
  // in the loop length): A4 within ~10 cents.
  const double f0 = estimate_frequency(steel_tone, 8000, 44000, 440.0);
  REQUIRE(std::fabs(f0 / 440.0 - 1.0) < 0.006);
  // A high partial is stretched sharp: the 14th partial sits above 14*f0, and
  // above where the harmonic (nylon) string places it.
  const std::vector<double> nylon_power = power_spectrum(nylon_tone, 2048);
  const std::vector<double> steel_power = power_spectrum(steel_tone, 2048);
  const double nylon_p14 = peak_freq_near(nylon_power, 14.0 * 440.0, 90.0);
  const double steel_p14 = peak_freq_near(steel_power, 14.0 * 440.0, 90.0);
  REQUIRE(steel_p14 > 14.0 * 440.0);
  REQUIRE(steel_p14 > nylon_p14 + 10.0);
}

TEST_CASE("tension modulation bends the attack sharp then relaxes, off by default",
          "[midi][synth][ks]") {
  NativeSynthPatch linear = ks_base_patch();
  linear.ks.brightness = 0.7f;
  linear.ks.decay_s = 4.0f;
  linear.gain = 0.7f;
  NativeSynthPatch tension = linear;
  tension.ks.tension_mod = 1.0f;
  const std::vector<float> flat = render_patch(linear, 45, 127, 48000);  // A2, tension == 0
  const std::vector<float> bent = render_patch(tension, 45, 127, 48000);
  const std::vector<float> bent_again = render_patch(tension, 45, 127, 48000);
  // The attack starts sharp and relaxes, so the tone differs deterministically
  // and stays bounded.
  REQUIRE(bent != flat);
  REQUIRE(bent == bent_again);
  float peak = 0.0f;
  for (float s : bent) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak > 0.01f);
  REQUIRE(peak < 2.0f);
  // Past the excitation burst the pitch sits sharp of A2 and glides down; by the
  // steady state it has relaxed back to the note. The rise stays bounded by the
  // explicit cents clamp so the attack never glitches.
  const double early = estimate_frequency(bent, 800, 3000, 110.0);
  const double late = estimate_frequency(bent, 30000, 46000, 110.0);
  REQUIRE(early > 110.0);                         // starts sharp
  REQUIRE(early > late * 1.004);                  // an audible downward glide
  REQUIRE(early < 110.0 * 1.06);                  // bounded by the explicit cents clamp
  REQUIRE(std::fabs(late / 110.0 - 1.0) < 0.01);  // relaxes to the note
}

TEST_CASE("fret-slap engages the displacement limiter and stays off by default",
          "[midi][synth][ks]") {
  NativeSynthPatch base = ks_base_patch();
  base.ks.brightness = 0.6f;
  base.ks.pick_position = 0.1f;
  base.ks.exc_brightness = 0.9f;
  base.gain = 0.9f;
  NativeSynthPatch on = base;
  on.ks.slap = 0.85f;
  const std::vector<float> off_tone = render_patch(base, 40, 127, 24000);  // slap == 0
  const std::vector<float> on_tone = render_patch(on, 40, 127, 24000);
  auto peak_of = [](const std::vector<float>& buf) {
    float p = 0.0f;
    for (float s : buf) p = std::max(p, std::fabs(s));
    return p;
  };
  // The fret-contact limiter engages (the tone differs from the plain string)
  // and clamps the string's over-travel, so the slap voicing peaks below the
  // unlimited string and stays bounded.
  REQUIRE(on_tone != off_tone);
  REQUIRE(peak_of(on_tone) < peak_of(off_tone));
  REQUIRE(peak_of(on_tone) > 0.01f);
  REQUIRE(peak_of(on_tone) < 2.0f);
}

TEST_CASE("picked bass is brighter than fingered", "[midi][synth][ks]") {
  using sonare::midi::synth::find_synth_preset;
  // Picking near the bridge with an open excitation lowpass keeps more upper
  // harmonics than the rounder fingerstyle voicing.
  const std::vector<float> picked =
      render_patch(find_synth_preset("bassPicked")->config.patch, 40, 100, 24000);
  const std::vector<float> fingered =
      render_patch(find_synth_preset("bassFingered")->config.patch, 40, 100, 24000);
  REQUIRE(high_band_fraction(picked, 2048, 800.0) > high_band_fraction(fingered, 2048, 800.0));
}

TEST_CASE("GM harp fallback is a stretched KS string", "[midi][synth][ks]") {
  const NativeSynthPatch& harp = gm_fallback_patch(0, 46);
  REQUIRE(harp.mode == SynthEngineMode::kKarplusStrong);
  const std::vector<float> tone = render_patch(harp, 60, 100, 24000);
  float peak = 0.0f;
  for (float s : tone) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak > 0.01f);
  // Pitch sanity on the fallback patch too (C4 = 261.63 Hz).
  const double estimated = estimate_frequency(tone, 4000, 20000, 261.6256);
  REQUIRE(std::fabs(estimated / 261.6256 - 1.0) < 0.005);
}

TEST_CASE("a touched node halves the string and takes the fundamental with it",
          "[midi][synth][ks]") {
  NativeSynthPatch open = ks_base_patch();
  open.ks.decay_s = 3.0f;
  open.gain = 0.8f;
  // 0 and 1 both mean an untouched string: the same render, to the sample.
  NativeSynthPatch first_mode = open;
  first_mode.ks.harmonic_node = 1.0f;
  REQUIRE(render_patch(first_mode, 52, 110, 24000) == render_patch(open, 52, 110, 24000));

  NativeSynthPatch touched = open;
  touched.ks.harmonic_node = 2.0f;
  const std::vector<float> tone = render_patch(touched, 52, 110, 24000);
  // E3 fingered; a node at half the string sounds E4 an octave above it.
  const double e3 = 164.8138;
  REQUIRE(std::fabs(estimate_frequency(tone, 4000, 20000, 2.0 * e3) / (2.0 * e3) - 1.0) < 0.006);
  // The modes without a node at the touch are gone, not merely quieter: E3
  // itself sits below the surviving octave by far more than the open string's
  // own second harmonic sits below its first.
  const std::vector<double> power = power_spectrum(tone, 4000);
  const std::vector<double> open_power = power_spectrum(render_patch(open, 52, 110, 24000), 4000);
  const double killed = harmonic_power(power, e3, 1) / harmonic_power(power, e3, 2);
  const double kept = harmonic_power(open_power, e3, 2) / harmonic_power(open_power, e3, 1);
  REQUIRE(killed < 0.05 * kept);
}

TEST_CASE("the shipped guitar harmonics program is a flageolet, not the open string",
          "[midi][synth][ks]") {
  // 25 steel and 31 harmonics shared one family patch, so the two rendered the
  // same audio; 31 sounding an octave above what it is asked for is the whole
  // difference between a touched string and an untouched one.
  const NativeSynthPatch& steel = gm_fallback_patch(0, 25);
  const NativeSynthPatch& flageolet = gm_fallback_patch(0, 31);
  REQUIRE(flageolet.mode == SynthEngineMode::kKarplusStrong);
  REQUIRE(steel.ks.harmonic_node == 0.0f);
  REQUIRE(flageolet.ks.harmonic_node == 2.0f);
  const double e3 = 164.8138;
  const std::vector<float> tone = render_patch(flageolet, 52, 100, 24000);
  REQUIRE(std::fabs(estimate_frequency(tone, 4000, 20000, 2.0 * e3) / (2.0 * e3) - 1.0) < 0.006);
  REQUIRE(estimate_frequency(render_patch(steel, 52, 100, 24000), 4000, 20000, e3) / e3 < 1.006);
  // A flageolet is quieter than the open string and still has to be playable
  // beside its siblings: 0.13 against the family's 0.15-0.21 on the same note.
  float peak = 0.0f;
  for (float s : tone) peak = std::max(peak, std::fabs(s));
  float steel_peak = 0.0f;
  for (float s : render_patch(steel, 52, 100, 24000))
    steel_peak = std::max(steel_peak, std::fabs(s));
  REQUIRE(peak < steel_peak);
  REQUIRE(peak > 0.5f * steel_peak);
}

TEST_CASE("pick/finger click colours the attack, scales with velocity, off by default",
          "[midi][synth][ks]") {
  NativeSynthPatch clean = ks_base_patch();
  clean.ks.brightness = 0.7f;
  clean.ks.decay_s = 4.0f;
  clean.gain = 0.7f;
  NativeSynthPatch clicked = clean;
  clicked.ks.pick_noise = 0.6f;
  const std::vector<float> off_soft = render_patch(clean, 45, 40, 4096);  // pick_noise == 0
  const std::vector<float> off_hard = render_patch(clean, 45, 120, 4096);
  const std::vector<float> on_soft = render_patch(clicked, 45, 40, 4096);
  const std::vector<float> on_hard = render_patch(clicked, 45, 120, 4096);
  // Off is bit-identical whatever the velocity; on differs and scales with it.
  REQUIRE(off_soft == render_patch(clean, 45, 40, 4096));
  REQUIRE(on_soft != off_soft);
  REQUIRE(on_hard != off_hard);
  const float delta_soft = rms(on_soft, 0, 1200) - rms(off_soft, 0, 1200);
  const float delta_hard = rms(on_hard, 0, 1200) - rms(off_hard, 0, 1200);
  REQUIRE(delta_hard > delta_soft);
  float peak = 0.0f;
  for (float s : on_hard) peak = std::max(peak, std::fabs(s));
  REQUIRE(peak < 2.0f);
}

namespace {

/// dB/s decay rate of harmonic @p k between two analysis windows.
double harmonic_decay_rate(const std::vector<float>& buf, double f0, int k, size_t early_from,
                           size_t late_from) {
  const double early = harmonic_power(power_spectrum(buf, early_from), f0, k);
  const double late = harmonic_power(power_spectrum(buf, late_from), f0, k);
  const double dt = static_cast<double>(late_from - early_from) / kRate;
  return 10.0 * std::log10(std::max(late, 1e-30) / std::max(early, 1e-30)) / dt;
}

}  // namespace

TEST_CASE("KS cascade keeps the fundamental T60 when stage B is transparent or active",
          "[midi][synth][ks]") {
  // Stage A is deliberately pushed to its single-pole tilt ceiling. With a
  // long HF target the residual at the quote frequency is already satisfied
  // (stage B is transparent); with a short target stage B must add the
  // remaining tilt. In both cases the cascade must preserve the same
  // fundamental traversal gain as the single-pole control.
  for (const auto& [label, decay, mid_decay, hf_decay] :
       {std::tuple<const char*, float, float, float>{"transparent B", 15.0f, 0.15f, 12.0f},
        std::tuple<const char*, float, float, float>{"active B", 30.0f, 30.0f, 0.03f}}) {
    KsPatchParams control;
    control.brightness = 0.8f;
    control.decay_s = decay;
    control.decay_stretch = 0.0f;
    control.mid_decay_s = 0.0f;
    KsPatchParams cascaded = control;
    cascaded.hf_decay_s = hf_decay;
    cascaded.mid_decay_s = mid_decay;
    control.hf_decay_s = hf_decay;
    for (const uint8_t note : {40, 52, 64, 72}) {
      const double f0 = 440.0 * std::exp2((static_cast<double>(note) - 69.0) / 12.0);
      const std::vector<float> off = render_ks_core(control, note, 1.0f, 130000);
      const std::vector<float> on = render_ks_core(cascaded, note, 1.0f, 130000);
      const double off_t60_rate = harmonic_decay_rate(off, f0, 1, 12000, 96000);
      const double on_t60_rate = harmonic_decay_rate(on, f0, 1, 12000, 96000);
      INFO(label << ", note " << static_cast<int>(note) << ", control " << off_t60_rate
                 << " dB/s, cascade " << on_t60_rate << " dB/s, target " << -60.0 / decay);
      // Compare to both the direct target and the no-cascade control so the
      // test remains about the fundamental, rather than the HF profile.
      CHECK(std::fabs(on_t60_rate - off_t60_rate) < 0.25);
      CHECK(std::fabs(on_t60_rate + 60.0 / decay) < 0.75);
    }
  }
}

TEST_CASE("KS mute overrides HF decay independently of hf_decay_s", "[midi][synth][ks]") {
  KsPatchParams open;
  open.brightness = 0.95f;
  open.decay_s = 4.0f;
  open.decay_stretch = 0.0f;
  open.hf_decay_s = 0.0f;

  KsPatchParams muted_zero_hf = open;
  muted_zero_hf.mute_harmonic = 4.0f;
  KsPatchParams muted_explicit_hf = muted_zero_hf;
  muted_explicit_hf.hf_decay_s = 0.07f;

  for (const uint8_t note : {40, 52, 64, 72}) {
    const double f0 = 440.0 * std::exp2((static_cast<double>(note) - 69.0) / 12.0);
    const std::vector<float> open_tone = render_ks_core(open, note, 1.0f, 110000);
    const std::vector<float> zero_hf_tone = render_ks_core(muted_zero_hf, note, 1.0f, 110000);
    const std::vector<float> explicit_hf_tone =
        render_ks_core(muted_explicit_hf, note, 1.0f, 110000);
    const bool mute_changes_tone = zero_hf_tone != open_tone;
    CHECK(mute_changes_tone);
    INFO("note " << static_cast<int>(note));
    // mute_harmonic owns both the quote frequency and its target T60; the HF
    // field is only the old open-string path and must not gate the mute.
    const bool mute_hf_equivalent = zero_hf_tone == explicit_hf_tone;
    CHECK(mute_hf_equivalent);

    const double open_h4_rate = harmonic_decay_rate(open_tone, f0, 4, 12000, 84000);
    const double muted_h4_rate = harmonic_decay_rate(zero_hf_tone, f0, 4, 12000, 84000);
    INFO("open h4 " << open_h4_rate << " dB/s, muted h4 " << muted_h4_rate << " dB/s");
    CHECK(muted_h4_rate < open_h4_rate - 8.0);
  }
}

TEST_CASE("mid_decay_s cascades a second loop pole; off by default is bit-identical",
          "[midi][synth][ks]") {
  NativeSynthPatch base = ks_base_patch();
  base.ks.brightness = 0.8f;
  base.ks.decay_stretch = 0.0f;  // isolate the loop filter from the register stretch
  base.ks.decay_s = 15.0f;       // near-lossless fundamental: hits the single pole's tilt ceiling
  const uint8_t note = 40;       // E2, ~82.4 Hz: the DI reference's low string
  const int samples = 110000;    // ~2.3 s, enough for a late analysis window

  NativeSynthPatch cascaded = base;
  cascaded.ks.mid_decay_s = 0.15f;

  // Two default-valued patches render identically; enabling the cascade changes the render.
  REQUIRE(render_patch(base, note, 100, 4096) == render_patch(base, note, 100, 4096));
  REQUIRE(render_patch(cascaded, note, 100, 4096) != render_patch(base, note, 100, 4096));

  const std::vector<float> off = render_patch(base, note, 100, samples);
  const std::vector<float> on = render_patch(cascaded, note, 100, samples);
  const double f0 = 82.4069;
  const size_t early = static_cast<size_t>(0.3 * kRate);
  const size_t late = static_cast<size_t>(2.0 * kRate);

  // The fundamental keeps its exact given gain either way, so h1 is the one harmonic the cascade
  // must leave alone.
  const double h1_off = harmonic_decay_rate(off, f0, 1, early, late);
  const double h1_on = harmonic_decay_rate(on, f0, 1, early, late);
  REQUIRE(std::fabs(h1_on - h1_off) < 3.0);

  // h4 sits below the mid anchor, where a single pole gives up once decay_s pins the fundamental;
  // h4 is the discriminator.
  const double h4_off = harmonic_decay_rate(off, f0, 4, early, late);
  const double h4_on = harmonic_decay_rate(on, f0, 4, early, late);
  REQUIRE(h4_on < h4_off - 15.0);  // meaningfully faster (more negative) with the cascade

  // The tilt (high minus low decay rate) is what profile_gate.py gates as `partial_tilt`.
  REQUIRE((h4_on - h1_on) < (h4_off - h1_off) - 15.0);
}

TEST_CASE("KS kill silences subsequent rendering and permits restart", "[midi][synth][ks]") {
  KsPatchParams params;
  const int per_line = ks_buffer_capacity(kRate);
  std::vector<float> slab(static_cast<size_t>(ks_slab_capacity(kRate)), 0.0f);
  KsVoiceCore core;
  core.attach(slab.data(), per_line);
  core.start(params, kRate, 60, sonare::midi::Velocity16::from7(110), 0x4b494c4cULL);

  float sounding = 0.0f;
  for (int i = 0; i < 12000; ++i) sounding = std::max(sounding, std::fabs(core.render(1.0f)));
  REQUIRE(sounding > 0.01f);

  core.kill();
  bool silent = true;
  for (int i = 0; i < 4 * per_line; ++i) silent = (core.render(1.0f) == 0.0f) && silent;
  REQUIRE(silent);

  core.start(params, kRate, 60, sonare::midi::Velocity16::from7(110), 0x4b494c4dULL);
  std::vector<float> restarted_samples(12000, 0.0f);
  float restarted = 0.0f;
  for (float& sample : restarted_samples) {
    sample = core.render(1.0f);
    restarted = std::max(restarted, std::fabs(sample));
  }
  REQUIRE(restarted > 0.01f);

  std::vector<float> fresh_slab(static_cast<size_t>(ks_slab_capacity(kRate)), 0.0f);
  KsVoiceCore fresh;
  fresh.attach(fresh_slab.data(), per_line);
  fresh.start(params, kRate, 60, sonare::midi::Velocity16::from7(110), 0x4b494c4dULL);
  std::vector<float> fresh_samples(12000, 0.0f);
  for (float& sample : fresh_samples) sample = fresh.render(1.0f);
  const bool deterministic = restarted_samples == fresh_samples;
  REQUIRE(deterministic);
}

TEST_CASE("identical bass strikes are equally loud at the core", "[midi][synth][ks]") {
  std::vector<float> slab(static_cast<size_t>(ks_slab_capacity(kRate)), 0.0f);
  const auto level_db = [&](const KsPatchParams& params, uint8_t note, uint8_t velocity,
                            uint64_t seed) {
    KsVoiceCore core;
    core.attach(slab.data(), ks_buffer_capacity(kRate));
    core.start(params, kRate, note, sonare::midi::Velocity16::from7(velocity), seed);
    const int samples = static_cast<int>(0.25 * kRate);
    double acc = 0.0;
    for (int i = 0; i < samples; ++i) {
      const double v = core.render(1.0f);
      acc += v * v;
    }
    return 10.0 * std::log10(std::max(1.0e-30, acc / samples));
  };
  // Measured over 40 seeds the spread is 0.2-0.7 dB; the bound leaves room for the platform.
  constexpr int kStrikes = 24;
  for (const uint8_t program : {32, 33, 34, 35}) {
    const KsPatchParams& params = gm_fallback_patch(0, program).ks;
    for (const uint8_t note : {37, 61}) {
      for (const uint8_t velocity : {60, 76}) {
        double lo = 1.0e9, hi = -1.0e9;
        for (int strike = 0; strike < kStrikes; ++strike) {
          const double db = level_db(params, note, velocity,
                                     0x9E3779B97F4A7C15ull * static_cast<uint64_t>(strike + 1));
          lo = std::min(lo, db);
          hi = std::max(hi, db);
        }
        INFO("program " << static_cast<int>(program) << " note " << static_cast<int>(note)
                        << " velocity " << static_cast<int>(velocity) << ": " << lo << ".." << hi);
        CHECK(hi - lo < 1.0);
      }
    }
  }
}

TEST_CASE("a harder bass velocity never sounds softer than a softer one across strikes",
          "[midi][synth][ks]") {
  for (const uint8_t program : {32, 33, 34, 35}) {
    for (const uint8_t note : {37, 61}) {
      NativeSynthConfig cfg;
      cfg.patch = gm_fallback_patch(0, program);
      NativeSynth synth(cfg);
      synth.prepare(kRate, 256);
      const auto strike_db = [&](uint8_t velocity) {
        synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, note, velocity)));
        const std::vector<float> body = render_left(synth, static_cast<int>(0.25 * kRate));
        synth.on_event(0, event(sonare::midi::make_midi1_note_off(0, 0, note, 0)));
        (void)render_left(synth, static_cast<int>(0.6 * kRate));
        double acc = 0.0;
        for (const float v : body) acc += static_cast<double>(v) * v;
        return 10.0 * std::log10(std::max(1.0e-30, acc / static_cast<double>(body.size())));
      };
      double soft_hi = -1.0e9, hard_lo = 1.0e9;
      for (int strike = 0; strike < 16; ++strike) {
        soft_hi = std::max(soft_hi, strike_db(60));
        hard_lo = std::min(hard_lo, strike_db(76));
      }
      INFO("program " << static_cast<int>(program) << " note " << static_cast<int>(note)
                      << " softest-to-loudest soft " << soft_hi << " hard " << hard_lo);
      CHECK(hard_lo > soft_hi);
    }
  }
}

namespace {

using sonare::midi::synth::BodyType;

/// Left channel of @p patch at @p rate: E4 at velocity 110 from t = 0, released at @p off_s
/// (never when negative), with the sustain pedal held throughout when @p pedal.
std::vector<float> render_at_rate(const NativeSynthPatch& patch, double rate, double total_s,
                                  double off_s, bool pedal = false) {
  NativeSynthConfig cfg;
  cfg.patch = patch;
  NativeSynth synth(cfg);
  synth.prepare(rate, 256);
  if (pedal) synth.on_event(0, event(sonare::midi::make_midi1_control_change(0, 0, 64, 127)));
  synth.on_event(0, event(sonare::midi::make_midi1_note_on(0, 0, 64, 110)));
  const int total = static_cast<int>(std::lround(total_s * rate));
  if (off_s < 0.0) return render_left(synth, total);
  const int off = static_cast<int>(std::lround(off_s * rate));
  std::vector<float> out = render_left(synth, off);
  synth.on_event(0, event(sonare::midi::make_midi1_note_off(0, 0, 64, 0)));
  const std::vector<float> tail = render_left(synth, total - off);
  out.insert(out.end(), tail.begin(), tail.end());
  return out;
}

std::vector<float> difference(const std::vector<float>& a, const std::vector<float>& b) {
  std::vector<float> d(a.size());
  for (size_t i = 0; i < a.size(); ++i) d[i] = a[i] - b[i];
  return d;
}

/// Least-squares line through the windowed RMS level (dB) of @p x over [from_s, to_s), windows
/// of @p window samples: returns {slope in dB/s, level in dB at t = 0}.
std::pair<double, double> level_line(const std::vector<float>& x, double rate, double from_s,
                                     double to_s, size_t window) {
  double st = 0.0, sl = 0.0, stt = 0.0, stl = 0.0;
  int n = 0;
  for (size_t start = static_cast<size_t>(from_s * rate);
       start + window <= static_cast<size_t>(to_s * rate) && start + window <= x.size();
       start += window) {
    const double t = (static_cast<double>(start) + 0.5 * static_cast<double>(window)) / rate;
    const double level =
        20.0 * std::log10(std::max(1.0e-30, static_cast<double>(rms(x, start, start + window))));
    st += t;
    sl += level;
    stt += t * t;
    stl += t * level;
    ++n;
  }
  const double slope = (n * stl - st * sl) / (n * stt - st * st);
  return {slope, (sl - slope * st) / n};
}

/// Frequency of a single decaying sinusoid from its upward zero crossings over [from_s, to_s).
double crossing_frequency(const std::vector<float>& x, double rate, double from_s, double to_s) {
  double first = -1.0, last = -1.0;
  int cycles = 0;
  for (size_t i = static_cast<size_t>(from_s * rate) + 1;
       i < static_cast<size_t>(to_s * rate) && i < x.size(); ++i) {
    if (x[i - 1] < 0.0f && x[i] >= 0.0f) {
      const double t = static_cast<double>(i - 1) + x[i - 1] / (x[i - 1] - x[i]);
      if (first < 0.0) {
        first = t;
      } else {
        last = t;
        ++cycles;
      }
    }
  }
  return cycles > 0 ? cycles * rate / (last - first) : 0.0;
}

/// Amplitude of @p x at @p hz over a whole number of its periods starting at @p from_s.
double amplitude_at(const std::vector<float>& x, double rate, double hz, double from_s,
                    int periods) {
  const size_t begin = static_cast<size_t>(from_s * rate);
  const size_t n = static_cast<size_t>(std::lround(periods * rate / hz));
  std::complex<double> acc = 0.0;
  for (size_t i = 0; i < n; ++i) {
    acc += static_cast<double>(x[begin + i]) *
           std::polar(1.0, -sonare::constants::kTwoPiD * hz * static_cast<double>(i) / rate);
  }
  return 2.0 * std::abs(acc) / static_cast<double>(n);
}

/// A halo patch whose dry string is gone within tens of milliseconds of its note-off, so what
/// rings after it is the open-string bank alone.
NativeSynthPatch halo_patch(float damp_s) {
  NativeSynthPatch p = ks_base_patch();
  p.ks.sympathetic = true;
  p.ks.release_damp_s = 0.01f;
  p.amp_env.release_ms = 5.0f;
  p.ks.halo_damp_s = damp_s;
  return p;
}

}  // namespace

TEST_CASE("halo hand damping sets the open strings' t60 after key-up at any rate",
          "[midi][synth][ks]") {
  constexpr double kOffS = 0.5;
  constexpr float kDampS = 0.2f;
  double damped_t60[2] = {};
  int r = 0;
  for (const double rate : {44100.0, 48000.0}) {
    CAPTURE(rate);
    NativeSynthPatch dry = halo_patch(0.0f);
    dry.ks.sympathetic = false;
    const std::vector<float> dry_out = render_at_rate(dry, rate, 1.2, kOffS);
    const std::vector<float> open =
        difference(render_at_rate(halo_patch(0.0f), rate, 1.2, kOffS), dry_out);
    const std::vector<float> damped =
        difference(render_at_rate(halo_patch(kDampS), rate, 1.2, kOffS), dry_out);
    const size_t window = static_cast<size_t>(0.01 * rate);
    // The bank is undamped while the key is held, so the two halos agree to the note-off.
    const size_t off = static_cast<size_t>(kOffS * rate);
    REQUIRE(
        std::equal(open.begin(), open.begin() + static_cast<std::ptrdiff_t>(off), damped.begin()));
    const double open_t60 = -60.0 / level_line(open, rate, kOffS + 0.06, kOffS + 0.3, window).first;
    damped_t60[r] = -60.0 / level_line(damped, rate, kOffS + 0.06, kOffS + 0.3, window).first;
    CAPTURE(open_t60, damped_t60[r]);
    CHECK(open_t60 > 1.0);
    CHECK(std::fabs(damped_t60[r] / kDampS - 1.0) < 0.1);
    ++r;
  }
  CHECK(std::fabs(damped_t60[0] / damped_t60[1] - 1.0) < 0.03);
}

TEST_CASE("halo hand damping leaves a pedal-held halo and an out-of-range value untouched",
          "[midi][synth][ks]") {
  const std::vector<float> open = render_at_rate(halo_patch(0.0f), kRate, 1.0, 0.4, true);
  REQUIRE(render_at_rate(halo_patch(0.2f), kRate, 1.0, 0.4, true) == open);
  // A damped t60 at or above the bank's own ring cannot lengthen it, so it is no damping.
  const std::vector<float> released = render_at_rate(halo_patch(0.0f), kRate, 1.0, 0.4);
  REQUIRE(render_at_rate(halo_patch(1.5f), kRate, 1.0, 0.4) == released);
  REQUIRE(render_at_rate(halo_patch(0.2f), kRate, 1.0, 0.4) != released);
}

TEST_CASE("the published halo damping range ends at the halo bank's own ring",
          "[midi][synth][ks]") {
  const auto descriptors = sonare::midi::synth::engine_param_descriptors(halo_patch(0.0f));
  const auto it = std::find_if(descriptors.begin(), descriptors.end(),
                               [](const auto& d) { return d.key == "haloDampS"; });
  REQUIRE(it != descriptors.end());
  REQUIRE(it->bounded);
  CHECK(it->lo == 0.0f);
  CHECK(it->hi == sonare::midi::synth::PianoResonanceBank::kGuitarHaloRingT60S);
  // Above the ceiling the patch is clamped onto it, which is a bank left undamped.
  CHECK(sonare::midi::synth::clamp_synth_patch(halo_patch(10.0f)).ks.halo_damp_s == it->hi);
}

TEST_CASE("the pluck strikes the guitar body's air mode at the asked frequency, t60 and level",
          "[midi][synth][ks]") {
  constexpr float kAirHz = 112.5f;
  constexpr float kAirT60S = 0.55f;
  constexpr float kKnock = 0.5f;
  NativeSynthPatch quiet = ks_base_patch();
  quiet.body = BodyType::kGuitar;
  quiet.body_mix = 0.1f;
  quiet.ks.body_air_hz = kAirHz;
  quiet.ks.body_air_t60_s = kAirT60S;
  NativeSynthPatch knocked = quiet;
  knocked.ks.body_knock = kKnock;
  const double f0 = sonare::midi::synth::note_to_hz(static_cast<uint8_t>(64));
  double hz[2] = {}, t60[2] = {}, re_f0_db[2] = {};
  int r = 0;
  for (const double rate : {44100.0, 48000.0}) {
    CAPTURE(rate);
    const std::vector<float> string_only = render_at_rate(quiet, rate, 1.0, -1.0);
    const std::vector<float> line =
        difference(render_at_rate(knocked, rate, 1.0, -1.0), string_only);
    hz[r] = crossing_frequency(line, rate, 0.02, 0.6);
    const auto [slope, onset_db] =
        level_line(line, rate, 0.02, 0.6, static_cast<size_t>(std::lround(10.0 * rate / kAirHz)));
    t60[r] = -60.0 / slope;
    // The line's RMS read back to its peak at the strike, over the string's fundamental.
    const double peak_db = onset_db + 20.0 * std::log10(std::sqrt(2.0));
    re_f0_db[r] = peak_db - 20.0 * std::log10(amplitude_at(string_only, rate, f0, 0.01, 13));
    CAPTURE(hz[r], t60[r], re_f0_db[r]);
    CHECK(std::fabs(hz[r] / kAirHz - 1.0) < 0.005);
    CHECK(std::fabs(t60[r] / kAirT60S - 1.0) < 0.05);
    CHECK(std::fabs(re_f0_db[r] - 20.0 * std::log10(kKnock)) < 1.5);
    ++r;
  }
  CHECK(std::fabs(hz[0] / hz[1] - 1.0) < 0.002);
  CHECK(std::fabs(t60[0] / t60[1] - 1.0) < 0.02);
  CHECK(std::fabs(re_f0_db[0] - re_f0_db[1]) < 0.5);
}

TEST_CASE("the guitar body's air-mode fields at their defaults are the bank's own mode",
          "[midi][synth][ks]") {
  NativeSynthPatch plain = ks_base_patch();
  plain.body = BodyType::kGuitar;
  plain.body_mix = 0.4f;
  NativeSynthPatch spelled = plain;
  spelled.ks.body_air_hz = 100.0f;
  spelled.ks.body_air_t60_s = 0.12f;
  const std::vector<float> reference = render_at_rate(plain, kRate, 0.5, 0.3);
  REQUIRE(render_at_rate(spelled, kRate, 0.5, 0.3) == reference);
  // A knock asked of a body that is not the guitar's has no air mode to strike.
  NativeSynthPatch violin = plain;
  violin.body = BodyType::kViolin;
  NativeSynthPatch violin_knock = violin;
  violin_knock.ks.body_knock = 1.0f;
  REQUIRE(render_at_rate(violin_knock, kRate, 0.5, 0.3) == render_at_rate(violin, kRate, 0.5, 0.3));
}

namespace {

/// A near-lossless string with nothing but the pluck and its comb in front of it.
KsPatchParams pluck_only_params(float pluck_ms, float pick_position) {
  KsPatchParams p;
  p.brightness = 1.0f;
  p.decay_s = 1000.0f;
  p.decay_stretch = 0.0f;
  p.hf_decay_s = 0.0f;
  p.mid_decay_s = 0.0f;
  p.pick_position = pick_position;
  p.pluck_ms = pluck_ms;
  return p;
}

}  // namespace

TEST_CASE("pluck_ms gives mode n the amplitude |sin(n pi beta)| n^-2 W(n f0 tau)",
          "[midi][synth][ks]") {
  constexpr uint8_t kNote = 45;  // A2, 110 Hz: 436.4 samples, a fractional period
  constexpr double kF0 = 110.0;
  constexpr float kPick = 0.27f;
  // The comb is an integer delay, so beta is the rounded one the voice uses.
  const double period = kRate / kF0;
  const double beta = std::floor(kPick * period + 0.5) / period;
  // Each case reads harmonics 1..n_max, every one of them; none is skipped. tau is a whole number
  // of samples at this rate, and n_max stops short of the raised cosine's first null at 2/tau.
  struct Case {
    float pluck_ms;
    int n_max;
  };
  for (const Case c : {Case{1.5f, 10}, Case{3.0f, 5}}) {
    const double tau_s = 0.001 * c.pluck_ms;
    const std::vector<float> out =
        render_ks_core(pluck_only_params(c.pluck_ms, kPick), kNote, 1.0f, 24000);
    const double a1 = sonare::test::harmonic_peak(out, 3000, 12, kF0, 1, kRate);
    const double ref1 = std::fabs(std::sin(sonare::constants::kPiD * beta)) *
                        sonare::midi::synth::contact_spectrum(static_cast<float>(kF0 * tau_s));
    for (int n = 2; n <= c.n_max; ++n) {
      const double want =
          std::fabs(std::sin(n * sonare::constants::kPiD * beta)) / (n * n) *
          sonare::midi::synth::contact_spectrum(static_cast<float>(n * kF0 * tau_s));
      const double got = sonare::test::harmonic_peak(out, 3000, 12, kF0, n, kRate) / a1;
      const double err_db = 20.0 * std::log10(got / (want / ref1));
      INFO("pluck_ms " << c.pluck_ms << " harmonic " << n << " error " << err_db << " dB");
      // Measured within 0.01 dB; the bound leaves room for the platform's rounding.
      CHECK(std::fabs(err_db) < 0.1);
    }
  }
}

TEST_CASE("pluck_ms retires the noise burst's inputs and leaves 0 as the old excitation",
          "[midi][synth][ks]") {
  KsPatchParams base;
  base.pick_position = 0.2f;
  const std::vector<float> noise = render_ks_core(base, 45, 1.0f, 8000);
  // At 0 the pluck fields name nothing: the render is the noise burst's, sample for sample.
  KsPatchParams spelled = base;
  spelled.pluck_ms = 0.0f;
  spelled.pluck_vel_exp = 0.9f;
  CHECK(render_ks_core(spelled, 45, 1.0f, 8000) == noise);
  // Above 0 the source is the pluck, and the noise burst's inputs reach nothing.
  KsPatchParams plucked = base;
  plucked.pluck_ms = 2.0f;
  const std::vector<float> reference = render_ks_core(plucked, 45, 1.0f, 8000);
  CHECK(reference != noise);
  KsPatchParams retired = plucked;
  retired.exc_brightness = 0.1f;
  retired.exc_brightness_per_octave = 1.5f;
  retired.vel_to_brightness = 1.0f;
  retired.pluck_style = 1.0f;
  retired.nail = 1.0f;
  CHECK(render_ks_core(retired, 45, 1.0f, 8000) == reference);
  // The comb stays in series, and a harder pluck shortens the release.
  KsPatchParams moved = plucked;
  moved.pick_position = 0.35f;
  CHECK(render_ks_core(moved, 45, 1.0f, 8000) != reference);
  KsPatchParams harder = plucked;
  harder.pluck_vel_exp = 0.8f;
  CHECK(render_ks_core(harder, 45, 1.0f, 8000) != reference);
}
