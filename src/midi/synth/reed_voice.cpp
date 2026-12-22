#include "midi/synth/reed_voice.h"

#include <algorithm>
#include <cmath>
#include <complex>

#include "midi/synth/pitch.h"
#include "midi/synth/string_loop.h"
#include "midi/synth/wind_loop_peak.h"
#include "rt/biquad_design.h"
#include "util/constants.h"
#include "util/dsp_primitives.h"
#include "util/tunable.h"

namespace sonare::midi::synth {

using sonare::constants::kDefaultDawSampleRate;

namespace {

using sonare::constants::kTwoPi;

// Mouth-pressure calibration: a reed self-oscillates only inside a narrow
// pressure BAND, and the oscillation is STRONGEST right at the edge of the
// beating threshold — the reed table's operating point (roughly offset +
// |slope|*breath) sits just below the +1 clamp, where the reed nearly closes on
// each cycle. Too little and the tone is a whisper; too much clamps the reed
// shut and it goes silent. The breath and reed-table spans are calibrated
// together so the WHOLE exposed knob range lands in that strong band ([~0.88,
// ~0.99]) — the knobs colour the tone, they do not gate it on and off. Dynamic
// LOUDNESS is not taken from pushing the breath toward shutoff (a real reed's
// usable pressure range is narrow); it comes from the voice's velocity / amp
// VCA around this core, so breath varies only mildly with the note. breath =
// base + span*level.
SONARE_TUNABLE(kBreathBase, 0.82f);
SONARE_TUNABLE(kBreathSpan, 0.08f);

// Reed table from the stiffness / opening knobs (STK Clarinet: offset ~0.7 rest
// opening, slope ~-0.3 stiffness). A stiffer reed = a steeper (more negative)
// slope = a brighter, buzzier tone; a smaller opening = a larger offset. The
// spans are deliberately small so no knob combination pushes the operating point
// past the clamp (silent) or far below the threshold (a whisper).
SONARE_TUNABLE(kReedOffsetMin, 0.68f);
SONARE_TUNABLE(kReedOffsetSpan, 0.04f);  // offset = min + span*(1 - opening)
SONARE_TUNABLE(kReedSlopeBase, 0.25f);
SONARE_TUNABLE(kReedSlopeSpan, 0.05f);  // slope = -(base + span*stiffness)

// Bell reflection loss from damping: < 1 so the loop is stable (the breath
// replenishes it). Low damping = a purer, more sustained bore.
SONARE_TUNABLE(kLossBase, 0.99f);
SONARE_TUNABLE(kLossSpan, 0.09f);
SONARE_TUNABLE(kLossFloor, 0.80f);
SONARE_TUNABLE(kLossCeil, 0.999f);

// Bell loop-lowpass depth: brightness maps to the SHIPPED one-pole pole (a
// brighter bell reflects more upper partials). Consumed only as the anchor
// input to the frequency-referenced law below, never applied to the render
// pole directly (a pole is a count of samples, not a brightness value).
SONARE_TUNABLE(kBellPoleSpan, 0.7f);
// Coupled bell: how far brightness moves the corner, in octaves. Seeded off the
// mapping above at its midpoint, whose slope there is 2.75 octaves per unit.
SONARE_TUNABLE(kBellBrightOct, 2.75f);
// Lowest coupled-bell corner, in multiples of the note: above corner/2 the corner follows the note.
// A viability bound at its smallest sufficient value: at 1 the cylinder's top sank 23 cents, and
// 4 over-supports the clarinet's top-register h3 by 10-15 dB against its reference.
SONARE_TUNABLE_RANGE(kBellCornerMinHarmonic, 2.0f, 1.0f, 8.0f);
// Share of the radiation highpass's loss at the fundamental given back (exponent,
// 1 = all of it), seeded at the brass engine's 0.35.
SONARE_TUNABLE(kBellRadiationNorm, 0.35f);
// Flat make-up for what radiating costs: a 1 kHz corner took the held RMS of the
// ten reed programs down a median 3.75 dB (1.9 at 500 Hz, 6.6 at 2 kHz), which
// this restores. Loudness only; the patch gain carries the rest.
SONARE_TUNABLE(kBellRadiationMakeup, 1.54f);

// Zc * effective reed area * rest aperture / closing pressure, in seconds.
// Multiplying by the normalized closure velocity gives a pressure fraction.
SONARE_TUNABLE(kReedSweepSeconds, 0.000018f);
constexpr float kReedSweepBandwidthHz = 2500.0f;
// Approximate the change in radiated balance across the clarion break.
// Sounding frequency is a proxy for fingering. It only weights the output,
// so even an octave bend leaves the valve and bore feedback untouched.
SONARE_TUNABLE(kReedEvenSweep, 5.0f);
SONARE_TUNABLE(kReedRegisterTilt, 0.90f);
constexpr float kReedRegisterBlendLowHz = 330.0f;
constexpr float kReedRegisterBlendHighHz = 590.0f;
constexpr float kReedForteStart = 0.70f;
constexpr float kReedForteSpan = 0.22f;

// A stronger clarinet blow raises the upper partials faster than the fundamental.
// This bounded radiation-side tilt follows the smoothed breath level.
SONARE_TUNABLE(kReedTiltDepth, 5.0f);
SONARE_TUNABLE(kReedTiltHz, 2500.0f);
// Slow breath movement reaches its full depth at the voiced turbulence level.
// Unlike broadband noise its amplitude is independent of the sample rate.
SONARE_TUNABLE(kReedBreathWander, 0.08f);
constexpr float kReedWanderNoiseReference = 0.0015f;
constexpr double kReedBreathWanderRateHz = 3.5;
constexpr uint64_t kReedBreathWanderStream = 0x5245454457414E44ULL;
// The reed's upper partials speak after the fundamental as the mouthpiece
// transient settles. Start its radiated tilt near the fundamental, then open
// the filter over the first part of a tongued note.
SONARE_TUNABLE(kReedBloomMs, 150.0f);
// Shorter air columns settle in fewer milliseconds.
SONARE_TUNABLE(kReedBloomHighMs, 80.0f);
SONARE_TUNABLE(kReedBloomCornerFraction, 0.65f);
// Compensate part of the onset low-pass loss at the sounding fundamental.
SONARE_TUNABLE(kReedBloomMakeup, 0.60f);
SONARE_TUNABLE(kReedBloomRiseMs, 40.0f);
// Time to shed 95% of the drive when the tongue stops a still-forming note.
SONARE_TUNABLE(kReedTongueStopMs, 18.0f);

// Live-control smoothing time (ms): the per-sample ramp of breath / brightness
// toward their CC targets — fast enough to feel immediate, slow enough to never
// zipper.
SONARE_TUNABLE(kControlSmoothMs, 8.0f);

// Breath turbulence depth (a light seeded jitter on the mouth pressure).
SONARE_TUNABLE(kBreathNoiseDepth, 0.08f);

// Onset chiff depth (the reed's initial "speak" noise burst) and the level of
// the seeded burst pre-filled into the bore so the note speaks promptly.
SONARE_TUNABLE(kChiffDepth, 0.5f);
SONARE_TUNABLE(kBorePrefill, 0.02f);
// The cylinder's low-loss loop holds the seed for the whole note: unseeded, the
// clarinet reads 1.7 dB cleaner and its slowest onset falls 171 -> 85 ms, while
// the conical voices lose onset and tuning without it.
SONARE_TUNABLE(kBorePrefillCylinder, 0.0f);

// In-loop sub-fundamental highpass: the conical (positive-feedback) comb has a
// DC mode that does not radiate, and the breath DC drives the reed, so the loop
// must shed the accumulated offset. A fixed ~10 Hz corner leaves the whole
// sub-fundamental region (tens of Hz) barely damped, and at high pitch — where
// the loop is short and the fundamental sits far above the corner — the rectified
// reed drive excites a slow relaxation limit cycle down there, swamping the tone
// with a sub-audio rumble. The corner therefore tracks the pitch (a fraction of
// f0): it stays far enough below the fundamental to leave the tone's phase / tune
// essentially untouched, while rising with the note so nothing below the
// fundamental can resonate.
SONARE_TUNABLE(kHpCornerFracF0, 0.06f);
// Corner floor (Hz). At 10 Hz the bassoon's low Bb (58 Hz) lost 0.12 dB per round trip at its
// fundamental and nothing at the octave, so the note handed itself to the octave over two
// seconds; at the cylinder's 3 Hz its fundamental holds within 0.3 dB.
SONARE_TUNABLE(kHpCornerFloorHz, 3.0f);
// The cylinder's corner, fixed: at 10 Hz the blocker's sag over a half period (pi*fc/f0, 48% at
// note 36) shaped the wave and read +12 cents at 48; at 3 Hz the note sits within 2.6 cents
// from 42 up and the regimes the reed tests guard hold, which 1 Hz (24 kHz floor) does not.
SONARE_TUNABLE(kHpCornerCylinderHz, 3.0f);
// Share of the highpass phase lead folded into the loop compensation: all of it moves the
// period where the bore runs sinusoidal, less where it runs square. At 48 kHz 1.0 sits the
// cone 10 cents flat around note 65 and 0.5 up to 9 sharp at 108; 0.75 holds 44..108 within 5.
SONARE_TUNABLE(kHpCompScale, 0.75f);
// The same fraction for the Bernoulli valve, which oscillates on a different
// waveform and so turns a different part of that phase delay into the shift the
// compensation removes. Measured over the baritone's grid: at the table's 0.5
// the valve sits 17.4 cents flat at the bottom of it and 6.3 at the top.
SONARE_TUNABLE(kHpCompScaleValve, 0.1f);
// Widest the Bernoulli valve's channel opens, as a fraction of its rest opening. Held at rest:
// lifting it moves baritone and bassoon, whose openings pass rest on about a fifth of samples.
constexpr float kValveOpeningCeiling = 1.0f;

// Output trim: the raw bore pressure sits near unity already (the reed table is
// bounded to [-1,1]), so only a gentle scale brings a forte note into the other
// engines' range.
SONARE_TUNABLE(kOutputScale, 0.9f);

// --- 4a dynamic (mass-spring) reed (only when params.dynamic_reed) ---
// Reed natural frequency (Hz) = base + span*reed_resonance: a cane reed's own
// resonance sits well above the played fundamental (clarinet reeds ~2-3 kHz), so
// it boosts the partials near it rather than the fundamental.
SONARE_TUNABLE(kReedResBaseHz, 1500.0f);
SONARE_TUNABLE(kReedResSpanHz, 2000.0f);
// Reed resonator pole radius (Q) and how strongly its displacement biases the
// (sharp) reed table's operating point. Kept small so the loop stays bounded —
// the bias only nudges the already-clamped table, never adds unbounded gain.
SONARE_TUNABLE(kReedResR, 0.985f);  // pole radius voiced at kLossVoicedSr, mapped in start()
SONARE_TUNABLE(kReedCouple, 0.15f);
// Damping qr of the dynamic VALVE. Under 1.05 the reed outruns the bore at its
// own frequency and the lowest bright note speaks there instead — a squeak the
// cliff for which is sharp, so the default stands clear rather than on its edge.
SONARE_TUNABLE(kReedValveDamping, 1.2f);
// Mouth-pressure level at which the tongue leaves the reed; until then the reed
// is pinned shut, so it starts its swing from a closed channel rather than from
// equilibrium. 0 = the tongue is already off at note-on.
SONARE_TUNABLE(kTongueReleaseLevel, 0.5f);
// Fraction of the dynamic valve's group delay that turns into a pitch shift. Only the opening is
// delayed and the flow's square root is not, so the loop sees far less lag than the reed alone
// carries; read against the cone, which holds within 1.3 cents of the static valve here.
SONARE_TUNABLE(kReedValveCompScale, 0.165f);

// --- 4b register vent (only when params.register_vent > 0) ---
// Low-band follower corner (Hz): the follower tracks the loop's low content so
// it can be subtracted out, damping the fundamental toward the register break.
SONARE_TUNABLE(kRegVentCornerHz, 700.0f);
// Maximum fraction of the low band subtracted from the reflection at full vent.
// Capped below 1 so even a fully-open register stays audible (venting loses
// energy, so a register note is quieter and thinner, but never silent).
SONARE_TUNABLE(kRegVentMax, 0.7f);

// --- 4c growl (only when params.growl > 0) ---
// Growl LFO rate (Hz): the sub-audio flutter/hum that sidebands the tone.
SONARE_TUNABLE(kGrowlRateHz, 28.0f);
// Maximum breath modulation depth at full growl.
SONARE_TUNABLE(kGrowlDepthMax, 0.5f);

// --- 4d growth cone (only when params.conical && params.cone_growth > 0) ---
// Throat integrator corner as a multiple of the fundamental: the apex's 1/r
// amplification is a low-frequency term, so the integrator low-passes the bore
// output just above the fundamental (blooming the fundamental and the lowest
// couple of partials, note-independently, rather than only the sub-bass of a
// fixed-corner filter). The pole is < 1 so the integrator is unconditionally
// bounded (the practical bounded form of the lossless pole-on-circle apex
// integrator Smith's TIIR filters would otherwise be needed to tame).
SONARE_TUNABLE(kConeThroatMult, 1.6f);
// Radiation-side throat gain at full growth: how strongly the recovered
// low-frequency pressure is added back at the output. Output-side (not in the
// loop), so it colours the radiated tone without touching the resonance — the
// tuning and stability are unchanged by construction.
SONARE_TUNABLE(kConeGrowthGain, 1.4f);

// --- 4e tonehole junction (only when params.tonehole > 0) ---
// Hole position as a fraction of the bore length (reed->hole over reed->bell). A third of the way
// down is the node of a cylinder's twelfth; half-way is the node of the odd modes of the cone's
// full-period comb, so the hole there takes from the even ones. At the bell it selects nothing.
SONARE_TUNABLE(kToneholeFracCylinder, 0.333333f);
SONARE_TUNABLE(kToneholeFracCone, 0.5f);
// Hole area over bore area at a fully open hole (ratio). The junction reflects -d/(2+d), passive
// for any d >= 0. At 0.5 the cone's even modes keep 0.73 of a round trip at the baritone's
// opening, the even-to-odd contrast that voice was fitted with.
SONARE_TUNABLE(kToneholeAreaRatio, 0.5f);
// Samples the hole keeps clear of the bore read, whose stencil has to lie past both shunts.
constexpr float kToneholeReadMargin = 4.0f;

float clarion_weight(float hz) noexcept {
  const float position = std::clamp(
      (hz - kReedRegisterBlendLowHz) / (kReedRegisterBlendHighHz - kReedRegisterBlendLowHz), 0.0f,
      1.0f);
  return position * position * (3.0f - 2.0f * position);
}

/// The reed's own natural frequency (Hz) from the patch knob, held below
/// Nyquist. Shared by the two roles the reed plays so they cannot drift apart.
float reed_natural_hz(float resonance01, float srf) noexcept {
  const float res01 = std::clamp(resonance01, 0.0f, 1.0f);
  return std::min(kReedResBaseHz + kReedResSpanHz * res01, 0.45f * srf);
}

}  // namespace

void ReedVoiceCore::start(const ReedPatchParams& params, double sample_rate, uint8_t note,
                          Velocity16 velocity, uint64_t seed) noexcept {
  const double host_sr = sample_rate > 0.0 ? sample_rate : kDefaultDawSampleRate;
  // The loop runs at the smallest multiple of the host rate whose bore line clears its floor;
  // everything below is built for that internal rate.
  const int factor = settle_loop_oversample(
      [&](int f) { return configure(params, host_sr * f, note, velocity, seed); });
  decimator_.configure(factor);
}

LoopBudget ReedVoiceCore::configure(const ReedPatchParams& params, double sr, uint8_t note,
                                    Velocity16 velocity, uint64_t seed) noexcept {
  const float srf = static_cast<float>(sr);
  sample_rate_ = sr;
  noise_ = VoiceRandomSequence(seed);
  killed_ = false;
  drive_index_ = 0;
  release_drive_index_ = 0;
  lp_state_ = 0.0f;
  bell_lp_.reset();
  bell_hp_.reset();
  bore_.out = 0.0f;
  dc_x1_ = 0.0f;
  dc_y1_ = 0.0f;
  reed_sweep_alpha_ = 0.0f;
  reed_sweep_closure_ = 0.0f;
  reed_sweep_velocity_ = 0.0f;
  reed_even_closure_ = 0.0f;
  reed_even_velocity_ = 0.0f;
  reed_tilt_alpha_ = 0.0f;
  reed_tilt_lp_state_ = 0.0f;
  reed_tilt_h0_real_ = 0.0f;
  reed_tilt_h0_mag_sq_ = 0.0f;

  const float f0 = note_to_hz(note);
  const float period = srf / std::max(1.0f, f0);
  // Bore topology: a cylinder (clarinet) is a negative-feedback comb of half the
  // period -> odd harmonics; a cone (sax/oboe/bassoon), approximated as an open
  // pipe, is a positive-feedback comb of the full period -> full harmonics.
  if (params.conical) {
    bore_.period = period;
    sign_ = 1.0f;
  } else {
    bore_.period = 0.5f * period;
    sign_ = -1.0f;
  }

  const float vel01 = velocity.f7() / 127.0f;
  // Mouth pressure = the dynamic level: the patch breath blended with the struck
  // velocity by vel_to_breath.
  const float vel_to_breath = std::clamp(params.vel_to_breath, 0.0f, 1.0f);
  const float level = std::clamp(
      (1.0f - vel_to_breath) * params.breath_pressure + vel_to_breath * vel01, 0.0f, 1.0f);
  // A fresh note starts unmodulated; the matrix re-sets the offsets on its
  // first render, and a voice with no excitation route never touches them.
  excite_.force01_base = level;
  excite_.force_mod01 = 0.0f;
  excite_.bright_mod01 = 0.0f;
  ctrl_coeff_ = ramp_coeff(kControlSmoothMs, sr);

  // Reed table from stiffness / opening.
  const float stiffness = std::clamp(params.reed_stiffness, 0.0f, 1.0f);
  const float opening = std::clamp(params.reed_opening, 0.0f, 1.0f);
  reed_offset_ = kReedOffsetMin + kReedOffsetSpan * (1.0f - opening);
  reed_slope_ = -(kReedSlopeBase + kReedSlopeSpan * stiffness);

  // Bernoulli valve (gated): the channel's own physics in place of the table above.
  closing_pressure_ = std::max(params.closing_pressure, 0.0f);
  zeta_ = std::max(params.zeta, 0.0f);
  // 0 is what a blanked reed block carries, and it would divide by zero here;
  // it reads as the unscaled valve, which is what the table's scale gives.
  pressure_scale_ = params.pressure_scale > 0.0f ? params.pressure_scale : 1.0f;
  if (closing_pressure_ > 0.0f) valve_.configure(pressure_scale_ * closing_pressure_, zeta_);

  // Dynamic valve (gated, Bernoulli valve only): the opening becomes a STATE
  // instead of a function of the current drop, so the reed carries its own
  // inertia and the tongue's release becomes an initial condition. Matched-Z
  // form of x" + qr*wr*x' + wr^2*x = wr^2*x_rest, normalised to DC gain 1 so the
  // static valve is this one's fixed point and the oscillating band survives.
  // The resonator state is shared with the table bias the valve replaces: a
  // voice has one reed, and the two roles never run in the same render.
  reed_dyn_ = params.dynamic_reed;
  reed_z1_ = 0.0f;
  reed_z2_ = 0.0f;
  tongue_held_ = false;
  // Table bias only: the lead is one sample at kLossVoicedSr, so a rate that is a multiple of
  // it holds the lead by lagging the table the remaining whole samples (0 at the voiced rate).
  table_lag_ = 0;
  table_lag_pos_ = 0;
  dp_lag_.fill(0.0f);
  if (reed_dyn_ && closing_pressure_ == 0.0f) {
    table_lag_ = std::clamp(static_cast<int>(std::lround(sr / kLossVoicedSr)) - 1, 0, kTableLagMax);
  }
  float valve_tau = 0.0f;
  if (reed_dyn_ && closing_pressure_ > 0.0f) {
    const float f_reed = reed_natural_hz(params.reed_resonance, srf);
    const float qr = std::clamp(kReedValveDamping, 0.05f, 1.9f);
    const float w = kTwoPi * f_reed / srf;
    const float r = std::exp(-0.5f * qr * w);
    const float wd = w * std::sqrt(std::max(0.0f, 1.0f - 0.25f * qr * qr));
    reed_a1_ = 2.0f * r * std::cos(wd);
    reed_a2_ = -r * r;
    reed_b0_ = 1.0f - reed_a1_ - reed_a2_;
    tongue_release_ = std::clamp(kTongueReleaseLevel, 0.0f, 0.99f);
    tongue_held_ = true;
    // The opening lags its drive by the reed's group delay at DC; a cylinder's loop is half the
    // period, and four times the cone's fraction holds it within 5.3 cents from note 34 to 70.
    const float topology = params.conical ? 1.0f : 4.0f;
    valve_tau = kReedValveCompScale * topology * qr * srf / (kTwoPi * f_reed);
  }
  // Tongue step: the tongue holds the reed for either valve, and its release launches
  // the step over one traversal of the bore.
  tongue_step_ = std::max(params.tongue_step, 0.0f);
  tongue_step_amp_ = 0.0f;
  tongue_step_left_ = 0;
  tongue_step_span_ = std::max(1, static_cast<int>(std::lround(bore_.period)));
  tongue_step_inv_span_ = 1.0f / static_cast<float>(tongue_step_span_);
  if (tongue_step_ > 0.0f) {
    tongue_release_ = std::clamp(kTongueReleaseLevel, 0.0f, 0.99f);
    tongue_held_ = true;
  }

  // Bell loop lowpass: brightness -> the SHIPPED pole a (y += (1-a)(x - y)) and
  // damping -> the shipped flat loss gain, kept only to anchor the
  // frequency-referenced law in refresh_excitation_targets() — neither is
  // applied directly. damping is not CC-live, so loss_gain_ship_ is fixed here;
  // brightness is, so it is recomposed from excite_.bright01_base/bright_mod01
  // inside refresh_excitation_targets() itself.
  excite_.bright01_base = std::clamp(params.brightness, 0.0f, 1.0f);
  f0_ = f0;
  // Read before the mapping below runs, because the mapping branches on it.
  bell_cutoff_hz_ = std::max(0.0f, params.bell_cutoff_hz);
  loss_gain_ship_ = std::clamp(kLossBase - kLossSpan * std::clamp(params.damping, 0.0f, 1.0f),
                               kLossFloor, kLossCeil);
  // Both axes are derived here and nowhere else. A note-on copy of the mapping
  // is free to drift from the control-rate one, and a single rounding apart is
  // enough for the first CC to move a sound the host did not ask to move.
  refresh_excitation_targets();
  snap_excitation();
  excite_.remember_base();

  // In-loop sub-fundamental highpass pole. Only the CONE (positive-feedback comb)
  // has a resonant sub-fundamental (DC) mode that the rectified reed drive can
  // excite into a rumble; its corner therefore tracks the pitch so nothing below
  // the fundamental resonates. The CYLINDER (negative feedback) is anti-resonant
  // at DC and never rumbles, so it keeps a low fixed corner that only sheds DC.
  const float hp_corner =
      params.conical ? std::max(kHpCornerFloorHz, kHpCornerFracF0 * f0) : kHpCornerCylinderHz;
  dc_r_ = 1.0f - static_cast<float>(kTwoPi * hp_corner / sr);

  // Tuning compensation: one feedback register (bore_.out is consumed one sample
  // after it is produced), the bell lowpass's phase delay, and — for the cone's
  // pitch-tracking highpass — its phase LEAD at the resonant frequency (which
  // would otherwise sharpen the note). The lowpass lag lengthens the effective
  // loop and the highpass lead shortens it, so they enter comp with opposite
  // signs. Subtract comp from the loop delay. Both are read at the sounding
  // fundamental: the cylinder's line is half the period, but its negative
  // feedback resonates at f0, not at the line's own 2*f0.
  const float omega = kTwoPi / std::max(1.0f, period);
  const float sw = std::sin(omega);
  const float cw = std::cos(omega);
  const float phase_hp = std::atan2(sw, 1.0f - cw) - std::atan2(dc_r_ * sw, 1.0f - dc_r_ * cw);
  const float tau_hp = phase_hp / std::max(omega, 1.0e-6f);
  // The cylinder's square wave is timed by its edges, which a 3 Hz lead does not move: with no
  // compensation it reads +1.7 cents over notes 42..72, with the full lead -7.8 at 36.
  const float hp_scale = closing_pressure_ > 0.0f ? kHpCompScaleValve
                         : params.conical         ? kHpCompScale
                                                  : 0.0f;
  comp_omega_ = omega;
  comp_lead_scale_ = hp_scale;
  comp_lead_ = tau_hp;
  // The dynamic valve's lag lengthens the driven loop the way the bell lowpass
  // does, so it enters comp with the same sign.
  comp_valve_ = valve_tau;
  retune_loop_comp();
  // The Lagrange read's loss at the fundamental grows as the period shrinks towards the
  // sample rate; a voice voiced at kLossVoicedSr repays only the share that rate does not have.
  const LoopBudget budget = loop_budget(bore_.period, bore_.comp, 1.0f, sr);
  interp_gain_ = budget.interp_gain;
  refresh_excitation_targets();
  snap_excitation();

  // The bore delay line spans the whole slab, because the line length is what
  // bounds a downward bend and the clamp enforcing it saturates silently -- a
  // glide simply stops descending while the note keeps sounding. What the note's
  // own period still decides is how much of the line the onset seeds. The seed
  // IS the line's history, so the write position starts just past it and the
  // first traversal reads back over the seeded span exactly as it did when the
  // line was no longer than that span.
  bore_.configure(bore_.buffer, bore_.capacity, bore_.period, bore_.comp, 1.3f);

  // Contour + textures. Every seeded level is a per-sample draw voiced at
  // kLossVoicedSr, so each carries the noise law's gain.
  const float noise_gain = noise_gain_at_rate(sr);
  breath_.start(params.attack_ms, params.release_ms, sr);
  // The table's operating point sits within about 2 dB of its closing clamp, where any
  // overshoot shuts the reed for as long as it lasts, so only the valve takes one.
  if (params.closing_pressure > 0.0f) {
    breath_.set_overshoot_at_velocity(params.onset_breath_overshoot_db,
                                      params.onset_breath_overshoot_vel_db, vel01,
                                      params.onset_breath_settle_ms, sr);
  }
  breath_noise_ = std::clamp(params.breath_noise, 0.0f, 1.0f) * kBreathNoiseDepth * noise_gain;
  chiff_level_ = std::clamp(params.chiff, 0.0f, 1.0f) * kChiffDepth * noise_gain;
  chiff_coeff_ = ramp_coeff(params.chiff_ms, sr);
  output_scale_ = kOutputScale;

  // Bell radiation highpass, normalised at the fundamental so the tilt is the
  // only thing it changes.
  rad_state_ = 0.0f;
  rad_alpha_ = 0.0f;
  rad_ratio_ = 1.0f;
  rad_scale_ = 1.0f;
  if (bell_cutoff_hz_ == 0.0f && params.bell_radiation_hz > 0.0f) {
    rad_alpha_ = 1.0f - std::exp(-kTwoPi * std::min(params.bell_radiation_hz, 0.45f * srf) / srf);
  }
  // A cylindrical Bernoulli reed has the sweep-flow source that fills in the
  // clarinet's radiated even partials. Keep it outside the resonator and only
  // alongside the output-side bell radiation path. The coupled bell already
  // has its own radiation model and stays unchanged.
  if (!params.conical && closing_pressure_ > 0.0f && zeta_ > 0.0f && rad_alpha_ > 0.0f) {
    reed_wander_depth_ =
        kReedBreathWander * std::clamp(params.breath_noise / kReedWanderNoiseReference, 0.0f, 1.0f);
    const float tilt_corner = std::clamp(kReedTiltHz, 1.0f, 0.45f * srf);
    reed_tilt_alpha_ = 1.0f - std::exp(-kTwoPi * tilt_corner / srf);
    const float corner = std::min(kReedSweepBandwidthHz, 0.45f * srf);
    reed_sweep_alpha_ = 1.0f - std::exp(-kTwoPi * corner / srf);
  }
  if (bell_cutoff_hz_ > 0.0f || rad_alpha_ > 0.0f) refresh_radiation_scale();

  // Prompt speech: pre-fill the bore with a low-level seeded noise burst (the
  // Karplus-Strong trick) so the reed locks onto a resonating column quickly
  // rather than swelling up from silence. Past the seed the line has to be
  // cleared rather than left alone: it is a slab slot the previous note wrote,
  // and everything outside the seed is read before it is written.
  const float prefill =
      (params.conical ? kBorePrefill : kBorePrefillCylinder) * breath_target_ * noise_gain;
  bore_.seed(prefill, noise_);
  drive_index_ = static_cast<uint64_t>(bore_.prefill_span);

  // --- off-by-default advanced physics (Phase 4). When off, render() takes the
  // memoryless branch untouched (bit-identical). ---

  // 4a: dynamic (mass-spring) reed — a biquad bandpass resonator tuned to the
  // reed's natural frequency, driven by the pressure difference, biasing the
  // table. Off -> render skips the resonator entirely. With the Bernoulli valve on
  // there is no table to bias, and the same reed is the valve instead (above).
  if (reed_dyn_ && closing_pressure_ == 0.0f) {
    const float f_reed = reed_natural_hz(params.reed_resonance, srf);
    const float w = kTwoPi * f_reed / srf;
    const float reed_r = loss_pole_at_rate(kReedResR, sr);
    reed_a1_ = 2.0f * reed_r * std::cos(w);
    reed_a2_ = -reed_r * reed_r;
    reed_b0_ = resonator_gain_at_rate(reed_r, w, sr);  // centre response held across rates
    reed_couple_ = kReedCouple;
  }

  // 4b: register vent — a low-band follower whose output is subtracted from the
  // loop reflection. Off (0) -> skipped.
  reg_vent_ = std::clamp(params.register_vent, 0.0f, 1.0f) * kRegVentMax;
  reg_lp_state_ = 0.0f;
  if (reg_vent_ > 0.0f) {
    reg_lp_alpha_ = 1.0f - std::exp(-kTwoPi * kRegVentCornerHz / srf);
  }

  // 4c: growl — a deterministic sub-audio LFO amplitude-modulating the breath.
  // Off (0) -> skipped.
  growl_depth_ = std::clamp(params.growl, 0.0f, 1.0f) * kGrowlDepthMax;
  growl_phase_ = 0.0f;
  if (growl_depth_ > 0.0f) {
    growl_inc_ = kTwoPi * kGrowlRateHz / srf;
  }

  // 4d: growth cone — the truncated-cone throat integrator (conical bores only).
  // Off (cylinder, or cone_growth 0) -> render skips the throat entirely
  // (bit-identical). The leaky pole realises the apex 1/r growth in a bounded
  // form; the tap gain folds the throat's low band back into the injection.
  throat_gain_ = 0.0f;
  throat_state_ = 0.0f;
  if (params.conical) {
    const float grow = std::clamp(params.cone_growth, 0.0f, 1.0f);
    if (grow > 0.0f) {
      throat_gain_ = kConeGrowthGain * grow;
      const float corner = std::min(kConeThroatMult * f0, 0.45f * srf);
      throat_pole_ = std::exp(-kTwoPi * corner / srf);
    }
  }

  // 4e: tonehole junction. Off (0) -> skipped (bit-identical). The hole sits
  // kToneholeFrac of the way down the bore, so its round trip is that fraction
  // of the bore's own.
  hole_area_ = std::max(kToneholeAreaRatio, 0.0f) * std::clamp(params.tonehole, 0.0f, 1.0f);
  hole_delay_ = (params.conical ? kToneholeFracCone : kToneholeFracCylinder) * bore_.period;
  return budget;
}

float ReedVoiceCore::render(float pitch_ratio) noexcept {
  if (killed_) return 0.0f;
  return decimator_.run([&] { return render_internal(pitch_ratio); });
}

float ReedVoiceCore::render_internal(float pitch_ratio) noexcept {
  if (killed_) return 0.0f;
  if (bore_.buffer == nullptr || bore_.capacity < 8) return 0.0f;
  const float ratio = pitch_ratio > 0.01f ? pitch_ratio : 0.01f;
  const float register_weight = reed_sweep_alpha_ > 0.0f ? clarion_weight(f0_ * ratio) : 0.0f;

  // Live control: ramp the steady breath / bell pole / bell loss toward their
  // CC targets (control-rate host updates, audio-rate smoothing -> no
  // zipper). Initialised equal at note-on, so an untouched note is
  // bit-identical. The pole and the loss ramp together because the
  // frequency-referenced law solves them as one pair (refresh_excitation_
  // targets()) — brightness alone now moves both.
  breath_target_ += ctrl_coeff_ * (breath_ctrl_target_ - breath_target_);
  lp_alpha_ += ctrl_coeff_ * (lp_alpha_target_ - lp_alpha_);
  if (lp_alpha_ != comp_alpha_) retune_loop_comp();
  loss_gain_ += ctrl_coeff_ * (loss_gain_target_ - loss_gain_);

  // Mouth pressure contour: ramp toward the target (1 while blowing, 0 once the
  // player tongues off), then the steady breath plus its turbulence.
  breath_.advance();
  float breath = breath_target_ * breath_.level;
  if (breath_noise_ > 0.0f) {
    breath += breath * breath_noise_ * noise_.bipolar_at(drive_index_);
  }
  // Onset chiff: a short decaying noise burst folded into the breath, the reed's
  // articulated "speak" before the pitch settles.
  if (chiff_level_ > 1.0e-4f) {
    breath += chiff_level_ * breath_target_ * noise_.bipolar_at(drive_index_ + 1u);
    chiff_level_ -= chiff_coeff_ * chiff_level_;
  }
  // Growl (gated): a sub-audio LFO amplitude-modulating the breath, sidebanding
  // the tone with the rough vocal edge of a sax growl.
  if (growl_depth_ > 0.0f) {
    breath *= 1.0f + growl_depth_ * std::sin(growl_phase_);
    growl_phase_ += growl_inc_;
    if (growl_phase_ >= kTwoPi) growl_phase_ -= kTwoPi;
  }

  // Bell reflection from the previous bore output: one-pole loss lowpass, the
  // loss gain and the topology sign, then the in-loop DC blocker so the driven
  // loop sheds the breath's DC without colouring the tone.
  if (bell_cutoff_hz_ > 0.0f) {
    lp_state_ = bell_lp_.process(bore_.out);
  } else {
    lp_state_ += lp_alpha_ * (bore_.out - lp_state_);
  }
  float refl_raw = sign_ * std::min(loss_gain_, loss_cap_) * lp_state_;
  // Register vent (gated): subtract the tracked low band from the reflection,
  // damping the fundamental so the dominant mode rises toward the register break.
  if (reg_vent_ > 0.0f) {
    reg_lp_state_ += reg_lp_alpha_ * (refl_raw - reg_lp_state_);
    refl_raw -= reg_vent_ * reg_lp_state_;
  }
  const float dc = refl_raw - dc_x1_ + dc_r_ * dc_y1_;
  dc_x1_ = refl_raw;
  dc_y1_ = dc;
  float refl = dc;
  // Tonehole (gated): the bell's wave meets the reed's at the hole, inside the line's read span.
  if (hole_area_ > 0.0f) {
    const float line =
        std::min(bore_.period / ratio - bore_.comp, static_cast<float>(bore_.capacity - 4));
    const float reach = line - kToneholeReadMargin;
    if (reach >= 1.0f) refl = scatter_tonehole(dc, std::clamp(hole_delay_ / ratio, 1.0f, reach));
  }

  // Reed valve (memoryless reed table): the pressure difference across the reed
  // drives its opening. coeff = clamp(offset + slope*dp, -1, 1). As the bore
  // pressure rises the reed pinches shut, gating the breath into the pressure
  // pulses that sustain the oscillation.
  const float dp_now = refl - breath;
  float dp = dp_now;
  if (table_lag_ > 0) {
    dp = dp_lag_[static_cast<size_t>(table_lag_pos_)];
    dp_lag_[static_cast<size_t>(table_lag_pos_)] = dp_now;
    if (++table_lag_pos_ == table_lag_) table_lag_pos_ = 0;
  }
  float reed = reed_offset_ + reed_slope_ * dp;
  // Dynamic (mass-spring) reed (gated): bias the sharp table's operating point by
  // the reed resonator's displacement, so the reed rings at its natural frequency
  // (a live beating and a "reed formant" edge) while the table stays sharp.
  if (reed_dyn_ && closing_pressure_ == 0.0f) reed += reed_couple_ * reed_resonator(dp_now);
  if (reed > 1.0f) reed = 1.0f;
  if (reed < -1.0f) reed = -1.0f;
  float sweep_pressure = 0.0f;
  float inj = breath + dp * reed;
  // Tonguing: the reed is pinned shut against the lay until the mouth pressure has risen
  // through the release level.
  const bool tongue_was_held = tongue_held_;
  if (tongue_held_) tongue_held_ = breath_.level < tongue_release_;
  // Bernoulli valve (gated): the channel's Bernoulli flow replaces the linearised
  // table above. The opening closes toward zero as the mouth outruns the bore and
  // the flow follows the square root of that drop, so the drive saturates on a
  // curve instead of on a clamp. The flow peaks at drop = closing_pressure/3 and
  // the channel is shut at drop >= closing_pressure, so the note only sustains
  // while breath/closing_pressure stays strictly inside (1/3, 1) — a two-field
  // constraint no per-field clamp can carry, and the mouth pressure here is
  // kBreathBase + kBreathSpan*b rather than the patch's breath_pressure.
  if (closing_pressure_ > 0.0f) {
    const float mouth = pressure_scale_ * breath;
    const float pc = pressure_scale_ * closing_pressure_;
    // A held tongue shuts the channel, so it passes nothing at all. With the dynamic valve
    // what speaks the note is the swing from a closed channel that follows — an initial
    // condition, not reed inertia.
    if (tongue_held_) {
      inj = refl;
    } else {
      // The same flow with the bore at rest is the steady part, which holds the
      // mouthpiece open and radiates nothing. Subtracted in closed form rather
      // than tracked, so the note speaks without a settling rumble under it.
      // It stays the STATIC rest opening with the dynamic valve on: that is
      // exactly what makes the reed's swing toward it a forcing term.
      ValveLaw law{1.0f, 1.0f, kValveOpeningCeiling};
      const float steady =
          PassiveCoupling::opening(mouth / pc, law) * std::sqrt(std::max(mouth, 0.0f));
      // The drop includes the wave the reed launches (McIntyre, Schumacher & Woodhouse 1983).
      valve_.set_zeta(breath_.gate() * zeta_);
      if (reed_dyn_) {
        // The valve's own opening is linear in the drop through its input gain, plus its history.
        law.alpha = reed_b0_ + reed_a1_ * reed_z1_ + reed_a2_ * reed_z2_;
        law.beta = reed_b0_;
      }
      const PassiveCoupling::Junction junction = valve_.solve(mouth, refl, steady, law);
      // The state carries the reed's displacement; the valve's opening clamp never enters it.
      if (reed_dyn_) reed_resonator(1.0f - junction.drop / pc);
      // The gate rides on zeta, so this is WindBore::injection(refl, active, gate) already.
      inj = junction.injection;
      if (reed_sweep_alpha_ > 0.0f) {
        // Euphonics' swept-flow term is +A_r*y_dot when y is reed closure. Use
        // the actual clamped junction opening, differentiate it in seconds,
        // then band-limit the velocity before converting it to pressure. This
        // weak feed-forward term omits the reed's return loading and travel
        // delay. Reset the onset edge at tongue release so it cannot make a
        // spurious impulse on top of the tongue transient.
        const float normalized_drop = junction.drop / pc;
        const float closure = 1.0f - PassiveCoupling::opening(normalized_drop, law);
        const float rest_ratio = mouth / pc;
        const float mirrored_closure =
            1.0f - PassiveCoupling::opening(2.0f * rest_ratio - normalized_drop, law);
        const float rest_closure = 1.0f - PassiveCoupling::opening(rest_ratio, law);
        // The symmetric component is zero for an unclipped linear aperture.
        // The reed's one-sided opening clamp makes it nonzero near closure, which
        // supplies the even flow component absent from a purely odd cylinder.
        const float even_closure = 0.5f * (closure + mirrored_closure) - rest_closure;
        if (tongue_was_held || drive_index_ == static_cast<uint64_t>(bore_.prefill_span)) {
          reed_sweep_closure_ = closure;
          reed_sweep_velocity_ = 0.0f;
          reed_even_closure_ = even_closure;
          reed_even_velocity_ = 0.0f;
        } else {
          const float velocity = (closure - reed_sweep_closure_) * static_cast<float>(sample_rate_);
          const float even_velocity =
              (even_closure - reed_even_closure_) * static_cast<float>(sample_rate_);
          reed_sweep_closure_ = closure;
          reed_even_closure_ = even_closure;
          reed_sweep_velocity_ += reed_sweep_alpha_ * (velocity - reed_sweep_velocity_);
          reed_even_velocity_ += reed_sweep_alpha_ * (even_velocity - reed_even_velocity_);
          const float swept_velocity =
              reed_sweep_velocity_ + kReedEvenSweep * register_weight * reed_even_velocity_;
          sweep_pressure = pc * kReedSweepSeconds * swept_velocity * breath_.gate();
        }
      }
    }
  } else if (tongue_held_) {
    inj = refl;
  }
  // Tongue step (gated): the flow that starts at the release launches a pressure step
  // (Almeida et al. 2017, dp = Zc du), taken in the bore's own pressure units.
  if (tongue_was_held && !tongue_held_ && tongue_step_ > 0.0f) {
    const float units = closing_pressure_ > 0.0f ? pressure_scale_ : 1.0f;
    tongue_step_amp_ = tongue_step_ * units * breath_target_ * breath_.level;
    tongue_step_left_ = tongue_step_span_;
  }
  if (tongue_step_left_ > 0) {
    const float step = breath_.releasing && reed_sweep_alpha_ > 0.0f
                           ? tongue_step_amp_ * std::clamp(breath_.gate(), 0.0f, 1.0f)
                           : tongue_step_amp_;
    inj += step * static_cast<float>(tongue_step_left_) * tongue_step_inv_span_;
    --tongue_step_left_;
  }

  // Advance the bore delay line: write the reed injection, read the delayed
  // pressure returning from the bell.
  bore_.advance(inj, ratio);
  ++drive_index_;

  // Growth cone (gated, conical only): the bore delay line carries the
  // travelling-wave variable u = r*p (which propagates cylindrically); the
  // radiated pressure of a truncated cone recovers p = u/r, and near the apex
  // the small radius amplifies the low frequencies — the cone's "growing" apex
  // term. Realised as a stable leaky one-pole integrator on the bore output
  // (tuned near the fundamental) added back at radiation: it blooms the
  // fundamental / low partials the way a saxophone's or oboe's strong low end
  // does, WITHOUT feeding the loop (so it cannot detune or destabilise the
  // resonance — the practical bounded form of the apex integrator, in place of
  // the lossless pole-on-circle case Smith's TIIR filters would bound).
  float out = bore_.out;
  if (throat_gain_ > 0.0f) {
    throat_state_ += (1.0f - throat_pole_) * (bore_.out - throat_state_);
    out = bore_.out + throat_gain_ * throat_state_;
  }
  // Bell radiation (gated): outside the loop, after the throat term because that
  // term recovers the bore's pressure, which is what reaches the bell. The makeup
  // is normalized at the sounding fundamental, so it follows the live ratio.
  if ((bell_cutoff_hz_ > 0.0f || rad_alpha_ > 0.0f) && ratio != rad_ratio_) {
    rad_ratio_ = ratio;
    refresh_radiation_scale();
  }
  if (bell_cutoff_hz_ > 0.0f) {
    // What the open holes radiate below the lattice cutoff: a first-order rise on the same corner.
    out = rad_scale_ * bell_hp_.process(out);
  } else if (rad_alpha_ > 0.0f) {
    out += sweep_pressure;
    // Blowing harder redistributes pressure toward higher partials. Shape only
    // the radiated field, using the smoothed mouth-pressure control as the
    // strength proxy, and normalize the complex gain at the sounding f0.
    if (reed_sweep_alpha_ > 0.0f) {
      float tilt_alpha = reed_tilt_alpha_;
      float bloom_mix = 1.0f;
      const uint64_t prefill_span = static_cast<uint64_t>(bore_.prefill_span);
      const uint64_t elapsed_samples = drive_index_ - prefill_span;
      // Stop opening the radiation filter at note-off. Turbulence and breath
      // wander still advance on the running sample clock during the decay.
      const uint64_t bloom_elapsed_samples =
          breath_.releasing ? release_drive_index_ - prefill_span : elapsed_samples;
      // Use the initial fingering for timing so a bend cannot rewind the
      // attack. Only the filter corner follows the live pitch.
      if (tongue_step_ > 0.0f &&
          static_cast<double>(bloom_elapsed_samples) <
              std::max(kReedBloomMs, kReedBloomHighMs) * 0.001 * sample_rate_) {
        const float duration_ms =
            kReedBloomMs + clarion_weight(f0_) * (kReedBloomHighMs - kReedBloomMs);
        const double bloom_samples =
            std::max(1.0, static_cast<double>(duration_ms) * 0.001 * sample_rate_);
        if (static_cast<double>(bloom_elapsed_samples) < bloom_samples) {
          const float progress =
              static_cast<float>(static_cast<double>(bloom_elapsed_samples) / bloom_samples);
          const float eased = progress * progress * (3.0f - 2.0f * progress);
          bloom_mix = eased * eased;
          const float onset_corner = std::clamp(kReedBloomCornerFraction * f0_ * ratio, 1.0f,
                                                0.45f * static_cast<float>(sample_rate_));
          const float x = kTwoPi * onset_corner / static_cast<float>(sample_rate_);
          const float onset_alpha = x / (1.0f + x);
          tilt_alpha = onset_alpha + (reed_tilt_alpha_ - onset_alpha) * bloom_mix;
        }
      }
      reed_tilt_lp_state_ += tilt_alpha * (out - reed_tilt_lp_state_);
      const float force01 =
          std::clamp((breath_target_ - kBreathBase) / std::max(kBreathSpan, 1.0e-6f), 0.0f, 1.0f);
      float tilt_force01 = force01;
      const float breath_gate = breath_.gate();
      if (reed_wander_depth_ > 0.0f && breath_gate > 0.0f) {
        // A slow, seeded pressure wander adds a little held-note motion. Keep
        // the knots on the voice's sample timeline so changing rate changes
        // only their spacing in samples, not their cadence in seconds.
        const double knot_position =
            static_cast<double>(elapsed_samples) * (kReedBreathWanderRateHz / sample_rate_);
        const uint64_t knot_index = static_cast<uint64_t>(knot_position);
        const float knot_fraction =
            static_cast<float>(knot_position - static_cast<double>(knot_index));
        const float smooth_fraction = knot_fraction * knot_fraction * (3.0f - 2.0f * knot_fraction);
        const float target0 = noise_.bipolar_at(kReedBreathWanderStream + knot_index);
        const float target1 = noise_.bipolar_at(kReedBreathWanderStream + knot_index + 1u);
        const float wander = target0 + (target1 - target0) * smooth_fraction;
        const float interior_weight = 4.0f * force01 * (1.0f - force01);
        tilt_force01 = std::clamp(
            force01 + reed_wander_depth_ * breath_gate * interior_weight * wander, 0.0f, 1.0f);
      }
      // A hard blow restores brilliance even in the upper register. Fade
      // the extra attenuation as the valve approaches its closing pressure.
      const float forte = std::clamp((tilt_force01 - kReedForteStart) / kReedForteSpan, 0.0f, 1.0f);
      const float shade = 1.0f - forte * forte * (3.0f - 2.0f * forte);
      const float register_tilt =
          std::clamp(1.0f - kReedRegisterTilt * register_weight * shade, 0.0f, 1.0f);
      const float depth =
          kReedTiltDepth * tilt_force01 * tilt_force01 * tilt_force01 * register_tilt;
      const float norm_sq = std::max(
          1.0f + 2.0f * depth * reed_tilt_h0_real_ + depth * depth * reed_tilt_h0_mag_sq_, 1.0e-6f);
      const float lowpass = reed_tilt_lp_state_;
      const float normal = (out + depth * (out - lowpass)) / std::sqrt(norm_sq);
      out = bloom_mix < 1.0f ? lowpass + bloom_mix * (normal - lowpass) : normal;
      if (bloom_mix < 1.0f && breath_.level > 0.0f) {
        const float w0 = kTwoPi * f0_ * ratio / static_cast<float>(sample_rate_);
        const float sin_half = std::sin(0.5f * w0);
        const float alpha = std::max(tilt_alpha, 1.0e-6f);
        const float inverse_lp =
            std::sqrt(1.0f + 4.0f * (1.0f - alpha) * sin_half * sin_half / (alpha * alpha));
        const float recovered_loss = std::clamp(inverse_lp - 1.0f, 0.0f, 1.0f);
        // A scalar restores some fundamental level lost to the onset low-pass
        // while leaving its instantaneous harmonic ratios unchanged.
        const float level = std::clamp(breath_.level, 0.0f, 1.0f);
        // Leave the initial tongue transient alone while the resonant
        // fundamental grows into the filter's passband.
        const float t = std::min(
            1.0f, static_cast<float>(bloom_elapsed_samples /
                                     std::max(1.0, 0.001 * sample_rate_ * kReedBloomRiseMs)));
        const float growth = t * t * (3.0f - 2.0f * t);
        out *= 1.0f + kReedBloomMakeup * growth * level * (1.0f - bloom_mix) * recovered_loss;
      }
      // Let the small pressure excursion scale the field as well as its tilt.
      // Nominal breath and overall dynamics remain under the player's control.
      out *= 1.0f + (tilt_force01 - force01) * kBreathSpan / std::max(breath_target_, 1.0e-6f);
    }
    rad_state_ += rad_alpha_ * (out - rad_state_);
    out = rad_scale_ * (out - rad_state_);
  }
  return output_scale_ * out;
}

void ReedVoiceCore::refresh_radiation_scale() noexcept {
  const float w0 = kTwoPi * f0_ * rad_ratio_ / static_cast<float>(sample_rate_);
  const float sin_half =
      reed_sweep_alpha_ > 0.0f || bell_cutoff_hz_ == 0.0f ? std::sin(0.5f * w0) : 0.0f;
  if (reed_sweep_alpha_ > 0.0f) {
    const float tilt_pole = 1.0f - reed_tilt_alpha_;
    const float sin_half_sq = sin_half * sin_half;
    const float den =
        std::max(reed_tilt_alpha_ * reed_tilt_alpha_ + 4.0f * tilt_pole * sin_half_sq, 1.0e-12f);
    const float t = 2.0f * sin_half_sq / den;
    reed_tilt_h0_real_ = tilt_pole * (1.0f + tilt_pole) * t;
    reed_tilt_h0_mag_sq_ = 2.0f * tilt_pole * tilt_pole * t;
  }

  if (bell_cutoff_hz_ > 0.0f) {
    const float gain = std::abs(rt::biquad_response(bell_hp_.c, w0));
    rad_scale_ =
        kBellRadiationMakeup * std::pow(1.0f / std::max(gain, 1.0e-6f), kBellRadiationNorm);
    return;
  }
  const float pole = 1.0f - rad_alpha_;
  const float num = pole * 2.0f * std::fabs(sin_half);
  const float den = std::sqrt(1.0f - 2.0f * pole * std::cos(w0) + pole * pole);
  rad_scale_ = kBellRadiationMakeup * std::pow(den / std::max(num, 1.0e-6f), kBellRadiationNorm);
}

// The matched-branch pressure junction: both outgoing waves gain rho * (the two incoming ones
// summed), rho = -d / (2 + d) in (-1, 0], which returns no more energy than arrived. Two shunts
// on neighbouring samples share the hole's area, so a hole between samples glides with the pitch.
float ReedVoiceCore::scatter_tonehole(float from_bell, float age) noexcept {
  const size_t size = static_cast<size_t>(bore_.capacity);
  const size_t whole = static_cast<size_t>(age);
  const float far_share = age - static_cast<float>(whole);
  const size_t far = (bore_.write + size - (whole + 1) % size) % size;
  const size_t sites[2] = {far, (far + 1) % size};
  const float areas[2] = {far_share * hole_area_, (1.0f - far_share) * hole_area_};
  float wave = from_bell;
  for (int i = 0; i < 2; ++i) {
    const float taken = -areas[i] / (2.0f + areas[i]) * (bore_.buffer[sites[i]] + wave);
    bore_.buffer[sites[i]] += taken;
    wave += taken;
  }
  return wave;
}

float ReedVoiceCore::reed_resonator(float dp) noexcept {
  // Biquad bandpass (direct-form II transposed core): a damped mass-spring reed
  // driven by the pressure difference. The output is the reed's displacement,
  // which rings at its natural frequency and biases the table's operating point.
  const float y = reed_b0_ * dp + reed_a1_ * reed_z1_ + reed_a2_ * reed_z2_;
  reed_z2_ = reed_z1_;
  reed_z1_ = y;
  return y;
}

void ReedVoiceCore::set_excitation_base(const ExcitationAxes& base, uint32_t present) noexcept {
  if ((present & kAxisForce) != 0u) hold_onset();
  excite_.set_base(base, present);
  refresh_excitation_targets();
}

void ReedVoiceCore::restore_excitation_base() noexcept {
  excite_.restore_base();
  refresh_excitation_targets();
}

void ReedVoiceCore::set_excitation_mod(const ExcitationAxes& offsets) noexcept {
  excite_.set_mod(offsets);
  refresh_excitation_targets();
}

void ReedVoiceCore::refresh_excitation_targets() noexcept {
  // Map across the reed's stable band only, so the control colours the tone
  // toward the beating edge without ever silencing the reed.
  const float b = std::clamp(excite_.force01_base + excite_.force_mod01, 0.0f, 1.0f);
  breath_ctrl_target_ = kBreathBase + kBreathSpan * b;

  // Bell loop loss: brightness is CC74-live, so the pole is remapped on every
  // call here rather than only at note-on. loss_gain_ship_ (from damping, fixed
  // at note-on) is per traversal and needs no mapping.
  const float br = std::clamp(excite_.bright01_base + excite_.bright_mod01, 0.0f, 1.0f);
  if (bell_cutoff_hz_ > 0.0f) {
    // One corner in hertz; brightness moves it in octaves, so it means the same at every rate.
    const float srf = static_cast<float>(sample_rate_);
    const float f_eff = std::min(std::max(bell_cutoff_hz_ * std::exp2(kBellBrightOct * (br - 0.5f)),
                                          kBellCornerMinHarmonic * f0_),
                                 0.45f * srf);
    lp_alpha_target_ = 1.0f - std::exp(-kTwoPi * f_eff / srf);
  } else {
    lp_alpha_target_ = 1.0f - loss_pole_at_rate((1.0f - br) * kBellPoleSpan, sample_rate_);
  }
  loss_gain_target_ = repay_wind_loss(loss_gain_ship_, interp_gain_);
}

void ReedVoiceCore::retune_loop_comp() noexcept {
  float tau_lp = 0.0f;
  double peak = 1.0;
  if (bell_cutoff_hz_ > 0.0f) {
    // The reflection lowpass on the corner lp_alpha_ names; its phase delay lengthens the loop.
    const float w_c = -std::log(std::max(1.0f - lp_alpha_, 1.0e-6f));
    bell_lp_.set(rt::rbj_lowpass(w_c, sonare::constants::kButterworthQ));
    const double w_lp = rt::clamp_design_domain(w_c, sonare::constants::kButterworthQ).w0;
    peak = blocker_butterworth_peak(std::tan(0.5 * w_lp), dc_r_);
    // Open holes radiate as a small source below the lattice cutoff (Benade): 6 dB per octave,
    // first order. The second-order complement left the clarinet's n50-58 fundamental 6-11 dB
    // short of its share of the note; first order brings it within 1 dB.
    bell_hp_.set(rt::first_order_highpass(w_c));
    tau_lp =
        -std::arg(rt::biquad_response(bell_lp_.c, comp_omega_)) / std::max(comp_omega_, 1.0e-6f);
    if (f0_ > 0.0f) refresh_radiation_scale();
  } else {
    tau_lp = onepole_group_delay_samples(1.0f - lp_alpha_, comp_omega_);
    peak = blocker_onepole_peak(lp_alpha_, dc_r_);
  }
  // Rounded down, so the realised gain times the peak stays at or under unity.
  loss_cap_ = static_cast<float>(1.0 / peak);
  if (static_cast<double>(loss_cap_) * peak > 1.0) loss_cap_ = std::nextafter(loss_cap_, 0.0f);
  bore_.comp = 1.0f + tau_lp - comp_lead_scale_ * comp_lead_;
  if (comp_valve_ > 0.0f) bore_.comp += comp_valve_;
  bore_.comp += static_cast<float>(table_lag_);
  comp_alpha_ = lp_alpha_;
}

void ReedVoiceCore::snap_excitation() noexcept {
  breath_target_ = breath_ctrl_target_;
  lp_alpha_ = lp_alpha_target_;
  loss_gain_ = loss_gain_target_;
}

void ReedVoiceCore::release() noexcept {
  if (breath_.releasing) return;
  release_drive_index_ = drive_index_;
  if (reed_sweep_alpha_ > 0.0f && tongue_step_ > 0.0f && kReedTongueStopMs > 0.0f) {
    // A short tongue stroke interrupts the drive while the column is still
    // building. Leave its stored energy in the bore and keep the patch's
    // normal release once the initial rise has completed.
    const uint64_t age = drive_index_ - static_cast<uint64_t>(bore_.prefill_span);
    const double rise_samples = std::max(1.0, 0.001 * sample_rate_ * kReedBloomRiseMs);
    if (static_cast<double>(age) < rise_samples) {
      const float t = static_cast<float>(static_cast<double>(age) / rise_samples);
      const float remaining = 1.0f - t * t * (3.0f - 2.0f * t);
      const float fast_release = ramp_coeff(kReedTongueStopMs, sample_rate_);
      breath_.release_coeff += remaining * std::max(0.0f, fast_release - breath_.release_coeff);
    }
  }
  breath_.release();
}

void ReedVoiceCore::kill() noexcept {
  killed_ = true;
  release_drive_index_ = drive_index_;
  decimator_.reset();
  breath_.kill();
  lp_state_ = 0.0f;
  bore_.out = 0.0f;
  dc_x1_ = 0.0f;
  dc_y1_ = 0.0f;
  chiff_level_ = 0.0f;
  tongue_step_left_ = 0;
  reed_z1_ = 0.0f;
  reed_z2_ = 0.0f;
  dp_lag_.fill(0.0f);
  table_lag_pos_ = 0;
  reg_lp_state_ = 0.0f;
  throat_state_ = 0.0f;
  rad_state_ = 0.0f;
  reed_sweep_alpha_ = 0.0f;
  reed_sweep_closure_ = 0.0f;
  reed_sweep_velocity_ = 0.0f;
  reed_even_closure_ = 0.0f;
  reed_even_velocity_ = 0.0f;
  reed_tilt_alpha_ = 0.0f;
  reed_tilt_lp_state_ = 0.0f;
  reed_tilt_h0_real_ = 0.0f;
  reed_tilt_h0_mag_sq_ = 0.0f;
  bell_lp_.reset();
  bell_hp_.reset();
}

}  // namespace sonare::midi::synth
