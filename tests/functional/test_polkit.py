# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The polkit agent (docs/polkit-agent.md §10). No test uses the real polkitd
or PAM: a wrong password sent to PAM can lock the account (faillock).

Prompt: vela-polkit-prompt started by the test, which plays the agent on its
stdin/stdout. Veil and dialog, exclusive keyboard, shortcuts off, answers,
"try again", cancellations, choosing the identity.

Agent: vela-polkit-agent started by the compositor (VELA_POLKIT_AGENT), which
registers with a fake polkitd (fake_polkitd.py) on a private D-Bus bus and uses
a test session instead of PAM (VELA_POLKIT_TEST_PASSWORD).
"""

import os
import re
import select
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest

from harness import BUILD, TIME_SCALE, PrivateBus, Session, TimeoutError, stop_process_group, tool
from test_session import child_compositor

HERE = os.path.dirname(os.path.abspath(__file__))
PROMPT = os.path.join(BUILD, "polkit", "vela-polkit-prompt")
AGENT = os.path.join(BUILD, "polkit", "vela-polkit-agent")
PASSWORD = "velatest"

try:
    import dbus
except ImportError:
    dbus = None


def layer(state, namespace):
    for item in state["layers"]:
        if item["namespace"] == namespace and item["mapped"]:
            return item
    return None


def dialog_shown(state):
    return layer(state, "vela-polkit") is not None and state["focusedLayer"] == "vela-polkit"


def no_prompt(state):
    return all(not item["namespace"].startswith("vela-polkit") for item in state["layers"])


class Prompt:
    """vela-polkit-prompt, with the test in the agent's place."""

    def __init__(self, vela, **environment):
        self.vela = vela
        # Its errors in Vela's log, which a failing test prints.
        self.process = subprocess.Popen([PROMPT], env=dict(vela.client_env, **environment), stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=vela.log)
        vela.clients.append(self.process)
        self.pending = b""

    def send(self, *lines):
        self.process.stdin.write("".join(line + "\n" for line in lines).encode())
        self.process.stdin.flush()

    def show(self, identities=("1000 me Me",), extra=()):
        self.send("action org.vela.test.action", "message Authentication is required to test Vela",
                  "icon dialog-password", "app Test", "app-icon preferences-system",
                  "detail polkit.subject-pid=1", *("identity " + i for i in identities), *extra, "show",
                  "request 0 Password: ")
        return self.vela.wait_for(dialog_shown, what="the dialog with the keyboard")

    def read_line(self, timeout=3.0):
        deadline = time.monotonic() + timeout * TIME_SCALE
        while b"\n" not in self.pending:
            left = deadline - time.monotonic()
            if left <= 0 or not select.select([self.process.stdout], [], [], left)[0]:
                raise TimeoutError(f"nothing from the prompt (so far: {self.pending!r})")
            chunk = os.read(self.process.stdout.fileno(), 4096)
            if not chunk:
                raise TimeoutError(f"the prompt closed its output (so far: {self.pending!r})")
            self.pending += chunk
        line, self.pending = self.pending.split(b"\n", 1)
        return line.decode()

    def assert_silent(self, seconds=0.7):
        if select.select([self.process.stdout], [], [], seconds)[0]:
            data = os.read(self.process.stdout.fileno(), 4096)
            if data:
                raise AssertionError(f"the prompt said {data!r}")

    def wait_exit(self, timeout=3.0):
        return self.process.wait(timeout * TIME_SCALE)


# Before a new virtual keyboard types: it sends its keymap, and the client
# must have it.
KEYMAP_PAUSE = str(round(250 * TIME_SCALE))


def type_and_enter(vela, text):
    # A single vela-input invocation, with the keymap pause first.
    vela.input("sleep", KEYMAP_PAUSE, "type", text, "sleep", "80", "key", "Return", "sleep", "80")


def caution_pixels(image):
    """Pixels in the caution color (Theme.caution, dark or light), every
    other one: the Caps Lock warning's text."""
    count = 0
    for y in range(0, image.height, 2):
        row = image.rows[y]
        for x in range(0, image.width, 2):
            r, g, b = row[x * 3], row[x * 3 + 1], row[x * 3 + 2]
            if (r > 220 and 200 < g < 240 and b < 60) or (130 < r < 175 and 70 < g < 115 and b < 40):
                count += 1
    return count


