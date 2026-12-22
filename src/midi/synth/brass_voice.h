#pragma once

/// @file brass_voice.h
/// @brief Brass lip-reed core for the NativeSynth voice — trumpet, trombone,
///        tuba, french horn. A Smith/Cook single-delay-line waveguide where the
///        valve is a damped two-pole lip resonator tuned to the note rather than
///        the reed's memoryless table, so the harmonic drive survives into the
///        bore (Fletcher 1979; McIntyre, Schumacher & Woodhouse 1983).
///
/// Two decisions the declarations do not show. The lip coupling sign is
/// NEGATIVE: the lip is outward-striking, so the note speaks just above the lip
/// resonance, and that sign is what locks the buzz to the fundamental instead of
/// a mistuned inter-harmonic mode. The bore is a positive-feedback comb of the
/// full period in both bore shapes — @c conical only darkens the reflection,
/// since the lip valve excites every harmonic regardless.
///
/// The delay buffer is not owned here — the host attaches one bore span per
/// voice slot before start(). Unconditionally stable, by a different bound on
/// each of the two lip valves: the symmetric one clamps its reflection
/// coefficient to [-1,1], and the one-sided valve @c lip_aperture selects clamps
/// its opening to [0,1] — which it needs, because its flow grows faster than
/// linearly with drive and nothing downstream of it is a limiter. The bell loss
/// gain is < 1 on both.
///
/// The bell is two filters on one corner: it reflects the long wavelengths back
/// down the bore and radiates the short ones, and only the second is what a
/// listener hears. @c bell_cutoff_hz names that corner in hertz and both halves
/// derive from it, so they cannot be set apart; @c brightness offsets it by
/// octaves. Emitting the bore pressure instead makes the centroid track the
/// note, where a reference brass holds a formant the note moves under. Formant
/// colour on top of that is the shared BodyResonator.
///
/// RT contract: attach()/start()/render() are allocation-free. Determinism:
/// breath turbulence and onset chiff come from the counter-based
/// (voice_index, note, age) stream, so identical events render bit-identically.

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "midi/control_value.h"
#include "midi/synth/excitation_axes.h"
#include "midi/synth/string_loop.h"
#include "midi/synth/voice_random.h"
#include "midi/synth/wind_bore.h"
#include "midi/synth/wind_breath.h"
#include "rt/adaa.h"
#include "rt/biquad_design.h"
#include "rt/nonlinearities.h"
#include "util/constants.h"
#include "util/numeric_validation.h"

