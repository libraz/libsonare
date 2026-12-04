"""Melodyne-style monophonic vocal editing.

The classes in this module are a small ownership-safe layer over the versioned
``sonare_vocal_*`` C ABI.  Session, draft, snapshot, and render-job handles are
all context managers.  Returned native arrays are copied before the C result is
released, so callers never observe a borrowed ctypes view after a method
returns.
"""

from __future__ import annotations

import contextlib
import ctypes
import weakref
from collections.abc import Callable, Iterable, Iterator, Sequence
from typing import Any, Self

import numpy as np

from ._errors import _entry, _invalid_state, _malformed_output
from ._facade import rebind_facade_exports as _rebind_facade_exports
from ._ffi_types_vocal import (
    SonareVocalAnalysisResult,
    SonareVocalCapabilities,
    SonareVocalEditResult,
    SonareVocalNotesResult,
    SonareVocalOperation,
    SonareVocalPitchResult,
    SonareVocalRenderResult,
    SonareVocalStateBytes,
    SonareVocalStateToken,
)
from ._runtime import (
    _get_lib,
    _Respelling,
    _to_c_byte_array,
    _to_c_int,
    _validate_samples,
)
from ._vocal_edit_marshal import (
    _MAX_RESULT_ITEMS as _MAX_RESULT_ITEMS,
)
from ._vocal_edit_marshal import (
    _RANGE_BOUND_NAMES as _RANGE_BOUND_NAMES,
)
from ._vocal_edit_marshal import (
    _RANGE_SECOND_NAMES as _RANGE_SECOND_NAMES,
)
from ._vocal_edit_marshal import (
    _UINT32_MAX as _UINT32_MAX,
)
from ._vocal_edit_marshal import (
    _UINT64_MAX as _UINT64_MAX,
)
from ._vocal_edit_marshal import (
    VocalEditError as VocalEditError,
)
from ._vocal_edit_marshal import (
    VocalErrorDetail as VocalErrorDetail,
)
from ._vocal_edit_marshal import (
    _analysis_from_result as _analysis_from_result,
)
from ._vocal_edit_marshal import (
    _analysis_to_c as _analysis_to_c,
)
from ._vocal_edit_marshal import (
    _bool_flag as _bool_flag,
)
from ._vocal_edit_marshal import (
    _callback as _callback,
)
from ._vocal_edit_marshal import (
    _copy_pointer as _copy_pointer,
)
from ._vocal_edit_marshal import (
    _create_options_to_c as _create_options_to_c,
)
from ._vocal_edit_marshal import (
    _edit_result_from_c as _edit_result_from_c,
)
from ._vocal_edit_marshal import (
    _edit_to_c as _edit_to_c,
)
from ._vocal_edit_marshal import (
    _finite_float as _finite_float,
)
from ._vocal_edit_marshal import (
    _int64 as _int64,
)
from ._vocal_edit_marshal import (
    _native_output_length as _native_output_length,
)
from ._vocal_edit_marshal import (
    _new_result as _new_result,
)
from ._vocal_edit_marshal import (
    _note_edit_from_c as _note_edit_from_c,
)
from ._vocal_edit_marshal import (
    _note_from_c as _note_from_c,
)
from ._vocal_edit_marshal import (
    _notes_from_result as _notes_from_result,
)
from ._vocal_edit_marshal import (
    _operation_position as _operation_position,
)
from ._vocal_edit_marshal import (
    _operation_to_c as _operation_to_c,
)
from ._vocal_edit_marshal import (
    _pitch_result_from_c as _pitch_result_from_c,
)
from ._vocal_edit_marshal import (
    _probe_check as _probe_check,
)
from ._vocal_edit_marshal import (
    _range as _range,
)
from ._vocal_edit_marshal import (
    _render_result_from_c as _render_result_from_c,
)
from ._vocal_edit_marshal import (
    _restore_options_to_c as _restore_options_to_c,
)
from ._vocal_edit_marshal import (
    _state_token as _state_token,
)
from ._vocal_edit_marshal import (
    _text as _text,
)
from ._vocal_edit_marshal import (
    _transition_to_c as _transition_to_c,
)
from ._vocal_edit_marshal import (
    _uint32 as _uint32,
)
from ._vocal_edit_marshal import (
    _uint64 as _uint64,
)
from ._vocal_edit_marshal import (
    _vocal_check as _vocal_check,
)
from ._vocal_edit_marshal import (
    _vocal_sample_rate as _vocal_sample_rate,
)
from ._vocal_edit_model import (
    FloatArray as FloatArray,
)
from ._vocal_edit_model import (
    VocalAnalysis as VocalAnalysis,
)
from ._vocal_edit_model import (
    VocalAnalysisInput as VocalAnalysisInput,
)
from ._vocal_edit_model import (
    VocalAnalysisResult as VocalAnalysisResult,
)
from ._vocal_edit_model import (
    VocalCapabilities as VocalCapabilities,
)
from ._vocal_edit_model import (
    VocalEditResult as VocalEditResult,
)
from ._vocal_edit_model import (
    VocalFormantMode as VocalFormantMode,
)
from ._vocal_edit_model import (
    VocalHistory as VocalHistory,
)
from ._vocal_edit_model import (
    VocalIdChange as VocalIdChange,
)
from ._vocal_edit_model import (
    VocalMergeNotes as VocalMergeNotes,
)
from ._vocal_edit_model import (
    VocalMergePolicy as VocalMergePolicy,
)
from ._vocal_edit_model import (
    VocalNote as VocalNote,
)
from ._vocal_edit_model import (
    VocalNoteEdit as VocalNoteEdit,
)
from ._vocal_edit_model import (
    VocalNotesResult as VocalNotesResult,
)
from ._vocal_edit_model import (
    VocalOperation as VocalOperation,
)
from ._vocal_edit_model import (
    VocalPitchPoint as VocalPitchPoint,
)
from ._vocal_edit_model import (
    VocalPitchResult as VocalPitchResult,
)
from ._vocal_edit_model import (
    VocalRange as VocalRange,
)
from ._vocal_edit_model import (
    VocalReason as VocalReason,
)
from ._vocal_edit_model import (
    VocalRemoveTransition as VocalRemoveTransition,
)
from ._vocal_edit_model import (
    VocalRenderResult as VocalRenderResult,
)
from ._vocal_edit_model import (
    VocalResetNotes as VocalResetNotes,
)
from ._vocal_edit_model import (
    VocalSetNoteEdit as VocalSetNoteEdit,
)
from ._vocal_edit_model import (
    VocalSetNoteSourceSpan as VocalSetNoteSourceSpan,
)
from ._vocal_edit_model import (
    VocalSetTransition as VocalSetTransition,
)
from ._vocal_edit_model import (
    VocalSplitNote as VocalSplitNote,
)
from ._vocal_edit_model import (
    VocalStateToken as VocalStateToken,
)
from ._vocal_edit_model import (
    VocalTargetMode as VocalTargetMode,
)
from ._vocal_edit_model import (
    VocalTransition as VocalTransition,
)


