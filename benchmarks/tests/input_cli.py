#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Exercise production F24 and desktop shortcut parsing against a link-only event sink."""
import json
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

# What the helper releases on every exit, pressed or not (the kernel drops
# releases of keys that are up): BTN_LEFT, Meta, Alt, Ctrl.
TEARDOWN = [(272, 0), (125, 0), (56, 0), (29, 0)]
SEARCH = [(code, value) for code in (47, 18, 38, 30, 48, 18, 49, 46, 35, 31, 46, 18, 49, 18) for value in (1, 0)]
# The desktop key writes in test order. Keep the button and Alt press
# before the corresponding release for the kernel loopback test.
SEQUENCES = {
    'launcher': [(125, 1), (125, 0)],
    'escape': [(1, 1), (1, 0)],
    'enter': [(28, 1), (28, 0)],
    'down': [(272, 1)],
    'up': [(272, 0)],
    'snap-left': [(125, 1), (105, 1), (105, 0), (125, 0)],
    'snap-right': [(125, 1), (106, 1), (106, 0), (125, 0)],
    'desktop': [(125, 1), (32, 1), (32, 0), (125, 0)],
    'close': [(56, 1), (62, 1), (62, 0), (56, 0)],
    'search': SEARCH,
    'alt-tab-begin': [(56, 1), (15, 1), (15, 0)],
    'alt-tab-end': [(56, 0)],
    'window-menu': [(56, 1), (57, 1), (57, 0), (56, 0)],
    'window-menu-plasma': [(56, 1), (61, 1), (61, 0), (56, 0)],
    'workspace-next': [(125, 1), (29, 1), (106, 1), (106, 0), (29, 0), (125, 0)],
    'workspace-previous': [(125, 1), (29, 1), (105, 1), (105, 0), (29, 0), (125, 0)],
    'workspace-first-plasma': [(29, 1), (59, 1), (59, 0), (29, 0)],
    'workspace-second-plasma': [(29, 1), (60, 1), (60, 0), (29, 0)],
    'maximize': [(125, 1), (103, 1), (103, 0), (125, 0)],
    'restore': [(125, 1), (108, 1), (108, 0), (125, 0)],
    'maximize-toggle': [(125, 1), (104, 1), (104, 0), (125, 0)],
    'pulse': [(194, 1), (194, 0)],
}


def run(binary, commands, desktop=True):
    result = subprocess.run([binary, *(["--desktop"] if desktop else [])], input=commands,
                            capture_output=True, text=True, timeout=5)
    events = [tuple(map(int, line.split()[1:])) for line in result.stderr.splitlines() if line.startswith("EVENT ")]
    keys = [event[1:] for event in events if event[0] == 1]
    rows = [json.loads(line) for line in result.stdout.splitlines()]
    return result, events, keys, rows


def main(binary):
    result, events, _, rows = run(binary, "pulse\npulse\nquit\n", desktop=False)
    assert result.returncode == 0, result.stderr
    assert events == [(1, 194, 1), (0, 0, 0), (1, 194, 0), (0, 0, 0)] * 2, events
    assert rows[0]["method"] == "linux-uinput-f24-v1", rows
    assert [row["action_id"] for row in rows[1:]] == [1, 2], rows
    assert all(row["before_monotonic_ns"] <= row["after_monotonic_ns"] for row in rows[1:]), rows
    for command in ("pulse extra\n", "point 0 0\n", "launcher\n"):
        result, events, _, rows = run(binary, command, desktop=False)
        assert result.returncode != 0 and not events and len(rows) == 1, (command, rows)
    # Maximize and restore both toggle on Plasma. The sink observes actual
    # evdev writes from the production parser, not a second shortcut mapping.
    result, _, keys, rows = run(binary, 'maximize-toggle\nmaximize-toggle\nquit\n')
    assert result.returncode == 0, result.stderr
    assert keys[:8] == [(125, 1), (104, 1), (104, 0), (125, 0)] * 2, keys
    assert [r['action_id'] for r in rows[1:]] == [1, 2], rows
    assert all(r['before_monotonic_ns'] <= r['after_monotonic_ns'] for r in rows[1:]), rows
    result, _, keys, rows = run(binary, 'maximize-toggle extra\n')
    assert result.returncode != 0 and len(rows) == 1 and not any(value == 1 for _, value in keys), (result, keys)
    for command in ('point 4294967296 0', 'point 0 4294967296', 'point 65536 0',
                    'point -1 0', 'point +1 0', 'point 1 2 extra', 'point 999999999999999999999999 0'):
        result, _, keys, rows = run(binary, command + '\n')
        assert result.returncode != 0 and len(rows) == 1, (command, result, rows)
        assert not any(line.startswith('EVENT 3 ') for line in result.stderr.splitlines()), command
    result, _, _, rows = run(binary, 'point 0 65535\nquit\n')
    assert result.returncode == 0 and len(rows) == 2, (result, rows)
    desktop_commands(binary)
    print('Production evdev F24 and shortcut/timestamp/guard checks passed; no kernel device used.')


