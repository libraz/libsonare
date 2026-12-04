"""CLI tests for offline effect subcommands and shared CLI helpers."""

from __future__ import annotations

import argparse
import json

# ruff: noqa: F403,F405
from ._analyzer_helpers import *
from ._analyzer_helpers import _run_cli, _write_test_wav
from ._helpers import patch_mono_decode


def _identity_fit():
    """A fit that leaves the samples alone: the writer under test is the plain quantizer."""
    from libsonare._cli_output import _OutputFit

    return _OutputFit()


@pytest.mark.parametrize(
    ("command", "extra"),
    [
        ("pitch-shift", ["--pitch-semitones", "2"]),
        ("normalize", ["--target-db", "-3"]),
        ("time-stretch", ["--rate", "1.1"]),
        ("trim-silence", []),
        ("resample", ["--target-sample-rate", "16000"]),
    ],
)
def test_effect_cli_commands_write_output(command: str, extra: list[str]) -> None:
    """Each new effect subcommand runs end-to-end and writes an output WAV."""
    with tempfile.TemporaryDirectory() as tmpdir:
        wav_path = os.path.join(tmpdir, "tone.wav")
        out_path = os.path.join(tmpdir, "out.wav")
        _write_test_wav(wav_path, _generate_sine(440, 22050, 0.5), 22050)

        result = _run_cli([command, wav_path, "--output", out_path, "--json", *extra])
        assert result.returncode == 0, result.stderr
        payload = json.loads(result.stdout)
        assert payload["length"] > 0
        assert os.path.exists(out_path)


def test_pitch_shift_cli_reports_semitones_end_to_end() -> None:
    """pitch-shift emits the requested shift and a non-empty result."""
    with tempfile.TemporaryDirectory() as tmpdir:
        wav_path = os.path.join(tmpdir, "tone.wav")
        out_path = os.path.join(tmpdir, "shifted.wav")
        _write_test_wav(wav_path, _generate_sine(440, 22050, 0.5), 22050)
        result = _run_cli(
            ["pitch-shift", wav_path, "-o", out_path, "--pitch-semitones", "3", "--json"]
        )
        assert result.returncode == 0, result.stderr
        payload = json.loads(result.stdout)
        assert payload["pitch_semitones"] == 3.0
        assert payload["sample_rate"] == 22050
        assert payload["length"] > 0


def test_voice_change_preset_rejects_simple_knob_conflict() -> None:
    """A realtime preset cannot be combined with offline pitch/formant controls."""
    with tempfile.TemporaryDirectory() as tmpdir:
        wav_path = os.path.join(tmpdir, "tone.wav")
        out_path = os.path.join(tmpdir, "changed.wav")
        _write_test_wav(wav_path, _generate_sine(440, 22050, 0.1), 22050)

        result = _run_cli(
            [
                "voice-change",
                wav_path,
                "-o",
                out_path,
                "--preset",
                "neutralMonitor",
                "--pitch-semitones",
                "5",
                "--formant-factor",
                "1.1",
            ]
        )

        assert result.returncode == 2
        assert "cannot be combined with a realtime preset" in result.stderr


def test_voice_change_preset_pack_applies_overrides_end_to_end() -> None:
    """A preset-pack entry and repeated override syntax render an output WAV."""
    pack_path = (
        Path(__file__).parents[3] / "schemas" / "realtime-voice-changer-presets.example.json"
    )
    with tempfile.TemporaryDirectory() as tmpdir:
        wav_path = os.path.join(tmpdir, "tone.wav")
        out_path = os.path.join(tmpdir, "changed.wav")
        _write_test_wav(wav_path, _generate_sine(440, 22050, 0.1), 22050)

        result = _run_cli(
            [
                "voice-change",
                wav_path,
                "-o",
                out_path,
                "--preset-pack",
                str(pack_path),
                "--preset",
                "neutralMonitor",
                "--set",
                "dsp.outputGainDb=-2",
                "--set",
                "dsp.reverb.mix=0.2",
                "--json",
            ]
        )

        assert result.returncode == 0, result.stderr
        payload = json.loads(result.stdout)
        assert payload["length"] > 0
        assert payload["output"] == out_path
        assert os.path.exists(out_path)


def test_acoustic_cli_stays_blind_without_ir() -> None:
    """--ir is the only route into IR analysis, on an impulse-like file too.

    This is the anchor half of a two-CLI invariant: the Python CLI runs
    sonare_detect_acoustic, which takes no mode argument and is therefore blind
    by construction, and the native CLI case in tests/cli/cli_effects_test.cpp pins the
    same output shape for the side that can pick a mode.
    """
    sample_rate = 48000
    decay = math.log(1000.0) / 0.6
    state = 0x1234567
    samples = []
    for index in range(int(0.75 * sample_rate)):
        state = (state * 1664525 + 1013904223) & 0xFFFFFFFF
        noise = ((state >> 8) & 0xFFFF) / 32768.0 - 1.0
        samples.append(noise * math.exp(-decay * index / sample_rate))
    samples[0] = 1.0

    with tempfile.TemporaryDirectory() as tmpdir:
        wav_path = os.path.join(tmpdir, "ir.wav")
        _write_test_wav(wav_path, samples, sample_rate)

        result = _run_cli(["acoustic", wav_path, "--json"])
        assert result.returncode == 0, result.stderr
        payload = json.loads(result.stdout)
        # Blind estimation cannot measure EDT or clarity, so it omits the keys,
        # and no flag beside them says so twice.
        for key in ("edt", "c50", "c80", "d50", "edt_bands", "c50_bands", "c80_bands", "is_blind"):
            assert key not in payload, key


