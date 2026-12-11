#include "mastering/saturation/waveshaper.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

#include "mastering/api/param_field_tables.h"
#include "mastering/common/prepare_args.h"
#include "mastering/dynamics/channel_limits.h"
#include "mastering/saturation/saturation_process.h"
#include "rt/scoped_no_denormals.h"
#include "util/constants.h"
#include "util/db.h"
#include "util/exception.h"
#include "util/numeric_validation.h"
#include "util/parameter_checks.h"

namespace sonare::mastering::saturation {

namespace check = sonare::util::check;

namespace {

using sonare::constants::kPi;

struct WaveshaperScalars {
  float drive = 0.0f;
  float output_gain = 0.0f;
  float bias = 0.0f;
  float mix = 0.0f;
  WaveshaperCurve curve = WaveshaperCurve::Tanh;
  sonare::rt::AliasingControl aliasing = sonare::rt::AliasingControl::None;
};

WaveshaperScalars make_scalars(const WaveshaperConfig& config) {
  return {db_to_linear(config.drive_db),
          db_to_linear(config.output_gain_db),
          config.bias,
          config.mix,
          config.curve,
          config.aliasing};
}

template <typename Curve>
float shape_with_scalars(float sample, const WaveshaperScalars& scalars, Curve&& curve) {
  const float driven = sample * scalars.drive + scalars.bias;
  const float wet = curve(driven) * scalars.output_gain;
  return sample * (1.0f - scalars.mix) + wet * scalars.mix;
}

template <typename Curve>
float shape_sample_with_scalars(
    float sample, int channel, const WaveshaperScalars& scalars,
    std::vector<sonare::rt::Adaa1<sonare::rt::TanhNonlinearity>>& tanh_adaa,
    std::vector<sonare::rt::Adaa1<sonare::rt::ArctanNonlinearity>>& arctan_adaa,
    sonare::rt::ParallelPaths& paths, Curve&& curve) {
  if (scalars.aliasing != sonare::rt::AliasingControl::Adaa1 ||
      scalars.curve == WaveshaperCurve::Asymmetric) {
    return shape_with_scalars(sample, scalars, std::forward<Curve>(curve));
  }

  const float driven = sample * scalars.drive + scalars.bias;
  float wet = driven;
  switch (scalars.curve) {
    case WaveshaperCurve::Tanh:
      wet = tanh_adaa[static_cast<size_t>(channel)].process(driven);
      break;
    case WaveshaperCurve::Arctan:
      wet = (2.0f / kPi) * arctan_adaa[static_cast<size_t>(channel)].process(driven);
      break;
    case WaveshaperCurve::Asymmetric:
      break;
  }
  wet *= scalars.output_gain;
  const auto ch = static_cast<size_t>(channel);
  return paths.align(0, ch, sample) * (1.0f - scalars.mix) + paths.align(1, ch, wet) * scalars.mix;
}

bool valid_mix(float v) noexcept { return v >= 0.0f && v <= 1.0f; }

}  // namespace

Waveshaper::Waveshaper(WaveshaperConfig config) : config_(config) {
  validate_config(config_);
  declare_path_latencies();
}

void Waveshaper::prepare(double sample_rate, int max_block_size) {
  // Realtime callers use the two-argument API and may switch between any supported channel
  // count without an allocation in process().
  prepare(sample_rate, max_block_size, static_cast<int>(dynamics::kRealtimePreparedChannels));
}

void Waveshaper::prepare(double sample_rate, int max_block_size, int max_channels) {
  validate_prepare_args(sample_rate, max_block_size, max_channels, "Waveshaper");
  max_block_size_ = max_block_size;
  prepared_ = true;
  // Preallocate per-channel ADAA state so process() never resizes on the audio
  // thread (matches Tube/AmpSim).
  tanh_adaa_.clear();
  tanh_adaa_.resize(static_cast<size_t>(max_channels));
  arctan_adaa_.clear();
  arctan_adaa_.resize(static_cast<size_t>(max_channels));
  // Preallocate the Oversample4x scratch, per-channel streaming state, and the
  // dry-path delay so the audio-thread process() path never allocates.
  const size_t scratch =
      static_cast<size_t>(max_block_size_) * static_cast<size_t>(kOversampleFactor);
  up_scratch_.assign(scratch, 0.0f);
  down_scratch_.assign(static_cast<size_t>(max_block_size_), 0.0f);
  oversampler_states_.resize(static_cast<size_t>(max_channels));
  for (auto& state : oversampler_states_) {
    oversampler_.prepare_streaming(&state, static_cast<size_t>(max_block_size_));
  }
  paths_.ensure_channels(static_cast<size_t>(max_channels));
  reset();
}

void Waveshaper::process(float* const* channels, int num_channels, int num_samples) {
  sonare::rt::ScopedNoDenormals guard;
  ensure_prepared(prepared_, "Waveshaper");
  if (!validate_process_buffers(channels, num_channels, num_samples)) {
    return;
  }
  ensure_state(num_channels);

  const WaveshaperScalars scalars = make_scalars(config_);
  if (config_.aliasing != sonare::rt::AliasingControl::Oversample4x) {
    detail::process_direct(channels, num_channels, num_samples, [this, &scalars](float x, int ch) {
      return shape_sample_with_scalars(
          x, ch, scalars, tanh_adaa_, arctan_adaa_, paths_,
          [curve = scalars.curve](float driven) { return apply_curve(driven, curve); });
    });
    return;
  }

  // Oversampled path: curve + drive + bias run at the oversampled rate; output gain and the
  // dry/wet mix run at the base rate after downsampling.
  detail::process_oversampled(
      channels, num_channels, num_samples, kOversampleFactor, oversampler_, oversampler_states_,
      paths_, up_scratch_, down_scratch_, scalars.mix, "Waveshaper",
      [&](float x) {
        const float driven = x * scalars.drive + scalars.bias;
        return apply_curve(driven, scalars.curve);
      },
      [output_gain = scalars.output_gain](float wet) { return wet * output_gain; });
}

void Waveshaper::reset() {
  for (auto& state : tanh_adaa_) state.reset();
  for (auto& state : arctan_adaa_) state.reset();
  for (auto& state : oversampler_states_) oversampler_.reset_streaming(&state);
  paths_.reset();
}

void Waveshaper::set_config(const WaveshaperConfig& config) {
  validate_config(config);
  rt::apply_config_diff(config_, config, [this](const rt::ConfigDiff<WaveshaperConfig>& diff) {
    declare_path_latencies();
    // The antiderivative state belongs to one curve and bias, and a different
    // aliasing path starts from silence; other scalars are derived per segment.
    if (diff.changed(&WaveshaperConfig::curve, &WaveshaperConfig::aliasing,
                     &WaveshaperConfig::bias)) {
      reset();
    }
  });
}

bool Waveshaper::set_parameter_impl(unsigned int param_id, float value) {
  switch (param_id) {
    case 0:
      if (!numeric::finite(db_to_linear(value))) return false;
      config_.drive_db = value;
      return true;
    case 1:
      if (!valid_mix(value)) return false;
      config_.mix = value;
      return true;
    case 2:
      if (!numeric::finite(db_to_linear(value))) return false;
      config_.output_gain_db = value;
      return true;
    default:
      return false;
  }
}

std::vector<rt::ParamDescriptor> Waveshaper::parameter_descriptors() const {
  return {{"driveDb", 0}, {"mix", 1}, {"outputGainDb", 2}};
}

float Waveshaper::apply_curve(float driven, WaveshaperCurve curve) {
  switch (curve) {
    case WaveshaperCurve::Tanh:
      return std::tanh(driven);
    case WaveshaperCurve::Arctan:
      return (2.0f / kPi) * std::atan(driven);
    case WaveshaperCurve::Asymmetric:
      return std::tanh(driven + 0.35f * driven * driven);
  }
  return driven;
}

void Waveshaper::validate_config(const WaveshaperConfig& config) {
  if (!numeric::finite(config.bias)) {
    throw SonareException(ErrorCode::InvalidParameter, "waveshaper bias must be finite");
  }
  check::in_range(config.mix, 0.0, 1.0, "mix");
  check::at_most(config.drive_db, sonare::kMaxFiniteGainDb, "drive_db");
  check::at_most(config.output_gain_db, sonare::kMaxFiniteGainDb, "output_gain_db");
  // ADAA1 (first-order antiderivative anti-aliasing) is only implemented for the
  // odd Tanh/Arctan curves; the Asymmetric curve has no ADAA antiderivative
  // here and there is no oversampling fallback in this processor. Rather than
  // silently degrading to direct (aliasing-prone) evaluation in release builds
  // (where the historical assert is compiled out), reject the unsupported
  // combination so callers get a clear, actionable error instead of audible
  // aliasing they cannot detect.
  if (config.curve == WaveshaperCurve::Asymmetric &&
      config.aliasing == sonare::rt::AliasingControl::Adaa1) {
    throw SonareParameterRefusal::relation(
        ErrorCode::InvalidParameter, {"aliasing", "curve"},
        std::string("{0} ") + api::detail::enum_choice_name(config.aliasing) +
            " is not supported when {1} is " + api::detail::enum_choice_name(config.curve));
  }
  // ADAA2 has no implementation here for any curve (Tanh has no closed-form
  // second antiderivative, and Arctan/Asymmetric are not wired to Adaa2
  // either). Reject rather than silently behaving like None.
  if (config.aliasing == sonare::rt::AliasingControl::Adaa2) {
    throw SonareParameterRefusal::predicate(
        ErrorCode::InvalidParameter, "aliasing",
        std::string(api::detail::enum_choice_name(config.aliasing)) + " is not supported");
  }
}

void Waveshaper::ensure_state(int num_channels) {
  require_prepared_channels(num_channels,
                            std::min({tanh_adaa_.size(), arctan_adaa_.size(),
                                      oversampler_states_.size(), paths_.num_channels()}),
                            "Waveshaper");
}

void Waveshaper::declare_path_latencies() {
  paths_.set_path_latencies_q8(
      {0, sonare::rt::aliasing_latency_samples_q8(
              config_.aliasing, oversampler_.streaming_round_trip_latency_samples())});
}

int Waveshaper::tail_samples() const noexcept {
  const float steady_wet =
      apply_curve(config_.bias, config_.curve) * db_to_linear(config_.output_gain_db);
  if (config_.mix > 0.0f && steady_wet != 0.0f) {
    return sonare::rt::TailBudget::kUnbounded;
  }

  const sonare::rt::TailBudget tail = sonare::rt::aliasing_tail(
      config_.aliasing, oversampler_.streaming_round_trip_latency_samples());
  return tail.samples();
}

int Waveshaper::latency_samples() const noexcept { return paths_.latency_samples(); }

int Waveshaper::latency_samples_q8() const noexcept { return paths_.latency_samples_q8(); }

}  // namespace sonare::mastering::saturation
