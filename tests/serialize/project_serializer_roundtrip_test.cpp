/// @file project_serializer_roundtrip_test.cpp
/// @brief project serializer byte-equality, round-trip fidelity, unknown-key refusal, and
///        AssistSidecar lossless tests for the project serializer.

#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "arrangement/edit_command.h"
#include "arrangement/edit_model.h"
#include "arrangement/edit_source.h"
#include "arrangement/harmonic_timeline.h"
#include "automation/automation_lane.h"
#include "mixing/api/scene.h"
#if defined(SONARE_WITH_ASSIST)
#include "midi/assist/modules/chord_tone_generator.h"
#include "midi/assist/modules/diatonic_harmonizer.h"
#endif
#include "serialize/project_serializer.h"
#include "serialize/project_serializer_internal.h"
#include "serialize/project_serializer_private.h"
#include "transport/tempo_map.h"
#include "util/exception.h"
#include "util/json.h"

using namespace sonare;
using namespace sonare::arrangement;
using sonare::serialize::project_from_json;
using sonare::serialize::project_to_json;

namespace {

// Compile-time aggregate field count, so an equality helper below can assert it
// compares every field of the type it claims to. Mirrors the canonical probe in
// src/mastering/api/param_field_tables.h, duplicated rather than included
// because that header sits behind SONARE_WITH_MASTERING and a serialize test
// must not depend on it.
//
// Two limits, stated here once for every assert below. It counts fields, not
// names: two same-typed fields swapping meaning stays invisible, and so does a
// rename. And it reaches plain aggregates only -- three comparison targets here
// are not aggregates (automation::AutomationLane, mixing::api::Insert,
// mixing::api::Bus), each of which carries its own guard and its own written
// exclusion beside its eq() helper.
template <typename Aggregate>
struct AnyField {
  template <typename Field>
  operator Field() const {  // NOLINT(google-explicit-constructor)
    return Field{};
  }
};

template <typename Aggregate, typename Indices, typename = void>
struct BraceInitializableWith : std::false_type {};

template <typename Aggregate, std::size_t... I>
struct BraceInitializableWith<Aggregate, std::index_sequence<I...>,
                              std::void_t<decltype(Aggregate{(void(I), AnyField<Aggregate>{})...})>>
    : std::true_type {};

// Brace initialization accepts any count up to the field count and rejects
// anything beyond it, so the largest accepted count is the answer.
template <typename Aggregate, std::size_t N = 0>
constexpr std::size_t field_count() {
  static_assert(std::is_aggregate_v<Aggregate>,
                "field_count requires a plain aggregate: no base classes, no user-declared "
                "constructor, no private members");
  if constexpr (BraceInitializableWith<Aggregate, std::make_index_sequence<N + 1>>::value) {
    return field_count<Aggregate, N + 1>();
  } else {
    return N;
  }
}

// Builds a representative project exercising every serialized field group:
// an audio clip + a MIDI clip + an automation lane + markers + a rich
// HarmonicTimeline (extensions / slash bass / Roman) + a mixer Scene + two
// AssistSidecars (one with a binary payload).
struct Fixture {
  Project project;
  MidiContentStore midi;
};

Fixture make_fixture() {
  Fixture f;
  Project& p = f.project;
  p.set_sample_rate(48000.0);
  p.set_overlap_policy(OverlapPolicy::kAllow);

  // Tempo + time signature.
  transport::TempoSegment seg;
  seg.start_ppq = 0.0;
  seg.bpm = 128.5;
  seg.end_bpm = 140.25;
  p.set_tempo_segments({seg});
  transport::TimeSignatureSegment ts;
  ts.start_ppq = 0.0;
  ts.time_sig.numerator = 7;
  ts.time_sig.denominator = 8;
  p.set_time_signatures({ts});

  // Audio source + MIDI source.
  AudioSourceRef audio;
  audio.uri = "file:///host/local/path with spaces & \"quotes\".wav";
  audio.channel_count = 2;
  audio.sample_rate_hint = 44100.0;
  audio.storage_handle_id = 9;
  const SourceId audio_sid = p.add_audio_source(audio);

  MidiSourceRef midi_src;
  midi_src.name = "lead synth";
  midi_src.channel_hint = 3;
  const SourceId midi_sid = p.add_midi_source(midi_src);

  // Audio track with an automation lane.
  Track atrack;
  atrack.name = "Audio";
  atrack.kind = Track::Kind::kAudio;
  atrack.channel_strip_ref = "strip.audio";
  atrack.output_target = "bus.main";
  // Non-default on every remaining field, so a decoder that drops one is not
  // masked by the field's default happening to match.
  atrack.gain = 0.6f;
  atrack.pan = -0.35f;
  atrack.mute = true;
  atrack.solo = true;
  automation::AutomationLane lane(42);
  lane.set_points({{0.0, 0.1f, automation::CurveType::Linear},
                   {480.0, 0.9f, automation::CurveType::SCurve},
                   {960.0, 0.25f, automation::CurveType::Exponential}});
  atrack.automation_lanes.push_back(lane);
  const TrackId atid = p.add_track(atrack);

  Track mtrack;
  mtrack.name = "MIDI";
  mtrack.kind = Track::Kind::kMidi;
  mtrack.channel_strip_ref = "strip.midi";
  mtrack.gain = 1.4f;
  mtrack.pan = 0.8f;
  mtrack.mute = true;
  mtrack.solo = true;
  mtrack.midi_destination_id = 7;
  const TrackId mtid = p.add_track(mtrack);

  // Audio clip with fades + split comp + warp ref. Loop fields live on the
  // separate looped clip below because the edit API rejects split comp lanes
  // under LOOP.
  EditClip aclip;
  aclip.track_id = atid;
  aclip.source_id = audio_sid;
  aclip.start_ppq = 0.0;
  aclip.length_ppq = 1920.0;
  aclip.source_offset_ppq = 120.0;
  aclip.gain = 0.75f;
  aclip.fade_in = {64.0, FadeCurve::kEqualPower};
  aclip.fade_out = {128.0, FadeCurve::kLogarithmic};
  aclip.source_offset_seconds = 0.875;
  aclip.warp_ref_id = 5;
  aclip.warp_mode = WarpMode::kTempoSync;
  aclip.takes = {{1, 0, 120.0, "take A"}, {2, audio_sid, 360.0, "take B"}};
  aclip.takes[0].source_offset_seconds = 0.875;
  aclip.takes[1].source_offset_seconds = 1.625;
  aclip.takes[1].partial = true;
  aclip.active_take_id = 1;
  // The second segment carries a non-zero crossfade so the seam field round-trips
  // as itself; the first cannot, having nothing in front of it to fade over.
  aclip.comp_segments = {{0.0, 480.0, 1, 0.0}, {480.0, 960.0, 2, 120.0}};
  const ClipId aclip_id = p.add_clip(aclip);

  // Non-looped clip carrying internal comp render geometry (schema 4); a looped
  // clip may not hold hidden comp overlap.
  EditClip rclip = aclip;
  rclip.start_ppq = 4000.0;
  rclip.loop_mode = LoopMode::kOff;
  rclip.comp_render_parts = {
      {0.0, 960.0, 0.0, 960.0, 1, 0.0, 120.0},
      {720.0, 1920.0, 720.0, 1920.0, 2, 120.0, 0.0},
  };
  REQUIRE(p.add_clip(rclip) != 0);

  // A looped clip keeps the loop mode, length, crossfade, and physical anchor
  // coverage while remaining in the state SetClipLoop can author.
  EditClip lclip;
  lclip.track_id = atid;
  lclip.source_id = audio_sid;
  lclip.start_ppq = 8000.0;
  lclip.length_ppq = 1920.0;
  lclip.loop_mode = LoopMode::kLoop;
  lclip.loop_length_ppq = 960.0;
  lclip.loop_crossfade_ppq = 48.0;
  lclip.loop_anchor = LoopAnchor{1.75, 0.375};
  REQUIRE(p.add_clip(lclip) != 0);

  WarpMapRef warp;
  warp.id = 5;
  warp.name = "audio warp";
  warp.anchors = {{0.0, 0.0}, {48000.0, 44100.0}, {96000.0, 90000.0}};
  REQUIRE(p.set_warp_map(warp));

  // MIDI clip.
  EditClip mclip;
  mclip.track_id = mtid;
  mclip.source_id = midi_sid;
  mclip.start_ppq = 0.0;
  mclip.length_ppq = 960.0;
  const ClipId mclip_id = p.add_clip(mclip);

  // MIDI content store for the MIDI clip.
  MidiClipEventList events;
  events.push_back({0.0, 0x2090403C, 0x00000040});
  events.push_back({240.0, 0x2080403C, 0x00000000});
  events.push_back({480.0, 0x2090443C, 0x0000007F});
  f.midi.events[mclip_id] = events;
  (void)aclip_id;

  // Markers (owned names), including a structured key-signature marker so the
  // kind / key-signature fields are exercised by the round-trip.
  p.add_marker(0.0, "Intro");
  p.add_marker(1920.0, "Verse \"A\"");
  p.add_marker(3840.0, "Bb major", /*kind=*/4, /*key_fifths=*/-2, /*key_minor=*/false);
  p.add_marker(5760.0, "lyric", /*kind=*/2);

  // Rich harmonic timeline.
  KeySegment key;
  key.start_ppq = 0.0;
  key.end_ppq = 1920.0;
  key.tonic_pc = 9;  // A
  key.mode = KeyMode::kMinor;
  p.annotation().keys.push_back(key);

  ChordSymbol c1;
  c1.start_ppq = 0.0;
  c1.end_ppq = 480.0;
  c1.root_pc = 9;
  c1.quality = arrangement::ChordQuality::kMinor;
  c1.extensions = {7, 9, 11};
  c1.slash_bass_pc = 4;  // /E
  c1.roman_numeral = "i9";
  c1.modulation_boundary = true;
  p.annotation().chords.push_back(c1);

  ChordSymbol c2;
  c2.start_ppq = 480.0;
  c2.end_ppq = 960.0;
  c2.root_pc = 4;
  c2.quality = arrangement::ChordQuality::kDominant;
  c2.extensions = {7, 13};
  c2.roman_numeral = "V7/iv";
  p.annotation().chords.push_back(c2);

  p.annotation().tempo_confidence = 0.875f;
  p.annotation().sections.push_back({0.0, 960.0, "Verse"});
  p.annotation().onsets.push_back({12.5, 0.9f});

  // Mixer Scene.
  mixing::api::Scene& scene = p.scene();
  scene.version = 2;
  mixing::api::Strip s;
  s.id = "strip.audio";
  s.fader_db = -3.5f;
  s.pan = 0.25f;
  s.muted = false;
  // Surround + VCA persistence (regression guard: these once round-tripped to
  // their defaults because the project serializer's local scene walker dropped
  // them).
  s.vca_offset_db = -1.25f;
  s.surround_pan.azimuth = 0.5f;
  s.surround_pan.divergence = 0.3f;
  s.surround_pan.lfe = 0.2f;
  // Metering travels with the scene and is compared by eq(); drive it off the
  // full-metering default so the round-trip actually carries the object.
  s.metering.lufs = false;
  s.metering.true_peak_oversample = 8;
  mixing::api::Insert strip_insert;
  strip_insert.slot = mixing::api::InsertSlot::PreFader;
  strip_insert.processor_name = "sonare.eq";
  strip_insert.params_json = "{\"gainDb\":-1.5}";
  s.inserts.push_back(strip_insert);
  mixing::api::Send send;
  send.id = "send.reverb";
  send.destination_bus_id = "bus.fx";
  send.send_db = -6.0f;
  send.timing = mixing::api::SendTiming::PostFader;
  s.sends.push_back(send);
  // Strip EQ travels with the scene and is compared by eq(); non-default on
  // both enabled and the bands so a decoder dropping either is not masked by
  // a coincidental match with the identity.
  s.eq.enabled = false;
  mastering::eq::EqBand strip_band;
  strip_band.type = mastering::eq::EqBandType::LowShelf;
  strip_band.frequency_hz = 120.0f;
  strip_band.gain_db = -2.0f;
  strip_band.enabled = true;
  s.eq.bands.push_back(strip_band);
  scene.strips.push_back(s);
  mixing::api::Bus master("bus.main", "master");
  master.layout = ChannelLayout::FivePointOne;  // surround bus layout must persist
  // Bus output trim / width / polarity persistence (regression guard: these once
  // round-tripped to their defaults because the project serializer's bus walker
  // dropped them, so a reloaded project rendered differently from the saved one).
  master.input_trim_db = -2.5f;
  master.polarity_invert_left = true;
  // Bus pan and width are rejected at a non-default value on a >2-channel
  // layout, so a surround master exercises the EQ field only; bus.fx below is
  // stereo and carries the pan and width fields instead.
  mastering::eq::EqBand master_band;
  master_band.type = mastering::eq::EqBandType::HighShelf;
  master_band.frequency_hz = 8000.0f;
  master_band.gain_db = 1.5f;
  master_band.enabled = true;
  master.eq.bands.push_back(master_band);
  mixing::api::Insert master_insert;
  master_insert.slot = mixing::api::InsertSlot::PostFader;
  master_insert.processor_name = "sonare.compressor";
  master_insert.params_json = "{\"thresholdDb\":-12}";
  master_insert.sidechain_key = "strip.audio";
  master.inserts.push_back(master_insert);
  scene.buses.push_back(master);
  mixing::api::Bus fx("bus.fx", "aux");
  fx.width = 1.5f;
  fx.polarity_invert_right = true;
  // Bus pan persistence (stereo, so a non-default pan is legal here).
  fx.pan = 0.5f;
  fx.pan_mode = 2;
  fx.dual_pan_left = -0.75f;
  fx.dual_pan_right = 0.75f;
  fx.pan_law = 3;
  scene.buses.push_back(fx);

  // Two assist sidecars: one JSON-ish text payload, one true binary payload
  // (includes a NUL and high bytes that are not valid UTF-8).
  AssistSidecar text_sidecar;
  text_sidecar.module_id = "midi-sketch";
  text_sidecar.schema_version = 3;
  const std::string text = "{\"blueprint\":\"verse\",\"seed\":42}";
  text_sidecar.payload.assign(text.begin(), text.end());
  text_sidecar.target_track_id = mtid;
  text_sidecar.region_start_ppq = 0.0;
  text_sidecar.region_end_ppq = 960.0;
  p.add_assist_sidecar(text_sidecar);

  AssistSidecar binary_sidecar;
  binary_sidecar.module_id = "unregistered.module.xyz";
  binary_sidecar.schema_version = 99;  // unknown schema version
  binary_sidecar.payload = {0x00, 0x01, 0xFF, 0xFE, 0x80, 0x7F, 0x00, 0xAB, 0xCD};
  p.add_assist_sidecar(binary_sidecar);

  return f;
}

// ---- Deep field comparisons (the model types lack operator==) -------------

bool eq(const transport::TempoSegment& a, const transport::TempoSegment& b) {
  return a.start_ppq == b.start_ppq && a.bpm == b.bpm && a.start_sample == b.start_sample &&
         a.end_bpm == b.end_bpm;
}
// end_ppq is populated during normalization rather than supplied or serialized,
// so eq() skips it on purpose; the count still pins the field list.
static_assert(field_count<transport::TempoSegment>() == 5,
              "TempoSegment gained or lost a field: add it to eq(const transport::TempoSegment&) "
              "above and update this count");

bool eq(const automation::AutomationLane& a, const automation::AutomationLane& b) {
  if (a.lane_id() != b.lane_id() || a.target_param_id() != b.target_param_id() ||
      a.target_kind() != b.target_kind())
    return false;
  if (a.points().size() != b.points().size()) return false;
  for (size_t i = 0; i < a.points().size(); ++i) {
    if (a.points()[i].ppq != b.points()[i].ppq) return false;
    if (a.points()[i].value != b.points()[i].value) return false;
    if (a.points()[i].curve_to_next != b.points()[i].curve_to_next) return false;
  }
  return true;
}
// AutomationLane is a class with private members, so field_count cannot reach
// it. Pin a lower bound on its value-bearing members and compare each through
// eq() above.
static_assert(sizeof(automation::AutomationLane) >=
                  2u * sizeof(uint32_t) + sizeof(automation::AutomationTargetKind) +
                      sizeof(automation::AutomationTargetIdentity) +
                      sizeof(std::vector<automation::Breakpoint>),
              "AutomationLane gained, lost, or reordered a member: if it gained one, add it to "
              "eq(const automation::AutomationLane&) above, then update this member list");
// Its payload type is an aggregate, so that half is pinned exactly.
static_assert(field_count<automation::Breakpoint>() == 3,
              "Breakpoint gained or lost a field: compare it in "
              "eq(const automation::AutomationLane&) above and update this count");

bool eq(const Track& a, const Track& b) {
  if (a.id != b.id || a.name != b.name || a.kind != b.kind) return false;
  if (a.gain != b.gain || a.pan != b.pan) return false;
  if (a.mute != b.mute || a.solo != b.solo) return false;
  if (a.channel_strip_ref != b.channel_strip_ref || a.output_target != b.output_target)
    return false;
  if (a.midi_destination_id != b.midi_destination_id) return false;
  if (a.automation_lanes.size() != b.automation_lanes.size()) return false;
  for (size_t i = 0; i < a.automation_lanes.size(); ++i) {
    if (!eq(a.automation_lanes[i], b.automation_lanes[i])) return false;
  }
  return true;
}
// Adding a field to Track without adding it to eq() above leaves this test
// green while no longer preserving all fields, which is the defect this file
// exists to catch. The count makes that a compile error instead.
static_assert(field_count<Track>() == 11,
              "Track gained or lost a field: add it to eq(const Track&) above, then update this "
              "count and set it to a non-default value in make_fixture()");

bool eq(const SectionSegment& a, const SectionSegment& b) {
  return a.start_ppq == b.start_ppq && a.end_ppq == b.end_ppq && a.label == b.label;
}
static_assert(field_count<SectionSegment>() == 3,
              "SectionSegment gained or lost a field: add it to eq(const SectionSegment&) above "
              "and update this count");

bool eq(const OnsetMarker& a, const OnsetMarker& b) {
  return a.ppq == b.ppq && a.confidence == b.confidence;
}
static_assert(field_count<OnsetMarker>() == 2,
              "OnsetMarker gained or lost a field: add it to eq(const OnsetMarker&) above and "
              "update this count");

bool eq(const EditClip& a, const EditClip& b) {
  return a.id == b.id && a.track_id == b.track_id && a.source_id == b.source_id &&
         a.start_ppq == b.start_ppq && a.length_ppq == b.length_ppq &&
         a.source_offset_ppq == b.source_offset_ppq &&
         a.source_offset_seconds == b.source_offset_seconds && a.gain == b.gain &&
         a.fade_in.length_ppq == b.fade_in.length_ppq && a.fade_in.curve == b.fade_in.curve &&
         a.fade_out.length_ppq == b.fade_out.length_ppq && a.fade_out.curve == b.fade_out.curve &&
         a.loop_mode == b.loop_mode && a.loop_length_ppq == b.loop_length_ppq &&
         a.loop_crossfade_ppq == b.loop_crossfade_ppq && a.loop_anchor == b.loop_anchor &&
         a.warp_ref_id == b.warp_ref_id && a.warp_mode == b.warp_mode && a.takes == b.takes &&
         a.active_take_id == b.active_take_id && a.comp_segments == b.comp_segments &&
         a.comp_render_parts == b.comp_render_parts;
}
static_assert(field_count<EditClip>() == 20,
              "EditClip gained or lost a field: add it to eq(const EditClip&) above, then update "
              "this count and set it to a non-default value in make_fixture()");
// Types the helper above reaches into: ClipFade field by field, ClipTake and
// ClipCompSegment through their own operator==. A field added to one of those
// and not to its operator== is just as silent, so pin their counts here too.
static_assert(field_count<ClipFade>() == 2,
              "ClipFade gained or lost a field: compare it in eq(const EditClip&) above and update "
              "this count");
static_assert(field_count<ClipTake>() == 6,
              "ClipTake gained or lost a field: add it to ClipTake::operator== and update this "
              "count");
static_assert(field_count<LoopAnchor>() == 2,
              "LoopAnchor gained or lost a field: compare it in eq(const EditClip&) above and "
              "update this count");
static_assert(field_count<ClipCompSegment>() == 4,
              "ClipCompSegment gained or lost a field: add it to ClipCompSegment::operator== and "
              "update this count");
static_assert(field_count<ClipCompRenderPart>() == 8,
              "ClipCompRenderPart gained or lost a field: add it to its equality operator and "
              "update this count");

bool eq(const ChordSymbol& a, const ChordSymbol& b) {
  return a.start_ppq == b.start_ppq && a.end_ppq == b.end_ppq && a.root_pc == b.root_pc &&
         a.quality == b.quality && a.extensions == b.extensions &&
         a.slash_bass_pc == b.slash_bass_pc && a.roman_numeral == b.roman_numeral &&
         a.modulation_boundary == b.modulation_boundary;
}
static_assert(field_count<ChordSymbol>() == 8,
              "ChordSymbol gained or lost a field: add it to eq(const ChordSymbol&) above, then "
              "update this count and set it to a non-default value in make_fixture()");

bool eq(const KeySegment& a, const KeySegment& b) {
  return a.start_ppq == b.start_ppq && a.end_ppq == b.end_ppq && a.tonic_pc == b.tonic_pc &&
         a.mode == b.mode;
}
static_assert(field_count<KeySegment>() == 4,
              "KeySegment gained or lost a field: add it to eq(const KeySegment&) above and update "
              "this count");

bool eq(const AssistSidecar& a, const AssistSidecar& b) {
  return a.module_id == b.module_id && a.schema_version == b.schema_version &&
         a.payload == b.payload && a.target_track_id == b.target_track_id &&
         a.region_start_ppq == b.region_start_ppq && a.region_end_ppq == b.region_end_ppq;
}
static_assert(field_count<AssistSidecar>() == 6,
              "AssistSidecar gained or lost a field: add it to eq(const AssistSidecar&) above and "
              "update this count");

bool eq(const WarpMapRef& a, const WarpMapRef& b) {
  return a.id == b.id && a.name == b.name && a.anchors == b.anchors;
}
static_assert(field_count<WarpMapRef>() == 3,
              "WarpMapRef gained or lost a field: add it to eq(const WarpMapRef&) above and update "
              "this count");
static_assert(field_count<WarpAnchorRef>() == 2,
              "WarpAnchorRef gained or lost a field: add it to WarpAnchorRef::operator== and "
              "update this count");

bool eq(const mixing::api::Insert& a, const mixing::api::Insert& b) {
  return a.slot == b.slot && a.processor_name == b.processor_name &&
         a.params_json == b.params_json && a.sidechain_key == b.sidechain_key;
}
// Excluded from field_count: Insert declares a constructor, so is_aggregate_v is
// false and the probe refuses to compile for it. sizeof is not a usable stand-in
// either -- the enum leaves 4 bytes of padding ahead of the strings, and adding a
// bool there was measured to leave sizeof unchanged at 80. The replacement is the
// key census in "scene insert and bus JSON carry one key per struct field",
// which is name-level but sees only fields the encoder knows about.

bool eq(const mixing::api::Send& a, const mixing::api::Send& b) {
  return a.id == b.id && a.destination_bus_id == b.destination_bus_id && a.send_db == b.send_db &&
         a.timing == b.timing;
}
static_assert(field_count<mixing::api::Send>() == 4,
              "Send gained or lost a field: add it to eq(const mixing::api::Send&) above, then "
              "update this count and set it to a non-default value in make_fixture()");

bool eq(const mixing::api::Strip& a, const mixing::api::Strip& b) {
  if (a.id != b.id || a.input_trim_db != b.input_trim_db || a.fader_db != b.fader_db ||
      a.pan != b.pan || a.width != b.width || a.muted != b.muted || a.soloed != b.soloed ||
      a.solo_safe != b.solo_safe || a.pan_mode != b.pan_mode ||
      a.dual_pan_left != b.dual_pan_left || a.dual_pan_right != b.dual_pan_right ||
      a.polarity_invert_left != b.polarity_invert_left ||
      a.polarity_invert_right != b.polarity_invert_right || a.pan_law != b.pan_law ||
      a.channel_delay_samples != b.channel_delay_samples || a.vca_offset_db != b.vca_offset_db ||
      a.source_layout != b.source_layout || a.surround_pan.azimuth != b.surround_pan.azimuth ||
      a.surround_pan.divergence != b.surround_pan.divergence ||
      a.surround_pan.lfe != b.surround_pan.lfe || a.metering.enabled != b.metering.enabled ||
      a.metering.lufs != b.metering.lufs || a.metering.true_peak != b.metering.true_peak ||
      a.metering.true_peak_oversample != b.metering.true_peak_oversample ||
      a.inserts.size() != b.inserts.size() || a.sends.size() != b.sends.size() ||
      a.eq.enabled != b.eq.enabled || a.eq.bands != b.eq.bands) {
    return false;
  }
  for (size_t i = 0; i < a.inserts.size(); ++i) {
    if (!eq(a.inserts[i], b.inserts[i])) return false;
  }
  for (size_t i = 0; i < a.sends.size(); ++i) {
    if (!eq(a.sends[i], b.sends[i])) return false;
  }
  return true;
}
static_assert(field_count<mixing::api::Strip>() == 22,
              "Strip gained or lost a field: add it to eq(const mixing::api::Strip&) above, then "
              "update this count and set it to a non-default value in make_fixture()");
// Both nested structs are compared field by field by the helper above rather
// than through an operator==, so each needs its own count.
static_assert(field_count<mixing::api::SurroundPan>() == 3,
              "SurroundPan gained or lost a field: compare it in eq(const mixing::api::Strip&) "
              "above and update this count");
static_assert(field_count<mixing::api::StripMetering>() == 4,
              "StripMetering gained or lost a field: compare it in eq(const mixing::api::Strip&) "
              "above and update this count");

bool eq(const mixing::api::Bus& a, const mixing::api::Bus& b) {
  if (a.id != b.id || a.role != b.role || a.layout != b.layout ||
      a.input_trim_db != b.input_trim_db || a.width != b.width ||
      a.polarity_invert_left != b.polarity_invert_left ||
      a.polarity_invert_right != b.polarity_invert_right || a.pan != b.pan ||
      a.pan_mode != b.pan_mode || a.dual_pan_left != b.dual_pan_left ||
      a.dual_pan_right != b.dual_pan_right || a.pan_law != b.pan_law ||
      a.eq.enabled != b.eq.enabled || a.eq.bands != b.eq.bands ||
      a.inserts.size() != b.inserts.size()) {
    return false;
  }
  for (size_t i = 0; i < a.inserts.size(); ++i) {
    if (!eq(a.inserts[i], b.inserts[i])) return false;
  }
  return true;
}
// Excluded from field_count for the same reason as Insert: Bus declares a
// constructor. sizeof is likewise no help -- the two bools leave 2 bytes of
// padding ahead of the insert vector, and adding a third was measured to leave
// sizeof unchanged at 88. Covered by the same key census as Insert.

bool eq(const mixing::api::VcaGroup& a, const mixing::api::VcaGroup& b) {
  return a.id == b.id && a.gain_db == b.gain_db && a.members == b.members;
}
static_assert(field_count<mixing::api::VcaGroup>() == 3,
              "VcaGroup gained or lost a field: add it to eq(const mixing::api::VcaGroup&) above "
              "and update this count");

bool eq(const mixing::api::Connection& a, const mixing::api::Connection& b) {
  return a.source == b.source && a.destination == b.destination;
}
static_assert(field_count<mixing::api::Connection>() == 2,
              "Connection gained or lost a field: add it to eq(const mixing::api::Connection&) "
              "above and update this count");

bool eq(const mixing::api::Scene& a, const mixing::api::Scene& b) {
  if (a.version != b.version || a.strips.size() != b.strips.size() ||
      a.buses.size() != b.buses.size() || a.vca_groups.size() != b.vca_groups.size() ||
      a.connections.size() != b.connections.size()) {
    return false;
  }
  for (size_t i = 0; i < a.strips.size(); ++i) {
    if (!eq(a.strips[i], b.strips[i])) return false;
  }
  for (size_t i = 0; i < a.buses.size(); ++i) {
    if (!eq(a.buses[i], b.buses[i])) return false;
  }
  for (size_t i = 0; i < a.vca_groups.size(); ++i) {
    if (!eq(a.vca_groups[i], b.vca_groups[i])) return false;
  }
  for (size_t i = 0; i < a.connections.size(); ++i) {
    if (!eq(a.connections[i], b.connections[i])) return false;
  }
  return true;
}
static_assert(field_count<mixing::api::Scene>() == 5,
              "Scene gained or lost a field: add it to eq(const mixing::api::Scene&) above and "
              "update this count");

void check_project_equal(const Project& a, const Project& b) {
  CHECK(a.sample_rate() == b.sample_rate());
  CHECK(a.overlap_policy() == b.overlap_policy());
  CHECK(eq(a.scene(), b.scene()));

  REQUIRE(a.tempo_segments().size() == b.tempo_segments().size());
  for (size_t i = 0; i < a.tempo_segments().size(); ++i)
    CHECK(eq(a.tempo_segments()[i], b.tempo_segments()[i]));

  REQUIRE(a.time_signatures().size() == b.time_signatures().size());
  for (size_t i = 0; i < a.time_signatures().size(); ++i) {
    CHECK(a.time_signatures()[i].start_ppq == b.time_signatures()[i].start_ppq);
    CHECK(a.time_signatures()[i].time_sig.numerator == b.time_signatures()[i].time_sig.numerator);
    CHECK(a.time_signatures()[i].time_sig.denominator ==
          b.time_signatures()[i].time_sig.denominator);
  }

  REQUIRE(a.sources().size() == b.sources().size());
  for (size_t i = 0; i < a.sources().size(); ++i) {
    CHECK(source_kind(a.sources()[i]) == source_kind(b.sources()[i]));
    CHECK(source_id(a.sources()[i]) == source_id(b.sources()[i]));
  }

  REQUIRE(a.tracks().size() == b.tracks().size());
  for (size_t i = 0; i < a.tracks().size(); ++i) CHECK(eq(a.tracks()[i], b.tracks()[i]));

  REQUIRE(a.clips().size() == b.clips().size());
  for (size_t i = 0; i < a.clips().size(); ++i) CHECK(eq(a.clips()[i], b.clips()[i]));

  REQUIRE(a.warp_maps().size() == b.warp_maps().size());
  for (size_t i = 0; i < a.warp_maps().size(); ++i) CHECK(eq(a.warp_maps()[i], b.warp_maps()[i]));

  REQUIRE(a.markers().size() == b.markers().size());
  for (size_t i = 0; i < a.markers().size(); ++i) {
    CHECK(a.markers()[i].id == b.markers()[i].id);
    CHECK(a.markers()[i].ppq == b.markers()[i].ppq);
    CHECK(a.markers()[i].name == b.markers()[i].name);
    CHECK(a.markers()[i].kind == b.markers()[i].kind);
    CHECK(a.markers()[i].key_fifths == b.markers()[i].key_fifths);
    CHECK(a.markers()[i].key_minor == b.markers()[i].key_minor);
  }

  CHECK(a.annotation().tempo_confidence == b.annotation().tempo_confidence);
  REQUIRE(a.annotation().keys.size() == b.annotation().keys.size());
  for (size_t i = 0; i < a.annotation().keys.size(); ++i)
    CHECK(eq(a.annotation().keys[i], b.annotation().keys[i]));
  REQUIRE(a.annotation().chords.size() == b.annotation().chords.size());
  for (size_t i = 0; i < a.annotation().chords.size(); ++i)
    CHECK(eq(a.annotation().chords[i], b.annotation().chords[i]));
  REQUIRE(a.annotation().sections.size() == b.annotation().sections.size());
  for (size_t i = 0; i < a.annotation().sections.size(); ++i)
    CHECK(eq(a.annotation().sections[i], b.annotation().sections[i]));
  REQUIRE(a.annotation().onsets.size() == b.annotation().onsets.size());
  for (size_t i = 0; i < a.annotation().onsets.size(); ++i)
    CHECK(eq(a.annotation().onsets[i], b.annotation().onsets[i]));

  REQUIRE(a.assist_sidecars().size() == b.assist_sidecars().size());
  for (size_t i = 0; i < a.assist_sidecars().size(); ++i)
    CHECK(eq(a.assist_sidecars()[i], b.assist_sidecars()[i]));
}

}  // namespace

