"""Rule-derived coverage check for the sample-buffer preflight guards.

`_guard_buffer` (and the older in-body `_validate_samples` calls) exist so that
an empty or non-finite buffer is rejected by the facade, naming the function the
caller invoked and the offending argument, instead of surfacing the C ABI's
generic ``Invalid parameter``. Applying that guard is a per-function edit,
which makes the set of guarded entry points a hand-maintained list — and a
hand-maintained list drifts the moment a new buffer-taking function is added.

These tests derive the set instead: every public callable whose first parameter
is annotated as a one-dimensional numeric buffer must reject empty and
non-finite input with `SonareValueError`. Selection is by annotation shape only
— the guard itself is spelling-independent (``@_guard_buffer("frames")``,
``@_guard_buffer("tempogram_data")``, ``arg_name="frequencies"``), so keying the
set off a list of accepted argument names would reintroduce the hand-maintained
list this module exists to remove. A new entry point of that shape fails here
until it is guarded or explicitly exempted.

An entry point reached as a public method on an exported class counts the same
and is keyed by its qualified ``Class.method`` name. The walk follows the MRO
rather than one class's own ``vars``, because the two largest handle classes are
assembled from mixins and would otherwise contribute nothing; it stops at the
first base defined outside the package, so a class that merely subclasses
``dict`` or ``IntEnum`` does not drag the standard library's methods in. A
``Protocol`` is skipped: it declares what a *caller* implements and hands to the
library, so there is no facade there to guard.
"""

from __future__ import annotations

import inspect
from collections.abc import Callable
from typing import Any, NamedTuple

import numpy as np
import pytest

import libsonare
from libsonare import SonareValueError

# Spellings of a one-dimensional numeric buffer. A parameter qualifies when
# EVERY alternative of its annotation is one of these, which is what separates a
# buffer from a container of buffers: `mix_stereo(strips: Sequence[tuple[
# Sequence[float], Sequence[float]]])` merely *contains* one of these fragments
# and takes a list of strips, not a buffer. Matching the whole alternative
# rather than a substring is also why `samples_to_frames(samples: int, ...)`
# stays out — it is the annotation, never the name, that decides.
_BUFFER_TYPES = frozenset(
    {
        "Sequence[float]",
        "list[float]",
        "Sequence[int]",
        "list[int]",
        "np.ndarray",
        "ndarray",
        "npt.ArrayLike",
    }
)

# Entry points for which an empty buffer is a defined result rather than an
# error, so preflighting it would reject input that works today. Two shapes:
# element-wise conversions that return an empty buffer, and generators whose
# output length comes from a parameter rather than from the input. Any other
# function of this shape must preflight.
#
# Exempt is exempt from the *empty* half only. Non-finite input still has to be
# refused unless it marks an unvoiced frame. The empty-input exemptions skip
# this module's non-finite test too; `test_empty_nan_guards.py` pins the
# equalizer's indexed refusal separately.
#
# Each entry was decided by calling the function with an empty buffer and
# keeping whatever it already did, not by assumption; `test_exemptions_accept_
# empty_input` re-checks that claim on every run.
#
# Kept as an exemption rather than an inclusion list on purpose — the polarity
# matters. A new unguarded function fails the test; a stale exemption fails
# `test_every_exemption_is_live` below.
_EMPTY_INPUT_IS_DEFINED = frozenset(
    {
        # Element-wise: empty in, empty out.
        "amplitude_to_db",
        "db_to_amplitude",
        "db_to_power",
        "deemphasis",
        "frame_signal",
        "onset_backtrack",
        "peak_pick",
        "plp",
        "power_to_db",
        "preemphasis",
        "vector_normalize",
        # Output length comes from a parameter, so an empty input is a
        # legitimate request for silence / padding rather than a rejection.
        "clicks",
        "fix_length",
        "pad_center",
        # Length-proportional output: zero samples in, zero out; both rates are still checked.
        "resample",
        # Per sample, so an empty signal has no crossings to report.
        "zero_crossings",
        # Tempogram family: an empty onset envelope yields an empty tempogram
        # plus its (input-independent) tempo axis.
        "cyclic_tempogram",
        "fourier_tempogram",
        "tempogram",
        # Per frequency, so an empty frequency list asks nothing and an empty
        # curve is the answer.
        "StreamingEqualizer.magnitude_response",
    }
)

