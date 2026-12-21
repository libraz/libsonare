"""Tests for the distance table — the common ruler, the censor count and the ranking.

Nothing here renders: a compare summary is written by hand, so each test knows
the residual it should read back.

    uv run --locked --project bindings/python \\
        python -m pytest tools/voicematch/test_distance.py -q
"""

from __future__ import annotations

import json
import math
import sys
from pathlib import Path
from types import SimpleNamespace

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))

import distance
from profile_gate import FLOOR_GUESSES, GENERIC_FLOOR


def _stat(abs_median: float, n: int, median: float | None = None) -> dict:
    return {
        "median": abs_median if median is None else median,
        "abs_median": abs_median,
        "p90": 2.0 * abs_median,
        "n": n,
    }


def test_units_come_from_the_labels():
    assert distance.unit_of("stretch") == "cents"
    assert distance.unit_of("decay") == "dB/s"
    assert distance.unit_of("attack") == "ms"
    # A sign convention in parentheses is not a unit.
    assert distance.unit_of("stereo") == "?"
    assert distance.unit_of("no-such-dimension") == "?"


def test_brightness_reads_in_octaves():
    assert distance.octaves_from_pct(100.0) == pytest.approx(1.0)
    assert distance.octaves_from_pct(-50.0) == pytest.approx(-1.0)
    assert distance.octaves_from_pct(0.0) == 0.0
    assert distance.octaves_from_pct(-100.0) is None
    assert distance.octaves_from_pct(None) is None


def test_a_measured_spread_outranks_the_fallback_floor():
    dims = distance.dimension_rows({"decay": _stat(2.0, 10)}, {"decay": 4.0}, 10, 5)
    assert dims[0]["floors"] == pytest.approx(0.5)
    assert dims[0]["floor_source"] == "measured spread"
    dims = distance.dimension_rows({"decay": _stat(2.0, 10)}, {}, 10, 5)
    assert dims[0]["floors"] == pytest.approx(2.0 / FLOOR_GUESSES["decay"])
    assert dims[0]["floor_source"] == "guess"
    dims = distance.dimension_rows({"made_up": _stat(3.0, 10)}, {}, 10, 5)
    assert dims[0]["floors"] == pytest.approx(3.0 / GENERIC_FLOOR)
    assert dims[0]["floor_source"] == "default"


def test_censored_rows_are_counted_against_the_right_population():
    summary = {"decay": _stat(1.0, 7), "vel_range": _stat(1.0, 4)}
    dims = {d["dimension"]: d for d in distance.dimension_rows(summary, {}, 12, 4)}
    # A grid dimension is held to every cell, a per-note one to every note.
    assert (dims["decay"]["expected"], dims["decay"]["censored"]) == (12, 5)
    assert (dims["vel_range"]["expected"], dims["vel_range"]["censored"]) == (4, 0)


def test_an_empty_dimension_scores_nothing_rather_than_zero():
    dims = distance.dimension_rows({"decay": _stat(0.0, 0)}, {}, 12, 4)
    assert dims[0]["floors"] is None
    assert dims[0]["censored"] == 12
    assert distance.voice_distance(dims) is None


def test_ranking_separates_a_match_from_a_miss():
    """The control: a model at the reference reads 0, one off by k floors reads k."""
    spread = {"decay": 1.0, "stretch": 1.0}
    match = distance.dimension_rows(
        {"decay": _stat(0.0, 9), "stretch": _stat(0.0, 9)}, spread, 9, 3
    )
    miss = distance.dimension_rows({"decay": _stat(3.0, 9), "stretch": _stat(4.0, 9)}, spread, 9, 3)
    assert distance.voice_distance(match) == 0.0
    assert distance.voice_distance(miss) == pytest.approx(3.5)
    assert distance.voice_rms(miss) == pytest.approx(math.sqrt((9 + 16) / 2))
    assert [d["dimension"] for d in miss] == ["stretch", "decay"]


def test_every_capture_reaches_a_voice():
    rows = json.loads(distance.STATUS_JSON.read_text())["voices"]
    served = distance.serving(rows)
    assert set(served) == set(distance.capture_ids())
    assert all(voices for voices, _ in served.values())