TEST_CASE("project serialize is deterministic and stable across calls", "[serialize]") {
  Fixture f = make_fixture();
  const std::string a = project_to_json(f.project, f.midi);
  const std::string b = project_to_json(f.project, f.midi);
  CHECK(a == b);  // Two independent serializations are byte-identical.

  // Mandatory top-level integer version field is present.
  const auto root = util::json::parse(a);
  REQUIRE(root.is_object());
  REQUIRE(root.contains("version"));
  CHECK(root["version"].as_int() ==
        static_cast<int>(sonare::serialize::SONARE_PROJECT_SCHEMA_VERSION));
}

TEST_CASE("project serialize/deserialize/serialize is byte-identical", "[serialize]") {
  Fixture f = make_fixture();
  const std::string s1 = project_to_json(f.project, f.midi);

  auto result = project_from_json(s1);
  REQUIRE(result.ok());
  CHECK_FALSE(result.has_error());

  const std::string s2 = project_to_json(*result.project, result.midi);
  CHECK(s1 == s2);  // Round-trip is byte-for-byte stable.
}

TEST_CASE("project loader refuses a duplicate sampleRate key", "[serialize]") {
  const auto duplicate =
      project_from_json(R"({"version":7,"sampleRate":44100,"sampleRate":96000})");

  REQUIRE_FALSE(duplicate.ok());
  REQUIRE_FALSE(duplicate.diagnostics.empty());
  CHECK(duplicate.diagnostics.back().code == "malformed_json");
  CHECK(duplicate.diagnostics.back().message.find("duplicate key sampleRate") != std::string::npos);
}

TEST_CASE("opaque automation lanes omit the target kind", "[serialize]") {
  Project project;
  Track track;
  track.kind = Track::Kind::kAudio;
  automation::AutomationLane lane_model(42);
  lane_model.set_points({{0.0, 0.5f, automation::CurveType::Linear}});
  track.automation_lanes.push_back(lane_model);
  REQUIRE(project.add_track(track) != 0);
  const auto root = util::json::parse(project_to_json(project, {}));
  const auto& lane = root["tracks"].as_array()[0]["automationLanes"].as_array()[0];
  CHECK(lane["id"].as_int() == 1);
  CHECK_FALSE(lane.contains("targetKind"));
}

TEST_CASE("typed automation lanes round-trip", "[serialize]") {
  Project project;
  Track track;
  track.kind = Track::Kind::kAudio;
  automation::AutomationLane lane(0, automation::AutomationTargetKind::kTrackFaderDb);
  lane.set_points({{0.0, -3.0f, automation::CurveType::Linear}});
  track.automation_lanes.push_back(lane);
  REQUIRE(project.add_track(track) != 0);

  const std::string json = project_to_json(project, {});
  const auto root = util::json::parse(json);
  const auto& lane_json = root["tracks"].as_array()[0]["automationLanes"].as_array()[0];
  REQUIRE(lane_json["targetKind"].as_string() == "trackFaderDb");

  const auto result = project_from_json(json);
  REQUIRE(result.ok());
  REQUIRE(result.project->tracks().size() == 1);
  REQUIRE(result.project->tracks()[0].automation_lanes.size() == 1);
  CHECK(result.project->tracks()[0].automation_lanes[0].target_kind() ==
        automation::AutomationTargetKind::kTrackFaderDb);
  CHECK(project_to_json(*result.project, result.midi) == json);
}

TEST_CASE("an unknown automation target kind is rejected", "[serialize]") {
  const auto result = project_from_json(
      R"({"version":7,"tracks":[{"id":1,"automationLanes":[{"targetParamId":7,"targetKind":3}]}]})");
  REQUIRE_FALSE(result.ok());
  REQUIRE(result.has_error());
  CHECK(std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                    [](const auto& d) { return d.code == "invalid_format"; }));
}

TEST_CASE("physical clip and take fields round-trip", "[serialize]") {
  const auto make_project = [](bool clip_offset, bool take_offset, bool anchor) {
    Project project;
    Track track;
    track.kind = Track::Kind::kAudio;
    const TrackId tid = project.add_track(track);
    AudioSourceRef audio;
    audio.channel_count = 1;
    const SourceId sid = project.add_audio_source(audio);
    EditClip clip;
    clip.track_id = tid;
    clip.source_id = sid;
    clip.length_ppq = 960.0;
    clip.loop_mode = anchor ? LoopMode::kLoop : LoopMode::kOff;
    if (clip_offset) clip.source_offset_seconds = 0.5;
    if (anchor) clip.loop_anchor = LoopAnchor{2.0, 0.25};
    clip.takes = {{1, sid, 0.0, "take"}};
    if (take_offset) clip.takes[0].source_offset_seconds = 0.75;
    REQUIRE(project.add_clip(clip) != 0);
    return project;
  };

  for (const auto& flags :
       {std::array<bool, 3>{true, false, false}, std::array<bool, 3>{false, true, false},
        std::array<bool, 3>{false, false, true}}) {
    const std::string json = project_to_json(make_project(flags[0], flags[1], flags[2]), {});
    INFO(json);
    const auto loaded = project_from_json(json);
    REQUIRE(loaded.ok());
    CHECK(project_to_json(*loaded.project, loaded.midi) == json);
  }
}

TEST_CASE("a document older than the current schema version is refused", "[serialize]") {
  const std::string current = std::to_string(sonare::serialize::SONARE_PROJECT_SCHEMA_VERSION);
  for (const char* version : {"1", "2", "3", "4", "5", "6"}) {
    INFO("version " << version);
    const auto result =
        project_from_json(std::string(R"({"version":)") + version +
                          R"(,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1}]})");
    REQUIRE_FALSE(result.ok());
    REQUIRE(result.has_error());
    const auto& diagnostic = result.diagnostics.front();
    CHECK(diagnostic.code == "unsupported_schema_version");
    CHECK(diagnostic.message.find("version " + std::string(version)) != std::string::npos);
    CHECK(diagnostic.message.find("(" + current + ")") != std::string::npos);
  }
}

TEST_CASE("a document newer than the current schema version is refused", "[serialize]") {
  const std::string newer = std::to_string(sonare::serialize::SONARE_PROJECT_SCHEMA_VERSION + 1);
  const auto result = project_from_json(R"({"version":)" + newer + "}");
  REQUIRE_FALSE(result.ok());
  CHECK(result.diagnostics.front().code == "unsupported_schema_version");
  CHECK(result.diagnostics.front().message.find("version " + newer) != std::string::npos);
}

TEST_CASE("project round-trip preserves all fields", "[serialize]") {
  Fixture f = make_fixture();
  const std::string s1 = project_to_json(f.project, f.midi);
  auto result = project_from_json(s1);
  REQUIRE(result.ok());

  check_project_equal(f.project, *result.project);
  CHECK(result.midi == f.midi);  // MidiContentStore deep-equal.
}

TEST_CASE("project deserialize rejects an unsupported embedded scene version", "[serialize]") {
  // The embedded mixer scene carries its own version. A value the build does not
  // understand must be rejected (surfaced as a diagnostic, project reset) rather
  // than silently mis-read, mirroring the standalone scene_from_json guard.
  Fixture f = make_fixture();
  f.project.scene().version = 3;  // a future, unsupported scene schema version
  const std::string s = project_to_json(f.project, f.midi);

  auto result = project_from_json(s);
  CHECK_FALSE(result.ok());
  CHECK(result.has_error());
  // The guard surfaces the distinct invalid_format diagnostic, not the generic
  // deserialize_failed, staying symmetric with top-level schema-version handling.
  bool saw_invalid_format = false;
  bool saw_generic_failure = false;
  for (const auto& d : result.diagnostics) {
    if (d.code == "invalid_format") saw_invalid_format = true;
    if (d.code == "deserialize_failed") saw_generic_failure = true;
  }
  CHECK(saw_invalid_format);
  CHECK_FALSE(saw_generic_failure);

  // A current-version scene still round-trips cleanly.
  f.project.scene().version = 2;
  auto ok_result = project_from_json(project_to_json(f.project, f.midi));
  REQUIRE(ok_result.ok());
}

TEST_CASE("project scene JSON uses stable camelCase keys", "[serialize]") {
  Fixture f = make_fixture();
  const auto root = util::json::parse(project_to_json(f.project, f.midi));
  REQUIRE(root.is_object());
  REQUIRE(root["scene"].is_object());
  const auto& scene = root["scene"];

  CHECK(scene.contains("vcaGroups"));
  CHECK_FALSE(scene.contains("vca_groups"));
  REQUIRE(scene["strips"].is_array());
  REQUIRE_FALSE(scene["strips"].as_array().empty());
  const auto& strip = scene["strips"].as_array()[0];
  REQUIRE(strip.is_object());
  CHECK(strip.contains("inputTrimDb"));
  CHECK(strip.contains("faderDb"));
  CHECK(strip.contains("soloSafe"));
  CHECK_FALSE(strip.contains("input_trim_db"));
  CHECK_FALSE(strip.contains("fader_db"));
  CHECK_FALSE(strip.contains("solo_safe"));

  REQUIRE(strip["inserts"].is_array());
  REQUIRE_FALSE(strip["inserts"].as_array().empty());
  const auto& insert = strip["inserts"].as_array()[0];
  REQUIRE(insert.is_object());
  CHECK(insert.contains("processor"));
  CHECK(insert.contains("params"));
  CHECK_FALSE(insert.contains("sidechainKey"));
  CHECK_FALSE(insert.contains("processor_name"));
  CHECK_FALSE(insert.contains("params_json"));
  CHECK_FALSE(insert.contains("sidechain_key"));

  REQUIRE(strip["sends"].is_array());
  REQUIRE_FALSE(strip["sends"].as_array().empty());
  const auto& send = strip["sends"].as_array()[0];
  CHECK(send.contains("destinationBusId"));
  CHECK(send.contains("sendDb"));
  CHECK_FALSE(send.contains("destination_bus_id"));
  CHECK_FALSE(send.contains("send_db"));

  REQUIRE(scene["buses"].is_array());
  REQUIRE_FALSE(scene["buses"].as_array().empty());
  const auto& bus = scene["buses"].as_array()[0];
  REQUIRE(bus.is_object());
  REQUIRE(bus["inserts"].is_array());
  REQUIRE_FALSE(bus["inserts"].as_array().empty());
  const auto& bus_insert = bus["inserts"].as_array()[0];
  REQUIRE(bus_insert.is_object());
  CHECK(bus_insert.contains("sidechainKey"));
  CHECK_FALSE(bus_insert.contains("sidechain_key"));
}

// mixing::api::Insert and mixing::api::Bus declare constructors, so the
// field_count probe cannot reach them (see the exclusions beside their eq()
// helpers). This is their stand-in. Both encoders emit exactly one key per
// struct field once every field is driven off its default, so the emitted key
// set is a name-level census of the struct -- stronger than field_count on the
// naming axis, weaker on coverage: a field added to either type but NOT wired
// into the encoder is invisible here, and that is the part field_count would
// have caught.
TEST_CASE("scene insert and bus JSON carry one key per struct field", "[serialize]") {
  auto key_set = [](const util::json::Value& value) {
    std::vector<std::string> keys;
    for (const auto& entry : value.as_object()) keys.push_back(entry.first);
    return keys;
  };

  Project p;
  MidiContentStore midi;
  mixing::api::Insert insert;
  insert.slot = mixing::api::InsertSlot::PostFader;
  insert.processor_name = "sonare.eq";
  insert.params_json = "{\"gainDb\":1}";
  insert.sidechain_key = "strip.census";

  mixing::api::Strip strip;
  strip.id = "strip.census";
  strip.inserts.push_back(insert);
  p.scene().strips.push_back(strip);

  mixing::api::Bus bus("bus.census", "master");
  bus.layout = ChannelLayout::FivePointOne;
  bus.input_trim_db = -2.0f;
  bus.width = 0.5f;
  bus.polarity_invert_left = true;
  bus.polarity_invert_right = true;
  bus.inserts.push_back(insert);
  p.scene().buses.push_back(bus);

  const auto root = util::json::parse(project_to_json(p, midi));
  REQUIRE(root["scene"].is_object());
  REQUIRE(root["scene"]["strips"].as_array().size() == 1);
  REQUIRE(root["scene"]["buses"].as_array().size() == 1);

  // The key set arrives sorted: util::json::Object is a std::map.
  const auto& insert_json = root["scene"]["strips"].as_array()[0]["inserts"].as_array()[0];
  REQUIRE(insert_json.is_object());
  CHECK(key_set(insert_json) ==
        std::vector<std::string>{"params", "processor", "sidechainKey", "slot"});

  const auto& bus_json = root["scene"]["buses"].as_array()[0];
  REQUIRE(bus_json.is_object());
  CHECK(key_set(bus_json) == std::vector<std::string>{"id", "inputTrimDb", "inserts", "layout",
                                                      "polarityInvertLeft", "polarityInvertRight",
                                                      "role", "width"});

  // Strip is a plain aggregate (field_count reaches it above), but its EQ and
  // pan fields are all at their default here, so this pins the same thing
  // field_count cannot: that the writer omits "eq" (and every other
  // conditional key) when nothing set it, alongside every field it always
  // emits.
  const auto& strip_json = root["scene"]["strips"].as_array()[0];
  REQUIRE(strip_json.is_object());
  CHECK(key_set(strip_json) ==
        std::vector<std::string>{"channelDelaySamples", "dualPanLeft", "dualPanRight", "faderDb",
                                 "id", "inputTrimDb", "inserts", "muted", "pan", "panLaw",
                                 "panMode", "polarityInvertLeft", "polarityInvertRight", "sends",
                                 "soloSafe", "soloed", "vcaOffsetDb", "width"});
}

