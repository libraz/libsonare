"""Serve directories of audio renders as an A/B listening page.

    python tools/audition/serve.py [<audition-dir> ...]

Opens a browser on a page that plays every version of a take from one
transport, so switching between them is instant. Two renders compared by
stopping one and starting the other are compared across a gap of a second or
two, which is long enough for the ear to lose what it was holding; here they
run together and the switch costs nothing.

A switch seeks back to the start by default, so the attack is the first thing
heard. Turning that off leaves the versions sample-aligned instead — the switch
becomes a plain gain change on a sound that never stopped, which is what a
sustain or a decay has to be compared on.

More than one directory can be served at once, and the page gets a control to
move between them. Each is a separate instrument or a separate experiment: a
piano set and a harpsichord set have different takes and different references,
so they are separate sets rather than one long list, and one server serves both.

WHICH SIDE OF THE COMPARISON IS SOUNDING IS THE PAGE'S FIRST JOB. Each source
role owns a colour — the library's renders in one, the reference in the other —
and it holds on the switch, on the banner above the transport, on both pictures
and on every note the page has taken. One key swaps between the two sides.

WHAT WAS HEARD IS SAID ON THE PAGE. Two answers at a time, in a listener's own
words rather than in the names of the parameters underneath, and "not sure" is
always a third. Each note lands as a line of JSON under the scratch root next to
what was sounding when it was written. Nothing has to be exported, found and
pasted somewhere, which is the trip most of what gets heard never made.

WHAT IS SOUNDING IS ADDRESSABLE. Every set, take and version has an address —
`#<set>/<take>/<version>` — which the page rewrites as it is navigated, and the
per-set form is printed below on startup. A listening report that names the
wrong render is worse than none, and once several sets of one instrument are up
at once, each holding a reference, an unmodified build and a few candidate
settings, nobody can be sure from memory which one they heard.

ONE SERVER, FOR AS LONG AS THE WORK LASTS. The set list is rebuilt on every
request for it, so a set rendered after the server started shows up on a
refresh; and starting this again while it is running does not start a second
one, it opens a browser on the first. Between them there is never a reason to
pick a different port, which is what stops a tuning session ending with a row of
servers each showing a subset of the renders.

WHAT IS SERVED, AND WHAT IS NOT. Given no directory, the sets are discovered
under the scratch root the rest of the harness uses — `.cache/voicematch/` in
the checkout, or wherever `SONARE_VOICEMATCH_ROOT` points. None of it is
committed, which matters for anyone who has only cloned the repository: there
is nothing there until they render something, and the reference side cannot be
rendered at all without the commercial plugin it captures. So a set holding a
single version of each take is expected rather than broken, and the page turns
the comparison controls off for it and plays instead. Nothing here requires a
reference to exist.

The directory needs a `manifest.json` naming the takes and their versions. If
there is none, one is inferred from the layout — each subdirectory is a take
and each WAV inside it is a version of it — so a directory somebody assembled
by hand still opens.

Nothing here is specific to any instrument or to this repository: point it at
any directory of renders. Only the standard library is used, so it runs from
any interpreter without an environment.
"""

from __future__ import annotations

import argparse
import datetime
import hashlib
import http.server
import json
import os
import re
import signal
import socketserver
import sys
import tempfile
import threading
import urllib.error
import urllib.parse
import urllib.request
import uuid
import webbrowser
from pathlib import Path
from typing import ClassVar

APP_DIR = Path(__file__).resolve().parent
#: The page itself, as `yarn build` in `web/` writes it: `index.html` and its
#: hashed bundles under `assets/`.
WEB_DIR = APP_DIR / "web" / "dist"
#: What to run when the page has not been built.
BUILD_HINT = "yarn --cwd tools/audition/web install && yarn --cwd tools/audition/web build"
sys.path.insert(0, str(APP_DIR.parent))
sys.path.insert(0, str(APP_DIR))

import heard
import wizard
from _repo import REPO_ROOT
from heard import BANK_VERSIONS, oracle_flag, unit_facts

AUDIO_SUFFIXES = (".wav", ".flac", ".mp3", ".ogg", ".m4a", ".aac")
#: The scratch root the whole harness renders into, and the one `capture.py`
#: reads. Untracked on purpose — the reference side of a comparison is captured
#: from a commercial plugin and cannot be redistributed — so a fresh clone finds
#: nothing here, which is a supported state rather than a failure.
#: Resolved, because `discover` resolves what it finds and `set_id` compares a
#: set's parent against this: one symlink anywhere above the checkout and the
#: two spellings stop matching, which would rename every set silently.
SCRATCH_ROOT = (
    Path(os.environ.get("SONARE_VOICEMATCH_ROOT") or REPO_ROOT / ".cache" / "voicematch")
    .expanduser()
    .resolve()
)
#: Searched under the scratch root, in order. The second form is for a root that
#: holds one set directly rather than a directory of them.
FALLBACK_GLOBS = ("audition/*", "audition", "*/audition")

#: The bank view's source, generated by `tools/voicematch/status.py` and
#: committed. Read per request like the set index, so a refresh after
#: `make voice-status-refresh` shows the new stages.
BANK_PATH = REPO_ROOT / "tools" / "voice-status.json"

#: Which slot of the map a page is of, and what its reference was allowed to be.
#: Both tracked, both read per request and never written into a render: a page
#: rendered in June is still the page of a slot whose policy moved in September,
#: and a manifest carrying a copy would say the old answer until somebody spent
#: an hour of plugin time re-rendering audio that did not change. Same reason
#: the tier is resolved when `status.py` prints rather than baked into
#: `voice-status.json`.
POLICY_PATH = REPO_ROOT / "tools" / "voicematch" / "policy.json"
CAPTURE_DIR = REPO_ROOT / "tools" / "voicematch" / "capture"

#: Which source class answers which layer is `tools/voicematch/policy.py`, and
#: it is imported rather than spelled again here: the same rule now decides
#: which capture answers a voice, and two readings of it would disagree
#: silently. That module imports only the standard library, so it does not cost
#: this server the numpy-free start the rest of the tools tree would.

#: Where the page writes what a listener said, one file of JSON lines per voice.
#: Under the scratch root rather than in the tree: a listening note is taken
#: against renders that are themselves untracked, and a note whose subject no
#: longer exists is worse than no note. Append-only, so two tabs open on two
#: voices cannot lose each other's lines.
FEEDBACK_ROOT = SCRATCH_ROOT / "feedback"

#: A listener can hold down a key on a textarea; nothing here needs more room
#: than a paragraph, and an unbounded read from a local socket is still a way to
#: fill a disk by accident.
MAX_FEEDBACK_BYTES = 64 * 1024


def feedback_path(set_id: str) -> Path | None:
    """The log file for a set, or None if the name could not be one.

    Sanitised rather than looked up in `Sets`, because the page is usable
    against any directory of renders and a set served by something else is still
    entitled to a log. `..` and an empty name are the two spellings that would
    escape the directory, and both come back as None.
    """
    name = re.sub(r"[^a-zA-Z0-9._-]+", "-", set_id or "").strip("-.")
    if not name:
        return None
    return FEEDBACK_ROOT / f"{name}.jsonl"


