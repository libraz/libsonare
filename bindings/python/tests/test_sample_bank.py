"""Sample-bank binding tests: SampleBank, the SynthPatch sample fields, and the
sample_bank argument on Project.bounce(synth_instruments=...) and
RealtimeEngine.set_synth_instrument."""

from __future__ import annotations

from typing import cast

import numpy as np
import pytest

import libsonare as ls
from libsonare import (
    ErrorCode,
    Project,
    ProjectInstrumentBinding,
    RealtimeEngine,
    SampleBank,
    SonareError,
    SynthPatch,
    synth_enum_tables,
)
from libsonare._project import SYNTH_ENUM_TABLES

from ._helpers import raises_coded

SAMPLE_RATE = 48000


def _tone(freq: float = 440.0, frames: int = 4800) -> np.ndarray:
    """A short mono float32 tone, loud enough that silence is unambiguous."""
    return (0.5 * np.sin(2.0 * np.pi * freq * np.arange(frames) / SAMPLE_RATE)).astype(np.float32)


def _one_note_project(note: int) -> Project:
    project = Project()
    project.set_sample_rate(SAMPLE_RATE)
    _midi = project.add_midi_clip(0.0, 1.0)
    track = _midi.track_id
    clip = _midi.clip_id
    project.set_track_midi_destination(track, 0)
    project.set_midi_events(
        clip,
        [
            ls.midi_note_on(0.0, 0, 0, note, 100),
            ls.midi_note_off(0.5, 0, 0, note, 0),
        ],
    )
    return project


def _sample_patch(
    bank: SampleBank | None,
    *,
    set_index: int = 0,
    sample_level: float | None = None,
) -> SynthPatch:
    """A patch voicing the sample engine, carrying its own bank as the C ABI does."""
    return SynthPatch(
        engine_mode="sample",
        sample_set=set_index,
        sample_level=sample_level,
        sample_bank=bank,
    )


def _render(note: int, patch: SynthPatch) -> np.ndarray:
    project = _one_note_project(note)
    try:
        return project.bounce(
            synth_instruments=[
                ProjectInstrumentBinding(
                    instrument=patch,
                    destination_id=0,
                )
            ],
            total_frames=12000,
            num_channels=1,
        ).channels
    finally:
        project.close()


def _peak(audio: np.ndarray) -> float:
    return float(np.max(np.abs(audio)))


def _is_silent(audio: np.ndarray) -> bool:
    """Below anything a bounce of a sounding voice reaches."""
    return _peak(audio) < 1.0e-9


# -- the engine-mode table --------------------------------------------------


def test_engine_mode_table_carries_the_sample_engine() -> None:
    assert SYNTH_ENUM_TABLES["engine_modes"][17] == "sample"
    assert synth_enum_tables()["engine_modes"] == SYNTH_ENUM_TABLES["engine_modes"]
    assert SynthPatch(engine_mode="sample")._to_c().engine_mode == 17
    assert SynthPatch._from_c(SynthPatch(engine_mode="sample")._to_c()).engine_mode == "sample"
    with pytest.raises(TypeError, match="^engine_mode must be one of default, subtractive, "):
        SynthPatch(engine_mode=17)._to_c()  # type: ignore[arg-type]


# -- lifecycle --------------------------------------------------------------


def test_bank_counts_what_was_added_and_closes_deterministically() -> None:
    with SampleBank() as bank:
        assert bank.sample_count == 0
        assert bank.set_count == 0
        first = bank.add_sample(_tone())
        second = bank.add_sample(_tone(220.0))
        assert (first, second) == (0, 1)
        assert bank.sample_count == 2
        # Sets are dense: appending to set 2 creates 0 and 1 empty.
        bank.add_zone(2, sample_index=first)
        assert bank.set_count == 3
    with raises_coded(ErrorCode.INVALID_STATE, match="SampleBank is closed"):
        bank.add_zone(0, sample_index=0)
    bank.close()  # idempotent


# -- argument rejections ----------------------------------------------------