# Values for parameters a discovered function requires before it can be called
# at all. Anything not listed fails the test loudly rather than skipping the
# function, so a new required parameter cannot quietly drop it from coverage.
_SCALAR_ARGS: dict[str, Any] = {
    "sample_rate": 22050,
    "channels": 1,
    # biquad_filter takes its filter type as a required token.
    "type": "lowPass",
    "num_channels": 1,
    "source_sample_rate": 22050,
    "target_sample_rate": 44100,
    "frame_length": 2048,
    "hop_length": 512,
    "target_size": 4,
    "current_midi": 69.0,
    "target_midi": 69.0,
    "length_m": 5.0,
    "width_m": 4.0,
    "height_m": 3.0,
    "k": 1,
    "n_components": 1,
    "frame_rate": 100.0,
    "median_hz": 220.0,
    "pitch_semitones": 2.0,
    "speed_ratio": 1.5,
    "stretch_ratio": 1.5,
    # The note a split cuts and the run a merge joins. Both are rejected for
    # other reasons on this probe, which is fine: the guard fires first.
    "index": 0,
    "frame": 0,
    "first": 0,
    "last": 1,
    "win": 3,
    "pre_max": 1,
    "post_max": 1,
    "pre_avg": 1,
    "post_avg": 1,
    "delta": 0.1,
    "wait": 1,
    "start_sample": 0,
    "num_input_channels": 1,
    # The nested playback config document; {} takes every schema default, the
    # cheapest value that opens the same code path a real one would.
    "config": {},
}

# How to build an instance for a class whose buffer methods need one. Same
# polarity as `_SCALAR_ARGS`: a discovered class with no entry here fails the
# test loudly, so a new handle class cannot drop out of coverage quietly. The
# constructor arguments are the cheapest configuration that opens the handle —
# what is being probed is the preflight, which runs before any of them matter.
_CLASS_INSTANCES: dict[str, Callable[[], Any]] = {
    "PlaybackLoudnessMeter": lambda: libsonare.PlaybackLoudnessMeter(
        num_channels=1, sample_rate=22050
    ),
    "PlaybackRenderer": lambda: libsonare.PlaybackRenderer(
        {}, max_block_size=128, sample_rate=48000
    ),
    "Project": lambda: libsonare.Project(),
    "RealtimeVoiceChanger": lambda: libsonare.RealtimeVoiceChanger(22050, num_channels=2),
    "SampleBank": lambda: libsonare.SampleBank(),
    "StreamAnalyzer": lambda: libsonare.StreamAnalyzer(sample_rate=22050),
    "StreamingEqualizer": lambda: libsonare.StreamingEqualizer(sample_rate=22050),
    "StreamingMasteringChain": lambda: libsonare.StreamingMasteringChain(
        sample_rate=22050, num_channels=1
    ),
    "StreamingRetune": lambda: libsonare.StreamingRetune(),
}

# A matrix entry point takes its shape alongside the flat row-major buffer, and
# rejects a buffer whose length is not rows * cols before it looks at the
# contents. Probing with one row and as many columns as the buffer has keeps the
# shape consistent for both the empty and the non-finite probe, so what the test
# observes is the guard rather than a shape complaint.
_MATRIX_ROW_ARGS = (
    "rows",
    "n",
    "n_bins",
    "n_chroma",
    "n_features",
    "n_mels",
    "n_mfcc",
    "n_rows",
    "x_rows",
    "y_rows",
)
_MATRIX_COL_ARGS = ("cols", "n_frames", "n_lags", "x_cols", "y_cols")

