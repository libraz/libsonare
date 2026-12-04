/// @file quick_analysis.cpp
/// @brief Embind bindings for high-level analysis, detailed analysis, and acoustic APIs.

#ifdef __EMSCRIPTEN__

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

#include "analysis/analysis_json.h"
#include "analysis/chord_analyzer.h"
#include "analysis/key_analyzer.h"
#include "analysis/meter_analyzer.h"
#include "analysis/music_analyzer.h"
#include "analysis/onset_analyzer.h"
#include "c_api/sonare_c_internal.h"
#include "core/spectrum.h"
#include "util/constants.h"
#include "util/numeric_validation.h"
#include "util/zero_is_default.h"
#include "wasm/bindings/common/common.h"

namespace {

/// Appends a chord's roman numeral and harmonic function relative to the given key.
void pushRomanAndFunction(val& roman, val& functions, const Chord& chord, int key_root,
                          int key_mode) {
  roman.call<void>("push",
                   ChordAnalyzer::chord_to_roman_numeral(chord, static_cast<PitchClass>(key_root),
                                                         static_cast<Mode>(key_mode)));
  functions.call<void>("push",
                       ChordAnalyzer::chord_function(chord, static_cast<PitchClass>(key_root),
                                                     static_cast<Mode>(key_mode)));
}

std::vector<Mode> modesFromVal(val modes) {
  std::vector<Mode> out;
  if (modes.isUndefined() || modes.isNull()) {
    return out;
  }
  const int length = static_cast<int>(wasmArrayLength(modes, "modes"));
  out.reserve(static_cast<size_t>(length));
  for (int i = 0; i < length; ++i) {
    const int mode = checkedIntFromVal(modes[i], "modes");
    requireEnumOrdinal(mode, static_cast<int>(Mode::Locrian) + 1, "keyMode");
    out.push_back(static_cast<Mode>(mode));
  }
  return out;
}

// Rejects an out-of-range profile_type, mirroring the C ABI's fill_key_profile
// (core_common.cpp), which returns false — rejecting — on an unmapped
// SonareKeyProfileType instead of silently falling back to a default profile.
KeyProfileType keyProfileFromInt(int profile_type) {
  switch (profile_type) {
    case 0:
      return KeyProfileType::KrumhanslSchmuckler;
    case 1:
      return KeyProfileType::Temperley;
    case 2:
      return KeyProfileType::Shaath;
    case 3:
      return KeyProfileType::FaraldoEDMT;
    case 4:
      return KeyProfileType::FaraldoEDMA;
    case 5:
      return KeyProfileType::FaraldoEDMM;
    case 6:
      return KeyProfileType::BellmanBudge;
    default:
      throw WasmRangeError("invalid key profile");
  }
}

// Rejects an out-of-range chroma_method, mirroring the C ABI (only 0 = STFT,
// 1 = NNLS and 2 = CQT are defined) instead of silently mapping other values.
void validateChromaMethod(int chroma_method) {
  if (chroma_method < 0 || chroma_method > 2) {
    throw WasmRangeError("invalid chromaMethod (expected 0 = STFT, 1 = NNLS or 2 = CQT)");
  }
}

// Rejects an out-of-range key root / mode, mirroring the C ABI's range checks
// (PitchClass::C..B = [0, 11], Mode::Major..Locrian = [0, 6]) instead of
// silently clamping garbage to C / Major via static_cast.
void validateKey(int key_root, int key_mode) {
  if (key_root < static_cast<int>(PitchClass::C) || key_root > static_cast<int>(PitchClass::B) ||
      key_mode < static_cast<int>(Mode::Major) || key_mode > static_cast<int>(Mode::Locrian)) {
    throw WasmRangeError("invalid key root or mode");
  }
}

val chordToVal(const Chord& chord_result) {
  val chord = val::object();
  chord.set("root", static_cast<int>(chord_result.root));
  chord.set("bass", static_cast<int>(chord_result.bass));
  chord.set("quality", static_cast<int>(chord_result.quality));
  chord.set("startSec", chord_result.start);
  chord.set("endSec", chord_result.end);
  chord.set("durationSec", chord_result.end - chord_result.start);
  chord.set("confidence", chord_result.confidence);
  chord.set("name", chord_result.to_string());
  return chord;
}

val chordsToVal(const std::vector<Chord>& chord_results) {
  val chords = val::array();
  for (size_t i = 0; i < chord_results.size(); ++i) {
    chords.call<void>("push", chordToVal(chord_results[i]));
  }
  return chords;
}

val timeSignatureToVal(const TimeSignature& time_signature) {
  val out = val::object();
  out.set("numerator", time_signature.numerator);
  out.set("denominator", time_signature.denominator);
  out.set("confidence", time_signature.confidence);
  return out;
}

// Emits a float series as a plain JS number array rather than a Float32Array.
// The analysis and meter results are field-for-field mirrors of
// analysis_result_to_json / meter_result_to_json, which serialize these as JSON
// number arrays, and the cross-surface field-set test compares the two.
val numberArrayFromVector(const std::vector<float>& values) {
  val out = val::array();
  for (float value : values) {
    out.call<void>("push", value);
  }
  return out;
}

val booleanArrayFromVector(const std::vector<uint8_t>& values) {
  val out = val::array();
  for (uint8_t value : values) {
    out.call<void>("push", value != 0);
  }
  return out;
}

val numberArrayFromVector(const std::vector<int>& values) {
  val out = val::array();
  for (int value : values) {
    out.call<void>("push", value);
  }
  return out;
}

}  // namespace

