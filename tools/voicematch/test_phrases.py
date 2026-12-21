"""The phrase sets: that every voice has one, and that it is playable."""

from __future__ import annotations

import itertools
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))

from phrases import (
    DRUM_CHANNEL,
    GENERIC_SETS,
    TAKE_SETS,
    build_takes,
    is_drum_set,
    take_set_for,
)
from toneclass import ToneClass

ALL_PROGRAMS = range(128)


def test_every_tone_class_has_a_generic_set():
    """A class with no set is a program the audition index cannot list.

    The index is the library's bank rather than the capture list, so a program
    that resolves to nothing is not a gap in one page — it is a program that
    cannot be auditioned at all.
    """
    assert set(GENERIC_SETS) == set(ToneClass)
    for name in GENERIC_SETS.values():
        assert name in TAKE_SETS


def test_every_program_resolves_to_a_set_that_exists():
    for program in ALL_PROGRAMS:
        assert take_set_for(program) in TAKE_SETS
    assert take_set_for(0, drum_note=38) == "drums"


@pytest.mark.parametrize("name", sorted(TAKE_SETS))
def test_a_set_is_playable_for_every_program(name):
    """Built across the whole bank, because a generic set fills its notes in.

    A register table entry near the top of the compass plus a phrase that
    reaches up an octave is how a set produces a note number MIDI has no room
    for — which renders as silence on one side and a transposition on the
    other, and looks like a voicing difference.
    """
    for program in ALL_PROGRAMS:
        phrases = build_takes(name, program)
        assert phrases, f"{name} produced no takes for program {program}"
        ids = [t.id for t in phrases]
        assert len(ids) == len(set(ids)), f"{name} repeats a take id"
        for take in phrases:
            assert take.notes, f"{name}/{take.id} has no notes"
            assert take.duration() > 0.0
            for note in take.notes:
                assert 0 <= note.note <= 127, f"{name}/{take.id} plays note {note.note}"
                assert 1 <= note.velocity <= 127
                assert note.start >= 0.0 and note.dur > 0.0
            for when, cc, value in take.cc_events:
                assert when >= 0.0 and 0 <= cc <= 127 and 0 <= value <= 127


def test_only_the_kit_set_is_on_the_drum_channel():
    """The channel is what makes a note number an instrument rather than a pitch.

    A melodic set that reached channel 10 would play the kit at every note it
    names, at the right length and the right level, and nothing would report it.
    """
    assert is_drum_set("drums")
    for name in TAKE_SETS:
        if name == "drums":
            continue
        assert not is_drum_set(name), f"{name} writes on the drum channel"


def test_a_generic_set_follows_the_program_compass():
    """The point of a generic set: a piccolo and a contrabass get their own notes."""
    piccolo = build_takes("sustained", 72)
    contrabass = build_takes("sustained", 43)
    lowest = min(n.note for t in piccolo for n in t.notes)
    highest = max(n.note for t in contrabass for n in t.notes)
    assert lowest > highest


def test_the_drum_set_stays_on_channel_ten():
    for take in build_takes("drums", 0):
        assert take.channel == DRUM_CHANNEL


def test_electric_snare_joins_the_single_key_velocity_strikes():
    takes = build_takes("drums", 0)
    expected_ids = ["kick", "snare", "electric-snare", "closed-hat"]
    selected = [take for take in takes if take.id in set(expected_ids)]
    assert [take.id for take in selected] == expected_ids

    electric_snare = selected[2]
    assert electric_snare.label == "Electric Snare — four strikes"
    assert electric_snare.group == "Dynamics"
    assert electric_snare.sub == "velocities 48, 80, 100 and 120"
    assert electric_snare.channel == DRUM_CHANNEL
    assert [(note.note, note.velocity, note.start, note.dur) for note in electric_snare.notes] == [
        (40, velocity, 0.25 + i * 0.65, 0.05) for i, velocity in enumerate((48, 80, 100, 120))
    ]


def test_snare_ring_holds_key_38_before_note_off():
    takes = build_takes("drums", 0)
    snare_ring = next(take for take in takes if take.id == "snare-ring")
    assert [take.id for take in takes if take.id in ("snare", "snare-ring")] == [
        "snare",
        "snare-ring",
    ]
    assert snare_ring.channel == DRUM_CHANNEL
    assert [(note.note, note.velocity, note.start, note.dur) for note in snare_ring.notes] == [
        (38, velocity, 0.25 + i * 0.8, 0.7) for i, velocity in enumerate((48, 80, 100, 127))
    ]


