"""Derive the accepted sizes and roles of every `struct_size`-led public C struct.

Writes ``tools/abi/struct-sizes.json`` and ``src/c_api/struct_sizes.inc``.

Roles come from ``include/sonare/*.h`` alone, read through the parity C extractor:

- ``const T*`` parameter: ``in``; a non-const ``T*`` parameter of anything but the
  struct's own ``_init`` / ``_init_sized``: ``out``; a ``sonare_free_*`` parameter:
  ``result``; a ``T`` or ``T*`` return: ``returned``.
- A by-value member of another struct: ``nested-by-value``.
- A pointer member: ``pointer-member-array`` when an integer count follows it, else
  ``pointer-member``; prefixed ``const-`` when the pointee is const and the
  container is itself read only from caller input.

Facts the headers cannot show are added from ``struct-roles-overrides.toml``. A
struct is growable when every role it has is input-side. Each struct's
``releases`` (tag -> size) and the fields at those sizes are persisted, append-only
data that ``--release <tag>`` extends; the current size is re-read from
``abi-layout.json`` on every run, so ``--check`` needs no tag.

Usage: python3 tools/abi/gen_struct_sizes.py [--check] [--release <tag>]
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LAYOUT = ROOT / "tools/abi/abi-layout.json"
DATA = ROOT / "tools/abi/struct-sizes.json"
INC = ROOT / "src/c_api/struct_sizes.inc"
OVERRIDES = ROOT / "tools/abi/struct-roles-overrides.toml"

# The readers accept S + k up to 4096 bytes, which needs every sizeof well below it.
MAX_SIZEOF = 2048
INPUT_ROLES = frozenset({"in", "const-pointer-member", "const-pointer-member-array"})
ROLES = frozenset(
    INPUT_ROLES
    | {"out", "result", "returned", "nested-by-value", "pointer-member", "pointer-member-array"}
)
_IDENT = re.compile(r"[A-Za-z_]\w*")
_COUNT_NAME = re.compile(r"^(count|length|len|size)$|.*_(count|length|len|size)$|^num_.+")
_INT_TYPES = {"int", "size_t", "uint32_t", "uint64_t", "int32_t", "int64_t", "unsigned"}


class GenerationError(Exception):
    pass


def _extract(root: Path):
    sys.path.insert(0, str(root / "tools/parity"))
    from extractors import c_api

    ex = c_api.extract(root)
    if ex.unparsed:
        raise GenerationError(f"C extractor left {ex.unparsed} declarations unparsed")
    return ex.records, ex.functions


def pointee(ctype: str) -> tuple[str, int, bool]:
    """(type name, pointer depth, pointee const) of a C type spelling."""
    depth = ctype.count("*")
    head = ctype.split("*", 1)[0]
    words = [w for w in _IDENT.findall(head) if w not in ("const", "struct", "volatile")]
    return (words[-1] if words else ""), depth, "const" in head.split()


def _is_count(ctype: str, name: str) -> bool:
    return (
        "*" not in ctype
        and ctype.replace("const", "").strip() in _INT_TYPES
        and bool(_COUNT_NAME.match(name))
    )


def derive_roles(records, functions) -> dict[str, set[str]]:
    """Roles of every record the headers declare, keyed by struct name."""
    names = {r.raw_name for r in records}
    roles: dict[str, set[str]] = {n: set() for n in names}
    # (pointee, container, is_array) for each const pointer member.
    const_members: list[tuple[str, str, bool]] = []
    for fn in functions:
        ret, ret_depth, _ = pointee(fn.returns)
        if ret in names and ret_depth <= 1:
            roles[ret].add("returned")
        for p in fn.params:
            t, depth, const = pointee(p.type)
            if t not in names or depth == 0:
                continue
            if fn.raw_name.startswith("sonare_free_"):
                roles[t].add("result")
            elif const and depth == 1:
                roles[t].add("in")
            elif fn.raw_name.endswith(("_init", "_init_sized")) and depth == 1:
                continue
            else:
                roles[t].add("out")
    for rec in records:
        fields = rec.fields
        for i, f in enumerate(fields):
            if f.type.endswith("(*)()"):
                continue
            t, depth, const = pointee(f.type.removesuffix("[]"))
            if t not in names:
                continue
            if depth == 0:
                roles[t].add("nested-by-value")
                continue
            nxt = fields[i + 1] if i + 1 < len(fields) else None
            is_array = nxt is not None and _is_count(nxt.type, nxt.raw_name)
            if const and depth == 1:
                const_members.append((t, rec.raw_name, is_array))
            else:
                roles[t].add("pointer-member-array" if is_array else "pointer-member")
    # A const member is input only while its container is; iterate to the fixed point.
    while True:
        changed = False
        for t, container, is_array in const_members:
            kind = "pointer-member-array" if is_array else "pointer-member"
            input_side = _input_only(roles[container])
            want, drop = (f"const-{kind}", kind) if input_side else (kind, f"const-{kind}")
            if want not in roles[t] or drop in roles[t]:
                roles[t].discard(drop)
                roles[t].add(want)
                changed = True
        if not changed:
            return roles


def _input_only(roles: set[str]) -> bool:
    return all(r in INPUT_ROLES for r in roles)


def load_overrides(path: Path = OVERRIDES) -> dict[str, dict]:
    if not path.exists():
        return {}
    data = tomllib.loads(path.read_text(encoding="utf-8"))
    for name, entry in data.items():
        if not str(entry.get("reason", "")).strip():
            raise GenerationError(f"{path.name}: [{name}] carries no reason")
        unknown = set(entry.get("roles", [])) - ROLES
        if unknown:
            raise GenerationError(f"{path.name}: [{name}] names unknown roles {sorted(unknown)}")
    return data


def init_names(functions, names: set[str]) -> dict[str, str]:
    """The ``sonare_*_init`` taking exactly one ``T*``, per struct."""
    out: dict[str, str] = {}
    for fn in functions:
        if not fn.raw_name.endswith("_init") or len(fn.params) != 1:
            continue
        t, depth, const = pointee(fn.params[0].type)
        if t in names and depth == 1 and not const:
            out[t] = fn.raw_name
    return out


def _fields(layout_entry: dict) -> list[dict]:
    return [
        {"name": f["name"], "offset": f["offset"], "size": f["size"]}
        for f in layout_entry["fields"]
    ]


def _leads_with_struct_size(entry: dict) -> bool:
    return bool(entry["fields"]) and entry["fields"][0]["name"] == "struct_size"


def build(
    layout: dict,
    persisted: dict,
    roles: dict[str, set[str]],
    inits: dict[str, str],
    overrides: dict[str, dict],
) -> dict:
    """The struct-sizes document: persisted releases kept, current size re-read."""
    old_structs = persisted.get("structs", {})
    structs: dict[str, dict] = {}
    errors: list[str] = []
    for name in sorted(n for n, e in layout.items() if _leads_with_struct_size(e)):
        entry = layout[name]
        size = entry["size"]
        if size > MAX_SIZEOF:
            errors.append(f"{name}: sizeof {size} exceeds {MAX_SIZEOF}")
        old = old_structs.get(name, {})
        releases = dict(old.get("releases", {}))
        fields = {k: v for k, v in old.get("fields", {}).items() if int(k) in releases.values()}
        current = _fields(entry)
        if str(size) in fields and fields[str(size)] != current:
            errors.append(f"{name}: layout at released size {size} changed")
        fields[str(size)] = current
        struct_roles = set(roles.get(name, set()))
        struct_roles |= set(overrides.get(name, {}).get("roles", []))
        sizes = sorted(set(releases.values()) | {size})
        growable = bool(struct_roles) and _input_only(struct_roles)
        if len(sizes) > 1 and not growable:
            errors.append(
                f"{name}: grew {sizes} but has non-input roles {sorted(struct_roles - INPUT_ROLES)}"
            )
        structs[name] = {
            "init": inits.get(name),
            "roles": sorted(struct_roles),
            "growable": growable,
            "released_sizes": sizes,
            "releases": dict(sorted(releases.items())),
            "fields": {k: fields[k] for k in sorted(fields, key=int)},
        }
    unknown = sorted(set(overrides) - set(structs))
    if unknown:
        errors.append(f"overrides name structs that are not struct_size-led: {unknown}")
    if errors:
        raise GenerationError("; ".join(errors))
    return {
        "generated_by": "tools/abi/gen_struct_sizes.py",
        "max_sizeof": MAX_SIZEOF,
        "releases": persisted.get("releases", []),
        "structs": structs,
    }


def add_release(persisted: dict, tag: str, tag_layout: dict) -> dict:
    """Append ``tag``'s sizes and fields; an already-recorded tag must agree."""
    structs = persisted.setdefault("structs", {})
    for name, entry in tag_layout.items():
        if not _leads_with_struct_size(entry):
            continue
        row = structs.setdefault(name, {"releases": {}, "fields": {}})
        row.setdefault("releases", {})
        row.setdefault("fields", {})
        size = entry["size"]
        recorded = row["releases"].get(tag)
        if recorded is not None and recorded != size:
            raise GenerationError(f"{name}: {tag} already recorded at {recorded}, not {size}")
        prior = row["fields"].get(str(size))
        if prior is not None and prior != _fields(entry):
            raise GenerationError(f"{name}: {tag} fields at size {size} disagree with the record")
        row["releases"][tag] = size
        row["fields"][str(size)] = _fields(entry)
    if tag not in persisted.setdefault("releases", []):
        persisted["releases"].append(tag)
    return persisted


