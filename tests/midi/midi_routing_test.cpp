/// @file midi_routing_test.cpp
/// @brief MIDI routing / cc_map / clock_sync / capture tests. Covers filter /
///        remap / thru + overflow telemetry + alloc-0 routing; CC <-> automation
///        mapping + MIDI learn; clock / MTC / SPP generate+parse round-trips; and
///        capture draining queued events into a MidiClip with correct PPQ/order.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "midi/capture.h"
#include "midi/cc_map.h"
#include "midi/clock_sync.h"
#include "midi/controller_numbers.h"
#include "midi/midi_event.h"
#include "midi/routing.h"
#include "midi/ump.h"
#include "support/alloc_guard.h"
#include "transport/tempo_map.h"

namespace {

using sonare::midi::CcBinding;
using sonare::midi::CcMap;
using sonare::midi::ClockByteOutput;
using sonare::midi::ClockGenerator;
using sonare::midi::ClockParser;
using sonare::midi::kCcAnyChannel;
using sonare::midi::kRouteAnyChannel;
using sonare::midi::kRouteAnyGroup;
using sonare::midi::kRouteNoRemap;
using sonare::midi::make_midi1_control_change;
using sonare::midi::make_midi1_note_off;
using sonare::midi::make_midi1_note_on;
using sonare::midi::make_midi2_control_change;
using sonare::midi::MidiCapture;
using sonare::midi::MidiClip;
using sonare::midi::MidiClipEvent;
using sonare::midi::MidiEvent;
using sonare::midi::MidiRouteConfig;
using sonare::midi::MidiRouteOutput;
using sonare::midi::MidiRouter;
using sonare::midi::MtcQuarterFrameGenerator;
using sonare::midi::MtcTime;
using sonare::test::AllocationGuard;
using sonare::transport::TempoMap;
using sonare::transport::TempoSegment;

MidiEvent note_on_event(int64_t frame, uint8_t group, uint8_t channel, uint8_t note) {
  MidiEvent ev;
  ev.render_frame = frame;
  ev.ump = make_midi1_note_on(group, channel, note, 100);
  return ev;
}

// TempoMap is non-copyable/non-movable (it owns RtSnapshot members), so callers
// declare it locally and pass it here to be configured in place.
void configure_tempo_map(TempoMap* map, double bpm) {
  map->prepare(48000.0);
  TempoSegment seg;
  seg.start_ppq = 0.0;
  seg.bpm = bpm;
  seg.start_sample = 0.0;
  map->set_segments({seg});
}

}  // namespace

// ===========================================================================
// routing
// ===========================================================================

TEST_CASE("MidiRouter filters by group and channel", "[midi]") {
  MidiRouter router;
  MidiRouteConfig cfg;
  cfg.filter_group = 1;
  cfg.filter_channel = 3;
  router.set_config(cfg);

  std::vector<MidiEvent> input = {
      note_on_event(0, 1, 3, 60),  // pass
      note_on_event(1, 1, 4, 61),  // wrong channel
      note_on_event(2, 0, 3, 62),  // wrong group
      note_on_event(3, 1, 3, 63),  // pass
  };
  MidiRouteOutput out;
  const size_t written = router.process(input.data(), input.size(), &out);
  REQUIRE(written == 2);
  REQUIRE(out.size == 2);
  REQUIRE(out.events[0].ump.note_number() == 60);
  REQUIRE(out.events[1].ump.note_number() == 63);
}

TEST_CASE("MidiRouter's group filter exempts the message types that have no group", "[midi]") {
  // A group-filtered route must still carry endpoint-wide traffic. Utility and
  // UMP Stream messages have no group field at all, so they always read as
  // group 0 and a filter on any other group would drop every one of them.
  MidiRouter router;
  MidiRouteConfig cfg;
  cfg.filter_group = 1;
  cfg.filter_channel = kRouteAnyChannel;
  router.set_config(cfg);

  MidiEvent jr_timestamp;
  jr_timestamp.render_frame = 0;
  jr_timestamp.ump.words[0] = (uint32_t{0x0} << 28) | (uint32_t{0x2} << 20) | 0x1234u;
  jr_timestamp.ump.word_count = 1;
  MidiEvent stream_start;
  stream_start.render_frame = 1;
  stream_start.ump.words[0] = (uint32_t{0xF} << 28) | (uint32_t{0b01} << 26);
  stream_start.ump.word_count = 4;
  MidiEvent wrong_group = note_on_event(2, 0, 3, 62);

  std::vector<MidiEvent> input = {jr_timestamp, stream_start, wrong_group};
  MidiRouteOutput out;
  REQUIRE(router.process(input.data(), input.size(), &out) == 2);
  REQUIRE(out.events[0].ump.words[0] == jr_timestamp.ump.words[0]);
  REQUIRE(out.events[1].ump.words[0] == stream_start.ump.words[0]);
}

TEST_CASE("MidiRouter remaps channel", "[midi]") {
  MidiRouter router;
  MidiRouteConfig cfg;
  cfg.filter_channel = kRouteAnyChannel;
  cfg.remap_channel = 7;
  router.set_config(cfg);

  std::vector<MidiEvent> input = {note_on_event(0, 0, 2, 64)};
  MidiRouteOutput out;
  router.process(input.data(), input.size(), &out);
  REQUIRE(out.size == 1);
  REQUIRE(out.events[0].ump.channel() == 7);
  REQUIRE(out.events[0].ump.note_number() == 64);
  REQUIRE(out.events[0].ump.is_note_on());
}

// The router rewrites the UMP and nothing else, so every other documented field
// has to survive it. Building the output field by field dropped whatever was
// added to MidiEvent after that code was written: source_track_id, documented as
// surviving MIDI-FX expansion so a shared instrument can render into the right
// track lane, and the control-thread-resolved SysEx payload view.
TEST_CASE("MidiRouter preserves every event field it does not route", "[midi]") {
  MidiRouter router;
  MidiRouteConfig cfg;
  cfg.filter_channel = kRouteAnyChannel;
  cfg.remap_channel = 7;
  router.set_config(cfg);

  const std::vector<uint8_t> payload = {0xF0u, 0x7Eu, 0x01u, 0xF7u};
  MidiEvent input = note_on_event(0, 0, 2, 64);
  input.render_frame = 4242;
  input.source_track_id = 909;
  input.sysex_payload = payload.data();
  input.sysex_payload_size = payload.size();

  MidiRouteOutput out;
  router.process(&input, 1, &out);
  REQUIRE(out.size == 1);
  // Routed: the channel is remapped as configured.
  REQUIRE(out.events[0].ump.channel() == 7);
  // Preserved: everything else.
  REQUIRE(out.events[0].render_frame == 4242);
  REQUIRE(out.events[0].source_track_id == 909);
  REQUIRE(out.events[0].sysex_payload == payload.data());
  REQUIRE(out.events[0].sysex_payload_size == payload.size());
}

TEST_CASE("MidiRouter thru toggle suppresses all output", "[midi]") {
  MidiRouter router;
  MidiRouteConfig cfg;
  cfg.thru = false;
  router.set_config(cfg);

  std::vector<MidiEvent> input = {note_on_event(0, 0, 0, 60), note_on_event(1, 0, 0, 61)};
  MidiRouteOutput out;
  const size_t written = router.process(input.data(), input.size(), &out);
  REQUIRE(written == 0);
  REQUIRE(out.size == 0);
  REQUIRE(out.overflowed == false);
  REQUIRE(router.overflow_count() == 0);  // suppression is not overflow
}

TEST_CASE("MidiRouter keeps per-note expression on its note's original remapped channel",
          "[midi][routing]") {
  using namespace sonare::midi;
  const std::array<Ump, 6> controls = {
      make_midi1_poly_pressure(3, 0, 60, 80),
      make_midi2_poly_pressure(3, 0, 60, 0x12345678u),
      make_midi2_per_note_controller(3, 0, 60, 3, 0x12345678u),
      make_midi2_assignable_per_note_controller(3, 0, 60, 74, 0x12345678u),
      make_midi2_per_note_pitch_bend(3, 0, 60, 0x91234567u),
      make_midi2_per_note_management(3, 0, 60, true, true),
  };
  for (const bool midi2_notes : {false, true}) {
    for (const Ump& control : controls) {
      CAPTURE(midi2_notes);
      CAPTURE(control.words[0]);
      MidiRouter router;
      MidiRouteConfig config;
      config.remap_channel = 2;
      router.set_config(config);
      MidiRouteOutput output;
      MidiEvent input = note_on_event(0, 3, 0, 60);
      if (midi2_notes) input.ump = make_midi2_note_on(3, 0, 60, 0xC123u);
      REQUIRE(router.process(&input, 1, &output) == 1);
      REQUIRE(output.events[0].ump.channel() == 2);
      config.remap_channel = 7;
      router.set_config(config);
      input.ump = control;
      REQUIRE(router.process(&input, 1, &output) == 1);
      CHECK(output.events[0].ump.channel() == 2);
      CHECK(output.events[0].ump.words[1] == control.words[1]);

      // A different group must not borrow this note's retained mapping.
      input.ump.words[0] = (control.words[0] & ~(0xFu << 24u)) | (4u << 24u);
      REQUIRE(router.process(&input, 1, &output) == 1);
      CHECK(output.events[0].ump.channel() == 7);
      CHECK(output.events[0].ump.group == 4);

      input.ump = midi2_notes ? make_midi2_note_off(3, 0, 60, 0) : make_midi1_note_off(3, 0, 60, 0);
      REQUIRE(router.process(&input, 1, &output) == 1);
      CHECK(output.events[0].ump.channel() == 2);
      // Expression did not consume the mapping; Note Off does.
      input.ump = control;
      REQUIRE(router.process(&input, 1, &output) == 1);
      CHECK(output.events[0].ump.channel() == 7);
    }
  }
}

TEST_CASE("MidiRouter filters the group encoded in the UMP word", "[midi][routing]") {
  MidiRouter router;
  MidiRouteConfig config;
  config.filter_group = 3;
  router.set_config(config);
  MidiEvent input = note_on_event(0, 3, 0, 60);
  input.ump.group = 4;
  MidiRouteOutput output;
  REQUIRE(router.process(&input, 1, &output) == 1);
  CHECK(output.events[0].ump.group == 3);
  input.ump.words[0] = (input.ump.words[0] & ~(0xFu << 24u)) | (4u << 24u);
  input.ump.group = 3;
  CHECK(router.process(&input, 1, &output) == 0);
}

TEST_CASE("MidiRouter overflow telemetry counts dropped events", "[midi]") {
  MidiRouter router;
  router.set_config(MidiRouteConfig{});  // pass everything

  const size_t cap = MidiRouteOutput::kCapacity;
  std::vector<MidiEvent> input;
  for (size_t i = 0; i < cap + 10; ++i) {
    input.push_back(note_on_event(static_cast<int64_t>(i), 0, 0, 60));
  }
  MidiRouteOutput out;
  const size_t written = router.process(input.data(), input.size(), &out);
  REQUIRE(written == cap);
  REQUIRE(out.overflowed == true);
  REQUIRE(router.overflow_count() == 10);
}

TEST_CASE("MidiRouter process performs no allocation", "[midi][rt]") {
  MidiRouter router;
  router.set_config(MidiRouteConfig{});
  std::vector<MidiEvent> input;
  for (int i = 0; i < 64; ++i) {
    input.push_back(note_on_event(i, 0, static_cast<uint8_t>(i % 16), 60));
  }
  MidiRouteOutput out;
  router.process(input.data(), input.size(), &out);  // warm-up

  AllocationGuard guard;
  router.process(input.data(), input.size(), &out);
  REQUIRE(guard.count() == 0);
  REQUIRE(out.size == 64);
}

// ===========================================================================
// cc_map
// ===========================================================================

TEST_CASE("CcBindingKind tokens round-trip and refuse other spellings", "[midi]") {
  using sonare::midi::CcBindingKind;
  const std::array<const char*, 4> expected = {"controlChange7", "controlChange14", "rpn", "nrpn"};
  for (std::size_t i = 0; i < expected.size(); ++i) {
    const CcBindingKind kind = sonare::midi::kCcBindingKinds[i];
    REQUIRE(static_cast<std::size_t>(kind) == i);
    REQUIRE(std::string(sonare::midi::to_string(kind)) == expected[i]);
    CcBindingKind read = CcBindingKind::kNrpn;
    REQUIRE(sonare::midi::cc_binding_kind_from_string(expected[i], &read));
    REQUIRE(read == kind);
  }
  CcBindingKind untouched = CcBindingKind::kRpn;
  for (const char* other : {"", "cc7", "ControlChange7", "0", "RPN"}) {
    REQUIRE_FALSE(sonare::midi::cc_binding_kind_from_string(other, &untouched));
  }
  REQUIRE(untouched == CcBindingKind::kRpn);
}

