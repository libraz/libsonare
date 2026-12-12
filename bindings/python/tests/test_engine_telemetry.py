"""Realtime engine telemetry tests: meter and scope records, counts and error ordinals."""

from __future__ import annotations

import ctypes
import math
from dataclasses import FrozenInstanceError, fields
from typing import get_args

import numpy as np
import pytest

from libsonare import (
    AutomationPoint,
    CapturePunch,
    EngineCaptureStatus,
    EngineClip,
    EngineGraphConnection,
    EngineGraphNode,
    EngineGraphParameterBinding,
    EngineGraphSpec,
    EngineInputMonitorInput,
    EngineMarker,
    EngineMetronomeConfig,
    EngineTelemetryError,
    ErrorCode,
    ParameterInfo,
    RealtimeEngine,
    ScopeTelemetryRecord,
    SonareError,
    SonareValueError,
)

from ._helpers import scene_strip


def test_capture_status_is_a_frozen_exported_record() -> None:
    status = EngineCaptureStatus(100, True, False, "output", 9, 16)
    assert [field.name for field in fields(status)] == [
        "captured_frames",
        "armed",
        "punch_enabled",
        "source",
        "record_offset_samples",
        "dropped_frames",
    ]
    assert status.dropped_frames == 16
    with pytest.raises(FrozenInstanceError):
        status.dropped_frames = 3  # type: ignore[misc]


@pytest.mark.parametrize("dropped_frames", [(1 << 40) + 3, (1 << 40) + 17])
def test_capture_status_preserves_uint64_dropped_frame_count(
    monkeypatch: pytest.MonkeyPatch, dropped_frames: int
) -> None:
    from libsonare import _engine_io

    class FakeCaptureLibrary:
        def sonare_engine_capture_status(self, handle: ctypes.c_void_p, out: object) -> int:
            record = out._obj  # type: ignore[attr-defined]
            record.captured_frames = 100
            record.armed = 1
            record.punch_enabled = 0
            record.source = 0
            record.record_offset_samples = 0
            record.dropped_frames = dropped_frames
            return 0

    fake = FakeCaptureLibrary()
    monkeypatch.setattr(_engine_io, "_get_lib", lambda: fake)
    engine = object.__new__(RealtimeEngine)
    engine._handle = ctypes.c_void_p(1)
    assert engine.capture_status().dropped_frames == dropped_frames
    engine._handle = None


@pytest.mark.parametrize("reports", [(0, 2, 3), (0, 32, 48)])
def test_capture_status_keeps_cumulative_dropped_frames_across_blocks(
    monkeypatch: pytest.MonkeyPatch, reports: tuple[int, ...]
) -> None:
    from libsonare import _engine_io

    class FakeCaptureLibrary:
        next_report = 0

        def sonare_engine_capture_status(self, handle: ctypes.c_void_p, out: object) -> int:
            record = out._obj  # type: ignore[attr-defined]
            record.captured_frames = 128
            record.dropped_frames = reports[self.next_report]
            record.armed = 1
            record.punch_enabled = 0
            record.source = 0
            record.record_offset_samples = 0
            self.next_report += 1
            return 0

    fake = FakeCaptureLibrary()
    monkeypatch.setattr(_engine_io, "_get_lib", lambda: fake)
    engine = object.__new__(RealtimeEngine)
    engine._handle = ctypes.c_void_p(1)
    statuses = [engine.capture_status() for _ in reports]
    assert tuple(status.dropped_frames for status in statuses) == reports
    engine._handle = None


def test_capture_status_accumulates_real_dropped_frames_across_blocks() -> None:
    with RealtimeEngine(sample_rate=48000, max_block_size=16) as engine:
        engine.configure_capture(capacity_frames=4, num_channels=1, source="input")
        engine.arm_capture()
        engine.play()
        block = [[0.25] * 8]

        engine.process(block)
        first = engine.capture_status()
        assert first.captured_frames == 4
        assert first.dropped_frames == 4

        engine.process(block)
        second = engine.capture_status()
        assert second.captured_frames == 4
        assert second.dropped_frames == 12

        engine.arm_capture(False)
        engine.reset_capture()
        reset = engine.capture_status()
        assert reset.dropped_frames == 0


