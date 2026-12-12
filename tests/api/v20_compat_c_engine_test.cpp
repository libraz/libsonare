/// @file v20_compat_c_engine_test.cpp
/// @brief Engine, sample bank and capture entries keep their v2.0.0 behaviour.

#include <sonare/sonare_c.h>

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <memory>
#include <vector>

#include "c_api/sample_bank_internal.h"
#include "sonare_c_engine_test_helpers.h"
#include "support/alloc_guard.h"
#include "util/constants.h"

namespace {

#if defined(SONARE_WITH_ARRANGEMENT)
constexpr int kRate = 48000;
constexpr int kBlock = 128;
constexpr uint32_t kDestination = 1;

/// A continuously looping sine, so a held note keeps sounding for as long as a
/// case renders.
std::vector<float> looped_sine(size_t frames) {
  std::vector<float> out(frames);
  for (size_t i = 0; i < frames; ++i) {
    out[i] =
        0.5f * static_cast<float>(std::sin(sonare::constants::kTwoPiD * 4.0 *
                                           static_cast<double>(i) / static_cast<double>(frames)));
  }
  return out;
}

/// Adds a looping sample and a zone covering only @p key in set 0.
void add_key(SonareSampleBank* bank, const std::vector<float>& pcm, uint8_t key) {
  SonareSampleDesc desc{};
  desc.root_key = key;
  desc.loop_start = 0;
  desc.loop_end = static_cast<uint32_t>(pcm.size());
  desc.loop_mode = 1;
  uint32_t index = 0;
  REQUIRE(sonare_sample_bank_add_sample(bank, pcm.data(), pcm.size(), &desc, &index) == SONARE_OK);
  SonareSampleZoneDesc zone{};
  zone.sample_index = index;
  zone.key_lo = key;
  zone.key_hi = key;
  REQUIRE(sonare_sample_bank_add_zone(bank, 0, &zone) == SONARE_OK);
}

/// A prepared engine with a sample patch reading @p bank on kDestination.
SonareEngine* sample_engine(SonareSampleBank* bank) {
  SonareEngine* engine = nullptr;
  REQUIRE(sonare_engine_create(&engine) == SONARE_OK);
  REQUIRE(sonare_engine_prepare(engine, kRate, kBlock, 16, 16, 0) == SONARE_OK);
  SonareSynthInstrumentBinding binding{};
  sonare_synth_patch_init(&binding.patch);
  binding.destination_id = kDestination;
  binding.patch.engine_mode = SONARE_SYNTH_ENGINE_SAMPLE;
  binding.patch.sample_set = 0;
  binding.sample_bank = bank;
  REQUIRE(sonare_engine_set_synth_instrument(engine, &binding) == SONARE_OK);
  return engine;
}

/// Renders blocks with buffers allocated once, so a caller may wrap it in an
/// allocation guard.
class BlockRenderer {
 public:
  explicit BlockRenderer(SonareEngine* engine)
      : engine_(engine), left_(kBlock, 0.0f), right_(kBlock, 0.0f) {}

  /// Peak of @p blocks rendered blocks; negative when a process call failed.
  float render(int blocks) {
    float peak = 0.0f;
    float* channels[] = {left_.data(), right_.data()};
    for (int b = 0; b < blocks; ++b) {
      std::fill(left_.begin(), left_.end(), 0.0f);
      std::fill(right_.begin(), right_.end(), 0.0f);
      if (sonare_engine_process(engine_, channels, nullptr, 2, kBlock) != SONARE_OK) return -1.0f;
      for (int i = 0; i < kBlock; ++i) {
        peak = std::max({peak, std::abs(left_[static_cast<size_t>(i)]),
                         std::abs(right_[static_cast<size_t>(i)])});
      }
    }
    return peak;
  }

 private:
  SonareEngine* engine_;
  std::vector<float> left_;
  std::vector<float> right_;
};

SonareError note(SonareEngine* engine, uint8_t status, uint8_t key) {
  const uint32_t word = midi1_word(status, 0, key, status == 0x9 ? 100 : 0);
  return sonare_engine_push_midi_ump(engine, kDestination, &word, 1, -1);
}
#endif  // defined(SONARE_WITH_ARRANGEMENT)

}  // namespace

#if defined(SONARE_WITH_ARRANGEMENT)

