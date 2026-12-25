#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Production P4 scaling controller on a private headless Vela, fixture input only."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests/functional"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from harness import PrivateBus, Session, hermetic_environment, tool
from vela_bench.conditions import normalized_outputs,desired_profile
from p4_fixture import run_fixture
import private_renderer

WLR_RANDR = os.environ.get('VELA_TEST_WLR_RANDR', 'wlr-randr')

KEYBOARD='''import json,subprocess,sys,time
device=subprocess.Popen([sys.argv[1],'-'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True)
print(json.dumps({'event':'uinput-ready','method':'linux-uinput-fixed-desktop-v1','clock':'CLOCK_MONOTONIC','sysfs':'/sys/devices/virtual/input/input999999999'}),flush=True)
mapping={'snap-left':'super+Left','snap-right':'super+Right','maximize':'super+Up','restore':'super+Down'}
try:
    for index,line in enumerate(sys.stdin,1):
        began=time.monotonic_ns()
        command='move\\t0\\t540' if line.strip()=='point 0 32768' else 'key\\t'+mapping[line.strip()]
        device.stdin.write(command+'\\n');device.stdin.flush()
        if device.stdout.readline().strip()!='OK':raise RuntimeError('fixture input failed')
        print(json.dumps({'event':'injected','action_id':index,'before_monotonic_ns':began,'after_monotonic_ns':time.monotonic_ns()}),flush=True)
finally:
    device.stdin.close();device.wait(timeout=3)
'''


@contextmanager
def private_session():
    with tempfile.TemporaryDirectory(prefix='vela-p4-') as home:
        env = hermetic_environment(os.environ, home)
        if os.environ.get('VELA_P4_EVIDENCE'):
            env['VELA_P4_EVIDENCE'] = os.environ['VELA_P4_EVIDENCE']
        with patch.dict(os.environ, env, clear=True), PrivateBus() as bus:
            with Session(size='1920x1080@60', env={'DBUS_SESSION_BUS_ADDRESS': bus.address}) as session:
                yield session


def client_environment(session):
    env = dict(session.client_env)
    # These clients are children of the test, so they miss the compositor's
    # VM-specific OpenGL driver selection (Venus or AMD DRM native context).
    log = session.log_text()
    if any(line in log for line in private_renderer.ZINK_LINES):
        env.setdefault('MESA_LOADER_DRIVER_OVERRIDE', 'zink')
    return env


def corpus_environment(session):
    env = client_environment(session)
    env['DISPLAY'] = session.wait_for_log('Xwayland on DISPLAY=', lambda line: line.split('DISPLAY=')[1].split()[0])
    return env


def current_profile(env):
    initial = normalized_outputs(subprocess.check_output([WLR_RANDR, '--json'], env=env, text=True), 'vela')
    current = next(m for m in initial[0]['modes'] if m['id'] == initial[0]['current_mode_id'])
    return desired_profile(initial, initial[0]['name'], {k: current[k] for k in ('width', 'height', 'refresh_mhz')})


def resource_check():
    from harness import BUILD
    from private_resources import run_resources
    if not os.environ.get('VELA_SELFTEST_SLICE'):
        raise RuntimeError('Run the resource fixture through the unprivileged selftest supervisor')
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        isolation = {'PIPEWIRE_REMOTE': str(root / 'no-pipewire'),
                     'DBUS_SYSTEM_BUS_ADDRESS': 'unix:path=' + str(root / 'no-system-bus')}
        shell = shlex.quote(str(Path(BUILD) / 'shell/vela-shell'))
        with Session(size='1920x1080@60', env=isolation, startup=shell) as session:
            env = client_environment(session)
            renderer = private_renderer.vela(session) if os.environ.get('VELA_P4_EVIDENCE') else None
            summary = run_resources('vela', current_profile(env), env, Path(tool('vela-pattern')).parent,
                                    root, [sys.executable, '-c', KEYBOARD, tool('vela-input')], renderer=renderer)
            print('VELA_RESOURCE_EVIDENCE ' + json.dumps(summary), flush=True)


class ScalingController(unittest.TestCase):
    def test_scaling_matrix_real_fractional_buffers_and_offline_pixel_audit(self):
        from types import SimpleNamespace
        with private_session() as session, tempfile.TemporaryDirectory() as temporary:
            directory=Path(temporary)
            requested = os.environ.get('VELA_TEST_CORPUS')
            mode = 'corpus' if requested == '1' else 'full' if requested else 'pattern'
            env = corpus_environment(session) if requested else dict(session.client_env)
            profile = current_profile(env)
            class Host:
                def spawn(self,command,errors):
                    if command[0].endswith('vela-bench-input'):
                        argv=[sys.executable,'-c',KEYBOARD,tool('vela-input')]
                    else:
                        at=next(i for i,v in enumerate(command) if Path(v).name in ('vela-pattern','vela-bench-corpus-qt','vela-bench-corpus-gtk','vela-bench-corpus-web'))
                        argv=[tool(Path(command[at]).name),*command[at+1:]]
                    return subprocess.Popen(argv,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=errors,env=env,bufsize=0)
                def run(self,command,**options):
                    if '--property=ActiveState' in command:
                        return SimpleNamespace(stdout='inactive\n',returncode=0)
                    if 'wlr-randr' in command or '/usr/bin/wlr-randr' in command:
                        at=next(i for i,v in enumerate(command) if v.endswith('wlr-randr'))
                        return subprocess.run([WLR_RANDR,*command[at+1:]],env=env,capture_output=True,text=True,check=True,timeout=15)
                    if '_capture' in command:
                        path=str(directory/'transient.png')
                        began=time.monotonic_ns()
                        session.screenshot(path)
                        end=time.monotonic_ns()
                        capture=json.loads(subprocess.check_output([tool('vela-bench-desktop'),'--analyze',path],env=env,text=True))
                        capture.update(event='capture',backend='ext-image-copy-capture-v1',index=0,
                                       begin_monotonic_ns=str(began),end_monotonic_ns=str(end))
                        return SimpleNamespace(stdout=json.dumps(capture),returncode=0)
                    return SimpleNamespace(stdout='',returncode=0)
            renderer = private_renderer.vela(session) if os.environ.get('VELA_P4_EVIDENCE') else None
            summary = run_fixture(Host(), 'vela', profile, mode, Path(tool('vela-pattern')).parent, env, directory,
                                  renderer=renderer)
            print('VELA_SCALING_EVIDENCE ' + json.dumps(summary), flush=True)


if __name__=='__main__':
    if sys.argv[1:] == ['--resources']:
        resource_check()
    else:
        unittest.main()
