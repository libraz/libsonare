"""Note-level editing: extraction, rendering and per-note operations."""

from __future__ import annotations

import ctypes
import dataclasses
import math
from collections.abc import Sequence
from typing import Literal, cast

import numpy as np

from . import _narrowing
from ._effects_note_model import (
    NoteObject,
    NoteObjectInput,
    NoteSetEntry,
    PitchDecompositionResult,
    TranscribeResult,
    _note_extractor_config,
    _note_pitch_hz,
    _note_set_edit,
    _note_set_index,
    _note_voicing_arrays,
    _notes_from_c,
    _notes_to_c,
    _pitch_hz_from_c,
    _transcribe_config,
    _transcribe_result_from_c,
    _transcribe_sample_rate,
)
from ._errors import _entry, _refuse, _refuse_type
from ._ffi import (
    SONARE_NOTE_TARGET_UNMATCHED_LEAVE,
    SONARE_NOTE_TARGET_UNMATCHED_MUTE,
    SONARE_NOTE_TARGET_UNMATCHED_NEAREST,
    SonareNoteObject,
    SonareNoteObjectsResult,
    SonareNoteRenderConfig,
    SonareNoteTarget,
    SonareNoteTargetAssignConfig,
    SonarePitchDecompositionResult,
    SonareTranscribeResult,
)
from ._narrowing import _domain_float
from ._runtime import (
    _call_float_array_transform,
    _check,
    _from_c_float_array,
    _get_lib,
    _guard_buffer,
    _narrow_double,
    _narrow_float,
    _out_float_array,
    _resolve_sample_bound,
    _Respelling,
    _respellings,
    _to_c_byte_array,
    _to_c_float,
    _to_c_float_array,
    _to_c_int,
    _to_c_int32,
    _to_c_int64,
    _to_c_int_array,
    _to_c_size_t,
    _validate_samples,
)
from ._tempo_domains import TRANSCRIBE_TEMPO_MIN

# The policy is published as a name, so the ordinals live here and go no further
# than the ctypes boundary below.
_UNMATCHED_POLICIES = {
    "leave": SONARE_NOTE_TARGET_UNMATCHED_LEAVE,
    "mute": SONARE_NOTE_TARGET_UNMATCHED_MUTE,
    "nearest": SONARE_NOTE_TARGET_UNMATCHED_NEAREST,
}


def _transcribe_tempo(value: float) -> float:
    """Narrow a supplied tempo, preserving the C sentinel and every value at or above the floor.

    The result is exactly representable as a C float, so the call site's conversion keeps it;
    an infinity passes through for the core to refuse with the floor.
    """
    narrowed = _domain_float(value, "tempo_bpm").value
    # Zero means detection to C, so keep a written zero or underflow distinct from absence.
    if narrowed == 0.0:
        narrowed = math.copysign(float(np.finfo(np.float32).tiny), narrowed)
    if float(value) >= TRANSCRIBE_TEMPO_MIN and narrowed < TRANSCRIBE_TEMPO_MIN:
        narrowed = float(np.nextafter(np.float32(TRANSCRIBE_TEMPO_MIN), np.float32(np.inf)))
    return narrowed


def _optional_note_voiced(
    voiced: Sequence[int] | list[int] | np.ndarray | None,
    *,
    f0_supplied: bool,
    n_frames: int,
) -> object:
    """Marshal an optional note F0 mask and keep it aligned with the track.

    The C ABI uses a null pointer to mean that voicing is inferred from a
    positive finite F0. Once a caller supplies a mask, its length must still be
    checked even on paths that deliberately skip the F0 value scan: otherwise a
    shorter array would let the native code read beyond the caller's buffer.
    ``_to_c_int_array`` provides the same bool/integer numeric validation as
    ``extract_notes`` and ``split_note``.
    """
    if voiced is None:
        return None
    if not f0_supplied:
        raise _refuse("voiced requires f0_hz")
    voiced_array, voiced_len = _to_c_int_array(voiced, "voiced")
    if voiced_len != n_frames:
        raise _refuse("voiced must have f0_hz's length")
    return voiced_array


@_entry("note_stretch")
@_guard_buffer("samples")
def note_stretch(
    samples: Sequence[float] | list[float],
    sample_rate: int,
    *,
    stretch_ratio: float,
    onset_sample: int | None = None,
    offset_sample: int | None = None,
    onset_sec: float | None = None,
    offset_sec: float | None = None,
) -> np.ndarray:
    """Time-stretch a single note region without changing pitch.

    Args:
        samples: Audio samples.
        sample_rate: Sample rate in Hz.
        onset_sample: Start sample index of the note region (default 0). Not
            together with ``onset_sec``.
        offset_sample: End sample index of the note region (defaults to the input
            length). Not together with ``offset_sec``.
        stretch_ratio: Duration ratio of the region: ``>1`` lengthens it, ``<1``
            shortens it, 1 is unchanged. The opposite sense of
            :func:`time_stretch`'s ``speed_ratio``, which is a speed (``>1`` shortens).
        onset_sec: Start of the note region in seconds, rounded to the nearest
            sample at ``sample_rate``.
        offset_sec: End of the note region in seconds, rounded the same way.

    Returns:
        ``float32`` array of samples with the note region stretched.

    Raises:
        SonareValueError: If a bound is given in both samples and seconds, or is
            negative.
    """
    onset = _resolve_sample_bound(onset_sample, onset_sec, sample_rate, "onset_sample", "onset_sec")
    offset = _resolve_sample_bound(
        offset_sample, offset_sec, sample_rate, "offset_sample", "offset_sec"
    )
    return _call_float_array_transform(
        "sonare_note_stretch",
        samples,
        _to_c_int(sample_rate, "sample_rate"),
        _to_c_int64(0 if onset.value is None else onset.value, "onset_sample"),
        _to_c_int64(len(samples) if offset.value is None else offset.value, "offset_sample"),
        _to_c_float(stretch_ratio, "stretch_ratio"),
        respelled=_respellings(onset, offset),
    )


