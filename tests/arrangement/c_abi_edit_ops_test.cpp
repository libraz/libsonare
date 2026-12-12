/// @file c_abi_edit_ops_test.cpp
/// @brief Exercises the headless-DAW edit C-ABI wrappers (clip/track edits,
/// automation lanes, and the MoveClip wrong-kind guard) including undo/redo
/// round-trips and deep-equality (serialized bytes) after undo.

#include <sonare/sonare_c.h>
#include <sonare/sonare_c_project.h>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "c_api/project_internal.h"
#include "core/audio.h"
#include "feature/cqt.h"
#include "mir/key_context.h"
#include "mixing/api/scene.h"
#include "support/project_bounce.h"
#include "transport/tempo_map.h"

namespace {

// Serializes the project to deterministic JSON for deep-equality comparisons.
std::string serialize(const SonareProject* project) {
  char* json = nullptr;
  size_t len = 0;
  REQUIRE(sonare_project_serialize(project, &json, &len) == SONARE_OK);
  REQUIRE(json != nullptr);
  std::string out(json, len);
  sonare_free_string(json);
  return out;
}

// Small interleaved stereo buffer so audio clips carry renderable samples.
std::vector<float> make_stereo(int frames) {
  std::vector<float> out(static_cast<size_t>(frames) * 2, 0.0f);
  for (int i = 0; i < frames; ++i) {
    const float v = 0.1f * static_cast<float>(std::sin(0.05 * i));
    out[static_cast<size_t>(i) * 2] = v;
    out[static_cast<size_t>(i) * 2 + 1] = v;
  }
  return out;
}

// A continuous pitch glide. The chroma moves every frame, so no two frames carry
// the same pitch class and one alignment is strictly cheaper than the rest -- a
// held tone leaves the path unconstrained along its whole length and the recovered
// anchors say nothing.
std::vector<float> make_glide(int sample_rate, double f0, double semitones, double seconds) {
  const int n = static_cast<int>(sample_rate * seconds);
  std::vector<float> out(static_cast<size_t>(n));
  double phase[2] = {};
  for (int i = 0; i < n; ++i) {
    const double frac = static_cast<double>(i) / n;
    const double freq = f0 * std::pow(2.0, semitones * frac / 12.0);
    double v = 0.0;
    for (int partial = 1; partial <= 2; ++partial) {
      phase[partial - 1] += sonare::constants::kTwoPiD * freq * partial / sample_rate;
      v += (partial == 1 ? 1.0 : 0.5) * std::sin(phase[partial - 1]);
    }
    out[static_cast<size_t>(i)] = static_cast<float>(0.4 * v);
  }
  return out;
}

// Adds an audio track carrying one audio clip with decoded samples. Returns the
// track id via out params.
struct AudioFixture {
  uint32_t track = 0;
  uint32_t clip = 0;
  std::vector<float> audio;
};

AudioFixture add_audio_track_clip(SonareProject* project, double start_ppq, double length_ppq) {
  AudioFixture fx;
  fx.audio = make_stereo(480);

  SonareProjectTrackDesc track_desc{};
  track_desc.kind = SONARE_TRACK_AUDIO;
  track_desc.name = "audio";
  REQUIRE(sonare_project_add_track(project, &track_desc, &fx.track) == SONARE_OK);
  REQUIRE(fx.track != 0);

  SonareProjectClipDesc clip_desc{};
  clip_desc.track_id = fx.track;
  clip_desc.is_midi = 0;
  clip_desc.start_ppq = start_ppq;
  clip_desc.length_ppq = length_ppq;
  clip_desc.gain = 1.0f;
  clip_desc.audio_interleaved = fx.audio.data();
  clip_desc.audio_frames = static_cast<int64_t>(fx.audio.size() / 2);
  clip_desc.audio_channels = 2;
  clip_desc.audio_sample_rate = 48000;
  REQUIRE(sonare_project_add_clip(project, &clip_desc, &fx.clip) == SONARE_OK);
  REQUIRE(fx.clip != 0);
  return fx;
}

}  // namespace

TEST_CASE("C-ABI add_clip owns decoded audio in one undo transaction", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);

  SonareProjectTrackDesc track_desc{};
  track_desc.kind = SONARE_TRACK_AUDIO;
  track_desc.name = "audio";
  uint32_t track_id = 0;
  REQUIRE(sonare_project_add_track(project, &track_desc, &track_id) == SONARE_OK);
  const std::string before = serialize(project);

  const std::vector<float> audio = {0.25f, -0.25f, 0.5f, -0.5f};
  SonareProjectClipDesc clip_desc{};
  clip_desc.track_id = track_id;
  clip_desc.length_ppq = 1.0;
  clip_desc.gain = 1.0f;
  clip_desc.audio_interleaved = audio.data();
  clip_desc.audio_frames = 2;
  clip_desc.audio_channels = 2;
  clip_desc.audio_sample_rate = 48000;
  uint32_t clip_id = 0;
  REQUIRE(sonare_project_add_clip(project, &clip_desc, &clip_id) == SONARE_OK);
  const std::string added = serialize(project);

  size_t count = 0;
  REQUIRE(sonare_project_source_count(project, &count) == SONARE_OK);
  REQUIRE(count == 1);
  REQUIRE(project->audio.sources.size() == 1);
  const arr::SourceId source_id = project->audio.sources.begin()->first;
  REQUIRE(project->audio.sources.at(source_id).channels[0] == std::vector<float>{0.25f, 0.5f});
  REQUIRE(project->audio.sources.at(source_id).channels[1] == std::vector<float>{-0.25f, -0.5f});

  // One undo removes the clip, its source metadata, and decoded sample owner.
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);
  REQUIRE(sonare_project_source_count(project, &count) == SONARE_OK);
  REQUIRE(count == 0);
  REQUIRE(project->audio.sources.empty());

  // Redo restores the same ids, bytes, and sample content in one step.
  REQUIRE(sonare_project_redo(project) == SONARE_OK);
  REQUIRE(serialize(project) == added);
  REQUIRE(project->audio.sources.size() == 1);
  REQUIRE(project->audio.sources.at(source_id).channels[0] == std::vector<float>{0.25f, 0.5f});

  // A later command failure (overlap rejection) rolls the source metadata back
  // before the audio transfer command runs, leaving the existing store exact.
  uint32_t failed_clip_id = 123;
  REQUIRE(sonare_project_add_clip(project, &clip_desc, &failed_clip_id) ==
          SONARE_ERROR_INVALID_STATE);
  REQUIRE(failed_clip_id == 0);
  REQUIRE(serialize(project) == added);
  REQUIRE(project->audio.sources.size() == 1);
  REQUIRE(project->audio.sources.at(source_id).channels[0] == std::vector<float>{0.25f, 0.5f});

  SonareProjectCompileResult compile{};
  REQUIRE(sonare_project_compile(project, &compile, nullptr) == SONARE_OK);
  REQUIRE(compile.has_timeline == 1);
  sonare_free_project_compile_result(&compile);

  // Discarding the redo branch releases history-owned detached audio rather
  // than returning it to AudioContentStore as an orphan.
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(project->audio.sources.empty());
  REQUIRE(sonare_project_rename_track(project, track_id, "renamed") == SONARE_OK);
  REQUIRE(sonare_project_redo(project) == SONARE_ERROR_INVALID_STATE);
  REQUIRE(project->audio.sources.empty());
  REQUIRE(sonare_project_source_count(project, &count) == SONARE_OK);
  REQUIRE(count == 0);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI remove_clip collects orphaned source metadata and PCM", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);

  SonareProjectTrackDesc track_desc{};
  track_desc.kind = SONARE_TRACK_AUDIO;
  track_desc.name = "audio";
  uint32_t track_id = 0;
  REQUIRE(sonare_project_add_track(project, &track_desc, &track_id) == SONARE_OK);
  const std::string empty = serialize(project);

  const std::vector<float> audio = {0.25f, -0.25f, 0.5f, -0.5f};
  SonareProjectClipDesc clip_desc{};
  clip_desc.track_id = track_id;
  clip_desc.length_ppq = 1.0;
  clip_desc.gain = 1.0f;
  clip_desc.audio_interleaved = audio.data();
  clip_desc.audio_frames = 2;
  clip_desc.audio_channels = 2;
  clip_desc.audio_sample_rate = 48000;

  uint32_t clip_id = 0;
  REQUIRE(sonare_project_add_clip(project, &clip_desc, &clip_id) == SONARE_OK);
  const std::string added = serialize(project);
  const arr::SourceId source_id = project->audio.sources.begin()->first;

  REQUIRE(sonare_project_remove_clip(project, clip_id) == SONARE_OK);
  size_t source_count = 0;
  REQUIRE(sonare_project_source_count(project, &source_count) == SONARE_OK);
  REQUIRE(source_count == 0);
  REQUIRE(project->audio.sources.empty());
  REQUIRE(serialize(project) == empty);

  // Undo restores both the source registry and the exact PCM map node; redo
  // removes both again as a single user-visible edit.
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == added);
  REQUIRE(project->audio.sources.size() == 1);
  REQUIRE(project->audio.sources.at(source_id).channels[0] == std::vector<float>{0.25f, 0.5f});
  REQUIRE(sonare_project_redo(project) == SONARE_OK);
  REQUIRE(serialize(project) == empty);
  REQUIRE(project->audio.sources.empty());

  // Bound history to one entry, then repeat the public add/remove path. This
  // exercises release of discarded history-owned PCM and verifies that the
  // serialized project and live AudioContentStore remain steady.
  REQUIRE(sonare_project_set_max_undo_depth(project, 1) == SONARE_OK);
  for (int i = 0; i < 100; ++i) {
    clip_id = 0;
    REQUIRE(sonare_project_add_clip(project, &clip_desc, &clip_id) == SONARE_OK);
    REQUIRE(sonare_project_remove_clip(project, clip_id) == SONARE_OK);
    REQUIRE(sonare_project_source_count(project, &source_count) == SONARE_OK);
    REQUIRE(source_count == 0);
    REQUIRE(project->audio.sources.empty());
    REQUIRE(serialize(project) == empty);
  }

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI remove_clip retains sources shared by another clip", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  const AudioFixture first = add_audio_track_clip(project, 0.0, 1.0);
  REQUIRE(project->audio.sources.size() == 1);
  const arr::SourceId shared_source = project->audio.sources.begin()->first;

  // A second placement can reference the same source. It is deliberately
  // created at the model layer here because the public add API imports a new
  // source by design; public removal must nevertheless preserve shared data.
  arr::EditClip second;
  second.track_id = first.track;
  second.source_id = shared_source;
  second.start_ppq = 2.0;
  second.length_ppq = 1.0;
  second.gain = 1.0f;
  auto add_second = std::make_unique<arr::AddClip>(second);
  arr::AddClip* raw_second = add_second.get();
  REQUIRE(project->history.apply(std::move(add_second)));
  const uint32_t second_clip = raw_second->allocated_id();
  REQUIRE(second_clip != 0);

  REQUIRE(sonare_project_remove_clip(project, first.clip) == SONARE_OK);
  size_t source_count = 0;
  REQUIRE(sonare_project_source_count(project, &source_count) == SONARE_OK);
  REQUIRE(source_count == 1);
  REQUIRE(project->audio.sources.size() == 1);
  REQUIRE(project->audio.sources.find(shared_source) != project->audio.sources.end());

  REQUIRE(sonare_project_remove_clip(project, second_clip) == SONARE_OK);
  REQUIRE(sonare_project_source_count(project, &source_count) == SONARE_OK);
  REQUIRE(source_count == 0);
  REQUIRE(project->audio.sources.empty());
  sonare_project_destroy(project);
}