/// @brief Converts AnalysisResult to JavaScript object.
/// @param result Analysis result
/// @return JavaScript object with all analysis data
val analysisResultToVal(const AnalysisResult& result) {
  val out = val::object();

  // BPM
  setMeasured(out, "bpm", result.bpm);
  out.set("bpmConfidence", result.bpm_confidence);
  val bpmCandidates = val::array();
  for (const auto& candidate : result.bpm_candidates) {
    val value = val::object();
    value.set("bpm", candidate.value);
    value.set("confidence", candidate.confidence);
    switch (candidate.relation) {
      case BpmCandidateRelation::Primary:
        value.set("relation", "primary");
        break;
      case BpmCandidateRelation::Half:
        value.set("relation", "half");
        break;
      case BpmCandidateRelation::Double:
        value.set("relation", "double");
        break;
      case BpmCandidateRelation::Other:
        value.set("relation", "other");
        break;
    }
    bpmCandidates.call<void>("push", value);
  }
  out.set("bpmCandidates", bpmCandidates);

  // Key
  out.set("key", keyToVal(result.key));

  // Time signature
  out.set("timeSignature", timeSignatureToVal(result.time_signature));
  val timeSignatureCandidates = val::array();
  for (const auto& candidate : result.time_signature_candidates) {
    timeSignatureCandidates.call<void>("push", timeSignatureToVal(candidate));
  }
  out.set("timeSignatureCandidates", timeSignatureCandidates);

  // Beats
  val beats = val::array();
  for (size_t i = 0; i < result.beats.size(); ++i) {
    val beat = val::object();
    beat.set("timeSec", result.beats[i].time);
    beat.set("strength", result.beats[i].strength);
    beats.call<void>("push", beat);
  }
  out.set("beats", beats);

  // Downbeats as the beat records they index, plus the meter phase they start from.
  // Field names and order mirror analysis_result_to_json /
  // analysis_result_schema_paths, which the cross-surface field-set test
  // compares this object against.
  val downbeats = val::array();
  for (int index : result.downbeat_indices) {
    downbeats.call<void>("push", beats[static_cast<unsigned>(index)]);
  }
  out.set("downbeats", downbeats);
  out.set("downbeatPhase", result.downbeat_phase);

  // Beat-level evidence used by meter estimation.
  val beatObservations = val::object();
  beatObservations.set("accent", numberArrayFromVector(result.beat_observations.accent));
  beatObservations.set("hasAttack", booleanArrayFromVector(result.beat_observations.has_attack));
  beatObservations.set("lowFrequencyEnergy",
                       numberArrayFromVector(result.beat_observations.low_frequency_energy));
  beatObservations.set("subdivisionAccent",
                       numberArrayFromVector(result.beat_observations.subdivision_accent));
  beatObservations.set("chordChange", numberArrayFromVector(result.beat_observations.chord_change));
  out.set("beatObservations", beatObservations);
  // Beat-indexed like the streams above, and likewise empty rather than absent
  // when it was not produced — here because the caller did not ask for it.
  out.set("beatLocalBpm", numberArrayFromVector(result.beat_local_bpm));

  // Chords
  // Mirrors analysis_result_to_json: analyze's chords carry a romanNumeral, "" for N.C.
  val chords = chordsToVal(result.chords);
  for (size_t i = 0; i < result.chords.size(); ++i) {
    chords[i].set("romanNumeral", i < result.chord_roman_numerals.size()
                                      ? result.chord_roman_numerals[i]
                                      : std::string());
  }
  out.set("chords", chords);

  // Sections
  val sections = val::array();
  for (size_t i = 0; i < result.sections.size(); ++i) {
    val section = val::object();
    section.set("type", static_cast<int>(result.sections[i].type));
    section.set("startSec", result.sections[i].start);
    section.set("endSec", result.sections[i].end);
    section.set("energyLevel", result.sections[i].energy_level);
    section.set("confidence", result.sections[i].confidence);
    section.set("group", result.sections[i].group);
    section.set("name", result.sections[i].type_string());
    sections.call<void>("push", section);
  }
  out.set("sections", sections);

  // Timbre
  val timbre = val::object();
  setMeasured(timbre, "brightness", result.timbre.brightness);
  setMeasured(timbre, "warmth", result.timbre.warmth);
  setMeasured(timbre, "density", result.timbre.density);
  setMeasured(timbre, "roughness", result.timbre.roughness);
  setMeasured(timbre, "complexity", result.timbre.complexity);
  out.set("timbre", timbre);

  // Dynamics. Field order mirrors analysis_result_to_json /
  // analysis_result_schema_paths (crestFactor before loudnessRangeLu) so the two
  // hand-maintained serializers read identically; both are anchored to the same
  // canonical schema by the cross-surface field-set tests.
  val dynamics = val::object();
  setMeasured(dynamics, "dynamicRangeDb", result.dynamics.dynamic_range_db);
  setMeasured(dynamics, "peakDb", result.dynamics.peak_db);
  setMeasured(dynamics, "rmsDb", result.dynamics.rms_db);
  setMeasured(dynamics, "crestFactor", result.dynamics.crest_factor);
  setMeasured(dynamics, "loudnessRangeLu", result.dynamics.loudness_range_lu);
  dynamics.set("isCompressed", result.dynamics.is_compressed);
  out.set("dynamics", dynamics);

  // Rhythm
  val rhythm = val::object();
  setMeasured(rhythm, "syncopation", result.rhythm.syncopation);
  rhythm.set("grooveType", result.rhythm.groove_type);
  setMeasured(rhythm, "patternRegularity", result.rhythm.pattern_regularity);
  setMeasured(rhythm, "tempoStability", result.rhythm.tempo_stability);
  rhythm.set("timeSignature", timeSignatureToVal(result.rhythm.time_signature));
  out.set("rhythm", rhythm);

  // Melody
  val melody = val::object();
  setMeasured(melody, "pitchRangeOctaves", result.melody.pitch_range_octaves);
  setMeasured(melody, "pitchStability", result.melody.pitch_stability);
  setMeasured(melody, "meanFrequencyHz", result.melody.mean_frequency);
  setMeasured(melody, "vibratoRateHz", result.melody.vibrato_rate);
  val melodyPitches = val::array();
  for (size_t i = 0; i < result.melody.pitches.size(); ++i) {
    val pitch = val::object();
    pitch.set("timeSec", result.melody.pitches[i].time);
    // An unvoiced point has no frequency; the key is left out.
    if (result.melody.pitches[i].frequency > 0.0f) {
      pitch.set("frequencyHz", result.melody.pitches[i].frequency);
    }
    pitch.set("confidence", result.melody.pitches[i].confidence);
    melodyPitches.call<void>("push", pitch);
  }
  melody.set("pitches", melodyPitches);
  out.set("melody", melody);

  // Form
  out.set("form", result.form);
  out.set("tuningCents", result.tuning * sonare::constants::kCentsPerSemitone);

  return out;
}