def test_add_sample_rejects_bad_buffers_and_out_of_range_fields() -> None:
    with SampleBank() as bank:
        with pytest.raises(ValueError, match="must not be empty"):
            bank.add_sample(np.zeros(0, dtype=np.float32))
        with pytest.raises(
            ValueError,
            match=r"^SampleBank\.add_sample: data contains a non-finite sample at index 1$",
        ):
            bank.add_sample(np.array([0.0, np.nan], dtype=np.float32))
        with pytest.raises(ValueError, match="1-D buffer"):
            bank.add_sample(np.zeros((4, 2), dtype=np.float32))
        # The facade checks representability; the C entry checks the narrower MIDI domain.
        with pytest.raises(
            ValueError,
            match=r"^SampleBank\.add_sample: root_key must be an integer in \[1, 127\]$",
        ):
            bank.add_sample(_tone(), root_key=300)
        with pytest.raises(ValueError, match=r"loop_start must be in \[0, "):
            bank.add_sample(_tone(), loop_start=-1)
        with pytest.raises(ValueError, match="root_key must be an integer"):
            bank.add_sample(_tone(), root_key=60.5)  # type: ignore[arg-type]
        with pytest.raises(ValueError, match="source_rate must be finite"):
            bank.add_sample(_tone(), source_rate=float("inf"))
        with pytest.raises(
            ValueError,
            match="^SampleBank.add_sample: loop_mode must be one of none, continuous, keyDown$",
        ):
            bank.add_sample(_tone(), loop_mode="looping-forever")
        assert bank.sample_count == 0


def test_add_sample_core_midi_bound_is_named_and_accepts_its_upper_edge() -> None:
    with SampleBank() as bank:
        with pytest.raises(
            ValueError,
            match=r"^SampleBank\.add_sample: root_key must be an integer in \[1, 127\]$",
        ):
            bank.add_sample(_tone(), root_key=128)
        assert bank.sample_count == 0

        assert bank.add_sample(_tone(), root_key=127) == 0
        assert bank.sample_count == 1


def test_add_zone_rejects_what_the_binding_and_the_core_each_reject() -> None:
    with SampleBank() as bank:
        index = bank.add_sample(_tone())
        with pytest.raises(ValueError, match=r"key_hi must be an integer in \[1, 127\]"):
            bank.add_zone(0, sample_index=index, key_hi=256)
        with pytest.raises(ValueError, match="pan_units must be finite"):
            bank.add_zone(0, sample_index=index, pan_units=float("nan"))
        with pytest.raises(ValueError, match=r"set_index must be in \[0, "):
            bank.add_zone(-1, sample_index=index)
        # Past the binding and rejected by the core.
        with pytest.raises(SonareError):
            bank.add_zone(0, sample_index=index + 1)
        with pytest.raises(SonareError):
            bank.add_zone(0, sample_index=index, key_lo=90, key_hi=30)
        with pytest.raises(SonareError):
            bank.add_zone(0, sample_index=index, vel_lo=100, vel_hi=10)
        with pytest.raises(SonareError):
            bank.add_zone(4096, sample_index=index)
        assert bank.set_count == 0


def test_add_zone_core_midi_bounds_are_named_and_accept_their_upper_edge() -> None:
    with SampleBank() as bank:
        index = bank.add_sample(_tone())
        for field, expected in (
            ("key_lo", r"key_lo"),
            ("key_hi", r"key_hi"),
            ("vel_lo", r"vel_lo"),
            ("vel_hi", r"vel_hi"),
        ):
            with pytest.raises(
                ValueError,
                match=(
                    rf"^SampleBank\.add_zone: {expected} "
                    rf"must be an integer in \[{0 if field == 'key_lo' else 1}, 127\]$"
                ),
            ):
                bank.add_zone(0, sample_index=index, **{field: 128})
            assert bank.set_count == 0
            assert bank.sample_count == 1

        bank.add_zone(0, sample_index=index, key_lo=0)
        bank.add_zone(0, sample_index=index, key_lo=127)
        bank.add_zone(0, sample_index=index, key_hi=127)
        bank.add_zone(0, sample_index=index, vel_lo=127)
        bank.add_zone(0, sample_index=index, vel_hi=127)
        assert bank.set_count == 1
        assert bank.sample_count == 1


