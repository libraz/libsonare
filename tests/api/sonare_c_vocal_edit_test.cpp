#include <sonare/sonare_c.h>
#include <sonare/sonare_c_vocal_edit.h>

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "editing/vocal_edit/analysis.h"
#include "editing/vocal_edit/state_codec.h"
#include "support/alloc_guard.h"
#include "util/constants.h"

TEST_CASE("vocal C options preserve literal zero controls", "[vocal_c_api]") {
  SonareVocalCreateOptions options;
  sonare_vocal_create_options_init(&options);
  CHECK(options.struct_size == sizeof(options));
  CHECK(options.edge_fade_ms == 5.0);
  SonareVocalNoteEdit edit;
  sonare_vocal_note_edit_init(&edit);
  CHECK(edit.amount == 0.0);
  CHECK(edit.speed_ms == 0.0);
  CHECK(edit.drift_scale == 1.0);
  CHECK(edit.vibrato_scale == 1.0);
  CHECK(edit.formant_mode == SONARE_VOCAL_FORMANT_PRESERVE);
}

#if defined(SONARE_WITH_PITCH_EDITOR)
TEST_CASE("vocal C session accepts authoritative supplied analysis", "[vocal_c_api]") {
  constexpr int kSampleRate = 16000;
  constexpr int kFrames = 1600;
  std::vector<float> samples(kFrames);
  for (int i = 0; i < kFrames; ++i) {
    samples[static_cast<size_t>(i)] = static_cast<float>(
        0.2 * std::sin(sonare::constants::kTwoPiD * sonare::constants::kA4Hz * i / kSampleRate));
  }
  std::array<float, 10> f0;
  f0.fill(sonare::constants::kA4Hz);
  std::array<uint8_t, 10> voiced;
  voiced.fill(1);
  SonareVocalAnalysis analysis;
  sonare_vocal_analysis_init(&analysis);
  analysis.samples_per_frame = 160.0;
  analysis.frame_length_samples = 320;
  analysis.f0_hz = f0.data();
  analysis.voiced = voiced.data();
  analysis.frame_count = f0.size();
  SonareVocalCreateOptions options;
  sonare_vocal_create_options_init(&options);
  options.analysis = &analysis;
  SonareVocalSession* session = nullptr;
  const auto error = sonare_vocal_session_create(samples.data(), samples.size(), 1, kSampleRate,
                                                 &options, &session);
  CHECK(error == SONARE_OK);
  CHECK(session != nullptr);
  sonare_vocal_session_destroy(session);
}

