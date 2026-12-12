/// @file sonare_c_polyphony_test.cpp
/// @brief Tests for the polyphonic editing C API: the analysis handle, what it
///        reports, the one field a host writes, and the render back to audio.
///
/// The C++ chain is the oracle for everything the wrapper only forwards. Comparing
/// against it is exact rather than tolerant: the wrapper copies, it does not compute,
/// so a render that merely agrees closely has been recomputed somewhere.
///
/// The fixture is a fifth whose partials collide -- E4's 3rd and B4's 2nd land in one
/// bin at this framing -- so the chain the handle wraps has a shared bin to divide
/// and is not exercising its trivial path.

#include <sonare/sonare_c.h>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "util/constants.h"

#ifdef SONARE_WITH_PITCH_EDITOR

#include "core/audio.h"
#include "editing/polyphony/polyphonic_edit.h"

// Matches the C wrapper's opaque handle definition for constructing malformed stored analysis.
struct SonarePolyphonicAnalysis {
  sonare::editing::polyphony::PolyphonicAnalysis analysis;
};

TEST_CASE("Polyphonic readers report malformed stored analysis", "[c_polyphony_error_path]") {
  SonarePolyphonicAnalysis handle{};
  handle.analysis.notes.resize(1);
  constexpr float kUntouched = 7.0f;
  float out = kUntouched;
  size_t count = 1;
  const char* message = nullptr;

  SECTION("Missing note mask") {
    message = "analysis has no mask for the requested note";
    CHECK(sonare_polyphonic_note_salience(&handle, 0, &out, 1, &count) ==
          SONARE_ERROR_INVALID_STATE);
  }

  SECTION("Invalid ridge reference") {
    handle.analysis.masks.notes.resize(1);
    handle.analysis.masks.notes.front().ridge_index = 0;
    message = "analysis note mask references a missing ridge";
    CHECK(sonare_polyphonic_note_salience(&handle, 0, &out, 1, &count) ==
          SONARE_ERROR_INVALID_STATE);
  }

  SECTION("Inconsistent inharmonicity fit") {
    handle.analysis.inharmonicity_fit.resize(2);
    message = "analysis inharmonicity fit does not match the note count";
    CHECK(sonare_polyphonic_note_inharmonicity(&handle, &out, 1, &count) ==
          SONARE_ERROR_INVALID_STATE);
  }

  CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_STATE);
  CHECK(std::string(sonare_last_error_message()) == message);
  CHECK(count == 0);
  CHECK(out == kUntouched);
}

namespace {

constexpr int kSampleRate = 44100;

/// @brief A config prepared the way the header asks, so every field holds its default.
SonarePolyphonicConfig initialized_config() {
  SonarePolyphonicConfig config;
  sonare_polyphonic_config_init(&config);
  return config;
}
constexpr size_t kSourceSamples = 22050;
constexpr int kPartials = 10;
constexpr float kLowHz = 329.6276f;
constexpr float kHighHz = 493.8833f;

/// @brief The sentinel a refused ridge returns, and the 0 it is not.
constexpr float kRefused = -1.0f;

/// @brief C3 and a sampled piano's own stretch there, which is inside the register
///        the fit reaches at this chain's framing.
constexpr float kStretchedHz = 130.8128f;
constexpr float kStretchedB = 1.130e-4f;
constexpr int kStretchedPartials = 20;

/// @brief A declared stretch no stage arrives at on its own, so a note's effective
///        stretch says whether a fit or the fallback placed its claims.
constexpr float kDeclaredStretch = 1.0e-5f;

void add_tone(std::vector<float>& into, float f0_hz, double inharmonicity = 0.0,
              int n_partials = kPartials) {
  const double nyquist = 0.5 * static_cast<double>(kSampleRate);
  for (int h = 1; h <= n_partials; ++h) {
    const double hd = static_cast<double>(h);
    const double hz = hd * static_cast<double>(f0_hz) * std::sqrt(1.0 + inharmonicity * hd * hd);
    if (hz >= nyquist) break;
    const double phase = 0.37 * static_cast<double>(h) * static_cast<double>(h);
    const float level = 0.25f / static_cast<float>(h);
    for (size_t i = 0; i < into.size(); ++i) {
      into[i] += level * static_cast<float>(
                             std::sin(sonare::constants::kTwoPiD * hz * static_cast<double>(i) /
                                          static_cast<double>(kSampleRate) +
                                      phase));
    }
  }
}

std::vector<float> chord() {
  std::vector<float> samples(kSourceSamples, 0.0f);
  add_tone(samples, kLowHz);
  add_tone(samples, kHighHz);
  return samples;
}

/// @brief One stretched note, isolated, at the pitch the fit's reach covers.
std::vector<float> stretched_tone() {
  std::vector<float> samples(kSourceSamples, 0.0f);
  add_tone(samples, kStretchedHz, kStretchedB, kStretchedPartials);
  return samples;
}

/// @brief Owns a handle for the duration of a scope, so an assertion that fails
///        mid-test still releases it.
class Handle {
 public:
  explicit Handle(const SonarePolyphonicConfig* config, const std::vector<float>& samples) {
    error_ = sonare_polyphonic_analyze(samples.data(), samples.size(), kSampleRate, config, &ptr_);
  }
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  ~Handle() { sonare_polyphonic_analysis_destroy(ptr_); }

  SonareError error() const { return error_; }
  SonarePolyphonicAnalysis* get() const { return ptr_; }

