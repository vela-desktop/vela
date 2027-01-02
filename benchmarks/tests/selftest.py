#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run autonomous benchmark regressions; never start the physical TTY runner."""
import argparse
from contextlib import nullcontext
from datetime import datetime, UTC
import hashlib
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import time
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from private_manager import DRIVER_VARIABLES
from private_runtime import CleanupError, private_directory
from vela_bench.archive import atomic_json

ROOT = Path(__file__).resolve().parents[2]
TESTS = ROOT / 'benchmarks/tests'
PRIVATE_CASES = ('controls-', 'idle-', 'p2-', 'p3-', 'p4-', 'interactions-', 'resources-')
CONTROLLER_VARIABLES = (
    'VELA_BUILD', 'VELA_SELFTEST_PRIVATE_BUS', 'VELA_SELFTEST_SLICE', 'VELA_TEST_CORPUS',
    'VELA_SELFTEST_EVIDENCE', 'VELA_P2_EVIDENCE', 'VELA_P3_EVIDENCE', 'VELA_P4_EVIDENCE',
    'VELA_KACTIVITYMANAGERD', 'VELA_PLASMASHELL', 'VELA_KBUILDSYCOCA', 'VELA_P3_DBUS_RUN', 'VELA_P3_KWIN',
    'VELA_GPU_EXPECT_VENDOR', 'VELA_VULKAN_VALIDATION', 'VELA_TEST_TIME_SCALE', 'VELA_FUNCTIONAL_PROFILE',
    'USER', 'LOGNAME', 'LD_LIBRARY_PATH', *DRIVER_VARIABLES,
)


def cases(suite, build):
    python = sys.executable
    selected = [
        ('cpu', [python, '-m', 'unittest', 'discover', '-s', 'benchmarks/tests'], 120, {}),
        ('systemd-instruments', [python, str(TESTS / 'instrument_integration.py')], 30, {}),
        ('systemd-greeter-release', [python, str(TESTS / 'greeter_integration.py')], 30, {}),
        ('systemd-timeout', [python, str(TESTS / 'selftest_timeout_integration.py')], 30, {}),
        ('systemd-takeover', [python, str(TESTS / 'quiescence_integration.py')], 60, {}),
        ('systemd-recovery', [python, str(TESTS / 'manager_integration.py')], 40, {}),
    ]
    if suite == 'systemd':
        return selected
    selected.insert(1, ('native-build', ['cmake', '--build', str(build), '--parallel', '2', '--target',
        'vela-compositor', 'vela-shell', 'vela-bench-probe', 'vela-bench-desktop', 'vela-bench-scene',
        'vela-screen-dump', 'vela-bench-input', 'vela-input', 'vela-bench-kwin-input-fixture',
        'vela-pattern', 'vela-slowgpu', 'vela-bench-cpuload', 'vela-bench-corpus'], 600, {}))
    selected += [('controls-' + target, [python, str(TESTS / 'session_integration.py'), target], 150,
                  {'VELA_SELFTEST_EVIDENCE': 'evidence'}) for target in ('vela', 'plasma')]
    selected.append(('controls-vela-sync-test',
        [python, str(TESTS / 'session_integration.py'), 'vela', '--vela-sync-test'],
        150, {'VELA_SELFTEST_EVIDENCE': 'evidence'}))
    selected += [('p3-motion-' + target,
        [python, str(TESTS / 'desktop_integration.py'), *(['--plasma'] if target == 'plasma' else []), 'motion'],
        900, {'VELA_P3_EVIDENCE': 'evidence'}) for target in ('vela', 'plasma')]
    if suite == 'full':
        selected += [('idle-' + target, [python, str(TESTS / 'idle_integration.py'), target], 90, {})
                     for target in ('vela', 'plasma')]
        selected += [('p2-neutral-' + label,
            [python, str(TESTS / 'session_integration.py'), label.split('-')[0], '--p2-neutral',
             *(['--vela-sync-test'] if label == 'vela-sync-test' else [])], 300,
            {'VELA_SELFTEST_EVIDENCE': 'evidence'}) for label in ('vela', 'plasma', 'vela-sync-test')]
        selected += [('p2-slow-apps-' + target,
            [python, str(TESTS / 'session_integration.py'), target, '--p2-slow-apps'], 1200,
            {'VELA_SELFTEST_EVIDENCE': 'evidence'}) for target in ('vela', 'plasma')]
        selected += [('p2-slow-apps', [python, str(TESTS / 'contention_integration.py')], 700,
                      {'VELA_P2_EVIDENCE': 'evidence'}),
                     ('p2-slow-apps-vela-sync-test',
                      [python, str(TESTS / 'contention_integration.py'), '--vela-sync-test'], 700,
                      {'VELA_P2_EVIDENCE': 'evidence'})]
        for target in ('vela', 'plasma'):
            for phase in ('responsiveness', 'slow-apps'):
                selected.append(('p3-' + phase + '-' + target,
                    [python, str(TESTS / 'desktop_integration.py'), *(['--plasma'] if target == 'plasma' else []), phase],
                    900, {'VELA_P3_EVIDENCE': 'evidence'}))
        selected += [
            ('p4-vela', [python, str(TESTS / 'p4_integration.py')], 600,
             {'VELA_TEST_CORPUS': 'full', 'VELA_P4_EVIDENCE': 'evidence'}),
            ('p4-plasma', [python, str(TESTS / 'plasma_scaling_integration.py'), str(build / 'tools/vela-bench-desktop'), '--full'],
             600, {'VELA_P4_EVIDENCE': 'evidence'}),
            ('interactions-vela', [python, str(TESTS / 'interaction_integration.py')], 120, {}),
            ('interactions-plasma', [python, str(TESTS / 'plasma_scaling_integration.py'),
             str(build / 'tools/vela-bench-desktop'), '--interactions'], 120, {}),
            ('resources-vela', [python, str(TESTS / 'p4_integration.py'), '--resources'], 600,
             {'VELA_P4_EVIDENCE': 'evidence'}),
            ('resources-plasma', [python, str(TESTS / 'plasma_scaling_integration.py'),
             str(build / 'tools/vela-bench-desktop'), '--resources'], 600, {'VELA_P4_EVIDENCE': 'evidence'}),
        ]
    return selected


