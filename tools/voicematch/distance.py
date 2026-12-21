"""How far each voice is from its oracle, per dimension, on one ruler across the bank.

A gate answers "no worse than when this was recorded" and `status.py`'s
agreement reads the medians a gate stored on the day it was written. Neither
says how far the model is from the reference NOW, and neither puts a piano's
tuning error beside a flute's brightness error. This does both.

`run` renders every capture's grid through `profile.py compare --json` against
one library and keeps each result. `table` reads them back. Each gated
statistic stays in its own unit (cents, dB, dB/s, ms, % of the centroid) and
is also divided by the dimension's floor — the references' own measured spread
where the gate records one, else the floor the gate writer falls back on — so
"3.2 floors" means the same thing on every voice. Which floor it was travels
with the number, because a guessed floor ranks less firmly than a measured one.

Censoring is counted, not hidden: `censored` is the grid rows the reference
holds for the timbre minus the rows that survived into the statistic. A
dimension whose rows mostly vanished reads small because it was barely asked.

Grouping (an owner per engine) is an optional `--groups` JSON mapping engine to
a group name, so how work is divided stays out of the tool.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import harness_lock
import status
from _repo import REPO_ROOT
from capture import CORPUS_ROOT
from gate_audit import valid_compare_exit
from profile_gate import (
    DELTA_LABELS,
    PER_NOTE_DIMENSIONS,
    PER_RECORDING_DIMENSIONS,
    dimension_floor,
)
from profile_measure import is_percussion
from velocity_layers import VELOCITY_SWING_DIMENSIONS, layer_summary

HERE = Path(__file__).resolve().parent
CAPTURE_DIR = HERE / "capture"
REFERENCE_DIR = HERE / "reference"
STATUS_JSON = REPO_ROOT / "tools" / "voice-status.json"
POLICY_JSON = HERE / "policy.json"
PYTHON = [sys.executable]

#: The statistic a voice is ranked on. The median absolute error is the one that
#: cannot be cancelled by errors of opposite sign; p90 is carried beside it.
RANK_STAT = "abs_median"
TOP_DIMENSIONS = 3
RUN_SCHEMA_VERSION = 1

_UNIT = re.compile(r"\(([^()]*)\)\s*$")


def unit_of(key: str) -> str:
    """The unit `DELTA_LABELS` states for @p key, or `?` where it states none."""
    label = DELTA_LABELS.get(key, "")
    m = _UNIT.search(label)
    # A parenthetical stating a sign convention ("0 = mono") is not a unit.
    if not m or "=" in m.group(1):
        return "?"
    return m.group(1).split(",")[-1].strip()


def octaves_from_pct(pct: float | None) -> float | None:
    """A signed centroid ratio in percent as octaves; None where it has no log."""
    if pct is None or pct <= -100.0:
        return None
    return math.log2(1.0 + pct / 100.0)


def capture_ids() -> list[str]:
    return sorted(p.stem for p in CAPTURE_DIR.glob("*.json") if not p.name.endswith(".local.json"))


def timbre_for(cap: str) -> str:
    """The timbre the capture's gate was recorded on, else the capture's first."""
    gate = REFERENCE_DIR / f"{cap}_gate.json"
    if gate.exists():
        t = json.loads(gate.read_text()).get("timbre")
        if t:
            return t
    raw = json.loads((CAPTURE_DIR / f"{cap}.json").read_text())
    return raw["timbres"][0]["id"]


def _file_sha256(path: Path) -> str | None:
    if not path.is_file():
        return None
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def input_fingerprint(cap: str) -> dict[str, str | None]:
    """Inputs that can change one capture's compare result, including live corpus data."""
    paths = {
        "config": CAPTURE_DIR / f"{cap}.json",
        "local_config": CAPTURE_DIR / f"{cap}.local.json",
        "reference": REFERENCE_DIR / f"{cap}.json",
        "gate": REFERENCE_DIR / f"{cap}_gate.json",
        "corpus_manifest": CORPUS_ROOT / "capture" / cap / "manifest.json",
    }
    return {name: _file_sha256(path) for name, path in paths.items()}


def reader_identity() -> str:
    """Hash the comparison tool closure and this report reader's own implementation."""
    body = {
        "profile": harness_lock.digest(("profile",)),
        "gate_audit": _file_sha256(HERE / "gate_audit.py"),
        "distance": _file_sha256(Path(__file__).resolve()),
    }
    return hashlib.sha256(json.dumps(body, sort_keys=True).encode()).hexdigest()


