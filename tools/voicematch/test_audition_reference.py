"""The audition page's reference must be the capture policy aims a voice at.

`make_audition.py` used to move a different, playable capture to the front of
a voice whenever the one `policy.json` aims it at could render no reference —
the standard kit's page played the sampled library's kit while the fit and the
gates were reading the module. These guard the fix: no reordering happens, and
a module capture's reference is played at the FONT's own address.

    uv run --locked --project bindings/python \\
        python -m pytest tools/voicematch/test_audition_reference.py -q
"""

from __future__ import annotations

import json
import sys
from pathlib import Path
from types import SimpleNamespace

import numpy as np
import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import bank
import make_audition
from render_model import RenderedAudio
from smf import Note
from test_smf import events


def _evidence(request_id=None) -> dict:
    """What a model render reports from a library that wrote no path record."""
    return {
        "request_id": request_id,
        "build_id": None,
        "path": None,
        "complete": False,
        "status": "unknown",
        "reason": "library wrote no path record (not a tuning build?)",
    }


def _fake_identities(timbres) -> dict:
    return {
        t["id"]: {
            "request": {"method": "au", "method_version": 1, "sample_rate": 48000, "frames": 64},
            "request_id": f"req-{t['id']}",
            "source_id": f"src-{t['id']}",
            "origin": "archive",
            "status": "verified",
            "reason": None,
        }
        for t in timbres
    }


def _args(**overrides) -> SimpleNamespace:
    base = {
        "preset": "",
        "config": "",
        "program": None,
        "programs": "",
        "kits": "",
        "banks": "",
        "lib": "",
    }
    base.update(overrides)
    return SimpleNamespace(**base)


def test_resolve_voices_does_not_reorder_or_wrap_the_bank(monkeypatch):
    """Whatever `bank.voices` returns is exactly what a run presents.

    A capture that could render no reference used to be swapped for a
    different layer's capture entirely (`playable_first`); this guards against
    that reappearing under a new name.
    """
    sentinel = [object(), object()]
    monkeypatch.setattr(make_audition, "voices", lambda *a, **k: sentinel)
    assert make_audition.resolve_voices(_args(programs="all")) is sentinel


@pytest.mark.parametrize(
    "take_set,expected",
    [(None, "sustained"), ("plucked", "plucked")],
    ids=["default", "plucked-overrides-capture"],
)
def test_cli_take_set_is_reflected_in_render_manifest_and_index(
    monkeypatch, tmp_path, take_set, expected
):
    out = tmp_path / "pages"
    rendered = []

    def fake_render_set(voice, path, *_):
        rendered.append(voice)
        path.mkdir(parents=True)
        (path / "manifest.json").write_text(json.dumps({"voice": voice.describe()}))
        return 1

    monkeypatch.setattr(make_audition, "load_catalogue", lambda lib: None)
    monkeypatch.setattr(make_audition, "render_set", fake_render_set)
    argv = ["make_audition.py", "--program", "40", "--out", str(out)]
    if take_set is not None:
        argv.extend(["--take-set", take_set])
    monkeypatch.setattr(sys, "argv", argv)

    assert make_audition.main() == 0
    assert len(rendered) == 1
    voice = rendered[0]
    assert voice.capture is not None and voice.capture.take_set == "sustained"
    assert voice.take_set == expected
    assert voice.describe()["take_set"] == expected
    assert voice.slug == bank.Voice(program=40, captures=voice.captures).slug

    manifest = json.loads((out / voice.slug / "manifest.json").read_text())
    index = json.loads(bank.index_path(out).read_text())
    entry = next(item for item in index if item["slug"] == voice.slug)
    assert manifest["voice"]["take_set"] == entry["take_set"] == expected


def test_cli_rejects_a_take_set_that_mismatches_a_mixed_selection_before_output(
    monkeypatch, tmp_path, capsys
):
    out = tmp_path / "pages"
    monkeypatch.setattr(make_audition, "load_catalogue", lambda lib: None)
    monkeypatch.setattr(
        make_audition,
        "render_set",
        lambda *args, **kwargs: pytest.fail("render started before full selection validation"),
    )
    monkeypatch.setattr(
        sys,
        "argv",
        [
            "make_audition.py",
            "--programs",
            "0",
            "--kits",
            "0",
            "--take-set",
            "plucked",
            "--out",
            str(out),
        ],
    )

    assert make_audition.main() == 2
    assert not out.exists()
    assert "selected voice classification" in capsys.readouterr().err


def test_a_voice_with_no_selected_takes_does_not_add_false_index_coverage(monkeypatch, tmp_path):
    out = tmp_path / "pages"
    bank.write_index(out, [bank.Voice(program=40)])
    monkeypatch.setattr(make_audition, "load_catalogue", lambda lib: None)
    monkeypatch.setattr(
        sys,
        "argv",
        [
            "make_audition.py",
            "--program",
            "41",
            "--only",
            "not-a-take-id",
            "--out",
            str(out),
        ],
    )

    assert make_audition.main() == 0
    entries = json.loads(bank.index_path(out).read_text())
    assert [entry["program"] for entry in entries] == [40]


def test_every_bank_voice_gets_the_capture_policy_aims_it_at(monkeypatch):
    """Voice.capture, as a real run resolves it, is `capture_for`'s own answer.

    Catalogue lookup is disabled so the comparison does not depend on whether
    a `-DBUILD_TUNING=ON` library happens to be on disk where the test runs.
    Holds with `comparison_captures` in play too, on any voice that has one:
    offering the other captures beside the reference must never move which
    one the reference itself is.
    """
    monkeypatch.setattr(make_audition, "load_catalogue", lambda lib: None)
    kits = ",".join(str(k) for k in sorted(bank.KIT_NAMES))
    voices = make_audition.resolve_voices(_args(programs="all", kits=kits))
    pool = bank.captures()
    for voice in voices:
        expected = bank.capture_for(voice.program, voice.bank, kit=voice.kit, pool=pool)
        # `==` rather than `is`: `bank.voices` re-reads `capture/` for its own
        # pool, so an equal `Capture` from a second read is a distinct object.
        assert voice.capture == expected, voice.slug
        comparisons = make_audition.comparison_captures(voice)
        assert all(c != voice.capture for c in comparisons), voice.slug


