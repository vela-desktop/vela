#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""An app with a menu bar for the functional tests: a com.canonical.dbusmenu on
the session bus, and vela-pattern as its window, which says where the menu is.

    fake_menu_app.py <vela-pattern> [<its arguments>...]

It prints what the app hears ("opened 1", "clicked 21"...), and runs until its
window closes."""

import subprocess
import sys

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

MENU = "com.canonical.dbusmenu"
PATH = "/MenuBar/1"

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


def main():
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()
    menu = Menu(bus, PATH)
    window = subprocess.Popen([sys.argv[1], "--decorated", "--app-menu", bus.get_unique_name(), PATH, *sys.argv[2:]])
    loop = GLib.MainLoop()
    GLib.child_watch_add(GLib.PRIORITY_DEFAULT, window.pid, lambda *_: loop.quit())
    try:
        loop.run()
    finally:
        window.terminate()
    del menu


if __name__ == "__main__":
    main()
