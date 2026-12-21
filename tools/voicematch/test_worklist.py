from __future__ import annotations

import json
import shlex
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))

import worklist

POLICY = {
    "tiers": [
        {
            "name": "priority",
            "rank": 1,
            "groups": [{"name": "first", "programs": [0, 1], "kits": []}],
        },
        {"name": "general", "rank": 2, "default": True},
    ]
}


def voice(program: int, *, patch: str | None = None, gate: str = "current") -> dict:
    return {
        "slug": f"p{program:03d}-voice",
        "program": program,
        "bank": 0,
        "kit": False,
        "name": f"Voice {program}",
        "engine": "test-engine",
        "patch": patch or f"fam{program}",
        "capture": f"capture-{program}",
        "axes": {"gate_state": gate},
    }


def build_rows(tmp_path: Path) -> list[dict]:
    rows = [
        voice(0),
        voice(1),
        voice(2),
        voice(3),
        voice(4),
        voice(5),
        voice(6),
        voice(7, gate="exceeded"),
        voice(8),
    ]
    todo = [
        {"slug": rows[1]["slug"], "patch": rows[1]["patch"]},
        {"slug": rows[2]["slug"], "patch": rows[2]["patch"]},
        {"slug": rows[6]["slug"], "patch": rows[6]["patch"]},
        {"slug": rows[7]["slug"], "patch": rows[7]["patch"]},
        {"slug": rows[8]["slug"], "patch": rows[8]["patch"]},
    ]
    skipped = [{"slug": rows[4]["slug"], "reason": "no corpus on this machine"}]
    axes = {
        rows[0]["slug"]: "current",
        rows[1]["slug"]: "stale",
        rows[2]["slug"]: "none",
        rows[3]["slug"]: {"state": "blocked", "blocking": [{"dimension": "decay"}]},
        rows[4]["slug"]: "none",
        rows[5]["slug"]: "current",
        rows[6]["slug"]: "current",
        rows[7]["slug"]: "current",
        rows[8]["slug"]: "in_sample",
    }
    feedback = {
        rows[0]["slug"]: {"grade": "broken", "tags": ["tone/dark"], "relisten": False},
        rows[5]["slug"]: {"grade": "ok", "tags": [], "relisten": False},
        rows[7]["slug"]: {"grade": "acceptable", "tags": [], "relisten": False},
        rows[8]["slug"]: {"grade": "ok", "tags": [], "relisten": False},
    }
    (tmp_path / rows[2]["slug"]).mkdir()
    (tmp_path / rows[2]["slug"] / "verdict.json").write_text("{}\n")
    return worklist.build(
        rows,
        planned=(todo, skipped),
        feedback=feedback,
        fit_axes=axes,
        policy_data=POLICY,
        digest="test-objective",
        pending_root=tmp_path,
    )


def test_worklist_prioritizes_review_and_classifies_all_gm_tasks(tmp_path):
    rows = build_rows(tmp_path)

    assert [row["action"] for row in rows] == [
        "review",
        "refit",
        "pending",
        "blocked",
        "prepare",
        "inspect",
        "inspect",
        "listen",
        "done",
    ]
    assert rows[0]["feedback"] == {
        "grade": "broken",
        "tags": ["tone/dark"],
        "relisten": False,
    }
    by_program = {row["program"]: row for row in rows}
    assert "incomplete" in by_program[2]["reason"]
    assert "decay" in by_program[3]["reason"]
    assert by_program[4]["reason"] == "no corpus on this machine"
    assert "positive while the gate is exceeded" in by_program[7]["reason"]
    assert by_program[8]["fit"] == "in_sample"
    assert by_program[8]["action"] == "inspect"


