# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""P3 complete coarse desktop actions, including paired observed load cases."""
import json
import os
from pathlib import Path
import select
import re
import subprocess
import time
from concurrent.futures import ThreadPoolExecutor

from . import BenchError, desktop_base, contention
from .archive import atomic_json,read_json,decode_json
from .calibration import Lines,stop_process
from .diagnostics import user_command,stop_instrument
from .desktop_pixels import DETECTOR, LEGACY_DETECTOR, evidence
from .measurements import PRODUCER_ACQUIRE_EVIDENCE, SPEC_V3 as P2_SPEC_V3, SPEC_V4 as P2_SPEC_V4
from .measurements import GPU_CLOCK_TOLERANCE_NS, producer_metrics
from .pixels import PNGRowCache
from .platform_workloads import scaling_actions
from .targets import DESKTOPS, measured

SCENE,LAUNCHED,DRAG_GRIP=desktop_base.SCENE,desktop_base.LAUNCHED,desktop_base.DRAG_GRIP
PEER=0x715002
changed=desktop_base.changed
marker=desktop_base.marker
validate_frames=desktop_base.validate_frames
# Keep the original raw action functions available for historical callers.
action_metrics=desktop_base.action_metrics
VERSION='p3-desktop-observation-v9'
PHASES=('responsiveness','motion','slow-apps')
SPEC_V3=dict(desktop_base.LEGACY_SPEC,version='p3-desktop-observation-v3',phases=list(PHASES),pixel_audit=LEGACY_DETECTOR,
          menu_changed_tiles_minimum=4,producer_static_pixels=True,scene_method='native-desktop-scene-v2',alt_tab='held-native-switcher-and-identified-focus-return',
          window_menu={'vela':'Alt+Space','plasma':'Alt+F3'},
          motion=['drag','resize','snap-left','snap-right','maximize','restore','workspace-out','workspace-back'],
          workspaces='two-workspace-fixture; preserve-default-effects; remove-only-owned-addition',
          loads=['explicit','implicit','cpu','gpu'],load_controls='fresh-launcher-and-window-drag-before-each-load',
          contention=dict(contention.SPEC,capture=True,controls='fresh-launcher-and-drag-without-load'),observed_stable_state='coarse-fingerprint-only; not-usable-or-animation-completion')
SPEC_V2=dict(SPEC_V3,version='p3-desktop-observation-v2')
SPEC_V4=dict(SPEC_V3,version='p3-desktop-observation-v4',base=desktop_base.SPEC_V4,timing='sampled-intervals-v1',
          pointer_timing='identified-window-geometry-from-button-press',restore_timing='from-restore-after-observed-maximize',
          motion=['drag','panel-open','panel-close',*SPEC_V3['motion'][1:]],
          panel_motion='native-launcher-focus-and-endpoint-grid-transients-v1',
          menu_response='open-and-close',paired_effects='loaded-minus-control-intervals',
          producer_acquire_evidence=PRODUCER_ACQUIRE_EVIDENCE,
          contention=dict(SPEC_V3['contention'],maximum_idle_ns=contention.MAX_IDLE_NS))
SPEC_V5 = dict(SPEC_V4, version='p3-desktop-observation-v5', pixel_audit=DETECTOR,
               workspaces='vela-disposable-pair-before-login-plasma-owned-id-v2')
SPEC_V6 = dict(SPEC_V5, version='p3-desktop-observation-v6', load_scene='launcher-focus-and-drag-on-one-scene-v1',
               panel_gaps='separate-pause-and-repeat-count')
SPEC_V7 = dict(SPEC_V6, version='p3-desktop-observation-v7', scene_method='native-desktop-scene-v3')
SPEC = dict(SPEC_V7, version=VERSION, base=desktop_base.SPEC, pointer=desktop_base.POINTER,
            pointer_timing='identified-window-geometry-from-first-move', load_windows='overall-and-each-action')
SPECS = {spec['version']: spec for spec in (
    desktop_base.LEGACY_SPEC, SPEC_V2, SPEC_V3, SPEC_V4, SPEC_V5, SPEC_V6, SPEC_V7, SPEC)}
LOAD_SCENE_VERSIONS = (SPEC_V6['version'], SPEC_V7['version'], VERSION)
WORKSPACE_VERSIONS = (SPEC_V5['version'], *LOAD_SCENE_VERSIONS)
INTERVAL_VERSIONS = (SPEC_V4['version'], *WORKSPACE_VERSIONS)
EXTENDED_VERSIONS = (SPEC_V2['version'], SPEC_V3['version'], *INTERVAL_VERSIONS)


# Every stdin command P3 sends to vela-bench-input --desktop. Its --help lists
# the commands it accepts; setup refuses an installed helper missing one.
INPUT_COMMANDS = ('pulse', 'launcher', 'escape', 'enter', 'search', 'close', 'desktop', 'snap-left', 'snap-right',
                  'maximize', 'restore', 'maximize-toggle', 'alt-tab-begin', 'alt-tab-end', 'window-menu',
                  'window-menu-plasma', 'workspace-next', 'workspace-previous', 'workspace-first-plasma',
                  'workspace-second-plasma', 'down', 'up', 'point')


def prepare_scene(layout, record, *, target=None, phase=None):
    """Prepare a fresh, disposable home with no active target processes."""
    desktop_base.prepare_scene(layout, record)
    if target != 'vela' or phase != 'motion':
        return
    # Older Vela releases address workspaces by index. Provide the pair
    # before login so the adapter never renames or closes an index that
    # might have been reused. Both disappear with this block's home.
    config = layout.home / '.config'
    folder = config / 'vela'
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    file = folder / 'desktop.conf'
    with file.open('xb') as f:
        f.write(b'desktop=\ndesktop=Vela benchmark fixture\n')
    for path in (config, folder, file):
        os.chown(path, record['uid'], record['gid'])


def capture_reader(detector=DETECTOR):
    """Cache only within a single audit with one fixed detector."""
    pixel_cache = {}
    row_cache = PNGRowCache()

    def read_pixels(path, raw, digest):
        if digest not in pixel_cache:
            pixel_cache[digest] = evidence(path, raw=raw, row_cache=row_cache, detector=detector)
        return pixel_cache[digest]

    return read_pixels


def integer(row,key):
    value=row.get(key)
    if type(value) is not int or value<0:
        raise BenchError('Invalid desktop source clock/identity: '+key)
    return value


def sources_audit(stream,identity,uid,*,method=VERSION):
    if type(uid) is not int or uid<=0 or not stream or stream[0].get('event')!='scene-ready':
        raise BenchError('Missing native scene identity/readiness')
    states=[]
    sequence=0
    previous=-1
    pid=None
    for index,row in enumerate(stream):
        if row.get('event')=='scene-ready':
            if row!={'event':'scene-ready','protocol':'wayland','width':640,'height':360} or index!=0:
                raise BenchError('Invalid scene readiness')
            continue
        stamp=integer(row,'monotonic_ns')
        if stamp<previous or row.get('id')!=identity:
            raise BenchError('Desktop scene source ordering/identity changed')
        previous=stamp
        if row.get('event') in ('move-request','resize-request'):
            if row.get('accepted') is not True:
                raise BenchError('Desktop system move/resize rejected')
            continue
        if row.get('event')!='scene-state' or row.get('method')!=SPECS[method]['scene_method'] or row.get('protocol')!='wayland' or row.get('uid')!=uid:
            raise BenchError('Desktop source backend/UID/method changed')
        if pid is None:
            pid=integer(row,'pid')
        sequence+=1
        if (row.get('sequence')!=sequence or integer(row,'pid')!=pid or not pid or row.get('scale')!=1
                or any(type(row.get(k)) is not bool for k in ('active','maximized'))
                or any(type(row.get(k)) is not int or not 240<=row[k]<=8192 for k in ('width','height'))):
            raise BenchError('Invalid desktop configure/focus source')
        states.append(row)
    if not states:
        raise BenchError('Missing native desktop states')
    return states