TEST_CASE("project scene deserializer refuses snake_case scene keys and non-token values",
          "[serialize]") {
  struct Case {
    const char* strip;
    const char* expected;
  };
  const Case cases[] = {
      {R"({"id":"a","input_trim_db":1.5})", "unknown key scene.strips[0].input_trim_db (expected "},
      {R"({"id":"a","pan_mode":"balance"})", "unknown key scene.strips[0].pan_mode (expected "},
      {R"({"id":"a","panMode":2})",
       "scene.strips[0].panMode must be one of balance, stereoPan, dualPan"},
      {R"({"id":"a","panLaw":3})",
       "scene.strips[0].panLaw must be one of const3Db, const4.5Db, const6Db, linear0Db"},
      {R"({"id":"a","sends":[{"id":"s","timing":"pre"}]})",
       "scene.strips[0].sends[0].timing must be one of preFader, postFader"},
      {R"({"id":"a","sends":[{"id":"s","destination_bus_id":"bus"}]})",
       "unknown key scene.strips[0].sends[0].destination_bus_id (expected "},
      {R"({"id":"a","inserts":[{"processor_name":"gain"}]})",
       "unknown key scene.strips[0].inserts[0].processor_name (expected "},
      {R"({"id":"a","inserts":[{"processor":"gain","params_json":"{}"}]})",
       "unknown key scene.strips[0].inserts[0].params_json (expected "},
      {R"({"id":"a","inserts":[{"processor":"gain","params":"{}"}]})",
       "scene.strips[0].inserts[0].params must be an object"},
      {R"({"id":"a","inserts":[{"processor":"gain","sidechain_key":"k"}]})",
       "unknown key scene.strips[0].inserts[0].sidechain_key (expected "},
  };
  for (const Case& c : cases) {
    INFO(c.strip);
    const std::string document =
        std::string(R"({"version":7,"scene":{"version":2,"strips":[)") + c.strip + "]}}";
    const auto result = project_from_json(document);
    REQUIRE_FALSE(result.ok());
    REQUIRE_FALSE(result.diagnostics.empty());
    CHECK(result.diagnostics.back().code == "invalid_format");
    const std::string& message = result.diagnostics.back().message;
    if (std::string(c.expected).rfind("unknown key ", 0) == 0) {
      CHECK(message.rfind(c.expected, 0) == 0);
    } else {
      CHECK(message == c.expected);
    }
  }

  const auto top_level =
      project_from_json(R"({"version":7,"scene":{"version":2,"vca_groups":[{"id":"v"}]}})");
  REQUIRE_FALSE(top_level.ok());
  CHECK(top_level.diagnostics.back().message ==
        "unknown key scene.vca_groups (expected buses, connections, strips, vcaGroups, version)");
}

TEST_CASE("project deserialize preserves next id counters without gaps", "[serialize]") {
  Fixture f = make_fixture();
  const std::string s = project_to_json(f.project, f.midi);
  auto decoded = project_from_json(s);
  REQUIRE(decoded.ok());
  Project& p = *decoded.project;

  SourceId max_source = 0;
  for (const auto& src : p.sources()) max_source = std::max(max_source, source_id(src));
  TrackId max_track = 0;
  for (const auto& track : p.tracks()) max_track = std::max(max_track, track.id);
  ClipId max_clip = 0;
  for (const auto& clip : p.clips()) max_clip = std::max(max_clip, clip.id);
  uint32_t max_marker = 0;
  for (const auto& marker : p.markers()) max_marker = std::max(max_marker, marker.id);

  AudioSourceRef audio;
  const SourceId new_source = p.add_audio_source(audio);
  CHECK(new_source == max_source + 1);

  Track track;
  track.kind = Track::Kind::kAudio;
  const TrackId new_track = p.add_track(track);
  CHECK(new_track == max_track + 1);

  p.set_overlap_policy(OverlapPolicy::kAllow);
  EditClip clip;
  clip.track_id = new_track;
  clip.source_id = new_source;
  clip.start_ppq = 0.0;
  clip.length_ppq = 1.0;
  const ClipId new_clip = p.add_clip(clip);
  CHECK(new_clip == max_clip + 1);

  const uint32_t new_marker = p.add_marker(0.0, "next");
  CHECK(new_marker == max_marker + 1);
}

TEST_CASE("a key no record reads is refused by its path at every level",
          "[serialize][project-unknown-keys]") {
  const auto doc = [](const std::string& body) {
    return std::string(R"({"version":7,)") + body + "}";
  };
  const struct {
    std::string document;
    const char* path;
  } kCases[] = {
      {R"({"version":7,"future_feature":1})", "future_feature"},
      {doc(R"("tempoSegments":[{"startPpq":0,"bpm":120,"x":1}])"), "tempoSegments[0].x"},
      {doc(R"("timeSignatures":[{"startPpq":0,"x":1}])"), "timeSignatures[0].x"},
      {doc(R"("sources":[{"kind":"audio","id":1,"x":1}])"), "sources[0].x"},
      {doc(R"("sources":[{"kind":"midi","id":1,"uri":"a.wav"}])"), "sources[0].uri"},
      {doc(R"("tracks":[{"id":1},{"id":2,"x":1}])"), "tracks[1].x"},
      {doc(R"("tracks":[{"id":1,"automationLanes":[{"targetParamId":1,"x":1}]}])"),
       "tracks[0].automationLanes[0].x"},
      {doc(R"("tracks":[{"id":1,"automationLanes":[{"points":[{"ppq":0,"x":1}]}]}])"),
       "tracks[0].automationLanes[0].points[0].x"},
      {doc(R"("clips":[{"id":1,"x":1}])"), "clips[0].x"},
      {doc(R"("clips":[{"id":1,"fadeOut":{"curve":"linear","x":1}}])"), "clips[0].fadeOut.x"},
      {doc(R"("clips":[{"id":1,"takes":[{"id":1,"x":1}]}])"), "clips[0].takes[0].x"},
      {doc(R"("clips":[{"id":1,"compSegments":[{"takeId":1,"x":1}]}])"),
       "clips[0].compSegments[0].x"},
      {doc(R"("clips":[{"id":1,"compRenderParts":[{"takeId":1,"x":1}]}])"),
       "clips[0].compRenderParts[0].x"},
      {doc(R"("warpMaps":[{"id":1,"anchors":[{"warpSample":0,"x":1}]}])"),
       "warpMaps[0].anchors[0].x"},
      {doc(R"("partRigs":[{"destinationId":1,"inserts":[{"processor":"a","x":1}]}])"),
       "partRigs[0].inserts[0].x"},
      {doc(R"("markers":[{"id":1,"x":1}])"), "markers[0].x"},
      {doc(R"("annotation":{"x":1})"), "annotation.x"},
      {doc(R"("annotation":{"chords":[{"startPpq":0,"x":1}]})"), "annotation.chords[0].x"},
      {doc(R"("annotation":{"onsets":[{"ppq":0,"x":1}]})"), "annotation.onsets[0].x"},
      {doc(R"("midiContent":{"4":[{"ppq":0,"x":1}]})"), "midiContent.4[0].x"},
      {doc(R"("assistSidecars":[{"moduleId":"a.b","x":1}])"), "assistSidecars[0].x"},
  };
  for (const auto& c : kCases) {
    CAPTURE(c.document);
    const auto refused = project_from_json(c.document);
    CHECK_FALSE(refused.ok());
    CHECK_FALSE(refused.project.has_value());
    REQUIRE_FALSE(refused.diagnostics.empty());
    CHECK(refused.diagnostics.back().code == "invalid_format");
    const std::string prefix = std::string("unknown key ") + c.path + " (expected ";
    CHECK(refused.diagnostics.back().message.find(prefix) == 0);
  }

  const auto tempo = project_from_json(doc(R"("tempoSegments":[{"zzz":1,"aaa":2}])"));
  REQUIRE_FALSE(tempo.ok());
  REQUIRE_FALSE(tempo.diagnostics.empty());
  CHECK(tempo.diagnostics.back().message ==
        "unknown key tempoSegments[0].aaa (expected bpm, endBpm, startPpq, startSample)");

  // The embedded scene refuses through its own reader, with paths from the project root.
  const auto scene = project_from_json(doc(R"("scene":{"version":2,"strips":[{"id":"a","x":1}]})"));
  CHECK_FALSE(scene.ok());
  REQUIRE_FALSE(scene.diagnostics.empty());
  CHECK(scene.diagnostics.back().message.find("unknown key scene.strips[0].x (expected ") == 0);

  // A control character in a key cannot forge a second line.
  const auto forged = project_from_json(doc("\"clips\":[{\"id\":1,\"x\\nunknown\":1}]"));
  REQUIRE_FALSE(forged.diagnostics.empty());
  CHECK(forged.diagnostics.back().message.find('\n') == std::string::npos);
  CHECK(forged.diagnostics.back().message.find("\\x0a") != std::string::npos);
}

TEST_CASE("annotation keys are exempt from the unknown-key refusal",
          "[serialize][project-unknown-keys]") {
  Fixture f = make_fixture();
  auto root = util::json::parse(project_to_json(f.project, f.midi));
  root.as_object()["$schema"] = std::string("project");
  REQUIRE(root["clips"].is_array());
  REQUIRE_FALSE(root["clips"].as_array().empty());
  root.as_object()["clips"].as_array()[0].as_object()["x-note"] = true;
  const auto result = project_from_json(util::json::dump(root));
  REQUIRE(result.ok());
  CHECK_FALSE(result.has_error());
}

TEST_CASE("earlier project field names are refused with the accepted field list",
          "[serialize][project-unknown-keys]") {
  constexpr char kRootKeys[] =
      "annotation, assistSidecars, clips, instruments, markers, midiContent, overlapPolicy, "
      "partRigs, sampleRate, scene, sources, tempoSegments, timeSignatures, tracks, version, "
      "warpMaps";
  constexpr char kClipKeys[] =
      "activeTakeId, compRenderParts, compSegments, fadeIn, fadeOut, gain, id, lengthPpq, "
      "loopCrossfadePpq, loopLengthPpq, loopMode, loopPeriodSec, loopPhaseSec, sourceId, "
      "sourceOffsetPpq, sourceOffsetSec, startPpq, takes, trackId, warpMode, warpRefId";
  const struct {
    const char* document;
    const char* path;
    const char* expected;
  } kCases[] = {
      {R"({"version":7,"sample_rate":48000})", "sample_rate", kRootKeys},
      {R"({"version":7,"clips":[{"id":1,"start_ppq":0}]})", "clips[0].start_ppq", kClipKeys},
      {R"({"version":7,"clips":[{"id":1,"loop_period_seconds":1}]})",
       "clips[0].loop_period_seconds", kClipKeys},
      {R"({"version":7,"tracks":[{"id":1,"automationLanes":[{"target_kind":1}]}]})",
       "tracks[0].automationLanes[0].target_kind",
       "id, insertIndex, paramName, points, processor, sendId, targetKind, targetParamId"},
      {R"({"version":7,"midiContent":{"__sysex_payloads":{}}})", "midiContent.__sysex_payloads",
       "__sysexPayloads, uint32 clip id"},
  };
  for (const auto& c : kCases) {
    CAPTURE(c.document);
    const auto refused = project_from_json(c.document);
    CHECK_FALSE(refused.ok());
    REQUIRE_FALSE(refused.diagnostics.empty());
    CHECK(refused.diagnostics.back().code == "invalid_format");
    CHECK(refused.diagnostics.back().message ==
          std::string("unknown key ") + c.path + " (expected " + c.expected + ")");
  }
}

TEST_CASE("AssistSidecar with unregistered module + binary payload round-trips losslessly",
          "[serialize]") {
  Project p;
  MidiContentStore midi;
  AssistSidecar sidecar;
  sidecar.module_id = "totally.unregistered.module";
  sidecar.schema_version = 0xDEADBEEF;  // unknown / future schema version
  // Every byte value 0..255 so we exercise NUL, high bytes, and non-UTF-8.
  for (int i = 0; i < 256; ++i) sidecar.payload.push_back(static_cast<uint8_t>(i));
  sidecar.target_track_id = 7;
  sidecar.region_start_ppq = 100.0;
  sidecar.region_end_ppq = 200.0;
  p.add_assist_sidecar(sidecar);

  const std::string s1 = project_to_json(p, midi);
  auto result = project_from_json(s1);
  REQUIRE(result.ok());
  REQUIRE(result.project->assist_sidecars().size() == 1);

  const AssistSidecar& restored = result.project->assist_sidecars()[0];
  CHECK(restored.module_id == sidecar.module_id);
  CHECK(restored.schema_version == sidecar.schema_version);
  CHECK(restored.payload == sidecar.payload);  // byte-for-byte payload survival
  CHECK(restored.target_track_id == sidecar.target_track_id);
  CHECK(restored.region_start_ppq == sidecar.region_start_ppq);
  CHECK(restored.region_end_ppq == sidecar.region_end_ppq);

  const std::string s2 = project_to_json(*result.project, result.midi);
  CHECK(s1 == s2);
}

TEST_CASE("AudioSourceRef content_hash round-trips when set", "[serialize]") {
  Project p;
  MidiContentStore midi;
  AudioSourceRef audio;
  audio.uri = "file://x.wav";
  audio.content_hash = "sha256:deadbeef";
  p.add_audio_source(audio);

  const std::string s1 = project_to_json(p, midi);
  // The key is present only because the hash is set.
  CHECK(s1.find("contentHash") != std::string::npos);

  auto result = project_from_json(s1);
  REQUIRE(result.ok());
  REQUIRE(result.project->sources().size() == 1);
  const auto* restored = std::get_if<AudioSourceRef>(&result.project->sources()[0]);
  REQUIRE(restored != nullptr);
  CHECK(restored->content_hash == "sha256:deadbeef");

  const std::string s2 = project_to_json(*result.project, result.midi);
  CHECK(s1 == s2);
}

TEST_CASE("AudioSourceRef without content_hash omits the key (byte-stable)", "[serialize]") {
  Project p;
  MidiContentStore midi;
  AudioSourceRef audio;
  audio.uri = "file://x.wav";  // content_hash left empty (default)
  p.add_audio_source(audio);

  const std::string s = project_to_json(p, midi);
  // Empty hash must NOT appear so existing projects stay byte-identical.
  CHECK(s.find("contentHash") == std::string::npos);

  // Absent hash loads back as empty.
  auto result = project_from_json(s);
  REQUIRE(result.ok());
  REQUIRE(result.project->sources().size() == 1);
  const auto* restored = std::get_if<AudioSourceRef>(&result.project->sources()[0]);
  REQUIRE(restored != nullptr);
  CHECK(restored->content_hash.empty());
}

TEST_CASE("tempo segments are normalized (sorted + deduped) on load", "[serialize]") {
  // Hand-build an out-of-order document with a duplicate start_ppq (last wins).
  util::json::Object root;
  root["version"] = static_cast<double>(sonare::serialize::SONARE_PROJECT_SCHEMA_VERSION);
  util::json::Array tempo;
  auto seg = [](double start, double bpm) {
    util::json::Object o;
    o["startPpq"] = start;
    o["bpm"] = bpm;
    o["startSample"] = 0.0;
    o["endBpm"] = 0.0;
    return util::json::Value(std::move(o));
  };
  tempo.push_back(seg(1920.0, 140.0));
  tempo.push_back(seg(0.0, 120.0));
  tempo.push_back(seg(960.0, 130.0));
  tempo.push_back(seg(960.0, 131.0));  // duplicate tick: this one wins
  root["tempoSegments"] = std::move(tempo);

  auto result = project_from_json(util::json::dump(util::json::Value(std::move(root))));
  REQUIRE(result.ok());
  const auto& segs = result.project->tempo_segments();
  REQUIRE(segs.size() == 3);
  CHECK(segs[0].start_ppq == 0.0);
  CHECK(segs[1].start_ppq == 960.0);
  CHECK(segs[1].bpm == 131.0);  // last writer at the duplicate tick
  CHECK(segs[2].start_ppq == 1920.0);
}

TEST_CASE("project loader refuses tempo below the named floor before normalization",
          "[serialize]") {
  struct Case {
    const char* json;
    const char* code;
    const char* message;
  };
  const Case cases[] = {
      {R"({"version":7,"tempoSegments":[{"startPpq":0,"bpm":1e-8}]})", "invalid_tempo_bpm",
       "tempoSegments[0].bpm must be finite and in [1e-6, 100000]"},
      {R"({"version":7,"tempoSegments":[{"startPpq":0,"bpm":120,"endBpm":1e-8}]})",
       "invalid_tempo_end_bpm", "tempoSegments[0].endBpm must be finite and in [1e-6, 100000]"},
      // Validation precedes sorting and de-duplication, so a later duplicate cannot
      // hide an authored value that the public edit API would refuse.
      {R"json({"version":7,"tempoSegments":[
          {"startPpq":0,"bpm":1e-8}, {"startPpq":0,"bpm":120}]})json",
       "invalid_tempo_bpm", "tempoSegments[0].bpm must be finite and in [1e-6, 100000]"},
  };
  for (const Case& c : cases) {
    const auto result = project_from_json(c.json);
    CAPTURE(c.json);
    CHECK_FALSE(result.ok());
    REQUIRE(result.has_error());
    bool matched = false;
    for (const auto& d : result.diagnostics) {
      if (d.code == c.code && d.message == c.message) matched = true;
    }
    CHECK(matched);

    // The refusal handed to the C ABI is a document refusal, so it carries InvalidFormat.
    std::optional<SonareParameterRefusal> refusal;
    const auto with_refusal = serialize::detail::project_from_json_with_refusal(c.json, &refusal);
    CHECK_FALSE(with_refusal.ok());
    REQUIRE(refusal.has_value());
    CHECK(refusal->code() == ErrorCode::InvalidFormat);
    CHECK(std::string(refusal->what()) == c.message);
  }

  const auto at_floor = project_from_json(R"json({"version":7,"tempoSegments":[
      {"startPpq":0,"bpm":1e-6,"endBpm":1e-6},
      {"startPpq":4,"bpm":120,"endBpm":0}]})json");
  REQUIRE(at_floor.ok());
  REQUIRE(at_floor.project->tempo_segments().size() == 2);
  CHECK(at_floor.project->tempo_segments()[0].bpm == 1.0e-6);
  CHECK(at_floor.project->tempo_segments()[0].end_bpm == 1.0e-6);
  CHECK(at_floor.project->tempo_segments()[1].end_bpm == 0.0);
}

TEST_CASE("invalid project sample rate is rejected with a diagnostic", "[serialize]") {
  for (const char* json :
       {"{\"version\": 7, \"sampleRate\": 0}", "{\"version\": 7, \"sampleRate\": -48000}",
        "{\"version\": 7, \"sampleRate\": 500000}", "{\"version\": 7, \"sampleRate\": 44100.5}"}) {
    auto result = project_from_json(json);
    CHECK_FALSE(result.ok());
    REQUIRE(result.has_error());
    bool found = false;
    for (const auto& d : result.diagnostics) {
      if (d.code == "invalid_sample_rate") found = true;
    }
    CHECK(found);
  }
}

TEST_CASE("malformed warp map is dropped with a diagnostic instead of silently", "[serialize]") {
  // The public edit API requires two or more strictly-increasing anchors.
  // Loader input follows that same contract and must retain a diagnostic.
  for (const char* json : {"{\"version\": 7, \"warpMaps\": [{\"id\": 7, \"anchors\": ["
                           "{\"warpSample\": 0.0, \"sourceSample\": 0.0}]}]}",
                           "{\"version\": 7, \"warpMaps\": [{\"id\": 7, \"anchors\": ["
                           "{\"warpSample\": 100.0, \"sourceSample\": 0.0}, "
                           "{\"warpSample\": 50.0, \"sourceSample\": 100.0}]}]}"}) {
    auto result = project_from_json(json);
    bool found = false;
    for (const auto& d : result.diagnostics) {
      if (d.code == "invalid_warp_map") found = true;
    }
    CHECK(found);
  }
}

TEST_CASE("clip referencing a missing warp map reports a dangling diagnostic", "[serialize]") {
  auto result = project_from_json(
      "{\"version\": 7, \"clips\": [{\"id\": 1, \"trackId\": 1, \"sourceId\": 1, "
      "\"lengthPpq\": 1.0, \"warpRefId\": 99}]}");
  bool found = false;
  for (const auto& d : result.diagnostics) {
    if (d.code == "dangling_clip_warp") found = true;
  }
  CHECK(found);
}

TEST_CASE("invalid time signature is rejected with a diagnostic", "[serialize]") {
  auto result = project_from_json(
      "{\"version\": 7, \"timeSignatures\": [{\"startPpq\": 0.0, \"numerator\": 4, "
      "\"denominator\": 0}]}");
  CHECK_FALSE(result.ok());
  REQUIRE(result.has_error());
  bool found = false;
  for (const auto& d : result.diagnostics) {
    if (d.code == "invalid_time_signature") found = true;
  }
  CHECK(found);
}

TEST_CASE("duplicate marker id is rejected with a diagnostic", "[serialize]") {
  // The loader deduplicates marker ids through a hash set (O(n) overall); a
  // repeated id must still be rejected rather than silently merged.
  auto result = project_from_json(
      "{\"version\": 7, \"markers\": [{\"id\": 5, \"ppq\": 0.0}, "
      "{\"id\": 5, \"ppq\": 100.0}]}");
  CHECK_FALSE(result.ok());
  REQUIRE(result.has_error());
  bool found = false;
  for (const auto& d : result.diagnostics) {
    if (d.code == "duplicate_entity_id") found = true;
  }
  CHECK(found);
}