def test_the_standard_kit_gets_the_library_kit_as_its_only_comparison():
    """The kit's three module grids are one set of recordings split by decay
    window for gating, not three things to hear -- only the sampled library
    kit, which the page used to substitute in as the reference outright
    (`bf04145c`), is a genuinely different capture to offer beside it."""
    pool = bank.captures()
    voice = bank.Voice(
        program=0, kit=True, captures=tuple(bank.captures_for(0, kit=True, pool=pool))
    )
    assert voice.capture.id == "drums_module"
    assert [c.id for c in make_audition.comparison_captures(voice)] == ["drums"]


def test_electric_grand_gets_the_library_capture_as_its_only_comparison():
    pool = bank.captures()
    voice = bank.Voice(program=2, captures=tuple(bank.captures_for(2, 0, pool=pool)))
    assert voice.capture.id == "electric_grand_module"
    assert [c.id for c in make_audition.comparison_captures(voice)] == ["electric_grand"]


def test_build_sources_gives_a_comparison_its_own_role_and_keeps_one_reference():
    """A module-aimed voice with a library capture gets a `comparison` source
    and still exactly one `reference` capture: the policy's own."""
    module_cap = bank.load_capture(bank.CAPTURE_DIR / "drums_module.json")
    library_cap = bank.load_capture(bank.CAPTURE_DIR / "drums.json")
    voice = bank.Voice(program=0, kit=True, captures=(module_cap, library_cap))
    timbres = list(module_cap.timbres)
    comparisons = [(library_cap, list(library_cap.timbres))]

    sources = make_audition.build_sources(voice, timbres, [], comparisons)
    roles = {k: v["role"] for k, v in sources.items()}

    assert [k for k, r in roles.items() if r == "reference"] == [module_cap.timbres[0]["id"]]
    assert sorted(k for k, r in roles.items() if r == "comparison") == sorted(
        t["id"] for t in library_cap.timbres
    )
    for t in library_cap.timbres:
        assert sources[t["id"]]["detail"].startswith("a modern recording of the same instrument")


def _fake_font(monkeypatch, tmp_path, *, bank: int, program: int, name: str = "KIT A"):
    """Wire `resolve_font` and `SoundFont` to answer one preset, without a real file."""

    class FakePreset:
        pass

    FakePreset.bank, FakePreset.program = bank, program

    class FakeFont:
        def __init__(self, path):
            self.path = path

        def __enter__(self):
            return self

        def __exit__(self, *exc):
            return False

        def find_by_name(self, want):
            assert want == name
            return FakePreset()

    font_path = tmp_path / "FONT.sf2"
    monkeypatch.setattr(
        make_audition, "resolve_font", lambda cfg, timbre: (font_path, timbre["preset"])
    )
    monkeypatch.setattr(make_audition, "SoundFont", FakeFont)
    return font_path


def _fake_render(monkeypatch):
    captured: dict = {}

    def fake(smf_bytes, total_seconds, sr, soundfont=None):
        captured["smf"], captured["soundfont"] = smf_bytes, soundfont
        captured["total"], captured["sr"] = total_seconds, sr
        return np.zeros((1, 2), dtype=np.float32)

    monkeypatch.setattr(make_audition, "render_oracle_fluidsynth", fake)
    return captured


def test_render_module_reference_addresses_a_percussion_preset_via_the_drum_channel(
    monkeypatch, tmp_path
):
    """A drum kit's presets sit at SF2 bank 128, which the drum channel alone reaches.

    Measured against the module's own drum file: channel 10 selects bank 128
    whatever the bank-select bytes say, and nothing sent on any other channel
    reaches it — so no bank-select is the right thing to send here, and the
    channel is doing the addressing instead. The level calibration is mocked
    out here — it is this file's own subject below — so this test stays about
    addressing alone.
    """
    font_path = _fake_font(monkeypatch, tmp_path, bank=128, program=3)
    captured = _fake_render(monkeypatch)
    monkeypatch.setattr(make_audition, "module_reference_gain", lambda *a, **k: 1.0)

    cfg = {"id": "drums_module", "_path": str(tmp_path / "drums_module.json")}
    timbre = {"id": "t0", "preset": "KIT A"}
    out = make_audition.render_module_reference(
        cfg, timbre, [Note(38, 100, 0.1, 0.2)], (), 9, 0.5, 1.5, 48000
    )

    assert out.shape == (1, 2)
    assert captured["soundfont"] == font_path
    assert (captured["total"], captured["sr"]) == (1.5, 48000)
    raw = [e for _, e in events(captured["smf"])]
    assert [e for e in raw if e[0] & 0xF0 == 0xC0] == [bytes([0xC9, 3])]
    bank_select = [e for e in raw if e[0] & 0xF0 == 0xB0 and e[1] in (0, 32)]
    assert not bank_select, "no bank-select on the drum channel"


def test_render_module_reference_sends_bank_select_for_a_nonzero_melodic_bank(
    monkeypatch, tmp_path
):
    """A bank under 128 is a plain Bank-Select-MSB, sent as any GS variation is.

    The level calibration is mocked out — it is this file's own subject below."""
    _fake_font(monkeypatch, tmp_path, bank=9, program=7, name="TONE X")
    captured = _fake_render(monkeypatch)
    monkeypatch.setattr(make_audition, "module_reference_gain", lambda *a, **k: 1.0)

    cfg = {"id": "electric_grand_module", "_path": str(tmp_path / "electric_grand_module.json")}
    timbre = {"id": "t0", "preset": "TONE X"}
    make_audition.render_module_reference(
        cfg, timbre, [Note(60, 100, 0.1, 1.0)], (), 0, 0.5, 2.0, 48000
    )

    raw = [e for _, e in events(captured["smf"])]
    assert bytes([0xB0, 0, 9]) in raw
    assert bytes([0xB0, 32, 0]) in raw
    assert [e for e in raw if e[0] & 0xF0 == 0xC0] == [bytes([0xC0, 7])]