namespace sonare::midi::synth {

/// Lowest fundamental the bore delay line is sized for; covers the tuba /
/// contrabass-brass low range with pitch-bend headroom (a brass never sounds
/// below this, but the margin keeps a bent-down low note inside the buffer).
inline constexpr float kBrassMinFundamentalHz = 20.0f;

/// Per-bore buffer capacity (samples) for @p sample_rate: a full period at the
/// lowest fundamental (the brass bore is a full-period positive-feedback comb;
/// sizing for the whole period leaves bend-down headroom).
inline int brass_buffer_capacity(double sample_rate) noexcept {
  const double sr = sample_rate > 0.0 ? sample_rate : ::sonare::constants::kDefaultDawSampleRate;
  return ::sonare::numeric::saturating_int_count(std::trunc(sr / kBrassMinFundamentalHz) + 8.0);
}

/// Whole-voice slab capacity (samples) the host must allocate: one bore span.
inline int brass_slab_capacity(double sample_rate) noexcept {
  return brass_buffer_capacity(sample_rate);
}

/// Brass (lip-reed) section of a NativeSynthPatch (used when mode == kBrass).
struct BrassPatchParams {
  /// Steady mouth pressure in [0,1]: how hard the player blows, i.e. the dynamic
  /// level. It sets the breath that drives the lip valve; the lips only buzz
  /// above a threshold, so very low values approach silence.
  float breath_pressure = 0.7f;
  /// Note velocity -> breath pressure in [0,1]: how much the struck velocity
  /// opens the breath (0 = velocity-independent dynamics, 1 = velocity is the
  /// dynamic).
  float vel_to_breath = 0.6f;
  /// Lip tension in [0,1]: fine-tunes the lip resonance around the note (the
  /// embouchure "centre" of the note). Tighter = the lip resonance sits a touch
  /// above the bore, the outward-striking oscillation point that gives the brass
  /// "edge"; looser = a touch below, a broader, more slotted centre.
  float lip_tension = 0.5f;
  /// Lip damping in [0,1] (the lip resonator's pole radius): low = a tight,
  /// sharp, buzzing lip (a bright, edgy tone); high = a soft, loose, rounded lip
  /// (a broad, mellow tone).
  float lip_damping = 0.5f;
  /// Conical bore: false = a cylindrical-bodied brass (trumpet / trombone),
  /// brighter and more brilliant; true = a conical-bodied brass (french horn /
  /// tuba / cornet / flugelhorn), darker and rounder. Both radiate the full
  /// harmonic series (the lip valve excites all harmonics); the flag colours the
  /// bell reflection.
  bool conical = false;
  /// Bell reflection-filter openness in [0,1]: how brightly the bore reflects at
  /// the bell (1 = bright/brilliant, 0 = dark/covered). The loop lowpass.
  float brightness = 0.5f;
  /// Bore damping in [0,1]: the bell loop loss. Low = a purer, more sustained,
  /// sharply pitched tone; high = a more damped, quicker-speaking tone. The
  /// breath replenishes the loss either way (the note is sustained).
  float damping = 0.4f;
  /// Breath rise on note-on (ms): the lips take a few periods to lock into
  /// oscillation, so the mouth pressure ramps in rather than stepping.
  float attack_ms = 25.0f;
  /// Breath fall on note-off (ms): the player tongues off and the bore rings
  /// down.
  float release_ms = 90.0f;
  /// Breath turbulence in [0,1]: a subtle deterministic noise on the mouth
  /// pressure (the air rushing past the lips), 0 = a perfectly steady breath.
  /// Kept small; the noise is the seeded per-voice stream so bounces stay
  /// bit-identical.
  float breath_noise = 0.1f;
  /// Onset speech transient (chiff) in [0,1]: the brief bright noise as the lips
  /// start to buzz (the tonguing attack, the "pfft"), so the note articulates
  /// rather than swelling in.
  float chiff = 0.35f;
  /// Chiff decay time constant (ms).
  float chiff_ms = 10.0f;

  // --- off-by-default advanced physics (Phase 4; C-ABI non-exposed, gated) ---
  /// Lip aperture at rest in [0,1]: how far the lips stand open with no signal,
  /// as a fraction of fully open — the same unit as @c reed.reed_opening. Above
  /// 0 the lip stops being a symmetric clamp on a reflection coefficient and
  /// becomes a one-sided valve: the aperture follows the lip resonator, the flow
  /// follows the square root of the mouth-to-bore pressure difference, and a
  /// closed lip passes nothing at all. A swinging-door valve is asymmetric by
  /// definition, so a symmetric clamp cannot express the one thing that makes it
  /// one, and the bore stays close to a sinusoid for want of it. 0 = off -> the
  /// symmetric path is taken and the render is bit-identical.
  float lip_aperture = 0.0f;

  /// Bell radiation cutoff (Hz): the flare's cutoff frequency, a property of the
  /// bell's geometry and so the same for every note. A bell reflects the long
  /// wavelengths back down the bore and radiates the short ones, which makes the
  /// radiated field the complement of the loop reflection — a one-pole highpass
  /// at this frequency, normalised so the fundamental keeps the level it had.
  /// Without it the core emits the bore pressure, whose fundamental stands 10 dB
  /// over the partials a reference brass puts its formant on, and no knob in the
  /// engine reaches that: a real brass has a fixed formant the note moves under,
  /// while the bore pressure's centroid simply tracks f0. Roughly the flare
  /// cutoff of the instrument (a horn's is the lowest, a trumpet's the highest).
  /// 0 = off -> the core emits the bore pressure and the render is
  /// bit-identical.
  float bell_radiation_hz = 0.0f;

