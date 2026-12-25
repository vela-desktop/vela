#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# The generic QtQuick.Controls import loads the desktop's style. KDE's
# replaces the text renderer of the whole process (docs/renderer.md, 3.7).
# QtQuick.Dialogs uses that import inside Qt: only Settings, which selects
# the Basic style at startup, may have it.
set -euo pipefail

report() {
    local message=$1
    shift
    if git grep -nE "$@"; then
        echo "$message" >&2
        failed=1
    else
        [[ $? == 1 ]] # No matches. Propagate Git errors.
    fi
}

failed=0
report "Import QtQuick.Controls.Basic or QtQuick.Templates, not the desktop's style" \
    '\bimport[[:space:]]+QtQuick\.Controls([^.[:alnum:]_]|$)' -- '*.qml'
report "QtQuick.Dialogs needs the Basic style, which only Settings selects" \
    '\bimport[[:space:]]+QtQuick\.Dialogs([^.[:alnum:]_]|$)' -- '*.qml' ':!settings/'
# One tooltip and one flyout: each picks a side with room and stays inside the
# window (docs/visual-coherence.md §6.14). A private one forgets to. A type and
# its brace can be on different lines, or have a comment in between.
python3 - <<'PYTHON' || failed=1
import re
import subprocess
import sys
from pathlib import Path

TOKEN = re.compile(r"""(?P<gap>\s+|/\*.*?\*/|//[^\n]*)
    |(?P<text>"(?:[^"\\\n]|\\.)*"|'(?:[^'\\\n]|\\.)*'|`(?:[^`\\]|\\.)*`)
    |[\w$]+|.""", re.DOTALL | re.VERBOSE)
REGEXP = re.compile(r"(?P<text>/(?:[^/\\\[\n]|\\.|\[(?:[^\]\\\n]|\\.)*\])+/)")
# After these a "/" starts a regular expression. After anything else it divides.
BEFORE_VALUE = re.compile(r"[(\[{,;:=!&|?+\-*%~^<>]|return|typeof|case|in|of|void|throw|")
PRIVATE = {
    r"\bToolTip\s*[.{]": "Use Vela.Controls' HoverTip for a tooltip",
    r"\b(?:Popup|Menu)\s*\{": "Use Settings' Flyout for what opens over the page",
}


def without_text(source):
    """`source` with blanks for comments, strings and regular expressions, on as
    many lines. In order: a quote in one of them doesn't open a string."""
    code = []
    before = ""
    at = 0
    while at < len(source):
        token = TOKEN.match(source, at)
        if token[0] == "/" and BEFORE_VALUE.fullmatch(before):
            token = REGEXP.match(source, at) or token
        at = token.end()
        code.append(re.sub(r"[^\n]", " ", token[0]) if token.lastgroup else token[0])
        if token.lastgroup != "gap":
            before = token[0]
    return "".join(code)


found = False
for name in subprocess.check_output(["git", "ls-files", "-z", "*.qml"], text=True).split("\0"):
    path = Path(name)
    if not path.is_file() or name == "settings/qml/Flyout.qml":
        continue
    source = path.read_text(encoding="utf-8")
    code = without_text(source)
    for pattern, message in PRIVATE.items():
        for match in re.finditer(pattern, code):
            line = code.count("\n", 0, match.start()) + 1
            print(f"{name}:{line}:{source.splitlines()[line - 1]}")
            print(message, file=sys.stderr)
            found = True
sys.exit(found)
PYTHON
exit "$failed"
