"""Behaviours of the released 2.0.0 C library that a Python caller still observes.

Each case asserts the 2.0.0 result with its own values: a sample bank that keeps
growing after it is bound, zones whose velocity ranges overlap, a negative source
rate, documents that load with warnings, a scene whose routing closes a cycle,
and the one-shot effects and features that took inputs a later revision refused.
"""

from __future__ import annotations

import json
from pathlib import Path

import numpy as np
import pytest

import libsonare as ls
from libsonare import (
    EngineMidiClipSchedule,
    EngineMidiEvent,
    ErrorCode,
    Mixer,
    PolyphonicAnalysis,
    Project,
    RealtimeEngine,
    SampleBank,
    SonareError,
    SynthPatch,
)

from ._helpers import LIB_AVAILABLE, raises_coded

pytestmark = pytest.mark.skipif(not LIB_AVAILABLE, reason="libsonare shared library is not built")

RATE = 48000
BLOCK = 128
DESTINATION = 7


def _tone(amplitude: float, frames: int = 4800, freq: float = 440.0) -> np.ndarray:
    return (amplitude * np.sin(2.0 * np.pi * freq * np.arange(frames) / RATE)).astype(np.float32)


def _engine_with_bank(bank: SampleBank) -> RealtimeEngine:
    engine = RealtimeEngine(sample_rate=RATE)
    engine.prepare(RATE, BLOCK, command_capacity=16, telemetry_capacity=16)
    patch = SynthPatch(engine_mode="sample", sample_set=0, sample_bank=bank)
    engine.set_synth_instrument(patch, destination_id=DESTINATION)
    return engine


def _play(engine: RealtimeEngine, key: int, velocity: int = 100, blocks: int = 6) -> np.ndarray:
    engine.push_midi_note_on(DESTINATION, 0, 0, key, velocity)
    silence = [[0.0] * BLOCK, [0.0] * BLOCK]
    audio = np.concatenate([np.asarray(engine.process(silence)) for _ in range(blocks)], axis=1)
    engine.push_midi_note_off(DESTINATION, 0, 0, key, 0)
    for _ in range(blocks):
        engine.process(silence)
    return audio


def _peak(audio: np.ndarray) -> float:
    return float(np.max(np.abs(audio)))


# -- sample bank ------------------------------------------------------------


def test_a_sample_added_after_binding_sounds_from_the_next_block() -> None:
    bank = SampleBank()
    bank.add_zone(0, sample_index=bank.add_sample(_tone(0.5), root_key=60), key_lo=60, key_hi=60)
    engine = _engine_with_bank(bank)
    try:
        # Key 72 is not in the bank the engine was bound with.
        assert _peak(_play(engine, 72)) < 1e-6
        index = bank.add_sample(_tone(0.5), root_key=72)
        bank.add_zone(0, sample_index=index, key_lo=72, key_hi=72)
        assert _peak(_play(engine, 72)) > 0.01
        # The engine's share outlives the caller's handle.
        bank.close()
        assert _peak(_play(engine, 72)) > 0.01
    finally:
        engine.close()


def test_zones_with_nested_velocity_ranges_crossfade() -> None:
    def peak_with(zones: list[tuple[float, dict[str, int]]], velocity: int) -> float:
        with SampleBank() as bank:
            for amplitude, bounds in zones:
                index = bank.add_sample(_tone(amplitude), root_key=60)
                bank.add_zone(0, sample_index=index, **bounds)
            engine = _engine_with_bank(bank)
            try:
                return _peak(_play(engine, 60, velocity))
            finally:
                engine.close()

    quiet = peak_with([(0.2, {})], 70)
    loud = peak_with([(0.6, {})], 70)
    both = peak_with([(0.2, {}), (0.6, {"vel_lo": 40, "vel_hi": 100})], 70)
    # At velocity 70 the nested zone weighs half, so the output is the mean of the two.
    assert loud == pytest.approx(3.0 * quiet, rel=0.02)
    assert both == pytest.approx((quiet + loud) / 2.0, rel=0.05)


