#include "midi/synth/envelope.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "util/dsp_primitives.h"
#include "util/numeric_validation.h"

namespace sonare::midi::synth {

namespace {

// Attack aims at kAttackTarget (> 1) and switches to hold/decay when the level
// crosses 1.0 — the classic analog-EG overshoot shape. The one-pole crossing
// time is t1 = tau * ln(T / (T - 1)); we size tau so t1 == attack_ms.
constexpr float kAttackTarget = 1.3f;
const float kAttackTauScale = std::log(kAttackTarget / (kAttackTarget - 1.0f));  // ~1.466
constexpr int64_t kMaxTailSamples = std::numeric_limits<int64_t>::max();
constexpr float kPreciseAttackRateThreshold = std::numeric_limits<float>::epsilon();

// Decay/release "time" means time to come within ~5% of the target
// (3 time constants), so the audible move completes in the configured time.
constexpr float kDecayTauScale = 3.0f;

float stage_rate(double sample_rate, float time_ms, float tau_scale) noexcept {
  if (time_ms <= 0.0f) return 1.0f;  // instantaneous
  return sonare::time_to_attack_release_rate_f(sample_rate, time_ms / tau_scale);
}

int32_t stage_samples(double sample_rate, float time_ms) noexcept {
  if (time_ms <= 0.0f || sample_rate <= 0.0) return 0;
  const double frames = sample_rate * static_cast<double>(time_ms) * 0.001;
  return static_cast<int32_t>(std::lround(frames));
}

}  // namespace

void DahdsrEnvelope::configure(double sample_rate, const DahdsrConfig& config) noexcept {
  sustain_ = std::clamp(config.sustain, 0.0f, 1.0f);
  // A live sustain raise un-latches percussive mode; a later lowering does not relatch it.
  if (sustain_ > kSilenceLevel) percussive_ = false;
  const float next_attack_rate = stage_rate(sample_rate, config.attack_ms, kAttackTauScale);
  if (stage_ == Stage::kAttack) {
    const bool use_precise_attack = next_attack_rate < kPreciseAttackRateThreshold;
    if (use_precise_attack) {
      // Keep the double accumulator across repeated low-rate reconfiguration.
      // Otherwise each block update would round away the progress that a
      // single sample cannot yet represent in level_.
      if (!precise_attack_) precise_attack_level_ = static_cast<double>(level_);
    } else if (precise_attack_) {
      level_ = static_cast<float>(precise_attack_level_);
    }
    precise_attack_ = use_precise_attack;
  }
  attack_rate_ = next_attack_rate;
  decay_rate_ = stage_rate(sample_rate, config.decay_ms, kDecayTauScale);
  release_rate_ = stage_rate(sample_rate, config.release_ms, kDecayTauScale);
  delay_samples_ = stage_samples(sample_rate, config.delay_ms);
  hold_samples_ = stage_samples(sample_rate, config.hold_ms);
}

void DahdsrEnvelope::note_on() noexcept {
  percussive_ = sustain_ <= kSilenceLevel;
  precise_attack_ = attack_rate_ < kPreciseAttackRateThreshold;
  precise_attack_level_ = static_cast<double>(level_);
  // Retrigger from the current level so overlapping notes stay click-free.
  if (delay_samples_ > 0 && level_ <= kSilenceLevel) {
    stage_ = Stage::kDelay;
    stage_counter_ = delay_samples_;
  } else {
    stage_ = Stage::kAttack;
  }
}

void DahdsrEnvelope::note_off() noexcept {
  if (stage_ == Stage::kIdle) return;
  stage_ = Stage::kRelease;
}

void DahdsrEnvelope::kill() noexcept {
  stage_ = Stage::kIdle;
  level_ = 0.0f;
  precise_attack_ = false;
}

float DahdsrEnvelope::next() noexcept {
  switch (stage_) {
    case Stage::kIdle:
      return 0.0f;
    case Stage::kDelay:
      if (--stage_counter_ <= 0) {
        stage_ = Stage::kAttack;
        precise_attack_ = attack_rate_ < kPreciseAttackRateThreshold;
        precise_attack_level_ = static_cast<double>(level_);
      }
      return level_;
    case Stage::kAttack: {
      if (precise_attack_) {
        precise_attack_level_ += static_cast<double>(attack_rate_) *
                                 (static_cast<double>(kAttackTarget) - precise_attack_level_);
        level_ = static_cast<float>(precise_attack_level_);
      } else {
        level_ += attack_rate_ * (kAttackTarget - level_);
      }
      const bool attack_complete = precise_attack_ ? precise_attack_level_ >= 1.0 : level_ >= 1.0f;
      if (attack_complete) {
        level_ = 1.0f;
        precise_attack_ = false;
        if (hold_samples_ > 0) {
          stage_ = Stage::kHold;
          stage_counter_ = hold_samples_;
        } else {
          stage_ = Stage::kDecay;
        }
      }
      return level_;
    }
    case Stage::kHold:
      if (--stage_counter_ <= 0) stage_ = Stage::kDecay;
      return level_;
    case Stage::kDecay:
      level_ += decay_rate_ * (sustain_ - level_);
      // Within the 5% landing window (relative to full scale) -> sustain.
      if (std::fabs(level_ - sustain_) <= 0.05f * (1.0f - sustain_) || decay_rate_ >= 1.0f) {
        // Keep the exponential glide; only pin once effectively converged.
        if (std::fabs(level_ - sustain_) <= 1.0e-3f || decay_rate_ >= 1.0f) {
          level_ = sustain_;
          stage_ = Stage::kSustain;
        }
      }
      if (stage_ == Stage::kSustain && percussive_ && percussive_auto_idle_) {
        // A note started with zero sustain (percussive) ends at the decay floor.
        kill();
      }
      return level_;
    case Stage::kSustain:
      level_ = sustain_;
      return level_;
    case Stage::kRelease:
      level_ += release_rate_ * (0.0f - level_);
      if (level_ <= kSilenceLevel) kill();
      return level_;
  }
  return 0.0f;
}

int64_t DahdsrEnvelope::release_tail_samples(double sample_rate, float release_ms) noexcept {
  if (!(sample_rate > 0.0) || !(release_ms > 0.0f)) return 0;
  if (!std::isfinite(sample_rate) || !std::isfinite(release_ms)) return kMaxTailSamples;
  // level(t) = exp(-t / tau) with tau = release_ms / kDecayTauScale; the tail
  // ends when level == kSilenceLevel -> t = tau * ln(1 / kSilenceLevel).
  const double tau_s = (static_cast<double>(release_ms) * 0.001) / kDecayTauScale;
  const double tail_s = tau_s * std::log(1.0 / static_cast<double>(kSilenceLevel));
  return numeric::ceil_sample_count(tail_s * sample_rate);
}

int64_t DahdsrEnvelope::one_shot_tail_samples(double sample_rate, const DahdsrConfig& config,
                                              float attack_scale, float decay_scale) noexcept {
  if (!(sample_rate > 0.0)) return 0;

  const auto stage_samples_up = [sample_rate](float time_ms) noexcept -> int64_t {
    if (!(time_ms > 0.0f)) return 0;
    return numeric::ceil_sample_count(sample_rate * static_cast<double>(time_ms) * 0.001);
  };
  const int64_t delay_samples = stage_samples_up(config.delay_ms);
  const int64_t hold_samples = stage_samples_up(config.hold_ms);

  // One sample past the nominal attack: the stage changes after a sample crosses 1.0.
  const double safe_attack_scale = attack_scale > 0.0f ? static_cast<double>(attack_scale) : 0.0;
  const double attack_ms = config.attack_ms > 0.0f ? config.attack_ms : 0.0;
  const int64_t attack_samples = numeric::saturating_add(
      numeric::ceil_sample_count(sample_rate * attack_ms * safe_attack_scale * 0.001), int64_t{1});

  const float safe_decay_scale = decay_scale > 0.0f ? decay_scale : 0.0f;
  const float decay_ms = config.decay_ms > 0.0f ? config.decay_ms * safe_decay_scale : 0.0f;
  const int64_t decay_samples = std::max<int64_t>(1, release_tail_samples(sample_rate, decay_ms));
  int64_t total = numeric::saturating_add(delay_samples, attack_samples);
  total = numeric::saturating_add(total, hold_samples);
  return numeric::saturating_add(total, decay_samples);
}

}  // namespace sonare::midi::synth
