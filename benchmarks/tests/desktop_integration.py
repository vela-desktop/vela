#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""P3 production controller on private compositors and real user services."""
from functools import partial
import json
import os
from pathlib import Path
import shlex
import shutil
import signal
import subprocess
import sys
import sysconfig
import time
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests/functional"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from harness import Session,tool,BUILD
from vela_bench import BenchError, desktop
from vela_bench.host import Layout
from vela_bench.archive import atomic_json, decode_json, read_json
from private_manager import DRIVER_VARIABLES, PrivateManager, prepare_tools
from private_runtime import private_directory
from private_p2 import INPUT_PROTOCOL, profile_from_outputs
import private_renderer

KEYBOARD=r'''import json,subprocess,sys,time
p=subprocess.Popen([sys.argv[1],'-'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True)
def send(command):
 p.stdin.write(command+'\n');p.stdin.flush()
 if p.stdout.readline().strip()!='OK':raise RuntimeError('virtual input fixture failed: '+command)
try:
 time.sleep(.3)
 print(json.dumps({'event':'uinput-ready','method':'linux-uinput-fixed-desktop-v1','clock':'CLOCK_MONOTONIC','sysfs':'/sys/devices/virtual/input/input999999999'}),flush=True)
 mapping={'launcher':'keycode\t125','escape':'keycode\t1','pulse':'keycode\t194','enter':'keycode\t28',
   'search':'type\tvelabenchscene','close':'key\talt+F4','desktop':'key\tsuper+d',
   'down':'down\tleft','up':'up\tleft','alt-tab-begin':'keydown\tAlt_L','alt-tab-end':'keyup\tAlt_L',
   'window-menu':'key\talt+space','maximize':'key\tsuper+Up','restore':'key\tsuper+Down',
   'snap-left':'key\tsuper+Left','snap-right':'key\tsuper+Right',
   'workspace-next':'key\tctrl+super+Right','workspace-previous':'key\tctrl+super+Left'}
 for index,line in enumerate(sys.stdin,1):
  c=line.strip()
  if c=='quit':break
  before=time.monotonic_ns()
  if c.startswith('point '):
   _,x,y=c.split();send('move\t'+str(round(int(x)*1919/65535))+'\t'+str(round(int(y)*1079/65535)))
  else:
   send(mapping[c])
   if c=='alt-tab-begin':send('keycode\t15')
  print(json.dumps({'event':'injected','action_id':index,'before_monotonic_ns':before,'after_monotonic_ns':time.monotonic_ns()}),flush=True)
finally:p.stdin.close();p.wait(timeout=3)
'''


def save_evidence(directory, target):
    destination = os.environ.get('VELA_P3_EVIDENCE')
    if not destination:
        return
    # Layout also holds a disposable HOME and symlinks to installed tools.
    # Only the flat observation files belong in a portable evidence bundle.
    output = Path(destination)
    output.mkdir(parents=True)
    for path in directory.iterdir():
        if (path.name in ('development-scope.json', 'controller-complete.json', 'outputs.json', 'plasmashell.log',
                          'renderer.json')
                or (path.name.startswith(target + '-desktop') and path.suffix in ('.json', '.jsonl', '.png', '.stderr'))):
            if path.is_file() and not path.is_symlink():
                shutil.copyfile(path, output / path.name)


def fixture_producer():
    # Virtual outputs have no physical presentation flag. Keep all other
    # checks, including acquire, calibration, timestamps and device identity.
    return patch.object(desktop, 'producer_metrics', partial(desktop.producer_metrics, physical_output_required=False))


def private_scope(target, phase, outputs, uid):
    return {'schema':2, 'target':target, 'phase':phase, 'uid':uid, 'input':'fixture',
            'profile':profile_from_outputs(target, outputs), 'input_fixture':INPUT_PROTOCOL[target],
            'cpu_load_max_cores':2 if phase=='slow-apps' else None, 'physical_acceptance':False,
            'performance_comparison_available':False, 'kernel_uinput':False, 'uid_isolation':False,
            'pam_logind_vt':False, 'real_user_manager':True, 'native_capture':True}


