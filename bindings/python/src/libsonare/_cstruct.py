"""The C-struct base that refuses a numeric field a C type would silently change."""

from __future__ import annotations

import ctypes
from typing import Any, ClassVar, Self

from ._narrowing import _narrow_float, _narrow_int

# ctypes type codes for the integer widths, taken from the field's own type so a
# platform alias (``c_int32 is c_int``, ``c_size_t is c_ulong``) needs no table.
# ``c_bool`` ('?') and the pointer types carry no range to leave.
_INTEGER_CODES = frozenset("bBhHiIlLqQ")

# The 32-bit float code, read off the field the same way. It is the only float
# code listed, because a Python float is an IEEE double: 'd' converts nothing,
# so a ``c_double`` field has no fold to refuse.
_FLOAT32_CODE = "f"


def _bounds_for(ctype: Any) -> tuple[int, int] | None:
    """The inclusive range ``ctype`` represents, or None if it is not an integer."""
    code = getattr(ctype, "_type_", None)
    if not isinstance(code, str) or code not in _INTEGER_CODES:
        return None
    bits = ctypes.sizeof(ctype) * 8
    if ctype(-1).value == -1:
        return -(1 << (bits - 1)), (1 << (bits - 1)) - 1
    return 0, (1 << bits) - 1


def _is_float32(ctype: Any) -> bool:
    """Whether ``ctype`` is the C ``float`` a Python double narrows onto."""
    # An array type's ``_type_`` is its element class rather than a code string,
    # which is what keeps ``c_float * N`` out of the scalar set.
    return getattr(ctype, "_type_", None) == _FLOAT32_CODE