def test_a_negative_source_rate_is_read_as_the_render_rate() -> None:
    def render(source_rate: float | None) -> np.ndarray:
        with SampleBank() as bank:
            index = bank.add_sample(_tone(0.5), root_key=60, source_rate=source_rate)
            assert index == 0
            bank.add_zone(0, sample_index=index)
            engine = _engine_with_bank(bank)
            try:
                return _play(engine, 60)
            finally:
                engine.close()

    assert _peak(render(None)) > 0.01
    np.testing.assert_array_equal(render(-22050.0), render(None))


# -- documents --------------------------------------------------------------

_CYCLIC_SCENE = {
    "version": 2,
    "strips": [{"id": "a"}, {"id": "b"}],
    "connections": [
        {"source": "a", "destination": "b"},
        {"source": "b", "destination": "a"},
    ],
}


def test_a_scene_whose_routing_closes_a_cycle_loads_and_reads_back() -> None:
    project = Project()
    try:
        project.set_mixer_scene(_CYCLIC_SCENE)
        scene = project.mixer_scene()
        assert scene is not None
        assert {(c["source"], c["destination"]) for c in scene["connections"]} == {
            ("a", "b"),
            ("b", "a"),
        }
    finally:
        project.close()


def test_a_mixer_built_from_a_cyclic_scene_fails_to_compile_as_an_invalid_state() -> None:
    with raises_coded(ErrorCode.INVALID_STATE):
        Mixer.from_json(json.dumps(_CYCLIC_SCENE), sample_rate=RATE)


@pytest.mark.parametrize("layout", ["mono", "5.1", "7.1"])
def test_a_strip_keeps_a_non_stereo_source_layout(layout: str) -> None:
    project = Project()
    try:
        project.set_mixer_scene({"version": 2, "strips": [{"id": "a", "sourceLayout": layout}]})
        scene = project.mixer_scene()
        assert scene is not None
        assert scene["strips"][0]["sourceLayout"] == layout
    finally:
        project.close()


def test_a_position_beyond_1e12_ppq_loads_with_a_warning() -> None:
    document = (
        '{"version":7,"sources":[{"id":1,"kind":"audio"}],"tracks":[{"id":1}],'
        '"clips":[{"id":1,"trackId":1,"sourceId":1,"startPpq":2e12,"lengthPpq":3e12}]}'
    )
    result = Project.from_json_with_diagnostics(document)
    try:
        assert "ppq_beyond_public_range" in result.diagnostics
        clips = result.project.clips()
        assert len(clips) == 1
        assert clips[0].start_ppq == 2e12
        assert clips[0].length_ppq == 3e12
    finally:
        result.project.close()


def test_a_midi_event_word_outside_the_uint32_range_is_clamped_with_a_warning() -> None:
    word0 = 0x20903C64
    document = (
        '{"version":7,"sources":[{"id":1,"kind":"midi","name":""}],'
        '"tracks":[{"id":1,"kind":"midi"}],'
        '"clips":[{"id":3,"trackId":1,"sourceId":1,"lengthPpq":1}],'
        f'"midiContent":{{"3":[{{"ppq":0.0,"word0":{word0}.0,"word1":5000000000.0}}]}}}}'
    )
    result = Project.from_json_with_diagnostics(document)
    try:
        assert "midi_word_out_of_range" in result.diagnostics
    finally:
        result.project.close()


def test_a_synth_patch_the_bounce_would_refuse_loads_with_a_warning() -> None:
    document = (
        '{"version":7,"instruments":[{"destinationId":3,"kind":"synth","synth":'
        '{"preset":"nope","fields":{},"engineParams":{},"modRoutings":[],'
        '"useGmPrograms":false}}]}'
    )
    result = Project.from_json_with_diagnostics(document)
    try:
        assert "invalid_synth_patch: instruments[0].synth" in result.diagnostics
    finally:
        result.project.close()


