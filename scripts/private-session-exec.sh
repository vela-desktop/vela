#!/bin/sh
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# The Python supervisor validates the compositor and optional shell paths.
# Keep the Popen invocation fixed rather than accepting arbitrary CLI options.
set -eu
if [ -n "${VELA_PRIVATE_DBUS_CONFIG:-}" ]; then
    # Start the private session bus inside the supervisor's disposable home and
    # subreaper tree, without leaking the host display to D-Bus-activated services.
    export VELA_PRIVATE_HOST_WAYLAND_DISPLAY="${WAYLAND_DISPLAY:-}"
    export VELA_PRIVATE_HOST_DISPLAY="${DISPLAY:-}"
    dbus_config="$VELA_PRIVATE_DBUS_CONFIG"
    unset VELA_PRIVATE_DBUS_CONFIG WAYLAND_DISPLAY DISPLAY
    exec dbus-run-session --config-file="$dbus_config" -- /bin/sh "$0"
fi
if [ -n "${VELA_PRIVATE_HOST_WAYLAND_DISPLAY:-}" ]; then
    export WAYLAND_DISPLAY="$VELA_PRIVATE_HOST_WAYLAND_DISPLAY"
fi
if [ -n "${VELA_PRIVATE_HOST_DISPLAY:-}" ]; then
    export DISPLAY="$VELA_PRIVATE_HOST_DISPLAY"
fi
unset VELA_PRIVATE_HOST_WAYLAND_DISPLAY VELA_PRIVATE_HOST_DISPLAY
if [ -n "${VELA_PRIVATE_SHELL:-}" ]; then
    exec "$VELA_PRIVATE_COMPOSITOR" -s "$VELA_PRIVATE_SHELL"
else
    exec "$VELA_PRIVATE_COMPOSITOR"
fi
