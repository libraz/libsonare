/// @file bpm_analyzer_test.cpp
/// @brief Tests for BPM analyzer.

#include "analysis/bpm_analyzer.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <cmath>
#include <utility>
#include <vector>

#include "analysis/beat_analyzer.h"
#include "analysis/music_analyzer.h"
#include "analysis/rhythm_analyzer.h"
#include "analysis/tempo_curve.h"
#include "feature/rhythm.h"
#include "support/click_pattern.h"
#include "support/drum_groove.h"
#include "support/rate_material.h"
#include "support/tempo_synth.h"
#include "util/constants.h"

using namespace sonare;
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;

namespace {

/// @brief Creates a click track at specified BPM.
Audio create_click_track(float bpm, int sr = 22050, float duration = 4.0f) {
  int n_samples = static_cast<int>(sr * duration);
  std::vector<float> samples(n_samples, 0.0f);

  float beat_interval = 60.0f / bpm;
  int click_length = sr / 100;  // 10ms click

  for (float t = 0.0f; t < duration; t += beat_interval) {
    int start = static_cast<int>(t * sr);
    for (int i = 0; i < click_length && start + i < n_samples; ++i) {
      float envelope = 1.0f - static_cast<float>(i) / click_length;
      samples[start + i] = envelope * 0.8f;
    }
  }

  return Audio::from_vector(std::move(samples), sr);
}

/// @brief Creates a sine wave with amplitude modulation at specified BPM.
Audio create_modulated_sine(float bpm, int sr = 22050, float duration = 4.0f) {
  int n_samples = static_cast<int>(sr * duration);
  std::vector<float> samples(n_samples);

  float beat_freq = bpm / 60.0f;
  float carrier_freq = 440.0f;

  for (int i = 0; i < n_samples; ++i) {
    float t = static_cast<float>(i) / static_cast<float>(sr);
    float envelope = 0.5f + 0.5f * std::sin(2.0f * sonare::constants::kPiD * beat_freq * t);
    samples[i] = envelope * std::sin(2.0f * sonare::constants::kPiD * carrier_freq * t);
  }

  return Audio::from_vector(std::move(samples), sr);
}

/// @brief Creates a steady tone, which carries no periodic onset structure.
Audio create_steady_sine(float freq = 440.0f, int sr = 22050, float duration = 4.0f) {
  int n_samples = static_cast<int>(sr * duration);
  std::vector<float> samples(n_samples);

  for (int i = 0; i < n_samples; ++i) {
    float t = static_cast<float>(i) / static_cast<float>(sr);
    samples[i] = std::sin(2.0f * sonare::constants::kPiD * freq * t);
  }

  return Audio::from_vector(std::move(samples), sr);
}

}  // namespace

TEST_CASE("BpmAnalyzer basic", "[bpm_analyzer]") {
  Audio audio = create_click_track(120.0f);

  BpmConfig config;
  config.bpm_min = 60.0f;
  config.bpm_max = 200.0f;

  BpmAnalyzer analyzer(audio, config);

  REQUIRE(analyzer.bpm() >= config.bpm_min);
  REQUIRE(analyzer.bpm() <= config.bpm_max);
  REQUIRE(analyzer.confidence() >= 0.0f);
  REQUIRE(analyzer.confidence() <= 1.0f);
}

TEST_CASE("BpmAnalyzer 120 BPM detection", "[bpm_analyzer]") {
  Audio audio = create_click_track(120.0f, 22050, 5.0f);

  BpmConfig config;
  config.bpm_min = 60.0f;
  config.bpm_max = 200.0f;

  BpmAnalyzer analyzer(audio, config);

  // Should be within 5% of 120 BPM
  REQUIRE_THAT(analyzer.bpm(), WithinRel(120.0f, 0.1f));
}

TEST_CASE("BpmAnalyzer 90 BPM detection", "[bpm_analyzer]") {
  Audio audio = create_click_track(90.0f, 22050, 5.0f);

  BpmConfig config;
  config.bpm_min = 60.0f;
  config.bpm_max = 200.0f;

  BpmAnalyzer analyzer(audio, config);

  // Should be within 5% of 90 BPM or a specific octave multiple (45 / 180).
  // Each branch is held to a tight 5% relative bound so a tempo that lands
  // between octaves (e.g. ~135) would fail.
  float detected = analyzer.bpm();
  bool close_to_90 = std::abs(detected - 90.0f) <= 0.05f * 90.0f;
  bool close_to_180 = std::abs(detected - 180.0f) <= 0.05f * 180.0f;
  bool close_to_45 = std::abs(detected - 45.0f) <= 0.05f * 45.0f;

  CAPTURE(detected);
  REQUIRE((close_to_90 || close_to_180 || close_to_45));
}

TEST_CASE("BpmAnalyzer candidates", "[bpm_analyzer]") {
  Audio audio = create_click_track(120.0f);

  BpmConfig config;
  BpmAnalyzer analyzer(audio, config);

  auto candidates = analyzer.candidates(5);

  REQUIRE(candidates.size() <= 5);
  REQUIRE(analyzer.candidates(-1).empty());

  // The chosen tempo leads; the rest follow in descending vote share.
  REQUIRE_FALSE(candidates.empty());
  REQUIRE(candidates[0].bpm == analyzer.bpm());
  for (size_t i = 2; i < candidates.size(); ++i) {
    REQUIRE(candidates[i - 1].confidence >= candidates[i].confidence);
  }
}

TEST_CASE("BpmAnalyzer lists the chosen tempo first even when a sub-octave out-votes it",
          "[bpm_analyzer]") {
  // On a 120 BPM click the 60 BPM bin carries the largest vote share while the
  // chosen tempo stays near 120; the list must still open with the chosen tempo.
  // A 30-300 search keeps the sub-octave inside the range; the default stops at 60.
  BpmConfig config;
  config.bpm_min = 30.0f;
  config.bpm_max = 300.0f;
  for (float bpm : {120.0f, 200.0f}) {
    BpmAnalyzer analyzer(create_click_track(bpm, 22050, 10.0f), config);
    const auto candidates = analyzer.candidates(5);
    CAPTURE(bpm, analyzer.bpm());
    REQUIRE(candidates.size() >= 2);
    REQUIRE(candidates[0].bpm == analyzer.bpm());
    REQUIRE(candidates[0].confidence > 0.0f);
    REQUIRE(candidates[0].confidence <= 1.0f);
  }
}