def test_render_module_reference_refuses_a_percussion_bank_preset_off_the_drum_channel(
    monkeypatch, tmp_path
):
    """SF2 bank 128 is unreachable anywhere but channel 10, so addressing it
    elsewhere must fail rather than silently render whatever channel 0 has."""
    _fake_font(monkeypatch, tmp_path, bank=128, program=0)
    _fake_render(monkeypatch)

    cfg = {"_path": str(tmp_path / "drums_module.json")}
    timbre = {"id": "t0", "preset": "KIT A"}
    with pytest.raises(ValueError, match="percussion"):
        make_audition.render_module_reference(
            cfg, timbre, [Note(38, 100, 0.1, 0.2)], (), 0, 0.5, 1.5, 48000
        )


def test_render_module_reference_fails_loudly_on_an_unresolvable_font(monkeypatch, tmp_path):
    """A missing overlay or font is a `ValueError` from `resolve_font`, uncaught here.

    `render_take` is what turns this into `ReferenceUnavailable`; this function
    itself must not swallow it into a quiet skip.
    """
    monkeypatch.setattr(
        make_audition,
        "resolve_font",
        lambda cfg, timbre: (_ for _ in ()).throw(ValueError("no overlay")),
    )
    with pytest.raises(ValueError, match="no overlay"):
        make_audition.render_module_reference(
            {"_path": "x.json"}, {"id": "t0"}, [Note(60, 100, 0.0, 0.1)], (), 0, 0.1, 0.5, 48000
        )


def test_module_reference_gain_matches_the_reference_minus_a_measured_probe(monkeypatch):
    """`fluidsynth` puts a rendered note tens of dB under the raw sample the
    reference was extracted from; the gain must close exactly that gap, note
    by note, and take the MEDIAN across the take's own distinct notes.

    A third row (84) sits in the reference but is never played, so it must not
    enter the median — the gain is calibrated to what the take actually needs.
    """
    rows = {
        60: {"peak_dbfs": -6.0, "velocity": 100},
        72: {"peak_dbfs": -12.0, "velocity": 100},
        84: {"peak_dbfs": -40.0, "velocity": 100},
    }
    monkeypatch.setattr(make_audition, "_module_reference_rows", lambda *a, **k: rows)

    # Every probe peaks at -30 dBFS, so each note's delta is its `peak_dbfs` minus that.
    measured_peak = 10.0 ** (-30.0 / 20.0)
    monkeypatch.setattr(
        make_audition,
        "render_oracle_fluidsynth",
        lambda smf_bytes, total_seconds, sr, soundfont=None: np.full(
            (1, 2), measured_peak, dtype=np.float32
        ),
    )

    preset = SimpleNamespace(program=0, bank=0, name="STANDARD 1")
    notes = [Note(60, 110, 0.0, 0.4), Note(72, 90, 0.5, 0.4)]
    gain = make_audition.module_reference_gain(
        {"id": "drums_module", "gate_ms": 400},
        {"id": "t0"},
        Path("FONT.sf2"),
        preset,
        notes,
        9,
        0.5,
        44100,
    )
    expected = 10.0 ** (float(np.median([-6.0 - (-30.0), -12.0 - (-30.0)])) / 20.0)
    assert gain == pytest.approx(expected, rel=1e-6)


def test_module_reference_gain_raises_when_no_played_note_has_a_measured_row(monkeypatch):
    """A note the reference never measured anywhere is a refusal, not a guess."""
    monkeypatch.setattr(
        make_audition,
        "_module_reference_rows",
        lambda *a, **k: {60: {"peak_dbfs": -6.0, "velocity": 100}},
    )
    preset = SimpleNamespace(program=0, bank=0, name="STANDARD 1")
    with pytest.raises(ValueError, match="measured"):
        make_audition.module_reference_gain(
            {"id": "drums_module", "gate_ms": 400},
            {"id": "t0"},
            Path("FONT.sf2"),
            preset,
            [Note(61, 100, 0.0, 0.4)],
            9,
            0.5,
            44100,
        )


def test_render_module_reference_applies_the_calibration_gain(monkeypatch, tmp_path):
    """The gain `module_reference_gain` returns actually reaches the render."""
    _fake_font(monkeypatch, tmp_path, bank=0, program=0, name="STANDARD 1")
    monkeypatch.setattr(
        make_audition,
        "render_oracle_fluidsynth",
        lambda smf_bytes, total_seconds, sr, soundfont=None: np.full((1, 2), 0.1, dtype=np.float32),
    )
    monkeypatch.setattr(make_audition, "module_reference_gain", lambda *a, **k: 4.0)

    cfg = {"id": "drums_module", "_path": str(tmp_path / "drums_module.json")}
    timbre = {"id": "t0", "preset": "STANDARD 1"}
    out = make_audition.render_module_reference(
        cfg, timbre, [Note(41, 100, 0.1, 0.2)], (), 9, 0.5, 1.5, 48000
    )
    assert out == pytest.approx(np.full((1, 2), 0.4, dtype=np.float32))


