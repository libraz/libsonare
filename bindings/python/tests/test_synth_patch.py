"""NativeSynth binding tests: synth_preset_names / synth_preset_patch,
Project.bounce(synth_instruments=...) and RealtimeEngine.set_synth_instrument."""

from __future__ import annotations

import ctypes
import dataclasses
import gc

import numpy as np
import pytest

import libsonare as ls
from libsonare import (
    EngineMidiClipSchedule,
    EngineMidiEvent,
    Project,
    ProjectInstrumentBinding,
    RealtimeEngine,
    SonareError,
    SonareValueError,
    SynthModRouting,
    SynthPatch,
    synth_engine_param_info,
    synth_enum_tables,
    synth_gs_drum_kit_is_voiced_apart,
    synth_gs_drum_kit_name,
    synth_gs_variation_is_voiced_apart,
    synth_patch_param_info,
    synth_preset_names,
    synth_preset_patch,
)
from libsonare._ffi_types_mastering_project import SonareSynthPatch
from libsonare._project import SYNTH_ENUM_TABLES
from libsonare.types import SynthParamCondition

EXPECTED_SYNTH_ENUM_TABLES = {
    "engine_modes": (
        "default",
        "subtractive",
        "fm",
        "karplusStrong",
        "modal",
        "additive",
        "percussion",
        "piano",
        "pipeOrgan",
        "bowedString",
        "reed",
        "brass",
        "flute",
        "pluckedString",
        "vocal",
        "freeReed",
        "harpsichord",
        "sample",
        "singing",
    ),
    "waveforms": ("default", "sine", "saw", "square", "triangle", "noise"),
    "builtin_waveforms": ("sine", "saw", "sawtooth", "square", "triangle"),
    "filter_models": (
        "default",
        "svf",
        "transistorLadder",
        "diodeLadder",
        "sallenKey",
        "svf4Pole",
    ),
    "filter_outputs": ("default", "lowPass", "bandPass", "highPass"),
    "body_types": ("default", "none", "guitar", "violin", "woodTube", "brassBell", "vocal"),
    "mod_sources": (
        "none",
        "ampEnv",
        "filterEnv",
        "lfo1",
        "lfo2",
        "velocity",
        "keyTrack",
        "modWheel",
        "random",
        "breath",
        "aftertouch",
        "expressionCc",
        "pitchBend",
    ),
    "mod_destinations": (
        "none",
        "pitchCents",
        "cutoffCents",
        "ampGain",
        "panUnits",
        "resonanceQ",
        "vibratoDepthCents",
        "filterEnvDepth",
        "lfo1RateScale",
        "excitationForce",
        "excitationPosition",
        "excitationBrightness",
        "spectrumMorph",
    ),
    "controller_inputs": (
        "controlChange",
        "channelPressure",
        "polyPressure",
        "pitchBend",
        "velocity",
    ),
    "controller_axes": (
        "none",
        "excitation",
        "position",
        "brightness",
        "morph",
        "loudness",
        "pitchCents",
        "vibratoDepth",
    ),
    "articulations": (
        "poly",
        "monoRetrigger",
        "monoLegato",
    ),
    "mpe_dimensions": (
        "bend",
        "pressure",
        "timbre",
    ),
    "note_trackings": (
        "last",
        "lowest",
        "highest",
        "all",
    ),
    "sample_loop_modes": ("default", "none", "continuous", "keyDown"),
    "sample_key_tracks": ("default", "on", "off"),
    "retriggers": ("default", "free", "note"),
    "lfo_shapes": ("default", "triangle", "sine", "random"),
    "part_rig_modes": ("bank", "none", "chain"),
    "sample_desc_loop_modes": ("none", "continuous", "keyDown"),
}


def _build_midi_only_project(note: int = 60) -> Project:
    project = Project()
    project.set_sample_rate(48000)
    _midi = project.add_midi_clip(0.0, 4.0)
    track = _midi.track_id
    clip = _midi.clip_id
    project.set_track_midi_destination(track, 0)
    project.set_midi_events(
        clip,
        [
            ls.midi_note_on(0.0, 0, 0, note, 100),
            ls.midi_note_off(2.0, 0, 0, note, 0),
        ],
    )
    return project


def _build_gm_program_project(program: int) -> Project:
    project = Project()
    project.set_sample_rate(48000)
    _midi = project.add_midi_clip(0.0, 1.0)
    track = _midi.track_id
    clip = _midi.clip_id
    project.set_track_midi_destination(track, 0)
    project.set_midi_events(
        clip,
        [
            ls.midi_program(0.0, 0, 0, program),
            ls.midi_note_on(0.0, 0, 0, 60, 100),
            ls.midi_note_off(0.5, 0, 0, 60, 0),
        ],
    )
    return project


def test_synth_preset_names_lists_the_catalog() -> None:
    names = synth_preset_names()
    for expected in (
        "sine",
        "sawLead",
        "warmPad",
        "ePiano",
        "electricGuitar",
        "harp",
        "marimba",
        "organ",
        "drumKit",
        "acousticPiano",
    ):
        assert expected in names


def test_synth_preset_patch_round_trips() -> None:
    pad = synth_preset_patch("warmPad")
    assert pad.preset == "warmPad"
    assert pad.engine_mode == "subtractive"
    assert pad.waveform == "saw"
    assert pad.unison == 2
    assert pad.stereo_spread > 0.0
    # The "va:" routing prefix is accepted.
    assert synth_preset_patch("va:ePiano").engine_mode == "fm"
    assert synth_preset_patch("acousticPiano").engine_mode == "piano"
    assert synth_preset_patch("clarinet").engine_mode == "reed"
    with pytest.raises(SonareError):
        synth_preset_patch("no-such-preset")