def test_add_clip_stores_a_clip_whose_source_kind_its_track_does_not_hold() -> None:
    project = Project()
    try:
        track = project.add_track("audio")
        clip = project.add_clip(track, 0.0, 1.0, is_midi=True)
        assert clip != 0
        assert [c.id for c in project.clips()] == [clip]
        project.remove_clip(clip)
        assert project.clips() == []
    finally:
        project.close()


# -- insert settings with two spellings -------------------------------------


def _plate_scene(params: dict[str, float]) -> dict[str, object]:
    return {
        "version": 2,
        "strips": [
            {"id": "s", "inserts": [{"processor": "effects.reverb.plate", "params": params}]}
        ],
    }


def test_an_insert_given_both_spellings_reads_the_preferred_one_and_warns() -> None:
    mixer = Mixer.from_json(
        json.dumps(_plate_scene({"decaySec": 2.0, "decay": 0.5})), sample_rate=RATE
    )
    try:
        assert mixer.scene_warnings() == [
            "strips[0].inserts[0].params.decay is ignored because "
            "strips[0].inserts[0].params.decaySec is given"
        ]
    finally:
        mixer.close()


def test_a_project_document_carrying_both_spellings_reports_insert_param_ignored() -> None:
    source = Project()
    try:
        source.set_mixer_scene(_plate_scene({"decaySec": 2.0, "decay": 0.5}))
        document = source.to_json()
    finally:
        source.close()
    result = Project.from_json_with_diagnostics(document)
    try:
        assert result.diagnostics == (
            "insert_param_ignored: scene.strips[0].inserts[0].params.decay is ignored because "
            "scene.strips[0].inserts[0].params.decaySec is given"
        )
    finally:
        result.project.close()


def test_the_realtime_dereverb_insert_lists_wpe_enabled() -> None:
    names = [info.name for info in ls.mastering_insert_param_info("repair.dereverbClassical")]
    assert "wpeEnabled" in names


# -- one-shot effects and features ------------------------------------------


def test_phase_vocoder_sizes_its_output_from_the_float_quotient() -> None:
    # 1001 / 0.7f is 1430.00002 exactly; the float division rounds it to 1430.
    samples = (0.2 * np.sin(2.0 * np.pi * 440.0 * np.arange(1001) / 22050.0)).astype(np.float32)
    out = ls.phase_vocoder(samples, 22050, 0.7, 256, 64)
    assert len(out) == 1430


def test_path_enhance_takes_a_window_longer_than_the_matrix() -> None:
    out = ls.segment_path_enhance(np.eye(4, dtype=np.float32), 100, 2, None, 3)
    assert out.shape == (4, 4)
    assert np.isfinite(out).all()


def test_poly_features_fits_an_order_beyond_the_bin_count() -> None:
    samples = (0.5 * np.sin(2.0 * np.pi * 440.0 * np.arange(22050) / 22050.0)).astype(np.float32)
    out = ls.poly_features(samples, 22050, 16, 8, 12)
    assert out.shape[0] == 13
    assert out.shape[1] > 0
    assert np.isfinite(out).all()


@pytest.mark.skipif(
    LIB_AVAILABLE and ls.capabilities().features.ffmpeg,
    reason="the library decodes this format through FFmpeg",
)
def test_the_channel_count_of_a_format_without_a_decoder_is_an_invalid_format(
    tmp_path: Path,
) -> None:
    path = tmp_path / "no_decoder.flac"
    path.write_bytes(b"fLaC" + bytes(12))
    with raises_coded(ErrorCode.INVALID_FORMAT):
        ls.Audio.file_num_channels(str(path))


def test_an_empty_tag_buffer_is_an_invalid_format() -> None:
    with raises_coded(ErrorCode.INVALID_FORMAT):
        ls.read_audio_tags(b"")


