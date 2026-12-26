#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
# CTest must expose the executable to ci-lanes.py. Only run the exact
# command registered by CMake, including any private D-Bus launcher.
set -euo pipefail

prepare_qt_test() {
    local key arg index=0
    if [[ $# == 0 || ${VELA_TEST_XDG_ARGC-} != "$#" ]]; then
        echo "Missing or mismatched Qt test registration" >&2
        return 2
    fi
    qt_command=()
    for arg in "$@"; do
        key=VELA_TEST_XDG_ARG_$index
        if [[ ! -v $key || ${!key} != "$arg" ]]; then
            echo "Unexpected Qt test argument at index $index" >&2
            return 2
        fi
        qt_command+=("${!key}")
        unset "$key"
        index=$((index + 1))
    done
    unset VELA_TEST_XDG_ARGC

    # Short paths leave room for Unix socket names even in deep build trees.
    qt_root=$(mktemp -d /tmp/vela-qt-XXXXXXXX)
    trap 'rm -rf -- "$qt_root"' EXIT
    for key in HOME XDG_CONFIG_HOME XDG_CACHE_HOME XDG_DATA_HOME XDG_STATE_HOME XDG_CONFIG_DIRS XDG_RUNTIME_DIR; do
        if [[ ,${VELA_TEST_XDG_KEEP-}, != *,"$key",* ]]; then
            mkdir -m 700 -- "$qt_root/$key"
            export "$key=$qt_root/$key"
        fi
    done
    unset VELA_TEST_XDG_KEEP
}

if [[ ${BASH_SOURCE[0]} == "$0" ]]; then
    prepare_qt_test "$@"
    "${qt_command[@]}"
fi