def read_feedback(path: Path) -> list[dict]:
    """Every entry in a log, skipping any line that is not one.

    A truncated final line is what a crash mid-append leaves, and dropping it is
    the whole recovery: the file is a log rather than a document.
    """
    try:
        text = path.read_text()
    except OSError:
        return []
    out: list[dict] = []
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            entry = json.loads(line)
        except ValueError:
            continue
        if isinstance(entry, dict):
            out.append(entry)
    return out


#: Verdicts worst first. The order is what a one-glance marker has to show: a
#: voice that barely sounds outranks anything about its colour, so a list of
#: 180 entries marks each with the worst thing said about it rather than the
#: last. Kept in step with the tree's verdict labels in `i18n.js`.
GRADE_ORDER = ("broken", "wrong-instrument", "off", "acceptable", "ok")


def feedback_index() -> dict[str, dict]:
    """Per set: how much has been said about it, and the worst of it.

    The picker and the bank both list every voice, and "has anybody listened to
    this one" is the fact neither could answer — the log is one file per voice
    and reading 180 of them one request at a time is not a thing a list does.
    Scanned per request like the set index, so a note taken in one tab shows up
    in another's list on a refresh.
    """
    out: dict[str, dict] = {}
    for path in sorted(FEEDBACK_ROOT.glob("*.jsonl")):
        entries = read_feedback(path)
        if not entries:
            continue
        grades = [str(e.get("grade") or "") for e in entries]
        worst = next((g for g in GRADE_ORDER if g in grades), "")
        out[path.stem] = {
            "n": len(entries),
            "worst": worst,
            # A preference ranks candidates and carries no verdict, so it is
            # counted apart: a voice with three preferences and no grade has
            # been listened to hard and judged not at all.
            "prefer": sum(1 for e in entries if e.get("tag") == "prefer"),
            "last": max((str(e.get("at") or "") for e in entries), default=""),
            # `oracle_flag` is the one rule, shared with heard.py's per-note flag.
            "off_reference": sum(1 for e in entries if oracle_flag(e.get("conditions") or {})),
        }
    return out


def append_feedback(path: Path, entry: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("a", encoding="utf-8") as fh:
        fh.write(json.dumps(entry, ensure_ascii=False) + "\n")


def drop_feedback(path: Path, entry_id: object) -> bool:
    """Undo one note: rewrite the log without the line whose entry carries `entry_id`.

    Every other line is kept byte for byte, malformed ones included, and the
    file is replaced atomically so a crash leaves the old log or the new one.
    Returns False, writing nothing, where no entry has that id.
    """
    if not isinstance(entry_id, str) or not entry_id:
        return False
    try:
        data = path.read_bytes()
    except OSError:
        return False
    lines = re.findall(rb"[^\n]*\n|[^\n]+", data)
    for n, raw in enumerate(lines):
        try:
            found = json.loads(raw)
        except ValueError:
            continue
        if isinstance(found, dict) and found.get("id") == entry_id:
            del lines[n]
            break
    else:
        return False
    fd, tmp = tempfile.mkstemp(dir=path.parent, prefix=f".{path.name}.")
    try:
        with os.fdopen(fd, "wb") as fh:
            fh.write(b"".join(lines))
        os.replace(tmp, path)
    except BaseException:
        Path(tmp).unlink(missing_ok=True)
        raise
    return True


def read_bank() -> dict:
    """Where every voice in the bank stands, or an empty bank if none is generated.

    A clone that has never run the generator, and any use of this page against a
    directory of renders outside this repository, both land here. The page drops
    the bank view rather than showing an error: it is a second view of a tool
    whose first view works without it.
    """
    try:
        bank = json.loads(BANK_PATH.read_text())
    except (OSError, ValueError):
        return {"voices": []}
    # What each slot is aimed at and the version that ships, resolved here for
    # the same reason a page's provenance is: both are tracked facts that move
    # on their own, and the generated file deliberately carries neither.
    policy = _read_json(POLICY_PATH)
    facts = registry_facts()
    voices = [v for v in bank.get("voices") or [] if isinstance(v, dict)]
    for voice in voices:
        voice["target"] = slot_target(policy, voice, voices)
        patch = voice.get("patch") or ""
        if patch in facts:
            voice["ships"] = {"unit": patch, "version": facts[patch][0], "date": facts[patch][1]}
    return bank


def drum_names() -> dict[str, str]:
    """The GM drum map, note number to instrument name.

    A kit is one part holding forty-odd instruments, so a kit page's "which
    slot" has a second level the melodic pages do not: the note IS the
    instrument. Imported from the table the rest of the harness names drums
    from rather than mirrored here -- a second copy of a map is a copy that
    disagrees — and empty where this is serving a directory outside the
    repository, which costs the names and nothing else.
    """
    tools = REPO_ROOT / "tools" / "voicematch"
    if str(tools) not in sys.path:
        sys.path.append(str(tools))
    try:
        from gm_names import GM_DRUM_NAMES
    except ImportError:
        return {}
    return {str(note): name for note, name in GM_DRUM_NAMES.items()}


def _calibration():
    """The module that owns the registry, or None where it cannot be read.

    Imported rather than parsed, so the refusal of an unlabelled setting is
    enforced in one place. None where this is serving a directory outside the
    repository, which costs the words and nothing else — a page whose buttons
    fall back to their own keys is the state before any of this existed.
    """
    tools = REPO_ROOT / "tools" / "voicematch"
    if str(tools) not in sys.path:
        sys.path.append(str(tools))
    try:
        import calibration
    except ImportError:
        return None
    return calibration


def recorded_variants(slug: str) -> dict:
    """The named settings recorded for one voice, by name."""
    calibration = _calibration()
    if calibration is None:
        return {}
    try:
        table = calibration.load()
    except (ValueError, OSError):
        return {}
    return {v.name: v for v in table.get(slug, [])}


def scope_sources(manifest: dict) -> bool:
    """Give every model render of a manifest written before `scope` its boundary.

    A first-generation page marked a rig-cleared render `path: "direct"`, or only
    by its `-di` key; that is the `instrument` scope, and every other model
    render went down the shipped path, which is `product`. The scope is an axis
    rather than a choice, so the switch needs it to keep the two in separate
    blocks. References carry none. Read-side only: the file is not rewritten.
    """
    sources = manifest.get("sources")
    if not isinstance(sources, dict):
        return False
    changed = False
    for key, src in sources.items():
        if not isinstance(src, dict) or src.get("role") != "model":
            continue
        legacy = src.pop("path", None)
        if "scope" not in src:
            direct = legacy == "direct" or key.endswith("-di")
            src["scope"] = "instrument" if direct else "product"
            changed = True
        changed = changed or legacy is not None
    return changed


def label_sources(manifest: dict, slug: str) -> bool:
    """Give every version the words its button needs.

    Two things, both resolved per request for the same reason the slot is: they
    are tracked facts that move on their own, and the hundred and eighty-odd
    pages already rendered were written before any of them existed. Re-rendering
    one to read its own button is hours of audio for a sentence.

    - `title` and `desc`, in both languages, for a version the registry names.
    - `detail` with any override string taken off it. A listener shown the knob
      answers about the knob, and every page rendered so far carries it.

    A manifest that already carries the words keeps them — a render says what
    the setting was when it was made — and anything the registry does not name
    (the unmodified build, a reference, a `--variant` typed at a shell) keeps
    whatever it had.
    """
    sources = manifest.get("sources")
    calibration = _calibration()
    if not isinstance(sources, dict) or calibration is None:
        return False
    variants = recorded_variants(slug)
    changed = False
    for key, src in sources.items():
        if not isinstance(src, dict):
            continue
        direct = key.endswith("-di")
        detail = src.get("detail")
        if isinstance(detail, str) and detail:
            plain = calibration.strip_overrides(detail)
            if plain != detail:
                src["detail"] = plain
                changed = True
        found = variants.get(key[:-3] if direct else key)
        if not found or src.get("title"):
            continue
        src.update(calibration.source_text(found, direct=direct))
        changed = True
    return changed


def _read_json(path: Path) -> dict:
    """A JSON object, or an empty one wherever the file is missing or broken.

    Every caller below is adding context to a page that works without it, so a
    policy file somebody is midway through editing costs the context rather than
    the page.
    """
    try:
        loaded = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}
    return loaded if isinstance(loaded, dict) else {}


