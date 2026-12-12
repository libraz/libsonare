"""Conversions between vocal-edit values and the ``sonare_vocal_*`` C structures."""

from __future__ import annotations

import ctypes
import math
from collections.abc import Callable, Mapping, Sequence
from dataclasses import dataclass
from typing import Any, SupportsFloat, cast

import numpy as np

from ._errors import (
    SonareError,
    SonareValueError,
    _entry,
    _malformed_output,
    _refuse,
    _refuse_type,
)
from ._ffi_types_vocal import (
    VOCAL_MAX_SAMPLE_RATE,
    VOCAL_MIN_SAMPLE_RATE,
    SonareVocalAnalysis,
    SonareVocalAnalysisResult,
    SonareVocalCancelCallback,
    SonareVocalCreateOptions,
    SonareVocalEditResult,
    SonareVocalErrorDetail,
    SonareVocalNote,
    SonareVocalNoteEdit,
    SonareVocalNotesResult,
    SonareVocalOperation,
    SonareVocalPitchPoint,
    SonareVocalPitchResult,
    SonareVocalRange,
    SonareVocalRenderResult,
    SonareVocalRestoreOptions,
    SonareVocalStateToken,
    SonareVocalTransition,
)
from ._runtime import (
    _INT64_MAX,
    _INT64_MIN,
    _UINT32_MAX,
    _bool_flag,
    _check,
    _get_lib,
    _narrow_int,
    _ordinal_token,
    _resolve_sample_bound,
    _Respelling,
    _respellings,
    _SampleBound,
    _token_ordinal,
    _utf8_arg,
)
from ._vocal_edit_model import (
    _VOCAL_FORMANT_MODES,
    _VOCAL_MERGE_POLICIES,
    _VOCAL_REASONS,
    _VOCAL_TARGET_MODES,
    VocalAnalysis,
    VocalAnalysisInput,
    VocalAnalysisResult,
    VocalEditResult,
    VocalFormantMode,
    VocalIdChange,
    VocalMergeNotes,
    VocalNote,
    VocalNoteEdit,
    VocalNotesResult,
    VocalOperation,
    VocalPitchPoint,
    VocalPitchResult,
    VocalRange,
    VocalReason,
    VocalRemoveTransition,
    VocalRenderResult,
    VocalResetNotes,
    VocalSetNoteEdit,
    VocalSetNoteSourceSpan,
    VocalSetTransition,
    VocalSplitNote,
    VocalStateToken,
    VocalTargetMode,
    VocalTransition,
)

_UINT64_MAX = (1 << 64) - 1
_MAX_RESULT_ITEMS = 1 << 28


def _finite_float(value: object, name: str) -> float:
    try:
        result = float(cast(SupportsFloat, value))
    except OverflowError as exc:
        raise _refuse(f"{name} must be finite") from exc
    except (TypeError, ValueError) as exc:
        raise _refuse_type(f"{name} must be a number") from exc
    if not math.isfinite(result):
        raise _refuse(f"{name} must be finite")
    return result


def _int64(value: object, name: str) -> int:
    return _narrow_int(value, name, _INT64_MIN, _INT64_MAX)


def _uint32(value: object, name: str, *, allow_zero: bool = True) -> int:
    return _narrow_int(value, name, 0 if allow_zero else 1, _UINT32_MAX)


def _uint64(value: object, name: str, *, allow_zero: bool = True) -> int:
    return _narrow_int(value, name, 0 if allow_zero else 1, _UINT64_MAX)


# SonareVocalOperationKind order; a Python operation is chosen by its class, not a kind.
_OPERATION_KINDS = (
    "setEdit",
    "setSourceSpan",
    "split",
    "merge",
    "setTransition",
    "removeTransition",
    "reset",
)


def _operation_kind(kind: str) -> int:
    return _OPERATION_KINDS.index(kind)


def _copy_pointer(pointer: Any, count: int, dtype: np.dtype[Any]) -> np.ndarray:
    """Copy a native array, rejecting an impossible count before allocation."""
    if count < 0 or count > _MAX_RESULT_ITEMS:
        raise _malformed_output(f"native vocal result count is unreasonable: {count}")
    if count == 0:
        return np.empty(0, dtype=dtype)
    if not pointer:
        raise _malformed_output("native vocal result contains a null array")
    return np.ctypeslib.as_array(pointer, shape=(count,)).copy()