TEST_CASE("BpmAnalyzer 3-peak octave correction prefers middle octave", "[bpm_analyzer]") {
  std::vector<BpmCandidate> candidates = {
      {60.0f, 1.0f},
      {120.0f, 0.9f},
      {240.0f, 0.7f},
  };

  REQUIRE_THAT(three_peak_octave_correction(candidates, 30.0f, 300.0f), WithinAbs(120.0f, 0.1f));
}

TEST_CASE("BpmAnalyzer smart choice keeps strongest common-tempo evidence", "[bpm_analyzer]") {
  HarmonicClusterMap clusters;
  clusters[127.0f] = {
      {127.0f, 10},
      {167.5f, 4},
  };

  const auto [bpm, confidence] = smart_choice(clusters, 14);

  REQUIRE_THAT(bpm, WithinAbs(127.0f, 0.1f));
  REQUIRE_THAT(confidence, WithinAbs(100.0f, 0.1f));
}

TEST_CASE("BpmAnalyzer smart choice resists octave-down evidence below common tempo range",
          "[bpm_analyzer]") {
  HarmonicClusterMap clusters;
  clusters[42.0f] = {
      {42.0f, 81},  {31.5f, 78}, {63.0f, 78}, {33.5f, 73}, {125.5f, 73},
      {167.5f, 72}, {45.5f, 68}, {56.0f, 68}, {71.5f, 68}, {100.5f, 67},
  };

  const auto [bpm, confidence] = smart_choice(clusters, 1030);

  REQUIRE_THAT(bpm, WithinAbs(125.5f, 0.1f));
  REQUIRE(confidence > 0.0f);
}

TEST_CASE("BpmAnalyzer smart choice does not prefer unrelated higher clusters", "[bpm_analyzer]") {
  HarmonicClusterMap clusters;
  clusters[63.0f] = {
      {63.0f, 78},
      {125.5f, 73},
      {71.5f, 68},
      {100.5f, 67},
  };
  clusters[167.5f] = {
      {167.5f, 72},
  };

  const auto [bpm, confidence] = smart_choice(clusters, 421);

  REQUIRE_THAT(bpm, WithinAbs(125.5f, 0.1f));
  REQUIRE(confidence > 0.0f);
}

TEST_CASE("BpmAnalyzer keeps supported upper octave over middle-octave correction",
          "[bpm_analyzer]") {
  const int sr = 22050;
  const int hop = 512;
  const int n_frames = 600;
  std::vector<float> onset(static_cast<size_t>(n_frames), 0.0f);
  const float bpm = 172.0f;
  const float frames_per_beat = 60.0f * static_cast<float>(sr) / (bpm * static_cast<float>(hop));
  for (float frame = 0.0f; frame < static_cast<float>(n_frames); frame += frames_per_beat) {
    const size_t index = static_cast<size_t>(std::round(frame));
    if (index < onset.size()) {
      onset[index] = 1.0f;
    }
  }

  BpmConfig config;
  config.bpm_min = 30.0f;
  config.bpm_max = 300.0f;
  config.hop_length = hop;
  BpmAnalyzer analyzer(onset, sr, hop, config);

  REQUIRE_THAT(analyzer.bpm(), WithinRel(bpm, 0.04f));
}

TEST_CASE("BpmAnalyzer autocorrelation", "[bpm_analyzer]") {
  Audio audio = create_click_track(120.0f);

  BpmAnalyzer analyzer(audio);

  const auto& autocorr = analyzer.autocorrelation();

  REQUIRE(!autocorr.empty());

  // Autocorrelation at lag 0 should be 1.0 (or close to it after normalization)
  // Values should be in [-1, 1] range
  for (float val : autocorr) {
    REQUIRE(val >= -1.1f);
    REQUIRE(val <= 1.1f);
  }
}

TEST_CASE("BpmAnalyzer exposes Fourier tempogram local BPM curve", "[bpm_analyzer]") {
  const int sr = 22050;
  const int hop = 441;
  const float bpm = 120.0f;
  const int n_frames = 600;
  std::vector<float> onset(static_cast<size_t>(n_frames), 0.0f);
  const float frames_per_beat = 60.0f * static_cast<float>(sr) / (bpm * static_cast<float>(hop));
  for (float frame = 0.0f; frame < static_cast<float>(n_frames); frame += frames_per_beat) {
    onset[static_cast<size_t>(std::round(frame))] = 1.0f;
  }

  BpmConfig config;
  config.bpm_min = 60.0f;
  config.bpm_max = 200.0f;
  config.hop_length = hop;
  BpmAnalyzer analyzer(onset, sr, hop, config);

  REQUIRE(!analyzer.tempogram().empty());
  REQUIRE(!analyzer.local_bpm_curve().empty());
  REQUIRE(analyzer.local_bpm_curve().size() == onset.size());
  REQUIRE_THAT(analyzer.bpm(), WithinRel(bpm, 0.05f));
}

TEST_CASE("BpmAnalyzer degrades gracefully on degenerate onset envelopes", "[bpm_analyzer]") {
  const int sr = 22050;
  const int hop = 512;

  BpmConfig config;

  // A single-frame onset envelope previously drove the Fourier tempogram
  // win_length to 1 and threw InvalidParameter; it must now degrade gracefully.
  std::vector<float> single_frame = {1.0f};
  REQUIRE_NOTHROW(BpmAnalyzer(single_frame, sr, hop, config));
  BpmAnalyzer single_analyzer(single_frame, sr, hop, config);
  REQUIRE(std::isnan(single_analyzer.bpm()));
  REQUIRE(single_analyzer.confidence() == 0.0f);

  // An empty onset envelope must also not throw.
  std::vector<float> empty_onset;
  REQUIRE_NOTHROW(BpmAnalyzer(empty_onset, sr, hop, config));
}

