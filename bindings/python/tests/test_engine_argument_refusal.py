"""Engine argument refusals are SonareValueError; state refusals stay a coded SonareError."""

from __future__ import annotations

from collections.abc import Callable

import pytest

from libsonare import RealtimeEngine, SonareError, SonareValueError, SynthPatch
from libsonare._errors import ErrorCode, _SonareShapeError

_BAND = {"type": "peak", "frequencyHz": 1000, "gainDb": 3, "q": 1, "enabled": True}
_UNKNOWN_ID = 99

_VALUE_REFUSALS: list[tuple[str, Callable[[RealtimeEngine], object]]] = [
    ("unknown_synth_preset", lambda e: e.set_synth_instrument("no-such-preset", destination_id=3)),
    ("track_sends_unknown_track", lambda e: e.set_track_sends(_UNKNOWN_ID, [])),
    ("track_output_bus_unknown_track", lambda e: e.set_track_output_bus(_UNKNOWN_ID, None)),
    ("bus_strip_pan_bus_zero", lambda e: e.set_bus_pan(0, 0.0)),
]


@pytest.mark.parametrize(("name", "call"), _VALUE_REFUSALS, ids=[n for n, _ in _VALUE_REFUSALS])
def test_value_refusal_is_sonare_value_error(
    name: str, call: Callable[[RealtimeEngine], object]
) -> None:
    with RealtimeEngine(sample_rate=48000, max_block_size=64) as engine:
        with pytest.raises(SonareValueError) as exc:
            call(engine)
        assert exc.value.code == int(ErrorCode.INVALID_PARAMETER)
        assert isinstance(exc.value, SonareError)


def test_an_undeclared_engine_param_key_is_a_shape_refusal() -> None:
    with RealtimeEngine(sample_rate=48000, max_block_size=64) as engine:
        with pytest.raises(TypeError, match="noSuchKey") as exc:
            engine.set_synth_instrument(
                SynthPatch(engine_mode="bowedString", engine_params={"noSuchKey": 1.0}),
                destination_id=3,
            )
        # Also the released SonareValueError, so either handler catches it.
        assert type(exc.value) is _SonareShapeError
        assert exc.value.code == int(ErrorCode.INVALID_PARAMETER)


_MASTER_INSERT_SETTERS: list[tuple[str, Callable[[RealtimeEngine], object]]] = [
    ("insert_bypassed", lambda e: e.set_strip_insert_bypassed("master", 0, True)),
    (
        "insert_param_by_name",
        lambda e: e.set_strip_insert_param("master", 0, "levelDb", -3.0),
    ),
]


def test_master_strip_eq_band_reaches_the_default_master_strip() -> None:
    with RealtimeEngine(sample_rate=48000, max_block_size=64) as engine:
        engine.set_strip_eq_band("master", 0, _BAND)


@pytest.mark.parametrize(
    ("name", "call"), _MASTER_INSERT_SETTERS, ids=[n for n, _ in _MASTER_INSERT_SETTERS]
)
def test_master_insert_setter_refuses_an_insert_the_default_master_strip_lacks(
    name: str, call: Callable[[RealtimeEngine], object]
) -> None:
    with RealtimeEngine(sample_rate=48000, max_block_size=64) as engine:
        with pytest.raises(SonareValueError) as exc:
            call(engine)
        assert exc.value.code == int(ErrorCode.INVALID_PARAMETER)


def test_call_on_closed_engine_is_coded_invalid_state() -> None:
    engine = RealtimeEngine(sample_rate=48000, max_block_size=64)
    engine.close()
    with pytest.raises(SonareError) as exc:
        engine.set_track_output_bus(1, None)
    assert not isinstance(exc.value, SonareValueError)
    assert exc.value.code == int(ErrorCode.INVALID_STATE)


_WRONG_TYPE: list[tuple[str, Callable[[RealtimeEngine], object]]] = [
    ("set_graph", lambda e: e.set_graph(object())),
    ("add_parameter", lambda e: e.add_parameter("gain")),
    ("set_metronome", lambda e: e.set_metronome(object())),
    ("upsert_clip", lambda e: e.upsert_clip(object())),
    ("set_clips", lambda e: e.set_clips([object()])),
    ("set_markers", lambda e: e.set_markers([object()])),
    ("set_midi_clips", lambda e: e.set_midi_clips([object()])),
    ("bounce_offline", lambda e: e.bounce_offline(object())),
    ("freeze_offline", lambda e: e.freeze_offline(object())),
    ("apply_project_timeline", lambda e: e.apply_project_timeline(object())),
]


@pytest.mark.parametrize(("name", "call"), _WRONG_TYPE, ids=[n for n, _ in _WRONG_TYPE])
def test_wrong_argument_type_is_type_error(
    name: str, call: Callable[[RealtimeEngine], object]
) -> None:
    with (
        RealtimeEngine(sample_rate=48000, max_block_size=64) as engine,
        pytest.raises(TypeError, match="must be an?"),
    ):
        call(engine)


def test_set_marker_kind_wrong_type_is_type_error() -> None:
    from libsonare import Project

    with (
        Project() as project,
        pytest.raises(
            TypeError,
            match="^Project.set_marker: kind must be one of "
            "marker, text, lyric, cuePoint, keySignature$",
        ),
    ):
        project.set_marker(1.0, kind=object())  # type: ignore[arg-type]
