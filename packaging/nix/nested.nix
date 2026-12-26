# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
#
# vela-nested: Vela in a window of the current Wayland session, with a
# temporary home (scripts/private-session.py) and its own session bus, to try it
# without installing.
{
  lib,
  writeShellApplication,
  python3,
  dbus,
  libarchive,
  xdg-utils,
  kdePackages,
  hicolor-icon-theme,
  vela,
}:

let
  scripts = lib.fileset.toSource {
    root = ../../scripts;
    fileset = lib.fileset.unions [
      ../../scripts/private-session.py
      ../../scripts/private-session-exec.sh
    ];
  };
  # What a system with Vela installed has in its own data directories.
  data = lib.makeSearchPath "share" [
    vela
    kdePackages.breeze-icons
    hicolor-icon-theme
  ];
in
writeShellApplication {
  name = "vela-nested";
  runtimeInputs = [
    dbus
    libarchive
    python3
    xdg-utils
  ];
  text = ''
    # Without a session around it the compositor would take the console.
    if [ -z "''${WAYLAND_DISPLAY:-}" ]; then
      echo "vela-nested: start it from a terminal of a Wayland session" >&2
      exit 1
    fi
    # Host Qt paths take precedence over qt.conf and can pull ABI-incompatible
    # plugins or QML modules from a host desktop (e.g. Plasma 6 / Konsole).
    unset QT_PLUGIN_PATH QML2_IMPORT_PATH QML_IMPORT_PATH \
      QT_QPA_PLATFORMTHEME QT_QPA_PLATFORM QT_STYLE_OVERRIDE
    export WLR_BACKENDS=wayland
    export XDG_DATA_DIRS="${data}:''${XDG_DATA_DIRS:-/run/current-system/sw/share:/usr/local/share:/usr/share}"
    # Start the private session bus inside private-session.py so D-Bus-activated
    # services inherit the temporary home, stay off the host display, and are
    # reaped on exit.
    export VELA_PRIVATE_DBUS_CONFIG="${dbus}/share/dbus-1/session.conf"
    exec python3 ${scripts}/private-session.py ${vela}/bin/vela-compositor -s ${vela}/bin/vela-shell
  '';
}
