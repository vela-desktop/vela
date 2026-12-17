#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""vela-bench-desktop --workspace against a private Vela compositor.

The P3 motion integration covers the fixture's normal create/remove cycle;
this covers what must not happen: creating twice, removing from another
workspace, removing a workspace the fixture did not add, removing the last
one."""
from pathlib import Path
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests/functional"))
from harness import Session, isolate_from_host, tool  # noqa: E402

FIXTURE = 'Vela benchmark fixture'


class FakeVela:
    """The command socket of a Vela session, one command per connection, as
    the adapter speaks it: a workspaces state with stable ids, workspace new,
    rename-id and close-id. `on_rename` decides what a rename does."""

    def __init__(self, directory, on_rename):
        self.path = Path(directory) / 'vela-wayland-fake.sock'
        self.state = {'current': 0, 'names': [''], 'ids': [1]}
        self.next_id = 2
        self.seen = []
        self.on_rename = on_rename
        self.listener = None
        self.unbind_on_ack = False
        self.stop = threading.Event()
        self.bind()
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def bind(self):
        listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        listener.bind(str(self.path))
        listener.listen(16)
        listener.settimeout(.05)
        self.listener = listener

    def unbind(self):
        self.listener.close()
        self.path.unlink()
        self.listener = None

    def add(self, name):
        self.state['names'].append(name)
        self.state['ids'].append(self.next_id)
        self.next_id += 1

    def remove(self, workspace_id):
        if workspace_id in self.state['ids']:
            index = self.state['ids'].index(workspace_id)
            del self.state['names'][index], self.state['ids'][index]

    def serve(self):
        unbound_at = None
        while not self.stop.is_set():
            if self.listener is None:
                # Back once the adapter has certainly tried to connect for
                # its rename; its rollback keeps trying for a second.
                if time.monotonic() - unbound_at >= .1:
                    self.bind()
                time.sleep(.01)
                continue
            try:
                conn, _ = self.listener.accept()
            except TimeoutError:
                continue
            with conn:
                data = conn.recv(4096).decode(errors='replace')
                self.seen.append(data.strip())
                words = data.split(maxsplit=3)
                if data == 'workspaces\n':
                    reply = (json.dumps(self.state) + '\n').encode()
                    if self.unbind_on_ack and len(self.state['names']) == 2:
                        # Gone before the adapter reads the acknowledgement:
                        # its rename cannot connect.
                        self.unbind_on_ack = False
                        self.unbind()
                        unbound_at = time.monotonic()
                    conn.sendall(reply)
                elif data == 'workspace new\n':
                    self.add('')
                elif words[:2] == ['workspace', 'rename-id']:
                    self.on_rename(self, int(words[2]), words[3].rstrip('\n'))
                elif words[:2] == ['workspace', 'close-id']:
                    self.remove(int(words[2]))

    def close(self):
        self.stop.set()
        self.thread.join(timeout=3)
        if self.listener:
            self.listener.close()


def rename(fake, workspace_id, name):
    fake.state['names'][fake.state['ids'].index(workspace_id)] = name


def replace(fake, workspace_id, name):
    # Someone closes the new workspace and adds one of theirs, with the
    # fixture's name, in its place.
    fake.remove(workspace_id)
    fake.add(name)


def fake_vela_socket_rollback_checks():
    """The adapter removes the workspace it saw appear, by its id, whatever
    stops the creation, and never another one in its place."""
    scenarios = {
        # The rename never reaches Vela: the transport fails.
        'rename-transport-fails': (rename, True, 'workspace socket connection failed', [''], [1]),
        # Vela takes the rename but never applies it: the state does not settle.
        'rename-not-applied': (lambda *_: None, False, 'did not settle', [''], [1]),
        # Ours is replaced under the fixture's name before it settles.
        'replaced-under-fixture-name': (replace, False, 'did not settle', ['', FIXTURE], [1, 3]),
    }
    for scenario, (on_rename, unbind, message, names, ids) in scenarios.items():
        with tempfile.TemporaryDirectory(prefix='vela-ws-fake-') as tmp:
            fake = FakeVela(tmp, on_rename)
            fake.unbind_on_ack = unbind
            try:
                env = dict(os.environ, XDG_RUNTIME_DIR=tmp, WAYLAND_DISPLAY='wayland-fake')
                result = subprocess.run([tool('vela-bench-desktop'), '--workspace', 'vela', 'create'],
                                        env=env, capture_output=True, text=True, timeout=15)
            finally:
                fake.close()
            assert result.returncode != 0 and message in result.stderr, (scenario, result.stderr)
            assert (fake.state['names'], fake.state['ids']) == (names, ids), (scenario, fake.state, fake.seen)
            assert 'workspace rename-id 2 ' + FIXTURE in fake.seen or unbind, (scenario, fake.seen)
            closes = [command for command in fake.seen if command.startswith('workspace close-id')]
            assert closes == (['workspace close-id 2'] if ids == [1] else []), (scenario, fake.seen)


def workspace(env, operation, *arguments, ok=True):
    result = subprocess.run([tool('vela-bench-desktop'), '--workspace', 'vela', operation, *arguments], env=env,
                            capture_output=True, text=True, timeout=30)
    assert (result.returncode == 0) == ok, (operation, result.returncode, result.stdout, result.stderr)
    return json.loads(result.stdout) if ok else result.stderr


def settle(vela, count):
    deadline = time.monotonic() + 5
    while len(vela.query('workspaces')['names']) != count:
        assert time.monotonic() < deadline, f'expected {count} workspaces'
        time.sleep(.05)


def main():
    # A runtime directory of its own: the compositor refuses its command
    # socket without a private one, and CTest may pass none.
    isolate_from_host()
    with Session(size='1280x720@60') as vela:
        env = vela.client_env
        initial = workspace(env, 'state')
        assert (initial['count'], initial['current_index'], initial['event']) == (1, 0, 'workspace-state'), initial
        created = workspace(env, 'create')
        assert created['count'] == 2 and created['names'][1] == FIXTURE and created['current_index'] == 0, created
        ours = created['ids'][1]
        assert ours != initial['ids'][0], created
        # Creating again adds nothing: the fixture only fills a one-workspace desktop.
        assert workspace(env, 'create')['names'] == created['names']
        # Never removed from another workspace than the first.
        vela.command('workspace switch 1')
        deadline = time.monotonic() + 5
        while vela.query('workspaces')['current'] != 1:
            assert time.monotonic() < deadline
            time.sleep(.05)
        assert 'refusing' in workspace(env, 'remove', ours, ok=False)
        vela.command('workspace switch 0')
        # Nor by an id that is not the fixture's.
        assert 'refusing' in workspace(env, 'remove', initial['ids'][0], ok=False)
        removed = workspace(env, 'remove', ours)
        assert removed['count'] == 1 and removed['names'] == initial['names'], removed
        assert removed['ids'] == initial['ids'], removed
        # Nothing left of ours; a workspace someone else added, even under
        # the fixture's name at the fixture's place, is not ours.
        assert 'refusing' in workspace(env, 'remove', ours, ok=False)
        vela.command('workspace new')
        settle(vela, 2)
        vela.command('workspace rename 1 ' + FIXTURE)
        deadline = time.monotonic() + 5
        while vela.query('workspaces')['names'][1] != FIXTURE:
            assert time.monotonic() < deadline
            time.sleep(.05)
        assert 'refusing' in workspace(env, 'remove', ours, ok=False)
        # The compositor's own guard: a gone id closes nothing.
        vela.command(f'workspace close-id {ours}')
        replacement = workspace(env, 'state')
        assert replacement['count'] == 2 and replacement['ids'][1] != ours, replacement
        vela.command(f"workspace close-id {replacement['ids'][1]}")
        settle(vela, 1)
    fake_vela_socket_rollback_checks()
    print('vela-bench-desktop --workspace refuses everything but its own fixture.')


if __name__ == '__main__':
    main()