TEST_CASE("present invalid project integer and enum fields report invalid_format", "[serialize]") {
  const std::vector<std::string> documents = {
      // Finite-but-unrepresentable values must never reach a floating-to-int cast.
      R"({"version":7,"timeSignatures":[{"numerator":1e100,"denominator":4}]})",
      R"({"version":7,"timeSignatures":[{"numerator":2147483648,"denominator":4}]})",
      R"({"version":7,"timeSignatures":[{"numerator":-2147483649,"denominator":4}]})",
      // Integer fields and enum ordinals are exact, not truncating conversions.
      R"({"version":7,"timeSignatures":[{"numerator":4.5,"denominator":4}]})",
      R"({"version":7,"tracks":[{"id":1,"kind":0.5}]})",
      R"({"version":7,"tracks":[{"id":1,"kind":3}]})",
      R"({"version":7,"tracks":[{"id":1,"kind":0}]})",
      R"({"version":7,"tracks":[{"id":1,"kind":"video"}]})",
      R"({"version":7,"tracks":[{"id":1,"automationLanes":[{"targetParamId":7,"targetKind":1}]}]})",
      R"({"version":7,"tracks":[{"id":1,"automationLanes":[{"targetParamId":7,"targetKind":"gain"}]}]})",
      R"({"version":7,"scene":{"version":2,"strips":[{"id":"s","panMode":1.5}]}})",
      R"({"version":7,"annotation":{"chords":[{"extensions":[7.5]}]}})",
      R"({"version":7,"midiContent":{"1":[{"word0":1.5}]}})",
      R"({"version":7,"overlapPolicy":2})",
      R"({"version":7,"overlapPolicy":1})",
      R"({"version":7,"overlapPolicy":"maybe"})",
  };

  for (const auto& document : documents) {
    INFO(document);
    const auto result = project_from_json(document);
    REQUIRE_FALSE(result.ok());
    REQUIRE_FALSE(result.diagnostics.empty());
    CHECK(result.diagnostics.back().code == "invalid_format");
  }

  // The representable edge itself remains valid; only INT_MAX + 1 is rejected.
  const auto edge = project_from_json(
      R"({"version":7,"timeSignatures":[{"numerator":2147483647,"denominator":4}]})");
  REQUIRE(edge.ok());
  REQUIRE(edge.project->time_signatures().size() == 1);
  CHECK(edge.project->time_signatures()[0].time_sig.numerator == std::numeric_limits<int>::max());
}

TEST_CASE("project deserialize refuses a track pan outside [-1, 1]", "[serialize]") {
  for (const char* document : {R"({"version":7,"tracks":[{"id":1,"pan":1.5}]})",
                               R"({"version":7,"tracks":[{"id":1,"pan":-1.01}]})"}) {
    INFO(document);
    const auto result = project_from_json(document);
    REQUIRE_FALSE(result.ok());
    REQUIRE_FALSE(result.diagnostics.empty());
    CHECK(result.diagnostics.back().code == "invalid_format");
    CHECK(result.diagnostics.back().message.find("tracks[0].pan") != std::string::npos);
  }
}

TEST_CASE("project deserialize refuses invalid typed automation point values",
          "[serialize][project_v7][lane-values]") {
  for (
      const char* lane : {
          R"("targetKind":"trackPan","points":[{"ppq":2,"value":0},{"ppq":1,"value":1.01}])",
          R"("targetKind":"trackSendDb","sendId":"hall","points":[{"ppq":2,"value":0},{"ppq":1,"value":25}])",
      }) {
    const auto result = project_from_json(
        std::string(R"({"version":7,"tracks":[{"id":1,"automationLanes":[{"targetParamId":0,)") +
        lane + "}]}]}");
    INFO(lane);
    REQUIRE_FALSE(result.ok());
    REQUIRE_FALSE(result.diagnostics.empty());
    CHECK(result.diagnostics.back().code == "invalid_format");
    CHECK(result.diagnostics.back().message.find("tracks[0].automationLanes[0].points[1].value") ==
          0);
  }
}

TEST_CASE("project deserialize rejects float narrowing overflow with a field path", "[serialize]") {
  struct InvalidFloatField {
    const char* document;
    const char* message;
  };
  const std::vector<InvalidFloatField> documents = {
      {R"({"version":7,"tracks":[{"id":1,"gain":1e39}]})",
       "tracks[0].gain must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"tracks":[{"id":1,"pan":-1e39}]})",
       "tracks[0].pan must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"tracks":[{"id":1,"automationLanes":[{"points":[{"value":1e39}]}]}]})",
       "tracks[0].automationLanes[0].points[0].value must be finite and in [-3.4028235e38, "
       "3.4028235e38]"},
      {R"({"version":7,"clips":[{"id":1,"gain":-1e39}]})",
       "clips[0].gain must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"annotation":{"tempoConfidence":1e39}})",
       "annotation.tempoConfidence must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"annotation":{"onsets":[{"confidence":-1e39}]}})",
       "annotation.onsets[0].confidence must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"scene":{"version":2,"strips":[{"inputTrimDb":1e39}]}})",
       "scene.strips[0].inputTrimDb must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"scene":{"version":2,"strips":[{"faderDb":-1e39}]}})",
       "scene.strips[0].faderDb must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"scene":{"version":2,"strips":[{"vcaOffsetDb":1e39}]}})",
       "scene.strips[0].vcaOffsetDb must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"scene":{"version":2,"strips":[{"pan":-1e39}]}})",
       "scene.strips[0].pan must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"scene":{"version":2,"strips":[{"width":1e39}]}})",
       "scene.strips[0].width must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"scene":{"version":2,"strips":[{"dualPanLeft":-1e39}]}})",
       "scene.strips[0].dualPanLeft must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"scene":{"version":2,"strips":[{"dualPanRight":1e39}]}})",
       "scene.strips[0].dualPanRight must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"scene":{"version":2,"strips":[{"surroundPan":{"azimuth":1e39}}]}})",
       "scene.strips[0].surroundPan.azimuth must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"scene":{"version":2,"strips":[{"surroundPan":{"elevation":-1e39}}]}})",
       "unknown key scene.strips[0].surroundPan.elevation (expected azimuth, divergence, lfe)"},
      {R"({"version":7,"scene":{"version":2,"strips":[{"surroundPan":{"divergence":1e39}}]}})",
       "scene.strips[0].surroundPan.divergence must be finite and in [-3.4028235e38, "
       "3.4028235e38]"},
      {R"({"version":7,"scene":{"version":2,"strips":[{"surroundPan":{"lfe":-1e39}}]}})",
       "scene.strips[0].surroundPan.lfe must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"scene":{"version":2,"strips":[{"surroundPan":{"distance":1e39}}]}})",
       "unknown key scene.strips[0].surroundPan.distance (expected azimuth, divergence, lfe)"},
      {R"({"version":7,"scene":{"version":2,"strips":[{"sends":[{"sendDb":-1e39}]}]}})",
       "scene.strips[0].sends[0].sendDb must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"scene":{"version":2,"buses":[{"inputTrimDb":1e39}]}})",
       "scene.buses[0].inputTrimDb must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"scene":{"version":2,"buses":[{"width":-1e39}]}})",
       "scene.buses[0].width must be finite and in [-3.4028235e38, 3.4028235e38]"},
      {R"({"version":7,"scene":{"version":2,"vcaGroups":[{"gainDb":1e39}]}})",
       "scene.vcaGroups[0].gainDb must be finite and in [-3.4028235e38, 3.4028235e38]"},
  };

  for (const auto& test : documents) {
    INFO(test.document);
    const auto result = project_from_json(test.document);
    REQUIRE_FALSE(result.ok());
    REQUIRE_FALSE(result.diagnostics.empty());
    CHECK(result.diagnostics.back().code == "invalid_format");
    CHECK(result.diagnostics.back().message == test.message);
  }
}

TEST_CASE("project deserialize accepts finite float boundaries and ordinary values",
          "[serialize]") {
  constexpr const char* kFloatMax = "3.4028234663852886e38";
  const std::string document =
      std::string(
          R"({"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1,"gain":0.75,"pan":-0.25,"automationLanes":[{"targetParamId":42,"points":[{"value":)") +
      kFloatMax + R"(}]}]}],"clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":1,"gain":-)" +
      kFloatMax +
      R"(}],"annotation":{"tempoConfidence":0.8,"onsets":[{"confidence":0.6}]},"scene":{"version":2,"strips":[{"id":"s","inputTrimDb":-3.5,"faderDb":2.25,"vcaOffsetDb":0.5,"pan":0.1,"width":1.2,"dualPanLeft":-0.8,"dualPanRight":0.7,"surroundPan":{"azimuth":45,"divergence":0.4,"lfe":0.2},"sends":[{"sendDb":-6}]}],"buses":[{"id":"b","inputTrimDb":1.5,"width":0.9}],"vcaGroups":[{"id":"v","gainDb":-2}]}})";

  const auto result = project_from_json(document);
  REQUIRE(result.ok());
  REQUIRE(result.project->tracks().size() == 1);
  REQUIRE(result.project->clips().size() == 1);
  REQUIRE(result.project->tracks()[0].automation_lanes.size() == 1);
  REQUIRE(result.project->tracks()[0].automation_lanes[0].points().size() == 1);
  CHECK(result.project->tracks()[0].gain == 0.75f);
  CHECK(result.project->tracks()[0].pan == -0.25f);
  CHECK(result.project->tracks()[0].automation_lanes[0].points()[0].value ==
        std::numeric_limits<float>::max());
  CHECK(result.project->clips()[0].gain == 0.0f);
  REQUIRE_FALSE(result.diagnostics.empty());
  CHECK(result.diagnostics[0].code == "clip_gain_clamped");
  CHECK(result.project->annotation().tempo_confidence == 0.8f);
  CHECK(result.project->annotation().onsets[0].confidence == 0.6f);
  REQUIRE(result.project->scene().strips.size() == 1);
  REQUIRE(result.project->scene().buses.size() == 1);
  REQUIRE(result.project->scene().vca_groups.size() == 1);
  CHECK(result.project->scene().strips[0].fader_db == 2.25f);
  CHECK(result.project->scene().strips[0].surround_pan.divergence == 0.4f);
  CHECK(result.project->scene().strips[0].sends[0].send_db == -6.0f);
  CHECK(result.project->scene().buses[0].input_trim_db == 1.5f);
  CHECK(result.project->scene().vca_groups[0].gain_db == -2.0f);

  const auto serialized = util::json::parse(project_to_json(*result.project, result.midi));
  CHECK(serialized["clips"].as_array()[0]["gain"].is_number());
  CHECK(serialized["tracks"]
            .as_array()[0]["automationLanes"]
            .as_array()[0]["points"]
            .as_array()[0]["value"]
            .is_number());
}

TEST_CASE("project deserialize rejects clip fields outside the edit contract", "[serialize]") {
  // Every one of these clips is reachable by hand-editing a document but by no
  // sequence of C ABI edit calls, and each would have suppressed the whole
  // compiled timeline at bounce time rather than at load time.
  const std::string prologue =
      R"({"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1}],"clips":[{"id":1,"trackId":1,"sourceId":1,)";
  const std::vector<std::pair<std::string, std::string>> fixtures = {
      {R"("startPpq":-1,"lengthPpq":0,"sourceOffsetPpq":-2)", "invalid_clip_ppq"},
      {R"("lengthPpq":0)", "invalid_clip_ppq"},
      {R"("lengthPpq":-4)", "invalid_clip_ppq"},
      {R"("lengthPpq":1,"startPpq":-1)", "invalid_clip_ppq"},
      {R"("lengthPpq":1,"sourceOffsetPpq":-1)", "invalid_clip_ppq"},
      {R"("lengthPpq":1,"fadeIn":{"lengthPpq":-1})", "invalid_clip_fade_ppq"},
      {R"("lengthPpq":1,"fadeOut":{"lengthPpq":-1})", "invalid_clip_fade_ppq"},
      {R"("lengthPpq":1,"loopMode":"loop","loopLengthPpq":-1)", "invalid_clip_loop_ppq"},
      {R"("lengthPpq":1,"loopCrossfadePpq":-1)", "invalid_clip_loop_ppq"},
      {R"("lengthPpq":1,"sourceOffsetSec":-1)", "invalid_clip_source_offset_seconds"},
      {R"("lengthPpq":1,"loopPeriodSec":1)", "invalid_format"},
      {R"("lengthPpq":1,"loopPeriodSec":0,"loopPhaseSec":0)", "invalid_clip_loop_anchor"},
      {R"("lengthPpq":1,"takes":[{"id":0,"sourceId":1}])", "invalid_clip_take_id"},
      {R"("lengthPpq":1,"takes":[{"id":1,"sourceOffsetPpq":-1}])", "invalid_clip_take_ppq"},
      {R"("lengthPpq":1,"takes":[{"id":1,"sourceOffsetSec":-1}])",
       "invalid_clip_take_source_offset_seconds"},
      {R"("lengthPpq":1,"compSegments":[{"startPpq":-1,"endPpq":1}])",
       "invalid_clip_comp_segment_ppq"},
      {R"("lengthPpq":1,"compSegments":[{"startPpq":1,"endPpq":1}])",
       "invalid_clip_comp_segment_ppq"},
  };

  for (const auto& [clip_fields, expected_code] : fixtures) {
    const std::string document = prologue + clip_fields + "}]}";
    INFO(document);
    const auto result = project_from_json(document);
    CHECK_FALSE(result.ok());
    REQUIRE_FALSE(result.diagnostics.empty());
    CHECK(result.diagnostics.back().severity == serialize::DiagnosticSeverity::kError);
    CHECK(result.diagnostics.back().code == expected_code);
  }
}

TEST_CASE("project deserialize accepts the clip fields the edit API admits", "[serialize]") {
  // The mirror image of the rejection cases: a loop length of 0 means "loop the
  // whole clip", zero-length fades are the default, and a whole-clip comp lane
  // over a registered take is exactly what set_clip_takes / set_clip_comp_segments
  // produce under LOOP.
  const auto result = project_from_json(
      R"({"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1}],"clips":[{"id":1,)"
      R"("trackId":1,"sourceId":1,"startPpq":0,"lengthPpq":8,"sourceOffsetPpq":0,)"
      R"("fadeIn":{"lengthPpq":0},"fadeOut":{"lengthPpq":0},"loopMode":"loop",)"
      R"("loopLengthPpq":0,"loopCrossfadePpq":0,"takes":[{"id":1,"sourceId":1,)"
      R"("sourceOffsetPpq":0,"sourceOffsetSec":0.5}],"activeTakeId":1,)"
      R"("loopPeriodSec":2,"loopPhaseSec":0.25,)"
      R"("compSegments":[{"startPpq":0,"endPpq":8,"takeId":1}]}]})");
  REQUIRE(result.ok());
  REQUIRE(result.project->clips().size() == 1);
  CHECK(result.project->clips()[0].takes.size() == 1);
  CHECK(result.project->clips()[0].comp_segments.size() == 1);
}

TEST_CASE("an inactive negative loop length set through SetClipLoop round-trips", "[serialize]") {
  Project project;
  MidiContentStore store;
  AudioSourceRef audio;
  audio.uri = "file://loop.wav";
  const SourceId source_id = project.add_audio_source(audio);
  Track track;
  track.kind = Track::Kind::kAudio;
  const TrackId track_id = project.add_track(track);
  EditClip clip;
  clip.track_id = track_id;
  clip.source_id = source_id;
  clip.length_ppq = 480.0;
  const ClipId clip_id = project.add_clip(clip);
  REQUIRE(clip_id != 0);
  REQUIRE(SetClipLoop(clip_id, LoopMode::kOff, -10.0).apply(project, store));

  const auto loaded = project_from_json(project_to_json(project, store));
  INFO((loaded.diagnostics.empty() ? std::string() : loaded.diagnostics.back().code));
  REQUIRE(loaded.ok());
  REQUIRE(loaded.project->clips().size() == 1);
  CHECK(loaded.project->clips()[0].loop_mode == LoopMode::kOff);
  CHECK(loaded.project->clips()[0].loop_length_ppq == -10.0);
}

TEST_CASE("project deserialize rejects malformed take and comp structure", "[serialize]") {
  const std::string audio_prologue =
      R"({"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1,"kind":"audio"}],"clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":4,)";
  const auto expect_invalid = [&](const std::string& fields, const char* expected_code) {
    const auto result = project_from_json(audio_prologue + fields + "}]}");
    INFO(audio_prologue + fields + "}]}");
    CHECK_FALSE(result.ok());
    REQUIRE_FALSE(result.diagnostics.empty());
    CHECK(result.diagnostics.back().severity == serialize::DiagnosticSeverity::kError);
    CHECK(result.diagnostics.back().code == expected_code);
  };

  expect_invalid(R"("takes":[{"id":1},{"id":1}])", "invalid_clip_take_structure");
  expect_invalid(R"("takes":[{"id":1}],"activeTakeId":2)", "invalid_clip_take_structure");
  expect_invalid(R"("compSegments":[{"startPpq":0,"endPpq":1,"takeId":2}])",
                 "invalid_clip_comp_segments");
  expect_invalid(R"("compSegments":[{"startPpq":0,"endPpq":5,"takeId":0}])",
                 "invalid_clip_comp_segments");
  expect_invalid(
      R"("compSegments":[{"startPpq":0,"endPpq":2,"takeId":0},{"startPpq":1,"endPpq":3,"takeId":0}])",
      "invalid_clip_comp_segments");
  expect_invalid(
      R"("compSegments":[{"startPpq":2,"endPpq":3,"takeId":0},{"startPpq":1,"endPpq":2,"takeId":0}])",
      "invalid_clip_comp_segments");
  expect_invalid(R"("compSegments":[{"startPpq":0,"endPpq":1,"takeId":0,"crossfadePpq":-1}])",
                 "invalid_clip_comp_segments");
  expect_invalid(R"("compSegments":[{"startPpq":1,"endPpq":2,"takeId":0,"crossfadePpq":2}])",
                 "invalid_clip_comp_segments");
  expect_invalid(R"("loopMode":"loop","compSegments":[{"startPpq":0,"endPpq":2,"takeId":0}])",
                 "invalid_clip_comp_segments");

  const auto midi_take = project_from_json(
      R"({"version":7,"sources":[{"id":1,"kind":"midi"}],"tracks":[{"id":1,"kind":"midi"}],"clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":4,"takes":[{"id":1,"sourceId":1}]}]})");
  REQUIRE_FALSE(midi_take.ok());
  REQUIRE_FALSE(midi_take.diagnostics.empty());
  CHECK(midi_take.diagnostics.back().code == "invalid_clip_take_structure");

  const auto midi_comp = project_from_json(
      R"({"version":7,"sources":[{"id":1,"kind":"midi"}],"tracks":[{"id":1,"kind":"midi"}],"clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":4,"compSegments":[{"startPpq":0,"endPpq":4,"takeId":0}]}]})");
  REQUIRE_FALSE(midi_comp.ok());
  REQUIRE_FALSE(midi_comp.diagnostics.empty());
  CHECK(midi_comp.diagnostics.back().code == "invalid_clip_comp_segments");
}

TEST_CASE("schema-v4 rejects malformed comp render geometry", "[serialize]") {
  const std::string prologue =
      R"({"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1}],"clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":4,"takes":[{"id":1,"sourceId":1}],"activeTakeId":1,"compRenderParts":)";
  const std::vector<std::string> malformed = {
      R"([{"visibleStartPpq":0,"visibleEndPpq":1,"referenceStartPpq":0.5,"referenceEndPpq":1,"takeId":1}])",
      R"([{"visibleStartPpq":0,"visibleEndPpq":1,"referenceStartPpq":0,"referenceEndPpq":1,"takeId":2}])",
      R"([{"visibleStartPpq":0,"visibleEndPpq":1,"referenceStartPpq":0,"referenceEndPpq":1,"takeId":1},{"visibleStartPpq":2,"visibleEndPpq":4,"referenceStartPpq":2,"referenceEndPpq":4,"takeId":1}])",
  };
  for (const std::string& parts : malformed) {
    INFO(parts);
    const auto result = project_from_json(prologue + parts + "}]}");
    CHECK_FALSE(result.ok());
    REQUIRE_FALSE(result.diagnostics.empty());
    CHECK(result.diagnostics.back().code == "invalid_clip_comp_render_part");
  }
}

TEST_CASE("schema-v4 defaults an omitted retained flag to an active part", "[serialize]") {
  const auto result = project_from_json(
      R"({"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1}],"clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":2,"takes":[{"id":1,"sourceId":1}],"activeTakeId":1,"compRenderParts":[{"visibleStartPpq":0,"visibleEndPpq":2,"referenceStartPpq":0,"referenceEndPpq":2,"takeId":1}]}]})");
  REQUIRE(result.ok());
  REQUIRE(result.project->clips().size() == 1);
  REQUIRE(result.project->clips()[0].comp_render_parts.size() == 1);
  CHECK_FALSE(result.project->clips()[0].comp_render_parts[0].retained_only);
}

TEST_CASE("schema-v4 rejects a loop cache that selects a different authored take", "[serialize]") {
  const auto result = project_from_json(
      R"({"version":7,"sources":[{"id":1,"kind":"audio"},{"id":2,"kind":"audio"}],"tracks":[{"id":1}],"clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":2,"loopMode":"loop","takes":[{"id":1,"sourceId":1},{"id":2,"sourceId":2}],"activeTakeId":1,"compSegments":[{"startPpq":0,"endPpq":2,"takeId":1}],"compRenderParts":[{"visibleStartPpq":0,"visibleEndPpq":2,"referenceStartPpq":0,"referenceEndPpq":2,"takeId":2}]}]})");
  CHECK_FALSE(result.ok());
  REQUIRE_FALSE(result.diagnostics.empty());
  CHECK(result.diagnostics.back().code == "invalid_clip_comp_render_part");
}

TEST_CASE("project deserialize round-trips signed and unwrapped loop phases", "[serialize]") {
  const std::vector<std::pair<std::string, double>> documents = {
      {R"({"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1}],"clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":1,"loopMode":"loop","loopPeriodSec":2,"loopPhaseSec":-0.5}]})",
       -0.5},
      {R"({"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1}],"clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":1,"loopMode":"loop","loopPeriodSec":2,"loopPhaseSec":3.5}]})",
       3.5},
  };
  for (const auto& [document, expected_phase] : documents) {
    INFO(document);
    const auto loaded = project_from_json(document);
    REQUIRE(loaded.ok());
    REQUIRE(loaded.project->clips().size() == 1);
    REQUIRE(loaded.project->clips()[0].loop_anchor.has_value());
    CHECK(loaded.project->clips()[0].loop_anchor->period_seconds == 2.0);
    CHECK(loaded.project->clips()[0].loop_anchor->phase_seconds == expected_phase);

    const auto round_tripped = project_from_json(project_to_json(*loaded.project, loaded.midi));
    REQUIRE(round_tripped.ok());
    REQUIRE(round_tripped.project->clips().size() == 1);
    REQUIRE(round_tripped.project->clips()[0].loop_anchor.has_value());
    CHECK(round_tripped.project->clips()[0].loop_anchor->phase_seconds == expected_phase);
  }
}