def state_at(states,stamp):
    valid=[s for s in states if s['monotonic_ns']<=stamp]
    if not valid:
        raise BenchError('No source state before desktop observation')
    return valid[-1]


def visual_timing(rows,receipts,minimum=12,*,method=VERSION,restore=False):
    if not receipts:
        raise BenchError('Missing desktop stimulus')
    if len([r for r in rows[2:] if r['begin_monotonic_ns']>=receipts[0].get('after_monotonic_ns',0)])<2:
        raise BenchError('Insufficient post-action desktop observations')
    previous=rows[1]['end_monotonic_ns']
    for index,row in enumerate(receipts):
        if type(row.get('action_id')) is not int or row['action_id']<=0 or index and row['action_id']!=receipts[index-1]['action_id']+1:
            raise BenchError('Desktop stimulus sequence changed')
        if row.get('event')!='injected' or not previous<=integer(row,'before_monotonic_ns')<=integer(row,'after_monotonic_ns'):
            raise BenchError('Desktop action interval/order changed')
        previous=row['after_monotonic_ns']
    if previous>rows[-1]['end_monotonic_ns'] and not (receipts[-1].get('command')=='up'
            and rows[-1]['end_monotonic_ns']<=receipts[-1]['before_monotonic_ns']<=previous<=rows[-1]['end_monotonic_ns']+5_000_000_000):
        raise BenchError('Desktop action not covered by capture')
    if changed(rows[0]['tiles'],rows[1]['tiles'])>8:
        raise BenchError('Desktop pre-action state unsettled')
    if method in INTERVAL_VERSIONS:
        # Restore has its own stimulus. The earlier maximization is setup.
        if restore and (len(receipts)!=2 or receipts[0]['after_monotonic_ns']>rows[6]['begin_monotonic_ns']
                        or rows[6]['end_monotonic_ns']>receipts[1]['before_monotonic_ns']):
            raise BenchError('Restore lacks a captured maximized baseline')
        samples=rows[5:] if restore else rows
        timing=desktop_base.grid_timing(samples,receipts[1] if restore else receipts[0],minimum)
        return dict(timing,scope='coarse-output-state-only',fine_grained_motion=False,optical_latency=False,
                    changed_tiles=[changed(samples[1]['tiles'],r['tiles']) for r in rows],
                    maximum_capture_gap_ms=max(b['end_monotonic_ns']-a['begin_monotonic_ns'] for a,b in zip(rows,rows[1:]))/1e6)
    # Historical v2/v3 action records bound only the first changed sample
    # from above, from the first command, even for compound actions.
    before=receipts[0]['before_monotonic_ns']
    post=[r for r in rows[2:] if r['begin_monotonic_ns']>=receipts[0]['after_monotonic_ns']]
    changed_rows=[r for r in post if changed(rows[1]['tiles'],r['tiles'])>=minimum]
    result={'scope':'coarse-output-state-only','fine_grained_motion':False,'optical_latency':False,
            'changed_tiles':[changed(rows[1]['tiles'],r['tiles']) for r in rows],
            'maximum_capture_gap_ms':max(b['end_monotonic_ns']-a['begin_monotonic_ns'] for a,b in zip(rows,rows[1:]))/1e6,
            'first_observed_response_lower_ms':0,'first_observed_response_upper_ms':None,
            'first_observed_stable_state_upper_ms':None}
    if changed_rows:
        result['first_observed_response_upper_ms']=(changed_rows[0]['end_monotonic_ns']-before)/1e6
    final=rows[-1]['tiles']
    stability_limit=min(8,minimum-1)
    for i,row in enumerate(post):
        if (changed_rows and row['begin_monotonic_ns']>=changed_rows[0]['begin_monotonic_ns']
                and len(post[i:])>=2 and all(changed(r['tiles'],final)<=stability_limit for r in post[i:])):
            result['first_observed_stable_state_upper_ms']=(row['end_monotonic_ns']-before)/1e6
            break
    return result


def panel_timing(rows, injection):
    """Measure repeated samples only between the response and stable suffix."""
    initial, final = rows[1], rows[-1]
    minimum, limit = SPEC['changed_tiles_minimum'], SPEC['stable_tiles_maximum']
    mask = desktop_base.changed_indices(initial['tiles'], final['tiles'])
    if len(mask) < minimum:
        raise BenchError('Launcher panel endpoints are indistinguishable')

    def distance(a, b):
        return len(mask & desktop_base.changed_indices(a['tiles'], b['tiles']))

    post = [r for r in rows[2:] if r['begin_monotonic_ns'] >= injection['after_monotonic_ns']]
    observations = [{'index':r['index'], 'from_initial':distance(initial, r), 'from_final':distance(final, r)}
                    for r in post]
    by_index = {sample['index']:sample for sample in observations}
    timing, transient = desktop_base.sampled_transition(
        post, injection, lambda r: by_index[r['index']]['from_initial'] >= minimum,
        lambda r: by_index[r['index']]['from_final'] <= limit)
    if transient is None:
        raise BenchError('Launcher panel lacks a stable response after input')
    repeated = longest = None
    if len(transient) >= 2:
        repeated = longest = start = 0
        # All samples in a repeated run must agree with each other. Small
        # differences between neighbours can otherwise hide a slow drift.
        for i in range(1, len(transient)):
            for j in range(i - 1, start - 1, -1):
                if distance(transient[i], transient[j]) > limit:
                    start = j + 1
                    break
            if start < i:
                repeated += 1
                longest = max(longest, transient[i]['end_monotonic_ns'] - transient[start]['begin_monotonic_ns'])
    timing.update(panel_transition={'endpoint_tile_count':len(mask), 'observations':observations,
                                    'transient_indices':[r['index'] for r in transient],
                                    'status':'sampled' if repeated is not None else 'insufficient-temporal-resolution'},
                  unchanged_adjacent_observations=repeated,
                  longest_observed_unchanged_interval_upper_ms=None if longest is None else longest / 1e6,
                  missed_refreshes=None)
    return timing


def check_motion_panel(opened, closed):
    first, second = opened['captures'], closed['captures']
    desktop_base.check_panel_pair(first, second, SPEC['changed_tiles_minimum'])
    scene = opened['source_streams']['scene']
    if (closed['source_streams']['scene'][:len(scene)] != scene
            or marker(first[1], SCENE) != marker(second[-1], SCENE)):
        raise BenchError('Launcher panel did not restore the same identified scene')


def check_load_scene(opened, closed, drag):
    """The control or load owns one native scene across all three actions."""
    check_motion_panel(opened, closed)
    scene = closed['source_streams']['scene']
    if (drag['source_streams']['scene'][:len(scene)] != scene
            or marker(closed['captures'][-1], SCENE) != marker(drag['captures'][1], SCENE)):
        raise BenchError('Launcher and drag do not share the same identified scene')