TEST_CASE("a sample added to a bank after bind sounds from the next block",
          "[v20_compat][c_api][sample_bank]") {
  SonareSampleBank* bank = nullptr;
  REQUIRE(sonare_sample_bank_create(&bank) == SONARE_OK);
  const std::vector<float> pcm = looped_sine(480);
  add_key(bank, pcm, 60);
  SonareEngine* engine = sample_engine(bank);
  BlockRenderer renderer(engine);

  // Key 72 is not in the bank the engine was bound with.
  REQUIRE(note(engine, 0x9, 72) == SONARE_OK);
  CHECK(renderer.render(4) < 1e-6f);
  REQUIRE(note(engine, 0x8, 72) == SONARE_OK);
  renderer.render(1);

  add_key(bank, pcm, 72);
  REQUIRE(note(engine, 0x9, 72) == SONARE_OK);
  CHECK(renderer.render(4) > 0.01f);

  // The engine's share outlives the caller's handle.
  sonare_sample_bank_destroy(bank);
  CHECK(renderer.render(2) > 0.01f);
  sonare_engine_destroy(engine);
}

TEST_CASE("a voice sounding while the bank grows keeps playing its own frames",
          "[v20_compat][c_api][sample_bank]") {
  SonareSampleBank* bank = nullptr;
  REQUIRE(sonare_sample_bank_create(&bank) == SONARE_OK);
  const std::vector<float> pcm = looped_sine(480);
  add_key(bank, pcm, 60);
  SonareEngine* engine = sample_engine(bank);
  BlockRenderer renderer(engine);

  REQUIRE(note(engine, 0x9, 60) == SONARE_OK);
  REQUIRE(renderer.render(2) > 0.01f);
  // Grows every table a voice could have reached into, many times over.
  for (int i = 0; i < 32; ++i) {
    add_key(bank, pcm, static_cast<uint8_t>(61 + i));
    CHECK(renderer.render(1) > 0.01f);
  }
  sonare_sample_bank_destroy(bank);
  sonare_engine_destroy(engine);
}

TEST_CASE("a superseded bank is freed by the next addition, never by the audio thread",
          "[v20_compat][c_api][sample_bank]") {
  SonareSampleBank* bank = nullptr;
  REQUIRE(sonare_sample_bank_create(&bank) == SONARE_OK);
  const std::vector<float> pcm = looped_sine(480);
  add_key(bank, pcm, 60);
  SonareEngine* engine = sample_engine(bank);
  BlockRenderer renderer(engine);

  REQUIRE(note(engine, 0x9, 60) == SONARE_OK);
  REQUIRE(renderer.render(2) > 0.01f);
  const std::weak_ptr<const sonare::midi::synth::SampleBank> started_on = bank->bank;

  add_key(bank, pcm, 61);
  // The audio thread adopts the addition and hands the old bank back alive.
  CHECK(renderer.render(2) > 0.01f);
  CHECK_FALSE(started_on.expired());

  add_key(bank, pcm, 62);
  CHECK(started_on.expired());
  // The voice that started on the freed bank reads frames the new one shares.
  CHECK(renderer.render(4) > 0.01f);
  sonare_sample_bank_destroy(bank);
  sonare_engine_destroy(engine);
}

#if defined(SONARE_WITH_MIXING)
TEST_CASE("adopting a grown bank allocates nothing on the audio thread",
          "[v20_compat][c_api][sample_bank][rt]") {
  // The counters see allocations made through operator new only; the bank, its
  // tables and its PCM buffers are all allocated that way.
  SonareSampleBank* bank = nullptr;
  REQUIRE(sonare_sample_bank_create(&bank) == SONARE_OK);
  const std::vector<float> pcm = looped_sine(480);
  add_key(bank, pcm, 60);
  SonareEngine* engine = sample_engine(bank);
  BlockRenderer renderer(engine);

  // Warm every per-note and per-block path once.
  REQUIRE(note(engine, 0x9, 60) == SONARE_OK);
  REQUIRE(renderer.render(4) > 0.01f);
  REQUIRE(note(engine, 0x8, 60) == SONARE_OK);
  renderer.render(4);

  // Only the key the addition brings sounds under the guard.
  add_key(bank, pcm, 72);
  REQUIRE(note(engine, 0x9, 72) == SONARE_OK);
  float peak = 0.0f;
  size_t allocations = 0;
  {
    sonare::test::AllocationGuard guard;
    peak = renderer.render(16);
    allocations = guard.count();
  }
  CHECK(allocations == 0);
  CHECK(peak > 0.01f);
  sonare_sample_bank_destroy(bank);
  sonare_engine_destroy(engine);
}
#endif  // defined(SONARE_WITH_MIXING)

