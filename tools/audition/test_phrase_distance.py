from __future__ import annotations

import json
import struct
from pathlib import Path

import numpy as np
import phrase_distance
import pytest
from wavio import read_wav, write_wav

SR = 24000
N = SR


def _tone(*frequencies: float, scale: float = 0.5) -> np.ndarray:
    t = np.arange(N, dtype=np.float64) / SR
    fade = np.minimum(1.0, np.minimum(t / 0.04, (1.0 - t) / 0.04)).clip(0.0, 1.0)
    return scale * fade * sum(np.sin(2.0 * np.pi * hz * t) / len(frequencies) for hz in frequencies)


def _set(tmp_path: Path, *, references: bool = True, comparisons: bool = True) -> Path:
    root = tmp_path / "audition"
    take = root / "generations" / "generation-a" / "single"
    take.mkdir(parents=True)
    reference = _tone(440.0, 880.0)
    before = reference * 0.3
    after = _tone(440.0, 1760.0, scale=0.1)
    write_wav(take / "reference.wav", reference, SR)
    write_wav(take / "before.wav", before, SR)
    write_wav(take / "after.wav", after, SR)
    (root / "manifest.json").write_text(
        json.dumps(
            {
                "schema_version": 2,
                "set_generation": "generation-a",
                "sources": {
                    "before": {"role": "model", "scope": "product"},
                    "after": {"role": "model", "scope": "product"},
                    "reference": {"role": "reference"},
                },
                "comparisons": (
                    [
                        {
                            "id": "product-check",
                            "scope": "product",
                            "model_sources": ["before", "after"],
                            "oracle_sources": ["reference"],
                            "status": "matched",
                        }
                    ]
                    if comparisons
                    else []
                ),
                "items": [
                    {
                        "id": "phrase",
                        "tracks": {
                            **(
                                {"reference": "generations/generation-a/single/reference.wav"}
                                if references
                                else {}
                            ),
                            "before": "generations/generation-a/single/before.wav",
                            "after": "generations/generation-a/single/after.wav",
                        },
                    }
                ],
            }
        )
    )
    return root


def _add_candidate(root: Path, source: str, audio: np.ndarray) -> None:
    manifest_path = root / "manifest.json"
    manifest = json.loads(manifest_path.read_text())
    track = f"generations/generation-a/single/{source}.wav"
    write_wav(root / track, audio, SR)
    manifest["sources"][source] = {"role": "model", "scope": "product"}
    manifest["items"][0]["tracks"][source] = track
    manifest["comparisons"][0]["model_sources"].append(source)
    manifest_path.write_text(json.dumps(manifest))


def _all_variant_set(
    tmp_path: Path,
    name: str,
    comparisons: list[dict],
    *,
    source_scopes: dict[str, str] | None = None,
    oracle_roles: dict[str, str] | None = None,
    schema_version: int = 2,
) -> Path:
    root = tmp_path / name
    take = root / "generations" / "generation-a" / "single"
    take.mkdir(parents=True)
    reference = _tone(440.0, 880.0)
    source_scopes = source_scopes or {}
    oracle_roles = oracle_roles or {}
    model_keys = list(
        dict.fromkeys(key for row in comparisons for key in row.get("model_sources", []))
    )
    oracle_keys = list(
        dict.fromkeys(key for row in comparisons for key in row.get("oracle_sources", []))
    )
    sources = {
        key: {"role": "model", "scope": source_scopes.get(key, "product")} for key in model_keys
    }
    sources.update({key: {"role": oracle_roles.get(key, "reference")} for key in oracle_keys})
    tracks = {}
    for key, metadata in sources.items():
        signal = reference * 0.3 if metadata["role"] == "model" else reference
        filename = f"{key}.wav"
        write_wav(take / filename, signal, SR)
        tracks[key] = f"generations/generation-a/single/{filename}"
    (root / "manifest.json").write_text(
        json.dumps(
            {
                "schema_version": schema_version,
                "set_generation": "generation-a",
                "sources": sources,
                "comparisons": comparisons,
                "items": [{"id": "phrase", "tracks": tracks}],
            }
        )
    )
    return root


def _rewrite_track(root: Path, source: str, audio: np.ndarray, item: int = 0) -> None:
    manifest_path = root / "manifest.json"
    manifest = json.loads(manifest_path.read_text())
    write_wav(root / manifest["items"][item]["tracks"][source], audio, SR)


def test_paired_score_is_gain_independent_and_uses_manifest_sources(tmp_path: Path) -> None:
    result = phrase_distance.compare_set(_set(tmp_path), "before", "after")
    assert result["set_generation"] == "generation-a"
    assert result["comparison_id"] == "product-check"
    assert result["reference"] == "reference"
    assert result["active_frames"] > 0
    assert len(result["scored_takes"]) == 1
    assert result["summary"]["before"] < 0.03
    assert result["summary"]["after"] > 0.1
    assert result["summary"]["delta"] == pytest.approx(
        result["summary"]["after"] - result["summary"]["before"]
    )
    envelope = result["scored_takes"][0]["envelope_mae_db"]
    assert envelope["before"] == pytest.approx(0.0, abs=0.02)
    assert envelope["before_floored_frames"] == 0
    assert result["common_spectrum"] == result["scored_takes"][0]["common_spectrum"]
    assert result["common_spectrum"]["frames"] == result["active_frames"]


def test_compare_variants_matches_single_candidate_report(tmp_path: Path) -> None:
    root = _set(tmp_path)
    single = phrase_distance.compare_set(root, "before", "after")
    multi = phrase_distance.compare_variants(root, "before", ["after"])
    variant = multi["variants"][0]
    assert variant["after_source"] == single["after_source"]
    assert variant["summary"] == single["summary"]
    assert variant["envelope_mae_db"] == single["envelope_mae_db"]
    assert variant["common_spectrum"] == single["common_spectrum"]
    assert variant["scored_takes"] == single["scored_takes"]
    assert multi["active_frames"] == single["active_frames"]
    assert multi["skipped_takes"] == single["skipped_takes"]


def test_compare_variants_computes_one_spectrum_per_source(tmp_path: Path, monkeypatch) -> None:
    root = _set(tmp_path)
    _add_candidate(root, "third", _tone(440.0, 1760.0, scale=0.2))
    original = phrase_distance._spectra
    calls = 0

    def counted(audio: np.ndarray, sample_rate: int) -> tuple[np.ndarray, np.ndarray]:
        nonlocal calls
        calls += 1
        return original(audio, sample_rate)

    monkeypatch.setattr(phrase_distance, "_spectra", counted)
    result = phrase_distance.compare_variants(root, "before", ["after", "third"])
    assert calls == 4  # reference, baseline, and both candidates
    assert len(result["variants"]) == 2
    assert all(variant["scored_takes"] for variant in result["variants"])
    assert all(
        variant["common_spectrum"]["frames"] == result["active_frames"]
        for variant in result["variants"]
    )


