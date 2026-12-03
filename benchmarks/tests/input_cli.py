#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Exercise the production F24 protocol against a link-only event sink."""
import json
import subprocess
import sys


def run(binary, commands, *options):
    result = subprocess.run([binary, *options], input=commands, capture_output=True, text=True, timeout=5)
    keys = [tuple(map(int, line.split()[2:])) for line in result.stderr.splitlines() if line.startswith("EVENT 1 ")]
    rows = [json.loads(line) for line in result.stdout.splitlines()]
    return result, keys, rows


def main(binary):
    result, keys, rows = run(binary, "pulse\npulse\nquit\n")
    assert result.returncode == 0, result.stderr
    assert keys == [(194, 1), (194, 0)] * 2, keys
    assert rows[0]["method"] == "linux-uinput-f24-v1", rows
    assert [row["action_id"] for row in rows[1:]] == [1, 2], rows
    assert all(row["before_monotonic_ns"] <= row["after_monotonic_ns"] for row in rows[1:]), rows
    for command in ("pulse extra\n", "point 0 0\n", "launcher\n"):
        result, keys, rows = run(binary, command)
        assert result.returncode != 0 and not keys and len(rows) == 1, (command, rows)
    result, keys, rows = run(binary, "pulse\n", "--desktop")
    assert result.returncode != 0 and not keys and not rows
    print("Production evdev F24 pulse, timestamp and command validation passed using the event sink.")


if __name__ == "__main__":
    main(sys.argv[1])
