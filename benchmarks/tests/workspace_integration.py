#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise --workspace with a fake Vela socket and a private mock KWin bus."""

import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import unittest

FIXTURE = 'Vela benchmark fixture'
KWIN = 'org.kde.KWin.VirtualDesktopManager'


class WorkspaceAdapter(unittest.TestCase):
    def setUp(self):
        root = self.enterContext(tempfile.TemporaryDirectory(prefix='vela-workspace-', dir='/tmp'))
        self.env = {'HOME': root, 'PATH': '/usr/bin:/bin', 'XDG_RUNTIME_DIR': root, 'WAYLAND_DISPLAY': 'fake',
                    'DBUS_SESSION_BUS_ADDRESS': 'unix:path=' + root + '/no-user-bus',
                    'DBUS_SYSTEM_BUS_ADDRESS': 'unix:path=' + root + '/no-system-bus'}
        self.context = None

    def invoke(self, target, operation, *args, reply=None, error=None):
        with subprocess.Popen([ADAPTER, '--workspace', target, operation, *args], env=self.env,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as process:
            try:
                if reply is not None:
                    connection, _ = self.listener.accept()
                    with connection:
                        connection.settimeout(3)
                        self.assertEqual(connection.recv(256), b'workspaces\n')
                        connection.sendall((json.dumps(reply) + '\n').encode())
                deadline = time.monotonic() + 8
                while self.context and process.poll() is None and time.monotonic() < deadline:
                    while self.context.pending():
                        self.context.iteration(False)
                    time.sleep(.005)
                output, errors = process.communicate(timeout=3)
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait(timeout=3)
        if error is not None:
            self.assertNotEqual(process.returncode, 0)
            self.assertIn(error, errors)
            self.assertEqual(output, '')
            return None
        self.assertEqual(process.returncode, 0, errors)
        return json.loads(output)

    def test_vela_is_read_only_even_with_real_ids(self):
        self.listener = self.enterContext(socket.socket(socket.AF_UNIX))
        self.listener.bind(str(Path(self.env['XDG_RUNTIME_DIR']) / 'vela-fake.sock'))
        self.listener.listen()
        self.listener.settimeout(3)
        for args in (('create',), ('remove', '2')):
            self.invoke('vela', *args, error='read-only')
        single = {'names': ['Main'], 'current': 0}
        pair = {'names': ['Main', 'Other'], 'current': 1}
        for state, ids, stable in ((single, ['0'], False), (pair, ['0', '1'], False),
                                   (dict(pair, ids=[34, 78]), ['34', '78'], True)):
            result = self.invoke('vela', 'state', reply=state)
            self.assertEqual(result['names'], state['names'])
            self.assertEqual(result['current_index'], state['current'])
            self.assertEqual(result['ids'], ids)
            self.assertIs(result['stable_ids'], stable)
            self.assertNotIn('created_id', result)
        for invalid in ([2], [2, 2], [0, 7]):
            self.invoke('vela', 'state', reply=dict(pair, ids=invalid), error='invalid')

    def fake_kwin(self, after_ack=None):
        try:
            from gi.repository import Gio, GLib
        except ImportError:
            self.skipTest('Gio Python bindings unavailable')
        if not shutil.which('dbus-daemon'):
            self.skipTest('dbus-daemon unavailable')
        daemon = Gio.TestDBus.new(Gio.TestDBusFlags.NONE)
        daemon.up()
        self.addCleanup(daemon.down)
        address = daemon.get_bus_address()
        self.assertTrue(address)
        self.env['DBUS_SESSION_BUS_ADDRESS'] = address
        flags = Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION
        bus = Gio.DBusConnection.new_for_address_sync(address, flags, None, None)
        self.addCleanup(bus.close_sync, None)
        self.context = GLib.MainContext.default()
        self.desktops = [('first', 'Main')]
        self.active = 'first'
        self.calls = []
        interface = Gio.DBusNodeInfo.new_for_xml(f"""<node><interface name="{KWIN}">
          <property name="current" type="s" access="read"/>
          <property name="count" type="u" access="read"/>
          <property name="desktops" type="a(uss)" access="read"/>
          <method name="createDesktop"><arg type="u" direction="in"/><arg type="s" direction="in"/></method>
          <method name="removeDesktop"><arg type="s" direction="in"/></method>
        </interface></node>""")

        def get_property(connection, sender, path, interface, name):
            nonlocal after_ack
            if name == 'current':
                return GLib.Variant('s', self.active)
            if name == 'count':
                return GLib.Variant('u', len(self.desktops))
            reply = GLib.Variant('a(uss)', [(i, *item) for i, item in enumerate(self.desktops)])
            if len(self.desktops) == 2 and after_ack:
                self.desktops[1] = after_ack
                after_ack = None
            return reply

        def method(connection, sender, path, interface, member, parameters, invocation):
            args = parameters.unpack()
            self.calls.append((member, *args))
            if member == 'createDesktop':
                self.desktops.insert(args[0], ('added', args[1]))
            elif member == 'removeDesktop':
                self.desktops = [item for item in self.desktops if item[0] != args[0]]
            invocation.return_value(GLib.Variant('()', ()))

        registration = bus.register_object('/VirtualDesktopManager', interface.interfaces[0], method, get_property, None)
        self.addCleanup(bus.unregister_object, registration)
        answer = bus.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus', 'RequestName',
                               GLib.Variant('(su)', ('org.kde.KWin', 4)), None, Gio.DBusCallFlags.NONE, 3000, None)
        self.assertEqual(answer.unpack(), (1,))

    def test_plasma_removal_requires_the_id_of_the_created_desktop(self):
        self.fake_kwin()
        initial = self.invoke('plasma', 'state')
        created = self.invoke('plasma', 'create')
        self.assertTrue(created['stable_ids'])
        self.assertEqual(created['created_id'], 'added')
        self.assertNotIn('created_id', self.invoke('plasma', 'create'))
        self.invoke('plasma', 'remove', error='refusing')
        self.invoke('plasma', 'remove', 'first', error='refusing')
        self.active = 'added'
        self.invoke('plasma', 'remove', 'added', error='refusing')
        self.active = 'first'
        restored = self.invoke('plasma', 'remove', created['created_id'])
        self.assertEqual(restored['ids'], initial['ids'])
        self.assertEqual(restored['names'], initial['names'])
        self.invoke('plasma', 'remove', 'added', error='refusing')
        self.desktops.append(('another', FIXTURE))
        self.invoke('plasma', 'remove', 'added', error='refusing')
        self.assertEqual(self.calls, [('createDesktop', 1, FIXTURE), ('removeDesktop', 'added')])

    def test_plasma_failed_settle_rolls_back_by_id_even_if_renamed(self):
        self.fake_kwin(after_ack=('added', 'Renamed before confirmation'))
        self.invoke('plasma', 'create', error='did not settle')
        self.assertEqual(self.desktops, [('first', 'Main')])
        self.assertEqual(self.calls, [('createDesktop', 1, FIXTURE), ('removeDesktop', 'added')])

    def test_plasma_never_removes_a_replacement_with_the_same_name(self):
        self.fake_kwin(after_ack=('another', FIXTURE))
        self.invoke('plasma', 'create', error='did not settle')
        self.assertEqual(self.desktops, [('first', 'Main'), ('another', FIXTURE)])
        self.assertEqual(self.calls, [('createDesktop', 1, FIXTURE)])


if __name__ == '__main__':
    if os.getuid() == 0:
        raise SystemExit(77)
    ADAPTER = sys.argv.pop(1)
    unittest.main()