def check_workspace_pair(out, back):
    # One native scene stays alive throughout both shortcuts.
    scene = out['source_streams']['scene']
    if (back['source_streams']['scene'][:len(scene)] != scene
            or marker(out['captures'][1], SCENE) != marker(back['captures'][-1], SCENE)):
        raise BenchError('Workspace round trip did not restore the same identified scene')


def metrics(action,directory,target,profile,streams,uid,*,check_pixels=True,pixel_reader=None,method=VERSION):
    if check_pixels and pixel_reader is None:
        pixel_reader = capture_reader(SPECS[method]['pixel_audit'])
    options={'pixel_reader':pixel_reader,'rectangles':True} if check_pixels else {}
    rows=validate_frames(action['captures'],target,profile,directory,action['id'],**options)
    kind=action['kind']
    receipts=action['injections']
    commands=[r.get('command') for r in receipts]
    current=method in INTERVAL_VERSIONS
    menu=kind=='menu-open' or (current and kind=='menu-close')
    result=visual_timing(rows,receipts,SPEC['menu_changed_tiles_minimum'] if menu else SPEC['changed_tiles_minimum'],
                         method=method,restore=kind=='restore')
    state=sources_audit(streams['scene'],SCENE,uid,method=method)
    if any(s['monotonic_ns']>rows[-1]['end_monotonic_ns']+5_000_000_000 for s in state):
        raise BenchError('Desktop source clock outside captured work')
    final_state=state_at(state,rows[-1]['end_monotonic_ns'])
    rect=rows[-1]['rectangles'].get(str(SCENE))
    if kind in ('launcher-open','menu-open','alt-tab'):
        expected={'launcher-open':['launcher'],'menu-open':[measured(target).window_menu],
                  'alt-tab':['alt-tab-begin','alt-tab-end']}[kind]
        if commands!=expected or result['first_observed_response_upper_ms'] is None:
            raise BenchError('Native UI did not visibly respond to its declared action')
        if kind=='launcher-open' and (any(changed(rows[1]['tiles'],r['tiles'])<12 for r in rows[-2:])
                or changed(rows[-2]['tiles'],rows[-1]['tiles'])>8):
            raise BenchError('Native launcher did not remain visibly open')
        if kind=='alt-tab':
            # A change after releasing Alt can be the focus switch alone.
            if current and not any(receipts[0]['after_monotonic_ns']<=r['begin_monotonic_ns']
                       and r['end_monotonic_ns']<=receipts[1]['before_monotonic_ns']
                       and changed(rows[1]['tiles'],r['tiles'])>=SPEC['changed_tiles_minimum'] for r in rows[2:]):
                raise BenchError('Alt+Tab switcher did not visibly respond while Alt was held')
            peer=sources_audit(streams['peer'],PEER,uid,method=method)
            if current:
                marker(rows[1],PEER)
                if state[0]['pid']==peer[0]['pid']:
                    raise BenchError('Alt+Tab requires two independent scene processes')
            if (state_at(state,rows[1]['end_monotonic_ns'])['active'] is not False
                    or state_at(peer,rows[1]['end_monotonic_ns'])['active'] is not True
                    or not final_state['active'] or state_at(peer,rows[-1]['end_monotonic_ns'])['active']):
                raise BenchError('Alt+Tab did not exchange identified native focus')
            marker(rows[-1],SCENE)
        elif kind=='menu-open':
            marker(rows[1],SCENE)
            if not state_at(state,rows[1]['end_monotonic_ns'])['active'] or final_state['active']:
                raise BenchError('Native window menu did not take scene focus')
            if current and any(changed(rows[1]['tiles'],r['tiles'])<SPEC['menu_changed_tiles_minimum'] for r in rows[-2:]):
                raise BenchError('Native window menu did not remain visibly open')
    elif kind in ('launcher-close','menu-close'):
        if commands!=['escape'] or changed(rows[-2]['tiles'],rows[-1]['tiles'])>8 or not final_state['active']:
            raise BenchError('Native panel/menu did not close and return focus')
        if current and (result['first_observed_response_upper_ms'] is None
                        or kind=='menu-close' and state_at(state,rows[1]['end_monotonic_ns'])['active']):
            raise BenchError('Native panel/menu was not visibly closed by Escape')
        marker(rows[-1],SCENE)
    elif kind in ('drag','resize'):
        if (len(commands)!=12 or commands[1]!='down' or commands[-1]!='up'
                or any(not isinstance(c,str) or not re.fullmatch(r'point [0-9]{1,5} [0-9]{1,5}',c) or any(int(v)>65535 for v in c.split()[1:])
                       for c in [commands[0],*commands[2:-1]])):
            raise BenchError('Desktop pointer workload changed')
        requests=[r for r in streams['scene'] if r.get('event')==('move-request' if kind=='drag' else 'resize-request')
                  and receipts[1]['before_monotonic_ns']<=r['monotonic_ns']<=rows[-1]['end_monotonic_ns']]
        if len(requests)!=1:
            raise BenchError('Missing accepted native move/resize request')
        positions=[r['rectangles'].get(str(SCENE)) for r in rows[2:]]
        start=rows[1]['rectangles'].get(str(SCENE))
        if not start or any(p is None for p in positions):
            raise BenchError('Moving/resizing scene is not fully identified')
        path=pointer_path(start,profile,kind)
        if commands!=[path[0],'down',*path[1:],'up']:
            raise BenchError('Desktop pointer trace differs from fixed physical path')
        selected=[p[:2] if kind=='drag' else p[2:] for p in positions]
        initial=start[:2] if kind=='drag' else start[2:]
        distance=sum((a-b)**2 for a,b in zip(selected[-1],initial))**.5
        if distance<80 or (method != VERSION and len({tuple(p) for p in selected})<3):
            raise BenchError('Insufficient observed native movement/resize')
        if kind=='resize' and any(abs(a-b)>2 for a,b in zip(rect[2:],[final_state['width'],final_state['height']])):
            raise BenchError('Resized pixels differ from native geometry')
        result.update(distance_pixels=distance,observed_geometry=positions,missed_refreshes=None)
        if current:
            def geometry(row):
                rect=row['rectangles'].get(str(SCENE))
                if not rect:
                    raise BenchError('Missing identified window geometry')
                return rect[:2] if kind=='drag' else rect[2:]
            if method == VERSION:
                if requests[0]['monotonic_ns'] > receipts[2]['before_monotonic_ns']:
                    raise BenchError('Native move/resize request arrived after the first pointer movement')
                result.update(desktop_base.timed_movement(rows, receipts, geometry))
            else:
                desktop_base.check_pointer_clock(rows,receipts)
                result.update(desktop_base.movement_timing(rows,receipts[1],geometry))
        else:
            pauses=[]
            run_start=0
            for i in range(1,len(selected)):
                if selected[i]!=selected[i-1]:
                    run_start=i
                elif i>run_start:
                    pauses.append(rows[i+2]['end_monotonic_ns']-rows[run_start+2]['begin_monotonic_ns'])
            result.update(unchanged_adjacent_observations=sum(a==b for a,b in zip(selected,selected[1:])),
                          longest_observed_unchanged_interval_upper_ms=max(pauses,default=0)/1e6)
    elif kind in ('snap-left','snap-right','maximize','restore'):
        expected=scaling_actions(target,{'maximize':'maximized','restore':'restored'}.get(kind,kind))
        if commands!=expected or not rect or any(abs(a-b)>2 for a,b in zip(rect[2:],[final_state['width'],final_state['height']])):
            raise BenchError('Window transition action/pixel/source geometry changed')
        if current:
            initial=rows[1]['rectangles'].get(str(SCENE))
            if (not initial or initial[2:]!=SPEC['scene_size'] or state_at(state,rows[1]['end_monotonic_ns'])['maximized']
                    or (kind!='restore' and initial==rect) or result['first_observed_response_upper_ms'] is None):
                raise BenchError('No verified transition from the original visible window')
        width=profile['mode']['width']
        if kind.startswith('snap-'):
            if not .35<=rect[2]/width<=.65 or final_state['maximized']:
                raise BenchError('Window did not tile to half output')
            if (kind=='snap-left' and rect[0]+rect[2]/2>=width/2 or kind=='snap-right' and rect[0]+rect[2]/2<=width/2):
                raise BenchError('Window snapped on wrong side')
        elif kind=='maximize':
            if not final_state['maximized'] or rect[2]<.9*width or rect[3]<.6*profile['mode']['height']:
                raise BenchError('Window did not maximize')
        elif (final_state['maximized'] or rect[2:]!=[640,360] or not any(s['maximized'] and receipts[0]['before_monotonic_ns']<=s['monotonic_ns']<=receipts[1]['before_monotonic_ns'] for s in state)):
            raise BenchError('Window did not maximize before restoring original size')
        if current and kind=='restore':
            maximized=rows[6]['rectangles'].get(str(SCENE))
            setup=state_at(state,rows[6]['end_monotonic_ns'])
            if (not maximized or not setup['maximized'] or maximized[2]<.9*width
                    or maximized[3]<.6*profile['mode']['height']
                    or any(abs(a-b)>2 for a,b in zip(maximized[2:],[setup['width'],setup['height']]))):
                raise BenchError('Restore lacks an identified maximized window before the second stimulus')
        result['final_geometry']=rect
    elif kind in ('workspace-out','workspace-back'):
        expected=measured(target).workspace_out if kind=='workspace-out' else measured(target).workspace_back
        if commands!=[expected]:
            raise BenchError('Workspace shortcut changed')
        workspace=action['workspace_after']
        workspace_audit(workspace, target, uid, require_identity=method in WORKSPACE_VERSIONS)
        stamp=int(workspace['begin_monotonic_ns'])
        if not rows[-1]['end_monotonic_ns']<=stamp<=rows[-1]['end_monotonic_ns']+10_000_000_000:
            raise BenchError('Workspace receipt outside action interval')
        if workspace.get('uid')!=uid or workspace.get('target')!=target or workspace.get('count',0)<2 or workspace.get('current_index')!=(1 if kind=='workspace-out' else 0):
            raise BenchError('Workspace state did not acknowledge native switching')
        if method in WORKSPACE_VERSIONS:
            state_at(state, rows[0]['begin_monotonic_ns'])
            visible, hidden = (rows[:2], rows[-2:]) if kind == 'workspace-out' else (rows[-2:], rows[:2])
            if marker(visible[0], SCENE) != marker(visible[1], SCENE):
                raise BenchError('Workspace scene marker moved at the visible endpoint')
            if any(m['frame'] == SCENE for row in hidden for m in row['markers']):
                raise BenchError('Workspace scene visible on the second desktop')
        elif kind=='workspace-out':
            marker(rows[1],SCENE)
            if any(m['frame']==SCENE for m in rows[-1]['markers']):
                raise BenchError('Workspace switch did not hide scene')
        else:
            marker(rows[-1],SCENE)
    else:
        raise BenchError('Unknown extended desktop action')
    panel_motion = current and action['id'] in ('panel-open','panel-close')
    if panel_motion or (method in LOAD_SCENE_VERSIONS and kind in ('launcher-open', 'launcher-close')):
        opening = kind == 'launcher-open'
        baseline = rows[1]['end_monotonic_ns']
        if (state_at(state, baseline)['active'] != opening or final_state['active'] == opening
                or any(s['active'] != opening for s in state
                       if baseline < s['monotonic_ns'] < receipts[0]['before_monotonic_ns'])):
            raise BenchError('Launcher panel did not exchange native focus after input')
        if panel_motion:
            result.update(panel_timing(rows, receipts[0]))
    return result


