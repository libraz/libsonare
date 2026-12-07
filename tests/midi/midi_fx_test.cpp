/// @file midi_fx_test.cpp
/// @brief MIDI FX: per-stage transform correctness, deterministic humanize,
///        fan-out (chord / arpeggiator), overflow telemetry, and an
///        allocation-0 assertion on the audio process() path.
///
/// The allocation-0 check reuses the SAME mechanism as
/// tests/mixing/no_alloc_test (the global operator new / delete overrides defined
/// there feed sonare::test counters; AllocationGuard arms/disarms them). We do
/// NOT redefine the overrides here.

#include "midi/midi_fx.h"

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <vector>

#include "midi/midi_event.h"
#include "midi/ump.h"
#include "support/alloc_guard.h"

namespace {

using sonare::midi::ArpeggiatorConfig;
using sonare::midi::ChordConfig;
using sonare::midi::HumanizeConfig;
using sonare::midi::midi1_velocity7;
using sonare::midi::MidiEvent;
using sonare::midi::MidiFxBuffer;
using sonare::midi::MidiFxChain;
using sonare::midi::QuantizeConfig;
using sonare::midi::TransposeConfig;
using sonare::midi::VelocityCurveConfig;
using sonare::test::AllocationGuard;

MidiEvent note_on(int64_t frame, uint8_t note, uint8_t vel) {
  return {frame, sonare::midi::make_midi1_note_on(0, 0, note, vel)};
}
MidiEvent note_off(int64_t frame, uint8_t note) {
  return {frame, sonare::midi::make_midi1_note_off(0, 0, note, 0)};
}

MidiEvent tracked_note_on(int64_t frame, uint8_t note, uint8_t vel, uint32_t source_track_id) {
  MidiEvent event = note_on(frame, note, vel);
  event.source_track_id = source_track_id;
  return event;
}

MidiEvent tracked_note_off(int64_t frame, uint8_t note, uint32_t source_track_id) {
  MidiEvent event = note_off(frame, note);
  event.source_track_id = source_track_id;
  return event;
}

MidiEvent midi2_note_off_with_attribute(int64_t frame, uint8_t group, uint8_t channel, uint8_t note,
                                        uint16_t velocity, uint8_t attribute_type,
                                        uint16_t attribute_data) {
  MidiEvent event{frame, sonare::midi::make_midi2_note_off(group, channel, note, velocity)};
  event.ump.words[0] = (event.ump.words[0] & ~0xFFu) | attribute_type;
  event.ump.words[1] = (event.ump.words[1] & ~0xFFFFu) | attribute_data;
  return event;
}

}  // namespace

TEST_CASE("MidiFx transpose shifts note numbers and clamps", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  TransposeConfig t;
  t.enabled = true;
  t.semitones = 7;
  fx.set_transpose(t);

  std::vector<MidiEvent> in = {note_on(0, 60, 100), note_off(48, 60)};
  MidiFxBuffer out;
  fx.process(in.data(), in.size(), &out);

  REQUIRE(out.size == 2);
  REQUIRE(out.events[0].ump.note_number() == 67);
  REQUIRE(out.events[0].ump.is_note_on());
  REQUIRE(out.events[1].ump.note_number() == 67);
  REQUIRE(out.events[1].ump.is_note_off());

  // Clamp at the top: 125 + 7 -> 127.
  std::vector<MidiEvent> high = {note_on(0, 125, 90)};
  fx.process(high.data(), high.size(), &out);
  REQUIRE(out.events[0].ump.note_number() == 127);
}

TEST_CASE("MidiFx transpose shifts poly pressure onto the transposed note", "[midi]") {
  // Poly pressure addresses a note by number. Shifting the note-on without
  // shifting its aftertouch would leave the pressure aimed at a note the
  // shifted voice never played.
  MidiFxChain fx;
  fx.prepare();
  TransposeConfig t;
  t.enabled = true;
  t.semitones = -3;
  fx.set_transpose(t);

  const MidiEvent in[] = {
      note_on(0, 60, 100),
      {10, sonare::midi::make_midi1_poly_pressure(0, 0, 60, 88)},
      {20, sonare::midi::make_midi2_poly_pressure(1, 5, 60, 0x12345678u)},
  };
  MidiFxBuffer out;
  fx.process(in, 3, &out);

  REQUIRE(out.size == 3);
  REQUIRE(out.events[0].ump.note_number() == 57);

  REQUIRE(out.events[1].ump.status_nibble() ==
          static_cast<uint8_t>(sonare::midi::UmpStatus::kPolyPressure));
  REQUIRE(out.events[1].ump.message_type() == sonare::midi::UmpMessageType::kMidi1ChannelVoice);
  REQUIRE(out.events[1].ump.note_number() == 57);
  REQUIRE(out.events[1].ump.channel() == 0);
  REQUIRE(out.events[1].ump.data2_7bit() == 88);

  REQUIRE(out.events[2].ump.status_nibble() ==
          static_cast<uint8_t>(sonare::midi::UmpStatus::kPolyPressure));
  REQUIRE(out.events[2].ump.message_type() == sonare::midi::UmpMessageType::kMidi2ChannelVoice);
  REQUIRE(out.events[2].ump.note_number() == 57);
  REQUIRE(out.events[2].ump.channel() == 5);
  REQUIRE(out.events[2].ump.group == 1);
  REQUIRE(out.events[2].ump.word_count == 2);
  REQUIRE(out.events[2].ump.words[1] == 0x12345678u);

  // Clamp at the bottom, exactly like a note: 1 - 3 -> 0.
  const MidiEvent low[] = {{0, sonare::midi::make_midi1_poly_pressure(0, 0, 1, 64)}};
  fx.process(low, 1, &out);
  REQUIRE(out.size == 1);
  REQUIRE(out.events[0].ump.note_number() == 0);
  REQUIRE(out.events[0].ump.data2_7bit() == 64);
}