class PromptTests(unittest.TestCase):
    def setUp(self):
        self.vela = Session()
        self.vela.start()
        self.addCleanup(self.vela.stop)
        # Install the keyboard before showing the prompt, then retain it.
        # Replacing its keymap while Qt's exclusive layer gains focus can
        # deliver the first password before the field has keyboard focus.
        self.vela.input = self.enterContext(self.vela.input_session())

    def test_prompt_uses_vulkan_even_with_a_different_qt_default(self):
        prompt = Prompt(self.vela, QT_FORCE_STDERR_LOGGING="1", QSG_RHI_BACKEND="opengl", QT_QUICK_BACKEND="software")
        prompt.show()
        self.vela.wait_for_log("vela-polkit-prompt: Qt Quick renders with Vulkan")
        prompt.send("cancel")
        self.assertEqual(prompt.wait_exit(), 0)

    def test_answer_is_sent_and_done_closes(self):
        prompt = Prompt(self.vela)
        state = prompt.show()
        self.assertEqual(layer(state, "vela-polkit")["keyboard"], 1)  # exclusive
        type_and_enter(self.vela, PASSWORD)
        self.assertEqual(prompt.read_line(), "response " + PASSWORD)
        prompt.send("done")
        self.assertEqual(prompt.wait_exit(), 0)
        self.vela.wait_for(no_prompt, what="the prompt gone")

    def test_plain_question_starts_with_new_edit_history(self):
        prompt = Prompt(self.vela)
        prompt.show()
        with self.vela.input_session() as send:
            send("sleep", KEYMAP_PAUSE, "type", "sample", "key", "ctrl+a", "key", "BackSpace", "sleep", "80")
            prompt.send("request 1 Visible answer")
            send("sleep", KEYMAP_PAUSE, "key", "ctrl+z", "type", "plain", "key", "Return", "key", "Return")
            self.assertEqual(prompt.read_line(), "response plain")
            self.assertFalse(prompt.pending)
            prompt.assert_silent(seconds=0.2)
            prompt.send("done")
            self.assertEqual(prompt.wait_exit(), 0)

    def test_wrong_answer_then_retry(self):
        prompt = Prompt(self.vela)
        prompt.show()
        type_and_enter(self.vela, "wrong")
        self.assertEqual(prompt.read_line(), "response wrong")
        # The agent: wrong, and a new question.
        prompt.send("retry", "request 0 Password: ")
        type_and_enter(self.vela, PASSWORD)
        self.assertEqual(prompt.read_line(), "response " + PASSWORD)  # the field had been emptied
        prompt.send("done")
        self.assertEqual(prompt.wait_exit(), 0)

    def test_no_answer_while_pam_is_checking(self):
        prompt = Prompt(self.vela)
        prompt.show()
        type_and_enter(self.vela, "first")
        self.assertEqual(prompt.read_line(), "response first")
        type_and_enter(self.vela, "second")  # PAM hasn't answered yet
        prompt.assert_silent()

    def test_caps_lock_warning_follows_the_key(self):
        """The warning under the field follows Caps Lock's real state
        (docs/keyboard.md §8.2), not the letters typed."""
        prompt = Prompt(self.vela)
        prompt.show()
        self.vela.input("sleep", KEYMAP_PAUSE)
        before = caution_pixels(self.vela.pixels())
        self.vela.input("key", "Caps_Lock", "sleep", "80")
        self.vela.wait_for(lambda _: caution_pixels(self.vela.pixels()) > before + 20,
                           what="the Caps Lock warning")
        # A digit typed meanwhile doesn't change it, and the answer keeps
        # what was typed.
        self.vela.input("type", "1", "sleep", "80")
        self.assertGreater(caution_pixels(self.vela.pixels()), before + 20)
        self.vela.input("key", "Caps_Lock", "sleep", "80")
        self.vela.wait_for(lambda _: caution_pixels(self.vela.pixels()) <= before + 5,
                           what="the Caps Lock warning gone")
        self.vela.input("key", "Return", "sleep", "80")
        self.assertEqual(prompt.read_line(), "response 1")

    def test_escape_says_no(self):
        prompt = Prompt(self.vela)
        prompt.show()
        self.vela.input("sleep", KEYMAP_PAUSE, "key", "Escape", "sleep", "80")
        self.assertEqual(prompt.read_line(), "cancel")
        self.assertEqual(prompt.wait_exit(), 0)
        self.vela.wait_for(no_prompt, what="the prompt gone")

    def test_agent_cancel_and_agent_gone_close_it(self):
        prompt = Prompt(self.vela)
        prompt.show()
        prompt.send("cancel")
        self.assertEqual(prompt.wait_exit(), 0)
        # The agent dying (stdin closed) counts as a cancellation.
        prompt = Prompt(self.vela)
        prompt.show()
        prompt.process.stdin.close()
        self.assertEqual(prompt.wait_exit(), 0)
        self.vela.wait_for(no_prompt, what="the prompt gone")

    def test_unavailable_authentication_does_not_answer(self):
        prompt = Prompt(self.vela)
        prompt.show()
        prompt.send("failed")
        type_and_enter(self.vela, PASSWORD)
        prompt.assert_silent()
        self.vela.input("sleep", KEYMAP_PAUSE, "key", "Escape", "sleep", "80")
        self.assertEqual(prompt.read_line(), "cancel")

    def test_choosing_another_identity(self):
        # Neither is the current user: there is a choice. From the field,
        # Shift+Tab goes to the last identity (root).
        me = os.getuid()
        prompt = Prompt(self.vela)
        prompt.show(identities=(f"{me + 1} admin Admin", "0 root root"))
        self.vela.input("sleep", KEYMAP_PAUSE, "key", "shift+Tab", "sleep", "80", "key", "space", "sleep", "80")
        self.assertEqual(prompt.read_line(), "identity 0")
        prompt.send("request 0 Password: ")
        type_and_enter(self.vela, PASSWORD)
        self.assertEqual(prompt.read_line(), "response " + PASSWORD)

    def test_clicks_outside_go_nowhere(self):
        window = self.vela.open_window(400, 300)
        self.vela.wait_for(lambda s: s["focused"] == window)
        x, y = self.vela.state().window(window)["x"], self.vela.state().window(window)["y"]
        prompt = Prompt(self.vela)
        prompt.show()
        self.vela.input("move", x + 20, y + 20, "click", "sleep", "100")
        prompt.assert_silent(0.3)
        state = self.vela.state()
        self.assertEqual(state["focusedLayer"], "vela-polkit")
        self.assertIsNone(state["focused"])

    def test_keyboard_stays_and_shortcuts_are_off(self):
        window = self.vela.open_window(400, 300)
        self.vela.wait_for(lambda s: s["focused"] == window)
        prompt = Prompt(self.vela)
        prompt.show()
        # A window opening now doesn't take the keyboard.
        other = self.vela.open_window(300, 200)
        state = self.vela.wait_for(lambda s: s.has(other))
        self.assertEqual(state["focusedLayer"], "vela-polkit")
        # Snap, Alt+F4, Alt+Tab: nothing.
        self.vela.keys("super+Left", "alt+F4", "alt+Tab")
        time.sleep(0.4)
        state = self.vela.state()
        self.assertTrue(state.has(window) and state.has(other))
        self.assertIsNone(state.window(window)["snap"])
        self.assertIsNone(state.window(other)["snap"])
        self.assertEqual(state["focusedLayer"], "vela-polkit")
        # The keyboard still belongs to the dialog.
        type_and_enter(self.vela, PASSWORD)
        self.assertEqual(prompt.read_line(), "response " + PASSWORD)
        prompt.send("done")
        prompt.wait_exit()
        # Dialog closed: the keyboard goes back to the windows, and the shortcuts too.
        state = self.vela.wait_for(lambda s: s["focused"] in (window, other) and s["focusedLayer"] is None,
                                   what="focus back to a window")
        self.vela.keys("super+Left")
        self.vela.wait_for(lambda s: s.window(state["focused"])["snap"] is not None, what="snap works again")


    def test_keyboard_move_ends_when_the_dialog_appears(self):
        window = self.vela.open_window(300, 200, decorated=True)
        x = self.vela.state().window(window)["x"]
        self.vela.keyboard_interaction("move")
        self.vela.keys("Right", "Right")
        self.vela.wait_for(lambda s: s.window(window)["x"] == x + 20, what="moving by keyboard")
        # vela-input's virtual keyboard has just gone: the seat loses its only
        # keyboard and gets one back with the next vela-input. If that happens
        # while the dialog's window opens, Qt can leave it inactive (a Qt race
        # on wl_keyboard replacement, not ours): let the seat settle first.
        time.sleep(0.5)
        # The dialog appears mid-move: the move ends as with Esc, and the keys
        # go to the dialog.
        prompt = Prompt(self.vela)
        prompt.show()
        self.vela.wait_for(lambda s: s.window(window)["x"] == x, what="the window back in place")
        # The same race the other way round: typing replaces the keyboard
        # (the seat still has the one vela.keys made), so not while the dialog
        # opens.
        time.sleep(0.5)
        type_and_enter(self.vela, PASSWORD)
        self.assertEqual(prompt.read_line(), "response " + PASSWORD)
        # Under the dialog, the window menu can't start another one. It names
        # the window: "active" is no window while the dialog has the keyboard.
        prompt.send("request 0 Password: ")
        self.vela.command(f"window {window} move")
        type_and_enter(self.vela, PASSWORD)
        self.assertEqual(prompt.read_line(), "response " + PASSWORD)
        self.assertIsNone(self.vela.state()["keyboardInteraction"])

    def test_popup_grab_and_x11_override_redirect_cannot_steal_keys(self):
        app_log = self.vela.next_client_log()
        self.vela.open_window(command=[tool("vela-pattern"), "--log-keys", "--popup", "50,50",
                                       "--popup-grab", "400", "300"])
        self.vela.wait_for_client_log(app_log, lambda text: "popup at" in text, "grabbing popup mapped")

        prompt = Prompt(self.vela)
        prompt.show()

        x11_log = None
        if os.path.exists(tool("vela-x11")) and "Xwayland not available" not in self.vela.log_text():
            display = self.vela.wait_for_log("Xwayland on DISPLAY=", lambda line: line.split("DISPLAY=")[1].split()[0])
            x11_log = os.path.join(self.vela.directory, "x11-or.log")
            with open(x11_log, "wb") as sink:
                self.vela.clients.append(subprocess.Popen(
                    [tool("vela-x11"), "--override-redirect-only", "--log-keys", "120", "80"],
                    env=dict(self.vela.client_env, DISPLAY=display), stderr=sink))
            self.vela.wait_for_client_log(x11_log, lambda text: "vela-x11: mapped" in text,
                                          "X11 override-redirect window mapped")

        type_and_enter(self.vela, PASSWORD)
        self.assertEqual(prompt.read_line(), "response " + PASSWORD)
        prompt.send("done")
        self.assertEqual(prompt.wait_exit(), 0)

        with open(app_log, encoding="utf-8", errors="replace") as log_file:
            self.assertEqual(re.findall(r"key \d+ 1$", log_file.read(), re.M), [])
        if x11_log:
            with open(x11_log, encoding="utf-8", errors="replace") as log_file:
                self.assertNotIn("vela-x11: key", log_file.read())


