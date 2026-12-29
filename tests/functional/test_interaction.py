# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Pointer and keyboard on windows (interact.c, bindings.c, snap.c): the
invisible resize borders, keyboard "Move" and "Size", the window menu (right
click on the title, Alt+Space), snapping by dragging against the edge with
Snap Assist, snap layouts (Win+Z) and snap groups. The shell is a FakeShell
collecting the messages."""

import os
import signal
import time
import unittest

from harness import Session, pattern_clicked, tool

MAGENTA = (255, 0, 255)  # vela-pattern's menu (xdg-popup)
GREEN = (0, 192, 0)  # vela-x11's menu (override-redirect)


class Interaction(unittest.TestCase):
    def setUp(self):
        self.vela = Session()
        self.vela.start()
        self.shell = self.vela.fake_shell()

    def tearDown(self):
        self.vela.stop()

    def frame(self, window):
        """The window's frame, title bar included."""
        w = self.vela.state().window(window)
        return w["x"], w["y"], w["w"], w["h"]

    def center(self, window):
        x, y, w, h = self.frame(window)
        return x + w // 2, y + h // 2

    def test_failed_input_batch_flushes_earlier_actions(self):
        log = self.vela.next_client_log()
        window = self.vela.open_window(command=[tool("vela-pattern"), "--log-pointer"])
        with self.vela.input_session() as send:
            with self.assertRaisesRegex(AssertionError, "vela-input refused"):
                send("batch", "move", *self.center(window), "click", "bad", "click")
            # Keep stdin open. The next command or EOF would flush the click.
            self.vela.wait_for_client_log(log, pattern_clicked(), "click before the invalid action")

    def test_resize_from_invisible_border(self):
        window = self.vela.open_window(300, 200, decorated=True)
        x, y, w, h = self.frame(window)
        # 4 pixels outside the right edge, at half height.
        grab_x, grab_y = x + w + 4, y + h // 2
        self.vela.input("move", grab_x, grab_y, "sleep", "50", "down", "sleep", "50",
                        "move", grab_x + 50, grab_y, "sleep", "50", "move", grab_x + 100, grab_y, "sleep", "100", "up")
        state = self.vela.wait_for(lambda s: s.window(window)["w"] == w + 100, what="100 wider")
        self.assertEqual(state.window(window)["x"], x)

    def drag_border(self, x, y):
        """Presses at (x, y) and drags 100 to the right."""
        self.vela.input("move", x, y, "sleep", "50", "down", "sleep", "50", "move", x + 50, y, "sleep", "50",
                        "move", x + 100, y, "sleep", "100", "up")
        time.sleep(0.2)

    def test_title_click_leaves_the_border_resizable(self):
        window = self.vela.open_window(300, 200, decorated=True)
        x, y, w, h = self.frame(window)
        # A click on Vela's title must not leave the seat thinking the
        # button is still down. The very next drag can use the resize band.
        self.vela.input("move", x + 100, y + 16, "click")
        self.drag_border(x + w + 4, y + h // 2)
        self.vela.wait_for(lambda s: s.window(window)["w"] == w + 100, what="border resize after a title click")

    def test_another_button_does_not_end_a_resize(self):
        window = self.vela.open_window(300, 200, decorated=True)
        x, y, w, h = self.frame(window)
        grab_x, grab_y = x + w + 4, y + h // 2
        self.vela.input("move", grab_x, grab_y, "down", "move", grab_x + 50, grab_y,
                        "click", "middle", "move", grab_x + 100, grab_y, "up")
        self.vela.wait_for(lambda s: s.window(window)["w"] == w + 100, what="resize until the left button is up")

    def test_super_drag_keeps_other_buttons_from_the_app(self):
        window, log = self.pattern_clicks(300, 200)
        # The second button can be released before or after the drag ends.
        # A distinct final button marks the end of the sequence in the log.
        self.vela.input("move", *self.center(window), "keydown", "super", "down", "click", "middle",
                        "down", "right", "up", "left", "up", "right", "keyup", "super", "click", "click", "back")
        self.wait_click(log, lambda text: "vela-pattern: pointer-button 275 0 window" in text.splitlines(),
                        "the Back button released after the drag")
        with open(log, encoding="utf-8") as file:
            buttons = [line.split()[2:4] for line in file if line.startswith("vela-pattern: pointer-button ")]
        self.assertEqual(buttons, [["272", "1"], ["272", "0"], ["275", "1"], ["275", "0"]])

    def client_drag(self, button, code, field, earlier_press=False):
        log = self.vela.next_client_log()
        window = self.vela.open_window(command=[tool("vela-pattern"), "--drag-window", "400", "300"])
        start = self.vela.state().window(window)[field]
        with self.vela.input_session() as send:
            send("move", *self.center(window))
            if earlier_press:
                send("down", "middle")
            send("down", button)
            self.wait_click(log, lambda text: "vela-pattern: drag requested" in text, "the client's drag request")
            send("rel", 30, 0)
            self.vela.wait_for(lambda s: s.window(window)[field] == start + 30, what="the drag started")
            if earlier_press:
                send("rel", 40, 0, "up", button, "rel", 20, 0, "up", "middle", "click", "forward")
            else:
                # One extra button ends before the drag, another after it.
                send("click", "middle", "down", "back", "rel", 40, 0, "up", button,
                     "rel", 20, 0, "up", "back", "click", "forward")
            self.wait_click(log, lambda text: "vela-pattern: pointer-button 276 0 window" in text.splitlines(),
                            "the next click delivered after the drag")
        x, _, width, _ = self.vela.wait_still(window)
        self.assertEqual(x if field == "x" else width, start + 70)
        with open(log, encoding="utf-8") as file:
            buttons = [line.split()[2:4] for line in file if line.startswith("vela-pattern: pointer-button ")]
        expected = [[code, "1"], [code, "0"]]
        if earlier_press:
            expected = [["274", "1"], *expected, ["274", "0"]]
        self.assertEqual(buttons, [*expected, ["276", "1"], ["276", "0"]])

    def test_client_move_ends_on_its_own_release(self):
        self.client_drag("left", "272", "x")

    def test_client_resize_ends_on_its_own_release(self):
        self.client_drag("right", "273", "w")

    def test_client_move_with_middle_held(self):
        self.client_drag("left", "272", "x", earlier_press=True)

    def test_client_resize_with_middle_held(self):
        self.client_drag("right", "273", "w", earlier_press=True)

    def test_two_pointers_share_a_drag_button(self):
        for client in (True, False):
            for unplug in (False, True):
                with self.subTest(client=client, unplug=unplug):
                    log = self.vela.next_client_log()
                    option = "--drag-window" if client else "--log-pointer"
                    window = self.vela.open_window(command=[tool("vela-pattern"), option, "400", "300"])
                    start = self.frame(window)[0]
                    with self.vela.input_session() as first:
                        with self.vela.input_session() as second:
                            first("move", *self.center(window))
                            if not client:
                                first("keydown", "super")
                            first("down", "left")
                            if client:
                                self.wait_click(log, lambda text: "drag requested" in text, "the client's drag request")
                            first("rel", 30, 0)
                            self.vela.wait_for(lambda s: s.window(window)["x"] == start + 30, what="the drag started")
                            second("down", "left")
                            # Either device can release first. Unplugging a
                            # mouse with the button down also ends its hold.
                            if unplug:
                                first("up", "left")
                                second("rel", 50, 0)
                            else:
                                second("up", "left")
                                first("rel", 50, 0, "up", "left")
                        if not client:
                            first("keyup", "super")
                        first("rel", 20, 0, "click", "forward")
                        self.wait_click(log, lambda text: "pointer-button 276 0 window" in text,
                                        "the next click delivered after the drag")
                    self.assertEqual(self.frame(window)[0], start + 80)
                    with open(log, encoding="utf-8") as file:
                        buttons = [line.split()[2:4] for line in file if line.startswith("vela-pattern: pointer-button ")]
                    expected = [["272", "1"], ["272", "0"]] if client else []
                    self.assertEqual(buttons, [*expected, ["276", "1"], ["276", "0"]])

    def hide_during_super_drag(self, earlier_press):
        below, below_log = self.pattern_clicks(500, 400)
        above, above_log = self.pattern_clicks(300, 200)
        x = self.frame(above)[0]
        with self.vela.input_session() as send:
            send("move", *self.center(above))
            if earlier_press:
                send("down", "middle")
            send("keydown", "super", "down", "rel", 20, 0)
            self.vela.wait_for(lambda s: s.window(above)["x"] == x + 20, what="the Super drag started")
            self.vela.command(f"window {above} move-to-new")
            self.vela.wait_for(lambda s: s.window(above)["workspace"] == 1 and s["focused"] == below,
                               what="the dragged window sent away")
            # Release and click in place. No motion should be needed to
            # reach the newly exposed window.
            send("up", "keyup", "super")
            if earlier_press:
                send("up", "middle")
                self.wait_click(above_log, lambda text: "vela-pattern: pointer-button 274 0 window" in text.splitlines(),
                                "the window that took the middle press also gets its release")
            send("click")
            self.wait_click(below_log, pattern_clicked())

    def test_hidden_super_drag_retargets_the_next_click(self):
        self.hide_during_super_drag(earlier_press=False)

    def test_hidden_super_drag_preserves_an_earlier_press(self):
        self.hide_during_super_drag(earlier_press=True)

    def centered(self, width, height, title_bar=0):
        """Where a new window opens: centered on the output (its surface)."""
        output = self.vela.state().output
        return (output["w"] - width) // 2, (output["h"] - height - title_bar) // 2 + title_bar

    def test_menu_covers_the_border_below_it(self):
        # A menu of the window above, sticking out over the invisible border
        # of the one below: the menu gets the press, not the border.
        window = self.vela.open_window(300, 200, decorated=True)
        x, y, w, h = self.frame(window)
        grab_x, grab_y = x + w + 4, y + h // 2
        left, top = self.centered(200, 150)
        log = self.vela.next_client_log()
        self.vela.open_window(command=[tool("vela-pattern"), "--log-pointer", "--popup",
                                       f"{grab_x - 100 - left},{grab_y - 75 - top}", "200", "150"])
        self.vela.wait_for(lambda _: self.vela.pixels().at(grab_x, grab_y) == MAGENTA, what="the menu on the border",
                           read_state=False)
        self.drag_border(grab_x, grab_y)
        self.wait_click(log, pattern_clicked("popup"))
        state = self.vela.state()
        self.assertEqual(state.window(window)["w"], w)
        self.assertNotEqual(state["focused"], window)

    def test_own_menu_covers_its_border(self):
        # The window's own menu, past its right edge: the menu again.
        left, top = self.centered(300, 200, title_bar=32)
        grab_x, grab_y = left + 300 + 4, top + 100
        log = self.vela.next_client_log()
        window = self.vela.open_window(command=[tool("vela-pattern"), "--decorated", "--log-pointer", "--popup",
                                                f"{grab_x - 100 - left},{grab_y - 75 - top}", "300", "200"])
        x, y, w, h = self.frame(window)
        self.assertEqual((x + w + 4, y + h - 100), (grab_x, grab_y))
        self.vela.wait_for(lambda _: self.vela.pixels().at(grab_x, grab_y) == MAGENTA, what="the menu on the border",
                           read_state=False)
        self.drag_border(grab_x, grab_y)
        self.wait_click(log, pattern_clicked("popup"))
        self.assertEqual(self.vela.state().window(window)["w"], w)

    def test_x11_menu_covers_the_border_below_it(self):
        window = self.vela.open_window(300, 200, decorated=True)
        x, y, w, h = self.frame(window)
        grab_x, grab_y = x + w + 4, y + h // 2
        display = self.vela.wait_for_log("Xwayland on DISPLAY=", lambda line: line.split("DISPLAY=", 1)[1].split()[0])
        # The menu is 120x80, at a point of the screen.
        self.vela.open_window(command=[tool("vela-x11"), "--menu", f"{grab_x - 60},{grab_y - 40}", "200", "150"],
                              env=dict(self.vela.client_env, DISPLAY=display))
        self.vela.wait_for(lambda _: self.vela.pixels().at(grab_x, grab_y) == GREEN, what="the menu on the border",
                           read_state=False)
        self.drag_border(grab_x, grab_y)
        state = self.vela.state()
        self.assertEqual(state.window(window)["w"], w)
        self.assertNotEqual(state["focused"], window)

    def x11_clicks(self, *args):
        """Opens vela-x11 writing its button events to a file; (window, the
        file)."""
        display = self.vela.wait_for_log("Xwayland on DISPLAY=", lambda line: line.split("DISPLAY=", 1)[1].split()[0])
        clicks = os.path.join(self.vela.directory, f"clicks-{len(self.vela.clients)}")
        window = self.vela.open_window(command=[tool("vela-x11"), "--clicks", clicks, *map(str, args)],
                                       env=dict(self.vela.client_env, DISPLAY=display))
        return window, clicks

    def pattern_clicks(self, width, height):
        """Opens vela-pattern logging its button events; (window, its log)."""
        log = self.vela.next_client_log()
        window = self.vela.open_window(command=[tool("vela-pattern"), "--log-pointer", str(width), str(height)])
        return window, log

    def wait_click(self, path, clicked, what="the press and the release"):
        """Until `clicked(text)` of the file at `path` is true."""
        self.vela.wait_for_client_log(path, clicked, what)

    def click_reaches(self, path, clicked):
        """A click where the pointer is, without moving it, reaches the app
        writing `path`."""
        self.vela.input("down", "sleep", "50", "up")
        self.wait_click(path, clicked)

    @staticmethod
    def x11_click(text):
        """vela-x11's file has a press and a release."""
        return len(text.splitlines()) >= 2

    # What is under a pointer at rest changes: the pointer follows, as if it
    # had moved. Before, it stayed with what was there until the next motion.

    def test_the_first_press_of_the_first_device_reaches_the_app(self):
        # The window opens before any input device exists. The seat has a
        # pointer all the same, so the app's wl_pointer is ready before
        # this vela-input's press. Before, the capability came with the
        # device and the press right after it: an app busy in between (here
        # stopped) bound wl_pointer too late and never saw the press.
        window, log = self.pattern_clicks(300, 200)
        client = self.vela.clients[-1]
        client.send_signal(signal.SIGSTOP)
        try:
            self.vela.input("move", *self.center(window), "down", "sleep", "50", "up")
        finally:
            client.send_signal(signal.SIGCONT)
        self.wait_click(log, pattern_clicked())

    def test_pointer_follows_a_window_opening_under_it(self):
        below = self.vela.open_window(500, 400)
        self.vela.input("move", *self.center(below))
        window, log = self.pattern_clicks(300, 200)
        self.vela.wait_still(window)
        self.click_reaches(log, pattern_clicked())

    def test_pointer_follows_an_x11_window_opening_under_it(self):
        # Opening, it rises under the pointer: X11 places the click with
        # where in the window the pointer is, which must follow too.
        below = self.vela.open_window(500, 400)
        x, y = self.center(below)
        self.vela.input("move", x, y)
        window, clicks = self.x11_clicks(300, 200)
        self.vela.wait_still(window)
        self.click_reaches(clicks, self.x11_click)
        left, top, _, _ = self.frame(window)
        with open(clicks, encoding="ascii") as f:
            press = tuple(map(int, f.readline().split()))
        self.assertEqual(press, (x - left, y - top - 32, x, y))

    def open_pointer_locked_game(self):
        log = self.vela.next_client_log()
        game = self.vela.open_window(command=[tool("vela-pattern"), "--lock-pointer", "500", "400"])
        self.vela.input("move", *self.center(game))
        self.wait_click(log, lambda text: "vela-pattern: pointer-locked" in text.splitlines(), "the pointer locked")
        return game, log

    def delayed_pointer_request(self, option, request, hide, button="left"):
        self.vela.input("move", 20, 10)
        below, below_log = self.pattern_clicks(700, 600)
        log = self.vela.next_client_log()
        window = self.vela.open_window(command=[tool("vela-pattern"), option, "500", "400"])
        client = self.vela.clients[-1]
        before = self.frame(window)
        with self.vela.input_session() as send:
            # Keep the implicit grab alive, but let the client process its
            # enter and press only after the window has disappeared.
            client.send_signal(signal.SIGSTOP)
            try:
                send("move", *self.center(window), "down", button)
                self.vela.command(f"window {window} {hide}")
                self.vela.wait_for(lambda s: s["focused"] == below and
                                   (s.window(window)["minimized"] or s.window(window)["workspace"] == 1),
                                   what="the requesting app hidden")
            finally:
                client.send_signal(signal.SIGCONT)
            self.wait_click(log, lambda text: f"vela-pattern: {request} requested" in text, "the delayed request")
            send("rel", 80, 0, "up", button)
            code = 272 if button == "left" else 273
            self.wait_click(log, lambda text: f"pointer-button {code} 0 window" in text, "the original release")
            self.assertEqual(self.vela.wait_still(window), before)
            with open(log, encoding="utf-8") as file:
                self.assertNotIn("vela-pattern: pointer-locked", file.read())
            send("click")
            self.wait_click(below_log, pattern_clicked())
        if request == "lock":
            # A persistent constraint can still activate on re-entry.
            self.vela.command(f"window {window} activate")
            self.vela.wait_for(lambda s: s["focused"] == window, what="the game visible again")
            self.vela.input("move", *self.center(window))
            self.wait_click(log, lambda text: "vela-pattern: pointer-locked" in text, "lock on re-entry")

    def test_delayed_move_on_another_desktop(self):
        self.delayed_pointer_request("--drag-window", "drag", "move-to-new")

    def test_delayed_resize_while_minimized(self):
        self.delayed_pointer_request("--drag-window", "drag", "minimize", "right")

    def test_delayed_pointer_lock_on_another_desktop(self):
        self.delayed_pointer_request("--lock-pointer", "lock", "move-to-new")

    def test_locked_pointer_leaves_a_minimized_app(self):
        # A game that minimizes itself when Alt+Tab leaves it (Wine) must not
        # keep the pointer, hidden and still, until it lets go on its own.
        _, below_log = self.pattern_clicks(700, 600)
        game, log = self.open_pointer_locked_game()
        self.vela.command(f"window {game} minimize")
        self.wait_click(log, lambda text: "vela-pattern: pointer-unlocked" in text.splitlines(),
                        "the pointer let go as the game is minimized")
        self.click_reaches(below_log, pattern_clicked())

    def test_locked_pointer_leaves_a_hidden_desktop(self):
        below, below_log = self.pattern_clicks(700, 600)
        self.vela.keys("super+ctrl+d")
        self.vela.wait_for(lambda s: s["workspace"] == 1, what="a new desktop")
        _, log = self.open_pointer_locked_game()
        self.vela.keys("super+ctrl+Left")
        self.vela.wait_for(lambda s: s["workspace"] == 0 and s["focused"] == below, what="the original desktop")
        self.wait_click(log, lambda text: "vela-pattern: pointer-unlocked" in text.splitlines(),
                        "the pointer freed by switching desktops")
        self.vela.wait_still(below)
        self.click_reaches(below_log, pattern_clicked())

    def test_locked_pointer_leaves_an_app_sent_to_another_desktop(self):
        below, below_log = self.pattern_clicks(700, 600)
        game, log = self.open_pointer_locked_game()
        self.vela.command(f"window {game} move-to-new")
        self.vela.wait_for(lambda s: s.window(game)["workspace"] == 1 and s["focused"] == below,
                           what="the game sent to a new desktop")
        self.wait_click(log, lambda text: "vela-pattern: pointer-unlocked" in text.splitlines(),
                        "the pointer freed by moving the game away")
        self.click_reaches(below_log, pattern_clicked())

    def test_locked_pointer_stays_with_its_app(self):
        # A game locking the pointer: what opens over it doesn't take the
        # pointer away, as moving the mouse wouldn't. Let go, the pointer goes
        # to what is there now.
        log = self.vela.next_client_log()
        game = self.vela.open_window(command=[tool("vela-pattern"), "--lock-pointer", "500", "400"])
        self.vela.wait_still(game)
        px, py = self.center(game)
        self.vela.input("move", px, py)
        self.wait_click(log, lambda text: "vela-pattern: pointer-locked" in text.splitlines())
        window, above = self.pattern_clicks(300, 200)
        self.vela.wait_still(window)
        x, y, w, h = self.frame(window)
        self.assertTrue(x <= px < x + w and y <= py < y + h, "the window opens under the pointer")
        self.click_reaches(log, pattern_clicked())
        with open(log, encoding="utf-8") as f:
            self.assertNotIn("vela-pattern: pointer-unlocked", f.read().splitlines())
        with open(above, encoding="utf-8") as f:
            self.assertFalse([line for line in f.read().splitlines()
                              if line.startswith("vela-pattern: pointer-button")])
        # A middle click: the game lets the pointer go.
        self.vela.input("click", "middle")
        self.wait_click(log, lambda text: "vela-pattern: pointer-released" in text.splitlines())
        self.click_reaches(above, pattern_clicked())

    def test_pointer_follows_a_window_closing_above(self):
        window, log = self.pattern_clicks(500, 400)
        above = self.vela.open_window(300, 200)
        self.vela.input("move", *self.center(above))
        self.vela.command(f"window {above} close")
        self.vela.wait_for(lambda s: not any(w["id"] == above for w in s.windows), what="the window closed")
        self.click_reaches(log, pattern_clicked())

    def test_pointer_follows_a_game_going_fullscreen_over_a_border(self):
        window = self.vela.open_window(300, 200, decorated=True)
        x, y, w, h = self.frame(window)
        self.vela.input("move", x + w + 4, y + h // 2)
        game, clicks = self.x11_clicks("--start-fullscreen", 640, 480)
        self.vela.wait_for(lambda s: s.window(game)["fullscreen"] and s["focused"] == game, what="the game in front")
        self.click_reaches(clicks, self.x11_click)

    def test_move_recovers_hidden_title_on_release(self):
        for kind in ("decorated", "client", "x11"):
            with self.subTest(kind=kind):
                if kind == "x11":
                    window, _ = self.x11_clicks(400, 300)
                else:
                    window = self.vela.open_window(400, 300, decorated=kind == "decorated")
                x, y, w, h = self.frame(window)
                with self.vela.input_session() as send:
                    send("move", x + 150, y + 200, "keydown", "super", "down", "move", 100, 100)
                    self.vela.wait_for(lambda s: s.window(window)["y"] == -100, what="drag above the screen")
                    send("up", "keyup", "super")
                # Only the top was unreachable. Keep the deliberate overhang on the left.
                self.assertEqual(self.vela.wait_still(window), (-50, 0, w, h))

    def test_keyboard_move_recovers_hidden_title(self):
        window = self.vela.open_focused(220, 200, decorated=True)
        _, y, w, h = self.frame(window)
        self.vela.keyboard_interaction("move")
        # With the pointer at the left edge only the title buttons remain.
        self.vela.input("move", 0, y + 16, "key", "Return")
        x, top, width, height = self.vela.wait_still(window)
        self.assertEqual((top, width, height), (y, w, h))
        self.assertLess(x, 0)
        self.assertGreaterEqual(x + w - 3 * 46, 32)

    def test_restore_after_minimize_during_move(self):
        window = self.vela.open_focused(400, 300, decorated=True)
        x, y, w, h = self.frame(window)
        with self.vela.input_session() as send:
            send("move", x + 150, y + 200, "keydown", "super", "down", "move", x + 150, 100)
            self.vela.wait_for(lambda s: s.window(window)["y"] == -100, what="drag above the screen")
            self.vela.command(f"window {window} minimize")
            self.vela.wait_for(lambda s: s.window(window)["minimized"], what="minimized while dragging")
            send("up", "keyup", "super")
        self.vela.command(f"window {window} restore")
        self.vela.wait_for(lambda s: not s.window(window)["minimized"], what="restored")
        self.assertEqual(self.vela.wait_still(window), (x, 0, w, h))

    def test_restore_preserves_reachable_overhang(self):
        window = self.vela.open_focused(400, 300, decorated=True)
        x, y, w, h = self.frame(window)
        edge = self.vela.state().output["w"]
        # Restoring should keep the overhang even after repairing the top.
        self.vela.input("move", x + 150, y + 200, "keydown", "super", "down",
                        "move", edge - 100, 100, "up", "keyup", "super")
        expected = (edge - 250, 0, w, h)
        self.assertEqual(self.vela.wait_still(window), expected)
        self.vela.keys("super+up")
        self.vela.wait_for(lambda s: s.window(window)["maximized"], what="maximized")
        self.vela.keys("super+down")
        self.vela.wait_for(lambda s: not s.window(window)["maximized"], what="restored")
        self.assertEqual(self.vela.wait_still(window), expected)

    def test_keyboard_move_and_cancel(self):
        window = self.vela.open_window(300, 200, decorated=True)
        x, y, _, _ = self.frame(window)
        self.vela.keyboard_interaction("move")
        self.vela.keys("Right", "Right", "Right", "Down", "Return")
        self.vela.wait_for(lambda s: s.window(window)["x"] == x + 30, what="moved 30 to the right")
        self.assertEqual(self.frame(window)[1], y + 10)
        # Esc: back to how it was.
        self.vela.keyboard_interaction("move")
        self.vela.keys("Left", "Left", "Escape")
        self.vela.wait_for(lambda s: s["keyboardInteraction"] is None, what="the move over")
        self.assertEqual(self.vela.state().window(window)["x"], x + 30)

    def test_mouse_release_does_not_stop_keyboard_move_or_resize(self):
        for mode, field in (("move", "x"), ("resize", "w")):
            with self.subTest(mode=mode):
                window, log = self.pattern_clicks(300, 200)
                start = self.vela.state().window(window)[field]
                with self.vela.input_session() as send:
                    send("move", *self.center(window), "down", "left")
                    self.wait_click(log, lambda text: "pointer-button 272 1 window" in text, "left held in the app")
                    self.vela.keyboard_interaction(mode)
                    if mode == "resize":
                        send("key", "Right")  # choose the edge
                    send("key", "Right")
                    self.vela.wait_for(lambda s: s.window(window)[field] == start + 10, what="the first step")
                    send("up", "left", "key", "Right", "key", "Return")
                    self.vela.wait_for(lambda s: s["keyboardInteraction"] is None
                                       and s.window(window)[field] == start + 20, what="both steps confirmed")
                    self.wait_click(log, pattern_clicked(), "the app also gets its release")

    def test_minimizing_during_keyboard_resize_returns_the_keyboard(self):
        below = self.vela.open_window()
        window = self.vela.open_window()
        self.vela.keyboard_interaction("resize")
        # A client can minimize itself before an arrow selects a resize edge.
        self.vela.command(f"window {window} minimize")
        state = self.vela.wait_for(lambda s: s.window(window)["minimized"] and s["focused"] == below,
                                   what="the other window focused")
        self.assertIsNone(state["keyboardInteraction"])
        self.vela.keys("super+up")
        self.vela.wait_for(lambda s: s.window(below)["maximized"], what="the shortcut reaches the other window")

    def test_keyboard_move_pairs_releases_with_their_presses(self):
        log = self.vela.next_client_log()
        self.vela.open_focused(command=[tool("vela-pattern"), "--log-keys", "400", "300"])
        with self.vela.input_session() as send:
            send("keydown", "a")
            self.vela.wait_for_client_log(log, lambda text: "vela-pattern: key 30 1" in text, "A held in the app")
            self.vela.keyboard_interaction("move")
            # A is the app's. Right and Return are the compositor's even
            # when released after the Move. A new Right is the app's again.
            send("keyup", "a", "keydown", "Right", "key", "Return", "keyup", "Right", "key", "Right", "key", "b")
            self.vela.wait_for_client_log(log, lambda text: "vela-pattern: key 48 0" in text, "B after the move")
        with open(log, encoding="utf-8") as file:
            keys = [line.split()[2:] for line in file if line.startswith("vela-pattern: key ")]
        self.assertEqual(keys, [[code, state] for code in ("30", "106", "48") for state in ("1", "0")])

    def test_keyboard_move_beyond_the_seat_key_limit(self):
        log = self.vela.next_client_log()
        self.vela.open_focused(command=[tool("vela-pattern"), "--log-keys", "400", "300"])
        with self.vela.input_session() as send:
            send("keydown", "space")
            self.vela.wait_for_client_log(log, lambda text: "vela-pattern: key 57 1" in text, "Space held in the app")
            self.vela.keyboard_interaction("move")
            held = "abcdefghijklmnopqrstuvwxyz123456"
            for key in held:
                send("keydown", key)
            # wlroots still sends events beyond its 32 tracked keycodes.
            send("key", "7", "keyup", "space", "key", "Return")
            for key in held:
                send("keyup", key)
            send("key", "b")
            self.vela.wait_for_client_log(log, lambda text: "vela-pattern: key 48 0" in text, "B after the move")
        with open(log, encoding="utf-8") as file:
            keys = [line.split()[2:] for line in file if line.startswith("vela-pattern: key ")]
        self.assertEqual(keys, [[code, state] for code in ("57", "48") for state in ("1", "0")])

    def test_desktop_shortcut_does_not_type_an_arrow_in_the_new_window(self):
        self.vela.open_window()
        self.vela.command("workspace new switch")
        self.vela.wait_for(lambda s: s["workspace"] == 1, what="desktop 2")
        log = self.vela.next_client_log()
        window = self.vela.open_focused(command=[tool("vela-pattern"), "--log-keys", "400", "300"])
        self.vela.command("workspace switch 0")
        self.vela.wait_for(lambda s: s["workspace"] == 0, what="desktop 1")
        with self.vela.input_session() as send:
            send("keydown", "super", "keydown", "ctrl", "keydown", "Right")
            self.vela.wait_for(lambda s: s["focused"] == window, what="window on desktop 2")
            send("keyup", "Right", "keyup", "ctrl", "keyup", "super", "key", "a")
            self.vela.wait_for_client_log(log, lambda text: "vela-pattern: key 30 0" in text, "A on desktop 2")
        with open(log, encoding="utf-8") as file:
            lines = file.read().splitlines()
        enters = [line.split()[2:] for line in lines if line.startswith("vela-pattern: keyboard-enter")]
        self.assertCountEqual(enters[-1], ["125", "29"])  # Super, Ctrl
        self.assertNotIn("vela-pattern: key 106 0", lines)

    def test_keyboard_resize(self):
        window = self.vela.open_window(300, 200, decorated=True)
        _, _, w, _ = self.frame(window)
        self.vela.keyboard_interaction("resize")
        # The first key chooses the edge, the next ones move it (Ctrl: by one
        # unit).
        self.vela.keys("Right", "Right", "Right", "ctrl+Right", "Return")
        self.vela.wait_for(lambda s: s.window(window)["w"] == w + 21, what="21 wider")

    def test_media_keys_reach_the_shell_whatever_has_focus(self):
        window = self.vela.open_window(300, 200)
        self.vela.wait_for(lambda s: s["focused"] == window)
        self.vela.keys("XF86AudioPlay", "XF86AudioNext", "XF86AudioRaiseVolume", "XF86AudioLowerVolume",
                       "XF86AudioMute", "XF86AudioMicMute")
        self.shell.wait_for("volume mic-mute")
        self.assertEqual(self.shell.received("media") + self.shell.received("volume"),
                         ["media play-pause", "media next", "volume up", "volume down", "volume mute",
                          "volume mic-mute"])

    def test_held_volume_key_repeats(self):
        # With the keyboard's delay and rate (the virtual one: 600 ms, 25 a
        # second); released, it stops.
        self.vela.input("keydown", "XF86AudioRaiseVolume", "sleep", "1000", "keyup", "XF86AudioRaiseVolume")
        time.sleep(0.3)
        held = len(self.shell.received("volume up"))
        self.assertGreaterEqual(held, 6)
        self.assertLessEqual(held, 25)
        time.sleep(0.3)
        self.assertEqual(len(self.shell.received("volume up")), held)
        # A knob's notch (pressed and released at once) is one step.
        self.shell.clear()
        self.vela.keys("XF86AudioLowerVolume")
        time.sleep(0.6)
        self.assertEqual(self.shell.received("volume down"), ["volume down"])

    def test_the_shell_hears_which_display_the_user_is_on(self):
        """Before its messages the compositor says which display the user is
        working on (focus.c): the volume indicator, Start and quick settings
        open there, on the focused window's display, not on the main one.
        Every command carries its own snapshot, including after reconnect."""
        self.vela.command("test-output add 1920x1080")
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two displays")
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        self.shell.clear()
        self.vela.input("move", second["x"] + 200, second["y"] + 200)
        window = self.vela.open_window(300, 200)
        self.vela.wait_for(lambda s: s["focused"] == window and s.window(window)["output"] == "HEADLESS-2",
                           what="a window focused on the second display")
        self.vela.keys("XF86AudioRaiseVolume")
        self.shell.wait_for("volume up")
        lines = self.shell.received()
        self.assertIn("active-output HEADLESS-2", lines)
        self.assertLess(lines.index("active-output HEADLESS-2"), lines.index("volume up"),
                        "the display came after the command it belongs to")
        # The snapshot must survive a missing receiver and a fresh shell.
        self.shell.close()
        self.vela.keys("XF86AudioLowerVolume")
        self.shell = self.vela.fake_shell()
        self.vela.keys("XF86AudioLowerVolume")
        self.shell.wait_for("volume down")
        lines = self.shell.received()
        self.assertEqual(lines[lines.index("volume down") - 1], "active-output HEADLESS-2")

        # Focus moves to the other output, even if the pointer moves back.
        main = next(o for o in state["outputs"] if o["name"] == "HEADLESS-1")
        self.vela.input("move", main["x"] + 200, main["y"] + 200)
        other = self.vela.open_window(300, 200)
        self.vela.wait_for(lambda s: s["focused"] == other and s.window(other)["output"] == "HEADLESS-1")
        self.vela.input("move", second["x"] + 200, second["y"] + 200)
        self.shell.clear()
        self.vela.keys("XF86AudioRaiseVolume")
        self.shell.wait_for("volume up")
        lines = self.shell.received()
        self.assertEqual(lines[lines.index("volume up") - 1], "active-output HEADLESS-1")

    def test_win_ctrl_v_opens_the_sound_page(self):
        self.vela.keys("super+ctrl+v")
        self.shell.wait_for("sound-output")
        self.vela.keys("super+v")
        self.shell.wait_for("clipboard")
        self.assertEqual(self.shell.received("sound-output"), ["sound-output"])

    def test_window_menu(self):
        window = self.vela.open_window(300, 200, decorated=True)
        x, y, _, _ = self.frame(window)
        self.vela.input("move", x + 120, y + 16, "sleep", "50", "click", "right")
        line = self.shell.wait_for("window-menu ")
        self.assertEqual(line.split()[1:3], [window, "HEADLESS-1"])
        self.assertEqual(line.split()[3:], [str(x + 120), str(y + 16), "0", "1", "0"])
        self.shell.clear()
        self.vela.keys("alt+space")
        line = self.shell.wait_for("window-menu ")
        self.assertEqual(line.split()[1], window)
        self.assertEqual(line.split()[-1], "1") # from the keyboard

    def test_drag_to_edge_snaps_and_offers_assist(self):
        other = self.vela.open_window(401, 301)
        window = self.vela.open_window(300, 200, decorated=True)
        x, y, _, _ = self.frame(window)
        grab_x, grab_y = x + 100, y + 16
        self.vela.input("move", grab_x, grab_y, "sleep", "50", "down", "sleep", "50",
                        "move", grab_x - 200, grab_y + 100, "sleep", "50", "move", 0, 500, "sleep", "300", "up")
        self.vela.wait_for(lambda s: s.window(window)["snap"] == [0, 0, 6, 12], what="snapped left")
        line = self.shell.wait_for("snap-assist ")
        self.assertIn(f'"window":"{window}"', line)
        self.assertIn(f'"candidates":["{other}"]', line)

    def test_snap_layouts_and_groups(self):
        first = self.vela.open_window(401, 301)
        second = self.vela.open_window(300, 200)
        self.vela.keys("super+z")
        line = self.shell.wait_for("snap-layouts ")
        self.assertEqual(line.split()[1:3], [second, "HEADLESS-1"])
        self.assertEqual(line.split()[-1], "1")
        # As from Snap Assist: the first on the left, the second next to it.
        self.vela.command(f"window {first} snap 0 0 6 12")
        self.vela.command(f"window {second} snap 6 0 12 12 quiet {first}")
        state = self.vela.wait_for(lambda s: s.window(second)["snapGroup"] != 0, what="a snap group")
        self.assertEqual(state.window(first)["snapGroup"], state.window(second)["snapGroup"])
        # The shell may still have an older "workspaces" line, without the
        # group: wait for the one that has it.
        self.shell.wait_for("workspaces ", containing='"snapGroups":[{"output":"HEADLESS-1"')
        # The group from the taskbar: all forward, the chosen one focused.
        self.vela.command(f"window {first} activate-group")
        self.vela.wait_for(lambda s: s["focused"] == first, what="the chosen window focused")
        # Moving one away ends the group of two.
        self.vela.command(f"window {second} restore")
        self.vela.wait_for(lambda s: s.window(first)["snapGroup"] == 0, what="the group dissolved")


if __name__ == "__main__":
    unittest.main()