TEST_CASE("MidiFx quantize snaps render frames to grid", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  QuantizeConfig q;
  q.enabled = true;
  q.grid_frames = 100;
  q.strength = 1.0f;
  fx.set_quantize(q);

  std::vector<MidiEvent> in = {note_on(0, 60, 100), note_on(140, 61, 100), note_on(149, 62, 100),
                               note_on(151, 63, 100)};
  MidiFxBuffer out;
  fx.process(in.data(), in.size(), &out);

  REQUIRE(out.size == 4);
  REQUIRE(out.events[0].render_frame == 0);
  REQUIRE(out.events[1].render_frame == 100);  // 140 -> nearest 100
  REQUIRE(out.events[2].render_frame == 100);  // 149 -> nearest 100
  REQUIRE(out.events[3].render_frame == 200);  // 151 -> nearest 200

  // Half strength moves only halfway.
  q.strength = 0.5f;
  fx.set_quantize(q);
  std::vector<MidiEvent> half = {note_on(140, 60, 100)};  // snap target 100, delta -40
  fx.process(half.data(), half.size(), &out);
  REQUIRE(out.events[0].render_frame == 120);  // 140 + (-40 * 0.5)
}

TEST_CASE("MidiFx quantize leaves controller events in place", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  QuantizeConfig q;
  q.enabled = true;
  q.grid_frames = 100;
  q.strength = 1.0f;
  fx.set_quantize(q);

  std::vector<MidiEvent> in = {
      {140, sonare::midi::make_midi1_control_change(0, 0, 7, 90)},
      note_on(149, 60, 100),
      note_off(249, 60),
  };
  MidiFxBuffer out;
  fx.process(in.data(), in.size(), &out);

  REQUIRE(out.size == 3);
  bool saw_cc = false;
  for (size_t i = 0; i < out.size; ++i) {
    if (out.events[i].ump.is_note_on()) {
      REQUIRE(out.events[i].render_frame == 100);
    } else if (out.events[i].ump.is_note_off()) {
      REQUIRE(out.events[i].render_frame == 200);
    } else {
      saw_cc = true;
      REQUIRE(out.events[i].render_frame == 140);
    }
  }
  REQUIRE(saw_cc);
}

TEST_CASE("MidiFx quantize preserves short note gates instead of sorting off before on", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  QuantizeConfig q;
  q.enabled = true;
  q.grid_frames = 100;
  q.strength = 1.0f;
  fx.set_quantize(q);

  // Independently snapping both endpoints maps 10 and 20 to frame 0, where the
  // canonical same-time ordering puts note-off first and leaves a hung note.
  const MidiEvent pair[] = {note_on(10, 60, 100), note_off(20, 60)};
  MidiFxBuffer out;
  fx.process(pair, 2, &out);
  REQUIRE(out.size == 2);
  REQUIRE(out.events[0].ump.is_note_on());
  REQUIRE(out.events[0].render_frame == 0);
  REQUIRE(out.events[1].ump.is_note_off());
  REQUIRE(out.events[1].render_frame == 10);

  // The live sequencer feeds one event per process call, so pairing state must
  // persist across calls too.
  fx.reset();
  fx.set_quantize(q);
  fx.process(&pair[0], 1, &out);
  REQUIRE(out.events[0].render_frame == 0);
  fx.process(&pair[1], 1, &out);
  REQUIRE(out.events[0].ump.is_note_off());
  REQUIRE(out.events[0].render_frame == 10);
}

TEST_CASE("MidiFx quantize pairs note gates by source track", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  QuantizeConfig q;
  q.enabled = true;
  q.grid_frames = 100;
  q.strength = 1.0f;
  fx.set_quantize(q);

  // Two source tracks share the same destination, group, channel and pitch.
  // Their gates overlap, so pairing by only the MIDI address swaps the two
  // timing shifts: B's off must use B's +30 shift and A's off its +40 shift.
  const MidiEvent input[] = {
      tracked_note_on(60, 60, 100, 10),
      tracked_note_on(70, 60, 100, 20),
      tracked_note_off(90, 60, 20),
      tracked_note_off(110, 60, 10),
  };
  MidiFxBuffer out;
  fx.process(input, 4, &out);

  REQUIRE(out.size == 4);
  REQUIRE(out.events[0].source_track_id == 10);
  REQUIRE(out.events[0].ump.is_note_on());
  REQUIRE(out.events[0].render_frame == 100);
  REQUIRE(out.events[1].source_track_id == 20);
  REQUIRE(out.events[1].ump.is_note_on());
  REQUIRE(out.events[1].render_frame == 100);
  REQUIRE(out.events[2].source_track_id == 20);
  REQUIRE(out.events[2].ump.is_note_off());
  REQUIRE(out.events[2].render_frame == 120);
  REQUIRE(out.events[3].source_track_id == 10);
  REQUIRE(out.events[3].ump.is_note_off());
  REQUIRE(out.events[3].render_frame == 150);
}

TEST_CASE("MidiFx quantize can swing odd grid lines", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  QuantizeConfig q;
  q.enabled = true;
  q.grid_frames = 100;
  q.strength = 1.0f;
  q.swing = 1.0f;
  fx.set_quantize(q);

  std::vector<MidiEvent> in = {
      note_on(130, 60, 100),  // nearest swung line 1: 100 + 50 = 150
      note_on(205, 61, 100),  // even line 2 remains 200
      note_on(310, 62, 100),  // swung line 3: 300 + 50 = 350
  };
  MidiFxBuffer out;
  fx.process(in.data(), in.size(), &out);

  REQUIRE(out.size == 3);
  REQUIRE(out.events[0].render_frame == 150);
  REQUIRE(out.events[1].render_frame == 200);
  REQUIRE(out.events[2].render_frame == 350);

  q.strength = 0.5f;
  fx.set_quantize(q);
  std::vector<MidiEvent> half = {note_on(130, 60, 100)};
  fx.process(half.data(), half.size(), &out);
  REQUIRE(out.events[0].render_frame == 140);  // halfway from 130 to swung 150
}