def run_identity(lib: Path) -> dict[str, str]:
    resolved = lib.expanduser().resolve()
    if not resolved.is_file():
        raise ValueError(f"library does not exist: {resolved}")
    digest = _file_sha256(resolved)
    assert digest is not None
    return {"lib": str(resolved), "lib_sha256": digest, "reader_sha256": reader_identity()}


def _read_manifest(out_dir: Path) -> dict:
    path = out_dir / "manifest.json"
    if not path.exists():
        return {}
    try:
        value = json.loads(path.read_text())
    except (OSError, ValueError) as exc:
        raise ValueError(f"invalid distance manifest {path}: {exc}") from exc
    if not isinstance(value, dict) or value.get("schema_version") != RUN_SCHEMA_VERSION:
        raise ValueError(f"{path} has no supported provenance; choose a new output directory")
    if not isinstance(value.get("captures"), dict):
        raise ValueError(f"{path} has no capture provenance map")  # noqa: TRY004
    return value


def _result_record(cap: str, inputs: dict, result: Path, rows: Path, exit_code: int) -> dict:
    try:
        body = json.loads(result.read_text())
    except (OSError, ValueError) as exc:
        raise ValueError(f"{cap}: compare did not produce valid JSON: {exc}") from exc
    if not isinstance(body, dict) or not isinstance(body.get("summary"), dict):
        raise ValueError(f"{cap}: compare output has no summary")  # noqa: TRY004
    if body.get("timbre") != timbre_for(cap):
        raise ValueError(f"{cap}: compare output timbre does not match the capture")
    if input_fingerprint(cap) != inputs:
        raise ValueError(f"{cap}: inputs changed while the comparison was running")
    gate = body.get("gate") or {}
    if not isinstance(gate, dict):
        raise ValueError(f"{cap}: compare output has malformed gate readings")  # noqa: TRY004
    gate_readings = gate.get("readings") or []
    if not isinstance(gate_readings, list):
        raise ValueError(f"{cap}: compare output has malformed gate readings")  # noqa: TRY004
    if not valid_compare_exit(exit_code, gate_readings):
        raise ValueError(
            f"{cap}: profile compare exited {exit_code} with invalid gate readings; see its log"
        )
    try:
        row_body = json.loads(rows.read_text())
    except (OSError, ValueError) as exc:
        raise ValueError(f"{cap}: compare did not produce valid row JSON: {exc}") from exc
    if not isinstance(row_body, (dict, list)):
        raise ValueError(f"{cap}: compare row output has an unexpected shape")  # noqa: TRY004
    return {
        "inputs": inputs,
        "timbre": body["timbre"],
        "result_sha256": _file_sha256(result),
        "rows_sha256": _file_sha256(rows),
        "compare_exit_code": exit_code,
    }


def _atomic_json(path: Path, value: dict) -> None:
    fd, name = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp", dir=path.parent)
    try:
        with os.fdopen(fd, "w") as stream:
            stream.write(json.dumps(value, indent=2) + "\n")
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(name, path)
    finally:
        if os.path.exists(name):
            os.unlink(name)


def _validate_manifest_identity(manifest: dict, identity: dict[str, str], path: Path) -> None:
    for name in ("lib_sha256", "reader_sha256"):
        if manifest.get(name) != identity[name]:
            raise ValueError(f"{path} was made with a different {name}; use a new output directory")


def _entry_problem(
    cap: str,
    entry: object,
    inputs: dict[str, str | None],
    out_dir: Path,
) -> str | None:
    if not isinstance(entry, dict):
        return "missing capture provenance"
    if entry.get("inputs") != inputs:
        return "capture, reference, gate, or corpus manifest changed"
    if entry.get("timbre") != timbre_for(cap):
        return "capture timbre changed"
    for filename, digest_key in (
        (f"{cap}.json", "result_sha256"),
        (f"{cap}.rows.json", "rows_sha256"),
    ):
        path = out_dir / filename
        digest = _file_sha256(path)
        if digest is None:
            return f"{filename} is missing"
        if entry.get(digest_key) != digest:
            return f"{filename} changed after measurement"
    return None


def _result_files(out_dir: Path) -> set[str]:
    """Capture ids with a result or rows file, including orphaned pairs."""
    found = set()
    for path in out_dir.iterdir():
        if not path.is_file() or path.name.startswith(".") or path.name == "manifest.json":
            continue
        if path.name.endswith(".rows.json"):
            found.add(path.name.removesuffix(".rows.json"))
        elif path.suffix == ".json":
            found.add(path.stem)
    return found