# Parameters that are themselves buffers, and take the same probe input.
_BUFFER_ARGS = (
    "right",
    "phase",
    "carrier",
    "y",
    "source",
    "reference",
    "source_right",
    "reference_left",
    "reference_right",
    "take",
    "f0_hz",
    "beat_strengths",
    "voiced_prob",
    "energy",
)

# Parameters that accept an (empty) sequence of side inputs.
_SEQUENCE_ARGS = (
    "intervals",
    "boundaries",
    "notes",
    "ops",
    "voiced",
    "platforms",
    "factors",
    "events",
)


class _EntryPoint(NamedTuple):
    """One discovered buffer entry point and how to reach it."""

    signature: inspect.Signature
    owner: str | None
    """Exported class the entry point is a method of, or ``None`` for a function."""


def _is_buffer_parameter(parameter: inspect.Parameter) -> bool:
    alternatives = [part.strip() for part in str(parameter.annotation).split("|")]
    return bool(alternatives) and all(part in _BUFFER_TYPES for part in alternatives)


def _leading_parameters(signature: inspect.Signature) -> list[inspect.Parameter]:
    """The signature's parameters with an unbound method's receiver dropped."""
    return [
        parameter
        for parameter in signature.parameters.values()
        if parameter.name not in ("self", "cls")
    ]


def _public_method_names(cls: type) -> list[str]:
    """Public attribute names contributed by the package's own classes in the MRO."""
    names: set[str] = set()
    for base in cls.__mro__:
        if not getattr(base, "__module__", "").startswith("libsonare"):
            continue
        names.update(name for name in vars(base) if not name.startswith("_"))
    return sorted(names)


def _buffer_entry_points() -> dict[str, _EntryPoint]:
    """Every exported callable whose leading parameter is a sample buffer."""
    found: dict[str, _EntryPoint] = {}
    # `__init__.pyi` does not re-declare `__all__`, so reach for it dynamically;
    # a missing one collapses the set and trips `test_buffer_entry_point_floor`.
    exported: tuple[str, ...] = tuple(getattr(libsonare, "__all__", ()))
    for name in exported:
        obj = getattr(libsonare, name, None)
        if obj is None:
            continue
        if inspect.isclass(obj):
            if getattr(obj, "_is_protocol", False):
                continue
            for method_name in _public_method_names(obj):
                method = getattr(obj, method_name, None)
                if method is None or not callable(method):
                    continue
                try:
                    signature = inspect.signature(method)
                except (TypeError, ValueError):  # pragma: no cover - C builtins
                    continue
                parameters = _leading_parameters(signature)
                if parameters and _is_buffer_parameter(parameters[0]):
                    found[f"{name}.{method_name}"] = _EntryPoint(signature, name)
            continue
        if not callable(obj):
            continue
        try:
            signature = inspect.signature(obj)
        except (TypeError, ValueError):  # pragma: no cover - C builtins
            continue
        parameters = list(signature.parameters.values())
        if parameters and _is_buffer_parameter(parameters[0]):
            found[name] = _EntryPoint(signature, None)
    return found


_ENTRY_POINTS = _buffer_entry_points()
_METHOD_ENTRY_POINTS = {
    name: entry for name, entry in _ENTRY_POINTS.items() if entry.owner is not None
}

