# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The real Qt shell's taskbar: Super+number, windows on every desktop, the
tray drawer, the taskbar on each screen edge, drags onto it.

One of the real shell's modules (RealShell in test_shell.py sets it up), so
each stays well within its CTest timeout.
"""

import os
import re
import shutil
import subprocess
import time
import sys
import unittest

from harness import BUILD, Image, TIME_SCALE, tool

import test_shell
from test_shell import SHELL

HERE = os.path.dirname(os.path.abspath(__file__))


class TaskbarIconPixels(test_shell.RealShell):
    """The actual Qt icon provider, taskbar layout and compositor (#370)."""

    def prepare_shell(self):
        # Each square covers whole pixels at all tested scales. A second
        # filtering pass mixes red and green at the joins on either axis.
        theme = os.path.join(self.vela.env["XDG_DATA_HOME"], "icons", "stripes")
        os.makedirs(os.path.join(theme, "scalable"))
        with open(os.path.join(theme, "index.theme"), "w") as index:
            index.write("[Icon Theme]\nName=stripes\nInherits=breeze-dark\nDirectories=scalable\n"
                        "[scalable]\nSize=16\nType=Scalable\nMinSize=16\nMaxSize=32\n")
        with open(os.path.join(theme, "scalable", "network-offline.svg"), "w") as icon:
            icon.write('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16">'
                       '<rect width="16" height="16" fill="#f00"/>'
                       '<path fill="#0f0" d="M4 0h4v4H4zM12 0h4v4h-4zM0 4h4v4H0zM8 4h4v4H8z'
                       'M4 8h4v4H4zM12 8h4v4h-4zM0 12h4v4H0zM8 12h4v4H8z"/></svg>')
        shutil.copyfile(icon.name, os.path.join(theme, "scalable", "search.svg"))
        with open(os.path.join(self.vela.env["XDG_CONFIG_HOME"], "kdeglobals"), "w") as config:
            config.write("[Icons]\nTheme=stripes\n")

    def test_icon_pixels_survive_scale_changes(self):
        for scale in (1, 1.25, 1.5, 1.75, 2, 1):
            with self.subTest(scale=scale):
                self.vela.randr("--output", "HEADLESS-1", "--scale", scale)
                side = round(16 * scale)
                # The shell must finish relaying out the bar before opening
                # a popup anchored to it. During the change the compositor
                # can still be showing the previous buffer stretched.
                self.wait_for_icon("network", side, (1520, 1000, 400, 80))
                with self.input_session() as send:
                    send("key", "super+x")
                    self.vela.wait_for(lambda s: self.mapped(s, "vela-context-menu"), what="Win+X menu")
                    try:
                        self.wait_for_icon("search", side, (0, 680, 1480, 300))
                    finally:
                        send("key", "Escape")
                        self.vela.wait_for(lambda s: not self.mapped(s, "vela-context-menu"), what="menu dismissed")

    def wait_for_icon(self, name, side, region):
        path = os.path.join(self.vela.directory, name + ".png")

        def ready(_):
            self.vela.screenshot(path, region=region)
            image = Image.read(path)
            # Locate the first red square independent of font and menu height.
            for top, row in enumerate(image.rows[:image.height - side + 1]):
                start = row.find(b"\xff\x00\x00" * 4)
                if start >= 0 and start // 3 + side <= image.width:
                    return self.checkerboard(image, start // 3, top, side)
            return False

        self.vela.wait_for(ready, read_state=False, what=f"unfiltered {side}px {name} icon")

    @staticmethod
    def checkerboard(image, left, top, side):
        cell = side // 4
        for y in range(side):
            for x in range(side):
                red, green, _ = image.at(left + x, top + y)
                light = (x // cell + y // cell) % 2
                if (green - red if light else red - green) < 248:
                    return False
        return True


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class WindowIcon(test_shell.RealShell):
    """Window icons and their precedence over application icons (#446)."""

    shell_settings = "[taskbar]\npinned=\nalignment=left\n"
    MAGENTA = (255, 0, 255)
    CYAN = (0, 255, 255)
    GREEN = (0, 255, 0)

    def prepare_shell(self):
        # Only the compositor's SVG loader is optional. Qt still draws the theme.
        with open(os.path.join(BUILD, "CMakeCache.txt"), errors="replace") as cache:
            self.has_rsvg = "RSVG_FOUND:INTERNAL=1" in cache.read().splitlines()
        data = self.vela.env["XDG_DATA_HOME"]
        applications = os.path.join(data, "applications")
        os.makedirs(applications)
        theme = os.path.join(data, "icons", "hicolor")
        os.makedirs(os.path.join(theme, "scalable", "apps"))
        with open(os.path.join(theme, "index.theme"), "w") as index:
            index.write("[Icon Theme]\nName=Hicolor\nDirectories=scalable/apps\n\n"
                        "[scalable/apps]\nSize=32\nType=Scalable\n")
        with open(os.path.join(theme, "scalable", "apps", "vela-test-green.svg"), "w") as svg:
            svg.write('<svg xmlns="http://www.w3.org/2000/svg" width="32" height="32">'
                      '<rect width="32" height="32" fill="#0f0"/></svg>')
        shutil.copyfile(svg.name, os.path.join(theme, "scalable", "apps", "steam_icon_424243.svg"))
        with open(os.path.join(applications, "vela-game.desktop"), "w") as entry:
            entry.write("[Desktop Entry]\nType=Application\nName=Game\nExec=true\n"
                        "Icon=vela-test-green\n")

    def wait_icons(self, window, expected, without_svg=None):
        title_icon = without_svg if expected == self.GREEN and not self.has_rsvg else expected

        def matches(pixel, color):
            return pixel not in (self.MAGENTA, self.CYAN) if color is None else pixel == color

        def shown(state):
            w = state.window(window)
            bar = self.layer(state, "vela-taskbar")
            image = self.vela.pixels()
            # Centers at scale 1. Start, Task View, then the only app.
            title = image.at(w["x"] + 20, w["y"] + 16)
            task = image.at(bar["x"] + 130, bar["y"] + 24)
            return matches(title, title_icon) and matches(task, expected)

        self.vela.wait_for(shown, what=f"title bar icon {title_icon} and taskbar icon {expected}")

    def check_changes(self, window, reset=None):
        self.wait_icons(window, self.MAGENTA)
        w = self.vela.state().window(window)
        with self.input_session() as send:
            send("move", w["x"] + 100, w["y"] + 100, "click")
            self.wait_icons(window, self.CYAN)
            send("click", "right")
            self.wait_icons(window, reset)
        self.check_desktop()

    def open_wayland(self, app_id, name=None):
        if not os.path.exists(tool("protocols/xdg-toplevel-icon-v1-client-protocol.h")):
            self.skipTest("vela-pattern built without xdg-toplevel-icon-v1")
        icon = ["--window-icon-name", name] if name else ["--window-icon"]
        return self.vela.open_focused(command=[tool("vela-pattern"), "--decorated", "--app-id", app_id, *icon])

    def test_xdg_toplevel_icon(self):
        self.check_changes(self.open_wayland("steam_app_424242"))

    def test_xdg_toplevel_icon_overrides_launcher_until_reset(self):
        self.check_changes(self.open_wayland("vela-game"), reset=self.GREEN)

    def test_icon_survives_shell_restart(self):
        window = self.open_wayland("vela-replay")
        self.wait_icons(window, self.MAGENTA)
        self.shell.terminate()
        self.shell.wait(timeout=5 * TIME_SCALE)
        self.vela.wait_for(lambda s: not self.mapped(s, "vela-taskbar"), what="old shell gone")
        self.start_shell()
        self.wait_icons(window, self.MAGENTA)
        self.check_desktop()

    def test_group_follows_window_with_icon_name_only(self):
        first = self.open_wayland("vela-group")
        self.wait_icons(first, self.MAGENTA)
        second = self.open_wayland("vela-group", "vela-test-green")
        self.wait_icons(second, self.GREEN)
        self.vela.close_window(second)
        self.wait_icons(first, self.MAGENTA)

    def open_x11(self, wm_class, *args):
        if not os.path.exists(tool("vela-x11")) or "Xwayland not available" in self.vela.log_text():
            self.skipTest("needs vela-x11 and Xwayland")
        display = self.vela.wait_for_log("Xwayland on DISPLAY=", lambda line: line.split("DISPLAY=")[1].split()[0])
        window = self.vela.open_focused(command=[tool("vela-x11"), "--window-icon", "--wm-class", wm_class, *args],
                                        env=dict(self.vela.client_env, DISPLAY=display), timeout=15)
        # The launcher may appear before the asynchronous X11 property reply.
        self.vela.wait_for(lambda _: re.search(r"vela_toplevel_icon_v1[#@]\d+\.image\(", self.vela.log_text()),
                           read_state=False, what="X11 icon delivered to the shell")
        return window

    def test_net_wm_icon(self):
        clicks = os.path.join(self.vela.directory, "icon-clicks")
        self.check_changes(self.open_x11("vela.x11", "--clicks", clicks))
        # Changing the icon on press must leave both press/release pairs visible.
        self.vela.wait_for_client_log(clicks, lambda text: len(text.splitlines()) == 4,
                                      what="two complete X11 clicks")

    def test_launcher_precedes_net_wm_icon(self):
        self.wait_icons(self.open_x11("vela-game"), self.GREEN, without_svg=self.MAGENTA)

    def test_steam_theme_icon_precedes_net_wm_icon(self):
        self.wait_icons(self.open_x11("steam_app_424243"), self.GREEN, without_svg=self.MAGENTA)


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class TaskbarShortcuts(test_shell.RealShell):
    shell_settings = "[taskbar]\npinned=\nappsOn=window\n"

    def test_taskbar_number_activates_and_cycles_app_windows(self):
        first = self.vela.open_window(app_id="taskbar-shortcuts")
        second = self.vela.open_window(app_id="taskbar-shortcuts")
        self.assertEqual(self.vela.state()["focused"], second)
        with self.input_session() as send:
            send("keydown", "super", "key", "1")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-taskbar-preview"),
                               what="the taskbar window chooser")
            send("keyup", "super")
            self.vela.wait_for(lambda s: s["focused"] == first,
                               what="the chosen taskbar window")
            send("keydown", "super", "key", "1")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-taskbar-preview"),
                               what="the reopened taskbar window chooser")
            send("key", "1", "keyup", "super")
            self.vela.wait_for(lambda s: s["focused"] == first and not self.mapped(s, "vela-taskbar-preview"),
                               what="the next taskbar result")

    def test_taskbar_number_reopens_immediately_after_super_release(self):
        first = self.vela.open_window(app_id="taskbar-reopen")
        second = self.vela.open_window(app_id="taskbar-reopen")
        preview = "vela-taskbar-preview"
        with self.input_session() as send:
            send("keydown", "super", "key", "1")
            self.vela.wait_for(lambda s: s["focusedLayer"] == preview, what="the initial chooser")
            for chosen in (first, second, first):
                # No round trip between choosing a window and reopening.
                # The stacking order distinguishes the new chooser from
                # the previous one, which can still be mapped.
                send("keyup", "super", "keydown", "super", "key", "1")
                self.vela.wait_for(lambda s: s["focusedLayer"] == preview and s.windows[0]["id"] == chosen,
                                   what=f"the chooser reopened over {chosen}")
            send("keyup", "super")
            self.vela.wait_for(lambda s: s["focused"] == second and not self.mapped(s, preview),
                               what="the last choice activated and the chooser closed")

    def test_taskbar_chooser_closes_when_the_app_immediately_regains_focus(self):
        self.vela.open_window(app_id="taskbar-refocus")
        second = self.vela.open_window(app_id="taskbar-refocus")
        preview = "vela-taskbar-preview"
        with self.input_session() as send:
            send("keydown", "super", "key", "1")
            self.vela.wait_for(lambda s: s["focusedLayer"] == preview, interval=0.001,
                               what="the chooser took keyboard focus")
            self.vela.command(f"window {second} activate")
            self.vela.wait_for(lambda s: s["focused"] == second and not self.mapped(s, preview),
                               what="the chooser closed on a real focus loss")
            send("keyup", "super")

    def test_taskbar_cycling_keeps_the_chosen_window_when_another_closes(self):
        first = self.vela.open_window(app_id="taskbar-cycle-close")
        second = self.vela.open_window(app_id="taskbar-cycle-close")
        third = self.vela.open_window(app_id="taskbar-cycle-close")
        self.vela.wait_for(lambda s: s["focused"] == third, what="the last window in front")
        with self.input_session() as send:
            # Cycling from the one in front: the first, then the second.
            send("keydown", "super", "key", "1")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-taskbar-preview"),
                               what="the taskbar window chooser")
            send("key", "1")
            time.sleep(0.3)
            # The first closes before Super is let go: the choice stays on
            # the second, not on the card that slid into its place.
            self.vela.command(f"window {first} close")
            self.vela.wait_for(lambda s: not s.has(first),
                               what="the first window closed")
            time.sleep(0.5)
            send("keyup", "super")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-taskbar-preview"),
                               what="the chooser closed")
        state = self.vela.wait_for(lambda s: s["focused"] in (second, third), what="a window chosen")
        self.assertEqual(state["focused"], second, {"first": first, "second": second, "third": third})

    def test_taskbar_number_toggles_a_single_window(self):
        window = self.vela.open_window(app_id="taskbar-toggle")
        self.vela.wait_for(lambda s: s["focused"] == window, what="the app in front")
        # In front with one window: a press minimizes it, the next brings it
        # back, as clicking its button does.
        self.vela.keys("super+1")
        self.vela.wait_for(lambda s: s.window(window)["minimized"], what="the app minimized")
        self.vela.keys("super+1")
        self.vela.wait_for(lambda s: not s.window(window)["minimized"] and s["focused"] == window,
                           what="the app back in front")

    def test_taskbar_number_uses_the_focused_windows_display(self):
        first = self.vela.open_window(app_id="taskbar-first-display")
        second = self.vela.open_window(app_id="taskbar-second-display")
        self.vela.command("test-output add 1280x800")
        state = self.vela.wait_for(
            lambda s: sum(layer["namespace"] == "vela-taskbar" and layer["mapped"] for layer in s["layers"]) == 2,
            what="both taskbars mapped")
        extra = next(output for output in state["outputs"] if output["name"] == "HEADLESS-2")
        window = state.window(second)
        x, y = window["x"] + 50, window["y"] + 50
        tx, ty = extra["x"] + extra["w"] // 2, extra["y"] + 250
        self.vela.input("move", x, y, "keydown", "super", "down", "sleep", "50",
                        "move", tx, ty, "sleep", "150", "up", "keyup", "super")
        self.vela.wait_for(lambda s: s.window(second)["output"] == "HEADLESS-2",
                           what="the second app moved to the second display")
        # A third app focused on the second display: Super+1 is that
        # display's first button, the second app, not the first display's.
        third = self.vela.open_window(app_id="taskbar-third-display")
        self.vela.wait_for(lambda s: s["focused"] == third and s.window(third)["output"] == "HEADLESS-2",
                           what="the third app focused on the second display")
        self.vela.keys("super+1")
        self.vela.wait_for(lambda s: s["focused"] == second,
                           what="the second display's first app activated")
        self.vela.command(f"window {first} activate")
        self.vela.wait_for(lambda s: s["focused"] == first, what="the first display focused")
        self.shell_command("taskbar-app 1 activate HEADLESS-2")
        self.vela.wait_for(lambda s: s["focused"] == second,
                           what="the only app on the second taskbar activated")

    def test_taskbar_number_falls_back_to_the_only_shown_window(self):
        first = self.vela.open_window(app_id="taskbar-desktops")
        self.vela.command("workspace new switch")
        second = self.vela.open_window(app_id="taskbar-desktops")
        # Another app in front: the first button has two windows, one of them
        # on this desktop, which Super+1 brings back without a chooser.
        other = self.vela.open_window(app_id="taskbar-desktops-other")
        self.vela.wait_for(lambda s: s["focused"] == other, what="the other app focused")
        self.vela.keys("super+1")
        self.vela.wait_for(lambda s: s["focused"] == second, what="the window on this desktop activated")
        for _ in range(5):
            time.sleep(0.1)
            self.assertFalse(self.mapped(self.vela.state(), "vela-taskbar-preview"))
        self.assertNotEqual(first, second)