def test_voice_preset_validate_set_delivers_a_json_value_containing_commas() -> None:
    """One --set occurrence is one assignment, commas inside the value included.

    Repeated occurrences used to be split on every comma, so an object, an
    array, or ordinary free text was torn into fragments with no escape
    available to the caller.
    """
    preset = {
        "schemaVersion": 4,
        "id": "set-fixture",
        "name": "Set Fixture",
        "category": "custom",
        "macros": {
            "pitch": 0,
            "formant": 1,
            "brightness": 0,
            "space": 0,
            "intensity": 0.5,
            "noiseControl": 0,
            "sibilance": 0,
        },
    }
    with tempfile.TemporaryDirectory() as tmpdir:
        preset_path = os.path.join(tmpdir, "macro-preset.json")
        with open(preset_path, "w", encoding="utf-8") as handle:
            json.dump(preset, handle)

        applied = _run_cli(
            [
                "voice-preset-validate",
                preset_path,
                "--set",
                "description=Adds warmth, presence, and air",
                "--set",
                'macros={"pitch":3,"brightness":0.75}',
                "--json",
            ]
        )
        assert applied.returncode == 0, applied.stderr
        normalized = json.loads(json.loads(applied.stdout)["normalized_json"])
        assert normalized["description"] == "Adds warmth, presence, and air"
        # Both members of the object have to arrive: pitch drives
        # retune.pitchSemitones and brightness 0.75 drives presenceDb +3, so
        # either one alone would leave the other at its fixture value.
        assert normalized["dsp"]["retune"]["pitchSemitones"] == pytest.approx(3.0)
        assert normalized["dsp"]["eq"]["presenceDb"] == pytest.approx(3.0)

        rejected = _run_cli(
            ["voice-preset-validate", preset_path, "--set", "macros.pitch=[1,2]", "--json"]
        )
        # The preset schema rejects the array on its own terms; the splitter
        # used to fail first, on the orphaned "2]" fragment.
        assert rejected.returncode == 3
        payload = json.loads(rejected.stdout)
        assert payload["ok"] is False
        assert payload["error"] == "--set macros.pitch must be a number"


def test_normalize_cli_reports_target_db_end_to_end() -> None:
    """normalize emits the requested target level and a non-empty result."""
    with tempfile.TemporaryDirectory() as tmpdir:
        wav_path = os.path.join(tmpdir, "tone.wav")
        out_path = os.path.join(tmpdir, "normalized.wav")
        _write_test_wav(wav_path, [0.25 * s for s in _generate_sine(440, 22050, 0.5)], 22050)
        result = _run_cli(["normalize", wav_path, "-o", out_path, "--target-db", "-6", "--json"])
        assert result.returncode == 0, result.stderr
        payload = json.loads(result.stdout)
        assert payload["target_db"] == -6.0
        assert payload["length"] > 0


def test_hpss_cli_writes_harmonic_and_percussive_stems() -> None:
    """HPSS output paths produce the two documented stem WAVs."""
    with tempfile.TemporaryDirectory() as tmpdir:
        wav_path = os.path.join(tmpdir, "tone.wav")
        output_path = os.path.join(tmpdir, "separated.wav")
        _write_test_wav(wav_path, _generate_sine(440, 22050, 0.25), 22050)

        result = _run_cli(["hpss", wav_path, "--output", output_path, "--json"])

        assert result.returncode == 0, result.stderr
        payload = json.loads(result.stdout)
        assert payload["harmonic"] == os.path.join(tmpdir, "separated_harmonic.wav")
        assert payload["percussive"] == os.path.join(tmpdir, "separated_percussive.wav")
        assert os.path.exists(payload["harmonic"])
        assert os.path.exists(payload["percussive"])


def test_analysis_only_cli_rejects_output_path() -> None:
    """Analysis commands must not silently accept an output path."""
    with tempfile.TemporaryDirectory() as tmpdir:
        wav_path = os.path.join(tmpdir, "tone.wav")
        output_path = os.path.join(tmpdir, "ignored.wav")
        _write_test_wav(wav_path, _generate_sine(440, 22050, 0.25), 22050)

        result = _run_cli(["bpm", wav_path, "--output", output_path])

        assert result.returncode != 0
        assert "Command 'bpm' does not produce a file output" in result.stderr
        assert not os.path.exists(output_path)


def test_lufs_cli_emits_strict_json_for_silence() -> None:
    """Non-finite loudness measurements are JSON null, never NaN/-Infinity."""
    with tempfile.TemporaryDirectory() as tmpdir:
        wav_path = os.path.join(tmpdir, "silence.wav")
        _write_test_wav(wav_path, [0.0] * 4096, 22050)

        result = _run_cli(["lufs", wav_path, "--json"])

        assert result.returncode == 0, result.stderr
        assert "Infinity" not in result.stdout
        assert "NaN" not in result.stdout
        payload = json.loads(result.stdout)
        assert payload["integrated_lufs"] is None


def test_project_cli_preserves_common_options_before_subcommand() -> None:
    """Project-level --json/-o survive parsing a project child command."""
    with tempfile.TemporaryDirectory() as tmpdir:
        output_path = os.path.join(tmpdir, "empty-project.json")
        created = _run_cli(["project", "--json", "-o", output_path, "new"])

        assert created.returncode == 0, created.stderr
        assert json.loads(created.stdout)["output"] == output_path
        assert os.path.exists(output_path)

    abi = _run_cli(["project", "--json", "abi"])
    assert abi.returncode == 0, abi.stderr
    assert isinstance(json.loads(abi.stdout)["abi_version"], int)


def test_mastering_processor_cli_uses_the_runtime_stereo_catalog(monkeypatch) -> None:
    """Stereo routing follows the core catalog instead of a duplicated ID set (L-1)."""
    import libsonare
    from libsonare import cli

    patch_mono_decode(monkeypatch, lambda _path: ([0.1, -0.1], 22050))
    monkeypatch.setattr(
        libsonare,
        "mastering_processor_catalog",
        lambda: [argparse.Namespace(id="custom.stereo", stereo_only=True)],
    )

    called: list[str] = []

    def stereo(name, left, right, **_kwargs):
        called.append(name)
        return argparse.Namespace(
            left=left,
            right=right,
            sample_rate=22050,
            input_lufs=-20.0,
            output_lufs=-19.0,
            applied_gain_db=1.0,
            latency_samples=0,
            declip_unreconstructed_runs=None,
        )

    monkeypatch.setattr(libsonare, "mastering_apply_processor_stereo", stereo)
    args = argparse.Namespace(
        processor="custom.stereo", file="tone.wav", params="", output="", json=True
    )

    assert cli.cmd_mastering_processor(args) == 0
    assert called == ["custom.stereo"]


