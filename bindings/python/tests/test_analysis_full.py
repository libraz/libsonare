"""Tests for the full analyze() JSON path, melody pYIN/center, and progress.

These cover the full analysis result surface:
- ``analyze()`` returning the full result (chords/sections/timbre/dynamics/
  rhythm/melody/form plus per-beat strengths) via ``sonare_analyze_json``.
- ``analyze_melody(use_pyin=...)`` / ``center=...`` routing through
  ``sonare_analyze_melody``.
- ``analyze(on_progress=...)`` invoking the progress callback.
"""

from __future__ import annotations

import contextlib
import math
from collections.abc import Iterator
from typing import Any, get_args

import pytest

import libsonare

from ._helpers import LIB_AVAILABLE

pytestmark = pytest.mark.skipif(not LIB_AVAILABLE, reason="libsonare shared library not available")


def _generate_test_signal(sample_rate: int = 22050, duration: float = 4.0) -> list[float]:
    """Generate a pulsed C-major-ish tonal signal with a steady beat.

    The amplitude is gated at ~2 Hz so the analyzer has both tonal content
    (for key/chords) and a periodic envelope (for beats/rhythm).
    """
    n = int(sample_rate * duration)
    freqs = (261.63, 329.63, 392.0)  # C major triad
    beat_hz = 2.0
    out: list[float] = []
    for i in range(n):
        t = i / sample_rate
        env = 0.5 + 0.5 * math.cos(2 * math.pi * beat_hz * t)
        sample = sum(math.sin(2 * math.pi * f * t) for f in freqs) / len(freqs)
        out.append(0.6 * env * sample)
    return out


# The four summary blocks the core writes on every analysis; synthetic payloads
# below carry them so each test exercises only the field it is about.
_SUMMARY_BLOCKS: dict[str, object] = {
    "timbre": {
        "brightness": 0.5,
        "warmth": 0.5,
        "density": 0.5,
        "roughness": 0.5,
        "complexity": 0.5,
    },
    "dynamics": {
        "dynamicRangeDb": 10.0,
        "peakDb": -1.0,
        "rmsDb": -12.0,
        "crestFactor": 4.0,
        "loudnessRangeLu": 5.0,
        "isCompressed": False,
    },
    "rhythm": {
        "timeSignature": {"numerator": 4, "denominator": 4, "confidence": 0.8},
        "syncopation": 0.1,
        "grooveType": "straight",
        "patternRegularity": 0.9,
        "tempoStability": 0.9,
    },
    "melody": {
        "pitchRangeOctaves": 1.0,
        "pitchStability": 0.5,
        "meanFrequencyHz": 220.0,
        "vibratoRateHz": 0.0,
        "pitches": [],
    },
}


_CHORD: dict[str, object] = {
    "root": 0,
    "bass": 0,
    "quality": 0,
    "startSec": 0.0,
    "endSec": 1.0,
    "durationSec": 1.0,
    "confidence": 1.0,
    "name": "C",
    "romanNumeral": "",
}
_SECTION: dict[str, object] = {
    "type": 3,
    "startSec": 0.0,
    "endSec": 1.0,
    "energyLevel": 0.5,
    "confidence": 1.0,
    "group": 0,
    "name": "Chorus",
}


def _payload(**fields: object) -> dict[str, object]:
    """A document with every key the core always writes, ``fields`` replacing top-level keys."""
    meter = {"numerator": 4, "denominator": 4, "confidence": 0.8}
    base: dict[str, object] = {
        "bpmConfidence": 0.0,
        "bpmCandidates": [],
        "key": {"root": 0, "mode": 0, "confidence": 0.0, "name": "C major", "shortName": "C"},
        "timeSignature": dict(meter),
        "timeSignatureCandidates": [],
        "beats": [],
        "downbeats": [],
        "downbeatPhase": 0,
        "beatObservations": {
            "accent": [],
            "hasAttack": [],
            "lowFrequencyEnergy": [],
            "subdivisionAccent": [],
            "chordChange": [],
        },
        "beatLocalBpm": [],
        "chords": [],
        "sections": [],
        "form": "",
        "tuningCents": 0.0,
        **_SUMMARY_BLOCKS,
    }
    return {**base, **fields}


