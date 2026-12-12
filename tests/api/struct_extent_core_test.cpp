/// @file struct_extent_core_test.cpp
/// @brief Every struct_size-led struct: init writes no padding, and the remaining entries
///        read every released size.

#include <sonare/sonare_c.h>

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "support/float_roundoff.h"
#include "util/constants.h"
#include "util/json.h"

namespace {

namespace json = sonare::util::json;

/// Storage every image below is built in: the largest accepted struct_size plus room to spare.
constexpr size_t kStorage = 8192;

template <class F>
struct InitArg;
template <class T>
struct InitArg<void (*)(T*)> {
  using type = T;
};

/// One public init: its name, a call on raw storage, and sizeof the struct it fills.
struct InitRow {
  const char* name;
  void (*call)(void*);
  size_t size;
};

// The name is parenthesized so a function-like macro of the same name is not expanded: the
// row calls the exported symbol, as a binding that looks it up by name does.
#define SONARE_INIT_ROW(fn)                                                      \
  InitRow {                                                                      \
    #fn, [](void* p) { (fn)(static_cast<InitArg<decltype(&(fn))>::type*>(p)); }, \
        sizeof(InitArg<decltype(&(fn))>::type)                                   \
  }

/// Every public init. A struct-sizes.json row whose init is missing here fails the sweep.
const InitRow kInits[] = {
    SONARE_INIT_ROW(sonare_analyze_impulse_response_options_init),
    SONARE_INIT_ROW(sonare_analyze_melody_options_init),
    SONARE_INIT_ROW(sonare_audio_file_options_init),
    SONARE_INIT_ROW(sonare_automation_lane_desc_init),
    SONARE_INIT_ROW(sonare_biquad_filter_config_init),
    SONARE_INIT_ROW(sonare_boundary_options_init),
    SONARE_INIT_ROW(sonare_builtin_synth_config_init),
    SONARE_INIT_ROW(sonare_chord_detection_options_init),
    SONARE_INIT_ROW(sonare_chroma_cens_options_init),
    SONARE_INIT_ROW(sonare_chroma_cqt_options_init),
    SONARE_INIT_ROW(sonare_compressor_config_init),
    SONARE_INIT_ROW(sonare_declick_config_init),
    SONARE_INIT_ROW(sonare_declip_config_init),
    SONARE_INIT_ROW(sonare_decompose_options_init),
    SONARE_INIT_ROW(sonare_decompose_stems_config_init),
    SONARE_INIT_ROW(sonare_decrackle_config_init),
    SONARE_INIT_ROW(sonare_dehum_config_init),
    SONARE_INIT_ROW(sonare_denoise_classical_config_init),
    SONARE_INIT_ROW(sonare_dereverb_classical_config_init),
    SONARE_INIT_ROW(sonare_detect_key_options_init),
    SONARE_INIT_ROW(sonare_diagnostic_init),
    SONARE_INIT_ROW(sonare_downmix_options_init),
    SONARE_INIT_ROW(sonare_encode_options_init),
    SONARE_INIT_ROW(sonare_engine_bounce_options_init),
    SONARE_INIT_ROW(sonare_engine_builtin_synth_config_init),
    SONARE_INIT_ROW(sonare_engine_clip_init),
    SONARE_INIT_ROW(sonare_engine_freeze_options_init),
    SONARE_INIT_ROW(sonare_engine_graph_node_init),
    SONARE_INIT_ROW(sonare_engine_metronome_config_init),
    SONARE_INIT_ROW(sonare_engine_midi_clip_schedule_init),
    SONARE_INIT_ROW(sonare_engine_render_offline_options_init),
    SONARE_INIT_ROW(sonare_engine_sf2_instrument_config_init),
    SONARE_INIT_ROW(sonare_external_stem_import_request_init),
    SONARE_INIT_ROW(sonare_gate_config_init),
    SONARE_INIT_ROW(sonare_hpss_options_init),
    SONARE_INIT_ROW(sonare_istft_options_init),
    SONARE_INIT_ROW(sonare_live_session_config_init),
    SONARE_INIT_ROW(sonare_master_audio_options_init),
    SONARE_INIT_ROW(sonare_mastering_config_init),
    SONARE_INIT_ROW(sonare_mel_filterbank_options_init),
    SONARE_INIT_ROW(sonare_mel_spectrogram_options_init),
    SONARE_INIT_ROW(sonare_mel_to_audio_options_init),
    SONARE_INIT_ROW(sonare_mel_to_stft_options_init),
    SONARE_INIT_ROW(sonare_meter_beats_init),
    SONARE_INIT_ROW(sonare_meter_options_init),
    SONARE_INIT_ROW(sonare_mfcc_options_init),
    SONARE_INIT_ROW(sonare_mfcc_to_audio_options_init),
    SONARE_INIT_ROW(sonare_mfcc_to_mel_options_init),
    SONARE_INIT_ROW(sonare_midi_route_config_init),
    SONARE_INIT_ROW(sonare_mixer_add_strip_options_init),
    SONARE_INIT_ROW(sonare_mixer_master_meter_config_init),
    SONARE_INIT_ROW(sonare_music_analyze_options_init),
    SONARE_INIT_ROW(sonare_nnls_chroma_options_init),
    SONARE_INIT_ROW(sonare_note_edit_init),
    SONARE_INIT_ROW(sonare_note_extractor_config_init),
    SONARE_INIT_ROW(sonare_note_render_config_init),
    SONARE_INIT_ROW(sonare_note_segmenter_config_init),
    SONARE_INIT_ROW(sonare_note_target_assign_config_init),
    SONARE_INIT_ROW(sonare_onset_detect_config_init),
    SONARE_INIT_ROW(sonare_percussive_event_config_init),
    SONARE_INIT_ROW(sonare_percussive_render_config_init),
    SONARE_INIT_ROW(sonare_pitch_correction_config_init),
    SONARE_INIT_ROW(sonare_pitch_shift_options_init),
    SONARE_INIT_ROW(sonare_polyphonic_config_init),
    SONARE_INIT_ROW(sonare_project_bounce_options_init),
    SONARE_INIT_ROW(sonare_project_instrument_init),
    SONARE_INIT_ROW(sonare_project_snap_to_grid_options_init),
    SONARE_INIT_ROW(sonare_project_tempo_options_init),
    SONARE_INIT_ROW(sonare_project_vocal_edit_apply_desc_init),
    SONARE_INIT_ROW(sonare_project_vocal_edit_apply_result_init),
    SONARE_INIT_ROW(sonare_project_vocal_edit_dependencies_result_init),
    SONARE_INIT_ROW(sonare_project_vocal_original_source_init),
    SONARE_INIT_ROW(sonare_project_vocal_rehydrate_result_init),
    SONARE_INIT_ROW(sonare_realtime_voice_changer_config_init),
    SONARE_INIT_ROW(sonare_rir_synth_config_init),
    SONARE_INIT_ROW(sonare_room_estimate_config_init),
    SONARE_INIT_ROW(sonare_room_morph_config_init),
    SONARE_INIT_ROW(sonare_section_options_init),
    SONARE_INIT_ROW(sonare_sf2_instrument_config_init),
    SONARE_INIT_ROW(sonare_spectral_bandwidth_options_init),
    SONARE_INIT_ROW(sonare_spectral_edit_config_init),
    SONARE_INIT_ROW(sonare_spectral_region_op_init),
    SONARE_INIT_ROW(sonare_stft_options_init),
    SONARE_INIT_ROW(sonare_stream_config_init),
    SONARE_INIT_ROW(sonare_stream_quantize_config_init),
    SONARE_INIT_ROW(sonare_streaming_mastering_chain_options_init),
    SONARE_INIT_ROW(sonare_synth_patch_init),
    SONARE_INIT_ROW(sonare_take_align_config_init),
    SONARE_INIT_ROW(sonare_time_stretch_options_init),
    SONARE_INIT_ROW(sonare_transcribe_config_init),
    SONARE_INIT_ROW(sonare_transient_shaper_config_init),
    SONARE_INIT_ROW(sonare_trim_options_init),
    SONARE_INIT_ROW(sonare_trim_silence_config_init),
    SONARE_INIT_ROW(sonare_vocal_analysis_init),
    SONARE_INIT_ROW(sonare_vocal_analysis_result_init),
    SONARE_INIT_ROW(sonare_vocal_capabilities_init),
    SONARE_INIT_ROW(sonare_vocal_create_options_init),
    SONARE_INIT_ROW(sonare_vocal_edit_result_init),
    SONARE_INIT_ROW(sonare_vocal_error_detail_init),
    SONARE_INIT_ROW(sonare_vocal_note_edit_init),
    SONARE_INIT_ROW(sonare_vocal_notes_result_init),
    SONARE_INIT_ROW(sonare_vocal_operation_init),
    SONARE_INIT_ROW(sonare_vocal_pitch_result_init),
    SONARE_INIT_ROW(sonare_vocal_render_result_init),
    SONARE_INIT_ROW(sonare_vocal_restore_options_init),
    SONARE_INIT_ROW(sonare_vocal_state_bytes_init),
    SONARE_INIT_ROW(sonare_voice_change_config_init),
};

#undef SONARE_INIT_ROW

/// The size-taking init of every struct that has grown past its first release.
struct SizedInitRow {
  const char* name;
  void (*call)(void*, size_t);
};

const SizedInitRow kSizedInits[] = {
    {"sonare_engine_clip_init_sized",
     [](void* p, size_t n) {
       sonare_engine_clip_init_sized(static_cast<SonareEngineClip*>(p), n);
     }},
};

json::Value load_struct_sizes() {
  std::ifstream input("tools/abi/struct-sizes.json");
  REQUIRE(input.good());
  std::stringstream text;
  text << input.rdbuf();
  return json::parse(text.str());
}

size_t as_size(const json::Value& value) { return static_cast<size_t>(value.as_number()); }

/// The bytes of [0, size) that no field of @p fields covers.
std::vector<size_t> padding_bytes(const json::Value& fields, size_t size) {
  std::vector<bool> covered(size, false);
  for (const json::Value& field : fields.as_array()) {
    const size_t offset = as_size(field["offset"]);
    const size_t width = as_size(field["size"]);
    for (size_t b = offset; b < offset + width && b < size; ++b) covered[b] = true;
  }
  std::vector<size_t> padding;
  for (size_t b = 0; b < size; ++b) {
    if (!covered[b]) padding.push_back(b);
  }
  return padding;
}

uint32_t stored_size(const unsigned char* image) {
  uint32_t n = 0;
  std::memcpy(&n, image, sizeof n);
  return n;
}

void store_size(unsigned char* image, uint32_t n) { std::memcpy(image, &n, sizeof n); }

std::string last_message() { return sonare_last_error_message(); }

bool starts_with(const std::string& text, const std::string& prefix) {
  return text.compare(0, prefix.size(), prefix) == 0;
}

/// A SonareDownmixOptions image at @p offset into zeroed storage, with normalize on and
/// struct_size @p size.
std::vector<unsigned char> downmix_image(uint32_t size, size_t offset = 0) {
  std::vector<unsigned char> storage(kStorage + 16, 0);
  SonareDownmixOptions options;
  sonare_downmix_options_init(&options);
  options.normalize = 1;
  std::memcpy(storage.data() + offset, &options, sizeof options);
  store_size(storage.data() + offset, size);
  return storage;
}

constexpr size_t kFrames = 8;

/// The status and first output sample of folding six full-scale planes to stereo.
struct Fold {
  SonareError code;
  float first;
};

Fold fold(const void* options) {
  const std::vector<float> planes(6 * kFrames, 1.0f);
  float* out = nullptr;
  const SonareError code = sonare_downmix(planes.data(), kFrames, 6, SONARE_CHANNEL_LAYOUT_STEREO,
                                          static_cast<const SonareDownmixOptions*>(options), &out);
  const Fold result{code, out != nullptr ? out[0] : std::numeric_limits<float>::quiet_NaN()};
  sonare_free_floats(out);
  return result;
}

/// The normalized fold, which only a read normalize field produces.
constexpr float kNormalizedFold = 1.0f;

}  // namespace