def test_source_rate_refuses_zero_accepts_negative_and_zero_gain_takes_the_default() -> None:
    with SampleBank() as bank:
        with pytest.raises(ValueError, match="source_rate"):
            bank.add_sample(_tone(), source_rate=0.0)
        assert bank.sample_count == 0
        # A negative rate reads as the render's own rate, as in 2.0.0.
        assert bank.add_sample(_tone(), source_rate=-44100.0) == 0
        assert bank.add_sample(_tone(), source_rate=44100.0) == 1
        bank.add_zone(0, sample_index=0, gain=0.0)
        assert bank.set_count == 1
        bank.add_zone(0, sample_index=0, gain=0.5)
        assert bank.set_count == 1


def test_optional_bank_bounds_use_none_for_absence_and_refuse_explicit_zero() -> None:
    with SampleBank() as bank:
        assert bank.add_sample(_tone()) == 0
        assert bank.add_sample(_tone(220.0), root_key=None) == 1
        invalid = (0, 128, 1.5, 1e100)
        for value in invalid:
            with pytest.raises(
                ValueError,
                match=r"^SampleBank\.add_sample: root_key must be an integer in \[1, 127\]$",
            ):
                bank.add_sample(_tone(), root_key=cast(int, value))
        assert bank.sample_count == 2

        bank.add_zone(
            0,
            sample_index=0,
            key_lo=0,
            key_hi=None,
            vel_lo=None,
            vel_hi=None,
        )
        assert bank.set_count == 1
        for field in ("key_hi", "vel_lo", "vel_hi"):
            for value in invalid:
                with pytest.raises(
                    ValueError,
                    match=rf"^SampleBank\.add_zone: {field} must be an integer in \[1, 127\]$",
                ):
                    bank.add_zone(1, sample_index=0, **{field: cast(int, value)})
        assert bank.set_count == 1


def test_patch_sample_enums_reject_unknown_spellings() -> None:
    for old in ("loop-forever", "key-down", "KeyDown"):
        with pytest.raises(ValueError, match="keyDown"):
            SynthPatch(sample_loop=old)._to_c()
    with pytest.raises(ValueError, match="^sample_key_track must be one of default, on, off$"):
        SynthPatch(sample_key_track="sometimes")._to_c()


# -- the patch's sample block -----------------------------------------------


def test_patch_sample_fields_round_trip_through_the_c_struct() -> None:
    patch = SynthPatch(
        engine_mode="sample",
        sample_set=3,
        sample_level=0.75,
        sample_loop="keyDown",
        sample_start_offset=0.25,
        sample_key_track="off",
    )
    c = patch._to_c()
    assert (c.sample_set, c.sample_loop, c.sample_key_track) == (3, 3, 2)
    back = SynthPatch._from_c(c)
    assert back.sample_set == 3
    assert back.sample_level == pytest.approx(0.75)
    assert back.sample_loop == "keyDown"
    assert back.sample_start_offset == pytest.approx(0.25)
    assert back.sample_key_track == "off"

    # Set 0 is addressable without a presence bit, because only a sample patch
    # reads the block. An untouched patch spells "keep the base" as zero.
    plain = SynthPatch()._to_c()
    assert (plain.sample_set, plain.sample_loop, plain.sample_key_track) == (0, 0, 0)
    assert plain.sample_level == 0.0
    assert plain.sample_start_offset == 0.0

    for ordinal, name in enumerate(("default", "none", "continuous", "keyDown")):
        assert SynthPatch(sample_loop=name)._to_c().sample_loop == ordinal
    for ordinal, name in enumerate(("default", "on", "off")):
        assert SynthPatch(sample_key_track=name)._to_c().sample_key_track == ordinal


# -- rendering --------------------------------------------------------------