TEST_CASE("sample zones with equal or nested velocity ranges crossfade",
          "[v20_compat][c_api][sample_bank]") {
  SonareSampleBank* bank = nullptr;
  REQUIRE(sonare_sample_bank_create(&bank) == SONARE_OK);
  const std::vector<float> pcm(64, 0.25f);
  SonareSampleDesc desc{};
  uint32_t first = 0;
  uint32_t second = 0;
  REQUIRE(sonare_sample_bank_add_sample(bank, pcm.data(), pcm.size(), &desc, &first) == SONARE_OK);
  REQUIRE(sonare_sample_bank_add_sample(bank, pcm.data(), pcm.size(), &desc, &second) == SONARE_OK);
  SonareSampleZoneDesc zone{};
  zone.sample_index = first;
  REQUIRE(sonare_sample_bank_add_zone(bank, 0, &zone) == SONARE_OK);
  zone.sample_index = second;
  zone.vel_lo = 40;
  zone.vel_hi = 100;
  REQUIRE(sonare_sample_bank_add_zone(bank, 0, &zone) == SONARE_OK);

  const auto mix = bank->bank->find_mix(0, 60, sonare::midi::Velocity16::from7(70));
  REQUIRE(mix.low != nullptr);
  REQUIRE(mix.high != nullptr);
  CHECK(mix.high_weight == Catch::Approx(0.5f));
  sonare_sample_bank_destroy(bank);
}

TEST_CASE("a negative sample source_rate is read as the render rate",
          "[v20_compat][c_api][sample_bank]") {
  SonareSampleBank* bank = nullptr;
  REQUIRE(sonare_sample_bank_create(&bank) == SONARE_OK);
  const std::vector<float> pcm(64, 0.25f);
  SonareSampleDesc desc{};
  desc.source_rate = -22050.0;
  uint32_t index = 99;
  CHECK(sonare_sample_bank_add_sample(bank, pcm.data(), pcm.size(), &desc, &index) == SONARE_OK);
  CHECK(index == 0);
  SonareSampleZoneDesc zone{};
  REQUIRE(sonare_sample_bank_add_zone(bank, 0, &zone) == SONARE_OK);
  CHECK(bank->bank->zone_at(0, 0).source_rate == 0.0);
  sonare_sample_bank_destroy(bank);
}

TEST_CASE("a MIDI clip event keeps a written word_count and infers zero from both rules",
          "[v20_compat][c_api][engine][midi]") {
  SonareEngine* engine = nullptr;
  REQUIRE(sonare_engine_create(&engine) == SONARE_OK);
  REQUIRE(sonare_engine_prepare(engine, kRate, kBlock, 16, 16, 0) == SONARE_OK);

  SonareEngineMidiEvent event{};
  SonareEngineMidiClipSchedule clip;
  sonare_engine_midi_clip_schedule_init(&clip);
  clip.id = 1;
  clip.track_id = 1;
  clip.length_samples = kBlock;
  clip.destination_id = kDestination;
  clip.events = &event;
  clip.event_count = 1;
  const auto stored_count = [&] {
    const auto& stored = engine->engine.midi_sequencer().control_clips();
    REQUIRE(stored);
    REQUIRE(stored->size() == 1);
    REQUIRE((*stored)[0].events.size() == 1);
    return (*stored)[0].events[0].ump.word_count;
  };

  // A MIDI 2.0 note-off is two words by type; one written word is kept as given.
  event.word0 = 0x40803C00u;
  event.word_count = 1;
  REQUIRE(sonare_engine_set_midi_clips(engine, &clip, 1) == SONARE_OK);
  CHECK(stored_count() == 1);
  event.word_count = 4;
  REQUIRE(sonare_engine_set_midi_clips(engine, &clip, 1) == SONARE_OK);
  CHECK(stored_count() == 4);

  // Zero takes the larger of the type's count and the non-zero words.
  event.word_count = 0;
  REQUIRE(sonare_engine_set_midi_clips(engine, &clip, 1) == SONARE_OK);
  CHECK(stored_count() == 2);
  event.word0 = midi1_word(0x9, 0, 60, 100);
  event.word2 = 7;
  REQUIRE(sonare_engine_set_midi_clips(engine, &clip, 1) == SONARE_OK);
  CHECK(stored_count() == 3);
  sonare_engine_destroy(engine);
}

#endif  // defined(SONARE_WITH_ARRANGEMENT)

TEST_CASE("a capture buffer is not capped by frames or total samples",
          "[v20_compat][c_api][engine]") {
  SonareEngine* engine = nullptr;
  REQUIRE(sonare_engine_create(&engine) == SONARE_OK);
  REQUIRE(sonare_engine_prepare(engine, 48000, 128, 16, 16, 0) == SONARE_OK);
  float plane[16] = {};
  float* planes[2] = {plane, plane};
  // Never armed, so nothing is written past the frames actually held.
  SonareEngineCaptureBuffer buffer{planes, 1, 500000001};
  CHECK(sonare_engine_set_capture_buffer(engine, &buffer) == SONARE_OK);
  buffer = SonareEngineCaptureBuffer{planes, 2, 250000001};
  CHECK(sonare_engine_set_capture_buffer(engine, &buffer) == SONARE_OK);
  // The channel ceiling stays.
  buffer = SonareEngineCaptureBuffer{planes, 65, 16};
  CHECK(sonare_engine_set_capture_buffer(engine, &buffer) == SONARE_ERROR_INVALID_PARAMETER);
  sonare_engine_destroy(engine);
}
