"""Python CLI behaviours that match the v2.0.0 command line."""

from __future__ import annotations

import json
import math
import wave
from pathlib import Path
from types import SimpleNamespace

import numpy as np

from libsonare import Audio, _cli_analysis

from ._analyzer_helpers import _run_cli


def _write_silent_wav(path: Path) -> None:
    with wave.open(str(path), "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(22050)
        wav.writeframes(b"\x00\x00" * 64)


def _info_payload(monkeypatch, capsys, samples) -> dict:
    from libsonare import audio

    monkeypatch.setattr(_cli_analysis, "_load_audio", lambda path: (samples, 10))
    monkeypatch.setattr(Audio, "file_num_channels", lambda path: 1)
    monkeypatch.setattr(_cli_analysis, "_read_audio_bounded", lambda path: b"")
    monkeypatch.setattr(audio, "read_audio_tags", lambda data: {})
    assert _cli_analysis.cmd_info(SimpleNamespace(file="in.wav", json=True)) == 0
    return json.loads(capsys.readouterr().out)


def test_info_reports_silent_levels_as_minus_200_db(monkeypatch, capsys) -> None:
    payload = _info_payload(monkeypatch, capsys, np.zeros(4))
    assert payload["peak_db"] == -200.0
    assert payload["rms_db"] == -200.0


def test_info_reports_empty_input_levels_as_minus_200_db(monkeypatch, capsys) -> None:
    payload = _info_payload(monkeypatch, capsys, np.zeros(0))
    assert payload["peak_db"] == -200.0
    assert payload["rms_db"] == -200.0


def test_meter_emits_crest_factor_db_as_null_when_not_measured(monkeypatch, capsys) -> None:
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

    args = SimpleNamespace(file="in.wav", json=True, clip_threshold_db=None, oversample=None)
    assert _cli_features.cmd_meter(args) == 0
    payload = json.loads(capsys.readouterr().out)
    assert "crest_factor_db" in payload
    assert payload["crest_factor_db"] is None


def test_mastering_chain_config_accepts_inline_json(tmp_path) -> None:
    source = tmp_path / "in.wav"
    with wave.open(str(source), "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(22050)
        tone = (np.sin(np.arange(11025) * 0.05) * 8000).astype("<i2")
        wav.writeframes(tone.tobytes())
    inline = json.dumps({"version": 2, "params": {"loudness.targetLufs": -14.0}})
    result = _run_cli(
        ["mastering", str(source), "--chain-config", inline, "-o", str(tmp_path / "out.wav")]
    )
    assert result.returncode == 0, result.stderr
    assert (tmp_path / "out.wav").exists()


def test_mastering_chain_config_missing_file_is_refused_as_a_path(tmp_path) -> None:
    source = tmp_path / "in.wav"
    _write_silent_wav(source)
    missing = tmp_path / "absent.json"
    result = _run_cli(["mastering", str(source), "--chain-config", str(missing), "--json"])
    assert result.returncode == 4, result.stderr
    assert f"Cannot open file: {missing}" in result.stderr


def test_input_path_dash_is_opened_as_a_file_named_dash(tmp_path, monkeypatch) -> None:
    monkeypatch.chdir(tmp_path)
    result = _run_cli(["info", "-", "--json"])
    assert result.returncode == 4, result.stderr
    assert "Cannot open file: -" in result.stderr
    assert "standard input" not in result.stderr


def test_input_path_dash_reads_the_file_named_dash(tmp_path, monkeypatch) -> None:
    monkeypatch.chdir(tmp_path)
    _write_silent_wav(tmp_path / "-")
    result = _run_cli(["info", "-", "--json"])
    assert result.returncode == 0, result.stderr
    assert json.loads(result.stdout)["path"] == "-"
