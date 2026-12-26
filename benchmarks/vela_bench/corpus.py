# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fixed toolkit scaling fixtures; geometry audit and unresampled visual evidence."""
import base64
import copy
import hashlib
import re
import select
import time

from . import BenchError, native_pixels
from .archive import decode_json
from .calibration import Lines, stop_process
from .diagnostics import user_command, stop_instrument
from .pixels import png_rgb, png_bytes, image_bytes, save_capture
from .input_isolation import PARK_COMMAND
from .targets import measured

METHOD='toolkit-scaling-corpus-v1'
CONTENT='Vela toolkit corpus v1|DejaVu Sans|16px|480x320|Alpha,100%,Ready|Beta,125%,Local|Gamma,150%,Fixed|Delta,200%,Offline|0123456789 AaBb CcDd|markers:8,16'
CONTENT_HASH=hashlib.sha256(CONTENT.encode()).hexdigest()
CASES={'qt-wayland':'vela-bench-corpus-qt','gtk-wayland':'vela-bench-corpus-gtk',
       'browser-wayland':'vela-bench-corpus-web','qt-xwayland':'vela-bench-corpus-qt'}
SETTLE_MS = {"opened": 600, "action": 700, "quiet": 200}
AFTER_CONFIGURE_MS = 500
REASONS=('fixed-font-unavailable','x11-display-unavailable','x11-display-unreachable',
         'browser-rendering-overrides','browser-sandbox-user-namespace-unavailable')
SPEC={'method':METHOD,'cases':list(CASES),'content_sha256':CONTENT_HASH,'font':'DejaVu Sans',
      'font_px':16,'matrix':'five-scales-five-window-states-per-supported-case',
      'browser':'off-record-Qt-WebEngine-inline-local-HTML; sandbox-required',
      'xwayland_policy':'desktop-default; measured-root-to-output-mapping',
      'capture_resampled_by_suite':False,'text_quality_score':None,'geometry_tolerance_pixels':2}


def validate_inventory(inventory):
    if not isinstance(inventory,dict) or set(inventory)!=set(CASES):
        raise BenchError('Incomplete corpus inventory')
    for case,tool in CASES.items():
        item=inventory[case]
        if not isinstance(item,dict) or item.get('tool')!=tool:
            raise BenchError('Corpus tool identity changed')
        if item.get('status')=='unsupported':
            if item!={'tool':tool,'status':'unsupported','reason':'not-installed'}:
                raise BenchError('Invalid corpus availability')
            continue
        desc=item.get('description',{})
        if (not isinstance(desc,dict) or item.get('status')!='available' or not re.fullmatch('[0-9a-f]{64}',item.get('binary_sha256',''))
                or desc.get('schema')!=1 or desc.get('method')!=METHOD or desc.get('content_sha256')!=CONTENT_HASH
                or desc.get('font_requested')!='DejaVu Sans' or desc.get('font_size_px')!=16
                or desc.get('cases')!=[c for c,t in CASES.items() if t==tool] or desc.get('toolkit')!=('GTK' if case=='gtk-wayland' else 'Qt')
                or not isinstance(desc.get('toolkit_version'),str) or not desc['toolkit_version']):
            raise BenchError('Corpus descriptor differs from the fixed content/toolkit')
        if case=='browser-wayland' and any(not desc.get(k) for k in ('engine_version','chromium_version')):
            raise BenchError('Missing browser engine versions')
    return inventory


def describe_inventory(host,layout,setup):
    from .host import trusted,file_hash
    result={}
    descriptions={}
    for case,tool in CASES.items():
        path=layout.helper.parent/tool
        if str(path) not in setup['files']:
            result[case]={'tool':tool,'status':'unsupported','reason':'not-installed'}
            continue
        trusted(path)
        digest=file_hash(path)
        if digest!=setup['files'][str(path)]:
            raise BenchError('Corpus executable changed after setup')
        if tool not in descriptions:
            descriptions[tool]=decode_json(host.run([str(path),'--describe'],timeout=15).stdout)
        result[case]={'tool':tool,'status':'available','binary_sha256':digest,'description':descriptions[tool]}
    return validate_inventory(result)


def palette(case):
    family=list(CASES).index(case)
    colors=((208,32,208),(32,208,32),(32,64,224),(224,128,32))
    return [bytes((r+(-16 if i in (0,3) else 16)*family,
                   g+(-16 if i==1 else 16)*family,
                   b+(0 if i==0 else -16 if i==2 else 16)*family)) for i,(r,g,b) in enumerate(colors)]