def test_module_reference_rows_merges_across_sibling_module_captures(tmp_path):
    """The same font+preset measured on two different grids answers as one.

    The standard kit's own recordings are split this way for real
    (`drums_module`'s 17 keys, `drums_module_hit`'s 44) -- this is the same
    shape on a scratch pair of captures instead of the real bank.
    """
    capture_dir, reference_dir = tmp_path / "capture", tmp_path / "reference"
    capture_dir.mkdir()
    reference_dir.mkdir()
    font_path = tmp_path / "FONT.sf2"
    font_path.touch()

    def write_grid(cap_id: str, notes: list[int]) -> None:
        (capture_dir / f"{cap_id}.json").write_text(
            json.dumps(
                {"id": cap_id, "source_class": "module", "timbres": [{"id": "t0"}], "notes": notes}
            )
        )
        (capture_dir / f"{cap_id}.local.json").write_text(
            json.dumps(
                {
                    "soundfont_dir": str(tmp_path),
                    "sf2": "FONT.sf2",
                    "timbres": [{"id": "t0", "preset": "STANDARD 1"}],
                }
            )
        )
        (reference_dir / f"{cap_id}.json").write_text(
            json.dumps(
                {
                    "rows": [
                        {"timbre": "t0", "note": n, "velocity": 100, "peak_dbfs": -float(n)}
                        for n in notes
                    ]
                }
            )
        )

    write_grid("grid_a", [41, 45])
    write_grid("grid_b", [45, 49])

    rows = make_audition._module_reference_rows(
        font_path, "STANDARD 1", "t0", capture_dir=capture_dir, reference_dir=reference_dir
    )
    assert sorted(rows) == [41, 45, 49]


# --- reference classification drives the model side of a page -------------------


def _classified_voice(room=None, rig=None, *, dry=False, name="electric_guitar_di"):
    """A voice aimed at a real capture definition with its room/rig class overridden."""
    from dataclasses import replace

    cap = bank.load_capture(bank.CAPTURE_DIR / f"{name}.json")
    raw = {k: v for k, v in cap.raw.items() if k not in ("room", "rig")}
    if room is not None:
        raw["room"] = room
    if rig is not None:
        raw["rig"] = rig
    cap = replace(cap, raw=raw, dry=dry)
    return bank.Voice(program=cap.program, captures=(cap,))


def _render_take_stubbed(
    monkeypatch, tmp_path, voice, *, model_sends="auto", variants=(), bound=True, di_state=None
):
    """Run `render_take` with every render stubbed; returns (sends, variant calls, item).

    `sends` is the product score's; every score written and every model render
    are kept in `_render_take_stubbed.seen` for the tests that need them.
    """
    seen = {"sends": None, "scores": [], "variants": [], "models": []}

    def fake_smf(notes, **kw):
        seen["scores"].append(kw["sends"])
        if seen["sends"] is None:
            seen["sends"] = kw["sends"]
        return b"dry" if tuple(kw["sends"]) == (0, 0, 0) else b"wet"

    def fake_model(smf, seconds, sr, rig=True, preset="", request_id=None):
        seen["models"].append({"smf": smf, "rig": rig, "request_id": request_id})
        audio = np.full((64, 2), 0.1 if rig or not bound else 0.2, dtype=np.float32)
        return RenderedAudio(audio, _evidence(request_id))

    def fake_variant(smf, seconds, sr, overrides, lib="", rig=True, preset="", request_id=None):
        seen["variants"].append(
            {
                "overrides": overrides,
                "rig": rig,
                "preset": preset,
                "smf": smf,
                "request_id": request_id,
            }
        )
        return RenderedAudio(np.zeros((64, 2), dtype=np.float32), _evidence(request_id))

    _render_take_stubbed.seen = seen

    monkeypatch.setattr(make_audition, "write_smf", fake_smf)
    monkeypatch.setattr(make_audition, "render_model_rendered", fake_model)
    monkeypatch.setattr(make_audition, "render_variant_rendered", fake_variant)
    monkeypatch.setattr(make_audition, "render_reference_timbres", lambda *a, **k: ({}, {}, {}))
    take = SimpleNamespace(
        id="t",
        label="t",
        sub="",
        group="g",
        notes=[Note(60, 100, 0.0, 1.0)],
        tail_s=1.0,
        cc_events=(),
        channel=0,
        duration=lambda: 2.0,
    )
    args = _args(model_sends=model_sends, archive_references="")
    timbres = list(voice.capture.timbres)
    item = make_audition.render_take(
        take, voice, timbres, tmp_path, args, list(variants), None, (), di_state
    )
    return seen["sends"], seen["variants"], item


def test_auto_sends_follow_the_room_class_not_the_hosts_dry_flag(monkeypatch, tmp_path):
    none, _, _ = _render_take_stubbed(monkeypatch, tmp_path, _classified_voice("none", "none"))
    present, _, _ = _render_take_stubbed(monkeypatch, tmp_path, _classified_voice("present"))
    unset, _, _ = _render_take_stubbed(monkeypatch, tmp_path, _classified_voice())
    assert none == (0, 0, 0)
    assert present == (None, None, None)
    assert unset == (0, 0, 0)


def test_explicit_model_sends_beats_the_room_class(monkeypatch, tmp_path):
    voice = _classified_voice("none", "none")
    gs, _, _ = _render_take_stubbed(monkeypatch, tmp_path, voice, model_sends="gs")
    dry, _, _ = _render_take_stubbed(
        monkeypatch, tmp_path, _classified_voice("present"), model_sends="dry"
    )
    assert gs == (None, None, None)
    assert dry == (0, 0, 0)


def test_reference_note_is_generated_from_room_class_and_decision():
    timbres = [{"id": "x"}]
    none = make_audition.reference_note(_classified_voice("none", "none"), timbres)
    assert "carries no room" in none and "zeroed" in none
    assert "room of its own" not in none and "room included" not in none
    unset = make_audition.reference_note(_classified_voice(), timbres)
    assert "room is unclassified" in unset and "zeroed" in unset
    present = make_audition.reference_note(_classified_voice("present"), timbres)
    assert "room of its own" in present and "GS power-on" in present
    forced = make_audition.reference_note(_classified_voice("none", "none"), timbres, "gs")
    assert "carries no room" in forced and "GS power-on" in forced and "--model-sends" in forced


def test_candidates_receive_the_same_preset_as_the_baseline(monkeypatch, tmp_path):
    from dataclasses import replace

    voice = replace(_classified_voice("none", "baked"), preset="SomePreset")
    variants = [make_audition.Variant("v", "a=1")]
    _, calls, _ = _render_take_stubbed(monkeypatch, tmp_path, voice, variants=variants)
    assert calls and all(c["preset"] == "SomePreset" for c in calls)


