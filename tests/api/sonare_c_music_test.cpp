/// @file sonare_c_music_test.cpp
/// @brief Music and acoustic C API tests.

#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <vector>

#include "analysis/section_analyzer.h"
#include "core/audio.h"
#include "sonare_c_test_helpers.h"

TEST_CASE("sonare_analyze_impulse_response", "[c_api][acoustic]") {
  const int sample_rate = 48000;
  const float expected_rt60 = 1.0f;
  std::vector<float> samples(static_cast<size_t>(sample_rate) * 4);
  const float decay = std::log(1000.0f) / expected_rt60;
  for (size_t i = 0; i < samples.size(); ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    samples[i] = std::exp(-decay * t);
  }

  SonareAcousticResult result = {};
  SonareError err = sonare_analyze_impulse_response(samples.data(), samples.size(), sample_rate, 6,
                                                    nullptr, &result);

  REQUIRE(err == SONARE_OK);
  REQUIRE(std::isfinite(result.rt60));
  REQUIRE(std::isfinite(result.edt));
  REQUIRE(result.rt60 > 0.95f);
  REQUIRE(result.rt60 < 1.05f);
  REQUIRE(result.band_count == 6);
  REQUIRE(result.rt60_bands != nullptr);
  REQUIRE(result.edt_bands != nullptr);
  REQUIRE(result.c50_bands != nullptr);
  REQUIRE(result.c80_bands != nullptr);

  sonare_free_acoustic_result(&result);
  REQUIRE(result.rt60_bands == nullptr);
  REQUIRE(result.band_count == 0);

  SECTION("explicit default matches the NULL-options impulse-response result") {
    SonareAcousticResult legacy = {};
    SonareAcousticResult explicit_default = {};
    SonareAnalyzeImpulseResponseOptions options = {};
    sonare_analyze_impulse_response_options_init(&options);
    REQUIRE(options.struct_size == sizeof(SonareAnalyzeImpulseResponseOptions));
    REQUIRE(options.min_decay_db == 30.0f);
    REQUIRE(sonare_analyze_impulse_response(samples.data(), samples.size(), sample_rate, 6, nullptr,
                                            &legacy) == SONARE_OK);
    REQUIRE(sonare_analyze_impulse_response(samples.data(), samples.size(), sample_rate, 6,
                                            &options, &explicit_default) == SONARE_OK);
    REQUIRE(legacy.band_count == explicit_default.band_count);
    REQUIRE(legacy.rt60 == explicit_default.rt60);
    REQUIRE(legacy.edt == explicit_default.edt);
    sonare_free_acoustic_result(&legacy);
    sonare_free_acoustic_result(&explicit_default);
  }

  SECTION("explicit decay range is accepted and invalid values reset outputs") {
    SonareAcousticResult result = {};
    SonareAnalyzeImpulseResponseOptions options = {};
    sonare_analyze_impulse_response_options_init(&options);
    options.min_decay_db = 20.0f;
    REQUIRE(sonare_analyze_impulse_response(samples.data(), samples.size(), sample_rate, 6,
                                            &options, &result) == SONARE_OK);
    REQUIRE(result.band_count == 6);
    sonare_free_acoustic_result(&result);

    std::memset(&result, 0xAA, sizeof(result));
    options.min_decay_db = std::numeric_limits<float>::infinity();
    REQUIRE(sonare_analyze_impulse_response(samples.data(), samples.size(), sample_rate, 6,
                                            &options, &result) == SONARE_ERROR_INVALID_PARAMETER);
    sonare_free_acoustic_result(&result);
    REQUIRE(result.rt60_bands == nullptr);
    REQUIRE(result.band_count == 0);
  }
}

TEST_CASE("sonare_detect_acoustic", "[.][slow][c_api][acoustic]") {
  const int sample_rate = 48000;
  const float expected_rt60 = 0.7f;
  std::vector<float> samples(static_cast<size_t>(sample_rate) * 4);
  const float decay = std::log(1000.0f) / expected_rt60;
  for (size_t i = 0; i < samples.size(); ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    samples[i] = std::exp(-decay * t);
  }

  SonareAcousticResult result = {};
  SonareError err = sonare_detect_acoustic(samples.data(), samples.size(), sample_rate, 6, 24,
                                           30.0f, 10.0f, &result);

  REQUIRE(err == SONARE_OK);
  REQUIRE(result.is_blind == 1);
  REQUIRE(std::isfinite(result.rt60));
  REQUIRE(result.rt60 > 0.55f);
  REQUIRE(result.rt60 < 0.85f);
  REQUIRE(result.band_count == 6);
  REQUIRE(result.rt60_bands != nullptr);
  // Blind mode does not compute clarity bands; they are exposed as null so that
  // "not computed" is distinguishable from "computed-but-invalid".
  REQUIRE(result.c50_bands == nullptr);
  REQUIRE(result.c80_bands == nullptr);

  sonare_free_acoustic_result(&result);
}

TEST_CASE("sonare_detect_acoustic rejects non-finite decay parameters", "[c_api][acoustic]") {
  // The guarded sibling above spells this with isfinite; this entry point did not,
  // so NaN and +Infinity failed every relational clause and reached the analysis.
  // Rejection happens before any DSP, so this case does not belong in the slow tier.
  std::vector<float> samples(1024, 0.1f);
  const float inf = std::numeric_limits<float>::infinity();
  const float nan = std::numeric_limits<float>::quiet_NaN();

  SonareAcousticResult result = {};
  for (float bad : {nan, inf}) {
    REQUIRE(sonare_detect_acoustic(samples.data(), samples.size(), 48000, 6, 24, bad, 10.0f,
                                   &result) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_detect_acoustic(samples.data(), samples.size(), 48000, 6, 24, 30.0f, bad,
                                   &result) == SONARE_ERROR_INVALID_PARAMETER);
  }
}

TEST_CASE("sonare_detect_acoustic blind mode exposes null clarity bands",
          "[.][slow][c_api][acoustic]") {
  const int sample_rate = 48000;
  const float expected_rt60 = 0.7f;
  std::vector<float> samples(static_cast<size_t>(sample_rate) * 4);
  const float decay = std::log(1000.0f) / expected_rt60;
  for (size_t i = 0; i < samples.size(); ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    samples[i] = std::exp(-decay * t);
  }

  SonareAcousticResult result = {};
  SonareError err = sonare_detect_acoustic(samples.data(), samples.size(), sample_rate, 6, 24,
                                           30.0f, 10.0f, &result);

  REQUIRE(err == SONARE_OK);
  REQUIRE(result.is_blind == 1);
  REQUIRE(result.band_count > 0);
  REQUIRE(result.rt60_bands != nullptr);
  REQUIRE(result.c50_bands == nullptr);
  REQUIRE(result.c80_bands == nullptr);

  sonare_free_acoustic_result(&result);
}

