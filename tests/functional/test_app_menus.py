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
            self.entries(window, items)
            self.vela.wait_for(lambda s: s.window(window)["menu"], what="the menu bar")
        return window

    def menu(self, window):
        return {entry["id"]: entry for entry in self.vela.state().window(window)["menu"]}

    def serial(self, window):
        return next(m["serial"] for m in self.menus() if m["window"] == window)

    def entries(self, window, items):
        self.vela.command(f"app-menu {window} {self.serial(window)} {items}")

    def active(self, window, entry):
        self.vela.command(f"app-menu-active {window} {self.serial(window)} {entry}")

    def menus(self):
        return self.vela.query("watch app-menus")["menus"]

    def paths(self):
        return {m["window"]: m["path"] for m in self.menus()}

    def over(self, window, identifier):
        """The middle of an entry, on screen."""
        w = self.vela.state().window(window)
        entry = self.menu(window)[identifier]
        return w["x"] + entry["x"] + entry["w"] // 2, w["y"] + BAR // 2

    def test_which_window_has_which_menu(self):
        plain = self.vela.open_window(300, 200, decorated=True)
        self.assertEqual(self.menus(), [])
        window = self.open(items=None)
        self.assertEqual(self.menus(), [{"window": window, "serial": self.menus()[0]["serial"], "service": SERVICE,
                                         "path": PATH, "active": True}])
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
        # On the press, as menu bars do.
        self.vela.input("move", *self.over(window, 2), "sleep", 50, "down", "sleep", 100, "up")
        line = shell.wait_for("app-menu-open ").split()
        self.assertEqual(line[1:3], [window, str(self.serial(window))])
        self.assertEqual(line[4:6], ["2", "0"])
        self.assertEqual([int(line[6]), int(line[7])], [w["y"], w["y"] + BAR])
        self.assertEqual(line[8:], [f"{i}:{w['x'] + menu[i]['x']}:{menu[i]['w']}" for i in menu])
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

    def test_the_dots_only_when_there_is_more(self):
        window = self.open(1900, items=" ".join(f"{i}:e:0:m" for i in range(1, 33)))
        self.assertEqual(list(self.menu(window)), list(range(1, 33)))
        self.entries(window, " ".join(f"{i}:e:0:m" for i in range(1, 34)))
        self.vela.wait_for(lambda s: s.window(window)["menu"][-1]["id"] == 0, what="the dots for the 33rd")
        self.assertEqual(list(self.menu(window)), [*range(1, 33), 0])

    def test_in_a_window_too_narrow_for_any_entry(self):
        window = self.open(220, items=None)
        shell = self.vela.fake_shell()
        self.addCleanup(shell.close)
        self.entries(window, ITEMS)
        self.vela.keys("alt+f")
        line = shell.wait_for("app-menu-open ").split()
        self.assertEqual(line[8:], [f"0:{self.vela.state().window(window)['x']}:0"])

    def test_a_late_menu_leaves_something_to_drag(self):
        # Only a piece of title is left on screen; then the entries come.
        window = self.open(items=None)
        w = self.vela.state().window(window)
        x, y = w["x"] + 45, w["y"] + BAR // 2
        self.vela.input("move", x, y, "sleep", 50, "down", "move", x + 10, y, "sleep", 60, "move", 1880, y, "sleep", 60,
                        "up")
        before = self.vela.wait_for(lambda s: s.window(window)["x"] > 1700, what="almost off the screen")
        self.entries(window, ITEMS)
        self.vela.wait_for(lambda s: s.window(window)["x"] < before.window(window)["x"] - 50, what="moved back")
        w = self.vela.state().window(window)
        end = max(e["x"] + e["w"] for e in w["menu"])
        self.assertLessEqual(w["x"] + end + BAR, 1920)

    def test_across_two_outputs(self):
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two outputs")
        window = self.open(800)
        w = self.vela.state().window(window)
        end = max(e["x"] + e["w"] for e in self.menu(window).values())
        x, y = w["x"] + end + 80, w["y"] + BAR // 2
        # Most of the window on the second output, the entries on the first. The
        # drag counts from the first move that goes past the tolerance.
        goal = 1920 - end - 20
        self.vela.input("move", x, y, "sleep", 50, "down", "move", x + 10, y, "sleep", 60,
                        "move", x + 10 + goal - w["x"], y, "sleep", 200, "up")
        w = self.vela.wait_for(lambda s: s.window(window)["x"] == goal, what="across").window(window)
        shell = self.vela.fake_shell()
        self.addCleanup(shell.close)
        self.vela.input("move", *self.over(window, 1), "sleep", 50, "click")
        line = shell.wait_for("app-menu-open ").split()
        self.assertEqual(line[3], "HEADLESS-1")
        self.assertEqual(line[8].split(":")[1], str(w["x"] + self.menu(window)[1]["x"]))

    def test_touch(self):
        window = self.open()
        shell = self.vela.fake_shell()
        self.addCleanup(shell.close)
        self.vela.touch("add", "screen")
        x, y = self.over(window, 2)
        self.vela.touch("screen", "down", 0, x / 1920, y / 1080)
        self.vela.touch("screen", "up", 0)
        self.assertEqual(shell.wait_for("app-menu-open ").split()[4:6], ["2", "0"])

    def test_alt_and_the_letter(self):
        self.open()
        shell = self.vela.fake_shell()
        self.addCleanup(shell.close)
        self.vela.keys("alt+e")
        self.assertEqual(shell.wait_for("app-menu-open ").split()[4:6], ["2", "1"])
        shell.clear()
        # Not a letter of the bar, another modifier too, another window.
        self.vela.keys("alt+x", "ctrl+alt+e")
        self.vela.open_focused(200, 100, decorated=True)
        self.vela.keys("alt+e")
        shell.barrier()
        self.assertEqual(shell.received("app-menu-open"), [])
        # Without a title bar on screen, from the top.
        full = self.open(600, "--fullscreen-parent", items=None)
        self.entries(full, ITEMS)
        self.vela.wait_for(lambda s: s.window(full)["fullscreen"], what="fullscreen")
        self.vela.keys("alt+f")
        line = shell.wait_for("app-menu-open ").split()
        self.assertEqual([line[1], *line[4:8]], [full, "1", "1", "0", "0"])

    def test_the_open_entry_and_the_focus(self):
        # While its menu is open the window stays drawn as the active one: the
        # keyboard is the menu's.
        window = self.open()
        w = self.vela.state().window(window)
        entry = self.menu(window)[2]
        self.vela.input("move", 10, 10)
        spot = (w["x"] + entry["x"] + 2, w["y"] + 3)
        before = self.vela.pixels().at(*spot)
        self.active(window, 2)
        time.sleep(0.4 * TIME_SCALE)
        self.assertNotEqual(self.vela.pixels().at(*spot), before)
        self.active(window, "none")
        time.sleep(0.4 * TIME_SCALE)
        self.assertEqual(self.vela.pixels().at(*spot), before)
        # Without the keyboard: the bar's color with the menu open and closed.
        end = max(e["x"] + e["w"] for e in self.menu(window).values())
        empty = (w["x"] + end + 4, w["y"] + 3)
        active = self.vela.pixels().at(*empty)
        other = self.vela.open_focused(200, 100, decorated=True)
        self.assertNotEqual(other, window)
        time.sleep(0.4 * TIME_SCALE)
        inactive = self.vela.pixels().at(*empty)
        self.assertNotEqual(inactive, active)
        self.active(window, 2)
        time.sleep(0.4 * TIME_SCALE)
        self.assertEqual(self.vela.pixels().at(*empty), active)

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

    def open_registered(self, count, *arguments):
        """vela-pattern, whose process has registered `count` menus before
        its windows are there."""
        gate = os.path.join(self.vela.directory, "gate")
        client = subprocess.Popen(["sh", "-c", 'while [ ! -e "$0" ]; do sleep 0.05; done; exec "$@"', gate,
                                   *pattern("--decorated", *arguments)], env=self.vela.client_env)
        self.vela.clients.append(client)
        for i in range(1, count + 1):
            self.vela.command(f"app-menu-register {i} {client.pid} {SERVICE} /MenuBar/{i}")
        self.vela.state()
        with open(gate, "w"):
            pass
        return client

    def titled(self, title):
        return next(w["id"] for w in self.vela.state().windows if w["title"] == title)

    def test_two_windows_and_their_menus_go_in_order(self):
        self.open_registered(2, "--transient-delay", 300, "--transient-independent", 500, 300)
        self.vela.wait_for(lambda s: len(s.windows) == 1 and s.windows[0]["w"], what="the first window")
        self.assertEqual(self.menus(), [])
        self.vela.wait_for(lambda s: len(s.windows) == 2, what="the second window")
        self.vela.wait_for(lambda _: len(self.menus()) == 2, what="both menus")
        self.assertEqual(self.paths(), {self.titled("vela-pattern"): "/MenuBar/1",
                                        self.titled("vela-pattern-transient"): "/MenuBar/2"})

    def test_two_menus_a_moment_after_their_windows(self):
        # The process takes a while to come from a busy bus.
        client = self.open_registered(0, "--transient-delay", 0, "--transient-independent", 500, 300)
        self.vela.wait_for(lambda s: len(s.windows) == 2, what="two windows")
        for i in (2, 1):
            self.vela.command(f"app-menu-register {i} {client.pid} {SERVICE} /MenuBar/{i}")
        self.vela.wait_for(lambda _: len(self.menus()) == 2, what="both menus")
        self.assertEqual(self.paths(), {self.titled("vela-pattern"): "/MenuBar/1",
                                        self.titled("vela-pattern-transient"): "/MenuBar/2"})

    def test_a_window_that_closes_settles_the_doubt(self):
        client = self.open_registered(0, "--transient-delay", 100, "--transient-independent", 500, 300)
        self.vela.wait_for(lambda s: len(s.windows) == 2, what="two windows")
        self.vela.command(f"app-menu-register 1 {client.pid} {SERVICE} {PATH}")
        self.vela.state()
        self.assertEqual(self.menus(), [], "two windows, one menu")
        self.vela.close_window(self.titled("vela-pattern-transient"))
        self.vela.wait_for(lambda _: self.paths() == {self.titled("vela-pattern"): PATH}, what="the menu of the one left")

    def open_pair(self):
        """Two main windows of one app, with menus 1 and 2, and the commands
        for the second."""
        fifo = os.path.join(self.vela.directory, "second")
        os.mkfifo(fifo)
        client = self.open_registered(2, "--transient-delay", 100, "--transient-independent", "--transient-sizes", fifo,
                                      500, 300)
        self.vela.wait_for(lambda _: len(self.menus()) == 2, what="both menus")
        writer = open(fifo, "w", buffering=1)
        self.addCleanup(writer.close)
        return client, self.titled("vela-pattern"), writer

    def test_a_hidden_window_keeps_its_menu(self):
        # Without a buffer it's still the same window: the other one, which has
        # no menu now, doesn't get this one's.
        _, first, second = self.open_pair()
        self.vela.command(f"app-menu-unregister 1 {SERVICE}")
        self.vela.wait_for(lambda _: list(self.paths().values()) == ["/MenuBar/2"], what="one menu less")
        print("hide", file=second)
        self.vela.wait_for(lambda s: len(s.windows) == 1, what="the second hidden")
        self.assertEqual(self.paths(), {})
        print("show", file=second)
        self.vela.wait_for(lambda s: len(s.windows) == 2, what="the second again")
        self.vela.wait_for(lambda _: self.paths(), what="its menu")
        self.assertEqual(self.paths(), {self.titled("vela-pattern-transient"): "/MenuBar/2"})
        self.assertNotIn(first, self.paths())

    def test_a_window_that_becomes_a_dialog(self):
        _, first, second = self.open_pair()
        print("dialog", file=second)
        self.vela.wait_for(lambda _: self.paths() == {first: "/MenuBar/1"}, what="no menu for a dialog")
        # Nor does its menu pass to the other window.
        self.vela.command(f"app-menu-unregister 1 {SERVICE}")
        self.vela.wait_for(lambda _: first not in self.paths(), what="one menu less")
        self.assertEqual(self.paths(), {})

    def test_a_menu_that_may_be_another_windows(self):
        # It came when the first window had long been there without one: for
        # that window, until there is another it can belong to.
        client = self.open_registered(0, "--transient-delay", 1500, "--transient-independent", 500, 300)
        first = self.vela.wait_for(lambda s: s.windows, what="the first window").windows[0]["id"]
        self.vela.command(f"app-menu-register 1 {client.pid} {SERVICE} {PATH}")
        self.vela.wait_for(lambda _: self.paths() == {first: PATH}, what="its menu, as far as it can be known")
        self.vela.wait_for(lambda s: len(s.windows) == 2, what="the second window")
        self.assertEqual(self.paths(), {})
        self.vela.command(f"app-menu-register 1 {client.pid} :1.100 /MenuBar/3")
        self.vela.state()
        self.assertEqual(self.paths(), {}, "two menus with one number")

    def test_a_splash_screen_and_the_main_window(self):
        # The main window's menu comes while the splash screen is on: to the
        # latter for a moment, and to its own once it's the only one.
        client = self.open_registered(0, "--transient-delay", 1500, "--transient-independent", 500, 300)
        splash = self.vela.wait_for(lambda s: s.windows, what="the splash screen").windows[0]["id"]
        self.vela.command(f"app-menu-register 1 {client.pid} {SERVICE} {PATH}")
        self.vela.wait_for(lambda s: len(s.windows) == 2, what="the main window")
        self.assertEqual(self.paths(), {})
        self.vela.command(f"window {splash} close")
        self.vela.wait_for(lambda s: not s.has(splash), what="the splash screen gone")
        self.vela.wait_for(lambda _: self.paths() == {self.titled("vela-pattern-transient"): PATH}, what="its menu")

    def test_a_splash_screen_that_shows_after_the_menu_came(self):
        self.open_registered(1, "--transient-delay", 300, "--transient-independent", 500, 300)
        splash = self.vela.wait_for(lambda s: s.windows, what="the splash screen").windows[0]["id"]
        self.vela.wait_for(lambda s: len(s.windows) == 2, what="the main window")
        self.vela.command(f"window {splash} close")
        self.vela.wait_for(lambda _: self.paths() == {self.titled("vela-pattern-transient"): "/MenuBar/1"},
                           what="its menu")

    def test_an_x11_window_next_to_a_menu_by_process(self):
        if not os.path.exists(tool("vela-x11")):
            self.skipTest("vela-x11 not built (needs xcb)")
        self.open_registered(1, 500, 300)
        window = self.vela.wait_for(lambda s: s.windows, what="the window").windows[0]["id"]
        self.vela.wait_for(lambda _: self.paths() == {window: "/MenuBar/1"}, what="its menu")
        display = self.vela.wait_for_log("Xwayland on DISPLAY=", lambda line: line.split("DISPLAY=")[1].split()[0])
        self.vela.open_window(command=[tool("vela-x11"), "300", "200"],
                              env=dict(self.vela.client_env, DISPLAY=display), timeout=15)
        self.assertEqual(self.paths(), {window: "/MenuBar/1"})

    def test_menus_in_the_wrong_order(self):
        # Which can't be: the older window has the lower number.
        client = self.open_registered(0, "--transient-delay", 1500, "--transient-independent", 500, 300)
        first = self.vela.wait_for(lambda s: s.windows, what="the first window").windows[0]["id"]
        self.vela.command(f"app-menu-register 5 {client.pid} {SERVICE} {PATH}")
        self.vela.wait_for(lambda _: self.paths() == {first: PATH}, what="the first menu")
        self.vela.command(f"app-menu-register 3 {client.pid} {SERVICE} /MenuBar/3")
        self.vela.wait_for(lambda s: len(s.windows) == 2, what="the second window")
        self.assertEqual(self.paths(), {})

    def test_a_menu_of_a_name_that_can_pass_to_another(self):
        self.vela.open_window(command=pattern("--decorated", "--app-menu", "org.example.App", PATH, 500, 300))
        self.vela.state()
        self.assertEqual(self.menus(), [])

    def test_an_x11_window_by_its_number(self):
        if not os.path.exists(tool("vela-x11")):
            self.skipTest("vela-x11 not built (needs xcb)")
        display = self.vela.wait_for_log("Xwayland on DISPLAY=", lambda line: line.split("DISPLAY=")[1].split()[0])
        number = os.path.join(self.vela.directory, "xid")
        window = self.vela.open_window(command=[tool("vela-x11"), "--id-file", number, "500", "300"],
                                       env=dict(self.vela.client_env, DISPLAY=display), timeout=15)
        with open(number) as file:
            xid = int(file.read(), 16)
        self.vela.command(f"app-menu-register {xid + 1} 1 {SERVICE} /MenuBar/9")
        self.vela.state()
        self.assertEqual(self.menus(), [])
        self.vela.command(f"app-menu-register {xid} 1 {SERVICE} {PATH}")
        self.vela.wait_for(lambda _: self.paths() == {window: PATH}, what="its menu")
        # The newest registration for a number is the one that counts.
        self.vela.command(f"app-menu-register {xid} 1 :1.100 /MenuBar/2")
        self.vela.wait_for(lambda _: self.paths() == {window: "/MenuBar/2"}, what="the newer one")
        # Withdrawn, it's still that window.
        for state, there in (("off", False), ("on", True)):
            subprocess.run([tool("vela-x11"), "--map", hex(xid), state], check=True, timeout=10,
                           env=dict(self.vela.client_env, DISPLAY=display))
            self.vela.wait_for(lambda s, there=there: bool(s.windows) == there, what=f"mapped: {state}")
        self.vela.wait_for(lambda _: list(self.paths().values()) == ["/MenuBar/2"], what="its menu again")
        self.vela.close_window(self.vela.state().windows[0]["id"])
        left = self.vela.query("watch app-menus")["registrations"]
        self.assertEqual([r["window"] for r in left if r["window"] == xid], [], "all gone with their window")

    def test_two_menus_and_one_window_is_a_doubt(self):
        self.open_registered(2, 500, 300)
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
        serial = self.serial(window)
        for line in (f"app-menu {window} {serial} 1:e:0:%zz", f"app-menu gone {serial} 1:e:0:File",
                     f"app-menu {window} {serial} 0:e:0:File", f"app-menu-active {window} {serial} x",
                     "app-menu-register x y z", f"app-menu-active {window} {serial} 4000",
                     # About the menu the window had before.
                     f"app-menu {window} {serial - 1} 1:e:0:File"):
            self.vela.command(line)
        self.assertEqual(self.menu(window), before)
        # None: the bar as without a menu.
        self.vela.command(f"app-menu {window} {serial}")
        self.vela.wait_for(lambda s: s.window(window)["menu"] == [], what="no entries")


