#pragma once

/// @file reed_voice.h
/// @brief Reed-woodwind core for the NativeSynth voice — clarinet, saxophone,
///        oboe, bassoon. A breath-excited Smith single-reed waveguide: a
///        memoryless reed valve gates the mouth pressure into a travelling-wave
///        bore, and that one nonlinearity plus the bore resonance is the whole
///        instrument (McIntyre, Schumacher & Woodhouse 1983).
///
/// The valve comes in two forms and the choice is the loudest decision here.
/// The default is STK's linearisation, a straight line through the operating
/// point clamped at both ends; it is stable everywhere but its only curvature is
/// a weak quadratic term, so at the pressures the bank plays it drives the bore
/// with something close to a sine. `closing_pressure` swaps in the channel's own
/// physics — a linearly closing opening and a Bernoulli flow — which is what
/// puts a series over the fundamental. That valve sees the bore pressure proper,
/// the returning wave plus the wave it launches, so its drop is solved per
/// sample rather than read off the returning wave: the flow's slope is unbounded
/// at zero drop, and taken explicitly it reflected far past unity and ran the
/// loop period-doubled.
///
/// Cylinder vs cone is loop topology, not EQ, and is the decision the
/// declarations do not show: the clarinet's cylinder is a negative-feedback comb
/// of half the period (odd harmonics, overblowing at the twelfth), the cone a
/// positive-feedback comb of the full period. The cone is the cylindrical
/// approximation, not a true apex junction.
///
/// The delay buffer is not owned here — the host attaches one bore span per
/// voice slot before start(). Either @c bell_cutoff_hz or @c bell_radiation_hz
/// enables radiation on the output. With both off the core emits bore pressure.
/// Both valves are bounded (the table to [-1,1],
/// the flow by an opening that closes to zero), the bell loss gain is held
/// under what the bell lowpass and the DC blocker leave below unity, and the
/// tonehole junction is contractive, so it adds no gain to the loop.
///
/// RT contract: attach()/start()/render() are allocation-free. Determinism:
/// breath turbulence and onset chiff come from the counter-based
/// (voice_index, note, age) stream, so identical events render bit-identically.

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "midi/control_value.h"
#include "midi/synth/excitation_axes.h"
#include "midi/synth/passive_coupling.h"
#include "midi/synth/string_loop.h"
#include "midi/synth/voice_random.h"
#include "midi/synth/wind_bore.h"
#include "midi/synth/wind_breath.h"
#include "rt/biquad_design.h"
#include "util/constants.h"
#include "util/numeric_validation.h"

