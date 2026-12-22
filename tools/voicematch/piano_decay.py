"""A whole-note early-to-late level reading for isolated piano strikes.

The two equal-duration windows are anchored on the note's detected onset. A
positive ``drop_db`` means that the first window is louder than the later one.
Stereo energy is averaged by channel, so opposite-phase channels cannot cancel
each other before the measurement.
"""

from __future__ import annotations

import math
from numbers import Real

import numpy as np
from shape.attack import onset_index

EARLY_WINDOW_S = (0.020, 0.140)
LATE_WINDOW_S = (0.350, 0.470)
EARLY_HF_BAND_HZ = (2_000.0, 8_000.0)
_HF_POWER_FLOOR = 1e-15


def _empty(reason: str) -> dict[str, float | str | None]:
    return {
        "drop_db": None,
        "reason": reason,
        "onset_ms": None,
        "early_dbfs": None,
        "late_dbfs": None,
        "early_rms": None,
        "late_rms": None,
        "early_hf_db": None,
    }


def _rms(samples: np.ndarray) -> float:
    """Return RMS without squaring the caller's original scale directly."""
    scale = float(np.max(np.abs(samples)))
    if scale == 0.0:
        return 0.0
    return scale * math.sqrt(float(np.mean(np.square(samples / scale))))


def _dbfs(rms: float) -> float:
    return 20.0 * math.log10(rms)


def _early_hf_db(samples: np.ndarray, sr: float) -> float | None:
    """Early-window energy share in the 2–8 kHz band, in dB."""
    low_hz, high_hz = EARLY_HF_BAND_HZ
    if sr / 2.0 < high_hz or samples.shape[0] == 0:
        return None
    window = np.hanning(samples.shape[0])[:, np.newaxis]
    scale = float(np.max(np.abs(samples)))
    if scale == 0.0:
        return None
    spectrum = np.fft.rfft((samples / scale) * window, axis=0)
    power = np.abs(spectrum) ** 2
    frequencies = np.fft.rfftfreq(samples.shape[0], 1.0 / sr)
    total = float(power.sum())
    if total <= 0.0:
        return None
    in_band = (frequencies >= low_hz) & (frequencies <= high_hz)
    band = float(power[in_band].sum())
    share = band / total
    return 10.0 * math.log10(share) if share > _HF_POWER_FLOOR else None


def early_drop(audio: np.ndarray, sr: float) -> dict[str, float | str | None]:
    """Measure early and late RMS for one isolated mono or stereo piano note.

    ``early_dbfs`` and ``late_dbfs`` are the RMS levels over 20–140 ms and
    350–470 ms after onset. ``drop_db`` is their difference, so positive values
    mean the early window is louder. ``onset_ms`` is the detected onset's
    position in the supplied audio. Invalid, silent, or too-short audio returns
    a ``None`` drop and a short explanation in ``reason``. ``early_hf_db`` is
    the Hann-windowed 2–8 kHz share of early-window spectral power, in dB. It is
    ``None`` when Nyquist is below 8 kHz or the window has no such energy.

    The onset detector receives the channel with the largest absolute peak.
    The window levels average power across all channels, preserving energy in
    anti-phase stereo material.
    """
    if isinstance(sr, (bool, np.bool_)) or not isinstance(sr, Real):
        return _empty("sample rate must be a positive finite number")
    sample_rate = float(sr)
    if not math.isfinite(sample_rate) or sample_rate <= 0.0:
        return _empty("sample rate must be a positive finite number")

    try:
        raw_samples = np.asarray(audio)
        if np.iscomplexobj(raw_samples):
            return _empty("audio must be a real-valued mono or stereo array")
        samples = np.asarray(raw_samples, dtype=np.float64)
    except (TypeError, ValueError, OverflowError):
        return _empty("audio must be a numeric mono or stereo array")

    if samples.ndim == 1:
        if samples.size == 0:
            return _empty("audio is empty")
        channels = samples[:, np.newaxis]
    elif samples.ndim == 2:
        if samples.shape[0] == 0:
            return _empty("audio is empty")
        if samples.shape[1] not in (1, 2):
            return _empty("audio must have one or two channels")
        channels = samples
    else:
        return _empty("audio must be a mono or stereo array")

    if not np.all(np.isfinite(channels)):
        return _empty("audio contains non-finite samples")
    if round(LATE_WINDOW_S[1] * sample_rate) > len(channels):
        return _empty("audio ends before the late measurement window")
    if not np.any(channels):
        return _empty("audio is silent")

    strongest = int(np.argmax(np.max(np.abs(channels), axis=0)))
    onset = onset_index(channels[:, strongest], sample_rate)
    late_end = onset + round(LATE_WINDOW_S[1] * sample_rate)
    if late_end > channels.shape[0]:
        return _empty("audio ends before the late measurement window")

    def samples_in(window: tuple[float, float]) -> np.ndarray:
        start = onset + round(window[0] * sample_rate)
        end = onset + round(window[1] * sample_rate)
        return channels[start:end]

    early_samples = samples_in(EARLY_WINDOW_S)
    late_samples = samples_in(LATE_WINDOW_S)
    if not len(early_samples) or not len(late_samples):
        return _empty("sample rate too low to measure both windows")
    early_rms = _rms(early_samples)
    late_rms = _rms(late_samples)
    onset_ms = 1000.0 * onset / sample_rate
    if early_rms == 0.0:
        return {**_empty("early measurement window is silent"), "onset_ms": onset_ms}
    if late_rms == 0.0:
        return {**_empty("late measurement window is silent"), "onset_ms": onset_ms}

    early_dbfs = _dbfs(early_rms)
    late_dbfs = _dbfs(late_rms)
    return {
        "drop_db": early_dbfs - late_dbfs,
        "reason": None,
        "onset_ms": onset_ms,
        "early_dbfs": early_dbfs,
        "late_dbfs": late_dbfs,
        "early_rms": early_rms,
        "late_rms": late_rms,
        "early_hf_db": _early_hf_db(early_samples, sample_rate),
    }