TEST_CASE("CcMap binds CC to parameter and maps value", "[midi]") {
  CcMap map;
  CcBinding b;
  b.cc_number = 7;  // volume
  b.channel = 0;
  b.param_id = 42;
  b.min_value = 0.0f;
  b.max_value = 2.0f;
  REQUIRE(map.bind(b));

  uint32_t param = 0;
  REQUIRE(map.lookup_param(7, 0, &param));
  REQUIRE(param == 42);

  // CC value 127 -> normalized 1.0 -> unit 2.0.
  const auto cc = make_midi1_control_change(0, 0, 7, 127);
  std::vector<sonare::automation::Breakpoint> points;
  REQUIRE(map.cc_to_breakpoint(cc, 4.0, &points));
  REQUIRE(points.size() == 1);
  REQUIRE(points[0].ppq == 4.0);
  REQUIRE(points[0].value == 2.0f);
}

TEST_CASE("CcMap any-channel binding and exact precedence", "[midi]") {
  CcMap map;
  map.bind(CcBinding{11, kCcAnyChannel, 100, 0.0f, 1.0f});
  map.bind(CcBinding{11, 5, 200, 0.0f, 1.0f});

  uint32_t param = 0;
  REQUIRE(map.lookup_param(11, 5, &param));
  REQUIRE(param == 200);  // exact channel wins
  REQUIRE(map.lookup_param(11, 9, &param));
  REQUIRE(param == 100);  // falls back to any-channel
}

TEST_CASE("CcMap MIDI learn binds next observed CC", "[midi]") {
  CcMap map;
  REQUIRE_FALSE(map.is_learning());
  map.begin_learn(77, 0.0f, 1.0f);
  REQUIRE(map.is_learning());

  // A note-on does not satisfy learn.
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_note_on(0, 0, 60, 100)));
  REQUIRE(map.is_learning());

  CcBinding learned;
  REQUIRE(map.observe_for_learn(make_midi1_control_change(0, 4, 74, 64), &learned));
  REQUIRE_FALSE(map.is_learning());
  REQUIRE(learned.cc_number == 74);
  REQUIRE(learned.channel == 4);
  REQUIRE(learned.param_id == 77);

  uint32_t param = 0;
  REQUIRE(map.lookup_param(74, 4, &param));
  REQUIRE(param == 77);
}

TEST_CASE("CcMap MIDI learn assembles 14-bit CC pairs", "[midi]") {
  CcMap map;
  map.begin_learn(88, -1.0f, 1.0f);

  CcBinding learned;
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 2, 1, 64), &learned));
  REQUIRE(map.is_learning());
  REQUIRE(map.observe_for_learn(make_midi1_control_change(0, 2, 33, 12), &learned));
  REQUIRE_FALSE(map.is_learning());

  REQUIRE(learned.kind == sonare::midi::CcBindingKind::kControlChange14);
  REQUIRE(learned.cc_number == 1);
  REQUIRE(learned.cc_lsb_number == 33);
  REQUIRE(learned.channel == 2);
  REQUIRE(learned.param_id == 88);
  REQUIRE(learned.min_value == -1.0f);
  REQUIRE(learned.max_value == 1.0f);
}

TEST_CASE("CcMap MIDI learn assembles RPN and NRPN selectors", "[midi]") {
  CcMap map;

  SECTION("RPN") {
    map.begin_learn(90);
    CcBinding learned;
    REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 3, 101, 0), &learned));
    REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 3, 100, 1), &learned));
    REQUIRE(map.observe_for_learn(make_midi1_control_change(0, 3, 6, 64), &learned));

    REQUIRE(learned.kind == sonare::midi::CcBindingKind::kRpn);
    REQUIRE(learned.cc_number == 6);
    REQUIRE(learned.channel == 3);
    REQUIRE(learned.selector_msb == 0);
    REQUIRE(learned.selector_lsb == 1);
    REQUIRE(learned.param_id == 90);
  }

  SECTION("NRPN") {
    map.begin_learn(91);
    CcBinding learned;
    REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 4, 99, 12), &learned));
    REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 4, 98, 34), &learned));
    REQUIRE(map.observe_for_learn(make_midi1_control_change(0, 4, 38, 5), &learned));

    REQUIRE(learned.kind == sonare::midi::CcBindingKind::kNrpn);
    REQUIRE(learned.cc_number == 38);
    REQUIRE(learned.channel == 4);
    REQUIRE(learned.selector_msb == 12);
    REQUIRE(learned.selector_lsb == 34);
    REQUIRE(learned.param_id == 91);
  }
}

TEST_CASE("CcMap MIDI learn keeps selector state scoped to channel", "[midi]") {
  CcMap map;
  map.begin_learn(192);
  CcBinding learned;

  // A selector MSB on channel 1 must not combine with a selector LSB on
  // channel 2 and make that channel's first Data Entry appear complete.
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 1, 101, 0), &learned));
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 2, 100, 1), &learned));
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 2, 6, 64), &learned));
  REQUIRE(map.is_learning());

  // Completing the selector on one channel then commits the intended RPN.
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 2, 101, 0), &learned));
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 2, 100, 1), &learned));
  REQUIRE(map.observe_for_learn(make_midi1_control_change(0, 2, 6, 64), &learned));
  REQUIRE(learned.kind == sonare::midi::CcBindingKind::kRpn);
  REQUIRE(learned.channel == 2);
  REQUIRE(learned.selector_msb == 0);
  REQUIRE(learned.selector_lsb == 1);
}

TEST_CASE("CcMap MIDI learn honors the movement gate for standalone CCs", "[midi]") {
  CcMap map;
  const uint8_t min_movement = 8;
  map.begin_learn(70, 0.0f, 1.0f, min_movement);

  CcBinding learned;
  // First value establishes the baseline; a sub-threshold move does not bind.
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 5, 74, 64), &learned));
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 5, 74, 68), &learned));
  REQUIRE(map.is_learning());
  // A move past the threshold binds.
  REQUIRE(map.observe_for_learn(make_midi1_control_change(0, 5, 74, 100), &learned));
  REQUIRE(learned.cc_number == 74);
  REQUIRE(learned.channel == 5);
  REQUIRE(learned.param_id == 70);
}

TEST_CASE("CcMap MIDI learn gates standalone low-numbered CCs", "[midi]") {
  CcMap map;
  map.begin_learn(303, 0.0f, 1.0f, 10);

  CcBinding learned;
  // CC#7 is a normal standalone controller even though it is below CC#32.
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 5, 7, 64), &learned));
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 5, 7, 64), &learned));
  REQUIRE(map.is_learning());
  REQUIRE(map.observe_for_learn(make_midi1_control_change(0, 5, 7, 74), &learned));
  REQUIRE_FALSE(map.is_learning());
  REQUIRE(learned.cc_number == 7);
  REQUIRE(learned.channel == 5);
  REQUIRE(learned.param_id == 303);
}

TEST_CASE("CcMap MIDI learn keeps low-CC jitter and unrelated traffic pending", "[midi]") {
  CcMap map;
  map.begin_learn(304, 0.0f, 1.0f, 10);

  CcBinding learned;
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 5, 7, 64), &learned));
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 5, 7, 65), &learned));
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 5, 7, 63), &learned));
  REQUIRE(map.is_learning());

  // A different controller must not commit the pending low-numbered CC.
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 5, 8, 127), &learned));
  REQUIRE(map.is_learning());

  REQUIRE(map.observe_for_learn(make_midi1_control_change(0, 5, 7, 74), &learned));
  REQUIRE_FALSE(map.is_learning());
  REQUIRE(learned.cc_number == 7);
  REQUIRE(learned.channel == 5);
  REQUIRE(learned.param_id == 304);
}

TEST_CASE("CcMap MIDI learn keeps movement baselines per controller", "[midi]") {
  CcMap map;
  map.begin_learn(306, 0.0f, 1.0f, 10);

  CcBinding learned;
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 5, 74, 10), &learned));
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 5, 71, 50), &learned));
  REQUIRE(map.observe_for_learn(make_midi1_control_change(0, 5, 74, 25), &learned));
  REQUIRE_FALSE(map.is_learning());
  REQUIRE(learned.cc_number == 74);
  REQUIRE(learned.channel == 5);
  REQUIRE(learned.param_id == 306);
}

TEST_CASE("CcMap MIDI learn preserves the default low-CC fallback", "[midi]") {
  CcMap map;
  map.begin_learn(307);

  CcBinding learned;
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 5, 7, 64), &learned));
  REQUIRE(map.observe_for_learn(make_midi1_control_change(0, 5, 7, 64), &learned));
  REQUIRE_FALSE(map.is_learning());
  REQUIRE(learned.cc_number == 7);
  REQUIRE(learned.channel == 5);
  REQUIRE(learned.param_id == 307);
}

TEST_CASE("CcMap MIDI learn can promote a moving controller behind low-CC traffic", "[midi]") {
  CcMap map;
  map.begin_learn(305, 0.0f, 1.0f, 10);

  CcBinding learned;
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 5, 7, 64), &learned));
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 5, 74, 10), &learned));
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 5, 74, 15), &learned));
  REQUIRE(map.observe_for_learn(make_midi1_control_change(0, 5, 74, 25), &learned));
  REQUIRE_FALSE(map.is_learning());
  REQUIRE(learned.cc_number == 74);
  REQUIRE(learned.channel == 5);
  REQUIRE(learned.param_id == 305);
}

TEST_CASE("CcMap MIDI learn assembles multi-message controllers past the movement gate", "[midi]") {
  const uint8_t min_movement = 16;

  SECTION("14-bit CC pair") {
    CcMap map;
    map.begin_learn(88, -1.0f, 1.0f, min_movement);
    CcBinding learned;
    // The MSB/LSB arrive on distinct CC numbers; the movement gate must not
    // re-baseline and swallow them.
    REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 2, 1, 64), &learned));
    REQUIRE(map.observe_for_learn(make_midi1_control_change(0, 2, 33, 12), &learned));
    REQUIRE(learned.kind == sonare::midi::CcBindingKind::kControlChange14);
    REQUIRE(learned.cc_number == 1);
    REQUIRE(learned.cc_lsb_number == 33);
    REQUIRE(learned.param_id == 88);
  }

  SECTION("RPN") {
    CcMap map;
    map.begin_learn(90, 0.0f, 1.0f, min_movement);
    CcBinding learned;
    REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 3, 101, 0), &learned));
    REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 3, 100, 1), &learned));
    REQUIRE(map.observe_for_learn(make_midi1_control_change(0, 3, 6, 64), &learned));
    REQUIRE(learned.kind == sonare::midi::CcBindingKind::kRpn);
    REQUIRE(learned.selector_msb == 0);
    REQUIRE(learned.selector_lsb == 1);
    REQUIRE(learned.param_id == 90);
  }

  SECTION("NRPN") {
    CcMap map;
    map.begin_learn(91, 0.0f, 1.0f, min_movement);
    CcBinding learned;
    REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 4, 99, 12), &learned));
    REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 4, 98, 34), &learned));
    REQUIRE(map.observe_for_learn(make_midi1_control_change(0, 4, 38, 5), &learned));
    REQUIRE(learned.kind == sonare::midi::CcBindingKind::kNrpn);
    REQUIRE(learned.selector_msb == 12);
    REQUIRE(learned.selector_lsb == 34);
    REQUIRE(learned.param_id == 91);
  }
}

TEST_CASE("CcMap observe_live_cc decodes 14-bit CC at full resolution", "[midi]") {
  CcMap map;
  CcBinding b;
  b.cc_number = 1;  // MSB controller (mod wheel)
  b.channel = 2;
  b.param_id = 88;
  b.min_value = 0.0f;
  b.max_value = 1.0f;
  b.kind = sonare::midi::CcBindingKind::kControlChange14;
  b.cc_lsb_number = 33;  // LSB controller (1 + 32)
  REQUIRE(map.bind(b));

  uint32_t param = 0;
  float unit = 0.0f;
  // MSB alone resolves at MSB resolution (LSB assumed 0).
  REQUIRE(map.observe_live_cc(make_midi1_control_change(0, 2, 1, 64), &param, &unit));
  REQUIRE(param == 88);
  REQUIRE(std::abs(unit - (64.0f * 128.0f) / 16383.0f) < 1e-4f);

  // The following LSB completes the 14-bit value — it is NOT dropped.
  REQUIRE(map.observe_live_cc(make_midi1_control_change(0, 2, 33, 12), &param, &unit));
  REQUIRE(param == 88);
  const float expected = static_cast<float>((64 << 7) | 12) / 16383.0f;
  REQUIRE(std::abs(unit - expected) < 1e-5f);
  // Distinct from the MSB-only value, proving the LSB participates.
  REQUIRE(unit > (64.0f * 128.0f) / 16383.0f);

  // An LSB with no preceding MSB on a fresh channel state is ignored.
  map.reset_live_decode();
  REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(0, 2, 33, 5), &param, &unit));
}