// ============================================================================
// Quick API (high-level)
// ============================================================================

val js_detect_bpm(val samples, const val& sample_rate_val, const val& bpm_min_val,
                  const val& bpm_max_val) {
  const int sample_rate = sampleRateFromVal(sample_rate_val);
  BpmConfig config;
  if (const auto v = optionalNumber(bpm_min_val, "bpmMin")) config.bpm_min = *v;
  if (const auto v = optionalNumber(bpm_max_val, "bpmMax")) config.bpm_max = *v;
  validate_bpm_config(config);
  Audio audio = loadValidatedAudio("samples", samples, sample_rate);
  const float bpm = quick::detect_bpm(audio.data(), audio.size(), sample_rate, config);
  // No tempo found (silence) is undefined, not NaN.
  return std::isnan(bpm) ? val::undefined() : val(bpm);
}

val js_detect_key(val samples, const val& sample_rate_val) {
  const int sample_rate = sampleRateFromVal(sample_rate_val);
  Audio audio = loadValidatedAudio("samples", samples, sample_rate);
  Key key = quick::detect_key(audio.data(), audio.size(), sample_rate);

  return keyToVal(key);
}

namespace {

// A `tuningCents` value: cents from concert A440, or the string "auto" to measure it from the
// audio. The core holds it as a semitone fraction.
struct TuningArg {
  float tuning_cents = 0.0f;
  bool measure = true;

  // The core's form: unset measures.
  std::optional<float> value() const {
    return measure ? std::nullopt
                   : std::optional<float>(tuning_cents / sonare::constants::kCentsPerSemitone);
  }
};

TuningArg tuningFromVal(const val& value, const char* key) {
  TuningArg out;
  if (value.isString()) {
    if (stringFromVal(value, key) != "auto") {
      throw WasmTypeError(std::string(key) + " must be a number or 'auto'");
    }
    return out;
  }
  out.tuning_cents = checkedFloatFromVal(value, key);
  constexpr float kMaxTuningCents = 50.0f;
  if (!std::isfinite(out.tuning_cents) || out.tuning_cents < -kMaxTuningCents ||
      out.tuning_cents >= kMaxTuningCents) {
    throw WasmRangeError(std::string(key) + " must be finite and in [-50, 50)");
  }
  out.measure = false;
  return out;
}

KeyConfig makeKeyConfig(int n_fft, int hop_length, bool use_hpss, bool loudness_weighted,
                        float high_pass_hz, val modes, int profile_type,
                        const std::string& genre_hint) {
  KeyConfig config;
  config.n_fft = n_fft;
  config.hop_length = hop_length;
  config.use_hpss = use_hpss;
  config.loudness_weighted = loudness_weighted;
  config.high_pass_hz = high_pass_hz;
  config.modes = modesFromVal(modes);
  if (profile_type >= 0) {
    config.profile_type = keyProfileFromInt(profile_type);
  }
  if (!genre_hint.empty()) {
    config.genre_hint = genre_hint;
  }
  validate_key_config(config);
  return config;
}

// The key-detection members a caller spells differently from camel_path of the core name.
constexpr std::array<sonare::util::check::MemberKey, 2> kKeyDetectionKeys{
    {{"high_pass_hz", "chromaHighPassHz"}, {"tuning", "tuningCents"}}};

/// Runs @p call with the core's key-detection refusals respelled to the caller's keys.
template <typename Call>
auto withKeyDetectionKeys(Call&& call) -> decltype(call()) {
  return sonare::util::check::with_camel_paths(std::forward<Call>(call), kKeyDetectionKeys);
}

struct KeyDetectionInput {
  Audio audio;
  KeyConfig config;
  int sample_rate;
};

/// Reads the shared key-detection arguments in their documented order and loads the audio.
KeyDetectionInput loadKeyDetectionInput(val samples, const val& sample_rate_val,
                                        const val& n_fft_val, const val& hop_length_val,
                                        bool use_hpss, bool loudness_weighted,
                                        const val& high_pass_hz_val, val modes,
                                        const val& profile_type_val, const std::string& genre_hint,
                                        const val& tuning_val) {
  const int sample_rate = sampleRateFromVal(sample_rate_val);
  const int n_fft = formedIntFromVal(n_fft_val, "nFft", kStftNFftDomain, IntegerForm::Even);
  const int hop_length = domainNumberFromVal<int>(hop_length_val, "hopLength", kKeyHopLengthDomain);
  const int profile_type = checkedIntFromVal(profile_type_val, "profileType");
  const float high_pass_hz = checkedFloatFromVal(high_pass_hz_val, "chromaHighPassHz");
  Audio audio = loadValidatedAudio("samples", samples, sample_rate);
  KeyConfig config = withKeyDetectionKeys([&] {
    return makeKeyConfig(n_fft, hop_length, use_hpss, loudness_weighted, high_pass_hz, modes,
                         profile_type, genre_hint);
  });
  config.tuning = tuningFromVal(tuning_val, "tuningCents").value();
  return {std::move(audio), std::move(config), sample_rate};
}

}  // namespace