def _blocked_sine(blocks: list[tuple[float, float]], sample_rate: int) -> list[float]:
    """A 220 Hz signal of consecutive (amplitude, seconds) blocks.

    split-silence needs silence somewhere other than the ends, and the union
    across takes differs from the intersection only where two takes fall quiet at
    different times, so each take needs its own schedule.
    """
    samples: list[float] = []
    for amplitude, seconds in blocks:
        for _ in range(int(seconds * sample_rate)):
            samples.append(amplitude * math.sin(2.0 * math.pi * 220.0 * len(samples) / sample_rate))
    return samples


def _split_silence_covers(intervals: list[dict[str, int]], sample: int) -> bool:
    """Whether any reported interval covers one sample index."""
    return any(item["start_sample"] <= sample < item["end_sample"] for item in intervals)


def test_split_silence_cli_unions_the_takes(tmp_path) -> None:
    """A stretch only one take sounds in is reported, so the result is the union."""
    sample_rate = 22050
    take_a = str(tmp_path / "take_a.wav")
    take_b = str(tmp_path / "take_b.wav")
    _write_test_wav(
        take_a, _blocked_sine([(0.5, 0.30), (0.0, 0.60), (0.5, 0.30)], sample_rate), sample_rate
    )
    _write_test_wav(
        take_b,
        _blocked_sine(
            [(0.5, 0.30), (0.0, 0.20), (0.5, 0.15), (0.0, 0.25), (0.5, 0.30)], sample_rate
        ),
        sample_rate,
    )
    # Middle of the 0.50 s - 0.65 s stretch only take B sounds in.
    only_b_sample = int(0.575 * sample_rate)

    alone = _run_cli(["split-silence", take_a, "--json"])
    assert alone.returncode == 0, alone.stderr
    alone_intervals = json.loads(alone.stdout)["intervals"]
    assert not _split_silence_covers(alone_intervals, only_b_sample)

    both = _run_cli(["split-silence", take_a, take_b, "--json"])
    assert both.returncode == 0, both.stderr
    both_intervals = json.loads(both.stdout)["intervals"]
    assert _split_silence_covers(both_intervals, only_b_sample)
    # The union adds; it never narrows what one take alone reported.
    for item in alone_intervals:
        assert _split_silence_covers(both_intervals, item["start_sample"])
        assert _split_silence_covers(both_intervals, item["end_sample"] - 1)


def test_split_silence_cli_prints_an_infinite_ceiling_as_inf_db(tmp_path) -> None:
    """Takes each holding an exactly zero frame, never quiet together: the ceiling is +inf, and a
    dash would claim it was not measured."""
    sample_rate = 22050
    early = str(tmp_path / "early.wav")
    late = str(tmp_path / "late.wav")
    _write_test_wav(early, _blocked_sine([(0.5, 0.5), (0.0, 0.5)], sample_rate), sample_rate)
    _write_test_wav(late, _blocked_sine([(0.0, 0.5), (0.5, 0.5)], sample_rate), sample_rate)

    result = _run_cli(["split-silence", early, late, "--report"])
    assert result.returncode == 0, result.stderr
    assert "  silence ceiling inf dB at --top-db " in result.stdout


def test_split_silence_cli_single_take_matches_the_facade(tmp_path) -> None:
    """With one take the intervals are exactly split_silence()'s own."""
    import libsonare

    sample_rate = 22050
    take = str(tmp_path / "take.wav")
    _write_test_wav(
        take, _blocked_sine([(0.5, 0.30), (0.0, 0.40), (0.5, 0.30)], sample_rate), sample_rate
    )

    result = _run_cli(["split-silence", take, "--json"])
    assert result.returncode == 0, result.stderr
    with libsonare.Audio.from_file(take) as audio:
        expected = libsonare.split_silence(
            audio.data, top_db=60.0, frame_length=2048, hop_length=512
        )
    assert json.loads(result.stdout) == {
        "intervals": [
            {"start_sample": start, "end_sample": end} for start, end in expected.tolist()
        ]
    }


def test_split_silence_cli_write_takes_slices_every_take(tmp_path) -> None:
    """Every take is sliced at every interval, each file carrying its own take."""
    sample_rate = 22050
    take_a = str(tmp_path / "take_a.wav")
    take_b = str(tmp_path / "take_b.wav")
    prefix = str(tmp_path / "slice_")
    _write_test_wav(
        take_a, _blocked_sine([(0.5, 0.30), (0.0, 0.40), (0.5, 0.30)], sample_rate), sample_rate
    )
    # A different level in the second take, so two takes' slices of one interval
    # cannot compare equal by both carrying take 1.
    _write_test_wav(
        take_b, _blocked_sine([(0.2, 0.30), (0.0, 0.40), (0.2, 0.30)], sample_rate), sample_rate
    )

    result = _run_cli(["split-silence", take_a, take_b, "--write-takes", prefix, "--json"])
    assert result.returncode == 0, result.stderr
    document = json.loads(result.stdout)
    intervals = document["intervals"]
    assert document["output_gain_db"] == 0.0
    assert result.stderr == ""
    assert len(intervals) >= 2

    for index, item in enumerate(intervals, start=1):
        expected_frames = item["end_sample"] - item["start_sample"]
        written = []
        for take in (1, 2):
            with wave.open(f"{prefix}{take:02d}_{index:03d}.wav", "rb") as handle:
                assert handle.getnframes() == expected_frames
                written.append(handle.readframes(handle.getnframes()))
        assert written[0] != written[1]