def test_common_spectrum_uses_a_shared_mask_including_the_last_candidate(tmp_path: Path) -> None:
    root = _set(tmp_path)
    manifest = json.loads((root / "manifest.json").read_text())
    item = manifest["items"][0]
    reference = _tone(440.0, 880.0)

    def with_tail(seconds: float, *frequencies: float) -> np.ndarray:
        result = _tone(*frequencies)
        result[int(seconds * SR) :] = 0.0
        return result

    before = with_tail(0.82, 440.0, 880.0)
    after = with_tail(0.60, 440.0, 1760.0)
    shortest = with_tail(0.38, 440.0, 3520.0)
    write_wav(root / item["tracks"]["reference"], reference, SR)
    write_wav(root / item["tracks"]["before"], before, SR)
    write_wav(root / item["tracks"]["after"], after, SR)
    _add_candidate(root, "shortest", shortest)
    reference, _ = read_wav(root / item["tracks"]["reference"])
    before, _ = read_wav(root / item["tracks"]["before"])
    after, _ = read_wav(root / item["tracks"]["after"])
    shortest, _ = read_wav(
        root / json.loads((root / "manifest.json").read_text())["items"][0]["tracks"]["shortest"]
    )

    result = phrase_distance.compare_variants(root, "before", ["after", "shortest"])

    ref_energy, ref_dist = phrase_distance._spectra(reference, SR)
    old_energy, old_dist = phrase_distance._spectra(before, SR)
    new_energy, new_dist = phrase_distance._spectra(after, SR)
    shortest_energy, shortest_dist = phrase_distance._spectra(shortest, SR)
    active = ref_energy >= ref_energy.max() * phrase_distance.ACTIVE_FLOOR_POWER
    common = np.ones(int(active.sum()), dtype=bool)
    for energy in (old_energy, new_energy, shortest_energy):
        common &= energy[active] > energy.max() * phrase_distance.ACTIVE_FLOOR_POWER

    def distances(model_dist: np.ndarray) -> np.ndarray:
        reference_dist = ref_dist[active][common]
        candidate_dist = model_dist[active][common]
        return np.sqrt(
            np.maximum(
                0.0, 0.5 * np.square(np.sqrt(reference_dist) - np.sqrt(candidate_dist)).sum(axis=1)
            )
        )

    expected_before = distances(old_dist)
    expected_after = distances(new_dist)
    expected_shortest = distances(shortest_dist)
    assert len(expected_before) > 0
    assert result["active_frames"] > len(expected_before)
    assert [variant["after_source"] for variant in result["variants"]] == ["after", "shortest"]
    for variant, expected in zip(
        result["variants"], (expected_after, expected_shortest), strict=True
    ):
        common_report = variant["common_spectrum"]
        assert common_report["frames"] == len(expected_before)
        assert common_report["before"] == pytest.approx(float(np.median(expected_before)))
        assert common_report["after"] == pytest.approx(float(np.median(expected)))
        assert common_report["delta"] == pytest.approx(
            float(np.median(expected)) - float(np.median(expected_before))
        )
    assert (
        result["variants"][0]["scored_takes"][0]["common_spectrum"]["before"]
        == (result["variants"][1]["scored_takes"][0]["common_spectrum"]["before"])
    )


def test_common_spectrum_pools_frames_across_unequal_takes(tmp_path: Path) -> None:
    root = _set(tmp_path)
    manifest_path = root / "manifest.json"
    manifest = json.loads(manifest_path.read_text())
    short_item = manifest["items"][0]
    short_reference = _tone(440.0, 880.0)
    short_before = short_reference.copy()
    short_after = _tone(440.0, 1760.0, scale=0.1)
    write_wav(root / short_item["tracks"]["reference"], short_reference, SR)
    write_wav(root / short_item["tracks"]["before"], short_before, SR)
    write_wav(root / short_item["tracks"]["after"], short_after, SR)

    long_dir = root / "generations" / "generation-a" / "long"
    long_dir.mkdir()
    long_reference = np.tile(short_reference, 3)
    long_tracks = {
        "reference": "generations/generation-a/long/reference.wav",
        "before": "generations/generation-a/long/before.wav",
        "after": "generations/generation-a/long/after.wav",
    }
    write_wav(root / long_tracks["reference"], long_reference, SR)
    write_wav(root / long_tracks["before"], long_reference * 0.2, SR)
    write_wav(root / long_tracks["after"], long_reference * 0.1, SR)
    manifest["items"].append({"id": "long", "tracks": long_tracks})
    manifest_path.write_text(json.dumps(manifest))

    short_reference, _ = read_wav(root / short_item["tracks"]["reference"])
    short_before, _ = read_wav(root / short_item["tracks"]["before"])
    short_after, _ = read_wav(root / short_item["tracks"]["after"])
    long_reference, _ = read_wav(root / long_tracks["reference"])
    long_before, _ = read_wav(root / long_tracks["before"])
    long_after, _ = read_wav(root / long_tracks["after"])

    result = phrase_distance.compare_set(root, "before", "after")
    expected_before: list[np.ndarray] = []
    expected_after: list[np.ndarray] = []
    common_counts = []
    for reference_audio, before_audio, after_audio in (
        (short_reference, short_before, short_after),
        (long_reference, long_before, long_after),
    ):
        reference_energy, reference_dist = phrase_distance._spectra(reference_audio, SR)
        before_energy, before_dist = phrase_distance._spectra(before_audio, SR)
        after_energy, after_dist = phrase_distance._spectra(after_audio, SR)
        reference_peak = float(reference_energy.max())
        before_values, _, before_live = phrase_distance._distance_spectra(
            reference_energy, reference_dist, before_energy, before_dist, reference_peak
        )
        after_values, _, after_live = phrase_distance._distance_spectra(
            reference_energy, reference_dist, after_energy, after_dist, reference_peak
        )
        common = before_live & after_live
        expected_before.append(before_values[common])
        expected_after.append(after_values[common])
        common_counts.append(int(common.sum()))

    pooled_before = np.concatenate(expected_before)
    pooled_after = np.concatenate(expected_after)
    common_report = result["common_spectrum"]
    assert common_counts[1] > common_counts[0] * 2
    assert common_report["frames"] == sum(common_counts)
    assert common_report["before"] == pytest.approx(float(np.median(pooled_before)))
    assert common_report["after"] == pytest.approx(float(np.median(pooled_after)))
    assert common_report["after"] != pytest.approx(
        float(np.median([np.median(values) for values in expected_after]))
    )


