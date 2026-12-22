#include "midi/synth/flute_voice.h"

#include <algorithm>
#include <cmath>
#include <complex>

#include "midi/synth/pitch.h"
#include "midi/synth/string_loop.h"
#include "rt/fractional_delay.h"
#include "util/constants.h"
#include "util/db.h"
#include "util/dsp_primitives.h"
#include "util/tunable.h"

namespace sonare::midi::synth {

using sonare::constants::kDefaultDawSampleRate;

namespace {

using sonare::constants::kCentsPerOctave;
using sonare::constants::kPi;
using sonare::constants::kTwoPi;

// Mouth-pressure calibration. The exposed breath range lands the jet in its
// oscillating band — the knobs colour the tone, they do not gate it on and off.
// Dynamic LOUDNESS comes from the voice's velocity / amp VCA around this core,
// not from pushing the breath (below the band the jet never catches the edge and
// the note is silent). breath = base + span*level. The jet self-oscillates only
// where the cubic's slope at the operating point makes the loop gain exceed one:
// that is the high-pressure band (STK Flute blows at maxPressure ~1.1-1.3), not
// the low-pressure near-zero-slope region.
SONARE_TUNABLE(kBreathBase, 0.80f);
SONARE_TUNABLE(kBreathSpan, 0.35f);

// Jet delay / bore ratio band: jet_ratio colours the register the jet drives.
// The first register (the jet locking the fundamental) lives in ~[0.38, 0.62];
// smaller ratios overblow to the octave and above.
SONARE_TUNABLE(kJetRatioMin, 0.38f);
SONARE_TUNABLE(kJetRatioMax, 0.62f);

// Reflection coefficients (the two feedback taps). Clamped below the runaway
// region; the STK-stable operating point is ~0.5 each.
SONARE_TUNABLE(kReflectMax, 0.62f);

// The open-end reflection pole is `0.80 - 0.30*brightness`, voiced by ear at
// `string_loop.h`'s kLossVoicedSr and mapped onto the running rate there.

// Lowest corner of an in-loop colour filter (the reflection pole, the tone-hole lattice), in
// multiples of the note: at the octave the fundamental keeps 0.89 of its reflection. A soft jet's
// margin is thin, and corners left under the octave silenced C7 at velocity 20.
constexpr float kColourCornerMinHarmonic = 2.0f;

// Limit fundamental compensation to three octaves of the radiation slope.
// Otherwise a high corner on a bass note can amplify broadband jet noise by thousands.
constexpr float kMaxRadiationGain = 8.0f;

// Bore loss from damping: a mild reflection trim on top of the 0.5 reflections
// (which already keep the loop bounded). High damping quiets the resonance so an
// ocarina / blown bottle does not overblow.
SONARE_TUNABLE(kLossSpan, 0.18f);

// Live-control smoothing time (ms).
SONARE_TUNABLE(kControlSmoothMs, 8.0f);

// Jet turbulence depth (a light seeded multiplicative jitter on the breath).
SONARE_TUNABLE(kBreathNoiseDepth, 0.10f);
// Corner (Hz) of the one-pole on the directly radiated breath noise: the recording's inter-partial
// floor is flat to 1 kHz and 5-10 dB down over 2-8 kHz. An estimate of the turbulence pressure
// spectrum's roll-off, not a measured law.
SONARE_TUNABLE(kBreathRadiationCornerHz, 2000.0f);

// Onset chiff depth (the "speak" noise burst) and the level of the seeded burst
// pre-filled into the bore so the jet locks onto an f0 seed promptly.
SONARE_TUNABLE(kChiffDepth, 0.5f);
SONARE_TUNABLE(kBorePrefill, 0.05f);

// In-loop DC-blocker corner (~10 Hz): the jet's rectified DC does not radiate and
// would charge the bore, so the jet output is DC-blocked before it enters.
SONARE_TUNABLE(kDcCornerHz, 10.0f);
// Corner (Hz) of the blocker on the returning pressure where the jet branch has none. Its lead is
// compensated at f0 (1.4 c left on C4 from the harmonics' skew); below 4 Hz the mean the mouth
// loss makes of a limited jet's wave relaxes slowly enough to hunt with the limit (66 % AM).
SONARE_TUNABLE(kBoreDcCornerHz, 5.0f);

// Vibrato depth mapping: full depth is a gentle ~30 cents of pitch and a touch
// of level (a solo flute's own vibrato).
SONARE_TUNABLE(kVibPitchCents, 30.0f);
SONARE_TUNABLE(kVibAmp, 0.06f);

// Output trim: the driven jet loop settles with a raw bore peak that grows a
// little with pitch, so the output scale is frequency-compensated to keep a
// forte note near a flat target peak. peak_raw ~= kPeakBase + kPeakTilt*log2(f0/kPeakRefHz).
SONARE_TUNABLE(kOutputTargetPeak, 0.5f);
SONARE_TUNABLE(kPeakBase, 4.0f);
SONARE_TUNABLE(kPeakTilt, -0.65f);    // the driven peak falls with pitch (rich bass)
SONARE_TUNABLE(kPeakRefHz, 261.63f);  // middle C, the flute's home register

// Jet offset (asymmetry): a real jet is deflected to one side of the labium at
// rest, so it spends unequal time on each side and the drive is asymmetric — the
// source of the EVEN harmonics a concert flute has (the octave) that a symmetric
// odd cubic cannot produce. Modelled as an even (quadratic) term folded into the
// jet transfer; its DC is removed downstream by the DC blocker, leaving the 2nd
// (and higher even) harmonics.
SONARE_TUNABLE(kJetAsym, 0.5f);
// Radiated edge sensitivity. The slow offset varies in jet half-widths. A centred
// jet still presents a small asymmetry to a listener off the labium axis.
SONARE_TUNABLE(kJetOffsetWander, 0.53f);
SONARE_TUNABLE(kJetOffsetBias, -0.85f);
SONARE_TUNABLE(kJetAir, 1.65f);
SONARE_TUNABLE(kJetResidual, 0.1f);
// A forming jet radiates turbulent air before its oscillation locks to the bore.
// Span in breath attack time constants, excess gain on the high-passed air only.
SONARE_TUNABLE(kJetAttackSpan, 22.0f);
SONARE_TUNABLE(kJetAttackAir, 18.0f);
// Coherent radiation builds over a number of bore trips and then follows
// the breath ramp. Depth is the initial loss of radiated amplitude.
SONARE_TUNABLE(kJetLockCycles, 27.0f);
SONARE_TUNABLE(kJetRiseSpan, 8.0f);
SONARE_TUNABLE(kJetRiseDepth, 0.59f);
// Inverse fractional pressure drop over which the tone loses its onset shading.
// Limit the rate of change even for patches with a millisecond release.
SONARE_TUNABLE(kJetStopSlope, 8.0f);
constexpr float kJetStopMinSeconds = 0.006f;
constexpr float kJetReleasePressureFloor = 1.0e-5f;
// Even a multi-second pressure swell should have only a brief onset transient.
constexpr float kMaxJetFormationSeconds = 0.2f;
constexpr float kJetOffsetBreathRadiationReference = 0.075f;
constexpr double kJetOffsetWanderRateHz = 3.0;
constexpr uint64_t kJetOffsetWanderStream = 0x4A45544F46465345ULL;

// Even-harmonic pump gain: how hard the squared bore feedback (its 2f0 content)
// is injected back into the bore to voice the octave-dominant open-flue-pipe
// timbre. Calibrated so the octave sits below the fundamental but well above the
// odd partials (a bright concert-flute spectrum), staying bounded.
SONARE_TUNABLE(kEvenPumpGain, 0.6f);
// Even-pump DC follower corner (Hz): a slow lowpass that estimates the squared
// signal's DC so subtracting it leaves the 2f0 (and higher even) content.
SONARE_TUNABLE(kEvenPumpDcHz, 30.0f);

// Jet-drive source gain G: the bore pressure the flow split's time difference
// injects at the fundamental, per unit jet speed at full breath.
SONARE_TUNABLE(kJetDriveGain, 2.70358f);
// Leak corner (Hz) of the jet displacement's integral of the acoustic flow.
SONARE_TUNABLE(kJetDisplacementLeakHz, 10.0f);
// Share of the jet delay's sqrt(B_ref/B) breath law the player cancels by shortening the jet
// with the breath (the lips close as the flutist blows harder); 0 = none, 1 = a fixed delay.
SONARE_TUNABLE(kJetLengthCompensation, 0.99f);
// Floor on the reference breath the jet delay is normalised to: one velocity step.
constexpr float kJetBreathFloor = 1.0f / 127.0f;
// Strouhal corner f*tau of the jet's receptivity: the deflection follows the returning flow up to
// this frequency over the jet delay, so the odd harmonics the half-period delay would regenerate
// are not. 0 = none. At 1 the third stays under the second from C4 to C6 (y0 1, K 0.03, G 6).
SONARE_TUNABLE(kJetReceptivityStrouhal, 0.0f);
// Low Strouhal corner of the same receptivity, replacing the fixed displacement leak when set: a
// jet does not amplify a near-steady deflection, and a leak at 10 Hz let the bore's sub-audio
// return swing the jet's mean offset (±8 Hz sidebands at -28 dB on E4). 0 = the fixed leak.
SONARE_TUNABLE(kJetReceptivityStrouhalLow, 0.0f);
// Held level per octave above kPeakRefHz on the jet-drive path (dB): the bore level the source
// settles at falls 2.6 dB/oct where the reference rises 3; a monopole's radiation is +6. 0 = flat.
SONARE_TUNABLE(kJetDriveLevelTiltDb, 2.77154f);
// Open-end reflection cap on the jet-drive path: its loop is bounded by the split's saturation and
// the vortex loss, so the bore may reflect as a real one does; the cubic keeps kReflectMax.
constexpr float kJetDriveReflectMax = 0.98f;

/// The jet function: the S-shaped saturating transfer of the air jet deflecting
/// across the labium (Fabre-Hirschberg lumped model / STK JetTable), with an
/// offset asymmetry @p asym (kJetAsym at the home register) that seeds the even
/// harmonics. The odd cubic's small-signal slope is inverting near zero (the
/// oscillator drive); the clamp bounds the limit cycle.
float jet_table(float x, float asym) noexcept {
  const float y = x * (x * x - 1.0f) + asym * x * x;
  return y < -1.0f ? -1.0f : (y > 1.0f ? 1.0f : y);
}

}  // namespace

void FluteVoiceCore::start(const FlutePatchParams& params, double sample_rate, uint8_t note,
                           Velocity16 velocity, uint64_t seed) noexcept {
  const double host_sr = sample_rate > 0.0 ? sample_rate : kDefaultDawSampleRate;
  // The loop runs at the smallest multiple of the host rate whose bore and jet lines clear their
  // floor; everything below is built for that internal rate.
  const int factor = settle_loop_oversample(
      [&](int f) { return configure(params, host_sr * f, note, velocity, seed); });
  decimator_.configure(factor);
}

LoopBudget FluteVoiceCore::configure(const FlutePatchParams& params, double sr, uint8_t note,
                                     Velocity16 velocity, uint64_t seed) noexcept {
  const float srf = static_cast<float>(sr);
  noise_ = VoiceRandomSequence(seed);
  killed_ = false;
  drive_index_ = 0;
  lp_state_ = 0.0f;
  bore_.out = 0.0f;
  dc_x1_ = 0.0f;
  dc_y1_ = 0.0f;
  jet_write_ = 0;
  vib_phase_ = 0.0f;

  const float f0 = note_to_hz(note);
  // Held for retune_loop_comp(), which follows the pole wherever it moves.
  f0_ = f0;
  srf_ = srf;
  // The flute is open at both ends: the bore is a POSITIVE-feedback comb of one
  // full period, so the resonances land on the FULL harmonic series (f0, 2f0,
  // 3f0 …) the way an open flue pipe does. The jet buzzes the fundamental and
  // drives every harmonic; the asymmetric jet drive fills in the even harmonics
  // a stopped (odd-only) pipe would lack.
  // The jet locks the loop on its own period once the loop's phase is compensated: at 48 kHz
  // the fundamental reads within a cent of equal temperament over notes 56..80 with no trim.
  bore_.period = kFluteBoreLengthPeriods * srf / std::max(1.0f, f0);
  jet_ratio_ = std::clamp(params.jet_ratio, kJetRatioMin, kJetRatioMax);

  const float vel01 = velocity.f7() / 127.0f;
  const float vel_to_breath = std::clamp(params.vel_to_breath, 0.0f, 1.0f);
  const float level = std::clamp(
      (1.0f - vel_to_breath) * params.breath_pressure + vel_to_breath * vel01, 0.0f, 1.0f);
  // A fresh note starts unmodulated; the matrix re-sets the offsets on its
  // first render, and a voice with no excitation route never touches them.
  excite_.force01_base = level;
  excite_.force_mod01 = 0.0f;
  excite_.bright_mod01 = 0.0f;
  ctrl_coeff_ = ramp_coeff(kControlSmoothMs, sr);

  jet_reflection_ = std::min(std::clamp(params.jet_reflection, 0.0f, 1.0f), kReflectMax);
  end_reflection_ = std::min(std::clamp(params.end_reflection, 0.0f, 1.0f),
                             params.jet_drive ? kJetDriveReflectMax : kReflectMax);

  // Tone-hole lattice: one corner in Hz for every note, built at the loop's rate.
  lattice_hz_ =
      params.lattice_cutoff_hz > 0.0f
          ? std::min(std::max(params.lattice_cutoff_hz, kColourCornerMinHarmonic * f0), 0.45f * srf)
          : 0.0f;
  lattice_comp_ = 0.0f;
  lattice_.reset();
  if (lattice_hz_ > 0.0f) {
    lattice_.set(rt::rbj_lowpass(kTwoPi * lattice_hz_ / srf, sonare::constants::kButterworthQ));
    const float omega = kTwoPi * f0 / srf;
    lattice_comp_ = -std::arg(rt::biquad_response(lattice_.c, omega)) / std::max(omega, 1.0e-6f);
  }

  // Open-hole radiation is applied after the loop has advanced. Its first-order
  // high-pass models the radiated pressure's rise below the corner, while a
  // fundamental normalization keeps the note-on level anchored to the bore.
  radiation_hz_ = params.radiation_hz > 0.0f ? std::min(params.radiation_hz, 0.45f * srf) : 0.0f;
  radiation_.reset();
  radiation_scale_ = 1.0f;
  if (radiation_hz_ > 0.0f) {
    radiation_.set(rt::first_order_highpass(kTwoPi * radiation_hz_ / srf));
    const float omega = kTwoPi * f0 / srf;
    const float gain = std::abs(rt::biquad_response(radiation_.c, omega));
    radiation_scale_ = 1.0f / std::max(gain, 1.0f / kMaxRadiationGain);
  }

  // Open-end reflection: damping alone sets the per-traversal gain, a flat
  // scalar that is already note- and rate-invariant because the loop is
  // traversed f0 times a second whatever the rate. damping is not live-
  // controllable, unlike brightness, so it is computed once here.
  damping_gain_ = std::clamp(1.0f - kLossSpan * std::clamp(params.damping, 0.0f, 1.0f), 0.5f, 1.0f);

  // Open-end reflection lowpass: brightness -> pole a (y += (1-a)(x - y)). A
  // brighter end reflects more upper partials (a smaller pole).
  excite_.bright01_base = std::clamp(params.brightness, 0.0f, 1.0f);
  // Both axes are derived here and nowhere else. A note-on copy of the mapping
  // is free to drift from the control-rate one, and a single rounding apart is
  // enough for the first CC to move a sound the host did not ask to move.
  refresh_excitation_targets();
  snap_excitation();
  excite_.remember_base();

  // In-loop DC blocker pole: on the jet output, or on the returning pressure where the jet branch
  // holds no blocker and the mouth loss would otherwise charge the bore from an asymmetric wave.
  const float dc_corner_hz =
      params.jet_drive && params.jet_cycle_mean ? kBoreDcCornerHz : kDcCornerHz;
  dc_r_ = 1.0f - static_cast<float>(kTwoPi * dc_corner_hz / sr);
  // The blocker's phase lead at f0 as samples of the line it shortens: H = (1 - z^-1)/(1 - r z^-1).
  {
    const float omega = kTwoPi * f0 / srf;
    const float sw = std::sin(omega);
    const float cw = std::cos(omega);
    const float phase_dc = std::atan2(sw, 1.0f - cw) - std::atan2(dc_r_ * sw, 1.0f - dc_r_ * cw);
    dc_lead_samples_ = phase_dc / std::max(omega, 1.0e-6f);
  }
  // Loop phase servo (cubic path): the bore follows the injection's measured lead once a period.
  phase_servo_ = !params.jet_drive && params.loop_phase_servo;
  servo_.start(bore_.period, kTwoPi * f0 / srf, srf);

  // Register centring: above the first register the jet's offset falls per octave to centred.
  const float centring = std::clamp(params.jet_centring_per_octave, 0.0f, 4.0f);
  even_fade_ = centring > 0.0f
                   ? std::clamp(1.0f - centring * std::log2(f0 / (2.0f * kPeakRefHz)), 0.0f, 1.0f)
                   : 1.0f;
  jet_asym_ = kJetAsym * even_fade_;

  // Even-harmonic pump (the octave-dominant open-pipe colour).
  even_gain_ = kEvenPumpGain;
  even_state_ = 0.0f;
  even_hp_alpha_ =
      std::clamp(1.0f - std::exp(-kTwoPi * kEvenPumpDcHz / static_cast<float>(sr)), 0.0f, 1.0f);

  // Jet-drive source. The breath B is blowing pressure, so Uj = sqrt(2P/rho) goes as sqrt(B) and
  // the jet delay W/(kappa Uj), taken against the patch's own breath, is jet_ratio period
  // sqrt(B_ref/B).
  jet_drive_ = params.jet_drive;
  const float jet_offset_rest = std::clamp(params.jet_offset, 0.0f, 2.0f);
  jet_offset_ = jet_offset_rest * even_fade_;
  jet_drive_gain_ = kJetDriveGain;
  if (even_fade_ < 1.0f) {
    const float t_rest = std::tanh(jet_offset_rest);
    const float t = std::tanh(jet_offset_);
    jet_drive_gain_ *= (1.0f - t_rest * t_rest) / (1.0f - t * t);
  }
  jet_speed_ref_ =
      std::sqrt(std::max(std::clamp(params.breath_pressure, 0.0f, 1.0f), kJetBreathFloor));
  jet_drive_norm_ = 1.0f / std::max(2.0f * std::sin(kPi * f0 / srf), 1.0e-6f);
  jet_flow_z1_ = std::tanh(-jet_offset_);
  jet_eta_ = 0.0f;
  jet_eta_leak_ = std::exp(-kTwoPi * kJetDisplacementLeakHz / srf);
  // Receptivity band: both corners sit at a Strouhal number over the jet delay at the patch's own
  // breath, and each pole's phase delay at f0 (for the leak, its shortfall against a pure
  // integrator's) comes off the jet line so the delay alone still sets the tuning.
  const float omega0 = kTwoPi * f0 / srf;
  jet_lp_state_ = 0.0f;
  jet_lp_alpha_ = 0.0f;
  // On the servo path the blocker's lead lengthens the jet line, the one line it sits in.
  jet_lp_comp_ = phase_servo_ ? -dc_lead_samples_ : 0.0f;
  if (jet_drive_ && kJetReceptivityStrouhalLow > 0.0f) {
    jet_eta_leak_ = std::exp(-kTwoPi * kJetReceptivityStrouhalLow / (jet_ratio_ * bore_.period));
  }
  // A pure integrator (no shortfall to compensate) whose state gives up its mean once an actual
  // bore period has elapsed. The phase follows live pitch bend and vibrato in render_internal().
  jet_cycle_ratio_ = jet_drive_ && params.jet_cycle_mean ? 1.0f : 0.0f;
  jet_cycle_phase_ = 0.0f;
  jet_cycle_acc_ = 0.0f;
  if (jet_cycle_ratio_ > 0.0f) jet_eta_leak_ = 1.0f;
  // The limit reads the period peak the cycle mean already walks, so it needs that branch.
  jet_limit_ = jet_cycle_ratio_ > 0.0f ? std::clamp(params.jet_deflection_limit, 0.0f, 8.0f) : 0.0f;
  jet_limit_gain_ = 1.0f;
  jet_cycle_peak_ = 0.0f;
  if (jet_drive_) {
    jet_lp_comp_ -=
        (kPi - omega0) / (2.0f * omega0) - onepole_group_delay_samples(jet_eta_leak_, omega0);
  }
  // An integer half-width keeps the integer-sampled triangle linear-phase at every harmonic for
  // any fractional centre; the window never reaches past the shortest line the breath leaves.
  const float window = std::clamp(params.jet_receptivity_window, 0.0f, 0.7f);
  jet_window_half_ =
      jet_drive_ && window > 0.0f
          ? std::max(1, static_cast<int>(std::lround(window * jet_ratio_ * bore_.period)))
          : 0;
  if (jet_drive_ && jet_window_half_ == 0 && kJetReceptivityStrouhal > 0.0f) {
    jet_lp_alpha_ =
        1.0f - std::exp(-kTwoPi * kJetReceptivityStrouhal / (jet_ratio_ * bore_.period));
    jet_lp_comp_ += onepole_group_delay_samples(1.0f - jet_lp_alpha_, omega0);
  }

  retune_loop_comp();
  // The jet line is read at one sample or more as well, and it is the shorter of the two: its
  // delay is the jet ratio of the period, all of it a duration. On the jet-drive path the
  // shortest is at full breath.
  const float jet_span = jet_drive_ ? jet_ratio_ * jet_speed_ref_ : jet_ratio_;
  const LoopBudget budget =
      worst_loop_budget(loop_budget(bore_.period, bore_.comp, 1.0f, sr),
                        loop_budget(bore_.period, 0.0f, std::max(1.0f, 1.0f / jet_span), sr, 0.0f));

  // Both lines span the whole slab, because the line length is what bounds a
  // downward bend and the clamp enforcing it saturates silently -- a glide
  // simply stops descending while the note keeps sounding. What the note's own
  // period still decides is how much of the bore the onset seeds; the jet line
  // starts silent and so needs no span of its own. The seed IS the bore's
  // history, so the write position starts just past it and the first traversal
  // reads back over the seeded span exactly as it did when the line was no
  // longer than that span.
  bore_.configure(bore_.buffer, capacity_, bore_.period, bore_.comp, 1.15f);
  jet_write_ = 0;

  // Contour + textures. Every seeded level is a per-sample draw voiced at
  // kLossVoicedSr, so each carries the noise law's gain.
  const float noise_gain = noise_gain_at_rate(sr);
  breath_.start(params.attack_ms, params.release_ms, sr);
  release_pressure_ = 0.0f;
  breath_.set_overshoot_at_velocity(params.onset_breath_overshoot_db,
                                    params.onset_breath_overshoot_vel_db, vel01,
                                    params.onset_breath_settle_ms, sr);
  breath_noise_ = std::clamp(params.breath_noise, 0.0f, 1.0f) * kBreathNoiseDepth * noise_gain;
  // Normalize the slow pressure component at the mouth filter's corner.
  const float rad_corner = std::min(kBreathRadiationCornerHz, 0.45f * srf);
  breath_rad_alpha_ = 1.0f - std::exp(-kTwoPi * rad_corner / srf);
  const float radiation_level = std::clamp(params.breath_radiation, 0.0f, 1.0f);
  breath_rad_ = radiation_level * onepole_noise_rate_gain(rad_corner, sr);
  jet_edge_gain_ = jet_cycle_ratio_ > 0.0f && radiation_hz_ > 0.0f
                       ? std::min(radiation_level / kJetOffsetBreathRadiationReference, 1.0f)
                       : 0.0f;
  // For pole p the residual transfer is p(1-z^-1)/(1-p z^-1). Its fixed-band
  // amplitude retains a sqrt(p) factor after the lowpass noise correction.
  // Match that factor to the voiced rate, where the exponent is exactly zero.
  jet_air_gain_ = jet_edge_gain_ > 0.0f
                      ? kJetAir * std::exp(kPi * rad_corner *
                                           (1.0f / srf - 1.0f / static_cast<float>(kLossVoicedSr)))
                      : 0.0f;
  breath_rad_state_ = 0.0f;
  chiff_level_ = std::clamp(params.chiff, 0.0f, 1.0f) * kChiffDepth * noise_gain;
  chiff_coeff_ = ramp_coeff(params.chiff_ms, sr);

  // Voice-local vibrato LFO.
  vib_depth_ = std::clamp(params.vibrato_depth, 0.0f, 1.0f);
  const float vib_rate = std::clamp(params.vibrato_rate_hz, 0.1f, 12.0f);
  vib_inc_ = kTwoPi * vib_rate / srf;

  const float peak_est =
      std::clamp(kPeakBase + kPeakTilt * std::log2(std::max(1.0f, f0) / kPeakRefHz), 0.8f, 5.0f);
  output_scale_ = kOutputTargetPeak / peak_est;
  if (jet_drive_ && kJetDriveLevelTiltDb != 0.0f) {
    output_scale_ *= db_to_linear(kJetDriveLevelTiltDb * std::log2(f0 / kPeakRefHz));
  }

  // Prompt speech: pre-fill the bore with a low-level seeded noise burst so the
  // jet has an f0 component to lock onto rather than swelling up from silence.
  // The jet span starts silent. Past the seed the bore has to be cleared rather
  // than left alone: it is a slab slot the previous note wrote, and everything
  // outside the seed is read before it is written.
  const float prefill = kBorePrefill * breath_target_ * noise_gain;
  bore_.seed(prefill, noise_);
  if (jet_ != nullptr) {
    for (int i = 0; i < capacity_; ++i) jet_[static_cast<size_t>(i)] = 0.0f;
  }
  drive_index_ = static_cast<uint64_t>(bore_.prefill_span);

  // --- off-by-default advanced physics (Phase 4). When off, render() takes the
  // linear jet branch untouched (bit-identical). ---
  overblow_ = std::clamp(params.overblow, 0.0f, 1.0f);
  jet_turb_ = std::clamp(params.jet_turbulence, 0.0f, 1.0f);
  jet_turb_state_ = 0.0f;
  // Both followers are one-poles, so their coefficients are counts of samples
  // and move their corners with the rate exactly as the bore's pole did. Voiced
  // at 0.7 and 0.999 respectively, mapped here so the corner stays in Hz.
  jet_turb_alpha_ = 1.0f - loss_pole_at_rate(0.7f, sr);
  edge_hyst_ = std::clamp(params.edge_hysteresis, 0.0f, 1.0f);
  edge_hyst_state_ = 0.0f;
  edge_hyst_alpha_ = 1.0f - loss_pole_at_rate(0.999f, sr);
  vortex_ = std::clamp(params.vortex, 0.0f, 1.0f) * noise_gain;
  vortex_loss_ = std::max(params.vortex_loss, 0.0f);
  return budget;
}

float FluteVoiceCore::render(float pitch_ratio) noexcept {
  if (killed_) return 0.0f;
  return decimator_.run([&] { return render_internal(pitch_ratio); });
}

float FluteVoiceCore::render_internal(float pitch_ratio) noexcept {
  if (killed_) return 0.0f;
  if (bore_.buffer == nullptr || jet_ == nullptr || capacity_ < 8) return 0.0f;
  float ratio = pitch_ratio > 0.01f ? pitch_ratio : 0.01f;

  // Live control: ramp the steady breath / brightness / vibrato depth toward
  // their CC targets (control-rate host updates, audio-rate smoothing -> no
  // zipper).
  breath_target_ += ctrl_coeff_ * (breath_ctrl_target_ - breath_target_);
  lp_alpha_ += ctrl_coeff_ * (lp_alpha_target_ - lp_alpha_);
  if (lp_alpha_ != comp_alpha_) retune_loop_comp();
  loss_gain_ += ctrl_coeff_ * (loss_gain_target_ - loss_gain_);

  // Mouth-pressure contour: ramp toward the target (1 while blowing, 0 once
  // released), then the steady breath plus its turbulence and the onset chiff.
  breath_.advance();
  float breath = breath_target_ * breath_.level;
  const float steady_breath = breath;

  // Voice-local vibrato: a slow pitch (and slight level) undulation. Skipped
  // entirely at zero depth so a vibrato-free note is bit-identical.
  float vib_gain = 1.0f;
  if (vib_depth_ > 1.0e-4f) {
    const float v = std::sin(vib_phase_);
    vib_phase_ += vib_inc_;
    if (vib_phase_ >= kTwoPi) vib_phase_ -= kTwoPi;
    ratio *= std::exp2(kVibPitchCents * vib_depth_ * v * (1.0f / kCentsPerOctave));
    vib_gain = 1.0f + kVibAmp * vib_depth_ * v;
  }

  // One draw is the mouth turbulence: the jet reads it and the embouchure hole radiates it.
  const float turbulence =
      breath_noise_ > 0.0f || breath_rad_ > 0.0f ? noise_.bipolar_at(drive_index_) : 0.0f;
  if (breath_noise_ > 0.0f) {
    float n = turbulence;
    // 4b: amplitude-dependent, one-pole-shaped jet turbulence (gated).
    if (jet_turb_ > 0.0f) {
      jet_turb_state_ += jet_turb_alpha_ * (n - jet_turb_state_);
      n = (1.0f - jet_turb_) * n +
          jet_turb_ * (jet_turb_state_ + n) * (0.5f + 0.5f * breath_.level);
    }
    breath += breath * breath_noise_ * n;
  }
  if (chiff_level_ > 1.0e-4f) {
    breath += chiff_level_ * breath_target_ * noise_.bipolar_at(drive_index_ + 1u);
    chiff_level_ -= chiff_coeff_ * chiff_level_;
  }

  // Effective jet gain. 4a overblow (gated): push the jet gain toward the top of
  // the breath band so the upper register wins. 4c edge hysteresis (gated): the
  // register bias follows the breath direction. 4d vortex (gated): a rougher,
  // amplitude-gated source noise. All skipped when off (bit-identical).
  float jet_ref = jet_reflection_;
  if (overblow_ > 0.0f) {
    jet_ref *= 1.0f + 0.5f * overblow_ * std::max(0.0f, breath_.level - 0.5f);
  }
  if (edge_hyst_ > 0.0f) {
    edge_hyst_state_ += edge_hyst_alpha_ * (breath_.level - edge_hyst_state_);
    jet_ref *= 1.0f + 0.2f * edge_hyst_ * (edge_hyst_state_ - 0.5f);
  }

  // Open-pipe reflection from the previous bore output: one-pole loss lowpass,
  // POSITIVE feedback (an open-open pipe is a positive-feedback comb of the full
  // period — the full harmonic series). The returning pressure both drives the
  // jet (below) and re-enters the bore directly.
  lp_state_ += lp_alpha_ * (bore_.out - lp_state_);
  float temp = loss_gain_ * lp_state_;
  // Tone-hole lattice (gated): above its cutoff the holes pass the wave out rather than back.
  if (lattice_hz_ > 0.0f) temp = lattice_.process(temp);
  // Mouth vortex loss (gated): the flow u the returning pressure r drives solves u + K u|u| = r.
  if (vortex_loss_ > 0.0f) {
    temp = 2.0f * temp / (1.0f + std::sqrt(1.0f + 4.0f * vortex_loss_ * std::fabs(temp)));
  }
  // The cycle-mean path blocks DC here, so the mouth loss's mean neither recirculates nor ramps η.
  if (jet_cycle_ratio_ > 0.0f) {
    const float blocked = temp - dc_x1_ + dc_r_ * dc_y1_;
    dc_x1_ = temp;
    dc_y1_ = blocked;
    temp = blocked;
  }

  // Jet drive: the pressure difference across the flue drives the jet, which
  // convects (jet delay) and deflects across the labium (the cubic jet table).
  // On the jet-drive path the line carries the deflection alone: the mouth
  // pressure's fluctuation and the returning bore pressure, not the mean breath.
  float pd = (jet_drive_ ? breath - steady_breath : breath) - jet_ref * temp;
  if (vortex_ > 0.0f) {
    pd += vortex_ * 0.3f * breath_.level * breath_.level * noise_.bipolar_at(drive_index_ + 2u);
  }
  // A fraction of the PERIOD, not of the line: the line is short by a fixed sample count.
  float jet_period = jet_ratio_ * bore_.period / ratio;
  // The jet speed over its full-breath value. The contour level carries the onset overshoot,
  // so the overshoot applies to the blowing pressure, as on the brass mouth.
  float jet_speed = 0.0f;
  if (jet_drive_) {
    jet_speed =
        std::sqrt(std::max(0.0f, (breath_target_ - kBreathBase) / kBreathSpan) * breath_.level);
    const float stretch = jet_speed_ref_ / std::max(jet_speed, 1.0e-6f);
    jet_period *= kJetLengthCompensation > 0.0f
                      ? std::pow(stretch, 1.0f - std::min(kJetLengthCompensation, 1.0f))
                      : stretch;
  }
  // The receptivity pole's delay at f0 comes off the line (the servo puts the blocker's lead on).
  jet_period -= jet_lp_comp_;
  const float jet_delay = std::clamp(jet_period, 1.0f, static_cast<float>(capacity_ - 4));
  jet_delay_ = jet_delay;
  float pd_j = jet_window_half_ > 0 ? jet_window_read(jet_delay, pd)
                                    : rt::lagrange3_fractional_delay(
                                          jet_, static_cast<size_t>(capacity_), jet_write_,
                                          static_cast<int>(jet_delay * 256.0f), pd);
  float jet_out;
  float jet_offset_edge = 0.0f;
  float air_gain = jet_air_gain_;
  float jet_tone_gain = 1.0f;
  if (jet_drive_) {
    if (jet_lp_alpha_ > 0.0f) {
      jet_lp_state_ += jet_lp_alpha_ * (pd_j - jet_lp_state_);
      pd_j = jet_lp_state_;
    }
    // dQ/dt of the flow split Q ~ b Uj tanh((eta - y0)/b), eta in half-widths.
    // The jet deflection is the displacement the acoustic flow imposes: its integral, unit gain at
    // f0.
    jet_eta_ = jet_eta_leak_ * jet_eta_ + pd_j / jet_drive_norm_;
    if (jet_cycle_ratio_ > 0.0f) {
      // Advance by the actual fractional bore phase, including pitch bend. Treat the current
      // deflection as constant over this sample, and split its contribution if a cycle boundary
      // falls inside the sample. The loop can cross at most one boundary per sample.
      const float phase_step = std::clamp(ratio / bore_.period, 0.0f, 1.0f);
      const float phase_left = 1.0f - jet_cycle_phase_;
      const float before_boundary = std::min(phase_step, phase_left);
      jet_cycle_acc_ += jet_eta_ * before_boundary;
      jet_cycle_phase_ += before_boundary;
      jet_cycle_peak_ = std::max(jet_cycle_peak_, std::fabs(jet_eta_));

      if (phase_step >= phase_left) {
        // One phase unit is exactly one cycle, so the weighted integral is already its mean.
        jet_eta_ -= jet_cycle_acc_;
        jet_limit_gain_ =
            jet_limit_ > 0.0f && jet_cycle_peak_ > jet_limit_ ? jet_limit_ / jet_cycle_peak_ : 1.0f;

        // Only the remainder belongs to the new cycle, in its recentered coordinates.
        jet_cycle_phase_ = phase_step - before_boundary;
        jet_cycle_acc_ = jet_eta_ * jet_cycle_phase_;
        jet_cycle_peak_ = jet_cycle_phase_ > 0.0f ? std::fabs(jet_eta_) : 0.0f;

        // The losses see the bent note too. Revisit their phase once per period
        // during a bend, avoiding per-sample trigonometry on a held note.
        if (jet_cycle_ratio_ != ratio) {
          jet_cycle_ratio_ = ratio;
          retune_loop_comp();
        }
      }
    }
    const float flow = std::tanh(jet_limit_gain_ * jet_eta_ - jet_offset_);
    jet_out = jet_drive_gain_ * jet_speed * jet_drive_norm_ * (flow - jet_flow_z1_);
    if (jet_edge_gain_ > 0.0f) {
      const uint64_t prefill_span = static_cast<uint64_t>(bore_.prefill_span);
      const uint64_t elapsed_samples = drive_index_ - prefill_span;
      // The upper register locks quickly. Let its radiated tone grow as the jet
      // forms, keeping the existing slower speech of the lowest register.
      // A pressure overshoot accelerates the build-up. Limit the advance for
      // extreme custom pressures and keep the steady clock as a lower bound.
      const float pressure = std::clamp(breath_.level, 1.0f, 1.5f);
      const float after_lock =
          static_cast<float>(elapsed_samples) * pressure - kJetLockCycles * bore_.period;
      const float rise = std::min(kJetRiseSpan, 0.05f * srf_ * breath_.attack_coeff);
      const float progress = after_lock * breath_.attack_coeff;
      if (rise > 0.0f && progress < rise) {
        const float x = std::max(0.0f, progress / rise);
        const float remaining = (1.0f - x) * (1.0f - x) * (1.0f + 2.0f * x);
        const float upper = std::clamp((f0_ / kPeakRefHz - 1.6f) * 2.5f, 0.0f, 1.0f);
        jet_tone_gain = 1.0f - kJetRiseDepth * jet_edge_gain_ * upper * remaining;
      }
      // For F = tanh(eta - offset), dF/dOffset = F² - 1. Its first difference
      // is dF * (F + Fprev). Vary this source smoothly on a separate noise
      // stream so a held note changes colour without steering the bore.
      const double knot_position =
          static_cast<double>(elapsed_samples) * (kJetOffsetWanderRateHz / srf_);
      const uint64_t knot_index = static_cast<uint64_t>(knot_position);
      const float knot_fraction =
          static_cast<float>(knot_position - static_cast<double>(knot_index));
      const float smooth_fraction = knot_fraction * knot_fraction * (3.0f - 2.0f * knot_fraction);
      const float target0 = noise_.bipolar_at(kJetOffsetWanderStream + knot_index);
      const float target1 = noise_.bipolar_at(kJetOffsetWanderStream + knot_index + 1u);
      const float wander = target0 + (target1 - target0) * smooth_fraction;
      // Keep the onset clock running through note-off so short articulations
      // lose their initial rush of air even when the pressure target is held.
      const float age = static_cast<float>(elapsed_samples) * breath_.attack_coeff;
      const float span =
          std::min(kJetAttackSpan, kMaxJetFormationSeconds * srf_ * breath_.attack_coeff);
      if (age < span) {
        const float u = age / span;
        const float remaining = 1.0f - u;
        // Scale only the extra rush with the forming jet. The steady breath
        // remains audible independently of the coherent tone.
        air_gain *=
            1.0f + jet_tone_gain * kJetAttackAir * remaining * remaining * (1.0f + 2.0f * u);
      }
      if (breath_.releasing && release_pressure_ > kJetReleasePressureFloor &&
          jet_tone_gain < 1.0f) {
        // As the jet stops, the bore still radiates its stored energy. Remove
        // only the unspent onset loss, leaving the turbulence and loop alone.
        // The first one-pole step is the largest fractional pressure drop.
        const float slope =
            std::min(kJetStopSlope, 1.0f / (kJetStopMinSeconds * srf_ * breath_.release_coeff));
        const float stop =
            std::clamp(slope * (1.0f - breath_.level / release_pressure_), 0.0f, 1.0f);
        const float eased = stop * stop * (3.0f - 2.0f * stop);
        jet_tone_gain = std::min(1.0f, jet_tone_gain + (1.0f - jet_tone_gain) * eased);
      }
      const float offset_weight = kJetOffsetWander * wander + kJetOffsetBias * (1.0f - even_fade_);
      jet_offset_edge = jet_out * (flow + jet_flow_z1_) * offset_weight;
    }
    jet_flow_z1_ = flow;
  } else {
    jet_out = jet_table(pd_j, jet_asym_);
  }

  // DC-block the jet output, then drive the bore: jet flow plus the bore end
  // reflection. The zero-mean jet-drive branch carries no DC; its blocker sits on the return.
  float jet_dc = jet_out;
  if (jet_cycle_ratio_ == 0.0f) {
    jet_dc = jet_out - dc_x1_ + dc_r_ * dc_y1_;
    dc_x1_ = jet_out;
    dc_y1_ = jet_dc;
  }
  const float gate = breath_.gate();
  float into_bore = WindBore::injection(end_reflection_ * temp, jet_dc, gate);

  // Even-harmonic pump: a half-wave rectified bore feedback carries a strong 2f0
  // component (the asymmetric jet drive of an offset flue), yet stays bounded by
  // the signal itself (|rect| <= |temp|), unlike a squared term which would
  // runaway. Strip its DC (a slow follower) and inject the 2f0 content into the
  // bore, whose octave resonance amplifies it — the open-flue-pipe octave that
  // voices above the odd partials.
  // The jet-drive path takes its even harmonics from the jet offset instead.
  if (!jet_drive_) {
    const float rect = temp > 0.0f ? temp : 0.0f;
    even_state_ += even_hp_alpha_ * (rect - even_state_);
    // Bound the injected pump: the jet path self-limits through its cubic clamp and
    // the direct end reflection is contractive (< 1), so bounding the pump too
    // keeps the whole loop BIBO-stable even at maximum drive (bright, undamped, high
    // reflection, high breath) — the pump is a colour, not an energy source.
    // Only the rectifier's even image (|x|/2) fades; its x/2 is loop gain the tuning rests on.
    float pump = even_fade_ < 1.0f
                     ? even_gain_ * (0.5f * temp + even_fade_ * (rect - 0.5f * temp - even_state_))
                     : even_gain_ * (rect - even_state_);
    pump = pump < -1.5f ? -1.5f : (pump > 1.5f ? 1.5f : pump);
    into_bore = WindBore::injection(into_bore, pump, gate);
  }
  if (phase_servo_ &&
      servo_.step(temp, into_bore, kTwoPi * f0_ * ratio / srf_, bore_.period / ratio)) {
    retune_loop_comp();
  }
  bore_.advance(into_bore, ratio);
  ++drive_index_;

  // The saturated jet holds its own amplitude, but the onset's extra mouth
  // pressure speeds the jet as sqrt(P), and its radiated pressure follows that speed.
  // The jet-drive source already scales with the jet speed.
  float radiated = bore_.out;
  if (jet_edge_gain_ > 0.0f) radiated += jet_offset_edge * gate * jet_edge_gain_;
  if (radiation_hz_ > 0.0f) {
    radiated = radiation_scale_ * radiation_.process(radiated);
  }
  if (jet_edge_gain_ > 0.0f) radiated *= jet_tone_gain;
  // The embouchure hole radiates the mouth pressure's own fluctuation, outside the loop (gated).
  if (breath_rad_ > 0.0f) {
    const float air = breath_rad_ * steady_breath * turbulence;
    breath_rad_state_ += breath_rad_alpha_ * (air - breath_rad_state_);
    if (jet_edge_gain_ > 0.0f) {
      // A centred jet leaks less slow pressure. The edge still radiates the
      // rapid fluctuations left over after the mouth-pressure lowpass.
      const float leakage = even_fade_ + kJetResidual * (1.0f - even_fade_);
      radiated += leakage * breath_rad_state_ + air_gain * (air - breath_rad_state_);
    } else {
      radiated += breath_rad_state_;
    }
  }
  const float out = output_scale_ * vib_gain * radiated;
  return breath_.overshoot > 0.0f && !jet_drive_ ? out * std::sqrt(breath_.overshoot_ratio()) : out;
}

float FluteVoiceCore::jet_window_read(float delay, float input) noexcept {
  const size_t size = static_cast<size_t>(capacity_);
  jet_[jet_write_] = input;
  const float half = static_cast<float>(jet_window_half_);
  const int first = std::max(0, static_cast<int>(std::ceil(delay - half)));
  const int last = std::min(capacity_ - 1, static_cast<int>(std::floor(delay + half)));
  float acc = 0.0f;
  float weight = 0.0f;
  for (int i = first; i <= last; ++i) {
    const float w = 1.0f - std::fabs(static_cast<float>(i) - delay) / half;
    if (w <= 0.0f) continue;
    acc += w * jet_[(jet_write_ + size - static_cast<size_t>(i)) % size];
    weight += w;
  }
  jet_write_ = (jet_write_ + 1) % size;
  return weight > 0.0f ? acc / weight : 0.0f;
}

void FluteVoiceCore::set_excitation_base(const ExcitationAxes& base, uint32_t present) noexcept {
  if ((present & kAxisForce) != 0u) hold_onset();
  excite_.set_base(base, present);
  refresh_excitation_targets();
}

void FluteVoiceCore::restore_excitation_base() noexcept {
  excite_.restore_base();
  refresh_excitation_targets();
}

void FluteVoiceCore::set_excitation_mod(const ExcitationAxes& offsets) noexcept {
  excite_.set_mod(offsets);
  refresh_excitation_targets();
}

void FluteVoiceCore::refresh_excitation_targets() noexcept {
  const float b = std::clamp(excite_.force01_base + excite_.force_mod01, 0.0f, 1.0f);
  breath_ctrl_target_ = kBreathBase + kBreathSpan * b;

  // brightness is CC74-live, so the whole solve is redone on every write rather
  // than at note-on alone; freezing it in start() would silently kill the live
  // control.
  const float br = std::clamp(excite_.bright01_base + excite_.bright_mod01, 0.0f, 1.0f);
  // The pole the ear voiced, at kLossVoicedSr. The clamp is provably slack for
  // any br in [0,1] -- it ranges [0.50, 0.80], well inside [0, 0.95] -- and is
  // kept only to reproduce the shipped formula exactly.
  const float a_shipped = std::clamp(0.80f - 0.30f * br, 0.0f, 0.95f);
  const float a_voiced = std::min(a_shipped, std::exp(-kTwoPi * kColourCornerMinHarmonic * f0_ /
                                                      static_cast<float>(kLossVoicedSr)));
  lp_alpha_target_ = 1.0f - loss_pole_at_rate(a_voiced, srf_);
  // The per-traversal gain needs no mapping: the loop is traversed f0 times a
  // second whatever the rate, so `damping_gain_` already means the same thing.
  loss_gain_target_ = damping_gain_;
}

void FluteVoiceCore::retune_loop_comp() noexcept {
  // One feedback register (bore_.out is consumed one sample after it is
  // produced) plus the reflection lowpass's phase delay at f0, less the jet
  // path's DC-blocker phase LEAD there, as the flue pipe takes it: left in, the
  // lead read +20 cents at note 36 and +11 at 48.
  const float a = 1.0f - lp_alpha_;
  float omega = kTwoPi * f0_ / srf_;
  float lead = phase_servo_ ? servo_.lead : dc_lead_samples_;
  float lattice_delay = lattice_comp_;
  if (jet_cycle_ratio_ > 0.0f && jet_cycle_ratio_ != 1.0f) {
    omega = std::min(omega * jet_cycle_ratio_, 0.9f * kPi);
    // Phase of (1 - z^-1)/(1 - r z^-1), in half angles to avoid cancellation.
    lead = std::atan2((1.0f - dc_r_) * std::cos(0.5f * omega),
                      (1.0f + dc_r_) * std::sin(0.5f * omega)) /
           omega;
    if (lattice_hz_ > 0.0f) {
      lattice_delay = -std::arg(rt::biquad_response(lattice_.c, omega)) / omega;
    }
  }
  bore_.comp = 1.0f + onepole_group_delay_samples(a, omega) - lead + lattice_delay;
  comp_alpha_ = lp_alpha_;
}

void FluteVoiceCore::snap_excitation() noexcept {
  breath_target_ = breath_ctrl_target_;
  lp_alpha_ = lp_alpha_target_;
  loss_gain_ = loss_gain_target_;
}

void FluteVoiceCore::release() noexcept {
  if (!breath_.releasing) release_pressure_ = breath_.level;
  breath_.release();
}

void FluteVoiceCore::kill() noexcept {
  killed_ = true;
  decimator_.reset();
  breath_.kill();
  release_pressure_ = 0.0f;
  lp_state_ = 0.0f;
  lattice_.reset();
  radiation_.reset();
  radiation_scale_ = 1.0f;
  jet_eta_ = 0.0f;
  jet_cycle_ratio_ = 0.0f;
  jet_cycle_phase_ = 0.0f;
  jet_cycle_acc_ = 0.0f;
  jet_cycle_peak_ = 0.0f;
  jet_limit_gain_ = 1.0f;
  bore_.out = 0.0f;
  dc_x1_ = 0.0f;
  dc_y1_ = 0.0f;
  chiff_level_ = 0.0f;
  jet_turb_state_ = 0.0f;
  breath_rad_state_ = 0.0f;
}

}  // namespace sonare::midi::synth