TEST_CASE("project deserialize bounds dangling-reference diagnostics", "[serialize]") {
  std::string document = R"({"version":7,"clips":[)";
  for (uint32_t id = 1; id <= 130; ++id) {
    if (id > 1) document += ',';
    document +=
        "{\"id\":" + std::to_string(id) + ",\"trackId\":999,\"sourceId\":999,\"lengthPpq\":1}";
  }
  document += "]}";
  const auto result = project_from_json(document);
  REQUIRE(result.ok());
  // 128 retained details plus one count-preserving summary, rather than two
  // growing strings per malformed clip.
  REQUIRE(result.diagnostics.size() == 129);
  CHECK(result.diagnostics.back().code == "referential_diagnostics_truncated");
  CHECK(result.diagnostics.back().message.find("132") != std::string::npos);
}

TEST_CASE("wrong-typed scene enum fields are refused by name", "[serialize]") {
  // A present field of the wrong type is refused like a wrong-typed container,
  // never loaded as its default.
  const std::vector<std::pair<std::string, std::string>> documents = {
      {R"({"version":7,"scene":{"version":2,"strips":[{"id":"s","panMode":[]}]}})", "panMode"},
      {R"({"version":7,"scene":{"version":2,"strips":[{"id":"s","panLaw":true}]}})", "panLaw"},
      {R"({"version":7,"scene":{"version":2,"strips":[{"id":"s","channelDelaySamples":"none"}]}})",
       "channelDelaySamples"},
  };
  for (const auto& [document, field] : documents) {
    INFO(document);
    const auto result = project_from_json(document);
    REQUIRE_FALSE(result.ok());
    REQUIRE_FALSE(result.diagnostics.empty());
    CHECK(result.diagnostics.back().code == "invalid_format");
    CHECK(result.diagnostics.back().message.find(field) != std::string::npos);
  }
}

TEST_CASE("an out-of-range MIDI data word is clamped with a warning", "[serialize]") {
  const auto document = [](const char* words) {
    return std::string(R"({"version":7,"sources":[{"id":1,"kind":"midi","name":""}],)"
                       R"("tracks":[{"id":1,"kind":"midi"}],)"
                       R"("clips":[{"id":3,"trackId":1,"sourceId":1,"lengthPpq":1}],)"
                       R"("midiContent":{"3":[{"ppq":0.0,)") +
           words + "}]}}";
  };
  const struct {
    const char* words;
    uint32_t word0;
    uint32_t word1;
  } cases[] = {
      {R"("word0":-1.0,"word1":0)", 0u, 0u},
      {R"("word0":546323556,"word1":5000000000.0)", 546323556u, 4294967295u},
  };
  for (const auto& c : cases) {
    INFO(c.words);
    const auto result = project_from_json(document(c.words));
    // A clamped word can break the event's own shape rules, so only the clamp is asserted.
    const bool warned = std::any_of(
        result.diagnostics.begin(), result.diagnostics.end(),
        [](const serialize::Diagnostic& d) { return d.code == "midi_word_out_of_range"; });
    CHECK(warned);
    if (result.ok()) {
      REQUIRE(result.midi.events.count(3) == 1);
      CHECK(result.midi.events.at(3)[0].word0 == c.word0);
      CHECK(result.midi.events.at(3)[0].word1 == c.word1);
    }
  }
}

TEST_CASE("out-of-range MIDI content keys are ignored instead of truncating to uint32",
          "[serialize]") {
  const std::string in =
      "{\"version\": 7, \"midiContent\": {"
      "\"4294967296\": [{\"ppq\": 0.0, \"word0\": 1.0, \"word1\": 2.0}],"
      "\"__sysexPayloads\": {\"4294967296\": \"AQI=\"}}}";
  auto result = project_from_json(in);
  REQUIRE(result.ok());
  CHECK(result.midi.events.empty());
  CHECK(result.midi.sysex_payloads.empty());

  bool found_clip_key = false;
  bool found_sysex_key = false;
  for (const auto& d : result.diagnostics) {
    if (d.code == "invalid_midi_content_key") found_clip_key = true;
    if (d.code == "invalid_sysex_handle") found_sysex_key = true;
  }
  CHECK(found_clip_key);
  CHECK(found_sysex_key);
}

TEST_CASE("warp and MIDI key warnings share the bounded decode sink", "[serialize]") {
  std::string document = R"({"version":7,"warpMaps":[)";
  for (uint32_t id = 1; id <= 126; ++id) {
    if (id > 1) document += ',';
    document += "{\"id\":" + std::to_string(id) +
                ",\"anchors\":[{\"warpSample\":0.0,\"sourceSample\":0.0}]}";
  }
  document += R"(],"assistSidecars":[)";
  document +=
      R"({"moduleId":"m","schemaVersion":1,"targetTrackId":3,"regionStartPpq":0.0,"regionEndPpq":4.0,"payloadB64":"YQ=="},)";
  document +=
      R"({"moduleId":"m","schemaVersion":2,"targetTrackId":3,"regionStartPpq":0.0,"regionEndPpq":4.0,"payloadB64":"Yg=="}],)";
  document += R"("midiContent":{"4294967296":[],"__sysexPayloads":{"4294967296":"AQI="}}})";

  const auto result = project_from_json(document);
  REQUIRE(result.ok());
  REQUIRE(result.diagnostics.size() == 129);
  for (size_t index = 0; index < 126; ++index) {
    INFO("diagnostic index " << index);
    CHECK(result.diagnostics[index].severity == serialize::DiagnosticSeverity::kWarning);
    CHECK(result.diagnostics[index].code == "invalid_warp_map");
  }
  CHECK(result.diagnostics.front().message ==
        "warp map 1 has an invalid id or malformed anchors and was dropped");
  CHECK(result.diagnostics[126].code == "invalid_midi_content_key");
  CHECK(result.diagnostics[126].message ==
        "MIDI content clip key \"4294967296\" is outside uint32 range; entry ignored");
  CHECK(result.diagnostics[127].code == "invalid_sysex_handle");
  CHECK(result.diagnostics[127].message ==
        "MIDI SysEx payload handle key \"4294967296\" is outside uint32 range; entry ignored");
  CHECK(result.diagnostics[128].severity == serialize::DiagnosticSeverity::kWarning);
  CHECK(result.diagnostics[128].code == "decode_diagnostics_truncated");
  CHECK(result.diagnostics[128].message == "1 additional decode diagnostics were suppressed");

  REQUIRE(result.project->assist_sidecars().size() == 1);
  CHECK(result.project->assist_sidecars().front().schema_version == 2);
  CHECK(result.project->assist_sidecars().front().payload == std::vector<uint8_t>{'b'});
}

TEST_CASE("fatal sidecar payload errors skip the shared warning summary", "[serialize]") {
  std::string document = R"({"version":7,"warpMaps":[)";
  for (uint32_t id = 1; id <= 129; ++id) {
    if (id > 1) document += ',';
    document += "{\"id\":" + std::to_string(id) +
                ",\"anchors\":[{\"warpSample\":0.0,\"sourceSample\":0.0}]}";
  }
  document += R"(],"assistSidecars":[{"moduleId":"m","payloadB64":"!!!!"}]})";

  const auto result = project_from_json(document);
  REQUIRE_FALSE(result.ok());
  CHECK_FALSE(result.project.has_value());
  REQUIRE(result.diagnostics.size() == 129);
  for (size_t index = 0; index < 128; ++index) {
    INFO("diagnostic index " << index);
    CHECK(result.diagnostics[index].severity == serialize::DiagnosticSeverity::kWarning);
    CHECK(result.diagnostics[index].code == "invalid_warp_map");
  }
  CHECK(result.diagnostics.back().severity == serialize::DiagnosticSeverity::kError);
  CHECK(result.diagnostics.back().code == "invalid_sidecar_payload");
  CHECK(std::none_of(result.diagnostics.begin(), result.diagnostics.end(),
                     [](const serialize::Diagnostic& diagnostic) {
                       return diagnostic.code == "decode_diagnostics_truncated";
                     }));
}

TEST_CASE("out-of-range entity ids are rejected instead of wrapping", "[serialize]") {
  const std::string in =
      "{\"version\": 7, "
      "\"sources\": [{\"kind\": \"audio\", \"id\": 5000000000.0}], "
      "\"tracks\": [{\"id\": 5000000000.0, \"kind\": \"audio\"}], "
      "\"clips\": [{\"id\": 5000000000.0, \"trackId\": 5000000000.0, "
      "\"sourceId\": 5000000000.0, \"lengthPpq\": 1.0}]}";
  auto result = project_from_json(in);
  CHECK_FALSE(result.ok());
  REQUIRE_FALSE(result.diagnostics.empty());
  CHECK(result.diagnostics.back().code == "invalid_format");
}

TEST_CASE("maximum usable entity ids saturate allocators without wrapping", "[serialize]") {
  constexpr uint32_t kLastId = std::numeric_limits<uint32_t>::max() - 1;
  const std::string id = std::to_string(kLastId);
  const std::string in =
      "{\"version\":7,"
      "\"sources\":[{\"kind\":\"audio\",\"id\":" +
      id + "}],\"tracks\":[{\"id\":" + id + ",\"kind\":\"audio\"}],\"clips\":[{\"id\":" + id +
      ",\"trackId\":" + id + ",\"sourceId\":" + id +
      ",\"lengthPpq\":1.0}],\"markers\":[{\"id\":" + id + ",\"ppq\":0.0,\"name\":\"last\"}]}";

  auto result = project_from_json(in);
  REQUIRE(result.ok());
  Project& project = *result.project;
  CHECK(project.next_source_id() == std::numeric_limits<uint32_t>::max());
  CHECK(project.next_track_id() == std::numeric_limits<uint32_t>::max());
  CHECK(project.next_clip_id() == std::numeric_limits<uint32_t>::max());
  CHECK(project.next_marker_id() == std::numeric_limits<uint32_t>::max());

  CHECK(project.add_audio_source(AudioSourceRef{}) == 0);
  CHECK(project.add_track(Track{}) == 0);
  EditClip clip;
  clip.track_id = kLastId;
  clip.source_id = kLastId;
  clip.length_ppq = 1.0;
  CHECK(project.add_clip(clip) == 0);
  CHECK(project.add_marker(0.0, "exhausted") == 0);

  const auto roundtrip = project_from_json(project_to_json(project, result.midi));
  REQUIRE(roundtrip.ok());
  CHECK(roundtrip.project->sources().front().index() == project.sources().front().index());
  CHECK(source_id(roundtrip.project->sources().front()) == kLastId);
  CHECK(roundtrip.project->tracks().front().id == kLastId);
  CHECK(roundtrip.project->clips().front().id == kLastId);
  CHECK(roundtrip.project->markers().front().id == kLastId);
}

TEST_CASE("reserved and duplicate entity ids are rejected", "[serialize]") {
  const std::string max = std::to_string(std::numeric_limits<uint32_t>::max());
  const std::vector<std::pair<std::string, std::string>> fixtures = {
      {"{\"version\":7,\"sources\":[{\"kind\":\"audio\",\"id\":0}]}", "invalid_entity_id"},
      {"{\"version\":7,\"tracks\":[{\"id\":" + max + ",\"kind\":\"audio\"}]}", "invalid_entity_id"},
      {"{\"version\":7,\"clips\":[{\"id\":0,\"lengthPpq\":1}]}", "invalid_entity_id"},
      {"{\"version\":7,\"markers\":[{\"id\":" + max + "}]}", "invalid_entity_id"},
      {"{\"version\":7,\"sources\":[{\"kind\":\"audio\",\"id\":1},{\"kind\":\"audio\",\"id\":1}]}",
       "duplicate_entity_id"},
      {"{\"version\":7,\"tracks\":[{\"id\":1,\"kind\":\"audio\"},{\"id\":1,\"kind\":\"audio\"}]}",
       "duplicate_entity_id"},
      {"{\"version\":7,\"clips\":[{\"id\":1,\"lengthPpq\":1},{\"id\":1,\"lengthPpq\":1}]}",
       "duplicate_entity_id"},
      {"{\"version\":7,\"markers\":[{\"id\":1},{\"id\":1}]}", "duplicate_entity_id"},
  };

  for (const auto& [json, expected_code] : fixtures) {
    const auto result = project_from_json(json);
    CHECK_FALSE(result.ok());
    REQUIRE_FALSE(result.diagnostics.empty());
    CHECK(result.diagnostics.back().code == expected_code);
  }
}

TEST_CASE("dangling clip references and source-kind mismatch emit diagnostics", "[serialize]") {
  // A clip referencing a non-existent source and track.
  const std::string dangling =
      "{\"version\": 7, \"clips\": [{\"id\": 1, \"trackId\": 99, \"sourceId\": 99, "
      "\"lengthPpq\": 1.0}]}";
  auto r1 = project_from_json(dangling);
  REQUIRE(r1.ok());  // Verbatim load: warnings, not errors.
  bool dangling_src = false;
  bool dangling_trk = false;
  for (const auto& d : r1.diagnostics) {
    if (d.code == "dangling_clip_source") dangling_src = true;
    if (d.code == "dangling_clip_track") dangling_trk = true;
  }
  CHECK(dangling_src);
  CHECK(dangling_trk);

  // A MIDI source on an audio track => kind mismatch.
  const std::string mismatch =
      "{\"version\": 7, "
      "\"sources\": [{\"kind\": \"midi\", \"id\": 1}], "  // MIDI source
      "\"tracks\": [{\"id\": 1, \"kind\": \"audio\"}], "  // audio track
      "\"clips\": [{\"id\": 1, \"trackId\": 1, \"sourceId\": 1, \"lengthPpq\": 1.0}]}";
  auto r2 = project_from_json(mismatch);
  REQUIRE(r2.ok());
  bool kind_mismatch = false;
  for (const auto& d : r2.diagnostics) {
    if (d.code == "clip_source_kind_mismatch") kind_mismatch = true;
  }
  CHECK(kind_mismatch);
}

TEST_CASE("dangling take sources remain loadable and round-trip", "[serialize]") {
  const std::string document =
      R"({"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1,"kind":"audio"}],"clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":1,"takes":[{"id":1,"sourceId":99}],"activeTakeId":1}]})";
  const auto loaded = project_from_json(document);
  REQUIRE(loaded.ok());
  REQUIRE(loaded.project->clips().size() == 1);
  REQUIRE(loaded.project->clips()[0].takes.size() == 1);
  CHECK(loaded.project->clips()[0].takes[0].source_id == 99);
  CHECK(std::any_of(loaded.diagnostics.begin(), loaded.diagnostics.end(),
                    [](const serialize::Diagnostic& diagnostic) {
                      return diagnostic.code == "dangling_clip_take_source";
                    }));

  const auto round_tripped = project_from_json(project_to_json(*loaded.project, loaded.midi));
  REQUIRE(round_tripped.ok());
  REQUIRE(round_tripped.project->clips().size() == 1);
  REQUIRE(round_tripped.project->clips()[0].takes.size() == 1);
  CHECK(round_tripped.project->clips()[0].takes[0].source_id == 99);
  CHECK(std::any_of(round_tripped.diagnostics.begin(), round_tripped.diagnostics.end(),
                    [](const serialize::Diagnostic& diagnostic) {
                      return diagnostic.code == "dangling_clip_take_source";
                    }));
}

TEST_CASE("take source kind mismatches remain loadable with a bounded warning", "[serialize]") {
  const auto result = project_from_json(
      R"({"version":7,"sources":[{"id":1,"kind":"audio"},{"id":2,"kind":"midi"}],"tracks":[{"id":1,"kind":"audio"}],"clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":1,"takes":[{"id":1,"sourceId":2}],"activeTakeId":1}]})");
  REQUIRE(result.ok());
  CHECK(std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                    [](const serialize::Diagnostic& diagnostic) {
                      return diagnostic.code == "clip_take_source_kind_mismatch";
                    }));
}

TEST_CASE("structurally valid takes on a missing track remain loadable", "[serialize]") {
  const auto result = project_from_json(
      R"({"version":7,"sources":[{"id":1,"kind":"audio"}],"clips":[{"id":1,"trackId":99,"sourceId":1,"lengthPpq":1,"takes":[{"id":1}],"activeTakeId":1}]})");
  REQUIRE(result.ok());
  CHECK(std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                    [](const serialize::Diagnostic& diagnostic) {
                      return diagnostic.code == "dangling_clip_track";
                    }));
  CHECK_FALSE(std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                          [](const serialize::Diagnostic& diagnostic) {
                            return diagnostic.code == "clip_take_source_kind_mismatch";
                          }));
}

TEST_CASE("omitted take and comp fields load as their documented defaults", "[serialize]") {
  const auto result = project_from_json(
      R"({"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1,"kind":"audio"}],"clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":1},{"id":2,"trackId":1,"sourceId":1,"lengthPpq":1,"takes":[{"id":1}],"compSegments":[{"startPpq":0,"endPpq":1,"takeId":1}]}]})");
  REQUIRE(result.ok());
  REQUIRE(result.project->clips().size() == 2);
  CHECK(result.project->clips()[0].takes.empty());
  CHECK(result.project->clips()[0].active_take_id == 0);
  CHECK(result.project->clips()[0].comp_segments.empty());
  REQUIRE(result.project->clips()[1].takes.size() == 1);
  CHECK(result.project->clips()[1].takes[0].source_id == 0);
  REQUIRE(result.project->clips()[1].comp_segments.size() == 1);
  CHECK(result.project->clips()[1].comp_segments[0].crossfade_ppq == 0.0);
}

TEST_CASE("take source diagnostics use the referential warning cap", "[serialize]") {
  std::string document =
      R"({"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1,"kind":"audio"}],"clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":1,"takes":[)";
  for (uint32_t id = 1; id <= 130; ++id) {
    if (id > 1) document += ',';
    document +=
        "{\"id\":" + std::to_string(id) + ",\"sourceId\":" + std::to_string(1000 + id) + "}";
  }
  document += "]}]}";

  const auto result = project_from_json(document);
  REQUIRE(result.ok());
  size_t detailed_take_source_warnings = 0;
  bool truncated = false;
  for (const auto& diagnostic : result.diagnostics) {
    if (diagnostic.code == "dangling_clip_take_source") ++detailed_take_source_warnings;
    if (diagnostic.code == "referential_diagnostics_truncated") truncated = true;
  }
  CHECK(detailed_take_source_warnings == 128);
  CHECK(truncated);
}

TEST_CASE("loader derives the id counters from the live max-id scan", "[serialize]") {
  // The counters are deliberately not serialized (serialization is a pure
  // function of the visible arrangement so edit+undo restores exact bytes);
  // the loader re-derives them so a later add never collides with a LIVE id.
  const std::string doc =
      "{\"version\": 7, "
      "\"sources\": [{\"kind\": \"audio\", \"id\": 7}], "
      "\"tracks\": [{\"id\": 3, \"kind\": \"audio\"}], "
      "\"clips\": [{\"id\": 5, \"trackId\": 3, \"sourceId\": 7, \"lengthPpq\": 1.0}]}";
  auto r = project_from_json(doc);
  REQUIRE(r.ok());
  CHECK(r.project->next_source_id() == 8);
  CHECK(r.project->next_track_id() == 4);
  CHECK(r.project->next_clip_id() == 6);
}

TEST_CASE("serialization is invariant under counter-only state (edit+undo byte equality)",
          "[serialize]") {
  Fixture f = make_fixture();
  Project& p = f.project;
  const auto before = project_to_json(p, f.midi);

  // Allocate and delete a clip: only the monotonic counters change. The
  // serialized bytes must be identical — this is the contract that keeps the
  // cross-binding "undo restores serialized bytes" tests true.
  AudioSourceRef extra_src;
  extra_src.uri = "file:///extra.wav";
  const SourceId sid = p.add_audio_source(extra_src);
  EditClip extra;
  extra.track_id = p.tracks().front().id;
  extra.source_id = sid;
  extra.start_ppq = 10000.0;
  extra.length_ppq = 1.0;
  const ClipId clip_id = p.add_clip(extra);
  REQUIRE(clip_id != 0);
  REQUIRE(p.remove_clip(clip_id).second);
  REQUIRE(p.remove_source(sid).second);

  CHECK(project_to_json(p, f.midi) == before);
}

// ===========================================================================
// Load-path enforcement of the edit API's invariants
// ===========================================================================

TEST_CASE("a loaded track holds at most one automation lane per target", "[serialize]") {
  // The edit API refuses a second lane for a target (AddAutomationLane) and
  // remove/edit address a lane by its persistent lane id, so a document carrying
  // duplicates must be normalized on load rather than producing a model the
  // edit commands can neither address nor delete.
  const std::string json = R"({"version":7,"tracks":[{"id":1,"automationLanes":[)"
                           R"({"targetParamId":7,"points":[{"ppq":0.0,"value":0.25}]},)"
                           R"({"targetParamId":7,"points":[{"ppq":0.0,"value":0.75}]},)"
                           R"({"targetParamId":8,"points":[{"ppq":0.0,"value":0.5}]}]}]})";
  const auto result = project_from_json(json);
  REQUIRE(result.ok());
  REQUIRE_FALSE(result.has_error());

  const Track* track = result.project->find_track(1);
  REQUIRE(track != nullptr);
  REQUIRE(track->automation_lanes.size() == 2);

  // Last writer wins, matching how duplicate tempo segments are normalized.
  const auto lane =
      std::find_if(track->automation_lanes.begin(), track->automation_lanes.end(),
                   [](const automation::AutomationLane& l) { return l.target_param_id() == 7; });
  REQUIRE(lane != track->automation_lanes.end());
  REQUIRE(lane->value_at(0.0) == 0.75f);
  const uint32_t lane_id = lane->lane_id();

  // The collapse is visible rather than silent.
  REQUIRE(std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                      [](const serialize::Diagnostic& d) {
                        return d.code == "duplicate_automation_lane" &&
                               d.severity == serialize::DiagnosticSeverity::kWarning;
                      }));

  // A second lane for target 7 is now addressable: adding one is refused, and
  // removing one leaves none behind.
  Project reloaded = *result.project;
  MidiContentStore store;
  automation::AutomationLane extra(7);
  REQUIRE_FALSE(AddAutomationLane(1, extra).apply(reloaded, store));
  REQUIRE(RemoveAutomationLane(1, lane_id).apply(reloaded, store));
  REQUIRE(
      std::none_of(reloaded.find_track(1)->automation_lanes.begin(),
                   reloaded.find_track(1)->automation_lanes.end(),
                   [](const automation::AutomationLane& l) { return l.target_param_id() == 7; }));
}

