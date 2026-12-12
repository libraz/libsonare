"""Low-level ctypes wrapper for libsonare."""

from __future__ import annotations

import ctypes
import ctypes.util
import os
import platform
import re
from importlib import metadata
from pathlib import Path

from ._errors import ErrorCode, SonareError
from ._ffi_signatures_core import configure_core_signatures
from ._ffi_signatures_effects import configure_effects_signatures
from ._ffi_signatures_engine import configure_engine_signatures
from ._ffi_signatures_extra import configure_extra_signatures
from ._ffi_signatures_features import configure_features_signatures
from ._ffi_signatures_live import configure_live_signatures
from ._ffi_signatures_mastering import configure_mastering_signatures
from ._ffi_signatures_mixing import configure_mixing_signatures
from ._ffi_signatures_mixing_assistant import configure_mixing_assistant_signatures
from ._ffi_signatures_playback import configure_playback_signatures
from ._ffi_signatures_project import configure_project_signatures
from ._ffi_signatures_repair_dynamics import configure_repair_dynamics_signatures
from ._ffi_types import *  # noqa: F403
from ._ffi_vocal import configure_vocal_signatures
from ._ffi_vocal_project import configure_vocal_project_signatures

_type_exports = [name for name in globals() if name.startswith(("Sonare", "SONARE_"))]

EXPECTED_ABI_VERSION = 0x06040308

# Symbols this package calls that a 2.0.0 library does not export. The aggregate ABI
# version cannot tell such a library apart, so each is resolved by name at load.
_REQUIRED_SINCE_2_0 = ("sonare_engine_clip_init_sized",)
# The package release from which the symbols above are required of the library.
_REQUIRES_SYMBOLS_FROM = (2, 1)

# --- Library discovery ---


# In-tree build directories, most authoritative first. ``build-python-shared``
# is the macOS shared-library build refreshed at every C-ABI change; ``build``
# may be compiled elsewhere and hold an older local library.
_IN_TREE_BUILD_DIRS = ("build-python-shared", "build")


_SOURCE_CHECKOUT_PACKAGE_PARTS = ("bindings", "python", "src", "libsonare")


def _shared_library_name() -> str:
    return "libsonare.dylib" if platform.system() == "Darwin" else "libsonare.so"


def in_tree_library(project_root: Path) -> str | None:
    """Return the first in-tree shared library under ``project_root``, or None."""
    lib_name = _shared_library_name()
    for build_dir in _IN_TREE_BUILD_DIRS:
        candidate = project_root / build_dir / "lib" / lib_name
        if candidate.exists():
            return str(candidate)
    return None


def _find_library(pkg_dir: Path | None = None) -> str:
    """Find the libsonare shared library.

    Search order:
        1. SONARE_LIB_PATH environment variable -- used or refused, never
           replaced by another library; an empty value counts as unset
        2. In-tree builds, only when the package lives at
           ``<root>/bindings/python/src/libsonare``: ``build-python-shared/lib``,
           then ``build/lib`` -- checked before the package-adjacent copy so a
           source checkout picks up a freshly built library instead of a stale
           copy an older build may have left behind
        3. Package-adjacent (wheel distribution)
        4. System library path
    """
    env_path = os.environ.get("SONARE_LIB_PATH")
    if env_path:
        if not Path(env_path).exists():
            raise OSError(f"SONARE_LIB_PATH={env_path!r} does not exist")
        return env_path

    if pkg_dir is None:
        pkg_dir = Path(__file__).parent
    if pkg_dir.parts[-4:] == _SOURCE_CHECKOUT_PACKAGE_PARTS:
        in_tree = in_tree_library(pkg_dir.parent.parent.parent.parent)
        if in_tree is not None:
            return in_tree

    for name in ("libsonare.dylib", "libsonare.so", "sonare.dll"):
        candidate = pkg_dir / name
        if candidate.exists():
            return str(candidate)

    path = ctypes.util.find_library("sonare")
    if path:
        return path

    raise OSError(
        "libsonare shared library not found. "
        "Set SONARE_LIB_PATH or build with: cmake --build build --parallel"
    )


def resolved_library_path() -> str:
    """Return the resolved filesystem path of the shared libsonare library."""
    path = _find_library()
    candidate = Path(path)
    return str(candidate.resolve()) if candidate.exists() else path


