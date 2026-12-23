# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline P4 resource checks for one disposable user slice."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from vela_bench import BenchError
from vela_bench.archive import read_json
from vela_bench.platform_workloads import RESOURCE_CONDITIONS, audit_measurements


def require_no_new_privileges(path):
    status = (path / 'status').read_text()
    if not any(line.split() == ['NoNewPrivs:', '1'] for line in status.splitlines()):
        raise BenchError(f'Private resource sessions require NoNewPrivileges at {path}/status')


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