@_entry("note_move")
@_guard_buffer("samples")
def note_move(
    samples: Sequence[float] | list[float],
    sample_rate: int,
    *,
    onset_sample: int | None = None,
    offset_sample: int | None = None,
    target_onset_sample: int | None = None,
    onset_sec: float | None = None,
    offset_sec: float | None = None,
    target_onset_sec: float | None = None,
) -> np.ndarray:
    """Move a note region to a new onset without changing its duration.

    Each of ``onset``, ``offset`` and ``target_onset`` is given in samples
    (``*_sample``) or in seconds (``*_sec``, rounded to the nearest sample at
    ``sample_rate``), one spelling per bound. The source region defaults to the
    full input. Give exactly one target position.

    Raises:
        TypeError: If neither target position is given.
        SonareValueError: If a bound is given in both samples and seconds, or is
            negative.
    """
    onset = _resolve_sample_bound(onset_sample, onset_sec, sample_rate, "onset_sample", "onset_sec")
    offset = _resolve_sample_bound(
        offset_sample, offset_sec, sample_rate, "offset_sample", "offset_sec"
    )
    target = _resolve_sample_bound(
        target_onset_sample,
        target_onset_sec,
        sample_rate,
        "target_onset_sample",
        "target_onset_sec",
    )
    if target.value is None:
        raise _refuse_type("give target_onset_sample or target_onset_sec")
    return _call_float_array_transform(
        "sonare_note_move",
        samples,
        _to_c_int(sample_rate, "sample_rate"),
        _to_c_int64(0 if onset.value is None else onset.value, "onset_sample"),
        _to_c_int64(len(samples) if offset.value is None else offset.value, "offset_sample"),
        _to_c_int64(target.value, "target_onset_sample"),
        respelled=_respellings(onset, offset, target),
    )


@_entry("extract_notes")
@_guard_buffer("samples", shape_only=("f0_hz",))
def extract_notes(
    samples: Sequence[float] | list[float] | np.ndarray,
    sample_rate: int,
    f0_hz: Sequence[float] | list[float] | np.ndarray,
    frame_rate: float,
    *,
    voiced: Sequence[int] | list[int] | np.ndarray | None = None,
    voiced_prob: Sequence[float] | list[float] | np.ndarray | None = None,
    segmentation_threshold_cents: float | None = None,
    min_note_ms: float | None = None,
    reference_hz: float | None = None,
    voiced_threshold: float | None = None,
) -> list[NoteObject]:
    """Extract editable note objects from audio and a caller-supplied F0 track.

    Spans come from the same segmenter :func:`note_segments` uses, so the two
    agree on where the notes are; each note here additionally carries its median
    pitch, two measured quality figures, its own slice of the amplitude curve,
    and an identity :class:`NoteEdit` ready to be filled in. Feed the result
    back to :func:`render_notes` to hear the edits.

    Args:
        samples: Source audio (any sequence convertible to float32).
        sample_rate: Sample rate in Hz.
        f0_hz: Per-frame F0 in Hz, one entry per analysis frame. A positive
            finite value carries pitch; zero, a negative value, or a non-finite
            value carries no pitch. :func:`pitch_pyin` emits NaN for an
            unvoiced frame by default, which this function accepts as no pitch.
        frame_rate: F0 frames per second; must be finite and greater than 0.
        voiced: Per-frame voiced flags (non-zero = voiced). Preferred over
            ``voiced_prob``; pass :func:`pitch_pyin`'s ``voiced_flag`` here.
            Exactly one of ``voiced`` and ``voiced_prob`` is given.
        voiced_prob: Per-frame voicing probability in ``[0, 1]``. pYIN's
            ``voiced_prob`` is a frame's voiced observation mass and rises with
            F0 for a fixed frame length, so thresholding it drops entire low
            registers — prefer ``voiced``.
        segmentation_threshold_cents: Pitch jump that starts a new note;
            ``None`` keeps the library default (50 cents).
        min_note_ms: Shortest note kept; ``None`` keeps the default (30 ms).
        reference_hz: Reference for ``median_cents``; ``None`` keeps the default
            (A4 = 440 Hz).
        voiced_threshold: Value of ``voiced_prob`` at or above which a frame
            counts as voiced; ``None`` keeps the default (0.5). Ignored when
            ``voiced`` is supplied.

    Returns:
        List of :class:`NoteObject` in time order; empty when the F0 track
        segments into no stable notes.

    Raises:
        SonareValueError: If both or neither of ``voiced`` and ``voiced_prob``
            are given, if the given voicing array has a different length than
            ``f0_hz``, or if a buffer is empty. Positive finite ``f0_hz``
            values carry pitch; zero, negative and non-finite values carry no
            pitch.

    Example:
        pYIN's default leaves an unvoiced frame as ``NaN`` and this function
        reads it as what it is -- a frame carrying no pitch -- so ``fill_na``
        is a choice about the contour you want rather than a requirement.

        >>> pitch = libsonare.pitch_pyin(samples, sample_rate=sr, hop_length=512)
        >>> notes = libsonare.extract_notes(
        ...     samples,
        ...     sr,
        ...     pitch.f0,
        ...     sr / 512,
        ...     voiced=[int(v) for v in pitch.voiced_flag],
        ... )
        >>> notes[0].edit.gain_db = -6.0
        >>> quieter = libsonare.render_notes(samples, sr, notes)
    """
    lib = _get_lib()

    c_array, length = _to_c_float_array(samples)
    f0_array, n_frames = _to_c_float_array(f0_hz)
    prob_array, voiced_array = _note_voicing_arrays(n_frames, voiced, voiced_prob)
    config = _note_extractor_config(
        segmentation_threshold_cents, min_note_ms, reference_hz, voiced_threshold
    )
    out = SonareNoteObjectsResult()
    rc = lib.sonare_extract_notes(
        c_array,
        _to_c_size_t(length, "length"),
        _to_c_int(sample_rate, "sample_rate"),
        f0_array,
        prob_array,
        voiced_array,
        _to_c_size_t(n_frames, "n_frames"),
        _to_c_float(frame_rate, "frame_rate"),
        ctypes.byref(config),
        ctypes.byref(out),
    )
    _check(rc, flattened="config")
    try:
        return _notes_from_c(out)
    finally:
        lib.sonare_free_note_objects_result(ctypes.byref(out))


