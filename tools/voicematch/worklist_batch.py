"""Run an explicit subset through refit's existing holdout and gate checks."""

from __future__ import annotations

import json
import os
import re
import subprocess
import sys
from contextlib import contextmanager, suppress
from pathlib import Path

import refit
from _repo import shared_library_file


def command(rows: list[dict]) -> list[str]:
    # An empty --only selects the entire bank. Never emit it, even for a preview.
    if not rows or any(
        row["action"] != "refit" or not re.fullmatch(r"p[0-9]{3}-[a-z0-9-]+", row["slug"])
        for row in rows
    ):
        raise ValueError("expected a nonempty selection of GM refit targets")
    return [
        "uv",
        "run",
        "--locked",
        "--project",
        "bindings/python",
        "python",
        "tools/voicematch/refit.py",
        "run",
        "--lib",
        str(shared_library_file(Path("build-autofit"))),
        "--banks",
        "capitals",
        "--only",
        ",".join(row["slug"] for row in rows),
    ]


def _verdict(path: Path, slug: str) -> dict:
    try:
        result = json.loads(path.read_text())
    except (OSError, ValueError):
        return {}
    return result if isinstance(result, dict) and result.get("slug") == slug else {}


def pending_reason(path: Path, slug: str) -> str:
    if not path.exists():
        return "fit in progress or interrupted. Check the run before resuming"
    result = _verdict(path, slug)
    if result.get("decision") not in ("adopt", "kept", "trade", "stopped"):
        return "incomplete or mismatched saved verdict. Inspect the scratch directory"
    return f"saved {result['decision']} — {result.get('why') or 'inspect refit.py report'}"


def unfinished(rows: list[dict], root: Path) -> list[str]:
    """The driver can exit zero after individual failures or a changed plan."""
    return [
        slug
        for slug in (row["slug"] for row in rows)
        if _verdict(root / slug / "verdict.json", slug).get("decision")
        not in ("adopt", "kept", "trade")
    ]


@contextmanager
def reserve(rows: list[dict], root: Path):
    """Claim the driver's output directories atomically before launching any work."""
    claimed = []
    try:
        for row in rows:
            directory = root / row["slug"]
            directory.mkdir(parents=True, exist_ok=False)
            claimed.append(directory)
        yield
    finally:
        # Leave all recorded work intact, including interrupted runs.
        for directory in claimed:
            with suppress(OSError):
                directory.rmdir()


def run(rows: list[dict]) -> int:
    if not rows:
        print("No eligible GM voices selected.")
        return 0
    args = command(rows)
    root = refit.run_root(refit.objective_digest()).resolve()
    env = dict(os.environ, SONARE_VOICEMATCH_ROOT=str(refit.CORPUS_ROOT.resolve()))
    try:
        with reserve(rows, root):
            result = subprocess.run(args, check=False, cwd=refit.REPO_ROOT, env=env)
    except FileExistsError as exc:
        print(f"Already reserved or fitted: {exc.filename}. Refresh the worklist.", file=sys.stderr)
        return 1
    missing = unfinished(rows, root)
    if missing:
        print(f"No completed verdict for {', '.join(missing)}", file=sys.stderr)
    return result.returncode or int(bool(missing))
