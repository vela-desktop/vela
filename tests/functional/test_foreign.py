# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Independent xdg-foreign clients and a movable, real xdg_toplevel."""

import os
from pathlib import Path
import re
import signal
import subprocess
import unittest

from harness import Session, TIME_SCALE, tool

PROCESS_TIMEOUT = 5 * TIME_SCALE


class Window:
    def __init__(self, vela, app_id, parent=None, size=(480, 320), extra=()):
        self.vela = vela
        self.app_id = app_id
        self.log = Path(vela.next_client_log())
        self.fifo = self.log.with_suffix(".fifo")
        os.mkfifo(self.fifo)
        command = [tool("vela-pattern"), "--app-id", app_id, "--foreign", self.fifo, *extra]
        if parent:
            command += ["--parent", parent]
        self.id = vela.open_window(command=command + list(map(str, size)))
        self.process = vela.clients[-1]

    def send(self, line):
        with os.fdopen(os.open(self.fifo, os.O_WRONLY | os.O_NONBLOCK), "w") as pipe:
            print(line, file=pipe)

    def command(self, line):
        done = "done " + line[:6]
        count = self.log.read_text().count(done)
        self.send(line)
        self.vela.wait_for_client_log(self.log, lambda text: text.count(done) > count, line)

    def export(self, version=2):
        self.command(f"export{version}")
        return re.findall(rf"exported-v{version} (\S+)", self.log.read_text())[-1]

    def box(self):
        return self.vela.wait_still(self.id)

    def retired(self):
        self.vela.wait_for_client_log(self.log, lambda text: "import retired" in text, "import retirement")

    def unmap(self):
        self.command("unmap")
        self.vela.wait_for(lambda s: not s.has(self.id), what="unmapped")

    def map_again(self, command="remap"):
        before = self.vela.state()
        self.command(command)
        state = self.vela.wait_for(lambda s: len(s.windows) > len(before.windows), what="remapped")
        self.id = next(w["id"] for w in state.windows if not before.has(w["id"]))
        return state


def has_parent(vela, app_id):
    assert vela.client_env["WAYLAND_DISPLAY"] == vela.display
    listing = subprocess.check_output([tool("vela-windows")], env=vela.client_env, text=True, timeout=PROCESS_TIMEOUT)
    row = next(line for line in listing.splitlines() if line.split()[:1] == [app_id])
    return "[dialogo]" in row


def drag(vela, window_id, x, y):
    box = vela.state().window(window_id)
    a, b = box["x"] + 50, box["y"] + 50
    vela.input("move", a, b, "keydown", "super", "down", "sleep", "50",
               "move", (a + x) // 2, (b + y) // 2, "sleep", "50",
               "move", x, y, "sleep", "100", "up", "keyup", "super")
    return vela.wait_still(window_id)


