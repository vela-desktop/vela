#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The real vela-bench-input --desktop through the kernel: uinput in, evdev out.

input_cli.py checks what the production parser writes through a link-only
sink; this checks what the kernel then delivers: the device identity and
capabilities libinput classifies it by, every desktop command's events, the
absolute axes, the receipt clocks against the kernel's own event timestamps,
and the release of held keys when the helper exits.

The helper only runs as root and needs /dev/uinput: without them the test
exits 77 (skipped), unless --require makes that a failure (CI). The event node
is grabbed before the first command, so no session on this machine receives
the shortcuts it presses."""
import fcntl
import glob
import json
import os
from pathlib import Path
import select
import struct
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from input_cli import SEQUENCES, TEARDOWN  # noqa: E402

EVENT = struct.Struct('llHHi')  # struct input_event on 64-bit Linux
EV_SYN, EV_KEY, EV_ABS = 0, 1, 3
INPUT_PROP_DIRECT = 1
KEY_MAX = 0x2ff
HELD = {'alt-tab-begin': [(56, 1), (15, 1), (15, 0)],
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
        'pulse': [(194, 1), (194, 0)]}


def ioc(direction, number, size):
    return (direction << 30) | (size << 16) | (ord('E') << 8) | number


EVIOCGRAB = ioc(1, 0x90, 4)
EVIOCSCLOCKID = ioc(1, 0xa0, 4)


def query(fd, number, size):
    return fcntl.ioctl(fd, ioc(2, number, size), bytes(size))


def bit(buffer, index):
    return bool(buffer[index // 8] >> (index % 8) & 1)


def skip(reason, require):
    print(('FAIL: ' if require else 'SKIP: ') + reason, file=sys.stderr)
    sys.exit(1 if require else 77)


def read_events(fd, count, deadline):
    """count events (SYN included), each as (monotonic ns, type, code, value)."""
    events = []
    while len(events) < count:
        ready, _, _ = select.select([fd], [], [], max(0, deadline - time.monotonic()))
        if not ready:
            raise AssertionError(f'kernel delivered {len(events)} of {count} events: {events}')
        data = os.read(fd, EVENT.size * 64)
        for offset in range(0, len(data), EVENT.size):
            seconds, microseconds, kind, code, value = EVENT.unpack_from(data, offset)
            events.append(((seconds * 1_000_000 + microseconds) * 1000, kind, code, value))
    return events


def read_record(stream, what, deadline):
    """One JSON line of the helper before `deadline`, never a blocking wait:
    a helper that stays alive without finishing its record fails the test
    here, not at the CI job's timeout."""
    line = b''
    while not line.endswith(b'\n'):
        ready, _, _ = select.select([stream], [], [], max(0, deadline - time.monotonic()))
        if not ready:
            raise AssertionError(f'the helper did not complete its {what} record: {line!r}')
        chunk = os.read(stream.fileno(), 4096)
        if not chunk:
            raise AssertionError(f'the helper exited before its {what} record: {line!r}')
        line += chunk
    if line.count(b'\n') != 1:
        raise AssertionError(f'unexpected output after the {what} record: {line!r}')
    return json.loads(line)


def quiet(fd, seconds=.05):
    ready, _, _ = select.select([fd], [], [], seconds)
    assert not ready, 'unexpected extra kernel events'


def frames(keys):
    """Key writes as the kernel delivers them: each in its own SYN frame."""
    return [event for code, value in keys for event in ((EV_KEY, code, value), (EV_SYN, 0, 0))]