val js_detect_key_with_options(val samples, const val& sample_rate_val, const val& n_fft_val,
                               const val& hop_length_val, bool use_hpss, bool loudness_weighted,
                               const val& high_pass_hz_val, val modes, const val& profile_type_val,
                               std::string genre_hint, const val& tuning_val) {
  KeyDetectionInput in = loadKeyDetectionInput(samples, sample_rate_val, n_fft_val, hop_length_val,
                                               use_hpss, loudness_weighted, high_pass_hz_val, modes,
                                               profile_type_val, genre_hint, tuning_val);
  float tuning_used = 0.0f;
  const Key key = withKeyDetectionKeys([&] {
    return quick::detect_key(in.audio.data(), in.audio.size(), in.sample_rate, in.config,
                             &tuning_used);
  });

  val result = keyToVal(key);
  result.set("tuningCents", tuning_used * sonare::constants::kCentsPerSemitone);
  return result;
}

val js_detect_key_candidates(val samples, const val& sample_rate_val, const val& n_fft_val,
                             const val& hop_length_val, bool use_hpss, bool loudness_weighted,
                             const val& high_pass_hz_val, val modes, const val& profile_type_val,
                             std::string genre_hint, const val& tuning_val) {
  KeyDetectionInput in = loadKeyDetectionInput(samples, sample_rate_val, n_fft_val, hop_length_val,
                                               use_hpss, loudness_weighted, high_pass_hz_val, modes,
                                               profile_type_val, genre_hint, tuning_val);
  const auto candidates = withKeyDetectionKeys([&] {
    return quick::detect_key_candidates(in.audio.data(), in.audio.size(), in.sample_rate,
                                        in.config);
  });
  val out = val::array();
  for (size_t i = 0; i < candidates.size(); ++i) {
    val candidate = val::object();
    candidate.set("key", keyToVal(candidates[i].key));
    candidate.set("correlation", candidates[i].correlation);
    out.call<void>("push", candidate);
  }
  return out;
}

val js_detect_onsets(val samples, const val& sample_rate_val, val options) {
  const int sample_rate = sampleRateFromVal(sample_rate_val);
  Audio audio = loadValidatedAudio("samples", samples, sample_rate);
  OnsetDetectConfig config;
  config.n_fft = intProperty(options, "nFft", config.n_fft);
  config.hop_length = intProperty(options, "hopLength", config.hop_length);
  if (hasProperty(options, "threshold")) {
    config.threshold = floatProperty(options, "threshold", config.threshold);
    util::check::greater_than(config.threshold, 0.0, "threshold");
  }
  // intProperty refuses a wrong-typed value: the peak-picking windows have no "unspecified"
  // spelling, matching the addon's IntProperty on the same six keys.
  config.pre_max = intProperty(options, "preMax", config.pre_max);
  config.post_max = intProperty(options, "postMax", config.post_max);
  config.pre_avg = intProperty(options, "preAvg", config.pre_avg);
  config.post_avg = intProperty(options, "postAvg", config.post_avg);
  config.delta = floatProperty(options, "delta", config.delta);
  config.wait = intProperty(options, "wait", config.wait);
  config.backtrack = boolProperty(options, "backtrack", config.backtrack);
  config.backtrack_range = intProperty(options, "backtrackRange", config.backtrack_range);
  validate_onset_detect_config(config, kOnsetDetectJsFieldNames);
  // Through quick:: for the same reason the C ABI does: the peak-picking fields
  // are frame counts, and a frame is hop_length over the rate in force.
  std::vector<float> onsets =
      quick::detect_onsets(audio.data(), audio.size(), audio.sample_rate(), config);
  return vectorToFloat32Array(onsets);
}

val js_detect_beats(val samples, const val& sample_rate_val, const val& bpm_min_val,
                    const val& bpm_max_val) {
  const int sample_rate = sampleRateFromVal(sample_rate_val);
  BpmConfig tempo;
  if (const auto v = optionalNumber(bpm_min_val, "bpmMin")) tempo.bpm_min = *v;
  if (const auto v = optionalNumber(bpm_max_val, "bpmMax")) tempo.bpm_max = *v;
  validate_bpm_config(tempo);
  BeatConfig config;
  config.bpm_min = tempo.bpm_min;
  config.bpm_max = tempo.bpm_max;
  Audio audio = loadValidatedAudio("samples", samples, sample_rate);
  std::vector<float> beats = quick::detect_beats(audio.data(), audio.size(), sample_rate, config);
  return vectorToFloat32Array(beats);
}

val js_detect_downbeats(val samples, const val& sample_rate_val) {
  const int sample_rate = sampleRateFromVal(sample_rate_val);
  Audio audio = loadValidatedAudio("samples", samples, sample_rate);
  std::vector<float> downbeats = quick::detect_downbeats(audio.data(), audio.size(), sample_rate);
  return vectorToFloat32Array(downbeats);
}