def test_parse_analysis_json_requires_every_summary_block() -> None:
    """The core always writes timbre, dynamics, rhythm and melody, so a missing one is refused."""
    from libsonare._analysis_detection import _parse_analysis_json

    for missing in _SUMMARY_BLOCKS:
        payload = _payload()
        del payload[missing]
        with pytest.raises(KeyError, match=missing):
            _parse_analysis_json(payload)


def test_analyze_always_carries_every_summary_block(analyze_result: Any) -> None:
    from libsonare import AnalysisDynamics, AnalysisRhythm, MelodyResult, TimbreFrame

    result = analyze_result
    assert isinstance(result.timbre, TimbreFrame)
    assert isinstance(result.dynamics, AnalysisDynamics)
    assert isinstance(result.rhythm, AnalysisRhythm)
    assert isinstance(result.melody, MelodyResult)


def test_parse_analysis_json_retains_tempo_and_meter_hypotheses() -> None:
    """The rich JSON decoder keeps the existing estimator candidates intact."""
    from libsonare._analysis_detection import _parse_analysis_json

    result = _parse_analysis_json(
        _payload(
            bpm=120.0,
            bpmConfidence=0.9,
            bpmCandidates=[
                {"bpm": 120.0, "confidence": 0.9, "relation": "primary"},
                {"bpm": 60.0, "confidence": 0.4, "relation": "half"},
            ],
            timeSignatureCandidates=[
                {"numerator": 4, "denominator": 4, "confidence": 0.7},
                {"numerator": 3, "denominator": 4, "confidence": 0.3},
            ],
        )
    )

    assert [(candidate.bpm, candidate.relation) for candidate in result.bpm_candidates] == [
        (120.0, "primary"),
        (60.0, "half"),
    ]
    assert [str(candidate) for candidate in result.time_signature_candidates] == ["4/4", "3/4"]


@pytest.fixture(scope="module")
def analyze_result():
    """One full analyze() pass shared by every shape/type assertion below.

    The full pipeline takes seconds even on a 4 s signal; the tests in this
    module only inspect different facets of the same deterministic result, so
    computing it once keeps the default suite fast.
    """
    return libsonare.analyze(_generate_test_signal(), sample_rate=22050)


@pytest.fixture(scope="module")
def progress_result():
    """One analyze(on_progress=...) pass plus its recorded callback calls."""
    calls: list[tuple[float, str]] = []

    def _on_progress(progress: float, stage: str) -> None:
        calls.append((progress, stage))

    result = libsonare.analyze(_generate_test_signal(), sample_rate=22050, on_progress=_on_progress)
    return result, calls


def test_analyze_returns_extended_fields(analyze_result) -> None:
    """analyze() returns the full set of fields with correct types."""
    from libsonare import (
        AnalysisDynamics,
        AnalysisResult,
        AnalysisRhythm,
        Key,
        MelodyResult,
        TimbreFrame,
        TimeSignature,
    )
    from libsonare.types import KeyMode, PitchClass

    result = analyze_result

    assert isinstance(result, AnalysisResult)

    # Existing fields preserved with correct types.
    assert isinstance(result.bpm, float)
    assert isinstance(result.bpm_confidence, float)
    assert isinstance(result.key, Key)
    assert isinstance(result.key.root, PitchClass)
    assert result.key.mode in get_args(KeyMode)
    assert isinstance(result.time_signature, TimeSignature)
    assert isinstance(result.beats, list)
    assert all(isinstance(b, libsonare.Beat) for b in result.beats)
    assert all(isinstance(b.time_sec, float) for b in result.beats)

    # New fields present.
    assert isinstance(result.downbeats, list)
    assert isinstance(result.chords, list)
    assert isinstance(result.sections, list)
    assert isinstance(result.form, str)

    assert isinstance(result.timbre, TimbreFrame)
    assert isinstance(result.dynamics, AnalysisDynamics)
    assert isinstance(result.rhythm, AnalysisRhythm)
    assert isinstance(result.melody, MelodyResult)


