#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the P3 metadata and binary trailer against a private ScreenShot2 fixture."""

import importlib.util
import json
import os
from pathlib import Path
import select
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

BACKEND = "kwin-screenshot2-v1"
NAME = "org.kde.KWin.ScreenShot2"
WIDTH, HEIGHT = 17, 9  # Includes padding in both source rows and the RGB888 QImage.


class RawCapture(unittest.TestCase):
    def setUp(self):
        from gi.repository import Gio, GLib

        root = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="vela-p3-raw-")))
        self.env = {"PATH": "/usr/bin:/bin", "DBUS_SYSTEM_BUS_ADDRESS": f"unix:path={root}/no-system-bus",
                    "WAYLAND_DISPLAY": "wayland-absent"}
        for key in ("HOME", "XDG_RUNTIME_DIR", "XDG_STATE_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"):
            (root / key).mkdir(mode=0o700)
            self.env[key] = str(root / key)
        daemon = Gio.TestDBus.new(Gio.TestDBusFlags.NONE)
        daemon.up()
        self.addCleanup(daemon.down)
        address = daemon.get_bus_address()
        self.assertTrue(address)
        self.env["DBUS_SESSION_BUS_ADDRESS"] = address
        flags = Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION
        bus = Gio.DBusConnection.new_for_address_sync(address, flags, None, None)
        self.addCleanup(bus.close_sync, None)
        interface = Gio.DBusNodeInfo.new_for_xml(f"""<node><interface name="{NAME}">
          <method name="CaptureScreen"><arg type="s"/><arg type="a{{sv}}"/><arg type="h"/>
          <arg type="a{{sv}}" direction="out"/></method></interface></node>""")
        self.context = GLib.MainContext.default()
        self.calls = []
        self.failure = None

        def capture(connection, sender, path, interface, member, parameters, invocation):
            connector, options, index = parameters.unpack()
            writer = invocation.get_message().get_unix_fd_list().get(index)
            i = len(self.calls)
            self.calls.append((connector, options))
            w = WIDTH + int(self.failure == "resize" and i == 1)
            # Alternate native RGB32 and RGB888 so a shallow copy of the input is observable.
            fmt = 4 if i % 2 == 0 else 13
            stride = 4 * w + 4 if fmt == 4 else (3 * w + 3) & ~3
            color = bytes((i, 42, 255 - i))
            source = (int.from_bytes(b"\xff" + color, "big").to_bytes(4, sys.byteorder) if fmt == 4 else color)
            pixels = (source * w).ljust(stride, b"\xee") * HEIGHT
            if self.failure == "short":
                pixels = pixels[:-1]
            with os.fdopen(writer, "wb") as stream:
                stream.write(pixels)
            if self.failure == "stride":
                stride = 1
            reply = {"type": GLib.Variant("s", "raw"), "width": GLib.Variant("u", w),
                     "height": GLib.Variant("u", HEIGHT), "stride": GLib.Variant("u", stride),
                     "format": GLib.Variant("u", fmt)}
            invocation.return_value(GLib.Variant("(a{sv})", (reply,)))

        bus.register_object("/org/kde/KWin/ScreenShot2", interface.interfaces[0], capture, None, None)
        result = bus.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                               "RequestName", GLib.Variant("(su)", (NAME, 4)), None, Gio.DBusCallFlags.NONE, 3000, None)
        self.assertEqual(result.unpack(), (1,))

    def collect(self, backend=BACKEND):
        process = self.enterContext(subprocess.Popen(
            [ADAPTER, "--capture-raw", "DP-1", backend], env=self.env, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, stdin=subprocess.DEVNULL, bufsize=0))
        self.addCleanup(process.kill)
        deadline = time.monotonic() + 8
        data = bytearray()
        received_baseline = False
        while time.monotonic() < deadline:
            while self.context.pending():
                self.context.iteration(False)
            if select.select([process.stdout], [], [], .01)[0]:
                part = os.read(process.stdout.fileno(), 65536)
                if not part:
                    break
                data.extend(part)
                if not received_baseline and data.count(b"\n") >= 2:
                    received_baseline = True
                    # Pointer injection after the second record cannot wait for the full batch.
                    self.assertLess(len(self.calls), 12)
        else:
            self.fail("Timed out collecting the native capture stream")
        code = process.wait(timeout=2)
        if not code:
            self.assertTrue(received_baseline)
        return code, process.stderr.read(), data

    def test_action(self):
        code, error, stream = self.collect()
        self.assertEqual(code, 0, error)
        self.assertEqual(self.calls, [("DP-1", {"native-resolution": True, "include-cursor": False,
                                               "hide-caller-windows": False})] * 12)
        *lines, trailer = stream.split(b"\n", 12)
        self.assertEqual(len(lines), 12)
        expected = bytearray()
        end = 0
        for i, line in enumerate(lines):
            row = json.loads(line)
            start = int(row.pop("begin_monotonic_ns"))
            self.assertGreaterEqual(start, end)
            end = int(row.pop("end_monotonic_ns"))
            self.assertGreaterEqual(end, start)
            color = bytes((i, 42, 255 - i))
            self.assertEqual(row, {"event": "capture", "backend": BACKEND, "index": i, "width": WIDTH,
                                   "height": HEIGHT, "markers": [], "rectangles": {},
                                   "tiles": [int.from_bytes(color, "big")] * 576})
            expected.extend(color * (WIDTH * HEIGHT))
        self.assertEqual(trailer, expected)

    def test_stride(self):
        self.failure = "stride"
        code, error, stream = self.collect()
        self.assertNotEqual(code, 0)
        self.assertIn(b"invalid capture geometry", error)
        self.assertFalse(stream)

    def test_short_frame(self):
        self.failure = "short"
        code, error, stream = self.collect()
        self.assertNotEqual(code, 0)
        self.assertIn(b"capture writer closed early", error)
        self.assertFalse(stream)

    def test_resize(self):
        self.failure = "resize"
        code, error, stream = self.collect()
        self.assertNotEqual(code, 0)
        self.assertIn(b"capture geometry changed", error)
        self.assertEqual(json.loads(stream)["index"], 0)

    def test_no_backend_substitution(self):
        for backend in ("unknown", "ext-image-copy-capture-v1"):
            code, _, stream = self.collect(backend)
            self.assertNotEqual(code, 0)
            self.assertFalse(stream)
            self.assertFalse(self.calls)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: raw_capture.py BUILD/tools/vela-bench-desktop")
    if os.getuid() == 0 or not shutil.which("dbus-daemon"):
        sys.exit(77)
    if importlib.util.find_spec("gi") is None:
        sys.exit(77)
    ADAPTER = Path(sys.argv.pop()).resolve(strict=True)
    unittest.main(verbosity=2)