def test_synth_patch_enum_tables_round_trip_names_and_refuse_ordinals() -> None:
    assert SYNTH_ENUM_TABLES == EXPECTED_SYNTH_ENUM_TABLES
    assert synth_enum_tables() == EXPECTED_SYNTH_ENUM_TABLES

    for ordinal, name in enumerate(EXPECTED_SYNTH_ENUM_TABLES["engine_modes"]):
        by_name = SynthPatch._from_c(SynthPatch(engine_mode=name)._to_c())
        with pytest.raises(TypeError):
            SynthPatch(engine_mode=ordinal)._to_c()
        assert by_name.engine_mode == name
    for ordinal, name in enumerate(EXPECTED_SYNTH_ENUM_TABLES["waveforms"]):
        by_name = SynthPatch._from_c(SynthPatch(waveform=name)._to_c())
        with pytest.raises(TypeError):
            SynthPatch(waveform=ordinal)._to_c()
        assert by_name.waveform == name
    for ordinal, name in enumerate(EXPECTED_SYNTH_ENUM_TABLES["filter_models"]):
        by_name = SynthPatch._from_c(SynthPatch(filter_model=name)._to_c())
        with pytest.raises(TypeError):
            SynthPatch(filter_model=ordinal)._to_c()
        assert by_name.filter_model == name
    for old in ("moog-ladder", "transistor-ladder", "TransistorLadder"):
        with pytest.raises(SonareValueError, match="transistorLadder"):
            SynthPatch(filter_model=old)._to_c()
    for ordinal, name in enumerate(EXPECTED_SYNTH_ENUM_TABLES["filter_outputs"]):
        by_name = SynthPatch._from_c(SynthPatch(filter_output=name)._to_c())
        with pytest.raises(TypeError):
            SynthPatch(filter_output=ordinal)._to_c()
        assert by_name.filter_output == name
    for ordinal, name in enumerate(EXPECTED_SYNTH_ENUM_TABLES["body_types"]):
        by_name = SynthPatch._from_c(SynthPatch(body=name)._to_c())
        with pytest.raises(TypeError):
            SynthPatch(body=ordinal)._to_c()
        assert by_name.body == name
    for ordinal, name in enumerate(EXPECTED_SYNTH_ENUM_TABLES["mod_sources"]):
        by_name = SynthPatch._from_c(
            SynthPatch(mod_routings=(SynthModRouting(name, "pitchCents", 1.0),))._to_c()
        )
        with pytest.raises(TypeError):
            SynthPatch(mod_routings=(SynthModRouting(ordinal, "pitchCents", 1.0),))._to_c()
        assert by_name.mod_routings[0].source == name
    for ordinal, name in enumerate(EXPECTED_SYNTH_ENUM_TABLES["mod_destinations"]):
        by_name = SynthPatch._from_c(
            SynthPatch(mod_routings=(SynthModRouting("lfo1", name, 1.0),))._to_c()
        )
        with pytest.raises(TypeError):
            SynthPatch(mod_routings=(SynthModRouting("lfo1", ordinal, 1.0),))._to_c()
        assert by_name.mod_routings[0].destination == name


def test_every_python_enum_table_matches_the_c_abi_kind() -> None:
    """Each name-to-ordinal map Python resolves through spells the C ABI's table for its kind."""

    from libsonare import _project_synth as synth
    from libsonare._runtime import _get_lib

    lib = _get_lib()

    def c_names(kind: int) -> tuple[str, ...]:
        raw = lib.sonare_synth_enum_names(ctypes.c_int(kind))
        return tuple(raw.decode("utf-8").split("\n")) if raw else ()

    ordinal_maps = {
        "engine_modes": synth._SYNTH_ENGINE_MODES,
        "waveforms": synth._SYNTH_OSC_WAVEFORMS,
        "filter_models": synth._SYNTH_FILTER_MODELS,
        "filter_outputs": synth._SYNTH_FILTER_OUTPUTS,
        "body_types": synth._SYNTH_BODY_TYPES,
        "mod_sources": synth._SYNTH_MOD_SOURCES,
        "mod_destinations": synth._SYNTH_MOD_DESTINATIONS,
        "controller_inputs": synth._CONTROLLER_INPUTS,
        "controller_axes": synth._CONTROLLER_AXES,
        "articulations": synth._ARTICULATIONS,
        "mpe_dimensions": synth._MPE_DIMENSIONS,
        "note_trackings": synth._NOTE_TRACKINGS,
        "sample_loop_modes": synth._SAMPLE_LOOP_MODES,
        "sample_key_tracks": synth._SAMPLE_KEY_TRACKS,
        "retriggers": synth._SYNTH_RETRIGGERS,
        "lfo_shapes": synth._SYNTH_LFO_SHAPES,
        "part_rig_modes": synth._PART_RIG_MODES,
    }
    assert set(ordinal_maps) | {"builtin_waveforms", "sample_desc_loop_modes"} == set(
        synth._SYNTH_ENUM_KINDS
    )
    for key, table in ordinal_maps.items():
        names = c_names(synth._SYNTH_ENUM_KINDS[key])
        assert names, key
        assert table == {name: ordinal for ordinal, name in enumerate(names)}, key
    # The built-in waveform list carries "sawtooth" beside "saw", so it maps names, not positions.
    builtin = c_names(synth._SYNTH_ENUM_KINDS["builtin_waveforms"])
    assert tuple(synth._BUILTIN_SYNTH_WAVEFORMS) == builtin
    for name, ordinal in synth._BUILTIN_SYNTH_WAVEFORMS.items():
        assert lib.sonare_synth_builtin_waveform_from_name(name.encode()) == ordinal, name
    # The descriptor's loop modes are SoundFont values (no ordinal 2), so names map to values.
    desc_loop = c_names(synth._SYNTH_ENUM_KINDS["sample_desc_loop_modes"])
    assert tuple(synth._SAMPLE_DESC_LOOP_MODES) == desc_loop
    assert tuple(synth._SAMPLE_DESC_LOOP_MODES.values()) == (0, 1, 3)