class PromptKeyboardReplugged(unittest.TestCase):
    """The Caps Lock warning after the last keyboard went and a mouse came
    before the next keyboard: the seat loses its keyboard capability and
    gets it back, with a new wl_keyboard for Qt and the prompt."""

    def setUp(self):
        self.vela = Session()
        self.vela.start()
        self.addCleanup(self.vela.stop)

    def test_the_warning_follows_a_new_keyboard(self):
        prompt = Prompt(self.vela)
        with self.vela.input_session() as send:
            prompt.show()
            send("sleep", KEYMAP_PAUSE)
            before = caution_pixels(self.vela.pixels())
        # That keyboard is gone. A new vela-input adds its pointer first, then
        # its keyboard: the seat drops the capability, then has it again.
        Session.input(self.vela, "sleep", KEYMAP_PAUSE, "key", "Caps_Lock", "sleep", "200")
        self.vela.wait_for(lambda _: caution_pixels(self.vela.pixels()) > before + 20,
                           what="the Caps Lock warning, with the new keyboard")
        # Again: a virtual keyboard keeps its own locks (the compositor syncs
        # real ones), so this one starts with Caps Lock off, and the warning
        # goes with it. A prompt still on the old wl_keyboard would keep it.
        Session.input(self.vela, "sleep", KEYMAP_PAUSE)
        self.vela.wait_for(lambda _: caution_pixels(self.vela.pixels()) <= before + 5,
                           what="the Caps Lock warning gone with the next keyboard")


