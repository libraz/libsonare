#pragma once

#include <sonare/sonare_c.h>
#include <sonare/sonare_c_project.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "sonare_c_internal.h"

#if defined(SONARE_WITH_ARRANGEMENT)
#include "analysis/beat_analyzer.h"
#include "arrangement/edit_command.h"
#include "arrangement/edit_compiler.h"
#include "arrangement/edit_history.h"
#include "arrangement/edit_model.h"
#include "arrangement/edit_source.h"
#include "c_api/midi_fx_json.h"
#include "core/audio.h"
#include "engine/realtime_engine.h"
#include "midi/cc_map.h"
#include "midi/midi_fx.h"
#include "midi/program_map.h"
#include "midi/routing.h"
#include "midi/smf.h"
#include "midi/smf2.h"
#include "midi/synth/sf2_file.h"
#include "midi/ump.h"
#include "mir/grid_snap.h"
#include "mir/tempo_estimator_bridge.h"
#include "mir/warp.h"
#include "rt/command.h"
#include "serialize/project_serializer.h"
#include "transport/tempo_map.h"
#include "util/constants.h"
#include "util/json.h"
#include "util/numeric_validation.h"
#include "util/resource_limits.h"
#endif

using namespace sonare_c_detail;

#if defined(SONARE_WITH_ARRANGEMENT)

namespace arr = sonare::arrangement;
namespace json = sonare::util::json;

/// Converts a model patch to the C descriptor, borrowing keys from the model.
SonareSynthPatch project_synth_patch(const arr::DestinationSynthInstrument& model,
                                     std::vector<SonareSynthEngineParam>& params);

// Pin the C track-kind ordinals to the C++ enum so a reorder is caught.
static_assert(static_cast<int>(arr::Track::Kind::kAudio) == SONARE_TRACK_AUDIO,
              "SonareProjectTrackKind audio ordinal drift");
static_assert(static_cast<int>(arr::Track::Kind::kMidi) == SONARE_TRACK_MIDI,
              "SonareProjectTrackKind midi ordinal drift");
static_assert(static_cast<int>(arr::Track::Kind::kAux) == SONARE_TRACK_AUX,
              "SonareProjectTrackKind aux ordinal drift");

struct SonareProject {
  arr::EditHistory history;
  arr::AudioContentStore audio;
  std::vector<arr::Diagnostic> last_bounce_diagnostics;
  bool last_bounce_has_timeline = false;
  /// Loaded fonts shared by the project's SF2 players. No URI names the default font.
  std::map<std::optional<std::string>, std::shared_ptr<const sonare::midi::synth::Sf2File>>
      sound_fonts;

  std::shared_ptr<const sonare::midi::synth::Sf2File> sound_font(
      const std::optional<std::string>& uri = std::nullopt) const {
    const auto found = sound_fonts.find(uri);
    return found == sound_fonts.end() ? nullptr : found->second;
  }
};

// Compound public removals keep decoded PCM outside the arrangement model.
// These helpers pair source-registry GC with AudioContentStore ownership so
// RemoveClip and RemoveTrack can use one undoable transaction.
arr::EditCommandPtr sonare_project_make_remove_audio_content_command(
    arr::AudioContentStore* store, std::vector<arr::SourceId> source_ids);
arr::EditCommandPtr sonare_project_make_store_audio_content_command(
    arr::AudioContentStore* store, std::map<arr::SourceId, arr::AudioSourceSamples> contents);
std::vector<arr::SourceId> sonare_project_collect_orphaned_sources_for_track(
    const arr::Project& project, arr::TrackId removed_track_id);

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif

namespace {

/// Deinterleaves an interleaved float buffer into per-channel vectors.
std::vector<std::vector<float>> deinterleave(const float* interleaved, int64_t frames,
                                             int channels) {
  std::vector<std::vector<float>> out(static_cast<size_t>(channels),
                                      std::vector<float>(static_cast<size_t>(frames), 0.0f));
  for (int64_t frame = 0; frame < frames; ++frame) {
    for (int ch = 0; ch < channels; ++ch) {
      out[static_cast<size_t>(ch)][static_cast<size_t>(frame)] = interleaved[frame * channels + ch];
    }
  }
  return out;
}

bool finite_non_negative(double value) noexcept { return std::isfinite(value) && value >= 0.0; }

bool finite_positive(double value) noexcept { return std::isfinite(value) && value > 0.0; }

/// True for the entity id the arrangement reserves as its exhausted-counter
/// sentinel. `allocate_entity_id` never hands it out and the project
/// deserializer rejects it for every entity kind, so a setter that accepted it
/// from a caller would build a project that serializes but can never be loaded
/// back. Id 0 is reserved too, but it carries a per-API meaning (allocate a new
/// id / no reference), so callers test for it separately.
bool reserved_entity_id(uint32_t id) noexcept { return id == std::numeric_limits<uint32_t>::max(); }

bool valid_u7(uint8_t value) noexcept { return value <= 127; }

bool valid_nibble(uint8_t value) noexcept { return value <= 15; }

void rollback_to_depth(SonareProject* project, size_t undo_depth) {
  if (project == nullptr) return;
  while (project->history.undo_depth() > undo_depth) {
    if (!project->history.undo()) break;
  }
}

SonareMidiEventPod pod_from_ump(double ppq, const sonare::midi::Ump& ump) {
  SonareMidiEventPod out{};
  out.ppq = ppq;
  out.word0 = ump.words[0];
  out.word1 = ump.words[1];
  return out;
}

void fill_compile_result_from_diagnostics(const std::vector<arr::Diagnostic>& diagnostics,
                                          bool has_timeline, SonareProjectCompileResult* out) {
  if (out == nullptr) return;
  StagedOutput<SonareProjectCompileResult, sonare_free_project_compile_result> staged;
  staged->has_timeline = has_timeline ? 1 : 0;
  if (!diagnostics.empty()) {
    const size_t count = diagnostics.size();
    staged->diagnostics = new SonareProjectDiagnostic[count];
    std::string joined;
    for (size_t i = 0; i < count; ++i) {
      const arr::Diagnostic& diagnostic = diagnostics[i];
      staged->diagnostics[i] = {static_cast<uint32_t>(diagnostic.code),
                                static_cast<uint32_t>(diagnostic.severity), diagnostic.target_id};
      if (i > 0) joined += '\n';
      std::string message = diagnostic.message;
      std::replace(message.begin(), message.end(), '\n', ' ');
      std::replace(message.begin(), message.end(), '\r', ' ');
      joined += message;
    }
    staged->messages = copy_string(joined);
    staged->diagnostic_count = count;
  }
  staged.publish(out);
}

bool valid_midi_event_pod(const SonareMidiEventPod& event) noexcept {
  if (!sonare::transport::valid_public_ppq(event.ppq)) return false;
  const uint8_t mt = static_cast<uint8_t>((event.word0 >> 28u) & 0x0Fu);
  if (mt != static_cast<uint8_t>(sonare::midi::UmpMessageType::kMidi1ChannelVoice) &&
      mt != static_cast<uint8_t>(sonare::midi::UmpMessageType::kMidi2ChannelVoice)) {
    return false;
  }
  return true;
}

const arr::EditClip* find_midi_clip(const SonareProject* project, uint32_t clip_id) {
  if (project == nullptr || clip_id == 0) return nullptr;
  const arr::EditClip* clip = project->history.project().find_clip(clip_id);
  if (clip == nullptr) return nullptr;
  const arr::ClipSource* source = project->history.project().find_source(clip->source_id);
  if (source == nullptr || arr::source_kind(*source) != arr::SourceKind::kMidi) return nullptr;
  return clip;
}

arr::MidiClipEvent event_from_ump(double ppq, const sonare::midi::Ump& ump) {
  arr::MidiClipEvent event;
  event.ppq = ppq;
  event.word0 = ump.words[0];
  event.word1 = ump.words[1];
  event.sysex_handle = ump.sysex_handle;
  return event;
}

bool is_bank_or_program_event_for(const arr::MidiClipEvent& event, uint8_t group,
                                  uint8_t channel) noexcept {
  if (event.ppq != 0.0) return false;
  sonare::midi::Ump ump;
  ump.words[0] = event.word0;
  ump.words[1] = event.word1;
  ump.word_count = sonare::midi::ump_word_count_for_word0(event.word0);
  ump.group = static_cast<uint8_t>((event.word0 >> 24u) & 0x0Fu);
  if (ump.group != group || ump.channel() != channel) return false;
  if (ump.message_type() != sonare::midi::UmpMessageType::kMidi1ChannelVoice) return false;
  const uint8_t status = ump.status_nibble();
  if (status == static_cast<uint8_t>(sonare::midi::UmpStatus::kProgramChange)) return true;
  if (status != static_cast<uint8_t>(sonare::midi::UmpStatus::kControlChange)) return false;
  const uint8_t cc = ump.note_number();
  return cc == 0 || cc == 32;
}

/// Applies @p chain to @p events and writes the canonically ordered result to
/// @p transformed. When @p source_index is non-null it receives one entry per
/// transformed event: the index of the input event that event derives from.
/// Every entry is non-negative -- the only writer fills each chunk with its own
/// input's ordinal and the permutation sort merely reorders, so there is no
/// path that produces an unattributed event. Building the map narrows the
/// drain to one input per chunk so each output can be attributed, which is
/// output-identical to the wide-chunk drain because the ordinal base is passed
/// explicitly either way.
bool apply_midi_fx_to_events(const arr::MidiClipEventList& events, sonare::midi::MidiFxChain* chain,
                             arr::MidiClipEventList* transformed,
                             std::vector<int32_t>* source_index = nullptr) {
  if (chain == nullptr || transformed == nullptr) return false;
  std::vector<sonare::midi::MidiEvent> in;
  in.reserve(events.size());
  for (const arr::MidiClipEvent& event : events) {
    sonare::midi::MidiEvent midi_event;
    if (!sonare::transport::valid_public_ppq(event.ppq) ||
        !sonare::numeric::checked_round_cast(
            event.ppq * static_cast<double>(sonare::midi::kMidiFxPpqScale),
            &midi_event.render_frame)) {
      return false;
    }
    midi_event.ump.words[0] = event.word0;
    midi_event.ump.words[1] = event.word1;
    midi_event.ump.word_count = sonare::midi::ump_word_count_for_word0(event.word0);
    midi_event.ump.group = static_cast<uint8_t>((event.word0 >> 24u) & 0x0Fu);
    midi_event.ump.sysex_handle = event.sysex_handle;
    in.push_back(midi_event);
  }
  // The chain pairs note-offs with earlier note-ons, so it needs chronological input
  // whatever order the events are stored in; provenance maps back to stored indices.
  std::vector<size_t> stored_index(in.size());
  for (size_t i = 0; i < stored_index.size(); ++i) stored_index[i] = i;
  std::stable_sort(stored_index.begin(), stored_index.end(), [&in](size_t a, size_t b) {
    return sonare::midi::render_event_before(in[a], in[b]);
  });
  {
    std::vector<sonare::midi::MidiEvent> ordered;
    ordered.reserve(in.size());
    for (const size_t index : stored_index) ordered.push_back(in[index]);
    in.swap(ordered);
  }
  // A single input can expand to at most 8 chord notes * 16 arpeggiator
  // steps * an on/off pair. Drain at most two inputs per fixed RT buffer, then
  // append into a control-thread vector. The ordinal base preserves humanize
  // determinism as if the entire clip had been processed in one call.
  constexpr size_t kMaxOutputPerInput =
      sonare::midi::ChordConfig::kMaxChordNotes * sonare::midi::ArpeggiatorConfig::kMaxArpSteps * 2;
  constexpr size_t kInputsPerChunk = sonare::midi::MidiFxBuffer::kCapacity / kMaxOutputPerInput;
  static_assert(kInputsPerChunk > 0);

  // One input per chunk when the caller wants provenance: every event a chunk
  // emits is then causally the expansion of that single input, which is what
  // makes the map meaningful. Chord and arpeggiator fan-out therefore lands
  // several outputs on the same source index.
  const size_t inputs_per_chunk = source_index != nullptr ? size_t{1} : kInputsPerChunk;

  chain->reset();
  std::vector<sonare::midi::MidiEvent> baked;
  baked.reserve(in.size());
  std::vector<int32_t> baked_source;
  if (source_index != nullptr) baked_source.reserve(in.size());
  sonare::midi::MidiFxBuffer chunk;
  for (size_t offset = 0; offset < in.size(); offset += inputs_per_chunk) {
    const size_t count = std::min(inputs_per_chunk, in.size() - offset);
    chain->process_chunk(in.data() + offset, count, offset, &chunk);
    if (chain->overflow_count() != 0) return false;
    baked.insert(baked.end(), chunk.events.begin(), chunk.events.begin() + chunk.size);
    if (source_index != nullptr) {
      baked_source.insert(baked_source.end(), chunk.size,
                          static_cast<int32_t>(stored_index[offset]));
    }
  }

  if (source_index == nullptr) {
    sonare::midi::sort_render_events_stable(baked);
  } else {
    // Permutation sort so the provenance array follows the events through the
    // same stable ordering the plain path applies in place.
    std::vector<size_t> order(baked.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&baked](size_t a, size_t b) {
      return sonare::midi::render_event_before(baked[a], baked[b]);
    });
    std::vector<sonare::midi::MidiEvent> sorted_baked;
    sorted_baked.reserve(baked.size());
    source_index->clear();
    source_index->reserve(baked.size());
    for (const size_t index : order) {
      sorted_baked.push_back(baked[index]);
      source_index->push_back(baked_source[index]);
    }
    baked.swap(sorted_baked);
  }

