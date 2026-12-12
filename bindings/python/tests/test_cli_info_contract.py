"""Source-channel probing and vectorized ``info`` CLI contracts."""

from __future__ import annotations

import json
import math
import wave
from types import SimpleNamespace

import numpy as np
import pytest

from libsonare import Audio, ErrorCode, _cli_analysis
from libsonare._runtime import SonareError

from ._helpers import raises_coded


def _patch_info_tags(monkeypatch, tags: dict[str, str]) -> None:
    from libsonare import audio

    monkeypatch.setattr(_cli_analysis, "_read_audio_bounded", lambda path: b"source bytes")
    monkeypatch.setattr(
        audio,
        "read_audio_tags",
        lambda data: tags if data == b"source bytes" else pytest.fail("unexpected audio bytes"),
    )


def _write_wav(path, *, channels: int, frames: int = 32, sample_rate: int = 22050) -> None:
    with wave.open(str(path), "wb") as wav:
        wav.setnchannels(channels)
        wav.setsampwidth(2)
        wav.setframerate(sample_rate)
        wav.writeframes(b"\x00\x00" * channels * frames)


def test_audio_file_num_channels_probes_source_without_changing_mono_audio(tmp_path) -> None:
    source = tmp_path / "stereo.wav"
    _write_wav(source, channels=2)

    assert Audio.file_num_channels(str(source)) == 2
    with Audio.from_file(str(source)) as audio:
        assert audio.data.ndim == 1
        assert audio.length == 32


def test_audio_file_num_channels_propagates_probe_failure(tmp_path) -> None:
    missing = tmp_path / "missing.wav"
    with pytest.raises(SonareError):
        Audio.file_num_channels(str(missing))


def test_info_json_uses_vectorized_float64_reductions_and_source_channels(monkeypatch, capsys):
    class NonIteratingArray(np.ndarray):
        def __iter__(self):
            raise AssertionError("info must use NumPy reductions, not Python iteration")

    samples = np.asarray([0.5, -0.25, 0.0], dtype=np.float32).view(NonIteratingArray)
    tags = {"title": "A title", "artist": "An artist"}
    monkeypatch.setattr(_cli_analysis, "_load_audio", lambda path: (samples, 10))
    monkeypatch.setattr(Audio, "file_num_channels", lambda path: 2)
    _patch_info_tags(monkeypatch, tags)

    args = SimpleNamespace(file="stereo.mp3", json=True)
    assert _cli_analysis.cmd_info(args) == 0
    payload = json.loads(capsys.readouterr().out)

    assert set(payload) == {
        "path",
        "duration",
        "sample_rate",
        "channels",
        "samples",
        "peak_db",
        "rms_db",
        "tags",
    }
    assert payload["tags"] == tags
    assert payload["channels"] == 2
    assert payload["samples"] == 3
    assert payload["duration"] == pytest.approx(0.3)
    assert payload["peak_db"] == pytest.approx(20.0 * math.log10(0.5))
    expected_rms = math.sqrt((0.5**2 + 0.25**2) / 3.0)
    assert payload["rms_db"] == pytest.approx(20.0 * math.log10(expected_rms))


def test_info_rejects_successful_zero_channel_probe(monkeypatch):
    monkeypatch.setattr(_cli_analysis, "_load_audio", lambda path: (np.zeros(1), 10))
    monkeypatch.setattr(Audio, "file_num_channels", lambda path: 0)

    with raises_coded(ErrorCode.INVALID_FORMAT, match="invalid audio channel count"):
        _cli_analysis.cmd_info(SimpleNamespace(file="broken.wav", json=True))


def test_info_reports_the_real_channel_probe_failure_without_a_wav_fallback(
    monkeypatch, tmp_path
) -> None:
    """cmd_info propagates file_num_channels's own failure rather than reading
    the channel count via stdlib wave. A real, wave-readable file at
    args.file is what makes that observable: a fallback would open it and
    return a channel count instead of the real cause.
    """
    source = tmp_path / "mono.wav"
    _write_wav(source, channels=1)
    monkeypatch.setattr(_cli_analysis, "_load_audio", lambda path: (np.zeros(2), 10))

    def failing_probe(path):
        raise SonareError(int(ErrorCode.DECODE_FAILED), "the channel probe could not decode it")

    monkeypatch.setattr(Audio, "file_num_channels", failing_probe)

    with raises_coded(ErrorCode.DECODE_FAILED, match="the channel probe could not decode it"):
        _cli_analysis.cmd_info(SimpleNamespace(file=str(source), json=True))


def test_info_reports_silence_as_a_floor_of_minus_200_db(monkeypatch, capsys):
    monkeypatch.setattr(_cli_analysis, "_load_audio", lambda path: (np.zeros(4), 10))
    monkeypatch.setattr(Audio, "file_num_channels", lambda path: 1)
    _patch_info_tags(monkeypatch, {})

    assert _cli_analysis.cmd_info(SimpleNamespace(file="silence.wav", json=True)) == 0
    payload = json.loads(capsys.readouterr().out)
    assert payload["peak_db"] == -200.0
    assert payload["rms_db"] == -200.0
    assert payload["tags"] == {}


def test_meter_reports_silence_as_null_levels_and_a_null_crest(monkeypatch, capsys):
    """Silence is the -inf end of each level (null); the 0/0 crest is not measured (null)."""
    import libsonare
    from libsonare import _cli_features

    monkeypatch.setattr(_cli_features, "_load_audio", lambda path: (np.zeros(4), 10))
    for name in ("metering_peak_db", "metering_rms_db"):
        monkeypatch.setattr(libsonare, name, lambda samples, sr: -math.inf)
    monkeypatch.setattr(libsonare, "metering_true_peak_dbtp", lambda samples, sr, **kw: -math.inf)
    monkeypatch.setattr(libsonare, "metering_crest_factor_db", lambda samples, sr: None)
    monkeypatch.setattr(
        libsonare,
        "metering_detect_clipping",
        lambda samples, sr, **kw: SimpleNamespace(clipping_ratio=0.0),
    )
    monkeypatch.setattr(libsonare, "metering_silence_ratio", lambda samples, sr: 1.0)
    monkeypatch.setattr(libsonare, "metering_dc_offset", lambda samples, sr: 0.0)

    args = SimpleNamespace(file="silence.wav", json=True, clip_threshold_db=None, oversample=None)
    assert _cli_features.cmd_meter(args) == 0
    payload = json.loads(capsys.readouterr().out)
    assert payload["peak_db"] is None
    assert payload["rms_db"] is None
    assert payload["true_peak_db"] is None
    assert "crest_factor_db" in payload
    assert payload["crest_factor_db"] is None
    assert payload["silence_ratio"] == 1.0
