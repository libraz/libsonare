#pragma once

/// @file note_renderer.h
/// @brief Renders edited note objects back over their source audio.
///
/// Non-destructive: only notes whose edit is non-identity are resynthesized,
/// and the source passes through everywhere else. A set whose edits are all
/// identity therefore reproduces the input bit for bit, which is the property
/// the whole editing model rests on.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/audio.h"
#include "editing/note_model/note_object.h"
#include "editing/note_model/pitch_decomposition.h"
#include "effects/time_stretch.h"

namespace sonare::editing::note_model {

struct NoteRenderConfig {
  /// Cross-fade at each edited note's edges, weighted to keep the level whether
  /// the note sits over its own source or over unrelated audio.
  float fade_ms = 5.0f;
  StretchBackend stretch_backend = StretchBackend::NativeSpectral;
  /// Where the vibrato and drift edits cut the pitch curve. Copy it from the
  /// @ref PitchDecomposition a host drew from rather than restating the cutoff.
  PitchDecompositionConfig decomposition{};
};

/// @brief Ramps @p source out over [@p begin, @p end) of @p output rather than
///        cutting it, over @p fade samples at each edge.
/// @details A note that is muted, shortened or moved away leaves that range
///          behind, and a hard cut puts a step there. The taper is the
///          quarter-cosine ramp an equal-power fade gives its outgoing side;
///          @c fade of 0 is a hard cut.
///
///          Exposed because the pitch editor vacates a span the same way and a
///          second copy of the taper would drift out of step with the one
///          note rendering uses.
void erase_span(std::vector<float>& output, const Audio& source, int64_t begin, int64_t end,
                int64_t fade);

/// @brief Refuses an edit whose fields render cannot apply, naming each field as
///        @p subject_prefix followed by `edit.<field>`.
/// @details The one edit-field rule shared by render, split/merge and the
///          bindings' set-time checks. It includes the derived linear gain and
///          every envelope-times-gain multiplier, so a finite dB/envelope pair
///          the renderer cannot represent is refused before it reaches an
///          operation-specific path. A C or JavaScript zero stretch sentinel must
///          be normalized to 1.0 before calling this function.
/// @throws SonareParameterRefusal(InvalidParameter) on a non-finite field, a
///         non-positive time-stretch ratio, a negative or non-finite envelope
///         value, or a gain or gain-times-envelope product that is not finite.
void validate_note_edit(const NoteEdit& edit, const std::string& subject_prefix);

/// @brief Refuses a non-finite or negative gain point under its indexed subject.
/// @param values Gain points (may be null when @p count is zero).
/// @param count Number of gain points.
/// @param subject Path of the gain point array.
void validate_amplitude_envelope(const float* values, std::size_t count, const char* subject);

/// @brief Checks a note's physical sample span against an audio buffer.
/// @details Ordering is checked before any length arithmetic, so malformed
///          signed 64-bit bounds remain defined. The upper bound is inclusive
///          at the half-open endpoint: @p offset_sample may equal
///          @p audio_samples.
bool is_valid_note_span(const NoteObject& note, int64_t audio_samples) noexcept;

/// @brief Refuses a note whose span or edit fields @ref is_valid_note_span and
///        @ref validate_note_edit reject, naming each field under @p subject_prefix
///        (the span bound is skipped when @p audio_samples is negative).
void validate_note_span_and_edit(const NoteObject& note, int64_t audio_samples,
                                 const std::string& subject_prefix);

/// @brief Validates one note's span and edit fields as @ref render_notes does.
/// @details Exposed because the polyphonic chain makes the same per-note checks
///          and has to make them before it inverts anything, while the
///          disjointness check @ref render_notes also makes does not apply to it.
/// @throws SonareException(InvalidParameter) on a span that is empty, reversed or
///         starts before zero; a non-finite or non-positive edit field; a
///         non-finite or negative envelope value; a gain times envelope product
///         that is not finite; or a vibrato or drift edit on a note that carries
///         no usable pitch curve to apply it to.
void validate_note_for_render(const NoteObject& note);

/// @brief As the overload above, and also rejects a span past @p audio_samples
///        (the span bound is skipped when @p audio_samples is negative).
void validate_note_for_render(const NoteObject& note, int64_t audio_samples);

/// @brief Validates the config fields @ref render_notes checks before rendering.
/// @details Covers only what that function checks up front. @c decomposition is
///          validated where it is read, which is a note carrying a curve edit, so
///          a call with no such note never reaches it.
///
///          The percussive event chain's identically shaped check is a different
///          rule -- it rejects a @c fade_ms of 0 where this accepts one as a hard
///          cut -- so the two cannot be folded together.
///
///          Exposed for the same reason as @ref validate_note_for_render, and for
///          one more: the polyphonic chain can be handed an empty note list, and a
///          config it never applies would otherwise go unchecked -- so a
///          @c fade_ms of NaN would succeed on an empty set and throw on a
///          populated one.
/// @throws SonareException(InvalidParameter) on a @c fade_ms that is not finite or
///         is negative.
void validate_render_config(const NoteRenderConfig& config);

/// @brief Renders @p notes over @p audio.
/// @details The output has the input's length and sample rate; an edit that
///          pushes a note past either end is truncated there. All edited source
///          spans are cleared before destinations are written in vector order.
///          Later destinations overwrite earlier ones, with an edge blend
///          against the current output. A muted note only clears its source;
///          its other edit fields do not apply. Overlap is checked on every
///          source span, including identity notes, but destinations may overlap.
///
///          Per note the order is: pitch curve, time stretch, pitch shift,
///          formant warp, amplitude envelope, then gain. The pitch curve goes
///          first because the note's F0 track describes the source audio, and
///          nothing later in the chain preserves the frame-to-sample mapping it
///          is read through. The formant warp is an LPC analysis-resynthesis
///          round and runs only when the note asks for one, so an edit that
///          leaves formant_shift_semitones at 0 costs nothing and loses nothing
///          to it.
///
///          Validation covers every note, identity or not: an unrenderable set
///          is unrenderable whether or not this call would touch it.
/// @throws SonareException(InvalidParameter) on empty audio, a note whose span
///         is empty or reversed, overlapping source spans, a non-finite or
///         non-positive edit field, a non-finite or negative envelope value, a
///         non-finite config value, or a vibrato/drift edit on a note that
///         carries no usable pitch curve to apply it to, a span past the end of
///         @p audio, or a gain times envelope product that is not finite.
Audio render_notes(const Audio& audio, const std::vector<NoteObject>& notes,
                   const NoteRenderConfig& config = {});

}  // namespace sonare::editing::note_model