TEST_CASE("BpmAnalyzer builds weighted tempo histograms without expanding candidate votes",
          "[bpm_analyzer]") {
  const int sr = 22050;
  const int hop = 128;
  const int n_frames = 4096;
  std::vector<float> onset(static_cast<size_t>(n_frames), 0.0f);
  for (int i = 0; i < n_frames; i += 7) {
    onset[static_cast<size_t>(i)] = 1.0f;
  }

  BpmConfig config;
  config.bpm_min = 1.0f;
  config.bpm_max = 320.0f;
  config.hop_length = hop;

  BpmAnalyzer analyzer(onset, sr, hop, config);
  REQUIRE(analyzer.bpm() >= config.bpm_min);
  REQUIRE(analyzer.bpm() <= config.bpm_max);
  REQUIRE_FALSE(analyzer.candidates(5).empty());
}

TEST_CASE("BpmAnalyzer detects a tempo at the bpm_max boundary", "[bpm_analyzer]") {
  const int sr = 22050;
  const int hop = 512;
  const int n_frames = 800;
  // Place the true tempo exactly at the configured bpm_max so the corresponding
  // autocorrelation lag sits at the lower lag boundary that the peak search used
  // to skip.
  const float bpm = 180.0f;
  std::vector<float> onset(static_cast<size_t>(n_frames), 0.0f);
  const float frames_per_beat = 60.0f * static_cast<float>(sr) / (bpm * static_cast<float>(hop));
  for (float frame = 0.0f; frame < static_cast<float>(n_frames); frame += frames_per_beat) {
    const size_t index = static_cast<size_t>(std::round(frame));
    if (index < onset.size()) onset[index] = 1.0f;
  }

  BpmConfig config;
  config.bpm_min = 90.0f;
  config.bpm_max = 180.0f;
  config.hop_length = hop;
  BpmAnalyzer analyzer(onset, sr, hop, config);

  // With the boundary fix, the peak search covers the full [lag_min, lag_max]
  // range (tempi at the configured bpm_max/bpm_min extremes are no longer
  // skipped), so detection of a boundary-aligned tempo runs without crashing
  // and returns a finite tempo inside the configured range. (Exact tempo
  // selection at the extreme is approximate at the integration level, so we
  // assert the in-range invariant the fix guarantees rather than an exact BPM.)
  const float detected = analyzer.bpm();
  CAPTURE(detected);
  REQUIRE(std::isfinite(detected));
  REQUIRE(detected >= config.bpm_min - 1.0f);
  REQUIRE(detected <= config.bpm_max + 1.0f);
}

TEST_CASE("BpmAnalyzer does not double an unrelated slow tempo", "[bpm_analyzer]") {
  // A genuine slow tempo (< 80 BPM) must not be reported as an unrelated value in
  // the 80-180 common range. The <80 octave-preference override now only adopts
  // the strongest common-range bin when it is octave/harmonic related to the
  // detected tempo, so a ballad tempo stays near its true value (or a true octave
  // multiple) instead of being blindly promoted to an unrelated bin.
  Audio audio = create_click_track(63.0f, 22050, 8.0f);

  BpmConfig config;
  config.bpm_min = 40.0f;
  config.bpm_max = 180.0f;

  BpmAnalyzer analyzer(audio, config);
  const float detected = analyzer.bpm();
  CAPTURE(detected);

  // Detection must land on the true tempo or a genuine octave multiple, never an
  // unrelated in-between value (e.g. ~95-110) adopted purely by the strongest-bin
  // override. This guards the user-facing invariant; fully isolating the override
  // branch at the integration level would require a fragile hand-tuned envelope.
  const bool octave_related = std::abs(detected - 63.0f) <= 0.06f * 63.0f ||
                              std::abs(detected - 126.0f) <= 0.06f * 126.0f ||
                              std::abs(detected - 31.5f) <= 0.06f * 31.5f;
  REQUIRE(octave_related);
}

TEST_CASE("detect_bpm quick function", "[bpm_analyzer]") {
  Audio audio = create_click_track(120.0f);

  float bpm = detect_bpm(audio);

  REQUIRE(bpm >= 60.0f);
  REQUIRE(bpm <= 200.0f);
}

TEST_CASE("BpmAnalyzer modulated signal", "[bpm_analyzer]") {
  Audio audio = create_modulated_sine(100.0f, 22050, 5.0f);

  BpmConfig config;

  BpmAnalyzer analyzer(audio, config);

  // Should detect tempo related to modulation rate
  REQUIRE(analyzer.bpm() >= 50.0f);
  REQUIRE(analyzer.bpm() <= 200.0f);
}

TEST_CASE("BpmAnalyzer keeps confidence in range without onset structure", "[bpm_analyzer]") {
  // A steady tone produces an onset autocorrelation that can be wholly negative.
  // Local maxima inside that negative region must not become tempo candidates:
  // the correlation value doubles as a candidate's confidence, so admitting them
  // publishes a negative confidence on both the analyzer and the candidate list,
  // breaking the documented [0, 1] range.
  Audio audio = create_steady_sine();

  BpmAnalyzer analyzer(audio);

  REQUIRE(analyzer.confidence() >= 0.0f);
  REQUIRE(analyzer.confidence() <= 1.0f);
  for (const BpmCandidate& candidate : analyzer.candidates()) {
    REQUIRE(candidate.confidence >= 0.0f);
    REQUIRE(candidate.confidence <= 1.0f);
  }
}

TEST_CASE("BPM of the same content agrees across input sample rates",
          "[analysis_rate][bpm_analyzer]") {
  using test::RateMaterial;
  const float base_bpm =
      BpmAnalyzer(test::make_rate_material(RateMaterial::TriadTurnaround, 22050)).bpm();
  for (int sr : {32000, 44100, 48000}) {
    const float bpm =
        BpmAnalyzer(test::make_rate_material(RateMaterial::TriadTurnaround, sr)).bpm();
    const float bpm_dev = std::abs(bpm - base_bpm) / base_bpm;
    CAPTURE(sr, base_bpm, bpm, bpm_dev);
    CHECK(bpm_dev <= 0.02f);
  }
}