def private_socket(directory, target, env):
    runtime = Path(directory).parent / 'runtime'
    socket = runtime / env.get('WAYLAND_DISPLAY', '')
    if (env.get('XDG_RUNTIME_DIR') != str(runtime) or socket.parent != runtime or 'WAYLAND_SOCKET' in env
            or (target=='plasma' and socket.name!='wayland-private-p3')
            or (target=='vela' and env.get('WLR_BACKENDS')!='headless') or not socket.is_socket()):
        raise BenchError('P3 requires the private compositor socket')
    return socket


def audit_private(directory, target, phase):
    directory = Path(directory)
    scope = read_json(directory / 'development-scope.json')
    if (target not in ('vela', 'plasma') or phase not in desktop.PHASES or scope.get('input') != 'fixture'
            or scope.get('physical_acceptance') is not False or scope.get('real_user_manager') is not True
            or scope.get('target', target) != target or scope.get('phase', phase) != phase):
        raise RuntimeError('Missing or inconsistent private desktop scope')
    # Older private evidence supplied only a declared mode. The current
    # private runner archives the adapter readback and binds it to the scope.
    if 'schema' in scope or (directory/'outputs.json').exists():
        if scope != private_scope(target, phase, read_json(directory/'outputs.json'), scope.get('uid')):
            raise RuntimeError('Private desktop profile differs from its saved output')
    with fixture_producer():
        result = desktop.audit_observation(directory, target, scope['profile'], phase)
    if scope.get('uid', result.get('uid')) != result.get('uid'):
        raise RuntimeError('Private desktop UID differs from the saved observation')
    return result


def action_count(result):
    return len(result.get('base', {}).get('actions', [])) + len(result['actions'])


def complete(directory, target, phase, result, audit):
    receipt = {'target':target, 'phase':phase, 'actions':action_count(result), 'raw_audit':audit,
               'physical_acceptance':False, 'real_user_manager':True}
    atomic_json(Path(directory) / 'controller-complete.json', receipt)
    print('P3_PASSED ' + json.dumps(receipt), flush=True)


def stop_owned(processes, *, groups=False):
    errors = []
    for process in processes:
        if process is None:
            continue
        try:
            for sig in (signal.SIGTERM, signal.SIGKILL):
                try:
                    if groups:
                        os.killpg(process.pid, sig)
                    else:
                        process.send_signal(sig)
                except ProcessLookupError:
                    pass
                try:
                    process.wait(timeout=3)
                    break
                except subprocess.TimeoutExpired:
                    if sig == signal.SIGKILL:
                        raise
        except (OSError, subprocess.TimeoutExpired) as exc:
            errors.append(str(exc))
    if errors:
        raise RuntimeError('Private P3 cleanup failed: ' + '; '.join(errors))