@contextlib.contextmanager
def _owned_result(lib: ctypes.CDLL, init: str, cls: type[Any], free: str) -> Iterator[Any]:
    """Initialise a native result struct and release it with ``free`` on exit."""
    raw = _new_result(lib, init, cls)
    try:
        yield raw
    finally:
        getattr(lib, free)(ctypes.byref(raw))


def _owned_edit_result(lib: ctypes.CDLL) -> contextlib.AbstractContextManager[Any]:
    return _owned_result(
        lib, "sonare_vocal_edit_result_init", SonareVocalEditResult, "sonare_free_vocal_edit_result"
    )


class _HandleOwner:
    _handle: ctypes.c_void_p
    _destroy_symbol: str
    _active_native_calls: int
    _close_pending: bool
    _symbol_prefix: str

    def _require_handle(self) -> ctypes.c_void_p:
        if not self._handle or not self._handle.value or getattr(self, "_close_pending", False):
            raise _invalid_state(f"{type(self).__name__} is closed")
        return self._handle

    def close(self) -> None:
        handle = getattr(self, "_handle", None)
        if handle is None or not handle.value:
            return
        if getattr(self, "_active_native_calls", 0):
            self._close_pending = True
            return
        self._destroy_handle()

    def _destroy_handle(self) -> None:
        self._close_pending = False
        try:
            getattr(_get_lib(), self._destroy_symbol)(self._handle)
        finally:
            self._handle = ctypes.c_void_p()

    @contextlib.contextmanager
    def _native_call(self) -> Iterator[None]:
        self._require_handle()
        self._active_native_calls = getattr(self, "_active_native_calls", 0) + 1
        try:
            yield
        finally:
            self._active_native_calls = max(0, self._active_native_calls - 1)
            if self._active_native_calls == 0 and getattr(self, "_close_pending", False):
                self._destroy_handle()

    def _owned_notes(self) -> VocalNotesResult:
        lib = _get_lib()
        with _owned_result(
            lib,
            "sonare_vocal_notes_result_init",
            SonareVocalNotesResult,
            "sonare_free_vocal_notes_result",
        ) as raw:
            _vocal_check(
                getattr(lib, f"{self._symbol_prefix}_notes")(
                    self._require_handle(), ctypes.byref(raw)
                )
            )
            return _notes_from_result(raw)

    def _owned_token(self) -> VocalStateToken:
        lib = _get_lib()
        raw = SonareVocalStateToken()
        _vocal_check(
            getattr(lib, f"{self._symbol_prefix}_token")(self._require_handle(), ctypes.byref(raw))
        )
        return _state_token(raw)

    def _owned_evaluate_pitch(self, note_id: int) -> VocalPitchResult:
        return _evaluate_pitch(
            _get_lib(), f"{self._symbol_prefix}_evaluate_pitch", self._require_handle(), note_id
        )

    def _owned_source_to_destination(self, note_id: int, source_sample: float) -> float:
        return _coordinate(
            _get_lib(),
            f"{self._symbol_prefix}_source_to_destination",
            self._require_handle(),
            note_id,
            source_sample,
        )

    def _owned_destination_to_source(self, note_id: int, destination_sample: float) -> float:
        return _coordinate(
            _get_lib(),
            f"{self._symbol_prefix}_destination_to_source",
            self._require_handle(),
            note_id,
            destination_sample,
        )

    def _capture_snapshot_handle(self) -> ctypes.c_void_p:
        lib = _get_lib()
        handle = ctypes.c_void_p()
        _vocal_check(
            getattr(lib, f"{self._symbol_prefix}_capture_snapshot")(
                self._require_handle(), ctypes.byref(handle)
            )
        )
        return handle

    def __enter__(self) -> Self:
        """Return self; raise SonareError (InvalidState) when the handle is released."""
        self._require_handle()
        return self

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        """Release the handle."""
        self.close()

    def __del__(self) -> None:
        with contextlib.suppress(Exception):
            self.close()


