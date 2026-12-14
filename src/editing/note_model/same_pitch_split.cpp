#include "editing/note_model/same_pitch_split.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

#include "util/constants.h"

namespace sonare::editing::note_model::detail {

namespace {

using constants::kTwoPiD;

/// Shortest distance from a cut to a note edge or to the previous cut, and
/// between two onset candidates counted as one.
constexpr double kEdgeSec = 0.070;

/// A level rise: RMS over 30 ms windows 35 ms after the candidate against 35 ms
/// before it, by a ratio of sqrt(2) (a 3 dB power rise).
constexpr double kRiseWindowSec = 0.030;
constexpr double kRiseOffsetSec = 0.035;
constexpr double kRiseRatio = 1.414214;

/// A harmonic-balance change: total-variation distance between the normalized
/// H1..H5 amplitudes 55..10 ms before and 20..65 ms after the candidate.
constexpr int kProfileHarmonics = 5;
constexpr double kHarmonicChangeDistance = 0.12;
/// The level after the candidate may not fall under half the level before it.
constexpr double kHarmonicLevelKeepRatio = 0.5;
/// Pitch periodicity required after (and, when not near silence, before) the
/// candidate: normalized autocorrelation at one period over 50 ms.
constexpr double kPeriodicityWindowSec = 0.050;
constexpr double kPeriodicityMinimum = 0.35;
/// A pre-window under this fraction of the post-window level is a rest, so its
/// periodicity is not asked for.
constexpr double kVoicedBeforeRatio = 0.15;

/// The valley a re-attack sits in: Hann-weighted 20 ms levels every 5 ms; the
/// minimum from 85 ms before to 35 ms after the candidate must be at or under
/// 0.8 of both the median 170..105 ms before and the maximum 45..80 ms after.
constexpr double kValleyRatio = 0.8;

/// The rest before a cut: a run of at least four 20 ms Hann levels under half
/// the median level 230..180 ms before the cut, ending within 30 ms of it. The
/// rest is at least 15 ms long.
constexpr double kRestLevelRatio = 0.5;
constexpr int kRestMinimumFrames = 4;
constexpr int kRestMinimumMs = 15;

constexpr double kLevelWindowSec = 0.020;
constexpr int kLevelHopMs = 5;
constexpr double kRmsFloor = 1.0e-6;
constexpr double kRestRmsFloor = 1.0e-8;

/// Dip-shape veto: a sinusoidal level cycle has fall, bottom, rise and top in
/// 1:2:1:2 proportion between its 25% and 75% crossings, whatever its depth or
/// pitch; a re-attack has a sharper rise, a flat rest or a long top.
constexpr int kShapeReachMs = 320;
constexpr double kShapeLowCrossing = 0.25;
constexpr double kShapeHighCrossing = 0.75;
/// Sinusoidal tremolo troughs measured within x1.28 of the ideal proportions and
/// the nearest generated re-attack x4.7 away; 1.6 sits near the tremolo side, so
/// a dip of uncertain shape is split rather than held.
constexpr double kShapeRatioLimit = 1.6;
constexpr double kShapeBottomMinimum = 0.5;

int64_t samples_of(double seconds, int sample_rate) { return std::llround(seconds * sample_rate); }

int64_t samples_of_ms(int milliseconds, int sample_rate) {
  return samples_of(static_cast<double>(milliseconds) / 1000.0, sample_rate);
}

/// Symmetric Hann of @p n points, end points zero.
std::vector<double> hann(int64_t n) {
  std::vector<double> window(static_cast<size_t>(std::max<int64_t>(n, 0)), 0.0);
  if (n < 2) return window;
  for (int64_t i = 0; i < n; ++i) {
    window[static_cast<size_t>(i)] =
        0.5 - 0.5 * std::cos(kTwoPiD * static_cast<double>(i) / static_cast<double>(n - 1));
  }
  return window;
}

/// Reads the input; every window it hands out lies inside the audio.
class Signal {
 public:
  explicit Signal(const Audio& audio)
      : data_(audio.data()), size_(static_cast<int64_t>(audio.size())), rate_(audio.sample_rate()) {
    const int64_t radius = samples_of(kLevelWindowSec / 2.0, rate_);
    level_radius_ = radius;
    const std::vector<double> taper = hann(2 * radius);
    double sum = 0.0;
    double sum_squares = 0.0;
    for (const double w : taper) {
      sum += w;
      sum_squares += w * w;
    }
    valley_weights_.resize(taper.size());
    rest_weights_.resize(taper.size());
    for (size_t i = 0; i < taper.size(); ++i) {
      valley_weights_[i] = sum > 0.0 ? taper[i] / sum : 0.0;
      rest_weights_[i] = sum_squares > 0.0 ? taper[i] * taper[i] / sum_squares : 0.0;
    }
  }