// Builds the chord config both chord entry points share. Called after the
// audio is loaded, so the tuning check keeps its place in the error order.
static ChordConfig makeChordConfig(float min_duration, float smoothing_window, float threshold,
                                   bool use_triads_only, int n_fft, int hop_length,
                                   bool use_beat_sync, bool use_hmm, int hmm_beam_width,
                                   bool use_key_context, int key_root, int key_mode,
                                   bool detect_inversions, int chroma_method,
                                   const val& tuning_val) {
  const TuningArg tuning = tuningFromVal(tuning_val, "tuningCents");
  ChordConfig config;
  config.min_duration = min_duration;
  config.smoothing_window = smoothing_window;
  config.threshold = threshold;
  config.use_triads_only = use_triads_only;
  config.n_fft = n_fft;
  config.hop_length = hop_length;
  config.use_beat_sync = use_beat_sync;
  config.use_hmm = use_hmm;
  config.hmm_beam_width = hmm_beam_width;
  config.use_key_context = use_key_context;
  config.key_root = static_cast<PitchClass>(key_root);
  config.key_mode = static_cast<Mode>(key_mode);
  config.detect_inversions = detect_inversions;
  switch (chroma_method) {
    case 1:
      config.chroma_method = ChromaMethod::NNLS;
      break;
    case 2:
      config.chroma_method = ChromaMethod::CQT;
      break;
    default:
      config.chroma_method = ChromaMethod::STFT;
      break;
  }
  config.tuning = tuning.value();
  // The core refuses these members under its own names; the facade keys carry the unit.
  static const std::array<sonare_c_detail::CName, 2> kFacadeNames{
      {{"min_duration", "min_duration_sec"}, {"smoothing_window", "smoothing_window_sec"}}};
  sonare_c_detail::with_c_names(kFacadeNames, [&] { validate_chord_config(config); });
  return config;
}

val js_detect_chords(val samples, const val& sample_rate_val, const val& min_duration_val,
                     const val& smoothing_window_val, const val& threshold_val,
                     bool use_triads_only, const val& n_fft_val, const val& hop_length_val,
                     bool use_beat_sync, bool use_hmm, const val& hmm_beam_width_val,
                     bool use_key_context, const val& key_root_val, const val& key_mode_val,
                     bool detect_inversions, const val& chroma_method_val, const val& tuning_val) {
  const int sample_rate = sampleRateFromVal(sample_rate_val);
  const int n_fft = formedIntFromVal(n_fft_val, "nFft", kStftNFftDomain, IntegerForm::Even);
  const int hop_length =
      domainNumberFromVal<int>(hop_length_val, "hopLength", kChordHopLengthDomain);
  const int hmm_beam_width =
      domainNumberFromVal<int>(hmm_beam_width_val, "hmmBeamWidth", kChordBeamWidthDomain);
  const int key_root = checkedIntFromVal(key_root_val, "keyRoot");
  const int key_mode = checkedIntFromVal(key_mode_val, "keyMode");
  const int chroma_method = checkedIntFromVal(chroma_method_val, "chromaMethod");
  const float min_duration = checkedFloatFromVal(min_duration_val, "minDurationSec");
  const float smoothing_window = checkedFloatFromVal(smoothing_window_val, "smoothingWindowSec");
  const float threshold = checkedFloatFromVal(threshold_val, "threshold");

  // Reject out-of-range enum-like fields up front, matching the C ABI's
  // sonare_detect_chords: chroma_method must be 0/1, and when key context is
  // enabled the key root/mode must be in range (otherwise they are unused).
  validateChromaMethod(chroma_method);
  if (use_key_context) {
    validateKey(key_root, key_mode);
  }

  Audio audio = loadValidatedAudio("samples", samples, sample_rate);

  const ChordConfig config =
      makeChordConfig(min_duration, smoothing_window, threshold, use_triads_only, n_fft, hop_length,
                      use_beat_sync, use_hmm, hmm_beam_width, use_key_context, key_root, key_mode,
                      detect_inversions, chroma_method, tuning_val);

  const ChordAnalyzer analyzer(audio, config);
  val result = val::object();
  result.set("chords", chordsToVal(analyzer.chords()));
  result.set("tuningCents", analyzer.tuning() * sonare::constants::kCentsPerSemitone);
  return result;
}

val js_chord_functional_analysis(val samples, const val& key_root_val, const val& key_mode_val,
                                 const val& sample_rate_val, const val& min_duration_val,
                                 const val& smoothing_window_val, const val& threshold_val,
                                 bool use_triads_only, const val& n_fft_val,
                                 const val& hop_length_val, bool use_beat_sync, bool use_hmm,
                                 const val& hmm_beam_width_val, bool use_key_context,
                                 bool detect_inversions, const val& chroma_method_val,
                                 const val& tuning_val) {
  const int key_root = checkedIntFromVal(key_root_val, "keyRoot");
  const int key_mode = checkedIntFromVal(key_mode_val, "keyMode");
  const int sample_rate = sampleRateFromVal(sample_rate_val);
  const int n_fft = formedIntFromVal(n_fft_val, "nFft", kStftNFftDomain, IntegerForm::Even);
  const int hop_length =
      domainNumberFromVal<int>(hop_length_val, "hopLength", kChordHopLengthDomain);
  const int hmm_beam_width =
      domainNumberFromVal<int>(hmm_beam_width_val, "hmmBeamWidth", kChordBeamWidthDomain);
  const int chroma_method = checkedIntFromVal(chroma_method_val, "chromaMethod");
  const float min_duration = checkedFloatFromVal(min_duration_val, "minDurationSec");
  const float smoothing_window = checkedFloatFromVal(smoothing_window_val, "smoothingWindowSec");
  const float threshold = checkedFloatFromVal(threshold_val, "threshold");

  // Mirror the C ABI's sonare_chord_functional_analysis: chroma_method must be
  // 0/1, and key_root/key_mode are range-checked unconditionally because they
  // both drive the Roman-numeral labelling and (when use_key_context is set)
  // the chord-detection key context, which share the same parameters here.
  validateChromaMethod(chroma_method);
  validateKey(key_root, key_mode);

  Audio audio = loadValidatedAudio("samples", samples, sample_rate);

  const ChordConfig config =
      makeChordConfig(min_duration, smoothing_window, threshold, use_triads_only, n_fft, hop_length,
                      use_beat_sync, use_hmm, hmm_beam_width, use_key_context, key_root, key_mode,
                      detect_inversions, chroma_method, tuning_val);

  const ChordAnalyzer analyzer(audio, config);
  val roman = val::array();
  val functions = val::array();
  for (const Chord& chord : analyzer.chords()) {
    pushRomanAndFunction(roman, functions, chord, key_root, key_mode);
  }
  val out = val::object();
  out.set("chords", chordsToVal(analyzer.chords()));
  out.set("tuningCents", analyzer.tuning() * sonare::constants::kCentsPerSemitone);
  out.set("roman", roman);
  out.set("functions", functions);
  return out;
}

