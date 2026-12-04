#include "mastering/dynamics/ducking_processor.h"

#include <algorithm>

#include "mastering/dynamics/channel_limits.h"
#include "mastering/dynamics/lookahead_validation.h"
#include "rt/scoped_no_denormals.h"
#include "util/exception.h"
#include "util/parameter_checks.h"

namespace sonare::mastering::dynamics {

namespace check = sonare::util::check;

DuckingProcessor::DuckingProcessor(DuckingConfig config)
    : config_(config), router_(to_router_config(config)) {}

void DuckingProcessor::prepare(double sample_rate, int max_block_size) {
  prepare(sample_rate, max_block_size, static_cast<int>(kRealtimePreparedChannels));
}

void DuckingProcessor::prepare(double sample_rate, int max_block_size, int max_channels) {
  if (!(sample_rate > 0.0)) {
    throw SonareException(ErrorCode::InvalidParameter, "sample_rate must be positive");
  }
  sample_rate_ = sample_rate;
  router_.prepare(sample_rate_, max_block_size, max_channels);
}

void DuckingProcessor::process(float* const* channels, int num_channels, int num_samples) {
  sonare::rt::ScopedNoDenormals guard;
  router_.run(detector_excluded_channel(num_channels), channels, num_channels, num_samples);
}

void DuckingProcessor::reset() { router_.reset(); }

int DuckingProcessor::latency_samples() const noexcept { return router_.latency_samples(); }

void DuckingProcessor::set_key_input(const float* const* channels, int num_channels,
                                     int num_samples) {
  router_.set_sidechain(channels, num_channels, num_samples);
}

void DuckingProcessor::clear_key_input() { router_.clear_sidechain(); }

void DuckingProcessor::set_config(const DuckingConfig& config) {
  // The router validates and applies first, keeping its own state; a rejection
  // leaves config_ untouched.
  router_.set_config(to_router_config(config));
  rt::apply_config_diff(config_, config, [](const rt::ConfigDiff<DuckingConfig>&) {});
}

bool DuckingProcessor::set_parameter_impl(unsigned int param_id, float value) {
  // Parameters map 1:1 to the router, whose domain checks decide acceptance;
  // config_ is only updated once the router has applied the value.
  if (!router_.set_parameter(param_id, value)) return false;
  switch (param_id) {
    case 0:
      config_.threshold_db = value;
      break;
    case 1:
      config_.ratio = value;
      break;
    case 2:
      config_.attack_ms = value;
      break;
    case 3:
      config_.release_ms = value;
      break;
    case 4:
      config_.range_db = value;
      break;
    default:
      return false;
  }
  return true;
}

std::vector<rt::ParamDescriptor> DuckingProcessor::parameter_descriptors() const {
  return {{"thresholdDb", 0}, {"ratio", 1}, {"attackMs", 2}, {"releaseMs", 3}, {"rangeDb", 4}};
}

SidechainRouterConfig DuckingProcessor::to_router_config(const DuckingConfig& config) {
  check::within(config.lookahead_ms, kLookaheadMsDomain, "lookahead_ms");
  SidechainRouterConfig router_config;
  router_config.threshold_db = config.threshold_db;
  router_config.ratio = config.ratio;
  router_config.attack_ms = config.attack_ms;
  router_config.release_ms = config.release_ms;
  router_config.range_db = config.range_db;
  router_config.lookahead_ms = config.lookahead_ms;
  return router_config;
}

}  // namespace sonare::mastering::dynamics