TEST_CASE("a loaded track holds at most one lane per typed automation target", "[serialize]") {
  const auto result = project_from_json(
      R"({"version":7,"tracks":[{"id":1,"automationLanes":[)"
      R"({"targetParamId":7,"targetKind":"trackFaderDb","points":[{"value":0.25}]},)"
      R"({"targetParamId":8,"targetKind":"trackFaderDb","points":[{"value":0.75}]},)"
      R"({"targetParamId":9,"targetKind":"trackPan","points":[{"value":0.5}]},)"
      R"({"targetParamId":10,"targetKind":"trackPan","points":[{"value":0.9}]},)"
      R"({"targetParamId":11,"points":[{"value":0.1}]}]}]})");
  REQUIRE(result.ok());
  const Track* track = result.project->find_track(1);
  REQUIRE(track != nullptr);
  REQUIRE(track->automation_lanes.size() == 3);
  CHECK(track->automation_lanes[0].target_param_id() == 0);
  CHECK(track->automation_lanes[0].target_kind() ==
        automation::AutomationTargetKind::kTrackFaderDb);
  CHECK(track->automation_lanes[1].target_param_id() == 0);
  CHECK(track->automation_lanes[1].target_kind() == automation::AutomationTargetKind::kTrackPan);
  CHECK(track->automation_lanes[2].target_param_id() == 11);
  CHECK(track->automation_lanes[2].target_kind() == automation::AutomationTargetKind::kOpaque);
  CHECK(std::count_if(result.diagnostics.begin(), result.diagnostics.end(), [](const auto& d) {
          return d.code == "duplicate_automation_target_kind" &&
                 d.severity == serialize::DiagnosticSeverity::kWarning;
        }) == 2);
}

TEST_CASE("opaque automation slots do not collide with typed target slots", "[serialize]") {
  // Three opaque lanes before the first typed lane put its normalized slot at 3;
  // the slot table's empty marker must not equal any slot index, or the typed lane
  // would look unset and lose duplicate retention and its warning.
  const auto result = project_from_json(
      R"({"version":7,"tracks":[{"id":1,"automationLanes":[)"
      R"({"targetParamId":20,"points":[{"value":0.2}]},)"
      R"({"targetParamId":21,"points":[{"value":0.3}]},)"
      R"({"targetParamId":22,"points":[{"value":0.4}]},)"
      R"({"targetParamId":7,"targetKind":"trackFaderDb","points":[{"value":0.25}]},)"
      R"({"targetParamId":8,"targetKind":"trackFaderDb","points":[{"value":0.75}]}]}]})");
  REQUIRE(result.ok());
  REQUIRE_FALSE(result.has_error());

  const Track* track = result.project->find_track(1);
  REQUIRE(track != nullptr);
  REQUIRE(track->automation_lanes.size() == 4);
  CHECK(track->automation_lanes[0].target_param_id() == 20);
  CHECK(track->automation_lanes[1].target_param_id() == 21);
  CHECK(track->automation_lanes[2].target_param_id() == 22);
  // Last writer wins while retaining the first typed slot after the opaque
  // lanes. The first fader payload must not survive in a new fourth slot.
  CHECK(track->automation_lanes[3].target_param_id() == 0);
  CHECK(track->automation_lanes[3].target_kind() ==
        automation::AutomationTargetKind::kTrackFaderDb);
  CHECK(track->automation_lanes[3].value_at(0.0) == Catch::Approx(0.75f));
  CHECK(std::none_of(track->automation_lanes.begin(), track->automation_lanes.end(),
                     [](const automation::AutomationLane& lane) {
                       return lane.target_kind() == automation::AutomationTargetKind::kOpaque &&
                              lane.target_param_id() == 7;
                     }));

  const auto duplicate = std::find_if(
      result.diagnostics.begin(), result.diagnostics.end(),
      [](const serialize::Diagnostic& d) { return d.code == "duplicate_automation_target_kind"; });
  REQUIRE(duplicate != result.diagnostics.end());
  CHECK(duplicate->severity == serialize::DiagnosticSeverity::kWarning);
  CHECK(duplicate->message ==
        "track 1 carries more than one automation lane for target kind 1; kept the last one");
  CHECK(std::count_if(result.diagnostics.begin(), result.diagnostics.end(), [](const auto& d) {
          return d.code == "duplicate_automation_target_kind";
        }) == 1);
}

TEST_CASE("typed lane normalization compares original order per track", "[serialize]") {
  // First-pass replacement leaves track 1's kept vector in source order [2, 1].
  // The later target-8 lane is an older writer than the retained target-7 lane,
  // so the typed-kind collapse must keep target 7's last payload. Track 2 has
  // its own typed identity table and must resolve independently.
  const auto result = project_from_json(
      R"({"version":7,"tracks":[)"
      R"({"id":1,"automationLanes":[)"
      R"({"targetParamId":7,"targetKind":"trackFaderDb","points":[{"value":0.1}]},)"
      R"({"targetParamId":8,"targetKind":"trackFaderDb","points":[{"value":0.2}]},)"
      R"({"targetParamId":7,"targetKind":"trackFaderDb","points":[{"value":0.9}]}]},)"
      R"({"id":2,"automationLanes":[)"
      R"({"targetParamId":7,"targetKind":"trackFaderDb","points":[{"value":0.3}]},)"
      R"({"targetParamId":8,"targetKind":"trackFaderDb","points":[{"value":0.4}]}]}]})");
  REQUIRE(result.ok());
  REQUIRE(result.project->tracks().size() == 2);
  REQUIRE(result.project->tracks()[0].automation_lanes.size() == 1);
  REQUIRE(result.project->tracks()[1].automation_lanes.size() == 1);
  CHECK(result.project->tracks()[0].automation_lanes[0].target_param_id() == 0);
  CHECK(result.project->tracks()[0].automation_lanes[0].value_at(0.0) == Catch::Approx(0.9f));
  CHECK(result.project->tracks()[1].automation_lanes[0].target_param_id() == 0);
  CHECK(result.project->tracks()[1].automation_lanes[0].value_at(0.0) == Catch::Approx(0.4f));

  REQUIRE(result.diagnostics.size() == 3);
  CHECK(result.diagnostics[0].code == "duplicate_automation_lane");
  CHECK(result.diagnostics[0].message ==
        "track 1 carries more than one automation lane for target 7; kept the last one");
  CHECK(result.diagnostics[1].code == "duplicate_automation_target_kind");
  CHECK(result.diagnostics[1].message ==
        "track 1 carries more than one automation lane for target kind 1; kept the last one");
  CHECK(result.diagnostics[2].code == "duplicate_automation_target_kind");
  CHECK(result.diagnostics[2].message ==
        "track 2 carries more than one automation lane for target kind 1; kept the last one");
}

TEST_CASE("a loaded automation lane with target id zero is dropped", "[serialize]") {
  // Target id 0 predates the non-zero requirement, so it survives in documents
  // written by earlier versions. The lane cannot be addressed or compiled, but
  // the rest of the project must still load.
  const auto result =
      project_from_json(R"({"version":7,"tracks":[{"id":1,"name":"kept","automationLanes":[)"
                        R"({"targetParamId":0,"points":[{"value":0.25}]},)"
                        R"({"targetParamId":7,"points":[{"value":0.5}]}]}]})");
  REQUIRE(result.ok());
  const Track* track = result.project->find_track(1);
  REQUIRE(track != nullptr);
  CHECK(track->name == "kept");
  REQUIRE(track->automation_lanes.size() == 1);
  CHECK(track->automation_lanes[0].target_param_id() == 7);
  CHECK(std::any_of(result.diagnostics.begin(), result.diagnostics.end(), [](const auto& d) {
    return d.code == "dropped_automation_lane_target_id" &&
           d.severity == serialize::DiagnosticSeverity::kWarning;
  }));
}

TEST_CASE("automation decode warnings retain order and summarize suppression", "[serialize]") {
  std::string document = R"({"version":7,"tracks":[{"id":1,"automationLanes":[)";
  for (size_t index = 0; index < 130; ++index) {
    if (index != 0) document += ',';
    document += R"({"targetParamId":0,"points":[{"value":0.5}]})";
  }
  document += "]}]}";

  const auto result = project_from_json(document);
  REQUIRE(result.ok());
  REQUIRE(result.diagnostics.size() == 129);
  for (size_t index = 0; index < 128; ++index) {
    INFO("diagnostic index " << index);
    CHECK(result.diagnostics[index].severity == serialize::DiagnosticSeverity::kWarning);
    CHECK(result.diagnostics[index].code == "dropped_automation_lane_target_id");
    CHECK(result.diagnostics[index].message ==
          "track 1 carried an automation lane with target id 0; lane dropped");
  }
  CHECK(result.diagnostics.back().severity == serialize::DiagnosticSeverity::kWarning);
  CHECK(result.diagnostics.back().code == "decode_diagnostics_truncated");
  CHECK(result.diagnostics.back().message == "2 additional decode diagnostics were suppressed");
}

TEST_CASE("shadowed malformed entries are validated before normalization", "[serialize]") {
  // The invalid breakpoint has the same target as the valid later lane. It
  // must not disappear merely because the later payload would win the
  // duplicate-target collapse.
  const auto bad_lane =
      project_from_json(R"({"version":7,"tracks":[{"id":1,"automationLanes":[)"
                        R"({"targetParamId":7,"points":[{"ppq":-1.0,"value":0.25}]},)"
                        R"({"targetParamId":7,"points":[{"ppq":0.0,"value":0.75}]}]}]})");
  REQUIRE_FALSE(bad_lane.ok());
  REQUIRE(bad_lane.diagnostics.size() == 1);
  CHECK(bad_lane.diagnostics.front().severity == serialize::DiagnosticSeverity::kError);
  CHECK(bad_lane.diagnostics.front().code == "invalid_automation_breakpoint_ppq");
  CHECK(std::none_of(
      bad_lane.diagnostics.begin(), bad_lane.diagnostics.end(),
      [](const serialize::Diagnostic& d) { return d.code == "duplicate_automation_lane"; }));

  // A malformed payload is rejected while the sidecar entries are still raw
  // input. If an implementation first deduplicated by identity, the valid
  // later payload could incorrectly hide this first entry.
  const auto bad_sidecar = project_from_json(
      R"({"version":7,"assistSidecars":[)"
      R"({"moduleId":"m","targetTrackId":3,"regionStartPpq":0.0,"regionEndPpq":4.0,"payloadB64":"!!!!"},)"
      R"({"moduleId":"m","targetTrackId":3,"regionStartPpq":0.0,"regionEndPpq":4.0,"payloadB64":"Yg=="}]})");
  REQUIRE_FALSE(bad_sidecar.ok());
  REQUIRE(bad_sidecar.diagnostics.size() == 1);
  CHECK(bad_sidecar.diagnostics.front().severity == serialize::DiagnosticSeverity::kError);
  CHECK(bad_sidecar.diagnostics.front().code == "invalid_sidecar_payload");
  CHECK(std::none_of(
      bad_sidecar.diagnostics.begin(), bad_sidecar.diagnostics.end(),
      [](const serialize::Diagnostic& d) { return d.code == "duplicate_assist_sidecar"; }));
}

TEST_CASE("a present-but-wrong-typed scalar is rejected whatever its type", "[serialize]") {
  // The forward-compatibility contract covers unknown and ABSENT fields. A
  // present field of the wrong JSON type is malformed input, and the treatment
  // must not depend on the field's C++ type -- silently defaulting a wrong-typed
  // sample_rate would render the whole project at the wrong rate.
  struct Case {
    const char* what;
    const char* json;
  };
  const Case cases[] = {
      {"double", R"({"version":7,"sampleRate":"96000"})"},
      {"integer", R"({"version":7,"overlapPolicy":null})"},
      {"string", R"({"version":7,"tracks":[{"id":1,"name":5}]})"},
      {"boolean", R"({"version":7,"tracks":[{"id":1,"mute":"true"}]})"},
      {"float", R"({"version":7,"tracks":[{"id":1,"gain":"0.5"}]})"},
      {"MIDI data word", R"({"version":7,"midiContent":{"1":[{"ppq":0.0,"word0":"0x20903c40"}]}})"},
  };
  for (const Case& c : cases) {
    INFO(c.what);
    const auto result = project_from_json(c.json);
    REQUIRE_FALSE(result.ok());
    REQUIRE(result.has_error());
  }
}

TEST_CASE("an absent scalar still falls back to its default", "[serialize]") {
  // Only the wrong-type case is rejected: absence stays forward-compatible.
  const auto result = project_from_json(R"({"version":7,"tracks":[{"id":1}]})");
  REQUIRE(result.ok());
  REQUIRE_FALSE(result.has_error());
  REQUIRE(result.project->sample_rate() == 48000.0);
  const Track* track = result.project->find_track(1);
  REQUIRE(track != nullptr);
  REQUIRE(track->gain == 1.0f);
  REQUIRE_FALSE(track->mute);
  REQUIRE(track->name.empty());
}

TEST_CASE("serializer borrowed helpers preserve direct ABI controls", "[serialize]") {
  using sonare::serialize::detail::base64_encode;
  using sonare::serialize::detail::sidecar_from_json;
  using sonare::serialize::detail::str_or;

  CHECK(str_or(util::json::Value(util::json::Object{}), "", "name", "fallback") == "fallback");

  util::json::Object present;
  present["name"] = "present";
  CHECK(str_or(util::json::Value(std::move(present)), "", "name", "fallback") == "present");

  util::json::Object wrong_type;
  wrong_type["name"] = 17.0;
  bool wrong_type_threw = false;
  try {
    (void)str_or(util::json::Value(std::move(wrong_type)), "", "name", "fallback");
  } catch (const SonareException& error) {
    wrong_type_threw = true;
    CHECK(error.code() == ErrorCode::InvalidFormat);
    CHECK(std::string(error.what()) == "name must be a string");
  }
  CHECK(wrong_type_threw);

  util::json::Object metadata_first;
  metadata_first["moduleId"] = 17.0;
  metadata_first["payloadB64"] = "!!!!";
  AssistSidecar metadata_sidecar;
  bool metadata_threw = false;
  try {
    (void)sidecar_from_json(util::json::Value(std::move(metadata_first)), "", &metadata_sidecar);
  } catch (const SonareException& error) {
    metadata_threw = true;
    CHECK(std::string(error.what()) == "moduleId must be a string");
  }
  CHECK(metadata_threw);

  util::json::Object malformed_payload;
  malformed_payload["moduleId"] = "malformed.module";
  malformed_payload["payloadB64"] = "!!!!";
  AssistSidecar malformed_sidecar;
  malformed_sidecar.payload = {0xA5u};
  CHECK_FALSE(
      sidecar_from_json(util::json::Value(std::move(malformed_payload)), "", &malformed_sidecar));
  CHECK(malformed_sidecar.module_id == "malformed.module");
  CHECK(malformed_sidecar.payload.empty());

  const std::vector<uint8_t> two_bytes = {1u, 2u};
  util::json::Object resource_limited;
  resource_limited["moduleId"] = "resource.module";
  resource_limited["payloadB64"] = base64_encode(two_bytes);
  AssistSidecar limited_sidecar;
  limited_sidecar.payload = {0x5Au};
  CHECK_FALSE(
      sidecar_from_json(util::json::Value(std::move(resource_limited)), "", &limited_sidecar, 1u));
  CHECK(limited_sidecar.module_id == "resource.module");
  CHECK(limited_sidecar.payload.empty());

  std::vector<uint8_t> binary(256u);
  for (size_t index = 0; index < binary.size(); ++index) {
    binary[index] = static_cast<uint8_t>(index);
  }
  util::json::Object binary_object;
  binary_object["moduleId"] = "binary.module";
  binary_object["payloadB64"] = base64_encode(binary);
  AssistSidecar binary_sidecar;
  REQUIRE(sidecar_from_json(util::json::Value(std::move(binary_object)), "", &binary_sidecar));
  CHECK(binary_sidecar.payload == binary);

  const auto loader_payload_first =
      project_from_json(R"({"version":7,"assistSidecars":[{"moduleId":17,"payloadB64":17}]})");
  REQUIRE_FALSE(loader_payload_first.ok());
  REQUIRE_FALSE(loader_payload_first.diagnostics.empty());
  CHECK(loader_payload_first.diagnostics.front().code == "invalid_format");
  CHECK(loader_payload_first.diagnostics.front().message ==
        "assistSidecars[0].payloadB64 must be a string");
}

TEST_CASE("an absent annotation loads empty and a non-object one is refused", "[serialize]") {
  const auto absent = project_from_json(R"({"version":7})");
  REQUIRE(absent.ok());
  CHECK(absent.project->annotation().keys.empty());
  CHECK(absent.project->annotation().chords.empty());
  CHECK(absent.project->annotation().sections.empty());
  CHECK(absent.project->annotation().onsets.empty());

  for (const char* document :
       {R"({"version":7,"annotation":[]})", R"({"version":7,"annotation":null})"}) {
    INFO(document);
    const auto result = project_from_json(document);
    REQUIRE_FALSE(result.ok());
    REQUIRE_FALSE(result.diagnostics.empty());
    CHECK(result.diagnostics.back().code == "invalid_format");
  }
}

TEST_CASE("a wrong-typed container or array element is refused, never loaded empty",
          "[serialize]") {
  const char* const documents[] = {
      // Top-level containers of the wrong JSON type.
      R"({"version":7,"clips":{}})",
      R"({"version":7,"tracks":"x"})",
      R"({"version":7,"sources":7})",
      R"({"version":7,"markers":null})",
      R"({"version":7,"warpMaps":{}})",
      R"({"version":7,"assistSidecars":true})",
      R"({"version":7,"tempoSegments":{}})",
      R"({"version":7,"timeSignatures":"4/4"})",
      R"({"version":7,"midiContent":[]})",
      R"({"version":7,"scene":[]})",
      // Nested containers.
      R"({"version":7,"tracks":[{"id":1,"automationLanes":{}}]})",
      R"({"version":7,"tracks":[{"id":1,"automationLanes":[{"targetParamId":7,"points":7}]}]})",
      R"({"version":7,"clips":[{"id":1,"takes":"x"}]})",
      R"({"version":7,"clips":[{"id":1,"fadeIn":[]}]})",
      R"({"version":7,"annotation":{"chords":{}}})",
      R"({"version":7,"midiContent":{"1":{}}})",
      R"({"version":7,"midiContent":{"__sysexPayloads":[]}})",
      R"({"version":7,"midiContent":{"__sysexPayloads":{"1":5}}})",
      // Array elements that are not objects.
      R"({"version":7,"clips":["notobject",5]})",
      R"({"version":7,"tracks":[null]})",
      R"({"version":7,"sources":[1]})",
      R"({"version":7,"markers":[[]]})",
      R"({"version":7,"warpMaps":["w"]})",
      R"({"version":7,"assistSidecars":[false]})",
      R"({"version":7,"tempoSegments":[120]})",
      R"({"version":7,"tracks":[{"id":1,"automationLanes":[3]}]})",
      R"({"version":7,"warpMaps":[{"id":1,"anchors":[0,1]}]})",
      R"({"version":7,"annotation":{"sections":["verse"]}})",
      R"({"version":7,"annotation":{"chords":[{"extensions":["9"]}]}})",
      R"({"version":7,"midiContent":{"1":[null]}})",
  };
  for (const char* document : documents) {
    INFO(document);
    const auto result = project_from_json(document);
    REQUIRE_FALSE(result.ok());
    REQUIRE_FALSE(result.diagnostics.empty());
    CHECK(result.diagnostics.back().code == "invalid_format");
  }

  // Absent containers still take their defaults.
  const auto absent = project_from_json(R"({"version":7,"tracks":[{"id":1}]})");
  REQUIRE(absent.ok());
  REQUIRE(absent.project->tracks().size() == 1);
  CHECK(absent.project->tracks()[0].automation_lanes.empty());
  CHECK(absent.project->clips().empty());
}

TEST_CASE("a scene array with a non-object element is refused, never thinned", "[serialize]") {
  // The scene walker is reached both standalone (scene_from_json) and embedded
  // in a project document; both must refuse the same malformed element.
  const char* const scenes[] = {
      R"({"version":2,"strips":[null,{"id":"a"}]})",
      R"({"version":2,"strips":[{"id":"a","inserts":[1,{"processor":"gain"}]}]})",
      R"({"version":2,"strips":[{"id":"a","sends":[3,{"id":"s","destinationBusId":"bus"}]}],)"
      R"("buses":[{"id":"bus"}]})",
      R"({"version":2,"buses":["x",{"id":"bus"}]})",
      R"({"version":2,"buses":[{"id":"bus","inserts":["x"]}]})",
      R"({"version":2,"vcaGroups":[false,{"id":"v"}]})",
      R"({"version":2,"strips":[{"id":"a"}],"buses":[{"id":"bus"}],)"
      R"("connections":[null,{"source":"a","destination":"bus"}]})",
  };
  for (const char* scene_json : scenes) {
    INFO(scene_json);
    CHECK_THROWS(mixing::api::scene_from_json(scene_json));
    const auto loaded =
        project_from_json(std::string(R"({"version":7,"scene":)") + scene_json + "}");
    REQUIRE_FALSE(loaded.ok());
    REQUIRE_FALSE(loaded.diagnostics.empty());
    CHECK(loaded.diagnostics.back().code == "invalid_format");
  }

  // A scene of object elements loads with every entity and survives a save/load cycle.
  const std::string clean =
      R"({"version":2,"strips":[{"id":"a","inserts":[{"processor":"gain"}],)"
      R"("sends":[{"id":"s","destinationBusId":"bus"}]}],"buses":[{"id":"bus"}],)"
      R"("vcaGroups":[{"id":"v"}],"connections":[{"source":"a","destination":"bus"}]})";
  const auto loaded = project_from_json(R"({"version":7,"scene":)" + clean + "}");
  REQUIRE(loaded.ok());
  REQUIRE(loaded.project->scene().strips.size() == 1);
  REQUIRE(loaded.project->scene().strips.front().inserts.size() == 1);
  REQUIRE(loaded.project->scene().strips.front().sends.size() == 1);
  REQUIRE(loaded.project->scene().buses.size() == 1);
  REQUIRE(loaded.project->scene().vca_groups.size() == 1);
  REQUIRE(loaded.project->scene().connections.size() == 1);

  MidiContentStore empty;
  const auto reloaded = project_from_json(project_to_json(*loaded.project, empty));
  REQUIRE(reloaded.ok());
  REQUIRE(reloaded.project->scene().strips.size() == 1);
  REQUIRE(reloaded.project->scene().buses.size() == 1);
}

// ===========================================================================
// Edit-API invariants enforced on the load path
// ===========================================================================

/// Thirty-three extension numbers, one more than a chord may carry.
static const char* const kExtensions =
    "7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7";

