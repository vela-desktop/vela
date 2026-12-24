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
exit "$failed"