class Foreign(unittest.TestCase):
    def two_outputs(self, scale, version):
        vela = Session(scale=f"HEADLESS-1=1,HEADLESS-2={scale}", size="1920x1080@60")
        vela.start()
        self.addCleanup(vela.stop)
        vela.command("test-output add 1920x1080")
        state = vela.wait_for(lambda s: len(s["outputs"]) == 2, what="a second output")
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        parent = Window(vela, "org.vela.parent")
        self.assertIn("advertised xdg_wm_dialog_v1", parent.log.read_text())
        box = drag(vela, parent.id, second["x"] + 190, 210)
        self.assertEqual(vela.state().window(parent.id)["output"], "HEADLESS-2")
        self.assertGreater(box[0], second["x"])
        vela.input("move", 120, 80)
        child = Window(vela, "org.vela.child", parent.export(version), (260, 200))
        x, y, w, h = child.box()
        self.assertTrue(has_parent(vela, child.app_id))
        self.assertEqual(vela.state().window(child.id)["output"], "HEADLESS-2")
        self.assertEqual((x, y), (box[0] + (box[2] - w) // 2, box[1] + (box[3] - h) // 2))
        parent.command("revoke")
        child.retired()
        self.assertFalse(has_parent(vela, child.app_id))
        self.assertEqual(child.box(), (x, y, w, h))

    def test_v1_to_v2(self):
        self.two_outputs(1, 1)

    def test_fractional_v1(self):
        self.two_outputs(1.25, 1)

    def test_fractional_v2(self):
        self.two_outputs(1.5, 2)

    def test_duplicate_export_fails(self):
        with Session() as vela:
            window = Window(vela, "org.vela.parent")
            window.export()
            window.send("export2")
            self.assertEqual(window.process.wait(timeout=PROCESS_TIMEOUT), 1)
            log = window.log.read_text()
            self.assertIn("rejected xdg-foreign command", log)
            self.assertEqual(log.count("done export"), 1)

    def test_close_after_export_succeeds(self):
        with Session() as vela:
            window = Window(vela, "org.vela.parent")
            window.export()
            vela.close_window(window.id)
            self.assertEqual(window.process.wait(timeout=PROCESS_TIMEOUT), 0)

    def test_child_bigger_than_parent_clamps_to_usable_area(self):
        with Session(size="1280x720@60") as vela:
            parent = Window(vela, "org.vela.parent", size=(240, 180))
            drag(vela, parent.id, 94, 88)
            child = Window(vela, "org.vela.child", parent.export(), (860, 560))
            self.assertEqual(child.box()[:2], (0, 0))

    def test_late_import_and_release_leave_placement_alone(self):
        with Session(size="1280x720@60") as vela:
            parent = Window(vela, "org.vela.parent")
            child = Window(vela, "org.vela.child", size=(320, 250))
            box = drag(vela, child.id, 78, 111)
            child.command("import " + parent.export())
            self.assertTrue(has_parent(vela, child.app_id))
            self.assertEqual(child.box(), box)
            child.command("release")
            self.assertFalse(has_parent(vela, child.app_id))
            self.assertEqual(child.box(), box)

    def test_invalid_export_and_disappearing_parent(self):
        with Session(size="1280x720@60") as vela:
            parent = Window(vela, "org.vela.parent")
            handle = parent.export()
            child = Window(vela, "org.vela.child", handle)
            self.assertTrue(has_parent(vela, child.app_id))
            box = child.box()
            parent.command("unmap")
            vela.wait_for(lambda s: all(w["id"] != parent.id for w in s.windows), what="parent unmapped")
            self.assertFalse(has_parent(vela, child.app_id))
            parent.process.terminate()
            parent.process.wait(timeout=PROCESS_TIMEOUT)
            child.retired()
            self.assertEqual(child.box(), box)
            other = Window(vela, "org.vela.other", handle)
            other.retired()
            self.assertFalse(has_parent(vela, other.app_id))

    def test_other_workspace_gets_attention(self):
        with Session() as vela:
            parent = Window(vela, "org.vela.parent")
            handle = parent.export()
            vela.command(f"window {parent.id} move-to-new")
            vela.wait_for(lambda s: s.window(parent.id)["workspace"] == 1, what="parent moved")
            here = vela.open_focused()
            child = Window(vela, "org.vela.child", handle)
            state = vela.state()
            self.assertEqual(state["workspace"], 0)
            self.assertEqual(state.window(child.id)["workspace"], 1)
            self.assertEqual(state["focused"], here)
            self.assertIn(child.id, vela.query("workspaces")["attention"])

    def test_remapped_dialog_gets_attention_instead_of_focus(self):
        with Session() as vela:
            parent = Window(vela, "org.vela.parent")
            handle = parent.export()
            vela.command(f"window {parent.id} move-to-new")
            vela.wait_for(lambda s: s.window(parent.id)["workspace"] == 1, what="parent moved")
            here = vela.open_focused()
            child = Window(vela, "org.vela.child")
            self.assertEqual(vela.state()["focused"], child.id)
            child.unmap()
            child.command("import " + handle)
            child.map_again()
            state = vela.state()
            self.assertEqual(state.window(child.id)["workspace"], 1)
            self.assertEqual(state["focused"], here)
            self.assertIn(child.id, vela.query("workspaces")["attention"])

    def test_dialog_uses_parent_destination_during_open(self):
        with Session() as vela:
            # Start both clients before the animation. Capture the parent's
            # position at child map, before waiting for either to settle.
            parent = Window(vela, "org.vela.parent")
            child = Window(vela, "org.vela.child", size=(320, 220))
            child.unmap()
            parent.unmap()
            path = Path(vela.config_path())
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("animation-duration=300\n")
            vela.command("reload-config")
            parent.map_again()
            child.command("import " + parent.export())
            at_map = child.map_again()
            x, y, w, h = parent.box()
            cx, cy, cw, ch = child.box()
            self.assertGreater(at_map.window(parent.id)["y"], y)
            self.assertTrue(has_parent(vela, child.app_id))
            self.assertEqual((cx, cy), (x + (w - cw) // 2, y + (h - ch) // 2))

    def test_parent_has_not_committed_maximized_size(self):
        with Session(size="1280x720@60") as vela:
            parent = Window(vela, "org.vela.parent")
            handle = parent.export()
            parent.process.send_signal(signal.SIGSTOP)
            try:
                vela.command(f"window {parent.id} maximize")
                state = vela.wait_for(lambda s: s.window(parent.id)["maximized"], what="maximize requested")
                self.assertEqual(state.window(parent.id)["w"], 480)
                child = Window(vela, "org.vela.child", handle, (320, 220))
                self.assertTrue(has_parent(vela, child.app_id))
                self.assertEqual(child.box()[:2], (480, 250))
            finally:
                parent.process.send_signal(signal.SIGCONT)
            self.assertEqual(parent.box(), (0, 0, 1280, 720))
            self.assertEqual(child.box()[:2], (480, 250))

    def test_restored_before_map_follows_moved_parent(self):
        with Session(size="1280x720@60") as vela:
            vela.command("test-output add 1280x720")
            state = vela.wait_for(lambda s: len(s["outputs"]) == 2, what="a second output")
            second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
            parent = Window(vela, "org.vela.parent")
            child = Window(vela, "org.vela.child", size=(320, 220), extra=("--keep-size",))
            child.unmap()
            child.command("import " + parent.export())
            child.command("prepare-maximized")
            vela.wait_for_client_log(child.log, lambda s: "deferred maximized configure" in s, "maximized")
            child.command("restore")
            vela.wait_for_client_log(child.log, lambda s: "deferred restored configure" in s, "restored")
            x, y, w, h = drag(vela, parent.id, second["x"] + 200, 190)
            vela.input("move", 120, 80)
            mapped = child.map_again("present")
            self.assertTrue(has_parent(vela, child.app_id))
            self.assertFalse(mapped.window(child.id)["maximized"])
            self.assertEqual(mapped.window(child.id)["output"], "HEADLESS-2")
            self.assertEqual(child.box()[:2], (x + (w - 320) // 2, y + (h - 220) // 2))

    def test_sticky_parent(self):
        with Session() as vela:
            parent = Window(vela, "org.vela.parent")
            vela.command(f"window {parent.id} sticky")
            vela.wait_for(lambda s: s.window(parent.id)["sticky"], what="pinned parent")
            child = Window(vela, "org.vela.child", parent.export())
            self.assertTrue(vela.state().window(child.id)["sticky"])

    def test_minimized_parent(self):
        with Session(size="1280x720@60") as vela:
            parent = Window(vela, "org.vela.parent")
            drag(vela, parent.id, 100, 120)
            handle = parent.export()
            vela.command(f"window {parent.id} minimize")
            vela.wait_for(lambda s: s.window(parent.id)["minimized"], what="parent minimized")
            child = Window(vela, "org.vela.child", handle, (320, 220))
            x, y, w, h = child.box()
            self.assertTrue(has_parent(vela, child.app_id))
            self.assertTrue(vela.state().window(parent.id)["minimized"])
            self.assertEqual((x, y), ((1280 - w) // 2, (720 - h) // 2))

    def test_expanded_parent(self):
        for flag, state in (("--fullscreen-parent", "fullscreen"), ("--maximized", "maximized")):
            with self.subTest(state=state), Session(size="1280x720@60") as vela:
                parent = Window(vela, "org.vela.parent", extra=(flag,))
                vela.wait_for(lambda s: s.window(parent.id)[state], what=state)
                x, y, w, h = parent.box()
                child = Window(vela, "org.vela.child", parent.export(), (320, 220))
                cx, cy, cw, ch = child.box()
                self.assertTrue(has_parent(vela, child.app_id))
                self.assertEqual((cx, cy), (x + (w - cw) // 2, y + (h - ch) // 2))
                current = vela.state()
                self.assertEqual(current["focused"], child.id)
                self.assertTrue(current.window(parent.id)[state])

    def test_child_cannot_take_focus_from_locker(self):
        with Session(size="1280x720@60", lock_hold_ms=8000) as vela:
            parent = Window(vela, "org.vela.parent")
            handle = parent.export()
            vela.command("lock")
            vela.wait_for_log("vela-testlock: locked")
            child = Window(vela, "org.vela.child", handle)
            state = vela.state()
            self.assertTrue(state["locked"])
            self.assertIsNone(state["focused"])
            self.assertIsNotNone(state.window(child.id))
            image = vela.pixels()
            self.assertEqual(image.at(image.width // 2, image.height // 2), (16, 32, 64))

    def test_child_cannot_cover_a_system_prompt(self):
        with Session() as vela:
            parent = Window(vela, "org.vela.parent")
            handle = parent.export()
            program = vela.install_prompt("ksecretd")
            prompt = vela.open_window(command=[program, "--app-id", "org.kde.ksecretd", "300", "200"])
            vela.wait_for(lambda s: s["focused"] == prompt, what="system prompt")
            child = Window(vela, "org.vela.child", handle)
            self.assertTrue(has_parent(vela, child.app_id))
            state = vela.state()
            self.assertEqual(state["focused"], prompt)
            self.assertEqual(state.windows[0]["id"], prompt)