# RealtimeVoiceChanger process methods deliberately accept zero-frame input and
# sanitize non-finite audio in the processing core. Their profiles live with
# their affirmative tests, rather than the offline facade's empty/finite rule.
_DISCOVERED_REALTIME_VOICE_PROCESS_ENTRY_POINTS = {
    name
    for name, entry in _ENTRY_POINTS.items()
    if entry.owner == "RealtimeVoiceChanger" and name.rsplit(".", 1)[-1].startswith("process_")
}
# Entry points whose leading buffer is an F0 contour. A frame carrying no pitch
# is spelled zero, negative or non-finite there -- pitch_pyin leaves NaN unless
# asked to fill it -- so a value scan would refuse a measurement rather than a
# mistake. Their emptiness check is unchanged, and the rest of their arguments
# are still guarded; only the contour's values are read rather than judged.
# pitch_tuning reads NaN as an unvoiced frame like the C reader, and an empty track
# has no voiced frame, so it answers 0.0 as C does instead of refusing.
_NO_PITCH_IS_A_VALUE = frozenset({"decompose_note_pitch", "note_segments", "pitch_tuning"})

_GUARDED = sorted(set(_ENTRY_POINTS) - _EMPTY_INPUT_IS_DEFINED - _NO_PITCH_IS_A_VALUE)
_EXEMPT = sorted(_EMPTY_INPUT_IS_DEFINED & set(_ENTRY_POINTS))

# Block-processing methods on the audio-thread path. What they fail is this
# module's rule, not a promise of their own: the guard's per-block `np.isfinite`
# walk is the O(n) cost `_check_realtime` exists to keep off that thread, so
# these take pre-validated blocks by contract and the caller owns the check.
#
# Two consequences worth keeping apart, and each entry says which. `unnamed`
# means the non-finite block is already refused and only the error's class and
# wording fall short of the rule. `silent` means it is accepted, and what the
# value then does was measured per method rather than assumed — the three
# families answer differently, and the equalizer's answer is the one that does
# not end.
#
# Not an exemption list. These stay parametrized and stay running under a strict
# xfail, so guarding one turns it into an xpass and fails here until the entry
# is removed — an exemption would have let the same fix pass unnoticed.
_REALTIME_BLOCK_PATH = {
    "PlaybackRenderer.process_interleaved": (
        "silent: the caller owns the finite check on an audio-thread block call "
        "(it goes through _check_realtime, not _check); output stays finite (measured "
        "zeros) rather than carrying the input's NaNs through, and an empty block is "
        "accepted as a legitimate zero-frame no-op"
    ),
    "StreamAnalyzer.process": (
        "silent: the caller owns the finite check on a streaming block call; the "
        "analysis frames overlapping the block carry garbage, later frames recover"
    ),
    "StreamingEqualizer.process_mono": (
        "silent: the caller owns the finite check on a streaming block call; one "
        "non-finite sample poisons the biquad state until clear(), not just the block"
    ),
    "StreamingEqualizer.process_stereo": (
        "silent: the caller owns the finite check on a streaming block call; one "
        "non-finite sample poisons the biquad state until clear(), not just the block"
    ),
    "StreamingRetune.process_mono": (
        "unnamed: the caller owns the finite check on a streaming block call; "
        "the non-finite block is refused as a coded [7] Invalid state, not a value error"
    ),
}


# The mastering chain refuses a non-finite block by name, but takes an empty one.
_EMPTY_BLOCK_ACCEPTED = {
    "StreamingMasteringChain.process_mono": (
        "silent: an empty block is accepted as a zero-frame no-op on a streaming block call"
    ),
    "StreamingMasteringChain.process_stereo": (
        "silent: an empty block is accepted as a zero-frame no-op on a streaming block call"
    ),
}


def _guard_parameters(known: dict[str, str]) -> list[Any]:
    """Offline guards, leaving documented realtime voice methods to their own tests."""
    return [
        pytest.param(name, marks=pytest.mark.xfail(strict=True, reason=known[name]))
        if name in known
        else name
        for name in _GUARDED
        if name not in _DISCOVERED_REALTIME_VOICE_PROCESS_ENTRY_POINTS
    ]


_GUARD_PARAMETERS = _guard_parameters(_REALTIME_BLOCK_PATH)
_EMPTY_ARRAY_RESULTS = {"resample", "zero_crossings"}
_EMPTY_GUARD_PARAMETERS = [
    parameter
    for parameter in _guard_parameters(_REALTIME_BLOCK_PATH | _EMPTY_BLOCK_ACCEPTED)
    if not (isinstance(parameter, str) and parameter in _EMPTY_ARRAY_RESULTS)
]