TEST_CASE("CcMap live decode keeps interleaved 14-bit CC pairs independent", "[midi]") {
  CcMap map;

  CcBinding first;
  first.cc_number = 1;
  first.cc_lsb_number = 33;
  first.channel = 2;
  first.param_id = 301;
  first.kind = sonare::midi::CcBindingKind::kControlChange14;
  REQUIRE(map.bind(first));

  CcBinding second = first;
  second.cc_number = 7;
  second.cc_lsb_number = 39;
  second.param_id = 302;
  REQUIRE(map.bind(second));

  uint32_t param = 0;
  float unit = 0.0f;
  REQUIRE(map.observe_live_cc(make_midi1_control_change(0, 2, 1, 64), &param, &unit));
  REQUIRE(param == first.param_id);
  REQUIRE(map.observe_live_cc(make_midi1_control_change(0, 2, 7, 80), &param, &unit));
  REQUIRE(param == second.param_id);

  // The second MSB must not overwrite the first controller's pending LSB.
  REQUIRE(map.observe_live_cc(make_midi1_control_change(0, 2, 33, 1), &param, &unit));
  REQUIRE(param == first.param_id);
  REQUIRE(std::abs(unit - static_cast<float>((64 << 7) | 1) / 16383.0f) < 1.0e-5f);

  REQUIRE(map.observe_live_cc(make_midi1_control_change(0, 2, 39, 2), &param, &unit));
  REQUIRE(param == second.param_id);
  REQUIRE(std::abs(unit - static_cast<float>((80 << 7) | 2) / 16383.0f) < 1.0e-5f);
}

TEST_CASE("CcMap observe_live_cc routes RPN/NRPN Data Entry to the selected binding", "[midi]") {
  CcMap map;
  uint32_t param = 0;
  float unit = 0.0f;

  SECTION("RPN") {
    CcBinding b;
    b.cc_number = 6;  // Data Entry MSB
    b.channel = 3;
    b.param_id = 90;
    b.min_value = 0.0f;
    b.max_value = 1.0f;
    b.kind = sonare::midi::CcBindingKind::kRpn;
    b.selector_msb = 0;
    b.selector_lsb = 1;  // RPN 0,1 (pitch-bend range)
    REQUIRE(map.bind(b));

    // Select RPN 0,1; selector messages do not emit.
    REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(0, 3, 101, 0), &param, &unit));
    REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(0, 3, 100, 1), &param, &unit));
    // Data Entry MSB then LSB resolve to the RPN binding at 14-bit.
    REQUIRE(map.observe_live_cc(make_midi1_control_change(0, 3, 6, 64), &param, &unit));
    REQUIRE(param == 90);
    REQUIRE(map.observe_live_cc(make_midi1_control_change(0, 3, 38, 10), &param, &unit));
    const float expected = static_cast<float>((64 << 7) | 10) / 16383.0f;
    REQUIRE(std::abs(unit - expected) < 1e-5f);
  }

  SECTION("NRPN selection wins over a stale RPN selector") {
    CcBinding b;
    b.cc_number = 6;
    b.channel = 4;
    b.param_id = 91;
    b.min_value = 0.0f;
    b.max_value = 1.0f;
    b.kind = sonare::midi::CcBindingKind::kNrpn;
    b.selector_msb = 12;
    b.selector_lsb = 34;
    REQUIRE(map.bind(b));

    REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(0, 4, 99, 12), &param, &unit));
    REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(0, 4, 98, 34), &param, &unit));
    REQUIRE(map.observe_live_cc(make_midi1_control_change(0, 4, 6, 100), &param, &unit));
    REQUIRE(param == 91);
  }
}

TEST_CASE("CcMap live decode keeps RPN and 14-bit state scoped to UMP group", "[midi]") {
  SECTION("RPN selectors on one channel do not cross groups") {
    CcMap map;
    CcBinding binding;
    binding.cc_number = 6;
    binding.channel = 2;
    binding.param_id = 220;
    binding.kind = sonare::midi::CcBindingKind::kRpn;
    binding.selector_msb = 0;
    binding.selector_lsb = 1;
    REQUIRE(map.bind(binding));

    uint32_t param = 0;
    float unit = 0.0f;
    REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(0, 2, 101, 0), &param, &unit));
    REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(1, 2, 100, 1), &param, &unit));
    REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(0, 2, 6, 64), &param, &unit));

    // Each group becomes valid only after receiving both selector bytes itself.
    REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(0, 2, 100, 1), &param, &unit));
    REQUIRE(map.observe_live_cc(make_midi1_control_change(0, 2, 6, 64), &param, &unit));
    REQUIRE(param == 220);

    map.reset_live_decode();
    REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(1, 2, 101, 0), &param, &unit));
    REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(1, 2, 100, 1), &param, &unit));
    REQUIRE(map.observe_live_cc(make_midi1_control_change(1, 2, 6, 64), &param, &unit));
    REQUIRE(param == 220);
  }

  SECTION("14-bit CC pairs on one channel do not cross groups") {
    CcMap map;
    CcBinding binding;
    binding.cc_number = 1;
    binding.cc_lsb_number = 33;
    binding.channel = 2;
    binding.param_id = 221;
    binding.kind = sonare::midi::CcBindingKind::kControlChange14;
    REQUIRE(map.bind(binding));

    uint32_t param = 0;
    float unit = 0.0f;
    REQUIRE(map.observe_live_cc(make_midi1_control_change(0, 2, 1, 64), &param, &unit));
    REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(1, 2, 33, 12), &param, &unit));
    REQUIRE(map.observe_live_cc(make_midi1_control_change(0, 2, 33, 12), &param, &unit));
    REQUIRE(param == 221);
    const float expected = static_cast<float>((64 << 7) | 12) / 16383.0f;
    REQUIRE(std::abs(unit - expected) < 1e-5f);
  }
}

TEST_CASE("CcMap keeps an unselected RPN Data Entry away from plain CC fallback", "[midi]") {
  CcMap map;
  CcBinding rpn;
  rpn.cc_number = 6;  // RPN Data Entry MSB
  rpn.channel = 3;
  rpn.param_id = 190;
  rpn.kind = sonare::midi::CcBindingKind::kRpn;
  rpn.selector_msb = 0;
  rpn.selector_lsb = 1;  // RPN 0,1
  REQUIRE(map.bind(rpn));

  // Selector-addressed bindings do not make CC#6 a standalone controller.
  uint32_t param = 0;
  float unit = 0.0f;
  REQUIRE_FALSE(map.lookup_param(6, 3, &param));
  REQUIRE_FALSE(map.value_to_unit(6, 3, 0.5f, &unit));
  REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(0, 3, 6, 64), &param, &unit));

  // A different RPN selector must remain unbound as well.
  REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(0, 3, 101, 0), &param, &unit));
  REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(0, 3, 100, 2), &param, &unit));
  REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(0, 3, 6, 64), &param, &unit));

  // The matching selector routes Data Entry at 14-bit resolution.
  map.reset_live_decode();
  REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(0, 3, 101, 0), &param, &unit));
  REQUIRE_FALSE(map.observe_live_cc(make_midi1_control_change(0, 3, 100, 1), &param, &unit));
  REQUIRE(map.observe_live_cc(make_midi1_control_change(0, 3, 6, 64), &param, &unit));
  REQUIRE(param == 190);

  // A real plain CC#6 binding keeps its historical direct behavior.
  CcMap plain;
  plain.bind(CcBinding{6, 3, 191, 0.0f, 1.0f});
  REQUIRE(plain.lookup_param(6, 3, &param));
  REQUIRE(param == 191);
  REQUIRE(plain.value_to_unit(6, 3, 0.5f, &unit));
  REQUIRE(plain.observe_live_cc(make_midi1_control_change(0, 3, 6, 64), &param, &unit));
  REQUIRE(param == 191);
}

TEST_CASE("CcMap binding snapshot copy preserves live decode state", "[midi][rt]") {
  CcMap current;
  CcBinding binding;
  binding.cc_number = 6;
  binding.channel = 3;
  binding.param_id = 90;
  binding.kind = sonare::midi::CcBindingKind::kRpn;
  binding.selector_msb = 0;
  binding.selector_lsb = 1;
  REQUIRE(current.bind(binding));

  uint32_t param = 0;
  float unit = 0.0f;
  REQUIRE_FALSE(current.observe_live_cc(make_midi1_control_change(0, 3, 101, 0), &param, &unit));
  REQUIRE_FALSE(current.observe_live_cc(make_midi1_control_change(0, 3, 100, 1), &param, &unit));
  REQUIRE(current.observe_live_cc(make_midi1_control_change(0, 3, 6, 64), &param, &unit));

  CcMap revised;
  revised.copy_bindings_from(current);
  // The LSB arrives after a control-thread binding update. It must complete the
  // in-flight RPN value instead of losing the selected RPN/Data Entry MSB.
  REQUIRE(revised.observe_live_cc(make_midi1_control_change(0, 3, 38, 10), &param, &unit));
  REQUIRE(param == 90);
  REQUIRE(std::abs(unit - static_cast<float>((64 << 7) | 10) / 16383.0f) < 1e-5f);
}

TEST_CASE("CcMap observe_live_cc keeps plain 7-bit and MIDI 2.0 CC working", "[midi]") {
  CcMap map;
  map.bind(CcBinding{74, 4, 200, 0.0f, 1.0f});
  uint32_t param = 0;
  float unit = 0.0f;
  // Plain 7-bit MIDI 1.0 control-change.
  REQUIRE(map.observe_live_cc(make_midi1_control_change(0, 4, 74, 127), &param, &unit));
  REQUIRE(param == 200);
  REQUIRE(std::abs(unit - 1.0f) < 1e-4f);
  // MIDI 2.0 control-change carries full 32-bit resolution directly.
  REQUIRE(map.observe_live_cc(make_midi2_control_change(0, 4, 74, 0xFFFFFFFFu), &param, &unit));
  REQUIRE(param == 200);
  REQUIRE(std::abs(unit - 1.0f) < 1e-4f);
}

TEST_CASE("CcMap live decode preserves plain bindings on reserved CC numbers", "[midi]") {
  CcMap map;
  map.bind(CcBinding{6, 4, 201, 0.0f, 1.0f});
  map.bind(CcBinding{38, 4, 202, 0.0f, 1.0f});
  map.bind(CcBinding{98, 4, 203, 0.0f, 1.0f});
  map.bind(CcBinding{99, 4, 204, 0.0f, 1.0f});
  map.bind(CcBinding{100, 4, 205, 0.0f, 1.0f});
  map.bind(CcBinding{101, 4, 206, 0.0f, 1.0f});
  uint32_t param = 0;
  float unit = 0.0f;
  for (const auto& [cc, expected] : {std::pair<uint8_t, uint32_t>{6, 201},
                                     {38, 202},
                                     {98, 203},
                                     {99, 204},
                                     {100, 205},
                                     {101, 206}}) {
    REQUIRE(map.observe_live_cc(make_midi1_control_change(0, 4, cc, 64), &param, &unit));
    REQUIRE(param == expected);
  }
}

TEST_CASE("CcMap param_to_cc round-trips value", "[midi]") {
  CcMap map;
  map.bind(CcBinding{10, 2, 55, 0.0f, 1.0f});

  sonare::midi::Ump out;
  REQUIRE(map.param_to_cc(55, 1.0f, 0, &out));
  uint8_t cc = 0;
  REQUIRE(sonare::midi::cc_number_of(out, &cc));
  REQUIRE(cc == 10);
  REQUIRE(out.channel() == 2);
  float norm = 0.0f;
  REQUIRE(sonare::midi::cc_normalized_value(out, &norm));
  REQUIRE(norm == 1.0f);  // 127/127
}

// cc_learn is documented to assemble RPN / NRPN selectors and does; param_to_cc
// used to refuse exactly those bindings, and with the same return value it uses
// for "nothing is bound to this parameter", so a host could not tell a binding
// it had just learned from one that never existed.
TEST_CASE("CcMap param_to_cc round-trips every binding kind", "[midi]") {
  CcMap map;
  CcBinding rpn;
  rpn.kind = sonare::midi::CcBindingKind::kRpn;
  rpn.cc_number = 6;
  rpn.channel = 0;
  rpn.param_id = 90;
  rpn.selector_msb = 0;
  rpn.selector_lsb = 1;
  REQUIRE(map.bind(rpn));

  CcBinding nrpn = rpn;
  nrpn.kind = sonare::midi::CcBindingKind::kNrpn;
  nrpn.channel = 1;
  nrpn.param_id = 91;
  nrpn.selector_msb = 12;
  nrpn.selector_lsb = 34;
  REQUIRE(map.bind(nrpn));

  sonare::midi::Ump out;
  float norm = 0.0f;

  REQUIRE(map.param_to_cc(90, 0.25f, 0, &out));
  REQUIRE(out.status_nibble() ==
          static_cast<uint8_t>(sonare::midi::UmpStatus::kRegisteredController));
  REQUIRE(out.channel() == 0);
  // RPN 0/1 is a structured registered controller, so its data is zero-extended.
  REQUIRE(out.words[1] == static_cast<uint32_t>(4096u) << 18u);
  REQUIRE(sonare::midi::cc_normalized_value(out, &norm));
  REQUIRE(norm == 4096.0f / 16383.0f);

  REQUIRE(map.param_to_cc(91, 0.75f, 0, &out));
  REQUIRE(out.status_nibble() ==
          static_cast<uint8_t>(sonare::midi::UmpStatus::kAssignableController));
  REQUIRE(out.channel() == 1);
  REQUIRE(sonare::midi::cc_normalized_value(out, &norm));
  REQUIRE(std::fabs(norm - 0.75f) < 1.0e-4f);

  // The one remaining false is "no binding targets this parameter", so the two
  // outcomes a caller has to tell apart no longer share a return value.
  REQUIRE_FALSE(map.param_to_cc(999, 0.5f, 0, &out));
}