  transformed->clear();
  transformed->reserve(baked.size());
  for (const sonare::midi::MidiEvent& midi_event : baked) {
    arr::MidiClipEvent event;
    event.ppq = static_cast<double>(midi_event.render_frame) /
                static_cast<double>(sonare::midi::kMidiFxPpqScale);
    event.word0 = midi_event.ump.words[0];
    event.word1 = midi_event.ump.words[1];
    event.sysex_handle = midi_event.ump.sysex_handle;
    transformed->push_back(event);
  }
  return true;
}

sonare::midi::SysExHandle remap_sysex_handle(
    const arr::MidiContentStore& midi, uint32_t source_handle,
    sonare::midi::SysExStore* export_store,
    std::map<uint32_t, sonare::midi::SysExHandle>* exported_handles) {
  if (source_handle == 0 || export_store == nullptr || exported_handles == nullptr) return 0;
  const auto existing = exported_handles->find(source_handle);
  if (existing != exported_handles->end()) return existing->second;
  const auto payload = midi.sysex_payloads.find(source_handle);
  if (payload == midi.sysex_payloads.end()) return 0;
  const sonare::midi::SysExHandle exported = export_store->add(payload->second);
  if (exported != 0) (*exported_handles)[source_handle] = exported;
  return exported;
}