 private:
  SonarePolyphonicAnalysis* ptr_ = nullptr;
  SonareError error_ = SONARE_OK;
};

/// @brief Renders a handle and returns the samples, releasing the library's array.
std::vector<float> render(SonarePolyphonicAnalysis* analysis,
                          const SonareNoteRenderConfig* config = nullptr) {
  float* out = nullptr;
  size_t length = 0;
  REQUIRE(sonare_polyphonic_render(analysis, config, &out, &length) == SONARE_OK);
  std::vector<float> samples(out, out + length);
  sonare_free_floats(out);
  return samples;
}

size_t note_count_of(SonarePolyphonicAnalysis* analysis) {
  size_t count = 0;
  REQUIRE(sonare_polyphonic_note_count(analysis, &count) == SONARE_OK);
  return count;
}

std::vector<SonareNoteObject> notes_of(SonarePolyphonicAnalysis* analysis) {
  std::vector<SonareNoteObject> notes(note_count_of(analysis));
  size_t written = 0;
  REQUIRE(sonare_polyphonic_notes(analysis, notes.data(), notes.size(), &written) == SONARE_OK);
  REQUIRE(written == notes.size());
  return notes;
}

/// @brief The per-note stretch the handle reports, read into a buffer four longer
///        than the note count so a writer running past the count is visible.
std::vector<float> inharmonicity_of(SonarePolyphonicAnalysis* analysis) {
  std::vector<float> out(note_count_of(analysis) + 4, -99.0f);
  size_t written = 0;
  REQUIRE(sonare_polyphonic_note_inharmonicity(analysis, out.data(), out.size(), &written) ==
          SONARE_OK);
  for (size_t i = written; i < out.size(); ++i) REQUIRE(out[i] == -99.0f);
  out.resize(written);
  return out;
}

/// @brief The C++ chain over the same audio, which is the oracle for a wrapper
///        that copies rather than computes.
sonare::editing::polyphony::PolyphonicAnalysis chain_over(
    const std::vector<float>& samples,
    const sonare::editing::polyphony::PolyphonicEditConfig& config) {
  return sonare::editing::polyphony::analyze_polyphonic(
      sonare::Audio::from_buffer(samples.data(), samples.size(), kSampleRate), config);
}

/// @brief The core config an isolated stretched tone is fitted under, and the C
///        struct that has to resolve onto it.
sonare::editing::polyphony::PolyphonicEditConfig fitted_core_config() {
  sonare::editing::polyphony::PolyphonicEditConfig config;
  config.extraction.estimation.max_polyphony = 1;
  config.masks.inharmonicity = kDeclaredStretch;
  config.estimate_inharmonicity = true;
  return config;
}

SonarePolyphonicConfig fitted_c_config() {
  SonarePolyphonicConfig config = initialized_config();
  config.max_polyphony = 1;
  config.inharmonicity = kDeclaredStretch;
  config.estimate_inharmonicity = 1;
  return config;
}

/// @brief One pitch struck at 0 s and again at 3x the level while the first is still
///        sounding, each strike decaying on its own.
std::vector<float> restruck_tone() {
  constexpr double kRestrikeSec = 0.45;
  constexpr double kDecayPerSec = 1.5;
  constexpr double kAttackSec = 0.02;
  std::vector<float> samples(static_cast<size_t>(0.9 * kSampleRate), 0.0f);
  std::vector<float> tone(samples.size(), 0.0f);
  add_tone(tone, kLowHz);
  const size_t restrike = static_cast<size_t>(kRestrikeSec * kSampleRate);
  for (size_t i = 0; i < samples.size(); ++i) {
    const double t = static_cast<double>(i) / kSampleRate;
    double gain = std::exp(-kDecayPerSec * t);
    if (i >= restrike) {
      const double since = t - kRestrikeSec;
      gain += 3.0 * std::min(1.0, since / kAttackSec) * std::exp(-kDecayPerSec * since);
    }
    samples[i] = tone[i] * static_cast<float>(gain);
  }
  return samples;
}

size_t restruck_note_count(const SonarePolyphonicConfig& config) {
  const std::vector<float> samples = restruck_tone();
  SonarePolyphonicAnalysis* analysis = nullptr;
  REQUIRE(sonare_polyphonic_analyze(samples.data(), samples.size(), kSampleRate, &config,
                                    &analysis) == SONARE_OK);
  const size_t count = note_count_of(analysis);
  sonare_polyphonic_analysis_destroy(analysis);
  return count;
}

}  // namespace

TEST_CASE("the polyphonic handle reports what the chain found", "[c_api][polyphony]") {
  const std::vector<float> samples = chord();
  const Handle handle(nullptr, samples);
  REQUIRE(handle.error() == SONARE_OK);
  REQUIRE(handle.get() != nullptr);

  // Two tones, so the fixture the rest of this file relies on resolved as two notes;
  // otherwise every count below would be comparing one note against itself.
  REQUIRE(note_count_of(handle.get()) == 2);

  size_t frames = 0;
  REQUIRE(sonare_polyphonic_frame_count(handle.get(), &frames) == SONARE_OK);
  REQUIRE(frames > 1);

  SECTION("every note comes back with the identity edit") {
    for (const SonareNoteObject& note : notes_of(handle.get())) {
      CHECK(note.onset_sample < note.offset_sample);
      CHECK(note.frame_start < note.frame_end);
      CHECK(note.median_hz > 0.0f);
      CHECK(note.edit.pitch_semitones == 0.0f);
      CHECK(note.edit.gain_db == 0.0f);
      CHECK(note.edit.time_offset_samples == 0);
      CHECK(note.edit.muted == 0);
      CHECK(note.edit.amplitude_envelope_count == 0);
      // No pool to index through, which the header states rather than leaving to be
      // inferred from a zero that might have been an offset.
      CHECK(note.amplitude_offset == 0);
      CHECK(note.edit.amplitude_envelope_offset == 0);
    }
  }

  SECTION("a buffer shorter than the note count is clamped, not refused") {
    SonareNoteObject one{};
    size_t written = 0;
    REQUIRE(sonare_polyphonic_notes(handle.get(), &one, 1, &written) == SONARE_OK);
    REQUIRE(written == 1);
    // A zero capacity writes nothing and needs no buffer, which is how a caller
    // sizes one without a separate count call.
    written = 99;
    REQUIRE(sonare_polyphonic_notes(handle.get(), nullptr, 0, &written) == SONARE_OK);
    REQUIRE(written == 0);
  }

  SECTION("the three per-note curves span the note and nothing else") {
    const std::vector<SonareNoteObject> notes = notes_of(handle.get());
    for (size_t i = 0; i < notes.size(); ++i) {
      const size_t span = static_cast<size_t>(notes[i].frame_end - notes[i].frame_start);
      REQUIRE(span > 0);
      std::vector<float> curve(span + 4, -1.0f);
      size_t written = 0;

      REQUIRE(sonare_polyphonic_note_f0(handle.get(), i, curve.data(), curve.size(), &written) ==
              SONARE_OK);
      REQUIRE(written == span);
      for (size_t k = 0; k < written; ++k) CHECK(curve[k] > 0.0f);

      REQUIRE(sonare_polyphonic_note_amplitude(handle.get(), i, curve.data(), curve.size(),
                                               &written) == SONARE_OK);
      REQUIRE(written == span);
      for (size_t k = 0; k < written; ++k) CHECK(curve[k] >= 0.0f);

      REQUIRE(sonare_polyphonic_note_salience(handle.get(), i, curve.data(), curve.size(),
                                              &written) == SONARE_OK);
      REQUIRE(written == span);
      // The salience curve is the ridge's, read through the ridge's own start. A
      // misalignment there would leave the zeros this asserts against.
      bool any_positive = false;
      for (size_t k = 0; k < written; ++k) {
        CHECK(curve[k] >= 0.0f);
        if (curve[k] > 0.0f) any_positive = true;
      }
      CHECK(any_positive);
    }
  }

  SECTION("the per-frame voice count is one per frame") {
    std::vector<int32_t> counts(frames + 4, -1);
    size_t written = 0;
    REQUIRE(sonare_polyphonic_polyphony(handle.get(), counts.data(), counts.size(), &written) ==
            SONARE_OK);
    REQUIRE(written == frames);
    for (size_t i = 0; i < written; ++i) CHECK(counts[i] >= 0);
  }
}

