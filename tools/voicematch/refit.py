"""Refit the bank's voices under the current objective, and decide each adoption by the gate.

A fit's own loss cannot decide whether its values should ship: a search can
lower the weighted objective by selling a dimension the gate holds. So each
voice runs the same four steps, recorded under `<scratch>/refit/<objective>/`:

    pre       profile.py compare --gate --json with the shipped values
    fit       autofit.py --spec auto --program-only --dry-run --out, against the
              capture's corpus, training on alternate notes and three velocities
              and holding the other notes out
    post      the same compare with the fit's overrides applied
    verdict   adopt only when values moved, the held-out notes improved, no note
              rings past its scored window longer than shipped or reference (`tail_check`),
              no dimension the objective could not weigh worsened past its floor,
              no gated statistic newly exceeds its bound and the summed excess over the
              bounds did not grow

`plan` lists the voices, `run` executes the steps (resuming wherever a step's
file already exists), `report` prints the verdicts, and `adopt` writes the
adopted values into the program tables and records every finished fit in
`fits.json`. A fit that improves the held-out notes while newly exceeding a
bound, or moving a field the gate cannot judge (`_held`), is a trade, and
`resolve` settles it, with those fields at their shipped values, by the furthest
point along the search the gate accepts, refitting once with the broken
dimensions weighed up when no point is.

Each voice is judged by every gate its patch reaches: a capital by the gates of
every capture resolving to its patch, a kit note by every kit gate, and readings
are keyed `<capture>:<dimension>` in both. The tuning layer applies a patch's
overrides after the tables have copied it, so every override on a patch is
repeated on each gate patch that inherits the field.

`pre` is the state before the first adoption that reached the voice, not the
tables at measurement time: each knob of an existing fit is pinned to its start,
and every gate patch is put back to its values before the trailing run of refit
commits on it that recorded a unit in the voice's struct-copy chain, read from
the git history of `bank-versions.json` and `fits.json`. `pre.json` records each
pin and its source. An adoption is judged against what ships, so `pre` is a valid
judge only while those pins equal the shipped values; otherwise the route is a
fresh refit from the shipped start. `rejudge` re-measures pre, post and the verdict of given
slugs over their existing fits.

Variations derive from their capital's patch at table-build time, so `--banks
capitals` (the default) refits capitals and a later `--banks variations` pass
starts from what was adopted, and `--banks kits` fits each drum note of a kit
against its machine captures. A patch shared by several voices is fitted once,
against the first voice's capture.
"""

from __future__ import annotations

import argparse
import functools
import json
import math
import os
import re
import subprocess
import sys
import tempfile
import time
from collections.abc import Iterable, Iterator
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
from types import SimpleNamespace

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

import bank
import boundary
import fits as fits_mod
import gate_audit
import harness_lock
import policy
from _repo import REPO_ROOT
from autofit_resolve import CaptureSpec, noise_led_tnr, open_corpus
from autofit_weight_flags import _WEIGHT_FLAGS_1, _WEIGHT_FLAGS_2
from build_lib import _cached_option, library_path
from capture import CORPUS_ROOT, model_rig
from catalogue import dump_catalogue
from knobs import (
    check_base_overrides,
    format_value,
    load_base_overrides,
    load_spec,
    load_spec_weights,
    load_start_overrides,
    merge_overrides,
    parse_overrides,
    reach_pattern_for,
    unjudged_reach,
)
from loop_record import committed_note_groups, committed_term_cells
from loss_weights import (
    GATE_OWN_TERMS,
    PERCUSSION_GATE_OWN_TERMS,
    contrast_flags,
    skip_line,
    unmeasurable_terms,
)
from metrics_floor import BODY_FLOOR_MARGIN_DB, FLOOR_GUARD_S, MIN_FLOOR_S
from metrics_signal import _db, _rms_envelope, to_mono
from objective import objective_digest
from profile_gate import dimension_floor
from profile_measure import DECAY_RANGE_DB, decay_origin_index, usable_decay_end
from render_rows import render_rate
from toneclass import PERCUSSION_WEIGHTS, default_weights
from wavio import read_wav
from writeback import (
    _STRUCT_COPY,
    PROGRAM_TABLE_FILES,
    _key_path,
    integer_field,
    patch_field_assignments,
    struct_copies,
    switch_field,
    write_drum_fields,
    write_family_fields,
    write_patch_fields,
)

HERE = Path(__file__).resolve().parent
STATUS = REPO_ROOT / "tools" / "voice-status.json"
CAPTURE_DIR = HERE / "capture"
REFERENCE_DIR = HERE / "reference"
#: The bank's p90 of a dimension's |median| in floors, written by `floor_units.py`.
FLOOR_UNITS_PATH = HERE / "floor-units.json"
PYTHON = [sys.executable]

#: The autofit harness digest at this refit's start; every child it spawns must still match.
_PIN: str | None = None
#: Why the run stopped fitting, once the harness moved under it; sticky for later voices.
_STOPPED: str | None = None


class HarnessMoved(RuntimeError):
    """The harness on disk is no longer the version this refit started with."""


def _check_pin() -> None:
    """Refuse to spawn a child on a harness that changed since this refit started."""
    global _STOPPED
    if _PIN is None:
        return
    if _STOPPED is None:
        now = harness_lock.digest(("autofit",))
        if now != _PIN:
            _STOPPED = (
                f"the harness changed on disk since this refit started ({_PIN} -> {now}); "
                "restart it"
            )
    if _STOPPED is not None:
        raise HarnessMoved(_STOPPED)


#: Evaluations per resolved knob: held-out loss bottoms between 10 and 30 per knob on
#: the voices measured, and 12 cost the slowest of them about one per cent.
EVALS_PER_KNOB = 12
#: Normalized held-out improvement a fit must show to count as generalising.
HELD_OUT_MARGIN = 0.005
#: Relative full-objective gain a gate-only fit must show on its own notes.
IN_SAMPLE_MARGIN = 0.005
#: The fit-report key holding the output-gain anchor of a fit whose probe could not score level.
GAIN_ANCHOR_KEY = "gain_anchor"
#: The model-level agreement a gain anchor solves to, and the renders it may spend doing so.
ANCHOR_TOLERANCE_DB = 0.05
ANCHOR_RENDERS = 4
#: The fit-report key holding the post-fit check of the decay past each capture's scored window.
TAIL_CHECK_KEY = "tail_check"
#: How far a candidate's late decay may sit above the slower of shipped and reference (dB/s).
TAIL_SLOPE_TOLERANCE_DB_S = 1.0
#: How far, relatively, a candidate's time to -60 dB may exceed the slower of the two.
TAIL_T60_TOLERANCE = 0.10
#: The longest a tail render runs past the note-on, when the note has not reached -60 dB.
TAIL_RENDER_CAP_S = 12.0
#: The share of the reference's usable decay its last observed slope is fitted over.
TAIL_LAST_FRACTION = 1.0 / 3.0
#: The fewest envelope points a tail slope is fitted through.
TAIL_MIN_POINTS = 3
#: `DahdsrEnvelope::kSilenceLevel`: a sustain at or under it makes the envelope end
#: itself when the decay lands, so leaving it is a branch, not a value.
SILENT_SUSTAIN = 1.0e-4
#: The tracked registries a baseline is read back from: each patch's values as the
#: library reported them, and which unit each refit recorded.
BANK_VERSIONS = "tools/bank-versions.json"
FITS_JSON = "tools/voicematch/fits.json"
_EXPLICIT_FIELD = re.compile(r"^\s*o\.(\w+)\.([\w.\[\]]+)\s*=", re.MULTILINE)


def run_root(digest: str) -> Path:
    return CORPUS_ROOT / "refit" / digest


def _split(values: list[int], groups: dict[int, int] | None = None) -> tuple[list[int], list[int]]:
    """Alternate entries: training on the even positions, held out on the odd ones.

    Given the notes' stored-waveform groups (see `loop_record.assign_groups`) the
    alternation runs over whole groups, lowest note first, because a note whose group
    also holds a trained note is a transposition of it and is not held out. A note with
    no group is a group of one.
    """
    ordered = sorted(values)
    if not groups:
        return ordered[0::2], ordered[1::2]
    ids = {n: groups.get(n, ("alone", n)) for n in ordered}
    firsts: dict = {}
    for n in ordered:
        firsts.setdefault(ids[n], len(firsts))
    train = [n for n in ordered if firsts[ids[n]] % 2 == 0]
    return train, [n for n in ordered if firsts[ids[n]] % 2 == 1]


