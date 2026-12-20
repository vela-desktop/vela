#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Check vela-pattern pixels against the buffer reported by the client.

Read the client's log for this frame from standard input. Each pixel encodes
its coordinates in the buffer. Voting locates the origin only. A missing row
or column must never shrink the rectangle under test.
"""

import argparse
import math
from pathlib import Path
import re
import sys


STATES = ("opened", "snapped left", "snapped right", "maximized", "restored")


def client_buffer(log, scale):
    """Use the last draw, including any resizes or preferred-scale changes."""
    line = next((s for s in reversed(log.splitlines()) if s.startswith("vela-pattern: ")), "")
    match = re.fullmatch(r"vela-pattern: (\d+)x(\d+) logical, scale (\d+)/120, buffer (\d+)x(\d+)", line)
    if not match:
        raise ValueError(f"missing or invalid client buffer record: {line!r}")
    lw, lh, units, bw, bh = map(int, match.groups())
    if not math.isfinite(scale) or units <= 0 or units != math.floor(120 * scale + 0.5):
        raise ValueError(f"expected scale {scale}, client reported {units}/120")
    if min(bw, bh) <= 0 or (bw, bh) != ((lw * units + 60) // 120, (lh * units + 60) // 120):
        raise ValueError(f"inconsistent buffer dimensions: {line}")
    return lw, lh, units, bw, bh


def tile_divider(width, units):
    """Derive the shared edge from output geometry, independently of the capture."""
    def exact(pixels):
        # Invert round(logical * units / 120). The first logical size
        # reaching the lower bound must also fall below the upper bound.
        logical = (120 * pixels - 60 + units - 1) // units
        return logical > 0 and logical * units < 120 * pixels + 60

    middle = (width + 1) // 2
    # Keep a nonempty interval to the next grid line at 7/12.
    if middle + 1 >= (7 * width + 6) // 12 or (exact(middle) and exact(width - middle)):
        return middle
    if exact(middle + 1) and exact(width - middle - 1):
        return middle + 1
    return middle


def visible_box(state, buffer, output, origin):
    """Validate the state and return the visible rectangle and corner exclusion."""
    lw, lh, units, bw, bh = buffer
    w, h = output
    x, y = origin
    if state in ("opened", "restored"):
        if (lw, lh) != (401, 301) or x < 0 or y < 0 or x + bw > w or y + bh > h:
            raise ValueError(f"expected a fully visible 401x301 logical window, got {lw}x{lh} at {origin}")
        return x, y, x + bw, y + bh, math.ceil(8 * units / 120) + 1

    # This headless output has no panels or neighbours. A tile must fill its
    # area exactly. Only the smallest unavoidable excess can spill past the
    # outside edge, never into the other tile (docs/renderer.md §3.5).
    middle = tile_divider(w, units)
    left = middle if state == "snapped right" else 0
    right = middle if state == "snapped left" else w
    expected_x = right - bw if state == "snapped left" else left
    for target, logical, pixels in ((right - left, lw, bw), (h, lh, bh)):
        if pixels < target or (pixels > target and ((logical - 1) * units + 60) // 120 >= target):
            raise ValueError(f"buffer {bw}x{bh} does not fit {right - left}x{h}")
    if origin != (expected_x, 0):
        raise ValueError(f"expected buffer origin {(expected_x, 0)}, got {origin}")
    return left, 0, right, h, 0


def compare(img, state, buffer, output):
    import numpy as np

    h, w, _ = img.shape
    # A truncated capture must not turn a missing edge into an allowed
    # off-screen spill on a smaller output.
    if (w, h) != output:
        raise ValueError(f"expected a {output[0]}x{output[1]} capture, got {w}x{h}")
    r, g, b = img.astype(np.int32).transpose(2, 0, 1)
    px = r + 256 * (b >> 4)
    py = g + 256 * (b & 15)
    ys, xs = np.ogrid[0:h, 0:w]
    # Coordinates in the pattern use 12 bits on each axis.
    stride = w + 4096
    key = (ys - py) * stride + (xs - px + 4096)
    values, counts = np.unique(key, return_counts=True)
    y, shifted_x = divmod(int(values[np.argmax(counts)]), stride)
    origin = (shifted_x - 4096, y)
    x0, y0, x1, y1, corner = visible_box(state, buffer, output, origin)
    region = key[y0:y1, x0:x1] == values[np.argmax(counts)]
    if corner:
        # Only floating windows have rounded corners.
        region[:corner, :corner] = True
        region[:corner, -corner:] = True
        region[-corner:, :corner] = True
        region[-corner:, -corner:] = True
    bad = int(region.size - region.sum())
    checked = region.size - 4 * corner**2
    status = "DIFFERENT" if bad else "OK"
    print(f"{state:<22} window {x1 - x0}x{y1 - y0} at ({x0},{y0}), buffer origin {origin}: "
          f"{bad} of {checked} pixels differ  {status}")
    if bad:
        by, bx = np.nonzero(~region)
        print(f"{'':<22} first errors: {list(zip((bx[:5] + x0).tolist(), (by[:5] + y0).tolist()))}")
    return bad


def main():
    import numpy as np
    from PIL import Image

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("screenshot", type=Path)
    parser.add_argument("state", choices=STATES)
    parser.add_argument("--scale", type=float, required=True)
    parser.add_argument("--output-size", nargs=2, type=int, metavar=("WIDTH", "HEIGHT"), required=True)
    args = parser.parse_args()
    try:
        buffer = client_buffer(sys.stdin.read(), args.scale)
        with Image.open(args.screenshot) as shot:
            return int(compare(np.asarray(shot.convert("RGB")), args.state, buffer, tuple(args.output_size)) != 0)
    except (OSError, ValueError) as error:
        print(f"{args.state}: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