TEST_CASE("the polyphonic handle forwards the chain exactly", "[c_api][polyphony]") {
  const std::vector<float> samples = chord();
  const sonare::Audio audio =
      sonare::Audio::from_buffer(samples.data(), samples.size(), kSampleRate);
  const sonare::editing::polyphony::PolyphonicAnalysis want =
      sonare::editing::polyphony::analyze_polyphonic(audio);
  const sonare::Audio wanted_render = sonare::editing::polyphony::render_polyphonic(want);

  const Handle handle(nullptr, samples);
  REQUIRE(handle.error() == SONARE_OK);
  REQUIRE(note_count_of(handle.get()) == want.notes.size());

  const std::vector<float> got = render(handle.get());
  REQUIRE(got.size() == wanted_render.size());
  // Exact: the wrapper copies rather than computes, so anything but equality means a
  // second code path reached the samples.
  for (size_t i = 0; i < got.size(); ++i) REQUIRE(got[i] == wanted_render[i]);

  SECTION("and an initialized config is the NULL config") {
    const SonarePolyphonicConfig config = initialized_config();
    const Handle seeded(&config, samples);
    REQUIRE(seeded.error() == SONARE_OK);
    const std::vector<float> got_seeded = render(seeded.get());
    REQUIRE(got_seeded.size() == wanted_render.size());
    for (size_t i = 0; i < got_seeded.size(); ++i) REQUIRE(got_seeded[i] == wanted_render[i]);
  }

  SECTION("and a config field reaches the stage it belongs to") {
    SonarePolyphonicConfig config = initialized_config();
    config.hop_length = 1024;
    const Handle wider(&config, samples);
    REQUIRE(wider.error() == SONARE_OK);
    size_t wide_frames = 0;
    size_t default_frames = 0;
    REQUIRE(sonare_polyphonic_frame_count(wider.get(), &wide_frames) == SONARE_OK);
    REQUIRE(sonare_polyphonic_frame_count(handle.get(), &default_frames) == SONARE_OK);
    // A longer hop is fewer frames. Without this the whole config struct could be
    // dropped on the floor and every other case here would still pass.
    REQUIRE(wide_frames < default_frames);
  }

  SECTION("and tonality 0 turns the tonality weighting off") {
    sonare::editing::polyphony::PolyphonicEditConfig untoned;
    untoned.extraction.spectrum.use_tonality = false;
    const sonare::Audio wanted_untoned = sonare::editing::polyphony::render_polyphonic(
        sonare::editing::polyphony::analyze_polyphonic(audio, untoned));

    SonarePolyphonicConfig config = initialized_config();
    config.tonality = 0;
    const Handle off(&config, samples);
    REQUIRE(off.error() == SONARE_OK);
    const std::vector<float> got_off = render(off.get());
    REQUIRE(got_off.size() == wanted_untoned.size());
    for (size_t i = 0; i < got_off.size(); ++i) REQUIRE(got_off[i] == wanted_untoned[i]);
    // Both halves: the weighting has to move the render, or this compares two defaults.
    bool moved = false;
    for (size_t i = 0; i < got_off.size() && !moved; ++i) moved = got_off[i] != wanted_render[i];
    REQUIRE(moved);
  }

  SECTION("and a zero on a floor field is the value zero") {
    // Measured against the chain asked for 0 directly, so a 0 read as the default
    // (50 cents, 140 ms) cannot pass.
    sonare::editing::polyphony::PolyphonicEditConfig zeroed;
    zeroed.extraction.estimation.min_separation_cents = 0.0f;
    zeroed.extraction.ridges.min_duration_ms = 0.0f;
    const sonare::editing::polyphony::PolyphonicAnalysis direct =
        sonare::editing::polyphony::analyze_polyphonic(audio, zeroed);

    SonarePolyphonicConfig config = initialized_config();
    config.min_separation_cents = 0.0f;
    config.min_ridge_duration_ms = 0.0f;
    const Handle floored(&config, samples);
    REQUIRE(floored.error() == SONARE_OK);
    REQUIRE(note_count_of(floored.get()) == direct.notes.size());

    const sonare::Audio wanted_floored = sonare::editing::polyphony::render_polyphonic(direct);
    const std::vector<float> got_floored = render(floored.get());
    REQUIRE(got_floored.size() == wanted_floored.size());
    for (size_t i = 0; i < got_floored.size(); ++i) REQUIRE(got_floored[i] == wanted_floored[i]);
  }
}