def _invoke(name: str, entry: _EntryPoint, args: list[Any], kwargs: dict[str, Any]) -> Any:
    """Call ``name`` with ``args``/``kwargs``, opening/closing a handle if it needs one."""
    if entry.owner is None:
        return getattr(libsonare, name)(*args, **kwargs)

    method_name = name.split(".", 1)[1]
    owner = getattr(libsonare, entry.owner)
    if "self" not in entry.signature.parameters:
        return getattr(owner, method_name)(*args, **kwargs)

    factory = _CLASS_INSTANCES.get(entry.owner)
    if factory is None:
        pytest.fail(
            f"{name}: no instance factory for {entry.owner!r}; add one to this "
            "module so its buffer methods stay covered"
        )
    instance = factory()
    try:
        return getattr(instance, method_name)(*args, **kwargs)
    finally:
        close = getattr(instance, "close", None)
        if callable(close):
            close()


def _probe_value(
    name: str,
    parameter: inspect.Parameter,
    buffer: np.ndarray,
) -> Any:
    """The probe value for one required parameter, by name/shape lookup."""
    if parameter.name in _BUFFER_ARGS:
        return buffer
    if parameter.name in _SEQUENCE_ARGS:
        return []
    if parameter.name in _SCALAR_ARGS:
        return _SCALAR_ARGS[parameter.name]
    if parameter.name in _MATRIX_ROW_ARGS:
        return 1
    if parameter.name in _MATRIX_COL_ARGS:
        return len(buffer)
    if parameter.name == "key_root":
        return libsonare.PitchClass.C
    pytest.fail(
        f"{name}: no probe value for required parameter {parameter.name!r}; "
        "add one to this module so the guard stays covered"
    )
    raise AssertionError("unreachable")  # pytest.fail always raises; satisfies the type checker.


def _call_arguments(
    name: str, signature: inspect.Signature, buffer: np.ndarray
) -> tuple[list[Any], dict[str, Any]]:
    """Positional args and required keyword-only args that reach ``name`` with ``buffer``."""
    args: list[Any] = []
    kwargs: dict[str, Any] = {}
    for index, parameter in enumerate(_leading_parameters(signature)):
        if parameter.kind in (parameter.VAR_POSITIONAL, parameter.VAR_KEYWORD):
            break
        if parameter.kind is parameter.KEYWORD_ONLY:
            # An optional keyword-only parameter (e.g. `hrtf=None`) needs no
            # probe; a required one (no default) does, the same as a required
            # positional one below.
            if parameter.default is parameter.empty:
                kwargs[parameter.name] = _probe_value(name, parameter, buffer)
            continue
        if index == 0:
            args.append(buffer)
            continue
        if parameter.default is not parameter.empty:
            break
        args.append(_probe_value(name, parameter, buffer))
    return args, kwargs


def test_buffer_entry_point_floor() -> None:
    """Guard the derived set itself: a rule that collapses to nothing passes."""
    # A floor, not an exact count — new buffer entry points are expected. It
    # only has to be high enough that an import or annotation regression which
    # empties the discovery cannot slip through as a green run, and that
    # narrowing the rule back to a list of accepted argument spellings (which
    # would drop roughly a quarter of the set) fails here.
    assert len(_ENTRY_POINTS) >= 150, sorted(_ENTRY_POINTS)
    assert len(_GUARDED) >= 135, _GUARDED
    # Separately, because the method walk is the part that can collapse on its
    # own: a mixin reshuffle or a Protocol check that catches too much would
    # empty it while the module-level count stays comfortably over its floor.
    assert len(_METHOD_ENTRY_POINTS) >= 15, sorted(_METHOD_ENTRY_POINTS)