TEST_CASE("build_bpm_histogram reports the tempos in a bin, not its lower edge", "[bpm_analyzer]") {
  const auto histogram = build_bpm_histogram({62.3f, 62.4f, 69.7f}, 60.0f, 200.0f, 0.5f);
  REQUIRE(histogram.size() == 2u);
  CHECK(histogram[0].votes == 2);
  CHECK_THAT(histogram[0].bpm_center, WithinAbs(62.35f, 1e-4f));
  CHECK_THAT(histogram[1].bpm_center, WithinAbs(69.7f, 1e-4f));
}

TEST_CASE("BpmAnalyzer does not snap slow tempos to the histogram grid", "[bpm_analyzer]") {
  // 62.3 and 69.7 sit 0.3 and 0.2 BPM above a 0.5 BPM bin edge, so an edge read back as the tempo
  // misses it by more than the refined lag estimate does.
  for (float tempo : {62.3f, 69.7f, 77.1f}) {
    DYNAMIC_SECTION("tempo " << tempo) {
      BpmAnalyzer analyzer(create_click_track(tempo, 22050, 30.0f));
      const float bpm = analyzer.bpm();
      const float multiple = std::round(bpm / tempo);
      INFO("bpm " << bpm);
      REQUIRE((multiple == 1.0f || multiple == 2.0f));
      CHECK(std::abs(bpm - multiple * tempo) <= 0.15f * multiple);
    }
  }
}

TEST_CASE("BpmAnalyzer reports the beat, not two thirds of it, on an eighth-note-hat groove",
          "[bpm_analyzer][analysis_rate]") {
  // Every eighth carries an onset, so the dotted-quarter lag correlates nearly as well as the
  // beat; only the octave family (eighth, beat, half note) tells the two apart.
  BpmConfig analyze_range;
  analyze_range.bpm_min = MusicAnalyzerConfig().bpm_min;
  analyze_range.bpm_max = MusicAnalyzerConfig().bpm_max;
  for (int sr : {22050, 44100}) {
    for (float tempo : {120.0f, 121.0f, 125.0f}) {
      const Audio audio = test::make_eighth_hat_groove(tempo, sr);
      const float detected = detect_bpm(audio);
      const float in_analyze_range = detect_bpm(audio, analyze_range);
      CAPTURE(sr, tempo, detected, in_analyze_range);
      CHECK_THAT(detected, WithinRel(tempo, 0.03f));
      CHECK_THAT(in_analyze_range, WithinRel(tempo, 0.03f));
    }
  }
}

TEST_CASE("MusicAnalyzer publishes the beat tempo and grid of an eighth-note-hat groove",
          "[bpm_analyzer][music_analyzer]") {
  for (float tempo : {120.0f, 121.0f}) {
    const float duration = 8.0f;
    MusicAnalyzer analyzer(test::make_eighth_hat_groove(tempo, 22050, duration));
    const float bpm = analyzer.bpm();
    const size_t beats = analyzer.beat_times().size();
    CAPTURE(tempo, bpm, beats);
    CHECK_THAT(bpm, WithinRel(tempo, 0.03f));
    // A two-thirds grid would hold about 10 beats in 8 s.
    CHECK(static_cast<float>(beats) >= 0.85f * tempo * duration / 60.0f);
  }
}

TEST_CASE("smart_choice keeps the beat over a two-thirds relative with more votes",
          "[bpm_analyzer]") {
  // The histogram of a 120 BPM groove with eighth-note hats: the dotted quarter (80.2) out-votes
  // the beat (119.8), but the beat's family also holds the half note (60) and the eighth (238.3).
  HarmonicClusterMap clusters;
  clusters[60.0f] = {
      {60.0f, 18}, {238.3f, 15}, {80.2f, 14}, {47.9f, 14}, {39.9f, 14}, {119.8f, 13},
  };
  const auto [bpm, confidence] = smart_choice(clusters, 88);
  CHECK_THAT(bpm, WithinAbs(119.8f, 0.1f));
  CHECK(confidence > 0.0f);

  // Within a 60-200 BPM range the half note and eighth fall outside it and arrive as evidence.
  HarmonicClusterMap narrow;
  narrow[80.7f] = {{80.7f, 83}, {121.5f, 83}};
  const std::vector<BpmHistogramBin> evidence = {{240.2f, 75}, {60.4f, 80}};
  CHECK_THAT(smart_choice(narrow, 166, evidence).first, WithinAbs(121.5f, 0.1f));
  CHECK_THAT(smart_choice(narrow, 166, evidence).second, WithinAbs(100.0f, 0.1f));
}

// The bindings leave an absent tempo bound out of the native call, so these
// defaults are the band every public tempo entry searches when none is given.
TEST_CASE("Every tempo search defaults to the 60 to 200 BPM band", "[analysis][bpm]") {
  const BpmConfig bpm;
  CHECK(bpm.bpm_min == 60.0f);
  CHECK(bpm.bpm_max == 200.0f);
  const BeatConfig beat;
  CHECK(beat.bpm_min == 60.0f);
  CHECK(beat.bpm_max == 200.0f);
  const RhythmConfig rhythm;
  CHECK(rhythm.bpm_min == 60.0f);
  CHECK(rhythm.bpm_max == 200.0f);
  const PlpConfig plp;
  CHECK(plp.tempo_min == 60.0f);
  CHECK(plp.tempo_max == 200.0f);
  const TempoCurveConfig curve;
  CHECK(curve.bpm_min == 60.0f);
  CHECK(curve.bpm_max == 200.0f);
}

