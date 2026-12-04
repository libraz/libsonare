"""SoundFont (SF2) binding tests: Project.load_sound_font / sound_font_manifest /
Project.bounce(sf2_instruments=...) and the realtime engine SF2 instrument entry."""

from __future__ import annotations

from pathlib import Path

import numpy as np
import pytest

import libsonare as ls
from libsonare import (
    Project,
    ProjectInstrument,
    ProjectSf2InstrumentBinding,
    RealtimeEngine,
    Sf2InstrumentConfig,
    Sf2ProgramStatus,
    SonareError,
    SonareValueError,
)
from libsonare._project_render import _ProjectRenderMixin, _sound_font_uri

# Canonical minimal GS test SoundFont (presets: "Piano 1" at (0,0),
# "Piano 2" at (0,1), "Standard Kit" at (128,0); program 2 uncovered).
_FIXTURE = Path(__file__).resolve().parents[3] / "tests" / "fixtures" / "sf2" / "minimal_gs.sf2"
_SF2_BYTES = _FIXTURE.read_bytes()


def _build_midi_only_project() -> Project:
    project = Project()
    project.set_sample_rate(48000)
    _midi = project.add_midi_clip(0.0, 4.0)
    track = _midi.track_id
    clip = _midi.clip_id
    project.set_track_midi_destination(track, 0)
    project.set_midi_events(
        clip,
        [
            ls.midi_note_on(0.0, 0, 0, 60, 100),
            ls.midi_note_off(2.0, 0, 0, 60, 0),
        ],
    )
    return project


def test_sound_font_uri_helper_names_its_argument_without_loading_the_library() -> None:
    assert _sound_font_uri(None) is None
    assert _sound_font_uri("memory://font") == b"memory://font"
    with pytest.raises(
        SonareValueError, match=r"sf2_instruments\[2\]\.sound_font_uri must not be empty"
    ):
        _sound_font_uri("", "sf2_instruments[2].sound_font_uri")
    with pytest.raises(TypeError, match=r"sf2_instruments\[2\]\.sound_font_uri must be a str"):
        _sound_font_uri(1, "sf2_instruments[2].sound_font_uri")  # type: ignore[arg-type]
    with pytest.raises(SonareValueError, match="must not contain NUL"):
        _sound_font_uri("memory://font\x00truncated")
    with pytest.raises(SonareValueError, match="must contain well-formed Unicode"):
        _sound_font_uri("\ud800")
    with pytest.raises(
        TypeError, match="Project.load_sound_font: data must be bytes, bytearray or memoryview"
    ):
        _ProjectRenderMixin.load_sound_font(object(), 1)  # type: ignore[arg-type]


@pytest.mark.parametrize(
    ("uri", "message"),
    [
        ("", "must not be empty"),
        ("memory://font\x00truncated", "must not contain NUL"),
        ("\ud800", "must contain well-formed Unicode"),
    ],
)
def test_project_sound_font_uri_fields_refuse_invalid_text(uri: str, message: str) -> None:
    project = Project()
    try:
        for operation in (
            lambda: project.load_sound_font(_SF2_BYTES, uri=uri),
            lambda: project.clear_sound_font(uri=uri),
            lambda: project.sound_font_preset_count(uri=uri),
            lambda: project.sound_font_manifest(uri=uri),
        ):
            with pytest.raises(SonareValueError, match=message):
                operation()
        with pytest.raises(
            SonareValueError,
            match=rf"sf2_instruments\[0\]\.sound_font_uri {message}",
        ):
            project.bounce(
                sf2_instruments=[
                    ProjectSf2InstrumentBinding(
                        instrument=Sf2InstrumentConfig(), sound_font_uri=uri
                    )
                ],
                total_frames=128,
            )
    finally:
        project.close()


def test_load_sound_font_counts_presets_and_clears() -> None:
    project = Project()
    try:
        assert project.sound_font_preset_count() == 0
        project.load_sound_font(_SF2_BYTES)
        assert project.sound_font_preset_count() == 3
        project.clear_sound_font()
        assert project.sound_font_preset_count() == 0
    finally:
        project.close()