def test_variant_worker_keeps_the_native_channel_layout():
    assert "mean(axis" not in make_audition._VARIANT_WORKER


def test_digest_treats_mono_and_stereo_of_one_signal_as_equal():
    mono = np.linspace(-1, 1, 32, dtype=np.float32)
    assert make_audition.digest(mono) == make_audition.digest(np.stack([mono, mono], axis=1))


def test_di_reference_makes_the_direct_render_primary(monkeypatch, tmp_path):
    voice = _classified_voice("none", "none")
    variants = [make_audition.Variant("v", "a=1")]
    _, _, item = _render_take_stubbed(monkeypatch, tmp_path, voice, variants=variants)
    assert "model-di" in item["tracks"]
    sources = make_audition.build_sources(voice, list(voice.capture.timbres), variants, [], di=True)
    keys = list(sources)
    assert sources["model-di"]["block"] == "primary" and sources["v-di"]["block"] == "primary"
    assert sources["model"]["block"] == "secondary" and sources["v"]["block"] == "secondary"
    assert keys.index("model-di") < keys.index("model")
    text = sources["model-di"]["detail"] + make_audition.reference_note(
        voice, list(voice.capture.timbres)
    )
    assert "amplifier" not in text.replace("no amplifier", "").replace("amplifier in it", "")
    assert "module's samples" not in text and "room included" not in text


def test_baked_and_unclassified_references_keep_the_rigged_model_primary():
    for rig in ("baked", None):
        voice = _classified_voice("none", rig)
        sources = make_audition.build_sources(voice, list(voice.capture.timbres), [], [], di=True)
        assert "block" not in sources["model"] and "block" not in sources["model-di"]
        assert next(iter(sources)) == "model"


def test_manifest_voice_carries_the_capture_rig_class(monkeypatch, tmp_path):
    def run(voice):
        take = SimpleNamespace(id="t", duration=lambda: 1.0)
        request = make_audition.RenderRequest(program=voice.program, seconds=1.0)
        item = {
            "id": "t",
            "tracks": {"model": "t/model.wav"},
            "_digests": set(),
            "_requests": {"product": request, "instrument": request},
        }
        monkeypatch.setattr(make_audition, "build_takes", lambda *a, **k: [take])
        monkeypatch.setattr(make_audition, "render_take", lambda *a, **k: dict(item))
        out = tmp_path / voice.slug
        args = _args(
            model_only=False,
            wanted_timbres=(),
            no_comparisons=True,
            no_music=True,
            only_takes=(),
            reference_from="",
            title="",
            note="",
            probe=False,
            model_sends="auto",
        )
        make_audition.render_set(voice, out, args, {}, [])
        return json.loads((out / "manifest.json").read_text())

    assert run(_classified_voice("none", "none"))["voice"]["rig"] == "none"
    assert run(_classified_voice("none", "baked"))["voice"]["rig"] == "baked"
    assert run(_classified_voice())["voice"]["rig"] == "unclassified"
    assert run(bank.Voice(program=0, captures=()))["voice"]["rig"] is None


# --- scope and the two comparisons -------------------------------------------------


def test_sources_carry_scope_and_no_signal_path():
    voice = _classified_voice("none", "none")
    variants = [make_audition.Variant("v", "a=1")]
    sources = make_audition.build_sources(voice, list(voice.capture.timbres), variants, [], di=True)
    assert sources["model"]["scope"] == "product" and sources["v"]["scope"] == "product"
    assert sources["model-di"]["scope"] == "instrument" and sources["v-di"]["scope"] == "instrument"
    for t in voice.capture.timbres:
        assert "scope" not in sources[t["id"]]
    assert not any("path" in src for src in sources.values())


def test_instrument_request_refuses_gs_sends():
    product = make_audition.RenderRequest(program=27, seconds=1.0, smf=b"wet", sends=(None,) * 3)
    got = make_audition.instrument_request(product, b"dry")
    assert (got.rig, got.sends, got.smf) == (False, (0, 0, 0), b"dry")
    with pytest.raises(ValueError, match="zero"):
        make_audition.instrument_request(product, b"dry", sends=(None, None, None))


def test_instrument_side_renders_dry_whatever_model_sends_says(monkeypatch, tmp_path):
    voice = _classified_voice("none", "none")
    variants = [make_audition.Variant("v", "a=1")]
    _, calls, item = _render_take_stubbed(
        monkeypatch, tmp_path, voice, model_sends="gs", variants=variants
    )
    seen = _render_take_stubbed.seen
    assert seen["sends"] == (None, None, None)
    assert (0, 0, 0) in seen["scores"]
    requests = item["_requests"]
    assert requests["product"].sends == (None, None, None) and requests["product"].rig
    assert requests["instrument"].sends == (0, 0, 0) and not requests["instrument"].rig
    # The rig-cleared renders that reach the page come from the dry score only.
    direct = [m for m in seen["models"] if not m["rig"]]
    assert direct and direct[-1]["smf"] == b"dry"
    assert [c["smf"] for c in calls if not c["rig"]] == [b"dry"]
    assert "model-di" in item["tracks"] and "v-di" in item["tracks"]


