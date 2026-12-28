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
# its brace can be on different lines, or have a comment in between. One named so
# in a comment or a string is reported too: word it differently.
python3 - <<'PYTHON' || failed=1
import re
import subprocess
import sys
from pathlib import Path

# What can be between a type and its brace. Nothing is skipped elsewhere: telling
# text from code takes a JavaScript parser, and a wrong guess hides a real one.
# A comment ends at its first "*/", or many in a row take exponential time.
GAP = r"(?:\s|//[^\n]*\n|/\*(?:[^*]|\*(?!/))*\*/)*"
PRIVATE = {
    rf"\bToolTip{GAP}(?:\{{|\.{GAP}[a-z])": "Use Vela.Controls' HoverTip for a tooltip",
    rf"\b(?:Popup|Menu){GAP}\{{": "Use Vela.Controls' Flyout for what opens over the page",
}
found = False
for name in subprocess.check_output(["git", "ls-files", "-z", "*.qml"], text=True).split("\0"):
    path = Path(name)
    if not path.is_file() or name == "common/controls/Flyout.qml":
        continue
    source = path.read_text(encoding="utf-8")
    for pattern, message in PRIVATE.items():
        for match in re.finditer(pattern, source):
            line = source.count("\n", 0, match.start()) + 1
            print(f"{name}:{line}:{source.splitlines()[line - 1]}")
            print(message, file=sys.stderr)
            found = True
sys.exit(found)
PYTHON
exit "$failed"
