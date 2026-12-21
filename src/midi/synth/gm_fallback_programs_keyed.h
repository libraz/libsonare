#pragma once

#include "midi/synth/gm_fallback_families.h"

namespace sonare::midi::synth::detail {

SONARE_TUNED_CONSTEXPR void configure_keyed_programs(ProgramOverrides& o) noexcept {
  // Same reason as configure_variation_programs: this table is
  // constant-initialised, so the family patches come from the builder rather
  // than from the accessor's function-local static.
  const std::array<NativeSynthPatch, 16> fam = build_family_patches();

  // Programs 1-3 are the concert grand of program 0 with one thing changed, so
  // like the GS variations they are written as factors on it rather than as
  // absolute values -- the grand is fitted against a reference, and a sibling
  // stated absolutely drifts away from it at every refit. Program 0 keeps the
  // family patch itself, which is what holds the piano's calibration (and its
  // `fam0.piano.*` tuning keys) on one voice for all four.

  // Bright Acoustic Piano (GM 1): the same instrument voiced hard -- the felt
  // needled stiff, so the hammer leaves the string sooner and the string's own
  // loop damping is opened to match. Voicing is what the name names; nothing
  // about the body or the strings is different.
  o.bright_piano = fam[0];
  o.bright_piano.piano.hammer_contact_ms = fam[0].piano.hammer_contact_ms * 0.72f;
  o.bright_piano.piano.brightness = fam[0].piano.brightness * 1.09f;
  // The damper is the one place this slot's reference and the grand's disagree:
  // a released note is 40 dB down in 280 ms here against the grand's 1432, and
  // each follows the recording it is aimed at rather than the family value.
  o.bright_piano.piano.release_damp_s = fam[0].piano.release_damp_s * 0.15f;
  // Against its reference the attack's 4-8 kHz swing runs 6.55 dB short at zero, 0.88 here
  // with the longitudinal drive split by parity.
  o.bright_piano.piano.attack_hf_dynamics = 0.68f;

  // Electric Grand Piano (GM 2): the CP-style short-string grand, whose whole
  // difference is that a piezo under the bridge takes the string directly.
  // There is no board, so what a board would have radiated is simply absent and
  // what the string does is heard raw; the short strings drop the aftersound
  // the board used to carry. The plate's extra inharmonicity cannot be voiced
  // here -- `dispersion` is already at its ceiling on the grand.
  o.electric_grand = fam[0];
  o.electric_grand.piano.soundboard = fam[0].piano.soundboard * 0.06f;
  // Short strings shed the slow stage the board carried, but not this much of
  // it: at 0.55 the note was 45 dB down before the key came up on 40 of 44 rows
  // where the reference is on 19, and the held fall read 6.3 dB/s against 4.9.
  o.electric_grand.piano.decay_slow_s = fam[0].piano.decay_slow_s * 0.71f;
  o.electric_grand.piano.brightness = fam[0].piano.brightness * 1.06f;
  // With no board to carry the note on, the damper is the whole release: 110 ms
  // against the reference, where the grand's takes over a second to fall as far.
  o.electric_grand.piano.release_damp_s = fam[0].piano.release_damp_s * 0.10f;
  // The grand's attack law costs the wide variant 2 dB of tone-to-noise.
  o.electric_grand.piano.attack_hf_dynamics = 0.0f;
  o.electric_grand.stereo_spread = 0.15f;
  // The only one of the four that is levelled. An amplified instrument has no
  // acoustic output level -- the player sets it at the amp -- so leaving it
  // 4.7 dB under its siblings would be keeping a number nobody chose. The other
  // three keep whatever the physics gives them: a hard-voiced grand really does
  // project more and a small upright really is quieter. On a held C4 its mean
  // peak over eight strikes is 0.97 of the grand's with the aftersound under 0.6
  // of it; the low register is still 1.3 dB under, the board having carried more there.
  o.electric_grand.gain = fam[0].gain * 1.71f;
  o.electric_grand.amp_env.release_ms = 1530.2f;

  // Honky-tonk Piano (GM 3): the detune is the instrument. The unison strings
  // are pulled apart far enough to beat audibly, which is the one thing every
  // rendering of this program agrees on; the small upright body and the harder
  // hammers behind it are the rest of the same instrument.
  //
  // Wider is not more beat. Measured as the residual of the log envelope after
  // its decay is fitted out, C4 gives 2.68 dB at 6 cents, 2.62 here, 2.06 at 20
  // and 1.47 at 30 -- past a point the strings simply decouple and sum, and the
  // deep beat needs them near each other. This value is the far end of that
  // plateau, which is where the beat is still fast enough to read as a shimmer
  // rather than as a slow swell (1.8 Hz at C4).
  o.honky_tonk = fam[0];
  o.honky_tonk.piano.detune_cents = fam[0].piano.detune_cents * 12.0f;
  o.honky_tonk.piano.soundboard = fam[0].piano.soundboard * 0.7f;
  o.honky_tonk.piano.decay_slow_s = fam[0].piano.decay_slow_s * 0.7f;
  o.honky_tonk.piano.hammer_contact_ms = fam[0].piano.hammer_contact_ms * 0.85f;
  // A small upright's dampers load a short string harder than a concert grand's
  // load a long one: the reference is 40 dB down 290 ms after the key comes up.
  o.honky_tonk.piano.release_damp_s = fam[0].piano.release_damp_s * 0.15f;

  // FM e-piano (Rhodes/Wurli sketch): body pair at 1:1 with a velocity-driven
  // index plus a fast-decaying 14:1 "tine" pair — the exponential index
  // fall-off is what reads as an electric piano.
  //
  // The three sustaining stages are one decay read three times, so they scale
  // together: at 3000/3000/1200 the note fell 17.3 dB/s where both references
  // hold a tine at 4.8-5.8, and it was gone before a held note's gate closed.
  NativeSynthPatch& ep = o.e_piano;
  ep.mode = SynthEngineMode::kFm;
  ep.amp_env = fallback_env(1.0f, 9000.0f, 0.0f, 250.0f);
  ep.fm.algorithm = FmAlgorithm::kPair2x2;
  ep.fm.ops[0].ratio = 1.0f;  // body carrier
  ep.fm.ops[0].level = 1.0f;
  ep.fm.ops[0].env = fallback_env(1.0f, 9000.0f, 0.0f, 250.0f);
  // The body carrier shortens 0.8 per octave, the rate fitted on Electric Piano 2: against
  // this voice's own reference it took the decay from 1.27 to 0.51 dB/s off and the
  // aftersound from 1.20 to 0.49.
  ep.fm.ops[0].key_rate_scale = 0.8f;
  ep.fm.ops[1].ratio = 1.0f;  // body modulator (warmth -> velocity)
  ep.fm.ops[1].level = 0.9f;
  ep.fm.ops[1].env = fallback_env(1.0f, 3600.0f, 0.0f, 250.0f);
  ep.fm.ops[1].vel_to_level = 0.7f;
  ep.fm.ops[1].key_rate_scale = 0.5f;
  ep.fm.ops[2].ratio = 1.0f;  // tine carrier (quiet sparkle)
  ep.fm.ops[2].level = 0.3f;
  ep.fm.ops[2].env = fallback_env(1.0f, 600.0f, 0.0f, 150.0f);
  ep.fm.ops[2].key_rate_scale = 0.5f;
  ep.fm.ops[3].ratio = 14.0f;  // tine "ping"
  ep.fm.ops[3].level = 1.2f;
  ep.fm.ops[3].env = fallback_env(1.0f, 120.0f, 0.0f, 80.0f);
  ep.fm.ops[3].vel_to_level = 0.8f;
  ep.fm.ops[3].key_rate_scale = 0.6f;
  ep.gain = 0.5612f;
  ep.amp_env.attack_ms = 0.612082f;
  ep.amp_env.decay_ms = 8239.4f;
  ep.amp_env.release_ms = 27.8306f;
  ep.cutoff_hz = 14624.3f;
  ep.fm.ops[0].env.attack_ms = 0.612082f;
  ep.fm.ops[0].env.decay_ms = 9000.0f;
  ep.fm.ops[0].env.release_ms = 250.0f;
  ep.fm.velocity_exponent = 1.72f;

  // Electric Piano 2 is the FM tone rather than the tine one, so it is its own
  // patch, starting from the same voice and fitted against its own reference. Its body
  // index runs deeper and falls over 12 s: at 0.9 and 3.6 s the held note was nearly a
  // sine by 0.6 s, h3 21 dB and h4 40 dB under the reference's.
  o.e_piano_2 = o.e_piano;
  o.e_piano_2.fm.ops[1].level = 1.4f;
  o.e_piano_2.fm.ops[1].env.decay_ms = 12000.0f;
  o.e_piano_2.amp_env.attack_ms = 0.33365f;
  o.e_piano_2.amp_env.decay_ms = 8508.71f;
  o.e_piano_2.amp_env.release_ms = 83.4125f;
  o.e_piano_2.cutoff_hz = 13887.1f;
  // The body carrier shortens 0.8 per octave: against its reference this took the
  // aftersound from 1.62 to 0.85 dB/s off and the damper from 10 to 5 ms, the centroid
  // moving 0.33 % the other way.
  o.e_piano_2.fm.ops[0].key_rate_scale = 0.8f;
  // The tine voice above takes a gentler level curve; this one already meets its span on the
  // square law, so it keeps that curve and the level it had.
  o.e_piano_2.fm.velocity_exponent = 2.0f;
  o.e_piano_2.gain = 0.6f;

  // Clavi (GM 7): a tangent-struck steel string read by a pickup near its end, which leaves
  // h1 thin under h2-h4. The strike is bright and the ring dark because the string sheds its
  // upper partials fast, not through a filter: the 4-8 kHz attack share climbs 43 dB pp to ff.
  NativeSynthPatch& cl = o.clav;
  cl.mode = SynthEngineMode::kKarplusStrong;
  cl.amp_env = fallback_env(2.29352f, 0.0f, 0.798568f, 512.262f);
  cl.cutoff_hz = 6478.38f;
  cl.stereo_spread = 0.0477458f;
  cl.ks.brightness = 0.802622f;
  cl.ks.decay_s = 10.0f;
  cl.ks.decay_stretch = 0.383727f;
  cl.ks.pick_position = 0.139058f;
  cl.ks.exc_brightness = 0.794263f;
  cl.ks.exc_brightness_per_octave = 0.100037f;
  cl.ks.vel_to_brightness = 0.943136f;
  cl.ks.velocity_exponent = 0.75f;
  cl.ks.release_damp_s = 0.025272f;
  cl.ks.nail = 0.8f;
  cl.ks.dispersion = 0.305573f;
  cl.ks.pickup_pos = 0.0258596f;
  cl.ks.hf_decay_s = 0.191728f;
  cl.ks.body_coupling = 0.169263f;
  cl.ks.polarization = 0.256966f;
  // One string splits its two planes by well under a cent: at 11 c they put 5.4 dB of
  // 3-7 Hz AM on h2-h4 at C4, at 0.5 c 0.4 dB.
  cl.ks.pol_detune_cents = 0.5f;
  cl.ks.octave_mix = 0.059017f;
  cl.ks.pick_noise = 0.594669f;
  cl.ks.keyoff_noise = 0.539958f;
  cl.ks.slap = 0.0250092f;
  cl.ks.tension_mod = 0.513932f;
  cl.gain = 1.3f;

  // Modal mallets: the realism is the mode-ratio data — uniform bar
  // (glockenspiel) 1:2.756:5.404:8.933 vs deep-arch tuned bar (marimba) 1:4:10;
  // the vibraphone carries its reference's own sixteen. All ring as one-shot-ish
  // bars gated by note-off.
  NativeSynthPatch bar{};
  bar.mode = SynthEngineMode::kModal;
  bar.amp_env = fallback_env(0.5f, 0.0f, 1.0f, 350.0f);
  bar.cutoff_hz = 20000.0f;
  bar.gain = 0.7f;

  NativeSynthPatch& gl = o.glockenspiel;
  gl = bar;
  gl.modal.num_modes = 4;
  gl.modal.modes[0] = {1.0f, 1.0f, 1.0f};
  gl.modal.modes[1] = {2.756f, 0.7f, 0.6f};
  gl.modal.modes[2] = {5.404f, 0.45f, 0.4f};
  gl.modal.modes[3] = {8.933f, 0.25f, 0.3f};
  // decay_s is the T60 at A4 and decay_stretch its octave slope, both read off
  // each reference's own 60 dB span. Every bar here rang short of its reference,
  // and a disagreeing span censors the comparison that would have said so.
  gl.modal.decay_s = 6.94f;
  gl.modal.decay_stretch = 0.27f;
  gl.modal.strike_brightness = 0.85f;
  gl.amp_env.release_ms = 1798.29f;
  gl.amp_env.attack_ms = 0.816884f;
  gl.amp_env.sustain = 0.618034f;
  gl.cutoff_hz = 16640.6f;
  // The mallet's direct radiation: a fit with it free beat one holding it at 0
  // on held-out notes (12.65 against 12.68) and on the gate; alone on these values
  // it takes the held-out notes 14.69 -> 14.69 with the gate unchanged.
  gl.modal.contact = 0.7639f;
  gl.modal.contact_ms = 0.5f;
  o.glockenspiel.modal.velocity_exponent = 1.53f;
  o.glockenspiel.gain = 0.2115f;

  NativeSynthPatch& vb = o.vibraphone;
  vb = bar;
  // The reference's own bar modes, read off its strike at every key: the third
  // sits at 9.73, not 10. Gains and decay scales are each mode's level 20 ms in
  // and its 60 dB fall, the fundamental's t60 8 s at A4.
  vb.modal.num_modes = 16;
  vb.modal.modes[0] = {1.0f, 1.0f, 1.0f};
  vb.modal.modes[1] = {4.0f, 0.2661f, 0.42f};
  vb.modal.modes[2] = {6.83f, 0.0285f, 0.7f};
  vb.modal.modes[3] = {9.73f, 0.5129f, 0.04f};
  vb.modal.modes[4] = {12.86f, 0.8511f, 0.05f};
  vb.modal.modes[5] = {15.38f, 0.1445f, 0.025f};
  vb.modal.modes[6] = {18.66f, 0.1161f, 0.04f};
  vb.modal.modes[7] = {21.8f, 0.1862f, 0.025f};
  vb.modal.modes[8] = {22.88f, 0.2512f, 0.025f};
  vb.modal.modes[9] = {30.0f, 0.0989f, 0.025f};
  vb.modal.modes[10] = {31.5f, 0.0596f, 0.02f};
  vb.modal.modes[11] = {36.81f, 0.1084f, 0.02f};
  vb.modal.modes[12] = {38.32f, 0.1175f, 0.025f};
  vb.modal.modes[13] = {45.43f, 0.5559f, 0.02f};
  vb.modal.modes[14] = {46.52f, 0.3467f, 0.02f};
  vb.modal.modes[15] = {55.45f, 0.6683f, 0.025f};
  vb.modal.decay_s = 8.0f;
  vb.modal.decay_stretch = 0.4f;
  // Hertzian contact: 0.25 ms at full velocity, lengthening as v^-0.95, puts the
  // 4-8 kHz share of the first 120 ms on the reference's at every velocity layer.
  vb.modal.mallet_ms = 0.25f;
  vb.modal.mallet_vel_exp = 0.95f;
  vb.amp_env.release_ms = 2098.01f;
  // The mallet's direct radiation: a fit with it free beat one holding it at 0
  // on held-out notes (9.94 against 10.74) and on the gate; alone on these values
  // it takes the held-out notes 13.63 -> 13.24 with the gate unchanged.
  vb.modal.contact = 1.0279f;
  vb.modal.contact_ms = 2.4359f;
  // The motor's vanes: the reference swings as a sine at 3.99 Hz, no sideband past the first.
  vb.lfo_shape = LfoShape::kSine;
  vb.lfo2_rate_hz = 3.99f;
  vb.mod_matrix.routes[0] = {ModSource::kLfo2, ModDestination::kAmpGain, 0.35f};
  vb.amp_env.attack_ms = 0.166825f;
  vb.amp_env.sustain = 0.809017f;
  // The upper modes widen the peak span at full velocity; 1.88 puts it back on
  // the reference's, the gain holding the velocity-100 level.
  vb.modal.velocity_exponent = 1.88f;
  vb.gain = 0.2027f;

  NativeSynthPatch& mr = o.marimba;
  mr = bar;
  mr.modal.num_modes = 3;
  mr.modal.modes[0] = {1.0f, 1.0f, 1.0f};
  mr.modal.modes[1] = {4.0f, 0.6f, 0.35f};
  mr.modal.modes[2] = {10.0f, 0.35f, 0.2f};
  mr.modal.decay_s = 0.66f;
  mr.modal.decay_stretch = 0.675329f;
  mr.modal.strike_brightness = 0.687635f;
  mr.amp_env.release_ms = 153.02f;
  mr.body = BodyType::kWoodTube;
  mr.body_mix = 0.746555f;
  mr.amp_env.attack_ms = 0.677216f;
  mr.amp_env.sustain = 0.734423f;
  mr.cutoff_hz = 6401.25f;
  mr.drive = 0.118034f;
  mr.modal.modes[1].decay_scale = 0.72882f;
  mr.modal.vel_to_brightness = 0.919868f;
  mr.resonance_q = 0.620709f;
  mr.stereo_spread = 0.177051f;
  mr.modal.modes[2].decay_scale = 0.290331f;
  o.marimba.modal.velocity_exponent = 1.69f;
  o.marimba.gain = 0.2857f;

  NativeSynthPatch& xy = o.xylophone;
  xy = bar;
  xy.modal.num_modes = 3;
  xy.modal.modes[0] = {1.0f, 1.0f, 1.0f};
  xy.modal.modes[1] = {3.0f, 0.65f, 0.4f};
  xy.modal.modes[2] = {6.0f, 0.4f, 0.25f};
  xy.modal.decay_s = 0.69f;
  xy.modal.decay_stretch = 0.67f;
  xy.modal.strike_brightness = 0.9f;
  xy.amp_env.release_ms = 122.416f;
  xy.body = BodyType::kWoodTube;
  xy.body_mix = 0.305573f;
  xy.amp_env.attack_ms = 1.49858f;
  o.xylophone.modal.velocity_exponent = 1.77f;

  // Celesta (GM 8): a soft felt-hammered steel bar over a wooden resonator —
  // the glockenspiel's uniform-bar ratios but rung shorter and softer, with a
  // touch of the resonator box.
  NativeSynthPatch& ce = o.celesta;
  ce = bar;
  ce.modal.num_modes = 4;
  ce.modal.modes[0] = {1.0f, 1.0f, 1.0f};
  ce.modal.modes[1] = {2.756f, 0.55f, 0.6f};
  ce.modal.modes[2] = {5.404f, 0.28f, 0.4f};
  ce.modal.modes[3] = {8.933f, 0.14f, 0.3f};
  // The reference is still over its own noise floor at the top of the window on
  // the lower half of the compass, so this pair is regressed on the notes that
  // fall inside it and the ring is a lower bound rather than a measured length.
  ce.modal.decay_s = 7.0f;
  ce.modal.decay_stretch = 0.53f;
  ce.modal.strike_brightness = 0.6f;
  ce.amp_env.release_ms = 306.041f;
  // The hammer's direct radiation: a fit with it free beat one holding it at 0
  // on held-out notes (13.02 against 13.76) and on the gate; alone on these values
  // it takes the held-out notes 15.50 -> 15.34 with the gate unchanged.
  ce.modal.contact = 1.1598f;
  ce.modal.contact_ms = 1.6859f;
  ce.body = BodyType::kWoodTube;
  ce.body_mix = 0.432624f;
  ce.gain = 0.177f;
  ce.amp_env.attack_ms = 0.306041f;
  ce.amp_env.sustain = 0.618034f;
  ce.modal.modes[2].ratio = 16.1966f;
  ce.modal.modes[3].ratio = 5.4239f;
  o.celesta.modal.velocity_exponent = 0.00f;
  o.celesta.amp_env.attack_ms = 0.5f;
  o.celesta.amp_env.release_ms = 500.0f;
  o.celesta.amp_env.sustain = 0.326238f;
  o.celesta.cutoff_hz = 8913.36f;

  // Music Box (GM 10): a plucked steel comb tooth — a stiff cantilever bar
  // (clamped-free 1 : 6.27 : 17.5 inharmonic series) with the tine "shimmer".
  // detune_cents is inert on a modal voice (the unison oscillators only run in
  // the subtractive engine), so the twin-tooth beat is voiced by duplicating a
  // few modes a handful of cents apart (mode pairs a few 1/1000 apart beat).
  NativeSynthPatch& mb = o.music_box;
  mb = bar;
  mb.modal.num_modes = 5;
  mb.modal.modes[0] = {1.0f, 1.0f, 1.0f};
  mb.modal.modes[1] = {1.004f, 0.85f, 1.0f};  // twin tooth, ~7 cents -> beat
  mb.modal.modes[2] = {6.267f, 0.45f, 0.7f};
  mb.modal.modes[3] = {6.29f, 0.38f, 0.7f};  // second twin
  mb.modal.modes[4] = {17.5f, 0.16f, 0.45f};
  mb.modal.decay_s = 7.0f;
  mb.modal.decay_stretch = 0.26f;
  mb.modal.strike_brightness = 0.8f;
  mb.amp_env.release_ms = 2098.01f;
  mb.gain = 0.55f;
  mb.amp_env.attack_ms = 0.142215f;
  mb.modal.vel_to_brightness = 0.521641f;
  mb.amp_env.sustain = 0.836881f;
  mb.cutoff_hz = 10592.0f;

  // Tubular Bells (GM 14): a struck tube, whose partials are not a bar's. The
  // played pitch is barely present in the sound — a reference chime puts it 26 dB
  // under the loudest partial — and is heard as the missing fundamental of the
  // 2.01 : 2.94 : 4.01 triple, which is the 2:3:4 a founder tunes a chime to. The
  // ratios, weights and per-mode t60 below are that reference measured at three
  // notes an octave apart, which agreed to about a decibel; the two partials it
  // also carries at 2.50 and 15.91 are the quietest of the eleven and are the
  // ones the bank has no slot for. A struck bell keeps ringing after the mallet
  // leaves the key, so the note-off damp is loosened and the amp release is long.
  NativeSynthPatch& tb = o.tubular_bells;
  tb = bar;
  tb.modal.num_modes = 8;
  tb.modal.modes[0] = {0.63f, 0.108f, 1.01f};  // hum
  tb.modal.modes[1] = {1.23f, 1.0f, 1.0f};
  tb.modal.modes[2] = {2.01f, 0.279f, 1.05f};  // 2 of the strike triple
  tb.modal.modes[3] = {2.94f, 0.841f, 0.90f};  // 3
  tb.modal.modes[4] = {4.01f, 0.216f, 0.73f};  // 4
  tb.modal.modes[5] = {4.88f, 0.472f, 0.78f};
  tb.modal.modes[6] = {7.96f, 0.126f, 0.55f};
  tb.modal.modes[7] = {11.67f, 0.226f, 0.35f};
  tb.modal.decay_s = 9.3f;
  tb.modal.decay_stretch = 0.29f;
  // The mallet curve carries the reference's own velocity tilt, so at full
  // velocity it is flat and the weights above are read as measured.
  tb.modal.strike_brightness = 1.0f;
  tb.modal.vel_to_brightness = 0.11f;
  tb.modal.release_damp_s = 8.0f;  // the bell rings on after note-off
  tb.amp_env.sustain = 0.690983f;
  tb.amp_env.release_ms = 6744.85f;
  tb.gain = 0.239f;
  tb.amp_env.attack_ms = 1.49858f;
  o.tubular_bells.modal.velocity_exponent = 1.69f;
  o.tubular_bells.amp_env.attack_ms = 0.500002f;
  o.tubular_bells.cutoff_hz = 14003.3f;
  o.tubular_bells.modal.decay_stretch = 0.301753f;
  o.tubular_bells.modal.modes[0].decay_scale = 0.717024f;
  o.tubular_bells.modal.modes[2].decay_scale = 1.16927f;
  o.tubular_bells.modal.modes[3].decay_scale = 0.730961f;
  o.tubular_bells.modal.modes[4].decay_scale = 0.666027f;
  o.tubular_bells.modal.modes[5].decay_scale = 0.42725f;
  o.tubular_bells.modal.modes[6].decay_scale = 0.372955f;
  o.tubular_bells.modal.release_damp_s = 5.06501f;

  // Dulcimer (GM 15): a hammered string — physically a struck (not plucked)
  // steel string, so the Karplus-Strong core with a hard hammer excitation,
  // paired-string beat and a medium ring fits better than a modal bar.
  NativeSynthPatch& du = o.dulcimer;
  du.mode = SynthEngineMode::kKarplusStrong;
  du.amp_env = fallback_env(1.0f, 0.0f, 1.0f, 250.0f);
  du.cutoff_hz = 6948.67f;
  du.ks.brightness = 0.3741f;
  du.ks.decay_s = 9.98273f;
  du.ks.decay_stretch = 0.244137f;
  du.ks.pick_position = 0.319239f;
  du.ks.exc_brightness = 0.557447f;
  // With each strike's burst held to its expected energy, 0.658 and the engine's 1.19 left the
  // level range 1.15 dB wider than the reference at the median; these two read 0.53.
  du.ks.vel_to_brightness = 0.514754f;
  du.ks.velocity_exponent = 1.11197f;
  du.ks.release_damp_s = 0.115111f;
  du.ks.nail = 0.811146f;          // hard hammer edge
  du.ks.pluck_style = 0.763525f;   // deterministic struck excitation
  du.ks.dispersion = 0.542134f;    // steel stiffness
  du.ks.polarization = 0.336436f;  // course of two/three strings beat
  du.body = BodyType::kGuitar;
  du.body_mix = 0.875843f;
  du.gain = 1.3f;
  du.amp_env.attack_ms = 0.942338f;
  du.amp_env.release_ms = 3308.92f;
  du.resonance_q = 2.99027f;
  du.amp_env.sustain = 0.743034f;
  du.drive = 0.118034f;
  du.ks.keyoff_noise = 0.612907f;
  du.ks.pick_noise = 0.499178f;

  // KS guitar variants: all derive from the one steel string below, which
  // family 3 duplicates, and differ in pick position / loop brightness / decay
  // (the Jaffe-Smith knobs) — except harmonics, which touches a node instead.
  NativeSynthPatch steel{};
  steel.mode = SynthEngineMode::kKarplusStrong;
  steel.amp_env = fallback_env(1.0f, 0.0f, 1.0f, 250.0f);
  steel.cutoff_hz = 20000.0f;
  steel.ks.brightness = 0.62f;
  // Loop t60 at A4. Every derived voice below sets its own, so this is the steel
  // guitar's alone: measured against its reference the held note falls 6.5 dB/s,
  // which 3.5 overshot by half again.
  steel.ks.decay_s = 5.3f;
  steel.ks.decay_stretch = 0.6f;
  steel.ks.pick_position = 0.18f;
  steel.ks.exc_brightness = 0.85f;
  steel.ks.vel_to_brightness = 0.6f;
  steel.ks.release_damp_s = 0.08f;
  // Dedicated plucked-string physics: a coupled second polarization (bridge
  // double-decay), a physical pick pluck, steel-string dispersion, a tension
  // attack bend, and the sympathetic open-string halo. The halo rings in both
  // hosts: the standalone NativeSynth's own resonator bank, and the GM fallback
  // path where Sf2Player drives a per-part shared sympathetic bank fed by the
  // summed dry signal and folded back centre-panned (see Sf2Player::process).
  steel.ks.polarization = 0.3f;
  steel.ks.body_coupling = 0.35f;
  steel.ks.pluck_style = 0.5f;
  steel.ks.nail = 0.62f;  // steel pick / fingernail: bright edge
  steel.ks.tension_mod = 0.35f;
  steel.ks.dispersion = 0.65f;  // steel wound-string inharmonicity
  steel.ks.sympathetic = true;
  steel.body = BodyType::kGuitar;
  steel.body_mix = 0.35f;
  steel.gain = 1.5f;
  // The steel string is also family 3's default, so program 25 sounded it
  // already; naming it is what lets the two move apart, and today they do not.
  o.steel_guitar = steel;
  o.steel_guitar.amp_env.attack_ms = 1.0f;
  o.steel_guitar.amp_env.release_ms = 408.442f;
  // A 0.6 s air-mode ring under a 0.35 knock took body-under-the-note from -32.1 to -24.7 dB
  // (median); the stretch and body mix hold the register profile p90 at 2.60 against 2.67. The
  // halo stays undamped: damping made 12 damper rows measurable against a bound recorded from 5.
  o.steel_guitar.ks.body_knock = 0.35f;
  o.steel_guitar.ks.body_air_t60_s = 0.988854f;
  o.steel_guitar.ks.decay_stretch = 0.66f;
  o.steel_guitar.body_mix = 0.556231f;

  // Harmonics (GM 31): a finger resting at the twelfth fret, which is the node
  // at half the string. The touch is the whole of it — the loop halves and the
  // odd partials die with the fundamental — so the rest is the same steel
  // string plucked lightly: a duller loop, barely any tension bend. Those were
  // heard rather than measured, and so was the ring, which was heard the wrong
  // way round: the reference holds a harmonic at 4.0 dB/s, slower than the
  // stopped string beside it, where the shortened loop was falling at 14.6.
  o.guitar_harmonics = steel;
  o.guitar_harmonics.ks.harmonic_node = 2.0f;
  o.guitar_harmonics.ks.brightness = 0.45f;
  o.guitar_harmonics.ks.decay_s = 8.0f;
  o.guitar_harmonics.ks.exc_brightness = 0.6f;
  o.guitar_harmonics.ks.tension_mod = 0.1f;
  // Solved against the reference's own level range, v32 to v127, which the
  // engine default of 1.19 left 3.54 dB narrow.
  o.guitar_harmonics.ks.velocity_exponent = 1.49f;

  // Nylon: soft finger pluck near the middle of the string, dull loop. Keeps the
  // sympathetic halo (classical guitars sing with open-string resonance) but
  // drops dispersion (nylon plain strings are not audibly inharmonic) and softens
  // the pluck to the flesh of a fingertip with a lighter tension bend.
  o.nylon_guitar = steel;
  o.nylon_guitar.ks.brightness = 0.72f;
  o.nylon_guitar.ks.exc_brightness = 0.29f;
  o.nylon_guitar.ks.pick_position = 0.1313f;
  o.nylon_guitar.ks.decay_s = 8.11134f;
  o.nylon_guitar.ks.dispersion = 0.0f;
  o.nylon_guitar.ks.nail = 0.28f;  // fingertip flesh, rounder
  o.nylon_guitar.ks.tension_mod = 0.310695f;
  o.nylon_guitar.body_mix = 0.439239f;
  o.nylon_guitar.amp_env.attack_ms = 1.37215f;
  o.nylon_guitar.amp_env.release_ms = 398.145f;
  o.nylon_guitar.amp_env.sustain = 0.465764f;
  o.nylon_guitar.cutoff_hz = 8400.0f;
  o.nylon_guitar.ks.decay_stretch = 0.328695f;
  o.nylon_guitar.ks.release_damp_s = 0.0585365f;
  o.nylon_guitar.ks.vel_to_brightness = 1.0f;
  o.nylon_guitar.resonance_q = 4.05989f;
  // A fingertip/nail contact click the loop's own excitation cannot carry
  // (it feeds the resonance, not the attack). 0.2 passed the reference gate
  // unchanged and moved body-under-the-note and tone-to-noise a shade closer.
  o.nylon_guitar.ks.pick_noise = 0.2f;
  // Solved against the reference's own level range, v32 to v127, which the
  // engine default of 1.19 left 3.59 dB wide.
  o.nylon_guitar.ks.velocity_exponent = 0.89f;
  // With the burst, corner and velocity tilt above, these took body-under-the-note from -6.6 to
  // -3.7 dB and brightness from 2.3 to 0.3 % (medians); the lighter plane coupling brings the
  // ukulele's double decay inside its bound. Retuning the 100 Hz air mode moved other lines out.
  o.nylon_guitar.ks.body_knock = 1.6f;
  o.nylon_guitar.ks.body_air_t60_s = 0.1f;
  o.nylon_guitar.ks.polarization = 0.15f;
  o.nylon_guitar.ks.body_coupling = 0.2f;

  // Electric (jazz/clean) — the `electric-guitar` preset: bright sustaining
  // loop, near-bridge pick, a pickup-ish lowpass instead of the open string.
  o.electric_guitar = steel;
  o.electric_guitar.ks.brightness = 0.8f;
  o.electric_guitar.ks.decay_s = 4.5f;
  o.electric_guitar.ks.pick_position = 0.12f;
  o.electric_guitar.ks.exc_brightness = 0.9f;
  o.electric_guitar.cutoff_hz = 7000.0f;
  o.electric_guitar.body = BodyType::kNone;
  o.electric_guitar.body_mix = 0.0f;
  // Solid body: no sympathetic halo and a lighter plane coupling; the magnetic
  // pickup (position comb + field-gradient nonlinearity) near the bridge is the
  // electric character instead, with only a trace of steel dispersion.
  o.electric_guitar.ks.sympathetic = false;
  o.electric_guitar.ks.polarization = 0.15f;
  o.electric_guitar.ks.body_coupling = 0.2f;
  o.electric_guitar.ks.dispersion = 0.3f;
  o.electric_guitar.ks.pickup_pos = 0.14f;  // near the bridge, bright
  o.electric_guitar.ks.nail = 0.7f;         // pick
  o.electric_guitar.gain = 1.3f;

  // Clean (program 27): the same solid-body string, fitted against the direct-out
  // reference. It is its own patch because the jazz reference wants the h2-h6
  // stack below this string's and the direct one wants it above. The muted
  // program copies the shared clean settings before clean-only calibration.
  o.clean_guitar = o.electric_guitar;
  // The amplified programs keep this string, taken before the clean and jazz fits:
  // under either amp the direct-fitted string reads the centroid 100-110% and the
  // h2-h6 stack 10-20 dB over the amped references, which this one holds.
  o.overdriven = o.electric_guitar;
  o.distortion = o.electric_guitar;
  // Jazz alone, set after the copy. Against its reference the pickup nearer the
  // neck and a damped 2.5 kHz pickup corner take the h2-h6 stack 13.3 -> 3.7 dB
  // over and the centroid 51 -> 10% over; the exponent then zeroes the level range.
  o.electric_guitar.ks.pickup_pos = 0.3f;
  o.electric_guitar.cutoff_hz = 2300.0f;
  o.electric_guitar.resonance_q = 3.0f;
  o.electric_guitar.ks.velocity_exponent = 1.45f;
  // The 2.3 kHz corner at Q 3, this burst, the exponent and these planes took the attack-share
  // swing, the level range p90 and the double decay's medians back inside the jazz gate; the
  // h2-h6 stack, centroid and register profile p90 stay over it.
  o.electric_guitar.ks.exc_brightness = 0.95f;
  o.electric_guitar.ks.polarization = 0.3f;
  o.electric_guitar.ks.body_coupling = 0.05f;
  o.electric_guitar.amp_env.attack_ms = 8.98291f;
  o.electric_guitar.amp_env.release_ms = 408.442f;
  // The clean base carries these shared decay, envelope and body settings into
  // the muted patch. Keep its patch-specific fit after that copy.
  o.clean_guitar.ks.hf_decay_s = 0.843f;
  o.clean_guitar.ks.mid_decay_s = 5.98f;
  o.clean_guitar.ks.decay_s = 9.85f;
  o.clean_guitar.ks.decay_stretch = 0.144f;
  o.clean_guitar.ks.exc_brightness = 0.407f;
  o.clean_guitar.ks.pick_noise = 0.2f;
  o.clean_guitar.amp_env.attack_ms = 0.33365f;
  o.clean_guitar.amp_env.release_ms = 250.0f;
  o.clean_guitar.amp_env.sustain = 1.0f;
  o.clean_guitar.ks.body_coupling = 0.2f;
  o.clean_guitar.ks.brightness = 0.8f;
  o.clean_guitar.ks.dispersion = 0.3f;
  o.muted_guitar = o.clean_guitar;
  // Program 27's direct-out fit changes these parameters after the muted patch
  // has copied the shared clean base.
  o.clean_guitar.ks.pickup_pos = 0.3f;
  o.clean_guitar.ks.pluck_style = 0.65f;
  o.clean_guitar.cutoff_hz = 3500.0f;
  o.clean_guitar.ks.vel_to_brightness = 0.12f;
  o.clean_guitar.ks.velocity_exponent = 1.34f;
  o.clean_guitar.ks.pick_position = 0.16f;
  o.clean_guitar.ks.release_damp_s = 0.4f;
  o.clean_guitar.gain = 1.04f;

  // Palm mute: the same electric string with a hand on it. The mute is the whole
  // of the difference and it is not a shorter decay — a choked decay alone left
  // this the bank's worst centroid at 1.9 octaves over the reference, because
  // the partials that make it bright were still there. `mute_harmonic` is the
  // break the palm puts in the series; the rest is fitted against the reference.
  o.muted_guitar.ks.mute_harmonic = 2.5f;
  // A palm chokes the string; it does not stop it. Against the reference's
  // 22.4 dB/s the old value fell at 72.7, three times too fast, and the note was
  // gone before the key came up on every row of the grid.
  o.muted_guitar.ks.decay_s = 1.16f;
  o.muted_guitar.ks.brightness = 0.412868f;
  o.muted_guitar.ks.release_damp_s = 0.04f;
  o.muted_guitar.cutoff_hz = 520.0f;
  // Fitted with each strike's burst noise held to its expected energy: the high (h5-h8) minus
  // low (h1-h2) partial decay reads 25 dB/s steeper than the reference at the median, with the
  // double decay and register profile inside their bounds.
  o.muted_guitar.ks.decay_stretch = 0.846556f;
  // 520 Hz and 0.085 took the partial decay tilt p90 from 71.6 to 64.1 dB/s (bound 64.8); any
  // value that brightens the note steepens that tilt past its bound.
  o.muted_guitar.ks.exc_brightness = 0.085f;
  o.muted_guitar.ks.vel_to_brightness = 0.9f;
  o.muted_guitar.ks.nail = 0.6f;
  o.muted_guitar.ks.pluck_style = 0.5f;
  o.muted_guitar.ks.polarization = 0.1f;
  o.muted_guitar.ks.body_coupling = 0.363729f;
  o.muted_guitar.ks.tension_mod = 0.4f;
  o.muted_guitar.ks.pick_position = 0.381966f;
  o.muted_guitar.ks.pickup_pos = 0.32f;
  // Solved against the reference's own level range, v32 to v127, which the
  // engine default of 1.19 left 4.75 dB narrow.
  o.muted_guitar.ks.velocity_exponent = 1.59f;
  o.muted_guitar.amp_env.attack_ms = 1.63377f;

  // Overdriven / distortion: the same instrument. What makes these two programs
  // different from the clean guitar is the amplifier, which the bank binds after
  // the voice (docs/voicing.md) rather than baking a saturation into it — a
  // voice drive is the sound of clipping, and it is a cabinet that makes
  // distortion sound like a guitar. The darker filter and lower gain each patch
  // used to carry existed only to tame that drive and go with it.
  // The square law holds both amplified level ranges inside their bounds.
  o.overdriven.ks.velocity_exponent = 2.0f;
  o.distortion.ks.velocity_exponent = 2.0f;

  // Electric / acoustic bass (GM 32-35): the KS string voiced for the low
  // register — long, strongly stretched decays (bass strings ring far longer
  // than treble) and a pickup-ish lowpass on the electric members. Fingerstyle
  // plucks nearer the neck (rounder), the pick nearer the bridge (brighter
  // attack); the acoustic upright keeps a large resonating body. Slap/pop
  // (36-37) derive from the pick voicing below; synth bass (38-39) is
  // subtractive by design.
  NativeSynthPatch bass{};
  bass.mode = SynthEngineMode::kKarplusStrong;
  bass.amp_env = fallback_env(1.0f, 0.0f, 1.0f, 200.0f);
  bass.cutoff_hz = 3500.0f;
  bass.ks.brightness = 0.44f;
  bass.ks.decay_s = 5.5f;
  bass.ks.decay_stretch = 0.75f;
  bass.ks.pick_position = 0.26f;
  bass.ks.exc_brightness = 0.5f;
  bass.ks.vel_to_brightness = 0.6f;
  bass.ks.release_damp_s = 0.08f;
  // Two-polarization beat: a detuned horizontal plane adds the thickness and
  // slow shimmer of a big low string (the sustained members carry it; the
  // percussive slap/pop keep it off).
  bass.ks.polarization = 0.2f;
  bass.body = BodyType::kNone;
  bass.body_mix = 0.0f;
  bass.gain = 1.2f;
  o.bass_fingered = bass;
  // Each strike's burst held to its expected energy left the register profile 5.01 dB off at
  // p90 against a 4.82 bound, a quiet G#1 against the reference; these read 4.77.
  o.bass_fingered.ks.exc_brightness = 0.475f;
  o.bass_fingered.ks.decay_stretch = 0.725f;
  o.bass_fingered.ks.polarization = 0.25f;
  o.bass_fingered.cutoff_hz = 2000.0f;

  // Acoustic upright: darker, softer pluck, a large resonating body.
  o.bass_acoustic = bass;
  o.bass_acoustic.ks.brightness = 0.34f;
  o.bass_acoustic.ks.decay_s = 6.0f;
  o.bass_acoustic.ks.decay_stretch = 0.8f;
  o.bass_acoustic.ks.pick_position = 0.22f;
  o.bass_acoustic.ks.exc_brightness = 0.55f;
  o.bass_acoustic.ks.release_damp_s = 0.1f;
  o.bass_acoustic.cutoff_hz = 4000.0f;
  o.bass_acoustic.body = BodyType::kGuitar;
  o.bass_acoustic.body_mix = 0.45f;
  o.bass_acoustic.gain = 1.2f;
  o.bass_acoustic.amp_env.sustain = 0.809017f;
  // Each strike's burst held to its expected energy left the level range 1.09 dB off the
  // reference's at the median note; the engine default of 1.19 moved to this reads 0.76.
  o.bass_acoustic.ks.velocity_exponent = 1.22f;

  // Pick: near-bridge, bright attack, shorter ring.
  o.bass_picked = bass;
  o.bass_picked.ks.brightness = 0.58f;
  o.bass_picked.ks.decay_s = 4.5f;
  o.bass_picked.ks.decay_stretch = 0.7f;
  o.bass_picked.ks.pick_position = 0.11f;
  o.bass_picked.ks.exc_brightness = 0.85f;
  o.bass_picked.ks.release_damp_s = 0.06f;
  o.bass_picked.cutoff_hz = 5000.0f;
  o.bass_picked.gain = 1.2f;
  // Solved against the reference's own level range, v32 to v127, which the
  // engine default of 1.19 left 4.92 dB narrow.
  o.bass_picked.ks.velocity_exponent = 1.60f;

  // Fretless: rounder, darker, longer glide-friendly ring.
  o.bass_fretless = bass;
  o.bass_fretless.ks.brightness = 0.4f;
  o.bass_fretless.ks.decay_s = 6.0f;
  o.bass_fretless.ks.decay_stretch = 0.78f;
  o.bass_fretless.ks.pick_position = 0.28f;
  o.bass_fretless.ks.exc_brightness = 0.55f;
  o.bass_fretless.ks.release_damp_s = 0.12f;
  o.bass_fretless.cutoff_hz = 2492.54f;
  o.bass_fretless.gain = 1.2f;
  // Solved against the reference's own level range, v32 to v127, which the
  // engine default of 1.19 left 4.01 dB narrow.
  o.bass_fretless.ks.velocity_exponent = 1.53f;
  o.bass_fretless.amp_env.release_ms = 66.73f;

  // Slap Bass 1 (GM 36, thumb): the hard near-bridge attack of the pick voicing
  // driven into the fret-slap limiter — the string knocks the frets, so the
  // over-travel is reflected and buzzes (Rank & Kubin 1997).
  o.bass_slap = o.bass_picked;
  o.bass_slap.ks.brightness = 0.62f;
  o.bass_slap.ks.pick_position = 0.09f;
  o.bass_slap.ks.exc_brightness = 0.92f;
  o.bass_slap.ks.decay_s = 3.8f;
  o.bass_slap.ks.slap = 0.7f;
  o.bass_slap.ks.polarization = 0.0f;  // percussive: the beat would muddy the pop
  o.bass_slap.cutoff_hz = 6000.0f;
  // Solved against the reference's own level range, v32 to v127, which the
  // engine default of 1.19 left 6.65 dB narrow.
  o.bass_slap.ks.velocity_exponent = 1.75f;
  o.bass_slap.amp_env.release_ms = 326.754f;
  o.bass_slap.amp_env.sustain = 0.690983f;

  // Slap Bass 2 (GM 37, pull/pop): a sharper, brighter pop with a harder fret
  // slap and a shorter ring.
  o.bass_pop = o.bass_slap;
  // Keep the slap's 4 kHz decay local to program 36. Match the two patches
  // at hard strikes with headroom for simultaneous notes.
  o.bass_slap.ks.hf_decay_s = 0.072f;
  o.bass_slap.gain = 2.6f;
  o.bass_pop.gain = 2.925f;
  o.bass_pop.ks.brightness = 0.68f;
  o.bass_pop.ks.exc_brightness = 0.922f;
  o.bass_pop.ks.decay_s = 4.13f;  // 6.3 dB/s against the reference, from 8.1
  o.bass_pop.ks.slap = 0.85f;
  // Measured inside 1.7 dB of its reference at the engine default; slap's own
  // value would put it 5 dB wide.
  o.bass_pop.ks.velocity_exponent = 1.19f;
  o.bass_pop.cutoff_hz = 6500.0f;

  // The pick voicing refitted after the slap and pop copies took theirs: each strike's burst
  // held to its expected energy left the register profile 1.12 dB off at the median note against
  // a 1.00 bound, and these read 0.97 with the level range inside its own.
  o.bass_picked.ks.exc_brightness = 0.8375f;
  o.bass_picked.ks.decay_stretch = 0.675f;
  o.bass_picked.ks.pick_position = 0.111f;
  o.bass_picked.ks.vel_to_brightness = 0.625f;
  o.bass_picked.ks.velocity_exponent = 1.62f;
  o.bass_picked.cutoff_hz = 6250.0f;

  // Orchestral harp: strings keep ringing after note-off (no damper grip), plucked near
  // the middle of the string with the flesh of the finger.
  o.harp = steel;
  o.harp.amp_env = fallback_env(1.0f, 0.0f, 1.0f, 1200.0f);
  o.harp.ks.brightness = 0.5f;
  // The module's recordings fall as a straight line in dB at -15.0 (C3) to -16.7 dB/s (C5): an
  // applied fade, not string damping, so the t60 is 3.6 s with almost no stretch across the
  // compass.
  o.harp.ks.decay_s = 3.6f;
  o.harp.ks.decay_stretch = 0.07f;
  // The recordings notch h5 at C3 and D#3 (a pluck at a fifth of the string) and h2/h4 from D#4
  // up (the midpoint): the finger stays near one height as the strings shorten, reaching the
  // midpoint by F3.
  o.harp.ks.pick_position = 0.156f;
  o.harp.ks.pick_position_per_octave = 2.64f;
  o.harp.ks.vel_to_brightness = 0.26385f;
  o.harp.ks.release_damp_s = 0.407461f;
  // A harp's many open strings ring in sympathy (keep the halo), but the strings
  // are plucked with the flesh of the finger and are not stiff or tension-bent.
  o.harp.ks.nail = 0.0f;
  o.harp.ks.dispersion = 0.0f;
  o.harp.ks.tension_mod = 0.0f;
  // One string plane: the recordings decay in a single stage (prompt and late rates within
  // 3 dB/s), where the coupled second polarization put the model's prompt stage 16 dB/s faster.
  o.harp.ks.polarization = 0.0f;
  // The upper partials ring with the fundamental: h5-h8 fall at most 13 dB/s faster than h1-h2
  // in the recordings, where the 0.07 s default had the model's h3-h5 falling at 50-270 dB/s.
  o.harp.ks.hf_decay_s = 2.0f;
  o.harp.body_mix = 0.3f;  // large open soundboard, less boxy than the guitar
  o.harp.amp_env.attack_ms = 2.0517f;
  o.harp.amp_env.release_ms = 150.0f;
  // The recordings' 4-8 kHz share of the first 120 ms rises 34 dB from C3 (-72 dB) to C5
  // (-38 dB), so both the pluck's corner and the voice filter rise with the note.
  o.harp.cutoff_hz = 2000.0f;
  o.harp.key_track = 1.0f;
  o.harp.ks.exc_brightness = 0.0f;
  o.harp.ks.exc_brightness_per_octave = 0.3f;
  o.harp.resonance_q = 0.627799f;
  // Kept from the earlier library reference's v32-v127 level range; the module's recordings
  // hold one velocity per note, so nothing here re-measures it.
  o.harp.ks.velocity_exponent = 1.50f;
  // Not harp physics, which has no damper: 0.1 s stands in for the GM patch's release fade, so the
  // open-string halo stops with the last key up rather than ringing on.
  o.harp.ks.halo_damp_s = 0.1f;

  // Sitar (GM 104): a plucked string over the curved jawari bridge — the
  // grazing bridge contact keeps spraying energy into the upper partials, so
  // the note shimmers and buzzes for its whole long ring.
  NativeSynthPatch& si = o.sitar;
  si.mode = SynthEngineMode::kPluckedString;
  si.amp_env = fallback_env(0.0f, 0.0f, 1.0f, 200.0f);
  si.cutoff_hz = 15735.0f;
  si.plucked_string.buzz = 0.789254f;
  si.plucked_string.brightness = 0.817194f;
  si.plucked_string.decay_s = 5.06967f;
  si.plucked_string.pick_position = 0.0554271f;
  si.gain = 0.8f;
  si.amp_env.release_ms = 125.636f;
  si.plucked_string.decay_stretch = 0.0718769f;
  si.plucked_string.exc_brightness = 0.887714f;
  si.plucked_string.release_damp_s = 0.257539f;
  si.plucked_string.vel_to_brightness = 0.282838f;
  si.resonance_q = 0.866964f;
  si.amp_env.sustain = 1.0f;
  si.stereo_spread = 0.0f;
  o.sitar.plucked_string.velocity_exponent = 0.90f;

  // Banjo (GM 105): steel strings over a stretched head, picked near the bridge
  // with a metal fingerpick. The head is what makes it a banjo and not a bright
  // guitar: a membrane radiates far more efficiently than a wooden box, so the
  // string is drained in about a second where the guitar rings for three and a
  // half, and it drains the fundamental hardest -- which is why what is left is
  // the ping. `BodyType` has no membrane, so the head is carried as that decay
  // and a low body mix rather than as a resonator; a wooden box put underneath
  // it would be the wrong instrument's colour.
  o.banjo = steel;
  // The head drains the string fast, but not as fast as this was doing it: the
  // reference falls 22.9 dB/s where 1.0 gave 73.2, so the ping was over before
  // the instrument's own ring had started.
  o.banjo.ks.decay_s = 3.13f;
  o.banjo.ks.decay_stretch = 0.25f;  // a short neck: the low strings ring little longer
  o.banjo.ks.brightness = 0.8f;
  o.banjo.ks.pick_position = 0.10f;  // picked close to the bridge
  o.banjo.ks.nail = 0.9f;            // a metal fingerpick, harder than a nail
  o.banjo.ks.exc_brightness = 0.95f;
  // 3.13 with the planes coupled took the held-note decay from 1.66 to 0.78 dB/s off (median);
  // 3.2 alone reaches it but puts the aftersound out of its bound.
  o.banjo.ks.body_coupling = 0.6f;
  o.banjo.ks.polarization = 0.4f;
  o.banjo.ks.tension_mod = 0.2f;
  o.banjo.body_mix = 0.12f;
  o.banjo.gain = 1.2f;
  // Solved against the reference's own level range, v32 to v127, which the
  // engine default of 1.19 left 9.88 dB wide.
  o.banjo.ks.velocity_exponent = 0.37f;
  o.banjo.amp_env.attack_ms = 2.99715f;

  // Shamisen (GM 106): the sawari — only a slight graze against the bare wood
  // at the nut — gives a drier, harder buzz than the sitar, over a shorter
  // ring and a hard bachi strike.
  o.shamisen = o.sitar;
  o.shamisen.plucked_string.buzz = 0.763932f;
  o.shamisen.plucked_string.brightness = 0.8f;
  o.shamisen.plucked_string.decay_s = 2.0f;
  o.shamisen.plucked_string.pick_position = 0.24f;
  o.shamisen.gain = 0.8f;
  o.shamisen.amp_env.sustain = 0.690983f;
  o.shamisen.cutoff_hz = 12205.4f;
  o.shamisen.plucked_string.velocity_exponent = 1.48f;

  // Koto (GM 107): long zither strings over movable bridges — mostly a clean
  // plucked ring with just a whisper of bridge buzz.
  o.koto = o.sitar;
  o.koto.plucked_string.buzz = 0.103599f;
  o.koto.plucked_string.brightness = 0.8f;
  o.koto.plucked_string.decay_s = 3.0f;
  o.koto.plucked_string.pick_position = 0.254f;
  o.koto.gain = 0.85f;
  // B is the reference's own, median over notes 52-72. The 4 kHz ring is a fit's
  // with it free against one holding it off: held-out loss 8.09 against 8.42 units.
  o.koto.plucked_string.inharmonicity_b = 1.5e-6f;
  o.koto.plucked_string.hf_decay_s = 0.773278f;
  o.koto.amp_env.release_ms = 623.669f;
  o.koto.amp_env.sustain = 0.881966f;
  o.koto.cutoff_hz = 5872.09f;
  o.koto.plucked_string.decay_stretch = 0.568841f;
  o.koto.plucked_string.exc_brightness = 0.85f;
  o.koto.plucked_string.release_damp_s = 0.771882f;
  o.koto.plucked_string.vel_to_brightness = 0.184803f;
  o.koto.stereo_spread = 0.381966f;
  o.koto.plucked_string.velocity_exponent = 1.14f;

  // Kalimba (GM 108): a plucked steel tine over a wooden box. A tine is a
  // clamped-free cantilever, so its partials are the 1 : 6.27 : 17.5 series the
  // music box's comb tooth already voices and not a harmonic one — which is why
  // this is a bar rather than a string. The differences from the comb are a
  // longer softer tine plucked with the thumb, a much shorter ring, and a box
  // that is most of what a listener actually hears.
  NativeSynthPatch& ka = o.kalimba;
  ka = bar;
  ka.modal.num_modes = 3;
  ka.modal.modes[0] = {1.0f, 1.0f, 1.0f};
  ka.modal.modes[1] = {6.267f, 0.3f, 0.5f};
  ka.modal.modes[2] = {17.55f, 0.1f, 0.3f};
  ka.modal.decay_s = 1.1f;
  ka.modal.decay_stretch = 0.4f;
  ka.modal.strike_brightness = 0.55f;  // a thumbnail, not a mallet
  ka.modal.release_damp_s = 0.5f;      // the tine rings on after the thumb leaves
  ka.amp_env.release_ms = 653.508f;
  ka.body = BodyType::kWoodTube;
  ka.body_mix = 0.45f;
  ka.amp_env.attack_ms = 0.166825f;
  ka.amp_env.sustain = 0.690983f;
  o.kalimba.modal.velocity_exponent = 1.31f;
  o.kalimba.gain = 0.3284f;
  o.kalimba.amp_env.attack_ms = 0.288812f;
  o.kalimba.amp_env.sustain = 0.440983f;
  o.kalimba.body_mix = 0.181153f;
  o.kalimba.cutoff_hz = 6689.62f;
  o.kalimba.modal.decay_stretch = 0.343769f;
  o.kalimba.modal.strike_brightness = 0.274265f;
  o.kalimba.resonance_q = 0.722503f;

  // Harpsichord (GM 6): the jack-and-plectrum engine, voiced as a single 8'
  // choir — one string per key at written pitch. Decay and stretch are regressed
  // on the captured reference's sustained slope over eleven notes (the first
  // second is the loop filter, not the string); the damper is plausible rather
  // than measured, since neither reference could settle it.
  // damping_ref_hz / pluck_8a / plectrum_edge move as one lever: both move the
  // partial stack and the centroid, which a fresh quill at the nut left 21 dB and
  // 92 % over both references. Set together they land inside the reference spread.
  // The comb these cut is real and stays: all three references have one, at the
  // fourth or the fifth partial rather than nowhere. Flattening it to reach the
  // reference's fourth partial gives the voice an even harmonic series that reads
  // as synthetic, and the grid loss does not see the difference.
  o.harpsichord.mode = SynthEngineMode::kHarpsichord;
  o.harpsichord.amp_env = fallback_env(1.0f, 0.0f, 1.0f, 250.0f);
  o.harpsichord.cutoff_hz = 20000.0f;
  o.harpsichord.harpsichord.eight_a = true;
  o.harpsichord.harpsichord.decay_s = 11.6f;
  o.harpsichord.harpsichord.decay_stretch = 0.40f;
  o.harpsichord.harpsichord.hf_damping = 0.45f;
  o.harpsichord.harpsichord.damping_ref_hz = 1600.0f;
  o.harpsichord.harpsichord.pluck_8a = 0.25f;
  o.harpsichord.harpsichord.plectrum_edge = 0.3f;  // a Delrin tongue, part worn
  o.harpsichord.harpsichord.velocity_range_db = 5.0f;
  o.harpsichord.harpsichord.rear_segment_mm = 90.0f;  // the undamped halo
  o.harpsichord.harpsichord.rear_coupling = 0.3f;
  // Inheriting the speaking string's t60 rang this fixed-pitch segment for 22 s
  // at F2, putting late 800-6000 Hz residue 41 dB over the reference; shortening
  // it recovers 28.6 of that and drops the recurrence term from 2.75 to 1.86.
  // The tail is flat from 0.4 s to 2.5 s, so the value is the physics: a short
  // length loaded by the bridge does not ring for a second.
  o.harpsichord.harpsichord.rear_decay_s = 0.6f;
  o.harpsichord.harpsichord.pluck_noise = 0.15f;  // the plectrum leaving the string
  o.harpsichord.harpsichord.damper_s = 0.12f;
  // The board's diffuse field, set on the phrase set rather than the note grid:
  // five of its seven takes land inside the references' own span here, against
  // none before. The top octave still wants it 13 dB louder than a single note
  // does, so this is not yet a register-independent level.
  // Where the board gives out. All three real-instrument slots put FF's
  // fundamental 27 to 30 dB under its own strongest partial and its octave-and-a
  // -fifth's on top, so the wall is between them; 75 Hz takes the bottom three
  // notes' picture from 13.13 to 12.80 and their off-partial energy from 2.67 to
  // 1.41, and leaves the middle and top of the compass where they were. The
  // general-MIDI slot has no such wall and cannot adjudicate this.
  o.harpsichord.harpsichord.board_radiating_from_hz = 75.0f;
  // The board's radiation, without which the voice puts the bare bridge force in
  // the room: at FF the references hold partials 3-10 level with the fundamental
  // and the bridge force alone puts them 13 dB under it. Against the baroque
  // slot this lands the centroid at 0.7 of the references' own spread, from 2.5
  // with no board; both 3.5 and 6 dB/oct sit outside it, one either way.
  o.harpsichord.harpsichord.board_tilt_db_oct = 5.0f;
  // What the board radiates that is not a partial. It moves the tone-to-noise
  // and nothing else — the partial stack and the centroid do not shift over the
  // whole 90 dB of its range — and this is where that lands at the references'
  // own spread, from 7.1 times it with the field off.
  o.harpsichord.harpsichord.board_diffuse_db = -34.0f;
  o.harpsichord.body = BodyType::kGuitar;
  o.harpsichord.body_mix = 0.3f;
  o.harpsichord.gain = 0.30f;
  o.harpsichord.amp_env.attack_ms = 4.89665f;
  o.harpsichord.amp_env.release_ms = 749.288f;
  o.harpsichord.amp_env.sustain = 0.690983f;
  o.harpsichord.harpsichord.bass_foreshortening = 0.35f;

  // GS/GM2 harpsichord registration variations (program 6, bank select). Names
  // follow the GM2 melodic variation table (program_map.cpp): bank 1 octave mix,
  // bank 2 wide, bank 3 with key off. Each derives from the bank-0 8' voice, and
  // each draws a stop rather than colouring one.
  // Bank 1 — octave mix: the 4' choir joins the 8', the brightest and fullest
  // registration. Its top octave carries no dampers on a real instrument.
  o.harpsichord_octave = o.harpsichord;
  o.harpsichord_octave.harpsichord.four = true;
  o.harpsichord_octave.harpsichord.undamped_from_note = 84;
  o.harpsichord_octave.amp_env.attack_ms = 4.89665f;
  o.harpsichord_octave.amp_env.release_ms = 1224.16f;
  // Bank 2 — wide: both 8' choirs drawn and spread across the stereo field. Two
  // unisons tuned by ear are what makes the chorus; one string cannot.
  o.harpsichord_wide = o.harpsichord;
  o.harpsichord_wide.harpsichord.eight_b = true;
  o.harpsichord_wide.stereo_spread = 0.5f;
  o.harpsichord_wide.amp_env.sustain = 0.809017f;
  o.harpsichord_wide.body_mix = 0.611146f;
  // Bank 3 — with key off: the jack dropping back and the damper landing.
  o.harpsichord_keyoff = o.harpsichord;
  o.harpsichord_keyoff.harpsichord.jack_noise = 0.5f;
  o.harpsichord_keyoff.amp_env.attack_ms = 1.8345f;
  o.harpsichord_keyoff.amp_env.release_ms = 250.0f;

  // Drawbar Organ (GM 16): the tonewheel generator at 88 5642 000. A patch of
  // its own rather than the organ family's, which is what makes the
  // registration addressable and gives 18 something to differ from.
  // The stops are the reference's own ladder measured at each drawbar ratio and
  // snapped to the nearest detent: its sub-octaves stand 8.7 dB over the 8',
  // which no registration can express until the 8' itself comes down to 5.
  NativeSynthPatch& dr = o.drawbar_organ;
  dr.mode = SynthEngineMode::kAdditive;
  dr.amp_env = fallback_env(2.0f, 0.0f, 1.0f, 60.0f);
  dr.cutoff_hz = 20000.0f;
  dr.additive.drawbars = {8.0f, 8.0f, 5.0f, 6.0f, 4.0f, 2.0f, 0.0f, 0.0f, 0.0f};
  dr.additive.key_click = 0.4f;
  dr.stereo_spread = 0.2f;
  dr.gain = 0.7f;

  // Percussive Organ (GM 17): the same generator with the percussion tab down.
  // The registration goes back to the bare first three drawbars because that is
  // what the percussion is played against — it borrows the top wheel, so a
  // drawn upper register would fight it. A reference drawbar organ settles both
  // of the remaining choices: its third harmonic stands 33 dB over its own
  // sustain and is spent in 200 ms while the second never leaves the floor, and
  // the transient's time constant measures 45 ms across two takes. The level
  // stays heard — the reference draws a different registration, so its
  // percussion-against-fundamental does not carry across.
  o.percussive_organ = dr;
  o.percussive_organ.additive.drawbars = {8.0f, 8.0f, 8.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
  o.percussive_organ.additive.percussion_harmonic = 3;
  o.percussive_organ.additive.percussion_decay_ms = 45.0f;
  o.percussive_organ.additive.percussion_level = 0.6f;
  o.percussive_organ.additive.click_decay_ms = 17.9829f;

  // Rock Organ (GM 18): the same generator drawn fuller and struck harder — the
  // upper drawbars the base registration leaves in, and the key click that comes
  // with playing them. What separates a rock organ from a jazz one on the real
  // instrument is also the amplifier it is driven through, and that is NOT set
  // here: any drive over zero steps straight to tanh(x)/tanh(1), which on this
  // registration buys 1.7 dB of level for 0.5 dB of crest — a step, not a
  // gradient, so it is a listening decision rather than a fitted one.
  o.rock_organ = dr;
  o.rock_organ.additive.drawbars = {8.0f, 8.0f, 8.0f, 6.0f, 4.0f, 4.0f, 2.0f, 2.0f, 6.0f};
  o.rock_organ.additive.key_click = 0.6f;
  o.rock_organ.gain = dr.gain * 0.85f;  // nine drawbars sounding, not six
  o.drawbar_organ.gain = 0.3794f;
  o.rock_organ.additive.click_decay_ms = 42.6137f;

  // Church organ: a principal chorus of self-oscillating jet flue pipes. Each
  // rank locks its pitch and holds a solid, endless tone while keyed (no decay,
  // no breath-noise wander); the amp envelope just gates the wind on and off.
  o.church_organ.mode = SynthEngineMode::kPipeOrgan;
  o.church_organ.amp_env = fallback_env(120.0f, 0.0f, 1.0f, 380.0f);
  o.church_organ.cutoff_hz = 16640.6f;
  o.church_organ.pipe_organ.tone_decay_s = 8.0f;
  o.church_organ.pipe_organ.breath = 0.775546f;
  o.church_organ.pipe_organ.chiff = 0.38f;
  o.church_organ.pipe_organ.release_damp_s = 0.75f;
  // GM Church Organ: a principal chorus (plenum) — 16' stopped sub for gravity
  // under an 8'+4'+2-2/3'+2' open principal chorus, the upperwork brighter.
  // The upperwork (smaller pipes) radiates more brightly into the room than the
  // wide bass ranks: radiation rises rank by rank, the 16' bourdon staying dark.
  // Levels and brightnesses are fitted against a measured chorus rather than
  // chosen: the upperwork carries most of a plenum's sound and voicing it by ear
  // had left the partial stack 11 dB short of the reference and widening to
  // 21 dB by C7. The 2-2/3' quint sits at its clamp maximum, which is the model
  // saying it cannot supply that rank's share any other way.
  o.church_organ.pipe_organ.rank_count = 6;
  // Foundations back and upperwork forward: the centroid sat 22% under the
  // reference (1.3x the registrations' spread) and now sits at 1.0x, every other
  // gated bound held. Going further overshoots tuning and the partial stack.
  o.church_organ.pipe_organ.ranks[0] = {0.5f, /*stopped=*/true, 0.232389f, 0.28f, 0.0f,
                                        0.0f};                                       // 16'
  o.church_organ.pipe_organ.ranks[1] = {1.0f, false, 0.841979f, 0.85f, 0.0f, 0.3f};  // 8' principal
  o.church_organ.pipe_organ.ranks[2] = {2.0f,      false, 0.636014f,
                                        0.978447f, 0.0f,  0.45f};                    // 4' octave
  o.church_organ.pipe_organ.ranks[3] = {3.0f, false, 0.476471f, 1.0f, 0.0f, 0.55f};  // 2-2/3' quint
  o.church_organ.pipe_organ.ranks[4] = {4.0f,  false, 0.712067f,
                                        0.96f, 0.0f,  0.6f};  // 2' super-octave
  o.church_organ.pipe_organ.ranks[5] = {5.0f,  false, 0.369863f,
                                        0.84f, 0.0f,  0.6f};  // 1-3/5' tierce
  // Inert: the implicit single-rank voicing, read only at rank_count 0, and all
  // three organ patches draw ranks. It was fitted anyway, in the same change
  // that drew them. Left in place because deleting it moves the bank
  // fingerprint and would retire this voice's diagnosis for no change in sound.
  o.church_organ.pipe_organ.brightness = 0.417552f;
  // Treble regulation: thin the upperwork (4'/quint/2'/tierce) toward the treble
  // so the plenum does not turn shrill above C4, while the bass and mid compass
  // keep the full chorus. Over C4 and up, 0.5 regulated far harder than the
  // sampled references: it left the partial stack 1.4x and the brightness 1.2x
  // their spread, where 0.175 leaves them at 1.0x and 0.6x for the same tuning.
  o.church_organ.pipe_organ.keytrack = 0.159364f;
  // Each rank's bore follows its own measured loop lead, so the jet's phase no longer reads the
  // bass flat (the 8' alone sat 4.25 c under at C2 and 0.2 c at C6); what remains is the sag.
  o.church_organ.pipe_organ.loop_phase_servo = true;
  // A touch of wind sag so a full chord breathes, and a gentle tremulant — the
  // slow pressure undulation that keeps a sustained chord alive rather than
  // frozen (heard as faint sidebands around every partial).
  o.church_organ.pipe_organ.wind_sag = 0.25f;
  // Regulated: unregulated, one key of the plenum sat 3.75 c flat for the whole note
  // (the gate's tuning median), where the reference holds its pitch from 0.25 s on.
  o.church_organ.pipe_organ.wind_regulated = true;
  o.church_organ.pipe_organ.tremulant_rate_hz = 4.8f;
  o.church_organ.pipe_organ.tremulant_depth = 0.18f;
  o.church_organ.stereo_spread = 0.55f;
  // 0.45 under the unregulated wind, which held one key 12.5% under pressure.
  o.church_organ.gain = 0.394f;
  o.church_organ.amp_env.attack_ms = 73.4498f;
  o.church_organ.pipe_organ.chiff_ms = 11.0175f;
  o.church_organ.pipe_organ.ranks[0].level = 0.482067f;
  o.church_organ.pipe_organ.ranks[0].radiation = 0.190983f;
  o.church_organ.pipe_organ.ranks[1].radiation = 0.494427f;
  o.church_organ.pipe_organ.ranks[1].reed = 0.190983f;
  o.church_organ.pipe_organ.ranks[2].brightness = 0.669987f;
  o.church_organ.pipe_organ.ranks[2].radiation = 0.587132f;
  o.church_organ.pipe_organ.ranks[3].brightness = 0.603492f;
  o.church_organ.pipe_organ.ranks[3].radiation = 0.412868f;

  // Reed Organ (GM 20): a true free reed — the metal tongue swings through its
  // slot under steady bellows pressure. Harmonium colour: a mellow plate, soft
  // tongues, and a slow bellows take-up with just a hint of wet-tuned beating.
  //
  // The four free reeds all take the slot flow rather than the saw shaper,
  // which is what carries their references' second partial over the first and
  // the null near the seventh; the saw could reach neither. The harmonium's
  // slot is the widest of them, and its null the lowest.
  o.reed_organ.mode = SynthEngineMode::kFreeReed;
  o.reed_organ.amp_env = fallback_env(30.0f, 0.0f, 1.0f, 120.0f);
  o.reed_organ.cutoff_hz = 20000.0f;
  o.reed_organ.free_reed.brightness = 0.60f;
  o.reed_organ.free_reed.reed_stiffness = 0.40f;
  // One reed per note: the reference's partials carry no second line.
  o.reed_organ.free_reed.detune = 0.0f;
  // Breath turbulence at 0.12 left the model 9 dB noisier than the reference;
  // 0.03 brings the tone-to-noise level with it.
  o.reed_organ.free_reed.breath_noise = 0.03f;
  o.reed_organ.free_reed.breath_pressure = 0.7f;
  o.reed_organ.free_reed.attack_ms = 30.0f;
  o.reed_organ.free_reed.release_ms = 120.0f;
  o.reed_organ.free_reed.slot_duty = 0.56f;
  o.reed_organ.free_reed.slot_return = 0.8f;
  o.reed_organ.free_reed.slot_gap = 0.41f;
  o.reed_organ.stereo_spread = 0.18f;
  o.reed_organ.gain = 0.42f;
  o.reed_organ.amp_env.attack_ms = 11.2394f;
  o.reed_organ.amp_env.release_ms = 73.4498f;
  o.reed_organ.amp_env.sustain = 0.809017f;
  o.reed_organ.free_reed.velocity_exponent = 1.00f;

  // Accordion (GM 21): the same free reed on a narrower slot. It voiced off the
  // harmonium's patch until the two were measured apart — the accordion's null
  // sits an octave higher, which is a slot half the width, and no single duty
  // put both inside their references.
  o.accordion = o.reed_organ;
  o.reed_organ.gain = 1.104f;
  // A three-reed musette, measured: the centre on the note, the sides 14 c
  // either way at A4 with the beat rate growing as f0^0.77, at half the level.
  o.accordion.free_reed.detune = 0.9f;
  o.accordion.free_reed.musette_flat = true;
  o.accordion.free_reed.musette_taper = 0.23f;
  o.accordion.free_reed.musette_partner_level = 0.5f;
  o.accordion.free_reed.slot_duty = 0.349017f;
  o.accordion.free_reed.slot_return = 0.59139f;
  o.accordion.free_reed.slot_gap = 0.0382149f;
  o.accordion.free_reed.slot_swing = 3.0f;
  o.accordion.free_reed.radiation_keytrack = 1.0f;
  o.accordion.amp_env.attack_ms = 49.5352f;
  o.accordion.amp_env.release_ms = 2424.87f;
  // The bellows carries the onset: a VCA sustain under 1 was a 12-17 dB spike.
  o.accordion.amp_env.sustain = 1.0f;
  o.accordion.free_reed.onset_breath_overshoot_db = 5.5f;
  o.accordion.free_reed.onset_breath_overshoot_key_db = -3.0f;
  o.accordion.free_reed.onset_breath_settle_ms = 250.0f;
  o.accordion.cutoff_hz = 2068.1f;
  o.accordion.free_reed.attack_ms = 30.0f;
  o.accordion.free_reed.breath_noise = 0.0118062f;
  o.accordion.free_reed.breath_pressure = 0.372382f;
  o.accordion.free_reed.brightness = 0.551186f;
  o.accordion.free_reed.radiation = 1.0f;
  o.accordion.free_reed.release_ms = 63.9651f;
  o.accordion.free_reed.vel_to_breath = 0.927186f;
  o.accordion.resonance_q = 0.83474f;
  o.accordion.free_reed.velocity_exponent = 0.72f;

  // Harmonica (GM 22): a small, bright free reed right at the mouth — stiff
  // little tongues speak fast with a buzzy edge. The player's cupping hands are
  // why it radiates as less than a free monopole where the bellows instruments
  // measure as one.
  o.harmonica = o.accordion;
  // The accordion's musette, swing, register law and bellows swell stay behind.
  o.harmonica.free_reed.slot_swing = 0.0f;
  o.harmonica.free_reed.radiation_keytrack = 0.0f;
  o.harmonica.free_reed.onset_breath_overshoot_db = 0.0f;
  o.harmonica.amp_env = fallback_env(12.0f, 0.0f, 1.0f, 90.0f);
  o.harmonica.free_reed.brightness = 0.86f;
  o.harmonica.free_reed.reed_stiffness = 0.65f;
  // One reed per note: the reference's partials carry no second line.
  o.harmonica.free_reed.detune = 0.0f;
  o.harmonica.free_reed.attack_ms = 4.0038f;
  o.harmonica.free_reed.release_ms = 90.0f;
  o.harmonica.free_reed.radiation = 0.35f;
  o.harmonica.free_reed.breath_noise = 0.05f;
  // No vibrato: the reference's f0 holds within 0.1 c, and an 8 c LFO read as
  // 15 dB of sideband noise. Unsmeared, h2-h6 stood 3.6 dB high; the slot below
  // takes them back down with the brightness held inside its bound.
  o.harmonica.free_reed.slot_duty = 0.405f;
  o.harmonica.free_reed.slot_return = 1.5f;
  o.harmonica.free_reed.slot_gap = 0.02f;
  o.harmonica.stereo_spread = 0.12f;
  o.harmonica.gain = 0.2607f;
  o.harmonica.amp_env.attack_ms = 35.9658f;
  o.harmonica.amp_env.release_ms = 55.0874f;
  o.harmonica.cutoff_hz = 10535.1f;
  o.harmonica.free_reed.velocity_exponent = 0.84f;
  o.harmonica.free_reed.breath_pressure = 0.666441f;

  // Bandoneon (GM 23): the tango free reed, dry-tuned — the reference holds one
  // reed line per note, so there is no musette; a darker plate and a harder
  // bellows are what set it apart from the accordion.
  o.bandoneon = o.accordion;
  o.accordion.gain = 0.6816f;
  // The accordion's musette, swing, register law and bellows swell stay behind.
  o.bandoneon.free_reed.slot_swing = 0.0f;
  o.bandoneon.free_reed.radiation_keytrack = 0.0f;
  o.bandoneon.free_reed.onset_breath_overshoot_db = 0.0f;
  o.bandoneon.amp_env = fallback_env(24.0f, 0.0f, 1.0f, 120.0f);
  o.bandoneon.free_reed.brightness = 0.55f;
  o.bandoneon.free_reed.reed_stiffness = 0.45f;
  // One reed per note: the reference's partials carry no second line.
  o.bandoneon.free_reed.detune = 0.0f;
  o.bandoneon.free_reed.release_ms = 52.0f;
  o.bandoneon.free_reed.breath_noise = 0.02f;
  o.bandoneon.stereo_spread = 0.22f;
  o.bandoneon.gain = 0.44f;
  o.bandoneon.amp_env.sustain = 0.663119f;
  o.bandoneon.cutoff_hz = 6198.41f;
  o.bandoneon.drive = 0.118034f;
  o.bandoneon.free_reed.breath_pressure = 0.803223f;
  o.bandoneon.amp_env.attack_ms = 13.0826f;
  o.bandoneon.free_reed.attack_ms = 48.0506f;
  o.bandoneon.free_reed.velocity_exponent = 0.95f;

  // Orchestra Hit (GM 55): a sharp tutti stab. The ensemble family's slow pad
  // is the wrong envelope, so this overrides to a bright detuned-saw chord with
  // a fast attack and a snappy filter decay — a synthetic stab, not a section.
  NativeSynthPatch& oh = o.orchestra_hit;
  oh.waveform = VaWaveform::kSaw;
  oh.unison = 1;
  oh.detune_cents = 42.7244f;
  oh.drift_cents = 3.75738f;
  oh.amp_env = fallback_env(2.0f, 320.0f, 0.0f, 180.0f);
  oh.cutoff_hz = 4615.74f;
  oh.filter_env = fallback_env(1.0f, 220.0f, 0.0f, 180.0f);
  oh.env_to_cutoff_cents = 3357.81f;
  oh.key_track = 0.4f;
  oh.vel_to_cutoff_cents = 1999.86f;
  oh.stereo_spread = 0.227079f;
  oh.gain = 0.6408f;
  oh.amp_env.attack_ms = 0.380382f;
  // A stab is short, but 40 ms is a click: the reference's hit is still usable
  // 0.77 s in where this one was done in 0.09. The two envelopes move together
  // because the filter's fall is what makes the stab read as an orchestra.
  oh.amp_env.decay_ms = 450.0f;
  oh.drift_rate_hz = 2.25699f;
  oh.filter_env.attack_ms = 6.73709f;
  oh.filter_env.decay_ms = 490.0f;
  oh.resonance_q = 0.765154f;
  oh.va.velocity_exponent = 1.63f;

  // Tremolo Strings (GM 44): the string-section pad under a measured-bow
  // amplitude tremolo (LFO2 -> amp) — the section shudders rather than
  // re-attacking per stroke.
  NativeSynthPatch& trem = o.tremolo_strings;
  trem.waveform = VaWaveform::kSaw;
  trem.unison = 4;
  trem.detune_cents = 12.0f;
  trem.drift_cents = 4.0f;
  trem.amp_env = fallback_env(60.0f, 300.0f, 0.85f, 300.0f);
  trem.cutoff_hz = 3800.0f;
  trem.key_track = 0.3f;
  trem.lfo2_rate_hz = 9.0f;
  trem.mod_matrix.routes[0] = {ModSource::kLfo2, ModDestination::kAmpGain, 0.45f};
  trem.stereo_spread = 0.5f;
  trem.amp_env.attack_ms = 98.0261f;
  trem.amp_env.decay_ms = 183.625f;
  trem.amp_env.release_ms = 183.625f;
  o.tremolo_strings.gain = 0.1512f;

  // Pizzicato Strings (GM 45): a plucked violin-family string — short KS ring
  // into the violin corpus, mid-string finger pluck.
  NativeSynthPatch& pz = o.pizzicato;
  pz.mode = SynthEngineMode::kKarplusStrong;
  pz.amp_env = fallback_env(1.0f, 0.0f, 1.0f, 200.0f);
  pz.cutoff_hz = 20000.0f;
  pz.ks.brightness = 0.48f;
  // The one plucked voice the bank was ringing too LONG: a finger on a bowed
  // string under tension gives 160.6 dB/s on the reference against the 81.0 this
  // was producing, so half a second of it sat past where the section had stopped.
  pz.ks.decay_s = 0.35f;
  pz.ks.decay_stretch = 0.55f;
  pz.ks.pick_position = 0.33f;
  pz.ks.exc_brightness = 0.6f;
  pz.ks.vel_to_brightness = 0.5f;
  pz.ks.release_damp_s = 0.06f;
  pz.ks.nail = 0.3f;  // finger flesh
  // Each strike's burst held to its expected energy left the level range 2.30 dB narrow and the
  // centroid 9.2% off at the median; at these two they read 1.04 dB and 7.0%.
  pz.ks.pluck_style = 0.5f;
  pz.ks.velocity_exponent = 1.35f;
  pz.body = BodyType::kViolin;
  pz.body_mix = 0.4f;
  pz.stereo_spread = 0.3f;
  pz.gain = 1.3f;
  pz.amp_env.attack_ms = 1.63377f;
  pz.amp_env.sustain = 0.690983f;

  // Timpani (GM 47): a note-tracked kettledrum — full membrane mode set, long
  // pitched ring under a soft mallet thud, no snare/noise wash.
  NativeSynthPatch& tp = o.timpani;
  tp.mode = SynthEngineMode::kPercussion;
  tp.amp_env = fallback_env(0.5f, 1800.0f, 0.0f, 500.0f);
  tp.cutoff_hz = 20000.0f;
  tp.percussion.num_modes = 5;
  tp.percussion.mode_decay_s = 1.1f;
  tp.percussion.tone_gain = 1.0f;
  tp.percussion.pitch_drop = 0.15f;
  tp.percussion.pitch_drop_ms = 40.0f;
  tp.percussion.noise_gain = 0.25f;
  tp.percussion.noise_decay_ms = 25.0f;
  tp.percussion.noise_cutoff_hz = 600.0f;
  tp.percussion.noise_output = SynthFilterOutput::kLowpass;
  // Struck the timpani way: about a quarter in from the rim, so the pitched
  // ring modes dominate over the centre thump.
  tp.percussion.strike_r = 0.6f;
  tp.stereo_spread = 0.15f;
  tp.gain = 1.2f;
  tp.amp_env.attack_ms = 0.0556611f;
  tp.amp_env.decay_ms = 2940.78f;

  // Choir Aahs (GM 52): a glottal source sung through the open /a/ formant
  // bank — the vowel tract is what separates "aah" from a string pad. The
  // section swells in slowly with a singer's own vibrato.
  NativeSynthPatch& ch = o.choir_aahs;
  ch.mode = SynthEngineMode::kVocal;
  ch.amp_env = fallback_env(200.0f, 400.0f, 0.9f, 400.0f);
  ch.cutoff_hz = 20000.0f;
  ch.vocal.vowel = 0;  // /a/
  ch.vocal.brightness = 0.55f;
  ch.vocal.vibrato_depth = 0.30f;
  ch.vocal.breath_noise = 0.12f;
  ch.vocal.attack_ms = 200.0f;
  ch.vocal.release_ms = 400.0f;
  ch.stereo_spread = 0.6f;
  ch.gain = 0.6f;
  ch.amp_env.attack_ms = 599.43f;
  ch.amp_env.decay_ms = 1198.86f;
  ch.amp_env.release_ms = 653.508f;
  ch.amp_env.sustain = 0.541641f;
  ch.drive = 0.0f;
  ch.resonance_q = 0.707f;
  o.choir_aahs.vocal.velocity_exponent = 1.15f;

  // Voice Oohs (GM 53): the same voice with a nearly closed mouth — the /u/
  // vowel, darker and more covered.
  o.voice_oohs = ch;
  o.voice_oohs.vocal.vowel = 4;  // /u/
  o.voice_oohs.vocal.brightness = 0.317884f;
  o.voice_oohs.vocal.vibrato_depth = 0.243867f;
  o.voice_oohs.gain = 0.65f;
  o.voice_oohs.amp_env.attack_ms = 73.9883f;
  o.voice_oohs.amp_env.decay_ms = 1662.53f;
  o.voice_oohs.amp_env.release_ms = 552.175f;
  o.voice_oohs.amp_env.sustain = 0.657904f;
  o.voice_oohs.cutoff_hz = 3849.86f;
  o.voice_oohs.drive = 0.0f;
  o.voice_oohs.resonance_q = 0.622076f;
  o.voice_oohs.vocal.attack_ms = 372.937f;
  o.voice_oohs.vocal.breath_noise = 0.0970435f;
  o.voice_oohs.vocal.release_ms = 544.671f;
  o.voice_oohs.vocal.vibrato_rate_hz = 2.28646f;
  o.voice_oohs.vocal.velocity_exponent = 1.10f;

  // Synth Voice (GM 54): a brighter, steadier synthetic vowel — the forward
  // /i/ with a quicker swell and less vibrato wobble.
  o.synth_voice = ch;
  o.synth_voice.vocal.vowel = 2;  // /i/
  o.synth_voice.vocal.brightness = 0.322159f;
  o.synth_voice.vocal.vibrato_depth = 0.174457f;
  o.synth_voice.vocal.attack_ms = 1911.71f;
  o.synth_voice.vocal.release_ms = 237.098f;
  o.synth_voice.amp_env = fallback_env(120.0f, 300.0f, 0.9f, 300.0f);
  o.synth_voice.amp_env.attack_ms = 264.603f;
  o.synth_voice.amp_env.decay_ms = 503.09f;
  o.synth_voice.amp_env.release_ms = 4226.4f;
  o.synth_voice.amp_env.sustain = 0.519516f;
  o.synth_voice.cutoff_hz = 10167.3f;
  o.synth_voice.resonance_q = 3.04343f;
  o.synth_voice.vocal.breath_noise = 0.446584f;
  o.synth_voice.vocal.vibrato_rate_hz = 4.77251f;
  o.synth_voice.stereo_spread = 0.316633f;
  o.synth_voice.vocal.velocity_exponent = 1.19555f;
}

}  // namespace sonare::midi::synth::detail