def capture_facts(capture_id: str) -> dict:
    """Where a reference came from, from the definition and its local overlay.

    Two files and the split is deliberate: the tracked definition classifies the
    source — module, dedicated instrument, or sample library — and the untracked
    `<id>.local.json` names the product. The class is the fact a listener needs
    and the identity is the one that may not be committed, so a clone without the
    overlay still gets told what kind of thing it is hearing.
    """
    cfg = _read_json(CAPTURE_DIR / f"{capture_id}.json")
    if not cfg:
        return {}
    local = _read_json(CAPTURE_DIR / f"{capture_id}.local.json")
    return {
        "id": capture_id,
        "label": cfg.get("label") or capture_id,
        "source_class": cfg.get("source_class") or "",
        "product": local.get("label") or "",
        "dry": bool(cfg.get("dry", True)),
        "room": cfg.get("room") or "",
    }


def _layers():
    """The module that owns the layer rule, or None outside the repository.

    Same shape as `_calibration`: imported rather than mirrored, because the
    rule decides both which capture answers a voice and whether the one that
    did is the right kind. None costs this server the provenance block and
    nothing else, which is the state before any of it existed.
    """
    tools = REPO_ROOT / "tools" / "voicematch"
    if str(tools) not in sys.path:
        sys.path.append(str(tools))
    try:
        import policy
    except ImportError:
        return None
    return policy


def wanted_layer(policy: dict, program: int, kit: bool, bank: int = 0) -> dict:
    """Which kind of reference this slot is aimed at, and why. See `policy.py`."""
    layers = _layers()
    return layers.wanted_layer(policy, program, kit, bank) if layers else {}


def provenance(voice: dict, ident: str) -> dict:
    """Which slot of the map this page is of, and where its reference came from.

    The two are one question. A page names a program and plays a reference, and
    nothing on it used to say whether that reference is the kind of thing the
    slot is supposed to be aimed at — so forty slots whose target is the module
    are auditioned against a sample library's idea of the same sound, which
    sounds like a finished voice and is a gap. `state` is that comparison:

    `aimed`         the reference answers the layer the policy asks for
    `off-target`    it cannot — the slot wants the module and this is not it
    `unclassified`  the capture says nothing about what answered it
    `declined`      the policy holds this address to have no usable reference
    `uncaptured`    nothing covers this slot yet
    """
    if not isinstance(voice, dict):
        return {}
    policy = _read_json(POLICY_PATH)
    program = voice.get("program")
    if not isinstance(program, int):
        return {}
    kit = bool(voice.get("kit"))
    bank = voice.get("bank")
    want = wanted_layer(policy, program, kit, bank if isinstance(bank, int) else 0)
    declined = declined_for(policy, {**voice, "slug": ident})
    capture = capture_facts(voice.get("capture") or "") if voice.get("capture") else {}

    layers = _layers()
    if capture:
        cls = capture["source_class"]
        if not cls:
            state = "unclassified"
        # Both directions, not just a machine slot answered by a recording: a
        # slot aimed at an instrument and answered by the module is the same
        # mistake read the other way, and it used to report as `aimed`.
        elif layers and not layers.answers_layer(cls, want):
            state = "off-target"
        else:
            state = "aimed"
    elif isinstance(declined, dict):
        state = "declined"
    else:
        state = "uncaptured"

    out = {"state": state, "want": want}
    if kit:
        # A kit's unit of work is the drum note, not the kit: `bank-versions`
        # versions each of `d000`-`d127` separately and a verdict on "the kit"
        # cannot be attributed to any of them.
        out["drum_names"] = drum_names()
    if capture:
        out["capture"] = capture
    if isinstance(declined, dict):
        # The address's own name on the machine, which is the one place the GS
        # map is written down as data rather than as a comment beside a patch.
        out["declined"] = {
            "names": declined.get("names") or "",
            "carries": declined.get("carries") or "",
            "reason": declined.get("reason") or "",
        }
    out.update(approximation(policy, ident))
    return out


def declined_for(policy: dict, voice: dict, voices: list[dict] | None = None) -> dict | None:
    """The `no_reference` entry for a slot, found at either address of its patch.

    The policy keys one entry per patch, never per address: a GS variation's
    Bank-Select-MSB row and its GM2 LSB row are one patch, and a second entry
    under the alias would be a copy free to disagree. So a slot not named
    there is looked up again through any other voice the bank reports with the
    same program and patch.
    """
    table = policy.get("no_reference") or {}
    found = table.get(voice.get("slug") or "")
    if isinstance(found, dict) or not voice.get("patch") or voice.get("kit"):
        return found if isinstance(found, dict) else None
    if voices is None:
        voices = read_bank_voices()
    for other in voices:
        if (
            other is not voice
            and not other.get("kit")
            and other.get("program") == voice.get("program")
            and other.get("patch") == voice.get("patch")
            and isinstance(table.get(other.get("slug") or ""), dict)
        ):
            return table[other["slug"]]
    return None


def read_bank_voices() -> list[dict]:
    """The bank's voices as generated, without the per-request additions."""
    try:
        voices = json.loads(BANK_PATH.read_text()).get("voices") or []
    except (OSError, ValueError):
        return []
    return [v for v in voices if isinstance(v, dict)]


