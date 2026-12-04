#pragma once

#include <sonare/sonare_c.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <locale>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "analysis/acoustic_analyzer.h"
#include "analysis/boundary_detector.h"
#include "analysis/chord_analyzer.h"
#include "analysis/dynamics_analyzer.h"
#include "analysis/melody_analyzer.h"
#include "analysis/music_analyzer.h"
#include "analysis/rhythm_analyzer.h"
#include "analysis/section_analyzer.h"
#include "analysis/timbre_analyzer.h"
#include "core/audio.h"
#include "core/audio_io.h"
#include "core/audio_io_detail.h"
#include "core/convert.h"
#include "core/db_convert.h"
#include "core/pcen.h"
#include "core/resample.h"
#include "core/synthesis.h"
#include "editing/pitch_editor/note_editor.h"
#include "editing/pitch_editor/pitch_corrector.h"
#include "editing/polyphony/polyphonic_edit.h"
#include "editing/voice_changer/realtime.h"
#include "editing/voice_changer/voice_changer.h"
#include "effects/decompose.h"
#include "effects/formant_warp.h"
#include "effects/hpss.h"
#include "effects/normalize.h"
#include "effects/pitch_shift.h"
#include "effects/preemphasis.h"
#include "effects/silence.h"
#include "effects/time_stretch.h"
#include "feature/chroma.h"
#include "feature/cqt.h"
#include "feature/inverse.h"
#include "feature/mel_spectrogram.h"
#include "feature/nnls_chroma.h"
#include "feature/onset.h"
#include "feature/pitch.h"
#include "feature/rhythm.h"
#include "feature/spectral.h"
#include "feature/tonnetz.h"
#include "feature/vqt.h"
#include "filters/iir.h"
#include "metering/basic.h"
#include "metering/clipping.h"
#include "metering/dynamic_range.h"
#include "metering/lufs.h"
#include "metering/phase_scope.h"
#include "metering/stereo.h"
#include "metering/true_peak.h"
#ifdef SONARE_WITH_MIXING
#include "mixing/api/presets.h"
#include "mixing/channel_strip.h"
#endif
#ifdef SONARE_WITH_MIXING_ASSISTANT
#include "mixing/assistant/config_from_params.h"
#include "mixing/assistant/suggester.h"
#endif
#ifdef SONARE_WITH_MASTERING
#include "mastering/api/chain.h"
#include "mastering/api/insert_factory.h"
#include "mastering/api/named_processor.h"
#include "mastering/api/presets.h"
#include "mastering/assistant/platform_targets.h"
#include "mastering/assistant/suggester.h"
#include "mastering/maximizer/loudness_optimize.h"
#endif
#ifdef SONARE_WITH_ACOUSTIC_SIM
#include "acoustic/rir_synthesizer.h"
#include "acoustic/room_model.h"
#include "analysis/room_estimator.h"
#include "effects/acoustic/room_morph.h"
#endif
#ifdef SONARE_WITH_ARRANGEMENT
#include <sonare/sonare_c_project.h>
#endif
#include "quick.h"
#include "sonare.h"
#include "sonare_cli_args.h"
#include "sonare_cli_console.h"
#include "sonare_cli_json.h"
#include "sonare_cli_registry.h"
#include "util/exception.h"
#include "util/frame.h"
#include "util/json.h"
#include "util/padding.h"
#include "util/parameter_bag_keys.h"
#include "util/peak.h"
#include "util/vector_normalize.h"

using namespace sonare;

using CommandHandler = std::function<int(const CliArgs&, const Audio&)>;

struct CommandInfo {
  std::string name;
  std::string description;
  CommandHandler handler;
  bool requires_audio;
};

std::vector<float> parse_float_list(const std::string& text);
std::vector<int> parse_int_list(const std::string& text);
int print_name_catalog(const CliArgs& args, std::string_view key,
                       const std::vector<std::string>& names);
/// Spells a closed-set library token (lowerCamel) the way a closed-set flag value spells it:
/// kebab-case, with a digit run as its own word ("stereoPan" -> "stereo-pan").
std::string cli_token(std::string_view library_token);
/// Resolves a kebab-case flag value, in any letter case, to the library token it spells.
/// @throws std::invalid_argument naming `flag` and listing the accepted kebab values.
std::string library_token(std::string_view flag, std::string_view value,
                          const std::vector<std::string>& library_tokens);