void fill_ump_from_arr_event(const arr::MidiClipEvent& event, const arr::MidiContentStore& midi,
                             sonare::midi::SysExStore* export_store,
                             std::map<uint32_t, sonare::midi::SysExHandle>* exported_handles,
                             sonare::midi::Ump* out) {
  out->words[0] = event.word0;
  out->words[1] = event.word1;
  out->word_count = sonare::midi::ump_word_count_for_word0(event.word0);
  out->group = static_cast<uint8_t>((event.word0 >> 24u) & 0x0Fu);
  const sonare::midi::SysExHandle sysex =
      remap_sysex_handle(midi, event.sysex_handle, export_store, exported_handles);
  out->sysex_handle = sysex;
}

// Bound offline loop expansion independently of the audio-sample buffer cap.
// One million UMP events is already tens of MiB in the intermediate vectors and
// is large enough for practical project export while preventing a tiny loop
// length from turning one accepted event into an unbounded allocation.
inline constexpr size_t kMaxProjectMidiExportEvents = sonare::resource::kMaxProjectMidiExportEvents;
inline constexpr size_t kMaxMidiExportLoopIterations =
    sonare::resource::kMaxMidiExportLoopIterations;

uint32_t note_identity_key(const sonare::midi::Ump& ump) {
  return (static_cast<uint32_t>(ump.group) << 16) | (static_cast<uint32_t>(ump.channel()) << 8) |
         ump.note_number();
}

// Identity of the note a source event releases, or false when it is not a note-off.
bool source_note_off_key(const arr::MidiClipEvent& event, uint32_t* key) {
  sonare::midi::Ump ump;
  ump.words[0] = event.word0;
  ump.word_count = sonare::midi::ump_word_count_for_word0(event.word0);
  ump.group = static_cast<uint8_t>((event.word0 >> 24u) & 0x0Fu);
  if (!ump.is_note_off() || ump.note_number() >= 128) return false;
  *key = note_identity_key(ump);
  return true;
}

