#include <algorithm>
#include <array>
#include <set>
#include <string>

#include "arrangement/edit_command_internal.h"
#include "arrangement/relink_source.h"
#include "arrangement/vocal_edit_sidecar.h"
#include "c_api/ppq_domains.h"
#include "c_api/project_input_domains.h"
#include "c_api/project_internal.h"
#include "serialize/serialized_enum_bounds.h"
#include "util/constants.h"
#include "util/parameter_checks.h"

namespace util = sonare::util;

SonareError sonare_project_fade_curve_from_name(const char* name, uint32_t* out_curve) {
  SONARE_C_API_ENTRY;
  if (out_curve != nullptr) *out_curve = 0;
  SONARE_C_REQUIRE_NONNULL(name);
  SONARE_C_REQUIRE_NONNULL(out_curve);
  SONARE_C_TRY
  sonare::arrangement::FadeCurve curve{};
  if (!sonare::serialize::serialized_enum_from_name(name, &curve)) {
    return run_validation([] {
      util::check::refuse(
          "name", "must be one of " +
                      sonare::serialize::serialized_enum_choices<sonare::arrangement::FadeCurve>());
    });
  }
  *out_curve = static_cast<uint32_t>(curve);
  return SONARE_OK;
  SONARE_C_CATCH
}

#if defined(SONARE_WITH_ARRANGEMENT)

// Pin the C fade-curve / loop-mode / overlap ordinals to their C++ enums so
// reordering a C++ enum is caught at compile time (these flat-POD ordinals are
// part of the project ABI).
static_assert(static_cast<int>(arr::FadeCurve::kLinear) == SONARE_FADE_CURVE_LINEAR,
              "SonareProjectFadeCurve linear ordinal drift");
static_assert(static_cast<int>(arr::FadeCurve::kEqualPower) == SONARE_FADE_CURVE_EQUAL_POWER,
              "SonareProjectFadeCurve equal-power ordinal drift");
static_assert(static_cast<int>(arr::FadeCurve::kExponential) == SONARE_FADE_CURVE_EXPONENTIAL,
              "SonareProjectFadeCurve exponential ordinal drift");
static_assert(static_cast<int>(arr::FadeCurve::kLogarithmic) == SONARE_FADE_CURVE_LOGARITHMIC,
              "SonareProjectFadeCurve logarithmic ordinal drift");
static_assert(static_cast<int>(arr::LoopMode::kOff) == SONARE_LOOP_MODE_OFF,
              "SonareProjectLoopMode off ordinal drift");
static_assert(static_cast<int>(arr::LoopMode::kLoop) == SONARE_LOOP_MODE_LOOP,
              "SonareProjectLoopMode loop ordinal drift");
static_assert(static_cast<uint32_t>(arr::OverlapPolicy::kDisallow) ==
                  SONARE_PROJECT_OVERLAP_DISALLOW,
              "SonareProjectOverlapPolicy disallow ordinal drift");
static_assert(static_cast<uint32_t>(arr::OverlapPolicy::kAllow) == SONARE_PROJECT_OVERLAP_ALLOW,
              "SonareProjectOverlapPolicy allow ordinal drift");

namespace {

enum class AudioContentTransferDirection { kStore, kHistory };

/// Shared ownership state for decoded audio added by a compound public edit.
///
/// While the edit is applied, `contents` is empty and the samples live only in
/// AudioContentStore. Undo extracts the map nodes into this history-owned state;
/// redo inserts the same nodes back without copying their sample buffers. If an
/// undone edit's redo branch is discarded, destroying the history entry also
/// destroys the detached samples, so decoded audio cannot survive as an orphan.
struct AudioContentTransferState {
  arr::AudioContentStore* store = nullptr;
  std::vector<arr::SourceId> source_ids;
  std::map<arr::SourceId, arr::AudioSourceSamples> contents;
};

std::size_t retained_audio_transfer_state_bytes(const AudioContentTransferState& state) noexcept {
  std::size_t total = sizeof(state);
  total = arr::retained::saturating_add(total, arr::retained::dynamic_bytes(state.source_ids));
  return arr::retained::saturating_add(total, arr::retained::dynamic_bytes(state.contents));
}

class TransferAudioContent final : public arr::EditCommand, public arr::EditCommandExternalEffects {
 public:
  TransferAudioContent(std::shared_ptr<AudioContentTransferState> state,
                       AudioContentTransferDirection direction, bool counts_shared_state = true)
      : state_(std::move(state)),
        direction_(direction),
        counts_shared_state_(counts_shared_state) {}

  bool apply(arr::Project& /*project*/, arr::MidiContentStore& /*midi*/) override {
    // A command instance is replayed during undo/redo.  Clear the flag before
    // validation so a failed replay never asks rollback to undo an earlier
    // successful application of the same command instance.
    applied_ = false;
    if (state_ == nullptr || state_->store == nullptr || state_->source_ids.empty()) {
      return false;
    }
    auto& store = state_->store->sources;
    auto& contents = state_->contents;
    if (direction_ == AudioContentTransferDirection::kStore) {
      if (contents.size() != state_->source_ids.size()) return false;
      for (arr::SourceId id : state_->source_ids) {
        if (contents.find(id) == contents.end() || store.find(id) != store.end()) return false;
      }
      // Mark before the first node move so a hypothetical exception from a
      // comparator or allocator seam still has an idempotent rollback path.
      applied_ = true;
      for (arr::SourceId id : state_->source_ids) {
        store.insert(contents.extract(id));
      }
      return true;
    }

    if (!contents.empty()) return false;
    for (arr::SourceId id : state_->source_ids) {
      if (store.find(id) == store.end()) return false;
    }
    applied_ = true;
    for (arr::SourceId id : state_->source_ids) {
      contents.insert(store.extract(id));
    }
    return true;
  }

  void rollback_apply(arr::Project& /*project*/,
                      arr::MidiContentStore& /*midi*/) noexcept override {
    if (!applied_ || state_ == nullptr || state_->store == nullptr) return;

    auto& store = state_->store->sources;
    auto& contents = state_->contents;
    if (direction_ == AudioContentTransferDirection::kStore) {
      // The forward direction moved nodes from history-owned contents into the
      // live store.  Node handles keep the PCM allocations intact and do not
      // allocate while unwinding a failed history operation.
      for (arr::SourceId id : state_->source_ids) {
        contents.insert(store.extract(id));
      }
    } else {
      // The history direction is the exact inverse transfer.
      for (arr::SourceId id : state_->source_ids) {
        store.insert(contents.extract(id));
      }
    }
    applied_ = false;
  }

  bool affects_audio_source(arr::SourceId source_id) const noexcept override {
    if (state_ == nullptr) return false;
    return std::find(state_->source_ids.begin(), state_->source_ids.end(), source_id) !=
           state_->source_ids.end();
  }

  bool affects_warp_source(arr::WarpRefId /*warp_id*/) const noexcept override { return false; }

  arr::EditCommandPtr invert(const arr::Project& /*before*/,
                             const arr::MidiContentStore& /*midi_before*/) const override {
    const auto inverse = direction_ == AudioContentTransferDirection::kStore
                             ? AudioContentTransferDirection::kHistory
                             : AudioContentTransferDirection::kStore;
    return std::make_unique<TransferAudioContent>(state_, inverse, !counts_shared_state_);
  }

  const char* type_name() const noexcept override { return "TransferAudioContent"; }

  std::size_t retained_bytes() const noexcept override {
    std::size_t total = sizeof(*this);
    // The forward and inverse share this state for the lifetime of their history entry.
    if (state_ != nullptr && counts_shared_state_) {
      total = arr::retained::saturating_add(total, retained_audio_transfer_state_bytes(*state_));
    }
    return total;
  }

