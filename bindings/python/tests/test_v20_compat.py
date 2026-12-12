"""Callers written against the released 2.0.0 Python surface keep working unchanged.

Signatures are compared against ``fixtures/v200_signatures.txt``, verbatim lines of the
2.0.0 surface snapshot, without calling the functions. The returned records keep the
2.0.0 dict shape, and the error classes keep the 2.0.0 ``except`` clauses matching.
"""

from __future__ import annotations

import ast
import dataclasses
import inspect
import json
from pathlib import Path
from typing import Any

import numpy as np
import pytest

import libsonare

from ._helpers import LIB_AVAILABLE

_FIXTURE = Path(__file__).parent / "fixtures" / "v200_signatures.txt"
# Default values in the fixture are Python literals; this never runs code.
_literal = ast.literal_eval


def _split_top_level(text: str) -> list[str]:
    parts: list[str] = []
    depth = 0
    start = 0
    quote: str | None = None
    for index, char in enumerate(text):
        if quote is not None:
            if char == quote:
                quote = None
        elif char in "'\"":
            quote = char
        elif char in "([{":
            depth += 1
        elif char in ")]}":
            depth -= 1
        elif char == "," and depth == 0:
            parts.append(text[start:index].strip())
            start = index + 1
    tail = text[start:].strip()
    if tail:
        parts.append(tail)
    return parts


def _parameter_list(line: str) -> str:
    open_at = line.index("(")
    depth = 0
    for index in range(open_at, len(line)):
        if line[index] == "(":
            depth += 1
        elif line[index] == ")":
            depth -= 1
            if depth == 0:
                return line[open_at + 1 : index]
    raise AssertionError(f"unbalanced signature: {line}")


def _released_signatures() -> list[tuple[str, str]]:
    """Return ``(runtime path, parameter list)`` for every fixture line."""
    rows: list[tuple[str, str]] = []
    for line in _FIXTURE.read_text().splitlines():
        if not line or line.startswith("#"):
            continue
        head = line[: line.index("(")].split()
        path = head[2] if head[0] == "__init__" else head[0]
        rows.append((path, _parameter_list(line)))
    return rows


def _resolve(path: str) -> Any:
    target: Any = libsonare
    for part in path.split("."):
        target = getattr(target, part)
    return target


_NO_DEFAULT = object()
_NOT_LITERAL = object()


def _parse_parameter(text: str) -> tuple[str, object]:
    name_part, eq, default = text.partition("=")
    name = name_part.split(":", 1)[0].strip()
    if not eq:
        return name, _NO_DEFAULT
    try:
        return name, _literal(default.strip())
    except ValueError:
        return name, _NOT_LITERAL


def test_the_fixture_covers_the_released_entry_points() -> None:
    paths = {path for path, _ in _released_signatures()}
    assert len(paths) >= 95
    assert {"Audio.analyze_bpm", "analyze_bpm", "RealtimeEngine.set_loop", "mastering"} <= paths


@pytest.mark.parametrize(("path", "parameters"), _released_signatures())
def test_released_parameters_keep_their_position_and_default(path: str, parameters: str) -> None:
    runtime = list(inspect.signature(_resolve(path)).parameters.values())
    released = _split_top_level(parameters)
    if released[0] == "cls" and (not runtime or runtime[0].name != "cls"):
        released = released[1:]
    keyword_only = False
    for index, text in enumerate(released):
        if text == "*":
            keyword_only = True
            continue
        if text.startswith("*"):
            continue
        name, default = _parse_parameter(text)
        if keyword_only:
            matches = [p for p in runtime if p.name == name]
            assert matches, f"{path}: {name} is missing"
            current = matches[0]
            assert current.kind in (
                inspect.Parameter.POSITIONAL_OR_KEYWORD,
                inspect.Parameter.KEYWORD_ONLY,
            )
        else:
            assert index < len(runtime), f"{path}: {name} is missing"
            current = runtime[index]
            assert current.name == name, f"{path}: position {index} is {current.name}"
            assert current.kind is inspect.Parameter.POSITIONAL_OR_KEYWORD, (
                f"{path}: {name} is {current.kind.description}"
            )
        if default is _NOT_LITERAL:
            assert current.default is not inspect.Parameter.empty, (
                f"{path}: {name} lost its default"
            )
        elif default is not _NO_DEFAULT:
            assert current.default == default, f"{path}: {name} defaults to {current.default!r}"


