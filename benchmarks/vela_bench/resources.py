# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Linux process inventory, cgroup CPU counters and fixed local work."""
import errno
import hashlib
import math
import os
from pathlib import Path
import re
import resource
import time

from . import BenchError
from .targets import MEASURED, measured

HASH_CHUNKS = 16384
HASH_DATA = bytes(range(256))*4096
APPLICATION = {'method': 'qt-table-local-v1', 'rows': 512, 'steps': 48, 'timer_ms': 250,
               'minimum_step_ms': 200, 'font': 'DejaVu Sans', 'font_size_px': 16,
               'backend': 'wayland', 'capture_enabled': False,
               'evidence': 'visible selection, viewport paint and ordered table contents'}
SERVICE_SCOPE = 'populated-service-units-under-system.slice-v1'
PRIVATE_DESKTOP = {target: measured(target).private_components for target in MEASURED}


def application_metrics(events, uid, samples):
    """Reconstruct all table orders without trusting the application's totals."""
    if len(events) != APPLICATION['steps'] or not all(isinstance(row, dict) for row in events):
        raise BenchError('Incomplete local application progress')
    first = events[0]
    pid, font, version = first.get('pid'), first.get('font_sha256'), first.get('toolkit_version')
    if (type(pid) is not int or pid <= 0 or not isinstance(version, str) or not version
            or not isinstance(font, str) or not re.fullmatch('[0-9a-f]{64}', font)):
        raise BenchError('Invalid local application identity')
    count = APPLICATION['rows']
    records = [(i, f'Group {i % 8}', (73 * i + 19) % count) for i in range(count)]
    orders = {}
    previous_end = previous_paints = 0
    for i, row in enumerate(events):
        order = i % 4
        if order not in orders:
            ordered = sorted(records, key=lambda item: item[0 if order < 2 else 2], reverse=bool(order % 2))
            payload = ''.join(f'{key}\t{group}\t{value}\n' for key, group, value in ordered)
            orders[order] = ordered, hashlib.sha256(payload.encode()).hexdigest()
        ordered, digest = orders[order]
        selected = (i * 37 + 7) % (count - 40)
        expected = {'schema': 1, 'method': APPLICATION['method'], 'uid': uid, 'pid': pid,
                    'toolkit_version': version, 'font': APPLICATION['font'], 'font_size_px': 16,
                    'font_sha256': font, 'backend': 'wayland', 'sequence': i + 1, 'rows': count,
                    'selected_row': selected, 'selected_id': ordered[selected][0], 'content_sha256': digest,
                    'event': 'local-application-complete' if i + 1 == len(events) else 'local-application-progress'}
        if (any(type(row.get(key)) is not type(value) or row[key] != value for key, value in expected.items())
                or type(row.get('reported_scale')) not in (int, float) or row['reported_scale'] != 1
                or type(row.get('viewport_paints')) is not int or row['viewport_paints'] <= previous_paints):
            raise BenchError(f'Local application state or ordered contents changed at step {i + 1}')
        began, ended = row.get('begin_monotonic_ns'), row.get('end_monotonic_ns')
        if (type(began) is not int or type(ended) is not int or began < previous_end
                or ended - began < APPLICATION['minimum_step_ms'] * 1_000_000):
            raise BenchError('Local application progress timestamps are invalid')
        previous_end, previous_paints = ended, row['viewport_paints']
    observed = []
    for sample in samples:
        if sample['begin_monotonic_ns'] < first['begin_monotonic_ns'] or sample['end_monotonic_ns'] > previous_end:
            continue
        identities = [process['start_ticks'] for process in sample['processes']
                      if process['classification'] == 'benchmark-workload' and process['pid'] == pid]
        if len(identities) != 1:
            raise BenchError('Missing local application PID during a complete inventory interval')
        observed.append(identities[0])
    if len(set(observed)) != 1:
        raise BenchError('Local application PID not uniquely observed in the sampled workload cgroup')
    return {'method': APPLICATION['method'], 'toolkit_version': version, 'font_sha256': font,
            'rows': count, 'verified_steps': len(events), 'viewport_paints': previous_paints,
            'begin_monotonic_ns': first['begin_monotonic_ns'], 'end_monotonic_ns': previous_end,
            'pid': pid, 'start_ticks': observed[0], 'uid': uid}