def _text(value: bytes | bytearray | None) -> str:
    if not value:
        return ""
    return bytes(value).split(b"\0", 1)[0].decode("utf-8", errors="replace")


def _state_token(raw: SonareVocalStateToken) -> VocalStateToken:
    return VocalStateToken(
        session_epoch=int(raw.session_epoch),
        revision=int(raw.revision),
        draft_id=int(raw.draft_id),
        generation=int(raw.generation),
        request_id=int(raw.request_id),
        profile_id=int(raw.profile_id),
    )


@dataclass(frozen=True, slots=True)
class VocalErrorDetail:
    """Structured detail of a vocal-edit failure."""

    reason: VocalReason
    """Vocal-edit reason token, or ``"none"`` when none was recorded."""
    field: str
    """Name of the offending field, or an empty string."""
    expected: str
    """Expected value: its text when one was recorded, otherwise the number in decimal."""
    actual: str
    """Actual value: its text when one was recorded, otherwise the number in decimal."""
    expected_text: str
    """Expected text value, or an empty string."""
    actual_text: str
    """Actual text value, or an empty string."""


class VocalEditError(SonareError):
    """A native vocal-edit failure with structured vocal detail."""

    detail: VocalErrorDetail
    """Reason and values specific to the vocal-edit operation."""

    @_entry("VocalEditError")
    def __init__(
        self,
        code: int,
        message: str,
        *,
        reason: VocalReason = "none",
        field: str = "",
        expected: int = 0,
        actual: int = 0,
        expected_text: str = "",
        actual_text: str = "",
    ) -> None:
        SonareError.__init__(self, code, message)
        self.detail = VocalErrorDetail(
            reason=reason,
            field=field,
            expected=expected_text or str(expected),
            actual=actual_text or str(actual),
            expected_text=expected_text,
            actual_text=actual_text,
        )


class _VocalEditValueError(VocalEditError, SonareValueError):
    """A refused vocal-edit argument: the plain refusal text, with the structured detail."""

    def __init__(self, code: int, message: str, **detail: Any) -> None:
        VocalEditError.__init__(self, code, message, **detail)
        SonareValueError.__init__(self, message, code)


class _VocalEditShapeError(_VocalEditValueError, TypeError):
    """A refused vocal-edit argument of the wrong shape; still a :class:`VocalEditError`."""


def _vocal_check(
    rc: int,
    *,
    flattened: str | None = None,
    respelled: Mapping[str, _Respelling] | None = None,
) -> None:
    """Raise VocalEditError for a failing vocal-edit call; the keywords are as for _check."""
    if int(rc) == 0:
        return
    lib = _get_lib()
    detail = SonareVocalErrorDetail()
    lib.sonare_vocal_last_error_detail(ctypes.byref(detail))
    try:
        _check(int(rc), flattened=flattened, respelled=respelled)
    except SonareError as exc:
        message = str(exc)
        prefix = f"[{exc.code}] "
        if message.startswith(prefix):
            message = message[len(prefix) :]
        error_class: type[VocalEditError] = (
            _VocalEditShapeError
            if isinstance(exc, TypeError)
            else _VocalEditValueError
            if isinstance(exc, SonareValueError)
            else VocalEditError
        )
        error = error_class(
            exc.code,
            message,
            reason=cast(
                VocalReason, _ordinal_token(int(detail.reason), _VOCAL_REASONS, "vocal reason")
            ),
            field=_as_given(_text(detail.field), flattened, respelled),
            expected=int(detail.expected),
            actual=int(detail.actual),
            expected_text=_text(detail.expected_text),
            actual_text=_text(detail.actual_text),
        )
        error.reason = exc.reason
        raise error from exc


def _as_given(field: str, root: str | None, respelled: Mapping[str, _Respelling] | None) -> str:
    """``field`` under the name the caller wrote, matching the rendered refusal."""
    if root is not None:
        head, dot, rest = field.partition(".")
        if dot and head == root:
            field = rest
    given = respelled.get(field) if respelled else None
    return field if given is None else given.name


def _new_result(lib: ctypes.CDLL, name: str, cls: type[Any]) -> Any:
    result = cls()
    getattr(lib, name)(ctypes.byref(result))
    return result


def _native_output_length(lib: ctypes.CDLL, symbol: str, handle: ctypes.c_void_p) -> int:
    output_length = ctypes.c_int64()
    _vocal_check(getattr(lib, symbol)(handle, ctypes.byref(output_length)))
    length = int(output_length.value)
    if length <= 0:
        raise _malformed_output(
            f"native vocal {symbol} returned an invalid output length: {length}"
        )
    return length