class CStruct(ctypes.Structure):
    """A ``ctypes.Structure`` whose numeric fields refuse a value the C type folds.

    ctypes applies the C conversion on assignment, so a field declared ``int32_t``
    takes ``2**32 + 2`` as 2 and one declared ``size_t`` takes ``-1`` as the
    largest representable size. A wrapped value is always inside the field's own
    type, so nothing downstream — not the C ABI's validators, not the core — can
    tell it from a setting the caller chose; and where 0 means "keep the default",
    which it does throughout the versioned configs here, a wrapped value is
    indistinguishable from an omitted one.

    A ``float`` field folds the same way, by saturating rather than wrapping:
    ``c_float`` halves the exponent range of the IEEE double a Python float is,
    so ``1e40`` arrives as ``inf``. That is the same defect — a quantity becoming
    a value the field reads as something other than a quantity — and it is worse
    on the fields documented to read a non-finite as "unspecified", where the
    overflowed request cannot be told from a deliberate one. Precision loss is
    not this defect: ``0.1`` rounded to the nearest ``float`` is still the
    quantity the caller asked for, and is accepted.

    Deriving the bound from the declared field type rather than from a per-field
    table is what makes this reach a field added later: a new ``_fields_`` entry
    is covered the moment it is declared. The interception covers direct
    assignment, an element of a ``Structure`` array, and both the keyword and the
    positional constructor.

    A ``bool`` is refused for the same reason it is in the argument readers: it
    is an ``int`` subclass and can never fail a range check, so a field that
    genuinely carries a flag spells the 0/1 out where it is marshalled.

    Left uncovered, each because there is no fold to refuse or nowhere to
    intercept it:

    - ``c_double`` fields: a Python float already is the field's own type.
    - ``c_bool`` and the pointer types: no range to leave.
    - An array-typed field (``c_float * N``): writing an element reaches the
      array object without passing through this ``__setattr__``, so elements
      are unguarded. Assigning a whole array is passed through unchanged.
    """

    __slots__ = ()

    # The C function a struct with a ``struct_size`` field starts from: it writes sizeof and
    # the defaults, so a construction seeds them before applying its own arguments.
    _c_init_: ClassVar[str | None] = None
    # For a struct that has grown since its first release, the C function taking the size to
    # initialize; the plain init of such a struct writes only the first released size.
    _c_init_sized_: ClassVar[str | None] = None

    # Read through ``cls.__dict__`` rather than attribute lookup, so a subclass
    # builds its own table instead of inheriting its parent's.
    _integer_bounds_cache: ClassVar[dict[str, tuple[int, int]]]
    _float_fields_cache: ClassVar[frozenset[str]]
    _field_names_cache: ClassVar[frozenset[str]]

    @classmethod
    def _integer_bounds(cls) -> dict[str, tuple[int, int]]:
        """Field name to inclusive range, built once per struct on first write."""
        bounds = cls.__dict__.get("_integer_bounds_cache")
        if bounds is None:
            bounds = {}
            for field in getattr(cls, "_fields_", ()):
                span = _bounds_for(field[1])
                if span is not None:
                    bounds[field[0]] = span
            cls._integer_bounds_cache = bounds
        return bounds

    @classmethod
    def _float_fields(cls) -> frozenset[str]:
        """Names of the scalar ``c_float`` fields, built once per struct as above."""
        names = cls.__dict__.get("_float_fields_cache")
        if names is None:
            names = frozenset(
                field[0] for field in getattr(cls, "_fields_", ()) if _is_float32(field[1])
            )
            cls._float_fields_cache = names
        return names

    @classmethod
    def _field_names(cls) -> frozenset[str]:
        """Every declared field name, built once per struct as above."""
        names = cls.__dict__.get("_field_names_cache")
        if names is None:
            names = frozenset(field[0] for field in getattr(cls, "_fields_", ()))
            cls._field_names_cache = names
        return names

    def __init__(self, *args: Any, **kwargs: Any) -> None:
        cls = type(self)
        init = cls._c_init_
        if init is None:
            super().__init__(*args, **kwargs)
            return
        super().__init__()
        from ._runtime import _get_lib

        lib = _get_lib()
        if cls._c_init_sized_ is not None:
            getattr(lib, cls._c_init_sized_)(ctypes.byref(self), ctypes.sizeof(cls))
        else:
            getattr(lib, init)(ctypes.byref(self))
        # The library writes the size it was built with; a mirror of another size would hand
        # every entry a layout the library does not read.
        if self.struct_size != ctypes.sizeof(cls):
            from ._errors import ErrorCode, SonareError

            raise SonareError(
                int(ErrorCode.ABI_MISMATCH),
                f"libsonare ABI mismatch: {init} wrote struct_size {self.struct_size}, but this "
                f"Python binding's {cls.__name__} is {ctypes.sizeof(cls)} bytes.",
            )
        # Positional arguments start after struct_size, which only the init function writes.
        named = [field[0] for field in type(self)._fields_ if field[0] != "struct_size"]
        for name, value in zip(named, args, strict=False):
            setattr(self, name, value)
        for name, value in kwargs.items():
            setattr(self, name, value)

    @classmethod
    def _given(cls, **fields: Any) -> Self:
        """Seed through the init function, then write only the fields that are not None."""
        return cls(**{name: value for name, value in fields.items() if value is not None})

    def __setattr__(self, name: str, value: Any) -> None:
        # ctypes keeps an unknown name as a plain attribute, so a renamed field
        # spelled the old way would leave the real field at zero without a word.
        if not name.startswith("_") and name not in type(self)._field_names():
            raise AttributeError(f"{type(self).__name__} has no field '{name}'")
        # An already-built ctypes scalar went through the argument readers, which
        # apply the same range check; re-reading it here would only reject the
        # spelling.
        if not isinstance(value, ctypes._SimpleCData):
            cls = type(self)
            span = cls._integer_bounds().get(name)
            if span is not None:
                value = _narrow_int(value, name, *span)
            elif name in cls._float_fields():
                value = _narrow_float(value, name)
        ctypes.Structure.__setattr__(self, name, value)