def system_inventory(cgroup=Path('/sys/fs/cgroup')):
    """List live system services separately, without reading command lines or charging their costs."""
    pending = [cgroup / 'system.slice']
    units = {}
    began = time.monotonic_ns()
    while pending:
        directory = pending.pop()
        try:
            children = list(directory.iterdir())
        except FileNotFoundError:
            if directory == cgroup / 'system.slice':
                raise BenchError('Shared system service inventory unavailable')
            continue
        for path in children:
            if path.name.endswith('.slice'):
                pending.append(path)
            elif path.name.endswith('.service'):
                try:
                    flags = dict(line.split() for line in (path / 'cgroup.events').read_text().splitlines())
                except FileNotFoundError:
                    continue  # Exited between directory listing and event read.
                if flags.get('populated') not in ('0', '1'):
                    raise BenchError('Missing service cgroup population flag')
                if flags['populated'] == '1':
                    # Do not export service instance strings (paths, device IDs).
                    name = path.name.split('@')[0] + '@.service' if '@' in path.name else path.name
                    units[name] = units.get(name, 0) + 1
    return {'scope': SERVICE_SCOPE, 'attributed': False, 'units': units,
            'begin_monotonic_ns': began, 'end_monotonic_ns': time.monotonic_ns()}


def audit_system_inventory(inventory, before):
    if (not isinstance(inventory, dict) or inventory.get('scope') != SERVICE_SCOPE
            or inventory.get('attributed') is not False
            or any(type(inventory.get(key)) is not int for key in ('begin_monotonic_ns', 'end_monotonic_ns'))
            or not 0 <= inventory['begin_monotonic_ns'] <= inventory['end_monotonic_ns'] <= before
            or not isinstance(inventory.get('units'), dict)
            or any(not re.fullmatch(r'[A-Za-z0-9_:.+\\-]+@?\.service', name)
                   or type(count) is not int or count < 1 for name, count in inventory['units'].items())):
        raise BenchError('Invalid shared system service inventory')
    return inventory


def accounting_cgroup(uid, private_slice=None):
    if type(uid) is not int or uid <= 0:
        raise BenchError('Resource inventory requires a non-root UID')
    group = f'0::/user.slice/user-{uid}.slice'
    if private_slice is None:
        return group
    if not isinstance(private_slice, str) or not re.fullmatch(r'vela_selftest_[0-9a-f]{32}\.slice', private_slice):
        raise BenchError('Invalid private resource slice')
    return f'{group}/user@{uid}.service/{private_slice}'


def classification(membership, private_slice):
    if private_slice is not None:
        workload = re.search(r'/vela-selftest-[0-9a-f]{32}-measurement\.service(?:/|$)', membership)
    else:
        if membership.endswith(('/vela-benchmark-idle.scope', '/vela-benchmark-idle.service')):
            return 'benchmark-guard'
        workload = re.search(r'/vela-benchmark-(?:measurement|scene)\.service(?:/|$)', membership)
    return 'benchmark-workload' if workload else 'session'


def private_desktop(sample, target, controller_pid):
    """Identify the live compositor, shell and required helpers by executable and PID lifetime."""
    controller = [p for p in sample['processes']
                  if p.get('pid') == controller_pid and p['classification'] == 'session']
    if (type(controller_pid) is not int or controller_pid <= 0 or len(controller) != 1
            or controller[0].get('no_new_privileges') is not True
            or controller[0].get('executable') in PRIVATE_DESKTOP[target]):
        raise BenchError('Private resource controller missing or running without NoNewPrivileges')
    result = {}
    for executable in PRIVATE_DESKTOP[target]:
        matches = [p for p in sample['processes']
                   if p.get('executable') == executable and p['classification'] == 'session']
        if len(matches) != 1:
            raise BenchError(f'Expected one live {executable} in the private resource slice, found {len(matches)}')
        if matches[0].get('no_new_privileges') is not True:
            raise BenchError(f'Private {executable} requires NoNewPrivileges')
        result[executable] = {key: matches[0][key] for key in ('pid', 'start_ticks', 'cgroup', 'no_new_privileges')}
    return result