// The clip window is half-open, so a note-off at or past a cut (a loop boundary
// or the clip end) is dropped. Close each note still sounding at a cut whose
// note-off was dropped that way (`windowed_off_keys`) with a note-off there, so a
// note running to the end of its clip exports as a matched pair. A note-on that
// never had a note-off stays unmatched.
void release_notes_at_cuts(const arr::EditClip& clip, double clip_end, bool looping,
                           size_t loop_iterations, const std::set<uint32_t>& windowed_off_keys,
                           sonare::midi::MidiClip* clip_out) {
  std::vector<double> cuts;
  if (looping) {
    for (size_t k = 1; k < loop_iterations; ++k) {
      const double boundary = clip.start_ppq + static_cast<double>(k) * clip.loop_length_ppq;
      if (!(boundary < clip_end)) break;
      cuts.push_back(boundary);
    }
  }
  cuts.push_back(clip_end);

  struct Sounding {
    sonare::midi::Ump on;
    int count = 0;
  };
  std::map<uint32_t, Sounding> open;
  const auto key = note_identity_key;
  std::vector<sonare::midi::MidiClipEvent> released;
  const auto release = [&](double ppq) {
    for (auto& entry : open) {
      if (windowed_off_keys.count(entry.first) == 0) continue;
      const sonare::midi::Ump& on = entry.second.on;
      const bool midi2 = on.message_type() == sonare::midi::UmpMessageType::kMidi2ChannelVoice;
      for (int i = 0; i < entry.second.count; ++i) {
        sonare::midi::MidiClipEvent off;
        off.ppq = ppq;
        off.ump =
            midi2 ? sonare::midi::make_midi2_note_off(on.group, on.channel(), on.note_number(), 0)
                  : sonare::midi::make_midi1_note_off(on.group, on.channel(), on.note_number(), 0);
        released.push_back(off);
      }
    }
    open.clear();
  };

  size_t cut = 0;
  for (const sonare::midi::MidiClipEvent& event : clip_out->events()) {
    while (cut < cuts.size() && event.ppq >= cuts[cut]) release(cuts[cut++]);
    if (event.ump.group >= 16 || event.ump.note_number() >= 128) continue;
    if (event.ump.is_note_on()) {
      Sounding& slot = open[key(event.ump)];
      slot.on = event.ump;
      ++slot.count;
    } else if (event.ump.is_note_off()) {
      const auto it = open.find(key(event.ump));
      if (it != open.end() && it->second.count > 0 && --it->second.count == 0) open.erase(it);
    }
  }
  while (cut < cuts.size()) release(cuts[cut++]);
  if (released.empty()) return;
  for (const sonare::midi::MidiClipEvent& off : released) clip_out->add_event(off);
  clip_out->sort_stable();
}