def test_analysis_json_uses_canonical_display_names() -> None:
    """Names emitted by the core are authoritative; Python must not rebuild them."""
    from libsonare._analysis_detection import _parse_analysis_json

    result = _parse_analysis_json(
        _payload(
            chords=[{**_CHORD, "name": "canonical-chord"}],
            sections=[{**_SECTION, "type": 2, "name": "canonical-section", "group": 3}],
        )
    )
    assert result.chords[0].name == "canonical-chord"
    assert result.sections[0].name == "canonical-section"
    assert result.sections[0].group == 3


def test_analyze_beats_carry_a_strength_each(analyze_result) -> None:
    """Every beat has a float strength and downbeats are drawn from the beats (JSON path)."""
    result = analyze_result
    assert all(isinstance(b.strength, float) for b in result.beats)
    beat_times = {b.time_sec for b in result.beats}
    assert all(d.time_sec in beat_times for d in result.downbeats)


def test_analyze_sub_result_types(analyze_result) -> None:
    """The JSON-decoded sub-results expose the expected scalar fields."""
    from libsonare import AnalysisChord, Section
    from libsonare.types import PitchClass, SectionType

    result = analyze_result

    # Timbre / dynamics / rhythm scalar shapes.
    assert isinstance(result.timbre.brightness, float)
    assert isinstance(result.timbre.complexity, float)
    assert isinstance(result.dynamics.dynamic_range_db, float)
    assert isinstance(result.dynamics.is_compressed, bool)
    assert isinstance(result.rhythm.syncopation, float)
    assert isinstance(result.rhythm.groove_type, str)
    assert isinstance(result.melody.mean_frequency_hz, float)
    assert isinstance(result.melody.points, list)

    # Chords map to Chord with enum roots; sections to Section with enum types.
    for chord in result.chords:
        assert isinstance(chord, AnalysisChord)
        assert isinstance(chord.root, PitchClass)
        assert isinstance(chord.quality, str)
    for section in result.sections:
        assert isinstance(section, Section)
        assert section.type in get_args(SectionType)


def test_analyze_melody_default_runs() -> None:
    """analyze_melody with defaults returns a MelodyResult contour."""
    from libsonare import MelodyResult

    samples = _generate_test_signal(duration=2.0)
    result = libsonare.analyze_melody(samples, sample_rate=22050)
    assert isinstance(result, MelodyResult)
    assert isinstance(result.points, list)
    assert isinstance(result.mean_frequency_hz, float)


def test_analyze_melody_pyin_runs() -> None:
    """analyze_melody(use_pyin=True) runs via the extended entry point."""
    from libsonare import MelodyResult

    samples = _generate_test_signal(duration=2.0)
    result = libsonare.analyze_melody(samples, sample_rate=22050, use_pyin=True)
    assert isinstance(result, MelodyResult)
    assert isinstance(result.points, list)


def test_analyze_melody_center_flag_runs() -> None:
    """analyze_melody(center=False) runs via the extended entry point."""
    from libsonare import MelodyResult

    samples = _generate_test_signal(duration=2.0)
    centered = libsonare.analyze_melody(samples, sample_rate=22050, center=True)
    uncentered = libsonare.analyze_melody(samples, sample_rate=22050, center=False)
    assert isinstance(centered, MelodyResult)
    assert isinstance(uncentered, MelodyResult)


def test_analyze_progress_invokes_callback(progress_result) -> None:
    """A void progress callback remains compatible and returns a rich result."""
    from libsonare import AnalysisResult

    result, calls = progress_result

    assert isinstance(result, AnalysisResult)
    assert len(calls) > 0
    for progress, stage in calls:
        assert isinstance(progress, float)
        assert isinstance(stage, str)