namespace sonare::midi::synth {

/// Lowest fundamental the bore delay line is sized for; covers the contrabassoon
/// low range with pitch-bend headroom (a reed wind never sounds below this, but
/// the margin keeps a bent-down low note inside the buffer).
inline constexpr float kReedMinFundamentalHz = 20.0f;

/// Per-bore buffer capacity (samples) for @p sample_rate: a full period at the
/// lowest fundamental (the cylinder uses half this; sizing for the whole period
/// leaves room for the conical (full-period) bore and bend-down headroom).
inline int reed_buffer_capacity(double sample_rate) noexcept {
  const double sr = sample_rate > 0.0 ? sample_rate : ::sonare::constants::kDefaultDawSampleRate;
  return ::sonare::numeric::saturating_int_count(std::trunc(sr / kReedMinFundamentalHz) + 8.0);
}

/// Whole-voice slab capacity (samples) the host must allocate: one bore span.
inline int reed_slab_capacity(double sample_rate) noexcept {
  return reed_buffer_capacity(sample_rate);
}

/// Reed-woodwind section of a NativeSynthPatch (used when mode == kReed).
struct ReedPatchParams {
  /// Steady mouth pressure in [0,1]: how hard the player blows, i.e. the dynamic
  /// level. It sets the breath that drives the reed valve; the reed only speaks
  /// above a threshold, so very low values approach silence.
  float breath_pressure = 0.6f;
  /// Note velocity -> breath pressure in [0,1]: how much the struck velocity
  /// opens the breath (0 = velocity-independent dynamics, 1 = velocity is the
  /// dynamic).
  float vel_to_breath = 0.6f;
  /// Reed stiffness in [0,1] (the reed-table slope): soft, dark reed through a
  /// hard, bright, buzzier reed. Higher = a steeper table = a stiffer reed.
  float reed_stiffness = 0.5f;
  /// Reed rest opening in [0,1] (the reed-table offset): how far the reed tip
  /// sits open at rest. 1 = a wide-open, freely-blowing reed; 0 = a tightly
  /// closed reed that pinches shut sooner (a more pinched, nasal tone).
  float reed_opening = 0.5f;
  /// Conical bore: false = a cylindrical bore closed at the reed (clarinet) with
  /// odd harmonics only; true = a conical bore (saxophone / oboe / bassoon)
  /// approximated as an open pipe with the full harmonic series.
  /// A bore too short for its line to be read at one sample or more (a cylinder's half-period
  /// loop above sample_rate / 4) runs its loop at an integer multiple of the host rate, so every
  /// note below Nyquist sounds its own pitch.
  bool conical = false;
  /// Bell reflection-filter openness in [0,1]: how brightly the bore reflects at
  /// the bell (1 = bright/edgy, 0 = dark/covered). The loop lowpass.
  float brightness = 0.5f;
  /// Bore damping in [0,1]: the bell loop loss. Low = a purer, more sustained,
  /// sharply pitched tone; high = a more damped, quicker-speaking tone. The
  /// breath replenishes the loss either way (the note is sustained).
  float damping = 0.4f;
  /// Bell radiation corner (Hz): above 0 the core emits the radiated field — a
  /// one-pole highpass on the bore pressure with partial compensation for
  /// attenuation at the fundamental and a fixed makeup gain. Output-side
  /// only, unlike brass's @c bell_cutoff_hz: a one-pole loop lowpass at a
  /// lattice-cutoff corner pulled the pitch 5-15 cents and broke registers,
  /// where the bell's own loop filter stays as voiced. With @c cone_growth on,
  /// the throat term shapes the bore pressure before it radiates. A cylindrical
  /// Bernoulli valve also contributes the flow swept by the moving reed.
  /// Zero bypasses both the radiation filter and this flow contribution.
  float bell_radiation_hz = 0.0f;
  /// Bell corner frequency (Hz) of the open tone-hole lattice: above 0 the loop
  /// reflection is a Butterworth lowpass on this corner and the radiated field a
  /// first-order highpass on it, since below the lattice cutoff the open holes
  /// radiate as a small source rising about 6 dB per octave.
  /// @c brightness and CC74 move it in octaves; the loop compensation carries
  /// the lowpass's phase delay so the pitch holds. Takes precedence over
  /// @c bell_radiation_hz. 0 = off -> the render is bit-identical.
  float bell_cutoff_hz = 0.0f;
  /// Breath rise on note-on (ms): the reed takes a few periods to lock into
  /// oscillation, so the mouth pressure ramps in rather than stepping.
  float attack_ms = 40.0f;
  /// Breath fall on note-off (ms): the player tongues off and the bore rings
  /// down.
  float release_ms = 80.0f;
  /// Breath turbulence in [0,1]: a subtle deterministic noise on the mouth
  /// pressure (the air rushing past the reed), 0 = a perfectly steady breath.
  /// Kept small; the noise is the seeded per-voice stream so bounces stay
  /// bit-identical.
  float breath_noise = 0.12f;
  /// Onset speech transient (chiff) in [0,1]: the brief bright noise as the reed
  /// starts to speak, so the note articulates rather than swelling in.
  float chiff = 0.4f;
  /// Chiff decay time constant (ms).
  float chiff_ms = 12.0f;
  /// Tongued-onset breath overshoot (dB of mouth pressure) at velocity 127: how
  /// far the mouth pressure stands above its held level as the tongue releases
  /// it, before it settles. On the Bernoulli valve it raises the loop gain while
  /// it lasts, so the note grows faster rather than louder; the linearised table
  /// has no headroom for it and ignores it. Applies only while no input streams
  /// the breath. 0 = off -> bit-identical.
  float onset_breath_overshoot_db = 0.0f;
  /// Time the breath overshoot takes to settle back onto the held level (ms, ~95%).
  float onset_breath_settle_ms = 40.0f;
  /// Change of the breath overshoot per doubling of velocity (dB), read down from
  /// velocity 127: positive gives a soft note less of it.
  float onset_breath_overshoot_vel_db = 0.0f;