TEST_CASE("sonare_analyze_timbre", "[c_api]") {
  SECTION("returns timbre scalars and spectral curves") {
    auto samples = generate_chord({261.63f, 329.63f, 392.00f}, 22050, 2.0f);
    SonareTimbreResult result = {};

    SonareError err = sonare_analyze_timbre(samples.data(), samples.size(), 22050, 2048, 512, 128,
                                            13, 0.5f, &result);

    REQUIRE(err == SONARE_OK);
    REQUIRE(result.brightness >= 0.0f);
    REQUIRE(result.brightness <= 1.0f);
    REQUIRE(result.warmth >= 0.0f);
    REQUIRE(result.warmth <= 1.0f);
    REQUIRE(result.density >= 0.0f);
    REQUIRE(result.density <= 1.0f);
    REQUIRE(result.roughness >= 0.0f);
    REQUIRE(result.roughness <= 1.0f);
    REQUIRE(result.complexity >= 0.0f);
    REQUIRE(result.complexity <= 1.0f);
    REQUIRE(result.spectral_centroid_count > 0);
    REQUIRE(result.spectral_flatness_count == result.spectral_centroid_count);
    REQUIRE(result.spectral_rolloff_count == result.spectral_centroid_count);
    REQUIRE(result.spectral_centroid != nullptr);
    REQUIRE(result.spectral_flatness != nullptr);
    REQUIRE(result.spectral_rolloff != nullptr);

    sonare_free_timbre_result(&result);
    REQUIRE(result.spectral_centroid == nullptr);
    REQUIRE(result.spectral_flatness == nullptr);
    REQUIRE(result.spectral_rolloff == nullptr);
    REQUIRE(result.spectral_centroid_count == 0);
    REQUIRE(result.spectral_flatness_count == 0);
    REQUIRE(result.spectral_rolloff_count == 0);
  }

  SECTION("rejects invalid parameters") {
    auto samples = generate_sine(440.0f, 22050, 1.0f);
    SonareTimbreResult result = {};

    REQUIRE(sonare_analyze_timbre(nullptr, samples.size(), 22050, 2048, 512, 128, 13, 0.5f,
                                  &result) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_analyze_timbre(samples.data(), samples.size(), 22050, 0, 512, 128, 13, 0.5f,
                                  &result) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_analyze_timbre(samples.data(), samples.size(), 22050, 2048, 0, 128, 13, 0.5f,
                                  &result) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_analyze_timbre(samples.data(), samples.size(), 22050, 2048, 512, 0, 13, 0.5f,
                                  &result) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_analyze_timbre(samples.data(), samples.size(), 22050, 2048, 512, 128, 0, 0.5f,
                                  &result) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_analyze_timbre(samples.data(), samples.size(), 22050, 2048, 512, 128, 13, 0.0f,
                                  &result) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_analyze_timbre(samples.data(), samples.size(), 22050, 2048, 512, 128, 13, 0.5f,
                                  nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  }

  SECTION("free is safe on partially initialized struct") {
    SonareTimbreResult result = {};
    result.spectral_centroid = new float[1]{1000.0f};
    result.spectral_flatness = new float[1]{0.5f};
    result.spectral_rolloff = new float[1]{3000.0f};
    result.spectral_centroid_count = 1;
    result.spectral_flatness_count = 1;
    result.spectral_rolloff_count = 1;

    sonare_free_timbre_result(&result);

    REQUIRE(result.spectral_centroid == nullptr);
    REQUIRE(result.spectral_flatness == nullptr);
    REQUIRE(result.spectral_rolloff == nullptr);
    REQUIRE(result.spectral_centroid_count == 0);
    REQUIRE(result.spectral_flatness_count == 0);
    REQUIRE(result.spectral_rolloff_count == 0);
  }
}

TEST_CASE("sonare_detect_chords", "[.][slow][c_api]") {
  // The options a caller spells positionally: everything else stays at the defaults.
  const auto chord_options = [](float min_duration_sec, float smoothing_window_sec, float threshold,
                                int use_triads_only, int n_fft, int hop_length) {
    SonareChordDetectionOptions options;
    sonare_chord_detection_options_init(&options);
    options.min_duration_sec = min_duration_sec;
    options.smoothing_window_sec = smoothing_window_sec;
    options.threshold = threshold;
    options.use_triads_only = use_triads_only;
    options.n_fft = n_fft;
    options.hop_length = hop_length;
    options.use_beat_sync = 0;
    return options;
  };

  SECTION("returns chord segments for a simple C major chord") {
    auto samples = generate_chord({261.63f, 329.63f, 392.00f}, 22050, 2.0f);
    SonareChordAnalysisResult result = {};
    const SonareChordDetectionOptions options = chord_options(0.3f, 2.0f, 0.5f, 1, 2048, 512);

    SonareError err =
        sonare_detect_chords(samples.data(), samples.size(), 22050, &options, &result);

    REQUIRE(err == SONARE_OK);
    REQUIRE(result.chord_count > 0);
    REQUIRE(result.chords != nullptr);
    REQUIRE(result.chords[0].root >= SONARE_PITCH_C);
    REQUIRE(result.chords[0].root <= SONARE_PITCH_B);
    REQUIRE(result.chords[0].quality >= SONARE_CHORD_MAJOR);
    REQUIRE(result.chords[0].quality <= SONARE_CHORD_SUS2_ADD4);
    REQUIRE(result.chords[0].end_sec >= result.chords[0].start_sec);
    REQUIRE(result.chords[0].confidence >= 0.0f);

    sonare_free_chord_analysis_result(&result);
    REQUIRE(result.chords == nullptr);
    REQUIRE(result.chord_count == 0);
  }

  SECTION("rejects invalid parameters") {
    auto samples = generate_chord({261.63f, 329.63f, 392.00f}, 22050, 1.0f);
    SonareChordAnalysisResult result = {};
    const auto detect = [&](const SonareChordDetectionOptions& options) {
      return sonare_detect_chords(samples.data(), samples.size(), 22050, &options, &result);
    };

    const SonareChordDetectionOptions valid = chord_options(0.3f, 2.0f, 0.5f, 0, 2048, 512);
    REQUIRE(sonare_detect_chords(nullptr, samples.size(), 22050, &valid, &result) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(detect(chord_options(-0.1f, 2.0f, 0.5f, 0, 2048, 512)) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(detect(chord_options(0.3f, -1.0f, 0.5f, 0, 2048, 512)) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(detect(chord_options(0.3f, 2.0f, -0.1f, 0, 2048, 512)) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(detect(chord_options(0.3f, 2.0f, 1.01f, 0, 2048, 512)) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(detect(chord_options(0.3f, 2.0f, 0.5f, 0, 0, 512)) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(detect(chord_options(0.3f, 2.0f, 0.5f, 0, 2048, 0)) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_detect_chords(samples.data(), samples.size(), 22050, &valid, nullptr) ==
            SONARE_ERROR_INVALID_PARAMETER);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    REQUIRE(detect(chord_options(0.3f, nan, 0.5f, 0, 2048, 512)) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(detect(chord_options(0.3f, inf, 0.5f, 0, 2048, 512)) == SONARE_ERROR_INVALID_PARAMETER);
  }

  SECTION("threshold changes ambiguous input to an explicit N.C. segment") {
    std::vector<float> silence(4096, 0.0f);
    SonareChordAnalysisResult low{};
    SonareChordAnalysisResult high{};
    const SonareChordDetectionOptions low_options = chord_options(0.0f, 0.01f, 0.0f, 1, 2048, 512);
    const SonareChordDetectionOptions high_options =
        chord_options(0.0f, 0.01f, 0.99f, 1, 2048, 512);
    REQUIRE(sonare_detect_chords(silence.data(), silence.size(), 22050, &low_options, &low) ==
            SONARE_OK);
    REQUIRE(sonare_detect_chords(silence.data(), silence.size(), 22050, &high_options, &high) ==
            SONARE_OK);
    REQUIRE(low.chord_count == 1);
    REQUIRE(low.chords[0].quality != SONARE_CHORD_UNKNOWN);
    REQUIRE(high.chord_count == 1);
    REQUIRE(high.chords[0].quality == SONARE_CHORD_UNKNOWN);
    REQUIRE(high.chords[0].start_sec == 0.0f);
    REQUIRE(high.chords[0].end_sec > high.chords[0].start_sec);
    sonare_free_chord_analysis_result(&low);
    sonare_free_chord_analysis_result(&high);
  }

  SECTION("extended options enable HMM and inversion detection") {
    auto samples = generate_harmonic_chord({82.41f, 261.63f, 329.63f, 392.00f}, 22050, 1.0f);
    SonareChordAnalysisResult result = {};
    SonareChordDetectionOptions options;
    sonare_chord_detection_options_init(&options);
    options.min_duration_sec = 0.0f;
    options.smoothing_window_sec = 2.0f;
    options.threshold = 0.5f;
    options.use_triads_only = 1;
    options.n_fft = 2048;
    options.hop_length = 512;
    options.use_beat_sync = 0;
    options.use_hmm = 1;
    options.hmm_beam_width = 8;
    options.use_key_context = 1;
    options.key_root = SONARE_PITCH_C;
    options.key_mode = SONARE_MODE_MAJOR;
    options.detect_inversions = 1;
    options.chroma_method = SONARE_CHROMA_METHOD_NNLS;

    SonareError err =
        sonare_detect_chords(samples.data(), samples.size(), 22050, &options, &result);

    REQUIRE(err == SONARE_OK);
    REQUIRE(result.chord_count > 0);
    REQUIRE(result.chords != nullptr);
    REQUIRE(result.chords[0].root == SONARE_PITCH_C);
    REQUIRE(result.chords[0].bass == SONARE_PITCH_E);

    sonare_free_chord_analysis_result(&result);
  }

  SECTION("free is safe on partially initialized struct") {
    SonareChordAnalysisResult result = {};
    result.chords =
        new SonareChord[1]{{SONARE_PITCH_C, SONARE_CHORD_MAJOR, 0.0f, 1.0f, 1.0f, SONARE_PITCH_C}};
    result.chord_count = 1;

    sonare_free_chord_analysis_result(&result);

    REQUIRE(result.chords == nullptr);
    REQUIRE(result.chord_count == 0);
  }
}

TEST_CASE("sonare_detect_chords chroma_method range", "[c_api]") {
  auto samples = generate_chord({261.63f, 329.63f, 392.00f}, 22050, 2.0f);
  SonareChordDetectionOptions options;
  sonare_chord_detection_options_init(&options);
  options.min_duration_sec = 0.3f;
  options.smoothing_window_sec = 2.0f;
  options.threshold = 0.5f;
  options.use_triads_only = 1;
  options.n_fft = 2048;
  options.hop_length = 512;
  options.use_beat_sync = 0;
  options.hmm_beam_width = 8;
  options.key_root = SONARE_PITCH_C;
  options.key_mode = SONARE_MODE_MAJOR;

  SECTION("CQT is accepted and returns chords") {
    options.chroma_method = SONARE_CHROMA_METHOD_CQT;
    SonareChordAnalysisResult result = {};
    REQUIRE(sonare_detect_chords(samples.data(), samples.size(), 22050, &options, &result) ==
            SONARE_OK);
    REQUIRE(result.chord_count > 0);
    sonare_free_chord_analysis_result(&result);
  }

  SECTION("values outside 0..2 are rejected") {
    for (int method : {3, -1}) {
      options.chroma_method = static_cast<SonareChromaMethod>(method);
      SonareChordAnalysisResult result = {};
      REQUIRE(sonare_detect_chords(samples.data(), samples.size(), 22050, &options, &result) ==
              SONARE_ERROR_INVALID_PARAMETER);
    }
  }
}

TEST_CASE("sonare_chord_functional_analysis", "[c_api]") {
  SonareChordDetectionOptions options;
  sonare_chord_detection_options_init(&options);
  options.min_duration_sec = 0.3f;
  options.smoothing_window_sec = 2.0f;
  options.threshold = 0.5f;
  options.use_triads_only = 1;
  options.n_fft = 2048;
  options.hop_length = 512;
  options.use_beat_sync = 0;
  options.use_hmm = 0;
  options.hmm_beam_width = 8;
  options.use_key_context = 0;
  options.key_root = SONARE_PITCH_C;
  options.key_mode = SONARE_MODE_MAJOR;
  options.detect_inversions = 0;
  options.chroma_method = SONARE_CHROMA_METHOD_STFT;

  SECTION("returns the timed chords with a numeral and a function each") {
    auto samples = generate_chord({261.63f, 329.63f, 392.00f}, 22050, 2.0f);

    // Detection count for the same options, to cross-check the label count.
    SonareChordAnalysisResult chords = {};
    REQUIRE(sonare_detect_chords(samples.data(), samples.size(), 22050, &options, &chords) ==
            SONARE_OK);
    const size_t expected = chords.chord_count;
    sonare_free_chord_analysis_result(&chords);
    REQUIRE(expected > 0);

    SonareChordAnalysisResult detected = {};
    SonareStringArray roman = {};
    SonareStringArray functions = {};
    SonareError err = sonare_chord_functional_analysis(samples.data(), samples.size(), 22050,
                                                       &options, SONARE_PITCH_C, SONARE_MODE_MAJOR,
                                                       &detected, &roman, &functions);

    REQUIRE(err == SONARE_OK);
    REQUIRE(detected.chord_count == expected);
    REQUIRE(roman.count == expected);
    REQUIRE(functions.count == expected);
    // Detection followed by sonare_chord_functions gives the same labels.
    SonareStringArray roman_again = {};
    SonareStringArray functions_again = {};
    REQUIRE(sonare_chord_functions(detected.chords, detected.chord_count, SONARE_PITCH_C,
                                   SONARE_MODE_MAJOR, &roman_again, &functions_again) == SONARE_OK);
    for (size_t i = 0; i < expected; ++i) {
      REQUIRE(roman.items[i] != nullptr);
      REQUIRE(std::string(roman.items[i]).size() > 0);
      CHECK(std::string(roman.items[i]) == roman_again.items[i]);
      CHECK(std::string(functions.items[i]) == functions_again.items[i]);
    }
    sonare_free_string_array(&roman_again);
    sonare_free_string_array(&functions_again);

    sonare_free_chord_analysis_result(&detected);
    sonare_free_string_array(&roman);
    sonare_free_string_array(&functions);
    REQUIRE(detected.chords == nullptr);
    REQUIRE(roman.items == nullptr);
    REQUIRE(functions.count == 0);
  }

  SECTION("refuses empty audio without publishing chord or label arrays") {
    const float sample = 0.0f;
    SonareChord chord{};
    SonareChordAnalysisResult detected{};
    detected.chords = &chord;
    detected.chord_count = 1;
    char* label = nullptr;
    SonareStringArray roman{&label, 1};
    SonareStringArray functions{&label, 1};
    CHECK(sonare_chord_functional_analysis(&sample, 0, 22050, &options, SONARE_PITCH_C,
                                           SONARE_MODE_MAJOR, &detected, &roman,
                                           &functions) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(detected.chords == nullptr);
    CHECK(detected.chord_count == 0);
    CHECK(roman.items == nullptr);
    CHECK(roman.count == 0);
    CHECK(functions.items == nullptr);
    CHECK(functions.count == 0);

    SonareChordDetectionOptions bad = options;
    bad.n_fft = 0;
    REQUIRE(sonare_chord_functional_analysis(&sample, 0, 22050, &bad, SONARE_PITCH_C,
                                             SONARE_MODE_MAJOR, &detected, &roman,
                                             &functions) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_last_refusal_subject_count() == 1);
    CHECK(std::string(sonare_last_refusal_subject(0)) == "options.n_fft");
  }

  SECTION("NULL options analyse with the defaults") {
    auto samples = generate_chord({261.63f, 329.63f, 392.00f}, 22050, 1.0f);
    SonareChordDetectionOptions defaults;
    sonare_chord_detection_options_init(&defaults);
    SonareChordAnalysisResult by_init{};
    SonareStringArray roman_init{};
    SonareStringArray functions_init{};
    REQUIRE(sonare_chord_functional_analysis(samples.data(), samples.size(), 22050, &defaults,
                                             SONARE_PITCH_C, SONARE_MODE_MAJOR, &by_init,
                                             &roman_init, &functions_init) == SONARE_OK);
    SonareChordAnalysisResult by_null{};
    SonareStringArray roman_null{};
    SonareStringArray functions_null{};
    REQUIRE(sonare_chord_functional_analysis(samples.data(), samples.size(), 22050, nullptr,
                                             SONARE_PITCH_C, SONARE_MODE_MAJOR, &by_null,
                                             &roman_null, &functions_null) == SONARE_OK);
    REQUIRE(by_null.chord_count == by_init.chord_count);
    REQUIRE(roman_null.count == roman_init.count);
    REQUIRE(functions_null.count == functions_init.count);
    CHECK(by_null.tuning_cents == by_init.tuning_cents);
    for (size_t i = 0; i < by_init.chord_count; ++i) {
      CHECK(by_null.chords[i].root == by_init.chords[i].root);
      CHECK(by_null.chords[i].quality == by_init.chords[i].quality);
      CHECK(by_null.chords[i].start_sec == by_init.chords[i].start_sec);
      CHECK(by_null.chords[i].end_sec == by_init.chords[i].end_sec);
      CHECK(std::string(roman_null.items[i]) == roman_init.items[i]);
      CHECK(std::string(functions_null.items[i]) == functions_init.items[i]);
    }
    sonare_free_chord_analysis_result(&by_init);
    sonare_free_string_array(&roman_init);
    sonare_free_string_array(&functions_init);
    sonare_free_chord_analysis_result(&by_null);
    sonare_free_string_array(&roman_null);
    sonare_free_string_array(&functions_null);
  }

  SECTION("accepts nonempty silence") {
    const std::vector<float> silence(22050, 0.0f);
    SonareChordAnalysisResult detected{};
    SonareStringArray roman{};
    SonareStringArray functions{};
    REQUIRE(sonare_chord_functional_analysis(silence.data(), silence.size(), 22050, &options,
                                             SONARE_PITCH_C, SONARE_MODE_MAJOR, &detected, &roman,
                                             &functions) == SONARE_OK);
    CHECK(roman.count == detected.chord_count);
    CHECK(functions.count == detected.chord_count);
    sonare_free_chord_analysis_result(&detected);
    sonare_free_string_array(&roman);
    sonare_free_string_array(&functions);
  }

  SECTION("rejects invalid parameters") {
    auto samples = generate_chord({261.63f, 329.63f, 392.00f}, 22050, 1.0f);
    SonareChordAnalysisResult detected = {};
    SonareStringArray roman = {};
    SonareStringArray functions = {};

    REQUIRE(sonare_chord_functional_analysis(nullptr, samples.size(), 22050, &options,
                                             SONARE_PITCH_C, SONARE_MODE_MAJOR, &detected, &roman,
                                             &functions) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_chord_functional_analysis(samples.data(), samples.size(), 22050, &options,
                                             SONARE_PITCH_C, SONARE_MODE_MAJOR, nullptr, &roman,
                                             &functions) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_chord_functional_analysis(samples.data(), samples.size(), 22050, &options,
                                             SONARE_PITCH_C, SONARE_MODE_MAJOR, &detected, nullptr,
                                             &functions) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_chord_functional_analysis(samples.data(), samples.size(), 22050, &options,
                                             SONARE_PITCH_C, SONARE_MODE_MAJOR, &detected, &roman,
                                             nullptr) == SONARE_ERROR_INVALID_PARAMETER);

    SonareChordDetectionOptions bad = options;
    bad.n_fft = 0;
    REQUIRE(sonare_chord_functional_analysis(samples.data(), samples.size(), 22050, &bad,
                                             SONARE_PITCH_C, SONARE_MODE_MAJOR, &detected, &roman,
                                             &functions) == SONARE_ERROR_INVALID_PARAMETER);

    REQUIRE(sonare_chord_functional_analysis(samples.data(), samples.size(), 22050, &options,
                                             static_cast<SonarePitchClass>(99), SONARE_MODE_MAJOR,
                                             &detected, &roman,
                                             &functions) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_chord_functional_analysis(samples.data(), samples.size(), 22050, &options,
                                             SONARE_PITCH_C, static_cast<SonareMode>(99), &detected,
                                             &roman, &functions) == SONARE_ERROR_INVALID_PARAMETER);
  }

  SECTION("free is safe on a zero-initialized struct") {
    SonareStringArray labels = {};
    sonare_free_string_array(&labels);
    REQUIRE(labels.items == nullptr);
    REQUIRE(labels.count == 0);
  }
}

TEST_CASE("sonare_chord_functions labels given chords without analysing audio", "[c_api]") {
  const SonareChord progression[] = {
      {SONARE_PITCH_C, SONARE_CHORD_MAJOR, 0.0f, 1.0f, 0.9f, SONARE_PITCH_C},
      {SONARE_PITCH_F, SONARE_CHORD_MAJOR, 1.0f, 2.0f, 0.9f, SONARE_PITCH_F},
      {SONARE_PITCH_G, SONARE_CHORD_DOMINANT7, 2.0f, 3.0f, 0.9f, SONARE_PITCH_G},
      {SONARE_PITCH_A, SONARE_CHORD_MINOR, 3.0f, 4.0f, 0.9f, SONARE_PITCH_A},
      {SONARE_PITCH_CS, SONARE_CHORD_MAJOR, 4.0f, 5.0f, 0.9f, SONARE_PITCH_CS},
      {SONARE_PITCH_C, SONARE_CHORD_UNKNOWN, 5.0f, 6.0f, 0.0f, SONARE_PITCH_C},
  };
  SonareStringArray roman = {};
  SonareStringArray functions = {};

  SECTION("C major progression") {
    REQUIRE(sonare_chord_functions(progression, 6, SONARE_PITCH_C, SONARE_MODE_MAJOR, &roman,
                                   &functions) == SONARE_OK);
    REQUIRE(roman.count == 6);
    REQUIRE(functions.count == 6);
    const char* expected_roman[] = {"I", "IV", "V7", "vi", "bII", "N.C."};
    const char* expected_function[] = {"tonic", "subdominant", "dominant",
                                       "tonic", "chromatic",   "none"};
    for (size_t i = 0; i < 6; ++i) {
      CHECK(std::string(roman.items[i]) == expected_roman[i]);
      CHECK(std::string(functions.items[i]) == expected_function[i]);
    }
    sonare_free_string_array(&roman);
    sonare_free_string_array(&functions);
  }

  SECTION("a minor key reads the minor scale") {
    REQUIRE(sonare_chord_functions(progression, 3, SONARE_PITCH_A, SONARE_MODE_MINOR, &roman,
                                   &functions) == SONARE_OK);
    CHECK(std::string(roman.items[0]) == "III");
    CHECK(std::string(roman.items[1]) == "VI");
    CHECK(std::string(roman.items[2]) == "VII7");
    CHECK(std::string(functions.items[0]) == "tonic");
    CHECK(std::string(functions.items[1]) == "subdominant");
    CHECK(std::string(functions.items[2]) == "dominant");
    sonare_free_string_array(&roman);
    sonare_free_string_array(&functions);
  }

  SECTION("empty input yields empty arrays") {
    REQUIRE(sonare_chord_functions(nullptr, 0, SONARE_PITCH_C, SONARE_MODE_MAJOR, &roman,
                                   &functions) == SONARE_OK);
    CHECK(roman.count == 0);
    CHECK(functions.count == 0);
    CHECK(roman.items == nullptr);
  }

  SECTION("rejects invalid input and leaves the outputs empty") {
    CHECK(sonare_chord_functions(nullptr, 1, SONARE_PITCH_C, SONARE_MODE_MAJOR, &roman,
                                 &functions) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(sonare_chord_functions(progression, 1, SONARE_PITCH_C, SONARE_MODE_MAJOR, nullptr,
                                 &functions) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(sonare_chord_functions(progression, 1, static_cast<SonarePitchClass>(12),
                                 SONARE_MODE_MAJOR, &roman,
                                 &functions) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(sonare_chord_functions(progression, 1, SONARE_PITCH_C, static_cast<SonareMode>(9), &roman,
                                 &functions) == SONARE_ERROR_INVALID_PARAMETER);
    SonareChord bad = progression[0];
    bad.quality = static_cast<SonareChordQuality>(SONARE_CHORD_QUALITY_COUNT);
    CHECK(sonare_chord_functions(&bad, 1, SONARE_PITCH_C, SONARE_MODE_MAJOR, &roman, &functions) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(roman.items == nullptr);
    CHECK(functions.items == nullptr);
  }
}

TEST_CASE(
    "analysis wrappers zero owning out-pointers before a validating early-return, so free is "
    "always safe",
    "[c_api][safety]") {
  // Idiomatic C usage: SonareXxxResult r; sonare_xxx(..., &r); sonare_free_xxx(&r);. Poison the
  // struct with non-zero stack garbage first, then reject the call with an invalid scalar
  // parameter: if the out-pointer is zeroed only after the scalar validation (or not at all on
  // that path), sonare_free_xxx would delete[] the poisoned pointer instead of a NULL one.
  auto samples = generate_sine(440.0f, 22050, 1.0f);

  SECTION("sonare_analyze_impulse_response") {
    SonareAcousticResult result;
    std::memset(&result, 0xAA, sizeof(result));
    REQUIRE(sonare_analyze_impulse_response(samples.data(), samples.size(), 22050, -1, nullptr,
                                            &result) == SONARE_ERROR_INVALID_PARAMETER);
    sonare_free_acoustic_result(&result);
    REQUIRE(result.rt60_bands == nullptr);
    REQUIRE(result.band_count == 0);
  }

  SECTION("sonare_detect_acoustic") {
    SonareAcousticResult result;
    std::memset(&result, 0xAA, sizeof(result));
    REQUIRE(sonare_detect_acoustic(samples.data(), samples.size(), 22050, -1, 24, 30.0f, 10.0f,
                                   &result) == SONARE_ERROR_INVALID_PARAMETER);
    sonare_free_acoustic_result(&result);
    REQUIRE(result.rt60_bands == nullptr);
    REQUIRE(result.band_count == 0);
  }

  SECTION("sonare_analyze_rhythm") {
    SonareRhythmResult result;
    std::memset(&result, 0xAA, sizeof(result));
    REQUIRE(sonare_analyze_rhythm(samples.data(), samples.size(), 22050, 0.0f, 200.0f, 120.0f, 2048,
                                  512, &result) == SONARE_ERROR_INVALID_PARAMETER);
    sonare_free_rhythm_result(&result);
    REQUIRE(result.beat_intervals == nullptr);
    REQUIRE(result.beat_interval_count == 0);
  }

  SECTION("sonare_analyze_dynamics") {
    SonareDynamicsResult result;
    std::memset(&result, 0xAA, sizeof(result));
    REQUIRE(sonare_analyze_dynamics(samples.data(), samples.size(), 22050, 0.0f, 512, 0.5f,
                                    &result) == SONARE_ERROR_INVALID_PARAMETER);
    sonare_free_dynamics_result(&result);
    REQUIRE(result.loudness_times_sec == nullptr);
    REQUIRE(result.loudness_rms_db == nullptr);
    REQUIRE(result.loudness_count == 0);
  }

  SECTION("sonare_analyze_timbre") {
    SonareTimbreResult result;
    std::memset(&result, 0xAA, sizeof(result));
    REQUIRE(sonare_analyze_timbre(samples.data(), samples.size(), 22050, 0, 512, 128, 13, 0.5f,
                                  &result) == SONARE_ERROR_INVALID_PARAMETER);
    sonare_free_timbre_result(&result);
    REQUIRE(result.spectral_centroid == nullptr);
    REQUIRE(result.spectral_flatness == nullptr);
    REQUIRE(result.spectral_rolloff == nullptr);
    REQUIRE(result.timbre_over_time == nullptr);
  }

  SECTION("sonare_detect_chords") {
    SonareChordAnalysisResult result;
    std::memset(&result, 0xAA, sizeof(result));
    SonareChordDetectionOptions options;
    sonare_chord_detection_options_init(&options);
    options.min_duration_sec = 0.3f;
    options.smoothing_window_sec = 2.0f;
    options.threshold = 0.5f;
    options.n_fft = 0;  // invalid
    options.hop_length = 512;
    REQUIRE(sonare_detect_chords(samples.data(), samples.size(), 22050, &options, &result) ==
            SONARE_ERROR_INVALID_PARAMETER);
    sonare_free_chord_analysis_result(&result);
    REQUIRE(result.chords == nullptr);
    REQUIRE(result.chord_count == 0);
  }

  SECTION("sonare_chord_functional_analysis") {
    SonareChordAnalysisResult detected;
    SonareStringArray roman;
    SonareStringArray functions;
    std::memset(&detected, 0xAA, sizeof(detected));
    std::memset(&roman, 0xAA, sizeof(roman));
    std::memset(&functions, 0xAA, sizeof(functions));
    SonareChordDetectionOptions options;
    sonare_chord_detection_options_init(&options);
    options.min_duration_sec = -1.0f;  // invalid
    options.smoothing_window_sec = 2.0f;
    options.threshold = 0.5f;
    options.n_fft = 2048;
    options.hop_length = 512;
    REQUIRE(sonare_chord_functional_analysis(samples.data(), samples.size(), 22050, &options,
                                             SONARE_PITCH_C, SONARE_MODE_MAJOR, &detected, &roman,
                                             &functions) == SONARE_ERROR_INVALID_PARAMETER);
    sonare_free_chord_analysis_result(&detected);
    sonare_free_string_array(&roman);
    sonare_free_string_array(&functions);
    REQUIRE(detected.chords == nullptr);
    REQUIRE(roman.items == nullptr);
    REQUIRE(functions.count == 0);
  }

  SECTION("sonare_analyze_sections") {
    SonareSectionResult result;
    std::memset(&result, 0xAA, sizeof(result));
    SonareSectionOptions options;
    sonare_section_options_init(&options);
    options.n_fft = 0;
    REQUIRE(sonare_analyze_sections(samples.data(), samples.size(), 22050, &options, &result) ==
            SONARE_ERROR_INVALID_PARAMETER);
    sonare_free_section_result(&result);
    REQUIRE(result.sections == nullptr);
    REQUIRE(result.section_count == 0);
    REQUIRE(result.form == nullptr);
  }

  SECTION("sonare_analyze_melody") {
    SonareMelodyResult result;
    std::memset(&result, 0xAA, sizeof(result));
    REQUIRE(sonare_analyze_melody(samples.data(), samples.size(), 22050, 0.0f, 800.0f, 2048, 512,
                                  0.1f, nullptr, &result) == SONARE_ERROR_INVALID_PARAMETER);
    sonare_free_melody_result(&result);
    REQUIRE(result.points == nullptr);
    REQUIRE(result.point_count == 0);
  }
}

TEST_CASE("sonare_analyze_sections rejects a non-finite min_section_sec", "[c_api][sections]") {
  // A non-finite min_section_sec is carried unchanged into
  // SectionConfig::peak_distance and divided by a frame duration inside
  // BoundaryDetector, so an unrejected infinity or NaN reaches a
  // static_cast<int> of a non-representable value.
  auto samples = generate_sine(440.0f, 22050, 1.0f);

  SECTION("infinity") {
    SonareSectionResult result;
    std::memset(&result, 0xAA, sizeof(result));
    SonareSectionOptions options;
    sonare_section_options_init(&options);
    options.min_section_sec = std::numeric_limits<float>::infinity();
    REQUIRE(sonare_analyze_sections(samples.data(), samples.size(), 22050, &options, &result) ==
            SONARE_ERROR_INVALID_PARAMETER);
    sonare_free_section_result(&result);
    REQUIRE(result.sections == nullptr);
    REQUIRE(result.section_count == 0);
  }

  SECTION("NaN") {
    SonareSectionResult result;
    std::memset(&result, 0xAA, sizeof(result));
    SonareSectionOptions options;
    sonare_section_options_init(&options);
    options.min_section_sec = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(sonare_analyze_sections(samples.data(), samples.size(), 22050, &options, &result) ==
            SONARE_ERROR_INVALID_PARAMETER);
    sonare_free_section_result(&result);
    REQUIRE(result.sections == nullptr);
    REQUIRE(result.section_count == 0);
  }

  SECTION("a legitimate value still produces a working result") {
    SonareSectionResult result;
    std::memset(&result, 0xAA, sizeof(result));
    SonareSectionOptions options;
    sonare_section_options_init(&options);
    options.min_section_sec = 0.05f;
    REQUIRE(sonare_analyze_sections(samples.data(), samples.size(), 22050, &options, &result) ==
            SONARE_OK);
    REQUIRE(result.section_count > 0);
    REQUIRE(result.sections != nullptr);
    REQUIRE(result.sections[0].start_sec == 0.0f);
    REQUIRE(std::isfinite(result.sections[0].end_sec));
    REQUIRE(result.sections[0].end_sec > result.sections[0].start_sec);
    sonare_free_section_result(&result);
  }
}

TEST_CASE("sonare_analyze_sections reports each section's material group", "[c_api][sections]") {
  // A B A B with distinct pitch classes and partial counts, so the core finds two groups.
  constexpr int kRate = 22050;
  constexpr float kSpanSec = 8.0f;
  const float freqs[] = {220.0f, 311.13f, 220.0f, 311.13f};
  const int partials[] = {1, 6, 1, 6};
  std::vector<float> samples;
  for (int span = 0; span < 4; ++span) {
    const int n = static_cast<int>(kSpanSec * kRate);
    for (int i = 0; i < n; ++i) {
      const float t = static_cast<float>(i) / kRate;
      float v = 0.0f;
      for (int h = 1; h <= partials[span]; ++h) {
        v += std::sin(2.0f * static_cast<float>(M_PI) * freqs[span] * h * t) / h;
      }
      samples.push_back(0.2f * v);
    }
  }

  sonare::SectionConfig config;
  config.min_section_sec = 4.0f;
  const sonare::SectionAnalyzer analyzer(
      sonare::Audio::from_vector(std::vector<float>(samples), kRate), config);
  const auto& expected = analyzer.sections();
  std::set<int> distinct;
  for (const auto& section : expected) distinct.insert(section.group);
  REQUIRE(distinct.size() >= 2);

  SonareSectionResult result;
  std::memset(&result, 0xAA, sizeof(result));
  SonareSectionOptions options;
  sonare_section_options_init(&options);
  options.min_section_sec = config.min_section_sec;
  REQUIRE(sonare_analyze_sections(samples.data(), samples.size(), kRate, &options, &result) ==
          SONARE_OK);
  REQUIRE(result.section_count == expected.size());
  for (size_t i = 0; i < result.section_count; ++i) {
    CHECK(result.sections[i].group == expected[i].group);
    CHECK(result.sections[i].type == static_cast<SonareSectionType>(expected[i].type));
  }
  REQUIRE(result.form != nullptr);
  CHECK(std::string(result.form) == analyzer.form());
  CHECK(std::string(result.form).size() == result.section_count);
  sonare_free_section_result(&result);
  CHECK(result.form == nullptr);
}

namespace {

// A B A B with distinct pitch classes and partial counts, 8 s per span.
std::vector<float> section_abab_signal(int rate) {
  const float freqs[] = {220.0f, 311.13f, 220.0f, 311.13f};
  const int partials[] = {1, 6, 1, 6};
  std::vector<float> samples;
  for (int span = 0; span < 4; ++span) {
    const int n = 8 * rate;
    for (int i = 0; i < n; ++i) {
      const float t = static_cast<float>(i) / rate;
      float v = 0.0f;
      for (int h = 1; h <= partials[span]; ++h) {
        v += std::sin(2.0f * static_cast<float>(M_PI) * freqs[span] * h * t) / h;
      }
      samples.push_back(0.2f * v);
    }
  }
  return samples;
}

}  // namespace

TEST_CASE("sonare_analyze_sections threshold reaches the boundary picker", "[c_api][sections]") {
  constexpr int kRate = 22050;
  const auto samples = section_abab_signal(kRate);

  const auto run = [&](float threshold) {
    SonareSectionOptions options;
    sonare_section_options_init(&options);
    options.threshold = threshold;
    SonareSectionResult result;
    std::memset(&result, 0xAA, sizeof(result));
    REQUIRE(sonare_analyze_sections(samples.data(), samples.size(), kRate, &options, &result) ==
            SONARE_OK);
    std::vector<SonareSection> sections(result.sections, result.sections + result.section_count);
    sonare_free_section_result(&result);
    return sections;
  };

  // Each run agrees field by field with the core analyzer given the same threshold.
  std::vector<size_t> counts;
  for (const float threshold : {sonare::kSectionBoundaryThreshold, 10.0f}) {
    sonare::SectionConfig config;
    config.boundary_threshold = threshold;
    const sonare::SectionAnalyzer analyzer(
        sonare::Audio::from_vector(std::vector<float>(samples), kRate), config);
    const auto& expected = analyzer.sections();
    const auto actual = run(threshold);
    REQUIRE(actual.size() == expected.size());
    for (size_t i = 0; i < actual.size(); ++i) {
      CHECK(actual[i].type == static_cast<SonareSectionType>(expected[i].type));
      CHECK(actual[i].start_sec == expected[i].start);
      CHECK(actual[i].end_sec == expected[i].end);
      CHECK(actual[i].energy_level == expected[i].energy_level);
      CHECK(actual[i].confidence == expected[i].confidence);
      CHECK(actual[i].group == expected[i].group);
    }
    counts.push_back(actual.size());
  }

  // A threshold no novelty peak reaches leaves fewer boundaries than the default.
  REQUIRE(counts[0] >= 2);
  CHECK(counts[1] < counts[0]);
}

TEST_CASE("sonare_analyze_sections reads NULL options as the defaults", "[c_api][sections]") {
  const auto samples = generate_sine(440.0f, 22050, 1.0f);
  SonareSectionOptions defaults;
  sonare_section_options_init(&defaults);
  SonareSectionResult by_init{};
  SonareSectionResult by_null{};
  REQUIRE(sonare_analyze_sections(samples.data(), samples.size(), 22050, &defaults, &by_init) ==
          SONARE_OK);
  REQUIRE(sonare_analyze_sections(samples.data(), samples.size(), 22050, nullptr, &by_null) ==
          SONARE_OK);
  REQUIRE(by_null.section_count == by_init.section_count);
  for (size_t i = 0; i < by_init.section_count; ++i) {
    CHECK(by_null.sections[i].type == by_init.sections[i].type);
    CHECK(by_null.sections[i].start_sec == by_init.sections[i].start_sec);
    CHECK(by_null.sections[i].end_sec == by_init.sections[i].end_sec);
  }
  CHECK(std::string(by_null.form) == by_init.form);
  sonare_free_section_result(&by_init);
  sonare_free_section_result(&by_null);
}

TEST_CASE("sonare_detect_boundaries reads NULL options as the defaults", "[c_api][sections]") {
  const auto samples = generate_sine(440.0f, 22050, 1.0f);
  SonareBoundaryOptions defaults;
  sonare_boundary_options_init(&defaults);
  SonareBoundaryResult by_init{};
  SonareBoundaryResult by_null{};
  REQUIRE(sonare_detect_boundaries(samples.data(), samples.size(), 22050, &defaults, &by_init) ==
          SONARE_OK);
  REQUIRE(sonare_detect_boundaries(samples.data(), samples.size(), 22050, nullptr, &by_null) ==
          SONARE_OK);
  REQUIRE(by_null.boundary_count == by_init.boundary_count);
  for (size_t i = 0; i < by_init.boundary_count; ++i) {
    CHECK(by_null.boundaries[i].time_sec == by_init.boundaries[i].time_sec);
  }
  REQUIRE(by_null.novelty_length == by_init.novelty_length);
  for (size_t i = 0; i < by_init.novelty_length; ++i) {
    CHECK(by_null.novelty_curve[i] == by_init.novelty_curve[i]);
  }
  sonare_free_boundary_result(&by_init);
  sonare_free_boundary_result(&by_null);
}

TEST_CASE("sonare_analyze_sections refuses a bad threshold", "[c_api][sections]") {
  const auto samples = generate_sine(440.0f, 22050, 1.0f);
  SonareSectionResult result;

  for (const float threshold :
       {-0.1f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
    SonareSectionOptions options;
    sonare_section_options_init(&options);
    options.threshold = threshold;
    std::memset(&result, 0xAA, sizeof(result));
    CHECK(sonare_analyze_sections(samples.data(), samples.size(), 22050, &options, &result) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(result.sections == nullptr);
    CHECK(result.section_count == 0);
    CHECK(std::string(sonare_last_error_message()) ==
          "options.threshold must be finite and at least 0");
  }
}

TEST_CASE("C chord detection defaults to triads, CQT and the HMM", "[c_api][chords]") {
  SonareChordDetectionOptions options;
  sonare_chord_detection_options_init(&options);
  CHECK(options.use_triads_only == 1);
  CHECK(options.chroma_method == SONARE_CHROMA_METHOD_CQT);
  CHECK(options.use_hmm == 1);
}

TEST_CASE("sonare_section_options_init mirrors the core section defaults", "[c_api][sections]") {
  SonareSectionOptions options;
  sonare_section_options_init(&options);
  const sonare::SectionConfig config;
  CHECK(options.n_fft == config.n_fft);
  CHECK(options.hop_length == static_cast<size_t>(config.hop_length));
  CHECK(options.min_section_sec == config.min_section_sec);
  CHECK(options.threshold == sonare::kSectionBoundaryThreshold);
  CHECK(options.threshold == 0.22f);
  // Sections snap to downbeats and keep a minimum length, so they take a lower bar.
  SonareBoundaryOptions boundary;
  sonare_boundary_options_init(&boundary);
  CHECK(options.struct_size == sizeof(SonareSectionOptions));
  CHECK(boundary.struct_size == sizeof(SonareBoundaryOptions));
  CHECK(options.threshold < boundary.threshold);
}

TEST_CASE("analysis option structs are refused until their init sets struct_size",
          "[c_api][sections][boundaries]") {
  const auto samples = generate_sine(440.0f, 22050, 0.5f);
  const auto message = [] { return std::string(sonare_last_error_message()); };

  SonareSectionOptions section{};
  SonareSectionResult sections{};
  CHECK(sonare_analyze_sections(samples.data(), samples.size(), 22050, &section, &sections) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "options.struct_size must be set by sonare_section_options_init");

  SonareBoundaryOptions boundary{};
  SonareBoundaryResult boundaries{};
  CHECK(sonare_detect_boundaries(samples.data(), samples.size(), 22050, &boundary, &boundaries) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "options.struct_size must be set by sonare_boundary_options_init");

  SonareMusicAnalyzeOptions music{};
  char* json = nullptr;
  CHECK(sonare_analyze_json(samples.data(), samples.size(), 22050, &music, &json) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "options.struct_size must be set by sonare_music_analyze_options_init");

  SonareMeterOptions meter{};
  const float beats[] = {0.5f, 1.0f};
  SonareMeterBeats observations{};
  sonare_meter_beats_init(&observations);
  observations.accent = beats;
  observations.beat_count = 2;
  CHECK(sonare_estimate_meter_json(&observations, &meter, &json) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "options.struct_size must be set by sonare_meter_options_init");

  SonareChordDetectionOptions chord{};
  SonareChordAnalysisResult chords{};
  CHECK(sonare_detect_chords(samples.data(), samples.size(), 22050, &chord, &chords) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "options.struct_size must be set by sonare_chord_detection_options_init");
}

TEST_CASE("sonare_detect_boundaries reference_window", "[c_api][boundaries]") {
  const int sample_rate = 22050;
  const float freqs[] = {220.0f, 440.0f, 330.0f, 660.0f};
  const size_t seg = static_cast<size_t>(sample_rate) * 2;
  std::vector<float> samples(seg * 4);
  for (size_t i = 0; i < samples.size(); ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(sample_rate);
    samples[i] = 0.5f * std::sin(2.0f * 3.14159265f * freqs[i / seg] * t);
  }

  SonareBoundaryOptions defaults;

  sonare_boundary_options_init(&defaults);
  REQUIRE(defaults.reference_window_sec == 60.0f);

  auto count = [&](const SonareBoundaryOptions& options, SonareError* err) {
    SonareBoundaryResult result = {};
    *err = sonare_detect_boundaries(samples.data(), samples.size(), sample_rate, &options, &result);
    const size_t n = result.boundary_count;
    sonare_free_boundary_result(&result);
    return n;
  };

  SECTION("invalid values are refused") {
    const float bad[] = {-1.0f, std::numeric_limits<float>::quiet_NaN(),
                         std::numeric_limits<float>::infinity()};
    for (float value : bad) {
      SonareBoundaryOptions options = defaults;
      options.reference_window_sec = value;
      SonareError err = SONARE_OK;
      count(options, &err);
      REQUIRE(err == SONARE_ERROR_INVALID_PARAMETER);
    }
  }

  SECTION("the field is read") {
    SonareBoundaryOptions floor_only = defaults;
    floor_only.absolute_threshold = 0.0f;
    SonareBoundaryOptions frame_ref = floor_only;
    frame_ref.reference_window_sec = 0.0f;
    SonareError err_a = SONARE_OK;
    SonareError err_b = SONARE_OK;
    const size_t with_window = count(floor_only, &err_a);
    const size_t without = count(frame_ref, &err_b);
    REQUIRE(err_a == SONARE_OK);
    REQUIRE(err_b == SONARE_OK);
    REQUIRE(with_window != without);
  }
}

TEST_CASE("quick detection entries name the refused argument", "[c_api][quick][refusal]") {
  const std::vector<float> samples(22050, 0.0f);
  const auto message = [] { return std::string(sonare_last_error_message()); };
  float bpm = 1.0f;
  float* times = nullptr;
  size_t count = 0;

  CHECK(sonare_detect_bpm(samples.data(), samples.size(), 22050, 60.0f, 200.0f, nullptr) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "out_bpm must not be NULL");

  // A refused call leaves a non-NULL out zeroed, and the first NULL in header order is named.
  float* stale = reinterpret_cast<float*>(&bpm);
  CHECK(sonare_detect_beats(samples.data(), samples.size(), 22050, 60.0f, 200.0f, &stale,
                            nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "out_count must not be NULL");
  CHECK(stale == nullptr);
  CHECK(sonare_detect_beats(samples.data(), samples.size(), 22050, 60.0f, 200.0f, nullptr,
                            nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "out_times must not be NULL");

  CHECK(sonare_detect_downbeats(samples.data(), samples.size(), 22050, nullptr, &count) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "out_times must not be NULL");
  CHECK(sonare_detect_onsets(samples.data(), samples.size(), 22050, nullptr, &times, nullptr) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "out_count must not be NULL");

  SonareKey key = {};
  CHECK(sonare_detect_key(samples.data(), samples.size(), 22050, nullptr, nullptr, nullptr) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "out_key must not be NULL");
  (void)key;
}

TEST_CASE("key detection entries name the refused mode list and profile",
          "[c_api][quick][refusal]") {
  const std::vector<float> samples(22050, 0.0f);
  const auto message = [] { return std::string(sonare_last_error_message()); };
  SonareKey key = {};
  const SonareMode good[] = {SONARE_MODE_MAJOR, SONARE_MODE_MINOR};
  const SonareMode bad[] = {SONARE_MODE_MAJOR, static_cast<SonareMode>(7)};
  const auto detect = [&](const SonareMode* modes, size_t mode_count, SonareKeyProfileType profile,
                          SonareKey* out_key) {
    SonareDetectKeyOptions options;
    sonare_detect_key_options_init(&options);
    options.modes = modes;
    options.mode_count = mode_count;
    options.profile_type = profile;
    return sonare_detect_key(samples.data(), samples.size(), 22050, &options, out_key, nullptr);
  };

  CHECK(detect(nullptr, 2, SONARE_KEY_PROFILE_AUTO, &key) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "modes must not be NULL when mode_count is not 0");
  CHECK(detect(bad, 2, SONARE_KEY_PROFILE_AUTO, &key) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "modes[1] must be an integer in [0, 6]");
  CHECK(detect(good, 2, static_cast<SonareKeyProfileType>(7), &key) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "profile_type must be an integer in [-1, 6]");
  CHECK(detect(good, 2, static_cast<SonareKeyProfileType>(-2), &key) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "profile_type must be an integer in [-1, 6]");
  CHECK(detect(good, 2, SONARE_KEY_PROFILE_AUTO, nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "out_key must not be NULL");
  // The mode list is refused before the output, so two bad arguments name the earlier one.
  CHECK(detect(bad, 2, SONARE_KEY_PROFILE_AUTO, nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "modes[1] must be an integer in [0, 6]");

  SonareKeyCandidate* candidates = nullptr;
  size_t count = 0;
  SonareDetectKeyOptions options;
  sonare_detect_key_options_init(&options);
  options.modes = bad;
  options.mode_count = 2;
  CHECK(sonare_detect_key_candidates(samples.data(), samples.size(), 22050, &options, &candidates,
                                     &count, nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "modes[1] must be an integer in [0, 6]");
  options.modes = good;
  CHECK(sonare_detect_key_candidates(samples.data(), samples.size(), 22050, &options, nullptr,
                                     nullptr, nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "out_candidates must not be NULL");
  CHECK(sonare_detect_key_candidates(samples.data(), samples.size(), 22050, &options, &candidates,
                                     nullptr, nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "out_count must not be NULL");
}

TEST_CASE("onset, analysis JSON and meter entries name the refused argument",
          "[c_api][quick][refusal]") {
  const std::vector<float> samples(22050, 0.0f);
  const auto message = [] { return std::string(sonare_last_error_message()); };
  float* times = nullptr;
  size_t count = 0;

  CHECK(sonare_detect_onsets(samples.data(), samples.size(), 22050, nullptr, nullptr, &count) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "out_times must not be NULL");
  SonareOnsetDetectConfig config;
  sonare_onset_detect_config_init(&config);
  config.backtrack = 2;
  CHECK(sonare_detect_onsets(samples.data(), samples.size(), 22050, &config, &times, &count) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "config.backtrack must be an integer in [0, 1]");
  config.backtrack = 0;
  CHECK(sonare_detect_onsets(samples.data(), samples.size(), 22050, &config, nullptr, nullptr) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "out_times must not be NULL");

  char* json = nullptr;
  CHECK(sonare_analyze_json(samples.data(), samples.size(), 22050, nullptr, nullptr) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "out_json must not be NULL");
  SonareMusicAnalyzeOptions options;
  sonare_music_analyze_options_init(&options);
  options.struct_size = 0;
  CHECK(sonare_analyze_json(samples.data(), samples.size(), 22050, &options, &json) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "options.struct_size must be set by sonare_music_analyze_options_init");
  sonare_music_analyze_options_init(&options);
  options.meter_candidate_numerator_count = SONARE_MAX_METER_CANDIDATE_NUMERATORS + 1;
  CHECK(sonare_analyze_json(samples.data(), samples.size(), 22050, &options, &json) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "options.meter_candidate_numerator_count must be an integer in [0, " +
                         std::to_string(SONARE_MAX_METER_CANDIDATE_NUMERATORS) + "]");
  sonare_music_analyze_options_init(&options);
  CHECK(sonare_analyze_json(samples.data(), samples.size(), 22050, &options, nullptr) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "out_json must not be NULL");

  const float beats[] = {0.5f, 1.0f};
  SonareMeterOptions meter;
  sonare_meter_options_init(&meter);
  SonareMeterBeats observations{};
  sonare_meter_beats_init(&observations);
  observations.accent = beats;
  observations.beat_count = 2;
  CHECK(sonare_estimate_meter_json(nullptr, &meter, &json) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "beats must not be NULL");
  SonareMeterBeats no_accent = observations;
  no_accent.accent = nullptr;
  CHECK(sonare_estimate_meter_json(&no_accent, &meter, &json) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "beats.accent must not be NULL when beats.beat_count is not 0");
  char* by_null = nullptr;
  char* by_init = nullptr;
  REQUIRE(sonare_estimate_meter_json(&observations, nullptr, &by_null) == SONARE_OK);
  REQUIRE(sonare_estimate_meter_json(&observations, &meter, &by_init) == SONARE_OK);
  CHECK(std::string(by_null) == by_init);
  sonare_free_string(by_null);
  sonare_free_string(by_init);
  meter.candidate_numerator_count = std::numeric_limits<size_t>::max();
  CHECK(sonare_estimate_meter_json(&observations, &meter, &json) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "options.candidate_numerator_count must be an integer in [0, " +
                         std::to_string(SONARE_MAX_METER_CANDIDATE_NUMERATORS) + "]");
  sonare_meter_options_init(&meter);
  CHECK(sonare_estimate_meter_json(&observations, &meter, nullptr) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "out_json must not be NULL");
  // With every pointer NULL the required record is named first.
  CHECK(sonare_estimate_meter_json(nullptr, nullptr, nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "beats must not be NULL");
}