class Controller:
    def __init__(self,host,record,directory,target,layout,profile,health,progress,result,*,on_instrument=None):
        self.host,self.record,self.directory,self.target,self.layout,self.profile=host,record,directory,target,layout,profile
        self.health,self.progress,self.result=health,progress,result
        self.on_instrument=on_instrument
        self.processes={}
        self.lines={}
        self.streams={}
        self.keyboard=None
        self.input_lines=None
        self.sysfs=None
        self.active_injections=None
        self.errors=(directory/f'{target}-desktop-v4.stderr').open('wb')
    def collect(self):
        for role,lines in self.lines.items():
            while lines.pending or select.select([lines.process.stdout],[],[],0)[0]:
                if lines.process.poll() is not None:
                    raise BenchError('Desktop scene exited during observation')
                row=lines.next(time.monotonic()+2)
                if 'monotonic_ns' in row:
                    stamp = row['monotonic_ns']
                    if isinstance(stamp, str) and re.fullmatch(r'[0-9]{1,20}', stamp):
                        row['monotonic_ns'] = int(stamp)
                    integer(row, 'monotonic_ns')
                if len(lines.records)>4096:
                    raise BenchError('Desktop source stream exceeds limit')
            self.streams[role]=lines.records
    def start(self,peer=False):
        role='peer' if peer else 'scene'
        unit='observation' if peer else 'scene'
        if role in self.processes:
            self.stop(role)
        process=self.host.spawn(user_command(self.record,self.layout,unit,[str(self.layout.helper.parent/'vela-bench-scene'),'--peer' if peer else '--observe'],runtime_seconds=180),self.errors)
        self.processes[role]=process
        self.lines[role]=Lines(process)
        ready=self.lines[role].next(time.monotonic()+10)
        if ready!={'event':'scene-ready','protocol':'wayland','width':640,'height':360}:
            raise BenchError('Native desktop scene readiness failed')
        time.sleep(.6)
        self.collect()
    def stop(self,role):
        errors=desktop_base.cleanup_steps(('Scene stream',self.collect))
        process=self.processes.pop(role,None)
        self.lines.pop(role,None)
        unit='observation' if role=='peer' else 'scene'
        errors.extend(desktop_base.cleanup_steps(('Scene unit',lambda: stop_instrument(self.host,self.record,self.layout,unit)),
                                           ('Scene process',lambda: stop_process(process))))
        if errors:
            raise BenchError('; '.join(errors))
    def input(self):
        self.keyboard=self.host.spawn([str(self.layout.helper.parent/'vela-bench-input'),'--desktop'],self.errors)
        self.input_lines = desktop_base.DesktopInput(self.keyboard)
        self.sysfs=desktop_base.input_device(self.input_lines.next(time.monotonic()+5))
        if self.on_instrument is not None:
            self.on_instrument(self.sysfs)
        time.sleep(.5)
    def pulse(self, command, *, cancelled=None):
        return self.input_lines.pulse(command, self.record, self.health, self.active_injections, cancelled=cancelled)
    def workspace(self, operation='state', owned_id=None):
        if operation != 'state' and not measured(self.target).owns_workspace:
            raise BenchError(DESKTOPS[self.target].title + ' workspace access is read-only')
        args = [str(self.layout.helper.parent/'vela-bench-desktop'), '--workspace', self.target, operation]
        if operation == 'remove':
            if not isinstance(owned_id, str) or not re.fullmatch(r'[0-9A-Za-z{}-]{1,64}', owned_id):
                raise BenchError('Workspace removal requires the created desktop ID')
            args.append(owned_id)
        elif operation not in ('state', 'create') or owned_id is not None:
            raise BenchError('Invalid workspace operation')
        # Let the 25 s helper unit finish its own rollback before the caller times out.
        command = user_command(self.record, self.layout, 'display', args)
        return decode_json(self.host.run(command, timeout=10 if operation == 'state' else 30).stdout)
    def capture(self,name,kind,callback):
        if self.progress:
            self.progress(name)
        command=user_command(self.record,self.layout,'capture',['/usr/bin/python3','-I',str(self.layout.helper),'_capture',self.target,self.profile['primary']],runtime_seconds=60)
        process=None
        rows=[]
        injections=[]
        action={'id':name,'kind':kind,'captures':rows,'injections':injections}
        self.result['actions'].append(action)
        with (self.directory/f'{self.target}-desktop-{name}.stderr').open('wb') as errors:
            self.active_injections=injections
            try:
                process=self.host.spawn(command,errors)
                lines=Lines(process,max_record_bytes=desktop_base.MAX_CAPTURE_RECORD_BYTES)
                def receive(index):
                    self.health()
                    row=lines.next(time.monotonic()+30)
                    validate_frames([row],self.target,self.profile,self.directory,name,partial=True,offset=index,
                                    previous_end=rows[-1]['end_monotonic_ns'] if rows else -1,allow_inline_png=True)
                    if not isinstance(row.get('rectangles'),dict):
                        raise BenchError('Capture lacks declared native scene geometry')
                    rows.append(row)
                    self.collect()
                desktop_base.capture_samples(receive, rows, callback, kind in ('drag', 'resize'))
                if process.wait(timeout=5):
                    raise BenchError('Desktop capture process failed')
                self.collect()
                if kind.startswith('workspace-'):
                    action['workspace_after']=self.workspace()
                action['source_streams']={role:list(rows) for role,rows in self.streams.items()}
                action['metrics']=metrics(action,self.directory,self.target,self.profile,action['source_streams'],self.record['uid'],check_pixels=False)
                return action
            except BaseException as exc:
                action['source_streams']={role:list(rows) for role,rows in self.streams.items()}
                action['error']=desktop_base.observation_error(exc)
                raise
            finally:
                self.active_injections=None
                desktop_base.finish_capture(action,lambda: stop_process(process),
                                      lambda: stop_instrument(self.host,self.record,self.layout,'capture'))
    def simple(self,name,kind,commands):
        def inject(index,rows):
            if index==1:
                for command in commands:
                    self.pulse(command)
        return self.capture(name,kind,inject)
    def pointer(self,name,kind):
        def move(rows):
            rect=rows[1]['rectangles'].get(str(SCENE))
            if not rect:
                raise BenchError('No identified scene before system move/resize')
            return desktop_base.pointer_motion(self.pulse, pointer_path(rect, self.profile, kind))
        return self.capture(name,kind,move)
    def point(self,x,y):return self.pulse(f"point {round(x*65535/(self.profile['mode']['width']-1))} {round(y*65535/(self.profile['mode']['height']-1))}")
    def close(self):
        errors=[]
        try:
            try:
                self.collect()
            except desktop_base.STOP_ERRORS as exc:
                errors.append(str(exc))
            self.result['source_streams']=self.streams
            for role in list(self.processes):
                try:
                    self.stop(role)
                except desktop_base.STOP_ERRORS as exc:
                    errors.append(str(exc))
        finally:
            desktop_base.quit_keyboard(self.keyboard)
            errors.extend(desktop_base.cleanup_steps(('Keyboard stop',lambda: stop_process(self.keyboard))))
            if self.sysfs:
                deadline=time.monotonic()+2
                while Path(self.sysfs).exists() and time.monotonic()<deadline:
                    time.sleep(.05)
                self.result['uinput_cleanup']='passed' if not Path(self.sysfs).exists() else 'failed'
            self.errors.close()
        if errors:
            raise BenchError('; '.join(errors))