def header_guards(root: Path) -> dict[str, str]:
    """The preprocessor condition each public struct is declared under, if any.

    Include guards and ``__cplusplus`` blocks are not conditions on the declaration.
    """
    guards: dict[str, str] = {}
    for header in sorted((root / "include/sonare").glob("*.h")):
        stack: list[str] = []
        for line in header.read_text(encoding="utf-8").splitlines():
            text = line.strip()
            if re.match(r"#\s*if", text):
                stack.append(text)
            elif re.match(r"#\s*endif", text):
                stack.pop()
            elif re.match(r"#\s*(else|elif)", text):
                stack[-1] += " #else"
            elif m := re.match(r"\}\s*(Sonare\w+)\s*;", text):
                conds = [
                    c
                    for c in stack
                    if "__cplusplus" not in c and not re.match(r"#\s*ifndef\s+SONARE_\w+_H\b", c)
                ]
                if any("#else" in c for c in conds):
                    raise GenerationError(f"{header.name}: {m.group(1)} sits in an #else branch")
                if conds:
                    guards[m.group(1)] = " && ".join(
                        re.sub(
                            r"^#\s*ifndef\s+(\w+)$",
                            r"!defined(\1)",
                            re.sub(
                                r"^#\s*ifdef\s+(\w+)$", r"defined(\1)", re.sub(r"^#\s*if\s+", "", c)
                            ),
                        )
                        for c in conds
                    )
    return guards