// Reads an optional JS number into a floating-point config field. Field ranges
// stay with the core validators; what this owns is the narrowing, so a
// non-finite or out-of-range Number never reaches a static_cast. An undefined or
// null value leaves the core default in place. Integer members read through the
// domain readers instead, which refuse a fraction rather than rounding it.
template <typename Field>
void setNumberOption(const val& options, const char* key, Field* field) {
  static_assert(std::is_floating_point_v<Field>, "integer members read through a domain reader");
  const val value = options[key];
  if (value.isUndefined() || value.isNull()) return;
  Field converted{};
  if (!sonare::numeric::checked_float_cast(numberFromVal(value, key), &converted)) {
    throw WasmRangeError(std::string(key) + " must be a finite in-range number");
  }
  *field = converted;
}

// Reads a meter candidate-numerator list from a JS array-like. The entry-count
// bound is applied to the JS length before any element is read, because the
// core can only see the vector after the whole array has been converted; the
// non-empty rule stays with the core validators while each entry is read against
// its [2, 32] domain, so a fraction is refused rather than rounded.
// @p subject names the field, e.g. "meterCandidateNumerators".
std::vector<int> meterCandidateNumeratorsFromVal(const val& numerators, const char* subject) {
  const std::size_t length = wasmArrayLength(numerators, subject);
  if (length > static_cast<std::size_t>(sonare::kMaxMeterCandidateNumerators)) {
    throw WasmRangeError(std::string(subject) + " must hold at most " +
                         std::to_string(sonare::kMaxMeterCandidateNumerators) + " entries");
  }
  std::vector<int> out;
  out.reserve(length);
  for (std::size_t i = 0; i < length; ++i) {
    const std::string element = sonare::util::check::indexed_subject(subject, i);
    out.push_back(domainNumberFromVal<int>(numerators[static_cast<unsigned>(i)], element,
                                           sonare::kMeterCandidateNumeratorDomain));
  }
  return out;
}

// The one reader of a MusicAnalyzeOptions object, used by analyze.
// Field rules are enforced by validate_config when
// MusicAnalyzer is constructed.
MusicAnalyzerConfig musicAnalyzerConfigFromVal(const val& options) {
  MusicAnalyzerConfig config;
  auto set_number = [&](const char* key, auto& field) { setNumberOption(options, key, &field); };
  auto set_bool = [&](const char* key, bool& field) { field = boolProperty(options, key, field); };
  // The integer members the core states a domain for are read against it.
  auto set_domain = [&](const char* key, int& field, const sonare::util::check::NumericDomain& d) {
    field = optionalDomainValue<int>(options[key], key, d).value_or(field);
  };
  config.n_fft = optionalFormedInt(options["nFft"], "nFft", kStftNFftDomain, IntegerForm::Even)
                     .value_or(config.n_fft);
  set_domain("hopLength", config.hop_length, kMusicCountDomain);
  set_number("bpmMin", config.bpm_min);
  set_number("bpmMax", config.bpm_max);
  set_number("startBpm", config.start_bpm);
  set_bool("useTriadsOnly", config.use_triads_only);
  set_bool("useHpss", config.use_hpss);
  set_number("chromaHighPassHz", config.chroma_highpass_hz);
  set_bool("useBassWeighted", config.use_bass_weighted);
  set_domain("chromaHopMultiplier", config.chroma_hop_multiplier, kMusicCountDomain);
  set_bool("useChordHmm", config.use_chord_hmm);
  set_bool("useChordKeyContext", config.use_chord_key_context);
  set_domain("chordHmmBeamWidth", config.chord_hmm_beam_width, kMusicChordBeamWidthDomain);
  set_bool("detectChordInversions", config.detect_chord_inversions);
  set_bool("adaptiveTempo", config.adaptive_tempo);
  set_domain("tempoUpdateIntervalBeats", config.tempo_update_interval_beats, kMusicCountDomain);
  set_bool("computeTempoCurve", config.compute_tempo_curve);
  config.meter_denominator = optionalFormedInt(options["meterDenominator"], "meterDenominator",
                                               kMeterDenominatorDomain, IntegerForm::PowerOfTwo)
                                 .value_or(config.meter_denominator);
  const val tuning = options["tuningCents"];
  if (!tuning.isUndefined() && !tuning.isNull()) {
    config.tuning = tuningFromVal(tuning, "tuningCents").value();
  }
  // meterCandidateNumerators is an array, so set_number (a scalar reader) does
  // not apply. An undefined/null value leaves the core default {3, 4, 6} in
  // place.
  const val meter_numerators = options["meterCandidateNumerators"];
  if (!meter_numerators.isUndefined() && !meter_numerators.isNull()) {
    config.meter_candidate_numerators =
        meterCandidateNumeratorsFromVal(meter_numerators, "meterCandidateNumerators");
  }
  // The request keys, as the Node addon reports them through the C entry.
  sonare::util::check::with_camel_paths(
      [&] { sonare::validate_config(config); },
      std::array<sonare::util::check::MemberKey, 12>{
          {{"n_fft", "nFft"},
           {"hop_length", "hopLength"},
           {"bpm_min", "bpmMin"},
           {"bpm_max", "bpmMax"},
           {"start_bpm", "startBpm"},
           {"chroma_highpass_hz", "chromaHighPassHz"},
           {"chroma_hop_multiplier", "chromaHopMultiplier"},
           {"tuning", "tuningCents"},
           {"chord_hmm_beam_width", "chordHmmBeamWidth"},
           {"tempo_update_interval_beats", "tempoUpdateIntervalBeats"},
           {"meter_candidate_numerators", "meterCandidateNumerators"},
           {"meter_denominator", "meterDenominator"}}});
  return config;
}