def ui_actions(c,prefix=''):
    opened=c.simple(prefix+'launcher','launcher-open',['launcher'])
    closed=c.simple(prefix+'launcher-close','launcher-close',['escape'])
    drag=c.pointer(prefix+'drag','drag')
    check_load_scene(opened,closed,drag)


def same_workspaces(a, b):
    return (a.get('stable_ids') == b.get('stable_ids')
            and all(a[key] == b[key] for key in ('count', 'ids', 'names')))


def check_fixture(initial, prepared, *, require_identity=True):
    # Archived observations predating stable_ids retain their original audit.
    # A live run must have a creation receipt, even for an identically named pair.
    if require_identity or 'stable_ids' in initial or 'stable_ids' in prepared:
        if ('stable_ids' not in initial or initial['stable_ids'] != prepared.get('stable_ids')
                or 'created_id' in initial or (initial['count'] > 1 and 'created_id' in prepared)):
            raise BenchError('Workspace identity evidence changed')
        if initial['count'] == 1 and (not measured(initial['target']).owns_workspace or not initial['stable_ids']
                or prepared['count'] != 2 or prepared.get('created_id') != prepared['ids'][1]):
            raise BenchError('Missing workspace creation receipt')
    if require_identity and not measured(initial['target']).owns_workspace and (
            initial['count'] != 2 or initial['names'][1] != 'Vela benchmark fixture'):
        raise BenchError(DESKTOPS[initial['target']].title + ' did not load the disposable workspace pair')
    if initial['count'] == 1:
        expected = (prepared['count'] == 2 and prepared['ids'][:1] == initial['ids']
                    and prepared['names'] == initial['names'] + ['Vela benchmark fixture'])
    else:
        expected = same_workspaces(initial, prepared)
    if not expected or initial['current_index'] != 0 or prepared['current_index'] != 0:
        raise BenchError('Workspace fixture does not match the initial desktop')


def restore_workspaces(c, target, initial, prepared):
    def read_state(*args):
        state = c.workspace(*args)
        workspace_audit(state, target, c.record['uid'])
        return state
    expected = prepared or initial
    state = read_state()
    if not same_workspaces(state, expected):
        raise BenchError('Workspace topology changed before cleanup, nothing removed')
    if state['current_index'] != 0:
        c.pulse(measured(target).workspace_back)
        deadline = time.monotonic() + 2
        while state['current_index'] != 0 and time.monotonic() < deadline:
            time.sleep(.1)
            state = read_state()
    if state['current_index'] != 0 or not same_workspaces(state, expected):
        raise BenchError('Workspace one not restored or topology changed, nothing removed')
    if initial['count'] == 1 and prepared is not None:
        if not measured(target).owns_workspace:
            raise BenchError(DESKTOPS[target].title + ' workspace access is read-only')
        state = read_state('remove', prepared['created_id'])
    if state['current_index'] != 0 or not same_workspaces(state, initial):
        raise BenchError('Workspace state did not restore to initial topology')
    return state


