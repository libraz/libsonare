"""Build hook: bundle the shared JSON schemas into the wheel.

The schemas live at ``<repo>/schemas`` in a checkout and at ``schemas/`` inside an
sdist (see the sdist force-include), so the wheel takes whichever exists.
"""

from __future__ import annotations

import tomllib
from pathlib import Path

from hatchling.builders.hooks.plugin.interface import BuildHookInterface


def _schema_names(root: Path) -> list[str]:
    """Schema file names, taken from the sdist force-include table (the single list)."""
    data = tomllib.loads((root / "pyproject.toml").read_text(encoding="utf-8"))
    table = data["tool"]["hatch"]["build"]["targets"]["sdist"]["force-include"]
    return [Path(source).name for source in table]


class SchemaBundleHook(BuildHookInterface):
    def initialize(self, version: str, build_data: dict) -> None:
        if self.target_name != "wheel":
            return
        root = Path(self.root)
        for name in _schema_names(root):
            for base in (root / "schemas", root.parent.parent / "schemas"):
                source = base / name
                if source.is_file():
                    build_data["force_include"][str(source)] = f"libsonare/schemas/{name}"
                    break
            else:
                raise FileNotFoundError(f"schema not found for the wheel: {name}")