TEST_CASE("sonare_polyphonic_config_init sets every documented default", "[c_api][polyphony]") {
  // The header states each default beside its field and the bindings relay them,
  // so they are pinned here against the values written there.
  const SonarePolyphonicConfig c = initialized_config();
  CHECK(c.struct_size == sizeof(SonarePolyphonicConfig));
  CHECK(c.n_fft == 4096);
  CHECK(c.hop_length == 512);
  CHECK(c.win_length == 0);
  CHECK(c.cent_ref_hz == 55.0f);
  CHECK(c.cents_per_bin == 100.0f / 3.0f);
  CHECK(c.cent_max_hz == 8000.0f);
  CHECK(c.tonality == 1);
  CHECK(c.salience_harmonics == 20);
  CHECK(c.f0_min_hz == 55.0f);
  CHECK(c.f0_max_hz == 1760.0f);
  CHECK(c.salience_alpha_hz == 27.0f);
  CHECK(c.salience_beta_hz == 320.0f);
  CHECK(c.salience_inharmonicity == 0.0f);
  CHECK(c.max_polyphony == 4);
  CHECK(c.min_frame_peak_ratio == 0.20f);
  CHECK(c.min_separation_cents == 50.0f);
  CHECK(c.subtraction_factor == 1.0f);
  CHECK(c.max_jump_cents == 50.0f);
  CHECK(c.min_ridge_peak_ratio == 0.10f);
  CHECK(c.min_ridge_duration_ms == 140.0f);
  CHECK(std::isnan(c.reattack_ratio));
  CHECK(c.mask_harmonics == 20);
  CHECK(c.claim_lobes == 1.0f);
  CHECK(c.inharmonicity == 0.0f);
  CHECK(c.estimate_inharmonicity == 0);
  CHECK(c.inharmonicity_min_partials == 3);
  CHECK(c.inharmonicity_max_residual_bins == 0.5f);
  CHECK(c.inharmonicity_max_stretch == 0.03125f);
  CHECK(c.window_frames == 8);
  CHECK(c.min_partial_separation == 0.01f);
  CHECK(c.max_fit_residual == 0.02f);
  CHECK(c.max_weight_modulus == 8.0f);
  CHECK(std::isnan(c.max_refine_hz));
  CHECK(c.f0_tolerance_cents == 50.0f);
  CHECK(c.segmentation_threshold_cents == 50.0f);
  CHECK(c.min_note_ms == 30.0f);
  CHECK(c.reference_hz == 440.0f);

  sonare_polyphonic_config_init(nullptr);
}

