#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""An app with a menu bar for the functional tests: a com.canonical.dbusmenu on
the session bus, and vela-pattern as its window, which says where the menu is.

    fake_menu_app.py <vela-pattern> [<its arguments>...]
    fake_menu_app.py --register <vela-x11> [<its arguments>...]

With --register it is an X11 window, and the menu is registered with
com.canonical.AppMenu.Registrar, until SIGUSR1. It prints what the app hears ("opened 1", "clicked 21"...), and runs until its
window closes."""

import os
import signal
import subprocess
import sys
import tempfile

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

MENU = "com.canonical.dbusmenu"
PATH = "/MenuBar/1"
REGISTRAR = "com.canonical.AppMenu.Registrar"

# id: (label, properties, children)
ENTRIES = {
    0: ("", {}, [1, 2, 3]),
    1: ("_File", {}, [11, 12]),
    11: ("_New", {}, []),
    12: ("_Quit", {}, []),
    2: ("_Edit", {}, [21, 22]),
    21: ("_Copy", {}, []),
    22: ("_Paste", {"enabled": False}, []),
    3: ("_Help", {}, [31]),
    31: ("_About", {}, []),
}


def node(identifier, depth):
    label, more, children = ENTRIES[identifier]
    properties = {"label": label, **more}
    if children:
        properties["children-display"] = "submenu"
    inner = [node(child, depth - 1) for child in children] if depth else []
    return dbus.Struct((dbus.Int32(identifier), dbus.Dictionary(properties, signature="sv"),
                        dbus.Array(inner, signature="v")), signature="ia{sv}av", variant_level=1)


class Menu(dbus.service.Object):
    @dbus.service.method(MENU, in_signature="iias", out_signature="u(ia{sv}av)")
    def GetLayout(self, parent, depth, _names):
        root = node(parent, depth if depth >= 0 else 16)
        return dbus.UInt32(1), dbus.Struct(tuple(root), signature="ia{sv}av")

    @dbus.service.method(MENU, in_signature="i", out_signature="b")
    def AboutToShow(self, _identifier):
        return False

    @dbus.service.method(MENU, in_signature="isvu")
    def Event(self, identifier, event, _data, _time):
        print(event, int(identifier), flush=True)


def register(bus, number):
    """Once the window has written its number."""
    try:
        with open(number, encoding="ascii") as file:
            window = dbus.UInt32(int(file.read(), 16))
    except (FileNotFoundError, ValueError):
        return True
    registrar = dbus.Interface(bus.get_object(REGISTRAR, "/com/canonical/AppMenu/Registrar"), REGISTRAR)
    registrar.RegisterWindow(window, dbus.ObjectPath(PATH))

    def unregister():
        again = bus.get_object(REGISTRAR, "/com/canonical/AppMenu/Registrar")
        dbus.Interface(again, REGISTRAR).UnregisterWindow(window)

    GLib.unix_signal_add(GLib.PRIORITY_DEFAULT, signal.SIGUSR1, unregister)
    return False


def main():
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()
    menu = Menu(bus, PATH)
    loop = GLib.MainLoop()
    if sys.argv[1] == "--register":
        directory = tempfile.TemporaryDirectory()
        number = os.path.join(directory.name, "window")
        window = subprocess.Popen([sys.argv[2], "--id-file", number, *sys.argv[3:]])
        GLib.timeout_add(50, register, bus, number)
    else:
        window = subprocess.Popen(
            [sys.argv[1], "--decorated", "--app-menu", bus.get_unique_name(), PATH, *sys.argv[2:]])
    GLib.child_watch_add(GLib.PRIORITY_DEFAULT, window.pid, lambda *_: loop.quit())
    try:
        loop.run()
    finally:
        window.terminate()
    del menu


if __name__ == "__main__":
    main()