def test_load_sound_font_rejects_malformed_bytes() -> None:
    project = Project()
    try:
        project.load_sound_font(_SF2_BYTES)
        with pytest.raises(SonareError):
            project.load_sound_font(b"not an sf2 file")
        # The previous SoundFont is kept after a failed load.
        assert project.sound_font_preset_count() == 3
        with pytest.raises(
            SonareValueError, match="^Project.load_sound_font: data must not be empty$"
        ):
            project.load_sound_font(b"")
        with (
            ls.RealtimeEngine(sample_rate=48000) as engine,
            pytest.raises(
                SonareValueError, match="^RealtimeEngine.load_sound_font: data must not be empty$"
            ),
        ):
            engine.load_sound_font(b"")
    finally:
        project.close()


def test_sound_font_manifest_reports_backends() -> None:
    project = _build_midi_only_project()
    try:
        # Without a SoundFont the played program is a synth fallback.
        manifest = project.sound_font_manifest()
        assert manifest == [
            Sf2ProgramStatus(channel=0, bank=0, program=0, backend="synth", preset_name="")
        ]
        project.load_sound_font(_SF2_BYTES)
        manifest = project.sound_font_manifest()
        assert manifest == [
            Sf2ProgramStatus(channel=0, bank=0, program=0, backend="sf2", preset_name="Piano 1")
        ]
    finally:
        project.close()


def test_project_sound_fonts_are_selected_by_uri_and_bounce_binding() -> None:
    project = _build_midi_only_project()
    uri = "memory://font/alternate"
    other_uri = "memory://font/other"
    try:
        assert project.sound_font_preset_count() == 0
        assert project.sound_font_preset_count(uri=uri) == 0
        project.load_sound_font(_SF2_BYTES, uri=uri)

        assert project.sound_font_preset_count() == 0
        assert project.sound_font_preset_count(uri=uri) == 3
        assert project.sound_font_manifest()[0].backend == "synth"
        assert project.sound_font_manifest(uri=uri)[0].backend == "sf2"

        fallback = project.bounce(
            sf2_instruments=[ProjectSf2InstrumentBinding(instrument=Sf2InstrumentConfig())],
            total_frames=4096,
        ).channels
        selected = project.bounce(
            sf2_instruments=[
                ProjectSf2InstrumentBinding(instrument=Sf2InstrumentConfig(), sound_font_uri=uri)
            ],
            total_frames=4096,
        ).channels
        assert fallback.shape == selected.shape == (2, 4096)
        assert not np.array_equal(fallback, selected)

        project.load_sound_font(_SF2_BYTES)
        project.load_sound_font(_SF2_BYTES, uri=other_uri)
        project.clear_sound_font(uri=uri)
        assert project.sound_font_preset_count(uri=uri) == 0
        assert project.sound_font_preset_count() == 3
        assert project.sound_font_preset_count(uri=other_uri) == 3
        assert project.sound_font_manifest()[0].backend == "sf2"
        assert project.sound_font_manifest(uri=uri)[0].backend == "synth"

        config = Sf2InstrumentConfig()
        project.set_destination_instrument(
            0, ProjectInstrument(kind="sf2", config=config, sound_font_uri=uri)
        )
        with pytest.raises(SonareError, match=uri) as refused:
            project.bounce(total_frames=4096)
        assert refused.value.code == ls.ErrorCode.INVALID_STATE
        assert refused.value.reason == "unresolvedSoundFont"
        override = project.bounce(
            sf2_instruments=[
                ProjectSf2InstrumentBinding(instrument=config, sound_font_uri=other_uri)
            ],
            total_frames=4096,
        ).channels
        np.testing.assert_allclose(override, selected, atol=1e-7, rtol=1e-6)
    finally:
        project.close()