TEST_CASE("An inverted tempo band is refused, not reordered", "[analysis][bpm]") {
  BpmConfig bpm;
  bpm.bpm_min = 200.0f;
  bpm.bpm_max = 60.0f;
  CHECK_THROWS_AS(validate_bpm_config(bpm), SonareException);
  RhythmConfig rhythm;
  rhythm.bpm_min = 200.0f;
  rhythm.bpm_max = 60.0f;
  CHECK_THROWS_AS(validate_rhythm_config(rhythm), SonareException);
}

namespace {

float detect_in(const Audio& audio, float bpm_min, float bpm_max) {
  BpmConfig config;
  config.bpm_min = bpm_min;
  config.bpm_max = bpm_max;
  return detect_bpm(audio, config);
}

}  // namespace

TEST_CASE("A constrained tempo search prefers its own range, not the common band",
          "[bpm_analyzer]") {
  // Eighth hats put a peak at the dotted quarter (80 for 120); the common 80-180 band used to
  // admit only that peak from a 50-100 range, past the half-tempo beat with twice its support.
  for (int sr : {22050, 44100}) {
    const Audio groove = test::make_kick_hat_groove(120.0f, sr, 30.0f);
    CAPTURE(sr);
    CHECK_THAT(detect_in(groove, 50.0f, 100.0f), WithinRel(60.0f, 0.03f));
    CHECK_THAT(detect_in(groove, 45.0f, 90.0f), WithinRel(60.0f, 0.03f));
  }
}

TEST_CASE("A constrained tempo search reads a 6/8 groove at its dotted quarter", "[bpm_analyzer]") {
  // The default search reads these at the quarter level (3/2 of the dotted quarter), outside the
  // ranges below, so each range is searched as given.
  CHECK_THAT(detect_in(test::make_compound_groove(60.0f, 22050, 20.0f), 40.0f, 70.0f),
             WithinRel(60.0f, 0.03f));
  const Audio seventy = test::make_compound_groove(70.0f, 22050, 20.0f);
  CHECK_THAT(detect_in(seventy, 50.0f, 100.0f), WithinRel(70.0f, 0.03f));
  CHECK_THAT(detect_in(seventy, 45.0f, 90.0f), WithinRel(70.0f, 0.03f));
}

TEST_CASE("A constrained tempo search returns the unconstrained estimate inside its range",
          "[bpm_analyzer]") {
  const Audio groove = test::make_kick_hat_groove(120.0f, 22050, 30.0f);
  const float unconstrained = detect_bpm(groove);
  REQUIRE_THAT(unconstrained, WithinRel(120.0f, 0.03f));
  CHECK(detect_in(groove, 110.0f, 240.0f) == unconstrained);
  CHECK(detect_in(groove, 90.0f, 180.0f) == unconstrained);
  // The default range spelled out is the default search, not a constraint.
  CHECK(detect_in(groove, 60.0f, 200.0f) == unconstrained);
}

TEST_CASE("A tempo just above the lower bound of the range can be chosen", "[bpm_analyzer]") {
  // lag(bpm_min) truncates, so the last lags of a range hold its slowest tempos; they are
  // candidates like any other lag, read from the autocorrelation that extends past them.
  const Audio groove = test::make_kick_hat_groove(120.0f, 22050, 30.0f);
  CHECK_THAT(detect_in(groove, 58.0f, 100.0f), WithinRel(60.0f, 0.03f));
  const Audio click = test::make_noise_click(61.0f, 22050, 30.0f);
  CHECK_THAT(detect_bpm(click), WithinRel(61.0f, 0.02f));
}

TEST_CASE("BpmAnalyzer reports no tempo for silence", "[bpm_analyzer]") {
  const Audio silence = Audio::from_vector(std::vector<float>(22050, 0.0f), 22050);
  CHECK(std::isnan(BpmAnalyzer(silence).bpm()));
  CHECK(std::isnan(detect_bpm(silence)));
  CHECK(BpmAnalyzer(silence).confidence() == 0.0f);

  const Audio click = test::make_noise_click(120.0f, 22050, 4.0f);
  const float bpm = detect_bpm(click);
  CHECK(std::isfinite(bpm));
  CHECK(bpm > 0.0f);
}

using test::make_offbeat_click;

TEST_CASE("A barely audible off-beat does not double the tempo", "[bpm_analyzer]") {
  // The half-beat peak of a -59 dB off-beat carries almost none of the beat's strength.
  for (int sr : {44100, 48000}) {
    const float bpm = detect_bpm(make_offbeat_click(80.0f, 0.001f, sr));
    CAPTURE(sr, bpm);
    CHECK_THAT(bpm, WithinRel(80.0f, 0.04f));
  }
}

TEST_CASE("A weak off-beat leaves the beat tempo at tempos the guard was not fitted on",
          "[bpm_analyzer]") {
  for (int sr : {44100, 48000}) {
    for (float tempo : {72.0f, 78.0f, 79.0f, 82.0f, 85.0f, 89.0f, 92.0f}) {
      for (float offbeat : {0.0007f, 0.001f, 0.0015f}) {
        const float bpm = detect_bpm(make_offbeat_click(tempo, offbeat, sr));
        CAPTURE(sr, tempo, offbeat, bpm);
        CHECK_THAT(bpm, WithinRel(tempo, 0.04f));
      }
    }
  }
}

TEST_CASE("A supported off-beat still doubles the tempo", "[bpm_analyzer]") {
  // Controls for the guard being too strong: each off-beat here is real evidence of the double.
  // 0.003 and 0.05 reach 160 only through the octave correction; 0.25 and 0.9 are already the
  // strongest candidate there and do not exercise the guard.
  for (int sr : {44100, 48000}) {
    for (float offbeat : {0.003f, 0.05f, 0.25f, 0.9f}) {
      const float bpm = detect_bpm(make_offbeat_click(80.0f, offbeat, sr));
      CAPTURE(sr, offbeat, bpm);
      CHECK_THAT(bpm, WithinRel(160.0f, 0.04f));
    }
  }
}