def test_synth_patch_is_seeded_with_its_size() -> None:
    # The struct comes from sonare_synth_patch_init, so a layout change cannot leave a stale size.
    assert SynthPatch()._to_c().struct_size == ctypes.sizeof(SonareSynthPatch)


def test_synth_patch_second_presence_word_fields() -> None:
    preset = synth_preset_patch("sawLead")
    assert preset.drift_rate_hz is not None and preset.drift_rate_hz > 0.0
    for name in ("amp_delay_ms", "amp_hold_ms", "filter_delay_ms", "filter_hold_ms"):
        assert isinstance(getattr(preset, name), float)
    assert preset.one_shot is False
    echoed = SynthPatch._from_c(
        SynthPatch(amp_hold_ms=12.0, filter_delay_ms=34.0, one_shot=True)._to_c()
    )
    assert echoed.amp_hold_ms == 12.0
    assert echoed.filter_delay_ms == 34.0
    assert echoed.one_shot is True

    base = SynthPatch(
        preset="sawLead",
        drift_cents=40.0,
        amp_decay_ms=200.0,
        amp_sustain=0.5,
        cutoff_hz=1500.0,
        env_to_cutoff_cents=2400.0,
        filter_decay_ms=200.0,
        filter_sustain=0.3,
    )
    project = _build_midi_only_project()
    try:
        # Long enough to pass the note-off, so a one-shot that ignores it differs.
        reference = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=base,
                    destination_id=0,
                )
            ],
            total_frames=72000,
        ).channels
        assert float(np.max(np.abs(reference))) > 0.0
        for edit in (
            {"drift_rate_hz": 7.0},
            {"amp_delay_ms": 80.0},
            {"amp_hold_ms": 80.0},
            {"filter_delay_ms": 80.0},
            {"filter_hold_ms": 80.0},
            {"one_shot": True},
            # The lowest rate the field accepts, which the base does not use.
            {"drift_rate_hz": 0.01},
        ):
            edited = project.bounce(
                synth_instruments=[
                    ProjectInstrumentBinding(
                        instrument=dataclasses.replace(base, **edit),
                        destination_id=0,
                    )
                ],
                total_frames=72000,
            ).channels
            assert not np.array_equal(edited, reference), edit
        with pytest.raises(TypeError, match="one_shot"):
            project.bounce(
                synth_instruments=[
                    ProjectInstrumentBinding(
                        instrument=dataclasses.replace(base, one_shot=1),
                        destination_id=0,
                    )
                ],
                total_frames=72000,
            )
    finally:
        project.close()

    names = {row.name: row for row in synth_patch_param_info()}
    for name in ("driftRateHz", "ampDelayMs", "ampHoldMs", "filterDelayMs", "filterHoldMs"):
        assert name in names
    assert names["oneShot"].type == "boolean"


def test_synth_patch_rejects_non_string_preset() -> None:
    with pytest.raises(TypeError, match="synth patch preset must be a string or None"):
        SynthPatch(preset=123)._to_c()  # type: ignore[arg-type]


def test_an_omitted_preset_is_none_and_round_trips_as_none() -> None:
    assert SynthPatch().preset is None
    assert SynthPatch._from_c(SynthPatch()._to_c()).preset is None


@pytest.mark.parametrize("preset", ["", "va:"])
def test_an_empty_preset_name_is_refused_rather_than_read_as_the_init_patch(preset: str) -> None:
    with pytest.raises(SonareValueError, match="^synth patch preset must not be empty"):
        SynthPatch(preset=preset)._to_c()


def test_bouncing_rejects_a_string_instead_of_a_synth_patch() -> None:
    project = _build_midi_only_project()
    try:
        with pytest.raises(
            TypeError,
            match=r"synth_instruments\[0\]\.instrument must be a SynthPatch",
        ):
            project.bounce(
                synth_instruments=[
                    ProjectInstrumentBinding(
                        instrument="",
                        destination_id=0,
                    )
                ],
                total_frames=4800,
            )
    finally:
        project.close()


def test_a_preset_name_past_the_struct_field_is_refused_rather_than_truncated() -> None:
    longest = "x" * 31
    assert SynthPatch._from_c(SynthPatch(preset=longest)._to_c()).preset == longest
    with pytest.raises(SonareValueError, match="at most 31 bytes"):
        SynthPatch(preset=longest + "x")._to_c()


