"""Compare held piano notes and audition post-processing independently.

Run from the repository root with the bindings/python environment. Set
SONARE_LIB_PATH to pin one build. The default needs no reference recordings.
Add --measure for the local capture grid. Its historical recordings are
diagnostic only. They appear on a separate page and do not change fitting gates.

    uv run --project bindings/python python tools/voicematch/piano_study.py --measure

Pass the printed directory to tools/audition/serve.py. The finish page matches
integrated loudness within each take. The decay page matches early RMS within
each strike. In decay.json a positive drop means the note faded. A positive
delta means it faded more than the median recording for the same strike.
"""

from __future__ import annotations

import argparse
import itertools
import json
import tempfile
from pathlib import Path

import numpy as np
from boundary import SENDS_DRY, RenderRequest
from capture import CORPUS_ROOT
from corpus import load_corpus
from phrases import Take, build_takes
from render_evidence import file_digest, write_json_atomic
from render_model import ensure_lib_path, render_request_rendered
from smf import Note, write_smf
from wavio import read_wav, write_wav

CONFIG = Path(__file__).with_name("capture") / "piano.json"


def dry_request(cfg: dict, take: Take) -> RenderRequest:
    instrument = {"program": cfg["program"], "bank": cfg.get("bank", 0), "channel": take.channel}
    smf = write_smf(
        take.notes, **instrument, cc_events=take.cc_events, end_pad=take.tail_s, sends=SENDS_DRY
    )
    return RenderRequest(
        **instrument,
        smf=smf,
        seconds=take.duration(),
        sample_rate=cfg["sample_rate"],
        rig=False,
        sends=SENDS_DRY,
        capture=cfg["id"],
    )


def paired_summary(rows: list[dict], names: list[str]) -> dict:
    """Use the same strikes on every side. A missing strike is not a zero."""
    paired = [r for r in rows if all(r[k]["drop_db"] is not None for k in names)]
    result = {"paired": len(paired), "total": len(rows)}
    if paired:
        drops = np.array([[r[k]["drop_db"] for k in names] for r in paired])
        result["median_drop_db"] = dict(zip(names, np.median(drops, axis=0).tolist()))
        delta = drops[:, 0] - np.median(drops[:, 1:], axis=1)
        result["median_delta_db"] = float(np.median(delta))
        result["median_abs_delta_db"] = float(np.median(abs(delta)))
    return result


def previews(signals: dict, row: dict, sr: int) -> dict:
    """Align the attacks and match the first window with one shared peak margin.

    The short fade belongs only to the listening copies. All readings are
    computed before trimming, gain adjustment or fading.
    """
    tracks = {}
    lead = round(0.05 * sr)
    length = round(2.0 * sr)
    fade = round(0.04 * sr)
    for name, x in signals.items():
        start = round(row[name]["onset_ms"] * sr / 1000) - lead
        clip = x[max(start, 0) : start + length].astype(np.float64)
        if start < 0:
            clip = np.pad(clip, ((-start, 0), (0, 0)))
        tracks[name] = clip / row[name]["early_rms"]
    frames = min(map(len, tracks.values()))
    scale = 0.7 / max(float(np.max(abs(x[:frames]))) for x in tracks.values())
    for name, x in tracks.items():
        tracks[name] = x[:frames] * scale
        tracks[name][-fade:] *= np.linspace(1, 0, fade)[:, None]
    return tracks


def evidence(rendered, req: RenderRequest, path: Path) -> dict:
    """The synth path precedes the offline chain listed in the manifest."""
    return {
        **rendered.evidence,
        "source_id": None,
        "channel": req.channel,
        "sends": list(req.sends),
        "asset_id": file_digest(path),
    }