# -- calls whose released meaning is checked by running them -------------------------------------

_needs_lib = pytest.mark.skipif(not LIB_AVAILABLE, reason="libsonare shared library missing")
_SR = 22050


def _tone(seconds: float = 0.5, hz: float = 220.0) -> np.ndarray:
    t = np.arange(int(_SR * seconds)) / _SR
    return (0.3 * np.sin(2.0 * np.pi * hz * t)).astype(np.float32)


@_needs_lib
def test_note_stretch_keeps_its_positional_signature_and_unit_default() -> None:
    tone = _tone()
    positional = libsonare.note_stretch(tone, _SR, 0, len(tone), 1.0)
    defaulted = libsonare.note_stretch(tone, _SR)
    np.testing.assert_array_equal(positional, defaulted)
    audio = libsonare.Audio.from_buffer(tone, _SR)
    np.testing.assert_array_equal(audio.note_stretch(0, len(tone)), defaulted)


@_needs_lib
def test_mastering_insert_timing_takes_params_and_rate_positionally() -> None:
    positional = libsonare.mastering_insert_timing("utility.gain", None, 48000)
    assert positional == libsonare.mastering_insert_timing("utility.gain", sample_rate=48000)


@_needs_lib
def test_mastering_is_the_released_spelling_of_loudness_normalization() -> None:
    tone = _tone(1.0)
    released = libsonare.mastering(tone, _SR, -16.0, -1.0)
    current = libsonare.mastering_normalize_loudness(
        tone, _SR, target_lufs=-16.0, ceiling_dbtp=-1.0
    )
    np.testing.assert_array_equal(released.samples, current.samples)
    method = libsonare.Audio.from_buffer(tone, _SR).mastering(-16.0, -1.0)
    np.testing.assert_array_equal(method.samples, current.samples)


def test_vocal_analysis_keeps_its_setting_defaults() -> None:
    analysis = libsonare.VocalAnalysis(
        frame_origin_sample=0.0,
        samples_per_frame=256.0,
        frame_length_samples=2048,
        f0_hz=np.zeros(4, dtype=np.float32),
        voiced=np.zeros(4, dtype=np.uint8),
        algorithm_id="host",
        algorithm_version=1,
    )
    assert (analysis.fmin_hz, analysis.fmax_hz, analysis.reference_hz) == (65.0, 2093.0, 440.0)
    assert (analysis.yin_threshold, analysis.voiced_threshold) == (0.1, 0.5)
    assert analysis.centered is True
    assert (analysis.segmentation_threshold_cents, analysis.min_note_ms) == (50.0, 30.0)


def test_key_names_are_properties_outside_the_record_fields() -> None:
    key = libsonare.Key("C", "minor", 0.5)
    assert (key.name, key.short_name) == ("C minor", "Cm")
    assert [field.name for field in dataclasses.fields(libsonare.Key)] == [
        "root",
        "mode",
        "confidence",
    ]
    assert isinstance(inspect.getattr_static(libsonare.Key, "name"), property)


def test_insert_param_info_keeps_its_released_field_order() -> None:
    released = [
        line.split()[0].split(".", 1)[1]
        for line in _FIXTURE_SNAPSHOT_FIELDS
        if line.startswith("MasteringInsertParamInfo.")
    ]
    current = [field.name for field in dataclasses.fields(libsonare.MasteringInsertParamInfo)]
    assert current[: len(released)] == released
    for field in dataclasses.fields(libsonare.MasteringInsertParamInfo)[len(released) :]:
        assert field.default is not dataclasses.MISSING or field.default_factory is not (
            dataclasses.MISSING
        )
    choice = libsonare.MasteringInsertParamChoice("linear", 0)
    assert choice.excludes == ()


