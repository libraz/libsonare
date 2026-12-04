"""Seconds beside samples on edit requests, and absence in place of ``-1``."""

from __future__ import annotations

import numpy as np
import pytest

import libsonare
from libsonare import (
    NoteEditInput,
    NoteObjectInput,
    PercussiveEventEditInput,
    PercussiveEventInput,
    RealtimeEngine,
    SonareValueError,
    SpectralRegionOp,
)
from libsonare._features_metering import _dynamic_range_args

SR = 22050


def _tone(length: int, freq: float = 440.0) -> np.ndarray:
    return (0.4 * np.sin(2.0 * np.pi * freq * np.arange(length) / SR)).astype(np.float32)


def _noise(length: int, seed: int = 1) -> np.ndarray:
    return (0.5 * np.random.default_rng(seed).uniform(-1.0, 1.0, length)).astype(np.float32)


class TestSpectralEdit:
    samples = _tone(SR // 2)
    base = {"low_hz": 300.0, "high_hz": 600.0, "gain_db": -30.0, "mode": "gain"}

    def _edit(self, **op: object) -> np.ndarray:
        return np.asarray(
            libsonare.spectral_edit(self.samples, SR, [SpectralRegionOp(**{**self.base, **op})])
        )

    def test_omitted_end_is_the_end_of_the_signal(self) -> None:
        omitted = self._edit()
        assert np.array_equal(omitted, self._edit(end_sample=self.samples.size))
        assert not np.array_equal(omitted, self.samples)

    def test_negative_bounds_are_refused(self) -> None:
        for field in ("start_sample", "end_sample"):
            with pytest.raises(SonareValueError, match=field):
                self._edit(**{field: -1})
        with pytest.raises(SonareValueError, match="end_sec"):
            self._edit(end_sec=-0.1)

    def test_seconds_equal_samples(self) -> None:
        by_samples = self._edit(start_sample=2205, end_sample=8820)
        assert np.array_equal(by_samples, self._edit(start_sec=0.1, end_sec=0.4))

    def test_both_spellings_are_refused_naming_both(self) -> None:
        with pytest.raises(SonareValueError, match=r"start_sample.*start_sec"):
            self._edit(start_sample=0, start_sec=0.0)
        with pytest.raises(SonareValueError, match=r"end_sample.*end_sec"):
            self._edit(end_sample=10, end_sec=1.0)


class TestNoteRegions:
    samples = _tone(SR // 2)

    def test_note_stretch_seconds_equal_samples(self) -> None:
        by_samples = libsonare.note_stretch(
            self.samples, SR, onset_sample=2205, offset_sample=6615, stretch_ratio=1.5
        )
        by_seconds = libsonare.note_stretch(
            self.samples, SR, onset_sec=0.1, offset_sec=0.3, stretch_ratio=1.5
        )
        np.testing.assert_array_equal(by_samples, by_seconds)

    def test_note_move_seconds_equal_samples(self) -> None:
        by_samples = libsonare.note_move(
            self.samples, SR, onset_sample=2205, offset_sample=4410, target_onset_sample=6615
        )
        by_seconds = libsonare.note_move(
            self.samples, SR, onset_sec=0.1, offset_sec=0.2, target_onset_sec=0.3
        )
        np.testing.assert_array_equal(by_samples, by_seconds)

    def test_both_spellings_and_negative_bounds_are_refused(self) -> None:
        with pytest.raises(SonareValueError, match=r"onset_sample.*onset_sec"):
            libsonare.note_stretch(
                self.samples, SR, stretch_ratio=1.5, onset_sample=0, onset_sec=0.0
            )
        with pytest.raises(SonareValueError, match="offset_sample"):
            libsonare.note_stretch(self.samples, SR, stretch_ratio=1.5, offset_sample=-1)
        with pytest.raises(SonareValueError, match=r"target_onset_sample.*target_onset_sec"):
            libsonare.note_move(self.samples, SR, target_onset_sample=5, target_onset_sec=1.0)
        with pytest.raises(SonareValueError, match="target_onset_sec"):
            libsonare.note_move(self.samples, SR, target_onset_sec=-0.5)


class TestNoteAndEventObjects:
    samples = _noise(SR)

    def test_render_notes_seconds_equal_samples(self) -> None:
        by_samples = libsonare.render_notes(
            self.samples,
            SR,
            [
                NoteObjectInput(
                    onset_sample=2205,
                    offset_sample=4410,
                    edit=NoteEditInput(time_offset_samples=4410, gain_db=-6.0),
                )
            ],
        )
        by_seconds = libsonare.render_notes(
            self.samples,
            SR,
            [
                NoteObjectInput(
                    onset_sec=0.1,
                    offset_sec=0.2,
                    edit=NoteEditInput(time_offset_sec=0.2, gain_db=-6.0),
                )
            ],
        )
        assert np.array_equal(np.asarray(by_samples), np.asarray(by_seconds))
        assert not np.array_equal(np.asarray(by_samples), self.samples)

    def test_render_notes_refuses_both_spellings_and_a_missing_span(self) -> None:
        with pytest.raises(SonareValueError, match=r"onset_sample.*onset_sec"):
            libsonare.render_notes(
                self.samples, SR, [NoteObjectInput(onset_sample=0, onset_sec=0.0, offset_sample=10)]
            )
        with pytest.raises(SonareValueError, match=r"time_offset_samples.*time_offset_sec"):
            libsonare.render_notes(
                self.samples,
                SR,
                [
                    NoteObjectInput(
                        onset_sample=0,
                        offset_sample=10,
                        edit=NoteEditInput(time_offset_samples=1, time_offset_sec=1.0),
                    )
                ],
            )
        with pytest.raises(SonareValueError, match="onset"):
            libsonare.render_notes(self.samples, SR, [NoteObjectInput(offset_sample=10)])
        with pytest.raises(SonareValueError, match="onset_sample"):
            libsonare.render_notes(
                self.samples, SR, [NoteObjectInput(onset_sample=-1, offset_sample=10)]
            )

    def test_render_percussive_events_seconds_equal_samples(self) -> None:
        by_samples = libsonare.render_percussive_events(
            self.samples,
            SR,
            [
                PercussiveEventInput(
                    onset_sample=2205,
                    offset_sample=4410,
                    edit=PercussiveEventEditInput(time_offset_samples=-1103, gain_db=-6.0),
                )
            ],
        )
        by_seconds = libsonare.render_percussive_events(
            self.samples,
            SR,
            [
                PercussiveEventInput(
                    onset_sec=0.1,
                    offset_sec=0.2,
                    edit=PercussiveEventEditInput(time_offset_sec=-1103 / SR, gain_db=-6.0),
                )
            ],
        )
        assert np.array_equal(np.asarray(by_samples), np.asarray(by_seconds))
        assert not np.array_equal(np.asarray(by_samples), self.samples)

    def test_render_percussive_events_refuses_both_spellings(self) -> None:
        with pytest.raises(SonareValueError, match=r"offset_sample.*offset_sec"):
            libsonare.render_percussive_events(
                self.samples,
                SR,
                [PercussiveEventInput(onset_sample=0, offset_sample=100, offset_sec=1.0)],
            )


class TestTrimPadding:
    samples = np.concatenate([np.zeros(SR // 4), _tone(SR // 4), np.zeros(SR // 2)]).astype(
        np.float32
    )

    def test_padding_sec_equals_padding_samples(self) -> None:
        trim = libsonare.mastering_repair_trim_silence
        by_samples = trim(self.samples, SR, padding_samples=2205)
        by_seconds = trim(self.samples, SR, padding_sec=0.1)
        assert np.array_equal(by_samples.samples, by_seconds.samples)
        assert by_samples.report == by_seconds.report
        detect = libsonare.mastering_repair_detect_trim_range
        assert detect(self.samples, SR, padding_samples=2205) == detect(
            self.samples, SR, padding_sec=0.1
        )

    def test_both_spellings_and_negative_padding_are_refused(self) -> None:
        with pytest.raises(SonareValueError, match=r"padding_samples.*padding_sec"):
            libsonare.mastering_repair_trim_silence(
                self.samples, SR, padding_samples=1, padding_sec=0.1
            )
        with pytest.raises(SonareValueError, match="padding_sec"):
            libsonare.mastering_repair_trim_silence(self.samples, SR, padding_sec=-0.1)
        with pytest.raises(SonareValueError, match="padding_samples"):
            libsonare.mastering_repair_trim_silence(self.samples, SR, padding_samples=-1)

    def test_a_library_domain_reads_in_the_unit_the_caller_gave(self) -> None:
        with pytest.raises(
            SonareValueError,
            match=r"^mastering_repair_trim_silence: padding_sec must be finite and in \[0, 20\]$",
        ):
            libsonare.mastering_repair_trim_silence(
                np.zeros(48000, np.float32), 48000, padding_sec=1e9
            )
        # 960000 samples at 44.1 kHz is 21.768... s, rounded inward to four significant digits.
        with pytest.raises(
            SonareValueError,
            match=r"^mastering_repair_trim_silence: "
            r"padding_sec must be finite and in \[0, 21\.76\]$",
        ):
            libsonare.mastering_repair_trim_silence(
                np.zeros(48000, np.float32), 44100, padding_sec=1e9
            )
        with pytest.raises(
            SonareValueError,
            match=r"^mastering_repair_trim_silence: "
            r"padding_samples must be an integer in \[0, 960000\]$",
        ):
            libsonare.mastering_repair_trim_silence(
                np.zeros(48000, np.float32), 48000, padding_samples=10**9
            )


class TestEngine:
    def test_punch_in_window_seconds_and_required_bounds(self) -> None:
        with RealtimeEngine(sample_rate=48000, max_block_size=128) as engine:
            punch = libsonare.CapturePunch(start_sec=1.0, end_sample=48128)
            engine.configure_capture(capacity_frames=128, punch=punch)
            assert engine.capture_status().punch_enabled
            engine.configure_capture(capacity_frames=128)
            assert not engine.capture_status().punch_enabled
            with pytest.raises(SonareValueError, match=r"start_sample.*start_sec"):
                engine.configure_capture(
                    capacity_frames=128,
                    punch=libsonare.CapturePunch(start_sample=1, start_sec=1.0, end_sample=2),
                )
            with pytest.raises(SonareValueError, match="start_sample"):
                engine.configure_capture(
                    capacity_frames=128,
                    punch=libsonare.CapturePunch(start_sample=-1, end_sample=2),
                )
            with pytest.raises(SonareValueError, match="end_sample"):
                engine.configure_capture(
                    capacity_frames=128, punch=libsonare.CapturePunch(start_sample=1)
                )

    def test_a_library_refusal_names_the_spelling_the_caller_gave(self) -> None:
        with RealtimeEngine(sample_rate=48000, max_block_size=128) as engine:
            with pytest.raises(
                SonareValueError,
                match=r"^RealtimeEngine\.configure_capture: "
                r"punch\.end_sec must not be before punch\.start_sec$",
            ):
                engine.configure_capture(
                    capacity_frames=128,
                    punch=libsonare.CapturePunch(start_sec=0.5, end_sec=0.1),
                )
            with pytest.raises(
                SonareValueError,
                match=r"^RealtimeEngine\.configure_capture: "
                r"punch\.end_sample must not be before punch\.start_sec$",
            ):
                engine.configure_capture(
                    capacity_frames=128,
                    punch=libsonare.CapturePunch(start_sec=0.5, end_sample=4800),
                )
            with pytest.raises(
                SonareValueError,
                match=r"^RealtimeEngine\.configure_capture: "
                r"punch\.end_sec must not equal punch\.start_sec$",
            ):
                engine.configure_capture(
                    capacity_frames=128,
                    punch=libsonare.CapturePunch(start_sec=0.5, end_sec=0.5),
                )

    def test_a_note_edit_refusal_names_and_scales_the_seconds_spelling(self) -> None:
        samples = np.zeros(48000, np.float32)
        with pytest.raises(
            SonareValueError, match=r"^note_stretch: offset_sec must be greater than onset_sec$"
        ):
            libsonare.note_stretch(samples, 48000, stretch_ratio=1.5, onset_sec=0.5, offset_sec=0.1)
        with pytest.raises(
            SonareValueError,
            match=r"^note_move: target_onset_sec must be finite and in \[0, 0\.9999\]$",
        ):
            libsonare.note_move(samples, 48000, onset_sec=0.1, offset_sec=0.2, target_onset_sec=5.0)

    def test_render_frame_none_is_immediate_and_negative_is_refused(self) -> None:
        with RealtimeEngine(sample_rate=48000, max_block_size=128) as engine:
            engine.play()
            engine.play(render_frame=0)
            for call in (
                lambda: engine.play(-1),
                lambda: engine.seek_sample(0, -1),
                lambda: engine.set_parameter(1, 0.5, -1),
                lambda: engine.push_midi_panic(-1),
            ):
                with pytest.raises(SonareValueError, match="render_frame"):
                    call()


class TestSentinelsAreAbsence:
    def test_fix_frames_x_max(self) -> None:
        np.testing.assert_array_equal(libsonare.fix_frames([0, 5, 20]), [0, 5, 20])
        np.testing.assert_array_equal(libsonare.fix_frames([0, 5, 20], x_max=10), [0, 5, 10])
        with pytest.raises(SonareValueError, match="x_max"):
            libsonare.fix_frames([0, 5, 20], x_max=-1)

    def test_vqt_gamma(self) -> None:
        samples = _tone(SR // 2)
        automatic = libsonare.vqt(samples, SR, n_bins=24)
        constant_q = libsonare.vqt(samples, SR, n_bins=24, gamma=0.0)
        assert not np.array_equal(np.asarray(automatic.magnitude), np.asarray(constant_q.magnitude))
        for gamma in (-1.0, float("nan")):
            with pytest.raises(SonareValueError, match="gamma"):
                libsonare.vqt(samples, SR, n_bins=24, gamma=gamma)
        # The inverse reads gamma the same way; an omitted gamma is not sent as -1.
        magnitude = np.asarray(constant_q.magnitude)
        assert libsonare.vqt_to_audio(magnitude, SR, n_iter=1).size > 0
        assert libsonare.vqt_to_audio(magnitude, SR, gamma=0.0, n_iter=1).size > 0
        for gamma in (-1.0, float("nan")):
            with pytest.raises(SonareValueError, match="gamma"):
                libsonare.vqt_to_audio(magnitude, SR, gamma=gamma, n_iter=1)

    def test_dynamic_range_absence_uses_the_c_sentinel(self) -> None:
        assert _dynamic_range_args(None, None, None, None) == (0, 0, -1, -1)
        for field in ("low_percentile", "high_percentile"):
            for value in (-1.0, -0.5, -2.0):
                with pytest.raises(SonareValueError, match=field):
                    _dynamic_range_args(
                        None,
                        None,
                        value if field == "low_percentile" else None,
                        value if field == "high_percentile" else None,
                    )

    def test_metering_percentiles(self) -> None:
        samples = _noise(SR * 4)
        defaults = libsonare.metering_dynamic_range(samples, SR)
        explicit = libsonare.metering_dynamic_range(
            samples, SR, low_percentile=0.1, high_percentile=0.95
        )
        assert defaults.dynamic_range_db == explicit.dynamic_range_db
        assert defaults.low_percentile_db == explicit.low_percentile_db
        assert defaults.high_percentile_db == explicit.high_percentile_db
        np.testing.assert_array_equal(defaults.window_rms_db, explicit.window_rms_db)
        for field in ("low_percentile", "high_percentile"):
            with pytest.raises(SonareValueError, match=field):
                libsonare.metering_dynamic_range(samples, SR, **{field: -1.0})

    def test_set_program_bank(self) -> None:
        project = libsonare.Project()
        try:
            project.set_sample_rate(48000)
            clip_id = project.add_midi_clip(0.0, 4.0).clip_id
            project.set_program(clip_id, 24)
            project.set_program(clip_id, 24, bank_msb=0, bank_lsb=0)
            with pytest.raises(SonareValueError, match="bank_msb"):
                project.set_program(clip_id, 24, bank_msb=-1, bank_lsb=0)
            with pytest.raises(SonareValueError, match="bank_lsb"):
                project.set_program(clip_id, 24, bank_msb=0, bank_lsb=-1, group=0, channel=0)
        finally:
            project.close()


class TestVocalRenderRange:
    def _session(self):  # type: ignore[no-untyped-def]
        from libsonare.vocal_edit import VocalAnalysisInput, VocalEditSession

        rate = 16_000
        source = (0.25 * np.sin(2.0 * np.pi * 440.0 * np.arange(4096) / rate)).astype(np.float32)
        frames = 33
        analysis = VocalAnalysisInput(
            frame_origin_sample=0.0,
            samples_per_frame=128.0,
            frame_length_samples=256,
            f0_hz=np.full(frames, 440.0, dtype=np.float32),
            voiced=np.ones(frames, dtype=np.uint8),
            algorithm_id="host",
            algorithm_version=1,
        )
        return VocalEditSession(source, rate, analysis=analysis)

    def test_seconds_equal_samples_and_open_bounds(self) -> None:
        try:
            session = self._session()
        except Exception as exc:  # native build without vocal edit
            pytest.skip(str(exc))
        with session, session.capture_render_snapshot() as snapshot:
            by_samples = snapshot.render((1600, 3200))
            by_seconds = snapshot.render(start_sec=0.1, end_sec=0.2)
            assert np.array_equal(by_samples.samples, by_seconds.samples)
            assert snapshot.render((1600, None)).samples.size == 4096 - 1600
            assert snapshot.render(end_sec=0.1).samples.size == 1600
            with pytest.raises(SonareValueError):
                snapshot.render((-1, 10))
            with pytest.raises(SonareValueError, match="not both"):
                snapshot.render((0, 10), start_sec=0.0)