def test_engine_counter_readers_preserve_uint64_values(monkeypatch: pytest.MonkeyPatch) -> None:
    import libsonare.engine as engine_module

    values = {
        "sonare_engine_external_midi_dropped_count": (1 << 40) + 1,
        "sonare_engine_clip_page_request_overflow_count": (1 << 40) + 2,
        "sonare_engine_warp_stretch_overflow_count": (1 << 40) + 3,
    }

    class FakeCounterLibrary:
        def __getattr__(self, name: str):
            def read_counter(handle: ctypes.c_void_p, out: object) -> int:
                out._obj.value = values[name]  # type: ignore[attr-defined]
                return 0

            return read_counter

    monkeypatch.setattr(engine_module, "_get_lib", lambda: FakeCounterLibrary())
    engine = object.__new__(RealtimeEngine)
    engine._handle = ctypes.c_void_p(1)
    assert engine.external_midi_dropped_count == values["sonare_engine_external_midi_dropped_count"]
    assert (
        engine.clip_page_request_overflow_count
        == values["sonare_engine_clip_page_request_overflow_count"]
    )
    assert engine.warp_stretch_overflow_count == values["sonare_engine_warp_stretch_overflow_count"]
    engine._handle = None


def test_engine_drain_meter_telemetry_surround_bus() -> None:
    frames = 256
    with RealtimeEngine(sample_rate=48000, max_block_size=256) as engine:
        engine.set_clips(
            [
                EngineClip(
                    id=1,
                    track_id=10,
                    channels=[[0.5] * frames],
                    start_ppq=0.0,
                    length_samples=frames,
                )
            ]
        )
        # 5.1 group bus; the lane routes into it and is panned hard to Ls.
        engine.set_track_buses([{"bus_id": 1, "channel_layout": "5.1"}])
        engine.set_track_lanes([{"track_id": 10, "output_bus_id": 1}])
        engine.set_strip(
            10,
            scene_strip(
                '{"version":1,"buses":[{"id":"master","role":"master"}],'
                '"strips":[{"id":"s","surroundPan":{"azimuth":-110}}]}'
            ),
        )
        engine.play()
        engine.process([[0.0] * frames for _ in range(6)])
        wide = engine.drain_meter_telemetry()
        bus_meter = next((r for r in wide if r.target_id == 33), None)
        assert bus_meter is not None
        assert bus_meter.num_channels == 6
        assert len(bus_meter.peak_db) == 6
        # Ls (plane 4) carries the panned lane, above the silent front-left.
        assert bus_meter.peak_db[4] > bus_meter.peak_db[0] + 10.0


def _plane_powers(planes: list[list[float]]) -> list[float]:
    return [sum(x * x for x in plane) / len(plane) for plane in planes]


