#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Exercise the production F24 protocol against a link-only event sink."""
import json
import subprocess
import sys


def run(binary, commands, *options):
    result = subprocess.run([binary, *options], input=commands, capture_output=True, text=True, timeout=5)
    events = [tuple(map(int, line.split()[1:])) for line in result.stderr.splitlines() if line.startswith("EVENT ")]
    rows = [json.loads(line) for line in result.stdout.splitlines()]
    return result, events, rows


def main(binary):
    result, events, rows = run(binary, "pulse\npulse\nquit\n")
    assert result.returncode == 0, result.stderr
    assert events == [(1, 194, 1), (0, 0, 0), (1, 194, 0), (0, 0, 0)] * 2, events
    assert rows[0]["method"] == "linux-uinput-f24-v1", rows
    assert [row["action_id"] for row in rows[1:]] == [1, 2], rows
    assert all(row["before_monotonic_ns"] <= row["after_monotonic_ns"] for row in rows[1:]), rows
    for command in ("pulse extra\n", "point 0 0\n", "launcher\n"):
        result, events, rows = run(binary, command)
        assert result.returncode != 0 and not events and len(rows) == 1, (command, rows)
    result, events, rows = run(binary, "pulse\n", "--desktop")
    assert result.returncode != 0 and not events and not rows
    print("Production evdev F24 pulse, timestamp and command validation passed using the event sink.")


if __name__ == "__main__":
    main(sys.argv[1])