/// The library id among @p tokens (a preset, processor or analysis id the library enumerates)
/// that @p value names in any letter case, or @p value unchanged when it names none, so the
/// library's own refusal still reports it.
std::string catalog_token(const std::string& value, const std::vector<std::string>& tokens);
/// The refusal for an input path the CLI cannot read as a file -- missing, unreachable, or a
/// directory -- naming the path, or empty when the path may be opened. A FIFO or device passes.
std::string cli_input_file_refusal(const std::string& path);
/// The message for an input path that could not be read: its refusal, else "Cannot open file".
std::string cli_input_open_failure(const std::string& path);
/// The one gate every CLI input path passes before it is read or decoded.
/// @throws SonareException(FileNotFound) carrying cli_input_file_refusal(path) -- CLI exit 4.
void require_cli_input_file(const std::string& path);
/// The core path loaders behind require_cli_input_file, so a directory never reaches a decoder.
AudioLoadResult load_cli_audio(const std::string& path);
InterleavedAudioLoadResult load_cli_audio_interleaved(const std::string& path);
DecodedInputData load_cli_audio_input_once(const std::string& path, RetainChannels retention);
/// Reads a whole input file within kMaxCliInputBytes.
/// @throws SonareException(FileNotFound) when the path cannot be opened -- CLI exit 4.
std::vector<uint8_t> read_cli_input_file(const std::string& path);
/// read_cli_input_file as text.
std::string read_plain_text_file(const std::string& path);
/// A duplicate key in a loaded CLI document, retaining the loader's InvalidFormat cause so
/// command-specific verdicts can choose their published exit status without parsing the text.
class CliDuplicateDocumentError : public SonareException {
 public:
  explicit CliDuplicateDocumentError(const std::string& message)
      : SonareException(ErrorCode::InvalidFormat, message) {}
};
sonare::util::json::Value parse_cli_json_document(const std::string& text);
/// @brief Throws a failed C entry's refusal as the library's coded error; a non-null @p root is
///        dropped from the front of each refusal subject.
[[noreturn]] void throw_c_failure(SonareError err, const char* root,
                                  const char* bag_flag = nullptr);
/// Renders a structured C refusal under the supplied CLI argument names.
std::string c_failure_message(const char* root, const char* bag_flag, const char* rate_option);
/// Returns the stereo analysis bag's argv refusal, or an empty string.
std::string stereo_analysis_params_refusal(const CliArgs& args);
/// Runs one library call and respells only structured subjects matching fields supplied in the
/// named CLI bag; unrelated subjects retain their library spelling.
template <typename Parameters, typename Function>
decltype(auto) with_cli_bag_refusals(std::string_view flag, const Parameters& parameters,
                                     Function&& function, std::string_view entry = {}) {
  try {
    return std::forward<Function>(function)();
  } catch (const SonareParameterRefusal& refusal) {
    throw refusal.respelled(
        refusal.code(),
        [&](const std::string& subject) {
          std::string key = subject;
          constexpr std::string_view root = "params.";
          if (key.compare(0, root.size(), root) == 0) key.erase(0, root.size());
          for (const auto& parameter : parameters) {
            if (parameter.key == key) return cli_bag_subject(flag, parameter.key);
          }
          if (refusal.form() != SonareParameterRefusal::Form::UnknownKey) {
            const auto spelled = sonare::util::parameter_bag_key(entry, key);
            for (const auto& parameter : parameters) {
              if (parameter.key == spelled) return cli_bag_subject(flag, parameter.key);
            }
          }
          return subject;
        },
        true);
  }
}
/// @brief Warns that a @p channels-channel input reaches the command as its mono downmix.
void warn_downmixed_input(int channels);
bool write_binary_file(const std::string& path, const uint8_t* data, size_t len);
/// Upper bound on any file the CLI loads into memory (project JSON, SMF, MIDI 2.0, config and
/// preset JSON, HRTF data), mirrored from the Python CLI's _MAX_PROJECT_OR_MIDI_BYTES. Bounds the
/// allocation so an oversized (or hostile) input is rejected instead of exhausting memory.
inline constexpr size_t kMaxCliInputBytes = 64ull * 1024ull * 1024ull;
/// Reads a file into a byte buffer, binary-safe, refusing an input past kMaxCliInputBytes. The
/// cap is enforced on the bytes as they arrive, so a FIFO or a growing file is never buffered
/// past it. Every command that loads a user-supplied path reads through this.
/// @return false when the path cannot be opened.
/// @throws std::invalid_argument — the input exceeds the cap.
bool read_binary_file(const std::string& path, std::vector<uint8_t>* out);
std::string lowercase_cli_value(std::string value);