TEST_CASE("every public init fills its first released size and leaves its padding zero",
          "[struct_extent]") {
  const json::Value doc = load_struct_sizes();
  std::map<std::string, const InitRow*> inits;
  for (const InitRow& row : kInits) inits.emplace(row.name, &row);

  size_t swept = 0;
  for (const auto& [name, entry] : doc["structs"].as_object()) {
    if (entry["init"].is_null()) continue;
    INFO(name);
    const auto found = inits.find(entry["init"].as_string());
    REQUIRE(found != inits.end());
    const InitRow& row = *found->second;
    const json::Array& released = entry["released_sizes"].as_array();
    const size_t first = as_size(released.front());
    CHECK(row.size == as_size(released.back()));

    std::vector<unsigned char> storage(kStorage, 0xFF);
    row.call(storage.data());
    CHECK(stored_size(storage.data()) == first);
    CHECK(std::all_of(storage.begin() + static_cast<std::ptrdiff_t>(first), storage.end(),
                      [](unsigned char b) { return b == 0xFF; }));
    for (const size_t b : padding_bytes(entry["fields"][std::to_string(first)], first)) {
      INFO("padding byte " << b);
      CHECK(storage[b] == 0);
    }
    ++swept;
  }
  CHECK(swept == inits.size());
}