  // --- off-by-default advanced physics (Phase 4; C-ABI non-exposed, gated) ---
  /// Dynamic (mass-spring) reed: the memoryless reed table assumes a massless
  /// reed, so it lacks the reed's own resonance and inertia. This adds a damped
  /// mass-spring reed whose displacement biases the table's operating point — the
  /// reed rings at its natural frequency, boosting the partials near it (the
  /// "reed formant" edge) and adding a live beating to the attack, the way a real
  /// cane reed does. Like the bowed string's elasto-plastic friction, the sharp
  /// table is KEPT (so the harmonic structure survives) and only biased. With
  /// the Bernoulli valve below on there is no table to bias, and the same reed
  /// becomes the VALVE: its opening turns from a function of the current
  /// pressure drop into a state, driven toward the static valve's opening at DC
  /// gain 1 — so the static valve is the dynamic one's fixed point and the
  /// oscillating band is unchanged. What that buys is not the reed's inertia,
  /// which is an order below the bore's own seed, but the tongue: the reed is
  /// held shut against the lay until the mouth pressure has risen, and the
  /// swing from a closed channel is the pulse that speaks the note. OFF by
  /// default -> the render path is bit-identical on both branches, and neither
  /// goldens nor parity move.
  bool dynamic_reed = false;
  /// Reed natural frequency in [0,1] (only when dynamic_reed): low = a soft, low
  /// reed resonance (a darker, rounder cane reed); high = a stiff, high reed
  /// resonance (a brighter, edgier reed formant). With the Bernoulli valve on it is
  /// the valve's own resonance, so it sets how fast the reed swings open.
  float reed_resonance = 0.5f;

  /// Bernoulli-valve closing pressure: the mouth-minus-bore drop at which the reed
  /// channel shuts. The shipped valve is the linearised reed table (STK's
  /// `offset + slope*dp`, hard-clamped), whose only nonlinearity is a weak
  /// quadratic term, so the bore is driven by a near-sine and the radiated
  /// spectrum has no formant for a body to resonate. This replaces it with the
  /// channel's own physics: the opening closes linearly toward beating and the
  /// flow follows the square root of the pressure drop, which saturates on a
  /// curve rather than on a clamp — a full harmonic series, and a drive that
  /// stays a continuous function of its own controls. In the region that voices
  /// the bank the clamped table is not one: a 0.05 step in its slope swings a
  /// single note's brightness by 2.8 octaves. 0 = off -> the linearised table is
  /// used and the render is bit-identical.
  float closing_pressure = 0.0f;
  /// How much of the reed's flow the bore receives (only when
  /// closing_pressure > 0), dimensionless: the flow-to-pressure gain over the
  /// square root of pressure_scale * closing_pressure. Sets the oscillation
  /// amplitude and, with it, how far the opening swings — so it reads as drive
  /// rather than as level, and the patch's own gain is what holds the loudness.
  /// The drop's solve has one root while this stays under 1; past that the
  /// valve has two states to choose between and chatters. Clamped to
  /// PassiveCoupling::kMaxZeta.
  float zeta = 0.7f;
  /// Valve pressure scale (closing_pressure > 0): a level, +6 dB per doubling; growth unchanged.
  float pressure_scale = 1.0f;
  /// Exponent of the voice-amplifier velocity curve, (velocity/127)^e; 2 is the
  /// SoundFont curve, bit-identical to it.
  float velocity_exponent = 2.0f;
  /// Tongue-release pressure step, as a ratio of the mouth pressure at release. Non-zero,
  /// the tongue holds the reed against the lay until the breath has risen, and the flow
  /// that starts when it lets go launches this step into the bore for one traversal: the
  /// amplitude the note grows from (measured at 0.036 on a clarinet), not the rate it
  /// grows at. Either valve. 0 = off -> bit-identical.
  float tongue_step = 0.0f;
  /// @note With the Bernoulli valve on, reed_stiffness and reed_opening address
  /// the table it replaces and stop reaching the sound. dynamic_reed does not:
  /// it turns the valve's own opening into a state (see its field above).