// param_to_cc emits a selector-addressed binding as a one-word Registered /
// Assignable Controller, and cc_to_breakpoint used to resolve a message by its
// controller number alone. That closed the round trip for 7-bit and 14-bit
// bindings only: an RPN / NRPN message carries no controller number, so it fell
// out before any lookup ran, and the two NRPN bindings below were in any case
// indistinguishable by cc_number -- Data Entry is the cc_number both carry.
TEST_CASE("CcMap cc_to_breakpoint addresses selector bindings by selector", "[midi]") {
  CcMap map;
  CcBinding low;
  low.kind = sonare::midi::CcBindingKind::kNrpn;
  low.cc_number = 6;
  low.channel = 3;
  low.param_id = 700;
  low.selector_msb = 1;
  low.selector_lsb = 2;
  low.min_value = 0.0f;
  low.max_value = 1.0f;
  REQUIRE(map.bind(low));

  CcBinding high = low;
  high.param_id = 701;
  high.selector_msb = 1;
  high.selector_lsb = 3;
  high.min_value = 0.0f;
  high.max_value = 10.0f;
  REQUIRE(map.bind(high));
  // Different selectors, so both coexist on the one channel.
  REQUIRE(map.binding_count() == 2);

  std::vector<sonare::automation::Breakpoint> points;
  sonare::midi::Ump out;
  REQUIRE(map.param_to_cc(701, 5.0f, 0, &out));
  REQUIRE(map.cc_to_breakpoint(out, 8.0, &points));
  REQUIRE(points.size() == 1);
  REQUIRE(points[0].ppq == 8.0);
  // 5.0 over [0,10] is the second binding's range, not the first's [0,1].
  REQUIRE(std::fabs(points[0].value - 5.0f) < 1.0e-3f);

  REQUIRE(map.param_to_cc(700, 0.25f, 0, &out));
  REQUIRE(map.cc_to_breakpoint(out, 9.0, &points));
  REQUIRE(points.size() == 2);
  REQUIRE(std::fabs(points[1].value - 0.25f) < 1.0e-3f);

  // An RPN with the same selector is a different address, so it stays unbound.
  const auto rpn = sonare::midi::make_midi2_registered_controller(0, 3, 1, 3, 0xFFFFFFFFu);
  REQUIRE_FALSE(map.cc_to_breakpoint(rpn, 10.0, &points));
  REQUIRE(points.size() == 2);

  // And a plain Data Entry control-change names no selector binding: matching it
  // on cc_number would have handed CC#6 whichever NRPN sat first in the table.
  const auto data_entry = make_midi1_control_change(0, 3, 6, 127);
  REQUIRE_FALSE(map.cc_to_breakpoint(data_entry, 11.0, &points));
  REQUIRE(points.size() == 2);
}

// The live decode path resolves the same addresses: a one-word RPN / NRPN is
// full-resolution and needs none of the MIDI 1.0 selector accumulator, but it
// used to be rejected before reaching any lookup for lack of a cc_number.
TEST_CASE("CcMap observe_live_cc resolves one-word RPN and NRPN", "[midi]") {
  CcMap map;
  CcBinding nrpn;
  nrpn.kind = sonare::midi::CcBindingKind::kNrpn;
  nrpn.cc_number = 6;
  nrpn.channel = 2;
  nrpn.param_id = 810;
  nrpn.selector_msb = 5;
  nrpn.selector_lsb = 6;
  nrpn.min_value = -1.0f;
  nrpn.max_value = 1.0f;
  REQUIRE(map.bind(nrpn));

  uint32_t param = 0;
  float unit = 0.0f;
  const auto full = sonare::midi::make_midi2_assignable_controller(0, 2, 5, 6, 0xFFFFFFFFu);
  REQUIRE(map.observe_live_cc(full, &param, &unit));
  REQUIRE(param == 810);
  REQUIRE(std::fabs(unit - 1.0f) < 1.0e-5f);

  // A Registered Controller on the same (bank, index) is a different kind and so
  // a different address.
  const auto wrong_space = sonare::midi::make_midi2_registered_controller(0, 2, 5, 6, 0xFFFFFFFFu);
  REQUIRE_FALSE(map.observe_live_cc(wrong_space, &param, &unit));

  // As is the same selector on another channel.
  const auto wrong_channel = sonare::midi::make_midi2_assignable_controller(0, 4, 5, 6, 0u);
  REQUIRE_FALSE(map.observe_live_cc(wrong_channel, &param, &unit));
}

// A 14-bit controller up-scales by min-center-max (M2-115-U 3), so minimum,
// center and maximum are exact and truncating to 14 bits returns the value. The
// linear read of the 32-bit field is off by at most half a 14-bit step (3.05e-5)
// in the upper half of the range.
TEST_CASE("CcMap param_to_cc up-scales 14-bit CC losslessly across the range", "[midi]") {
  CcMap map;
  CcBinding wide;
  wide.kind = sonare::midi::CcBindingKind::kControlChange14;
  wide.cc_number = 7;
  wide.cc_lsb_number = 39;
  wide.channel = 0;
  wide.param_id = 77;
  wide.min_value = 0.0f;
  wide.max_value = 1.0f;
  REQUIRE(map.bind(wide));

  float worst = 0.0f;
  for (int step = 0; step <= 16383; ++step) {
    const float unit = static_cast<float>(step) / 16383.0f;
    sonare::midi::Ump out;
    REQUIRE(map.param_to_cc(77, unit, 0, &out));
    float norm = 0.0f;
    REQUIRE(sonare::midi::cc_normalized_value(out, &norm));
    worst = std::max(worst, std::fabs(norm - unit));
    // Not just the extremes: every one of the 16384 representable values.
    REQUIRE(sonare::midi::scale_cc_32_to_14(out.words[1]) == static_cast<uint16_t>(step));
  }
  REQUIRE(worst <= 0.5f / 16384.0f + 1.0e-7f);
}

// Registered controllers 0-31 carry structured data, which M2-115-U 4.1 widens
// by Zero-Extension rather than min-center-max, and which is read back by
// truncation so a min-center-max sender reads back the same 14-bit value. A
// learned RPN therefore round-trips exactly through param_to_cc in both
// families; RPN 32 and above and every NRPN stay min-center-max.
TEST_CASE("CcMap round-trips a learned RPN exactly in both up-scaling families", "[midi]") {
  CcMap map;
  map.begin_learn(95, 0.0f, 1.0f);
  CcBinding learned;
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 1, 101, 0), &learned));
  REQUIRE_FALSE(map.observe_for_learn(make_midi1_control_change(0, 1, 100, 2), &learned));
  REQUIRE(map.observe_for_learn(make_midi1_control_change(0, 1, 6, 64), &learned));
  REQUIRE(learned.kind == sonare::midi::CcBindingKind::kRpn);

  CcBinding high = learned;
  high.param_id = 96;
  high.selector_lsb = 32;
  REQUIRE(map.bind(high));

  for (uint32_t step = 0; step <= 16383u; ++step) {
    const float unit = static_cast<float>(step) / 16383.0f;
    const auto v14 = static_cast<uint16_t>(step);
    sonare::midi::Ump out;
    float norm = -1.0f;

    REQUIRE(map.param_to_cc(95, unit, 0, &out));
    REQUIRE(out.words[1] == sonare::midi::scale_rpn_14_to_32_zero_extend(v14));
    REQUIRE(sonare::midi::cc_normalized_value(out, &norm));
    REQUIRE(norm == unit);

    // The same controller as a min-center-max sender writes it reads back exactly.
    const auto mcm = sonare::midi::make_midi2_registered_controller(
        0, 1, 0, 2, sonare::midi::scale_cc_14_to_32(v14));
    REQUIRE(sonare::midi::cc_normalized_value(mcm, &norm));
    REQUIRE(norm == unit);

    REQUIRE(map.param_to_cc(96, unit, 0, &out));
    REQUIRE(out.words[1] == sonare::midi::scale_cc_14_to_32(v14));
  }
}

// The kind is not part of a binding's address, so binding a controller a second
// time at a different resolution has to replace it rather than leave two entries
// for the same incoming message -- the scalar lookup returns whichever came
// first, which silently drove the parameter the user thought they had replaced.
TEST_CASE("CcMap binding identity is the address, not the kind", "[midi]") {
  CcMap map;
  map.bind(CcBinding{7, 0, 100, 0.0f, 1.0f});
  REQUIRE(map.binding_count() == 1);

  CcBinding wide;
  wide.kind = sonare::midi::CcBindingKind::kControlChange14;
  wide.cc_number = 7;
  wide.cc_lsb_number = 39;
  wide.channel = 0;
  wide.param_id = 200;
  REQUIRE(map.bind(wide));
  REQUIRE(map.binding_count() == 1);
  uint32_t param = 0;
  REQUIRE(map.lookup_param(7, 0, &param));
  REQUIRE(param == 200);

  // unbind reaches the 14-bit binding it could not name before.
  REQUIRE(map.unbind(7, 0));
  REQUIRE(map.binding_count() == 0);

  // Selector-addressed bindings are the exception: every one names Data Entry as
  // its cc_number, so they are distinguished by their selector and coexist.
  CcBinding a;
  a.kind = sonare::midi::CcBindingKind::kNrpn;
  a.cc_number = 6;
  a.channel = 3;
  a.param_id = 301;
  a.selector_msb = 1;
  a.selector_lsb = 2;
  CcBinding b = a;
  b.param_id = 302;
  b.selector_lsb = 3;
  REQUIRE(map.bind(a));
  REQUIRE(map.bind(b));
  REQUIRE(map.binding_count() == 2);

  // A plain CC#6 binding on the same channel is a different address again.
  map.bind(CcBinding{6, 3, 303, 0.0f, 1.0f});
  REQUIRE(map.binding_count() == 3);
  REQUIRE(map.unbind(6, 3));  // removes the plain one, not either NRPN
  REQUIRE(map.binding_count() == 2);

  // The CcBinding overload is how a selector-addressed binding is removed.
  REQUIRE(map.unbind(a));
  REQUIRE(map.binding_count() == 1);
  REQUIRE(map.binding_at(0).param_id == 302);
  REQUIRE_FALSE(map.unbind(a));
}

TEST_CASE("CcMap lookup_param performs no allocation", "[midi][rt]") {
  CcMap map;
  for (uint8_t i = 0; i < 32; ++i) {
    map.bind(CcBinding{i, 0, static_cast<uint32_t>(i + 1), 0.0f, 1.0f});
  }
  uint32_t param = 0;
  map.lookup_param(20, 0, &param);  // warm-up

  AllocationGuard guard;
  float unit = 0.0f;
  const bool found = map.lookup_param(20, 0, &param) && map.value_to_unit(20, 0, 0.5f, &unit);
  REQUIRE(guard.count() == 0);
  REQUIRE(found);
}

// ===========================================================================
// clock_sync
// ===========================================================================

TEST_CASE("ClockGenerator emits 24 PPQN clock and parser counts ticks", "[midi]") {
  TempoMap map;
  configure_tempo_map(&map, 120.0);
  ClockGenerator gen;
  gen.prepare(&map);

  // At 120 BPM a quarter note = 0.5 s = 24000 frames at 48 kHz, so 24 ticks span
  // 24000 frames -> 1000 frames/tick. One full quarter note block (24000 frames)
  // should contain exactly 24 ticks.
  ClockByteOutput out;
  const size_t ticks = gen.generate_clock_block(0, 24000, &out);
  REQUIRE(ticks == 24);
  REQUIRE(out.size == 24);
  for (size_t i = 0; i < out.size; ++i) {
    REQUIRE(out.bytes[i] == sonare::midi::kStatusClock);
  }

  ClockParser parser;
  parser.reset();
  for (size_t i = 0; i < out.size; ++i) {
    parser.parse_byte(out.bytes[i]);
  }
  REQUIRE(parser.clock_ticks() == 24);
  // 24 ticks == one quarter note of elapsed musical time.
  REQUIRE(parser.position_ppq() == 1.0);
}