def source_fingerprint():
    digest = hashlib.sha256()
    functional = ROOT / 'tests/functional'
    for path in sorted([*TESTS.glob('*.py'), *(ROOT / 'benchmarks/vela_bench').glob('*.py'),
                        functional / 'harness.py', functional / 'renderer_identity.py']):
        digest.update(str(path.relative_to(ROOT)).encode() + b'\0' + path.read_bytes())
    return digest.hexdigest()


def stop_slice(owned_slice, control_env):
    try:
        subprocess.run(['systemctl', '--user', 'stop', owned_slice], env=control_env,
                       capture_output=True, timeout=12, check=False)
        state = subprocess.run(['systemctl', '--user', 'show', owned_slice,
            '--property=ActiveState', '--value'], env=control_env, capture_output=True, text=True, timeout=5)
        if not state.returncode and state.stdout.strip() in ('inactive', 'failed'):
            return
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise CleanupError('Private slice cleanup failed for ' + owned_slice) from exc
    raise CleanupError('Could not verify private test slice cleanup: ' + owned_slice)


def stop_controller(process, owned_slice, control_env):
    """Always release independent user services, even if the group cannot be reaped."""
    try:
        for sig, timeout in ((signal.SIGTERM, 5), (signal.SIGKILL, 3)):
            try:
                os.killpg(process.pid, sig)
            except ProcessLookupError:
                pass  # The group may have exited between the two signals.
            try:
                process.wait(timeout=timeout)
                return
            except subprocess.TimeoutExpired:
                if sig == signal.SIGKILL:
                    raise
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise CleanupError(f'Could not verify private controller cleanup for PID {process.pid}') from exc
    finally:
        if owned_slice:
            stop_slice(owned_slice, control_env)


