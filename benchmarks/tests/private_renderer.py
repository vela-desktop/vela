# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Minimal compositor selection evidence for private Wayland sessions."""
from pathlib import Path
import re
import subprocess

from vela_bench import BenchError
from vela_bench.archive import atomic_json, decode_json, read_json

SOURCES = {'vela': 'vela-session-log', 'plasma': 'org.kde.KWin.supportInformation'}
UNAVAILABLE = {
    'vela': {'session-log-unavailable'},
    'plasma': {'private-session-unverified', 'busctl-unavailable', 'kwin-support-timeout',
               'kwin-support-unavailable', 'invalid-support-reply'},
}
PARSE_ERRORS = {'renderer-unavailable', 'ambiguous-renderer', 'invalid-renderer-field'}
GL_FIELDS = {'Compositing Type': 'compositing_type', 'OpenGL vendor string': 'gl_vendor',
             'OpenGL renderer string': 'renderer', 'OpenGL version string': 'gl_version'}
ZINK = 'Venus: OpenGL clients use Zink on Vulkan'
ZINK_LINES = (ZINK, 'AMD native context: OpenGL clients use Zink on Vulkan')
KWIN_SCALING_SOCKET = 'wayland-vela-scaling-check'
KWIN_SOCKETS = ('wayland-session-selftest', 'wayland-private-p3', KWIN_SCALING_SOCKET)


def _base(target):
    return {'schema': 1, 'target': target, 'source': SOURCES[target]}


def _unsupported(target, reason):
    return dict(_base(target), status='unsupported', reason=reason)


def _field(value):
    # Never carry paths, environment settings or multiline text into the
    # report. Vela's public DRM node has its own narrower grammar below.
    return (0 < len(value) <= 256 and value == value.strip() and value.isprintable()
            and not re.search(r'(?:^|[\s(])[/~]|://|[=@\\]', value))


def _parse(target, text):
    """Keep only the selected lines. Never persist supportInformation or the session log."""
    data = {}
    zink_line = None
    for line in text.splitlines():
        if target == 'vela':
            line = re.sub(r'\x1b\[[0-9;]*m', '', line).strip()
            for zink in ZINK_LINES:
                if line.endswith((zink, zink + ' (MESA_LOADER_DRIVER_OVERRIDE=zink)')):
                    if zink_line is not None and zink_line != zink:
                        return _unsupported(target, 'ambiguous-renderer'), {}
                    zink_line = zink
                    data['client_gl_override'] = 'zink'
                    break
            if 'Vela renderer: ' not in line:
                continue
            match = re.fullmatch(r'(.+) \((/dev/dri/renderD[0-9]{1,6})\)', line.partition('Vela renderer: ')[2])
            if not match:
                return _unsupported(target, 'invalid-renderer-field'), {}
            name, value = 'renderer', match[1]
            if data.setdefault('render_node', match[2]) != match[2]:
                return _unsupported(target, 'ambiguous-renderer'), {}
        else:
            label, _, value = line.partition(':')
            name = GL_FIELDS.get(label.strip())
            if not name:
                continue
            value = value.strip()
        if not _field(value):
            return _unsupported(target, 'invalid-renderer-field'), {}
        if data.setdefault(name, value) != value:
            return _unsupported(target, 'ambiguous-renderer'), {}
    if 'renderer' not in data:
        return _unsupported(target, 'renderer-unavailable'), {}
    if target == 'vela':
        lines = [f"Vela renderer: {data['renderer']} ({data['render_node']})"]
        if zink_line is not None:
            lines.append(zink_line)
    else:
        lines = [f'{label}: {data[key]}' for label, key in GL_FIELDS.items() if key in data]
    return dict(_base(target), status='observed', lines=lines), data


def vela(session):
    try:
        return _parse('vela', session.log_text())[0]
    except (OSError, ValueError):
        return _unsupported('vela', 'session-log-unavailable')


