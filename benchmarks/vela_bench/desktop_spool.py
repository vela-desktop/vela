# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""One P3 session owns its private RGB files until the desktop has stopped."""
from contextlib import ExitStack
import hashlib
import os
import re
import select
import tempfile
import time

from . import BenchError
from .archive import atomic_json
from .calibration import CAPTURES
from .pixels import CAPTURE_LIMIT, desktop_png, require_capture_space
from .targets import measured

ACTION_COUNT = {"motion": 10, "responsiveness": 18, "slow-apps": 24}


def frame_size(width, height):
    if (type(width) is not int or type(height) is not int or not 1 <= width <= 8192
            or not 1 <= height <= 8192 or width * height > 16777216):
        raise BenchError("Invalid desktop RGB dimensions")
    return width * height * 3


def require_session_space(directory, profile, phase):
    mode = profile["mode"]
    size = frame_size(mode["width"], mode["height"])
    # All actions coexist until every file is synced. Release each batch
    # after conversion, with room for one full batch of bounded PNGs.
    require_capture_space(directory, CAPTURES * (ACTION_COUNT[phase] * size + CAPTURE_LIMIT))


def _receive(lines, stream, size, deadline):
    # Lines may have consumed part of the binary payload with the final LF.
    if len(lines.pending) > size or stream.write(lines.pending) != len(lines.pending):
        raise BenchError("Invalid desktop RGB prefix")
    remaining = size - len(lines.pending)
    lines.pending.clear()
    pipe = lines.process.stdout.fileno()
    while True:
        wait = deadline - time.monotonic()
        if wait <= 0 or not select.select([pipe], [], [], wait)[0]:
            raise BenchError("Desktop RGB stream deadline")
        if not remaining:
            if os.read(pipe, 1):
                raise BenchError("Trailing desktop RGB data")
            return
        copied = os.splice(pipe, stream.fileno(), min(remaining, 1024 * 1024))
        if not copied:
            raise BenchError("Truncated desktop RGB data")
        remaining -= copied


class CaptureSession:
    """The privileged controller selects all names. The client only owns a pipe."""

    def __init__(self, directory, target):
        measured(target)
        self.directory = directory
        self.target = target
        self.files = ExitStack()
        self.batches = {}
        self.closed = False
        self.observation = None

    def close(self):
        self.closed = True
        self.files.close()

    def _publish(self, result):
        if "base" in result:
            atomic_json(self.directory / f"{self.target}-desktop-base.json", result["base"])
        atomic_json(self.directory / f"{self.target}-desktop.json", result)
        self.observation = None

    @staticmethod
    def _invalidate(result, reason):
        for record in (result, result.get("base")):
            if record is not None:
                record["status"] = "failed"
                record["failures"].append(reason)

    def abort(self):
        # A failed teardown must not leave the controller waiting for images,
        # or lose its record of already issued inputs and capture timestamps.
        try:
            if self.observation is not None:
                self._invalidate(self.observation, "Desktop image finalization interrupted")
                self._publish(self.observation)
        finally:
            self.close()

    def stage(self, lines, stem, rows, deadline):
        if (self.closed or not re.fullmatch(r"[a-z0-9-]+", stem) or stem in self.batches
                or len(self.batches) >= max(ACTION_COUNT.values()) or len(rows) != CAPTURES):
            raise BenchError("Invalid desktop RGB batch")
        width, height = rows[0]["width"], rows[0]["height"]
        size = frame_size(width, height) * CAPTURES
        if any((row["width"], row["height"]) != (width, height) for row in rows):
            raise BenchError("Desktop RGB geometry changed within the action")
        require_capture_space(self.directory, size)
        stream = tempfile.TemporaryFile(dir=self.directory, buffering=0)
        try:
            os.posix_fallocate(stream.fileno(), 0, size)
            _receive(lines, stream, size, deadline)
        except BaseException:
            stream.close()
            raise
        self.files.enter_context(stream)
        self.batches[stem] = stream, rows

    def _encode(self, stem, stream, rows):
        stream.seek(0)
        for index, row in enumerate(rows):
            width, height = row["width"], row["height"]
            size = frame_size(width, height)
            rgb = stream.read(size)
            if len(rgb) != size:
                raise BenchError("Truncated desktop RGB file")
            png = desktop_png(width, height, rgb)
            if len(png) > CAPTURE_LIMIT:
                raise BenchError("Desktop PNG exceeds evidence limit")
            name = f"{self.target}-desktop-{stem}-{index:02d}.png"
            require_capture_space(self.directory, len(png))
            with (self.directory / name).open("xb") as output:
                output.write(png)
            row.update(image_file=name, image_sha256=hashlib.sha256(png).hexdigest())
        if stream.read(1):
            raise BenchError("Trailing desktop RGB file data")
        stream.close()

    def finish(self, result):
        # Even a failed action can carry useful diagnostic frames. Never
        # publish successful evidence until every delayed write has passed.
        if self.closed:
            raise BenchError("Desktop capture session already closed")
        try:
            actions = result.get("base", {}).get("actions", []) + result["actions"]
            if result["status"] == "passed" and (not actions or len(actions) != len(self.batches)
                    or any(action["id"] != stem or action["captures"] is not rows
                           for action, (stem, (_, rows)) in zip(actions, self.batches.items()))):
                raise BenchError("Missing or reordered desktop RGB batch")
            for stream, _ in self.batches.values():
                os.fdatasync(stream.fileno())
            for stem, (stream, rows) in self.batches.items():
                self._encode(stem, stream, rows)
        except (BenchError, OSError) as exc:
            self._invalidate(result, f"Desktop image finalization failed: {exc}")
        finally:
            self.close()
        self._publish(result)