TEST_CASE("MidiFx quantize applies repeating groove template offsets", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  QuantizeConfig q;
  q.enabled = true;
  q.grid_frames = 100;
  q.strength = 1.0f;
  q.groove_steps = 4;
  q.groove_offsets = {0.0f, 0.10f, -0.10f, 0.25f};
  fx.set_quantize(q);

  std::vector<MidiEvent> in = {
      note_on(112, 60, 100),  // line 1: 100 + 10
      note_on(188, 61, 100),  // line 2: 200 - 10
      note_on(330, 62, 100),  // line 3: 300 + 25
      note_on(405, 63, 100),  // line 4 wraps to template index 0
  };
  MidiFxBuffer out;
  fx.process(in.data(), in.size(), &out);

  REQUIRE(out.size == 4);
  REQUIRE(out.events[0].render_frame == 110);
  REQUIRE(out.events[1].render_frame == 190);
  REQUIRE(out.events[2].render_frame == 325);
  REQUIRE(out.events[3].render_frame == 400);
}

TEST_CASE("MidiFx quantize clamps excessive groove template offsets", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  QuantizeConfig q;
  q.enabled = true;
  q.grid_frames = 100;
  q.strength = 1.0f;
  q.groove_steps = 1;
  q.groove_offsets = {10.0f};
  fx.set_quantize(q);

  std::vector<MidiEvent> in = {note_on(190, 60, 100)};
  MidiFxBuffer out;
  fx.process(in.data(), in.size(), &out);

  REQUIRE(out.size == 1);
  REQUIRE(out.events[0].render_frame == 200);
}

TEST_CASE("MidiFx velocity curve maps velocity", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  VelocityCurveConfig v;
  v.enabled = true;
  v.scale = 0.5f;
  v.offset = 0.0f;
  v.gamma = 1.0f;
  fx.set_velocity_curve(v);

  std::vector<MidiEvent> in = {note_on(0, 60, 100)};
  MidiFxBuffer out;
  fx.process(in.data(), in.size(), &out);
  REQUIRE(out.size == 1);
  REQUIRE(midi1_velocity7(out.events[0].ump) == 50);

  // A note-on never falls below velocity 1 even with zero scale.
  v.scale = 0.0f;
  v.offset = 0.0f;
  fx.set_velocity_curve(v);
  fx.process(in.data(), in.size(), &out);
  REQUIRE(midi1_velocity7(out.events[0].ump) == 1);
}

TEST_CASE("MidiFx chord expands a single note into multiple notes", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  ChordConfig c;
  c.enabled = true;
  c.count = 3;
  c.intervals = {0, 4, 7};  // major triad
  fx.set_chord(c);

  std::vector<MidiEvent> in = {note_on(0, 60, 100), note_off(48, 60)};
  MidiFxBuffer out;
  fx.process(in.data(), in.size(), &out);

  REQUIRE(out.size == 6);  // 3 note-ons + 3 note-offs
  REQUIRE(out.events[0].ump.note_number() == 60);
  REQUIRE(out.events[1].ump.note_number() == 64);
  REQUIRE(out.events[2].ump.note_number() == 67);
  REQUIRE(out.events[0].ump.is_note_on());
  REQUIRE(out.events[3].ump.note_number() == 60);
  REQUIRE(out.events[3].ump.is_note_off());
}

TEST_CASE("MidiFx handles MIDI 2.0 note events without down-converting", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  TransposeConfig t;
  t.enabled = true;
  t.semitones = 12;
  fx.set_transpose(t);
  VelocityCurveConfig v;
  v.enabled = true;
  v.scale = 0.5f;
  v.gamma = 1.0f;
  fx.set_velocity_curve(v);
  ChordConfig c;
  c.enabled = true;
  c.count = 2;
  c.intervals = {0, 7};
  fx.set_chord(c);

  const MidiEvent in[] = {{10, sonare::midi::make_midi2_note_on(1, 3, 60, 0x8000u)},
                          {20, sonare::midi::make_midi2_note_off(1, 3, 60, 0)}};
  MidiFxBuffer out;
  fx.process(in, 2, &out);

  REQUIRE(out.size == 4);
  REQUIRE(out.events[0].ump.message_type() == sonare::midi::UmpMessageType::kMidi2ChannelVoice);
  REQUIRE(out.events[0].ump.channel() == 3);
  REQUIRE(out.events[0].ump.note_number() == 72);
  // Velocity is shaped in the full 16-bit domain: 0x8000 (32768) scaled by 0.5
  // is 16384, with no lossy 7-bit round-trip (which would have collapsed the
  // input to scale_velocity_16_to_7(0x8000)=64, halved to 32, then re-expanded).
  REQUIRE(static_cast<uint16_t>(out.events[0].ump.words[1] >> 16u) == 16384);
  REQUIRE(out.events[1].ump.note_number() == 79);
  REQUIRE(out.events[2].ump.message_type() == sonare::midi::UmpMessageType::kMidi2ChannelVoice);
  REQUIRE(out.events[2].ump.is_note_off());
  REQUIRE(out.events[2].ump.note_number() == 72);
  REQUIRE(out.events[3].ump.note_number() == 79);
}