class VocalEditSession(_HandleOwner):
    """A control-thread-owned, immutable-source vocal editing session."""

    _destroy_symbol = "sonare_vocal_session_destroy"
    _symbol_prefix = "sonare_vocal_session"

    def _destroy_handle(self) -> None:
        # Drafts reference the session, so closing it disposes every live draft first.
        for draft in tuple(self._live_drafts()):
            draft.close()
        super()._destroy_handle()

    def _live_drafts(self) -> weakref.WeakSet[VocalEditDraft]:
        drafts: weakref.WeakSet[VocalEditDraft] | None = getattr(self, "_drafts", None)
        if drafts is None:
            drafts = weakref.WeakSet()
            self._drafts = drafts
        return drafts

    @_entry("VocalEditSession")
    def __init__(
        self,
        samples: Sequence[float] | np.ndarray[Any, Any],
        sample_rate: int,
        *,
        analysis: VocalAnalysis | VocalAnalysisInput | None = None,
        output_length_samples: int | None = None,
        edge_fade_ms: float | None = None,
        vibrato_cutoff_hz: float | None = None,
        segmentation_threshold_cents: float | None = None,
        min_note_ms: float | None = None,
        frame_length_samples: int | None = None,
        hop_length_samples: int | None = None,
        fmin_hz: float | None = None,
        fmax_hz: float | None = None,
        yin_threshold: float | None = None,
        voiced_threshold: float | None = None,
        centered: bool | None = None,
        reference_hz: float | None = None,
        max_history_bytes: int | None = None,
        max_cache_bytes: int | None = None,
        max_undo_depth: int | None = None,
        max_render_jobs: int | None = None,
    ) -> None:
        """Copy ``samples`` and analyse them, or adopt ``analysis`` instead.

        Every keyword left as None takes the library default. A supplied
        :class:`VocalAnalysisInput` takes each setting it leaves as None from these
        keywords, else from the library default.
        """
        lib = _get_lib()
        if not int(lib.sonare_has_feature(b"vocalEdit")):
            raise VocalEditError(6, "pitch editor support is not compiled in")
        source = _validate_samples(samples)
        rate = _vocal_sample_rate(sample_rate)
        raw_options, keepalive = _create_options_to_c(
            lib,
            analysis=analysis,
            output_length_samples=output_length_samples,
            edge_fade_ms=edge_fade_ms,
            vibrato_cutoff_hz=vibrato_cutoff_hz,
            segmentation_threshold_cents=segmentation_threshold_cents,
            min_note_ms=min_note_ms,
            frame_length_samples=frame_length_samples,
            hop_length_samples=hop_length_samples,
            fmin_hz=fmin_hz,
            fmax_hz=fmax_hz,
            yin_threshold=yin_threshold,
            voiced_threshold=voiced_threshold,
            centered=centered,
            reference_hz=reference_hz,
            max_history_bytes=max_history_bytes,
            max_cache_bytes=max_cache_bytes,
            max_undo_depth=max_undo_depth,
            max_render_jobs=max_render_jobs,
        )
        handle = ctypes.c_void_p()
        _vocal_check(
            lib.sonare_vocal_session_create(
                source.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
                _int64(source.size, "frames"),
                1,
                _to_c_int(rate, "sample_rate"),
                ctypes.byref(raw_options),
                ctypes.byref(handle),
            ),
            flattened="options",
        )
        self._handle = handle
        self._source_length = int(source.size)
        self._sample_rate = rate
        self._keepalive: tuple[Any, ...] = (source, raw_options, keepalive)
        try:
            self._output_length = _native_output_length(
                lib, "sonare_vocal_session_output_length", handle
            )
        except Exception:
            self.close()
            raise

    @classmethod
    @_entry("VocalEditSession.restore")
    def restore(
        cls,
        samples: Sequence[float] | np.ndarray[Any, Any],
        sample_rate: int,
        state: bytes | bytearray | memoryview,
        *,
        max_history_bytes: int | None = None,
        max_cache_bytes: int | None = None,
        max_undo_depth: int | None = None,
        max_render_jobs: int | None = None,
    ) -> VocalEditSession:
        """Restore a session; the limits default to those of session creation."""
        obj = cls.__new__(cls)
        lib = _get_lib()
        source = _validate_samples(samples)
        rate = _vocal_sample_rate(sample_rate)
        restore_options = _restore_options_to_c(
            lib, max_history_bytes, max_cache_bytes, max_undo_depth, max_render_jobs
        )
        payload, payload_size = _to_c_byte_array(state, "state")
        handle = ctypes.c_void_p()
        _vocal_check(
            lib.sonare_vocal_session_restore(
                source.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
                _int64(source.size, "frames"),
                1,
                _to_c_int(rate, "sample_rate"),
                ctypes.cast(payload, ctypes.POINTER(ctypes.c_uint8)),
                payload_size,
                ctypes.byref(restore_options),
                ctypes.byref(handle),
            ),
            flattened="options",
        )
        obj._handle = handle
        obj._source_length = int(source.size)
        obj._sample_rate = rate
        obj._keepalive = (source, payload)
        try:
            obj._output_length = _native_output_length(
                lib, "sonare_vocal_session_output_length", handle
            )
        except Exception:
            obj.close()
            raise
        return obj

    @_entry("VocalEditSession.notes")
    def notes(self) -> VocalNotesResult:
        return self._owned_notes()

    @_entry("VocalEditSession.analysis")
    def analysis(self) -> VocalAnalysisResult:
        lib = _get_lib()
        with _owned_result(
            lib,
            "sonare_vocal_analysis_result_init",
            SonareVocalAnalysisResult,
            "sonare_free_vocal_analysis_result",
        ) as raw:
            _vocal_check(
                lib.sonare_vocal_session_analysis(self._require_handle(), ctypes.byref(raw))
            )
            return _analysis_from_result(raw)

    @_entry("VocalEditSession.capabilities")
    def capabilities(self) -> VocalCapabilities:
        lib = _get_lib()
        raw = _new_result(lib, "sonare_vocal_capabilities_init", SonareVocalCapabilities)
        _vocal_check(
            lib.sonare_vocal_session_capabilities(self._require_handle(), ctypes.byref(raw))
        )
        return VocalCapabilities(
            abi_version=int(raw.abi_version),
            profile_id=int(raw.profile_id),
            monophonic_only=bool(raw.monophonic_only),
            analysis_cancellable=bool(raw.analysis_cancellable),
            minimum_formant_shift_semitones=float(raw.minimum_formant_shift_semitones),
            maximum_formant_shift_semitones=float(raw.maximum_formant_shift_semitones),
        )

    @_entry("VocalEditSession.token")
    def token(self) -> VocalStateToken:
        return self._owned_token()

    @property
    def revision(self) -> int:
        return self.token().revision

    @property
    def output_length_samples(self) -> int:
        return self._output_length

    @_entry("VocalEditSession.history")
    def history(self) -> VocalHistory:
        lib = _get_lib()
        can_undo = ctypes.c_int()
        can_redo = ctypes.c_int()
        _vocal_check(
            lib.sonare_vocal_session_history(
                self._require_handle(), ctypes.byref(can_undo), ctypes.byref(can_redo)
            )
        )
        return VocalHistory(can_undo=bool(can_undo.value), can_redo=bool(can_redo.value))

    @property
    def can_undo(self) -> bool:
        return self.history().can_undo

    @property
    def can_redo(self) -> bool:
        return self.history().can_redo

    @_entry("VocalEditSession.begin_edit")
    def begin_edit(self, expected_revision: int | None = None) -> VocalEditDraft:
        lib = _get_lib()
        revision = (
            self.revision
            if expected_revision is None
            else _uint64(expected_revision, "expected_revision")
        )
        handle = ctypes.c_void_p()
        _vocal_check(
            lib.sonare_vocal_session_begin_edit(
                self._require_handle(), int(revision), ctypes.byref(handle)
            )
        )
        draft = VocalEditDraft(self, handle)
        self._live_drafts().add(draft)
        return draft

    @_entry("VocalEditSession.undo")
    def undo(self, expected_revision: int | None = None) -> VocalEditResult:
        return self._history_call("sonare_vocal_session_undo", expected_revision)

    @_entry("VocalEditSession.redo")
    def redo(self, expected_revision: int | None = None) -> VocalEditResult:
        return self._history_call("sonare_vocal_session_redo", expected_revision)

    def _history_call(self, symbol: str, expected_revision: int | None) -> VocalEditResult:
        lib = _get_lib()
        revision = (
            self.revision
            if expected_revision is None
            else _uint64(expected_revision, "expected_revision")
        )
        with _owned_edit_result(lib) as raw:
            _vocal_check(
                getattr(lib, symbol)(self._require_handle(), int(revision), ctypes.byref(raw))
            )
            return _edit_result_from_c(raw)

    @_entry("VocalEditSession.evaluate_pitch")
    def evaluate_pitch(self, note_id: int) -> VocalPitchResult:
        return self._owned_evaluate_pitch(note_id)

    @_entry("VocalEditSession.source_sample_to_destination_sample")
    def source_sample_to_destination_sample(self, note_id: int, source_sample: float) -> float:
        return self._owned_source_to_destination(note_id, source_sample)

    @_entry("VocalEditSession.destination_sample_to_source_sample")
    def destination_sample_to_source_sample(self, note_id: int, destination_sample: float) -> float:
        return self._owned_destination_to_source(note_id, destination_sample)

    @_entry("VocalEditSession.capture_render_snapshot")
    def capture_render_snapshot(self) -> VocalRenderSnapshot:
        return VocalRenderSnapshot(self._capture_snapshot_handle(), self._sample_rate)

    @_entry("VocalEditSession.export_state")
    def export_state(self) -> bytes:
        lib = _get_lib()
        with _owned_result(
            lib,
            "sonare_vocal_state_bytes_init",
            SonareVocalStateBytes,
            "sonare_free_vocal_state_bytes",
        ) as raw:
            _vocal_check(
                lib.sonare_vocal_session_export_state(self._require_handle(), ctypes.byref(raw))
            )
            return bytes(_copy_pointer(raw.data, int(raw.size), np.dtype(np.uint8)))

    @_entry("VocalEditSession.render")
    def render(
        self,
        range: VocalRange | Sequence[int | None] | None = None,
        *,
        start_sec: float | None = None,
        end_sec: float | None = None,
        request_id: int = 0,
        cancel: Callable[[], bool] | None = None,
    ) -> VocalRenderResult:
        """Render a destination range given in samples (``range``) or seconds.

        ``range`` is a :class:`VocalRange` or a ``(start_sample, end_sample)``
        pair; ``start_sec`` / ``end_sec`` spell the same bounds in seconds,
        rounded to the nearest sample at the session's rate. Give one form, not
        both. An omitted start is 0 and an omitted end is the end of the output.
        """
        request_id = _uint64(request_id, "request_id")
        _range(
            range,
            output_length=self.output_length_samples,
            sample_rate=self._sample_rate,
            start_sec=start_sec,
            end_sec=end_sec,
        )
        with self._native_call(), self.capture_render_snapshot() as snapshot:
            return snapshot.render(
                range, start_sec=start_sec, end_sec=end_sec, request_id=request_id, cancel=cancel
            )


