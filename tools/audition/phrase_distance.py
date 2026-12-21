"""Compare paired audition renders over aligned, reference-active frames.

The score is the median Hellinger distance between normalized one-third-octave
power spectra. Overall gain does not affect it. A silent frame in a render is
charged the maximum distance when the reference is active.
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
from pathlib import Path

import numpy as np

APP_DIR = Path(__file__).resolve().parent
REPO_ROOT = APP_DIR.parents[1]
sys.path.insert(0, str(APP_DIR.parent))
sys.path.insert(0, str(APP_DIR))
sys.path.insert(0, str(REPO_ROOT / "tools" / "voicematch"))

import heard
import serve
from metrics_signal import to_mono
from wavio import read_wav

FRAME_SECONDS = 2048 / 24000
HOP_SECONDS = 480 / 24000
MIN_FREQUENCY_HZ = 25.0
MAX_FREQUENCY_HZ = 12000.0
ACTIVE_FLOOR_POWER = 1e-4  # -40 dB relative to that render's peak frame.


def _safe_track(root: Path, value: object) -> Path:
    """Resolve a manifest track inside its set, refusing absolute paths and traversal."""
    if not isinstance(value, str) or not value or Path(value).is_absolute():
        raise ValueError("track path is not a relative path")
    if ".." in Path(value).parts:
        raise ValueError("track path escapes its set directory")
    path = (root / value).resolve(strict=True)
    if not path.is_relative_to(root.resolve()):
        raise ValueError("track path escapes its set directory")
    if not path.is_file():
        raise ValueError("track path is not a file")
    return path


def _source_choice(
    manifest: dict,
    before: str,
    after_sources: list[str],
    reference: str | None,
    comparison_id: str | None,
) -> tuple[str | None, str | None, str, str | None, list[str]]:
    """Validate model roles and resolve one manifest-scoped oracle source."""
    roles = heard.roles_of("", manifest)
    is_v2 = manifest.get("schema_version") == 2
    if before in after_sources:
        raise ValueError("--before must not also be an --after candidate")
    if roles.get(before) != "model":
        raise ValueError(
            f"--before source {before!r} is missing or is not a model source in manifest"
        )
    for after in after_sources:
        if roles.get(after) != "model":
            raise ValueError(
                f"--after source {after!r} is missing or is not a model source in manifest"
            )
    reference_roles = {"reference", "comparison"} if is_v2 else {"reference"}
    if reference is not None and roles.get(reference) not in reference_roles:
        raise ValueError(
            f"--reference source {reference!r} is missing or is not an oracle source in manifest"
        )
    model_scopes = [heard.scope_of(key, manifest) for key in [before, *after_sources]]
    source_scope = (
        model_scopes[0] if all(scope == model_scopes[0] for scope in model_scopes) else None
    )

    comparisons = manifest.get("comparisons")
    if is_v2:
        if not isinstance(comparisons, list) or not comparisons:
            raise ValueError("v2 manifest has no comparisons")
        eligible: list[tuple[str, dict, list[str]]] = []
        for row in comparisons:
            if not isinstance(row, dict) or not isinstance(row.get("id"), str):
                continue
            row_scope = row.get("scope")
            if not isinstance(row_scope, str) or row_scope not in heard.DEFAULT_COMPARISON:
                continue
            models = row.get("model_sources")
            oracles = row.get("oracle_sources")
            if not isinstance(models, list) or any(
                key not in models for key in [before, *after_sources]
            ):
                continue
            listed_oracles = (
                [key for key in oracles if isinstance(key, str)]
                if isinstance(oracles, list)
                else []
            )
            refs = [key for key in listed_oracles if roles.get(key) in reference_roles]
            if reference is not None:
                if reference not in listed_oracles:
                    continue
                refs = [key for key in refs if key == reference]
            eligible.append((row["id"], row, refs))
        if comparison_id is not None:
            eligible = [candidate for candidate in eligible if candidate[0] == comparison_id]
        elif source_scope is not None:
            matching_scope = [
                candidate for candidate in eligible if candidate[1]["scope"] == source_scope
            ]
            if matching_scope:
                eligible = matching_scope
        if not eligible:
            if comparison_id is not None:
                raise ValueError(
                    f"comparison {comparison_id!r} does not contain both selected models "
                    "and the requested reference"
                )
            raise ValueError(
                "no manifest comparison contains both models and the requested reference"
            )
        if len(eligible) != 1:
            raise ValueError("more than one comparison qualifies; pass --comparison")
        chosen_id, row, refs = eligible[0]
        if reference is None and len(refs) > 1:
            raise ValueError("comparison has multiple references; pass --reference")
        status = row.get("status") if isinstance(row.get("status"), str) else None
        raw_reasons = row.get("reasons")
        reasons = (
            [reason for reason in raw_reasons if isinstance(reason, str)]
            if isinstance(raw_reasons, list)
            else []
        )
        return chosen_id, reference or (refs[0] if refs else None), row["scope"], status, reasons

    # A legacy set has no comparison records. Require one explicit, role-labelled
    # reference so a different take or source cannot be guessed.
    if comparison_id is not None:
        raise ValueError("--comparison is available only for a manifest with comparisons")
    if source_scope is None:
        raise ValueError("legacy model sources belong to different scopes")
    if reference is None:
        refs = [key for key, role in roles.items() if role == "reference"]
        if len(refs) != 1:
            raise ValueError("legacy manifest requires one unambiguous --reference")
        reference = refs[0]
    if roles.get(reference) != "reference":
        raise ValueError("--reference must name a reference source in the manifest")
    return None, reference, source_scope, None, []


def _spectra(audio: np.ndarray, sample_rate: int) -> tuple[np.ndarray, np.ndarray]:
    """Return aligned frame energies and normalized one-third-octave powers."""
    frame = round(FRAME_SECONDS * sample_rate)
    hop = round(HOP_SECONDS * sample_rate)
    if sample_rate <= 0 or frame < 16 or hop < 1:
        raise ValueError("sample rate is not supported")
    mono = to_mono(audio)
    if mono.ndim != 1 or not np.isfinite(mono).all():
        raise ValueError("audio contains invalid samples")
    if len(mono) < frame:
        raise ValueError("audio is shorter than one analysis frame")
    starts = np.arange(0, len(mono) - frame + 1, hop, dtype=np.int64)
    windows = np.lib.stride_tricks.sliding_window_view(mono, frame)[starts]
    window = np.hanning(frame)
    power = np.abs(np.fft.rfft(windows * window, axis=1)) ** 2
    hz = np.fft.rfftfreq(frame, 1.0 / sample_rate)
    bands = np.floor(3.0 * np.log2(np.maximum(hz, MIN_FREQUENCY_HZ) / MIN_FREQUENCY_HZ))
    keep = (hz >= MIN_FREQUENCY_HZ) & (hz <= MAX_FREQUENCY_HZ)
    band_ids = bands[keep].astype(np.int64)
    count = int(band_ids.max(initial=0)) + 1
    band_power = np.stack(
        [np.bincount(band_ids, weights=row[keep], minlength=count) for row in power]
    )
    energy = band_power.sum(axis=1)
    distribution = band_power / np.maximum(energy[:, None], np.finfo(np.float64).tiny)
    return energy, distribution


def _distance_spectra(
    ref_energy: np.ndarray,
    ref_dist: np.ndarray,
    energy: np.ndarray,
    dist: np.ndarray,
    reference_peak: float,
) -> tuple[np.ndarray, int, np.ndarray]:
    """Score precomputed spectra, sharing one reference FFT across both models."""
    if reference_peak <= 0.0:
        raise ValueError("reference has no active frames")
    if len(energy) != len(ref_energy):
        raise ValueError("analysis frame grids differ")
    active = ref_energy >= reference_peak * ACTIVE_FLOOR_POWER
    if not np.any(active):
        raise ValueError("reference has no active frames")
    peak = float(energy.max(initial=0.0))
    silent = energy <= peak * ACTIVE_FLOOR_POWER if peak > 0.0 else np.ones(len(energy), dtype=bool)
    values = np.empty(int(active.sum()), dtype=np.float64)
    selected = dist[active]
    reference = ref_dist[active]
    model_silent = silent[active]
    values[model_silent] = 1.0
    live = ~model_silent
    if np.any(live):
        values[live] = np.sqrt(
            np.maximum(
                0.0, 0.5 * np.square(np.sqrt(selected[live]) - np.sqrt(reference[live])).sum(axis=1)
            )
        )
    return values, int(active.sum()), live


def _common_spectrum_report(before: np.ndarray, after: np.ndarray) -> dict:
    """Summarize spectra on frames where the baseline and every candidate are audible."""
    if not len(before):
        return {"frames": 0, "before": None, "after": None, "delta": None}
    before_score = float(np.median(before))
    after_score = float(np.median(after))
    return {
        "frames": len(before),
        "before": before_score,
        "after": after_score,
        "delta": after_score - before_score,
    }


def _common_spectrum_text(report: dict, active_frames: int) -> str:
    """Format common-spectrum coverage and scores for the human CLI."""
    prefix = f"common spectrum {report['frames']}/{active_frames} active frames"
    if report["before"] is None:
        return f"{prefix}, unscored"
    return (
        f"{prefix}, before {report['before']:.4f}, after {report['after']:.4f}, "
        f"delta {report['delta']:+.4f}"
    )


def _per_take_regression_text(scored_takes: list[dict]) -> list[str]:
    """Report the largest positive per-take spectral and envelope changes."""
    if not isinstance(scored_takes, list) or not scored_takes:
        return []

    metrics = (
        ("delta", "largest per-take spectral regression", ".4f", ""),
        ("envelope_mae_db", "largest per-take envelope MAE regression", ".2f", " dB"),
    )
    lines = []
    for key, label, precision, unit in metrics:
        candidates = []
        for take in scored_takes:
            if not isinstance(take, dict):
                continue
            value = take.get(key)
            if key == "envelope_mae_db":
                value = value.get("delta") if isinstance(value, dict) else None
            if not isinstance(value, (int, float)) or not np.isfinite(value):
                continue
            rendered = f"{value:+{precision}}"
            if float(rendered) <= 0.0:
                continue
            candidates.append((float(value), str(take.get("take", "unknown")), rendered))
        if candidates:
            # max keeps the first item on a tie, preserving manifest take order.
            _, take_id, rendered = max(candidates, key=lambda item: item[0])
            lines.append(f"{label}: {take_id} {rendered}{unit}")
    return lines


def _envelope_errors_db(
    ref_energy: np.ndarray, candidate_energy: np.ndarray, reference_peak: float
) -> tuple[np.ndarray, int]:
    """Return per-frame envelope MAE inputs on reference-active frames."""
    if reference_peak <= 0.0:
        raise ValueError("reference has no active frames")
    if len(candidate_energy) != len(ref_energy):
        raise ValueError("analysis frame grids differ")
    active = ref_energy >= reference_peak * ACTIVE_FLOOR_POWER
    if not np.any(active):
        raise ValueError("reference has no active frames")

    reference = ref_energy[active]
    candidate = candidate_energy[active]
    reference_ratio = reference / float(reference.max())
    candidate_peak = float(candidate.max(initial=0.0))
    candidate_ratio = (
        candidate / candidate_peak if candidate_peak > 0.0 else np.zeros_like(candidate)
    )
    floored = candidate_ratio <= 1e-6
    reference_db = 10.0 * np.log10(np.maximum(reference_ratio, 1e-6))
    candidate_db = 10.0 * np.log10(np.maximum(candidate_ratio, 1e-6))
    return np.abs(candidate_db - reference_db), int(floored.sum())


def _envelope_report(
    before: np.ndarray,
    after: np.ndarray,
    before_floored: int,
    after_floored: int,
) -> dict:
    """Build the pooled dB envelope summary, preserving empty scores as null."""
    if not len(before):
        return {
            "before": None,
            "after": None,
            "delta": None,
            "before_floored_frames": 0,
            "after_floored_frames": 0,
        }
    before_score = float(np.mean(before))
    after_score = float(np.mean(after))
    return {
        "before": before_score,
        "after": after_score,
        "delta": after_score - before_score,
        "before_floored_frames": before_floored,
        "after_floored_frames": after_floored,
    }


def _load_track(root: Path, item: dict, key: str) -> tuple[np.ndarray, int]:
    tracks = item.get("tracks")
    if not isinstance(tracks, dict) or key not in tracks:
        raise ValueError(f"take has no track for source {key!r}")
    path = _safe_track(root, tracks[key])
    audio, rate = read_wav(path)
    return audio, rate


def compare_variants(
    root: Path,
    before: str,
    after_sources: list[str],
    reference: str | None = None,
    comparison_id: str | None = None,
    assigned_id: str | None = None,
    rank_by: str = "spectrum",
    *,
    manifest: dict | None = None,
) -> dict:
    """Compare one baseline with candidates over the same successfully paired takes."""
    if not after_sources:
        raise ValueError("at least one --after source is required")
    if len(set(after_sources)) != len(after_sources):
        raise ValueError("--after sources must be unique")
    if before in after_sources:
        raise ValueError("--before must not also be an --after candidate")
    if rank_by not in {"spectrum", "envelope"}:
        raise ValueError("rank_by must be 'spectrum' or 'envelope'")

    root = root.resolve()
    manifest = manifest if manifest is not None else serve.read_manifest(root)
    if not manifest:
        raise ValueError(f"cannot read a manifest from {root}")
    set_id = assigned_id or serve.assign_id(root, {})
    chosen_id, oracle, scope, comparison_status, comparison_reasons = _source_choice(
        manifest, before, after_sources, reference, comparison_id
    )
    raw_items = manifest.get("items")
    if not isinstance(raw_items, list):
        raise TypeError("manifest take list must be an array")

    skipped: list[dict] = []
    all_before: list[np.ndarray] = []
    all_before_envelope: list[np.ndarray] = []
    all_common_before: list[np.ndarray] = []
    before_envelope_floored = 0
    states = {
        source: {
            "after": [],
            "envelope": [],
            "floored": 0,
            "common_after": [],
            "scored_takes": [],
        }
        for source in after_sources
    }
    for item in raw_items:
        take = item.get("id") if isinstance(item, dict) else None
        if not isinstance(take, str) or not take:
            skipped.append({"take": None, "reason": "invalid take id"})
            continue
        if oracle is None:
            skipped.append(
                {
                    "take": take,
                    "reason": f"comparison {chosen_id!r} has no available oracle source",
                }
            )
            continue
        try:
            loaded: dict[str, tuple[np.ndarray, int]] = {}
            for source in [oracle, before, *after_sources]:
                try:
                    loaded[source] = _load_track(root, item, source)
                except (OSError, ValueError, EOFError, struct.error, ZeroDivisionError) as exc:
                    if f"source {source!r}" in str(exc):
                        raise
                    raise ValueError(f"source {source!r}: {exc}") from exc

            ref_audio = loaded[oracle]
            for source in [before, *after_sources]:
                audio = loaded[source]
                if audio[1] != ref_audio[1]:
                    raise ValueError(f"source {source!r}: sample rates do not match")
                if len(audio[0]) != len(ref_audio[0]):
                    raise ValueError(f"source {source!r}: sample counts do not match")

            ref_energy, ref_dist = _spectra(*ref_audio)
            reference_peak = float(ref_energy.max(initial=0.0))
            if reference_peak <= 0.0:
                raise ValueError("reference is silent")
            spectra: dict[str, tuple[np.ndarray, np.ndarray]] = {}
            for source in [before, *after_sources]:
                try:
                    spectra[source] = _spectra(*loaded[source])
                except (ValueError, ZeroDivisionError) as exc:
                    raise ValueError(f"source {source!r}: {exc}") from exc

            old_energy, old_dist = spectra[before]
            old, frames, old_live = _distance_spectra(
                ref_energy, ref_dist, old_energy, old_dist, reference_peak
            )
            old_envelope, old_floored = _envelope_errors_db(ref_energy, old_energy, reference_peak)
            candidate_data: dict[str, tuple[np.ndarray, np.ndarray, int, np.ndarray, dict]] = {}
            before_score = float(np.median(old))
            take_envelope_before = float(np.mean(old_envelope))
            for source in after_sources:
                new_energy, new_dist = spectra[source]
                new, new_frames, new_live = _distance_spectra(
                    ref_energy, ref_dist, new_energy, new_dist, reference_peak
                )
                if frames != new_frames:
                    raise ValueError(f"source {source!r}: analysis frame counts do not match")
                new_envelope, new_floored = _envelope_errors_db(
                    ref_energy, new_energy, reference_peak
                )
                if len(old_envelope) != frames or len(new_envelope) != frames:
                    raise ValueError(f"source {source!r}: envelope frame counts do not match")
                after_score = float(np.median(new))
                take_envelope_after = float(np.mean(new_envelope))
                scored_take = {
                    "take": take,
                    "active_frames": frames,
                    "before": before_score,
                    "after": after_score,
                    "delta": after_score - before_score,
                    "envelope_mae_db": {
                        "before": take_envelope_before,
                        "after": take_envelope_after,
                        "delta": take_envelope_after - take_envelope_before,
                        "before_floored_frames": old_floored,
                        "after_floored_frames": new_floored,
                    },
                }
                candidate_data[source] = (new, new_envelope, new_floored, new_live, scored_take)

            # Use one audibility mask for every candidate. This keeps the
            # diagnostic from favoring a candidate merely because it silences
            # the difficult tail that another candidate can still render.
            common_live = old_live.copy()
            for _, _, _, new_live, _ in candidate_data.values():
                common_live &= new_live
            common_before = old[common_live]
            all_common_before.append(common_before)
            for source, (new, _, _, _, scored_take) in candidate_data.items():
                scored_take["common_spectrum"] = _common_spectrum_report(
                    common_before, new[common_live]
                )

            # Commit this take to every candidate only after all candidates succeed.
            all_before.append(old)
            all_before_envelope.append(old_envelope)
            before_envelope_floored += old_floored
            for source, (new, new_envelope, new_floored, _, scored_take) in candidate_data.items():
                states[source]["after"].append(new)
                states[source]["envelope"].append(new_envelope)
                states[source]["floored"] += new_floored
                states[source]["common_after"].append(new[common_live])
                states[source]["scored_takes"].append(scored_take)
        except (OSError, ValueError, EOFError, struct.error, ZeroDivisionError) as exc:
            skipped.append({"take": take, "reason": str(exc)})

    frames_before = np.concatenate(all_before) if all_before else np.empty(0)
    envelope_before = np.concatenate(all_before_envelope) if all_before_envelope else np.empty(0)
    common_before = np.concatenate(all_common_before) if all_common_before else np.empty(0)
    before_score = float(np.median(frames_before)) if len(frames_before) else None
    before_envelope_score = float(np.mean(envelope_before)) if len(envelope_before) else None
    variants = []
    for source in after_sources:
        state = states[source]
        after_frames = np.concatenate(state["after"]) if state["after"] else np.empty(0)
        envelope_after = np.concatenate(state["envelope"]) if state["envelope"] else np.empty(0)
        after_score = float(np.median(after_frames)) if len(after_frames) else None
        after_envelope_score = float(np.mean(envelope_after)) if len(envelope_after) else None
        common_after = (
            np.concatenate(state["common_after"]) if state["common_after"] else np.empty(0)
        )
        variants.append(
            {
                "after_source": source,
                "common_spectrum": _common_spectrum_report(common_before, common_after),
                "summary": {
                    "before": before_score,
                    "after": after_score,
                    "delta": after_score - before_score
                    if before_score is not None and after_score is not None
                    else None,
                },
                "envelope_mae_db": {
                    "before": before_envelope_score,
                    "after": after_envelope_score,
                    "delta": after_envelope_score - before_envelope_score
                    if before_envelope_score is not None and after_envelope_score is not None
                    else None,
                    "before_floored_frames": before_envelope_floored,
                    "after_floored_frames": state["floored"],
                },
                "scored_takes": state["scored_takes"],
            }
        )

    def rank_key(variant: dict) -> tuple:
        spectral = variant["summary"]["after"]
        envelope = variant["envelope_mae_db"]["after"]
        if rank_by == "envelope":
            return (
                envelope is None,
                envelope or 0.0,
                spectral is None,
                spectral or 0.0,
                variant["after_source"],
            )
        return (
            spectral is None,
            spectral or 0.0,
            envelope is None,
            envelope or 0.0,
            variant["after_source"],
        )

    variants.sort(key=rank_key)
    return {
        "set_id": set_id,
        "set_generation": manifest.get("set_generation"),
        "comparison_id": chosen_id,
        "scope": scope,
        "comparison_status": comparison_status,
        "comparison_reasons": comparison_reasons,
        "reference": oracle,
        "before_source": before,
        "active_frames": len(frames_before),
        "skipped_takes": skipped,
        "rank_by": rank_by,
        "variants": variants,
    }


def compare_set(
    root: Path,
    before: str,
    after: str,
    reference: str | None = None,
    comparison_id: str | None = None,
    assigned_id: str | None = None,
) -> dict:
    """Preserve the single-candidate report over the shared variant engine."""
    report = compare_variants(root, before, [after], reference, comparison_id, assigned_id)
    variant = report["variants"][0]
    return {
        "set_id": report["set_id"],
        "set_generation": report["set_generation"],
        "comparison_id": report["comparison_id"],
        "scope": report["scope"],
        "comparison_status": report["comparison_status"],
        "comparison_reasons": report["comparison_reasons"],
        "reference": report["reference"],
        "before_source": report["before_source"],
        "after_source": variant["after_source"],
        "scored_takes": variant["scored_takes"],
        "common_spectrum": variant["common_spectrum"],
        "skipped_takes": report["skipped_takes"],
        "active_frames": report["active_frames"],
        "summary": variant["summary"],
        "envelope_mae_db": variant["envelope_mae_db"],
    }


def _all_variant_reports(
    indexed: dict[str, Path],
    comparison_filter: str | None,
    reference_filter: str | None,
    rank_by: str,
    reference_contexts: list[dict] | None = None,
) -> tuple[list[dict], list[dict]]:
    """Score each valid v2 comparison row and its listed oracles independently."""
    reports: list[dict] = []
    skipped_sets: list[dict] = []

    def skip(
        set_id: str,
        reason: str,
        comparison_id: str | None = None,
        oracle: str | None = None,
        scope: str | None = None,
    ) -> None:
        entry = {"set_id": set_id, "reason": reason}
        if comparison_id is not None:
            entry["comparison_id"] = comparison_id
        if oracle is not None:
            entry["reference"] = oracle
        if scope is not None:
            entry["scope"] = scope
        skipped_sets.append(entry)

    for set_id, root in indexed.items():
        try:
            manifest = serve.read_manifest(root)
        except (OSError, TypeError, ValueError) as exc:
            skip(set_id, f"cannot read manifest: {exc}", comparison_filter, reference_filter)
            continue
        if not isinstance(manifest, dict) or not manifest:
            skip(set_id, "cannot read manifest", comparison_filter, reference_filter)
            continue
        if manifest.get("schema_version") != 2:
            skip(
                set_id,
                "--all-variants requires a v2 manifest",
                comparison_filter,
                reference_filter,
            )
            continue
        comparisons = manifest.get("comparisons")
        if not isinstance(comparisons, list) or not comparisons:
            skip(
                set_id,
                "v2 manifest has no comparisons",
                comparison_filter,
                reference_filter,
            )
            continue
        if comparison_filter is not None:
            rows = [
                row
                for row in comparisons
                if isinstance(row, dict) and row.get("id") == comparison_filter
            ]
            if not rows:
                skip(
                    set_id,
                    f"comparison {comparison_filter!r} is not listed by this set",
                    comparison_filter,
                    reference_filter,
                )
                continue
        else:
            rows = comparisons

        roles = heard.roles_of("", manifest)
        for row in rows:
            if not isinstance(row, dict):
                skip(set_id, "comparison row is not an object", comparison_filter, reference_filter)
                if reference_contexts is not None:
                    reference_contexts.append(
                        {
                            "set_id": set_id,
                            "set_generation": manifest.get("set_generation"),
                            "comparison_id": None,
                            "scope": None,
                            "baseline_source": None,
                            "reference_sources": [],
                            "candidate_sources": [],
                            "reports": {},
                            "skips": ["comparison row is not an object"],
                        }
                    )
                continue
            cid = row.get("id") if isinstance(row.get("id"), str) else None
            scope = row.get("scope") if isinstance(row.get("scope"), str) else None
            context = None
            if reference_contexts is not None:
                context = {
                    "set_id": set_id,
                    "set_generation": manifest.get("set_generation"),
                    "comparison_id": cid,
                    "scope": scope,
                    "comparison_status": row.get("status"),
                    "baseline_source": None,
                    "reference_sources": [],
                    "candidate_sources": [],
                    "reports": {},
                    "skips": [],
                }
                reference_contexts.append(context)

            def row_skip(
                reason: str,
                oracle: str | None = reference_filter,
                row_set_id: str = set_id,
                row_id: str | None = cid,
                row_scope: str | None = scope,
                row_context: dict | None = context,
            ) -> None:
                skip(row_set_id, reason, row_id, oracle, row_scope)
                if row_context is not None:
                    row_context["skips"].append(
                        f"{oracle}: {reason}" if oracle is not None else reason
                    )

            if cid is None:
                row_skip("comparison row has no string id")
                continue
            if scope not in heard.DEFAULT_COMPARISON:
                row_skip("comparison row has an invalid scope")
                continue
            model_sources = row.get("model_sources")
            if not isinstance(model_sources, list) or not model_sources:
                row_skip("comparison has no model_sources array")
                continue
            if any(not isinstance(key, str) for key in model_sources):
                row_skip("comparison model_sources contains a non-string key")
                continue
            if len(set(model_sources)) != len(model_sources):
                row_skip("comparison model_sources contains duplicates")
                continue
            bad_model = next((key for key in model_sources if roles.get(key) != "model"), None)
            if bad_model is not None:
                row_skip(f"comparison model source {bad_model!r} is missing or is not a model")
                continue

            ambiguous_baseline = scope == "instrument" and {
                "model",
                "model-di",
            }.issubset(model_sources)
            baseline = None
            if not ambiguous_baseline:
                if scope == "instrument" and "model-di" in model_sources:
                    baseline = "model-di"
                elif "model" in model_sources:
                    baseline = "model"
            candidates = [key for key in model_sources if key != baseline] if baseline else []
            if context is not None:
                context["baseline_source"] = baseline
                context["candidate_sources"] = candidates

            raw_oracles = row.get("oracle_sources")
            if raw_oracles is None:
                oracles: list[str] = []
            elif not isinstance(raw_oracles, list):
                row_skip("comparison oracle_sources is not an array")
                continue
            elif any(not isinstance(key, str) for key in raw_oracles):
                row_skip("comparison oracle_sources contains a non-string key")
                continue
            elif len(set(raw_oracles)) != len(raw_oracles):
                row_skip("comparison oracle_sources contains duplicates")
                continue
            else:
                oracles = raw_oracles
            if context is not None:
                context["reference_sources"] = oracles

            selected_oracles = (
                [key for key in oracles if key == reference_filter]
                if reference_filter is not None
                else oracles
            )
            if reference_filter is not None and not selected_oracles:
                row_skip(f"reference {reference_filter!r} is not listed by this comparison")
                continue
            if not selected_oracles:
                row_skip("comparison has no oracle source", oracle=None)
                continue

            status = row.get("status")
            row_reasons = row.get("reasons")
            unavailable_reason = "comparison is unavailable"
            if isinstance(row_reasons, list):
                notes = [reason for reason in row_reasons if isinstance(reason, str)]
                if notes:
                    unavailable_reason += ": " + "; ".join(notes)
            for oracle in selected_oracles:
                if roles.get(oracle) not in {"reference", "comparison"}:
                    row_skip(f"oracle source {oracle!r} is missing or has an invalid role", oracle)
                    continue
                if status == "unavailable":
                    row_skip(unavailable_reason, oracle)
                    continue
                if ambiguous_baseline:
                    row_skip(
                        "instrument comparison declares both model and model-di baselines", oracle
                    )
                    continue
                if baseline is None:
                    row_skip("comparison has no declared model or model-di baseline", oracle)
                    continue
                if not candidates:
                    row_skip("comparison has no candidate model sources", oracle)
                    continue
                try:
                    report = compare_variants(
                        root,
                        baseline,
                        candidates,
                        reference=oracle,
                        comparison_id=cid,
                        assigned_id=set_id,
                        rank_by=rank_by,
                        manifest=manifest,
                    )
                    reports.append(report)
                    if context is not None:
                        context["reports"][oracle] = report
                except (OSError, TypeError, ValueError) as exc:
                    row_skip(str(exc), oracle)
    return reports, skipped_sets


def _reference_summary(context: dict, rank_by: str) -> dict:
    """Aggregate a single manifest comparison row across its listed oracles."""
    reasons = list(context["skips"])
    references = context["reference_sources"]
    baseline = context["baseline_source"]
    candidates = context["candidate_sources"]
    reports = context["reports"]

    if context.get("comparison_status") != "matched":
        reasons.append(
            f"comparison status is {context.get('comparison_status')!r}, expected 'matched'"
        )
    if not references:
        reasons.append("comparison has no declared references")
    if baseline is None:
        reasons.append("comparison has no unambiguous baseline")
    if not candidates:
        reasons.append("comparison has no candidate models")

    take_sets: list[tuple[str, ...]] = []
    by_reference: dict[str, dict[str, dict]] = {}
    for reference in references:
        report = reports.get(reference)
        if report is None:
            reasons.append(f"reference {reference!r} was not scored")
            continue
        if report["skipped_takes"]:
            reasons.append(f"reference {reference!r} has skipped takes")
        candidate_map = {variant["after_source"]: variant for variant in report["variants"]}
        if set(candidate_map) != set(candidates):
            reasons.append(f"reference {reference!r} has a different candidate set")
        take_ids: tuple[str, ...] | None = None
        for variant in report["variants"]:
            variant_take_ids = tuple(item["take"] for item in variant["scored_takes"])
            if take_ids is not None and variant_take_ids != take_ids:
                reasons.append(f"reference {reference!r} has differing candidate take sets")
            take_ids = variant_take_ids if take_ids is None else take_ids
            if any(item["common_spectrum"]["frames"] <= 0 for item in variant["scored_takes"]):
                reasons.append(f"reference {reference!r} has a take with zero common frames")
        take_ids = take_ids or ()
        if not take_ids:
            reasons.append(f"reference {reference!r} has no scored takes")
        take_sets.append(take_ids)
        if report["active_frames"] is None or report["active_frames"] <= 0:
            reasons.append(f"reference {reference!r} has no active frames")
        by_reference[reference] = candidate_map

    if take_sets and any(takes != take_sets[0] for takes in take_sets[1:]):
        reasons.append("references have differing scored take sets")

    candidate_summaries = []
    for candidate in candidates:
        per_reference = []
        for reference in references:
            report = reports.get(reference)
            variant = by_reference.get(reference, {}).get(candidate)
            if report is None or variant is None:
                metric = {
                    "reference": reference,
                    "active_frames": None if report is None else report["active_frames"],
                    "common_frames": None,
                    "spectrum_delta": None,
                    "common_delta": None,
                    "envelope_delta_db": None,
                }
            else:
                common = variant["common_spectrum"]
                envelope = variant["envelope_mae_db"]
                metric = {
                    "reference": reference,
                    "active_frames": report["active_frames"],
                    "common_frames": common["frames"],
                    "spectrum_delta": variant["summary"]["delta"],
                    "common_delta": common["delta"],
                    "envelope_delta_db": envelope["delta"],
                }
                if any(
                    value is None
                    for value in (
                        metric["spectrum_delta"],
                        metric["common_delta"],
                        metric["envelope_delta_db"],
                    )
                ):
                    reasons.append(f"reference {reference!r} has a null candidate metric")
            per_reference.append(metric)
        candidate_summaries.append(
            {
                "after_source": candidate,
                "per_reference": per_reference,
                "worst_deltas": None,
                "improving_counts": None,
                "rank": None,
            }
        )

    reasons = list(dict.fromkeys(reasons))
    complete = not reasons
    if complete:
        for candidate_summary in candidate_summaries:
            entries = candidate_summary["per_reference"]
            metrics = {
                "spectrum": [entry["spectrum_delta"] for entry in entries],
                "common_spectrum": [entry["common_delta"] for entry in entries],
                "envelope_db": [entry["envelope_delta_db"] for entry in entries],
            }
            candidate_summary["worst_deltas"] = {
                key: max(values) for key, values in metrics.items()
            }
            candidate_summary["improving_counts"] = {
                key: sum(value < 0.0 for value in values) for key, values in metrics.items()
            }
        rank_keys = sorted(
            candidate_summaries,
            key=lambda summary: (
                (
                    summary["worst_deltas"]["envelope_db"],
                    summary["worst_deltas"]["spectrum"],
                    summary["after_source"],
                )
                if rank_by == "envelope"
                else (
                    summary["worst_deltas"]["spectrum"],
                    summary["worst_deltas"]["envelope_db"],
                    summary["after_source"],
                )
            ),
        )
        ranks = {summary["after_source"]: index for index, summary in enumerate(rank_keys, 1)}
        for candidate_summary in candidate_summaries:
            candidate_summary["rank"] = ranks[candidate_summary["after_source"]]

    return {
        "set_id": context["set_id"],
        "set_generation": context["set_generation"],
        "scope": context["scope"],
        "comparison_id": context["comparison_id"],
        "comparison_status": context.get("comparison_status"),
        "baseline_source": baseline,
        "references": references,
        "complete": complete,
        "incomplete_reasons": reasons,
        "rank_by": rank_by,
        "candidates": candidate_summaries,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directories", nargs="*", help="audition set directory or directories")
    parser.add_argument("--before", help="existing model source key")
    parser.add_argument(
        "--after",
        action="append",
        help="new model source key; repeat for candidates",
    )
    parser.add_argument(
        "--all-variants",
        action="store_true",
        help="score every candidate listed by every v2 comparison; incompatible with --before/--after",
    )
    parser.add_argument(
        "--across-references",
        action="store_true",
        help="summarize candidate trade-offs across every oracle; requires --all-variants",
    )
    parser.add_argument("--reference", help="reference source key when a comparison is ambiguous")
    parser.add_argument("--comparison", help="manifest comparison id when more than one qualifies")
    parser.add_argument(
        "--rank-by",
        choices=("spectrum", "envelope"),
        default="spectrum",
        help="rank by spectral distance first (default) or envelope MAE first",
    )
    parser.add_argument("--json", action="store_true", help="emit machine-readable JSON")
    args = parser.parse_args(argv)
    if args.across_references and not args.all_variants:
        parser.error("--across-references requires --all-variants")
    if args.across_references and args.reference is not None:
        parser.error("--across-references cannot be combined with --reference")
    if args.all_variants:
        if args.before is not None or args.after:
            parser.error("--all-variants cannot be combined with --before or --after")
    else:
        if args.before is None or not args.after:
            parser.error("--before and at least one --after source are required")
        if len(set(args.after)) != len(args.after):
            parser.error("--after sources must be unique")
        if args.before in args.after:
            parser.error("--before must not also be an --after candidate")
    roots = serve.discover(args.directories)
    if not roots:
        parser.error("no audition set was found")
    indexed: dict[str, Path] = {}
    for root in roots:
        indexed[serve.assign_id(root, indexed)] = root
    if args.all_variants:
        reference_contexts: list[dict] = []
        reports, skipped_sets = _all_variant_reports(
            indexed,
            args.comparison,
            args.reference,
            args.rank_by,
            reference_contexts if args.across_references else None,
        )
        reference_summaries = (
            [_reference_summary(context, args.rank_by) for context in reference_contexts]
            if args.across_references
            else None
        )
    else:
        reports = []
        skipped_sets = []
        for set_id, root in indexed.items():
            try:
                if len(args.after) == 1:
                    reports.append(
                        compare_set(
                            root,
                            args.before,
                            args.after[0],
                            args.reference,
                            args.comparison,
                            assigned_id=set_id,
                        )
                    )
                else:
                    reports.append(
                        compare_variants(
                            root,
                            args.before,
                            args.after,
                            args.reference,
                            args.comparison,
                            assigned_id=set_id,
                            rank_by=args.rank_by,
                        )
                    )
            except (OSError, TypeError, ValueError) as exc:
                skipped_sets.append({"set_id": set_id, "reason": str(exc)})

    if args.json:
        if args.all_variants:
            output: dict = {"sets": reports, "skipped_sets": skipped_sets}
            if reference_summaries is not None:
                output["reference_summaries"] = reference_summaries
        else:
            output = (
                reports[0]
                if len(indexed) == 1 and reports
                else {
                    "sets": reports,
                    "skipped_sets": skipped_sets,
                }
            )
        print(json.dumps(output, ensure_ascii=False, indent=2, allow_nan=False))
    else:
        for report in reports:
            comparison = report["comparison_id"] or "legacy"
            if "variants" in report:
                print(
                    f"{report['set_id']} ({comparison}, {report['scope']}, "
                    f"reference {report['reference'] or 'none'}, "
                    f"{report['comparison_status'] or 'status unknown'}, "
                    f"{report['set_generation'] or 'unknown generation'}): "
                    f"{len(report['skipped_takes'])} skipped takes; ranked by {report['rank_by']}"
                )
                for reason in report["comparison_reasons"]:
                    print(f"  comparison reason: {reason}")
                for rank, variant in enumerate(report["variants"], start=1):
                    summary = variant["summary"]
                    envelope = variant["envelope_mae_db"]
                    common = variant["common_spectrum"]
                    if summary["before"] is None:
                        values = "unscored"
                        envelope_values = "envelope MAE unscored"
                    else:
                        values = (
                            f"spectral before {summary['before']:.4f}, "
                            f"after {summary['after']:.4f}, delta {summary['delta']:+.4f}"
                        )
                        envelope_values = (
                            f"envelope MAE before {envelope['before']:.2f} dB, "
                            f"after {envelope['after']:.2f} dB, delta {envelope['delta']:+.2f} dB "
                            f"(floored {envelope['before_floored_frames']}/"
                            f"{envelope['after_floored_frames']} frames)"
                        )
                    common_values = _common_spectrum_text(common, report["active_frames"])
                    print(
                        f"  #{rank} {variant['after_source']}: {values}; "
                        f"{len(variant['scored_takes'])} common takes; {envelope_values}; "
                        f"{common_values}"
                    )
                    for line in _per_take_regression_text(variant["scored_takes"]):
                        print(f"    {line}")
            else:
                summary = report["summary"]
                values = (
                    "unscored"
                    if summary["before"] is None
                    else (
                        f"before {summary['before']:.4f}, after {summary['after']:.4f}, "
                        f"delta {summary['delta']:+.4f}"
                    )
                )
                envelope = report["envelope_mae_db"]
                common = report["common_spectrum"]
                envelope_values = (
                    "envelope MAE unscored"
                    if envelope["before"] is None
                    else (
                        f"envelope MAE before {envelope['before']:.2f} dB, "
                        f"after {envelope['after']:.2f} dB, delta {envelope['delta']:+.2f} dB "
                        f"(floored {envelope['before_floored_frames']}/"
                        f"{envelope['after_floored_frames']} frames)"
                    )
                )
                common_values = _common_spectrum_text(common, report["active_frames"])
                print(
                    f"{report['set_id']} ({comparison}, {report['scope']}, "
                    f"{report['comparison_status'] or 'status unknown'}, "
                    f"{report['set_generation'] or 'unknown generation'}): "
                    f"{values}; {len(report['scored_takes'])} scored, "
                    f"{len(report['skipped_takes'])} skipped takes; {envelope_values}; "
                    f"{common_values}"
                )
                for reason in report["comparison_reasons"]:
                    print(f"  comparison reason: {reason}")
            for skipped in report["skipped_takes"]:
                print(f"  skipped {skipped['take'] or '(unknown take)'}: {skipped['reason']}")
        for skipped in skipped_sets:
            comparison = skipped.get("comparison_id")
            oracle = skipped.get("reference")
            context = ", ".join(
                part
                for part in (
                    f"comparison {comparison}" if comparison else None,
                    f"reference {oracle}" if oracle else None,
                )
                if part is not None
            )
            suffix = f" ({context})" if context else ""
            print(f"{skipped['set_id']}{suffix}: skipped set: {skipped['reason']}")
        if args.across_references:
            for summary in reference_summaries:
                print(
                    f"reference summary {summary['set_id']} "
                    f"({summary['comparison_id'] or 'unknown comparison'}, "
                    f"{summary['scope'] or 'unknown scope'}, "
                    f"baseline {summary['baseline_source'] or 'unknown'}, "
                    f"references {', '.join(summary['references']) or 'none'}):"
                )
                if not summary["complete"]:
                    print(f"  incomplete: {'; '.join(summary['incomplete_reasons'])}")
                    continue
                print(
                    f"  candidates ranked by worst {'envelope' if args.rank_by == 'envelope' else 'spectrum'} delta"
                )
                for candidate in sorted(summary["candidates"], key=lambda item: item["rank"]):
                    worst = candidate["worst_deltas"]
                    improving = candidate["improving_counts"]
                    print(
                        f"  #{candidate['rank']} {candidate['after_source']}: "
                        f"worst spectrum {worst['spectrum']:+.4f}, "
                        f"common {worst['common_spectrum']:+.4f}, "
                        f"envelope {worst['envelope_db']:+.2f} dB; "
                        f"improved on spectrum {improving['spectrum']}, "
                        f"common {improving['common_spectrum']}, "
                        f"envelope {improving['envelope_db']} "
                        f"of {len(summary['references'])} reference(s)"
                    )
    has_scores = any(
        any(variant["scored_takes"] for variant in report["variants"])
        if "variants" in report
        else bool(report["scored_takes"])
        for report in reports
    )
    if not has_scores:
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