  /// Register vent in [0,1]: opening the register key vents the bore near the
  /// mouthpiece, damping the fundamental so the tube speaks its upper register
  /// (a clarinet's twelfth, a cone's octave). Modelled as a gated in-loop
  /// damping of the low band that pushes the dominant mode upward toward the
  /// register break. 0 = off -> render is bit-identical (the vent is skipped).
  float register_vent = 0.0f;

  /// Growl in [0,1]: the sax/reed "growl" — a low-frequency modulation of the
  /// breath (from humming or fluttering while blowing) that sidebands the tone
  /// with a rough, vocal edge. A deterministic sub-audio LFO on the mouth
  /// pressure. 0 = off -> render is bit-identical (no modulation).
  float growl = 0.0f;

  /// Growth cone in [0,1] (CONICAL bores only): the Phase-1 cone is a
  /// cylindrical approximation (a bare positive-feedback comb, STK Saxofony
  /// style) — it gets the full harmonic series but lacks the truncated cone's
  /// THROAT, so its fundamental is weak and open-pipe-like. A real cone's
  /// pressure is p = u/r (u = r*p is the travelling wave), so near the truncated
  /// apex the small radius r amplifies the low end — the "growing" apex term.
  /// Lossless, that apex reflection is an integrator with a pole on the unit
  /// circle (the growing exponential Smith's TIIR filters bound); here it is
  /// realised as the stable leaky one-pole throat integrator (pole < 1 — the
  /// practical bounded form of the growth term), whose low-band output is fed
  /// back into the bore so the fundamental and low partials bloom the way a
  /// saxophone's or oboe's do. Ignored for a cylinder (clarinet). 0 = off ->
  /// render is bit-identical (the throat integrator is skipped).
  float cone_growth = 0.0f;

  /// Open side hole in [0,1]: its area over the bore's, as a share of the widest
  /// hole the engine voices. A three-port pressure junction on the bore whose
  /// branch radiates and returns nothing (Keefe 1982; Scavone & Smith 1997), so
  /// it only takes energy: modes with pressure at the hole are damped and partly
  /// reflected, modes with a node there pass untouched. On the cylinder the hole
  /// sits at the twelfth's node, so the fundamental gives way to it; on the cone
  /// it sits at the odd modes' node and takes from the even ones. It adds no
  /// loop gain at any frequency, so it cannot support a mode: what a fit wants
  /// held up is the valve's (@c zeta) and the bell loss's (@c damping) to give.
  /// 0 = off -> render is bit-identical (the junction is skipped).
  float tonehole = 0.0f;
};

/// Per-voice reed-woodwind state, embedded in NativeSynthVoice. The voice's
/// amplitude envelope / filter / mod matrix and the shared BodyResonator wrap
/// around this core; render() returns the raw bore pressure, or the radiated
/// field when the patch names a bell radiation corner.
class ReedVoiceCore {
 public:
  /// CONTROL-thread wiring (or audio-thread pointer assignment before start()):
  /// hands the core its bore delay span (@p capacity samples). The slab outlives
  /// the voice.
  void attach(float* bore, int capacity) noexcept {
    bore_.buffer = bore;
    bore_.capacity = capacity;
  }

  /// Configures the bore for @p note / @p velocity and zeroes / seeds the used
  /// span. @p seed drives the deterministic breath noise and onset chiff.
  void start(const ReedPatchParams& params, double sample_rate, uint8_t note, Velocity16 velocity,
             uint64_t seed) noexcept;
  /// Renders one sample; @p pitch_ratio is the common per-sample pitch factor
  /// (bend / vibrato / drift), 1 = on pitch.
  float render(float pitch_ratio) noexcept;
  /// Note-off: tongue off (ramp the breath to zero); the bore rings down.
  void release() noexcept;
  /// Immediate silence.
  void kill() noexcept;
  /// The factor the loop runs at per host sample, settled at start(); 1 when no line is floored.
  int oversample() const noexcept { return decimator_.factor(); }

  // --- live continuous control (reeds are a continuous-control instrument; the
  // host drives these from MIDI CCs while the note sounds). Each sets a smoothing
  // TARGET the render ramps toward (no zipper); call snap_excitation() to jump
  // to the targets without a glide. Loudness/dynamics are NOT driven here — they
  // come from the voice's velocity / expression VCA, because pushing the breath
  // toward the beating threshold would silence the reed. ---

