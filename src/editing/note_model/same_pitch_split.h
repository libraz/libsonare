#pragma once

/// @file same_pitch_split.h
/// @brief Splits a monophonic note where the same pitch is struck again, and
///        opens the rest the player left before the new attack.
///
/// The transcriber's segmenters cut where the pitch moves or the level drops
/// through a narrow valley; a re-attack that keeps the pitch and only dips the
/// level stays inside one note. This step reads the spectral onset candidates
/// inside each note and cuts at one that shows a new attack (a level rise or a
/// change of harmonic balance) preceded by a level valley. The valley test is
/// what keeps a crescendo or a change of colour on one held tone from splitting;
/// a valley shaped like one cycle of a tremolo is not cut either.
/// The note before a cut then ends at the start of a sustained level dip before
/// the cut, when one is there.
///
/// Every window is a time quantity, so the decisions agree across input rates.
/// The step only reads samples inside the notes' spans plus fixed context.

#include <cstddef>
#include <vector>

#include "core/audio.h"
#include "editing/note_model/monophonic_onset_evidence.h"
#include "editing/note_model/note_extractor.h"
#include "editing/note_model/note_object.h"
#include "editing/pitch_editor/f0_provider.h"

namespace sonare::editing::note_model::detail {

/// @brief Notes after the split, each with the note it came from.
struct SplitNotes {
  std::vector<NoteObject> notes;
  /// For each entry of @ref notes, the index of its source in the input. Notes
  /// sharing a source are judged together by the level gate.
  std::vector<size_t> source;
};

/// @brief Splits each of @p notes at the same-pitch re-attacks @p evidence supports.
/// @details A child keeps the source's pitch (median Hz and cents), the first
///          child its onset and the last its offset; a child's level curve is
///          measured over its own frames. A child before a cut ends at the start
///          of a sustained level dip ahead of the cut when one is found, which
///          leaves a rest; otherwise it ends at the cut. No child is shorter than
///          the extractor's shortest note or the step's own edge guard.
SplitNotes split_same_pitch_reattacks(const Audio& audio, const pitch_editor::F0Track& track,
                                      const NoteExtractorConfig& extractor,
                                      const MonophonicOnsetEvidence& evidence,
                                      std::vector<NoteObject> notes);

}  // namespace sonare::editing::note_model::detail
