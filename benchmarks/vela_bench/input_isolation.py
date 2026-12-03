# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Worker-owned evdev grabs and a disposable transparent cursor theme.

No udev rules or device permissions are changed. Closing the worker's file
descriptors (including SIGKILL) releases every grab in the kernel. Only the
suite's future BUS_VIRTUAL instruments bypass the grabs. Hotplug invalidates
the block, even if it is grabbed before the compositor observes any events.
"""
import errno
import fcntl
import os
from pathlib import Path
import re
import select
import signal
import socket
import stat
import struct
import threading
import time

from . import BenchError

NETLINK_KOBJECT_UEVENT = 15

THEME = 'vela-benchmark-invisible'
PARK_COMMAND = 'point 0 32768'
POLICY = {'version': 'evdev-grab-transparent-cursor-v1',
          'physical_input': 'exclusive-worker-fds', 'hotplug': 'invalidate-block',
          'emergency_abort': 'Ctrl+Alt+Esc', 'cursor_theme': THEME,
          'scaling_pointer_parking': 'left-output-edge-midpoint'}
EVIOCGRAB = 0x40044590
KEY_BYTES = 96  # KEY_CNT / 8, including pointer buttons.
EVIOCGKEY = 0x80004518 | (KEY_BYTES << 16)
EVENT = struct.Struct('@llHHi')
INSTRUMENT_NAMES = {'Vela benchmark desktop input', 'Vela benchmark calibration keyboard'}
# XDG shapes, Qt/GTK aliases and the X cursor font names. No fallback theme:
# all supplied images have zero alpha, including move/resize/busy cursors.
CURSOR_NAMES = tuple(sorted(set('''
default left_ptr arrow top_left_arrow left_ptr_watch progress wait watch text xterm
ibeam vertical-text crosshair cross cross_reverse diamond_cross tcross hand hand1
hand2 pointer openhand closedhand grab grabbing help question_arrow whats_this
size_all all-scroll move fleur size_hor size_ver size_bdiag size_fdiag split_h
split_v e-resize w-resize n-resize s-resize ne-resize nw-resize se-resize sw-resize
ew-resize ns-resize nesw-resize nwse-resize col-resize row-resize h_double_arrow
v_double_arrow bd_double_arrow fd_double_arrow not-allowed forbidden no-drop
copy alias link dnd-copy dnd-link dnd-move dnd-none zoom-in zoom-out context-menu
cell up_arrow center_ptr right_ptr sb_h_double_arrow sb_v_double_arrow
X_cursor based_arrow_down based_arrow_up boat bogosity bottom_left_corner
bottom_right_corner bottom_side bottom_tee box_spiral circle clock coffee_mug
dot dotbox double_arrow draft_large draft_small draped_box exchange gobbler gumby
heart icon iron_cross left_side left_tee leftbutton ll_angle lr_angle man
middlebutton mouse pencil pirate plus right_side right_tee rightbutton rtl_logo
sailboat sb_down_arrow sb_left_arrow sb_right_arrow sb_up_arrow shuttle sizing
spider spraycan star target top_left_corner top_right_corner top_side top_tee
trek ul_angle umbrella ur_angle
'''.split())))


def transparent_cursor():
    """One transparent ARGB pixel in the documented Xcursor file format."""
    return (struct.pack('<4I', 0x72756358, 16, 0x10000, 1)
            + struct.pack('<3I', 0xfffd0002, 24, 28)
            + struct.pack('<9I', 36, 0xfffd0002, 24, 1, 1, 1, 0, 0, 0)
            + struct.pack('<I', 0))


def cursor_environment(home):
    return {'XCURSOR_THEME': THEME, 'XCURSOR_SIZE': '24',
            'XCURSOR_PATH': str(home / '.icons')}


def prepare_cursor_profile(layout, record):
    """Called only after reset_profile, before the reserved UID starts."""
    payload = {Path('.icons') / THEME / 'index.theme':
               f'[Icon Theme]\nName={THEME}\n'.encode(),
               Path('.config/kcminputrc'):
               f'[Mouse][$i]\ncursorTheme={THEME}\ncursorSize=24\n'.encode()}
    payload.update({Path('.icons') / THEME / 'cursors' / name: transparent_cursor()
                    for name in CURSOR_NAMES})
    environment = cursor_environment(layout.home)
    payload[Path('.config/environment.d/90-vela-benchmark-cursor.conf')] = (
        ''.join(f'{key}={value}\n' for key, value in environment.items()).encode())
    for relative, data in payload.items():
        path = layout.home / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
    for path in layout.home.rglob('*'):
        os.chown(path, record['uid'], record['gid'])
    return dict(POLICY, shapes=len(CURSOR_NAMES))


def bitmap(path):
    try:
        words = path.read_text().split()
        bits = struct.calcsize('@L') * 8
        return sum(int(word, 16) << (bits * i) for i, word in enumerate(reversed(words)))
    except ValueError as exc:
        raise BenchError('Malformed evdev capability bitmap') from exc


def input_devices(layout, *, instruments=False, allowed_instruments=()):
    root = layout.path('sys/class/input')
    if not root.is_dir():
        raise BenchError('Cannot enumerate evdev devices for input isolation')
    allowed = {str(Path(item)) for item in allowed_instruments}
    for attempt in range(2):
        devices = {}
        retry = False
        for entry in sorted(root.glob('event*')):
            if not re.fullmatch(r'event[0-9]+', entry.name):
                continue
            device = entry / 'device'
            try:
                resolved_device = device.resolve()
                events = bitmap(device / 'capabilities/ev')
                # Ignore lid switches, accelerometers and power-only buttons.
                keys = bitmap(device / 'capabilities/key') if events & 2 else 0
                power_only = sum(1 << k for k in (116, 142, 143))
                if not (events & 12 or keys & ~power_only):
                    continue
                name = (device / 'name').read_text().strip()
                virtual = resolved_device.is_relative_to(layout.path('sys/devices/virtual/input'))
                if (instruments and virtual and name in INSTRUMENT_NAMES
                        and (device / 'id/bustype').read_text().strip() == '0006'):
                    continue
                try:
                    major, minor = map(int, (entry / 'dev').read_text().split(':'))
                except ValueError as exc:
                    raise BenchError('Malformed evdev device number') from exc
                devices[entry.name] = {'sysfs': str(resolved_device), 'name': name,
                                       'device_number': os.makedev(major, minor)}
            except FileNotFoundError as exc:
                # Owned uinput instruments tear down concurrently during calibration.
                # Retry once when an owned instrument is registered; a real physical
                # disconnect still changes the resulting topology and fails the block.
                if instruments and allowed and attempt == 0:
                    retry = True
                    break
                raise BenchError('Input topology changed during enumeration') from exc
        if not retry:
            return devices
        time.sleep(.05)
    raise BenchError('Input topology changed during enumeration')


def _parse_uevent(packet):
    fields = {}
    for item in packet.split(b'\x00'):
        if b'=' in item:
            key, value = item.split(b'=', 1)
            fields[key.decode('utf-8', errors='replace')] = value.decode('utf-8', errors='replace')
    return fields


class InputIsolation:
    def __init__(self, layout, *, on_failure=None):
        self.layout = layout
        self.on_failure = on_failure
        self.devices = {}
        self.fds = {}
        self.stop = threading.Event()
        self.thread = None
        self.error = None
        self.released = False
        self.discarded_events = 0
        self.pressed = {}
        self.hotplug_events = []
        self._lock = threading.Lock()
        self._allowed_instruments = set()
        self._wake_r = None
        self._wake_w = None
        self._uevent = None

    def allow_instrument(self, sysfs_path):
        if sysfs_path:
            with self._lock:
                self._allowed_instruments.add(str(sysfs_path))

    def _open_uevent(self):
        if self.layout.root != Path('/'):
            return None
        sock = socket.socket(socket.AF_NETLINK, socket.SOCK_RAW | socket.SOCK_NONBLOCK | socket.SOCK_CLOEXEC,
                             NETLINK_KOBJECT_UEVENT)
        try:
            sock.bind((0, 1))
        except OSError:
            sock.close()
            raise
        return sock

    def _drain_uevent(self):
        if self._uevent is None:
            return
        while True:
            try:
                packet = self._uevent.recv(8192)
            except BlockingIOError:
                return
            except OSError as exc:
                if exc.errno == errno.ENOBUFS:
                    raise BenchError('Input hotplug event stream overflowed; benchmark block invalidated') from exc
                raise
            fields = _parse_uevent(packet)
            if fields.get('SUBSYSTEM') != 'input':
                continue
            action = fields.get('ACTION', '')
            if action not in ('add', 'remove'):
                continue
            devpath = '/sys' + fields.get('DEVPATH', '')
            with self._lock:
                allowed = set(self._allowed_instruments)
            if any(devpath == item or devpath.startswith(item + '/') for item in allowed):
                continue
            # Ignore our own BUS_VIRTUAL instrument name on initial add before
            # allow_instrument() receives its sysfs path from uinput-ready.
            name = fields.get('NAME', '').strip('"')
            if action == 'add' and devpath.startswith('/sys/devices/virtual/input/') and name in INSTRUMENT_NAMES:
                self.allow_instrument(devpath)
                continue
            self.hotplug_events.append({'action': action, 'devpath': devpath})
            raise BenchError('Physical input hotplug event detected; benchmark block invalidated')

    def grab(self, name, identity):
        # Device names come only from the fixed sysfs enumeration. Verify the
        # opened node against that kernel identity before issuing any ioctl.
        if not re.fullmatch(r'event[0-9]+', name):
            raise BenchError('Invalid evdev node identity')
        fd = os.open(self.layout.path('dev/input') / name,
                     os.O_RDONLY | os.O_NONBLOCK | os.O_CLOEXEC | os.O_NOFOLLOW)
        try:
            info = os.fstat(fd)
            if not stat.S_ISCHR(info.st_mode) or info.st_rdev != identity['device_number']:
                raise BenchError('Evdev node differs from sysfs identity')
            fcntl.ioctl(fd, EVIOCGRAB, 1)
            held = bytearray(KEY_BYTES)
            fcntl.ioctl(fd, EVIOCGKEY, held)
            if any(held):
                raise BenchError('Release all physical keys and buttons before starting')
            with self._lock:
                if self.stop.is_set():
                    os.close(fd)
                    return
                self.fds[name] = fd
                self.pressed[fd] = set()
        except BaseException:
            os.close(fd)
            raise

    def start(self):
        try:
            self._wake_r, self._wake_w = os.pipe2(os.O_NONBLOCK | os.O_CLOEXEC)
            self._uevent = self._open_uevent()
            self.devices = input_devices(self.layout)
            if any(d['name'] in INSTRUMENT_NAMES for d in self.devices.values()):
                raise BenchError('A benchmark input instrument already exists before takeover')
            for name, identity in self.devices.items():
                self.grab(name, identity)
            if input_devices(self.layout) != self.devices:
                raise BenchError('Input topology changed during acquisition')
            self._drain_uevent()
            self.thread = threading.Thread(target=self.monitor, name='benchmark-input-guard', daemon=True)
            self.thread.start()
        except BaseException:
            self.close()
            raise

    def consume(self, fd, data):
        if len(data) % EVENT.size:
            raise BenchError('Truncated physical input event stream')
        self.discarded_events += len(data) // EVENT.size
        held = self.pressed[fd]
        for _, _, kind, code, value in EVENT.iter_unpack(data):
            if kind == 0 and code == 3:  # SYN_DROPPED: never trust a lost abort chord.
                raise BenchError('Physical input guard event queue overflowed')
            if kind != 1:
                continue
            if value == 1:
                held.add(code)
            elif value == 0:
                held.discard(code)
            all_held = set().union(*self.pressed.values())
            if 1 in all_held and all_held.intersection((29, 97)) and all_held.intersection((56, 100)):
                # PID 1 runs ExecStopPost on termination and releases grabs even
                # if the worker is stuck inside a measurement subprocess.
                os.kill(os.getpid(), signal.SIGTERM)

    def monitor(self):
        try:
            next_scan = time.monotonic() + .5
            while not self.stop.is_set():
                poller = select.poll()
                with self._lock:
                    watched = list(self.fds.values())
                for fd in watched:
                    poller.register(fd, select.POLLIN)
                if self._wake_r is not None:
                    poller.register(self._wake_r, select.POLLIN)
                uevent_fd = self._uevent.fileno() if self._uevent is not None else None
                if uevent_fd is not None:
                    poller.register(uevent_fd, select.POLLIN)
                for fd, mask in poller.poll(500):
                    if fd == self._wake_r:
                        try:
                            os.read(fd, 64)
                        except BlockingIOError:
                            pass
                        continue
                    if uevent_fd is not None and fd == uevent_fd:
                        self._drain_uevent()
                        continue
                    if mask & (select.POLLHUP | select.POLLERR | select.POLLNVAL):
                        raise BenchError('Physical input device disconnected')
                    try:
                        data = os.read(fd, EVENT.size * 256)
                    except BlockingIOError:
                        continue
                    if not data:
                        raise BenchError('Physical input device disconnected')
                    self.consume(fd, data)
                if self.stop.is_set() or time.monotonic() < next_scan:
                    continue
                next_scan = time.monotonic() + .5
                with self._lock:
                    allowed = set(self._allowed_instruments)
                actual = input_devices(self.layout, instruments=True, allowed_instruments=allowed)
                if actual != self.devices:
                    # Best effort: block newly attached hardware too, but reject
                    # the entire block because delivery before this scan can race.
                    self.hotplug_events.append({'action': 'topology-change',
                                                'added': sorted(actual.keys() - self.devices.keys()),
                                                'removed': sorted(self.devices.keys() - actual.keys())})
                    for name in actual.keys() - self.devices.keys():
                        if not self.stop.is_set():
                            self.grab(name, actual[name])
                    raise BenchError('Physical input topology changed; benchmark block invalidated')
        except Exception as exc:
            self.error = str(exc)
            try:
                if self.on_failure:
                    self.on_failure(self.evidence())
            finally:
                # A failed monitor cannot protect a controller blocked in a
                # subprocess. PID 1 immediately runs ExecStopPost on SIGUSR2.
                # Keep SIGTERM reserved for the operator's abort chord.
                os.kill(os.getpid(), signal.SIGUSR2)

    def check(self):
        if self.error:
            raise BenchError('Input isolation failed: ' + self.error)
        if self.thread is None or not self.thread.is_alive() or self.released:
            raise BenchError('Physical input guard is not running')

    def close(self):
        self.stop.set()
        if self._wake_w is not None:
            try:
                os.write(self._wake_w, b'x')
            except OSError:
                pass
        if self.thread is not None:
            self.thread.join(timeout=3)
            if self.thread.is_alive():
                self.error = self.error or 'Physical input guard monitor did not stop cleanly'
                return
        with self._lock:
            for fd in self.fds.values():
                os.close(fd)  # Kernel releases EVIOCGRAB, also on abnormal process exit.
            self.fds.clear()
            self.pressed.clear()
            if self._uevent is not None:
                self._uevent.close()
                self._uevent = None
            for fd in (self._wake_r, self._wake_w):
                if fd is not None:
                    os.close(fd)
            self._wake_r = self._wake_w = None
            self.released = True

    def evidence(self):
        return {'policy': POLICY, 'devices': self.devices,
                'status': 'failed' if self.error else 'released' if self.released else 'active',
                'error': self.error, 'discarded_events': self.discarded_events,
                'hotplug_events': list(self.hotplug_events),
                'release_method': 'worker-owned-file-descriptors'}
