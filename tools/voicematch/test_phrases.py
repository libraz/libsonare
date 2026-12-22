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


def test_single_key_velocity_strikes_share_the_same_four_dynamics():
    expected = (
        ("kick", 36, "Kick"),
        ("snare", 38, "Snare"),
        ("electric-snare", 40, "Electric Snare"),
        ("closed-hat", 42, "Closed hi-hat"),
        ("side-stick", 37, "Side Stick"),
        ("hand-clap", 39, "Hand Clap"),
        ("high-bongo", 60, "High Bongo"),
        ("low-bongo", 61, "Low Bongo"),
        ("mute-high-conga", 62, "Mute High Conga"),
        ("open-high-conga", 63, "Open High Conga"),
        ("low-conga", 64, "Low Conga"),
        ("high-timbale", 65, "High Timbale"),
        ("low-timbale", 66, "Low Timbale"),
        ("high-wood-block", 76, "High Wood Block"),
        ("low-wood-block", 77, "Low Wood Block"),
    )
    takes = build_takes("drums", 0)
    ids = [take.id for take in takes]
    start = ids.index("kick")
    strikes = takes[start : start + len(expected)]
    for take, (take_id, key, label) in zip(strikes, expected, strict=True):
        assert ids.count(take_id) == 1
        assert take.id == take_id
        assert take.label == f"{label} — four strikes"
        assert take.group == "Dynamics"
        assert take.sub == "velocities 48, 80, 100 and 120"
        assert take.channel == DRUM_CHANNEL
        assert take.tail_s == 1.0
        assert [(note.note, note.velocity, note.start, note.dur) for note in take.notes] == [
            (key, velocity, 0.25 + i * 0.65, 0.05) for i, velocity in enumerate((48, 80, 100, 120))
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


def test_kick_ring_and_backbeat_keep_their_notes_and_order():
    takes = build_takes("drums", 0)
    ids = [take.id for take in takes]
    assert ids[ids.index("snare-ring") + 1] == "kick-ring"
    assert ids[ids.index("ride-groove") + 1] == "backbeat"

    by_id = {take.id: take for take in takes}
    snare_ring = by_id["snare-ring"]
    kick_ring = by_id["kick-ring"]
    assert kick_ring.group == "Dynamics"
    assert kick_ring.channel == DRUM_CHANNEL
    assert kick_ring.tail_s == 1.0
    assert kick_ring.sub == snare_ring.sub
    assert [(note.note, note.velocity, note.start, note.dur) for note in kick_ring.notes] == [
        (36, velocity, 0.25 + i * 0.8, 0.7) for i, velocity in enumerate((48, 80, 100, 127))
    ]

    ride_groove = by_id["ride-groove"]
    backbeat = by_id["backbeat"]
    assert backbeat.group == "Groove"
    assert backbeat.channel == DRUM_CHANNEL
    assert backbeat.tail_s == 2.0
    assert all(note.note in (36, 38) for note in backbeat.notes)
    expected = [(36, 106, 0.3 + i * 0.25, 0.05) for i in range(16) if i % 8 in (0, 3, 4)]
    expected += [(38, 104, 0.3 + i * 0.25, 0.05) for i in range(16) if i % 8 in (2, 6)]
    assert sorted(
        (note.note, note.velocity, note.start, note.dur) for note in backbeat.notes
    ) == sorted(expected)
    assert sorted(
        (note.note, note.velocity, note.start, note.dur) for note in backbeat.notes
    ) == sorted(
        (note.note, note.velocity, note.start, note.dur)
        for note in ride_groove.notes
        if note.note in (36, 38)
    )


def test_electric_snare_ring_and_groove_reuse_snare_patterns():
    takes = build_takes("drums", 0)
    ids = [take.id for take in takes]
    assert [
        take_id
        for take_id in ids
        if take_id
        in (
            "snare-ring",
            "kick-ring",
            "electric-snare-ring",
            "side-stick-ring",
            "hand-clap-ring",
        )
    ] == [
        "snare-ring",
        "kick-ring",
        "electric-snare-ring",
        "side-stick-ring",
        "hand-clap-ring",
    ]
    assert [
        take_id
        for take_id in ids
        if take_id in ("side-stick-groove", "hand-clap-groove", "electric-groove", "groove")
    ] == ["side-stick-groove", "hand-clap-groove", "electric-groove", "groove"]
    assert ids[-1] == "groove"

    by_id = {take.id: take for take in takes}
    snare_ring = by_id["snare-ring"]
    kick_ring = by_id["kick-ring"]
    electric_ring = by_id["electric-snare-ring"]
    side_stick_ring = by_id["side-stick-ring"]
    hand_clap_ring = by_id["hand-clap-ring"]
    assert electric_ring.group == "Dynamics"
    assert electric_ring.channel == DRUM_CHANNEL
    assert electric_ring.tail_s == snare_ring.tail_s == kick_ring.tail_s == 1.0
    assert electric_ring.sub == snare_ring.sub == kick_ring.sub
    assert [(note.note, note.velocity, note.start, note.dur) for note in electric_ring.notes] == [
        (40, velocity, 0.25 + i * 0.8, 0.7) for i, velocity in enumerate((48, 80, 100, 127))
    ]
    for take, note_number in ((side_stick_ring, 37), (hand_clap_ring, 39)):
        assert take.group == electric_ring.group == "Dynamics"
        assert take.channel == electric_ring.channel == DRUM_CHANNEL
        assert take.tail_s == electric_ring.tail_s == 1.0
        assert take.sub == electric_ring.sub
        assert [(note.note, note.velocity, note.start, note.dur) for note in take.notes] == [
            (note_number, velocity, 0.25 + i * 0.8, 0.7)
            for i, velocity in enumerate((48, 80, 100, 127))
        ]

    groove = by_id["groove"]
    electric_groove = by_id["electric-groove"]
    assert electric_groove.group == groove.group == "a real line"
    assert electric_groove.channel == groove.channel == DRUM_CHANNEL
    assert electric_groove.tail_s == groove.tail_s == 3.5
    assert [(note.note, note.velocity, note.start, note.dur) for note in electric_groove.notes] == [
        (40 if note.note == 38 else note.note, note.velocity, note.start, note.dur)
        for note in groove.notes
    ]


def test_side_stick_and_hand_clap_grooves_reuse_basic_groove():
    takes = build_takes("drums", 0)
    by_id = {take.id: take for take in takes}
    groove = by_id["groove"]
    for take_id, note_number in (("side-stick-groove", 37), ("hand-clap-groove", 39)):
        take = by_id[take_id]
        assert take.group == groove.group == "a real line"
        assert take.channel == groove.channel == DRUM_CHANNEL
        assert take.tail_s == groove.tail_s == 3.5
        assert [(note.note, note.velocity, note.start, note.dur) for note in take.notes] == [
            (note_number if note.note == 38 else note.note, note.velocity, note.start, note.dur)
            for note in groove.notes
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


def test_percussion_roll_holdouts_share_timing_and_keep_patterns():
    takes = build_takes("drums", 0)
    ids = [take.id for take in takes]
    roll_ids = ["wood-block-roll", "bongo-roll", "conga-roll", "timbale-roll"]
    assert ids[ids.index("hh-sixteenths") + 1 : ids.index("snare-flam")] == roll_ids

    expected_velocities = [
        105,
        65,
        84,
        62,
        110,
        76,
        90,
        70,
        115,
        82,
        97,
        68,
        120,
        78,
        96,
        80,
    ]
    for take_id, label, sub, keys in (
        ("wood-block-roll", "Wood block roll", "alternating sixteenths", (76, 77)),
        ("bongo-roll", "Bongo roll", "alternating sixteenths", (60, 61)),
        ("conga-roll", "Conga roll", "muted and open sixteenths", (63, 62, 62, 64, 63, 62, 64, 63)),
        ("timbale-roll", "Timbale roll", "alternating sixteenths", (65, 66)),
    ):
        roll = next(take for take in takes if take.id == take_id)
        assert roll.label == label
        assert roll.sub == sub
        assert roll.group == "at speed"
        assert roll.channel == DRUM_CHANNEL
        assert roll.tail_s == 1.0
        assert [(note.note, note.velocity, note.start, note.dur) for note in roll.notes] == [
            (keys[i % len(keys)], velocity, 0.25 + i * 0.125, 0.05)
            for i, velocity in enumerate(expected_velocities)
        ]


def test_cymbal_sustains_and_ride_patterns_keep_note_lengths():
    takes = build_takes("drums", 0)
    selected_ids = {"cymbal-wash", "cymbal-ride", "crash-ring", "ride-pattern"}
    selected = [take for take in takes if take.id in selected_ids]
    assert [take.id for take in selected] == [
        "cymbal-wash",
        "cymbal-ride",
        "crash-ring",
        "ride-pattern",
    ]

    crash_ring, ride_pattern = selected[2:]
    assert crash_ring.group == ride_pattern.group == "the long tail"
    assert crash_ring.channel == ride_pattern.channel == DRUM_CHANNEL
    assert crash_ring.tail_s == 1.2
    assert ride_pattern.tail_s == 2.0
    assert [(n.note, n.velocity, n.start, n.dur) for n in crash_ring.notes] == [
        (49, 100, 0.3, 3.0),
        (57, 100, 3.8, 3.0),
    ]
    assert [(n.note, n.velocity, n.start, n.dur) for n in ride_pattern.notes] == [
        (key, 108 if i % 4 == 0 else 78, 0.3 + key_index * 3.5 + i * 0.25, 0.2)
        for key_index, key in enumerate((51, 59))
        for i in range(8)
    ]


def test_ride_ring_and_hats_to_ride_groove_keep_their_events():
    takes = build_takes("drums", 0)
    ids = [take.id for take in takes]
    assert ids[ids.index("ride-pattern") + 1] == "ride-ring"
    assert ids[ids.index("break") + 1] == "ride-groove"

    by_id = {take.id: take for take in takes}
    ride_ring = by_id["ride-ring"]
    assert ride_ring.group == "the long tail"
    assert ride_ring.channel == DRUM_CHANNEL
    assert ride_ring.tail_s == 1.2
    assert [(note.note, note.velocity, note.start, note.dur) for note in ride_ring.notes] == [
        (51, 100, 0.3, 3.0),
        (59, 100, 3.8, 3.0),
    ]

    ride_groove = by_id["ride-groove"]
    assert ride_groove.group == "Groove"
    assert ride_groove.channel == DRUM_CHANNEL
    assert ride_groove.tail_s == 2.0
    expected = [
        (42 if i < 8 else 51, 100 if i % 2 == 0 else 74, 0.3 + i * 0.25, 0.2) for i in range(16)
    ]
    expected += [(36, 106, 0.3 + i * 0.25, 0.05) for i in range(16) if i % 8 in (0, 3, 4)]
    expected += [(38, 104, 0.3 + i * 0.25, 0.05) for i in range(16) if i % 8 in (2, 6)]
    assert sorted(
        (note.note, note.velocity, note.start, note.dur) for note in ride_groove.notes
    ) == sorted(expected)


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


def test_hand_drum_pairs_play_their_keys_in_order_before_hand_percussion():
    takes = build_takes("drums", 0)
    ids = [take.id for take in takes]
    pair_ids = ["bongo-pair", "conga-pair", "timbale-pair", "agogo-pair", "wood-block-pair"]
    start = ids.index("hand-clap-ring") + 1
    assert ids[start : start + len(pair_ids) + 2] == pair_ids + ["timbale-length", "hh-sixteenths"]
    assert ids.index("wood-block-pair") < ids.index("hand-perc")

    specs = (
        ("bongo-pair", "Bongos — high then low", (60, 61)),
        ("conga-pair", "Congas — mute high, open high and low", (62, 63, 64)),
        ("timbale-pair", "Timbales — high then low", (65, 66)),
        ("agogo-pair", "Agogos — high then low", (67, 68)),
        ("wood-block-pair", "Wood blocks — high then low", (76, 77)),
    )
    for take_id, label, keys in specs:
        take = next(take for take in takes if take.id == take_id)
        assert take.label == label
        assert take.group == "Dynamics"
        assert take.sub == "all keys in order at 64, then 100, then 120"
        assert take.channel == DRUM_CHANNEL
        assert take.tail_s == 1.0
        expected = [
            (key, velocity, 0.25 + index * 0.6, 0.45)
            for index, (key, velocity) in enumerate(
                (key, velocity) for velocity in (64, 100, 120) for key in keys
            )
        ]
        assert [(note.note, note.velocity, note.start, note.dur) for note in take.notes] == expected


def test_timbale_note_length_probe_uses_three_note_lengths():
    takes = build_takes("drums", 0)
    take = next(item for item in takes if item.id == "timbale-length")
    assert take.label == "Timbales — note length"
    assert take.group == "Dynamics"
    assert take.sub == "50, 150, 450 ms"
    assert take.channel == DRUM_CHANNEL
    assert take.tail_s == 1.0
    assert [(n.note, n.velocity, n.start, n.dur) for n in take.notes] == [
        (key, 100, 0.25 + 0.8 * (i + 3 * j), duration)
        for j, key in enumerate((65, 66))
        for i, duration in enumerate((0.05, 0.15, 0.45))
    ]