TEST_CASE("the edit is the one thing a host writes, and it reaches the render",
          "[c_api][polyphony]") {
  const std::vector<float> samples = chord();
  const Handle handle(nullptr, samples);
  REQUIRE(handle.error() == SONARE_OK);
  REQUIRE(note_count_of(handle.get()) == 2);
  const std::vector<float> unedited = render(handle.get());

  SECTION("a pitch shift on one note changes the render") {
    SonareNoteEdit edit;
    sonare_note_edit_init(&edit);
    edit.pitch_semitones = 1.0f;
    REQUIRE(sonare_polyphonic_set_note_edit(handle.get(), 0, &edit, nullptr, 0) == SONARE_OK);

    // The edit came back, so the handle holds it rather than having validated and
    // dropped it.
    const std::vector<SonareNoteObject> notes = notes_of(handle.get());
    CHECK(notes[0].edit.pitch_semitones == 1.0f);
    CHECK(notes[1].edit.pitch_semitones == 0.0f);

    const std::vector<float> edited = render(handle.get());
    REQUIRE(edited.size() == unedited.size());
    CHECK(std::equal(edited.begin(), edited.end(), unedited.begin()) == false);
  }

  SECTION("an envelope is copied, so the caller's array need not outlive the call") {
    SonareNoteEdit edit;
    sonare_note_edit_init(&edit);
    {
      const std::vector<float> envelope{1.0f, 0.25f, 0.0f};
      REQUIRE(sonare_polyphonic_set_note_edit(handle.get(), 1, &edit, envelope.data(),
                                              envelope.size()) == SONARE_OK);
    }
    const std::vector<SonareNoteObject> notes = notes_of(handle.get());
    CHECK(notes[1].edit.amplitude_envelope_count == 3);
    // A count whose points cannot be fetched would be a field promising what it
    // cannot deliver, so the points come back and are compared to what went in.
    std::vector<float> back(5, -1.0f);
    size_t written = 0;
    REQUIRE(sonare_polyphonic_note_envelope(handle.get(), 1, back.data(), back.size(), &written) ==
            SONARE_OK);
    REQUIRE(written == 3);
    CHECK(back[0] == 1.0f);
    CHECK(back[1] == 0.25f);
    CHECK(back[2] == 0.0f);

    for (float invalid : {-0.25f, std::numeric_limits<float>::quiet_NaN(),
                          std::numeric_limits<float>::infinity()}) {
      const float bad_envelope[] = {1.0f, invalid};
      SonareNoteEdit replacement = edit;
      replacement.gain_db = -6.0f;
      REQUIRE(sonare_polyphonic_set_note_edit(handle.get(), 1, &replacement, bad_envelope,
                                              std::size(bad_envelope)) ==
              SONARE_ERROR_INVALID_PARAMETER);
      CHECK(std::string(sonare_last_error_message()) ==
            "amplitude_envelope[1] must be finite and at least 0");
      CHECK(notes_of(handle.get())[1].edit.gain_db == edit.gain_db);
      REQUIRE(sonare_polyphonic_note_envelope(handle.get(), 1, back.data(), back.size(),
                                              &written) == SONARE_OK);
      REQUIRE(written == 3);
      CHECK(back[0] == 1.0f);
      CHECK(back[1] == 0.25f);
      CHECK(back[2] == 0.0f);
    }
    // The other note never had one, which is what says the read is per note.
    REQUIRE(sonare_polyphonic_note_envelope(handle.get(), 0, back.data(), back.size(), &written) ==
            SONARE_OK);
    CHECK(written == 0);

    const std::vector<float> edited = render(handle.get());
    REQUIRE(edited.size() == unedited.size());
    CHECK(std::equal(edited.begin(), edited.end(), unedited.begin()) == false);
  }

  SECTION("a zero stretch ratio and an uninitialised edit are refused by name") {
    SonareNoteEdit edit;
    sonare_note_edit_init(&edit);
    edit.time_stretch_ratio = 0.0f;
    REQUIRE(sonare_polyphonic_set_note_edit(handle.get(), 0, &edit, nullptr, 0) ==
            SONARE_ERROR_INVALID_PARAMETER);
    CHECK(std::string(sonare_last_error_message()).find("edit.time_stretch_ratio") == 0);

    SonareNoteEdit zeroed{};
    REQUIRE(sonare_polyphonic_set_note_edit(handle.get(), 0, &zeroed, nullptr, 0) ==
            SONARE_ERROR_INVALID_PARAMETER);
    CHECK(std::string(sonare_last_error_message()) ==
          "edit.struct_size must be set by sonare_note_edit_init");
    // The identity edit leaves the render untouched.
    sonare_note_edit_init(&edit);
    REQUIRE(sonare_polyphonic_set_note_edit(handle.get(), 0, &edit, nullptr, 0) == SONARE_OK);
    const std::vector<float> again = render(handle.get());
    REQUIRE(again.size() == unedited.size());
    CHECK(std::equal(again.begin(), again.end(), unedited.begin()));
  }

  SECTION("an edit render would refuse is stored when set and refused by render") {
    SonareNoteEdit kept;
    sonare_note_edit_init(&kept);
    kept.gain_db = -3.0f;
    REQUIRE(sonare_polyphonic_set_note_edit(handle.get(), 0, &kept, nullptr, 0) == SONARE_OK);
    const std::vector<float> before = render(handle.get());
    const float nan = std::numeric_limits<float>::quiet_NaN();
    struct Case {
      float SonareNoteEdit::*field;
      float value;
      const char* subject;
    };
    const Case cases[] = {
        {&SonareNoteEdit::pitch_semitones, nan, "edit.pitch_semitones"},
        {&SonareNoteEdit::gain_db, nan, "edit.gain_db"},
        {&SonareNoteEdit::gain_db, 1000.0f, "edit.gain_db"},
        {&SonareNoteEdit::formant_semitones, nan, "edit.formant_semitones"},
        {&SonareNoteEdit::vibrato_depth_change, nan, "edit.vibrato_depth_change"},
        {&SonareNoteEdit::drift_change, nan, "edit.drift_change"},
    };
    const auto render_refused = [&] {
      float* out = nullptr;
      size_t length = 0;
      return sonare_polyphonic_render(handle.get(), nullptr, &out, &length) ==
             SONARE_ERROR_INVALID_PARAMETER;
    };
    for (const Case& c : cases) {
      CAPTURE(c.subject, c.value);
      SonareNoteEdit bad;
      sonare_note_edit_init(&bad);
      bad.*c.field = c.value;
      REQUIRE(sonare_polyphonic_set_note_edit(handle.get(), 0, &bad, nullptr, 0) == SONARE_OK);
      CHECK(render_refused());
    }
    const float overflow_envelope[] = {std::numeric_limits<float>::max()};
    SonareNoteEdit loud;
    sonare_note_edit_init(&loud);
    loud.gain_db = 20.0f;
    REQUIRE(sonare_polyphonic_set_note_edit(handle.get(), 0, &loud, overflow_envelope, 1) ==
            SONARE_OK);
    CHECK(render_refused());
    // Replacing the stored edit with a valid one renders as it did before.
    REQUIRE(sonare_polyphonic_set_note_edit(handle.get(), 0, &kept, nullptr, 0) == SONARE_OK);
    const std::vector<float> after = render(handle.get());
    REQUIRE(after.size() == before.size());
    CHECK(std::equal(after.begin(), after.end(), before.begin()));
  }

  SECTION("an edit is replaced rather than merged") {
    SonareNoteEdit edit;
    sonare_note_edit_init(&edit);
    edit.gain_db = -6.0f;
    REQUIRE(sonare_polyphonic_set_note_edit(handle.get(), 0, &edit, nullptr, 0) == SONARE_OK);
    REQUIRE(sonare_polyphonic_set_note_edit(handle.get(), 0, nullptr, nullptr, 0) == SONARE_OK);
    CHECK(notes_of(handle.get())[0].edit.gain_db == 0.0f);
    const std::vector<float> again = render(handle.get());
    CHECK(std::equal(again.begin(), again.end(), unedited.begin()));
  }
}