def test_table_reads_a_result_back(tmp_path: Path):
    cap = "piano"
    timbre = distance.timbre_for(cap)
    (tmp_path / f"{cap}.json").write_text(
        json.dumps(
            {"timbre": timbre, "summary": {"decay": _stat(1.0, 3)}, "gate": {"readings": []}}
        )
    )
    result = distance.table(tmp_path, {"piano": "keys"})
    (entry,) = result["captures"]
    assert entry["capture"] == cap
    assert entry["group"] == "keys"
    assert entry["censored_rows"] == entry["dimensions"][0]["expected"] - 3
    assert cap not in result["not_run"]
    assert "## keys" in distance.markdown(result)


def test_a_velocity_swing_row_carries_the_recordings_behind_it():
    layers = {"independent": 4, "velocities": 12, "notes": 4, "collapsed_notes": [60]}
    summary = {"vel_range": _stat(1.0, 4), "decay": _stat(1.0, 12)}
    dims = {d["dimension"]: d for d in distance.dimension_rows(summary, {}, 12, 4, layers)}
    assert dims["vel_range"]["layers"] == {"independent": 4, "velocities": 12}
    assert "layers" not in dims["decay"]


def _verified_fixture(monkeypatch, root: Path, captures: tuple[str, ...] = ("piano",)):
    capture_dir = root / "captures"
    reference_dir = root / "reference"
    corpus_root = root / "scratch"
    out_dir = root / "distance"
    out_dir.mkdir(parents=True)
    capture_dir.mkdir()
    reference_dir.mkdir()
    library = root / "libsonare.dylib"
    library.write_bytes(b"known library image")
    monkeypatch.setattr(distance, "CAPTURE_DIR", capture_dir)
    monkeypatch.setattr(distance, "REFERENCE_DIR", reference_dir)
    monkeypatch.setattr(distance, "CORPUS_ROOT", corpus_root)
    monkeypatch.setattr(distance, "capture_ids", lambda: list(captures))
    monkeypatch.setattr(distance, "timbre_for", lambda _cap: "gm0")
    for cap in captures:
        (capture_dir / f"{cap}.json").write_text('{"program": 0, "timbres": [{"id": "gm0"}]}')
        (capture_dir / f"{cap}.local.json").write_text('{"plugin": "local"}')
        (reference_dir / f"{cap}.json").write_text('{"rows": [{"note": 60, "timbre": "gm0"}]}')
        (reference_dir / f"{cap}_gate.json").write_text('{"timbre": "gm0", "bounds": {}}')
        live = corpus_root / "capture" / cap
        live.mkdir(parents=True)
        (live / "manifest.json").write_text('{"schema_version": 1, "rows": 1}')
    return out_dir, library


def _write_cached_result(out_dir: Path, cap: str, inputs: dict) -> dict:
    result = out_dir / f"{cap}.json"
    rows = out_dir / f"{cap}.rows.json"
    result.write_text(
        json.dumps({"timbre": "gm0", "summary": {"decay": _stat(1.0, 3)}, "gate": {"readings": []}})
    )
    rows.write_text("[]")
    return distance._result_record(cap, inputs, result, rows, 0)


def test_verified_table_accepts_intact_current_provenance(monkeypatch, tmp_path):
    out_dir, library = _verified_fixture(monkeypatch, tmp_path)
    inputs = distance.input_fingerprint("piano")
    identity = distance.run_identity(library)
    manifest = {
        "schema_version": 1,
        **identity,
        "captures": {"piano": _write_cached_result(out_dir, "piano", inputs)},
    }
    distance._atomic_json(out_dir / "manifest.json", manifest)
    expected = {"captures": [{"capture": "piano"}], "not_run": []}
    monkeypatch.setattr(distance, "table", lambda *_args, **_kwargs: expected)

    assert distance.verified_table(out_dir, library) is expected