def approximation(policy: dict, ident: str) -> dict:
    """Whether this slot is knowingly answered by another voice, or answers one.

    Nothing downstream can tell an approximation from an unfinished voice, so a
    page of either kind says so where the slot is named.
    """
    table = policy.get("approximated") or {}
    out: dict = {}
    mine = table.get(ident)
    if isinstance(mine, dict):
        out["approximated"] = {
            "answered_by": mine.get("answered_by") or "",
            "reason": mine.get("reason") or "",
        }
    answers = sorted(
        slot
        for slot, row in table.items()
        if isinstance(row, dict) and row.get("answered_by") == ident
    )
    if answers:
        out["answers"] = answers
    return out


def slot_target(policy: dict, voice: dict, voices: list[dict]) -> dict:
    """The bank row's half of `provenance`: what the slot is aimed at, compactly.

    The bank lists every voice at once, so it carries the policy branch, the
    verdict on the capture and the class of source that answered it, and leaves
    the product name and the reasons to the page of the voice itself.
    """
    program = voice.get("program")
    if not isinstance(program, int):
        return {}
    ident = voice.get("slug") or ""
    bank = voice.get("bank") if isinstance(voice.get("bank"), int) else 0
    want = wanted_layer(policy, program, bool(voice.get("kit")), bank)
    capture = voice.get("capture") or ""
    cls = (_read_json(CAPTURE_DIR / f"{capture}.json").get("source_class") or "") if capture else ""
    layers = _layers()
    if capture:
        if not cls:
            state = "unclassified"
        elif layers and not layers.answers_layer(cls, want):
            state = "off-target"
        else:
            state = "aimed"
    elif declined_for(policy, voice, voices) is not None:
        state = "declined"
    else:
        state = "uncaptured"
    out = {
        "branch": want.get("branch") or "",
        "timbre": want.get("timbre") or "",
        "state": state,
        "source_class": cls,
    }
    out.update(approximation(policy, ident))
    return out


#: The bank registry as it stands, parsed once per change of the file: it is
#: two megabytes and every set in the index is compared against it.
_REGISTRY: dict = {"stamp": None, "raw": {}, "digest": "", "facts": {}}
#: Set once every committed revision of the registry has been hashed, which
#: takes seconds and runs beside the server rather than in front of a request.
_HISTORY_READY = threading.Event()
#: Ship states already worked out, keyed by what decides them.
_SHIPS: dict[tuple, dict] = {}


def registry_facts() -> dict[str, tuple[int, str]]:
    """`heard.unit_facts` over the cached registry."""
    bank_registry()
    return _REGISTRY["facts"]


def bank_registry() -> tuple[dict, str]:
    """The current registry and the digest a library built from it embeds."""
    try:
        stamp = BANK_VERSIONS.stat().st_mtime_ns
    except OSError:
        return {}, ""
    if _REGISTRY["stamp"] != stamp:
        raw = BANK_VERSIONS.read_bytes()
        try:
            parsed = json.loads(raw)
        except ValueError:
            return {}, ""
        _REGISTRY.update(
            stamp=stamp,
            raw=parsed,
            digest=hashlib.sha256(raw).hexdigest(),
            facts=unit_facts(parsed.get("units") or {}),
        )
        _SHIPS.clear()
    return _REGISTRY["raw"], _REGISTRY["digest"]


def read_registry_history() -> None:
    """Hash every committed registry, so an older render's digest can be named."""
    claims = _signoff()
    if claims is not None:
        claims.registry_at("", BANK_VERSIONS)
    _HISTORY_READY.set()


def _signoff():
    """The module owning the bank-state rule, or None outside the repository."""
    tools = REPO_ROOT / "tools" / "voicematch"
    if str(tools) not in sys.path:
        sys.path.append(str(tools))
    try:
        import signoff
    except ImportError:
        return None
    return signoff


#: The unmodified build, at the shipped boundary first. A candidate is never
#: what ships, so it is never what this is asked of.
BASELINE_KEYS = ("model", "model-di")


def render_units(manifest: dict) -> list[str]:
    """The versioned units a set's baseline render is made of.

    A melodic voice is its patch. A kit has no patch, and its unit of work is
    the drum note, so it is every note any take strikes.
    """
    voice = manifest.get("voice") or {}
    if voice.get("kit"):
        notes = {
            n.get("note")
            for item in manifest.get("items") or []
            for n in ((item.get("meta") or {}).get("notes") or [])
            if isinstance(n, dict)
        }
        return [f"d{n:03d}" for n in sorted(x for x in notes if isinstance(x, int))]
    patch = voice.get("patch") or ""
    return [patch] if patch else []


def shipping(manifest: dict) -> dict:
    """Whether a set's unmodified render is what the library ships today.

    `current` the render's bank is today's for every unit it is made of;
    `stale` one of those units moved after it, so the page plays an older
    voice; `unverified` neither can be shown -- no digest was embedded and
    only dates are left, or a shared engine unit moved since; `checking` the
    committed registries are still being read. A render with an embedded
    digest is judged by `signoff.bank_state`, the rule a sign-off is held to;
    one without falls back to the date rule `heard.py` dates notes by.
    """
    sources = manifest.get("sources") or {}
    key = next((k for k in BASELINE_KEYS if k in sources), None)
    registry, current = bank_registry()
    units = render_units(manifest)
    if key is None or not registry or not units:
        return {}
    digest = next(
        (
            ((item.get("evidence") or {}).get(key) or {})
            .get("path", {})
            .get("bank_registry_digest")
            for item in manifest.get("items") or []
            if ((item.get("evidence") or {}).get(key) or {}).get("path")
        ),
        None,
    )
    rendered = str(manifest.get("generated") or "")[:10]
    now_units = registry.get("units") or {}
    facts = registry_facts()
    out = {
        "source": key,
        "rendered": rendered,
        "units": [
            {
                "unit": u,
                "version": facts[u][0],
                "date": facts[u][1],
                "note": _last_note(now_units, u),
            }
            for u in units
            if u in facts
        ],
    }
    cache_key = (digest, rendered, tuple(units))
    if cache_key in _SHIPS:
        return {**out, **_SHIPS[cache_key]}
    claims = _signoff()
    if digest and claims is not None:
        if digest != current and not _HISTORY_READY.is_set():
            return {**out, "state": "checking", "reasons": []}
        state, reasons, then = claims.bank_state(
            digest, units, BANK_VERSIONS, current=(registry, current)
        )
        verdict = {"state": state, "reasons": reasons, "then": then.get("units") or {}}
    else:
        verdict = _dated(units, rendered, facts, now_units)
    # Every bump since the render, with its note: a bump can be a re-fit or a
    # change to what the fingerprint covers with no value moved, and only the
    # note tells a listener which.
    verdict["since"] = [
        {"unit": u, "version": h.get("version"), "date": h.get("date"), "note": h.get("note") or ""}
        for u in units
        for h in (now_units.get(u) or {}).get("history") or []
        if isinstance(h, dict)
        and (
            (h.get("version") or 0) > verdict["then"][u]
            if u in verdict["then"]
            else str(h.get("date") or "") > rendered
        )
    ]
    _SHIPS[cache_key] = verdict
    return {**out, **verdict}


