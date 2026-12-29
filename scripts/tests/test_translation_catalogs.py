# SPDX-License-Identifier: GPL-3.0-or-later
"""Check Weblate catalog discovery with CMake, including incremental builds."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
MODULE = ROOT / "cmake/VelaTranslations.cmake"


def write_catalog(path, translation, *, plural=False):
    language = path.stem.split("_", 1)[1]
    message = '<message numerus="yes"><source>%n item(s)</source>' if plural else '<message><source>Home</source>'
    path.write_text(
        f'<TS version="2.1" language="{language}" sourcelanguage="en"><context><name>Test</name>{message}'
        f'{translation}</message></context></TS>', encoding="utf-8")


class TranslationCatalogs(unittest.TestCase):
    def setUp(self):
        if not shutil.which("cmake") or not (shutil.which("ninja") or shutil.which("make")):
            self.skipTest("CMake and Ninja or Make required")
        self.generator = "Ninja" if shutil.which("ninja") else "Unix Makefiles"

    def test_partial_locale_and_english_plurals(self):
        self.check_catalog_edits(self.generator)

    @unittest.skipUnless(shutil.which("make") and shutil.which("ninja"), "Both generators required")
    def test_make_catalog_edits(self):
        self.check_catalog_edits("Unix Makefiles")

    def check_catalog_edits(self, generator):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp)
            build = src / "build"
            catalogs = src / "i18n"
            catalogs.mkdir()
            for name in ("files_en", "files_it", "shell_it", "shell_de", "other_fr", "files_it.backup"):
                write_catalog(catalogs / f"{name}.ts", "<translation>Casa</translation>")
            french = catalogs / "shell_fr.ts"
            write_catalog(french, '<translation type="unfinished"></translation>')
            # The Python-only CI runner can still test discovery on normalized fixtures.
            standin = src / "lconvert"
            standin.write_text('#!/bin/sh\nfor path do :; done\ncat "$path"\n', encoding="utf-8")
            standin.chmod(0o755)
            # Record what would be sent to LinguistTools without requiring Qt on this runner.
            (src / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.22)
project(catalogs NONE)
include("{MODULE.as_posix()}")
# Qt 6.7 and 6.8 need the Qt6 package to initialize LinguistTools.
include(CheckLanguage)
check_language(CXX)
if(CMAKE_CXX_COMPILER)
    enable_language(CXX)
    find_package(Qt6 6.7 QUIET COMPONENTS LinguistTools)
endif()
if(NOT TARGET Qt6::lconvert)
    add_executable(Qt6::lconvert IMPORTED)
    set_target_properties(Qt6::lconvert PROPERTIES IMPORTED_LOCATION "${{PROJECT_SOURCE_DIR}}/lconvert")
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
            subprocess.run(["cmake", "--build", build], check=True)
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
            configured = (build / "shell.txt").stat().st_mtime_ns
            previous = header.stat().st_mtime_ns
            write_catalog(catalogs / "shell_de.ts", "<translation>Startseite</translation>")
            subprocess.run(["cmake", "--build", build], check=True)
            self.assertEqual(previous, header.stat().st_mtime_ns)
            idle = subprocess.check_output(["cmake", "--build", build, "--verbose"], text=True)
            self.assertNotIn("GenerateLanguages.cmake", idle)
            header.unlink()
            subprocess.run(["cmake", "--build", build], check=True)
            self.assertIn('"en,de,it"', header.read_text())
            for translation, expected in (
                ('<translation type="unfinished">Brouillon</translation>', "en,de,it"),
                ('<translation type="vanished">Ancien</translation>', "en,de,it"),
                ('<translation variants="yes"><lengthvariant>Accueil</lengthvariant>'
                 '<lengthvariant>Acc.</lengthvariant></translation>', "en,de,fr,it"),
                ('<translation variants="yes"><lengthvariant> </lengthvariant>'
                 '<lengthvariant> </lengthvariant></translation>', "en,de,it"),
                ("<translation>Accueil</translation>", "en,de,fr,it"),
                ("<translation></translation>", "en,de,it"),
            ):
                with self.subTest(translation=translation):
                    write_catalog(french, translation)
                    subprocess.run(["cmake", "--build", build], check=True)
                    self.assertIn(f'"{expected}"', header.read_text())
                    self.assertEqual(configured, (build / "shell.txt").stat().st_mtime_ns)
            for form, expected in (("%n article", "en,de,fr,it"), (" ", "en,de,it")):
                write_catalog(french, f"<translation><numerusform>{form}</numerusform>"
                              "<numerusform></numerusform></translation>", plural=True)
                subprocess.run(["cmake", "--build", build], check=True)
                self.assertIn(f'"{expected}"', header.read_text())
                self.assertEqual(configured, (build / "shell.txt").stat().st_mtime_ns)

    def test_embedded_catalogs(self):
        if not shutil.which("c++"):
            self.skipTest("C++ compiler required")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "src"
            build = Path(tmp) / "build"
            catalogs = src / "i18n"
            catalogs.mkdir(parents=True)
            # Shell enables French and German. Files has only a draft in French and no German catalog.
            write_catalog(catalogs / "shell_fr.ts", "<translation>Accueil</translation>")
            write_catalog(catalogs / "shell_de.ts", "<translation>Start</translation>")
            write_catalog(catalogs / "files_fr.ts", '<translation type="unfinished">Brouillon</translation>')
            write_catalog(catalogs / "files_es.ts", "<translation>Inicio</translation>")
            for language, one, many in (("en", "item", "items"), ("it", "elemento", "elementi")):
                write_catalog(catalogs / f"files_{language}.ts",
                              f"<translation><numerusform>%n {one}</numerusform>"
                              f"<numerusform>%n {many}</numerusform></translation>", plural=True)
            expected_files = set(catalogs.glob("*.ts"))
            (src / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.22)
project(catalogs LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
find_package(Qt6 6.7 QUIET COMPONENTS Core LinguistTools)
if(NOT Qt6_FOUND)
    file(WRITE "${{PROJECT_BINARY_DIR}}/no-qt" "")
    return()
endif()
include("{MODULE.as_posix()}")
include_directories("{ROOT.as_posix()}/common/src")
foreach(app files shell empty)
    add_executable(${{app}} main.cpp)
    target_link_libraries(${{app}} PRIVATE Qt6::Core vela-languages)
endforeach()
add_library(shared STATIC shared.cpp)
target_link_libraries(shared PRIVATE Qt6::Core)
vela_add_translations(files i18n SOURCE_TARGETS files shared PLURALS_TS_FILE i18n/files_en.ts)
vela_add_translations(shell i18n SOURCE_TARGETS shell)
vela_add_translations(empty i18n SOURCE_TARGETS empty)
vela_write_languages()
""", encoding="utf-8")
            # A string moved to a shared model must remain in each app that lists the model.
            (src / "shared.cpp").write_text(
                '#include <QCoreApplication>\n'
                'QString title() { return QCoreApplication::translate("Shared", "Shared title"); }\n',
                encoding="utf-8")
            (src / "main.cpp").write_text("""
#include "language.h"
#include <QTextStream>
#include <memory>
#include <utility>
int main(int argc, char **argv)
{
    // The application-owned watcher must retain the callback until shutdown.
    std::weak_ptr<int> lifetime;
    {
        QCoreApplication app(argc, argv);
        {
            auto probe = std::make_shared<int>();
            lifetime = probe;
            std::function<void()> changed = [probe] {};
            vela::language::install(QStringLiteral("files"), std::move(changed));
        }
        if (lifetime.expired())
            return 1;
        QTextStream(stdout) << vela::language::effective() << ' '
                            << QCoreApplication::translate("Test", "Home") << ' '
                            << QCoreApplication::translate("Test", "%n item(s)", nullptr, 1) << ' '
                            << QCoreApplication::translate("Test", "%n item(s)", nullptr, 2);
    }
    return lifetime.expired() ? 0 : 2;
}
""", encoding="utf-8")
            subprocess.run(["cmake", "-S", src, "-B", build, "-G", self.generator], check=True)
            if (build / "no-qt").exists():
                self.skipTest("Qt 6.7 Core and LinguistTools required")
            subprocess.run(["cmake", "--build", build, "--target", "files"], check=True)
            config = Path(tmp) / "vela" / "vela.conf"
            config.parent.mkdir()

            def translated(language):
                config.write_text(f"language={language}\n", encoding="utf-8")
                return subprocess.check_output([build / "files"], env={"HOME": tmp, "XDG_CONFIG_HOME": tmp},
                                               text=True)

            for language, expected in (
                ("en", "Home 1 item 2 items"),
                ("fr", "Home 1 item 2 items"),
                ("de", "Home 1 item 2 items"),
                ("es", "Inicio 1 item 2 items"),
                ("it", "Home 1 elemento 2 elementi"),
            ):
                with self.subTest(language=language):
                    self.assertEqual(translated(language), f"{language} {expected}")
            subprocess.run(["cmake", "--build", build, "--target", "update_translations"], check=True)
            self.assertEqual(set(src.rglob("*.ts")), expected_files)
            self.assertIn("<source>Shared title</source>", (catalogs / "files_es.ts").read_text())
            self.assertNotIn("<source>Shared title</source>", (catalogs / "shell_fr.ts").read_text())

            # Keep the English plural resource even when Files loses its last translated catalog.
            for language in ("fr", "es", "it"):
                (catalogs / f"files_{language}.ts").unlink()
            subprocess.run(["cmake", "--build", build, "--target", "files"], check=True)
            self.assertEqual(translated("fr"), "fr Home 1 item 2 items")
