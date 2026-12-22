from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

import numpy as np
import pytest
from piano_finish import CHAINS, finish, match
from render_model import DEFAULT_LIBRARY


# The ctypes loader keeps the first library it opens. Other harness tests
# select their own tuning build later in this same pytest process.
@pytest.mark.skipif(
    not os.getenv("SONARE_LIB_PATH") and not DEFAULT_LIBRARY.is_file(),
    reason="native DSP checks require a shared library (set SONARE_LIB_PATH)",
)
@pytest.mark.parametrize(
    "case",
    [
        "_finish_returns_time_aligned_stereo_candidates",
        "_match_uses_one_lufs_target_and_respects_true_peak_ceiling",
        "_match_measures_stereo_true_peak_per_channel",
        "_match_rejects_silence_and_mismatched_shapes",
    ],
)
def test_native_finish(case):
    subprocess.run(
        [sys.executable, "-c", f"import test_piano_finish as checks; checks.{case}()"],
        cwd=Path(__file__).resolve().parent,
        check=True,
    )


def _piano_like(sample_rate: int = 48_000, seconds: float = 2.0, gain: float = 0.5) -> np.ndarray:
    frames = int(sample_rate * seconds)
    time = np.arange(frames, dtype=np.float64) / sample_rate
    envelope = np.minimum(time * 80.0, 1.0) * np.exp(-0.7 * time)
    left = (
        gain
        * envelope
        * (
            np.sin(2.0 * np.pi * 261.63 * time)
            + 0.22 * np.sin(2.0 * np.pi * 523.25 * time)
            + 0.08 * np.sin(2.0 * np.pi * 784.88 * time)
        )
    )
    right = (
        gain
        * envelope
        * (
            np.sin(2.0 * np.pi * 261.63 * time + 0.12)
            + 0.22 * np.sin(2.0 * np.pi * 523.25 * time + 0.21)
            + 0.08 * np.sin(2.0 * np.pi * 784.88 * time + 0.32)
        )
    )
    return np.column_stack((left, right)).astype(np.float32)


def test_chains_are_serializable_and_have_explicit_order() -> None:
    import json

    assert json.loads(json.dumps(CHAINS)) == CHAINS
    assert CHAINS["dry"] == []
    assert [step["processor"] for step in CHAINS["hall_compressor"]] == [
        "effects.reverb.fdn",
        "dynamics.compressor",
    ]
    assert [step["processor"] for step in CHAINS["recital"]] == [
        "effects.reverb.fdn",
        "dynamics.compressor",
        "stereo.imager",
    ]
    assert CHAINS["recital"][-1]["params"]["width"] == 1.11


def _finish_returns_time_aligned_stereo_candidates() -> None:
    source = _piano_like()
    rendered = finish(source, 48_000)

    assert rendered.keys() == CHAINS.keys()
    np.testing.assert_array_equal(rendered["dry"], source)
    for candidate in rendered.values():
        assert candidate.shape == source.shape
        assert candidate.dtype == np.float32
        assert np.isfinite(candidate).all()

    assert not np.array_equal(rendered["hall"], source)
    assert not np.array_equal(rendered["compressor"], source)
    assert not np.array_equal(rendered["studio"], rendered["concert"])
    assert not np.array_equal(rendered["pop"], rendered["recital"])


def _match_uses_one_lufs_target_and_respects_true_peak_ceiling() -> None:
    import libsonare

    source = _piano_like(seconds=2.5, gain=0.7)
    tracks = {"loud": source, "quiet": source * np.float32(0.31)}
    outputs, readings = match(tracks, 48_000)

    assert outputs.keys() == tracks.keys()
    assert readings["target_lufs"] <= -21.0
    assert readings["ceiling_dbtp"] == -1.0
    for key, output in outputs.items():
        assert output.shape == tracks[key].shape
        assert output.dtype == np.float32
        assert readings["tracks"][key]["output_lufs"] == pytest.approx(
            readings["target_lufs"], abs=0.12
        )
        assert readings["tracks"][key]["output_true_peak_dbtp"] <= -1.0
        channel_peaks = [
            libsonare.metering_true_peak_dbtp(np.ascontiguousarray(output[:, channel]), 48_000)
            for channel in range(2)
        ]
        assert readings["tracks"][key]["output_true_peak_dbtp"] == pytest.approx(
            max(channel_peaks), abs=0.02
        )
    assert np.allclose(
        readings["tracks"]["loud"]["output_lufs"],
        readings["tracks"]["quiet"]["output_lufs"],
        atol=0.12,
    )


def _match_measures_stereo_true_peak_per_channel() -> None:
    import libsonare

    sample_rate = 48_000
    time = np.arange(sample_rate * 2, dtype=np.float64) / sample_rate
    left = 0.82 * np.sin(2.0 * np.pi * 997.0 * time)
    right = -0.13 * np.sin(2.0 * np.pi * 1703.0 * time + 0.4)
    source = np.column_stack((left, right)).astype(np.float32)
    outputs, readings = match({"wide-level": source}, sample_rate)
    output = outputs["wide-level"]
    expected = max(
        libsonare.metering_true_peak_dbtp(np.ascontiguousarray(output[:, channel]), sample_rate)
        for channel in range(2)
    )
    assert readings["tracks"]["wide-level"]["output_true_peak_dbtp"] == pytest.approx(
        expected, abs=0.02
    )


def _match_rejects_silence_and_mismatched_shapes() -> None:
    source = _piano_like(seconds=2.0)
    with pytest.raises(ValueError, match="same frame count"):
        match({"a": source, "b": source[:-1]}, 48_000)
    with pytest.raises(ValueError, match="measurable loudness"):
        match({"silent": np.zeros_like(source)}, 48_000)


@pytest.mark.parametrize(
    "audio,sample_rate",
    [
        (np.zeros((0, 2), dtype=np.float32), 48_000),
        (np.zeros((16, 1), dtype=np.float32), 48_000),
        (np.array([[np.nan, 0.0]], dtype=np.float32), 48_000),
        (np.zeros((16, 2), dtype=np.float32), 0),
    ],
)
def test_finish_rejects_unusable_input(audio: np.ndarray, sample_rate: int) -> None:
    with pytest.raises((TypeError, ValueError)):
        finish(audio, sample_rate)