@_entry("render_notes")
@_guard_buffer("samples")
def render_notes(
    samples: Sequence[float] | list[float] | np.ndarray,
    sample_rate: int,
    notes: Sequence[NoteObject | NoteObjectInput],
    *,
    f0_hz: Sequence[float] | list[float] | np.ndarray | None = None,
    voiced: Sequence[int] | list[int] | np.ndarray | None = None,
    frame_rate: float | None = None,
    fade_ms: float | None = None,
    vibrato_cutoff_hz: float | None = None,
) -> np.ndarray:
    """Render edited note objects over their source audio.

    Each note's ``onset_sample``, ``offset_sample`` and ``edit`` are read, plus
    its frame bounds and ``median_hz`` when a curve edit needs them, so the list
    :func:`extract_notes` returned can be passed straight back. A hand-built
    note is a :class:`NoteObjectInput`, whose bounds may be given in seconds. A note whose
    edit is the identity is not resynthesized, so a set whose edits are all
    identity reproduces the input exactly.

    Overlap is checked on the *source* spans only. Where an edit's
    ``time_offset_samples`` lands a note is not, and a note lengthened past its
    own span writes into its neighbours' samples, so two moved or stretched
    notes may be written over each other.

    Args:
        samples: Source audio (any sequence convertible to float32).
        sample_rate: Sample rate in Hz.
        notes: Notes to render; an empty sequence returns the input unchanged.
        f0_hz: The F0 track the notes were extracted from. Required only by
            ``NoteEdit.vibrato_depth_change`` and ``NoteEdit.drift_change``,
            which act on the note's own pitch curve -- that curve is this array
            sliced by ``[frame_start, frame_end)``, which the caller already
            holds, so it is not carried on the notes. A positive finite value
            carries pitch; zero, a negative value, or a non-finite value carries
            no pitch. If ``voiced`` is supplied, a zero flag suppresses that
            frame even when its F0 is positive; a non-zero flag still requires
            a positive finite F0. Every other edit ignores the track.
        voiced: Optional per-frame voiced flags with the same length as
            ``f0_hz``. ``None`` makes the C ABI infer voicing from F0 alone;
            when supplied, non-zero is voiced and zero suppresses the F0
            measurement.
        frame_rate: F0 frames per second; required when ``f0_hz`` is given and
            ignored otherwise.
        fade_ms: Cross-fade at each edited note's edges, weighted to hold the
            level whether the note is coherent with the audio under it or not;
            ``None`` keeps the library default (5 ms). A hard cut is deliberately
            not selectable, because the seam it leaves behind is a click.
        vibrato_cutoff_hz: Boundary between the drift and the vibrato that the
            two curve edits act on; ``None`` keeps the default (3 Hz). Pass what
            :func:`decompose_note_pitch` was called with -- a host that draws
            the vibrato at one cutoff and edits it at another edits a curve it
            never showed anyone.

    Returns:
        ``numpy.ndarray`` of ``float32`` with the same length as the input.

    Raises:
        SonareValueError: If ``samples`` is empty or non-finite, if ``f0_hz`` is
            empty, if ``f0_hz`` was given without ``frame_rate``, if ``voiced``
            is given without ``f0_hz``, or if the two tracks have different
            lengths. Positive finite ``f0_hz`` values carry pitch; zero,
            negative and non-finite values carry no pitch. A supplied non-zero
            flag cannot make an unusable F0 frame usable.
        SonareError: If the C call rejects the request (e.g. a note span that
            overlaps another's, or a curve edit with no ``f0_hz``).

    Example:
        >>> notes[0].edit.vibrato_depth_change = -1.0
        >>> flattened = libsonare.render_notes(
        ...     audio, sr, notes, f0_hz=pitch.f0, frame_rate=sr / 512
        ... )
    """
    lib = _get_lib()

    c_array, length = _to_c_float_array(samples)
    c_notes, note_count, envelopes, envelope_count, respelled = _notes_to_c(
        notes, sample_rate, require_span=True
    )

    f0_array = None
    voiced_array = None
    n_frames = 0
    # Unread when there is no track, which is how the C ABI spells "no frames".
    c_frame_rate = 0.0
    if f0_hz is not None:
        if frame_rate is None:
            raise _refuse("pass frame_rate with f0_hz")
        # Shape-only, the way the five siblings spell it through the decorator's
        # `shape_only`: pYIN marks an unvoiced frame with NaN, so the track this
        # call's own docstring tells the caller to pass carries one. It is
        # written here rather than on the decorator because the argument is
        # optional, and an explicit `f0_hz=None` reaches the decorator as a
        # supplied name.
        f0_array, n_frames = _to_c_float_array(
            _validate_samples(f0_hz, scan=False, arg_name="f0_hz")
        )
        voiced_array = _optional_note_voiced(voiced, f0_supplied=True, n_frames=n_frames)
        c_frame_rate = _narrow_double(frame_rate, "frame_rate")
    elif voiced is not None:
        _optional_note_voiced(voiced, f0_supplied=False, n_frames=0)

    config = SonareNoteRenderConfig._given(fade_ms=fade_ms, vibrato_cutoff_hz=vibrato_cutoff_hz)
    with _out_float_array(lib) as (out, out_length):
        _check(
            lib.sonare_render_notes(
                c_array,
                _to_c_size_t(length, "length"),
                _to_c_int(sample_rate, "sample_rate"),
                c_notes,
                _to_c_size_t(note_count, "note_count"),
                envelopes,
                _to_c_size_t(envelope_count, "envelope_count"),
                f0_array,
                voiced_array,
                _to_c_size_t(n_frames, "n_frames"),
                _to_c_float(c_frame_rate, "frame_rate"),
                ctypes.byref(config),
                ctypes.byref(out),
                ctypes.byref(out_length),
            ),
            flattened="config",
            respelled=respelled,
        )
        return _from_c_float_array(out, out_length.value)