def test_realtime_voice_process_profiles_match_discovered_methods() -> None:
    """The two flat-buffer process methods stay in the derived, guarded family.

    ``process_planar`` takes ``PlanarChannels`` rather than one flat buffer, so
    its input contract lives in the realtime voice tests.
    """
    assert len(_DISCOVERED_REALTIME_VOICE_PROCESS_ENTRY_POINTS) == 2
    assert set(_GUARDED) >= _DISCOVERED_REALTIME_VOICE_PROCESS_ENTRY_POINTS
    assert _DISCOVERED_REALTIME_VOICE_PROCESS_ENTRY_POINTS.isdisjoint(
        set(_EMPTY_INPUT_IS_DEFINED) | _NO_PITCH_IS_A_VALUE
    )
    assert _DISCOVERED_REALTIME_VOICE_PROCESS_ENTRY_POINTS.isdisjoint(_REALTIME_BLOCK_PATH)


def test_every_exemption_is_live() -> None:
    """A renamed exemption must not silently hide a real coverage gap."""
    stale = sorted(_EMPTY_INPUT_IS_DEFINED - set(_ENTRY_POINTS))
    assert stale == [], f"exempted functions no longer exist as buffer entry points: {stale}"


def test_every_no_pitch_entry_is_live() -> None:
    """A renamed F0 entry must not carry its exemption to a dead name."""
    stale = sorted(_NO_PITCH_IS_A_VALUE - set(_ENTRY_POINTS))
    assert stale == [], f"F0 entry points no longer exist as buffer entry points: {stale}"


def _no_pitch_call(name: str, contour: np.ndarray) -> Any:
    """Invoke an F0 entry with @p contour and otherwise valid arguments.

    Spelled out rather than built by `_call_arguments`, which fills every buffer
    parameter from the same array and would hand `note_segments` a voicing
    probability of 220 -- refused for its own reason, not the contour's.
    """
    if name == "pitch_tuning":
        return libsonare.pitch_tuning(contour)
    if name == "note_segments":
        probability = np.full(len(contour), 0.9, dtype=np.float32)
        return libsonare.note_segments(contour, 100.0, voiced_prob=probability)
    return libsonare.decompose_note_pitch(contour, 100.0, 220.0)


@pytest.mark.parametrize("name", sorted(_NO_PITCH_IS_A_VALUE))
def test_no_pitch_contour_is_read_rather_than_refused(name: str) -> None:
    """The exemption is a contract, so it is asserted rather than only excused.

    A non-finite contour is accepted and an empty one is still refused by name
    (pitch_tuning, whose empty track holds no voiced frame, answers 0.0 as C does),
    which is what separates "these values mean something" from "this argument
    lost its guard".
    """
    contour = np.full(64, 220.0, dtype=np.float32)
    contour[7] = np.nan
    _no_pitch_call(name, contour)

    if name == "pitch_tuning":
        assert _no_pitch_call(name, np.zeros(0, dtype=np.float32)) == 0.0
        return
    with pytest.raises(SonareValueError) as excinfo:
        _no_pitch_call(name, np.zeros(0, dtype=np.float32))
    assert "must not be empty" in str(excinfo.value)


def test_every_block_path_entry_is_live() -> None:
    """A renamed block-path method must not carry its xfail to a dead name.

    The strict xfail catches one that gets guarded; this catches one that gets
    renamed or dropped, where the marker would otherwise sit on a parametrize
    id that no longer exists and quietly stop applying to anything.
    """
    stale = sorted(set(_REALTIME_BLOCK_PATH) - set(_ENTRY_POINTS))
    assert stale == [], f"block-path methods no longer exist as buffer entry points: {stale}"


