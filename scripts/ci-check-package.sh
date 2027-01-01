#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
# Run only after installing vela-git in a fresh Arch container.
set -euo pipefail
fail() { printf '::error::%s\n' "$*" >&2; exit 1; }
package="${VELA_PACKAGE_NAME:-vela-git}"
case "$package" in vela|vela-git) ;; *) echo "Invalid package identity" >&2; exit 1 ;; esac
pacman -Q "$package"
pacman -Qk "$package"
pacman -Q xorg-xwayland >/dev/null || fail "Missing Xwayland package"
[[ -x /usr/bin/Xwayland ]] || fail "Missing Xwayland binary"
for program in vela-compositor vela-shell vela-files vela-settings vela-lock vela-session vela-update vela-report; do
    command -v "$program" >/dev/null || fail "Missing executable: $program"
done
for path in \
    /usr/share/wayland-sessions/vela.desktop \
    /usr/share/applications/vela-files.desktop \
    /usr/share/applications/vela-report.desktop \
    /usr/share/applications/vela-settings.desktop \
    /usr/lib/vela/report/vela_report/cli.py \
    /usr/share/xdg-desktop-portal/vela-portals.conf \
    /usr/share/xdg-desktop-portal/portals/vela.portal \
    /usr/share/xdg-desktop-portal/portals/vela-apps.portal \
    /usr/share/dbus-1/services/org.freedesktop.impl.portal.desktop.vela.service \
    /usr/share/dbus-1/services/org.freedesktop.impl.portal.desktop.vela.apps.service \
    /usr/lib/systemd/user/xdg-desktop-portal-vela-apps.service \
    /usr/share/libalpm/hooks/vela-qt-private-rebuild.hook \
    /usr/lib/systemd/user/vela-session.target \
    /usr/lib/udev/rules.d/70-vela-i2c.rules \
    /usr/lib/modules-load.d/vela-i2c.conf \
    /etc/xdg/xdg-desktop-portal-wlr/Vela \
    /etc/pam.d/vela-lock; do
    test -f "$path" || fail "Missing installed file: $path"
done
grep -Fq 'Exec=/usr/bin/vela-session' /usr/share/wayland-sessions/vela.desktop \
    || fail "Session entry does not launch /usr/bin/vela-session"
