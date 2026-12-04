"""Every entry taking a byte buffer refuses a non-buffer by type before allocating for it.

``bytes(n)`` is ``n`` zero bytes, so an ``int`` reaching a copy would allocate before the
core saw anything and then read as a corrupt file. The large count makes a missing check
visible as a slow call or a ``MemoryError`` rather than a ``TypeError``.
"""

from __future__ import annotations

import numpy as np
import pytest

from libsonare import (
    ErrorCode,
    HrtfSet,
    Project,
    RealtimeEngine,
    SonareError,
    VocalEditSession,
    note_targets_from_smf,
)

_HUGE = 2**36


def test_project_byte_entries_refuse_an_int() -> None:
    project = Project()
    with pytest.raises(TypeError, match="data must be bytes, bytearray or memoryview"):
        project.import_smf(_HUGE)  # type: ignore[arg-type]
    with pytest.raises(TypeError, match="data must be bytes, bytearray or memoryview"):
        project.import_clip_file(_HUGE)  # type: ignore[arg-type]
    with pytest.raises(TypeError, match="payload must be bytes, bytearray or memoryview"):
        project.set_assist_sidecar("module", _HUGE)  # type: ignore[arg-type]
    with pytest.raises(TypeError, match="data must be bytes, bytearray or memoryview"):
        project.load_sound_font(_HUGE)  # type: ignore[arg-type]


def test_project_documents_refuse_an_int() -> None:
    with pytest.raises(TypeError, match="document must be a str, bytes"):
        Project.from_json(_HUGE)  # type: ignore[arg-type]
    with pytest.raises(TypeError, match="document must be a str, bytes"):
        Project.from_json_with_diagnostics(_HUGE)  # type: ignore[arg-type]


def test_free_and_session_byte_entries_refuse_an_int() -> None:
    with pytest.raises(TypeError, match="data must be bytes, bytearray or memoryview"):
        note_targets_from_smf(_HUGE)  # type: ignore[arg-type]
    with pytest.raises(TypeError, match="data must be bytes, bytearray or memoryview"):
        HrtfSet.from_bytes(_HUGE)  # type: ignore[arg-type]
    source = np.zeros(1600, dtype=np.float32)
    with pytest.raises(TypeError, match="state must be bytes, bytearray or memoryview"):
        VocalEditSession.restore(source, 16_000, _HUGE)  # type: ignore[arg-type]
    with RealtimeEngine(sample_rate=48000, max_block_size=128) as engine:
        with pytest.raises(TypeError, match="data must be bytes, bytearray or memoryview"):
            engine.load_sound_font(_HUGE)  # type: ignore[arg-type]
        with pytest.raises(TypeError, match="data must be bytes, bytearray or memoryview"):
            engine.push_midi_sysex(1, _HUGE)  # type: ignore[arg-type]


def test_a_buffer_is_read_whatever_its_buffer_type() -> None:
    document = Project().to_json_bytes()
    for data in (document, bytearray(document), memoryview(document)):
        assert isinstance(Project.from_json(data), Project)  # type: ignore[arg-type]


def test_a_malformed_clip_file_is_a_coded_format_error() -> None:
    with pytest.raises(SonareError) as refused:
        Project().import_clip_file(b"SMF2CLIP\x00\x01")
    assert not isinstance(refused.value, ValueError)
    assert refused.value.code == ErrorCode.INVALID_FORMAT
