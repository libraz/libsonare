"""Shared runtime helpers for the libsonare Python binding."""

from __future__ import annotations

import array
import contextlib
import contextvars
import ctypes
import functools
import inspect
import json
import math
import numbers
import operator
import re
from collections.abc import Callable, Iterator, Mapping, Sequence
from typing import (
    Any,
    Literal,
    SupportsIndex,
    TypeAlias,
    TypeGuard,
    TypeVar,
    cast,
    get_args,
    overload,
)

import numpy as np

from ._errors import (
    _BARE_TEXT,
    _malformed_output,
    _refuse,
    _refuse_integer,
    _refuse_shape,
    _refuse_type,
)

# _runtime is the shared re-export hub: feature submodules do
# `from ._runtime import *`, so forward the full C-struct and public type
# surfaces here instead of maintaining a partial hand-written list (an
# incomplete list silently breaks submodules at runtime with NameError).
# The leaf modules below are forwarded the same way; the redundant aliases are
# what marks a re-export to mypy's strict mode.
from ._errors import ErrorCode as ErrorCode
from ._errors import ErrorCodeName as ErrorCodeName
from ._errors import ErrorReason as ErrorReason
from ._errors import SonareError as SonareError
from ._errors import SonareValueError as SonareValueError
from ._ffi import *  # noqa: F403
from ._field_spelling import document_rooted, surface_spelling
from ._narrowing import _FLOAT32_MAX as _FLOAT32_MAX
from ._narrowing import _INT64_MAX as _INT64_MAX
from ._narrowing import _INT64_MIN as _INT64_MIN
from ._narrowing import _float_narrowing_error as _float_narrowing_error
from ._narrowing import _is_number as _is_number
from ._narrowing import _narrow_double as _narrow_double
from ._narrowing import _narrow_float as _narrow_float
from ._narrowing import _narrow_int as _narrow_int
from ._narrowing import _narrowing_error as _narrowing_error
from ._narrowing import _optional_nonzero as _optional_nonzero
from ._narrowing import _resolve_optional_non_negative as _resolve_optional_non_negative
from ._narrowing import _resolve_render_frame as _resolve_render_frame
from ._narrowing import _resolve_sample_bound as _resolve_sample_bound
from ._narrowing import _resolve_time_offset as _resolve_time_offset
from ._narrowing import _resolve_zero_default as _resolve_zero_default
from ._narrowing import _Respelling as _Respelling
from ._narrowing import _respellings as _respellings
from ._narrowing import _SampleBound as _SampleBound
from ._narrowing import _utf8_arg as _utf8_arg
from ._types_enums import _AUTOMATION_CURVES as _AUTOMATION_CURVES
from ._types_enums import _CHANNEL_LAYOUTS as _CHANNEL_LAYOUTS
from ._types_enums import _CHORD_CHROMA_METHODS as _CHORD_CHROMA_METHODS
from ._types_enums import _GENRE_HINTS as _GENRE_HINTS
from ._types_enums import _KEY_MODES as _KEY_MODES
from ._types_enums import _KEY_PROFILES as _KEY_PROFILES
from ._types_enums import _METER_TAPS as _METER_TAPS
from ._types_enums import _NORM_TYPES as _NORM_TYPES
from ._types_enums import _PAN_LAWS as _PAN_LAWS
from ._types_enums import _PAN_MODES as _PAN_MODES
from ._types_enums import _PITCH_TARGET_MODES as _PITCH_TARGET_MODES
from ._types_enums import _SECTION_TYPES as _SECTION_TYPES
from ._types_enums import _SEND_TIMINGS as _SEND_TIMINGS
from ._types_enums import _SIDECHAIN_SOURCE_KINDS as _SIDECHAIN_SOURCE_KINDS
from ._types_enums import _TEMPOGRAM_MODES as _TEMPOGRAM_MODES
from ._types_enums import _WARP_MODES as _WARP_MODES
from ._types_enums import _WINDOW_TYPES as _WINDOW_TYPES
from ._types_enums import ProjectWarpMode as ProjectWarpMode
from .types import *  # noqa: F403

_ERROR_REASON_TOKENS = frozenset(get_args(ErrorReason))

# CLI wrappers can respell selected structured subjects without changing the
# Python API's normal C-to-Python spelling. The scope is one synchronous call.
_CliRefusalSubjects = Mapping[str, str] | Callable[[str], str | None]

_CLI_REFUSAL_SUBJECTS: contextvars.ContextVar[tuple[_CliRefusalSubjects, bool] | None] = (
    contextvars.ContextVar("sonare_cli_refusal_subjects", default=None)
)


@contextlib.contextmanager
def _cli_refusal_subjects(subjects: _CliRefusalSubjects, *, bare: bool = False) -> Iterator[None]:
    token = _CLI_REFUSAL_SUBJECTS.set((subjects, bare))
    try:
        yield
    finally:
        _CLI_REFUSAL_SUBJECTS.reset(token)


def _is_error_reason(value: str) -> TypeGuard[ErrorReason]:
    """Whether ``value`` is a reason token declared by this binding."""
    return value in _ERROR_REASON_TOKENS


_lib: ctypes.CDLL | None = None


def _get_lib() -> ctypes.CDLL:
    global _lib
    if _lib is None:
        _lib = load_library()
    return _lib


def _generic_error(rc: int, *, native_reason: bool = False) -> SonareError:
    """Build the exception for ``rc`` from the code's own generic string."""
    msg = _get_lib().sonare_error_message(_to_c_int32(rc, "rc"))
    text = msg.decode("utf-8") if msg else f"sonare error {rc}"
    return _coded_error(rc, text, native_reason=native_reason)


# A leading ``"<token>: "`` the C layer put on its text, before the entry check.
_LEADING_TOKEN = re.compile(r"([a-z][a-z0-9_]*): ")


def _strip_c_entry(message: str) -> str:
    """Drop a leading ``"<token>: "`` when ``sonare_<token>`` is an exported C entry.

    The public Python entry names itself on the way out, so the C name it called
    must not stay in front of the cause. Other prefixes (a struct or subsystem
    name) are part of the cause and stay.
    """
    match = _LEADING_TOKEN.match(message)
    if match is None:
        return message
    token = match.group(1)
    symbol = token if token.startswith("sonare_") else f"sonare_{token}"
    if not hasattr(_get_lib(), symbol):
        return message
    return message[match.end() :]


@overload
def _coded_error(
    code: int,
    message: str,
    *,
    argument: bool = False,
    native_reason: bool = False,
    shape: Literal[False] = False,
) -> SonareError: ...


@overload
def _coded_error(
    code: int,
    message: str,
    *,
    argument: bool = False,
    native_reason: bool = False,
    shape: bool,
) -> SonareError | TypeError: ...


def _coded_error(
    code: int,
    message: str,
    *,
    argument: bool = False,
    native_reason: bool = False,
    shape: bool = False,
) -> SonareError | TypeError:
    """Build the exception for a C-ABI failure, split by cause.

    InvalidParameter is always a refused caller argument, so it is a
    :class:`SonareValueError` with the plain message, and so is a refusal ``argument``
    marks: a document path inside the mapping the entry wrapped into the document it
    handed the C ABI. Either one marked as a shape error (a wrong type, an unknown key or
    a missing key) raises TypeError; an InvalidParameter one is also a
    :class:`SonareValueError`, the class it had before shape refusals were told apart.
    Every other code is a coded :class:`SonareError`. Either way the
    calling entry prefixes its name on the way out, in place of a C entry name the text
    opened with. Read the thread-local reason only when the caller identifies the error
    as coming from the native call that just failed.
    """
    message = _strip_c_entry(message)
    if shape:
        if code == int(ErrorCode.INVALID_PARAMETER):
            return _refuse_shape(message)
        return _refuse_type(message)
    exc = (
        SonareValueError(message)
        if argument or code == int(ErrorCode.INVALID_PARAMETER)
        else SonareError(code, message)
    )
    if native_reason:
        raw_reason = _get_lib().sonare_last_error_reason()
        if raw_reason is not None:
            reason = raw_reason.decode("utf-8", errors="replace")
            if _is_error_reason(reason):
                if not isinstance(exc, SonareValueError):
                    exc.reason = reason
            else:
                message = f"unknown error reason token: {reason}"
                exc = SonareError(int(ErrorCode.INVALID_FORMAT), message)
    setattr(exc, _BARE_TEXT, message)
    return exc


# SONARE_PRESENCE_SPELLING_PYTHON (sonare_c_types_enums.h): a value left out reads as None.
_PRESENCE_SPELLING_PYTHON = 1
_RefusalSpellings: TypeAlias = Mapping[str, _Respelling] | Callable[[str], _Respelling | None]


