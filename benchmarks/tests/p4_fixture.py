# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Shared P4 controller, offline audit and evidence for private compositors."""
import argparse
import hashlib
from html import escape
import json
import os
from pathlib import Path
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from vela_bench import BenchError, corpus
from vela_bench.archive import atomic_json, atomic_text, decode_json, read_json
from vela_bench.calibration import Lines, stop_process
from vela_bench.conditions import compare_outputs
from vela_bench.host import Layout
from vela_bench.platform_workloads import (SCALES, STATES, apply_outputs, audit_measurements,
                                           query_outputs, run_workload)

ROOT = Path(__file__).resolve().parents[2]
SCOPES = {'vela': 'isolated-headless-production-P4-controller', 'plasma': 'private-kwin-production-P4-controller'}


def kwin_parking(scale):
    # P3's fake-input client converts 0..65535 to a fixed logical 0..1079.
    # KWin's logical output height changes for every P4 scaling condition.
    if scale not in SCALES:
        raise BenchError('Unexpected KWin pointer scale')
    return f'point 0 {round((round(1080 / scale) - 1) * 65535 / (2 * 1079))}'


def verify_kwin_input(result):
    for row in result['scenarios'].values():
        parked = row['pointer_parking']
        if (parked.get('fixture_command') != kwin_parking(row['scale'])
                or parked.get('fixture_scale') != row['scale']
                or any(action.get('fixture_command') != action['command'] for action in row['injections'])):
            raise BenchError('KWin fixture pointer or keyboard receipt changed')


def inventory(tools, env, enabled):
    if not enabled:
        return {case: {'tool': name, 'status': 'unsupported', 'reason': 'not-installed'}
                for case, name in corpus.CASES.items()}
    binaries = {}
    for name in sorted(set(corpus.CASES.values())):
        path = tools / name
        binaries[name] = {
            'tool': name, 'status': 'available',
            'binary_sha256': hashlib.sha256(path.read_bytes()).hexdigest(),
            'description': decode_json(subprocess.check_output([str(path), '--describe'],
                                                                env=env, text=True, timeout=15)),
        }
    return corpus.validate_inventory({case: binaries[name] for case, name in corpus.CASES.items()})


def corpus_only(host, record, directory, target, layout, profile, progress):
    """Keep the standalone corpus check independent of the pattern matrix."""
    result = {'scenarios': {}}
    path = directory / 'corpus-result.json'
    try:
        with (directory / 'corpus-errors').open('wb') as errors:
            keyboard = host.spawn([str(layout.helper.parent / 'vela-bench-input')], errors)
            try:
                keys = Lines(keyboard)
                keys.next(time.monotonic() + 5)
                time.sleep(.5)
                corpus.run(host, record, directory, target, layout, profile, lambda: None,
                           progress, result, keyboard, keys, errors)
            finally:
                stop_process(keyboard)
                apply_outputs(host, record, layout, target, profile['outputs'])
    finally:
        atomic_json(path, result)
    return result


def reopen(directory, target, profile, mode):
    if mode != 'corpus':
        return audit_measurements(directory, target, profile, 'scaling')
    saved = read_json(directory / 'corpus-result.json')
    if sorted(corpus.audit(saved, directory, profile, target, settling=True)) != sorted(saved['scenarios']):
        raise BenchError('Corpus evidence differs from the measured cases')
    return saved


def counts(result, mode):
    availability = result['corpus_availability']
    if mode != 'pattern':
        for case in ('qt-wayland', 'gtk-wayland', 'qt-xwayland'):
            if availability[case]['status'] != 'supported':
                raise BenchError(f'Required corpus case unavailable: {case} {availability[case]}')
    pattern_cases = 0 if mode == 'corpus' else len(SCALES) * len(STATES)
    corpus_cases = sum(row.get('cases', 0) for row in availability.values())
    if len(result['scenarios']) != pattern_cases + corpus_cases or mode == 'pattern' and corpus_cases:
        raise BenchError('Unexpected P4 scaling case count')
    return dict(cases=len(result['scenarios']), pattern_cases=pattern_cases, corpus_cases=corpus_cases,
                corpus=availability)


def audit(directory):
    """Recompute private captures from disk, including unsupported receipts."""
    directory = Path(directory)
    scope = read_json(directory / 'development-scope.json')
    if (scope.get('target') not in SCOPES or scope.get('scope') != SCOPES[scope['target']]
            or scope.get('mode') not in ('pattern', 'corpus', 'full') or scope.get('input') != 'fixture'
            or scope.get('status') != 'passed' or scope.get('capture_and_pixel_audit') is not True
            or scope.get('scale1_restored') is not True
            or any(scope.get(key) is not False for key in ('physical_acceptance', 'performance_comparison_available',
                                                          'kernel_uinput_qualified'))):
        raise BenchError('Invalid private scaling scope')
    result = reopen(directory, scope['target'], scope['profile'], scope['mode'])
    if scope['target'] == 'plasma':
        if scope.get('pointer_parking') != 'org_kde_kwin_fake_input_v4':
            raise BenchError('Missing KWin pointer fixture identity')
        verify_kwin_input(result)
    if any(scope.get(key) != value for key, value in counts(result, scope['mode']).items()):
        raise BenchError('Private scaling case counts or availability changed')
    return result