def test_analyze_progress_false_result_does_not_cancel() -> None:
    """A progress callback's boolean return value is ignored."""
    calls: list[float] = []

    def on_progress(progress: float, _stage: str) -> object:
        calls.append(progress)
        return False

    result = libsonare.analyze(
        _generate_test_signal(duration=1.0), sample_rate=22050, on_progress=on_progress
    )

    assert any(progress > 0.5 for progress in calls)
    assert isinstance(result, libsonare.AnalysisResult)


def test_analyze_progress_cancel_callable_cancels_without_a_result() -> None:
    """The keyword-only cancel callable maps to the native cancellation callback."""
    result = None

    with pytest.raises(libsonare.SonareError) as exc:
        result = libsonare.analyze(
            _generate_test_signal(duration=1.0), sample_rate=22050, cancel=lambda: True
        )

    assert exc.value.code == 8
    assert result is None


def test_analyze_progress_no_callback() -> None:
    """analyze takes the cancellable path with no progress callback registered."""
    from libsonare import AnalysisResult

    # A short signal suffices: only the NULL-callback code path is under test.
    samples = _generate_test_signal(duration=1.0)
    result = libsonare.analyze(samples, sample_rate=22050, cancel=lambda: False)
    assert isinstance(result, AnalysisResult)


def test_analyze_progress_matches_analyze_shape(analyze_result, progress_result) -> None:
    """analyze with a callback returns the same-shaped result as without."""
    a = analyze_result
    b, _ = progress_result

    # Same field presence / list lengths align (deterministic on identical input).
    assert len(a.beats) == len(b.beats)
    assert len(a.downbeats) == len(b.downbeats)
    assert len(a.chords) == len(b.chords)
    assert len(a.sections) == len(b.sections)
    assert a.form == b.form
    assert a.timbre == b.timbre
    assert a.dynamics == b.dynamics
    assert a.rhythm == b.rhythm
    assert a.melody == b.melody


@contextlib.contextmanager
def _raises_malformed(match: str) -> Iterator[None]:
    """A value of the library's own output the mirror cannot read: coded INVALID_FORMAT."""
    with pytest.raises(libsonare.SonareError, match=match) as caught:
        yield
    assert not isinstance(caught.value, libsonare.SonareValueError)
    assert caught.value.code == libsonare.ErrorCode.INVALID_FORMAT


def test_parse_analysis_json_rejects_an_unmirrored_section_type() -> None:
    """A section ordinal outside SectionType names a drifted enum mirror.

    Substituting "unknown" for it would present the drift as an analysis result,
    so the decoder raises and names the ordinal instead.
    """
    from libsonare._analysis_detection import _parse_analysis_json

    def parse(section: dict[str, object]) -> object:
        return _parse_analysis_json(_payload(sections=[section]))

    with _raises_malformed("unknown section type ordinal: 99$"):
        parse({**_SECTION, "type": 99})

    untyped = dict(_SECTION)
    del untyped["type"]
    with _raises_malformed("missing its type"):
        parse(untyped)

    result = parse(_SECTION)
    assert result.sections[0].type == "chorus"  # type: ignore[attr-defined]


def test_parse_analysis_json_rejects_an_unmirrored_chord_quality() -> None:
    """An "unknown" chord quality and an unmapped ordinal are not the same thing.

    The analyzer reports "unknown" through an ordinal of its own, so an ordinal
    outside the table means the mirror has drifted rather than that the chord
    was unrecognized.
    """
    from libsonare._analysis_detection import _parse_analysis_json

    def parse(chord: dict[str, object]) -> object:
        return _parse_analysis_json(_payload(chords=[chord]))

    with _raises_malformed("unknown chord quality ordinal: 99$"):
        parse({**_CHORD, "quality": 99})

    # The genuine "unknown" quality round-trips; a chord with no quality is not a chord the
    # core writes, so it is refused rather than read as "unknown".
    assert parse({**_CHORD, "quality": 9}).chords[0].quality == "unknown"  # type: ignore[attr-defined]
    unqualified = dict(_CHORD)
    del unqualified["quality"]
    with pytest.raises(KeyError, match="quality"):
        parse(unqualified)