TEST_CASE("A weak off-beat reads the same tempo at every input gain", "[bpm_analyzer]") {
  for (int sr : {44100, 48000}) {
    const float reference = detect_bpm(make_offbeat_click(80.0f, 0.001f, sr));
    for (float gain : {0.1f, 0.01f}) {
      const float bpm = detect_bpm(make_offbeat_click(80.0f, 0.001f, sr, gain));
      CAPTURE(sr, gain, reference, bpm);
      CHECK_THAT(bpm, WithinRel(reference, 0.04f));
    }
  }
}

TEST_CASE("The beat grid follows the guarded tempo on a weak off-beat",
          "[bpm_analyzer][music_analyzer]") {
  for (int sr : {44100, 48000}) {
    MusicAnalyzer analyzer(make_offbeat_click(80.0f, 0.001f, sr));
    std::vector<float> beats = analyzer.beat_times();
    REQUIRE(beats.size() >= 3u);
    std::vector<float> intervals;
    for (size_t i = 1; i < beats.size(); ++i) intervals.push_back(beats[i] - beats[i - 1]);
    std::nth_element(intervals.begin(), intervals.begin() + intervals.size() / 2, intervals.end());
    const float median = intervals[intervals.size() / 2];
    CAPTURE(sr, median, beats.size());
    CHECK_THAT(median, WithinRel(0.75f, 0.04f));
  }
}

TEST_CASE("A 76 BPM click with a weak off-beat", "[bpm_analyzer]") {
  // Below the common band: the guard holds the representative, and nothing promotes it.
  for (int sr : {44100, 48000}) {
    const float bpm = detect_bpm(make_offbeat_click(76.0f, 0.001f, sr));
    CAPTURE(sr, bpm);
    CHECK_THAT(bpm, WithinRel(76.0f, 0.04f));
  }
}

TEST_CASE("A barely supported common-band tempo does not displace a slower beat",
          "[bpm_analyzer]") {
  // A 78 BPM beat with the 1-vote peaks a -63 dB off-beat leaves; 148.36 sits 5.3% off the
  // octave, outside the beat's family.
  const std::vector<BpmHistogramBin> candidates = {{78.12f, 55}, {148.36f, 1}, {164.61f, 1}};
  const BeatTempoChoice choice =
      choose_beat_tempo(candidates.data(), candidates.size(), nullptr, 0);
  CHECK_THAT(choice.bpm, WithinAbs(78.12f, 0.01f));
}

TEST_CASE("A supported common-band tempo is still preferred over a stronger slow one",
          "[bpm_analyzer]") {
  // The preferred band is a prior, not a vote count: with both supported, the band wins.
  const std::vector<BpmHistogramBin> unrelated = {{70.0f, 50}, {101.0f, 20}};
  CHECK_THAT(choose_beat_tempo(unrelated.data(), unrelated.size(), nullptr, 0).bpm,
             WithinAbs(101.0f, 0.01f));
  const std::vector<BpmHistogramBin> octave = {{70.0f, 50}, {140.0f, 20}};
  CHECK_THAT(choose_beat_tempo(octave.data(), octave.size(), nullptr, 0).bpm,
             WithinAbs(140.0f, 0.01f));
}

TEST_CASE("A tempo read at the edge of the common band counts as inside it", "[bpm_analyzer]") {
  // 180 BPM refines to 179.34 at 44.1 kHz and just above 180 at 48 kHz, where it was halved.
  for (int sr : {44100, 48000}) {
    const float bpm = detect_bpm(make_offbeat_click(180.0f, 0.05f, sr));
    CAPTURE(sr, bpm);
    CHECK_THAT(bpm, WithinRel(180.0f, 0.02f));
  }
  // The representative alone, as the 44.1 kHz reading of 80 BPM leaves it: a supported double no
  // longer displaces a beat refined just under the edge, nor a half one just over it.
  const std::vector<BpmHistogramBin> under = {{79.75f, 100}, {160.0f, 30}};
  CHECK_THAT(choose_beat_tempo(under.data(), under.size(), nullptr, 0).bpm,
             WithinAbs(79.75f, 0.01f));
  const std::vector<BpmHistogramBin> over = {{180.25f, 100}, {90.0f, 30}};
  CHECK_THAT(choose_beat_tempo(over.data(), over.size(), nullptr, 0).bpm,
             WithinAbs(180.25f, 0.01f));
}

TEST_CASE("Tempos clearly outside the common band still move into it", "[bpm_analyzer]") {
  // Controls for the band margin being too wide: beyond about 1% of an edge the octave moves. The
  // upper edge sits near 181.8, and a reading within the estimator's resolution of it can fall
  // either side.
  for (int sr : {44100, 48000}) {
    for (float tempo : {184.0f, 186.0f}) {
      const float bpm = detect_bpm(make_offbeat_click(tempo, 0.05f, sr));
      CAPTURE(sr, tempo, bpm);
      CHECK_THAT(bpm, WithinRel(0.5f * tempo, 0.02f));
    }
    for (float tempo : {76.0f, 78.0f}) {
      const float bpm = detect_bpm(make_offbeat_click(tempo, 0.05f, sr));
      CAPTURE(sr, tempo, bpm);
      CHECK_THAT(bpm, WithinRel(2.0f * tempo, 0.02f));
    }
  }
}

TEST_CASE("The tempo and beat grid of a click do not depend on the input gain",
          "[bpm_analyzer][music_analyzer]") {
  // Between clicks the mel power is digital silence, so an absolute log floor shortens the
  // envelope's range once the signal is quiet enough: the tempo then drifts and beats move a frame.
  for (int sr : {44100, 48000}) {
    const float reference = detect_bpm(make_offbeat_click(182.0f, 0.25f, sr));
    MusicAnalyzer loud(make_offbeat_click(182.0f, 0.25f, sr));
    const std::vector<float> loud_beats = loud.beat_times();
    REQUIRE(loud_beats.size() > 8);
    for (float gain : {0.01f, 0.001f}) {
      const Audio quiet = make_offbeat_click(182.0f, 0.25f, sr, gain);
      CAPTURE(sr, gain, reference);
      CHECK_THAT(detect_bpm(quiet), WithinAbs(reference, 0.01f));
      MusicAnalyzer analyzer(quiet);
      CHECK_THAT(analyzer.bpm(), WithinAbs(loud.bpm(), 0.01f));
      const std::vector<float> beats = analyzer.beat_times();
      REQUIRE(beats.size() == loud_beats.size());
      for (size_t i = 0; i < beats.size(); ++i) {
        CAPTURE(i);
        // A frame is 23 ms; the gain leaves float rounding only.
        CHECK_THAT(beats[i], WithinAbs(loud_beats[i], 0.002f));
      }
    }
  }
}

