# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The apps' menu bars in the title bar (docs/renderer.md §9.7): which window has
which menu, how the bar draws and answers, and, with the real shell, a menu
from the click to the app."""

import os
import signal
import subprocess
import sys
import time
import unittest

from harness import TIME_SCALE, Session, build_option, tool
from test_shell import RealShell

HERE = os.path.dirname(os.path.abspath(__file__))
BAR = 32
BUTTON = 46
ITEMS = "1:e:66:File 2:e:65:Edit 3:d:0:Off 4:e:68:Help"
SERVICE, PATH = ":1.99", "/MenuBar/1"


def pattern(*arguments):
    return [tool("vela-pattern"), *map(str, arguments)]


class MenuBar(unittest.TestCase):
    """The compositor alone, with the test in the shell's place."""

    scale = 1.0

    def setUp(self):
        self.vela = Session(scale=self.scale)
        self.vela.start()
        self.addCleanup(self.vela.stop)

    def open(self, width=600, *options, items=ITEMS):
        window = self.vela.open_focused(
            command=pattern("--decorated", "--app-menu", SERVICE, PATH, *options, width, 300))
        if items:
            self.vela.command(f"app-menu {window} {items}")
            self.vela.wait_for(lambda s: s.window(window)["menu"], what="the menu bar")
        return window

    def menu(self, window):
        return {entry["id"]: entry for entry in self.vela.state().window(window)["menu"]}

    def menus(self):
        return self.vela.query("watch app-menus")

    def over(self, window, identifier):
        """The middle of an entry, on screen."""
        w = self.vela.state().window(window)
        entry = self.menu(window)[identifier]
        return w["x"] + entry["x"] + entry["w"] // 2, w["y"] + BAR // 2

    def test_which_window_has_which_menu(self):
        plain = self.vela.open_window(300, 200, decorated=True)
        self.assertEqual(self.menus(), [])
        window = self.open(items=None)
        self.assertEqual(self.menus(), [{"window": window, "service": SERVICE, "path": PATH, "active": True}])
        self.vela.command(f"window {plain} activate")
        self.vela.wait_for(lambda _: self.menus()[0]["active"] is False, what="the topic follows the focus")
        self.vela.close_window(window)
        self.assertEqual(self.menus(), [])

    def test_a_press_opens_the_entry(self):
        window = self.open()
        shell = self.vela.fake_shell()
        self.addCleanup(shell.close)
        w = self.vela.state().window(window)
        menu = self.menu(window)
        self.assertEqual(list(menu), [1, 2, 3, 4])
        # On the press, as menu bars do: holding and releasing on a command works.
        self.vela.input("move", *self.over(window, 2), "sleep", 50, "down", "sleep", 100, "up")
        line = shell.wait_for("app-menu-open ").split()
        self.assertEqual(line[1], window)
        self.assertEqual(line[3:5], ["2", "0"])
        self.assertEqual([int(line[5]), int(line[6])], [w["y"], w["y"] + BAR])
        self.assertEqual(line[7:], [f"{i}:{w['x'] + menu[i]['x']}:{menu[i]['w']}" for i in menu])
        # A disabled one, nothing; the right button, the window's menu.
        shell.clear()
        self.vela.input("move", *self.over(window, 3), "sleep", 50, "click", "sleep", 100, "click", "right")
        shell.wait_for("window-menu ")
        shell.barrier()
        self.assertEqual(shell.received("app-menu-open"), [])

    def test_the_title_still_drags_and_the_buttons_still_work(self):
        window = self.open()
        w = self.vela.state().window(window)
        end = max(e["x"] + e["w"] for e in self.menu(window).values())
        x = w["x"] + (end + w["w"] - 3 * BUTTON) // 2
        y = w["y"] + BAR // 2
        self.vela.input("move", x, y, "sleep", 50, "down", "move", x + 40, y + 30, "sleep", 60, "move", x + 80, y + 60,
                        "sleep", 60, "up")
        moved = self.vela.wait_for(lambda s: s.window(window)["x"] != w["x"], what="dragged by its title").window(window)
        self.vela.input("move", moved["x"] + moved["w"] - BUTTON // 2, moved["y"] + BAR // 2, "sleep", 50, "click")
        self.vela.wait_for(lambda s: not s.has(window), what="closed by its button")

    def test_what_does_not_fit_goes_behind_the_dots(self):
        many = " ".join(f"{i}:e:0:Menu%20{i}" for i in range(1, 13))
        window = self.open(420, items=many)
        w = self.vela.state().window(window)
        menu = self.menu(window)
        self.assertIn(0, menu)
        self.assertLess(len(menu), 13)
        self.assertEqual(list(menu), [*range(1, len(menu)), 0])
        # There is always bar left to drag.
        self.assertLessEqual(menu[0]["x"] + menu[0]["w"] + 64, w["w"] - 3 * BUTTON)
        # With room, they all come back.
        self.vela.command(f"window {window} maximize")
        self.vela.wait_for(lambda s: len(s.window(window)["menu"]) == 12, what="every entry in a wide window")

    def test_alt_and_the_letter(self):
        window = self.open()
        shell = self.vela.fake_shell()
        self.addCleanup(shell.close)
        self.vela.keys("alt+e")
        self.assertEqual(shell.wait_for("app-menu-open ").split()[3:5], ["2", "1"])
        shell.clear()
        # Not a letter of the bar, another modifier too, another window.
        self.vela.keys("alt+x", "ctrl+alt+e")
        self.vela.open_focused(200, 100, decorated=True)
        self.vela.keys("alt+e")
        shell.barrier()
        self.assertEqual(shell.received("app-menu-open"), [])
        # Without a title bar on screen, from the top.
        full = self.open(600, "--fullscreen-parent", items=None)
        self.vela.command(f"app-menu {full} {ITEMS}")
        self.vela.wait_for(lambda s: s.window(full)["fullscreen"], what="fullscreen")
        self.vela.keys("alt+f")
        line = shell.wait_for("app-menu-open ").split()
        self.assertEqual([line[1], *line[3:7]], [full, "1", "1", "0", "0"])

    def test_the_open_entry_and_the_focus(self):
        # While its menu is open the window stays drawn as the active one: the
        # keyboard is the menu's.
        window = self.open()
        w = self.vela.state().window(window)
        entry = self.menu(window)[2]
        self.vela.input("move", w["x"] + 300, w["y"] + 200)
        spot = (w["x"] + entry["x"] + 2, w["y"] + 3)
        before = self.vela.pixels().at(*spot)
        self.vela.command(f"app-menu-active {window} 2")
        time.sleep(0.4 * TIME_SCALE)
        self.assertNotEqual(self.vela.pixels().at(*spot), before)
        self.vela.command(f"app-menu-active {window} none")
        time.sleep(0.4 * TIME_SCALE)
        self.assertEqual(self.vela.pixels().at(*spot), before)

    def test_a_menu_registered_by_process(self):
        # Qt 5 on Wayland: only the registrar, with a number that isn't the
        # window's. The process says whose it is, if there is no doubt.
        window = self.vela.open_focused(500, 300, decorated=True)
        client = self.vela.clients[-1]
        self.vela.command(f"app-menu-register 5 {client.pid + 100000} {SERVICE} {PATH}")
        self.assertEqual(self.menus(), [])
        self.vela.command(f"app-menu-register 1 {client.pid} {SERVICE} {PATH}")
        self.vela.wait_for(lambda _: self.menus(), what="the menu by process")
        self.assertEqual(self.menus()[0]["window"], window)
        # The one it's matched to stays, whatever else the app registers.
        self.vela.command(f"app-menu-register 2 {client.pid} {SERVICE} /MenuBar/2")
        self.vela.state()
        self.assertEqual([m["path"] for m in self.menus()], [PATH])
        self.vela.command(f"app-menu-unregister 1 {SERVICE}")
        self.vela.wait_for(lambda _: [m["path"] for m in self.menus()] == ["/MenuBar/2"], what="the menu left")

    def test_two_menus_and_one_window_is_a_doubt(self):
        # The process registers both before its window is there.
        gate = os.path.join(self.vela.directory, "gate")
        client = subprocess.Popen(["sh", "-c", 'while [ ! -e "$0" ]; do sleep 0.05; done; exec "$@"', gate,
                                   *pattern("--decorated", 500, 300)], env=self.vela.client_env)
        self.vela.clients.append(client)
        self.vela.command(f"app-menu-register 1 {client.pid} {SERVICE} {PATH}\n"
                          f"app-menu-register 2 {client.pid} {SERVICE} /MenuBar/2")
        with open(gate, "w"):
            pass
        self.vela.wait_for(lambda s: s.windows, what="the window")
        self.assertEqual(self.menus(), [])
        self.vela.command(f"app-menu-unregister 1 {SERVICE}")
        self.vela.wait_for(lambda _: [m["path"] for m in self.menus()] == ["/MenuBar/2"], what="no doubt left")

    def test_a_client_that_speaks_the_protocol_is_never_guessed(self):
        window = self.open(items=None)
        pid = self.vela.clients[-1].pid
        self.vela.command(f"app-menu-register 1 {pid} {SERVICE} /MenuBar/2")
        self.vela.state()
        self.assertEqual([(m["window"], m["path"]) for m in self.menus()], [(window, PATH)])

    def test_bad_lines_change_nothing(self):
        window = self.open()
        before = self.menu(window)
        for line in (f"app-menu {window} 1:e:0:%zz", "app-menu gone 1:e:0:File", f"app-menu {window} 0:e:0:File",
                     f"app-menu-active {window} x", "app-menu-register x y z", f"app-menu-active {window} 4000"):
            self.vela.command(line)
        self.assertEqual(self.menu(window), before)
        # None: the bar as without a menu.
        self.vela.command(f"app-menu {window}")
        self.vela.wait_for(lambda s: s.window(window)["menu"] == [], what="no entries")


class MenuBarScales(unittest.TestCase):
    def test_every_scale_draws_every_entry(self):
        for scale in (1.0, 1.25, 1.5, 2.0):
            with self.subTest(scale=scale), Session(scale=scale) as vela:
                window = vela.open_focused(
                    command=pattern("--decorated", "--app-menu", SERVICE, PATH, "--title", "T", 600, 300))
                bare = vela.pixels()
                vela.command(f"app-menu {window} {ITEMS}")
                state = vela.wait_for(lambda s: s.window(window)["menu"], what="the menu bar")
                time.sleep(0.2 * TIME_SCALE)
                image = vela.pixels()
                w = state.window(window)
                at = 0
                for entry in w["menu"]:
                    self.assertGreaterEqual(entry["x"], at)
                    at = entry["x"] + entry["w"]
                    box = [round(v * scale) for v in (w["x"] + entry["x"], w["y"], w["x"] + at, w["y"] + BAR)]
                    self.assertGreaterEqual(len(image.colors(*box)), 4, f"entry {entry['id']}")
                # Nothing below the bar moves.
                below = [round(v * scale) for v in (w["x"], w["y"] + BAR + 1, w["x"] + w["w"], w["y"] + w["h"] - 1)]
                for x, y in ((below[0] + 40, below[1] + 40), (below[2] - 40, below[3] - 40)):
                    self.assertEqual(image.at(x, y), bare.at(x, y))


@unittest.skipUnless(build_option("VELA_BUILD_SHELL"), "without the shell")
class RealMenus(RealShell):
    def open_app(self):
        log = self.vela.next_client_log()
        window = self.vela.open_focused(
            command=[sys.executable, os.path.join(HERE, "fake_menu_app.py"), tool("vela-pattern"), "600", "400"],
            env=dict(self.vela.client_env, DBUS_SESSION_BUS_ADDRESS=self.bus.address))
        self.vela.wait_for(lambda s: len(s.window(window)["menu"]) == 3, timeout=10, what="the app's menu bar")
        return window, log

    def heard(self, log, line):
        self.vela.wait_for_client_log(log, lambda text: line in text.splitlines(), what=f"the app hears {line!r}")

    def over(self, window, identifier):
        w = self.vela.state().window(window)
        entry = next(e for e in w["menu"] if e["id"] == identifier)
        return w["x"] + entry["x"] + entry["w"] // 2, w["y"] + BAR // 2

    def menu_open(self, state):
        return self.mapped(state, "vela-context-menu")

    def test_from_the_click_to_the_app(self):
        window, log = self.open_app()
        with self.vela.input_session() as send:
            send("move", *self.over(window, 1), "sleep", 100, "click")
            self.heard(log, "opened 1")
            self.vela.wait_for(self.menu_open, what="the menu")
            # The pointer goes along the bar, the menu with it.
            send("move", *self.over(window, 2), "sleep", 50)
            self.heard(log, "closed 1")
            self.heard(log, "opened 2")
            time.sleep(0.3 * TIME_SCALE)
            self.assertTrue(self.menu_open(self.vela.state()), "still open on the next entry")
            send("key", "Down", "sleep", 60, "key", "Return")
            self.heard(log, "clicked 21")
        self.vela.wait_for(lambda s: not self.menu_open(s) and s["focused"] == window, what="back to the app")
        with open(log) as text:
            lines = text.read().splitlines()
        self.assertEqual(lines.count("clicked 21"), 1)
        self.assertLess(lines.index("closed 2"), lines.index("clicked 21"))
        self.check_desktop()

    def test_from_the_keyboard(self):
        window, log = self.open_app()
        with self.vela.input_session() as send:
            # Resting on another entry, the pointer doesn't choose it.
            send("move", *self.over(window, 3), "sleep", 100, "key", "alt+f")
            self.heard(log, "opened 1")
            self.vela.wait_for(self.menu_open, what="the menu")
            time.sleep(0.4 * TIME_SCALE)
            with open(log) as text:
                self.assertNotIn("opened 3", text.read())
            send("key", "Right")
            self.heard(log, "opened 2")
            time.sleep(0.3 * TIME_SCALE)
            send("key", "Escape")
            self.heard(log, "closed 2")
        self.vela.wait_for(lambda s: not self.menu_open(s) and s["focused"] == window, what="back to the app")

    def test_a_new_shell_finds_the_menus_again(self):
        window, log = self.open_app()
        with self.vela.input_session() as send:
            send("move", *self.over(window, 1), "sleep", 100, "click")
            self.vela.wait_for(self.menu_open, what="the menu")
        self.shell.send_signal(signal.SIGKILL)
        self.shell.wait()
        self.vela.wait_for(lambda s: not self.menu_open(s), what="the old shell gone")
        self.start_shell()
        with self.vela.input_session() as send:
            send("move", 5, 5, "sleep", 300, "move", *self.over(window, 2), "sleep", 100, "click")
            self.heard(log, "opened 2")
            self.vela.wait_for(self.menu_open, what="a menu of the new shell")
        self.check_desktop()


if __name__ == "__main__":
    unittest.main()