def _render_as_given(
    lib: Any,
    root: str | None,
    respelled: _RefusalSpellings | None,
    document_root: str | None = None,
    *,
    typed_document: bool = False,
) -> tuple[str, bool, bool] | None:
    """Render the last parameter refusal under the names, units and None the caller wrote.

    ``root.`` is dropped from each subject under it. A subject ``respelled`` names is then
    replaced by the spelling the caller gave, with its domain in the caller's unit when the
    respelling carries a scale; any other subject takes the refused entry's Python spelling
    from the generated table. A value left out or supplied reads as None / not None. The
    flag is whether a subject lay in the slot of a document the entry built around the
    caller's mapping. None when no parameter refusal is recorded, so the caller keeps the
    message it read.
    """
    count = lib.sonare_last_refusal_subject_count()
    if count == 0:
        return None
    entry = (lib.sonare_last_refusal_entry() or b"").decode("utf-8")
    subjects = []
    scales = []
    in_argument = False
    cli_mapped = False
    cli_subjects, cli_bare = _CLI_REFUSAL_SUBJECTS.get() or ({}, False)
    for index in range(count):
        raw = lib.sonare_last_refusal_subject(_to_c_size_t(index, "index"))
        recorded = (raw or b"").decode("utf-8")
        subject = recorded
        if root is not None:
            head, dot, rest = subject.partition(".")
            if dot and head == root:
                subject = rest
        if isinstance(cli_subjects, Mapping):
            cli_subject = cli_subjects.get(recorded) or cli_subjects.get(subject)
        elif cli_subjects is not None:
            cli_subject = cli_subjects(recorded) or cli_subjects(subject)
        else:
            cli_subject = None
        if callable(respelled):
            given = respelled(subject)
        else:
            given = respelled.get(subject) if respelled else None
        scale = 1.0
        if cli_subject is not None:
            subject = cli_subject
            cli_mapped = cli_bare
            if cli_subjects is not None and not isinstance(cli_subjects, Mapping):
                in_argument = True
        elif given is not None:
            subject = given.name
            scale = 1.0 if given.scale is None else given.scale
        elif document_root is not None:
            subject = f"{document_root}.{subject}" if subject else document_root
            in_argument = True
        elif (
            rooted := document_rooted(entry, recorded, typed_document=typed_document)
            or document_rooted(entry, subject, typed_document=typed_document)
        ) is not None:
            subject = rooted
            in_argument = True
        else:
            subject = surface_spelling(entry, subject)
        subjects.append(_utf8_arg(subject, "subject"))
        scales.append(scale)
    c_scales = (ctypes.c_double * count)(*scales) if any(s != 1.0 for s in scales) else None
    out = ctypes.c_char_p()
    if (
        lib.sonare_last_refusal_render(
            (ctypes.c_char_p * count)(*subjects),
            c_scales,
            _to_c_size_t(count, "count"),
            _PRESENCE_SPELLING_PYTHON,
            ctypes.byref(out),
        )
        != SONARE_OK
    ):
        return None
    try:
        return ctypes.string_at(out).decode("utf-8"), in_argument, cli_mapped
    finally:
        lib.sonare_free_string(out)


def _check(
    rc: int,
    *,
    flattened: str | None = None,
    respelled: _RefusalSpellings | None = None,
    document_root: str | None = None,
    literal_document: bool = False,
    typed_document: bool = False,
) -> None:
    """Check a SonareError return code and raise on failure.

    When the C layer recorded a detailed thread-local message
    (``sonare_last_error_message``), it is preferred over the generic
    ``sonare_error_message(rc)`` fallback so users see the underlying cause.

    This is the single definition of the return-code-to-exception mapping for
    the whole binding; every submodule imports it from here. Audio-thread entry
    points are the one exception and use :func:`_check_realtime` instead.
    ``flattened`` names the C struct parameter whose members the calling entry takes as
    its own keyword arguments; the refusal is rendered without that root. ``respelled``
    maps a subject the entry converted (``start_sample``) to the spelling the caller gave
    (``start_sec``). Both together make the refusal name the argument the caller wrote.
    ``document_root`` names the argument when this call serialized a typed mapping.
    ``literal_document`` keeps the C text for a directly supplied document.
    ``typed_document`` activates the generated whole-document spelling for a mapping
    this call serialized.
    """
    if rc != SONARE_OK:
        lib = _get_lib()
        detail = lib.sonare_last_error_message()
        detail_str = detail.decode("utf-8") if detail else ""
        is_format = rc == int(ErrorCode.INVALID_FORMAT)
        root = document_root if is_format else None
        rendered = (
            None
            if literal_document and is_format
            else _render_as_given(
                lib, flattened, respelled, root, typed_document=typed_document and is_format
            )
        )
        argument = rendered is not None and rendered[1]
        detail_str = (rendered[0] if rendered is not None else "") or detail_str
        if detail_str:
            # A wrong type, unknown key or missing key is a shape refusal on every surface.
            shape = bool(
                (
                    rc == int(ErrorCode.INVALID_PARAMETER)
                    or (typed_document and is_format and argument)
                )
                and lib.sonare_last_refusal_is_shape()
            )
            error = _coded_error(rc, detail_str, argument=argument, native_reason=True, shape=shape)
            if rendered is not None and rendered[2]:
                vars(error)["_cli_error_message"] = detail_str
            raise error
        raise _generic_error(rc, native_reason=True)


def _call_string(fn: Callable[..., int], *args: Any) -> str:
    """Call a C producer of a caller-owned string, raise on failure, and take the string.

    ``fn`` receives ``args`` followed by the ``char**`` output; the string is
    released with ``sonare_free_string`` once decoded.
    """
    out = ctypes.c_char_p()
    _check(fn(*args, ctypes.byref(out)))
    try:
        return ctypes.string_at(out).decode("utf-8")
    finally:
        _get_lib().sonare_free_string(out)


def _last_error(
    default_code: int,
    fallback_message: str,
    *,
    document_root: str | None = None,
    literal_document: bool = False,
) -> SonareError:
    """Build the thread-local error left by a C call that returned a null handle.

    Pointer-returning constructors have no return code, so the code and detail
    come from ``sonare_last_error_code`` / ``sonare_last_error_message``.
    ``default_code`` stands in when the library recorded none, and
    ``fallback_message`` only when it recorded no detail: the entry prefix
    already names the call, so a detail is never wrapped in a second one.
    """
    lib = _get_lib()
    code = int(lib.sonare_last_error_code())
    raw = lib.sonare_last_error_message()
    detail = raw.decode("utf-8", errors="replace") if raw else ""
    is_format = code == int(ErrorCode.INVALID_FORMAT)
    root = document_root if is_format else None
    rendered = None if literal_document and is_format else _render_as_given(lib, None, None, root)
    detail = _strip_c_entry((rendered[0] if rendered is not None else "") or detail)
    return _coded_error(
        code if code != SONARE_OK else default_code,
        detail or fallback_message,
        argument=rendered is not None and rendered[1],
        native_reason=code != SONARE_OK,
    )


def _last_diagnostics() -> list[tuple[str, str, int]]:
    """``(code, message, severity)`` of each diagnostic the last C call published.

    Must run before any later C ABI call can replace the thread-local list.
    """
    lib = _get_lib()
    out: list[tuple[str, str, int]] = []
    for index in range(int(lib.sonare_last_diagnostic_count())):
        entry = SonareDiagnostic()
        _check(lib.sonare_last_diagnostic(_to_c_size_t(index, "index"), ctypes.byref(entry)))
        out.append(
            (
                (entry.code or b"").decode("utf-8"),
                (entry.message or b"").decode("utf-8"),
                int(entry.severity),
            )
        )
    return out


def _joined_names(raw: bytes | None, what: str) -> list[str]:
    """Split the ``\n``-joined list a never-NULL C name getter returned.

    Those getters return an empty string on failure as well as for an empty set,
    so an empty result with a recorded error raises it. Call it directly after
    the getter, before any other C-ABI call.
    """
    if not raw:
        if int(_get_lib().sonare_last_error_code()) != SONARE_OK:
            raise _last_error(int(ErrorCode.UNKNOWN), what)
        return []
    return [name for name in raw.decode("utf-8").split("\n") if name]


