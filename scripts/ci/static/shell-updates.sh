#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Catch known bypasses of the owners in docs/performance.md. Runtime budgets
# belong in the model and QML tests, where we can count actual operations.
set -euo pipefail

failed=0
reject() {
    local why=$1
    shift
    if git grep -nE "$@"; then
        echo "$why" >&2
        failed=1
    else
        [[ $? == 1 ]] # Propagate Git errors.
    fi
}

reject "Use WindowPreviews and WindowThumbnail for shell previews" \
    'image://thumbnail|\bonThumbnailReady\b|\bCapture\s*\.\s*(capture|captureScreens|previews)\b' \
    -- '*.qml' '*.js' ':!shell/qml/WindowPreviews.qml'
reject "Observe ForeignToplevelManager::windowsChanged once for the window list" \
    '&ForeignToplevel::changed\b' -- 'shell/src/*.cpp' 'shell/src/*.h' ':!shell/src/foreigntoplevels.cpp'
reject "Pass the selection to moveIcons, allFavorites or setFavorites once" \
    '\b(Desktop\s*\.\s*moveTo|(FileActions|Places)\s*\.\s*(isFavorite|setFavorite))\b' \
    -- 'shell/qml/*.qml' 'explorer/qml/*.qml'

exit "$failed"