def test_synth_patch_retrigger_round_trips_and_refuses_unknown_values() -> None:
    for ordinal, name in enumerate(("default", "free", "note")):
        assert SynthPatch._from_c(SynthPatch(retrigger=name)._to_c()).retrigger == name
        with pytest.raises(TypeError):
            SynthPatch(retrigger=ordinal)._to_c()  # type: ignore[arg-type]
    assert synth_preset_patch("sawLead").retrigger == "free"
    with pytest.raises(ValueError):
        SynthPatch(retrigger="phase")._to_c()
    with pytest.raises(TypeError):
        SynthPatch(retrigger=3)._to_c()  # type: ignore[arg-type]


def test_synth_patch_lfo_shape_round_trips_and_refuses_unknown_values() -> None:
    for ordinal, name in enumerate(("default", "triangle", "sine", "random")):
        assert SynthPatch._from_c(SynthPatch(lfo_shape=name)._to_c()).lfo_shape == name
        with pytest.raises(TypeError):
            SynthPatch(lfo_shape=ordinal)._to_c()  # type: ignore[arg-type]
    assert synth_preset_patch("sawLead").lfo_shape == "triangle"
    with pytest.raises(ValueError):
        SynthPatch(lfo_shape="square")._to_c()
    with pytest.raises(TypeError):
        SynthPatch(lfo_shape=4)._to_c()  # type: ignore[arg-type]


def _repeated_note_diff(audio: np.ndarray) -> float:
    """Largest difference between two plays of one note, each aligned on its onset."""
    mono = audio[0]
    loud = np.flatnonzero(np.abs(mono) > 1e-4)
    first = int(loud[0])
    second = int(loud[loud > first + 2 * 48000][0])
    return float(np.max(np.abs(mono[first : first + 48000] - mono[second : second + 48000])))


def test_note_retrigger_renders_a_repeated_note_identically() -> None:
    # The second play starts long after the first has ended, at an offset that
    # is no whole number of the note's periods.
    project = Project()
    try:
        project.set_sample_rate(48000)
        _midi = project.add_midi_clip(0.0, 16.0)
        track = _midi.track_id
        clip = _midi.clip_id
        project.set_track_midi_destination(track, 0)
        project.set_midi_events(
            clip,
            [
                ls.midi_note_on(0.0, 0, 0, 48, 100),
                ls.midi_note_off(1.0, 0, 0, 48, 0),
                ls.midi_note_on(9.37, 0, 0, 48, 100),
                ls.midi_note_off(10.37, 0, 0, 48, 0),
            ],
        )
        frames = 48000 * 6
        note = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(preset="sawLead", retrigger="note"),
                    destination_id=0,
                )
            ],
            total_frames=frames,
        ).channels
        free = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(preset="sawLead", retrigger="free"),
                    destination_id=0,
                )
            ],
            total_frames=frames,
        ).channels
        assert float(np.max(np.abs(note))) > 0.01
        assert _repeated_note_diff(note) == 0.0
        assert _repeated_note_diff(free) > 1e-3
    finally:
        project.close()


def test_bounce_synth_instruments_render_presets() -> None:
    project = _build_midi_only_project()
    try:
        for preset in ("va:sawLead", "ePiano", "harp"):
            audio = project.bounce(
                synth_instruments=[
                    ProjectInstrumentBinding(
                        instrument=SynthPatch(preset=preset),
                        destination_id=0,
                    )
                ],
                total_frames=24000,
            ).channels
            assert audio.shape == (2, 24000)
            assert float(np.max(np.abs(audio))) > 0.0
        # Deterministic: bit-identical renders for a fixed patch.
        first = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(preset="sawLead"),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        second = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(preset="sawLead"),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        assert np.array_equal(first, second)
    finally:
        project.close()


def test_synth_patch_overrides_and_mod_matrix() -> None:
    project = _build_midi_only_project()
    try:
        plain = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        assert float(np.max(np.abs(plain))) > 0.0
        dark = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(cutoff_hz=300.0, resonance_q=4.0),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        assert not np.array_equal(dark, plain)
        wobble = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(
                        lfo_rate_hz=6.0,
                        mod_routings=(SynthModRouting("lfo1", "pitchCents", 80.0),),
                    ),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        assert not np.array_equal(wobble, plain)
        with pytest.raises(SonareError):
            project.bounce(
                synth_instruments=[
                    ProjectInstrumentBinding(
                        instrument=SynthPatch(preset="no-such-preset"),
                        destination_id=0,
                    )
                ],
                total_frames=128,
            )
        with pytest.raises(ValueError):
            project.bounce(
                synth_instruments=[
                    ProjectInstrumentBinding(
                        instrument=SynthPatch(waveform="sawtooth-ish"),
                        destination_id=0,
                    )
                ],
                total_frames=128,
            )
    finally:
        project.close()


def test_synth_patch_zero_is_an_override_not_keep_the_base() -> None:
    """A field left at None keeps the base; a supplied zero overrides with it."""
    project = _build_midi_only_project()
    try:
        preset = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(preset="warmPad"),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels

        # warm-pad carries a non-zero stereo spread and bus drive, so turning
        # either off is a real edit that the patch can now express.
        no_spread = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(preset="warmPad", stereo_spread=0.0),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        assert not np.array_equal(no_spread, preset)
        no_drive = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(preset="warmPad", bus_drive=0.0),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        assert not np.array_equal(no_drive, preset)

        # Leaving the fields out keeps the preset's own values.
        untouched = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(preset="warmPad"),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        assert np.array_equal(untouched, preset)

        # An empty routing tuple clears the base matrix; None keeps it.
        wobble = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(
                        preset="warmPad",
                        lfo_rate_hz=6.0,
                        mod_routings=(SynthModRouting("lfo1", "pitchCents", 80.0),),
                    ),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        cleared = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(preset="warmPad", lfo_rate_hz=6.0, mod_routings=()),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        assert not np.array_equal(cleared, wobble)
    finally:
        project.close()


