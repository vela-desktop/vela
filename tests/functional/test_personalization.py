# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Personalization's choices in vela-shell.conf, as the real Qt shell
follows them live: Settings writes the file, the shell rereads it (Config).

Each test writes the keys as Settings would (an atomic replace) and checks
the pixels of the surface they change against the same surface before.
"""

import os
import resource
import shlex
import subprocess
import tempfile
import time
import unittest

from harness import BUILD, TIME_SCALE, Session
import test_shell

LOCK = os.path.join(BUILD, "lock", "vela-lock")
# A distribution whose logo is the session's own icon (test_start_icon).
OS_RELEASE = os.path.join(tempfile.mkdtemp(prefix="vela-os-release-"), "os-release")
with open(OS_RELEASE, "w") as release:
    release.write('NAME="Test Linux"\nLOGO=vela-test-logo\n')


def square(color):
    return f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 10 10"><rect width="10" height="10" fill="{color}"/></svg>'


class ShellChoices(test_shell.RealShell):
    """The real shell and what the tests below share: no tests of its own."""

    def write_shell_conf(self, text):
        """vela-shell.conf replaced as QSettings does, then the shell's
        debounce (Config) gives it time to reread it."""
        path = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "Vela", "vela-shell.conf")
        with open(path + ".new", "w") as file:
            file.write(text)
        os.replace(path + ".new", path)

    def region(self, x, y, w, h, output=0):
        """These logical pixels of the output, as rows of bytes (scale 1)."""
        image = self.vela.pixels(output=output)
        return [row[x * 3:(x + w) * 3] for row in image.rows[y:y + h]]

    def wait_region(self, box, condition, what, timeout=8):
        found = None

        def check(_):
            nonlocal found
            found = self.region(*box)
            return condition(found)
        self.vela.wait_for(check, timeout=timeout, read_state=False, what=what)
        return found

    def settled_region(self, box, still=1.0, timeout=15):
        """The region once it stops changing for `still` seconds: at startup
        the bar takes the wallpaper's tint and the tray fills in."""
        deadline = time.monotonic() + timeout * TIME_SCALE
        last, since = self.region(*box), time.monotonic()
        while time.monotonic() < deadline:
            time.sleep(0.25)
            now = self.region(*box)
            if now != last:
                last, since = now, time.monotonic()
            elif time.monotonic() - since >= still:
                return now
        self.fail(f"the region {box} never settled")

    def clock_box(self):
        """The taskbar's clock and the corner after it: the bar's right end."""
        output = self.vela.state().output
        return (output["w"] - 220, output["h"] - 48, 220, 48)

    def toggles_clock(self, key, off, on):
        """The clock's pixels with the key at `off`, then back at `on`: they
        change, and come back exactly."""
        box = self.clock_box()
        before = self.settled_region(box)
        self.write_shell_conf(f"[{key.split('/')[0]}]\n{key.split('/')[1]}={off}\n")
        self.wait_region(box, lambda r: r != before, f"the clock with {key}={off}")
        # A changed frame can still contain the old layout or tint while Qt
        # resizes the clock and its neighbours. Finish that transition before
        # replacing the configuration again.
        changed = self.settled_region(box)
        self.assertNotEqual(changed, before, f"the clock with {key}={off} did not stay changed")
        self.write_shell_conf(f"[{key.split('/')[0]}]\n{key.split('/')[1]}={on}\n")
        self.wait_region(box, lambda r: r == before, f"the clock with {key}={on} again")
        return before, changed


