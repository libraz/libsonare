"""Fail when a growable C struct is read anywhere but through the struct_extent helpers.

A growable struct (``tools/abi/struct-sizes.json``) can arrive at any released size,
so its bytes may only be read by ``read_struct``, ``read_struct_or_default``,
``read_struct_array`` or ``try_read_struct``, which return a normalized value.

In ``src/c_api``, the library side:

- a growable ``T`` spelled as a pointer or reference anywhere but a public entry's
  own parameter list and the ``init_defaults`` / ``_init`` / ``_init_sized`` definitions;
- a public entry whose growable parameter is not the first argument of a helper call
  in its body, or whose parameter is a struct reaching a growable one through its
  members while its body calls no helper.

In ``src/c_api``, ``src/wasm`` and ``bindings/node/src/addon``:

- a ``struct_size`` comparison, or a call to a retired size check, outside the helpers
  (the WASM and Node trees may compare against ``sizeof`` of a struct that is not
  growable, which the library filled);
- ``&sonare_*_init`` taken as a function pointer (WASM and Node trees).

The WASM and Node trees build the structs they pass at their own ``sizeof``, so a
pointer to one there is a caller's, not a read of foreign memory.

Headers are read through the parity C extractor. ``struct_extent.h`` and
``struct_sizes.inc`` are the helpers themselves and are not scanned.

Usage: python3 tools/abi/check_struct_extent.py
"""

from __future__ import annotations

import json
import re
import sys
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TREES = ("src/c_api", "src/wasm", "bindings/node/src/addon")
OUTPUT_TREES = ("src/wasm", "bindings/node/src/addon")
SUFFIXES = {".h", ".hpp", ".cpp", ".cc", ".inc"}
EXCLUDED = {"src/c_api/struct_extent.h", "src/c_api/struct_sizes.inc"}
HELPERS = ("read_struct", "read_struct_or_default", "read_struct_array", "try_read_struct")
RETIRED = ("require_struct_size", "struct_size_accepted", "require_header", "check_header")
_NOT_FUNCTIONS = {
    "if", "for", "while", "switch", "catch", "return", "sizeof", "alignof", "decltype",
    "static_assert", "noexcept", "throw", "defined",
}  # fmt: skip
_QUALIFIERS = ("const", "noexcept", "override", "final", "mutable")
_COMPARE = {"==", "!=", "<", ">", "<=", ">="}
_TOKEN = re.compile(r"\w+|->|<<=|>>=|<=|>=|==|!=|<<|>>|&&|\|\||::|\S")
_DEFINE = re.compile(r"^[ \t]*#[ \t]*define\b(?:[^\n]*\\\n)*[^\n]*", re.MULTILINE)


@dataclass(frozen=True)
class Finding:
    path: str
    line: int
    message: str

    def __str__(self) -> str:
        return f"{self.path}:{self.line}: {self.message}"


@dataclass(frozen=True)
class FunctionDef:
    name: str
    params: tuple[int, int]  # offsets of '(' and ')'
    body: tuple[int, int]  # offsets of '{' and '}'


def strip_code(text: str) -> str:
    """Blank comments, string and character literals and ``#define`` bodies, keeping offsets."""
    out = list(text)
    i, n = 0, len(text)

    def blank(a: int, b: int) -> None:
        for k in range(a, b):
            if out[k] != "\n":
                out[k] = " "

    while i < n:
        c = text[i]
        if text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            blank(i, j)
            i = j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            blank(i, j)
            i = j
        elif c == "R" and i + 1 < n and text[i + 1] == '"' and not _word(text, i - 1):
            open_ = text.find("(", i + 2)
            delim = text[i + 2 : open_]
            j = text.find(f'){delim}"', open_)
            j = n if j < 0 else j + len(delim) + 2
            blank(i + 1, j)
            i = j
        elif c in "\"'" and not (c == "'" and _word(text, i - 1)):
            j = i + 1
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            blank(i + 1, min(j, n))
            i = j + 1
        else:
            i += 1
    stripped = "".join(out)
    return _DEFINE.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), stripped)


def _word(text: str, i: int) -> bool:
    return 0 <= i < len(text) and (text[i].isalnum() or text[i] == "_")


def _match_back(text: str, close: int, open_ch: str, close_ch: str) -> int:
    depth = 0
    for k in range(close, -1, -1):
        if text[k] == close_ch:
            depth += 1
        elif text[k] == open_ch:
            depth -= 1
            if depth == 0:
                return k
    return -1


def _match_forward(text: str, open_: int, open_ch: str, close_ch: str) -> int:
    depth = 0
    for k in range(open_, len(text)):
        if text[k] == open_ch:
            depth += 1
        elif text[k] == close_ch:
            depth -= 1
            if depth == 0:
                return k
    return len(text) - 1