  /// Base axis positions in [0,1] from the patch or a CC. @p present names the
  /// fields the caller filled (ExcitationAxisMask); an axis it does not name
  /// keeps the value the note started with. Force is mouth pressure (CC2),
  /// bounded to the reed's stable oscillating band so more breath colours the
  /// tone toward the beating edge without ever crossing into the slammed-shut
  /// silent regime; brightness (CC74) opens the bell reflection filter.
  void set_excitation_base(const ExcitationAxes& base, uint32_t present) noexcept;
  void restore_excitation_base() noexcept;
  /// Mod-matrix offsets on the same axes, in the same normalized units. Held
  /// apart from the base so the two compose rather than overwrite, and applied
  /// through the same smoothing ramp: this is a control-rate destination, not an
  /// audio-rate path into the bore.
  void set_excitation_mod(const ExcitationAxes& offsets) noexcept;
  /// Jump the smoothed controls to their targets (seed a fresh note at the
  /// host's current CC positions without an audible glide).
  void snap_excitation() noexcept;
  /// Drops the onset overshoot: the breath is driven by an input, or velocity
  /// means nothing, so the synthesized tonguing would play over the player.
  void hold_onset() noexcept { breath_.hold_overshoot(); }

  /// The dynamic reed's biquad numerator gain and denominator pair {b0, a1, a2}
  /// as start() last built them for the running sample rate.
  std::array<float, 3> dynamic_reed_coefficients() const noexcept {
    return {reed_b0_, reed_a1_, reed_a2_};
  }

 private:
  // Builds the whole voice for a loop running at @p sr (the host rate times the oversampling
  // factor) and returns the bore's budget at that rate.
  LoopBudget configure(const ReedPatchParams& params, double sr, uint8_t note, Velocity16 velocity,
                       uint64_t seed) noexcept;
  // One sample of the loop at the internal rate.
  float render_internal(float pitch_ratio) noexcept;
  // Recomposes the two smoothing targets from their bases and the offsets.
  void refresh_excitation_targets() noexcept;
  // Re-solves bore_.comp and loss_cap_ from the pole lp_alpha_ now holds.
  void retune_loop_comp() noexcept;
  // Recomputes the radiation gain for the pole rad_alpha_ holds and the sounding pitch.
  void refresh_radiation_scale() noexcept;

  // Bore delay line (host-owned): the travelling-wave air column. period is
  // the loop period (samples); comp the delay not carried in the line
  // (feedback register + loop-filter phase). The cylinder uses half the
  // period (negative-feedback comb, odd harmonics); the cone the full period.
  // prefill_span is how much of the line the onset seeds — the note's own
  // loop period plus the margin the seed needs, which is shorter than the
  // line itself. out is the last delay-line output (the pressure returning to
  // the reed next sample).
  WindBore bore_{nullptr, 0, 0, 0, 0.0f, 1.0f, 0.0f};
  // Feedback sign: -1 = cylinder (odd harmonics), +1 = cone (full harmonics).
  float sign_ = -1.0f;
  // Rate the loop runs at (host rate times the oversampling factor): refresh_excitation_targets()
  // needs it on a live CC74 write, which carries no sample-rate parameter of its own.
  double sample_rate_ = ::sonare::constants::kDefaultDawSampleRate;
  // Brings the oversampled loop back to the host rate; the identity at factor 1.
  LoopDecimator decimator_;