def test_bounce_through_a_sample_patch_is_audible_and_deterministic() -> None:
    with SampleBank() as bank:
        bank.add_zone(0, sample_index=bank.add_sample(_tone(), root_key=60))
        patch = _sample_patch(bank)
        audio = _render(60, patch)
        assert audio.shape == (1, 12000)
        assert np.isfinite(audio).all()
        assert _peak(audio) > 0.0
        assert np.array_equal(audio, _render(60, patch))

    # A sample patch with no bank renders silence rather than failing, the same
    # way one naming a keymap set the bank lacks does.
    assert _is_silent(_render(60, _sample_patch(None)))
    with SampleBank() as empty:
        empty.add_zone(0, sample_index=empty.add_sample(_tone()))
        assert _is_silent(_render(60, _sample_patch(empty, set_index=9)))


def test_each_binding_carries_its_own_bank() -> None:
    """Two destinations, two banks, and neither one reaches the other.

    The bank is a field of the C binding struct, so this is the capability a
    single per-call argument could not express: the loud bank must reach only
    the destination it was bound to.
    """
    project = Project()
    try:
        project.set_sample_rate(SAMPLE_RATE)
        for destination, note in ((0, 60), (1, 72)):
            _midi = project.add_midi_clip(0.0, 1.0)
            track = _midi.track_id
            clip = _midi.clip_id
            project.set_track_midi_destination(track, destination)
            project.set_midi_events(
                clip,
                [
                    ls.midi_note_on(0.0, 0, 0, note, 100),
                    ls.midi_note_off(0.5, 0, 0, note, 0),
                ],
            )

        with SampleBank() as loud, SampleBank() as silent:
            loud.add_zone(0, sample_index=loud.add_sample(_tone(), root_key=60))
            # Covers only key 60, so destination 1's note 72 finds nothing.
            silent.add_zone(0, sample_index=silent.add_sample(_tone()), key_lo=60, key_hi=60)

            def render(banks: tuple[SampleBank, SampleBank]) -> np.ndarray:
                return project.bounce(
                    synth_instruments=[
                        ProjectInstrumentBinding(
                            instrument=_sample_patch(banks[0]),
                            destination_id=0,
                        ),
                        ProjectInstrumentBinding(
                            instrument=_sample_patch(banks[1]),
                            destination_id=1,
                        ),
                    ],
                    total_frames=12000,
                    num_channels=1,
                ).channels

            # Swapping which destination gets which bank changes the render, so
            # the two banks cannot be collapsing into one shared value.
            assert not np.array_equal(render((loud, silent)), render((silent, loud)))
            # Only destination 0's note is covered either way, so both renders
            # sound; one bank reaching both would be a different peak.
            assert _peak(render((loud, silent))) > 0.0
    finally:
        project.close()


def test_an_all_absent_zone_covers_the_whole_keyboard() -> None:
    """An untouched rectangle covers every key and velocity."""
    with SampleBank() as whole:
        whole.add_zone(
            0,
            sample_index=whole.add_sample(_tone()),
            key_lo=0,
            key_hi=None,
            vel_lo=None,
            vel_hi=None,
        )
        for note in (24, 60, 96):
            assert _peak(_render(note, _sample_patch(whole))) > 0.0

    # A deliberate range sets at least one bound and is honoured exactly, so
    # the promise above cannot be swallowing one.
    with SampleBank() as narrow:
        narrow.add_zone(0, sample_index=narrow.add_sample(_tone()), key_lo=60, key_hi=60)
        assert _peak(_render(60, _sample_patch(narrow))) > 0.0
        assert _is_silent(_render(24, _sample_patch(narrow)))
        assert _is_silent(_render(96, _sample_patch(narrow)))


def _sounds(note: int, **zone: int | None) -> bool:
    """Whether a one-zone bank built from ``zone`` sounds for ``note`` at velocity 100."""
    with SampleBank() as bank:
        bank.add_zone(0, sample_index=bank.add_sample(_tone()), **zone)
        return _peak(_render(note, _sample_patch(bank))) > 0.0