TEST_CASE("a loaded position is never one the C ABI setters would reject", "[serialize]") {
  // `finite_non_negative` gates every position the project edit bridge accepts
  // (sonare_project_set_tempo_segments / _set_time_signatures / _set_marker), so
  // a document carrying a negative one describes a project no edit sequence
  // could have produced. Clamping would silently move musical content, so the
  // load fails the way the tempo decoder already fails a non-finite start.
  struct Case {
    const char* what;
    const char* json;
    const char* code;
  };
  const Case cases[] = {
      {"tempo segment", R"({"version":7,"tempoSegments":[{"startPpq":-1.0,"bpm":120.0}]})",
       "invalid_tempo_start_ppq"},
      {"time signature",
       R"({"version":7,"timeSignatures":[{"startPpq":-1.0,"numerator":4,"denominator":4}]})",
       "invalid_time_signature_start_ppq"},
      {"marker", R"({"version":7,"markers":[{"id":1,"ppq":-1.0}]})", "invalid_marker_ppq"},
      // Breakpoint positions reach the model through AutomationLane::set_points,
      // which enforces finiteness but not the sign; a negative one is silently
      // pulled to sample 0 by the bounce scheduler rather than reported.
      {"automation breakpoint",
       R"({"version":7,"tracks":[{"id":1,"automationLanes":[)"
       R"({"targetParamId":7,"points":[{"ppq":-1.0,"value":0.5}]}]}]})",
       "invalid_automation_breakpoint_ppq"},
      // MIDI clip events live in the content store beside the project, so they
      // are reached only because the invariant pass is handed that store too.
      {"MIDI event position",
       R"({"version":7,"midiContent":{"1":[{"ppq":-1.0,"word0":546323556,"word1":0}]}})",
       "invalid_midi_event_ppq"},
      // The same setter caps the position at kMaxPublicPpq (1e12); a finite
      // value past it loads and then computes nonsense sample positions.
      {"MIDI event beyond the public ppq ceiling",
       R"({"version":7,"midiContent":{"1":[{"ppq":1e30,"word0":546323556,"word1":0}]}})",
       "invalid_midi_event_ppq"},
      // The tempo and time-signature setters bound more than the position's
      // sign: sonare_project_set_tempo_segments runs valid_public_tempo_segment
      // and _set_time_signatures runs valid_public_time_signature_segment, so
      // each field those predicates reject must fail the load too.
      {"tempo segment beyond the public ppq ceiling",
       R"({"version":7,"tempoSegments":[{"startPpq":1e30,"bpm":120.0}]})", "invalid_tempo_segment"},
      // Already covered by the decoder's own per-field checks, which run first
      // and report a more specific code. Kept so the field is on the record as
      // covered rather than looking like a gap the next reader re-opens.
      {"tempo segment with a non-positive bpm",
       R"({"version":7,"tempoSegments":[{"startPpq":0.0,"bpm":0.0}]})", "invalid_tempo_bpm"},
      {"tempo segment beyond the public tempo ceiling",
       R"({"version":7,"tempoSegments":[{"startPpq":0.0,"bpm":100000.1}]})",
       "invalid_tempo_segment"},
      {"tempo ramp with a negative endBpm",
       R"({"version":7,"tempoSegments":[{"startPpq":0.0,"bpm":120.0,"endBpm":-1.0}]})",
       "invalid_tempo_end_bpm"},
      {"tempo ramp beyond the public tempo ceiling",
       R"({"version":7,"tempoSegments":[{"startPpq":0.0,"bpm":120.0,"endBpm":100000.1}]})",
       "invalid_tempo_segment"},
      {"time signature beyond the public ppq ceiling",
       R"({"version":7,"timeSignatures":[{"startPpq":1e30,"numerator":4,"denominator":4}]})",
       "invalid_time_signature_segment"},
      {"time signature with a non-positive numerator",
       R"({"version":7,"timeSignatures":[{"startPpq":0.0,"numerator":0,"denominator":4}]})",
       "invalid_time_signature"},
      {"time signature with a non-positive denominator",
       R"({"version":7,"timeSignatures":[{"startPpq":0.0,"numerator":4,"denominator":0}]})",
       "invalid_time_signature"},
      // The annotation setters admit a span from a non-negative start to an end
      // after it, and at most 32 extensions per chord.
      {"annotation key with a negative start",
       R"({"version":7,"annotation":{"keys":[{"startPpq":-1.0,"endPpq":4.0}]}})",
       "invalid_annotation_key_span"},
      {"annotation key with an empty span",
       R"({"version":7,"annotation":{"keys":[{"startPpq":4.0,"endPpq":4.0}]}})",
       "invalid_annotation_key_span"},
      {"annotation chord with a negative start",
       R"({"version":7,"annotation":{"chords":[{"startPpq":-1.0,"endPpq":4.0}]}})",
       "invalid_annotation_chord_span"},
      {"annotation chord ending before it starts",
       R"({"version":7,"annotation":{"chords":[{"startPpq":4.0,"endPpq":2.0}]}})",
       "invalid_annotation_chord_span"},
      {"annotation chord with more than 32 extensions",
       R"({"version":7,"annotation":{"chords":[{"startPpq":0.0,"endPpq":4.0,"extensions":[EXT]}]}})",
       "invalid_annotation_chord_extensions"},
  };
  for (const Case& c : cases) {
    std::string json = c.json;
    if (const auto at = json.find("EXT"); at != std::string::npos) json.replace(at, 3, kExtensions);
    INFO(c.what);
    const auto result = project_from_json(json);
    REQUIRE_FALSE(result.ok());
    REQUIRE(result.has_error());
    REQUIRE(std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                        [&](const serialize::Diagnostic& d) { return d.code == c.code; }));
  }

  // The tightened tempo/time-signature bounds must not start refusing a
  // document the edit API would have produced: a ramp at the exact ceilings,
  // and a second segment after it, both load.
  const auto at_bounds =
      project_from_json(R"({"version":7,"tempoSegments":[)"
                        R"({"startPpq":0.0,"bpm":100000.0,"endBpm":100000.0},)"
                        R"({"startPpq":1e12,"bpm":120.0,"endBpm":0.0}],)"
                        R"("timeSignatures":[{"startPpq":1e12,"numerator":7,"denominator":8}]})");
  REQUIRE(at_bounds.ok());
  REQUIRE_FALSE(at_bounds.has_error());
  REQUIRE(at_bounds.project->tempo_segments().size() == 2);
  REQUIRE(at_bounds.project->time_signatures().size() == 1);

  // The setters ALSO require strictly increasing start_ppq, but the load path
  // meets that by sorting and de-duplicating rather than by rejecting, so an
  // out-of-order document still loads and comes back ordered. That difference
  // is deliberate; tightening it here would refuse documents the encoder never
  // produces but older hand-edited ones may carry.
  const auto unordered =
      project_from_json(R"({"version":7,"tempoSegments":[)"
                        R"({"startPpq":960.0,"bpm":140.0},{"startPpq":0.0,"bpm":120.0}]})");
  REQUIRE(unordered.ok());
  REQUIRE(unordered.project->tempo_segments().size() == 2);
  REQUIRE(unordered.project->tempo_segments()[0].start_ppq == 0.0);
  REQUIRE(unordered.project->tempo_segments()[1].start_ppq == 960.0);

  const auto unordered_signatures =
      project_from_json(R"({"version":7,"timeSignatures":[)"
                        R"({"startPpq":8.0,"numerator":3,"denominator":4},)"
                        R"({"startPpq":0.0,"numerator":4,"denominator":4},)"
                        R"({"startPpq":8.0,"numerator":7,"denominator":8}]})");
  REQUIRE(unordered_signatures.ok());
  REQUIRE(unordered_signatures.project->time_signatures().size() == 2);
  REQUIRE(unordered_signatures.project->time_signatures()[0].start_ppq == 0.0);
  REQUIRE(unordered_signatures.project->time_signatures()[0].time_sig.numerator == 4);
  REQUIRE(unordered_signatures.project->time_signatures()[0].time_sig.denominator == 4);
  REQUIRE(unordered_signatures.project->time_signatures()[1].start_ppq == 8.0);
  REQUIRE(unordered_signatures.project->time_signatures()[1].time_sig.numerator == 7);
  REQUIRE(unordered_signatures.project->time_signatures()[1].time_sig.denominator == 8);

  const std::string normalized_signatures =
      project_to_json(*unordered_signatures.project, unordered_signatures.midi);
  const auto reloaded_signatures = project_from_json(normalized_signatures);
  REQUIRE(reloaded_signatures.ok());
  REQUIRE(reloaded_signatures.project->time_signatures().size() == 2);
  CHECK(reloaded_signatures.project->time_signatures()[0].start_ppq == 0.0);
  CHECK(reloaded_signatures.project->time_signatures()[0].time_sig.numerator == 4);
  CHECK(reloaded_signatures.project->time_signatures()[0].time_sig.denominator == 4);
  CHECK(reloaded_signatures.project->time_signatures()[1].start_ppq == 8.0);
  CHECK(reloaded_signatures.project->time_signatures()[1].time_sig.numerator == 7);
  CHECK(reloaded_signatures.project->time_signatures()[1].time_sig.denominator == 8);
  CHECK(project_to_json(*reloaded_signatures.project, reloaded_signatures.midi) ==
        normalized_signatures);

  // Zero is a legal position; only negatives are rejected.
  const auto ok =
      project_from_json(R"({"version":7,"tempoSegments":[{"startPpq":0.0,"bpm":120.0}],)"
                        R"("markers":[{"id":1,"ppq":0.0}],)"
                        R"("sources":[{"id":1,"kind":"midi","name":""}],)"
                        R"("tracks":[{"id":1,"kind":"midi","automationLanes":[)"
                        R"({"targetParamId":7,"points":[{"ppq":0.0,"value":0.5}]}]}],)"
                        R"("clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":1}],)"
                        R"("midiContent":{"1":[{"ppq":0.0,"word0":546323556,"word1":0}]}})");
  REQUIRE(ok.ok());
  REQUIRE_FALSE(ok.has_error());
  REQUIRE(ok.midi.events.at(1).size() == 1);
}

TEST_CASE("a loaded assist sidecar set has one entry per identity", "[serialize]") {
  // SetAssistSidecar overwrites the entry matching
  // (module_id, target_track_id, region_start_ppq, region_end_ppq) rather than
  // appending, and the remove command erases the first match. Two entries
  // sharing that identity make the second unreachable: it can be neither
  // updated nor deleted, and it keeps shadowing the first on every save.
  const std::string json = R"({"version":7,"assistSidecars":[)"
                           R"({"moduleId":"m","schemaVersion":1,"targetTrackId":3,)"
                           R"("regionStartPpq":0.0,"regionEndPpq":4.0,"payloadB64":"YQ=="},)"
                           R"({"moduleId":"m","schemaVersion":2,"targetTrackId":3,)"
                           R"("regionStartPpq":0.0,"regionEndPpq":4.0,"payloadB64":"Yg=="},)"
                           R"({"moduleId":"m","schemaVersion":9,"targetTrackId":4,)"
                           R"("regionStartPpq":0.0,"regionEndPpq":4.0,"payloadB64":"Yw=="}]})";
  const auto result = project_from_json(json);
  REQUIRE(result.ok());
  REQUIRE_FALSE(result.has_error());

  const auto& sidecars = result.project->assist_sidecars();
  REQUIRE(sidecars.size() == 2);
  // Last writer wins for the colliding identity; the distinct scope is kept.
  REQUIRE(sidecars[0].schema_version == 2);
  REQUIRE(sidecars[0].payload == std::vector<uint8_t>{'b'});
  REQUIRE(sidecars[1].target_track_id == 4);
  REQUIRE(std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                      [](const serialize::Diagnostic& d) {
                        return d.code == "duplicate_assist_sidecar" &&
                               d.severity == serialize::DiagnosticSeverity::kWarning;
                      }));

  // The survivor is addressable: setting it updates in place rather than
  // appending, and removing it leaves nothing behind for that identity.
  Project reloaded = *result.project;
  MidiContentStore store;
  AssistSidecar replacement = sidecars[0];
  replacement.schema_version = 77;
  REQUIRE(SetAssistSidecar(replacement).apply(reloaded, store));
  REQUIRE(reloaded.assist_sidecars().size() == 2);
  REQUIRE(reloaded.assist_sidecars()[0].schema_version == 77);
}

TEST_CASE("assist sidecar identity canonicalizes signed zero and keeps first slot", "[serialize]") {
  // The duplicate is interleaved with two distinct identities. Its signed-zero
  // region must compare equal to the first entry, while its complete payload
  // and schema replace the first slot rather than moving to the end.
  const auto result = project_from_json(
      R"({"version":7,"assistSidecars":[)"
      R"({"moduleId":"m","schemaVersion":1,"targetTrackId":3,"regionStartPpq":0.0,"regionEndPpq":-0.0,"payloadB64":"YQ=="},)"
      R"({"moduleId":"n","schemaVersion":2,"targetTrackId":3,"regionStartPpq":0.0,"regionEndPpq":4.0,"payloadB64":"Yg=="},)"
      R"({"moduleId":"m","schemaVersion":9,"targetTrackId":3,"regionStartPpq":-0.0,"regionEndPpq":0.0,"payloadB64":"Wg=="},)"
      R"({"moduleId":"k","schemaVersion":4,"targetTrackId":4,"regionStartPpq":0.0,"regionEndPpq":4.0,"payloadB64":"aw=="},)"
      R"({"moduleId":"n","schemaVersion":7,"targetTrackId":3,"regionStartPpq":0.0,"regionEndPpq":4.0,"payloadB64":"Tg=="}]})");
  REQUIRE(result.ok());
  REQUIRE_FALSE(result.has_error());
  REQUIRE(result.project->assist_sidecars().size() == 3);

  const auto& sidecars = result.project->assist_sidecars();
  CHECK(sidecars[0].module_id == "m");
  CHECK(sidecars[0].schema_version == 9);
  CHECK(sidecars[0].payload == std::vector<uint8_t>{'Z'});
  CHECK(sidecars[0].target_track_id == 3);
  CHECK(std::signbit(sidecars[0].region_start_ppq));
  CHECK(!std::signbit(sidecars[0].region_end_ppq));
  CHECK(sidecars[1].module_id == "n");
  CHECK(sidecars[1].schema_version == 7);
  CHECK(sidecars[1].payload == std::vector<uint8_t>{'N'});
  CHECK(sidecars[2].module_id == "k");
  REQUIRE(result.diagnostics.size() == 2);
  CHECK(result.diagnostics.front().severity == serialize::DiagnosticSeverity::kWarning);
  CHECK(result.diagnostics.front().code == "duplicate_assist_sidecar");
  CHECK(result.diagnostics.front().message ==
        "assist sidecar \"m\" is present more than once for the same target scope; kept the last "
        "one");
  CHECK(result.diagnostics[1].severity == serialize::DiagnosticSeverity::kWarning);
  CHECK(result.diagnostics[1].code == "duplicate_assist_sidecar");
  CHECK(result.diagnostics[1].message ==
        "assist sidecar \"n\" is present more than once for the same target scope; kept the last "
        "one");
}

TEST_CASE("marker key fields survive a save/load on any marker kind", "[serialize]") {
  // Older documents can carry nonzero key fields on a non-key marker.
  Project p;
  MidiContentStore midi;
  REQUIRE(
      SetMarker(0, 4.0, "cue", /*kind=*/1, /*key_fifths=*/100, /*key_minor=*/true).apply(p, midi));

  const std::string json = project_to_json(p, midi);
  const auto reloaded = project_from_json(json);
  REQUIRE(reloaded.ok());
  REQUIRE(reloaded.project->markers().size() == 1);
  const ProjectMarker& m = reloaded.project->markers().front();
  REQUIRE(m.kind == 1);
  REQUIRE(m.key_fifths == 100);
  REQUIRE(m.key_minor);

  // Still byte-stable, and a marker with zeroed key fields emits neither field.
  REQUIRE(project_to_json(*reloaded.project, reloaded.midi) == json);
  Project plain;
  MidiContentStore plain_midi;
  REQUIRE(SetMarker(0, 4.0, "cue").apply(plain, plain_midi));
  REQUIRE(project_to_json(plain, plain_midi).find("keyFifths") == std::string::npos);
}

TEST_CASE("key-signature marker fifths outside the SMF range are rejected", "[serialize]") {
  for (const int key_fifths : {-8, 8}) {
    INFO("key_fifths=" << key_fifths);
    const auto result = project_from_json(
        std::string(R"({"version":7,"markers":[{"id":1,"kind":"keySignature","keyFifths":)") +
        std::to_string(key_fifths) + R"(}]})");
    REQUIRE_FALSE(result.ok());
    REQUIRE(result.has_error());
    CHECK(std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                      [](const serialize::Diagnostic& d) { return d.code == "invalid_format"; }));
  }
}

TEST_CASE("invalid assist sidecar identity and regions are rejected", "[serialize]") {
  const auto empty_module =
      project_from_json(R"({"version":7,"assistSidecars":[{"moduleId":""}]})");
  REQUIRE_FALSE(empty_module.ok());
  REQUIRE(empty_module.has_error());
  CHECK(std::any_of(
      empty_module.diagnostics.begin(), empty_module.diagnostics.end(),
      [](const serialize::Diagnostic& d) { return d.code == "invalid_assist_sidecar_module_id"; }));

  // Every decoded string refuses an embedded NUL, so the reader refuses it naming the field.
  const auto embedded_nul =
      project_from_json(R"({"version":7,"assistSidecars":[{"moduleId":"bad\u0000id"}]})");
  REQUIRE_FALSE(embedded_nul.ok());
  REQUIRE(embedded_nul.has_error());
  CHECK(embedded_nul.diagnostics.back().code == "invalid_format");
  CHECK(embedded_nul.diagnostics.back().message.find("assistSidecars[0].moduleId") !=
        std::string::npos);

  struct RegionCase {
    const char* json_field;
    const char* diagnostic_code;
  };
  for (const RegionCase c :
       {RegionCase{"regionStartPpq", "invalid_assist_sidecar_region_start_ppq"},
        RegionCase{"regionEndPpq", "invalid_assist_sidecar_region_end_ppq"}}) {
    INFO(c.json_field);
    const auto result =
        project_from_json(std::string(R"({"version":7,"assistSidecars":[{"moduleId":"m",)") + "\"" +
                          c.json_field + R"(":-1.0}]})");
    REQUIRE_FALSE(result.ok());
    REQUIRE(result.has_error());
    CHECK(std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                      [&](const serialize::Diagnostic& d) { return d.code == c.diagnostic_code; }));
  }
}

TEST_CASE("valid empty sidecar region and unknown module survive load", "[serialize]") {
  const auto result = project_from_json(
      R"({"version":7,"assistSidecars":[{"moduleId":"unknown.module","schemaVersion":0,"targetTrackId":0,"regionStartPpq":4.0,"regionEndPpq":2.0}]})");
  REQUIRE(result.ok());
  REQUIRE(result.project->assist_sidecars().size() == 1);
  const AssistSidecar& sidecar = result.project->assist_sidecars().front();
  CHECK(sidecar.module_id == "unknown.module");
  CHECK(sidecar.schema_version == 0);
  CHECK(sidecar.target_track_id == 0);
  CHECK(sidecar.region_start_ppq == 4.0);
  CHECK(sidecar.region_end_ppq == 2.0);
}

TEST_CASE("an embedded scene is walked in place rather than reparsed", "[serialize]") {
  // scene_from_value must produce exactly what scene_from_json produces for the
  // same document, so removing the dump/reparse round trip is behaviour-neutral.
  const std::string scene_json =
      R"({"version":2,"strips":[{"id":"a","faderDb":-3.5,"pan":0.25,)"
      R"("inserts":[{"slot":"post","processor":"gain","params":{}}],)"
      R"("sends":[{"id":"s","destinationBusId":"bus","sendDb":-6.0,"timing":"preFader"}]}],)"
      R"("buses":[{"id":"bus","role":"aux","width":0.5}],)"
      R"("vcaGroups":[{"id":"v","gainDb":-1.0,"members":["a"]}],)"
      R"("connections":[{"source":"a","destination":"bus"}]})";

  const mixing::api::Scene via_string = mixing::api::scene_from_json(scene_json);
  const mixing::api::Scene via_value = mixing::api::scene_from_value(util::json::parse(scene_json));
  REQUIRE(mixing::api::scene_to_json(via_value) == mixing::api::scene_to_json(via_string));

  // And the project-embedded path still yields the same scene.
  const auto loaded = project_from_json(R"({"version":7,"scene":)" + scene_json + "}");
  REQUIRE(loaded.ok());
  REQUIRE(mixing::api::scene_to_json(loaded.project->scene()) ==
          mixing::api::scene_to_json(via_string));

  // A malformed embedded scene still reports through the project serializer's
  // InvalidFormat channel rather than the standalone InvalidParameter one.
  const auto bad = project_from_json(R"({"version":7,"scene":{"version":99}})");
  REQUIRE_FALSE(bad.ok());
  REQUIRE(bad.has_error());
}

TEST_CASE("rich scene bytes match between standalone and embedded encoding", "[serialize]") {
  mixing::api::Scene scene;

  mixing::api::Strip strip;
  strip.id = "strip\"quoted\\slash\nline";
  strip.fader_db = -2.5f;
  strip.pan = -0.25f;
  strip.metering.lufs = false;
  strip.metering.true_peak_oversample = 8;
  strip.inserts.emplace_back(mixing::api::InsertSlot::PreFader, "third.party.echo",
                             R"({"escaped":"quote\" slash\\ newline\n","nested":{"value":1}})",
                             "bus\"side\\chain");
  mixing::api::Send send;
  send.id = "send\nquoted";
  send.destination_bus_id = "bus\"quoted";
  send.send_db = -4.0f;
  send.timing = mixing::api::SendTiming::PreFader;
  strip.sends.push_back(send);
  strip.eq.enabled = false;
  mastering::eq::EqBand band;
  band.type = mastering::eq::EqBandType::LowShelf;
  band.frequency_hz = 140.0f;
  band.gain_db = -1.75f;
  band.enabled = true;
  strip.eq.bands.push_back(band);
  scene.strips.push_back(strip);

  mixing::api::Bus bus("bus\"quoted", "aux");
  // Leave layout/width at defaults to pin omission of default fields while the
  // insert still exercises the bus-side tree builder.
  bus.inserts.emplace_back(mixing::api::InsertSlot::PostFader, "third.party.delay",
                           R"({"mix":0.25,"label":"back\\slash"})");
  scene.buses.push_back(bus);

  mixing::api::VcaGroup vca;
  vca.id = "vca\"group";
  vca.gain_db = -1.5f;
  vca.members = {strip.id};
  scene.vca_groups.push_back(vca);
  scene.connections.push_back({strip.id, bus.id});

  const std::string standalone = mixing::api::scene_to_json(scene);
  const auto standalone_value = util::json::parse(standalone);
  REQUIRE(standalone_value.is_object());
  REQUIRE(standalone_value["strips"].as_array().size() == 1);
  CHECK(standalone_value["strips"][0]["id"].as_string() == strip.id);
  CHECK(standalone_value["strips"][0]["inserts"][0]["params"]["nested"]["value"].as_number() ==
        1.0);
  CHECK_FALSE(standalone_value["buses"][0].contains("layout"));
  CHECK_FALSE(standalone_value["buses"][0].contains("width"));
  CHECK(standalone.find("\\\"quoted") != std::string::npos);
  CHECK(standalone.find("\\nquoted") != std::string::npos);

  Project project;
  MidiContentStore midi;
  project.scene() = scene;
  const std::string project_json = project_to_json(project, midi);
  const auto project_value = util::json::parse(project_json);
  REQUIRE(project_value.contains("scene"));
  CHECK(util::json::dump(project_value["scene"]) == standalone);

  const auto reloaded = project_from_json(project_json);
  REQUIRE(reloaded.ok());
  CHECK(mixing::api::scene_to_json(reloaded.project->scene()) == standalone);
}

