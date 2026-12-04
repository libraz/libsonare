#include "analysis/onset_analyzer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "analysis/analysis_rate.h"
#include "analysis/event_time_refinement.h"
#include "core/convert.h"
#include "feature/mel_spectrogram.h"
#include "feature/onset.h"
#include "util/constants.h"
#include "util/exception.h"
#include "util/sliding_window.h"

namespace sonare {

OnsetAnalyzer::OnsetAnalyzer(const Audio& audio, const OnsetDetectConfig& config,
                             OnsetFraming framing)
    : sr_(audio.sample_rate()), hop_length_(config.hop_length), config_(config) {
  SONARE_CHECK(!audio.empty(), ErrorCode::InvalidParameter);

  // The detection pipeline detrends the onset envelope (the public feature OnsetConfig default
  // is false, to match librosa.onset.onset_strength): removing the slow baseline sharpens peak
  // picking, consistent with the bpm / beat / music / audio-profile analyzers.
  const RateWindow window = framing == OnsetFraming::kAnalysisRate
                                ? window_at_rate(config.n_fft, audio.sample_rate())
                                : RateWindow{0, config.n_fft};
  onset_strength_ = onset_strength_in_window(audio, window, config.hop_length);
  StftConfig geometry;
  geometry.n_fft = window.n_fft;
  geometry.win_length = window.win_length;
  geometry.hop_length = config.hop_length;
  onset_shift_frames_ = onset_center_shift_frames(geometry, true);

  detect_onsets();

  if (config_.backtrack) {
    backtrack_onsets();
  } else {
    refine_onset_times(audio, evidence_half_window_s(window.win_length, window.n_fft, sr_));
  }
}

OnsetAnalyzer::OnsetAnalyzer(const std::vector<float>& onset_strength, int sr, int hop_length,
                             const OnsetDetectConfig& config, int shift_frames)
    : onset_strength_(onset_strength),
      sr_(sr),
      hop_length_(hop_length),
      onset_shift_frames_(shift_frames),
      config_(config) {
  detect_onsets();

  if (config_.backtrack) {
    backtrack_onsets();
  }
}

void OnsetAnalyzer::detect_onsets() {
  onsets_.clear();

  int n_frames = static_cast<int>(onset_strength_.size());
  if (n_frames == 0) return;

  // Compute adaptive threshold if needed
  float threshold = config_.threshold;
  if (threshold <= 0.0f) {
    // Use mean + delta as threshold
    float mean = 0.0f;
    for (float val : onset_strength_) {
      mean += val;
    }
    mean /= static_cast<float>(n_frames);
    threshold = mean + config_.delta;
  }

  // Track last onset frame for wait constraint
  int last_onset_frame = -config_.wait - 1;

  // Window maxima ending at and starting from each frame; a NaN neighbour never dominates.
  const float* strength = onset_strength_.data();
  const auto ordered = [strength](std::size_t k) {
    return std::isnan(strength[k]) ? -std::numeric_limits<float>::infinity() : strength[k];
  };
  const auto frames = static_cast<std::size_t>(n_frames);
  const std::vector<float> left_max =
      config_.pre_max > 0
          ? sliding_window_max(frames, static_cast<std::size_t>(config_.pre_max) - 1, 0, ordered)
          : std::vector<float>();
  const std::vector<float> right_max =
      config_.post_max > 0
          ? sliding_window_max(frames, 0, static_cast<std::size_t>(config_.post_max) - 1, ordered)
          : std::vector<float>();
  SlidingWindowSum pre_window([strength](std::size_t k) { return strength[k]; });
  SlidingWindowSum post_window([strength](std::size_t k) { return strength[k]; });
  const auto window_mean = [](auto& window, int64_t lo, int64_t hi) {
    if (hi <= lo) return 0.0f;
    const double sum = window.sum(static_cast<std::size_t>(lo), static_cast<std::size_t>(hi));
    return static_cast<float>(sum / static_cast<double>(hi - lo));
  };

  // Peak picking with local max constraint
  for (int i = config_.pre_max; i < n_frames - config_.post_max; ++i) {
    // Check wait constraint: skip if too close to last onset
    if (i - last_onset_frame <= config_.wait) continue;

    float current = onset_strength_[i];

    // Check if above threshold
    if (current <= threshold) continue;

    // Strict on the left and non-strict on the right, so a plateau yields its first frame, as
    // librosa's peak picking (`x[i] > x[i-1] && x[i] >= x[i+1]`) does.
    const auto k = static_cast<std::size_t>(i);
    if (config_.pre_max > 0 && left_max[k - 1] >= current) continue;
    if (config_.post_max > 0 && right_max[k + 1] > current) continue;

    // Local averages before and after the peak window, from exact window sums.
    const int64_t pre_hi = static_cast<int64_t>(i) - config_.pre_max;
    const int64_t pre_lo = std::max<int64_t>(0, pre_hi - config_.pre_avg);
    const float pre_avg = window_mean(pre_window, pre_lo, pre_hi);
    const int64_t post_lo = static_cast<int64_t>(i) + config_.post_max + 1;
    const int64_t post_hi = std::min<int64_t>(n_frames, post_lo + config_.post_avg);
    const float post_avg = window_mean(post_window, post_lo, post_hi);

    // Check if significantly above local average
    float local_avg = (pre_avg + post_avg) / 2.0f;
    if (current <= local_avg + config_.delta) continue;

    onsets_.push_back({envelope_frame_time(i, onset_shift_frames_, sr_, hop_length_), current, i});
    last_onset_frame = i;
  }
}

void OnsetAnalyzer::refine_onset_times(const Audio& audio, float half_window_s) {
  if (onsets_.empty()) return;
  std::vector<float> centres;
  centres.reserve(onsets_.size());
  for (const auto& onset : onsets_) {
    centres.push_back(frames_to_time(onset.frame, sr_, hop_length_));
  }
  const std::vector<std::optional<float>> refined =
      EventTimeRefiner(audio).refine(centres, half_window_s);
  for (size_t i = 0; i < onsets_.size(); ++i) {
    if (refined[i]) onsets_[i].time = *refined[i];
  }
}

void OnsetAnalyzer::backtrack_onsets() {
  if (onset_strength_.empty() || onsets_.empty()) {
    return;
  }
  std::vector<int> frames;
  frames.reserve(onsets_.size());
  for (const auto& onset : onsets_) {
    frames.push_back(onset.frame);
  }

  // One backtracking rule for the whole project. onset_backtrack() stops by
  // comparing neighbouring envelope samples, so it is invariant to the offset
  // and scale of the envelope it is handed. That matters here because this
  // analyzer detrends (see the constructor), which subtracts the mean and
  // leaves most of the envelope negative: a stopping rule that compares a
  // sample against a *scaled* running minimum moves its threshold the wrong way
  // once that minimum is negative, and stops at the first ripple instead of the
  // attack.
  const std::vector<int> backtracked = onset_backtrack(frames, onset_strength_);

  const int max_travel = std::max(0, config_.backtrack_range);
  for (size_t i = 0; i < onsets_.size(); ++i) {
    // backtrack_range bounds how far an onset may travel; it is a limit on the
    // search, not a stopping rule of its own.
    const int limited = std::max(backtracked[i], frames[i] - max_travel);
    onsets_[i].frame = limited;
    onsets_[i].time = envelope_frame_time(limited, onset_shift_frames_, sr_, hop_length_);
  }
}

std::vector<float> OnsetAnalyzer::onset_times() const {
  std::vector<float> times;
  times.reserve(onsets_.size());
  for (const auto& onset : onsets_) {
    times.push_back(onset.time);
  }
  return times;
}

std::vector<int> OnsetAnalyzer::onset_frames() const {
  std::vector<int> frames;
  frames.reserve(onsets_.size());
  for (const auto& onset : onsets_) {
    frames.push_back(onset.frame);
  }
  return frames;
}

std::vector<float> detect_onsets(const Audio& audio, const OnsetDetectConfig& config) {
  OnsetAnalyzer analyzer(audio, config);
  return analyzer.onset_times();
}

}  // namespace sonare