def _render_set_stubbed(monkeypatch, tmp_path, voice, *, bound, model_sends="auto"):
    """`render_set` over one take with every render stubbed; returns the manifest."""

    def fake_smf(notes, **kw):
        return b"dry" if tuple(kw["sends"]) == (0, 0, 0) else b"wet"

    def fake_model(smf, seconds, sr, rig=True, preset="", request_id=None):
        audio = np.full((64, 2), 0.1 if rig or not bound else 0.2, dtype=np.float32)
        return RenderedAudio(audio, _evidence(request_id))

    def fake_refs(cfg, timbres, *a, **k):
        audio = {t["id"]: np.zeros((64, 2), dtype=np.float32) for t in timbres}
        return audio, {}, _fake_identities(timbres)

    take = SimpleNamespace(
        id="t",
        label="t",
        sub="",
        group="g",
        notes=[Note(60, 100, 0.0, 1.0)],
        tail_s=1.0,
        cc_events=(),
        channel=0,
        duration=lambda: 2.0,
    )
    monkeypatch.setattr(make_audition, "build_takes", lambda *a, **k: [take])
    monkeypatch.setattr(make_audition, "write_smf", fake_smf)
    monkeypatch.setattr(make_audition, "render_model_rendered", fake_model)
    monkeypatch.setattr(make_audition, "render_reference_timbres", fake_refs)
    args = _args(
        model_only=False,
        wanted_timbres=(),
        no_comparisons=True,
        no_music=True,
        only_takes=(),
        reference_from="",
        archive_references="",
        title="",
        note="",
        probe=False,
        model_sends=model_sends,
    )
    out = tmp_path / voice.slug
    make_audition.render_set(voice, out, args, {}, [])
    return json.loads((out / "manifest.json").read_text())


def _capture_voice(name):
    cap = bank.load_capture(bank.CAPTURE_DIR / f"{name}.json")
    return bank.Voice(program=cap.program, captures=(cap,))


def _by_id(manifest):
    return {c["id"]: c for c in manifest["comparisons"]}


def test_p027_compares_the_di_and_leaves_the_product_unavailable(monkeypatch, tmp_path):
    voice = _capture_voice("electric_guitar_di")
    manifest = _render_set_stubbed(monkeypatch, tmp_path, voice, bound=True)
    got = _by_id(manifest)
    assert [c["id"] for c in manifest["comparisons"]] == ["instrument_di", "gm_gs_product"]
    di_refs = [t["id"] for t in voice.capture.timbres]
    di = got["instrument_di"]
    assert (di["scope"], di["status"], di["may_sign_off"]) == ("instrument", "matched", True)
    assert di["model_sources"] == ["model-di"] and di["oracle_sources"] == di_refs
    product = got["gm_gs_product"]
    assert (product["scope"], product["status"]) == ("product", "unavailable")
    # Never filled with the direct-input reference.
    assert product["oracle_sources"] == [] and product["model_sources"] == ["model"]
    assert manifest["sources"]["model"]["scope"] == "product"
    assert manifest["sources"]["model-di"]["scope"] == "instrument"


def test_p029_compares_the_product_and_has_no_instrument_reference(monkeypatch, tmp_path):
    voice = _capture_voice("overdriven_guitar")
    got = _by_id(_render_set_stubbed(monkeypatch, tmp_path, voice, bound=True))
    assert got["instrument_di"]["status"] == "unavailable"
    assert got["instrument_di"]["oracle_sources"] == []
    product = got["gm_gs_product"]
    assert product["status"] == "matched" and product["model_sources"] == ["model"]
    assert product["oracle_sources"] == [t["id"] for t in voice.capture.timbres]


def test_p033_answers_both_comparisons_from_one_unrigged_capture(monkeypatch, tmp_path):
    voice = _capture_voice("bass_fingered")
    manifest = _render_set_stubbed(monkeypatch, tmp_path, voice, bound=False)
    got = _by_id(manifest)
    refs = [t["id"] for t in voice.capture.timbres]
    for cid in ("instrument_di", "gm_gs_product"):
        assert got[cid]["status"] == "matched", got[cid]
        assert got[cid]["oracle_sources"] == refs
    # No rig is bound, so the dry product render IS the rig-cleared one.
    assert got["instrument_di"]["model_sources"] == ["model"]
    assert "model-di" not in manifest["sources"]


def test_a_derived_product_reference_is_never_the_di_capture_of_a_rigged_voice(
    monkeypatch, tmp_path
):
    resolve = make_audition.policy.references_by_scope
    rigged = resolve({}, 27, capture="di", capture_direct=True, product_rig=True)
    assert rigged == {"instrument_di": "di", "gm_gs_product": None}
    unknown = resolve({}, 27, capture="di", capture_direct=True, product_rig=None)
    assert unknown["gm_gs_product"] is None
    bare = resolve({}, 33, capture="di", capture_direct=True, product_rig=False)
    assert bare == {"instrument_di": "di", "gm_gs_product": "di"}
    baked = resolve({}, 29, capture="amp", capture_direct=False, product_rig=True)
    assert baked == {"instrument_di": None, "gm_gs_product": "amp"}
    # Rendered with no policy at all, p027 still shows no product oracle.
    monkeypatch.setattr(make_audition.policy, "load", lambda path=None: {})
    got = _by_id(
        _render_set_stubbed(monkeypatch, tmp_path, _capture_voice("electric_guitar_di"), bound=True)
    )
    assert got["gm_gs_product"]["status"] == "unavailable"
    assert got["gm_gs_product"]["oracle_sources"] == []


def test_policy_entries_are_keyed_by_program_and_variation_bank():
    resolve = make_audition.policy.references_by_scope
    table = {"references_by_scope": {"27": {"instrument_di": "a"}, "27:8": {"gm_gs_product": "b"}}}
    assert resolve(table, 27) == {"instrument_di": "a", "gm_gs_product": None}
    assert resolve(table, 27, bank=8) == {"instrument_di": None, "gm_gs_product": "b"}
    # A kit shares the number space and never takes a melodic entry.
    assert resolve(table, 27, kit=True, capture="k") == {
        "instrument_di": None,
        "gm_gs_product": "k",
    }
    shipped = make_audition.policy.load()["references_by_scope"]
    assert shipped["27"] == {"instrument_di": "electric_guitar_di", "gm_gs_product": None}
    assert shipped["33"] == {"instrument_di": "bass_fingered", "gm_gs_product": "bass_fingered"}


# --- archive v2: adopt a stored reference only for the same request and source ------


_DEFAULT_NOTES = (Note(40, 100, 0.0, 0.5),)