def measure(cfg: dict, root: Path, folder: Path) -> dict:
    from piano_decay import early_drop

    sr = cfg["sample_rate"]
    gate = cfg["gate_ms"] / 1000
    lead = cfg["preroll_ms"] / 1000
    # Older manifests also contain exploratory model renders. Only the
    # instruments declared in the tracked capture are references.
    refs = {t["id"]: load_corpus(root, t["id"]) for t in cfg["timbres"]}
    for name, c in refs.items():
        if (c.capture_id, c.timbre, c.sample_rate, c.gate_s, c.preroll_s) != (
            cfg["id"],
            name,
            sr,
            gate,
            lead,
        ):
            raise ValueError(f"{name}: capture does not match the requested stimulus")
    rows = []
    items = []
    for n, v in itertools.product(cfg["notes"], cfg["velocities"]):
        take = Take("held", "", "", "", [Note(n, v, lead, gate)], tail_s=0)
        req = dry_request(cfg, take)
        model = render_request_rendered(req)
        signals = {"dry": model.audio}
        row = {"note": n, "velocity": v, "dry": early_drop(model.audio, sr)}
        for name, c in refs.items():
            path = c.renders.get((n, v))
            if not path or not path.is_file():
                row[name] = {"drop_db": None, "reason": "missing recording"}
                continue
            audio, rate = read_wav(path)
            if rate != sr:
                raise ValueError(f"{path}: expected {sr} Hz, found {rate}")
            signals[name] = audio[: round((lead + gate) * sr)]
            row[name] = early_drop(signals[name], sr)
        if all(row[k]["drop_db"] is not None for k in ("dry", *refs)):
            key = f"n{n:03d}-v{v:03d}"
            tracks = previews(signals, row, sr)
            files = write_tracks(folder, key, tracks, sr)
            items.append(
                {
                    "id": key,
                    "label": f"MIDI {n} · v{v}",
                    "group": f"MIDI {n}",
                    "sub": " / ".join(f"{row[k]['drop_db']:.1f}" for k in tracks) + " dB",
                    "tracks": files,
                    "evidence": {"dry": evidence(model, req, folder / files["dry"])},
                }
            )
        rows.append(row)
    names = ["dry", *refs]
    if items:
        write_json_atomic(
            folder / "manifest.json",
            {
                "title": "Piano · Early decay",
                "notes": "First 2 s · aligned attacks · early RMS matched",
                "sources": {
                    k: {
                        "label": "libsonare · Dry" if k == "dry" else k,
                        "title": dict.fromkeys(
                            ("en", "ja"), "libsonare · Dry" if k == "dry" else k
                        ),
                        "detail": "Dry render" if k == "dry" else "Historical capture",
                    }
                    for k in names
                },
                "items": items,
            },
        )
    return {
        "reference_manifest": file_digest(root / "manifest.json"),
        "summary": paired_summary(rows, names),
        "by_note": {
            str(n): paired_summary([r for r in rows if r["note"] == n], names) for n in cfg["notes"]
        },
        "by_velocity": {
            str(v): paired_summary([r for r in rows if r["velocity"] == v], names)
            for v in cfg["velocities"]
        },
        "rows": rows,
    }


def write_tracks(folder: Path, key: str, tracks: dict, sr: int) -> dict:
    files = {}
    (folder / key).mkdir(parents=True, exist_ok=True)
    for name, audio in tracks.items():
        path = folder / key / f"{name}.wav"
        write_wav(path, np.ascontiguousarray(audio), sr, bits=24)
        files[name] = str(path.relative_to(folder))
    return files


def audition(cfg: dict, folder: Path) -> None:
    from piano_finish import CHAINS, finish, match

    sr = cfg["sample_rate"]
    items = []
    for take in build_takes(cfg["takes"], cfg["program"], music=""):
        req = dry_request(cfg, take)
        rendered = render_request_rendered(req)
        tracks, levels = match(finish(rendered.audio, sr), sr)
        files = write_tracks(folder, take.id, tracks, sr)
        (folder / take.id / "score.mid").write_bytes(req.smf)
        items.append(
            {
                "id": take.id,
                "label": take.label,
                "group": take.group,
                "sub": take.sub,
                "tracks": files,
                "levels": levels,
                "evidence": {
                    key: evidence(rendered, req, folder / path) for key, path in files.items()
                },
                "meta": {
                    "seconds": req.seconds,
                    "program": req.program,
                    "bank": req.bank,
                    "channel": req.channel,
                    "pedal": bool(take.cc_events),
                },
            }
        )
        print(f"{take.id}: {len(files)} versions, {levels['target_lufs']:.1f} LUFS", flush=True)
    sources = {}
    for name, steps in CHAINS.items():
        label = name.replace("_", " + ").title()
        detail = " → ".join(
            step["processor"] + " " + ", ".join(f"{k}={v}" for k, v in step["params"].items())
            for step in steps
        )
        sources[name] = {
            "label": label,
            "title": {"en": label, "ja": label},
            "detail": detail or "Rig off · CC91/93/94 = 0",
        }
    write_json_atomic(
        folder / "manifest.json",
        {
            "title": "Piano · Finish",
            "notes": "One dry render per take · loudness matched",
            "sources": sources,
            "chains": CHAINS,
            "sample_rate": sr,
            "items": items,
        },
    )


def main() -> None:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument(
        "--measure", action="store_true", help="also measure the local piano corpus"
    )
    args = parser.parse_args()
    cfg = json.loads(CONFIG.read_text())
    lib = Path(ensure_lib_path())
    CORPUS_ROOT.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(prefix="piano-study-", dir=CORPUS_ROOT))
    print(folder, flush=True)
    if args.measure:
        results = measure(cfg, CORPUS_ROOT / "capture" / cfg["id"], folder / "decay")
        results["build_id"] = file_digest(lib)
        write_json_atomic(folder / "decay.json", results)
        print(results["summary"], flush=True)
        if not results["summary"]["paired"]:
            raise SystemExit("No comparable strikes. See decay.json for missing readings.")
    audition(cfg, folder / "finish")
    print(f"uv run --no-project tools/audition/serve.py {folder}")


if __name__ == "__main__":
    main()
