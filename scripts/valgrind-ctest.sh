#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
# CTest puts the checker before the entire test command. Keep the temporary
# home alive while Valgrind checks the actual Qt executable.
set -euo pipefail
options=()
while [[ $1 == -* ]]; do
    options+=("$1")
    shift
done
if [[ $1 == "${BASH_SOURCE[0]%/*}/qt-test-xdg.sh" ]]; then
    # shellcheck source=scripts/qt-test-xdg.sh
    source "${BASH_SOURCE[0]%/*}/qt-test-xdg.sh"
    shift
    prepare_qt_test "$@"
    valgrind "${options[@]}" "${qt_command[@]}"
else
    exec valgrind "${options[@]}" "$@"
fi