def check(env,target,directory,phase,*,session=None,input_command=None,audit=True):
    socket=private_socket(directory,target,env)
    def health():
        if not socket.is_socket() or (session and session.process.poll() is not None):
            raise BenchError('Private compositor stopped during P3')
    def current_outputs():
        health()
        if target=='vela':
            return session.state()['outputs']
        return decode_json(subprocess.check_output([tool('vela-bench-desktop'),'--outputs'],env=env,text=True,timeout=30))
    outputs=current_outputs()
    if target == 'vela' and os.environ.get('VELA_P3_EVIDENCE'):
        private_renderer.save(directory, target, private_renderer.vela(session))
    if target == 'plasma' and env.get('VELA_RECORD_RENDERER') == '1':
        private_renderer.save(directory, target, private_renderer.kwin(env, directory.parent / 'runtime'))
    atomic_json(directory/'outputs.json',outputs)
    scope=private_scope(target,phase,outputs,os.getuid())
    atomic_json(directory/'development-scope.json',scope)
    profile=scope['profile']
    layout=Layout(directory)
    layout.home.mkdir(parents=True,exist_ok=True)
    layout.helper.parent.mkdir(parents=True,exist_ok=True)
    prepare_tools(layout,BUILD)
    if not (layout.home/'.local/share/applications').exists():
        desktop.prepare_scene(layout,{'uid':os.getuid(),'gid':os.getgid()})
    keyboards=[]
    manager=PrivateManager(env,layout)
    class Host:
        def spawn(self,command,errors):
            if command[0].endswith('vela-bench-input'):
                argv=input_command or [sys.executable,'-c',KEYBOARD,tool('vela-input')]
                p=subprocess.Popen(argv,env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=errors,bufsize=0,start_new_session=True)
                keyboards.append(p)
                return p
            return manager.spawn(command,errors)
        def run(self,command,**options):
            return manager.run(command,**options)
    try:
        with fixture_producer():
            result=desktop.run_observation(Host(),{'uid':os.getuid(),'gid':os.getgid()},directory,target,layout,profile,phase,
                health,progress=lambda name:print(name,flush=True))
        if result['status']!='passed':
            raise RuntimeError('Private P3 failed: '+'; '.join(result['failures']))
        if profile != profile_from_outputs(target,current_outputs()):
            raise RuntimeError('Private output changed during P3')
        if audit and audit_private(directory,target,phase)!=result:
            raise RuntimeError('Reopened P3 observation differs from the controller result')
        return result
    finally:
        try:
            manager.close()
        finally:
            # PrivateManager owns each transport. A separately spawned input
            # group can also contain a virtual Wayland keyboard child.
            stop_owned(keyboards,groups=True)


def main(phase):
    with private_directory(prefix='vela-p3-private-', controller=True) as temp:
        root=Path(temp)
        runtime=root/'runtime'
        runtime.mkdir(mode=0o700)
        directory=root/'evidence'
        directory.mkdir()
        layout=Layout(directory)
        layout.home.mkdir(parents=True)
        layout.helper.parent.mkdir(parents=True,exist_ok=True)
        prepare_tools(layout,BUILD)
        desktop.prepare_scene(layout,{'uid':os.getuid(),'gid':os.getgid()}, target='vela', phase=phase)
        env={'HOME':str(layout.home),'XDG_RUNTIME_DIR':str(runtime),'XDG_STATE_HOME':str(layout.home/'.local/state'),
            'XDG_CONFIG_HOME':str(layout.home/'.config'),'XDG_CACHE_HOME':str(layout.home/'.cache'),
            'XDG_DATA_HOME':str(layout.home/'.local/share'),'PIPEWIRE_REMOTE':str(root/'no-pipewire'),
            'DBUS_SYSTEM_BUS_ADDRESS':'unix:path='+str(root/'no-system-bus')}
        audit=os.environ.get('VELA_P3_DEFER_AUDIT')!='1'
        try:
            with Session(size='1920x1080@60',env=env,startup=shlex.quote(str(Path(BUILD)/'shell/vela-shell'))) as session:
                time.sleep(2)
                result=check(session.client_env,'vela',directory,phase,session=session,audit=audit)
            complete(directory,'vela',phase,result,audit)
        finally:
            save_evidence(directory,'vela')