TEST_CASE("a grown struct's fields past its first release default to all-zero bytes",
          "[struct_extent]") {
  const json::Value doc = load_struct_sizes();
  std::map<std::string, const InitRow*> inits;
  for (const InitRow& row : kInits) inits.emplace(row.name, &row);
  std::map<std::string, const SizedInitRow*> sized;
  for (const SizedInitRow& row : kSizedInits) sized.emplace(row.name, &row);

  size_t grown = 0;
  for (const auto& [name, entry] : doc["structs"].as_object()) {
    const json::Array& released = entry["released_sizes"].as_array();
    if (released.size() < 2) continue;
    INFO(name);
    REQUIRE(!entry["init"].is_null());
    const auto found = sized.find(entry["init"].as_string() + "_sized");
    REQUIRE(found != sized.end());
    const size_t first = as_size(released.front());
    const size_t current = as_size(released.back());

    std::vector<unsigned char> full(kStorage, 0xFF);
    found->second->call(full.data(), current);
    CHECK(stored_size(full.data()) == current);
    CHECK(std::all_of(full.begin() + static_cast<std::ptrdiff_t>(first),
                      full.begin() + static_cast<std::ptrdiff_t>(current),
                      [](unsigned char b) { return b == 0; }));
    CHECK(std::all_of(full.begin() + static_cast<std::ptrdiff_t>(current), full.end(),
                      [](unsigned char b) { return b == 0xFF; }));
    for (const size_t b : padding_bytes(entry["fields"][std::to_string(current)], current)) {
      INFO("padding byte " << b);
      CHECK(full[b] == 0);
    }

    std::vector<unsigned char> frozen(kStorage, 0xFF);
    inits.at(entry["init"].as_string())->call(frozen.data());
    CHECK(std::equal(frozen.begin() + sizeof(uint32_t),
                     frozen.begin() + static_cast<std::ptrdiff_t>(first),
                     full.begin() + sizeof(uint32_t)));
    ++grown;
  }
  CHECK(grown == std::size(kSizedInits));
}

