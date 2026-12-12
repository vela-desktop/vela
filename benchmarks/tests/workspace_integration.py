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
from harness import Session, tool  # noqa: E402

FIXTURE = 'Vela benchmark fixture'


def fake_vela_socket_rollback_checks():
    """Verify rollback when rename fails transiently and when index 1 is renamed externally."""
    # Case 1: workspace new succeeds, rename fails once (socket closed mid-handshake/EOF),
    # endpoint recovers and rollback removes the newly created unnamed workspace.
    for scenario in ('rename-fail-rolls-back-unnamed', 'settle-fail-preserves-replaced-workspace'):
        with tempfile.TemporaryDirectory(prefix='vela-ws-fake-') as tmp:
            sock_path = Path(tmp) / 'vela-wayland-fake.sock'
            server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            server.bind(str(sock_path))
            server.listen(16)
            server.settimeout(5)
            state = {'names': [''], 'current': 0}
            seen = []
            stop = threading.Event()
            rename_dropped = [False]

            def serve():
                while not stop.is_set():
                    try:
                        conn, _ = server.accept()
                    except TimeoutError:
                        continue
                    except OSError:
                        break
                    with conn:
                        data = conn.recv(4096).decode(errors='replace')
                        seen.append(data.strip())
                        if data == 'workspaces\n':
                            conn.sendall((json.dumps(state) + '\n').encode())
                        elif data == 'workspace new\n':
                            state['names'].append('')
                        elif data.startswith('workspace rename 1 '):
                            # Simulate external replacement with a user workspace name.
                            state['names'][1] = 'User work'
                        elif data == 'workspace close 1\n':
                            if len(state['names']) > 1:
                                state['names'].pop(1)

            if scenario == 'rename-fail-rolls-back-unnamed':
                # Close listener right after the ack workspaces query so rename fails connect(),
                # then re-bind 150 ms later so rollback reconnects and closes the unnamed workspace!
                def serve_rename_fail():
                    nonlocal server
                    ack_queries = 0
                    while not stop.is_set():
                        try:
                            conn, _ = server.accept()
                        except TimeoutError:
                            continue
                        except OSError:
                            break
                        with conn:
                            data = conn.recv(4096).decode(errors='replace')
                            seen.append(data.strip())
                            if data == 'workspaces\n':
                                conn.sendall((json.dumps(state) + '\n').encode())
                                if len(state['names']) == 2:
                                    ack_queries += 1
                                    if ack_queries == 1 and not rename_dropped[0]:
                                        rename_dropped[0] = True
                                        server.close()
                                        sock_path.unlink(missing_ok=True)
                                        time.sleep(.15)
                                        rebound = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                                        rebound.bind(str(sock_path))
                                        rebound.listen(16)
                                        rebound.settimeout(5)
                                        server = rebound
                            elif data == 'workspace new\n':
                                state['names'].append('')
                            elif data == 'workspace close 1\n':
                                if len(state['names']) > 1:
                                    state['names'].pop(1)
                thread = threading.Thread(target=serve_rename_fail, daemon=True)
            else:
                thread = threading.Thread(target=serve, daemon=True)
            thread.start()
            try:
                env = dict(os.environ, XDG_RUNTIME_DIR=tmp, WAYLAND_DISPLAY='wayland-fake')
                result = subprocess.run([tool('vela-bench-desktop'), '--workspace', 'vela', 'create'],
                                        env=env, capture_output=True, text=True, timeout=15)
                assert result.returncode != 0, (scenario, result.stdout, result.stderr)
                if scenario == 'rename-fail-rolls-back-unnamed':
                    assert state['names'] == [''], (scenario, state, seen, result.stderr)
                    assert 'workspace close 1' in seen, (scenario, seen)
                else:
                    assert state['names'] == ['', 'User work'], (scenario, state, seen, result.stderr)
                    assert 'workspace close 1' not in seen, (scenario, seen)
            finally:
                stop.set()
                try:
                    server.close()
                except OSError:
                    pass
                thread.join(timeout=3)


def workspace(env, operation, ok=True):
    result = subprocess.run([tool('vela-bench-desktop'), '--workspace', 'vela', operation], env=env,
                            capture_output=True, text=True, timeout=30)
    assert (result.returncode == 0) == ok, (operation, result.returncode, result.stdout, result.stderr)
    return json.loads(result.stdout) if ok else result.stderr


def settle(vela, count):
    deadline = time.monotonic() + 5
    while len(vela.query('workspaces')['names']) != count:
        assert time.monotonic() < deadline, f'expected {count} workspaces'
        time.sleep(.05)


def main():
    with Session(size='1280x720@60') as vela:
        env = vela.client_env
        initial = workspace(env, 'state')
        assert (initial['count'], initial['current_index'], initial['event']) == (1, 0, 'workspace-state'), initial
        created = workspace(env, 'create')
        assert created['count'] == 2 and created['names'][1] == FIXTURE and created['current_index'] == 0, created
        # Creating again adds nothing: the fixture only fills a one-workspace desktop.
        assert workspace(env, 'create')['names'] == created['names']
        # Never removed from another workspace than the first.
        vela.command('workspace switch 1')
        deadline = time.monotonic() + 5
        while vela.query('workspaces')['current'] != 1:
            assert time.monotonic() < deadline
            time.sleep(.05)
        assert 'refusing' in workspace(env, 'remove', ok=False)
        vela.command('workspace switch 0')
        removed = workspace(env, 'remove')
        assert removed['count'] == 1 and removed['names'] == initial['names'], removed
        # Nothing left of ours, and a workspace someone else added is not ours.
        assert 'refusing' in workspace(env, 'remove', ok=False)
        vela.command('workspace new')
        settle(vela, 2)
        assert 'refusing' in workspace(env, 'remove', ok=False)
        assert workspace(env, 'state')['count'] == 2
    fake_vela_socket_rollback_checks()
    print('vela-bench-desktop --workspace refuses everything but its own fixture.')


if __name__ == '__main__':
    main()