class Personalization(ShellChoices):
    # The clock stopped (and carets that don't blink): its pixels change
    # only with what a test chooses.
    shell_env = {"VELA_STILL": "2026-01-14T13:45:07", "VELA_OS_RELEASE": OS_RELEASE}

    def test_hiding_the_pins_moves_the_selection(self):
        # Start open, a pinned tile selected, then Settings hides the pins:
        # Enter launches the first of all apps, not the hidden pinned one.
        # Each app only touches a file of its own.
        applications = os.path.join(self.vela.env["XDG_DATA_HOME"], "applications")
        os.makedirs(applications, exist_ok=True)
        pinned = os.path.join(self.vela.directory, "launched-pinned")
        first = os.path.join(self.vela.directory, "launched-first")
        for name, title, marker in (("vela-files.desktop", "Pinned Files", pinned),
                                    ("aaaa-first.desktop", "AAAA First", first)):
            with open(os.path.join(applications, name), "w") as file:
                file.write(f"[Desktop Entry]\nType=Application\nName={title}\nExec=/usr/bin/touch {marker}\n")
        time.sleep(1.0) # the app list sees them
        # One keyboard throughout (a new one would close Start): Start, the
        # first key selects the first pinned tile; the pins go; Enter.
        process = self.background_input("key", "super", "sleep", 1500, "key", "Right", "sleep", 3000,
                                        "key", "Return")
        self.vela.wait_for(lambda s: self.layer(s, "vela-start-menu"), what="Start open")
        time.sleep(2.0) # past the Right key
        self.write_shell_conf("[start]\nshowPinned=false\n")
        process.wait(timeout=15)
        self.vela.wait_for(lambda _: os.path.exists(first) or os.path.exists(pinned), timeout=8,
                           read_state=False, what="an app launched")
        time.sleep(0.5)
        self.assertTrue(os.path.exists(first), "the first of all apps didn't launch")
        self.assertFalse(os.path.exists(pinned), "Enter launched the hidden pinned app")
        self.check_desktop()

    def test_the_clock_hides_its_date(self):
        # Without the date the time sits alone, in the middle of the bar.
        before, without = self.toggles_clock("taskbar/showDate", "false", "true")
        # The date's line is gone: under the clock's middle, in its last
        # 100 pixels (the tray's icons are before them), hardly any colors
        # are left of the text's.
        def colors(rows):
            return {row[x:x + 3] for row in rows[28:42] for x in range(120 * 3, 212 * 3, 3)}
        self.assertLess(len(colors(without)), len(colors(before)) / 3, "the date's line is still drawn")
        self.check_desktop()

    def test_the_clock_hides_the_number_of_notifications(self):
        # One notification: "1" by the clock, until Settings hides it.
        test_shell.QtShell.send_notification(self, "Counted", actions="[]", expire_timeout=1500)
        # Shown first, then gone: only then is it counted in the history.
        self.vela.wait_for(lambda s: self.layer(s, "vela-notifications"), timeout=8, what="the popup shown")
        self.vela.wait_for(lambda s: not self.mapped(s, "vela-notifications"), timeout=10, what="the popup gone")
        box = self.clock_box()
        counted = self.settled_region(box)
        self.write_shell_conf("[taskbar]\nnotificationCount=false\n")
        hidden = self.wait_region(box, lambda r: r != counted, "the clock without the number")
        # "Do not disturb"'s bell isn't a count: it shows anyway.
        self.write_shell_conf("[taskbar]\nnotificationCount=false\n[notifications]\ndoNotDisturb=true\n")
        self.wait_region(box, lambda r: r != hidden and r != counted, "the muted bell by the clock")
        self.write_shell_conf("[taskbar]\nnotificationCount=true\n")
        self.wait_region(box, lambda r: r == counted, "the number back")
        self.check_desktop()

    def test_the_notification_center_opens_after_a_notification(self):
        # Retain the real popup-to-center interaction on the GPU. The time
        # format bindings are checked directly by shell-clock-formats.
        test_shell.QtShell.send_notification(self, "Time format", actions="[]", expire_timeout=1500)
        self.vela.wait_for(lambda s: self.layer(s, "vela-notifications"), timeout=8, what="the popup shown")
        self.vela.wait_for(lambda s: not self.mapped(s, "vela-notifications"), timeout=10, what="the popup gone")

        with self.input_session() as send:
            send("key", "super+n", "sleep", 900)
            self.vela.wait_for(lambda s: self.mapped(s, "vela-notification-center"),
                               what="the center open")
            send("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-notification-center"),
                               timeout=5, what="the center closed")
        self.check_desktop()

    def taskbar_has(self, test):
        """Whether some pixel of the taskbar passes the test (r, g, b)."""
        output = self.vela.state().output
        rows = self.region(0, output["h"] - 48, output["w"], 48)
        return any(test(row[x], row[x + 1], row[x + 2]) for row in rows for x in range(0, len(row), 3))

    def test_start_icon(self):
        # Vela's sail, then a picture (red), the distribution's logo (green,
        # os-release's LOGO= found as a loose file), and the sail again.
        def red(r, g, b):
            return r > 200 and g < 40 and b < 40
        def green(r, g, b):
            return g > 200 and r < 40 and b < 40
        picture = os.path.join(self.vela.directory, "Pictures", "start.svg")
        with open(picture, "w") as file:
            file.write(square("#ff0000"))
        icons = os.path.join(self.vela.env["XDG_DATA_HOME"], "icons")
        os.makedirs(icons, exist_ok=True)
        with open(os.path.join(icons, "vela-test-logo.svg"), "w") as file:
            file.write(square("#00ff00"))
        output = self.vela.state().output
        bar = (0, output["h"] - 48, output["w"], 48)
        sail = self.settled_region(bar)
        self.assertFalse(self.taskbar_has(red) or self.taskbar_has(green), "the bar already has the colors")

        self.write_shell_conf(f"[start]\nicon=picture\niconPicture={picture}\n")
        self.vela.wait_for(lambda _: self.taskbar_has(red), timeout=8, read_state=False, what="the picture on Start")
        self.write_shell_conf(f"[start]\nicon=distribution\niconPicture={picture}\n")
        self.vela.wait_for(lambda _: self.taskbar_has(green) and not self.taskbar_has(red), timeout=8,
                           read_state=False, what="the distribution's logo on Start")
        # A picture that is gone: the sail, not an empty button.
        os.remove(picture)
        self.write_shell_conf(f"[start]\nicon=picture\niconPicture={picture}\n")
        self.wait_region(bar, lambda r: r == sail, "the sail back")
        self.check_desktop()

    def test_start_picture_follows_its_file(self):
        # The picture chosen is edited or deleted, Settings writes nothing:
        # the button shows the new image, then the sail.
        def red(r, g, b):
            return r > 200 and g < 40 and b < 40
        def blue(r, g, b):
            return b > 200 and r < 40 and g < 40
        picture = os.path.join(self.vela.directory, "Pictures", "start.svg")
        with open(picture, "w") as file:
            file.write(square("#ff0000"))
        output = self.vela.state().output
        bar = (0, output["h"] - 48, output["w"], 48)
        sail = self.settled_region(bar)
        self.write_shell_conf(f"[start]\nicon=picture\niconPicture={picture}\n")
        self.vela.wait_for(lambda _: self.taskbar_has(red), timeout=8, read_state=False, what="the picture on Start")
        with open(picture, "w") as file: # painted over in place
            file.write(square("#0000ff"))
        self.vela.wait_for(lambda _: self.taskbar_has(blue) and not self.taskbar_has(red), timeout=8,
                           read_state=False, what="the new image on Start")
        os.remove(picture)
        self.wait_region(bar, lambda r: r == sail, "the sail once the picture is gone")
        self.check_desktop()

    def test_desktop_icons_follow_settings(self):
        # A file on the desktop; Settings > Background hides, then shows it.
        # The shell read desktop/showIcons only at startup before, and the
        # desktop's own menu was the only switch.
        desktop = os.path.join(self.vela.directory, "Desktop")
        with open(os.path.join(desktop, "notes.txt"), "w") as file:
            file.write("hello\n")
        box = (0, 0, 240, 320) # the first column of icons
        self.write_shell_conf("[desktop]\nshowIcons=false\n")
        time.sleep(1.0)
        hidden = self.region(*box)
        self.write_shell_conf("[desktop]\nshowIcons=true\n")
        self.wait_region(box, lambda r: r != hidden, "the desktop icon shown")
        self.write_shell_conf("[desktop]\nshowIcons=false\n")
        self.wait_region(box, lambda r: r == hidden, "the desktop icon hidden again")
        self.check_desktop()

    def open_start(self):
        self.vela.input("key", "super")
        state = self.vela.wait_for(lambda s: self.layer(s, "vela-start-menu"), what="Start open")
        time.sleep(0.8) # its entrance over
        return self.layer(state, "vela-start-menu")

    def close_start(self):
        self.vela.input("key", "Escape")
        self.vela.wait_for(lambda s: not self.mapped(s, "vela-start-menu"), timeout=5, what="Start closed")

    def test_start_hides_its_pinned_apps(self):
        # Vela Files is pinned to Start by default: a .desktop of that name
        # in this session's data puts a tile there. With start/showPinned
        # off, Start opens on all apps: the tiles under the search differ.
        applications = os.path.join(self.vela.env["XDG_DATA_HOME"], "applications")
        os.makedirs(applications, exist_ok=True)
        with open(os.path.join(applications, "vela-files.desktop"), "w") as file:
            file.write("[Desktop Entry]\nType=Application\nName=Pinned Files\nExec=true\nIcon=system-file-manager\n")
        time.sleep(1.0) # the app list sees it

        # Keep the same panel open while Settings changes it. Reopening can
        # compare different entrance/hover frames instead of the pinned apps.
        self.vela.input("move", 0, 0)
        layer = self.open_start()
        # Between the search box (its caret blinks) and the footer.
        box = (layer["x"], layer["y"] + layer["h"] // 4, layer["w"], layer["h"] // 2)
        shown = self.settled_region(box)

        # Edge pixels can round differently when Qt redraws the same layout.
        def matches_pinned(rows):
            for actual, reference in zip(rows, shown, strict=True):
                if actual != reference and any(abs(a - b) > 2 for a, b in zip(actual, reference, strict=True)):
                    return False
            return True

        self.write_shell_conf("[start]\nshowPinned=false\n")
        self.wait_region(box, lambda r: not matches_pinned(r), "Start without its pinned apps")
        hidden = self.settled_region(box)
        self.assertFalse(matches_pinned(hidden), "Start looks the same with its pinned apps hidden")
        self.write_shell_conf("[start]\nshowPinned=true\n")
        self.wait_region(box, matches_pinned, "the pinned apps back in Start")
        self.close_start()
        self.check_desktop()


class LiveClock(ShellChoices):
    """The clock running, as in a session: no VELA_STILL."""

    def test_the_seconds_go_on(self):
        # With the seconds on, the clock changes every second by itself, not
        # only when the settings do: three different readings in 2.5 s.
        output = self.vela.state().output
        clock = (output["w"] - 110, output["h"] - 48, 100, 48) # the time, not the tray
        self.write_shell_conf("[taskbar]\nshowDate=false\n")
        self.settled_region(self.clock_box()) # the bar's tint and tray in place
        self.write_shell_conf("[taskbar]\nclockSeconds=true\nshowDate=false\n")
        time.sleep(1.0) # the shell sees it
        seen = []
        deadline = time.monotonic() + 2.5 * test_shell.TIME_SCALE
        while time.monotonic() < deadline:
            shot = self.region(*clock)
            if not seen or shot != seen[-1]:
                seen.append(shot)
            time.sleep(0.2)
        self.assertGreaterEqual(len(seen), 3, "the seconds didn't advance")
        self.check_desktop()


@unittest.skipUnless(os.path.exists(LOCK), "vela-lock not built")
class LockClock(unittest.TestCase):
    """The real lock screen's clock, in the format of the taskbar's. Nothing
    is typed: PAM is never asked."""

    def time_width(self, hours, size="1920x1080@60"):
        """How wide the lock screen's time is drawn with clock/hours=."""
        return self.lock_clock(hours, size)[0]

    def lock_clock(self, hours, size="1920x1080@60", theme=None):
        """The lock screen's time with clock/hours= (and a theme of the
        session's own): its width and the colors of its text."""
        with Session(size=size, env={"VELA_LOCK": LOCK}) as vela:
            folder = os.path.join(vela.env["XDG_CONFIG_HOME"], "Vela")
            os.makedirs(folder, exist_ok=True)
            with open(os.path.join(folder, "vela-shell.conf"), "w") as file:
                file.write(f"[clock]\nhours={hours}\n")
            if theme:
                themes = os.path.join(vela.env["XDG_CONFIG_HOME"], "vela", "themes")
                os.makedirs(themes, exist_ok=True)
                with open(os.path.join(themes, "lock-test.conf"), "w") as file:
                    file.write(theme)
                with open(vela.config_path(), "a") as conf:
                    conf.write("theme=lock-test\n")
            vela.command("lock")
            output = vela.wait_for(lambda s: s["locked"], what="locked").output

            width = 0
            colors = []
            # The time's box (lock/main.cpp): from 12% of the height, 150
            # tall (200 expressive); its text is near white over the dimmed
            # wallpaper (expressive: a light primary, bright in one channel).
            expressive = theme is not None and "controls-variant=expressive" in theme
            bottom = 180 if expressive else 130

            def text(color):
                return max(color) > 200 and sum(color) > 450 if expressive else min(color) > 200

            def drawn(_):
                nonlocal width, colors
                image = vela.pixels()
                top = int(output["h"] * 0.12)
                colors = [image.at(x, y) for x in range(image.width) for y in range(top + 20, top + bottom, 3)
                          if text(image.at(x, y))]
                columns = [x for x in range(image.width)
                           if any(text(image.at(x, y)) for y in range(top + 20, top + bottom, 3))]
                width = columns[-1] - columns[0] if columns else 0
                return width > 0
            vela.wait_for(drawn, timeout=10, read_state=False, what="the lock screen's time")
            time.sleep(0.5) # its first frames over
            drawn(None)
            return width, colors

    def test_the_lock_screen_follows_the_time_format(self):
        # "1:45 PM" is wider than "13:45" whatever the time: AM or PM after it.
        self.assertGreater(self.time_width(12), self.time_width(24) + 60)

    def test_the_lock_screen_time_fits_a_narrow_output(self):
        # 300 wide: a 12-hour time at 120 pixels (about 340 wide) would be
        # cut at both sides.
        self.assertLessEqual(self.time_width(12, size="300x700@60"), 300 * 0.9 + 2)

    def test_the_expressive_lock_screen_clock(self):
        # Vela Expressive's (controls-variant=expressive): the time larger
        # and bolder, in the accent's primary (the default blue's: a light
        # blue on the dark wallpaper, not white), still within a narrow
        # output.
        theme = "# Lock Test: expressive\nschema-version=1\ncontrols-variant=expressive\n"
        default = self.time_width(24)
        width, colors = self.lock_clock(24, theme=theme)
        self.assertGreater(width, default * 1.2, "the expressive time isn't larger")
        tinted = [c for c in colors if c[2] - c[0] > 20]
        self.assertGreater(len(tinted), len(colors) // 2, f"the time isn't in primary: {colors[:8]}")
        self.assertLessEqual(self.lock_clock(12, size="300x700@60", theme=theme)[0], 300 * 0.9 + 2)


    def test_the_lock_screen_reuses_buffers_across_typing_and_scale_change(self):
        def lock_pid(compositor_pid):
            try:
                with open(f"/proc/{compositor_pid}/task/{compositor_pid}/children") as file:
                    children = file.read().split()
            except OSError:
                return None
            for child in children:
                try:
                    with open(f"/proc/{child}/comm") as file:
                        if file.read().strip() == "vela-lock":
                            return int(child)
                except OSError:
                    continue
            return None

        def mapped_buffers(compositor_pid):
            """The inodes of vela-lock's memfd buffers, as the compositor maps
            them for each wl_shm pool: vela-lock is non-dumpable, so its own
            /proc/<pid>/maps is closed to us."""
            inodes = set()
            with open(f"/proc/{compositor_pid}/maps") as file:
                for line in file:
                    fields = line.split(maxsplit=5)
                    if len(fields) == 6 and fields[5].startswith("/memfd:vela-lock"):
                        inodes.add(int(fields[4]))
            return inodes

        def lock_scene(image, scale):
            """What vela-lock shows, from where lock/drawing.h paints it:
            ("login", the password's dot count) or ("clock", 0)."""
            lw, lh = image.width / scale, image.height / scale

            def white(x, y):
                return min(image.at(min(int(x * scale), image.width - 1), min(int(y * scale), image.height - 1))) > 200

            # The field's middle: the avatar from 30% of the height, 150 tall,
            # the name 20 below it, the field 60 below the name and 40 tall;
            # dots of 7 from 14 inside the field, 12 apart.
            middle = lh * 0.30 + 150 + 20 + 60 + 20
            dots = 0
            while dots < 32 and white(lw / 2 - 150 + 14 + 3.5 + 12 * dots, middle):
                dots += 1
            if dots:
                return ("login", dots)
            # The time, in the box from 12% of the height (lock/drawing.h).
            top = lh * 0.12
            text = sum(white(x, y) for y in range(int(top + 20), int(top + 100), 4) for x in range(0, int(lw), 2))
            return ("clock", 0) if text > 20 else ("login", 0)

        def show(expected, what):
            """Waits for vela-lock to show `expected`. Each step's sequence
            ends in a state none of its keys shows before the last one, so
            this is the frame after the last key."""
            vela.wait_for(lambda _: lock_scene(vela.pixels(), scale) == expected, read_state=False,
                          what=f"{what}: {expected}")

        def type_and_show(keys, expected):
            vela.keys(*keys)
            show(expected, f"the lock screen after {keys}")
            time.sleep(0.3 * TIME_SCALE)  # the compositor releases what it no longer shows

        # exec: the compositor runs the locker through `sh -c`, and
        # lock_pid() finds only its direct children.
        with Session(size="1280x720@60", env={"VELA_LOCK": f"exec {shlex.quote(LOCK)}"}) as vela, \
                vela.input_session() as send:
            # One virtual keyboard for the whole scene: a new vela-input per
            # keys() toggles the seat's keyboard, and keys sent while
            # vela-lock is still redrawing (the new scale's wallpaper) reach
            # the wl_keyboard it is about to release, and are lost.
            vela.input = send
            vela.command("lock")
            output = vela.wait_for(lambda s: s["locked"], what="locked").output
            scale = output["scale"]
            vela.wait_for(lambda _: lock_pid(vela.process.pid) is not None, read_state=False, what="vela-lock process")
            pid = lock_pid(vela.process.pid)
            self.assertIsNotNone(pid)

            # Core dumps must be disabled so typed passwords never land on disk:
            # RLIMIT_CORE for dumps to a file, and an empty dump filter for
            # core_pattern pipes, which ignore RLIMIT_CORE.
            self.assertEqual(resource.prlimit(pid, resource.RLIMIT_CORE), (0, 0))
            with open(f"/proc/{pid}/coredump_filter") as file:
                self.assertEqual(int(file.read(), 16), 0, "core dumps would still include memory")
            # And non-dumpable once the compositor has checked it: no dump at
            # all (thread registers included), and no /proc access to its
            # memory for other processes of the user.
            if os.geteuid() != 0:
                with self.assertRaises(PermissionError, msg="vela-lock is still dumpable"):
                    with open(f"/proc/{pid}/maps") as file:
                        file.read()
            compositor = vela.process.pid

            # Typing redraws without submitting to PAM. Every frame drawing
            # into a fresh memfd would leave nothing mapped between frames;
            # the swapchain keeps the same buffers mapped across them.
            type_and_show(["space", "a"], ("login", 1))
            first = mapped_buffers(compositor)
            self.assertTrue(first, "no buffer stays mapped between frames: each frame allocates its own")
            type_and_show(["b", "c", "BackSpace", "d", "Escape", "space", "e", "f", "g", "h"], ("login", 4))
            typed = mapped_buffers(compositor)
            self.assertTrue(first & typed, f"typing replaced every buffer: {first} then {typed}")
            self.assertLessEqual(len(typed), 3, f"buffers pile up while typing: {typed}")

            # A scale change resizes the buffers: the old ones are freed once
            # the compositor releases them, and the new ones are reused again.
            vela.randr("--output", output["name"], "--scale", "1.5")
            scale = vela.wait_for(lambda s: abs(s.output["scale"] - 1.5) < 0.01,
                                  what="scale updated while locked").output["scale"]
            # The resize frame first (the same four dots, where the new scale
            # puts them), so the next frames are typing's, not it.
            show(("login", 4), "the lock screen redrawn at the new scale")
            time.sleep(0.3 * TIME_SCALE)
            type_and_show(["a"], ("login", 5))
            scaled = mapped_buffers(compositor)
            type_and_show(["BackSpace", "b", "c"], ("login", 6))
            type_and_show(["Escape"], ("clock", 0))
            # Buffers of the old size stay mapped until the compositor
            # releases them; one that never goes still fails, by name.
            vela.wait_for(lambda _: not (typed & mapped_buffers(compositor)), read_state=False,
                          what="the old-size buffers freed after the scale change")
            scaled_typed = mapped_buffers(compositor)
            self.assertFalse(typed & scaled_typed, f"buffers of the old size stay mapped: {typed & scaled_typed}")
            self.assertTrue(scaled & scaled_typed, f"typing after the scale change replaced every buffer: "
                            f"{scaled} then {scaled_typed}")
            self.assertLessEqual(len(scaled_typed), 3, f"buffers pile up after the scale change: {scaled_typed}")

            self.assertTrue(vela.state()["locked"])
            self.assertEqual(lock_pid(vela.process.pid), pid, "vela-lock stayed alive without restarting")
            # Its descriptors are closed to us like its maps: that every
            # memfd is closed once mapped is lock-security's (openFds).

    def test_a_second_lock_screen_is_refused_and_exits(self):
        # The compositor answers a second locker with `finished` before
        # `locked`: vela-lock destroys its lock object and leaves at once
        # (exit 1), and the first lock holds.
        with Session(size="1280x720@60", env={"VELA_LOCK": LOCK}) as vela:
            vela.command("lock")
            vela.wait_for(lambda s: s["locked"], what="locked")
            second = subprocess.run([LOCK], env=vela.client_env, stdout=subprocess.DEVNULL,
                                    stderr=subprocess.PIPE, text=True, timeout=10 * TIME_SCALE)
            self.assertEqual(second.returncode, 1, second.stderr)
            self.assertIn("refused the lock", second.stderr)
            self.assertTrue(vela.state()["locked"])


if __name__ == "__main__":
    unittest.main()