  // Moves PCM between the store and the history only; neither project nor MIDI store is touched.
  bool mutates_midi_store() const noexcept override { return false; }
  arr::ProjectMemberMask affected_members() const noexcept override { return 0; }
  arr::ProjectMemberMask invert_reads_members() const noexcept override { return 0; }
  bool invert_reads_store() const noexcept override { return false; }

 private:
  std::shared_ptr<AudioContentTransferState> state_;
  AudioContentTransferDirection direction_;
  bool counts_shared_state_;
  bool applied_ = false;
};

arr::EditCommandPtr make_store_audio_content_command(
    arr::AudioContentStore* store, std::map<arr::SourceId, arr::AudioSourceSamples> contents) {
  if (store == nullptr || contents.empty()) return nullptr;
  auto state = std::make_shared<AudioContentTransferState>();
  state->store = store;
  state->source_ids.reserve(contents.size());
  for (const auto& [source_id, samples] : contents) {
    (void)samples;
    state->source_ids.push_back(source_id);
  }
  state->contents = std::move(contents);
  return std::make_unique<TransferAudioContent>(std::move(state),
                                                AudioContentTransferDirection::kStore);
}

// Moves decoded PCM out of AudioContentStore and into the command history.
// This is the removal counterpart to make_store_audio_content_command(): the
// inverse restores the exact map nodes before the source metadata is restored.
arr::EditCommandPtr make_remove_audio_content_command(arr::AudioContentStore* store,
                                                      std::vector<arr::SourceId> source_ids) {
  if (store == nullptr || source_ids.empty()) return nullptr;
  auto state = std::make_shared<AudioContentTransferState>();
  state->store = store;
  state->source_ids = std::move(source_ids);
  return std::make_unique<TransferAudioContent>(std::move(state),
                                                AudioContentTransferDirection::kHistory);
}

// Returns only source ids that become unreferenced when `removed_clip` goes
// away. This deliberately includes take sources as well as the clip's base
// source; a source shared by any other clip remains intact.
std::vector<arr::SourceId> collect_orphaned_sources(const arr::Project& project,
                                                    const arr::EditClip& removed_clip) {
  return arr::vocal_sidecar::collect_orphaned_sources_after_removing_clips(project,
                                                                           {removed_clip.id});
}

std::vector<arr::SourceId> collect_orphaned_sources_for_track(const arr::Project& project,
                                                              arr::TrackId removed_track_id) {
  std::vector<arr::ClipId> removed_clip_ids;
  for (const arr::EditClip& clip : project.clips()) {
    if (clip.track_id != removed_track_id) continue;
    removed_clip_ids.push_back(clip.id);
  }
  return arr::vocal_sidecar::collect_orphaned_sources_after_removing_clips(project,
                                                                           removed_clip_ids);
}

enum class AudioContentReplaceDirection { kSet, kRestore };

struct AudioContentReplaceState {
  arr::AudioContentStore* store = nullptr;
  arr::SourceId source_id = 0;
  // Keep the replacement in a map node so both directions can move it back
  // into AudioContentStore without allocating during rollback.  For an
  // existing source this node holds the samples on the opposite side of the
  // swap; for a new source it is the detached source node itself.
  std::map<arr::SourceId, arr::AudioSourceSamples> contents;
  bool had_existing = false;
  bool initialized = false;
};

std::size_t retained_audio_replace_state_bytes(const AudioContentReplaceState& state) noexcept {
  return arr::retained::saturating_add(sizeof(state), arr::retained::dynamic_bytes(state.contents));
}

class ReplaceAudioContent final : public arr::EditCommand, public arr::EditCommandExternalEffects {
 public:
  ReplaceAudioContent(std::shared_ptr<AudioContentReplaceState> state,
                      AudioContentReplaceDirection direction, bool counts_shared_state = true)
      : state_(std::move(state)),
        direction_(direction),
        counts_shared_state_(counts_shared_state) {}

  bool apply(arr::Project& /*project*/, arr::MidiContentStore& /*midi*/) override {
    // Forward and inverse command objects are replayed many times.  The hook
    // must describe this invocation only, not a previous successful replay.
    applied_ = false;
    if (state_ == nullptr || state_->store == nullptr || state_->source_id == 0) {
      return false;
    }
    auto& sources = state_->store->sources;
    auto it = sources.find(state_->source_id);
    auto contents_it = state_->contents.find(state_->source_id);
    if (direction_ == AudioContentReplaceDirection::kSet) {
      if (contents_it == state_->contents.end()) return false;
      if (!state_->initialized) {
        state_->had_existing = it != sources.end();
        state_->initialized = true;
      }
      if (state_->had_existing) {
        if (it == sources.end()) return false;
        applied_ = true;
        std::swap(it->second, contents_it->second);
      } else {
        if (it != sources.end()) return false;
        applied_ = true;
        sources.insert(state_->contents.extract(contents_it));
      }
      return true;
    }

    if (it == sources.end()) return false;
    if (state_->had_existing) {
      if (contents_it == state_->contents.end()) return false;
      applied_ = true;
      std::swap(it->second, contents_it->second);
    } else {
      if (contents_it != state_->contents.end()) return false;
      applied_ = true;
      state_->contents.insert(sources.extract(it));
    }
    return true;
  }

  void rollback_apply(arr::Project& /*project*/,
                      arr::MidiContentStore& /*midi*/) noexcept override {
    if (!applied_ || state_ == nullptr || state_->store == nullptr) return;

    auto& sources = state_->store->sources;
    auto it = sources.find(state_->source_id);
    auto contents_it = state_->contents.find(state_->source_id);
    if (direction_ == AudioContentReplaceDirection::kSet) {
      if (state_->had_existing) {
        if (it != sources.end() && contents_it != state_->contents.end()) {
          std::swap(it->second, contents_it->second);
        }
      } else if (it != sources.end() && contents_it == state_->contents.end()) {
        // Return the inserted source node to command-owned storage.  Node
        // handles preserve the PCM allocations and require no map allocation.
        state_->contents.insert(sources.extract(it));
      }
    } else {
      if (state_->had_existing) {
        if (it != sources.end() && contents_it != state_->contents.end()) {
          std::swap(it->second, contents_it->second);
        }
      } else if (it == sources.end() && contents_it != state_->contents.end()) {
        // Restore the node detached by the history direction, again without
        // allocating on the failure path.
        sources.insert(state_->contents.extract(contents_it));
      }
    }
    applied_ = false;
  }

  bool affects_audio_source(arr::SourceId source_id) const noexcept override {
    return state_ != nullptr && state_->source_id == source_id;
  }

  bool affects_warp_source(arr::WarpRefId /*warp_id*/) const noexcept override { return false; }

  arr::EditCommandPtr invert(const arr::Project& /*before*/,
                             const arr::MidiContentStore& /*midi_before*/) const override {
    const auto inverse = direction_ == AudioContentReplaceDirection::kSet
                             ? AudioContentReplaceDirection::kRestore
                             : AudioContentReplaceDirection::kSet;
    return std::make_unique<ReplaceAudioContent>(state_, inverse, !counts_shared_state_);
  }

  const char* type_name() const noexcept override { return "ReplaceAudioContent"; }

  std::size_t retained_bytes() const noexcept override {
    std::size_t total = sizeof(*this);
    // The forward and inverse share this state for the lifetime of their history entry.
    if (state_ != nullptr && counts_shared_state_) {
      total = arr::retained::saturating_add(total, retained_audio_replace_state_bytes(*state_));
    }
    return total;
  }

