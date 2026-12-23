#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Private KWin controller for scaling, D-Bus window interactions and resource fixtures."""
import argparse
import json
from importlib import import_module
import os
from pathlib import Path
import select
import shlex
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests/functional"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from harness import stop_process_group
from private_runtime import private_directory
import private_renderer


def shortcut_bus():
    from gi.repository import Gio
    return Gio.bus_get_sync(Gio.BusType.SESSION,None)


def shortcut(bus,method,parameters=None):
    return bus.call_sync('org.kde.kglobalaccel','/component/kwin',
        'org.kde.kglobalaccel.Component',method,parameters,None,0,5000,None)


def invoke(bus,name):
    from gi.repository import GLib
    shortcut(bus,'invokeShortcut',GLib.Variant('(s)',(name,)))


def keyboard():
    bus=shortcut_bus()
    print(json.dumps({'event':'uinput-ready','method':'linux-uinput-fixed-desktop-v1',
        'clock':'CLOCK_MONOTONIC','sysfs':'/sys/devices/virtual/input/input999999999'}),flush=True)
    for index,line in enumerate(sys.stdin,1):
        command=line.strip()
        began=time.monotonic_ns()
        if command=='quit':
            break
        invoke(bus,{'snap-left':'Window Quick Tile Left','snap-right':'Window Quick Tile Right',
                    'maximize-toggle':'Window Maximize'}[command])
        print(json.dumps({'event':'injected','action_id':index,'before_monotonic_ns':began,
                          'after_monotonic_ns':time.monotonic_ns()}),flush=True)


