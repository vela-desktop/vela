# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Checked bindings for the private C17 pixel operations.

The installed helper uses its own verified code directory. Source-only
reports retain the Python oracle unless the caller loads a specific build.
An error from a selected engine never retries on the other implementation.
"""
from collections import Counter
import ctypes as ct
import os
from pathlib import Path

from . import BenchError

_INSTALLED = Path("/usr/local/libexec/vela-benchmark/libvela-bench-pixels.so")
_library = None


class _Marker(ct.Structure):
    _fields_ = [(name, ct.c_uint32) for name in ("x", "y", "frame")]


class _Evidence(ct.Structure):
    _fields_ = [
        ("markers", _Marker * 16),
        ("rectangles", (ct.c_int32 * 4) * 2),
        ("tiles", ct.c_uint32 * (32 * 18)),
    ]


class _Comparison(ct.Structure):
    _fields_ = [(name, ct.c_int32) for name in ("bad", "checked", "offscreen", "left", "top", "right", "bottom")]


def _bind(lib):
    image = (ct.c_void_p, ct.c_size_t, ct.c_uint32, ct.c_uint32)
    output = (ct.c_void_p, ct.c_size_t)
    lib.vela_pixels_filter_v1.argtypes = (*image, *output)
    lib.vela_pixels_filter_v1.restype = ct.c_int
    lib.vela_pixels_decode_v1.argtypes = (*image, ct.c_uint32, *output)
    lib.vela_pixels_decode_v1.restype = ct.c_int
    lib.vela_pixels_desktop_v2.argtypes = (*image, *output)
    lib.vela_pixels_desktop_v2.restype = ct.c_int
    lib.vela_pixels_points_v1.argtypes = (*image, ct.c_uint32, *output)
    lib.vela_pixels_points_v1.restype = ct.c_int
    pattern = (ct.c_void_p, ct.c_size_t, ct.c_int, ct.c_int, ct.c_int, ct.c_int)
    lib.vela_pixels_votes_v1.argtypes = (*pattern, *output)
    lib.vela_pixels_votes_v1.restype = ct.c_int
    lib.vela_pixels_compare_v1.argtypes = (*pattern, ct.c_int, ct.c_int, ct.c_int, *output)
    lib.vela_pixels_compare_v1.restype = ct.c_int
    return lib


def load(path):
    """Select a trusted installation or an explicit unprivileged build."""
    global _library
    path = Path(path)
    if not path.is_absolute() or ((os.geteuid() == 0 or os.getuid() == 0) and path != _INSTALLED):
        raise BenchError("Unsafe native pixel library path")
    try:
        if path == _INSTALLED:
            from .host import trusted
            trusted(path)
        _library = _bind(ct.CDLL(str(path)))
    except (OSError, AttributeError) as exc:
        raise BenchError(f"Cannot load the native pixel library at {path}: {exc}") from exc


def activate_installed(layout, record):
    """Call only after verifying ownership and hashes for the complete installation."""
    if (_library is None and Path(__file__).parent == _INSTALLED.parent / "vela_bench"
            and layout.helper.parent == _INSTALLED.parent and str(_INSTALLED) in record["files"]):
        load(_INSTALLED)


def _buffer(data):
    if type(data) is bytes:
        return data
    if type(data) is bytearray:
        return (ct.c_uint8 * len(data)).from_buffer(data)
    raise BenchError("Invalid native pixel buffer type")


def _geometry(width, height):
    if (type(width) is not int or type(height) is not int or not 1 <= width <= 8192
            or not 1 <= height <= 8192 or width * height > 16777216):
        raise BenchError("Invalid native pixel geometry")


def decode(decoded, width, height, channels):
    lib = _library
    if lib is None:
        return None
    _geometry(width, height)
    if channels not in (3, 4):
        raise BenchError("Invalid PNG channels")
    rgb = bytearray(width * height * 3)
    if lib.vela_pixels_decode_v1(_buffer(decoded), len(decoded), width, height, channels, _buffer(rgb), len(rgb)):
        raise BenchError("Unknown PNG filter or invalid scanline data")
    return rgb


def desktop(rgb, width, height):
    lib = _library
    if lib is None:
        return None
    _geometry(width, height)
    result = _Evidence()
    count = lib.vela_pixels_desktop_v2(_buffer(rgb), len(rgb), width, height, ct.byref(result), ct.sizeof(result))
    if count == -2:
        raise BenchError("Ambiguous desktop pixel markers")
    if not 0 <= count <= len(result.markers):
        raise BenchError("Invalid native desktop pixel buffer")
    markers = [{"x": m.x, "y": m.y, "frame": m.frame, "marker": "vela-frame-id-v2"}
               for m in result.markers[:count]]
    rectangles = {str(identity): list(rect) for identity, rect in zip((0x715000, 0x715002), result.rectangles)
                  if rect[2]}
    return {"width": width, "height": height, "tiles": list(result.tiles), "markers": markers,
            "rectangles": rectangles}


def color_points(rgb, width, color):
    lib = _library
    if lib is None:
        return None
    if type(width) is not int or width <= 0 or len(color) != 3:
        raise BenchError("Invalid corpus marker input")
    height = len(rgb) // (3 * width)
    _geometry(width, height)
    points = (ct.c_uint32 * 65536)()
    count = lib.vela_pixels_points_v1(_buffer(rgb), len(rgb), width, height, int.from_bytes(color, "big"),
                                     points, len(points))
    if count == -2:
        raise BenchError("Corpus marker exceeds bounded area")
    if not 0 <= count <= len(points):
        raise BenchError("Invalid native corpus pixel buffer")
    return set(points[:count])


def pattern_origin(rgb, width, height, bw, bh):
    lib = _library
    if lib is None:
        return None
    _geometry(width, height)
    slots = ((width + 3) // 4) * ((height + 3) // 4)
    votes = (ct.c_uint32 * slots)()
    count = lib.vela_pixels_votes_v1(_buffer(rgb), len(rgb), width, height, bw, bh, votes, slots)
    if not 0 <= count <= slots:
        raise BenchError("Invalid native coordinate pattern")
    if not count:
        raise BenchError("No complete identified coordinate pattern")
    # Count the packed votes without copying them into a list of Python integers.
    packed, hits = Counter(memoryview(votes).cast("B").cast("I")[:count]).most_common(1)[0]
    return ((packed >> 16) - 2, (packed & 65535) - 2), hits


def pattern_comparison(rgb, width, height, bw, bh, ox, oy, corner):
    lib = _library
    if lib is None:
        return None
    _geometry(width, height)
    result = _Comparison()
    if lib.vela_pixels_compare_v1(_buffer(rgb), len(rgb), width, height, bw, bh, ox, oy, corner,
                                   ct.byref(result), ct.sizeof(result)):
        raise BenchError("Invalid native coordinate comparison")
    return result.bad, result.checked, result.offscreen, [result.left, result.top, result.right, result.bottom]


def filter_rows(rgb, width, height):
    lib = _library
    if lib is None:
        return None
    _geometry(width, height)
    filtered = bytearray((width * 3 + 1) * height)
    if lib.vela_pixels_filter_v1(_buffer(rgb), len(rgb), width, height, _buffer(filtered), len(filtered)):
        raise BenchError("Invalid native desktop RGB buffer")
    return filtered
