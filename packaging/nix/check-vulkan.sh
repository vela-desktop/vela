#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Start the unwrapped executables on a private X server with Mesa's CPU
# Vulkan driver. Exercise the installed qt.conf and prove scene creation.
set -eu

for app in vela-settings vela-files; do
    env -u QT_PLUGIN_PATH -u QML2_IMPORT_PATH -u QML_IMPORT_PATH \
        QT_QPA_PLATFORM=xcb QT_QPA_PLATFORMTHEME=generic QT_FORCE_STDERR_LOGGING=1 \
        "$1/bin/$app" 2> "$app.log" &
    pid=$!
    for _ in {1..100}; do
        if ! kill -0 "$pid" 2>/dev/null || grep -q 'Qt Quick renders with Vulkan' "$app.log"; then
            break
        fi
        sleep 0.1
    done
    if [[ $(readlink "/proc/$pid/exe") != "$1/bin/$app" ]] || ! grep -q 'Qt Quick renders with Vulkan' "$app.log"; then
        echo "Failed to start $1/bin/$app with Vulkan" >&2
        cat "$app.log" >&2
        kill "$pid" 2>/dev/null || true
        wait "$pid" || true
        exit 1
    fi
    kill "$pid"
    wait "$pid" || true
done