def _last_note(units: dict, unit: str) -> str:
    history = [h for h in (units.get(unit) or {}).get("history") or [] if isinstance(h, dict)]
    return str(history[-1].get("note") or "") if history else ""


def _dated(units: list[str], rendered: str, facts: dict, now_units: dict) -> dict:
    """The date rule, for a render that embedded no registry digest."""
    if not rendered:
        return {"state": "unverified", "reasons": ["the render is undated"], "then": {}}
    moved = [u for u in units if u in facts and facts[u][1] > rendered]
    if moved:
        return {
            "state": "stale",
            "reasons": [
                f"{u} moved on {facts[u][1]}, after the render on {rendered}" for u in moved
            ],
            "then": {},
        }
    shared = max(
        (
            str(h.get("date") or "")
            for u in now_units.values()
            if isinstance(u, dict) and u.get("kind") == "shared"
            for h in u.get("history") or []
            if isinstance(h, dict)
        ),
        default="",
    )
    reasons = [f"the render on {rendered} recorded no bank digest; only dates were compared"]
    if shared > rendered:
        reasons.append(f"a shared engine unit moved on {shared}")
    return {"state": "unverified", "reasons": reasons, "then": {}}


def infer_manifest(root: Path) -> dict:
    """Build a manifest from a directory that has none.

    A subdirectory holding two or more audio files is a take whose versions are
    those files. A directory of loose files is one take per file, which gives a
    page that plays rather than compares — still useful, and honest about
    having nothing to compare against.
    """
    items = []
    for sub in sorted(p for p in root.iterdir() if p.is_dir()):
        tracks = {
            p.stem: str(p.relative_to(root))
            for p in sorted(sub.iterdir())
            if p.suffix.lower() in AUDIO_SUFFIXES
        }
        if tracks:
            items.append({"id": sub.name, "label": sub.name, "tracks": tracks})
    loose = [
        p for p in sorted(root.iterdir()) if p.is_file() and p.suffix.lower() in AUDIO_SUFFIXES
    ]
    for p in loose:
        items.append({"id": p.stem, "label": p.stem, "tracks": {p.stem: p.name}})
    return {
        "title": root.name,
        "notes": "Inferred from the directory layout; no manifest.json was found.",
        "items": items,
    }


def read_manifest(root: Path) -> dict:
    explicit = root / "manifest.json"
    if explicit.exists():
        try:
            loaded = json.loads(explicit.read_text())
        except (OSError, ValueError) as err:
            print(f"unreadable manifest: {explicit}: {err}", file=sys.stderr)
            return {}
        return loaded if isinstance(loaded, dict) else {}
    return infer_manifest(root)


#: Leaf names that say nothing about which set a directory holds.
GENERIC_NAMES = ("audition", "renders", "out")


def set_id(root: Path, scratch: Path | None = None) -> str:
    """A short URL-safe name for a set, and the one its links carry.

    Taken from the parent directory when the leaf says nothing, so that two sets
    both written to a directory called `audition` are still told apart by the
    directory holding them — except directly under the scratch root, where the
    parent is the scratch root and names the harness rather than the set.
    """
    name = root.name
    if name in GENERIC_NAMES and root.parent not in (root, scratch or SCRATCH_ROOT):
        name = root.parent.name
    return re.sub(r"[^a-zA-Z0-9._-]+", "-", name).strip("-") or "set"


def take_dirs(root: Path) -> set[Path]:
    """The directories a set's own manifest names as holding its takes."""
    mf = root / "manifest.json"
    if not mf.exists():
        return set()
    try:
        manifest = json.loads(mf.read_text())
    except (OSError, ValueError):
        return set()
    out: set[Path] = set()
    for item in manifest.get("items", []):
        for rel in (item.get("tracks") or {}).values():
            parent = (root / rel).parent.resolve()
            if parent != root:
                out.add(parent)
    return out


def is_set(root: Path) -> bool:
    """Whether this directory holds renders of its own.

    A manifest settles it. Without one the layout does: a directory whose
    subdirectories hold audio, or which holds loose audio itself, is a set, and
    one holding neither is a container.
    """
    if (root / "manifest.json").exists():
        return True
    try:
        return bool(infer_manifest(root).get("items"))
    except OSError:
        return False


def expand(root: Path) -> list[Path]:
    """A named directory, or the sets inside it when it is a directory of sets.

    One level, and only when the directory is not a set itself. A run that
    renders several voices writes one set per voice under a root, and naming
    that root is the obvious way to ask for all of them — without this it is
    reported as empty, which is true of the root and false of what is in it.
    """
    if not root.is_dir() or is_set(root):
        return [root]
    inside = [p for p in sorted(root.iterdir()) if p.is_dir() and is_set(p)]
    return inside or [root]


def discover(paths: list[str], scratch: Path | None = None) -> list[Path]:
    """The directories to serve: the ones named, else whatever the scratch root holds."""
    if paths:
        named = [Path(p).expanduser().resolve() for p in paths]
        return [q for q in dict.fromkeys(r for p in named for r in expand(p)) if not is_probe(q)]
    found: list[Path] = []
    for pattern in FALLBACK_GLOBS:
        found += [
            p.resolve() for p in sorted((scratch or SCRATCH_ROOT).glob(pattern)) if p.is_dir()
        ]
    unique = list(dict.fromkeys(found))
    # A directory a set's manifest names as one of its own takes is part of that
    # set, not a set beside it. The default output directory is the parent of
    # every named one, so `audition/*` matches a set's take directories as
    # readily as it matches the sets: a kit set of six takes came out as six
    # play-only "sets" of two versions each -- and the kit set itself was gone,
    # dropped by the leaf rule below for being their parent.
    claimed: set[Path] = set()
    for p in unique:
        claimed |= take_dirs(p)
    unique = [p for p in unique if p not in claimed]
    # A directory with a manifest is a set whatever it contains. One without is
    # a set only if it is a leaf: two of these globs can match a directory and
    # its parent, and a parent holding no renders of its own would otherwise put
    # a name in the picker that plays nothing.
    return [
        p
        for p in unique
        if not is_probe(p)
        and ((p / "manifest.json").exists() or not any(p in other.parents for other in unique))
    ]


def is_probe(path: Path) -> bool:
    """Whether this set is a measurement run rather than something to listen to.

    A component-isolation run renders a voice with parts of it switched off. It
    is a legitimate thing to produce and a nonsense thing to put on a picker
    beside the real pages of the same voice, where it reads as another candidate
    version. The flag is in the manifest rather than in the path so a probe
    named explicitly on the command line is still skipped.
    """
    if not (path / "manifest.json").exists():
        return False
    return bool(read_manifest(path).get("probe"))


def assign_id(root: Path, taken: dict | set, scratch: Path | None = None) -> str:
    """The set's id, suffixed `-2`, `-3` ... until it is not one of `taken`.

    Two directories with the same leaf name would otherwise shadow each other,
    and the second would silently never be reachable.
    """
    ident = base = set_id(root, scratch)
    n = 2
    while ident in taken:
        ident = f"{base}-{n}"
        n += 1
    return ident