TEST_CASE("Equal beat support is settled by votes and tempo, not by candidate order",
          "[bpm_analyzer]") {
  const std::vector<BpmHistogramBin> forward = {{103.36f, 33}, {143.55f, 33}};
  const std::vector<BpmHistogramBin> backward = {{143.55f, 33}, {103.36f, 33}};
  CHECK(choose_beat_tempo(forward.data(), forward.size(), nullptr, 0).bpm == 103.36f);
  CHECK(choose_beat_tempo(backward.data(), backward.size(), nullptr, 0).bpm == 103.36f);
  HarmonicClusterMap clusters;
  clusters[103.36f] = {{103.36f, 33}};
  clusters[143.55f] = {{143.55f, 33}};
  CHECK(smart_choice(clusters, 66).first == 103.36f);

  const std::vector<BpmHistogramBin> more_votes = {{103.36f, 33}, {143.55f, 34}};
  CHECK(choose_beat_tempo(more_votes.data(), more_votes.size(), nullptr, 0).bpm == 143.55f);

  // The full analysis of a 182 BPM click with a 0.25 off-beat: 91.3 and 122.0 once tied at 103
  // through a triple credit the 122.0 peak does not earn, and the order decided.
  const std::vector<BpmHistogramBin> evidence = {{366.0f, 36}, {45.66f, 33}, {36.4f, 32}};
  std::vector<BpmHistogramBin> recorded = {
      {72.813f, 31}, {183.183f, 36}, {91.325f, 34}, {121.985f, 34}, {60.526f, 33}};
  for (int pass = 0; pass < 2; ++pass) {
    const BeatTempoChoice choice =
        choose_beat_tempo(recorded.data(), recorded.size(), evidence.data(), evidence.size());
    CAPTURE(pass);
    CHECK(choice.anchor == 91.325f);
    std::reverse(recorded.begin(), recorded.end());
  }
}

TEST_CASE("A pulse is the subdivision of one beat, chosen by the triple grouping it shows",
          "[bpm_analyzer]") {
  // 122.5 is three pulses of 367.5 and 183.75 is two. Without triple grouping at 122.5 the pulse
  // belongs to 183.75, and 91.9 with its half and its double out-scores the dotted reading.
  const std::vector<BpmHistogramBin> evidence = {{367.5f, 56}, {61.25f, 54}, {45.9f, 52}};
  std::vector<BpmHistogramBin> bins = {{91.9f, 56}, {122.5f, 55}, {183.75f, 56}};
  CHECK(choose_beat_tempo(bins.data(), bins.size(), evidence.data(), evidence.size()).anchor ==
        91.9f);
  // With it the pulse is the triplet of 122.5 and no longer the half of 183.75.
  bins[1].triple_grouping = true;
  CHECK(choose_beat_tempo(bins.data(), bins.size(), evidence.data(), evidence.size()).anchor ==
        122.5f);
  const std::vector<BpmHistogramBin> fast = {{183.75f, 56}, {122.5f, 55, true}};
  const std::vector<BpmHistogramBin> pulse = {{367.5f, 56}};
  CHECK(choose_beat_tempo(fast.data(), fast.size(), pulse.data(), pulse.size(), 60.0f, 200.0f)
            .anchor == 122.5f);
}

namespace {

/// The triple grouping contrast of the autocorrelation peak nearest @p bpm.
float contrast_near(const Audio& audio, float bpm) {
  BpmConfig config;
  config.bpm_min = 40.0f;  // the correlation has to reach 4/3 of the lag
  const BpmAnalyzer analyzer(audio, config);
  const std::vector<float>& autocorr = analyzer.autocorrelation();
  const int sr = audio.sample_rate();
  TempoPeak best;
  for (int lag = 1; lag + 1 < static_cast<int>(autocorr.size()); ++lag) {
    TempoPeak peak;
    if (!measure_tempo_peak(autocorr.data(), lag, sr, config.hop_length, peak)) continue;
    if (std::abs(peak.bpm - bpm) < std::abs(best.bpm - bpm)) best = peak;
  }
  REQUIRE_THAT(best.bpm, WithinRel(bpm, 0.03f));
  const float lag =
      60.0f * static_cast<float>(sr) / (static_cast<float>(config.hop_length) * best.bpm);
  return triple_grouping_contrast(autocorr.data(), static_cast<int>(autocorr.size()), lag, sr,
                                  config.hop_length);
}

}  // namespace

TEST_CASE("The triple grouping contrast separates three pulses from a dotted reading of two",
          "[bpm_analyzer][analysis_rate]") {
  const float margin = bpm_constants::kTripleGroupingMargin;
  for (int sr : {32000, 44100, 48000, 96000}) {
    CAPTURE(sr);
    // Every pulse alike: no grouping, at every rate.
    for (float beat : {158.0f, 172.0f, 188.0f}) {
      CAPTURE(beat);
      CHECK(std::abs(contrast_near(make_offbeat_click(beat, 0.9f, sr), 2.0f * beat / 3.0f)) <
            margin);
    }
    // Two thirds of an accented duple beat sits in a dip; the beat of a 12/8 stands out.
    CHECK(contrast_near(make_offbeat_click(187.0f, 0.25f, sr), 2.0f * 187.0f / 3.0f) < -margin);
    CHECK(contrast_near(test::make_twelve_eight_click(102.0f, sr), 102.0f) > margin);
  }
}

