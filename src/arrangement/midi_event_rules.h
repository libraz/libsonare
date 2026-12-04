#pragma once

/// @file midi_event_rules.h
/// @brief The one rule a stored MIDI clip event satisfies, shared by the event setters, the
///        event getter and the project loader so a value one accepts the others accept too.
///        A channel-voice UMP (MIDI 1.0 or 2.0) carries no SysEx; a Data64 UMP carries a
///        non-empty SysEx payload, zero bits 16-23 in word0 and word1 0; any other type is
///        unrepresentable. The position lies in [0, kMaxPublicPpq].

#include <cstdint>

#include "midi/ump.h"
#include "transport/tempo_map.h"

namespace sonare::arrangement {

/// First rule a MIDI clip event breaks, in the order the rule checks them.
enum class MidiEventFault : uint8_t {
  kNone,
  kPosition,             ///< ppq outside [0, kMaxPublicPpq] or NaN.
  kSysexOnChannelVoice,  ///< A channel-voice UMP carries SysEx.
  kMissingSysex,         ///< A Data64 UMP carries no SysEx.
  kEmptySysex,           ///< A Data64 UMP's SysEx does not resolve to a non-empty payload.
  kSysexWord0Bits,       ///< A Data64 UMP has bits 16-23 of word0 set.
  kSysexWord1,           ///< A Data64 UMP has a non-zero word1.
  kUnsupportedType,      ///< Neither a channel-voice nor a Data64 UMP.
};

/// Classifies one event. @p sysex_attached is whether the event names SysEx at all (a
/// handle, or a non-NULL pointer or non-zero size); @p sysex_resolves is whether that SysEx
/// is a non-empty payload.
inline MidiEventFault midi_event_fault(double ppq, uint32_t word0, uint32_t word1,
                                       bool sysex_attached, bool sysex_resolves) noexcept {
  if (!transport::valid_public_ppq(ppq)) return MidiEventFault::kPosition;
  const auto type = static_cast<midi::UmpMessageType>((word0 >> 28u) & 0x0Fu);
  if (type == midi::UmpMessageType::kMidi1ChannelVoice ||
      type == midi::UmpMessageType::kMidi2ChannelVoice) {
    return sysex_attached ? MidiEventFault::kSysexOnChannelVoice : MidiEventFault::kNone;
  }
  if (type != midi::UmpMessageType::kData64) return MidiEventFault::kUnsupportedType;
  if (!sysex_attached) return MidiEventFault::kMissingSysex;
  if (!sysex_resolves) return MidiEventFault::kEmptySysex;
  if ((word0 & 0x00FF0000u) != 0u) return MidiEventFault::kSysexWord0Bits;
  if (word1 != 0u) return MidiEventFault::kSysexWord1;
  return MidiEventFault::kNone;
}

/// Reason a stored event breaking @p fault is refused with, after "MIDI clip <id> event <i> ";
/// nullptr for kNone.
inline const char* stored_midi_event_reason(MidiEventFault fault) noexcept {
  switch (fault) {
    case MidiEventFault::kNone:
      return nullptr;
    case MidiEventFault::kPosition:
      return "has an invalid PPQ position";
    case MidiEventFault::kSysexOnChannelVoice:
      return "has a SysEx handle on a channel-voice UMP";
    case MidiEventFault::kMissingSysex:
      return "has no stored SysEx payload handle";
    case MidiEventFault::kEmptySysex:
      return "has no non-empty stored SysEx payload";
    case MidiEventFault::kSysexWord0Bits:
    case MidiEventFault::kSysexWord1:
      return "has an unrepresentable stored SysEx UMP";
    case MidiEventFault::kUnsupportedType:
      return "has an unrepresentable stored UMP message type";
  }
  return nullptr;
}

}  // namespace sonare::arrangement