@pytest.mark.parametrize(
    "changed", ["config", "local_config", "reference", "gate", "corpus_manifest"]
)
def test_verified_table_rejects_changed_measurement_input(monkeypatch, tmp_path, changed):
    out_dir, library = _verified_fixture(monkeypatch, tmp_path)
    identity = distance.run_identity(library)
    inputs = distance.input_fingerprint("piano")
    manifest = {
        "schema_version": 1,
        **identity,
        "captures": {"piano": _write_cached_result(out_dir, "piano", inputs)},
    }
    distance._atomic_json(out_dir / "manifest.json", manifest)
    path = {
        "config": distance.CAPTURE_DIR / "piano.json",
        "local_config": distance.CAPTURE_DIR / "piano.local.json",
        "reference": distance.REFERENCE_DIR / "piano.json",
        "gate": distance.REFERENCE_DIR / "piano_gate.json",
        "corpus_manifest": distance.CORPUS_ROOT / "capture" / "piano" / "manifest.json",
    }[changed]
    path.write_text(path.read_text() + " ")

    with pytest.raises(ValueError, match="not verified"):
        distance.verified_table(out_dir, library)


def test_verified_table_rejects_library_or_result_changes(monkeypatch, tmp_path):
    out_dir, library = _verified_fixture(monkeypatch, tmp_path)
    identity = distance.run_identity(library)
    inputs = distance.input_fingerprint("piano")
    manifest = {
        "schema_version": 1,
        **identity,
        "captures": {"piano": _write_cached_result(out_dir, "piano", inputs)},
    }
    distance._atomic_json(out_dir / "manifest.json", manifest)
    other_library = tmp_path / "other.dylib"
    other_library.write_bytes(b"different image")
    with pytest.raises(ValueError, match="lib_sha256"):
        distance.verified_table(out_dir, other_library)

    (out_dir / "piano.json").write_text("tampered")
    with pytest.raises(ValueError, match="piano.json changed"):
        distance.verified_table(out_dir, library)


def test_verified_table_rejects_legacy_and_unmanifested_results(monkeypatch, tmp_path):
    out_dir, library = _verified_fixture(monkeypatch, tmp_path)
    (out_dir / "piano.json").write_text('{"timbre": "gm0", "summary": {}}')
    with pytest.raises(ValueError, match="missing; this directory has no verified provenance"):
        distance.verified_table(out_dir, library)


def test_only_run_refuses_unselected_stale_results_before_render(monkeypatch, tmp_path, capsys):
    out_dir, library = _verified_fixture(monkeypatch, tmp_path, ("piano", "violin"))
    identity = distance.run_identity(library)
    inputs = {cap: distance.input_fingerprint(cap) for cap in ("piano", "violin")}
    record = _write_cached_result(out_dir, "piano", inputs["piano"])
    manifest = {"schema_version": 1, **identity, "captures": {"piano": record}}
    distance._atomic_json(out_dir / "manifest.json", manifest)
    (distance.REFERENCE_DIR / "piano.json").write_text("changed reference")
    monkeypatch.setattr(distance, "compare_one", lambda *_a, **_k: pytest.fail("must not render"))

    assert distance.run(out_dir, str(library), 1, {"violin"}) == 2
    assert "cached piano is stale" in capsys.readouterr().err


def test_only_run_reuses_verified_cache_without_render(monkeypatch, tmp_path, capsys):
    out_dir, library = _verified_fixture(monkeypatch, tmp_path)
    identity = distance.run_identity(library)
    inputs = distance.input_fingerprint("piano")
    record = _write_cached_result(out_dir, "piano", inputs)
    distance._atomic_json(
        out_dir / "manifest.json", {"schema_version": 1, **identity, "captures": {"piano": record}}
    )
    monkeypatch.setattr(
        distance, "compare_one", lambda *_a, **_k: pytest.fail("cache should be reused")
    )

    assert distance.run(out_dir, str(library), 1, {"piano"}) == 0
    assert "piano: cached" in capsys.readouterr().out