def test_sf2_bounce_binding_requires_the_shared_sf2_config() -> None:
    project = _build_midi_only_project()
    try:
        persistent = ProjectInstrument(kind="sf2", config=Sf2InstrumentConfig())
        with pytest.raises(
            TypeError,
            match=r"sf2_instruments\[0\]\.instrument must be a Sf2InstrumentConfig",
        ):
            project.bounce(
                sf2_instruments=[
                    ProjectSf2InstrumentBinding(instrument=persistent)  # type: ignore[arg-type]
                ],
                total_frames=128,
            )
    finally:
        project.close()


def test_bounce_sf2_instruments_produce_deterministic_audio() -> None:
    project = _build_midi_only_project()
    try:
        # Without a loaded SoundFont the bounce still sounds: the built-in
        # synthesizer GM fallback is the data-free floor.
        fallback = project.bounce(
            sf2_instruments=[ProjectSf2InstrumentBinding(instrument=Sf2InstrumentConfig())],
            total_frames=4096,
            block_size=128,
            num_channels=2,
        ).channels
        assert float(np.max(np.abs(fallback))) > 0.01

        project.load_sound_font(_SF2_BYTES)
        audio = project.bounce(
            sf2_instruments=[ProjectSf2InstrumentBinding(instrument=Sf2InstrumentConfig(gain=1.0))],
            total_frames=4096,
            block_size=128,
            num_channels=2,
        ).channels
        assert audio.shape == (2, 4096)
        assert audio.dtype == np.float32
        assert float(np.max(np.abs(audio))) > 0.01

        again = project.bounce(
            sf2_instruments=[ProjectSf2InstrumentBinding(instrument=Sf2InstrumentConfig(gain=1.0))],
            total_frames=4096,
            block_size=128,
            num_channels=2,
        ).channels
        assert np.array_equal(audio, again)

        # Program 0 is a dedicated piano model. The opt-in bypasses the
        # loaded Piano 1 preset, while the default remains SF2-first.
        modeled = project.bounce(
            sf2_instruments=[
                ProjectSf2InstrumentBinding(
                    instrument=Sf2InstrumentConfig(gain=1.0, prefer_model_for_modeled_families=True)
                ),
            ],
            total_frames=4096,
            block_size=128,
            num_channels=2,
        ).channels
        assert float(np.max(np.abs(modeled))) > 0.01
        assert not np.array_equal(modeled, audio)

        # An empty bindings list is the plain bounce, which renders silence.
        silent = project.bounce(
            sf2_instruments=[],
            total_frames=2048,
            block_size=128,
            num_channels=2,
        ).channels
        assert float(np.max(np.abs(silent))) == 0.0
    finally:
        project.close()


def test_clear_bank_rig_gives_back_the_instrument_alone() -> None:
    """The bank binds an amplifier after an electric guitar; a host may clear it.

    Program 30 is one of the six that bind one, program 0 is not, so the flag
    has to change the first render and leave the second bit-identical. Checked
    through the Python facade because that is the surface with a raw ctypes
    mirror of the C struct — a field added to one and not the other is a silent
    misread, not a compile error.
    """
    project = Project()
    project.set_sample_rate(48000)
    _midi = project.add_midi_clip(0.0, 2.0)
    track = _midi.track_id
    clip = _midi.clip_id
    project.set_track_midi_destination(track, 0)

    def render(program: int, clear: bool) -> np.ndarray:
        project.set_midi_events(
            clip,
            [
                ls.midi_program(0.0, 0, 0, program),
                ls.midi_note_on(0.05, 0, 0, 52, 110),
                ls.midi_note_off(1.0, 0, 0, 52, 0),
            ],
        )
        return project.bounce(
            sf2_instruments=[
                ProjectSf2InstrumentBinding(
                    instrument=Sf2InstrumentConfig(gain=1.0, clear_bank_rig=clear)
                )
            ],
            total_frames=48000,
            block_size=128,
            num_channels=2,
        ).channels

    try:
        # No SoundFont is loaded, so every program plays the model floor, which
        # is the only place the bank's rig binds.
        rigged = render(30, clear=False)
        direct = render(30, clear=True)
        assert float(np.max(np.abs(direct))) > 0.01
        assert not np.array_equal(rigged, direct)
        # A program that binds nothing cannot be moved by the flag.
        assert np.array_equal(render(0, clear=False), render(0, clear=True))
    finally:
        project.close()