TEST_CASE("C-ABI add_midi_clip creates track source and clip as one transaction",
          "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  const std::string before = serialize(project);

  uint32_t track_id = 0;
  uint32_t clip_id = 0;
  REQUIRE(sonare_project_add_midi_clip(project, 2.0, 4.0, &track_id, &clip_id) == SONARE_OK);
  const std::string added = serialize(project);

  size_t track_count = 0;
  size_t clip_count = 0;
  size_t source_count = 0;
  REQUIRE(sonare_project_track_count(project, &track_count) == SONARE_OK);
  REQUIRE(sonare_project_clip_count(project, &clip_count) == SONARE_OK);
  REQUIRE(sonare_project_source_count(project, &source_count) == SONARE_OK);
  REQUIRE(track_count == 1);
  REQUIRE(clip_count == 1);
  REQUIRE(source_count == 1);

  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);
  REQUIRE(sonare_project_track_count(project, &track_count) == SONARE_OK);
  REQUIRE(sonare_project_clip_count(project, &clip_count) == SONARE_OK);
  REQUIRE(sonare_project_source_count(project, &source_count) == SONARE_OK);
  REQUIRE(track_count == 0);
  REQUIRE(clip_count == 0);
  REQUIRE(source_count == 0);

  REQUIRE(sonare_project_redo(project) == SONARE_OK);
  REQUIRE(serialize(project) == added);
  REQUIRE(sonare_project_track_count(project, &track_count) == SONARE_OK);
  REQUIRE(sonare_project_clip_count(project, &clip_count) == SONARE_OK);
  REQUIRE(sonare_project_source_count(project, &source_count) == SONARE_OK);
  REQUIRE(track_count == 1);
  REQUIRE(clip_count == 1);
  REQUIRE(source_count == 1);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI clear_history and set_max_undo_depth manage the undo stack",
          "[project][c-abi-edit][undo-depth]") {
  REQUIRE(sonare_project_clear_history(nullptr) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_max_undo_depth(nullptr, 4) == SONARE_ERROR_INVALID_PARAMETER);

  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);

  // Cap the retained undo depth, then apply more edits than the cap.
  REQUIRE(sonare_project_set_max_undo_depth(project, 3) == SONARE_OK);
  for (int i = 0; i < 6; ++i) {
    uint32_t track_id = 0;
    uint32_t clip_id = 0;
    REQUIRE(sonare_project_add_midi_clip(project, i * 4.0, 4.0, &track_id, &clip_id) == SONARE_OK);
  }
  REQUIRE(project->history.max_undo_depth() == 3);
  REQUIRE(project->history.undo_depth() == 3);

  // Zero is refused without replacing the installed cap or trimming its stack.
  REQUIRE(sonare_project_set_max_undo_depth(project, 0) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(std::string(sonare_last_error_message()) == "depth must be an integer in [1, 500000000]");
  REQUIRE(sonare_last_refusal_subject_count() == 1);
  CHECK(std::string(sonare_last_refusal_subject(0)) == "depth");
  CHECK(project->history.max_undo_depth() == 3);
  CHECK(project->history.undo_depth() == 3);
  for (int i = 0; i < 4; ++i) {
    uint32_t track_id = 0;
    uint32_t clip_id = 0;
    REQUIRE(sonare_project_add_midi_clip(project, 100 + i * 4.0, 4.0, &track_id, &clip_id) ==
            SONARE_OK);
  }
  int retained_after_refusal = 0;
  while (sonare_project_undo(project) == SONARE_OK) ++retained_after_refusal;
  CHECK(retained_after_refusal == 3);

  REQUIRE(sonare_project_set_max_undo_depth(project, 1) == SONARE_OK);
  CHECK(project->history.max_undo_depth() == 1);
  for (int i = 0; i < 3; ++i) {
    uint32_t track_id = 0;
    uint32_t clip_id = 0;
    REQUIRE(sonare_project_add_midi_clip(project, 200 + i * 4.0, 4.0, &track_id, &clip_id) ==
            SONARE_OK);
  }
  int retained_at_one = 0;
  while (sonare_project_undo(project) == SONARE_OK) ++retained_at_one;
  CHECK(retained_at_one == 1);

  constexpr size_t kMaxUndoDepth = sonare::kMaxAudioBufferSize;
  REQUIRE(sonare_project_set_max_undo_depth(project, kMaxUndoDepth) == SONARE_OK);
  CHECK(project->history.max_undo_depth() == kMaxUndoDepth);
  for (size_t invalid_depth : {kMaxUndoDepth + 1, std::numeric_limits<size_t>::max()}) {
    CHECK(sonare_project_set_max_undo_depth(project, invalid_depth) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(std::string(sonare_last_error_message()) == "depth must be an integer in [1, 500000000]");
    REQUIRE(sonare_last_refusal_subject_count() == 1);
    CHECK(std::string(sonare_last_refusal_subject(0)) == "depth");
    CHECK(project->history.max_undo_depth() == kMaxUndoDepth);
  }

  // The accepted cap of one retains a redo entry, then clear_history empties both stacks.
  CHECK(sonare_project_undo(project) == SONARE_ERROR_INVALID_STATE);
  REQUIRE(sonare_project_redo(project) == SONARE_OK);
  REQUIRE(sonare_project_clear_history(project) == SONARE_OK);
  REQUIRE(sonare_project_undo(project) == SONARE_ERROR_INVALID_STATE);
  REQUIRE(sonare_project_redo(project) == SONARE_ERROR_INVALID_STATE);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI project state refusals record a message naming their cause",
          "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  const auto message = [] { return std::string(sonare_last_error_message()); };

  REQUIRE(sonare_project_undo(project) == SONARE_ERROR_INVALID_STATE);
  CHECK(message() == "the project has no edit to undo");
  REQUIRE(sonare_project_redo(project) == SONARE_ERROR_INVALID_STATE);
  CHECK(message() == "the project has no edit to redo");

  // An audio track holding an audio clip cannot become a MIDI track; the edit itself refuses.
  AudioFixture fx = add_audio_track_clip(project, 0.0, 4.0);
  const std::string before = serialize(project);
  REQUIRE(sonare_project_set_track_kind(project, fx.track, SONARE_TRACK_MIDI) ==
          SONARE_ERROR_INVALID_STATE);
  CHECK(message() == "the track kind edit was not applied");
  CHECK(serialize(project) == before);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI set_mixer_scene_json stores a bus routing cycle the caller can replace",
          "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  sonare::mixing::api::Scene scene;
  sonare::mixing::api::Strip lead;
  lead.id = "lead";
  scene.strips.push_back(lead);
  scene.buses.push_back({"master", "master"});
  scene.buses.push_back({"sub", "submix"});
  scene.buses.push_back({"sub2", "submix"});
  scene.connections.push_back({"sub", "sub2"});
  const std::string accepted = sonare::mixing::api::scene_to_json(scene);
  REQUIRE(sonare_project_set_mixer_scene_json(project, accepted.c_str()) == SONARE_OK);
  const std::string before = serialize(project);

  // The cycle is a compile failure, not a load one: the stored scene reads back and is replaced.
  scene.connections.push_back({"sub2", "sub"});
  const std::string cyclic = sonare::mixing::api::scene_to_json(scene);
  REQUIRE(sonare_project_set_mixer_scene_json(project, cyclic.c_str()) == SONARE_OK);
  CHECK(serialize(project) != before);
  REQUIRE(sonare_project_set_mixer_scene_json(project, accepted.c_str()) == SONARE_OK);
  CHECK(serialize(project) == before);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI max history bytes accepts zero and tiny caps safely", "[project][c-abi-edit]") {
  REQUIRE(sonare_project_set_max_history_bytes(nullptr, 0) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_max_history_bytes(nullptr, std::numeric_limits<size_t>::max()) ==
          SONARE_ERROR_INVALID_PARAMETER);

  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  REQUIRE(project->history.max_history_bytes() == 256u * 1024u * 1024u);
  REQUIRE(sonare_project_set_max_history_bytes(project, std::numeric_limits<size_t>::max()) ==
          SONARE_OK);
  REQUIRE(project->history.max_history_bytes() == std::numeric_limits<size_t>::max());
  REQUIRE(sonare_project_set_max_history_bytes(project, 0) == SONARE_OK);
  REQUIRE(project->history.max_history_bytes() == 0);

  // A successful edit still mutates the project, but its command pair is too
  // large for a zero-byte budget and is therefore immediately non-undoable.
  SonareProjectTrackDesc desc{};
  desc.kind = SONARE_TRACK_AUDIO;
  desc.name = "tiny-cap";
  uint32_t track_id = 0;
  REQUIRE(sonare_project_add_track(project, &desc, &track_id) == SONARE_OK);
  REQUIRE(track_id != 0);
  size_t track_count = 0;
  REQUIRE(sonare_project_track_count(project, &track_count) == SONARE_OK);
  REQUIRE(track_count == 1);
  REQUIRE(sonare_project_undo(project) == SONARE_ERROR_INVALID_STATE);

  // A tiny positive cap is accepted and remains safe for compound edits that
  // move detached PCM/map nodes through the history command state.
  REQUIRE(sonare_project_set_max_history_bytes(project, 1) == SONARE_OK);
  std::vector<float> pcm = {0.25f, -0.5f};
  SonareProjectClipDesc clip{};
  clip.track_id = track_id;
  clip.start_ppq = 0.0;
  clip.length_ppq = 1.0;
  clip.audio_interleaved = pcm.data();
  clip.audio_frames = 2;
  clip.audio_channels = 1;
  clip.audio_sample_rate = 48000;
  uint32_t clip_id = 0;
  REQUIRE(sonare_project_add_clip(project, &clip, &clip_id) == SONARE_OK);
  REQUIRE(clip_id != 0);
  REQUIRE(project->audio.sources.size() == 1);
  REQUIRE(sonare_project_undo(project) == SONARE_ERROR_INVALID_STATE);
  REQUIRE(project->audio.sources.size() == 1);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI detached PCM edits become non-undoable at a byte boundary",
          "[project][c-abi-edit][history_bytes]") {
  SECTION("remove_clip") {
    SonareProject* project = nullptr;
    REQUIRE(sonare_project_create(&project) == SONARE_OK);
    REQUIRE(sonare_project_set_max_history_bytes(project, 1) == SONARE_OK);

    SonareProjectTrackDesc track_desc{};
    track_desc.kind = SONARE_TRACK_AUDIO;
    uint32_t track_id = 0;
    REQUIRE(sonare_project_add_track(project, &track_desc, &track_id) == SONARE_OK);

    const std::vector<float> samples = {0.25f, -0.5f};
    SonareProjectClipDesc clip_desc{};
    clip_desc.track_id = track_id;
    clip_desc.length_ppq = 1.0;
    clip_desc.gain = 1.0f;
    clip_desc.audio_interleaved = samples.data();
    clip_desc.audio_frames = static_cast<int64_t>(samples.size());
    clip_desc.audio_channels = 1;
    clip_desc.audio_sample_rate = 48000;
    uint32_t clip_id = 0;
    REQUIRE(sonare_project_add_clip(project, &clip_desc, &clip_id) == SONARE_OK);
    REQUIRE(project->audio.sources.size() == 1);

    // remove_clip detaches the PCM map node into its history-owned command
    // state; the one-byte cap must discard that chain while preserving success.
    REQUIRE(sonare_project_remove_clip(project, clip_id) == SONARE_OK);
    REQUIRE(project->audio.sources.empty());
    REQUIRE(sonare_project_undo(project) == SONARE_ERROR_INVALID_STATE);
    sonare_project_destroy(project);
  }

  SECTION("set_source_audio") {
    SonareProject* project = nullptr;
    REQUIRE(sonare_project_create(&project) == SONARE_OK);
    REQUIRE(sonare_project_set_max_history_bytes(project, 1) == SONARE_OK);

    SonareProjectTrackDesc track_desc{};
    track_desc.kind = SONARE_TRACK_AUDIO;
    uint32_t track_id = 0;
    REQUIRE(sonare_project_add_track(project, &track_desc, &track_id) == SONARE_OK);

    const std::vector<float> initial = {0.25f, -0.5f};
    SonareProjectClipDesc clip_desc{};
    clip_desc.track_id = track_id;
    clip_desc.length_ppq = 1.0;
    clip_desc.gain = 1.0f;
    clip_desc.audio_interleaved = initial.data();
    clip_desc.audio_frames = static_cast<int64_t>(initial.size());
    clip_desc.audio_channels = 1;
    clip_desc.audio_sample_rate = 48000;
    uint32_t clip_id = 0;
    REQUIRE(sonare_project_add_clip(project, &clip_desc, &clip_id) == SONARE_OK);
    const arr::SourceId source_id = project->audio.sources.begin()->first;

    const std::vector<float> replacement = {-1.0f, 0.75f};
    REQUIRE(sonare_project_set_source_audio(project, source_id, replacement.data(),
                                            static_cast<int64_t>(replacement.size()), 1,
                                            48000) == SONARE_OK);
    REQUIRE(project->audio.sources.at(source_id).channels.front() == replacement);
    REQUIRE(sonare_project_undo(project) == SONARE_ERROR_INVALID_STATE);
    sonare_project_destroy(project);
  }

  SECTION("external_stems") {
    SonareProject* project = nullptr;
    REQUIRE(sonare_project_create(&project) == SONARE_OK);
    REQUIRE(sonare_project_set_sample_rate(project, 48000) == SONARE_OK);
    REQUIRE(sonare_project_set_max_history_bytes(project, 1) == SONARE_OK);

    const std::vector<float> left = {1.0f, 0.5f};
    const std::vector<float> right = {-0.5f, -0.25f};
    const float* planes[] = {left.data(), right.data()};
    SonareExternalStemDesc stem{};
    stem.name = "boundary";
    stem.layout = SONARE_EXTERNAL_STEM_STEREO;
    stem.planar_samples = planes;
    stem.frame_count = left.size();
    stem.start_frame = 0;
    SonareExternalStemImportRequest request;
    sonare_external_stem_import_request_init(&request);
    request.sample_rate = 48000;
    request.stems = &stem;
    request.stem_count = 1;
    SonareExternalStemImportResult result{};
    REQUIRE(sonare_project_import_external_stems(project, &request, &result) == SONARE_OK);
    REQUIRE(result.count == 1);
    sonare_free_external_stem_import_result(&result);
    REQUIRE(project->audio.sources.size() == 1);
    REQUIRE(project->history.project().tracks().size() == 1);
    REQUIRE(project->history.project().clips().size() == 1);
    REQUIRE(sonare_project_undo(project) == SONARE_ERROR_INVALID_STATE);
    sonare_project_destroy(project);
  }
}

TEST_CASE("C-ABI set_sample_rate names its accepted range when it refuses one",
          "[project][c-abi-edit]") {
  // Documenting the range only helps a caller who reads the header. The one who
  // hits it at runtime saw a bare "invalid parameter" for a rate nothing told
  // them was out of bounds, on every facade, since the error code is all any of
  // them has to report.
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);

  REQUIRE(sonare_project_set_sample_rate(project, 4000) == SONARE_ERROR_INVALID_PARAMETER);
  const std::string too_low = sonare_last_error_message();
  CAPTURE(too_low);
  REQUIRE(too_low.find("8000") != std::string::npos);
  REQUIRE(too_low.find("384000") != std::string::npos);

  REQUIRE(sonare_project_set_sample_rate(project, 1'000'000) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(std::string(sonare_last_error_message()).find("384000") != std::string::npos);

  // A rate inside the range still succeeds and leaves no error behind it.
  REQUIRE(sonare_project_set_sample_rate(project, 48000) == SONARE_OK);
  REQUIRE(std::string(sonare_last_error_message()).empty());

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI set_sample_rate is undoable like every other setter", "[project][c-abi-edit]") {
  // Every facade documents that all mutation routes through the native
  // EditHistory, so undo() must return the whole serialized project to what it
  // was -- a setter that writes straight to the Project leaves its value behind
  // after an undo that reported success, and that wrong rate is what gets
  // saved and what later bounces and resampling read.
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  REQUIRE(sonare_project_set_sample_rate(project, 48000) == SONARE_OK);

  const std::string before = serialize(project);
  double rate = 0.0;
  REQUIRE(sonare_project_get_sample_rate(project, &rate) == SONARE_OK);
  REQUIRE(rate == 48000.0);

  REQUIRE(sonare_project_set_sample_rate(project, 96000) == SONARE_OK);
  REQUIRE(sonare_project_get_sample_rate(project, &rate) == SONARE_OK);
  REQUIRE(rate == 96000.0);
  REQUIRE(serialize(project) != before);

  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(sonare_project_get_sample_rate(project, &rate) == SONARE_OK);
  CHECK(rate == 48000.0);
  CHECK(serialize(project) == before);

  // And redo puts it back, so the command is a full member of the stack rather
  // than a one-way trip.
  REQUIRE(sonare_project_redo(project) == SONARE_OK);
  REQUIRE(sonare_project_get_sample_rate(project, &rate) == SONARE_OK);
  CHECK(rate == 96000.0);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI remove_clip removes and undo restores", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  REQUIRE(sonare_project_set_sample_rate(project, 48000) == SONARE_OK);
  AudioFixture fx = add_audio_track_clip(project, 0.0, 4.0);

  const std::string before = serialize(project);

  REQUIRE(sonare_project_remove_clip(project, fx.clip) == SONARE_OK);
  REQUIRE(serialize(project) != before);

  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  REQUIRE(sonare_project_redo(project) == SONARE_OK);
  REQUIRE(serialize(project) != before);

  // Invalid params.
  REQUIRE(sonare_project_remove_clip(nullptr, fx.clip) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_remove_clip(project, 0) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_remove_clip(project, 999999) == SONARE_ERROR_INVALID_PARAMETER);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI set_clip_gain incl. gain=0 mute and undo", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  AudioFixture fx = add_audio_track_clip(project, 0.0, 4.0);

  const std::string before = serialize(project);

  // Explicit gain = 0 (muted) is accepted (add_clip coerces 0 -> 1.0; this is
  // the path that lets a caller actually mute a clip).
  REQUIRE(sonare_project_set_clip_gain(project, fx.clip, 0.0f) == SONARE_OK);
  const std::string muted = serialize(project);
  REQUIRE(muted != before);

  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  // A non-zero gain round-trips through undo too.
  REQUIRE(sonare_project_set_clip_gain(project, fx.clip, 0.5f) == SONARE_OK);
  REQUIRE(serialize(project) != before);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  // Invalid: negative / non-finite / unknown clip.
  REQUIRE(sonare_project_set_clip_gain(project, fx.clip, -0.1f) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_clip_gain(project, fx.clip, std::nanf("")) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_clip_gain(project, 0, 1.0f) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_clip_gain(project, 999999, 1.0f) == SONARE_ERROR_INVALID_PARAMETER);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI set_clip_fade applies and undo restores", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  AudioFixture fx = add_audio_track_clip(project, 0.0, 8.0);
  const std::string before = serialize(project);

  SonareProjectClipFade fade_in{};
  fade_in.length_ppq = 0.5;
  fade_in.curve = SONARE_FADE_CURVE_EQUAL_POWER;
  SonareProjectClipFade fade_out{};
  fade_out.length_ppq = 1.0;
  fade_out.curve = SONARE_FADE_CURVE_EXPONENTIAL;

  REQUIRE(sonare_project_set_clip_fade(project, fx.clip, &fade_in, &fade_out) == SONARE_OK);
  REQUIRE(serialize(project) != before);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  // Zero-length fade is valid (no fade).
  SonareProjectClipFade none{};
  REQUIRE(sonare_project_set_clip_fade(project, fx.clip, &none, &none) == SONARE_OK);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);

  // Invalid: null descs, negative length, out-of-range curve, bad clip.
  REQUIRE(sonare_project_set_clip_fade(project, fx.clip, nullptr, &fade_out) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_clip_fade(project, fx.clip, &fade_in, nullptr) ==
          SONARE_ERROR_INVALID_PARAMETER);
  SonareProjectClipFade bad_len{};
  bad_len.length_ppq = -1.0;
  REQUIRE(sonare_project_set_clip_fade(project, fx.clip, &bad_len, &fade_out) ==
          SONARE_ERROR_INVALID_PARAMETER);
  SonareProjectClipFade bad_curve{};
  bad_curve.curve = 99;
  REQUIRE(sonare_project_set_clip_fade(project, fx.clip, &bad_curve, &fade_out) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_clip_fade(project, 999999, &fade_in, &fade_out) ==
          SONARE_ERROR_INVALID_PARAMETER);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI resolves canonical clip fade curve names", "[project][c-abi-edit]") {
  const struct {
    const char* name;
    uint32_t curve;
  } kCanonical[] = {{"linear", SONARE_FADE_CURVE_LINEAR},
                    {"equalPower", SONARE_FADE_CURVE_EQUAL_POWER},
                    {"exponential", SONARE_FADE_CURVE_EXPONENTIAL},
                    {"logarithmic", SONARE_FADE_CURVE_LOGARITHMIC}};
  for (const auto& row : kCanonical) {
    uint32_t curve = 99;
    REQUIRE(sonare_project_fade_curve_from_name(row.name, &curve) == SONARE_OK);
    CHECK(curve == row.curve);
  }
  // One spelling per value: case variants, separators and abbreviations are refused.
  for (const char* other :
       {"Equal_Power", "equal-power", "equalpower", "EXP", "exp", "log", "Linear", "unknown"}) {
    uint32_t curve = 99;
    CHECK(sonare_project_fade_curve_from_name(other, &curve) == SONARE_ERROR_INVALID_PARAMETER);
  }
}