TEST_CASE("a caller-filled options struct is read at every accepted size and refused at others",
          "[struct_extent]") {
  using sonare::constants::kInvSqrt2;
  const uint32_t size = sizeof(SonareDownmixOptions);
  const std::string refused = "options.struct_size must be set by sonare_downmix_options_init";

  SECTION("a size below the first release is refused by name") {
    for (const uint32_t n : {0u, 1u, 2u, 3u, size - 1}) {
      INFO(n);
      const auto image = downmix_image(n);
      CHECK(fold(image.data()).code == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(last_message() == refused);
    }
  }
  SECTION("sizeof, and above it with zero bytes past sizeof up to 4096, is read") {
    for (const uint32_t n :
         {size, size + 1, size + 2, size + 3, size + 4, size + 5, size + 6, size + 7, 4096u}) {
      INFO(n);
      const auto image = downmix_image(n);
      const Fold result = fold(image.data());
      CHECK(result.code == SONARE_OK);
      CHECK(result.first == Catch::Approx(kNormalizedFold).margin(1e-5));
    }
  }
  SECTION("a nonzero byte past sizeof is not supported, at either end of the excess") {
    for (const size_t at : {static_cast<size_t>(size), static_cast<size_t>(size) + 7}) {
      INFO(at);
      auto image = downmix_image(size + 8);
      image[at] = 1;
      CHECK(fold(image.data()).code == SONARE_ERROR_NOT_SUPPORTED);
      CHECK(starts_with(last_message(), "options.struct_size must leave bytes past"));
    }
  }
  SECTION("a size past 4096 is refused") {
    const auto image = downmix_image(4097);
    CHECK(fold(image.data()).code == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(last_message() == refused);
  }
  SECTION("the largest accepted size with zero excess is 4096") {
    auto accepted = [](uint32_t n) { return fold(downmix_image(n).data()).code == SONARE_OK; };
    uint32_t lo = size;
    uint32_t hi = kStorage;
    REQUIRE(accepted(lo));
    REQUIRE_FALSE(accepted(hi));
    while (hi - lo > 1) {
      const uint32_t mid = lo + (hi - lo) / 2;
      (accepted(mid) ? lo : hi) = mid;
    }
    CHECK(lo == 4096);
  }
  SECTION("a struct at an unaligned address is read") {
    const auto image = downmix_image(size, 1);
    const Fold result = fold(image.data() + 1);
    CHECK(result.code == SONARE_OK);
    CHECK(result.first == Catch::Approx(kNormalizedFold).margin(1e-5));
  }
  SECTION("NULL options read as the defaults") {
    const Fold result = fold(nullptr);
    CHECK(result.code == SONARE_OK);
    CHECK(result.first == Catch::Approx(1.0f + 2.0f * kInvSqrt2).margin(1e-5));
  }
}

TEST_CASE("an entry with no default for its config still refuses NULL by the argument name",
          "[struct_extent]") {
  const std::vector<float> samples(1024, 0.25f);
  float* out = nullptr;
  size_t out_length = 0;
  CHECK(sonare_biquad_filter(samples.data(), samples.size(), 44100, nullptr, &out, &out_length) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(starts_with(last_message(), "config "));
  CHECK(out == nullptr);
}

namespace {

constexpr int kEditRate = 22050;

std::vector<float> edit_input() {
  std::vector<float> samples(8192);
  for (size_t i = 0; i < samples.size(); ++i) {
    samples[i] = 0.5f * std::sin(sonare::constants::kTwoPi * 440.0f * static_cast<float>(i) /
                                 static_cast<float>(kEditRate));
  }
  return samples;
}

/// Three ops, each over its own third of the input at its own gain.
std::vector<SonareSpectralRegionOp> three_ops(size_t length) {
  std::vector<SonareSpectralRegionOp> ops(3);
  const float gains[3] = {-6.0f, -18.0f, -40.0f};
  for (size_t i = 0; i < ops.size(); ++i) {
    sonare_spectral_region_op_init(&ops[i]);
    ops[i].start_sample = static_cast<int64_t>(i * length / 3);
    ops[i].end_sample = static_cast<int64_t>((i + 1) * length / 3);
    ops[i].gain_db = gains[i];
  }
  return ops;
}

/// @p ops laid out at @p stride bytes apart, each carrying struct_size @p stride.
std::vector<unsigned char> op_array(const std::vector<SonareSpectralRegionOp>& ops, size_t stride) {
  std::vector<unsigned char> storage(ops.size() * stride + 16, 0);
  for (size_t i = 0; i < ops.size(); ++i) {
    std::memcpy(storage.data() + i * stride, &ops[i],
                std::min(stride, sizeof(SonareSpectralRegionOp)));
    store_size(storage.data() + i * stride, static_cast<uint32_t>(stride));
  }
  return storage;
}

struct Edit {
  SonareError code;
  std::vector<float> audio;
};

Edit edit(const std::vector<float>& samples, const void* ops, size_t count) {
  float* out = nullptr;
  size_t length = 0;
  const SonareError code =
      sonare_spectral_edit(samples.data(), samples.size(), kEditRate, nullptr,
                           static_cast<const SonareSpectralRegionOp*>(ops), count, &out, &length);
  Edit result{code, out != nullptr ? std::vector<float>(out, out + length) : std::vector<float>{}};
  sonare_free_floats(out);
  return result;
}

}  // namespace

TEST_CASE("an array of caller-filled structs strides by element 0's struct_size",
          "[struct_extent]") {
  const std::vector<float> samples = edit_input();
  const std::vector<SonareSpectralRegionOp> ops = three_ops(samples.size());
  const size_t size = sizeof(SonareSpectralRegionOp);
  const Edit reference = edit(samples, ops.data(), ops.size());
  REQUIRE(reference.code == SONARE_OK);

  SECTION("an empty array is not read, NULL or not") {
    const std::vector<unsigned char> garbage(size, 0xFF);
    CHECK(edit(samples, nullptr, 0).code == SONARE_OK);
    CHECK(edit(samples, garbage.data(), 0).code == SONARE_OK);
  }
  SECTION("NULL with a nonzero count is refused") {
    CHECK(edit(samples, nullptr, 3).code == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(starts_with(last_message(), "ops "));
  }
  SECTION("element 0 below the first release is refused by its index") {
    const auto image = op_array(ops, size - 1);
    CHECK(edit(samples, image.data(), 3).code == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(last_message() == "ops[0].struct_size must be set by sonare_spectral_region_op_init");
  }
  SECTION("elements past 0 are read at the caller's stride, aligned or not") {
    for (const size_t stride : {size + 8, size + 1}) {
      INFO(stride);
      const auto image = op_array(ops, stride);
      const Edit result = edit(samples, image.data(), 3);
      REQUIRE(result.code == SONARE_OK);
      REQUIRE(result.audio.size() == reference.audio.size());
      CHECK(sonare::test::ranges_within_roundoff(result.audio, reference.audio));
    }
  }
  SECTION("an element whose struct_size differs from element 0's is refused, either way") {
    for (const uint32_t other : {static_cast<uint32_t>(size), static_cast<uint32_t>(size + 16)}) {
      INFO(other);
      auto image = op_array(ops, size + 8);
      store_size(image.data() + (size + 8), other);
      CHECK(edit(samples, image.data(), 3).code == SONARE_ERROR_INVALID_PARAMETER);
      CHECK(starts_with(last_message(), "ops[1].struct_size"));
    }
  }
  SECTION("a nonzero byte past sizeof in a later element is not supported") {
    auto image = op_array(ops, size + 8);
    image[2 * (size + 8) + size + 3] = 1;
    CHECK(edit(samples, image.data(), 3).code == SONARE_ERROR_NOT_SUPPORTED);
    CHECK(starts_with(last_message(), "ops[2].struct_size"));
  }
  SECTION("a count whose span overflows the address space is refused") {
    const auto image = op_array(ops, size);
    const size_t count = std::numeric_limits<size_t>::max() / size + 1;
    CHECK(edit(samples, image.data(), count).code == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(starts_with(last_message(), "ops "));
  }
}

namespace {

constexpr const char* kSceneWithWarning = R"({
  "version": 2,
  "buses": [{"id": "master", "role": "master"}],
  "strips": [{"id": "a", "faderDb": -3,
    "sends": [{"id": "s", "destinationBusId": "aux1typo", "sendDb": 0}]}],
  "connections": [{"source": "a", "destination": "master"}]
})";

/// A SonareDiagnostic image of struct_size @p size, every other byte @p fill.
std::vector<unsigned char> diagnostic_image(uint32_t size, unsigned char fill) {
  std::vector<unsigned char> storage(128, fill);
  store_size(storage.data(), size);
  return storage;
}

SonareError read_diagnostic(std::vector<unsigned char>& image) {
  return sonare_last_diagnostic(0, reinterpret_cast<SonareDiagnostic*>(image.data()));
}

}  // namespace

TEST_CASE("a caller-sized output is written to at most its struct_size, never past it",
          "[struct_extent]") {
  SonareMixer* mixer = sonare_mixer_from_scene_json(kSceneWithWarning, 48000, 512);
  REQUIRE(mixer != nullptr);
  sonare_mixer_destroy(mixer);
  REQUIRE(sonare_last_diagnostic_count() == 1);
  const size_t size = sizeof(SonareDiagnostic);

  SECTION("the first released size is filled and the bytes after it are left alone") {
    auto image = diagnostic_image(static_cast<uint32_t>(size), 0xAB);
    REQUIRE(read_diagnostic(image) == SONARE_OK);
    CHECK(stored_size(image.data()) == size);
    CHECK(std::all_of(image.begin() + static_cast<std::ptrdiff_t>(size), image.end(),
                      [](unsigned char b) { return b == 0xAB; }));
    SonareDiagnostic read;
    std::memcpy(&read, image.data(), size);
    CHECK(std::string(read.code) == "mixing.undeclared_send");
  }
  SECTION(
      "a larger struct_size is accepted whatever its excess holds, and only sizeof is written") {
    auto image = diagnostic_image(static_cast<uint32_t>(size + 16), 0x5A);
    REQUIRE(read_diagnostic(image) == SONARE_OK);
    CHECK(stored_size(image.data()) == size + 16);
    CHECK(std::all_of(image.begin() + static_cast<std::ptrdiff_t>(size), image.end(),
                      [](unsigned char b) { return b == 0x5A; }));
  }
  SECTION("a struct_size below the first release writes nothing and records no error") {
    const std::vector<float> samples(16, 0.0f);
    float* out = nullptr;
    REQUIRE(sonare_downmix(samples.data(), 8, 2, 99, nullptr, &out) ==
            SONARE_ERROR_INVALID_PARAMETER);
    const std::string message = last_message();
    const size_t subjects = sonare_last_refusal_subject_count();
    REQUIRE(sonare_last_diagnostic_count() == 1);

    auto image = diagnostic_image(static_cast<uint32_t>(size - 1), 0xCD);
    const auto before = image;
    CHECK(read_diagnostic(image) == SONARE_ERROR_INVALID_PARAMETER);
    CHECK(image == before);
    CHECK(last_message() == message);
    CHECK(sonare_last_refusal_subject_count() == subjects);
    CHECK(sonare_last_diagnostic_count() == 1);
  }
}