def private_kwin_session(env, runtime, *, sockets=(KWIN_SCALING_SOCKET,)):
    """Verify the virtual KWin endpoint and its private session bus."""
    runtime = Path(runtime)
    address = env.get('DBUS_SESSION_BUS_ADDRESS', '')
    socket = runtime / env.get('WAYLAND_DISPLAY', '')
    # dbus-run-session normally allocates a local /tmp/dbus-* endpoint.
    # Never fall back to the login bus, a list of addresses or autolaunch.
    endpoint = re.fullmatch(r'unix:(?:path|abstract)=([^,;]+)(?:,guid=[a-fA-F0-9]{32})?', address)
    return bool(runtime.name == 'runtime' and runtime.is_absolute() and env.get('XDG_RUNTIME_DIR') == str(runtime)
                and socket.parent == runtime and socket.name in sockets and 'WAYLAND_SOCKET' not in env and endpoint
                and (re.fullmatch(r'/(?:var/)?tmp/dbus-[A-Za-z0-9_-]+', endpoint[1])
                     or endpoint[1] == str(runtime / 'bus')) and socket.is_socket())


def kwin(env, runtime):
    """Query the existing compositor on the explicitly isolated dbus-run-session bus."""
    if not private_kwin_session(env, runtime, sockets=KWIN_SOCKETS):
        return _unsupported('plasma', 'private-session-unverified')
    address = env['DBUS_SESSION_BUS_ADDRESS']
    command = ['/usr/bin/busctl', '--address=' + address, '--auto-start=no', '--json=short', '--timeout=3s',
               'call', 'org.kde.KWin', '/KWin', 'org.kde.KWin', 'supportInformation']
    try:
        result = subprocess.run(command, env={'PATH': '/usr/bin:/bin', 'LANG': 'C.UTF-8',
                                'DBUS_SESSION_BUS_ADDRESS': address, 'XDG_RUNTIME_DIR': str(runtime)},
                                stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=4)
    except subprocess.TimeoutExpired:
        return _unsupported('plasma', 'kwin-support-timeout')
    except OSError:
        return _unsupported('plasma', 'busctl-unavailable')
    if result.returncode:
        return _unsupported('plasma', 'kwin-support-unavailable')
    try:
        reply = decode_json(result.stdout)
    except (BenchError, ValueError):
        return _unsupported('plasma', 'invalid-support-reply')
    if (not isinstance(reply, dict) or reply.get('type') != 's' or not isinstance(reply.get('data'), list)
            or len(reply['data']) != 1 or not isinstance(reply['data'][0], str)):
        return _unsupported('plasma', 'invalid-support-reply')
    return _parse('plasma', reply['data'][0])[0]


def _validate(receipt, target):
    if (target not in SOURCES or not isinstance(receipt, dict) or type(receipt.get('schema')) is not int
            or any(receipt.get(key) != value for key, value in _base(target).items())):
        raise BenchError('Invalid private renderer source')
    reason = receipt.get('reason')
    if isinstance(reason, str) and reason in UNAVAILABLE[target] | PARSE_ERRORS and receipt == _unsupported(target, reason):
        return receipt
    lines = receipt.get('lines')
    if isinstance(lines, list) and 1 <= len(lines) <= 4 and all(isinstance(line, str) for line in lines):
        expected, fields = _parse(target, '\n'.join(lines))
        if receipt == expected:
            return dict(_base(target), status='observed', **fields)
    raise BenchError('Invalid private renderer evidence')


def save(directory, target, receipt):
    _validate(receipt, target)
    atomic_json(Path(directory) / 'renderer.json', receipt)


def audit(directory, target):
    """Reconstruct the renderer fields offline without querying any local hardware or bus."""
    path = Path(directory) / 'renderer.json'
    if path.is_symlink() or not path.is_file() or path.stat().st_size > 16384:
        raise BenchError('Missing or invalid private renderer receipt')
    return _validate(read_json(path), target)