def test_engine_set_track_strip_surround_pan_moves_lane_between_planes() -> None:
    block = 256
    blocks = 24
    with RealtimeEngine(sample_rate=48000, max_block_size=block) as engine:
        engine.set_clips(
            [
                EngineClip(
                    id=1,
                    track_id=10,
                    channels=[[0.5] * (block * blocks * 4)],
                    start_ppq=0.0,
                    length_samples=block * blocks * 4,
                )
            ]
        )
        engine.set_track_buses([{"bus_id": 1, "channel_layout": "5.1"}])
        engine.set_track_lanes([{"track_id": 10, "output_bus_id": 1}])
        engine.set_strip(
            10,
            scene_strip(
                '{"version":1,"buses":[{"id":"master","role":"master"}],"strips":[{"id":"s"}]}'
            ),
        )
        engine.set_strip_surround_pan(10, azimuth=-110.0)
        engine.play()

        def run_blocks() -> list[list[float]]:
            out = [[] for _ in range(6)]
            for _ in range(blocks):
                planes = engine.process([[0.0] * block for _ in range(6)])
                for dst, src in zip(out, planes, strict=True):
                    dst.extend(src)
            return out

        settled = run_blocks()
        before = _plane_powers(settled)
        total_before = sum(before)
        assert total_before > 1e-4
        # Planes: 0 L, 1 R, 2 C, 3 LFE, 4 Ls, 5 Rs.
        assert before[4] > 0.1 * total_before
        assert before[5] < 1e-3 * before[4]
        assert before[2] < 1e-3 * before[4]

        steady_power = sum(plane[-1] ** 2 for plane in settled)
        assert steady_power > 1e-4

        engine.set_strip_surround_pan(10, azimuth=110.0)
        # The first blocks carry the glide; check every frame of the move.
        moving = run_blocks()
        ratios = [
            sum(plane[i] ** 2 for plane in moving) / steady_power for i in range(len(moving[0]))
        ]
        crossfade_frames = sum(
            1
            for ls, rs in zip(moving[4], moving[5], strict=True)
            if abs(ls) > 0.25 and abs(rs) > 0.25
        )
        # Non-vacuity: the window contains frames where both planes carry signal.
        assert crossfade_frames > 0
        # The gain vector is renormalized every sample, so the total power holds
        # the steady value through the move (float32 scale).
        assert min(ratios) >= 1 - 1e-5
        assert max(ratios) <= 1 + 1e-5
        after = _plane_powers(run_blocks())
        assert after[5] > 0.1 * sum(after)
        assert after[4] < 1e-3 * after[5]
        assert after[2] < 1e-3 * after[5]
        # A constant-power pan keeps the summed plane power through the move.
        assert sum(after) == pytest.approx(total_before, rel=0.05)

        with pytest.raises(SonareValueError) as nan_error:
            engine.set_strip_surround_pan(10, azimuth=math.nan)
        assert nan_error.value.code == 4
        with pytest.raises(SonareError):
            engine.set_strip_surround_pan(10, lfe=math.inf)
        for field in ({"azimuth": 181.0}, {"divergence": 1.5}, {"lfe": -0.1}):
            with pytest.raises(SonareValueError) as range_error:
                engine.set_strip_surround_pan(10, **field)
            assert range_error.value.code == 4
        with pytest.raises(SonareValueError) as unknown_error:
            engine.set_strip_surround_pan(99, azimuth=0.0)
        assert unknown_error.value.code == 4