def workspace_actions(c, target, result):
    initial = c.workspace()
    result['workspace_initial'] = initial
    workspace_audit(initial, target, c.record['uid'])
    if initial['current_index'] != 0:
        raise BenchError('Fresh desktop did not start on workspace one')
    if not measured(target).owns_workspace and initial['count'] < 2:
        raise BenchError(DESKTOPS[target].title + ' motion requires two preconfigured workspaces')
    prepared = None
    failed = False
    try:
        reported = c.workspace('create') if initial['count'] == 1 else c.workspace()
        result['workspace_prepared'] = reported
        workspace_audit(reported, target, c.record['uid'], prepared=True)
        check_fixture(initial, reported)
        # A failed or unacknowledged creation does not grant ownership.
        prepared = reported
        c.start()
        commands = (measured(target).workspace_out, measured(target).workspace_back)
        for kind, command in zip(('workspace-out', 'workspace-back'), commands):
            c.simple(kind, kind, [command])
    except BaseException:
        failed = True
        raise
    finally:
        try:
            result['workspace_restored'] = restore_workspaces(c, target, initial, prepared)
        except (*desktop_base.STOP_ERRORS, KeyError, TypeError) as exc:
            if not failed:
                raise BenchError('Workspace cleanup: ' + str(exc)) from exc
            result['failures'].append('Workspace cleanup: ' + str(exc))


def loaded(c,mode):
    label=mode+'-loaded-'
    prefix=c.directory/f'{c.target}-desktop-load-{mode}'
    cmd=([str(c.layout.helper.parent/'vela-bench-cpuload'),'--json','--until-stdin-eof'] if mode=='cpu' else
         [str(c.layout.helper.parent/'vela-slowgpu'),'--contention','--json','--until-stdin-eof'] if mode=='gpu' else
         [str(c.layout.helper.parent/'vela-slowgpu'),'150','--json','--until-stdin-eof','--desktop-load',*(['--implicit'] if mode=='implicit' else [])])
    process=None
    lines=None
    future=None
    failed=False
    start=len(c.result['actions'])
    with prefix.with_suffix('.stderr').open('wb') as errors,ThreadPoolExecutor(max_workers=1) as pool:
        try:
            process=c.host.spawn(user_command(c.record,c.layout,'producer',cmd,runtime_seconds=120),errors)
            lines=Lines(process)
            deadline=time.monotonic()+110
            if mode in ('cpu','gpu'):
                lines.next(deadline)
                while not contention.ready(lines.records,mode,c.record['uid']):
                    lines.next(deadline)
            else:
                while lines.next(deadline).get('event')!='producer-presented':
                    pass
            def drain():
                while lines.next(deadline).get('event')!=('producer-summary' if mode in ('explicit','implicit') else mode+'-load-summary'):
                    pass
            future=pool.submit(drain)
            # Keep the identified scene above the stable-colour producer; its
            # exposed border still submits/presents, without animating the UI detector.
            c.start()
            try:
                ui_actions(c,label)
            finally:
                process.stdin.close()
                process.stdin=None
            future.result(timeout=8)
            if process.wait(timeout=5):
                raise BenchError('Observed load helper failed')
            actions=c.result['actions'][start:]
            c.result['loads'][mode] = load_evidence(lines.records, mode, actions, c.record['uid'])
        except BaseException:
            failed=True
            raise
        finally:
            errors=desktop_base.cleanup_steps(('Producer unit',lambda: stop_instrument(c.host,c.record,c.layout,'producer')),
                                        ('Producer process',lambda: stop_process(process)))
            if future is not None and not future.done():
                # The producer may have been interrupted mid-stream. Let the
                # reader finish before persisting whatever it already received.
                try:
                    future.result(timeout=2)
                except desktop_base.STOP_ERRORS:
                    pass
            if lines:
                prefix.with_suffix('.jsonl').write_text(''.join(json.dumps(row)+'\n' for row in lines.records))
            if errors:
                if not failed:
                    raise BenchError('; '.join(errors))
                c.result['failures'].extend(errors)


def observed_load_metrics(rows, mode, window, uid, *, capture, method=VERSION):
    # V2 and v3 predate the post-flush acquire and progress checks.
    if mode in ('explicit', 'implicit'):
        if method in INTERVAL_VERSIONS:
            if not rows or rows[0].get('desktop_static') is not True:
                raise BenchError('Observed producer must keep exposed pixels static')
            if method == VERSION:
                return producer_metrics(rows, mode, window, uid=uid)
            return producer_metrics(rows, mode, window, uid=uid, method=P2_SPEC_V4['version'])
        return producer_metrics(rows, mode, window, uid=uid, method=P2_SPEC_V3['version'])
    return contention.metrics(rows, mode, window, uid, capture=capture, verify_progress=method in INTERVAL_VERSIONS,
                              interior=method == VERSION)


def _require_drag_work(rows, mode, injections):
    """Prove that some measured work fell inside the pointer movement."""
    start = injections[2]['after_monotonic_ns']
    end = injections[-2]['before_monotonic_ns']
    tolerance = 0 if mode == 'cpu' else GPU_CLOCK_TOLERANCE_NS

    def overlaps(begin, finish, work_ns):
        # A completion can be read late. Subtract all time the work could
        # have occupied outside the gesture, including the clock tolerance.
        outside = max(0, start - begin) + max(0, finish - end)
        return begin < end and start < finish and work_ns > outside + tolerance

    if mode in ('explicit', 'implicit'):
        for job in rows:
            if job['event'] != 'gpu-complete':
                continue
            duration = job['gpu_duration_ms'] * 1_000_000
            if overlaps(job['submitted_monotonic_ns'], job['observed_monotonic_ns'], duration):
                return
    else:
        # CPU workers have independent counters. A contention sample can
        # cover most of a drag, so requiring two interior reads is too strict.
        previous = {}
        counter = mode + '_time_ns'
        for sample in rows:
            if sample['event'] != mode + '-load-sample':
                continue
            worker = sample.get('worker')
            before = previous.get(worker)
            if before and overlaps(before['monotonic_ns'], contention.sample_end(sample), sample[counter] - before[counter]):
                return
            previous[worker] = sample
    device = 'CPU' if mode == 'cpu' else 'GPU'
    raise BenchError(f'No verified {device} work during pointer movement')


def load_evidence(rows, mode, actions, uid, *, method=VERSION):
    """Verify each measured action separately so idle gaps cannot mask an underload."""
    def sample(first, last):
        window = [first['captures'][0]['begin_monotonic_ns'], last['captures'][-1]['end_monotonic_ns']]
        metric = observed_load_metrics(rows, mode, window, uid, capture=method != SPEC_V2['version'], method=method)
        return {'window_monotonic_ns': window, 'metrics': metric}

    evidence = sample(actions[0], actions[-1])
    if method == VERSION:
        evidence['actions'] = {}
        for action in actions:
            try:
                observation = sample(action, action)
                if action['kind'] == 'drag':
                    _require_drag_work(rows, mode, action['injections'])
            except BenchError as exc:
                raise BenchError(f"{action['id']}: {exc}") from exc
            if mode in ('explicit', 'implicit'):
                # Submission and feedback totals describe the full producer
                # lifetime. Only the duration distribution is window-specific.
                observation['metrics'] = {'gpu_duration_ms': observation['metrics']['gpu_duration_ms']}
            evidence['actions'][action['id']] = observation
    return evidence