TEST_CASE("MidiFx humanize preserves MIDI 2.0 velocity resolution", "[midi]") {
  // Two note-ons whose 16-bit velocities differ by less than one 7-bit step
  // (0x4000 and 0x4100 both map to 7-bit 32 via v16 >> 9). Humanized in
  // separate single-note passes they share ordinal 0 and therefore the same
  // deterministic jitter. If humanize collapsed the velocity to 7 bits the two
  // outputs would be identical; in the full 16-bit domain they keep their exact
  // 0x100 (256) separation.
  HumanizeConfig h;
  h.enabled = true;
  h.seed = 12345u;
  h.timing_frames = 0;
  h.velocity_amount = 5;

  auto humanized_velocity = [&](uint16_t base_velocity16) {
    MidiFxChain fx;
    fx.prepare();
    fx.set_humanize(h);
    const MidiEvent in[] = {{10, sonare::midi::make_midi2_note_on(1, 3, 60, base_velocity16)}};
    MidiFxBuffer out;
    fx.process(in, 1, &out);
    REQUIRE(out.size == 1);
    REQUIRE(out.events[0].ump.message_type() == sonare::midi::UmpMessageType::kMidi2ChannelVoice);
    REQUIRE(out.events[0].ump.is_note_on());
    return static_cast<int>(static_cast<uint16_t>(out.events[0].ump.words[1] >> 16u));
  };

  const int low = humanized_velocity(0x4000u);
  const int high = humanized_velocity(0x4100u);
  REQUIRE(high - low == 0x100);
}

TEST_CASE("MidiFx maps MIDI 2.0 per-note controller notes without changing controller value",
          "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  TransposeConfig t;
  t.enabled = true;
  t.semitones = 12;
  fx.set_transpose(t);
  ChordConfig c;
  c.enabled = true;
  c.count = 2;
  c.intervals = {0, 7};
  fx.set_chord(c);

  const MidiEvent in[] = {
      {10, sonare::midi::make_midi2_per_note_controller(1, 3, 60, 1, 0x12345678u)},
      {20, sonare::midi::make_midi2_assignable_per_note_controller(1, 3, 61, 9, 0x87654321u)},
  };
  MidiFxBuffer out;
  fx.process(in, 2, &out);

  REQUIRE(out.size == 4);
  REQUIRE(out.events[0].ump.status_nibble() ==
          static_cast<uint8_t>(sonare::midi::UmpStatus::kRegisteredPerNoteController));
  REQUIRE(out.events[0].ump.channel() == 3);
  REQUIRE(out.events[0].ump.note_number() == 72);
  REQUIRE(static_cast<uint8_t>(out.events[0].ump.words[0] & 0xFFu) == 1);
  REQUIRE(out.events[0].ump.words[1] == 0x12345678u);
  REQUIRE(out.events[1].ump.note_number() == 79);
  REQUIRE(out.events[1].ump.words[1] == 0x12345678u);

  REQUIRE(out.events[2].ump.status_nibble() ==
          static_cast<uint8_t>(sonare::midi::UmpStatus::kAssignablePerNoteController));
  REQUIRE(out.events[2].ump.note_number() == 73);
  REQUIRE(static_cast<uint8_t>(out.events[2].ump.words[0] & 0xFFu) == 9);
  REQUIRE(out.events[2].ump.words[1] == 0x87654321u);
  REQUIRE(out.events[3].ump.note_number() == 80);
  REQUIRE(out.events[3].ump.words[1] == 0x87654321u);
}

TEST_CASE("MidiFx transposes and chords MIDI 2.0 note-addressed bend and management",
          "[midi][midi2]") {
  MidiFxChain fx;
  fx.prepare();

  TransposeConfig transpose;
  transpose.enabled = true;
  transpose.semitones = 5;
  fx.set_transpose(transpose);

  ChordConfig chord;
  chord.enabled = true;
  chord.count = 2;
  chord.intervals = {0, 7};
  fx.set_chord(chord);

  const MidiEvent input[] = {
      {10, sonare::midi::make_midi2_per_note_pitch_bend(3, 11, 60, 0xC0FF1234u)},
      {20, sonare::midi::make_midi2_per_note_management(3, 11, 60, true, true)},
  };
  MidiFxBuffer out;
  fx.process(input, 2, &out);

  REQUIRE(out.size == 4);
  const uint8_t expected_notes[] = {65, 72, 65, 72};
  for (size_t i = 0; i < out.size; ++i) {
    REQUIRE(out.events[i].ump.message_type() == sonare::midi::UmpMessageType::kMidi2ChannelVoice);
    REQUIRE(out.events[i].ump.group == 3);
    REQUIRE(out.events[i].ump.channel() == 11);
    REQUIRE(out.events[i].ump.note_number() == expected_notes[i]);
    REQUIRE(out.events[i].render_frame == input[i / 2].render_frame);
  }

  // Fan-out rewrites only the addressed note. Bend data and management flags
  // are payload, and must remain byte-identical on every generated message.
  REQUIRE(out.events[0].ump.status_nibble() ==
          static_cast<uint8_t>(sonare::midi::UmpStatus::kPerNotePitchBend));
  REQUIRE(out.events[1].ump.status_nibble() ==
          static_cast<uint8_t>(sonare::midi::UmpStatus::kPerNotePitchBend));
  REQUIRE(out.events[0].ump.words[1] == 0xC0FF1234u);
  REQUIRE(out.events[1].ump.words[1] == 0xC0FF1234u);

  REQUIRE(out.events[2].ump.status_nibble() ==
          static_cast<uint8_t>(sonare::midi::UmpStatus::kPerNoteManagement));
  REQUIRE(out.events[3].ump.status_nibble() ==
          static_cast<uint8_t>(sonare::midi::UmpStatus::kPerNoteManagement));
  REQUIRE((out.events[2].ump.words[0] & 0xFFu) == 0x03u);
  REQUIRE((out.events[3].ump.words[0] & 0xFFu) == 0x03u);
  REQUIRE(out.events[2].ump.words[1] == 0u);
  REQUIRE(out.events[3].ump.words[1] == 0u);
}