SonareError make_smf_clip_from_events(
    const arr::EditClip& clip, const arr::MidiClipEventList& events,
    const arr::MidiContentStore& midi, sonare::midi::SysExStore* export_store,
    std::map<uint32_t, sonare::midi::SysExHandle>* exported_handles, size_t max_output_events,
    sonare::midi::MidiClip* out) {
  *out = {};
  const auto refuse_clip = [&clip](SonareError code, const char* what) {
    return refuse_with(code, "MIDI clip " + std::to_string(clip.id) + " " + what);
  };
  if (!std::isfinite(clip.start_ppq) || !std::isfinite(clip.length_ppq) ||
      !std::isfinite(clip.source_offset_ppq) || clip.start_ppq < 0.0 || clip.length_ppq <= 0.0 ||
      clip.source_offset_ppq < 0.0) {
    return refuse_clip(SONARE_ERROR_INVALID_FORMAT, "has a non-finite or negative placement");
  }
  if (clip.loop_mode == arr::LoopMode::kLoop &&
      (!std::isfinite(clip.loop_length_ppq) || clip.loop_length_ppq < 0.0)) {
    return refuse_clip(SONARE_ERROR_INVALID_FORMAT, "has a non-finite or negative loop length");
  }
  const double clip_end = clip.end_ppq();
  if (!std::isfinite(clip_end) || !(clip_end > clip.start_ppq)) {
    return refuse_clip(SONARE_ERROR_INVALID_FORMAT, "does not end after its start");
  }

  const bool looping = clip.loop_mode == arr::LoopMode::kLoop && clip.loop_length_ppq > 0.0;
  size_t loop_iterations = 1;
  if (looping) {
    if (!sonare::numeric::checked_ceil_ratio(clip.length_ppq, clip.loop_length_ppq,
                                             kMaxMidiExportLoopIterations, &loop_iterations) ||
        loop_iterations == 0) {
      return refuse_clip(SONARE_ERROR_INVALID_STATE, "loops more often than MIDI export allows");
    }
  }

  size_t eligible_events = 0;
  for (const arr::MidiClipEvent& event : events) {
    if (!std::isfinite(event.ppq) || event.ppq < clip.source_offset_ppq) continue;
    const double rebased = event.ppq - clip.source_offset_ppq;
    if (!std::isfinite(rebased))
      return refuse_clip(SONARE_ERROR_INVALID_FORMAT,
                         "holds an event whose source-relative position is not finite");
    if ((looping && rebased < clip.loop_length_ppq) || (!looping && rebased < clip.length_ppq)) {
      ++eligible_events;
    }
  }
  size_t projected_events = 0;
  if (!sonare::numeric::checked_size_product(eligible_events, loop_iterations, max_output_events,
                                             &projected_events)) {
    return refuse_clip(SONARE_ERROR_INVALID_STATE,
                       "expands to more events than MIDI export allows");
  }

  std::vector<sonare::midi::MidiClipEvent> expanded;
  expanded.reserve(projected_events);
  std::set<uint32_t> windowed_off_keys;
  const auto note_windowed_off = [&windowed_off_keys](const arr::MidiClipEvent& event) {
    uint32_t key = 0;
    if (source_note_off_key(event, &key)) windowed_off_keys.insert(key);
  };
  for (const arr::MidiClipEvent& event : events) {
    if (!std::isfinite(event.ppq) || event.ppq < clip.source_offset_ppq) continue;
    const double rebased = event.ppq - clip.source_offset_ppq;
    if (looping) {
      if (rebased >= clip.loop_length_ppq) {
        note_windowed_off(event);
        continue;
      }
      double previous_loop_start = 0.0;
      double previous_event_ppq = 0.0;
      bool have_previous = false;
      for (size_t iteration = 0; iteration < loop_iterations; ++iteration) {
        const long double loop_start_wide =
            static_cast<long double>(clip.start_ppq) +
            static_cast<long double>(iteration) * static_cast<long double>(clip.loop_length_ppq);
        const double loop_start = static_cast<double>(loop_start_wide);
        if (!std::isfinite(loop_start) || (have_previous && !(loop_start > previous_loop_start))) {
          return refuse_clip(SONARE_ERROR_INVALID_FORMAT,
                             "has a loop start that is not representable");
        }
        if (loop_start >= clip_end) break;
        const double ppq = loop_start + rebased;
        if (!std::isfinite(ppq) || (have_previous && !(ppq > previous_event_ppq))) {
          return refuse_clip(SONARE_ERROR_INVALID_FORMAT,
                             "has a looped event position that is not representable");
        }
        previous_loop_start = loop_start;
        previous_event_ppq = ppq;
        have_previous = true;
        if (ppq >= clip_end) {
          note_windowed_off(event);
          continue;
        }
        sonare::midi::MidiClipEvent out_event;
        out_event.ppq = ppq;
        fill_ump_from_arr_event(event, midi, export_store, exported_handles, &out_event.ump);
        expanded.push_back(out_event);
      }
    } else {
      if (rebased >= clip.length_ppq) {
        note_windowed_off(event);
        continue;
      }
      const double ppq = clip.start_ppq + rebased;
      if (!std::isfinite(ppq) || ppq < clip.start_ppq)
        return refuse_clip(SONARE_ERROR_INVALID_FORMAT,
                           "holds an event that cannot be placed after the clip start");
      sonare::midi::MidiClipEvent out_event;
      out_event.ppq = ppq;
      fill_ump_from_arr_event(event, midi, export_store, exported_handles, &out_event.ump);
      expanded.push_back(out_event);
    }
  }
  out->set_events(std::move(expanded));
  // Before the sort, as SMF and Clip File export do: a note at or below one tick has no length.
  uint32_t dropped_events = 0;
  sonare::midi::drop_zero_length_notes(out, &dropped_events, sonare::midi::kDefaultTicksPerQuarter);
  out->sort_stable();
  release_notes_at_cuts(clip, clip_end, looping, loop_iterations, windowed_off_keys, out);
  return SONARE_OK;
}

/// Builds a TempoMap from the project's tempo / time-signature segments (or a
/// 120 BPM / 4-4 default when the project carries none) for grid snapping.
void fill_project_tempo_map(const arr::Project& project, sonare::transport::TempoMap* map) {
  if (map == nullptr) return;
  map->prepare(project.sample_rate());
  std::vector<sonare::transport::TempoSegment> tempo = project.tempo_segments();
  if (tempo.empty()) tempo.push_back({0.0, sonare::constants::kDefaultBpm, 0.0});
  std::vector<sonare::transport::TimeSignatureSegment> sigs = project.time_signatures();
  if (sigs.empty()) sigs.push_back({0.0, {4, 4}});
  map->set_segments(std::move(tempo));
  map->set_time_signatures(std::move(sigs));
}