class PromptLosesItsOutput(unittest.TestCase):
    """The monitor with the dialog goes: the request is still open, so the
    same dialog comes back where there is an output, with what was typed."""

    def setUp(self):
        self.bus = PrivateBus()
        self.vela = Session(env={"DBUS_SESSION_BUS_ADDRESS": self.bus.start()})
        self.addCleanup(self.bus.stop)
        self.vela.start()
        self.addCleanup(self.vela.stop)
        # One keyboard throughout, as in PromptTests.
        self.vela.input = self.enterContext(self.vela.input_session())

    def outputs(self, count):
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == count, what=f"{count} outputs")
        return {output["name"] for output in state["outputs"]}

    def type_half(self, prompt):
        """Show the dialog, type half of the password, return its output."""
        dialog = layer(prompt.show(), "vela-polkit")["output"]
        self.vela.input("sleep", KEYMAP_PAUSE, "type", PASSWORD[:4], "sleep", "80")
        return dialog

    def finish(self, prompt):
        type_and_enter(self.vela, PASSWORD[4:])
        self.assertEqual(prompt.read_line(), "response " + PASSWORD)
        prompt.send("done")
        self.assertEqual(prompt.wait_exit(), 0)
        self.vela.wait_for(no_prompt, what="dialog and veils gone")

    def test_the_dialog_moves_to_the_output_left(self):
        self.vela.command("test-output add 1920x1080")
        names = self.outputs(2)
        prompt = Prompt(self.vela)
        first = self.type_half(prompt)
        self.vela.command(f"test-output remove {first}")
        self.outputs(1)
        state = self.vela.wait_for(dialog_shown, what="the dialog on the other output")
        self.assertEqual({layer(state, "vela-polkit")["output"]}, names - {first})
        self.vela.wait_for(lambda s: layer(s, "vela-polkit-veil") is None, what="no veil under the dialog")
        # A new output gets its veil, as before.
        self.vela.command("test-output add 1920x1080")
        self.outputs(2)
        self.vela.wait_for(lambda s: layer(s, "vela-polkit-veil") is not None, what="a veil on the new output")
        self.finish(prompt)

    # Turned off in Settings, or by closing a laptop's lid with a monitor
    # connected. The pointer is on the output that goes: the compositor must
    # not put the dialog back there, whichever of the two it is.
    def leave_disabled(self, name):
        self.vela.command("test-output add 1920x1080")
        names = self.outputs(2)
        output = next(o for o in self.vela.state()["outputs"] if o["name"] == name)
        self.vela.input("move", output["x"] + 100, output["y"] + 100, "sleep", "80")
        prompt = Prompt(self.vela)
        self.assertEqual(self.type_half(prompt), name)
        self.vela.randr("--output", name, "--off")
        self.vela.wait_for(lambda s: dialog_shown(s) and {layer(s, "vela-polkit")["output"]} == names - {name},
                           what="the dialog on the output still on")
        self.finish(prompt)

    def test_the_dialog_leaves_the_first_output_when_disabled(self):
        self.leave_disabled("HEADLESS-1")

    def test_the_dialog_leaves_the_second_output_when_disabled(self):
        self.leave_disabled("HEADLESS-2")

    def test_the_dialog_waits_for_an_output(self):
        prompt = Prompt(self.vela)
        self.vela.command(f"test-output remove {self.type_half(prompt)}")
        self.outputs(0)
        prompt.assert_silent()
        self.assertIsNone(prompt.process.poll())
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(dialog_shown, what="the dialog on the new output")
        self.finish(prompt)

    def test_the_dialog_survives_its_output_dropping_for_a_moment(self):
        # The prompt hears of both changes at once, and Qt puts the dialog back
        # where it was: the veil just created or removed on the other output is
        # replaced. The new one must not take the old one's surface. How the
        # events are split varies, so more than once.
        self.vela.command("test-output add 1920x1080")
        for _ in range(8):
            state = self.vela.wait_for(lambda s: len(s["outputs"]) == 2 and no_prompt(s), what="two outputs")
            second = max(state["outputs"], key=lambda output: output["x"])
            self.vela.input("move", second["x"] + 100, second["y"] + 100, "sleep", "20")
            prompt = Prompt(self.vela)
            self.assertEqual(layer(prompt.show(), "vela-polkit")["output"], second["name"])
            prompt.process.send_signal(signal.SIGSTOP)
            try:
                self.vela.command(f"test-output remove {second['name']}")
                self.outputs(1)
                self.vela.command("test-output add 1920x1080")
                self.outputs(2)
                time.sleep(0.05)
            finally:
                prompt.process.send_signal(signal.SIGCONT)
            self.vela.wait_for(lambda s: dialog_shown(s) and layer(s, "vela-polkit-veil")
                               and layer(s, "vela-polkit-veil")["output"] != layer(s, "vela-polkit")["output"],
                               what="the dialog, and a veil on the other output")
            prompt.send("done")
            self.assertEqual(prompt.wait_exit(), 0)

    def test_a_withdrawn_request_ends_without_outputs(self):
        prompt = Prompt(self.vela)
        self.vela.command(f"test-output remove {layer(prompt.show(), 'vela-polkit')['output']}")
        self.outputs(0)
        prompt.send("cancel")
        self.assertEqual(prompt.wait_exit(), 0)