def test_split_silence_cli_write_takes_pads_a_take_that_ends_early(tmp_path) -> None:
    """A take ending inside the last interval is written padded with silence to that interval."""
    sample_rate = 22050
    take_a = str(tmp_path / "take_a.wav")
    take_b = str(tmp_path / "take_b.wav")
    prefix = str(tmp_path / "slice_")
    _write_test_wav(
        take_a, _blocked_sine([(0.5, 0.30), (0.0, 0.40), (0.5, 0.30)], sample_rate), sample_rate
    )
    # Ends a tenth of a second into the last interval take 1 sounds in.
    _write_test_wav(
        take_b, _blocked_sine([(0.2, 0.30), (0.0, 0.40), (0.2, 0.10)], sample_rate), sample_rate
    )

    result = _run_cli(["split-silence", take_a, take_b, "--write-takes", prefix, "--json"])
    assert result.returncode == 0, result.stderr
    document = json.loads(result.stdout)
    intervals = document["intervals"]
    assert document["output_gain_db"] == 0.0
    assert result.stderr == ""
    last = len(intervals)
    expected_frames = intervals[-1]["end_sample"] - intervals[-1]["start_sample"]
    with wave.open(f"{prefix}02_{last:03d}.wav", "rb") as handle:
        assert handle.getnframes() == expected_frames
        frames = handle.readframes(handle.getnframes())
    assert frames[-64:] == bytes(64)


def _write_float_wav(path: str, samples: list[float], sample_rate: int) -> None:
    """A mono 32-bit float WAV, which can hold a peak past full scale."""
    import struct

    data = struct.pack(f"<{len(samples)}f", *samples)
    header = b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVEfmt "
    header += struct.pack("<IHHIIHH", 16, 3, 1, sample_rate, sample_rate * 4, 4, 32)
    header += b"data" + struct.pack("<I", len(data))
    with open(path, "wb") as handle:
        handle.write(header + data)


def test_split_silence_cli_write_takes_share_one_gain_past_full_scale(tmp_path) -> None:
    """One gain over every slice of every take; the note says how far the output was lowered."""
    sample_rate = 22050
    quiet = str(tmp_path / "quiet.wav")
    hot = str(tmp_path / "hot.wav")
    prefix = str(tmp_path / "slice_")
    blocks = [(0.5, 0.30), (0.0, 0.40), (0.5, 0.30)]
    _write_float_wav(quiet, _blocked_sine(blocks, sample_rate), sample_rate)
    _write_float_wav(hot, [4.0 * v for v in _blocked_sine(blocks, sample_rate)], sample_rate)

    result = _run_cli(["split-silence", hot, quiet, "--write-takes", prefix, "--json"])
    assert result.returncode == 0, result.stderr
    # Peak 2.0 across the set: -6.02 dB, shared by the quiet take's slices as well.
    assert json.loads(result.stdout)["output_gain_db"] == pytest.approx(-6.0206, abs=1e-3)
    assert "Output lowered by 6.02 dB" in result.stderr
    with wave.open(f"{prefix}01_001.wav", "rb") as handle:
        loud = struct.unpack(f"<{handle.getnframes()}h", handle.readframes(handle.getnframes()))
    with wave.open(f"{prefix}02_001.wav", "rb") as handle:
        soft = struct.unpack(f"<{handle.getnframes()}h", handle.readframes(handle.getnframes()))
    assert max(loud) == pytest.approx(32767, abs=2)
    assert max(soft) == pytest.approx(32767 / 4, abs=2)


def test_gain_past_full_scale_is_fitted_and_reported(tmp_path) -> None:
    """A gain that pushes the peak over full scale lowers the whole file instead of clipping."""
    sample_rate = 22050
    source = str(tmp_path / "tone.wav")
    output = str(tmp_path / "gain.wav")
    _write_test_wav(source, _blocked_sine([(0.5, 0.2)], sample_rate), sample_rate)

    result = _run_cli(["gain", source, "-o", output, "--gain-db", "12", "--json"])
    assert result.returncode == 0, result.stderr
    # 0.5 at +12 dB peaks at about 1.99, so the fit takes off 20*log10(1.99) = 5.98 dB.
    assert json.loads(result.stdout)["output_gain_db"] == pytest.approx(-5.98, abs=0.05)
    assert "Output lowered by 5.98 dB so its peak fits full scale instead of clipping" in (
        result.stderr
    )
    with wave.open(output, "rb") as handle:
        codes = struct.unpack(f"<{handle.getnframes()}h", handle.readframes(handle.getnframes()))
    assert max(abs(code) for code in codes) >= 32765

    quiet = _run_cli(["gain", source, "-o", output, "--gain-db", "-6", "--json"])
    assert quiet.returncode == 0, quiet.stderr
    assert json.loads(quiet.stdout)["output_gain_db"] == 0.0
    assert "Output lowered" not in quiet.stderr


def test_normalize_peak_target_above_full_scale_is_a_usage_error(tmp_path) -> None:
    """The output format cannot hold a peak above 0 dBFS, so the target is refused up front."""
    source = str(tmp_path / "tone.wav")
    _write_test_wav(source, _blocked_sine([(0.5, 0.2)], 22050), 22050)
    result = _run_cli(["normalize", source, "-o", str(tmp_path / "n.wav"), "--target-db", "3"])
    assert result.returncode == 2
    assert (
        "argument --target-db: must be at most 0 for a peak target: "
        "the output format cannot hold a level above full scale"
    ) in result.stderr


def test_split_silence_cli_refuses_a_take_at_another_rate(tmp_path) -> None:
    """Frame indices from two rates are not comparable, so the take is refused."""
    take_a = str(tmp_path / "take_a.wav")
    take_b = str(tmp_path / "take_b.wav")
    _write_test_wav(take_a, _blocked_sine([(0.5, 0.30), (0.0, 0.40)], 22050), 22050)
    _write_test_wav(take_b, _blocked_sine([(0.5, 0.30), (0.0, 0.40)], 44100), 44100)

    result = _run_cli(["split-silence", take_a, take_b, "--json"])
    assert result.returncode == 3, result.stderr
    assert "44100" in result.stderr
    assert "22050" in result.stderr


def test_effect_cli_commands_appear_in_help() -> None:
    """The new offline effect subcommands are advertised in --help."""
    result = _run_cli(["--help"])
    assert result.returncode == 0
    for command in ("pitch-shift", "time-stretch", "normalize", "trim-silence", "resample"):
        assert command in result.stdout