// Replays an import's already-built commands against value copies of the live
// project and MIDI store, then exercises the complete persistence boundary.
// Commands are intentionally applied by reference: Add commands and SetMarker
// retain the ids allocated during this first replay, so the exact same command
// objects can be moved into the live history transaction after the preflight.
// project_from_json is the aggregate resource gate for parser nodes, array
// entities, decoded strings, and decoded sidecar/SysEx payload bytes; the
// non-throwing encoder form keeps the encoder side bounded as well, and reports
// an over-budget document as a rejected import instead of letting it surface as
// a project-state error.
bool imported_midi_persistence_preflight(const arr::Project& project,
                                         const arr::MidiContentStore& midi,
                                         const std::vector<arr::EditCommandPtr>& commands) {
  arr::Project candidate_project = project;
  arr::MidiContentStore candidate_midi = midi;
  for (const auto& command : commands) {
    if (command == nullptr || !command->apply(candidate_project, candidate_midi)) return false;
  }

  std::string serialized;
  if (!sonare::serialize::try_project_to_json(candidate_project, candidate_midi, &serialized)) {
    return false;
  }
  const sonare::serialize::DeserializeResult decoded =
      sonare::serialize::project_from_json(serialized);
  if (!decoded.ok() || !decoded.project.has_value()) return false;

  std::string reserialized;
  if (!sonare::serialize::try_project_to_json(*decoded.project, decoded.midi, &reserialized)) {
    return false;
  }
  return serialized == reserialized;
}