def vela_private(phase):
    # D-Bus-activated services can inherit test stdout after the controller
    # exits. Own their process group and log file as well as the compositor.
    with private_directory(controller=True, prefix='vela-p3-bus-') as temporary:
        path=Path(temporary)/'session.log'
        # D-Bus activates services before the nested controller starts.
        # Give the bus and its descendants a disposable profile too.
        base = Path(temporary)
        env = {'PATH':'/usr/bin:/bin', 'LANG':'C.UTF-8', 'HOME':temporary,
               'VELA_BUILD':str(BUILD), 'PIPEWIRE_REMOTE':str(base/'no-pipewire'),
               'DBUS_SYSTEM_BUS_ADDRESS':'unix:path='+str(base/'no-system-bus')}
        for key in ('XDG_CONFIG_HOME','XDG_DATA_HOME','XDG_STATE_HOME','XDG_CACHE_HOME','XDG_RUNTIME_DIR'):
            (base/key).mkdir(mode=0o700)
            env[key] = str(base/key)
        for key in (*DRIVER_VARIABLES, 'VELA_P3_EVIDENCE', 'VELA_P3_DEFER_AUDIT', 'VELA_SELFTEST_SLICE',
                    'VELA_GPU_EXPECT_VENDOR', 'VELA_VULKAN_VALIDATION', 'VELA_TEST_TIME_SCALE', 'VELA_FUNCTIONAL_PROFILE'):
            if key in os.environ:
                env[key] = os.environ[key]
        with path.open('w') as log:
            process=subprocess.Popen(['dbus-run-session','--',sys.executable,str(Path(__file__).resolve()),'--vela-child',phase],
                env=env,stdout=log,stderr=subprocess.STDOUT,start_new_session=True)
            try:
                status=process.wait(timeout=850)
                print(path.read_text()[-8000:])
                if status == os.EX_IOERR:
                    raise SystemExit(status)
                if status:
                    raise RuntimeError('Private Vela P3 failed: '+str(status))
            finally:
                stop_owned([process],groups=True)


def activity_manager():
    # The standalone selftest does not inherit CTest's executable paths.
    directories = ['/usr/lib', '/usr/libexec']
    if multiarch := sysconfig.get_config_var('MULTIARCH'):
        directories.append(f'/usr/lib/{multiarch}/libexec')
    binary = shutil.which('kactivitymanagerd', path=os.pathsep.join(directories))
    if not binary:
        raise FileNotFoundError('kactivitymanagerd not found in ' + ', '.join(directories))
    return binary


def plasma(phase):
    with private_directory(prefix='vela-p3-kwin-', controller=True) as temporary:
        base=Path(temporary)
        runtime=base/'runtime'
        runtime.mkdir(mode=0o700)
        directory=base/'evidence'
        directory.mkdir()
        layout=Layout(directory)
        layout.home.mkdir(parents=True)
        layout.helper.parent.mkdir(parents=True)
        prepare_tools(layout,BUILD)
        desktop.prepare_scene(layout,{'uid':os.getuid(),'gid':os.getgid()})
        env={'PATH':'/usr/bin:/bin','LANG':'C.UTF-8','HOME':str(layout.home),'XDG_RUNTIME_DIR':str(runtime),
             'XDG_CONFIG_HOME':str(layout.home/'.config'),'XDG_DATA_HOME':str(layout.home/'.local/share'),
             'XDG_STATE_HOME':str(layout.home/'.local/state'),'XDG_CACHE_HOME':str(layout.home/'.cache'),
             'QT_QPA_PLATFORM':'wayland','XDG_CURRENT_DESKTOP':'KDE','XDG_SESSION_TYPE':'wayland','KDE_FULL_SESSION':'true','QT_FORCE_STDERR_LOGGING':'1','QT_LOGGING_TO_CONSOLE':'1','DBUS_SYSTEM_BUS_ADDRESS':'unix:path='+str(base/'no-system-bus'),
             'VELA_BUILD':str(BUILD),'VELA_P3_DEFER_AUDIT':os.environ.get('VELA_P3_DEFER_AUDIT','')}
        if 'VELA_SELFTEST_SLICE' in os.environ:
            env['VELA_SELFTEST_SLICE']=os.environ['VELA_SELFTEST_SLICE']
        if os.environ.get('VELA_P3_EVIDENCE'):
            env['VELA_RECORD_RENDERER'] = '1'
        env['VELA_KACTIVITYMANAGERD'] = os.environ.get('VELA_KACTIVITYMANAGERD') or activity_manager()
        # CTest can discover a Plasma installation outside /usr/bin.
        # The lab and standalone selftest supply their own fixed PATH.
        env['VELA_PLASMASHELL'] = os.environ.get('VELA_PLASMASHELL', 'plasmashell')
        env['VELA_KBUILDSYCOCA'] = os.environ.get('VELA_KBUILDSYCOCA', 'kbuildsycoca6')
        env['PIPEWIRE_REMOTE']=str(base/'no-pipewire')
        env.update({key: os.environ[key] for key in DRIVER_VARIABLES if key in os.environ})
        command=[os.environ.get('VELA_P3_DBUS_RUN','dbus-run-session'),'--',
            os.environ.get('VELA_P3_KWIN','kwin_wayland'),'--virtual','--width','1920','--height','1080',
            '--socket','wayland-private-p3','--no-lockscreen','--no-kactivities','--exit-with-session',
            shlex.join([sys.executable,str(Path(__file__).resolve()),'--plasma-child',str(directory),phase])]
        with (base/'kwin.log').open('w') as log:
            process=subprocess.Popen(command,env=env,start_new_session=True,stdout=log,stderr=subprocess.STDOUT)
            try:
                status=process.wait(timeout=850)
                print((base/'kwin.log').read_text()[-8000:])
                if status:
                    raise RuntimeError('Private KWin P3 failed: '+str(status))
                # The process we waited for is KWin. Require an independent
                # receipt from its session child after all cleanup succeeded.
                receipt=read_json(directory/'controller-complete.json')
                if (receipt.get('target')!='plasma' or receipt.get('phase')!=phase
                        or receipt.get('raw_audit') is not (env['VELA_P3_DEFER_AUDIT']!='1')):
                    raise RuntimeError('Private KWin controller did not complete the requested P3 phase')
            finally:
                try:
                    stop_owned([process],groups=True)
                finally:
                    save_evidence(directory,'plasma')


