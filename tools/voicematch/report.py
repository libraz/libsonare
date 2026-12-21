"""The end-of-run report, and the write-back it applies.

Everything a fit has to say once the search is over: the loss trajectory grouped
by stage, the held-out verdict, which knobs moved, a paste-ready overrides
string, and a unified diff of the source the values are about to land in.
`--dry-run` prints the diff without writing; `--out` records the whole result as
JSON.
"""

from __future__ import annotations

import difflib
import json
import math
from dataclasses import replace
from pathlib import Path

from _repo import REPO_ROOT
from fit_quality import dropout_terms, quality_report, significant_term_regressions
from knobs import (
    at_bound,
    format_value,
    head_of,
    merge_overrides,
    stored_vs_effective,
    tunable_overrides,
)
from loss_aggregate import DEFAULT_TAIL_FRACTION
from toneclass import fit_profile
from writeback import (
    materialize,
    patch_field_assignments,
    write_drum_fields,
    write_family_fields,
    write_patch_fields,
)

#: How far a fit may move the voice's whole-grid level before the report says so
#: rather than leaving it to be noticed by ear. Generous, because a voicing
#: change legitimately moves the level a little; anything past this is the fit
#: having bought its shape with loudness.
LEVEL_DRIFT_WARN_DB = 4.0


def _finite(value):
    """Make numbers safe for strict JSON; an unscorable loss is null."""

    if value is None:
        return None
    try:
        value = float(value)
    except (TypeError, ValueError):
        return None
    return value if math.isfinite(value) else None


def _json_safe(value):
    """Recursively replace non-finite numeric values before writing --out."""

    if isinstance(value, float):
        return value if math.isfinite(value) else None
    if isinstance(value, dict):
        return {key: _json_safe(item) for key, item in value.items()}
    if isinstance(value, (list, tuple)):
        return [_json_safe(item) for item in value]
    return value


def _candidate_record(evaluator, values, fallback_loss=None, fallback_terms=None):
    """Return the exact cached terms/loss belonging to one value vector."""

    terms = None
    terms_for = getattr(evaluator, "terms_for", None)
    if callable(terms_for):
        terms = terms_for(values)
    if terms is None and fallback_terms is not None:
        terms = fallback_terms
    loss_for = getattr(evaluator, "loss_for", None)
    loss = loss_for(values) if callable(loss_for) else None
    if loss is None or loss == float("inf"):
        loss = fallback_loss
    return terms, _finite(loss)


def _quality_display(report: dict) -> None:
    """Print the absolute aggregate-term reading without calling it similarity."""

    print("\n== absolute quality (aggregate terms) ==")
    mean = report.get("absolute_weighted_mean_units")
    mean_text = "unknown" if mean is None else f"{mean:.3f} units"
    attainment = report.get("attainment_pct")
    attainment_text = "unknown" if attainment is None else f"{attainment:.1f}%"
    print(f"  basis: {report.get('basis')} / {report.get('metric')}")
    print(f"  weighted residual: {mean_text}; aggregate-term target attainment: {attainment_text}")
    unknown = report.get("unmeasured_terms") or []
    if unknown:
        print(f"  unmeasured terms: {', '.join(unknown)}")
    for name, row in report.get("terms", {}).items():
        residual = row.get("residual_units")
        text = "unknown" if residual is None else f"{residual:.3f} units"
        count = row.get("count")
        coverage = row.get("coverage")
        coverage_text = "unknown" if coverage is None else f"{coverage * 100.0:.1f}%"
        print(
            f"  {name}: raw={row.get('raw')!r} residual={text} "
            f"weight={row.get('weight', 0.0):g} count={count!r} coverage={coverage_text} "
            f"capped={row.get('capped')!r} absent={row.get('absent')!r}"
        )
        if row.get("worst_residual_units") is not None:
            condition = row["worst_condition"]
            print(
                f"    worst={row['worst_residual_units']:.3f} units "
                f"note={condition.get('note')!r} velocity={condition.get('velocity')!r} "
                f"target_met={row['target_met']}"
            )


NOT_A_SEARCH = "not a search"