def test_realtime_engine_process_and_telemetry() -> None:
    with RealtimeEngine(sample_rate=48000, max_block_size=128) as engine:
        engine.set_tempo(60.0)
        engine.set_time_signature(3, 4)
        engine.set_markers(
            [EngineMarker(1.0, id=11, name="intro"), EngineMarker(2.0, id=12, name="out")]
        )
        assert len(engine.markers()) == 2
        assert engine.markers()[0].name == "intro"
        assert engine.marker(12).ppq == 2.0
        engine.set_loop_from_markers(11, 12)
        engine.set_metronome(
            EngineMetronomeConfig(enabled=True, beat_gain=0.25, accent_gain=0.75, click_samples=16)
        )
        assert engine.metronome().enabled
        assert engine.metronome().click_samples == 16
        assert engine.count_in_end_sample(0, 2) == 288000
        assert engine.sample_at_ppq(1.5) == 72000
        with pytest.raises(SonareValueError) as bad_ppq_error:
            engine.sample_at_ppq(math.nan)
        assert bad_ppq_error.value.code == 4
        with pytest.raises(SonareError):
            engine.sample_at_ppq(1.0e300)
        with pytest.raises(SonareError):
            engine.seek_ppq(1.0e300)
        with pytest.raises(SonareError):
            engine.set_loop(0.0, 1.0e300)
        engine.set_metronome(EngineMetronomeConfig(enabled=False))
        engine.add_parameter(
            ParameterInfo(
                id=7,
                name="gain",
                unit="dB",
                min_value=-60.0,
                max_value=12.0,
                default_value=0.0,
                rt_safe=True,
                default_curve="linear",
            )
        )
        parameter = engine.parameter_info(7)
        assert parameter.name == "gain"
        assert parameter.unit == "dB"
        # The list holds the same record parameter_info reads by id.
        assert engine.parameters() == [parameter]
        engine.set_automation_lane(
            7,
            [
                AutomationPoint(0.0, 0.0),
                AutomationPoint(1.0, 6.0205999, "linear"),
            ],
        )
        assert engine.automation_lane_count == 1
        engine.set_graph(
            EngineGraphSpec(
                nodes=[
                    EngineGraphNode("in", num_ports=2),
                    EngineGraphNode("gain", "gain", gain_db=0.0, num_ports=2),
                    EngineGraphNode("out", num_ports=2),
                ],
                connections=[
                    EngineGraphConnection("in", 0, "gain", 0),
                    EngineGraphConnection("in", 1, "gain", 1),
                    EngineGraphConnection("gain", 0, "out", 0),
                    EngineGraphConnection("gain", 1, "out", 1),
                ],
                input_node="in",
                output_node="out",
                num_channels=2,
                parameter_bindings=[EngineGraphParameterBinding(7, "gain")],
            )
        )
        assert engine.graph_node_count == 3
        assert engine.graph_connection_count == 4
        engine.set_clips(
            [
                EngineClip(
                    id=101,
                    channels=[[0.125] * 128, [-0.125] * 128],
                    start_ppq=1.0,
                    length_samples=128,
                )
            ]
        )
        assert engine.clip_count == 1
        punch = CapturePunch(start_sample=48000, end_sample=48128)
        engine.configure_capture(capacity_frames=128, punch=punch)
        engine.arm_capture()
        engine.seek_marker(11)
        engine.play()
        left = [0.25] * 128
        right = [-0.25] * 128

        processed = engine.process([left, right])
        assert all(math.isclose(sample, 0.75, abs_tol=0.0001) for sample in processed[0])
        assert all(math.isclose(sample, -0.75, abs_tol=0.0001) for sample in processed[1])
        capture_status = engine.capture_status()
        assert capture_status.captured_frames == 128
        assert capture_status.dropped_frames == 0
        assert capture_status.armed
        assert capture_status.source == "output"
        assert capture_status.record_offset_samples == 0
        captured = engine.captured_audio()
        assert all(
            isinstance(plane, np.ndarray) and plane.dtype == np.float32 for plane in captured
        )
        assert all(math.isclose(sample, 0.75, abs_tol=0.0001) for sample in captured[0])
        assert all(math.isclose(sample, -0.75, abs_tol=0.0001) for sample in captured[1])
        engine.reset_capture()
        assert engine.capture_status().captured_frames == 0

        telemetry = engine.drain_telemetry()
        assert telemetry
        last = telemetry[-1]
        assert last.type == "processBlock"
        assert last.error == "none"
        assert last.render_frame == 0
        assert last.timeline_sample == 48000 + 128
        assert last.audible_timeline_sample == 48000 + 128

        engine.configure_capture(
            capacity_frames=128, source="input", record_offset_samples=-37, punch=punch
        )
        engine.arm_capture()
        engine.seek_marker(11)
        engine.process([left, right])
        input_capture_status = engine.capture_status()
        assert input_capture_status.source == "input"
        assert input_capture_status.record_offset_samples == -37
        captured = engine.captured_audio()
        assert all(math.isclose(sample, 0.25, abs_tol=0.0001) for sample in captured[0])
        assert all(math.isclose(sample, -0.25, abs_tol=0.0001) for sample in captured[1])
        assert any(record.target_id == 0xFFFF for record in engine.drain_meter_telemetry())

        engine.configure_capture(
            capacity_frames=128,
            source="input",
            record_offset_samples=-37,
            punch=punch,
        )
        engine.set_input_monitor(EngineInputMonitorInput(enabled=False))
        engine.reset_capture()
        engine.arm_capture()
        engine.seek_marker(11)
        monitored = engine.process([[0.25] * 128, [-0.25] * 128])
        assert all(math.isclose(sample, 0.25, abs_tol=0.0001) for sample in monitored[0])
        assert all(math.isclose(sample, -0.25, abs_tol=0.0001) for sample in monitored[1])
        captured = engine.captured_audio()
        assert all(math.isclose(sample, 0.25, abs_tol=0.0001) for sample in captured[0])

        engine.set_input_monitor(EngineInputMonitorInput(enabled=True, gain=0.5))
        engine.seek_marker(11)
        monitored = engine.process([[0.25] * 128, [-0.25] * 128])
        assert all(math.isclose(sample, 0.5, abs_tol=0.0001) for sample in monitored[0])
        assert all(math.isclose(sample, -0.5, abs_tol=0.0001) for sample in monitored[1])
        with pytest.raises(SonareValueError) as bad_monitor_gain_error:
            engine.set_input_monitor(EngineInputMonitorInput(enabled=True, gain=math.nan))
        assert bad_monitor_gain_error.value.code == 4