def controller_environment(env):
    """Keep the bus daemon and any activated services inside the disposable session."""
    runtime = Path(env['XDG_RUNTIME_DIR'])
    private = {key: env[key] for key in CONTROLLER_VARIABLES if key in env}
    private.update(PATH='/usr/bin:/bin', LANG='C.UTF-8', PYTHONPATH=str(ROOT / 'benchmarks'),
                   XDG_RUNTIME_DIR=str(runtime), DBUS_SYSTEM_BUS_ADDRESS='unix:path=' + str(runtime / 'no-system-bus'))
    for key, name in (('HOME', 'home'), ('XDG_CONFIG_HOME', 'config'), ('XDG_CACHE_HOME', 'cache'),
                      ('XDG_DATA_HOME', 'data'), ('XDG_STATE_HOME', 'state')):
        directory = runtime / name
        directory.mkdir(mode=0o700)
        private[key] = str(directory)
    return private


def execute(command, path, env, timeout):
    with path.open('wb') as log:
        wrapped = ([sys.executable, str(TESTS / 'selftest_entry.py'), *command[1:]]
                   if command[0] == sys.executable else command)
        runtime = f'/run/user/{os.getuid()}'
        control_env = {'PATH': '/usr/bin:/bin', 'LANG': 'C.UTF-8', 'XDG_RUNTIME_DIR': runtime,
                       'DBUS_SESSION_BUS_ADDRESS': 'unix:path=' + runtime + '/bus'}
        launch_env = env
        if env.get('VELA_SELFTEST_PRIVATE_BUS') == '1':
            private = controller_environment(env)
            wrapped = ['dbus-run-session', '--', *wrapped]
            if '--resources' in command:
                # The private desktop and shell run with the invoker's
                # permissions. In particular a file capability on KWin must
                # not elevate the guest compositor above its own collector.
                wrapped = ['setpriv', '--no-new-privs', *wrapped]
            # A scope also owns descendants that start a new process group.
            # The shared private slice owns this scope and independent native
            # instruments, so a timeout can release both without PID guessing.
            wrapped = ['systemd-run', '--user', '--scope', '--quiet', '--collect',
                       '--expand-environment=no',
                       '--unit=vela-selftest-controller-' + uuid.uuid4().hex + '.scope',
                       '--property=TimeoutStopSec=3', '--slice=' + env['VELA_SELFTEST_SLICE'],
                       '/usr/bin/env', '-i', *(key + '=' + value for key, value in private.items()), *wrapped]
            launch_env = control_env
        process = subprocess.Popen(wrapped, cwd=ROOT, env=launch_env, stdin=subprocess.DEVNULL,
                                   stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
        try:
            status = process.wait(timeout=timeout)
            if status == os.EX_IOERR and env.get('VELA_SELFTEST_PRIVATE_BUS') == '1':
                raise CleanupError(f'Private controller runtime cleanup failed. See {path}')
            return status, None
        except subprocess.TimeoutExpired:
            return None, f'Case exceeded {timeout} seconds'
        finally:
            stop_controller(process, env.get('VELA_SELFTEST_SLICE'), control_env)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, default=Path('build-native-displays'))
    parser.add_argument('--suite', choices=('quick', 'full', 'systemd'), default='quick')
    parser.add_argument('--case', action='append', help='Run only a named case; repeat for multiple cases (see --list)')
    parser.add_argument('--output', type=Path, help='New directory for checkpointed results, logs and native evidence')
    parser.add_argument('--list', action='store_true', help='Print cases without running them')
    args = parser.parse_args(argv)
    build = args.build.resolve()
    selected = cases(args.suite, build)
    if args.case:
        wanted = set(args.case)
        unknown = wanted - {name for name, _, _, _ in selected}
        if unknown:
            parser.error('Cases outside this suite: ' + ', '.join(sorted(unknown)))
        if any(name.startswith(PRIVATE_CASES) for name in wanted):
            wanted.add('native-build')
        selected = [case for case in selected if case[0] in wanted]
    if args.list:
        print(json.dumps([{'case': name, 'timeout_seconds': timeout} for name, _, timeout, _ in selected], indent=2))
        return 0
    if os.geteuid() == 0:
        parser.error('run unprivileged; this command never takes over the physical desktop')
    output = (args.output or ROOT / 'benchmark-results' / ('selftest-' +
              datetime.now(UTC).strftime('%Y%m%dT%H%M%SZ-') + uuid.uuid4().hex[:8])).resolve()
    output.mkdir(parents=True, mode=0o700, exist_ok=False)
    env = dict(os.environ, PYTHONPATH=str(ROOT / 'benchmarks'), VELA_BUILD=str(build),
               XDG_RUNTIME_DIR=f'/run/user/{os.getuid()}',
               DBUS_SESSION_BUS_ADDRESS=f'unix:path=/run/user/{os.getuid()}/bus')
    # Only the selected cases may set evidence destinations or request a
    # private bus. Build and CPU cases have no disposable runtime directory.
    for key in ('VELA_P3_DEFER_AUDIT', 'VELA_P3_EVIDENCE', 'VELA_P2_EVIDENCE', 'VELA_P4_EVIDENCE',
                'VELA_TEST_CORPUS', 'VELA_SELFTEST_EVIDENCE', 'VELA_SELFTEST_PRIVATE_BUS'):
        env.pop(key, None)
    summary = {'schema': 1, 'suite': args.suite, 'source_fingerprint': source_fingerprint(),
               'build': str(build), 'physical_acceptance': False, 'performance_comparison_available': False,
               'coverage_limits': ['kernel evdev/uinput', 'PAM/logind and system-manager UID isolation',
                                   'physical DRM/VT, monitor, brightness and power restoration'],
               'status': 'running', 'cases': []}
    atomic_json(output / 'summary.json', summary)
    began = time.monotonic()
    for name, command, timeout, extra in selected:
        directory = output / name
        directory.mkdir()
        case_env = dict(env, **{key: str(directory / value) if value == 'evidence' else value
                               for key, value in extra.items()})
        case_env['VELA_SELFTEST_SLICE'] = 'vela_selftest_' + uuid.uuid4().hex + '.slice'
        private_runtime = nullcontext()
        if name.startswith(PRIVATE_CASES):
            # Keep AF_UNIX paths below sun_path's limit even in deep checkouts.
            private_runtime = private_directory(prefix='vela-selftest-xdg-')
        print('[selftest] ' + name, flush=True)
        start = time.monotonic()
        cleanup_failed = False
        try:
            with private_runtime as runtime:
                if runtime:
                    case_env.update(XDG_RUNTIME_DIR=runtime, VELA_SELFTEST_PRIVATE_BUS='1')
                status, error = execute(command, directory / 'test.log', case_env, timeout)
        except (OSError, RuntimeError, subprocess.TimeoutExpired) as exc:
            status, error = None, str(exc)
            cleanup_failed = isinstance(exc, CleanupError)
        result = {'case': name, 'status': 'passed' if status == 0 else 'incomplete' if status == 77 else 'failed',
                  'returncode': status, 'seconds': round(time.monotonic() - start, 3),
                  'log': str((directory / 'test.log').relative_to(output))}
        if error:
            result['error'] = error
        summary['cases'].append(result)
        atomic_json(output / 'summary.json', summary)
        print(f"[selftest] {name}: {result['status']} ({result['seconds']:.1f}s)", flush=True)
        if cleanup_failed:
            break
    summary.update(status='passed' if all(case['status'] == 'passed' for case in summary['cases']) else 'failed',
                   seconds=round(time.monotonic() - began, 3))
    summary['source_fingerprint_at_end'] = source_fingerprint()
    if summary['source_fingerprint_at_end'] != summary['source_fingerprint']:
        summary.update(status='failed', source_changed_during_run=True)
    binaries = [*sorted((build / 'tools').glob('vela-*')), build / 'compositor/vela-compositor', build / 'shell/vela-shell']
    summary['native_binary_sha256'] = {str(path.relative_to(build)): hashlib.sha256(path.read_bytes()).hexdigest()
        for path in binaries if path.is_file() and os.access(path, os.X_OK)}
    atomic_json(output / 'summary.json', summary)
    print('Selftest: ' + summary['status'] + '; report: ' + str(output / 'summary.json'), flush=True)
    return 0 if summary['status'] == 'passed' else 1


if __name__ == '__main__':
    raise SystemExit(main())