  // Swaps PCM in the store only; neither project nor MIDI store is touched.
  bool mutates_midi_store() const noexcept override { return false; }
  arr::ProjectMemberMask affected_members() const noexcept override { return 0; }
  arr::ProjectMemberMask invert_reads_members() const noexcept override { return 0; }
  bool invert_reads_store() const noexcept override { return false; }

 private:
  std::shared_ptr<AudioContentReplaceState> state_;
  AudioContentReplaceDirection direction_;
  bool counts_shared_state_;
  bool applied_ = false;
};

arr::EditCommandPtr make_replace_audio_content_command(arr::AudioContentStore* store,
                                                       arr::SourceId source_id,
                                                       arr::AudioSourceSamples contents) {
  if (store == nullptr || source_id == 0) return nullptr;
  auto state = std::make_shared<AudioContentReplaceState>();
  state->store = store;
  state->source_id = source_id;
  state->contents.emplace(source_id, std::move(contents));
  return std::make_unique<ReplaceAudioContent>(std::move(state),
                                               AudioContentReplaceDirection::kSet);
}

/// Argument spellings a payload refusal quotes, since the entries name them differently.
struct AudioPayloadNames {
  const char* interleaved;
  const char* frames;
  const char* channels;
  const char* sample_rate;
  bool finite_subject_is_indexed = false;
};

// Throws for the first field of an inline audio payload it rejects; no buffer and
// no frames is an empty payload, which is accepted.
template <typename Desc>
void check_audio_payload(const AudioPayloadNames& n, const Desc* desc) {
  if (desc->audio_interleaved == nullptr && desc->audio_frames == 0) return;
  util::check::non_null_when_count(desc->audio_interleaved, static_cast<size_t>(desc->audio_frames),
                                   n.interleaved, n.frames);
  util::check::integer_within(desc->audio_frames, kAudioPayloadFramesDomain, n.frames);
  util::check::integer_within(desc->audio_channels, kAudioPayloadChannelsDomain, n.channels);
  util::check::integer_within(desc->audio_sample_rate, sonare::kAudioSampleRateDomain,
                              n.sample_rate);
  if (static_cast<uint64_t>(desc->audio_frames) >
          std::numeric_limits<size_t>::max() / static_cast<uint64_t>(desc->audio_channels) ||
      static_cast<uint64_t>(desc->audio_frames) * static_cast<uint64_t>(desc->audio_channels) >
          kMaxBufferSize) {
    util::check::refuse_relation(
        {n.frames, n.channels},
        "{0} times {1} exceeds the maximum of " + std::to_string(kMaxBufferSize) + " samples");
  }
  const auto total =
      static_cast<size_t>(desc->audio_frames) * static_cast<size_t>(desc->audio_channels);
  for (size_t index = 0; index < total; ++index) {
    if (!std::isfinite(desc->audio_interleaved[index])) {
      if (n.finite_subject_is_indexed) {
        const std::string subject = std::string(n.interleaved) + "[" + std::to_string(index) + "]";
        util::check::refuse(subject.c_str(), "must be finite");
      }
      util::check::refuse(n.interleaved,
                          "contains a non-finite sample at index " + std::to_string(index));
    }
  }
}

bool valid_next_id(uint32_t id) noexcept {
  return id != 0 && id != std::numeric_limits<uint32_t>::max();
}

// Refuses the id 0, which no entity carries.
void check_nonzero_id(uint32_t id, const char* subject) {
  if (id == 0) util::check::refuse(subject, "must not be 0");
}

// Records the refusal of an id that names nothing in the project.
SonareError refuse_unknown(const char* subject, const char* thing) {
  return run_validation([&] { util::check::refuse_unknown_id(subject, thing, "project"); });
}

// Records the refusal of @p subject with a predicate no domain helper states.
SonareError refuse_subject(const char* subject, const std::string& predicate) {
  return run_validation([&] { util::check::refuse(subject, predicate); });
}

// Refuses a clip edit that would pair a track with a source of a kind it cannot hold, naming
// the argument @p subject; @p subject_is_track says whether that argument is the track side.
SonareError check_track_accepts_source_kind(arr::Track::Kind track_kind,
                                            arr::SourceKind source_kind, const char* subject,
                                            bool subject_is_track) {
  if (arr::detail::track_kind_accepts_source_kind(track_kind, source_kind)) return SONARE_OK;
  const char* thing = nullptr;
  if (subject_is_track) {
    thing = source_kind == arr::SourceKind::kAudio ? "an audio track" : "a MIDI track";
  } else if (track_kind == arr::Track::Kind::kAudio) {
    thing = "an audio source";
  } else if (track_kind == arr::Track::Kind::kMidi) {
    thing = "a MIDI source";
  } else {
    thing = "a source the track can hold";
  }
  return refuse_unknown(subject, thing);
}

// Validates a fade desc and copies it into an arrangement ClipFade; @p arg is the parameter's
// name. The fade length must be finite and >= 0 and the curve ordinal in range.
void clip_fade_from_desc(const char* arg, const SonareProjectClipFade* desc, arr::ClipFade* out) {
  const std::string name(arg);
  util::check::within(desc->length_ppq, sonare_c_detail::kPublicPpqDomain,
                      (name + ".length_ppq").c_str());
  util::check::one_of(desc->curve, std::array<int, 4>{0, 1, 2, 3}, (name + ".curve").c_str());
  out->curve = admitted_ordinal_to_enum<arr::FadeCurve>(desc->curve);
  out->length_ppq = desc->length_ppq;
}

void clip_takes_from_desc(const SonareProjectClipTake* takes, size_t take_count,
                          std::vector<arr::ClipTake>* out) {
  util::check::non_null_when_count(takes, take_count, "takes", "take_count");
  if (take_count > kMaxBufferSize) {
    util::check::refuse("take_count", "exceeds the maximum of " + std::to_string(kMaxBufferSize));
  }
  out->clear();
  out->reserve(take_count);
  for (size_t i = 0; i < take_count; ++i) {
    const SonareProjectClipTake& take = takes[i];
    if (take.id == 0) {
      util::check::refuse(util::check::indexed_subject("takes", i, "id").c_str(), "must not be 0");
    }
    util::check::within(take.source_offset_ppq, sonare_c_detail::kPublicPpqDomain,
                        util::check::indexed_subject("takes", i, "source_offset_ppq").c_str());
    arr::ClipTake next;
    next.id = take.id;
    next.source_id = take.source_id;
    next.source_offset_ppq = take.source_offset_ppq;
    if (take.name) next.name = take.name;
    out->push_back(std::move(next));
  }
}

void clip_comp_segments_from_desc(const SonareProjectClipCompSegment* segments,
                                  size_t segment_count, std::vector<arr::ClipCompSegment>* out) {
  util::check::non_null_when_count(segments, segment_count, "segments", "segment_count");
  if (segment_count > kMaxBufferSize) {
    util::check::refuse("segment_count",
                        "exceeds the maximum of " + std::to_string(kMaxBufferSize));
  }
  out->clear();
  out->reserve(segment_count);
  for (size_t i = 0; i < segment_count; ++i) {
    const SonareProjectClipCompSegment& segment = segments[i];
    const std::string start = util::check::indexed_subject("segments", i, "start_ppq");
    const std::string end = util::check::indexed_subject("segments", i, "end_ppq");
    util::check::within(segment.start_ppq, sonare_c_detail::kPublicPpqDomain, start.c_str());
    util::check::within(segment.end_ppq, sonare_c_detail::kPublicPpqLengthDomain, end.c_str());
    if (!(segment.end_ppq > segment.start_ppq)) {
      util::check::refuse_relation({end, start}, "{0} must be greater than {1}");
    }
    util::check::within(segment.crossfade_ppq, sonare_c_detail::kPublicPpqDomain,
                        util::check::indexed_subject("segments", i, "crossfade_ppq").c_str());
    // The bounds a crossfade has against its neighbours need the whole lane, so
    // they are the edit command's to check; this rejects only the value itself.
    out->push_back({segment.start_ppq, segment.end_ppq, segment.take_id, segment.crossfade_ppq});
  }
}

}  // namespace