  /// Bell corner frequency (Hz) for the coupled bell: above 0 the loop
  /// reflection lowpass and the radiation highpass are both derived from this
  /// one corner and tied by |R|² + |T|² = 1, so what the bell keeps and what it
  /// radiates can no longer be set apart from each other — independence is the
  /// defect, and the exact coupling is the lesser question. @c brightness and
  /// CC74 still move it, as an octave mapping rather than a pole offset, and a
  /// conical bore sits lower. Naming the corner in Hz is also what keeps it from
  /// changing meaning with the sample rate, which a pole radius in samples does.
  /// 0 = off -> the two filters stay independent and the render is
  /// bit-identical.
  float bell_cutoff_hz = 0.0f;

  /// Cuivré / brassiness in [0,1]: the bright, blaring "brassy" edge of a loud
  /// brass. Physically it is the cumulative NONLINEAR wave steepening as a
  /// high-amplitude wave travels the bore — the compression phase outruns the
  /// rarefaction, the wavefront sharpens toward a shock, and the spectrum blooms
  /// with upper harmonics (Hirschberg 1996, Menguy-Gilbert 2000). The linear
  /// Phase-1 waveguide is deliberately dark; this adds the amplitude-DEPENDENT
  /// harmonic bloom so the tone opens up only as it is played louder (pp stays
  /// round, ff blares), realised as a bounded radiation-side waveshaper (the
  /// practical bounded form of the shock, the same output-side strategy the reed's
  /// growth cone uses to stay stable). The shaper is antialiased with first-order
  /// antiderivative antialiasing (ADAA), so the bloomed upper harmonics do not
  /// fold back as aliasing in the high register. The steepening depth follows the
  /// played dynamic when @c cuivre_dynamics is on. 0 = off -> render is
  /// bit-identical (the shaper is skipped).
  float brassiness = 0.0f;

  /// Cuivré dynamics in [0,1]: how strongly the played dynamic (note-on velocity,
  /// baked into the breath level, plus the live CC2 breath) scales the effective
  /// @c brassiness, so the shock blooms with loudness — pp stays round, ff blares
  /// (the amplitude-dependent brightening a real brass has, over and above the
  /// amp VCA). The signal's own level cannot drive this (the self-limiting loop
  /// does not track dynamics), so the played breath is the source. 0 = off ->
  /// @c brassiness is static and the render is bit-identical.
  float cuivre_dynamics = 0.0f;

  /// Amplitude-dependent propagation in [0,1]: a loud wave travels the bore
  /// faster where it is compressed than where it is rarefied, so above 0 the
  /// delay the bore reads is scaled by one plus this fraction of the normalised
  /// bore pressure, and the wavefront steepens as it travels. That is the
  /// mechanism @c brassiness approximates with a static shaper on the way out;
  /// carrying it in the propagation instead is what lets the brightness follow
  /// the played dynamic and a crescendo inside one note. The delay is scaled by
  /// a fixed fraction of the period, so the phase index it produces is the same
  /// at every note — this is a dynamics mechanism, not a register one.
  /// 0 = off -> the delay is constant and the render is bit-identical.
  float bore_nonlinearity = 0.0f;

  /// Mute in [0,1]: a straight mute in the bell radiates through two paths —
  /// the mute cavity leaks the fundamentals below its Helmholtz resonance, the
  /// annular gap round it passes the top as a high-pass — and their antiphase
  /// sum is the hollow 1–2 kHz dip of the muted colour. The value mixes the
  /// muted radiation against the open bell; 1 is the mute fully seated.
  /// 0 = off -> render is bit-identical (the mute path is skipped).
  float mute = 0.0f;