_RANGE_BOUND_NAMES = ("range.start_sample", "range.end_sample")
_RANGE_SECOND_NAMES = ("start_sec", "end_sec")


def _range(
    value: VocalRange | Sequence[int | None] | None,
    *,
    output_length: int,
    sample_rate: int,
    start_sec: float | None = None,
    end_sec: float | None = None,
) -> tuple[SonareVocalRange, dict[str, _Respelling]]:
    """Resolve a render range from a pair of samples or from seconds.

    The range is ``value`` (a :class:`VocalRange` or a ``(start_sample,
    end_sample)`` pair whose entries may be ``None``) or ``start_sec`` /
    ``end_sec``, not both. An omitted start is 0 and an omitted end is the end of
    the output; negative bounds are refused. The second element is the respelling of
    the bounds given in seconds, for :func:`_vocal_check`.
    """
    if value is not None and (start_sec is not None or end_sec is not None):
        raise _refuse("give range or start_sec/end_sec, not both")
    if value is None:
        start_i = _resolve_sample_bound(
            None, start_sec, sample_rate, _RANGE_BOUND_NAMES[0], "start_sec"
        )
        end_i = _resolve_sample_bound(None, end_sec, sample_rate, _RANGE_BOUND_NAMES[1], "end_sec")
    elif isinstance(value, VocalRange):
        start_i = _resolve_sample_bound(
            value.start_sample, None, sample_rate, _RANGE_BOUND_NAMES[0], "start_sec"
        )
        end_i = _resolve_sample_bound(
            value.end_sample, None, sample_rate, _RANGE_BOUND_NAMES[1], "end_sec"
        )
    else:
        try:
            length = len(value)
        except (TypeError, ValueError) as exc:
            raise _refuse("render range must be a (start_sample, end_sample) pair") from exc
        if length != 2:
            raise _refuse("render range must be a (start_sample, end_sample) pair")
        start_i, end_i = (
            _resolve_sample_bound(
                item, None, sample_rate, _RANGE_BOUND_NAMES[i], _RANGE_SECOND_NAMES[i]
            )
            for i, item in enumerate(value)
        )
    start = 0 if start_i.value is None else start_i.value
    end = output_length if end_i.value is None else end_i.value
    respelled = _respellings(start_i, end_i)
    if end < start:
        start_name = _as_given(_RANGE_BOUND_NAMES[0], None, respelled)
        end_name = (
            "the output end"
            if end_i.value is None
            else _as_given(_RANGE_BOUND_NAMES[1], None, respelled)
        )
        raise _refuse(f"{start_name} must not exceed {end_name}")
    return SonareVocalRange(start, end), respelled


# Real-valued analysis settings an input may leave out, inheriting the create option's value.
_INHERITED_ANALYSIS_SETTINGS = (
    "fmin_hz",
    "fmax_hz",
    "yin_threshold",
    "voiced_threshold",
    "segmentation_threshold_cents",
    "min_note_ms",
    "reference_hz",
)