@pytest.mark.parametrize(
    ("command", "expects_n_fft", "expects_hop"),
    [
        ("key", True, True),
        ("mel", True, True),
        ("chroma", True, True),
        ("spectral", True, True),
        ("hpss", True, True),
        ("onset-strength", True, True),
        ("nnls-chroma", False, True),
        ("tempogram", True, True),
        ("plp", True, True),
        ("bpm", False, False),
        ("beats", False, False),
        ("analyze", False, False),
        ("pitch", False, True),
        ("pitch-correct", False, False),
        ("mastering", False, False),
    ],
)
def test_fft_options_are_only_advertised_by_consuming_commands(
    command, expects_n_fft, expects_hop
) -> None:
    """A visible FFT option always belongs to a handler that consumes it."""
    result = _run_cli([command, "--help"])
    assert result.returncode == 0
    assert ("--n-fft" in result.stdout) is expects_n_fft
    assert ("--hop-length" in result.stdout) is expects_hop
    expects_mels = command in {
        "mel",
        "onset-strength",
        "tempogram",
        "plp",
    }
    assert ("--n-mels" in result.stdout) is expects_mels


def test_catalog_json_uses_native_cli_object_shapes(monkeypatch, capsys) -> None:
    """Catalog commands expose stable named top-level arrays."""
    import libsonare
    from libsonare import cli

    monkeypatch.setattr(libsonare, "mastering_processor_names", lambda: ["a"])
    monkeypatch.setattr(libsonare, "mastering_pair_processor_names", lambda: ["b"])
    monkeypatch.setattr(libsonare, "mastering_pair_analysis_names", lambda: ["c"])
    monkeypatch.setattr(libsonare, "mixing_scene_preset_names", lambda: ["d"])
    args = argparse.Namespace(json=True)

    cli.cmd_mastering_processors(args)
    cli.cmd_mastering_pair_processors(args)
    cli.cmd_mastering_pair_analyses(args)
    cli.cmd_mixing_presets(args)
    assert [json.loads(line) for line in capsys.readouterr().out.splitlines()] == [
        {"processors": ["a"]},
        {"processors": ["b"]},
        {"analyses": ["c"]},
        {"presets": ["d"]},
    ]


def test_atomic_byte_writer_preserves_old_output_and_cleans_temp(monkeypatch, tmp_path) -> None:
    """A failed final replace leaves the previous artifact untouched."""
    from libsonare import cli
    from libsonare._cli_common import EXIT_ENCODE_FAILED
    from libsonare._runtime import SonareError

    output = tmp_path / "result.bin"
    output.write_bytes(b"old")

    def fail_replace(_source, _target):
        raise OSError("injected replace failure")

    monkeypatch.setattr(os, "replace", fail_replace)
    with pytest.raises(SonareError, match="injected") as raised:
        cli._atomic_write_bytes(str(output), b"new")
    assert cli._exit_code_for(raised.value) == EXIT_ENCODE_FAILED

    assert output.read_bytes() == b"old"
    assert list(tmp_path.iterdir()) == [output]


def test_atomic_wav_writer_preserves_old_output_and_cleans_temp(monkeypatch, tmp_path) -> None:
    """WAV finalization failure cannot truncate an earlier render."""
    from libsonare import cli
    from libsonare._cli_common import EXIT_ENCODE_FAILED
    from libsonare._runtime import SonareError

    output = tmp_path / "result.wav"
    output.write_bytes(b"old")

    def fail_replace(_source, _target):
        raise OSError("injected replace failure")

    monkeypatch.setattr(os, "replace", fail_replace)
    # Creating, writing and finalizing the output are all stages of producing
    # the file, so a failure in any of them reports the encode class. The
    # commonest instance is a `-o` that resolves to a directory, which nothing
    # rejects until the atomic replace; escaping as a bare OSError it landed on
    # the generic error code while the native CLI reported exit 12 for the same
    # condition.
    with pytest.raises(SonareError, match="injected") as raised:
        cli._write_wav(str(output), [0.25] * 10, 48000, fit=_identity_fit())
    assert cli._exit_code_for(raised.value) == EXIT_ENCODE_FAILED

    assert output.read_bytes() == b"old"
    assert list(tmp_path.iterdir()) == [output]


@pytest.mark.parametrize(("size", "accepted"), [(1023, True), (1024, True), (1025, False)])
def test_bounded_reader_enforces_limit_before_copy(tmp_path, size, accepted) -> None:
    """Project/MIDI imports accept the limit and reject the first byte above it."""
    from libsonare import cli

    source = tmp_path / "large.mid"
    with source.open("wb") as fh:
        fh.truncate(size)

    if accepted:
        assert len(cli._read_bounded(str(source), 1024)) == size
    else:
        with pytest.raises(ValueError, match="1024 byte limit"):
            cli._read_bounded(str(source), 1024)


def test_memory_error_maps_to_out_of_memory_exit() -> None:
    from libsonare import cli

    assert cli._exit_code_for(MemoryError()) == cli.EXIT_OUT_OF_MEMORY


def test_cancelled_error_maps_to_cancelled_exit() -> None:
    from libsonare import SonareError, cli

    assert cli._exit_code_for(SonareError(8, "cancelled")) == cli.EXIT_CANCELLED


def test_shape_refusal_maps_to_the_invalid_parameter_exit_like_a_value_refusal() -> None:
    from libsonare import cli
    from libsonare._runtime import SonareValueError

    assert cli._exit_code_for(TypeError("unknown key x")) == cli.EXIT_INVALID_PARAMETER
    assert cli._exit_code_for(SonareValueError("bad")) == cli.EXIT_INVALID_PARAMETER


def test_playback_json_diagnostics_keep_the_cli_field_names(tmp_path) -> None:
    """Top-level fields are snake_case; latency.stages stays keyed by stage token."""
    import os
    from pathlib import Path

    source = tmp_path / "input.wav"
    _write_test_wav(str(source), [0.03] * 4800, 48_000)
    result = _run_cli(["playback", str(source), "-o", str(tmp_path / "out.wav"), "--json"])
    assert result.returncode == 0, result.stderr
    report = json.loads(result.stdout)
    assert set(report) == {
        "active_input_layout",
        "hrtf_ignored",
        "inactive_stages",
        "latency",
        "layout_switches",
        "limiter_gain_reduction_db",
        "loudness_gain_clamped",
        "loudness_gain_db",
        "non_finite_discards",
        "output_gain_db",
        "truncated_drains",
    }
    assert set(report["latency"]) == {"samples", "stages"}
    stages = report["latency"]["stages"]
    assert "dialogueLevel" in stages and "outputLimiter" in stages
    assert all(set(entry) == {"samples"} for entry in stages.values())
    assert set(report["inactive_stages"]) <= set(stages)

    native = os.environ.get("SONARE_NATIVE_CLI")
    if native and Path(native).is_file():
        import subprocess

        native_out = tmp_path / "native.wav"
        completed = subprocess.run(
            [native, "playback", str(source), "-o", str(native_out), "--json"],
            capture_output=True,
            text=True,
            check=False,
        )
        assert completed.returncode == 0, completed.stderr
        assert json.loads(completed.stdout) == report