def test_realtime_engine_reports_oversized_channel_telemetry() -> None:
    errors = get_args(EngineTelemetryError)
    assert errors[19:21] == ("invalidCommand", "maxChannelsExceeded")

    with RealtimeEngine(sample_rate=48000, max_block_size=128, max_channels=2) as engine:
        output = engine.process([[0.0] * 8, [0.0] * 8, [0.0] * 8])
        assert [plane.tolist() for plane in output] == [[0.0] * 8, [0.0] * 8, [0.0] * 8]

        oversized = [
            record
            for record in engine.drain_telemetry()
            if record.type == "error" and record.error == "maxChannelsExceeded"
        ]
        assert oversized
        assert oversized[-1].value == 3


@pytest.mark.parametrize(
    ("interval_frames", "band_count", "expected"),
    [
        (-1, 1, "interval_frames must be an integer in [0, 2147483647]"),
        (0, 0, "band_count must be an integer in [1, 64]"),
        (0, 65, "band_count must be an integer in [1, 64]"),
        (1 << 100, 1, "interval_frames must be an integer in [0, 2147483647]"),
        (0, 1 << 100, "band_count must be an integer in [1, 64]"),
    ],
)
def test_scope_telemetry_refuses_invalid_domain_values(
    interval_frames: int, band_count: int, expected: str
) -> None:
    with (
        RealtimeEngine(sample_rate=48000, max_block_size=128) as engine,
        pytest.raises(SonareValueError) as refused,
    ):
        engine.configure_scope_telemetry(interval_frames, band_count)
    assert refused.value.code == ErrorCode.INVALID_PARAMETER
    assert str(refused.value) == f"RealtimeEngine.configure_scope_telemetry: {expected}"


def test_scope_telemetry_accepts_domain_endpoints() -> None:
    with RealtimeEngine(sample_rate=48000, max_block_size=128) as engine:
        assert engine.configure_scope_telemetry(0, 1) == 1
        assert engine.configure_scope_telemetry(2147483647, 64) == 64


def test_realtime_engine_scope_telemetry() -> None:
    sample_rate = 48000
    block = 256
    num_blocks = 12
    total = block * num_blocks
    freq = 1000.0
    tone = [0.5 * math.sin(2.0 * math.pi * freq * n / sample_rate) for n in range(total)]
    with RealtimeEngine(sample_rate=sample_rate, max_block_size=block) as engine:
        applied = engine.configure_scope_telemetry(256, 32)
        assert applied == 32
        engine.set_clips(
            [
                EngineClip(
                    id=201,
                    channels=[list(tone), list(tone)],
                    start_ppq=0.0,
                    length_samples=total,
                )
            ]
        )
        engine.play()
        for _ in range(num_blocks):
            engine.process([[0.0] * block, [0.0] * block])
        records = engine.drain_scope_telemetry()
        assert records
        master = [r for r in records if r.target_id == 0]
        assert master
        record = master[-1]
        assert isinstance(record, ScopeTelemetryRecord)
        assert len(record.bands) == 32
        assert len(record.points) > 0
        argmax = max(range(len(record.bands)), key=lambda i: record.bands[i])
        assert argmax <= 2