def render_inc(data: dict, guards: dict[str, str] | None = None) -> str:
    out = [
        "// Generated by tools/abi/gen_struct_sizes.py from tools/abi/struct-sizes.json; do not edit.",
        "// Included by struct_extent.h after the public headers, <cstddef> and <cstdint>.",
        "",
        "// Released sizes are measured on the 64-bit layout. A target of another pointer width has",
        "// no caller built against an earlier header, so only its own sizeof is released there.",
        "#if UINTPTR_MAX == UINT64_MAX",
        "#define SONARE_RELEASED_SIZES(T, ...) {__VA_ARGS__}",
        "#else",
        "#define SONARE_RELEASED_SIZES(T, ...) {static_cast<uint32_t>(sizeof(T))}",
        "#endif",
        "",
        "template <class T>",
        "struct StructTraits;",
    ]
    for name, row in data["structs"].items():
        sizes = ", ".join(str(s) for s in row["released_sizes"])
        init = row["init"] or "struct_size"
        if row["init"] is None:
            defaults = (
                f"  static void init_defaults({name}* p) noexcept {{\n"
                f"    p->struct_size = static_cast<uint32_t>(sizeof({name}));\n"
                "  }"
            )
        else:
            defaults = f"  static void init_defaults({name}* p) noexcept;"
        guard = (guards or {}).get(name)
        out += [
            "",
            *([f"#if {guard}"] if guard else []),
            "template <>",
            f"struct StructTraits<{name}> {{",
            f'  static constexpr const char* kName = "{name}";',
            f'  static constexpr const char* kInitName = "{init}";',
            f"  static constexpr uint32_t kReleased[] = SONARE_RELEASED_SIZES({name}, {sizes});",
            "  static constexpr size_t kReleasedCount = sizeof(kReleased) / sizeof(kReleased[0]);",
            f"  static constexpr bool kGrowable = {'true' if row['growable'] else 'false'};",
            defaults,
            "};",
            *(["#endif"] if guard else []),
        ]
    out += ["", "#undef SONARE_RELEASED_SIZES"]
    return "\n".join(out) + "\n"