def test_resample_uses_native_antialiased_resampler(monkeypatch) -> None:
    """cmd_resample routes through the native resampler, not linear interpolation."""
    from libsonare import cli

    samples = _generate_sine(440, 44100, 0.02)
    monkeypatch.setattr(cli, "_load_audio", lambda path: (samples, 44100))
    monkeypatch.setattr(cli, "_write_wav", lambda *a, **k: None)

    # resample renders audio, so it requires an output destination (matching the
    # native CLI); the write itself is stubbed above.
    args = argparse.Namespace(
        file="tone.wav",
        target_sample_rate=48000,
        output="resampled.wav",
        json=True,
    )

    native = cli._resample(samples, 44100, 48000)
    linear = cli._resample_linear(samples, 44100, 48000)
    # The C-ABI r8brain resampler is anti-aliased, so it diverges from the
    # linear-interpolation fallback that used to back this subcommand.
    assert native != pytest.approx(linear)
    assert len(native) == round(len(samples) * 48000 / 44100)
    assert cli.cmd_resample(args) == 0


def test_resample_falls_back_to_linear_without_native_lib(monkeypatch) -> None:
    """When the native library cannot load, cmd_resample degrades to linear."""
    import numpy as np

    from libsonare import _conversions, cli

    samples = _generate_sine(440, 44100, 0.02)

    def _raise_os_error(*_args, **_kwargs):
        raise OSError("libsonare shared library not found")

    monkeypatch.setattr(_conversions, "_resample_float32", _raise_os_error)

    result = cli._resample(samples, 44100, 48000)
    expected = np.asarray(cli._resample_linear(samples, 44100, 48000), dtype=np.float32)
    assert result.dtype == np.float32
    assert np.allclose(result, expected, rtol=0.0, atol=1e-6)


@pytest.mark.parametrize(
    "argv",
    [["synthesize-rir"], ["room-morph", "/nonexistent/sonare-tests/unreadable.wav"]],
)
def test_rir_and_morph_refuse_a_missing_output_before_reading(argv: list[str]) -> None:
    result = _run_cli(argv)
    assert result.returncode == 2, result.stderr
    assert "Missing required option '--output'" in result.stderr
    assert "unreadable" not in result.stderr


def test_chords_json_reports_c_bass_not_root(monkeypatch, capsys) -> None:
    """A slash chord with C in the bass emits bass=0/C, not the root."""
    import types as _types

    import libsonare
    from libsonare import cli
    from libsonare.types import PitchClass

    # F/C: root F (5), bass C (0). PitchClass.C == 0 is falsy, so a naive
    # ``chord.bass or chord.root`` would incorrectly report the root (5).
    fake_chord = _types.SimpleNamespace(
        name="F/C",
        root=PitchClass.F,
        quality="maj",
        bass=PitchClass.C,
        start_sec=0.0,
        end_sec=1.0,
        confidence=0.9,
    )
    fake_result = _types.SimpleNamespace(chords=[fake_chord])

    monkeypatch.setattr(cli, "_load_audio", lambda path: ([0.0] * 1024, 22050))
    monkeypatch.setattr(libsonare, "detect_chords", lambda *a, **k: fake_result)

    args = argparse.Namespace(
        file="unused.wav",
        min_duration_sec=0.0,
        smoothing_window=0,
        threshold=0.0,
        with_seventh=True,
        n_fft=2048,
        hop_length=512,
        no_beat_sync=True,
        no_hmm=True,
        hmm_beam_width=0,
        key_context=False,
        key_root="C",
        key_mode="major",
        detect_inversions=True,
        chroma_method="stft",
        json=True,
    )
    assert cli.cmd_chords(args) == 0
    payload = json.loads(capsys.readouterr().out)
    chord = payload["chords"][0]
    assert chord["root"] == PitchClass.F.value
    assert chord["bass"] == PitchClass.C.value == 0


@pytest.mark.parametrize(
    ("argv", "role"),
    [
        (["synthesize-rir", "--source-x", "1"], "source"),
        (["synthesize-rir", "--listener-y", "2", "--listener-z", "1"], "listener"),
        (["room-morph", "/nonexistent/sonare-tests/unreadable.wav", "--source-z", "1"], "source"),
    ],
)
def test_a_partly_given_position_is_refused_before_reading(argv: list[str], role: str) -> None:
    result = _run_cli([*argv, "--output", "/nonexistent/sonare-tests/out.wav"])
    assert result.returncode == 2, result.stderr
    assert f"--{role}-x, --{role}-y and --{role}-z must be given together" in result.stderr
    assert "Traceback" not in result.stderr
    assert "unreadable" not in result.stderr


def test_an_omitted_position_is_the_default_placement_scaled_to_the_room(tmp_path) -> None:
    room = ["--length", "14", "--width", "10", "--height", "6", "--ism-order", "0"]
    room += ["--max-sec", "0.03", "--sample-rate", "22050"]
    omitted, given = tmp_path / "omitted.wav", tmp_path / "given.wav"
    assert _run_cli(["synthesize-rir", *room, "--output", str(omitted)]).returncode == 0
    scaled = ["--source-x", "2", "--source-y", "2", "--source-z", "2.4"]
    scaled += ["--listener-x", "10", "--listener-y", "8", "--listener-z", "3.4"]
    assert _run_cli(["synthesize-rir", *room, *scaled, "--output", str(given)]).returncode == 0
    assert omitted.read_bytes() == given.read_bytes()