  /// Mute level normalisation in [0,1]: how much of the mute pair's loss at the
  /// fundamental is given back, as an exponent on that loss. The cavity leak is
  /// unity at DC and every playable fundamental sits on its skirt, so a seated
  /// mute costs 15 to 24 dB, more the higher the note; 1 restores the
  /// fundamental exactly and a fraction keeps part of that register tilt.
  /// 0 = off -> render is bit-identical (the scale is never applied).
  float mute_norm = 0.0f;

  /// Half-valve in [0,1]: pressing a valve half-way (or a slide between
  /// positions) leaves the air path partly obstructed, so the bore is lossy and
  /// stuffy and the pitch is unstable — the "half-valve" effect. Modelled as a
  /// gated extra in-loop loss plus a small detune. 0 = off -> render is
  /// bit-identical (the half-valve is skipped).
  float half_valve = 0.0f;

  /// Dynamic (2-DOF) lip in [0,1]: the single lip resonator is a swinging-door
  /// (outward) valve only; a real lip also vibrates TRANSVERSELY (a second mode),
  /// and the two couple (Adachi-Sato 1996). This adds a second, higher lip mode
  /// whose displacement biases the reflection coefficient, giving a livelier
  /// attack and a fuller buzz. 0 = off -> render is bit-identical (the second
  /// mode is skipped).
  float dynamic_lip = 0.0f;

  /// Tongued-onset breath overshoot (dB of mouth pressure) at velocity 127: how
  /// far the mouth pressure stands above its held level as the tongue releases
  /// it, before it settles. The radiated overshoot is the loop's response to
  /// this, not a copy of it. Applies only while no input streams the breath.
  /// 0 = off -> bit-identical.
  float onset_breath_overshoot_db = 0.0f;
  /// Time the breath overshoot takes to settle back onto the held level (ms, ~95%).
  float onset_breath_settle_ms = 40.0f;
  /// Change of the breath overshoot per doubling of velocity (dB), read down from
  /// velocity 127: positive gives a soft note less of it.
  float onset_breath_overshoot_vel_db = 0.0f;

  /// Exponent of the SoundFont velocity-to-amplitude curve on this voice (0 =
  /// off). The loop's own breath response leaves every brass reference's range
  /// short (trumpet by 18 dB from velocity 32 to 127 with the curve off), and the
  /// references ask for 0.98 to 2.01, so each patch carries its own.
  float velocity_exponent = 0.93f;
};

/// Per-voice brass state, embedded in NativeSynthVoice. The voice's amplitude
/// envelope / filter / mod matrix and the shared BodyResonator wrap around this
/// core. With either bell corner enabled, render() includes bell radiation.
class BrassVoiceCore {
 public:
  /// CONTROL-thread wiring (or audio-thread pointer assignment before start()):
  /// hands the core its bore delay span (@p capacity samples). The slab outlives
  /// the voice.
  void attach(float* bore, int capacity) noexcept {
    bore_.buffer = bore;
    bore_.capacity = capacity;
  }

  /// Configures the bore / lip for @p note / @p velocity and zeroes / seeds the
  /// used span. @p seed drives the deterministic breath noise and onset chiff.
  void start(const BrassPatchParams& params, double sample_rate, uint8_t note, Velocity16 velocity,
             uint64_t seed) noexcept;
  /// Renders one sample; @p pitch_ratio is the common per-sample pitch factor
  /// (bend / vibrato / drift), 1 = on pitch.
  float render(float pitch_ratio) noexcept;
  /// Legato continuation: move the lip resonance to the pitch the bore is now
  /// sounding. @p pitch_ratio is the same per-sample factor render() takes, at
  /// the point the new note is settled on.
  void retune(float pitch_ratio) noexcept;
  /// Note-off: tongue off (ramp the breath to zero); the bore rings down.
  void release() noexcept;
  /// Immediate silence.
  void kill() noexcept;
  /// The factor the loop runs at per host sample, settled at start(); 1 when the bore is not short.
  int oversample() const noexcept { return decimator_.factor(); }