# Released member order of MasteringInsertParamInfo, from the 2.0.0 snapshot's field lines.
_FIXTURE_SNAPSHOT_FIELDS = [
    f"MasteringInsertParamInfo.{name} field"
    for name in (
        "name",
        "id",
        "rt_safe",
        "type",
        "min",
        "max",
        "min_exclusive",
        "max_exclusive",
        "max_relative_to",
        "default",
        "unit",
        "ui_min",
        "ui_max",
        "scale",
        "depends_on",
        "coupled_with",
        "choices",
        "slot",
        "domain_min",
        "domain_min_exclusive",
        "domain_max",
        "domain_max_exclusive",
    )
]


# -- error classes -------------------------------------------------------------------------------


@_needs_lib
def test_an_unknown_mapping_key_still_matches_the_released_except_clause() -> None:
    project = libsonare.Project()
    with pytest.raises(libsonare.SonareValueError) as excinfo:
        project.set_tempo_segments([{"start_ppq": 0.0, "bpm": 120.0, "tempo": 1.0}])
    assert isinstance(excinfo.value, TypeError)
    assert excinfo.value.code == libsonare.ErrorCode.INVALID_PARAMETER
    assert "segments[0].tempo" in str(excinfo.value)


@_needs_lib
def test_a_library_shape_refusal_is_both_type_error_and_value_error() -> None:
    with libsonare.RealtimeEngine(48000, 256) as engine, pytest.raises(TypeError) as excinfo:
        engine.set_midi_fx(0, {"notAStage": 1})
    assert isinstance(excinfo.value, libsonare.SonareValueError)
    assert excinfo.value.code == libsonare.ErrorCode.INVALID_PARAMETER


# -- zero as the default -------------------------------------------------------------------------


@_needs_lib
def test_a_zero_vibrato_cutoff_selects_the_default() -> None:
    f0_hz = np.full(200, 220.0, dtype=np.float32)
    f0_hz *= (2.0 ** (40.0 * np.sin(np.arange(200) / 10.0) / 1200.0)).astype(np.float32)
    zero = libsonare.decompose_note_pitch(f0_hz, 100.0, 220.0, vibrato_cutoff_hz=0.0)
    default = libsonare.decompose_note_pitch(f0_hz, 100.0, 220.0)
    np.testing.assert_array_equal(zero.vibrato_cents, default.vibrato_cents)
    np.testing.assert_array_equal(zero.drift_cents, default.drift_cents)


@_needs_lib
def test_a_zero_zone_gain_is_accepted() -> None:
    with libsonare.SampleBank() as bank:
        index = bank.add_sample(_tone(0.1))
        bank.add_zone(0, sample_index=index, gain=0.0)
        assert bank.set_count == 1


@_needs_lib
def test_capture_frames_are_not_capped_below_the_released_range() -> None:
    # The source token is checked after the counts and before any allocation, so the
    # refusal naming it shows the frame count passed.
    with libsonare.RealtimeEngine(48000, 256) as engine:
        with pytest.raises(libsonare.SonareValueError, match="source"):
            engine.configure_capture(
                capacity_frames=600_000_000,
                num_channels=1,
                source="nowhere",  # type: ignore[arg-type]
            )
        with pytest.raises(libsonare.SonareValueError, match="num_channels"):
            engine.configure_capture(capacity_frames=16, num_channels=65)


# -- results keep the released dict shape --------------------------------------------------------

_DICT_RECORDS = (
    "ChordSymbolFields",
    "PlaybackDiagnostics",
    "PlaybackLatency",
    "PlaybackStageLatency",
    "ProjectTempoCandidate",
    "ProjectTempoSegment",
    "ProjectTimeSignatureFields",
    "RealtimeVoiceChangerValidatePresetJsonResult",
    "StreamingRetuneAppliedConfig",
    "SystemInfo",
    "SystemInfoCpu",
    "SystemInfoMemory",
    "SystemInfoParallel",
)


