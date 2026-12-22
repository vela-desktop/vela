#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""A fake UPower with a mouse at 10%, on a private D-Bus bus.

It stands for a host's system bus in test_shell.HostIsolationControl: the
shell given this bus shows the low battery notification, so the test that a
fresh isolated session shows none can be trusted on a machine with no
wireless mouse (a real one at 10% is how the leak was found).

    fake_upower.py ADDRESS
"""

import sys

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

UPOWER = "org.freedesktop.UPower"
DEVICE = "org.freedesktop.UPower.Device"
PROPERTIES = "org.freedesktop.DBus.Properties"
ROOT = "/org/freedesktop/UPower"
MOUSE = ROOT + "/devices/mouse_hidpp_battery_0"
DISPLAY_DEVICE = ROOT + "/devices/DisplayDevice"

# UPower's values: Type 5 is a mouse, State 2 discharging, WarningLevel 3
# low, BatteryLevel 1 none (a real percentage, not a coarse level).
DEVICES = {
    MOUSE: {"Type": dbus.UInt32(5), "Model": "Test Mouse", "NativePath": "hidpp_battery_0",
            "Percentage": dbus.Double(10.0), "State": dbus.UInt32(2), "WarningLevel": dbus.UInt32(3),
            "BatteryLevel": dbus.UInt32(1), "IsPresent": dbus.Boolean(True), "PowerSupply": dbus.Boolean(False)},
    # A desktop's: there, of unknown type, not present.
    DISPLAY_DEVICE: {"Type": dbus.UInt32(0), "IsPresent": dbus.Boolean(False), "State": dbus.UInt32(0),
                     "Percentage": dbus.Double(0.0), "WarningLevel": dbus.UInt32(1), "PowerSupply": dbus.Boolean(True)},
}


class UPower(dbus.service.Object):
    @dbus.service.method(UPOWER, in_signature="", out_signature="ao")
    def EnumerateDevices(self):
        return [dbus.ObjectPath(path) for path in DEVICES if path != DISPLAY_DEVICE]


class Device(dbus.service.Object):
    def __init__(self, bus, path):
        super().__init__(bus, path)
        self.properties = DEVICES[path]

    @dbus.service.method(PROPERTIES, in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface):
        return dbus.Dictionary(self.properties, signature="sv") if interface == DEVICE else {}

    @dbus.service.method(PROPERTIES, in_signature="ss", out_signature="v")
    def Get(self, interface, name):
        return self.properties[name]


def main():
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.bus.BusConnection(sys.argv[1])
    objects = [UPower(bus, ROOT)] + [Device(bus, path) for path in DEVICES]
    # The name only after the objects: whoever waits for it finds them ready.
    name = dbus.service.BusName(UPOWER, bus)
    print("ready", flush=True)
    GLib.MainLoop().run()
    del name, objects


if __name__ == "__main__":
    main()