  int rate() const { return rate_; }

  bool covers(int64_t begin, int64_t end) const {
    return begin >= 0 && end <= size_ && end > begin;
  }

  /// Plain RMS of [begin, end), or a negative value when it does not fit.
  double rms(int64_t begin, int64_t end) const {
    if (!covers(begin, end)) return -1.0;
    double sum = 0.0;
    for (int64_t i = begin; i < end; ++i) {
      const double v = data_[i];
      sum += v * v;
    }
    const double value = std::sqrt(sum / static_cast<double>(end - begin));
    return std::isfinite(value) ? value : -1.0;
  }

  /// RMS over the centred 30 ms window, or negative when it does not fit.
  double rms_around(int64_t center) const {
    const int64_t half = samples_of(kRiseWindowSec / 2.0, rate_);
    return rms(center - half, center + half);
  }

  /// Hann-weighted 20 ms level centred on @p center, or negative when it does
  /// not fit. The valley weighs the squared samples by the taper, the rest
  /// search by the squared taper.
  double level(int64_t center, bool rest) const {
    const int64_t begin = center - level_radius_;
    const int64_t end = center + level_radius_;
    if (!covers(begin, end)) return -1.0;
    const std::vector<double>& weights = rest ? rest_weights_ : valley_weights_;
    double sum = 0.0;
    for (int64_t i = begin; i < end; ++i) {
      const double v = data_[i];
      sum += v * v * weights[static_cast<size_t>(i - begin)];
    }
    const double value = std::sqrt(sum);
    return std::isfinite(value) ? value : -1.0;
  }

  /// Normalized autocorrelation at one period of @p hz over 50 ms from @p begin.
  double periodicity(int64_t begin, double hz) const {
    const int64_t end = begin + samples_of(kPeriodicityWindowSec, rate_);
    if (!covers(begin, end)) return -1.0;
    const int64_t lag = std::llround(rate_ / hz);
    const int64_t n = end - begin;
    if (lag < 2 || n <= 3 * lag) return -1.0;
    double mean = 0.0;
    for (int64_t i = begin; i < end; ++i) mean += data_[i];
    mean /= static_cast<double>(n);
    double dot = 0.0;
    double left = 0.0;
    double right = 0.0;
    for (int64_t i = begin; i + lag < end; ++i) {
      const double a = data_[i] - mean;
      const double b = data_[i + lag] - mean;
      dot += a * b;
      left += a * a;
      right += b * b;
    }
    const double denominator = std::sqrt(left) * std::sqrt(right);
    if (!(denominator > 0.0)) return -1.0;
    const double value = dot / denominator;
    return std::isfinite(value) ? value : -1.0;
  }