TEST_CASE("MidiFx follows every transpose and chord delta in MIDI 2.0 absolute pitch",
          "[midi][midi2]") {
  constexpr uint8_t source_note = 60;
  constexpr uint16_t velocity = 0xBEEFu;
  constexpr uint16_t source_pitch_q7_9 = static_cast<uint16_t>(60u * 512u + 256u);
  constexpr uint32_t source_pitch_q7_25 = (60u << 25u) | (1u << 24u);

  MidiFxChain fx;
  fx.prepare();
  TransposeConfig transpose;
  transpose.enabled = true;
  transpose.semitones = 5;
  fx.set_transpose(transpose);
  ChordConfig chord;
  chord.enabled = true;
  chord.count = 2;
  chord.intervals = {0, 7};
  fx.set_chord(chord);

  const MidiEvent input[] = {
      {10, sonare::midi::make_midi2_note_on(2, 9, source_note, velocity, 3, source_pitch_q7_9)},
      {20, sonare::midi::make_midi2_per_note_controller(2, 9, source_note, 3, source_pitch_q7_25)},
  };
  MidiFxBuffer out;
  fx.process(input, 2, &out);

  REQUIRE(out.size == 4);
  const uint8_t expected_notes[] = {65, 72, 65, 72};
  const uint32_t expected_pitch_q7_9[] = {
      static_cast<uint32_t>(source_pitch_q7_9) + 5u * 512u,
      static_cast<uint32_t>(source_pitch_q7_9) + 12u * 512u,
  };
  const uint32_t expected_pitch_q7_25[] = {
      source_pitch_q7_25 + 5u * (1u << 25u),
      source_pitch_q7_25 + 12u * (1u << 25u),
  };

  for (size_t i = 0; i < 2; ++i) {
    const auto& note = out.events[i].ump;
    REQUIRE(note.message_type() == sonare::midi::UmpMessageType::kMidi2ChannelVoice);
    REQUIRE(note.status_nibble() == static_cast<uint8_t>(sonare::midi::UmpStatus::kNoteOn));
    REQUIRE(note.group == 2);
    REQUIRE(note.channel() == 9);
    REQUIRE(note.note_number() == expected_notes[i]);
    REQUIRE(static_cast<uint16_t>(note.words[1] >> 16u) == velocity);
    REQUIRE(sonare::midi::note_attribute_type(note) == 3);
    CHECK(sonare::midi::note_attribute_data(note) == expected_pitch_q7_9[i]);
  }
  for (size_t i = 0; i < 2; ++i) {
    const auto& controller = out.events[i + 2].ump;
    REQUIRE(controller.message_type() == sonare::midi::UmpMessageType::kMidi2ChannelVoice);
    REQUIRE(controller.status_nibble() ==
            static_cast<uint8_t>(sonare::midi::UmpStatus::kRegisteredPerNoteController));
    REQUIRE(controller.group == 2);
    REQUIRE(controller.channel() == 9);
    REQUIRE(controller.note_number() == expected_notes[i]);
    REQUIRE(static_cast<uint8_t>(controller.words[0] & 0xFFu) == 3);
    CHECK(controller.words[1] == expected_pitch_q7_25[i]);
  }
}

TEST_CASE("MidiFx follows generated arpeggiator note deltas in absolute pitch attributes",
          "[midi][midi2]") {
  constexpr uint8_t source_note = 60;
  constexpr uint16_t velocity = 0x8123u;
  constexpr uint16_t source_pitch_q7_9 = static_cast<uint16_t>(60u * 512u + 256u);

  MidiFxChain fx;
  fx.prepare();
  ArpeggiatorConfig arp;
  arp.enabled = true;
  arp.steps = 2;
  arp.intervals = {0, 12};
  arp.step_frames = 100;
  arp.gate_frames = 50;
  fx.set_arpeggiator(arp);

  const MidiEvent input[] = {
      {10, sonare::midi::make_midi2_note_on(4, 6, source_note, velocity, 3, source_pitch_q7_9)}};
  MidiFxBuffer out;
  fx.process(input, 1, &out);

  REQUIRE(out.size == 4);
  REQUIRE(out.events[0].ump.is_note_on());
  REQUIRE(out.events[0].ump.note_number() == 60);
  REQUIRE(out.events[0].render_frame == 10);
  REQUIRE(static_cast<uint16_t>(out.events[0].ump.words[1] >> 16u) == velocity);
  REQUIRE(sonare::midi::note_attribute_type(out.events[0].ump) == 3);
  REQUIRE(sonare::midi::note_attribute_data(out.events[0].ump) == source_pitch_q7_9);

  REQUIRE(out.events[1].ump.is_note_off());
  REQUIRE(out.events[1].ump.note_number() == 60);
  REQUIRE(out.events[1].render_frame == 60);

  REQUIRE(out.events[2].ump.is_note_on());
  REQUIRE(out.events[2].ump.note_number() == 72);
  REQUIRE(out.events[2].render_frame == 110);
  REQUIRE(static_cast<uint16_t>(out.events[2].ump.words[1] >> 16u) == velocity);
  REQUIRE(sonare::midi::note_attribute_type(out.events[2].ump) == 3);
  REQUIRE(sonare::midi::note_attribute_data(out.events[2].ump) ==
          static_cast<uint16_t>(source_pitch_q7_9 + 12u * 512u));

  REQUIRE(out.events[3].ump.is_note_off());
  REQUIRE(out.events[3].ump.note_number() == 72);
  REQUIRE(out.events[3].render_frame == 160);
}

TEST_CASE("MidiFx drops absolute pitch rewrites outside their MIDI 2.0 domains", "[midi][midi2]") {
  TransposeConfig transpose;
  transpose.enabled = true;

  SECTION("Q7.9 note-on attribute underflows like LayeredInstrument::retune") {
    MidiFxChain fx;
    fx.prepare();
    transpose.semitones = -1;
    fx.set_transpose(transpose);

    const MidiEvent input[] = {{0, sonare::midi::make_midi2_note_on(0, 0, 60, 0x1234u, 3, 0u)}};
    MidiFxBuffer out;
    fx.process(input, 1, &out);
    REQUIRE(out.size == 0);
  }

  SECTION("Q7.25 RPNC #3 overflows like LayeredInstrument::retune") {
    MidiFxChain fx;
    fx.prepare();
    transpose.semitones = 1;
    fx.set_transpose(transpose);

    const MidiEvent input[] = {
        {0, sonare::midi::make_midi2_per_note_controller(0, 0, 60, 3, 0xFFFFFFFFu)}};
    MidiFxBuffer out;
    fx.process(input, 1, &out);
    REQUIRE(out.size == 0);
  }
}