TEST_CASE("scene params may fit standalone admission but exceed embedded depth", "[serialize]") {
  // The scene reader admits a params object at the parser's depth boundary.
  // Attaching that same object beneath scene/strips/inserts adds wrappers, so
  // the project serializer must fail through the dump/parse JsonError path.
  // The outer params object is one of the 128 admitted levels; the project
  // wrappers then push the same tree beyond the parser's max depth.
  constexpr size_t kNestedObjects = 127;
  std::string params = "{";
  for (size_t index = 0; index < kNestedObjects; ++index) params += "\"x\":{";
  params += "\"value\":0";
  params.append(kNestedObjects, '}');
  params += '}';

  mixing::api::Scene scene;
  mixing::api::Strip strip;
  strip.id = "depth";
  strip.inserts.emplace_back(mixing::api::InsertSlot::PreFader, "third.party.depth", params);
  scene.strips.push_back(std::move(strip));

  // Standalone admission is the producer's own params contract and remains
  // valid at this boundary.
  const std::string standalone = mixing::api::scene_to_json(scene);
  REQUIRE_FALSE(standalone.empty());

  // Capture the standalone scene dump/parse error independently. The project
  // serializer intentionally reaches this same parse path after embedding the
  // scene, so its exception must retain the canonical byte position and text.
  bool standalone_caught = false;
  std::size_t standalone_position = 0;
  std::string standalone_message;
  try {
    (void)util::json::parse(standalone);
  } catch (const util::json::JsonError& error) {
    standalone_caught = true;
    standalone_position = error.position();
    standalone_message = error.what();
  }
  REQUIRE(standalone_caught);

  Project project;
  MidiContentStore midi;
  project.scene() = std::move(scene);
  bool caught = false;
  try {
    (void)project_to_json(project, midi);
  } catch (const util::json::JsonError& error) {
    caught = true;
    CHECK(error.position() == standalone_position);
    CHECK(std::string(error.what()) == standalone_message);
  }
  CHECK(caught);
}

TEST_CASE("try_project_to_json clears output at every persistence budget boundary", "[serialize]") {
  Project project;
  MidiContentStore midi;
  AudioSourceRef source;
  source.uri = "file://budget.wav";
  const SourceId source_id = project.add_audio_source(source);
  Track track;
  track.kind = Track::Kind::kAudio;
  const TrackId track_id = project.add_track(track);
  REQUIRE(source_id != 0);
  REQUIRE(track_id != 0);
  EditClip clip;
  clip.track_id = track_id;
  clip.source_id = source_id;
  clip.length_ppq = 1.0;
  REQUIRE(project.add_clip(clip) != 0);

  AssistSidecar sidecar;
  sidecar.module_id = "budget.module";
  sidecar.schema_version = 4;
  sidecar.payload = {1, 2, 3};
  project.add_assist_sidecar(std::move(sidecar));

  const auto shape = serialize::measure_project_document(project, midi);
  REQUIRE(shape.json_bytes > 0u);
  REQUIRE(shape.json_nodes > 0u);
  REQUIRE(shape.entities > 0u);
  REQUIRE(shape.string_bytes > 0u);
  REQUIRE(shape.decoded_payload_bytes == 3u);
  const resource::ProjectImportResourceLimits exact{shape.json_bytes, shape.json_nodes,
                                                    shape.entities, shape.string_bytes,
                                                    shape.decoded_payload_bytes};
  std::string output = "stale";
  REQUIRE(serialize::try_project_to_json(project, midi, &output, exact));
  REQUIRE_FALSE(output.empty());
  CHECK(output == serialize::project_to_json(project, midi, exact));

  const auto expect_rejected = [&](const char* axis, size_t measured, auto set_limit) {
    INFO(axis);
    REQUIRE(measured > 0u);
    auto below = exact;
    set_limit(below, measured - 1u);
    output = "stale";
    CHECK_FALSE(serialize::try_project_to_json(project, midi, &output, below));
    CHECK(output.empty());

    bool threw = false;
    try {
      (void)serialize::project_to_json(project, midi, below);
    } catch (const SonareException& error) {
      threw = true;
      CHECK(error.code() == ErrorCode::InvalidState);
      CHECK(std::string(error.what()) ==
            "encoded project exceeds the persistence budget and could not be loaded back");
    }
    CHECK(threw);
  };
  expect_rejected("json bytes", shape.json_bytes,
                  [](auto& limits, size_t value) { limits.max_json_bytes = value; });
  expect_rejected("json nodes", shape.json_nodes,
                  [](auto& limits, size_t value) { limits.max_json_nodes = value; });
  expect_rejected("entities", shape.entities,
                  [](auto& limits, size_t value) { limits.max_entities = value; });
  expect_rejected("string bytes", shape.string_bytes,
                  [](auto& limits, size_t value) { limits.max_string_bytes = value; });
  expect_rejected("decoded payload bytes", shape.decoded_payload_bytes,
                  [](auto& limits, size_t value) { limits.max_decoded_payload_bytes = value; });
}

TEST_CASE("orphan MIDI event lists and dangling SysEx handles are dropped on load", "[serialize]") {
  // Key "2" is the id the loader's clip counter hands out next.
  const auto result =
      project_from_json(R"({"version":7,"sources":[{"id":1,"kind":"midi","name":""}],)"
                        R"("tracks":[{"id":1,"kind":"midi"}],)"
                        R"("clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":4}],)"
                        R"("midiContent":{"1":[{"ppq":0.0,"word0":546323556,"word1":0},)"
                        R"({"ppq":0.5,"word0":805306368,"word1":0,"sysexHandle":7},)"
                        R"({"ppq":1.0,"word0":805306368,"word1":0,"sysexHandle":9}],)"
                        R"("2":[{"ppq":0.0,"word0":546323556,"word1":0}],)"
                        R"("__sysexPayloads":{"7":"AQI="}}})");
  REQUIRE(result.ok());
  int orphan_warnings = 0;
  int dangling_warnings = 0;
  for (const auto& d : result.diagnostics) {
    if (d.code == "dropped_orphan_midi_events") ++orphan_warnings;
    if (d.code == "dropped_dangling_sysex_event") ++dangling_warnings;
  }
  CHECK(orphan_warnings == 1);
  CHECK(dangling_warnings == 1);

  // Every retained key names a live clip and every retained handle resolves.
  for (const auto& [clip_id, events] : result.midi.events) {
    CHECK(result.project->has_clip(clip_id));
    for (const MidiClipEvent& event : events) {
      if (event.sysex_handle == 0) continue;
      CHECK(result.midi.sysex_payloads.count(event.sysex_handle) == 1);
    }
  }
  REQUIRE(result.midi.events.count(1) == 1);
  CHECK(result.midi.events.at(1).size() == 2);
  CHECK(result.midi.events.count(2) == 0);

  // A freshly added clip starts with no events.
  Project project = *result.project;
  MidiContentStore midi = result.midi;
  EditClip clip;
  clip.track_id = 1;
  clip.source_id = 1;
  clip.start_ppq = 8.0;
  clip.length_ppq = 4.0;
  AddClip add(clip);
  REQUIRE(add.apply(project, midi));
  CHECK(add.allocated_id() == 2);
  CHECK(midi.events.count(add.allocated_id()) == 0);
}

TEST_CASE("a negative track or clip gain loads as silence with one warning each", "[serialize]") {
  const auto result = project_from_json(
      R"({"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1,"gain":-0.5}],)"
      R"("clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":1,"gain":-2}]})");
  REQUIRE(result.ok());
  REQUIRE(result.project->tracks().size() == 1);
  CHECK(result.project->tracks()[0].gain == 0.0f);
  CHECK(result.project->clips()[0].gain == 0.0f);
  const auto count = [&](const char* code) {
    return std::count_if(result.diagnostics.begin(), result.diagnostics.end(),
                         [&](const serialize::Diagnostic& d) { return d.code == code; });
  };
  CHECK(count("track_gain_clamped") == 1);
  CHECK(count("clip_gain_clamped") == 1);
}

namespace {

std::string sidecar_document(int version, const char* module_id) {
  return std::string("{\"version\":") + std::to_string(version) +
         ",\"assistSidecars\":[{\"moduleId\":\"" + module_id +
         "\",\"schemaVersion\":1,\"targetTrackId\":0,\"regionStartPpq\":0,"
         "\"regionEndPpq\":0,\"payloadB64\":\"\"}]}";
}

}  // namespace

TEST_CASE("a built-in assist module id in its earlier spelling is refused naming the current one",
          "[serialize][assist]") {
  const struct {
    const char* old_id;
    const char* new_id;
  } kRenamed[] = {
      {"sonare.builtin.chord_tone_generator", "sonare.builtin.chordToneGenerator"},
      {"sonare.builtin.diatonic_harmonizer", "sonare.builtin.diatonicHarmonizer"},
  };
#if defined(SONARE_WITH_ASSIST)
  CHECK(std::string(kRenamed[0].new_id) == midi::assist::modules::ChordToneGenerator::kModuleId);
  CHECK(std::string(kRenamed[1].new_id) == midi::assist::modules::DiatonicHarmonizer::kModuleId);
#endif
  for (const auto& r : kRenamed) {
    CAPTURE(r.old_id);
    auto current =
        project_from_json(sidecar_document(serialize::SONARE_PROJECT_SCHEMA_VERSION, r.new_id));
    REQUIRE(current.ok());
    CHECK(current.project->assist_sidecars()[0].module_id == r.new_id);

    auto refused =
        project_from_json(sidecar_document(serialize::SONARE_PROJECT_SCHEMA_VERSION, r.old_id));
    CHECK_FALSE(refused.ok());
    CHECK_FALSE(refused.project.has_value());
    REQUIRE_FALSE(refused.diagnostics.empty());
    CHECK(refused.diagnostics.back().message.find(r.new_id) != std::string::npos);
  }
}

TEST_CASE("earlier MIDI event fields are refused with the accepted field list",
          "[serialize][project-unknown-keys]") {
  const auto document = [](const std::string& event) {
    return R"({"version":7,"sources":[{"id":1,"kind":"midi","name":""}],)"
           R"("tracks":[{"id":1,"kind":"midi"}],)"
           R"("clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":1}],)"
           R"("midiContent":{"1":[)" +
           event + "]}}";
  };
  const auto current = project_from_json(document(R"({"ppq":0.0,"word0":546323556,"word1":0})"));
  REQUIRE(current.ok());
  REQUIRE(current.midi.events.at(1).size() == 1);
  CHECK(current.midi.events.at(1)[0].word0 == 546323556u);

  const struct {
    const char* event;
    const char* earlier_key;
  } kEarlier[] = {
      {R"({"ppq":0.0,"data0":546323556,"data1":0})", "data0"},
      {R"({"ppq":0.0,"word0":546323556,"data1":0})", "data1"},
  };
  for (const auto& e : kEarlier) {
    CAPTURE(e.event);
    const auto refused = project_from_json(document(e.event));
    CHECK_FALSE(refused.ok());
    CHECK_FALSE(refused.project.has_value());
    REQUIRE_FALSE(refused.diagnostics.empty());
    CHECK(refused.diagnostics.back().message == std::string("unknown key midiContent.1[0].") +
                                                    e.earlier_key +
                                                    " (expected ppq, sysexHandle, word0, word1)");
  }
}

TEST_CASE("project JSON keeps a tempo and meter map that starts after zero", "[serialize]") {
  Project p;
  transport::TempoSegment tempo;
  tempo.start_ppq = 0.5;
  tempo.bpm = 100.0;
  p.set_tempo_segments({tempo});
  transport::TimeSignatureSegment meter;
  meter.start_ppq = 0.5;
  meter.time_sig = {3, 4};
  p.set_time_signatures({meter});

  const auto result = project_from_json(project_to_json(p, {}));
  REQUIRE(result.ok());
  REQUIRE(result.project->tempo_segments().size() == 1);
  CHECK(result.project->tempo_segments()[0].start_ppq == 0.5);
  CHECK(result.project->tempo_segments()[0].bpm == 100.0);
  REQUIRE(result.project->time_signatures().size() == 1);
  CHECK(result.project->time_signatures()[0].start_ppq == 0.5);
  CHECK(result.project->time_signatures()[0].time_sig.numerator == 3);
  CHECK(result.project->time_signatures()[0].time_sig.denominator == 4);
}

TEST_CASE("a loaded MIDI event is one the event setters could have stored", "[serialize]") {
  const auto document = [](const char* source_kind, const char* events) {
    const bool midi = std::string(source_kind) == "midi";
    return std::string(R"({"version":7,"sources":[{"id":1,"kind":")") + source_kind +
           (midi ? R"(","name":"")" : R"(")") + R"(}],"tracks":[{"id":1,"kind":")" + source_kind +
           R"("}],"clips":[{"id":1,"trackId":1,"sourceId":1,"lengthPpq":4}],)"
           R"("midiContent":{"1":[)" +
           events + R"(],"__sysexPayloads":{"7":"AQI="}}})";
  };
  struct Case {
    const char* what;
    const char* source_kind;
    const char* events;
    const char* code;
  };
  const Case cases[] = {
      {"utility message type", "midi", R"({"ppq":0.0,"word0":1,"word1":0})", "invalid_midi_event"},
      {"SysEx handle on a channel-voice message", "midi",
       R"({"ppq":0.0,"word0":546323556,"word1":0,"sysexHandle":7})", "invalid_midi_event"},
      {"Data64 message without a handle", "midi", R"({"ppq":0.0,"word0":805306368,"word1":0})",
       "invalid_midi_event"},
      {"Data64 message with bits 16-23 set", "midi",
       R"({"ppq":0.0,"word0":805371904,"word1":0,"sysexHandle":7})", "invalid_midi_event"},
      {"Data64 message with a non-zero word1", "midi",
       R"({"ppq":0.0,"word0":805306368,"word1":1,"sysexHandle":7})", "invalid_midi_event"},
      {"position beyond the public ceiling", "midi",
       R"({"ppq":1.000001e12,"word0":546323556,"word1":0})", "invalid_midi_event_ppq"},
      {"events on a clip whose source is audio", "audio",
       R"({"ppq":0.0,"word0":546323556,"word1":0})", "invalid_midi_event_clip"},
  };
  for (const Case& c : cases) {
    INFO(c.what);
    const auto result = project_from_json(document(c.source_kind, c.events));
    REQUIRE_FALSE(result.ok());
    REQUIRE_FALSE(result.diagnostics.empty());
    CHECK(result.diagnostics.back().severity == serialize::DiagnosticSeverity::kError);
    CHECK(result.diagnostics.back().code == c.code);
  }

  const auto accepted = project_from_json(
      document("midi", R"({"ppq":0.0,"word0":546323556,"word1":0},)"
                       R"({"ppq":1e12,"word0":805306368,"word1":0,"sysexHandle":7})"));
  REQUIRE(accepted.ok());
  REQUIRE(accepted.midi.events.count(1) == 1);
  CHECK(accepted.midi.events.at(1).size() == 2);
  const auto reloaded = project_from_json(project_to_json(*accepted.project, accepted.midi));
  REQUIRE(reloaded.ok());
  CHECK(reloaded.midi.events.at(1).size() == 2);
}

TEST_CASE("a loaded string never carries an embedded NUL", "[serialize]") {
  const struct {
    const char* json;
    const char* path;
  } cases[] = {
      {R"({"version":7,"tracks":[{"id":1,"name":"a\u0000b"}]})", "tracks[0].name"},
      {R"({"version":7,"tracks":[{"id":1,"outputTarget":"bus\u0000"}]})", "tracks[0].outputTarget"},
      {R"({"version":7,"markers":[{"id":1,"ppq":0.0,"name":"\u0000"}]})", "markers[0].name"},
      {R"({"version":7,"annotation":{"sections":[{"startPpq":0.0,"endPpq":4.0,)"
       R"("label":"verse\u0000"}]}})",
       "annotation.sections[0].label"},
  };
  for (const auto& c : cases) {
    INFO(c.path);
    const auto result = project_from_json(c.json);
    REQUIRE_FALSE(result.ok());
    REQUIRE_FALSE(result.diagnostics.empty());
    CHECK(result.diagnostics.back().code == "invalid_format");
    CHECK(result.diagnostics.back().message.find(c.path) != std::string::npos);
    CHECK(result.diagnostics.back().message.find("embedded NUL") != std::string::npos);
  }
}

TEST_CASE("a loaded annotation section is one the section setter admits", "[serialize]") {
  const struct {
    const char* json;
    const char* code;
  } cases[] = {
      {R"({"version":7,"annotation":{"sections":[{"startPpq":4.0,"endPpq":2.0,"label":"v"}]}})",
       "invalid_annotation_section_span"},
      {R"({"version":7,"annotation":{"sections":[{"startPpq":0.0,"endPpq":4.0,"label":" \t"}]}})",
       "invalid_annotation_section_label"},
  };
  for (const auto& c : cases) {
    INFO(c.json);
    const auto result = project_from_json(c.json);
    REQUIRE_FALSE(result.ok());
    REQUIRE_FALSE(result.diagnostics.empty());
    CHECK(result.diagnostics.back().code == c.code);
  }
  const auto accepted = project_from_json(
      R"({"version":7,"annotation":{"sections":[{"startPpq":0.0,"endPpq":1e12,"label":"v"}]}})");
  REQUIRE(accepted.ok());
  CHECK(accepted.project->annotation().sections.size() == 1);

  // A section past the setters' 1e12 ceiling still loads, kept as written, with a warning.
  const auto beyond = project_from_json(
      R"({"version":7,"annotation":{"sections":[{"startPpq":0.0,"endPpq":2e12,"label":"v"}]}})");
  REQUIRE(beyond.ok());
  REQUIRE(beyond.project->annotation().sections.size() == 1);
  CHECK(beyond.project->annotation().sections[0].end_ppq == 2e12);
  CHECK(std::any_of(
      beyond.diagnostics.begin(), beyond.diagnostics.end(),
      [](const serialize::Diagnostic& d) { return d.code == "ppq_beyond_public_range"; }));
}

TEST_CASE("a loaded position past the public ppq ceiling loads with a warning", "[serialize]") {
  const std::string clip =
      R"({"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1}],"clips":[{"id":1,)"
      R"("trackId":1,"sourceId":1,)";
  const struct {
    std::string json;
    const char* what;
  } cases[] = {
      {R"({"version":7,"markers":[{"id":1,"ppq":2e12}]})", "marker"},
      {clip + R"("lengthPpq":1,"startPpq":2e12}]})", "clip start"},
      {clip + R"("lengthPpq":2e12}]})", "clip length"},
      {clip + R"("lengthPpq":1,"sourceOffsetPpq":2e12}]})", "clip source offset"},
      {clip + R"("lengthPpq":1,"fadeIn":{"lengthPpq":2e12}}]})", "fade"},
      {clip + R"("lengthPpq":1,"loopMode":"loop","loopLengthPpq":2e12}]})", "loop length"},
      {clip + R"("lengthPpq":1,"loopCrossfadePpq":2e12}]})", "loop crossfade"},
      {clip + R"("lengthPpq":1,"takes":[{"id":1,"sourceOffsetPpq":2e12}]}]})", "take offset"},
      {R"({"version":7,"tracks":[{"id":1,"automationLanes":[)"
       R"({"targetParamId":7,"points":[{"ppq":2e12,"value":0.5}]}]}]})",
       "breakpoint"},
      {R"({"version":7,"annotation":{"keys":[{"startPpq":0.0,"endPpq":2e12}]}})", "key span"},
      {R"({"version":7,"annotation":{"chords":[{"startPpq":0.0,"endPpq":2e12}]}})", "chord span"},
      {R"({"version":7,"assistSidecars":[{"moduleId":"m","schemaVersion":1,"targetTrackId":3,)"
       R"("regionStartPpq":0.0,"regionEndPpq":2e12,"payloadB64":"YQ=="}]})",
       "sidecar region"},
  };
  for (const auto& c : cases) {
    INFO(c.what);
    const auto result = project_from_json(c.json);
    REQUIRE(result.ok());
    CHECK(std::any_of(
        result.diagnostics.begin(), result.diagnostics.end(),
        [](const serialize::Diagnostic& d) { return d.code == "ppq_beyond_public_range"; }));
  }

  // A comp segment past 1e12 is not refused for its position (the take structure may still be).
  const auto comp =
      project_from_json(clip + R"("lengthPpq":3e12,"takes":[{"id":1}],)"
                               R"("compSegments":[{"takeId":1,"startPpq":0,"endPpq":2e12}]}]})");
  CHECK(std::none_of(
      comp.diagnostics.begin(), comp.diagnostics.end(),
      [](const serialize::Diagnostic& d) { return d.code == "invalid_clip_comp_segment_ppq"; }));

  // Non-finite and negative positions stay refused.
  const auto negative = project_from_json(R"({"version":7,"markers":[{"id":1,"ppq":-1.0}]})");
  REQUIRE_FALSE(negative.ok());
  CHECK(negative.diagnostics.back().code == "invalid_marker_ppq");

  const auto at_bound = project_from_json(
      R"({"version":7,"markers":[{"id":1,"ppq":1e12}],)"
      R"("sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1,"automationLanes":[)"
      R"({"targetParamId":7,"points":[{"ppq":1e12,"value":0.5}]}]}],)"
      R"("clips":[{"id":1,"trackId":1,"sourceId":1,"startPpq":1e12,"lengthPpq":1e12,)"
      R"("sourceOffsetPpq":1e12}],)"
      R"("annotation":{"keys":[{"startPpq":0.0,"endPpq":1e12}],)"
      R"("chords":[{"startPpq":0.0,"endPpq":1e12}]},)"
      R"("assistSidecars":[{"moduleId":"m","schemaVersion":1,"targetTrackId":1,)"
      R"("regionStartPpq":1e12,"regionEndPpq":1e12,"payloadB64":"YQ=="}]})");
  REQUIRE(at_bound.ok());
  CHECK(at_bound.project->clips().size() == 1);
}