std::vector<std::string> split_string(const std::string& text, char delimiter);
/// A document path component; array indexes render without a dot, while every object key keeps
/// the schema path's dot even when the key itself starts with a bracket.
struct VoiceSetPathPart {
  std::string value;
  bool array_index = false;

  friend bool operator==(const VoiceSetPathPart& left, const VoiceSetPathPart& right) {
    return left.value == right.value && left.array_index == right.array_index;
  }
  friend bool operator<(const VoiceSetPathPart& left, const VoiceSetPathPart& right) {
    if (left.array_index != right.array_index) return left.array_index < right.array_index;
    return left.value < right.value;
  }
};
using VoiceSetPath = std::vector<VoiceSetPathPart>;
/// The assignment that owns a current path and the normalized path assigned by that occurrence.
struct VoiceSetSource {
  std::string assignment;
  VoiceSetPath value_path;
  bool intermediate_container = false;
};
/// Effective --set provenance plus untouched document paths used to preserve ambiguous subjects.
struct VoiceSetOverlay {
  std::map<VoiceSetPath, VoiceSetSource> assignment_by_path;
  std::set<VoiceSetPath> untouched_document_paths;
};
/// Applies the shared dotted-path mutation. When @p overlay is supplied, records which assignment
/// created or replaced each structured path without changing the document's behavior.
void set_json_path(sonare::util::json::Value& root, const std::string& path,
                   sonare::util::json::Value value, VoiceSetOverlay* overlay = nullptr,
                   std::string_view assignment = {});
std::string find_voice_preset_in_pack(const std::string& pack_json, const std::string& preset_id);
std::string apply_voice_preset_sets(std::string config_text,
                                    const std::vector<std::string>& assignments,
                                    VoiceSetOverlay* overlay = nullptr);
SonareParameterRefusal respell_voice_set_refusal(const SonareParameterRefusal& refusal,
                                                 const VoiceSetOverlay& overlay);
PitchClass parse_pitch_class_option(const std::string& value);
std::vector<Mode> parse_mode_list_option(const std::string& value);
KeyProfileType parse_key_profile_option(const std::string& value);
void print_float_values(const CliArgs& args, const std::vector<float>& values);
void print_int_values(const CliArgs& args, const std::vector<int>& values);
std::vector<float> require_float_values(const CliArgs& args);
std::vector<int> require_int_values(const CliArgs& args);
Audio load_reference_audio(const CliArgs& args, int expected_sample_rate, size_t expected_size);

// Like load_reference_audio but requires neither the input's length nor its
// sample rate. Used by the two-input "match.*" pair commands, whose library
// calls take the reference at its own rate and resample it onto the input's.
Audio load_pair_reference_audio(const CliArgs& args);

/// The de-interleaved channels of a stereo input.
struct StereoPlanes {
  std::vector<float> left;
  std::vector<float> right;
};

/// De-interleaves the cached stereo representation produced by main(). The
/// mono decode stays authoritative on the sample rate, which is what this
/// checks; a direct unit caller without a cache falls back to loading the file.
StereoPlanes load_stereo_planes(const CliArgs& args, const Audio& audio);

/// Returns the retained interleaved input for a channel-preserving handler.
/// The cache is borrowed from CliArgs and is valid only during the handler.
const std::vector<float>& cached_interleaved_audio(const CliArgs& args);

/// The one gain an integer write applies to a set of buffers so none of them is clamped.
/// @details A set is everything one command writes to be heard together: a single output, or the
///   parts of one output that are summed or compared (stems, components, split slices), which
///   share one gain so their relation survives. A finite peak past 1.0 sets the gain to 1/peak;
///   a peak of exactly 1.0 is not fitted and lands on the writer's top code. Every value a
///   command reports about the written files (levels, energies) is taken after this gain.
class OutputFit {
 public:
  OutputFit& include(const float* samples, size_t count) noexcept;
  OutputFit& include(const std::vector<float>& samples) noexcept {
    return include(samples.data(), samples.size());
  }
  OutputFit& include(const Audio& audio) noexcept { return include(audio.data(), audio.size()); }
  /// 1 when the set already fits, else 1/peak.
  float gain() const noexcept { return peak_ > 1.0f ? 1.0f / peak_ : 1.0f; }
  /// 0 when the set already fits, else the negative gain in dB; reported as output_gain_db.
  float gain_db() const noexcept { return peak_ > 1.0f ? -20.0f * std::log10(peak_) : 0.0f; }