@pytest.mark.parametrize("name", _EXEMPT)
def test_exemption_accepts_empty_input(name: str) -> None:
    """An exemption claims empty input is defined; make it prove that.

    Without this, exempting a function is indistinguishable from suppressing a
    real gap: the two guard tests skip it either way. Here a function that
    actually rejects empty input fails, so the only way onto the exemption list
    is to be a function that returns a result for it.
    """
    entry = _ENTRY_POINTS[name]
    args, kwargs = _call_arguments(name, entry.signature, np.zeros(0, dtype=np.float32))
    _invoke(name, entry, args, kwargs)


def _assert_names_the_entry_point(name: str, message: str) -> None:
    """The rejection must name what the caller invoked.

    For a method that is the method's own name, not the exported ``Class.method``
    key: the guard builds its prefix from ``fn.__name__``, and the two largest
    handle classes are assembled from mixins, so the only qualified name reachable
    there is the private mixin's. Demanding the exported one would mean writing
    the prefix out by hand at each call site — the hand-maintained list this
    module exists to remove — and would leak ``_ProjectInspectionMixin`` at users
    if taken from ``__qualname__`` instead.
    """
    invoked = name.rsplit(".", 1)[-1]
    assert invoked in message, f"{name}: message does not name the entry point"


@pytest.mark.parametrize("name", sorted(_EMPTY_ARRAY_RESULTS))
def test_empty_buffer_returns_empty_for_defined_transforms(name: str) -> None:
    entry = _ENTRY_POINTS[name]
    args, kwargs = _call_arguments(name, entry.signature, np.zeros(0, dtype=np.float32))
    result = _invoke(name, entry, args, kwargs)
    assert isinstance(result, np.ndarray)
    assert result.shape == (0,)


@pytest.mark.parametrize("name", _EMPTY_GUARD_PARAMETERS)
def test_empty_buffer_is_rejected(name: str) -> None:
    entry = _ENTRY_POINTS[name]
    args, kwargs = _call_arguments(name, entry.signature, np.zeros(0, dtype=np.float32))
    with pytest.raises(SonareValueError) as excinfo:
        _invoke(name, entry, args, kwargs)
    _assert_names_the_entry_point(name, str(excinfo.value))


@pytest.mark.parametrize("name", _GUARD_PARAMETERS)
def test_non_finite_buffer_is_rejected(name: str) -> None:
    entry = _ENTRY_POINTS[name]
    value = np.inf if name == "pitch_tuning" else np.nan
    args, kwargs = _call_arguments(name, entry.signature, np.full(64, value, dtype=np.float32))
    with pytest.raises(SonareValueError) as excinfo:
        _invoke(name, entry, args, kwargs)
    _assert_names_the_entry_point(name, str(excinfo.value))


@pytest.mark.parametrize(
    ("subject", "expected"),
    [(None, "channels"), ("clip channels", "clip channels")],
)
def test_planar_rank_rejection_names_the_caller_subject(subject, expected) -> None:
    """A 2-D channel reports the subject the caller passed, not 'samples'."""
    from libsonare._runtime import _planar_channel_arrays

    channels = [np.zeros((2, 2), dtype=np.float32)]
    kwargs = {} if subject is None else {"subject": subject}
    with pytest.raises(SonareValueError) as excinfo:
        _planar_channel_arrays(channels, **kwargs)
    message = str(excinfo.value)
    assert message.startswith(f"{expected} must be a 1-D buffer"), message
    assert "samples must be" not in message


def _process_channels(channels: Any) -> None:
    """Drive the public realtime path, whose subject is ``channels``."""
    with libsonare.RealtimeEngine(sample_rate=48000, max_block_size=128) as engine:
        engine.process(channels)


def _set_clip_channels(channels: Any) -> None:
    """Drive the public clip path, whose subject is ``clips[0].channels``."""
    with libsonare.RealtimeEngine(sample_rate=48000, max_block_size=128) as engine:
        engine.set_clips([libsonare.EngineClip(id=1, channels=channels, start_ppq=0.0)])