def _dump(data: dict) -> str:
    return json.dumps(data, indent=2) + "\n"


def generate(root: Path, persisted: dict) -> tuple[str, str]:
    records, functions = _extract(root)
    layout = json.loads((root / "tools/abi/abi-layout.json").read_text(encoding="utf-8"))
    names = {r.raw_name for r in records}
    data = build(
        layout,
        persisted,
        derive_roles(records, functions),
        init_names(functions, names),
        load_overrides(root / "tools/abi/struct-roles-overrides.toml"),
    )
    return _dump(data), render_inc(data, header_guards(root))


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true", help="fail on drift, write nothing")
    parser.add_argument("--release", metavar="TAG", help="append TAG's sizes from its layout")
    args = parser.parse_args(argv)
    persisted = json.loads(DATA.read_text(encoding="utf-8")) if DATA.exists() else {}
    try:
        if args.release:
            if args.check:
                parser.error("--release writes; it cannot be combined with --check")
            tag_layout = json.loads(
                subprocess.run(
                    ["git", "show", f"{args.release}:tools/abi/abi-layout.json"],
                    cwd=ROOT,
                    check=True,
                    capture_output=True,
                    text=True,
                ).stdout
            )
            persisted = add_release(persisted, args.release, tag_layout)
        text, inc = generate(ROOT, persisted)
    except GenerationError as error:
        print(f"struct sizes: {error}", file=sys.stderr)
        return 1
    data = json.loads(text)
    grown = [n for n, r in data["structs"].items() if len(r["released_sizes"]) > 1]
    growable = sum(r["growable"] for r in data["structs"].values())
    summary = (
        f"struct sizes: {len(data['structs'])} structs, {growable} growable, "
        f"grown since a release: {', '.join(grown) or 'none'}"
    )
    if args.check:
        stale = [
            str(path.relative_to(ROOT))
            for path, want in ((DATA, text), (INC, inc))
            if not path.exists() or path.read_text(encoding="utf-8") != want
        ]
        print(summary)
        if stale:
            print(
                f"struct sizes: stale {', '.join(stale)}; run python3 tools/abi/gen_struct_sizes.py",
                file=sys.stderr,
            )
            return 1
        return 0
    DATA.write_text(text, encoding="utf-8")
    INC.write_text(inc, encoding="utf-8")
    print(summary)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