class KeyboardWithoutTheDialog(unittest.TestCase):
    """While the dialog changes output the keyboard goes to nobody: what the
    user is typing is a password. SIGSTOP keeps the prompt from showing it
    again, and the wait as long as the test needs."""

    def setUp(self):
        self.bus = PrivateBus()
        self.vela = Session(env={"DBUS_SESSION_BUS_ADDRESS": self.bus.start()})
        self.addCleanup(self.bus.stop)
        self.vela.start()
        self.addCleanup(self.vela.stop)
        self.vela.input = self.enterContext(self.vela.input_session())
        self.app_log = self.vela.next_client_log()
        self.window = self.vela.open_window(command=[tool("vela-pattern"), "--log-keys", "400", "300"])
        self.vela.wait_for(lambda s: s["focused"] == self.window, what="the window with the keyboard")
        self.prompt = Prompt(self.vela)
        self.addCleanup(self.resume)

    def resume(self):
        if self.prompt.process.poll() is None:
            self.prompt.process.send_signal(signal.SIGCONT)

    def keys(self):
        with open(self.app_log, encoding="utf-8", errors="replace") as log_file:
            return re.findall(r"key \d+ 1$", log_file.read(), re.M)

    def lose_the_dialog(self, spare):
        if spare:
            self.vela.command("test-output add 1920x1080")
            self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two outputs")
        output = layer(self.prompt.show(), "vela-polkit")["output"]
        self.vela.input("sleep", KEYMAP_PAUSE, "type", PASSWORD[:4], "sleep", "80")
        self.prompt.process.send_signal(signal.SIGSTOP)
        self.vela.command(f"test-output remove {output}")
        self.vela.wait_for(lambda s: len(s["outputs"]) == (1 if spare else 0) and layer(s, "vela-polkit") is None,
                           what="the dialog gone with its output")

    def answer(self):
        """The dialog is back, with the four letters typed before."""
        self.vela.wait_for(dialog_shown, what="the dialog back")
        type_and_enter(self.vela, PASSWORD[4:])
        self.assertEqual(self.prompt.read_line(), "response " + PASSWORD)
        self.assertEqual(self.keys(), [])
        self.prompt.send("done")
        self.assertEqual(self.prompt.wait_exit(), 0)
        # Only now is it the window's again, with the shortcuts.
        self.vela.wait_for(lambda s: s["focused"] == self.window, what="the window with the keyboard again")
        self.vela.input("type", "x", "sleep", "80")
        self.assertEqual(len(self.keys()), 1)

    def renew(self):
        """The compositor waits 2 seconds, however slow the host is: another
        output starts them again."""
        count = len(self.vela.state()["outputs"])
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: len(s["outputs"]) == count + 1, what="another output")

    # Each step within the compositor's 2 seconds, so one thing at a time.
    def test_no_window_gets_keys_while_the_dialog_moves(self):
        self.lose_the_dialog(spare=True)
        self.vela.input("type", "secret", "sleep", "40")
        self.assertIsNone(self.vela.state()["focused"])
        self.resume()
        self.answer()

    def test_a_new_or_clicked_window_gets_no_keys(self):
        self.lose_the_dialog(spare=True)
        x, y = (self.vela.state().window(self.window)[axis] for axis in "xy")
        self.vela.input("move", x + 20, y + 100, "click", "sleep", "20", "type", "secret", "sleep", "40")
        self.assertIsNone(self.vela.state()["focused"])
        self.renew()
        other_log = self.vela.next_client_log()
        # Not open_window(), which waits for the end of the animation too.
        with open(other_log, "w") as log_file:
            self.vela.clients.append(subprocess.Popen([tool("vela-pattern"), "--log-keys", "300", "200"],
                                                      env=self.vela.client_env, stdout=log_file,
                                                      stderr=subprocess.STDOUT))
        state = self.vela.wait_for(lambda s: len(s.windows) == 2, what="the new window")
        other = next(window["id"] for window in state.windows if window["id"] != self.window)
        self.renew()
        self.vela.input("type", "secret", "sleep", "40")
        self.assertIsNone(self.vela.state()["focused"])
        self.resume()
        self.vela.wait_for(dialog_shown, what="the dialog back")
        with open(other_log, encoding="utf-8", errors="replace") as log_file:
            self.assertNotRegex(log_file.read(), r"key \d+ 1")
        self.vela.close_window(other)
        self.answer()

    def test_shortcuts_stay_off_while_the_dialog_moves(self):
        desktops = self.vela.state()["workspaces"]
        self.lose_the_dialog(spare=True)
        self.vela.input("key", "super+ctrl+d", "sleep", "40")
        self.assertEqual(self.vela.state()["workspaces"], desktops)
        self.resume()
        self.answer()
        # The same keys do something without the dialog.
        self.vela.input("key", "super+ctrl+d", "sleep", "40")
        self.vela.wait_for(lambda s: s["workspaces"] == desktops + 1, what="a new desktop")

    def test_touch_shortcuts_stay_off_while_the_dialog_moves(self):
        shell = self.vela.fake_shell()

        def swipe_from_left():
            self.vela.touch("screen", "down", 0, 0, 0.5)
            self.vela.touch("screen", "move", 0, 0.15, 0.5)
            self.vela.touch("screen", "up", 0)
            shell.barrier()
            return shell.received("task-view")

        self.lose_the_dialog(spare=True)
        self.vela.touch("add", "screen")
        self.assertEqual(swipe_from_left(), [])
        self.resume()
        self.answer()
        self.assertEqual(swipe_from_left(), ["task-view"])

    def open_panel(self, name, *options):
        panel = subprocess.Popen([tool("vela-panel"), "menu", "--namespace", name, *options],
                                 env=self.vela.client_env, stdin=subprocess.PIPE, stderr=self.vela.log)
        self.addCleanup(panel.stdin.close)
        self.vela.clients.append(panel)
        self.vela.wait_for(lambda s: layer(s, name), what=f"the panel {name}")
        return panel

    def close_panel(self, panel, name):
        panel.kill()
        panel.wait()
        self.vela.wait_for(lambda s: layer(s, name) is None, what=f"no panel {name}")

    def open_modal_panel(self):
        panel = self.open_panel("vela-panel", "--modal")
        state = self.vela.state()
        self.assertEqual(layer(state, "vela-panel")["keyboard"], 1)
        self.assertIsNone(state["focusedLayer"])
        return panel

    def lose_the_dialog_over_a_panel(self):
        """The panel had the keyboard before the dialog, on the output left."""
        self.open_panel("start")
        self.vela.wait_for(lambda s: s["focusedLayer"] == "start", what="the panel with the keyboard")
        self.vela.command("test-output add 1920x1080")
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two outputs")
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        self.vela.input("move", second["x"] + 100, second["y"] + 100, "sleep", "80")
        self.assertEqual(layer(self.prompt.show(), "vela-polkit")["output"], "HEADLESS-2")
        self.prompt.process.send_signal(signal.SIGSTOP)
        self.vela.command("test-output remove HEADLESS-2")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 1 and layer(s, "vela-polkit") is None,
                           what="the dialog gone with its output")

    def keyboard_after_the_dialog(self, name):
        """The dialog comes back, is answered, and the panel gets the keyboard."""
        self.resume()
        self.vela.wait_for(dialog_shown, what="the dialog back")
        self.prompt.send("done")
        self.assertEqual(self.prompt.wait_exit(), 0)
        self.vela.wait_for(lambda s: s["focusedLayer"] == name, what=f"the panel {name} with the keyboard")
        self.assertEqual(self.keys(), [])

    def test_another_overlay_gets_no_keys(self):
        self.lose_the_dialog(spare=True)
        panel = self.open_modal_panel()
        panel.kill()
        panel.wait()
        self.resume()
        self.answer()

    def test_the_hold_survives_a_second_overlay_losing_its_output(self):
        self.lose_the_dialog(spare=True)
        panel = self.open_modal_panel()
        output = self.vela.state().output["name"]
        self.vela.command(f"test-output remove {output}")
        self.vela.wait_for(lambda s: not s["outputs"], what="the last output gone")
        panel.wait(timeout=5 * TIME_SCALE)
        self.vela.input("type", "secret", "sleep", "40")
        self.assertIsNone(self.vela.state()["focused"])
        self.assertEqual(self.keys(), [])
        self.renew()
        self.resume()
        self.answer()

    def test_an_overlay_opened_meanwhile_gets_the_keyboard_afterwards(self):
        self.lose_the_dialog(spare=True)
        self.open_panel("overlay", "--overlay")
        self.assertIsNone(self.vela.state()["focusedLayer"])
        self.renew()
        self.keyboard_after_the_dialog("overlay")

    def test_the_overlay_waiting_does_not_pass_a_newer_one(self):
        self.lose_the_dialog(spare=True)
        self.open_panel("overlay", "--overlay")
        self.renew()
        self.resume()
        self.vela.wait_for(dialog_shown, what="the dialog back")
        self.open_panel("newer", "--overlay")
        self.vela.wait_for(lambda s: s["focusedLayer"] == "newer", what="the newer overlay with the keyboard")
        self.prompt.send("done")
        self.assertEqual(self.prompt.wait_exit(), 0)
        panel = self.open_panel("start")
        self.vela.wait_for(lambda s: s["focusedLayer"] == "start", what="the panel with the keyboard")
        self.close_panel(panel, "start")
        self.vela.wait_for(lambda s: s["focusedLayer"] is not None, what="an overlay with the keyboard")
        self.assertEqual(self.vela.state()["focusedLayer"], "newer")

    def test_an_overlay_gets_the_keyboard_if_the_dialog_does_not_return(self):
        self.lose_the_dialog(spare=True)
        self.open_panel("overlay", "--overlay")
        self.assertIsNone(self.vela.state()["focusedLayer"])
        self.vela.wait_for(lambda s: s["focusedLayer"] == "overlay", timeout=4, what="the overlay with the keyboard")
        # The dialog still takes it when it is back, however late.
        self.keyboard_after_the_dialog("overlay")

    def test_the_panel_before_the_dialog_gets_the_keyboard_back(self):
        self.lose_the_dialog_over_a_panel()
        self.keyboard_after_the_dialog("start")

    def test_an_overlay_closed_meanwhile_leaves_the_keyboard_to_the_panel(self):
        self.lose_the_dialog_over_a_panel()
        self.renew()
        overlay = self.open_panel("overlay", "--overlay")
        self.assertIsNone(self.vela.state()["focusedLayer"])
        self.close_panel(overlay, "overlay")
        self.renew()
        self.keyboard_after_the_dialog("start")

    def test_an_overlay_gone_under_the_windows_leaves_the_keyboard_to_the_panel(self):
        self.lose_the_dialog_over_a_panel()
        self.renew()
        overlay = self.open_panel("overlay", "--overlay", "--sink")
        self.assertIsNone(self.vela.state()["focusedLayer"])
        overlay.stdin.write(b"\n")
        overlay.stdin.flush()
        self.vela.wait_for(lambda s: layer(s, "overlay")["layer"] == 1, what="the overlay in the bottom layer")
        self.renew()
        self.keyboard_after_the_dialog("start")

    def test_the_panel_gets_the_keyboard_after_the_overlay(self):
        self.lose_the_dialog_over_a_panel()
        self.renew()
        overlay = self.open_panel("overlay", "--overlay")
        self.renew()
        self.keyboard_after_the_dialog("overlay")
        self.close_panel(overlay, "overlay")
        self.vela.wait_for(lambda s: s["focusedLayer"] == "start", what="the panel with the keyboard again")
        self.assertEqual(self.keys(), [])

    def test_a_stalled_compositor_still_hears_the_prompt(self):
        # A modeset can take longer than the limit: the prompt gets its turn.
        self.lose_the_dialog(spare=False)
        self.renew()
        self.vela.process.send_signal(signal.SIGSTOP)
        try:
            time.sleep(2.3)
        finally:
            self.vela.process.send_signal(signal.SIGCONT)
        # The grace period starts on wakeup, with the prompt still stopped.
        self.vela.input("key", "x")
        self.assertIsNone(self.vela.state()["focused"])
        self.assertEqual(self.keys(), [])
        self.resume()
        self.answer()
        # Not even for a moment did the window have the keyboard before.
        self.assertNotIn("didn't come back on another output", self.vela.log_text())

    def test_no_window_gets_keys_without_outputs(self):
        self.lose_the_dialog(spare=False)
        # Longer than the limit there is with an output.
        time.sleep(2.5)
        self.vela.input("type", "secret", "sleep", "80")
        self.assertEqual(self.keys(), [])
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 1, what="an output back")
        self.vela.input("type", "secret", "sleep", "80")
        self.assertEqual(self.keys(), [])
        self.resume()
        self.answer()

    def test_the_keyboard_comes_back_if_the_prompt_ends(self):
        # Without outputs there is no limit: only the prompt's end does it.
        self.lose_the_dialog(spare=False)
        self.assertIsNone(self.vela.state()["focused"])
        self.prompt.process.kill()
        self.prompt.process.wait()
        self.vela.wait_for(lambda s: s["focused"] == self.window, what="the window with the keyboard")
        self.vela.input("type", "x", "sleep", "80")
        self.assertEqual(len(self.keys()), 1)

    def test_a_discarded_key_stays_out_of_keyboard_enter_until_released(self):
        self.lose_the_dialog(spare=False)
        self.vela.input("keydown", "a")
        with open(self.app_log, encoding="utf-8", errors="replace") as log_file:
            log_file.seek(0, os.SEEK_END)
            self.prompt.process.kill()
            self.prompt.process.wait()
            self.vela.wait_for(lambda s: s["focused"] == self.window, what="the window with the keyboard")
            # A fresh press of the same key (KEY_A = 30) must work normally.
            self.vela.input("keyup", "a", "keydown", "a")
            self.vela.wait_for_client_log(self.app_log, lambda text: "key 30 1" in text, "the fresh press")
            events = log_file.read()
        self.vela.input("keyup", "a")
        self.assertIn("keyboard-enter\n", events)
        self.assertNotRegex(events, r"keyboard-enter \d")
        self.assertEqual(re.findall(r"key \d+ [01]$", events, re.M), ["key 30 1"])

    def test_the_keyboard_comes_back_if_the_dialog_does_not(self):
        self.lose_the_dialog(spare=True)
        self.assertIsNone(self.vela.state()["focused"])
        self.vela.wait_for(lambda s: s["focused"] == self.window, timeout=4, what="the window with the keyboard")
        self.vela.input("type", "x", "sleep", "80")
        self.assertEqual(len(self.keys()), 1)