class VocalEditDraft(_HandleOwner):
    """An uncommitted batch of edits on a session; ``commit`` applies it, ``cancel`` discards it."""

    _destroy_symbol = "sonare_vocal_draft_destroy"
    _symbol_prefix = "sonare_vocal_draft"

    @_entry("VocalEditDraft")
    def __init__(self, session: VocalEditSession, handle: ctypes.c_void_p) -> None:
        self._session = session
        self._handle = handle
        self._output_length = session.output_length_samples

    @_entry("VocalEditDraft.notes")
    def notes(self) -> VocalNotesResult:
        return self._owned_notes()

    @_entry("VocalEditDraft.token")
    def token(self) -> VocalStateToken:
        return self._owned_token()

    @_entry("VocalEditDraft.apply")
    def apply(
        self,
        operations: Iterable[VocalOperation],
        expected_generation: int | None = None,
    ) -> VocalEditResult:
        lib = _get_lib()
        ops = tuple(operations)
        generation = (
            self.token().generation
            if expected_generation is None
            else _uint64(expected_generation, "expected_generation")
        )
        raw_ops = (SonareVocalOperation * len(ops))()
        keepalive: list[Any] = []
        respelled: dict[str, _Respelling] = {}
        for i, operation in enumerate(ops):
            raw_ops[i], buffers, given = _operation_to_c(lib, operation, self._session._sample_rate)
            keepalive.extend(buffers)
            respelled.update(
                {
                    f"operations[{i}].{key}": _Respelling(f"operations[{i}].{r.name}", r.scale)
                    for key, r in given.items()
                }
            )
        with _owned_edit_result(lib) as raw:
            pointer = ctypes.cast(raw_ops, ctypes.POINTER(SonareVocalOperation)) if ops else None
            _vocal_check(
                lib.sonare_vocal_draft_apply(
                    self._require_handle(), int(generation), pointer, len(ops), ctypes.byref(raw)
                ),
                respelled=respelled,
            )
            return _edit_result_from_c(raw)

    @_entry("VocalEditDraft.commit")
    def commit(self, expected_revision: int | None = None) -> VocalEditResult:
        lib = _get_lib()
        revision = (
            self._session.revision
            if expected_revision is None
            else _uint64(expected_revision, "expected_revision")
        )
        with _owned_edit_result(lib) as raw:
            _vocal_check(
                lib.sonare_vocal_draft_commit(
                    self._require_handle(), int(revision), ctypes.byref(raw)
                )
            )
            return _edit_result_from_c(raw)

    @_entry("VocalEditDraft.cancel")
    def cancel(self) -> None:
        lib = _get_lib()
        _vocal_check(lib.sonare_vocal_draft_cancel(self._require_handle()))

    @_entry("VocalEditDraft.evaluate_pitch")
    def evaluate_pitch(self, note_id: int) -> VocalPitchResult:
        return self._owned_evaluate_pitch(note_id)

    @_entry("VocalEditDraft.source_sample_to_destination_sample")
    def source_sample_to_destination_sample(self, note_id: int, source_sample: float) -> float:
        return self._owned_source_to_destination(note_id, source_sample)

    @_entry("VocalEditDraft.destination_sample_to_source_sample")
    def destination_sample_to_source_sample(self, note_id: int, destination_sample: float) -> float:
        return self._owned_destination_to_source(note_id, destination_sample)

    @_entry("VocalEditDraft.capture_render_snapshot")
    def capture_render_snapshot(self) -> VocalRenderSnapshot:
        return VocalRenderSnapshot(self._capture_snapshot_handle(), self._session._sample_rate)