def _check_realtime(rc: int, *, reason: ErrorReason | None = None) -> None:
    """Check a return code from an audio-thread C entry point.

    Audio-thread entry points -- the engine block-render calls and the realtime
    voice changer's process / latency calls -- neither clear nor record the
    thread-local detail message, because first-touch TLS setup would break
    their no-allocation contract. After one of them fails, that slot still
    holds whatever an earlier control-thread call left behind, which
    ``sonare_c_types_functions.h`` states must not be read as belonging to the
    failed call.

    So this maps the code through ``sonare_error_message`` only. Reporting the
    stale detail instead described an unrelated call: a channel-count mismatch
    in the voice changer surfaced as a previous STFT's error text, which is
    both wrong and intermittent, since it depends on the call history rather
    than on the failure. An entry with one documented cause may supply that
    fixed reason for ``INVALID_STATE`` without reading the thread-local slot.
    """
    if rc != SONARE_OK:
        error = _generic_error(rc)
        if rc == int(ErrorCode.INVALID_STATE) and reason is not None:
            error.reason = reason
        raise error


def _validate_samples(
    samples: object,
    *,
    scan: bool = True,
    arg_name: str = "samples",
    allow_empty: bool = False,
    window: tuple[int, int] | None = None,
) -> np.ndarray:
    """Coerce ``samples`` to a contiguous float32 buffer and apply input guards.

    Rejects empty buffers with :class:`SonareValueError` and scans for NaN / Inf,
    raising :class:`SonareValueError` on the first offending index. ``scan=False``
    is only for a buffer whose own encoding uses a non-finite value to mean
    something (see ``shape_only`` on :func:`_guard_buffer`).

    The coercion runs first, so a bad type or a rank other than 1 is named as
    such by :func:`_as_float32_buffer` and never reaches the scan. That
    ordering is what keeps the NaN / Inf message true: it is only ever raised
    for a buffer that really holds a non-finite sample.

    ``allow_empty`` skips only the emptiness check, for a caller that inspects
    several buffers together and reports "nothing to work on" once rather than
    per buffer. The non-finite scan is unaffected — it is a no-op on an empty
    buffer — so the NaN / Inf message stays defined in this one place.

    ``window`` is ``(start, length)`` for an entry point that reads one span of
    the buffer rather than all of it. It narrows the non-finite scan to that
    span, clamped to the buffer, and leaves the emptiness check covering the
    whole thing — the contract the C ABI states for its windowed calls, and the
    cost model they promise: per call the scan is bounded by the window, not by
    the buffer an analyzer is polling. The reported index stays absolute.
    """
    buf = _as_float32_buffer(samples, arg_name=arg_name)
    length = int(buf.shape[0])
    if not allow_empty and length == 0:
        raise _refuse(f"{arg_name} must not be empty")
    if scan:
        start, stop = 0, length
        if window is not None:
            start = min(max(window[0], 0), length)
            stop = min(start + max(window[1], 0), length)
        # `np.isfinite` is vectorised C, so this stays cheap relative to the
        # actual DSP call but lets us surface the *index* of the bad value.
        finite = np.isfinite(buf[start:stop])
        if not bool(finite.all()):
            bad = start + int(np.argmin(finite))
            # NumPy converts a None element to NaN; name what the caller passed.
            if not isinstance(samples, np.ndarray) and _element_is_none(samples, bad):
                raise _refuse(f"{arg_name}[{bad}] is None, not a number")
            raise _refuse(f"{arg_name} contains a non-finite sample at index {bad}")
    return buf


_GuardedFn = TypeVar("_GuardedFn", bound=Callable[..., Any])
_T = TypeVar("_T")


def _guard_buffer(
    *arg_names: str, shape_only: tuple[str, ...] = ()
) -> Callable[[_GuardedFn], _GuardedFn]:
    """Preflight the named sample-buffer arguments of a facade function.

    Names given in ``shape_only`` are coerced and checked for emptiness like the
    rest, but their values are not scanned. That is for an argument whose own
    encoding uses a non-finite value to mean something -- an F0 contour spells a
    frame with no pitch that way -- where refusing it would refuse a measurement
    rather than a mistake.

    Runs :func:`_validate_samples` on each named argument before the wrapped
    call, so an empty or non-finite buffer raises :class:`SonareValueError`
    naming both the facade function and the offending argument instead of the
    bare ``[4] Invalid parameter`` the C ABI reports for the same input.

    The validated buffer replaces the caller's argument before the body runs, so
    the bytes the C ABI receives are the ones that were checked and each call
    coerces at most once. It is a contiguous float32 1-D ndarray; every body
    already funnels its buffer through the same helper, for which that is the
    zero-copy case.

    Arguments are resolved through the wrapped function's signature, so both
    call styles keep working — the librosa mirrors and the realtime event
    packers are positional by design. A name the call never supplied (an
    optional buffer left at its default) is skipped.

    The wrapper is built with :func:`functools.wraps`, so ``__doc__``,
    ``__module__`` and the introspected signature survive decoration; the
    ``.pyi`` stubs and :func:`libsonare._facade.rebind_facade_exports` both
    depend on that.
    """

    def decorate(fn: _GuardedFn) -> _GuardedFn:
        signature = inspect.signature(fn)

        @functools.wraps(fn)
        def guarded(*args: Any, **kwargs: Any) -> Any:
            bound = signature.bind_partial(*args, **kwargs)
            coerced = False
            for arg_name in (*arg_names, *shape_only):
                if arg_name in bound.arguments:
                    # Hand the body the buffer that was just validated, not the
                    # caller's original. Discarding it made every non-contiguous
                    # or non-float32 input pay for the full `np.asarray` walk and
                    # the float32 allocation twice — once here and once in the
                    # body's own `_to_c_float_array` — and left the bytes the C
                    # ABI actually receives one conversion removed from the ones
                    # that were checked.
                    bound.arguments[arg_name] = _validate_samples(
                        bound.arguments[arg_name],
                        scan=arg_name not in shape_only,
                        arg_name=arg_name,
                    )
                    coerced = True
            if not coerced:
                return fn(*args, **kwargs)
            return fn(*bound.args, **bound.kwargs)

        return cast(_GuardedFn, guarded)

    return decorate


def _validate_scalar(value: float, arg_name: str) -> float:
    """Reject a non-number, NaN or Inf scalar input, naming the argument.

    The float32 range is not checked here -- :func:`_narrow_float` does that
    where the value is converted. This is :func:`_narrow_double`: a non-number
    (a ``bool`` or a numeric string included) is a ``TypeError``, a NaN, an
    infinity or an integer too large for a double a :class:`SonareValueError`.
    """
    return _narrow_double(value, arg_name)


def _element_is_none(samples: object, index: int) -> bool:
    """Whether ``samples[index]`` is ``None``, for a sequence that can be indexed."""
    try:
        return samples[index] is None  # type: ignore[index]
    except (TypeError, IndexError, KeyError):
        return False


def _is_array_like(value: object) -> bool:
    """Whether ``value`` is a container NumPy reads as an array, not a Python scalar or text.

    A NumPy scalar counts as array-like: it reads as a rank-0 array.
    """
    if isinstance(value, (str, bytes, bytearray)):
        return False
    return (
        isinstance(value, (np.ndarray, Sequence, array.array, memoryview, range))
        or hasattr(value, "__array__")
        or hasattr(value, "__array_interface__")
    )


def _not_a_buffer(samples: object, arg_name: str) -> TypeError | SonareValueError:
    """Build the rejection for an input that does not read as a numeric buffer.

    A value that is not array-like at all (``None``, a Python scalar, text, a mapping, a
    generator) is a wrong type; an array-like whose shape or elements cannot make a numeric
    buffer is a wrong value.
    """
    message = f"{arg_name} must be a sequence of numbers or a numpy array"
    return _refuse(message) if _is_array_like(samples) else _refuse_type(message)


def _integer_samples(arg_name: str) -> TypeError:
    """Build the rejection for a typed buffer whose elements are integers or booleans.

    Integer audio is PCM with an implied full scale, so a plain cast would read
    16-bit codes as amplitudes up to 32767; the caller has to scale it.
    """
    return _refuse_type(
        f"{arg_name} must have a floating dtype (float32 or float64); "
        "scale integer PCM to [-1, 1] first"
    )


def _past_float32_range(samples: object, arg_name: str) -> SonareValueError:
    """Build the rejection for an element the float32 cast turned into an infinity.

    Reported through the same builder the scalar conversions use, because it is
    the same refusal: a finite number the target type cannot hold. Letting the
    cast stand instead named the result rather than the cause -- the caller's
    buffer held no infinity until this conversion produced one, and the
    finiteness check downstream then reported one at the caller's index.

    Only reached once the cast has already overflowed, so locating the element
    costs a pass on the failing path rather than on every call.
    """
    element = arg_name
    try:
        wide = np.asarray(samples, dtype=np.float64).reshape(-1)
    except (OverflowError, TypeError, ValueError):
        # Too wide for a double either, so there is no index to read it at.
        return _refuse(f"{_float_narrowing_error(element)}")
    outside = np.isfinite(wide) & (np.abs(wide) > _FLOAT32_MAX)
    if outside.any():
        element = f"{arg_name}[{int(np.argmax(outside))}]"
    return _refuse(f"{_float_narrowing_error(element)}")