@pytest.mark.parametrize("reader", ["scope", "meter_wide"])
def test_telemetry_counts_are_clamped_to_the_mirror_arrays(reader: str) -> None:
    """An over-large count truncates, as it does on Node and WASM.

    The count is trusted from the C record, so a count past the fixed-array
    capacity used to raise IndexError out of the Python reader while the WASM
    reader (`b < rec.band_count && b < rec.bands.size()`) and the Node addon
    (engine/common.h clamps to SONARE_SCOPE_MAX_BANDS) returned a short record
    for the same bytes.
    """
    from libsonare._engine_conversions import (
        _meter_telemetry_from_c,
        _scope_telemetry_from_c,
    )
    from libsonare._ffi_types_core import (
        SonareMeterTelemetryRecord,
        SonareScopeTelemetryRecord,
    )

    if reader == "scope":
        raw = SonareScopeTelemetryRecord()
        max_bands = len(raw.bands)
        max_points = len(raw.points) // 2
        raw.band_count = max_bands + 7
        raw.point_count = max_points + 7
        record = _scope_telemetry_from_c(raw)
        assert len(record.bands) == max_bands
        assert len(record.points) == max_points
    else:
        raw_wide = SonareMeterTelemetryRecord()
        max_planes = len(raw_wide.peak_db)
        raw_wide.num_channels = max_planes + 7
        wide = _meter_telemetry_from_c(raw_wide)
        assert wide.num_channels == max_planes
        assert len(wide.peak_db) == max_planes
        assert len(wide.rms_db) == max_planes
        assert len(wide.true_peak_dbtp) == max_planes


def test_scope_telemetry_still_returns_a_count_it_can_serve() -> None:
    """The clamp must not truncate a count the mirror can actually hold."""
    from libsonare._engine_conversions import _scope_telemetry_from_c
    from libsonare._ffi_types_core import SonareScopeTelemetryRecord

    raw = SonareScopeTelemetryRecord()
    raw.band_count = 3
    raw.point_count = 2
    raw.bands[0], raw.bands[1], raw.bands[2] = 1.0, 2.0, 3.0
    raw.points[0], raw.points[1] = 0.25, -0.25
    raw.points[2], raw.points[3] = 0.5, -0.5

    record = _scope_telemetry_from_c(raw)
    np.testing.assert_array_equal(record.bands, [1.0, 2.0, 3.0])
    assert record.points == [(0.25, -0.25), (0.5, -0.5)]


def test_engine_overflow_counters_start_at_zero_and_stay_there_when_nothing_drops() -> None:
    """The two advisory overflow counters mirror external_midi_dropped_count.

    Both are monotonic within a prepared session and reset by prepare, so a
    freshly prepared engine reads zero and an ordinary block leaves it there.
    A non-zero reading is the only signal the host gets that a clip page was
    never requested, or that a time-stretched clip fell back to resampling.
    """
    with RealtimeEngine(
        sample_rate=48000, max_block_size=128, command_capacity=16, telemetry_capacity=16
    ) as engine:
        assert engine.clip_page_request_overflow_count == 0
        assert engine.warp_stretch_overflow_count == 0
        engine.play()
        engine.process([[0.0] * 128, [0.0] * 128])
        assert engine.clip_page_request_overflow_count == 0
        assert engine.warp_stretch_overflow_count == 0


def test_engine_telemetry_error_parameter_base_overflow_ordinal() -> None:
    from libsonare._types_enums import _ENGINE_TELEMETRY_ERRORS

    assert get_args(EngineTelemetryError)[21] == "parameterBaseOverflow"
    assert _ENGINE_TELEMETRY_ERRORS[21] == "parameterBaseOverflow"


def test_graph_connection_mix_is_replace_or_add_only() -> None:
    from libsonare import EngineGraphConnection, SonareValueError
    from libsonare._engine_conversions import _graph_connection_to_c

    assert _graph_connection_to_c(EngineGraphConnection("a", 0, "b", 0)).mix == 1
    replace = EngineGraphConnection("a", 0, "b", 0, mix="replace")
    assert _graph_connection_to_c(replace).mix == 0
    with pytest.raises(SonareValueError, match="add"):
        _graph_connection_to_c(EngineGraphConnection("a", 0, "b", 0, mix="Replace"))  # type: ignore[arg-type]
    for number in (0, 2, True):
        with pytest.raises(TypeError):
            _graph_connection_to_c(EngineGraphConnection("a", 0, "b", 0, mix=number))  # type: ignore[arg-type]


def test_capture_source_is_an_exact_token() -> None:
    with RealtimeEngine(sample_rate=48000, max_block_size=128) as engine:
        engine.configure_capture(capacity_frames=128, source="input")
        engine.configure_capture(capacity_frames=128, source="output")
        with pytest.raises(SonareValueError, match="input"):
            engine.configure_capture(capacity_frames=128, source="Input")  # type: ignore[arg-type]
        for number in (1, True):
            with pytest.raises(TypeError):
                engine.configure_capture(capacity_frames=128, source=number)  # type: ignore[arg-type]