def run_observation(host,record,directory,target,layout,profile,phase,health,progress=None,*,on_instrument=None):
    result={'schema':1,'method':VERSION,'spec':SPEC,'phase':phase,'status':'failed','failures':[],
            'actions':[],'loads':{},'source_streams':{},'uid':record['uid'],'uinput_cleanup':'failed','family_complete':False}
    c=None
    try:
        if phase not in PHASES:
            raise BenchError('Unknown P3 phase')
        if phase in ('responsiveness','motion'):
            base=desktop_base.run_observation(host,record,directory,target,layout,profile,phase,health,progress,
                                        on_instrument=on_instrument)
            atomic_json(directory/f'{target}-desktop-base.json',base)
            result['base']=base
            if base['status']!='passed':
                raise BenchError('P3 base actions failed: '+'; '.join(base['failures']))
        c=Controller(host,record,directory,target,layout,profile,health,progress,result,on_instrument=on_instrument)
        c.input()
        c.start()
        if phase=='responsiveness':
            c.start(peer=True)
            c.capture('alt-tab','alt-tab',lambda i,rows:c.pulse('alt-tab-begin') if i==1 else c.pulse('alt-tab-end') if i==5 else None)
            c.stop('peer')
            time.sleep(.4)
            opened=c.simple('window-menu','menu-open',[measured(target).window_menu])
            closed=c.simple('window-menu-close','menu-close',['escape'])
            desktop_base.check_panel_pair(opened['captures'],closed['captures'],SPEC['menu_changed_tiles_minimum'])
        elif phase=='motion':
            opened=c.simple('panel-open','launcher-open',['launcher'])
            closed=c.simple('panel-close','launcher-close',['escape'])
            check_motion_panel(opened,closed)
            c.pointer('window-resize','resize')
            for kind in ('snap-left','snap-right','maximize','restore'):
                c.start()
                commands=scaling_actions(target,{'maximize':'maximized','restore':'restored'}.get(kind,kind))
                if kind=='restore':
                    c.capture(kind,kind,lambda i,rows:c.pulse(commands[0]) if i==1 else c.pulse(commands[1]) if i==6 else None)
                else:
                    c.simple(kind,kind,commands)
            workspace_actions(c,target,result)
            check_workspace_pair(*result['actions'][-2:])
        else:
            for mode in SPEC['loads']:
                c.start()
                ui_actions(c,mode+'-control-')
                c.start()
                loaded(c,mode)
        if phase=='slow-apps':
            result['paired_effects']=paired_effects(result['actions'])
        desktop_base.check_input_sequence(result['actions'])
        result['status']='passed'
    except (BenchError,OSError,ValueError,KeyError,TypeError,TimeoutError,subprocess.TimeoutExpired) as exc:
        result['failures'].append(desktop_base.observation_error(exc))
    finally:
        if c:
            try:
                c.close()
            except desktop_base.STOP_ERRORS as exc:
                result['failures'].append('Desktop cleanup: '+str(exc))
                result['status']='failed'
        if result['uinput_cleanup']!='passed':
            result['status']='failed'
            result['failures'].append('Desktop input cleanup not verified')
        atomic_json(directory/f'{target}-desktop.json',result)
    return result


def audit_observation(directory,target,profile,phase):
    directory=Path(directory)
    saved=read_json(directory/f'{target}-desktop.json')
    method=saved.get('method')
    spec=SPECS.get(method)
    if (spec is None or saved.get('spec')!=spec or saved.get('status')!='passed' or saved.get('failures')!=[]
            or saved.get('phase')!=phase or phase not in PHASES or saved.get('uinput_cleanup')!='passed' or saved.get('family_complete') is not False):
        raise BenchError('P3 observation incomplete or fixed specification changed')
    if method == desktop_base.LEGACY_SPEC['version']:
        return desktop_base.audit_observation(directory, target, profile, phase, saved=saved,
                                              intervals=False, pixel_reader=capture_reader(LEGACY_DETECTOR))
    uid=saved['uid']
    if type(uid) is not int or uid<=0:
        raise BenchError('Invalid desktop benchmark UID')
    expected=([('alt-tab','alt-tab'),('window-menu','menu-open'),('window-menu-close','menu-close')] if phase=='responsiveness' else
              [('window-resize','resize'),*[(s,s) for s in ('snap-left','snap-right','maximize','restore','workspace-out','workspace-back')]] if phase=='motion' else
              [(mode+'-'+condition+'-'+name,kind) for mode in SPEC['loads'] for condition in ('control','loaded') for name,kind in (('launcher','launcher-open'),('launcher-close','launcher-close'),('drag','drag'))])
    if phase=='motion' and method in INTERVAL_VERSIONS:
        expected[:0]=[('panel-open','launcher-open'),('panel-close','launcher-close')]
    if [(a.get('id'),a.get('kind')) for a in saved['actions']]!=expected:
        raise BenchError('P3 extended action matrix incomplete')
    read_pixels = capture_reader(spec['pixel_audit'])
    previous=-1
    for action in saved['actions']:
        if action['captures'][0]['begin_monotonic_ns']<previous:
            raise BenchError('P3 action order changed')
        if action.get('metrics')!=metrics(action,directory,target,profile,action['source_streams'],uid,
                                          pixel_reader=read_pixels,method=method):
            raise BenchError('P3 metrics differ from raw pixels/sources')
        previous=action['captures'][-1]['end_monotonic_ns']
    if method in INTERVAL_VERSIONS:
        desktop_base.check_input_sequence(saved['actions'])
    if phase in ('responsiveness','motion'):
        # Audit the original method from a separate immutable source file.
        basefile=directory/f'{target}-desktop-base.json'
        base=read_json(basefile)
        if saved.get('base')!=base:
            raise BenchError('P3 base evidence changed')
        desktop_base.audit_observation(directory,target,profile,phase,saved=base,uid=uid,pixel_reader=read_pixels,
                                 intervals=method in INTERVAL_VERSIONS, scheduled=method == VERSION)
        if base['actions'][-1]['captures'][-1]['end_monotonic_ns']>saved['actions'][0]['captures'][0]['begin_monotonic_ns']:
            raise BenchError('P3 base/extension clocks overlap')
    if phase=='motion':
        before,prepared,after=(saved.get(k,{}) for k in ('workspace_initial','workspace_prepared','workspace_restored'))
        for value in (before,prepared,after):
            workspace_audit(value, target, uid, prepared=value is prepared,
                            require_identity=method in WORKSPACE_VERSIONS)
        check_fixture(before, prepared, require_identity=method in WORKSPACE_VERSIONS)
        if not int(before['begin_monotonic_ns'])<=int(prepared['begin_monotonic_ns'])<=saved['actions'][-2]['captures'][0]['begin_monotonic_ns']<=int(after['begin_monotonic_ns']):
            raise BenchError('Workspace fixture clocks changed')
        if after['current_index']!=0 or not same_workspaces(before,after):
            raise BenchError('Workspace fixture restoration failed')
        if method in INTERVAL_VERSIONS:
            check_motion_panel(*saved['actions'][:2])
            restore,out,back=saved['actions'][-3:]
            if (restore['captures'][-1]['end_monotonic_ns']>int(before['begin_monotonic_ns'])
                    or int(out['workspace_after']['begin_monotonic_ns'])>back['captures'][0]['begin_monotonic_ns']
                    or int(back['workspace_after']['begin_monotonic_ns'])>int(after['begin_monotonic_ns'])
                    or any(not same_workspaces(action['workspace_after'],prepared) for action in (out,back))):
                raise BenchError('Workspace changes do not belong to the observed fixture')
            if method in WORKSPACE_VERSIONS:
                check_workspace_pair(out, back)
    groups = []
    if phase == 'responsiveness':
        groups = [saved['actions'][1:3]]
    elif phase == 'slow-apps':
        groups = [saved['actions'][i:i+3] for i in range(0, len(saved['actions']), 3)]
    for group in groups:
        opened, closed = group[:2]
        if phase=='slow-apps' and method in LOAD_SCENE_VERSIONS:
            check_load_scene(*group)
        elif method in INTERVAL_VERSIONS:
            minimum=SPEC['menu_changed_tiles_minimum'] if opened['kind']=='menu-open' else SPEC['changed_tiles_minimum']
            desktop_base.check_panel_pair(opened['captures'],closed['captures'],minimum)
        elif changed(opened['captures'][1]['tiles'],closed['captures'][-1]['tiles'])>8:
            raise BenchError('Native menu/launcher did not return to baseline')
    if phase=='slow-apps':
        if saved.get('paired_effects')!=paired_effects(saved['actions'],method=method):
            raise BenchError('Paired observed load effects changed')
        if set(saved['loads'])!=set(SPEC['loads']):
            raise BenchError('Observed load matrix incomplete')
        gpu_identity=None
        for mode in SPEC['loads']:
            actions=[a for a in saved['actions'] if a['id'].startswith(mode+'-loaded-')]
            rows=[decode_json(line) for line in (directory/f'{target}-desktop-load-{mode}.jsonl').read_text().splitlines()]
            if mode in ('explicit','implicit') and (not rows or rows[0].get('uid')!=uid or rows[0].get('desktop_static') is not True):
                raise BenchError('Observed producer UID differs')
            evidence = load_evidence(rows, mode, actions, uid, method=method)
            if saved['loads'][mode] != evidence:
                raise BenchError('Observed load differs from source evidence')
            if mode!='cpu':
                value = evidence['metrics']
                identity=value['device'] if mode in ('explicit','implicit') else value['source']
                keys=('vendor_id','device_id','drm_major','drm_minor')
                if gpu_identity and any(identity[k]!=gpu_identity[k] for k in keys):
                    raise BenchError('Observed load GPU identity changed')
                gpu_identity=identity
    return saved