TEST_CASE("ClockGenerator stops scanning when its fixed block budget overflows", "[midi][rt]") {
  TempoMap map;
  configure_tempo_map(&map, 1.0e9);
  ClockGenerator gen;
  gen.prepare(&map);

  ClockByteOutput out;
  const size_t ticks = gen.generate_clock_block(0, 512, &out);
  REQUIRE(ticks == ClockByteOutput::kCapacity);
  REQUIRE(out.size == ClockByteOutput::kCapacity);
  REQUIRE(out.overflowed);
  REQUIRE(gen.overflow_count() == 1);
}

TEST_CASE("ClockGenerator finds the first tick in bounded work at any tempo", "[midi][rt]") {
  // At 1e17 BPM the tick estimate from a non-zero frame lands hundreds of
  // billions of ticks past the first one rounding to that frame.
  TempoMap extreme;
  configure_tempo_map(&extreme, 1.0e17);
  ClockGenerator fast;
  fast.prepare(&extreme);
  ClockByteOutput out;
  const size_t emitted = fast.generate_clock_block(1, 1, &out);
  REQUIRE(emitted == ClockByteOutput::kCapacity);
  REQUIRE(out.overflowed);

  // An ordinary tempo keeps its tick positions from any block start.
  TempoMap map;
  configure_tempo_map(&map, 120.0);
  ClockGenerator gen;
  gen.prepare(&map);
  for (const int64_t start : {int64_t{1}, int64_t{999}, int64_t{1000}, int64_t{123456}}) {
    REQUIRE(gen.first_tick_at_or_after(start) == (start + 999) / 1000);
  }
}

TEST_CASE("SPP generate and parse round-trip", "[midi]") {
  // 4 quarter notes == 16 sixteenth notes == SPP beat value 16.
  const uint16_t beats = sonare::midi::ppq_to_spp_beats(4.0);
  REQUIRE(beats == 16);
  REQUIRE(sonare::midi::spp_beats_to_ppq(beats) == 4.0);

  uint8_t bytes[3] = {0, 0, 0};
  REQUIRE(sonare::midi::encode_spp(beats, bytes, sizeof(bytes)) == 3);
  REQUIRE(bytes[0] == sonare::midi::kStatusSongPosition);

  ClockParser parser;
  parser.reset();
  for (uint8_t b : bytes) {
    parser.parse_byte(b);
  }
  REQUIRE(parser.has_spp());
  REQUIRE(parser.spp_beats() == 16);
  REQUIRE(parser.position_ppq() == 4.0);
}

// System Real-Time is transparent to a half-assembled System Common message.
// Every OTHER status byte ends it -- and the default branch used to return
// without touching pending_, so the data bytes of whatever arrived next were
// eaten by the SPP state machine and published as a song position nobody sent.
TEST_CASE("an unhandled status byte ends a pending System Common assembly", "[midi]") {
  SECTION("a Channel Voice status abandons a half-received SPP") {
    ClockParser parser;
    parser.reset();
    parser.parse_byte(sonare::midi::kStatusSongPosition);
    // Note On interrupts: its own two data bytes must not become an SPP.
    parser.parse_byte(0x90u);
    parser.parse_byte(60u);
    parser.parse_byte(100u);
    REQUIRE_FALSE(parser.has_spp());
  }

  SECTION("a following SPP is still parsed correctly") {
    ClockParser parser;
    parser.reset();
    parser.parse_byte(sonare::midi::kStatusSongPosition);
    parser.parse_byte(0x90u);
    parser.parse_byte(60u);
    parser.parse_byte(100u);
    // The abandoned assembly must not corrupt the next real one.
    parser.parse_byte(sonare::midi::kStatusSongPosition);
    parser.parse_byte(16u);
    parser.parse_byte(0u);
    REQUIRE(parser.has_spp());
    REQUIRE(parser.spp_beats() == 16);
  }

  SECTION("Active Sensing and System Reset stay transparent") {
    // 0xFE / 0xFF are System Real-Time: they may appear anywhere, including
    // mid-message, so they must NOT abandon the assembly.
    ClockParser parser;
    parser.reset();
    parser.parse_byte(sonare::midi::kStatusSongPosition);
    parser.parse_byte(0xFEu);
    parser.parse_byte(16u);
    parser.parse_byte(0xFFu);
    parser.parse_byte(0u);
    REQUIRE(parser.has_spp());
    REQUIRE(parser.spp_beats() == 16);
  }

  SECTION("an unhandled System Common abandons the assembly") {
    ClockParser parser;
    parser.reset();
    parser.parse_byte(sonare::midi::kStatusMtcQuarterFrame);
    parser.parse_byte(0xF6u);  // Tune Request: System Common, not real-time.
    parser.parse_byte(0x01u);
    REQUIRE_FALSE(parser.has_mtc());
  }
}

TEST_CASE("a clock tick interleaved in a System Common message is transparent", "[midi]") {
  // System Real-Time may arrive between the status and data bytes of a System
  // Common message, so a tick must be counted without disturbing the SPP being
  // assembled around it.
  ClockParser parser;
  parser.reset();

  uint8_t spp[3] = {0, 0, 0};
  REQUIRE(sonare::midi::encode_spp(16, spp, sizeof(spp)) == 3);

  parser.parse_byte(spp[0]);
  REQUIRE(parser.parse_byte(sonare::midi::kStatusClock));
  parser.parse_byte(spp[1]);
  REQUIRE(parser.parse_byte(sonare::midi::kStatusClock));
  parser.parse_byte(spp[2]);

  REQUIRE(parser.has_spp());
  REQUIRE(parser.spp_beats() == 16);
  // The completed SPP re-anchors the tick count, so the two ticks that arrived
  // before it are not carried past the anchor.
  REQUIRE(parser.clock_ticks() == 0);

  // A tick after the anchor still advances the position.
  REQUIRE(parser.parse_byte(sonare::midi::kStatusClock));
  REQUIRE(parser.clock_ticks() == 1);
}

TEST_CASE("a transport command interleaved in an SPP is transparent", "[midi]") {
  // Start / Continue / Stop are System Real-Time too, so like the clock tick
  // they may land between the status and data bytes of a System Common message
  // and must leave the SPP being assembled around them intact.
  const uint8_t transports[3] = {sonare::midi::kStatusStart, sonare::midi::kStatusContinue,
                                 sonare::midi::kStatusStop};
  for (uint8_t transport : transports) {
    INFO("transport status " << static_cast<int>(transport));
    ClockParser parser;
    parser.reset();

    uint8_t spp[3] = {0, 0, 0};
    REQUIRE(sonare::midi::encode_spp(16, spp, sizeof(spp)) == 3);

    parser.parse_byte(spp[0]);
    REQUIRE(parser.parse_byte(transport));
    parser.parse_byte(spp[1]);
    REQUIRE(parser.parse_byte(transport));
    parser.parse_byte(spp[2]);

    REQUIRE(parser.has_spp());
    REQUIRE(parser.spp_beats() == 16);
    REQUIRE(parser.position_ppq() == 4.0);
  }
}

TEST_CASE("a transport command interleaved in an MTC quarter-frame is transparent", "[midi]") {
  MtcTime t;
  t.hours = 1;
  t.minutes = 23;
  t.seconds = 45;
  t.frames = 12;
  t.rate = sonare::midi::MtcFrameRate::kFps25;

  const uint8_t transports[3] = {sonare::midi::kStatusStart, sonare::midi::kStatusContinue,
                                 sonare::midi::kStatusStop};
  for (uint8_t transport : transports) {
    INFO("transport status " << static_cast<int>(transport));
    ClockParser parser;
    parser.reset();

    for (int piece = 0; piece < 8; ++piece) {
      uint8_t bytes[2] = {0, 0};
      REQUIRE(sonare::midi::encode_mtc_quarter_frame(t, piece, bytes, sizeof(bytes)) == 2);
      parser.parse_byte(bytes[0]);
      // Squeeze the real-time byte in between the F1 status and its data nibble.
      REQUIRE(parser.parse_byte(transport));
      parser.parse_byte(bytes[1]);
    }
    REQUIRE(parser.has_mtc());
    REQUIRE(parser.mtc_time() == t);
  }
}

TEST_CASE("ClockParser Continue resumes the stopped tick position", "[midi]") {
  ClockParser parser;
  parser.reset();

  for (int i = 0; i < 5; ++i) {
    REQUIRE(parser.parse_byte(sonare::midi::kStatusClock));
  }
  REQUIRE(parser.clock_ticks() == 5);

  // Stop halts the transport but leaves the accumulated position readable.
  REQUIRE(parser.parse_byte(sonare::midi::kStatusStop));
  REQUIRE(parser.clock_ticks() == 5);

  REQUIRE(parser.parse_byte(sonare::midi::kStatusContinue));
  // Continue resumes from the stopped position; it must not rewind the clock
  // accumulator to the SPP/start anchor.
  REQUIRE(parser.clock_ticks() == 5);

  REQUIRE(parser.parse_byte(sonare::midi::kStatusClock));
  REQUIRE(parser.clock_ticks() == 6);
  REQUIRE(parser.parse_byte(sonare::midi::kStatusStart));
  REQUIRE(parser.clock_ticks() == 0);
}

TEST_CASE("ClockParser counts clock ticks only while the transport runs", "[midi]") {
  constexpr int kBeforeStop = 7;
  constexpr int kWhileStopped = 11;
  constexpr int kAfterContinue = 5;
  ClockParser parser;
  parser.reset();

  REQUIRE(parser.parse_byte(sonare::midi::kStatusStart));
  for (int i = 0; i < kBeforeStop; ++i) parser.parse_byte(sonare::midi::kStatusClock);
  REQUIRE(parser.parse_byte(sonare::midi::kStatusStop));
  for (int i = 0; i < kWhileStopped; ++i) parser.parse_byte(sonare::midi::kStatusClock);
  REQUIRE(parser.clock_ticks() == kBeforeStop);

  REQUIRE(parser.parse_byte(sonare::midi::kStatusContinue));
  for (int i = 0; i < kAfterContinue; ++i) parser.parse_byte(sonare::midi::kStatusClock);
  REQUIRE(parser.clock_ticks() == kBeforeStop + kAfterContinue);
}

TEST_CASE("ClockParser reset returns to the free-running initial state", "[midi]") {
  ClockParser parser;
  parser.parse_byte(sonare::midi::kStatusStop);
  parser.parse_byte(sonare::midi::kStatusClock);
  REQUIRE(parser.clock_ticks() == 0);

  parser.reset();
  parser.parse_byte(sonare::midi::kStatusClock);
  REQUIRE(parser.clock_ticks() == 1);
}

TEST_CASE("ClockParser Continue preserves an SPP anchor", "[midi]") {
  ClockParser parser;
  parser.reset();

  uint8_t spp[3] = {0, 0, 0};
  REQUIRE(sonare::midi::encode_spp(8, spp, sizeof(spp)) == 3);
  for (uint8_t byte : spp) {
    parser.parse_byte(byte);
  }
  REQUIRE(parser.has_spp());
  REQUIRE(parser.spp_beats() == 8);
  REQUIRE(parser.position_ppq() == 2.0);

  for (int i = 0; i < 12; ++i) {
    REQUIRE(parser.parse_byte(sonare::midi::kStatusClock));
  }
  REQUIRE(parser.clock_ticks() == 12);
  REQUIRE(parser.position_ppq() == 2.5);

  REQUIRE(parser.parse_byte(sonare::midi::kStatusStop));
  REQUIRE(parser.clock_ticks() == 12);
  REQUIRE(parser.position_ppq() == 2.5);
  REQUIRE(parser.parse_byte(sonare::midi::kStatusContinue));
  REQUIRE(parser.clock_ticks() == 12);
  REQUIRE(parser.position_ppq() == 2.5);

  REQUIRE(parser.parse_byte(sonare::midi::kStatusClock));
  REQUIRE(parser.clock_ticks() == 13);
  REQUIRE(parser.position_ppq() == 2.5 + (1.0 / 24.0));
}

TEST_CASE("ClockParser Start resets an SPP position to sequence origin", "[midi]") {
  ClockParser parser;
  parser.reset();

  uint8_t spp[3] = {0, 0, 0};
  REQUIRE(sonare::midi::encode_spp(8, spp, sizeof(spp)) == 3);
  for (uint8_t byte : spp) {
    parser.parse_byte(byte);
  }
  REQUIRE(parser.parse_byte(sonare::midi::kStatusClock));
  REQUIRE(parser.position_ppq() > 2.0);

  REQUIRE(parser.parse_byte(sonare::midi::kStatusStart));
  REQUIRE_FALSE(parser.has_spp());
  REQUIRE(parser.spp_beats() == 0);
  REQUIRE(parser.clock_ticks() == 0);
  REQUIRE(parser.position_ppq() == 0.0);
}