val js_analyze(val samples, const val& sample_rate_val, val options, const val& progress_callback,
               const val& cancel_callback) {
  const int sample_rate = sampleRateFromVal(sample_rate_val);
  const bool has_progress = callbackGiven(progress_callback, "onProgress");
  const bool has_cancel = callbackGiven(cancel_callback, "cancel");
  Audio audio = loadValidatedAudio("samples", samples, sample_rate);
  const MusicAnalyzerConfig config = musicAnalyzerConfigFromVal(options);
  MusicAnalyzer analyzer(audio, config);
  if (!has_progress && !has_cancel) {
    AnalysisResult result = analyzer.analyze();
    return analysisResultToVal(result);
  }
  if (has_progress) {
    analyzer.set_progress_callback([progress_callback](float progress, const char* stage) {
      progress_callback(progress, std::string(stage ? stage : ""));
    });
  }
  if (has_cancel) {
    analyzer.set_cancel_callback(
        [cancel_callback] { return cancelCallbackRequested(cancel_callback); });
  }
  const auto result = analyzer.analyze_cancellable();
  if (!result) {
    throw SonareException(ErrorCode::Cancelled, "analysis was cancelled");
  }
  return analysisResultToVal(*result);
}

std::vector<uint8_t> meterAttackFlagsFromVal(const val& values, const char* subject) {
  if (values.isUndefined()) return {};
  if (!val::global("Array").call<bool>("isArray", values)) {
    throw WasmTypeError(std::string(subject) + " must be an array of booleans");
  }
  const std::size_t length = wasmArrayLength(values, subject);
  std::vector<uint8_t> result;
  result.reserve(length);
  for (std::size_t i = 0; i < length; ++i) {
    const val value = values[static_cast<unsigned>(i)];
    if (!value.isTrue() && !value.isFalse()) {
      throw WasmTypeError(std::string(subject) + "[" + std::to_string(i) + "] must be a boolean");
    }
    result.push_back(value.as<bool>() ? 1 : 0);
  }
  return result;
}

val js_estimate_meter(val accent, val has_attack, val low_frequency_energy, val subdivision_accent,
                      val options) {
  std::size_t plain_count = 0;
  accumulateWasmFloat32ArrayLength(accent, "accent", &plain_count);
  if (!has_attack.isUndefined()) {
    if (!val::global("Array").call<bool>("isArray", has_attack)) {
      throw WasmTypeError("hasAttack must be an array of booleans");
    }
    accumulateWasmFloat32ArrayLength(has_attack, "hasAttack", &plain_count);
  }
  if (!low_frequency_energy.isUndefined()) {
    accumulateWasmFloat32ArrayLength(low_frequency_energy, "lowFrequencyEnergy", &plain_count);
  }
  if (!subdivision_accent.isUndefined()) {
    accumulateWasmFloat32ArrayLength(subdivision_accent, "subdivisionAccent", &plain_count);
  }

  MeterConfig config;
  const val candidate_numerators = options["candidateNumerators"];
  if (!candidate_numerators.isUndefined() && !candidate_numerators.isNull()) {
    config.candidate_numerators =
        meterCandidateNumeratorsFromVal(candidate_numerators, "candidateNumerators");
  }
  config.denominator = optionalFormedInt(options["denominator"], "denominator",
                                         kMeterDenominatorDomain, IntegerForm::PowerOfTwo)
                           .value_or(config.denominator);
  setNumberOption(options, "downbeatWeight", &config.downbeat_weight);
  setNumberOption(options, "measureWeight", &config.measure_weight);
  setNumberOption(options, "subdivisionWeight", &config.subdivision_weight);
  setNumberOption(options, "compoundSubdivisionThreshold", &config.compound_subdivision_threshold);

  // The core owns stream lengths, values, and meter configuration validation.
  const MeterResult result = sonare::util::check::with_camel_paths(
      [&] {
        MeterBeats beats;
        beats.accent = float32ArrayToVector(accent, "accent");
        beats.has_attack = meterAttackFlagsFromVal(has_attack, "hasAttack");
        if (!low_frequency_energy.isUndefined()) {
          beats.low_frequency_energy =
              float32ArrayToVector(low_frequency_energy, "lowFrequencyEnergy");
        }
        if (!subdivision_accent.isUndefined()) {
          beats.subdivision_accent = float32ArrayToVector(subdivision_accent, "subdivisionAccent");
        }
        return estimate_meter_from_observations(beats, config);
      },
      std::array<sonare::util::check::MemberKey, 9>{
          {{"candidate_numerators", "candidateNumerators"},
           {"denominator", "denominator"},
           {"downbeat_weight", "downbeatWeight"},
           {"measure_weight", "measureWeight"},
           {"subdivision_weight", "subdivisionWeight"},
           {"compound_subdivision_threshold", "compoundSubdivisionThreshold"},
           {"has_attack", "hasAttack"},
           {"low_frequency_energy", "lowFrequencyEnergy"},
           {"subdivision_accent", "subdivisionAccent"}}});

  // Field names and order mirror meter_result_to_json.
  val out = val::object();
  out.set("timeSignature", timeSignatureToVal(result.time_signature));
  out.set("downbeatPhase", result.downbeat_phase);
  out.set("searched", result.searched);
  out.set("grouping", numberArrayFromVector(result.grouping));
  out.set("candidateScores", numberArrayFromVector(result.candidate_scores));
  val candidates = val::array();
  for (const TimeSignature& candidate : result.candidates) {
    candidates.call<void>("push", timeSignatureToVal(candidate));
  }
  out.set("candidates", candidates);
  out.set("unobservedBeats", numberArrayFromVector(result.unobserved_beats));
  return out;
}