  // --- live continuous control (brass is a continuous-control instrument; the
  // host drives these from MIDI CCs while the note sounds). Each sets a smoothing
  // TARGET the render ramps toward (no zipper); call snap_excitation() to jump
  // to the targets without a glide. Loudness/dynamics are NOT driven here — they
  // come from the voice's velocity / expression VCA, because pushing the breath
  // toward the buzzing threshold would silence the lips. ---

  /// Base axis positions in [0,1] from the patch or a CC. @p present names the
  /// fields the caller filled (ExcitationAxisMask); an axis it does not name
  /// keeps the value the note started with. Force is mouth pressure (CC2),
  /// bounded to the lip's stable buzzing band so more breath colours the tone
  /// toward the buzzing edge without ever crossing into the slammed-shut silent
  /// regime; brightness (CC74) opens the bell reflection filter.
  void set_excitation_base(const ExcitationAxes& base, uint32_t present) noexcept;
  void restore_excitation_base() noexcept;
  /// Drops the onset overshoot: the breath is driven by an input, or velocity
  /// means nothing, so the synthesized tonguing would play over the player.
  void hold_onset() noexcept { breath_.hold_overshoot(); }
  /// Mod-matrix offsets on the same axes, in the same normalized units. Held
  /// apart from the base so the two compose rather than overwrite, and applied
  /// through the same smoothing ramp: this is a control-rate destination, not an
  /// audio-rate path into the bore.
  void set_excitation_mod(const ExcitationAxes& offsets) noexcept;
  /// Jump the smoothed controls to their targets (seed a fresh note at the
  /// host's current CC positions without an audible glide).
  void snap_excitation() noexcept;

  /// The two one-pole coefficients the bell is running on right now: the loop
  /// reflection's and the radiation's. Both are what render() last used rather
  /// than a recomputation, so a reader cannot agree with the mapping by sharing
  /// it. A corner in hertz is -ln(1 - alpha) * sr / (2*pi); the conversion is
  /// deliberately left to the caller, for the same reason.
  struct BellCoefficients {
    float reflect_alpha;
    float radiate_alpha;
  };
  BellCoefficients bell_coefficients() const noexcept { return {lp_alpha_, rad_alpha_}; }

  /// The mute's two radiation paths as start() last built them for the running
  /// rate: the cavity lowpass, the gap highpass and the gap's linear gain.
  struct MuteCoefficients {
    rt::BiquadCoeffs cavity;
    rt::BiquadCoeffs gap;
    float gap_gain;
  };
  MuteCoefficients mute_coefficients() const noexcept {
    return {mute_cavity_.c, mute_gap_.c, mute_gap_gain_};
  }
  /// The fundamental makeup gain for the current radiation pole.
  float radiation_scale() const noexcept { return rad_scale_; }
  /// Level the mute normalisation adds at the fundamental sounding at
  /// @p pitch_ratio, against the same voice without it; 1 when it is off. What
  /// the host refers a level-dependent stage after the core back by.
  float mute_level_gain(float pitch_ratio) const noexcept;

 private:
  // Builds the whole voice for a loop running at @p sr (the host rate times the oversampling
  // factor) and returns the bore's budget at that rate.
  LoopBudget configure(const BrassPatchParams& params, double sr, uint8_t note, Velocity16 velocity,
                       uint64_t seed) noexcept;
  // One sample of the loop at the internal rate.
  float render_internal(float pitch_ratio) noexcept;
  // Brings the oversampled loop back to the host rate; the identity at factor 1.
  LoopDecimator decimator_;
  // Recomposes the two smoothing targets from their bases and the offsets.
  void refresh_excitation_targets() noexcept;
  // Recomputes the fundamental makeup for the current radiation pole.
  void refresh_radiation_scale(float rad_alpha) noexcept;
  // The mute normalisation's gain on the muted path at pitch factor @p ratio.
  float mute_scale_at(float ratio) const noexcept;
  // Re-solves bore_.comp and loss_cap_ from the pole lp_alpha_ now holds.
  void retune_loop_comp() noexcept;