TEST_CASE("C-ABI set_clip_loop applies and undo restores", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  AudioFixture fx = add_audio_track_clip(project, 0.0, 8.0);
  const std::string before = serialize(project);

  REQUIRE(sonare_project_set_clip_loop(project, fx.clip, SONARE_LOOP_MODE_LOOP, 2.0, 0.0) ==
          SONARE_OK);
  REQUIRE(serialize(project) != before);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  // Turning loop off with length 0 is valid.
  REQUIRE(sonare_project_set_clip_loop(project, fx.clip, SONARE_LOOP_MODE_OFF, 0.0, 0.0) ==
          SONARE_OK);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);

  // A loop crossfade round-trips through serialization and undo restores it.
  REQUIRE(sonare_project_set_clip_loop(project, fx.clip, SONARE_LOOP_MODE_LOOP, 4.0, 0.5) ==
          SONARE_OK);
  const std::string with_crossfade = serialize(project);
  REQUIRE(with_crossfade.find("loopCrossfadePpq") != std::string::npos);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  // Looping with length 0 means "loop the entire clip"; it is accepted and
  // round-trips through undo.
  REQUIRE(sonare_project_set_clip_loop(project, fx.clip, SONARE_LOOP_MODE_LOOP, 0.0, 0.0) ==
          SONARE_OK);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  // Invalid: negative loop length, bad mode, bad clip, negative crossfade.
  REQUIRE(sonare_project_set_clip_loop(project, fx.clip, SONARE_LOOP_MODE_LOOP, -1.0, 0.0) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_clip_loop(project, fx.clip, 7, 2.0, 0.0) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_clip_loop(project, 999999, SONARE_LOOP_MODE_LOOP, 2.0, 0.0) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_clip_loop(project, fx.clip, SONARE_LOOP_MODE_LOOP, 2.0, -1.0) ==
          SONARE_ERROR_INVALID_PARAMETER);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI set_clip_takes and comp segments apply and undo", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  AudioFixture fx = add_audio_track_clip(project, 0.0, 8.0);
  const std::string before = serialize(project);

  SonareProjectClipTake takes[2]{};
  takes[0].id = 1;
  takes[0].source_id = 0;
  takes[0].source_offset_ppq = 0.0;
  takes[0].name = "take A";
  takes[1].id = 2;
  takes[1].source_id = 0;
  takes[1].source_offset_ppq = 1.0;
  takes[1].name = "take B";
  REQUIRE(sonare_project_set_clip_takes(project, fx.clip, takes, 2, 1) == SONARE_OK);
  const std::string with_takes = serialize(project);
  REQUIRE(with_takes != before);
  REQUIRE(with_takes.find("\"takes\"") != std::string::npos);
  REQUIRE(with_takes.find("\"activeTakeId\":1") != std::string::npos);

  SonareProjectClipCompSegment segments[2]{};
  segments[0].start_ppq = 0.0;
  segments[0].end_ppq = 2.0;
  segments[0].take_id = 1;
  segments[1].start_ppq = 2.0;
  segments[1].end_ppq = 4.0;
  segments[1].take_id = 2;
  REQUIRE(sonare_project_set_clip_comp_segments(project, fx.clip, segments, 2) == SONARE_OK);
  const std::string with_comp = serialize(project);
  REQUIRE(with_comp != with_takes);
  REQUIRE(with_comp.find("\"compSegments\"") != std::string::npos);

  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == with_takes);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);
  REQUIRE(sonare_project_redo(project) == SONARE_OK);
  REQUIRE(serialize(project) == with_takes);

  SonareProjectClipTake dup[2] = {takes[0], takes[0]};
  REQUIRE(sonare_project_set_clip_takes(project, fx.clip, dup, 2, 1) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_clip_takes(project, fx.clip, takes, 2, 99) ==
          SONARE_ERROR_INVALID_PARAMETER);
  SonareProjectClipCompSegment bad_segment{};
  bad_segment.start_ppq = 4.0;
  bad_segment.end_ppq = 2.0;
  bad_segment.take_id = 1;
  REQUIRE(sonare_project_set_clip_comp_segments(project, fx.clip, &bad_segment, 1) ==
          SONARE_ERROR_INVALID_PARAMETER);
  segments[1].take_id = 99;
  REQUIRE(sonare_project_set_clip_comp_segments(project, fx.clip, segments, 2) ==
          SONARE_ERROR_INVALID_PARAMETER);

  segments[1].take_id = 2;
  REQUIRE(sonare_project_set_clip_comp_segments(project, fx.clip, segments, 2) == SONARE_OK);
  REQUIRE(sonare_project_set_clip_loop(project, fx.clip, SONARE_LOOP_MODE_LOOP, 2.0, 0.0) ==
          SONARE_ERROR_INVALID_STATE);

  SonareProjectClipCompSegment whole_segment{};
  whole_segment.start_ppq = 0.0;
  whole_segment.end_ppq = 8.0;
  whole_segment.take_id = 1;
  REQUIRE(sonare_project_set_clip_comp_segments(project, fx.clip, &whole_segment, 1) == SONARE_OK);
  REQUIRE(sonare_project_set_clip_loop(project, fx.clip, SONARE_LOOP_MODE_LOOP, 2.0, 0.0) ==
          SONARE_OK);
  REQUIRE(sonare_project_set_clip_comp_segments(project, fx.clip, segments, 2) ==
          SONARE_ERROR_INVALID_PARAMETER);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI rejects takes and comp segments on MIDI clips", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  uint32_t midi_track = 0;
  uint32_t midi_clip = 0;
  REQUIRE(sonare_project_add_midi_clip(project, 0.0, 4.0, &midi_track, &midi_clip) == SONARE_OK);
  const std::string before = serialize(project);

  SonareProjectClipTake take{};
  take.id = 1;
  take.source_id = 0;
  take.source_offset_ppq = 0.0;
  take.name = "midi take";
  REQUIRE(sonare_project_set_clip_takes(project, midi_clip, &take, 1, 1) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(serialize(project) == before);

  SonareProjectClipCompSegment segment{};
  segment.start_ppq = 0.0;
  segment.end_ppq = 1.0;
  segment.take_id = 0;
  REQUIRE(sonare_project_set_clip_comp_segments(project, midi_clip, &segment, 1) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(serialize(project) == before);

  REQUIRE(sonare_project_set_clip_takes(project, midi_clip, nullptr, 0, 0) == SONARE_OK);
  REQUIRE(sonare_project_set_clip_comp_segments(project, midi_clip, nullptr, 0) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI loop recording audio is split into clip takes", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);

  SonareProjectTrackDesc track{};
  track.kind = SONARE_TRACK_AUDIO;
  uint32_t track_id = 0;
  REQUIRE(sonare_project_add_track(project, &track, &track_id) == SONARE_OK);
  const std::string before = serialize(project);

  std::vector<float> audio(48000, 0.0f);
  std::fill(audio.begin(), audio.begin() + 24000, 0.25f);
  std::fill(audio.begin() + 24000, audio.end(), 0.75f);

  SonareProjectLoopRecordingDesc desc{};
  desc.track_id = track_id;
  desc.start_ppq = 0.0;
  desc.loop_length_ppq = 1.0;
  desc.audio_interleaved = audio.data();
  desc.audio_frames = 48000;
  desc.audio_channels = 1;
  desc.audio_sample_rate = 48000;
  uint32_t clip_id = 0;
  size_t take_count = 0;
  REQUIRE(sonare_project_add_loop_recording_takes(project, &desc, &clip_id, &take_count) ==
          SONARE_OK);
  REQUIRE(clip_id != 0);
  REQUIRE(take_count == 2);
  REQUIRE(project->audio.sources.size() == 2);

  const std::string json = serialize(project);
  REQUIRE(json.find("\"takes\"") != std::string::npos);
  REQUIRE(json.find("\"activeTakeId\":2") != std::string::npos);
  REQUIRE(json.find("\"lengthPpq\":1") != std::string::npos);

  SonareProjectCompileResult compile{};
  REQUIRE(sonare_project_compile(project, &compile, nullptr) == SONARE_OK);
  REQUIRE(compile.has_timeline == 1);
  sonare_free_project_compile_result(&compile);

  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  const std::string undone = serialize(project);
  REQUIRE(undone == before);
  REQUIRE(project->audio.sources.empty());

  REQUIRE(sonare_project_redo(project) == SONARE_OK);
  REQUIRE(serialize(project) == json);
  REQUIRE(project->audio.sources.size() == 2);
  REQUIRE(sonare_project_compile(project, &compile, nullptr) == SONARE_OK);
  REQUIRE(compile.has_timeline == 1);
  sonare_free_project_compile_result(&compile);

  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);
  REQUIRE(project->audio.sources.empty());

  desc.track_id = 9999;
  REQUIRE(sonare_project_add_loop_recording_takes(project, &desc, &clip_id, &take_count) ==
          SONARE_ERROR_INVALID_PARAMETER);
  sonare_project_destroy(project);

  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  AudioFixture existing = add_audio_track_clip(project, 0.0, 1.0);
  const std::string before_failed_add = serialize(project);
  desc.track_id = existing.track;
  desc.start_ppq = 0.0;
  desc.loop_length_ppq = 1.0;
  clip_id = 0;
  take_count = 0;
  REQUIRE(sonare_project_add_loop_recording_takes(project, &desc, &clip_id, &take_count) ==
          SONARE_ERROR_INVALID_STATE);
  REQUIRE(clip_id == 0);
  REQUIRE(take_count == 0);
  REQUIRE(serialize(project) == before_failed_add);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project).find("\"clips\":[]") != std::string::npos);
  sonare_project_destroy(project);
}

namespace {

struct LoopCaptureResult {
  SonareError error = SONARE_OK;
  size_t take_count = 0;
  std::string json;

  /// Number of takes the project JSON marks partial.
  size_t partial_takes() const {
    size_t count = 0;
    for (size_t at = json.find("\"partial\":true"); at != std::string::npos;
         at = json.find("\"partial\":true", at + 1)) {
      ++count;
    }
    return count;
  }
};

LoopCaptureResult add_loop_capture(int64_t frames, uint32_t flags) {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  SonareProjectTrackDesc track{};
  track.kind = SONARE_TRACK_AUDIO;
  uint32_t track_id = 0;
  REQUIRE(sonare_project_add_track(project, &track, &track_id) == SONARE_OK);

  std::vector<float> audio(static_cast<size_t>(frames), 0.5f);
  SonareProjectLoopRecordingDesc desc{};
  desc.track_id = track_id;
  desc.flags = flags;
  desc.start_ppq = 0.0;
  desc.loop_length_ppq = 1.0;
  desc.audio_interleaved = audio.data();
  desc.audio_frames = frames;
  desc.audio_channels = 1;
  desc.audio_sample_rate = 48000;
  LoopCaptureResult out;
  uint32_t clip_id = 0;
  out.error = sonare_project_add_loop_recording_takes(project, &desc, &clip_id, &out.take_count);
  out.json = serialize(project);
  sonare_project_destroy(project);
  return out;
}

}  // namespace

TEST_CASE("C-ABI loop recording keeps a partial last take inactive", "[project][c-abi-edit]") {
  // One loop at the default tempo is 24000 frames at 48 kHz.
  const auto partial = add_loop_capture(36000, 0);
  REQUIRE(partial.error == SONARE_OK);
  REQUIRE(partial.take_count == 2);
  REQUIRE(partial.partial_takes() == 1);
  REQUIRE(partial.json.find("\"partial\":true") > partial.json.find("\"name\":\"take 2\""));
  REQUIRE(partial.json.find("\"activeTakeId\":1") != std::string::npos);

  const auto dropped = add_loop_capture(36000, SONARE_PROJECT_LOOP_RECORDING_DROP_PARTIAL_TAIL);
  REQUIRE(dropped.error == SONARE_OK);
  REQUIRE(dropped.take_count == 1);
  REQUIRE(dropped.partial_takes() == 0);

  const auto shorter = add_loop_capture(12000, 0);
  REQUIRE(shorter.error == SONARE_OK);
  REQUIRE(shorter.take_count == 1);
  REQUIRE(shorter.partial_takes() == 1);
  REQUIRE(shorter.json.find("\"activeTakeId\":1") != std::string::npos);

  const auto shorter_dropped =
      add_loop_capture(12000, SONARE_PROJECT_LOOP_RECORDING_DROP_PARTIAL_TAIL);
  REQUIRE(shorter_dropped.error == SONARE_ERROR_INVALID_PARAMETER);
}