TEST_CASE("MTC quarter-frame generate and parse round-trip", "[midi]") {
  MtcTime t;
  t.hours = 1;
  t.minutes = 23;
  t.seconds = 45;
  t.frames = 12;
  t.rate = sonare::midi::MtcFrameRate::kFps25;

  ClockParser parser;
  parser.reset();
  for (int piece = 0; piece < 8; ++piece) {
    uint8_t bytes[2] = {0, 0};
    REQUIRE(sonare::midi::encode_mtc_quarter_frame(t, piece, bytes, sizeof(bytes)) == 2);
    parser.parse_byte(bytes[0]);
    parser.parse_byte(bytes[1]);
  }
  REQUIRE(parser.has_mtc());
  REQUIRE(parser.mtc_time() == t);
}

TEST_CASE("MTC quarter-frame stream generator advances after one full cycle", "[midi]") {
  MtcTime t;
  t.hours = 1;
  t.minutes = 23;
  t.seconds = 45;
  t.frames = 12;
  t.rate = sonare::midi::MtcFrameRate::kFps25;

  MtcQuarterFrameGenerator gen;
  REQUIRE(gen.reset(t));
  REQUIRE(gen.next_piece() == 0);

  ClockParser parser;
  parser.reset();
  for (int piece = 0; piece < 8; ++piece) {
    uint8_t bytes[2] = {};
    REQUIRE(gen.next(bytes, sizeof(bytes)) == 2);
    REQUIRE(bytes[0] == sonare::midi::kStatusMtcQuarterFrame);
    REQUIRE(((bytes[1] >> 4u) & 0x07u) == static_cast<uint8_t>(piece));
    parser.parse_byte(bytes[0]);
    parser.parse_byte(bytes[1]);
  }
  REQUIRE(parser.has_mtc());
  REQUIRE(parser.mtc_time() == t);
  REQUIRE(gen.next_piece() == 0);
  REQUIRE(gen.time().frames == 14);

  MtcTime near_wrap;
  near_wrap.hours = 23;
  near_wrap.minutes = 59;
  near_wrap.seconds = 59;
  near_wrap.frames = 24;
  near_wrap.rate = sonare::midi::MtcFrameRate::kFps25;
  REQUIRE(gen.reset(near_wrap));
  for (int piece = 0; piece < 8; ++piece) {
    uint8_t bytes[2] = {};
    REQUIRE(gen.next(bytes, sizeof(bytes)) == 2);
  }
  REQUIRE(gen.time().hours == 0);
  REQUIRE(gen.time().minutes == 0);
  REQUIRE(gen.time().seconds == 0);
  REQUIRE(gen.time().frames == 1);

  near_wrap.frames = 25;
  REQUIRE_FALSE(gen.reset(near_wrap));
}

TEST_CASE("MTC full-frame encodes universal SysEx", "[midi]") {
  MtcTime t;
  t.hours = 1;
  t.minutes = 23;
  t.seconds = 45;
  t.frames = 12;
  t.rate = sonare::midi::MtcFrameRate::kFps25;

  uint8_t bytes[10] = {};
  REQUIRE(sonare::midi::encode_mtc_full_frame(t, /*device_id=*/0x7F, bytes, sizeof(bytes)) == 10);
  REQUIRE(bytes[0] == 0xF0u);
  REQUIRE(bytes[1] == 0x7Fu);
  REQUIRE(bytes[2] == 0x7Fu);
  REQUIRE(bytes[3] == 0x01u);
  REQUIRE(bytes[4] == 0x01u);
  REQUIRE(bytes[5] == static_cast<uint8_t>((1u << 5u) | 1u));  // 25 fps + hour 1.
  REQUIRE(bytes[6] == 23u);
  REQUIRE(bytes[7] == 45u);
  REQUIRE(bytes[8] == 12u);
  REQUIRE(bytes[9] == 0xF7u);

  t.frames = 30;  // Invalid for 25 fps.
  REQUIRE(sonare::midi::encode_mtc_full_frame(t, 0x7F, bytes, sizeof(bytes)) == 0);
}

TEST_CASE("MTC quarter-frame rejects invalid timecode ranges", "[midi]") {
  MtcTime invalid;
  invalid.hours = 1;
  invalid.minutes = 23;
  invalid.seconds = 63;
  invalid.frames = 12;
  invalid.rate = sonare::midi::MtcFrameRate::kFps25;
  uint8_t bytes[2] = {0, 0};
  REQUIRE(sonare::midi::encode_mtc_quarter_frame(invalid, 0, bytes, sizeof(bytes)) == 0);

  ClockParser parser;
  parser.reset();
  // Manually feed an invalid seconds value (0x3f) while keeping the other pieces
  // syntactically complete. The parser must not expose a complete MTC frame.
  const uint8_t pieces[8] = {
      0x00,  // frames low
      0x10,  // frames high
      0x2F,  // seconds low = 15
      0x33,  // seconds high = 3 => 63 seconds, invalid
      0x40,  // minutes low
      0x50,  // minutes high
      0x60,  // hours low
      0x72,  // hours high + 25 fps
  };
  for (uint8_t data : pieces) {
    REQUIRE_FALSE(parser.parse_byte(sonare::midi::kStatusMtcQuarterFrame));
    parser.parse_byte(data);
  }
  REQUIRE_FALSE(parser.has_mtc());
}

TEST_CASE("MIDI transport command encoder emits start continue stop only", "[midi]") {
  uint8_t byte = 0;
  REQUIRE(sonare::midi::encode_transport_command(sonare::midi::kStatusStart, &byte, 1) == 1);
  REQUIRE(byte == sonare::midi::kStatusStart);
  REQUIRE(sonare::midi::encode_transport_command(sonare::midi::kStatusContinue, &byte, 1) == 1);
  REQUIRE(byte == sonare::midi::kStatusContinue);
  REQUIRE(sonare::midi::encode_transport_command(sonare::midi::kStatusStop, &byte, 1) == 1);
  REQUIRE(byte == sonare::midi::kStatusStop);
  REQUIRE(sonare::midi::encode_transport_command(sonare::midi::kStatusClock, &byte, 1) == 0);
  REQUIRE(sonare::midi::encode_transport_command(sonare::midi::kStatusStart, nullptr, 1) == 0);
}

TEST_CASE("MTC quarter-frame piece zero starts a fresh assembly", "[midi]") {
  MtcTime first;
  first.hours = 1;
  first.minutes = 2;
  first.seconds = 3;
  first.frames = 4;
  first.rate = sonare::midi::MtcFrameRate::kFps25;

  MtcTime second = first;
  second.seconds = 8;

  ClockParser parser;
  parser.reset();
  for (int piece = 0; piece < 8; ++piece) {
    uint8_t bytes[2] = {0, 0};
    REQUIRE(sonare::midi::encode_mtc_quarter_frame(first, piece, bytes, sizeof(bytes)) == 2);
    parser.parse_byte(bytes[0]);
    parser.parse_byte(bytes[1]);
  }
  REQUIRE(parser.has_mtc());
  REQUIRE(parser.mtc_time() == first);

  uint8_t piece0[2] = {0, 0};
  REQUIRE(sonare::midi::encode_mtc_quarter_frame(second, 0, piece0, sizeof(piece0)) == 2);
  parser.parse_byte(piece0[0]);
  REQUIRE_FALSE(parser.parse_byte(piece0[1]));
  // A cycle in progress leaves the last complete time standing until it completes.
  REQUIRE(parser.has_mtc());
  REQUIRE(parser.mtc_time() == first);
  bool completed = false;
  for (int piece = 1; piece < 8; ++piece) {
    uint8_t bytes[2] = {0, 0};
    REQUIRE(sonare::midi::encode_mtc_quarter_frame(second, piece, bytes, sizeof(bytes)) == 2);
    parser.parse_byte(bytes[0]);
    completed = parser.parse_byte(bytes[1]);
  }
  REQUIRE(completed);
  REQUIRE(parser.mtc_time() == second);
}

TEST_CASE("MTC quarter-frame cycle missing piece zero publishes nothing", "[midi]") {
  MtcTime first;
  first.seconds = 0;
  first.frames = 24;
  first.rate = sonare::midi::MtcFrameRate::kFps25;
  MtcTime next = first;
  next.seconds = 1;
  next.frames = 1;

  ClockParser parser;
  parser.reset();
  const auto feed = [&](const MtcTime& time, int from_piece) {
    bool completed = false;
    for (int piece = from_piece; piece < 8; ++piece) {
      uint8_t bytes[2] = {0, 0};
      REQUIRE(sonare::midi::encode_mtc_quarter_frame(time, piece, bytes, sizeof(bytes)) == 2);
      parser.parse_byte(bytes[0]);
      completed = parser.parse_byte(bytes[1]) || completed;
    }
    return completed;
  };
  REQUIRE(feed(first, 0));
  REQUIRE(parser.mtc_time() == first);
  // Pieces 1-7 alone must not borrow the previous cycle's piece 0.
  REQUIRE_FALSE(feed(next, 1));
  REQUIRE(parser.has_mtc());
  REQUIRE(parser.mtc_time() == first);
  // The next complete cycle recovers.
  REQUIRE(feed(next, 0));
  REQUIRE(parser.mtc_time() == next);
}

TEST_CASE("ClockGenerator block generation performs no allocation", "[midi][rt]") {
  TempoMap map;
  configure_tempo_map(&map, 120.0);
  ClockGenerator gen;
  gen.prepare(&map);
  ClockByteOutput out;
  gen.generate_clock_block(0, 4096, &out);  // warm-up

  AllocationGuard guard;
  gen.generate_clock_block(4096, 4096, &out);
  REQUIRE(guard.count() == 0);
}

// ===========================================================================
// capture
// ===========================================================================

TEST_CASE("MidiCapture drains queued events into a MidiClip", "[midi]") {
  TempoMap map;
  configure_tempo_map(&map, 120.0);  // 24000 frames per quarter note
  MidiCapture capture;
  capture.prepare(&map, 64);

  // Push events out of order; capture should sort them. Frame 24000 == 1.0 PPQ.
  REQUIRE(capture.push(note_on_event(24000, 0, 0, 62)));
  REQUIRE(capture.push(note_on_event(0, 0, 0, 60)));
  {
    MidiEvent off;
    off.render_frame = 12000;  // 0.5 PPQ
    off.ump = make_midi1_note_off(0, 0, 60, 0);
    REQUIRE(capture.push(off));
  }

  MidiClip clip;
  sonare::midi::CaptureConfig cfg;
  cfg.clip_start_ppq = 0.0;
  const size_t drained = capture.drain(cfg, &clip);
  REQUIRE(drained == 3);

  const auto& events = clip.events();
  REQUIRE(events.size() == 3);
  // Sorted ascending by PPQ.
  REQUIRE(events[0].ppq == 0.0);
  REQUIRE(events[1].ppq == 0.5);
  REQUIRE(events[2].ppq == 1.0);
  REQUIRE(events[0].ump.note_number() == 60);
  REQUIRE(events[1].ump.is_note_off());
  REQUIRE(events[2].ump.note_number() == 62);
}

TEST_CASE("MidiCapture preserves borrowed SysEx payload views through drain", "[midi]") {
  TempoMap map;
  configure_tempo_map(&map, 120.0);
  MidiCapture capture;
  capture.prepare(&map, 64);

  // MidiCapture copies the view into the clip; the caller owns the backing
  // bytes and must keep them alive through drain (and while the clip uses it).
  const std::array<uint8_t, 4> payload = {0xF0u, 0x7Eu, 0x01u, 0xF7u};
  MidiEvent event = note_on_event(0, 0, 0, 60);
  event.sysex_payload = payload.data();
  event.sysex_payload_size = payload.size();
  REQUIRE(capture.push(event));

  MidiClip clip;
  sonare::midi::CaptureConfig cfg;
  REQUIRE(capture.drain(cfg, &clip) == 1);
  REQUIRE(clip.events().size() == 1);

  const MidiClipEvent& captured = clip.events().front();
  REQUIRE(captured.sysex_payload == payload.data());
  REQUIRE(captured.sysex_payload_size == payload.size());
  REQUIRE(std::equal(captured.sysex_payload, captured.sysex_payload + captured.sysex_payload_size,
                     payload.begin()));
}

TEST_CASE("MidiCapture clip_start_ppq offset and quantize", "[midi]") {
  TempoMap map;
  configure_tempo_map(&map, 120.0);
  MidiCapture capture;
  capture.prepare(&map, 64);

  // Frame 36000 == 1.5 PPQ absolute. With clip_start_ppq = 1.0 it is 0.5 rel.
  capture.push(note_on_event(36000, 0, 0, 64));
  // Slightly off-grid: frame 25200 == 1.05 PPQ -> 0.05 rel, quantize to 0.0.
  capture.push(note_on_event(25200, 0, 0, 65));

  MidiClip clip;
  sonare::midi::CaptureConfig cfg;
  cfg.clip_start_ppq = 1.0;
  cfg.quantize.enabled = true;
  cfg.quantize.grid_ppq = 0.5;
  cfg.quantize.strength = 1.0;
  const size_t drained = capture.drain(cfg, &clip);
  REQUIRE(drained == 2);

  const auto& events = clip.events();
  REQUIRE(events.size() == 2);
  REQUIRE(events[0].ppq == 0.0);  // 0.05 snapped to grid 0.0
  REQUIRE(events[1].ppq == 0.5);  // 0.5 already on grid
}

