"""Show the next useful calibration or listening task for each GM program.

Preview GM tasks by default. Explicit --run batches write scratch results only.
"""

from __future__ import annotations

import argparse
import json
import shlex
import sys
from collections import Counter, defaultdict
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

import equivalence
import fits as fits_mod
import refit
import status
import worklist_batch
import worklist_feedback
import worklist_measurements
from _repo import REPO_ROOT, shared_library_file
from objective import objective_digest

ACTION_ORDER = (
    "review",
    "refit",
    "pending",
    "blocked",
    "prepare",
    "inspect",
    "listen",
    "done",
)
NEGATIVE_GRADES = {"wrong-instrument", "broken", "off"}
POSITIVE_GRADES = {"ok", "acceptable"}


def _load_status_rows() -> list[dict]:
    path = status.OUT_PATH
    if not path.is_file():
        raise FileNotFoundError(f"{path} is missing; run `make voice-status-refresh` first")
    return json.loads(path.read_text())["voices"]


def _load_policy() -> dict:
    return json.loads(status.POLICY.read_text())


def _fit_axes(rows: list[dict], digest: str) -> dict[str, dict]:
    """Recompute fit freshness against the current objective and bank values."""
    records = fits_mod.load()
    shipped = fits_mod.shipped_values(status.BANK_VERSIONS)
    equivalents = equivalence.equivalent_digests(digest)
    result = {}
    for row in rows:
        patch = row.get("patch")
        units = [patch] if patch else []
        result[row["slug"]] = fits_mod.axis(units, records, digest, equivalents, shipped)
    return result


def _blocked_reason(axis: dict) -> str:
    rows = axis.get("blocking") or []
    dimensions = sorted({str(item.get("dimension")) for item in rows if item.get("dimension")})
    if dimensions:
        return "fit is blocked by gated dimensions: " + ", ".join(dimensions)
    return "fit is blocked; inspect its recorded gate rows"


def _classify(
    *,
    fit: str,
    fit_axis: dict,
    feedback: dict,
    gate: str | None,
    planned: dict | None,
    skipped: dict | None,
    pending: bool,
) -> tuple[str, str]:
    grade = feedback["grade"]
    if grade in NEGATIVE_GRADES:
        return "review", f"current listening verdict is {grade}"
    if fit == "blocked":
        return "blocked", _blocked_reason(fit_axis)
    if fit in {"stale", "none"}:
        if skipped is not None:
            return "prepare", skipped.get("reason", "refit prerequisites are missing")
        if planned is not None:
            if pending:
                return "pending", "a saved refit verdict needs review before another run"
            reason = "no fit is recorded for this patch" if fit == "none" else "fit is stale"
            return "refit", reason
        return "prepare", "voice is not eligible in the live capital refit plan"
    if fit not in {"current", "equivalent"}:
        note = fit_axis.get("note")
        return "inspect", note or f"fit state {fit!r} needs inspection"
    if gate != "current" and grade in POSITIVE_GRADES:
        return (
            "inspect",
            f"listening is positive while the gate is {gate or 'missing'}. Inspect the measured rows",
        )
    if feedback["relisten"]:
        return "listen", "previous product feedback needs a current listen"
    if grade in POSITIVE_GRADES:
        return "done", f"current listening verdict is {grade}"
    return "listen", "no current product listening verdict"