class PromptOnTwoOutputs(unittest.TestCase):
    def test_dialog_under_the_pointer_and_veils_elsewhere(self):
        with PrivateBus() as bus, Session(scale="HEADLESS-1=1,HEADLESS-2=1",
                                         env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela:
            vela.client_env["WAYLAND_DEBUG"] = "client"
            vela.command("test-output add 1920x1080")
            state = vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two outputs")
            second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
            vela.input("move", second["x"] + 100, second["y"] + 100)
            prompt = Prompt(vela)
            state = prompt.show()
            self.assertEqual(layer(state, "vela-polkit")["output"], "HEADLESS-2")
            # The prompt knows where the dialog is when the surface enters
            # the output: the veils settle right after.
            def veils(s):
                return sorted(item["output"] for item in s["layers"]
                              if item["namespace"] == "vela-polkit-veil" and item["mapped"])
            vela.wait_for(lambda s: veils(s) == ["HEADLESS-1"], what="a veil only on the other output")
            for scope, output in (("vela-polkit", ""), ("vela-polkit-veil", "HEADLESS-1")):
                trace = vela.log_text()
                self.assertRegex(trace, rf'watch_layer\(new id vela_surface_watch_v1[@#]\d+, "{scope}", "{output}"\)')
                role = re.search(r'get_layer_surface\(new id zwlr_layer_surface_v1[@#]\d+, '
                                 rf'wl_surface([@#]\d+).*?"{scope}"', trace)
                self.assertIsNotNone(role)
                surface = re.escape(role[1])
                self.assertRegex(trace, rf'vela_surface_watch_v1[@#]\d+\.surface\(wl_surface{surface}\)')
                effect = re.search(r'get_background_effect\(new id ext_background_effect_surface_v1'
                                   rf'([@#]\d+), wl_surface{surface}\)', trace)
                self.assertIsNotNone(effect)
                self.assertRegex(trace, rf'ext_background_effect_surface_v1{re.escape(effect[1])}'
                                        r'\.set_blur_region\(wl_region')
            prompt.send("done")
            prompt.wait_exit()
            vela.wait_for(no_prompt, what="dialog and veils gone")


class PromptLosesTheVeil(unittest.TestCase):
    def test_the_dialog_works_after_the_other_output_goes_mid_fade(self):
        # The veil is still fading in when its output goes: no more frame
        # callbacks. A FIFO present would wait for one for ever, and the
        # dialog with it, holding the keyboard.
        with PrivateBus() as bus, Session(env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela:
            for delay in (0.08, 0.15, 0.2):
                with self.subTest(delay=delay):
                    vela.command("test-output add 1920x1080")
                    state = vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two outputs")
                    names = {output["name"] for output in state["outputs"]}
                    prompt = Prompt(vela)
                    dialog = layer(prompt.show(), "vela-polkit")["output"]
                    time.sleep(delay)
                    vela.command(f"test-output remove {(names - {dialog}).pop()}")
                    vela.wait_for(lambda s: len(s["outputs"]) == 1, what="the veil's output gone")
                    type_and_enter(vela, PASSWORD)
                    self.assertEqual(prompt.read_line(), "response " + PASSWORD)
                    prompt.send("done")
                    self.assertEqual(prompt.wait_exit(), 0)


class PromptAcrossARestart(unittest.TestCase):
    """The compositor goes away under the prompt: the prompt ends by itself,
    without crashing in Qt or Vulkan, and answers nothing."""

    def test_the_prompt_ends_with_its_compositor(self):
        with PrivateBus() as bus, Session(supervise=True, env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela:
            # With a veil, a second Vulkan window.
            vela.command("test-output add 1920x1080")
            vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two outputs")
            # What the supervised compositor gives its children.
            prompt = Prompt(vela, QT_WAYLAND_RECONNECT="1")
            prompt.show()
            vela.wait_for(lambda s: layer(s, "vela-polkit-veil"), what="the veil")
            child = child_compositor(vela.process.pid)
            self.assertIsNotNone(child)
            self.assertGreater(child, 1)
            os.kill(child, signal.SIGKILL)  # only this disposable supervisor's child
            self.assertGreaterEqual(prompt.wait_exit(10), 0, vela.log_text()[-2500:])  # negative: a signal
            self.assertEqual(prompt.process.stdout.read(), b"")
            # The next compositor starts clean, and a new prompt works there.
            vela.wait_for_log("vela-supervise: restarting it")
            vela.wait_for(no_prompt, timeout=15, reconnect=True, what="no prompt after the restart")
            prompt = Prompt(vela, QT_WAYLAND_RECONNECT="1")
            prompt.show()
            type_and_enter(vela, PASSWORD)
            self.assertEqual(prompt.read_line(), "response " + PASSWORD)
            prompt.send("done")
            self.assertEqual(prompt.wait_exit(), 0)


@unittest.skipUnless(dbus and shutil.which("dbus-daemon"), "needs dbus-python and dbus-daemon")
class AgentTests(unittest.TestCase):
    """The real agent, started by the compositor, with a fake polkitd."""

    def start(self, reject=False, language=None, backend=None, supervise=False):
        # The system bus of the test: polkitd's, owned by fake_polkitd.py.
        self.bus = PrivateBus()
        self.address = self.bus.start()
        # Cleanups, unlike tearDown, run all, also when one of them fails.
        self.addCleanup(self.bus.stop)
        self.start_polkitd(reject, backend)
        self.config = tempfile.mkdtemp(prefix="vela-polkit-test-")
        self.addCleanup(shutil.rmtree, self.config, ignore_errors=True)
        if language:
            os.makedirs(os.path.join(self.config, "vela"))
            with open(os.path.join(self.config, "vela", "vela.conf"), "w") as conf:
                conf.write(f"language={language}\n")
        self.vela = Session(supervise=supervise, env={
            "VELA_POLKIT_AGENT": AGENT,
            "VELA_POLKIT_TEST_PASSWORD": PASSWORD,
            "DBUS_SYSTEM_BUS_ADDRESS": self.address,
            "XDG_SESSION_ID": "vela-test",
            "XDG_CONFIG_HOME": self.config,
        })
        self.vela.start()
        self.addCleanup(self.vela.stop)
        self.connect_control()

    def start_polkitd(self, reject=False, backend=None):
        self.fake = subprocess.Popen([sys.executable, os.path.join(HERE, "fake_polkitd.py"), self.address]
                                     + (["--reject"] if reject else [])
                                     + (["--backend", backend] if backend else []), stdout=subprocess.PIPE,
                                     start_new_session=True)
        self.addCleanup(self.fake.stdout.close)
        self.addCleanup(stop_process_group, self.fake)
        self.assertEqual(self.fake.stdout.readline().strip(), b"ready")

    def connect_control(self):
        # A proxy follows the owner it found: a new fake polkitd needs a new one.
        connection = dbus.bus.BusConnection(self.address)
        self.control = dbus.Interface(connection.get_object("org.vela.Test", "/org/vela/Test"), "org.vela.Test")

    def registrations(self, count=1, timeout=8.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            found = [tuple(str(x) for x in r) for r in self.control.Registrations()]
            if len(found) >= count:
                return found
            time.sleep(0.05)
        raise TimeoutError(f"{count} registrations expected\n{self.vela.log_text()[-2500:]}")

    def begin(self, cookie):
        self.control.Begin(cookie, "org.vela.test.action", "Authentication is required to test Vela",
                           "dialog-password", {"polkit.subject-pid": str(os.getpid())},
                           dbus.Array([dbus.UInt32(os.getuid())], signature="u"))

    def result(self, cookie, timeout=5.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            value = str(self.control.Result(cookie))
            if value != "pending":
                return value
            time.sleep(0.05)
        return "pending"

    def child_named(self, prefix, parent):
        for pid in os.listdir("/proc"):
            if not pid.isdigit():
                continue
            try:
                with open(f"/proc/{pid}/comm") as comm:
                    name = comm.read().strip()
                with open(f"/proc/{pid}/stat") as stat:
                    ppid = int(stat.read().rsplit(")", 1)[1].split()[1])
            except OSError:
                continue
            if name.startswith(prefix) and ppid == parent:
                return int(pid)
        return None

    def agent_pid(self):
        return self.child_named("vela-polkit-age", self.vela.process.pid)

    def test_registers_for_the_session_in_vela_language(self):
        self.start(language="it")
        kind, session, locale, path = self.registrations()[0]
        self.assertEqual(kind, "unix-session")
        self.assertTrue(session)
        self.assertEqual(locale, "it_IT.UTF-8")
        self.assertEqual(path, "/org/vela/PolkitAgent")

    def test_authorize_after_a_wrong_password(self):
        self.start()
        self.registrations()
        self.begin("c1")
        self.vela.wait_for(dialog_shown, timeout=8, what="the dialog")
        type_and_enter(self.vela, "wrong")
        time.sleep(0.6)  # the test session answers after 300 ms
        self.assertEqual(self.result("c1", timeout=0.1), "pending")
        type_and_enter(self.vela, PASSWORD)
        self.assertEqual(self.result("c1"), "ok")
        self.vela.wait_for(no_prompt, what="the prompt gone")

    def test_user_says_no(self):
        self.start()
        self.registrations()
        self.begin("c1")
        self.vela.wait_for(dialog_shown, timeout=8, what="the dialog")
        self.vela.input("sleep", KEYMAP_PAUSE, "key", "Escape", "sleep", "80")
        self.assertIn("Cancelled", self.result("c1"))
        self.vela.wait_for(no_prompt, what="the prompt gone")

    def test_polkit_withdraws_the_request(self):
        self.start()
        self.registrations()
        self.begin("c1")
        self.vela.wait_for(dialog_shown, timeout=8, what="the dialog")
        self.control.Cancel("c1")
        # polkitd doesn't look at the answer to a request it withdrew: it just
        # mustn't be an authorization.
        self.assertTrue(self.result("c1").startswith("error:"))
        self.vela.wait_for(no_prompt, what="the prompt gone")

    def test_requests_are_queued(self):
        self.start()
        self.registrations()
        self.begin("c1")
        self.begin("c2")
        self.vela.wait_for(dialog_shown, timeout=8, what="the first dialog")
        prompts = [item for item in self.vela.state()["layers"] if item["namespace"] == "vela-polkit"]
        self.assertEqual(len(prompts), 1)
        type_and_enter(self.vela, PASSWORD)
        self.assertEqual(self.result("c1"), "ok")
        self.assertEqual(self.result("c2", timeout=0.1), "pending")
        # The second dialog: the first must have finished fading.
        self.vela.wait_for(lambda s: dialog_shown(s) and len(
            [i for i in s["layers"] if i["namespace"] == "vela-polkit"]) == 1, timeout=8, what="the second dialog")
        time.sleep(0.4)
        type_and_enter(self.vela, PASSWORD)
        self.assertEqual(self.result("c2"), "ok")

    def test_crashed_dialog_counts_as_no(self):
        self.start()
        self.registrations()
        agent = self.agent_pid()
        self.begin("c1")
        self.vela.wait_for(dialog_shown, timeout=8, what="the dialog")
        prompt = self.child_named("vela-polkit-pro", agent)
        self.assertIsNotNone(prompt)
        os.kill(prompt, signal.SIGKILL)
        self.assertIn("Cancelled", self.result("c1"))
        # The agent is still there, and the next request works.
        self.assertEqual(self.agent_pid(), agent)
        self.begin("c2")
        self.vela.wait_for(dialog_shown, timeout=8, what="the next dialog")
        type_and_enter(self.vela, PASSWORD)
        self.assertEqual(self.result("c2"), "ok")

    def test_test_mode_refuses_a_real_polkitd(self):
        # A private bus, but an authority that isn't the fake one: the test
        # password must not take the place of the session's agent.
        self.start(backend="js")
        self.vela.wait_for_log("works only with the tests' fake polkitd")
        time.sleep(0.5)
        self.assertEqual(self.control.Registrations(), [])

    def test_restarted_after_a_crash(self):
        self.start()
        self.registrations()
        pid = self.agent_pid()
        self.assertIsNotNone(pid)
        os.kill(pid, signal.SIGSEGV)
        self.registrations(count=2)
        self.assertIn("restarting it", self.vela.log_text())

    def test_a_compositor_restart_ends_the_request(self):
        # The agent and its prompt go with the compositor; the next one
        # starts a new agent, whose prompt works.
        self.start(supervise=True)
        self.registrations()
        child = child_compositor(self.vela.process.pid)
        self.assertIsNotNone(child)
        self.assertGreater(child, 1)
        agent = self.child_named("vela-polkit-age", child)
        self.assertIsNotNone(agent)
        self.begin("c1")
        self.vela.wait_for(dialog_shown, timeout=8, what="the dialog")
        prompt = self.child_named("vela-polkit-pro", agent)
        self.assertIsNotNone(prompt)
        os.kill(child, signal.SIGKILL)  # only this disposable supervisor's child
        self.registrations(count=2, timeout=15)
        self.assertNotIn(self.result("c1"), ("ok", "pending"))
        self.vela.wait_for(no_prompt, timeout=8, reconnect=True, what="no prompt after the restart")
        self.vela.wait_for(lambda _: not os.path.exists(f"/proc/{prompt}"), read_state=False,
                           what="the first prompt's process gone")
        self.begin("c2")
        self.vela.wait_for(dialog_shown, timeout=8, what="the next dialog")
        type_and_enter(self.vela, PASSWORD)
        self.assertEqual(self.result("c2"), "ok")

    def test_registers_again_when_polkitd_restarts(self):
        # libpolkit-agent-1 registers again when polkitd's name comes back
        # (§4.1): the same process, not one restarted by the compositor.
        self.start(language="it")
        self.registrations()
        agent = self.agent_pid()
        self.assertIsNotNone(agent)
        stop_process_group(self.fake)
        self.start_polkitd()
        self.connect_control()
        registrations = self.registrations()
        self.assertEqual(len(registrations), 1, registrations)
        kind, _, locale, path = registrations[0]
        self.assertEqual((kind, locale, path), ("unix-session", "it_IT.UTF-8", "/org/vela/PolkitAgent"))
        self.assertEqual(self.agent_pid(), agent)
        # And the new polkitd's requests get answered.
        self.begin("c1")
        self.vela.wait_for(dialog_shown, timeout=8, what="the dialog")
        type_and_enter(self.vela, PASSWORD)
        self.assertEqual(self.result("c1"), "ok")
        # A second registration may come late: still only the one.
        registrations = self.control.Registrations()
        self.assertEqual(len(registrations), 1, registrations)

    def test_not_restarted_when_another_agent_is_registered(self):
        self.start(reject=True)
        self.registrations()
        self.vela.wait_for_log("exited (code 2)")
        time.sleep(1.0)
        self.assertEqual(len(self.registrations()), 1)


if __name__ == "__main__":
    unittest.main()