arr::EditCommandPtr sonare_project_make_remove_audio_content_command(
    arr::AudioContentStore* store, std::vector<arr::SourceId> source_ids) {
  return make_remove_audio_content_command(store, std::move(source_ids));
}

arr::EditCommandPtr sonare_project_make_store_audio_content_command(
    arr::AudioContentStore* store, std::map<arr::SourceId, arr::AudioSourceSamples> contents) {
  return make_store_audio_content_command(store, std::move(contents));
}

std::vector<arr::SourceId> sonare_project_collect_orphaned_sources_for_track(
    const arr::Project& project, arr::TrackId removed_track_id) {
  return collect_orphaned_sources_for_track(project, removed_track_id);
}

#endif  // SONARE_WITH_ARRANGEMENT

// ============================================================================
// Edit
// ============================================================================

SonareError sonare_project_add_audio_source(SonareProject* project, const char* uri,
                                            uint32_t* out_source_id) {
  SONARE_C_API_ENTRY;
  if (out_source_id) *out_source_id = 0;
#if defined(SONARE_WITH_ARRANGEMENT)
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_REQUIRE_NONNULL(uri);
  SONARE_C_REQUIRE_NONNULL(out_source_id);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] { util::check::non_empty(uri, "uri"); });
      err != SONARE_OK) {
    return err;
  }
  const arr::SourceId source_id = project->history.project().next_source_id();
  if (!valid_next_id(source_id)) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the project has no source id left to assign");
  }
  arr::AudioSourceRef source;
  source.uri = uri;
  auto command = std::make_unique<arr::AttachAudioSource>(std::move(source));
  if (!project->history.apply(std::move(command))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the audio source attach edit was not applied");
  }
  *out_source_id = source_id;
  return SONARE_OK;
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 uri, out_source_id);
#endif
}

SonareError sonare_project_relink_source(SonareProject* project, uint32_t source_id,
                                         const char* uri) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  arr::RelinkSourceCommands relink =
      arr::make_relink_source_commands(project->history.project(), &project->audio, source_id, uri);
  switch (relink.error) {
    case arr::RelinkSourceError::kNone:
      break;
    case arr::RelinkSourceError::kNullUri:
      return run_validation([&] { util::check::non_null(uri, "uri"); });
    case arr::RelinkSourceError::kEmptyUri:
      return run_validation([&] { util::check::non_empty(uri, "uri"); });
    case arr::RelinkSourceError::kUnknownSource:
      return refuse_unknown("source_id", "a source");
    case arr::RelinkSourceError::kNotAudioSource:
      return refuse_unknown("source_id", "an audio source");
    case arr::RelinkSourceError::kNullAudioContentStore:
      return refuse_with(SONARE_ERROR_INVALID_STATE, "the source relink edit could not be built");
  }
  if (!project->history.apply_transaction(std::move(relink.commands))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 source_id, uri);
#endif
}

SonareError sonare_project_add_clip(SonareProject* project, const SonareProjectClipDesc* desc,
                                    uint32_t* out_clip_id) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  if (out_clip_id) *out_clip_id = 0;
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_REQUIRE_NONNULL(desc);
  SONARE_C_REQUIRE_NONNULL(out_clip_id);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] {
        check_nonzero_id(desc->track_id, "desc.track_id");
        util::check::within(desc->length_ppq, sonare_c_detail::kPublicPpqLengthDomain,
                            "desc.length_ppq");
        util::check::within(desc->start_ppq, sonare_c_detail::kPublicPpqDomain, "desc.start_ppq");
        util::check::within(desc->source_offset_ppq, sonare_c_detail::kPublicPpqDomain,
                            "desc.source_offset_ppq");
        util::check::at_least(desc->gain, 0.0, "desc.gain");
      });
      err != SONARE_OK) {
    return err;
  }
  if (!project->history.project().has_track(desc->track_id)) {
    return refuse_unknown("desc.track_id", "a track");
  }
  if (const SonareError err = check_track_accepts_source_kind(
          project->history.project().find_track(desc->track_id)->kind,
          desc->is_midi != 0 ? arr::SourceKind::kMidi : arr::SourceKind::kAudio, "desc.track_id",
          true);
      err != SONARE_OK) {
    return err;
  }
  if (desc->is_midi == 0) {
    if (const SonareError err = run_validation([&] {
          check_audio_payload({"desc.audio_interleaved", "desc.audio_frames", "desc.audio_channels",
                               "desc.audio_sample_rate"},
                              desc);
        });
        err != SONARE_OK) {
      return err;
    }
  }
  const arr::SourceId source_id = project->history.project().next_source_id();
  const arr::ClipId clip_id = project->history.project().next_clip_id();
  if (!valid_next_id(source_id) || !valid_next_id(clip_id)) {
    return refuse_with(SONARE_ERROR_INVALID_STATE,
                       "the project has no source or clip id left to assign");
  }

  std::vector<arr::EditCommandPtr> commands;
  commands.reserve(3);
  std::map<arr::SourceId, arr::AudioSourceSamples> audio_contents;
  if (desc->is_midi != 0) {
    arr::MidiSourceRef ref;
    auto attach = std::make_unique<arr::AttachMidiSource>(ref);
    commands.push_back(std::move(attach));
  } else {
    arr::AudioSourceRef ref;
    if (desc->source_uri) ref.uri = desc->source_uri;
    if (desc->audio_interleaved && desc->audio_frames > 0 && desc->audio_channels > 0 &&
        desc->audio_sample_rate > 0) {
      ref.channel_count = static_cast<uint32_t>(desc->audio_channels);
      ref.sample_rate_hint = static_cast<double>(desc->audio_sample_rate);
    }
    auto attach = std::make_unique<arr::AttachAudioSource>(ref);
    commands.push_back(std::move(attach));

    if (desc->audio_interleaved && desc->audio_frames > 0 && desc->audio_channels > 0 &&
        desc->audio_sample_rate > 0) {
      arr::AudioSourceSamples samples;
      samples.sample_rate = static_cast<double>(desc->audio_sample_rate);
      samples.channels =
          deinterleave(desc->audio_interleaved, desc->audio_frames, desc->audio_channels);
      audio_contents.emplace(source_id, std::move(samples));
    }
  }

  arr::EditClip clip;
  clip.track_id = desc->track_id;
  clip.source_id = source_id;
  clip.start_ppq = desc->start_ppq;
  clip.length_ppq = desc->length_ppq;
  clip.source_offset_ppq = desc->source_offset_ppq;
  // Pass the gain through literally (validated finite and >= 0 above): a gain of
  // 0 is a legitimately silent clip, not a request for unity. No coercion here.
  clip.gain = desc->gain;
  auto command = std::make_unique<arr::AddClip>(clip);
  commands.push_back(std::move(command));
  if (!audio_contents.empty()) {
    commands.push_back(
        make_store_audio_content_command(&project->audio, std::move(audio_contents)));
  }
  if (!project->history.apply_transaction(std::move(commands))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  *out_clip_id = clip_id;
  return SONARE_OK;
  SONARE_C_CATCH
#else
  if (out_clip_id) *out_clip_id = {};
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 desc, out_clip_id);
#endif
}