  // Bell reflection: one-pole loop lowpass y += alpha*(x - y), a loss gain, and
  // the sign (folded in render). Both are solved together as a
  // frequency-referenced pair (see loss_gain_ship_ below) rather than set
  // independently, so both live-ramp toward their CC74 targets.
  float lp_alpha_ = 1.0f;
  // What retune_loop_comp() needs besides the pole: the fundamental in radians
  // per sample, the highpass phase lead and its scale, the valve lag, and the
  // lp_alpha_ bore_.comp was last solved for.
  float comp_omega_ = 0.0f;
  float comp_lead_scale_ = 0.0f;
  float comp_lead_ = 0.0f;
  float comp_valve_ = 0.0f;
  float comp_alpha_ = -1.0f;
  float lp_state_ = 0.0f;
  float loss_gain_ = 0.95f;
  // The shipped flat loss gain from damping (damping is not CC-live, so this is
  // fixed at note-on). Kept only to anchor the frequency-referenced law in
  // refresh_excitation_targets() — never applied to render() directly.
  float loss_gain_ship_ = 0.95f;
  /// Per-traversal gain paying for the bore read's magnitude relative to the voiced rate (1 at it).
  float interp_gain_ = 1.0f;
  // In-loop DC blocker (the cone's positive-feedback comb has a DC mode that
  // does not radiate; the cylinder needs it too once driven).
  float dc_x1_ = 0.0f;
  float dc_y1_ = 0.0f;
  float dc_r_ = 0.0f;
  // Largest bell loss gain the loop carries: the reciprocal of the peak of the bell lowpass
  // times the DC blocker, whose passband rises to 2/(1+r) at Nyquist.
  float loss_cap_ = 1.0f;

  // Bell radiation highpass (gated on rad_alpha_ > 0) and its fundamental makeup.
  float f0_ = 0.0f;
  float rad_alpha_ = 0.0f;
  float rad_state_ = 0.0f;
  float rad_scale_ = 1.0f;
  // Pitch ratio rad_scale_ was normalized at.
  float rad_ratio_ = 1.0f;
  // Weak reed swept-flow radiation on a cylindrical Bernoulli reed. The
  // closure velocity is band-limited at the internal sample rate and never
  // enters the bore feedback.
  float reed_sweep_alpha_ = 0.0f;
  float reed_sweep_closure_ = 0.0f;
  float reed_sweep_velocity_ = 0.0f;
  float reed_even_closure_ = 0.0f;
  float reed_even_velocity_ = 0.0f;
  // Pressure-driven spectral tilt on the radiated reed field. The two response
  // terms are cached at f0 and follow the same live pitch ratio as bell makeup.
  float reed_wander_depth_ = 0.0f;
  float reed_tilt_alpha_ = 0.0f;
  float reed_tilt_lp_state_ = 0.0f;
  float reed_tilt_h0_real_ = 0.0f;
  float reed_tilt_h0_mag_sq_ = 0.0f;
  // Coupled bell (bell_cutoff_hz_ > 0): the loop reflection lowpass and the open holes'
  // first-order radiation highpass, both on the corner lp_alpha_ names.
  float bell_cutoff_hz_ = 0.0f;
  rt::BiquadState bell_lp_{};
  rt::BiquadState bell_hp_{};

  // Reed table (memoryless valve): coeff = clamp(offset + slope*dp, -1, 1).
  // offset = the reed rest opening, slope < 0 = the reed stiffness.
  float reed_offset_ = 0.7f;
  float reed_slope_ = -0.3f;

  // Bernoulli valve (gated): 0 closing pressure keeps the table above. The
  // breath gate scales zeta_ into the junction every sample.
  float closing_pressure_ = 0.0f;
  float pressure_scale_ = 1.0f;
  float zeta_ = 0.0f;
  PassiveCoupling valve_;
  // Tonguing (dynamic valve, or a tongue step on either valve): the reed is pinned shut
  // until the mouth pressure reaches tongue_release_. Held false otherwise.
  bool tongue_held_ = false;
  float tongue_release_ = 0.0f;
  // Tongue step: the ratio, the step's size at release, the samples of its traversal
  // still to inject (a linear fall to zero) and the reciprocal of that traversal.
  float tongue_step_ = 0.0f;
  float tongue_step_amp_ = 0.0f;
  int tongue_step_left_ = 0;
  int tongue_step_span_ = 1;
  float tongue_step_inv_span_ = 1.0f;

  // Breath contour: a one-pole ramp of the mouth pressure toward the target
  // level (1 while blowing, 0 once tongued off). breath_target_ is the steady
  // mouth pressure (live-smoothed toward breath_ctrl_target_).
  float breath_target_ = 0.6f;
  OnsetContour breath_{};
  bool killed_ = true;

