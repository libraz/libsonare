"""Write the C function names a release shipped, read from its surface snapshot.

The list is fixed once written: it is what ``check_c_exports.py --baseline`` holds
every later library to, so a release's exports can never silently disappear.

Usage: python3 tools/abi/gen_exports_baseline.py [--tag v2.0.0]
Writes tools/abi/exports-<tag>.txt.
"""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SNAPSHOT = "tools/api/surface-snapshot-c.txt"


def function_names(snapshot: str) -> list[str]:
    """Names of the ``<name> function ...`` rows of a C surface snapshot."""
    names = set()
    for line in snapshot.splitlines():
        fields = line.split(" ", 2)
        if len(fields) >= 2 and fields[1] == "function" and fields[0].startswith("sonare_"):
            names.add(fields[0])
    return sorted(names)


def render(tag: str, names: list[str]) -> str:
    header = f"# C functions exported by {tag}, from {SNAPSHOT} at that tag. Do not edit.\n"
    return header + "".join(f"{n}\n" for n in names)


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--tag", default="v2.0.0")
    args = parser.parse_args(argv)
    snapshot = subprocess.run(
        ["git", "show", f"{args.tag}:{SNAPSHOT}"],
        cwd=ROOT,
        check=True,
        capture_output=True,
        text=True,
    ).stdout
    names = function_names(snapshot)
    if not names:
        print(f"exports baseline: {args.tag}:{SNAPSHOT} holds no function rows", file=sys.stderr)
        return 1
    out = ROOT / f"tools/abi/exports-{args.tag}.txt"
    out.write_text(render(args.tag, names), encoding="utf-8")
    print(f"exports baseline: {len(names)} functions -> {out.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