@_entry("decompose_note_pitch")
@_guard_buffer(shape_only=("f0_hz",))
def decompose_note_pitch(
    f0_hz: Sequence[float] | list[float] | np.ndarray,
    frame_rate: float,
    median_hz: float | None,
    *,
    voiced: Sequence[int] | list[int] | np.ndarray | None = None,
    vibrato_cutoff_hz: float | None = None,
) -> PitchDecompositionResult:
    """Split one note's pitch curve into a centre, a drift and a vibrato.

    This is what a host draws when it shows a note's pitch, and what
    ``NoteEdit.vibrato_depth_change`` and ``NoteEdit.drift_change`` then scale.
    Hand :func:`render_notes` the same ``vibrato_cutoff_hz``, or the curve being
    edited is not the curve that was drawn.

    The note's own F0 curve is not returned by :func:`extract_notes`, because it
    is the caller's own track sliced by the note's frame bounds; pass that slice
    here together with the note's ``median_hz``.

    Args:
        f0_hz: The note's slice of the F0 track, one entry per frame. A positive
            finite value carries pitch; zero, a negative value, or a non-finite
            value carries no pitch. If ``voiced`` is supplied, a zero flag
            suppresses that frame even when its F0 is positive; a non-zero flag
            still requires a positive finite F0.
        voiced: Optional per-frame voiced flags with the same length as
            ``f0_hz``. ``None`` makes the C ABI infer voicing from F0 alone;
            when supplied, non-zero is voiced and zero suppresses the F0
            measurement.
        frame_rate: F0 frames per second; must be finite and greater than 0.
        median_hz: The note's ``median_hz``: finite and greater than 0, or ``None`` for
            a note with no pitch. Zero or a negative value is a caller bug rather
            than a second way of saying that, and is refused.
        vibrato_cutoff_hz: Boundary between the two curves; finite and greater
            than 0. ``None`` keeps the default (3 Hz).

    Returns:
        :class:`PitchDecompositionResult`. A note with no usable pitch is reported as
        ``center_hz=None`` and two empty curves rather than as an error.

    Raises:
        SonareValueError: If ``f0_hz`` is empty or if ``voiced`` has a different
            length. A non-finite frame is read as carrying no pitch, not
            refused. Positive finite values carry pitch; zero and negative
            values carry no pitch as well. A supplied non-zero flag cannot make
            an unusable F0 frame usable.
        SonareError: If the C call rejects the request.

    Example:
        >>> note = notes[0]
        >>> curve = libsonare.decompose_note_pitch(
        ...     f0_hz[note.frame_start : note.frame_end], sr / 512, note.median_hz
        ... )
        >>> curve.vibrato_cents.max()  # doctest: +SKIP
    """
    lib = _get_lib()

    f0_array, n_frames = _to_c_float_array(f0_hz)
    voiced_array = _optional_note_voiced(voiced, f0_supplied=True, n_frames=n_frames)
    # None selects the C default; a given 0 is refused, as render_notes refuses it.
    cutoff = 0.0
    if vibrato_cutoff_hz is not None:
        cutoff = _domain_float(vibrato_cutoff_hz, "vibrato_cutoff_hz").value
        if not (math.isfinite(cutoff) and cutoff > 0):
            raise _refuse("vibrato_cutoff_hz must be finite and greater than 0")
    out = SonarePitchDecompositionResult()
    rc = lib.sonare_decompose_note_pitch(
        f0_array,
        voiced_array,
        _to_c_size_t(n_frames, "n_frames"),
        _to_c_float(frame_rate, "frame_rate"),
        _to_c_float(_note_pitch_hz(median_hz, "median_hz"), "median_hz"),
        _to_c_float(cutoff, "vibrato_cutoff_hz"),
        ctypes.byref(out),
    )
    _check(rc)
    try:
        return PitchDecompositionResult(
            center_hz=_pitch_hz_from_c(out.center_hz),
            drift_cents=_from_c_float_array(out.drift_cents, out.count),
            vibrato_cents=_from_c_float_array(out.vibrato_cents, out.count),
        )
    finally:
        lib.sonare_free_pitch_decomposition_result(ctypes.byref(out))


@_entry("split_note")
@_guard_buffer("samples", shape_only=("f0_hz",))
def split_note(
    samples: Sequence[float] | list[float] | np.ndarray,
    sample_rate: int,
    f0_hz: Sequence[float] | list[float] | np.ndarray,
    frame_rate: float,
    notes: Sequence[NoteObject | NoteSetEntry],
    index: int,
    frame: int,
    *,
    voiced: Sequence[int] | list[int] | np.ndarray | None = None,
    voiced_prob: Sequence[float] | list[float] | np.ndarray | None = None,
    segmentation_threshold_cents: float | None = None,
    min_note_ms: float | None = None,
    reference_hz: float | None = None,
    voiced_threshold: float | None = None,
) -> list[NoteObject]:
    """Split one note in two at a track frame, returning the whole new note set.

    Both halves are re-derived from the audio and the track the way
    :func:`extract_notes` derives its own, rather than by patching the fields of
    the note they replace. Both inherit the source note's edit, and the tail's
    ``time_offset_samples`` absorbs the duration change of the stretched head,
    so the halves occupy the destination timeline the unsplit note did; a note
    whose edit is the identity still renders bit for bit after being split. A
    half with no sample span at that boundary is omitted and the other keeps
    the edit unchanged, so the result then has as many notes as ``notes``. A
    one-entry envelope is a constant over the span, so both halves get that
    same entry; a longer one is resampled onto a grid that preserves the
    rendered gain at every integer source sample.

    Every note in the set, not just the two halves, has its spans, curves,
    medians and stability re-derived from ``samples`` and the track, because a
    :class:`NoteObject` carries no curves for this call to copy through. The
    frame bounds are therefore what a note is identified by here, and the audio
    and track arguments must be the ones the set was extracted from, or the
    whole set is re-measured against something else. A set whose re-derived
    notes would include one with no sample span is rejected rather than
    shortened.

    Args:
        samples: Source audio (any sequence convertible to float32).
        sample_rate: Sample rate in Hz.
        f0_hz: Per-frame F0 in Hz, the track the set was extracted from.
        frame_rate: F0 frames per second; must be finite and greater than 0.
        notes: The current note set, as returned or as :class:`NoteSetEntry`
            rows. Each note's ``[frame_start, frame_end)`` must be non-empty
            and inside the track.
        index: Note to split.
        frame: Track frame to cut at, strictly inside that note's own span.
        voiced: Per-frame voiced flags (non-zero = voiced). Preferred over
            ``voiced_prob``; exactly one of the two is given.
        voiced_prob: Per-frame voicing probability in ``[0, 1]``.
        segmentation_threshold_cents: Pitch jump that starts a new note;
            ``None`` keeps the library default (50 cents).
        min_note_ms: Shortest note kept; ``None`` keeps the default (30 ms).
        reference_hz: Reference for ``median_cents``; ``None`` keeps the default
            (A4 = 440 Hz).
        voiced_threshold: Value of ``voiced_prob`` at or above which a frame
            counts as voiced; ``None`` keeps the default (0.5).

    Returns:
        The whole new list of :class:`NoteObject` in time order, one longer than
        ``notes``.

    Raises:
        SonareValueError: If both or neither of ``voiced`` and ``voiced_prob``
            are given, if the given voicing array has a different length than
            ``f0_hz``, if ``index`` is not a
            integer from 0 to the ``size_t`` maximum, or if a buffer is empty or
            non-finite.
        SonareError: If the C call rejects the request (e.g. a frame on or
            outside the note's own boundaries).

    Example:
        >>> notes = libsonare.split_note(audio, sr, f0_hz, sr / 512, notes, 1, 18,
        ...                              voiced=voiced)
    """
    return _note_set_edit(
        "sonare_split_note",
        samples,
        sample_rate,
        f0_hz,
        frame_rate,
        notes,
        voiced,
        voiced_prob,
        _note_extractor_config(
            segmentation_threshold_cents, min_note_ms, reference_hz, voiced_threshold
        ),
        (
            _to_c_size_t(_note_set_index("index", index), "index"),
            _to_c_int32(frame, "frame"),
        ),
    )