class MenuBarScales(unittest.TestCase):
    def test_every_scale_draws_every_entry(self):
        for scale in (1.0, 1.25, 1.5, 2.0):
            with self.subTest(scale=scale), Session(scale=scale) as vela:
                window = vela.open_focused(
                    command=pattern("--decorated", "--app-menu", SERVICE, PATH, "--title", "T", 600, 300))
                bare = vela.pixels()
                serial = vela.query("watch app-menus")["menus"][0]["serial"]
                vela.command(f"app-menu {window} {serial} {ITEMS}")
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

    def test_a_registered_menu_and_a_new_shell(self):
        if not os.path.exists(tool("vela-x11")):
            self.skipTest("vela-x11 not built (needs xcb)")
        display = self.vela.wait_for_log("Xwayland on DISPLAY=", lambda line: line.split("DISPLAY=")[1].split()[0])
        log = self.vela.next_client_log()
        window = self.vela.open_window(
            command=[sys.executable, os.path.join(HERE, "fake_menu_app.py"), "--register", tool("vela-x11"),
                     "600", "400"],
            env=dict(self.vela.client_env, DISPLAY=display, DBUS_SESSION_BUS_ADDRESS=self.bus.address), timeout=15)
        app = self.vela.clients[-1]
        self.vela.wait_for(lambda s: len(s.window(window)["menu"]) == 3, timeout=10, what="the registered menu bar")
        self.shell.send_signal(signal.SIGKILL)
        self.shell.wait()
        self.start_shell()
        with self.vela.input_session() as send:
            send("move", 5, 5, "sleep", 300, "move", *self.over(window, 2), "sleep", 100, "click")
            self.heard(log, "opened 2")
            self.vela.wait_for(self.menu_open, what="a menu of the new shell")
            send("key", "Escape")
        # The new shell knows what the last one was told: the app can take it back.
        app.send_signal(signal.SIGUSR1)
        self.vela.wait_for(lambda s: not s.window(window)["menu"], what="the bar without a menu")
        self.assertEqual(self.vela.query("watch app-menus")["registrations"], [])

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