TEST_CASE("MidiCapture quantize supports swung odd grid lines", "[midi]") {
  TempoMap map;
  configure_tempo_map(&map, 120.0);
  MidiCapture capture;
  capture.prepare(&map, 64);

  // 120 BPM at 48 kHz: 24000 frames per quarter.
  // With grid 0.25 PPQ and full swing, odd grid lines move by 0.125 PPQ:
  // line 1 -> 0.375, line 2 -> 0.5.
  capture.push(note_on_event(7200, 0, 0, 60));   // 0.30 PPQ -> 0.375
  capture.push(note_on_event(12480, 0, 0, 61));  // 0.52 PPQ -> 0.5

  MidiClip clip;
  sonare::midi::CaptureConfig cfg;
  cfg.quantize.enabled = true;
  cfg.quantize.grid_ppq = 0.25;
  cfg.quantize.strength = 1.0;
  cfg.quantize.swing = 1.0;
  const size_t drained = capture.drain(cfg, &clip);
  REQUIRE(drained == 2);

  const auto& events = clip.events();
  REQUIRE(events.size() == 2);
  REQUIRE(events[0].ppq > 0.374);
  REQUIRE(events[0].ppq < 0.376);
  REQUIRE(events[1].ppq > 0.499);
  REQUIRE(events[1].ppq < 0.501);
}

TEST_CASE("MidiCapture quantize supports repeating groove templates", "[midi]") {
  TempoMap map;
  configure_tempo_map(&map, 120.0);
  MidiCapture capture;
  capture.prepare(&map, 64);

  capture.push(note_on_event(6600, 0, 0, 60));   // 0.275 PPQ -> line 1 + 0.025
  capture.push(note_on_event(11280, 0, 0, 61));  // 0.47 PPQ -> line 2 - 0.025
  capture.push(note_on_event(18600, 0, 0, 62));  // 0.775 PPQ -> line 3 + 0.0625

  MidiClip clip;
  sonare::midi::CaptureConfig cfg;
  cfg.quantize.enabled = true;
  cfg.quantize.grid_ppq = 0.25;
  cfg.quantize.strength = 1.0;
  cfg.quantize.groove_steps = 4;
  cfg.quantize.groove_offsets = {0.0, 0.10, -0.10, 0.25};
  const size_t drained = capture.drain(cfg, &clip);
  REQUIRE(drained == 3);

  const auto& events = clip.events();
  REQUIRE(events.size() == 3);
  REQUIRE(events[0].ppq > 0.274);
  REQUIRE(events[0].ppq < 0.276);
  REQUIRE(events[1].ppq > 0.474);
  REQUIRE(events[1].ppq < 0.476);
  REQUIRE(events[2].ppq > 0.812);
  REQUIRE(events[2].ppq < 0.813);
}

TEST_CASE("MidiCapture quantize preserves note length", "[midi]") {
  TempoMap map;
  configure_tempo_map(&map, 120.0);
  MidiCapture capture;
  capture.prepare(&map, 64);

  // 120 BPM at 48 kHz: 24000 frames per quarter. Note-on 0.45 PPQ snaps to 0.5;
  // the note-off keeps the same +0.05 PPQ shift instead of independently
  // snapping to 0.5 and collapsing the note.
  capture.push(note_on_event(10800, 0, 2, 67));
  MidiEvent off;
  off.render_frame = 13200;  // 0.55 PPQ
  off.ump = make_midi1_note_off(0, 2, 67, 0);
  capture.push(off);

  MidiClip clip;
  sonare::midi::CaptureConfig cfg;
  cfg.quantize.enabled = true;
  cfg.quantize.grid_ppq = 0.5;
  cfg.quantize.strength = 1.0;
  const size_t drained = capture.drain(cfg, &clip);
  REQUIRE(drained == 2);

  const auto& events = clip.events();
  REQUIRE(events.size() == 2);
  REQUIRE(events[0].ump.is_note_on());
  REQUIRE(events[1].ump.is_note_off());
  REQUIRE(events[0].ppq == 0.5);
  REQUIRE(events[1].ppq > 0.59);
  REQUIRE(events[1].ppq < 0.61);
}

TEST_CASE("MidiCapture gives a note that lands on one position a minimum length", "[midi]") {
  for (const bool quantize : {false, true}) {
    TempoMap map;
    configure_tempo_map(&map, 120.0);
    MidiCapture capture;
    capture.prepare(&map, 64);
    capture.push(note_on_event(12000, 0, 2, 67));
    MidiEvent off;
    off.render_frame = 12000;
    off.ump = make_midi1_note_off(0, 2, 67, 0);
    capture.push(off);

    MidiClip clip;
    sonare::midi::CaptureConfig cfg;
    cfg.quantize.enabled = quantize;
    cfg.quantize.grid_ppq = 0.25;
    cfg.quantize.strength = 1.0;
    REQUIRE(capture.drain(cfg, &clip) == 2);
    INFO("quantize " << quantize);
    const auto& events = clip.events();
    REQUIRE(events.size() == 2);
    REQUIRE(events[0].ump.is_note_on());
    REQUIRE(events[1].ump.is_note_off());
    REQUIRE(events[1].ppq > events[0].ppq);
    REQUIRE(clip.validate_note_pairs().ok);
  }
}

TEST_CASE("MidiCapture keeps note length when a groove pulls a note-on before zero", "[midi]") {
  // The groove moves the note-on's grid line to -0.125 PPQ, which clamps to 0;
  // the note-off must take the same 0.025 PPQ shift the note-on really got.
  for (const bool split_drain : {false, true}) {
    TempoMap map;
    configure_tempo_map(&map, 120.0);
    MidiCapture capture;
    capture.prepare(&map, 64);
    sonare::midi::CaptureConfig cfg;
    cfg.quantize.enabled = true;
    cfg.quantize.grid_ppq = 0.25;
    cfg.quantize.strength = 1.0;
    cfg.quantize.groove_steps = 3;
    cfg.quantize.groove_offsets[0] = -0.5;
    cfg.quantize.groove_offsets[1] = 1.0;
    cfg.quantize.groove_offsets[2] = -1.0;

    MidiClip clip;
    MidiEvent off;
    off.render_frame = 2400;  // 0.1 PPQ
    off.ump = make_midi1_note_off(0, 0, 60, 0);
    REQUIRE(capture.push(note_on_event(600, 0, 0, 60)));  // 0.025 PPQ
    if (split_drain) {
      capture.drain(cfg, &clip);
      REQUIRE(capture.push(off));
      capture.drain(cfg, &clip);
    } else {
      REQUIRE(capture.push(off));
      capture.drain(cfg, &clip);
    }
    const auto& events = clip.events();
    REQUIRE(events.size() == 2);
    REQUIRE(events[0].ump.is_note_on());
    REQUIRE(events[0].ppq == 0.0);
    REQUIRE(events[1].ump.is_note_off());
    REQUIRE(events[1].ppq > 0.074);
    REQUIRE(events[1].ppq < 0.076);
  }
}

TEST_CASE("MidiCapture keeps note shift state across split drains", "[midi]") {
  TempoMap map;
  configure_tempo_map(&map, 120.0);
  MidiCapture capture;
  capture.prepare(&map, 64);

  MidiEvent on = note_on_event(10800, 0, 2, 68);  // 0.45 PPQ -> 0.5
  REQUIRE(capture.push(on));

  MidiClip clip;
  sonare::midi::CaptureConfig cfg;
  cfg.quantize.enabled = true;
  cfg.quantize.grid_ppq = 0.5;
  cfg.quantize.strength = 1.0;
  REQUIRE(capture.drain(cfg, &clip) == 1);

  MidiEvent off;
  off.render_frame = 13200;  // 0.55 PPQ; preserve the +0.05 shift -> 0.60
  off.ump = make_midi1_note_off(0, 2, 68, 0);
  REQUIRE(capture.push(off));
  REQUIRE(capture.drain(cfg, &clip) == 1);

  REQUIRE(clip.events().size() == 2);
  double on_ppq = -1.0;
  double off_ppq = -1.0;
  for (const MidiClipEvent& event : clip.events()) {
    if (event.ump.is_note_on()) on_ppq = event.ppq;
    if (event.ump.is_note_off()) off_ppq = event.ppq;
  }
  REQUIRE(on_ppq == 0.5);
  REQUIRE(off_ppq > 0.59);
  REQUIRE(off_ppq < 0.61);
}

TEST_CASE("MidiCapture clears note shift state when the clip changes", "[midi]") {
  TempoMap map;
  configure_tempo_map(&map, 120.0);
  MidiCapture capture;
  capture.prepare(&map, 64);

  sonare::midi::CaptureConfig cfg;
  cfg.quantize.enabled = true;
  cfg.quantize.grid_ppq = 0.5;
  cfg.quantize.strength = 1.0;

  MidiClip first_clip;
  REQUIRE(capture.push(note_on_event(10800, 0, 2, 69)));
  REQUIRE(capture.drain(cfg, &first_clip) == 1);

  MidiClip second_clip;
  MidiEvent off;
  off.render_frame = 13200;
  off.ump = make_midi1_note_off(0, 2, 69, 0);
  REQUIRE(capture.push(off));
  REQUIRE(capture.drain(cfg, &second_clip) == 1);

  REQUIRE(first_clip.events().size() == 1);
  REQUIRE(first_clip.events().front().ppq == 0.5);
  REQUIRE(second_clip.events().size() == 1);
  REQUIRE(second_clip.events().front().ump.is_note_off());
  REQUIRE(second_clip.events().front().ppq == 0.5);
}

TEST_CASE("MidiCapture clears note shift state when quantize config changes", "[midi]") {
  TempoMap map;
  configure_tempo_map(&map, 120.0);
  MidiCapture capture;
  capture.prepare(&map, 64);

  sonare::midi::CaptureConfig first_config;
  first_config.quantize.enabled = true;
  first_config.quantize.grid_ppq = 0.5;
  first_config.quantize.strength = 1.0;
  REQUIRE(capture.push(note_on_event(10800, 0, 2, 70)));

  MidiClip clip;
  REQUIRE(capture.drain(first_config, &clip) == 1);

  sonare::midi::CaptureConfig second_config = first_config;
  second_config.quantize.grid_ppq = 0.25;
  MidiEvent off;
  off.render_frame = 13200;
  off.ump = make_midi1_note_off(0, 2, 70, 0);
  REQUIRE(capture.push(off));
  REQUIRE(capture.drain(second_config, &clip) == 1);

  REQUIRE(clip.events().size() == 2);
  for (const MidiClipEvent& event : clip.events()) {
    if (event.ump.is_note_on()) REQUIRE(event.ppq == 0.5);
    if (event.ump.is_note_off()) REQUIRE(event.ppq == 0.5);
  }
}

TEST_CASE("MidiCapture clears note shift state when prepare starts a session", "[midi]") {
  TempoMap map;
  configure_tempo_map(&map, 120.0);
  MidiCapture capture;
  capture.prepare(&map, 64);

  sonare::midi::CaptureConfig cfg;
  cfg.quantize.enabled = true;
  cfg.quantize.grid_ppq = 0.5;
  cfg.quantize.strength = 1.0;
  MidiClip clip;
  REQUIRE(capture.push(note_on_event(10800, 0, 2, 71)));
  REQUIRE(capture.drain(cfg, &clip) == 1);

  capture.prepare(&map, 64);
  MidiEvent off;
  off.render_frame = 13200;
  off.ump = make_midi1_note_off(0, 2, 71, 0);
  REQUIRE(capture.push(off));
  REQUIRE(capture.drain(cfg, &clip) == 1);

  REQUIRE(clip.events().size() == 2);
  for (const MidiClipEvent& event : clip.events()) {
    if (event.ump.is_note_on()) REQUIRE(event.ppq == 0.5);
    if (event.ump.is_note_off()) REQUIRE(event.ppq == 0.5);
  }
}