 private:
  float peak_ = 0.0f;
};

/// Writes a mono WAV under @p fit.
void write_wav(const std::string& path, const float* samples, size_t count, int sample_rate,
               int bits, const OutputFit& fit);
void write_wav(const std::string& path, const Audio& audio, int bits, const OutputFit& fit);
/// Writes a processed pair as an interleaved stereo WAV under @p fit.
void write_stereo_wav(const std::string& path, const std::vector<float>& left,
                      const std::vector<float>& right, int sample_rate, int bits,
                      const OutputFit& fit);
void write_stereo_wav(const std::string& path, const Audio& left, const Audio& right,
                      int sample_rate, int bits, const OutputFit& fit);
/// Writes interleaved multichannel audio under @p fit.
void write_wav_multichannel(const std::string& path, const float* interleaved, size_t frames,
                            int channels, ChannelLayout layout, int sample_rate, int bits,
                            const OutputFit& fit);
/// Says on stderr, unless --quiet, that @p fit lowered the output; silent when it did not.
void note_output_fit(const CliArgs& args, const OutputFit& fit);

#ifdef SONARE_WITH_MASTERING
/// Writes a mastering result to the command's output under its own fit, and notes the fit.
/// @return The identity fit, with nothing written, when no output path was given.
OutputFit write_mastering_output(const CliArgs& args, const mastering::api::MonoAudioResult& result,
                                 int bits);
OutputFit write_mastering_output(const CliArgs& args,
                                 const mastering::api::StereoAudioResult& result, int bits);
/// Adds `unreconstructed_runs` when a declip stage ran; absent otherwise.
void append_unreconstructed_runs_json(JsonBuilder& json, const std::optional<std::size_t>& runs);
/// The same count as a text line; nothing when no declip stage ran.
void print_unreconstructed_runs_text(const std::optional<std::size_t>& runs);
#endif

int cmd_version(const CliArgs& args);
int cmd_doctor(const CliArgs& args);
int cmd_system_info(const CliArgs& args);
int cmd_frames_to_samples(const CliArgs& args, const Audio& audio);
int cmd_samples_to_frames(const CliArgs& args, const Audio& audio);
int cmd_power_to_db(const CliArgs& args, const Audio& audio);
int cmd_amplitude_to_db(const CliArgs& args, const Audio& audio);
int cmd_db_to_power(const CliArgs& args, const Audio& audio);
int cmd_db_to_amplitude(const CliArgs& args, const Audio& audio);
int cmd_frame_signal(const CliArgs& args, const Audio& audio);
int cmd_pad_center(const CliArgs& args, const Audio& audio);
int cmd_fix_length(const CliArgs& args, const Audio& audio);
int cmd_fix_frames(const CliArgs& args, const Audio& audio);
int cmd_peak_pick(const CliArgs& args, const Audio& audio);
int cmd_vector_normalize(const CliArgs& args, const Audio& audio);
int cmd_pcen(const CliArgs& args, const Audio& audio);
int cmd_info(const CliArgs& args, const Audio& audio);

int cmd_bpm(const CliArgs& args, const Audio& audio);
int cmd_key(const CliArgs& args, const Audio& audio);
int cmd_beats(const CliArgs& args, const Audio& audio);
int cmd_downbeats(const CliArgs& args, const Audio& audio);
int cmd_onsets(const CliArgs& args, const Audio& audio);
int cmd_chords(const CliArgs& args, const Audio& audio);
int cmd_sections(const CliArgs& args, const Audio& audio);
int cmd_timbre(const CliArgs& args, const Audio& audio);
int cmd_dynamics(const CliArgs& args, const Audio& audio);
int cmd_rhythm(const CliArgs& args, const Audio& audio);
int cmd_melody(const CliArgs& args, const Audio& audio);
int cmd_boundaries(const CliArgs& args, const Audio& audio);
int cmd_analyze(const CliArgs& args, const Audio& audio);