def test_narrowing_one_bound_leaves_every_other_bound_whole() -> None:
    """Each bound stands alone: setting one must not collapse any of the rest.

    Each bound is represented independently: omitting an edge leaves its C
    absence sentinel in place, and setting one edge does not collapse the others.
    """
    # Notes render at velocity 100, so a velocity range that lost either end
    # shows up as silence.
    assert _sounds(60, key_lo=48) and not _sounds(24, key_lo=48)
    assert _sounds(60, key_hi=72) and not _sounds(96, key_hi=72)
    assert _sounds(60, vel_lo=64)  # an empty vel_hi would mute this
    assert not _sounds(60, vel_hi=64)  # 100 is above the ceiling


def test_none_zone_bounds_keep_their_absence_defaults() -> None:
    """None leaves sentinel-backed bounds absent while preserving their defaults."""
    assert _sounds(60, key_lo=48, key_hi=None) and not _sounds(24, key_lo=48, key_hi=None)
    assert not _sounds(60, vel_lo=None, vel_hi=64)
    assert _sounds(60, vel_lo=None, vel_hi=127)
    assert _sounds(60, vel_lo=64, vel_hi=None)


def test_zone_gain_and_patch_level_change_what_is_heard() -> None:
    with SampleBank() as loud, SampleBank() as quiet:
        loud.add_zone(0, sample_index=loud.add_sample(_tone()), gain=1.0)
        quiet.add_zone(0, sample_index=quiet.add_sample(_tone()), gain=0.25)
        loud_peak = _peak(_render(60, _sample_patch(loud)))
        assert _peak(_render(60, _sample_patch(quiet))) < loud_peak
        assert _peak(_render(60, _sample_patch(loud, sample_level=0.25))) < loud_peak


def test_a_looped_sample_outlasts_the_frames_it_holds() -> None:
    """A continuous loop keeps sounding past the sample's own length.

    The window is inside the held note, so what separates the two renders is
    the loop rather than the amplitude envelope's release.
    """
    frames = 2400  # 50 ms at 48 kHz; a note held far longer than that.
    held = slice(9600, 12000)  # 200-250 ms, four sample-lengths in.

    def render(loop_mode: str | int) -> np.ndarray:
        project = Project()
        project.set_sample_rate(SAMPLE_RATE)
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
        try:
            with SampleBank() as bank:
                index = bank.add_sample(
                    _tone(frames=frames),
                    root_key=60,
                    source_rate=float(SAMPLE_RATE),
                    loop_start=0,
                    loop_end=frames,
                    loop_mode=loop_mode,
                )
                bank.add_zone(0, sample_index=index)
                return project.bounce(
                    synth_instruments=[
                        ProjectInstrumentBinding(
                            instrument=_sample_patch(bank),
                            destination_id=0,
                        )
                    ],
                    total_frames=12000,
                    num_channels=1,
                ).channels
        finally:
            project.close()

    looped = render("continuous")
    unlooped = render("none")
    assert _peak(looped[0, held]) > 0.0
    # An order of magnitude, so a resonator or bus tail on the unlooped render
    # cannot satisfy this the way a bare inequality would.
    assert _peak(looped[0, held]) > 10.0 * _peak(unlooped[0, held])


# -- the realtime engine ----------------------------------------------------

BLOCK = 128
DESTINATION = 7


def _play_live(
    patch: SynthPatch | str,
    *,
    sample_bank: SampleBank | None = None,
    close_after_binding: SampleBank | None = None,
) -> np.ndarray:
    """Bind a sample patch to a prepared engine and render 8 blocks of one note."""
    engine = RealtimeEngine(sample_rate=48000)
    try:
        engine.prepare(SAMPLE_RATE, BLOCK, command_capacity=16, telemetry_capacity=16)
        engine.set_synth_instrument(patch, destination_id=DESTINATION, sample_bank=sample_bank)
        if close_after_binding is not None:
            close_after_binding.close()
        engine.push_midi_note_on(DESTINATION, 0, 0, 60, 100)
        silence = [[0.0] * BLOCK, [0.0] * BLOCK]
        # One block is shorter than the amp envelope's attack, so take the peak
        # across several rather than asking the first one to be audible.
        return np.concatenate([np.asarray(engine.process(silence)) for _ in range(8)], axis=1)
    finally:
        engine.close()