def test_synth_patch_gain_zero_renders_silence() -> None:
    project = _build_midi_only_project()
    try:
        reference = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(preset="warmPad"),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        assert float(np.max(np.abs(reference))) > 0.0

        silent = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(preset="warmPad", gain=0.0),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        assert float(np.max(np.abs(silent))) == 0.0

        quiet = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(preset="warmPad", gain=0.01),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        assert float(np.max(np.abs(quiet))) > 0.0
    finally:
        project.close()


def test_synth_patch_field_outside_the_published_range_is_refused_by_name() -> None:
    project = _build_midi_only_project()
    try:
        info = {d.name: d for d in synth_patch_param_info() if d.type != "enum"}
        cases = [
            (SynthPatch(cutoff_hz=1e6), "cutoff_hz"),
            (SynthPatch(stereo_spread=5.0), "stereo_spread"),
            (SynthPatch(polyphony=500), "polyphony"),
            (SynthPatch(gain=5.0), "gain"),
        ]
        for patch, key in cases:
            expected = rf"synth_instruments\[0\]\.instrument\.{key} must be "
            with pytest.raises(SonareValueError, match=expected) as err:
                project.bounce(
                    synth_instruments=[
                        ProjectInstrumentBinding(
                            instrument=patch,
                            destination_id=0,
                        )
                    ],
                    total_frames=128,
                )
            assert err.value.code == 4
        # The published ends are accepted.
        project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(cutoff_hz=info["cutoffHz"].max),
                    destination_id=0,
                )
            ],
            total_frames=128,
        )
    finally:
        project.close()


@pytest.mark.parametrize("field", ["cutoff_hz", "detune_cents", "gain", "drift_rate_hz"])
def test_synth_patch_float_beyond_float32_is_refused_as_narrowing(field: str) -> None:
    with pytest.raises(SonareValueError, match=rf"{field} must be finite and in "):
        SynthPatch(**{field: 1e40})._to_c()
    with pytest.raises(SonareValueError, match=rf"{field} must be finite and in "):
        SynthPatch(**{field: -1e40})._to_c()
    with pytest.raises(TypeError, match=rf"{field} must be a number$"):
        SynthPatch(**{field: True})._to_c()


def test_mod_routing_naming_none_is_refused() -> None:
    project = _build_midi_only_project()
    try:
        with pytest.raises(SonareError):
            project.bounce(
                synth_instruments=[
                    ProjectInstrumentBinding(
                        instrument=SynthPatch(
                            mod_routings=(SynthModRouting("none", "pitchCents", 80.0),)
                        ),
                        destination_id=0,
                    ),
                ],
                total_frames=128,
            )
        with pytest.raises(SonareError):
            project.bounce(
                synth_instruments=[
                    ProjectInstrumentBinding(
                        instrument=SynthPatch(
                            mod_routings=(SynthModRouting("lfo1", "none", 80.0),)
                        ),
                        destination_id=0,
                    ),
                ],
                total_frames=128,
            )
        # Not vacuous: a real routing on both ends still passes.
        audio = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(
                        mod_routings=(SynthModRouting("lfo1", "pitchCents", 80.0),)
                    ),
                    destination_id=0,
                ),
            ],
            total_frames=24000,
        ).channels
        assert float(np.max(np.abs(audio))) > 0.0
    finally:
        project.close()


def test_synth_bounce_gm_programs_4_and_40_are_finite_audible_and_distinct() -> None:
    def render(program: int, follow_gm: bool) -> np.ndarray:
        project = _build_gm_program_project(program)
        try:
            audio = project.bounce(
                synth_instruments=[
                    ProjectInstrumentBinding(
                        instrument=SynthPatch(preset="sine", use_gm_programs=follow_gm),
                        destination_id=0,
                    )
                ],
                total_frames=12000,
                block_size=128,
                num_channels=1,
            ).channels
            assert audio.shape == (1, 12000)
            assert np.isfinite(audio).all()
            assert float(np.max(np.abs(audio))) > 0.0
            return audio.copy()
        finally:
            project.close()

    disabled = render(4, False)
    gm4 = render(4, True)
    gm40 = render(40, True)
    assert float(np.max(np.abs(disabled - gm4))) > 1.0e-6
    assert float(np.max(np.abs(gm4 - gm40))) > 1.0e-6


def _build_two_destination_gm_project(program: int = 40) -> Project:
    """Two MIDI tracks on two destinations, each sending its own GM program."""
    project = Project()
    project.set_sample_rate(48000)
    for destination, note in ((0, 60), (1, 72)):
        _midi = project.add_midi_clip(0.0, 1.0)
        track = _midi.track_id
        clip = _midi.clip_id
        project.set_track_midi_destination(track, destination)
        project.set_midi_events(
            clip,
            [
                ls.midi_program(0.0, 0, 0, program),
                ls.midi_note_on(0.0, 0, 0, note, 100),
                ls.midi_note_off(0.5, 0, 0, note, 0),
            ],
        )
    return project