def resolve_sets(scratch: Path | None = None) -> dict[str, Path]:
    """Resolve every served set id to its directory in one discovery pass."""
    taken: dict[str, Path] = {}
    for root in discover([], scratch):
        # Skipped as `Sets.load` skips it, or the suffixes would count differently.
        if root.is_dir() and read_manifest(root).get("items"):
            taken[assign_id(root, taken, scratch)] = root
    return taken


def resolve_set(ident: str, scratch: Path | None = None) -> Path | None:
    """The directory a set id names, by the naming `Sets` serves it under."""
    return resolve_sets(scratch).get(ident)


#: Empty directories already reported, so a reload does not repeat the line.
_SAID_EMPTY: set[Path] = set()


class Sets:
    """The served sets, by id, and the index the page reads to list them.

    Reloaded on every request for the index rather than once at startup, so one
    server outlives the renders it is showing. A tuning session produces a set
    every few minutes and the alternative is a server -- and a port, and a stale
    browser tab -- per set, which is how eight of them came to be running at
    once. Discovery is a handful of `glob` calls against a directory that holds
    tens of entries, so doing it per index request costs nothing worth naming.
    """

    #: What `main` was asked to serve, so a reload can repeat the same search.
    paths: ClassVar[list[str]] = []
    by_id: ClassVar[dict[str, Path]] = {}
    index: ClassVar[list[dict]] = []

    @classmethod
    def reload(cls) -> None:
        cls.load(discover(cls.paths))

    @classmethod
    def load(cls, roots: list[Path]) -> None:
        # Built aside and swapped in whole, so a set that fails to load never
        # leaves the index half rebuilt.
        by_id: dict[str, Path] = {}
        index: list[dict] = []
        for root in roots:
            if not root.is_dir():
                print(f"skipping (not a directory): {root}", file=sys.stderr)
                continue
            manifest = read_manifest(root)
            items = manifest.get("items", [])
            if not items:
                # An empty directory is not a set. Listing it would put a name in
                # the picker that plays nothing. Said once: the index is rebuilt
                # on every poll of the listening run.
                if root not in _SAID_EMPTY:
                    _SAID_EMPTY.add(root)
                    print(f"skipping (no renders in it): {root}", file=sys.stderr)
                continue
            ident = assign_id(root, by_id)
            # A set whose takes each hold one version has nothing to compare, so
            # the page drops the comparison controls rather than showing a
            # switcher with one entry.
            compare = any(len(it.get("tracks", {})) > 1 for it in items)
            by_id[ident] = root
            index.append(
                {
                    "id": ident,
                    "title": manifest.get("title") or root.name,
                    "takes": len(items),
                    "compare": compare,
                    # A heading the picker files this set under. Optional and
                    # generic — the manifest says what it is, this only carries it
                    # through — but a picker of a hundred and thirty sets is a wall
                    # of names without one.
                    "group": manifest.get("group") or "",
                    "path": str(root),
                    # Whether its unmodified render is today's bank, so the
                    # bank and the voice picker can say which pages play an
                    # older voice than the one that ships.
                    "ships": shipping(manifest),
                }
            )
        cls.by_id = by_id
        cls.index = index


#: The listening run's renderer, one per server; `main` points it at `--lib`.
RENDERER = wizard.Renderer()


def listening_queue() -> list[dict]:
    """The listening run's queue: every voice still owed a verdict, in working order."""
    Sets.reload()
    return wizard.build_queue(
        read_bank_voices(),
        _read_json(POLICY_PATH),
        {entry["id"]: entry for entry in Sets.index},
        heard.logs(FEEDBACK_ROOT),
        RENDERER.snapshot(),
    )


def request_renders(wanted: list[str]) -> list[dict]:
    """Start a render for each named voice whose page needs one, then report the queue."""
    voices = {v.get("slug"): v for v in read_bank_voices()}
    for step in listening_queue():
        if step["set"] in wanted and step["page"] == "render" and step["set"] in voices:
            RENDERER.want(voices[step["set"]])
    return listening_queue()


class StaleClaim(Exception):
    """A note names a recording the served manifest no longer holds as named."""

    def __init__(self, reason: str, detail: str) -> None:
        super().__init__(f"{reason}: {detail}")
        self.reason = reason
        self.detail = detail


def json_digest(obj: object) -> str:
    """SHA-256 of a JSON value in `boundary.canonical_digest`'s form.

    Spelled here because `boundary` is not importable without the voicematch
    environment; for a value that is already plain JSON the two forms agree.
    """
    text = json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=False)
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def path_completeness(ev: dict) -> str:
    """`complete`, `incomplete`, or `unrecorded` where no path record exists."""
    if ev.get("status") != "recorded" or not isinstance(ev.get("path"), dict):
        return "unrecorded"
    return "complete" if ev.get("complete") else "incomplete"


def oracle_rig_evidence(manifest: dict, comparison: dict | None, oracle: str | None) -> str | None:
    """How the oracle's rig class was argued: the comparison's own copy, else its capture's.

    Read from the capture only where the oracle is one of that capture's
    timbres, since a timbre id alone does not name a capture. Absent on the
    capture is `unknown`, as `boundary.rig_evidence` reads it.
    """
    if comparison and comparison.get("rig_evidence"):
        return str(comparison["rig_evidence"])
    capture = (manifest.get("voice") or {}).get("capture")
    if not oracle or not capture:
        return None
    cfg = _read_json(CAPTURE_DIR / f"{capture}.json")
    ids = {t.get("id") for t in cfg.get("timbres") or [] if isinstance(t, dict)}
    return str(cfg.get("rig_evidence") or "unknown") if oracle in ids else None


def fill_comparison(manifest: dict, evaluation: dict) -> tuple[dict, dict | None]:
    """The evaluation with scope and status taken from the comparison it names.

    A comparison the manifest does not hold raises `StaleClaim`; none named
    leaves both null. The page's own scope is never kept.
    """
    comparisons = {
        c["id"]: c for c in manifest.get("comparisons") or [] if isinstance(c, dict) and c.get("id")
    }
    cid = evaluation.get("comparison_id")
    if cid is not None and cid not in comparisons:
        raise StaleClaim("comparison", f"{cid!r} is not a comparison of this set")
    comparison = comparisons.get(cid)
    return {
        **evaluation,
        "scope": comparison.get("scope") if comparison else None,
        "comparison_status": comparison.get("status") if comparison else None,
    }, comparison