def test_synthesize_rir_invalid_geometry_maps_invalid_parameter(monkeypatch) -> None:
    """Invalid room geometry returns EXIT_INVALID_PARAMETER, not a bare 1."""
    import libsonare
    from libsonare import cli
    from libsonare.cli import EXIT_INVALID_PARAMETER

    def refuse(*a, **k):
        raise libsonare.SonareError(
            libsonare.ErrorCode.INVALID_PARAMETER, "source.x must be finite and in [0, 7]"
        )

    monkeypatch.setattr(libsonare, "synthesize_rir", refuse)
    args = argparse.Namespace(
        output="out.wav",
        length=7.0,
        width=5.0,
        height=3.0,
        source_x=1.0,
        source_y=1.0,
        source_z=1.2,
        listener_x=5.0,
        listener_y=4.0,
        listener_z=1.7,
        absorption=0.2,
        sample_rate=48000,
        ism_order=3,
        seed=1,
        max_sec=None,
        sabine=False,
        json=False,
    )
    assert cli.cmd_synthesize_rir(args) == EXIT_INVALID_PARAMETER
    assert EXIT_INVALID_PARAMETER != 1


def test_synthesize_rir_invalid_geometry_exit_code_end_to_end() -> None:
    """The invalid-geometry failure maps through main() to EXIT_INVALID_PARAMETER."""
    from libsonare.cli import EXIT_INVALID_PARAMETER

    with tempfile.TemporaryDirectory() as tmpdir:
        out_path = os.path.join(tmpdir, "rir.wav")
        # A source far outside a 7x5x3 m room forces an invalid-geometry result.
        result = _run_cli(
            ["synthesize-rir", "--output", out_path]
            + ["--source-x", "999", "--source-y", "1", "--source-z", "1.2"]
        )
        assert result.returncode == EXIT_INVALID_PARAMETER, result.stderr
        assert "source.x must be finite and in [0, 7]" in result.stderr


def test_pcm16_clamps_and_stays_byte_identical() -> None:
    """The shared PCM helper preserves the clamp-and-scale contract."""
    from libsonare import cli

    assert cli._pcm16(0.0) == struct.pack("<h", 0)
    assert cli._pcm16(1.0) == struct.pack("<h", 32767)
    assert cli._pcm16(-1.0) == struct.pack("<h", -32768)
    assert cli._pcm16(0.5) == struct.pack("<h", 16384)
    # Out-of-range values clamp to the full-scale endpoints.
    assert cli._pcm16(2.0) == struct.pack("<h", 32767)
    assert cli._pcm16(-2.0) == struct.pack("<h", -32768)


# Codes the native writer produces for samples that separate the two rounding
# conventions: the power-of-two rows land exactly on a .5 boundary once scaled,
# where round-half-to-even and round-half-away-from-zero disagree. Recorded from
# the native save_wav on the 2**(bits - 1) grid the decoder divides by, which is
# the contract `float_to_pcm16` and `float_to_pcm24` (src/core/audio_io.cpp)
# publish. The non-finite rows never reach the scale at all: they have no PCM
# image and are written as digital silence.
_PCM16_NATIVE_CODES = [
    (1.52587890625e-05, 1),
    (-1.52587890625e-05, -1),
    (7.62939453125e-05, 3),
    (-7.62939453125e-05, -3),
    (0.0001373291015625, 5),
    (-0.0001373291015625, -5),
    (0.0003204345703125, 11),
    (-0.0003204345703125, -11),
    (0.0030670166015625, 101),
    (-0.0030670166015625, -101),
    (0.5000152587890625, 16385),
    (-0.5000152587890625, -16385),
    (0.5625629425048828, 18434),
    (-0.8147373795509338, -26697),
    (-0.5259407162666321, -17234),
    (0.6181066036224365, 20254),
    (-0.7396008033483668, -24235),
    (0.30104981593725233, 9865),
    (1.0, 32767),
    (-1.0, -32768),
    (1.5, 32767),
    (-1.5, -32768),
    (0.0, 0),
    (float("nan"), 0),
    (float("inf"), 0),
    (float("-inf"), 0),
]


_PCM24_NATIVE_CODES = [
    (5.9604644775390625e-08, 1),
    (-5.9604644775390625e-08, -1),
    (2.98023223876953125e-07, 3),
    (-2.98023223876953125e-07, -3),
    (0.5, 4194304),
    (-0.5, -4194304),
    (0.5625629425048828, 4719120),
    (-0.7396008033483668, -6204221),
    (1.0, 8388607),
    (-1.0, -8388608),
    (1.5, 8388607),
    (-1.5, -8388608),
    (0.0, 0),
    (float("nan"), 0),
    (float("inf"), 0),
    (float("-inf"), 0),
]


def test_pcm_quantization_matches_the_native_writer_on_boundary_samples() -> None:
    """Python and native WAV writers agree sample for sample, halves included."""
    from libsonare._cli_common import _pcm16, _pcm24

    for sample, expected in _PCM16_NATIVE_CODES:
        assert _pcm16(sample) == struct.pack("<h", expected), sample
    for sample, expected in _PCM24_NATIVE_CODES:
        assert _pcm24(sample) == expected.to_bytes(3, "little", signed=True), sample


def test_pcm_boundary_vector_separates_the_two_rounding_conventions() -> None:
    """The vector above is not satisfied by round-half-to-even on float64.

    Round-half-away and round-half-to-even agree on every even-side sample, so a
    vector that never lands on a half would pass under either rule and assert
    nothing. This is the control that says the vector discriminates.
    """
    disagreeing = 0
    for sample, expected in _PCM16_NATIVE_CODES:
        if not math.isfinite(sample):  # substituted before the rounding step
            continue
        clamped = max(-1.0, min(1.0, sample))
        if int(round(clamped * 32768.0)) != expected:
            disagreeing += 1
    assert disagreeing >= 10


def test_voice_set_preserves_removed_macro_for_core_validation() -> None:
    """`macros.*` is no longer CLI sugar and reaches the core as an unknown field."""
    from libsonare import cli

    preset: dict[str, object] = {"dsp": {"retune": {"semitones": 0}}}
    resolved = cli._apply_voice_sets(preset, ["macros.pitch=12"])
    assert isinstance(resolved, dict)
    assert resolved["macros"] == {"pitch": 12}
    assert resolved["dsp"] == {"retune": {"semitones": 0}}