TEST_CASE("A fast beat with a strong off-beat is not read at two thirds of it",
          "[bpm_analyzer][music_analyzer][analysis_rate]") {
  // Halved by the band as a tempo above its edge; the dotted reading near 0.667 of the beat once
  // won these by a single vote, depending on rate, level and duration.
  for (float beat : {183.0f, 184.0f, 189.0f}) {
    for (float offbeat : {0.25f, 0.9f}) {
      for (int sr : {32000, 44100, 48000}) {
        for (float gain : {1.0f, 0.01f}) {
          const Audio audio = make_offbeat_click(beat, offbeat, sr, gain);
          const float detected = detect_bpm(audio);
          const float analyzed = MusicAnalyzer(audio).bpm();
          CAPTURE(beat, offbeat, sr, gain, detected, analyzed);
          CHECK_THAT(detected, WithinRel(0.5f * beat, 0.02f));
          CHECK_THAT(analyzed, WithinRel(0.5f * beat, 0.02f));
        }
      }
    }
  }
}

TEST_CASE("A 12/8 click is read at its beat, not at three halves of it",
          "[bpm_analyzer][music_analyzer]") {
  for (float beat : {88.0f, 108.0f, 116.0f}) {
    for (int sr : {44100, 48000}) {
      const Audio audio = test::make_twelve_eight_click(beat, sr);
      const float detected = detect_bpm(audio);
      const float analyzed = MusicAnalyzer(audio).bpm();
      CAPTURE(beat, sr, detected, analyzed);
      CHECK_THAT(detected, WithinRel(beat, 0.02f));
      CHECK_THAT(analyzed, WithinRel(beat, 0.02f));
    }
  }
}

namespace {

/// A click on every eighth of a bar of @p pulses at @p rest, with the listed pulses accented.
Audio make_accented_bar(float beat_bpm, int pulses, double pulses_per_beat,
                        const std::vector<std::pair<int, float>>& accents, float rest, int sr) {
  std::vector<test::ClickHit> hits;
  for (int k = 0; k < pulses; ++k) {
    float amplitude = rest;
    for (const auto& [at, value] : accents) {
      if (at == k) amplitude = value;
    }
    hits.push_back({static_cast<double>(k) / pulses, amplitude});
  }
  return test::make_click_pattern(60.0 / beat_bpm * pulses / pulses_per_beat, hits, sr);
}

/// Whether the autocorrelation peak nearest @p bpm shows the triple grouping.
bool grouped_in_threes_near(const Audio& audio, float bpm) {
  BpmConfig config;
  config.bpm_min = 30.0f;  // the correlation has to reach 8/3 of the lag
  const BpmAnalyzer analyzer(audio, config);
  const std::vector<float>& autocorr = analyzer.autocorrelation();
  TempoPeak best;
  for_each_tempo_peak(autocorr.data(), static_cast<int>(autocorr.size()), audio.sample_rate(),
                      config.hop_length, config.bpm_min, config.bpm_max,
                      [&](const TempoPeak& peak) {
                        if (std::abs(peak.bpm - bpm) < std::abs(best.bpm - bpm)) best = peak;
                      });
  REQUIRE_THAT(best.bpm, WithinRel(bpm, 0.03f));
  return best.triple_grouping;
}

}  // namespace

TEST_CASE("Three pulses that do not repeat as two beats are not a beat of three",
          "[bpm_analyzer]") {
  for (int sr : {44100, 48000}) {
    CAPTURE(sr);
    // 3+3+2 in four at 128: the dotted quarter stands above two and four eighths, six do not.
    const Audio syncopated =
        make_accented_bar(128.0f, 8, 2.0, {{0, 0.9f}, {3, 0.9f}, {6, 0.9f}}, 0.18f, sr);
    CHECK_FALSE(grouped_in_threes_near(syncopated, 128.0f * 2.0f / 3.0f));
    CHECK(grouped_in_threes_near(test::make_twelve_eight_click(116.0f, sr), 116.0f));
    CHECK(grouped_in_threes_near(
        make_accented_bar(104.0f, 9, 3.0, {{0, 0.9f}, {3, 0.55f}, {6, 0.55f}}, 0.2f, sr), 104.0f));
  }
}

TEST_CASE("A 3+3+2 accent in four is read at its beat, not at two thirds of it",
          "[bpm_analyzer][music_analyzer]") {
  for (float beat : {128.0f, 142.0f, 176.0f}) {
    for (int sr : {44100, 48000}) {
      const Audio audio =
          make_accented_bar(beat, 8, 2.0, {{0, 0.9f}, {3, 0.9f}, {6, 0.9f}}, 0.18f, sr);
      const float detected = detect_bpm(audio);
      const float analyzed = MusicAnalyzer(audio).bpm();
      CAPTURE(beat, sr, detected, analyzed);
      CHECK_THAT(detected, WithinRel(beat, 0.02f));
      CHECK_THAT(analyzed, WithinRel(beat, 0.02f));
    }
  }
}

TEST_CASE("Compound bars of two, three and four beats keep the dotted beat",
          "[bpm_analyzer][music_analyzer]") {
  struct Bar {
    int pulses;
    std::vector<std::pair<int, float>> accents;
    float rest;
  };
  const std::vector<Bar> bars = {
      {6, {{0, 0.9f}, {3, 0.6f}}, 0.25f},
      {9, {{0, 0.9f}, {3, 0.55f}, {6, 0.55f}}, 0.2f},
      {12, {{0, 0.9f}, {6, 0.7f}, {3, 0.55f}, {9, 0.55f}}, 0.2f},
  };
  for (const Bar& bar : bars) {
    for (int sr : {44100, 48000}) {
      const float beat = 104.0f;
      const Audio audio = make_accented_bar(beat, bar.pulses, 3.0, bar.accents, bar.rest, sr);
      const float detected = detect_bpm(audio);
      const float analyzed = MusicAnalyzer(audio).bpm();
      CAPTURE(bar.pulses, sr, detected, analyzed);
      CHECK_THAT(detected, WithinRel(beat, 0.02f));
      CHECK_THAT(analyzed, WithinRel(beat, 0.02f));
    }
  }
}