def function_defs(code: str) -> list[FunctionDef]:
    """Function definitions in stripped code; lambdas, control blocks and macros excluded."""
    defs = []
    for m in re.finditer(r"\{", code):
        k = m.start() - 1
        while True:
            while k >= 0 and code[k].isspace():
                k -= 1
            word = re.search(r"(\w+)$", code[: k + 1])
            if word and word.group(1) in _QUALIFIERS:
                k = word.start() - 1
                continue
            break
        if k < 0 or code[k] != ")":
            continue
        open_ = _match_back(code, k, "(", ")")
        if open_ < 0:
            continue
        j = open_ - 1
        while j >= 0 and code[j].isspace():
            j -= 1
        if j >= 0 and code[j] == ")":  # a parenthesized name: void (sonare_x)(...)
            inner = _match_back(code, j, "(", ")")
            name_text = code[inner + 1 : j]
        else:
            name_text = code[: j + 1]
        name = re.search(r"(\w+)\s*$", name_text)
        if name is None:
            continue
        ident = name.group(1)
        if ident in _NOT_FUNCTIONS or ident.isupper() or ident[0].isdigit():
            continue
        close = _match_forward(code, m.start(), "{", "}")
        defs.append(FunctionDef(ident, (open_, k), (m.start(), close)))
    return defs


def _innermost(defs: list[FunctionDef], pos: int) -> tuple[FunctionDef | None, str]:
    """The innermost definition holding ``pos`` and whether it is in its params or body."""
    best: tuple[FunctionDef | None, str] = (None, "")
    width = None
    for d in defs:
        for part, (a, b) in (("params", d.params), ("body", d.body)):
            if a <= pos <= b and (width is None or b - a < width):
                best, width = (d, part), b - a
    return best


def _is_init(name: str) -> bool:
    return name == "init_defaults" or name.endswith(("_init", "_init_sized"))


def _helper_args(body: str) -> list[str]:
    """The first argument text of every helper call in ``body``."""
    out = []
    for m in re.finditer(r"\b(" + "|".join(HELPERS) + r")\s*(?:<[^<>()]*>)?\s*\(", body):
        start = m.end()
        depth, k = 1, start
        while k < len(body) and depth:
            if body[k] in "([":
                depth += 1
            elif body[k] in ")]":
                depth -= 1
            elif body[k] == "," and depth == 1:
                break
            k += 1
        out.append(body[start:k])
    return out


# A feature-off stub hands its arguments to this without reading them.
UNREAD_SINKS = ("refuse_not_compiled_in", "refuse_not_compiled_in_handle")


def _call_args(body: str, open_paren: int) -> list[str]:
    """The top-level argument texts of the call whose '(' sits at ``open_paren``."""
    args, depth, start = [], 0, open_paren + 1
    for k in range(open_paren, len(body)):
        ch = body[k]
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
            if depth == 0:
                args.append(body[start:k].strip())
                return args
        elif ch == "," and depth == 1:
            args.append(body[start:k].strip())
            start = k + 1
    return args


def _handed_on_unread(body: str, pname: str, entries: set[str]) -> bool:
    """Whether ``pname`` appears only as a whole argument to an entry or an unread sink."""
    uses = [m.start() for m in re.finditer(rf"\b{re.escape(pname)}\b", body)]
    if not uses:
        return False
    covered: set[int] = set()
    for m in re.finditer(r"\b(\w+)\s*(?:<[^<>()]*>)?\s*\(", body):
        if m.group(1) not in entries and m.group(1) not in UNREAD_SINKS:
            continue
        open_paren = m.end() - 1
        if pname not in _call_args(body, open_paren):
            continue
        for pos in uses:
            if open_paren < pos < _match_forward(body, open_paren, "(", ")"):
                covered.add(pos)
    return covered == set(uses)


def _param_name(params: str, pos: int) -> str:
    """The identifier of the parameter segment of ``params`` containing offset ``pos``."""
    start = params.rfind(",", 0, pos) + 1
    end = params.find(",", pos)
    segment = params[start : len(params) if end < 0 else end]
    segment = segment.split("=")[0]
    found = re.findall(r"\w+", segment)
    return found[-1] if found else ""


def _line(text: str, pos: int) -> int:
    return text.count("\n", 0, pos) + 1


