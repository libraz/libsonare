"""Public options are keyword-only, so a signature can grow without reordering a caller.

An option after ``sample_rate`` on a module-level libsonare operation, any option on an
``Audio`` method, and any boolean option anywhere follows a bare ``*``. A handle's
``prepare(sample_rate, max_block_size)`` keeps the block size positional across the
family. Functions named in ``tools/api/librosa_mirrors.toml`` keep librosa's positional
order, and the MIDI 2.0 event packers (``midi2_*``) keep the wire field order. A parameter
the 2.0.0 release took positionally (``fixtures/v200_signatures.txt``) stays positional.
"""

from __future__ import annotations

import inspect
import tomllib
from collections.abc import Callable, Iterator
from pathlib import Path
from typing import Any

import libsonare

_MIRRORS_TOML = Path(__file__).resolve().parents[3] / "tools" / "api" / "librosa_mirrors.toml"
_RELEASED = Path(__file__).parent / "fixtures" / "v200_signatures.txt"
_POSITIONAL = (inspect.Parameter.POSITIONAL_ONLY, inspect.Parameter.POSITIONAL_OR_KEYWORD)


def _released_positional() -> dict[str, set[str]]:
    """Parameters each released entry point took positionally, by qualified name."""
    released: dict[str, set[str]] = {}
    for line in _RELEASED.read_text().splitlines():
        if not line or line.startswith("#"):
            continue
        head = line[: line.index("(")].split()
        name = head[2] if head[0] == "__init__" else head[0]
        params = line[line.index("(") + 1 :].split(", *", 1)[0]
        names = released.setdefault(name, set())
        for part in params.split(", "):
            if part and part[0].isidentifier() and ":" in part:
                names.add(part.split(":", 1)[0])
    return released


def _new_positional(qualname: str, found: list[str]) -> list[str]:
    allowed = _released_positional().get(qualname, set())
    return [name for name in found if name not in allowed]


def _mirrors() -> frozenset[str]:
    with _MIRRORS_TOML.open("rb") as handle:
        return frozenset(entry["name"] for entry in tomllib.load(handle)["mirror"])


def _exempt(name: str, mirrors: frozenset[str]) -> bool:
    return name in mirrors or name.startswith("midi2_")


def _public_callables() -> Iterator[tuple[str, Callable[..., Any], bool]]:
    """Yield ``(qualified name, function, is_method)`` for the exported surface."""
    for name in sorted(set(libsonare.__all__)):
        obj = getattr(libsonare, name)
        if inspect.isfunction(obj):
            yield name, obj, False
        elif inspect.isclass(obj) and obj.__module__.startswith("libsonare"):
            for attr, member in vars(obj).items():
                if attr.startswith("_"):
                    continue
                if isinstance(member, (staticmethod, classmethod)):
                    member = member.__func__
                if inspect.isfunction(member):
                    yield f"{name}.{attr}", member, True


def _parameters(function: Callable[..., Any], is_method: bool) -> list[inspect.Parameter]:
    params = list(inspect.signature(function).parameters.values())
    if is_method and params and params[0].name in ("self", "cls"):
        params = params[1:]
    return params


def _positional_options(params: list[inspect.Parameter]) -> list[str]:
    return [p.name for p in params if p.kind in _POSITIONAL and p.default is not p.empty]


def test_options_after_sample_rate_are_keyword_only() -> None:
    mirrors = _mirrors()
    offenders: dict[str, list[str]] = {}
    for qualname, function, is_method in _public_callables():
        if is_method or _exempt(qualname, mirrors):
            continue
        params = _parameters(function, is_method)
        names = [p.name for p in params]
        if "sample_rate" not in names:
            continue
        found = _new_positional(
            qualname, _positional_options(params[names.index("sample_rate") + 1 :])
        )
        if found:
            offenders[qualname] = found
    assert offenders == {}


def test_audio_method_options_are_keyword_only() -> None:
    mirrors = _mirrors()
    offenders: dict[str, list[str]] = {}
    for qualname, function, is_method in _public_callables():
        owner, _, attr = qualname.partition(".")
        if owner != "Audio" or not is_method or _exempt(attr, mirrors):
            continue
        found = _new_positional(qualname, _positional_options(_parameters(function, is_method)))
        if found:
            offenders[qualname] = found
    assert offenders == {}


def test_boolean_options_are_keyword_only() -> None:
    mirrors = _mirrors()
    offenders: dict[str, list[str]] = {}
    for qualname, function, is_method in _public_callables():
        if _exempt(qualname.rsplit(".", 1)[-1], mirrors):
            continue
        found = _new_positional(
            qualname,
            [
                p.name
                for p in _parameters(function, is_method)
                if p.kind in _POSITIONAL and isinstance(p.default, bool)
            ],
        )
        if found:
            offenders[qualname] = found
    assert offenders == {}


def test_the_scan_reaches_the_surface_it_guards() -> None:
    """A broken walk would pass every rule above, so the walk is checked to find work."""
    qualnames = {qualname for qualname, _, _ in _public_callables()}
    assert {"detect_bpm", "mel_spectrogram", "Audio.detect_key", "RealtimeEngine.set_loop"} <= (
        qualnames
    )
    assert "stft" in _mirrors()


def test_engine_prepare_capacities_keep_their_released_positions() -> None:
    params = inspect.signature(libsonare.RealtimeEngine.prepare).parameters
    positional = [name for name, p in params.items() if p.kind in _POSITIONAL]
    assert positional == [
        "self",
        "sample_rate",
        "max_block_size",
        "command_capacity",
        "telemetry_capacity",
        "max_channels",
    ]


def test_insert_timing_takes_params_and_rate_after_the_insert() -> None:
    params = inspect.signature(libsonare.mastering_insert_timing).parameters
    assert [name for name, p in params.items() if p.kind in _POSITIONAL] == [
        "insert",
        "params",
        "sample_rate",
    ]


def test_room_dimensions_keep_their_released_positions() -> None:
    params = inspect.signature(libsonare.synthesize_rir).parameters
    assert [name for name, p in params.items() if p.kind in _POSITIONAL] == [
        "length_m",
        "width_m",
        "height_m",
    ]


def test_the_released_exemption_reaches_the_entries_it_names() -> None:
    released = _released_positional()
    assert {"bpm_min", "n_fft"} <= released["analyze_bpm"]
    assert "enabled" in released["RealtimeEngine.set_loop"]