def _reference_run(
    monkeypatch,
    tmp_path,
    archive,
    *,
    notes=_DEFAULT_NOTES,
    cc=(),
    tail=1.0,
    keyswitch=0,
    state=b"amp engaged",
    params=(),
    sr=48000,
    label="Direct",
):
    """One take's reference through `render_reference_timbres`, archiving what it rendered.

    Returns whether the plugin was asked to render, and the take's reference audio.
    A `state` of None is a saved state that is not on this machine.
    """
    from au_oracle import AuSource

    rendered = []
    state_file = tmp_path / "state.aupreset"
    if state is None:
        state_file.unlink(missing_ok=True)
    else:
        state_file.write_bytes(state)
    monkeypatch.setattr(make_audition, "SR", sr)

    def fake_source_for(raw, timbre, *, tail, sample_rate):
        return AuSource(
            plugin=raw["plugin"],
            state=str(state_file),
            params=params,
            tail=tail,
            sample_rate=sample_rate,
            keyswitch=keyswitch,
            keyswitch_lead_ms=50 if keyswitch else 0,
        )

    def fake_au(smf, total, rate, *, source):
        rendered.append(smf)
        return np.full((round(total * rate), 2), 0.25, dtype=np.float32)

    monkeypatch.setattr(make_audition, "source_for", fake_source_for)
    monkeypatch.setattr(make_audition, "render_oracle_au", fake_au)
    notes = list(notes)
    take = SimpleNamespace(id="t", notes=notes, cc_events=tuple(cc), tail_s=tail)
    smf = make_audition.write_smf(
        notes, program=27, bank=0, end_pad=tail, cc_events=tuple(cc), channel=0
    )
    cfg = SimpleNamespace(
        id="cap",
        source_class="library",
        raw={"id": "cap", "plugin": "aumu abcd efgh", "rig": "none", "room": "none"},
    )
    timbres = [{"id": "di", "label": label}]
    renders, fresh, identities = make_audition.render_reference_timbres(
        cfg, timbres, take, 0, 0.5 + tail, smf, 27, 0, None, archive
    )
    if fresh:
        make_audition.archive_references(archive, cfg.id, take.id, fresh, identities)
    _reference_run.identities = identities
    return bool(rendered), renders.get("di")


@pytest.fixture
def stored(monkeypatch, tmp_path):
    """An archive already holding the default take, rendered once."""
    archive = tmp_path / "archive"
    did_render, _ = _reference_run(monkeypatch, tmp_path, archive)
    assert did_render
    return archive


def test_an_identical_request_and_source_adopts_the_stored_render(monkeypatch, tmp_path, stored):
    did_render, audio = _reference_run(monkeypatch, tmp_path, stored)
    assert not did_render
    # Back at the plugin's level: the archive's own gain is divided out.
    assert audio == pytest.approx(np.full_like(audio, 0.25), abs=1e-6)


def test_a_caption_change_still_adopts_the_stored_render(monkeypatch, tmp_path, stored):
    did_render, _ = _reference_run(monkeypatch, tmp_path, stored, label="Renamed timbre")
    assert not did_render


@pytest.mark.parametrize(
    "change",
    [
        {"state": b"amp bypassed"},
        {"params": ("Amp On/Off=0",)},
        {"keyswitch": 24},
        {"notes": (Note(41, 100, 0.0, 0.5),)},
        {"cc": ((0.1, 64, 127),)},
        {"tail": 2.0},
        {"sr": 44100},
    ],
    ids=["amp-state", "amp-bypass", "keyswitch", "note", "cc", "tail", "rate"],
)
def test_any_change_to_the_request_or_source_renders_afresh(monkeypatch, tmp_path, stored, change):
    did_render, _ = _reference_run(monkeypatch, tmp_path, stored, **change)
    assert did_render


def test_a_changed_archived_wav_is_not_adopted(monkeypatch, tmp_path, stored):
    index = json.loads((stored / make_audition.ARCHIVE_INDEX).read_text())
    rel = index["takes"]["cap"]["t"][0]["timbres"]["di"]["path"]
    wav = stored / rel
    wav.write_bytes(wav.read_bytes()[:-6] + b"\x00" * 6)
    did_render, _ = _reference_run(monkeypatch, tmp_path, stored)
    assert did_render


def test_a_v1_archive_entry_is_never_adopted(monkeypatch, tmp_path, capsys):
    archive = tmp_path / "archive"
    (archive / "cap" / "t").mkdir(parents=True)
    make_audition.write_wav(
        archive / "cap" / "t" / "di.wav", np.full((72000, 2), 0.25), 48000, bits=24
    )
    (archive / "index.json").write_text(
        json.dumps({"cap": {"t": {"gain_db": 0.0, "timbres": ["di"]}}})
    )
    did_render, _ = _reference_run(monkeypatch, tmp_path, archive)
    assert did_render
    assert "v1 archive" in capsys.readouterr().err


def test_archiving_again_never_overwrites_a_stored_generation(monkeypatch, tmp_path, stored):
    index = json.loads((stored / make_audition.ARCHIVE_INDEX).read_text())
    first = stored / index["takes"]["cap"]["t"][0]["timbres"]["di"]["path"]
    before = first.read_bytes()
    _reference_run(monkeypatch, tmp_path, stored, state=b"another state")
    entries = json.loads((stored / make_audition.ARCHIVE_INDEX).read_text())["takes"]["cap"]["t"]
    assert len(entries) == 2
    assert first.read_bytes() == before
    assert entries[0]["timbres"]["di"]["path"] != entries[1]["timbres"]["di"]["path"]


# --- manifest v2 and the generation it is written as --------------------------------


