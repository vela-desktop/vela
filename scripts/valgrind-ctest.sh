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
if [[ $1 == "${BASH_SOURCE[0]%/*}/qt-test-xdg.py" ]]; then
    launcher=$1
    shift
    exec "$launcher" valgrind "${options[@]}" "$@"
fi
exec valgrind "${options[@]}" "$@"
