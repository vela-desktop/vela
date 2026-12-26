# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The animation clock (docs/visual-coherence.md §6.2): each output's frame
shows every animation at its own predicted presentation time, and what can't
be undone waits for the wall clock. Read from the VELA_DEBUG_ANIMATION log,
with two outputs at 75 and 180 Hz, with late latching and without."""

import os
from pathlib import Path
import re
import signal
import subprocess
import time
import unittest

from harness import Image, Session, tool

FRAME = re.compile(r"animation: frame (\S+) present ([\d.]+) wall ([\d.]+)")
PROGRESS = re.compile(r"animation: (\S+) #(\d+) start ([\d.]+) duration ([\d.]+) curve ([\d.,-]+) "
                      r"x ([\d.]+) progress ([\d.]+)")
HZ = {"HEADLESS-1": 75, "HEADLESS-2": 180}
RETIRED = re.compile(r"animation: (\S+) #(\d+) retired wall ([\d.]+) end ([\d.]+)")
RADIUS = re.compile(r"animation: morph #(\d+) radius ([\d.]+)")
WINDOW_RADIUS = re.compile(r"animation: morph #(\d+) window radius ([\d.]+)")


def bezier(curve, x):
    """cubic-bezier(x1, y1, x2, y2) at x, solved by bisection."""
    x1, y1, x2, y2 = curve
    def at(p1, p2, t):
        return 3 * p1 * t * (1 - t) ** 2 + 3 * p2 * t * t * (1 - t) + t ** 3
    lo, hi = 0.0, 1.0
    for _ in range(60):
        t = (lo + hi) / 2
        if at(x1, x2, t) < x:
            lo = t
        else:
            hi = t
    return at(y1, y2, (lo + hi) / 2)


class AnimationClock(unittest.TestCase):
    def test_each_output_samples_its_own_time(self):
        for latch in ("1", "0"):
            with self.subTest(latch=latch), Session(size="1920x1080@75",
                                                    env={"VELA_DEBUG_ANIMATION": "1", "VELA_LATCH": latch}) as vela:
                vela.command("test-output add 1920x1080@180")
                vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two outputs")
                retired = 0

                def settle(what):
                    nonlocal retired
                    retired += 1
                    vela.wait_for(lambda _: vela.log_text().count(" retired wall ") >= retired, read_state=False,
                                  what=f"{what} retired")

                window = vela.open_window()
                settle("open")
                vela.command(f"window {window} minimize")
                settle("minimize")
                vela.command(f"window {window} restore")
                settle("restore")
                vela.command("workspace new switch")
                settle("the switch to the new desktop")
                vela.command("workspace switch 0")
                settle("the switch back")
                vela.command(f"window {window} close")
                settle("close")

                # Nothing animates: one second later, nothing is presented.
                time.sleep(1.0)
                before = [o["frames"] for o in vela.state()["outputs"]]
                time.sleep(1.0)
                self.assertEqual([o["frames"] for o in vela.state()["outputs"]], before, "frames while idle")
                self.check_log(vela.log_text())

    def check_log(self, log):
        output = present = None
        last = {} # (output, serial) -> progress
        sampled = {} # serial -> outputs that drew it
        frames = {} # (serial, output) -> how many frames showed it
        timeline = {} # (serial, output) -> predicted presentation time, progress
        durations = {}
        names = {}
        retirements = {}
        for line in log.splitlines():
            if m := FRAME.search(line):
                output, present = m[1], float(m[2])
            elif m := PROGRESS.search(line):
                name, serial = m[1], int(m[2])
                start, duration, x, progress = float(m[3]), float(m[4]), float(m[6]), float(m[7])
                curve = [float(v) for v in m[5].split(",")]
                where = f"{name} #{serial} on {output} at {present}"
                # The state at this output's own time, not another's.
                self.assertAlmostEqual(x, min(1.0, max(0.0, (present - start) / duration)), delta=1e-6, msg=where)
                self.assertAlmostEqual(progress, bezier(curve, x), delta=1e-5, msg=where)
                self.assertGreaterEqual(progress, last.get((output, serial), 0.0), where)
                last[(output, serial)] = progress
                sampled.setdefault(serial, set()).add(output)
                frames[(serial, output)] = frames.get((serial, output), 0) + 1
                timeline.setdefault((serial, output), []).append((present, x))
                durations[serial] = duration
                names[serial] = name
            elif m := RETIRED.search(line):
                serial, wall, end = int(m[2]), float(m[3]), float(m[4])
                self.assertGreaterEqual(wall, end, f"{m[1]} #{serial} retired before its end")
                self.assertNotIn(serial, retirements, f"{m[1]} #{serial} retired twice")
                retirements[serial] = wall
        self.assertEqual({names[s] for s in sampled}, {"open", "minimize", "restore", "desktop", "close"})
        for serial, outputs in sampled.items():
            self.assertIn(serial, retirements, f"{names[serial]} #{serial} never retired")
            self.assertEqual(outputs, {"HEADLESS-1", "HEADLESS-2"}, f"{names[serial]} #{serial}")
        # One frame per vblank, also on an output with nothing to draw (until
        # the wall clock passes the end: a few more).
        for (serial, output), count in frames.items():
            limit = durations[serial] * HZ[output] / 1000 + 4
            if count > limit:
                # Keep the original strict bound. Capture whether the extra
                # samples came from duplicate predicted timestamps, too many
                # scheduled vblanks, or frames after the animation's end.
                samples = timeline[(serial, output)]
                timestamps = [t for t, _ in samples]
                repeat = sum(a == b for a, b in zip(timestamps, timestamps[1:]))
                intervals = [(b - a) for a, b in zip(timestamps, timestamps[1:])]
                self.fail(
                    f"{names[serial]} #{serial} on {output}: {count} frames > {limit}; "
                    f"duration={durations[serial]}ms; repeat={repeat}; "
                    f"present range={timestamps[0]:.6f}..{timestamps[-1]:.6f}ms; "
                    f"interval min/max={min(intervals, default=0):.4f}/"
                    f"{max(intervals, default=0):.4f}ms; "
                    f"sample first/last={samples[:3]}/{samples[-3:]}")


class Durations(unittest.TestCase):
    """docs/visual-coherence.md §6.4: every window animation lasts one of the
    four durations of motion.h (the ones Theme.qml shares), times Settings'
    animation-duration (100: Vela's)."""

    TOKENS = {"open": "SLOW", "close": "NORMAL", "minimize": "SLOW", "restore": "SLOW", "morph": "SLOW",
              "desktop": "LONG", "snap-preview": "FAST", "magnifier": "FAST"}

    def play(self, vela, factor=1.0):
        """Every window animation once; their logged durations."""
        # The previous run ends a drag at (700, 400). A desktop sliding
        # under that stationary point can trigger a title button hover.
        vela.input("move", 10, 10)
        mark = len(vela.log_text())
        window = vela.open_window(400, 300, decorated=True)
        vela.wait_for(lambda s: s["focused"] == window)
        pause = 0.5 * factor
        for action in ("maximize", "restore", "minimize", "restore"):
            vela.command(f"window {window} {action}")
            time.sleep(pause)
        vela.command("workspace new switch")
        time.sleep(pause)
        vela.command("workspace switch 0")
        time.sleep(pause)
        vela.command("magnifier on")
        time.sleep(pause)
        vela.command("magnifier off")
        time.sleep(pause)
        # The snap preview: the bar dragged to the left edge and held there.
        w = vela.state().window(window)
        x, y = w["x"] + 200, w["y"] + 16
        vela.input("move", x, y, "sleep", "50", "down", "sleep", "50", "move", x, y + 10, "sleep", "50",
                   "move", 0, 400, "sleep", "300", "move", 700, 400, "sleep", "50", "up")
        vela.wait_for(lambda _: "animation: snap-preview " in vela.log_text()[mark:], read_state=False,
                      what="the snap preview")
        time.sleep(pause)
        vela.command(f"window {window} close")
        vela.wait_for(lambda _: "animation: close " in vela.log_text()[mark:], read_state=False, what="close")
        time.sleep(pause)
        durations = {}
        for m in PROGRESS.finditer(vela.log_text()[mark:]):
            durations.setdefault(m[1], set()).add(float(m[4]))
        return durations

    def check(self, durations, factor):
        motion_h = (Path(__file__).resolve().parents[2] / "compositor/src/motion.h").read_text()
        scale = {m[1]: float(m[2]) for m in re.finditer(r"#define VELA_MOTION_(\w+)_MS ([\d.]+)", motion_h)}
        self.assertEqual(set(durations), set(self.TOKENS))
        for name, token in self.TOKENS.items():
            self.assertEqual(durations[name], {scale[token] * factor}, f"{name}: {token.lower()} x {factor}")

    def test_each_animation_takes_its_token(self):
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            self.check(self.play(vela), 1.0)

    def test_the_duration_setting_scales_each_one(self):
        # As Settings' slider does: vela.conf, then reload-config.
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            for percent in (200, 50):
                with self.subTest(percent=percent):
                    os.makedirs(os.path.dirname(vela.config_path()), exist_ok=True)
                    with open(vela.config_path(), "w") as conf:
                        conf.write(f"animation-duration={percent}\n")
                    vela.command("reload-config")
                    self.check(self.play(vela, percent / 100), percent / 100)


GEOMETRY = re.compile(r"animation: (\S+) #(\d+) geometry ([-\d.]+) ([-\d.]+) ([-\d.]+) ([-\d.]+) opacity ([-\d.]+)")


class AnimationEffects(unittest.TestCase):
    """docs/visual-coherence.md §6.5: with animation-effects=no nothing moves
    (each animation's logged geometry stays put, at scale 1) and what fades
    takes at most `fast`; the magnifier zooms at once and maximizing doesn't
    morph. Settings' vela.conf and reload-config switch it, nothing restarts."""

    def switch(self, vela, on):
        os.makedirs(os.path.dirname(vela.config_path()), exist_ok=True)
        with open(vela.config_path(), "w") as conf:
            conf.write(f"animation-effects={'yes' if on else 'no'}\n")
        vela.command("reload-config")

    def test_switched_off_nothing_moves(self):
        motion_h = (Path(__file__).resolve().parents[2] / "compositor/src/motion.h").read_text()
        fast, slow = (float(re.search(rf"#define VELA_MOTION_{token}_MS ([\d.]+)", motion_h)[1])
                      for token in ("FAST", "SLOW"))
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            self.switch(vela, False)
            window = vela.open_window(400, 300, decorated=True)
            vela.wait_for(lambda s: s["focused"] == window)
            for action in ("maximize", "restore", "minimize", "restore"):
                vela.command(f"window {window} {action}")
                time.sleep(0.3)
            vela.command("workspace new switch")
            time.sleep(0.3)
            vela.command("workspace switch 0")
            time.sleep(0.3)
            vela.command("magnifier on")
            time.sleep(0.3)
            vela.command("magnifier off")
            time.sleep(0.3)
            w = vela.state().window(window)
            x, y = w["x"] + 200, w["y"] + 16
            vela.input("move", x, y, "sleep", "50", "down", "sleep", "50", "move", x, y + 10, "sleep", "50",
                       "move", 0, 400, "sleep", "300", "move", 700, 400, "sleep", "50", "up")
            vela.wait_for(lambda _: "animation: snap-preview " in vela.log_text(), read_state=False,
                          what="the snap preview")
            time.sleep(0.3)
            vela.command(f"window {window} close")
            vela.wait_for(lambda _: "animation: close " in vela.log_text(), read_state=False, what="close")
            time.sleep(0.3)
            log = vela.log_text()

            durations = {}
            for m in PROGRESS.finditer(log):
                durations.setdefault(m[1], set()).add(float(m[4]))
            self.assertEqual(set(durations), {"open", "minimize", "restore", "desktop", "magnifier", "snap-preview",
                                              "close"}, "no morph")
            for name, values in durations.items():
                self.assertEqual(values, {0.0} if name == "magnifier" else {fast}, name)
            geometry = {}
            for m in GEOMETRY.finditer(log):
                geometry.setdefault((m[1], m[2]), set()).add(tuple(float(v) for v in m.group(3, 4, 5, 6)))
            self.assertTrue({name for name, _ in geometry} >= {"open", "minimize", "restore", "desktop",
                                                                "snap-preview", "close"})
            for (name, serial), places in geometry.items():
                self.assertEqual(len(places), 1, f"{name} #{serial} moved: {sorted(places)}")
                self.assertEqual(next(iter(places))[2:], (1.0, 1.0), f"{name} #{serial} scaled")

            # Back on, without restarting: a new window rises again.
            self.switch(vela, True)
            before = len(log)
            vela.open_window(400, 300)
            opened = [m for m in GEOMETRY.finditer(vela.log_text()[before:]) if m[1] == "open"]
            self.assertGreater(len({m[4] for m in opened}), 1, "the window rose")
            self.assertTrue(all(float(m[4]) == slow for m in PROGRESS.finditer(vela.log_text()[before:])
                                if m[1] == "open"))


SURFACES = re.compile(r"animation: (\S+) #\d+ geometry .* surfaces (\d+)")


class EveryTrigger(unittest.TestCase):
    """Each window animation from every way a person starts it: Vela's title
    bar (its buttons, a double click), the keyboard, dragging to an edge. Each
    one must start its animation, and a snapshot must hold the window's images
    (an empty one animates nothing visible)."""

    def expect(self, names, what, *actions):
        mark = len(self.vela.log_text())
        for action in actions:
            action()

        def started(_):
            text = self.vela.log_text()[mark:]
            return all(f"animation: {name} #" in text for name in names)
        self.vela.wait_for(started, read_state=False, what=f"{what}: {', '.join(names)}")
        time.sleep(0.5) # the animation ends
        for m in SURFACES.finditer(self.vela.log_text()[mark:]):
            self.assertGreater(int(m[2]), 0, f"{what}: the {m[1]} snapshot has none of the app's images")

    def bar(self, window):
        """The title bar's middle and buttons (46 units wide, at the right)."""
        w = self.vela.state().window(window)
        right, y = w["x"] + w["w"], w["y"] + 15
        return {"middle": (w["x"] + w["w"] // 2, y), "close": (right - 23, y),
                "maximize": (right - 69, y), "minimize": (right - 115, y)}

    def click(self, window, part, double=False):
        x, y = self.bar(window)[part]
        actions = ["move", x, y, "sleep", 300, "down", "sleep", 30, "up"]
        if double:
            actions += ["sleep", 60, "down", "sleep", 30, "up"]
        return lambda: self.vela.input(*actions, "sleep", 400) # no double click with the next one

    def drag_to(self, window, x, y):
        bx, by = self.bar(window)["middle"]
        return lambda: self.vela.input("move", bx, by, "sleep", 300, "down", "sleep", 50, "move", bx, by + 10,
                                       "sleep", 50, "move", x, y, "sleep", 300, "up", "sleep", 400)

    def keys(self, *combos):
        return lambda: self.vela.keys(*combos)

    def command(self, line):
        return lambda: self.vela.command(line)

    def test_every_trigger_animates(self):
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            self.vela = vela
            mark = len(vela.log_text())
            window = vela.open_window(500, 360, decorated=True)
            self.assertIn("animation: open #", vela.log_text()[mark:])
            vela.wait_for(lambda s: s["focused"] == window)

            self.expect(["morph"], "maximize button", self.click(window, "maximize"))
            self.expect(["morph"], "restore button", self.click(window, "maximize"))
            self.expect(["morph"], "double click on the bar", self.click(window, "middle", double=True))
            self.expect(["morph"], "double click again", self.click(window, "middle", double=True))
            self.expect(["morph"], "Win+Up", self.keys("super+Up"))
            self.expect(["morph"], "Win+Down from maximized", self.keys("super+Down"))
            self.expect(["morph"], "Win+Left", self.keys("super+Left"))
            self.expect(["morph"], "Win+Down from a half", self.keys("super+Down"))
            self.expect(["morph"], "Win+Up from a quarter", self.keys("super+Up"))
            self.expect(["morph"], "Win+Right from the left half", self.keys("super+Right"))
            self.expect(["snap-preview", "morph"], "dragged to the left edge", self.drag_to(window, 0, 500))
            self.expect(["morph"], "Win+Right back", self.keys("super+Right"))
            self.expect(["snap-preview", "morph"], "dragged to the top", self.drag_to(window, 960, 0))
            self.expect(["morph"], "Win+Down", self.keys("super+Down"))
            self.expect(["minimize"], "minimize button", self.click(window, "minimize"))
            self.expect(["restore"], "restored", self.command(f"window {window} restore"))
            self.expect(["minimize"], "Win+Down from normal", self.keys("super+Down"))
            self.expect(["restore"], "restored again", self.command(f"window {window} restore"))
            self.expect(["desktop"], "Win+Ctrl+D", self.keys("super+ctrl+d"))
            self.expect(["desktop"], "Win+Ctrl+Left", self.keys("super+ctrl+Left"))
            self.expect(["magnifier"], "Win+Plus", self.keys("super+plus"))
            self.expect(["magnifier"], "Win+Esc", self.keys("super+Escape"))
            self.expect(["close"], "close button", self.click(window, "close"))
            other = vela.open_window(500, 360, decorated=True)
            vela.wait_for(lambda s: s["focused"] == other)
            self.expect(["close"], "Alt+F4", self.keys("alt+F4"))


OPACITY = re.compile(r"animation: (\S+) #(\d+) geometry [-\d.]+ [-\d.]+ ([\d.]+) [\d.]+ opacity ([\d.]+)")
LIVE = re.compile(r"animation: morph #(\d+) window ([-\d.]+) ([-\d.]+) ([\d.]+) ([\d.]+) opacity ([\d.]+) "
                  r"crossfade ([\d.]+)( redrawn)?")


def slow_animations(vela):
    """animation-duration=300 (Settings' slider): captures land inside them."""
    os.makedirs(os.path.dirname(vela.config_path()), exist_ok=True)
    with open(vela.config_path(), "w") as conf:
        conf.write("animation-duration=300\n")
    vela.command("reload-config")


class ExitsAreSeen(unittest.TestCase):
    """docs/visual-coherence.md §6.4: what goes out fades with time. With the
    curve a window was at 20% after 50 ms and gone after 70, a third of its
    animation, and seemed to vanish at once (#452)."""

    def samples(self, vela, window, action):
        """(fraction of the time, opacity, scale) for each frame."""
        mark = len(vela.log_text())
        vela.command(f"window {window} {action}")
        vela.wait_for(lambda _: re.search(rf"animation: {action} #\d+ retired", vela.log_text()[mark:]),
                      read_state=False, what=f"{action} retired")
        found, x = [], None
        for line in vela.log_text()[mark:].splitlines():
            if (m := PROGRESS.search(line)) and m[1] == action:
                x = float(m[6])
            elif (m := OPACITY.search(line)) and m[1] == action:
                found.append((x, float(m[4]), float(m[3])))
        self.assertGreater(len(found), 5, f"{action}: {found}")
        return found

    def test_windows_fade_over_the_whole_animation(self):
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            slow_animations(vela)
            window = vela.open_window(400, 300, decorated=True)
            for x, opacity, scale in self.samples(vela, window, "minimize"):
                # Opaque for most of the way, then gone as it arrives.
                expected = 1.0 if x <= 0.4 else 1.0 - (x - 0.4) / 0.6
                self.assertAlmostEqual(opacity, expected, delta=2e-3, msg=f"minimize at {x}")
                if opacity < 0.9:
                    self.assertLess(scale, 0.5, "it fades only near its button")
            vela.command(f"window {window} restore")
            time.sleep(1.2)
            for x, opacity, _ in self.samples(vela, window, "close"):
                self.assertAlmostEqual(opacity, 1.0 - x, delta=2e-3, msg=f"close at {x}")


class MorphIsOneWindow(unittest.TestCase):
    """docs/visual-coherence.md §6.3: maximizing and back, the window and its
    old image are drawn in the same place. The window used to appear in its
    new frame while the image was still growing towards it (#452)."""

    def live(self, vela, mark):
        return [(int(m[1]), tuple(float(v) for v in m.group(2, 3, 4, 5)), float(m[6]), float(m[7]), bool(m[8]))
                for m in LIVE.finditer(vela.log_text()[mark:])]

    def edges(self, image):
        """Where the window begins on a black desktop, and its bar's color."""
        x, y = image.width // 2, image.height // 2
        left = next(i for i in range(image.width) if image.at(i, y) != (0, 0, 0))
        top = next(i for i in range(image.height) if image.at(x, i) != (0, 0, 0))
        return left, top, image.at(x, top + 6)

    def test_one_edge_all_the_way(self):
        for scale in (1.0, 1.25, 1.5):
            with self.subTest(scale=scale), Session(scale=scale) as vela:
                slow_animations(vela)
                window = vela.open_window(800, 400, decorated=True)
                left, top, bar = self.edges(vela.pixels())
                for action in ("maximize", "restore"):
                    vela.command(f"window {window} {action}")
                    paths = [os.path.join(vela.directory, f"{action}-{i}.png") for i in range(8)]
                    for path in paths:
                        vela.screenshot(path)
                    time.sleep(1.0)
                    halfway = 0
                    for path in paths:
                        x, y, color = self.edges(Image.read(path))
                        where = f"{action}: edges at {x}, {y} of {left}, {top}"
                        # Both edges as far along, and the bar as solid as at rest.
                        self.assertAlmostEqual(x / left, y / top, delta=2 / min(left, top) + 0.005, msg=where)
                        self.assertLessEqual(max(abs(a - b) for a, b in zip(color, bar)), 3, f"{where}: {color}")
                        halfway += 0.1 < x / left < 0.9
                    self.assertGreater(halfway, 0, f"{action}: no capture landed halfway")

    def test_it_ends_in_the_windows_frame(self):
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            slow_animations(vela)
            window = vela.open_window(800, 400, decorated=True)
            for action in ("maximize", "restore"):
                mark = len(vela.log_text())
                vela.command(f"window {window} {action}")
                vela.wait_for(lambda _: WINDOW_RADIUS.search(vela.log_text()[mark:]), read_state=False,
                              what=f"{action} retired")
                w = vela.state().window(window)
                live = self.live(vela, mark)
                self.assertTrue(live[-1][4], "the app has redrawn")
                self.assertEqual(live[-1][3], 1.0, "the old image is gone")
                for got, want in zip(live[-1][1], (w["x"], w["y"], w["w"], w["h"])):
                    self.assertAlmostEqual(got, want, delta=max(2.0, want * 0.01), msg=action)
                self.assertTrue(all(opacity == 1.0 for _, _, opacity, _, _ in live), "an opaque window stays opaque")

    def test_turning_back_halfway_goes_on_from_there(self):
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            slow_animations(vela)
            window = vela.open_window(800, 400, decorated=True)
            mark = len(vela.log_text())
            vela.command(f"window {window} maximize")
            time.sleep(0.15)
            vela.command(f"window {window} restore")
            vela.wait_for(lambda _: WINDOW_RADIUS.search(vela.log_text()[mark:]), read_state=False, what="retired")
            live = self.live(vela, mark)
            first = live[0][0]
            before = [box for serial, box, *_ in live if serial == first][-1]
            after = [box for serial, box, *_ in live if serial != first][0]
            self.assertGreater(before[2], 850, "it was on its way")
            for a, b in zip(before, after):
                self.assertAlmostEqual(a, b, delta=0.01, msg="the window jumped")

    def test_an_app_that_does_not_answer(self):
        """Its old image stretches, and the window is still there afterwards."""
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            slow_animations(vela)
            window = vela.open_window(800, 400, decorated=True)
            client = vela.clients[-1]
            mark = len(vela.log_text())
            os.kill(client.pid, signal.SIGSTOP)
            try:
                vela.command(f"window {window} maximize")
                vela.wait_for(lambda _: WINDOW_RADIUS.search(vela.log_text()[mark:]), read_state=False,
                              what="the morph retired")
                live = self.live(vela, mark)
                self.assertFalse(any(redrawn for *_, redrawn in live))
                self.assertGreater(live[-1][1][2], 1880, "it reached the new frame")
            finally:
                os.kill(client.pid, signal.SIGCONT)
            vela.wait_for(lambda s: s.window(window)["w"] == 1920, what="the app redrew")
            self.assertNotEqual(vela.pixels().at(960, 540), (0, 0, 0))

    def pattern(self, *options):
        return [tool("vela-pattern"), *options, "800", "400"]

    def morph(self, vela, window, action):
        """The logged frames of one morph: old image's opacity, live window."""
        mark = len(vela.log_text())
        vela.command(f"window {window} {action}")
        vela.wait_for(lambda _: WINDOW_RADIUS.search(vela.log_text()[mark:]), read_state=False, what="retired")
        images = [float(m[4]) for m in OPACITY.finditer(vela.log_text()[mark:]) if m[1] == "morph"]
        live = self.live(vela, mark)
        self.assertEqual(len(images), len(live))
        return list(zip(images, live)), vela.log_text()[mark:]

    def test_see_through_windows(self):
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            slow_animations(vela)
            # One image fades out as the other fades in: never as dark as two.
            window = vela.open_window(command=self.pattern("--see-through"))
            for image, (_, _, opacity, _, _) in self.morph(vela, window, "maximize")[0]:
                self.assertLessEqual(image + opacity, 1.011)
                self.assertGreater(opacity, 0.0, "a window not drawn gets no frame callbacks")
            # Images have no blur: with one, the window alone keeps it throughout.
            window = vela.open_window(command=self.pattern("--glass"))
            for image, (_, _, opacity, _, _) in self.morph(vela, window, "maximize")[0]:
                self.assertEqual((image, opacity), (0.0, 1.0))

    def test_an_app_with_its_own_shadow_is_not_clipped(self):
        """It has no margins while maximized: only its new image shows that it
        draws its own shadow, which Vela's corners would cut."""
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            slow_animations(vela)
            window = vela.open_window(command=self.pattern("--shadow-margins"))
            self.morph(vela, window, "maximize")
            _, log = self.morph(vela, window, "restore")
            redrawn, checked = False, 0
            for line in log.splitlines():
                if m := LIVE.search(line):
                    redrawn = bool(m[8])
                elif (m := RADIUS.search(line)) and redrawn:
                    self.assertEqual(float(m[2]), 0.0, line)
                    checked += 1
            self.assertGreater(checked, 0)

    def test_a_window_of_fixed_size_only_moves(self):
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            slow_animations(vela)
            window = vela.open_window(command=self.pattern("--fixed-size"))
            before = vela.state().window(window)
            frames, _ = self.morph(vela, window, "maximize")
            self.assertEqual({box[2:] for _, (_, box, _, _, _) in frames}, {(800.0, 400.0)})
            self.assertNotEqual(frames[0][1][1][:2], frames[-1][1][1][:2])
            self.assertEqual((before["w"], before["h"]), (800, 400))

    def steps(self, frames):
        """How far the window's width goes from one frame to the next."""
        widths = [box[2] for _, (_, box, _, _, _) in frames]
        return [b - a for a, b in zip(widths, widths[1:])]

    def test_an_app_that_keeps_its_size(self):
        """It answers and doesn't change: the window comes back to its own
        frame inside the animation, not with a jump at the end."""
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            slow_animations(vela)
            window = vela.open_window(command=self.pattern("--keep-size"))
            frames, _ = self.morph(vela, window, "maximize")
            w = vela.state().window(window)
            self.assertEqual((w["w"], w["h"]), (800, 400))
            # Loosely: the last frame sampled can be a little before the end.
            for got, want in zip(frames[-1][1][1], (w["x"], w["y"], w["w"], w["h"])):
                self.assertAlmostEqual(got, want, delta=60)

    def test_an_app_that_answers_before_it_redraws(self):
        """Its first answer still has the old size: the window keeps growing."""
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            slow_animations(vela)
            path = vela.next_client_log()
            window = vela.open_window(command=self.pattern("--late-size", "80"))
            frames, _ = self.morph(vela, window, "maximize")
            self.assertIn("answered 1920x1080 with the old size", Path(path).read_text())
            self.assertFalse(frames[0][1][4], "the old size isn't the new image")
            self.assertTrue(frames[-1][1][4], "the app has redrawn")
            self.assertGreaterEqual(min(self.steps(frames)), -0.01, "the window went back")
            self.assertAlmostEqual(frames[-1][1][1][2], 1920, delta=20)

    def test_a_drag_takes_the_window_at_once(self):
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            slow_animations(vela)
            window = vela.open_window(800, 400, decorated=True)
            vela.input("move", 700, 12)
            mark = len(vela.log_text())
            vela.command(f"window {window} maximize")
            vela.wait_for(lambda s: s.window(window)["w"] == 1920 and self.live(vela, mark), what="maximizing")
            vela.input("down", "sleep", 20, "move", 720, 40, "move", 760, 300, "sleep", 60)
            frames = len(self.live(vela, mark))
            time.sleep(1.0)
            self.assertEqual(len(self.live(vela, mark)), frames, "the morph went on under the drag")
            self.assertIsNone(WINDOW_RADIUS.search(vela.log_text()[mark:]), "it ran to its end")
            self.assertFalse(vela.state().window(window)["maximized"])
            vela.input("up")

    def test_x11_covers_the_window_until_it_redraws(self):
        """An X11 window's frame changes before its image does."""
        if not os.path.exists(tool("vela-x11")):
            self.skipTest("vela-x11 not built (needs xcb)")
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            if "Xwayland not available" in vela.log_text():
                self.skipTest("Xwayland not available")
            display = vela.wait_for_log("Xwayland on DISPLAY=", lambda line: line.split("DISPLAY=")[1].split()[0])
            slow_animations(vela)
            window = vela.open_window(command=[tool("vela-x11"), "800", "400"], timeout=15,
                                      env=dict(vela.client_env, DISPLAY=display))
            for action in ("maximize", "restore"):
                frames, _ = self.morph(vela, window, action)
                self.assertTrue(frames[-1][1][4], "the app has redrawn")
                w = vela.state().window(window)
                self.assertAlmostEqual(frames[-1][1][1][2], w["w"], delta=max(2, w["w"] * 0.01))
                for image, (_, _, _, crossfade, redrawn) in frames:
                    if not redrawn:
                        self.assertAlmostEqual(image, 0.99, delta=1e-3)
                    else:
                        self.assertAlmostEqual(image, min(0.99, 1.0 - crossfade), delta=2e-3)


class RestoreCutShort(unittest.TestCase):
    """The real window is hidden until the flight from the taskbar ends. What
    ends it early must show the window."""

    def restore(self, vela, window, cut, undo):
        slow_animations(vela)
        shown = vela.pixels().at(960, 540)
        self.assertNotEqual(shown, (0, 0, 0))
        for _ in range(4):
            mark = len(vela.log_text())
            vela.command(f"window {window} minimize")
            vela.wait_for(lambda _: re.search(r"animation: minimize #\d+ retired", vela.log_text()[mark:]),
                          read_state=False, what="minimized")
            self.assertEqual(vela.pixels().at(960, 540), (0, 0, 0))
            mark = len(vela.log_text())
            vela.command(f"window {window} restore")
            vela.wait_for(lambda _: "animation: restore #" in vela.log_text()[mark:], read_state=False,
                          what="restoring")
            cut()
            time.sleep(1.2)
            if not re.search(r"animation: restore #\d+ retired", vela.log_text()[mark:]):
                break
            undo() # too late, on a busy machine
        else:
            self.fail("the restore always ended before it could be cut short")
        self.assertNotEqual(vela.pixels().at(960, 540), (0, 0, 0), "the window stayed hidden")

    def test_keyboard_move(self):
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            window = vela.open_window(800, 400, decorated=True)
            self.restore(vela, window, lambda: vela.command(f"window {window} move"),
                         lambda: vela.keys("Escape"))

    def test_fullscreen(self):
        if not os.path.exists(tool("vela-x11")):
            self.skipTest("vela-x11 not built (needs xcb)")
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            if "Xwayland not available" in vela.log_text():
                self.skipTest("Xwayland not available")
            display = vela.wait_for_log("Xwayland on DISPLAY=", lambda line: line.split("DISPLAY=")[1].split()[0])
            env = dict(vela.client_env, DISPLAY=display)
            id_file = os.path.join(vela.directory, "xid")
            window = vela.open_window(command=[tool("vela-x11"), "--id-file", id_file, "800", "400"],
                                      timeout=15, env=env)
            xid = Path(id_file).read_text().strip()


            def fullscreen(state):
                subprocess.run([tool("vela-x11"), "--fullscreen", xid, state], env=env, check=True, timeout=10)
                vela.wait_for(lambda s: s.window(window)["fullscreen"] == (state == "on"), what=f"fullscreen {state}")
            self.restore(vela, window, lambda: fullscreen("on"), lambda: fullscreen("off"))
            self.assertTrue(vela.state().window(window)["fullscreen"])


class MorphCorners(unittest.TestCase):
    """docs/visual-coherence.md §6.3: maximizing, the window's corners go away
    while it morphs into the new frame; restoring, they come back. They never
    grow with the snapshot."""

    def test_corners_follow_the_morph(self):
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            window = vela.open_window()
            for action, first, last in (("maximize", 8.0, 0.0), ("restore", 0.0, 8.0)):
                mark = len(vela.log_text())
                vela.command(f"window {window} {action}")
                vela.wait_for(lambda _: WINDOW_RADIUS.search(vela.log_text()[mark:]), read_state=False,
                              what=f"{action}: the real window took over from the snapshot")
                self.check_morph(vela.log_text()[mark:], action, first, last)

    def check_morph(self, log, action, first, last):
        # A late frame can retire the snapshot before it ever samples
        # progress 1. Check the destination on the live window itself.
        serial, radius = WINDOW_RADIUS.search(log).groups()
        retired = [m for m in RETIRED.finditer(log) if m[1] == "morph" and m[2] == serial]
        self.assertEqual(len(retired), 1, action)
        self.assertGreaterEqual(float(retired[0][3]), float(retired[0][4]), f"{action}: retired early")
        self.assertAlmostEqual(float(radius), last, places=3, msg=action)

        progress = [float(m[7]) for m in PROGRESS.finditer(log) if m[1] == "morph" and m[2] == serial]
        radii = [float(m[2]) for m in RADIUS.finditer(log) if m[1] == serial]
        self.assertEqual(len(radii), len(progress), action)
        self.assertTrue(any(0 < p < 1 for p in progress), f"{action}: no intermediate sample")
        self.assertAlmostEqual(radii[0], first, places=3, msg=action)
        # Half a unit in the last logged digit for both radius and progress.
        rounding = 0.5e-3 + abs(last - first) * 0.5e-9
        for p, r in zip(progress, radii, strict=True):
            self.assertAlmostEqual(r, first + (last - first) * p, delta=rounding, msg=f"{action} at {p}")
        steps = [b - a for a, b in zip(radii, radii[1:])]
        self.assertTrue(all(step * (last - first) >= 0 for step in steps), f"{action}: {radii}")


if __name__ == "__main__":
    unittest.main()