TEST_CASE("vocal C session rejects stereo and clears poisoned output", "[vocal_c_api]") {
  std::vector<float> samples(64, 0.0f);
  auto* session = reinterpret_cast<SonareVocalSession*>(static_cast<uintptr_t>(1));
  const auto error = sonare_vocal_session_create(samples.data(), 32, 2, 16000, nullptr, &session);
  CHECK(error == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(session == nullptr);
}

namespace {
struct VocalFixture {
  std::vector<float> samples = std::vector<float>(3200);
  std::array<float, 20> f0{};
  std::array<uint8_t, 20> voiced{};
  SonareVocalAnalysis analysis{};
  SonareVocalCreateOptions options{};
  VocalFixture() {
    for (size_t i = 0; i < samples.size(); ++i)
      samples[i] = static_cast<float>(0.2 * std::sin(sonare::constants::kTwoPiD * 440 * i / 16000));
    f0.fill(440);
    voiced.fill(1);
    sonare_vocal_analysis_init(&analysis);
    analysis.samples_per_frame = 160;
    analysis.frame_length_samples = 320;
    analysis.f0_hz = f0.data();
    analysis.voiced = voiced.data();
    analysis.frame_count = f0.size();
    sonare_vocal_create_options_init(&options);
    options.analysis = &analysis;
    options.edge_fade_ms = 0;
  }
  std::unique_ptr<SonareVocalSession, decltype(&sonare_vocal_session_destroy)> create() {
    SonareVocalSession* session = nullptr;
    REQUIRE(sonare_vocal_session_create(samples.data(), samples.size(), 1, 16000, &options,
                                        &session) == SONARE_OK);
    REQUIRE(session != nullptr);
    return {session, sonare_vocal_session_destroy};
  }
};
}  // namespace

TEST_CASE("vocal C empty commit returns null range storage", "[vocal_c_api][vocal_empty_ranges]") {
  VocalFixture f;
  auto session = f.create();
  SonareVocalDraft* raw = nullptr;
  REQUIRE(sonare_vocal_session_begin_edit(session.get(), 0, &raw) == SONARE_OK);
  std::unique_ptr<SonareVocalDraft, decltype(&sonare_vocal_draft_destroy)> draft(
      raw, sonare_vocal_draft_destroy);
  SonareVocalEditResult result;
  sonare_vocal_edit_result_init(&result);
  REQUIRE(sonare_vocal_draft_commit(raw, 0, &result) == SONARE_OK);
  CHECK(result.dirty_range_count == 0);
  CHECK(result.dirty_ranges == nullptr);
  CHECK(result.id_change_count == 0);
  CHECK(result.id_changes == nullptr);
  sonare_free_vocal_edit_result(&result);
}

TEST_CASE("vocal C draft exposes provisional notes and stale errors without publication",
          "[vocal_c_api]") {
  VocalFixture f;
  auto s = f.create();
  SonareVocalNotesResult notes;
  sonare_vocal_notes_result_init(&notes);
  REQUIRE(sonare_vocal_session_notes(s.get(), &notes) == SONARE_OK);
  REQUIRE(notes.note_count == 1);
  const auto id = notes.notes[0].id;
  const auto edit = notes.notes[0].edit;
  SonareVocalDraft* raw = nullptr;
  REQUIRE(sonare_vocal_session_begin_edit(s.get(), 0, &raw) == SONARE_OK);
  std::unique_ptr<SonareVocalDraft, decltype(&sonare_vocal_draft_destroy)> draft(
      raw, sonare_vocal_draft_destroy);
  SonareVocalStateToken before{};
  REQUIRE(sonare_vocal_draft_token(raw, &before) == SONARE_OK);
  SonareVocalOperation operation;
  sonare_vocal_operation_init(&operation);
  operation.note_id = id;
  operation.edit = edit;
  operation.edit.transpose_semitones = 2;
  SonareVocalEditResult result;
  sonare_vocal_edit_result_init(&result);
  REQUIRE(sonare_vocal_draft_apply(raw, before.generation, &operation, 1, &result) == SONARE_OK);
  CHECK(result.token.generation == before.generation + 1);
  CHECK(result.dirty_range_count > 0);
  CHECK(result.id_change_count == 0);
  CHECK(result.id_changes == nullptr);
  sonare_free_vocal_edit_result(&result);
  CHECK(sonare_vocal_draft_apply(raw, before.generation, &operation, 1, &result) ==
        SONARE_ERROR_INVALID_STATE);
  CHECK(result.dirty_ranges == nullptr);
  CHECK(result.id_changes == nullptr);
  SonareVocalErrorDetail detail;
  sonare_vocal_error_detail_init(&detail);
  sonare_vocal_last_error_detail(&detail);
  CHECK(detail.reason == SONARE_VOCAL_REASON_REVISION_CONFLICT);
  SonareVocalPitchResult pitch;
  sonare_vocal_pitch_result_init(&pitch);
  REQUIRE(sonare_vocal_draft_evaluate_pitch(raw, id, &pitch) == SONARE_OK);
  REQUIRE(pitch.frame_count > 0);
  CHECK(pitch.effective_midi[0] - pitch.measured_midi[0] == 2);
  sonare_free_vocal_pitch_result(&pitch);
  SonareVocalStateBytes bytes;
  sonare_vocal_state_bytes_init(&bytes);
  CHECK(sonare_vocal_session_export_state(s.get(), &bytes) == SONARE_ERROR_INVALID_STATE);
  CHECK(bytes.data == nullptr);
  REQUIRE(sonare_vocal_draft_commit(raw, 0, &result) == SONARE_OK);
  CHECK(result.token.revision == 1);
  CHECK(result.dirty_range_count > 0);
  sonare_free_vocal_edit_result(&result);
  REQUIRE(sonare_vocal_session_undo(s.get(), 1, &result) == SONARE_OK);
  CHECK(result.token.revision == 2);
  CHECK(result.dirty_range_count > 0);
  sonare_free_vocal_edit_result(&result);
  REQUIRE(sonare_vocal_session_redo(s.get(), 2, &result) == SONARE_OK);
  CHECK(result.token.revision == 3);
  sonare_free_vocal_edit_result(&result);
  sonare_free_vocal_notes_result(&notes);
  sonare_free_vocal_notes_result(&notes);
}

TEST_CASE("vocal C snapshots own PCM after session destruction and jobs cancel safely",
          "[vocal_c_api]") {
  VocalFixture f;
  auto s = f.create();
  SonareVocalSnapshot* raw = nullptr;
  REQUIRE(sonare_vocal_session_capture_snapshot(s.get(), &raw) == SONARE_OK);
  std::unique_ptr<SonareVocalSnapshot, decltype(&sonare_vocal_snapshot_destroy)> snapshot(
      raw, sonare_vocal_snapshot_destroy);
  s.reset();
  SonareVocalRenderResult full;
  sonare_vocal_render_result_init(&full);
  REQUIRE(sonare_vocal_snapshot_render(raw, {0, 3200}, UINT64_MAX, nullptr, nullptr, &full) ==
          SONARE_OK);
  CHECK(full.sample_count == 3200);
  CHECK(full.token.request_id == UINT64_MAX);
  CHECK(std::memcmp(full.samples, f.samples.data(), f.samples.size() * sizeof(float)) == 0);
  sonare_free_vocal_render_result(&full);
  SonareVocalRenderJob* job = nullptr;
  REQUIRE(sonare_vocal_render_job_begin(raw, {17, 501}, 7, &job) == SONARE_OK);
  int complete = 8;
  auto cancel = [](void*) -> int { return 1; };
  CHECK(sonare_vocal_render_job_next(job, cancel, nullptr, &complete) == SONARE_ERROR_CANCELLED);
  CHECK(complete == 0);
  CHECK(sonare_vocal_render_job_finalize(job, nullptr, nullptr, &full) != SONARE_OK);
  CHECK(full.samples == nullptr);
  sonare_vocal_render_job_abort(job);
  sonare_vocal_render_job_abort(job);
  sonare_vocal_render_job_destroy(job);
}

TEST_CASE("a vocal render range outside the output is a structured refusal a binding respells",
          "[vocal_c_api]") {
  VocalFixture f;
  auto s = f.create();
  SonareVocalSnapshot* raw = nullptr;
  REQUIRE(sonare_vocal_session_capture_snapshot(s.get(), &raw) == SONARE_OK);
  std::unique_ptr<SonareVocalSnapshot, decltype(&sonare_vocal_snapshot_destroy)> snapshot(
      raw, sonare_vocal_snapshot_destroy);
  SonareVocalRenderJob* job = nullptr;
  REQUIRE(sonare_vocal_render_job_begin(raw, {0, 3201}, 1, &job) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(job == nullptr);
  CHECK(std::string(sonare_last_error_message()) ==
        "range.end_sample must be an integer in [0, 3200]");
  SonareVocalErrorDetail detail;
  sonare_vocal_error_detail_init(&detail);
  sonare_vocal_last_error_detail(&detail);
  CHECK(detail.reason == SONARE_VOCAL_REASON_INVALID_INPUT);
  CHECK(std::string(detail.field) == "range.end_sample");
  REQUIRE(sonare_last_refusal_subject_count() == 1);
  const char* seconds[] = {"range.endSec"};
  const double per_second[] = {16000.0};
  char* text = nullptr;
  REQUIRE(sonare_last_refusal_render(seconds, per_second, 1, SONARE_PRESENCE_SPELLING_C, &text) ==
          SONARE_OK);
  CHECK(std::string(text).rfind("range.endSec must be ", 0) == 0);
  CHECK(std::string(text).find("0.2") != std::string::npos);
  sonare_free_string(text);

  REQUIRE(sonare_vocal_render_job_begin(raw, {200, 100}, 1, &job) ==
          SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) ==
        "range.end_sample must be greater than range.start_sample");
  REQUIRE(sonare_last_refusal_subject_count() == 2);
  CHECK(std::string(sonare_last_refusal_subject(0)) == "range.start_sample");
  CHECK(std::string(sonare_last_refusal_subject(1)) == "range.end_sample");
}

TEST_CASE("vocal C state restores exact source and reports digest mismatch", "[vocal_c_api]") {
  VocalFixture f;
  auto s = f.create();
  SonareVocalStateBytes state;
  sonare_vocal_state_bytes_init(&state);
  REQUIRE(sonare_vocal_session_export_state(s.get(), &state) == SONARE_OK);
  REQUIRE(state.size > 4);
  CHECK(std::memcmp(state.data, "SVE1", 4) == 0);
  SonareVocalSession* restored = nullptr;
  REQUIRE(sonare_vocal_session_restore(f.samples.data(), 3200, 1, 16000, state.data, state.size,
                                       nullptr, &restored) == SONARE_OK);
  SonareVocalStateToken original_token{}, restored_token{};
  REQUIRE(sonare_vocal_session_token(s.get(), &original_token) == SONARE_OK);
  REQUIRE(sonare_vocal_session_token(restored, &restored_token) == SONARE_OK);
  CHECK(original_token.session_epoch != restored_token.session_epoch);
  sonare_vocal_session_destroy(restored);
  f.samples[0] = -0.0f;
  restored = reinterpret_cast<SonareVocalSession*>(static_cast<uintptr_t>(1));
  CHECK(sonare_vocal_session_restore(f.samples.data(), 3200, 1, 16000, state.data, state.size,
                                     nullptr, &restored) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(restored == nullptr);
  SonareVocalErrorDetail detail;
  sonare_vocal_error_detail_init(&detail);
  sonare_vocal_last_error_detail(&detail);
  CHECK(detail.reason == SONARE_VOCAL_REASON_SOURCE_MISMATCH);
  CHECK(std::strlen(detail.expected_text) == 64);
  CHECK(std::strlen(detail.actual_text) == 64);
  sonare_free_vocal_state_bytes(&state);
}

TEST_CASE("vocal C restore classifies malformed SVE1 as a document refusal",
          "[vocal_c_api][vocal_state_format]") {
  VocalFixture f;
  auto session = f.create();
  SonareVocalStateBytes state;
  sonare_vocal_state_bytes_init(&state);
  REQUIRE(sonare_vocal_session_export_state(session.get(), &state) == SONARE_OK);
  const auto free_state = [](SonareVocalStateBytes* value) {
    sonare_free_vocal_state_bytes(value);
  };
  const std::unique_ptr<SonareVocalStateBytes, decltype(free_state)> owned_state(&state,
                                                                                 free_state);
  REQUIRE(state.size > 4);
  std::vector<uint8_t> malformed(state.data, state.data + state.size);
  uint64_t size = state.size;
  const char* field = nullptr;
  const char* message = nullptr;
  unsigned reason = SONARE_VOCAL_REASON_INVALID_INPUT;
  SECTION("bad magic") {
    malformed[0] = 'X';
    field = "magic";
    message = "state does not have the SVE1 magic";
  }
  SECTION("truncated schema") {
    size = 4;
    field = "schema";
    message = "truncated state";
  }
  SECTION("invalid persisted analysis settings") {
    namespace vocal = sonare::editing::vocal_edit;
    auto persisted = vocal::decode_vocal_state(malformed);
    persisted.analysis.settings.yin_threshold = 0;
    persisted.analysis.digest = vocal::digest_analysis(persisted.analysis);
    malformed = vocal::encode_vocal_state(persisted);
    size = malformed.size();
    field = "analysis.settings";
    message = "analysis settings are malformed";
  }
  SECTION("invalid note ID high-water mark") {
    namespace vocal = sonare::editing::vocal_edit;
    auto persisted = vocal::decode_vocal_state(malformed);
    REQUIRE(persisted.edit_state.notes.size() == 1);
    persisted.next_note_id = persisted.edit_state.notes.front().id;
    malformed = vocal::encode_vocal_state(persisted);
    size = malformed.size();
    field = "note_id";
    message = "note ID high-water is behind persisted notes";
  }
  SECTION("corrupt persisted amplitude") {
    namespace vocal = sonare::editing::vocal_edit;
    auto persisted = vocal::decode_vocal_state(malformed);
    REQUIRE(!persisted.analysis.amplitude.empty());
    persisted.analysis.amplitude[0] = persisted.analysis.amplitude[0] * 2.0f + 0.5f;
    malformed = vocal::encode_vocal_state(persisted);
    size = malformed.size();
    field = "analysis.amplitude";
    message = "analysis amplitude does not match supplied source";
  }
  SECTION("altered analysis digest") {
    namespace vocal = sonare::editing::vocal_edit;
    const auto digest = vocal::decode_vocal_state(malformed).analysis.digest;
    const auto at = std::search(malformed.begin(), malformed.end(), digest.begin(), digest.end());
    REQUIRE(at != malformed.end());
    *at ^= 0xFFu;
    field = "analysis.digest";
    message = "does not match the analysis values";
  }
  auto* restored = reinterpret_cast<SonareVocalSession*>(static_cast<uintptr_t>(1));
  CHECK(sonare_vocal_session_restore(f.samples.data(), 3200, 1, 16000, malformed.data(), size,
                                     nullptr, &restored) == SONARE_ERROR_INVALID_FORMAT);
  CHECK(restored == nullptr);
  CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_FORMAT);
  CHECK(std::string(sonare_last_error_message()) == message);
  SonareVocalErrorDetail detail;
  sonare_vocal_error_detail_init(&detail);
  sonare_vocal_last_error_detail(&detail);
  CHECK(detail.reason == reason);
  CHECK(std::string(detail.field) == field);

  restored = reinterpret_cast<SonareVocalSession*>(static_cast<uintptr_t>(1));
  CHECK(sonare_vocal_session_restore(f.samples.data(), 3200, 1, 16000, nullptr, size, nullptr,
                                     &restored) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(restored == nullptr);
}

TEST_CASE("vocal C restore refuses a persisted amplitude block of the wrong length as a document",
          "[vocal_c_api][vocal_state_format]") {
  namespace vocal = sonare::editing::vocal_edit;
  VocalFixture f;
  auto session = f.create();
  SonareVocalStateBytes state;
  sonare_vocal_state_bytes_init(&state);
  REQUIRE(sonare_vocal_session_export_state(session.get(), &state) == SONARE_OK);
  std::vector<uint8_t> bytes(state.data, state.data + state.size);
  sonare_free_vocal_state_bytes(&state);

  // SVE1 writes the analysis digest, a u64 frame count, then the f0 and amplitude blocks.
  const auto persisted = vocal::decode_vocal_state(bytes);
  const auto& digest = persisted.analysis.digest;
  const auto at = std::search(bytes.begin(), bytes.end(), digest.begin(), digest.end());
  REQUIRE(at != bytes.end());
  const auto amplitude_at = static_cast<std::size_t>(at - bytes.begin()) + digest.size() + 8 +
                            persisted.analysis.f0_hz.size() * sizeof(float);
  REQUIRE(amplitude_at + sizeof(float) <= bytes.size());
  const auto first = bytes.begin() + static_cast<std::ptrdiff_t>(amplitude_at);
  bytes.erase(first, first + static_cast<std::ptrdiff_t>(sizeof(float)));

  auto* restored = reinterpret_cast<SonareVocalSession*>(static_cast<uintptr_t>(1));
  CHECK(sonare_vocal_session_restore(f.samples.data(), 3200, 1, 16000, bytes.data(), bytes.size(),
                                     nullptr, &restored) == SONARE_ERROR_INVALID_FORMAT);
  CHECK(restored == nullptr);
  CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_FORMAT);
}

TEST_CASE("vocal C mutations publish only after result allocations succeed",
          "[vocal_c_api][vocal_allocation]") {
  for (int action = 0; action < 5; ++action) {
    size_t failures = 0;
    bool succeeded = false;
    for (size_t point = 1; point < 128; ++point) {
      VocalFixture f;
      auto session = f.create();
      SonareVocalNotesResult notes;
      sonare_vocal_notes_result_init(&notes);
      REQUIRE(sonare_vocal_session_notes(session.get(), &notes) == SONARE_OK);
      REQUIRE(notes.note_count == 1);
      SonareVocalDraft* draft = nullptr;
      REQUIRE(sonare_vocal_session_begin_edit(session.get(), 0, &draft) == SONARE_OK);
      std::unique_ptr<SonareVocalDraft, decltype(&sonare_vocal_draft_destroy)> holder(
          draft, sonare_vocal_draft_destroy);
      SonareVocalOperation op;
      sonare_vocal_operation_init(&op);
      op.note_id = notes.notes[0].id;
      op.edit = notes.notes[0].edit;
      op.edit.gain_db = -6;
      if (action == 4) {
        op.kind = SONARE_VOCAL_SPLIT;
        op.source_sample = 1600;
      }
      SonareVocalEditResult result;
      sonare_vocal_edit_result_init(&result);
      SonareVocalStateToken before{};
      REQUIRE(sonare_vocal_draft_token(draft, &before) == SONARE_OK);
      if (action != 0 && action != 4) {
        REQUIRE(sonare_vocal_draft_apply(draft, before.generation, &op, 1, &result) == SONARE_OK);
        sonare_free_vocal_edit_result(&result);
      }
      if (action >= 2 && action != 4) {
        REQUIRE(sonare_vocal_draft_commit(draft, 0, &result) == SONARE_OK);
        sonare_free_vocal_edit_result(&result);
      }
      if (action == 3) {
        REQUIRE(sonare_vocal_session_undo(session.get(), 1, &result) == SONARE_OK);
        sonare_free_vocal_edit_result(&result);
      }
      const uint64_t revision = (action < 2 || action == 4) ? 0 : (action == 2 ? 1 : 2);
      SonareError error;
      {
        sonare::test::AllocationFailureAtGuard guard(point);
        switch (action) {
          case 4:
          case 0:
            error = sonare_vocal_draft_apply(draft, before.generation, &op, 1, &result);
            break;
          case 1:
            error = sonare_vocal_draft_commit(draft, 0, &result);
            break;
          case 2:
            error = sonare_vocal_session_undo(session.get(), 1, &result);
            break;
          default:
            error = sonare_vocal_session_redo(session.get(), 2, &result);
            break;
        }
      }
      INFO("action=" << action << ", allocation=" << point);
      if (error == SONARE_ERROR_OUT_OF_MEMORY) {
        ++failures;
        uint64_t after = UINT64_MAX;
        REQUIRE(sonare_vocal_session_revision(session.get(), &after) == SONARE_OK);
        CHECK(after == revision);
        CHECK(result.dirty_ranges == nullptr);
        CHECK(result.id_changes == nullptr);
        CHECK(result.token.revision == 0);
        if (action == 0 || action == 4) {
          SonareVocalStateToken token{};
          REQUIRE(sonare_vocal_draft_token(draft, &token) == SONARE_OK);
          CHECK(token.generation == before.generation);
        }
        SonareVocalNotesResult unchanged;
        sonare_vocal_notes_result_init(&unchanged);
        REQUIRE(((action == 0 || action == 4)
                     ? sonare_vocal_draft_notes(draft, &unchanged)
                     : sonare_vocal_session_notes(session.get(), &unchanged)) == SONARE_OK);
        REQUIRE(unchanged.note_count == 1);
        CHECK(unchanged.notes[0].edit.gain_db == (action == 2 ? -6 : 0));
        sonare_free_vocal_notes_result(&unchanged);
      } else {
        REQUIRE(error == SONARE_OK);
        if (action == 4) {
          REQUIRE(result.id_change_count == 1);
          CHECK(result.id_changes[0].first_new_id == 2);
          CHECK(result.id_changes[0].second_new_id == 3);
        }
        succeeded = true;
      }
      sonare_free_vocal_edit_result(&result);
      sonare_free_vocal_notes_result(&notes);
      if (succeeded) break;
    }
    CHECK(failures > 0);
    CHECK(succeeded);
  }
}

TEST_CASE("vocal C analysis settings survive authoritative roundtrip",
          "[vocal_c_api][vocal_analysis_metadata]") {
  VocalFixture fixture;
  fixture.analysis.fmin_hz = 80.0;
  fixture.analysis.fmax_hz = 1000.0;
  fixture.analysis.yin_threshold = 0.2;
  fixture.analysis.voiced_threshold = 0.7;
  fixture.analysis.centered = 0;
  fixture.analysis.segmentation_threshold_cents = 60.0;
  fixture.analysis.min_note_ms = 15.0;
  fixture.analysis.reference_hz = 442.0;
  SonareVocalSession* session = nullptr;
  REQUIRE(sonare_vocal_session_create(fixture.samples.data(), fixture.samples.size(), 1, 16000,
                                      &fixture.options, &session) == SONARE_OK);
  SonareVocalAnalysisResult result;
  sonare_vocal_analysis_result_init(&result);
  REQUIRE(sonare_vocal_session_analysis(session, &result) == SONARE_OK);
  CHECK(result.analysis.fmin_hz == fixture.analysis.fmin_hz);
  CHECK(result.analysis.fmax_hz == fixture.analysis.fmax_hz);
  CHECK(result.analysis.yin_threshold == fixture.analysis.yin_threshold);
  CHECK(result.analysis.voiced_threshold == fixture.analysis.voiced_threshold);
  CHECK(result.analysis.centered == fixture.analysis.centered);
  CHECK(result.analysis.segmentation_threshold_cents ==
        fixture.analysis.segmentation_threshold_cents);
  CHECK(result.analysis.min_note_ms == fixture.analysis.min_note_ms);
  CHECK(result.analysis.reference_hz == fixture.analysis.reference_hz);
  auto options = fixture.options;
  options.analysis = &result.analysis;
  SonareVocalSession* roundtrip = nullptr;
  REQUIRE(sonare_vocal_session_create(fixture.samples.data(), fixture.samples.size(), 1, 16000,
                                      &options, &roundtrip) == SONARE_OK);
  SonareVocalAnalysisResult again;
  sonare_vocal_analysis_result_init(&again);
  REQUIRE(sonare_vocal_session_analysis(roundtrip, &again) == SONARE_OK);
  CHECK(std::strcmp(result.analysis_sha256, again.analysis_sha256) == 0);
  sonare_free_vocal_analysis_result(&again);
  sonare_free_vocal_analysis_result(&result);
  sonare_vocal_session_destroy(roundtrip);
  sonare_vocal_session_destroy(session);
}

TEST_CASE("vocal C create refuses each options member by its own path",
          "[c_api][vocal_edit_root]") {
  const std::vector<float> samples(22050, 0.0f);
  struct Case {
    void (*apply)(SonareVocalCreateOptions&);
    const char* message;
    const char* subject;
  };
  const Case cases[] = {
      {[](SonareVocalCreateOptions& o) { o.voiced_threshold = 2.0; },
       "options.voiced_threshold must be finite and in [0, 1]", "options.voiced_threshold"},
      {[](SonareVocalCreateOptions& o) { o.min_note_ms = -1.0; },
       "options.min_note_ms must be finite and greater than 0", "options.min_note_ms"},
      {[](SonareVocalCreateOptions& o) { o.fmin_hz = -1.0; },
       "options.fmin_hz must be finite and greater than 0", "options.fmin_hz"},
  };
  for (const Case& c : cases) {
    SonareVocalCreateOptions options;
    sonare_vocal_create_options_init(&options);
    c.apply(options);
    SonareVocalSession* session = nullptr;
    CHECK(sonare_vocal_session_create(samples.data(), static_cast<int64_t>(samples.size()), 1,
                                      22050, &options, &session) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(session == nullptr);
    CHECK(std::string(sonare_last_error_message()) == c.message);
    CHECK(sonare_last_error_code() == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_last_refusal_subject_count() == 1);
    CHECK(std::string(sonare_last_refusal_subject(0)) == c.subject);
  }
}

#else
TEST_CASE("vocal C entry points report unsupported without the pitch editor", "[vocal_c_api]") {
  CHECK(sonare_has_feature("vocalEdit") == 0);
  const std::vector<float> samples(1600, 0.0f);
  SonareVocalCreateOptions options;
  sonare_vocal_create_options_init(&options);
  SonareVocalSession* session = nullptr;
  CHECK(sonare_vocal_session_create(samples.data(), static_cast<int64_t>(samples.size()), 1, 16000,
                                    &options, &session) == SONARE_ERROR_NOT_SUPPORTED);
  CHECK(session == nullptr);
  SonareVocalErrorDetail detail;
  sonare_vocal_error_detail_init(&detail);
  sonare_vocal_last_error_detail(&detail);
  CHECK(detail.reason == SONARE_VOCAL_REASON_UNSUPPORTED);
}
#endif

TEST_CASE("vocal error detail has a valid header on a fresh thread", "[vocal_c_api]") {
  SonareVocalErrorDetail result{};
  std::thread reader([&] {
    sonare_vocal_error_detail_init(&result);
    sonare_vocal_last_error_detail(&result);
  });
  reader.join();
  CHECK(result.struct_size == sizeof(result));
  CHECK(result.reason == SONARE_VOCAL_REASON_NONE);
}

#if defined(SONARE_WITH_PITCH_EDITOR)
TEST_CASE("vocal C restore accepts a persisted amplitude differing in its last bits",
          "[vocal_c_api][vocal_state_format]") {
  namespace vocal = sonare::editing::vocal_edit;
  VocalFixture f;
  auto session = f.create();
  SonareVocalStateBytes state;
  sonare_vocal_state_bytes_init(&state);
  REQUIRE(sonare_vocal_session_export_state(session.get(), &state) == SONARE_OK);
  auto persisted =
      vocal::decode_vocal_state(std::vector<uint8_t>(state.data, state.data + state.size));
  sonare_free_vocal_state_bytes(&state);
  bool moved = false;
  for (float& value : persisted.analysis.amplitude) {
    if (value <= 0.0f) continue;
    value = std::nextafter(value, 1.0f);
    moved = true;
  }
  REQUIRE(moved);
  const auto bytes = vocal::encode_vocal_state(persisted);
  SonareVocalSession* restored = nullptr;
  CHECK(sonare_vocal_session_restore(f.samples.data(), 3200, 1, 16000, bytes.data(), bytes.size(),
                                     nullptr, &restored) == SONARE_OK);
  sonare_vocal_session_destroy(restored);
}

TEST_CASE("vocal C refuses an unknown note id as an argument",
          "[vocal_c_api][vocal_note_id_refusal]") {
  VocalFixture f;
  auto s = f.create();
  SonareVocalNotesResult notes;
  sonare_vocal_notes_result_init(&notes);
  REQUIRE(sonare_vocal_session_notes(s.get(), &notes) == SONARE_OK);
  REQUIRE(notes.note_count == 1);
  const uint32_t unknown = notes.notes[0].id + 100;
  const auto edit = notes.notes[0].edit;
  const auto expect_note_id_refusal = [](SonareError error) {
    CHECK(error == SONARE_ERROR_INVALID_PARAMETER);
    SonareVocalErrorDetail detail;
    sonare_vocal_error_detail_init(&detail);
    sonare_vocal_last_error_detail(&detail);
    CHECK(detail.reason == SONARE_VOCAL_REASON_INVALID_INPUT);
    CHECK(std::string(detail.field) == "note_id");
  };
  SonareVocalPitchResult pitch;
  sonare_vocal_pitch_result_init(&pitch);
  expect_note_id_refusal(sonare_vocal_session_evaluate_pitch(s.get(), unknown, &pitch));

  SonareVocalDraft* raw = nullptr;
  REQUIRE(sonare_vocal_session_begin_edit(s.get(), 0, &raw) == SONARE_OK);
  std::unique_ptr<SonareVocalDraft, decltype(&sonare_vocal_draft_destroy)> draft(
      raw, sonare_vocal_draft_destroy);
  SonareVocalStateToken before{};
  REQUIRE(sonare_vocal_draft_token(raw, &before) == SONARE_OK);
  SonareVocalOperation operation;
  sonare_vocal_operation_init(&operation);
  operation.note_id = unknown;
  operation.edit = edit;
  SonareVocalEditResult result;
  sonare_vocal_edit_result_init(&result);
  expect_note_id_refusal(sonare_vocal_draft_apply(raw, before.generation, &operation, 1, &result));
  expect_note_id_refusal(sonare_vocal_draft_evaluate_pitch(raw, unknown, &pitch));
  sonare_free_vocal_notes_result(&notes);
}

TEST_CASE("vocal C note edit defaults carry no destination span until the caller sets one",
          "[vocal_c_api][vocal_note_edit_init]") {
  VocalFixture f;
  auto s = f.create();
  SonareVocalNotesResult notes;
  sonare_vocal_notes_result_init(&notes);
  REQUIRE(sonare_vocal_session_notes(s.get(), &notes) == SONARE_OK);
  REQUIRE(notes.note_count == 1);
  const uint32_t id = notes.notes[0].id;
  const int64_t start = notes.notes[0].edit.destination_start_sample;
  const int64_t length = notes.notes[0].edit.destination_length_samples;
  sonare_free_vocal_notes_result(&notes);
  SonareVocalDraft* raw = nullptr;
  REQUIRE(sonare_vocal_session_begin_edit(s.get(), 0, &raw) == SONARE_OK);
  std::unique_ptr<SonareVocalDraft, decltype(&sonare_vocal_draft_destroy)> draft(
      raw, sonare_vocal_draft_destroy);
  SonareVocalStateToken before{};
  REQUIRE(sonare_vocal_draft_token(raw, &before) == SONARE_OK);
  SonareVocalOperation operation;
  sonare_vocal_operation_init(&operation);
  operation.note_id = id;
  sonare_vocal_note_edit_init(&operation.edit);
  REQUIRE(operation.edit.destination_length_samples == 0);
  SonareVocalEditResult result;
  sonare_vocal_edit_result_init(&result);
  CHECK(sonare_vocal_draft_apply(raw, before.generation, &operation, 1, &result) ==
        SONARE_ERROR_INVALID_PARAMETER);
  SonareVocalErrorDetail detail;
  sonare_vocal_error_detail_init(&detail);
  sonare_vocal_last_error_detail(&detail);
  CHECK(std::string(detail.field).find("destination") != std::string::npos);
  operation.edit.destination_start_sample = start;
  operation.edit.destination_length_samples = length;
  CHECK(sonare_vocal_draft_apply(raw, before.generation, &operation, 1, &result) == SONARE_OK);
  sonare_free_vocal_edit_result(&result);
}

TEST_CASE("vocal C create and restore enforce the supported sample-rate range",
          "[vocal_c_api][vocal_sample_rate]") {
  VocalFixture f;
  auto s = f.create();
  SonareVocalStateBytes state;
  sonare_vocal_state_bytes_init(&state);
  REQUIRE(sonare_vocal_session_export_state(s.get(), &state) == SONARE_OK);
  // Supplied analysis is rate independent, so only the rate gate decides acceptance.
  for (const int rate : {7999, 8000, 384000, 384001}) {
    CAPTURE(rate);
    const bool supported = rate >= 8000 && rate <= 384000;
    SonareVocalSession* created = nullptr;
    const auto create_error = sonare_vocal_session_create(f.samples.data(), f.samples.size(), 1,
                                                          rate, &f.options, &created);
    CHECK((create_error == SONARE_OK) == supported);
    if (!supported) {
      CHECK(create_error == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(created == nullptr);
      SonareVocalErrorDetail detail;
      sonare_vocal_error_detail_init(&detail);
      sonare_vocal_last_error_detail(&detail);
      CHECK(std::string(detail.field) == "sample_rate");
    }
    sonare_vocal_session_destroy(created);
    SonareVocalSession* restored = nullptr;
    const auto restore_error = sonare_vocal_session_restore(
        f.samples.data(), 3200, 1, rate, state.data, state.size, nullptr, &restored);
    if (supported) {
      // In range, the rate gate passes and the recorded source rate decides instead.
      CHECK(restore_error == (rate == 16000 ? SONARE_OK : SONARE_ERROR_INVALID_PARAMETER));
    } else {
      CHECK(restore_error == SONARE_ERROR_INVALID_PARAMETER);
    }
    CHECK(restored == nullptr);
  }
  sonare_free_vocal_state_bytes(&state);
}

TEST_CASE("vocal C restore options carry runtime limits and validate their header",
          "[vocal_c_api][vocal_restore_options]") {
  VocalFixture f;
  auto s = f.create();
  SonareVocalStateBytes state;
  sonare_vocal_state_bytes_init(&state);
  REQUIRE(sonare_vocal_session_export_state(s.get(), &state) == SONARE_OK);
  const auto restore = [&](const SonareVocalRestoreOptions* options, SonareVocalSession** out) {
    return sonare_vocal_session_restore(f.samples.data(), 3200, 1, 16000, state.data, state.size,
                                        options, out);
  };
  const auto begin_jobs = [](SonareVocalSession* session, int* accepted) {
    SonareVocalSnapshot* snapshot = nullptr;
    REQUIRE(sonare_vocal_session_capture_snapshot(session, &snapshot) == SONARE_OK);
    std::vector<SonareVocalRenderJob*> jobs;
    *accepted = 0;
    for (int i = 0; i < 6; ++i) {
      SonareVocalRenderJob* job = nullptr;
      if (sonare_vocal_render_job_begin(snapshot, {0, 320}, 1, &job) != SONARE_OK) break;
      jobs.push_back(job);
      ++*accepted;
    }
    for (auto* job : jobs) sonare_vocal_render_job_destroy(job);
    sonare_vocal_snapshot_destroy(snapshot);
  };

  SonareVocalRestoreOptions defaults;
  sonare_vocal_restore_options_init(&defaults);
  CHECK(defaults.struct_size == sizeof(defaults));
  CHECK(defaults.max_render_jobs == 4);

  SECTION("NULL options restore with the default job limit") {
    SonareVocalSession* restored = nullptr;
    REQUIRE(restore(nullptr, &restored) == SONARE_OK);
    int accepted = 0;
    begin_jobs(restored, &accepted);
    CHECK(accepted == static_cast<int>(defaults.max_render_jobs));
    sonare_vocal_session_destroy(restored);
  }
  SECTION("a custom job limit is honoured") {
    SonareVocalRestoreOptions options = defaults;
    options.max_render_jobs = 2;
    SonareVocalSession* restored = nullptr;
    REQUIRE(restore(&options, &restored) == SONARE_OK);
    int accepted = 0;
    begin_jobs(restored, &accepted);
    CHECK(accepted == 2);
    sonare_vocal_session_destroy(restored);
  }
  SECTION("malformed options are refused") {
    SonareVocalRestoreOptions small = defaults;
    small.struct_size = sizeof(small) - 1;
    SonareVocalRestoreOptions zero_jobs = defaults;
    zero_jobs.max_render_jobs = 0;
    for (const auto* options : {&small, &zero_jobs}) {
      auto* restored = reinterpret_cast<SonareVocalSession*>(static_cast<uintptr_t>(1));
      CHECK(restore(options, &restored) == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(restored == nullptr);
    }
  }
  sonare_free_vocal_state_bytes(&state);
}
#endif

#if defined(SONARE_WITH_PITCH_EDITOR)
TEST_CASE("vocal C operations refuse a mode ordinal outside its enum", "[vocal_c_api]") {
  VocalFixture f;
  auto s = f.create();
  SonareVocalNotesResult notes;
  sonare_vocal_notes_result_init(&notes);
  REQUIRE(sonare_vocal_session_notes(s.get(), &notes) == SONARE_OK);
  REQUIRE(notes.note_count == 1);
  const auto id = notes.notes[0].id;
  // The edit borrows the result's arrays, so the result outlives every operation below.
  const auto edit = notes.notes[0].edit;
  SonareVocalDraft* raw = nullptr;
  REQUIRE(sonare_vocal_session_begin_edit(s.get(), 0, &raw) == SONARE_OK);
  std::unique_ptr<SonareVocalDraft, decltype(&sonare_vocal_draft_destroy)> draft(
      raw, sonare_vocal_draft_destroy);
  SonareVocalStateToken before{};
  REQUIRE(sonare_vocal_draft_token(raw, &before) == SONARE_OK);

  const auto expect_refused = [&](const SonareVocalOperation& operation, const char* field) {
    CAPTURE(field);
    SonareVocalEditResult result;
    sonare_vocal_edit_result_init(&result);
    CHECK(sonare_vocal_draft_apply(raw, before.generation, &operation, 1, &result) ==
          SONARE_ERROR_INVALID_PARAMETER);
    SonareVocalErrorDetail detail;
    sonare_vocal_error_detail_init(&detail);
    sonare_vocal_last_error_detail(&detail);
    CHECK(detail.reason == SONARE_VOCAL_REASON_INVALID_INPUT);
    CHECK(std::strcmp(detail.field, field) == 0);
    SonareVocalStateToken after{};
    REQUIRE(sonare_vocal_draft_token(raw, &after) == SONARE_OK);
    CHECK(after.generation == before.generation);
  };
  const auto set_edit = [&] {
    SonareVocalOperation operation;
    sonare_vocal_operation_init(&operation);
    operation.kind = SONARE_VOCAL_SET_EDIT;
    operation.note_id = id;
    operation.edit = edit;
    return operation;
  };

  SonareVocalOperation target = set_edit();
  target.edit.target_mode = SONARE_VOCAL_TARGET_CURVE + 1;
  expect_refused(target, "target_mode");
  SonareVocalOperation formant = set_edit();
  formant.edit.formant_mode = SONARE_VOCAL_FORMANT_SHIFT + 1;
  expect_refused(formant, "formant_mode");
  SonareVocalOperation merge;
  sonare_vocal_operation_init(&merge);
  merge.kind = SONARE_VOCAL_MERGE;
  merge.note_ids = &id;
  merge.note_id_count = 1;
  merge.policy = SONARE_VOCAL_MERGE_RESET + 1;
  expect_refused(merge, "policy");
  draft.reset();
  sonare_free_vocal_notes_result(&notes);
}
#endif
