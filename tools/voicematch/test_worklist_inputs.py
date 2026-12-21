"""Scope, freshness and batch completion for the GM worklist."""

import json

import pytest
import worklist_batch as batch
import worklist_feedback as feedback


def note(grade, tag, scope="product", kind="verdict", freshness="current"):
    return {"grade": grade, "tag": tag, "scope": scope, "kind": kind, "freshness": freshness}


def test_only_current_shipped_product_counts():
    notes = [
        note("broken", "old", freshness="stale"),
        note("broken", "unknown", freshness="unverified"),
        note("broken", "candidate", kind="exploratory"),
        note("broken", "DI", scope="instrument"),
        note("ok", ""),
        note("wrong-instrument", "tone/dark"),
        note("wrong-instrument", "tone/dark"),
    ]
    assert feedback.summary(notes) == {
        "grade": "wrong-instrument",
        "tags": ["tone/dark"],
        "relisten": False,
    }
    assert feedback.summary(notes[:4]) == {"grade": "", "tags": [], "relisten": True}
    assert not feedback.summary(notes[2:4])["relisten"]


def row(slug, action="refit"):
    return {"slug": slug, "action": action}


def test_batch_is_explicit_and_bounded():
    args = batch.command([row("p040-violin"), row("p041-viola")])
    assert args[-7:-5] == ["run", "--lib"]
    assert args[-4:] == ["--banks", "capitals", "--only", "p040-violin,p041-viola"]
    assert batch.run([]) == 0
    for bad in ([], [row("")], [row("a,b")], [row("p040-violin", "blocked")]):
        with pytest.raises(ValueError):
            batch.command(bad)


def test_incomplete_batch_is_reported_even_if_driver_exits_zero(tmp_path):
    rows = [row("p040-violin"), row("p041-viola")]
    for entry in rows:
        (tmp_path / entry["slug"]).mkdir()

    def write(slug, decision):
        (tmp_path / "p040-violin" / "verdict.json").write_text(
            json.dumps({"decision": decision, "slug": slug})
        )

    write("p040-violin", "trade")
    assert batch.unfinished(rows, tmp_path) == ["p041-viola"]
    write("p040-violin", "stopped")
    assert len(batch.unfinished(rows, tmp_path)) == 2
    write("p041-viola", "kept")
    assert len(batch.unfinished(rows, tmp_path)) == 2


def test_overlapping_batch_cannot_touch_a_running_fit(tmp_path):
    first, second = row("p040-violin"), row("p041-viola")
    with batch.reserve([second], tmp_path):
        with pytest.raises(FileExistsError), batch.reserve([first, second], tmp_path):
            pytest.fail("the whole batch must be reserved before the first fit")
        assert not (tmp_path / first["slug"]).exists()
        marker = tmp_path / second["slug"] / "voice.json"
        marker.write_text("{}")
    assert marker.read_text() == "{}"