TEST_CASE("MidiFx preserves MIDI 2.0 channel controller forms while time shaping", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  TransposeConfig t;
  t.enabled = true;
  t.semitones = 12;
  fx.set_transpose(t);
  QuantizeConfig q;
  q.enabled = true;
  q.grid_frames = 100;
  q.strength = 1.0f;
  fx.set_quantize(q);

  const MidiEvent in[] = {
      {149, sonare::midi::make_midi2_registered_controller(1, 3, 2, 10, 0x10203040u)},
      {151, sonare::midi::make_midi2_assignable_controller(1, 3, 5, 12, 0xA0B0C0D0u)},
  };
  MidiFxBuffer out;
  fx.process(in, 2, &out);

  REQUIRE(out.size == 2);
  // Quantize moves notes only, so the controllers keep their frames.
  REQUIRE(out.events[0].render_frame == 149);
  REQUIRE(out.events[0].ump == in[0].ump);
  REQUIRE(out.events[1].render_frame == 151);
  REQUIRE(out.events[1].ump == in[1].ump);
}

TEST_CASE("MidiFx arpeggiator expands a held note into gated steps", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  ArpeggiatorConfig a;
  a.enabled = true;
  a.steps = 3;
  a.intervals = {0, 4, 7};
  a.step_frames = 100;
  a.gate_frames = 50;
  fx.set_arpeggiator(a);

  MidiEvent on = note_on(0, 60, 100);
  on.source_track_id = 4242;
  MidiEvent off = note_off(400, 60);
  off.source_track_id = 4242;
  std::vector<MidiEvent> in = {on, off};
  MidiFxBuffer out;
  fx.process(in.data(), in.size(), &out);

  // 3 steps -> 3 on/off pairs = 6 events; the source note-off is consumed.
  REQUIRE(out.size == 6);
  REQUIRE(out.events[0].render_frame == 0);
  REQUIRE(out.events[0].ump.note_number() == 60);
  REQUIRE(out.events[0].ump.is_note_on());
  REQUIRE(out.events[1].render_frame == 50);
  REQUIRE(out.events[1].ump.is_note_off());
  REQUIRE(out.events[2].render_frame == 100);
  REQUIRE(out.events[2].ump.note_number() == 64);
  REQUIRE(out.events[4].render_frame == 200);
  REQUIRE(out.events[4].ump.note_number() == 67);
  for (size_t i = 0; i < out.size; ++i) {
    REQUIRE(out.events[i].source_track_id == 4242);
  }
}

TEST_CASE("MidiFx humanize keeps each arpeggiated gate's note-on before its note-off", "[midi]") {
  // A timing range wider than the one-frame gate reproduced the prior bug:
  // independently jittered on/off events could sort into off/on order. Check a
  // seed range so the pairing contract is independent of PRNG output.
  for (uint32_t seed = 0; seed < 64; ++seed) {
    MidiFxChain fx;
    fx.prepare();
    ArpeggiatorConfig arp;
    arp.enabled = true;
    arp.steps = 1;
    arp.intervals = {0};
    arp.step_frames = 100;
    arp.gate_frames = 1;
    fx.set_arpeggiator(arp);
    HumanizeConfig humanize;
    humanize.enabled = true;
    humanize.seed = seed;
    humanize.timing_frames = 64;
    fx.set_humanize(humanize);

    const MidiEvent input[] = {note_on(100, 60, 100)};
    MidiFxBuffer out;
    fx.process(input, 1, &out);

    REQUIRE(out.size == 2);
    REQUIRE(out.events[0].ump.is_note_on());
    REQUIRE(out.events[1].ump.is_note_off());
    REQUIRE(out.events[1].render_frame - out.events[0].render_frame == 1);
  }
}

TEST_CASE("MidiFx output is render-frame ordered after chord + arpeggiator fan-out", "[midi]") {
  // Chord fan-out emits note-major (all arp steps of chord note 0, then all of
  // note 1, ...), so the per-step render frames restart from the onset for each
  // chord note -- the raw production order is NOT time-sorted. The chain must
  // stable-sort the buffer before returning so every consumer (sequencer, AU /
  // external MIDI ports) receives in-block time order with note-off before
  // note-on at the same frame, without re-sorting downstream.
  MidiFxChain fx;
  fx.prepare();
  ChordConfig c;
  c.enabled = true;
  c.count = 2;
  c.intervals = {0, 4};
  fx.set_chord(c);
  ArpeggiatorConfig a;
  a.enabled = true;
  a.steps = 2;
  a.intervals = {0, 12};
  a.step_frames = 100;
  a.gate_frames = 50;
  fx.set_arpeggiator(a);

  std::vector<MidiEvent> in = {note_on(0, 60, 100), note_off(400, 60)};
  MidiFxBuffer out;
  fx.process(in.data(), in.size(), &out);

  // 2 chord notes x 2 steps x (on+off) = 8 events.
  REQUIRE(out.size == 8);
  for (size_t i = 1; i < out.size; ++i) {
    REQUIRE(out.events[i].render_frame >= out.events[i - 1].render_frame);
    // At an identical frame, note-off must precede note-on.
    if (out.events[i].render_frame == out.events[i - 1].render_frame) {
      const bool on_before_off =
          out.events[i - 1].ump.is_note_on() && out.events[i].ump.is_note_off();
      REQUIRE_FALSE(on_before_off);
    }
  }
}