def _analysis_to_c(
    lib: ctypes.CDLL,
    analysis: VocalAnalysis | VocalAnalysisInput,
    options: SonareVocalCreateOptions,
) -> tuple[SonareVocalAnalysis, list[Any]]:
    """Marshal an analysis; each setting it leaves as None takes the create option's value."""
    if not isinstance(analysis, (VocalAnalysis, VocalAnalysisInput)):
        raise _refuse_type("analysis must be a VocalAnalysis or VocalAnalysisInput")
    settings = {
        name: getattr(options, name) if getattr(analysis, name) is None else getattr(analysis, name)
        for name in _INHERITED_ANALYSIS_SETTINGS
    }
    f0 = np.ascontiguousarray(np.asarray(analysis.f0_hz, dtype=np.float32))
    voiced_input = np.asarray(analysis.voiced)
    if voiced_input.ndim != 1 or not np.isin(voiced_input, (0, 1)).all():
        raise _refuse("analysis voiced must be a one-dimensional 0/1 mask")
    voiced = np.ascontiguousarray(voiced_input, dtype=np.uint8)
    if f0.ndim != 1 or f0.size != voiced.size:
        raise _refuse("analysis f0_hz and voiced must be one-dimensional and equal length")
    raw = SonareVocalAnalysis()
    raw.frame_origin_sample = _finite_float(analysis.frame_origin_sample, "frame_origin_sample")
    raw.samples_per_frame = _finite_float(analysis.samples_per_frame, "samples_per_frame")
    raw.frame_length_samples = _uint32(
        analysis.frame_length_samples, "frame_length_samples", allow_zero=False
    )
    raw.f0_hz = f0.ctypes.data_as(ctypes.POINTER(ctypes.c_float))
    raw.voiced = voiced.ctypes.data_as(ctypes.POINTER(ctypes.c_uint8))
    raw.frame_count = int(f0.size)
    algorithm_id = "host" if analysis.algorithm_id is None else analysis.algorithm_id
    name = _utf8_arg(algorithm_id, "algorithm_id")
    raw.algorithm_id = name
    raw.algorithm_version = (
        1
        if analysis.algorithm_version is None
        else _uint32(analysis.algorithm_version, "algorithm_version")
    )
    raw.fmin_hz = _finite_float(settings["fmin_hz"], "fmin_hz")
    raw.fmax_hz = _finite_float(settings["fmax_hz"], "fmax_hz")
    raw.yin_threshold = _finite_float(settings["yin_threshold"], "yin_threshold")
    raw.voiced_threshold = _finite_float(settings["voiced_threshold"], "voiced_threshold")
    raw.centered = (
        options.centered if analysis.centered is None else _bool_flag(analysis.centered, "centered")
    )
    raw.segmentation_threshold_cents = _finite_float(
        settings["segmentation_threshold_cents"], "segmentation_threshold_cents"
    )
    raw.min_note_ms = _finite_float(settings["min_note_ms"], "min_note_ms")
    raw.reference_hz = _finite_float(settings["reference_hz"], "reference_hz")
    return raw, [f0, voiced, name]


def _vocal_sample_rate(sample_rate: int) -> int:
    return _narrow_int(sample_rate, "sample_rate", VOCAL_MIN_SAMPLE_RATE, VOCAL_MAX_SAMPLE_RATE)


def _restore_options_to_c(
    lib: ctypes.CDLL,
    max_history_bytes: int | None,
    max_cache_bytes: int | None,
    max_undo_depth: int | None,
    max_render_jobs: int | None,
) -> SonareVocalRestoreOptions:
    raw = SonareVocalRestoreOptions()
    if max_history_bytes is not None:
        raw.max_history_bytes = _uint64(max_history_bytes, "max_history_bytes")
    if max_cache_bytes is not None:
        raw.max_cache_bytes = _uint64(max_cache_bytes, "max_cache_bytes")
    if max_undo_depth is not None:
        raw.max_undo_depth = _uint32(max_undo_depth, "max_undo_depth")
    if max_render_jobs is not None:
        raw.max_render_jobs = _uint32(max_render_jobs, "max_render_jobs")
    return raw