SonareError sonare_project_set_source_audio(SonareProject* project, uint32_t source_id,
                                            const float* interleaved, int64_t frames, int channels,
                                            int sample_rate) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] { check_nonzero_id(source_id, "source_id"); });
      err != SONARE_OK) {
    return err;
  }
  SonareProjectClipDesc desc{};
  desc.audio_interleaved = interleaved;
  desc.audio_frames = frames;
  desc.audio_channels = channels;
  desc.audio_sample_rate = sample_rate;
  if (const SonareError err = run_validation([&] {
        // Unlike a clip descriptor, this entry has no empty payload: the source needs PCM.
        sonare::util::check::non_null(interleaved, "interleaved");
        check_audio_payload({"interleaved", "frames", "channels", "sample_rate", true}, &desc);
      });
      err != SONARE_OK) {
    return err;
  }
  const arr::ClipSource* source = project->history.project().find_source(source_id);
  const auto* audio = source ? std::get_if<arr::AudioSourceRef>(source) : nullptr;
  if (source == nullptr) return refuse_unknown("source_id", "a source");
  if (audio == nullptr) return refuse_unknown("source_id", "an audio source");
  arr::AudioSourceSamples contents;
  contents.sample_rate = static_cast<double>(sample_rate);
  contents.channels = deinterleave(interleaved, frames, channels);
  auto content =
      make_replace_audio_content_command(&project->audio, source_id, std::move(contents));
  if (!content) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the audio content edit could not be built");
  }
  // The source's channel and rate hints describe the content, so they move with
  // it in the same undoable step.
  arr::AudioSourceRef replacement = *audio;
  replacement.channel_count = static_cast<uint32_t>(channels);
  replacement.sample_rate_hint = static_cast<double>(sample_rate);
  std::vector<arr::EditCommandPtr> commands;
  commands.push_back(std::move(content));
  commands.push_back(
      std::make_unique<arr::ReplaceSource>(source_id, arr::ClipSource{std::move(replacement)}));
  if (!project->history.apply_transaction(std::move(commands))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 source_id, interleaved, frames, channels,
                                                 sample_rate);
#endif
}

SonareError sonare_project_set_audio_source_metadata(SonareProject* project, uint32_t source_id,
                                                     const char* content_hash,
                                                     const char* external_stem_role) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] { check_nonzero_id(source_id, "source_id"); });
      err != SONARE_OK) {
    return err;
  }
  SONARE_C_REQUIRE_NONNULL(content_hash);
  SONARE_C_REQUIRE_NONNULL(external_stem_role);
  const arr::ClipSource* source = project->history.project().find_source(source_id);
  const auto* audio = source ? std::get_if<arr::AudioSourceRef>(source) : nullptr;
  if (source == nullptr) return refuse_unknown("source_id", "a source");
  if (audio == nullptr) return refuse_unknown("source_id", "an audio source");
  // Copy the complete source first so changing these two metadata fields can
  // never discard URI, channel/rate hints, storage handles, or future fields.
  arr::AudioSourceRef replacement = *audio;
  replacement.content_hash = content_hash;
  replacement.external_stem_role = external_stem_role;
  auto command =
      std::make_unique<arr::ReplaceSource>(source_id, arr::ClipSource{std::move(replacement)});
  if (!project->history.apply(std::move(command))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 source_id, content_hash, external_stem_role);
#endif
}

SonareError sonare_project_add_loop_recording_takes(SonareProject* project,
                                                    const SonareProjectLoopRecordingDesc* desc,
                                                    uint32_t* out_clip_id, size_t* out_take_count) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  if (out_clip_id) *out_clip_id = 0;
  if (out_take_count) *out_take_count = 0;
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_REQUIRE_NONNULL(desc);
  SONARE_C_REQUIRE_NONNULL(out_clip_id);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] {
        if ((desc->flags & ~SONARE_PROJECT_LOOP_RECORDING_DROP_PARTIAL_TAIL) != 0) {
          util::check::refuse("desc.flags", "has unknown bits set");
        }
        check_nonzero_id(desc->track_id, "desc.track_id");
        util::check::within(desc->start_ppq, sonare_c_detail::kPublicPpqDomain, "desc.start_ppq");
        util::check::within(desc->loop_length_ppq, sonare_c_detail::kPublicPpqLengthDomain,
                            "desc.loop_length_ppq");
        util::check::non_null(desc->audio_interleaved, "desc.audio_interleaved");
        check_audio_payload({"desc.audio_interleaved", "desc.audio_frames", "desc.audio_channels",
                             "desc.audio_sample_rate"},
                            desc);
      });
      err != SONARE_OK) {
    return err;
  }
  const arr::Track* track = project->history.project().find_track(desc->track_id);
  if (track == nullptr) return refuse_unknown("desc.track_id", "a track");
  if (const SonareError err = check_track_accepts_source_kind(track->kind, arr::SourceKind::kAudio,
                                                              "desc.track_id", true);
      err != SONARE_OK) {
    return err;
  }

  sonare::transport::TempoMap tempo_map;
  tempo_map.prepare(project->history.project().sample_rate());
  std::vector<sonare::transport::TempoSegment> tempo_segments =
      project->history.project().tempo_segments();
  if (tempo_segments.empty()) {
    tempo_segments.push_back({0.0, sonare::constants::kDefaultBpm, 0.0});
  }
  tempo_map.set_segments(std::move(tempo_segments));
  std::vector<sonare::transport::TimeSignatureSegment> time_signatures =
      project->history.project().time_signatures();
  if (time_signatures.empty()) {
    time_signatures.push_back({0.0, {4, 4}});
  }
  tempo_map.set_time_signatures(std::move(time_signatures));

  const int64_t loop_start_project_sample = tempo_map.ppq_to_sample(desc->start_ppq);
  const int64_t loop_end_project_sample =
      tempo_map.ppq_to_sample(desc->start_ppq + desc->loop_length_ppq);
  const int64_t loop_project_samples = loop_end_project_sample - loop_start_project_sample;
  if (loop_project_samples <= 0) {
    return refuse_subject("desc.loop_length_ppq", "is shorter than one project sample");
  }
  if (!(project->history.project().sample_rate() > 0.0)) {
    return refuse_with(SONARE_ERROR_INVALID_PARAMETER, "the project sample rate is not positive");
  }
  const double loop_audio_frames_f =
      static_cast<double>(loop_project_samples) *
      (static_cast<double>(desc->audio_sample_rate) / project->history.project().sample_rate());
  if (!(loop_audio_frames_f > 0.0) || !std::isfinite(loop_audio_frames_f)) {
    return run_validation([] {
      util::check::refuse_relation({"desc.loop_length_ppq", "desc.audio_sample_rate"},
                                   "{0} does not give a finite frame count at {1}");
    });
  }
  const int64_t loop_audio_frames = std::max<int64_t>(1, std::llround(loop_audio_frames_f));
  const int64_t full_loops = desc->audio_frames / loop_audio_frames;
  const int64_t remainder = desc->audio_frames - full_loops * loop_audio_frames;
  // A remainder of one frame or less is rounding noise once a full loop exists.
  const bool has_tail = remainder > (full_loops > 0 ? 1 : 0);
  const bool tail_complete = has_tail && loop_audio_frames - remainder <= 1;
  const bool tail_partial = has_tail && !tail_complete;
  const bool drop_tail = (desc->flags & SONARE_PROJECT_LOOP_RECORDING_DROP_PARTIAL_TAIL) != 0;
  const bool make_tail = has_tail && !(tail_partial && drop_tail);
  const size_t take_count = static_cast<size_t>(full_loops) + (make_tail ? 1 : 0);
  if (take_count == 0 && tail_partial && drop_tail) {
    return run_validation([&] {
      util::check::refuse_relation({"desc.audio_frames", "desc.flags"},
                                   "{0} is shorter than one loop and {1} drops the partial tail");
    });
  }
  if (take_count == 0) {
    return refuse_subject("desc.audio_frames", "yields no take");
  }
  if (take_count > kMaxBufferSize ||
      take_count > static_cast<size_t>(std::numeric_limits<uint32_t>::max())) {
    return refuse_subject("desc.audio_frames", "yields more takes than the supported maximum");
  }

  const arr::SourceId first_source_id = project->history.project().next_source_id();
  const arr::ClipId clip_id = project->history.project().next_clip_id();
  const auto reserved_id = std::numeric_limits<uint32_t>::max();
  if (!valid_next_id(first_source_id) || !valid_next_id(clip_id) ||
      take_count > static_cast<size_t>(reserved_id - first_source_id)) {
    return refuse_with(SONARE_ERROR_INVALID_STATE,
                       "the project has too few free source or clip ids left for the takes");
  }

  std::vector<arr::SourceId> source_ids;
  source_ids.reserve(take_count);
  std::vector<arr::EditCommandPtr> commands;
  commands.reserve(take_count + 2);
  std::map<arr::SourceId, arr::AudioSourceSamples> audio_contents;

  for (size_t take_index = 0; take_index < take_count; ++take_index) {
    const int64_t frame_start = static_cast<int64_t>(take_index) * loop_audio_frames;
    const int64_t frame_count =
        std::min<int64_t>(loop_audio_frames, desc->audio_frames - frame_start);
    if (frame_count <= 0) break;

    arr::AudioSourceRef ref;
    ref.channel_count = static_cast<uint32_t>(desc->audio_channels);
    ref.sample_rate_hint = static_cast<double>(desc->audio_sample_rate);
    auto attach = std::make_unique<arr::AttachAudioSource>(ref);
    const arr::SourceId source_id = first_source_id + static_cast<arr::SourceId>(take_index);
    commands.push_back(std::move(attach));
    source_ids.push_back(source_id);

    arr::AudioSourceSamples samples;
    samples.sample_rate = static_cast<double>(desc->audio_sample_rate);
    samples.channels = deinterleave(desc->audio_interleaved + frame_start * desc->audio_channels,
                                    frame_count, desc->audio_channels);
    audio_contents.emplace(source_id, std::move(samples));
  }
  if (source_ids.empty()) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "no take could be built from desc.audio_frames");
  }

  arr::EditClip clip;
  clip.track_id = desc->track_id;
  clip.source_id = source_ids.front();
  clip.start_ppq = desc->start_ppq;
  clip.length_ppq = desc->loop_length_ppq;
  clip.gain = 1.0f;
  clip.takes.reserve(source_ids.size());
  for (size_t i = 0; i < source_ids.size(); ++i) {
    const auto take_id = static_cast<arr::TakeId>(i + 1);
    clip.takes.push_back({take_id, source_ids[i], 0.0, "take " + std::to_string(i + 1)});
    const bool is_partial_last = tail_partial && make_tail && i + 1 == source_ids.size();
    clip.takes.back().partial = is_partial_last;
    // A partial last take stays inactive while an earlier complete take exists.
    if (!(is_partial_last && i > 0)) clip.active_take_id = take_id;
  }

  auto command = std::make_unique<arr::AddClip>(clip);
  commands.push_back(std::move(command));
  commands.push_back(make_store_audio_content_command(&project->audio, std::move(audio_contents)));
  if (!project->history.apply_transaction(std::move(commands))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  *out_clip_id = clip_id;
  if (out_take_count) *out_take_count = source_ids.size();
  return SONARE_OK;
  SONARE_C_CATCH
#else
  if (out_clip_id) *out_clip_id = {};
  if (out_take_count) *out_take_count = {};
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 desc, out_clip_id, out_take_count);
#endif
}