def _prepare_run(
    out_dir: Path,
    identity: dict[str, str],
    inputs: dict[str, dict[str, str | None]],
    selected: set[str],
) -> tuple[dict, set[str]]:
    """Validate every cached result before a run, allowing stale selected items to rerender."""
    path = out_dir / "manifest.json"
    manifest = _read_manifest(out_dir)
    present = _result_files(out_dir)
    if not manifest:
        if present:
            raise ValueError(
                f"{out_dir} has result files without provenance; use a new output directory"
            )
        return {"schema_version": RUN_SCHEMA_VERSION, **identity, "captures": {}}, set()

    _validate_manifest_identity(manifest, identity, path)
    entries = manifest["captures"]
    stale = set()
    for cap in set(entries) | present:
        if cap not in inputs:
            raise ValueError(f"{path} contains unknown capture {cap!r}; use a new output directory")
        problem = _entry_problem(cap, entries.get(cap), inputs[cap], out_dir)
        if problem is None:
            continue
        if cap not in selected:
            raise ValueError(
                f"cached {cap} is stale ({problem}); include it in --only or use a new output directory"
            )
        stale.add(cap)
    return manifest, stale


def verified_table(out_dir: Path, lib: Path) -> dict:
    """Return a table only when every included cached result has current, intact provenance.

    `table` remains available for inspecting historical or legacy output without a
    provenance claim. This entry point fails closed for current comparison work.
    """
    out_dir = Path(out_dir)
    manifest_path = out_dir / "manifest.json"
    manifest = _read_manifest(out_dir)
    if not manifest:
        raise ValueError(f"{manifest_path} is missing; this directory has no verified provenance")
    identity = run_identity(Path(lib))
    _validate_manifest_identity(manifest, identity, manifest_path)
    inputs = {cap: input_fingerprint(cap) for cap in capture_ids()}
    entries = manifest["captures"]
    present = _result_files(out_dir)
    for cap in set(entries) | present:
        if cap not in inputs:
            raise ValueError(f"{manifest_path} contains unknown capture {cap!r}")
        problem = _entry_problem(cap, entries.get(cap), inputs[cap], out_dir)
        if problem:
            raise ValueError(f"cached {cap} is not verified: {problem}")
    return table(out_dir, {})


def compare_one(
    cap: str,
    out_dir: Path,
    lib: str,
    *,
    inputs: dict[str, str | None],
) -> dict:
    """Render one capture to temporary files, then replace its cache pair atomically."""
    out = out_dir / f"{cap}.json"
    rows_out = out_dir / f"{cap}.rows.json"
    log = out_dir / f"{cap}.log"
    if inputs["reference"] is None:
        return {"capture": cap, "state": "no reference"}
    fd, out_name = tempfile.mkstemp(prefix=f".{cap}.", suffix=".tmp", dir=out_dir)
    os.close(fd)
    fd, rows_name = tempfile.mkstemp(prefix=f".{cap}.rows.", suffix=".tmp", dir=out_dir)
    os.close(fd)
    out_tmp, rows_tmp = Path(out_name), Path(rows_name)
    cmd = PYTHON + [
        str(HERE / "profile.py"),
        "compare",
        "--config",
        str(CAPTURE_DIR / f"{cap}.json"),
        "--timbre",
        timbre_for(cap),
        "--json",
        str(out_tmp),
        "--rows",
        str(rows_tmp),
    ]
    gate = REFERENCE_DIR / f"{cap}_gate.json"
    if gate.exists():
        cmd += ["--gate", str(gate)]
    env = {**os.environ, "SONARE_LIB_PATH": lib}
    env.pop("SONARE_TUNING_OVERRIDES", None)
    try:
        with log.open("w") as fh:
            process = subprocess.run(cmd, env=env, stdout=fh, stderr=subprocess.STDOUT, check=False)
        record = _result_record(cap, inputs, out_tmp, rows_tmp, process.returncode)
        # compare writes the summary before reporting gate failures. Keep valid results
        # even when its status reports a measured gate violation.
        os.replace(rows_tmp, rows_out)
        os.replace(out_tmp, out)
        return {"capture": cap, "state": "measured", "record": record}
    except (OSError, ValueError) as exc:
        try:
            with log.open("a") as fh:
                fh.write(f"\nDistance cache refused: {exc}\n")
        except OSError:
            pass
        return {"capture": cap, "state": "failed", "error": str(exc)}
    finally:
        out_tmp.unlink(missing_ok=True)
        rows_tmp.unlink(missing_ok=True)