  /// Normalized amplitudes of H1..H5 of @p hz over a Hann window on
  /// [begin, end); empty when the window does not fit or is silent.
  std::vector<double> harmonic_profile(int64_t begin, int64_t end, double hz) const {
    if (!covers(begin, end)) return {};
    const int64_t n = end - begin;
    double mean = 0.0;
    for (int64_t i = begin; i < end; ++i) mean += data_[i];
    mean /= static_cast<double>(n);
    double energy = 0.0;
    for (int64_t i = begin; i < end; ++i) energy += (data_[i] - mean) * (data_[i] - mean);
    if (!(std::sqrt(energy / static_cast<double>(n)) >= kRmsFloor)) return {};
    const std::vector<double> taper = hann(n);
    double taper_sum = 0.0;
    for (const double w : taper) taper_sum += w;
    if (!(taper_sum > 0.0)) return {};
    std::vector<double> amplitudes;
    double total = 0.0;
    for (int harmonic = 1; harmonic <= kProfileHarmonics; ++harmonic) {
      const double frequency = hz * harmonic;
      if (frequency >= 0.5 * rate_) break;
      const double step = kTwoPiD * frequency / rate_;
      double cosine = 0.0;
      double sine = 0.0;
      for (int64_t i = 0; i < n; ++i) {
        const double weighted = (data_[begin + i] - mean) * taper[static_cast<size_t>(i)];
        cosine += weighted * std::cos(step * static_cast<double>(i));
        sine += weighted * std::sin(step * static_cast<double>(i));
      }
      const double amplitude = 2.0 * std::hypot(cosine, sine) / taper_sum;
      amplitudes.push_back(amplitude);
      total += amplitude;
    }
    if (amplitudes.size() < 2 || !(total > 0.0) || !std::isfinite(total)) return {};
    for (double& amplitude : amplitudes) amplitude /= total;
    return amplitudes;
  }