TEST_CASE("the polyphonic C API refuses what it cannot do", "[c_api][polyphony]") {
  const std::vector<float> samples = chord();

  SECTION("analysis") {
    SonarePolyphonicAnalysis* out = nullptr;
    CHECK(sonare_polyphonic_analyze(samples.data(), samples.size(), kSampleRate, nullptr,
                                    nullptr) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(sonare_polyphonic_analyze(nullptr, 0, kSampleRate, nullptr, &out) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(out == nullptr);
    CHECK(sonare_polyphonic_analyze(samples.data(), 0, kSampleRate, nullptr, &out) ==
          SONARE_ERROR_INVALID_PARAMETER);

    // A zeroed struct was never initialized, so it is refused rather than read as
    // the defaults.
    SonarePolyphonicConfig config{};
    CHECK(sonare_polyphonic_analyze(samples.data(), samples.size(), kSampleRate, &config, &out) ==
          SONARE_ERROR_INVALID_PARAMETER);
    config = initialized_config();
    config.struct_size = sizeof(SonarePolyphonicConfig) - 1;
    CHECK(sonare_polyphonic_analyze(samples.data(), samples.size(), kSampleRate, &config, &out) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(std::string(sonare_last_error_message()) ==
          "config.struct_size must be set by sonare_polyphonic_config_init");
    CHECK(out == nullptr);
  }

  SECTION("a field outside its range, 0 included where 0 is not a value") {
    struct NamedField {
      const char* what;
      void (*set)(SonarePolyphonicConfig&);
    };
    const NamedField fields[] = {
        {"n_fft 0", [](SonarePolyphonicConfig& c) { c.n_fft = 0; }},
        {"hop_length 0", [](SonarePolyphonicConfig& c) { c.hop_length = 0; }},
        {"win_length above n_fft", [](SonarePolyphonicConfig& c) { c.win_length = c.n_fft + 1; }},
        {"cents_per_bin 0", [](SonarePolyphonicConfig& c) { c.cents_per_bin = 0.0f; }},
        {"f0_min_hz 0", [](SonarePolyphonicConfig& c) { c.f0_min_hz = 0.0f; }},
        {"max_polyphony 0", [](SonarePolyphonicConfig& c) { c.max_polyphony = 0; }},
        {"max_polyphony -1", [](SonarePolyphonicConfig& c) { c.max_polyphony = -1; }},
        {"min_frame_peak_ratio -1",
         [](SonarePolyphonicConfig& c) { c.min_frame_peak_ratio = -1.0f; }},
        {"min_separation_cents -1",
         [](SonarePolyphonicConfig& c) { c.min_separation_cents = -1.0f; }},
        {"subtraction_factor 0", [](SonarePolyphonicConfig& c) { c.subtraction_factor = 0.0f; }},
        {"max_jump_cents 0", [](SonarePolyphonicConfig& c) { c.max_jump_cents = 0.0f; }},
        {"min_ridge_peak_ratio -1",
         [](SonarePolyphonicConfig& c) { c.min_ridge_peak_ratio = -1.0f; }},
        {"min_ridge_duration_ms -1",
         [](SonarePolyphonicConfig& c) { c.min_ridge_duration_ms = -1.0f; }},
        {"mask_harmonics 0", [](SonarePolyphonicConfig& c) { c.mask_harmonics = 0; }},
        {"claim_lobes 0", [](SonarePolyphonicConfig& c) { c.claim_lobes = 0.0f; }},
        {"window_frames 0", [](SonarePolyphonicConfig& c) { c.window_frames = 0; }},
        {"max_fit_residual 0", [](SonarePolyphonicConfig& c) { c.max_fit_residual = 0.0f; }},
        {"f0_tolerance_cents 0", [](SonarePolyphonicConfig& c) { c.f0_tolerance_cents = 0.0f; }},
        {"reference_hz 0", [](SonarePolyphonicConfig& c) { c.reference_hz = 0.0f; }},
        {"win_length past the int range",
         [](SonarePolyphonicConfig& c) {
           c.win_length = static_cast<size_t>(std::numeric_limits<int32_t>::max()) + 1;
         }},
        {"hop_length past the int range",
         [](SonarePolyphonicConfig& c) {
           c.hop_length = static_cast<size_t>(std::numeric_limits<int32_t>::max()) + 1;
         }},
        {"max_refine_hz 0", [](SonarePolyphonicConfig& c) { c.max_refine_hz = 0.0f; }},
    };
    for (const NamedField& field : fields) {
      INFO(field.what);
      SonarePolyphonicConfig config = initialized_config();
      field.set(config);
      SonarePolyphonicAnalysis* out = nullptr;
      CHECK(sonare_polyphonic_analyze(samples.data(), samples.size(), kSampleRate, &config, &out) ==
            SONARE_ERROR_INVALID_PARAMETER);
      CHECK(out == nullptr);
    }
  }

  SECTION("a NULL handle, and a note index the analysis does not have") {
    size_t count = 99;
    size_t frames = 99;
    float curve = 0.0f;
    CHECK(sonare_polyphonic_note_count(nullptr, &count) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(sonare_polyphonic_frame_count(nullptr, &frames) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(sonare_polyphonic_notes(nullptr, nullptr, 0, &count) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(sonare_polyphonic_note_f0(nullptr, 0, &curve, 1, &count) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(sonare_polyphonic_render(nullptr, nullptr, nullptr, nullptr) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(sonare_polyphonic_set_note_edit(nullptr, 0, nullptr, nullptr, 0) ==
          SONARE_ERROR_INVALID_PARAMETER);

    const Handle handle(nullptr, samples);
    REQUIRE(handle.error() == SONARE_OK);
    const size_t past_end = note_count_of(handle.get());
    CHECK(sonare_polyphonic_note_f0(handle.get(), past_end, &curve, 1, &count) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(count == 0);
    CHECK(sonare_polyphonic_note_amplitude(handle.get(), past_end, &curve, 1, &count) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(sonare_polyphonic_note_salience(handle.get(), past_end, &curve, 1, &count) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(sonare_polyphonic_note_envelope(handle.get(), past_end, &curve, 1, &count) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(sonare_polyphonic_set_note_edit(handle.get(), past_end, nullptr, nullptr, 0) ==
          SONARE_ERROR_INVALID_PARAMETER);
    // An envelope count with no array is a caller error rather than an empty envelope.
    CHECK(sonare_polyphonic_set_note_edit(handle.get(), 0, nullptr, nullptr, 3) ==
          SONARE_ERROR_INVALID_PARAMETER);
  }

  SECTION("destroying a NULL handle") { sonare_polyphonic_analysis_destroy(nullptr); }
}

TEST_CASE("the stretch fit crosses as one entry per note, or not at all", "[c_api][polyphony]") {
  // Three answers, not two. An empty array says the fit never ran; -1 says it ran
  // and would not commit; a non-negative value is a measurement. A host handed
  // only the effective stretch could not separate the second from the third,
  // because a refused note carries the declared value and that defaults to the
  // same 0 a fit of the harmonic series returns.
  const std::vector<float> samples = chord();

  SECTION("not asked for") {
    const Handle handle(nullptr, samples);
    REQUIRE(handle.error() == SONARE_OK);
    REQUIRE(note_count_of(handle.get()) > 0);
    // A capacity is offered and nothing is written, so the zero is the fit's
    // absence rather than a buffer the call could not fill.
    std::vector<float> out(8, -99.0f);
    size_t written = 99;
    REQUIRE(sonare_polyphonic_note_inharmonicity(handle.get(), out.data(), out.size(), &written) ==
            SONARE_OK);
    REQUIRE(written == 0);
    for (const float value : out) REQUIRE(value == -99.0f);
  }

  SECTION("asked for") {
    SonarePolyphonicConfig config = initialized_config();
    config.estimate_inharmonicity = 1;
    config.inharmonicity = kDeclaredStretch;
    const Handle handle(&config, samples);
    REQUIRE(handle.error() == SONARE_OK);

    sonare::editing::polyphony::PolyphonicEditConfig core;
    core.masks.inharmonicity = kDeclaredStretch;
    core.estimate_inharmonicity = true;
    const sonare::editing::polyphony::PolyphonicAnalysis want = chain_over(samples, core);
    REQUIRE(!want.notes.empty());
    REQUIRE(want.inharmonicity_fit.size() == want.notes.size());

    const std::vector<float> got = inharmonicity_of(handle.get());
    // One entry per note whatever happened to each, and exact rather than close:
    // the wrapper copies, so anything but equality means a second code path
    // reached the values.
    REQUIRE(got.size() == note_count_of(handle.get()));
    REQUIRE(got == want.inharmonicity_fit);
    for (size_t i = 0; i < got.size(); ++i) {
      INFO("note " << i << ": " << got[i]);
      REQUIRE(std::isfinite(got[i]));
      REQUIRE((got[i] == kRefused || got[i] >= 0.0f));
    }
  }
}

TEST_CASE("a fitted stretch and a refused one are different answers at the C door",
          "[c_api][polyphony]") {
  // The value case. Without it every assertion about this accessor is about an
  // array's length, and a wrapper that reported the declared value for every note
  // would pass all of them.
  const std::vector<float> samples = stretched_tone();
  const sonare::editing::polyphony::PolyphonicAnalysis want =
      chain_over(samples, fitted_core_config());

  INFO("the chain found " << want.notes.size() << " notes");
  REQUIRE(want.notes.size() == 1);
  REQUIRE(want.inharmonicity_fit.size() == 1);

  SECTION("a fit the material supports") {
    // The fixture's premise, stated against the oracle so a fit that did not reach
    // this material fails as a statement about the material.
    INFO("the chain fitted " << want.inharmonicity_fit[0]);
    REQUIRE(want.inharmonicity_fit[0] != kRefused);
    REQUIRE(want.inharmonicity_fit[0] >= 0.0f);
    REQUIRE(want.inharmonicity_fit[0] != kDeclaredStretch);

    const SonarePolyphonicConfig config = fitted_c_config();
    const Handle handle(&config, samples);
    REQUIRE(handle.error() == SONARE_OK);
    REQUIRE(note_count_of(handle.get()) == want.notes.size());
    const std::vector<float> got = inharmonicity_of(handle.get());
    REQUIRE(got == want.inharmonicity_fit);
  }

  SECTION("a refusal the configuration forces") {
    // More partials than the twenty claims the geometry places, so the refusal is
    // attributable to the threshold rather than to the material.
    SonarePolyphonicConfig config = fitted_c_config();
    config.inharmonicity_min_partials = 128;
    const Handle handle(&config, samples);
    REQUIRE(handle.error() == SONARE_OK);

    const std::vector<float> got = inharmonicity_of(handle.get());
    REQUIRE(got.size() == 1);
    INFO("returned " << got[0]);
    REQUIRE(got[0] == kRefused);
    // Both halves: 0 is a fitted result meaning the harmonic series, and a build
    // returning it here would send a host to the ideal series where it meant to
    // read the declared value.
    REQUIRE(got[0] != 0.0f);

    sonare::editing::polyphony::PolyphonicEditConfig core = fitted_core_config();
    core.inharmonicity.min_partials = 128;
    REQUIRE(got == chain_over(samples, core).inharmonicity_fit);
  }
}

TEST_CASE("the fit's four fields start at the core's defaults and reach the core",
          "[c_api][polyphony]") {
  // A field silently dropped would produce a correct-looking array measured under
  // something the caller did not ask for, so each is read off both ends: the value
  // init gives it, and a value the core answers differently for.
  const std::vector<float> samples = stretched_tone();

  SECTION("init sets the core's default on all four") {
    const SonarePolyphonicConfig config = fitted_c_config();
    const Handle handle(&config, samples);
    REQUIRE(handle.error() == SONARE_OK);
    REQUIRE(inharmonicity_of(handle.get()) ==
            chain_over(samples, fitted_core_config()).inharmonicity_fit);
  }

  SECTION("each threshold moved past what the material supplies refuses the note") {
    struct NamedForced {
      const char* what;
      SonarePolyphonicConfig config;
      sonare::editing::polyphony::PolyphonicEditConfig core;
    };
    std::vector<NamedForced> forced;
    {
      NamedForced entry{"more partials than the claim count places", fitted_c_config(),
                        fitted_core_config()};
      entry.config.inharmonicity_min_partials = 128;
      entry.core.inharmonicity.min_partials = 128;
      forced.push_back(entry);
    }
    {
      NamedForced entry{"a misfit ceiling under the fit's own rounding", fitted_c_config(),
                        fitted_core_config()};
      entry.config.inharmonicity_max_residual_bins = 1e-6f;
      entry.core.inharmonicity.max_residual_bins = 1e-6f;
      forced.push_back(entry);
    }
    {
      NamedForced entry{"a stretch ceiling under the one synthesised", fitted_c_config(),
                        fitted_core_config()};
      entry.config.inharmonicity_max_stretch = 1e-6f;
      entry.core.inharmonicity.max_inharmonicity = 1e-6f;
      forced.push_back(entry);
    }

    for (const NamedForced& entry : forced) {
      INFO(entry.what);
      const Handle handle(&entry.config, samples);
      REQUIRE(handle.error() == SONARE_OK);
      const std::vector<float> got = inharmonicity_of(handle.get());
      REQUIRE(got.size() == 1);
      INFO("returned " << got[0]);
      REQUIRE(got[0] == kRefused);
      REQUIRE(got[0] != 0.0f);
      REQUIRE(got == chain_over(samples, entry.core).inharmonicity_fit);
    }
  }

  SECTION("a value outside the core's range is refused, and only where the fit runs") {
    // 0 is read literally, so it is refused with the other out-of-range counts. And a
    // field read only when the fit was asked for refuses nobody who did not ask.
    std::vector<std::pair<const char*, SonarePolyphonicConfig>> rejected;
    for (const int32_t partials : {0, 1, 129}) {
      SonarePolyphonicConfig config = initialized_config();
      config.inharmonicity_min_partials = partials;
      rejected.emplace_back("a partial count outside [2, 128]", config);
    }
    for (const float ceiling : {0.0f, -1.0f}) {
      SonarePolyphonicConfig config = initialized_config();
      config.inharmonicity_max_residual_bins = ceiling;
      rejected.emplace_back("a misfit ceiling that is not positive", config);
    }
    for (const float ceiling : {0.0f, -1.0f}) {
      SonarePolyphonicConfig config = initialized_config();
      config.inharmonicity_max_stretch = ceiling;
      rejected.emplace_back("a stretch ceiling that is not positive", config);
    }

    for (const auto& entry : rejected) {
      INFO(entry.first);
      SonarePolyphonicConfig off = entry.second;
      off.estimate_inharmonicity = 0;
      const Handle unread(&off, samples);
      REQUIRE(unread.error() == SONARE_OK);

      SonarePolyphonicConfig on = entry.second;
      on.estimate_inharmonicity = 1;
      SonarePolyphonicAnalysis* out = nullptr;
      REQUIRE(sonare_polyphonic_analyze(samples.data(), samples.size(), kSampleRate, &on, &out) ==
              SONARE_ERROR_INVALID_PARAMETER);
      REQUIRE(out == nullptr);
    }
  }
}

TEST_CASE("the stretch accessor sizes a buffer the way its siblings do", "[c_api][polyphony]") {
  const std::vector<float> samples = chord();
  SonarePolyphonicConfig config = initialized_config();
  config.estimate_inharmonicity = 1;
  const Handle handle(&config, samples);
  REQUIRE(handle.error() == SONARE_OK);
  const size_t count = note_count_of(handle.get());
  REQUIRE(count > 1);

  float one = -99.0f;
  size_t written = 99;
  // A short buffer is clamped rather than refused, which is how a host reads the
  // first entry without sizing anything.
  REQUIRE(sonare_polyphonic_note_inharmonicity(handle.get(), &one, 1, &written) == SONARE_OK);
  REQUIRE(written == 1);
  REQUIRE(one != -99.0f);

  // A zero capacity writes nothing and needs no buffer, so a host can size one
  // without a separate call.
  written = 99;
  REQUIRE(sonare_polyphonic_note_inharmonicity(handle.get(), nullptr, 0, &written) == SONARE_OK);
  REQUIRE(written == 0);

  // A capacity with no buffer is a caller error rather than an empty read.
  REQUIRE(sonare_polyphonic_note_inharmonicity(handle.get(), nullptr, count, &written) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_polyphonic_note_inharmonicity(nullptr, &one, 1, &written) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_polyphonic_note_inharmonicity(handle.get(), &one, 1, nullptr) ==
          SONARE_ERROR_INVALID_PARAMETER);
}

TEST_CASE("reattack_ratio splits a pitch struck again while it sounds", "[c_api][polyphony]") {
  SonarePolyphonicConfig config = initialized_config();
  REQUIRE(std::isnan(config.reattack_ratio));
  const size_t off = restruck_note_count(config);

  config.reattack_ratio = 2.5f;
  const size_t split = restruck_note_count(config);
  CHECK(split > off);
}

TEST_CASE("reattack_ratio is refused at or below 1 and when infinite; NaN is not given",
          "[c_api][polyphony]") {
  const std::vector<float> samples = chord();
  SonarePolyphonicConfig config = initialized_config();
  for (const float ratio : {-1.0f, 0.0f, 0.5f, 1.0f, std::numeric_limits<float>::infinity()}) {
    config.reattack_ratio = ratio;
    SonarePolyphonicAnalysis* out = nullptr;
    CHECK(sonare_polyphonic_analyze(samples.data(), samples.size(), kSampleRate, &config, &out) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(out == nullptr);
  }
}

TEST_CASE("polyphony rescale relations use C config field names",
          "[c_api][polyphony][rescale-boundary]") {
  const std::vector<float> samples = chord();
  constexpr int kHighRate = 96000;
  constexpr int kControlRate = 48000;

  const auto check_refusal = [&](bool n_fft_relation) {
    SonarePolyphonicConfig config = initialized_config();
    const char* expected_subject = nullptr;
    const char* expected_message = nullptr;
    if (n_fft_relation) {
      config.n_fft = sonare::kMaxStftNFft;
      expected_subject = "config.n_fft";
      expected_message = "config.n_fft rescaled to sample_rate must fit the largest FFT size";
    } else {
      config.hop_length = std::numeric_limits<int32_t>::max() / 2 + 1;
      expected_subject = "config.hop_length";
      expected_message =
          "config.hop_length rescaled to sample_rate must fit the largest hop length";
    }

    SonarePolyphonicAnalysis seeded{};
    SonarePolyphonicAnalysis* out = &seeded;
    REQUIRE(sonare_polyphonic_analyze(samples.data(), samples.size(), kHighRate, &config, &out) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_last_error_code() == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(std::string(sonare_last_error_message()) == expected_message);
    REQUIRE(sonare_last_refusal_subject_count() == 2);
    REQUIRE(std::string(sonare_last_refusal_subject(0)) == expected_subject);
    REQUIRE(std::string(sonare_last_refusal_subject(1)) == "sample_rate");
    REQUIRE(out == nullptr);
  };

  SECTION("FFT size relation reports config.n_fft") { check_refusal(true); }
  SECTION("hop relation reports config.hop_length") { check_refusal(false); }

  SECTION("ordinary framing at 48 kHz remains accepted") {
    SonarePolyphonicConfig config = initialized_config();
    SonarePolyphonicAnalysis* out = nullptr;
    REQUIRE(sonare_polyphonic_analyze(samples.data(), samples.size(), kControlRate, &config,
                                      &out) == SONARE_OK);
    REQUIRE(out != nullptr);
    sonare_polyphonic_analysis_destroy(out);
  }
}

#endif  // SONARE_WITH_PITCH_EDITOR
