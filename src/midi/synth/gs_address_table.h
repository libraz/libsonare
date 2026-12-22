#pragma once

/// @file gs_address_table.h
/// @brief The GS address space as data: one row per address, carrying the level
///        it promises, the values it accepts and its reset default, plus the
///        SysEx frame and decode layer that walks it.
///
/// The table is the only owner of the map, so an address with no row is a
/// defect rather than a silence: a decoded byte matching nothing comes back as
/// GsParam::kUnknown and is counted instead of dropped (docs/gs.md).
///
/// Two tables, because the row count of the first is the number of promises
/// made. The main table holds defined addresses; the range table holds regions
/// the manual leaves undefined, which exist only so that a multi-byte write
/// running through them does not read as a gap.
///
/// A part, drum-map or EFX-unit number is not part of a parameter's identity —
/// it comes back on GsWrite::part — and neither is a position inside a
/// multi-byte parameter, which comes back on GsWrite::index.
///
/// RT contract: POD + pure functions, no allocation.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "midi/synth/gs_efx_tables.h"

namespace sonare::midi::synth {

/// What an address promises (docs/gs.md). Every address carries exactly one.
enum class GsLevel : uint8_t {
  kAudible,  ///< Received, held, and reflected in the audio.
  kState,    ///< Received and held, not reflected in the audio.
  kAccept,   ///< Received and discarded.
  kIgnore,   ///< Deliberately not implemented; the row carries the reason.
};

/// Every parameter the table names, written once so the enum and the names
/// reported by gs_param_name() cannot disagree.
#define SONARE_GS_PARAMS(X)   \
  X(kUnknown)                 \
  X(kUndefined)               \
  X(kSystemModeSet)           \
  X(kChannelMsgRxPort)        \
  X(kMasterTune)              \
  X(kMasterVolume)            \
  X(kMasterKeyShift)          \
  X(kMasterPan)               \
  X(kModeSet)                 \
  X(kPatchName)               \
  X(kReverbMacro)             \
  X(kReverbCharacter)         \
  X(kReverbPreLpf)            \
  X(kReverbLevel)             \
  X(kReverbTime)              \
  X(kReverbDelayFeedback)     \
  X(kReverbPredelay)          \
  X(kChorusMacro)             \
  X(kChorusPreLpf)            \
  X(kChorusLevel)             \
  X(kChorusFeedback)          \
  X(kChorusDelay)             \
  X(kChorusRate)              \
  X(kChorusDepth)             \
  X(kChorusSendToReverb)      \
  X(kChorusSendToDelay)       \
  X(kDelayMacro)              \
  X(kDelayPreLpf)             \
  X(kDelayTimeCenter)         \
  X(kDelayTimeRatioLeft)      \
  X(kDelayTimeRatioRight)     \
  X(kDelayLevelCenter)        \
  X(kDelayLevelLeft)          \
  X(kDelayLevelRight)         \
  X(kDelayLevel)              \
  X(kDelayFeedback)           \
  X(kDelaySendToReverb)       \
  X(kEqLowFreq)               \
  X(kEqLowGain)               \
  X(kEqHighFreq)              \
  X(kEqHighGain)              \
  X(kEfxType)                 \
  X(kEfxParameter)            \
  X(kEfxSendToReverb)         \
  X(kEfxSendToChorus)         \
  X(kEfxSendToDelay)          \
  X(kEfxControlSource1)       \
  X(kEfxControlDepth1)        \
  X(kEfxControlSource2)       \
  X(kEfxControlDepth2)        \
  X(kEfxSendEqSwitch)         \
  X(kPartToneNumber)          \
  X(kPartRxChannel)           \
  X(kPartRxPitchBend)         \
  X(kPartRxChannelPressure)   \
  X(kPartRxProgramChange)     \
  X(kPartRxControlChange)     \
  X(kPartRxPolyPressure)      \
  X(kPartRxNoteMessage)       \
  X(kPartRxRpn)               \
  X(kPartRxNrpn)              \
  X(kPartRxModulation)        \
  X(kPartRxVolume)            \
  X(kPartRxPanpot)            \
  X(kPartRxExpression)        \
  X(kPartRxHold1)             \
  X(kPartRxPortamento)        \
  X(kPartRxSostenuto)         \
  X(kPartRxSoft)              \
  X(kPartRxBankSelect)        \
  X(kPartRxBankSelectLsb)     \
  X(kPartMonoPoly)            \
  X(kPartAssignMode)          \
  X(kUseForRhythmPart)        \
  X(kPartKeyShift)            \
  X(kPartPitchOffsetFine)     \
  X(kPartLevel)               \
  X(kPartVelocitySenseDepth)  \
  X(kPartVelocitySenseOffset) \
  X(kPartKeyRangeLow)         \
  X(kPartKeyRangeHigh)        \
  X(kPartScaleTuning)         \
  X(kPartPanpot)              \
  X(kPartChorusSend)          \
  X(kPartReverbSend)          \
  X(kPartPitchFineTune)       \
  X(kPartDelaySend)           \
  X(kPartToneModify)          \
  X(kPartModDest)             \
  X(kPartCtrlSourceNumber)    \
  X(kPartCtrlPitch)           \
  X(kPartCtrlTvfCutoff)       \
  X(kPartCtrlAmplitude)       \
  X(kPartCtrlLfo1Rate)        \
  X(kPartCtrlLfo1PitchDepth)  \
  X(kPartCtrlLfo1TvfDepth)    \
  X(kPartCtrlLfo1TvaDepth)    \
  X(kPartBendDest)            \
  X(kPartBendPitchControl)    \
  X(kPartCafDest)             \
  X(kPartPafDest)             \
  X(kPartCc1Dest)             \
  X(kPartCc2Dest)             \
  X(kPartToneMapNumber)       \
  X(kPartToneMap0Number)      \
  X(kPartEqSwitch)            \
  X(kPartOutputAssign)        \
  X(kPartEfxAssign)           \
  X(kUserInstrumentBlock)     \
  X(kUserDrumSetName)         \
  X(kUserDrumPlayNote)        \
  X(kUserDrumLevel)           \
  X(kUserDrumAssignGroup)     \
  X(kUserDrumPanpot)          \
  X(kUserDrumReverbSend)      \
  X(kUserDrumChorusSend)      \
  X(kUserDrumRxNoteOff)       \
  X(kUserDrumRxNoteOn)        \
  X(kUserDrumDelaySend)       \
  X(kUserDrumSourceMap)       \
  X(kUserDrumSourceProgram)   \
  X(kUserDrumSourceNote)      \
  X(kUserEffectBlock)         \
  X(kUserPatchBlock)          \
  X(kDrumMapName)             \
  X(kDrumPlayNote)            \
  X(kDrumLevel)               \
  X(kDrumAssignGroup)         \
  X(kDrumPanpot)              \
  X(kDrumReverbSend)          \
  X(kDrumChorusSend)          \
  X(kDrumRxNoteOff)           \
  X(kDrumRxNoteOn)            \
  X(kDrumDelaySend)           \
  X(kOppositeGroupBlock)      \
  X(kDisplayText)             \
  X(kDisplayDotData)          \
  X(kDisplayPage)             \
  X(kDisplayTime)

/// The parameter a decoded byte addresses. kUnknown means no table row claimed
/// the address; kUndefined means a range-table row did (an address the manual
/// leaves without a definition).
enum class GsParam : uint16_t {
#define SONARE_GS_PARAM_ENUMERATOR(name) name,
  SONARE_GS_PARAMS(SONARE_GS_PARAM_ENUMERATOR)
#undef SONARE_GS_PARAM_ENUMERATOR
};

/// The enumerator name of @p param, for coverage reports and test diagnostics.
const char* gs_param_name(GsParam param) noexcept;

/// One defined address (or one run of them). Addresses are the 24-bit GS
/// address packed as (hi << 16) | (mid << 8) | lo.
struct GsAddressEntry {
  /// Base address, with every variable nibble zeroed.
  uint32_t addr;
  /// The variable nibbles: part or EFX unit (0x000F00), drum map (0x00F000),
  /// drum note (0x00007F). Zero for a fixed address.
  uint32_t mask;
  GsParam param;
  GsLevel level;
  /// Consecutive addresses the row owns: one parameter spread over `size`
  /// bytes (MASTER TUNE) or `size` one-byte parameters of the same kind (EFX
  /// PARAMETER 1-20). GsWrite::index tells them apart either way.
  uint8_t size;
  /// Accepted value range, inclusive. A value outside it is ignored, never
  /// clamped (gs_value_in_range).
  uint8_t lo, hi;
  /// Reset default at the row's BASE address — first byte, every variable nibble
  /// zero. A multi-byte row whose bytes do not share one default (MASTER TUNE,
  /// `00 04 00 00`) carries only that first byte here; the rest belongs to the
  /// reset implementation. A row whose instances reset differently is not a byte
  /// at all: ask gs_reset_default, which agrees with this field by construction.
  uint8_t def;
  /// Required for kIgnore and kAccept, nullptr otherwise — an exclusion without
  /// a reason is not allowed.
  const char* why;
};

// A bound rather than an equality: the pointer is 4 bytes on wasm32 and 8 on a
// 64-bit host. The table grows towards the whole address space, so a field
// added here costs its own width once per row.
static_assert(sizeof(GsAddressEntry) <= 24, "GsAddressEntry grew");

/// A region the manual leaves undefined. Always kAccept and GsParam::kUndefined:
/// these rows keep the unknown counter meaningful, they are not promises.
struct GsAddressRange {
  uint32_t lo_addr;
  uint32_t hi_addr;
  /// Variable nibbles, as on GsAddressEntry. A gap inside a per-part block is
  /// one gap in sixteen places, and without this it would be a row per part.
  uint32_t mask;
  const char* why;
};

/// The defined addresses. Ascending by address; the row count is the number of
/// addresses the implementation has taken a position on.
inline constexpr std::array<GsAddressEntry, 178> kGsAddressTable = {{
    // System (00 00 xx / 00 01 xx).
    // SC-8850 takes 00 only and treats it as a GS reset: it has no Mode-2, so
    // the SC-88Pro's 01 falls outside the accepted range (docs/gs.md).
    {0x00007F, 0, GsParam::kSystemModeSet, GsLevel::kAudible, 1, 0x00, 0x00, 0x00, nullptr},
    // Sixty-four blocks over four ports, one row per port because the power-on
    // default is the port's own number. The SC-88Pro's thirty-two over two ports
    // is the other machine's, and the SC-8850's map is what this table follows.
    {0x000100, 0x00000F, GsParam::kChannelMsgRxPort, GsLevel::kIgnore, 1, 0x00, 0x03, 0x00,
     "libsonare receives one port, so a channel has no other port to be assigned to"},
    {0x000110, 0x00000F, GsParam::kChannelMsgRxPort, GsLevel::kIgnore, 1, 0x00, 0x03, 0x01,
     "libsonare receives one port, so a channel has no other port to be assigned to"},
    {0x000120, 0x00000F, GsParam::kChannelMsgRxPort, GsLevel::kIgnore, 1, 0x00, 0x03, 0x02,
     "libsonare receives one port, so a channel has no other port to be assigned to"},
    {0x000130, 0x00000F, GsParam::kChannelMsgRxPort, GsLevel::kIgnore, 1, 0x00, 0x03, 0x03,
     "libsonare receives one port, so a channel has no other port to be assigned to"},

    // User instruments (20 bn pp): two banks of stored tone edits, selected as
    // GS variations 64 and 65. Both machines define it, so this is a gap in what
    // libsonare implements rather than a model difference. One row over the
    // block for the same reason 50 ** ** takes one: the statement is that a
    // whole layer is absent.
    {0x200000, 0x007F00, GsParam::kUserInstrumentBlock, GsLevel::kIgnore, 128, 0x00, 0x7F, 0x00,
     "a program selects a bank preset or the model floor directly, so there is no stored tone for "
     "an edit to sit on"},

    // User drum sets (21 dn rr): two kits a file builds note by note and a
    // rhythm part selects with program 64 or 65. d is the set, n the parameter,
    // rr the note. Nibbles 1-9 repeat the drum setup block at 41 mn rr; A, B and
    // C are this block's own and say where each note's sound comes from — the
    // tone map, the rhythm program, and the note within that kit.
    {0x210000, 0x00F000, GsParam::kUserDrumSetName, GsLevel::kAccept, 12, 0x20, 0x7F, 0x20,
     "a display string, and a renderer has nothing to display it on"},
    // Nibbles 1-9, parameter for parameter the drum setup block's, and carrying
    // its levels and its defaults for the same reasons: each holds the value
    // that changes nothing, and PLAY NOTE NUMBER has no such value so its def is
    // a placeholder behind a flag.
    {0x210100, 0x00F07F, GsParam::kUserDrumPlayNote, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    {0x210200, 0x00F07F, GsParam::kUserDrumLevel, GsLevel::kAudible, 1, 0x00, 0x7F, 0x7F, nullptr},
    {0x210300, 0x00F07F, GsParam::kUserDrumAssignGroup, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    {0x210400, 0x00F07F, GsParam::kUserDrumPanpot, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40, nullptr},
    {0x210500, 0x00F07F, GsParam::kUserDrumReverbSend, GsLevel::kAudible, 1, 0x00, 0x7F, 0x7F,
     nullptr},
    {0x210600, 0x00F07F, GsParam::kUserDrumChorusSend, GsLevel::kAudible, 1, 0x00, 0x7F, 0x7F,
     nullptr},
    {0x210700, 0x00F07F, GsParam::kUserDrumRxNoteOff, GsLevel::kAccept, 1, 0x00, 0x01, 0x01,
     "the SoundFont and model banks differ on what an unwritten value means, so a written one "
     "would mean two things"},
    {0x210800, 0x00F07F, GsParam::kUserDrumRxNoteOn, GsLevel::kAudible, 1, 0x00, 0x01, 0x01,
     nullptr},
    {0x210900, 0x00F07F, GsParam::kUserDrumDelaySend, GsLevel::kAudible, 1, 0x00, 0x7F, 0x7F,
     nullptr},
    // The map narrows which generation the source program may come from, and
    // every kit kGsDrumKits voices is reachable without it, so a written map can
    // only take a kit away. It is held nowhere for that reason. It numbers the
    // generations from one, as TONE MAP-0 NUMBER does: a measured unit refuses 00
    // and takes 04, over 448 addresses.
    {0x210A00, 0x00F07F, GsParam::kUserDrumSourceMap, GsLevel::kAccept, 1, 0x01, 0x04, 0x01,
     "the source program reaches every kit on its own; the map can only narrow that to one "
     "generation"},
    {0x210B00, 0x00F07F, GsParam::kUserDrumSourceProgram, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    // The identity source note is the address's own, which one def byte cannot
    // carry; 00 stands in and the flag is what an unwritten note reads, as for
    // PLAY NOTE NUMBER at 41 m1 rr.
    {0x210C00, 0x00F07F, GsParam::kUserDrumSourceNote, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},

    // The SC-88Pro's stored patches and effect types (22 ** ** - 27 ** **).
    // Sixty-four user effect types, and sixteen user patches whose two patch
    // parts each carry a full part parameter set: 2a in the map is the first
    // half of one (a = 4 for PART1, 6 for PART2) and 2b the second (b = 5, 7).
    // The SC-8850 dropped the whole region, so this is where "the SC-8850 is the
    // superset" stops holding and an SC-88Pro file is the only thing that
    // reaches it (docs/gs.md). One row per block, as 50 ** ** takes one.
    {0x220000, 0x007F00, GsParam::kUserEffectBlock, GsLevel::kIgnore, 128, 0x00, 0x7F, 0x00,
     "a stored effect type is a panel memory, and a renderer realises a chain from the type and "
     "parameters the file sends"},
    {0x230000, 0x007F00, GsParam::kUserPatchBlock, GsLevel::kIgnore, 128, 0x00, 0x7F, 0x00,
     "the common half of a stored patch; a renderer has no panel memory to recall one from"},
    {0x240000, 0x007F00, GsParam::kUserPatchBlock, GsLevel::kIgnore, 128, 0x00, 0x7F, 0x00,
     "a stored patch's PART1, first half; a renderer has no panel memory to recall one from"},
    {0x250000, 0x007F00, GsParam::kUserPatchBlock, GsLevel::kIgnore, 128, 0x00, 0x7F, 0x00,
     "a stored patch's PART1, second half; a renderer has no panel memory to recall one from"},
    {0x260000, 0x007F00, GsParam::kUserPatchBlock, GsLevel::kIgnore, 128, 0x00, 0x7F, 0x00,
     "a stored patch's PART2, first half; a renderer has no panel memory to recall one from"},
    {0x270000, 0x007F00, GsParam::kUserPatchBlock, GsLevel::kIgnore, 128, 0x00, 0x7F, 0x00,
     "a stored patch's PART2, second half; a renderer has no panel memory to recall one from"},

    // System parameters (40 00 xx).
    // MASTER TUNE is four nibbles making one 0018-07E8 word; the row bounds the
    // per-byte nibble, the aggregate range belongs to the consumer.
    {0x400000, 0, GsParam::kMasterTune, GsLevel::kAudible, 4, 0x00, 0x0F, 0x00, nullptr},
    {0x400004, 0, GsParam::kMasterVolume, GsLevel::kAudible, 1, 0x00, 0x7F, 0x7F, nullptr},
    {0x400005, 0, GsParam::kMasterKeyShift, GsLevel::kAudible, 1, 0x28, 0x58, 0x40, nullptr},
    // 00 is out of range here: master pan has no random value, unlike a part's.
    {0x400006, 0, GsParam::kMasterPan, GsLevel::kAudible, 1, 0x01, 0x7F, 0x40, nullptr},
    {0x40007F, 0, GsParam::kModeSet, GsLevel::kAudible, 1, 0x00, 0x00, 0x00, nullptr},

    // Patch common (40 01 xx). PATCH NAME is one 16-byte ASCII field; the row
    // bounds a character and the index says which one.
    {0x400100, 0, GsParam::kPatchName, GsLevel::kAccept, 16, 0x20, 0x7F, 0x20,
     "a display string, and a renderer has nothing to display it on"},

    // Reverb (40 01 30-37). The defaults are the Hall 2 macro, so they and
    // kGsReverbMacros[4] in gs_system_effects.h say the same thing.
    //
    // kState from here to 40 01 5A marks a byte GsSystemEffects holds and the
    // effect bus never asks for under the default macro: a parameter outside the
    // fields the bus reads reaches the struct and stops. Raising one to kAudible
    // means giving the engine the control, not editing the row.
    {0x400130, 0, GsParam::kReverbMacro, GsLevel::kAudible, 1, 0x00, 0x07, 0x04, nullptr},
    {0x400131, 0, GsParam::kReverbCharacter, GsLevel::kAudible, 1, 0x00, 0x07, 0x04, nullptr},
    {0x400132, 0, GsParam::kReverbPreLpf, GsLevel::kState, 1, 0x00, 0x07, 0x00, nullptr},
    {0x400133, 0, GsParam::kReverbLevel, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40, nullptr},
    {0x400134, 0, GsParam::kReverbTime, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40, nullptr},
    // Delay feedback and predelay are read only by the delay characters (6 and 7),
    // so under the default Hall 2 macro neither moves the audio.
    {0x400135, 0, GsParam::kReverbDelayFeedback, GsLevel::kState, 1, 0x00, 0x7F, 0x00, nullptr},
    {0x400137, 0, GsParam::kReverbPredelay, GsLevel::kState, 1, 0x00, 0x7F, 0x00, nullptr},

    // Chorus (40 01 38-40). The defaults are the Chorus 3 macro.
    {0x400138, 0, GsParam::kChorusMacro, GsLevel::kAudible, 1, 0x00, 0x07, 0x02, nullptr},
    {0x400139, 0, GsParam::kChorusPreLpf, GsLevel::kState, 1, 0x00, 0x07, 0x00, nullptr},
    {0x40013A, 0, GsParam::kChorusLevel, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40, nullptr},
    {0x40013B, 0, GsParam::kChorusFeedback, GsLevel::kState, 1, 0x00, 0x7F, 0x08, nullptr},
    {0x40013C, 0, GsParam::kChorusDelay, GsLevel::kAudible, 1, 0x00, 0x7F, 0x50, nullptr},
    {0x40013D, 0, GsParam::kChorusRate, GsLevel::kAudible, 1, 0x00, 0x7F, 0x03, nullptr},
    {0x40013E, 0, GsParam::kChorusDepth, GsLevel::kAudible, 1, 0x00, 0x7F, 0x13, nullptr},
    // The unit-to-unit sends: the bus runs reverb, chorus and delay in parallel
    // off the part sends and does not feed one from another.
    {0x40013F, 0, GsParam::kChorusSendToReverb, GsLevel::kState, 1, 0x00, 0x7F, 0x00, nullptr},
    {0x400140, 0, GsParam::kChorusSendToDelay, GsLevel::kState, 1, 0x00, 0x7F, 0x00, nullptr},

    // Delay (40 01 50-5A). The defaults are the Delay 1 macro.
    {0x400150, 0, GsParam::kDelayMacro, GsLevel::kAudible, 1, 0x00, 0x09, 0x00, nullptr},
    {0x400151, 0, GsParam::kDelayPreLpf, GsLevel::kState, 1, 0x00, 0x07, 0x00, nullptr},
    // 00 is out of range: the time table starts at 01 (0.1 ms).
    {0x400152, 0, GsParam::kDelayTimeCenter, GsLevel::kAudible, 1, 0x01, 0x73, 0x61, nullptr},
    // The three-tap delay is one tap here: both legs take the centre time and the
    // centre level, so the ratios and the per-leg levels have nothing to reach.
    {0x400153, 0, GsParam::kDelayTimeRatioLeft, GsLevel::kState, 1, 0x01, 0x78, 0x01, nullptr},
    {0x400154, 0, GsParam::kDelayTimeRatioRight, GsLevel::kState, 1, 0x01, 0x78, 0x01, nullptr},
    {0x400155, 0, GsParam::kDelayLevelCenter, GsLevel::kState, 1, 0x00, 0x7F, 0x7F, nullptr},
    {0x400156, 0, GsParam::kDelayLevelLeft, GsLevel::kState, 1, 0x00, 0x7F, 0x00, nullptr},
    {0x400157, 0, GsParam::kDelayLevelRight, GsLevel::kState, 1, 0x00, 0x7F, 0x00, nullptr},
    {0x400158, 0, GsParam::kDelayLevel, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40, nullptr},
    // 00-7F reads as -64..+63, so the default 50 is +16 and not the centre. The
    // signedness belongs to gs_delay_feedback_signed; the row bounds the byte.
    {0x400159, 0, GsParam::kDelayFeedback, GsLevel::kAudible, 1, 0x00, 0x7F, 0x50, nullptr},
    {0x40015A, 0, GsParam::kDelaySendToReverb, GsLevel::kState, 1, 0x00, 0x7F, 0x00, nullptr},

    // Master EQ (40 02 xx). The two FREQ addresses select one of two corners,
    // and the two GAIN addresses are 34-4C around a centred 40 (+-12 dB).
    {0x400200, 0, GsParam::kEqLowFreq, GsLevel::kAudible, 1, 0x00, 0x01, 0x00, nullptr},
    {0x400201, 0, GsParam::kEqLowGain, GsLevel::kAudible, 1, 0x34, 0x4C, 0x40, nullptr},
    {0x400202, 0, GsParam::kEqHighFreq, GsLevel::kAudible, 1, 0x00, 0x01, 0x00, nullptr},
    {0x400203, 0, GsParam::kEqHighGain, GsLevel::kAudible, 1, 0x34, 0x4C, 0x40, nullptr},

    // EFX (40 03 xx), insertion unit 0.
    {0x400300, 0, GsParam::kEfxType, GsLevel::kAudible, 2, 0x00, 0x7F, 0x00, nullptr},
    // Selecting a type loads that type's own twenty bytes, so this row's default
    // is a function of the TYPE and not of the address; `def` is defined as the
    // Thru state at the row's base slot and gs_efx_parameter_reset_default owns
    // the other sixty-four types, which the table self-check enforces.
    {0x400303, 0, GsParam::kEfxParameter, GsLevel::kAudible, 20, 0x00, 0x7F, 0x00, nullptr},
    {0x400317, 0, GsParam::kEfxSendToReverb, GsLevel::kAudible, 1, 0x00, 0x7F, 0x28, nullptr},
    {0x400318, 0, GsParam::kEfxSendToChorus, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00, nullptr},
    {0x400319, 0, GsParam::kEfxSendToDelay, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00, nullptr},
    // The two control assignments let a controller move an EFX parameter while
    // the effect runs: source 1 drives the type's `+` slot, source 2 its `#`
    // slot. Held on GsEfx; the render thread applies them each block.
    {0x40031B, 0, GsParam::kEfxControlSource1, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00, nullptr},
    {0x40031C, 0, GsParam::kEfxControlDepth1, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40, nullptr},
    {0x40031D, 0, GsParam::kEfxControlSource2, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00, nullptr},
    {0x40031E, 0, GsParam::kEfxControlDepth2, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40, nullptr},
    {0x40031F, 0, GsParam::kEfxSendEqSwitch, GsLevel::kIgnore, 1, 0x00, 0x01, 0x01,
     "one EQ stage, bypassed per part at 40 4x 20; an EFX return has no separate one to switch"},

    // Part parameters (40 1x xx).
    // Two bytes: the part's Bank Select MSB and its program — the pair CC0 and a
    // program change already write, so this is the alias set's third entry point
    // rather than a second storage location. Every corpus value is one: bank
    // MSBs of 00, 01, 08, 0A, 10, 18 and 20, and no program byte above 7F.
    {0x401000, 0x000F00, GsParam::kPartToneNumber, GsLevel::kAudible, 2, 0x00, 0x7F, 0x00, nullptr},
    // The MIDI channel the part listens to, 10 being none. Every part powers on
    // to its own, so `def` is the base address's alone and gs_reset_default owns
    // the other fifteen. Real files use it to LAYER — 34 of the 40 corpus files
    // that write it leave two parts on one channel — so a message reaches however
    // many parts claim its channel, not one.
    {0x401002, 0x000F00, GsParam::kPartRxChannel, GsLevel::kAudible, 1, 0x00, 0x10, 0x09, nullptr},
    // The sixteen receive switches, one row each rather than one row of sixteen:
    // they do not all carry the same level, and a row that folded them would have
    // to claim one for all. Each is OFF/ON and powers on ON. GsRxSwitch holds the
    // bit order, which is this address order.
    {0x401003, 0x000F00, GsParam::kPartRxPitchBend, GsLevel::kAudible, 1, 0x00, 0x01, 0x01,
     nullptr},
    {0x401004, 0x000F00, GsParam::kPartRxChannelPressure, GsLevel::kAudible, 1, 0x00, 0x01, 0x01,
     nullptr},
    {0x401005, 0x000F00, GsParam::kPartRxProgramChange, GsLevel::kAudible, 1, 0x00, 0x01, 0x01,
     nullptr},
    {0x401006, 0x000F00, GsParam::kPartRxControlChange, GsLevel::kAudible, 1, 0x00, 0x01, 0x01,
     nullptr},
    // The one switch that gates nothing, because polyphonic pressure is not
    // received at all — the same reason its controller-destination rows are
    // ACCEPT (docs/gs.md). Held rather than discarded, since it is a value whose
    // consumer does not exist yet: it becomes AUDIBLE the day per-note pressure
    // does, with nothing here to change.
    {0x401007, 0x000F00, GsParam::kPartRxPolyPressure, GsLevel::kState, 1, 0x00, 0x01, 0x01,
     nullptr},
    {0x401008, 0x000F00, GsParam::kPartRxNoteMessage, GsLevel::kAudible, 1, 0x00, 0x01, 0x01,
     nullptr},
    {0x401009, 0x000F00, GsParam::kPartRxRpn, GsLevel::kAudible, 1, 0x00, 0x01, 0x01, nullptr},
    // A GS Reset leaves this ON and a GM or GM2 System On clears it, which is the
    // one default in the block that depends on which reset arrived. `def` is the
    // GS Reset state, as every default here is.
    {0x40100A, 0x000F00, GsParam::kPartRxNrpn, GsLevel::kAudible, 1, 0x00, 0x01, 0x01, nullptr},
    {0x40100B, 0x000F00, GsParam::kPartRxModulation, GsLevel::kAudible, 1, 0x00, 0x01, 0x01,
     nullptr},
    {0x40100C, 0x000F00, GsParam::kPartRxVolume, GsLevel::kAudible, 1, 0x00, 0x01, 0x01, nullptr},
    {0x40100D, 0x000F00, GsParam::kPartRxPanpot, GsLevel::kAudible, 1, 0x00, 0x01, 0x01, nullptr},
    {0x40100E, 0x000F00, GsParam::kPartRxExpression, GsLevel::kAudible, 1, 0x00, 0x01, 0x01,
     nullptr},
    {0x40100F, 0x000F00, GsParam::kPartRxHold1, GsLevel::kAudible, 1, 0x00, 0x01, 0x01, nullptr},
    {0x401010, 0x000F00, GsParam::kPartRxPortamento, GsLevel::kAudible, 1, 0x00, 0x01, 0x01,
     nullptr},
    {0x401011, 0x000F00, GsParam::kPartRxSostenuto, GsLevel::kAudible, 1, 0x00, 0x01, 0x01,
     nullptr},
    {0x401012, 0x000F00, GsParam::kPartRxSoft, GsLevel::kAudible, 1, 0x00, 0x01, 0x01, nullptr},
    // 00 Mono / 01 Poly, and the same storage location CC126 and CC127 write.
    {0x401013, 0x000F00, GsParam::kPartMonoPoly, GsLevel::kAudible, 1, 0x00, 0x01, 0x01, nullptr},
    // 00 SINGLE / 01 LIMITED-MULTI / 02 FULL-MULTI. The default is 01 for every
    // part under the SC-8850 map; the per-part split the manual also prints
    // belongs to the SC-55 map, which is not the target.
    {0x401014, 0x000F00, GsParam::kPartAssignMode, GsLevel::kAudible, 1, 0x00, 0x02, 0x01, nullptr},
    // Part 10 powers on at 01 (drum map 1) and every other part at 00, which one
    // def cannot say; the base address is part 10's, so `def` is 01 and
    // gs_reset_default owns the melodic parts.
    {0x401015, 0x000F00, GsParam::kUseForRhythmPart, GsLevel::kAudible, 1, 0x00, 0x02, 0x01,
     nullptr},
    // PITCH KEY SHIFT is its own parameter and not RPN 00 02's alias, however
    // exactly their ranges coincide: the map annotates every alias it has and
    // annotates this one with nothing (docs/gs.md).
    {0x401016, 0x000F00, GsParam::kPartKeyShift, GsLevel::kAudible, 1, 0x28, 0x58, 0x40, nullptr},
    // Two nibbles making one 08-F8 byte centred on 80, a tenth of a Hertz a
    // step. The row bounds a nibble as MASTER TUNE's does and the aggregate
    // range belongs to the converter. Alone among the pitch parameters it shifts
    // by a fixed FREQUENCY rather than a fixed interval, so its cents are a
    // function of the note; `def` is the first byte's, the second powering on 00.
    {0x401017, 0x000F00, GsParam::kPartPitchOffsetFine, GsLevel::kAudible, 2, 0x00, 0x0F, 0x08,
     nullptr},
    // The rest of this block is the CC/SysEx/NRPN alias set (docs/gs.md): each
    // row writes the one storage location its controller already owns, so the
    // default here is the controller's own power-on value rather than a second.
    {0x401019, 0x000F00, GsParam::kPartLevel, GsLevel::kAudible, 1, 0x00, 0x7F, 0x64, nullptr},
    // The part's own velocity curve: 1A is its slope and 1B moves it. The manual
    // gives them a range and no mapping, so the curve is gs_velocity_sense's and
    // is stated in docs/gs.md rather than inferred from the row.
    {0x40101A, 0x000F00, GsParam::kPartVelocitySenseDepth, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40,
     nullptr},
    {0x40101B, 0x000F00, GsParam::kPartVelocitySenseOffset, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40,
     nullptr},
    // 00 is RANDOM on the hardware and centre here — a deliberate divergence
    // (docs/gs.md), so it stays inside the accepted range rather than becoming
    // an out-of-range value the apply layer would drop.
    {0x40101C, 0x000F00, GsParam::kPartPanpot, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40, nullptr},
    // The lowest and highest key the part receives at all. A refused key is not
    // a silent note: it takes no voice, chokes nothing and leaves the part as it
    // was, so the test precedes everything else a note-on does (docs/gs.md).
    {0x40101D, 0x000F00, GsParam::kPartKeyRangeLow, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    {0x40101E, 0x000F00, GsParam::kPartKeyRangeHigh, GsLevel::kAudible, 1, 0x00, 0x7F, 0x7F,
     nullptr},
    // CC1 / CC2 CONTROLLER NUMBER: which MIDI controller drives each of the two
    // assignable sources of the 40 2x block. Two bytes whose power-on values
    // differ (CC16 and CC17), so the row carries the first and GsWrite::index
    // tells them apart, as MASTER TUNE's does. The range stops at CC95: a
    // measured unit clamps both bytes there, and what sits above is the data-entry
    // and channel-mode block rather than anything a source could follow.
    {0x40101F, 0x000F00, GsParam::kPartCtrlSourceNumber, GsLevel::kAudible, 2, 0x00, 0x5F, 0x10,
     nullptr},
    {0x401021, 0x000F00, GsParam::kPartChorusSend, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00, nullptr},
    // The reverb send's 28 is the GS power-on 40 the reset already installs.
    {0x401022, 0x000F00, GsParam::kPartReverbSend, GsLevel::kAudible, 1, 0x00, 0x7F, 0x28, nullptr},
    // The last two receive switches, printed apart from the block at 03-12
    // because they came in with the bank-select rules rather than with the rest.
    // GsRxSwitch carries both halves in one bit order, and the first gates CC0
    // and CC32 alike while the second zeroes the LSB rather than refusing it.
    {0x401023, 0x000F00, GsParam::kPartRxBankSelect, GsLevel::kAudible, 1, 0x00, 0x01, 0x01,
     nullptr},
    {0x401024, 0x000F00, GsParam::kPartRxBankSelectLsb, GsLevel::kAudible, 1, 0x00, 0x01, 0x01,
     nullptr},
    // Two bytes making one 14-bit word centred on 40 00, which is RPN 00 01's
    // 8192. The row bounds a byte; index 0 is the MSB.
    {0x40102A, 0x000F00, GsParam::kPartPitchFineTune, GsLevel::kAudible, 2, 0x00, 0x7F, 0x40,
     nullptr},
    {0x40102C, 0x000F00, GsParam::kPartDelaySend, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00, nullptr},
    // TONE MODIFY 1-8 in one row: same range, same default, and the index is
    // which of the eight (gs_apply_tone_modify).
    {0x401030, 0x000F00, GsParam::kPartToneModify, GsLevel::kAudible, 8, 0x00, 0x7F, 0x40, nullptr},
    // Twelve bytes, one per pitch class from C, 40 in tune and one cent a step.
    // The index is the pitch class, which is also how the note reads it.
    {0x401040, 0x000F00, GsParam::kPartScaleTuning, GsLevel::kAudible, 12, 0x00, 0x7F, 0x40,
     nullptr},

    // Controller destinations (40 2x xx): six sources, each with the same eleven
    // destinations, at +00 pitch / +01 TVF cutoff / +02 amplitude / +03-06 LFO1
    // rate, pitch, TVF, TVA / +07-0A the same four for LFO2. Rows are split where
    // the range, the power-on default or the level changes, not per destination.
    //
    // A row is kAudible exactly where libsonare both routes that destination
    // and receives that source, and kAccept otherwise with a reason naming why
    // THAT row is unreadable — three groups: LFO2, polyphonic aftertouch, and
    // the bend's destinations other than pitch (docs/gs.md).
    // Modulation as a source.
    // Whole semitones above 40, the range the row already carries: the same
    // cents the bend spends, so the two add on one field.
    {0x402000, 0x000F00, GsParam::kPartCtrlPitch, GsLevel::kAudible, 1, 0x28, 0x58, 0x40, nullptr},
    // The wheel's own cutoff edit: the same 150-cents-a-step offset TONE MODIFY
    // writes at 40 1x 32, reached through the controller instead of statically,
    // so the two are one quantity and gs_cutoff_offset_cents converts both.
    {0x402001, 0x000F00, GsParam::kPartCtrlTvfCutoff, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40,
     nullptr},
    // The wheel's own level: a percentage of the part's gain, which is the same
    // storage CC7 and CC11 spend and so needs nothing new to reach.
    {0x402002, 0x000F00, GsParam::kPartCtrlAmplitude, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40,
     nullptr},
    // The wheel's own vibrato rate, on the same 25-cents-a-step LFO frequency
    // TONE MODIFY writes at 40 1x 30 — one rate reached two ways, not two.
    {0x402003, 0x000F00, GsParam::kPartCtrlLfo1Rate, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40,
     nullptr},
    {0x402004, 0x000F00, GsParam::kPartCtrlLfo1PitchDepth, GsLevel::kAudible, 1, 0x00, 0x7F, 0x0A,
     nullptr},
    // The wheel's filter wobble, on the same LFO as the three above it. A depth
    // rather than an offset: it swings the cutoff, it does not move it.
    {0x402005, 0x000F00, GsParam::kPartCtrlLfo1TvfDepth, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    // The wheel's tremolo, on the LFO 40 2x 03 retunes and 40 2x 04 detunes with:
    // one oscillator with four destinations, so the rate is heard here too.
    {0x402006, 0x000F00, GsParam::kPartCtrlLfo1TvaDepth, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    {0x402007, 0x000F00, GsParam::kPartModDest, GsLevel::kAccept, 1, 0x00, 0x7F, 0x40,
     "recognised; libsonare routes LFO1 only, so a second LFO's destinations name nothing"},
    {0x402008, 0x000F00, GsParam::kPartModDest, GsLevel::kAccept, 3, 0x00, 0x7F, 0x00,
     "recognised; libsonare routes LFO1 only, so a second LFO's destinations name nothing"},
    // Bend as a source.
    {0x402010, 0x000F00, GsParam::kPartBendPitchControl, GsLevel::kAudible, 1, 0x40, 0x58, 0x42,
     nullptr},
    {0x402011, 0x000F00, GsParam::kPartBendDest, GsLevel::kAccept, 3, 0x00, 0x7F, 0x40,
     "recognised; the bend is routed to pitch alone, so its other destinations name nothing"},
    {0x402014, 0x000F00, GsParam::kPartBendDest, GsLevel::kAccept, 3, 0x00, 0x7F, 0x00,
     "recognised; the bend is routed to pitch alone, so its other destinations name nothing"},
    {0x402017, 0x000F00, GsParam::kPartBendDest, GsLevel::kAccept, 1, 0x00, 0x7F, 0x40,
     "recognised; the bend is routed to pitch alone, so its other destinations name nothing"},
    {0x402018, 0x000F00, GsParam::kPartBendDest, GsLevel::kAccept, 3, 0x00, 0x7F, 0x00,
     "recognised; the bend is routed to pitch alone, so its other destinations name nothing"},
    // CAf as a source. The five destinations the modulation wheel reaches are
    // the five channel pressure reaches, on the same conversions and summing
    // into the same channel snapshot; the split here mirrors the block above.
    {0x402020, 0x000F00, GsParam::kPartCtrlPitch, GsLevel::kAudible, 1, 0x28, 0x58, 0x40, nullptr},
    {0x402021, 0x000F00, GsParam::kPartCtrlTvfCutoff, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40,
     nullptr},
    {0x402022, 0x000F00, GsParam::kPartCtrlAmplitude, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40,
     nullptr},
    {0x402023, 0x000F00, GsParam::kPartCtrlLfo1Rate, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40,
     nullptr},
    // The one power-on default that differs from the wheel's: aftertouch carries
    // no vibrato until a file asks for it, where the wheel carries 0A of it.
    {0x402024, 0x000F00, GsParam::kPartCtrlLfo1PitchDepth, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    {0x402025, 0x000F00, GsParam::kPartCtrlLfo1TvfDepth, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    {0x402026, 0x000F00, GsParam::kPartCtrlLfo1TvaDepth, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    {0x402027, 0x000F00, GsParam::kPartCafDest, GsLevel::kAccept, 1, 0x00, 0x7F, 0x40,
     "recognised; libsonare routes LFO1 only, so a second LFO's destinations name nothing"},
    {0x402028, 0x000F00, GsParam::kPartCafDest, GsLevel::kAccept, 3, 0x00, 0x7F, 0x00,
     "recognised; libsonare routes LFO1 only, so a second LFO's destinations name nothing"},
    // PAf as a source.
    {0x402030, 0x000F00, GsParam::kPartPafDest, GsLevel::kAccept, 1, 0x28, 0x58, 0x40,
     "recognised; polyphonic aftertouch is not received, and a per-note pressure needs per-voice "
     "state"},
    {0x402031, 0x000F00, GsParam::kPartPafDest, GsLevel::kAccept, 3, 0x00, 0x7F, 0x40,
     "recognised; polyphonic aftertouch is not received, and a per-note pressure needs per-voice "
     "state"},
    {0x402034, 0x000F00, GsParam::kPartPafDest, GsLevel::kAccept, 3, 0x00, 0x7F, 0x00,
     "recognised; polyphonic aftertouch is not received, and a per-note pressure needs per-voice "
     "state"},
    {0x402037, 0x000F00, GsParam::kPartPafDest, GsLevel::kAccept, 1, 0x00, 0x7F, 0x40,
     "recognised; polyphonic aftertouch is not received, and a per-note pressure needs per-voice "
     "state"},
    {0x402038, 0x000F00, GsParam::kPartPafDest, GsLevel::kAccept, 3, 0x00, 0x7F, 0x00,
     "recognised; polyphonic aftertouch is not received, and a per-note pressure needs per-voice "
     "state"},
    // CC1 as a source.
    {0x402040, 0x000F00, GsParam::kPartCtrlPitch, GsLevel::kAudible, 1, 0x28, 0x58, 0x40, nullptr},
    {0x402041, 0x000F00, GsParam::kPartCtrlTvfCutoff, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40,
     nullptr},
    {0x402042, 0x000F00, GsParam::kPartCtrlAmplitude, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40,
     nullptr},
    {0x402043, 0x000F00, GsParam::kPartCtrlLfo1Rate, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40,
     nullptr},
    {0x402044, 0x000F00, GsParam::kPartCtrlLfo1PitchDepth, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    {0x402045, 0x000F00, GsParam::kPartCtrlLfo1TvfDepth, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    {0x402046, 0x000F00, GsParam::kPartCtrlLfo1TvaDepth, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    {0x402047, 0x000F00, GsParam::kPartCc1Dest, GsLevel::kAccept, 1, 0x00, 0x7F, 0x40,
     "recognised; libsonare routes LFO1 only, so a second LFO's destinations name nothing"},
    {0x402048, 0x000F00, GsParam::kPartCc1Dest, GsLevel::kAccept, 3, 0x00, 0x7F, 0x00,
     "recognised; libsonare routes LFO1 only, so a second LFO's destinations name nothing"},
    // CC2 as a source.
    {0x402050, 0x000F00, GsParam::kPartCtrlPitch, GsLevel::kAudible, 1, 0x28, 0x58, 0x40, nullptr},
    {0x402051, 0x000F00, GsParam::kPartCtrlTvfCutoff, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40,
     nullptr},
    {0x402052, 0x000F00, GsParam::kPartCtrlAmplitude, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40,
     nullptr},
    {0x402053, 0x000F00, GsParam::kPartCtrlLfo1Rate, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40,
     nullptr},
    {0x402054, 0x000F00, GsParam::kPartCtrlLfo1PitchDepth, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    {0x402055, 0x000F00, GsParam::kPartCtrlLfo1TvfDepth, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    {0x402056, 0x000F00, GsParam::kPartCtrlLfo1TvaDepth, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    {0x402057, 0x000F00, GsParam::kPartCc2Dest, GsLevel::kAccept, 1, 0x00, 0x7F, 0x40,
     "recognised; libsonare routes LFO1 only, so a second LFO's destinations name nothing"},
    {0x402058, 0x000F00, GsParam::kPartCc2Dest, GsLevel::kAccept, 3, 0x00, 0x7F, 0x00,
     "recognised; libsonare routes LFO1 only, so a second LFO's destinations name nothing"},

    // Insertion units (40 3u xx) — the libsonare extension (docs/gs.md). Every
    // unit carries the same 00-1F layout the spec block at 40 03 xx does, and
    // the unit number IS the address nibble, so 40 30 xx is unit 0 and reaches
    // the same storage 40 03 xx writes. The manual gives 40 3u xx no row, which
    // is what keeps the extension unreachable from a spec-compliant file. Only
    // the rows the realiser reads are here; the control assignments and the send
    // EQ switch are the spec block's alone, since a unit does not acquire a
    // controller input by being numbered.
    {0x403000, 0x000F00, GsParam::kEfxType, GsLevel::kAudible, 2, 0x00, 0x7F, 0x00, nullptr},
    {0x403003, 0x000F00, GsParam::kEfxParameter, GsLevel::kAudible, 20, 0x00, 0x7F, 0x00, nullptr},
    {0x403017, 0x000F00, GsParam::kEfxSendToReverb, GsLevel::kAudible, 1, 0x00, 0x7F, 0x28,
     nullptr},
    {0x403018, 0x000F00, GsParam::kEfxSendToChorus, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    {0x403019, 0x000F00, GsParam::kEfxSendToDelay, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00, nullptr},

    // Tone map (40 4x 00-01): which generation of the sound set a part plays
    // from. TONE MAP NUMBER is one storage location with Bank Select LSB, which
    // a measured unit settles rather than an annotation in the map. MAP-0 NUMBER
    // says which map MAP-0 stands for and has no controller of its own. Ranges
    // are the SC-8850's.
    {0x404000, 0x000F00, GsParam::kPartToneMapNumber, GsLevel::kAudible, 1, 0x00, 0x04, 0x00,
     nullptr},
    {0x404001, 0x000F00, GsParam::kPartToneMap0Number, GsLevel::kAccept, 1, 0x01, 0x04, 0x04,
     "which map MAP-0 resolves to; libsonare reads the map a part selects and never MAP-0's own "
     "indirection"},

    // Part EQ switch (40 4x 20): whether the master EQ at 40 02 xx reaches this
    // part. Powers on ON, so a file that never writes it still gets the EQ.
    {0x404020, 0x000F00, GsParam::kPartEqSwitch, GsLevel::kAudible, 1, 0x00, 0x01, 0x01, nullptr},

    // Part output assign (40 4x 21): which output pair carries the part.
    // 00 OUTPUT-1, 01 OUTPUT-2, 02 OUTPUT-2L, 03 OUTPUT-2R. The second pair is
    // a jack rather than a signal-path decision, and it is dry: a measured unit
    // moved to 01 leaves the insertion effect and the system reverb behind
    // while a volume controller still reaches it.
    {0x404021, 0x000F00, GsParam::kPartOutputAssign, GsLevel::kIgnore, 1, 0x00, 0x03, 0x00,
     "libsonare renders one output pair, so there is no second one to route a part to"},

    // Part EFX assign (40 4x 22).
    // The manual specifies 00 BYPASS / 01 EFX; 02-10 select insertion units 1-15,
    // the libsonare extension (docs/gs.md). Narrowing hi back to 01 to restore
    // spec compliance makes the extension unreachable.
    {0x404022, 0x000F00, GsParam::kPartEfxAssign, GsLevel::kAudible, 1, 0x00, 0x10, 0x00, nullptr},

    // Drum setup (41 mn rr): the five parameters the alias table reaches from
    // the NRPNs as well (docs/gs.md). The map nibble m is zero-based here — 41
    // 0n rr is MAP1 — where 40 1x 15's VALUE is one-based, and the note is the
    // whole low byte.
    //
    // The manual gives these no power-on value: a drum set change re-initialises
    // them to what the kit specifies. So each def is the value at which the
    // parameter changes nothing, which is what an unwritten one has to mean.
    {0x410000, 0x00F000, GsParam::kDrumMapName, GsLevel::kAccept, 12, 0x20, 0x7F, 0x20,
     "a display string, and a renderer has nothing to display it on"},
    // PLAY NOTE NUMBER's identity value is the address's own note, which one def
    // byte cannot carry; 00 stands in and the flag is what an unwritten note
    // reads, as for the five rows below.
    {0x410100, 0x00F07F, GsParam::kDrumPlayNote, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00, nullptr},
    {0x410200, 0x00F07F, GsParam::kDrumLevel, GsLevel::kAudible, 1, 0x00, 0x7F, 0x7F, nullptr},
    // ASSIGN GROUP's identity is the kit's own group, so its def is a
    // placeholder for the same reason PLAY NOTE NUMBER's is. 00 is OFF, and a
    // note written to 00 is not an unwritten one.
    {0x410300, 0x00F07F, GsParam::kDrumAssignGroup, GsLevel::kAudible, 1, 0x00, 0x7F, 0x00,
     nullptr},
    // 00 is RANDOM at this address and hard left through NRPN 1C, the same split
    // 40 1x 1C and CC10 have; it stays in range and answers centre.
    {0x410400, 0x00F07F, GsParam::kDrumPanpot, GsLevel::kAudible, 1, 0x00, 0x7F, 0x40, nullptr},
    {0x410500, 0x00F07F, GsParam::kDrumReverbSend, GsLevel::kAudible, 1, 0x00, 0x7F, 0x7F, nullptr},
    {0x410600, 0x00F07F, GsParam::kDrumChorusSend, GsLevel::kAudible, 1, 0x00, 0x7F, 0x7F, nullptr},
    // RX NOTE OFF is the one drum-setup parameter the two voice banks disagree
    // about with nothing written: a sampled kit piece releases on note-off and a
    // modelled one usually plays one-shot (except timbales). A written value cannot mean
    // one thing until that is settled, so it is received and dropped.
    {0x410700, 0x00F07F, GsParam::kDrumRxNoteOff, GsLevel::kAccept, 1, 0x00, 0x01, 0x01,
     "the SoundFont and model banks differ on what an unwritten value means, so a written one "
     "would mean two things"},
    {0x410800, 0x00F07F, GsParam::kDrumRxNoteOn, GsLevel::kAudible, 1, 0x00, 0x01, 0x01, nullptr},
    {0x410900, 0x00F07F, GsParam::kDrumDelaySend, GsLevel::kAudible, 1, 0x00, 0x7F, 0x7F, nullptr},

    // The opposite group's blocks (50 ** ** / 51 ** **). An SC-88Pro address
    // reaching the other sixteen parts and their drum setup; the SC-8850 does
    // not have it, the port selecting the group instead, so 40 and 41 always
    // mean the receiving one (docs/gs.md). One row each rather than a mirror of
    // those two blocks: the statement is that a whole group is absent, and that
    // is one statement however many parameters sit inside it.
    {0x500000, 0x007F00, GsParam::kOppositeGroupBlock, GsLevel::kIgnore, 128, 0x00, 0x7F, 0x00,
     "libsonare receives one port, so there is no second group of parts to address"},
    {0x510000, 0x007F00, GsParam::kOppositeGroupBlock, GsLevel::kIgnore, 128, 0x00, 0x7F, 0x00,
     "libsonare receives one port, so there is no second group's drum setup to address"},
}};

/// The undefined regions covered so far.
inline constexpr std::array<GsAddressRange, 28> kGsUndefinedRanges = {{
    {0x400110, 0x40012F, 0,
     "no row between PATCH NAME and REVERB MACRO; the SC-55/SC-88 PARTIAL RESERVE the SC-8850 "
     "dropped arrives here"},
    {0x400136, 0x400136, 0, "no row between REVERB DELAY FEEDBACK and PREDELAY; a run crosses it"},
    {0x400141, 0x40014F, 0, "no row between the chorus block and DELAY MACRO; a run crosses it"},
    {0x40015B, 0x40017F, 0,
     "no row past DELAY SEND TO REVERB; a run from the delay block crosses it"},
    {0x400204, 0x40027F, 0, "no row past EQ HIGH GAIN; a run from the EQ block crosses it"},
    {0x400302, 0x400302, 0,
     "no row between EFX TYPE and PARAMETER 1; a run from the type crosses it"},
    {0x40031A, 0x40031A, 0, "no row between the EFX sends and CONTROL SOURCE 1; a run crosses it"},
    // Part block. The SC-8850 and SC-88Pro maps agree on 40 1x address for
    // address, so these four gaps are the manual's own and not a transcription
    // difference between the two.
    {0x401025, 0x401029, 0x000F00,
     "no row between RX BANK SELECT LSB and PITCH FINE TUNE; a run crosses it"},
    {0x40102D, 0x40102F, 0x000F00,
     "no row between DELAY SEND LEVEL and TONE MODIFY 1; a run crosses it"},
    {0x401038, 0x40103F, 0x000F00,
     "no row between TONE MODIFY 8 and SCALE TUNING C; a run crosses it"},
    {0x40104C, 0x40107F, 0x000F00,
     "no row past SCALE TUNING B; a run from the scale-tuning block crosses it"},
    // Controller-destination block. Each source owns +00-+0A and the manual
    // defines nothing between the last of its eleven and the next source.
    {0x40200B, 0x40200F, 0x000F00, "no row between the modulation and bend destinations"},
    {0x40201B, 0x40201F, 0x000F00, "no row between the bend and CAf destinations"},
    {0x40202B, 0x40202F, 0x000F00, "no row between the CAf and PAf destinations"},
    {0x40203B, 0x40203F, 0x000F00, "no row between the PAf and CC1 destinations"},
    {0x40204B, 0x40204F, 0x000F00, "no row between the CC1 and CC2 destinations"},
    {0x40205B, 0x40205F, 0x000F00, "no row past the CC2 destinations"},
    {0x402060, 0x40207F, 0x000F00, "no row past the controller-destination block"},
    // Extension insertion units (40 3u xx). The same two gaps the spec block
    // has, plus the tail the extension does not carry: an extension unit is the
    // spec block's realisable half, so a run through one crosses the rest.
    {0x403002, 0x403002, 0x000F00, "no row between the EFX TYPE bytes and PARAMETER 1"},
    {0x40301A, 0x40307F, 0x000F00,
     "no row past an extension unit's sends; the spec block's control sources and send EQ switch "
     "are its own"},
    // Tone map / EQ / EFX block. Real files write into the first of these.
    {0x404002, 0x40401F, 0x000F00, "no row between TONE MAP-0 NUMBER and the part EQ switch"},
    {0x404023, 0x40407F, 0x000F00, "no row past the part EFX assign"},
    // The drum setup block past DELAY SEND LEVEL. Neither map gives 41 mn rr a
    // parameter nibble above 9, so a long write from the block runs through
    // these. The variable nibble is the drum map rather than a part, and one
    // range covers one mid byte, so the six nibbles take six rows.
    //
    // A measured unit answers every note of nF on each map it has, holding 00.
    // That says it has storage there; it does not say what for, and the manual
    // is what these rows follow.
    {0x410A00, 0x410A7F, 0x00F000,
     "no row past DELAY SEND LEVEL; a run from the drum setup block "
     "crosses it"},
    {0x410B00, 0x410B7F, 0x00F000,
     "no row past DELAY SEND LEVEL; a run from the drum setup block "
     "crosses it"},
    {0x410C00, 0x410C7F, 0x00F000,
     "no row past DELAY SEND LEVEL; a run from the drum setup block "
     "crosses it"},
    {0x410D00, 0x410D7F, 0x00F000,
     "no row past DELAY SEND LEVEL; a run from the drum setup block "
     "crosses it"},
    {0x410E00, 0x410E7F, 0x00F000,
     "no row past DELAY SEND LEVEL; a run from the drum setup block "
     "crosses it"},
    {0x410F00, 0x410F7F, 0x00F000,
     "no row at the drum setup block's last parameter nibble, which neither map defines and a "
     "measured unit answers at every note holding 00"},
}};

// --- Frame layer ---

inline constexpr uint8_t kRolandManufacturerId = 0x41;
inline constexpr uint8_t kGsModelId = 0x42;         ///< GS.
inline constexpr uint8_t kGsDisplayModelId = 0x45;  ///< The SC-88 display.
inline constexpr uint8_t kGsCommandRq1 = 0x11;
inline constexpr uint8_t kGsCommandDt1 = 0x12;

/// A parsed Roland SysEx frame. @c data points into the caller's buffer and is
/// valid only as long as that buffer is.
struct GsFrame {
  bool valid = false;             ///< Well-formed Roland frame, checksum correct.
  uint8_t device = 0;             ///< Device ID as sent; 0x7F is broadcast.
  uint8_t model = 0;              ///< Model ID.
  uint8_t command = 0;            ///< kGsCommandDt1 / kGsCommandRq1.
  uint32_t addr = 0;              ///< 24-bit start address.
  const uint8_t* data = nullptr;  ///< First data byte.
  size_t len = 0;                 ///< Data bytes, checksum excluded.
};

/// Parses a Roland SysEx message, with or without its F0/F7 framing. Anything
/// that is not a Roland frame with a valid checksum — another manufacturer, a
/// truncated message, a data byte with its high bit set — comes back with
/// valid == false. Never crashes.
GsFrame gs_sysex_frame(const uint8_t* data, size_t size) noexcept;

/// The GS address @p n bytes past @p addr. Roland addresses carry at 0x80 per
/// byte, so a run starting at 40 01 7E reaches 40 02 00 on its third byte.
constexpr uint32_t gs_address_offset(uint32_t addr, uint32_t n) noexcept {
  const uint32_t flat =
      ((addr >> 16) & 0x7Fu) * 16384u + ((addr >> 8) & 0x7Fu) * 128u + (addr & 0x7Fu) + n;
  return (((flat / 16384u) & 0x7Fu) << 16) | (((flat / 128u) % 128u) << 8) | (flat % 128u);
}

// --- Display (model 0x45) ---

/// The SC-88 display frames, a second address space beside the GS one: same row
/// shape, keyed by the model ID. Every row is kAccept, so a display frame is
/// understood and counted nowhere as unknown, and no apply layer reads it.
inline constexpr std::array<GsAddressEntry, 8> kGsDisplayTable = {{
    {0x100000, 0x000000, GsParam::kDisplayText, GsLevel::kAccept, 32, 0x20, 0x7F, 0x20,
     "a display string, and a renderer has nothing to display it on"},
    // 10 0p 00-7F, p = 1..5: pages 1-10, 64 bytes of 16x16 dots each.
    {0x100100, 0x000000, GsParam::kDisplayDotData, GsLevel::kAccept, 128, 0x00, 0x7F, 0x00,
     "dot data for a display, and a renderer has nothing to display it on"},
    {0x100200, 0x000000, GsParam::kDisplayDotData, GsLevel::kAccept, 128, 0x00, 0x7F, 0x00,
     "dot data for a display, and a renderer has nothing to display it on"},
    {0x100300, 0x000000, GsParam::kDisplayDotData, GsLevel::kAccept, 128, 0x00, 0x7F, 0x00,
     "dot data for a display, and a renderer has nothing to display it on"},
    {0x100400, 0x000000, GsParam::kDisplayDotData, GsLevel::kAccept, 128, 0x00, 0x7F, 0x00,
     "dot data for a display, and a renderer has nothing to display it on"},
    {0x100500, 0x000000, GsParam::kDisplayDotData, GsLevel::kAccept, 128, 0x00, 0x7F, 0x00,
     "dot data for a display, and a renderer has nothing to display it on"},
    // 00 shows the level bars, 01-0A a dot page.
    {0x102000, 0x000000, GsParam::kDisplayPage, GsLevel::kAccept, 1, 0x00, 0x0A, 0x00,
     "which page a display shows, and a renderer has nothing to display it on"},
    // 00-0F is 0-7.2 s.
    {0x102001, 0x000000, GsParam::kDisplayTime, GsLevel::kAccept, 1, 0x00, 0x0F, 0x06,
     "how long a display shows a page, and a renderer has nothing to display it on"},
}};

/// The display-table row claiming @p addr, or nullptr.
const GsAddressEntry* gs_lookup_display_address(uint32_t addr) noexcept;

// --- Lookup ---

/// The table row claiming @p addr, or nullptr. detail::gs_row_claims is the
/// matching rule, usable on a row the table does not hold yet.
const GsAddressEntry* gs_lookup_address(uint32_t addr) noexcept;

/// The undefined region containing @p addr, or nullptr.
const GsAddressRange* gs_lookup_range(uint32_t addr) noexcept;

/// True when @p value is one the row accepts. Out-of-range values are ignored
/// by the apply layer, never clamped.
constexpr bool gs_value_in_range(const GsAddressEntry& entry, uint8_t value) noexcept {
  return value >= entry.lo && value <= entry.hi;
}

/// GS part-parameter block nibble -> zero-based channel: block 0 = part 10
/// (channel 9), blocks 1..9 = parts 1..9, blocks A..F = parts 11..16.
constexpr uint8_t gs_part_block_to_channel(uint8_t block) noexcept {
  if (block == 0) return 9;
  if (block <= 9) return static_cast<uint8_t>(block - 1);
  return block;
}

/// The entity the variable nibble of @p addr selects under @p mask: a zero-based
/// part for the part blocks (40 1x / 40 2x / 40 4x), the raw nibble for an EFX
/// unit (40 3u) or a drum map (41 mn), and 0 when the row has no variable
/// nibble.
constexpr uint8_t gs_address_block_index(uint32_t addr, uint32_t mask) noexcept {
  if ((mask & 0x000F00u) != 0) {
    const uint8_t nibble = static_cast<uint8_t>((addr >> 8) & 0x0Fu);
    const uint8_t block = static_cast<uint8_t>((addr >> 8) & 0xF0u);
    const bool part_block =
        ((addr >> 16) & 0x7Fu) == 0x40 && (block == 0x10 || block == 0x20 || block == 0x40);
    return part_block ? gs_part_block_to_channel(nibble) : nibble;
  }
  if ((mask & 0x00F000u) != 0) return static_cast<uint8_t>((addr >> 12) & 0x0Fu);
  return 0;
}

/// The value @p addr resets to, for a row that owns it.
///
/// Most rows reset every instance to `def`. Two do not, because their default is
/// a property of the part rather than of the parameter, and one byte cannot hold
/// sixteen answers. This function is the only place that says which — a prose
/// note on the row would be invisible to the table self-check and to the unit
/// comparison, both of which read this.
constexpr uint8_t gs_reset_default(const GsAddressEntry& entry, uint32_t addr) noexcept {
  switch (entry.param) {
    // Every part powers on listening to its own channel, which is what the block
    // index already is.
    case GsParam::kPartRxChannel:
      return gs_address_block_index(addr, entry.mask);
    // Only part 10 powers on as a rhythm part, on drum map 1.
    case GsParam::kUseForRhythmPart:
      return gs_address_block_index(addr, entry.mask) == 9 ? 1u : 0u;
    default:
      return entry.def;
  }
}

/// The EFX type a unit powers on holding: no insertion effect.
inline constexpr uint16_t kGsEfxTypeThru = 0x0000;

/// The other number the manual prints for the same effect, or @p type itself.
///
/// Rotary Multi is the only one: the chapter body calls it 03 00 and the
/// appendix table 02 0C. A table keyed by type files it under one of the two,
/// and which one differs between tables, so every such lookup has to be willing
/// to ask for the other spelling before answering that it knows nothing.
constexpr uint16_t gs_efx_alias_type(uint16_t type) noexcept {
  if (type == 0x020C) return 0x0300;
  if (type == 0x0300) return 0x020C;
  return type;
}

/// The twenty bytes @p type powers up holding, or nullptr for a type the
/// archive behind gs_efx_tables.h never measured.
constexpr const GsEfxTypeDefaults* gs_efx_type_defaults(uint16_t type) noexcept {
  for (const GsEfxTypeDefaults& entry : kGsEfxTypeDefaults) {
    if (entry.type == type) return &entry;
  }
  const uint16_t alias = gs_efx_alias_type(type);
  if (alias != type) {
    for (const GsEfxTypeDefaults& entry : kGsEfxTypeDefaults) {
      if (entry.type == alias) return &entry;
    }
  }
  return nullptr;
}

/// The value EFX PARAMETER @p slot resets to once @p type is selected.
///
/// The EFX PARAMETER row is the one whose default is a function of the TYPE
/// rather than of the address, and sixty-five types cannot fit in one byte. This
/// function is the contract; the row's `def` is defined as its answer for Thru
/// at the row's base slot, which is what the table self-check below holds it to.
/// A type with no measurement has no reset value and answers 0 — ask
/// gs_efx_type_defaults to tell that apart from a byte measured as zero.
constexpr uint8_t gs_efx_parameter_reset_default(uint16_t type, uint8_t slot) noexcept {
  const GsEfxTypeDefaults* defaults = gs_efx_type_defaults(type);
  if (defaults == nullptr || slot >= defaults->params.size()) return 0;
  return defaults->params[slot];
}

/// How many states EFX PARAMETER @p slot of @p type prints, or 0 where its page
/// prints no list of states.
constexpr int gs_efx_printed_states(uint16_t type, uint8_t slot) noexcept {
  const uint16_t alias = gs_efx_alias_type(type);
  for (const GsEfxStateList& entry : kGsEfxStateLists) {
    if ((entry.type == type || entry.type == alias) && entry.parameter == slot) {
      return entry.states;
    }
  }
  return 0;
}

/// Whether writing @p value to EFX PARAMETER @p slot of @p type is taken. A
/// value past a printed list of states is not: the slot keeps the state it was
/// in, whatever that was. Every other slot takes every value.
constexpr bool gs_efx_parameter_takes(uint16_t type, uint8_t slot, uint8_t value) noexcept {
  const int states = gs_efx_printed_states(type, slot);
  return states == 0 || static_cast<int>(value) < states;
}

/// The whole EFX PARAMETER block as it powers on — the Thru type's twenty bytes,
/// which is what the row's `def` is defined as.
constexpr std::array<uint8_t, 20> gs_efx_power_on_params() noexcept {
  std::array<uint8_t, 20> params{};
  for (size_t slot = 0; slot < params.size(); ++slot) {
    params[slot] = gs_efx_parameter_reset_default(kGsEfxTypeThru, static_cast<uint8_t>(slot));
  }
  return params;
}

// --- Decode ---

/// One decoded data byte.
struct GsWrite {
  GsParam param = GsParam::kUnknown;
  uint8_t part = 0;   ///< gs_address_block_index of the address.
  uint8_t index = 0;  ///< Drum note / block number, or the byte offset in a
                      ///< multi-byte parameter.
  uint8_t value = 0;
  uint32_t addr = 0;  ///< The address this byte landed on.
};

/// Whether @p write lands on a known row with a value inside its range. An out-of-range value is
/// ignored rather than clamped (docs/gs.md).
inline bool gs_write_in_range(const GsWrite& write) noexcept {
  const GsAddressEntry* entry = gs_lookup_address(write.addr);
  return entry != nullptr && gs_value_in_range(*entry, write.value);
}

/// Enumerates the writes @p frame carries, one per data byte, walking the main
/// table then the range table. Returns the number of writes the frame contains
/// — which may exceed @p capacity, in which case only the first @p capacity are
/// stored and the caller can see the truncation.
///
/// Only a valid DT1 frame addressed to the GS model produces writes: an RQ1
/// request and another Roland model (the display has gs_decode_display_writes) are accepted and
/// counted as neither writes nor unknowns.
///
/// @param unknown_writes  Optional counter, incremented once per data byte no
///   table row claimed. Those bytes are still emitted, as GsParam::kUnknown.
size_t gs_decode_writes(const GsFrame& frame, GsWrite* out, size_t capacity,
                        uint32_t* unknown_writes) noexcept;

/// The display-model counterpart of gs_decode_writes: a valid DT1 frame addressed
/// to kGsDisplayModelId walked over kGsDisplayTable. It shares no caller with the
/// GS decode, so a display write never reaches an apply layer.
size_t gs_decode_display_writes(const GsFrame& frame, GsWrite* out, size_t capacity,
                                uint32_t* unknown_writes) noexcept;

/// gs_sysex_frame followed by gs_decode_writes, so a caller holding a raw SysEx
/// payload does not re-derive the framing. Returns 0 for anything the frame
/// layer refuses.
size_t gs_decode_sysex(const uint8_t* data, size_t size, GsWrite* out, size_t capacity,
                       uint32_t* unknown_writes) noexcept;

/// Writes decoded per chunk by gs_for_each_sysex_write; large enough for the
/// longest single-address block while keeping the walk on the stack.
inline constexpr size_t kGsWriteChunkSize = 64;

/// Calls @p visitor on every write a validated GS DT1 payload carries, in wire
/// order, decoding fixed-size chunks so a run of any length is walked without
/// allocating. Returns true when the visitor returned true for any write, and
/// false for anything the frame layer refuses.
template <typename Visitor>
bool gs_for_each_sysex_write(const uint8_t* data, size_t size, Visitor&& visitor) noexcept {
  const GsFrame frame = gs_sysex_frame(data, size);
  if (!frame.valid || frame.model != kGsModelId || frame.command != kGsCommandDt1) return false;
  bool touched = false;
  for (size_t offset = 0; offset < frame.len; offset += kGsWriteChunkSize) {
    GsFrame chunk = frame;
    chunk.addr = gs_address_offset(frame.addr, static_cast<uint32_t>(offset));
    chunk.data = frame.data + offset;
    chunk.len = std::min(kGsWriteChunkSize, frame.len - offset);
    GsWrite writes[kGsWriteChunkSize];
    const size_t decoded =
        std::min(gs_decode_writes(chunk, writes, kGsWriteChunkSize, nullptr), kGsWriteChunkSize);
    for (size_t i = 0; i < decoded; ++i) touched = visitor(writes[i]) || touched;
  }
  return touched;
}

// --- Table self-checks ---

namespace detail {

/// Low-byte extent a row covers, as [begin, end].
constexpr uint32_t gs_row_low_begin(const GsAddressEntry& e) noexcept { return e.addr & 0xFFu; }
constexpr uint32_t gs_row_low_end(const GsAddressEntry& e) noexcept {
  return (gs_row_low_begin(e) + e.size - 1u) | (e.mask & 0xFFu);
}

/// True when @p e claims @p addr. The one matching rule, shared by the lookup
/// and the table self-checks.
constexpr bool gs_row_claims(const GsAddressEntry& e, uint32_t addr) noexcept {
  if ((addr & ~e.mask & 0xFFFF00u) != (e.addr & 0xFFFF00u)) return false;
  const uint32_t low = addr & ~e.mask & 0xFFu;
  const uint32_t begin = gs_row_low_begin(e);
  return low >= begin && low < begin + e.size;
}

constexpr bool gs_rows_overlap(const GsAddressEntry& a, const GsAddressEntry& b) noexcept {
  if (((a.addr ^ b.addr) & ~(a.mask | b.mask) & 0xFFFF00u) != 0) return false;
  return gs_row_low_begin(a) <= gs_row_low_end(b) && gs_row_low_begin(b) <= gs_row_low_end(a);
}

constexpr bool gs_table_is_consistent() noexcept {
  for (size_t i = 0; i < kGsAddressTable.size(); ++i) {
    const GsAddressEntry& e = kGsAddressTable[i];
    const bool needs_why = e.level == GsLevel::kIgnore || e.level == GsLevel::kAccept;
    const bool has_why = e.why != nullptr && e.why[0] != '\0';
    if (needs_why != has_why) return false;
    if (e.size == 0) return false;
    if ((e.mask & 0xFFu) != 0 && e.size != 1) return false;  // a masked low byte indexes itself
    if ((e.addr & e.mask) != 0) return false;                // variable nibbles are zero in addr
    if (gs_row_low_end(e) > 0x7Fu) return false;             // a row never carries past its byte
    if (e.lo > e.hi || e.def < e.lo || e.def > e.hi) return false;
    // `def` is the base address's reset value, so a row with a per-instance rule
    // still leaves one number a reader of the table can trust, and the rule and
    // the field cannot part company.
    if (gs_reset_default(e, e.addr) != e.def) return false;
    // Every instance's reset value has to be one the row would accept, or the
    // machine powers on holding a value its own range rejects.
    if ((e.mask & 0x000F00u) != 0) {
      for (uint32_t block = 0; block < 16; ++block) {
        const uint8_t reset = gs_reset_default(e, e.addr | (block << 8));
        if (reset < e.lo || reset > e.hi) return false;
      }
    }
    // The type axis, for the one row that has one. `def` is the Thru state at
    // the row's base slot, every type answers within the row's own range, and
    // the row and the defaults table agree on how many slots there are — the
    // three things a comment beside the row could not be held to.
    if (e.param == GsParam::kEfxParameter) {
      if (gs_efx_parameter_reset_default(kGsEfxTypeThru, 0) != e.def) return false;
      for (const GsEfxTypeDefaults& defaults : kGsEfxTypeDefaults) {
        if (defaults.params.size() != e.size) return false;
        // One lookup per type rather than one per slot, and holding it to
        // &defaults also refuses a duplicated type the per-slot call cannot see.
        if (gs_efx_type_defaults(defaults.type) != &defaults) return false;
        for (uint8_t slot = 0; slot < e.size; ++slot) {
          const uint8_t reset = defaults.params[slot];
          if (reset < e.lo || reset > e.hi) return false;
        }
      }
    }
    if (i > 0 && kGsAddressTable[i - 1].addr >= e.addr) return false;
    for (size_t j = 0; j < i; ++j) {
      if (gs_rows_overlap(kGsAddressTable[j], e)) return false;
    }
  }
  return true;
}

/// Concrete regions a range row stands for: one per block when its mask carries
/// a variable nibble, otherwise the row itself.
constexpr uint32_t gs_range_block_count(const GsAddressRange& r) noexcept {
  return (r.mask & 0x00FF00u) != 0 ? 16u : 1u;
}

/// How far to step that nibble. A part or EFX unit sits in the mid byte's low
/// nibble and a drum map in its high one, so a walk over a range's blocks needs
/// the shift as well as the count. The consistency check below refuses a mask
/// carrying both, which is what lets one shift answer.
constexpr uint32_t gs_range_block_shift(const GsAddressRange& r) noexcept {
  return (r.mask & 0x000F00u) != 0 ? 8u : 12u;
}

/// Whether two ranges share an address.
///
/// Both are confined to one mid byte by the caller's own check, so they can only
/// meet where their mid bytes coincide: the high byte has to match outright, and
/// each mid-byte nibble has to match unless one of the two is free to move over
/// it. Written this way rather than by expanding each mask into its sixteen
/// blocks and comparing all 256 pairs — that is the obvious form and it costs
/// the constexpr step budget, which this header has already had to be
/// restructured for once and which a growing table spends faster than anything
/// else here.
constexpr bool gs_ranges_meet(const GsAddressRange& a, const GsAddressRange& b) noexcept {
  if ((a.lo_addr & 0xFF0000u) != (b.lo_addr & 0xFF0000u)) return false;
  const uint32_t free_nibbles = (a.mask | b.mask) & 0x00FF00u;
  if (((a.lo_addr ^ b.lo_addr) & 0x00FF00u & ~free_nibbles) != 0) return false;
  return (a.lo_addr & 0xFFu) <= (b.hi_addr & 0xFFu) && (b.lo_addr & 0xFFu) <= (a.hi_addr & 0xFFu);
}

constexpr bool gs_ranges_are_consistent() noexcept {
  for (size_t i = 0; i < kGsUndefinedRanges.size(); ++i) {
    const GsAddressRange& r = kGsUndefinedRanges[i];
    if (r.why == nullptr || r.why[0] == '\0') return false;
    if (r.lo_addr > r.hi_addr) return false;
    if ((r.lo_addr & r.mask) != 0 || (r.hi_addr & r.mask) != 0) return false;
    // One mid byte per range. A range crossing one would step through low bytes
    // above 7F, which are not GS addresses, and it is what lets the walk below
    // decide a row on the block base alone. Split such a range instead.
    if ((r.lo_addr & 0xFFFF00u) != (r.hi_addr & 0xFFFF00u)) return false;
    // One variable nibble per range. Both would need two shifts in the walk
    // below, and a mask that moved over the whole mid byte would stand for the
    // block it names as well as every other, which no region here means.
    if ((r.mask & 0x000F00u) != 0 && (r.mask & 0x00F000u) != 0) return false;
    // Neither comparison below clears a masked base to compare it with an
    // unmasked one: clearing the variable nibble destroys which block the
    // address was in, and a comparison across two different masks silently
    // means something else.
    const uint32_t blocks = gs_range_block_count(r);
    const uint32_t shift = gs_range_block_shift(r);
    for (size_t j = 0; j < i; ++j) {
      if (gs_ranges_meet(r, kGsUndefinedRanges[j])) return false;
    }
    // Row-outermost, with the high byte tested once per row: no mask reaches the
    // high byte, so a row on another one cannot claim anything here, and that is
    // most rows. The innermost test is an extent intersection rather than a walk
    // over every address in the range — a row claims one contiguous run of low
    // bytes, which is the same extent model gs_rows_overlap reads, so the
    // intersection answers exactly what the walk did at a cost independent of
    // how wide the range is. That independence is the point: the constexpr step
    // budget is spent across this whole header, and a walk makes a wide range
    // cost the budget that every other check in the file also draws on.
    for (const GsAddressEntry& e : kGsAddressTable) {
      if ((r.lo_addr & 0xFF0000u) != (e.addr & 0xFF0000u)) continue;
      for (uint32_t block = 0; block < blocks; ++block) {
        const uint32_t base = r.lo_addr | (block << shift);
        if ((base & ~e.mask & 0xFFFF00u) != (e.addr & 0xFFFF00u)) continue;
        if (gs_row_low_begin(e) <= (r.hi_addr & 0xFFu) &&
            (r.lo_addr & 0xFFu) <= gs_row_low_end(e)) {
          return false;
        }
      }
    }
  }
  return true;
}

constexpr bool gs_display_table_is_consistent() noexcept {
  for (size_t i = 0; i < kGsDisplayTable.size(); ++i) {
    const GsAddressEntry& e = kGsDisplayTable[i];
    if (e.level != GsLevel::kAccept || e.why == nullptr || e.why[0] == '\0') return false;
    if (e.mask != 0 || e.size == 0 || gs_row_low_end(e) > 0x7Fu) return false;
    if (e.lo > e.hi || e.def < e.lo || e.def > e.hi) return false;
    if (i > 0 && kGsDisplayTable[i - 1].addr >= e.addr) return false;
    for (size_t j = 0; j < i; ++j) {
      if (gs_rows_overlap(kGsDisplayTable[j], e)) return false;
    }
  }
  return true;
}

}  // namespace detail

// These are evaluated out of one constexpr step budget shared by the whole
// header, so a check's cost is paid by every other check and adding rows can
// break an assertion that has nothing to do with them: the failure names a
// check and says the expression is not constant, which reads as a defect in the
// row that was added rather than as the budget it actually is. Growth is paid
// for by making a walk cheaper — the range check now intersects extents instead
// of stepping addresses — and not by a -fconstexpr-steps on the build, which
// would only move the wall.
static_assert(detail::gs_table_is_consistent(),
              "GS address table: a reason missing from a kIgnore/kAccept row or present on a row "
              "that takes none, a bad size/mask/range/default, or two rows claiming one address");
static_assert(
    detail::gs_display_table_is_consistent(),
    "GS display table: a row that is not kAccept or has no reason, a bad size/range/default, "
    "or two rows claiming one address");
static_assert(detail::gs_ranges_are_consistent(),
              "GS undefined ranges: a row without a reason, an inverted range, or a range "
              "overlapping another range or a defined address");

}  // namespace sonare::midi::synth
