# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Rootless P4 resource controller for a single disposable user slice."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from vela_bench import BenchError, resources
from vela_bench.archive import atomic_json, read_json
from vela_bench.host import Layout
from vela_bench.platform_workloads import RESOURCE_CONDITIONS, audit_measurements, run_workload

ROOT = Path(__file__).resolve().parents[2]


def desktop_identity(target, uid, owned):
    deadline = time.monotonic() + 15
    while True:
        sample = resources.snapshot(uid, private_slice=owned)
        try:
            return resources.private_desktop(sample, target, os.getpid())
        except BenchError:
            if time.monotonic() >= deadline:
                raise
            time.sleep(.25)


def require_no_new_privileges(path):
    status = (path / 'status').read_text()
    if not any(line.split() == ['NoNewPrivs:', '1'] for line in status.splitlines()):
        raise BenchError(f'Private resource sessions require NoNewPrivileges at {path}/status')


def verify_desktop(identity, proc=Path('/proc')):
    for executable, process in identity.items():
        path = proc / str(process['pid'])
        require_no_new_privileges(path)
        stat = (path / 'stat').read_text()
        if (resources.process_stat(stat)[1] != process['start_ticks']
                or (path / 'cgroup').read_text().strip() != process['cgroup']
                or Path(os.readlink(path / 'exe')).name != executable):
            raise BenchError(f'Private {executable} exited, restarted or moved outside the measured slice')


def audit(directory):
    """Explicit private audit. Never infer permission to audit a slice from production evidence."""
    directory = Path(directory)
    scope = read_json(directory / 'development-scope.json')
    if (scope.get('phase') != 'overhead' or scope.get('scope') != 'private-user-slice-including-controller'
            or scope.get('target') not in ('vela', 'plasma') or scope.get('status') != 'passed'
            or scope.get('offline_resource_audit') is not True or not scope.get('private_slice')
            or scope.get('controller_no_new_privileges') is not True or type(scope.get('controller_pid')) is not int
            or scope.get('conditions') != list(RESOURCE_CONDITIONS)
            or scope.get('real_user_manager') is not True or scope.get('input') != 'fixture'
            or any(scope.get(key) is not False for key in ('capture_enabled', 'physical_acceptance',
                   'performance_comparison_available', 'kernel_uinput_qualified', 'reserved_uid_isolation'))):
        raise BenchError('Invalid private resource scope')
    target = scope['target']
    if read_json(directory / f'{target}-session.json') != {
            'session': {'User': str(scope['uid'])}, 'private_slice': scope['private_slice'],
            'controller_pid': scope['controller_pid'], 'controller_no_new_privileges': True,
            'desktop_processes': scope['desktop_processes'], 'physical_acceptance': False}:
        raise BenchError('Private session differs from its resource scope')
    return audit_measurements(directory, target, scope['profile'], 'overhead', private_slice=scope['private_slice'])


def run_resources(target, profile, env, tools, temporary, keyboard, *, renderer=None):
    from private_manager import PrivateManager, prepare_tools

    owned = os.environ.get('VELA_SELFTEST_SLICE')
    if not owned or os.geteuid() == 0:
        raise BenchError('Run the resource fixture through the unprivileged selftest supervisor')
    uid = os.getuid()
    group = resources.accounting_cgroup(uid, owned)
    if not Path('/proc/self/cgroup').read_text().strip().startswith(group + '/'):
        raise BenchError('Private resource controller did not enter its assigned slice')
    destination = os.environ.get('VELA_P4_EVIDENCE')
    directory = ROOT / destination if destination else temporary / 'evidence'
    directory.mkdir(mode=0o700, parents=True)
    if renderer is not None:
        from private_renderer import save
        save(directory, target, renderer)
    layout = Layout(temporary / 'instruments')
    prepare_tools(layout, tools.parent)
    socket = Path(env['XDG_RUNTIME_DIR']) / env['WAYLAND_DISPLAY']
    scope = {'target': target, 'profile': profile, 'phase': 'overhead', 'private_slice': owned,
             'scope': 'private-user-slice-including-controller', 'uid': uid, 'capture_enabled': False,
             'physical_acceptance': False, 'performance_comparison_available': False,
             'input': 'fixture', 'kernel_uinput_qualified': False, 'reserved_uid_isolation': False,
             'real_user_manager': True, 'status': 'running', 'offline_resource_audit': False}
    path = directory / 'development-scope.json'

    def health():
        if not socket.is_socket():
            raise BenchError('Private compositor socket disappeared during resource measurement')
        verify_desktop(scope['desktop_processes'])

    def progress(label):
        scope['stage'] = label
        atomic_json(path, scope)

    class ResourceManager(PrivateManager):
        def mapped(self, command):
            if command[-1] == '_resource-workload':
                command = [*command[:-2], str(Path(__file__).resolve()), '_resource-workload']
            mapped = super().mapped(command)
            if mapped[0] == '/usr/bin/systemd-run' and 'MESA_LOADER_DRIVER_OVERRIDE' in env:
                mapped.insert(2, '--setenv=MESA_LOADER_DRIVER_OVERRIDE=' + env['MESA_LOADER_DRIVER_OVERRIDE'])
            return mapped

        def spawn(self, command, errors):
            if command[0].endswith('vela-bench-input'):
                process = subprocess.Popen(keyboard, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                           stderr=errors, bufsize=0)
                self.processes.append(process)
                return process
            return super().spawn(command, errors)

    try:
        progress('prepare')
        require_no_new_privileges(Path('/proc/self'))
        scope.update(controller_pid=os.getpid(), controller_no_new_privileges=True)
        scope['desktop_processes'] = desktop_identity(target, uid, owned)
        health()
        atomic_json(directory / f'{target}-session.json', {'session': {'User': str(uid)},
                    'controller_pid': scope['controller_pid'], 'controller_no_new_privileges': True,
                    'private_slice': owned, 'desktop_processes': scope['desktop_processes'], 'physical_acceptance': False})
        with ResourceManager(env, layout) as host:
            result = run_workload(host, {'uid': uid, 'gid': os.getgid()}, directory, target,
                                  layout, profile, 'overhead', health, progress, private_slice=owned)
            if result['status'] != 'passed':
                raise BenchError(f"Resource workload failed at {scope['stage']}: {result['failures']}")
        health()
        progress('offline-audit')
        if audit_measurements(directory, target, profile, 'overhead', private_slice=owned) != result:
            raise BenchError('Private resource data differ from the raw evidence')
        scope.update(status='passed', stage='complete', offline_resource_audit=True,
                     conditions=list(result['scenarios']))
        return scope
    except (Exception, SystemExit) as exc:
        scope.update(status='failed', error=str(exc))
        raise
    finally:
        atomic_json(path, scope)


if __name__ == '__main__':
    if sys.argv[1:] == ['_resource-workload']:
        if os.geteuid() == 0:
            raise SystemExit(1)
        print(json.dumps(resources.hash_client()), flush=True)
    else:
        parser = argparse.ArgumentParser(description='Reopen and audit private P4 resource evidence')
        parser.add_argument('evidence', type=Path)
        result = audit(parser.parse_args().evidence)
        print(json.dumps(result['scenarios'], indent=2))