def test_voice_preset_validate_help_describes_a_preset_file() -> None:
    """The positional is a JSON preset, not audio, and audio-analysis flags
    (--n-fft/--hop-length/--n-mels) do not leak into this subcommand's help."""
    result = _run_cli(["voice-preset-validate", "--help"])
    assert result.returncode == 0, result.stderr
    assert "Voice preset JSON file" in result.stdout
    assert "Audio file path" not in result.stdout
    for leaked in ("--n-fft", "--hop-length", "--n-mels"):
        assert leaked not in result.stdout


def test_voice_preset_validate_normalizes_a_preset_file() -> None:
    """The command still validates a preset JSON file end-to-end after the
    positional argument was reworked to take a preset file."""
    preset = _run_cli(["voice-preset", "--preset", "neutralMonitor", "--json"])
    assert preset.returncode == 0, preset.stderr
    with tempfile.TemporaryDirectory() as tmpdir:
        preset_path = os.path.join(tmpdir, "preset.json")
        with open(preset_path, "w", encoding="utf-8") as fh:
            fh.write(preset.stdout)
        result = _run_cli(["voice-preset-validate", preset_path, "--json"])
        assert result.returncode == 0, result.stderr
        payload = json.loads(result.stdout)
        assert isinstance(payload, dict)


def test_voice_preset_validate_refuses_an_earlier_schema_version() -> None:
    """A current preset validates; the same document at an earlier schemaVersion is refused."""
    preset = _run_cli(["voice-preset", "--preset", "hardTune", "--json"])
    assert preset.returncode == 0, preset.stderr
    document = json.loads(preset.stdout)
    assert document["schemaVersion"] == 4
    earlier = {**document, "schemaVersion": 3}
    with tempfile.TemporaryDirectory() as tmpdir:
        outcomes = {}
        for name, content in (("current.json", document), ("earlier.json", earlier)):
            preset_path = os.path.join(tmpdir, name)
            with open(preset_path, "w", encoding="utf-8") as fh:
                json.dump(content, fh)
            outcomes[name] = _run_cli(["voice-preset-validate", preset_path, "--json"])
    assert outcomes["current.json"].returncode == 0, outcomes["current.json"].stderr
    refused = outcomes["earlier.json"]
    assert refused.returncode == 3
    report = json.loads(refused.stdout)
    assert report["ok"] is False
    assert report["error"] == (
        "schemaVersion must be 4, the version this release reads; "
        "the document was written for an older schema"
    )


def test_voice_preset_validate_accepts_native_preset_json_alias() -> None:
    """The native CLI's ``--preset-json`` spelling remains cross-CLI compatible."""
    preset = _run_cli(["voice-preset", "--preset", "neutralMonitor", "--json"])
    assert preset.returncode == 0, preset.stderr
    with tempfile.TemporaryDirectory() as tmpdir:
        preset_path = os.path.join(tmpdir, "preset.json")
        with open(preset_path, "w", encoding="utf-8") as fh:
            fh.write(preset.stdout)
        result = _run_cli(["voice-preset-validate", "--preset-json", preset_path, "--json"])
        assert result.returncode == 0, result.stderr
        payload = json.loads(result.stdout)
        assert set(payload) == {"ok", "normalized_json"}
        assert payload["ok"] is True
        assert isinstance(payload["normalized_json"], str)


def test_voice_preset_validate_rejects_an_invalid_preset_file() -> None:
    """Validation failure is a CI-visible invalid-format exit, not success."""
    with tempfile.TemporaryDirectory() as tmpdir:
        preset_path = os.path.join(tmpdir, "invalid-preset.json")
        with open(preset_path, "w", encoding="utf-8") as fh:
            fh.write('{"not": "a voice changer preset"}')
        result = _run_cli(["voice-preset-validate", preset_path, "--json"])
        assert result.returncode == 3, result.stderr
        payload = json.loads(result.stdout)
        assert set(payload) == {"ok", "error"}
        assert payload["ok"] is False
        assert isinstance(payload["error"], str) and payload["error"]


def test_synthesize_rir_reports_every_warning_and_keeps_the_tail_headroom() -> None:
    """A --max-sec below the direct-sound arrival raises three warnings at once.

    They are warnings on a successful call, so discarding them made a truncated RIR
    indistinguishable from a complete one under a green exit. All three have to
    reach the caller, which also means the C ABI cannot publish only the first.
    """
    with tempfile.TemporaryDirectory() as tmpdir:
        out_path = os.path.join(tmpdir, "rir.wav")
        result = _run_cli(
            [
                "synthesize-rir",
                "--output",
                out_path,
                "--max-sec",
                "0.005",
                "--sample-rate",
                "22050",
                "--json",
            ]
        )
        assert result.returncode == 0, result.stderr
        for code in (
            "acoustic.rir_length_clamped",
            "acoustic.rir_length_floored",
            "acoustic.no_late_tail",
        ):
            assert code in result.stderr

        # The diagnostics go to stderr, so the JSON document on stdout stays
        # exactly the payload both CLIs publish.
        payload = json.loads(result.stdout)
        assert set(payload) == {"output", "output_gain_db", "samples", "sample_rate"}

        # A RIR carries its physical 1/(4*pi*d) attenuation, so its peak sits far
        # below full scale; 16-bit PCM spends roughly 36 dB of the headroom the
        # tail needs, and half the reported samples came back exactly zero.
        with wave.open(out_path, "rb") as handle:
            assert handle.getsampwidth() == 3

        # A request the synthesizer can satisfy in full stays silent, so a
        # warning line is evidence about that run rather than boilerplate.
        complete_path = os.path.join(tmpdir, "complete.wav")
        complete = _run_cli(
            [
                "synthesize-rir",
                "--output",
                complete_path,
                "--max-sec",
                "2",
                "--sample-rate",
                "22050",
                "--json",
            ]
        )
        assert complete.returncode == 0, complete.stderr
        assert "warning:" not in complete.stderr
        with wave.open(complete_path, "rb") as handle:
            assert handle.getsampwidth() == 3