def optimizer_minimum(optimizer: str | None, dimension: int, population: int = 0) -> int:
    """Fewest evaluations an optimizer needs over `dimension` knobs to move off the start point.

    - `coord`: 2n+1 — the start point plus a probe either side of it on every knob. The
      `--screen` pass costs 2n on its own and leaves the same floor.
    - `cmaes`: the start point plus two generations of its population (`--population`, else
      4 + floor(3 ln n), at least 4), so the distribution is updated at least once; never
      below the 2n+1 coverage floor.
    """
    if not dimension:
        return 0
    coverage = 2 * dimension + 1
    if optimizer == "cmaes":
        lam = max(population if population > 0 else 4 + int(3 * math.log(dimension)), 4)
        return max(coverage, 1 + 2 * lam)
    return coverage


def budget_line(max_evals: int, dimension: int, optimizer: str | None, minimum: int) -> str:
    """The start-up line stating the knobs against the budget and what the optimizer needs."""
    return (
        f"search budget: {dimension} knobs, max_evals={max_evals}, "
        f"{max_evals / dimension if dimension else 0:.1f} evals per knob; "
        f"{optimizer or 'coord'} needs at least {minimum}"
    )


def broad_budget_warning(max_evals: int | None, dimension: int) -> str | None:
    """Warn when a runtime fit's budget is below the 2*n+1 broad-coverage baseline."""

    minimum = 2 * dimension + 1
    if max_evals is None or not dimension or max_evals >= minimum:
        return None
    return (
        f"max_evals={max_evals} is below the 2*n+1 broad-coverage baseline "
        f"({minimum}) for {dimension} runtime dimensions; "
        "the search may leave dimensions unexplored"
    )


def search_effort(evaluator, args, dimension: int, spec_dimension: int | None = None) -> dict:
    """Describe the search budget and flag a runtime fit that cannot probe broadly."""

    evaluations = len(getattr(evaluator, "trajectory", ()) or ())
    max_evals = getattr(args, "max_evals", None)
    max_evals = int(max_evals) if max_evals is not None else None
    evals_per_knob = evaluations / dimension if dimension else None
    fixed = getattr(args, "compare_overrides", None) is not None
    minimum = getattr(args, "minimum_evals", None) or optimizer_minimum(
        getattr(args, "optimizer", None), dimension, getattr(args, "population", 0) or 0
    )
    warning = (
        None
        if fixed or getattr(evaluator, "needs_rebuild", False)
        else broad_budget_warning(max_evals, dimension)
    )
    return {
        "optimizer": None if fixed else getattr(args, "optimizer", None),
        "dimension": dimension,
        "spec_dimension": spec_dimension if spec_dimension is not None else dimension,
        "max_evals": max_evals,
        "evaluations": evaluations,
        "evals_per_knob": evals_per_knob,
        "minimum_broad_evals": 2 * dimension + 1 if dimension and not fixed else None,
        "minimum_evals": None if fixed else minimum or None,
        "search": NOT_A_SEARCH if fixed or (minimum and evaluations < minimum) else "search",
        "budget_warning": warning,
    }


def knob_records(knobs, best_values) -> list[dict]:
    """The `--out` record's per-knob entries: start, where it came from, head, best and range."""
    return [
        {
            "key": k.label,
            "start": _finite(k.start_value),
            "start_source": k.start_source,
            **({"head": _finite(head_of(k))} if head_of(k) != k.start_value else {}),
            "best": _finite(b),
            "min": _finite(k.lo),
            "max": _finite(k.hi),
            "scale": "log" if k.log else "linear",
        }
        for k, b in zip(knobs, best_values)
    ]


def _anchors(start_moved: str) -> dict:
    """What the report's start-relative numbers are relative to."""
    anchor = f"the start point moved from HEAD ({start_moved})" if start_moved else "HEAD's render"
    return {
        "start": f"{anchor}: loss.start, the loss calibration and --max-level-drift-db "
        f"are anchored on it",
        "gate_audit_pre": "HEAD (shipped values plus base overrides)",
    }


