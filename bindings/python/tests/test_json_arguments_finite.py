"""A caller-built JSON argument refuses a NaN or infinite leaf by its path, before the C call.

JSON has no spelling for a non-finite number, so each binding-side serializer walks the
argument and names the leaf under the root its C reader names every other leaf at.
"""

from __future__ import annotations

import re
from collections.abc import Callable
from typing import Any

import pytest

import libsonare

from ._helpers import LIB_AVAILABLE

pytestmark = pytest.mark.skipif(not LIB_AVAILABLE, reason="libsonare shared library missing")

_NAN = float("nan")
_INF = float("inf")
_RATE = 48000


def _engine() -> libsonare.RealtimeEngine:
    return libsonare.RealtimeEngine(_RATE)


def _strip(value: float) -> None:
    _engine().set_strip(1, {"faderDb": value})


def _strip_eq_band(value: float) -> None:
    _engine().set_strip_eq_band(1, 0, {"gainDb": value})


def _midi_fx(value: float) -> None:
    _engine().set_midi_fx(1, {"stages": [{"type": "transpose", "semitones": value}]})  # type: ignore[typeddict-item]


def _engine_part_rig(value: float) -> None:
    _engine().set_part_rig(
        1, 0, mode="chain", inserts=[{"processor": "utility.gain", "params": {"gainDb": value}}]
    )


def _project_part_rig(value: float) -> None:
    libsonare.Project().set_part_rig(
        1, 0, mode="chain", inserts=[{"processor": "utility.gain", "params": {"gainDb": value}}]
    )


def _mixer_scene(value: float) -> None:
    libsonare.Mixer(sample_rate=_RATE, scene={"strips": [{"faderDb": value}]})  # type: ignore[typeddict-item]


def _project_scene(value: float) -> None:
    libsonare.Project().set_mixer_scene({"strips": [{"faderDb": value}]})  # type: ignore[typeddict-item]


def _playback(value: float) -> None:
    libsonare.PlaybackRenderer({"loudness": {"targetLufs": value}}, sample_rate=_RATE)


def _streaming_eq_band(value: float) -> None:
    with libsonare.StreamingEqualizer(sample_rate=_RATE) as eq:
        eq.set_band(0, {"gainDb": value})


def _voice_changer(value: float) -> None:
    libsonare.RealtimeVoiceChanger(
        _RATE,
        num_channels=1,
        config={"pitch": {"semitones": value}},  # type: ignore[typeddict-unknown-key]
    )


def _chain_config(value: float) -> None:
    libsonare.master_audio([0.0] * 1024, _RATE, overrides={"eq": {"bands": [{"gainDb": value}]}})


_FAMILIES: list[tuple[str, Callable[[float], Any], str]] = [
    ("RealtimeEngine.set_strip", _strip, "settings.faderDb"),
    ("RealtimeEngine.set_strip_eq_band", _strip_eq_band, "band.gainDb"),
    ("RealtimeEngine.set_midi_fx", _midi_fx, "config.stages[0].semitones"),
    ("RealtimeEngine.set_part_rig", _engine_part_rig, "inserts[0].params.gainDb"),
    ("Project.set_part_rig", _project_part_rig, "inserts[0].params.gainDb"),
    ("Mixer", _mixer_scene, "scene.strips[0].faderDb"),
    ("Project.set_mixer_scene", _project_scene, "scene.strips[0].faderDb"),
    ("PlaybackRenderer", _playback, "config.loudness.targetLufs"),
    ("StreamingEqualizer.set_band", _streaming_eq_band, "band.gainDb"),
    ("RealtimeVoiceChanger", _voice_changer, "config.pitch.semitones"),
    ("master_audio", _chain_config, "overrides.eq.bands.0.gainDb"),
]


@pytest.mark.parametrize("value", [_NAN, _INF, -_INF], ids=["nan", "inf", "-inf"])
@pytest.mark.parametrize(("entry", "call", "path"), _FAMILIES, ids=[f[0] for f in _FAMILIES])
def test_a_non_finite_leaf_is_refused_naming_its_path(
    entry: str, call: Callable[[float], Any], path: str, value: float
) -> None:
    message = rf"^{re.escape(entry)}: {re.escape(path)} must be finite$"
    with pytest.raises(libsonare.SonareValueError, match=message):
        call(value)
