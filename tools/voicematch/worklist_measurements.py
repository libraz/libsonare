"""Attach current distance measurements to the GM fit plan."""

from __future__ import annotations

from collections import Counter

import refit
from loss_weights import GATE_OWN_TERMS


def reading(voice: dict, index: dict[str, dict]) -> dict:
    """Use the same capture and timbre as the fit. Other gates constrain write-back."""
    target = (refit.fit_parts(voice) or [voice])[0]
    name = target["capture"]

    def matching(part):
        entry = index.get(part["capture"])
        if entry and entry["timbre"] == part["timbre"]:
            return entry
        return None

    primary = matching(target)
    other_over = {}
    missing = []
    for gate in voice["gates"]:
        entry = matching(gate)
        if not entry or not entry["gate"]:
            missing.append(gate["capture"])
        elif gate["capture"] != name and entry["gate_over"]:
            other_over[gate["capture"]] = entry["gate_over"]
    over = primary["gate_over"] if primary and primary["gate"] else None
    return {
        "target": name,
        "timbre": target["timbre"],
        "distance": primary["distance"] if primary else None,
        "over": over,
        "over_without_own_term": sorted(set(over or []) - GATE_OWN_TERMS.keys()),
        "other_over": other_over,
        "missing_gates": missing,
        "censored_rows": primary["censored_rows"] if primary else None,
        "top": [d for d in primary["dimensions"] if d["n"]][:3] if primary else [],
    }


def priority(row: dict) -> tuple:
    """Keep policy order outside eligible refits, and between tiers."""
    if row["action"] != "refit" or "measurement" not in row:
        return row["placement"]
    reading = row["measurement"]
    dist = reading["distance"]
    return (
        *row["placement"][:2],
        dist is None,
        not reading["over"],
        -(dist or 0),
        *row["placement"][2:],
    )


def describe(m: dict) -> str:
    dist = m["distance"]
    number = f"{dist:.2f} floors" if dist is not None else "unmeasured"
    over = "unknown" if m["over"] is None else ", ".join(m["over"]) or "none"
    parts = [f"{m['target']} {number}", f"over={over}"]
    if m["over_without_own_term"]:
        parts.append("no direct term=" + ", ".join(m["over_without_own_term"]))
    if m["other_over"]:
        parts.append("other gates over=" + ", ".join(m["other_over"]))
    if m["missing_gates"]:
        parts.append("missing gates=" + ", ".join(m["missing_gates"]))
    return " | ".join(parts)


def summary(rows: list[dict]) -> str:
    targets = [r["measurement"] for r in rows if "measurement" in r]
    measured = [m for m in targets if m["distance"] is not None]
    tested = [m for m in targets if m["over"] is not None]
    other_only = sum(bool(m["other_over"]) and not m["over"] for m in tested)
    gaps = Counter(d for m in tested for d in m["over_without_own_term"])
    return (
        f"Measured {len(measured)}/{len(targets)} fit targets. "
        f"Over a bound on {sum(bool(m['over']) for m in tested)}/{len(tested)} targets with gates. "
        f"{other_only} more over on other captures.\n"
        "Over a bound without a direct objective term (voices): "
        + (", ".join(f"{d} {n}" for d, n in gaps.most_common()) or "none observed")
    )