 private:
  const float* data_;
  int64_t size_;
  int rate_;
  int64_t level_radius_ = 0;
  std::vector<double> valley_weights_;
  std::vector<double> rest_weights_;
};

bool has_rise(const Signal& signal, int64_t candidate) {
  const int64_t offset = samples_of(kRiseOffsetSec, signal.rate());
  const double before = signal.rms_around(candidate - offset);
  const double after = signal.rms_around(candidate + offset);
  if (before < 0.0 || after < 0.0) return false;
  return after > kRmsFloor && after > kRiseRatio * std::max(before, kRmsFloor);
}

bool has_harmonic_change(const Signal& signal, int64_t candidate, double hz) {
  const int rate = signal.rate();
  const auto at = [&](int milliseconds) { return candidate + samples_of_ms(milliseconds, rate); };
  const std::vector<double> before = signal.harmonic_profile(at(-55), at(-10), hz);
  const std::vector<double> after = signal.harmonic_profile(at(20), at(65), hz);
  const double before_rms = signal.rms_around(at(-25));
  const double after_rms = signal.rms_around(at(35));
  if (before.empty() || after.size() != before.size() || before_rms < 0.0 || after_rms < 0.0 ||
      after_rms < kHarmonicLevelKeepRatio * std::max(before_rms, kRmsFloor)) {
    return false;
  }
  if (signal.periodicity(at(30), hz) < kPeriodicityMinimum) return false;
  // A voiced pre-window must carry the same fundamental, so an unrelated
  // transient over a held tone does not split it.
  if (before_rms >= kVoicedBeforeRatio * after_rms &&
      signal.periodicity(at(-60), hz) < kPeriodicityMinimum) {
    return false;
  }
  double distance = 0.0;
  for (size_t i = 0; i < before.size(); ++i) distance += std::abs(after[i] - before[i]);
  return 0.5 * distance > kHarmonicChangeDistance;
}

bool sits_in_valley(const Signal& signal, int64_t candidate, const NoteObject& note) {
  const int rate = signal.rate();
  const auto at = [&](int milliseconds) { return candidate + samples_of_ms(milliseconds, rate); };
  if (at(-180) < note.onset_sample || at(90) > note.offset_sample) return false;
  std::vector<double> before;
  for (int ms = -170; ms <= -105; ms += kLevelHopMs) before.push_back(signal.level(at(ms), false));
  double low = std::numeric_limits<double>::infinity();
  for (int ms = -85; ms <= 35; ms += kLevelHopMs) low = std::min(low, signal.level(at(ms), false));
  double after = -1.0;
  for (int ms = 45; ms <= 80; ms += kLevelHopMs) {
    const double value = signal.level(at(ms), false);
    if (value < 0.0) return false;
    after = std::max(after, value);
  }
  if (low < 0.0 || std::any_of(before.begin(), before.end(), [](double v) { return v < 0.0; })) {
    return false;
  }
  std::sort(before.begin(), before.end());
  const size_t middle = before.size() / 2;
  const double reference =
      before.size() % 2 == 1 ? before[middle] : 0.5 * (before[middle - 1] + before[middle]);
  const double bar = std::min(reference, after);
  return bar > kRmsFloor && low <= kValleyRatio * bar;
}

/// One flank of a level dip, in milliseconds from the candidate.
struct DipFlank {
  double t25 = 0.0;
  double t75 = 0.0;
  double top = 0.0;
  bool complete = false;
};

/// Walks @p levels from the trough at @p trough by @p step (one side), keeping
/// the running crest; returns the flank's crossings and the length of the top
/// beside it, or nothing when the side is no deeper than the valley ratio.
std::optional<DipFlank> dip_flank(const std::vector<double>& ms, const std::vector<double>& levels,
                                  ptrdiff_t trough, ptrdiff_t step) {
  const auto valid = [&](ptrdiff_t i) {
    return i >= 0 && i < static_cast<ptrdiff_t>(levels.size()) &&
           levels[static_cast<size_t>(i)] >= 0.0;
  };
  const auto at = [&](ptrdiff_t i) { return levels[static_cast<size_t>(i)]; };
  const double low = at(trough);
  double crest = low;
  ptrdiff_t i = trough;
  ptrdiff_t end = -1;
  while (valid(i + step)) {
    i += step;
    crest = std::max(crest, at(i));
    if (low <= kValleyRatio * crest && at(i) < low + kShapeHighCrossing * (crest - low)) {
      end = i;
      break;
    }
  }
  if (!(low <= kValleyRatio * crest)) return std::nullopt;
  const auto time_between = [&](ptrdiff_t from, ptrdiff_t to, double bar) {
    const double a = at(from);
    const double b = at(to);
    const double fraction = b != a ? (bar - a) / (b - a) : 1.0;
    return ms[static_cast<size_t>(from)] +
           (ms[static_cast<size_t>(to)] - ms[static_cast<size_t>(from)]) * fraction;
  };
  const auto rising_crossing = [&](double bar) -> std::optional<double> {
    for (ptrdiff_t j = trough; valid(j + step); j += step) {
      if (at(j) < bar && bar <= at(j + step)) return time_between(j, j + step, bar);
    }
    return std::nullopt;
  };
  const std::optional<double> t25 = rising_crossing(low + kShapeLowCrossing * (crest - low));
  const double high = low + kShapeHighCrossing * (crest - low);
  const std::optional<double> t75 = rising_crossing(high);
  if (!t25 || !t75) return std::nullopt;
  DipFlank flank;
  flank.t25 = *t25;
  flank.t75 = *t75;
  flank.complete = end >= 0;
  const double top_end =
      flank.complete ? time_between(end - step, end, high) : ms[static_cast<size_t>(i)];
  flank.top = std::abs(top_end - flank.t75);
  return flank;
}

/// Whether the level dip at @p candidate has the proportions of one cycle of a
/// sinusoidal level modulation, so it is a held note's tremolo, not a re-attack.
/// Limit: repeats with symmetric ramps of about 0.4 of their period read as modulation.
/// Limit: a non-sinusoidal modulation (clipped, sawtooth) is not recognised by shape.
bool dip_is_sinusoidal(const Signal& signal, int64_t candidate) {
  const int rate = signal.rate();
  std::vector<double> ms;
  std::vector<double> levels;
  for (int offset = -85 - kShapeReachMs; offset <= 35 + kShapeReachMs; offset += kLevelHopMs) {
    ms.push_back(offset);
    levels.push_back(signal.level(candidate + samples_of_ms(offset, rate), false));
  }
  ptrdiff_t trough = -1;
  for (size_t i = 0; i < ms.size(); ++i) {
    if (ms[i] < -85 || ms[i] > 35 || levels[i] < 0.0) continue;
    if (trough < 0 || levels[i] < levels[static_cast<size_t>(trough)]) {
      trough = static_cast<ptrdiff_t>(i);
    }
  }
  if (trough < 0) return false;
  const std::optional<DipFlank> after = dip_flank(ms, levels, trough, 1);
  const std::optional<DipFlank> before = dip_flank(ms, levels, trough, -1);
  if (!after || !before) return false;
  const double rise = std::abs(after->t75 - after->t25);
  const double fall = std::abs(before->t75 - before->t25);
  if (!(rise > 0.0) || !(fall > 0.0)) return false;
  const double edges = rise + fall;
  const double symmetry = rise / fall;
  const double bottom = (after->t25 - before->t25) / edges;
  return symmetry >= 1.0 / kShapeRatioLimit && symmetry <= kShapeRatioLimit &&
         bottom >= kShapeBottomMinimum && bottom <= kShapeRatioLimit &&
         (after->complete || before->complete) && after->top / edges <= kShapeRatioLimit &&
         before->top / edges <= kShapeRatioLimit;
}

/// Start of the last sustained dip ending near @p cut, or -1 when there is none.
int64_t rest_start(const Signal& signal, int64_t cut, int64_t left_onset) {
  const int rate = signal.rate();
  const auto at = [&](int milliseconds) { return cut + samples_of_ms(milliseconds, rate); };
  if (at(-230) < left_onset) return -1;
  std::vector<double> reference;
  for (int ms = -230; ms <= -180; ms += kLevelHopMs) {
    const double value = signal.level(at(ms), true);
    if (value < 0.0) return -1;
    reference.push_back(value);
  }
  std::sort(reference.begin(), reference.end());
  const size_t middle = reference.size() / 2;
  const double level = reference.size() % 2 == 1
                           ? reference[middle]
                           : 0.5 * (reference[middle - 1] + reference[middle]);
  if (!(level > kRestRmsFloor)) return -1;

  std::vector<int> scan_ms;
  std::vector<bool> low;
  for (int ms = -180; ms <= 30; ms += kLevelHopMs) {
    const double value = signal.level(at(ms), true);
    if (value < 0.0) return -1;
    scan_ms.push_back(ms);
    low.push_back(value < kRestLevelRatio * level);
  }
  int chosen_start_ms = 0;
  bool found = false;
  for (size_t i = 0; i < low.size();) {
    if (!low[i]) {
      ++i;
      continue;
    }
    size_t end = i;
    while (end + 1 < low.size() && low[end + 1]) ++end;
    if (static_cast<int>(end - i + 1) >= kRestMinimumFrames && std::abs(scan_ms[end]) <= 30) {
      chosen_start_ms = scan_ms[i];
      found = true;
    }
    i = end + 1;
  }
  if (!found) return -1;
  const int64_t start = at(chosen_start_ms) - samples_of(kLevelWindowSec / 2.0, rate);
  return start < at(-180) ? -1 : start;
}

/// Onset candidates in samples, ascending, with any closer than the edge guard
/// to the one kept before it dropped.
std::vector<int64_t> candidate_samples(const MonophonicOnsetEvidence& evidence, int sample_rate) {
  std::vector<int64_t> samples;
  if (!evidence.available) return samples;
  const int64_t spacing = samples_of(kEdgeSec, sample_rate);
  for (const int frame : evidence.frames) {
    const int64_t sample = samples_of(
        static_cast<double>(frame) / monophonic_onset_detail::kFramesPerSecond, sample_rate);
    if (samples.empty() || sample - samples.back() >= spacing) samples.push_back(sample);
  }
  return samples;
}

}  // namespace

SplitNotes split_same_pitch_reattacks(const Audio& audio, const pitch_editor::F0Track& track,
                                      const NoteExtractorConfig& extractor,
                                      const MonophonicOnsetEvidence& evidence,
                                      std::vector<NoteObject> notes) {
  SplitNotes result;
  result.notes.reserve(notes.size());
  result.source.reserve(notes.size());
  const auto keep = [&](NoteObject&& note, size_t source) {
    result.notes.push_back(std::move(note));
    result.source.push_back(source);
  };

  const int rate = audio.sample_rate();
  const double samples_per_frame = track.samples_per_frame();
  const std::vector<int64_t> candidates = candidate_samples(evidence, rate);
  if (candidates.empty() || rate <= 0 || !(samples_per_frame > 0.0) ||
      !std::isfinite(samples_per_frame)) {
    for (size_t i = 0; i < notes.size(); ++i) keep(std::move(notes[i]), i);
    return result;
  }

  const Signal signal(audio);
  const int total_frames = track.n_frames();
  const int64_t edge = samples_of(kEdgeSec, rate);
  const int64_t shortest_child = std::max(
      edge, static_cast<int64_t>(
                std::ceil(static_cast<double>(extractor.segmenter.min_note_ms) * rate / 1000.0)));
  const int64_t minimum_rest = samples_of_ms(kRestMinimumMs, rate);

  for (size_t index = 0; index < notes.size(); ++index) {
    NoteObject& parent = notes[index];
    const double hz = parent.median_hz;
    if (!std::isfinite(hz) || !(hz > 0.0) || parent.frame_end > total_frames ||
        parent.frame_start < 0 || parent.frame_end <= parent.frame_start) {
      keep(std::move(parent), index);
      continue;
    }

    // Cuts in samples, each with the track frame its child starts on.
    std::vector<std::pair<int64_t, int>> cuts;
    int64_t cursor = parent.onset_sample;
    int last_frame = parent.frame_start;
    for (const int64_t candidate : candidates) {
      if (candidate - cursor < std::max(edge, shortest_child) ||
          parent.offset_sample - candidate < std::max(edge, shortest_child)) {
        continue;
      }
      if (!(has_rise(signal, candidate) || has_harmonic_change(signal, candidate, hz))) continue;
      if (!sits_in_valley(signal, candidate, parent)) continue;
      if (dip_is_sinusoidal(signal, candidate)) continue;
      const int frame =
          static_cast<int>(std::llround(static_cast<double>(candidate) / samples_per_frame));
      if (frame <= last_frame || frame >= parent.frame_end) continue;
      cuts.emplace_back(candidate, frame);
      cursor = candidate;
      last_frame = frame;
    }
    if (cuts.empty()) {
      keep(std::move(parent), index);
      continue;
    }

    std::vector<NoteObject> children;
    children.reserve(cuts.size() + 1);
    int frame_start = parent.frame_start;
    for (size_t i = 0; i <= cuts.size(); ++i) {
      const int frame_end = i < cuts.size() ? cuts[i].second : parent.frame_end;
      NoteObject child = make_note(audio, track, frame_start, frame_end, extractor);
      child.onset_sample = i == 0 ? parent.onset_sample : cuts[i - 1].first;
      child.offset_sample = i < cuts.size() ? cuts[i].first : parent.offset_sample;
      child.median_hz = parent.median_hz;
      child.median_cents = parent.median_cents;
      children.push_back(std::move(child));
      frame_start = frame_end;
    }

    for (size_t i = 0; i + 1 < children.size(); ++i) {
      NoteObject& left = children[i];
      const int64_t cut = children[i + 1].onset_sample;
      const int64_t start = rest_start(signal, cut, left.onset_sample);
      if (start < 0 || start - left.onset_sample < edge || cut - start < minimum_rest) continue;
      left.offset_sample = start;
    }
    for (NoteObject& child : children) keep(std::move(child), index);
  }
  return result;
}

}  // namespace sonare::editing::note_model::detail
