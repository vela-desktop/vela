# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompute the declared native marker/grid detector from original PNGs."""
import re
from . import BenchError, native_pixels
from .pixels import png_rgb

LEGACY_DETECTOR = 'native-marker-grid-from-original-png-v1'
DETECTOR = 'native-marker-grid-from-original-png-v2'


def _candidates(color):
    # Match the first byte and look ahead for the other two. This preserves
    # overlapping matches even when an unaligned byte triplet also qualifies.
    channels = [b'[' + re.escape(bytes(range(max(0, c - 20), min(255, c + 20) + 1))) + b']'
                for c in color]
    return re.compile(channels[0] + b'(?=' + channels[1] + channels[2] + b')')


_MAGENTA_CANDIDATE = _candidates((208, 32, 208))
_GRIPS = tuple((identity, color, _candidates(color)) for identity, color in
               ((0x715000, (200, 80, 120)), (0x715002, (200, 120, 80))))


def _close(value, color):
    return all(abs(a - b) <= 20 for a, b in zip(value, color))


def _frame(pixel, width, x, y, legacy):
    for stride in (17, 8):
        tail = x + 48 + 32 * stride
        if (tail + 16 > width or not _close(pixel(tail - 16, y), (32, 64, 224))
                or not _close(pixel(tail, y), (224, 128, 32))):
            continue
        if _close(pixel(tail, y + 31), (224, 128, 32)):
            frame = 0
            for bit in range(32):
                color = pixel(x + 32 + bit * stride + stride // 2, y + 16)
                if all(v > 200 for v in color):
                    frame |= 1 << bit
                elif not _close(color, (32, 40, 48)):
                    break
            else:
                return frame
        if legacy:
            # v1 committed to the first stride with a matching top footer.
            break
    return None


def _exact_grips(rgb, color):
    # Reproduce v1's three-byte advance even after an unaligned match.
    needle = bytes(color)
    offset = 0
    while (at := rgb.find(needle, offset)) >= 0:
        yield at
        offset = at + 3


def _rectangles(rgb, width, height, pixel, found, legacy):
    rectangles = {}
    for identity, color, pattern in _GRIPS:
        headers = [m for m in found if m['frame'] == identity]
        if len(headers) != 1:
            continue
        header = headers[0]
        # Match sceneRectangles() in vela-bench-desktop. v1 instead searched
        # the entire image for an exact match, including impossible corners.
        offsets = _exact_grips(rgb, color) if legacy else (m.start() for m in pattern.finditer(rgb))

        def matches(x, y):
            sample = pixel(x, y)
            return sample == color if legacy else _close(sample, color)

        grip = None
        for offset in offsets:
            if offset % 3:
                continue
            y, x = divmod(offset // 3, width)
            if not legacy and (x < header['x'] or y < header['y'] + 32):
                continue
            if (x + 16 > width or y + 16 > height or matches(x - 1, y) or matches(x, y - 1)
                    or not all(matches(x + dx, y + dy) for dx, dy in ((15, 0), (0, 15), (15, 15), (8, 8)))):
                continue
            if grip is not None:
                grip = None  # More than one eligible corner is ambiguous.
                break
            grip = x + 8, y + 8
        if grip is not None:
            x, y = header['x'] - 16, header['y'] - 16
            cx, cy = grip
            rectangles[str(identity)] = [x, y, cx - x + 16, cy - y + 16]
    return rectangles


def evidence(path, *, raw=None, row_cache=None, detector=DETECTOR):
    """Use one declared detector for the entire capture, never retry another."""
    if detector not in (DETECTOR, LEGACY_DETECTOR):
        raise BenchError('Unknown desktop pixel detector')
    legacy = detector == LEGACY_DETECTOR
    width, height, rgb = png_rgb(path, raw=raw, row_cache=row_cache)

    if not legacy:
        result = native_pixels.desktop(rgb, width, height)
        if result is not None:
            return result

    def pixel(x, y):
        if not 0 <= x < width or not 0 <= y < height:
            return (-999,) * 3
        at = (y * width + x) * 3
        return tuple(rgb[at:at+3])

    found = []
    for match in _MAGENTA_CANDIDATE.finditer(rgb):
        if match.start() % 3:
            continue
        y, x = divmod(match.start() // 3, width)
        if x + 320 > width or y + 32 > height:
            continue
        if (not _close(pixel(x + 15, y), (208, 32, 208)) or not _close(pixel(x + 16, y), (32, 208, 32))
                or not _close(pixel(x + 31, y), (32, 208, 32)) or y and _close(pixel(x, y - 1), (208, 32, 208))
                or not _close(pixel(x, y + 31), (208, 32, 208))):
            continue
        frame = _frame(pixel, width, x, y, legacy)
        if frame is not None:
            found.append({'x': x, 'y': y, 'frame': frame, 'marker': 'vela-frame-id-v2'})
            if len(found) > 16:
                raise BenchError('Ambiguous desktop pixel markers')
    tiles = []
    for y in range(18):
        for x in range(32):
            r, g, b = pixel((2*x+1)*width//64, (2*y+1)*height//36)
            tiles.append((r << 16) | (g << 8) | b)
    return {'width': width, 'height': height, 'tiles': tiles, 'markers': found,
            'rectangles': _rectangles(rgb, width, height, pixel, found, legacy)}