def build(
    status_rows: list[dict] | None = None,
    *,
    planned: tuple[list[dict], list[dict]] | None = None,
    feedback: dict[str, dict] | None = None,
    fit_axes: dict[str, dict | str] | None = None,
    policy_data: dict | None = None,
    digest: str | None = None,
    pending_root: Path | None = None,
    measurements: dict | None = None,
) -> list[dict]:
    """Build the complete GM capital worklist in policy priority order.

    Optional keyword inputs provide deterministic test seams. With no inputs,
    bank rows and policy come from the generated status data, fit freshness is
    calculated now, and the refit plan and listening feedback are read live.
    """
    rows = status_rows if status_rows is not None else _load_status_rows()
    rows = [r for r in rows if not r.get("kit") and int(r.get("bank", 0)) == 0]
    policy_data = policy_data if policy_data is not None else _load_policy()
    digest = digest if digest is not None else objective_digest()
    if planned is None:
        planned = refit.plan("capitals")
    todo, skipped_rows = planned
    planned_by_slug = {row["slug"]: row for row in todo}
    measured = {c["capture"]: c for c in measurements["captures"]} if measurements else {}
    skipped_by_slug = {row["slug"]: row for row in skipped_rows}

    if fit_axes is None:
        axes_by_slug = _fit_axes(rows, digest)
    else:
        axes_by_slug = {
            slug: (value if isinstance(value, dict) else {"state": value})
            for slug, value in fit_axes.items()
        }

    if feedback is None:
        feedback = worklist_feedback.collect()

    pending_root = pending_root if pending_root is not None else refit.run_root(digest)
    pending_root = Path(pending_root)
    patch_owners: dict[str, str] = {}
    for item in todo:
        patch = item.get("patch")
        if patch:
            patch_owners.setdefault(patch, item["slug"])
    for row in sorted(rows, key=lambda item: int(item["program"])):
        patch = row.get("patch")
        if patch:
            patch_owners.setdefault(patch, row["slug"])

    output = []
    for row in rows:
        slug = row["slug"]
        program = int(row["program"])
        placement = status.placement(policy_data, program, 0, kit=False)
        axis = axes_by_slug.get(slug, {"state": "none"})
        fit_state = axis.get("state", "none")
        listening = feedback.get(slug, worklist_feedback.summary([]))
        item_plan = planned_by_slug.get(slug)
        item_skip = skipped_by_slug.get(slug)
        has_pending = (pending_root / slug).exists()
        action, reason = _classify(
            fit=fit_state,
            fit_axis=axis,
            feedback=listening,
            gate=row.get("axes", {}).get("gate_state"),
            planned=item_plan,
            skipped=item_skip,
            pending=has_pending,
        )
        if action == "pending":
            reason = worklist_batch.pending_reason(pending_root / slug / "verdict.json", slug)
        patch = row.get("patch")
        owner = patch_owners.get(patch) if patch else None
        output.append(
            {
                "slug": slug,
                "program": program,
                "name": row.get("name", ""),
                "engine": row.get("engine"),
                "patch": patch,
                "owner": owner,
                "tier": placement["tier"],
                "tier_rank": placement["rank"],
                "group": placement["group"],
                "capture": row.get("capture"),
                "gate": row.get("axes", {}).get("gate_state"),
                "action": action,
                "reason": reason,
                "fit": fit_state,
                "fit_details": axis,
                "feedback": listening,
                "placement": placement["key"],
            }
        )

        if measurements is not None and item_plan:
            reading = worklist_measurements.reading(item_plan, measured)
            output[-1]["measurement"] = reading
            if action in {"done", "listen"} and (reading["over"] or reading["other_over"]):
                output[-1].update(action="inspect", reason="current measurements exceed a bound")
            elif action == "done" and (reading["over"] is None or reading["missing_gates"]):
                output[-1].update(action="inspect", reason="current gate coverage is incomplete")

    action_rank = {name: index for index, name in enumerate(ACTION_ORDER)}
    output.sort(
        key=lambda item: (action_rank[item["action"]], worklist_measurements.priority(item))
    )
    for item in output:
        item.pop("placement", None)
    return output


def _positive_int(text: str) -> int:
    try:
        value = int(text)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("must be a positive integer") from exc
    if value < 1:
        raise argparse.ArgumentTypeError("must be a positive integer")
    return value


def engine_summary(rows: list[dict]) -> str:
    """Show the workload per physical model, counting each selected slot once."""
    groups = defaultdict(Counter)
    for row in rows:
        groups[row["engine"] or "?"][row["action"]] += 1
    totals = Counter(row["action"] for row in rows)
    actions = [action for action in ACTION_ORDER if totals[action]]

    def line(name, counts):
        return (
            f"{name:<20}"
            + "".join(f"{counts[a]:>9}" for a in actions)
            + f"{sum(counts.values()):>8}"
        )

    return "\n".join(
        [
            f"{'engine':<20}" + "".join(f"{a:>9}" for a in actions) + f"{'total':>8}",
            *(line(name, counts) for name, counts in sorted(groups.items())),
            line("all", totals),
        ]
    )