def test_relisten_does_not_hide_refit_or_blocked_work(tmp_path):
    base = voice(0)
    blocked = voice(1)
    rows = worklist.build(
        [base, blocked],
        planned=([{"slug": base["slug"], "patch": base["patch"]}], []),
        feedback={
            base["slug"]: {"grade": "", "tags": [], "relisten": True},
            blocked["slug"]: {"grade": "", "tags": [], "relisten": True},
        },
        fit_axes={base["slug"]: "stale", blocked["slug"]: {"state": "blocked", "blocking": []}},
        policy_data=POLICY,
        digest="test-objective",
        pending_root=tmp_path,
    )

    assert {row["slug"]: row["action"] for row in rows} == {
        base["slug"]: "refit",
        blocked["slug"]: "blocked",
    }


def test_off_is_negative_and_a_fresh_positive_voice_can_be_done_despite_skip():
    common = {
        "fit_axis": {"state": "current"},
        "planned": None,
        "skipped": {"reason": "no corpus on this machine"},
        "pending": False,
        "gate": "current",
    }
    assert (
        worklist._classify(
            fit="current",
            feedback={"grade": "off", "tags": [], "relisten": False},
            **common,
        )[0]
        == "review"
    )
    assert (
        worklist._classify(
            fit="current",
            feedback={"grade": "ok", "tags": [], "relisten": False},
            **common,
        )[0]
        == "done"
    )


def test_plan_owner_wins_over_earlier_shared_patch_row(tmp_path):
    earlier = voice(0, patch="shared")
    owner = voice(1, patch="shared")
    rows = worklist.build(
        [earlier, owner],
        planned=([{"slug": owner["slug"], "patch": "shared"}], []),
        feedback={},
        fit_axes={earlier["slug"]: "current", owner["slug"]: "stale"},
        policy_data=POLICY,
        digest="test-objective",
        pending_root=tmp_path,
    )

    assert {row["slug"]: row["owner"] for row in rows} == {
        earlier["slug"]: owner["slug"],
        owner["slug"]: owner["slug"],
    }


def test_refit_preview_uses_exact_selected_rows(monkeypatch, capsys):
    rows = [{**voice(i), "action": "refit"} for i in (1, 2)]
    monkeypatch.setattr(worklist, "build", lambda: rows)
    assert worklist.main(["--action", "refit", "--limit", "1", "--json"]) == 0
    preview = json.loads(capsys.readouterr().out)
    assert preview["voices"] == rows[:1]
    command = shlex.split(preview["command"])
    assert command[-3:] == ["--run", "--expect", rows[0]["slug"]]
    rows.reverse()
    with pytest.raises(SystemExit) as error:
        worklist.main(command[command.index("tools/voicematch/worklist.py") + 1 :])
    assert error.value.code == 2
    assert "selection changed" in capsys.readouterr().err
    assert worklist.main(["--action", "refit", "--engine", "absent", "--json"]) == 0
    assert json.loads(capsys.readouterr().out) == {"voices": []}


def test_run_requires_explicit_refit_and_limit(monkeypatch):
    monkeypatch.setattr(worklist, "build", list)
    with pytest.raises(SystemExit) as error:
        worklist.main(["--run"])
    assert error.value.code == 2


def test_active_fit_is_not_offered_again(tmp_path):
    target = voice(119)
    folder = tmp_path / target["slug"]
    folder.mkdir()
    (folder / "voice.json").write_text("{}")
    [row] = worklist.build(
        [target],
        planned=([target], []),
        feedback={},
        fit_axes={target["slug"]: "stale"},
        policy_data=POLICY,
        digest="test",
        pending_root=tmp_path,
    )
    assert row["action"] == "pending"
    assert "in progress" in row["reason"]


def test_summary_counts_each_voice_in_one_engine_and_action(tmp_path):
    rows = build_rows(tmp_path)
    rows[0]["engine"] = "reed"
    table = [line.split() for line in worklist.engine_summary(rows).splitlines()]
    assert table[0][1] == "review"
    assert table[1][0:2] == ["reed", "1"]
    assert table[2][-1] == "8"
    assert table[-1][-1] == "9"
