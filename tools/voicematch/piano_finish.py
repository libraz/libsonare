"""Build switchable piano finish variants from the same dry stereo render.

The synth render remains the instrument signal.  This module applies existing
libsonare mastering processors in explicit, inspectable chains so a listening
page can compare the instrument output with a few finished mixes.
"""

from __future__ import annotations

import math
from collections.abc import Mapping
from typing import Any

import numpy as np


def _step(processor: str, **params: float) -> dict[str, Any]:
    return {"processor": processor, "params": params}


_HALL_22 = _step("effects.reverb.fdn", dryWet=0.18, decaySec=2.2)
_COMPRESSOR_2_TO_1 = _step(
    "dynamics.compressor", thresholdDb=-32.0, ratio=2.0, attackMs=25.0, releaseMs=180.0
)
_IMAGER_111 = _step("stereo.imager", width=1.11)


def _clone_step(step: dict[str, Any]) -> dict[str, Any]:
    return {"processor": step["processor"], "params": dict(step["params"])}


CHAINS: dict[str, list[dict[str, Any]]] = {
    "dry": [],
    "hall": [_clone_step(_HALL_22)],
    "compressor": [_clone_step(_COMPRESSOR_2_TO_1)],
    "hall_compressor": [
        _clone_step(_HALL_22),
        _clone_step(_COMPRESSOR_2_TO_1),
    ],
    "recital": [
        _clone_step(_HALL_22),
        _clone_step(_COMPRESSOR_2_TO_1),
        _clone_step(_IMAGER_111),
    ],
    "studio": [
        {"processor": "effects.reverb.fdn", "params": {"dryWet": 0.1, "decaySec": 1.1}},
        {"processor": "stereo.imager", "params": {"width": 1.08}},
    ],
    "pop": [
        {"processor": "effects.reverb.fdn", "params": {"dryWet": 0.12, "decaySec": 1.4}},
        {
            "processor": "dynamics.compressor",
            "params": {
                "thresholdDb": -26.0,
                "ratio": 2.2,
                "attackMs": 20.0,
                "releaseMs": 160.0,
            },
        },
        {"processor": "stereo.imager", "params": {"width": 1.12}},
    ],
    "concert": [
        _clone_step(_HALL_22),
        _clone_step(_IMAGER_111),
    ],
}

_MATCH_HEADROOM_DB = 0.25


def _audio(audio: Any, sample_rate: int) -> np.ndarray:
    """Validate and return contiguous float32 stereo."""
    if not isinstance(sample_rate, (int, np.integer)) or isinstance(sample_rate, bool):
        raise TypeError("sample_rate must be an integer")
    if sample_rate <= 0:
        raise ValueError("sample_rate must be positive")
    out = np.asarray(audio, dtype=np.float32)
    if out.ndim != 2 or out.shape[1] != 2:
        raise ValueError("audio must have shape (frames, 2)")
    if out.shape[0] == 0:
        raise ValueError("audio must contain at least one frame")
    if not np.isfinite(out).all():
        raise ValueError("audio must contain only finite samples")
    return np.ascontiguousarray(out)


def _apply_chain(audio: np.ndarray, sample_rate: int, chain: list[dict[str, Any]]) -> np.ndarray:
    if not chain:
        return audio.copy()

    from libsonare import mastering_apply_processor_stereo

    out = audio
    frame_count = len(audio)
    for step in chain:
        result = mastering_apply_processor_stereo(
            step["processor"],
            np.ascontiguousarray(out[:, 0]),
            np.ascontiguousarray(out[:, 1]),
            sample_rate,
            dict(step["params"]),
        )
        rendered = np.column_stack((result.left, result.right)).astype(np.float32, copy=False)
        latency = int(result.latency_samples)
        if latency < 0 or latency > len(rendered):
            raise RuntimeError(f"{step['processor']} returned invalid latency {latency}")
        if latency:
            rendered = rendered[latency:]
        if len(rendered) < frame_count:
            rendered = np.pad(rendered, ((0, frame_count - len(rendered)), (0, 0)))
        elif len(rendered) > frame_count:
            rendered = rendered[:frame_count]
        out = np.ascontiguousarray(rendered, dtype=np.float32)
    return out


