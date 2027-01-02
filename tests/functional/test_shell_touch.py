# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The real shell, on the display where the gesture started (docs/touch.md §5.7–§5.8)."""

import os
import time
import unittest

from harness import TIME_SCALE, tool
import test_decorations
import test_shell
from test_apps import FILES
from test_touch import BUTTON, add_screen, device_point


class TouchShell(test_shell.RealShell):
    def config(self, *settings):
        os.makedirs(os.path.dirname(self.vela.config_path()), exist_ok=True)
        with open(self.vela.config_path(), "a", encoding="utf-8") as file:
            file.writelines(line + "\n" for line in settings)
        self.vela.command("reload-config")

    def edge(self, x, y, transform=0):
        self.vela.touch("screen", "down", 0, *device_point(x, y, transform))
        self.vela.touch("screen", "move", 0, *device_point(0.5, 0.5, transform))
        self.vela.touch("screen", "up", 0)

    def touch_at(self, x, y, hold=0):
        output = self.vela.state().output
        self.vela.touch("screen", "down", 0, x / output["w"], y / output["h"])
        if hold:
            time.sleep(hold)
        self.vela.touch("screen", "up", 0)

    def test_hold_desktop_and_icon_and_reload_preferences(self):
        self.vela.touch("add", "screen")
        self.vela.wait_for_log(".get_touch(")
        menu = "vela-context-menu"
        with self.input_session() as send:
            send("move", 1800, 900)
            for x, y in ((600, 400), (48, 40)):  # background, Recycle Bin
                self.vela.touch("screen", "down", 0, x / 1920, y / 1080)
                time.sleep(0.65)
                self.assertFalse(self.mapped(self.vela.state(), menu))
                self.vela.touch("screen", "up", 0)
                self.vela.wait_for(lambda s: self.mapped(s, menu), what=f"menu at {x},{y}")
                time.sleep(0.2)
                self.assertTrue(self.mapped(self.vela.state(), menu))
                send("key", "Escape")
                self.vela.wait_for(lambda s: not self.mapped(s, menu), what="menu dismissed")

            self.config("touch-hold=no")
            time.sleep(0.45)
            self.touch_at(600, 400, hold=0.7)
            time.sleep(0.25)
            self.assertFalse(self.mapped(self.vela.state(), menu))
            self.config("touch-hold=yes", "touch-hold-time=950", "touch-tolerance=24")
            time.sleep(0.45)
            self.touch_at(600, 400, hold=0.7)
            time.sleep(0.25)
            self.assertFalse(self.mapped(self.vela.state(), menu))
            self.vela.touch("screen", "down", 0, 0.45, 0.4)
            time.sleep(0.3)
            self.vela.touch("screen", "move", 0, 0.46, 0.4)  # 19 logical pixels
            time.sleep(0.8)
            self.vela.touch("screen", "up", 0)
            self.vela.wait_for(lambda s: self.mapped(s, menu), what="longer hold with more tolerance")
        self.check_desktop()

    def desktop_shortcut(self):
        marker = os.path.join(self.vela.directory, "opened")
        shortcut = os.path.join(self.vela.directory, "Desktop", "touch.desktop")
        with open(shortcut, "w", encoding="utf-8") as file:
            file.write(f"[Desktop Entry]\nType=Application\nName=Touch\nExec=touch {marker}\n")
        os.chmod(shortcut, 0o700)
        return marker

    def test_select_and_open_a_desktop_shortcut_with_the_mouse(self):
        marker = self.desktop_shortcut()
        time.sleep(0.5 * TIME_SCALE)
        with self.input_session() as send:
            send("move", 48, 134, "sleep", 100, "click", "middle", "key", "Return", "sleep", 250)
            self.assertFalse(os.path.exists(marker), "middle-click selected the shortcut")
            send("click", "left", "sleep", 100, "key", "Return")
            self.vela.wait_for(lambda _: os.path.exists(marker), read_state=False, what="shortcut selected")
            os.unlink(marker)
            send("sleep", 700, "keydown", "ctrl", "click", "left", "keyup", "ctrl", "key", "Return", "sleep", 250)
            self.assertFalse(os.path.exists(marker), "Ctrl+click should deselect the shortcut")
            send("sleep", 500, "click", "left", "sleep", 90, "click", "left")
            self.vela.wait_for(lambda _: os.path.exists(marker), read_state=False, what="shortcut double-clicked")
        self.check_desktop()

    def test_double_tap_opens_a_desktop_shortcut_on_the_second_release(self):
        self.config("touch-double-tap-time=1500")
        marker = self.desktop_shortcut()
        self.vela.touch("add", "screen")
        self.vela.wait_for_log(".get_touch(")
        time.sleep(0.5 * TIME_SCALE)
        # Second icon in the first column, below the Recycle Bin.
        # Another icon, the first touch on the taskbar and a tap in a
        # different client must all interrupt a pair.
        app = self.vela.open_focused(420, 290)
        x, y, _, _ = self.vela.wait_still(app)
        # Try the other client immediately too. Qt can deliver both
        # releases after the shell has already seen that app activated.
        other = (x + 100, y + 120)
        for between in (other, (48, 40), (460, 1052), other):
            self.touch_at(48, 134)
            self.touch_at(*between)
            self.touch_at(48, 134)
            self.touch_at(520, 360)
            time.sleep(0.25)
            self.assertFalse(os.path.exists(marker), f"a tap at {between} must interrupt the pair")
        self.touch_at(48, 134)
        time.sleep(0.07)
        self.vela.touch("screen", "down", 0, 48 / 1920, 134 / 1080)
        time.sleep(0.2)
        self.assertFalse(os.path.exists(marker))
        self.vela.touch("screen", "up", 0)
        self.vela.wait_for(lambda _: os.path.exists(marker), read_state=False, what="desktop shortcut opened")
        self.check_desktop()

    @unittest.skipUnless(os.path.exists(FILES), "vela-files not built")
    def test_taskbar_tap_breaks_a_double_tap_in_files(self):
        self.config("touch-double-tap-time=1500")
        self.vela.touch("add", "screen")
        folder = os.path.join(self.vela.client_env["HOME"], "TestFiles")
        os.makedirs(os.path.join(folder, "NextFolder"))
        env = dict(self.vela.client_env, QT_QPA_PLATFORM="wayland", LC_ALL="C.UTF-8")
        with self.input_session() as send:
            window = self.vela.open_focused(command=[FILES, folder], env=env, timeout=15)
            x, y, _, _ = self.vela.wait_still(window)
            send("move", 20, 20, "sleep", 300)
            row = (x + 295, y + 216)
            self.touch_at(*row)
            self.touch_at(460, 1052)  # Empty taskbar space leaves the keyboard in Files.
            self.touch_at(*row)
            time.sleep(0.3)
            state = self.vela.state()
            self.assertEqual(state["focused"], window)
            self.assertTrue(state.window(window)["title"].startswith("TestFiles"), state.window(window)["title"])
            # The last tap starts a new pair.
            self.touch_at(*row)
            self.vela.wait_for(lambda s: s.window(window)["title"].startswith("NextFolder"),
                               what="folder opened by consecutive taps")
        self.check_desktop()

    def test_drag_a_resized_desktop_icon_and_cancel(self):
        # The file starts with the medium icon size. Enlarge it in place
        # through View > Large icons, then drag the same file with a finger.
        with open(os.path.join(self.vela.directory, "Desktop", "note.txt"), "w") as file:
            file.write("Desktop drag")
        self.vela.touch("add", "screen")
        self.vela.wait_for_log(".get_touch(")
        with self.input_session() as send:
            send("move", 300, 240)
            self.touch_at(900, 360, hold=0.65)
            self.vela.wait_for(lambda s: self.mapped(s, "vela-context-menu"), what="the desktop menu")
            send("key", "Home", "key", "Right", "sleep", 200, "key", "Home", "key", "Return")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-context-menu"), what="large icons selected")

        # A stale 48px drag image with the new 48px hotspot would end
        # at the finger. A 96px image extends on both sides.
        before = self.vela.pixels()
        self.vela.touch("screen", "down", 0, 66 / 1920, 196 / 1080)
        self.vela.touch("screen", "move", 0, 110 / 1920, 196 / 1080)
        self.vela.wait_for_log(".start_drag(")
        self.vela.touch("screen", "move", 0, 0.5, 0.5)

        def changed():
            shot = self.vela.pixels()
            return [shot.at(960, y) != before.at(960, y) for y in (510, 570)]

        self.vela.wait_for(lambda _: all(changed()), read_state=False, what="a large drag image under the finger")
        self.vela.touch("screen", "cancel")
        self.vela.wait_for(lambda _: not any(changed()), read_state=False, what="the drag image gone")
        self.check_desktop()

    def test_cancelling_a_desktop_drag_leaves_no_selection_box(self):
        self.vela.touch("add", "screen")
        self.vela.wait_for_log(".get_touch(")
        time.sleep(0.4)
        before = self.vela.pixels().at(440, 350)
        self.vela.touch("screen", "down", 0, 0.18, 0.24)
        self.vela.touch("screen", "move", 0, 0.35, 0.4)
        self.vela.wait_for(lambda _: self.vela.pixels().at(440, 350) != before, read_state=False,
                           what="a selection box")
        self.vela.touch("screen", "cancel")
        self.vela.wait_for(lambda _: self.vela.pixels().at(440, 350) == before, read_state=False,
                           what="no selection box after cancellation")
        self.assertFalse(self.mapped(self.vela.state(), "vela-context-menu"))
        self.check_desktop()

    def test_tap_each_snap_zone_with_the_pointer_elsewhere(self):
        self.config("touch-hold-time=300")
        window = self.vela.open_window(460, 310, decorated=True)
        self.vela.touch("add", "screen")
        self.vela.wait_for_log(".get_touch(")
        self.vela.input("move", 120, 110)
        panel = "vela-snap-layouts"
        # SnapLayouts.qml, in twelfths of the usable area.
        layouts = [
            [[0, 0, 6, 12], [6, 0, 12, 12]],
            [[0, 0, 8, 12], [8, 0, 12, 12]],
            [[0, 0, 4, 12], [4, 0, 8, 12], [8, 0, 12, 12]],
            [[0, 0, 6, 12], [6, 0, 12, 6], [6, 6, 12, 12]],
            [[0, 0, 6, 6], [6, 0, 12, 6], [0, 6, 6, 12], [6, 6, 12, 12]],
            [[0, 0, 3, 12], [3, 0, 9, 12], [9, 0, 12, 12]],
        ]

        def open_layouts():
            self.vela.wait_still(window)
            w = self.vela.state().window(window)
            x, y = w["x"] + w["w"] - BUTTON * 1.5, w["y"]
            self.touch_at(x, y + 16, hold=0.4)
            self.vela.wait_for(lambda s: self.mapped(s, panel), what="snap layouts opened by a hold")
            return x, y + 32

        for scale in (1, 1.25, 1.5):
            self.vela.randr("--output", "HEADLESS-1", "--scale", scale)
            time.sleep(0.3)
            open_layouts()
            time.sleep(0.75 * TIME_SCALE)  # past the 450 ms mouse leave timer
            self.assertTrue(self.mapped(self.vela.state(), panel))
            self.touch_at(120, 140)
            self.vela.wait_for(lambda s: not self.mapped(s, panel), what="a tap outside dismisses the layouts")
            for index, layout in enumerate(layouts):
                for zone in layout:
                    x, y = open_layouts()
                    time.sleep(0.24 * TIME_SCALE)
                    # The 336-wide panel centers on the maximize button.
                    left = max(8, min(1920 / scale - 344, x - 168))
                    self.touch_at(left + 16 + index % 3 * 108 + (zone[0] + zone[2]) * 88 / 24,
                                  y + 20 + index // 3 * 72 + (zone[1] + zone[3]) * 52 / 24)
                    self.vela.wait_for(lambda s: s.window(window)["snap"] == zone and not self.mapped(s, panel),
                                       what=f"tap on layout {index}, zone {zone} at scale {scale}")
                    self.vela.command(f"window {window} restore")
                    self.vela.wait_for(lambda s: not s.window(window)["snap"], what="the restored window")
        self.check_desktop()

    def panel_on(self, name, output):
        self.vela.wait_for(lambda s: self.layer(s, name) and self.layer(s, name)["output"] == output
                           and s["focusedLayer"] == name, what=f"{name} focused on {output}")

    def test_tapping_an_app_closes_panels_before_the_first_keyboard(self):
        self.config("touchscreen-edge-top=quick-settings")
        log = self.vela.next_client_log()
        window = self.vela.open_focused(command=[tool("vela-pattern"), "--log-touch", "1500", "800"])
        x, y, _, _ = self.vela.wait_still(window)
        add_screen(self.vela, log)
        self.vela.wait_for_log(".get_touch(")
        for panel, edge in (("vela-start-menu", (0.5, 1)), ("vela-quick-settings", (0.5, 0)),
                            ("vela-notification-center", (1, 0.5))):
            with self.subTest(panel=panel):
                self.edge(*edge)
                self.panel_on(panel, "HEADLESS-1")
                self.touch_at(x + 80, y + 110)
                self.vela.wait_for(lambda s: s["focused"] == window and not self.mapped(s, panel),
                                   what=f"{panel} dismissed by a tap on the window")
        # The first keyboard connected later can still dismiss a panel.
        self.edge(0.5, 1)
        self.panel_on("vela-start-menu", "HEADLESS-1")
        self.vela.input("key", "Escape")
        self.vela.wait_for(lambda s: not self.mapped(s, "vela-start-menu"), what="Start closed by Escape")
        self.check_desktop()

    def test_dismissing_the_window_menu_breaks_an_icon_double_tap(self):
        self.config("touch-double-tap-time=1500")
        test_decorations.IconCache.write_icon(self.vela, test_decorations.IconCache.MAGENTA)
        window = self.vela.open_focused(800, 440, app_id="vela.test.held", decorated=True)
        x, y, _, _ = self.vela.wait_still(window)
        self.vela.touch("add", "screen")
        self.vela.wait_for_log(".get_touch(")
        menu = "vela-context-menu"
        self.touch_at(x + 20, y + 16)
        self.vela.wait_for(lambda s: self.mapped(s, menu), what="the window menu")
        self.touch_at(x + 655, y + 300)
        self.vela.wait_for(lambda s: not self.mapped(s, menu), what="menu dismissed by an outside tap")
        self.touch_at(x + 20, y + 16)
        self.vela.wait_for(lambda s: self.mapped(s, menu), what="the menu reopened instead of closing the window")
        self.assertTrue(self.vela.state().has(window))
        self.check_desktop()

    def check_panel(self, name, key, x, y):
        self.vela.open_focused()
        self.secondary_output("normal", side="right")
        self.config("touchscreen-output=HEADLESS-2", "touchscreen-edge-top=quick-settings")
        self.vela.touch("add", "screen")
        self.vela.wait_for_log("screen mapped to HEADLESS-2")
        with self.input_session() as send:
            send("key", key)
            self.panel_on(name, "HEADLESS-1")
            self.edge(x, y)
            self.panel_on(name, "HEADLESS-2")
            self.edge(x, y)
            self.vela.wait_for(lambda s: not self.mapped(s, name), what=f"{name} closed by the same gesture")
            # Leave the window and pointer on 1. The next open still goes to 2.
            self.edge(x, y)
            self.panel_on(name, "HEADLESS-2")
            send("key", key)
            self.vela.wait_for(lambda s: not self.mapped(s, name), what=f"{name} closed with the keyboard")
            self.edge(x, y)
            self.panel_on(name, "HEADLESS-2")
            self.config("touchscreen-output=HEADLESS-1")
            self.vela.wait_for_log("screen mapped to HEADLESS-1")
            self.edge(x, y)
            self.panel_on(name, "HEADLESS-1")
            send("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, name), what=f"{name} closed with Escape")
            self.config("touchscreen-output=HEADLESS-2")
            self.edge(x, y)
            self.panel_on(name, "HEADLESS-2")
            time.sleep(0.45 * TIME_SCALE)
            self.vela.command("test-output remove HEADLESS-2")
            self.vela.wait_for(lambda s: len(s["outputs"]) == 1 and not self.mapped(s, name),
                               what=f"{name} gone with the disconnected display")
            time.sleep(0.3 * TIME_SCALE)
            self.edge(x, y)
            self.panel_on(name, "HEADLESS-1")
        self.check_desktop()

    def test_move_start_to_the_touched_screen(self):
        self.check_panel("vela-start-menu", "super", 0.5, 1)

    def test_move_quick_settings_to_the_touched_screen(self):
        self.check_panel("vela-quick-settings", "super+a", 0.5, 0)

    def test_move_notifications_to_the_touched_screen(self):
        self.check_panel("vela-notification-center", "super+n", 1, 0.5)

    def test_move_task_view_to_the_touched_screen(self):
        self.check_panel("vela-task-view", "super+Tab", 0, 0.5)

    def test_task_view_moves_the_window_preview_to_the_touched_screen(self):
        self.vela.open_focused(400, 300)
        self.secondary_output("normal", side="right")
        self.config("touchscreen-output=HEADLESS-2")
        self.vela.touch("add", "screen")
        self.vela.wait_for_log("screen mapped to HEADLESS-2")

        def check_card(output):
            name = f"HEADLESS-{output + 1}"
            self.panel_on("vela-task-view", name)

            def preview_visible(_):
                # Across the single centered card, vela-pattern's red channel
                # climbs to 200 at the center and wraps at source column 256.
                image = self.vela.pixels(output=output)
                left, center, right = (image.at(x, 410)[0] for x in (860, 960, 1060))
                return center > 170 and center - left > 60 and center - right > 100

            self.vela.wait_for(preview_visible, read_state=False, what=f"the window preview on {name}")

        with self.input_session() as send:
            send("key", "super+Tab")
            check_card(0)
            self.edge(0, 0.5)
            check_card(1)
        self.check_desktop()

    def test_clipboard_reopens_after_its_touchscreen_display_disappears(self):
        other = self.secondary_output("normal", side="right")
        self.config("touchscreen-output=HEADLESS-2")
        self.vela.touch("add", "screen")
        self.vela.wait_for_log("screen mapped to HEADLESS-2")
        with self.input_session() as send:
            name = "vela-clipboard"
            send("move", 2400, 670)
            send("key", "super+v")
            self.panel_on(name, "HEADLESS-2")
            time.sleep(0.45 * TIME_SCALE)
            layer = self.layer(self.vela.state(), name)
            self.vela.touch("screen", "down", 0, (layer["x"] + 120 - other["x"]) / other["w"],
                            (layer["y"] + 84 - other["y"]) / other["h"])
            self.vela.command("test-output remove HEADLESS-2")
            self.vela.wait_for(lambda s: len(s["outputs"]) == 1 and not self.mapped(s, name),
                               what="the clipboard gone with the disconnected display")
            self.vela.touch("screen", "up", 0)
            time.sleep(0.3 * TIME_SCALE)
            send("key", "super+v")
            self.panel_on(name, "HEADLESS-1")
        self.check_desktop()

    def open_task_view(self):
        self.vela.input("move", 1800, 100)
        self.vela.touch("add", "screen")
        self.vela.wait_for_log(".get_touch(")
        self.vela.open_focused(400, 300)
        self.edge(0, 0.5)
        self.panel_on("vela-task-view", "HEADLESS-1")
        time.sleep(0.6 * TIME_SCALE)

    def test_only_left_click_activates_a_task_view_card(self):
        self.open_task_view()
        with self.input_session() as send:
            send("move", 960, 410, "click", "middle", "sleep", 350)
            self.assertTrue(self.mapped(self.vela.state(), "vela-task-view"))
            send("click", "left")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-task-view") and s["focused"],
                               what="the window selected by left-click")
        self.check_desktop()

    def test_cancelling_a_task_view_drag_restores_the_card(self):
        self.open_task_view()
        # A point well inside the left half of the single window preview.
        original = self.vela.pixels().at(860, 410)
        for swipe in (False, True):
            self.vela.touch("screen", "down", 0, 0.5, 0.4)
            for x in (0.53, 0.56, 0.62, 0.68):
                self.vela.touch("screen", "move", 0, x, 0.4)
                time.sleep(0.04)
            self.vela.wait_for(lambda _: self.vela.pixels().at(860, 410) != original, read_state=False,
                               what="a displaced card")
            if swipe:
                # Claim the gesture without swiping far enough to change desktop.
                for i in (1, 2):
                    self.vela.touch("screen", "down", i, 0.68 + i * 0.04, 0.4)
                for i in range(3):
                    self.vela.touch("screen", "move", i, 0.68 + i * 0.04, 0.35)
                for i in range(3):
                    self.vela.touch("screen", "up", i)
            else:
                self.vela.touch("screen", "cancel")
            self.vela.wait_for(lambda _: self.vela.pixels().at(860, 410) == original, read_state=False,
                               timeout=3, what="the original card after touch cancellation")
            self.panel_on("vela-task-view", "HEADLESS-1")
        self.check_desktop()

    def test_holds_in_task_view_open_window_and_desktop_menus(self):
        self.open_task_view()
        with self.input_session() as send:
            for x, y in ((960, 410), (848, 957)):
                self.touch_at(x, y, hold=0.65)
                self.vela.wait_for(lambda s: self.mapped(s, "vela-context-menu"), timeout=3,
                                   what="a menu on release in Task View")
                send("key", "Escape")
                self.vela.wait_for(lambda s: not self.mapped(s, "vela-context-menu"), what="menu dismissed")
                self.panel_on("vela-task-view", "HEADLESS-1")
        self.check_desktop()

    def test_start_changes_display_during_exit(self):
        self.secondary_output("90", scale=1.25, side="right")
        self.config("touchscreen-output=HEADLESS-2", "animation-duration=300")
        self.vela.touch("add", "screen")
        with self.input_session() as send:
            send("key", "super")
            self.panel_on("vela-start-menu", "HEADLESS-1")
            send("key", "Escape")
            self.edge(0.5, 1, 1)
            self.panel_on("vela-start-menu", "HEADLESS-2")
            time.sleep(0.8 * TIME_SCALE)
            self.panel_on("vela-start-menu", "HEADLESS-2")
        self.check_desktop()

    def test_three_fingers_on_the_desktop_after_a_shell_restart(self):
        self.vela.touch("add", "screen")
        for restart in (False, True):
            if restart:
                self.shell.terminate()
                self.shell.wait(timeout=5 * TIME_SCALE)
                self.vela.wait_for(lambda s: not self.mapped(s, "vela-taskbar"), what="the old shell gone")
                self.start_shell()
            with self.input_session() as send:
                for i in range(3):
                    self.vela.touch("screen", "down", i, 0.4 + i * 0.05, 0.7)
                for i in range(3):
                    self.vela.touch("screen", "move", i, 0.4 + i * 0.05, 0.4)
                for i in range(3):
                    self.vela.touch("screen", "up", i)
                self.panel_on("vela-task-view", "HEADLESS-1")
                send("key", "Escape")
                self.vela.wait_for(lambda s: not self.mapped(s, "vela-task-view"), what="Task View closed")
            self.check_desktop()