SonareError sonare_project_add_midi_clip(SonareProject* project, double start_ppq,
                                         double length_ppq, uint32_t* out_track_id,
                                         uint32_t* out_clip_id) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  if (out_track_id) *out_track_id = 0;
  if (out_clip_id) *out_clip_id = 0;
  SONARE_C_REQUIRE_NONNULL(project);
  if (const SonareError err = run_validation([&] {
        util::check::within(start_ppq, sonare_c_detail::kPublicPpqDomain, "start_ppq");
        util::check::within(length_ppq, sonare_c_detail::kPublicPpqLengthDomain, "length_ppq");
      });
      err != SONARE_OK) {
    return err;
  }
  SONARE_C_REQUIRE_NONNULL(out_track_id);
  SONARE_C_REQUIRE_NONNULL(out_clip_id);
  SONARE_C_TRY
  const arr::TrackId track_id = project->history.project().next_track_id();
  const arr::SourceId source_id = project->history.project().next_source_id();
  const arr::ClipId clip_id = project->history.project().next_clip_id();
  if (!valid_next_id(track_id) || !valid_next_id(source_id) || !valid_next_id(clip_id)) {
    return refuse_with(SONARE_ERROR_INVALID_STATE,
                       "the project has no track, source or clip id left to assign");
  }

  std::vector<arr::EditCommandPtr> commands;
  commands.reserve(3);

  arr::Track track;
  track.kind = arr::Track::Kind::kMidi;
  track.name = "midi";
  auto add_track = std::make_unique<arr::AddTrack>(std::move(track));
  commands.push_back(std::move(add_track));

  auto attach = std::make_unique<arr::AttachMidiSource>(arr::MidiSourceRef{});
  commands.push_back(std::move(attach));

  arr::EditClip clip;
  clip.track_id = track_id;
  clip.source_id = source_id;
  clip.start_ppq = start_ppq;
  clip.length_ppq = length_ppq;
  clip.gain = 1.0f;
  auto add_clip = std::make_unique<arr::AddClip>(std::move(clip));
  commands.push_back(std::move(add_clip));

  if (!project->history.apply_transaction(std::move(commands))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  *out_track_id = track_id;
  *out_clip_id = clip_id;
  return SONARE_OK;
  SONARE_C_CATCH
#else
  if (out_clip_id) *out_clip_id = {};
  if (out_track_id) *out_track_id = {};
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 start_ppq, length_ppq, out_track_id, out_clip_id);
#endif
}

SonareError sonare_project_split_clip(SonareProject* project, uint32_t clip_id, double split_ppq,
                                      uint32_t* out_new_clip_id) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  if (out_new_clip_id) *out_new_clip_id = 0;
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] {
        check_nonzero_id(clip_id, "clip_id");
        util::check::within(split_ppq, sonare_c_detail::kPublicPpqDomain, "split_ppq");
      });
      err != SONARE_OK) {
    return err;
  }
  if (project->history.project().find_clip(clip_id) == nullptr) {
    return refuse_unknown("clip_id", "a clip");
  }
  auto command = std::make_unique<arr::SplitClip>(clip_id, split_ppq);
  if (!project->history.apply(std::move(command))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  if (out_new_clip_id) {
    if (project->history.project().clips().empty()) {
      return refuse_with(SONARE_ERROR_INVALID_STATE, "the project holds no clip after the split");
    }
    *out_new_clip_id = project->history.project().clips().back().id;
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  if (out_new_clip_id) *out_new_clip_id = {};
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 clip_id, split_ppq, out_new_clip_id);
#endif
}