def desktop_commands(binary):
    from vela_bench.desktop import INPUT_COMMANDS
    words = set(subprocess.run([binary, '--help'], capture_output=True, text=True, timeout=5, check=True).stdout.split())
    assert set(INPUT_COMMANDS) <= words, set(INPUT_COMMANDS) - words
    assert set(INPUT_COMMANDS) == {*SEQUENCES, 'point'}
    commands = '\n'.join(SEQUENCES) + '\nquit\n'
    result, events, _, rows = run(binary, commands)
    assert result.returncode == 0, result.stderr
    # Each key write is its own evdev frame, including teardown releases.
    expected = [key for sequence in SEQUENCES.values() for key in sequence] + TEARDOWN
    assert events == [frame for key in expected for frame in ((1, *key), (0, 0, 0))], events
    assert [r['action_id'] for r in rows[1:]] == list(range(1, len(SEQUENCES) + 1)), rows
    for command in SEQUENCES:
        if command == 'pulse':
            continue
        result, _, keys, rows = run(binary, command + '\n', False)
        assert result.returncode != 0 and len(rows) == 1 and not any(v == 1 for _, v in keys), (command, keys, rows)
    # Absolute points: X then Y, one frame, the exact device units.
    result, events, _, rows = run(binary, 'point 100 65535\npoint 7\t0\nquit\n')
    assert result.returncode == 0, result.stderr
    assert events[:6] == [(3, 0, 100), (3, 1, 65535), (0, 0, 0), (3, 0, 7), (3, 1, 0), (0, 0, 0)], events
    assert 'repeatable-parking' in words
    result, events, _, rows = run(binary, 'point 0 32768\npoint 0 32768\nquit\n')
    assert result.returncode == 0 and len(rows) == 3, (result, rows)
    parking = [(3, 0, 0), (3, 1, 32767), (0, 0, 0), (3, 0, 0), (3, 1, 32768), (0, 0, 0)]
    assert events[:12] == parking * 2, events
    for command in ('point 1', 'point', 'point 1  ', 'point 1x 2', 'point 1 2x', 'pointer 1 2'):
        result, events, _, rows = run(binary, command + '\n')
        assert result.returncode != 0 and not any(event[0] == 3 for event in events), (command, events)
    # A held Alt or button is released when stdin ends, and when a bad
    # command stops the helper.
    result, _, keys, rows = run(binary, 'alt-tab-begin\n')
    assert result.returncode == 0 and keys == [(56, 1), (15, 1), (15, 0)] + TEARDOWN, (result, keys)
    result, _, keys, rows = run(binary, 'down\nbogus\n')
    assert result.returncode != 0 and keys == [(272, 1)] + TEARDOWN and len(rows) == 2, (result, keys, rows)


if __name__ == '__main__':
    main(sys.argv[1])