def _records() -> list[type[Any]]:
    return [getattr(libsonare, name) for name in _DICT_RECORDS]


def test_no_record_attribute_shadows_a_dict_method() -> None:
    for record in _records():
        assert issubclass(record, dict)
        attributes = {
            name
            for cls in record.__mro__
            if cls is not dict and cls is not object
            for name, member in vars(cls).items()
            if isinstance(member, property)
        }
        assert attributes, record.__name__
        assert attributes.isdisjoint(dir(dict)), (record.__name__, attributes & set(dir(dict)))


def _behaves_as_released_dict(value: Any, literal: dict[str, Any]) -> None:
    assert dict in type(value).__mro__
    assert value == literal
    assert json.loads(json.dumps(value)) == json.loads(json.dumps(literal))
    assert {**value} == literal


@_needs_lib
def test_tempo_segments_round_trip_through_their_setter_as_dicts() -> None:
    project = libsonare.Project()
    project.set_tempo_segments([{"start_ppq": 0.0, "bpm": 120.0}])
    segments = project.tempo_segments()
    _behaves_as_released_dict(segments[0], {"start_ppq": 0.0, "bpm": 120.0, "end_bpm": 0.0})
    assert segments[0].bpm == 120.0
    segments[0]["bpm"] = 90.0
    project.set_tempo_segments(segments)
    assert project.tempo_segments()[0]["bpm"] == 90.0

    project.set_time_signatures([{"start_ppq": 0.0, "numerator": 3, "denominator": 4}])
    meters = project.time_signatures()
    _behaves_as_released_dict(meters[0], {"start_ppq": 0.0, "numerator": 3, "denominator": 4})
    project.set_time_signatures(meters)
    assert project.time_signatures()[0].numerator == 3


@_needs_lib
def test_chord_symbol_fields_spread_into_an_annotation() -> None:
    chord = libsonare.Chord(libsonare.PitchClass(7), "dominant7", 0.0, 1.0, 1.0)
    fields = libsonare.chord_symbol_from_analysis(chord)
    _behaves_as_released_dict(fields, {"root_pc": 7, "quality": "dominant", "extensions": [7]})
    assert "slash_bass_pc" not in fields
    assert fields.slash_bass_pc is None
    assert fields.extensions is fields["extensions"]
    project = libsonare.Project()
    project.annotate_chords([{"start_ppq": 0.0, "end_ppq": 960.0, **fields}])


@_needs_lib
def test_system_info_is_the_document_with_absent_facts_left_out() -> None:
    info = libsonare.system_info()
    assert dict in type(info).__mro__
    assert set(info) <= {"cpu", "memory", "parallel"}
    json.dumps(info)
    assert info["parallel"]["workers"] == info.parallel.workers
    for key in ("logical_cores", "physical_cores"):
        assert info.cpu.get(key) == getattr(info.cpu, key)


@_needs_lib
def test_preset_validation_reports_the_released_keys() -> None:
    preset = libsonare.realtime_voice_changer_preset_json("brightIdol")
    accepted = libsonare.validate_realtime_voice_changer_preset_json(preset)
    assert set(accepted) == {"ok", "normalizedJson"}
    assert accepted["ok"] is True and accepted.normalized_json == accepted["normalizedJson"]
    refused = libsonare.validate_realtime_voice_changer_preset_json("{}")
    assert set(refused) == {"ok", "error"}
    assert refused.error == refused["error"] and refused.normalized_json is None


@_needs_lib
def test_streaming_retune_reports_an_automatic_grain_as_none() -> None:
    with libsonare.StreamingRetune(pitch_semitones=2.0, mix=0.5) as retune:
        config = retune.config()
        _behaves_as_released_dict(
            config, {"pitch_semitones": 2.0, "mix": 0.5, "grain_size_samples": None}
        )
        assert config.grain_size_samples is None
    with libsonare.StreamingRetune(grain_size_samples="auto") as retune:
        assert retune.config()["grain_size_samples"] is None


