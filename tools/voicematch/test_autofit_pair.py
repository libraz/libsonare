"""Fixed two-point comparisons for autofit's runtime tuning path."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))

import autofit
from knobs import Knob


def _knob(label="engine.voice", *, start=1.0, lo=0.0, hi=2.0, tunable=True):
    return Knob(
        label=label,
        lo=lo,
        hi=hi,
        log=False,
        start_value=start,
        tunable=label if tunable else None,
    )


def _compare_args(**changes):
    values = {
        "compare_overrides": "engine.voice=1.5",
        "lib": "/tmp/libsonare.dylib",
        "dry_run": True,
        "short_run": True,
        "max_evals": 2,
        "evals_per_knob": 0,
        "start_overrides": "",
        "base_overrides": "",
        "stages": False,
        "grid": 0,
        "screen": False,
        "diagnose": False,
        "dump_knobs": False,
        "oracle_cache_write": False,
    }
    values.update(changes)
    return argparse.Namespace(**values)


def test_compare_mode_requires_exactly_two_runtime_evaluations():
    assert autofit._compare_mode(_compare_args())


@pytest.mark.parametrize(
    ("changes", "message"),
    [
        ({"lib": ""}, "--lib"),
        ({"dry_run": False}, "--dry-run"),
        ({"short_run": False}, "--short-run"),
        ({"max_evals": 3}, "--max-evals 2"),
        ({"evals_per_knob": 1}, "--evals-per-knob"),
        ({"start_overrides": "engine.voice=1"}, "--start-overrides"),
        ({"base_overrides": "engine.other=1"}, "--base-overrides"),
        ({"stages": True}, "--stages"),
        ({"grid": 3}, "--grid"),
        ({"screen": True}, "--screen"),
        ({"diagnose": True}, "--diagnose"),
        ({"dump_knobs": True}, "--dump-knobs"),
        ({"oracle_cache_write": True}, "--oracle-cache-write"),
    ],
)
def test_compare_mode_refuses_incompatible_options(changes, message):
    with pytest.raises(ValueError, match=message):
        autofit._compare_mode(_compare_args(**changes))


def test_compare_mode_refuses_an_empty_candidate():
    with pytest.raises(ValueError, match="at least one key=value"):
        autofit._compare_mode(_compare_args(compare_overrides=" "))


def test_hand_spec_comparison_keeps_the_tuning_catalogue(monkeypatch):
    catalogue = object()
    calls = []
    monkeypatch.setattr(
        autofit,
        "_tuning_catalogue",
        lambda args, build_dir: calls.append((args.lib, build_dir)) or catalogue,
    )

    retained = autofit._catalogue_for_run(
        _compare_args(), Path("/prebuilt"), None, compare_mode=True
    )
    discarded = autofit._catalogue_for_run(
        _compare_args(), Path("/prebuilt"), None, compare_mode=False
    )

    assert retained is catalogue
    assert discarded is None
    assert calls == [("/tmp/libsonare.dylib", Path("/prebuilt"))] * 2


def test_compare_values_resolves_aliases_and_keeps_omitted_knobs_at_shipped_values(
    monkeypatch,
):
    knobs = [_knob(), _knob("engine.other", start=0.5)]
    monkeypatch.setattr(autofit, "scan_tunables", lambda: {"engine.voice": None})

    values, normalized = autofit._compare_values("voice=1.5", knobs, [1.0, 0.5])

    assert values == [1.5, 0.5]
    assert normalized == "engine.voice=1.5"


@pytest.mark.parametrize(
    ("text", "message"),
    [
        ("engine.voice=1,engine.voice=1.5", "given twice"),
        ("unknown=1", "not a runtime knob"),
        ("engine.voice=nan", "must be finite"),
        ("engine.voice=inf", "must be finite"),
        ("engine.voice=2.1", "outside the knob range"),
        ("engine.voice=1.0", "unchanged from the shipped values"),
        ("engine.voice=bad", "not a number"),
    ],
)
def test_compare_values_refuses_invalid_candidates(monkeypatch, text, message):
    monkeypatch.setattr(autofit, "scan_tunables", lambda: {"engine.voice": None})

    with pytest.raises(ValueError, match=message):
        autofit._compare_values(text, [_knob()], [1.0])


def test_compare_values_only_accepts_runtime_knobs():
    with pytest.raises(ValueError, match=r"runtime \(tunable\) knobs only"):
        autofit._compare_values("engine.voice=1.5", [_knob(tunable=False)], [1.0])


def test_fixed_candidate_is_scored_second_by_the_same_evaluator():
    class RecordingEvaluator:
        def __init__(self):
            self.points = []

        def __call__(self, values):
            self.points.append(list(values))

    evaluator = RecordingEvaluator()
    autofit._score_comparison(evaluator, [1.0, 0.5], [1.5, 0.5])

    assert evaluator.points == [[1.0, 0.5], [1.5, 0.5]]


def test_parser_exposes_compare_overrides_as_opt_in():
    args = autofit.build_parser().parse_args(
        ["--spec", "auto", "--program", "0", "--compare-overrides", "voice=1.5"]
    )

    assert args.compare_overrides == "voice=1.5"


def test_comparison_keeps_the_losing_candidates_training_score(tmp_path):
    import json

    path = tmp_path / "fit.json"
    path.write_text("{}")
    scores = autofit._score_comparison(lambda point: point[0], [1.0], [1.5])
    autofit._fold_comparison(str(path), "v.gain=1.5", [1.0], [1.5], "shipped values", scores)
    comparison = json.loads(path.read_text())["comparison"]
    assert comparison["training_loss"] == {"shipped_values": 1.0, "candidate": 1.5}
    assert comparison["selected"] == "shipped values"
