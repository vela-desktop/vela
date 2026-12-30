#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Catch private Qt dependencies in tracked sources, including names absent from ELF imports."""

import re
import subprocess
import sys
from pathlib import Path

CMAKE_SUFFIXES = ("CMakeLists.txt", ".cmake", ".cmake.in")
SOURCES = (*(f"*{suffix}" for suffix in CMAKE_SUFFIXES), "*.c", "*.cpp", "*.cpp.in", "*.cc", "*.cxx",
           "*.h", "*.h.in", "*.hh", "*.hpp", "*.hxx", "*.qml", "*.qml.in", "*.js", "*.mjs")

# Use qobject_cast for public Qt types. The old private class names are also
# forbidden in constants and className() comparisons, outside inherits().
DEPENDENCY = (
    r'\binherits\s*\(\s*"Q[A-Z]\w*'
    r'|\b(?:QEventDispatcherGlib|QQuick(?:Image|Flickable|ListView|GridView|Shape))\b'
    r'|\b(?:QNativeInterface\s*::\s*Private|QQmlPrivate|QtPrivate|QT_NO_PRIVATE_MODULE_WARNING)\b'
    r'|[<"](?:Qt\w+/(?:[\w.-]+/)*)?(?:qpa|rhi|private)/'
    r'|[<"](?:Qt\w+/|q)\w+(?:_pp?|private)\.h[>"]'
    # QML/JS imports and CMake's qt_add_qml_module(... IMPORTS ...).
    r'|\bQt\w*(?:\s*\.\s*\w+)*\s*\.\s*(?:impl|quickimpl|[Pp]rivate)\b'
    # Also match unqualified components of find_package(Qt6 ... COMPONENTS ...).
    r'|\b(?i:find_package|find_dependency)\s*\(\s*Qt\d*\b[^)]*\b\w+Private\b'
)

# CMake uses package names as prefixes in variables and module names.
# In C++ keep the word boundary to allow unrelated identifiers.
PACKAGE = r'\b(?:Qt\d*(?:::)?\w+Private|GuiPrivate)'
CMAKE_DEPENDENCY = re.compile(rf'{DEPENDENCY}|{PACKAGE}')
SOURCE_DEPENDENCY = re.compile(rf'{DEPENDENCY}|{PACKAGE}\b')

# Exempt these uses only. Other targets and headers in either file still count.
GLYPH_TEST = {
    "common/tests/text_rendering.cpp": re.compile(r"#include\s*<rhi/qrhi\.h>"),
    "common/tests/text_rendering.cmake": re.compile(
        r"find_package\(Qt6\s+[\d.]+\s+REQUIRED\s+COMPONENTS\s+GuiPrivate\)"
        r"|target_link_libraries\(vela-text-rendering-test\s+PRIVATE\s+"
        r"vela-controls\s+vela-controlsplugin\s+Qt6::GuiPrivate\)"
    ),
}


def main() -> int:
    files = subprocess.check_output(["git", "ls-files", "-z", "--", *SOURCES], text=True)
    failed = False
    for name in files.split("\0"):
        path = Path(name)
        if not path.is_file():
            continue
        text = re.sub(r"(?m)^[ \t]*//[^\n]*", "", path.read_text(encoding="utf-8"))
        if name in GLYPH_TEST:
            text = GLYPH_TEST[name].sub(lambda m: "\n" * m[0].count("\n"), text)
        pattern = CMAKE_DEPENDENCY if name.endswith(CMAKE_SUFFIXES) else SOURCE_DEPENDENCY
        for match in pattern.finditer(text):
            line = text.count("\n", 0, match.start()) + 1
            print(f"{name}:{line}: {text.splitlines()[line - 1].strip()}")
            failed = True
    if failed:
        print("Use public Qt APIs and avoid Qt class-name checks. See docs/qt-private-api.md.", file=sys.stderr)
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