int cmd_pitch_shift(const CliArgs& args, const Audio& audio);
int cmd_time_stretch(const CliArgs& args, const Audio& audio);
int cmd_pitch_correct(const CliArgs& args, const Audio& audio);
int cmd_scale_quantize(const CliArgs& args, const Audio& audio);
int cmd_pitch_correct_timevarying(const CliArgs& args, const Audio& audio);
int cmd_note_move(const CliArgs& args, const Audio& audio);
int cmd_note_stretch(const CliArgs& args, const Audio& audio);
int cmd_polyphonic_notes(const CliArgs& args, const Audio& audio);
int cmd_polyphonic_render(const CliArgs& args, const Audio& audio);
int cmd_vocal_notes(const CliArgs& args, const Audio& audio);
// Both gates, because neither half alone answers the command: the reference
// melody comes from the arrangement library's SMF reader and the assignment rule
// from the pitch editor. A build missing either does not register it, which is
// what the arrangement-gated commands already do.
#if defined(SONARE_WITH_ARRANGEMENT) && defined(SONARE_WITH_PITCH_EDITOR)
int cmd_tune_to_midi(const CliArgs& args, const Audio& audio);
#endif
int cmd_voice_change(const CliArgs& args, const Audio& audio);
int cmd_voice_presets(const CliArgs& args, const Audio& audio);
int cmd_voice_preset(const CliArgs& args, const Audio& audio);
int cmd_voice_preset_validate(const CliArgs& args, const Audio& audio);
int cmd_hpss(const CliArgs& args, const Audio& audio);
int cmd_decompose_stems(const CliArgs& args, const Audio& audio);
int cmd_preemphasis(const CliArgs& args, const Audio& audio);
int cmd_deemphasis(const CliArgs& args, const Audio& audio);
int cmd_trim_silence(const CliArgs& args, const Audio& audio);
int cmd_split_silence(const CliArgs& args, const Audio& audio);

#ifdef SONARE_WITH_MASTERING
int cmd_mastering(const CliArgs& args, const Audio& audio);
int cmd_mastering_normalize_loudness(const CliArgs& args, const Audio& audio);
int cmd_mastering_processor(const CliArgs& args, const Audio& audio);
int cmd_eq(const CliArgs& args, const Audio& audio);
int cmd_mastering_processors(const CliArgs& args, const Audio& audio);
int cmd_mastering_pair_processors(const CliArgs& args, const Audio& audio);
int cmd_mastering_pair_analyses(const CliArgs& args, const Audio& audio);
int cmd_mastering_stereo_analyses(const CliArgs& args, const Audio& audio);
int cmd_mastering_pair_processor(const CliArgs& args, const Audio& audio);
int cmd_mastering_pair_analyze(const CliArgs& args, const Audio& audio);
int cmd_mastering_stereo_analyze(const CliArgs& args, const Audio& audio);
int cmd_mastering_suggest(const CliArgs& args, const Audio& audio);
int cmd_mastering_presets(const CliArgs& args, const Audio& audio);
int cmd_mastering_profile(const CliArgs& args, const Audio& audio);
int cmd_mastering_streaming(const CliArgs& args, const Audio& audio);
int cmd_repair(const CliArgs& args, const Audio& audio);
/// Rewrites one camelCase JSON key as snake_case; defined in sonare_cli_mastering.cpp.
std::string json_key_to_snake_case(const std::string& key);
/// Rewrites every object key under @p value as snake_case; defined in sonare_cli_mastering.cpp.
sonare::util::json::Value json_keys_to_snake_case(const sonare::util::json::Value& value);
/// Parses a `--params` list of `key=value` pairs; defined in sonare_cli_mastering.cpp.
std::vector<mastering::api::Param> parse_mastering_params(const std::string& text,
                                                          bool resolve_names = false,
                                                          const std::string& processor = {});
/// The refusal text for a `--params` list with an entry that is not `key=value`, or empty;
/// defined in sonare_cli_mastering_args.cpp.
std::string params_grammar_refusal(const std::string& text);
/// The refusal text for a `--params` list naming a key @p processor does not read, or empty;
/// the list must already satisfy @ref params_grammar_refusal. Defined in
/// sonare_cli_mastering_args.cpp.
std::string unknown_processor_params_refusal(const std::string& processor, const std::string& text);
/// The core's refusal of a `--params` list read as a chain document (unknown key, wrong type,
/// out-of-domain value), or empty; the list must already satisfy @ref params_grammar_refusal.
/// Defined in sonare_cli_mastering_args.cpp.
std::string chain_params_refusal(const std::string& text);
/// The refusal text for `mastering-suggest --params` and its named options, or empty.
std::string assistant_params_refusal(const CliArgs& args);
/// Parses a chain `--params` list through the core's chain document reader; defined in
/// sonare_cli_mastering_args.cpp.
std::vector<mastering::api::Param> parse_chain_params(const std::string& text);
/// Parses `repair --stages` into the stage names it lists, lower-cased; defined in
/// sonare_cli_mastering_args.cpp.
std::vector<std::string> parse_repair_stages(const std::string& text);