TEST_CASE("C-ABI loop recording treats a one-frame remainder as rounding",
          "[project][c-abi-edit]") {
  const auto one_frame = add_loop_capture(1, 0);
  REQUIRE(one_frame.error == SONARE_OK);
  CHECK(one_frame.take_count == 1);
  CHECK(one_frame.partial_takes() == 1);

  const auto dropped = add_loop_capture(1, SONARE_PROJECT_LOOP_RECORDING_DROP_PARTIAL_TAIL);
  CHECK(dropped.error == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(dropped.take_count == 0);

  const auto extra_frame = add_loop_capture(48001, 0);
  REQUIRE(extra_frame.error == SONARE_OK);
  REQUIRE(extra_frame.take_count == 2);
  REQUIRE(extra_frame.partial_takes() == 0);
  REQUIRE(extra_frame.json.find("\"activeTakeId\":2") != std::string::npos);

  const auto short_frame = add_loop_capture(47999, 0);
  REQUIRE(short_frame.error == SONARE_OK);
  REQUIRE(short_frame.take_count == 2);
  REQUIRE(short_frame.partial_takes() == 0);
  REQUIRE(short_frame.json.find("\"activeTakeId\":2") != std::string::npos);
}

TEST_CASE("C-ABI loop recording partial mark survives a project JSON round trip",
          "[project][c-abi-edit]") {
  const auto partial = add_loop_capture(36000, 0);
  SonareProject* loaded = nullptr;
  REQUIRE(sonare_project_deserialize(partial.json.data(), partial.json.size(), &loaded, nullptr) ==
          SONARE_OK);
  REQUIRE(serialize(loaded) == partial.json);
  sonare_project_destroy(loaded);
}

TEST_CASE("C-ABI loop recording rejects unknown flag bits", "[project][c-abi-edit]") {
  REQUIRE(add_loop_capture(48000, 2u).error == SONARE_ERROR_INVALID_PARAMETER);
}

TEST_CASE("C-ABI set_clip_source rebinds and undo restores", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);

  // Two audio clips on two tracks => two distinct audio sources.
  AudioFixture a = add_audio_track_clip(project, 0.0, 4.0);
  AudioFixture b = add_audio_track_clip(project, 0.0, 4.0);

  // Discover b's source id by rebinding a's clip to it: we can't read ids
  // directly through the C surface, but source ids are allocated monotonically;
  // clip b's source is the second registered audio source (id 2).
  const std::string before = serialize(project);
  REQUIRE(sonare_project_set_clip_source(project, a.clip, /*source_id=*/2) == SONARE_OK);
  REQUIRE(serialize(project) != before);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  // Invalid: unknown source / clip, zero ids.
  REQUIRE(sonare_project_set_clip_source(project, a.clip, 999999) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_clip_source(project, 999999, 2) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_clip_source(project, a.clip, 0) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_clip_source(project, 0, 2) == SONARE_ERROR_INVALID_PARAMETER);
  (void)b;

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI duplicate_clip allocates a new id and undo restores", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  AudioFixture fx = add_audio_track_clip(project, 0.0, 2.0);
  const std::string before = serialize(project);

  uint32_t dup = 0;
  REQUIRE(sonare_project_duplicate_clip(project, fx.clip, 4.0, &dup) == SONARE_OK);
  REQUIRE(dup != 0);
  REQUIRE(dup != fx.clip);
  REQUIRE(serialize(project) != before);

  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  // Invalid: bad clip / start, zero id.
  uint32_t dud = 123;
  REQUIRE(sonare_project_duplicate_clip(project, 999999, 4.0, &dud) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(dud == 0);
  REQUIRE(sonare_project_duplicate_clip(project, fx.clip, -1.0, &dud) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_duplicate_clip(project, 0, 4.0, &dud) == SONARE_ERROR_INVALID_PARAMETER);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI rename_track / remove_track with undo", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  AudioFixture fx = add_audio_track_clip(project, 0.0, 4.0);
  const std::string before = serialize(project);

  REQUIRE(sonare_project_rename_track(project, fx.track, "lead-vox") == SONARE_OK);
  REQUIRE(serialize(project) != before);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  // NULL name clears to empty (still a valid command).
  REQUIRE(sonare_project_rename_track(project, fx.track, nullptr) == SONARE_OK);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  // remove_track removes track (and its clips); undo restores everything.
  REQUIRE(sonare_project_remove_track(project, fx.track) == SONARE_OK);
  REQUIRE(serialize(project) != before);
  size_t source_count = 0;
  REQUIRE(sonare_project_source_count(project, &source_count) == SONARE_OK);
  REQUIRE(source_count == 0);
  REQUIRE(project->audio.sources.empty());
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);
  REQUIRE(project->audio.sources.size() == 1);

  // Invalid params.
  REQUIRE(sonare_project_rename_track(project, 0, "x") == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_rename_track(project, 999999, "x") == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_remove_track(project, 0) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_remove_track(project, 999999) == SONARE_ERROR_INVALID_PARAMETER);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI set_track_route with undo", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  AudioFixture fx = add_audio_track_clip(project, 0.0, 4.0);
  const std::string before = serialize(project);

  REQUIRE(sonare_project_set_track_route(project, fx.track, "strip:vox", "bus:main") == SONARE_OK);
  REQUIRE(serialize(project) != before);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  // Null arguments clear the route (a no-op here).
  REQUIRE(sonare_project_set_track_route(project, fx.track, nullptr, nullptr) == SONARE_OK);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  // Invalid track.
  REQUIRE(sonare_project_set_track_route(project, 0, "a", "b") == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_track_route(project, 999999, "a", "b") ==
          SONARE_ERROR_INVALID_PARAMETER);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI set_track_gain/mute/solo/pan with undo", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  AudioFixture fx = add_audio_track_clip(project, 0.0, 4.0);
  const std::string before = serialize(project);

  REQUIRE(sonare_project_set_track_gain(project, fx.track, 0.5f) == SONARE_OK);
  REQUIRE(serialize(project) != before);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  REQUIRE(sonare_project_set_track_mute(project, fx.track, 1) == SONARE_OK);
  REQUIRE(serialize(project) != before);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  REQUIRE(sonare_project_set_track_solo(project, fx.track, 1) == SONARE_OK);
  REQUIRE(serialize(project) != before);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  REQUIRE(sonare_project_set_track_pan(project, fx.track, -0.5f) == SONARE_OK);
  REQUIRE(serialize(project) != before);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  // Invalid track ids are rejected for every setter.
  REQUIRE(sonare_project_set_track_gain(project, 0, 1.0f) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_track_gain(project, 999999, 1.0f) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_track_mute(project, 999999, 1) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_track_solo(project, 999999, 1) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_track_pan(project, 999999, 0.0f) == SONARE_ERROR_INVALID_PARAMETER);

  // Non-finite / negative numeric inputs are rejected at the ABI boundary, matching
  // the set_clip_gain contract, and leave the project unmutated.
  REQUIRE(sonare_project_set_track_gain(project, fx.track, -0.1f) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_track_gain(project, fx.track, std::nanf("")) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_track_pan(project, fx.track, std::nanf("")) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(serialize(project) == before);

  // A pan outside [-1, 1] is refused rather than clamped; the project and undo history
  // are unchanged.
  REQUIRE(sonare_project_set_track_pan(project, fx.track, 1.5f) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_track_pan(project, fx.track, -1.01f) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(serialize(project) == before);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI set_track_kind with undo", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);

  SonareProjectTrackDesc track_desc{};
  track_desc.kind = SONARE_TRACK_AUDIO;
  track_desc.name = "utility";
  uint32_t track = 0;
  REQUIRE(sonare_project_add_track(project, &track_desc, &track) == SONARE_OK);
  const std::string before = serialize(project);

  REQUIRE(sonare_project_set_track_kind(project, track, SONARE_TRACK_AUX) == SONARE_OK);
  const std::string aux = serialize(project);
  REQUIRE(aux != before);
  REQUIRE(aux.find("\"kind\":\"aux\"") != std::string::npos);

  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);
  REQUIRE(sonare_project_redo(project) == SONARE_OK);
  REQUIRE(serialize(project) == aux);

  REQUIRE(sonare_project_set_track_kind(project, 0, SONARE_TRACK_AUDIO) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_track_kind(project, 999999, SONARE_TRACK_AUDIO) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_track_kind(project, track, 99) == SONARE_ERROR_INVALID_PARAMETER);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI set_warp_map/remove_warp_map with clip reference and undo",
          "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  AudioFixture fx = add_audio_track_clip(project, 0.0, 4.0);
  const std::string before = serialize(project);

  SonareProjectWarpAnchor anchors[] = {{0.0, 0.0}, {48000.0, 44100.0}};
  SonareProjectWarpMapDesc map{};
  map.id = 77;
  map.name = "manual warp";
  map.anchors = anchors;
  map.anchor_count = 2;
  REQUIRE(sonare_project_set_warp_map(project, &map) == SONARE_OK);
  REQUIRE(sonare_project_set_clip_warp_ref(project, fx.clip, 77) == SONARE_OK);
  REQUIRE(sonare_project_set_clip_warp_mode(project, fx.clip, SONARE_PROJECT_WARP_MODE_REPITCH) ==
          SONARE_OK);
  const std::string mapped = serialize(project);
  REQUIRE(mapped.find("\"warpMaps\"") != std::string::npos);
  REQUIRE(mapped.find("\"id\":77") != std::string::npos);
  REQUIRE(mapped.find("\"name\":\"manual warp\"") != std::string::npos);
  REQUIRE(mapped.find("\"warpRefId\":77") != std::string::npos);
  REQUIRE(mapped.find("\"warpMode\":\"repitch\"") != std::string::npos);

  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project).find("\"warpMode\":\"off\"") != std::string::npos);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project).find("\"warpRefId\":0") != std::string::npos);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);
  REQUIRE(sonare_project_redo(project) == SONARE_OK);
  REQUIRE(sonare_project_redo(project) == SONARE_OK);
  REQUIRE(sonare_project_redo(project) == SONARE_OK);
  REQUIRE(serialize(project) == mapped);

  uint32_t split_id = 0;
  CHECK(sonare_project_split_clip(project, fx.clip, 2.0, &split_id) == SONARE_ERROR_INVALID_STATE);
  CHECK(sonare_project_trim_clip(project, fx.clip, 0.5, 3.0) == SONARE_ERROR_INVALID_STATE);

  REQUIRE(sonare_project_remove_warp_map(project, 77) == SONARE_OK);
  const std::string removed = serialize(project);
  REQUIRE(removed.find("\"name\":\"manual warp\"") == std::string::npos);
  REQUIRE(removed.find("\"warpRefId\":0") != std::string::npos);
  SonareProjectBounceOptions options;
  sonare_project_bounce_options_init(&options);
  options.total_frames = 480;
  options.block_size = 64;
  options.num_channels = 2;
  float* bounced = nullptr;
  size_t bounced_len = 0;
  int bounce_channels = 0;
  REQUIRE(sonare_test::bounce_interleaved(project, &options, &bounced, &bounced_len,
                                          &bounce_channels) == SONARE_OK);
  REQUIRE(bounced_len == 960);
  sonare_free_floats(bounced);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == mapped);
  REQUIRE(sonare_project_set_clip_warp_mode(project, fx.clip,
                                            SONARE_PROJECT_WARP_MODE_TEMPO_SYNC) == SONARE_OK);
  REQUIRE(serialize(project).find("\"warpMode\":\"tempoSync\"") != std::string::npos);
  CHECK(
      sonare_project_set_clip_warp_mode(project, fx.clip, static_cast<SonareProjectWarpMode>(99)) ==
      SONARE_ERROR_INVALID_PARAMETER);

  SonareProjectWarpAnchor non_monotonic[] = {{0.0, 0.0}, {10.0, 10.0}, {5.0, 12.0}};
  SonareProjectWarpMapDesc bad = map;
  bad.id = 78;
  bad.anchors = non_monotonic;
  bad.anchor_count = 3;
  REQUIRE(sonare_project_set_warp_map(project, &bad) == SONARE_ERROR_INVALID_PARAMETER);
  bad.anchors = anchors;
  bad.anchor_count = 1;
  REQUIRE(sonare_project_set_warp_map(project, &bad) == SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_remove_warp_map(project, 999999) == SONARE_ERROR_INVALID_PARAMETER);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI staging-vector setters keep exceptions inside the ABI", "[project][c-abi-edit]") {
  // reserve()/push_back() run on a caller-supplied count, so they must sit
  // inside SONARE_C_TRY. Driving a real allocation failure is not the bar here
  // (a lazily-reserved 5960 GiB still succeeds on this platform); what is
  // assertable is that an above-bound count never allocates and that a rejected
  // element in the middle of a genuinely large list returns a code.
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);

  const SonareProjectTempoSegment one_tempo[] = {{0.0, 120.0, 0.0}};
  REQUIRE(
      sonare_project_set_tempo_segments(project, one_tempo, std::numeric_limits<size_t>::max()) ==
      SONARE_ERROR_INVALID_PARAMETER);
  const SonareProjectTimeSignatureSegment one_sig[] = {{0.0, 4, 4}};
  REQUIRE(
      sonare_project_set_time_signatures(project, one_sig, std::numeric_limits<size_t>::max()) ==
      SONARE_ERROR_INVALID_PARAMETER);

  // Both setters demand strictly increasing start_ppq, so build monotonic lists.
  const size_t large_count = 100000;
  std::vector<SonareProjectTempoSegment> tempo(large_count);
  for (size_t i = 0; i < large_count; ++i) {
    tempo[i] = {static_cast<double>(i), 120.0, 0.0};
  }
  REQUIRE(sonare_project_set_tempo_segments(project, tempo.data(), tempo.size()) == SONARE_OK);
  tempo[large_count / 2].bpm = -1.0;
  REQUIRE(sonare_project_set_tempo_segments(project, tempo.data(), tempo.size()) ==
          SONARE_ERROR_INVALID_PARAMETER);

  std::vector<SonareProjectTimeSignatureSegment> sig(large_count);
  for (size_t i = 0; i < large_count; ++i) {
    sig[i] = {static_cast<double>(i), 4, 4};
  }
  REQUIRE(sonare_project_set_time_signatures(project, sig.data(), sig.size()) == SONARE_OK);
  sig[large_count / 2].numerator = 0;
  REQUIRE(sonare_project_set_time_signatures(project, sig.data(), sig.size()) ==
          SONARE_ERROR_INVALID_PARAMETER);

  // Warp anchors must be strictly increasing on both axes.
  std::vector<SonareProjectWarpAnchor> anchors(large_count);
  for (size_t i = 0; i < large_count; ++i) {
    anchors[i] = {static_cast<double>(i), static_cast<double>(i)};
  }
  SonareProjectWarpMapDesc map{};
  map.id = 4242;
  map.name = "large warp";
  map.anchors = anchors.data();
  map.anchor_count = anchors.size();
  REQUIRE(sonare_project_set_warp_map(project, &map) == SONARE_OK);
  map.anchor_count = std::numeric_limits<size_t>::max();
  REQUIRE(sonare_project_set_warp_map(project, &map) == SONARE_ERROR_INVALID_PARAMETER);
  map.anchor_count = anchors.size();
  anchors[large_count / 2].warp_sample = -1.0;
  REQUIRE(sonare_project_set_warp_map(project, &map) == SONARE_ERROR_INVALID_PARAMETER);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI automation lane refuses out-of-domain pan and width breakpoints",
          "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  AudioFixture fx = add_audio_track_clip(project, 0.0, 8.0);
  const std::string before = serialize(project);

  SonareAutomationPoint point{};
  point.ppq = 0.0;
  point.curve_to_next = SONARE_CURVE_LINEAR;
  SonareAutomationLaneDesc desc{};
  sonare_automation_lane_desc_init(&desc);
  desc.target_kind = SONARE_AUTOMATION_TARGET_TRACK_PAN;
  desc.points = &point;
  desc.point_count = 1;
  uint32_t out_id = 0;

  point.value = 1.5f;
  REQUIRE(sonare_project_add_automation_lane(project, fx.track, &desc, &out_id) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_last_refusal_subject_count() == 1);
  CHECK(std::string(sonare_last_refusal_subject(0)).find("points") != std::string::npos);
  REQUIRE(serialize(project) == before);

  point.value = 1.0f;
  REQUIRE(sonare_project_add_automation_lane(project, fx.track, &desc, &out_id) == SONARE_OK);
  REQUIRE(out_id == 1);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI automation lane add / edit / remove with undo", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  AudioFixture fx = add_audio_track_clip(project, 0.0, 8.0);
  const std::string empty = serialize(project);

  SonareAutomationPoint points[3];
  points[0].ppq = 0.0;
  points[0].value = 0.0f;
  points[0].curve_to_next = SONARE_CURVE_LINEAR;
  points[1].ppq = 4.0;
  points[1].value = 1.0f;
  points[1].curve_to_next = SONARE_CURVE_SCURVE;
  points[2].ppq = 8.0;
  points[2].value = 0.5f;
  points[2].curve_to_next = SONARE_CURVE_HOLD;

  SonareAutomationLaneDesc desc{};
  sonare_automation_lane_desc_init(&desc);
  desc.target_param_id = 42;
  desc.points = points;
  desc.point_count = 3;

  uint32_t lane_id = 999;
  REQUIRE(sonare_project_add_automation_lane(project, fx.track, &desc, &lane_id) == SONARE_OK);
  REQUIRE(lane_id == 1);
  const std::string with_lane = serialize(project);
  REQUIRE(with_lane != empty);

  // Opaque target id zero is invalid, and descriptor rejection is atomic.
  SonareAutomationLaneDesc zero_target = desc;
  sonare_automation_lane_desc_init(&zero_target);
  zero_target.points = points;
  zero_target.point_count = 3;
  zero_target.target_param_id = 0;
  uint32_t zero_target_out = 999;
  REQUIRE(sonare_project_add_automation_lane(project, fx.track, &zero_target, &zero_target_out) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(zero_target_out == 0);
  REQUIRE(serialize(project) == with_lane);

  // Edit the lane in place without changing its stable target id.
  SonareAutomationPoint edited[2];
  edited[0].ppq = 0.0;
  edited[0].value = 0.25f;
  edited[0].curve_to_next = SONARE_CURVE_EXPONENTIAL;
  edited[1].ppq = 8.0;
  edited[1].value = 0.75f;
  edited[1].curve_to_next = SONARE_CURVE_LINEAR;
  SonareAutomationLaneDesc edit_desc{};
  sonare_automation_lane_desc_init(&edit_desc);
  edit_desc.target_param_id = 42;
  edit_desc.points = edited;
  edit_desc.point_count = 2;
  SonareAutomationLaneDesc zero_target_edit = edit_desc;
  zero_target_edit.target_param_id = 0;
  REQUIRE(sonare_project_edit_automation_lane(project, fx.track, lane_id, &zero_target_edit) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(serialize(project) == with_lane);
  REQUIRE(sonare_project_edit_automation_lane(project, fx.track, lane_id, &edit_desc) == SONARE_OK);
  REQUIRE(serialize(project) != with_lane);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == with_lane);

  // Remove the lane; undo restores it.
  REQUIRE(sonare_project_remove_automation_lane(project, fx.track, lane_id) == SONARE_OK);
  REQUIRE(serialize(project) == empty);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == with_lane);

  // Target ids remain valid after a preceding lane is removed; array position
  // must not redirect this edit to a different parameter.
  SonareAutomationLaneDesc second_lane{};
  sonare_automation_lane_desc_init(&second_lane);
  second_lane.target_param_id = 7;
  uint32_t second_target = 0;
  REQUIRE(sonare_project_add_automation_lane(project, fx.track, &second_lane, &second_target) ==
          SONARE_OK);
  REQUIRE(second_target == 2);
  REQUIRE(sonare_project_remove_automation_lane(project, fx.track, lane_id) == SONARE_OK);
  SonareAutomationPoint second_points[1] = {{0.0, 0.75f, SONARE_CURVE_HOLD}};
  SonareAutomationLaneDesc second_edit{};
  sonare_automation_lane_desc_init(&second_edit);
  second_edit.target_param_id = 7;
  second_edit.points = second_points;
  second_edit.point_count = 1;
  REQUIRE(sonare_project_edit_automation_lane(project, fx.track, second_target, &second_edit) ==
          SONARE_OK);

  // A lane with zero breakpoints is valid (empty desc.points / count 0).
  SonareAutomationLaneDesc empty_lane{};
  sonare_automation_lane_desc_init(&empty_lane);
  empty_lane.target_param_id = 1;
  uint32_t empty_target = 999;
  REQUIRE(sonare_project_add_automation_lane(project, fx.track, &empty_lane, &empty_target) ==
          SONARE_OK);
  REQUIRE(empty_target == 3);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);

  // Invalid: bad track, missing target id, null desc, bad point fields.
  REQUIRE(sonare_project_add_automation_lane(project, 999999, &desc, nullptr) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_add_automation_lane(project, fx.track, nullptr, nullptr) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_edit_automation_lane(project, fx.track, 99, &desc) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_remove_automation_lane(project, fx.track, 99) ==
          SONARE_ERROR_INVALID_PARAMETER);

  SonareAutomationPoint bad[1];
  bad[0].ppq = -1.0;
  bad[0].value = 0.0f;
  bad[0].curve_to_next = SONARE_CURVE_LINEAR;
  SonareAutomationLaneDesc bad_desc{};
  sonare_automation_lane_desc_init(&bad_desc);
  bad_desc.target_param_id = 123;
  bad_desc.points = bad;
  bad_desc.point_count = 1;
  REQUIRE(sonare_project_add_automation_lane(project, fx.track, &bad_desc, nullptr) ==
          SONARE_ERROR_INVALID_PARAMETER);
  bad[0].ppq = 0.0;
  bad[0].curve_to_next = 99;
  REQUIRE(sonare_project_add_automation_lane(project, fx.track, &bad_desc, nullptr) ==
          SONARE_ERROR_INVALID_PARAMETER);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI typed automation lane add/edit applies the descriptor kind",
          "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  AudioFixture fx = add_audio_track_clip(project, 0.0, 8.0);

  SonareAutomationPoint points[1] = {{0.0, -3.0f, SONARE_CURVE_LINEAR}};
  SonareAutomationLaneDesc fader{};
  sonare_automation_lane_desc_init(&fader);
  fader.target_kind = SONARE_AUTOMATION_TARGET_TRACK_FADER_DB;
  fader.points = points;
  fader.point_count = 1;
  uint32_t fader_lane_id = 0;
  REQUIRE(sonare_project_add_automation_lane(project, fx.track, &fader, &fader_lane_id) ==
          SONARE_OK);
  REQUIRE(fader_lane_id == 1);
  const std::string with_fader = serialize(project);
  REQUIRE(with_fader.find("\"version\":7") != std::string::npos);
  REQUIRE(with_fader.find("\"targetKind\":\"trackFaderDb\"") != std::string::npos);

  // An edit that restates the kind keeps the lane typed.
  SonareAutomationPoint edited[1] = {{0.0, -6.0f, SONARE_CURVE_HOLD}};
  SonareAutomationLaneDesc kept_kind_edit{};
  sonare_automation_lane_desc_init(&kept_kind_edit);
  kept_kind_edit.target_kind = SONARE_AUTOMATION_TARGET_TRACK_FADER_DB;
  kept_kind_edit.points = edited;
  kept_kind_edit.point_count = 1;
  REQUIRE(sonare_project_edit_automation_lane(project, fx.track, fader_lane_id, &kept_kind_edit) ==
          SONARE_OK);
  const std::string after_edit = serialize(project);
  REQUIRE(after_edit.find("\"targetKind\":\"trackFaderDb\"") != std::string::npos);

  // UNCHANGED keeps the lane's kind on an edit, and names no kind a new lane could take.
  SonareAutomationPoint unchanged_points[1] = {{0.0, -9.0f, SONARE_CURVE_LINEAR}};
  SonareAutomationLaneDesc unchanged_edit = kept_kind_edit;
  unchanged_edit.target_kind = SONARE_AUTOMATION_TARGET_UNCHANGED;
  unchanged_edit.points = unchanged_points;
  REQUIRE(sonare_project_edit_automation_lane(project, fx.track, fader_lane_id, &unchanged_edit) ==
          SONARE_OK);
  const std::string after_unchanged = serialize(project);
  REQUIRE(after_unchanged != after_edit);
  REQUIRE(after_unchanged.find("\"targetKind\":\"trackFaderDb\"") != std::string::npos);
  SonareAutomationLaneDesc unchanged_add = unchanged_edit;
  REQUIRE(sonare_project_add_automation_lane(project, fx.track, &unchanged_add, nullptr) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(serialize(project) == after_unchanged);

  // Opaque lanes continue to coexist with typed mixer lanes.
  SonareAutomationLaneDesc opaque{};
  sonare_automation_lane_desc_init(&opaque);
  opaque.target_param_id = 200;
  opaque.points = edited;
  opaque.point_count = 1;
  REQUIRE(sonare_project_add_automation_lane(project, fx.track, &opaque, nullptr) == SONARE_OK);

  // Pan breakpoints are refused outside [-1, 1], so the pan lanes carry a value of their own.
  SonareAutomationPoint pan_points[1] = {{0.0, 0.25f, SONARE_CURVE_LINEAR}};
  SonareAutomationLaneDesc pan = fader;
  sonare_automation_lane_desc_init(&pan);
  pan.target_kind = SONARE_AUTOMATION_TARGET_TRACK_PAN;
  pan.points = pan_points;
  REQUIRE(sonare_project_add_automation_lane(project, fx.track, &pan, nullptr) == SONARE_OK);
  const std::string with_fader_and_pan = serialize(project);

  // A second lane of the same typed kind is a command conflict and must not
  // partially mutate the project or history.
  SonareAutomationLaneDesc duplicate_fader = fader;
  sonare_automation_lane_desc_init(&duplicate_fader);
  duplicate_fader.target_kind = SONARE_AUTOMATION_TARGET_TRACK_FADER_DB;
  REQUIRE(sonare_project_add_automation_lane(project, fx.track, &duplicate_fader, nullptr) ==
          SONARE_ERROR_INVALID_STATE);
  REQUIRE(serialize(project) == with_fader_and_pan);

  SonareAutomationLaneDesc unknown = fader;
  sonare_automation_lane_desc_init(&unknown);
  unknown.target_kind = SONARE_AUTOMATION_TARGET_TRACK_FADER_DB;
  unknown.target_kind = static_cast<SonareAutomationTargetKind>(3);
  REQUIRE(sonare_project_add_automation_lane(project, fx.track, &unknown, nullptr) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(serialize(project) == with_fader_and_pan);

  // Editing the fader into the already occupied pan slot is also atomic.
  SonareAutomationLaneDesc conflicting_edit = fader;
  sonare_automation_lane_desc_init(&conflicting_edit);
  conflicting_edit.target_kind = SONARE_AUTOMATION_TARGET_TRACK_PAN;
  conflicting_edit.points = pan_points;
  REQUIRE(sonare_project_edit_automation_lane(project, fx.track, fader_lane_id,
                                              &conflicting_edit) == SONARE_ERROR_INVALID_STATE);
  REQUIRE(serialize(project) == with_fader_and_pan);

  // Typed target identity is track-local while stable lane IDs are project-wide.
  SonareProjectTrackDesc track_desc{};
  track_desc.kind = SONARE_TRACK_AUDIO;
  uint32_t second_track = 0;
  REQUIRE(sonare_project_add_track(project, &track_desc, &second_track) == SONARE_OK);
  uint32_t second_fader_lane_id = 0;
  REQUIRE(sonare_project_add_automation_lane(project, second_track, &fader,
                                             &second_fader_lane_id) == SONARE_OK);
  REQUIRE(second_fader_lane_id == 4);

  REQUIRE(sonare_project_undo(project) == SONARE_OK);  // undo second-track lane
  REQUIRE(sonare_project_undo(project) == SONARE_OK);  // undo second track
  REQUIRE(sonare_project_undo(project) == SONARE_OK);  // undo pan lane
  REQUIRE(sonare_project_undo(project) == SONARE_OK);  // undo opaque lane
  REQUIRE(sonare_project_undo(project) == SONARE_OK);  // undo UNCHANGED edit
  REQUIRE(sonare_project_undo(project) == SONARE_OK);  // undo edit
  REQUIRE(sonare_project_undo(project) == SONARE_OK);  // undo fader add
  REQUIRE(serialize(project).find("\"automationLanes\":[]") != std::string::npos);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI move_clip rejects a cross-kind move without mutating state",
          "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);

  // Audio track + audio clip.
  AudioFixture fx = add_audio_track_clip(project, 0.0, 2.0);

  // A MIDI track (kind mismatch target for the audio clip).
  uint32_t midi_track = 0;
  uint32_t midi_clip = 0;
  REQUIRE(sonare_project_add_midi_clip(project, 0.0, 4.0, &midi_track, &midi_clip) == SONARE_OK);
  REQUIRE(midi_track != 0);

  const std::string before = serialize(project);

  // Moving the audio clip onto the MIDI track must fail cleanly and leave the
  // project unchanged (so it still compiles).
  REQUIRE(sonare_project_move_clip(project, fx.clip, 0.0, midi_track) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(serialize(project) == before);

  // Likewise the MIDI clip cannot move onto the audio track.
  REQUIRE(sonare_project_move_clip(project, midi_clip, 0.0, fx.track) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(serialize(project) == before);

  // A same-track move (new_track_id == 0) still works and round-trips.
  REQUIRE(sonare_project_move_clip(project, fx.clip, 1.0, 0) == SONARE_OK);
  REQUIRE(serialize(project) != before);
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(serialize(project) == before);

  // The project still compiles after the rejected cross-kind moves.
  SonareProjectCompileResult result{};
  REQUIRE(sonare_project_compile(project, &result, nullptr) == SONARE_OK);
  REQUIRE(result.has_timeline == 1);
  sonare_free_project_compile_result(&result);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI clip edits refuse a track and source kind mismatch, except add_clip",
          "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  AudioFixture fx = add_audio_track_clip(project, 0.0, 2.0);
  uint32_t midi_track = 0;
  uint32_t midi_clip = 0;
  REQUIRE(sonare_project_add_midi_clip(project, 0.0, 4.0, &midi_track, &midi_clip) == SONARE_OK);
  const std::string before = serialize(project);
  const size_t depth = project->history.undo_depth();

  // set_clip_source: an audio clip cannot take the MIDI clip's source and vice versa.
  const uint32_t midi_source = project->history.project().find_clip(midi_clip)->source_id;
  const uint32_t audio_source = project->history.project().find_clip(fx.clip)->source_id;
  REQUIRE(sonare_project_set_clip_source(project, fx.clip, midi_source) ==
          SONARE_ERROR_INVALID_PARAMETER);
  REQUIRE(sonare_project_set_clip_source(project, midi_clip, audio_source) ==
          SONARE_ERROR_INVALID_PARAMETER);

  // loop recording onto a MIDI track.
  const std::vector<float> audio(64, 0.1f);
  SonareProjectLoopRecordingDesc loop{};
  loop.track_id = midi_track;
  loop.start_ppq = 0.0;
  loop.loop_length_ppq = 1.0;
  loop.audio_interleaved = audio.data();
  loop.audio_frames = static_cast<int64_t>(audio.size());
  loop.audio_channels = 1;
  loop.audio_sample_rate = 48000;
  uint32_t loop_clip = 0;
  size_t take_count = 0;
  REQUIRE(sonare_project_add_loop_recording_takes(project, &loop, &loop_clip, &take_count) ==
          SONARE_ERROR_INVALID_PARAMETER);

  REQUIRE(serialize(project) == before);
  REQUIRE(project->history.undo_depth() == depth);

  // add_clip stores a MIDI clip on an audio track and an audio clip on a MIDI track; the stored
  // clip can then be moved or removed.
  SonareProjectClipDesc desc{};
  desc.start_ppq = 100.0;
  desc.length_ppq = 1.0;
  desc.gain = 1.0f;
  uint32_t midi_on_audio = 0;
  desc.track_id = fx.track;
  desc.is_midi = 1;
  REQUIRE(sonare_project_add_clip(project, &desc, &midi_on_audio) == SONARE_OK);
  CHECK(project->history.project().find_clip(midi_on_audio)->track_id == fx.track);
  uint32_t audio_on_midi = 0;
  desc.track_id = midi_track;
  desc.is_midi = 0;
  REQUIRE(sonare_project_add_clip(project, &desc, &audio_on_midi) == SONARE_OK);
  CHECK(project->history.project().find_clip(audio_on_midi)->track_id == midi_track);
  REQUIRE(sonare_project_move_clip(project, audio_on_midi, 200.0, 0) == SONARE_OK);
  REQUIRE(sonare_project_remove_clip(project, midi_on_audio) == SONARE_OK);
  sonare_project_destroy(project);
}

TEST_CASE("C-ABI shared audio-content state counts once in the history byte budget",
          "[project][c-abi-edit][history_bytes]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  SonareProjectTrackDesc track_desc{};
  track_desc.kind = SONARE_TRACK_AUDIO;
  uint32_t track_id = 0;
  REQUIRE(sonare_project_add_track(project, &track_desc, &track_id) == SONARE_OK);
  const size_t base = project->history.retained_history_bytes();

  const std::vector<float> samples(200000, 0.25f);
  const size_t pcm_bytes = samples.size() * sizeof(float);
  SonareProjectClipDesc clip_desc{};
  clip_desc.track_id = track_id;
  clip_desc.length_ppq = 1.0;
  clip_desc.gain = 1.0f;
  clip_desc.audio_interleaved = samples.data();
  clip_desc.audio_frames = static_cast<int64_t>(samples.size());
  clip_desc.audio_channels = 1;
  clip_desc.audio_sample_rate = 48000;
  uint32_t clip_id = 0;
  REQUIRE(sonare_project_add_clip(project, &clip_desc, &clip_id) == SONARE_OK);
  // The decoded PCM is held once by the store; the history entry holds the inverse's view of it.
  REQUIRE(project->history.retained_history_bytes() - base < pcm_bytes + pcm_bytes / 2);

  // After undo the PCM is detached into the shared state, which the pair must count once.
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  const size_t retained = project->history.retained_history_bytes();
  REQUIRE(retained >= pcm_bytes);
  REQUIRE(retained - base < pcm_bytes + pcm_bytes / 2);
  sonare_project_destroy(project);
}

TEST_CASE("C-ABI MIDI import refuses exhausted project ids as an invalid state",
          "[project][c-abi-edit]") {
  SonareProject* source = nullptr;
  REQUIRE(sonare_project_create(&source) == SONARE_OK);
  uint32_t track = 0;
  uint32_t clip = 0;
  REQUIRE(sonare_project_add_midi_clip(source, 0.0, 4.0, &track, &clip) == SONARE_OK);
  SonareMidiEventPod events[2] = {};
  REQUIRE(sonare_midi_note_on(0.0, 0, 0, 60, 100, &events[0]) == SONARE_OK);
  REQUIRE(sonare_midi_note_off(1.0, 0, 0, 60, 0, &events[1]) == SONARE_OK);
  REQUIRE(sonare_project_set_midi_events(source, clip, events, 2) == SONARE_OK);
  uint8_t* bytes = nullptr;
  size_t len = 0;
  REQUIRE(sonare_project_export_smf(source, &bytes, &len) == SONARE_OK);
  sonare_project_destroy(source);

  for (const uint32_t exhausted :
       {std::numeric_limits<uint32_t>::max(), std::numeric_limits<uint32_t>::max() - 1}) {
    SonareProject* project = nullptr;
    REQUIRE(sonare_project_create(&project) == SONARE_OK);
    project->history.project().ensure_next_track_id(exhausted);
    const std::string before = serialize(project);
    uint32_t first = 0;
    const SonareError err = sonare_project_import_smf(project, bytes, len, &first);
    if (exhausted == std::numeric_limits<uint32_t>::max()) {
      REQUIRE(err == SONARE_ERROR_INVALID_STATE);
      REQUIRE(serialize(project) == before);
    } else {
      // One id is left, so the first track imports; it must never wrap to 0.
      REQUIRE(err != SONARE_ERROR_INVALID_FORMAT);
    }
    sonare_project_destroy(project);
  }
  sonare_free_bytes(bytes);
}

TEST_CASE("C-ABI project load warns about a synth patch the engine would refuse at bounce",
          "[project][c-abi-edit]") {
  const auto load = [](const char* synth_fields) {
    const std::string doc =
        std::string(R"({"version":7,"instruments":[{"destinationId":3,"kind":"synth","synth":)") +
        synth_fields + "}]}";
    SonareProject* project = nullptr;
    char* diag = nullptr;
    const SonareError err = sonare_project_deserialize(doc.data(), doc.size(), &project, &diag);
    const std::string message = diag != nullptr ? diag : "";
    sonare_free_string(diag);
    if (project != nullptr) sonare_project_destroy(project);
    return std::make_pair(err, message);
  };
  const auto unknown_preset = load(
      R"({"preset":"nope","fields":{},"engineParams":{},"modRoutings":[],"useGmPrograms":false})");
  CHECK(unknown_preset.first == SONARE_OK);
  CHECK(unknown_preset.second.find("invalid_synth_patch: instruments[0].synth") !=
        std::string::npos);
  const auto bad_engine_param = load(
      R"({"preset":"","fields":{},"engineParams":{"no.such.param":1},"modRoutings":[],"useGmPrograms":false})");
  CHECK(bad_engine_param.first == SONARE_OK);
  INFO(bad_engine_param.second);
  CHECK(bad_engine_param.second.rfind("invalid_synth_patch: ", 0) == 0);
  CHECK(bad_engine_param.second.find("instruments[0].synth.engine_params.no.such.param") !=
        std::string::npos);
}

TEST_CASE("C-ABI set_source_audio preserves PCM ownership through undo and redo",
          "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);

  SonareProjectTrackDesc track_desc{};
  track_desc.kind = SONARE_TRACK_AUDIO;
  uint32_t track_id = 0;
  REQUIRE(sonare_project_add_track(project, &track_desc, &track_id) == SONARE_OK);

  const std::vector<float> original = {0.25f, -0.5f, 0.75f};
  SonareProjectClipDesc clip_desc{};
  clip_desc.track_id = track_id;
  clip_desc.length_ppq = 1.0;
  clip_desc.gain = 1.0f;
  clip_desc.audio_interleaved = original.data();
  clip_desc.audio_frames = static_cast<int64_t>(original.size());
  clip_desc.audio_channels = 1;
  clip_desc.audio_sample_rate = 48000;
  uint32_t clip_id = 0;
  REQUIRE(sonare_project_add_clip(project, &clip_desc, &clip_id) == SONARE_OK);
  const arr::SourceId existing_source = project->audio.sources.begin()->first;
  const float* original_pcm = project->audio.sources.at(existing_source).channels.front().data();

  const std::vector<float> replacement = {-1.0f, 0.5f, 1.0f};
  REQUIRE(sonare_project_set_source_audio(project, existing_source, replacement.data(),
                                          static_cast<int64_t>(replacement.size()), 1,
                                          48000) == SONARE_OK);
  REQUIRE(project->audio.sources.at(existing_source).channels.front() == replacement);
  REQUIRE(project->audio.sources.at(existing_source).channels.front().data() != original_pcm);

  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(project->audio.sources.at(existing_source).channels.front() == original);
  REQUIRE(project->audio.sources.at(existing_source).channels.front().data() == original_pcm);
  REQUIRE(sonare_project_redo(project) == SONARE_OK);
  REQUIRE(project->audio.sources.at(existing_source).channels.front() == replacement);

  // A source may exist in Project before decoded PCM is supplied.  This path
  // transfers a complete map node on set/restore rather than allocating a new
  // PCM owner during rollback.
  SonareProjectClipDesc unresolved_desc{};
  unresolved_desc.track_id = track_id;
  unresolved_desc.start_ppq = 2.0;
  unresolved_desc.length_ppq = 1.0;
  unresolved_desc.gain = 1.0f;
  uint32_t unresolved_clip_id = 0;
  REQUIRE(sonare_project_add_clip(project, &unresolved_desc, &unresolved_clip_id) == SONARE_OK);
  const auto* unresolved_clip = project->history.project().find_clip(unresolved_clip_id);
  REQUIRE(unresolved_clip != nullptr);
  const arr::SourceId unresolved_source = unresolved_clip->source_id;
  REQUIRE(project->audio.sources.find(unresolved_source) == project->audio.sources.end());

  const std::vector<float> unresolved_pcm = {0.125f, 0.25f};
  REQUIRE(sonare_project_set_source_audio(project, unresolved_source, unresolved_pcm.data(),
                                          static_cast<int64_t>(unresolved_pcm.size()), 1,
                                          48000) == SONARE_OK);
  const float* unresolved_data =
      project->audio.sources.at(unresolved_source).channels.front().data();
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(project->audio.sources.find(unresolved_source) == project->audio.sources.end());
  REQUIRE(sonare_project_redo(project) == SONARE_OK);
  REQUIRE(project->audio.sources.at(unresolved_source).channels.front() == unresolved_pcm);
  REQUIRE(project->audio.sources.at(unresolved_source).channels.front().data() == unresolved_data);

  sonare_project_destroy(project);
}

TEST_CASE("C-ABI set_source_audio moves the source channel and rate hints with the content",
          "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  SonareProjectTrackDesc track_desc{};
  track_desc.kind = SONARE_TRACK_AUDIO;
  uint32_t track_id = 0;
  REQUIRE(sonare_project_add_track(project, &track_desc, &track_id) == SONARE_OK);

  const std::vector<float> mono = {0.25f, -0.5f, 0.75f};
  SonareProjectClipDesc clip_desc{};
  clip_desc.track_id = track_id;
  clip_desc.length_ppq = 1.0;
  clip_desc.gain = 1.0f;
  clip_desc.audio_interleaved = mono.data();
  clip_desc.audio_frames = static_cast<int64_t>(mono.size());
  clip_desc.audio_channels = 1;
  clip_desc.audio_sample_rate = 48000;
  uint32_t clip_id = 0;
  REQUIRE(sonare_project_add_clip(project, &clip_desc, &clip_id) == SONARE_OK);
  const uint32_t source_id = project->history.project().find_clip(clip_id)->source_id;

  const auto source_info = [&]() {
    SonareProjectSource info{};
    REQUIRE(sonare_project_source_by_index(project, 0, &info) == SONARE_OK);
    REQUIRE(info.id == source_id);
    return info;
  };
  REQUIRE(source_info().num_channels == 1u);
  REQUIRE(source_info().sample_rate_hint == 48000.0);

  const std::vector<float> stereo = {0.1f, -0.1f, 0.2f, -0.2f};
  REQUIRE(sonare_project_set_source_audio(project, source_id, stereo.data(), 2, 2, 44100) ==
          SONARE_OK);
  REQUIRE(source_info().num_channels == 2u);
  REQUIRE(source_info().sample_rate_hint == 44100.0);
  REQUIRE(project->audio.sources.at(source_id).channels.size() == 2u);

  // One undo step restores the content and the hints together.
  REQUIRE(sonare_project_undo(project) == SONARE_OK);
  REQUIRE(source_info().num_channels == 1u);
  REQUIRE(source_info().sample_rate_hint == 48000.0);
  REQUIRE(project->audio.sources.at(source_id).channels.front() == mono);
  REQUIRE(sonare_project_redo(project) == SONARE_OK);
  REQUIRE(source_info().num_channels == 2u);
  REQUIRE(source_info().sample_rate_hint == 44100.0);

  sonare_project_destroy(project);
}

TEST_CASE("C ABI take alignment produces anchors the project warp map accepts", "[c_api][mir]") {
  // The composition this entry point exists for. The core alignment's own anchors
  // are monotonic but not strictly increasing, and sonare_project_set_warp_map
  // requires strict, so forwarding them unreduced is refused -- the control at the
  // foot of this case is that refusal, asserted against the same project.
  const int sr = 22050;
  const std::vector<float> reference = make_glide(sr, 261.63, 11.0, 0.5);
  const std::vector<float> take = make_glide(sr, 261.63, 11.0, 0.75);

  SonareProjectWarpAnchor* anchors = nullptr;
  size_t anchor_count = 0;
  SonareTakeAlignment alignment{};
  REQUIRE(sonare_align_take_to_reference(reference.data(), reference.size(), sr, take.data(),
                                         take.size(), sr, nullptr, &anchors, &anchor_count,
                                         &alignment) == SONARE_OK);
  REQUIRE(anchors != nullptr);
  REQUIRE(anchor_count >= 2);

  // The frame counts follow the arguments this entry point took, not the ones it
  // passes on: the take is the longer signal here, so a swap shows up.
  CAPTURE(alignment.reference_frames, alignment.take_frames, alignment.mean_residual_frames);
  REQUIRE(alignment.reference_frames > 0);
  REQUIRE(alignment.take_frames > alignment.reference_frames);

  for (size_t i = 1; i < anchor_count; ++i) {
    CAPTURE(i, anchors[i - 1].warp_sample, anchors[i].warp_sample);
    REQUIRE(anchors[i].warp_sample > anchors[i - 1].warp_sample);
    REQUIRE(anchors[i].source_sample > anchors[i - 1].source_sample);
  }
  // Orientation: warp_sample is on the reference timeline, source_sample in the
  // take. The two lengths differ by half again, so the axes cannot be confused.
  const double last_warp = anchors[anchor_count - 1].warp_sample;
  const double last_source = anchors[anchor_count - 1].source_sample;
  CAPTURE(last_warp, last_source, reference.size(), take.size());
  REQUIRE(last_source > last_warp);
  REQUIRE(last_warp < static_cast<double>(reference.size()));
  REQUIRE(last_source < static_cast<double>(take.size()));

  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  SonareProjectWarpMapDesc map{};
  map.id = 101;
  map.name = "aligned take";
  map.anchors = anchors;
  map.anchor_count = anchor_count;
  // The assertion the whole reduction is for.
  REQUIRE(sonare_project_set_warp_map(project, &map) == SONARE_OK);

  // Control: the same project refuses an anchor array that repeats a coordinate,
  // which is the shape the unreduced alignment has. Without this the acceptance
  // above would also pass if set_warp_map had stopped checking.
  SonareProjectWarpAnchor tied[] = {{0.0, 0.0}, {100.0, 50.0}, {100.0, 90.0}};
  SonareProjectWarpMapDesc tied_map{};
  tied_map.id = 102;
  tied_map.name = "unreduced";
  tied_map.anchors = tied;
  tied_map.anchor_count = 3;
  REQUIRE(sonare_project_set_warp_map(project, &tied_map) == SONARE_ERROR_INVALID_PARAMETER);

  sonare_project_destroy(project);
  sonare_free_project_warp_anchors(anchors);
}

TEST_CASE("C ABI take alignment reads its configuration and refuses unusable input",
          "[c_api][mir]") {
  const int sr = 22050;
  const std::vector<float> reference = make_glide(sr, 261.63, 11.0, 0.5);
  const std::vector<float> take = make_glide(sr, 261.63, 11.0, 0.75);

  const auto align = [&](const SonareTakeAlignConfig* config, size_t* count) {
    SonareProjectWarpAnchor* anchors = nullptr;
    const SonareError code =
        sonare_align_take_to_reference(reference.data(), reference.size(), sr, take.data(),
                                       take.size(), sr, config, &anchors, count, nullptr);
    sonare_free_project_warp_anchors(anchors);
    return code;
  };

  SECTION("an initialised config asks for the library values, as NULL does") {
    size_t from_null = 0;
    size_t from_init = 0;
    SonareTakeAlignConfig initialised;
    sonare_take_align_config_init(&initialised);
    REQUIRE(initialised.struct_size == sizeof(SonareTakeAlignConfig));
    REQUIRE(initialised.hop_length ==
            static_cast<size_t>(sonare::mir::ChromaDtwConfig{}.hop_length));
    REQUIRE(initialised.bins_per_octave == sonare::mir::ChromaDtwConfig{}.bins_per_octave);
    REQUIRE(align(nullptr, &from_null) == SONARE_OK);
    REQUIRE(align(&initialised, &from_init) == SONARE_OK);
    REQUIRE(from_null == from_init);
    REQUIRE(from_null >= 2);
  }

  SECTION("a config that was not initialised is refused by name, and so is a zero field") {
    size_t count = 0;
    const SonareTakeAlignConfig zeroed{};
    REQUIRE(align(&zeroed, &count) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(std::string(sonare_last_error_message()).find("config.struct_size") !=
            std::string::npos);
    SonareTakeAlignConfig zero_hop;
    sonare_take_align_config_init(&zero_hop);
    zero_hop.hop_length = 0;
    REQUIRE(align(&zero_hop, &count) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(std::string(sonare_last_error_message()).find("config.hop_length") !=
            std::string::npos);
    zero_hop.hop_length = static_cast<size_t>(sonare::kMaxCqtHopLength) + 1;
    REQUIRE(align(&zero_hop, &count) == SONARE_ERROR_INVALID_PARAMETER);
    zero_hop.hop_length = SIZE_MAX;
    REQUIRE(align(&zero_hop, &count) == SONARE_ERROR_INVALID_PARAMETER);
    SonareTakeAlignConfig zero_bins;
    sonare_take_align_config_init(&zero_bins);
    zero_bins.bins_per_octave = 0;
    REQUIRE(align(&zero_bins, &count) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(std::string(sonare_last_error_message()).find("config.bins_per_octave") !=
            std::string::npos);
  }

  SECTION("the hop reaches the alignment, so a finer one yields more anchors") {
    // A domain check would only prove the value was read off the struct. Two runs
    // differing in one field, required to answer differently, is what shows it
    // reached the measurement: a hop dropped on the floor gives the same count.
    SonareTakeAlignConfig coarse;
    sonare_take_align_config_init(&coarse);
    coarse.hop_length = 1024;
    SonareTakeAlignConfig fine;
    sonare_take_align_config_init(&fine);
    fine.hop_length = 256;
    size_t coarse_count = 0;
    size_t fine_count = 0;
    REQUIRE(align(&coarse, &coarse_count) == SONARE_OK);
    REQUIRE(align(&fine, &fine_count) == SONARE_OK);
    CAPTURE(coarse_count, fine_count);
    REQUIRE(fine_count > coarse_count);
  }

  SECTION("the chroma resolution has to divide the twelve pitch classes") {
    // A second, cheaper proof that the field reaches the measurement: the reader
    // only checks the sign, so a span the chroma fold cannot use is refused only
    // if the value travelled all the way into the core's grid.
    size_t count = 0;
    SonareTakeAlignConfig folds;
    sonare_take_align_config_init(&folds);
    folds.bins_per_octave = 36;
    REQUIRE(align(&folds, &count) == SONARE_OK);
    SonareTakeAlignConfig does_not_fold;
    sonare_take_align_config_init(&does_not_fold);
    does_not_fold.bins_per_octave = 18;
    REQUIRE(align(&does_not_fold, &count) == SONARE_ERROR_INVALID_PARAMETER);
    SonareTakeAlignConfig negative;
    sonare_take_align_config_init(&negative);
    negative.bins_per_octave = -12;
    REQUIRE(align(&negative, &count) == SONARE_ERROR_INVALID_PARAMETER);
  }

  SECTION("unusable input is an invalid parameter rather than an empty answer") {
    size_t count = 0;
    SonareProjectWarpAnchor* anchors = nullptr;
    REQUIRE(sonare_align_take_to_reference(nullptr, 0, sr, take.data(), take.size(), sr, nullptr,
                                           &anchors, &count,
                                           nullptr) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_align_take_to_reference(reference.data(), reference.size(), sr, nullptr, 0, sr,
                                           nullptr, &anchors, &count,
                                           nullptr) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_align_take_to_reference(reference.data(), reference.size(), 0, take.data(),
                                           take.size(), 0, nullptr, &anchors, &count,
                                           nullptr) == SONARE_ERROR_INVALID_PARAMETER);
    // Out-params are cleared on every refusal, so a caller reading them after a
    // failure sees nothing rather than a stale pointer.
    REQUIRE(anchors == nullptr);
    REQUIRE(count == 0);
    SonareTakeAlignment alignment{};
    alignment.reference_frames = 7;
    REQUIRE(sonare_align_take_to_reference(reference.data(), reference.size(), -1, take.data(),
                                           take.size(), -1, nullptr, &anchors, &count,
                                           &alignment) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(alignment.reference_frames == 0);
  }
}

TEST_CASE("C ABI two-rate take alignment measures the take on the reference's grid",
          "[c_api][mir]") {
  // 32000 / 22050 is about 6.44 semitones, not an octave, so a take read at the
  // wrong rate cannot be folded back onto the right pitch classes by the chroma.
  const int reference_rate = 22050;
  const int take_rate = 32000;
  const std::vector<float> reference = make_glide(reference_rate, 261.63, 11.0, 2.0);
  std::vector<float> take(static_cast<size_t>(take_rate / 2), 0.0f);
  const std::vector<float> glide = make_glide(take_rate, 261.63, 11.0, 2.0);
  take.insert(take.end(), glide.begin(), glide.end());

  const double hop = static_cast<double>(sonare::mir::ChromaDtwConfig{}.hop_length);
  const double offset = 0.5 * reference_rate;

  const auto align = [&](int declared_take_rate, std::vector<SonareProjectWarpAnchor>* anchors,
                         SonareTakeAlignment* alignment) {
    SonareProjectWarpAnchor* rows = nullptr;
    size_t count = 0;
    REQUIRE(sonare_align_take_to_reference(reference.data(), reference.size(), reference_rate,
                                           take.data(), take.size(), declared_take_rate, nullptr,
                                           &rows, &count, alignment) == SONARE_OK);
    anchors->assign(rows, rows + count);
    sonare_free_project_warp_anchors(rows);
  };
  // Anchors after the first that sit off the take's half-second lead by more
  // than one hop. The first is skipped: the silence collapses to one boundary
  // anchor at the reference start.
  const auto off_offset = [&](const std::vector<SonareProjectWarpAnchor>& anchors) {
    size_t off = 0;
    for (size_t i = 1; i < anchors.size(); ++i) {
      if (std::abs(anchors[i].source_sample - anchors[i].warp_sample - offset) > hop) ++off;
    }
    return off;
  };

  std::vector<SonareProjectWarpAnchor> anchors;
  SonareTakeAlignment alignment{};
  align(take_rate, &anchors, &alignment);
  REQUIRE(anchors.size() >= 3);

  // The frame count does not go through the alignment path, so it is the direct
  // proof that the take was put on the reference grid: read at its own rate it
  // would carry about 32000 / 22050 times as many frames.
  const double resampled_len =
      static_cast<double>(take.size()) * reference_rate / static_cast<double>(take_rate);
  const double expected_take_frames = std::ceil(resampled_len / hop);
  CAPTURE(alignment.take_frames, expected_take_frames, alignment.reference_frames);
  REQUIRE(std::abs(alignment.take_frames - expected_take_frames) <= 1.0);

  for (size_t i = 1; i < anchors.size(); ++i) {
    CAPTURE(i, anchors[i].warp_sample, anchors[i].source_sample);
    REQUIRE(std::abs(anchors[i].source_sample - anchors[i].warp_sample - offset) <= hop);
  }

  // Control: the same take declared at the reference rate is measured on a grid
  // 1.45 times too fine and loses the lead for most anchors.
  std::vector<SonareProjectWarpAnchor> wrong_anchors;
  SonareTakeAlignment wrong_alignment{};
  align(reference_rate, &wrong_anchors, &wrong_alignment);
  const size_t wrong_off = off_offset(wrong_anchors);
  const double wrong_fraction =
      static_cast<double>(wrong_off) / static_cast<double>(wrong_anchors.size() - 1);
  CAPTURE(wrong_alignment.take_frames, wrong_off, wrong_anchors.size(), wrong_fraction);
  REQUIRE(wrong_alignment.take_frames > alignment.take_frames + alignment.take_frames / 3);
  REQUIRE(wrong_fraction > 0.5);
  REQUIRE(off_offset(anchors) == 0);
}

TEST_CASE("C ABI two-rate take alignment refuses an oversized resampled take before copying",
          "[c_api][mir]") {
  // 384 kHz over 8 kHz multiplies the take by 48, so one sample past the cap's
  // 48th part is refused by the length check alone.
  const int take_rate = 8000;
  const int reference_rate = 384000;
  const size_t take_len = kMaxBufferSize / static_cast<size_t>(reference_rate / take_rate) + 1;
  const std::vector<float> take(take_len, 0.0f);
  const std::vector<float> reference(384, 0.0f);
  // A bins value refused before the first chromagram keeps the equal-rate control from
  // analysing the whole take; the two calls differ only in the rate.
  SonareTakeAlignConfig refused_by_core;
  sonare_take_align_config_init(&refused_by_core);
  refused_by_core.bins_per_octave = -12;

  const auto align = [&](int declared_take_rate, std::string* message) {
    SonareProjectWarpAnchor* anchors = nullptr;
    size_t count = 0;
    const SonareError code = sonare_align_take_to_reference(
        reference.data(), reference.size(), reference_rate, take.data(), take.size(),
        declared_take_rate, &refused_by_core, &anchors, &count, nullptr);
    const char* text = sonare_last_error_message();
    *message = text != nullptr ? text : "";
    REQUIRE(anchors == nullptr);
    REQUIRE(count == 0);
    return code;
  };

  std::string message;
  REQUIRE(align(take_rate, &message) == SONARE_ERROR_INVALID_PARAMETER);
  CAPTURE(message);
  REQUIRE(message.find("buffer size limit") != std::string::npos);

  // Control: at equal rates the length check does not apply, so the refusal that
  // comes back is the core's, about the config.
  std::string control_message;
  REQUIRE(align(reference_rate, &control_message) == SONARE_ERROR_INVALID_PARAMETER);
  CAPTURE(control_message);
  REQUIRE_FALSE(control_message.empty());
  REQUIRE(control_message.find("buffer size limit") == std::string::npos);
}

TEST_CASE("C ABI chord and key conversion matches the core mapping and refuses unknown ordinals",
          "[c_api][mir]") {
  // Oracle: the timeline builder, which owns the root and slash-bass rules on top
  // of map_chord_quality.
  sonare::transport::TempoMap map;
  map.prepare(22050.0);
  sonare::transport::TempoSegment segment;
  segment.bpm = 120.0;
  map.set_segments({segment});

  sonare::mir::HarmonicAnalysisInput input;
  for (int q = 0; q < SONARE_CHORD_QUALITY_COUNT; ++q) {
    for (const int bass_shift : {0, 5}) {
      sonare::Chord chord;
      chord.root = static_cast<sonare::PitchClass>(q % 12);
      chord.bass = static_cast<sonare::PitchClass>((q + bass_shift) % 12);
      chord.quality = static_cast<sonare::ChordQuality>(q);
      chord.start = static_cast<float>(input.chords.size());
      chord.end = chord.start + 1.0f;
      input.chords.push_back(chord);
    }
  }
  const sonare::arrangement::HarmonicTimeline timeline =
      sonare::mir::build_harmonic_timeline(input, map);
  REQUIRE(timeline.chords.size() == input.chords.size());

  const auto convert = [](int root, int quality, int bass, uint32_t* root_pc, uint32_t* out_quality,
                          std::vector<uint8_t>* extensions, uint32_t* slash) {
    uint8_t buffer[32] = {};
    size_t count = 99;
    const SonareError code = sonare_chord_symbol_from_analysis(
        static_cast<SonarePitchClass>(root), static_cast<SonareChordQuality>(quality),
        static_cast<SonarePitchClass>(bass), root_pc, out_quality, buffer, 32, &count, slash);
    extensions->assign(buffer, buffer + std::min<size_t>(count, 32));
    return code;
  };

  for (size_t i = 0; i < input.chords.size(); ++i) {
    const sonare::Chord& chord = input.chords[i];
    const sonare::arrangement::ChordSymbol& expected = timeline.chords[i];
    uint32_t root_pc = 99;
    uint32_t quality = 99;
    uint32_t slash = 99;
    std::vector<uint8_t> extensions;
    CAPTURE(i, static_cast<int>(chord.quality), static_cast<int>(chord.bass));
    REQUIRE(convert(static_cast<int>(chord.root), static_cast<int>(chord.quality),
                    static_cast<int>(chord.bass), &root_pc, &quality, &extensions,
                    &slash) == SONARE_OK);
    REQUIRE(root_pc == expected.root_pc);
    REQUIRE(quality == static_cast<uint32_t>(expected.quality));
    REQUIRE(extensions == expected.extensions);
    REQUIRE(slash == expected.slash_bass_pc);
    REQUIRE(extensions ==
            sonare::mir::map_chord_quality(static_cast<sonare::ChordQuality>(chord.quality))
                .extensions);
  }

  SECTION("hand-checked rows the oracle could share a defect with") {
    uint32_t root_pc = 0;
    uint32_t quality = 0;
    uint32_t slash = 0;
    std::vector<uint8_t> extensions;
    REQUIRE(convert(SONARE_PITCH_A, SONARE_CHORD_MINOR, SONARE_PITCH_A, &root_pc, &quality,
                    &extensions, &slash) == SONARE_OK);
    REQUIRE(root_pc == 9);
    REQUIRE(quality == 2);
    REQUIRE(extensions.empty());
    REQUIRE(slash == 255);
    REQUIRE(convert(SONARE_PITCH_G, SONARE_CHORD_DOMINANT13, SONARE_PITCH_B, &root_pc, &quality,
                    &extensions, &slash) == SONARE_OK);
    REQUIRE(quality == 5);
    REQUIRE(extensions == std::vector<uint8_t>{7, 9, 13});
    REQUIRE(slash == 11);
    REQUIRE(convert(SONARE_PITCH_D, SONARE_CHORD_UNKNOWN, SONARE_PITCH_D, &root_pc, &quality,
                    &extensions, &slash) == SONARE_OK);
    REQUIRE(root_pc == 2);
    REQUIRE(quality == 0);
    REQUIRE(extensions.empty());
  }

  SECTION("an ordinal outside either vocabulary is refused with the count written") {
    uint32_t root_pc = 0;
    uint32_t quality = 0;
    uint32_t slash = 0;
    std::vector<uint8_t> extensions;
    REQUIRE(convert(0, SONARE_CHORD_QUALITY_COUNT, 0, &root_pc, &quality, &extensions, &slash) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(convert(0, -1, 0, &root_pc, &quality, &extensions, &slash) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(convert(12, SONARE_CHORD_MAJOR, 0, &root_pc, &quality, &extensions, &slash) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(convert(0, SONARE_CHORD_MAJOR, 12, &root_pc, &quality, &extensions, &slash) ==
            SONARE_ERROR_INVALID_PARAMETER);
    // convert() seeds the count with 99, so an empty list means it was written.
    REQUIRE(extensions.empty());

    uint8_t two[2] = {};
    size_t count = 0;
    REQUIRE(sonare_chord_symbol_from_analysis(SONARE_PITCH_G, SONARE_CHORD_DOMINANT13,
                                              SONARE_PITCH_G, &root_pc, &quality, two, 2, &count,
                                              &slash) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(count == 3);
    REQUIRE(sonare_chord_symbol_from_analysis(SONARE_PITCH_G, SONARE_CHORD_DOMINANT7,
                                              SONARE_PITCH_G, &root_pc, &quality, nullptr, 0,
                                              &count, &slash) == SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(count == 1);
    // A chord with no extensions needs no buffer at all.
    REQUIRE(sonare_chord_symbol_from_analysis(SONARE_PITCH_G, SONARE_CHORD_MAJOR, SONARE_PITCH_G,
                                              &root_pc, &quality, nullptr, 0, &count,
                                              &slash) == SONARE_OK);
    REQUIRE(count == 0);
  }

  SECTION("key modes land one ordinal up, and an eighth mode is refused") {
    for (int mode = SONARE_MODE_MAJOR; mode <= SONARE_MODE_LOCRIAN; ++mode) {
      uint32_t out = 99;
      CAPTURE(mode);
      REQUIRE(sonare_key_mode_from_analysis(static_cast<SonareMode>(mode), &out) == SONARE_OK);
      REQUIRE(out ==
              static_cast<uint32_t>(sonare::mir::map_key_mode(static_cast<sonare::Mode>(mode))));
      REQUIRE(out == static_cast<uint32_t>(mode) + 1u);
    }
    uint32_t out = 99;
    REQUIRE(sonare_key_mode_from_analysis(static_cast<SonareMode>(7), &out) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(out == 0);
    REQUIRE(sonare_key_mode_from_analysis(static_cast<SonareMode>(-1), &out) ==
            SONARE_ERROR_INVALID_PARAMETER);
    REQUIRE(sonare_key_mode_from_analysis(SONARE_MODE_MAJOR, nullptr) ==
            SONARE_ERROR_INVALID_PARAMETER);
  }
}

TEST_CASE("C-ABI clip edits refuse an unknown clip or track id as a parameter",
          "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  uint32_t track = 0;
  uint32_t clip = 0;
  REQUIRE(sonare_project_add_midi_clip(project, 0.0, 4.0, &track, &clip) == SONARE_OK);
  const std::string before = serialize(project);
  const uint32_t unknown = clip + 1000;
  uint32_t new_clip = 0;

  CHECK(sonare_project_split_clip(project, unknown, 2.0, &new_clip) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(sonare_project_trim_clip(project, unknown, 0.0, 2.0) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(sonare_project_move_clip(project, unknown, 1.0, 0) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(sonare_project_move_clip(project, clip, 1.0, track + 1000) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(serialize(project) == before);
  // The ids are the only thing wrong: the same edits on the real clip apply.
  CHECK(sonare_project_move_clip(project, clip, 1.0, 0) == SONARE_OK);
  CHECK(sonare_project_trim_clip(project, clip, 1.0, 3.0) == SONARE_OK);
  CHECK(sonare_project_split_clip(project, clip, 2.0, &new_clip) == SONARE_OK);
  sonare_project_destroy(project);
}

TEST_CASE("C-ABI clip edits name the parameter they refuse as \"<param> <predicate>\"",
          "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  uint32_t track = 0;
  uint32_t clip = 0;
  REQUIRE(sonare_project_add_midi_clip(project, 0.0, 4.0, &track, &clip) == SONARE_OK);
  uint32_t new_clip = 0;
  auto message = [] { return std::string(sonare_last_error_message()); };

  SECTION("NULL pointers, in header order") {
    CHECK(sonare_project_trim_clip(nullptr, clip, 0.0, 2.0) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "project must not be NULL");
    // Two NULLs: the first one in header order is named, not the out parameter.
    uint32_t* no_out = nullptr;
    CHECK(sonare_project_add_clip(project, nullptr, no_out) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "desc must not be NULL");
    CHECK(sonare_project_set_clip_takes(project, clip, nullptr, 1, 0) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "takes must not be NULL when take_count is not 0");
    uint32_t curve = 5;
    CHECK(sonare_project_fade_curve_from_name(nullptr, &curve) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "name must not be NULL");
    CHECK(curve == 0);
  }

  SECTION("scalar domains") {
    CHECK(sonare_project_trim_clip(project, 0, 0.0, 2.0) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "clip_id must not be 0");
    CHECK(sonare_project_trim_clip(project, clip, -1.0, 2.0) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "new_start_ppq must be finite and in [0, 1e12]");
    CHECK(sonare_project_trim_clip(project, clip, 0.0, 0.0) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "new_length_ppq must be finite and in (0, 1e12]");
    CHECK(sonare_project_split_clip(project, clip, std::nan(""), &new_clip) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "split_ppq must be finite and in [0, 1e12]");
    CHECK(sonare_project_set_clip_gain(project, clip, -0.5f) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "gain must be finite and at least 0");
    CHECK(sonare_project_add_midi_clip(project, 0.0, 4.0, nullptr, nullptr) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "out_track_id must not be NULL");
  }

  SECTION("enumerations") {
    CHECK(sonare_project_set_clip_warp_mode(project, clip, static_cast<SonareProjectWarpMode>(9)) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "mode must be one of 0, 1, 2, 3");
    CHECK(sonare_project_set_clip_loop(project, clip, 7, 0.0, 0.0) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "loop_mode must be one of 0, 1");
    uint32_t curve = 5;
    CHECK(sonare_project_fade_curve_from_name("sine", &curve) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "name must be one of linear, equalPower, exponential, logarithmic");
    CHECK(curve == 0);
    SonareProjectClipFade good{};
    SonareProjectClipFade bad{};
    bad.curve = 9;
    CHECK(sonare_project_set_clip_fade(project, clip, &good, &bad) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "fade_out.curve must be one of 0, 1, 2, 3");
    bad.curve = 0;
    bad.length_ppq = -1.0;
    CHECK(sonare_project_set_clip_fade(project, clip, &bad, &good) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "fade_in.length_ppq must be finite and in [0, 1e12]");
  }

  SECTION("ids that name nothing in the project") {
    const uint32_t unknown = clip + 1000;
    CHECK(sonare_project_split_clip(project, unknown, 2.0, &new_clip) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "clip_id must be the id of a clip in this project");
    CHECK(sonare_project_move_clip(project, clip, 1.0, track + 1000) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "new_track_id must be the id of a track in this project");
    CHECK(sonare_project_set_clip_warp_ref(project, clip, 77) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "warp_ref_id must be the id of a warp map in this project");
    CHECK(sonare_project_set_clip_source(project, clip, 9999) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "source_id must be the id of a source in this project");
    SonareProjectClipTake take{};
    take.id = 1;
    take.source_id = 9999;
    CHECK(sonare_project_set_clip_takes(project, clip, &take, 1, 0) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "takes[0].source_id must be the id of a source in this project");
    take.source_id = 0;
    CHECK(sonare_project_set_clip_takes(project, clip, &take, 1, 5) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "active_take_id must be the id of a take in takes");
  }

  SECTION("array elements are named by index") {
    SonareProjectClipTake take{};
    take.id = 0;
    CHECK(sonare_project_set_clip_takes(project, clip, &take, 1, 0) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "takes[0].id must not be 0");
    SonareProjectClipCompSegment segment{};
    segment.start_ppq = 2.0;
    segment.end_ppq = 1.0;
    CHECK(sonare_project_set_clip_comp_segments(project, clip, &segment, 1) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "segments[0].end_ppq must be greater than segments[0].start_ppq");
    segment.take_id = 3;
    segment.end_ppq = 3.0;
    CHECK(sonare_project_set_clip_comp_segments(project, clip, &segment, 1) ==
          SONARE_ERROR_INVALID_PARAMETER);
    CHECK(message() == "segments[0].take_id must be the id of a take in this clip");
  }
  sonare_project_destroy(project);
}

TEST_CASE("C-ABI audio clip payloads name the member they refuse", "[project][c-abi-edit]") {
  SonareProject* project = nullptr;
  REQUIRE(sonare_project_create(&project) == SONARE_OK);
  SonareProjectTrackDesc track_desc{};
  uint32_t track = 0;
  REQUIRE(sonare_project_add_track(project, &track_desc, &track) == SONARE_OK);
  uint32_t clip = 0;
  auto message = [] { return std::string(sonare_last_error_message()); };
  std::vector<float> samples = make_stereo(64);

  SonareProjectClipDesc desc{};
  desc.track_id = track;
  desc.length_ppq = 1.0;
  desc.gain = 1.0f;
  desc.audio_interleaved = samples.data();
  desc.audio_frames = 64;
  desc.audio_channels = 2;
  desc.audio_sample_rate = 48000;

  desc.gain = -1.0f;
  CHECK(sonare_project_add_clip(project, &desc, &clip) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "desc.gain must be finite and at least 0");
  desc.gain = 1.0f;
  desc.track_id = track + 1000;
  CHECK(sonare_project_add_clip(project, &desc, &clip) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "desc.track_id must be the id of a track in this project");
  desc.track_id = track;
  desc.audio_channels = 0;
  CHECK(sonare_project_add_clip(project, &desc, &clip) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "desc.audio_channels must be an integer in [1, 2147483647]");
  desc.audio_channels = 2;
  desc.audio_sample_rate = 100;
  CHECK(sonare_project_add_clip(project, &desc, &clip) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "desc.audio_sample_rate must be an integer in [8000, 384000]");
  desc.audio_sample_rate = 48000;
  desc.audio_frames = -1;
  CHECK(sonare_project_add_clip(project, &desc, &clip) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "desc.audio_frames must be an integer of at least 1");
  desc.audio_frames = 64;
  desc.audio_interleaved = nullptr;
  CHECK(sonare_project_add_clip(project, &desc, &clip) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "desc.audio_interleaved must not be NULL when desc.audio_frames is not 0");
  samples[3] = std::nanf("");
  desc.audio_interleaved = samples.data();
  CHECK(sonare_project_add_clip(project, &desc, &clip) == SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "desc.audio_interleaved contains a non-finite sample at index 3");
  samples[3] = 0.0f;
  REQUIRE(sonare_project_add_clip(project, &desc, &clip) == SONARE_OK);

  // The same payload refused through the positional spelling uses the parameter names.
  CHECK(sonare_project_set_source_audio(project, 0, samples.data(), 64, 2, 48000) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "source_id must not be 0");
  CHECK(sonare_project_set_source_audio(project, 1, samples.data(), 0, 2, 48000) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "frames must be an integer of at least 1");
  // No buffer and no frames is not an empty payload here: the source needs PCM.
  CHECK(sonare_project_set_source_audio(project, 1, nullptr, 0, -1, 0) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "interleaved must not be NULL");
  CHECK(sonare_project_set_source_audio(project, 9999, samples.data(), 64, 2, 48000) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "source_id must be the id of a source in this project");

  // A loop recording needs an audio track, and names the descriptor member it refuses.
  SonareProjectLoopRecordingDesc loop{};
  loop.track_id = track;
  loop.loop_length_ppq = 1.0;
  loop.audio_interleaved = samples.data();
  loop.audio_frames = 64;
  loop.audio_channels = 2;
  loop.audio_sample_rate = 48000;
  loop.flags = 2;
  CHECK(sonare_project_add_loop_recording_takes(project, &loop, &clip, nullptr) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "desc.flags has unknown bits set");
  loop.flags = 0;
  loop.audio_interleaved = nullptr;
  CHECK(sonare_project_add_loop_recording_takes(project, &loop, &clip, nullptr) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(message() == "desc.audio_interleaved must not be NULL");
  sonare_project_destroy(project);
}