def _create_options_to_c(
    lib: ctypes.CDLL,
    *,
    analysis: VocalAnalysis | VocalAnalysisInput | None,
    output_length_samples: int | None,
    edge_fade_ms: float | None,
    vibrato_cutoff_hz: float | None,
    segmentation_threshold_cents: float | None,
    min_note_ms: float | None,
    frame_length_samples: int | None,
    hop_length_samples: int | None,
    fmin_hz: float | None,
    fmax_hz: float | None,
    yin_threshold: float | None,
    voiced_threshold: float | None,
    centered: bool | None,
    reference_hz: float | None,
    max_history_bytes: int | None,
    max_cache_bytes: int | None,
    max_undo_depth: int | None,
    max_render_jobs: int | None,
) -> tuple[SonareVocalCreateOptions, list[Any]]:
    """Seed the library defaults, then write each setting the caller gave."""
    raw = SonareVocalCreateOptions()
    keepalive: list[Any] = []
    if output_length_samples is not None:
        raw.output_length_samples = _int64(output_length_samples, "output_length_samples")
    if edge_fade_ms is not None:
        raw.edge_fade_ms = _finite_float(edge_fade_ms, "edge_fade_ms")
    if vibrato_cutoff_hz is not None:
        raw.vibrato_cutoff_hz = _finite_float(vibrato_cutoff_hz, "vibrato_cutoff_hz")
    if segmentation_threshold_cents is not None:
        raw.segmentation_threshold_cents = _finite_float(
            segmentation_threshold_cents, "segmentation_threshold_cents"
        )
    if min_note_ms is not None:
        raw.min_note_ms = _finite_float(min_note_ms, "min_note_ms")
    if frame_length_samples is not None:
        raw.frame_length_samples = _uint32(frame_length_samples, "frame_length_samples")
    if hop_length_samples is not None:
        raw.hop_length_samples = _uint32(hop_length_samples, "hop_length_samples")
    if fmin_hz is not None:
        raw.fmin_hz = _finite_float(fmin_hz, "fmin_hz")
    if fmax_hz is not None:
        raw.fmax_hz = _finite_float(fmax_hz, "fmax_hz")
    if yin_threshold is not None:
        raw.yin_threshold = _finite_float(yin_threshold, "yin_threshold")
    if voiced_threshold is not None:
        raw.voiced_threshold = _finite_float(voiced_threshold, "voiced_threshold")
    if centered is not None:
        raw.centered = _bool_flag(centered, "centered")
    if reference_hz is not None:
        raw.reference_hz = _finite_float(reference_hz, "reference_hz")
    if max_history_bytes is not None:
        raw.max_history_bytes = _uint64(max_history_bytes, "max_history_bytes")
    if max_cache_bytes is not None:
        raw.max_cache_bytes = _uint64(max_cache_bytes, "max_cache_bytes")
    if max_undo_depth is not None:
        raw.max_undo_depth = _uint32(max_undo_depth, "max_undo_depth")
    if max_render_jobs is not None:
        raw.max_render_jobs = _uint32(max_render_jobs, "max_render_jobs")
    if analysis is not None:
        c_analysis, buffers = _analysis_to_c(lib, analysis, raw)
        raw.analysis = ctypes.pointer(c_analysis)
        keepalive.extend((c_analysis, *buffers))
    return raw, keepalive


def _edit_to_c(lib: ctypes.CDLL, edit: VocalNoteEdit) -> tuple[SonareVocalNoteEdit, list[Any]]:
    raw = SonareVocalNoteEdit()
    raw.target_mode = _token_ordinal(edit.target_mode, _VOCAL_TARGET_MODES, "target_mode")
    raw.target_midi = _finite_float(edit.target_midi, "target_midi")
    raw.amount = _finite_float(edit.amount, "amount")
    raw.speed_ms = _finite_float(edit.speed_ms, "speed_ms")
    raw.max_correction_semitones = _finite_float(
        edit.max_correction_semitones, "max_correction_semitones"
    )
    raw.transpose_semitones = _finite_float(edit.transpose_semitones, "transpose_semitones")
    raw.drift_scale = _finite_float(edit.drift_scale, "drift_scale")
    raw.vibrato_scale = _finite_float(edit.vibrato_scale, "vibrato_scale")
    raw.destination_start_sample = _int64(edit.destination_start_sample, "destination_start_sample")
    raw.destination_length_samples = _int64(
        edit.destination_length_samples, "destination_length_samples"
    )
    raw.gain_db = _finite_float(edit.gain_db, "gain_db")
    if not isinstance(edit.muted, (bool, np.bool_)):
        raise _refuse_type("muted must be a bool")
    raw.muted = int(edit.muted)
    raw.formant_mode = _token_ordinal(edit.formant_mode, _VOCAL_FORMANT_MODES, "formant_mode")
    raw.formant_shift_semitones = _finite_float(
        edit.formant_shift_semitones, "formant_shift_semitones"
    )
    keepalive: list[Any] = []
    if edit.target_points:
        points = (SonareVocalPitchPoint * len(edit.target_points))()
        for i, point in enumerate(edit.target_points):
            points[i].source_sample = _finite_float(
                point.source_sample, "target_points.source_sample"
            )
            points[i].midi = _finite_float(point.target_midi, "target_points.target_midi")
        raw.target_points = ctypes.cast(points, ctypes.POINTER(SonareVocalPitchPoint))
        raw.target_point_count = len(edit.target_points)
        keepalive.append(points)
    if edit.amplitude_envelope:
        envelope = np.ascontiguousarray(np.asarray(edit.amplitude_envelope, dtype=np.float32))
        if envelope.ndim != 1 or not np.isfinite(envelope).all():
            raise _refuse("amplitude_envelope must be a finite one-dimensional sequence")
        raw.amplitude_envelope = envelope.ctypes.data_as(ctypes.POINTER(ctypes.c_float))
        raw.amplitude_envelope_count = int(envelope.size)
        keepalive.append(envelope)
    return raw, keepalive