class VocalRenderSnapshot(_HandleOwner):
    """An immutable capture of an edit state that can be rendered, whole or as a job."""

    _destroy_symbol = "sonare_vocal_snapshot_destroy"

    @_entry("VocalRenderSnapshot")
    def __init__(self, handle: ctypes.c_void_p, sample_rate: int) -> None:
        self._handle = handle
        try:
            self._sample_rate = _vocal_sample_rate(sample_rate)
            self._output_length = _native_output_length(
                _get_lib(), "sonare_vocal_snapshot_output_length", handle
            )
        except Exception:
            self.close()
            raise

    @property
    def output_length_samples(self) -> int:
        return self._output_length

    @_entry("VocalRenderSnapshot.render")
    def render(
        self,
        range: VocalRange | Sequence[int | None] | None = None,
        *,
        start_sec: float | None = None,
        end_sec: float | None = None,
        request_id: int = 0,
        cancel: Callable[[], bool] | None = None,
    ) -> VocalRenderResult:
        """Render a destination range in samples or seconds, as :meth:`VocalEditSession.render`."""
        with self._native_call():
            lib = _get_lib()
            raw = _new_result(lib, "sonare_vocal_render_result_init", SonareVocalRenderResult)
            callback, errors = _callback(cancel)
            c_range, respelled = _range(
                range,
                output_length=self._output_length,
                sample_rate=self._sample_rate,
                start_sec=start_sec,
                end_sec=end_sec,
            )
            try:
                _probe_check(
                    errors,
                    lib.sonare_vocal_snapshot_render(
                        self._require_handle(),
                        c_range,
                        _uint64(request_id, "request_id"),
                        callback,
                        None,
                        ctypes.byref(raw),
                    ),
                    respelled=respelled,
                )
                return _render_result_from_c(raw)
            finally:
                lib.sonare_free_vocal_render_result(ctypes.byref(raw))

    @_entry("VocalRenderSnapshot.begin_render_job")
    def begin_render_job(
        self,
        range: VocalRange | Sequence[int | None] | None = None,
        *,
        start_sec: float | None = None,
        end_sec: float | None = None,
        request_id: int = 0,
    ) -> VocalRenderJob:
        lib = _get_lib()
        handle = ctypes.c_void_p()
        c_range, respelled = _range(
            range,
            output_length=self._output_length,
            sample_rate=self._sample_rate,
            start_sec=start_sec,
            end_sec=end_sec,
        )
        _vocal_check(
            lib.sonare_vocal_render_job_begin(
                self._require_handle(),
                c_range,
                _uint64(request_id, "request_id"),
                ctypes.byref(handle),
            ),
            respelled=respelled,
        )
        return VocalRenderJob(self, handle)