def test_hi_hat_pedal_and_held_choke_probes_keep_their_note_offs():
    takes = build_takes("drums", 0)
    selected_ids = {"hh-choke", "hh-held", "hh-pedal", "hh-sixteenths"}
    selected = [take for take in takes if take.id in selected_ids]
    assert [take.id for take in selected] == ["hh-choke", "hh-held", "hh-pedal", "hh-sixteenths"]

    hh_held, hh_pedal = selected[1:3]
    assert hh_held.channel == hh_pedal.channel == DRUM_CHANNEL
    assert hh_held.group == "the mute group"
    assert hh_pedal.group == "Dynamics"
    assert hh_held.tail_s == 1.5
    assert hh_pedal.tail_s == 1.0
    assert [(n.note, n.velocity, n.start, n.dur) for n in hh_held.notes] == [
        (46, 110, 0.3, 1.3),
        (46, 110, 2.0, 1.3),
        (42, 100, 2.5, 0.5),
        (46, 110, 3.7, 1.3),
        (44, 90, 4.2, 0.5),
    ]
    assert [(n.note, n.velocity, n.start, n.dur) for n in hh_pedal.notes] == [
        (44, velocity, 0.25 + i * 0.65, 0.5) for i, velocity in enumerate((48, 80, 100, 120))
    ]


def test_tom_fill_descends_in_standard_kit_pitch_order():
    tom_fill = next(take for take in build_takes("drums", 0) if take.id == "tom-fill")
    assert tom_fill.channel == DRUM_CHANNEL
    assert [(note.note, note.velocity, note.start, note.dur) for note in tom_fill.notes] == [
        (note_number, 104, 0.3 + i * 0.22, 0.75)
        for i, note_number in enumerate((50, 48, 47, 45, 43, 41))
    ]


def test_the_kit_adds_struck_notes_and_a_syncopated_break():
    takes = build_takes("drums", 0)
    ids = [take.id for take in takes]
    assert {
        "hh-choke",
        "hh-sixteenths",
        "snare-flam",
        "tom-fill",
        "hand-perc",
        "cymbal-wash",
        "cymbal-ride",
        "groove",
    } <= set(ids)
    new_ids = ["kick", "snare", "electric-snare", "closed-hat", "break"]
    assert all(take_id in ids for take_id in new_ids)
    assert all(ids.index(take_id) < ids.index("groove") for take_id in new_ids)
    assert ids[-1] == "groove"
    assert len(ids) == len(set(ids))

    by_id = {take.id: take for take in takes}
    for take_id, note_number in (("kick", 36), ("snare", 38), ("closed-hat", 42)):
        take = by_id[take_id]
        assert take.group == "Dynamics"
        assert take.channel == DRUM_CHANNEL
        assert [(note.note, note.velocity, note.start, note.dur) for note in take.notes] == [
            (note_number, velocity, 0.25 + i * 0.65, 0.05)
            for i, velocity in enumerate((48, 80, 100, 120))
        ]

    break_take = by_id["break"]
    assert break_take.group == "Groove"
    assert break_take.channel == DRUM_CHANNEL
    hats = sorted(
        (note.start, note.note, note.velocity) for note in break_take.notes if note.note in (42, 46)
    )
    open_hat_index = next(i for i, (_, note, _) in enumerate(hats) if note == 46)
    assert hats[open_hat_index] == pytest.approx((0.35 + 14 * 0.125, 46, 64))
    assert hats[open_hat_index + 1] == pytest.approx((0.35 + 16 * 0.125, 42, 90))

    ghost_snare = next(note for note in break_take.notes if note.note == 38 and note.velocity == 55)
    assert ghost_snare.start == pytest.approx(0.35 + 7 * 0.125)
    offbeat_kick = next(
        note
        for note in break_take.notes
        if note.note == 36 and note.start == pytest.approx(0.35 + 3 * 0.125)
    )
    assert offbeat_kick.velocity == 85


@pytest.mark.parametrize("name", sorted(TAKE_SETS))
def test_a_set_keeps_each_group_in_one_run(name):
    """Takes sharing a group are adjacent, in every set and with the music take.

    The listening page opens a heading whenever the group changes, so a group
    that reappears after another one has intervened prints its heading twice
    with different takes under each — two headings that read as two subjects and
    are one.
    """
    for program in (0, 6, 40, 73):
        seen: list[str] = []
        for take in build_takes(name, program, music="bwv846-prelude"):
            if not take.group:
                continue
            if seen and seen[-1] == take.group:
                continue
            assert take.group not in seen, (
                f"{name}/{program}: group {take.group!r} reappears after {seen[-1]!r}"
            )
            seen.append(take.group)


#: The cymbals GM lays out on the standard kit. Written here rather than read
#: from a capture: a take set has no capture, and what the kit HAS is the spec's
#: answer while what a capture holds is one product's.
GM_CYMBALS = (49, 51, 52, 53, 55, 57, 59)


def test_the_kit_set_strikes_every_cymbal_the_map_names():
    """A candidate is recorded against a drum note and judged by listening to a
    take. A cymbal no take strikes is a setting that cannot be listened to at
    all — which is not a weaker page, it is the mechanism missing."""
    struck = {n.note for take in build_takes("drums", 0) for n in take.notes}
    assert not set(GM_CYMBALS) - struck


def test_no_plate_blooms_into_the_next_one():
    """The split exists because the washes overlap otherwise, so the thing that
    makes it worth having is the spacing, not the note list."""
    plates = next(t for t in build_takes("drums", 0) if t.id == "cymbal-wash")
    starts = sorted(n.start for n in plates.notes)
    assert all(b - a >= 3.0 for a, b in itertools.pairwise(starts))
