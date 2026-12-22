#include "midi/synth/piano_resonance.h"

#include <algorithm>
#include <cmath>
#include <type_traits>

#include "midi/synth/piano_voice.h"
#include "midi/synth/piano_voice_calibration.h"
#include "midi/synth/pitch.h"
#include "midi/synth/string_loop.h"
#include "util/constants.h"
#include "util/dsp_primitives.h"
#include "util/tunable.h"

namespace sonare::midi::synth {

using sonare::constants::kLn1000D;

namespace {

using sonare::constants::kSemitonesPerOctave;
using sonare::constants::kTwoPi;

/// Gate floor with the dampers down: duplex/aliquot segments and the undamped top octaves keep a
/// faint ring, so pedal-up sustain is not a bare harmonic stack.
SONARE_TUNABLE(kDuplexFloor, 0.3f);

/// Gate floor of the plucked-string halo with the pedal up, held apart from the piano's so either
/// can be fitted alone; the value it carried while the two were one constant.
SONARE_TUNABLE(kHaloFloor, 0.3f);

/// Permanently undamped treble: coupling level, where the dampers stop, and ring t60. Level 0
/// removes the population (identity). Measured t60 is ~5 s (22.7 dB fall between the 0.5-1.5 s and
/// 2.5-3.5 s windows on C8, 23.1 dB on C7). Stays 0: enabled, notes 88+ ring as fixed-pitch chimes.
SONARE_TUNABLE(kSympTopLevel, 0.0f);
SONARE_TUNABLE(kSympTopNoteLo, 88.0f);
SONARE_TUNABLE(kSympTopT60S, 5.0f);
/// How the ring shortens with pitch, in halvings of t60 per octave above the
/// lowest undamped string.
SONARE_TUNABLE(kSympTopT60Oct, 0.5f);

/// Stretched sympathetic strings: ring t60, partial tilt, extra partial decay and coupling.
SONARE_TUNABLE(kSympRingT60S, 0.6f);
SONARE_TUNABLE(kSympPartialTilt, 0.7f);
SONARE_TUNABLE(kSympPartialDamp, 0.5f);
SONARE_TUNABLE(kSympCoupling, 0.06f);
/// A held key leaves its own strings undamped, but the summed bridge drive includes that key's
/// direct sound. Keep this path weaker than the pedal population so its self-response stays small.
SONARE_TUNABLE(kHeldSympCoupling, 0.004f);
/// Share of the pedal-open sympathetic drive retained by a string whose own key is still held.
/// The bridge input already includes that string's direct voice, so full pedal coupling would
/// excite a held note twice. Other lifted strings keep the full pedal coupling.
SONARE_TUNABLE(kHeldPedalShare, 0.3f);
/// Coupling of the lifted register, calibrated on the pedalled staccato take
/// separately from the always-on duplex bed and the pedal-up held notes.
SONARE_TUNABLE(kPedalSympCoupling, 0.11f);
/// The full speaking length with its damper lifted rings longer than the
/// duplex segments. Fit this decay and bass response on a pedalled phrase
/// without lengthening the background resonance of every released note.
SONARE_TUNABLE(kOpenStringT60S, 2.0f);
SONARE_TUNABLE(kOpenStringBassTaperOct, 1.9f);

/// Halvings of duplex coupling per octave below the shared anchor.
SONARE_TUNABLE(kSympBassTaperOct, 1.0f);
SONARE_TUNABLE(kSympTaperAnchorHz, 261.6256f);

/// Soundboard radiating band: the modes are log-spread between these corners.
SONARE_TUNABLE(kFLow, 92.0f);
SONARE_TUNABLE(kFHigh, 5400.0f);

/// Soundboard decay: the lowest mode's t60 in seconds, its fall with frequency, and the ceiling.
/// Spruce's loss factor gives ~1 s at 100 Hz; 0.4 s is the whole-keyboard fit with the frame bank
/// carrying the long tail (2.5 s scored best without it). The steep slope leaves the tail to the
/// frame.
SONARE_TUNABLE(kBoardT60Base, 0.4f);
SONARE_TUNABLE(kBoardT60Slope, 2.0f);
SONARE_TUNABLE(kBoardT60Max, 1.0f);

/// Frame (plate and rim) bank: band, decay and return level (see piano_resonance.h). The bank takes
/// the low-band error from 15.8 dB to ~7. A 9 s decay is what survives once release is scored; 18 s
/// left a released treble note 40x louder than the instrument.
SONARE_TUNABLE(kFrameFLow, 39.68f);
SONARE_TUNABLE(kFrameFHigh, 4500.0f);
SONARE_TUNABLE(kFrameT60S, 9.0f);
SONARE_TUNABLE(kFrameT60Slope, 0.1f);
/// Return level. Zero renders as a build without the bank and ships so, since the late field
/// carries its job. At four the bank answered every note at 40, 195, 945 and 4547 Hz (a bell); the
/// continuum cut the 31 Hz-1 kHz profile error from 24.16 to 7.93 dB rms.
SONARE_TUNABLE(kFrameLevel, 0.0f);
/// Split between the two halves of each frame mode, in cents. Zero keeps eight separate modes;
/// above zero they are four near-degenerate pairs at no audio-thread cost. At 8 cents the whole-
/// keyboard error goes 10.39 -> 9.50, held-out 10.80 -> 9.97; 4 and 14 are within noise, 20 and 35
/// worse.
SONARE_TUNABLE(kFrameSplitCents, 8.0f);

/// Soundboard phase diffusion coefficient (both allpass stages).
SONARE_TUNABLE(kDiffuserG, 0.15f);

/// Air/sizzle noise gain, envelope-followed off the radiated signal; reference renders measure
/// 20-40 dB tone-to-noise.
/// A slow attack limits the noise under short treble notes. The longer release
/// fills the gaps between ringing partials through the end of a held chord.
SONARE_TUNABLE(kAirGain, 0.009f);

/// Air attack/release, in milliseconds: the release must outlast the string, since the grands'
/// 2-8 kHz tonality fills in ~20 dB between a held C4 and its tail (36.4..39.4 vs 11.9..19.6),
/// where this voice became 7.5 dB purer.
SONARE_TUNABLE(kAirAttackMs, 210.0f);
SONARE_TUNABLE(kAirReleaseMs, 1000.0f);

/// Share of the air excitation taken from the air band of the drive; zero is broadband. Broadband,
/// a C8 drives the layer like a C4: a 1500 ms release slowed its decay 7.8 dB/s against the grands
/// (1000 ms: 3.7), whose C8 decay agrees within 0.57 dB/s.
SONARE_TUNABLE(kAirDriveBandMix, 0.0f);

/// Board width: how much of the board's return is radiated differently to the two legs, via
/// allpasses (same magnitude, different phase). Grands' channel correlation runs 0.09-0.92 and side
/// energy 0-12 dB under mid; the side return preserves the mono sum.
SONARE_TUNABLE(kBoardWidth, 1.0f);
SONARE_TUNABLE(kBoardWidthG, 0.32f);
/// First spatial moment of the bridge input, coupling string position into the modal board field.
SONARE_TUNABLE(kBoardPositionCoupling, 0.18f);
/// Share of the position-driven modal field radiated directly between the stereo legs.
SONARE_TUNABLE(kBoardPositionSide, 0.45f);
/// Air band lowpass is two poles: one leaves the octave above 8 kHz 14-31 dB over the instrument,
/// three overshoots to 3-6 dB more tonal, two lands within 2.5 dB on every note (2-8 kHz tonality).
SONARE_TUNABLE(kAirHpHz, 500.0f);
SONARE_TUNABLE(kAirLpHz, 2800.0f);

/// Case and rim network: return level, decay, and where decay starts falling with frequency (see
/// piano_resonance.h). Zero renders as a build without it. Built to 0.28 modes/Hz and 30 dB
/// peak-to-floor (t60 = 2.2*0.28/0.15 s), it takes the 31 Hz-1 kHz profile error from 24.16
/// to 7.93 dB at level 1, which the corpus loss cannot resolve (5.86 Hz bins against 3.58 Hz mode
/// spacing). The level is quoted against the board return: 1.0 of the output over the 0.35
/// soundboard mix. The 17.5 dB shortfall at 31 Hz belongs to kRadiationHpHz, not to this level.
SONARE_TUNABLE(kCaseLevel, 2.857143f);
SONARE_TUNABLE(kCaseT60S, 4.2f);
/// Blow entry time into the board bank, in milliseconds; unity DC gain keeps the blow's area. In
/// one sample the blow is a click (C8's first 50 ms overshot by 11 dB while the second undershot by
/// 7.5); 10 ms reconciles them, 3 ms still moves the peak faster than the energy, 25 ms loses it.
SONARE_TUNABLE(kBoardStrikeSpreadMs, 10.0f);
/// Ratio between the slowest line's decay time and kCaseT60S, which the fastest keeps; above one
/// the lines spread log-uniformly. Identity and unproven, like kCaseDriveDirect: the fit walked it
/// to sixteen (a 67 s line) against a recorded floor that does not decay.
SONARE_TUNABLE(kCaseT60Spread, 1.0f);
/// One-pole corner on each line's feedback. A radiating case loses its high
/// frequencies first, and this is the only place that grading is stated: the
/// frame bank's slope had to be flat because its modes are too far apart to
/// grade anything between them.
SONARE_TUNABLE(kCaseDampHz, 2200.0f);
/// Corner of the two-pole filter on the network's drive, which sets what reaches the loop (see
/// header). 80 rather than 300 Hz: at 300, 250 and 500 Hz carry 7 and 4 dB too much; two poles at
/// 80 keep the in-band level and take 16 dB more out of 250 Hz.
SONARE_TUNABLE(kCaseInHz, 80.0f);
/// Share of the board's own diffused signal in the case drive, against the second-difference
/// residue (a differentiator, 42 dB down at 30 Hz, 36 dB at 60 Hz). Unity moves the C8 low-band
/// deficit 29-32 dB but moves the whole keyboard (C3 overshoots 34 dB, C8 stays 13 short), so it
/// stays identity: the missing register dependence needs a body excited by the blow. The corpus
/// carries ~-64 dBFS of recorded rumble below ~250 Hz and cannot fit this control.
SONARE_TUNABLE(kCaseDriveDirect, 0.0f);
/// Delay lengths in samples at the network's 6 kHz internal rate (a 48 kHz host decimated by
/// kCaseDecim), all prime. Their total, 1676 samples = 0.2793 s, sets the modal density: 0.28 modes
/// per hertz, as measured off three grands' low band.
constexpr uint32_t kCaseDelays6k[8] = {131, 149, 173, 197, 223, 241, 269, 293};
/// Injection signs, one per line: equal signs feed eight coherent copies, a comb audible as
/// flutter; a fixed pattern decorrelates them and keeps a bounce bit-stable.
constexpr float kCaseInSign[8] = {1.0f, -1.0f, 1.0f, 1.0f, -1.0f, -1.0f, 1.0f, -1.0f};
/// Coefficient of the allpass diffuser inside each line, and its lengths. Zero skips the stage
/// outright, since an allpass at zero is a plain delay.
SONARE_TUNABLE(kCaseDiffuseG, 0.0f);
constexpr uint32_t kCaseApDelays6k[8] = {11, 13, 17, 19, 23, 29, 31, 37};

/// |D(e^jw)| of a two-pole resonator's denominator: the bandpass residue's magnitude.
float bandpass_residue_magnitude(float a1, float a2, float w) noexcept {
  const float d_re = 1.0f - a1 * std::cos(w) - a2 * std::cos(2.0f * w);
  const float d_im = a1 * std::sin(w) + a2 * std::sin(2.0f * w);
  return std::sqrt(d_re * d_re + d_im * d_im);
}

struct PianoModeCoefficients {
  float a1 = 0.0f;
  float a2 = 0.0f;
  float gain = 0.0f;
};

/// Shared stretched-string mode design for the duplex bed and chromatic key bank.
PianoModeCoefficients piano_mode_coefficients(float frequency, float partial, float sample_rate,
                                              float ring_t60_s, float partial_tilt,
                                              float partial_damp, float bass_taper_oct) noexcept {
  if (!(frequency > 0.0f) || frequency >= 0.45f * sample_rate) return {};
  const float t60 = std::max(0.02f, ring_t60_s * std::pow(partial, -partial_damp));
  const float w = kTwoPi * frequency / sample_rate;
  const float r = std::exp(-static_cast<float>(kLn1000D) / (sample_rate * t60));
  PianoModeCoefficients c;
  c.a1 = 2.0f * r * std::cos(w);
  c.a2 = -r * r;
  c.gain = resonator_gain_at_rate(r, w, sample_rate) * std::pow(partial, -partial_tilt);
  if (bass_taper_oct != 0.0f) {
    const float octaves_below =
        std::max(0.0f, std::log2(std::max(kSympTaperAnchorHz, 1.0f) / frequency));
    c.gain *= std::exp2(-bass_taper_oct * octaves_below);
  }
  return c;
}

}  // namespace

void PianoResonanceBank::init_gate(float sr) noexcept {
  gate_ = 0.0f;
  // Damper-open envelope: ~10 ms to lift, ~60 ms to fall.
  gate_open_coeff_ = 1.0f - std::exp(-1.0f / (0.010f * sr));
  gate_close_coeff_ = 1.0f - std::exp(-1.0f / (0.060f * sr));
  // Extra ring-out applied while the dampers are falling (~0.15 s t60).
  ringout_ = std::exp(-static_cast<float>(kLn1000D) / (sr * 0.15f));
}

void PianoResonanceBank::prepare(double sample_rate) noexcept {
  const float sr = sample_rate > 0.0
                       ? static_cast<float>(sample_rate)
                       : static_cast<float>(::sonare::constants::kDefaultDawSampleRate);
  for (Mode& m : modes_) m = Mode{};
  for (Mode& m : held_modes_) m = Mode{};
  held_gates_.fill(0.0f);
  held_active_.fill(false);
  active_notes_.fill(0);
  active_note_count_ = 0;
  active_notes_dirty_ = false;
  all_lifted_ = false;
  held_keys_.reset();
  int n = 0;
  // Permanently undamped treble: one ungated mode per semitone, stretched like the played strings
  // so it does not beat against them.
  const int top_lo = static_cast<int>(std::lround(std::clamp(kSympTopNoteLo, 21.0f, 120.0f)));
  held_note_hi_ = top_lo;
  if (kSympTopLevel != 0.0f) {
    for (int note = top_lo; note <= 108 && n < kResonanceModes; ++note) {
      const auto midi_note = static_cast<uint8_t>(note);
      const float f = note_to_hz(midi_note) * cents_to_ratio(piano_stretch_cents(midi_note));
      if (f >= 0.45f * sr) break;
      const float oct = static_cast<float>(note - top_lo) / kSemitonesPerOctave;
      const float t60 = std::max(0.05f, kSympTopT60S * std::exp2(-kSympTopT60Oct * oct));
      const float w = kTwoPi * f / sr;
      const float r = std::exp(-static_cast<float>(kLn1000D) / (sr * t60));
      Mode& m = modes_[static_cast<size_t>(n++)];
      m.a1 = 2.0f * r * std::cos(w);
      m.a2 = -r * r;
      m.gain = kSympTopLevel * resonator_gain_at_rate(r, w, sr);
    }
  }
  ungated_count_ = n;
  // One stretched, stiff-string resonator per key and partial below the damperless treble. This
  // chromatic grid runs only the open keys and their release tails.
  const float open_ring = std::max(0.05f, kOpenStringT60S);
  const float tilt = std::max(0.0f, kSympPartialTilt);
  const float pdamp = std::max(0.0f, kSympPartialDamp);
  for (int note = kHeldMinNote; note < held_note_hi_; ++note) {
    const auto midi_note = static_cast<uint8_t>(note);
    const float b = piano_inharmonicity_b(midi_note);
    const float f0 = note_to_hz(midi_note) * cents_to_ratio(piano_stretch_cents(midi_note));
    for (int partial = 1; partial <= kHeldPartials; ++partial) {
      const int index = (note - kHeldMinNote) * kHeldPartials + partial - 1;
      Mode& m = held_modes_[static_cast<size_t>(index)];
      const float k = static_cast<float>(partial);
      const float f = f0 * k * std::sqrt(1.0f + b * k * k);
      const PianoModeCoefficients c =
          piano_mode_coefficients(f, k, sr, open_ring, tilt, pdamp, kOpenStringBassTaperOct);
      m.a1 = c.a1;
      m.a2 = c.a2;
      m.gain = c.gain;
    }
  }
  // Retain the calibrated duplex bed at its pedal-up floor. The lifted
  // strings above cover every semitone independently of this sparse grid.
  const float duplex_ring = std::max(0.05f, kSympRingT60S);
  for (int k = 1; k <= 3 && n < kResonanceModes; ++k) {
    const float kf = static_cast<float>(k);
    for (int i = 0; i < 16 && n < kResonanceModes; ++i) {
      const auto note = static_cast<uint8_t>(28 + 4 * i);
      const float b = piano_inharmonicity_b(note);
      const float f0 = note_to_hz(note) * cents_to_ratio(piano_stretch_cents(note));
      // Stiff-string placement, as the played strings carry.
      const float f = f0 * kf * std::sqrt(1.0f + b * kf * kf);
      if (f >= 0.45f * sr) continue;
      const PianoModeCoefficients c =
          piano_mode_coefficients(f, kf, sr, duplex_ring, tilt, pdamp, kSympBassTaperOct);
      Mode& m = modes_[static_cast<size_t>(n++)];
      m.a1 = c.a1;
      m.a2 = c.a2;
      m.gain = c.gain;
    }
  }
  init_gate(sr);
  // Weak sympathetic coupling (the played string still dominates).
  out_gain_ = std::max(0.0f, kSympCoupling);
  held_levels_.fill(std::max(0.0f, kHeldSympCoupling));
  floor_ = kDuplexFloor;
  hand_damp_ = 1.0f;
}

void PianoResonanceBank::prepare_custom(double sample_rate, const float* freqs, int count,
                                        float ring_t60_s, float out_gain, float floor) noexcept {
  const float sr = sample_rate > 0.0
                       ? static_cast<float>(sample_rate)
                       : static_cast<float>(::sonare::constants::kDefaultDawSampleRate);
  const int n = std::min(count, kResonanceModes);
  // No "undamped treble" split for this path: every mode goes through gate_,
  // so a plucked-string caller's sustain-pedal state reaches every string in
  // the bank, not just the ones a piano would leave ungated.
  ungated_count_ = 0;
  // Zero identifies a custom bank. A piano may have no damped keys when
  // its treble cutoff is tuned down to A0, which is still a piano.
  held_note_hi_ = 0;
  held_gates_.fill(0.0f);
  held_active_.fill(false);
  active_notes_.fill(0);
  active_note_count_ = 0;
  active_notes_dirty_ = false;
  all_lifted_ = false;
  held_keys_.reset();
  for (Mode& m : held_modes_) m = Mode{};
  const float t60 = std::max(0.02f, ring_t60_s);
  const float r = std::exp(-static_cast<float>(kLn1000D) / (sr * t60));
  for (int i = 0; i < kResonanceModes; ++i) {
    Mode& m = modes_[static_cast<size_t>(i)];
    const float f = (i < n && freqs != nullptr) ? freqs[i] : 0.0f;
    if (f <= 0.0f || f >= 0.45f * sr) {
      m = Mode{};
      continue;
    }
    const float w = kTwoPi * f / sr;
    m.a1 = 2.0f * r * std::cos(w);
    m.a2 = -r * r;
    // Unity-peak normalization (the (1-r) factor cancels the high-Q resonant
    // boost) so the bank is a weak coupling, not a runaway bandpass on the note.
    m.gain = resonator_gain_at_rate(r, w, sr);
    m.y1 = 0.0f;
    m.y2 = 0.0f;
  }
  init_gate(sr);
  out_gain_ = std::max(0.0f, out_gain);
  held_levels_.fill(0.0f);
  floor_ = floor;
  hand_damp_ = 1.0f;
  ring_t60_s_ = t60;
  sample_rate_ = sr;
}

// Scaling both state registers by c each sample moves every pole from r to c r exactly, so
// c = exp(-ln(1000)/sr (1/T_d - 1/T_ring)) gives the damped t60 T_d at any rate.
void PianoResonanceBank::set_hand_damping(float damp_t60_s) noexcept {
  if (!(damp_t60_s > 0.0f) || !(damp_t60_s < ring_t60_s_) || !(sample_rate_ > 0.0f)) {
    hand_damp_ = 1.0f;
    return;
  }
  const double per_s =
      1.0 / static_cast<double>(damp_t60_s) - 1.0 / static_cast<double>(ring_t60_s_);
  hand_damp_ = static_cast<float>(std::exp(-constants::kLn1000D * per_s / sample_rate_));
}

void PianoResonanceBank::prepare_guitar_sympathetic(double sample_rate) noexcept {
  constexpr uint8_t kOpenStrings[6] = {40, 45, 50, 55, 59, 64};  // E2 A2 D3 G3 B3 E4
  float freqs[kResonanceModes];
  int n = 0;
  for (uint8_t note : kOpenStrings) freqs[n++] = note_to_hz(note);
  for (uint8_t note : kOpenStrings) freqs[n++] = 2.0f * note_to_hz(note);
  for (int i = 0; i < 4; ++i) freqs[n++] = 3.0f * note_to_hz(kOpenStrings[i]);
  // Open guitar/harp strings ring for seconds; a ~1.5 s bank t60 keeps the
  // halo audible without a runaway tail, at a weak coupling level.
  prepare_custom(sample_rate, freqs, n, kGuitarHaloRingT60S, /*out_gain=*/0.05f, kHaloFloor);
}

void PianoResonanceBank::reset() noexcept {
  for (Mode& m : modes_) {
    m.y1 = 0.0f;
    m.y2 = 0.0f;
  }
  for (Mode& m : held_modes_) {
    m.y1 = 0.0f;
    m.y2 = 0.0f;
  }
  held_gates_.fill(0.0f);
  held_active_.fill(false);
  active_notes_.fill(0);
  active_note_count_ = 0;
  active_notes_dirty_ = false;
  all_lifted_ = false;
  held_keys_.reset();
  gate_ = 0.0f;
  held_levels_.fill(std::max(0.0f, kHeldSympCoupling));
}

float PianoResonanceBank::process(float bridge_in, bool damper_open, bool hand_on) noexcept {
  // Keep the calibrated duplex bed independent of sustain. The chromatic
  // strings below supply all additional pedal energy, once per key.
  const bool custom_open = damper_open && held_note_hi_ == 0;
  const float target = custom_open ? 1.0f : floor_;
  gate_ += (custom_open ? gate_open_coeff_ : gate_close_coeff_) * (target - gate_);
  float sum = 0.0f;
  // The undamped treble takes the drive raw: no felt ever touches it, so
  // neither the gate nor the ring-out below has anything to say about it.
  for (int i = 0; i < ungated_count_; ++i) {
    Mode& m = modes_[static_cast<size_t>(i)];
    const float y = m.a1 * m.y1 + m.a2 * m.y2 + m.gain * bridge_in;
    m.y2 = m.y1;
    m.y1 = y;
    sum += y;
  }
  const float x = gate_ * bridge_in;
  for (int i = ungated_count_; i < kResonanceModes; ++i) {
    Mode& m = modes_[static_cast<size_t>(i)];
    const float y = m.a1 * m.y1 + m.a2 * m.y2 + m.gain * x;
    m.y2 = m.y1;
    m.y1 = y;
    sum += y;
  }
  // The plucked-string halo keeps its own pedal-release damping.
  if (!damper_open && gate_ < 0.5f && gate_ > 1.2f * floor_) {
    for (int i = ungated_count_; i < kResonanceModes; ++i) {
      Mode& m = modes_[static_cast<size_t>(i)];
      m.y1 *= ringout_;
      m.y2 *= ringout_;
    }
  }
  // No key and no pedal holding the strings: a hand stops what they still store.
  if (!hand_on && hand_damp_ < 1.0f) {
    for (Mode& m : modes_) {
      m.y1 *= hand_damp_;
      m.y2 *= hand_damp_;
    }
  }

  // Custom string banks (guitar and harp) have no piano keys.
  if (held_note_hi_ == 0) return out_gain_ * sum;
  float held_sum = 0.0f;
  // A held string hears its own direct voice in the shared bridge input. Limit
  // only that string's new excitation under pedal, while the other lifted
  // strings receive the full coupling. Stored resonator energy is never scaled.
  const float held_target = std::max(0.0f, kHeldSympCoupling);
  const float pedal_target = std::max(0.0f, kPedalSympCoupling);
  const float held_pedal_target =
      std::min(held_target, pedal_target) +
      std::clamp(kHeldPedalShare, 0.0f, 1.0f) * std::max(0.0f, pedal_target - held_target);
  if (damper_open) {
    for (int note = kHeldMinNote; note < held_note_hi_; ++note) {
      const size_t note_index = static_cast<size_t>(note);
      float& gate = held_gates_[note_index];
      gate += gate_open_coeff_ * (1.0f - gate);
      const float target_level = held_keys_[note_index] ? held_pedal_target : pedal_target;
      float& level = held_levels_[note_index];
      level += gate_open_coeff_ * (target_level - level);
      const float drive = bridge_in * gate * level;
      const int first = (note - kHeldMinNote) * kHeldPartials;
      for (int partial = 0; partial < kHeldPartials; ++partial) {
        Mode& m = held_modes_[static_cast<size_t>(first + partial)];
        const float y = m.a1 * m.y1 + m.a2 * m.y2 + m.gain * drive;
        m.y2 = m.y1;
        m.y1 = y;
        held_sum += y;
      }
    }
    // The pedal opens every string. Keep this as one flag write instead of
    // writing every held_active_ slot on each rendered sample.
    all_lifted_ = true;
  } else {
    if (active_notes_dirty_ || all_lifted_) {
      active_note_count_ = 0;
      for (int note = kHeldMinNote; note < held_note_hi_; ++note) {
        const size_t note_index = static_cast<size_t>(note);
        if (!all_lifted_ && !held_keys_[note_index] && !held_active_[note_index]) continue;
        held_active_[note_index] = true;
        active_notes_[active_note_count_++] = static_cast<uint8_t>(note);
      }
      active_notes_dirty_ = false;
      all_lifted_ = false;
    }
    bool retired = false;
    const auto update_active_note = [&](int note, auto open) noexcept {
      const size_t note_index = static_cast<size_t>(note);
      float& gate = held_gates_[note_index];
      gate += (open ? gate_open_coeff_ : gate_close_coeff_) * ((open ? 1.0f : 0.0f) - gate);
      if (!open && gate < 1.0e-5f) gate = 0.0f;
      float& level = held_levels_[note_index];
      level += gate_close_coeff_ * (held_target - level);
      const float drive = bridge_in * gate * level;
      const bool damping = !open && gate < 0.5f;
      // Once the felt touches the string, it also suppresses new bridge
      // excitation. Keep the original travel time and let stored modes
      // ring down independently before retiring this key.
      if (damping) gate *= ringout_;
      const bool retiring = !open && gate == 0.0f;
      float max_state = 0.0f;
      const int first = (note - kHeldMinNote) * kHeldPartials;
      for (int partial = 0; partial < kHeldPartials; ++partial) {
        Mode& m = held_modes_[static_cast<size_t>(first + partial)];
        const float y = m.a1 * m.y1 + m.a2 * m.y2 + m.gain * drive;
        m.y2 = m.y1;
        m.y1 = y;
        held_sum += y;
        if (retiring) max_state = std::max(max_state, std::max(std::fabs(m.y1), std::fabs(m.y2)));
        if (damping) {
          m.y1 *= ringout_;
          m.y2 *= ringout_;
        }
      }
      if (retiring && max_state < 1.0e-8f) {
        for (int partial = 0; partial < kHeldPartials; ++partial) {
          Mode& m = held_modes_[static_cast<size_t>(first + partial)];
          m.y1 = 0.0f;
          m.y2 = 0.0f;
        }
        held_active_[note_index] = false;
        held_levels_[note_index] = held_target;
        retired = true;
      }
    };
    if (active_note_count_ == static_cast<size_t>(held_note_hi_ - kHeldMinNote) &&
        held_keys_.none()) {
      // Specialize the common pedal release so the inner loop needs no
      // key lookup or open-gate branch. Each string keeps its own history.
      for (int note = kHeldMinNote; note < held_note_hi_; ++note) {
        update_active_note(note, std::false_type{});
      }
    } else {
      for (size_t active = 0; active < active_note_count_; ++active) {
        const uint8_t note = active_notes_[active];
        update_active_note(static_cast<int>(note), held_keys_[static_cast<size_t>(note)]);
      }
    }
    active_notes_dirty_ = retired;
  }
  return out_gain_ * sum + held_sum;
}

void PianoSoundboard::prepare(double sample_rate, float mix) noexcept {
  const float sr = sample_rate > 0.0
                       ? static_cast<float>(sample_rate)
                       : static_cast<float>(::sonare::constants::kDefaultDawSampleRate);
  out_gain_ = std::clamp(mix, 0.0f, 1.0f);
  early_hill_.set(rt::rbj_peak(rt::frequency_to_w0(piano_detail::kBridgeHillHz, sr),
                               piano_detail::kBridgeHillQ, -piano_detail::kBridgeHillGainDb));
  early_mid_.set(rt::rbj_peak(rt::frequency_to_w0(840.0f, sr), 1.0f, 4.5f));
  early_hill_.reset();
  early_mid_.reset();
  early_delay_samples_ = static_cast<size_t>(
      std::clamp(0.0023f * sr + 0.5f, 1.0f, static_cast<float>(kEarlyRadiationDelayCapacity)));
  early_delay_.fill(0.0f);
  early_delay_idx_ = 0;
  // Two Schroeder allpasses stand in for the board's dense mode lattice; sized in ms, with
  // incommensurate lengths to avoid a combined echo.
  constexpr float kDiffuserMs[2] = {4.1f, 9.7f};
  for (int d = 0; d < 2; ++d) {
    diff_len_[d] =
        std::clamp<size_t>(static_cast<size_t>(kDiffuserMs[d] * 0.001f * sr), 4, kDiffuserCapacity);
    diff_buf_[d].fill(0.0f);
    color_diff_buf_[d].fill(0.0f);
    position_diff_buf_[d].fill(0.0f);
    diff_idx_[d] = 0;
    color_diff_idx_[d] = 0;
    position_diff_idx_[d] = 0;
  }
  color_in1_ = 0.0f;
  color_in2_ = 0.0f;
  position_in1_ = 0.0f;
  position_in2_ = 0.0f;
  // One decorrelator per leg. Longer than the diffusers and incommensurate
  // with them, so the two legs' phase fields separate at low frequencies too
  // rather than only where the diffusers act.
  constexpr float kSideMs[2] = {13.3f, 21.1f};
  for (int d = 0; d < 2; ++d) {
    side_len_[d] =
        std::clamp<size_t>(static_cast<size_t>(kSideMs[d] * 0.001f * sr), 4, kDiffuserCapacity);
    side_buf_[d].fill(0.0f);
    side_idx_[d] = 0;
  }
  side_ = 0.0f;
  // Modes log-spread across the soundboard's radiating band. A perfectly
  // geometric spacing would comb; a deterministic per-mode nudge breaks the
  // periodicity (no RNG — derived from the index so bounces stay bit-stable).
  for (int i = 0; i < kSoundboardModes; ++i) {
    Mode& m = modes_[static_cast<size_t>(i)];
    const float u = static_cast<float>(i) / static_cast<float>(kSoundboardModes - 1);
    const uint32_t h = (static_cast<uint32_t>(i) + 1u) * 2654435761u;
    const float jit = (static_cast<float>((h >> 9) & 0xFFFFu) / 65535.0f - 0.5f) * 0.08f;
    const float f = kFLow * std::pow(kFHigh / kFLow, u) * (1.0f + jit);
    if (f >= 0.45f * sr) {
      m = Mode{};
      continue;
    }
    const float w = kTwoPi * f / sr;
    // Damping rises with frequency: low body modes ring ~0.45 s, high modes are brief.
    const float t60 =
        std::clamp(kBoardT60Base * std::pow(kFLow / f, kBoardT60Slope), 0.04f, kBoardT60Max);
    const float r = std::exp(-static_cast<float>(kLn1000D) / (sr * t60));
    m.a1 = 2.0f * r * std::cos(w);
    m.a2 = -r * r;
    // Radiation envelope: a low-mid tilt plus a broad bridge formant near
    // ~320 Hz, where a grand soundboard radiates most efficiently.
    const float tilt = std::pow(320.0f / f, 0.35f);
    const float l = std::log(f / 320.0f);
    const float formant = 1.0f + 1.0f * std::exp(-l * l / 0.9f);
    // Bandpass residue, exactly peak-normalized: gain = envelope * |D| / (2 sin w) puts every
    // mode's peak at the envelope level; modes without the DC zero pile up a >10 dB bass shelf.
    const float d_mag = bandpass_residue_magnitude(m.a1, m.a2, w);
    m.gain = tilt * formant * d_mag / std::max(2.0f * std::sin(w), 1.0e-6f);
    const double mode_u = static_cast<double>(i) / static_cast<double>(kSoundboardModes - 1);
    const double mode_low = static_cast<double>(kFLow);
    const double mode_high = static_cast<double>(kFHigh);
    const double mode_jit = (static_cast<double>((h >> 9) & 0xFFFFu) / 65535.0 - 0.5) * 0.08;
    const double mode_frequency =
        mode_low * std::pow(mode_high / mode_low, mode_u) * (1.0 + mode_jit);
    const double mode_width = std::log(mode_frequency / 1150.0) / 0.32;
    m.color_gain = static_cast<float>(4.3 * std::exp(-0.5 * mode_width * mode_width));
    m.position = 2.0f * u - 1.0f;
    m.y1 = 0.0f;
    m.y2 = 0.0f;
    m.position_y1 = 0.0f;
    m.position_y2 = 0.0f;
  }
  // Frame modes, log-spread over the plate/rim band. Same bandpass-residue
  // normalization as the board's, so the two sum without one of them piling a
  // low-frequency skirt onto the other.
  const float frame_hi = std::max(kFrameFHigh, kFrameFLow * 1.5f);
  for (int i = 0; i < kFrameModes; ++i) {
    Mode& m = frame_[static_cast<size_t>(i)];
    m = Mode{};
    // Paired or separate; jitter is drawn per pair so the halves stay a pair.
    const bool paired = kFrameSplitCents > 0.0f;
    const int slot = paired ? i / 2 : i;
    const int slots = paired ? kFrameModes / 2 : kFrameModes;
    const float u = static_cast<float>(slot) / static_cast<float>(slots - 1);
    const uint32_t h = (static_cast<uint32_t>(slot) + 7u) * 2246822519u;
    const float jit = (static_cast<float>((h >> 9) & 0xFFFFu) / 65535.0f - 0.5f) * 0.10f;
    const float split =
        paired ? cents_to_ratio(((i % 2 == 0) ? -0.5f : 0.5f) * kFrameSplitCents) : 1.0f;
    const float f = kFrameFLow * std::pow(frame_hi / kFrameFLow, u) * (1.0f + jit) * split;
    if (kFrameLevel <= 0.0f || f >= 0.45f * sr) continue;
    const float w = kTwoPi * f / sr;
    const float t60 =
        std::max(0.05f, kFrameT60S * std::pow(kFrameFLow / f, std::max(0.0f, kFrameT60Slope)));
    const float r = std::exp(-static_cast<float>(kLn1000D) / (sr * t60));
    m.a1 = 2.0f * r * std::cos(w);
    m.a2 = -r * r;
    const float d_mag = bandpass_residue_magnitude(m.a1, m.a2, w);
    m.gain = kFrameLevel * d_mag / std::max(2.0f * std::sin(w), 1.0e-6f);
  }
  // Case network at its decimated rate: lengths scale with it, and the set shrinks together if it
  // will not fit the pool (costing density at very high rates, not truncating one line).
  {
    const float sr_case = sr / static_cast<float>(kCaseDecim);
    const double rate = static_cast<double>(sr_case) / 6000.0;
    uint32_t total = 0;
    for (const uint32_t d6 : kCaseDelays6k) {
      total += std::max(2u, static_cast<uint32_t>(std::lround(static_cast<double>(d6) * rate)));
    }
    const double fit = total > kCaseCapacity
                           ? static_cast<double>(kCaseCapacity) / static_cast<double>(total)
                           : 1.0;
    uint32_t ap_total = 0;
    for (const uint32_t d6 : kCaseApDelays6k) {
      ap_total += std::max(2u, static_cast<uint32_t>(std::lround(static_cast<double>(d6) * rate)));
    }
    const double ap_fit = ap_total > kCaseApCapacity
                              ? static_cast<double>(kCaseApCapacity) / static_cast<double>(ap_total)
                              : 1.0;
    uint32_t off = 0;
    uint32_t ap_off = 0;
    for (size_t i = 0; i < kCaseLines; ++i) {
      const auto len = std::max(
          2u,
          static_cast<uint32_t>(std::lround(static_cast<double>(kCaseDelays6k[i]) * fit * rate)));
      case_off_[i] = off;
      case_len_[i] = len;
      case_idx_[i] = 0;
      off += len;
      const auto ap_len =
          kCaseDiffuseG == 0.0f
              ? 0u
              : std::max(2u, static_cast<uint32_t>(std::lround(
                                 static_cast<double>(kCaseApDelays6k[i]) * ap_fit * rate)));
      case_ap_off_[i] = ap_off;
      case_ap_len_[i] = ap_len;
      case_ap_idx_[i] = 0;
      ap_off += ap_len;
      // Per-line feedback for a common t60, charging the loss against delay plus diffuser length;
      // the spread is log-uniform and kCaseT60S stays the fastest.
      float t60 = std::max(0.05f, kCaseT60S);
      if (kCaseT60Spread != 1.0f && kCaseLines > 1) {
        const float u = static_cast<float>(i) / static_cast<float>(kCaseLines - 1);
        t60 *= std::pow(std::max(0.01f, kCaseT60Spread), u);
      }
      case_g_[i] = std::min(0.9999f, std::exp(-static_cast<float>(kLn1000D) *
                                              static_cast<float>(len + ap_len) / (sr_case * t60)));
      case_lp_[i] = 0.0f;
    }
    case_buf_.fill(0.0f);
    case_ap_buf_.fill(0.0f);
    // In-loop damping is quoted against the network's own rate, since that is
    // what its one-poles run at.
    case_lp_a_ =
        1.0f - std::exp(-kTwoPi * std::clamp(kCaseDampHz, 100.0f, 0.45f * sr_case) / sr_case);
    // Host-rate anti-alias filter, acting before decimation; the ceiling keeps fold-back two
    // octaves down its skirt.
    case_in_a_ = 1.0f - std::exp(-kTwoPi * std::clamp(kCaseInHz, 20.0f, 0.1f * sr_case) / sr);
    case_in_1_ = 0.0f;
    case_in_2_ = 0.0f;
    case_phase_ = 0;
    case_hold_ = 0.0f;
    case_out_lp_ = 0.0f;
    // Smooths the held sample. Well above the band the drive filter passes, so
    // it costs the member nothing and only removes the hold's own steps.
    case_out_a_ = 1.0f - std::exp(-kTwoPi * std::min(800.0f, 0.45f * sr) / sr);
    // 0.4 of the internal rate: flat through the member's band, 30 dB down at its first image.
    const float image_w0 = rt::frequency_to_w0(0.4f * sr_case, static_cast<double>(sr));
    for (int i = 0; i < kCaseImageStages; ++i) {
      case_image_lp_[i].set(
          rt::rbj_lowpass(image_w0, rt::butterworth_stage_q(2 * kCaseImageStages, i)));
      case_image_lp_[i].reset();
    }
    board_strike_a_ = std::clamp(
        1.0f - std::exp(-1000.0f / (std::max(0.01f, kBoardStrikeSpreadMs) * sr)), 0.0f, 1.0f);
  }
  board_strike_ = 0.0f;
  board_strike_lp_ = 0.0f;
  case_strike_ = 0.0f;
  in1_ = 0.0f;
  in2_ = 0.0f;
  air_env_ = 0.0f;
  air_lp_ = 0.0f;
  air_lp2_ = 0.0f;
  air_hp_ = 0.0f;
  air_drv_lp_ = 0.0f;
  air_drv_lp2_ = 0.0f;
  air_drv_hp_ = 0.0f;
  air_rng_ = 0x9E3779B9u;
  air_attack_ =
      1.0f - std::exp(-1.0f / (std::max(kAirAttackMs, 0.1f) * 0.001f * static_cast<float>(sr)));
  air_release_ =
      1.0f - std::exp(-1.0f / (std::max(kAirReleaseMs, 0.1f) * 0.001f * static_cast<float>(sr)));
  air_lp_a_ = 1.0f - std::exp(-kTwoPi * std::min(kAirLpHz, 0.45f * sr) / sr);
  air_hp_a_ = 1.0f - std::exp(-kTwoPi * kAirHpHz / sr);
}

float PianoSoundboard::early_radiation(float x, float& lateral) noexcept {
  if (early_delay_samples_ == 0) {
    lateral = 0.0f;
    return x;
  }

  const float output = early_mid_.process(early_hill_.process(x));
  lateral = kBoardWidth * early_delay_[early_delay_idx_];
  early_delay_[early_delay_idx_] = output;
  early_delay_idx_ = early_delay_idx_ + 1 < early_delay_samples_ ? early_delay_idx_ + 1 : 0;
  return output;
}

void PianoSoundboard::reset() noexcept {
  for (Mode& m : modes_) {
    m.y1 = 0.0f;
    m.y2 = 0.0f;
    m.position_y1 = 0.0f;
    m.position_y2 = 0.0f;
  }
  for (Mode& m : frame_) {
    m.y1 = 0.0f;
    m.y2 = 0.0f;
  }
  for (int d = 0; d < 2; ++d) {
    diff_buf_[d].fill(0.0f);
    color_diff_buf_[d].fill(0.0f);
    position_diff_buf_[d].fill(0.0f);
    diff_idx_[d] = 0;
    color_diff_idx_[d] = 0;
    position_diff_idx_[d] = 0;
  }
  early_hill_.reset();
  early_mid_.reset();
  early_delay_.fill(0.0f);
  early_delay_idx_ = 0;
  color_in1_ = 0.0f;
  color_in2_ = 0.0f;
  position_in1_ = 0.0f;
  position_in2_ = 0.0f;
  for (int d = 0; d < 2; ++d) {
    side_buf_[d].fill(0.0f);
    side_idx_[d] = 0;
  }
  side_ = 0.0f;
  board_strike_ = 0.0f;
  board_strike_lp_ = 0.0f;
  case_strike_ = 0.0f;
  case_buf_.fill(0.0f);
  case_idx_.fill(0u);
  case_ap_buf_.fill(0.0f);
  case_ap_idx_.fill(0u);
  // The damping poles hold energy the buffers do not; left set, an All Sound Off keeps radiating.
  case_lp_.fill(0.0f);
  case_in_1_ = 0.0f;
  case_in_2_ = 0.0f;
  case_phase_ = 0;
  case_hold_ = 0.0f;
  case_out_lp_ = 0.0f;
  for (rt::BiquadState& st : case_image_lp_) st.reset();
  in1_ = 0.0f;
  in2_ = 0.0f;
  air_env_ = 0.0f;
  air_lp_ = 0.0f;
  air_lp2_ = 0.0f;
  air_hp_ = 0.0f;
  air_drv_lp_ = 0.0f;
  air_drv_lp2_ = 0.0f;
  air_drv_hp_ = 0.0f;
  air_rng_ = 0x9E3779B9u;
}

float PianoSoundboard::process(float in, float position_drive) noexcept {
  return process_projected(in, position_drive, in);
}

float PianoSoundboard::process_projected(float in, float position_drive,
                                         float color_drive) noexcept {
  // Radiate: diffuse the phases, then colour with the mode bank, preserving the overall level.
  // All three projections use the same allpass lengths with independent histories.
  const auto diffuse = [&](float value, auto& buffers, auto& indices) {
    for (int st = 0; st < 2 && diff_len_[st] != 0; ++st) {
      float* buf = buffers[st].data();
      size_t& idx = indices[st];
      const float v = value + kDiffuserG * buf[idx];
      value = buf[idx] - kDiffuserG * v;
      buf[idx] = v;
      idx = idx + 1 < diff_len_[st] ? idx + 1 : 0;
    }
    return value;
  };
  const float d = diffuse(in, diff_buf_, diff_idx_);
  const float bp = d - in2_;
  in2_ = in1_;
  in1_ = d;
  const float position_d = diffuse(position_drive, position_diff_buf_, position_diff_idx_);
  const float position_bp = position_d - position_in2_;
  position_in2_ = position_in1_;
  position_in1_ = position_d;
  const float color_d = diffuse(color_drive, color_diff_buf_, color_diff_idx_);
  const float color_bp = color_d - color_in2_;
  color_in2_ = color_in1_;
  color_in1_ = color_d;
  float sum = 0.0f;
  float position_sum = 0.0f;
  // Pending blow: tested rather than added, so with none the drive is `bp` exactly.
  float board_in = bp;
  if (board_strike_ != 0.0f || board_strike_lp_ != 0.0f) {
    board_strike_lp_ += board_strike_a_ * (board_strike_ - board_strike_lp_);
    board_strike_ = 0.0f;
    board_in += board_strike_lp_;
  }
  for (Mode& m : modes_) {
    const float position_input = kBoardPositionCoupling * m.position * position_bp;
    const float position_y = m.a1 * m.position_y1 + m.a2 * m.position_y2 + m.gain * position_input;
    m.position_y2 = m.position_y1;
    m.position_y1 = position_y;
    const float mid_drive = m.color_gain * (bp - color_bp);
    const float y = m.a1 * m.y1 + m.a2 * m.y2 + m.gain * (board_in + mid_drive);
    m.y2 = m.y1;
    m.y1 = y;
    sum += y;
    sum += position_y;
    position_sum += m.position * position_y;
  }
  // Frame bank, off the same bandpass residue; tested rather than multiplied out, since
  // `0.0f * x` is not foldable and a zero level would still run the biquads.
  if (kFrameLevel != 0.0f) {
    for (Mode& m : frame_) {
      const float y = m.a1 * m.y1 + m.a2 * m.y2 + m.gain * bp;
      m.y2 = m.y1;
      m.y1 = y;
      sum += y;
    }
  }
  // Sustain air: level-tracked bandpassed noise with a fixed seed so bounces stay bit-stable;
  // skipped at zero gain because `0.0f * x` is not foldable and its state feeds only `air`.
  // Case network, off the same bandpass residue and band-limited to its radiating range (see
  // kCaseInHz); tested rather than multiplied out so a zero level costs nothing.
  float late = 0.0f;
  if (kCaseLevel != 0.0f) {
    constexpr size_t kLines = static_cast<size_t>(kCaseLines);
    // Band-limit the drive at the host rate (also the anti-alias filter); unity DC gain keeps the
    // in-band level. Tested rather than interpolated, so the identity share is bp exactly.
    const float case_in = kCaseDriveDirect != 0.0f ? bp + kCaseDriveDirect * (d - bp) : bp;
    case_in_1_ += case_in_a_ * (case_in - case_in_1_);
    case_in_2_ += case_in_a_ * (case_in_1_ - case_in_2_);
    if (case_phase_ == 0u) {
      // A blow bypasses the drive poles, which model sustained bridge force (see kCaseInHz); it is
      // an impulse into the plate. Tested so with none pending the drive is case_in_2_ exactly.
      float drive = case_in_2_;
      if (case_strike_ != 0.0f) {
        drive += case_strike_;
        case_strike_ = 0.0f;
      }
      float scaled[kLines];
      float out_sum = 0.0f;
      float mix_sum = 0.0f;
      for (size_t i = 0; i < kLines; ++i) {
        float tap = case_buf_[case_off_[i] + case_idx_[i]];
        // Diffuser ahead of the output tap: a unity-magnitude lattice allpass.
        if (case_ap_len_[i] != 0u) {
          const size_t p = case_ap_off_[i] + case_ap_idx_[i];
          const float stored = case_ap_buf_[p];
          const float v = tap + kCaseDiffuseG * stored;
          case_ap_buf_[p] = v;
          case_ap_idx_[i] = case_ap_idx_[i] + 1 < case_ap_len_[i] ? case_ap_idx_[i] + 1 : 0u;
          tap = stored - kCaseDiffuseG * v;
        }
        out_sum += kCaseInSign[i] * tap;
        // Damp, attenuate, then mix: the matrix must act on the vector actually fed back.
        case_lp_[i] += case_lp_a_ * (tap - case_lp_[i]);
        scaled[i] = case_g_[i] * case_lp_[i];
        mix_sum += scaled[i];
      }
      // Householder y = x - (2/N) * sum(x): orthogonal, so decay is entirely per-line gain and
      // damping.
      const float mix = (2.0f / static_cast<float>(kCaseLines)) * mix_sum;
      for (size_t i = 0; i < kLines; ++i) {
        case_buf_[case_off_[i] + case_idx_[i]] = scaled[i] - mix + kCaseInSign[i] * drive;
        case_idx_[i] = case_idx_[i] + 1 < case_len_[i] ? case_idx_[i] + 1 : 0u;
      }
      // Sum with the injection signs so the decorrelated copies recombine.
      case_hold_ = out_sum;
    }
    case_phase_ = case_phase_ + 1u < kCaseDecim ? case_phase_ + 1u : 0u;
    // Smooth the held sample rather than radiating its steps.
    case_out_lp_ += case_out_a_ * (case_hold_ - case_out_lp_);
    float held = case_out_lp_;
    for (rt::BiquadState& st : case_image_lp_) held = st.process(held);
    late = held * kCaseLevel;
  } else {
    // Nothing consumes the accumulator when the network is off, so it is spent here.
    case_strike_ = 0.0f;
  }
  float air = 0.0f;
  if (kAirGain != 0.0f) {
    float drive = d;
    if (kAirDriveBandMix != 0.0f) {
      // Same poles and corner as the radiated noise, so excitation and result are shaped alike.
      air_drv_lp_ += air_lp_a_ * (d - air_drv_lp_);
      air_drv_lp2_ += air_lp_a_ * (air_drv_lp_ - air_drv_lp2_);
      air_drv_hp_ += air_hp_a_ * (air_drv_lp2_ - air_drv_hp_);
      drive = d + kAirDriveBandMix * ((air_drv_lp2_ - air_drv_hp_) - d);
    }
    const float mag = drive >= 0.0f ? drive : -drive;
    air_env_ += (mag > air_env_ ? air_attack_ : air_release_) * (mag - air_env_);
    air_rng_ = air_rng_ * 1664525u + 1013904223u;
    const float white = static_cast<float>(air_rng_ >> 8) * (1.0f / 8388608.0f) - 1.0f;
    air_lp_ += air_lp_a_ * (white - air_lp_);
    air_lp2_ += air_lp_a_ * (air_lp_ - air_lp2_);
    air_hp_ += air_hp_a_ * (air_lp2_ - air_hp_);
    air = kAirGain * air_env_ * (air_lp2_ - air_hp_);
  }
  // The late field goes through `out_gain_` with the banks; kCaseLevel is relative to the board's
  // return.
  const float out = (1.0f - kPianoDirectGain) * d + out_gain_ * (sum + late) + air;
  // Tested rather than multiplied out: at zero width the allpasses would circulate a zero, and
  // `0.0f * x` is not foldable.
  side_ = 0.0f;
  if (kBoardWidth != 0.0f) {
    float leg[2];
    for (int st = 0; st < 2; ++st) {
      float* buf = side_buf_[st].data();
      size_t& idx = side_idx_[st];
      const float v = out + kBoardWidthG * buf[idx];
      leg[st] = buf[idx] - kBoardWidthG * v;
      buf[idx] = v;
      idx = idx + 1 < side_len_[st] ? idx + 1 : 0;
    }
    side_ = kBoardWidth * 0.5f * (leg[0] - leg[1]);
  }
  side_ += out_gain_ * kBoardWidth * kBoardPositionSide * position_sum;
  return out;
}

float PianoSoundboard::bridge_position(uint8_t note) noexcept {
  // The bridge extends across all 88 keys, including the damperless treble.
  const float unit = (static_cast<float>(note) - 21.0f) / (108.0f - 21.0f);
  return std::clamp(2.0f * unit - 1.0f, -1.0f, 1.0f);
}

}  // namespace sonare::midi::synth