class TaskbarAllDesktops(test_shell.RealShell):
    shell_settings = "[taskbar]\npinned=\nwindowsFrom=all\n"

    def test_taskbar_number_reaches_a_window_on_another_desktop(self):
        first = self.vela.open_window(app_id="taskbar-all-first")
        self.vela.command("workspace new switch")
        self.vela.open_window(app_id="taskbar-all-second")
        # The first app's button is still the first one: Super+1 goes back to
        # its desktop.
        self.vela.keys("super+1")
        self.vela.wait_for(lambda s: s["focused"] == first and s["workspace"] == 0,
                           what="the window on the other desktop activated")

def text_pixels(image, region, least=200):
    """The near-white pixels in (x0, y0, x1, y1): the dark theme's text."""
    x0, y0, x1, y1 = region
    return {(x, y) for y in range(y0, y1) for x in range(x0, x1) if min(image.at(x, y)) > least}


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class TaskbarTooltip(test_shell.RealShell):
    def test_it_shows_above_an_open_panel(self):
        # Quick settings, 12 from the bar, reaches where the tooltip of the
        # show-desktop strip is, 8 from it, and has the keyboard.
        region = (1920 - 120, 1080 - 48 - 32, 1920, 1080 - 48 - 8)

        def tooltip(send, least):
            send("move", 1900, 500, "sleep", 200, "move", 1916, 1060, "sleep", 100, "move", 1917, 1060)
            self.vela.wait_for(lambda s: self.mapped(s, "vela-taskbar-tooltip"), what="the tooltip")
            time.sleep(0.5 * TIME_SCALE) # faded in
            return text_pixels(self.vela.pixels(), region, least)

        with self.input_session() as send:
            alone = tooltip(send, 230)
            self.assertTrue(alone, "no text in the tooltip")
            send("move", 960, 500)
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-taskbar-tooltip"), what="the tooltip gone")
            self.open_panel(send, "super+a", "vela-quick-settings")
            # The tooltip is slightly see-through: the same text, give or take
            # what is behind it.
            self.assertLessEqual(alone, tooltip(send, 200))
            self.assertTrue(self.mapped(self.vela.state(), "vela-quick-settings"))

    def test_it_shows_above_a_notification(self):
        # On the "overlay" layer too, in the same corner. Without the keyboard
        # neither has any other reason to be in front than showing last.
        region = (1920 - 120, 1080 - 48 - 32, 1920, 1080 - 48 - 8)
        with self.input_session() as send:
            send("move", 960, 500)
            self.send_notification("Above")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-notifications"), what="the notification")
            time.sleep(0.5 * TIME_SCALE)
            before = text_pixels(self.vela.pixels(), region)
            send("move", 1916, 1060, "sleep", 100, "move", 1917, 1060)
            self.vela.wait_for(lambda s: self.mapped(s, "vela-taskbar-tooltip"), what="the tooltip")
            self.vela.wait_for(lambda _: text_pixels(self.vela.pixels(), region) - before, read_state=False,
                               what="the tooltip's text over the notification")
            self.assertTrue(self.mapped(self.vela.state(), "vela-notifications"))


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class TaskbarPreview(test_shell.RealShell):
    def test_it_shows_above_start(self):
        # Start has the keyboard, the previews of a hovered button don't.
        self.vela.open_window(app_id="taskbar-preview-front")
        preview = "vela-taskbar-preview"

        def picture(send):
            state = self.vela.state()
            bar = self.layer(state, "vela-taskbar")
            # Start, Task View, then the app: the middle of the three + 48.
            send("move", 1000, 300, "sleep", 50, "move", 1008, bar["y"] + 24, "sleep", 50, "move", 1009, bar["y"] + 24)
            state = self.vela.wait_for(lambda s: self.mapped(s, preview), what="the previews")
            box = self.layer(state, preview)
            # The window's picture: vela-pattern's reds and greens, not blurred.
            region = (box["x"] + box["w"] // 2 - 60, box["y"] + box["h"] - 80, 120, 40)

            def vivid(_):
                image = self.vela.pixels()
                x0, y0, w, h = region
                return sum(max(image.at(x, y)) > 150 for x in range(x0, x0 + w, 4) for y in range(y0, y0 + h, 4)) >= 100
            self.vela.wait_for(vivid, read_state=False, what="the picture of the window in front")
        with self.input_session() as send:
            picture(send)
            send("move", 960, 300)
            self.vela.wait_for(lambda s: not self.mapped(s, preview), what="the previews gone")
            self.open_panel(send, "super", "vela-start-menu")
            picture(send)
            self.assertTrue(self.mapped(self.vela.state(), "vela-start-menu"))


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class TaskbarOverExclusivePanels(test_shell.RealShell):
    """Task View and Snap Assist keep the keyboard until they close, and leave
    the taskbar in reach."""
    shell_settings = "[taskbar]\npinned=\n"

    def chooses(self, panel, key, how):
        """`panel`, opened by `key`, gives way to a window, not the one last
        used, chosen on the taskbar: its app's button, its picture above the
        button, or Super+1."""
        window = self.vela.open_window(app_id="taskbar-over-panels")
        self.vela.open_window(app_id="zz-last-used")
        with self.input_session() as send:
            self.open_panel(send, key, panel)
            self.vela.wait_for(lambda s: s["focusedLayer"] == panel, what=f"{panel} with the keyboard")
            if how == "number":
                send("key", "super+1")
            else:
                # In the middle of the bar, 48 each: Start, Task View, the app.
                x, y = 984, self.layer(self.vela.state(), "vela-taskbar")["y"] + 24
                send("move", 960, 20, "sleep", 50, "move", x, y, "sleep", 50, "move", x + 1, y)
                if how == "preview":
                    state = self.vela.wait_for(lambda s: self.mapped(s, "vela-taskbar-preview"), what="the previews")
                    self.assertEqual(state["focusedLayer"], panel)
                    time.sleep(0.5 * TIME_SCALE) # its entrance
                    box = self.layer(self.vela.state(), "vela-taskbar-preview")
                    send("move", box["x"] + box["w"] // 2, box["y"] + box["h"] - 60, "sleep", 100)
                send("down", "up")
            self.vela.wait_for(lambda s: not self.mapped(s, panel) and s["focused"] == window,
                               what=f"the window in place of {panel}")

    def test_a_button_over_task_view(self):
        self.chooses("vela-task-view", "super+Tab", "button")

    def test_a_preview_over_task_view(self):
        self.chooses("vela-task-view", "super+Tab", "preview")

    def test_a_number_over_task_view(self):
        self.chooses("vela-task-view", "super+Tab", "number")

    def test_a_button_over_snap_assist(self):
        self.chooses("vela-snap-assist", "super+Left", "button")

    def test_a_preview_over_snap_assist(self):
        self.chooses("vela-snap-assist", "super+Left", "preview")


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class TrayDrawer(test_shell.RealShell):
    shell_settings = "[taskbar]\npinned=\ntrayShown=vela-fake\n"

    def fake_item(self):
        item = subprocess.Popen([sys.executable, os.path.join(HERE, "fake_tray_item.py"), "vela-fake", "ff00ff"],
                                env=dict(self.vela.client_env, DBUS_SESSION_BUS_ADDRESS=self.bus.address),
                                stdout=subprocess.PIPE, stderr=self.vela.log, text=True)
        self.addCleanup(item.wait)
        self.addCleanup(item.kill)
        self.assertEqual(item.stdout.readline().strip(), "ready")

    def magenta(self, region):
        """The center of the fake icon's pixels in (x0, y0, x1, y1), or None."""
        image = self.vela.pixels()
        x0, y0, x1, y1 = region
        found = [(x, y) for y in range(y0, y1) for x in range(x0, x1, 2)
                 if image.at(x, y) == (255, 0, 255)]
        if not found:
            return None
        return (sum(x for x, _ in found) // len(found), sum(y for _, y in found) // len(found))

    def wait_magenta(self, region, what):
        """The icon's center once it stays put: the bar settles its layout
        (the tray, the clock) after the icon appears."""
        deadline = time.monotonic() + 10 * TIME_SCALE
        last = None
        while time.monotonic() < deadline:
            found = self.magenta(region)
            if found and found == last:
                return found
            last = found
            time.sleep(0.25)
        self.fail(f"timed out waiting for {what}")

    def shown_keys(self):
        path = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "Vela", "vela-shell.conf")
        with open(path) as file:
            line = next((line for line in file if line.startswith("trayShown=")), "trayShown=")
        return [key.strip() for key in line.strip()[len("trayShown="):].split(",") if key.strip()]

    # The bar's region on the 1920x1080 output, the drawer's beside it, and
    # where "off the bar" is: overridden for a bar on another edge.
    bar_region = (0, 1080 - 48, 1920, 1080)
    drawer_region = (0, 1080 - 48 - 300, 1920, 1080 - 48)
    away = (0, -120)
    into_bar = (0, 20)

    def test_an_icon_dragged_into_the_drawer_and_back(self):
        self.fake_item()
        x, y = self.wait_magenta(self.bar_region, "the chosen icon on the taskbar")
        # Use the same input devices to drag the icon out and back.
        with self.input_session() as send:
            # Off the taskbar, towards the screen: into the drawer.
            ax, ay = self.away
            send("move", x, y, "sleep", "100", "down", "move", x + ax // 6, y + ay // 6, "sleep", "50",
                 "move", x + ax, y + ay, "sleep", "100", "up")
            self.vela.wait_for(lambda s: "vela-fake" not in self.shown_keys(), what="the icon saved in the drawer")
            self.vela.wait_for(lambda s: self.magenta(self.bar_region) is None, what="the icon off the taskbar")
            # "^" took its place; the drawer opens beside it, with the icon.
            send("move", x, y, "sleep", "100", "click")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-tray-overflow"), what="the drawer")
            dx, dy = self.wait_magenta(self.drawer_region, "the icon in the drawer")
            # Back onto the taskbar: out of the drawer.
            bx, by = self.into_bar
            send("move", dx, dy, "sleep", "100", "down", "move", dx + bx, dy + by, "sleep", "50", "move", x, y,
                 "sleep", "100", "up")
            self.vela.wait_for(lambda s: self.shown_keys() == ["vela-fake"], what="the icon saved on the taskbar")
            self.wait_magenta(self.bar_region, "the icon back on the taskbar")

    # Where the tooltip of an icon in the drawer goes: from 8 past its panel,
    # which with one icon is 172x48 and 12 from the bar.
    past_drawer = (0, 1080 - 48 - 12 - 48 - 8 - 40, 1920, 1080 - 48 - 12 - 48 - 8)

    def test_the_tooltip_of_an_icon_in_the_drawer(self):
        # It rests past the drawer: not behind it, nor over its icons.
        self.fake_item()
        x, y = self.wait_magenta(self.bar_region, "the chosen icon on the taskbar")
        with self.input_session() as send:
            ax, ay = self.away
            send("move", x, y, "sleep", "100", "down", "move", x + ax // 6, y + ay // 6, "sleep", "50",
                 "move", x + ax, y + ay, "sleep", "100", "up")
            self.vela.wait_for(lambda s: self.magenta(self.bar_region) is None, what="the icon off the taskbar")
            send("move", x, y, "sleep", "100", "click")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-tray-overflow"), what="the drawer")
            dx, dy = self.wait_magenta(self.drawer_region, "the icon in the drawer")
            self.assertEqual(text_pixels(self.vela.pixels(), self.past_drawer), set())
            send("move", dx, dy, "sleep", "100", "move", dx + 1, dy)
            self.vela.wait_for(lambda s: self.mapped(s, "vela-taskbar-tooltip"), what="the tooltip")
            self.vela.wait_for(lambda _: text_pixels(self.vela.pixels(), self.past_drawer), read_state=False,
                               what="the tooltip's text past the drawer")
            self.assertTrue(self.mapped(self.vela.state(), "vela-tray-overflow"))
            # The icon still shows, under no more than the tooltip's shadow.
            time.sleep(0.5 * TIME_SCALE)
            red, green, blue = self.vela.pixels().at(dx, dy)
            self.assertTrue(min(red, blue) > 200 and green < 40, f"the icon is covered: {(red, green, blue)}")


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class TrayDrawerOnTheLeft(TrayDrawer):
    """The same with the taskbar on the left (docs/taskbar.md §11): a column
    56 wide, the drawer to its right."""
    shell_settings = "[taskbar]\npinned=\ntrayShown=vela-fake\nposition=left\n"
    bar_region = (0, 0, 56, 1080)
    drawer_region = (56, 0, 400, 1080)
    away = (120, 0)
    into_bar = (-20, 0)
    past_drawer = (56 + 12 + 172 + 8, 0, 56 + 12 + 172 + 8 + 200, 1080)

    def test_the_bar_reserves_its_edge(self):
        window = self.vela.open_window(app_id="taskbar-left")
        self.vela.command(f"window {window} maximize")
        self.vela.wait_for(lambda s: (s.window(window)["x"], s.window(window)["w"]) == (56, 1920 - 56),
                           what="a maximized window right of the bar")
        state = self.vela.state()
        bar = self.layer(state, "vela-taskbar")
        self.assertEqual((bar["x"], bar["y"], bar["w"], bar["h"]), (0, 0, 56, 1080))


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class TaskbarEdges(test_shell.RealShell):
    """The bar moved to every edge and back to the bottom is laid out as at
    first (docs/taskbar.md §11): the clock's lines still end on the right."""
    shell_settings = "[taskbar]\npinned=\nshowDate=true\n"

    def move_to(self, position):
        path = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "Vela", "vela-shell.conf")
        with open(path) as file:
            lines = [line for line in file.read().splitlines() if not line.startswith("position=")]
        lines.insert(lines.index("[taskbar]") + 1, f"position={position}")
        with open(path + ".new", "w") as file:
            file.write("\n".join(lines) + "\n")
        os.replace(path + ".new", path)
        vertical = position in ("left", "right")
        self.vela.wait_for(lambda s: (self.layer(s, "vela-taskbar") or {}).get("w") == (56 if vertical else 1920),
                           what=f"the taskbar on the {position}")
        time.sleep(0.5)

    def line_ends(self):
        """Where the time's and the date's text ends, in the clock's corner."""
        image = self.vela.pixels()
        ends = []
        for top, bottom in ((1080 - 40, 1080 - 26), (1080 - 22, 1080 - 6)):
            xs = [x for y in range(top, bottom) for x in range(1700, 1915)
                  if sum(image.at(x, y)) > 600]
            ends.append(max(xs) if xs else None)
        return ends

    def test_back_at_the_bottom_after_every_edge(self):
        self.vela.wait_for(lambda s: self.layer(s, "vela-taskbar"), what="the taskbar")
        time.sleep(1)
        time_end, date_end = self.line_ends()
        self.assertIsNotNone(time_end)
        self.assertLessEqual(abs(time_end - date_end), 2, "the time ends with the date at first")
        for position in ("left", "right", "top", "bottom"):
            self.move_to(position)
        time_end, date_end = self.line_ends()
        self.assertLessEqual(abs(time_end - date_end), 2, "the time still ends with the date")

    def test_only_left_click_on_the_strip_shows_the_desktop(self):
        app = self.vela.open_focused(420, 290)
        self.move_to("bottom")
        menu = "vela-context-menu"
        with self.input_session() as send:
            send("move", 1916, 1056, "sleep", 100, "click", "right")
            state = self.vela.wait_for(lambda s: self.mapped(s, menu) or s.window(app)["minimized"],
                                       what="the taskbar menu on right-click")
            self.assertFalse(state.window(app)["minimized"])
            self.assertTrue(self.mapped(state, menu))
            send("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, menu), what="the menu closed")
            send("click", "middle", "sleep", 300)
            self.assertFalse(self.vela.state().window(app)["minimized"])
            send("click", "left")
            self.vela.wait_for(lambda s: s.window(app)["minimized"], what="the desktop on left-click")
        self.check_desktop()

    def test_hold_counts_the_time_spent_waiting_at_the_edge(self):
        self.vela.touch("add", "screen")
        self.vela.wait_for_log(".get_touch(")
        self.vela.open_window(app_id="taskbar-touch")
        self.vela.open_window(app_id="taskbar-touch")
        self.move_to("bottom")
        # In the bottom 16 px Vela waits 200 ms for a possible swipe. The
        # whole 600 ms, including that wait, counts towards the 500 ms hold.
        self.vela.touch("screen", "down", 0, (960 + 48) / 1920, 1070 / 1080)
        time.sleep(0.6)
        self.assertFalse(self.mapped(self.vela.state(), "vela-context-menu"))
        self.vela.touch("screen", "up", 0)
        state = self.vela.wait_for(lambda s: s["focusedLayer"] in ("vela-context-menu", "vela-taskbar-preview"),
                                   what="an action on the task group")
        self.assertEqual(state["focusedLayer"], "vela-context-menu")

    def test_cancelling_a_touch_leaves_hover_to_the_mouse(self):
        self.vela.touch("add", "screen")
        self.vela.wait_for_log(".get_touch(")
        app = self.vela.open_window(app_id="taskbar-touch")
        self.move_to("bottom")
        preview = "vela-taskbar-preview"
        tooltip = "vela-taskbar-tooltip"
        with self.input_session() as send:
            send("move", 400, 450)
            # The app button, Show desktop and the same app at the edge,
            # after the timeout for a possible swipe.
            for x, y, hover in ((1008, 1056, preview), (1916, 1056, tooltip), (1008, 1070, preview)):
                self.vela.touch("screen", "down", 0, x / 1920, y / 1080)
                time.sleep(0.28 * TIME_SCALE)
                self.vela.touch("screen", "move", 0, (x + 2) / 1920, y / 1080)
                self.vela.touch("screen", "cancel")
                time.sleep(0.72 * TIME_SCALE)
                state = self.vela.state()
                for layer in (preview, tooltip, "vela-context-menu"):
                    self.assertFalse(self.mapped(state, layer), layer)
                self.assertEqual(state["focused"], app)
                send("move", x, y)
                self.vela.wait_for(lambda s: self.mapped(s, hover), what=f"{hover} under the mouse at {x},{y}")
                send("move", 400, 450)
                self.vela.wait_for(lambda s: not self.mapped(s, hover), what=f"{hover} gone")
        self.check_desktop()

    def test_hover_resumes_inside_the_same_button_after_touching_the_desktop(self):
        self.vela.touch("add", "screen")
        self.vela.wait_for_log(".get_touch(")
        self.vela.open_window(app_id="taskbar-touch")
        self.move_to("bottom")
        with self.input_session() as send:
            # Repeat the same motion after another enter. Qt can coalesce
            # it with the last move at that exact position.
            for x, layer in ((1916, "vela-taskbar-tooltip"), (1916, "vela-taskbar-tooltip"),
                             (1008, "vela-taskbar-preview")):
                send("move", x, 1056)
                self.vela.wait_for(lambda s: self.mapped(s, layer), what=f"initial {layer}")
                # Touch another shell window while the pointer stays on the
                # button. Wait past both the hide and the hover delays.
                self.vela.touch("screen", "down", 0, 205 / 1920, 300 / 1080)
                self.vela.touch("screen", "cancel")
                time.sleep(0.72 * TIME_SCALE)
                self.assertFalse(self.mapped(self.vela.state(), layer), layer)
                send("move", x + 1, 1056)
                self.vela.wait_for(lambda s: self.mapped(s, layer), what=f"{layer} back without leaving the button")
                send("move", 400, 450)
                self.vela.wait_for(lambda s: not self.mapped(s, layer), what=f"{layer} gone")
        self.check_desktop()

    def test_touch_dismisses_hover_over_the_preview_card(self):
        self.vela.touch("add", "screen")
        self.vela.wait_for_log(".get_touch(")
        self.vela.open_window(app_id="taskbar-touch")
        self.move_to("bottom")
        preview = "vela-taskbar-preview"
        with self.input_session() as send:
            send("move", 1008, 1056)
            state = self.vela.wait_for(lambda s: self.mapped(s, preview), what="a hover preview")
            card = self.layer(state, preview)
            send("move", card["x"] + card["w"] // 2, card["y"] + card["h"] // 2)
            time.sleep(0.55 * TIME_SCALE)
            self.assertTrue(self.mapped(self.vela.state(), preview))
            self.vela.touch("screen", "down", 0, 205 / 1920, 300 / 1080)
            self.vela.touch("screen", "cancel")
            self.vela.wait_for(lambda s: not self.mapped(s, preview), what="the hover preview closed")
        self.check_desktop()

    def test_a_press_keeps_the_preview_until_release_or_cancel(self):
        self.vela.touch("add", "screen")
        self.vela.wait_for_log(".get_touch(")
        app = self.vela.open_window(app_id="taskbar-touch")
        self.move_to("bottom")
        preview = "vela-taskbar-preview"
        with self.input_session() as send:
            send("move", 1008, 1056, "sleep", 80, "click", "left", "move", 400, 450)
            self.vela.wait_for(lambda s: s.window(app)["minimized"], what="the test window minimized")
            for action in ("cancel", "pen", "close"):
                send("move", 1008, 1056)
                state = self.vela.wait_for(lambda s: self.mapped(s, preview), what=f"a preview for {action}")
                layer = self.layer(state, preview)
                x = layer["x"] + layer["w"] // 2
                y = layer["y"] + layer["h"] // 2
                if action == "close":
                    # Close is 18 px from the right and 16 from the top of
                    # the 208 by 152 card. Below it are 6 px and a 12 px gap.
                    x += 104 - 18
                    y = layer["y"] + layer["h"] - 12 - 6 - 152 + 16
                if action == "pen":
                    self.vela.pen("add", "pen")
                    self.vela.pen("pen", "in", x / 1920, y / 1080)
                else:
                    send("move", x, y)
                time.sleep(0.35 * TIME_SCALE)
                if action == "pen":
                    self.vela.pen("pen", "down")
                else:
                    self.vela.touch("screen", "down", 0, x / 1920, y / 1080)
                time.sleep(0.64 * TIME_SCALE)
                state = self.vela.state()
                self.assertTrue(self.mapped(state, preview), action)
                self.assertEqual(state.window(app)["minimized"], action != "close")
                if action == "pen":
                    self.vela.pen("pen", "up")
                    self.vela.pen("pen", "out")
                elif action == "cancel":
                    self.vela.touch("screen", "cancel")
                else:
                    self.vela.touch("screen", "up", 0)
                state = self.vela.wait_for(lambda s: not self.mapped(s, preview), what=f"preview closed after {action}")
                if action == "close":
                    self.vela.wait_for(lambda s: not s.windows, what="Close removed the window")
                elif action == "pen":
                    self.vela.wait_for(lambda s: s["focused"] == app, what="pen release activated the window")
                else:
                    self.assertTrue(state.window(app)["minimized"])
                send("move", 400, 450)
        self.check_desktop()

    def test_moving_the_taskbar_under_a_hidden_cursor_does_not_show_a_tip(self):
        self.vela.touch("add", "screen")
        self.vela.wait_for_log(".get_touch(")
        self.move_to("top")
        tooltip = "vela-taskbar-tooltip"
        with self.input_session() as send:
            send("move", 1916, 1056)
            self.vela.touch("screen", "down", 0, 205 / 1920, 300 / 1080)
            self.vela.touch("screen", "cancel")
            self.vela.wait_for(lambda s: s["cursorHidden"], what="the pointer hidden")
            self.move_to("bottom")
            self.vela.wait_for(lambda s: (self.layer(s, "vela-taskbar") or {}).get("y") == 1032,
                               what="the bar under the stationary pointer")
            time.sleep(0.72 * TIME_SCALE)
            state = self.vela.state()
            self.assertTrue(state["cursorHidden"])
            self.assertFalse(self.mapped(state, tooltip))
            send("move", 1917, 1056)
            self.vela.wait_for(lambda s: self.mapped(s, tooltip), what="the tip after a real move")
        self.check_desktop()

    def test_tapping_a_task_group_toggles_previews_on_each_edge(self):
        self.vela.touch("add", "screen")
        self.vela.wait_for_log(".get_touch(")
        first = self.vela.open_window(app_id="taskbar-touch")
        second = self.vela.open_window(app_id="taskbar-touch")
        preview = "vela-taskbar-preview"
        for position in ("bottom", "left", "right", "top"):
            with self.subTest(position=position):
                self.move_to(position)
                bar = self.layer(self.vela.state(), "vela-taskbar")
                vertical = position in ("left", "right")
                # Start, Task View, group. The middle of the third button.
                x = (bar["x"] + bar["w"] // 2 + (0 if vertical else 48)) / 1920
                y = (bar["y"] + bar["h"] // 2 + (44 if vertical else 0)) / 1080
                self.vela.touch("screen", "down", 0, x, y)
                self.vela.touch("screen", "up", 0)
                s = self.vela.wait_for(lambda s: s["focusedLayer"] == preview, what="a latched group preview")
                self.assertEqual(self.layer(s, preview)["output"], bar["output"])
                time.sleep(0.65)
                self.assertTrue(self.mapped(self.vela.state(), preview))
                self.vela.touch("screen", "down", 0, x, y)
                self.vela.touch("screen", "up", 0)
                self.vela.wait_for(lambda s: not self.mapped(s, preview), what="the second tap closes previews")
                self.assertIn(self.vela.state()["focused"], (first, second))
        self.check_desktop()


class TaskbarDrag(test_shell.RealShell):
    shell_settings = "[taskbar]\npinned=\nalignment=left\n"

    def prepare_shell(self):
        applications = os.path.join(self.vela.env["XDG_DATA_HOME"], "applications")
        os.makedirs(applications)
        with open(os.path.join(applications, "vela-test-taskbar.desktop"), "w") as file:
            file.write("[Desktop Entry]\nType=Application\nName=TaskbarDragFixture\n"
                       f"Exec={tool('vela-pattern')} --app-id vela-test-taskbar 400 300\n"
                       "Icon=application-x-executable\n")

    def test_taskbar_drag_raises_a_window_and_rejects_the_file_drop(self):
        source = os.path.join(self.vela.directory, "Desktop", "drag-source.txt")
        with open(source, "w") as file:
            file.write("Keep this file on the desktop.")
        target = self.vela.open_window(app_id="taskbar-drop-target")
        other = self.vela.open_window(app_id="taskbar-drop-other")
        self.assertEqual(self.vela.state().windows[0]["id"], other)
        self.vela.wait_still(target)
        # The recycle bin is the first desktop cell; the file is the second.
        taskbar = self.layer(self.vela.state(), "vela-taskbar")
        mark = len(self.vela.log_text())
        with self.input_session() as send:
            send("move", 45, 127, "down", "sleep", "100", "move", 74, 134, "sleep", "200",
                 "move", taskbar["x"] + 120, taskbar["y"] + 24)
            # The Wayland drag keeps the keyboard grab. Test stacking while
            # the button is held, so releasing it cannot explain the raise.
            self.vela.wait_for(lambda s: s.windows[0]["id"] == target,
                               what="the dragged file raises its hovered app")
            send("up")
        self.vela.wait_for(lambda _: re.search(r"wl_data_source#\d+\.destroy", self.vela.log_text()[mark:]),
                           read_state=False, what="the source drag ended")
        self.assertNotRegex(self.vela.log_text()[mark:], r"wl_data_offer#\d+\.finish")
        self.assertTrue(os.path.isfile(source))

    def test_taskbar_drop_on_a_preview_card_raises_nothing(self):
        source = os.path.join(self.vela.directory, "Desktop", "drag-card.txt")
        with open(source, "w") as file:
            file.write("Dropped on a preview card.")
        first = self.vela.open_window(app_id="taskbar-drop-cards")
        second = self.vela.open_window(app_id="taskbar-drop-cards")
        other = self.vela.open_window(app_id="taskbar-drop-cards-other")
        self.assertEqual(self.vela.state().windows[0]["id"], other)
        self.vela.wait_still(second)
        taskbar = self.layer(self.vela.state(), "vela-taskbar")
        with self.input_session() as send:
            # A second move on the button: the drag may start after the first.
            send("move", 45, 127, "down", "sleep", "100", "move", 74, 134, "sleep", "200",
                 "move", taskbar["x"] + 120, taskbar["y"] + 24, "sleep", "200",
                 "move", taskbar["x"] + 122, taskbar["y"] + 24)
            state = self.vela.wait_for(lambda s: self.mapped(s, "vela-taskbar-preview"),
                                       what="the previews of the hovered app")
            preview = self.layer(state, "vela-taskbar-preview")
            # On a card, let go before its raise (600 ms): the drop is
            # refused, the previews close, and no window comes up after.
            send("move", preview["x"] + preview["w"] // 2 - 110, preview["y"] + preview["h"] // 2, "sleep", "200", "up")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-taskbar-preview"), what="the previews closed")
        for _ in range(10):
            time.sleep(0.1)
            self.assertEqual(self.vela.state().windows[0]["id"], other)
        self.assertTrue(os.path.isfile(source))
        self.assertNotEqual(first, second)

    def test_taskbar_drag_pins_a_start_tile(self):
        with self.input_session() as send:
            send("key", "super")
            state = self.vela.wait_for(lambda s: s["focusedLayer"] == "vela-start-menu",
                                       what="focused Start menu")
            start = self.layer(state, "vela-start-menu")
            taskbar = self.layer(state, "vela-taskbar")
            x, y = start["x"] + 86, start["y"] + 165
            send("type", "TaskbarDragFixture", "sleep", "400",
                 "move", x, y, "down", "sleep", "100",
                 "move", x + 30, y + 10, "sleep", "200",
                 "move", taskbar["x"] + 160, taskbar["y"] + 24, "sleep", "300", "up")
            path = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "Vela", "vela-shell.conf")

            def pinned(_):
                with open(path) as file:
                    return "pinned=vela-test-taskbar.desktop" in file.read()

            self.vela.wait_for(pinned, read_state=False, what="Start tile pinned to the taskbar")
            send("key", "super+1")
            self.vela.wait_for(lambda s: any(w["app"] == "vela-test-taskbar" for w in s.windows),
                               what="the pinned launcher started through Super+1")


if __name__ == "__main__":
    unittest.main()