def _not_one_dimensional(array: np.ndarray, arg_name: str) -> SonareValueError:
    """Build the rejection for a buffer of the wrong rank, naming its shape."""
    return _refuse(
        f"{arg_name} must be a 1-D buffer, not ndim={array.ndim} "
        f"shape={tuple(array.shape)}: downmix a (frames, channels) read along axis 1, "
        f"or flatten a row-major matrix argument, before passing it"
    )


def _as_float32_buffer(samples: object, *, arg_name: str = "samples") -> np.ndarray:
    """Coerce ``samples`` to a contiguous ``float32`` 1-D numpy buffer.

    Zero-copy when the input is already a contiguous ``float32`` ndarray; one
    bulk C-level copy otherwise (``np.ascontiguousarray`` for non-contig
    float32 input, ``np.asarray`` for a sized sequence — list, tuple,
    ``array.array``, ``range``, ``memoryview``).

    An input NumPy cannot turn into a numeric buffer is rejected here -- a
    ``TypeError`` when it is not array-like at all, :class:`SonareValueError`
    when an array-like's shape or elements are wrong -- so no caller sees a bare
    NumPy error from inside the binding. A generator is the case worth naming: it is not a
    sequence, ``np.asarray`` wraps it in a 0-d object array, and the float cast
    then fails — it has never been convertible, whatever a reader might assume
    from the iterable-sounding parameter name.

    Anything that does not coerce to rank 1 is rejected here too, and this is
    the only place in the binding that decides it. Flattening instead is silent
    and wrong in both directions: a ``(frames, 2)`` stereo read — what
    ``soundfile`` hands back — becomes an interleaved mono buffer of twice the
    frame count, which analyses as an octave-low pitch, a halved tempo and a
    doubled loudness with nothing to indicate it; and a matrix argument
    supplied as a transposed 2-D array flattens in the wrong order while still
    passing the entry point's ``rows * columns`` length check. A rank the
    caller did not intend must therefore be named, not repaired.

    A rank-0 result is the ``None`` case: NumPy turns ``None`` into
    ``array(nan)``, so without this it reached the non-finite scan and was
    reported as a NaN sample at index 0 — sending the caller to look at audio
    data for a bug in whatever produced the ``None``.

    A typed buffer (ndarray, ``array.array``, ``memoryview``) with an integer or
    boolean element type is a ``TypeError``: its values are PCM codes, not
    amplitudes. A list of Python numbers carries no element type and is cast.

    ``arg_name`` only shapes those messages, so a rejection names
    the argument the caller passed exactly as :func:`_validate_samples` does.
    """
    if isinstance(samples, (array.array, memoryview)):
        typed = np.asarray(samples)
        if typed.dtype.kind in "biu":
            raise _integer_samples(arg_name)
    if isinstance(samples, np.ndarray):
        if samples.dtype.kind in "biu":
            raise _integer_samples(arg_name)
        if (
            samples.dtype == np.float32
            and samples.flags["C_CONTIGUOUS"]
            and samples.flags["WRITEABLE"]
            and samples.ndim == 1
        ):
            return samples
        if samples.ndim != 1:
            raise _not_one_dimensional(samples, arg_name)
        # Read-only float32 arrays (e.g. from ``np.frombuffer``, mmap, or
        # ``setflags(write=False)``) are harmless to the C library (samples are
        # taken as ``const``) but ``ctypes.from_buffer`` requires a *writable*
        # buffer. ``np.ascontiguousarray`` returns a read-only array unchanged,
        # so force a fresh writable copy in that case; otherwise take the cheap
        # single-pass cast path.
        # Raised rather than warned: the cast folds a finite value past the
        # float32 ceiling onto an infinity, which reads downstream as one the
        # caller passed.
        try:
            with np.errstate(over="raise"):
                buf = np.ascontiguousarray(samples, dtype=np.float32)
        except FloatingPointError as exc:
            raise _past_float32_range(samples, arg_name) from exc
        if not buf.flags["WRITEABLE"]:
            buf = np.array(buf, dtype=np.float32, copy=True, order="C")
        return buf
    # list / tuple / array.array / range / memoryview → bulk-convert via NumPy's
    # vectorised C path (orders of magnitude faster than `(c_float*N)(*seq)`).
    try:
        with np.errstate(over="raise"):
            converted = np.asarray(samples, dtype=np.float32)
    except (FloatingPointError, OverflowError) as exc:
        # An int too wide for a double raises rather than overflowing, and it is
        # the same refusal: a number this buffer's element type cannot hold.
        raise _past_float32_range(samples, arg_name) from exc
    except (TypeError, ValueError) as exc:
        raise _not_a_buffer(samples, arg_name) from exc
    if converted.ndim == 0:
        # ``None`` and bare scalars land here; report the type that was passed
        # rather than the rank, which says nothing about what to fix.
        raise _not_a_buffer(samples, arg_name)
    if converted.ndim != 1:
        raise _not_one_dimensional(converted, arg_name)
    buf = np.ascontiguousarray(converted)
    # A read-only buffer (a memoryview over bytes) comes back as a view, and
    # `ctypes.from_buffer` needs a writable one.
    if not buf.flags["WRITEABLE"]:
        buf = np.array(buf, dtype=np.float32, copy=True, order="C")
    return buf


def _require_instance(value: object, expected: type[_T], name: str) -> _T:
    """Return ``value`` if it is an ``expected``, else raise the wrong-type ``TypeError``."""
    if not isinstance(value, expected):
        raise _refuse_type(f"{name} must be a {expected.__name__}")
    return value


def _not_planar_channels(subject: str, *, wrong_type: bool = False) -> TypeError | SonareValueError:
    """Build the rejection for a channels argument that is not a planar buffer.

    ``wrong_type`` marks a value that is not array-like at all; an array-like of
    the wrong rank (a flat sample list, a 1-D or 3-D array) is a wrong shape.
    """
    message = (
        f"{subject} must be a sequence of 1-D channel buffers or a 2-D (channels, frames) array"
    )
    return _refuse_type(message) if wrong_type else _refuse(message)


def _planar_channel_arrays(
    channels: Sequence[Sequence[float] | np.ndarray] | np.ndarray,
    *,
    subject: str = "channels",
) -> tuple[list[ctypes.Array[ctypes.c_float]], ctypes.Array[Any], int]:
    """Marshal equal-length planar channels into ctypes arrays and a pointer table.

    One shared implementation for every planar-channel entry point: the realtime
    process path, clip-page supply, and clip marshalling each used to build
    ``(c_float * frames)(*channel)``, which unpacks every sample through Python
    varargs -- roughly 8192 conversions and a tuple build per 4096-frame stereo
    page, against one bulk copy here. Two of the three kept doing that after the
    third was fixed, which is why this lives in one place now.

    Each channel gets a private writable buffer, so a C call that writes its
    output back into these planes cannot reach the caller's array, and the numpy
    backing is pinned to the ctypes object so it outlives the call.

    A sequence of channel buffers and a 2-D ``(channels, frames)`` ndarray are
    both accepted -- the array is exactly the planar shape this API models, and
    it iterates as its channel rows. Every emptiness test here is an explicit
    length test: truthiness of the outer object raised NumPy's own ambiguous
    error for an array, and truthiness of a ``(1, 1)`` array split on the sample
    value it stored rather than on any size.

    ``subject`` names the argument in every rejection raised here, including the
    per-channel rank check, so a 2-D channel reports the name the caller used
    rather than the coercion helper's default.
    """
    if isinstance(channels, np.ndarray):
        if channels.ndim != 2:
            raise _not_planar_channels(subject)
        channel_count = int(channels.shape[0])
    elif not _is_array_like(channels):
        raise _not_planar_channels(subject, wrong_type=True)
    else:
        try:
            channel_count = len(channels)
        except TypeError as exc:
            # An array-like with no length (a NumPy scalar) is a rank-0 array.
            raise _not_planar_channels(subject) from exc
    if channel_count == 0:
        raise _refuse(f"{subject} must not be empty")
    arrays: list[ctypes.Array[ctypes.c_float]] = []
    frame_count = -1
    for channel in channels:
        if isinstance(channel, (numbers.Real, np.number)):
            # A flat sample list is an array of the wrong rank, not a wrong type.
            raise _not_planar_channels(subject)
        buf = _as_float32_buffer(channel, arg_name=subject)
        # A list/tuple is already converted into a fresh array, as is an ndarray cast from
        # another dtype; anything else may still alias the caller's memory.
        if not (
            isinstance(channel, (list, tuple))
            or (isinstance(channel, np.ndarray) and not np.shares_memory(buf, channel))
        ):
            buf = np.array(buf, dtype=np.float32, copy=True, order="C")
        if frame_count < 0:
            # The frame count comes from the first coerced plane, so the rank
            # check runs before anything reads a length off a non-buffer.
            frame_count = int(buf.shape[0])
            if frame_count == 0:
                raise _refuse(f"{subject} must not be empty")
        elif int(buf.shape[0]) != frame_count:
            raise _refuse(f"all {subject} must have the same length")
        c_array = (ctypes.c_float * frame_count).from_buffer(buf)
        c_array._np_backing = buf  # type: ignore[attr-defined]
        arrays.append(c_array)
    ptr_type = ctypes.POINTER(ctypes.c_float) * len(arrays)
    ptrs = ptr_type(*[ctypes.cast(array, ctypes.POINTER(ctypes.c_float)) for array in arrays])
    return arrays, ptrs, frame_count