def test_engine_sf2_instrument_renders_live_midi() -> None:
    engine = RealtimeEngine(48000, 128)
    try:
        # Binding before a SoundFont is loaded is allowed: live MIDI plays
        # through the built-in synthesizer GM fallback (the data-free floor).
        engine.set_sf2_instrument(destination_id=7)
        engine.push_midi_note_on(7, 0, 0, 60, 100)
        out = engine.process([[0.0] * 128, [0.0] * 128])
        assert max(max(abs(s) for s in ch) for ch in out) > 0.0
        engine.clear_midi_instrument(7)

        with pytest.raises(SonareError):
            engine.load_sound_font(b"bad!")

        engine.load_sound_font(_SF2_BYTES)
        engine.set_sf2_instrument(Sf2InstrumentConfig(gain=1.0), destination_id=7)
        assert engine.midi_instrument_count == 1

        engine.push_midi_note_on(7, 0, 0, 60, 100)
        out = engine.process([[0.0] * 128, [0.0] * 128])
        peak = max(max(abs(s) for s in ch) for ch in out)
        assert peak > 0.0

        engine.clear_midi_instrument(7)
        assert engine.midi_instrument_count == 0
    finally:
        engine.close()


def _gs_dt1(a0: int, a1: int, a2: int, data: list[int]) -> bytes:
    """A GS data-set (DT1) SysEx frame writing ``data`` at the three address bytes."""
    total = a0 + a1 + a2 + sum(data)
    return bytes([0xF0, 0x41, 0x10, 0x42, 0x12, a0, a1, a2, *data, (128 - total % 128) % 128, 0xF7])


def _render_overdrive(realization: str | None) -> np.ndarray:
    """One held note on part 1 through an Overdrive insertion effect, realised as asked."""
    engine = RealtimeEngine(48000, 128)
    try:
        engine.load_sound_font(_SF2_BYTES)
        config = (
            Sf2InstrumentConfig()
            if realization is None
            else Sf2InstrumentConfig(gs_efx_realization=realization)
        )
        engine.set_sf2_instrument(config, destination_id=7)
        engine.push_midi_sysex(7, _gs_dt1(0x40, 0x03, 0x00, [0x01, 0x10]))
        engine.push_midi_sysex(7, _gs_dt1(0x40, 0x41, 0x22, [0x01]))
        engine.push_midi_note_on(7, 0, 0, 60, 100)
        blocks = [engine.process([[0.0] * 128, [0.0] * 128])[0] for _ in range(64)]
        return np.concatenate([np.asarray(b, dtype=np.float64) for b in blocks])
    finally:
        engine.close()


def test_gs_efx_realization_defaults_to_modern_and_refuses_other_names() -> None:
    assert Sf2InstrumentConfig().gs_efx_realization == "modern"
    assert Sf2InstrumentConfig()._to_c().gs_efx_realization == 0
    assert Sf2InstrumentConfig(gs_efx_realization="classic")._to_c().gs_efx_realization == 1
    for bad in ("Classic", "", "vintage"):
        with pytest.raises(SonareValueError, match="gs_efx_realization"):
            Sf2InstrumentConfig(gs_efx_realization=bad)._to_c()


def test_sf2_patch_selects_how_gs_insertion_effects_are_realised() -> None:
    modern = _render_overdrive("modern")
    classic = _render_overdrive("classic")
    # The default is the modern realisation, and a render repeats exactly, so any
    # difference below is the switch's alone.
    assert np.array_equal(_render_overdrive(None), modern)
    assert np.array_equal(_render_overdrive("modern"), modern)
    assert modern.shape == classic.shape
    modern_energy = float(np.sum(modern * modern))
    classic_energy = float(np.sum(classic * classic))
    difference = float(np.sum((modern - classic) ** 2))
    assert modern_energy > 0.0
    assert classic_energy > 1e-3 * modern_energy
    assert difference > 1e-3 * modern_energy