  // Live-control smoothing: the render ramps breath_target_ / lp_alpha_ /
  // loss_gain_ toward these CC targets so a moving controller never zippers.
  // Initialised equal to the note-on values, so an untouched note renders
  // exactly as Phase 1.
  float ctrl_coeff_ = 1.0f;
  float breath_ctrl_target_ = 0.6f;
  float lp_alpha_target_ = 1.0f;
  float loss_gain_target_ = 0.95f;
  // The normalized bases behind those two targets, and the matrix offsets on
  // them; the targets are always the composed pair. force01_base/bright01_base
  // start at reed's own 0.6/0.5 (ExcitationBases's in-class defaults are
  // placeholders shared with other engines, not this one's).
  ExcitationBases excite_{0.6f, 0.5f, 0.0f, 0.0f};

  // Breath turbulence (deterministic mouth-pressure noise; 0 = steady breath).
  float breath_noise_ = 0.0f;

  // Onset chiff (one-pole decaying noise burst, the reed's "speak").
  float chiff_level_ = 0.0f;
  float chiff_coeff_ = 0.0f;

  // Output trim bringing the raw bore pressure up to a musical voice level,
  // calibrated so a forte note peaks near the other engines' output range.
  float output_scale_ = 1.0f;

  VoiceRandomSequence noise_;
  uint64_t drive_index_ = 0;
  uint64_t release_drive_index_ = 0;

  // --- off-by-default advanced physics (Phase 4; skipped entirely when off, so
  // the render path is bit-identical to the memoryless model). ---

  // Dynamic (mass-spring) reed: a damped resonator driven by the pressure
  // difference, whose displacement biases the reed table. Returns the bias.
  float reed_resonator(float dp) noexcept;

  // 4a: dynamic reed. reed_dyn_ gates it; the resonator is a biquad bandpass
  // (b0, a1, a2) tuned to the reed's natural frequency, its output scaled by
  // reed_couple_ into the table's operating point.
  bool reed_dyn_ = false;
  float reed_b0_ = 0.0f;
  float reed_a1_ = 0.0f;
  float reed_a2_ = 0.0f;
  float reed_z1_ = 0.0f;
  float reed_z2_ = 0.0f;
  float reed_couple_ = 0.0f;
  // The resonator answers the drop in the sample the table reads it: a lead of one voiced-rate
  // sample over the table. At a higher rate the table reads the drop this many samples late
  // to keep that lead in seconds, and the bore delay is shortened by the same count.
  static constexpr int kTableLagMax = 8;  // one voiced-rate sample at up to 432 kHz
  int table_lag_ = 0;
  int table_lag_pos_ = 0;
  std::array<float, kTableLagMax> dp_lag_{};

  // 4b: register vent. reg_vent_ == 0 -> skipped (bit-identical). A one-pole
  // low-band follower whose output is subtracted from the loop reflection,
  // damping the fundamental so the dominant mode rises toward the register break.
  float reg_vent_ = 0.0f;
  float reg_lp_alpha_ = 0.0f;
  float reg_lp_state_ = 0.0f;

  // 4c: growl. growl_depth_ == 0 -> skipped (bit-identical). A deterministic
  // sub-audio LFO amplitude-modulating the mouth pressure.
  float growl_depth_ = 0.0f;
  float growl_phase_ = 0.0f;
  float growl_inc_ = 0.0f;

  // 4d: growth cone (conical bores only). throat_gain_ == 0 -> skipped
  // (bit-identical). A leaky one-pole THROAT integrator (the truncated cone's
  // apex 1/r low-frequency growth, bounded by a pole < 1) whose low-band output
  // is fed back into the bore injection so the fundamental / low partials bloom.
  float throat_gain_ = 0.0f;
  float throat_pole_ = 0.0f;
  float throat_state_ = 0.0f;

  // 4e: tonehole junction. hole_area_ == 0 -> skipped (bit-identical). The
  // hole's area over the bore's, and the ratio-1 reed<->hole round trip in
  // samples, which render() divides by the live pitch ratio.
  float hole_area_ = 0.0f;
  float hole_delay_ = 0.0f;
  // Scatters the wave arriving from the bell (@p from_bell) against the one in
  // the line @p age samples after the reed launched it; returns the wave that
  // reaches the reed and leaves the transmitted one in the line.
  float scatter_tonehole(float from_bell, float age) noexcept;
};

}  // namespace sonare::midi::synth