def workspace_audit(value, target, uid, *, prepared=False, require_identity=True):
    if (value.get('schema')!=1 or value.get('event')!='workspace-state' or value.get('target')!=target or value.get('uid')!=uid
            or type(value.get('count')) is not int or not 1<=value['count']<=32
            or type(value.get('current_index')) is not int or not 0<=value['current_index']<value['count']
            or any(not isinstance(value.get(k),list) or len(value[k])!=value['count'] or any(not isinstance(v,str) for v in value[k]) for k in ('ids','names'))
            or len(set(value['ids']))!=value['count'] or not str(value.get('begin_monotonic_ns','')).isdigit()):
        raise BenchError('Invalid workspace source identity/topology')
    if require_identity and 'stable_ids' not in value:
        raise BenchError('Workspace adapter lacks identity evidence')
    if 'stable_ids' in value:
        stable = value['stable_ids']
        if stable is True:
            valid = all(re.fullmatch(measured(target).workspace_id, item) for item in value['ids'])
        else:
            valid = (stable is False and measured(target).indexed_workspaces
                     and all(item == str(index) for index, item in enumerate(value['ids'])))
        if not valid:
            raise BenchError('Invalid workspace ID provenance')
    if 'created_id' in value and (not prepared or not measured(target).owns_workspace or value.get('stable_ids') is not True
            or value['count'] != 2 or value['created_id'] != value['ids'][1]):
        raise BenchError('Invalid workspace creation receipt')


def paired_effects(actions, *, method=VERSION):
    """Keep uncertainty in the difference between two sampled intervals."""
    if method not in INTERVAL_VERSIONS:
        return historical_paired_effects(actions)
    pairs={}
    by_id={a['id']:a['metrics'] for a in actions}
    for mode in SPEC['loads']:
        result={}
        for name in ('launcher','launcher-close','drag'):
            control,loaded=[by_id[f'{mode}-{condition}-{name}'] for condition in ('control','loaded')]
            effect={}
            for interval in ('response','stable_state'):
                key=f'first_observed_{interval}'
                a,b=[None if m[key+'_upper_ms'] is None else [m[key+'_lower_ms'],m[key+'_upper_ms']]
                     for m in (control,loaded)]
                effect[key+'_ms']={'control':a,'loaded':b,
                                   'loaded_minus_control_bounds':None if a is None or b is None else [b[0]-a[1],b[1]-a[0]]}
            gap='maximum_capture_gap_ms'
            effect[gap]={'control':control[gap],'loaded':loaded[gap],'loaded_minus_control':loaded[gap]-control[gap]}
            if name=='drag':
                key='longest_observed_unchanged_interval_upper_ms'
                effect[key]={'control':control[key],'loaded':loaded[key]}
            result[name]=effect
        pairs[mode]=result
    return pairs


def historical_paired_effects(actions):
    pairs={}
    for mode in SPEC['loads']:
        result={}
        for name in ('launcher','launcher-close','drag'):
            pair=[next(a for a in actions if a['id']==mode+'-'+condition+'-'+name)['metrics'] for condition in ('control','loaded')]
            keys=('first_observed_response_upper_ms','first_observed_stable_state_upper_ms','maximum_capture_gap_ms')
            if name=='drag':
                keys+=('longest_observed_unchanged_interval_upper_ms',)
            result[name]={k:{'control':pair[0][k],'loaded':pair[1][k],
                            'loaded_minus_control':pair[1][k]-pair[0][k] if all(p[k] is not None for p in pair) else None} for k in keys}
        pairs[mode]=result
    return pairs


def pointer_path(rect,profile,kind):
    x,y,w,h=rect
    ow,oh=profile['mode']['width'],profile['mode']['height']
    if kind=='resize':
        dx=dy=min(120,ow-x-w-4,oh-y-h-4)
        if dx<80:
            raise BenchError('Insufficient physical space for resize workload')
        px,py=x+w-16,y+h-16
    else:
        room,dx,dy=max(((x,-1,0),(ow-x-w,1,0),(y,0,-1),(oh-y-h,0,1)))
        distance=min(162,room-2)
        if distance<80:
            raise BenchError('Insufficient physical space for drag workload')
        dx*=distance
        dy*=distance
        px,py=x+16+DRAG_GRIP[0],y+16+DRAG_GRIP[1]
    return [f'point {round((px+dx*i/9)*65535/(ow-1))} {round((py+dy*i/9)*65535/(oh-1))}' for i in range(10)]
