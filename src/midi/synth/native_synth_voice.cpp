#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>

#include "midi/synth/gm_fallback_map.h"
#include "midi/synth/native_synth.h"
#include "midi/synth/pitch.h"
#include "midi/synth/voice_random.h"
#include "util/constants.h"
#include "util/dsp_primitives.h"
#include "util/numeric_validation.h"
#include "util/tunable.h"

namespace sonare::midi::synth {

using sonare::constants::kDefaultDawSampleRate;

namespace {

using sonare::constants::kCentsPerOctave;
using sonare::constants::kCentsPerSemitone;
using sonare::constants::kSemitonesPerOctave;

// A descending clarinet slur lengthens its negative-feedback bore immediately.
// A short transition lets the old oscillation settle instead of holding an
// upper odd mode in the longer tube.
SONARE_TUNABLE(kReedSlurSettleMs, 6.0f);

/// Hands @p base to whichever engine the voice is running, optionally snapping
/// the smoothing to it. The accept set is engine_axis_capability()
/// (excitation_axes.h); no `default:` here either, so an engine added without a
/// decision fails the exhaustiveness warning rather than silently declining.
void apply_excitation_base(NativeSynthVoice& v, const ExcitationAxes& base, uint32_t present,
                           bool snap) noexcept {
  switch (v.patch->mode) {
    // Declines every axis — see the same list in render().
    case SynthEngineMode::kSubtractive:
    case SynthEngineMode::kFm:
    case SynthEngineMode::kKarplusStrong:
    case SynthEngineMode::kModal:
    case SynthEngineMode::kPercussion:
    case SynthEngineMode::kPiano:
    case SynthEngineMode::kPluckedString:
    case SynthEngineMode::kHarpsichord:
    case SynthEngineMode::kSample:
      break;
    case SynthEngineMode::kAdditive:
      v.additive.set_excitation_base(base, present);
      if (snap) v.additive.snap_excitation();
      break;
    case SynthEngineMode::kPipeOrgan:
      v.pipe_organ.set_excitation_base(base, present);
      if (snap) v.pipe_organ.snap_excitation();
      break;
    case SynthEngineMode::kBowedString:
      v.bowed_string.set_excitation_base(base, present);
      if (snap) v.bowed_string.snap_excitation();
      break;
    case SynthEngineMode::kReed:
      v.reed.set_excitation_base(base, present);
      if (snap) v.reed.snap_excitation();
      break;
    case SynthEngineMode::kBrass:
      v.brass.set_excitation_base(base, present);
      if (snap) v.brass.snap_excitation();
      break;
    case SynthEngineMode::kFlute:
      v.flute.set_excitation_base(base, present);
      if (snap) v.flute.snap_excitation();
      break;
    case SynthEngineMode::kVocal:
      v.vocal.set_excitation_base(base, present);
      if (snap) v.vocal.snap_excitation();
      break;
    case SynthEngineMode::kFreeReed:
      v.free_reed.set_excitation_base(base, present);
      if (snap) v.free_reed.snap_excitation();
      break;
    case SynthEngineMode::kSinging:
      v.singing.set_excitation_base(base, present);
      if (snap) v.singing.snap_excitation();
      break;
  }
}

/// Corner of the lowpass shaping the subtractive section's amplitude noise.
/// Set against the calliope reference's skirt on h1: 24 dB down 10 Hz off the
/// partial, 34 at 20, at the floor by 40.
SONARE_TUNABLE(kNoiseAmCornerHz, 12.0f);

/// A re-strike reduces only the residual of an older same-key piano voice.
/// Bass retains most of its level while treble clears more strongly.
SONARE_TUNABLE(kPianoRestrikeResidualFloor, 0.15f);
SONARE_TUNABLE(kPianoRestrikeBassAttenuation, 0.15f);
SONARE_TUNABLE(kPianoRestrikeTrebleAttenuation, 0.60f);
SONARE_TUNABLE(kPianoRestrikeRegisterStart, 36.0f);
SONARE_TUNABLE(kPianoRestrikeRegisterSpan, 60.0f);
SONARE_TUNABLE(kPianoRestrikeRampMinMs, 3.0f);
SONARE_TUNABLE(kPianoRestrikeRampMaxMs, 10.0f);

/// Exponent of the SoundFont velocity-to-amplitude curve for @p p, 0 = off; the
/// remaining physical engines read a per-patch `velocity_exponent` from their section.
///
/// `sf2_velocity_gain` exists because a sampled note was recorded at one force
/// and has to be scaled to the force actually played. A physical engine is
/// handed the velocity as an input to the strike and already radiates the
/// level difference that follows from it, so applying the curve on top spends
/// the dynamic range twice. Measured against a concert-grand corpus, the piano
/// covered 53 dB between velocity 24 and 120 where the reference covers 23 --
/// which leaves a pianissimo some 30 dB below where it belongs, quiet enough
/// to vanish under anything else in the mix.
///
/// The harpsichord opts out for the same reason and more sharply. Its mechanism
/// gives the key almost no control over loudness at all — a captured reference
/// covers 6 dB from the softest key to the hardest, and the literature puts the
/// instrument between 3 and 6 — while the curve alone spans 28 dB between
/// velocity 24 and 120. Applied on top of a plectrum model it does not merely
/// double the dynamic, it replaces the one thing that identifies the instrument.
///
/// The kit is the case where neither end is right: with the curve the model
/// swings 19.5 dB from velocity 48 to 127 where two reference kits swing 5.8 to
/// 13.6, and without it the percussion engine's own response is under 3 dB,
/// which is less than either. So it takes an exponent instead of a switch. The
/// tonewheel organ is the same shape from the other side: the instrument has no
/// velocity response to spend, so the curve is not doubling a dynamic but
/// inventing one.
///
/// The singing voice opts out on the same ground: its loudness is the breath
/// that velocity sets through `velocity_to_force`, not a VCA.
///
/// A per-patch exponent defaults to the curve's own 2, so a patch leaves the curve
/// only once its level span has been measured against a reference corpus.
float sampler_velocity_exponent(const NativeSynthPatch& p) noexcept {
  const SynthEngineMode mode = p.mode;
  if (mode == SynthEngineMode::kPiano || mode == SynthEngineMode::kHarpsichord ||
      mode == SynthEngineMode::kSinging) {
    return 0.0f;
  }
  if (mode == SynthEngineMode::kBrass) return p.brass.velocity_exponent;
  if (mode == SynthEngineMode::kPercussion) return p.percussion.velocity_exponent;
  if (mode == SynthEngineMode::kAdditive) return p.additive.velocity_exponent;
  if (mode == SynthEngineMode::kKarplusStrong) return p.ks.velocity_exponent;
  if (mode == SynthEngineMode::kBowedString) return p.bowed_string.velocity_exponent;
  if (mode == SynthEngineMode::kModal) return p.modal.velocity_exponent;
  if (mode == SynthEngineMode::kReed) return p.reed.velocity_exponent;
  if (mode == SynthEngineMode::kFlute) return p.flute.velocity_exponent;
  if (mode == SynthEngineMode::kPluckedString) return p.plucked_string.velocity_exponent;
  if (mode == SynthEngineMode::kVocal) return p.vocal.velocity_exponent;
  if (mode == SynthEngineMode::kFreeReed) return p.free_reed.velocity_exponent;
  if (mode == SynthEngineMode::kSubtractive) return p.va.velocity_exponent;
  if (mode == SynthEngineMode::kFm) return p.fm.velocity_exponent;
  return 2.0f;
}

/// Where LFO2 starts its cycle, in turns: the modal section's vane phase, 0 elsewhere.
float lfo2_start_turns(const NativeSynthPatch& p) noexcept {
  if (p.mode != SynthEngineMode::kModal) return 0.0f;
  return p.modal.tremolo_phase_deg / sonare::constants::kDegreesPerTurn;
}

/// The curve at @p exponent. The spec's exponent keeps the spec's own squaring
/// rather than reaching `pow` for it, so a build that never moves the knob is
/// bit-identical to one compiled before it existed.
float sampler_velocity_gain(Velocity16 velocity, float exponent) noexcept {
  if (exponent <= 0.0f) return 1.0f;
  if (exponent == 2.0f) return sf2_velocity_gain(velocity);
  return std::pow(velocity.f7() / 127.0f, exponent);
}

// Derivations shared by start() and refresh_live(), so a refreshed voice holds
// exactly the state a note started at the same value would.

float unison_detune_ratio(float detune_cents, float spread) noexcept {
  const float detune = 0.5f * detune_cents * spread;
  return cents_to_ratio(detune);
}

float static_cutoff_offset_cents(const NativeSynthPatch& p, float velocity01,
                                 float note_offset_semitones, float part_cutoff_cents) noexcept {
  return p.vel_to_cutoff_cents * (velocity01 - 1.0f) +
         p.key_track * kCentsPerSemitone * note_offset_semitones + part_cutoff_cents;
}

/// Gain-compensated tanh drive (same law as the Sf2 part insert); gain 0 = off.
void drive_law(float drive, float* gain, float* makeup) noexcept {
  if (drive > 0.0f) {
    *gain = 1.0f + 9.0f * drive;
    *makeup = 1.0f / std::tanh(*gain);
  } else {
    *gain = 0.0f;
    *makeup = 1.0f;
  }
}

/// Refers a drive law to a source @p source_gain louder than the one it was voiced against: the
/// tanh is fed the level it was voiced at and the make-up carries the difference past it.
void refer_drive(float source_gain, float* gain, float* makeup) noexcept {
  if (source_gain == 1.0f || *gain <= 0.0f) return;
  *gain /= source_gain;
  *makeup *= source_gain;
}

/// Lowest sustain level the key slope scales down to, a hundred times the envelope's
/// auto-idle threshold so a high held note keeps sounding.
constexpr float kSustainKeyFloor = 0.01f;

DahdsrConfig scaled_amp_env(const DahdsrConfig& amp, float attack_scale, float decay_scale,
                            float release_scale) noexcept {
  DahdsrConfig cfg = amp;
  cfg.attack_ms *= attack_scale;
  cfg.decay_ms *= decay_scale;
  cfg.release_ms *= release_scale;
  return cfg;
}

float reverse_swell_attack_scale(const NativeSynthPatch& p, float note_offset_semitones) noexcept {
  if (!p.reverse_swell) return 1.0f;
  return std::exp2(-p.key_track * note_offset_semitones / kSemitonesPerOctave);
}

float reverse_swell_level(float level) noexcept {
  const float square = level * level;
  const float fourth = square * square;
  const float eighth = fourth * fourth;
  return 0.14f * level + 0.86f * eighth;
}

/// A hold rate at or above the mix rate holds nothing, so it is switched off
/// rather than left to round to one sample.
float hold_step_for(float sample_hold_hz, double sample_rate) noexcept {
  const float hold_rate = static_cast<float>(sample_hold_hz / std::max(sample_rate, 1.0));
  return hold_rate > 0.0f && hold_rate < 1.0f ? hold_rate : 0.0f;
}

/// Two over the level count, the signal being bipolar.
float quant_step_for(float bit_depth) noexcept {
  return bit_depth > 0.0f ? 2.0f / std::exp2(bit_depth) : 0.0f;
}

/// The linear sustain scale of a note under the patch's key slope; exactly 1 when absent.
float sustain_key_scale_for(const NativeSynthPatch& p, uint8_t note) noexcept {
  const float slope = p.va.sustain_key_slope_db;
  if (p.mode != SynthEngineMode::kSubtractive || slope == 0.0f) return 1.0f;
  const float semitones_above = std::max(0.0f, static_cast<float>(note) - p.va.sustain_key_break);
  return std::pow(10.0f, -slope * semitones_above / 20.0f);
}

/// Scales the sustain, never below min(sustain, kSustainKeyFloor); a scale of 1 changes nothing.
void apply_sustain_key_scale(DahdsrConfig& cfg, float scale) noexcept {
  if (scale == 1.0f) return;
  cfg.sustain = std::max(cfg.sustain * scale, std::min(cfg.sustain, kSustainKeyFloor));
}

float drift_depth(float drift_cents, float seed) noexcept { return drift_cents * seed; }

float pan_scatter_units(float stereo_spread, float scatter) noexcept {
  return 500.0f * stereo_spread * scatter;
}

/// A released voice whose chain output stays under kSilenceLevel / 10 (-100 dBFS) this long is
/// finished: longer than the half period of the lowest pitch, so a zero crossing cannot end it.
constexpr float kReleasedSilenceSeconds = 0.064f;

uint32_t released_silence_run(double sample_rate) noexcept {
  const double sr = sample_rate > 0.0 ? sample_rate : kDefaultDawSampleRate;
  return static_cast<uint32_t>(std::ceil(static_cast<double>(kReleasedSilenceSeconds) * sr));
}

float law_fade_step(double sample_rate) noexcept {
  const double sr = sample_rate > 0.0 ? sample_rate : kDefaultDawSampleRate;
  return static_cast<float>(1.0 / (sr * static_cast<double>(kLawFadeSeconds)));
}

/// Advances @p fade one sample; true on the sample it completes.
bool advance_law_fade(LawFade& fade) noexcept {
  fade.fade01 += fade.step;
  if (fade.fade01 < 1.0f) return false;
  fade.fade01 = 1.0f;
  fade.step = 0.0f;
  return true;
}

/// Starts @p fade toward the current law, or reverses one already running so
/// the output stays where it is.
void begin_law_fade(LawFade& fade, double sample_rate) noexcept {
  if (fade.step > 0.0f) {
    fade.fade01 = 1.0f - fade.fade01;
  } else {
    fade.fade01 = 0.0f;
    fade.step = law_fade_step(sample_rate);
  }
}

float drive_shape(float x, float gain, float makeup) noexcept {
  return gain > 0.0f ? std::tanh(gain * x) * makeup : x;
}

}  // namespace

// ---------------------------------------------------------------------------
// NativeSynthVoice
// ---------------------------------------------------------------------------

void NativeSynthVoice::start(const NativeSynthPatch& p, double sample_rate, Velocity16 velocity,
                             uint32_t voice_index, float glide_from_hz, bool una_corda,
                             uint8_t drum_kit, DrumVoiceMod drum_mod, bool organ_percussion,
                             GsPartMod part_mod) noexcept {
  patch = &p;
  key_down = true;
  releasing = false;
  silent_run = 0;
  silent_run_limit = released_silence_run(sample_rate);
  sostenuto = false;
  // GS per-note drum edits: pitch coarse, absolute pan and the three send
  // multiplicands carry into render; the TVA level folds into velocity_gain
  // below. Defaults are no-ops.
  drum_pitch_ratio = drum_mod.pitch_ratio;
  drum_pan_units = drum_mod.pan_units;
  drum_reverb_scale = drum_mod.reverb_scale;
  drum_chorus_scale = drum_mod.chorus_scale;
  drum_delay_scale = drum_mod.delay_scale;
  // GS melodic part edits: the two the render reads, plus the flag that engages
  // the filter stage. The other six fold into the envelope, the cutoff offset
  // and the vibrato LFO below.
  gs_resonance_gain = part_mod.resonance_gain;
  gs_vib_depth_cents = part_mod.vib_depth_cents;
  gs_filter_edited = part_mod.filter_edited;
  // SCALE TUNING joins the render's pitch sum rather than base_freq_hz: every
  // engine but the subtractive one is started from the note NUMBER, so a
  // fractional offset folded into the frequency would reach one of thirteen.
  gs_scale_cents = part_mod.pitch_cents;
  part_cutoff_cents = part_mod.cutoff_cents;
  part_attack_scale = part_mod.attack_scale;
  part_decay_scale = part_mod.decay_scale;
  part_release_scale = part_mod.release_scale;
  part_vib_rate_scale = part_mod.vib_rate_scale;
  choked = false;
  harpsichord_tail_latched = false;
  harpsichord_tail_level = 0.0f;
  drive_fade = {};
  body_fade = {};
  body_fade_in = false;
  piano_restrike_gain = 1.0f;
  piano_restrike_target = 1.0f;
  piano_restrike_step = 0.0f;
  piano_restrike_remaining = 0;

  // A GS kit variation may retune the resolved drum patch's percussion + amp
  // envelope at note-on and scale its level (Standard patch stays shared; no
  // per-kit table). kit_gain folds into velocity_gain, amp_cfg into the VCA.
  DahdsrConfig amp_cfg = p.amp_env;
  float kit_gain = 1.0f;

  // Everything below voices the note rather than tracking the key, so a GS note
  // substitution — PLAY NOTE NUMBER or a user drum set's source — reaches all of
  // it; `note` stays the struck one, which is what a note-off matches.
  const uint8_t voiced_note =
      drum_mod.play_note >= 0 ? static_cast<uint8_t>(drum_mod.play_note) : note;
  exclusive_class = drum_mod.exclusive_class >= 0 ? static_cast<uint8_t>(drum_mod.exclusive_class)
                                                  : p.percussion.exclusive_class;
  note_offset_semitones = static_cast<float>(voiced_note & 0x7Fu) - 60.0f;

  // Under note retrigger the slot and the allocation count drop out of every
  // seed, so a repeated note starts from the same state wherever it lands.
  const bool from_note = p.retrigger == SynthRetrigger::kNote;
  const uint32_t seed_index = from_note ? 0u : voice_index;
  const uint64_t seed_age = from_note ? 0u : age;
  const uint64_t seed = voice_seed(seed_index, voiced_note, seed_age);
  VoiceRandomSequence seq;
  seq.reseed(seed_index, voiced_note, seed_age);

  // The coarse tune is NOT folded in here: it joins the render's pitch sum with
  // the other constant offsets, for the reason gs_scale_cents gives — every
  // engine but the subtractive one is started from the note number, so a term
  // carried in the frequency reaches one engine of thirteen.
  base_freq_hz = synth_note_to_hz(static_cast<float>(voiced_note & 0x7Fu));
  base_voiced_note = static_cast<uint8_t>(voiced_note & 0x7Fu);

  const bool osc_less = p.mode != SynthEngineMode::kSubtractive;
  unison = osc_less ? 0 : std::clamp(p.unison, 1, kMaxUnisonOscs);
  osc_norm = unison > 0 ? 1.0f / std::sqrt(static_cast<float>(unison)) : 1.0f;
  if (p.mode == SynthEngineMode::kFm) fm.start(p.fm, sample_rate, voiced_note, velocity);
  if (p.mode == SynthEngineMode::kKarplusStrong) {
    ks.start(p.ks, sample_rate, voiced_note, velocity, seed);
  }
  if (p.mode == SynthEngineMode::kModal) {
    modal.start(p.modal, sample_rate, voiced_note, velocity, seed);
  }
  if (p.mode == SynthEngineMode::kAdditive) {
    additive.start(p.additive, sample_rate, voiced_note, velocity, seed, organ_percussion);
  }
  if (p.mode == SynthEngineMode::kPercussion) {
    PercussionPatchParams kit_perc = p.percussion;
    if (drum_kit != 0) kit_gain = apply_gs_drum_kit(kit_perc, amp_cfg, drum_kit, voiced_note);
    percussion.start(kit_perc, sample_rate, voiced_note, velocity, seed);
  }
  if (p.mode == SynthEngineMode::kPiano) {
    piano.start(p.piano, sample_rate, voiced_note, velocity, seed, una_corda);
  }
  if (p.mode == SynthEngineMode::kPipeOrgan) {
    pipe_organ.start(p.pipe_organ, sample_rate, voiced_note, velocity, seed);
  }
  if (p.mode == SynthEngineMode::kBowedString) {
    bowed_string.start(p.bowed_string, sample_rate, voiced_note, velocity, seed);
  }
  if (p.mode == SynthEngineMode::kReed) {
    reed.start(p.reed, sample_rate, voiced_note, velocity, seed);
  }
  if (p.mode == SynthEngineMode::kBrass) {
    brass.start(p.brass, sample_rate, voiced_note, velocity, seed);
  }
  if (p.mode == SynthEngineMode::kFlute) {
    flute.start(p.flute, sample_rate, voiced_note, velocity, seed);
  }
  if (p.mode == SynthEngineMode::kPluckedString) {
    plucked_string.start(p.plucked_string, sample_rate, voiced_note, velocity, seed);
  }
  if (p.mode == SynthEngineMode::kVocal) {
    vocal.start(p.vocal, sample_rate, voiced_note, velocity, seed);
  }
  if (p.mode == SynthEngineMode::kFreeReed) {
    free_reed.start(p.free_reed, sample_rate, voiced_note, velocity, seed);
  }
  if (p.mode == SynthEngineMode::kSample) {
    sampler.start(p.sample, sample_rate, voiced_note, velocity);
  }
  if (p.mode == SynthEngineMode::kHarpsichord) {
    harpsichord.start(p.harpsichord, sample_rate, voiced_note, velocity, seed);
  }
  if (p.mode == SynthEngineMode::kSinging) {
    singing.start(p.singing, sample_rate, voiced_note, velocity, seed);
  }
  for (int k = 0; k < unison; ++k) {
    // Symmetric detune positions across [-1, 1] plus a small seeded jitter so
    // the stack never phase-locks; oscillator 0 of a single-osc patch stays
    // exactly on pitch.
    float spread = 0.0f;
    if (unison > 1) {
      spread = 2.0f * static_cast<float>(k) / static_cast<float>(unison - 1) - 1.0f;
      spread += 0.1f * seq.bipolar_at(static_cast<uint64_t>(k) * 2);
    }
    unison_spread[static_cast<size_t>(k)] = spread;
    detune_ratio[static_cast<size_t>(k)] = unison_detune_ratio(p.detune_cents, spread);
    // Seeded start phase: identical unison oscillators starting at phase 0
    // sound phasey/static; noise gets a per-osc seed stream instead.
    const float phase = seq.unipolar_at(static_cast<uint64_t>(k) * 2 + 1);
    oscs[static_cast<size_t>(k)].start(sample_rate, p.waveform, phase, seed ^ (k + 1));
    oscs[static_cast<size_t>(k)].set_pulse_width(p.va.pulse_width);
  }
  unison_width = unison > 1 ? p.va.unison_width : 0.0f;
  for (int k = 0; k < unison; ++k) {
    side_weight[static_cast<size_t>(k)] = unison_width * unison_spread[static_cast<size_t>(k)];
  }
  side_hold = 0.0f;
  side_sample = 0.0f;
  // Seeds and phases past the unison stack's, so adding either leaves the stack untouched.
  osc2_level = osc_less ? 0.0f : p.va.osc2_level;
  osc2_dry = osc2_level > 0.0f ? p.va.osc2_dry : 0.0f;
  osc2_dry_sample = 0.0f;
  noise_level = osc_less ? 0.0f : p.va.noise_level;
  if (osc2_level > 0.0f) {
    osc2_ratio = std::exp2(p.va.osc2_interval_cents / kCentsPerOctave);
    osc2.start(sample_rate, p.waveform, seq.unipolar_at(105), seed ^ (kMaxUnisonOscs + 1));
    osc2.set_pulse_width(p.va.pulse_width);
  }
  if (noise_level > 0.0f) {
    noise_osc.start(sample_rate, VaWaveform::kNoise, 0.0f, seed ^ (kMaxUnisonOscs + 2));
  }
  noise_am = 0.0f;
  if (!osc_less && p.va.noise_am > 0.0f) {
    am_noise_osc.start(sample_rate, VaWaveform::kNoise, 0.0f, seed ^ (kMaxUnisonOscs + 3));
    am_noise_lp.prepare(sample_rate);
    am_noise_lp.set(kNoiseAmCornerHz, constants::kButterworthQ);
    // Uniform noise has variance 1/3; a 2-pole Butterworth's noise bandwidth is (pi/4)/sin(pi/4)
    // fc.
    const double bandwidth_hz =
        constants::kPiD * 0.25 / constants::kButterworthQD * kNoiseAmCornerHz;
    const double passed = (1.0 / 3.0) * bandwidth_hz / (0.5 * sample_rate);
    noise_am = p.va.noise_am / static_cast<float>(std::sqrt(passed));
  }
  band_noise_level = osc_less ? 0.0f : p.va.band_noise_level;
  if (band_noise_level > 0.0f) {
    band_noise_osc.start(sample_rate, VaWaveform::kNoise, 0.0f, seed ^ (kMaxUnisonOscs + 4));
    band_noise_hp.prepare(sample_rate);
    const float low_hz =
        p.va.band_noise_low_hz *
        std::exp2(p.va.band_noise_low_key_track * note_offset_semitones / kSemitonesPerOctave);
    band_noise_hp.set(low_hz, constants::kButterworthQ);
    const float high_hz =
        p.va.band_noise_high_hz *
        std::exp2(p.va.band_noise_high_key_track * note_offset_semitones / kSemitonesPerOctave);
    band_noise_lp.prepare(sample_rate);
    band_noise_lp.set(high_hz, constants::kButterworth4QLow);
    band_noise_lp2.prepare(sample_rate);
    band_noise_lp2.set(high_hz, constants::kButterworth4QHigh);
  }

  const float sampler_vel = sampler_velocity_gain(velocity, sampler_velocity_exponent(p));
  velocity_gain = sampler_vel * kit_gain * drum_mod.level_gain;
  velocity01 = velocity.f7() / 127.0f;
  static_cutoff_cents =
      static_cutoff_offset_cents(p, velocity01, note_offset_semitones, part_cutoff_cents);
  drive_law(p.drive, &drive_gain, &drive_makeup);
  drive_source_gain = p.mode == SynthEngineMode::kBrass ? brass.mute_level_gain(1.0f) : 1.0f;
  refer_drive(drive_source_gain, &drive_gain, &drive_makeup);

  // After any kit variation, so a GS part edit scales the envelope the kit
  // actually gave this note rather than the patch's own.
  // Fixed here so a legato retune and a live refresh keep this note's value.
  sustain_key_scale = sustain_key_scale_for(p, note);
  DahdsrConfig scaled_amp = scaled_amp_env(
      amp_cfg, part_mod.attack_scale * reverse_swell_attack_scale(p, note_offset_semitones),
      part_mod.decay_scale, part_mod.release_scale);
  apply_sustain_key_scale(scaled_amp, sustain_key_scale);
  amp_env.configure(sample_rate, scaled_amp);
  harpsichord_tail_choke_multiplier = 1.0f - amp_env.release_rate();
  amp_env.note_on();
  filter_env.configure(sample_rate, p.filter_env);
  filter_env.set_percussive_auto_idle(false);
  filter_env.note_on();
  filter.prepare(sample_rate);
  filter.set_model(p.filter_model);
  if (unison_width > 0.0f) {
    side_filter.prepare(sample_rate);
    side_filter.set_model(p.filter_model);
  }
  filter_state_live = true;
  hp_active = p.hp_cutoff_hz > 0.0f;
  if (hp_active) {
    hp_stage.prepare(sample_rate);
    hp_stage.set(p.hp_cutoff_hz, constants::kButterworthQ);
    side_hp.prepare(sample_rate);
    side_hp.set(p.hp_cutoff_hz, constants::kButterworthQ);
  }

  // Converter.
  hold_step = hold_step_for(p.sample_hold_hz, sample_rate);
  // Phase at 1 so the first sample is taken rather than a zero being held
  // through the attack.
  hold_phase = 1.0f;
  hold_value = 0.0f;
  quant_step = quant_step_for(p.bit_depth);

  // The model bank's LFO has no onset delay of its own, so a GS vibrato-delay
  // edit is the only thing that can give it one.
  vibrato_lfo.start(sample_rate, gs_vib_delay_seconds(0.0f, part_mod.vib_delay_scale),
                    p.lfo_rate_hz * part_mod.vib_rate_scale, p.lfo_shape, seed ^ 106);
  lfo2.start(sample_rate, 0.0f, p.lfo2_rate_hz, p.lfo_shape, seed ^ 107, lfo2_start_turns(p));
  // Per-voice drift: seeded depth (sign included) and a seeded rate offset so
  // stacked voices beat against each other instead of wobbling in unison.
  drift_seed = seq.bipolar_at(101);
  drift_depth_cents = drift_depth(p.drift_cents, drift_seed);
  drift_rate_scale = 0.75f + 0.5f * seq.unipolar_at(102);
  drift_lfo.start(sample_rate, 0.0f, p.drift_rate_hz * drift_rate_scale);

  // Mod-matrix source constants.
  has_matrix = !p.mod_matrix.empty();
  has_engine_control_routes = has_matrix && p.mod_matrix.has_engine_control_route();
  // A reused slot must not inherit the previous note's LFO rate.
  matrix_lfo1_rate_scale = 1.0f;
  poly_pressure01 = 0.0f;
  key_track_octaves = (static_cast<float>(voiced_note & 0x7Fu) - 60.0f) / kSemitonesPerOctave;
  random_value = seq.bipolar_at(103);

  // Body/formant resonance + seeded stereo scatter (realism polish).
  start_body(p, sample_rate, base_freq_hz);
  if (p.mode == SynthEngineMode::kKarplusStrong && p.ks.body_knock > 0.0f &&
      p.body == BodyType::kGuitar && body.active()) {
    // The pluck strikes the body's air mode, quoted against its own fundamental.
    body.strike_air(p.ks.body_knock * ks.pluck_fundamental());
  }
  pan_scatter = seq.bipolar_at(104);
  pan_spread_units = pan_scatter_units(p.stereo_spread, pan_scatter);
  // A keymap zone places its sample, which is a constant for the voice's life
  // and so joins the scatter rather than the per-sample pan sum.
  sampler_pan_units = p.mode == SynthEngineMode::kSample ? sampler.pan_units() : 0.0f;
  if (p.mode == SynthEngineMode::kSample) pan_spread_units += sampler_pan_units;

  // Glide: start offset in cents from the previous note, decaying through a
  // one-pole.
  glide_cents = 0.0f;
  glide_coeff = 0.0f;
  retune_cents = 0.0f;
  if (p.glide_ms > 0.0f && glide_from_hz > 0.0f && base_freq_hz > 0.0f) {
    glide_cents = kCentsPerOctave * std::log2(glide_from_hz / base_freq_hz);
    glide_coeff = glide_coefficient(p.glide_ms, sample_rate);
  }

  cached_pan_units = 1.0e9f;  // force pan recompute on first render
}

std::size_t NativeSynthVoice::retrigger_piano_residuals(NativeSynthVoice* pool, std::size_t count,
                                                        const NativeSynthVoice& struck,
                                                        float velocity_f7,
                                                        double sample_rate) noexcept {
  if (pool == nullptr || struck.patch == nullptr || struck.patch->mode != SynthEngineMode::kPiano) {
    return 0;
  }

  const float velocity01 = std::clamp(velocity_f7 / 127.0f, 0.0f, 1.0f);
  const float treble =
      std::clamp((static_cast<float>(struck.current_voiced_note()) - kPianoRestrikeRegisterStart) /
                     kPianoRestrikeRegisterSpan,
                 0.0f, 1.0f);
  const float strike_gain = 1.0f - velocity01 * (kPianoRestrikeBassAttenuation +
                                                 kPianoRestrikeTrebleAttenuation * treble);
  const float ramp_ms =
      kPianoRestrikeRampMaxMs - (kPianoRestrikeRampMaxMs - kPianoRestrikeRampMinMs) * velocity01;
  const double sr = numeric::finite_positive(sample_rate) ? sample_rate : kDefaultDawSampleRate;
  const uint32_t ramp_samples = static_cast<uint32_t>(std::max(
      1, numeric::saturating_int_count(std::ceil(sr * static_cast<double>(ramp_ms) * 0.001))));

  std::size_t matched = 0;
  for (std::size_t index = 0; index < count; ++index) {
    NativeSynthVoice& old = pool[index];
    if (&old == &struck || !old.active || old.key_down || old.choked || old.patch != struck.patch ||
        old.channel != struck.channel || old.source_track_id != struck.source_track_id ||
        old.note != struck.note || old.patch->mode != SynthEngineMode::kPiano ||
        old.current_voiced_note() != struck.current_voiced_note()) {
      continue;
    }

    // Each strike lowers the old voice's target, with a floor that keeps long
    // residuals audible through fast repeated notes. Replan from the current
    // gain so another strike never raises it or restarts its phase.
    const float target =
        std::min(old.piano_restrike_gain,
                 std::max(kPianoRestrikeResidualFloor, old.piano_restrike_target * strike_gain));
    if (target < old.piano_restrike_gain) {
      old.piano_restrike_target = target;
      old.piano_restrike_remaining = ramp_samples;
      old.piano_restrike_step =
          (old.piano_restrike_gain - target) / static_cast<float>(ramp_samples);
    }
    ++matched;
  }
  return matched;
}

void NativeSynthVoice::seed_excitation(const ExcitationAxes& base, uint32_t present) noexcept {
  if (patch == nullptr) return;
  apply_excitation_base(*this, base, present, true);
}

void NativeSynthVoice::push_excitation(const ExcitationAxes& base, uint32_t present) noexcept {
  if (patch == nullptr) return;
  apply_excitation_base(*this, base, present, false);
}

void NativeSynthVoice::hold_onset() noexcept {
  if (patch == nullptr) return;
  if (patch->mode == SynthEngineMode::kBrass) brass.hold_onset();
  if (patch->mode == SynthEngineMode::kFlute) flute.hold_onset();
  if (patch->mode == SynthEngineMode::kFreeReed) free_reed.hold_onset();
  if (patch->mode == SynthEngineMode::kReed) reed.hold_onset();
}

void NativeSynthVoice::restore_excitation_base() noexcept {
  if (patch == nullptr) return;
  switch (patch->mode) {
    case SynthEngineMode::kSubtractive:
    case SynthEngineMode::kFm:
    case SynthEngineMode::kKarplusStrong:
    case SynthEngineMode::kModal:
    case SynthEngineMode::kPercussion:
    case SynthEngineMode::kPiano:
    case SynthEngineMode::kPluckedString:
    case SynthEngineMode::kHarpsichord:
    case SynthEngineMode::kSample:
      break;
    case SynthEngineMode::kAdditive:
      additive.restore_excitation_base();
      break;
    case SynthEngineMode::kPipeOrgan:
      pipe_organ.restore_excitation_base();
      break;
    case SynthEngineMode::kBowedString:
      bowed_string.restore_excitation_base();
      break;
    case SynthEngineMode::kReed:
      reed.restore_excitation_base();
      break;
    case SynthEngineMode::kBrass:
      brass.restore_excitation_base();
      break;
    case SynthEngineMode::kFlute:
      flute.restore_excitation_base();
      break;
    case SynthEngineMode::kVocal:
      vocal.restore_excitation_base();
      break;
    case SynthEngineMode::kFreeReed:
      free_reed.restore_excitation_base();
      break;
    case SynthEngineMode::kSinging:
      singing.restore_excitation_base();
      break;
  }
}

float NativeSynthVoice::render(const Sf2ChannelMod& mod, float wind_pitch,
                               float wind_gain) noexcept {
  if (!active || patch == nullptr) return 0.0f;

  // --- modulation sources ---
  if (harpsichord_tail_latched && choked) {
    // The ordinary envelope may already be idle. Fade the physical tail from
    // its own level with the same release law instead of cutting its latch.
    harpsichord_tail_level *= harpsichord_tail_choke_multiplier;
    if (harpsichord_tail_level <= DahdsrEnvelope::kSilenceLevel) {
      kill();
      return 0.0f;
    }
  }
  const float envelope_level = amp_env.next();
  const bool harpsichord_tail = patch->mode == SynthEngineMode::kHarpsichord &&
                                harpsichord_tail_latched && harpsichord.tail_active();
  if (!amp_env.active() && !harpsichord_tail) {
    kill();
    return 0.0f;
  }
  const float level = harpsichord_tail ? harpsichord_tail_level : envelope_level;
  const float amp_level = patch->reverse_swell ? reverse_swell_level(level) : level;
  const float fenv = filter_env.next();
  // The matrix's LFO1-rate destination is one sample old by construction; see
  // ModDestination::kLfo1RateScale.
  const float lfo1_value = vibrato_lfo.next(mod.vib_rate_scale * matrix_lfo1_rate_scale);
  const float drift = drift_lfo.next() * drift_depth_cents;

  // --- mod matrix ---
  ModOffsets offsets;
  if (has_matrix) {
    ModSourceValues values;
    // The matrix follows the real envelope even while an undamped
    // harpsichord tail keeps the output at its latched release level.
    values.amp_env = envelope_level;
    values.filter_env = fenv;
    values.lfo1 = lfo1_value;
    values.lfo2 = lfo2.next();
    values.velocity = velocity01;
    values.key_track = key_track_octaves;
    values.mod_wheel = mod.mod_wheel01;
    values.random = random_value;
    values.breath = mod.breath01;
    values.aftertouch = combined_aftertouch(mod.aftertouch01, poly_pressure01);
    values.expression_cc = mod.expression01;
    values.pitch_bend = mod.pitch_bend01;
    offsets = evaluate_mod_matrix(patch->mod_matrix, values);
    matrix_lfo1_rate_scale = offsets.lfo1_rate_scale;
    // Engine-owned axes: the offsets are handed to the engine's own control
    // setter, which composes them with the patch/CC base and clamps to its own
    // axis. Which engine reads which axis is engine_axis_capability()
    // (excitation_axes.h) — this switch carries no `default:` so that the
    // exhaustiveness warning stops an engine added without a decision, and an
    // engine that accepts nothing says so with its own case.
    if (has_engine_control_routes) {
      const ExcitationAxes axes{offsets.excitation_force, offsets.excitation_position,
                                offsets.excitation_brightness, offsets.spectrum_morph};
      switch (patch->mode) {
        // Struck, plucked or non-physical: the exciter is finished before the
        // second sample renders, or there is no exciter at all and the matrix
        // reaches the voice through the generic destinations instead.
        case SynthEngineMode::kSubtractive:
        case SynthEngineMode::kFm:
        case SynthEngineMode::kKarplusStrong:
        case SynthEngineMode::kModal:
        case SynthEngineMode::kPercussion:
        case SynthEngineMode::kPiano:
        case SynthEngineMode::kPluckedString:
        case SynthEngineMode::kHarpsichord:
        case SynthEngineMode::kSample:
          break;
        case SynthEngineMode::kAdditive:
          additive.set_excitation_mod(axes);
          break;
        case SynthEngineMode::kPipeOrgan:
          pipe_organ.set_excitation_mod(axes);
          break;
        case SynthEngineMode::kBowedString:
          bowed_string.set_excitation_mod(axes);
          break;
        case SynthEngineMode::kReed:
          reed.set_excitation_mod(axes);
          break;
        case SynthEngineMode::kBrass:
          brass.set_excitation_mod(axes);
          break;
        case SynthEngineMode::kFlute:
          flute.set_excitation_mod(axes);
          break;
        case SynthEngineMode::kVocal:
          vocal.set_excitation_mod(axes);
          break;
        case SynthEngineMode::kFreeReed:
          free_reed.set_excitation_mod(axes);
          break;
        case SynthEngineMode::kSinging:
          singing.set_excitation_mod(axes);
          break;
      }
    }
  }

  // Refresh the cached stereo pan gains when the effective pan changed. A GS
  // per-note drum pan overrides the channel pan (absolute); otherwise the
  // channel pan stands.
  // The seeded scatter stands aside for an absolute pan, which would otherwise differ per strike.
  const bool absolute_pan = drum_pan_units < 1.0e8f;
  const float base_pan = absolute_pan ? drum_pan_units : mod.pan_units;
  const float spread_pan = absolute_pan ? sampler_pan_units : pan_spread_units;
  const float pan_units = base_pan + offsets.pan_units + spread_pan;
  if (pan_units != cached_pan_units) {
    cached_pan_units = pan_units;
    const rt::PanGains gains = voice_pan_gains(pan_units);
    gain_left = gains.left;
    gain_right = gains.right;
  }

  // --- glide: one-pole decay of the previous-note offset ---
  if (glide_coeff > 0.0f) {
    glide_cents *= glide_coeff;
    if (std::fabs(glide_cents) < 0.5f) {
      glide_cents = 0.0f;
      glide_coeff = 0.0f;
    }
  }

  // --- pitch: bend + vibrato (LFO1 + mod wheel) + drift + matrix + glide ---
  // The GS depth edit is signed and the patch depth is an amount, so the sum is
  // floored — but only when there is an edit, so an untouched voice keeps
  // whatever the patch asked for.
  float vib_depth = patch->lfo_to_pitch_cents;
  if (gs_vib_depth_cents != 0.0f) vib_depth = std::max(0.0f, vib_depth + gs_vib_depth_cents);
  const float vib =
      lfo1_value * (vib_depth + mod.extra_vibrato_cents + offsets.vibrato_depth_cents);
  const float pitch_cents = patch->pitch_offset_cents + mod.pitch_cents + gs_scale_cents + vib +
                            drift + offsets.pitch_cents + glide_cents + retune_cents;
  float common = pitch_cents != 0.0f ? std::exp2(pitch_cents * (1.0f / kCentsPerOctave)) : 1.0f;
  // Shared organ wind: the tremulant / wind-sag pitch factor (1.0 for every
  // non-pipe voice, which the host always passes through).
  common *= wind_pitch;
  // GS per-note drum pitch coarse (1.0 = untouched).
  common *= drum_pitch_ratio;

  float sample = 0.0f;
  // The unison stack's stereo difference; zero unless the patch spreads it.
  float side = 0.0f;
  // Percussion and modal; summed past the envelope at the foot of this function.
  float contact = 0.0f;
  if (patch->mode == SynthEngineMode::kFm) {
    sample = fm.render(common);
    // A one-shot takes no note-off, so the slot ends when every audible carrier has.
    if (patch->one_shot && fm.finished()) {
      kill();
      return 0.0f;
    }
  } else if (patch->mode == SynthEngineMode::kKarplusStrong) {
    sample = ks.render(common);
  } else if (patch->mode == SynthEngineMode::kModal) {
    sample = modal.render(common);
    contact = modal.next_contact();
  } else if (patch->mode == SynthEngineMode::kAdditive) {
    sample = additive.render(common);
  } else if (patch->mode == SynthEngineMode::kPercussion) {
    sample = percussion.render(common);
    contact = percussion.next_contact();
    // A one-shot piece takes no note-off, so an amplitude envelope that holds
    // has nothing to end it and the slot would stay open on silence forever.
    // Gated on the held sustain rather than applied to every piece: where the
    // envelope decays to zero it already ends the voice, and moving that to a
    // level reading would re-time a voice steal on pieces nothing asked to
    // change.
    if (patch->one_shot && patch->amp_env.sustain > 0.0f && percussion.silent()) {
      kill();
      return 0.0f;
    }
  } else if (patch->mode == SynthEngineMode::kPiano) {
    sample = piano.render(common);
    if (piano_restrike_remaining > 0 || piano_restrike_gain < 1.0f) {
      if (piano_restrike_remaining > 0) {
        piano_restrike_gain =
            std::max(piano_restrike_target, piano_restrike_gain - piano_restrike_step);
        if (--piano_restrike_remaining == 0) {
          piano_restrike_gain = piano_restrike_target;
          piano_restrike_step = 0.0f;
        }
      }
      sample *= piano_restrike_gain;
    }
  } else if (patch->mode == SynthEngineMode::kPipeOrgan) {
    sample = pipe_organ.render(common);
  } else if (patch->mode == SynthEngineMode::kBowedString) {
    sample = bowed_string.render(common);
  } else if (patch->mode == SynthEngineMode::kReed) {
    sample = reed.render(common);
  } else if (patch->mode == SynthEngineMode::kBrass) {
    sample = brass.render(common);
  } else if (patch->mode == SynthEngineMode::kFlute) {
    sample = flute.render(common);
  } else if (patch->mode == SynthEngineMode::kPluckedString) {
    sample = plucked_string.render(common);
  } else if (patch->mode == SynthEngineMode::kVocal) {
    sample = vocal.render(common);
  } else if (patch->mode == SynthEngineMode::kFreeReed) {
    sample = free_reed.render(common);
  } else if (patch->mode == SynthEngineMode::kSinging) {
    sample = singing.render(common);
  } else if (patch->mode == SynthEngineMode::kHarpsichord) {
    sample = harpsichord.render(common);
    if (harpsichord.finished()) {
      kill();
      return 0.0f;
    }
  } else if (patch->mode == SynthEngineMode::kSample) {
    // A mode 3 loop runs until the release begins (a one-shot releases on its key).
    const bool held = !releasing && (key_down || !patch->one_shot);
    sample = sampler.render(common, held);
    // A one-shot region that ran out ends the voice; the amp envelope would
    // otherwise hold the slot open on silence for its whole release.
    if (sampler.finished()) {
      kill();
      return 0.0f;
    }
  } else {
    if (unison_width > 0.0f) {
      for (int k = 0; k < unison; ++k) {
        auto& osc = oscs[static_cast<size_t>(k)];
        osc.set_frequency(base_freq_hz * common * detune_ratio[static_cast<size_t>(k)]);
        const float out = osc.next();
        sample += out;
        side += side_weight[static_cast<size_t>(k)] * out;
      }
      side *= osc_norm;
    } else {
      for (int k = 0; k < unison; ++k) {
        auto& osc = oscs[static_cast<size_t>(k)];
        osc.set_frequency(base_freq_hz * common * detune_ratio[static_cast<size_t>(k)]);
        sample += osc.next();
      }
    }
    sample *= osc_norm;
    if (osc2_level > 0.0f) {
      osc2.set_frequency(base_freq_hz * common * osc2_ratio);
      if (osc2_dry > 0.0f) {
        const float layer = osc2_level * osc2.next();
        osc2_dry_sample = osc2_dry * layer;
        sample += layer - osc2_dry_sample;
      } else {
        sample += osc2_level * osc2.next();
      }
    }
    if (noise_am > 0.0f) sample *= 1.0f + noise_am * am_noise_lp.process(am_noise_osc.next()).lp;
    if (noise_level > 0.0f) sample += noise_level * noise_osc.next();
  }

  // --- body/formant resonance (after the string/source, before the amp) ---
  if (body.active()) {
    if (body_fade.step > 0.0f) {
      const float wet = body.process(sample);
      const float from = body_fade_in ? sample : wet;
      const float to = body_fade_in ? wet : sample;
      sample = from + body_fade.fade01 * (to - from);
      if (advance_law_fade(body_fade) && !body_fade_in) body.stop();
    } else {
      sample = body.process(sample);
    }
  }

  // --- pre-filter drive (gain-compensated tanh) ---
  if (drive_fade.step > 0.0f) {
    const float from = drive_shape(sample, drive_fade_gain, drive_fade_makeup);
    const float to = drive_shape(sample, drive_gain, drive_makeup);
    sample = from + drive_fade.fade01 * (to - from);
    advance_law_fade(drive_fade);
  } else {
    sample = drive_shape(sample, drive_gain, drive_makeup);
  }

  // --- filter: cutoff = patch Fc * 2^((env + velocity + keytrack)/1200) ---
  if (!filter_inaudible() || offsets.cutoff_cents != 0.0f || offsets.resonance_q != 0.0f) {
    const float fc_cents = fenv * patch->env_to_cutoff_cents * offsets.filter_env_depth +
                           static_cutoff_cents + offsets.cutoff_cents + mod.mod_cutoff_cents +
                           lfo1_value * mod.lfo_cutoff_cents;
    const float fc = patch->cutoff_hz * std::exp2(fc_cents * (1.0f / kCentsPerOctave));
    float q = patch->resonance_q;
    if (offsets.resonance_q != 0.0f) q = std::max(0.5f, q + offsets.resonance_q);
    if (gs_resonance_gain != 1.0f) q = std::max(0.5f, q * gs_resonance_gain);
    filter.set(fc, q);
    if (unison_width > 0.0f) {
      side_filter.set(fc, q);
      if (!filter_state_live) side_filter.settle(side);
      side = side_filter.process(side, patch->filter_output);
    }
    if (!filter_state_live) {
      // Re-engaging after a skip: the stale state would replay old history.
      filter.settle(sample);
      filter_state_live = true;
    }
    sample = filter.process(sample, patch->filter_output);
  } else {
    filter_state_live = false;
  }

  // --- series highpass: the other end of a band the main filter cannot make ---
  if (hp_active) sample = hp_stage.process(sample).hp;
  if (hp_active && unison_width > 0.0f) side = side_hp.process(side).hp;
  if (band_noise_level > 0.0f) {
    const float band = band_noise_hp.process(band_noise_osc.next()).hp;
    sample += band_noise_level * band_noise_lp2.process(band_noise_lp.process(band).lp).lp;
  }
  if (osc2_dry > 0.0f) sample += osc2_dry_sample;

  // --- converter: sample and hold, then quantize, in that order ---
  // Ahead of the amplitude envelope, which is where the converter sits in the
  // machine this models: the quantization floor is a fixed level the envelope
  // fades along with the note, not a floor the note fades down onto.
  if (hold_step > 0.0f) {
    hold_phase += hold_step;
    if (hold_phase >= 1.0f) {
      hold_phase -= std::floor(hold_phase);
      hold_value = sample;
      side_hold = side;
    }
    sample = hold_value;
    side = side_hold;
  }
  if (quant_step > 0.0f) {
    sample = std::round(sample / quant_step) * quant_step;
    side = std::round(side / quant_step) * quant_step;
  }

  // --- release end: a released voice whose chain has gone silent frees its slot ---
  // The amplitude envelope may be set to ring far past the source (a damped string, a bellows
  // that closes in tens of milliseconds); the slot follows the audible output instead.
  if (releasing && !harpsichord_tail &&
      std::max(std::fabs(sample), std::fabs(contact)) <= 0.1f * DahdsrEnvelope::kSilenceLevel) {
    if (++silent_run >= silent_run_limit) {
      kill();
      return 0.0f;
    }
  } else {
    silent_run = 0;
  }

  // --- amplitude (wind_gain is the shared tremulant/sag level; 1.0 otherwise) ---
  // The contact transient joins here rather than upstream: it is the strike
  // radiating directly, so none of the drive, the filter or the amplitude
  // envelope applies to it, and each of the three removes it outright — the
  // drive's tanh is already saturated by the layers it shapes, and a patch with
  // an envelope pre-delay gates the whole pulse away before it starts.
  // The LFO's peak is the part's own level and the depth is spent below it.
  const float tremolo =
      mod.tremolo_depth01 != 0.0f ? 1.0f - mod.tremolo_depth01 * (1.0f - lfo1_value) * 0.5f : 1.0f;
  if (unison_width > 0.0f) {
    side_sample = side * amp_level * velocity_gain * patch->gain * mod.gain * offsets.amp_gain *
                  wind_gain * tremolo;
  }
  return (sample * amp_level + contact) * velocity_gain * patch->gain * mod.gain *
         offsets.amp_gain * wind_gain * tremolo;
}

void NativeSynthVoice::retune(uint8_t new_note, uint8_t voiced_note, float per_note_shift_cents,
                              double sample_rate) noexcept {
  if (patch == nullptr) return;
  const float voiced_offset = static_cast<float>(voiced_note & 0x7Fu) - 60.0f;
  if (new_note == note && voiced_offset == note_offset_semitones && per_note_shift_cents == 0.0f) {
    return;
  }
  // Equal temperament, so the interval is exact arithmetic rather than a ratio
  // of two frequencies. Accumulated against the current note, which means a
  // chain of slurs needs no memory of where the phrase began.
  const float target =
      retune_cents + kCentsPerSemitone * (static_cast<float>(new_note) - static_cast<float>(note));
  // Where the pitch is right now, so the transition starts from the sound
  // rather than from the note that was asked for.
  const float sounding = retune_cents + glide_cents;
  retune_cents = target;
  note = new_note;
  note_offset_semitones = voiced_offset;
  key_track_octaves = note_offset_semitones / kSemitonesPerOctave;
  static_cutoff_cents =
      static_cutoff_offset_cents(*patch, velocity01, note_offset_semitones, part_cutoff_cents);
  if (patch->body_mix > 0.0f) body.retune(patch->body, sample_rate, voiced_freq_hz());
  // The bore of every waveguide follows the pitch factor on its own; the brass
  // lip resonance is a filter tuned at note-on and has to be moved with it, or
  // it pulls the sounding pitch back toward the note that is over.
  if (patch->mode == SynthEngineMode::kBrass) {
    const float ratio = std::exp2(voiced_shift_cents() * (1.0f / kCentsPerOctave));
    brass.retune(ratio);
    // The mute's make-up is normalised at the fundamental, so the drive's reference moves with it.
    const float source_gain = brass.mute_level_gain(ratio);
    if (source_gain != drive_source_gain) {
      drive_source_gain = source_gain;
      drive_law(patch->drive, &drive_gain, &drive_makeup);
      refer_drive(drive_source_gain, &drive_gain, &drive_makeup);
    }
  }
  const float slur_delta = sounding - target - per_note_shift_cents;
  float glide_ms = patch->glide_ms;
  if (glide_ms <= 0.0f && patch->mode == SynthEngineMode::kReed && !patch->reed.conical &&
      slur_delta > 0.0f) {
    glide_ms = kReedSlurSettleMs;
  }
  if (glide_ms > 0.0f) {
    glide_cents = slur_delta;
    glide_coeff = glide_coefficient(glide_ms, sample_rate);
  } else {
    // No portamento: the new pitch is reached on this sample. Left at zero
    // rather than decayed, because a coefficient of zero never runs the decay
    // and the offset would stand forever.
    glide_cents = 0.0f;
    glide_coeff = 0.0f;
  }
}

void NativeSynthVoice::start_body(const NativeSynthPatch& p, double sample_rate,
                                  float note_hz) noexcept {
  // corpus_scale/corpus_tilt_hz live in the bowed_string engine block (never
  // on the C ABI), so a patch using BodyType::kViolin without being the
  // bowed-string engine itself (pizzicato, the bowed pad) must not inherit
  // them: those patches' bowed_string section is blanked to zero by
  // strip_unvoiced_sections(), and 0 is not the identity for corpus_scale.
  const bool bowed_corpus = p.mode == SynthEngineMode::kBowedString;
  if (bowed_corpus && p.body != BodyType::kNone &&
      p.bowed_string.corpus_series != BowedCorpus::kNone) {
    body.start_series(p.bowed_string.corpus_series, sample_rate, note_hz, p.body_mix,
                      p.bowed_string.corpus_scale, p.bowed_string.corpus_tilt_hz);
    return;
  }
  // The air-mode overrides live in the ks section under the same rule as the corpus above.
  const bool ks_air = p.mode == SynthEngineMode::kKarplusStrong;
  body.start(p.body, sample_rate, note_hz, p.body_mix,
             bowed_corpus ? p.bowed_string.corpus_scale : 1.0f,
             bowed_corpus ? p.bowed_string.corpus_tilt_hz : 0.0f, ks_air ? p.ks.body_air_hz : 0.0f,
             ks_air ? p.ks.body_air_t60_s : 0.0f);
}

void NativeSynthVoice::refresh_live(const NativeSynthPatch& p, double sample_rate,
                                    uint64_t mask) noexcept {
  using Id = NativeSynthParamId;
  const auto has = [mask](Id id) noexcept { return (mask & native_synth_param_bit(id)) != 0u; };
  const auto has_any = [mask](std::initializer_list<Id> ids) noexcept {
    for (Id id : ids) {
      if ((mask & native_synth_param_bit(id)) != 0u) return true;
    }
    return false;
  };

  // Envelopes: configure() swaps rates and the sustain target, keeping the
  // level and the stage, so a running segment continues from where it is.
  // A delay or hold length applies from the next entry of that stage.
  const bool refresh_amp_envelope =
      has_any({Id::kAmpDelayMs, Id::kAmpAttackMs, Id::kAmpHoldMs, Id::kAmpDecayMs, Id::kAmpSustain,
               Id::kAmpReleaseMs}) ||
      (p.reverse_swell && has(Id::kKeyTrack));
  if (refresh_amp_envelope) {
    DahdsrConfig scaled_amp = scaled_amp_env(
        p.amp_env, part_attack_scale * reverse_swell_attack_scale(p, note_offset_semitones),
        part_decay_scale, part_release_scale);
    apply_sustain_key_scale(scaled_amp, sustain_key_scale);
    amp_env.configure(sample_rate, scaled_amp);
    harpsichord_tail_choke_multiplier = 1.0f - amp_env.release_rate();
  }
  if (has_any({Id::kFilterDelayMs, Id::kFilterAttackMs, Id::kFilterHoldMs, Id::kFilterDecayMs,
               Id::kFilterSustain, Id::kFilterReleaseMs})) {
    filter_env.configure(sample_rate, p.filter_env);
  }

  if (has(Id::kLfoRateHz)) {
    vibrato_lfo.set_frequency(sample_rate, p.lfo_rate_hz * part_vib_rate_scale);
  }
  if (has(Id::kLfo2RateHz)) lfo2.set_frequency(sample_rate, p.lfo2_rate_hz);

  if (has(Id::kDetuneCents)) {
    for (int k = 0; k < unison; ++k) {
      const size_t i = static_cast<size_t>(k);
      detune_ratio[i] = unison_detune_ratio(p.detune_cents, unison_spread[i]);
    }
  }

  if (has(Id::kDrive)) {
    float gain = 0.0f;
    float makeup = 1.0f;
    drive_law(p.drive, &gain, &makeup);
    refer_drive(drive_source_gain, &gain, &makeup);
    // Across 0 the law jumps (bypass vs a tanh with gain >= 1), so crossfade.
    if ((gain > 0.0f) != (drive_gain > 0.0f)) {
      begin_law_fade(drive_fade, sample_rate);
      drive_fade_gain = drive_gain;
      drive_fade_makeup = drive_makeup;
    }
    drive_gain = gain;
    drive_makeup = makeup;
  }

  if (has_any({Id::kKeyTrack, Id::kVelToCutoffCents})) {
    static_cutoff_cents =
        static_cutoff_offset_cents(p, velocity01, note_offset_semitones, part_cutoff_cents);
  }

  if (has(Id::kBodyMix)) {
    const bool want = p.body_mix > 0.0f;
    const bool fading = body_fade.step > 0.0f;
    const bool on = fading ? body_fade_in : body.active();
    if (want == on) {
      if (want) body.set_mix(p.body_mix);
    } else if (fading) {
      // Bank still running: reverse the fade in place.
      if (want) body.set_mix(p.body_mix);
      body_fade_in = want;
      begin_law_fade(body_fade, sample_rate);
    } else if (want) {
      start_body(p, sample_rate, voiced_freq_hz());
      // A body type with no modes has nothing to fade in, as on a new note.
      if (body.active()) {
        body_fade_in = true;
        begin_law_fade(body_fade, sample_rate);
      }
    } else {
      body_fade_in = false;
      begin_law_fade(body_fade, sample_rate);
    }
  }

  if (has(Id::kStereoSpread)) {
    pan_spread_units = pan_scatter_units(p.stereo_spread, pan_scatter);
    if (p.mode == SynthEngineMode::kSample) pan_spread_units += sampler_pan_units;
  }

  if (has(Id::kDriftCents)) drift_depth_cents = drift_depth(p.drift_cents, drift_seed);
  if (has(Id::kDriftRateHz))
    drift_lfo.set_frequency(sample_rate, p.drift_rate_hz * drift_rate_scale);

  if (has(Id::kHpCutoffHz)) {
    if (p.hp_cutoff_hz > 0.0f) {
      // Opening starts the stage from rest; a running stage keeps its state.
      if (!hp_active) {
        hp_stage.prepare(sample_rate);
        side_hp.prepare(sample_rate);
      }
      hp_stage.set(p.hp_cutoff_hz, constants::kButterworthQ);
      side_hp.set(p.hp_cutoff_hz, constants::kButterworthQ);
      hp_active = true;
    } else {
      hp_active = false;
    }
  }

  if (has(Id::kSampleHoldHz)) hold_step = hold_step_for(p.sample_hold_hz, sample_rate);
  if (has(Id::kBitDepth)) quant_step = quant_step_for(p.bit_depth);

  // Only a glide in progress has anything to retime; zero lands on the pitch,
  // as retune() does with no portamento.
  if (has(Id::kGlideMs) && glide_coeff > 0.0f) {
    if (p.glide_ms > 0.0f) {
      glide_coeff = glide_coefficient(p.glide_ms, sample_rate);
    } else {
      glide_cents = 0.0f;
      glide_coeff = 0.0f;
    }
  }
}

void NativeSynthVoice::release() noexcept {
  key_down = false;
  // One-shot (drum) voices ring out their zero-sustain decay regardless of
  // note-off; everything else enters the release stage.
  if (patch != nullptr && patch->one_shot) return;
  releasing = true;
  const bool is_harpsichord = patch != nullptr && patch->mode == SynthEngineMode::kHarpsichord;
  const float release_level = amp_env.level();
  if (is_harpsichord) harpsichord.release();
  amp_env.note_off();
  filter_env.note_off();
  if (patch != nullptr) {
    if (patch->mode == SynthEngineMode::kFm) fm.release();
    if (patch->mode == SynthEngineMode::kKarplusStrong) ks.release();
    if (patch->mode == SynthEngineMode::kModal) modal.release();
    if (patch->mode == SynthEngineMode::kPiano) piano.release();
    if (patch->mode == SynthEngineMode::kPipeOrgan) pipe_organ.release();
    if (patch->mode == SynthEngineMode::kBowedString) bowed_string.release();
    if (patch->mode == SynthEngineMode::kReed) reed.release();
    if (patch->mode == SynthEngineMode::kBrass) brass.release();
    if (patch->mode == SynthEngineMode::kFlute) flute.release();
    if (patch->mode == SynthEngineMode::kPluckedString) plucked_string.release();
    if (patch->mode == SynthEngineMode::kVocal) vocal.release();
    if (patch->mode == SynthEngineMode::kFreeReed) free_reed.release();
    if (patch->mode == SynthEngineMode::kSinging) singing.release();
  }
  if (is_harpsichord && !harpsichord_tail_latched && harpsichord.tail_active()) {
    harpsichord_tail_level = release_level;
    harpsichord_tail_latched = true;
  }
}

void NativeSynthVoice::kill() noexcept {
  amp_env.kill();
  filter_env.kill();
  fm.kill();
  ks.kill();
  modal.kill();
  additive.kill();
  percussion.kill();
  piano.kill();
  pipe_organ.kill();
  bowed_string.kill();
  reed.kill();
  brass.kill();
  flute.kill();
  plucked_string.kill();
  vocal.kill();
  free_reed.kill();
  harpsichord.kill();
  singing.kill();
  harpsichord_tail_latched = false;
  harpsichord_tail_level = 0.0f;
  side_sample = 0.0f;
  active = false;
  releasing = false;
}

void NativeSynthVoice::choke_fast(double sample_rate) noexcept {
  if (patch != nullptr) {
    // configure() recomputes stage rates and touches neither the level nor the
    // stage, so the fade starts from wherever the envelope already is.
    DahdsrConfig fast = patch->amp_env;
    fast.release_ms = kChokeReleaseMs;
    amp_env.configure(sample_rate, fast);
    harpsichord_tail_choke_multiplier = 1.0f - amp_env.release_rate();
  }
  choke();
}

void NativeSynthVoice::choke() noexcept {
  // Force the amp envelope into its release stage even for one-shot (drum)
  // voices, which otherwise ignore note-off. Same-group strikes use this to cut
  // a ringing voice with a short fade rather than an abrupt kill.
  key_down = false;
  releasing = true;
  choked = true;
  amp_env.note_off();
}

int64_t sustained_one_shot_tail_samples(const NativeSynthPatch& patch, double sample_rate,
                                        const SampleBank* bank) noexcept {
  switch (patch.mode) {
    case SynthEngineMode::kFm:
      return fm_one_shot_tail_samples(patch.fm, sample_rate);
    case SynthEngineMode::kPercussion:
      return numeric::ceil_sample_count(
          static_cast<double>(PercussionVoiceCore::ring_bound_s(patch.percussion, sample_rate)) *
          sample_rate);
    case SynthEngineMode::kSample:
      return sample_one_shot_tail_samples(bank, patch.sample, sample_rate,
                                          patch.pitch_offset_cents);
    default:
      return std::numeric_limits<int64_t>::max();
  }
}

int64_t native_patch_tail_samples(const NativeSynthPatch& patch, double sample_rate,
                                  const EnvelopeTimeScales& scales,
                                  const SampleBank* bank) noexcept {
  const DahdsrConfig& amp = patch.amp_env;
  const bool zero_sustain = amp.sustain <= DahdsrEnvelope::kSilenceLevel;
  if (patch.one_shot && !zero_sustain) {
    return sustained_one_shot_tail_samples(patch, sample_rate, bank);
  }
  // A zero-sustain envelope ends at its decay floor; release alone would cut it mid-decay.
  const float release_ms = amp.release_ms * scales.release;
  const float stage_ms =
      zero_sustain ? std::max(release_ms, amp.decay_ms * scales.decay) : release_ms;
  int64_t tail = DahdsrEnvelope::release_tail_samples(sample_rate, stage_ms);
  if (patch.one_shot) {
    tail = std::max(
        tail, DahdsrEnvelope::one_shot_tail_samples(sample_rate, amp, scales.attack, scales.decay));
  }
  if (patch.mode == SynthEngineMode::kHarpsichord) {
    tail =
        std::max(tail, numeric::ceil_sample_count(
                           harpsichord_max_release_tail_seconds(patch.harpsichord) * sample_rate));
  }
  return tail;
}

}  // namespace sonare::midi::synth