TEST_CASE("MidiFx humanize is reproducible for a fixed seed and differs across seeds", "[midi]") {
  HumanizeConfig h;
  h.enabled = true;
  h.timing_frames = 20;
  h.velocity_amount = 15;

  std::vector<MidiEvent> in;
  for (int i = 0; i < 16; ++i) {
    in.push_back(note_on(static_cast<int64_t>(i) * 100, static_cast<uint8_t>(60 + i), 90));
  }

  auto run = [&](uint32_t seed) {
    MidiFxChain fx;
    fx.prepare();
    h.seed = seed;
    fx.set_humanize(h);
    MidiFxBuffer out;
    fx.process(in.data(), in.size(), &out);
    std::vector<MidiEvent> result(out.events.begin(), out.events.begin() + out.size);
    return result;
  };

  const auto a1 = run(12345);
  const auto a2 = run(12345);
  const auto b = run(99999);

  REQUIRE(a1.size() == in.size());
  // Same seed -> identical output.
  REQUIRE(a1 == a2);
  // Different seed -> different output (at least one event differs).
  bool differs = false;
  for (size_t i = 0; i < a1.size(); ++i) {
    if (a1[i] != b[i]) {
      differs = true;
      break;
    }
  }
  REQUIRE(differs);

  // Jitter stays within configured bounds.
  for (size_t i = 0; i < a1.size(); ++i) {
    const int64_t nominal = static_cast<int64_t>(i) * 100;
    REQUIRE(a1[i].render_frame >= nominal - 20);
    REQUIRE(a1[i].render_frame <= nominal + 20);
    const int vel = midi1_velocity7(a1[i].ump);
    REQUIRE(vel >= 90 - 15);
    REQUIRE(vel <= 90 + 15);
  }
}

TEST_CASE("MidiFx overflow bumps telemetry and never grows beyond capacity", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  // Chord of the max size multiplies the event count; drive far past capacity.
  ChordConfig c;
  c.enabled = true;
  c.count = ChordConfig::kMaxChordNotes;
  for (size_t i = 0; i < ChordConfig::kMaxChordNotes; ++i) {
    c.intervals[i] = static_cast<int>(i);
  }
  fx.set_chord(c);

  // Each input note-on -> kMaxChordNotes outputs. Feed enough to exceed kCapacity.
  std::vector<MidiEvent> in;
  const size_t notes_needed = (MidiFxBuffer::kCapacity / ChordConfig::kMaxChordNotes) + 16;
  for (size_t i = 0; i < notes_needed; ++i) {
    in.push_back(note_on(static_cast<int64_t>(i), 60, 100));
  }

  MidiFxBuffer out;
  fx.process(in.data(), in.size(), &out);

  REQUIRE(out.size == MidiFxBuffer::kCapacity);  // never grew
  REQUIRE(fx.overflow_count() > 0);

  const size_t expected_total = in.size() * ChordConfig::kMaxChordNotes;
  REQUIRE(fx.overflow_count() == expected_total - MidiFxBuffer::kCapacity);
}

TEST_CASE("MidiFx process performs no heap allocation after prepare", "[midi][rt]") {
  MidiFxChain fx;
  fx.prepare();
  TransposeConfig t;
  t.enabled = true;
  t.semitones = 5;
  fx.set_transpose(t);
  VelocityCurveConfig v;
  v.enabled = true;
  v.scale = 1.1f;
  v.gamma = 0.9f;
  fx.set_velocity_curve(v);
  ChordConfig c;
  c.enabled = true;
  c.count = 3;
  c.intervals = {0, 3, 7};
  fx.set_chord(c);
  QuantizeConfig q;
  q.enabled = true;
  q.grid_frames = 64;
  q.strength = 0.8f;
  fx.set_quantize(q);
  HumanizeConfig h;
  h.enabled = true;
  h.seed = 777;
  h.timing_frames = 8;
  h.velocity_amount = 6;
  fx.set_humanize(h);

  std::vector<MidiEvent> in;
  for (int i = 0; i < 32; ++i) {
    const uint8_t note = static_cast<uint8_t>(48 + (i % 12));
    if (i % 2 == 0) {
      in.push_back(note_on(static_cast<int64_t>(i) * 16, note, 96));
    } else {
      in.push_back(note_off(static_cast<int64_t>(i) * 16, note));
    }
  }

  MidiFxBuffer out;
  // Warm-up run before arming the guard.
  fx.process(in.data(), in.size(), &out);

  AllocationGuard guard;
  fx.process(in.data(), in.size(), &out);
  REQUIRE(guard.count() == 0);
}

TEST_CASE("MidiFx MIDI 1.0 note messages round-trip byte-identically", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  TransposeConfig t;
  t.enabled = true;
  t.semitones = 0;
  fx.set_transpose(t);
  ChordConfig c;
  c.enabled = true;
  c.count = 1;
  c.intervals = {0};
  fx.set_chord(c);

  for (int vel = 1; vel < 128; ++vel) {
    const MidiEvent in[] = {
        note_on(10, 60, static_cast<uint8_t>(vel)),
        {20, sonare::midi::make_midi1_note_off(0, 0, 60, static_cast<uint8_t>(vel))},
        note_off(30, 60)};
    MidiFxBuffer out;
    fx.process(in, 3, &out);
    REQUIRE(out.size == 3);
    for (size_t i = 0; i < 3; ++i) {
      REQUIRE(out.events[i].ump.words[0] == in[i].ump.words[0]);
      REQUIRE(out.events[i].ump.words[1] == in[i].ump.words[1]);
    }
  }
}

TEST_CASE("MidiFx arpeggiator gates MIDI 1.0 and MIDI 2.0 notes off at velocity 0", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  ArpeggiatorConfig a;
  a.enabled = true;
  a.steps = 1;
  a.intervals = {0};
  a.step_frames = 100;
  fx.set_arpeggiator(a);

  const MidiEvent in1[] = {note_on(0, 60, 90)};
  MidiFxBuffer out;
  fx.process(in1, 1, &out);
  REQUIRE(out.size == 2);
  REQUIRE(out.events[1].ump.is_note_off());
  REQUIRE(out.events[1].ump.data2_7bit() == 0);

  const MidiEvent in2[] = {{0, sonare::midi::make_midi2_note_on(0, 0, 60, 0x8123u)}};
  fx.process(in2, 1, &out);
  REQUIRE(out.size == 2);
  REQUIRE(static_cast<uint16_t>(out.events[0].ump.words[1] >> 16u) == 0x8123u);
  REQUIRE(static_cast<uint16_t>(out.events[1].ump.words[1] >> 16u) == 0);
}