// Installs a normalized imported MIDI file (tempo / time-signature / markers +
// one track+clip per imported clip) into the project as a single undoable
// transaction. Shared by the SMF (MIDI 1.0) and MIDI Clip File (SMF2) importers;
// `markers` may be empty (SMF2 carries none). On failure the history is rolled
// back to its prior depth. `out_first_clip_id` (optional) receives the first
// added clip id.
SonareError install_imported_midi(
    SonareProject* project, const std::vector<sonare::transport::TempoSegment>& tempos,
    const std::vector<sonare::transport::TimeSignatureSegment>& sigs,
    const std::vector<sonare::midi::SmfMarker>& markers,
    const std::vector<sonare::midi::MidiClip>& clips, const std::vector<std::string>& clip_names,
    const std::vector<double>& clip_lengths_ppq, const sonare::midi::SysExStore& sysex_store,
    uint32_t* out_first_clip_id, const std::string& sequence_name = "") {
  const size_t rollback_depth = project->history.undo_depth();
  // The conductor-track song title (if any) becomes the name of the first track
  // that has no name of its own, so it is not lost when flattening to clips.
  bool sequence_name_used = sequence_name.empty();

  std::vector<arr::EditCommandPtr> commands;
  commands.reserve(2 + markers.size() + clips.size() * 4);

  // The file's tempo and meter maps replace the project's; an empty meter map clears it.
  commands.push_back(std::make_unique<arr::SetTempoSegment>(tempos));
  commands.push_back(std::make_unique<arr::SetTimeSignatureSegment>(sigs));
  uint32_t next_marker_id = project->history.project().next_marker_id();
  for (const auto& marker : markers) {
    if (next_marker_id == std::numeric_limits<uint32_t>::max()) {
      return refuse_with(SONARE_ERROR_INVALID_STATE, "the project has no marker id left to assign");
    }
    commands.push_back(std::make_unique<arr::SetMarker>(next_marker_id, marker.ppq, marker.text,
                                                        static_cast<uint8_t>(marker.kind),
                                                        marker.key_fifths, marker.key_minor));
    ++next_marker_id;
  }

  uint32_t first_clip = 0;
  arr::SourceId next_source_id = project->history.project().next_source_id();
  arr::TrackId next_track_id = project->history.project().next_track_id();
  arr::ClipId next_clip_id = project->history.project().next_clip_id();
  uint32_t next_sysex_handle = 1;
  for (const auto& [handle, payload] : project->history.midi_content().sysex_payloads) {
    (void)payload;
    if (handle == std::numeric_limits<uint32_t>::max()) {
      return refuse_with(SONARE_ERROR_INVALID_STATE,
                         "the project has no SysEx handle left to assign");
    }
    next_sysex_handle = std::max(next_sysex_handle, handle + 1);
  }
  std::map<uint32_t, uint32_t> imported_sysex_handles;
  for (size_t clip_index = 0; clip_index < clips.size(); ++clip_index) {
    const sonare::midi::MidiClip& src = clips[clip_index];

    constexpr uint32_t kReservedId = std::numeric_limits<uint32_t>::max();
    if (next_source_id == 0 || next_source_id == kReservedId || next_track_id == 0 ||
        next_track_id == kReservedId || next_clip_id == 0 || next_clip_id == kReservedId) {
      return refuse_with(SONARE_ERROR_INVALID_STATE,
                         "the project has no source, track or clip id left to assign");
    }
    const arr::SourceId source_id = next_source_id++;
    const arr::TrackId track_id = next_track_id++;
    const arr::ClipId clip_id = next_clip_id++;

    arr::MidiSourceRef source_ref;
    auto attach = std::make_unique<arr::AttachMidiSource>(source_ref);
    attach->reseed_id(source_id);
    commands.push_back(std::move(attach));

    arr::Track track;
    track.kind = arr::Track::Kind::kMidi;
    if (clip_index < clip_names.size() && !clip_names[clip_index].empty()) {
      track.name = clip_names[clip_index];
    } else if (!sequence_name_used) {
      track.name = sequence_name;
      sequence_name_used = true;
    } else {
      track.name = "midi";
    }
    auto add_track = std::make_unique<arr::AddTrack>(std::move(track));
    add_track->reseed_id(track_id);
    commands.push_back(std::move(add_track));

    double length_ppq = clip_index < clip_lengths_ppq.size() ? clip_lengths_ppq[clip_index] : 0.0;
    double max_event_ppq = 0.0;
    bool has_events = false;
    for (const auto& event : src.events()) {
      has_events = true;
      if (event.ppq > max_event_ppq) max_event_ppq = event.ppq;
    }
    // The edit compiler keeps clip events on the half-open window [0, length_ppq)
    // and drops anything at or past the end tick. A standard SMF places the final
    // note-off exactly on the EndOfTrack tick, which equals the imported clip
    // length, so without this nudge that closing note-off would be discarded and
    // the note left hanging when the clip is bounced through an instrument. Extend
    // the clip just past the last event so a boundary event survives; nextafter
    // keeps the timing numerically indistinguishable from the original tick.
    // Normalize an empty/tick-0 clip before boundary handling. Otherwise an
    // EOT at tick 0 would be nudged to the smallest subnormal and serialize as
    // an effectively zero-length clip. Positive boundary endpoints retain the
    // closure nudge, directed explicitly toward +infinity.
    if (length_ppq <= 0.0) length_ppq = 1.0;
    if (has_events && max_event_ppq > 0.0 && max_event_ppq >= length_ppq) {
      length_ppq = std::nextafter(max_event_ppq, std::numeric_limits<double>::infinity());
    }

    arr::EditClip clip;
    clip.track_id = track_id;
    clip.source_id = source_id;
    clip.start_ppq = 0.0;
    clip.length_ppq = length_ppq;
    clip.gain = 1.0f;
    auto add_clip = std::make_unique<arr::AddClip>(clip);
    add_clip->reseed_id(clip_id);
    commands.push_back(std::move(add_clip));
    if (first_clip == 0) first_clip = clip_id;

    arr::MidiClipEventList list;
    std::map<uint32_t, std::vector<uint8_t>> clip_sysex_payloads;
    list.reserve(src.events().size());
    for (const auto& event : src.events()) {
      arr::MidiClipEvent out_event;
      out_event.ppq = event.ppq;
      out_event.word0 = event.ump.words[0];
      out_event.word1 = event.ump.words[1];
      if (event.ump.sysex_handle != 0) {
        if (next_sysex_handle == std::numeric_limits<uint32_t>::max() &&
            imported_sysex_handles.find(event.ump.sysex_handle) == imported_sysex_handles.end()) {
          return refuse_with(SONARE_ERROR_INVALID_STATE,
                             "the project has no SysEx handle left to assign");
        }
        auto [it, inserted] =
            imported_sysex_handles.emplace(event.ump.sysex_handle, next_sysex_handle);
        if (inserted) ++next_sysex_handle;
        out_event.sysex_handle = it->second;
        const std::vector<uint8_t>* payload = sysex_store.lookup(event.ump.sysex_handle);
        if (payload != nullptr) {
          clip_sysex_payloads[out_event.sysex_handle] = *payload;
        }
      }
      list.push_back(out_event);
    }
    commands.push_back(std::make_unique<arr::ReplaceMidiClipEvents>(
        clip_id, std::move(list), std::move(clip_sysex_payloads)));
  }
  if (!imported_midi_persistence_preflight(project->history.project(),
                                           project->history.midi_content(), commands)) {
    return refuse_with(SONARE_ERROR_INVALID_FORMAT,
                       "the imported MIDI cannot be persisted in a project document");
  }
  if (!project->history.apply_transaction(std::move(commands))) {
    rollback_to_depth(project, rollback_depth);
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the MIDI import edit was not applied");
  }
  if (out_first_clip_id) *out_first_clip_id = first_clip;
  return SONARE_OK;
}

}  // namespace

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#endif  // SONARE_WITH_ARRANGEMENT