def print_level_drift(evaluator, label: str = "") -> None:
    """How far the winner moved the voice's overall level, which nothing charges for.

    Every loss term is either normalised by the note's own level or measured
    around the grid's median offset — deliberately, so that a fit does not spend
    its budget on an output gain. The cost is that the offset itself is free: a
    candidate that halves the voice and gets a slightly better spectrum wins,
    and the report otherwise reads as an unqualified improvement.

    Measured on a hi-hat fit that came back 31 dB down with its band profile
    bit-identical to the same values at the original gain. So this is printed
    always and not only past the threshold: a fit that held its level is worth
    saying so about, since that is the case the reader is entitled to assume and
    otherwise cannot check.
    """
    start = getattr(evaluator, "start_level_offset_db", None)
    best = getattr(evaluator, "best_level_offset_db", None)
    if start is None or best is None:
        return
    drift = best - start
    print(f"\n== level{f' ({label})' if label else ''} ==")
    print(
        f"  the winner's whole-grid level sits {drift:+.1f} dB against the start point "
        f"({start:+.1f} -> {best:+.1f} dB against the reference)"
    )
    if getattr(getattr(evaluator, "args", None), "start_moved", ""):
        head = getattr(evaluator, "head_level_offset_db", None)
        why = getattr(evaluator, "head_level_unavailable", None) or "not read"
        print(
            "  the start point is a --start-overrides point, not HEAD's render; "
            + (
                f"HEAD's own level is {head:+.1f} dB, the winner {best - head:+.1f} dB from it"
                if head is not None
                else f"HEAD's own level is unavailable ({why})"
            )
        )
    if abs(drift) >= LEVEL_DRIFT_WARN_DB:
        print(
            f"  that is past {LEVEL_DRIFT_WARN_DB:.0f} dB and no term charged for it: "
            f"check that the shape was not bought with loudness before keeping these "
            f"values, since every metric above is level-normalised"
        )


def _units(loss_object, terms) -> dict[str, float] | None:
    """Each active term's weighted residual in perceptual units, or None without terms."""

    if terms is None or loss_object is None:
        return None
    return loss_object.term_contributions(terms, fixed_units=True)


def per_capture_rows(evaluator, start_values, search_values, best_values, extra) -> list[dict]:
    """One record per capture of a joint fit: its loss, its term table and what got worse.

    The joint loss can fall while one capture's rises, so every capture is read
    on its own at the start, at the search winner and at the values kept. A term is
    `worse` when it regressed by `significant_term_regressions`' own test.
    """

    weights = evaluator.capture_weights()
    held = {p["capture"]: p for p in (extra.get("validation") or {}).get("per_capture", [])}
    info = {c["label"]: c for c in extra.get("captures") or []}
    rows = []
    for label, member, weight in zip(evaluator.labels, evaluator.members, weights):
        loss_object = member.loss
        base = member.baseline_terms
        search = member.terms_for(search_values)
        kept = member.terms_for(best_values)
        search_loss = _finite(member.loss_for(search_values))
        kept_loss = _finite(member.loss_for(best_values))
        start_u, search_u, kept_u = (_units(loss_object, t) for t in (base, search, kept))
        table = {
            name: {
                "start_units": start_u.get(name) if start_u else None,
                "search_units": search_u.get(name) if search_u else None,
                "selected_units": kept_u.get(name) if kept_u else None,
            }
            for name in (loss_object.active() if loss_object else ())
        }
        search_worse = (
            significant_term_regressions(base, search, loss_object)
            if base is not None and search is not None
            else []
        )
        kept_worse = (
            significant_term_regressions(base, kept, loss_object)
            if base is not None and kept is not None
            else []
        )
        start_loss = _finite(member.loss_for([k.start_value for k in evaluator.knobs]))
        rows.append(
            {
                **info.get(label, {"label": label}),
                "weight": weight,
                "worse_than_start": (
                    start_loss is not None and kept_loss is not None and kept_loss > start_loss
                ),
                "loss": {
                    "start": start_loss,
                    "search": search_loss,
                    "selected": kept_loss,
                },
                "terms": table,
                "search_winner": {
                    "worse_terms": [r["term"] for r in search_worse],
                    "regressions": search_worse,
                },
                "selected": {
                    "worse_terms": [r["term"] for r in kept_worse],
                    "regressions": kept_worse,
                    "dropout_terms": (
                        dropout_terms(base, kept, loss_object)
                        if base is not None and kept is not None
                        else []
                    ),
                    "write_back_refusal": getattr(member, "write_back_refusal", None),
                    "quality": quality_report(
                        kept,
                        loss_object,
                        loss=kept_loss,
                        baseline_terms=base,
                        validation=held.get(label),
                    ),
                },
                "validation": held.get(label),
                "renders": member.n_renders,
            }
        )
    return rows