def test_manifest_v2_carries_evidence_for_every_version_of_every_take(monkeypatch, tmp_path):
    from render_evidence import file_digest

    voice = _capture_voice("electric_guitar_di")
    manifest = _render_set_stubbed(monkeypatch, tmp_path, voice, bound=True)
    out = tmp_path / voice.slug

    assert manifest["schema_version"] == 2 and manifest["set_generation"]
    for item in manifest["items"]:
        assert set(item["evidence"]) == set(item["tracks"])
        for key, ev in item["evidence"].items():
            assert ev["asset_id"] == file_digest(out / item["tracks"][key]), key
            if manifest["sources"][key]["role"] == "model":
                assert ev["source_id"] is None and ev["status"] == "unknown"
                assert ev["request_id"]
            else:
                assert ev["source_id"] == f"src-{key}" and ev["request_id"] == f"req-{key}"
    # The requests are the boundary's: the product keeps its rig, the direct one clears it.
    model_req = manifest["items"][0]["evidence"]["model"]["request_id"]
    di_req = manifest["items"][0]["evidence"]["model-di"]["request_id"]
    assert model_req != di_req
    # The scored part and sends travel with a model render; the direct one is always dry.
    first = manifest["items"][0]["evidence"]
    assert first["model-di"]["sends"] == [0, 0, 0]
    assert first["model"]["channel"] == first["model-di"]["channel"]
    assert "sends" not in next(e for k, e in first.items() if k not in ("model", "model-di"))


def test_a_new_generation_leaves_the_previous_one_intact(monkeypatch, tmp_path):
    from render_evidence import file_digest

    voice = _capture_voice("electric_guitar_di")
    out = tmp_path / voice.slug
    first = _render_set_stubbed(monkeypatch, tmp_path, voice, bound=True)
    held = {
        rel: file_digest(out / rel) for item in first["items"] for rel in item["tracks"].values()
    }

    second = _render_set_stubbed(monkeypatch, tmp_path, voice, bound=False)

    assert second["set_generation"] != first["set_generation"]
    assert {rel: file_digest(out / rel) for rel in held} == held
    assert not set(held) & {rel for i in second["items"] for rel in i["tracks"].values()}
    # The same render again is the same generation, published once.
    third = _render_set_stubbed(monkeypatch, tmp_path, voice, bound=False)
    assert third["set_generation"] == second["set_generation"]
    leftovers = [p for p in (out / "generations").iterdir() if p.name.startswith(".staging-")]
    assert not leftovers


def test_a_subprocess_render_returns_the_workers_evidence(monkeypatch):
    def fake_run(argv, **kw):
        smf, out, evidence_out = argv[3], argv[4], argv[5]
        assert Path(smf).read_bytes() == b"MThd" and argv[-1] == "req-1"
        np.save(out, np.ones((4, 2), dtype=np.float32))
        Path(evidence_out).write_text(json.dumps(_evidence("req-1")))
        return SimpleNamespace(returncode=0, stderr="")

    monkeypatch.setattr(make_audition.subprocess, "run", fake_run)
    rendered = make_audition.render_variant_rendered(
        b"MThd", 0.1, 48000, "a=1", rig=True, request_id="req-1"
    )
    assert rendered.audio.shape == (4, 2)
    assert rendered.evidence == _evidence("req-1")


# --- a source this machine cannot resolve --------------------------------------------


def test_an_unresolvable_source_reuses_the_stored_render_as_unverified(
    monkeypatch, tmp_path, stored
):
    index = json.loads((stored / make_audition.ARCHIVE_INDEX).read_text())
    stored_source = index["takes"]["cap"]["t"][0]["timbres"]["di"]["source_id"]

    did_render, audio = _reference_run(monkeypatch, tmp_path, stored, state=None)

    assert not did_render and audio is not None
    identity = _reference_run.identities["di"]
    assert identity["status"] == "unverified"
    assert identity["reason"] == "source identity could not be re-resolved here"
    assert identity["source_id"] == stored_source
    # What the sign-off side reads: the page's evidence for that version.
    evidence = make_audition.reference_evidence(_reference_run.identities)["di"]
    assert (evidence["status"], evidence["source_id"]) == ("unverified", stored_source)


def test_a_resolved_source_reports_a_verified_reference(monkeypatch, tmp_path, stored):
    _reference_run(monkeypatch, tmp_path, stored)
    assert _reference_run.identities["di"]["status"] == "verified"


def test_an_unresolvable_source_with_another_request_is_skipped_not_rendered(
    monkeypatch, tmp_path, stored, capsys
):
    did_render, audio = _reference_run(
        monkeypatch, tmp_path, stored, state=None, notes=(Note(41, 100, 0.0, 0.5),)
    )
    assert not did_render and audio is None
    assert "source identity unavailable" in capsys.readouterr().err


def test_an_unresolvable_source_is_not_matched_among_several_stored_sources(
    monkeypatch, tmp_path, stored
):
    _reference_run(monkeypatch, tmp_path, stored, state=b"a second amp state")
    did_render, audio = _reference_run(monkeypatch, tmp_path, stored, state=None)
    assert not did_render and audio is None


def test_an_unresolvable_source_never_adopts_a_v1_entry(monkeypatch, tmp_path, capsys):
    archive = tmp_path / "archive"
    (archive / "cap" / "t").mkdir(parents=True)
    make_audition.write_wav(
        archive / "cap" / "t" / "di.wav", np.full((72000, 2), 0.25), 48000, bits=24
    )
    (archive / "index.json").write_text(
        json.dumps({"cap": {"t": {"gain_db": 0.0, "timbres": ["di"]}}})
    )
    did_render, audio = _reference_run(monkeypatch, tmp_path, archive, state=None)
    assert not did_render and audio is None
    assert "v1 archive" in capsys.readouterr().err


def test_listening_wav_interleaves_transposed_stereo_at_shared_gain(tmp_path):
    from wavio import read_wav

    stereo = np.array([[0.25, 0, -0.6], [-0.2, 0.4, 0.1]], dtype=np.float32).T
    assert not stereo.flags.c_contiguous
    path = tmp_path / "take.wav"
    make_audition.write_take(path, stereo, 2.0)
    actual, sr = read_wav(path)
    assert sr == make_audition.SR
    np.testing.assert_allclose(actual, np.clip(stereo * 2, -1, 1), atol=2e-7, rtol=0)