class VocalRenderJob(_HandleOwner):
    """An incremental render stepped with ``next`` and completed with ``finalize``."""

    _destroy_symbol = "sonare_vocal_render_job_destroy"

    @_entry("VocalRenderJob")
    def __init__(self, snapshot: VocalRenderSnapshot, handle: ctypes.c_void_p) -> None:
        self._snapshot = snapshot
        self._handle = handle

    @_entry("VocalRenderJob.next")
    def next(self, cancel: Callable[[], bool] | None = None) -> bool:
        with self._native_call(), self._snapshot._native_call():
            lib = _get_lib()
            complete = ctypes.c_int(0)
            callback, errors = _callback(cancel)
            _probe_check(
                errors,
                lib.sonare_vocal_render_job_next(
                    self._require_handle(), callback, None, ctypes.byref(complete)
                ),
            )
            return bool(complete.value)

    @_entry("VocalRenderJob.finalize")
    def finalize(self, cancel: Callable[[], bool] | None = None) -> VocalRenderResult:
        native_succeeded = False
        result: VocalRenderResult | None = None
        try:
            with self._native_call(), self._snapshot._native_call():
                lib = _get_lib()
                raw = _new_result(lib, "sonare_vocal_render_result_init", SonareVocalRenderResult)
                callback, errors = _callback(cancel)
                try:
                    _probe_check(
                        errors,
                        lib.sonare_vocal_render_job_finalize(
                            self._require_handle(), callback, None, ctypes.byref(raw)
                        ),
                    )
                    native_succeeded = True
                    result = _render_result_from_c(raw)
                finally:
                    lib.sonare_free_vocal_render_result(ctypes.byref(raw))
        finally:
            if native_succeeded:
                self.close()
        if result is None:
            raise _malformed_output("native vocal render finalize produced no result")
        return result

    @_entry("VocalRenderJob.abort")
    def abort(self) -> None:
        if self._handle and self._handle.value:
            _get_lib().sonare_vocal_render_job_abort(self._handle)