def test_parse_analysis_json_refuses_an_unmirrored_bpm_relation() -> None:
    from libsonare._analysis_detection import _parse_analysis_json

    candidate = {"bpm": 120.0, "confidence": 0.9, "relation": "triple"}
    with _raises_malformed("unknown BPM candidate relation token: triple$"):
        _parse_analysis_json(_payload(bpmCandidates=[candidate]))


def test_a_streamed_chord_quality_outside_the_mirror_is_refused() -> None:
    from libsonare import CHORD_QUALITIES
    from libsonare.streaming import _chord_change

    assert _chord_change(0, CHORD_QUALITIES.index("unknown"), 0.0, 0.5).quality == "unknown"
    with _raises_malformed("unknown chord quality ordinal: 99$"):
        _chord_change(0, 99, 0.0, 0.5)


@pytest.mark.parametrize("ordinal", [-1, 99])
def test_library_ordinals_outside_their_mirror_are_malformed_output(
    ordinal: int, monkeypatch: pytest.MonkeyPatch
) -> None:
    import ctypes

    from libsonare import _acoustic
    from libsonare._analysis_music import _chords_from_c
    from libsonare._engine_conversions import _capture_source_name, _marker_kind_name
    from libsonare._ffi_types_streaming import SonareChord, SonareChordAnalysisResult

    chords = (SonareChord * 1)(SonareChord(root=0, quality=ordinal, bass=0))
    result = SonareChordAnalysisResult(
        chords=ctypes.cast(chords, ctypes.POINTER(SonareChord)), chord_count=1
    )
    with _raises_malformed(f"unknown chord quality ordinal: {ordinal}$"):
        _chords_from_c(result)
    with _raises_malformed(f"unknown marker kind ordinal: {ordinal}$"):
        _marker_kind_name(ordinal)
    with _raises_malformed(f"unknown capture source ordinal: {ordinal}$"):
        _capture_source_name(ordinal)
    monkeypatch.setattr(_acoustic, "_last_diagnostics", lambda: [(1, "late", ordinal)])
    with _raises_malformed(f"unknown diagnostic severity ordinal: {ordinal}$"):
        _acoustic._read_diagnostics()
    monkeypatch.setattr(_acoustic, "_last_diagnostics", lambda: [(1, "late", 1)])
    assert _acoustic._read_diagnostics()[0].severity == "warning"
    assert _marker_kind_name(0) == "marker"
    assert _capture_source_name(1) == "input"


@pytest.mark.parametrize("ordinal", [3, 99])
def test_a_tempo_candidate_kind_outside_the_mirror_is_malformed_output(
    ordinal: int, monkeypatch: pytest.MonkeyPatch
) -> None:
    from types import SimpleNamespace

    from libsonare import Project, _project_inspection
    from libsonare._project_model import _TEMPO_LABELS

    def fake_analyze_tempo(_handle, _audio, _length, _rate, _options, candidates, _cap, count):
        candidates[0].kind = kind
        count._obj.value = 1
        return 0

    fake_lib = SimpleNamespace(sonare_project_analyze_tempo=fake_analyze_tempo)
    monkeypatch.setattr(_project_inspection, "_get_lib", lambda: fake_lib)
    with Project() as project:
        kind = len(_TEMPO_LABELS) - 1
        assert project.analyze_tempo([0.0] * 8, 22050)[0].label == _TEMPO_LABELS[kind]
        kind = ordinal
        with _raises_malformed(f"unknown tempo candidate kind ordinal: {ordinal}$"):
            project.analyze_tempo([0.0] * 8, 22050)