@_entry("merge_notes")
@_guard_buffer("samples", shape_only=("f0_hz",))
def merge_notes(
    samples: Sequence[float] | list[float] | np.ndarray,
    sample_rate: int,
    f0_hz: Sequence[float] | list[float] | np.ndarray,
    frame_rate: float,
    notes: Sequence[NoteObject | NoteSetEntry],
    first: int,
    last: int,
    *,
    voiced: Sequence[int] | list[int] | np.ndarray | None = None,
    voiced_prob: Sequence[float] | list[float] | np.ndarray | None = None,
    segmentation_threshold_cents: float | None = None,
    min_note_ms: float | None = None,
    reference_hz: float | None = None,
    voiced_threshold: float | None = None,
) -> list[NoteObject]:
    """Join a run of notes into one, returning the whole new note set.

    The result spans from ``notes[first]``'s onset to ``notes[last]``'s offset,
    including whatever the segmenter cut out between them, and its measured
    fields are derived over that whole span -- the pitch and amplitude of an
    unvoiced gap live in the track and the audio, not in either neighbour.

    It takes ``notes[first]``'s edit, envelope included. Notes carrying
    different edits have no single correct answer here, so the rule is stated
    rather than guessed at; set the edit afterwards if it matters.

    Every note in the set is re-derived from ``samples`` and the track, exactly
    as :func:`split_note` describes.

    Args:
        samples: Source audio (any sequence convertible to float32).
        sample_rate: Sample rate in Hz.
        f0_hz: Per-frame F0 in Hz, the track the set was extracted from.
        frame_rate: F0 frames per second; must be finite and greater than 0.
        notes: The current note set, as returned or as :class:`NoteSetEntry`
            rows. Each note's ``[frame_start, frame_end)`` must be non-empty
            and inside the track.
        first: Index of the first note to join; must be ``< last``.
        last: Index of the last note to join, inclusive.
        voiced: Per-frame voiced flags (non-zero = voiced). Preferred over
            ``voiced_prob``; exactly one of the two is given.
        voiced_prob: Per-frame voicing probability in ``[0, 1]``.
        segmentation_threshold_cents: Pitch jump that starts a new note;
            ``None`` keeps the library default (50 cents).
        min_note_ms: Shortest note kept; ``None`` keeps the default (30 ms).
        reference_hz: Reference for ``median_cents``; ``None`` keeps the default
            (A4 = 440 Hz).
        voiced_threshold: Value of ``voiced_prob`` at or above which a frame
            counts as voiced; ``None`` keeps the default (0.5).

    Returns:
        The whole new list of :class:`NoteObject` in time order, ``last - first``
        shorter than ``notes``.

    Raises:
        SonareValueError: If both or neither of ``voiced`` and ``voiced_prob``
            are given, if the given voicing array has a different length than
            ``f0_hz``, if ``first`` or
            ``last`` is not a integer from 0 to the ``size_t`` maximum, or if a
            buffer is empty. A non-finite ``f0_hz`` frame is read as carrying no
            pitch, not refused.
        SonareError: If the C call rejects the request (e.g. a run that does not
            ascend, or one that runs past the end of the set).

    Example:
        >>> notes = libsonare.merge_notes(audio, sr, f0_hz, sr / 512, notes, 0, 1,
        ...                               voiced=voiced)
    """
    return _note_set_edit(
        "sonare_merge_notes",
        samples,
        sample_rate,
        f0_hz,
        frame_rate,
        notes,
        voiced,
        voiced_prob,
        _note_extractor_config(
            segmentation_threshold_cents, min_note_ms, reference_hz, voiced_threshold
        ),
        (
            _to_c_size_t(_note_set_index("first", first), "first"),
            _to_c_size_t(_note_set_index("last", last), "last"),
        ),
    )


@dataclasses.dataclass(frozen=True)
class NoteTarget:
    """One note of a reference melody.

    Times are seconds from the start of the audio the notes being corrected were
    extracted from, so a reference written against a different take has to be
    offset before it is passed in. Nothing here has a default: a target is three
    quantities and a zero-length span at pitch 0 is not a sensible one.

    Attributes:
        start_sec: Where this stretch of the melody begins.
        end_sec: Where it ends. A span that is not longer than ``start_sec``
            overlaps nothing, so it can never be assigned.
        target_midi: The pitch that stretch is supposed to be, as a MIDI number.
            Fractional values are meaningful -- a reference measured off audio
            rather than written in a sequencer lands between the keys.

    Example:
        >>> targets = [libsonare.NoteTarget(0.0, 0.5, 60.0),
        ...            libsonare.NoteTarget(0.5, 1.0, 67.0)]
    """

    start_sec: float
    end_sec: float
    target_midi: float


@dataclasses.dataclass(frozen=True, slots=True)
class AssignNoteTargetsResult:
    """Result of :func:`assign_note_targets`."""

    notes: tuple[NoteObject, ...]
    """The notes carrying the assigned edits."""
    assigned_count: int
    """How many notes got a target."""


def _unmatched_policy_value(policy: str) -> int:
    """Resolve the policy name to its ordinal, refusing an unknown one by name.

    The ordinal is never published: a caller passing 1 would be spelling a
    number the C ABI happens to use today, and a name says which of the three
    behaviours was wanted.
    """
    if not isinstance(policy, str) or policy not in _UNMATCHED_POLICIES:
        raise _refuse(f"unmatched_policy must be one of {', '.join(_UNMATCHED_POLICIES)}")
    return _UNMATCHED_POLICIES[policy]


