# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Exercise Settings' rendered text and controls on a private desktop."""

from collections import Counter
import json
import math
import os
import socket
import unittest

import harness
from harness import BUILD, Image, PrivateBus, Session, TIME_SCALE


SETTINGS = os.path.join(BUILD, "settings", "vela-settings")
SCALES = (1, 1.25, 1.5, 1.75, 2)


@unittest.skipUnless(os.path.exists(SETTINGS), "Settings not built (VELA_BUILD_SHELL=OFF)")
class SettingsText(unittest.TestCase):
    def setUp(self):
        bus = self.enterContext(PrivateBus())
        env = {"DBUS_SESSION_BUS_ADDRESS": bus.address, "XDG_RUNTIME_DIR": bus.env["XDG_RUNTIME_DIR"]}
        self.vela = self.enterContext(Session(size="2560x1600@120", env=env))
        self.vela.input("move", 20, 20)  # Keep hover out of the samples.

    def set_scale(self, scale):
        self.vela.randr("--output", "HEADLESS-1", "--scale", scale)
        self.vela.wait_for(lambda s: s.output["scale"] == scale, what=f"output scale {scale}")

    def test_power_controls_follow_shell_revisions(self):
        # Provide only the shell's policy socket. The real Settings window
        # has no access to the host's session, power services or config.
        server = self.enterContext(socket.socket(socket.AF_UNIX))
        server.bind(self.vela.socket_path + ".power")
        server.listen()
        server.settimeout(5 * TIME_SCALE)
        env = dict(self.vela.client_env, QT_QPA_PLATFORM="wayland", QT_WAYLAND_RECONNECT="0")
        window = self.vela.open_window(command=[SETTINGS, "--page", "power"], env=env, timeout=15)
        w = self.vela.state().window(window)
        right, top = round(w["x"] + w["w"]), round(w["y"])
        peer = self.enterContext(server.accept()[0])
        peer.settimeout(5 * TIME_SCALE)
        requests = self.enterContext(peer.makefile("rb"))

        def publish(message):
            peer.sendall(json.dumps(message).encode() + b"\n")

        def timer_labels(y):
            # At 100% sample just the text in the two 160px choices, 12px
            # apart. Keep indicators, borders and focus rings out of view.
            path = os.path.join(self.vela.directory, "timers.png")
            self.vela.screenshot(path, region=(right - 365, top + y - 12, 232, 24))
            rows = Image.read(path).rows
            return [[row[x * 3 + 1:(x + 60) * 3:3] for row in rows] for x in (0, 172)]

        def contrast(label):
            return max(max(row) - min(row) for row in label)

        def same(labels):
            # Permit one level of GPU rounding as for the navigation labels.
            battery, plugged = labels
            return all(abs(a - b) <= 1 for a, b in zip(b"".join(battery), b"".join(plugged), strict=True))

        def unavailable(_):
            # The warning pushes the timers down: both columns stay, disabled,
            # with their last values.
            labels = timer_labels(287)
            return all(50 < contrast(label) < 140 for label in labels) and not same(labels)

        state = {
            "revision": "start", "valid": True, "online": True, "desktop": False, "laptop": True,
            "source": 1, "adopted": True, "guard": True, "eligible": True, "inhibition": True,
            "canSuspend": True, "screen-off-battery": 5, "screen-off-ac": 10, "suspend-battery": 15,
            "suspend-ac": 0, "lock-on-idle": True,
        }
        publish(state)
        # A single step from the displayed value proves the choice opened
        # on the correct entry. Never (0) comes last, just after 300 min.
        changes = (
            ("screen-off-battery", 290, 214, "Down", 10),
            ("screen-off-ac", 120, 214, "Down", 15),
            ("suspend-battery", 290, 306, "Down", 20),
            ("suspend-ac", 120, 306, "Up", 300),
            ("lock-on-idle", 60, 377, None, 0),
        )
        for edit, (key, dx, dy, arrow, value) in enumerate(changes, start=1):
            self.vela.wait_for(lambda _: all(contrast(label) > 150 for label in timer_labels(214)),
                               what=f"enabled timers before editing {key}")
            keys = ("key", arrow, "key", "Return") if arrow else ()
            self.vela.input("move", right - dx, top + dy, "sleep", 50, "click", "sleep", 180,
                            *keys, "move", 20, 20)
            self.assertEqual(json.loads(requests.readline()),
                             {"key": key, "value": value, "revision": state["revision"], "id": edit})
            if edit == 1:
                # The requested 10 min must already match the other column,
                # still usable, even if an old snapshot intervenes.
                publish(state)

                def requested(_):
                    labels = timer_labels(214)
                    return all(contrast(label) > 150 for label in labels) and same(labels)

                self.vela.wait_for(requested, what="both timers showing 10 min")
            if key == "lock-on-idle":
                # A stale acknowledgement must not complete the current
                # request. Its timeout should close the old connection.
                publish({"id": edit - 1, "ok": True})
                self.assertEqual(requests.readline(), b"")
                self.vela.wait_for(unavailable, what="disabled timers with their last values after a lost edit")
                self.enterContext(server.accept()[0])  # Settings retries on a new socket.
                break
            state.update({key: value, "revision": str(edit)})
            publish(state)
            publish({"id": edit, "ok": True})

    def test_the_laptop_defaults_can_be_declined(self):
        server = self.enterContext(socket.socket(socket.AF_UNIX))
        server.bind(self.vela.socket_path + ".power")
        server.listen()
        server.settimeout(5 * TIME_SCALE)
        env = dict(self.vela.client_env, QT_QPA_PLATFORM="wayland", QT_WAYLAND_RECONNECT="0")
        window = self.vela.open_window(command=[SETTINGS, "--page", "power"], env=env, timeout=15)
        w = self.vela.state().window(window)
        right, top = round(w["x"] + w["w"]), round(w["y"])
        peer = self.enterContext(server.accept()[0])
        peer.settimeout(5 * TIME_SCALE)
        requests = self.enterContext(peer.makefile("rb"))
        state = {
            "revision": "start", "valid": True, "online": True, "desktop": False, "laptop": True, "source": 1,
            "adopted": False, "offered": True, "guard": True, "eligible": True, "inhibition": True, "canSuspend": True,
            "screen-off-battery": 10, "screen-off-ac": 10, "suspend-battery": 0, "suspend-ac": 0, "lock-on-idle": True,
            "newBatteryScreen": 5, "newAcScreen": 10, "newBatterySleep": 15, "newAcSleep": 30,
        }

        def rows():
            path = os.path.join(self.vela.directory, "offer.png")
            self.vela.screenshot(path, region=(right - 400, top + 150, 360, 80))
            return Image.read(path).rows

        before = rows()
        peer.sendall(json.dumps(state).encode() + b"\n")
        self.vela.wait_for(lambda _: rows() != before, what="the offer")
        offer = self.vela.wait_for(lambda _: (first := rows()) == rows() and first, what="the offer to settle")
        # "No thanks" is left of "Use laptop defaults".
        self.vela.input("move", right - 230, top + 197, "sleep", 50, "click", "move", 20, 20)
        self.assertEqual(json.loads(requests.readline()), {"key": "decline", "value": 1, "revision": "start", "id": 1})
        self.vela.wait_for(lambda _: rows() != offer, what="the offer gone")

    def labels(self, w, scale):
        # Inside the first four navigation rows, excluding the icons,
        # account and title bar. Round the window origin as Vela does,
        # then add the same local offset wherever the window opened.
        x = math.floor(w["x"] * scale + 0.5) + round(48 * scale)
        y = math.floor(w["y"] * scale + 0.5) + round(178 * scale)
        path = os.path.join(self.vela.directory, "labels.png")
        self.vela.screenshot(path, region=(x, y, round(200 * scale), round(144 * scale)))
        return Image.read(path).rows

    def reference(self, window, scale):
        previous = None

        def ready(state):
            nonlocal previous
            rows = self.labels(state.window(window), scale)
            stable = rows == previous
            previous = rows
            # A blank or not-yet-painted reference must never pass. Look
            # for ink against the background in each row of the list.
            height = len(rows) // 4
            return stable and all(
                sum(max(line[1::3]) - min(line[1::3]) > 80 for line in rows[y:y + height]) >= 5
                for y in range(0, len(rows), height))

        self.vela.wait_for(ready, what=f"four stable Settings labels at {scale}")
        return previous

    def check_labels(self, window, scale, expected, frame):
        differences = Counter()

        def matches(state):
            nonlocal differences
            w = state.window(window)
            self.assertEqual((w["x"], w["y"], w["w"], w["h"]), frame, "Settings moved or resized")
            rows = self.labels(w, scale)
            differences = Counter(abs(a - b) for row, ref in zip(rows, expected, strict=True) if row != ref
                                  for a, b in zip(row, ref, strict=True) if a != b)
            return max(differences, default=0) <= 1

        # A scale change can briefly show the previous buffer stretched.
        # Allow one level of rounding per RGB channel.
        try:
            self.vela.wait_for(matches, what=f"Settings text matching a fresh window at {scale}")
        except harness.TimeoutError as error:
            self.fail(f"{error}\nSettings frame {frame} at {scale}, maximum RGB difference "
                      f"{max(differences, default=0)}/255, channel counts by difference: {dict(differences)}")

    def test_labels_survive_live_scale_changes(self):
        # Randomized Qt hashing can change glyph rasterization across
        # processes, even for two fresh windows at the same scale.
        env = dict(self.vela.client_env, QT_QPA_PLATFORM="wayland", QT_WAYLAND_RECONNECT="0", QT_HASH_SEED="0")
        references = {}
        sizes = set()
        for scale in SCALES:
            self.set_scale(scale)
            window = self.vela.open_window(command=[SETTINGS], env=env, timeout=15)
            references[scale] = self.reference(window, scale)
            w = self.vela.state().window(window)
            sizes.add((w["w"], w["h"]))
            if scale != SCALES[-1]:
                # Settings is single-instance. Wait for the process to
                # exit before trying to start it at the next scale.
                self.vela.close_window(window)
                self.vela.clients[-1].wait(timeout=5 * TIME_SCALE)

        # Start with the window centered at 200% so it fits at every
        # scale. A window centered at 100% gets moved and resized at 200%,
        # which can change the pixels and trigger an unrelated redraw.
        self.assertEqual(len(sizes), 1, f"Settings reference sizes differ: {sizes}")
        frame = (w["x"], w["y"], w["w"], w["h"])
        for scale in (*SCALES, 1):
            with self.subTest(scale=scale):
                self.set_scale(scale)
                self.check_labels(window, scale, references[scale], frame)