def plasma_child(directory,phase):
    env=dict(os.environ)
    private_socket(directory,'plasma',env)
    shell=activities=None
    audit=env.get('VELA_P3_DEFER_AUDIT')!='1'
    try:
        activities=subprocess.Popen([env['VELA_KACTIVITYMANAGERD']],env=env,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        time.sleep(1)
        subprocess.run([env.get('VELA_KBUILDSYCOCA','kbuildsycoca6'),'--noincremental'],env=env,check=True,timeout=30)
        with (Path(directory)/'plasmashell.log').open('wb') as errors:
            shell=subprocess.Popen([env.get('VELA_PLASMASHELL','plasmashell'),'--no-respawn'],env=env,stdout=errors,stderr=errors)
        time.sleep(5)
        if shell.poll() is not None:
            raise RuntimeError('Private plasmashell exited: '+(Path(directory)/'plasmashell.log').read_text()[-3000:])
        result=check(env,'plasma',Path(directory),phase,input_command=[tool('vela-bench-kwin-input-fixture')],audit=audit)
    finally:
        stop_owned([shell,activities])
    complete(directory,'plasma',phase,result,audit)


if __name__=='__main__':
    if sys.argv[1:2]==['--audit']:
        if len(sys.argv)!=5:
            sys.exit('Usage: desktop_integration.py --audit TARGET PHASE DIRECTORY')
        result=audit_private(sys.argv[4],sys.argv[2],sys.argv[3])
        print('P3_AUDITED '+json.dumps({'target':sys.argv[2],'phase':sys.argv[3],'actions':action_count(result),
                                        'method':result['method'],'physical_acceptance':False}))
        sys.exit(0)
    # The outer test owns private D-Bus groups; the nested Python controller
    # must unwind Session/manager cleanup when that group is terminated.
    def terminate(*_):
        signal.signal(signal.SIGTERM,signal.SIG_IGN)
        raise SystemExit(143)
    signal.signal(signal.SIGTERM,terminate)
    if os.getuid()==0:
        sys.exit(77)
    if len(sys.argv)==1:
        sys.argv.append('motion')
    if sys.argv[1]=='--vela-child':
        main(sys.argv[2])
    elif sys.argv[1]=='--plasma-child':
        plasma_child(sys.argv[2],sys.argv[3])
    elif sys.argv[1]=='--plasma':
        plasma(sys.argv[2])
    else:
        vela_private(sys.argv[1] if len(sys.argv)>1 else 'motion')