SonareError sonare_project_trim_clip(SonareProject* project, uint32_t clip_id, double new_start_ppq,
                                     double new_length_ppq) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] {
        check_nonzero_id(clip_id, "clip_id");
        util::check::within(new_start_ppq, sonare_c_detail::kPublicPpqDomain, "new_start_ppq");
        util::check::within(new_length_ppq, sonare_c_detail::kPublicPpqLengthDomain,
                            "new_length_ppq");
      });
      err != SONARE_OK) {
    return err;
  }
  if (project->history.project().find_clip(clip_id) == nullptr) {
    return refuse_unknown("clip_id", "a clip");
  }
  auto command = std::make_unique<arr::TrimClip>(clip_id, new_start_ppq, new_length_ppq);
  if (!project->history.apply(std::move(command))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 clip_id, new_start_ppq, new_length_ppq);
#endif
}

SonareError sonare_project_move_clip(SonareProject* project, uint32_t clip_id, double new_start_ppq,
                                     uint32_t new_track_id) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] {
        check_nonzero_id(clip_id, "clip_id");
        util::check::within(new_start_ppq, sonare_c_detail::kPublicPpqDomain, "new_start_ppq");
      });
      err != SONARE_OK) {
    return err;
  }
  if (project->history.project().find_clip(clip_id) == nullptr) {
    return refuse_unknown("clip_id", "a clip");
  }
  if (new_track_id != 0 && !project->history.project().has_track(new_track_id)) {
    return refuse_unknown("new_track_id", "a track");
  }
  if (new_track_id != 0) {
    const arr::EditClip* clip = project->history.project().find_clip(clip_id);
    const arr::ClipSource* source = project->history.project().find_source(clip->source_id);
    if (source != nullptr) {
      if (const SonareError err = check_track_accepts_source_kind(
              project->history.project().find_track(new_track_id)->kind, arr::source_kind(*source),
              "new_track_id", true);
          err != SONARE_OK) {
        return err;
      }
    }
  }
  auto command = std::make_unique<arr::MoveClip>(clip_id, new_start_ppq, new_track_id);
  if (!project->history.apply(std::move(command))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 clip_id, new_start_ppq, new_track_id);
#endif
}

SonareError sonare_project_set_clip_warp_ref(SonareProject* project, uint32_t clip_id,
                                             uint32_t warp_ref_id) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] { check_nonzero_id(clip_id, "clip_id"); });
      err != SONARE_OK) {
    return err;
  }
  if (project->history.project().find_clip(clip_id) == nullptr) {
    return refuse_unknown("clip_id", "a clip");
  }
  // A non-zero id must name a warp map already registered on the project;
  // an unknown id is a caller mistake (like an unknown clip_id), not a state
  // conflict. 0 stays legal and clears the clip's warp reference.
  if (warp_ref_id != 0 && !project->history.project().has_warp_map(warp_ref_id)) {
    return refuse_unknown("warp_ref_id", "a warp map");
  }
  auto command = std::make_unique<arr::SetClipWarpRef>(clip_id, warp_ref_id);
  if (!project->history.apply(std::move(command))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 clip_id, warp_ref_id);
#endif
}

SonareError sonare_project_set_clip_warp_mode(SonareProject* project, uint32_t clip_id,
                                              SonareProjectWarpMode mode) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] {
        check_nonzero_id(clip_id, "clip_id");
        util::check::one_of(
            static_cast<int>(mode),
            std::array<int, 4>{SONARE_PROJECT_WARP_MODE_OFF, SONARE_PROJECT_WARP_MODE_REPITCH,
                               SONARE_PROJECT_WARP_MODE_TEMPO_SYNC,
                               SONARE_PROJECT_WARP_MODE_TIME_STRETCH},
            "mode");
      });
      err != SONARE_OK) {
    return err;
  }
  if (project->history.project().find_clip(clip_id) == nullptr) {
    return refuse_unknown("clip_id", "a clip");
  }
  arr::WarpMode arr_mode = arr::WarpMode::kOff;
  if (mode == SONARE_PROJECT_WARP_MODE_REPITCH) {
    arr_mode = arr::WarpMode::kRepitch;
  } else if (mode == SONARE_PROJECT_WARP_MODE_TEMPO_SYNC) {
    arr_mode = arr::WarpMode::kTempoSync;
  } else if (mode == SONARE_PROJECT_WARP_MODE_TIME_STRETCH) {
    arr_mode = arr::WarpMode::kTimeStretch;
  }
  auto command = std::make_unique<arr::SetClipWarpMode>(clip_id, arr_mode);
  if (!project->history.apply(std::move(command))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 clip_id, mode);
#endif
}

SonareError sonare_project_set_clip_takes(SonareProject* project, uint32_t clip_id,
                                          const SonareProjectClipTake* takes, size_t take_count,
                                          uint32_t active_take_id) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] { check_nonzero_id(clip_id, "clip_id"); });
      err != SONARE_OK) {
    return err;
  }
  if (project->history.project().find_clip(clip_id) == nullptr) {
    return refuse_unknown("clip_id", "a clip");
  }
  std::vector<arr::ClipTake> arr_takes;
  if (const SonareError err =
          run_validation([&] { clip_takes_from_desc(takes, take_count, &arr_takes); });
      err != SONARE_OK) {
    return err;
  }
  for (size_t i = 0; i < arr_takes.size(); ++i) {
    const arr::SourceId take_source = arr_takes[i].source_id;
    if (take_source != 0 && !project->history.project().has_source(take_source)) {
      return refuse_unknown(util::check::indexed_subject("takes", i, "source_id").c_str(),
                            "a source");
    }
  }
  const bool active_take_known =
      active_take_id == 0 ||
      std::any_of(arr_takes.begin(), arr_takes.end(),
                  [&](const arr::ClipTake& t) { return t.id == active_take_id; });
  if (!active_take_known) {
    return run_validation([&] {
      util::check::refuse_relation({"active_take_id", "takes"},
                                   "{0} must be the id of a take in {1}");
    });
  }
  auto command = std::make_unique<arr::SetClipTakes>(clip_id, std::move(arr_takes), active_take_id);
  if (!project->history.apply(std::move(command))) {
    return refuse_with(SONARE_ERROR_INVALID_PARAMETER, "the takes were not applied to the clip");
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 clip_id, takes, take_count, active_take_id);
#endif
}

SonareError sonare_project_set_clip_comp_segments(SonareProject* project, uint32_t clip_id,
                                                  const SonareProjectClipCompSegment* segments,
                                                  size_t segment_count) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] { check_nonzero_id(clip_id, "clip_id"); });
      err != SONARE_OK) {
    return err;
  }
  const arr::EditClip* target_clip = project->history.project().find_clip(clip_id);
  if (target_clip == nullptr) return refuse_unknown("clip_id", "a clip");
  std::vector<arr::ClipCompSegment> arr_segments;
  if (const SonareError err = run_validation(
          [&] { clip_comp_segments_from_desc(segments, segment_count, &arr_segments); });
      err != SONARE_OK) {
    return err;
  }
  for (size_t i = 0; i < arr_segments.size(); ++i) {
    const arr::TakeId take_id = arr_segments[i].take_id;
    const bool known =
        take_id == 0 || std::any_of(target_clip->takes.begin(), target_clip->takes.end(),
                                    [&](const arr::ClipTake& t) { return t.id == take_id; });
    if (!known) {
      return run_validation([&] {
        util::check::refuse_unknown_id(
            util::check::indexed_subject("segments", i, "take_id").c_str(), "a take", "clip");
      });
    }
  }
  auto command = std::make_unique<arr::SetClipCompSegments>(clip_id, std::move(arr_segments));
  if (!project->history.apply(std::move(command))) {
    return refuse_with(SONARE_ERROR_INVALID_PARAMETER,
                       "the comp segments were not applied to the clip");
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 clip_id, segments, segment_count);
#endif
}