def fill_evidence(manifest: dict, claim: dict, evaluation: dict) -> tuple[dict, dict]:
    """The evaluation and evidence a note stores, read from the served manifest.

    The page says which generation, take and source it was listening to; every
    identity stored beside them is the manifest's, never the page's. A claim
    the manifest does not hold raises `StaleClaim`. A manifest written before
    generations has none, and a page reading it claims none.
    """
    current = manifest.get("set_generation")
    if claim.get("set_generation") != current:
        raise StaleClaim(
            "set_generation",
            f"the page read {claim.get('set_generation')!r}, the set is at {current!r}",
        )
    evaluation, comparison = fill_comparison(manifest, evaluation)

    take = claim.get("take")
    evidence = {
        "set_generation": current,
        "take": take,
        "request_id": None,
        "asset_id": None,
        "build_id": None,
        "completeness": None,
    }
    if take is None:
        return evaluation, evidence
    item = next((i for i in manifest.get("items") or [] if i.get("id") == take), None)
    if item is None:
        raise StaleClaim("take", f"{take!r} is not a take of this set")
    tracks = item.get("tracks") or {}
    for field in ("judged_source", "oracle_source"):
        key = evaluation.get(field)
        if key is not None and key not in tracks:
            raise StaleClaim("source", f"{key!r} is not a version of {take!r}")
    source = claim.get("source")
    if source is not None and source not in tracks:
        raise StaleClaim("source", f"{source!r} is not a version of {take!r}")
    ev = ((item.get("evidence") or {}).get(source) or {}) if source else {}
    evidence.update(
        request_id=ev.get("request_id"),
        asset_id=ev.get("asset_id"),
        build_id=ev.get("build_id"),
        completeness=path_completeness(ev),
    )
    if isinstance(ev.get("path"), dict):
        evidence["path_digest"] = json_digest(ev["path"])
    rig = oracle_rig_evidence(manifest, comparison, evaluation.get("oracle_source"))
    if rig is not None:
        evidence["rig_evidence"] = rig
    return evaluation, evidence


def feedback_entry(payload: dict, now: str) -> dict:
    """The line a posted note is stored as.

    Schema 2 carries `evaluation` and `evidence`. A note naming a recording is
    checked against the served manifest and its evidence filled from it; a memo
    names none and stores `evidence: null`. Blind answers are stored as sent,
    each with the take, draw, comparison and generation it was given under. A
    payload without `schema_version` is stored the way it always was.
    """
    conditions = payload.get("conditions") or {}
    entry = {
        "id": uuid.uuid4().hex,
        "at": now,
        # The verdict is kept apart from the finer tag: "recognisably the
        # instrument and I would still change it" and "this is a different
        # instrument" are the same `onset/hard` underneath, and only one of
        # them is a defect.
        "grade": payload.get("grade") or "",
        "tag": payload.get("tag") or "",
        "answers": payload.get("answers") or [],
        "text": payload.get("text") or "",
        "lang": payload.get("lang") or "",
        "conditions": conditions,
    }
    if payload.get("schema_version") != 2:
        return entry
    evaluation = payload.get("evaluation")
    evaluation = dict(evaluation) if isinstance(evaluation, dict) else {}
    claim = payload.get("evidence")
    if not isinstance(claim, dict):
        claim = None
    named = [evaluation.get(f) for f in ("comparison_id", "judged_source", "oracle_source")]
    named += [claim.get(f) for f in ("take", "source")] if claim else []
    if any(v is not None and not isinstance(v, str) for v in named):
        raise ValueError("evaluation and evidence names must be strings")
    evidence = None
    set_name = payload.get("set") or conditions.get("set") or ""
    root = Sets.by_id.get(set_name)
    if claim is not None:
        if root is None:
            raise StaleClaim("set", f"{set_name!r} is not served")
        evaluation, evidence = fill_evidence(read_manifest(root), claim, evaluation)
    elif root is not None:
        evaluation, _ = fill_comparison(read_manifest(root), evaluation)
    else:
        # Nothing served to check against: the page's own scope and status are not kept.
        evaluation = {**evaluation, "scope": None, "comparison_status": None}
    entry.update(schema_version=2, evaluation=evaluation, evidence=evidence)
    answers = payload.get("blind_answers")
    if isinstance(answers, list):
        entry["blind_answers"] = [a for a in answers if isinstance(a, dict)]
    return entry


class Handler(http.server.SimpleHTTPRequestHandler):
    """Serve the page from `tools/audition/web/` and the audio from the render dirs."""

    app_dir = WEB_DIR

    def _set_and_rest(self, rel: str) -> tuple[Path | None, str]:
        """Split `s/<id>/<rest>` into the set's root and the path inside it."""
        if not rel.startswith("s/"):
            return None, rel
        parts = rel[2:].split("/", 1)
        root = Sets.by_id.get(parts[0])
        return root, (parts[1] if len(parts) > 1 else "")

    def _resolve(self, rel: str) -> Path | None:
        """The file a request names, or None if it names nothing servable.

        A path that resolves outside its own set's directory is None rather than
        an error page's worth of detail: `..` in a URL is not a mistake anyone
        makes by accident.
        """
        if rel in ("", "index.html"):
            page = self.app_dir / "index.html"
            return page if page.is_file() else None
        # The build's own files are one fixed directory and a leaf name with no
        # separator in it, which cannot leave the page, and the file has to
        # already be there.
        if (
            re.fullmatch(r"assets/[A-Za-z0-9_-]+(?:\.[A-Za-z0-9_-]+)*\.(?:js|css|map)", rel)
            and (self.app_dir / rel).is_file()
        ):
            return self.app_dir / rel
        root, rest = self._set_and_rest(rel)
        if root is None or not rest:
            return None
        try:
            target = (root / rest).resolve()
        except (OSError, ValueError):
            return None
        return target if root in target.parents else None

    def translate_path(self, path: str) -> str:
        rel = urllib.parse.unquote(path.split("?", 1)[0].split("#", 1)[0]).lstrip("/")
        target = self._resolve(rel)
        # Unreachable in practice: do_GET answers before this is consulted. The
        # path keeps SimpleHTTPRequestHandler's other verbs from serving the
        # process's working directory if one is ever added.
        return str(target) if target is not None else str(self.app_dir / "index.html")

    def _json(self, payload, status: int = 200) -> None:
        body = json.dumps(payload).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _query(self) -> dict[str, list[str]]:
        parts = self.path.split("?", 1)
        return urllib.parse.parse_qs(parts[1]) if len(parts) > 1 else {}

    def do_GET(self) -> None:
        rel = urllib.parse.unquote(self.path.split("?", 1)[0]).lstrip("/")
        if rel == "sets.json":
            # Re-scan here, so a set rendered after the server started appears
            # on a refresh instead of needing a second server.
            Sets.reload()
            self._json(Sets.index)
            return
        if rel == "bank.json":
            self._json(read_bank())
            return
        if rel == "queue.json":
            self._json(listening_queue())
            return
        if rel == "feedback-index.json":
            self._json(feedback_index())
            return
        if rel == "feedback.json":
            path = feedback_path((self._query().get("set") or [""])[0])
            if path is None:
                self._json({"entries": [], "path": ""})
                return
            self._json({"entries": read_feedback(path), "path": str(path)})
            return
        root, rest = self._set_and_rest(rel)
        if root is not None and rest == "manifest.json":
            # Folded in here rather than at render time: what the policy asks of
            # a slot is a tracked fact that moves on its own, and a manifest
            # carrying a copy of it would have to be re-rendered to change its
            # mind. A set served from outside this repository gets no block and
            # the page drops the line.
            manifest = read_manifest(root)
            slug = rel[2:].split("/", 1)[0]
            found = provenance(manifest.get("voice") or {}, slug)
            if found:
                manifest["provenance"] = found
            scope_sources(manifest)
            label_sources(manifest, slug)
            self._json(manifest)
            return
        if self._resolve(rel) is None:
            if rel in ("", "index.html"):
                # A clone that has not built the page gets the command, not a bare 404.
                self.send_error(503, f"the page is not built: {BUILD_HINT}")
                return
            self.send_error(404, "not found")
            return
        super().do_GET()

    def do_POST(self) -> None:
        """Take one listening note, or undo one by id.

        The page is the only client and it is served from this process, so the
        body is trusted to be JSON and nothing else is accepted: the endpoint
        exists so that what somebody heard reaches the tree while they are still
        hearing it, and every field it stores came off the page's own readouts
        rather than out of anyone's memory. The one thing not taken from the
        page is the identity of what was heard: a note naming a recording the
        manifest no longer holds is answered 409 and nothing is written.
        """
        route = self.path.split("?", 1)[0].lstrip("/")
        if route not in ("feedback", "render"):
            self.send_error(404, "not found")
            return
        try:
            length = int(self.headers.get("Content-Length") or 0)
        except ValueError:
            self.send_error(400, "bad Content-Length")
            return
        if length <= 0 or length > MAX_FEEDBACK_BYTES:
            self.send_error(413, "too large")
            return
        try:
            payload = json.loads(self.rfile.read(length))
        except ValueError:
            self.send_error(400, "not JSON")
            return
        if not isinstance(payload, dict):
            self.send_error(400, "not an object")
            return
        if route == "render":
            wanted = payload.get("sets")
            if not isinstance(wanted, list) or not all(isinstance(w, str) for w in wanted):
                self.send_error(400, "sets is not a list of set ids")
                return
            self._json(request_renders(wanted))
            return

        conditions = payload.get("conditions") or {}
        if not isinstance(conditions, dict):
            self.send_error(400, "conditions is not an object")
            return
        set_id = payload.get("set") or conditions.get("set") or ""
        if not isinstance(set_id, str):
            self.send_error(400, "set is not a string")
            return
        path = feedback_path(set_id)
        if path is None:
            self.send_error(400, "no set")
            return

        extra = {}
        if payload.get("op") == "undo":
            if not drop_feedback(path, payload.get("id")):
                self._json({"error": "not_found"}, 404)
                return
        else:
            now = datetime.datetime.now(datetime.UTC).replace(microsecond=0).isoformat()
            try:
                entry = feedback_entry(payload, now)
            except StaleClaim as stale:
                self._json({"error": "stale", "reason": stale.reason, "detail": stale.detail}, 409)
                return
            except ValueError as bad:
                self.send_error(400, str(bad))
                return
            append_feedback(path, entry)
            extra = {"entry_id": entry["id"]}
        self._json({"entries": read_feedback(path), "path": str(path), **extra})

    def end_headers(self) -> None:
        # A render is overwritten in place by the next tuning iteration, and a
        # cached one would be audited instead of the new one.
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def log_message(self, fmt: str, *args) -> None:
        if "404" in (fmt % args):
            super().log_message(fmt, *args)


