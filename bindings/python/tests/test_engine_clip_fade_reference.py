"""Clip-wide fade window: segments sharing a window play one fade across their seam."""

from __future__ import annotations

import numpy as np
import pytest

from libsonare import (
    EngineBounceOptions,
    EngineClip,
    RealtimeEngine,
    SonareValueError,
)

_RATE = 48000
_TOTAL = 102000
_SPLIT = 24000
_FADE = 96000


def _render(clips: list[EngineClip]) -> np.ndarray:
    """Render the clips offline at 120 BPM and return the left channel."""
    with RealtimeEngine(sample_rate=_RATE, max_block_size=1024) as engine:
        engine.set_tempo(120.0)
        engine.set_clips(clips)
        engine.play()
        result = engine.bounce_offline(
            EngineBounceOptions(
                total_frames=_TOTAL,
                block_size=1024,
                num_channels=2,
                source_sample_rate=_RATE,
                target_sample_rate=_RATE,
            )
        )
    return np.asarray(result.interleaved[0::2], dtype=np.float64)


def _dc(frames: int) -> list[list[float]]:
    return [[1.0] * frames, [1.0] * frames]


def _segments() -> list[EngineClip]:
    # 120 BPM at 48 kHz: one beat is 24000 samples, so ppq 1.0 is frame 24000.
    return [
        EngineClip(
            id=1,
            channels=_dc(_TOTAL),
            start_ppq=0.0,
            length_samples=_SPLIT,
            fade_in_samples=_FADE,
            fade_reference_offset_samples=0,
            fade_reference_length_samples=_TOTAL,
        ),
        EngineClip(
            id=2,
            channels=_dc(_TOTAL),
            start_ppq=1.0,
            clip_offset_samples=_SPLIT,
            length_samples=_TOTAL - _SPLIT,
            fade_in_samples=_FADE,
            fade_reference_offset_samples=_SPLIT,
            fade_reference_length_samples=_TOTAL,
        ),
    ]


def _whole() -> EngineClip:
    return EngineClip(
        id=1, channels=_dc(_TOTAL), start_ppq=0.0, length_samples=_TOTAL, fade_in_samples=_FADE
    )


def test_segments_sharing_a_window_play_one_clip_wide_fade() -> None:
    unfaded = _render(
        [EngineClip(id=1, channels=_dc(_TOTAL), start_ppq=0.0, length_samples=_TOTAL)]
    )
    split = _render(_segments()) / unfaded
    whole = _render([_whole()]) / unfaded

    assert split[12000] == pytest.approx(0.125, rel=1e-4)
    assert split[_SPLIT] == pytest.approx(0.25, rel=1e-4)
    assert np.max(np.abs(split - whole)) < 1e-6


def _clip(**fields: object) -> EngineClip:
    return EngineClip(id=1, channels=[[1.0] * 200], start_ppq=0.0, length_samples=60, **fields)  # type: ignore[arg-type]


def _apply(clip: EngineClip, how: str) -> None:
    with RealtimeEngine(sample_rate=_RATE, max_block_size=128) as engine:
        if how == "set":
            engine.set_clips([clip])
        else:
            engine.upsert_clip(clip)


@pytest.mark.parametrize("how", ["set", "upsert"])
@pytest.mark.parametrize(
    ("fields", "message"),
    [
        (
            {"fade_reference_offset_samples": -1, "fade_reference_length_samples": 100},
            "fade_reference_offset_samples",
        ),
        ({"fade_reference_length_samples": -1}, "fade_reference_length_samples"),
        (
            {"fade_reference_length_samples": 0},
            "fade_reference_length_samples must be an integer of at least 1",
        ),
        (
            {"fade_reference_offset_samples": 5},
            "fade_reference_offset_samples must be 0 unless "
            "{subject}.fade_reference_length_samples is positive",
        ),
        (
            {"fade_reference_offset_samples": 50, "fade_reference_length_samples": 100},
            "plus the clip's playback length must be at most",
        ),
    ],
)
def test_refuses_edge_values(how: str, fields: dict[str, int], message: str) -> None:
    subject = "clips[0]" if how == "set" else "clip"
    with pytest.raises(SonareValueError) as caught:
        _apply(_clip(**fields), how)
    assert message.replace("{subject}", subject) in str(caught.value)
    if "at least 1" in message:
        assert f"{subject}.{message}" in str(caught.value)


@pytest.mark.parametrize("how", ["set", "upsert"])
@pytest.mark.parametrize(
    "fields",
    [
        {"fade_reference_offset_samples": None},
        {"fade_reference_length_samples": "1"},
    ],
)
def test_refuses_a_wrong_type(how: str, fields: dict[str, object]) -> None:
    with pytest.raises(TypeError):
        _apply(_clip(**fields), how)


@pytest.mark.parametrize("how", ["set", "upsert"])
@pytest.mark.parametrize(
    "fields",
    [
        {"fade_reference_offset_samples": 1.5, "fade_reference_length_samples": 102000},
        {"fade_reference_length_samples": 1.5},
    ],
)
def test_refuses_a_fractional_frame_count(how: str, fields: dict[str, object]) -> None:
    with pytest.raises(SonareValueError):
        _apply(_clip(**fields), how)