@pytest.mark.parametrize("format_name", ["opus", "m4a"])
@pytest.mark.parametrize("channels", [3, 4, 5, 7])
def test_opus_and_m4a_take_three_four_five_and_seven_channels_to_the_encoder(
    format_name: str, channels: int
) -> None:
    planes = np.full((channels, 4800), 0.1, dtype=np.float32)
    try:
        encoded = ls.encode_audio(planes, 48000, format_name)
    except SonareError as error:
        if error.code == int(ErrorCode.NOT_SUPPORTED):
            pytest.skip(f"{format_name} is not built into this library")
        # v2.0.0 hands these counts to the encoder; an Opus encoder that cannot map one fails there.
        if format_name == "opus" and error.code == int(ErrorCode.ENCODE_FAILED):
            return
        raise
    assert len(encoded) > 0


# -- polyphony, vocal state, engine clips -----------------------------------


def test_a_polyphonic_note_edit_render_would_refuse_is_stored_and_render_refuses_it() -> None:
    rate = 44100
    t = np.arange(rate // 2) / rate
    samples = sum((0.25 / h) * np.sin(2.0 * np.pi * 329.6276 * h * t) for h in range(1, 11))
    with PolyphonicAnalysis.analyze(np.asarray(samples, dtype=np.float32), rate) as analysis:
        assert analysis.note_count >= 1
        analysis.set_note_edit(0, ls.NoteEdit(gain_db=1000.0))
        with pytest.raises(SonareError):
            analysis.render()


def test_restoring_a_vocal_state_against_other_audio_is_an_invalid_state() -> None:
    from libsonare.vocal_edit import VocalAnalysisInput, VocalEditSession

    rate = 16_000
    source = (0.25 * np.sin(2.0 * np.pi * 440.0 * np.arange(4096) / rate)).astype(np.float32)
    analysis = VocalAnalysisInput(
        frame_origin_sample=0.0,
        samples_per_frame=128.0,
        frame_length_samples=256,
        f0_hz=np.full(33, 440.0, dtype=np.float32),
        voiced=np.ones(33, dtype=np.uint8),
        algorithm_id="host",
        algorithm_version=1,
    )
    session = VocalEditSession(source, rate, analysis=analysis)
    try:
        state = session.export_state()
    finally:
        session.close()
    other = source.copy()
    other[0] += 0.5
    with raises_coded(ErrorCode.INVALID_STATE):
        VocalEditSession.restore(other, rate, state)


def test_a_midi_clip_event_accepts_every_explicit_word_count_and_zero() -> None:
    engine = RealtimeEngine(sample_rate=RATE)
    try:
        engine.prepare(RATE, BLOCK, command_capacity=16, telemetry_capacity=16)
        for word_count in (0, 1, 2, 3, 4):
            event = EngineMidiEvent(render_frame=0, word0=0x40903C00, word_count=word_count)
            engine.set_midi_clips(
                [
                    EngineMidiClipSchedule(
                        events=[event],
                        id=1,
                        track_id=1,
                        destination_id=DESTINATION,
                        length_samples=BLOCK,
                    )
                ]
            )
    finally:
        engine.close()


# -- rows a Python caller cannot reach --------------------------------------


@pytest.mark.skip(reason="assist requests are not exposed by the Python binding")
def test_an_assist_request_ignores_keys_it_does_not_read() -> None:
    raise AssertionError("unreachable")


@pytest.mark.skip(reason="the facade refuses a loop whose end does not follow its start first")
def test_a_loop_whose_end_does_not_follow_its_start_reads_back_as_zero() -> None:
    raise AssertionError("unreachable")


@pytest.mark.skip(reason="the segment matrix ceiling needs a multi-gigabyte input to cross")
def test_the_segment_matrix_ceiling_is_the_int_range() -> None:
    raise AssertionError("unreachable")