def _interrupt(*_args) -> None:
    raise KeyboardInterrupt


def already_serving(port: int) -> bool:
    """Whether an audition server is answering on this port already.

    Checked before binding rather than after failing to, because the useful
    answer to "the port is taken" is almost always "by the one you started an
    hour ago" -- and starting a second server on a second port is what leaves a
    row of them running, each showing a subset of the sets. Anything else
    holding the port is left to the bind to report as itself.
    """
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/sets.json", timeout=1.0) as r:
            json.load(r)
        return True
    except (urllib.error.URLError, OSError, ValueError):
        return False


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument(
        "directory",
        nargs="*",
        help="directories of renders (default: whatever the voicematch "
        "scratch root holds; SONARE_VOICEMATCH_ROOT moves it)",
    )
    ap.add_argument("--port", type=int, default=8730)
    ap.add_argument("--no-open", action="store_true", help="do not launch a browser")
    ap.add_argument(
        "--lib",
        default="",
        help="library the listening run renders stale pages with "
        f"(default: {wizard.DEFAULT_LIB.relative_to(REPO_ROOT)} when it exists)",
    )
    args = ap.parse_args()
    if args.lib:
        RENDERER.lib = Path(args.lib).expanduser().resolve()

    if not (WEB_DIR / "index.html").is_file():
        print(f"the page is not built; run: {BUILD_HINT}", file=sys.stderr)

    # A running server rediscovers its sets on every index request, so one that
    # is already up is showing this set too and there is nothing to start.
    if already_serving(args.port):
        url = f"http://127.0.0.1:{args.port}/"
        print(f"already serving at {url} — refresh it; new sets appear on their own")
        if not args.no_open:
            webbrowser.open(url)
        return 0

    threading.Thread(target=read_registry_history, daemon=True).start()
    Sets.paths = list(args.directory)
    roots = discover(args.directory)
    Sets.load(roots)
    if not Sets.index:
        # Not an error: a fresh clone has no renders and cannot make the
        # reference side of one at all. Say where they would go and serve the
        # page anyway, so a set rendered now needs only a refresh.
        where = args.directory or [f"{SCRATCH_ROOT}/{g}" for g in FALLBACK_GLOBS]
        print("no renders found in: " + ", ".join(str(w) for w in where), file=sys.stderr)
        print(
            "render one with tools/voicematch/make_audition.py (--model-only needs no plugin)",
            file=sys.stderr,
        )
    url = f"http://127.0.0.1:{args.port}/"
    # The per-set address, not just the name: a set is chosen for someone else
    # to listen to at least as often as for oneself, and `#<set>/<take>/<version>`
    # is the only form of "listen to this one" that cannot be misread.
    for entry in Sets.index:
        kind = "compare" if entry["compare"] else "play only"
        print(f"  {entry['id']:<16} {entry['takes']:>3} takes  [{kind:^10}]  {url}#{entry['id']}")

    socketserver.TCPServer.allow_reuse_address = True
    # One thread, so the queue is what absorbs a page load: the browser opens
    # every stylesheet and module at once, and the default backlog of five
    # resets the rest, which leaves a page that never boots and says nothing.
    socketserver.TCPServer.request_queue_size = 64
    with socketserver.TCPServer(("127.0.0.1", args.port), Handler) as httpd:
        # Where the listening notes land, printed whether or not any have been
        # taken: a log nobody knows the path of is a log nobody reads back.
        print(f"  notes  {FEEDBACK_ROOT}/<set>.jsonl")
        print(f"  {url}   (ctrl-c to stop)")
        if not args.no_open:
            threading.Timer(0.4, lambda: webbrowser.open(url)).start()
        # A terminate is turned into the interrupt path, so either way of
        # stopping the server ends the render it started.
        signal.signal(signal.SIGTERM, _interrupt)
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            print()
        finally:
            RENDERER.stop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