def _to_c_byte_array(data: object, name: str) -> tuple[ctypes.Array[ctypes.c_uint8], int]:
    """Copy a byte-buffer argument once into a ctypes byte array and return it with its size.

    Anything other than ``bytes``, ``bytearray`` or ``memoryview`` is refused by type before
    anything is allocated, so an ``int`` never becomes that many zero bytes.
    """
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise _refuse_type(f"{name} must be bytes, bytearray or memoryview")
    view = memoryview(data)
    if not view.c_contiguous:
        view = memoryview(view.tobytes())
    view = view.cast("B")
    size = view.nbytes
    return (ctypes.c_uint8 * size).from_buffer_copy(view), size


def _to_c_float_array(
    samples: Sequence[float] | list[float] | np.ndarray,
    *,
    arg_name: str = "samples",
) -> tuple[ctypes.Array[ctypes.c_float], int]:
    """Convert a sample sequence to a ctypes float array (zero-copy when possible).

    The returned ctypes array shares memory with an internal numpy buffer when
    the input is already a contiguous ``float32`` ndarray, eliminating the
    per-element Python→C marshalling that used to dominate hot paths like
    :class:`RealtimeVoiceChanger.process_mono` (128 samples / 2.9 ms at 44.1 kHz).

    A reference to the backing buffer is attached to the returned ctypes
    array via ``_np_backing`` so it cannot be collected while the C call is
    in flight.

    ``arg_name`` is forwarded to :func:`_as_float32_buffer`, so a
    call site coercing an unvalidated buffer under another name reports that
    name instead of this helper's ``samples`` default.
    """
    buf = _as_float32_buffer(samples, arg_name=arg_name)
    length = int(buf.shape[0])
    if length == 0:  # noqa: SIM108
        # `from_buffer` rejects zero-length buffers on some platforms; fall
        # back to a freshly allocated empty array.
        c_array = (ctypes.c_float * 0)()
    else:
        c_array = (ctypes.c_float * length).from_buffer(buf)
    # Defensive: pin the numpy buffer to the ctypes object so callers that
    # only retain ``c_array`` cannot accidentally drop the underlying memory.
    setattr(c_array, "_np_backing", buf)  # noqa: B010 -- ctypes arrays allow dynamic pinning.
    return c_array, length


def _not_two_dimensional(array: np.ndarray, arg_name: str) -> SonareValueError:
    """Build the rejection for a matrix argument of the wrong rank, naming its shape."""
    return _refuse(
        f"{arg_name} must be a 2-D array (rows, cols), not ndim={array.ndim} "
        f"shape={tuple(array.shape)}"
    )


def _validate_matrix(
    values: object,
    *,
    arg_name: str,
    scan: bool = True,
    allow_empty: bool = False,
) -> np.ndarray:
    """Coerce ``values`` to a C-contiguous ``float32`` array of shape ``(rows, cols)``.

    The rank is decided first and named, then the elements get the same
    emptiness, range and non-finite refusals as a sample buffer, so a matrix is
    never accepted on terms a vector would not be.
    """
    try:
        raw = values if isinstance(values, np.ndarray) else np.asarray(values)
    except (TypeError, ValueError) as exc:
        raise _not_a_buffer(values, arg_name) from exc
    if raw.ndim == 0:
        raise _not_a_buffer(values, arg_name)
    if raw.ndim != 2:
        raise _not_two_dimensional(raw, arg_name)
    if raw.dtype.kind not in "biuf":
        raise _not_a_buffer(values, arg_name)
    flat = _validate_samples(
        np.ascontiguousarray(raw).reshape(-1),
        arg_name=arg_name,
        scan=scan,
        allow_empty=allow_empty,
    )
    return flat.reshape(raw.shape)


def _to_c_float_matrix(
    values: object,
    *,
    arg_name: str,
    scan: bool = True,
    allow_empty: bool = False,
) -> tuple[ctypes.Array[ctypes.c_float], int, int]:
    """Marshal a 2-D matrix as a row-major C buffer plus its ``(rows, cols)``."""
    matrix = _validate_matrix(values, arg_name=arg_name, scan=scan, allow_empty=allow_empty)
    c_array, _ = _to_c_float_array(matrix.reshape(-1), arg_name=arg_name)
    return c_array, int(matrix.shape[0]), int(matrix.shape[1])


def _from_c_float_matrix(array: object, rows: int, cols: int) -> np.ndarray:
    """Copy a row-major C ``float*`` of ``rows * cols`` values into a ``(rows, cols)`` ndarray."""
    return _from_c_float_array(array, rows * cols).reshape(rows, cols)