def hash_client():
    began = time.monotonic_ns()
    digest = None
    for _ in range(HASH_CHUNKS):
        digest = hashlib.sha256(HASH_DATA).hexdigest()
    return {'event':'local-work-complete','method':'fixed-sha256-corpus-v1',
            'chunks':HASH_CHUNKS,'bytes':len(HASH_DATA)*HASH_CHUNKS,'digest':digest,
            'begin_monotonic_ns':began,'end_monotonic_ns':time.monotonic_ns()}


def cpu_stat(path):
    values = dict(line.split() for line in path.read_text().splitlines())
    value = values.get('usage_usec')
    if value is None or not value.isdigit():
        raise BenchError('UID cgroup CPU counter unavailable')
    return int(value)


def process_stat(raw):
    # comm can contain spaces and parentheses. Fields after its final ')' start
    # at state (3); utime/stime/starttime are fields 14/15/22.
    end = raw.rfind(')')
    fields = raw[end+2:].split()
    if end < 0 or len(fields) < 20:
        raise BenchError('Truncated process stat')
    return int(fields[11])+int(fields[12]), int(fields[19])


def transport_identity(process, command, *, proc=Path('/proc')):
    """Register only our actual launch client, before sampling its target UID.

    setpriv changes the client's credentials, not its inherited cgroup. The
    real workload is separately started inside the target user manager.
    """
    if process.args!=command or command.count('/usr/bin/systemd-run')!=1:
        raise BenchError('Resource transport command is not the owned launch request')
    if process.poll() is not None:
        return None
    path=proc/str(process.pid)
    try:
        ticks,start=process_stat((path/'stat').read_text())
        parent=int(next(line.split()[1] for line in (path/'status').read_text().splitlines() if line.startswith('PPid:')))
        if parent!=os.getpid():
            raise BenchError('Resource transport is not a direct controller child')
        membership=(proc/str(parent)/'cgroup').read_text().strip()
        if (path/'cgroup').read_text().strip()!=membership:
            raise BenchError('Resource transport left its controller cgroup')
        return {'pid':process.pid,'start_ticks':start,'initial_cpu_ticks':ticks,'parent_pid':parent,
                'cgroup':membership,'command':command[command.index('/usr/bin/systemd-run'):]}
    except (FileNotFoundError,ProcessLookupError):
        if process.poll() is not None:
            return None
        raise BenchError('Resource transport identity disappeared before registration')


def _private_members(cgroup, group):
    """Map TGIDs to exact v2 groups. cgroup.procs lists only local members."""
    root = cgroup / group.removeprefix('0::/')
    for attempt in range(3):
        pending = [(root, group)]
        members = {}
        try:
            while pending:
                directory, membership = pending.pop()
                with os.scandir(directory) as entries:
                    for entry in entries:
                        if entry.is_symlink():
                            raise BenchError(f'Unexpected symlink in private cgroup: {entry.path}')
                        if entry.is_dir(follow_symlinks=False):
                            pending.append((directory / entry.name, membership + '/' + entry.name))
                for pid in (directory / 'cgroup.procs').read_text().splitlines():
                    if not re.fullmatch('[1-9][0-9]*', pid) or directory == root:
                        raise BenchError(f'Invalid process in private cgroup: {membership}')
                    # The kernel may repeat a PID. Never double count PSS or
                    # choose between two placements during a migration.
                    if members.setdefault(pid, membership) != membership:
                        raise BenchError(f'PID {pid} listed in multiple private cgroups')
        except OSError as exc:
            # A transient service may finish while walking its subtree.
            # Restart discovery instead of accepting a partial traversal.
            if attempt < 2 and directory != root and exc.errno in (errno.ENOENT, errno.ENODEV):
                continue
            raise BenchError(f'Cannot enumerate private cgroup {membership}: {exc}') from exc
        if str(os.getpid()) not in members:
            raise BenchError('Private cgroup inventory omitted the controller')
        return members