def test_only_explicit_gate_over_can_explain_nonzero_compare_exit(monkeypatch, tmp_path):
    out_dir, _library = _verified_fixture(monkeypatch, tmp_path)
    inputs = distance.input_fingerprint("piano")
    result = out_dir / "piano.json"
    rows = out_dir / "piano.rows.json"
    result.write_text(
        json.dumps(
            {
                "timbre": "gm0",
                "summary": {"decay": _stat(1.0, 3)},
                "gate": {"readings": [{"key": "decay", "over": True, "value": 3.0}]},
            }
        )
    )
    rows.write_text("[]")

    record = distance._result_record("piano", inputs, result, rows, 1)
    assert record["compare_exit_code"] == 1
    for exit_code in (-11, 2):
        with pytest.raises(ValueError, match=f"exited {exit_code}"):
            distance._result_record("piano", inputs, result, rows, exit_code)

    invalid_readings = (
        [{"key": "decay", "over": True, "value": None}],
        [{"key": "decay", "refused": "unmeasured"}],
        [
            {"key": "attack", "over": False, "value": 0.1},
            {"key": "decay", "over": True, "value": None},
        ],
    )
    for readings in invalid_readings:
        result.write_text(
            json.dumps(
                {
                    "timbre": "gm0",
                    "summary": {"decay": _stat(1.0, 3)},
                    "gate": {"readings": readings},
                }
            )
        )
        for exit_code in (0, 1, 2, -11):
            with pytest.raises(ValueError, match=f"exited {exit_code}"):
                distance._result_record("piano", inputs, result, rows, exit_code)


def test_run_checkpoints_completed_results_for_a_later_resume(monkeypatch, tmp_path, capsys):
    out_dir, library = _verified_fixture(monkeypatch, tmp_path, ("piano", "violin"))
    rendered = []

    def first_pass(cap, target, _lib, *, inputs):
        rendered.append(cap)
        if cap == "violin":
            return {"capture": cap, "state": "failed", "error": "fixture failure"}
        return {
            "capture": cap,
            "state": "measured",
            "record": _write_cached_result(target, cap, inputs),
        }

    monkeypatch.setattr(distance, "compare_one", first_pass)
    assert distance.run(out_dir, str(library), 1, None) == 1
    manifest = json.loads((out_dir / "manifest.json").read_text())
    assert set(manifest["captures"]) == {"piano"}

    rendered.clear()

    def resumed_pass(cap, target, _lib, *, inputs):
        rendered.append(cap)
        return {
            "capture": cap,
            "state": "measured",
            "record": _write_cached_result(target, cap, inputs),
        }

    monkeypatch.setattr(distance, "compare_one", resumed_pass)
    assert distance.run(out_dir, str(library), 1, None) == 0
    assert rendered == ["violin"]
    manifest = json.loads((out_dir / "manifest.json").read_text())
    assert set(manifest["captures"]) == {"piano", "violin"}


def test_crashed_temp_files_do_not_block_cache_resume(monkeypatch, tmp_path, capsys):
    out_dir, library = _verified_fixture(monkeypatch, tmp_path)
    inputs = distance.input_fingerprint("piano")

    def fake_compare_process(command, **_kwargs):
        result = Path(command[command.index("--json") + 1])
        rows = Path(command[command.index("--rows") + 1])
        assert result.suffix == rows.suffix == ".tmp"
        result.write_text(
            json.dumps(
                {"timbre": "gm0", "summary": {"decay": _stat(1.0, 3)}, "gate": {"readings": []}}
            )
        )
        rows.write_text("[]")
        return SimpleNamespace(returncode=0)

    monkeypatch.setattr(distance.subprocess, "run", fake_compare_process)
    rendered = distance.compare_one("piano", out_dir, str(library), inputs=inputs)
    assert rendered["state"] == "measured"
    identity = distance.run_identity(library)
    distance._atomic_json(
        out_dir / "manifest.json",
        {"schema_version": 1, **identity, "captures": {"piano": rendered["record"]}},
    )

    # A hard stop could leave the former JSON-suffixed temporary names behind.
    (out_dir / ".piano.abandoned.json").write_text("partial")
    (out_dir / ".piano.rows.abandoned.json").write_text("partial")
    monkeypatch.setattr(
        distance, "compare_one", lambda *_a, **_k: pytest.fail("cache should resume")
    )

    assert distance.run(out_dir, str(library), 1, {"piano"}) == 0
    assert "piano: cached" in capsys.readouterr().out