def report(target, result):
    desktop = 'Headless Vela' if target == 'vela' else 'Virtual KWin'
    parts = ['<!doctype html><meta charset="utf-8"><title>P4 development evidence</title>',
             f'<h1>{desktop} scaling evidence</h1>',
             '<p>Private session with fixture input. Physical TTY acceptance and performance comparisons are out of scope.</p>',
             '<p>Pattern differences count mismatched pixels. Corpus span error measures marker geometry only.</p>',
             '<ul>']
    for case, row in result['corpus_availability'].items():
        detail = f"{row['cases']} captures" if 'cases' in row else f"unsupported ({row['reason']})"
        parts.append(f'<li>{escape(case)} — {escape(detail)}</li>')
    parts.extend(['</ul>',
             '<table><tr><th>Case</th><th>Different pattern pixels</th><th>Corpus span error (px)</th>'
             '<th>Offscreen pixels</th><th>Original PNG</th><th>Unscaled crop</th></tr>'])
    for name, row in result['scenarios'].items():
        metrics = row['metrics']
        crop = f'<a href="{escape(row["crop_file"])}">crop</a>' if 'crop_file' in row else ''
        parts.append(f'<tr><td>{escape(name)}</td><td>{metrics.get("different_pixels", "")}</td>'
                     f'<td>{metrics.get("span_error_pixels", "")}</td><td>{metrics["offscreen_pixels"]}</td>'
                     f'<td><a href="{escape(row["image_file"])}">capture</a></td><td>{crop}</td></tr>')
    return '\n'.join([*parts, '</table>'])


def run_fixture(host, target, profile, mode, tools, env, temporary, *, renderer=None):
    if mode not in ('pattern', 'corpus', 'full'):
        raise ValueError(f'Unknown P4 fixture mode: {mode}')
    # Write directly to a fresh directory. A killed controller still leaves
    # its captures and last attempted case, never the temporary HOME or bus.
    destination = os.environ.get('VELA_P4_EVIDENCE')
    directory = ROOT / destination if destination else temporary / 'evidence'
    directory.mkdir(mode=0o700, parents=True)
    if renderer is not None:
        from private_renderer import save
        save(directory, target, renderer)
    layout = Layout(directory)
    scope = {'scope': SCOPES[target], 'target': target, 'mode': mode,
             'profile': profile, 'physical_acceptance': False, 'performance_comparison_available': False,
             'kernel_uinput_qualified': False, 'input': 'fixture', 'capture_and_pixel_audit': False,
             'pointer_parking': 'virtual-pointer' if target == 'vela' else 'org_kde_kwin_fake_input_v4',
             'status': 'running'}
    path = directory / 'development-scope.json'

    def progress(label):
        scope['stage'] = label
        atomic_json(path, scope)

    try:
        progress('inventory')
        record = {'uid': os.getuid(), 'gid': os.getgid(),
                  'corpus_inventory': inventory(tools, env, mode != 'pattern')}
        if mode == 'corpus':
            result = corpus_only(host, record, directory, target, layout, profile, progress)
        else:
            result = run_workload(host, record, directory, target, layout, profile, 'scaling', lambda: None, progress)
            if result['status'] != 'passed':
                raise BenchError(f"Scaling failed at {scope['stage']}: {result['failures']}")
        progress('offline-audit')
        if reopen(directory, target, profile, mode) != result:
            raise BenchError('Scaling evidence differs from the measured cases')
        if target == 'plasma':
            verify_kwin_input(result)
        scope.update(counts(result, mode))
        progress('verify-restoration')
        compare_outputs(query_outputs(host, record, layout, target), profile['outputs'])
        if destination:
            atomic_text(directory / 'report.html', report(target, result))
        scope.update(status='passed', stage='complete', capture_and_pixel_audit=True, scale1_restored=True)
        return scope
    except (Exception, SystemExit) as exc:
        scope.update(status='failed', error=str(exc))
        raise
    finally:
        atomic_json(path, scope)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Reopen and audit private P4 scaling captures')
    parser.add_argument('evidence', type=Path)
    directory = parser.parse_args().evidence
    result = audit(directory)
    print(json.dumps({'cases': len(result['scenarios']), 'corpus': result['corpus_availability'],
                      'physical_acceptance': False}, indent=2))
