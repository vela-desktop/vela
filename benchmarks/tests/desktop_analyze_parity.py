#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The two P3 pixel detectors agree: vela-bench-desktop --analyze, which the
capture route records, and desktop_pixels.evidence, which the audit recomputes
from the original PNGs. Scenes are drawn as vela-bench-scene paints them."""
import base64
import json
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from vela_bench.desktop_pixels import evidence  # noqa: E402
from vela_bench.pixels import png_bytes  # noqa: E402

SCENE, PEER = 0x715000, 0x715002
BACKGROUND, WINDOW = (8, 16, 24), (32, 40, 48)
WIDTH, HEIGHT = 1600, 900


class Picture:
    def __init__(self):
        self.rgb = bytearray(bytes(BACKGROUND) * (WIDTH * HEIGHT))

    def fill(self, x, y, w, h, color):
        for row in range(y, y + h):
            self.rgb[(row * WIDTH + x) * 3:(row * WIDTH + x + w) * 3] = bytes(color) * w

    def scene(self, x, y, w, h, identity=SCENE, drift=(0, 0, 0), grip_drift=None):
        """vela-bench-scene's marker vocabulary; drift moves every colour but
        the window background, as a colour pipeline would."""
        def tint(color, shift=drift):
            return tuple(max(0, min(255, c + d)) for c, d in zip(color, shift))
        stride = 8 if w < 640 else 17
        self.fill(x, y, w, h, WINDOW)
        self.fill(x + 16, y + 16, 16, 32, tint((208, 32, 208)))
        self.fill(x + 32, y + 16, 16, 32, tint((32, 208, 32)))
        for bit in range(32):
            self.fill(x + 48 + bit * stride, y + 16, stride, 32, tint((255, 255, 255)) if identity >> bit & 1 else WINDOW)
        self.fill(x + 48 + 32 * stride, y + 16, 16, 32, tint((32, 64, 224)))
        self.fill(x + 64 + 32 * stride, y + 16, 16, 32, tint((224, 128, 32)))
        grip = (200, 80, 120) if identity == SCENE else (200, 120, 80)
        self.fill(x + w - 24, y + h - 24, 16, 16, tint(grip, grip_drift or drift))
        return self


def narrow_decoy():
    # A full stride-17 footer outside the 400-pixel scene. Its bits are
    # invalid, so the decoder must still try the real stride-8 marker.
    picture = Picture().scene(200, 50, 400, 300)
    picture.fill(200 + 16 + 32 + 32 * 17, 50 + 16, 1, 1, (32, 64, 224))
    picture.fill(200 + 16 + 48 + 32 * 17, 50 + 16, 1, 1, (224, 128, 32))
    picture.fill(200 + 16 + 48 + 32 * 17, 50 + 16 + 31, 1, 1, (224, 128, 32))
    return picture


def both(binary, picture, directory, name):
    path = Path(directory) / (name + '.png')
    path.write_bytes(png_bytes(WIDTH, HEIGHT, picture.rgb))
    native = subprocess.run([binary, '--analyze', str(path)], capture_output=True, text=True, timeout=30)
    assert native.returncode == 0, (name, native.stderr)
    native = json.loads(native.stdout)
    audit = evidence(path)
    archived = evidence(path, raw=base64.b64decode(native['png_base64'], validate=True))
    for key in ('width', 'height', 'markers', 'tiles', 'rectangles'):
        assert native[key] == audit[key], (name, key, native[key], audit[key])
        assert native[key] == archived[key], (name, key, 'saved PNG differs', archived[key])
    return audit


def frames(result):
    return sorted(marker['frame'] for marker in result['markers'])


def main(binary):
    if not __debug__:
        raise RuntimeError('Pixel parity checks require Python assertions')
    with tempfile.TemporaryDirectory(prefix='vela-p3-parity-') as directory:
        result = both(binary, Picture().scene(100, 120, 640, 360), directory, 'exact')
        assert frames(result) == [SCENE] and result['rectangles'] == {str(SCENE): [100, 120, 640, 360]}, result
        # A pipeline moving channels by a few steps keeps both the marker and
        # the rectangle.
        result = both(binary, Picture().scene(100, 120, 640, 360, drift=(3, -2, 1)), directory, 'drift')
        assert result['rectangles'] == {str(SCENE): [100, 120, 640, 360]}, result
        # Narrow windows use the 8-pixel identity stride.
        result = both(binary, Picture().scene(900, 50, 400, 300), directory, 'narrow')
        assert frames(result) == [SCENE] and result['rectangles'] == {str(SCENE): [900, 50, 400, 300]}, result
        result = both(binary, narrow_decoy(), directory, 'narrow-stride17-decoy')
        assert frames(result) == [SCENE] and result['rectangles'] == {str(SCENE): [200, 50, 400, 300]}, result
        # The scene and its Alt+Tab peer side by side.
        result = both(binary, Picture().scene(50, 50, 640, 360).scene(720, 420, 640, 360, PEER), directory, 'two')
        assert result['rectangles'] == {str(SCENE): [50, 50, 640, 360], str(PEER): [720, 420, 640, 360]}, result
        # A unique grip cannot disambiguate two headers of the same identity.
        picture = Picture().scene(50, 50, 640, 360, grip_drift=(21, 0, 0)).scene(720, 420, 640, 360)
        result = both(binary, picture, directory, 'duplicate-header')
        assert frames(result) == [SCENE, SCENE] and result['rectangles'] == {}, result
        # A second grip-coloured square is ambiguous: no rectangle, no guess.
        picture = Picture().scene(100, 120, 640, 360)
        picture.fill(1400, 800, 16, 16, (200, 80, 120))
        result = both(binary, picture, directory, 'ambiguous')
        assert frames(result) == [SCENE] and result['rectangles'] == {}, result
        # The tolerance of 20 is inclusive on each channel.
        result = both(binary, Picture().scene(100, 120, 640, 360, grip_drift=(20, -20, 20)), directory, 'limit')
        assert result['rectangles'] == {str(SCENE): [100, 120, 640, 360]}, result
        result = both(binary, Picture().scene(100, 120, 640, 360, grip_drift=(21, 0, 0)), directory, 'far')
        assert frames(result) == [SCENE] and result['rectangles'] == {}, result
        # A valid grip square above and left of the marker cannot be the
        # window's corner: it neither makes a rectangle nor a negative one...
        picture = Picture().scene(100, 120, 640, 360, grip_drift=(25, 0, 0))
        picture.fill(20, 20, 16, 16, (200, 80, 120))
        result = both(binary, picture, directory, 'far-upper-left')
        assert frames(result) == [SCENE] and result['rectangles'] == {}, result
        # ...nor makes the real corner ambiguous.
        picture = Picture().scene(100, 120, 640, 360)
        picture.fill(20, 20, 16, 16, (200, 80, 120))
        result = both(binary, picture, directory, 'exact-upper-left-square')
        assert result['rectangles'] == {str(SCENE): [100, 120, 640, 360]}, result
    print('vela-bench-desktop --analyze and desktop_pixels.evidence agree on markers, tiles and rectangles.')


if __name__ == '__main__':
    main(sys.argv[1])