def _note_targets_to_c(targets: Sequence[NoteTarget]) -> tuple[object, int]:
    """Marshal a target list into the C target array; an empty set is NULL and 0.

    The two times are doubles, which ``CStruct`` has no fold to refuse, so their
    finiteness is checked here -- the C ABI rejects a non-finite target, and a
    refusal naming ``targets[i].start_sec`` says which one.
    """
    count = len(targets)
    if count == 0:
        return None, 0

    rows = (SonareNoteTarget * count)()
    for i, target in enumerate(targets):
        rows[i].start_sec = _narrow_double(target.start_sec, f"targets[{i}].start_sec")
        rows[i].end_sec = _narrow_double(target.end_sec, f"targets[{i}].end_sec")
        rows[i].target_midi = _narrow_float(target.target_midi, f"targets[{i}].target_midi")
    return rows, count


def _note_with_assigned_edit(note: NoteObject, row: SonareNoteObject) -> NoteObject:
    """Copy one note out of the edited C row, leaving the caller's own untouched.

    The C call rewrites ``pitch_semitones`` and ``muted`` in place and
    reads nothing else back, so those two are taken from the row and everything
    else -- the span, the metrics, the other edits, both curves -- is copied from
    the note that went in. The two curves are independent arrays in the returned
    note, so changing it cannot mutate the caller's note.
    """
    return dataclasses.replace(
        note,
        amplitude=np.asarray(note.amplitude).copy(),
        edit=dataclasses.replace(
            note.edit,
            pitch_semitones=float(row.edit.pitch_semitones),
            muted=bool(row.edit.muted),
            amplitude_envelope=np.asarray(note.edit.amplitude_envelope).copy(),
        ),
    )


@_entry("note_targets_from_smf")
def note_targets_from_smf(data: bytes | bytearray, *, track_index: int = 0) -> list[NoteTarget]:
    """Read one track of an in-memory Standard MIDI File as a reference melody.

    Each note-on is paired with the next note-off of the same note number on the
    same channel, and the pair becomes one :class:`NoteTarget` at the note's own
    pitch. Times follow the file's tempo map, so a tempo change or a tempo ramp
    inside it is honoured rather than the initial tempo being scaled.

    A note-on the track never closes is dropped. It has no end, and the track's
    end is not a substitute for one -- the file's length is derived from its last
    event, which is the open note-on itself when the file stops there; with
    events after it, the note would instead span the whole remainder and, being
    the longest overlap everywhere, take the assignment away from every note that
    follows. A zero-length note is skipped too: it overlaps nothing, so it could
    never be assigned.

    Args:
        data: The whole SMF as bytes.
        track_index: Index into the tracks that carried MIDI events, **not** the
            SMF's own track numbering: a track holding only meta events -- a
            conductor track carrying the tempo map is the usual one -- is not
            counted, so a file whose first track is a conductor track has its
            melody at 0.

    Returns:
        List of :class:`NoteTarget` sorted by ``start_sec``. A track with no
        closed note is an empty list rather than an error.

    Raises:
        SonareValueError: If ``track_index`` is not a whole number fitting in a C
            ``int``, or the file has no MIDI-bearing track at ``track_index``.
        SonareError: ``INVALID_FORMAT`` when the bytes are not a readable SMF,
            or ``NOT_SUPPORTED`` when the library was built without the
            arrangement subsystem.

    Example:
        >>> targets = libsonare.note_targets_from_smf(Path("melody.mid").read_bytes())
        >>> result = libsonare.assign_note_targets(notes, sr, targets)
    """
    return _note_targets_from_smf(data, track_index=track_index)


def _note_targets_from_smf(
    data: bytes | bytearray,
    *,
    track_index: int = 0,
    respelled: dict[str, _Respelling] | None = None,
) -> list[NoteTarget]:
    buf, size = _to_c_byte_array(data, "data")
    lib = _get_lib()
    out = ctypes.POINTER(SonareNoteTarget)()
    out_count = ctypes.c_size_t()
    _check(
        lib.sonare_note_targets_from_smf(
            buf,
            _to_c_size_t(size, "length"),
            _to_c_int(track_index, "track_index"),
            ctypes.byref(out),
            ctypes.byref(out_count),
        ),
        respelled=respelled,
    )
    try:
        return [
            NoteTarget(
                start_sec=float(out[i].start_sec),
                end_sec=float(out[i].end_sec),
                target_midi=float(out[i].target_midi),
            )
            for i in range(out_count.value)
        ]
    finally:
        if out:
            lib.sonare_free_note_targets(out)