def run(out_dir: Path, lib: str, jobs: int, only: set[str] | None) -> int:
    out_dir = Path(out_dir).expanduser().resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    captures = capture_ids()
    if only is not None:
        unknown = sorted(only - set(captures))
        if unknown:
            print(f"unknown capture ids: {', '.join(unknown)}", file=sys.stderr)
            return 2
    caps = [c for c in captures if only is None or c in only]
    try:
        identity = run_identity(Path(lib))
        inputs = {cap: input_fingerprint(cap) for cap in captures}
        manifest, stale = _prepare_run(out_dir, identity, inputs, set(caps))
    except ValueError as exc:
        print(f"distance run refused: {exc}", file=sys.stderr)
        return 2

    failed = 0
    if not (out_dir / "manifest.json").exists():
        manifest.update(
            lib_mtime=Path(identity["lib"]).stat().st_mtime,
            head=subprocess.run(
                ["git", "rev-parse", "HEAD"],
                cwd=REPO_ROOT,
                capture_output=True,
                text=True,
                check=False,
            ).stdout.strip(),
        )
        _atomic_json(out_dir / "manifest.json", manifest)
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        pending = []
        for cap in caps:
            problem = _entry_problem(cap, manifest["captures"].get(cap), inputs[cap], out_dir)
            if problem is None and cap not in stale:
                print(f"{cap}: cached", flush=True)
                continue
            if inputs[cap]["reference"] is None and cap in manifest["captures"]:
                failed += 1
                print(
                    f"{cap}: failed (reference removed; saved result needs explicit archival)",
                    flush=True,
                )
                continue
            pending.append(cap)
        futures = {
            pool.submit(compare_one, cap, out_dir, identity["lib"], inputs=inputs[cap]): cap
            for cap in pending
        }
        for f in as_completed(futures):
            r = f.result()
            if r["state"] == "failed":
                failed += 1
                print(f"{r['capture']}: failed ({r.get('error', 'see log')})", flush=True)
                continue
            if r["state"] == "measured":
                manifest["captures"][r["capture"]] = r["record"]
                # Commit one proven result at a time. A stopped run can resume
                # completed captures after validating every cache entry again.
                _atomic_json(out_dir / "manifest.json", manifest)
            print(f"{r['capture']}: {r['state']}", flush=True)
    try:
        if run_identity(Path(lib)) != identity:
            raise ValueError("library or comparison reader changed during the run")
    except ValueError as exc:
        print(f"distance run refused: {exc}", file=sys.stderr)
        return 2
    return 1 if failed else 0


def reference_rows(cap: str, timbre: str) -> list[dict]:
    ref = json.loads((REFERENCE_DIR / f"{cap}.json").read_text())
    return [r for r in ref["rows"] if r.get("timbre") == timbre]


def expected_rows(cap: str, timbre: str) -> tuple[int, int]:
    """(grid rows, distinct notes) the reference holds for @p timbre."""
    rows = reference_rows(cap, timbre)
    return len(rows), len({r["note"] for r in rows})


def dimension_rows(
    summary: dict, spread: dict, grid: int, notes: int, layers: dict | None = None
) -> list[dict]:
    """Every dimension of one compare summary on the common ruler, worst first.

    @p layers is `velocity_layers.layer_summary` of the reference; a velocity-swing
    row carries it so its count is read against the recordings behind the grid.
    """
    out = []
    for key, s in summary.items():
        if not isinstance(s, dict) or RANK_STAT not in s:
            continue
        floor, source = dimension_floor(key, spread)
        want = PER_RECORDING_DIMENSIONS.get(key, notes if key in PER_NOTE_DIMENSIONS else grid)
        n = int(s.get("n", 0))
        row = {
            "dimension": key,
            "unit": unit_of(key),
            "median": s.get("median"),
            "abs_median": s.get("abs_median"),
            "p90": s.get("p90"),
            "n": n,
            "expected": want,
            "censored": max(want - n, 0),
            "floor": floor,
            "floor_source": source,
            "floors": None if not n else s[RANK_STAT] / floor,
            "floors_p90": None if not n or s.get("p90") is None else s["p90"] / floor,
        }
        if key == "centroid_pct":
            row["octaves"] = octaves_from_pct(s.get("median"))
        if layers is not None and key in VELOCITY_SWING_DIMENSIONS:
            row["layers"] = {
                "independent": layers["independent"],
                "velocities": layers["velocities"],
            }
        out.append(row)
    out.sort(key=lambda r: -(r["floors"] if r["floors"] is not None else -1.0))
    return out