def _from_c_float_columns(array: object, count: int, cols: int) -> np.ndarray:
    """Copy ``count`` row-major C floats into a ``(count // cols, cols)`` ndarray.

    For results whose row count is not known to the caller; only the frame count is.
    """
    return _from_c_float_array(array, count).reshape(count // cols if cols > 0 else 0, cols)


def _to_c_float_array_owned(
    samples: Sequence[float] | list[float] | np.ndarray,
    *,
    arg_name: str = "samples",
) -> tuple[ctypes.Array[ctypes.c_float], int]:
    """Like :func:`_to_c_float_array`, but always over a fresh writable copy.

    Use this for C entry points that mutate the buffer in place: unlike
    :func:`_to_c_float_array` (which shares memory with a contiguous ``float32``
    ndarray for speed), this never aliases the caller's array, so processing
    cannot overwrite the input. The single bulk copy is negligible next to the
    DSP work these offline/streaming calls perform.
    """
    buf = np.array(
        _as_float32_buffer(samples, arg_name=arg_name),
        dtype=np.float32,
        copy=True,
        order="C",
    )
    length = int(buf.shape[0])
    if length == 0:  # noqa: SIM108
        c_array = (ctypes.c_float * 0)()
    else:
        c_array = (ctypes.c_float * length).from_buffer(buf)
    setattr(c_array, "_np_backing", buf)  # noqa: B010 -- ctypes arrays allow dynamic pinning.
    return c_array, length


def _present_count(value: int, has: int) -> int | None:
    """A count the C result reports beside a ``has_`` flag, ``None`` where the flag is clear."""
    return int(value) if has else None


def _measured(value: float) -> float | None:
    """A scalar result as a float, ``None`` where the core did not measure it (NaN)."""
    value = float(value)
    return None if math.isnan(value) else value


def _unmeasured_as_nan(value: float | None) -> float:
    """A measured value handed back to the library: ``None`` is the NaN the core wrote."""
    return math.nan if value is None else value


def _measured_level(value: float) -> float | None:
    """A level as a float, ``None`` where the core did not measure it (NaN).

    Silence stays ``-inf``: it is a measurement, not an absence.
    """
    return _measured(value)


def _from_c_float_array(array: object, count: int) -> np.ndarray:
    """Copy a C ``float*`` (or fixed-length ``c_float * N`` array) into numpy.

    Accepts either a ``ctypes.Array`` (e.g. ``(c_float * N)``) or a
    ``POINTER(c_float)`` and returns an independent ``float32`` ndarray
    (``copy=True`` semantics) so callers may safely free the C-side
    allocation immediately afterwards.
    """
    if count <= 0:
        return np.empty(0, dtype=np.float32)
    if isinstance(array, ctypes.Array):
        # `np.frombuffer` on a `(c_float * N)` shares memory; `.copy()` makes
        # the returned array safe to outlive the source ctypes buffer.
        floats = np.frombuffer(memoryview(array), dtype=np.float32, count=count)
        return cast(np.ndarray, floats.copy())
    # POINTER(c_float) path: materialise a fixed-size view at the same address.
    ptr = cast(Any, array)
    arr_type = ctypes.c_float * count
    view = arr_type.from_address(ctypes.addressof(ptr.contents))
    return cast(np.ndarray, np.frombuffer(memoryview(view), dtype=np.float32, count=count).copy())


def _from_c_int_array(array: object, count: int) -> np.ndarray:
    """Copy a C ``int32*`` (or fixed-length ``c_int32 * N`` array) into numpy.

    Integer mirror of :func:`_from_c_float_array`: accepts a ``ctypes.Array``
    or ``POINTER(c_int32)`` and returns an independent ``int32`` ndarray so the
    C-side allocation may be freed immediately afterwards.
    """
    if count <= 0:
        return np.empty(0, dtype=np.int32)
    if isinstance(array, ctypes.Array):
        ints = np.frombuffer(memoryview(array), dtype=np.int32, count=count)
        return cast(np.ndarray, ints.copy())
    ptr = cast(Any, array)
    arr_type = ctypes.c_int32 * count
    view = arr_type.from_address(ctypes.addressof(ptr.contents))
    return cast(np.ndarray, np.frombuffer(memoryview(view), dtype=np.int32, count=count).copy())


def _reject_unrepresentable_int32(values: np.ndarray, name: str) -> None:
    """Refuse an element the ``int32`` cast would change into another legal one.

    The array counterpart of :func:`_narrow_int`, vectorised so the bulk path it
    guards stays a bulk path. It exists because the cast is silent in both
    directions a caller can reach: ``1000.7`` becomes the sample index ``1000``
    and ``2**31`` becomes ``-2**31``, and the C ABI takes ``const int*``, so
    nothing downstream can tell either from a value the caller meant.

    Each refusal names the index and the property that element actually lacks,
    rather than reporting the whole array under one name.
    """
    if values.size == 0:
        return
    if values.dtype.kind == "f":
        unusable = ~np.isfinite(values)
        if unusable.any():
            raise _refuse(f"{name}[{int(np.argmax(unusable))}] must be an integer")
        fractional = values != np.trunc(values)
        if fractional.any():
            raise _refuse(f"{name}[{int(np.argmax(fractional))}] must be an integer")
    elif values.dtype.kind not in "iub":
        # A Python int too wide for int64 arrives as object dtype. It IS an
        # integer, so the range refusal below has to be the one that reports it.
        try:
            values = np.array([operator.index(v) for v in values.ravel()], dtype=object)
        except TypeError as exc:
            raise _refuse(f"{name} must hold integers") from exc
    outside = (values < _C_INT_MIN) | (values > _C_INT_MAX)
    if outside.any():
        raise _refuse(
            f"{name}[{int(np.argmax(outside))}] must be an integer within "
            f"[{_C_INT_MIN}, {_C_INT_MAX}]"
        )


IntSamples: TypeAlias = Sequence[int] | list[int] | np.ndarray[Any, Any]
"""Integer samples or flags: a sequence of ints, or an integer NumPy array."""


def _to_c_int_array(
    values: IntSamples, name: str = "values"
) -> tuple[ctypes.Array[ctypes.c_int32], int]:
    # Bulk-marshal via NumPy's vectorised C path instead of `(c_int32*N)(*seq)`,
    # which unpacks every element through Python varargs (mirrors the
    # zero-copy rewrite of `_to_c_float_array`).
    source = np.asarray(values)
    # Checked before the cast rather than after, which is where the fold happens.
    _reject_unrepresentable_int32(source, name)
    buf = np.ascontiguousarray(source.astype(np.int32, copy=False)).reshape(-1)
    # `ctypes.from_buffer` needs a *writable* buffer, and `ascontiguousarray`
    # hands a read-only int array back unchanged (`np.frombuffer`, mmap,
    # `setflags(write=False)`), so force a fresh writable copy in that case —
    # mirrors the float path in `_as_float32_buffer`.
    if not buf.flags["WRITEABLE"]:
        buf = np.array(buf, dtype=np.int32, copy=True, order="C").reshape(-1)
    length = int(buf.shape[0])
    if length == 0:  # noqa: SIM108
        c_array = (ctypes.c_int32 * 0)()
    else:
        c_array = (ctypes.c_int32 * length).from_buffer(buf)
    # Pin the numpy buffer so the backing memory outlives the C call.
    setattr(c_array, "_np_backing", buf)  # noqa: B010 -- ctypes arrays allow dynamic pinning.
    return c_array, length


# Bounds are measured from the host's ctypes rather than assumed, so the size_t
# ceiling is the one the loaded library actually uses.
_SIZE_T_MAX = (1 << (ctypes.sizeof(ctypes.c_size_t) * 8)) - 1
_UINT_MAX = (1 << (ctypes.sizeof(ctypes.c_uint) * 8)) - 1
# Fixed-width, unlike the two above: a uint32_t field is 32 bits on every host.
_UINT8_MAX = 2**8 - 1
_UINT16_MAX = 2**16 - 1
_UINT32_MAX = 2**32 - 1


def _to_c_int(value: object, name: str) -> ctypes.c_int:
    """Narrow a caller-supplied integer onto a C ``int``; see :func:`_narrow_int`."""
    return ctypes.c_int(_narrow_int(value, name, _C_INT_MIN, _C_INT_MAX))


def _to_c_int32(value: object, name: str) -> ctypes.c_int32:
    """Narrow a caller-supplied integer onto ``int32_t``; see :func:`_narrow_int`."""
    return ctypes.c_int32(_narrow_int(value, name, _C_INT_MIN, _C_INT_MAX))


def _to_c_int64(value: object, name: str) -> ctypes.c_int64:
    """Narrow a caller-supplied integer onto ``int64_t``; see :func:`_narrow_int`."""
    return ctypes.c_int64(_narrow_int(value, name, _INT64_MIN, _INT64_MAX))


def _to_c_uint(value: object, name: str) -> ctypes.c_uint:
    """Narrow a caller-supplied integer onto ``unsigned``; see :func:`_narrow_int`."""
    return ctypes.c_uint(_narrow_int(value, name, 0, _UINT_MAX))


def _to_c_uint32(value: object, name: str) -> ctypes.c_uint32:
    """Narrow a caller-supplied integer onto ``uint32_t``; see :func:`_narrow_int`."""
    return ctypes.c_uint32(_narrow_int(value, name, 0, _UINT32_MAX))


def _bool_flag(value: object, name: str) -> int:
    """Map a ``bool`` to the C 0/1 flag; an ``int`` is refused rather than read as truth."""
    if not isinstance(value, (bool, np.bool_)):
        raise _refuse_type(f"{name} must be a bool")
    return int(value)


def _optional_positive_int(value: object, name: str, hi: int) -> int:
    """Map an optional count or id onto a C field whose ``0`` means "not given".

    ``None`` is that ``0``. An explicit 0 is refused rather than read as absent,
    because 0 is not a value the field can hold for itself.
    """
    if value is None:
        return 0
    return _narrow_int(value, name, 1, hi)


def _to_c_uint16(value: object, name: str) -> ctypes.c_uint16:
    """Narrow a caller-supplied integer onto ``uint16_t``; see :func:`_narrow_int`."""
    return ctypes.c_uint16(_narrow_int(value, name, 0, _UINT16_MAX))


def _to_c_uint8(value: object, name: str) -> ctypes.c_uint8:
    """Narrow a caller-supplied integer onto ``uint8_t``; see :func:`_narrow_int`."""
    return ctypes.c_uint8(_narrow_int(value, name, 0, _UINT8_MAX))


def _to_c_size_t(value: object, name: str) -> ctypes.c_size_t:
    """Narrow a caller-supplied integer onto ``size_t``; see :func:`_narrow_int`."""
    return ctypes.c_size_t(_narrow_int(value, name, 0, _SIZE_T_MAX))


def _to_c_float(value: object, name: str) -> ctypes.c_float:
    """Narrow a caller-supplied number onto a C ``float``; see :func:`_narrow_float`."""
    return ctypes.c_float(_narrow_float(value, name))


def _to_c_double(value: object, name: str) -> ctypes.c_double:
    """Narrow a caller-supplied number onto a C ``double``; see :func:`_narrow_double`."""
    return ctypes.c_double(_narrow_double(value, name))


def _tuning_arg(tuning_cents: float | str) -> tuple[float, int]:
    """Split a ``tuning_cents`` argument into the C pair ``(tuning_cents, tuning_auto)``.

    A number is cents in ``[-50, 50)``; ``"auto"`` asks the analysis to measure it.
    """
    if isinstance(tuning_cents, str):
        if tuning_cents != "auto":
            raise _refuse("tuning_cents must be a number or 'auto'")
        return 0.0, 1
    return tuning_cents, 0


_C_INT_MAX = 2**31 - 1
_C_INT_MIN = -(2**31)


def _int_refusal(value: object, arg_name: str, domain: str) -> TypeError | SonareValueError:
    """Word a refusal :func:`_narrow_int` raised, keeping its two halves apart.

    The shared predicate words a bad type and a value out of range identically.
    The validators below name a non-integer as such (a ``TypeError`` when it is
    not a number at all) and name everything else against ``domain``, which
    states the field's whole accepted range rather than only the C type's.
    """
    if isinstance(value, bool) or not isinstance(value, SupportsIndex):
        message = f"{arg_name} must be an integer"
        return _refuse_integer(arg_name, message) if _is_number(value) else _refuse_type(message)
    return _refuse_integer(arg_name, f"{arg_name} {domain}")


def _validate_c_int_field(value: object, arg_name: str) -> int:
    """Narrow a config field onto a C ``int``, refusing anything that would wrap.

    Takes ``object``, like the :func:`_narrow_int` it wraps: refusing a value
    that is not an integer is the job, so a parameter annotated ``int`` would
    promise the callers had already done it.

    ctypes truncates on assignment to a ``c_int32`` field, so a value past the
    signed range reaches the core as a different, legal number instead of being
    refused: ``2**32`` arrives as 0, which every field of the versioned configs
    reads as "keep the default", and ``2**32 + 1`` arrives as 1. Either way the
    call succeeds having used a setting the caller never asked for.

    The check is :func:`_narrow_int`, the one the ``_to_c_*`` readers run, so
    this cannot come to accept a different set of values than they do; only the
    wording is this field's own.

    Args:
        value: Requested field value.
        arg_name: Keyword name, named in the error message.

    Returns:
        The value as a plain ``int``.

    Raises:
        TypeError: If the value is not a number.
        SonareValueError: If the value does not fit.
    """
    try:
        return _narrow_int(value, arg_name, _C_INT_MIN, _C_INT_MAX)
    except (TypeError, SonareValueError) as exc:
        raise _int_refusal(
            value, arg_name, f"must be an integer in [{_C_INT_MIN}, {_C_INT_MAX}]"
        ) from exc


def _validate_hpss_kernel(value: int, arg_name: str) -> int:
    """Validate an HPSS median-filter kernel against the domain the core accepts.

    One definition for the whole binding: both HPSS entry points narrow the
    kernel into a C ``int``, where a value past the signed range wraps into a
    different kernel the core then happily separates on. The range half is
    :func:`_narrow_int`; odd-and-positive is this domain's own.

    Args:
        value: Requested kernel size.
        arg_name: Keyword name, named in the error message.

    Returns:
        The kernel size as a plain ``int``.

    Raises:
        TypeError: If the value is not a number.
        SonareValueError: If the value is not an odd integer in ``[1, 2**31 - 1]``.
    """
    domain = f"must be an odd integer in [1, {_C_INT_MAX}]"
    try:
        kernel = _narrow_int(value, arg_name, _C_INT_MIN, _C_INT_MAX)
    except (TypeError, SonareValueError) as exc:
        raise _int_refusal(value, arg_name, domain) from exc
    if kernel <= 0 or kernel % 2 == 0:
        raise _refuse(f"{arg_name} {domain}")
    return kernel


# The STFT size every spectral effect entry point defaults to.
_DEFAULT_EFFECT_N_FFT = 2048


def _validate_effect_hop(hop_length: object) -> int:
    """Narrow a given STFT hop onto the core's hop domain; 0 is refused, not a default."""
    domain = f"must be an integer in [1, {_C_INT_MAX}]"
    try:
        hop = _narrow_int(hop_length, "hop_length", 0, _C_INT_MAX)
    except (TypeError, SonareValueError) as exc:
        raise _int_refusal(hop_length, "hop_length", domain) from exc
    if hop <= 0:
        raise _refuse(f"hop_length {domain}")
    return hop


def _effect_hop(hop_length: object) -> int:
    """The C hop for a given STFT hop, or 0 (a quarter of ``n_fft``) when it is omitted."""
    return 0 if hop_length is None else _validate_effect_hop(hop_length)


def _synth_enum_value(value: object, names: Mapping[str, int], key: str) -> int:
    """Resolve a NativeSynth enum token to the C ordinal; a number is a TypeError."""
    return names[_token_arg(value, tuple(names), key)]


def _pan_mode_value(value: PanMode, key: str) -> int:
    """Resolve a pan mode token to its C enum value."""
    return _token_ordinal(value, _PAN_MODES, key)


def _curve_value(value: AutomationCurve, key: str) -> int:
    """Resolve an automation curve token to its C enum value."""
    return _token_ordinal(value, _AUTOMATION_CURVES, key)


def _pan_law_value(value: PanLaw, key: str) -> int:
    """Resolve a pan law token to its C enum value."""
    return _token_ordinal(value, _PAN_LAWS, key)


def _meter_tap_value(value: MeterTap, key: str) -> int:
    """Resolve a meter tap token to its C enum value."""
    return _token_ordinal(value, _METER_TAPS, key)


def _send_timing_value(value: SendTiming, key: str) -> int:
    """Resolve a send timing token to its C enum value."""
    return _token_ordinal(value, _SEND_TIMINGS, key)


def _sidechain_source_kind_value(value: SidechainSourceKind, key: str) -> int:
    """Resolve a sidechain source kind token to its C enum value."""
    return _token_ordinal(value, _SIDECHAIN_SOURCE_KINDS, key)


def _channel_layout_value(value: ChannelLayout, key: str) -> int:
    """Resolve a channel layout token to its C enum value."""
    return _token_ordinal(value, _CHANNEL_LAYOUTS, key)


def _warp_mode_value(mode: ProjectWarpMode, key: str) -> int:
    return _token_ordinal(mode, _WARP_MODES, key)


def _mix_meter_from_c(snapshot: SonareMixMeterSnapshot) -> MixMeterSnapshot:
    num_channels = int(snapshot.num_channels)
    return MixMeterSnapshot(
        correlation=_measured_level(snapshot.correlation),
        mono_compat_width=_measured_level(snapshot.mono_compat_width),
        mono_compat_peak=float(snapshot.mono_compat_peak),
        mono_compat_side_rms=float(snapshot.mono_compat_side_rms),
        likely_mono_compatible=bool(snapshot.likely_mono_compatible),
        momentary_lufs=_measured_level(snapshot.momentary_lufs),
        short_term_lufs=_measured_level(snapshot.short_term_lufs),
        integrated_lufs=_measured_level(snapshot.integrated_lufs),
        gain_reduction_db=float(snapshot.gain_reduction_db),
        max_true_peak_dbtp=_measured_level(snapshot.max_true_peak_dbtp),
        seq=int(snapshot.seq),
        num_channels=num_channels,
        peak_db=tuple(_measured_level(snapshot.peak_db[i]) for i in range(num_channels)),
        rms_db=tuple(_measured_level(snapshot.rms_db[i]) for i in range(num_channels)),
        true_peak_dbtp=tuple(
            _measured_level(snapshot.true_peak_dbtp[i]) for i in range(num_channels)
        ),
    )


def _token_ordinal(value: object, tokens: tuple[str, ...], key: str) -> int:
    """Resolve a string token to its ordinal (its index in ``tokens``).

    Only the exact canonical spelling is accepted. A non-string, including an
    ``int`` or ``bool``, raises ``TypeError``; an unknown string raises
    :class:`SonareValueError`. Both read ``<key> must be one of a, b, c``.
    """
    message = f"{key} must be one of {', '.join(tokens)}"
    if not isinstance(value, str):
        raise _refuse_type(message)
    try:
        return tokens.index(value)
    except ValueError:
        raise _refuse(message) from None


def _refuse_non_finite_leaves(node: object, path: str, *, dotted_indices: bool) -> None:
    """Refuse a NaN or infinite leaf by its path under the reader's root.

    A mapping member is ``.key``; a list element is ``[i]``, or ``.i`` for a
    reader that spells indices as path segments.
    """
    if isinstance(node, Mapping):
        for key, value in node.items():
            _refuse_non_finite_leaves(value, f"{path}.{key}", dotted_indices=dotted_indices)
    elif isinstance(node, (list, tuple)):
        for index, value in enumerate(node):
            child = f"{path}.{index}" if dotted_indices else f"{path}[{index}]"
            _refuse_non_finite_leaves(value, child, dotted_indices=dotted_indices)
    elif isinstance(node, float) and not math.isfinite(node):
        raise _refuse(f"{path} must be finite")


def _finite_json_text(value: object, root: str, *, dotted_indices: bool = False) -> str:
    """Serialize a caller-built JSON argument, refusing a non-finite leaf JSON cannot carry.

    ``root`` is the argument name the C reader roots its refusals at, so a
    non-finite leaf is named the way the reader names every other leaf.
    """
    _refuse_non_finite_leaves(value, root, dotted_indices=dotted_indices)
    return json.dumps(value, allow_nan=False, separators=(",", ":"))


def _finite_json_arg(value: object, root: str, *, dotted_indices: bool = False) -> bytes:
    """:func:`_finite_json_text` encoded for a C ``const char*`` parameter."""
    return _utf8_arg(_finite_json_text(value, root, dotted_indices=dotted_indices), root)


def _midi_fx_config_json(config: Mapping[str, Any]) -> bytes:
    """Serialize a MidiFxConfig mapping for the C entry points that take it as JSON."""
    if not isinstance(config, Mapping):
        raise _refuse_type("config must be a mapping (parse JSON text with json.loads first)")
    return _finite_json_arg(dict(config), "config")


def _token_arg(value: object, tokens: tuple[str, ...], key: str) -> str:
    """Return ``value`` once it is one of ``tokens``, refusing it as :func:`_token_ordinal` does.

    For a closed set the core receives by name and does not itself refuse.
    """
    return tokens[_token_ordinal(value, tokens, key)]


def _max_block_size(getter: Callable[..., int], handle: object) -> int:
    """Read a handle's effective maximum block size through its C getter."""
    out = ctypes.c_int()
    _check(getter(handle, ctypes.byref(out)))
    return int(out.value)


def _mapping_keys(
    mapping: object, keys: tuple[str, ...], where: str, *, required: tuple[str, ...] = ()
) -> Mapping[str, object]:
    """Return a caller-built mapping once every key in it is one of ``keys``.

    ``where`` is the mapping's path from the root the caller spelled. A
    non-mapping raises ``TypeError``. Any other key (including another spelling of an
    accepted one) and a missing required key are shape refusals naming the path, both a
    ``TypeError`` and a :class:`SonareValueError`.
    """
    if not isinstance(mapping, Mapping):
        raise _refuse_type(f"{where} must be a mapping")
    for key in mapping:
        if key not in keys:
            path = f"{where}.{key}" if where else str(key)
            raise _refuse_shape(f"unknown key {path} (expected {', '.join(sorted(keys))})")
    for key in required:
        if key not in mapping:
            path = f"{where}.{key}" if where else key
            raise _refuse_shape(f"{path} must be given")
    return cast("Mapping[str, object]", mapping)


# Keys of a tempo / time-signature segment mapping; shared by Project and Engine.
_TEMPO_SEGMENT_KEYS = ("start_ppq", "bpm", "end_bpm")
_TEMPO_SEGMENT_REQUIRED = ("start_ppq", "bpm")
_METER_SEGMENT_KEYS = ("start_ppq", "numerator", "denominator")


# Candidate-mode groups a ``modes`` string may name instead of a single mode.
_MODE_GROUPS: dict[str, tuple[KeyMode, ...]] = {
    "majorMinor": ("major", "minor"),
    "all": _KEY_MODES,
    "modal": _KEY_MODES,
}


def _mode_values(modes: Sequence[KeyMode] | str | None) -> list[int]:
    """Resolve ``modes``: ``None`` is the core default set; an empty one is refused."""
    if modes is None:
        return []
    if isinstance(modes, str):
        if modes in _MODE_GROUPS:
            return [_mode_value(mode, "modes") for mode in _MODE_GROUPS[modes]]
        return [_mode_value(cast(KeyMode, modes), "modes")]
    values = [_mode_value(mode, f"modes[{i}]") for i, mode in enumerate(modes)]
    if not values:
        raise _refuse("modes must not be empty; omit it for the default mode set")
    return values


def _mode_value(mode: KeyMode, key: str) -> int:
    """Resolve one mode token to its C ordinal."""
    return _token_ordinal(mode, _KEY_MODES, key)


# SONARE_KEY_PROFILE_AUTO: no profile pinned, so the genre hint or the chroma chooses one.
_KEY_PROFILE_AUTO = -1


def _profile_value(profile: KeyProfile | None, key: str) -> int:
    if profile is None:
        return _KEY_PROFILE_AUTO
    return _token_ordinal(profile, _KEY_PROFILES, key)


def _ordinal_token(ordinal: int, tokens: tuple[str, ...], what: str) -> str:
    """Convert a C ordinal to its token; an ordinal outside the table is refused."""
    if not 0 <= ordinal < len(tokens):
        raise _malformed_output(f"unknown {what} ordinal: {ordinal}")
    return tokens[ordinal]


def _key_mode_token(ordinal: int) -> KeyMode:
    """Convert a C key-mode ordinal to its token."""
    return cast(KeyMode, _ordinal_token(ordinal, _KEY_MODES, "key mode"))


def _section_type_token(ordinal: int) -> SectionType:
    """Convert a C section-type ordinal to its token."""
    return cast(SectionType, _ordinal_token(ordinal, _SECTION_TYPES, "section type"))


def _pitch_class(ordinal: int) -> PitchClass:
    """Convert a pitch class the library wrote; one outside the twelve is refused."""
    if not 0 <= ordinal < len(PitchClass):
        raise _malformed_output(f"unknown pitch class ordinal: {ordinal}")
    return PitchClass(ordinal)


def _pitch_class_or_unknown(ordinal: int) -> PitchClass | None:
    """As :func:`_pitch_class`, reading the C ``-1`` (unknown) as ``None``."""
    return None if ordinal == -1 else _pitch_class(ordinal)


def _optional_from_c_float_array(out: object, count: int) -> np.ndarray:
    # A null pointer means the array was not computed; it reads as an empty array.
    if not out:
        return np.empty(0, dtype=np.float32)
    return _from_c_float_array(out, count)


@contextlib.contextmanager
def _out_float_array(
    lib: ctypes.CDLL,
) -> Iterator[tuple[ctypes._Pointer[ctypes.c_float], ctypes.c_size_t]]:
    """Manage a C ``float*`` out-parameter, freeing it on exit.

    Yields ``(out, out_length)`` to pass by reference into a C call. The heap
    buffer is released with ``sonare_free_floats`` on both the success and the
    exception paths whenever the pointer is non-null, including zero-length
    sentinel allocations.
    """
    out = ctypes.POINTER(ctypes.c_float)()
    out_length = ctypes.c_size_t()
    try:
        yield out, out_length
    finally:
        if out:
            lib.sonare_free_floats(out)


@contextlib.contextmanager
def _out_int_array(
    lib: ctypes.CDLL,
) -> Iterator[tuple[ctypes._Pointer[ctypes.c_int], ctypes.c_size_t]]:
    """Manage a C ``int*`` out-parameter, freeing it on exit.

    Integer sibling of :func:`_out_float_array`; releases with
    ``sonare_free_ints``.
    """
    out = ctypes.POINTER(ctypes.c_int)()
    out_length = ctypes.c_size_t()
    try:
        yield out, out_length
    finally:
        if out:
            lib.sonare_free_ints(out)


def _call_float_array_transform(
    fn_name: str,
    values: Sequence[float] | list[float] | np.ndarray,
    *args: object,
    arg_name: str = "samples",
    flattened: str | None = None,
    respelled: Mapping[str, _Respelling] | None = None,
) -> np.ndarray:
    """Run a buffer-in, buffer-out C transform and return a ``float32`` ndarray.

    ``flattened`` and ``respelled`` are passed to :func:`_check`.
    """
    lib = _get_lib()
    # `fn_name` is the C symbol, not the facade, so only the argument name goes on.
    c_array, length = _to_c_float_array(values, arg_name=arg_name)
    with _out_float_array(lib) as (out, out_length):
        rc = getattr(lib, fn_name)(
            c_array,
            ctypes.c_size_t(length),
            *args,
            ctypes.byref(out),
            ctypes.byref(out_length),
        )
        _check(rc, flattened=flattened, respelled=respelled)
        return _from_c_float_array(out, out_length.value)


__all__ = [name for name in globals() if not name.startswith("__")]