def print_per_capture(rows: list[dict], refused_by: list[str] | None = None) -> None:
    """One line per capture: start to winner, the held-out reading, the terms that got worse."""

    print("\n== per capture (start -> search winner) ==")
    for row in rows:
        loss = row["loss"]
        winner = loss["search"]
        winner_text = "unscorable" if winner is None else f"{winner:.4f}"
        held = row.get("validation")
        held_text = (
            f"  held-out {held['start']:.4f} -> {held['best']:.4f}"
            + ("  WORSE" if held.get("worse") else "")
            if held and held.get("scored", True) and "start" in held
            else "  held-out n/a"
        )
        if row.get("worse_than_start"):
            held_text += "  KEPT ABOVE ITS START"
        worse = row["search_winner"]["regressions"]
        worse_text = (
            "  worse: "
            + ", ".join(
                f"{r['term']} {r['start_units']:.3f}->{r['selected_units']:.3f}" for r in worse
            )
            if worse
            else "  no term worse"
        )
        print(
            f"  {row['label']}  weight {row['weight']:.2f}  {loss['start']:.4f} -> "
            f"{winner_text}{held_text}{worse_text}"
        )
    if refused_by:
        print(f"  named by the refusal: {', '.join(refused_by)}")


def report_result(knobs, pristine, best_values, evaluator, args, extra=None) -> None:
    """Print the loss trajectory, per-knob deltas, and the source diff."""
    extra = extra or {}
    start_values = [k.start_value for k in knobs]
    search_values = list(getattr(evaluator, "best_values", None) or best_values)
    search_terms, search_loss = _candidate_record(
        evaluator,
        search_values,
        fallback_loss=getattr(evaluator, "best_loss", None),
        fallback_terms=getattr(evaluator, "best_terms", None),
    )
    selected_terms, selected_loss = _candidate_record(
        evaluator,
        best_values,
        fallback_terms=(
            getattr(evaluator, "best_terms", None) if best_values == search_values else None
        ),
    )
    if selected_loss is None and best_values == start_values and evaluator.trajectory:
        selected_loss = evaluator.trajectory[0][1]
    evaluator.selected_values = list(best_values)
    evaluator.selected_terms = selected_terms
    evaluator.selected_loss = selected_loss
    loss_object = getattr(evaluator, "loss", None)
    validation_record = extra.get("validation")
    selected_validation = validation_record
    if validation_record is not None:
        selected_validation = dict(validation_record)
        selected_validation["evaluated_values"] = list(best_values)
        if best_values == search_values:
            selected_validation["candidate"] = "selected_search_winner"
            if "best" in selected_validation:
                selected_validation["selected"] = selected_validation["best"]
        else:
            # A fallback selects the measured baseline, never the refused winner's score.
            selected_validation["candidate"] = "selected_defaults"
            selected_validation.pop("best", None)
            if best_values == start_values and "start" in selected_validation:
                selected_validation["selected"] = selected_validation["start"]
            else:
                selected_validation.update(
                    status="independent_unavailable", independent=False, selected=None
                )
    search_quality = quality_report(
        search_terms,
        loss_object,
        loss=search_loss,
        baseline_terms=getattr(evaluator, "baseline_terms", None),
        validation=validation_record,
    )
    selected_quality = quality_report(
        selected_terms,
        loss_object,
        loss=selected_loss,
        baseline_terms=getattr(evaluator, "baseline_terms", None),
        validation=selected_validation,
    )
    baseline_terms = getattr(evaluator, "baseline_terms", None)
    if baseline_terms is not None and selected_terms is not None:
        # Regressions of the values selected after every guard, not of the search candidate.
        regressions = significant_term_regressions(baseline_terms, selected_terms, loss_object)
    else:
        regressions = getattr(evaluator, "selected_regressions", None) or []
    if baseline_terms is not None and selected_terms is not None:
        selected_dropout = dropout_terms(baseline_terms, selected_terms, loss_object)
    else:
        selected_dropout = getattr(evaluator, "selected_dropout", None) or []
    search_regressions = getattr(evaluator, "search_regressions", None) or []
    if not search_regressions and baseline_terms is not None and search_terms is not None:
        search_regressions = significant_term_regressions(baseline_terms, search_terms, loss_object)
    search_dropout = getattr(evaluator, "search_dropout", None) or []

    members = getattr(evaluator, "members", None)
    capture_rows = (
        per_capture_rows(evaluator, start_values, search_values, best_values, extra)
        if members
        else None
    )

    print("\n== loss trajectory (improvements only) ==")
    if evaluator.trajectory:
        # Only the steps that moved it, grouped by stage: a four-hundred
        # evaluation run prints four hundred copies of the same number
        # otherwise, and losses from two stages are not comparable — each stage
        # scores under its own weights.
        stages: list[tuple[str, list[str]]] = []
        previous = None
        for i, (best, _, stage) in enumerate(evaluator.trajectory, start=1):
            if not stages or stages[-1][0] != stage:
                stages.append((stage, []))
                previous = None
            if previous is None or best < previous - 1e-9:
                stages[-1][1].append(f"#{i} {best:.4f}")
                previous = best
        for stage, steps in stages:
            print(f"  [{stage}] " + "  ->  ".join(steps))
        # What the run measured is worth saying when it is not what it looked
        # at: a fit resumed against a store did the same search as the one that
        # filled it, and a report that only counted evaluations would read as if
        # it had rendered them again.
        paid = (
            ""
            if evaluator.n_renders == len(evaluator.trajectory)
            else f", {evaluator.n_renders} rendered"
        )
        print(
            f"  initial {evaluator.trajectory[0][1]:.4f}  ->  best {evaluator.best_loss:.4f}"
            f"  over {len(evaluator.trajectory)} evaluations{paid}"
        )
        if evaluator.normalize:
            print("  (a ratio against the start point, which scores 1.0)")
    else:
        print("  (no evaluations)")

    if extra.get("validation"):
        v = extra["validation"]
        if "start" not in v or "best" not in v:
            print(
                f"\n== held-out {v.get('axis', 'axis')} ==\n"
                "  independent validation: missing — final quality is unvalidated"
            )
        else:
            margin = v["start"] - v["best"]
            if margin > 0.005:
                verdict = "improves the held-out objective"
            elif margin < -0.005:
                verdict = "does NOT generalise — worse than the defaults off the probe"
            else:
                verdict = (
                    NOT_A_SEARCH
                    if len(evaluator.trajectory) < (getattr(args, "minimum_evals", 0) or 0)
                    else "unchanged off the probe"
                )
            print(f"\n== held-out {v['axis']} {v['held_out']} ==")
            print(f"  start {v['start']:.4f}  ->  best {v['best']:.4f}   {verdict}")
            held_quality = v.get("best_quality")
            if held_quality is not None and not held_quality.get("full_known_coverage", False):
                print(
                    "  held-out coverage is incomplete; this does not validate all active metrics"
                )
            if margin < -0.005:
                print(
                    "  the fitted values are worse than the defaults on notes the fit never "
                    "saw; treat the result as overfitted to the probe"
                )
            for part in v.get("per_capture") or []:
                if part.get("scored"):
                    print(
                        f"    {part['capture']}: {part['axis']} {part['held_out']}  start "
                        f"{part['start']:.4f} -> best {part['best']:.4f}"
                        + ("  WORSE past the margin" if part["worse"] else "")
                    )
                else:
                    print(f"    {part['capture']}: no held-out result")

    if capture_rows is not None:
        print_per_capture(capture_rows, getattr(evaluator, "refused_by", None))
    _quality_display(selected_quality)
    if regressions:
        print("  significant per-term regressions (review; no blanket rejection):")
        for row in regressions:
            print(
                f"    {row['term']}: {row['start_units']:.3f} -> "
                f"{row['selected_units']:.3f} units (+{row['delta_units']:.3f})"
            )

    effort = search_effort(
        evaluator,
        args,
        int(extra.get("search_dimension", len(knobs))),
        extra.get("spec_dimension", len(knobs)),
    )
    print("\n== search effort ==")
    fixed = getattr(args, "compare_overrides", None) is not None
    optimizer = "none" if fixed else effort["optimizer"] or "unknown"
    print(
        f"  optimizer={optimizer} dimension={effort['dimension']} "
        f"evaluations={effort['evaluations']} max_evals={effort['max_evals']!r} "
        f"evals_per_knob={effort['evals_per_knob']!r}"
    )
    if fixed:
        print("  Fixed comparison of shipped values and one candidate. No optimizer ran.")
    elif effort["search"] == NOT_A_SEARCH:
        print(
            f"  {NOT_A_SEARCH}: {effort['evaluations']} evaluations is below the "
            f"{effort['minimum_evals']} {effort['optimizer'] or 'coord'} needs; "
            "an unchanged result says nothing about the voice"
        )
    if effort["budget_warning"]:
        print(f"  warning: {effort['budget_warning']}")
    full_spec_warning = extra.get("full_spec_budget_warning")
    if full_spec_warning and full_spec_warning != effort["budget_warning"]:
        print(f"  warning: {full_spec_warning}")
        effort["full_spec_budget_warning"] = full_spec_warning

    print_level_drift(evaluator)
    for label, member in zip(getattr(evaluator, "labels", []), members or []):
        if member is not evaluator.primary:
            print_level_drift(member, label)

    print("\n== knob values (start -> best) ==")
    moved = 0
    for knob, best in zip(knobs, best_values):
        if format_value(best) == format_value(head_of(knob)):
            continue
        moved += 1
        rel = knob.file.relative_to(REPO_ROOT) if knob.file else Path("(program table)")
        kind = "runtime" if knob.tunable else "source"
        end = at_bound(knob, best)
        note = (
            f"  <- at its {end}; widen the range or accept that the model cannot go "
            f"further this way"
            if end
            else ""
        )
        print(
            f"  [{kind}] {rel}  {knob.label}:  "
            f"{format_value(head_of(knob))} -> {format_value(best)}{note}"
            + (
                f"  (searched from {format_value(knob.start_value)})"
                if head_of(knob) != knob.start_value
                else ""
            )
        )
    print(f"  ({moved} of {len(knobs)} knobs moved; the rest stayed at their defaults)")

    effective = stored_vs_effective(knobs, best_values, extra.get("clamp_bounds", {}))
    if effective:
        print("\n== stored vs effective (the engine clamps these) ==")
        for row in effective:
            print(
                f"  {row['key']}: stored {format_value(row['stored'])}, "
                f"effective {format_value(row['effective'])} "
                f"(clamp [{row['clamp'][0]:g}, {row['clamp'][1]:g}])"
            )

    print("\n== overrides (paste-ready, for an ad-hoc render) ==")
    overrides = tunable_overrides(knobs, best_values, changed_only=True)
    pasted = merge_overrides(getattr(args, "base_overrides", ""), overrides)
    print(f"  SONARE_TUNING_OVERRIDES='{pasted}'" if overrides else "  (nothing moved)")

    # Write-back compares against what ships, which differs from the start under
    # --start-overrides.
    shipped = (
        [replace(k, start_value=head_of(k), head_value=None) for k in knobs]
        if any(getattr(k, "head_value", None) is not None for k in knobs)
        else knobs
    )
    per_patch, per_drum, per_family, unnamed = patch_field_assignments(shipped, best_values)
    if unnamed:
        print("\n== fields reported, not written ==")
        print("  A switch lands in a bucket rather than on a number, and a patch with no")
        print("  table line has nowhere to go; set these by hand or keep the overrides above.")
        for key in sorted(unnamed):
            print(f"    {key}")

    edited = materialize(shipped, best_values, pristine, source_only=False)
    baseline = dict(pristine)
    written: dict[Path, str] = {}
    # Each write-back starts from what the previous one produced, so two kinds
    # of edit landing in one file compose instead of overwriting each other.
    if per_patch:
        written.update(write_patch_fields(per_patch, edited))
    if per_drum:
        written.update(write_drum_fields(per_drum, {**edited, **written}))
    if per_family:
        written.update(write_family_fields(per_family, {**edited, **written}))
    for path, text in written.items():
        baseline.setdefault(path, path.read_text())
        edited[path] = text

    print("\n== source diff (pristine -> best) ==")
    any_diff = False
    for path, new_text in edited.items():
        rel = str(path.relative_to(REPO_ROOT))
        diff = difflib.unified_diff(
            baseline[path].splitlines(keepends=True),
            new_text.splitlines(keepends=True),
            fromfile=f"a/{rel}",
            tofile=f"b/{rel}",
        )
        chunk = "".join(diff)
        if chunk:
            any_diff = True
            print(chunk, end="")
    if not any_diff:
        print("  (no change from pristine)")

    if args.out:
        search_effort_record = effort
        profile = fit_profile(
            args.program,
            drum_note=getattr(args, "drum_note", None),
            percussive=getattr(args, "percussive", False),
        )
        record = {
            "program": args.program,
            "drum_note": args.drum_note,
            "pattern": args.pattern,
            "notes": args.notes,
            "velocities": args.velocities,
            "mono_mode": getattr(args, "mono_mode", "mean"),
            "loss": {
                "start": _finite(evaluator.trajectory[0][1]) if evaluator.trajectory else None,
                # `best` stays the search winner; the explicit objects below govern a fallback.
                "best": search_loss,
                "normalized": evaluator.normalize,
                "selected": selected_loss,
            },
            "evaluations": len(evaluator.trajectory),
            "renders": evaluator.n_renders,
            "knobs": knob_records(knobs, best_values),
            "overrides": overrides,
            "base_overrides": getattr(args, "base_overrides", ""),
            "start_overrides": getattr(args, "start_overrides", ""),
            "anchors": _anchors(getattr(args, "start_moved", "")),
            "path": [
                {
                    "eval": i,
                    "loss": _finite(loss),
                    "stage": stage,
                    "values": [_finite(v) for v in vals],
                }
                for i, loss, stage, vals in getattr(evaluator, "path", [])
            ],
            "corpora": extra.get("corpora") or [],
            **{k: extra[k] for k in ("oracle", "scored_without") if k in extra},
            **(
                {
                    "provisional_off_layer": True,
                    "provisional_oracle": extra.get("provisional_oracle") or [],
                }
                if extra.get("provisional_off_layer")
                else {}
            ),
            **({"per_capture": capture_rows} if capture_rows is not None else {}),
            "validation": extra.get("validation"),
            "validation_partition": extra.get("validation_partition"),
            "room": extra.get("room"),
            "pinned": extra.get("pinned", []),
            "clamp_check": extra.get("clamp_check", []),
            "stored_vs_effective": effective,
            "search": search_effort_record,
            "fit_profile": {
                "tone_class": profile.tone_class.value,
                "excitation": profile.excitation.value,
                "keyboard": profile.keyboard,
                "weights": getattr(loss_object, "weights", {}),
                "loss_tail_fraction": getattr(args, "loss_tail_fraction", DEFAULT_TAIL_FRACTION),
            },
            "search_winner": {
                "values": [_finite(v) for v in search_values],
                "loss": search_loss,
                "quality": search_quality,
                "dropout_terms": search_dropout,
                "regressions": search_regressions,
            },
            "selected": {
                "values": [_finite(v) for v in best_values],
                "loss": selected_loss,
                "quality": selected_quality,
                "write_back_refusal": getattr(evaluator, "write_back_refusal", None),
                "dropout_terms": selected_dropout,
                "regressions": regressions,
                "refused_candidate": (
                    {
                        "values": [_finite(v) for v in search_values],
                        "loss": search_loss,
                        "dropout_terms": search_dropout,
                        "regressions": search_regressions,
                    }
                    if getattr(evaluator, "write_back_refusal", None)
                    else None
                ),
            },
        }
        Path(args.out).write_text(json.dumps(_json_safe(record), indent=2, allow_nan=False) + "\n")
        print(f"\nResult written to {args.out}")

    if args.dry_run:
        print("\n--dry-run: source left pristine, best values NOT written.")
    else:
        for path, text in edited.items():
            # The write-back is computed from the text snapshotted when the fit
            # started, so a file edited meanwhile loses that edit. Say so rather
            # than let it happen silently: the values are in the diff and the
            # overrides string above either way.
            if path in baseline and path.exists() and path.read_text() != baseline[path]:
                print(
                    f"warning: {path} changed since the fit started; the write-back "
                    f"below replaces that change with the fitted values"
                )
            path.write_text(text)
        print("\nBest values written to source.")
        if effective:
            print(
                f"  {len(effective)} written value(s) differ from the effective one "
                f"(see 'stored vs effective' above)."
            )
