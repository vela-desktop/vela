# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Trust boundaries of a running compositor: the command socket and the
screen lock (docs/security-model.md)."""

import json
import os
import re
import shutil
import socket
import stat
import subprocess
import time
import unittest

from harness import Session, tool


class CommandSocket(unittest.TestCase):
    def test_socket_is_private_to_the_user(self):
        with Session() as vela:
            info = os.stat(vela.socket_path)
            self.assertTrue(stat.S_ISSOCK(info.st_mode))
            self.assertEqual(stat.S_IMODE(info.st_mode), 0o600)
            self.assertEqual(info.st_uid, os.geteuid())

    def test_test_commands_need_an_explicit_opt_in(self):
        with Session(env={"VELA_TEST_COMMANDS": "0"}) as vela:
            outputs = len(vela.state()["outputs"])
            vela.command("test-output add 1280x720")
            vela.command("test-power off")
            vela.wait_for_log("Refused a test-only command")
            time.sleep(0.2)
            state = vela.state()
            self.assertEqual(len(state["outputs"]), outputs)
            self.assertTrue(all(output["powered"] for output in state["outputs"]))

    def test_test_commands_work_when_enabled(self):
        with Session() as vela:
            outputs = len(vela.state()["outputs"])
            vela.command("test-output add 1280x720")
            vela.wait_for(lambda s: len(s["outputs"]) == outputs + 1, what="the test output")

    def test_connections_are_bounded(self):
        with Session() as vela:
            idle = []
            try:
                for _ in range(32):
                    connection = socket.socket(socket.AF_UNIX)
                    connection.connect(vela.socket_path)
                    idle.append(connection)
                # One more is accepted by the kernel, then closed unanswered.
                with socket.socket(socket.AF_UNIX) as extra:
                    extra.connect(vela.socket_path)  # blocking: waits for backlog room
                    extra.settimeout(5)
                    try:
                        extra.sendall(b"state\n")
                        answer = extra.recv(65536)
                    except (BrokenPipeError, ConnectionResetError):
                        answer = b""  # closed with the line still unread
                    self.assertEqual(answer, b"")
                vela.wait_for_log("connections already open")
            finally:
                for connection in idle:
                    connection.close()
            # Once they are gone, new connections are served again.
            time.sleep(0.3)
            vela.wait_for(lambda s: "outputs" in s, what="a connection after the others closed")


class Lock(unittest.TestCase):
    def test_only_the_launched_locker_can_take_a_vela_lock(self):
        # Locked by Vela, with no locker registered (it exits at once): a
        # client Vela did not launch must not get the lock, or it could
        # unlock the desktop.
        with Session(env={"VELA_LOCK": "exit 1"}) as vela:
            window = vela.open_window()
            vela.wait_for(lambda s: s["focused"] == window)
            vela.command("lock")
            vela.wait_for(lambda s: s["locked"], what="locked without a locker")
            intruder = subprocess.run([tool("vela-testlock"), "100"], env=vela.client_env,
                                      capture_output=True, text=True, timeout=10)
            self.assertIn("the compositor refused the lock", intruder.stderr)
            self.assertNotIn("unlocked", intruder.stderr)
            vela.wait_for_log("refusing a lock from a client Vela did not launch")
            state = vela.state()
            self.assertTrue(state["locked"])
            self.assertIsNone(state["focused"])
            image = vela.pixels()
            self.assertEqual(image.at(image.width // 2, image.height // 2), (0, 0, 0))

    def test_watch_lock_says_when_the_desktop_is_hidden(self):
        # The shell holds logind's sleep delay until this line says hidden
        # (docs/start-menu.md §7.1): only once every output has shown the
        # black backdrop, whether or not the locker is up, one plugged in
        # while locked included.
        with Session(env={"VELA_LOCK": "exit 1"}) as vela:
            vela.open_window()
            with socket.socket(socket.AF_UNIX) as watcher:
                watcher.connect(vela.socket_path)
                watcher.settimeout(5)
                watcher.sendall(b"watch lock\n")
                reader = watcher.makefile("rb")
                self.assertEqual(json.loads(reader.readline()), {"locked": False, "hidden": False})
                vela.command("lock")
                # Locked is said at once, before the outputs turn black.
                self.assertEqual(json.loads(reader.readline()), {"locked": True, "hidden": False})
                self.assertEqual(json.loads(reader.readline()), {"locked": True, "hidden": True})
                image = vela.pixels()
                self.assertEqual(image.at(image.width // 2, image.height // 2), (0, 0, 0))
                # "lock-state" answers with the state now, told apart from
                # the watched lines.
                watcher.sendall(b"lock-state\n")
                self.assertEqual(json.loads(reader.readline()),
                                 {"answer": "lock", "state": {"locked": True, "hidden": True}})
                # An output plugged in while locked: not hidden until it has
                # drawn the black backdrop too. Hidden false, then true again
                # (a headless output draws at once: the watcher may see only
                # the last); without the output waited for, no line at all.
                vela.command("test-output add 1280x720")
                state = json.loads(reader.readline())
                while not state["hidden"]:
                    self.assertTrue(state["locked"])
                    state = json.loads(reader.readline())
                self.assertEqual(state, {"locked": True, "hidden": True})

    def test_unlocked_session_still_accepts_a_client_lock(self):
        # Nothing to bypass while unlocked: a client (swaylock, say) may lock,
        # and only unlocks what it locked itself.
        with Session() as vela:
            locker = subprocess.run([tool("vela-testlock"), "300"], env=vela.client_env,
                                    capture_output=True, text=True, timeout=10)
            self.assertIn("vela-testlock: locked", locker.stderr)
            vela.wait_for(lambda s: not s["locked"], what="unlocked by the same client")

    def test_workspace_commands_are_refused_while_locked(self):
        with Session(lock_hold_ms=1500) as vela:
            vela.open_window()
            vela.command("workspace new switch")
            vela.wait_for(lambda s: s["workspaces"] == 2 and s["workspace"] == 1, what="second workspace")
            vela.command("lock")
            vela.wait_for(lambda s: s["locked"], what="locked")
            vela.command("workspace close 1")
            time.sleep(0.2)
            state = vela.state()
            self.assertEqual(state["workspaces"], 2)
            self.assertEqual(state["workspace"], 1)
            vela.wait_for(lambda s: not s["locked"], timeout=6, what="unlocked")
            state = vela.state()
            self.assertEqual(state["workspaces"], 2)
            self.assertEqual(state["workspace"], 1)

    def test_popup_grab_does_not_hold_keyboard_across_lock_or_prompt(self):
        def pressed_keys(path):
            with open(path, encoding="utf-8", errors="replace") as log_file:
                return re.findall(r"key (\d+) 1$", log_file.read(), re.M)

        # Lock screen: a grabbing popup must yield keyboard focus immediately.
        with Session(lock_hold_ms=4000, env={"VELA_TESTLOCK_LOG_KEYBOARD": "1"}) as vela, \
                vela.input_session() as send:
            app_log = vela.next_client_log()
            vela.open_window(command=[tool("vela-pattern"), "--log-keys", "--popup", "50,50",
                                      "--popup-grab", "400", "300"])
            vela.wait_for_client_log(app_log, lambda text: "popup at" in text, "popup mapped")
            send("key", "z", "sleep", "80")
            vela.wait_for_client_log(app_log, lambda text: "key 44 1" in text, "initial key to app")
            vela.command("lock")
            vela.wait_for_log("vela-testlock: locked")
            vela.wait_for_log("vela-testlock: keyboard-enter")
            send("type", "pass", "sleep", "120")
            vela.wait_for(lambda _: "keyboard-key 31 1" in vela.log_text(), read_state=False,
                          what="locker received typed keys")
            self.assertEqual(pressed_keys(app_log), ["44"])

        # System prompt: a grabbing popup must not intercept keys meant for a prompt,
        # and a new regular window opening while the prompt is active must not steal keys.
        with Session() as vela, vela.input_session() as send:
            app_log = vela.next_client_log()
            vela.open_window(command=[tool("vela-pattern"), "--log-keys", "--popup", "50,50",
                                      "--popup-grab", "400", "300"])
            vela.wait_for_client_log(app_log, lambda text: "popup at" in text, "popup mapped")
            send("key", "z", "sleep", "80")
            vela.wait_for_client_log(app_log, lambda text: "key 44 1" in text, "initial key to app")

            prompt_dir = os.path.join(vela.directory, "prompts")
            os.makedirs(prompt_dir, exist_ok=True)
            prompt_bin = os.path.join(prompt_dir, "pinentry-test")
            shutil.copy2(tool("vela-pattern"), prompt_bin)
            prompt_log = vela.next_client_log()
            prompt_id = vela.open_window(command=[prompt_bin, "--app-id", "pinentry-test",
                                                  "--log-keys", "300", "200"])
            vela.wait_for(lambda s: s["focused"] == prompt_id, what="prompt focused")

            late_log = vela.next_client_log()
            # Hold a key in the prompt while the background window maps so an
            # unpatched compositor leaks held keycodes in wl_keyboard.enter.
            send("keydown", "a", "sleep", "80")
            try:
                late_id = vela.open_window(command=[tool("vela-pattern"), "--log-keys", "260", "200"])
                vela.wait_for(lambda s: s.has(late_id), what="late background window mapped")
            finally:
                send("keyup", "a", "sleep", "80")
            self.assertEqual(vela.state()["focused"], prompt_id)

            send("type", "pass", "sleep", "120")
            vela.wait_for_client_log(prompt_log, lambda text: len(re.findall(r"key \d+ 1$", text, re.M)) >= 4,
                                     "prompt received all keys")
            self.assertEqual(pressed_keys(app_log), ["44"])
            with open(late_log, encoding="utf-8", errors="replace") as log_file:
                late_text = log_file.read()
            self.assertNotIn("keyboard-enter", late_text)
            self.assertEqual(pressed_keys(late_log), [])


if __name__ == "__main__":
    unittest.main()