TEST_CASE("MidiFx MIDI 2.0 velocity keeps its low bits through a pass-through transform",
          "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  TransposeConfig t;
  t.enabled = true;
  t.semitones = 5;
  fx.set_transpose(t);

  const uint16_t velocities[] = {0x0001u, 0x01FFu, 0x8123u, 0xFFFEu, 0xFFFFu};
  for (const uint16_t v : velocities) {
    const MidiEvent in[] = {{10, sonare::midi::make_midi2_note_on(0, 0, 60, v)},
                            {20, sonare::midi::make_midi2_note_off(0, 0, 60, v)}};
    MidiFxBuffer out;
    fx.process(in, 2, &out);
    REQUIRE(out.size == 2);
    REQUIRE(out.events[0].ump.note_number() == 65);
    REQUIRE(static_cast<uint16_t>(out.events[0].ump.words[1] >> 16u) == v);
    REQUIRE(static_cast<uint16_t>(out.events[1].ump.words[1] >> 16u) == v);
  }
}

TEST_CASE("MidiFx preserves MIDI 2.0 note-off attributes while rewriting notes", "[midi][midi2]") {
  constexpr uint8_t group = 7;
  constexpr uint8_t channel = 11;
  constexpr uint8_t source_note = 60;
  constexpr uint16_t velocity = 0xBEEFu;

  auto require_note_off = [&](const MidiEvent& event, uint8_t expected_note, uint8_t attribute_type,
                              uint16_t attribute_data) {
    REQUIRE(event.ump.message_type() == sonare::midi::UmpMessageType::kMidi2ChannelVoice);
    REQUIRE(event.ump.is_note_off());
    REQUIRE(event.ump.group == group);
    REQUIRE(event.ump.channel() == channel);
    REQUIRE(event.ump.note_number() == expected_note);
    REQUIRE(static_cast<uint16_t>(event.ump.words[1] >> 16u) == velocity);
    REQUIRE(sonare::midi::note_attribute_type(event.ump) == attribute_type);
    REQUIRE(sonare::midi::note_attribute_data(event.ump) == attribute_data);
  };

  SECTION("default chain keeps zero and nonzero attributes") {
    MidiFxChain fx;
    fx.prepare();
    const MidiEvent input[] = {
        midi2_note_off_with_attribute(10, group, channel, source_note, velocity, 0, 0),
        midi2_note_off_with_attribute(20, group, channel, source_note, velocity, 1, 0x1234u),
        midi2_note_off_with_attribute(30, group, channel, source_note, velocity, 2, 0x5678u),
    };
    MidiFxBuffer out;
    fx.process(input, 3, &out);

    REQUIRE(out.size == 3);
    require_note_off(out.events[0], source_note, 0, 0);
    require_note_off(out.events[1], source_note, 1, 0x1234u);
    require_note_off(out.events[2], source_note, 2, 0x5678u);
  }

  SECTION("transpose keeps note-off attributes and note-on attributes") {
    MidiFxChain fx;
    fx.prepare();
    TransposeConfig transpose;
    transpose.enabled = true;
    transpose.semitones = 5;
    fx.set_transpose(transpose);

    const MidiEvent input[] = {
        {10, sonare::midi::make_midi2_note_on(group, channel, source_note, velocity, 2, 0x9ABCu)},
        midi2_note_off_with_attribute(20, group, channel, source_note, velocity, 1, 0x1234u),
    };
    MidiFxBuffer out;
    fx.process(input, 2, &out);

    REQUIRE(out.size == 2);
    REQUIRE(out.events[0].ump.is_note_on());
    REQUIRE(out.events[0].ump.note_number() == source_note + 5);
    REQUIRE(sonare::midi::note_attribute_type(out.events[0].ump) == 2);
    REQUIRE(sonare::midi::note_attribute_data(out.events[0].ump) == 0x9ABCu);
    require_note_off(out.events[1], source_note + 5, 1, 0x1234u);
  }

  SECTION("chord keeps note-off attributes on every generated note") {
    MidiFxChain fx;
    fx.prepare();
    ChordConfig chord;
    chord.enabled = true;
    chord.count = 2;
    chord.intervals = {0, 7};
    fx.set_chord(chord);

    const MidiEvent input[] = {
        midi2_note_off_with_attribute(10, group, channel, source_note, velocity, 1, 0x1234u),
    };
    MidiFxBuffer out;
    fx.process(input, 1, &out);

    REQUIRE(out.size == 2);
    require_note_off(out.events[0], source_note, 1, 0x1234u);
    require_note_off(out.events[1], source_note + 7, 1, 0x1234u);
  }
}

TEST_CASE("MidiFx chord fans poly pressure out to every chord note", "[midi]") {
  MidiFxChain fx;
  fx.prepare();
  ChordConfig c;
  c.enabled = true;
  c.count = 3;
  c.intervals = {0, 4, 7};
  fx.set_chord(c);

  for (const auto& pressure : {sonare::midi::make_midi1_poly_pressure(0, 0, 60, 88),
                               sonare::midi::make_midi2_poly_pressure(0, 0, 60, 0x12345678u)}) {
    std::vector<MidiEvent> in = {{10, pressure}};
    MidiFxBuffer out;
    fx.process(in.data(), in.size(), &out);
    REQUIRE(out.size == 3);
    REQUIRE(out.events[0].ump.note_number() == 60);
    REQUIRE(out.events[1].ump.note_number() == 64);
    REQUIRE(out.events[2].ump.note_number() == 67);
  }
}