def _render_two_destinations(
    project: Project,
    *,
    gm: tuple[bool | None, bool | None] = (None, None),
) -> np.ndarray:
    audio = project.bounce(
        synth_instruments=[
            ProjectInstrumentBinding(
                instrument=SynthPatch(preset="sine", use_gm_programs=gm[0]),
                destination_id=0,
            ),
            ProjectInstrumentBinding(
                instrument=SynthPatch(preset="sine", use_gm_programs=gm[1]),
                destination_id=1,
            ),
        ],
        total_frames=12000,
        block_size=128,
        num_channels=1,
    ).channels
    assert np.isfinite(audio).all()
    assert float(np.max(np.abs(audio))) > 0.0
    return audio.copy()


def test_each_binding_states_its_own_gm_follow() -> None:
    """Two destinations, and only one of them follows its GM program changes.

    ``use_gm_programs`` is a field of the C binding struct, so this is the
    capability a single per-call argument could not express: a mixed render must
    be neither of the two uniform ones.
    """
    project = _build_two_destination_gm_project()
    try:
        both = _render_two_destinations(project, gm=(True, True))
        neither = _render_two_destinations(project, gm=(False, False))
        first_only = _render_two_destinations(project, gm=(True, False))
        second_only = _render_two_destinations(project, gm=(False, True))
        for mixed in (first_only, second_only):
            assert not np.array_equal(mixed, both)
            assert not np.array_equal(mixed, neither)
        # Swapping which destination follows changes the render, so the two
        # values cannot be collapsing into one shared flag.
        assert not np.array_equal(first_only, second_only)
    finally:
        project.close()


def test_drum_kit_preset_plays_the_gm_map() -> None:
    # Note 38 = acoustic snare in the GM drum map.
    project = _build_midi_only_project(note=38)
    try:
        audio = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(preset="drumKit"),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        assert float(np.max(np.abs(audio))) > 0.0
    finally:
        project.close()


def test_engine_set_synth_instrument_renders_live_midi() -> None:
    engine = RealtimeEngine(sample_rate=48000)
    try:
        engine.prepare(48000, 128, command_capacity=16, telemetry_capacity=16)
        engine.set_synth_instrument("sawLead", destination_id=7)
        engine.push_midi_note_on(7, 0, 0, 60, 100)
        out = np.asarray(engine.process([[0.0] * 128, [0.0] * 128]))
        assert float(np.max(np.abs(out))) > 0.0
        # Unknown presets are rejected without disturbing the binding.
        with pytest.raises(SonareError):
            engine.set_synth_instrument("no-such-preset", destination_id=7)
    finally:
        engine.close()


def _engine_midi1_word(status: int, channel: int, word0: int, word1: int) -> int:
    return (0x2 << 28) | ((status & 0xF) << 20) | ((channel & 0xF) << 16) | (word0 << 8) | word1


def test_engine_set_synth_instrument_follows_gm_programs_only_when_enabled() -> None:
    """Mirrors bindings/wasm/tests/realtime-engine-gm.test.ts and the Node test
    of the same name, so the three facades cannot drift on which incoming MIDI
    a ``use_gm_programs`` binding follows."""
    block_size = 128
    block_count = 32

    def render(use_gm_programs: bool, program: int) -> np.ndarray:
        engine = RealtimeEngine(sample_rate=48000)
        try:
            engine.prepare(48000, block_size, command_capacity=16, telemetry_capacity=16)
            engine.set_synth_instrument(
                SynthPatch(preset="sawLead", use_gm_programs=use_gm_programs), destination_id=1
            )
            engine.set_midi_clips(
                [
                    EngineMidiClipSchedule(
                        id=1,
                        track_id=1,
                        destination_id=1,
                        length_samples=block_size * block_count,
                        events=[
                            EngineMidiEvent(
                                0, word0=_engine_midi1_word(0xC, 0, program, 0), word_count=1
                            ),
                            EngineMidiEvent(
                                1, word0=_engine_midi1_word(0x9, 0, 60, 100), word_count=1
                            ),
                        ],
                    )
                ]
            )
            engine.play()
            blocks = [
                np.asarray(engine.process([[0.0] * block_size, [0.0] * block_size]))[0]
                for _ in range(block_count)
            ]
            return np.concatenate(blocks)
        finally:
            engine.close()

    gm_piano = render(True, 0)
    gm_violin = render(True, 40)
    assert float(np.max(np.abs(gm_piano))) > 0.0
    assert float(np.max(np.abs(gm_violin))) > 0.0
    assert float(np.max(np.abs(gm_piano - gm_violin))) > 1e-4

    fixed_piano = render(False, 0)
    fixed_violin = render(False, 40)
    assert np.array_equal(fixed_piano, fixed_violin)


def test_gs_sets_that_render_as_standard_are_the_ones_that_say_so() -> None:
    """The three states are distinct at the Python boundary: None where no set
    sits, False where a set renders exactly as Standard, True where it is voiced
    apart. Collapsing the first two is what a plain truthiness check does: ``not
    voiced_apart`` is the 102 programs holding no set plus the 5 answering False,
    so 107 entries read as placeholders where there are four -- Standard answers
    False about itself and is a real choice, so the count is wrong at both
    ends."""
    named = {
        p: synth_gs_drum_kit_name(p) for p in range(128) if synth_gs_drum_kit_name(p) is not None
    }
    assert len(named) == 26
    same_as_standard = {
        p: n for p, n in named.items() if synth_gs_drum_kit_is_voiced_apart(p) is False
    }
    assert same_as_standard == {
        0: "Standard",  # the comparison itself
        53: "Cymbal & Claps",
        56: "SFX",
        57: "Rhythm FX",
        58: "Rhythm FX 2",
    }
    for program in range(128):
        if program not in named:
            assert synth_gs_drum_kit_is_voiced_apart(program) is None