def voice_distance(dims: list[dict]) -> float | None:
    """Median of the measured dimensions' floors — the number a capture is ranked by.

    A median rather than a mean square, so one dimension on a guessed floor
    (brightness held to 1 % of the centroid) cannot rank the whole bank alone;
    `voice_rms` keeps the outlier-sensitive reading beside it.
    """
    vals = sorted(d["floors"] for d in dims if d["floors"] is not None)
    if not vals:
        return None
    n = len(vals)
    return vals[n // 2] if n % 2 else 0.5 * (vals[n // 2 - 1] + vals[n // 2])


def voice_rms(dims: list[dict]) -> float | None:
    """Root mean square of the measured dimensions' floors."""
    vals = [d["floors"] for d in dims if d["floors"] is not None]
    return math.sqrt(sum(v * v for v in vals) / len(vals)) if vals else None


def serving(rows: list[dict]) -> dict[str, tuple[list[dict], str]]:
    """Capture id -> (the bank voices it measures, how that was decided).

    `voice-status.json` names one capture per voice, so a second capture of the
    same patch (a module twin, a kit's other windows) is reached through the
    patch it is named after, then its own address, then the kit flag.
    """
    out: dict[str, tuple[list[dict], str]] = {}
    for r in rows:
        if r.get("capture"):
            out.setdefault(r["capture"], ([], "voice-status"))[0].append(r)
    for cap in capture_ids():
        if cap in out:
            continue
        raw = json.loads((CAPTURE_DIR / f"{cap}.json").read_text())
        base = cap.removesuffix("_module")
        by_patch = [r for r in rows if r.get("patch") == base]
        by_address = [
            r
            for r in rows
            if not r["kit"]
            and r["program"] == raw.get("program")
            and r["bank"] == (raw.get("bank") or 0)
        ]
        if is_percussion(raw):
            out[cap] = ([r for r in rows if r["kit"]], "kit")
        elif by_patch:
            out[cap] = (by_patch, "patch")
        elif by_address:
            out[cap] = (by_address, "address")
    return out


def table(out_dir: Path, groups: dict[str, str]) -> dict:
    rows = json.loads(STATUS_JSON.read_text())["voices"]
    pol = json.loads(POLICY_JSON.read_text()) if POLICY_JSON.exists() else {}
    served = serving(rows)
    entries, missing = [], []
    for cap in capture_ids():
        path = out_dir / f"{cap}.json"
        if not path.exists():
            missing.append(cap)
            continue
        body = json.loads(path.read_text())
        timbre = body.get("timbre") or timbre_for(cap)
        gate_path = REFERENCE_DIR / f"{cap}_gate.json"
        gate = json.loads(gate_path.read_text()) if gate_path.exists() else {}
        grid, notes = expected_rows(cap, timbre)
        layers = layer_summary(reference_rows(cap, timbre))
        dims = dimension_rows(
            body.get("summary") or {}, gate.get("reference_spread") or {}, grid, notes, layers
        )
        voices, served_by = served.get(cap, ([], "none"))
        engines = sorted({v.get("engine") or "?" for v in voices})
        tiers = [status.tier_of(pol, v["program"], v["bank"], kit=v["kit"]) for v in voices]
        best_tier = min(tiers, default=(0, "unserved"))
        gate_over = sorted(
            {r["key"] for r in (body.get("gate") or {}).get("readings", []) if r.get("over")}
        )
        entries.append(
            {
                "capture": cap,
                "timbre": timbre,
                "voices": [v["slug"] for v in voices],
                "served_by": served_by,
                "engine": ",".join(engines) if voices else None,
                "group": ",".join(sorted({groups.get(e, "?") for e in engines}))
                if voices
                else None,
                "tier": best_tier[1],
                "tier_rank": best_tier[0],
                "gate": gate_path.exists(),
                "gate_over": gate_over,
                "distance": voice_distance(dims),
                "distance_rms": voice_rms(dims),
                "measured": sum(1 for d in dims if d["n"]),
                "censored_rows": sum(d["censored"] for d in dims),
                "velocity_layers": layers,
                "dimensions": dims,
            }
        )
    entries.sort(key=lambda e: -(e["distance"] or -1.0))
    manifest_path = out_dir / "manifest.json"
    return {
        "_": "Per-capture residual against its own reference. `floors` is abs_median over the "
        "dimension floor (measured reference spread where the gate records one, else the gate "
        "writer's fallback); `distance` is the median of a capture's floors, `distance_rms` "
        "their root mean square. Censored = reference "
        "grid rows minus rows that survived into the statistic.",
        "manifest": json.loads(manifest_path.read_text()) if manifest_path.exists() else {},
        "captures": entries,
        "not_run": missing,
        "no_gate": sorted(
            c for c in capture_ids() if not (REFERENCE_DIR / f"{c}_gate.json").exists()
        ),
    }


def _fmt(v: float | None, spec: str = ".2f") -> str:
    return "-" if v is None else format(v, spec)


def markdown(result: dict) -> str:
    lines = [
        "# Distance to oracle, per capture",
        "",
        f"Library: `{result['manifest'].get('lib')}` at `{result['manifest'].get('head', '')[:9]}`.",
        "",
        (
            "`dist` = median over measured dimensions of abs_median / floor (`rms` beside it). Top dimensions: "
            "name value unit (floors, floor source; censored/expected rows)."
        ),
        "",
    ]
    by_group: dict[str, list[dict]] = {}
    for e in result["captures"]:
        by_group.setdefault(e["group"] or "(no voice)", []).append(e)
    for group in sorted(by_group):
        lines += [
            f"## {group}",
            "",
            "| capture | voices | tier | dist | rms | gate over | censored | top dimensions |",
            "|---|---|---|---|---|---|---|---|",
        ]
        for e in by_group[group]:
            tops = []
            for d in e["dimensions"][:TOP_DIMENSIONS]:
                extra = f" ({_fmt(d.get('octaves'), '+.2f')} oct)" if "octaves" in d else ""
                if "layers" in d:
                    extra += f" (layers {d['layers']['independent']}/{d['layers']['velocities']})"
                tops.append(
                    f"{d['dimension']} {_fmt(d['abs_median'])} {d['unit']}{extra} "
                    f"[{_fmt(d['floors'], '.1f')}×, {d['floor_source']}; {d['censored']}/{d['expected']}]"
                )
            voices = ", ".join(e["voices"][:3]) + (" …" if len(e["voices"]) > 3 else "")
            lines.append(
                f"| {e['capture']} | {voices} | {e['tier']} | {_fmt(e['distance'])} | {_fmt(e['distance_rms'])} | "
                f"{', '.join(e['gate_over']) or '-'} | {e['censored_rows']} | {'; '.join(tops)} |"
            )
        lines.append("")
    if result["not_run"]:
        lines += ["## Not measured", "", ", ".join(result["not_run"]), ""]
    lines += ["## Captures with no gate file", "", ", ".join(result["no_gate"]) or "(none)", ""]
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="cmd", required=True)
    p_run = sub.add_parser("run", help="render every capture's grid and keep its compare JSON")
    p_run.add_argument("--out", required=True, help="directory the per-capture results go to")
    p_run.add_argument(
        "--lib", default=os.environ.get("SONARE_LIB_PATH", ""), help="libsonare to render with"
    )
    p_run.add_argument("--jobs", type=int, default=2)
    p_run.add_argument("--only", default="", help="comma-separated capture ids")
    p_tab = sub.add_parser("table", help="read the results back on one ruler")
    p_tab.add_argument("--out", required=True)
    p_tab.add_argument("--groups", default="", help="JSON file mapping engine -> group name")
    p_tab.add_argument("--json", default="", dest="json_out", help="write the table as JSON here")
    p_tab.add_argument("--md", default="", help="write the table as markdown here")
    args = parser.parse_args(argv)
    if args.cmd == "run":
        if not args.lib:
            parser.error("--lib or SONARE_LIB_PATH is required")
        only = {c for c in args.only.split(",") if c} or None
        return run(Path(args.out), args.lib, args.jobs, only)
    groups = json.loads(Path(args.groups).read_text()) if args.groups else {}
    result = table(Path(args.out), groups)
    if args.json_out:
        Path(args.json_out).write_text(json.dumps(result, indent=1) + "\n")
    text = markdown(result)
    if args.md:
        Path(args.md).write_text(text)
    else:
        print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