@_entry("assign_note_targets")
def assign_note_targets(
    notes: Sequence[NoteObject],
    sample_rate: int,
    targets: Sequence[NoteTarget],
    *,
    unmatched_policy: str = "leave",
    min_overlap_ratio: float | None = None,
    max_correction_semitones: float | None = None,
) -> AssignNoteTargetsResult:
    """Write each note's ``pitch_semitones`` from the target it overlaps.

    This is what makes a take follow a written melody rather than a single stated
    interval: hand it the notes :func:`extract_notes` found and a reference --
    :func:`note_targets_from_smf` reads one out of a MIDI file -- and render the
    result with :func:`render_notes`.

    A note is matched to the target it overlaps longest, provided that overlap is
    at least ``min_overlap_ratio`` of the note's own span; ties go to the target
    that starts first, so the answer does not depend on the order the targets
    arrived in. The shift is ``target_midi`` minus the note's own ``median_hz``
    as a MIDI number, saturated at ``max_correction_semitones`` rather than
    refused: a reference an octave out is a wrong reference, and a rejected call
    tells the caller less than a bounded correction does.

    A note whose ``median_hz`` is not finite and positive is never assigned and
    never edited, whatever the policy says. Such a note has no measured pitch to
    correct from, so ``"nearest"`` would compute a shift from a pitch that does
    not exist; the policy governs notes that have a pitch and no target, which is
    a different thing from having no pitch.

    Args:
        notes: The notes to correct. They are **not** modified -- the C call
            edits in place, so this copies in and copies out, and the returned
            notes carry the same amplitude curves and envelopes the input did.
        sample_rate: Converts each note's sample span to seconds; must be
            positive.
        targets: The reference melody. An empty sequence assigns nothing and
            applies ``unmatched_policy`` to every note carrying a pitch.
        unmatched_policy: What to do with a note that has a measurable pitch and
            no target. ``"leave"`` leaves its edit alone and the note renders as
            recorded; ``"mute"`` mutes its span; ``"nearest"`` takes the target
            nearest in time, however far away it is, and counts as an
            assignment.
        min_overlap_ratio: Fraction of the note that must overlap a target for it
            to count, in ``[0, 1]``; ``None`` keeps the library default (0.5). 0
            is its own meaning -- any overlap at all counts -- not a second way
            of asking for the default.
        max_correction_semitones: Where the assigned shift saturates; must be
            non-negative. ``None`` keeps the default (12). 0 is its own meaning
            as above: it saturates every correction to nothing, which assigns
            targets and moves no note.

    Returns:
        An :class:`AssignNoteTargetsResult`: ``notes`` is a new tuple of
        :class:`NoteObject` carrying the edits, and ``assigned_count`` is how many
        of them got a target. Zero is a legitimate answer,
        a reference that does not line up with the take, so it is reported rather
        than left implicit in the notes.

    Raises:
        SonareValueError: If ``unmatched_policy`` is not one of the three names,
            if a ratio or bound is not a finite number, or if a note's span or a
            target's times do not fit their C fields.
        SonareError: If the C call rejects the request (a non-positive
            ``sample_rate``, a ``min_overlap_ratio`` outside ``[0, 1]``, a
            negative ``max_correction_semitones``), or ``NOT_SUPPORTED`` when the
            library was built without the pitch editor.

    Example:
        >>> notes = libsonare.extract_notes(audio, sr, f0_hz, sr / 512, voiced=voiced)
        >>> targets = libsonare.note_targets_from_smf(melody_bytes)
        >>> result = libsonare.assign_note_targets(
        ...     notes, sr, targets, unmatched_policy="mute"
        ... )
        >>> corrected = libsonare.render_notes(audio, sr, result.notes)
    """
    lib = _get_lib()

    policy = _unmatched_policy_value(unmatched_policy)
    config = SonareNoteTargetAssignConfig()
    config.unmatched_policy = policy
    if min_overlap_ratio is not None:
        config.min_overlap_ratio = _narrowing._domain_float(min_overlap_ratio, "min_overlap_ratio")
    if max_correction_semitones is not None:
        config.max_correction_semitones = _narrowing._domain_float(
            max_correction_semitones, "max_correction_semitones"
        )

    c_notes, note_count, _envelopes, _envelope_count, respelled = _notes_to_c(
        notes, sample_rate, require_span=True, allow_invalid_span=True
    )
    c_targets, target_count = _note_targets_to_c(targets)
    assigned = ctypes.c_size_t()
    _check(
        lib.sonare_assign_note_targets(
            c_notes,
            _to_c_size_t(note_count, "note_count"),
            _to_c_int(sample_rate, "sample_rate"),
            c_targets,
            _to_c_size_t(target_count, "target_count"),
            ctypes.byref(config),
            ctypes.byref(assigned),
        ),
        flattened="config",
        respelled=respelled,
    )
    # The shared marshaller hands the array back as `object`, which is all its
    # other callers need; this is the one entry point that reads the rows again.
    rows = cast("Sequence[SonareNoteObject]", c_notes)
    edited = tuple(_note_with_assigned_edit(note, rows[i]) for i, note in enumerate(notes))
    return AssignNoteTargetsResult(notes=edited, assigned_count=int(assigned.value))


