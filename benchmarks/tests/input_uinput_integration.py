#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The real vela-bench-input --desktop through the kernel: uinput in, evdev out.

input_cli.py checks what the production parser writes through a link-only
sink; this checks what the kernel then delivers: the device identity and
capabilities libinput classifies it by, every desktop command's events, the
absolute axes, the receipt clocks against the kernel's own event timestamps,
and the release of held keys when the helper exits.

Use only on a disposable runner or VM with /dev/uinput. Grab the event
node before the first command and retain it until the helper exits.
"""
import fcntl
import glob
import os
from pathlib import Path
import re
import select
import struct
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from input_cli import SEQUENCES, TEARDOWN  # noqa: E402
from vela_bench.calibration import Lines  # noqa: E402

EVENT = struct.Struct('llHHi')  # struct input_event on 64-bit Linux
EV_SYN, EV_KEY, EV_ABS = 0, 1, 3
INPUT_PROP_DIRECT = 1
KEY_MAX = 0x2ff


def ioc(direction, number, size):
    return (direction << 30) | (size << 16) | (ord('E') << 8) | number


EVIOCGRAB = ioc(1, 0x90, 4)
EVIOCSCLOCKID = ioc(1, 0xa0, 4)


def query(fd, number, size):
    return fcntl.ioctl(fd, ioc(2, number, size), bytes(size))


def bit(buffer, index):
    return bool(buffer[index // 8] >> (index % 8) & 1)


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


def quiet(fd, seconds=.05):
    ready, _, _ = select.select([fd], [], [], seconds)
    assert not ready, 'unexpected extra kernel events'


def frames(keys):
    """Key writes as the kernel delivers them: each in its own SYN frame."""
    return [event for code, value in keys for event in ((EV_KEY, code, value), (EV_SYN, 0, 0))]


def main(binary):
    if os.geteuid() != 0 or not os.path.exists('/dev/uinput'):
        sys.exit('This test requires root and /dev/uinput on a disposable runner')
    helper = subprocess.Popen([binary, '--desktop'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0)
    fd = None
    try:
        lines = Lines(helper)
        ready = lines.next(time.monotonic() + 5)
        assert ready['event'] == 'uinput-ready' and ready['method'] == 'linux-uinput-fixed-desktop-v1', ready
        assert ready['clock'] == 'CLOCK_MONOTONIC' and not lines.pending, ready
        sysfs = ready['sysfs']
        if not re.fullmatch(r'/sys/devices/virtual/input/input[0-9]+', sysfs):
            raise AssertionError(f'not a virtual input device: {sysfs}')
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
        used = {code for sequence in (*SEQUENCES.values(), TEARDOWN) for code, _ in sequence}
        missing = sorted(code for code in used if not bit(keys, code))
        assert not missing, f'key codes the device cannot send: {missing}'
        for axis in (0, 1):  # ABS_X, ABS_Y: struct input_absinfo
            value, minimum, maximum, fuzz, flat, resolution = struct.unpack('6i', query(fd, 0x40 + axis, 24))
            assert (minimum, maximum, fuzz, flat, resolution) == (0, 65535, 0, 0, 100), (axis, minimum, maximum)
        assert not bit(query(fd, 0x20 + 2, 2), 0) and not bit(query(fd, 0x20 + 2, 2), 1), 'relative axes advertised'
        quiet(fd)

        def send(line, expected):
            helper.stdin.write((line + '\n').encode())
            receipt = lines.next(time.monotonic() + 2)
            assert receipt['event'] == 'injected' and not lines.pending, receipt
            assert receipt['action_id'] == len(lines.records) - 1, receipt
            events = read_events(fd, len(expected), time.monotonic() + 2)
            assert [event[1:] for event in events] == expected, (line, events)
            # The receipt brackets the kernel's own timestamps (microseconds).
            for stamp, *_ in events:
                assert receipt['before_monotonic_ns'] - 1000 <= stamp <= receipt['after_monotonic_ns'] + 1000, \
                    (line, receipt, stamp)
            quiet(fd)

        for command, sequence in SEQUENCES.items():
            send(command, frames(sequence))
        send('point 1000 2000', [(EV_ABS, 0, 1000), (EV_ABS, 1, 2000), (EV_SYN, 0, 0)])
        send('point 65535 0', [(EV_ABS, 0, 65535), (EV_ABS, 1, 0), (EV_SYN, 0, 0)])
        send('point 65535 7', [(EV_ABS, 1, 7), (EV_SYN, 0, 0)])  # the kernel drops an unchanged X
        parking = [(EV_ABS, 1, 32767), (EV_SYN, 0, 0), (EV_ABS, 1, 32768), (EV_SYN, 0, 0)]
        send('point 0 32768', [(EV_ABS, 0, 0), *parking])
        send('point 0 32768', parking)

        # Leave Alt and the button held when stdin ends to exercise teardown on
        # the real helper. Do not race evdev_read against UI_DEV_DESTROY (Linux
        # returns ENODEV once disconnected even with buffered events); input_cli
        # verifies the exact EOF release writes deterministically.
        send('alt-tab-begin', frames(SEQUENCES['alt-tab-begin']))
        send('down', frames(SEQUENCES['down']))
        helper.stdin.close()
        code = helper.wait(timeout=5)
        assert code == 0 and not helper.stdout.read(), code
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
    if not __debug__ or len(sys.argv) != 3 or sys.argv[2] != '--disposable':
        sys.exit('Usage on a disposable VM only: input_uinput_integration.py HELPER --disposable')
    main(sys.argv[1])