# Qt registers these IDs with the host portal. Neither entry should open a second UI.
for program in /usr/bin/vela-shell /usr/lib/vela/vela-polkit-prompt; do
    app_id=${program##*/}
    entry=/usr/share/applications/$app_id.desktop
    grep -Fxq 'Type=Application' "$entry" || fail "Missing or invalid desktop entry for $app_id"
    grep -Fxq 'NoDisplay=true' "$entry" || fail "$app_id must stay out of app menus"
    if grep -Eq '^(Hidden=true$|TryExec=)' "$entry"; then
        fail "Hidden or TryExec can prevent the host portal from finding $app_id"
    fi
    grep -Fxq "Exec=\"$program\" --help" "$entry" || fail "$app_id must only print help when launched from its entry"
    "$program" --help | grep -Fq "Usage: $app_id" || fail "$app_id --help failed"
done
vela-report --help >/dev/null || fail "The reporting CLI cannot load its Python modules"
for helper in vela-bluetooth vela-brightness vela-login-watch vela-polkit-agent vela-polkit-prompt vela-report-gui \
    vela-update-daemon vela-update-state xdg-desktop-portal-vela xdg-desktop-portal-vela-apps; do
    test -x "/usr/lib/vela/$helper" || fail "Missing helper: /usr/lib/vela/$helper"
done
# Without sd-bus the helper builds, but can't change a laptop's backlight.
ldd /usr/lib/vela/vela-brightness | grep -Fq libsystemd.so \
    || fail "vela-brightness was built without sd-bus (libsystemd)"
# vela-bluetooth is built only with libsystemd (sd-bus, sd-event).
ldd /usr/lib/vela/vela-bluetooth | grep -Fq libsystemd.so \
    || fail "vela-bluetooth doesn't link libsystemd"
# So is vela-update-daemon (sd-json too); without it Settings > Updates
# says the update service isn't running.
ldd /usr/lib/vela/vela-update-daemon | grep -Fq libsystemd.so \
    || fail "vela-update-daemon doesn't link libsystemd"
for program in vela-compositor vela-shell vela-files vela-settings vela-lock \
    /usr/lib/vela/vela-bluetooth /usr/lib/vela/vela-brightness /usr/lib/vela/vela-login-watch \
    /usr/lib/vela/vela-polkit-agent /usr/lib/vela/vela-polkit-prompt \
    /usr/lib/vela/vela-report-gui /usr/lib/vela/vela-update-daemon; do
    path=$(command -v "$program")
    if ldd "$path" | grep -q 'not found'; then
        ldd "$path" >&2
        fail "$program has an unresolved runtime library"
    fi
done
# GTK supplies the default generic portals; wlr supplies screen capture.
# xdg-terminal-exec: the terminal Settings > Updates runs vela-update in.
for required in konsole breeze-icons xdg-desktop-portal xdg-desktop-portal-gtk xdg-desktop-portal-wlr xdg-utils \
    xdg-terminal-exec; do
    pacman -Q "$required" >/dev/null || fail "Missing desktop integration: $required"
done
for foreign_de in xdg-desktop-portal-kde plasma-workspace gnome-shell; do
    if pacman -Q "$foreign_de" >/dev/null 2>&1; then
        fail "Standalone install unexpectedly pulled in $foreign_de"
    fi
done
if pacman -Q base-devel >/dev/null 2>&1; then
    fail "base-devel should only be installed when a local build is requested"
fi
[[ -x /usr/lib/vela/vela-qt-rebuild-notice ]] || fail 'Missing Qt rebuild notification helper'
[[ -x /usr/lib/vela/vela-cpu-check ]] || fail 'Missing CPU compatibility preflight helper'
grep -Fxq 'Target = qt6-base' /usr/share/libalpm/hooks/vela-qt-private-rebuild.hook \
    || fail 'Qt upgrade hook must match qt6-base'
grep -Fxq 'Exec = /usr/lib/vela/vela-qt-rebuild-notice' /usr/share/libalpm/hooks/vela-qt-private-rebuild.hook \
    || fail 'Qt upgrade hook must run the installed notification helper'
for executable in git curl sudo flock setsid systemd-inhibit xdg-open xdg-email; do
    command -v "$executable" >/dev/null || fail "Missing vela-update prerequisite: $executable"
done
grep -Fxq 'org.freedesktop.impl.portal.Inhibit=vela' /usr/share/xdg-desktop-portal/vela-portals.conf \
    || fail "Inhibit must reach the Vela portal"
if ! grep -Fxq 'default=gtk;kde' /usr/share/xdg-desktop-portal/vela-portals.conf; then
    fail "Vela portal preferences must prefer GTK with an optional KDE fallback"
fi
grep -Fxq 'Exec=/usr/lib/vela/xdg-desktop-portal-vela' /usr/share/dbus-1/services/org.freedesktop.impl.portal.desktop.vela.service \
    || fail "Invalid Inhibit portal activation path"
grep -Fxq 'Exec=/usr/lib/vela/xdg-desktop-portal-vela-apps' /usr/share/dbus-1/services/org.freedesktop.impl.portal.desktop.vela.apps.service \
    || fail "Invalid portal activation path"
grep -Fxq 'ExecStart=/usr/lib/vela/xdg-desktop-portal-vela-apps' /usr/lib/systemd/user/xdg-desktop-portal-vela-apps.service \
    || fail "Invalid portal unit path"
for interface in FileChooser Settings; do
    grep -Fxq "org.freedesktop.impl.portal.${interface}=vela-apps;gtk;kde" /usr/share/xdg-desktop-portal/vela-portals.conf \
        || fail "Vela must provide the $interface portal"
done
for interface in ScreenCast Screenshot; do
    if ! grep -Fxq "org.freedesktop.impl.portal.${interface}=wlr" /usr/share/xdg-desktop-portal/vela-portals.conf; then
        fail "Vela portal preferences must keep ${interface} on wlr"
    fi
done
echo "Standalone package smoke check passed; graphical login was not tested."