_PLANAR_ENTRY_POINTS = [
    pytest.param(_process_channels, "RealtimeEngine.process: channels", id="process"),
    pytest.param(_set_clip_channels, "RealtimeEngine.set_clips: clips[0].channels", id="set_clips"),
]


@pytest.mark.parametrize(("drive", "subject"), _PLANAR_ENTRY_POINTS)
@pytest.mark.parametrize(
    "channels",
    [
        pytest.param(np.zeros(4, dtype=np.float32), id="rank-1"),
        pytest.param(np.full(1, 0.5, dtype=np.float32), id="rank-1-single"),
        pytest.param(np.array(0.5, dtype=np.float32), id="rank-0"),
        pytest.param(np.float32(0.5), id="numpy-scalar"),
        pytest.param(np.zeros((2, 2, 2), dtype=np.float32), id="rank-3"),
        pytest.param([0.5, 0.25], id="flat-sample-list"),
    ],
)
def test_non_planar_channels_name_the_caller_subject(drive, subject, channels) -> None:
    """An array of the wrong rank is refused by this library, naming the argument.

    These escaped as NumPy's ambiguous-truth ``ValueError``, a bare ``TypeError``
    from ``len()`` on a scalar, or a bare ``IndexError`` from indexing one --
    none of which named the argument or this binding.
    """
    with pytest.raises(SonareValueError) as excinfo:
        drive(channels)
    assert str(excinfo.value) == (
        f"{subject} must be a sequence of 1-D channel buffers or a 2-D (channels, frames) array"
    )


# RED WHEN: a value that is not array-like at all is refused as a wrong value rather than a
# wrong type.
@pytest.mark.parametrize(("drive", "subject"), _PLANAR_ENTRY_POINTS)
@pytest.mark.parametrize(
    "channels",
    [
        pytest.param(0.5, id="python-scalar"),
        pytest.param(None, id="none"),
        pytest.param("ab", id="string"),
        pytest.param({0: [0.5]}, id="mapping"),
    ],
)
def test_channels_that_are_not_array_like_are_a_wrong_type(drive, subject, channels) -> None:
    with pytest.raises(TypeError) as excinfo:
        drive(channels)
    assert not isinstance(excinfo.value, SonareValueError)
    assert str(excinfo.value) == (
        f"{subject} must be a sequence of 1-D channel buffers or a 2-D (channels, frames) array"
    )


@pytest.mark.parametrize(("drive", "subject"), _PLANAR_ENTRY_POINTS)
@pytest.mark.parametrize(
    "channels",
    [
        pytest.param([], id="no-channels"),
        pytest.param([[]], id="empty-plane"),
        pytest.param(np.zeros((0, 4), dtype=np.float32), id="ndarray-no-channels"),
        pytest.param(np.zeros((4, 0), dtype=np.float32), id="ndarray-no-frames"),
    ],
)
def test_empty_planar_axis_is_rejected_by_length(drive, subject, channels) -> None:
    """Either axis empty is refused by an explicit length, not by truthiness."""
    with pytest.raises(SonareValueError) as excinfo:
        drive(channels)
    assert str(excinfo.value) == f"{subject} must not be empty"


@pytest.mark.parametrize("bad_side", ["first", "second"])
def test_planar_rank_rejection_names_the_channels_argument(bad_side: str) -> None:
    """A 2-D plane in either position is refused under the argument's own name."""
    good = np.zeros(128, dtype=np.float32)
    bad = np.zeros((2, 64), dtype=np.float32)
    arguments = [bad, good] if bad_side == "first" else [good, bad]

    with (
        libsonare.RealtimeVoiceChanger(
            48000, max_block_size=128, num_channels=2, config="brightIdol"
        ) as changer,
        pytest.raises(SonareValueError) as excinfo,
    ):
        changer.process_planar(arguments)
    message = str(excinfo.value)
    assert message.startswith("RealtimeVoiceChanger.process_planar: channels must be a 1-D"), (
        message
    )