@_needs_lib
def test_playback_diagnostics_keep_the_camel_case_document() -> None:
    with libsonare.PlaybackRenderer({}, max_block_size=128, sample_rate=48000) as renderer:
        diagnostics = renderer.diagnostics()
    assert dict in type(diagnostics).__mro__
    json.dumps(diagnostics)
    assert isinstance(diagnostics["inactiveStages"], list)
    assert diagnostics.inactive_stages is diagnostics["inactiveStages"]
    assert diagnostics.latency["samples"] == diagnostics.latency.samples
    for name, entry in diagnostics["latency"]["stages"].items():
        assert dict in type(entry).__mro__
        assert diagnostics.latency.stages[name].samples == entry["samples"]
    assert diagnostics.active_input_layout == diagnostics["activeInputLayout"]


@_needs_lib
def test_analyze_tempo_candidates_keep_the_time_signature_key() -> None:
    project = libsonare.Project()
    clicks = np.zeros(_SR * 4, dtype=np.float32)
    clicks[:: _SR // 2] = 1.0
    candidates = project.analyze_tempo(clicks, _SR)
    assert candidates
    first = candidates[0]
    assert dict in type(first).__mro__
    assert set(first) == {"bpm", "confidence", "label", "time_signature_count", "time_signature"}
    assert first.first_time_signature is first["time_signature"]
    assert set(first["time_signature"]) == {"start_ppq", "numerator", "denominator"}
    json.dumps(candidates)


def _stub_returns(stub: str) -> dict[str, str]:
    tree = ast.parse((Path(libsonare.__file__).parent / stub).read_text())
    return {
        node.name: ast.unparse(node.returns)
        for node in tree.body
        if isinstance(node, ast.FunctionDef) and node.returns is not None
    }


def test_dict_results_keep_their_released_annotations() -> None:
    stub = _stub_returns("analyzer.pyi")
    assert stub["system_info"] == "dict[str, Any]"
    assert stub["validate_realtime_voice_changer_preset_json"] == "dict[str, object]"
    runtime = {
        libsonare.PlaybackRenderer.diagnostics: "dict[str, Any]",
        libsonare.chord_symbol_from_analysis: "dict[str, object]",
        libsonare.Project.analyze_tempo: "list[dict[str, object]]",
        libsonare.Project.tempo_segments: "list[dict[str, float]]",
        libsonare.Project.time_signatures: "list[dict[str, float | int]]",
        libsonare.StreamingRetune.config: "dict[str, float | int | None]",
    }
    for function, annotation in runtime.items():
        assert inspect.unwrap(function).__annotations__["return"] == annotation


# -- library skew --------------------------------------------------------------------------------


class _FakeLibrary:
    """A loaded library stand-in exposing only the named symbols."""

    def __init__(self, *symbols: str) -> None:
        for symbol in symbols:
            setattr(self, symbol, object())


def test_a_library_without_a_required_symbol_is_an_abi_mismatch() -> None:
    from libsonare import _ffi

    with pytest.raises(libsonare.SonareError) as excinfo:
        _ffi._check_required_symbols(_FakeLibrary(), "libfake")
    assert excinfo.value.code == libsonare.ErrorCode.ABI_MISMATCH
    assert "sonare_engine_clip_init_sized" in str(excinfo.value)
    _ffi._check_required_symbols(_FakeLibrary(*_ffi._REQUIRED_SINCE_2_0), "libfake")


def test_a_library_of_another_major_is_an_abi_mismatch() -> None:
    from libsonare import _ffi

    with pytest.raises(libsonare.SonareError) as excinfo:
        _ffi._check_library_major("3.0.0", "libfake", package_major=2)
    assert excinfo.value.code == libsonare.ErrorCode.ABI_MISMATCH
    _ffi._check_library_major("2.4.1", "libfake", package_major=2)