  // Bore delay line (host-owned): the travelling-wave air column. period is
  // the loop period (samples); comp the delay not carried in the line
  // (feedback register + loop-filter phase). Brass uses the full period (a
  // positive-feedback comb, full harmonics). prefill_span is how much of the
  // line the onset seeds — the note's own loop period plus the margin the
  // seed needs, which is shorter than the line itself. out is the last
  // delay-line output (the pressure returning to the lips next sample).
  WindBore bore_{nullptr, 0, 0, 0, 0.0f, 1.0f, 0.0f};
  // Feedback sign: +1 (full harmonics), the brass bore reinforced by the bell /
  // mouthpiece correction. Kept as a field for symmetry with the reed core.
  float sign_ = 1.0f;

  // Bell reflection: one-pole loop lowpass y += alpha*(x - y), a loss gain, and
  // the sign (folded in render).
  float lp_alpha_ = 1.0f;
  // What retune_loop_comp() needs besides the pole: the fundamental in radians
  // per sample, the DC blocker's phase lead, and the lp_alpha_ bore_.comp was
  // last solved for.
  float comp_omega_ = 0.0f;
  float comp_lead_ = 0.0f;
  float comp_alpha_ = -1.0f;
  float lp_state_ = 0.0f;
  // The coupled bell (bell_cutoff_hz_ > 0) as a second-order Butterworth pair on
  // one corner: the reflection lowpass in the loop and its power complement on
  // the way out, for the shaped wave and the unshaped one it is held to.
  rt::BiquadState bell_lp_{};
  rt::BiquadState bell_hp_{};
  rt::BiquadState bell_hp_dry_{};
  float loss_gain_ = 0.95f;
  // Largest bell loss gain the loop carries: the reciprocal of the peak of the bell lowpass
  // times the DC blocker, whose passband rises to 2/(1+r) at Nyquist.
  float loss_cap_ = 1.0f;
  // Bell radiation: the complement of the reflection, a one-pole highpass on the
  // way out. Its own state, so the loop is untouched.
  float rad_alpha_ = 0.0f;
  float rad_state_ = 0.0f;
  float rad_scale_ = 1.0f;
  // Pitch ratio rad_scale_ was normalized at.
  float rad_ratio_ = 1.0f;
  // Retained from start() so live brightness updates apply the same conical
  // darkening bias as the note-on seed (a conical bore reflects darker).
  bool conical_ = false;
  // One-flare bell corner in Hz. 0 -> the two filters keep their own unrelated
  // corners (bit-identical); above 0 both are derived from this one.
  float bell_cutoff_hz_ = 0.0f;
  // In-loop DC blocker (the positive-feedback comb has a DC mode that does not
  // radiate, and the breath DC drives the lips, so the loop must shed the offset).
  float dc_x1_ = 0.0f;
  float dc_y1_ = 0.0f;
  float dc_r_ = 0.0f;

  // Lip valve (resonant): a two-pole lip resonator (mass-spring) tuned to the
  // note, driven by the pressure difference dp = mouth - bore. Its displacement,
  // biased by the rest opening and clamped to [0,1], is the lip opening. The
  // resonator is a BANDPASS (a (1 - z^-2) zero pair at DC / Nyquist over the
  // two-pole resonance) so the steady breath DC never drives it — an all-pole
  // resonator tuned to a low fundamental would have a huge DC gain and integrate
  // the breath into a runaway, so the DC zero is essential here (unlike the reed
  // resonator, which sits at a high, DC-safe reed frequency).
  /// Lip resonance as note-on left it: the note's own f0, the constant Q, and
  /// the tension nudge. Retained so a legato continuation can re-tune the
  /// resonator to the new note -- the bore follows a pitch change by itself,
  /// the lip does not.
  float bore_f0_ = 0.0f;
  float lip_srf_ = 0.0f;
  float lip_q_ = 0.0f;
  float lip_tune_ = 1.0f;
  /// The pitch factor the lip is currently tuned for. render() re-tunes once
  /// this and its own factor have drifted apart, so a bend moves the lip as
  /// well as the bore; 1 means note-on left it on the note's own f0.
  float lip_ratio_ = 1.0f;
  float lip_b0_ = 0.0f;
  float lip_a1_ = 0.0f;
  float lip_a2_ = 0.0f;
  float lip_x1_ = 0.0f;
  float lip_x2_ = 0.0f;
  float lip_z1_ = 0.0f;
  float lip_z2_ = 0.0f;
  // Rest reflection coefficient (the lip termination at equilibrium) and how
  // strongly the resonator's displacement modulates it (the loop gain).
  float lip_offset_ = -0.1f;
  float lip_couple_ = 4.5f;
  // Mouth-pressure scale (mouthpiece coefficient).
  float mouth_scale_ = 1.0f;