SonareError sonare_project_remove_clip(SonareProject* project, uint32_t clip_id) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] { check_nonzero_id(clip_id, "clip_id"); });
      err != SONARE_OK) {
    return err;
  }
  const arr::Project& edit_project = project->history.project();
  const arr::EditClip* clip = edit_project.find_clip(clip_id);
  if (clip == nullptr) return refuse_unknown("clip_id", "a clip");
  const std::vector<arr::SourceId> orphaned_sources = collect_orphaned_sources(edit_project, *clip);
  std::vector<arr::SourceId> orphaned_audio_contents;
  std::vector<arr::EditCommandPtr> commands;
  commands.reserve(1 + orphaned_sources.size() + 1);
  commands.push_back(std::make_unique<arr::RemoveClip>(clip_id));
  for (const arr::SourceId source_id : orphaned_sources) {
    commands.push_back(std::make_unique<arr::RemoveSourceInternal>(source_id));
    if (project->audio.sources.find(source_id) != project->audio.sources.end()) {
      orphaned_audio_contents.push_back(source_id);
    }
  }
  if (!orphaned_audio_contents.empty()) {
    commands.push_back(
        make_remove_audio_content_command(&project->audio, std::move(orphaned_audio_contents)));
  }
  if (!project->history.apply_transaction(std::move(commands))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 clip_id);
#endif
}

SonareError sonare_project_set_clip_gain(SonareProject* project, uint32_t clip_id, float gain) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] {
        check_nonzero_id(clip_id, "clip_id");
        util::check::at_least(gain, 0.0, "gain");
      });
      err != SONARE_OK) {
    return err;
  }
  if (project->history.project().find_clip(clip_id) == nullptr) {
    return refuse_unknown("clip_id", "a clip");
  }
  auto command = std::make_unique<arr::SetClipGain>(clip_id, gain);
  if (!project->history.apply(std::move(command))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 clip_id, gain);
#endif
}

SonareError sonare_project_set_clip_fade(SonareProject* project, uint32_t clip_id,
                                         const SonareProjectClipFade* fade_in,
                                         const SonareProjectClipFade* fade_out) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] { check_nonzero_id(clip_id, "clip_id"); });
      err != SONARE_OK) {
    return err;
  }
  SONARE_C_REQUIRE_NONNULL(fade_in);
  SONARE_C_REQUIRE_NONNULL(fade_out);
  if (project->history.project().find_clip(clip_id) == nullptr) {
    return refuse_unknown("clip_id", "a clip");
  }
  arr::ClipFade in_fade;
  arr::ClipFade out_fade;
  if (const SonareError err = run_validation([&] {
        clip_fade_from_desc("fade_in", fade_in, &in_fade);
        clip_fade_from_desc("fade_out", fade_out, &out_fade);
      });
      err != SONARE_OK) {
    return err;
  }
  auto command = std::make_unique<arr::SetClipFade>(clip_id, in_fade, out_fade);
  if (!project->history.apply(std::move(command))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 clip_id, fade_in, fade_out);
#endif
}

SonareError sonare_project_set_clip_loop(SonareProject* project, uint32_t clip_id, int loop_mode,
                                         double loop_length_ppq, double loop_crossfade_ppq) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  arr::LoopMode mode{};
  if (const SonareError err = run_validation([&] {
        check_nonzero_id(clip_id, "clip_id");
        util::check::one_of(loop_mode,
                            std::array<int, 2>{SONARE_LOOP_MODE_OFF, SONARE_LOOP_MODE_LOOP},
                            "loop_mode");
        // Under LOOP, a length of 0 means "loop the entire clip" (resolved from the
        // clip's own duration at compile time); any other mode also permits 0.
        util::check::within(loop_length_ppq, sonare_c_detail::kPublicPpqDomain, "loop_length_ppq");
        util::check::within(loop_crossfade_ppq, sonare_c_detail::kPublicPpqDomain,
                            "loop_crossfade_ppq");
      });
      err != SONARE_OK) {
    return err;
  }
  mode = admitted_ordinal_to_enum<arr::LoopMode>(loop_mode);
  if (project->history.project().find_clip(clip_id) == nullptr) {
    return refuse_unknown("clip_id", "a clip");
  }
  auto command =
      std::make_unique<arr::SetClipLoop>(clip_id, mode, loop_length_ppq, loop_crossfade_ppq);
  if (!project->history.apply(std::move(command))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 clip_id, loop_mode, loop_length_ppq,
                                                 loop_crossfade_ppq);
#endif
}

SonareError sonare_project_set_clip_source(SonareProject* project, uint32_t clip_id,
                                           uint32_t source_id) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] {
        check_nonzero_id(clip_id, "clip_id");
        check_nonzero_id(source_id, "source_id");
      });
      err != SONARE_OK) {
    return err;
  }
  if (project->history.project().find_clip(clip_id) == nullptr) {
    return refuse_unknown("clip_id", "a clip");
  }
  if (!project->history.project().has_source(source_id)) {
    return refuse_unknown("source_id", "a source");
  }
  {
    const arr::EditClip* clip = project->history.project().find_clip(clip_id);
    const arr::Track* track = project->history.project().find_track(clip->track_id);
    const arr::ClipSource* source = project->history.project().find_source(source_id);
    if (track != nullptr && source != nullptr) {
      if (const SonareError err = check_track_accepts_source_kind(
              track->kind, arr::source_kind(*source), "source_id", false);
          err != SONARE_OK) {
        return err;
      }
    }
  }
  auto command = std::make_unique<arr::SetClipSource>(clip_id, source_id);
  if (!project->history.apply(std::move(command))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 clip_id, source_id);
#endif
}

SonareError sonare_project_duplicate_clip(SonareProject* project, uint32_t clip_id,
                                          double new_start_ppq, uint32_t* out_new_clip_id) {
  SONARE_C_API_ENTRY;
#if defined(SONARE_WITH_ARRANGEMENT)
  if (out_new_clip_id) *out_new_clip_id = 0;
  SONARE_C_REQUIRE_NONNULL(project);
  SONARE_C_TRY
  if (const SonareError err = run_validation([&] {
        check_nonzero_id(clip_id, "clip_id");
        util::check::within(new_start_ppq, sonare_c_detail::kPublicPpqDomain, "new_start_ppq");
      });
      err != SONARE_OK) {
    return err;
  }
  if (project->history.project().find_clip(clip_id) == nullptr) {
    return refuse_unknown("clip_id", "a clip");
  }
  auto command = std::make_unique<arr::DuplicateClip>(clip_id, new_start_ppq);
  if (!project->history.apply(std::move(command))) {
    return refuse_with(SONARE_ERROR_INVALID_STATE, "the edit was not applied");
  }
  if (out_new_clip_id) {
    if (project->history.project().clips().empty()) {
      return refuse_with(SONARE_ERROR_INVALID_STATE,
                         "the project holds no clip after the duplicate");
    }
    *out_new_clip_id = project->history.project().clips().back().id;
  }
  return SONARE_OK;
  SONARE_C_CATCH
#else
  if (out_new_clip_id) *out_new_clip_id = {};
  return sonare_c_detail::refuse_not_compiled_in(sonare_c_detail::Feature::kArrangement, project,
                                                 clip_id, new_start_ppq, out_new_clip_id);
#endif
}