def markers(rgb,width,case):
    centers=[]
    for corner, color in enumerate(palette(case)):
        points = native_pixels.color_points(rgb, width, color)
        if points is None:
            points=set()
            offset=0
            while True:
                offset=rgb.find(color,offset)
                if offset<0:
                    break
                if offset%3==0:
                    points.add(offset//3)
                offset+=3 if offset%3==0 else 1
                if len(points)>65536:
                    raise BenchError('Corpus marker exceeds bounded area')
        candidates=[]
        while points:
            pending=[points.pop()]
            component=[]
            while pending:
                p=pending.pop()
                component.append(p)
                for q in (p-width,p+width,*([p-1] if p%width else []),*([p+1] if p%width<width-1 else [])):
                    if q in points:
                        points.remove(q)
                        pending.append(q)
            xs=[p%width for p in component]
            ys=[p//width for p in component]
            left,right,top,bottom=min(xs),max(xs)+1,min(ys),max(ys)+1
            w,h=right-left,bottom-top
            if 3<=w<=128 and 3<=h<=128 and .75<=w/h<=1.33 and len(component)>=.8*w*h:
                candidates.append([(left+right)/2,(top+bottom)/2])
        if len(candidates)!=1:
            label=('top-left','top-right','bottom-left','bottom-right')[corner]
            raise BenchError(f'Expected one visible identified corpus marker per corner: {case}/{label}, found {len(candidates)}')
        centers.append(candidates[0])
    a,b,c,d=centers
    if (max(abs(a[1]-b[1]),abs(c[1]-d[1]),abs(a[0]-c[0]),abs(b[0]-d[0]))>2
            or b[0]<=a[0] or c[1]<=a[1]):
        raise BenchError('Corpus markers do not form one canvas')
    return centers


def source_audit(events,case,item,uid):
    if not events or len(events)>128:
        raise BenchError('Incomplete corpus configure stream')
    previous=-1
    pid=events[0].get('pid')
    for index,event in enumerate(events,1):
        if (any(event.get(k)!=v for k,v in item['description'].items())
                or event.get('event')!='corpus-state' or event.get('case')!=case
                or event.get('uid')!=uid or type(pid) is not int or pid<=0 or event.get('pid')!=pid
                or event.get('protocol')!=('x11' if case=='qt-xwayland' else 'wayland')
                or event.get('backend')!=('xcb' if case=='qt-xwayland' else 'wayland')
                or event.get('sequence')!=index or type(event.get('monotonic_ns')) is not int
                or event['monotonic_ns']<previous or type(event.get('maximized')) is not bool
                or any(type(event.get(k)) is not int or not 32<event[k]<=8192 for k in ('canvas_width','canvas_height'))
                or type(event.get('reported_scale')) not in (int,float) or not .5<=event['reported_scale']<=4):
            raise BenchError('Corpus source identity, backend, font or geometry changed')
        if (event.get('font_resolved') != SPEC['font'] or not re.fullmatch('[0-9a-f]{64}',event.get('font_sha256',''))
                or case != 'gtk-wayland' and event.get('font_actual_family') != SPEC['font']):
            raise BenchError('Corpus fixed font unavailable')
        if case == 'browser-wayland':
            dom = event.get('dom')
            if (event.get('sandbox') != 'enabled' or event.get('page_requests') != 'inline-local-only'
                    or not isinstance(dom, dict) or dom.get('ready') is not True
                    or [dom.get('width'), dom.get('height')] != [event['canvas_width'], event['canvas_height']]):
                raise BenchError('Browser local page is not ready in its sandbox')
            # CSSOM can serialize a single family name with quotes.
            font = SPEC['font']
            if dom.get('font') not in (font, f'"{font}"', f"'{font}'"):
                raise BenchError('Browser computed font differs from the fixed family')
        previous=event['monotonic_ns']
    return events[-1]


def physical_scale(meta,case,mode,scale):
    if case!='qt-xwayland':
        return scale,scale
    keys=('x11_width','x11_height','x11_root_width','x11_root_height')
    if any(type(meta.get(k)) is not int or not 0<meta[k]<=16384 for k in keys):
        raise BenchError('Missing X11 root/client mapping')
    return (meta['x11_width']/meta['canvas_width']*mode['width']/meta['x11_root_width'],
            meta['x11_height']/meta['canvas_height']*mode['height']/meta['x11_root_height'])


def image_metrics(path,meta,case,mode,scale,*,raw=None,row_cache=None):
    w,h,rgb=png_rgb(path,raw=raw,row_cache=row_cache)
    if [w,h]!=[mode['width'],mode['height']]:
        raise BenchError('Corpus capture is not physical output size')
    a,b,c,d=markers(rgb,w,case)
    cw,ch=meta['canvas_width'],meta['canvas_height']
    sx,sy=physical_scale(meta,case,mode,scale)
    observed_x=(b[0]-a[0])/(cw-32)
    observed_y=(c[1]-a[1])/(ch-32)
    error=max(abs((b[0]-a[0])-(cw-32)*sx),abs((c[1]-a[1])-(ch-32)*sy))
    bounds=[round(a[0]-16*observed_x),round(a[1]-16*observed_y),
            round(b[0]+16*observed_x),round(c[1]+16*observed_y)]
    left,top,right,bottom=bounds
    clip=[max(0,left),max(0,top),min(w,right),min(h,bottom)]
    x,y,x2,y2=clip
    if x2<=x or y2<=y:
        raise BenchError('Corpus canvas outside capture')
    crop=b''.join(rgb[(row*w+x)*3:(row*w+x2)*3] for row in range(y,y2))
    metrics={'marker_centers': [a,b,c,d],'expected_physical_scale':[sx,sy],
             'observed_physical_scale':[observed_x,observed_y],'span_error_pixels':error,
             'geometry_within_tolerance':error<=2,'canvas_bounds':bounds,'crop_bounds':clip,
             'offscreen_pixels':(right-left)*(bottom-top)-(x2-x)*(y2-y),
             'capture_resampled_by_suite':False,'text_quality_score':None}
    return metrics,(x2-x,y2-y,crop)


def _verified_image(path, digest):
    """Return the exact encoded bytes authenticated by the evidence digest."""
    raw = image_bytes(path)
    if hashlib.sha256(raw).hexdigest() != digest:
        raise BenchError('Corpus original/crop evidence changed')
    return raw


def row_metrics(row,directory,profile,target,item,uid,*,parking=PARK_COMMAND,row_cache=None,create_crop=False):
    """Derive both metrics and crop once. Only the live collector writes a crop."""
    from .platform_workloads import SCALES,STATES,scaling_geometry,scaling_transition
    from .conditions import compare_outputs
    case,scale,state=row['case'],row['scale'],row['state']
    if case not in CASES or type(scale) is not float or scale not in SCALES or state not in STATES:
        raise BenchError('Unknown corpus condition')
    stem=f'{target}-corpus-{case}-{round(scale*100)}-{state}'
    paths={}
    for key,suffix in (('image','.png'),('crop','-crop.png')):
        name=stem+suffix
        paths[key]=directory/name
        if row.get(key+'_file')!=name or paths[key].is_symlink():
            raise BenchError('Corpus original/crop evidence changed')
    meta=source_audit(row['source_events'],case,item,uid)
    if row.get('source')!=meta:
        raise BenchError('Corpus summary differs from source events')
    cap=row['capture']
    backend=measured(target).capture
    if (cap.get('event')!='capture' or cap.get('backend')!=backend or cap.get('index')!=0
            or [cap.get('width'),cap.get('height')]!=[profile['mode']['width'],profile['mode']['height']]
            or any(type(cap.get(k)) is not int for k in ('begin_monotonic_ns','end_monotonic_ns'))
            or not 0<=meta['monotonic_ns']<=cap['begin_monotonic_ns']<=cap['end_monotonic_ns']):
        raise BenchError('Corpus capture backend or clock mismatch')
    wanted=copy.deepcopy(profile['outputs'])
    for output in wanted:
        if output['enabled']:
            output['scale']=scale
    compare_outputs(row['outputs'],wanted)
    prior = scaling_transition(row, row['source_events'], target, parking)
    initial=row['initial_canvas']
    if initial!=[row['source_events'][0]['canvas_width'],row['source_events'][0]['canvas_height']]:
        raise BenchError('Corpus initial size differs from fresh client source')
    if (len(initial)!=2 or any(type(n) is not int or not 32<n<=8192 for n in initial)
            or state in ('opened','restored') and [meta['canvas_width'],meta['canvas_height']]!=initial
            or meta['maximized']!=(state=='maximized')):
        raise BenchError('Corpus window state not acknowledged')
    mode = profile['mode']
    if prior is not None:
        sx, sy = physical_scale(prior, case, mode, scale)
        scaling_geometry('maximized', mode, scale, (prior['canvas_width']*sx, prior['canvas_height']*sy))
    sx, sy = physical_scale(meta, case, mode, scale)
    scaling_geometry(state, mode, scale, (meta['canvas_width']*sx, meta['canvas_height']*sy))
    metrics,crop=image_metrics(paths['image'],meta,case,mode,scale,
                               raw=_verified_image(paths['image'], row.get('image_sha256')), row_cache=row_cache)
    if create_crop:
        encoded = png_bytes(*crop)
        save_capture(paths['crop'], encoded, crop=True)
        row['crop_sha256'] = hashlib.sha256(encoded).hexdigest()
    if png_rgb(paths['crop'], raw=_verified_image(paths['crop'], row.get('crop_sha256'))) != crop:
        raise BenchError('Corpus crop resampled or differs from original pixels')
    left, top, right, bottom = metrics['canvas_bounds']
    scaling_geometry(state, mode, scale, (right-left, bottom-top), (left, top))
    return metrics


def settle(process, source, step, *, receipt=None, maximized=None, restored_size=None):
    """Keep opening and window-management effects apart on both compositors."""
    time.sleep(SETTLE_MS[step] / 1000)
    deadline = time.monotonic() + 3
    while True:
        # A quiet pipe can still contain only the state *before* the shortcut.
        # XWayland may also repeat the maximized configure while restoring.
        last = source.records[-1]
        acknowledged = receipt is None or (
            int(last['monotonic_ns']) >= receipt['before_monotonic_ns']
            and last['maximized'] is maximized
            and (restored_size is None or [last['canvas_width'], last['canvas_height']] == restored_size))
        if acknowledged and not source.pending:
            # A late resize can start a fresh compositor animation. Keep the
            # normal cadence when the client responded during the fixed wait.
            age = max(0, time.monotonic_ns() - int(last['monotonic_ns'])) / 1e6
            quiet = max(SETTLE_MS["quiet"], AFTER_CONFIGURE_MS - age)
            if not select.select([process.stdout], [], [], quiet / 1000)[0]:
                return
        if time.monotonic() > deadline or len(source.records) >= 128:
            raise BenchError("Corpus configure stream did not settle")
        source.next(deadline)


def audit_settling(row, *, after_configure_ms=AFTER_CONFIGURE_MS):
    """A configure response can precede the end of the opening transition."""
    events = row["source_events"]
    previous = events[0]["monotonic_ns"]
    phase = "opened"
    for next_step in [*row["injections"], None]:
        when = (row["capture"]["begin_monotonic_ns"] if next_step is None
                else next_step["before_monotonic_ns"])
        if when - previous < (SETTLE_MS[phase] + SETTLE_MS["quiet"]) * 1_000_000:
            raise BenchError("Corpus window transitions overlap the fixed settling interval")
        if any(0 <= when - event["monotonic_ns"] < after_configure_ms * 1_000_000 for event in events):
            raise BenchError("Corpus configure stream changed within the quiet interval")
        if next_step is not None:
            previous = next_step["after_monotonic_ns"]
            phase = "action"


def run(host,record,directory,target,layout,profile,health,progress,result,keyboard,keys,errors):
    from .platform_workloads import SCALES,STATES,apply_outputs,scaling_actions
    inventory=validate_inventory(record['corpus_inventory'])
    result['corpus_inventory']=inventory
    result['corpus_uid']=record['uid']
    result['corpus_availability']={}
    for case in CASES:
        item=inventory[case]
        availability=result['corpus_availability']
        if item['status']=='unsupported':
            availability[case]={'status':'unsupported','reason':'not-installed'}
            continue
        availability[case]={'status':'failed'}
        unsupported=False
        for scale in SCALES:
            wanted=copy.deepcopy(profile['outputs'])
            for output in wanted:
                if output['enabled']:
                    output['scale']=scale
            health()
            outputs=apply_outputs(host,record,layout,target,wanted)
            record.get('before_input', health)()
            keyboard.stdin.write((PARK_COMMAND+'\n').encode())
            keyboard.stdin.flush()
            parked=keys.next(time.monotonic()+5)
            parked['command']=PARK_COMMAND
            for state in STATES:
                health()
                label=f'corpus-{case}-{round(scale*100)}-{state}'
                if progress:
                    progress(label)
                process=None
                try:
                    process=host.spawn(user_command(record,layout,'scene',[str(layout.helper.parent/item['tool']),'--case',case],runtime_seconds=60),errors)
                    source=Lines(process)
                    meta=source.next(time.monotonic()+15)
                    if meta.get('event')=='corpus-unsupported':
                        if (scale!=SCALES[0] or state!=STATES[0] or meta.get('schema')!=1 or meta.get('case')!=case
                                or meta.get('reason') not in REASONS or process.wait(timeout=3)!=77):
                            raise BenchError('Corpus capability failed after its first condition or without a valid receipt')
                        availability[case]={'status':'unsupported','reason':meta['reason'],'receipt':meta}
                        unsupported=True
                        break
                    initial=[meta.get('canvas_width'),meta.get('canvas_height')]
                    injections=[]
                    settle(process, source, "opened")
                    actions = scaling_actions(target,state)
                    for action in actions:
                        record.get('before_input', health)()
                        keyboard.stdin.write((action+'\n').encode())
                        keyboard.stdin.flush()
                        receipt=keys.next(time.monotonic()+5)
                        receipt['command']=action
                        injections.append(receipt)
                        expected = state if len(injections) == len(actions) else 'maximized'
                        settle(process, source, "action", receipt=receipt,
                               maximized=expected == 'maximized',
                               restored_size=initial if expected == 'restored' else None)
                    meta = source.records[-1]
                    for event in source.records:
                        event['monotonic_ns']=int(event['monotonic_ns'])
                    source_audit(source.records,case,item,record['uid'])
                    cap=decode_json(host.run(user_command(record,layout,'capture',['/usr/bin/python3','-I',str(layout.helper),
                        '_capture',target,profile['primary'],'--one'],runtime_seconds=25),timeout=30).stdout)
                    png=base64.b64decode(cap.pop('png_base64'),validate=True)
                    for key in ('begin_monotonic_ns','end_monotonic_ns'):
                        cap[key]=int(cap[key])
                    stem=f'{target}-{label}'
                    image=stem+'.png'
                    cropname=stem+'-crop.png'
                    save_capture(directory/image, png)
                    row={'case':case,'scale':scale,'state':state,'initial_canvas':initial,'outputs':outputs,
                         'source':meta,'source_events':source.records,'injections':injections,'pointer_parking':parked,'capture':cap,
                         'image_file':image,'image_sha256':hashlib.sha256(png).hexdigest(),'crop_file':cropname}
                    result['scenarios'][label]=row
                    audit_settling(row)
                    row['metrics']=row_metrics(row,directory,profile,target,item,record['uid'],create_crop=True)
                finally:
                    # Stop the owned systemd instrument cgroup before its waiting
                    # transport; browser descendants belong to that instrument.
                    try:
                        stop_instrument(host,record,layout,'scene')
                    finally:
                        stop_process(process)
            if unsupported:
                break
        if not unsupported:
            availability[case]={'status':'supported','cases':len(SCALES)*len(STATES)}


def audit(saved,directory,profile,target,*,parking=PARK_COMMAND,settling=False,after_configure_ms=AFTER_CONFIGURE_MS,
          row_cache=None):
    from .platform_workloads import SCALES,STATES
    inventory=validate_inventory(saved.get('corpus_inventory'))
    availability=saved.get('corpus_availability',{})
    uid=saved.get('corpus_uid')
    if type(uid) is not int or uid<=0 or set(availability)!=set(CASES):
        raise BenchError('Corpus availability/session UID missing')
    expected=[]
    previous=-1
    for case in CASES:
        item=inventory[case]
        status=availability[case]
        if status.get('status')=='unsupported':
            if item['status']=='unsupported':
                if status!={'status':'unsupported','reason':'not-installed'}:
                    raise BenchError('Unavailable corpus evidence changed')
            else:
                receipt=status.get('receipt',{})
                if (status.get('reason') not in REASONS or receipt!={'schema':1,'event':'corpus-unsupported','case':case,'reason':status['reason']}):
                    raise BenchError('Corpus unsupported receipt changed')
            continue
        if item['status']!='available' or status!={'status':'supported','cases':25}:
            raise BenchError('Corpus matrix not complete')
        for scale in SCALES:
            for state in STATES:
                name=f'corpus-{case}-{round(scale*100)}-{state}'
                expected.append(name)
                row=saved['scenarios'][name]
                if settling:
                    audit_settling(row, after_configure_ms=after_configure_ms)
                if [row.get('case'),row.get('scale'),row.get('state')]!=[case,scale,state] or row.get('metrics')!=row_metrics(row,directory,profile,target,item,uid,parking=parking,row_cache=row_cache):
                    raise BenchError('Corpus metrics differ from original evidence')
                if row['source_events'][0]['monotonic_ns']<previous:
                    raise BenchError('Corpus capture/source order changed')
                previous=row['capture']['end_monotonic_ns']
    return expected