def _process_exited(path, start, cgroup, group, *, private):
    """A missing exe or smaps_rollup alone does not establish an exit."""
    try:
        raw = (path / 'stat').read_text()
    except (FileNotFoundError, ProcessLookupError):
        try:
            path.stat()
        except (FileNotFoundError, ProcessLookupError):
            # Missing procfs visibility is not an exit if the slice still
            # reports this PID. Repeat discovery only on this exceptional path.
            return not private or path.name not in _private_members(cgroup, group)
        return False
    _, current = process_stat(raw)
    return current == start and raw[raw.rfind(')') + 2:].split()[0] in ('Z', 'X', 'x')


def _process_status(path):
    status = path.joinpath('status').read_text()
    return {line.split(':',1)[0]:line.split(':',1)[1].strip() for line in status.splitlines() if ':' in line}


def snapshot(uid, *, proc=Path('/proc'), cgroup=Path('/sys/fs/cgroup'), transport=None, private_slice=None):
    group = accounting_cgroup(uid, private_slice)
    if private_slice is not None and (transport is not None or not (proc / 'self/cgroup').read_text().strip().startswith(group + '/')):
        raise BenchError('Controller is outside the private resource slice')
    begin = time.monotonic_ns()
    rows, vanished, transports = [], [], []
    # Only the disposable lab has a cgroup-defined boundary. The installed
    # runner must still discover *all* UID processes, including escaped ones.
    private = private_slice is not None
    members = _private_members(cgroup, group) if private else None
    paths = (proc / pid for pid in members) if private else proc.iterdir()
    for path in sorted(paths, key=lambda p:p.name):
        if not path.name.isdigit():
            continue
        values, credentials, membership = {}, [], None
        selected = private
        start = None
        try:
            if private:
                ticks,start = process_stat((path / 'stat').read_text())
            values = _process_status(path)
            credentials = [int(v) for v in values.get('Uid','').split()]
            if not private and uid not in credentials:
                continue
            selected = True
            if credentials != [uid]*4:
                raise BenchError('Reserved UID process changed credentials')
            if not private:
                ticks,start = process_stat(path.joinpath('stat').read_text())
            # A later exit or a missing PSS file cannot excuse an observed
            # escape from the accounting boundary.
            membership = path.joinpath('cgroup').read_text().strip()
            if private and membership != members[path.name]:
                raise BenchError(f'PID {path.name} changed private cgroup during discovery')
            is_transport = transport is not None and int(path.name) == transport['pid']
            if is_transport:
                parent = int(values.get('PPid', '0'))
                if (start != transport['start_ticks'] or membership != transport['cgroup']
                        or parent != transport['parent_pid']):
                    raise BenchError(f'Resource transport identity changed: PID {path.name}, cgroup {membership}')
            elif len(membership) > 4096 or not membership.startswith(group + '/'):
                raise BenchError(f'Reserved UID process escaped its session accounting boundary: '
                                 f'PID {path.name} ({values.get("Name","")}), start {start}, cgroup {membership}')
            if private:
                if (values.get('Pid') != path.name or values.get('Tgid') != path.name
                        or values.get('NoNewPrivs') not in ('0', '1')):
                    raise BenchError(f'Invalid private PID or NoNewPrivs for PID {path.name}')
                executable = os.readlink(path / 'exe')
            rollup = path.joinpath('smaps_rollup').read_text()
            pss = [line.split() for line in rollup.splitlines() if line.startswith('Pss:')]
            if len(pss) != 1 or pss[0][2:] != ['kB'] or not pss[0][1].isdigit():
                raise BenchError('Process PSS accounting unavailable')
            if is_transport:
                command=path.joinpath('cmdline').read_bytes().removesuffix(b'\0').decode().split('\0')
                if command != transport['command']:
                    raise BenchError(f'Resource transport identity changed: PID {path.name}, cgroup {membership}')
            if private:
                again = _process_status(path)
                if (any(again.get(key) != values[key] for key in ('Pid', 'Tgid', 'Uid', 'NoNewPrivs'))
                        or os.readlink(path / 'exe') != executable):
                    raise BenchError(f'Private process identity changed for PID {path.name}')
            again_ticks,again_start = process_stat(path.joinpath('stat').read_text())
            if again_start != start or again_ticks < ticks or path.joinpath('cgroup').read_text().strip() != membership:
                raise BenchError('PID identity changed while sampling')
            row={'pid':int(path.name),'start_ticks':start,'cpu_ticks':again_ticks,
                         'pss_kib':int(pss[0][1]),'name':values.get('Name','')[:80],
                         'cgroup':membership,'classification':classification(membership, private_slice)}
            if private:
                row['executable'] = Path(executable).name
                row['no_new_privileges'] = values.get('NoNewPrivs') == '1'
            if is_transport:
                row.update(classification='collector-transport',parent_pid=parent,command=command)
                transports.append(row)
            else:
                rows.append(row)
        except (FileNotFoundError, ProcessLookupError) as exc:
            # Exits are visible gaps in the point-in-time PSS inventory; cgroup
            # CPU still includes their work, unlike summing surviving PIDs.
            if selected:
                if not _process_exited(path, start, cgroup, group, private=private):
                    scope = 'private' if private else 'reserved UID'
                    raise BenchError(f'Incomplete accounting for live or reused {scope} PID {path.name}: {exc}') from exc
                vanished.append(int(path.name))
        except PermissionError as exc:
            # A non-dumpable task may have root-owned procfs entries even
            # though its four UIDs identify it as part of this inventory.
            if not credentials and not private:
                try:
                    if path.stat().st_uid != uid:
                        continue
                except (FileNotFoundError, ProcessLookupError):
                    continue
            source = exc.filename or str(path)
            raise BenchError(f'Process accounting permission denied reading {source}: '
                             f'PID {path.name} ({values.get("Name", "unknown")[:80]!r}), '
                             f'cgroup {membership!r}, NoNewPrivs={values.get("NoNewPrivs", "unknown")}, '
                             f'CapEff={values.get("CapEff", "unknown")}') from exc
    if not rows:
        raise BenchError('No live reserved UID processes in resource inventory')
    cpu_begin = time.monotonic_ns()
    usage = cpu_stat(cgroup / group.removeprefix('0::/') / 'cpu.stat')
    cpu_end = time.monotonic_ns()
    own = resource.getrusage(resource.RUSAGE_SELF)
    children = resource.getrusage(resource.RUSAGE_CHILDREN)
    return {'event':'resource-sample','begin_monotonic_ns':begin,'end_monotonic_ns':time.monotonic_ns(),
            **({'private_slice': private_slice} if private_slice is not None else {}),
            'uid':uid,'clock_ticks_per_second':os.sysconf('SC_CLK_TCK'),
            'cpu_begin_monotonic_ns':cpu_begin,'cpu_end_monotonic_ns':cpu_end,'cpu_usage_usec':usage,
            'processes':rows,'controller_transports':transports,'vanished_during_inventory':vanished,
            'collector_cpu_seconds':own.ru_utime+own.ru_stime,
            'collector_children_cpu_seconds':children.ru_utime+children.ru_stime}