TEST_CASE("MidiCapture pairs note shifts by source track", "[midi]") {
  TempoMap map;
  configure_tempo_map(&map, 120.0);
  MidiCapture capture;
  capture.prepare(&map, 64);

  sonare::midi::CaptureConfig cfg;
  cfg.quantize.enabled = true;
  cfg.quantize.grid_ppq = 0.5;
  cfg.quantize.strength = 1.0;

  MidiEvent on_a = note_on_event(6240, 0, 2, 72);   // 0.26 -> 0.50 (+0.24)
  MidiEvent on_b = note_on_event(10800, 0, 2, 72);  // 0.45 -> 0.50 (+0.05)
  on_a.source_track_id = 1;
  on_b.source_track_id = 2;
  REQUIRE(capture.push(on_a));
  REQUIRE(capture.push(on_b));

  MidiClip clip;
  REQUIRE(capture.drain(cfg, &clip) == 2);

  MidiEvent off_b;
  off_b.render_frame = 13200;  // 0.55 + 0.05 -> 0.60
  off_b.ump = make_midi1_note_off(0, 2, 72, 0);
  off_b.source_track_id = 2;
  MidiEvent off_a;
  off_a.render_frame = 14400;  // 0.60 + 0.24 -> 0.84
  off_a.ump = make_midi1_note_off(0, 2, 72, 0);
  off_a.source_track_id = 1;
  REQUIRE(capture.push(off_b));
  REQUIRE(capture.push(off_a));
  REQUIRE(capture.drain(cfg, &clip) == 2);

  std::vector<double> off_positions;
  for (const MidiClipEvent& event : clip.events()) {
    if (event.ump.is_note_off()) off_positions.push_back(event.ppq);
  }
  REQUIRE(off_positions.size() == 2);
  REQUIRE(std::abs(off_positions[0] - 0.60) < 1.0e-9);
  REQUIRE(std::abs(off_positions[1] - 0.84) < 1.0e-9);
}

TEST_CASE("MidiCapture quantize rejects nonfinite and out-of-range settings", "[midi]") {
  constexpr double ppq = 0.375;
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double inf = std::numeric_limits<double>::infinity();

  auto require_identity = [&](const sonare::midi::CaptureQuantize& quantize) {
    const double result = sonare::midi::quantize_ppq(ppq, quantize);
    REQUIRE(std::isfinite(result));
    REQUIRE(result == ppq);
  };

  SECTION("tiny grids do not overflow the grid-line index") {
    sonare::midi::CaptureQuantize tiny_grid;
    tiny_grid.grid_ppq = 1.0e-30;
    tiny_grid.strength = 1.0;
    tiny_grid.groove_steps = 2;
    require_identity(tiny_grid);
  }

  SECTION("nonfinite grids fall back to the original position") {
    sonare::midi::CaptureQuantize invalid_grid;
    invalid_grid.grid_ppq = nan;
    require_identity(invalid_grid);
    invalid_grid.grid_ppq = inf;
    require_identity(invalid_grid);
  }

  SECTION("nonfinite strength falls back to the original position") {
    sonare::midi::CaptureQuantize invalid_strength;
    invalid_strength.strength = nan;
    require_identity(invalid_strength);
  }

  SECTION("nonfinite swing falls back to the original position") {
    sonare::midi::CaptureQuantize invalid_swing;
    invalid_swing.swing = nan;
    require_identity(invalid_swing);
  }

  SECTION("nonfinite source positions bypass grid arithmetic") {
    sonare::midi::CaptureQuantize valid;
    const double nan_result = sonare::midi::quantize_ppq(nan, valid);
    REQUIRE(std::isnan(nan_result));
    const double inf_result = sonare::midi::quantize_ppq(inf, valid);
    REQUIRE(std::isinf(inf_result));
  }
}

TEST_CASE("MidiCapture push drop telemetry on full queue", "[midi]") {
  TempoMap map;
  configure_tempo_map(&map, 120.0);
  MidiCapture capture;
  capture.prepare(&map, 4);  // capacity 4

  int accepted = 0;
  for (int i = 0; i < 10; ++i) {
    if (capture.push(note_on_event(i, 0, 0, 60))) {
      ++accepted;
    }
  }
  REQUIRE(accepted == 4);
  REQUIRE(capture.dropped_count() == 6);
}

TEST_CASE("MidiCapture push performs no allocation", "[midi][rt]") {
  TempoMap map;
  configure_tempo_map(&map, 120.0);
  MidiCapture capture;
  capture.prepare(&map, 64);
  capture.push(note_on_event(0, 0, 0, 60));  // warm-up

  AllocationGuard guard;
  for (int i = 1; i < 32; ++i) {
    capture.push(note_on_event(i, 0, 0, 60));
  }
  REQUIRE(guard.count() == 0);
}

TEST_CASE("CcMap reports consumption independently of controller value resolution",
          "[midi][midi_cc_consume]") {
  namespace midi = sonare::midi;
  CcMap map;
  CcBinding cc7;
  cc7.cc_number = midi::cc::kChannelVolume;
  cc7.param_id = 23;
  cc7.consume = true;
  REQUIRE(map.bind(cc7));

  uint32_t param = 0;
  float value = -1.0f;
  bool consumed = false;
  CHECK(map.observe_live_cc(make_midi1_control_change(0, 0, cc7.cc_number, 127), &param, &value,
                            &consumed));
  CHECK(consumed);
  CHECK(param == 23);
  CHECK(value == 1.0f);

  cc7.channel = 4;
  cc7.consume = false;
  REQUIRE(map.bind(cc7));
  CHECK(map.observe_live_cc(make_midi2_control_change(0, 4, cc7.cc_number, 0xffffffffu), &param,
                            &value, &consumed));
  CHECK_FALSE(consumed);
  CHECK(map.observe_live_cc(make_midi2_control_change(0, 5, cc7.cc_number, 0xffffffffu), &param,
                            &value, &consumed));
  CHECK(consumed);

  CcBinding paired;
  paired.cc_number = midi::cc::kModulationWheel;
  paired.cc_lsb_number = paired.cc_number + 32;
  paired.kind = midi::CcBindingKind::kControlChange14;
  paired.param_id = 24;
  paired.consume = true;
  REQUIRE(map.bind(paired));
  CHECK_FALSE(map.observe_live_cc(make_midi1_control_change(0, 0, paired.cc_lsb_number, 33), &param,
                                  &value, &consumed));
  CHECK(consumed);
  CHECK_FALSE(map.observe_live_cc(make_midi2_control_change(0, 0, paired.cc_lsb_number, 99), &param,
                                  &value, &consumed));
  CHECK(consumed);
  CHECK(map.observe_live_cc(make_midi1_control_change(0, 0, paired.cc_number, 25), &param, &value,
                            &consumed));
  CHECK(consumed);
  CHECK(param == paired.param_id);
  CHECK(map.observe_live_cc(make_midi1_control_change(0, 0, paired.cc_lsb_number, 33), &param,
                            &value, &consumed));
  CHECK(consumed);
  CHECK(param == paired.param_id);

  cc7.cc_number = paired.cc_number;
  REQUIRE(map.bind(cc7));
  CHECK(map.observe_live_cc(make_midi1_control_change(0, 4, paired.cc_number, 25), &param, &value,
                            &consumed));
  CHECK(consumed);
  CHECK(param == paired.param_id);
  CHECK(map.observe_live_cc(make_midi2_control_change(0, 4, paired.cc_number, 99), &param, &value,
                            &consumed));
  CHECK(consumed);
  CHECK(param == cc7.param_id);

  CHECK_FALSE(map.observe_live_cc(make_midi1_note_on(0, 0, 60, 100), &param, &value, &consumed));
  CHECK_FALSE(consumed);
}

TEST_CASE("CcMap consumes selected Data Entry and preserves selector messages",
          "[midi][midi_cc_consume]") {
  namespace midi = sonare::midi;
  CcMap map;
  CcBinding binding;
  binding.cc_number = midi::cc::kDataEntryMsb;
  binding.channel = 2;
  binding.param_id = 26;
  binding.kind = midi::CcBindingKind::kRpn;
  binding.selector_msb = 0;
  binding.selector_lsb = 1;
  binding.consume = true;
  REQUIRE(map.bind(binding));
  auto nrpn = binding;
  nrpn.kind = midi::CcBindingKind::kNrpn;
  nrpn.selector_msb = 4;
  nrpn.param_id = 27;
  REQUIRE(map.bind(nrpn));

  auto plain = binding;
  plain.kind = midi::CcBindingKind::kControlChange7;
  plain.cc_number = midi::cc::kRpnMsb;
  plain.param_id = 28;
  REQUIRE(map.bind(plain));

  uint32_t param = 0;
  float value = -1.0f;
  bool consumed = true;
  const auto observe = [&](const midi::Ump& ump) {
    return map.observe_live_cc(ump, &param, &value, &consumed);
  };
  const auto cc = [&](uint8_t controller, uint8_t number) {
    return make_midi1_control_change(2, binding.channel, controller, number);
  };

  CHECK(observe(cc(midi::cc::kRpnMsb, binding.selector_msb)));
  CHECK(param == plain.param_id);
  CHECK_FALSE(consumed);
  CHECK_FALSE(observe(cc(midi::cc::kDataEntryLsb, 9)));
  CHECK_FALSE(consumed);
  CHECK_FALSE(observe(cc(midi::cc::kRpnLsb, binding.selector_lsb)));
  CHECK_FALSE(consumed);
  CHECK(observe(cc(midi::cc::kDataEntryLsb, 9)));
  CHECK(consumed);
  CHECK(param == binding.param_id);
  CHECK(observe(cc(midi::cc::kDataEntryMsb, 21)));
  CHECK(consumed);
  CHECK_FALSE(observe(make_midi1_control_change(3, binding.channel, midi::cc::kDataEntryMsb, 21)));
  CHECK_FALSE(consumed);

  CHECK_FALSE(observe(cc(midi::cc::kNrpnMsb, nrpn.selector_msb)));
  CHECK_FALSE(consumed);
  CHECK_FALSE(observe(cc(midi::cc::kNrpnLsb, nrpn.selector_lsb)));
  CHECK_FALSE(consumed);
  CHECK(observe(cc(midi::cc::kDataEntryMsb, 21)));
  CHECK(consumed);
  CHECK(param == nrpn.param_id);
  CHECK(observe(cc(midi::cc::kRpnMsb, binding.selector_msb)));
  CHECK_FALSE(consumed);
  CHECK(observe(cc(midi::cc::kDataEntryMsb, 21)));
  CHECK(param == binding.param_id);
  CHECK_FALSE(consumed);
  CHECK_FALSE(observe(cc(midi::cc::kRpnLsb, binding.selector_lsb)));
  CHECK(observe(cc(midi::cc::kDataEntryMsb, 21)));
  CHECK(consumed);

  CHECK_FALSE(observe(cc(midi::cc::kNrpnMsb, 127)));
  CHECK_FALSE(observe(cc(midi::cc::kNrpnLsb, 127)));
  CHECK_FALSE(observe(cc(midi::cc::kDataEntryMsb, 21)));
  CHECK_FALSE(consumed);

  CHECK(observe(midi::make_midi2_registered_controller(2, binding.channel, binding.selector_msb,
                                                       binding.selector_lsb, 45)));
  CHECK(consumed);
  CHECK(param == binding.param_id);
  CHECK(observe(midi::make_midi2_assignable_controller(2, nrpn.channel, nrpn.selector_msb,
                                                       nrpn.selector_lsb, 45)));
  CHECK(consumed);
  CHECK(param == nrpn.param_id);

  CHECK(observe(make_midi2_control_change(2, binding.channel, midi::cc::kRpnMsb, 0)));
  CHECK_FALSE(consumed);
  CHECK_FALSE(observe(make_midi2_control_change(2, binding.channel, midi::cc::kRpnLsb, 1u << 25u)));
  CHECK_FALSE(consumed);
  CHECK_FALSE(observe(make_midi2_control_change(2, binding.channel, midi::cc::kDataEntryLsb, 99)));
  CHECK(consumed);
}

TEST_CASE("CcMap keeps finite values and in-range encodings for FLT_MAX ranges", "[midi]") {
  const float big = std::numeric_limits<float>::max();
  CcMap map;
  REQUIRE(map.bind(CcBinding{7, 0, 42, -big, big}));

  for (uint8_t value : {uint8_t{0}, uint8_t{1}, uint8_t{64}, uint8_t{127}}) {
    std::vector<sonare::automation::Breakpoint> points;
    REQUIRE(map.cc_to_breakpoint(make_midi1_control_change(0, 0, 7, value), 1.0, &points));
    REQUIRE(points.size() == 1);
    REQUIRE(std::isfinite(points[0].value));
    REQUIRE(points[0].value >= -big);
    REQUIRE(points[0].value <= big);
  }

  for (float unit : {-big, 0.0f, big, std::numeric_limits<float>::quiet_NaN(),
                     std::numeric_limits<float>::infinity()}) {
    sonare::midi::Ump out;
    REQUIRE(map.param_to_cc(42, unit, 0, &out));
    float norm = -1.0f;
    REQUIRE(sonare::midi::cc_normalized_value(out, &norm));
    REQUIRE(norm >= 0.0f);
    REQUIRE(norm <= 1.0f);
  }
  sonare::midi::Ump mid;
  REQUIRE(map.param_to_cc(42, 0.0f, 0, &mid));
  float norm = 0.0f;
  REQUIRE(sonare::midi::cc_normalized_value(mid, &norm));
  REQUIRE(norm > 0.49f);
  REQUIRE(norm < 0.51f);
}