@_entry("transcribe")
@_guard_buffer("samples")
def transcribe(
    samples: Sequence[float] | list[float] | np.ndarray,
    sample_rate: int,
    *,
    tempo_bpm: float | None = None,
    polyphonic: bool = False,
    reference_hz: float | str | None = None,
    f0_min_hz: float | None = None,
    f0_max_hz: float | None = None,
    min_note_ms: float | None = None,
    segmentation_threshold_cents: float | None = None,
    velocity_floor_db: float | None = None,
    fixed_velocity: int | None = None,
    group: int = 0,
    channel: int = 0,
    max_polyphony: int | None = None,
    min_frame_peak_ratio: float | None = None,
    min_ridge_peak_ratio: float | None = None,
    reattack_ratio: float | None = None,
    min_note_division: int | None = None,
    monophonic_model: Literal["segments", "singing"] | None = None,
) -> TranscribeResult:
    """Transcribe mono audio into MIDI events on a constant-tempo grid.

    The note spans and their measured pitch and level come from the same chains
    :func:`extract_notes` and :class:`PolyphonicAnalysis` read, and the events
    are :class:`ProjectMidiEvent` records -- exactly what
    :meth:`Project.set_midi_events` takes, so nothing is left to convert.

    Two things are deliberately NOT done here, because the library already
    does each of them elsewhere and a second implementation would drift from the
    first:

    - Quantizing to a grid: :meth:`Project.bake_midi_fx`'s ``quantizePpq`` /
      ``quantizeStrength``.
    - Detecting and installing a tempo map: :meth:`Project.auto_tempo`. What
      ``tempo_bpm=None`` does here is detect ONE constant tempo for this grid;
      it installs nothing and follows no tempo that moves during the take.

    The tuning reference is the caller's by default (``reference_hz``, or a
    measured tuning through :func:`tuning_to_reference_hz`). A take recorded
    away from A440 lands a full semitone out at roughly 26 Hz of error, so pass
    ``reference_hz="auto"`` to measure it from the audio before any pitch is
    tracked; ``tuning_cents`` on the result reports what was used either way.

    Finding no notes is not an error: silence, and material the chain cannot
    resolve, come back with an empty ``events`` list, and ``tempo_bpm`` still
    reports the tempo that was used or detected.

    Args:
        samples: Mono source audio (any sequence convertible to float32).
        sample_rate: Sample rate of ``samples`` in Hz.
        tempo_bpm: The tempo the PPQ grid is built on. ``None`` detects one from
            ``samples``, which costs an onset/tempo pass; a supplied value must be
            finite and at least ``1e-6`` BPM. Note that the coordinates scale WITH
            it -- the same audio on twice the tempo is twice as many beats long.
            The one setting that reads it is
            ``min_note_division``; with a grid tempo that is not the music's,
            give ``min_note_ms`` instead.
        polyphonic: Read the multi-F0 chain, which finds overlapping notes at
            the cost of a full STFT and a mask per tracked ridge. The default
            reads pYIN cut into notes, which follows one line at a time.
            Working memory grows with the input: about 0.75 MB per second of
            audio at any rate, plus about 3 MB, plus about 32 bytes per sample
            of the longest note while it is measured.
        reference_hz: Tuning reference the MIDI note numbers are measured
            against, in Hz; ``"auto"`` measures it from the audio; ``None``
            keeps the default (A4 = 440 Hz).
        f0_min_hz: Low end of the F0 tracker's range, in Hz. ``None`` uses 65 for
            the monophonic path or 55 for the polyphonic path. Both paths use
            this bound; the polyphonic path applies it to the salience
            estimator's F0 axis, whose cent-spectrum bounds remain independent.
        f0_max_hz: High end of the F0 tracker's range. ``None`` uses 2093 for the
            monophonic path or 1760 for the polyphonic path. Both paths use
            this bound, with the same polyphonic salience-axis behavior as
            ``f0_min_hz``.
        min_note_ms: Shortest span kept as a note; ``None`` keeps the default
            (30 ms monophonic segments, 45 ms singing, 60 ms
            polyphonic, whatever the tempo). Not given
            together with ``min_note_division``.
        min_note_division: Shortest note kept, as a note value: ``n`` is a 1/n
            note at the transcription tempo (32 is a thirty-second note), 1..128.
            Applies to both paths; ``None`` keeps the ``min_note_ms`` rule.
        segmentation_threshold_cents: Monophonic only, in cents. ``"segments"``
            ends one note and starts the next where the pitch moves this far;
            ``"singing"`` reads it as the scale of the pitch movement kept
            within one note. ``None`` keeps the default (50 cents).
        monophonic_model: Monophonic only. ``"segments"`` (the default, also
            ``None``) cuts the pitch track where it moves and splits brief level
            dips -- accurate on instrument lines, short notes included.
            ``"singing"`` decodes notes jointly over pitch bins and holds vibrato
            and intonation drift within a note -- suited to sung takes, and can
            merge very short notes at fast tempos. Refused with
            ``polyphonic=True``.
        velocity_floor_db: Level mapped to velocity 1. A note's peak per-frame
            RMS of the input over its span (other notes sounding then included)
            is taken in dBFS and mapped linearly from ``[velocity_floor_db, 0]``
            onto ``[1, 127]``, clamped at both ends. It does not drop notes: a
            note more than 36 dB under the take's loudest notes, or under
            -80 dBFS, is dropped whatever this is. Must be negative; ``None``
            keeps the default (-48 dB).
        fixed_velocity: 1..127 gives every note that velocity instead of the
            mapped one (the level gate still applies); ``None`` maps the level.
        group: UMP group the events are emitted on, 0..15.
        channel: MIDI channel the events are emitted on, 0..15.
        max_polyphony: Polyphonic only. Voices one frame may hold, 1..64;
            ``None`` keeps the default (10).
        min_frame_peak_ratio: Polyphonic only. A frame's search stops below this
            share of its first peak, 0..1; ``None`` keeps the default (0.20) and
            0 means a real 0.
        min_ridge_peak_ratio: Polyphonic only. A ridge ends below this share of
            its own running peak, 0..1; ``None`` keeps the default (0.10) and 0
            means a real 0.
        reattack_ratio: Polyphonic only. A ridge is split where its salience
            climbs past this multiple of the level just before (the same pitch
            struck again while it sounds); must be above 1. ``None`` means no
            split.

    Returns:
        A :class:`TranscribeResult`.

    Raises:
        SonareValueError: If ``samples`` is empty or holds a NaN or Inf sample,
            if a config argument is outside its domain -- each named against
            this function -- if ``min_note_division`` is given together with
            ``min_note_ms``, if any polyphonic-only field is given with
            ``polyphonic=False`` (the message names the field), or if only one
            of ``f0_min_hz``/``f0_max_hz`` is given and it does not lie on the right side
            of the selected path's default for the other bound, or if
            ``monophonic_model`` is an unknown name or is not ``None`` with
            ``polyphonic=True``.
        TypeError: If ``monophonic_model`` is neither a string nor ``None``.
        SonareError: ``NOT_SUPPORTED`` when the library was built without the
            pitch editor.

    Example:
        >>> result = libsonare.transcribe(samples, sr, tempo_bpm=120.0)
        >>> result.note_count
        4
        >>> project = libsonare.Project()
        >>> clip_id = project.add_midi_clip(0.0, 4.0).clip_id
        >>> project.set_midi_events(clip_id, result.events)

        Off A440, measure the reference rather than letting the notes land a
        semitone out:

        >>> result = libsonare.transcribe(samples, sr, reference_hz="auto")
        >>> result.tuning_cents  # cents of the recording from A440
    """
    lib = _get_lib()

    rate = _transcribe_sample_rate(sample_rate)
    config = _transcribe_config(
        polyphonic=polyphonic,
        reference_hz=reference_hz,
        f0_min_hz=f0_min_hz,
        f0_max_hz=f0_max_hz,
        min_note_ms=min_note_ms,
        segmentation_threshold_cents=segmentation_threshold_cents,
        velocity_floor_db=velocity_floor_db,
        fixed_velocity=fixed_velocity,
        group=group,
        channel=channel,
        max_polyphony=max_polyphony,
        min_frame_peak_ratio=min_frame_peak_ratio,
        min_ridge_peak_ratio=min_ridge_peak_ratio,
        reattack_ratio=reattack_ratio,
        min_note_division=min_note_division,
        monophonic_model=monophonic_model,
    )
    tempo = _domain_float(0.0 if tempo_bpm is None else _transcribe_tempo(tempo_bpm), "tempo_bpm")
    c_array, length = _to_c_float_array(samples)

    out = SonareTranscribeResult()
    try:
        _check(
            lib.sonare_transcribe(
                c_array,
                _to_c_size_t(length, "length"),
                _to_c_int(rate, "sample_rate"),
                tempo,
                ctypes.byref(config),
                ctypes.byref(out),
            ),
            flattened="config",
        )
        return _transcribe_result_from_c(out)
    finally:
        # Covers the raising paths too: the C ABI clears the result before it
        # validates anything, and freeing a cleared one is a no-op.
        lib.sonare_free_transcribe_result(ctypes.byref(out))