def _transition_to_c(
    lib: ctypes.CDLL, transition: VocalTransition, *, where: str
) -> SonareVocalTransition:
    raw = SonareVocalTransition()
    raw.struct_size = ctypes.sizeof(SonareVocalTransition)
    raw.left_note_id = _uint32(transition.left_note_id, "left_note_id", allow_zero=False)
    raw.right_note_id = _uint32(transition.right_note_id, "right_note_id", allow_zero=False)
    raw.left_window_samples = _narrow_int(
        transition.left_window_samples, f"{where}.left_window_samples", 0, _INT64_MAX
    )
    raw.right_window_samples = _narrow_int(
        transition.right_window_samples, f"{where}.right_window_samples", 0, _INT64_MAX
    )
    raw.strength = _finite_float(transition.strength, "strength")
    if not 0.0 <= raw.strength <= 1.0:
        raise _refuse("strength must be in [0, 1]")
    return raw


def _operation_position(
    operation_name: str,
    sample_value: int | None,
    sec_value: float | None,
    sample_rate: int,
    sample_name: str,
    sec_name: str,
) -> _SampleBound:
    """Resolve one required operation position from samples or seconds.

    Absence is ``None``; a real 0 is the sample position 0.
    """
    resolved = _resolve_sample_bound(sample_value, sec_value, sample_rate, sample_name, sec_name)
    if resolved.value is None:
        raise _refuse(f"{operation_name} needs {sample_name} or {sec_name}")
    return resolved


def _operation_to_c(
    lib: ctypes.CDLL, operation: VocalOperation, sample_rate: int
) -> tuple[SonareVocalOperation, list[Any], dict[str, _Respelling]]:
    """Marshal one operation; the last element respells the positions given in seconds."""
    raw = SonareVocalOperation()
    keepalive: list[Any] = []
    respelled: dict[str, _Respelling] = {}
    if isinstance(operation, VocalSetNoteEdit):
        raw.kind = _operation_kind("setEdit")
        raw.note_id = _uint32(operation.note_id, "note_id", allow_zero=False)
        raw.edit, buffers = _edit_to_c(lib, operation.edit)
        keepalive.extend(buffers)
    elif isinstance(operation, VocalSetNoteSourceSpan):
        raw.kind = _operation_kind("setSourceSpan")
        raw.note_id = _uint32(operation.note_id, "note_id", allow_zero=False)
        bound = _operation_position(
            "VocalSetNoteSourceSpan",
            operation.source_start_sample,
            operation.source_start_sec,
            sample_rate,
            "source_start_sample",
            "source_start_sec",
        )
        raw.source_start_sample = bound.value
        respelled.update(bound.respelled)
        bound = _operation_position(
            "VocalSetNoteSourceSpan",
            operation.source_end_sample,
            operation.source_end_sec,
            sample_rate,
            "source_end_sample",
            "source_end_sec",
        )
        raw.source_end_sample = bound.value
        respelled.update(bound.respelled)
        bound = _operation_position(
            "VocalSetNoteSourceSpan",
            operation.destination_start_sample,
            operation.destination_start_sec,
            sample_rate,
            "destination_start_sample",
            "destination_start_sec",
        )
        raw.destination_start_sample = bound.value
        respelled.update(bound.respelled)
        bound = _operation_position(
            "VocalSetNoteSourceSpan",
            operation.destination_length_samples,
            operation.destination_length_sec,
            sample_rate,
            "destination_length_samples",
            "destination_length_sec",
        )
        raw.destination_length_samples = bound.value
        respelled.update(bound.respelled)
    elif isinstance(operation, VocalSplitNote):
        raw.kind = _operation_kind("split")
        raw.note_id = _uint32(operation.note_id, "note_id", allow_zero=False)
        bound = _operation_position(
            "VocalSplitNote",
            operation.source_sample,
            operation.source_sec,
            sample_rate,
            "source_sample",
            "source_sec",
        )
        raw.source_sample = bound.value
        respelled.update(bound.respelled)
    elif isinstance(operation, VocalMergeNotes):
        raw.kind = _operation_kind("merge")
        raw.policy = _token_ordinal(operation.policy, _VOCAL_MERGE_POLICIES, "policy")
        ids = (ctypes.c_uint32 * len(operation.note_ids))()
        for i, value in enumerate(operation.note_ids):
            ids[i] = _uint32(value, "note_ids", allow_zero=False)
        raw.note_ids = ctypes.cast(ids, ctypes.POINTER(ctypes.c_uint32))
        raw.note_id_count = len(operation.note_ids)
        keepalive.append(ids)
    elif isinstance(operation, VocalSetTransition):
        raw.kind = _operation_kind("setTransition")
        raw.transition = _transition_to_c(lib, operation.transition, where="operation.transition")
    elif isinstance(operation, VocalRemoveTransition):
        raw.kind = _operation_kind("removeTransition")
        raw.transition.left_note_id = _uint32(
            operation.left_note_id, "left_note_id", allow_zero=False
        )
        raw.transition.right_note_id = _uint32(
            operation.right_note_id, "right_note_id", allow_zero=False
        )
    elif isinstance(operation, VocalResetNotes):
        raw.kind = _operation_kind("reset")
        ids = (ctypes.c_uint32 * len(operation.note_ids))()
        for i, value in enumerate(operation.note_ids):
            ids[i] = _uint32(value, "note_ids", allow_zero=False)
        raw.note_ids = ctypes.cast(ids, ctypes.POINTER(ctypes.c_uint32))
        raw.note_id_count = len(operation.note_ids)
        keepalive.append(ids)
    else:
        raise _refuse(f"unsupported vocal operation: {type(operation).__name__}")
    return raw, keepalive, respelled