def finish(audio: Any, sample_rate: int) -> dict[str, np.ndarray]:
    """Render the dry signal through the configured piano finish candidates.

    Every chain starts from the same input.  A reported processor latency is
    removed from its front and any shortened buffer is padded at the end, so
    all candidates remain the same duration and onset-aligned.
    """
    source = _audio(audio, sample_rate)
    return {name: _apply_chain(source, sample_rate, chain) for name, chain in CHAINS.items()}


def _measure(audio: np.ndarray, sample_rate: int) -> tuple[float, float]:
    from libsonare import lufs_interleaved, metering_true_peak_dbtp

    interleaved = audio.reshape(-1)
    loudness = float(lufs_interleaved(interleaved, 2, sample_rate).integrated_lufs)
    true_peak = max(
        float(metering_true_peak_dbtp(np.ascontiguousarray(audio[:, channel]), sample_rate))
        for channel in range(2)
    )
    if not math.isfinite(loudness) or not math.isfinite(true_peak):
        raise ValueError("audio must have measurable loudness and true peak")
    return loudness, true_peak


def match(
    tracks: Mapping[str, Any],
    sample_rate: int,
    target_lufs: float = -21.0,
    ceiling_dbtp: float = -1.0,
) -> tuple[dict[str, np.ndarray], dict[str, Any]]:
    """Match candidate levels with gain only and a shared peak-safe LUFS target.

    Per-track gain makes the integrated loudness comparable.  The common target
    is reduced as needed to leave ``_MATCH_HEADROOM_DB`` below the requested
    true-peak ceiling for every track.
    """
    if not isinstance(tracks, Mapping) or not tracks:
        raise ValueError("tracks must be a non-empty mapping")
    if not math.isfinite(float(target_lufs)) or not math.isfinite(float(ceiling_dbtp)):
        raise ValueError("target_lufs and ceiling_dbtp must be finite")
    if target_lufs > -21.0:
        raise ValueError("target_lufs must be at most -21 LUFS")

    audio_by_key = {str(key): _audio(value, sample_rate) for key, value in tracks.items()}
    shapes = {array.shape for array in audio_by_key.values()}
    if len(shapes) != 1:
        raise ValueError("all tracks must have the same frame count and channel count")

    before: dict[str, dict[str, float]] = {}
    for key, array in audio_by_key.items():
        loudness, true_peak = _measure(array, sample_rate)
        before[key] = {"input_lufs": loudness, "input_true_peak_dbtp": true_peak}

    safe_target = min(
        float(target_lufs),
        *(
            levels["input_lufs"]
            + float(ceiling_dbtp)
            - levels["input_true_peak_dbtp"]
            - _MATCH_HEADROOM_DB
            for levels in before.values()
        ),
    )

    matched: dict[str, np.ndarray] = {}
    readings: dict[str, dict[str, float]] = {}
    for key, array in audio_by_key.items():
        gain_db = safe_target - before[key]["input_lufs"]
        gain = 10.0 ** (gain_db / 20.0)
        output = np.asarray(array * gain, dtype=np.float32)
        output_lufs, output_true_peak = _measure(output, sample_rate)
        # The absolute loudness gate can admit more of a quiet decay after
        # the first gain change. Correct against the measured output.
        correction = min(safe_target - output_lufs, ceiling_dbtp - 0.1 - output_true_peak)
        if abs(correction) > 0.01:
            gain_db += correction
            output = np.asarray(array * (10.0 ** (gain_db / 20.0)), dtype=np.float32)
            output_lufs, output_true_peak = _measure(output, sample_rate)
        if output_true_peak > float(ceiling_dbtp) - 0.05:
            raise RuntimeError(f"matched track {key!r} exceeded the true-peak ceiling")
        if abs(output_lufs - safe_target) > 0.12:
            raise RuntimeError(f"track {key!r} could not reach the shared loudness target")
        matched[key] = output
        readings[key] = {
            **before[key],
            "gain_db": float(gain_db),
            "output_lufs": output_lufs,
            "output_true_peak_dbtp": output_true_peak,
        }

    measurements = {
        "target_lufs": safe_target,
        "ceiling_dbtp": float(ceiling_dbtp),
        "true_peak_headroom_db": _MATCH_HEADROOM_DB,
        "tracks": readings,
    }
    return matched, measurements