val js_analysis_result_schema_paths() {
  return stringVectorToVal(sonare::analysis_result_schema_paths());
}

val js_analysis_result_schema_fixture() {
  AnalysisResult result;
  result.bpm = 120.0f;
  result.bpm_confidence = 0.9f;
  result.bpm_candidates.push_back({120.0f, 0.9f, BpmCandidateRelation::Primary});
  result.key.root = PitchClass::C;
  result.key.mode = Mode::Major;
  result.key.confidence = 0.8f;
  result.time_signature = {4, 4, 0.7f};
  result.time_signature_candidates.push_back({4, 4, 0.7f});
  result.beats.push_back({0.25f, 0, 0.6f});
  result.beats.push_back({0.5f, 1, 0.2f});
  result.downbeat_indices.push_back(0);
  result.downbeat_phase = 0;
  result.beat_observations.accent = {0.6f, 0.2f};
  result.beat_observations.has_attack = {1, 0};
  result.beat_observations.low_frequency_energy = {0.4f, 0.3f};
  result.beat_observations.subdivision_accent = {0.15f};
  result.beat_observations.chord_change = {0.2f, 0.4f};
  result.beat_local_bpm.push_back(118.5f);
  result.beat_local_bpm.push_back(117.0f);
  result.chords.push_back({PitchClass::C, ChordQuality::Major, 0.0f, 1.0f, 0.8f, PitchClass::C});
  result.chord_roman_numerals.push_back("I");
  result.sections.push_back({SectionType::Verse, 0.0f, 1.0f, 0.5f, 0.9f, 0});
  result.timbre = {0.1f, 0.2f, 0.3f, 0.4f, 0.5f};
  result.dynamics = {12.0f, -1.0f, -14.0f, 13.0f, 3.0f, false};
  result.rhythm.time_signature = {4, 4, 0.75f};
  result.rhythm.syncopation = 0.1f;
  result.rhythm.groove_type = "straight";
  result.rhythm.pattern_regularity = 0.8f;
  result.rhythm.tempo_stability = 0.9f;
  result.melody.pitch_range_octaves = 1.0f;
  result.melody.pitch_stability = 0.7f;
  result.melody.mean_frequency = 440.0f;
  result.melody.vibrato_rate = 5.0f;
  result.melody.pitches.push_back({0.0f, 440.0f, 0.95f});
  result.form = "A";
  return analysisResultToVal(result);
}

// Roman numeral and harmonic function of each given chord, relative to a key.
val js_chord_functions(val chords, const val& key_root_val, const val& key_mode_val) {
  const int key_root = checkedIntFromVal(key_root_val, "key.root");
  const int key_mode = checkedIntFromVal(key_mode_val, "key.mode");
  validateKey(key_root, key_mode);
  const std::size_t count = wasmArrayLength(chords, "chords");
  val roman = val::array();
  val functions = val::array();
  for (std::size_t i = 0; i < count; ++i) {
    const val entry = chords[static_cast<unsigned>(i)];
    const std::string at = "chords[" + std::to_string(i) + "]";
    const int root = checkedIntFromVal(entry["root"], (at + ".root").c_str());
    const int quality = checkedIntFromVal(entry["quality"], (at + ".quality").c_str());
    if (root < static_cast<int>(PitchClass::C) || root > static_cast<int>(PitchClass::B) ||
        quality < 0 || quality >= sonare::kChordQualityCount) {
      throw WasmRangeError(at + " has an invalid root or quality");
    }
    Chord chord{};
    chord.root = static_cast<PitchClass>(root);
    chord.quality = static_cast<ChordQuality>(quality);
    chord.bass = chord.root;
    pushRomanAndFunction(roman, functions, chord, key_root, key_mode);
  }
  val out = val::object();
  out.set("roman", roman);
  out.set("functions", functions);
  return out;
}

void registerQuickAnalysisBindings() {
  // Quick API (high-level)
  function("detectBpm", &js_detect_bpm);
  function("detectKey", &js_detect_key);
  function("_detectKeyWithOptions", &js_detect_key_with_options);
  function("_detectKeyCandidates", &js_detect_key_candidates);
  function("detectOnsets", &js_detect_onsets);
  function("detectBeats", &js_detect_beats);
  function("detectDownbeats", &js_detect_downbeats);
  function("detectChords", &js_detect_chords);
  function("chordFunctionalAnalysis", &js_chord_functional_analysis);
  function("chordFunctions", &js_chord_functions);
  function("analyze", &js_analyze);
  function("estimateMeter", &js_estimate_meter);
  function("_analysisResultSchemaPaths", &js_analysis_result_schema_paths);
  function("_analysisResultSchemaFixture", &js_analysis_result_schema_fixture);

  registerQuickDetailedAnalysisBindings();
  registerRoomAcousticsBindings();
}

#endif  // __EMSCRIPTEN__
