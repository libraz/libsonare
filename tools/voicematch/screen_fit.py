"""Screen saved fit paths against today's gates without adopting calibration values.

This diagnostic uses the path of a completed fit and the current library's gate
measurements. It does not rerun the fit or its held-out validation, and it never
writes values into the synth sources.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

import gate_audit
import refit
from objective import objective_digest

DIAGNOSTIC_NOTE = (
    "Gate-path diagnostic only. No fresh held-out score, tail check, listening judgment, "
    "or adoption was performed."
)


def _read(path: Path) -> dict:
    value = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(value, dict):
        raise TypeError(f"{path.name} must contain a JSON object")
    return value


def _sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def _gate_identity(voice: dict) -> list[tuple[str, str, str]]:
    gates = voice.get("gates")
    if gates is not None and not isinstance(gates, list):
        raise TypeError(f"{voice.get('slug', 'voice')}: gates must be a list of objects")
    if gates and any(not isinstance(gate, dict) for gate in gates):
        raise TypeError(f"{voice.get('slug', 'voice')}: gates must be a list of objects")
    gates = gates or [
        {
            "capture": voice.get("capture", ""),
            "timbre": voice.get("timbre", ""),
            "patch": voice.get("patch", ""),
        }
    ]
    return sorted(
        (str(g.get("capture", "")), str(g.get("timbre", "")), str(g.get("patch", "")))
        for g in gates
    )


def _validate(
    source: Path,
    voice: dict,
    report: dict,
    verdict: dict,
    live: dict,
    digest: str,
    shipped: dict[str, float],
) -> None:
    slug = voice.get("slug")
    if not isinstance(slug, str) or not slug or source.name != slug:
        raise ValueError(f"{source}: directory name and saved voice slug do not agree")
    if verdict.get("slug") != slug:
        raise ValueError(f"{slug}: saved verdict names a different voice")
    if verdict.get("decision") != "kept":
        raise ValueError(f"{slug}: saved decision is {verdict.get('decision')!r}, not 'kept'")
    if report.get("objective") != digest:
        raise ValueError(
            f"{slug}: fit objective {report.get('objective')!r} does not match current {digest}"
        )
    if (
        report.get("drum_note") is not None
        or voice.get("drum_note") is not None
        or voice.get("kit")
    ):
        raise ValueError(f"{slug}: this diagnostic accepts melodic fits only")
    for label, value in (
        ("fit base_overrides", report.get("base_overrides", "")),
        ("fit start_overrides", report.get("start_overrides", "")),
        ("voice base_overrides", voice.get("base_overrides", "")),
        ("voice start_overrides", voice.get("start_overrides", "")),
    ):
        if value:
            raise ValueError(f"{slug}: unsupported {label} are present")

    identity_fields = ("program", "bank", "patch", "capture", "timbre")
    for field in identity_fields:
        if voice.get(field) != live.get(field):
            raise ValueError(
                f"{slug}: saved {field} {voice.get(field)!r} differs from the live plan "
                f"{live.get(field)!r}"
            )
    if report.get("program") != voice.get("program"):
        raise ValueError(f"{slug}: fit program does not match the saved voice")
    if _gate_identity(voice) != _gate_identity(live):
        raise ValueError(f"{slug}: saved gate targets differ from the live plan")
    if not live.get("corpus") or not Path(live["corpus"]).is_dir():
        raise ValueError(f"{slug}: current capture corpus is unavailable")
    for gate in live.get("gates") or [live]:
        gate_path = gate.get("gate")
        if not gate_path or not Path(gate_path).is_file():
            raise ValueError(f"{slug}: current gate is unavailable")

    refit.refuse_stale_start(voice, [report], shipped)
    knobs = report.get("knobs")
    path = report.get("path")
    selected = report.get("selected")
    if selected is None:
        selected = {}
    if not isinstance(selected, dict):
        raise TypeError(f"{slug}: fit selected must be an object")
    if not isinstance(knobs, list) or not knobs:
        raise ValueError(f"{slug}: fit has no saved knobs")
    if not isinstance(path, list) or not path:
        raise ValueError(f"{slug}: fit has no saved search path")
    selected_values = selected.get("values")
    if not isinstance(selected_values, list) or len(selected_values) != len(knobs):
        raise ValueError(f"{slug}: selected values do not match the saved knob list")
    if not all(
        isinstance(value, (int, float)) and math.isfinite(value) for value in selected_values
    ):
        raise ValueError(f"{slug}: selected values contain a non-finite number")
    for knob in knobs:
        if not isinstance(knob, dict) or not isinstance(knob.get("key"), str):
            raise TypeError(f"{slug}: malformed saved knob")
    evals = set()
    for point in path:
        values = point.get("values") if isinstance(point, dict) else None
        if not isinstance(values, list) or len(values) != len(knobs):
            raise ValueError(f"{slug}: malformed point in the saved search path")
        eval_id = point.get("eval")
        if isinstance(eval_id, bool) or not isinstance(eval_id, int) or eval_id < 0:
            raise ValueError(f"{slug}: malformed evaluation id in the saved search path")
        if eval_id in evals:
            raise ValueError(f"{slug}: duplicate evaluation id {eval_id} in the saved search path")
        evals.add(eval_id)
        if not all(isinstance(value, (int, float)) and math.isfinite(value) for value in values):
            raise ValueError(f"{slug}: non-finite value in the saved search path")
    if not any(point["values"] == selected_values for point in path):
        raise ValueError(f"{slug}: selected point is absent from the saved search path")


def _validation_summary(report: dict) -> dict:
    validation = report.get("validation")
    if validation is None:
        validation = {}
    if not isinstance(validation, dict):
        raise TypeError("fit validation must be an object")
    return {
        "status": validation.get("status"),
        "independent": validation.get("independent"),
        "axis": validation.get("axis"),
        "saved_start": validation.get("start"),
        "saved_best": validation.get("best"),
    }


def screen_one(
    source: Path,
    output: Path,
    live: dict,
    lib: Path,
    digest: str,
    shipped: dict[str, float],
) -> dict:
    """Validate one saved fit, remeasure its current gate baseline, and screen its path."""
    source = source.resolve()
    voice_path, fit_path, verdict_path = (
        source / "voice.json",
        source / "fit.json",
        source / "verdict.json",
    )
    voice, report, verdict = _read(voice_path), _read(fit_path), _read(verdict_path)
    slug = voice.get("slug") or source.name
    result = {
        "slug": slug,
        "source": str(source),
        "input_sha256": {
            "voice.json": _sha256(voice_path),
            "fit.json": _sha256(fit_path),
            "verdict.json": _sha256(verdict_path),
        },
        "saved_decision": verdict.get("decision"),
        "saved_reason": verdict.get("why"),
        "saved_validation": _validation_summary(report),
        "diagnostic_only": DIAGNOSTIC_NOTE,
    }
    _validate(source, voice, report, verdict, live, digest, shipped)

    target = output / slug
    target.mkdir(parents=False, exist_ok=False)
    # Use the live plan's gate paths while retaining the saved fit's identity and
    # training partition. Gate-path screening does not read the corpus partition.
    current_voice = {**voice, "gates": live.get("gates"), "gate": live.get("gate")}
    pre_path = target / "pre.json"
    gate_audit.compare_voice(current_voice, pre_path, lib)
    pre = _read(pre_path)
    readings = (pre.get("gate") or {}).get("readings")
    if not isinstance(readings, list) or not readings:
        raise ValueError(f"{slug}: fresh pre measurement has no gate readings")
    found = refit.along_the_path(current_voice, target, lib, report, "screen")
    accepted = (found or {}).get("accepted")
    overrides = refit.overrides_for(report, accepted["values"]) if accepted is not None else ""
    if accepted is None:
        diagnostic_reason = "no saved path point passed the current gate checks"
    elif (found or {}).get("improves"):
        diagnostic_reason = (
            "the furthest gate-accepted path point improved a gated statistic past its floor"
        )
    else:
        diagnostic_reason = (
            "the furthest gate-accepted point did not improve a gated statistic past its floor"
        )
    result.update(
        {
            "state": "screened",
            "diagnostic_reason": diagnostic_reason,
            "current_gate_load": refit.gate_load(readings),
            "gate_path": found,
            "gate_safe_point_found": bool(
                accepted and (found or {}).get("improves") and accepted.get("accepted")
            ),
            "diagnostic_overrides": overrides,
            "gate_overrides": refit.reach_copies(overrides, current_voice) if overrides else "",
            "fresh_validation": False,
            "fresh_tail_check": False,
            "adopted": False,
        }
    )
    return result


def run(sources: list[Path], output: Path) -> dict:
    if not sources:
        raise ValueError("provide one or more saved fit directories")
    output = output.expanduser().resolve()
    if output.exists():
        raise FileExistsError(f"output directory already exists: {output}")
    resolved_sources = [source.expanduser().resolve() for source in sources]
    if len(set(resolved_sources)) != len(resolved_sources):
        raise ValueError("the same saved fit directory was provided more than once")
    for source in resolved_sources:
        if output == source or output in source.parents or source in output.parents:
            raise ValueError(f"output path overlaps input directory: {source}")
    output.mkdir(parents=True, exist_ok=False)

    lib = refit._tuning_lib("build-autofit")
    digest = objective_digest()
    plan, _skipped = refit.plan("capitals")
    by_slug = {item["slug"]: item for item in plan}
    results = []
    for source in resolved_sources:
        slug = source.name
        try:
            voice = _read(source / "voice.json")
            slug = voice.get("slug") or slug
            live = by_slug.get(slug)
            if live is None:
                raise ValueError(f"{slug}: voice is absent from the current capital refit plan")
            defaults = refit._catalogue(live, lib).defaults
            results.append(screen_one(source, output, live, lib, digest, defaults))
        except (OSError, ValueError, KeyError, TypeError, RuntimeError) as exc:
            results.append(
                {
                    "slug": slug,
                    "source": str(source),
                    "state": "rejected",
                    "reason": str(exc),
                    "diagnostic_only": DIAGNOSTIC_NOTE,
                    "adopted": False,
                }
            )
    body = {
        "tool": "screen_fit",
        "diagnostic_only": DIAGNOSTIC_NOTE,
        "objective": digest,
        "library": {"path": str(lib), "sha256": _sha256(lib)},
        "output": str(output),
        "results": results,
    }
    (output / "results.json").write_text(json.dumps(body, indent=2) + "\n", encoding="utf-8")
    return body


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fit_dirs", nargs="+", type=Path, help="saved refit result directories")
    parser.add_argument("--out", required=True, type=Path, help="new output directory")
    args = parser.parse_args(argv)
    try:
        body = run(args.fit_dirs, args.out)
    except (FileExistsError, OSError, RuntimeError, ValueError) as exc:
        parser.error(str(exc))
    print(json.dumps(body, indent=2))
    return int(any(result["state"] != "screened" for result in body["results"]))


if __name__ == "__main__":
    raise SystemExit(main())