def _compare_findings(code: str, path: str, growable: set[str], output_tree: bool) -> list[Finding]:
    tokens = [(m.group(0), m.start()) for m in _TOKEN.finditer(code)]
    out = []
    for i, (tok, pos) in enumerate(tokens):
        if tok != "struct_size":
            continue
        after = tokens[i + 1][0] if i + 1 < len(tokens) else ""
        j = i - 1
        # Walk back over the member chain (a.b->c[i].struct_size) to the operator before it.
        while j >= 0 and tokens[j][0] in (".", "->"):
            j -= 1
            if j >= 0 and tokens[j][0] == "]":
                depth = 0
                while j >= 0:
                    depth += {"]": 1, "[": -1}.get(tokens[j][0], 0)
                    j -= 1
                    if depth == 0:
                        break
            if j >= 0 and re.match(r"\w+$", tokens[j][0]):
                j -= 1
        before = tokens[j][0] if j >= 0 else ""
        if after not in _COMPARE and before not in _COMPARE:
            continue
        if output_tree:
            line_start = code.rfind("\n", 0, pos) + 1
            stmt_end = code.find(";", pos)
            stmt_end = code.find("{", pos) if stmt_end < 0 else stmt_end
            stmt = code[line_start : stmt_end if stmt_end >= 0 else len(code)]
            sized = re.findall(r"sizeof\s*\(\s*(\w+)\s*\)", stmt)
            if sized and not set(sized) & growable:
                continue
        out.append(Finding(path, _line(code, pos), "struct_size compared outside the helpers"))
    return out


def scan_text(
    path: str,
    text: str,
    growable: set[str],
    containers: set[str],
    entries: set[str],
    *,
    output_tree: bool = False,
) -> list[Finding]:
    """Findings for one source file."""
    code = strip_code(text)
    defs = function_defs(code)
    findings: list[Finding] = []
    types = "|".join(sorted(growable | containers, key=len, reverse=True))
    if types and not output_tree:
        spelled = re.compile(r"\b(" + types + r")\b\s*(?:const\b\s*)?([*&]+)")
        for m in spelled.finditer(code):
            t = m.group(1)
            owner, part = _innermost(defs, m.start())
            if owner is not None and _is_init(owner.name):
                continue
            if owner is not None and part == "params" and owner.name in entries:
                body = code[owner.body[0] : owner.body[1]]
                args = _helper_args(body)
                params = code[owner.params[0] + 1 : owner.params[1]]
                pname = _param_name(params, m.start() - owner.params[0] - 1)
                if t in growable:
                    ok = any(re.search(rf"\b{re.escape(pname)}\b", a) for a in args)
                    ok = ok or _handed_on_unread(body, pname, entries)
                    what = f"{owner.name}: parameter {pname} is not read through a helper"
                else:
                    ok = bool(args)
                    what = (
                        f"{owner.name}: {t} {pname} reaches a growable struct; no helper reads it"
                    )
                if not ok:
                    findings.append(Finding(path, _line(code, m.start()), what))
                continue
            if t in containers:
                continue
            findings.append(
                Finding(path, _line(code, m.start()), f"{t}{m.group(2)} outside a helper")
            )
    findings += _compare_findings(code, path, growable, output_tree)
    for m in re.finditer(r"\b(" + "|".join(RETIRED) + r")\s*\(", code):
        findings.append(Finding(path, _line(code, m.start()), f"retired size check {m.group(1)}"))
    if output_tree:
        for m in re.finditer(r"&\s*(sonare_\w+_init)\b", code):
            findings.append(
                Finding(path, _line(code, m.start()), f"{m.group(1)} taken as a function pointer")
            )
    return sorted(findings, key=lambda f: (f.path, f.line, f.message))


def containers_of(records, growable: set[str]) -> set[str]:
    """Structs that reach a growable struct through members, transitively."""
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from gen_struct_sizes import pointee

    reach = set(growable)
    while True:
        grown = {
            r.raw_name
            for r in records
            if r.raw_name not in reach
            and any(pointee(f.type.removesuffix("[]"))[0] in reach for f in r.fields)
        }
        if not grown:
            return reach - growable
        reach |= grown


def main() -> int:
    sys.path.insert(0, str(ROOT / "tools/parity"))
    from extractors import c_api

    data = json.loads((ROOT / "tools/abi/struct-sizes.json").read_text(encoding="utf-8"))
    growable = {n for n, r in data["structs"].items() if r["growable"]}
    ex = c_api.extract(ROOT)
    entries = {f.raw_name for f in ex.functions}
    containers = containers_of(ex.records, growable)
    if not growable or not entries:
        print("struct extent: no growable struct or entry read; nothing checked", file=sys.stderr)
        return 1
    files = sorted(
        p
        for tree in TREES
        for p in (ROOT / tree).rglob("*")
        if p.suffix in SUFFIXES and str(p.relative_to(ROOT)) not in EXCLUDED
    )
    if not files:
        print("struct extent: no source file scanned", file=sys.stderr)
        return 1
    findings: list[Finding] = []
    for p in files:
        rel = str(p.relative_to(ROOT))
        findings += scan_text(
            rel,
            p.read_text(encoding="utf-8"),
            growable,
            containers,
            entries,
            output_tree=rel.startswith(OUTPUT_TREES),
        )
    for f in findings:
        print(f"  {f}")
    print(
        f"struct extent: {len(files)} files, {len(growable)} growable structs, "
        f"{len(containers)} containers, {len(findings)} findings"
    )
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