def scaling_input(adapter):
    """Translate normalized parking to the P3 fixture's logical coordinate system."""
    from p4_fixture import kwin_parking
    from vela_bench.conditions import normalized_outputs
    from vela_bench.input_isolation import PARK_COMMAND
    with subprocess.Popen([str(adapter.parent / 'vela-bench-kwin-input-fixture')],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as device:
        print(device.stdout.readline().strip(), flush=True)
        for index, line in enumerate(sys.stdin, 1):
            command = line.strip()
            scale = None
            if command == PARK_COMMAND:
                outputs = normalized_outputs(subprocess.check_output([str(adapter), '--outputs'],
                                                                      text=True, timeout=4), 'plasma')
                output, = (item for item in outputs if item['enabled'])
                mode = next(m for m in output['modes'] if m['id'] == output['current_mode_id'])
                if (mode['width'], mode['height']) != (1920, 1080) or output['x'] or output['y']:
                    raise RuntimeError('KWin fixture requires the private 1920x1080 output at the origin')
                scale = output['scale']
                command = kwin_parking(scale)
            device.stdin.write(command + '\n')
            device.stdin.flush()
            receipt = json.loads(device.stdout.readline())
            if receipt.get('event') != 'injected' or receipt.get('action_id') != index:
                raise RuntimeError('Missing KWin input receipt')
            receipt['fixture_command'] = command
            if scale is not None:
                receipt['fixture_scale'] = scale
            print(json.dumps(receipt), flush=True)


def resource_check(adapter, directory, profile, env, renderer):
    from private_resources import run_resources
    from vela_bench.calibration import stop_process
    shell = activities = None
    log_path = directory / 'plasmashell.log'
    try:
        with log_path.open('wb') as log:
            activities = subprocess.Popen([env['VELA_KACTIVITYMANAGERD']], env=env, stdout=log,
                                          stderr=subprocess.STDOUT)
            time.sleep(1)
            subprocess.run(['kbuildsycoca6', '--noincremental'], env=env, check=True, timeout=30,
                           stdout=log, stderr=subprocess.STDOUT)
            shell = subprocess.Popen(['plasmashell', '--no-respawn'], env=env, stdout=log, stderr=subprocess.STDOUT)
            summary = run_resources('plasma', profile, env, adapter.parent, directory,
                                    [sys.executable, str(Path(__file__).resolve()), '--keyboard'], renderer=renderer)
    finally:
        stop_process(shell)
        stop_process(activities)
    summary['default_shortcuts_verified'] = True
    print('PLASMA_SCALING_EVIDENCE ' + json.dumps(summary), flush=True)


def child(adapter, directory, mode):
    from types import SimpleNamespace
    from vela_bench.calibration import Lines,stop_process
    from vela_bench.conditions import normalized_outputs,desired_profile
    from p4_fixture import run_fixture
    env=dict(os.environ)
    def native(*args):
        return subprocess.run([str(adapter),*args],env=env,capture_output=True,text=True,check=True,timeout=20)
    bus=shortcut_bus()
    infos={row[0]:row for row in shortcut(bus,'allShortcutInfos').unpack()[0]}
    # Both effective and default sequences must match an untouched KWin profile.
    keys={'Window Maximize':0x11000016,'Window Quick Tile Top':0x11000013,
          'Window Quick Tile Left':0x11000012,'Window Quick Tile Right':0x11000014}
    for name,code in keys.items():
        assert infos[name][-2:]==([code],[code]),infos[name]
    initial=normalized_outputs(native('--outputs').stdout,'plasma')
    current=next(m for m in initial[0]['modes'] if m['id']==initial[0]['current_mode_id'])
    profile=desired_profile(initial,initial[0]['name'],{k:current[k] for k in ('width','height','refresh_mhz')})
    # Virtual outputs have no controllable hardware VRR policy. Preserve their
    # reported policy; this fixture qualifies actions/capture, not hardware.
    profile['outputs'][0]['vrr']=initial[0]['vrr']
    repeated=[profile['outputs'][0],dict(profile['outputs'][0],enabled=False)]
    rejected=subprocess.run([str(adapter),'--apply',json.dumps(repeated)],env=env,capture_output=True,text=True,timeout=20)
    assert rejected.returncode and 'duplicate' in rejected.stderr.lower(),rejected
    assert normalized_outputs(native('--outputs').stdout,'plasma')==initial,'duplicate request changed output topology'
    if mode == 'contention':
        from contention_integration import motion_only
        print('PLASMA_SCALING_EVIDENCE '+json.dumps(motion_only(env,'plasma',directory,adapter.parent)),flush=True)
        return
    if mode == 'interactions':
        from interaction_integration import run_condition
        result=run_condition(env,'plasma',profile,directory,adapter.parent/'vela-pattern',
                             [sys.executable,str(Path(__file__).resolve()),'--keyboard'])
        result['default_shortcuts_verified']=True
        print('PLASMA_SCALING_EVIDENCE '+json.dumps(result),flush=True)
        return
    renderer = private_renderer.kwin(env, directory / 'runtime') if env.get('VELA_P4_EVIDENCE') else None
    if mode == 'resources':
        return resource_check(adapter, directory, profile, env, renderer)
    # Reproduce the original stimulus: Meta+Up is top tiling, not maximize.
    process=subprocess.Popen([str(adapter.parent/'vela-pattern'),'--benchmark','401','301'],
        env=env,stdout=subprocess.PIPE,stderr=subprocess.PIPE,bufsize=0)
    try:
        lines=Lines(process)
        meta=lines.next(time.monotonic()+8)
        time.sleep(.6)
        invoke(bus,'Window Quick Tile Top')
        time.sleep(.7)
        while lines.pending or select.select([process.stdout],[],[],.15)[0]:
            meta=lines.next(time.monotonic()+3)
        assert meta['maximized'] is False and meta['buffer_height']<.65*profile['mode']['height'],meta
        original_failure_reproduced=True
    finally:
        stop_process(process)
    class Host:
        def spawn(self,command,errors):
            if command[0].endswith('vela-bench-input'):
                argv=[sys.executable,str(Path(__file__).resolve()),'--scaling-input',str(adapter)]
            else:
                at=next(i for i,v in enumerate(command) if Path(v).name in ('vela-pattern','vela-bench-corpus-qt','vela-bench-corpus-gtk','vela-bench-corpus-web'))
                argv=[str(adapter.parent/Path(command[at]).name),*command[at+1:]]
            return subprocess.Popen(argv,env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=errors,bufsize=0)
        def run(self,command,**options):
            if '--property=ActiveState' in command:
                return SimpleNamespace(stdout='inactive\n',returncode=0)
            if '_capture' in command:
                return native('--capture',profile['primary'],'1')
            if '--outputs' in command:
                return native('--outputs')
            if '--apply' in command:
                return native('--apply',command[command.index('--apply')+1])
            return SimpleNamespace(stdout='',returncode=0)
    result = run_fixture(Host(), 'plasma', profile, mode, adapter.parent, env, directory, renderer=renderer)
    result.update(default_shortcuts_verified=True, wrong_top_tile_action_reproduced=original_failure_reproduced,
                  offline_pixel_audit=True)
    print('PLASMA_SCALING_EVIDENCE ' + json.dumps(result), flush=True)


def main(adapter, mode='pattern'):
    corpus_mode = mode in ('corpus', 'full')
    if mode == 'resources' and not os.environ.get('VELA_SELFTEST_SLICE'):
        raise RuntimeError('Run the resource fixture through the unprivileged selftest supervisor')
    if mode == 'contention' and (os.getuid()==0 or not any(Path('/dev/dri').glob('renderD*'))):
        print('SKIP: private contention needs an unprivileged user and render node')
        return 77
    try:
        import_module("gi")
    except ImportError:
        print('SKIP: private KWin shortcut check needs PyGObject')
        return 77
    if os.getuid()==0:
        raise RuntimeError('Run the private KWin check unprivileged')
    with private_directory(prefix='vela-plasma-scaling-', controller=True) as temporary:
        base=Path(temporary)
        runtime=base/'runtime'
        runtime.mkdir(mode=0o700)
        home=base/'home'
        home.mkdir(mode=0o700)
        env={'PATH':'/usr/bin:/bin','LANG':'C.UTF-8','HOME':str(home),'XDG_RUNTIME_DIR':str(runtime),
             'XDG_CONFIG_HOME':str(home/'config'),'XDG_DATA_HOME':str(home/'data'),
             'XDG_STATE_HOME':str(home/'state'),'XDG_CACHE_HOME':str(home/'cache'),
             **({'VELA_P4_EVIDENCE':os.environ['VELA_P4_EVIDENCE']} if os.environ.get('VELA_P4_EVIDENCE') else {}),
             'QT_QPA_PLATFORM':'wayland','DBUS_SYSTEM_BUS_ADDRESS':'unix:path='+str(base/'no-system-bus')}
        if mode == 'resources':
            from desktop_integration import activity_manager
            env.update(VELA_SELFTEST_SLICE=os.environ['VELA_SELFTEST_SLICE'],
                       VELA_KACTIVITYMANAGERD=os.environ.get('VELA_KACTIVITYMANAGERD') or activity_manager(),
                       XDG_CURRENT_DESKTOP='KDE', XDG_SESSION_TYPE='wayland', KDE_FULL_SESSION='true',
                       QT_FORCE_STDERR_LOGGING='1', QT_LOGGING_TO_CONSOLE='1', PIPEWIRE_REMOTE=str(base / 'no-pipewire'))
        command=['dbus-run-session','--','kwin_wayland','--virtual','--width','1920','--height','1080',
            *(['--xwayland'] if corpus_mode else []),'--socket',private_renderer.KWIN_SCALING_SOCKET,
            '--no-lockscreen','--no-kactivities','--exit-with-session',
            shlex.join([sys.executable, str(Path(__file__).resolve()), '--child',
                        str(Path(adapter).resolve()), str(base), mode])]
        # A portal may inherit stdout, survive KWin and flood the end of the
        # log when the private bus closes. Keep the whole diagnostic, including
        # the controller traceback, and stop the private group before reading it.
        log_path = base / 'kwin.log'
        with log_path.open('wb') as log:
            process = subprocess.Popen(command, env=env, start_new_session=True, stdout=log, stderr=subprocess.STDOUT)
        passed = False
        try:
            try:
                status = process.wait(timeout={'full': 550, 'corpus': 500, 'resources': 550, 'interactions': 65}.get(mode, 160))
                if status:
                    raise RuntimeError(f'Private KWin exited with {status} during {mode}')
            finally:
                stop_process_group(process)
            log = log_path.read_text(errors='replace')
            records=[line.removeprefix('PLASMA_SCALING_EVIDENCE ') for line in log.splitlines()
                     if line.startswith('PLASMA_SCALING_EVIDENCE ')]
            if len(records)!=1:
                raise RuntimeError(f'Missing or duplicate private KWin {mode} receipt')
            print(json.dumps(json.loads(records[0]),indent=2))
            passed = True
        finally:
            if not passed:
                for path in (log_path, base / 'plasmashell.log'):
                    if path.is_file():
                        print(f'--- {path.name} ---', file=sys.stderr, flush=True)
                        with path.open(errors='replace') as stream:
                            for line in stream:
                                sys.stderr.write(line)
                sys.stderr.flush()
    return 0


def cli(argv):
    if argv and argv[0] in ('--keyboard', '--scaling-input', '--child'):
        # These entry points can send shortcuts and configure outputs.
        # Refuse a direct invocation from the operator's login session.
        runtime = Path(argv[2]) / 'runtime' if argv[0] == '--child' else Path(os.environ.get('XDG_RUNTIME_DIR', ''))
        if not private_renderer.private_kwin_session(os.environ, runtime):
            raise RuntimeError('Expected the private KWin socket and session bus')
    if argv == ['--keyboard']:
        return keyboard()
    if argv[:1] == ['--scaling-input']:
        return scaling_input(Path(argv[1]))
    if argv[:1] == ['--child']:
        return child(Path(argv[1]), Path(argv[2]), argv[3])
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('adapter', type=Path)
    selection = parser.add_mutually_exclusive_group()
    for mode in ('full', 'corpus', 'resources', 'interactions', 'contention'):
        selection.add_argument('--' + mode, dest='mode', action='store_const', const=mode)
    parser.set_defaults(mode='pattern')
    args = parser.parse_args(argv)
    return main(args.adapter, args.mode)


if __name__ == '__main__':
    sys.exit(cli(sys.argv[1:]))
