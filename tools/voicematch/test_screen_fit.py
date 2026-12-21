"""Saved fit gate-path diagnostic checks."""

from __future__ import annotations

import json
import sys
from pathlib import Path
from types import SimpleNamespace

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))

import screen_fit


def _fixture(tmp_path: Path):
    source = tmp_path / "p001-test-voice"
    source.mkdir()
    gate = tmp_path / "capture_gate.json"
    gate.write_text(json.dumps({"bounds": {"attack": {"median": 5.0}}}))
    voice = {
        "slug": "p001-test-voice",
        "program": 1,
        "bank": 0,
        "patch": "test_voice",
        "capture": "capture",
        "timbre": "t0",
        "corpus": str(tmp_path / "corpus"),
        "gate": str(gate),
        "gates": [{"capture": "capture", "timbre": "t0", "patch": "test_voice", "gate": str(gate)}],
        "notes": [60],
        "validate_notes": [61],
        "velocities": [80],
    }
    report = {
        "program": 1,
        "drum_note": None,
        "objective": "test-objective",
        "base_overrides": "",
        "start_overrides": "",
        "knobs": [{"key": "test_voice.attack", "start": 1.0, "best": 0.5}],
        "selected": {"values": [0.5]},
        "path": [
            {"eval": 0, "loss": 1.0, "values": [1.0]},
            {"eval": 1, "loss": 0.5, "values": [0.5]},
        ],
        "validation": {"status": "independent", "independent": True, "start": 1.0, "best": 0.5},
    }
    verdict = {"slug": voice["slug"], "decision": "kept", "why": "gate trade"}
    (source / "voice.json").write_text(json.dumps(voice))
    (source / "fit.json").write_text(json.dumps(report))
    (source / "verdict.json").write_text(json.dumps(verdict))
    (tmp_path / "corpus").mkdir()
    live = dict(voice)
    return source, voice, report, verdict, live


def test_screen_one_refreshes_pre_and_reports_gate_path_without_mutating_source(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
):
    source, voice, _report, _verdict, live = _fixture(tmp_path)
    before = {
        name: (source / name).read_bytes() for name in ("voice.json", "fit.json", "verdict.json")
    }
    calls = []

    def compare(current, out, lib, *args, **kwargs):
        calls.append((current, out, lib, args, kwargs))
        out.write_text(
            json.dumps(
                {
                    "gate": {
                        "readings": [
                            {
                                "key": "capture:attack",
                                "stat": "median",
                                "value": 1.0,
                                "limit": 5.0,
                                "over": False,
                                "excess": 0.0,
                            }
                        ]
                    }
                }
            )
        )

    def path_screen(current, directory, lib, fit, tag):
        assert (directory / "pre.json").is_file()
        assert tag == "screen"
        return {
            "accepted": {
                "accepted": True,
                "eval": 1,
                "loss": 0.5,
                "values": [0.5],
                "load": 0.2,
                "better_count": 1,
            },
            "tried": [],
            "pre_load": 0.2,
            "improves": True,
        }

    monkeypatch.setattr(screen_fit.gate_audit, "compare_voice", compare)
    monkeypatch.setattr(screen_fit.refit, "along_the_path", path_screen)
    output = tmp_path / "screen"
    output.mkdir()
    result = screen_fit.screen_one(
        source,
        output,
        live,
        tmp_path / "libsonare.dylib",
        "test-objective",
        {"test_voice.attack": 1.0},
    )

    assert result["state"] == "screened"
    assert result["gate_safe_point_found"] is True
    assert "improved a gated statistic" in result["diagnostic_reason"]
    assert result["fresh_validation"] is False
    assert result["fresh_tail_check"] is False
    assert result["adopted"] is False
    assert calls[0][3:] == ((), {})
    assert all((source / name).read_bytes() == data for name, data in before.items())
    assert (output / voice["slug"] / "pre.json").is_file()


def test_screen_reports_accepted_point_without_floor_improvement(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
):
    source, _voice, _report, _verdict, live = _fixture(tmp_path)

    def compare(_current, out, _lib):
        out.write_text(
            json.dumps(
                {
                    "gate": {
                        "readings": [
                            {
                                "key": "capture:attack",
                                "stat": "median",
                                "value": 1.0,
                                "limit": 5.0,
                            }
                        ]
                    }
                }
            )
        )

    def path_screen(_current, _directory, _lib, _fit, _tag):
        return {
            "accepted": {"accepted": True, "eval": 1, "values": [0.5]},
            "tried": [],
            "improves": False,
        }

    monkeypatch.setattr(screen_fit.gate_audit, "compare_voice", compare)
    monkeypatch.setattr(screen_fit.refit, "along_the_path", path_screen)
    output = tmp_path / "screen"
    output.mkdir()
    result = screen_fit.screen_one(
        source,
        output,
        live,
        tmp_path / "libsonare.dylib",
        "test-objective",
        {"test_voice.attack": 1.0},
    )

    assert result["gate_safe_point_found"] is False
    assert result["diagnostic_overrides"] == "test_voice.attack=0.5"
    assert "did not improve a gated statistic" in result["diagnostic_reason"]