def test_compare_variants_skips_take_for_every_candidate_on_one_mismatch(tmp_path: Path) -> None:
    root = _set(tmp_path)
    _add_candidate(root, "misaligned", np.zeros(N - 1))
    result = phrase_distance.compare_variants(root, "before", ["after", "misaligned"])
    assert result["active_frames"] == 0
    assert result["skipped_takes"] == [
        {"take": "phrase", "reason": "source 'misaligned': sample counts do not match"}
    ]
    assert all(not variant["scored_takes"] for variant in result["variants"])
    assert all(
        variant["summary"] == {"before": None, "after": None, "delta": None}
        for variant in result["variants"]
    )


def test_compare_variants_rejects_candidates_split_across_comparisons(tmp_path: Path) -> None:
    root = _set(tmp_path)
    _add_candidate(root, "second", _tone(440.0, 1320.0))
    manifest_path = root / "manifest.json"
    manifest = json.loads(manifest_path.read_text())
    row = manifest["comparisons"][0]
    row["model_sources"] = ["before", "after"]
    manifest["comparisons"].append({**row, "id": "separate", "model_sources": ["before", "second"]})
    manifest_path.write_text(json.dumps(manifest))
    with pytest.raises(ValueError, match="no manifest comparison contains both models"):
        phrase_distance.compare_variants(root, "before", ["after", "second"])


