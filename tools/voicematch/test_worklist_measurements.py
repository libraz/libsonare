"""Rank the actual fit reference, keeping other comparisons visible."""

import worklist
import worklist_measurements as measurements


def capture(name, dist, over=()):
    return {
        "capture": name,
        "timbre": "dry",
        "distance": dist,
        "gate": True,
        "gate_over": list(over),
        "censored_rows": 3,
        "dimensions": [{"dimension": "attack", "n": 1, "floor_source": "guess"}],
    }


def test_off_layer_address_does_not_choose_the_fit_priority():
    voice = {
        "capture": "comparison",
        "timbre": "dry",
        "fit_on": [{"capture": "target", "timbre": "dry"}],
        "gates": [
            {"capture": "comparison", "timbre": "dry"},
            {"capture": "target", "timbre": "dry"},
        ],
    }
    index = {"comparison": capture("comparison", 50, ["attack"]), "target": capture("target", 0)}
    result = measurements.reading(voice, index)
    assert result["target"] == "target"
    assert result["distance"] == 0
    assert result["over"] == []
    assert result["other_over"] == {"comparison": ["attack"]}
    assert result["top"][0]["floor_source"] == "guess"
    assert result["censored_rows"] == 3
    assert measurements.reading(voice, {})["distance"] is None
    voice["fit_on"][0]["timbre"] = "different"
    assert measurements.reading(voice, index)["distance"] is None


def test_measured_order_preserves_tier_and_keeps_unknowns_last(tmp_path):
    rows = [
        {"program": i, "bank": 0, "slug": str(i), "capture": str(i), "patch": str(i)}
        for i in range(5)
    ]
    targets = [{**row, "timbre": "dry", "gates": []} for row in rows]
    policy = {
        "tiers": [
            {"rank": 1, "name": "first", "programs": [0, 1, 2, 3]},
            {"rank": 2, "name": "last", "default": True},
        ]
    }
    result = worklist.build(
        rows,
        planned=(targets, []),
        feedback={},
        fit_axes={str(i): "stale" for i in range(5)},
        policy_data=policy,
        digest="test",
        pending_root=tmp_path,
        measurements={
            "captures": [
                capture("1", 0),
                capture("2", 5),
                capture("3", 1, ["attack", "body"]),
                capture("4", 20, ["attack"]),
            ]
        },
    )
    assert [r["program"] for r in result] == [3, 2, 1, 0, 4]
    assert all(r["action"] == "refit" for r in result)
    assert result[0]["measurement"]["over_without_own_term"] == []


def test_positive_feedback_cannot_clear_a_live_violation_or_missing_gate(tmp_path):
    row = {"program": 0, "bank": 0, "slug": "a", "axes": {"gate_state": "current"}}
    target = {"capture": "a", "timbre": "dry"}
    other = {"capture": "b", "timbre": "dry"}

    def read(captures):
        return worklist.build(
            [row],
            planned=([{**row, **target, "gates": [target, other]}], []),
            feedback={"a": {"grade": "ok", "relisten": False}},
            fit_axes={"a": "current"},
            policy_data={"tiers": [{"rank": 1, "name": "all", "default": True}]},
            digest="test",
            pending_root=tmp_path,
            measurements={"captures": captures},
        )[0]

    assert read([capture("a", 1), capture("b", 1)])["action"] == "done"
    assert read([capture("a", 1)])["action"] == "inspect"
    result = read([capture("a", 1), capture("b", 1, ["attack"])])
    assert result["action"] == "inspect"
    assert "1 more over" in measurements.summary([result])
