#pragma once

/// @file phase_align.h
/// @brief Integer-sample stereo phase alignment delay.

#include <vector>

#include "mastering/stereo/cross_channel_delay.h"
#include "mixing/alignment_delay.h"
#include "rt/processor_base.h"
#include "rt/stage_gate.h"
#include "util/parameter_checks.h"

namespace sonare::mastering::stereo {

/// @brief Domain of @c PhaseAlignConfig::delay_samples, stated once for the core check: the
///        alignment-delay ceiling the mixer holds a channel delay to, since both size one line.
inline constexpr util::check::NumericDomain kPhaseAlignDelaySamplesDomain =
    util::check::integer_domain(0, mixing::kMaxAlignmentDelaySamples);

struct PhaseAlignConfig {
  int delay_samples = 0;
  bool delay_right = true;
  float fractional_delay_samples = 0.0f;
};

class PhaseAlign : public rt::ProcessorBase {
 public:
  explicit PhaseAlign(PhaseAlignConfig config = {});

  void prepare(double sample_rate, int max_block_size) override;
  void process(float* const* channels, int num_channels, int num_samples) override;
  void reset() override;
  int tail_samples() const noexcept override;

  void set_config(const PhaseAlignConfig& config);
  const PhaseAlignConfig& config() const { return config_; }
  static float estimate_delay_samples(const float* reference, const float* target, int num_samples,
                                      int max_abs_delay);

  // Automatable parameters (RT-safe, no allocation, no state reset):
  //   0 = fractional_delay_samples (refused unless in [0, 1); the whole-sample delay
  //       and therefore the delay-line size are unchanged, so the Lagrange
  //       interpolator simply reads the new fraction on the next sample)
  bool set_parameter_impl(unsigned int param_id, float value) override;
  // Automatable parameters: 0=fractionalDelaySamples
  std::vector<rt::ParamDescriptor> parameter_descriptors() const override;

 private:
  static void validate_config(const PhaseAlignConfig& config);
  void rebuild_delay();
  float process_delay(float input);

  PhaseAlignConfig config_{};
  CrossChannelDelay delay_;
  bool prepared_ = false;
  rt::StageGate stage_;
};

}  // namespace sonare::mastering::stereo
