#include "mastering/dynamics/transient_shaper.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

#include "mastering/common/prepare_args.h"
#include "mastering/dynamics/lookahead_validation.h"
#include "rt/scoped_no_denormals.h"
#include "util/db.h"
#include "util/dsp_primitives.h"
#include "util/exception.h"
#include "util/non_finite_state.h"
#include "util/numeric_validation.h"
#include "util/parameter_checks.h"

namespace sonare::mastering::dynamics {

namespace check = sonare::util::check;
namespace {

using sonare::discard_if_non_finite;

constexpr float kEnvelopeFloor = 1.0e-6f;

// Field domains shared by validate_config and live automation.
bool valid_non_negative(float v) noexcept { return std::isfinite(v) && v >= 0.0f; }
bool valid_max_gain_db(float v) noexcept {
  return valid_non_negative(v) && numeric::finite(db_to_linear(v));
}

}  // namespace

// The configuration lifecycle (validate + seed active_ + publish the initial
// snapshot) is handled by RtConfigLifecycle's constructor.
TransientShaper::TransientShaper(TransientShaperConfig config) : ConfigBase(std::move(config)) {}

void TransientShaper::prepare(double sample_rate, int max_block_size) {
  // Realtime callers use the two-argument ProcessorBase API and may switch
  // between any supported channel count without an allocation in process().
  prepare(sample_rate, max_block_size, static_cast<int>(kRealtimePreparedChannels));
}

void TransientShaper::prepare(double sample_rate, int max_block_size, int max_channels) {
  validate_prepare_args(sample_rate, max_block_size, max_channels, "TransientShaper");

  const int lookahead_samples = checked_lookahead_samples(sample_rate, config_.lookahead_ms);
  sample_rate_ = sample_rate;
  prepared_ = true;
  active_ = config_;
  const auto channel_count = static_cast<size_t>(max_channels);
  fast_followers_.assign(channel_count, {});
  slow_followers_.assign(channel_count, {});
  gain_state_db_.assign(channel_count, 0.0f);
  lookahead_samples_ = lookahead_samples;
  lookahead_.assign(channel_count,
                    std::vector<float>(static_cast<size_t>(lookahead_samples_), 0.0f));
  lookahead_index_.assign(channel_count, 0);
  update_coefficients(active_);
  reset();
  // Re-publish so the audio thread observes the same snapshot that prepare()
  // already applied; adopt_snapshot_for_block() skips the redundant
  // recomputation when current() == applied_snapshot_.
  republish_after_prepare();
}

void TransientShaper::process(float* const* channels, int num_channels, int num_samples) {
  sonare::rt::ScopedNoDenormals guard;
  ensure_prepared(prepared_, "TransientShaper");
  if (!validate_process_buffers(channels, num_channels, num_samples)) {
    return;
  }

  // Adopt the latest published configuration once per block. The returned
  // pointer is stable for the entire per-sample loop — RtPublisher only
  // changes its current() value inside acquire(), and we already called it.
  const TransientShaperConfig& cfg = *adopt_snapshot_for_block();

  ensure_followers(num_channels);
  float largest_abs_gain = 0.0f;
  float block_min_gain_db = 0.0f;
  bool discarded = false;
  for (int ch = 0; ch < num_channels; ++ch) {
    auto& fast = fast_followers_[static_cast<size_t>(ch)];
    auto& slow = slow_followers_[static_cast<size_t>(ch)];
    for (int i = 0; i < num_samples; ++i) {
      const float fast_env = fast.process(channels[ch][i]);
      const float slow_env = slow.process(channels[ch][i]);
      const float diff = fast_env - slow_env;
      const float denom = std::max(std::max(fast_env, slow_env), kEnvelopeFloor);
      const float amount = std::clamp(std::abs(diff) / denom * cfg.sensitivity, 0.0f, 1.0f);
      const float target_db = diff >= 0.0f ? cfg.attack_gain_db : cfg.sustain_gain_db;
      const float gain_db = std::clamp(target_db * amount, -cfg.max_gain_db, cfg.max_gain_db);
      auto idx = static_cast<size_t>(ch);
      const float smoothing = gain_smoothing_coeff_;
      gain_state_db_[idx] = smoothing * gain_state_db_[idx] + (1.0f - smoothing) * gain_db;
      float delayed = channels[ch][i];
      if (!lookahead_[idx].empty()) {
        delayed = lookahead_[idx][lookahead_index_[idx]];
        lookahead_[idx][lookahead_index_[idx]] = channels[ch][i];
        lookahead_index_[idx] = (lookahead_index_[idx] + 1) % lookahead_[idx].size();
      }
      channels[ch][i] = delayed * db_to_linear(gain_state_db_[idx]);
      // min(0, x) is NaN-safe (a NaN compares false and leaves 0); infinities are excluded.
      if (std::isfinite(gain_state_db_[idx])) {
        block_min_gain_db = std::min(block_min_gain_db, gain_state_db_[idx]);
      }
      if (std::abs(gain_state_db_[idx]) > std::abs(largest_abs_gain)) {
        largest_abs_gain = gain_state_db_[idx];
      }
    }
    // Three floats per channel, once per block. The gain state is derived from
    // both followers and is recursive itself, so a non-finite sample that
    // reached any of them would otherwise outlive every later block. The
    // lookahead line is a FIFO: its copy of the sample ages out on its own.
    discarded |= fast.discard_if_non_finite();
    discarded |= slow.discard_if_non_finite();
    discarded |= discard_if_non_finite(gain_state_db_[static_cast<size_t>(ch)], 0.0f);
  }
  if (discarded) note_non_finite_discard();

  last_gain_db_ = largest_abs_gain;
  last_gain_reduction_db_ = block_min_gain_db;
  minimum_gain_reduction_db_ = std::min(minimum_gain_reduction_db_, block_min_gain_db);
}

void TransientShaper::reset() {
  for (auto& follower : fast_followers_) {
    follower.reset();
  }
  for (auto& follower : slow_followers_) {
    follower.reset();
  }
  std::fill(gain_state_db_.begin(), gain_state_db_.end(), 0.0f);
  for (auto& delay : lookahead_) std::fill(delay.begin(), delay.end(), 0.0f);
  std::fill(lookahead_index_.begin(), lookahead_index_.end(), 0);
  last_gain_db_ = 0.0f;
  last_gain_reduction_db_ = 0.0f;
  minimum_gain_reduction_db_ = 0.0f;
}

bool TransientShaper::apply_parameter(TransientShaperConfig& config, unsigned int param_id,
                                      float value) {
  switch (param_id) {
    case 0:
      config.attack_gain_db = value;
      break;
    case 1:
      config.sustain_gain_db = value;
      break;
    case 2:
      if (!valid_non_negative(value)) return false;
      config.fast_attack_ms = value;
      break;
    case 3:
      if (!valid_non_negative(value)) return false;
      config.fast_release_ms = value;
      break;
    case 4:
      if (!valid_non_negative(value)) return false;
      config.slow_attack_ms = value;
      break;
    case 5:
      if (!valid_non_negative(value)) return false;
      config.slow_release_ms = value;
      break;
    case 6:
      if (!valid_non_negative(value)) return false;
      config.sensitivity = value;
      break;
    case 7:
      if (!valid_max_gain_db(value)) return false;
      config.max_gain_db = value;
      break;
    case 8:
      // Recompute the cached smoother coefficient in place; preserves the
      // running gain state. RT-safe (no allocation).
      if (!valid_non_negative(value)) return false;
      config.gain_smoothing_ms = value;
      break;
    default:
      return false;
  }
  return true;
}

std::vector<rt::ParamDescriptor> TransientShaper::parameter_descriptors() const {
  return {{"attackGainDb", 0},  {"sustainGainDb", 1}, {"fastAttackMs", 2},
          {"fastReleaseMs", 3}, {"slowAttackMs", 4},  {"slowReleaseMs", 5},
          {"sensitivity", 6},   {"maxGainDb", 7},     {"gainSmoothingMs", 8}};
}

void TransientShaper::validate_config(const TransientShaperConfig& config) {
  check::finite_float(config.attack_gain_db, "attack_gain_db");
  check::finite_float(config.sustain_gain_db, "sustain_gain_db");
  check::at_least(config.fast_attack_ms, 0.0, "fast_attack_ms");
  check::at_least(config.fast_release_ms, 0.0, "fast_release_ms");
  check::at_least(config.slow_attack_ms, 0.0, "slow_attack_ms");
  check::at_least(config.slow_release_ms, 0.0, "slow_release_ms");
  check::at_least(config.sensitivity, 0.0, "sensitivity");
  check::in_range(config.max_gain_db, 0.0, kMaxFiniteGainDb, "max_gain_db");
  check::at_least(config.gain_smoothing_ms, 0.0, "gain_smoothing_ms");
  check::within(config.lookahead_ms, kLookaheadMsDomain, "lookahead_ms");
}

void TransientShaper::ensure_followers(int num_channels) {
  require_prepared_channels(
      num_channels,
      std::min({fast_followers_.size(), slow_followers_.size(), gain_state_db_.size(),
                lookahead_.size(), lookahead_index_.size()}),
      "TransientShaper");
}

void TransientShaper::update_coefficients(const TransientShaperConfig& config) {
  gain_smoothing_coeff_ = time_to_coefficient(sample_rate_, config.gain_smoothing_ms);
  for (auto& follower : fast_followers_) {
    follower.prepare(sample_rate_, config.fast_attack_ms, config.fast_release_ms);
  }
  for (auto& follower : slow_followers_) {
    follower.prepare(sample_rate_, config.slow_attack_ms, config.slow_release_ms);
  }
}

}  // namespace sonare::mastering::dynamics
