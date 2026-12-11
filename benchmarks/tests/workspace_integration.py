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
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests/functional"))
from harness import Session, tool  # noqa: E402

FIXTURE = 'Vela benchmark fixture'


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
    print('vela-bench-desktop --workspace refuses everything but its own fixture.')


if __name__ == '__main__':
    main()
