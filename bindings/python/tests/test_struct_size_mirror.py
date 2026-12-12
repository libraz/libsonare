"""Every init-seeded ctypes mirror carries the size the library wrote for it.

The library accepts a caller-filled struct at any size a release shipped, so a
mirror and a library that disagree on a struct's size would otherwise pass every
entry a layout only one side reads. Construction is where the two meet.
"""

from __future__ import annotations

import ctypes
import importlib
from pathlib import Path

import pytest

from libsonare import EngineClip, RealtimeEngine
from libsonare._cstruct import CStruct
from libsonare._errors import ErrorCode, SonareError
from libsonare._ffi_types_core import SonareEngineClip
from libsonare._runtime import _get_lib

_FFI_MODULES = tuple(
    f"libsonare.{path.stem}"
    for path in sorted(
        (Path(__file__).resolve().parents[1] / "src/libsonare").glob("_ffi_types_*.py")
    )
)


def _seeded_mirrors() -> list[type[CStruct]]:
    found: dict[str, type[CStruct]] = {}
    for name in _FFI_MODULES:
        for attr in vars(importlib.import_module(name)).values():
            if (
                isinstance(attr, type)
                and issubclass(attr, CStruct)
                and attr.__dict__.get("_c_init_")
            ):
                found.setdefault(attr.__name__, attr)
    return [found[name] for name in sorted(found)]


SEEDED_MIRRORS = _seeded_mirrors()


def test_seeded_mirrors_are_found() -> None:
    assert SonareEngineClip in SEEDED_MIRRORS


@pytest.mark.parametrize("mirror", SEEDED_MIRRORS, ids=lambda mirror: mirror.__name__)
def test_construction_writes_the_mirror_size(mirror: type[CStruct]) -> None:
    struct = mirror()
    assert struct.struct_size == ctypes.sizeof(mirror)


def test_the_clip_is_seeded_at_its_full_size() -> None:
    clip = SonareEngineClip()
    assert clip.struct_size == ctypes.sizeof(SonareEngineClip)
    assert clip.fade_reference_offset_samples == 0
    assert clip.fade_reference_length_samples == 0
    assert clip.gain == 1.0


def test_a_three_clip_array_is_read_by_the_engine() -> None:
    raw = (SonareEngineClip * 3)(*(SonareEngineClip() for _ in range(3)))
    assert {element.struct_size for element in raw} == {ctypes.sizeof(SonareEngineClip)}

    frames = 256
    with RealtimeEngine(sample_rate=48000, max_block_size=64) as engine:
        engine.set_clips(
            [
                EngineClip(
                    id=index + 1,
                    track_id=1,
                    channels=[[0.25] * frames],
                    start_ppq=float(index),
                    length_samples=frames,
                )
                for index in range(3)
            ]
        )
        assert engine.clip_count == 3


def test_the_unsized_init_writes_the_first_released_size() -> None:
    clip = SonareEngineClip.__new__(SonareEngineClip)
    ctypes.memset(ctypes.byref(clip), 0xFF, ctypes.sizeof(clip))
    _get_lib().sonare_engine_clip_init(ctypes.byref(clip))
    assert clip.struct_size == 120
    tail = (ctypes.c_ubyte * (ctypes.sizeof(clip) - 120)).from_buffer(clip, 120)
    assert set(tail) == {0xFF}


class _SkewedClip(SonareEngineClip):
    """A mirror one field longer than the library's struct, seeded by the unsized init."""

    _c_init_sized_ = None
    _fields_ = [("future_field", ctypes.c_int64)]


def test_a_mirror_the_library_did_not_size_is_an_abi_mismatch() -> None:
    with pytest.raises(SonareError) as raised:
        _SkewedClip()
    assert raised.value.code == ErrorCode.ABI_MISMATCH
    assert "_SkewedClip" in str(raised.value)