def test_engine_reads_the_bank_off_the_patch_like_the_bounce_does() -> None:
    with SampleBank() as bank:
        bank.add_zone(0, sample_index=bank.add_sample(_tone(), root_key=60))
        assert _peak(_play_live(_sample_patch(bank))) > 0.0
    # The same patch with no bank is accepted and renders silence, matching what
    # the bounce does.
    assert _is_silent(_play_live(_sample_patch(None)))


def test_engine_sample_bank_argument_serves_the_case_a_patch_field_cannot() -> None:
    """A bare preset-name string has no field to carry a bank, so the argument
    exists for it -- and wins over the patch's own field when both are given."""
    with SampleBank() as bank, SampleBank() as empty:
        bank.add_zone(0, sample_index=bank.add_sample(_tone(), root_key=60))
        empty.add_sample(_tone())  # a sample but no zone: nothing covers a note

        # The patch field is empty and the argument carries the real bank.
        assert _peak(_play_live(_sample_patch(empty), sample_bank=bank)) > 0.0
        # The reverse: the argument's empty bank overrides the patch's good one.
        assert _is_silent(_play_live(_sample_patch(bank), sample_bank=empty))


def test_the_engine_takes_a_share_of_the_bank() -> None:
    """Closing the caller's handle right after binding must not silence the voice.

    The engine holds a share rather than the caller's handle, so this is the
    difference between a working host and a use-after-free that happens to
    sound right on the day it is written.
    """
    bank = SampleBank()
    bank.add_zone(0, sample_index=bank.add_sample(_tone(), root_key=60))
    audio = _play_live(_sample_patch(bank), close_after_binding=bank)
    assert _peak(audio) > 0.0
    assert np.isfinite(audio).all()


def test_a_closed_bank_is_rejected_on_both_hosts() -> None:
    bank = SampleBank()
    bank.add_zone(0, sample_index=bank.add_sample(_tone()))
    bank.close()
    engine = RealtimeEngine(sample_rate=48000)
    try:
        engine.prepare(SAMPLE_RATE, BLOCK, command_capacity=16, telemetry_capacity=16)
        with raises_coded(ErrorCode.INVALID_STATE, match="SampleBank is closed"):
            engine.set_synth_instrument(_sample_patch(bank), destination_id=DESTINATION)
    finally:
        engine.close()
    with raises_coded(ErrorCode.INVALID_STATE, match="SampleBank is closed"):
        _render(60, _sample_patch(bank))


def test_the_sample_loop_mode_token_reaches_the_render() -> None:
    """``"continuous"`` loops past the sample's end; ``"none"`` does not."""
    import numpy as np

    from libsonare import Project, SampleBank, SampleDescLoopMode, SynthPatch

    sample_rate = 48000
    frames = 2400  # 50 ms, far shorter than the note, so a loop is audible past it
    tone = (0.5 * np.sin(2.0 * np.pi * 440.0 * np.arange(frames) / sample_rate)).astype(np.float32)

    def render(loop_mode: SampleDescLoopMode) -> np.ndarray:
        project = Project()
        project.set_sample_rate(sample_rate)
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
        try:
            with SampleBank() as bank:
                index = bank.add_sample(
                    tone,
                    root_key=60,
                    source_rate=float(sample_rate),
                    loop_start=0,
                    loop_end=frames,
                    loop_mode=loop_mode,
                )
                bank.add_zone(0, sample_index=index)
                out = project.bounce(
                    synth_instruments=[
                        ProjectInstrumentBinding(
                            instrument=SynthPatch(
                                engine_mode="sample", sample_set=0, sample_bank=bank
                            ),
                            destination_id=0,
                        ),
                    ],
                    total_frames=12000,
                    num_channels=1,
                ).channels
        finally:
            project.close()
        return np.asarray(out, dtype=np.float32)

    unlooped, looped = render("none"), render("continuous")
    # The sample sounded at all, and the field reaches the render.
    assert float(np.max(np.abs(unlooped))) > 0.0
    assert not np.array_equal(looped, unlooped)
    assert np.array_equal(render("none"), unlooped)
