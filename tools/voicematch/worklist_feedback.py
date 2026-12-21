"""Read the audition log without promoting listening notes to sign-offs."""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.append(str(Path(__file__).resolve().parents[1] / "audition"))

import heard
import signoff


def summary(notes: list[dict]) -> dict:
    product = [
        n
        for n in notes
        if n["kind"] == "verdict"
        and n["scope"] == signoff.SCOPE_PRODUCT
        and n["grade"] in heard.GRADES
    ]
    current = [n for n in product if n["freshness"] == signoff.CURRENT]
    grade = next((g for g in heard.GRADES if any(n["grade"] == g for n in current)), "")
    return {
        "grade": grade,
        "tags": sorted({n["tag"] for n in current if n["grade"] == grade and n["tag"]}),
        "relisten": bool(product and not current),
    }


def collect() -> dict[str, dict]:
    return {v["set"]: summary(v["notes"]) for v in heard.collect([], "")}