def test_a_gs_variation_bank_reports_whether_it_is_voiced_or_falls_back() -> None:
    assert synth_gs_variation_is_voiced_apart(0, 0) is False  # the capital is not apart from itself
    assert synth_gs_variation_is_voiced_apart(8, 0) is True  # Piano 1w carries its own patch
    assert synth_gs_variation_is_voiced_apart(1, 0) is True  # the same tone via the GM2 LSB
    # GS resolving a variation this build does not voice to the capital: the
    # specified behaviour, and only this query separates it from a voiced bank.
    assert synth_gs_variation_is_voiced_apart(24, 16) is False
    # Both arguments are seven-bit, so both ends of both are refused. The bank's
    # upper end is the one that matters: bounded by what a uint16_t holds rather
    # than by what a Bank Select means, 128 and up reached a resolution with no
    # variation to find and answered False -- the single wrong answer a caller
    # cannot tell from a real capital-tone result.
    assert synth_gs_variation_is_voiced_apart(128, 0) is None
    assert synth_gs_variation_is_voiced_apart(0xFFFF, 0) is None
    assert synth_gs_variation_is_voiced_apart(127, 0) is not None  # the last in range
    assert synth_gs_variation_is_voiced_apart(0, -1) is None
    assert synth_gs_variation_is_voiced_apart(0, 128) is None


def _peak(audio: np.ndarray) -> float:
    return float(np.max(np.abs(audio)))


@pytest.mark.parametrize(
    "engine_mode",
    [name for name in EXPECTED_SYNTH_ENUM_TABLES["engine_modes"] if name != "sample"],
)
def test_every_engine_mode_but_sample_is_audible_bare(engine_mode: str) -> None:
    project = _build_midi_only_project()
    try:
        audio = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(engine_mode=engine_mode),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        assert _peak(audio) > 10 ** (-60 / 20)
        silent = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(engine_mode="sample"),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        assert _peak(silent) == 0.0
    finally:
        project.close()


def test_engine_params_change_a_render_and_default_to_none() -> None:
    assert SynthPatch().engine_params is None
    assert SynthPatch()._to_c().engine_param_count == 0
    project = _build_midi_only_project()
    try:
        soft = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(
                        engine_mode="bowedString", engine_params={"bowForce": 0.15}
                    ),
                    destination_id=0,
                ),
            ],
            total_frames=24000,
        ).channels
        hard = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(
                        engine_mode="bowedString", engine_params={"bowForce": 0.9}
                    ),
                    destination_id=0,
                ),
            ],
            total_frames=24000,
        ).channels
        assert _peak(soft) > 0.0 and _peak(hard) > 0.0
        assert not np.array_equal(soft, hard)
    finally:
        project.close()


def test_subtractive_engine_params_are_accepted_by_key() -> None:
    rows = {row.name: row for row in synth_engine_param_info("subtractive")}
    assert set(rows) == {
        "osc2IntervalCents",
        "osc2Level",
        "noiseLevel",
        "noiseAm",
        "bandNoiseLevel",
        "bandNoiseLowHz",
        "bandNoiseLowKeyTrack",
        "bandNoiseHighHz",
        "bandNoiseHighKeyTrack",
        "velocityExponent",
        "pulseWidth",
        "osc2Dry",
        "unisonWidth",
        "sustainKeyBreak",
        "sustainKeySlopeDb",
    }
    levels = ("osc2Level", "noiseLevel", "noiseAm", "bandNoiseLevel")
    assert all(rows[name].default == 0 for name in levels)
    project = _build_midi_only_project()
    try:
        plain = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(engine_mode="subtractive"),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        layered = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(
                        engine_mode="subtractive",
                        engine_params={
                            "osc2IntervalCents": 702.0,
                            "osc2Level": 0.5,
                            "noiseLevel": 0.1,
                        },
                    ),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        assert _peak(plain) > 0.0
        assert not np.array_equal(plain, layered)
        with pytest.raises(SonareError, match="osc2IntervalCents"):
            project.bounce(
                synth_instruments=[
                    ProjectInstrumentBinding(
                        instrument=SynthPatch(
                            engine_mode="subtractive", engine_params={"osc2IntervalCents": 2401.0}
                        ),
                        destination_id=0,
                    ),
                ],
                total_frames=128,
            )
    finally:
        project.close()


def test_engine_params_refusals_are_coded_errors_naming_the_key() -> None:
    project = _build_midi_only_project()
    try:
        at = r"synth_instruments\[0\]\.instrument\.engine_params\."
        cases = [
            ("bowedString", {"noSuchKey": 1.0}, rf"unknown key {at}noSuchKey \(expected "),
            ("bowedString", {"bowForce": 7.0}, rf"{at}bowForce must be finite and in \["),
            ("bowedString", {"bowForce": float("nan")}, rf"{at}bowForce must be finite$"),
            ("fm", {"bowForce": 0.5}, rf"unknown key {at}bowForce \(expected "),
            ("percussion", {"numModes": 2.5}, rf"{at}numModes must be an integer in \["),
        ]
        for engine_mode, params, text in cases:
            # An undeclared key is a shape refusal; an out-of-domain value is a refused argument.
            error_class = TypeError if text.startswith("unknown key") else SonareError
            with pytest.raises(error_class, match=text) as err:
                project.bounce(
                    synth_instruments=[
                        ProjectInstrumentBinding(
                            instrument=SynthPatch(engine_mode=engine_mode, engine_params=params),
                            destination_id=0,
                        ),
                    ],
                    total_frames=128,
                )
            if error_class is SonareError:
                assert err.value.code == 4
    finally:
        project.close()