def metrics(rows, uid, transport=None, *, private_slice=None):
    group = accounting_cgroup(uid, private_slice)
    if private_slice is not None and transport is not None:
        raise BenchError('Private slice accounting includes all controller transports')
    if len(rows) < 2:
        raise BenchError('Resource window has fewer than two samples')
    previous = None
    process_counters = {}
    transport_rows=[]
    if transport is not None and (any(type(transport.get(k)) is not int or transport[k]<=0
            for k in ('pid','start_ticks','parent_pid')) or type(transport.get('initial_cpu_ticks')) is not int
            or transport['initial_cpu_ticks']<0 or not isinstance(transport.get('cgroup'),str)
            or not transport['cgroup'].startswith('0::/') or '\n' in transport['cgroup']
            or not isinstance(transport.get('command'),list) or not transport['command']
            or transport['command'][0]!='/usr/bin/systemd-run'):
        raise BenchError('Invalid controller transport identity')
    for row in rows:
        if (row.get('event') != 'resource-sample' or row.get('uid') != uid or row.get('private_slice') != private_slice
                or any(type(row.get(k)) is not int or row[k] < 0 for k in
                       ('begin_monotonic_ns','end_monotonic_ns','cpu_begin_monotonic_ns','cpu_end_monotonic_ns','cpu_usage_usec'))
                or not row['begin_monotonic_ns'] <= row['cpu_begin_monotonic_ns'] <= row['cpu_end_monotonic_ns'] <= row['end_monotonic_ns']
                or not isinstance(row.get('processes'),list) or not row['processes']):
            raise BenchError('Invalid resource sample or clock')
        if (type(row.get('collector_cpu_seconds')) not in (int,float) or not math.isfinite(row['collector_cpu_seconds'])
                or row['collector_cpu_seconds']<0 or not isinstance(row.get('vanished_during_inventory'),list)
                or any(type(pid) is not int or pid<=0 for pid in row['vanished_during_inventory'])
                or type(row.get('clock_ticks_per_second')) is not int or row['clock_ticks_per_second']<=0):
            raise BenchError('Invalid collector or process accounting coverage')
        pids = set()
        controls=row.get('controller_transports',[])
        if not isinstance(controls,list) or len(controls)>1:
            raise BenchError('Invalid controller transport inventory')
        for control in controls:
            if (transport is None or any(control.get(k)!=transport[k] for k in
                    ('pid','start_ticks','parent_pid','cgroup','command'))
                    or control.get('classification')!='collector-transport'
                    or any(type(control.get(k)) is not int or control[k]<0 for k in ('cpu_ticks','pss_kib'))
                    or control['cpu_ticks'] < (transport_rows[-1]['cpu_ticks'] if transport_rows else transport['initial_cpu_ticks'])):
                raise BenchError('Controller transport differs from its registered identity')
            transport_rows.append(control)
        for process in row['processes']:
            if (any(type(process.get(k)) is not int or process[k] < 0 for k in ('pid','start_ticks','cpu_ticks','pss_kib'))
                    or not process['pid'] or not isinstance(process.get('cgroup'),str)
                    or not process['cgroup'].startswith(group + '/')
                    or (private_slice is None and '/vela_selftest_' in process['cgroup'])
                    or process.get('classification') not in ('session','benchmark-workload','benchmark-guard')):
                raise BenchError('Invalid process resource identity')
            expected = classification(process['cgroup'], private_slice)
            if process['classification'] != expected:
                raise BenchError('Process classification differs from its cgroup')
            if transport and process['pid']==transport['pid']:
                raise BenchError('Controller transport was counted as a session process')
            if process['pid'] in pids:
                raise BenchError('Duplicate process in resource inventory')
            pids.add(process['pid'])
            key = (process['pid'],process['start_ticks'])
            if process['cpu_ticks'] < process_counters.get(key,0):
                raise BenchError('Live process CPU counter moved backwards')
            process_counters[key]=process['cpu_ticks']
        if previous and (row['begin_monotonic_ns'] < previous['end_monotonic_ns']
                         or row['cpu_usage_usec'] < previous['cpu_usage_usec']
                         or row['collector_cpu_seconds'] < previous['collector_cpu_seconds']
                         or row['clock_ticks_per_second'] != previous['clock_ticks_per_second']
                         or row['begin_monotonic_ns'] - previous['begin_monotonic_ns'] > 5_000_000_000
                         or row['cpu_end_monotonic_ns'] - previous['cpu_end_monotonic_ns'] > 5_000_000_000):
            raise BenchError('Resource CPU counter reset or sampling gap')
        previous=row
    first,last=rows[0],rows[-1]
    elapsed=(last['cpu_end_monotonic_ns']-first['cpu_end_monotonic_ns'])/1e9
    if elapsed <= 0:
        raise BenchError('Empty resource measurement interval')
    cpu=(last['cpu_usage_usec']-first['cpu_usage_usec'])/1e6
    pss=[sum(p['pss_kib'] for p in row['processes'])/1024 for row in rows]
    session_pss=[sum(p['pss_kib'] for p in row['processes'] if p['classification']=='session')/1024 for row in rows]
    import statistics
    result = {'scope':'entire-reserved-uid-cgroup','samples':len(rows),'elapsed_seconds':elapsed,
            'cpu_seconds':cpu,'cpu_percent_one_logical_cpu':100*cpu/elapsed,
            'pss_mib_median':statistics.median(pss),'pss_mib_max':max(pss),
            'session_pss_mib_median':statistics.median(session_pss),
            'inventory_process_identities':len({(p['pid'],p['start_ticks']) for row in rows for p in row['processes']}),
            'vanished_during_inventory':sum(len(row['vanished_during_inventory']) for row in rows),
            'collector_cpu_seconds':last['collector_cpu_seconds']-first['collector_cpu_seconds'],
            'collector_cpu_scope':'root-controller-process-only; registered launch transport separately observed',
            'collector_transport_samples':len(transport_rows),
            'collector_transport_pss_mib_max':max((r['pss_kib']/1024 for r in transport_rows),default=None),
            'collector_transport_cpu_seconds_observed':((transport_rows[-1]['cpu_ticks']-transport['initial_cpu_ticks'])/rows[0]['clock_ticks_per_second']
                                                       if transport_rows else None),
            'collector_transport_cpu_scope':'observed-live-client-only; exit CPU may be missing; not subtracted',
            'collector_transport_in_uid_cpu_totals':(transport['cgroup'].startswith(f'0::/user.slice/user-{uid}.slice/')
                                                     if transport else None),
            'pss_scope':'observed-live-session-and-workload-PIDs; registered-controller-transport-separate; non-atomic inventory',
            'maximum_inventory_span_ms':max(row['end_monotonic_ns']-row['begin_monotonic_ns'] for row in rows)/1e6,
            'shared_system_services':'not-attributed','gpu':'unsupported','energy':'unsupported',
            'capture_enabled':False,'estimated_collector_cost_subtracted':False}
    if any('collector_children_cpu_seconds' in row for row in rows):
        children = [row.get('collector_children_cpu_seconds') for row in rows]
        if (any(type(value) not in (int, float) or not math.isfinite(value) or value < 0 for value in children)
                or any(b < a for a, b in zip(children, children[1:]))):
            raise BenchError('Missing or inconsistent collector child CPU counter')
        # A reaped systemd-run client can also have live tick observations.
        # Never add those overlapping values or subtract them from UID CPU.
        result.update(collector_children_cpu_seconds=children[-1]-children[0],
                      collector_children_scope='reaped controller children including health probes and exited transports')
    guards = [[p for p in row['processes'] if p['classification'] == 'benchmark-guard'] for row in rows]
    if any(guards):
        identities = [{(p['pid'], p['start_ticks'], p['cgroup']) for p in group} for group in guards]
        if (private_slice is not None or len(identities[0]) != 2 or any(ids != identities[0] for ids in identities)
                or {path.rsplit('/', 1)[-1] for _, _, path in identities[0]}
                != {'vela-benchmark-idle.scope', 'vela-benchmark-idle.service'}):
            raise BenchError('Idle control process lifetime changed during resource sampling')
        ticks = [sum(p['cpu_ticks'] for p in group) for group in guards]
        result.update(idle_control_pss_mib_median=statistics.median(
            sum(p['pss_kib'] for p in group) / 1024 for group in guards),
            idle_control_cpu_seconds=(ticks[-1] - ticks[0]) / rows[0]['clock_ticks_per_second'],
            pss_scope='reserved UID including idle control and workload, registered workload transport separate')
    if private_slice is not None:
        result.update(scope='private-user-slice-including-controller', private_slice=private_slice,
                      collector_cpu_scope='controller process included in private slice CPU',
                      collector_transport_cpu_scope='included in private slice CPU and PSS',
                      pss_scope='live private slice processes including controller, input fixture and transports',
                      physical_acceptance=False, reserved_uid_isolation=False)
    return result
