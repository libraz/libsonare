"""Tests for the isolated piano-note decay reading."""

from __future__ import annotations

import numpy as np
import pytest
from piano_decay import early_drop

SR = 48_000


def struck_note(*, lead_s: float = 0.12, seconds: float = 0.7, decay_db_s: float = 20.0):
    count = int(seconds * SR)
    time = np.arange(count) / SR
    envelope = 10.0 ** (-decay_db_s * time / 20.0)
    note = 0.5 * envelope * np.sin(2.0 * np.pi * 100.0 * time)
    lead = np.zeros(int(lead_s * SR))
    return np.concatenate((lead, note))


def test_decay_is_onset_anchored_and_has_positive_sign_for_a_falling_note():
    result = early_drop(struck_note(), SR)

    assert result["reason"] is None
    assert result["onset_ms"] == pytest.approx(120.0, abs=2.0)
    assert result["drop_db"] == pytest.approx(6.6, abs=0.25)
    assert result["early_dbfs"] > result["late_dbfs"]
    assert result["early_rms"] > result["late_rms"]


def test_gain_does_not_change_the_early_to_late_difference():
    signal = struck_note()
    quiet = early_drop(signal * 0.01, SR)
    loud = early_drop(signal * 0.8, SR)

    assert quiet["drop_db"] == pytest.approx(loud["drop_db"], abs=1e-9)
    assert loud["early_dbfs"] - quiet["early_dbfs"] == pytest.approx(20 * np.log10(80))


def test_antiphase_stereo_keeps_its_energy_and_matches_mono():
    mono = struck_note()
    stereo = np.column_stack((mono, -mono))

    mono_result = early_drop(mono, SR)
    stereo_result = early_drop(stereo, SR)

    assert stereo_result["drop_db"] == pytest.approx(mono_result["drop_db"], abs=1e-12)
    assert stereo_result["early_rms"] == pytest.approx(mono_result["early_rms"], abs=1e-12)


def test_early_hf_share_uses_the_stereo_sum_of_windowed_power():
    time = np.arange(int(0.7 * SR)) / SR
    note = np.sin(2 * np.pi * 1_000 * time) + np.sin(2 * np.pi * 4_000 * time)
    stereo = np.column_stack((note, -note))

    result = early_drop(stereo, SR)

    assert result["early_hf_db"] == pytest.approx(-3.0103, abs=0.08)


def test_early_hf_share_is_omitted_below_16_khz_sample_rate():
    sample_rate = 12_000
    time = np.arange(int(0.7 * sample_rate)) / sample_rate
    note = np.sin(2 * np.pi * 500 * time)

    result = early_drop(note, sample_rate)

    assert result["reason"] is None
    assert result["early_hf_db"] is None


def test_early_hf_share_is_omitted_when_the_band_has_no_energy():
    time = np.arange(int(0.7 * SR)) / SR
    note = np.sin(2 * np.pi * 500 * time)

    result = early_drop(note, SR)

    assert result["reason"] is None
    assert result["early_hf_db"] is None


@pytest.mark.parametrize(
    ("audio", "sr", "reason"),
    [
        (np.zeros(SR), SR, "silent"),
        (np.ones(SR), 0, "sample rate"),
        (np.ones(SR), np.nan, "sample rate"),
        (np.array([]), SR, "empty"),
        (np.array([0.0, np.nan, 0.0]), SR, "non-finite"),
        (np.ones(SR, dtype=np.complex128), SR, "real-valued"),
        (np.ones((SR, 3)), SR, "one or two channels"),
        (np.ones((SR, 1, 1)), SR, "mono or stereo"),
    ],
)
def test_invalid_and_silent_audio_has_no_decay_result(audio, sr, reason):
    result = early_drop(audio, sr)

    assert result["drop_db"] is None
    assert result["reason"] is not None
    assert reason in result["reason"]
    assert result["onset_ms"] is None


def test_short_audio_reports_why_the_late_window_is_unavailable():
    result = early_drop(struck_note(seconds=0.4), SR)

    assert result["drop_db"] is None
    assert result["reason"] == "audio ends before the late measurement window"


def test_a_silent_late_window_is_unscorable():
    signal = struck_note(seconds=0.48)
    signal[int(0.30 * SR) :] = 0.0

    result = early_drop(signal, SR)

    assert result["drop_db"] is None
    assert result["reason"] == "late measurement window is silent"


def test_a_silent_early_window_is_unscorable():
    signal = np.zeros(int(0.8 * SR))
    signal[20] = 1.0
    late_time = np.arange(signal.size - int(0.35 * SR)) / SR
    signal[int(0.35 * SR) :] = 0.1 * np.sin(2 * np.pi * 100.0 * late_time)

    result = early_drop(signal, SR)

    assert result["drop_db"] is None
    assert result["reason"] == "early measurement window is silent"