def _note_edit_from_c(raw: SonareVocalNoteEdit) -> VocalNoteEdit:
    points = (
        tuple(
            VocalPitchPoint(
                float(raw.target_points[i].source_sample), float(raw.target_points[i].midi)
            )
            for i in range(int(raw.target_point_count))
        )
        if raw.target_points
        else ()
    )
    envelope = tuple(
        float(v)
        for v in _copy_pointer(
            raw.amplitude_envelope, int(raw.amplitude_envelope_count), np.dtype(np.float32)
        )
    )
    return VocalNoteEdit(
        target_mode=cast(
            VocalTargetMode,
            _ordinal_token(int(raw.target_mode), _VOCAL_TARGET_MODES, "vocal target mode"),
        ),
        target_midi=float(raw.target_midi),
        target_points=points,
        amount=float(raw.amount),
        speed_ms=float(raw.speed_ms),
        max_correction_semitones=float(raw.max_correction_semitones),
        transpose_semitones=float(raw.transpose_semitones),
        drift_scale=float(raw.drift_scale),
        vibrato_scale=float(raw.vibrato_scale),
        destination_start_sample=int(raw.destination_start_sample),
        destination_length_samples=int(raw.destination_length_samples),
        gain_db=float(raw.gain_db),
        muted=bool(raw.muted),
        formant_mode=cast(
            VocalFormantMode,
            _ordinal_token(int(raw.formant_mode), _VOCAL_FORMANT_MODES, "vocal formant mode"),
        ),
        formant_shift_semitones=float(raw.formant_shift_semitones),
        amplitude_envelope=envelope,
    )


def _note_from_c(raw: SonareVocalNote) -> VocalNote:
    amplitude = _copy_pointer(raw.amplitude, int(raw.amplitude_count), np.dtype(np.float32))
    pitched = bool(raw.has_pitch)
    return VocalNote(
        id=int(raw.id),
        source_start_sample=int(raw.source_start_sample),
        source_end_sample=int(raw.source_end_sample),
        analysis_frame_start=int(raw.analysis_frame_start),
        analysis_frame_end=int(raw.analysis_frame_end),
        median_hz=float(raw.median_hz) if pitched else None,
        center_midi=float(raw.center_midi) if pitched else None,
        f0_stability=float(raw.f0_stability) if pitched else None,
        amplitude=amplitude,
        edit=_note_edit_from_c(raw.edit),
    )


def _notes_from_result(
    raw: SonareVocalNotesResult,
) -> VocalNotesResult:
    notes = (
        tuple(_note_from_c(raw.notes[i]) for i in range(int(raw.note_count))) if raw.notes else ()
    )
    transitions = (
        tuple(
            VocalTransition(
                left_note_id=int(raw.transitions[i].left_note_id),
                right_note_id=int(raw.transitions[i].right_note_id),
                left_window_samples=int(raw.transitions[i].left_window_samples),
                right_window_samples=int(raw.transitions[i].right_window_samples),
                strength=float(raw.transitions[i].strength),
            )
            for i in range(int(raw.transition_count))
        )
        if raw.transitions
        else ()
    )
    return VocalNotesResult(notes=notes, transitions=transitions)


