"""Regression checks for the boundary between dry measurements and listening copies."""

import numpy as np
import pytest
from phrases import Take
from piano_study import dry_request, paired_summary, previews, write_tracks
from smf import Note, write_smf
from wavio import read_wav


def test_dry_request_preserves_the_performance_and_disables_all_sends():
    take = Take(
        "test", "", "", "", [Note(61, 82, 0.3, 1.1)], cc_events=((0.4, 64, 127), (2, 64, 0))
    )
    req = dry_request({"program": 1, "sample_rate": 44100, "bank": 8, "id": "test"}, take)
    assert req.rig is False
    assert req.sends == (0, 0, 0)
    assert req.sample_rate == 44100
    assert req.seconds == pytest.approx(5.4)
    assert req.smf == write_smf(
        take.notes, program=1, bank=8, end_pad=4, cc_events=take.cc_events, sends=(0, 0, 0)
    )


def test_paired_summary_compares_each_strike_before_aggregation():
    rows = [
        {k: {"drop_db": d} for k, d in zip("mab", values)}
        for values in [(1, 3, 5), (10, 7, 9), (50, 49, 49), (90, 1, None)]
    ]
    summary = paired_summary(rows, list("mab"))
    assert summary["paired"] == 3
    assert summary["total"] == 4
    assert summary["median_delta_db"] == pytest.approx(1)
    assert summary["median_abs_delta_db"] == pytest.approx(2)
    assert paired_summary(rows[-1:], list("mab")) == {"paired": 0, "total": 1}


def test_listening_copies_align_and_match_without_altering_inputs(tmp_path):
    sr = 24000
    tone = np.tile([0.2, -0.2], (sr * 2, 1))
    signals = {"a": tone, "b": np.pad(tone * 2, ((2400, 0), (0, 0)))}
    row = {"a": {"onset_ms": 0, "early_rms": 0.2}, "b": {"onset_ms": 100, "early_rms": 0.4}}
    tracks = previews(signals, row, sr)
    files = write_tracks(tmp_path, "strike", tracks, sr)
    for path in files.values():
        x, rate = read_wav(tmp_path / path)
        assert rate == sr
        assert x.shape == (2 * sr, 2)
        assert np.argmax(x[:, 0] > 0.1) == 1200
        np.testing.assert_allclose(x[2000], [0.7, -0.7], atol=2e-7)
        np.testing.assert_allclose(x[-1], 0, atol=2e-7)
    np.testing.assert_allclose(tone[-1], [0.2, -0.2], atol=1e-8)