/// One `--platforms` entry, owning its name so the C array built from it can
/// borrow a stable pointer.
struct StreamingPlatformSpec {
  std::string name;
  float target_lufs = 0.0f;
  float ceiling_dbtp = 0.0f;
};

/// Reads a platform document, refusing it under "<subject>: "; an empty text selects
/// the built-in list. Defined in sonare_cli_mastering_args.cpp.
std::vector<StreamingPlatformSpec> parse_streaming_platforms(const std::string& text,
                                                             const std::string& subject);
#endif

#ifdef SONARE_WITH_MIXING
int cmd_mixing_presets(const CliArgs& args, const Audio& audio);
int cmd_mixing_preset(const CliArgs& args, const Audio& audio);
int cmd_mix(const CliArgs& args, const Audio& audio);
int cmd_mix_strip(const CliArgs& args, const Audio& audio);
#endif

#ifdef SONARE_WITH_MIXING_ASSISTANT
int cmd_suggest_mix(const CliArgs& args, const Audio& audio);
#endif

int cmd_mel(const CliArgs& args, const Audio& audio);
int cmd_chroma(const CliArgs& args, const Audio& audio);
int cmd_tonnetz(const CliArgs& args, const Audio& audio);
int cmd_spectral(const CliArgs& args, const Audio& audio);
int cmd_pitch(const CliArgs& args, const Audio& audio);
int cmd_tempogram(const CliArgs& args, const Audio& audio);
int cmd_plp(const CliArgs& args, const Audio& audio);
int cmd_cqt(const CliArgs& args, const Audio& audio);
int cmd_vqt(const CliArgs& args, const Audio& audio);
int cmd_mel_to_audio(const CliArgs& args, const Audio& audio);
int cmd_mfcc_to_audio(const CliArgs& args, const Audio& audio);
int cmd_acoustic(const CliArgs& args, const Audio& audio);
#ifdef SONARE_WITH_ACOUSTIC_SIM
int cmd_synthesize_rir(const CliArgs& args, const Audio& audio);
int cmd_estimate_room(const CliArgs& args, const Audio& audio);
int cmd_room_morph(const CliArgs& args, const Audio& audio);
#endif
int cmd_onset_strength(const CliArgs& args, const Audio& audio);
int cmd_fourier_tempogram(const CliArgs& args, const Audio& audio);
int cmd_tempogram_ratio(const CliArgs& args, const Audio& audio);
int cmd_nnls_chroma(const CliArgs& args, const Audio& audio);
int cmd_lufs(const CliArgs& args, const Audio& audio);
int cmd_meter(const CliArgs& args, const Audio& audio);
int cmd_clipping(const CliArgs& args, const Audio& audio);
int cmd_dynamic_range(const CliArgs& args, const Audio& audio);
int cmd_stereo(const CliArgs& args, const Audio& audio);
int cmd_phase(const CliArgs& args, const Audio& audio);

int cmd_normalize(const CliArgs& args, const Audio& audio);
#ifdef SONARE_WITH_MASTERING
int cmd_gain(const CliArgs& args, const Audio& audio);
#endif
int cmd_fade(const CliArgs& args, const Audio& audio);
int cmd_filter(const CliArgs& args, const Audio& audio);
int cmd_resample(const CliArgs& args, const Audio& audio);
int cmd_tone(const CliArgs& args, const Audio& audio);
int cmd_chirp(const CliArgs& args, const Audio& audio);
int cmd_clicks(const CliArgs& args, const Audio& audio);

#ifdef SONARE_WITH_ARRANGEMENT
int cmd_project(const CliArgs& args, const Audio& audio);
int cmd_midi_render(const CliArgs& args, const Audio& audio);
int cmd_transcribe(const CliArgs& args, const Audio& audio);
#endif

#ifdef SONARE_WITH_PLAYBACK
int cmd_playback(const CliArgs& args, const Audio& audio);
#endif