  // Breath contour: a one-pole ramp of the mouth pressure toward the target
  // level (1 while blowing, 0 once tongued off). breath_target_ is the steady
  // mouth pressure (live-smoothed toward breath_ctrl_target_).
  float breath_target_ = 0.7f;
  OnsetContour breath_{};
  bool killed_ = true;

  // Live-control smoothing: the render ramps breath_target_ / lp_alpha_ toward
  // these CC targets so a moving controller never zippers. Initialised equal to
  // the note-on values, so an untouched note renders exactly as Phase 1.
  float ctrl_coeff_ = 1.0f;
  float breath_ctrl_target_ = 0.7f;
  float lp_alpha_target_ = 1.0f;
  // The normalized bases behind those two targets, and the matrix offsets on
  // them; the targets are always the composed pair. force01_base/bright01_base
  // start at brass's own 0.7/0.5 (ExcitationBases's in-class defaults are
  // placeholders shared with other engines, not this one's).
  ExcitationBases excite_{0.7f, 0.5f, 0.0f, 0.0f};

  // Breath turbulence (deterministic mouth-pressure noise; 0 = steady breath).
  float breath_noise_ = 0.0f;

  // Onset chiff (one-pole decaying noise burst, the tonguing "speak").
  float chiff_level_ = 0.0f;
  float chiff_coeff_ = 0.0f;

  // Output trim bringing the raw bore pressure up to a musical voice level,
  // calibrated so a forte note peaks near the other engines' output range.
  float output_scale_ = 1.0f;

  VoiceRandomSequence noise_;
  uint64_t drive_index_ = 0;

  // --- off-by-default advanced physics (Phase 4; skipped entirely when off, so
  // the render path is bit-identical to the linear model). ---

  // 4a: cuivré. brassiness_ == 0 -> skipped (bit-identical). A radiation-side
  // level-preserving waveshaper: the bore output is normalised by its running
  // peak, pushed through a bounded asymmetric tanh (the shock front), and
  // rescaled — so the envelope is kept while the upper harmonics bloom.
  float brassiness_ = 0.0f;
  // The bore output's running peak the shaper normalises by, and its per-sample release.
  float cuivre_env_ = 0.0f;
  // The loudest cuivre_env_ has been this note, the reference the shock's knee is read against.
  float cuivre_peak_ = 0.0f;
  // The reflected wave's running amplitude the bore speed law reads its pressure against.
  float bore_env_ = 0.0f;
  float cuivre_env_decay_ = 0.0f;
  // Power before and after the shaper, tracked over the same span, so its output
  // carries the power its input did.
  float cuivre_pow_coeff_ = 0.0f;
  float cuivre_pow_in_ = 0.0f;
  float cuivre_pow_out_ = 0.0f;
  // The bell radiation's state for the unshaped wave.
  float cuivre_rad_state_ = 0.0f;
  // Per-note shock drive: the nominal drive scaled by the low-register frequency
  // compensation, so the shaper saturates in the low range as it does up top.
  float cuivre_drive_ = 0.0f;
  // Reciprocal of tanh(cuivre_drive_): the level-preserving rescale that keeps the
  // shaped signal's peak (precomputed for the static, dynamics-off path).
  float cuivre_inv_tanh_ = 1.0f;
  // Low-register drive compensation squared, retained so the effective drive can
  // be recomputed per sample when the dynamics gate scales the brassiness.
  float cuivre_fc_sq_ = 1.0f;
  // Cuivré dynamics gate: 0 -> the drive/mix are static (bit-identical); > 0 ->
  // the played dynamic scales the effective brassiness so the shock blooms with
  // loudness. The dynamic source is the note-on velocity (the amp VCA carries the
  // loudness, so the self-limiting mouth pressure cannot; velocity is the played
  // dynamic), with a live CC2 breath swell above the seated level adding on top.
  float cuivre_dynamics_ = 0.0f;
  float dyn_vel01_ = 0.0f;
  float dyn_seat_ = 0.0f;
  // First-order ADAA on the tanh shock front: antialiases the bloomed upper
  // harmonics so they do not fold back in the high register.
  rt::Adaa1<rt::TanhNonlinearity> cuivre_adaa_{};