def test_variant_ranking_has_deterministic_ties_and_envelope_priority(tmp_path: Path) -> None:
    root = _set(tmp_path)
    identical = _tone(440.0, 880.0, scale=0.25)
    _add_candidate(root, "zeta", identical)
    _add_candidate(root, "alpha", identical)
    tied = phrase_distance.compare_variants(root, "before", ["zeta", "alpha"])
    assert [variant["after_source"] for variant in tied["variants"]] == ["alpha", "zeta"]

    duration = 4 * N
    t = np.arange(duration, dtype=np.float64) / SR
    fade = np.minimum(1.0, np.minimum(t / 0.04, (4.0 - t) / 0.04)).clip(0.0, 1.0)
    reference = (
        0.5 * fade * (np.sin(2.0 * np.pi * 440.0 * t) + np.sin(2.0 * np.pi * 880.0 * t)) / 2.0
    )
    tail_drop = reference.copy()
    tail_drop[3 * duration // 4 :] *= 0.1
    wrong_tone = 0.5 * fade * np.sin(2.0 * np.pi * 440.0 * t)
    manifest = json.loads((root / "manifest.json").read_text())
    item = manifest["items"][0]
    for source, signal in (("reference", reference), ("before", reference), ("after", tail_drop)):
        write_wav(root / item["tracks"][source], signal, SR)
    _add_candidate(root, "wrong_tone", wrong_tone)
    by_spectrum = phrase_distance.compare_variants(root, "before", ["after", "wrong_tone"])
    by_envelope = phrase_distance.compare_variants(
        root, "before", ["after", "wrong_tone"], rank_by="envelope"
    )
    assert by_spectrum["variants"][0]["after_source"] == "after"
    assert by_envelope["variants"][0]["after_source"] == "wrong_tone"


def test_envelope_metric_is_gain_invariant(tmp_path: Path) -> None:
    root = _set(tmp_path)
    manifest = json.loads((root / "manifest.json").read_text())
    ref = _tone(440.0, 880.0)
    write_wav(root / manifest["items"][0]["tracks"]["after"], ref * 0.03, SR)
    result = phrase_distance.compare_set(root, "before", "after")
    envelope = result["envelope_mae_db"]
    assert envelope["before"] == pytest.approx(0.0, abs=0.02)
    assert envelope["after"] == pytest.approx(0.0, abs=0.02)
    assert envelope["delta"] == pytest.approx(0.0, abs=0.02)


def test_envelope_metric_measures_a_twenty_db_tail_drop(tmp_path: Path) -> None:
    root = _set(tmp_path)
    manifest = json.loads((root / "manifest.json").read_text())
    item = manifest["items"][0]
    duration = 4 * N
    t = np.arange(duration, dtype=np.float64) / SR
    fade = np.minimum(1.0, np.minimum(t / 0.04, (4.0 - t) / 0.04)).clip(0.0, 1.0)
    reference = 0.5 * fade * (np.sin(2.0 * np.pi * 440.0 * t) + np.sin(2.0 * np.pi * 880.0 * t)) / 2
    dropped = reference.copy()
    dropped[3 * duration // 4 :] *= 0.1
    write_wav(root / item["tracks"]["reference"], reference, SR)
    write_wav(root / item["tracks"]["before"], reference, SR)
    write_wav(root / item["tracks"]["after"], dropped, SR)
    result = phrase_distance.compare_set(root, "before", "after")
    envelope = result["envelope_mae_db"]
    assert envelope["before"] == pytest.approx(0.0, abs=0.02)
    assert envelope["after"] == pytest.approx(5.0, abs=1.0)
    assert envelope["after_floored_frames"] == 0


def test_silent_candidate_is_maximally_different_on_active_reference_frames(tmp_path: Path) -> None:
    root = _set(tmp_path)
    manifest = json.loads((root / "manifest.json").read_text())
    item = manifest["items"][0]
    write_wav(root / item["tracks"]["after"], np.zeros(N), SR)
    result = phrase_distance.compare_set(root, "before", "after")
    assert result["summary"]["after"] == pytest.approx(1.0)
    envelope = result["envelope_mae_db"]
    assert envelope["after"] > 50.0
    assert envelope["after_floored_frames"] == result["active_frames"]
    assert result["common_spectrum"] == {
        "frames": 0,
        "before": None,
        "after": None,
        "delta": None,
    }


def test_missing_reference_take_is_reported_as_skipped(tmp_path: Path) -> None:
    result = phrase_distance.compare_set(_set(tmp_path, references=False), "before", "after")
    assert result["scored_takes"] == []
    assert result["skipped_takes"] == [
        {"take": "phrase", "reason": "take has no track for source 'reference'"}
    ]
    assert result["summary"] == {"before": None, "after": None, "delta": None}
    assert result["envelope_mae_db"] == {
        "before": None,
        "after": None,
        "delta": None,
        "before_floored_frames": 0,
        "after_floored_frames": 0,
    }
    assert result["common_spectrum"] == {
        "frames": 0,
        "before": None,
        "after": None,
        "delta": None,
    }


def test_envelope_set_summary_pools_frames_across_unequal_takes(tmp_path: Path) -> None:
    root = _set(tmp_path)
    manifest_path = root / "manifest.json"
    manifest = json.loads(manifest_path.read_text())
    short_item = manifest["items"][0]
    reference = _tone(440.0, 880.0)
    short_before = reference.copy()
    short_before[N // 2 :] *= 0.1
    write_wav(root / short_item["tracks"]["before"], short_before, SR)

    long_dir = root / "generations" / "generation-a" / "long"
    long_dir.mkdir()
    long_reference = np.tile(reference, 3)
    long_tracks = {
        "reference": "generations/generation-a/long/reference.wav",
        "before": "generations/generation-a/long/before.wav",
        "after": "generations/generation-a/long/after.wav",
    }
    write_wav(root / long_tracks["reference"], long_reference, SR)
    write_wav(root / long_tracks["before"], long_reference * 0.3, SR)
    write_wav(root / long_tracks["after"], long_reference * 0.2, SR)
    manifest["items"].append({"id": "long", "tracks": long_tracks})
    manifest_path.write_text(json.dumps(manifest))

    result = phrase_distance.compare_set(root, "before", "after")
    short, long = result["scored_takes"]
    envelope = result["envelope_mae_db"]
    expected = (
        short["envelope_mae_db"]["before"] * short["active_frames"]
        + long["envelope_mae_db"]["before"] * long["active_frames"]
    ) / result["active_frames"]
    assert long["active_frames"] > short["active_frames"] * 2
    assert short["envelope_mae_db"]["before"] > 8.0
    assert long["envelope_mae_db"]["before"] < 0.02
    assert envelope["before"] == pytest.approx(expected)
    assert envelope["before"] != pytest.approx(
        np.mean([short["envelope_mae_db"]["before"], long["envelope_mae_db"]["before"]])
    )


@pytest.mark.parametrize("mismatch", ["rate", "length"])
def test_incompatible_sample_grid_is_skipped(tmp_path: Path, mismatch: str) -> None:
    root = _set(tmp_path)
    manifest = json.loads((root / "manifest.json").read_text())
    item = manifest["items"][0]
    rate = SR + 100 if mismatch == "rate" else SR
    samples = N if mismatch == "rate" else N - 1
    write_wav(root / item["tracks"]["after"], np.zeros(samples), rate)
    result = phrase_distance.compare_set(root, "before", "after")
    assert not result["scored_takes"]
    marker = "sample rates" if mismatch == "rate" else "sample counts"
    assert marker in result["skipped_takes"][0]["reason"]


def test_track_path_cannot_escape_set(tmp_path: Path) -> None:
    root = _set(tmp_path)
    manifest_path = root / "manifest.json"
    manifest = json.loads(manifest_path.read_text())
    manifest["items"][0]["tracks"]["after"] = "../outside.wav"
    manifest_path.write_text(json.dumps(manifest))
    result = phrase_distance.compare_set(root, "before", "after")
    assert not result["scored_takes"]
    assert "track path escapes" in result["skipped_takes"][0]["reason"]


def test_legacy_manifest_uses_one_reference_and_refuses_ambiguity(tmp_path: Path) -> None:
    root = _set(tmp_path, comparisons=False)
    path = root / "manifest.json"
    manifest = json.loads(path.read_text())
    manifest["schema_version"] = 1
    manifest.pop("comparisons")
    path.write_text(json.dumps(manifest))
    result = phrase_distance.compare_set(root, "before", "after", reference="reference")
    assert result["comparison_id"] is None
    assert result["reference"] == "reference"
    manifest["sources"]["reference-2"] = {"role": "reference"}
    manifest["items"][0]["tracks"]["reference-2"] = manifest["items"][0]["tracks"]["reference"]
    path.write_text(json.dumps(manifest))
    with pytest.raises(ValueError, match="unambiguous --reference"):
        phrase_distance.compare_set(root, "before", "after")
    assert phrase_distance.compare_set(root, "before", "after", reference="reference")[
        "scored_takes"
    ]


def test_silent_reference_is_skipped_by_compare_set(tmp_path: Path) -> None:
    root = _set(tmp_path)
    manifest = json.loads((root / "manifest.json").read_text())
    write_wav(root / manifest["items"][0]["tracks"]["reference"], np.zeros(N), SR)
    result = phrase_distance.compare_set(root, "before", "after")
    assert not result["scored_takes"]
    assert result["skipped_takes"] == [{"take": "phrase", "reason": "reference is silent"}]
    assert result["summary"] == {"before": None, "after": None, "delta": None}


@pytest.mark.parametrize("malformation", ["struct", "zero-division"])
def test_malformed_wav_exceptions_are_per_take_skips(tmp_path: Path, malformation: str) -> None:
    root = _set(tmp_path)
    manifest = json.loads((root / "manifest.json").read_text())
    path = root / manifest["items"][0]["tracks"]["after"]
    if malformation == "struct":
        body = b"RIFF" + struct.pack("<I", 22) + b"WAVEfmt " + struct.pack("<I", 2) + bytes(2)
    else:
        fmt = struct.pack("<HHIIHH", 1, 0, SR, 0, 0, 16)
        body = (
            b"RIFF"
            + struct.pack("<I", 4 + 8 + len(fmt) + 8 + 2)
            + b"WAVEfmt "
            + struct.pack("<I", len(fmt))
            + fmt
            + b"data"
            + struct.pack("<I", 2)
            + bytes(2)
        )
    path.write_bytes(body)
    result = phrase_distance.compare_set(root, "before", "after")
    assert not result["scored_takes"]
    assert len(result["skipped_takes"]) == 1
    assert result["skipped_takes"][0]["take"] == "phrase"
    reason = result["skipped_takes"][0]["reason"].lower()
    assert "buffer" in reason if malformation == "struct" else "zero" in reason


def test_v2_requires_nonempty_comparisons(tmp_path: Path) -> None:
    root = _set(tmp_path, comparisons=False)
    with pytest.raises(ValueError, match="v2 manifest has no comparisons"):
        phrase_distance.compare_set(root, "before", "after")


def test_honors_comparison_and_explicit_reference(tmp_path: Path) -> None:
    root = _set(tmp_path)
    manifest_path = root / "manifest.json"
    manifest = json.loads(manifest_path.read_text())
    manifest["sources"]["reference-2"] = {"role": "reference"}
    manifest["comparisons"][0]["oracle_sources"].append("reference-2")
    manifest["items"][0]["tracks"]["reference-2"] = manifest["items"][0]["tracks"]["reference"]
    manifest["comparisons"].append({**manifest["comparisons"][0], "id": "second"})
    manifest_path.write_text(json.dumps(manifest))
    with pytest.raises(ValueError, match="more than one comparison"):
        phrase_distance.compare_set(root, "before", "after")
    result = phrase_distance.compare_set(root, "before", "after", "reference-2", "second")
    assert result["comparison_id"] == "second"
    assert result["reference"] == "reference-2"
    with pytest.raises(ValueError, match="--reference source 'missing' is missing"):
        phrase_distance.compare_set(root, "before", "after", "missing")


def test_explicit_v2_comparison_uses_listed_secondary_oracle_and_row_metadata(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    root = _set(tmp_path)
    manifest_path = root / "manifest.json"
    manifest = json.loads(manifest_path.read_text())
    manifest["sources"]["secondary"] = {"role": "comparison", "scope": "instrument"}
    manifest["items"][0]["tracks"]["secondary"] = manifest["items"][0]["tracks"]["reference"]
    manifest["comparisons"].append(
        {
            "id": "instrument_di",
            "scope": "instrument",
            "model_sources": ["before", "after"],
            "oracle_sources": ["secondary"],
            "status": "review",
            "reasons": ["secondary oracle chosen"],
        }
    )
    manifest_path.write_text(json.dumps(manifest))

    default = phrase_distance.compare_set(root, "before", "after")
    assert default["comparison_id"] == "product-check"
    assert default["scope"] == "product"

    report = phrase_distance.compare_set(root, "before", "after", "secondary", "instrument_di")
    assert report["scope"] == "instrument"
    assert report["reference"] == "secondary"
    assert report["comparison_status"] == "review"
    assert report["comparison_reasons"] == ["secondary oracle chosen"]

    status = phrase_distance.main(
        [
            str(root),
            "--before",
            "before",
            "--after",
            "after",
            "--reference",
            "secondary",
            "--comparison",
            "instrument_di",
        ]
    )
    output = capsys.readouterr().out
    assert status == 0
    assert "(instrument_di, instrument, review," in output
    assert "comparison reason: secondary oracle chosen" in output

    manifest["comparisons"][1]["oracle_sources"] = []
    manifest_path.write_text(json.dumps(manifest))
    with pytest.raises(ValueError, match="does not contain both selected models"):
        phrase_distance.compare_set(root, "before", "after", "secondary", "instrument_di")


def test_cli_keeps_multiple_sets_independent_and_assigns_colliding_ids(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    first = _set(tmp_path / "first")
    second = _set(tmp_path / "second")
    first.rename(first.parent / "same")
    second.rename(second.parent / "same")
    second = second.parent / "same"
    manifest_path = second / "manifest.json"
    manifest = json.loads(manifest_path.read_text())
    item = manifest["items"][0]
    write_wav(second / item["tracks"]["after"], _tone(440.0, 880.0), SR)
    manifest_path.write_text(json.dumps(manifest))

    status = phrase_distance.main(
        [
            str(first.parent / "same"),
            str(second),
            "--before",
            "before",
            "--after",
            "after",
            "--json",
        ]
    )
    output = json.loads(capsys.readouterr().out)
    assert status == 0
    assert set(output) == {"sets", "skipped_sets"}
    assert output["skipped_sets"] == []
    by_id = {report["set_id"]: report for report in output["sets"]}
    assert set(by_id) == {"same", "same-2"}
    assert by_id["same"]["summary"]["after"] > 0.1
    assert by_id["same-2"]["summary"]["after"] < 0.03


def test_cli_reports_invalid_source_set_and_human_skips_without_json(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    good = _set(tmp_path / "good")
    bad = _set(tmp_path / "bad")
    manifest_path = bad / "manifest.json"
    manifest = json.loads(manifest_path.read_text())
    del manifest["sources"]["after"]
    manifest_path.write_text(json.dumps(manifest))

    status = phrase_distance.main([str(good), str(bad), "--before", "before", "--after", "after"])
    output = capsys.readouterr().out
    assert status == 0
    assert "good (product-check" in output
    assert "envelope MAE before" in output
    assert "common spectrum" in output
    assert "bad: skipped set: --after source 'after' is missing" in output


def test_cli_keeps_single_set_json_shape(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    root = _set(tmp_path)
    status = phrase_distance.main([str(root), "--before", "before", "--after", "after", "--json"])
    output = json.loads(capsys.readouterr().out)
    assert status == 0
    assert output["set_generation"] == "generation-a"
    assert output["after_source"] == "after"
    assert "sets" not in output and "skipped_sets" not in output


def test_cli_repeatable_after_emits_ranked_variant_json_and_rejects_bad_lists(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    root = _set(tmp_path)
    _add_candidate(root, "third", _tone(440.0, 1320.0, scale=0.2))
    status = phrase_distance.main(
        [
            str(root),
            "--before",
            "before",
            "--after",
            "after",
            "--after",
            "third",
            "--rank-by",
            "envelope",
            "--json",
        ]
    )
    output = json.loads(capsys.readouterr().out)
    assert status == 0
    assert output["rank_by"] == "envelope"
    assert output["active_frames"] > 0
    assert output["skipped_takes"] == []
    assert {variant["after_source"] for variant in output["variants"]} == {"after", "third"}
    assert all(
        "summary" in variant and "envelope_mae_db" in variant for variant in output["variants"]
    )
    assert all("common_spectrum" in variant for variant in output["variants"])

    with pytest.raises(SystemExit):
        phrase_distance.main(
            [str(root), "--before", "before", "--after", "after", "--after", "after"]
        )
    with pytest.raises(SystemExit):
        phrase_distance.main([str(root), "--before", "before", "--after", "before"])


def test_human_multi_variant_output_reports_the_two_worst_takes(
    tmp_path: Path, capsys: pytest.CaptureFixture[str], monkeypatch: pytest.MonkeyPatch
) -> None:
    root = _set(tmp_path)
    monkeypatch.setattr(
        phrase_distance,
        "compare_variants",
        lambda *args, **kwargs: {
            "set_id": "audition",
            "set_generation": "generation-a",
            "comparison_id": "product-check",
            "scope": "product",
            "comparison_status": "matched",
            "comparison_reasons": [],
            "reference": "reference",
            "skipped_takes": [],
            "active_frames": 100,
            "rank_by": "spectrum",
            "variants": [
                {
                    "after_source": "candidate-a",
                    "summary": {"before": 0.1, "after": 0.2, "delta": 0.1},
                    "envelope_mae_db": {
                        "before": 2.0,
                        "after": 2.3,
                        "delta": 0.3,
                        "before_floored_frames": 0,
                        "after_floored_frames": 0,
                    },
                    "common_spectrum": {
                        "frames": 100,
                        "before": 0.1,
                        "after": 0.2,
                        "delta": 0.1,
                    },
                    "scored_takes": [
                        {
                            "take": "first-envelope",
                            "delta": 0.12345,
                            "envelope_mae_db": {"delta": 0.405},
                        },
                        {
                            "take": "second-spectrum",
                            "delta": 0.20226,
                            "envelope_mae_db": {"delta": 0.305},
                        },
                    ],
                },
                {
                    "after_source": "candidate-b",
                    "summary": {"before": 0.1, "after": 0.05, "delta": -0.05},
                    "envelope_mae_db": {
                        "before": 2.0,
                        "after": 1.8,
                        "delta": -0.2,
                        "before_floored_frames": 0,
                        "after_floored_frames": 0,
                    },
                    "common_spectrum": {
                        "frames": 100,
                        "before": 0.1,
                        "after": 0.05,
                        "delta": -0.05,
                    },
                    "scored_takes": [
                        {
                            "take": "improved",
                            "delta": -0.02,
                            "envelope_mae_db": {"delta": -0.1},
                        }
                    ],
                },
            ],
        },
    )

    status = phrase_distance.main(
        [str(root), "--before", "before", "--after", "candidate-a", "--after", "candidate-b"]
    )

    output = capsys.readouterr().out
    assert status == 0
    assert "largest per-take spectral regression: second-spectrum +0.2023" in output
    assert "largest per-take envelope MAE regression: first-envelope +0.41 dB" in output
    assert output.count("largest per-take") == 2
    assert "improved" not in output


def test_per_take_regression_text_skips_tiny_or_missing_values_and_keeps_first_tie() -> None:
    assert phrase_distance._per_take_regression_text([]) == []
    assert (
        phrase_distance._per_take_regression_text(
            [
                {"take": "tiny", "delta": 0.00004, "envelope_mae_db": {"delta": 0.004}},
                {"take": "missing", "delta": None, "envelope_mae_db": {"delta": None}},
                {"take": "unscored"},
            ]
        )
        == []
    )
    assert phrase_distance._per_take_regression_text(
        [
            {"take": "first-tie", "delta": 0.2, "envelope_mae_db": {"delta": 0.1}},
            {"take": "second-tie", "delta": 0.2, "envelope_mae_db": {"delta": 0.1}},
        ]
    ) == [
        "largest per-take spectral regression: first-tie +0.2000",
        "largest per-take envelope MAE regression: first-tie +0.10 dB",
    ]


def test_all_variants_uses_each_row_oracle_and_scope_baseline_across_sets(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    split = _all_variant_set(
        tmp_path,
        "split",
        [
            {
                "id": "gm_gs_product",
                "scope": "product",
                "model_sources": ["model", "product-candidate"],
                "oracle_sources": ["gm-ref", "secondary-ref"],
                "status": "matched",
                "reasons": ["product row"],
            },
            {
                "id": "instrument_di",
                "scope": "instrument",
                "model_sources": ["model-di", "di-candidate"],
                "oracle_sources": ["di-ref"],
                "status": "matched",
                "reasons": ["DI row"],
            },
        ],
        source_scopes={
            "model": "product",
            "product-candidate": "product",
            "model-di": "instrument",
            "di-candidate": "instrument",
        },
        oracle_roles={"secondary-ref": "comparison"},
    )
    shared = _all_variant_set(
        tmp_path,
        "shared",
        [
            {
                "id": "shared-product",
                "scope": "product",
                "model_sources": ["model", "product-only"],
                "oracle_sources": ["product-ref"],
                "status": "matched",
            },
            {
                "id": "shared-instrument",
                "scope": "instrument",
                "model_sources": ["model", "instrument-only"],
                "oracle_sources": ["instrument-ref"],
                "status": "matched",
            },
        ],
        source_scopes={
            "model": "product",
            "product-only": "product",
            "instrument-only": "instrument",
        },
    )

    status = phrase_distance.main([str(split), str(shared), "--all-variants", "--json"])
    output = json.loads(capsys.readouterr().out)
    assert status == 0
    assert set(output) == {"sets", "skipped_sets"}
    assert output["skipped_sets"] == []
    indexed = {
        (row["set_id"], row["comparison_id"], row["reference"]): row for row in output["sets"]
    }
    product = indexed[("split", "gm_gs_product", "gm-ref")]
    secondary = indexed[("split", "gm_gs_product", "secondary-ref")]
    instrument = indexed[("split", "instrument_di", "di-ref")]
    shared_instrument = indexed[("shared", "shared-instrument", "instrument-ref")]
    assert len(output["sets"]) == 5
    assert product["before_source"] == "model"
    assert product["scope"] == "product" and product["comparison_status"] == "matched"
    assert [v["after_source"] for v in product["variants"]] == ["product-candidate"]
    assert secondary["before_source"] == "model"
    assert instrument["before_source"] == "model-di"
    assert instrument["scope"] == "instrument"
    assert shared_instrument["before_source"] == "model"
    assert shared_instrument["variants"][0]["after_source"] == "instrument-only"


def test_all_variants_filters_rows_and_oracles_and_always_keeps_wrapper(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    root = _all_variant_set(
        tmp_path,
        "filtered",
        [
            {
                "id": "product-row",
                "scope": "product",
                "model_sources": ["model", "candidate"],
                "oracle_sources": ["ref-one", "ref-two"],
                "status": "matched",
            },
            {
                "id": "instrument-row",
                "scope": "instrument",
                "model_sources": ["model-di", "candidate-di"],
                "oracle_sources": ["di-ref"],
                "status": "matched",
            },
        ],
        source_scopes={
            "model": "product",
            "candidate": "product",
            "model-di": "instrument",
            "candidate-di": "instrument",
        },
    )
    status = phrase_distance.main(
        [
            str(root),
            "--all-variants",
            "--comparison",
            "product-row",
            "--reference",
            "ref-two",
            "--json",
        ]
    )
    output = json.loads(capsys.readouterr().out)
    assert status == 0
    assert set(output) == {"sets", "skipped_sets"}
    assert len(output["sets"]) == 1
    assert output["sets"][0]["comparison_id"] == "product-row"
    assert output["sets"][0]["reference"] == "ref-two"
    assert output["sets"][0]["variants"]
    assert output["skipped_sets"] == []

    status = phrase_distance.main(
        [
            str(root),
            "--all-variants",
            "--comparison",
            "product-row",
            "--reference",
            "not-listed",
            "--json",
        ]
    )
    skipped = json.loads(capsys.readouterr().out)
    assert status == 2
    assert skipped["sets"] == []
    assert skipped["skipped_sets"][0]["comparison_id"] == "product-row"
    assert skipped["skipped_sets"][0]["reference"] == "not-listed"

    status = phrase_distance.main(
        [
            str(root),
            "--all-variants",
            "--comparison",
            "product-row",
            "--reference",
            "ref-two",
        ]
    )
    output = capsys.readouterr().out
    assert status == 0
    assert "reference ref-two" in output


def test_all_variants_skips_unavailable_empty_and_legacy_sets(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    unavailable = _all_variant_set(
        tmp_path,
        "unavailable",
        [
            {
                "id": "unavailable-row",
                "scope": "product",
                "model_sources": ["model", "candidate"],
                "oracle_sources": ["ref"],
                "status": "unavailable",
                "reasons": ["no matching capture"],
            },
            {
                "id": "no-candidate",
                "scope": "product",
                "model_sources": ["model"],
                "oracle_sources": ["ref"],
                "status": "matched",
            },
            {
                "id": "no-oracle",
                "scope": "product",
                "model_sources": ["model", "candidate"],
                "oracle_sources": [],
                "status": "unavailable",
                "reasons": ["capture absent"],
            },
            {
                "id": "mixed-baselines",
                "scope": "instrument",
                "model_sources": ["model", "model-di", "other"],
                "oracle_sources": ["ref"],
                "status": "matched",
            },
        ],
    )
    legacy = _all_variant_set(
        tmp_path,
        "legacy",
        [],
        schema_version=1,
    )
    malformed = _all_variant_set(tmp_path, "malformed", [])
    malformed_manifest_path = malformed / "manifest.json"
    malformed_manifest = json.loads(malformed_manifest_path.read_text())
    malformed_manifest["comparisons"] = "not-an-array"
    malformed_manifest_path.write_text(json.dumps(malformed_manifest))
    status = phrase_distance.main(
        [str(unavailable), str(legacy), str(malformed), "--all-variants", "--json"]
    )
    output = json.loads(capsys.readouterr().out)
    assert status == 2
    assert output["sets"] == []
    skipped = output["skipped_sets"]
    by_comparison = {row.get("comparison_id"): row for row in skipped if row.get("comparison_id")}
    assert "unavailable" in by_comparison["unavailable-row"]["reason"]
    assert by_comparison["unavailable-row"]["reference"] == "ref"
    assert by_comparison["no-candidate"]["reference"] == "ref"
    assert by_comparison["no-candidate"]["reason"] == "comparison has no candidate model sources"
    assert by_comparison["no-oracle"]["reason"] == "comparison has no oracle source"
    assert by_comparison["mixed-baselines"]["reason"] == (
        "instrument comparison declares both model and model-di baselines"
    )
    assert any(row["set_id"] == "legacy" and "v2 manifest" in row["reason"] for row in skipped)
    assert any(
        row["set_id"] == "malformed" and "no comparisons" in row["reason"] for row in skipped
    )


def test_across_references_ranks_worst_case_and_keeps_oracle_order(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    root = _all_variant_set(
        tmp_path,
        "multi-reference",
        [
            {
                "id": "dual-target",
                "scope": "product",
                "model_sources": ["model", "robust", "fragile"],
                "oracle_sources": ["ref-a", "ref-b"],
                "status": "matched",
            }
        ],
    )
    signals = {
        "ref-a": _tone(440.0, 880.0),
        "ref-b": _tone(440.0, 1760.0),
        "model": _tone(440.0),
        "robust": _tone(440.0, 880.0, 1760.0),
        "fragile": _tone(440.0, 880.0),
    }
    for source, audio in signals.items():
        _rewrite_track(root, source, audio)

    status = phrase_distance.main([str(root), "--all-variants", "--across-references", "--json"])
    output = json.loads(capsys.readouterr().out)
    assert status == 0
    assert output["skipped_sets"] == []
    assert len(output["sets"]) == 2
    summary = output["reference_summaries"][0]
    assert summary["complete"] is True
    assert summary["references"] == ["ref-a", "ref-b"]
    assert summary["baseline_source"] == "model"
    assert [candidate["after_source"] for candidate in summary["candidates"]] == [
        "robust",
        "fragile",
    ]
    robust, fragile = summary["candidates"]
    assert robust["rank"] == 1
    assert robust["worst_deltas"]["spectrum"] == pytest.approx(
        max(ref["spectrum_delta"] for ref in robust["per_reference"])
    )
    assert robust["improving_counts"]["spectrum"] == 2
    assert [row["reference"] for row in fragile["per_reference"]] == ["ref-a", "ref-b"]
    assert fragile["per_reference"][0]["spectrum_delta"] < 0.0
    assert fragile["per_reference"][1]["spectrum_delta"] > 0.0
    assert fragile["rank"] == 2


def test_across_references_envelope_ranking_uses_worst_delta() -> None:
    def report(reference: str, values: dict[str, tuple[float, float]]) -> dict:
        return {
            "comparison_status": "matched",
            "skipped_takes": [],
            "active_frames": 10,
            "variants": [
                {
                    "after_source": source,
                    "scored_takes": [{"take": "phrase", "common_spectrum": {"frames": 10}}],
                    "summary": {"delta": spectrum},
                    "common_spectrum": {"frames": 10, "delta": spectrum / 2},
                    "envelope_mae_db": {"delta": envelope},
                }
                for source, (spectrum, envelope) in values.items()
            ],
        }

    context = {
        "set_id": "set",
        "set_generation": "generation-a",
        "comparison_id": "product",
        "scope": "product",
        "comparison_status": "matched",
        "baseline_source": "model",
        "reference_sources": ["ref-a", "ref-b"],
        "candidate_sources": ["a", "b"],
        "reports": {
            "ref-a": report("ref-a", {"a": (-0.5, 2.0), "b": (-0.1, -1.0)}),
            "ref-b": report("ref-b", {"a": (-0.2, 3.0), "b": (-0.1, -2.0)}),
        },
        "skips": [],
    }
    spectrum = phrase_distance._reference_summary(context, "spectrum")
    envelope = phrase_distance._reference_summary(context, "envelope")
    by_name = {candidate["after_source"]: candidate for candidate in spectrum["candidates"]}
    assert by_name["a"]["worst_deltas"]["spectrum"] == pytest.approx(-0.2)
    assert by_name["a"]["worst_deltas"]["envelope_db"] == pytest.approx(3.0)
    assert by_name["a"]["rank"] == 1
    envelope_ranks = {
        candidate["after_source"]: candidate["rank"] for candidate in envelope["candidates"]
    }
    assert envelope_ranks == {"a": 2, "b": 1}


@pytest.mark.parametrize("problem", ["missing-oracle", "partial-takes", "review", "zero-overlap"])
def test_across_references_incomplete_rows_have_no_aggregate_rank(
    tmp_path: Path, capsys: pytest.CaptureFixture[str], problem: str
) -> None:
    row = {
        "id": "dual-target",
        "scope": "product",
        "model_sources": ["model", "candidate"],
        "oracle_sources": ["ref-a", "ref-b"],
        "status": "review" if problem == "review" else "matched",
    }
    root = _all_variant_set(tmp_path, problem, [row])
    if problem == "missing-oracle":
        manifest = json.loads((root / "manifest.json").read_text())
        (root / manifest["items"][0]["tracks"]["ref-b"]).unlink()
    if problem == "partial-takes":
        manifest_path = root / "manifest.json"
        manifest = json.loads(manifest_path.read_text())
        second_tracks = {}
        for source, relative in manifest["items"][0]["tracks"].items():
            filename = f"{source}-second.wav"
            audio, sample_rate = read_wav(root / relative)
            write_wav(root / "generations/generation-a/single" / filename, audio, sample_rate)
            second_tracks[source] = f"generations/generation-a/single/{filename}"
        manifest["items"].append({"id": "phrase-second", "tracks": second_tracks})
        (root / second_tracks["candidate"]).unlink()
        manifest_path.write_text(json.dumps(manifest))
    if problem == "zero-overlap":
        signal = _tone(440.0)
        early = np.zeros_like(signal)
        late = np.zeros_like(signal)
        early[: SR // 3] = signal[: SR // 3]
        late[2 * SR // 3 :] = signal[2 * SR // 3 :]
        _rewrite_track(root, "model", early)
        _rewrite_track(root, "candidate", late)

    status = phrase_distance.main([str(root), "--all-variants", "--across-references", "--json"])
    output = json.loads(capsys.readouterr().out)
    summary = output["reference_summaries"][0]
    assert summary["complete"] is False
    assert summary["incomplete_reasons"]
    assert all(candidate["rank"] is None for candidate in summary["candidates"])
    assert all(candidate["worst_deltas"] is None for candidate in summary["candidates"])
    if problem in {"missing-oracle", "partial-takes"}:
        assert any(
            "ref-b" in reason and "skipped takes" in reason
            for reason in summary["incomplete_reasons"]
        )
    elif problem == "review":
        assert any("expected 'matched'" in reason for reason in summary["incomplete_reasons"])
    else:
        assert any("zero common frames" in reason for reason in summary["incomplete_reasons"])
        assert summary["candidates"][0]["per_reference"][0]["common_frames"] == 0
    assert status == (0 if output["sets"] else 2)


def test_across_references_keeps_manifest_scopes_separate(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    root = _all_variant_set(
        tmp_path,
        "scoped",
        [
            {
                "id": "product-row",
                "scope": "product",
                "model_sources": ["model", "product-candidate"],
                "oracle_sources": ["product-ref"],
                "status": "matched",
            },
            {
                "id": "instrument-row",
                "scope": "instrument",
                "model_sources": ["model-di", "instrument-candidate"],
                "oracle_sources": ["instrument-ref"],
                "status": "matched",
            },
        ],
        source_scopes={
            "model": "product",
            "product-candidate": "product",
            "model-di": "instrument",
            "instrument-candidate": "instrument",
        },
    )
    status = phrase_distance.main([str(root), "--all-variants", "--across-references", "--json"])
    output = json.loads(capsys.readouterr().out)
    assert status == 0
    assert [summary["comparison_id"] for summary in output["reference_summaries"]] == [
        "product-row",
        "instrument-row",
    ]
    assert [summary["baseline_source"] for summary in output["reference_summaries"]] == [
        "model",
        "model-di",
    ]
    assert [summary["scope"] for summary in output["reference_summaries"]] == [
        "product",
        "instrument",
    ]
    assert all(summary["complete"] for summary in output["reference_summaries"])


def test_across_references_reuses_the_manifest_snapshot_for_every_oracle(
    tmp_path: Path, capsys: pytest.CaptureFixture[str], monkeypatch
) -> None:
    root = _all_variant_set(
        tmp_path,
        "single-snapshot",
        [
            {
                "id": "dual-target",
                "scope": "product",
                "model_sources": ["model", "candidate"],
                "oracle_sources": ["ref-a", "ref-b"],
                "status": "matched",
            }
        ],
    )
    manifest_path = root / "manifest.json"
    first = json.loads(manifest_path.read_text())
    second = json.loads(manifest_path.read_text())
    second["set_generation"] = "generation-b"
    second["comparisons"][0]["status"] = "review"
    read_count = 0
    read_manifest = phrase_distance.serve.read_manifest

    def changing_manifest(path: Path) -> dict:
        nonlocal read_count
        read_count += 1
        return first if read_count == 1 else second

    monkeypatch.setattr(phrase_distance.serve, "read_manifest", changing_manifest)
    monkeypatch.setattr(phrase_distance.serve, "discover", lambda paths: [root])
    status = phrase_distance.main([str(root), "--all-variants", "--across-references", "--json"])
    output = json.loads(capsys.readouterr().out)
    monkeypatch.setattr(phrase_distance.serve, "read_manifest", read_manifest)

    assert status == 0
    assert read_count == 1
    assert {report["set_generation"] for report in output["sets"]} == {"generation-a"}
    assert {report["comparison_status"] for report in output["sets"]} == {"matched"}
    summary = output["reference_summaries"][0]
    assert summary["set_generation"] == "generation-a"
    assert summary["comparison_status"] == "matched"
    assert summary["complete"] is True


def test_across_references_is_opt_in_and_requires_all_oracles(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    root = _all_variant_set(
        tmp_path,
        "single-reference",
        [
            {
                "id": "product",
                "scope": "product",
                "model_sources": ["model", "candidate"],
                "oracle_sources": ["ref"],
                "status": "matched",
            }
        ],
    )
    status = phrase_distance.main([str(root), "--all-variants", "--json"])
    output = json.loads(capsys.readouterr().out)
    assert status == 0
    assert set(output) == {"sets", "skipped_sets"}
    with pytest.raises(SystemExit):
        phrase_distance.main([str(root), "--across-references"])
    with pytest.raises(SystemExit):
        phrase_distance.main(
            [str(root), "--all-variants", "--across-references", "--reference", "ref"]
        )


def test_all_variants_is_mutually_exclusive_with_explicit_baseline_and_candidates(
    tmp_path: Path,
) -> None:
    root = _set(tmp_path)
    with pytest.raises(SystemExit):
        phrase_distance.main([str(root), "--all-variants", "--before", "model"])
    with pytest.raises(SystemExit):
        phrase_distance.main([str(root), "--all-variants", "--after", "model"])