def _parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--action", choices=ACTION_ORDER, help="show one work type")
    ap.add_argument("--limit", type=_positive_int, help="show at most this many rows")
    ap.add_argument("--engine", help="show only this synth engine")
    ap.add_argument(
        "--measurements",
        type=Path,
        help="verified distance.py run directory for refit priority within each tier",
    )
    ap.add_argument("--expect", help="refuse a run if the previewed comma-separated slugs changed")
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--json", action="store_true", help="print the selected rows as JSON")
    mode.add_argument("--summary", action="store_true", help="count actions by synth engine")
    mode.add_argument(
        "--run",
        action="store_true",
        help="run the selected refits; requires --action refit and --limit",
    )
    return ap


def main(argv: list[str] | None = None) -> int:
    ap = _parser()
    args = ap.parse_args(argv)
    if args.run and (args.action != "refit" or args.limit is None):
        ap.error("--run requires --action refit and --limit N")
    if args.expect is not None and not args.run:
        ap.error("--expect requires --run")

    if args.measurements:
        import distance

        try:
            table = distance.verified_table(
                args.measurements, shared_library_file(REPO_ROOT / "build-autofit")
            )
        except (ValueError, OSError) as exc:
            ap.error(str(exc))
        rows = build(measurements=table)
    else:
        rows = build()
    if args.action:
        rows = [row for row in rows if row["action"] == args.action]
    if args.engine:
        rows = [row for row in rows if (row["engine"] or "").casefold() == args.engine.casefold()]
    if args.limit is not None:
        rows = rows[: args.limit]

    if args.summary:
        print(engine_summary(rows))
        if args.measurements:
            print(worklist_measurements.summary(rows))
        return 0
    if args.run:
        if args.expect is not None and args.expect.split(",") != [row["slug"] for row in rows]:
            ap.error("selection changed. Preview the batch again")
        if not rows:
            print("no eligible refits selected", file=sys.stderr)
            return 2
        return worklist_batch.run(rows)

    command = None
    if args.action == "refit" and rows:
        command = shlex.join(
            [
                "uv",
                "run",
                "--locked",
                "--project",
                "bindings/python",
                "python",
                "tools/voicematch/worklist.py",
                "--action",
                "refit",
                "--limit",
                str(len(rows)),
                *(["--engine", args.engine] if args.engine else []),
                *(
                    ["--measurements", str(args.measurements.resolve())]
                    if args.measurements
                    else []
                ),
                "--run",
                "--expect",
                ",".join(row["slug"] for row in rows),
            ]
        )
    if args.json:
        payload: dict[str, Any] = {"voices": rows}
        if command is not None:
            payload["command"] = command
        print(json.dumps(payload, indent=2))
        return 0

    if not rows:
        print("no voices match")
    counts: dict[str, int] = {}
    for row in rows:
        counts[row["action"]] = counts.get(row["action"], 0) + 1
        feedback = row["feedback"]
        heard = feedback["grade"] or ("relisten" if feedback["relisten"] else "unheard")
        tags = f" [{', '.join(feedback['tags'])}]" if feedback["tags"] else ""
        print(
            f"p{row['program']:03d} {row['action']:<8} {row['engine'] or '?':<15} "
            f"{row['name']}  fit={row['fit']} gate={row['gate'] or 'missing'} hear={heard}{tags}"
        )
        print(f"    {row['reason']}")
        if "measurement" in row:
            print("    " + worklist_measurements.describe(row["measurement"]))
    if rows:
        summary = ", ".join(
            f"{counts[action]} {action}" for action in ACTION_ORDER if counts.get(action)
        )
        print(f"\n{len(rows)} voices: {summary}")
    if command is not None:
        print("\nRun selected refits with:")
        print(f"  {command}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
