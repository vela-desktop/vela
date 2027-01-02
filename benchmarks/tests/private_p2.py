#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
r"""Reopen private P2 evidence and audit it without a running compositor.

Collect with a native test build, an unprivileged user manager and a fresh output
directory for each run. From the repository root, for example,

  VELA_BUILD="$PWD/build" VELA_SELFTEST_EVIDENCE=/tmp/vela-p2 \
    python3 benchmarks/tests/session_integration.py vela --p2-neutral
  VELA_BUILD="$PWD/build" VELA_SELFTEST_EVIDENCE=/tmp/kwin-p2 \
    python3 benchmarks/tests/session_integration.py plasma --p2-neutral
  python3 benchmarks/tests/private_p2.py /tmp/vela-p2
  python3 benchmarks/tests/private_p2.py /tmp/kwin-p2

Use --p2-responsiveness or --p2-motion to run just one neutral phase in its
own session, or --p2-slow-apps for the eight slow producer and contention
scenarios. Append --vela-sync-test to exercise Vela's sync profile.
Use a new VELA_SELFTEST_EVIDENCE directory for each invocation.

The test keyboards speak different Wayland protocols. Their injection bounds,
and virtual output feedback even when it carries VSYNC flags, cannot qualify
physical performance or rank desktops. The controller's uinput handshake is a
test fixture. No kernel device is created.
"""
import argparse
from functools import partial
import hashlib
import json
from pathlib import Path
import sys
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from vela_bench import BenchError, measurements
from vela_bench.archive import atomic_json, read_json
from vela_bench.conditions import normalized_outputs
from vela_bench.model import vela_environment

PHASES = {'neutral': ('responsiveness', 'motion'), 'responsiveness': ('responsiveness',),
          'motion': ('motion',), 'slow-apps': ('slow-apps',)}
INPUT_PROTOCOL = {'vela': 'zwp_virtual_keyboard_v1', 'plasma': 'org_kde_kwin_fake_input_v4'}


def profile_from_outputs(target, outputs):
    """Use the active mode read back from the Vela command socket or KScreen."""
    if target == 'plasma':
        outputs = normalized_outputs(json.dumps(outputs), target)
    if target not in INPUT_PROTOCOL or not isinstance(outputs, list) or len(outputs) != 1:
        raise BenchError('Expected one private Vela or KWin output')
    output = outputs[0]
    if output.get('enabled') is not True or output.get('scale') != 1:
        raise BenchError('Expected an enabled private output at scale 1')
    if target == 'vela':
        mode = dict(width=output['modeWidth'], height=output['modeHeight'], refresh_mhz=output['refreshMhz'])
    else:
        current = next(mode for mode in output['modes'] if mode['id'] == output['current_mode_id'])
        mode = {key: current[key] for key in ('width', 'height', 'refresh_mhz')}
    if (any(type(value) is not int or value <= 0 for value in mode.values())
            or (mode['width'], mode['height']) != (1920, 1080)):
        raise BenchError('Missing refresh rate or unexpected private output resolution')
    return {'primary': output['name'], 'mode': mode}


def development_scope(target, directory, workload):
    profile = profile_from_outputs(target, read_json(directory / 'outputs.json'))
    sync = (directory / 'runtime-profile.json').exists()
    if sync:
        runtime = read_json(directory / 'runtime-profile.json')
        if (target != 'vela' or runtime.get('environment') != vela_environment(True)
                or runtime.get('scanout_policy', {}).get('envDisabled') is not True
                or runtime.get('gpu_wait_log_verified') is not True or runtime.get('physical_acceptance') is not False):
            raise BenchError('Invalid private Vela sync profile')
    if workload not in PHASES:
        raise BenchError('Unknown private P2 workload')
    return {'target': target, 'profile': profile, 'input_fixture': INPUT_PROTOCOL[target],
            'scope': 'private-compositor-neutral-client', 'real_user_manager': True, 'workload': workload,
            'vela_sync_test': sync, 'cpu_load_max_cores': 2 if workload == 'slow-apps' else None,
            'physical_acceptance': False, 'performance_comparison_available': False,
            'kernel_uinput': False, 'uid_isolation': False, 'pam_logind_vt': False, 'native_capture': False}


def virtual_feedback():
    # Keep the production calculation (including physical_output_verified)
    # unchanged. Only the test process can accept missing virtual VSYNC flags.
    return patch.multiple(measurements,
                          input_metrics=partial(measurements.input_metrics, physical_output_required=False),
                          motion_metrics=partial(measurements.motion_metrics, physical_output_required=False),
                          producer_metrics=partial(measurements.producer_metrics, physical_output_required=False))


def review(directory, target, workload, *, method=measurements.VERSION):
    if method not in measurements.ORDERED_VERSIONS:
        raise BenchError('Unexpected P2 method')
    scope = development_scope(target, directory, workload)
    if read_json(directory / 'development-scope.json') != scope:
        raise BenchError('Private P2 scope or output profile changed')
    metrics, calibration = {}, {}
    evidence = [directory / 'outputs.json', directory / 'development-scope.json']
    if scope['vela_sync_test']:
        evidence.append(directory / 'runtime-profile.json')
    with virtual_feedback():
        for phase in PHASES[workload]:
            path = directory / phase
            result = measurements.audit_measurements(path, target, scope['profile'], phase)
            if result['method'] != method:
                raise BenchError('Unexpected P2 method')
            if phase == 'slow-apps':
                metrics = result['scenarios']
                for mode in ('explicit', 'implicit'):
                    _, rows = measurements.records(path / f'{target}-producer-{mode}.jsonl')
                    # audit_measurements rechecks the full native calibration
                    # contract before the private receipt can include it.
                    calibration[mode] = next(row for row in rows if row['event'] == 'calibrated')
            else:
                metrics.update(result['scenarios']['neutral'])
            evidence.extend(sorted(path.glob('*.json*')))
    digests = {str(file.relative_to(directory)): hashlib.sha256(file.read_bytes()).hexdigest() for file in evidence}
    return dict(scope, status='passed', method=method, raw_audit=True,
                cleanup_verified=True, metrics=metrics, calibration=calibration, sha256=digests)


def collect(manager, record, directory, target, layout, outputs, health, workload):
    atomic_json(directory / 'outputs.json', outputs)
    scope = development_scope(target, directory, workload)
    atomic_json(directory / 'development-scope.json', scope)
    # Both controllers write <target>-measurements.json. Keep independent raw
    # trees so the second phase can never overwrite the first one's summary.
    with manager as host, virtual_feedback():
        for phase in PHASES[workload]:
            path = directory / phase
            path.mkdir()
            if phase == 'slow-apps':
                # The producer and load streams must identify this unprivileged
                # user, even though no PAM or logind session is provisioned.
                atomic_json(path / f'{target}-session.json',
                            {'session': {'User': str(record['uid'])}, 'private_user_fixture': True})
            result = measurements.run_workload(host, record, path, target, layout, scope['profile'], phase, health,
                                               progress=lambda label: print(label, flush=True))
            if result['status'] != 'passed':
                raise BenchError(f'Private {target} {phase} failed: {result["failures"]}')
    # Publish success only after PrivateManager has verified unit cleanup.
    atomic_json(directory / 'selftest-result.json', review(directory, target, workload))


def audit(directory):
    saved = read_json(directory / 'selftest-result.json')
    result = review(directory, saved['target'], saved['workload'], method=saved.get('method'))
    if result != saved:
        raise BenchError('Private P2 summary or raw evidence changed')
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('evidence', type=Path)
    print(json.dumps(audit(parser.parse_args().evidence), indent=2))