@pytest.mark.parametrize(
    ("change", "message"),
    [
        ({"base_overrides": "test_voice.attack=0.5"}, "unsupported fit base_overrides"),
        ({"start_overrides": "test_voice.attack=0.5"}, "unsupported fit start_overrides"),
        ({"objective": "old-objective"}, "does not match current"),
    ],
)
def test_screen_rejects_unsupported_fit_context(tmp_path: Path, change: dict, message: str):
    source, voice, report, verdict, live = _fixture(tmp_path)
    report.update(change)
    with pytest.raises(ValueError, match=message):
        screen_fit._validate(
            source,
            voice,
            report,
            verdict,
            live,
            "test-objective",
            {"test_voice.attack": 1.0},
        )


def test_screen_rejects_stale_start(tmp_path: Path):
    source, voice, report, verdict, live = _fixture(tmp_path)
    with pytest.raises(RuntimeError, match="started from values"):
        screen_fit._validate(
            source, voice, report, verdict, live, "test-objective", {"test_voice.attack": 2.0}
        )


@pytest.mark.parametrize(
    ("field", "value"),
    [
        ("program", 2),
        ("bank", 1),
        ("patch", "different"),
        ("capture", "different"),
        ("timbre", "different"),
    ],
)
def test_screen_rejects_wrong_live_voice_identity(tmp_path: Path, field: str, value: object):
    source, voice, report, verdict, live = _fixture(tmp_path)
    live[field] = value
    with pytest.raises(ValueError, match="differs from the live plan"):
        screen_fit._validate(
            source, voice, report, verdict, live, "test-objective", {"test_voice.attack": 1.0}
        )


@pytest.mark.parametrize("bad_eval", [-1, True, "3"])
def test_screen_rejects_invalid_or_duplicate_path_identifiers(tmp_path: Path, bad_eval: object):
    source, voice, report, verdict, live = _fixture(tmp_path)
    report["path"][0]["eval"] = bad_eval
    with pytest.raises(ValueError, match="evaluation id"):
        screen_fit._validate(
            source,
            voice,
            report,
            verdict,
            live,
            "test-objective",
            {"test_voice.attack": 1.0},
        )

    report["path"][0]["eval"] = 0
    report["path"][1]["eval"] = 0
    with pytest.raises(ValueError, match="duplicate evaluation id"):
        screen_fit._validate(
            source,
            voice,
            report,
            verdict,
            live,
            "test-objective",
            {"test_voice.attack": 1.0},
        )

    report["knobs"][0]["start"] = 1.0
    report["knobs"][0]["head"] = 1.0
    report["path"][0]["values"] = [1.0]
    report["path"][1]["values"] = [0.5]
    report["selected"]["values"] = [0.5]
    live["patch"] = "different"
    with pytest.raises(ValueError, match="differs from the live plan"):
        screen_fit._validate(
            source, voice, report, verdict, live, "test-objective", {"test_voice.attack": 1.0}
        )


def test_run_requires_new_output_directory(tmp_path: Path):
    output = tmp_path / "already-used"
    output.mkdir()
    with pytest.raises(FileExistsError, match="already exists"):
        screen_fit.run([tmp_path / "anything"], output)


@pytest.mark.parametrize("field", ["selected", "validation"])
def test_run_rejects_malformed_fit_object_and_continues(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, field: str
):
    bad_parent = tmp_path / "bad"
    good_parent = tmp_path / "good"
    bad_parent.mkdir()
    good_parent.mkdir()
    bad_source, _bad_voice, bad_report, _bad_verdict, _bad_live = _fixture(bad_parent)
    good_source, _good_voice, _good_report, _good_verdict, good_live = _fixture(good_parent)
    bad_report[field] = [1]
    (bad_source / "fit.json").write_text(json.dumps(bad_report))

    lib = tmp_path / "libsonare.dylib"
    lib.write_bytes(b"test library")
    monkeypatch.setattr(screen_fit.refit, "_tuning_lib", lambda _build: lib)
    monkeypatch.setattr(screen_fit, "objective_digest", lambda: "test-objective")
    monkeypatch.setattr(screen_fit.refit, "plan", lambda _banks: ([good_live], []))
    monkeypatch.setattr(
        screen_fit.refit,
        "_catalogue",
        lambda _voice, _lib: SimpleNamespace(defaults={"test_voice.attack": 1.0}),
    )

    def compare(_voice, output, _lib):
        output.write_text(
            json.dumps(
                {
                    "gate": {
                        "readings": [
                            {"key": "capture:attack", "stat": "median", "value": 1.0, "limit": 5.0}
                        ]
                    }
                }
            )
        )

    monkeypatch.setattr(screen_fit.gate_audit, "compare_voice", compare)
    monkeypatch.setattr(
        screen_fit.refit,
        "along_the_path",
        lambda *_args: {"accepted": None, "tried": [], "improves": False},
    )
    body = screen_fit.run([bad_source, good_source], tmp_path / "screen")

    assert [result["state"] for result in body["results"]] == ["rejected", "screened"]
    assert field in body["results"][0]["reason"]


def test_gate_identity_rejects_malformed_gate_entries():
    with pytest.raises(TypeError, match="gates must be a list of objects"):
        screen_fit._gate_identity({"slug": "p001-test-voice", "gates": [1]})