@pytest.mark.parametrize("ordinal", [-1, 3, 99])
def test_a_groove_type_outside_the_mirror_is_malformed_output(
    ordinal: int, monkeypatch: pytest.MonkeyPatch
) -> None:
    from types import SimpleNamespace

    from libsonare import _analysis_reports
    from libsonare._analysis_reports import _GROOVE_TYPES, analyze_rhythm

    def fake_analyze_rhythm(_samples, _length, _rate, _bpm_min, _bpm_max, _start, _fft, _hop, out):
        out._obj.groove_type = groove
        return 0

    fake_lib = SimpleNamespace(
        sonare_analyze_rhythm=fake_analyze_rhythm,
        sonare_free_rhythm_result=lambda _out: None,
    )
    monkeypatch.setattr(_analysis_reports, "_get_lib", lambda: fake_lib)
    groove = len(_GROOVE_TYPES) - 1
    assert analyze_rhythm([0.0] * 8, 22050).groove_type == _GROOVE_TYPES[groove]
    groove = ordinal
    with _raises_malformed(f"unknown groove type ordinal: {ordinal}$"):
        analyze_rhythm([0.0] * 8, 22050)


def test_a_library_pitch_class_outside_the_twelve_is_malformed_output() -> None:
    from libsonare import _ffi_types_streaming as ffi
    from libsonare._runtime import _pitch_class, _pitch_class_or_unknown
    from libsonare.streaming import _bar_chord, _chord_change, _estimate_from_c, _voted_pattern
    from libsonare.types import PitchClass

    assert _pitch_class(11) == PitchClass.B
    assert _pitch_class_or_unknown(-1) is None
    with _raises_malformed("unknown pitch class ordinal: 12$"):
        _pitch_class(12)
    with _raises_malformed("unknown pitch class ordinal: -2$"):
        _pitch_class_or_unknown(-2)
    with _raises_malformed("unknown pitch class ordinal: 13$"):
        _chord_change(13, 0, 0.0, 1.0)
    bar = ffi.SonareStreamBarChord()
    bar.root, bar.quality = 12, 0
    with _raises_malformed("unknown pitch class ordinal: 12$"):
        _bar_chord(bar)
    pattern = (ffi.SonareStreamBarChord * 2)()
    pattern[0].root, pattern[0].quality = -1, -1
    pattern[1].root, pattern[1].quality = -2, 0
    with _raises_malformed("unknown pitch class ordinal: -2$"):
        _voted_pattern(pattern, 2)
    assert _voted_pattern(pattern, 1) == [None]

    stats = ffi.SonareStreamStats()
    stats.key, stats.chord_root, stats.chord_quality, stats.current_bar = -1, -1, -1, -1
    estimate = _estimate_from_c(stats)
    assert estimate.key is None
    assert estimate.chord is None
    stats.key = 13
    with _raises_malformed("unknown pitch class ordinal: 13$"):
        _estimate_from_c(stats)
    stats.key, stats.chord_root, stats.chord_quality = 0, 13, 0
    with _raises_malformed("unknown pitch class ordinal: 13$"):
        _estimate_from_c(stats)


def test_every_ordinal_reader_refuses_a_drifted_mirror_as_malformed_output() -> None:
    from libsonare._effects_voice import _enum_name
    from libsonare._engine_mixing import _sidechain_check
    from libsonare._project_render import _diagnostic_token
    from libsonare._project_synth import _ARTICULATIONS, _synth_enum_name
    from libsonare._runtime import _key_mode_token

    with _raises_malformed("unknown key mode ordinal: 7$"):
        _key_mode_token(7)
    with _raises_malformed("unknown formant mode ordinal: 99$"):
        _enum_name("formant_mode", 99)
    with _raises_malformed("unknown diagnostic ordinal: 5$"):
        _diagnostic_token(lambda _ordinal: None, 5, "diagnostic")
    with _raises_malformed("unknown synth enum ordinal: 999$"):
        _synth_enum_name(999, _ARTICULATIONS)
    with _raises_malformed("unknown sidechain refusal ordinal: 99$"):
        _sidechain_check(99)