def test_engine_param_info_shape() -> None:
    for mode in ("default", "sample"):
        assert synth_engine_param_info(mode) == []
    bowed = synth_engine_param_info("bowedString")
    by_name = {row.name: row for row in bowed}
    force = by_name["bowForce"]
    assert force.type == "number"
    assert force.min is not None and force.max is not None
    assert force.min <= force.default <= force.max
    assert force.unit
    with pytest.raises(
        TypeError,
        match="^synth_engine_param_info: engine_mode must be one of default, subtractive, ",
    ):
        synth_engine_param_info(SYNTH_ENUM_TABLES["engine_modes"].index("bowedString"))  # type: ignore[arg-type]
    with pytest.raises(
        SonareValueError,
        match="^synth_engine_param_info: engine_mode must be one of default, subtractive, ",
    ):
        synth_engine_param_info("BowedString")  # type: ignore[arg-type]
    patch_rows = synth_patch_param_info()
    names = {row.name for row in patch_rows}
    assert {"gain", "busDrive"} <= names
    assert all(row.unit for row in patch_rows if row.type != "enum")
    assert all(row.default in row.values for row in patch_rows if row.type == "enum")


def test_engine_param_info_states_gates_only_where_set() -> None:
    percussion = {row.name: row for row in synth_engine_param_info("percussion")}
    gm_kit = percussion["gmKit"]
    assert gm_kit.type == "boolean"
    assert gm_kit.default is True
    assert gm_kit.active_when is None

    def cond(key: str, scope: str, relation: str, value: float | bool | str) -> SynthParamCondition:
        return SynthParamCondition(key=key, scope=scope, relation=relation, value=value)  # type: ignore[arg-type]

    kit_off = cond("gmKit", "engine", "eq", False)
    assert percussion["modeRatios6"].active_when == (
        (kit_off, cond("numModes", "engine", "gt", 6)),
    )
    # Reached through the direct contact or through the plate's: two alternatives.
    assert percussion["contactMs"].active_when == (
        (kit_off, cond("contact", "engine", "gt", 0)),
        (
            kit_off,
            cond("plateGain", "engine", "gt", 0),
            cond("plateContact", "engine", "gt", 0),
        ),
    )
    bowed = {row.name: row for row in synth_engine_param_info("bowedString")}
    assert bowed["corpusScale"].active_when == (
        (
            cond("body", "patch", "eq", "violin"),
            cond("bodyMix", "patch", "gt", 0),
        ),
    )
    for mode in SYNTH_ENUM_TABLES["engine_modes"]:
        for row in synth_engine_param_info(mode):
            if row.active_when is not None:
                assert row.active_when, (mode, row.name)
                assert all(alternative for alternative in row.active_when), (mode, row.name)


def _engine_params_patch() -> SynthPatch:
    # Built in its own scope: the dict and its keys are garbage once this
    # returns, so only the patch's own conversion keeps them alive.
    key = "bow" + "Force"
    return SynthPatch(engine_mode="bowedString", engine_params={key: 0.9})


def test_engine_params_survive_garbage_collection_until_the_call_returns() -> None:
    project = _build_midi_only_project()
    try:
        expected = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=SynthPatch(
                        engine_mode="bowedString", engine_params={"bowForce": 0.9}
                    ),
                    destination_id=0,
                ),
            ],
            total_frames=24000,
        ).channels
        patch = _engine_params_patch()
        c_patch = patch._to_c()
        del patch
        gc.collect()
        assert c_patch.engine_param_count == 1
        assert c_patch.engine_params[0].key == b"bowForce"
        assert c_patch.engine_params[0].value == 0.9
        again = project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=_engine_params_patch(),
                    destination_id=0,
                )
            ],
            total_frames=24000,
        ).channels
        gc.collect()
        assert np.array_equal(again, expected)
    finally:
        project.close()


def test_engine_params_reach_the_live_engine_binding() -> None:
    engine = RealtimeEngine(sample_rate=48000)
    try:
        engine.set_synth_instrument(
            SynthPatch(engine_mode="bowedString", engine_params={"bowForce": 0.5}),
            destination_id=1,
        )
        with pytest.raises(TypeError, match="noSuchKey"):
            engine.set_synth_instrument(
                SynthPatch(engine_mode="bowedString", engine_params={"noSuchKey": 0.5}),
                destination_id=1,
            )
    finally:
        engine.close()


# RED WHEN: a patch with no caller path refuses its routing count under a subject other than the
# one the JS surfaces name (`synth patch modRoutings`), in this surface's spelling.
def test_a_root_less_patch_names_its_routing_list() -> None:
    routings = tuple(SynthModRouting("lfo1", "pitchCents", 1.0) for _ in range(9))
    with (
        ls.RealtimeEngine(sample_rate=48000, max_block_size=256) as engine,
        pytest.raises(
            ls.SonareValueError,
            match=r"^RealtimeEngine\.set_synth_instrument: synth patch mod_routings must contain "
            r"at most 8 entries$",
        ),
    ):
        engine.set_synth_instrument(SynthPatch(mod_routings=routings))