def main(binary, require):
    if os.geteuid() != 0:
        skip('the helper only runs as root', require)
    if not os.path.exists('/dev/uinput'):
        skip('no /dev/uinput (modprobe uinput)', require)
    # Unbuffered stdout: read_record reads the pipe itself, record by record
    # (one at a time, the helper writes the next only after the next command).
    helper = subprocess.Popen([binary, '--desktop'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0)
    fd = None
    try:
        ready = read_record(helper.stdout, 'ready', time.monotonic() + 5)
        assert ready['event'] == 'uinput-ready' and ready['method'] == 'linux-uinput-fixed-desktop-v1', ready
        sysfs = ready['sysfs']
        deadline = time.monotonic() + 5
        node = None
        while node is None or not os.path.exists(node):
            assert time.monotonic() < deadline, f'no event node for {sysfs}'
            nodes = glob.glob(sysfs + '/event*')
            node = '/dev/input/' + os.path.basename(nodes[0]) if nodes else None
            time.sleep(.02)
        fd = os.open(node, os.O_RDONLY | os.O_NONBLOCK | os.O_CLOEXEC)
        fcntl.ioctl(fd, EVIOCGRAB, 1)  # ours alone from here on
        fcntl.ioctl(fd, EVIOCSCLOCKID, struct.pack('i', time.CLOCK_MONOTONIC))

        # What libinput classifies the device by.
        name = query(fd, 0x06, 64).split(b'\0', 1)[0].decode()
        assert name == 'Vela benchmark desktop input', name
        assert bit(query(fd, 0x09, 4), INPUT_PROP_DIRECT), 'absolute pointer without INPUT_PROP_DIRECT'
        keys = query(fd, 0x20 + EV_KEY, KEY_MAX // 8 + 1)
        used = {code for sequence in (*SEQUENCES.values(), *HELD.values(), TEARDOWN) for code, _ in sequence}
        missing = sorted(code for code in used if not bit(keys, code))
        assert not missing, f'key codes the device cannot send: {missing}'
        for axis in (0, 1):  # ABS_X, ABS_Y: struct input_absinfo
            value, minimum, maximum, fuzz, flat, resolution = struct.unpack('6i', query(fd, 0x40 + axis, 24))
            assert (minimum, maximum, fuzz, flat, resolution) == (0, 65535, 0, 0, 100), (axis, minimum, maximum)
        assert not bit(query(fd, 0x20 + 2, 2), 0) and not bit(query(fd, 0x20 + 2, 2), 1), 'relative axes advertised'
        quiet(fd)

        def send(line, expected):
            helper.stdin.write((line + '\n').encode())
            receipt = read_record(helper.stdout, f'{line!r} receipt', time.monotonic() + 2)
            assert receipt['event'] == 'injected', receipt
            events = read_events(fd, len(expected), time.monotonic() + 2)
            assert [event[1:] for event in events] == expected, (line, events)
            # The receipt brackets the kernel's own timestamps (microseconds).
            for stamp, *_ in events:
                assert receipt['before_monotonic_ns'] - 1000 <= stamp <= receipt['after_monotonic_ns'] + 1000, \
                    (line, receipt, stamp)
            quiet(fd)

        for command, sequence in (*SEQUENCES.items(), *HELD.items()):
            send(command, frames(sequence))
        send('point 1000 2000', [(EV_ABS, 0, 1000), (EV_ABS, 1, 2000), (EV_SYN, 0, 0)])
        send('point 65535 0', [(EV_ABS, 0, 65535), (EV_ABS, 1, 0), (EV_SYN, 0, 0)])
        send('point 65535 7', [(EV_ABS, 1, 7), (EV_SYN, 0, 0)])  # the kernel drops an unchanged X

        # Leave Alt and the button held when stdin ends to exercise teardown on
        # the real helper. Do not race evdev_read against UI_DEV_DESTROY (Linux
        # returns ENODEV once disconnected even with buffered events); input_cli
        # verifies the exact EOF release writes deterministically.
        send('alt-tab-begin', frames(HELD['alt-tab-begin']))
        send('down', frames([(272, 1)]))
        helper.stdin.close()
        assert helper.wait(timeout=5) == 0
        deadline = time.monotonic() + 2
        while os.path.exists(sysfs):
            assert time.monotonic() < deadline, 'uinput device left behind'
            time.sleep(.02)
    finally:
        # The helper first, the grab after: events it is still writing must
        # not reach this machine's session in between.
        if helper.poll() is None:
            helper.kill()
            helper.wait()
        if fd is not None:
            os.close(fd)
    print('Kernel uinput/evdev loopback: identity, capabilities, every desktop command, clocks and release passed.')


if __name__ == '__main__':
    arguments = [argument for argument in sys.argv[1:] if argument != '--require']
    main(arguments[0], '--require' in sys.argv[1:])
