# SPDX-License-Identifier: GPL-3.0-or-later
"""Check theme token generation without a Qt build."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

GENERATOR = Path(__file__).resolve().parents[2] / "cmake/GenerateThemeTokens.cmake"


@unittest.skipUnless(shutil.which("cmake"), "CMake required")
class ThemeTokens(unittest.TestCase):
    def test_only_declarations_change_the_header(self):
        with tempfile.TemporaryDirectory() as tmp:
            theme = Path(tmp) / "Theme.qml"
            surface = Path(tmp) / "surface-tokens.txt"
            header = Path(tmp) / "themetokens.h"
            generate = ["cmake", f"-DCONTROLS={tmp}", f"-DOUTPUT={header}", "-P", GENERATOR]
            surface.write_text("taskbar-height Number\n", encoding="utf-8")
            radius = 'readonly property int radius: themed("radius", 4)\n'
            theme.write_text(radius, encoding="utf-8")
            subprocess.run(generate, check=True)
            self.assertIn('"taskbar-height", TokenKind::Number', header.read_text())
            previous = header.stat().st_mtime_ns
            theme.write_text(radius.replace("4", "5"), encoding="utf-8")
            subprocess.run(generate, check=True)
            self.assertEqual(header.stat().st_mtime_ns, previous)

            theme.write_text(radius + 'readonly property color fill: themed("fill", "white")\n', encoding="utf-8")
            subprocess.run(generate, check=True)
            self.assertIn('"fill", TokenKind::Color', header.read_text())
            surface.write_text("taskbar-height Invalid\n", encoding="utf-8")
            invalid = subprocess.run(generate, capture_output=True, text=True)
            self.assertNotEqual(invalid.returncode, 0)
            self.assertIn("surface-tokens.txt: unrecognized token", invalid.stderr)