def _package_version() -> tuple[int, int] | None:
    """The installed package's (major, minor), or None when no metadata is installed."""
    try:
        text = metadata.version("libsonare")
    except metadata.PackageNotFoundError:
        return None
    match = re.match(r"(\d+)\.(\d+)", text)
    return None if match is None else (int(match[1]), int(match[2]))


def _check_library_major(library_version: str, path: str, *, package_major: int) -> None:
    """Refuse a library whose release major differs from the package's."""
    match = re.match(r"(\d+)\.", library_version)
    if match is None or int(match[1]) != package_major:
        raise SonareError(
            int(ErrorCode.ABI_MISMATCH),
            f"libsonare ABI mismatch: {path} is release {library_version!r}, but this Python "
            f"binding needs a {package_major}.x library.",
        )


def _check_required_symbols(lib: object, path: str) -> None:
    """Refuse a library that lacks a symbol in :data:`_REQUIRED_SINCE_2_0`, naming the first."""
    for symbol in _REQUIRED_SINCE_2_0:
        if not hasattr(lib, symbol):
            raise SonareError(
                int(ErrorCode.ABI_MISMATCH),
                f"libsonare ABI mismatch: {path} does not export {symbol}. The shared library "
                "is older than the Python binding; install a matching library or point "
                "SONARE_LIB_PATH at a current build.",
            )


def load_library(lib_path: str | None = None) -> ctypes.CDLL:
    """Load libsonare and configure function signatures.

    Args:
        lib_path: Explicit path to the shared library. If None, searches
            standard locations.

    Returns:
        Loaded ctypes.CDLL with typed function signatures.

    Raises:
        OSError: If the library cannot be found or loaded.
        SonareError: ``ABI_MISMATCH`` when the library reports a different ABI
            version or lacks a symbol this binding requires.
    """
    path = lib_path or _find_library()
    lib = ctypes.CDLL(path)

    # Establish the aggregate ABI contract before configuring the hundreds of
    # individual symbols below. An older dylib may not export newer entry
    # points, and should produce this actionable mismatch rather than an
    # unrelated AttributeError while assigning a later ``.restype``.
    if not hasattr(lib, "sonare_abi_version"):
        raise SonareError(
            int(ErrorCode.ABI_MISMATCH),
            "libsonare ABI mismatch: native binary does not expose sonare_abi_version",
        )
    lib.sonare_abi_version.restype = ctypes.c_uint32
    lib.sonare_abi_version.argtypes = []
    abi = int(lib.sonare_abi_version())
    if abi != EXPECTED_ABI_VERSION:
        raise SonareError(
            int(ErrorCode.ABI_MISMATCH),
            f"libsonare ABI mismatch: native binary reports {abi}, "
            f"expected {EXPECTED_ABI_VERSION}. The installed shared library is "
            "incompatible with this Python binding.",
        )

    package = _package_version()
    if package is not None:
        lib.sonare_version.restype = ctypes.c_char_p
        lib.sonare_version.argtypes = []
        raw_version = lib.sonare_version()
        _check_library_major(
            raw_version.decode("utf-8") if raw_version else "", path, package_major=package[0]
        )
        if package >= _REQUIRES_SYMBOLS_FROM:
            _check_required_symbols(lib, path)

    # Additive entry points do not move the ABI version, so a library built
    # before one of them passes the check above and is caught here instead.
    try:
        configure_core_signatures(lib)
        configure_effects_signatures(lib)
        configure_engine_signatures(lib)
        configure_repair_dynamics_signatures(lib)
        configure_features_signatures(lib)
        configure_mastering_signatures(lib)
        configure_mixing_signatures(lib)
        configure_mixing_assistant_signatures(lib)
        configure_extra_signatures(lib)
        configure_project_signatures(lib)
        configure_live_signatures(lib)
        configure_playback_signatures(lib)
        configure_vocal_signatures(lib)
        configure_vocal_project_signatures(lib)
    except AttributeError as exc:
        raise SonareError(
            int(ErrorCode.ABI_MISMATCH),
            f"libsonare ABI mismatch: {path} does not export a symbol this binding "
            f"requires ({exc}). The shared library is older than the Python binding; "
            "rebuild it or point SONARE_LIB_PATH at a current build.",
        ) from exc

    return lib