  // 4b: mute. mute_ == 0 -> skipped (bit-identical). The cavity leak lowpass
  // and the gap highpass the bell output radiates through, summed in antiphase.
  float mute_ = 0.0f;
  rt::BiquadState mute_cavity_{};
  rt::BiquadState mute_gap_{};
  float mute_gap_gain_ = 0.0f;
  // mute_norm_ == 0 -> the scale is never applied (bit-identical).
  float mute_norm_ = 0.0f;
  float mute_scale_ = 1.0f;
  float mute_ratio_ = 1.0f;

  // 4c: half-valve. half_valve_ == 0 -> skipped (bit-identical). Extra in-loop
  // loss (a stuffier, more damped bore) plus a small detune of the loop delay.
  float half_valve_ = 0.0f;
  float half_valve_loss_ = 1.0f;

  // 4d: dynamic (2-DOF) lip. dyn_lip_ == 0 -> skipped (bit-identical). A second,
  // higher lip resonance (a bandpass) whose displacement adds to the reflection
  // coefficient, coupling a transverse mode into the swinging-door valve.
  float dyn_lip_ = 0.0f;
  float lip2_b0_ = 0.0f;
  float lip2_a1_ = 0.0f;
  float lip2_a2_ = 0.0f;
  float lip2_x1_ = 0.0f;
  float lip2_x2_ = 0.0f;
  float lip2_z1_ = 0.0f;
  float lip2_z2_ = 0.0f;
  float lip2_couple_ = 0.0f;

  // 4e: lip aperture. lip_aperture_ == 0 -> the symmetric reflection-coefficient
  // valve is taken instead (bit-identical). Above 0 the lip is a one-sided valve
  // whose opening clamps to [0,1] and whose flow follows Bernoulli.
  float lip_aperture_ = 0.0f;

  // 4f: amplitude-dependent propagation speed. 0 -> the bore delay is read at
  // the pitch ratio alone (bit-identical). Above 0 a pressure peak travels
  // faster than a trough, so the delay shortens where the bore pressure is
  // high. The loop holds one pressure at every velocity (the amp VCA carries
  // the dynamic), so the modulator is that pressure times the played dynamic.
  float bore_nonlinearity_ = 0.0f;

  // CC2 swell above the note-on seat, in breath-band units.
  float breath_swell() const noexcept;
  // Velocity plus the swell, clamped to [0,1]: the played dynamic as a fraction
  // of fortissimo, which is where kBoreSpeedSpan is calibrated.
  float played_dynamic() const noexcept;

  // Lip resonator step: a two-pole (mass-spring) resonator driven by the pressure
  // difference; returns the lip displacement.
  void tune_lip(float f0) noexcept;
  float lip_resonator(float dp) noexcept;
  // Second lip mode (4d): the transverse resonance, same bandpass form.
  float lip_resonator2(float dp) noexcept;
  // Bell-loop pole for a brightness in [0,1], including the conical darkening
  // bias, shared by the note-on seed and live CC74 updates.
  float bell_alpha_for_brightness(float bright01) const noexcept;
};

}  // namespace sonare::midi::synth