def test_configure_capture_applies_the_whole_setup_and_resizes_only_when_disarmed() -> None:
    with RealtimeEngine(sample_rate=48000, max_block_size=128) as engine:
        engine.configure_capture(
            capacity_frames=128, source="input", punch=CapturePunch(start_ppq=1.0, end_ppq=2.0)
        )
        status = engine.capture_status()
        assert status.source == "input"
        assert status.punch_enabled
        # An omitted setting is its default, not the previous call's value.
        engine.configure_capture(capacity_frames=128)
        status = engine.capture_status()
        assert status.source == "output"
        assert not status.punch_enabled

        engine.arm_capture()
        engine.configure_capture(capacity_frames=128, record_offset_samples=5)
        assert engine.capture_status().record_offset_samples == 5
        with pytest.raises(SonareError) as resized:
            engine.configure_capture(capacity_frames=256)
        assert not isinstance(resized.value, SonareValueError)
        assert resized.value.code == 7
        engine.arm_capture(False)
        engine.configure_capture(capacity_frames=256, num_channels=1)
        assert len(engine.captured_audio()) == 1

        with pytest.raises(SonareValueError, match="start_ppq"):
            engine.configure_capture(
                capacity_frames=256, punch=CapturePunch(start_ppq=-1.0, end_ppq=2.0)
            )
        for bad in (0, -1):
            with pytest.raises(SonareValueError, match="capacity_frames"):
                engine.configure_capture(capacity_frames=bad)
        with pytest.raises(TypeError, match="CapturePunch"):
            engine.configure_capture(capacity_frames=128, punch={"start_sample": 0})  # type: ignore[arg-type]


def test_configure_capture_bounds_the_buffer_before_allocating_it() -> None:
    # The frame count is bounded only by the int64 field it is stored in.
    with RealtimeEngine(sample_rate=48000, max_block_size=64) as engine:
        with pytest.raises(SonareValueError, match=r"num_channels must be an integer in \[1, 64\]"):
            engine.configure_capture(capacity_frames=128, num_channels=65)
        with pytest.raises(
            SonareValueError,
            match=r"capacity_frames must be an integer in \[1, 9223372036854775807\]",
        ):
            engine.configure_capture(capacity_frames=0, num_channels=1)
        with pytest.raises(
            SonareValueError,
            match=r"capacity_frames must be an integer in \[1, 9223372036854775807\]",
        ):
            engine.configure_capture(capacity_frames=2**63, num_channels=2)
        engine.configure_capture(capacity_frames=16, num_channels=64)
        assert len(engine.captured_audio()) == 64


def test_configure_capture_checks_a_looped_offset_and_punch_together() -> None:
    loop = 100  # samples: at 60 bpm one quarter note is one second
    with RealtimeEngine(sample_rate=48000, max_block_size=64) as engine:
        engine.set_tempo(60.0)
        engine.set_loop(0.0, loop / 48000)
        engine.configure_capture(capacity_frames=1000, record_offset_samples=loop + 1)
        engine.arm_capture()
        punch = CapturePunch(start_sample=0, end_sample=loop)
        # Valid as a whole however the halves would be ordered, so it is accepted.
        engine.configure_capture(capacity_frames=1000, record_offset_samples=40, punch=punch)
        status = engine.capture_status()
        assert status.record_offset_samples == 40
        assert status.punch_enabled
        with pytest.raises(
            SonareValueError,
            match="record_offset_samples must be at most the loop length, 100 samples",
        ):
            engine.configure_capture(
                capacity_frames=1000, record_offset_samples=loop + 1, punch=punch
            )
        status = engine.capture_status()
        assert status.record_offset_samples == 40
        assert status.punch_enabled
        with pytest.raises(
            SonareValueError, match="punch.end_sample must not equal punch.start_sample"
        ):
            engine.configure_capture(
                capacity_frames=1000, punch=CapturePunch(start_sample=50, end_sample=50)
            )
