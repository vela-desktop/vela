# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Password editing and recovery in vela-lock itself.

No test may send Enter: the password would go to the real PAM. What is typed
is read from the screen, a dot per character."""

import contextlib
import os
import re
import shlex
import signal
import tempfile
import time
import unittest

from harness import BUILD, Image, Session
from test_system_appearance import RED, close, write_cursor_theme

VELA_LOCK = os.path.join(BUILD, "lock", "vela-lock")

# lock/drawing.h at 1920x1080 in the default look: the first dot's center and
# the step to the next one.
DOT_X, DOT_Y, DOT_STEP = 827, 574, 12
WHITE = (255, 255, 255)
ACCENT = (91, 140, 255)

# The key repeat wlroots gives a virtual keyboard (vela.conf's goes to the
# real ones), and a hold that deletes about half of PASSWORD.
DELAY_MS, INTERVAL_MS = 600, 40
PASSWORD = "abcdefghijklmnopqrst"
HOLD_MS = DELAY_MS + 8 * INTERVAL_MS


@unittest.skipUnless(os.path.exists(VELA_LOCK), "vela-lock is not built")
class LockPointer(unittest.TestCase):
    def test_default_cursor_on_each_output(self):
        directory = self.enterContext(tempfile.TemporaryDirectory())
        write_cursor_theme(directory, "vela-red", [RED])
        launcher = f"env WAYLAND_DEBUG=client {shlex.quote(VELA_LOCK)}"
        with Session(env={"VELA_LOCK": launcher, "XCURSOR_PATH": directory,
                          "XCURSOR_THEME": "vela-red", "XCURSOR_SIZE": "24"}) as vela:
            def check_pointer(output, offset):
                # The compositor can leave its own arrow in place. Check that
                # the locker requests one with this enter's serial as well.
                def requested(_):
                    trace = vela.log_text()[offset:]
                    enter = re.search(r"wl_pointer[#@]\d+\.enter\((\d+),", trace)
                    return enter and f".set_shape({enter[1]}, 1)" in trace

                vela.wait_for(requested, read_state=False, what="the locker's default cursor request")
                path = os.path.join(directory, "cursor.png")

                def visible(_):
                    vela.screenshot(path, output=output, region=(304, 304, 1, 1), cursor=True)
                    return close(Image.read(path).at(0, 0), RED)

                vela.wait_for(visible, read_state=False, what="the themed cursor on the lock screen")

            vela.input("move", 300, 300)
            vela.command("lock")
            check_pointer(0, 0)  # Stationary when the first lock surface maps.
            vela.command("test-output add 1920x1080")
            vela.wait_for(lambda s: len(s["outputs"]) == 2, what="a second output")
            offset = len(vela.log_text())
            vela.input("move", 1920 + 300, 300)
            check_pointer(1, offset)


@unittest.skipUnless(os.path.exists(VELA_LOCK), "vela-lock is not built")
class Recovery(unittest.TestCase):
    def test_wait_message_stays_on_all_outputs(self):
        # Emulate the recovery launch without suspending the machine.
        launcher = f"export VELA_LOCK_RECOVERY=1; exec {shlex.quote(VELA_LOCK)}"
        with Session(env={"VELA_LOCK": launcher}) as vela:
            def waiting(output):
                image = vela.pixels(output)
                # Look for the explanation below the title and no field underline.
                return image.at(960, 592) != ACCENT and any(
                    min(image.at(x, y)) > 200 for y in range(610, 658, 2) for x in range(800, 1120, 2))

            vela.command("lock")
            vela.wait_for(lambda s: s["locked"], timeout=10, what="locked")
            vela.wait_for(lambda _: waiting(0), read_state=False, what="recovery message")
            vela.command("test-output add 1920x1080")
            vela.wait_for(lambda s: len(s["outputs"]) == 2, what="a second output")
            vela.wait_for(lambda _: waiting(1), read_state=False, what="recovery on the second output")

            def caps_display(_):
                image = vela.pixels()
                return any(min(image.at(x, y)) > 210 for y in range(995, 1018, 2) for x in range(880, 1040, 2))

            with vela.input_session() as send:
                # Wait for the locker to draw the Caps Lock indicator after
                # handling the preceding input, even on a slow machine.
                send("key", "Escape", "move", 200, 400, "click", "move", 2200, 400,
                     "click", "right", "type", "abc", "key", "Caps_Lock")
                vela.wait_for(caps_display, read_state=False, what="Caps Lock indicator")
                self.assertTrue(waiting(0))
                self.assertTrue(waiting(1))
            vela.command("test-output remove HEADLESS-1")
            vela.wait_for(lambda s: len(s["outputs"]) == 1, what="the first output gone")
            self.assertTrue(waiting(0))
            self.assertTrue(vela.state()["locked"])


@unittest.skipUnless(os.path.exists(VELA_LOCK), "vela-lock is not built")
class PasswordEditing(unittest.TestCase):
    def setUp(self):
        directory = self.enterContext(tempfile.TemporaryDirectory(prefix="vela-lock-screen-"))
        self.pid_file = os.path.join(directory, "pid")
        launcher = f"echo $$ > {shlex.quote(self.pid_file)}; exec {shlex.quote(VELA_LOCK)}"
        self.vela = Session(env={"VELA_LOCK": launcher})
        self.vela.start()
        self.addCleanup(self.vela.stop)
        # One keyboard for the whole test, there before the lock.
        self.keyboard = self.enterContext(contextlib.ExitStack())
        self.send = self.keyboard.enter_context(self.vela.input_session())
        self.vela.command("lock")
        self.vela.wait_for(lambda s: s["locked"], timeout=10, what="locked")
        self.wait_password_asked()

    def wait_password_asked(self):
        self.vela.wait_for(lambda _: self.password_asked(), timeout=10, what="the password field",
                           read_state=False, interval=0.2)

    def add_output(self):
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="a second output")
        # Outputs are numbered as they come: the first keeps the focus.
        self.vela.wait_for(lambda _: self.clock_visible(1), read_state=False, what="clock on the second output")

    def clock_visible(self, output):
        image = self.vela.pixels(output)
        # The clock's light digits must be present. A black screen or
        # another copy of the password prompt must fail this check.
        return image.at(960, 592) != ACCENT and any(
            min(image.at(x, y)) > 210 for y in range(145, 265, 4) for x in range(740, 1180, 4))

    def password_asked(self):
        """Any key shows the field; Backspace leaves it empty."""
        self.send("key", "BackSpace", "sleep", 100)
        image = self.vela.pixels()
        return image.at(960, 592) == ACCENT and image.at(1100, DOT_Y) != ACCENT

    def dots(self):
        """How many characters the field shows."""
        image = self.vela.pixels()
        count = 0
        while image.at(DOT_X + count * DOT_STEP, DOT_Y) == WHITE:
            count += 1
        return count

    def type(self, text):
        self.send("type", text)
        self.wait_dots(len(text))

    def wait_dots(self, count, timeout=3.0):
        self.vela.wait_for(lambda _: self.dots() == count, timeout=timeout, read_state=False,
                           what=f"{count} characters")

    def assert_stopped(self):
        """Nothing is deleted any more, for several repeats; returns what is left."""
        time.sleep(0.2)
        left = self.dots()
        time.sleep((DELAY_MS + 5 * INTERVAL_MS) / 1000)
        self.assertEqual(self.dots(), left, "Backspace still repeats")
        return left

    def assert_partly_deleted(self, left):
        self.assertGreater(left, 0, "stopped before the password's end")
        self.assertLess(left, len(PASSWORD) - 3, "Backspace didn't repeat")

    def test_held_backspace_repeats_until_released(self):
        self.type(PASSWORD)
        self.send("key", "BackSpace")
        self.assertEqual(self.assert_stopped(), len(PASSWORD) - 1, "a tap deletes one character")
        self.send("keydown", "BackSpace", "sleep", HOLD_MS, "keyup", "BackSpace")
        self.assert_partly_deleted(self.assert_stopped())
        self.send("keydown", "BackSpace")
        self.wait_dots(0, timeout=5)
        # Held on an empty field, it doesn't touch what is typed next.
        self.type("abc")
        self.assertEqual(self.assert_stopped(), 3)
        self.send("keyup", "BackSpace")

    def test_another_key_ends_the_repeat(self):
        self.type(PASSWORD)
        self.send("keydown", "BackSpace", "sleep", HOLD_MS, "key", "x")
        self.assert_partly_deleted(self.assert_stopped())
        self.send("keyup", "BackSpace")

    def test_unplugged_keyboard_ends_the_repeat(self):
        self.type(PASSWORD)
        with self.vela.input_session() as other:
            other("keydown", "BackSpace", "sleep", HOLD_MS)
        self.assert_partly_deleted(self.assert_stopped())

    def test_unplugging_the_only_keyboard_ends_the_repeat(self):
        self.type(PASSWORD)
        self.send("keydown", "BackSpace", "sleep", HOLD_MS)
        self.keyboard.close()
        self.assert_partly_deleted(self.assert_stopped())

    def test_unplugged_output_moves_the_focus_and_ends_the_repeat(self):
        """The output with the focus is unplugged while Backspace is held."""
        self.add_output()
        self.type(PASSWORD)
        self.send("keydown", "BackSpace", "sleep", DELAY_MS + 3 * INTERVAL_MS)
        self.vela.command("test-output remove HEADLESS-1")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 1, what="the first output gone")
        left = self.assert_stopped()
        self.assert_partly_deleted(left)
        # The keyboard is on the output that stays, without a click.
        self.send("keyup", "BackSpace", "key", "x")
        self.wait_dots(left + 1)

    def test_locker_crash_with_two_outputs(self):
        """Its surfaces go away one by one; the next locker gets the keyboard."""
        self.add_output()
        self.type("abc")
        with open(self.pid_file) as file:
            crashed = file.read()
        os.kill(int(crashed), signal.SIGKILL)

        def relaunched(_):
            with open(self.pid_file) as file:
                return file.read() not in ("", crashed)
        self.vela.wait_for(relaunched, timeout=10, read_state=False, what="another locker")
        self.assertTrue(self.vela.state()["locked"])
        self.wait_password_asked()
        self.type("ab")

    def assert_caret(self, count, output=0):
        image = self.vela.pixels(output)
        # The caret spans the gap just before the next dot position.
        x = DOT_X + count * DOT_STEP - 6
        for y in (DOT_Y - 7, DOT_Y + 7):
            self.assertEqual(image.at(x, y), WHITE, f"caret after {count} dots on output {output}")

    def test_caret_follows_edits(self):
        self.assert_caret(0)
        self.type("abc")
        self.assert_caret(3)
        self.send("key", "BackSpace")
        self.wait_dots(2)
        self.assert_caret(2)
        self.send("key", "ctrl+a", "key", "BackSpace")
        self.wait_dots(0)
        self.assert_caret(0)

    def test_click_moves_the_only_password_field(self):
        self.add_output()
        self.type("abc")
        self.assertTrue(self.clock_visible(1))
        # A fresh pointer knows both outputs' extent. Click away from all
        # controls, then wait for the other screen's transition to finish.
        self.vela.input("move", 2200, 400, "click")
        self.vela.wait_for(lambda _: self.vela.pixels(1).at(960, 592) == ACCENT,
                           read_state=False, what="password moved to the other output")
        self.assertTrue(self.clock_visible(0))
        self.assertEqual(self.vela.pixels(1).at(DOT_X + 2 * DOT_STEP, DOT_Y), WHITE)
        self.assert_caret(3, output=1)

    def test_click_keyboard_and_escape(self):
        # The keyboard button, followed by two letters in the home row.
        # Never click the bottom row (Enter) or the submit button.
        self.send("move", 782, 574, "click", "sleep", 100, "move", 590, 918, "click",
                  "move", 650, 918, "click", "move", 782, 488, "click")
        self.wait_dots(2)
        self.send("key", "Escape")
        self.vela.wait_for(lambda _: self.clock_visible(0), read_state=False, what="clock after Escape")
        self.wait_password_asked()
        self.wait_dots(0)

    def test_right_click_restarts_inactivity(self):
        # Hover the keyboard button before typing. The click alone must
        # renew the 30-second timeout without opening the keyboard.
        self.send("move", 782, 574)
        self.type("abc")
        self.send("sleep", 8000, "click", "right", "sleep", 24000)
        self.assertEqual(self.dots(), 3, "the original deadline cleared the field")
        self.vela.wait_for(lambda _: self.clock_visible(0), timeout=12, read_state=False,
                           what="clock after the renewed timeout")
        self.send("click", "middle")
        self.vela.wait_for(lambda _: self.vela.pixels().at(960, 592) == ACCENT,
                           read_state=False, what="password field after middle click")
        self.assertEqual(self.dots(), 0)

    def test_media_controls_only_on_the_clock(self):
        shell = self.vela.fake_shell()
        self.send("key", "Escape")
        self.vela.wait_for(lambda _: self.clock_visible(0), read_state=False, what="clock after Escape")
        self.send("move", 960, 940, "click")
        self.vela.wait_for(lambda _: self.vela.pixels().at(960, 592) == ACCENT,
                           read_state=False, what="no media target by default")
        shell.barrier()
        self.assertEqual(shell.received("media "), [])
        # Restart the locker with explicit opt-in, still inside this
        # compositor and talking only to its private test shell.
        folder = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "Vela")
        os.makedirs(folder, exist_ok=True)
        with open(os.path.join(folder, "vela-shell.conf"), "w", encoding="utf-8") as file:
            file.write("[lock]\nmediaControls=true\n")
        with open(self.pid_file) as file:
            crashed = file.read()
        os.kill(int(crashed), signal.SIGKILL)
        self.vela.wait_for(lambda _: self.clock_visible(0), timeout=10, read_state=False, what="restarted clock")
        for x, action in ((904, "previous"), (960, "play-pause"), (1016, "next")):
            self.send("move", x, 940, "click")
            shell.wait_for("media " + action)
        self.assertTrue(self.vela.state()["locked"])
        self.assertTrue(self.clock_visible(0))

    def test_ctrl_types_nothing(self):
        self.type("abc")
        for combination in ("ctrl+1", "ctrl+comma", "ctrl+b", "ctrl+shift+1"):
            self.send("key", combination)
        self.assertEqual(self.assert_stopped(), 3, "Ctrl with a key typed it")
        plain = self.selection_color()
        self.send("key", "ctrl+a", "key", "ctrl+1")
        self.assertEqual(self.assert_stopped(), 3, "Ctrl with a key replaced the selection")
        self.assertNotEqual(self.selection_color(), plain, "the selection stays")
        self.send("key", "1")
        self.wait_dots(1)

    def test_text_the_layout_puts_on_ctrl(self):
        """A custom layout with ä on Ctrl+A: it is typed; Ctrl+1 is still a shortcut."""
        directory = self.enterContext(tempfile.TemporaryDirectory(prefix="vela-lock-xkb-"))
        os.mkdir(os.path.join(directory, "symbols"))
        with open(os.path.join(directory, "symbols", "velactrl"), "w") as file:
            file.write('default xkb_symbols "basic" {\n'
                       '    include "us(basic)"\n'
                       '    key <AC01> { type = "PC_CONTROL_LEVEL2", symbols[Group1] = [ a, adiaeresis ] };\n'
                       '};\n')
        self.type("bcd")
        plain = self.selection_color()
        self.vela.client_env.update(XKB_CONFIG_EXTRA_PATH=directory, VELA_TEST_XKB_LAYOUT="velactrl")
        with self.vela.input_session() as custom:
            custom("key", "ctrl+a")
            self.wait_dots(4)
            self.assertEqual(self.selection_color(), plain, "nothing is selected")
            custom("key", "ctrl+1")
            self.assertEqual(self.assert_stopped(), 4, "Ctrl+1 typed something")
            custom("key", "x")
            self.wait_dots(5)

    def test_dead_key_backspace_cancels_only_the_accent(self):
        directory = self.enterContext(tempfile.TemporaryDirectory(prefix="vela-lock-compose-"))
        os.mkdir(os.path.join(directory, "symbols"))
        with open(os.path.join(directory, "symbols", "veladead"), "w", encoding="utf-8") as file:
            file.write('default xkb_symbols "basic" {\n'
                       '    include "us(basic)"\n'
                       '    key <AC11> { [ dead_acute, quotedbl ] };\n'
                       '};\n')
        self.vela.client_env.update(XKB_CONFIG_EXTRA_PATH=directory, VELA_TEST_XKB_LAYOUT="veladead")
        with self.vela.input_session() as custom:
            custom("key", "x", "key", "dead_acute", "key", "BackSpace", "key", "e")
            self.wait_dots(2)
            custom("key", "dead_acute", "key", "e")
            self.wait_dots(3)

    def test_select_all(self):
        for name, prepare in (("plain", ()), ("Caps Lock", ("key", "Caps_Lock"))):
            with self.subTest(name):
                self.send("sleep", 0, *prepare)
                self.type("abcdef")
                plain = self.selection_color()
                self.send("key", "ctrl+a")
                self.vela.wait_for(lambda _, plain=plain: self.selection_color() != plain, read_state=False,
                                   what="the selection drawn")
                self.assertEqual(self.dots(), 6, "selecting changes nothing")
                self.send("key", "z")
                self.wait_dots(1)
                self.assertEqual(self.selection_color(), plain, "typing ends the selection")
                self.send("type", "bcd", "key", "ctrl+a", "key", "BackSpace")
                self.wait_dots(0)

    def selection_color(self):
        """Above the first dot, clear of the caret after a single character."""
        return self.vela.pixels().at(DOT_X, DOT_Y - 7)


if __name__ == "__main__":
    unittest.main()
