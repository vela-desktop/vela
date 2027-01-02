# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The real Qt shell's "Choose another app": the wheel, as fast as a hand turns
it, the search (issue #447), and an app that opens the file but is in no menu,
as Wine's is (issue #448).

One of the real shell's modules (RealShell in test_shell.py sets it up).
"""

import json
import os
import time

import test_shell
from harness import Image

APPS = 60


class FileDialogPlacement(test_shell.RealShell):
    def test_share_first_on_second_output_then_open_with_on_primary(self):
        self.secondary_output("normal", 1.25, "right")
        document = os.path.join(self.vela.directory, "to-share.txt")
        with open(document, "w") as file:
            file.write("Vela")
        sizes = []
        for operation, screen in (("share", "HEADLESS-2"), ("open-with", "HEADLESS-1"),
                                  ("share", "HEADLESS-2"), ("open-with", "HEADLESS-1")):
            request = json.dumps({"paths": [document], "screen": screen})
            self.shell_command(f"{operation} {request}")
            state = self.vela.wait_for(lambda s: self.mapped(s, "vela-file-dialogs"), what=operation)
            layer = self.layer(state, "vela-file-dialogs")
            self.assertEqual(layer["output"], screen)
            self.assertGreater(layer["w"], 400)
            self.assertGreater(layer["h"], 100)
            sizes.append((layer["w"], layer["h"]))
            self.vela.input("sleep", 450, "key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-file-dialogs"), what=f"{operation} closed")
        # The device search can change the height of Share as it runs.
        # The two fixed widths and the taller application list must survive
        # both switches, even on the first frame after changing output.
        for share, apps in ((sizes[0], sizes[1]), (sizes[2], sizes[3])):
            self.assertGreater(apps[0], share[0])
            self.assertGreater(apps[1], share[1])
        self.assertEqual(sizes[0][0], sizes[2][0])
        self.assertEqual(sizes[1], sizes[3])
        self.check_desktop()


class FileProperties(test_shell.RealShell):
    def rename_error(self, x, y):
        # The error line above the buttons uses red text in both themes.
        # Only the shell painting that line confirms it handled the click.
        shot = os.path.join(self.vela.directory, "properties-error.png")
        self.vela.screenshot(shot, region=(x - 196, y + 212, 392, 34))
        image = Image.read(shot)
        red = 0
        for row in range(image.height):
            for col in range(image.width):
                r, g, b = image.at(col, row)
                if r > max(g, b) + 60:
                    red += 1
                    if red >= 12:
                        return True
        return False

    def test_rename_only_the_described_file(self):
        # Properties also edits files outside the desktop model.
        original = os.path.join(self.vela.directory, "original")
        renamed = os.path.join(self.vela.directory, "renamed")
        with open(original, "w") as file:
            file.write("first")
        with self.input_session() as send:
            for replace in (True, False):
                self.shell_command(f"properties {json.dumps([original])}")
                state = self.vela.wait_for(lambda s: self.mapped(s, "vela-properties"), what="Properties")
                layer = self.layer(state, "vela-properties")
                x = layer["x"] + layer["w"] // 2
                y = layer["y"] + layer["h"] // 2
                # The name field in General and the OK button in the 440 × 600 panel.
                send("sleep", 400, "move", x, y - 188, "click", "left", "key", "ctrl+a", "type", "renamed")
                if replace:
                    os.rename(original, original + ".old")
                    with open(original, "w") as file:
                        file.write("second")
                else:
                    with open(renamed, "w") as file:
                        file.write("occupied")
                self.assertFalse(self.rename_error(x, y))
                send("move", x - 56, y + 264, "click", "left")
                self.vela.wait_for(lambda _: self.rename_error(x, y), read_state=False,
                                   what="Properties showing the rename refusal")
                self.assertTrue(self.mapped(self.vela.state(), "vela-properties"))
                if replace:
                    send("key", "Escape")
                else:
                    # The occupied name is still in the field after the error.
                    with open(renamed) as file:
                        self.assertEqual(file.read(), "occupied")
                    os.unlink(renamed)
                    send("click", "left")
                self.vela.wait_for(lambda s: not self.mapped(s, "vela-properties"), what="Properties closed")
                self.assertEqual(os.path.exists(renamed), not replace)
                self.assertEqual(os.path.exists(original), replace)
        with open(renamed) as file:
            self.assertEqual(file.read(), "second")
        self.check_desktop()


class NewShortcut(test_shell.RealShell):
    def wizard(self, replace):
        folder = os.path.join(self.vela.directory, "chosen")
        os.mkdir(folder)
        target = os.path.join(self.vela.directory, "document")
        with open(target, "w") as file:
            file.write("original")
        with self.vela.input_session() as send:
            # Even a legacy caller with no key captures the destination
            # when the dialog opens.
            self.shell_command(f"new-shortcut {json.dumps([folder])}")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-file-dialogs"), what="the shortcut wizard")
            send("sleep", 400, "type", target, "key", "Return", "sleep", 150)
            if replace:
                os.rename(folder, folder + ".old")
                os.mkdir(folder)
            send("type", "link", "key", "Return")
            if replace:
                send("sleep", 400)
                self.assertTrue(self.mapped(self.vela.state(), "vela-file-dialogs"))
                send("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-file-dialogs"), what="the wizard closed")
            if replace:
                self.assertEqual(os.listdir(folder), [])
                self.assertEqual(os.listdir(folder + ".old"), [])
            else:
                self.assertEqual(os.readlink(os.path.join(folder, "link")), target)
        self.check_desktop()

    def test_create(self):
        self.wizard(False)

    def test_replaced_directory(self):
        self.wizard(True)


class ChooseAnotherApp(test_shell.RealShell):
    def prepare_shell(self):
        applications = os.path.join(self.vela.env["XDG_DATA_HOME"], "applications")
        os.makedirs(applications, exist_ok=True)
        self.opened = os.path.join(self.vela.directory, "opened")
        program = os.path.join(self.vela.directory, "record")
        with open(program, "w") as file:
            file.write(f'#!/bin/sh\necho "$1" >> "{self.opened}"\n')
        os.chmod(program, 0o700)
        # Last by name, whatever else the system view has installed.
        for i in range(APPS):
            with open(os.path.join(applications, f"zz-app-{i:02}.desktop"), "w") as file:
                file.write(f"[Desktop Entry]\nType=Application\nName=Zz App {i:02}\nExec={program} {i:02} %f\n")
        with open(os.path.join(applications, "qx-loader.desktop"), "w") as file:
            file.write("[Desktop Entry]\nType=Application\nName=Qx Loader\nNoDisplay=true\n"
                       f"MimeType=text/plain;\nExec={program} loader %f\n")
        self.file = os.path.join(self.vela.directory, "Desktop", "thing.velatest")
        with open(self.file, "w") as file:
            file.write("x")

    def open_dialog(self):
        self.shell_command(f"open-with {json.dumps({'paths': [self.file]})}")
        state = self.vela.wait_for(lambda s: self.mapped(s, "vela-file-dialogs") and s,
                                   timeout=10, what="Choose another app")
        time.sleep(0.4) # it grows in
        return next(layer for layer in state["layers"] if layer["namespace"] == "vela-file-dialogs")

    def apps_opened(self):
        """The numbers of the apps started so far, at least one."""
        self.vela.wait_for(lambda _: os.path.exists(self.opened) and os.path.getsize(self.opened) > 0,
                           read_state=False, what="an app opened")
        with open(self.opened) as file:
            return file.read().split()

    def test_the_wheel_reaches_the_last_app(self):
        """Forty quick notches cross 60 apps; the bare Flickable lost most of them."""
        with self.vela.input_session() as send:
            dialog = self.open_dialog()
            x, y = dialog["x"] + dialog["w"] // 2, dialog["y"] + dialog["h"] // 2
            send("move", x, y, "sleep", 300)
            send(*(["scroll", 1, "sleep", 10] * 40), "sleep", 600)
            if directory := os.environ.get("VELA_TEST_SHOTS"):
                self.vela.screenshot(os.path.join(directory, "open-with-end.png"))
            # The last row ends where the list does: above the buttons (32),
            # the gap (8) and the margin (24), inside the shadow's room.
            room = (dialog["w"] - 440) // 2
            row = dialog["y"] + dialog["h"] - room - 24 - 32 - 8 - 20
            send("move", x, row, "sleep", 200, "click", "left", "sleep", 60, "click", "left")
            self.assertEqual(self.apps_opened(), [f"{APPS - 1}"])
        self.check_desktop()

    def test_an_app_of_no_menu_is_found_and_opens_its_file(self):
        with self.vela.input_session() as send:
            self.open_dialog()
            if directory := os.environ.get("VELA_TEST_SHOTS"):
                self.vela.screenshot(os.path.join(directory, "open-with-suggested.png"))
            send("sleep", 250, "type", "qx load", "sleep", 400)
            if directory:
                self.vela.screenshot(os.path.join(directory, "open-with-no-menu.png"))
            send("key", "Return")
            self.assertEqual(self.apps_opened(), ["loader"])
        self.check_desktop()

    def test_typing_finds_an_app_and_enter_opens_it(self):
        with self.vela.input_session() as send:
            self.open_dialog()
            send("sleep", 250, "type", "app 37", "sleep", 400)
            if directory := os.environ.get("VELA_TEST_SHOTS"):
                self.vela.screenshot(os.path.join(directory, "open-with-search.png"))
            send("key", "Return")
            self.assertEqual(self.apps_opened(), ["37"])
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-file-dialogs"), what="the dialog closed")
            # Nothing found: Enter opens nothing, and the search starts afresh.
            self.open_dialog()
            send("sleep", 250, "type", "qqqq", "sleep", 300)
            if directory:
                self.vela.screenshot(os.path.join(directory, "open-with-none.png"))
            send("key", "Return", "sleep", 400)
            self.assertTrue(self.mapped(self.vela.state(), "vela-file-dialogs"))
            self.assertEqual(self.apps_opened(), ["37"])
        self.check_desktop()