def _evaluate_pitch(
    lib: ctypes.CDLL, symbol: str, handle: ctypes.c_void_p, note_id: int
) -> VocalPitchResult:
    with _owned_result(
        lib,
        "sonare_vocal_pitch_result_init",
        SonareVocalPitchResult,
        "sonare_free_vocal_pitch_result",
    ) as raw:
        _vocal_check(
            getattr(lib, symbol)(
                handle, _uint32(note_id, "note_id", allow_zero=False), ctypes.byref(raw)
            )
        )
        return _pitch_result_from_c(raw)


def _coordinate(
    lib: ctypes.CDLL, symbol: str, handle: ctypes.c_void_p, note_id: int, sample: float
) -> float:
    out = ctypes.c_double()
    _vocal_check(
        getattr(lib, symbol)(
            handle,
            _uint32(note_id, "note_id", allow_zero=False),
            _finite_float(sample, "sample"),
            ctypes.byref(out),
        )
    )
    return float(out.value)


@_entry("vocal_edit_abi_version")
def vocal_edit_abi_version() -> int | None:
    """Return the vocal-edit C ABI version of the loaded native library.

    ``None`` when libsonare was built without vocal-edit support; presence is
    ``capabilities().features.vocal_edit``.
    """
    lib = _get_lib()
    if not int(lib.sonare_has_feature(b"vocalEdit")):
        return None
    return int(lib.sonare_vocal_edit_abi_version())


__all__ = [
    "VocalTargetMode",
    "VocalFormantMode",
    "VocalReason",
    "VocalMergePolicy",
    "VocalRange",
    "VocalPitchPoint",
    "VocalNoteEdit",
    "VocalNote",
    "VocalTransition",
    "VocalNotesResult",
    "VocalHistory",
    "VocalStateToken",
    "VocalAnalysis",
    "VocalAnalysisInput",
    "VocalAnalysisResult",
    "VocalCapabilities",
    "VocalIdChange",
    "VocalEditResult",
    "VocalPitchResult",
    "VocalRenderResult",
    "VocalSetNoteEdit",
    "VocalSetNoteSourceSpan",
    "VocalSplitNote",
    "VocalMergeNotes",
    "VocalSetTransition",
    "VocalRemoveTransition",
    "VocalResetNotes",
    "VocalOperation",
    "VocalEditError",
    "VocalErrorDetail",
    "VocalEditSession",
    "VocalEditDraft",
    "VocalRenderSnapshot",
    "VocalRenderJob",
    "vocal_edit_abi_version",
]

_rebind_facade_exports(globals(), "libsonare._vocal_edit_")
del _rebind_facade_exports
