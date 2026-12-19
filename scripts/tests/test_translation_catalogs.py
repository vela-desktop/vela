# SPDX-License-Identifier: GPL-3.0-or-later
"""Check Weblate catalog discovery with CMake, including incremental builds."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

MODULE = Path(__file__).resolve().parents[2] / "cmake/VelaTranslations.cmake"


def write_catalog(path, translation):
    path.write_text(
        '<TS version="2.1"><context><name>Test</name><message><source>Home</source>'
        f'{translation}</message></context></TS>', encoding="utf-8")


class TranslationCatalogs(unittest.TestCase):
    def test_partial_locale_and_english_plurals(self):
        if not shutil.which("cmake") or not (shutil.which("ninja") or shutil.which("make")):
            self.skipTest("CMake and Ninja or Make required")
        generator = "Ninja" if shutil.which("ninja") else "Unix Makefiles"
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp)
            build = src / "build"
            catalogs = src / "i18n"
            catalogs.mkdir()
            for name in ("files_en", "files_it", "shell_it", "shell_de", "other_fr", "files_it.backup"):
                write_catalog(catalogs / f"{name}.ts", "<translation>Casa</translation>")
            french = catalogs / "shell_fr.ts"
            write_catalog(french, '<translation type="unfinished"></translation>')
            # Record what would be sent to LinguistTools without requiring Qt on this runner.
            (src / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.22)
project(catalogs NONE)
include("{MODULE.as_posix()}")
find_package(Qt6LinguistTools QUIET)
if(NOT TARGET Qt6::lconvert)
    # The Python-only CI runner can still test discovery on normalized fixtures.
    function(vela_read_translations path result)
        file(READ "${{path}}" filtered)
        set(${{result}} "${{filtered}}" PARENT_SCOPE)
    endfunction()
endif()
function(qt_add_translations)
    cmake_parse_arguments(PARSE_ARGV 0 qt "" "TARGETS;PLURALS_TS_FILE;RESOURCE_PREFIX" "SOURCE_TARGETS;TS_FILES")
    file(WRITE "${{PROJECT_BINARY_DIR}}/${{qt_TARGETS}}.txt" "${{qt_TS_FILES}}|${{qt_PLURALS_TS_FILE}}")
endfunction()
vela_add_translations(files i18n SOURCE_TARGETS files PLURALS_TS_FILE i18n/files_en.ts)
vela_add_translations(shell i18n SOURCE_TARGETS shell)
vela_write_languages()
""", encoding="utf-8")
            subprocess.run(["cmake", "-S", src, "-B", build, "-G", generator], check=True)
            header = build / "i18n/vela_languages.h"
            self.assertIn('"en,de,it"', header.read_text())
            self.assertEqual((build / "files.txt").read_text(), f"{catalogs}/files_it.ts|i18n/files_en.ts")
            spanish = catalogs / "files_es_ES.ts"
            write_catalog(spanish, "<translation>Inicio</translation>")
            subprocess.run(["cmake", "--build", build], check=True)
            self.assertIn('"en,de,es_ES,it"', header.read_text())
            self.assertIn("files_es_ES.ts", (build / "files.txt").read_text())
            self.assertNotIn("es_ES", (build / "shell.txt").read_text())
            spanish.unlink()
            subprocess.run(["cmake", "--build", build], check=True)
            self.assertIn('"en,de,it"', header.read_text())

            # Keep empty catalogs in lupdate and watch content changes in place.
            self.assertIn("shell_fr.ts", (build / "shell.txt").read_text())
            for translation, expected in (
                ('<translation type="unfinished">Brouillon</translation>', "en,de,it"),
                ('<translation type="vanished">Ancien</translation>', "en,de,it"),
                ("<translation>Accueil</translation>", "en,de,fr,it"),
                ("<translation></translation>", "en,de,it"),
            ):
                with self.subTest(translation=translation):
                    write_catalog(french, translation)
                    subprocess.run(["cmake", "--build", build], check=True)
                    self.assertIn(f'"{expected}"', header.read_text())