def _analysis_from_result(raw: SonareVocalAnalysisResult) -> VocalAnalysisResult:
    a = raw.analysis
    f0 = _copy_pointer(a.f0_hz, int(a.frame_count), np.dtype(np.float32))
    voiced = _copy_pointer(a.voiced, int(a.frame_count), np.dtype(np.uint8))
    analysis = VocalAnalysis(
        frame_origin_sample=float(a.frame_origin_sample),
        samples_per_frame=float(a.samples_per_frame),
        frame_length_samples=int(a.frame_length_samples),
        f0_hz=f0,
        voiced=voiced,
        algorithm_id=_text(a.algorithm_id),
        algorithm_version=int(a.algorithm_version),
        fmin_hz=float(a.fmin_hz),
        fmax_hz=float(a.fmax_hz),
        yin_threshold=float(a.yin_threshold),
        voiced_threshold=float(a.voiced_threshold),
        centered=bool(a.centered),
        segmentation_threshold_cents=float(a.segmentation_threshold_cents),
        min_note_ms=float(a.min_note_ms),
        reference_hz=float(a.reference_hz),
    )
    return VocalAnalysisResult(
        analysis=analysis,
        source_sha256=_text(raw.source_sha256),
        analysis_sha256=_text(raw.analysis_sha256),
        source_length_samples=int(raw.source_length_samples),
        sample_rate=int(raw.sample_rate),
    )


def _edit_result_from_c(raw: SonareVocalEditResult) -> VocalEditResult:
    ranges = (
        tuple(
            VocalRange(int(raw.dirty_ranges[i].start_sample), int(raw.dirty_ranges[i].end_sample))
            for i in range(int(raw.dirty_range_count))
        )
        if raw.dirty_ranges
        else ()
    )
    changes = []
    if raw.id_changes:
        for i in range(int(raw.id_change_count)):
            change = raw.id_changes[i]
            new_ids = tuple(v for v in (int(change.first_new_id), int(change.second_new_id)) if v)
            changes.append(
                VocalIdChange(int(change.operation_index), int(change.retired_id), new_ids)
            )
    return VocalEditResult(_state_token(raw.token), ranges, tuple(changes))


def _pitch_result_from_c(raw: SonareVocalPitchResult) -> VocalPitchResult:
    count = int(raw.frame_count)
    return VocalPitchResult(
        source_samples=_copy_pointer(raw.source_samples, count, np.dtype(np.float64)),
        measured_midi=_copy_pointer(raw.measured_midi, count, np.dtype(np.float64)),
        target_midi=_copy_pointer(raw.target_midi, count, np.dtype(np.float64)),
        effective_midi=_copy_pointer(raw.effective_midi, count, np.dtype(np.float64)),
        voiced=_copy_pointer(raw.voiced, count, np.dtype(np.uint8)),
        has_target=_copy_pointer(raw.has_target, count, np.dtype(np.uint8)),
    )


def _render_result_from_c(raw: SonareVocalRenderResult) -> VocalRenderResult:
    ranges = (
        tuple(
            VocalRange(
                int(raw.processed_ranges[i].start_sample), int(raw.processed_ranges[i].end_sample)
            )
            for i in range(int(raw.processed_range_count))
        )
        if raw.processed_ranges
        else ()
    )
    return VocalRenderResult(
        samples=_copy_pointer(raw.samples, int(raw.sample_count), np.dtype(np.float32)),
        start_sample=int(raw.start_sample),
        token=_state_token(raw.token),
        processed_ranges=ranges,
        cache_hit_units=int(raw.cache_hit_units),
        dry_passed_frames=int(raw.dry_passed_frames),
        limited_correction_frames=int(raw.limited_correction_frames),
    )


def _callback(cancel: Callable[[], bool] | None) -> tuple[Any, list[BaseException]]:
    errors: list[BaseException] = []
    if cancel is None:
        return SonareVocalCancelCallback(), errors

    def probe(_: ctypes.c_void_p) -> int:
        if errors:
            return 1
        try:
            return 1 if bool(cancel()) else 0
        except BaseException as exc:
            errors.append(exc)
            return 1

    return SonareVocalCancelCallback(probe), errors


def _probe_check(
    errors: list[BaseException], error: int, *, respelled: Mapping[str, _Respelling] | None = None
) -> None:
    if errors:
        raise errors[0]
    _vocal_check(error, respelled=respelled)