def _three(velocities: list[int]) -> list[int]:
    v = sorted(velocities)
    return v if len(v) <= 3 else [v[0], v[len(v) // 2], v[-1]]


def plan_kits(rows: list[dict]) -> tuple[list[dict], list[dict]]:
    """One entry per drum note a kit's machine captures hold.

    A note is fitted against the capture with the longest gate that holds it, since
    a longer gate carries its decay as well as its strike, and judged by every gate
    the kit has. The module holds one velocity per note, so there is no held-out
    condition and the gate decides alone.
    """
    todo, skipped = [], []
    for row in (r for r in rows if r["kit"]):
        caps = [
            json.loads((CAPTURE_DIR / f"{c.id}.json").read_text())
            for c in bank.captures_for(row["program"], kit=True)
        ]
        gates = [
            {
                "capture": c["id"],
                "gate": str(REFERENCE_DIR / f"{c['id']}_gate.json"),
                "timbre": json.loads((REFERENCE_DIR / f"{c['id']}_gate.json").read_text())[
                    "timbre"
                ],
            }
            for c in caps
            if (REFERENCE_DIR / f"{c['id']}_gate.json").exists()
        ]
        machine = sorted(
            (c for c in caps if c.get("source_class") == "module"),
            key=lambda c: -int(c["gate_ms"]),
        )
        if not machine or not gates:
            skipped.append({"slug": row["slug"], "reason": "no machine capture with a gate"})
            continue
        for note in sorted({n for c in machine for n in c["notes"]}):
            cap = next(c for c in machine if note in c["notes"])
            corpus = CORPUS_ROOT / "capture" / cap["id"]
            if not (corpus / "manifest.json").exists():
                skipped.append({"slug": f"{row['slug']}-n{note}", "reason": "no corpus"})
                continue
            todo.append(
                {
                    "slug": f"{row['slug']}-n{note:03d}",
                    "program": row["program"],
                    "bank": 0,
                    "patch": f"d{note:03d}",
                    "engine": row.get("engine"),
                    "capture": cap["id"],
                    "timbre": cap["timbres"][0]["id"],
                    "corpus": str(corpus),
                    "drum_note": note,
                    "gates": gates,
                    "gate_only": True,
                }
            )
    return todo, skipped


def capital_gates(
    row: dict,
    rows: list[dict],
    pool: list,
    reference_dir: Path,
    copies: dict[str, str] | None = None,
) -> list[dict]:
    """Every gate a melodic voice's patch is read against, its own capture's first.

    A patch answers every capture whose (program, bank) the library resolves to it —
    an alternate recording at the same address, or the patch's second bank address —
    so an adoption is judged against all of their gates, the way a kit note is judged
    against every kit gate. The resolution is the status table's, which the library's
    catalogue wrote. A patch the program tables build as a copy of this one, at any
    address, carries the fitted values too, so its captures judge as well. A capture
    whose reference is not at the instrument boundary measures something else and
    judges nothing.
    """
    copies = struct_copies() if copies is None else copies
    reached = {row["patch"]}
    while grown := {c for c, src in copies.items() if src in reached} - reached:
        reached |= grown
    patch_of = {(r["program"], r["bank"]): r.get("patch") for r in rows if not r["kit"]}
    own = row.get("capture")
    found = []
    for cap in pool:
        if cap.drums:
            continue
        here = (cap.program, cap.bank) == (row["program"], row["bank"])
        if not here and patch_of.get((cap.program, cap.bank)) not in reached:
            continue
        gate = reference_dir / f"{cap.id}_gate.json"
        if not gate.exists():
            continue
        where = boundary.reference_boundary(boundary.Reference.from_capture(cap.raw), cap.program)
        if where != boundary.BOUNDARY_INSTRUMENT:
            continue
        found.append(
            {
                "capture": cap.id,
                "gate": str(gate),
                "timbre": json.loads(gate.read_text())["timbre"],
                "patch": row["patch"] if here else patch_of[(cap.program, cap.bank)],
            }
        )
    return sorted(found, key=lambda g: g["capture"] != own)


def fit_targets(voice: dict) -> tuple[list[dict], list[dict], bool]:
    """The on-layer captures a voice is fitted against, those it had to leave out, and whether its own is off-layer.

    Every capture the voice's gates name, its own first. A capture needs its
    corpus on this machine and notes enough to hold some out; one without is
    dropped with the reason rather than fitted without a hold-out. A capture whose
    source class is not on the layer `policy.json` aims the slot at is off-layer: it
    is still judged by the gate, so it is listed as a comparison, but it is not a fit
    target. When the voice's own capture is off-layer it is a comparison like any
    other, and the targets are the on-layer captures that reach the same patch.
    """
    usable: list[dict] = []
    dropped: list[dict] = []
    pol = policy.load()
    own_off = False
    for gate in voice["gates"]:
        cap = gate["capture"]
        if cap == voice["capture"]:
            if "source_class" in voice:
                layer = policy.capture_layer(
                    voice["source_class"], voice["program"], voice.get("bank", 0), policy=pol
                )
                if layer == policy.LAYER_OFF:
                    own_off = True
                    dropped.append(
                        {
                            "capture": cap,
                            "layer": layer,
                            "reason": f"comparison ({layer}): the voice's own capture",
                        }
                    )
                    continue
            usable.insert(
                0,
                {
                    "capture": cap,
                    "timbre": voice["timbre"],
                    "corpus": voice["corpus"],
                    "notes": voice["notes"],
                    "validate_notes": voice["validate_notes"],
                    "velocities": voice["velocities"],
                },
            )
            continue
        corpus = CORPUS_ROOT / "capture" / cap
        definition = CAPTURE_DIR / f"{cap}.json"
        raw = json.loads(definition.read_text()) if definition.exists() else None
        layer = (
            policy.capture_layer(
                raw.get("source_class"), voice["program"], voice.get("bank", 0), policy=pol
            )
            if raw is not None
            else ""
        )
        if layer == policy.LAYER_OFF:
            dropped.append(
                {
                    "capture": cap,
                    "layer": layer,
                    "reason": f"comparison ({layer}): source class "
                    f"{raw.get('source_class') or 'unclassified'}",
                }
            )
            continue
        known = {"layer": layer} if layer else {}
        if not (corpus / "manifest.json").exists():
            dropped.append({"capture": cap, "reason": "no corpus on this machine", **known})
            continue
        train, held = _split(raw["notes"], committed_note_groups(cap, gate["timbre"]))
        if not held:
            dropped.append({"capture": cap, "reason": "one note: nothing to hold out", **known})
            continue
        usable.append(
            {
                "capture": cap,
                "timbre": gate["timbre"],
                "corpus": str(corpus),
                "notes": train,
                "validate_notes": held,
                "velocities": _three(raw["velocities"]),
            }
        )
    return usable, dropped, own_off


def joint_captures(voice: dict) -> tuple[list[dict], list[dict]]:
    """The captures a joint fit of this voice is scored against, and those it had to leave out.

    The on-layer targets of `fit_targets`. Fewer than two is no joint fit, so the
    list is empty and the voice is fitted against its one target alone.
    """
    usable, dropped, _ = fit_targets(voice)
    return (usable if len(usable) > 1 else []), dropped


def on_layer_unusable(dropped: list[dict]) -> list[dict]:
    """The on-layer captures a voice reaches that could not be fitted, with the reason."""
    return [d for d in dropped if d.get("layer") == policy.LAYER_WANTED]


def no_on_layer_reason(voice: dict, dropped: list[dict]) -> str:
    """Why a voice whose own capture is off-layer has no capture to be fitted against."""
    want = policy.wanted_layer(policy.load(), voice["program"], False, voice.get("bank", 0))
    have = voice.get("source_class") or "unclassified"
    unusable = on_layer_unusable(dropped)
    if unusable:
        return "on-layer capture(s) cannot be fitted: " + "; ".join(
            f"{d['capture']} ({d['reason']})" for d in unusable
        )
    return f"no on-layer reference for this voice: wanted {want.get('timbre')}, have {have}"


def undeclared_lines(todo: list[dict]) -> list[str]:
    """One line per capture the planned voices read that declares no `source_class`, where its slot is aimed."""
    declared = {c.id: c.source_class for c in bank.captures()}
    seen: dict[str, str] = {}
    for v in todo:
        if "drum_note" in v or not policy.slot_is_aimed(v["program"], v.get("bank", 0)):
            continue
        for cap in [v["capture"], *(g["capture"] for g in v["gates"])]:
            if not declared.get(cap) and cap not in seen:
                seen[cap] = policy.undeclared_line(cap)
    return list(seen.values())


def plan(banks: str) -> tuple[list[dict], list[dict]]:
    """(voices to fit, voices skipped with the reason)."""
    rows = json.loads(STATUS.read_text())["voices"]
    if banks == "kits":
        return plan_kits(rows)
    pool = bank.captures()
    todo, skipped, seen = [], [], set()
    for row in sorted(rows, key=lambda r: (r["bank"], r["program"])):
        want_capital = banks == "capitals"
        if row["kit"] or (row["bank"] == 0) != want_capital:
            continue
        slug, patch, cap = row["slug"], row.get("patch"), row.get("capture")
        if not cap:
            skipped.append({"slug": slug, "reason": "no capture"})
            continue
        if not patch:
            skipped.append({"slug": slug, "reason": "no patch reported"})
            continue
        if patch in seen:
            skipped.append(
                {"slug": slug, "reason": f"patch {patch} already fitted by another voice"}
            )
            continue
        raw = json.loads((CAPTURE_DIR / f"{cap}.json").read_text())
        gate = REFERENCE_DIR / f"{cap}_gate.json"
        where = boundary.reference_boundary(boundary.Reference.from_capture(raw), row["program"])
        if where != boundary.BOUNDARY_INSTRUMENT:
            skipped.append({"slug": slug, "reason": f"reference boundary is {where}"})
            continue
        if not gate.exists():
            skipped.append({"slug": slug, "reason": "no gate to judge an adoption by"})
            continue
        corpus = CORPUS_ROOT / "capture" / cap
        if not (corpus / "manifest.json").exists():
            skipped.append({"slug": slug, "reason": "no corpus on this machine"})
            continue
        train, held = _split(
            raw["notes"], committed_note_groups(cap, json.loads(gate.read_text())["timbre"])
        )
        if not held:
            skipped.append({"slug": slug, "reason": "one note: nothing to hold out"})
            continue
        voice = {
            "slug": slug,
            "program": row["program"],
            "bank": row["bank"],
            "patch": patch,
            "engine": row.get("engine"),
            "capture": cap,
            "source_class": raw.get("source_class"),
            "timbre": json.loads(gate.read_text())["timbre"],
            "corpus": str(corpus),
            "gate": str(gate),
            "notes": train,
            "validate_notes": held,
            "velocities": _three(raw["velocities"]),
            "gates": capital_gates(row, rows, pool, REFERENCE_DIR),
        }
        own_off = (
            policy.capture_layer(voice["source_class"], row["program"], row["bank"])
            == policy.LAYER_OFF
        )
        targets, dropped = [], []
        if JOINT or own_off:
            targets, dropped, _ = fit_targets(voice)
        if own_off:
            voice["joint_dropped"] = dropped
            if targets:
                voice["fit_on"] = targets if JOINT else targets[:1]
                voice["joint"] = targets if JOINT and len(targets) > 1 else []
            elif ALLOW_OFF_LAYER and not on_layer_unusable(dropped):
                voice["provisional_off_layer"] = True
                voice["provisional_oracle"] = [cap]
            else:
                skipped.append({"slug": slug, "reason": no_on_layer_reason(voice, dropped)})
                continue
        elif JOINT:
            voice["joint"], voice["joint_dropped"] = (targets if len(targets) > 1 else []), dropped
        seen.add(patch)
        todo.append(voice)
    return todo, skipped


def chain_of(patch: str, copies: dict[str, str]) -> list[str]:
    """The patch, the patch it is copied from, that one's source, and so on."""
    chain = [patch]
    while chain[-1] in copies and copies[chain[-1]] not in chain:
        chain.append(copies[chain[-1]])
    return chain


def assigned_after_copy(texts: Iterable[str]) -> dict[str, frozenset[str]]:
    """Per copied patch, the key paths assigned on it by name after its `o.<copy> = o.<src>;`.

    An assignment ahead of the copy line is overwritten by the copy, so it is not the
    copy's own value.
    """
    found: dict[str, set[str]] = {}
    for text in texts:
        copied_at = {m.group(1): m.end() for m in _STRUCT_COPY.finditer(text)}
        for m in _EXPLICIT_FIELD.finditer(text):
            patch, member = m.groups()
            if patch in copied_at and m.start() > copied_at[patch]:
                found.setdefault(patch, set()).add(_key_path(member))
    return {p: frozenset(s) for p, s in found.items()}


@functools.lru_cache(maxsize=1)
def explicit_fields() -> dict[str, frozenset[str]]:
    """`assigned_after_copy` over the program tables."""
    return assigned_after_copy((REPO_ROOT / rel).read_text() for rel in PROGRAM_TABLE_FILES)


def owner(target: str, path: str, copies: dict[str, str], explicit: dict) -> str:
    """The patch whose value of `path` `target` carries: the nearest in its copy chain
    assigning the field (or an enclosing struct) by name, else the chain's root."""
    chain = chain_of(target, copies)
    for patch in chain[:-1]:
        if any(path == e or path.startswith(e + ".") for e in explicit.get(patch, ())):
            return patch
    return chain[-1]


def inherits(target: str, path: str, source: str, copies: dict[str, str], explicit: dict) -> bool:
    """Whether `target`, copied from `source` at any depth, still carries its `path`."""
    chain = chain_of(target, copies)
    if source not in chain[1:]:
        return False
    return chain.index(owner(target, path, copies, explicit)) >= chain.index(source)


def gate_patches(voice: dict) -> list[str]:
    """Every patch the voice's gates render: its own, and each copy a gate reads."""
    own = voice.get("patch")
    found = {g.get("patch") or own for g in voice.get("gates", [])} | {own}
    return sorted(p for p in found if p)


def reach_copies(
    overrides: str, voice: dict, copies: dict | None = None, explicit: dict | None = None
) -> str:
    """The overrides with each patch-field entry repeated on every gate patch inheriting it."""
    if not overrides:
        return overrides
    copies = struct_copies() if copies is None else copies
    explicit = explicit_fields() if explicit is None else explicit
    entries = [e.partition("=") for e in overrides.split(",") if e]
    named = {k for k, _, _ in entries}
    out = [f"{k}={v}" for k, _, v in entries]
    for key, _, value in entries:
        unit, _, path = key.partition(".")
        for target in gate_patches(voice):
            copied = f"{target}.{path}"
            if copied not in named and inherits(target, path, unit, copies, explicit):
                out.append(f"{copied}={value}")
                named.add(copied)
    return ",".join(out)


def _registry(rev: str | None, rel: str) -> dict:
    """A tracked registry at a commit, or in the working tree for `None`."""
    if rev is None:
        path = REPO_ROOT / rel
        return json.loads(path.read_text()) if path.exists() else {}
    shown = subprocess.run(
        ["git", "-C", str(REPO_ROOT), "show", f"{rev}:{rel}"],
        capture_output=True,
        text=True,
        check=False,
    )
    return json.loads(shown.stdout) if shown.returncode == 0 else {}


def registry_history(units: Iterable[str]) -> Iterator[dict]:
    """Both registries for `units`, newest first: the working tree, then every
    first-parent commit that changed either."""
    units = sorted(set(units))
    log = subprocess.run(
        ["git", "-C", str(REPO_ROOT), "log", "--first-parent", "--format=%H", "--"]
        + [BANK_VERSIONS, FITS_JSON],
        capture_output=True,
        text=True,
        check=False,
    )
    for rev in [None, *log.stdout.split()]:
        bank_units = _registry(rev, BANK_VERSIONS).get("units", {})
        fit_units = _registry(rev, FITS_JSON).get("fits", {})
        yield {
            "rev": rev or "worktree",
            "values": {u: (bank_units.get(u) or {}).get("values", {}) for u in units},
            "fingerprints": {u: (bank_units.get(u) or {}).get("fingerprint") for u in units},
            "fits": {u: fit_units.get(u) for u in units},
        }


def baseline_pins(
    voice: dict,
    own_fit: dict | None,
    history: Iterable[dict],
    copies: dict | None = None,
    explicit: dict | None = None,
) -> dict:
    """The overrides that pin the voice's pre to its fit's start, and what that start descends from.

    Each knob of an existing fit is pinned to its start, repeated on the copies
    inheriting it; a fit started from what ships therefore pins what ships. For each
    gate patch, the commits that moved its values are walked newest first while each
    also changed the `fits.json` record of a unit in that patch's struct-copy chain:
    the trailing run of refit write-backs its shipped values descend from. Every field
    in that run owned by the voice's own chain is listed in `descends_from` with its
    value before the oldest such commit; nothing there is pinned. An ancestor whose
    adoption `fits.json` records but `bank-versions.json` does not yet carry is
    reported unresolved.
    """
    copies = struct_copies() if copies is None else copies
    explicit = explicit_fields() if explicit is None else explicit
    own = voice["patch"]
    undo = set(chain_of(own, copies))
    targets = gate_patches(voice)
    chains = {t: set(chain_of(t, copies)) for t in targets}
    descends: dict[str, tuple[float, str]] = {}
    open_ = set(targets)
    unresolved: list[str] = []
    newer, pairs = None, 0
    for older in history:
        if newer is None:
            newer = older
            continue
        pairs += 1
        if newer["rev"] == "worktree":
            for unit in sorted(undo - {own}):
                entry = newer["fits"].get(unit)
                if (
                    entry != older["fits"].get(unit)
                    and (entry or {}).get("outcome") == "adopted"
                    and newer["fingerprints"].get(unit) == older["fingerprints"].get(unit)
                ):
                    unresolved.append(
                        f"{unit}: fits.json records an adoption {BANK_VERSIONS} does not "
                        "carry yet; regenerate it to pin that baseline"
                    )
        for t in sorted(open_):
            if older["fingerprints"].get(t) is None:
                open_.discard(t)  # the unit did not exist yet: nothing earlier to restore
                continue
            if newer["fingerprints"].get(t) == older["fingerprints"].get(t):
                continue
            recorded = sorted(u for u in chains[t] if newer["fits"].get(u) != older["fits"].get(u))
            if not recorded:
                open_.discard(t)
                continue
            now, before = newer["values"].get(t, {}), older["values"].get(t, {})
            moved = {k for k in now.keys() | before.keys() if now.get(k) != before.get(k)}
            source = (
                f"{BANK_VERSIONS}@{older['rev'][:12]}, "
                f"before {newer['rev'][:12]} ({', '.join(recorded)})"
            )
            for path in sorted(moved):
                if path in before and owner(t, path, copies, explicit) in undo:
                    descends[f"{t}.{path}"] = (before[path], source)
        if not open_:
            break
        newer = older
    if not pairs:
        unresolved.append(
            f"no history of {BANK_VERSIONS}; what the shipped values descend from is unknown"
        )
    pins: dict[str, tuple[float, str]] = {}
    for knob in (own_fit or {}).get("knobs", []):
        unit, _, path = knob["key"].partition(".")
        reached = [knob["key"]] + [
            f"{t}.{path}"
            for t in targets
            if t != unit and inherits(t, path, unit, copies, explicit)
        ]
        for key in reached:
            pins.setdefault(key, (_shipped(knob), "fit.json start"))
    pinned = [
        {"key": k, "value": format_value(v), "source": s} for k, (v, s) in sorted(pins.items())
    ]
    return {
        "overrides": ",".join(f"{p['key']}={p['value']}" for p in pinned),
        "pinned": pinned,
        "descends_from": [
            {"key": k, "value": format_value(v), "source": s}
            for k, (v, s) in sorted(descends.items())
        ],
        "unresolved": unresolved,
    }


#: Forwarded to every autofit run; set from --allow-dirty-src in main().
ALLOW_DIRTY_SRC = False

#: A prebuilt tuning shared library from --lib; when set, every fit and comparison uses it
#: and `--build-dir` is not consulted.
PREBUILT_LIB = ""

#: One fixed candidate for a fresh, single-program run. Anchor rescoring stays independent.
COMPARE_OVERRIDES = ""

#: Engine constants held fixed under every fit and comparison, from --base-overrides.
BASE_OVERRIDES = ""


#: Fit each voice against every capture its gates name at once (autofit's repeated
#: --corpus), from --joint. Melodic voices only: a kit note's gates are other kits.
JOINT = False
#: Set from --allow-off-layer: a voice with no on-layer reference is fitted against its own.
ALLOW_OFF_LAYER = False

#: A spec file for every fit (autofit's --spec) in place of `--spec auto --program-only`.
SPEC = ""
#: The spec's knob labels, recorded in each verdict.
SPEC_KNOBS: list[str] = []

#: Where every fit's named knobs start (autofit's --start-overrides).
START_OVERRIDES = ""

#: The terms autofit takes a `--w-<term>` flag for.
WEIGHT_TERMS = frozenset(flag[len("--w-") :] for flag, _ in _WEIGHT_FLAGS_1 + _WEIGHT_FLAGS_2)

#: Term weights given to every fit as its own `--w-<term>` flags, from --weights.
WEIGHTS: dict[str, float] = {}

#: A directory of numeric oracle caches (autofit's --oracle-cache), from --oracle-cache.
ORACLE_CACHE = ""


def _corpus(path: str, timbre: str):
    """A voice's capture: from its manifest, or from its oracle cache on a host without one."""
    return open_corpus(argparse.Namespace(oracle_cache=ORACLE_CACHE), CaptureSpec(path, timbre))


def load_weights(arg: str) -> dict[str, float]:
    """`term=w,term=w`, or `@file` holding one (commas or newlines, `#` comments), as weights.

    A term autofit has no `--w-<term>` flag for is refused, as is a repeated one or
    a value that is not a non-negative number.
    """
    if not arg:
        return {}
    if arg.startswith("@"):
        path = Path(arg[1:]).expanduser()
        if not path.is_file():
            raise ValueError(f"--weights {arg!r}: {path} is not a file")
        arg = ",".join(line.split("#", 1)[0].strip() for line in path.read_text().splitlines())
    out: dict[str, float] = {}
    for item in (e.strip() for e in arg.split(",")):
        if not item:
            continue
        term, eq, text = item.partition("=")
        term = term.strip()
        if not eq:
            raise ValueError(f"--weights entry {item!r} is not term=weight")
        if term not in WEIGHT_TERMS:
            raise ValueError(
                f"--weights: {term!r} is not a loss term (they are {', '.join(sorted(WEIGHT_TERMS))})"
            )
        if term in out:
            raise ValueError(f"--weights: {term!r} is given twice")
        try:
            weight = float(text)
        except ValueError:
            raise ValueError(f"--weights {term}={text.strip()!r}: not a number") from None
        if not weight >= 0.0:
            raise ValueError(f"--weights {term}={text.strip()!r}: a weight is not negative")
        out[term] = weight
    return out


def _shipped(knob: dict) -> float:
    """The value a report's knob ships at: its `head` when the search started elsewhere."""
    return knob.get("head", knob["start"])


def fit_parts(voice: dict) -> list[dict]:
    """The captures a fit runs on when they are not the voice's own: its on-layer sibling(s) or joint list."""
    return voice.get("fit_on") or voice.get("joint") or []


def _fit_cmd(
    voice: dict, out: Path, build_dir: str, per_knob: int, weights: dict[str, float] | None = None
) -> list[str]:
    """The autofit command line one voice's fit runs."""
    parts = fit_parts(voice)
    # The one capture a fit runs on, which is the voice's own unless that one is off-layer.
    target = parts[0] if parts else voice
    if "drum_note" in voice:
        grid = ["--drum-note", str(voice["drum_note"])]
    elif len(parts) > 1:
        # Each capture carries its own cuts; autofit reads the program a capture
        # is sounded by off its definition.
        grid = []
        for part in parts:
            grid += [
                "--corpus",
                part["corpus"],
                "--corpus-timbre",
                part["timbre"],
                "--corpus-notes",
                ",".join(map(str, part["notes"])),
                "--corpus-velocities",
                ",".join(map(str, part["velocities"])),
                "--corpus-validate-notes",
                ",".join(map(str, part["validate_notes"])),
            ]
    else:
        grid = [
            "--notes",
            ",".join(map(str, target["notes"])),
            "--velocities",
            ",".join(map(str, target["velocities"])),
            "--validate-notes",
            ",".join(map(str, target["validate_notes"])),
        ]
    cmd = PYTHON + [
        str(HERE / "autofit.py"),
        "--spec",
        SPEC or "auto",
        "--program",
        str(voice["program"]),
        "--bank",
        str(voice["bank"]),
        *([] if SPEC else ["--program-only"]),
        *([] if len(parts) > 1 else ["--corpus", target["corpus"]]),
        *([] if len(parts) > 1 else ["--corpus-timbre", target["timbre"]]),
        *grid,
        "--optimizer",
        "coord",
        "--per-knob-evals",
        "3",
        "--metric-threads",
        "2",
        "--evals-per-knob",
        str(per_knob),
        "--build-dir",
        build_dir,
        "--dry-run",
        "--out",
        str(out),
    ]
    # A term this fit raises outranks the user's weight for it; the rest are the user's.
    for term, weight in sorted({**WEIGHTS, **(weights or {})}.items()):
        cmd += [f"--w-{term}", f"{weight:g}"]
    if PREBUILT_LIB:
        cmd += ["--lib", PREBUILT_LIB]
    if BASE_OVERRIDES:
        cmd += ["--base-overrides", BASE_OVERRIDES]
    if START_OVERRIDES:
        cmd += ["--start-overrides", START_OVERRIDES]
    if ORACLE_CACHE:
        cmd += ["--oracle-cache", ORACLE_CACHE]
    if ALLOW_DIRTY_SRC:
        cmd.append("--allow-dirty-src")
    if voice.get("provisional_off_layer"):
        cmd.append("--allow-off-layer")
    return cmd


def _fit(
    voice: dict, out: Path, build_dir: str, per_knob: int, weights: dict[str, float] | None = None
) -> None:
    cmd = _fit_cmd(voice, out, build_dir, per_knob, weights)
    if COMPARE_OVERRIDES:
        i = cmd.index("--evals-per-knob")
        cmd[i : i + 2] = [
            "--short-run",
            "--max-evals",
            "2",
            "--compare-overrides",
            COMPARE_OVERRIDES,
        ]
    log = out.with_suffix(".log")
    _check_pin()
    env = {**os.environ, harness_lock.ENV: _PIN} if _PIN else None
    with log.open("w") as fh:
        proc = subprocess.run(cmd, stdout=fh, stderr=subprocess.STDOUT, check=False, env=env)
    if COMPARE_OVERRIDES and proc.returncode:
        raise RuntimeError(f"{voice['slug']}: candidate comparison failed, see {log}")
    if not out.exists():
        raise RuntimeError(f"{voice['slug']}: the fit wrote no report, see {log}")


def _refusal(log: Path) -> str:
    """The last line of a fit log that ended without a report: the reason it gave."""
    lines = [ln for ln in log.read_text().splitlines() if ln.strip()] if log.exists() else []
    return lines[-1].strip() if lines else "the fit wrote no report"


def _excess(readings: list[dict]) -> tuple[float, set[tuple[str, str]]]:
    over = {(r["key"], r["stat"]) for r in readings if r["over"]}
    total = sum(max(r["excess"] or 0.0, 0.0) for r in readings if r["over"])
    return total, over


def unmeasured(voice: dict) -> frozenset[str]:
    """The `knob-classes.json` `reach` patterns none of the voice's gates can judge.

    The rule `--spec auto` applies, over the same reading: the dimensions the voice's
    gates hold a bound for. A release acts after the key lift, which only `damper`
    reads, so a voice no gate of which bounds it has its releases settled by nothing.
    """
    gated: set[str] = set()
    for gate in voice.get("gates") or [{"capture": voice.get("capture")}]:
        path = (
            Path(gate["gate"])
            if gate.get("gate")
            else REFERENCE_DIR / f"{gate['capture']}_gate.json"
        )
        if path.exists():
            gated.update(json.loads(path.read_text()).get("bounds", {}))
    return unjudged_reach(gated)


def _held(knob: dict, value: float, held: frozenset[str] = frozenset()) -> bool:
    """Whether the gate cannot judge this knob at `value`, so it stays at its start.

    A typed switch and a count by their bucket — a search lands on one, not on a
    number, and a count adds or removes a resonator the gate window may never
    reach; an envelope's sustain by whether it still ends the note on its own,
    since a one-shot that gains one rings until a note-off a drum never sends; and
    a field a `held` pattern names, which no gate of this voice measures.
    """
    path = knob["key"].partition(".")[2]
    if switch_field(path) or integer_field(path):
        return round(value) != round(_shipped(knob))
    if path.endswith("amp_env.sustain"):
        return (_shipped(knob) <= SILENT_SUSTAIN) != (value <= SILENT_SUSTAIN)
    if reach_pattern_for(knob["key"], held) is not None:
        return format_value(value) != format_value(_shipped(knob))
    return False


def switch_moves(report: dict, held: frozenset[str] = frozenset()) -> list[str]:
    return [
        knob["key"]
        for knob, value in zip(report["knobs"], report["selected"]["values"])
        if _held(knob, value, held)
    ]


def in_sample_gain(fit: dict) -> float | None:
    """Relative full-objective gain of a fit on its own notes, or None when none can be read.

    A `confirm` block (the local pair under the full objective) outranks the fit's own numbers,
    and a gain anchor that held replaces the best loss with the anchored point's.
    """
    local = (fit.get("confirm") or {}).get("local")
    try:
        if local:
            start, best = local["start"]["loss"], local["best"]["loss"]
        else:
            quality = fit["selected"]["quality"]
            start = quality["baseline"]["absolute_weighted_mean_units"]
            best = quality["absolute_weighted_mean_units"]
        best = (fit.get(GAIN_ANCHOR_KEY) or {}).get("loss_after", best)
        return (start - best) / start
    except (KeyError, TypeError, ZeroDivisionError):
        return None


def verdict(
    pre: dict,
    fit: dict,
    post: dict,
    *,
    gate_only: bool = False,
    unjudged: frozenset[str] = frozenset(),
    floor_of=None,
    own_note: int | None = None,
) -> dict:
    """The adoption decision for one voice, with the numbers it rests on.

    `gate_only` is for a grid with one condition per note, a drum module's single
    velocity, where no held-out condition exists and the gate is the whole judgement; its
    fit must also show an in-sample gain over `IN_SAMPLE_MARGIN`, and an adoption on it is
    marked `in_sample`. A fit whose `TAIL_CHECK_KEY` record found a note ringing past its
    bound is kept, and so is one that worsened a statistic of a dimension its objective could
    not weigh (`fit_profile.unscorable`) past its floor (`floor_of`, as `gate_floors` returns).
    `own_note` is the note a single-note fit inside a multi-note gate fitted: one of its own
    rows worsened past its dimension's floor keeps the fit (`own_row_worse`), however little
    the kit-wide statistic moved.
    A fit searched without a term its class weighs (`scored_without`) is judged on its
    `confirm` pair, which has the term, over `IN_SAMPLE_MARGIN` instead of the held-out notes.
    """
    moved = [
        k["key"]
        for k, v in zip(fit["knobs"], fit["selected"]["values"])
        if format_value(v) != format_value(_shipped(k))
    ]
    val = fit.get("validation") or {}
    held = (
        val["start"] - val["best"]
        if val.get("independent") and "start" in val and "best" in val
        else None
    )
    pre_sum, pre_over = _excess(pre["gate"]["readings"])
    post_sum, post_over = _excess(post["gate"]["readings"])
    newly = sorted(f"{k} {s}" for k, s in post_over - pre_over)
    # A search that ran without a weighed term is judged on the confirm pair here, which has it.
    without = fit.get("scored_without") or []
    searched_held, held = held, (None if without else held)
    gain = in_sample_gain(fit) if (gate_only and held is None) or without else None
    out = {
        "moved": len(moved),
        "loss": fit["loss"].get("selected"),
        "held_out_gain": held,
        "in_sample_gain": gain,
        "excess": [pre_sum, post_sum],
        "newly_over": newly,
        "switches": switch_moves(fit, unjudged),
        "refused": (fit.get("write_back") or {}).get("refused"),
        "tail_check": fit.get(TAIL_CHECK_KEY),
        "moved_keys": moved,
    }
    unscorable = (fit.get("fit_profile") or {}).get("unscorable") or []
    worse = []
    if unscorable:
        if floor_of is None:
            raise ValueError("judging an unscorable dimension needs the gate's floors")
        worse = unscorable_worse(
            pre["gate"]["readings"], post["gate"]["readings"], unscorable, floor_of
        )
        out["unscorable_worse"] = worse
    # An average over the fit probe can improve while a specific statistic
    # regresses on a different register. Retain the per-statistic floor guards.
    guarded_worse = []
    if own_note is None:
        gated = {r["key"].rpartition(":")[2] for r in pre["gate"]["readings"]}
        for dim in ("attack", "balance"):
            if dim in unscorable or dim not in gated:
                continue
            if floor_of is None:
                raise ValueError(f"judging {dim} needs the gate's floors")
            regressions = unscorable_worse(
                pre["gate"]["readings"], post["gate"]["readings"], [dim], floor_of
            )
            out[f"{dim}_worse"] = regressions
            guarded_worse.extend(regressions)
    own_worse = []
    if own_note is not None:
        if floor_of is None:
            raise ValueError("judging a note's own rows needs the gate's floors")
        own_worse = own_rows_worse(pre, post, own_note, floor_of)
        out["own_row_worse"] = own_worse
    ringing = tail_violation(fit.get(TAIL_CHECK_KEY))
    if out["refused"]:
        out["decision"], out["why"] = "kept", f"write-back refused: {out['refused']}"
    elif not moved:
        out["decision"], out["why"] = "kept", "no value moved"
    elif ringing:
        out["decision"], out["why"] = "kept", ringing
    elif worse or guarded_worse:
        w = (worse or guarded_worse)[0]
        prefix = "unscorable " if worse else ""
        out["decision"] = "kept"
        out["why"] = (
            f"{prefix}{w['key'].rpartition(':')[2]} worsened past its floor "
            f"({w['stat']} {w['before']:g}->{w['after']:g}, floor {w['floor']:g})"
        )
    elif own_worse:
        w = own_worse[0]
        out["decision"] = "kept"
        out["why"] = (
            f"own row {w['key'].rpartition(':')[2]} n{w['note']}v{w['velocity']} worsened "
            f"past its floor ({w['before']:g}->{w['after']:g}, floor {w['floor']:g})"
        )
    elif without and not (fit.get("confirm") or {}).get("local"):
        out["decision"], out["why"] = (
            "kept",
            f"searched without {', '.join(without)} and not confirmed with it here",
        )
    elif without and gain <= IN_SAMPLE_MARGIN:
        out["decision"], out["why"] = (
            "kept",
            f"confirm with {', '.join(without)} on gained under the floor ({gain:+.4f})",
        )
    elif held is None and not gate_only and not without:
        out["decision"], out["why"] = "kept", "no independent held-out result"
    elif held is not None and held <= HELD_OUT_MARGIN:
        out["decision"], out["why"] = "kept", f"held-out notes did not improve ({held:+.4f})"
    elif gate_only and held is None and gain is None:
        out["decision"], out["why"] = "kept", "no in-sample gain to judge"
    elif gate_only and held is None and gain <= IN_SAMPLE_MARGIN:
        out["decision"], out["why"] = "kept", f"confirm gain under the floor ({gain:+.4f})"
    elif out["switches"]:
        out["decision"], out["why"] = (
            "trade",
            f"a field the gate cannot judge moved: {', '.join(out['switches'])}",
        )
    elif newly:
        out["decision"], out["why"] = "trade", f"newly over its bound: {', '.join(newly)}"
    elif post_sum > pre_sum + 1e-9:
        out["decision"], out["why"] = "kept", f"gate excess grew {pre_sum:.3f} -> {post_sum:.3f}"
    else:
        # An adopt with no held-out result rests on the confirm gain in sample, and says so.
        sample = " in sample" if held is None else ""
        basis = f"confirm {gain:+.4f} in sample" if held is None else f"held-out {held:+.4f}"
        if without:
            basis = f"confirm {gain:+.4f}{sample} with {', '.join(without)} on"
        out["decision"], out["why"] = (
            "adopt",
            (f"{basis}, gate excess {pre_sum:.3f} -> {post_sum:.3f}"),
        )
        if held is None:
            out["in_sample"] = True
    if without:
        out["scored_without"] = list(without)
        out["searched_held_out_gain"] = searched_held
    return out


#: The sources a voice is rendered from; a judge library older than their newest commit is refused.
SYNTH_SOURCES = "src/midi/synth"


@functools.cache
def newest_synth_commit() -> tuple[str, float]:
    """(short hash, commit time) of the newest commit touching `SYNTH_SOURCES`."""
    out = subprocess.run(
        ["git", "-C", str(REPO_ROOT), "log", "-1", "--format=%h %ct", "--", SYNTH_SOURCES],
        capture_output=True,
        text=True,
        check=True,
    ).stdout.split()
    if len(out) != 2:
        raise RuntimeError(f"no commit touches {SYNTH_SOURCES} under {REPO_ROOT}")
    return out[0], float(out[1])


def refuse_old_library(lib: Path) -> None:
    """Refuse a judge library built before the newest synth commit: its other rows are stale."""
    sha, committed = newest_synth_commit()
    built = lib.stat().st_mtime
    if built < committed:
        stamp = "%Y-%m-%d %H:%M:%S"
        raise RuntimeError(
            f"{lib} was built {time.strftime(stamp, time.localtime(built))}, before {sha} "
            f"({time.strftime(stamp, time.localtime(committed))}) touched {SYNTH_SOURCES}; "
            "rebuild it at HEAD before judging"
        )


def _tuning_lib(build_dir: str) -> Path:
    if PREBUILT_LIB:
        # Whether it honours the overrides is autofit's probe to make, per fit.
        lib = Path(PREBUILT_LIB)
        refuse_old_library(lib)
        return lib
    path = (REPO_ROOT / build_dir).resolve()
    lib = library_path(path)
    if lib is None or _cached_option(path, "BUILD_TUNING") != "ON":
        raise RuntimeError(f"{build_dir} holds no BUILD_TUNING=ON library to apply overrides with")
    refuse_old_library(lib)
    return lib


def check_base(voice: dict, lib: Path) -> None:
    """Refuse a base key the library does not know on this voice, before its first render."""
    if not BASE_OVERRIDES:
        return
    if "drum_note" in voice:
        # A kit's catalogue needs its drum pattern; autofit checks the base when the fit starts.
        print(f"{voice['slug']}: base overrides checked by the fit, not before its pre render")
        return
    check_base_overrides(BASE_OVERRIDES, [], _catalogue(voice, lib))


def _catalogue(voice: dict, lib: Path):
    """The library's knob space as it sounds this voice."""
    drum = "drum_note" in voice
    return dump_catalogue(
        voice["program"],
        "drum" if drum else "sustain",
        str(lib),
        sr=render_rate(_corpus(voice["corpus"], voice["timbre"])),
        notes=str(voice["drum_note"]) if drum else ",".join(map(str, voice.get("notes", []))),
        bank=voice["bank"],
    )


def stale_starts(reports: Iterable[dict], shipped: dict[str, float]) -> list[str]:
    """The knobs of these fits whose value at fit time is not what the library ships now."""
    out = []
    for report in reports:
        for knob in report.get("knobs", []):
            now = shipped.get(knob["key"])
            then = format_value(_shipped(knob))
            if now is None or format_value(now) != then:
                out.append(
                    f"{knob['key']} {then} -> {'absent' if now is None else format_value(now)}"
                )
    return sorted(set(out))


def _doubled(weight: float) -> float:
    """The weight a raised term takes: twice its own, and at least 1."""
    return max(2.0 * weight, 1.0)


def far_floors() -> float:
    """The bank's p90 of |median| in floors: how far from its reference a dimension is "far"."""
    return float(json.loads(FLOOR_UNITS_PATH.read_text())["p90"])


def _gate_spreads(voice: dict) -> dict[str, dict[str, float]]:
    """Each gate's `reference_spread`, by capture (the empty key for a voice with one gate)."""
    gates = voice.get("gates") or [{"capture": "", "gate": voice.get("gate")}]
    out: dict[str, dict[str, float]] = {}
    for g in gates:
        path = Path(g["gate"]) if g.get("gate") else None
        gate = json.loads(path.read_text()) if path is not None and path.is_file() else {}
        out[g.get("capture", "")] = gate.get("reference_spread") or {}
    return out


def far_dimensions(voice: dict, readings: list[dict], threshold: float) -> dict[str, dict]:
    """The dimensions whose |median| reading sits at least @p threshold floors from the reference.

    Per dimension the largest such reading over the voice's gates: `floors`, and `guessed`
    where the floor under it is a guess or the default rather than a measured spread.
    """
    spreads = _gate_spreads(voice)
    far: dict[str, dict] = {}
    for r in readings:
        if r.get("stat") != "abs_median" or r.get("value") is None:
            continue
        capture, _, dim = r["key"].rpartition(":")
        floor, source = dimension_floor(dim, spreads.get(capture) or spreads.get("") or {})
        floors = r["value"] / floor
        if floors >= threshold and floors > far.get(dim, {}).get("floors", 0.0):
            far[dim] = {"floors": round(floors, 1), "guessed": source != "measured spread"}
    return far


def far_line(slug: str, dim: str, far: dict, threshold: float) -> str:
    """`far: N floors (bank p90 K)`, with `guessed` where the floor is not a measured spread."""
    unit = "guessed floors" if far["guessed"] else "floors"
    return f"{slug}: {dim} far: {far['floors']:g} {unit} (bank p90 {threshold:g})"


def gate_provenance_readings(voice: dict) -> list[dict]:
    """The pre readings a gate's own provenance holds: each bound statistic's stored `measured`.

    A gate verification (`gate_verify.py`) writes the unpadded measurement beside every bound
    it read. Read as `prefit_raise` reads a compare run, keyed `<capture>:<dimension>`, a
    statistic that was never measured contributes nothing.
    """
    readings = []
    for g in voice.get("gates") or []:
        path = Path(g["gate"]) if g.get("gate") else None
        gate = json.loads(path.read_text()) if path is not None and path.is_file() else {}
        for dim, bound in (gate.get("bounds") or {}).items():
            for stat, prov in (bound.get("provenance") or {}).items():
                value, limit = prov.get("measured"), bound.get(stat)
                if value is None or limit is None:
                    continue
                readings.append(
                    {
                        "key": f"{g.get('capture', '')}:{dim}",
                        "stat": stat,
                        "value": value,
                        "limit": limit,
                        "over": value > limit,
                    }
                )
    return readings


def prefit_raise(
    voice: dict,
    pre: dict,
    weights: dict[str, float],
    given: dict[str, float] | None = None,
    probe=None,
) -> dict:
    """The terms the first fit weighs up because their gate dimension is already over its bound.

    A dimension red in `pre`, or at least `far_floors()` floors from the reference, whose OWN
    term has no weight gets that term raised by the rule `reweighed` uses; one with a weighted
    own term is left, and a red one with no own term (a proxy-only mapping) is listed, not
    raised. `weights` is the fit's profile. A term the user gave a weight of 0 (`given`,
    `WEIGHTS` when omitted) is never raised, even when its own dimension is red or far: the
    explicit 0 wins, and the term is listed in `user_zero`. `raised_far` is the raised terms
    whose dimension was far; `far` holds each far dimension's floors. `already_weighted`
    holds each red or far dimension whose own term is weighted and so is left as it is: its
    heaviest own weight, whether it is red, and its far reading if it is far. An own term
    `probe`'s shape refuses (`unmeasurable_terms`) is never raised and is in `skipped` with why.
    """
    given = WEIGHTS if given is None else given
    own = PERCUSSION_GATE_OWN_TERMS if "drum_note" in voice else GATE_OWN_TERMS
    refused = {} if probe is None else dict(unmeasurable_terms(probe))
    skipped: dict[str, str] = {}
    readings = pre["gate"]["readings"]
    red = sorted({r["key"].rpartition(":")[2] for r in readings if r.get("over")})
    far = far_dimensions(voice, readings, far_floors())
    raised: dict[str, float] = {}
    raised_far: set[str] = set()
    no_own: list[str] = []
    user_zero: set[str] = set()
    already: dict[str, dict] = {}
    for dim in sorted({*red, *far}):
        terms = own.get(dim, ())
        if not terms:
            if dim in red:
                no_own.append(dim)
        elif any(weights.get(t, 0.0) > 0.0 for t in terms):
            already[dim] = {
                "weight": max(weights.get(t, 0.0) for t in terms),
                "red": dim in red,
                "far": far.get(dim),
            }
        else:
            held = {t for t in terms if given.get(t) == 0.0}
            user_zero.update(held)
            skipped.update({t: refused[t] for t in terms if t in refused and t not in held})
            take = {
                t: _doubled(weights.get(t, 0.0))
                for t in terms
                if t not in held and t not in refused
            }
            raised.update(take)
            if dim in far:
                raised_far.update(take)
    return {
        "prefit_weights": raised,
        "raised_from_zero": sorted(raised),
        "raised_far": sorted(raised_far),
        "far": far,
        "no_own_term": no_own,
        "user_zero": sorted(user_zero),
        "already_weighted": already,
        "skipped": skipped,
    }


def already_weighted_lines(slug: str, already: dict[str, dict]) -> list[str]:
    """One line per reason a red or far dimension was left alone because its own term is weighted."""
    lines = []
    for dim, got in already.items():
        head = f"{slug}: {dim} already weighted ({got['weight']:g}): "
        if got["red"]:
            lines.append(f"{head}red")
        if got["far"]:
            unit = "guessed floors" if got["far"]["guessed"] else "floors"
            lines.append(f"{head}far {got['far']['floors']:g} {unit}")
    return lines


def prefit_lines(slug: str, prefit: dict, threshold: float | None = None) -> list[str]:
    """The lines that say what the pre-fit reading did, for refit and a bare autofit alike."""
    threshold = far_floors() if threshold is None else threshold
    lines = []
    if prefit["no_own_term"]:
        lines.append(f"{slug}: red with no own term: {', '.join(prefit['no_own_term'])}")
    if prefit["user_zero"]:
        lines.append(
            f"{slug}: red, but kept at the weight 0 given: {', '.join(prefit['user_zero'])}"
        )
    weighted = prefit["already_weighted"]
    for dim, far in prefit["far"].items():
        if dim not in weighted:
            lines.append(far_line(slug, dim, far, threshold))
    lines += already_weighted_lines(slug, weighted)
    lines += [f"{slug}: {skip_line(t, why)}" for t, why in prefit.get("skipped", {}).items()]
    if prefit["raised_from_zero"]:
        lines.append(f"{slug}: [raised from zero weight: {', '.join(prefit['raised_from_zero'])}]")
    return lines


def profile_weights(voice: dict) -> dict[str, float]:
    """The weights the voice's first fit starts from: its class defaults, the spec's, then --weights."""
    weights = default_weights(
        voice["program"],
        drum_note=voice.get("drum_note"),
        percussive="drum_note" in voice,
    )
    if SPEC:
        weights.update(load_spec_weights(Path(SPEC)))
    weights.update(WEIGHTS)
    # The trigger the fit applies at start-up, so the pre-fit raise sees what the fit weighs.
    pitched = "drum_note" not in voice and "bright" not in weights and voice.get("corpus")
    if pitched:
        # A joint fit scores every capture it names under one weight vector.
        parts = fit_parts(voice) or [voice]
        corpora = [_corpus(p["corpus"], p["timbre"]) for p in parts]
        if noise_led_tnr(corpora) is not None:
            weights["bright"] = PERCUSSION_WEIGHTS["bright"]
    return weights


def probe_contrasts(voice: dict) -> SimpleNamespace:
    """The contrast flags (`contrast_flags`) the voice's fit probe carries, on every capture it fits."""
    flags = []
    for part in fit_parts(voice) or [voice]:
        corpus = _corpus(part["corpus"], part["timbre"])
        cells = corpus.renders
        if "drum_note" in voice:
            cells = [(n, v) for n, v in cells if n == voice["drum_note"]]
        else:
            cells = [(n, v) for n, v in cells if n in part["notes"] and v in part["velocities"]]
        part_flags = contrast_flags(cells)
        if "drum_note" not in voice:
            # The fit refuses explicit weights with no usable reference cells.
            # A joint fit shares weights, so every part must support each raise.
            for term in ("arrival", "balance", "tnr", "body"):
                read = committed_term_cells(corpus.capture_id, part["timbre"], term)
                part_flags[f"has_{term}_reference"] = read is None or not read.isdisjoint(cells)
        flags.append(part_flags)
    return SimpleNamespace(**{k: all(f[k] for f in flags) for k in flags[0]})


def _first_fit(voice: dict, d: Path, build_dir: str, per_knob: int) -> None:
    """Fit once, with the terms the pre reading shows red at zero weight raised."""
    prefit = prefit_raise(
        voice,
        json.loads((d / "pre.json").read_text()),
        profile_weights(voice),
        probe=probe_contrasts(voice),
    )
    for line in prefit_lines(voice["slug"], prefit):
        print(line)
    weights = prefit["prefit_weights"]
    try:
        _fit(voice, d / "fit.json", build_dir, per_knob, weights or None)
    except RuntimeError:
        if not weights or COMPARE_OVERRIDES:
            raise
        # A raised term the probe cannot compute is refused by the fit itself.
        prefit["refused"] = _refusal(d / "fit.log")
        prefit.update(prefit_weights={}, raised_from_zero=[], raised_far=[])
        _fit(voice, d / "fit.json", build_dir, per_knob)
    (d / "prefit.json").write_text(json.dumps(prefit, indent=2) + "\n")


def _set_override(overrides: str, key: str, value: float) -> str:
    """The overrides with `key` set to `value`, replacing an entry for it or appending one."""
    kept = [f"{k}={v}" for k, v in parse_overrides(overrides) if k != key]
    return ",".join([*kept, f"{key}={format_value(value)}"])


def model_level_db(voice: dict, overrides: str, lib: Path) -> float | None:
    """Mean model level over the voice's fitted notes, read as the profile's level dimension reads it.

    A kit hit reads `peak_dbfs`, the field `percussion_row_deltas` differences; a pitched note reads
    the `held_peak_dbfs` body level the register profile uses. None when no row measured one.
    """
    drum = "drum_note" in voice
    notes = [voice["drum_note"]] if drum else voice.get("notes", [])
    env = {**os.environ, "SONARE_LIB_PATH": str(lib)}
    env.pop("SONARE_TUNING_OVERRIDES", None)
    if overrides:
        env["SONARE_TUNING_OVERRIDES"] = overrides
    _check_pin()
    with tempfile.TemporaryDirectory() as tmp:
        rows = Path(tmp) / "rows.json"
        cmd = PYTHON + [
            str(HERE / "profile.py"),
            "compare",
            "--config",
            str(CAPTURE_DIR / f"{voice['capture']}.json"),
            "--timbre",
            voice["timbre"],
            "--notes",
            ",".join(map(str, notes)),
            "--rows",
            str(rows),
        ]
        proc = subprocess.run(cmd, env=env, capture_output=True, text=True, check=False)
        if not rows.exists():
            raise RuntimeError(
                f"{voice['slug']}: the level read wrote no rows: {proc.stdout[-300:]}"
            )
        got = json.loads(rows.read_text())["rows"]
    field = "peak_dbfs" if drum else "held_peak_dbfs"
    levels = [r[field] for r in got if r.get(field) is not None]
    return sum(levels) / len(levels) if levels else None


def solve_gain(diff_at, gain: float, lo: float, hi: float) -> tuple[float, float, float]:
    """The gain whose level difference `diff_at(gain)` (dB) is within tolerance of zero.

    Secant steps in dB of gain from a unit-slope start, at most `ANCHOR_RENDERS` after the
    first read, since drive or saturation makes the level nonlinear in gain. Returns the best
    gain seen, its difference, and the difference at the starting gain.
    """
    x, d = 20.0 * math.log10(gain), diff_at(gain)
    first, best, prev = d, (gain, d), None
    for _ in range(ANCHOR_RENDERS):
        if abs(best[1]) <= ANCHOR_TOLERANCE_DB:
            break
        slope = 1.0
        if prev is not None and abs(x - prev[0]) > 1e-9 and abs(d - prev[1]) > 1e-9:
            slope = (d - prev[1]) / (x - prev[0])
        nxt = min(max(10.0 ** ((x - d / slope) / 20.0), lo), hi)
        if nxt == gain:
            break
        prev, gain = (x, d), nxt
        x, d = 20.0 * math.log10(gain), diff_at(gain)
        if abs(d) < abs(best[1]):
            best = (gain, d)
    return best[0], best[1], first


def anchor_gain(
    voice: dict, d: Path, build_dir: str, report: dict, lib: Path, per_knob: int = EVALS_PER_KNOB
) -> dict:
    """Re-solve the voice patch's output gain alone, so the fit leaves the shipped level.

    A probe with no note/velocity level contrast cannot score level, so the fit's absolute
    level is arbitrary and the gate would read that drift. The gain is solved after the fit
    rather than held in the search because drive, envelope, filter and mode levels also move
    absolute level. The model's mean level over the fitted notes is brought to its shipped
    value, and the point is kept only when the full objective stays within `IN_SAMPLE_MARGIN`
    of the candidate's. The outcome is recorded under `GAIN_ANCHOR_KEY`, and the report is
    rewritten at the anchored point on success.
    """
    from remote_fit import _without, score_once, start_overrides

    key = f"{voice['patch']}.gain"
    knobs, values = report["knobs"], list(report["selected"]["values"])
    idx = next((i for i, k in enumerate(knobs) if k["key"] == key), None)
    if idx is not None:
        shipped, current = _shipped(knobs[idx]), values[idx]
        lo, hi = knobs[idx]["min"], knobs[idx]["max"]
    else:
        cat = _catalogue(voice, lib)
        bounds = cat.bounds.get("gain")
        if key not in cat.defaults or bounds is None:
            return _write_anchor(d, report, {"knob": key, "skipped": "no gain field"})
        shipped = float(dict(parse_overrides(BASE_OVERRIDES)).get(key, cat.defaults[key]))
        current, (lo, hi) = shipped, bounds
    if current <= 0.0:
        return _write_anchor(d, report, {"knob": key, "skipped": "gain is not positive"})
    base = reach_copies(BASE_OVERRIDES, voice)
    renders = 0

    def level(overrides: str) -> float:
        nonlocal renders
        renders += 1
        got = model_level_db(voice, overrides, lib)
        if got is None:
            raise RuntimeError("no level reading")
        return got

    def diff_at(gain: float) -> float:
        over = reach_copies(_set_override(report.get("overrides") or "", key, gain), voice)
        return level(merge_overrides(base, over)) - reference

    try:
        reference = level(base)
        gain, left, offset = solve_gain(diff_at, current, lo, hi)
    except RuntimeError as exc:
        return _write_anchor(d, report, {"knob": key, "error": str(exc)})
    record = {
        "knob": key,
        "before": current,
        "after": gain,
        "level_before_db": offset,
        "level_after_db": left,
        "renders": renders,
    }
    if gain == current:
        return _write_anchor(d, report, {**record, "skipped": "level within tolerance"})
    prefit = d / "prefit.json"
    weights = json.loads(prefit.read_text()).get("prefit_weights") if prefit.exists() else None
    argv = _fit_cmd(voice, d / "fit.json", build_dir, per_knob, weights or None)[len(PYTHON) + 1 :]
    moved = list(values)
    anchored_argv = argv
    if idx is not None:
        moved[idx] = gain
    else:
        pinned = merge_overrides(BASE_OVERRIDES, f"{key}={format_value(gain)}")
        anchored_argv = [*_without(argv, "--base-overrides"), "--base-overrides", pinned]
    try:
        scored = score_once(
            argv, lib, d / "anchor_before.json", start_overrides(_at(knobs, values)), report
        )
        rescored = score_once(
            anchored_argv, lib, d / "anchor_after.json", start_overrides(_at(knobs, moved)), report
        )
    except RuntimeError as exc:
        return _write_anchor(d, report, {**record, "error": str(exc)})
    before = scored["selected"]["quality"]["absolute_weighted_mean_units"]
    after = rescored["selected"]["quality"]["absolute_weighted_mean_units"]
    if abs(after - before) / before > IN_SAMPLE_MARGIN:
        return _write_anchor(
            d, report, {**record, "failed": {"loss_before": before, "loss_after": after}}
        )
    if idx is None:
        knobs.append(
            {
                "key": key,
                "start": shipped,
                "best": gain,
                "min": lo,
                "max": hi,
                "scale": "log",
                "start_source": "gain_anchor",
            }
        )
        moved = [*values, gain]
    else:
        knobs[idx]["best"] = gain
    report["selected"]["values"] = moved
    report["overrides"] = _set_override(report.get("overrides") or "", key, gain)
    return _write_anchor(d, report, {**record, "loss_before": before, "loss_after": after})


def _at(knobs: list[dict], values: list[float]) -> dict:
    """A report-shaped point of the knobs moved off their start, for `remote_fit.start_overrides`.

    A knob at its start needs no override, and one the search now holds (a velocity-axis
    knob on a one-velocity probe) is refused as a start override.
    """
    moved = [(k, v) for k, v in zip(knobs, values, strict=True) if v != k["start"]]
    return {"knobs": [k for k, _ in moved], "selected": {"values": [v for _, v in moved]}}


#: The post-fit checks whose failure leaves a voice unjudged, by record key and name.
POST_FIT_CHECKS = ((GAIN_ANCHOR_KEY, "gain anchor"), (TAIL_CHECK_KEY, "tail check"))


def post_fit_error(fit: dict) -> str | None:
    """`<check> failed: <reason>` for the first post-fit check that failed with an error.

    A check that does not apply records `skipped` and is judged around; one that failed has
    no result, so the verdict is refused rather than read without it.
    """
    for key, name in POST_FIT_CHECKS:
        error = (fit.get(key) or {}).get("error")
        if error:
            return f"{name} failed: {error}"
    return None


def _ran(fit: dict, key: str) -> bool:
    """Whether a post-fit check has a result on `fit`; a failed one is run again."""
    return key in fit and "error" not in fit[key]


def _write_anchor(d: Path, report: dict, record: dict) -> dict:
    report[GAIN_ANCHOR_KEY] = record
    (d / "fit.json").write_text(json.dumps(report, indent=2) + "\n")
    return report


def _round(v: float | None, digits: int = 3) -> float | None:
    return None if v is None else round(v, digits)


def _decay_db(mono: np.ndarray, sr: int) -> tuple[np.ndarray, np.ndarray]:
    """The RMS envelope every arrival and decay in the profile is read from, in dB."""
    t, env = _rms_envelope(np.asarray(mono, dtype=np.float64), sr)
    return t, np.asarray(_db(env))


def _slope(t: np.ndarray, db: np.ndarray) -> float | None:
    if t.size < TAIL_MIN_POINTS or float(np.ptp(t)) <= 0.0:
        return None
    return float(np.polyfit(t, db, 1)[0])


def _peak(t: np.ndarray, db: np.ndarray) -> int:
    return decay_origin_index(db, float(t[1] - t[0]) if t.size > 1 else 0.005)


def model_tail(mono: np.ndarray, sr: int, window_end_s: float) -> dict:
    """A rendered note's time from its peak to -60 dB re peak, and its slope past the window.

    `t60_s` runs to the first envelope point past the last one within `DECAY_RANGE_DB` of the
    peak, `reached` false where the render ended first. `late_slope_db_s` fits dB from
    @p window_end_s (render time) to there; None where the note is gone inside the window.
    """
    t, db = _decay_db(mono, sr)
    peak = _peak(t, db)
    end = usable_decay_end(db, peak)
    late = (t >= window_end_s) & (np.arange(t.size) < end)
    return {
        "t60_s": round(float(t[min(end, t.size - 1)] - t[peak]), 3),
        "reached": bool(end < t.size),
        "late_slope_db_s": _round(_slope(t[late], db[late]), 2),
    }


def reference_tail(mono: np.ndarray, sr: int, preroll_s: float) -> dict:
    """The reference's last observed decay slope, and its time to -60 dB projected along it.

    The slope is fitted over the last `TAIL_LAST_FRACTION` of the decay that stays within
    `DECAY_RANGE_DB` of the peak and, where a preroll holds a floor, `BODY_FLOOR_MARGIN_DB`
    above it. `t60_s` is None where that slope does not fall.
    """
    mono = np.asarray(mono, dtype=np.float64)
    t, db = _decay_db(mono, sr)
    peak = _peak(t, db)
    end = usable_decay_end(db, peak)
    floor = None
    n_pre = int((preroll_s - FLOOR_GUARD_S) * sr)
    if n_pre >= int(MIN_FLOOR_S * sr):
        floor = float(_db(float(np.sqrt(np.mean(mono[:n_pre] ** 2)))))
        above = np.where(db[peak:end] > floor + BODY_FLOOR_MARGIN_DB)[0]
        end = peak + int(above[-1]) + 1 if above.size else peak + 1
    n = end - peak
    if n < TAIL_MIN_POINTS:
        raise ValueError("the reference decays over too few envelope points to read a slope")
    a = end - max(TAIL_MIN_POINTS, round(n * TAIL_LAST_FRACTION))
    slope, icept = np.polyfit(t[a:end], db[a:end], 1)
    t60 = None if slope >= 0.0 else (db[peak] - DECAY_RANGE_DB - icept) / slope - t[peak]
    return {
        "last_slope_db_s": round(float(slope), 2),
        "t60_s": _round(None if t60 is None else float(t60)),
        "fit_from_s": round(float(t[a]), 3),
        "fit_to_s": round(float(t[end - 1]), 3),
        "recorded_s": round(len(mono) / sr, 3),
        "floor_db": _round(floor, 1),
    }


def tail_bound(shipped: dict, reference: dict) -> dict:
    """The slower of the shipped model's decay past the window and the reference's projected one.

    Slopes are negative dB/s, so the larger is the slower. A reference whose last slope does
    not fall projects no end, and then bounds no t60.
    """
    slopes = [
        s for s in (shipped["late_slope_db_s"], reference["last_slope_db_s"]) if s is not None
    ]
    ref_t60 = reference["t60_s"]
    return {
        "slope_db_s": max(slopes) if slopes else None,
        "t60_s": None if ref_t60 is None else max(shipped["t60_s"], ref_t60),
    }


def judge_tail(shipped: dict, candidate: dict, reference: dict) -> dict:
    """One note's tail reading: the three sides, the bound, and what the candidate broke."""
    bound = tail_bound(shipped, reference)
    late, slope, t60 = candidate["late_slope_db_s"], bound["slope_db_s"], bound["t60_s"]
    broke = []
    if late is not None and slope is not None and late > slope + TAIL_SLOPE_TOLERANCE_DB_S:
        broke.append("slope")
    if t60 is not None and candidate["t60_s"] > t60 * (1.0 + TAIL_T60_TOLERANCE):
        broke.append("t60")
    return {
        "shipped": shipped,
        "candidate": candidate,
        "reference": reference,
        "bound": bound,
        "violation": broke,
    }


def _csv_ints(text) -> list[int]:
    return [int(x) for x in str(text or "").split(",") if x.strip()]


def _tail_targets(voice: dict, fit: dict) -> list[dict]:
    """The notes the fit was scored on, each with its render placement and reference audio.

    The window end is the corpus slot the reference row is read over (`Corpus.slot_for`),
    so a module kit's is its recording's own length rather than the capture's `gate_ms`.
    """
    parts = fit.get("corpora") or [
        {
            "capture": voice["capture"],
            "timbre": voice["timbre"],
            "corpus": voice["corpus"],
            "notes": fit.get("notes", ""),
            "velocities": fit.get("velocities", ""),
        }
    ]
    out = []
    for part in parts:
        corpus = _corpus(part["corpus"], part["timbre"])
        notes = _csv_ints(part.get("notes")) or (
            [voice["drum_note"]] if "drum_note" in voice else list(corpus.notes)
        )
        for note in notes:
            for vel in _csv_ints(part.get("velocities")) or list(corpus.velocities):
                path = corpus.renders.get((note, vel))
                if path is None:
                    continue
                if not Path(path).exists():
                    raise ValueError(f"no reference audio for {part['capture']} n{note}v{vel}")
                out.append(
                    {
                        "capture": part["capture"],
                        "note": note,
                        "velocity": vel,
                        "played": corpus.note_map.get(note, note),
                        "program": int(part.get("program", voice.get("program", 0))),
                        "bank": int(part.get("bank", voice.get("bank", 0)) or 0),
                        "channel": corpus.channel - 1,
                        "rig": model_rig(corpus.rig),
                        "sr": corpus.sample_rate,
                        "onset_s": corpus.preroll_s,
                        "gate_s": corpus.gate_for(note, vel),
                        "window_s": corpus.slot_for(note, vel),
                        "reference": str(path),
                    }
                )
    if not out:
        raise ValueError("no reference audio for the fitted notes")
    return out


#: What the tail render child needs of a target.
_RENDER_KEYS = (
    "played",
    "velocity",
    "program",
    "bank",
    "channel",
    "rig",
    "sr",
    "onset_s",
    "gate_s",
)


def render_tails(targets: list[dict], overrides: str, lib: Path) -> list[np.ndarray]:
    """Each target rendered mono to `TAIL_RENDER_CAP_S` past its note-on, under @p overrides.

    A child process, since the library reads its tuning overrides when it loads.
    """
    _check_pin()
    env = {**os.environ, "SONARE_LIB_PATH": str(lib)}
    env.pop("SONARE_TUNING_OVERRIDES", None)
    if overrides:
        env["SONARE_TUNING_OVERRIDES"] = overrides
    with tempfile.TemporaryDirectory(prefix="tail_") as tmp:
        spec, out = Path(tmp) / "spec.json", Path(tmp) / "tails.npz"
        spec.write_text(json.dumps([{k: t[k] for k in _RENDER_KEYS} for t in targets]))
        cmd = PYTHON + [str(Path(__file__).resolve()), "_tail_render", str(spec), str(out)]
        proc = subprocess.run(cmd, env=env, capture_output=True, text=True, check=False)
        if proc.returncode != 0 or not out.exists():
            raise RuntimeError(f"tail render failed: {proc.stderr.strip()[-500:]}")
        with np.load(out) as got:
            return [got[f"r{i}"] for i in range(len(targets))]


def tail_render_main(spec: str, out: str) -> int:
    """The `render_tails` child: render each job in the spec file and save them as one npz."""
    from render_model import render_model
    from smf import Note, write_smf

    arrays = {}
    for i, job in enumerate(json.loads(Path(spec).read_text())):
        seconds = job["onset_s"] + TAIL_RENDER_CAP_S
        smf = write_smf(
            [Note(job["played"], job["velocity"], job["onset_s"], job["gate_s"])],
            program=job["program"],
            bank=job["bank"],
            channel=job["channel"],
            end_pad=max(0.0, seconds - job["onset_s"] - job["gate_s"]),
        )
        audio = render_model(smf, seconds, job["sr"], rig=job["rig"])
        arrays[f"r{i}"] = to_mono(audio).astype(np.float32)
    np.savez(out, **arrays)
    return 0


def _reference_mono(path: str) -> tuple[np.ndarray, int]:
    audio, sr = read_wav(path)
    return to_mono(audio), sr


def tail_check(voice: dict, fit: dict, lib: Path) -> dict:
    """Whether the fit made a note ring past its scored window longer than anything observed.

    Past each capture's scored window the candidate's decay may be no slower than the slower
    of the shipped model's there and the reference's last slope projected forward. The check
    is post-fit rather than a hold in the search because the ring knobs act inside the window
    too. A fit that moved nothing is `skipped`; a measurement that fails is recorded as
    `error`, which `post_fit_error` turns into an unjudged voice.
    """
    if not fit.get("overrides"):
        return {"skipped": "no value moved"}
    try:
        targets = _tail_targets(voice, fit)
        base = reach_copies(BASE_OVERRIDES, voice)
        candidate = merge_overrides(base, reach_copies(fit["overrides"], voice))
        shipped_audio = render_tails(targets, base, lib)
        candidate_audio = render_tails(targets, candidate, lib)
        rows = []
        for target, s, c in zip(targets, shipped_audio, candidate_audio, strict=True):
            ref, ref_sr = _reference_mono(target["reference"])
            end = target["onset_s"] + target["window_s"]
            rows.append(
                {
                    "capture": target["capture"],
                    "note": target["note"],
                    "velocity": target["velocity"],
                    "window_end_s": round(target["window_s"], 4),
                    **judge_tail(
                        model_tail(s, target["sr"], end),
                        model_tail(c, target["sr"], end),
                        reference_tail(ref, ref_sr, target["onset_s"]),
                    ),
                }
            )
    except HarnessMoved:
        raise
    except (RuntimeError, OSError, ValueError, KeyError) as exc:
        return {"error": str(exc)}
    return {
        "window_source": "corpus slot",
        "cap_s": TAIL_RENDER_CAP_S,
        "violated": any(r["violation"] for r in rows),
        "rows": rows,
    }


def _fmt(v: float | None, spec: str) -> str:
    return "n/a" if v is None else format(v, spec)


def tail_violation(record: dict | None) -> str | None:
    """The verdict's reason for a tail check that found a note ringing past its bound."""
    row = next((r for r in (record or {}).get("rows", []) if r["violation"]), None)
    if row is None:
        return None
    c, b = row["candidate"], row["bound"]
    return (
        f"ring past the observed window ({row['capture']} n{row['note']}v{row['velocity']}: "
        f"slope {_fmt(c['late_slope_db_s'], '+.1f')} vs bound {_fmt(b['slope_db_s'], '+.1f')} "
        f"dB/s, t60 {c['t60_s']:.2f} vs {_fmt(b['t60_s'], '.2f')} s)"
    )


def run_voice(voice: dict, root: Path, build_dir: str, per_knob: int) -> dict:
    d = root / voice["slug"]
    d.mkdir(parents=True, exist_ok=True)
    (d / "voice.json").write_text(json.dumps(voice, indent=2) + "\n")
    harness = harness_lock.locked_digest(("refit",))
    try:
        result = _judge_voice(voice, d, build_dir, per_knob)
    except HarnessMoved as exc:
        result = {"slug": voice["slug"], "decision": "stopped", "why": str(exc)}
    result["harness_digest"] = harness
    (d / "verdict.json").write_text(json.dumps(result, indent=2) + "\n")
    return result


def unshipped_pins(pinned: list[dict], shipped: dict[str, float]) -> list[str]:
    """The pins whose value is not what the library ships, as `key value (ships s)`."""
    out = []
    for p in pinned:
        ships = shipped.get(p["key"])
        if ships is not None and format_value(float(p["value"])) != format_value(ships):
            out.append(f"{p['key']} {p['value']} (ships {format_value(ships)})")
    return out


def refuse_stale_start(voice: dict, fits: list[dict], shipped: dict[str, float]) -> None:
    """Refuse a judge of fits that started from values the library no longer ships: an
    adoption is judged against what ships, so such a voice is refitted from its shipped start."""
    stale = stale_starts(fits, shipped)
    if stale:
        raise RuntimeError(
            f"{voice['slug']}: its fits started from values the library no longer ships "
            f"({'; '.join(stale)}); refit it from the shipped start"
        )


def _retire_pre(d: Path) -> None:
    """Move a recorded pre and its per-capture readings aside, so the pre is measured again."""
    stale = d / "stale"
    stale.mkdir(exist_ok=True)
    for path in sorted(d.glob("pre*.json")) + sorted(d.glob("pre*.log")):
        path.rename(stale / path.name)


def _judge_voice(voice: dict, d: Path, build_dir: str, per_knob: int) -> dict:
    _check_pin()
    pre, fit, post = d / "pre.json", d / "fit.json", d / "post.json"
    lib = _tuning_lib(build_dir)
    own_fit = json.loads(fit.read_text()) if fit.exists() else None
    if (own_fit or {}).get("knobs"):
        refuse_stale_start(voice, [own_fit], _catalogue(voice, lib).defaults)
    if pre.exists():
        recorded = (json.loads(pre.read_text()).get("baseline") or {}).get("pinned") or []
        if recorded and unshipped_pins(recorded, _catalogue(voice, lib).defaults):
            _retire_pre(d)
    if not pre.exists():
        _check_pin()
        check_base(voice, lib)
        units = {u for t in gate_patches(voice) for u in chain_of(t, struct_copies())}
        base = baseline_pins(voice, own_fit, registry_history(units))
        gate_audit.compare_voice(
            voice,
            pre,
            lib,
            base["overrides"],
            baseline=base,
            base_overrides=reach_copies(BASE_OVERRIDES, voice),
        )
    if not fit.exists():
        _first_fit(voice, d, build_dir, per_knob)
    fit_report = json.loads(fit.read_text())
    if not post.exists():
        if fit_report.get("level_unscored") and not _ran(fit_report, GAIN_ANCHOR_KEY):
            fit_report = anchor_gain(voice, d, build_dir, fit_report, lib, per_knob)
            if failed := post_fit_error(fit_report):
                return {"slug": voice["slug"], "decision": "stopped", "why": failed}
            if "loss_after" in fit_report.get(GAIN_ANCHOR_KEY, {}):
                # Per-capture parts kept to resume an audit were measured before the rewrite.
                for part in d.glob(f"{post.stem}.*.json"):
                    part.unlink()
        _check_pin()
        gate_audit.compare_voice(
            voice,
            post,
            lib,
            reach_copies(fit_report.get("overrides") or "", voice),
            base_overrides=reach_copies(BASE_OVERRIDES, voice),
        )
    if not _ran(fit_report, TAIL_CHECK_KEY):
        fit_report[TAIL_CHECK_KEY] = tail_check(voice, fit_report, lib)
        fit.write_text(json.dumps(fit_report, indent=2) + "\n")
    if failed := post_fit_error(fit_report):
        return {"slug": voice["slug"], "decision": "stopped", "why": failed}
    result = {
        "slug": voice["slug"],
        **verdict(
            json.loads(pre.read_text()),
            fit_report,
            json.loads(post.read_text()),
            gate_only=bool(voice.get("gate_only")),
            unjudged=unmeasured(voice),
            floor_of=gate_floors(voice),
            own_note=voice.get("drum_note"),
        ),
    }
    prefit = d / "prefit.json"
    if prefit.exists():
        got = json.loads(prefit.read_text())
        for key in (
            "raised_from_zero",
            "raised_far",
            "prefit_weights",
            "no_own_term",
            "user_zero",
            "skipped",
            "refused",
        ):
            if got.get(key):
                renamed = {"no_own_term": "red_without_own_term", "skipped": "prefit_skipped"}
                result[renamed.get(key, key)] = got[key]
    if SPEC:
        result["spec"] = {"path": SPEC, "knobs": SPEC_KNOBS}
    if WEIGHTS:
        result["weights"] = dict(WEIGHTS)
    return result


def writable(report: dict, values: list[float], held: frozenset[str] = frozenset()) -> list[float]:
    """The values as the write-back would land them: a switch is never written, and a
    value the gate cannot judge is held, so both stay at their shipped values."""
    return [
        _shipped(k) if switch_field(k["key"].partition(".")[2]) or _held(k, v, held) else v
        for k, v in zip(report["knobs"], values)
    ]


def overrides_for(report: dict, values: list[float]) -> str:
    return ",".join(
        f"{k['key']}={format_value(v)}"
        for k, v in zip(report["knobs"], values)
        if format_value(v) != format_value(_shipped(k))
    )


def gate_load(readings: list[dict]) -> float:
    """Mean of each bounded statistic over its limit: lower is closer to the reference."""
    ratios = [
        r["value"] / r["limit"] for r in readings if r["value"] is not None and r["limit"] > 0
    ]
    return sum(ratios) / len(ratios) if ratios else float("inf")


def gate_floors(voice: dict):
    """A function from a reading's key (`<capture>:<dimension>`) to the floor under its bound.

    The gate's own `floor` for the dimension when it carries the key (a stored 0 is a floor
    of 0), else `dimension_floor` over the gate's `reference_spread`.
    """
    gates = {g.get("capture"): g for g in voice.get("gates") or []}
    loaded: dict[str, dict] = {}

    def gate_of(capture: str) -> dict:
        capture = capture or voice.get("capture") or ""
        if not capture:
            return {}
        if capture not in loaded:
            g = gates.get(capture) or {}
            path = Path(g["gate"]) if g.get("gate") else REFERENCE_DIR / f"{capture}_gate.json"
            loaded[capture] = json.loads(path.read_text())
        return loaded[capture]

    def floor_of(key: str) -> float:
        capture, _, dim = key.rpartition(":")
        gate = gate_of(capture)
        bound = (gate.get("bounds") or {}).get(dim)
        if bound is None:
            raise ValueError(f"{key} holds no bound, so it has no floor: the gate does not read it")
        if "floor" in bound:
            return bound["floor"]
        return dimension_floor(dim, gate.get("reference_spread"))[0]

    return floor_of


def floor_movement(pre: list[dict], post: list[dict], floor_of) -> list[dict]:
    """Each gated statistic read in both compares: its readings, floor and |pre| - |post|.

    A positive `moved` is an improvement; rows with no reading on either side are skipped.
    """
    before = {(r["key"], r["stat"]): r for r in pre}
    out = []
    for r in post:
        b = before.get((r["key"], r["stat"]))
        if b is None or b["value"] is None or r["value"] is None:
            continue
        out.append(
            {
                "key": r["key"],
                "stat": r["stat"],
                "before": b["value"],
                "after": r["value"],
                "floor": floor_of(r["key"]),
                "moved": abs(b["value"]) - abs(r["value"]),
            }
        )
    return out


def unscorable_worse(pre: list[dict], post: list[dict], dims, floor_of) -> list[dict]:
    """The statistics of the dimensions in `dims` that worsened past their floor, pre to post."""
    dims = set(dims)
    moves = floor_movement(pre, post, floor_of)
    return _worse_rows([m for m in moves if m["key"].rpartition(":")[2] in dims])


def own_rows_worse(pre: dict, post: dict, note: int, floor_of) -> list[dict]:
    """The fitted note's own rows that worsened past their dimension's floor, pre to post.

    A kit gate reduces over every note of the kit, so one note's row can worsen
    without moving its statistic; a single-note fit is read on its own rows too. Only a
    dimension the capture's gate reads (a key of `post`'s gate readings) is a row: an
    excused dimension's printed number is evidence about nothing.
    """
    missing = [name for name, body in (("pre", pre), ("post", post)) if "note_rows" not in body]
    if missing:
        raise ValueError(
            f"{' and '.join(missing)} recorded no per-note rows; re-measure them to judge note {note}"
        )
    gated = {r["key"] for r in (post.get("gate") or {}).get("readings") or []}
    out = []
    for capture, rows in post["note_rows"].items():
        before = {
            (r["note"], r["velocity"]): r for r in (pre.get("note_rows") or {}).get(capture, [])
        }
        for r in rows:
            b = before.get((r["note"], r["velocity"]))
            if r["note"] != note or b is None:
                continue
            for dim, after in r.items():
                if dim in ("note", "velocity") or dim not in b:
                    continue
                key = f"{capture}:{dim}"
                if key not in gated:
                    continue
                floor = floor_of(key)
                if abs(after) - abs(b[dim]) > floor:
                    out.append(
                        {
                            "key": key,
                            "note": note,
                            "velocity": r["velocity"],
                            "before": round(b[dim], 4),
                            "after": round(after, 4),
                            "floor": round(floor, 4),
                        }
                    )
    return out


def _worse_rows(moves: list[dict]) -> list[dict]:
    """The statistics that worsened past their floor, as the rows a verdict records."""
    return [
        {
            "key": m["key"],
            "stat": m["stat"],
            "before": round(m["before"], 4),
            "after": round(m["after"], 4),
            "floor": round(m["floor"], 4),
        }
        for m in moves
        if -m["moved"] > m["floor"]
    ]


def along_the_path(voice: dict, d: Path, lib: Path, report: dict, tag: str) -> dict | None:
    """The furthest point of the search the gate accepts, found by bisection.

    The search walks away from the shipped values one improvement at a time, and a
    bound the objective does not weigh is crossed somewhere along that walk; the
    points before it are the loss's improvements the gate allows. A point is
    accepted when no bound is newly exceeded, the summed excess did not grow, the
    gate load fell and no gated statistic worsened past its floor. The point the
    bisection returns must also improve one statistic past its floor, or the
    result says `improves: False`; `refused_point` is the nearest visited point past it.
    """
    path = report.get("path") or []
    if not path:
        return None
    pre_body = json.loads((d / "pre.json").read_text())
    pre = pre_body["gate"]["readings"]
    own_note = voice.get("drum_note")
    pre_sum, pre_over = _excess(pre)
    pre_load = gate_load(pre)
    floor_of = gate_floors(voice)
    checked: dict[int, dict] = {}

    def accepted(i: int) -> bool:
        values = writable(report, path[i]["values"], unmeasured(voice))
        out = d / f"path_{tag}_{path[i]['eval']}.json"
        if not out.exists():
            gate_audit.compare_voice(
                voice,
                out,
                lib,
                reach_copies(overrides_for(report, values), voice),
                base_overrides=reach_copies(BASE_OVERRIDES, voice),
            )
        post_body = json.loads(out.read_text())
        post = post_body["gate"]["readings"]
        post_sum, post_over = _excess(post)
        moves = floor_movement(pre, post, floor_of)
        worse = _worse_rows(moves)
        # The verdict's own-row rule, so the path accepts nothing the verdict would keep.
        own = [] if own_note is None else own_rows_worse(pre_body, post_body, own_note, floor_of)
        newly = post_over - pre_over
        grew = bool(newly) or post_sum > pre_sum + 1e-9
        load_fell = gate_load(post) < pre_load
        within = not grew and load_fell
        ok = within and not worse and not own
        checked[i] = {
            "eval": path[i]["eval"],
            "loss": path[i]["loss"],
            "accepted": ok,
            "load": gate_load(post),
            "values": values,
            "file": out.name,
            "newly_over": sorted(f"{k} {s}" for k, s in newly),
            "bounds_ok": within,
            "excess_grew": grew,
            "load_fell": load_fell,
            "worse": worse,
            "own_row_worse": own,
            "better_count": sum(m["moved"] > m["floor"] for m in moves),
        }
        return ok

    # The shipped start is the origin, not a candidate: its gate load equals pre's, so it is
    # never "accepted", and the nearest refused point is the first one past it.
    starts = [k["start"] for k in report.get("knobs") or []]
    origin = 0 if starts and list(path[0]["values"]) == starts else -1
    lo, hi = origin, len(path)
    if accepted(len(path) - 1):
        lo = len(path) - 1
    else:
        hi = len(path) - 1
        while hi - lo > 1:
            mid = (lo + hi) // 2
            if accepted(mid):
                lo = mid
            else:
                hi = mid
    tried = [checked[i] | {"values": None} for i in sorted(checked)]
    refused = None
    if hi < len(path):
        assert hi in checked, "the nearest refused point was never visited"
        refused = checked[hi] | {"values": None}
    found = {"accepted": None, "tried": tried, "pre_load": pre_load, "refused_point": refused}
    if lo > origin:
        found["accepted"] = checked[lo]
        found["improves"] = checked[lo]["better_count"] > 0
    return found


#: The fit term that carries each gated dimension. A dimension the gate holds and the
#: objective weighs too little is how a fit improves its loss while breaking a bound,
#: so a trade is first refitted with these terms weighted up. `stereo` has no term.
#: A tuple names the terms that read one dimension in different tone classes; the
#: ones the fit's class weighs are raised.
GATE_TERMS = {
    "stretch": "cents",
    "decay": "slope",
    "partial_tilt": "slope",
    "damper": "env",
    "attack": "arrival",
    "balance": "balance",
    "centroid_pct": "bright",
    "tnr": "tnr",
    "vel_range": "velspan",
    "onset": "onset",
    "onset_settle": "onset",
    "register": "level",
    "aftersound": "tail",
    "doubling": "tail",
    "body": "body",
    "attack_hf": "hfshare",
    "attack_hf_swing": ("hfdyn", "modedyn"),
    "crest": "crest",
}
#: The same for a drum note, whose objective is the percussion term set. `level`
#: and `dyn` are absent: a module note is one velocity, and both need a contrast.
PERCUSSION_GATE_TERMS = {
    "vel_range": "velspan",
    "band_tilt": "band",
    "band_shape": "bandrms",
    "band_decay": "bdecay",
    "ring": "ring",
    "tonality": "tonal",
    "tilt_rise": "rise",
    "centroid_pct": "bright",
    "attack": "env",
    "crest": "crest",
}


def reweighed(
    report: dict, newly: list[str], *, percussive: bool = False
) -> dict[str, float] | None:
    weights = dict(report.get("fit_profile", {}).get("weights") or {})
    table = PERCUSSION_GATE_TERMS if percussive else GATE_TERMS
    # Readings are keyed `<capture>:<dimension>`.
    dims = {d.split()[0].rpartition(":")[2] for d in newly}
    terms: set[str] = set()
    for d in dims:
        named = table.get(d, ())
        named = (named,) if isinstance(named, str) else named
        named = tuple(t for t in named if WEIGHTS.get(t) != 0.0)  # an explicit 0 stays
        weighed = [t for t in named if weights.get(t, 0.0) > 0.0]
        terms.update(weighed or named[:1])
    if not terms:
        return None
    # Only the raised terms: the rest resolve to the same class defaults unasked, and
    # naming one the probe cannot compute (a level with no contrast) is refused.
    return {t: max(2.0 * weights.get(t, 0.0), 1.0) for t in terms}


def _improves(found: dict | None) -> bool:
    """Whether the search found an accepted point that moves a statistic past its floor."""
    return bool(found and found["accepted"] and found["improves"])


def _kept_for(found: dict | None) -> tuple[str, dict | None]:
    """Why a settled trade was kept, and the nearest refused point whose evidence says so.

    `refused_point` is None when the search had no path, so the fit's own endpoint is the only
    point there is.
    """
    if found is None:
        return "bound", None
    if found["accepted"]:
        return "under_floor", found.get("refused_point")
    refused = found.get("refused_point")
    past_floor = refused and (refused["worse"] or refused.get("own_row_worse"))
    if refused and refused["bounds_ok"] and past_floor:
        return "floor", refused
    if refused and not refused["excess_grew"] and not past_floor:
        # Refused only because the gate load did not fall: no move worth counting.
        return "under_floor", refused
    return "bound", refused


def resolve_voice(d: Path, build_dir: str, per_knob: int, *, refit: bool = True) -> dict | None:
    """Settle a trade by the furthest point along the search the gate accepts.

    Failing that on the fit itself, the fit is repeated once with the terms carrying
    the broken bounds weighed up, and its own path is searched the same way. With
    neither, the shipped values are kept. Without `refit`, a repeat not already on
    disk is not run and the trade stays open for `resolve`.
    """
    ver = json.loads((d / "verdict.json").read_text())
    if ver["decision"] != "trade" or ver.get("resolved"):
        return None
    lib = _tuning_lib(build_dir)
    voice = json.loads((d / "voice.json").read_text())
    report = json.loads((d / "fit.json").read_text())
    attempts = []
    found = along_the_path(voice, d, lib, report, "fit")
    attempts.append({"fit": "fit.json", **(found or {"accepted": None})})
    chosen = ("fit.json", found) if _improves(found) else None
    last = found
    if chosen is None:
        weights = reweighed(report, ver["newly_over"], percussive="drum_note" in voice)
        prior = report.get("fit_profile", {}).get("weights") or {}
        if weights is not None:
            fit_path = d / "fit_r1.json"
            refused = None
            if not fit_path.exists() and not refit:
                attempts.append({"fit": "fit_r1.json", "weights": weights, "pending": True})
                ver["attempts"] = attempts
                (d / "verdict.json").write_text(json.dumps(ver, indent=2) + "\n")
                return ver
            if not fit_path.exists():
                try:
                    _fit(voice, fit_path, build_dir, per_knob, weights)
                except RuntimeError:
                    # A raised term the probe cannot read (a tail band past every note) is
                    # refused by the fit itself; that leaves the shipped values.
                    refused = _refusal(fit_path.with_suffix(".log"))
            # A raised term the default profile never weighed is intended: the red
            # dimension's own measure is raised whatever weight it started at.
            from_zero = sorted(t for t in weights if not prior.get(t, 0.0) > 0.0)
            if from_zero:
                ver["raised_from_zero"] = sorted({*ver.get("raised_from_zero", []), *from_zero})
            if refused is not None:
                attempts.append({"fit": "fit_r1.json", "weights": weights, "refused": refused})
            else:
                again = json.loads(fit_path.read_text())
                found = along_the_path(voice, d, lib, again, "r1")
                attempts.append(
                    {"fit": "fit_r1.json", "weights": weights, **(found or {"accepted": None})}
                )
                last = found or last
                if _improves(found):
                    chosen = ("fit_r1.json", found)
    if chosen is None:
        kept_for, refused = _kept_for(last)
        if kept_for == "floor":
            why = (
                f"the next point of the search (eval {refused['eval']}) worsens a statistic "
                f"past its floor ({ver['why']})"
            )
        elif kept_for == "under_floor" and (last or {}).get("accepted"):
            why = "no statistic past its floor: the furthest point the gate accepts moves none"
        elif kept_for == "under_floor":
            why = (
                f"gate load not lower: the nearest point of the search (eval {refused['eval']}) "
                "grows no row and worsens none past its floor, but its mean load does not fall"
            )
        else:
            why = f"no point of the search kept every bound ({ver['why']})"
        ver.update(decision="kept", kept_for=kept_for, refused_point=refused, why=why)
    else:
        name, found = chosen
        point = found["accepted"]
        ver.update(
            decision="adopt",
            fit=name,
            values=point["values"],
            why=f"furthest point the gate accepts along {name} (eval {point['eval']}, loss "
            f"{point['loss']:.4f}); gate load {found['pre_load']:.3f} -> {point['load']:.3f}",
        )
    ver["attempts"] = attempts
    ver["resolved"] = True
    (d / "verdict.json").write_text(json.dumps(ver, indent=2) + "\n")
    return ver


#: A voice's judged state, re-created by `rejudge` from the fits on disk.
_JUDGED = ("pre.", "post.", "path_")


def rejudge_voice(voice: dict, root: Path, build_dir: str) -> dict:
    """Re-measure one voice's pre, post and verdict over the fits already on disk.

    A trade is settled along those fits' paths; one that needs the reweighed repeat
    is left open for `resolve`.
    """
    d = root / voice["slug"]
    if not (d / "fit.json").exists():
        raise RuntimeError(f"{voice['slug']}: no fit.json under {root} to re-judge")
    fits = [json.loads(p.read_text()) for p in (d / "fit.json", d / "fit_r1.json") if p.exists()]
    refuse_stale_start(voice, fits, _catalogue(voice, _tuning_lib(build_dir)).defaults)
    ver = d / "verdict.json"
    was = json.loads(ver.read_text())["decision"] if ver.exists() else "unjudged"
    for path in d.iterdir():
        if path.name.startswith(_JUDGED) or path == ver:
            path.unlink()
    result = run_voice(voice, root, build_dir, per_knob=0)
    if result["decision"] == "trade":
        result = resolve_voice(d, build_dir, 0, refit=False) or result
    why = f"(was {was}) {result['why']}"
    if (result.get("attempts") or [{}])[-1].get("pending"):
        why += "; the reweighed fit is not on disk, run resolve"
    return {**result, "why": why}


def _by_row(path: Path) -> dict[tuple[str, str], dict]:
    return {(r["key"], r["stat"]): r for r in json.loads(path.read_text())["gate"]["readings"]}


def blocking_rows(d: Path, voice: dict, ver: dict) -> list[dict]:
    """The gated rows that stopped a settled trade, read from its pre compare and the refused point.

    The refused point is the nearest point of the search past the accepted one, recorded in the
    verdict; a search with no path has only the fit's own endpoint (`post.json`). A `bound`
    verdict names the rows that point pushed over or further over (`why: "bound"`), a `floor` verdict the
    rows it worsened past their floor (`why: "floor"`). Each names its gate, dimension and
    statistic, the readings before and after, the bound, and the floor under it; a fitted
    note's own row refused at that point names `n<note>v<vel>` as its statistic, with no bound.
    """
    refused = ver.get("refused_point")
    pre = _by_row(d / "pre.json")
    post = _by_row(d / (refused["file"] if refused else "post.json"))
    if ver["kept_for"] == "floor":
        names, why = [f"{w['key']} {w['stat']}" for w in refused["worse"]], "floor"
    elif refused:
        # Over at the refused point and further over than at pre: newly over, or grown past it.
        grew = [
            f"{k} {s}"
            for (k, s), r in post.items()
            if r.get("over")
            and r.get("excess", 0.0) > (pre.get((k, s)) or {}).get("excess", 0.0) + 1e-9
        ]
        names, why = sorted(grew), "bound"
    else:
        names, why = ver["newly_over"], "bound"
    floor_of = gate_floors(voice)
    rows = []
    for name in names:
        key, stat = name.rsplit(" ", 1)
        capture, _, dim = key.rpartition(":")
        before, after = pre.get((key, stat)) or {}, post[(key, stat)]
        rows.append(
            {
                "gate": capture or voice["capture"],
                "dimension": dim,
                "statistic": stat,
                "before": None if before.get("value") is None else round(before["value"], 4),
                "after": round(after["value"], 4),
                "bound": after["limit"],
                "floor": round(floor_of(key), 4),
                "why": why,
            }
        )
    if ver["kept_for"] == "floor":
        # A fitted note's own row has no bound: it is read against its dimension's floor alone.
        for w in refused.get("own_row_worse") or []:
            capture, _, dim = w["key"].rpartition(":")
            rows.append(
                {
                    "gate": capture or voice["capture"],
                    "dimension": dim,
                    "statistic": f"n{w['note']}v{w['velocity']}",
                    "before": w["before"],
                    "after": w["after"],
                    "bound": None,
                    "floor": w["floor"],
                    "why": "floor",
                }
            )
    return rows


def adopt(root: Path, only: set[str]) -> int:
    """Write every `adopt` verdict's values into the program tables; record every fit.

    A trade `resolve` kept for a bound or a floor is recorded `blocked`, with the rows that
    blocked it; one kept for moving nothing past its floor is recorded `kept`; a trade not
    yet resolved, and a stopped voice, are not recorded.
    """
    records = fits_mod.load()
    per_patch: dict[str, list[tuple[str, float]]] = {}
    per_family: dict[int, list[tuple[str, float]]] = {}
    per_drum: dict[int, list[tuple[str, float]]] = {}
    recorded = 0
    for d in sorted(p for p in root.iterdir() if (p / "verdict.json").exists()):
        ver = json.loads((d / "verdict.json").read_text())
        if only and ver["slug"] not in only:
            continue
        if ver["decision"] in ("trade", "stopped"):
            continue
        voice = json.loads((d / "voice.json").read_text())
        report = json.loads((d / ver.get("fit", "fit.json")).read_text())
        settled = ver["decision"] == "kept" and ver.get("resolved")
        if settled and "kept_for" not in ver:
            raise RuntimeError(
                f"{ver['slug']}: the verdict predates the floor rule (no kept_for); "
                f"run rejudge --only {ver['slug']}, then resolve"
            )
        blocked = settled and ver["kept_for"] != "under_floor"
        outcome = "adopted" if ver["decision"] == "adopt" else "blocked" if blocked else "kept"
        if outcome == "adopted":
            knobs = [
                SimpleNamespace(tunable=k["key"], file=None, start_value=_shipped(k))
                for k in report["knobs"]
            ]
            values = ver.get("values") or report["selected"]["values"]
            named, drums, families, other = patch_field_assignments(knobs, values)
            for note, fields in drums.items():
                per_drum.setdefault(note, []).extend(fields)
            for patch, fields in named.items():
                per_patch.setdefault(patch, []).extend(fields)
            for family, fields in families.items():
                per_family.setdefault(family, []).extend(fields)
            if other:
                print(f"{voice['slug']}: reported only, no write site: {', '.join(other)}")
        if voice.get("provisional_off_layer"):
            report = {
                **report,
                "provisional_off_layer": True,
                "provisional_oracle": voice["provisional_oracle"],
            }
        if outcome == "adopted" and ver.get("in_sample"):
            report = {**report, "in_sample": True}
        unit, entry = fits_mod.record_fit(
            report,
            capture=voice["capture"],
            timbre=voice["timbre"],
            outcome=outcome,
            reason="" if outcome == "adopted" else ver["why"],
            blocking=blocking_rows(d, voice, ver) if blocked else None,
        )
        records[unit] = entry
        recorded += 1
    edited = write_patch_fields(per_patch)
    edited.update(write_family_fields(per_family, edited))
    edited.update(write_drum_fields(per_drum, edited))
    for path, text in edited.items():
        path.write_text(text)
        print(f"wrote {path.relative_to(REPO_ROOT)}")
    fits_mod.save(records)
    adopted = len(per_patch) + len(per_family) + len(per_drum)
    print(f"{recorded} fit(s) recorded in {fits_mod.FITS_PATH.name}, {adopted} unit(s) adopted")
    return 0


def report(root: Path) -> int:
    rows = [json.loads(p.read_text()) for p in sorted(root.glob("*/verdict.json"))]
    for r in rows:
        if r["decision"] == "stopped":
            print(f"{r['decision']:6} {r['slug']:40} {r['why']}")
            continue
        held = "-" if r["held_out_gain"] is None else f"{r['held_out_gain']:+.3f}"
        pre, post = r["excess"]
        zero = r.get("raised_from_zero")
        print(
            f"{r['decision']:6} {r['slug']:40} moved {r['moved']:3}  held {held:>7}  "
            f"excess {pre:6.3f} -> {post:6.3f}  {r['why']}"
            + (f"  [raised from zero weight: {', '.join(zero)}]" if zero else "")
        )
    counts = {d: sum(r["decision"] == d for r in rows) for d in ("adopt", "kept", "trade")}
    print(f"{len(rows)} verdict(s): " + ", ".join(f"{n} {d}" for d, n in counts.items()))
    return 0


def _drain(futures: dict, jobs: int) -> int:
    """Print each voice's outcome as it lands; stop when the first round all failed alike.

    One voice's failure must not stop the rest, but a first round where every
    voice failed with the same message is the pass itself failing (a dirty
    tree, a missing build), and the remaining hours would repeat it.
    """
    first: list[str | None] = []
    for fut in as_completed(futures):
        name = futures[fut]
        try:
            r = fut.result()
            if r is not None:
                print(f"{r['decision']:6} {name}: {r['why']}", flush=True)
            first.append(None)
        except (RuntimeError, OSError, ValueError, KeyError) as exc:
            print(f"error  {name}: {exc}", flush=True)
            first.append(str(exc))
        if len(first) == max(1, jobs) and first[0] is not None and len(set(first)) == 1:
            for pending in futures:
                pending.cancel()
            print(
                f"stopping: the first {len(first)} voices all failed with: {first[0]}", flush=True
            )
            return 1
    return 0


def main() -> int:
    if sys.argv[1:2] == ["_tail_render"]:
        return tail_render_main(*sys.argv[2:4])
    global _PIN
    harness_lock.lock(("refit",))
    _PIN = harness_lock.digest(("autofit",))
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("cmd", choices=("plan", "run", "rejudge", "resolve", "report", "adopt"))
    ap.add_argument("--banks", choices=("capitals", "variations", "kits"), default="capitals")
    ap.add_argument("--only", default="", help="comma-separated voice slugs")
    ap.add_argument("--jobs", type=int, default=2, help="voices fitted at once")
    ap.add_argument("--build-dir", default="build-autofit")
    ap.add_argument("--evals-per-knob", type=int, default=EVALS_PER_KNOB)
    ap.add_argument("--out", default="", help="results directory (default: keyed by objective)")
    ap.add_argument(
        "--compare-overrides",
        help="check one fixed patch against shipped values with run --only SLUG --lib LIB --out NEW_DIR",
    )
    ap.add_argument(
        "--lib",
        default="",
        help="fit and compare against this prebuilt BUILD_TUNING=ON shared library (autofit's --lib) "
        "instead of --build-dir",
    )
    ap.add_argument(
        "--allow-dirty-src",
        action="store_true",
        help="pass autofit's --allow-dirty-src: fit against an uncommitted src/ edit of your own",
    )
    ap.add_argument(
        "--base-overrides",
        default="",
        dest="base_overrides",
        metavar="K=V,...|@FILE",
        help="engine constants held fixed under every fit and gate comparison (autofit's "
        "--base-overrides); the fit refuses a key it also searches or one the library "
        "does not know",
    )
    ap.add_argument(
        "--spec",
        default="",
        metavar="FILE",
        help="a knob spec JSON for every fit (autofit's --spec) in place of the auto spec "
        "limited to the patch; recorded in each verdict",
    )
    ap.add_argument(
        "--start-overrides",
        default="",
        dest="start_overrides",
        metavar="K=V,...|@FILE",
        help="where named search knobs start in every fit (autofit's --start-overrides); the "
        "pre reading and the verdict stay against the shipped values",
    )
    ap.add_argument(
        "--joint",
        action="store_true",
        help="fit each melodic voice against every capture its gates name at once "
        "(autofit's repeated --corpus), each held out on its own notes; without it a voice "
        "is fitted against its own capture alone. Has no effect on kits",
    )
    ap.add_argument(
        "--allow-off-layer",
        action="store_true",
        help="fit a voice that has no capture on the layer policy.json aims its slot at against "
        "its own off-layer capture. By default it is refused; the fit is recorded as provisional "
        "and names the oracle",
    )
    ap.add_argument(
        "--weights",
        default="",
        metavar="TERM=W,...|@FILE",
        help="loss-term weights given to every fit as its own --w-<term> flags (autofit's); the "
        "first fit's reweighing starts from them instead of the class defaults, and a term "
        "given 0 is never raised, even when its gate dimension is red. Recorded in each verdict",
    )
    ap.add_argument(
        "--oracle-cache",
        default="",
        metavar="DIR",
        help="numeric oracle caches for every fit (autofit's --oracle-cache): written where the "
        "corpus is present, read in its place on a host that holds no capture audio",
    )
    args = ap.parse_args()
    global COMPARE_OVERRIDES
    COMPARE_OVERRIDES = args.compare_overrides or ""
    if args.compare_overrides is not None:
        if (
            args.cmd != "run"
            or args.banks != "capitals"
            or not args.only.strip()
            or "," in args.only
            or not args.lib
            or not args.out
            or not COMPARE_OVERRIDES.strip()
        ):
            ap.error("--compare-overrides requires run --only SLUG --lib LIB --out NEW_DIR")
        if any(
            (
                args.base_overrides,
                args.start_overrides,
                args.spec,
                args.joint,
                args.allow_off_layer,
                args.oracle_cache,
            )
        ):
            ap.error("--compare-overrides needs the default on-layer patch and local corpus")
    global ALLOW_DIRTY_SRC, JOINT, ALLOW_OFF_LAYER, ORACLE_CACHE
    ORACLE_CACHE = str(Path(args.oracle_cache).resolve()) if args.oracle_cache else ""
    ALLOW_DIRTY_SRC = args.allow_dirty_src
    JOINT = args.joint
    ALLOW_OFF_LAYER = args.allow_off_layer
    global BASE_OVERRIDES, WEIGHTS
    try:
        BASE_OVERRIDES = load_base_overrides(args.base_overrides)
        WEIGHTS = load_weights(args.weights)
    except ValueError as exc:
        ap.error(str(exc))
    global SPEC, SPEC_KNOBS, START_OVERRIDES
    try:
        START_OVERRIDES = load_start_overrides(args.start_overrides)
        if args.spec:
            SPEC = str(Path(args.spec).resolve())
            SPEC_KNOBS = [
                e.get("tunable") or f"{e['file']}:{e['pattern']}" for e in load_spec(Path(SPEC))
            ]
    except (ValueError, OSError) as exc:
        ap.error(str(exc))
    global PREBUILT_LIB
    if args.lib:
        if not Path(args.lib).is_file():
            ap.error(f"--lib {args.lib!r} is not a file")
        PREBUILT_LIB = str(Path(args.lib).resolve())
    only = {s.strip() for s in args.only.split(",") if s.strip()}
    root = Path(args.out) if args.out else run_root(objective_digest())

    if args.cmd == "report":
        return report(root)
    if args.cmd == "adopt":
        return adopt(root, only)
    if args.cmd == "resolve":
        dirs = [p for p in sorted(root.iterdir()) if (p / "verdict.json").exists()]
        dirs = [p for p in dirs if not only or p.name in only]
        with ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
            futures = {
                pool.submit(resolve_voice, p, args.build_dir, args.evals_per_knob): p.name
                for p in dirs
            }
            return _drain(futures, args.jobs)
    todo, skipped = plan(args.banks)
    if only:
        todo = [v for v in todo if v["slug"] in only]
    if COMPARE_OVERRIDES:
        if len(todo) != 1:
            ap.error("the selected voice has no eligible GM fit plan")
        try:
            root.mkdir(parents=True, exist_ok=False)
        except FileExistsError:
            ap.error("candidate comparisons require a new --out directory")
        result = run_voice(todo[0], root, args.build_dir, args.evals_per_knob)
        print(f"{result['decision']} {result['slug']}: {result['why']}")
        return int(result["decision"] == "stopped")
    for line in undeclared_lines(todo):
        print(line, file=sys.stderr)
    if args.cmd == "rejudge":
        missing = sorted(only - {v["slug"] for v in todo})
        if not only or missing:
            print(f"rejudge takes --only slugs this --banks plan lists; not planned: {missing}")
            return 2
        with ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
            futures = {pool.submit(rejudge_voice, v, root, args.build_dir): v["slug"] for v in todo}
            return _drain(futures, args.jobs)
    if args.cmd == "plan":
        for v in todo:
            grid = (
                f"drum note {v['drum_note']}, judged by {len(v['gates'])} gates"
                if "drum_note" in v
                else f"notes {v['notes']} held {v['validate_notes']} vel {v['velocities']}"
            )
            if v.get("fit_on"):
                grid += f", fit on {', '.join(p['capture'] for p in v['fit_on'])}"
            if v.get("joint"):
                grid += f", joint over {', '.join(p['capture'] for p in v['joint'])}"
            if v.get("provisional_off_layer"):
                grid += ", provisional: fitted against an off-layer oracle"
            for d in v.get("joint_dropped") or []:
                grid += f"; not joint: {d['capture']} ({d['reason']})"
            print(f"fit   {v['slug']:40} {v['patch']:24} {v['capture']} {grid}")
        for s in skipped:
            print(f"skip  {s['slug']:40} {s['reason']}")
        print(f"{len(todo)} to fit, {len(skipped)} skipped; results under {root}")
        return 0
    root.mkdir(parents=True, exist_ok=True)
    with ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        futures = {
            pool.submit(run_voice, v, root, args.build_dir, args.evals_per_knob): v["slug"]
            for v in todo
        }
        return _drain(futures, args.jobs)


if __name__ == "__main__":
    sys.exit(main())
