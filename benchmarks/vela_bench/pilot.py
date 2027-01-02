# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Supervised TTY → installed desktop sessions → TTY feasibility pilot.

Optional fixed controls qualify input, presentation, coarse capture and
hardware restoration. Occupied graphical user sessions are refused.
The privileged launcher accepts only fixed operations, never shell commands.
"""

import argparse
import array
from contextlib import contextmanager, suppress
import fcntl
import hashlib
import json
import os
from pathlib import Path
import pwd
import re
import shlex
import signal
import stat
import sys
import tempfile
import time
import uuid

from . import BenchError
from .desktop import EXTENDED_VERSIONS
from .archive import append_event, atomic_json, durable_mkdir, read_json, resume_journal
from .discovery import COMPONENTS, sessions, file_hash
from .host import HostOperationError, require_current_home_isolation
from .diagnostics import SCENARIOS, pilot_results, probe_profile, run_probe
from .energy import SampledConditions
from .conditions import apply_conditions, restore_conditions, restore_non_output_conditions, snapshot_conditions, verify_conditions
from .input_isolation import InputIsolation, POLICY as INPUT_POLICY, cursor_environment, prepare_cursor_profile
from .session_profile import POLICY as PROFILE_POLICY, autostart_inventory, prepare_profile
from .calibration import CAPTURES, capture_worker, prepare_fault_input, require_uinput, run_input
from .targets import MEASURED, MEASURED_TITLES, WLR_RANDR, measured
from .host import (ACCOUNT, Host, Layout, PILOT_UNIT, SESSION_UNIT, check_account,
                   control_lock, isolation_properties, load_setup, require_root, reset_profile, stop_user, trusted,
                   PILOT_SECONDS, RECOVERY_SECONDS, FAULT_UNIT, require_workers_stopped)

VT_GETSTATE, VT_OPENQRY = 0x5603, 0x5600
TERMINAL = ("done", "failed", "cancelled")


def runtime_environment(plan, target):
    from .model import vela_environment
    expected = vela_environment(plan.get('vela_sync_test', False))
    if plan.get('vela_runtime_environment', {}) != expected:
        raise BenchError('Vela runtime flags differ from the fixed sync-test profile')
    return expected if target == 'vela' else {}


def properties(text):
    return dict(line.split("=", 1) for line in text.splitlines() if "=" in line)


def _session_ids(host):
    try:
        rows = json.loads(host.run(["loginctl", "list-sessions", "--json=short", "--no-pager"]).stdout)
    except (ValueError, TypeError) as exc:
        raise BenchError("Unreadable logind session inventory") from exc
    if not isinstance(rows, list) or any(
            not isinstance(row, dict) or type(row.get("session")) not in (str, int)
            or not re.fullmatch(r"[A-Za-z0-9_-]+", str(row["session"])) for row in rows):
        raise BenchError("Invalid logind session identity")
    return [str(row["session"]) for row in rows]


def logind_sessions(host, *, stable=True):
    names = _session_ids(host)
    for _ in range(3):
        result = []
        for name in names:
            show = ["loginctl", "show-session", name, "--all", "--no-pager"]
            reply = host.run(show, check=False)
            if reply.returncode:
                # A greeter can disappear while a personal session opens.
                # Rebuild the entire inventory, including any new IDs.
                names = _session_ids(host)
                if name in names:
                    raise HostOperationError(show, reply.returncode, reply.stdout, reply.stderr)
                break
            session = properties(reply.stdout)
            if (session.get("Id") != name or session.get("Active") not in ("yes", "no")
                    or not all(session.get(key) for key in ("Class", "State", "Type"))):
                raise BenchError("Incomplete or inconsistent logind session details")
            result.append(session)
        else:
            if not stable:
                return result
            current = _session_ids(host)
            if set(current) == set(names):
                return result
            names = current
    raise BenchError("Logind session inventory did not stabilize")


class _GraphicalSessionPresent(BenchError):
    """A positive seat refusal must survive cleanup and prevent a fallback start."""


def require_no_graphical_sessions(sessions_, *, after_authorization=False):
    """Allow greeters and logged-out remnants, never an online desktop.

    logind retains Type=wayland/x11 while a session is closing, even after
    logout, if processes such as a keyring daemon remain. Active=no alone
    is insufficient: an online desktop on another VT must still block us.
    """
    blocked = [session for session in sessions_
               if (session.get("Type") in ("wayland", "x11") or session.get('State') == 'opening') and session.get("Class") != "greeter"
               and not (session.get("State") == "closing" and session.get("Active") == "no")]
    if blocked:
        details = [{key: session.get(key, "unknown")
                    for key in ("Id", "Name", "Type", "State", "Active", "Service", "TTY")}
                   for session in blocked]
        reason = ("A graphical user session appeared after authorization" if after_authorization
                  else "A graphical user session is still open; P0 refuses to terminate personal desktops")
        raise _GraphicalSessionPresent(f"{reason}. Blocking sessions: {json.dumps(details, ensure_ascii=True)}")


def tty_preconditions(host, fd=0):
    try:
        tty = os.ttyname(fd)
    except OSError as exc:
        raise BenchError("Session pilot must start from a real local Linux TTY") from exc
    direct = re.fullmatch(r"/dev/tty([1-9][0-9]*)", tty)
    if not direct and not re.fullmatch(r"/dev/pts/[0-9]+", tty):
        raise BenchError("Session pilot requires /dev/ttyN, outside the desktop")
    # sudo use_pty wraps even a real VT in /dev/pts/N. Resolve the caller's
    # own logind session, not environment hints or some other active login.
    # Keep stdin on the sudo PTY so its input/output policy stays in effect.
    caller = properties(host.run(["loginctl", "show-session", "self", "--all", "--no-pager"]).stdout)
    match = re.fullmatch(r"tty([1-9][0-9]*)", caller.get("TTY", ""))
    if (not match or not 1 <= int(match[1]) <= 63 or caller.get("Type") != "tty"
            or caller.get("Active") != "yes" or caller.get("Remote") != "no" or caller.get("Seat") != "seat0"
            or not re.fullmatch(r"[A-Za-z0-9_-]+", caller.get("Id", ""))):
        raise BenchError("Session pilot requires its own active local logind /dev/ttyN session on seat0")
    origin = int(match[1])
    if direct and int(direct[1]) != origin:
        raise BenchError("Input TTY does not match the caller's logind session")
    sessions_ = logind_sessions(host)
    require_no_graphical_sessions(sessions_)
    own = [x for x in sessions_ if x.get("Id") == caller["Id"] and x.get("TTY") == f"tty{origin}" and x.get("Active") == "yes"
           and x.get("Remote") == "no" and x.get("Seat") == "seat0" and x.get("Type") == "tty"]
    if len(own) != 1:
        raise BenchError("Cannot verify one active local logind TTY session on seat0")
    terminal = fd if direct else os.open(f"/dev/tty{origin}", os.O_RDWR | os.O_NOCTTY | os.O_CLOEXEC | os.O_NOFOLLOW)
    try:
        info = os.fstat(terminal)
        if not stat.S_ISCHR(info.st_mode) or os.major(info.st_rdev) != 4 or os.minor(info.st_rdev) != origin:
            raise BenchError("Origin TTY is not the expected Linux virtual-console device")
        state = array.array("H", [0, 0, 0])
        fcntl.ioctl(terminal, VT_GETSTATE, state, True)
        if state[0] != origin:
            raise BenchError("Start the pilot on the active TTY")
        query = array.array("i", [0])
        fcntl.ioctl(terminal, VT_OPENQRY, query, True)
    finally:
        if not direct:
            os.close(terminal)
    if query[0] <= 0 or query[0] == origin:
        raise BenchError("No free virtual terminal available")
    return {"origin_vt": origin, "target_vt": query[0], "origin_session": own[0]["Id"]}


def resolve_targets(requested=None, *, check_trust=True):
    available, rejected = sessions()
    chosen = requested if requested is not None else [x for x in MEASURED if x in available]
    if not chosen or len(set(chosen)) != len(chosen) or any(x not in MEASURED for x in chosen):
        raise BenchError(f"P0 selects installed desktops once each. Qualified: {MEASURED_TITLES}")
    missing = [x for x in chosen if x not in available]
    if missing:
        raise BenchError(f"Requested session unavailable: {', '.join(missing)}; {rejected}")
    for target in chosen if check_trust else []:
        descriptor = available[target]
        trusted(descriptor["session_file"])
        for identity in descriptor["executables"] + descriptor.get('files', []):
            trusted(identity["path"])
            if file_hash(identity['path']) != identity['sha256']:
                raise BenchError('Session executable or file argument changed during discovery')
        for identity in descriptor.get("components", {}).values():
            if identity is not None:
                trusted(identity["path"])
    return {x: available[x] for x in chosen}


def preview(targets=None, seconds=30, presentation_probe=False, controlled=False, calibrate=False, vela_sync_test=False):
    if type(seconds) is not int or not 5 <= seconds <= 120:
        raise BenchError("Pilot dwell time must be 5–120 seconds per desktop")
    selected = resolve_targets(targets, check_trust=False)
    from .model import vela_environment
    runtime = vela_environment(vela_sync_test)
    if runtime and 'vela' not in selected:
        raise BenchError('--vela-sync-test requires the Vela target')
    effective_probe = presentation_probe or calibrate
    return {"kind": "session-lifecycle-pilot", "targets": selected, "target_order": list(selected),
            **({'vela_sync_test': True, 'vela_runtime_environment': runtime} if runtime else {}),
            "input_policy": INPUT_POLICY,
            "desktop_profile_policy": PROFILE_POLICY,
            "seconds_per_target": seconds, "presentation_probe": effective_probe,
            "controlled_conditions": controlled or calibrate, "instrument_calibration": calibrate,
            "estimated_seconds": {"minimum": len(selected) * (seconds + (7 if effective_probe else 0)) + 10,
                                  "maximum": PILOT_SECONDS + RECOVERY_SECONDS},
            "privileged_path_validation": "deferred to live preflight",
            "requires": ["completed setup", "active local seat0 TTY", "no graphical user sessions", "unused VT"],
            "changes": ["stop/restart an initially active display manager", "switch virtual terminals",
                        "reset reserved UID home/tmp between targets", "start/stop complete installed desktop entries"],
            "limits": ["not a performance campaign", "hardware control requires --conditions or --calibrate",
                       "Arch-style PAM and Plasma Wayland greeter for hardware controls",
                       "coarse capture only; fine-grained desktop motion is unsupported",
                       "P0 acceptance requires an archived passing real-TTY qualification"]}


def state_directory(layout=Layout()):
    trusted(layout.base / "active.json")
    pointer = read_json(layout.base / "active.json")
    run_id = pointer.get("run_id") if isinstance(pointer, dict) else None
    if not isinstance(run_id, str) or not re.fullmatch(r"[0-9a-f]{32}", run_id):
        raise BenchError("Invalid pilot identity")
    directory = layout.base / "pilots" / run_id
    trusted(directory, directory=True)
    return directory


def _pilot_event(directory, stage, **fields):
    journal = directory / "events.jsonl"
    if stage in ("restoring", "cleanup-failed") and journal.exists() and not journal.read_bytes().endswith(b"\n"):
        # A failed worker or recovery append may have left a partial line.
        resume_journal(journal)
    append_event(journal, {"event": stage, **fields})


def update(directory, state, stage, **fields):
    state.update(stage=stage, **fields)
    atomic_json(directory / "state.json", state)
    _pilot_event(directory, stage, **fields)


def fixture_path(state):
    """Reconstruct the sole owned fixture from a bounded pilot identity."""
    run_id = state.get("run_id")
    if not isinstance(run_id, str) or not re.fullmatch(r"[0-9a-f]{32}", run_id):
        raise BenchError("Invalid fixture pilot identity")
    fixture = Path("/home") / (".vela-benchmark-" + run_id)
    if state.get("fixture") != str(fixture):
        raise BenchError("Invalid fixture path")
    return fixture


def create_fixture(state):
    fixture = fixture_path(state)
    fixture.mkdir(mode=0o755)
    fixture.chmod(0o755)
    sentinel = fixture / "sentinel"
    sentinel.write_text("Synthetic benchmark isolation fixture\n")
    sentinel.chmod(0o644)


def _active_run_id(layout):
    active = layout.base / "active.json"
    if not active.exists():
        return None
    trusted(active)
    pointer = read_json(active)
    return pointer.get("run_id") if isinstance(pointer, dict) else None


@contextmanager
def _handoff_lock(layout):
    """Serialize active.json changes with stop jobs, independently of ExecStopPost."""
    fd = os.open(layout.base / "pilots", os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX)
        yield
    finally:
        os.close(fd)


@contextmanager
def _launch_lock(layout, *, wait):
    with _handoff_lock(layout):
        # A live worker owns control.lock until exit. Its coordinator needs
        # this handoff lock to stop it, so only wait for a terminal predecessor.
        # No other launcher can publish a new active.json while we check.
        active = layout.base / "active.json"
        if active.exists():
            previous = read_json(state_directory(layout) / "state.json")
            if previous.get("stage") not in TERMINAL:
                raise BenchError("An active/incompletely restored pilot exists; run recover before starting another")
        with control_lock(layout, wait=wait):
            yield active


@contextmanager
def _uninterruptible_recovery():
    # Keep repeated Ctrl+C from interrupting restoration or killing systemctl
    # before it queues a stop. Child commands inherit SIG_IGN across exec.
    previous = signal.signal(signal.SIGINT, signal.SIG_IGN)
    try:
        yield
    finally:
        signal.signal(signal.SIGINT, previous)


def _stop_owned_unit(host, layout, unit, run_id):
    with _handoff_lock(layout):
        if _active_run_id(layout) != run_id:
            return False
        host.run(["systemctl", "stop", unit], timeout=RECOVERY_SECONDS + 20)
        return True


def _stop_after_error(host, layout, unit, directory):
    """Wait for ExecStopPost, or recover an owned start job that never ran."""
    run_id = directory.name

    def read_state():
        state = read_json(directory / "state.json")
        if not isinstance(state, dict) or state.get("run_id") != run_id:
            raise BenchError("Invalid pilot identity after stop")
        return state

    # A missing or replaced active pointer rules out touching the service.
    # It says nothing about whether our original worker restored the host.
    stopped = _stop_owned_unit(host, layout, unit, run_id)
    current = read_state()
    if (stopped and current.get("stage") in ("queued", "restoring")
            and current.get("restore_required") is False):
        require_workers_stopped(host)
        recover(host, layout, expected_run_id=run_id)
        current = read_state()
    errors = current.get("cleanup_errors")
    if not isinstance(errors, list) or not all(isinstance(item, str) for item in errors):
        raise BenchError("Missing pilot cleanup evidence after stop")
    if not errors and current.get("stage") not in TERMINAL:
        return [f"Pilot restoration could not be verified for {run_id}"]
    return errors


def _print_status(current, message, **options):
    try:
        print(message, **options)
    except (OSError, ValueError):
        # A closed terminal or full log must not turn a cancellation into
        # a controller failure and another stop request.
        if not current.get("operator_cancelled"):
            raise


def _print_terminal_status(directory, current, presentation_probe, on_recovery_error=None):
    errors = current.get("cleanup_errors", [])
    if current.get("operator_cancelled") and on_recovery_error:
        for error in errors:
            on_recovery_error(error)
    if current.get("error"):
        _print_status(current, current["error"], file=sys.stderr)
    for error in errors:
        _print_status(current, error, file=sys.stderr)
    stage = current.get("stage")
    restoration = "failed" if stage == "cleanup-failed" or errors else "complete"
    _print_status(current, f"Pilot result: {current.get('result')}; restoration: {restoration}.", flush=True)
    # An interrupted diagnostic can have a partial stream. It must not
    # trigger another stop while reporting an already cancelled pilot.
    if current.get("operator_cancelled"):
        return 130
    if presentation_probe:
        results = pilot_results(directory, current)
        for row in results["samples"]:
            metrics = row.get("metrics")
            detail = (f"{metrics['presented']} presented, {metrics['discarded']} discarded; "
                      f"submission → presentation p95 {metrics['submission_to_presentation_ms']['p95']:.3f} ms"
                      if metrics else row.get("error", "no samples"))
            _print_status(current, f"  {row['target']}/{row['scenario']}: {row['status']}; {detail}", flush=True)
        _print_status(current, "The coordinator will export the diagnostic report after restoration.", flush=True)
    return 0 if stage == "done" else 1


def begin(host, targets=None, seconds=30, assume_yes=False, layout=Layout(), presentation_probe=False, controlled=False,
          calibrate=False, countdown=True, run_id=None, fault=None, campaign_run_id=None, campaign_block_id=None,
          vela_sync_test=False, expected_conditions=None, cancel_requested=None, on_recovery_error=None):
    if campaign_run_id is not None and not re.fullmatch(r"[0-9a-f]{32}", campaign_run_id):
        raise BenchError("Invalid campaign identity for controlled pilot")
    record = load_setup(host, layout)
    require_current_home_isolation(record)
    presentation_probe, controlled = presentation_probe or calibrate, controlled or calibrate
    plan = preview(targets, seconds, presentation_probe, controlled, calibrate, vela_sync_test=vela_sync_test)
    plan['autostart_inventory'] = autostart_inventory(layout)
    request = None
    resource_only = False
    if campaign_block_id is not None:
        from .campaign import block_request
        if campaign_run_id is None or len(plan["targets"]) != 1 or fault:
            raise BenchError("Campaign blocks require one target and no fault")
        request = block_request(layout, campaign_run_id, campaign_block_id, next(iter(plan["targets"])))
        if request.get('vela_runtime_environment', {}) != runtime_environment(plan, next(iter(plan['targets']))):
            raise BenchError('Pilot runtime flags differ from the immutable campaign')
        resource_only = request["measurement_executed"] and request["block"]["phase"] == "overhead"
        if resource_only:
            if not controlled or presentation_probe or calibrate:
                raise BenchError("Resource blocks require controlled conditions without capture or calibration")
        elif not calibrate:
            raise BenchError("Campaign blocks require fresh instrument calibration")
        if request["measurement_executed"] and request["block"]["phase"] == "slow-apps":
            for name in ("vela-slowgpu", "vela-bench-cpuload"):
                tool_path = layout.helper.parent / name
                if str(tool_path) not in record["files"]:
                    raise BenchError(f"Install {name} first: setup --tools-dir BUILD/tools")
                trusted(tool_path)
        if request["workload"] in EXTENDED_VERSIONS:
            scene_tool = layout.helper.parent / "vela-bench-scene"
            if str(scene_tool) not in record["files"]:
                raise BenchError("Install vela-bench-scene first: setup --tools-dir BUILD/tools")
            trusted(scene_tool)
    if fault not in (None, "crash", "hang") or (fault and len(plan["targets"]) != 1):
        raise BenchError("Fault qualification selects exactly one desktop and a fixed fault")
    unit = FAULT_UNIT if fault else PILOT_UNIT
    if presentation_probe:
        if str(layout.probe) not in record["files"]:
            raise BenchError("Install the native probe first: sudo ./scripts/vela-bench setup --probe BUILD/tools/vela-bench-probe")
        trusted(layout.probe)
    resolve_targets(list(plan["targets"]))
    tty = tty_preconditions(host)
    conditions = None
    if controlled:
        needed = [layout.helper.parent / "vela-bench-desktop"]
        if any(measured(target).display == WLR_RANDR for target in plan["targets"]):
            needed.append(Path("/usr/bin/wlr-randr"))
        for path in needed:
            trusted(path)
        if str(layout.helper.parent / "vela-bench-desktop") not in record["files"]:
            raise BenchError("Install controlled-session instruments first: setup --tools-dir BUILD/tools")
    if calibrate or fault or resource_only:
        needed = ["vela-bench-input"]
        if calibrate:
            needed.append("vela-screen-dump")
        if resource_only:
            needed.extend(("vela-pattern", "vela-bench-probe"))
        for name in needed:
            path = layout.helper.parent / name
            if str(path) not in record["files"]:
                raise BenchError("Install required benchmark instruments first: setup --tools-dir BUILD/tools")
            trusted(path)
        require_uinput()
    if calibrate or resource_only:
        from .diagnostics import TIMED_COMMIT
        from .host import probe_bytes
        if TIMED_COMMIT.encode() not in probe_bytes(layout.probe):
            raise BenchError("Rebuild vela-bench-probe with timed commit support and refresh setup before takeover")
    user = check_account(record, host, layout)
    if host.pids(user.pw_uid) or layout.path(f"run/user/{user.pw_uid}").exists():
        raise BenchError("Reserved account is in use; not starting a concurrent pilot")
    print(f"P0 session pilot: {' → '.join(plan['targets'])} → tty{tty['origin_vt']}", flush=True)
    print(f"Estimated duration: {plan['estimated_seconds']['minimum']}–{PILOT_SECONDS + RECOVERY_SECONDS} seconds "
          f"({PILOT_SECONDS} s pilot + {RECOVERY_SECONDS} s recovery deadline).", flush=True)
    print("The display manager may stop; disposable benchmark state will be replaced. No personal sessions will be terminated.", flush=True)
    print("This pilot does not establish qualified comparative performance results.", flush=True)
    print("Physical input is blocked during the desktop sessions; cursor shapes are transparent. "
          "Ctrl+Alt+Esc aborts through supervised recovery. Do not connect/disconnect input devices.", flush=True)
    if controlled:
        print("After START, the supervised worker briefly activates the greeter VT to snapshot original outputs. "
              "It then applies primary/native/fixed/scale1, hardware brightness 100%, performance, with verified restoration.", flush=True)
    if presentation_probe:
        print("Presentation diagnostics: 120-frame animation, then 120 frames with a known 40 ms client sleep, per desktop.", flush=True)
    if calibrate:
        print("Calibration: persistent uinput F24 actions, native output captures, capture-off/on and known-delay controls.", flush=True)
    if not assume_yes:
        try:
            authorized = input("Type START to reserve the machine: ") == "START"
        except EOFError:
            authorized = False
        if not authorized:
            raise BenchError("Pilot not authorized")
    for remaining in range(5 if countdown else 0, 0, -1):
        print(f"Starting in {remaining}s; Ctrl+C cancels.", flush=True)
        time.sleep(1)
    if cancel_requested and cancel_requested():
        return 130
    start_requested = False
    cancellation_errors = []
    try:
        with _launch_lock(layout, wait=campaign_run_id is not None) as active:
            if cancel_requested and cancel_requested():
                return 130
            # Recheck after the notice; another login must not slip into takeover.
            if tty_preconditions(host) != tty:
                raise BenchError("TTY/logind conditions changed during authorization")
            result = host.run(["systemctl", "show", "display-manager.service", "--property=ActiveState", "--value"], check=False)
            manager_state = result.stdout.strip()
            if manager_state not in ("active", "inactive", "failed"):
                raise BenchError("Display manager is transitioning; try again after it settles")
            run_id = run_id or uuid.uuid4().hex
            if not re.fullmatch(r"[0-9a-f]{32}", run_id):
                raise BenchError("Invalid fixed pilot run identity")
            directory = layout.base / "pilots" / run_id
            durable_mkdir(directory)
            state = {"schema": 1, "run_id": run_id, "plan": plan, **tty,
                     "launcher_files": dict(record["files"]),
                     "conditions_snapshot": conditions,
                     "conditions_restore_required": False,
                     "campaign_run_id": campaign_run_id,
                     "campaign_block": request,
                     "expected_conditions": expected_conditions,
                     "input_isolation_acquisition": "not-started",
                     "fault": fault, "unit": unit,
                     "display_manager_was_active": manager_state == "active", "restore_required": False,
                     "cleanup_errors": [], "result": "pending", "fixture": f"/home/.vela-benchmark-{run_id}",
                     "boot_id": Path("/proc/sys/kernel/random/boot_id").read_text().strip(), "masked_units": []}
            try:
                update(directory, state, "queued")
                atomic_json(active, {"run_id": run_id})
                require_no_graphical_sessions(logind_sessions(host), after_authorization=True)
                host.run(["systemctl", "reset-failed", unit], check=False)
                if cancel_requested and cancel_requested():
                    raise KeyboardInterrupt
                # --no-block lets the worker take this same lock after handoff.
                start_requested = True
                host.run(["systemctl", "start", "--no-block", unit])
            except BaseException as exc:
                # The worker cannot yet have acquired this lock. Revoke the
                # queued request before releasing it. Once start was attempted,
                # keep the run nonterminal until PID 1 has stopped the unit.
                # Even a timed-out systemctl start can have queued the job.
                # Stop the owned unit even if revocation cannot be written.
                interrupted = isinstance(exc, KeyboardInterrupt)
                stage = "restoring" if start_requested else "cancelled" if interrupted else "failed"
                with _uninterruptible_recovery(), _recovery_evidence(state, "launch revocation"):
                    update(directory, state, stage, result="failed", operator_cancelled=interrupted,
                           error="Pilot interrupted during launch" if interrupted else str(exc))
                cancellation_errors = state["cleanup_errors"]
                raise
        print(f"Pilot evidence: {directory}. Cancel: sudo systemctl stop {unit}", flush=True)
        last = None
        deadline = time.monotonic() + PILOT_SECONDS + RECOVERY_SECONDS + 30
        started_waiting = time.monotonic()
        while True:
            current = read_json(directory / "state.json")
            stage = current.get("stage")
            progress = (stage, current.get("target", ""), current.get("scenario", "") if stage in ("probe", "calibrate", "measure", "exercise") else "")
            if progress != last:
                last = progress
                _print_status(current, f"[{stage}] {progress[1]} {progress[2]}".rstrip(), flush=True)
            if stage in TERMINAL or stage == "cleanup-failed":
                return _print_terminal_status(directory, current, presentation_probe, on_recovery_error)
            if cancel_requested and cancel_requested():
                raise KeyboardInterrupt
            if time.monotonic() >= deadline:
                if _active_run_id(layout) != run_id:
                    final = read_json(directory / "state.json")
                    if final.get("stage") in TERMINAL or final.get("stage") == "cleanup-failed":
                        return _print_terminal_status(directory, final, presentation_probe, on_recovery_error)
                    raise BenchError("Pilot exceeded its supervision/recovery budget; ownership moved to a later run")
                raise BenchError("Pilot exceeded its supervision/recovery budget; inspect persistent evidence")
            if time.monotonic() - started_waiting > 2:
                service = host.run(["systemctl", "show", unit, "--property=ActiveState", "--value"], timeout=5).stdout.strip()
                if service in ("inactive", "failed"):
                    # ExecStopPost may have published terminal state after our earlier read.
                    recheck = read_json(directory / "state.json")
                    if recheck.get("stage") in TERMINAL or recheck.get("stage") == "cleanup-failed":
                        continue
                    if _active_run_id(layout) == run_id:
                        with _uninterruptible_recovery():
                            recover(host, layout, expected_run_id=run_id)
                    raise BenchError("Pilot unit ended before publishing completion; restoration was retried")
            time.sleep(.5)
    except BaseException as exc:
        # Never wait for PID 1 while holding the control lock needed by
        # ExecStopPost. A cancelled start job may never run ExecStopPost.
        with _uninterruptible_recovery():
            if start_requested:
                try:
                    cancellation_errors.extend(_stop_after_error(host, layout, unit, directory))
                except (BenchError, OSError, ValueError) as stop_error:
                    cancellation_errors.append(f"Pilot stop or recovery failed: {stop_error}")
            if isinstance(exc, KeyboardInterrupt):
                if cancellation_errors:
                    if on_recovery_error:
                        for error in cancellation_errors:
                            on_recovery_error(error)
                    # stderr can be redirected to the same full disk.
                    with suppress(OSError, ValueError):
                        print("Pilot interrupted. Check recovery before starting another run.", file=sys.stderr)
                        for error in cancellation_errors:
                            print(error, file=sys.stderr)
                return 130
            if cancellation_errors and isinstance(exc, Exception):
                raise BenchError(f"{exc}. Pilot cleanup: " + "; ".join(cancellation_errors)) from exc
        raise


def approved_target_digest(descriptor):
    """Canonical SHA-256 binding _session execve to begin()'s approved descriptor."""
    return hashlib.sha256(json.dumps(descriptor, sort_keys=True, separators=(",", ":")).encode("utf-8")).hexdigest()


def session_command(target, vt, record, layout=Layout(), *, directory=None, approved=None, vela_sync_test=False):
    if target not in MEASURED or type(vt) is not int or not 1 <= vt <= 63:
        raise BenchError("Invalid fixed session operation")
    props = {"Description": "Vela benchmark P0 session " + record["account_tag"],
             "PAMName": "vela-benchmark", "TTYPath": f"/dev/tty{vt}", "StandardInput": "tty-fail",
             "StandardOutput": "journal", "StandardError": "journal", "TTYReset": "yes",
             "RemainAfterExit": "yes", "UMask": "0077",
             "RuntimeMaxSec": str(PILOT_SECONDS), "TimeoutStartSec": "45", "TimeoutStopSec": "10", "KillMode": "control-group",
             "WorkingDirectory": str(layout.home), **isolation_properties(record["uid"], layout, record["private_homes"])}
    if directory is not None:
        directory = Path(directory)
        if directory.parent != layout.base / "pilots" or not re.fullmatch(r"[0-9a-f]{32}", directory.name):
            raise BenchError("Invalid owned session evidence directory")
        trusted(directory, directory=True)
        # PID 1 opens these descriptors before dropping UID. Capture launcher
        # errors even if PAM migrates the process into another journal scope.
        props["StandardOutput"] = props["StandardError"] = "append:" + str(directory / f"{target}-launch.stderr")
    # Keep exit information until our explicit stop. --collect discarded it
    # before the first poll, making a missing unit look like exit status 0.
    command = ["systemd-run", "--quiet", "--service-type=exec", "--unit=" + SESSION_UNIT, "--uid=" + ACCOUNT]
    command += [f"--property={key}={value}" for key, value in props.items()]
    session_env = {"XDG_SESSION_TYPE": "wayland", "XDG_SESSION_CLASS": "user",
                   "XDG_SEAT": "seat0", "XDG_VTNR": str(vt), "XDG_SESSION_DESKTOP": target,
                   "XDG_CURRENT_DESKTOP": measured(target).current_desktop}
    if approved is not None:
        session_env["VELA_BENCH_APPROVED"] = approved_target_digest(approved)
    command += [f"--setenv={key}={value}" for key, value in session_env.items()]
    from .model import vela_environment
    if vela_environment(vela_sync_test) and target != 'vela':
        raise BenchError('Sync-test flags may only be applied to Vela')
    return command + ["/usr/bin/python3", "-I", str(layout.helper), "_session", target] + (['--vela-sync-test'] if vela_sync_test else [])


def launch_session(host, target, vt, record, layout, directory, *, approved=None, vela_sync_test=False):
    began = int(time.time()) - 1
    try:
        host.run(session_command(target, vt, record, layout, directory=directory, approved=approved, vela_sync_test=vela_sync_test), timeout=50)
    except BenchError as exc:
        evidence={'schema':1,'status':'failed','error':str(exc),'unit':SESSION_UNIT}
        for name,command in (
            ('properties',['systemctl','show',SESSION_UNIT,'--property=LoadState','--property=ActiveState',
                           '--property=Result','--property=ExecMainCode','--property=ExecMainStatus']),
            ('journal',['journalctl','--no-pager','-b','--unit='+SESSION_UNIT,'--since=@'+str(began),'-n','30','-o','short-precise'])):
            try:
                result=host.run(command,check=False,timeout=5)
                evidence[name]=properties(result.stdout) if name=='properties' else result.stdout[-8192:]
                if result.returncode:
                    evidence[name+'_error']=getattr(result,'stderr','')[-1000:]
            except (BenchError,OSError) as diagnostic:
                evidence[name+'_error']=str(diagnostic)
        write_error = None
        try:
            atomic_json(directory / f'{target}-launch-failure.json', evidence)
        except OSError as error:
            write_error = str(error)
        code = evidence.get('properties', {}).get('ExecMainStatus', 'unavailable')
        detail = evidence.get('journal', '').strip()
        suffix = ('; session journal: ' + detail if detail else '') + (
            '; launch evidence write failed: ' + write_error if write_error else '')
        raise BenchError(f'{target} session launch failed (ExecMainStatus={code}): {exc}' + suffix) from exc


def reserve_vt(host, directory, state, layout=Layout()):
    # logind may automatically start a getty when a free VT becomes active.
    # Never vhangup a login prompt or remove a pre-existing administrator mask.
    vt = state.get("target_vt")
    if type(vt) is not int or not 1 <= vt <= 63:
        raise BenchError("Invalid reserved virtual terminal")
    for name in ("getty", "autovt"):
        unit = f"{name}@tty{vt}.service"
        info = properties(host.run(["systemctl", "show", unit, "--property=ActiveState", "--property=UnitFileState"], check=False).stdout)
        if info.get("ActiveState") not in ("inactive", "failed"):
            raise BenchError(f"Target VT is occupied by {unit}")
        # UnitFileState belongs to the loaded canonical unit, not necessarily
        # to this requested alias name. Masking getty@ttyN can make a query of
        # autovt@ttyN report masked while its own template still starts a getty.
        # Preserve explicit administrator masks, but reserve BOTH path names.
        paths=[layout.path(parent)/unit for parent in ('etc/systemd/system','run/systemd/system')]
        def masked(path):
            return ((path.is_symlink() and os.readlink(path)=='/dev/null')
                    or (not path.is_symlink() and path.is_file() and path.stat().st_size==0))
        if not any(masked(path) for path in paths):
            state["masked_units"].append(unit)
            update(directory, state, "reserve-vt")
            host.run(["systemctl", "mask", "--runtime", unit])
            if not masked(paths[1]):
                raise BenchError(f'Target VT runtime mask was not created for {unit}')
    for name in ('getty','autovt'):
        unit=f"{name}@tty{vt}.service"
        info=properties(host.run(['systemctl','show',unit,'--property=LoadState','--property=ActiveState'],check=False).stdout)
        if info.get('LoadState')!='masked' or info.get('ActiveState') not in ('inactive','failed'):
            raise BenchError(f'Target VT reservation did not hold for {unit}; refusing takeover')


def select_login_session(sessions_, uid):
    owned = [x for x in sessions_ if x.get("User") == str(uid)]
    managers = [x for x in owned if x.get("Class") in ("manager", "manager-early")]
    candidates = [x for x in owned if x not in managers]
    if len(candidates) != 1:
        raise BenchError("Expected exactly one reserved-UID login session besides its user manager")
    return candidates[0], managers


def check_profile_environment(environment, home, runtime):
    expected = {"HOME": home, "XDG_RUNTIME_DIR": runtime, "XDG_CONFIG_HOME": home + "/.config",
                "XDG_DATA_HOME": home + "/.local/share", "XDG_STATE_HOME": home + "/.local/state",
                "XDG_CACHE_HOME": home + "/.cache", "DBUS_SESSION_BUS_ADDRESS": f"unix:path={runtime}/bus"}
    for key, value in expected.items():
        actual = environment.get(key)
        if (key in ("HOME", "XDG_RUNTIME_DIR") or actual) and actual != value:
            raise BenchError(f"Unexpected {key} in session/user-manager environment")


def _process_lifetime(proc, pid, uid):
    """PID reuse must not stitch two different process lifetimes together."""
    from .resources import process_stat
    directory = proc / str(pid)
    status = (directory / "status").read_text()
    uids = next((line.split()[1:] for line in status.splitlines() if line.startswith("Uid:")), [])
    if uids != [str(uid)] * 4:
        raise BenchError("Session process does not belong to the reserved UID")
    _, start = process_stat((directory / "stat").read_text())
    return {"pid": pid, "start_ticks": start}


def _suite_identity(host, state, uid, session, manager, proc, *, final=False):
    """Identify the actual desktop processes in addition to the PAM leader."""
    target = state["target"]
    approved = state["plan"]["targets"][target]["components"]
    previous = state.get("suite_identity")
    full_inventory = previous is None or final
    result = {"uid": uid, "session_id": session["Id"],
              "leader": _process_lifetime(proc, int(session["Leader"]), uid),
              "manager": _process_lifetime(proc, manager, uid), "components": {}}
    # Hash each running executable at both ends. During the measured work
    # check only the bound PIDs so health probes never rescan the host.
    pids = host.pids(uid) if full_inventory else [p["pid"] for p in previous["components"].values()]
    names = COMPONENTS[target]
    paths = {spec["path"]: name for name in names if (spec := approved.get(name)) and spec.get("sha256")}
    if len(paths) != len(names):
        raise BenchError("Missing installed desktop component identities")
    for pid in pids:
        directory = proc / str(pid)
        try:
            path = os.readlink(directory / "exe")
            name = paths.get(path)
            if name is None:
                continue
            # Vela's supervisor shares the compositor executable and retains
            # the Wayland socket across a child crash. Bind the child itself.
            if name == "vela-compositor" and (directory / "comm").read_text().strip() == "vela-supervise":
                continue
            lifetime = _process_lifetime(proc, pid, uid)
        except (FileNotFoundError, ProcessLookupError):
            continue  # Short-lived unrelated helpers may disappear at startup.
        if name in result["components"]:
            raise BenchError(f"Ambiguous live desktop component: {name}")
        if full_inventory and file_hash(directory / "exe") != approved[name]["sha256"]:
            raise BenchError(f"Live desktop executable differs from the installed target: {name}")
        result["components"][name] = dict(lifetime, **approved[name])
    if set(result["components"]) != set(names) or (previous is not None and result != previous):
        raise BenchError("Login session, manager, compositor or shell changed during the block")
    return result


def verify_session(host, record, state, layout=Layout(), *, final=False):
    fixture = fixture_path(state)
    uid = record["uid"]
    # This frequent workload check only identifies the reserved session.
    # Takeover and recovery require a stable inventory of the entire seat.
    session, managers = select_login_session(logind_sessions(host, stable=False), uid)
    for key, value in {"Active": "yes", "Remote": "no", "Type": "wayland", "Class": "user", "Seat": "seat0",
                       "VTNr": str(state["target_vt"])}.items():
        if session.get(key) != value:
            raise BenchError(f"Session {key}: expected {value}, observed {session.get(key)}")
    runtime = layout.path(f"run/user/{uid}")
    info = runtime.stat()
    if info.st_uid != uid or stat.S_IMODE(info.st_mode) != 0o700 or not stat.S_ISSOCK((runtime / "bus").stat().st_mode):
        raise BenchError("Invalid native runtime directory/user bus")
    manager = host.run(["systemctl", "show", f"user@{uid}.service", "--property=MainPID", "--value"]).stdout.strip()
    if not manager.isdigit() or int(manager) <= 1:
        raise BenchError("Missing independent user manager")
    leader = session.get("Leader", "")
    if not leader.isdigit() or int(leader) <= 1:
        raise BenchError("Missing graphical session leader")
    # The fixture is deliberately world-readable in the host view. Prove
    # exclusion in BOTH process trees, without inspecting personal documents.
    for pid in (leader, manager):
        view = Path(f"/proc/{pid}/root")
        if (view / fixture.relative_to("/")).exists():
            raise BenchError("Synthetic personal-home fixture visible in target/user-manager namespace")
        if not (view / str(layout.home).lstrip("/") / ".pilot-profile").is_file():
            raise BenchError("Managed NSS home unavailable in target/user-manager namespace")
        raw = Path(f"/proc/{pid}/environ").read_bytes()
        environment = dict(item.decode("utf-8", errors="replace").split("=", 1) for item in raw.split(b"\0") if b"=" in item)
        check_profile_environment(environment, str(layout.home), str(runtime))
        if pid == leader:
            from .model import vela_environment
            observed = {key: environment[key] for key in vela_environment(True) if key in environment}
            if observed != runtime_environment(state.get('plan', {}), state.get('target')):
                raise BenchError('Live session runtime flags differ from the authorized profile')
    bus = f"unix:path={runtime}/bus"
    query = host.run(["setpriv", f"--reuid={uid}", f"--regid={record['gid']}", "--clear-groups", "busctl",
                      "--address=" + bus, "get-property", "org.freedesktop.systemd1",
                      "/org/freedesktop/systemd1/unit/graphical_2dsession_2etarget", "org.freedesktop.systemd1.Unit", "ActiveState"])
    if shlex.split(query.stdout) != ["s", "active"]:
        raise BenchError("The full graphical session target is not active")
    evidence = {"session": session, "manager_sessions": managers, "user_manager_pid": int(manager), "runtime": str(runtime),
            "vela_runtime_environment": observed,
            "fixture_hidden_from_both_trees": True, "graphical_session_target": "active"}
    if (state.get("campaign_block") or {}).get("block", {}).get("track"):
        evidence["identity"] = _suite_identity(host, state, uid, session, int(manager), layout.path("proc"), final=final)
    return evidence


def audit_workload_clocks(directory, target, start, end, files=None):
    """Bind all workload records, including raw load streams, to the guarded seat interval."""
    from .archive import decode_json

    def check(value):
        if isinstance(value, list):
            for item in value:
                check(item)
        elif isinstance(value, dict):
            for key, item in value.items():
                if key == "input_received_monotonic_ns" and item == 0:
                    continue  # animation frames and the initial input-ready surface
                if key == "monotonic_ns" or key.endswith("_monotonic_ns") or key == "last_submit_ns":
                    for stamp in item if isinstance(item, list) else (item,):
                        # Workspace timestamps can be encoded as decimal strings by Qt.
                        if isinstance(stamp, str) and stamp.isdecimal():
                            stamp = int(stamp)
                        if type(stamp) is not int or not start <= stamp <= end:
                            raise BenchError(f"{path.name} {key} outside the physical workload window")
                elif isinstance(item, (list, dict)):
                    check(item)

    prefixes = tuple(f"{target}-{label}" for label in
                     ("measure-", "measurements.", "desktop", "producer-", "contention-", "resources-"))
    for path in directory.iterdir():
        if not path.name.startswith(prefixes) or path.suffix not in (".json", ".jsonl"):
            continue
        if path.is_symlink() or not path.is_file() or (files is not None and path.name not in files):
            raise BenchError("Unbound physical workload evidence")
        if path.suffix == ".json":
            check(read_json(path))
        else:
            with path.open(encoding="utf-8") as stream:
                shared_clock = False
                for line in stream:
                    row = decode_json(line)
                    check(row)
                    if isinstance(row, dict) and row.get("event") == "clock":
                        shared_clock = row.get("presentation_clock_id") == row.get("monotonic_clock_id")
                    if shared_clock and isinstance(row, dict) and row.get("event") == "commit":
                        # Historical probes read CLOCK_MONOTONIC twice before logging.
                        stamp = row.get("commit_clock_ns")
                        logged = row.get("monotonic_ns")
                        if type(stamp) is not int or type(logged) is not int or not start <= stamp <= logged:
                            raise BenchError(f"{path.name} commit clock outside the physical workload window")


def audit_suite_session(directory, target, context, state, evidence_files=None, *, sampled=None):
    """Reopen physical session receipts for the unified matrix, never private fixtures."""
    from .conditions import audit_condition_readback
    from .qualification import evidence_name

    def evidence(name):
        return read_json(directory / evidence_name(name, evidence_files))

    try:
        uid = context["uid"]
        identity = state["suite_identity"]
        roles = identity["components"]
        if (type(uid) is not int or uid <= 0 or type(identity["uid"]) is not int or identity["uid"] != uid
                or state["target"] != target or state["plan"]["controlled_conditions"] is not True
                or type(state["target_vt"]) is not int or not 1 <= state["target_vt"] <= 63
                or not re.fullmatch(r"[A-Za-z0-9_-]+", identity["session_id"])
                or set(roles) != set(COMPONENTS[target])
                or len({row["pid"] for row in roles.values()}) != len(roles)
                or identity["manager"]["pid"] == identity["leader"]["pid"]):
            raise BenchError("Missing or ambiguous physical session identities")
        for process in (identity["leader"], identity["manager"], *roles.values()):
            if (type(process["pid"]) is not int or process["pid"] <= 1
                    or type(process["start_ticks"]) is not int or process["start_ticks"] <= 0):
                raise BenchError("Invalid physical process lifetime")
        for name, process in roles.items():
            spec = context["targets"][target]["components"][name]
            if (not re.fullmatch(r"[a-f0-9]{64}", process["sha256"])
                    or any(process[key] != spec[key] for key in ("path", "sha256"))):
                raise BenchError("Desktop process differs from the installed target")
        expected = {"User": str(uid), "Id": identity["session_id"], "Leader": str(identity["leader"]["pid"]),
                    "VTNr": str(state["target_vt"]), "Seat": "seat0", "Active": "yes", "Remote": "no",
                    "Class": "user", "Type": "wayland"}
        for suffix in ("session", "session-end"):
            row = evidence(f"{target}-{suffix}.json")
            if (row["identity"] != identity or row["user_manager_pid"] != identity["manager"]["pid"]
                    or row["runtime"] != f"/run/user/{uid}" or row["fixture_hidden_from_both_trees"] is not True
                    or row["graphical_session_target"] != "active" or row.get("private_slice") is not None
                    or row["vela_runtime_environment"] != runtime_environment(state["plan"], target)
                    or any(row["session"].get(key) != value for key, value in expected.items())):
                raise BenchError("Physical login session changed during the block")
        guard = evidence("input-isolation.json")
        if (context["input_policy"] != INPUT_POLICY or state["plan"]["input_policy"] != INPUT_POLICY
                or state["input_isolation_acquisition"] != "active" or guard["policy"] != INPUT_POLICY
                or guard["status"] != "released" or guard["release_verified_after_worker_exit"] is not True
                or guard["error"] is not None or guard["hotplug_events"] != []):
            raise BenchError("Physical input isolation differs from the approved policy")
        timeline = []
        sampled = sampled or SampledConditions(state["conditions_snapshot"])
        for suffix in ("conditions", "conditions-before", "conditions-after"):
            observed = evidence(f"{target}-{suffix}.json")
            audit_condition_readback(state["conditions_snapshot"], target, observed, sampled=sampled)
            if suffix == "conditions-after":
                timeline.extend((state["suite_workload_start_ns"], state["suite_workload_end_ns"]))
            timeline.extend((observed["begin_monotonic_ns"], observed["end_monotonic_ns"]))
        if (any(type(t) is not int or t <= 0 for t in timeline)
                or any(a >= b for a, b in zip(timeline, timeline[1:]))):
            raise BenchError("Physical read-backs must bracket the measurement in monotonic time")
        audit_workload_clocks(directory, target, timeline[4], timeline[5], evidence_files)
        # Older archives predate the optional kernel readings. New launchers
        # must preserve the samples even when no thermal sensor is exposed.
        if "system_activity" in state or any(name.endswith("/vela_bench/activity.py")
                                             for name in context.get("launcher_files", {})):
            from . import activity
            activity.audit(state["system_activity"], activity.PHYSICAL, bounds=timeline)
        from .idle import audit as audit_idle
        inhibitors = audit_idle(evidence(f"{target}-idle-inhibitor.json"), target, uid, timeline[0], timeline[-1])
        if state["campaign_block"]["block"]["phase"] == "overhead":
            # The resource auditor validates counters and per-process records.
            # Bind every inventory to the same login and compositor lifetimes.
            from .suite import RESOURCES
            required = {(p["pid"], p["start_ticks"])
                        for p in (identity["leader"], identity["manager"], *roles.values())}
            for label in RESOURCES:
                source = evidence(f"{target}-resources-{label}.json")
                if source["uid"] != uid or not source["samples"]:
                    raise BenchError("Resource evidence differs from the reserved session")
                for sample in source["samples"]:
                    processes = {(p["pid"], p["start_ticks"]) for p in sample["processes"]
                                 if p["classification"] == "session"}
                    if not required <= processes:
                        raise BenchError("Desktop process lifetime missing in the resource inventory")
                    guards = {(p["pid"], p["start_ticks"], p["cgroup"]) for p in sample["processes"]
                              if p["classification"] == "benchmark-guard"}
                    if guards != {(p["pid"], p["start_ticks"], p["cgroup"]) for p in inhibitors.values()}:
                        raise BenchError("Idle control is missing from the resource inventory")
    except (AttributeError, KeyError, TypeError, ValueError) as exc:
        raise BenchError("Incomplete physical desktop session evidence") from exc


def freeze_reserved_uid(host, uid):
    # Open the pidfd before reading its credentials. Even if /proc/PID is
    # reused, signaling this fd cannot target the replacement process.
    stopped = []
    for pid in host.pids(uid):
        try:
            fd = os.pidfd_open(pid)
            try:
                status = Path(f"/proc/{pid}/status").read_text()
                uids = next(line.split()[1:] for line in status.splitlines() if line.startswith("Uid:"))
                if set(map(int, uids)) == {uid}:
                    signal.pidfd_send_signal(fd, signal.SIGSTOP)
                    deadline = time.monotonic() + 2
                    while time.monotonic() < deadline:
                        current = Path(f"/proc/{pid}/status").read_text()
                        state_line = next((line for line in current.splitlines() if line.startswith("State:")), "")
                        if state_line.split()[1:2] == ["T"]:
                            stopped.append(pid)
                            break
                        time.sleep(.02)
            finally:
                os.close(fd)
        except (ProcessLookupError, FileNotFoundError):
            pass
    return stopped


def preserve_session_log(directory, state, record, layout):
    """Read only the reserved profile's fixed log, without following links.

    Called after stopping the UID and before deleting its profile. Preserve
    the first copy across repeated recovery attempts, including missing logs.
    """
    if state.get("target") != "vela":
        return
    destination = directory / "vela-session-log.json"
    if destination.exists():
        return
    evidence = {"schema": 1, "source": ".local/state/vela/vela.log", "status": "missing"}
    opened = []
    try:
        fd = os.open(layout.home, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
        opened.append(fd)
        for component in (".local", "state", "vela"):
            fd = os.open(component, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=fd)
            opened.append(fd)
        fd = os.open("vela.log", os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW, dir_fd=fd)
        opened.append(fd)
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_uid != record["uid"] or info.st_nlink != 1:
            raise BenchError("Reserved session log must be an owned regular file without hard links")
        limit = 131072
        os.lseek(fd, max(0, info.st_size - limit), os.SEEK_SET)
        raw = os.read(fd, limit)
        evidence.update(status="collected", truncated=info.st_size > limit, text=raw.decode("utf-8", errors="replace"))
    except FileNotFoundError:
        pass
    except (OSError, BenchError) as exc:
        evidence.update(status="unavailable", error=str(exc))
    finally:
        for fd in reversed(opened):
            os.close(fd)
    atomic_json(destination, evidence)


def preserve_session_stop(directory, state, evidence):
    target = state.get("target")
    if target in MEASURED and evidence is not None:
        path = directory / f"{target}-session-stop.json"
        if not path.exists():
            atomic_json(path, evidence)


def wait_session(host, record, state, directory, layout):
    deadline = time.monotonic() + 45
    last_error = "session not ready"
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            break
        try:
            return verify_session(host, record, state, layout)
        except (BenchError, OSError) as exc:
            last_error = str(exc)
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            break
        unit = properties(host.run(["systemctl", "show", SESSION_UNIT, "--property=LoadState",
            "--property=ActiveState", "--property=SubState", "--property=Result", "--property=ExecMainCode", "--property=ExecMainStatus",
            "--property=MainPID", "--property=ExecStart", "--property=InvocationID"],
            timeout=min(5, remaining), check=False).stdout)
        if (unit.get("LoadState") == "not-found" or unit.get("ActiveState") in ("inactive", "failed")
                or unit.get("SubState") == "exited"):
            known = unit.get("LoadState") != "not-found"
            atomic_json(directory / f"{state['target']}-session-exit.json", {"schema": 1, "unit": unit,
                "exit_status_available": known, "readiness_error": last_error})
            status = (f"code={unit.get('ExecMainCode')}, status={unit.get('ExecMainStatus')}, result={unit.get('Result')}"
                      if known else "unit disappeared; actual exit status unavailable")
            raise BenchError(f"{state['target']} session exited before readiness ({status}); {last_error}")
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            break
        time.sleep(min(.5, remaining))
    raise BenchError(f"Session readiness timed out: {last_error}")


def observe_session(host, record, state, layout, *, check=None):
    seconds = state["plan"]["seconds_per_target"]
    if type(seconds) is not int or not 5 <= seconds <= 120:
        raise BenchError("Pilot dwell time must be 5–120 seconds per desktop")
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if check is not None:
            check()
        verify_session(host, record, state, layout)
        time.sleep(1)


def check_input_target(input_guard, target_vt, layout):
    # The interaction thread runs concurrently with UID accounting. Avoid
    # launching session probes which would be charged to that inventory.
    input_guard.check()
    if layout.path('sys/class/tty/tty0/active').read_text().strip() != f'tty{target_vt}':
        raise BenchError("Measurement lost the active benchmark VT")


def worker(host, layout=Layout()):
    record = load_setup(host, layout)
    with control_lock(layout, wait=True):
        directory = state_directory(layout)
        state = read_json(directory / "state.json")
        if state.get("stage") != "queued":
            raise BenchError("Pilot is not queued")
        state['input_isolation_acquisition'] = 'not-started'
        input_guard = None
        idle_guard = None
        try:
            require_current_home_isolation(record)
            runtime_environment(state.get('plan', {}), 'vela')
            target_vt = state.get("target_vt")
            if type(target_vt) is not int or not 1 <= target_vt <= 63:
                raise BenchError("Invalid launch virtual terminal")
            request = state.get("campaign_block")
            suite_block = bool(request and request["block"].get("track"))
            if request:
                from .campaign import block_request
                targets = list(state["plan"]["targets"])
                calibrate = not (request.get("measurement_executed") is True and request["block"]["phase"] == "overhead")
                if (len(targets) != 1 or state["plan"].get("instrument_calibration") is not calibrate
                        or state["plan"].get("presentation_probe") is not calibrate
                        or not state["plan"].get("controlled_conditions") or state.get("fault")
                        or request != block_request(layout, state["campaign_run_id"], request["block"]["id"], targets[0])):
                    raise BenchError("Worker campaign request changed before takeover")
                if request["measurement_executed"] and request["block"]["phase"] == "scaling":
                    from .pixels import require_capture_space
                    require_capture_space(directory)
            require_no_graphical_sessions(logind_sessions(host), after_authorization=True)
            if autostart_inventory(layout) != state['plan'].get('autostart_inventory', []):
                raise BenchError('System autostart entries changed after authorization')
            state["restore_required"] = True
            update(directory, state, "takeover")
            create_fixture(state)
            if state["plan"].get("controlled_conditions"):
                if not state["display_manager_was_active"]:
                    raise BenchError("Controlled snapshot requires an initially active display manager")
                # Persist restore_required before any VT switch. ExecStopPost
                # restores the origin even if this worker dies during probing.
                update(directory, state, "snapshot")
                snapshot = snapshot_conditions(host, layout, logind_sessions(host), activate=True)
                update(directory, state, "snapshot", conditions_snapshot=snapshot)
                if state.get("campaign_run_id"):
                    from .campaign import freeze_conditions
                    freeze_conditions(layout, state["campaign_run_id"], snapshot)
                if state.get("expected_conditions") is not None:
                    from .qualification import condition_identity
                    if condition_identity(snapshot) != state["expected_conditions"]:
                        raise BenchError("Display or power conditions changed during qualification")
                # Probing may take time on a resumed DRM compositor. Never
                # stop a personal session that appeared during acquisition.
                require_no_graphical_sessions(logind_sessions(host), after_authorization=True)
                greeter_release_preflight(host, state)
            live_dm_reply = host.run(["systemctl", "show", "display-manager.service", "--property=ActiveState", "--value"], check=False)
            live_dm = live_dm_reply.stdout.strip()
            if not state["display_manager_was_active"] and (live_dm_reply.returncode or live_dm not in ("inactive", "failed")):
                raise BenchError(f"Display manager entered unexpected state ({live_dm or 'unknown'}) after authorization; refusing takeover")
            if state["display_manager_was_active"]:
                if not (state.get("conditions_snapshot") or {}).get("greeter"):
                    for row in logind_sessions(host):
                        if row.get("Class") == "greeter" and row.get("Remote") == "no" and row.get("Seat") == "seat0":
                            try:
                                user = pwd.getpwuid(int(row["User"]))
                            except (KeyError, ValueError, TypeError):
                                continue
                            if user.pw_name in ("plasmalogin", "sddm") and user.pw_uid > 0:
                                state["greeter_identity"] = {"account": user.pw_name, "uid": user.pw_uid, "gid": user.pw_gid}
                                break
                quiesce_display_manager(host, directory, state, layout)
            if state["plan"].get("controlled_conditions"):
                update(directory, state, "takeover", conditions_restore_required=True)
            reserve_vt(host, directory, state, layout)
            update(directory, state, 'takeover', input_isolation_acquisition='acquiring')
            input_guard = InputIsolation(layout, on_failure=lambda evidence:
                                         atomic_json(directory / 'input-isolation.json', evidence))
            input_guard.start()
            atomic_json(directory / "input-isolation.json", input_guard.evidence())
            update(directory, state, 'takeover', input_isolation_acquisition='active')
            # JSON object key sorting must never reorder the planned targets.
            order = state["plan"].get("target_order", list(state["plan"]["targets"]))
            diagnostic_failures = []
            for target in order:
                identity = state["plan"]["targets"][target]
                if resolve_targets([target])[target] != identity:
                    raise BenchError("Installed target identity changed after authorization")
                if autostart_inventory(layout) != state['plan'].get('autostart_inventory', []):
                    raise BenchError('System autostart entries changed before target preparation')
                update(directory, state, "prepare", target=target)
                stop_user(host, record, layout)
                reset_profile(host, record, layout)
                profile = prepare_profile(layout, record, state['plan'].get('autostart_inventory', []), target=target)
                atomic_json(directory / f"{target}-desktop-profile.json", profile)
                cursor_profile = prepare_cursor_profile(layout, record)
                atomic_json(directory / f"{target}-cursor-profile.json", cursor_profile)
                if request and request["workload"] in EXTENDED_VERSIONS:
                    from .desktop import prepare_scene
                    prepare_scene(layout, record, target=target, phase=request['block']['phase'])
                marker = layout.home / ".pilot-profile"
                marker.write_text(target + "\n")
                os.chown(marker, record["uid"], record["gid"])
                update(directory, state, "launch", target=target)
                descriptor = os.open(directory / f"{target}-launch.stderr", os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)
                os.close(descriptor)
                if any(row.get("TTY") == f"tty{target_vt}" and row.get("State") != "closing" for row in logind_sessions(host)):
                    raise BenchError(f"Target VT tty{target_vt} became occupied before launch")
                host.run(["chvt", str(target_vt)])
                options = {'vela_sync_test': True} if runtime_environment(state['plan'], target) else {}
                if suite_block:
                    from . import activity
                    state["system_activity"] = {"before-session": activity.snapshot(layout.root)}
                launch_session(host, target, target_vt, record, layout, directory, approved=identity, **options)
                evidence = wait_session(host, record, state, directory, layout)
                if suite_block:
                    state["suite_identity"] = evidence["identity"]
                atomic_json(directory / f"{target}-session.json", evidence)
                if suite_block:
                    from .idle import IdleGuard
                    idle_guard = IdleGuard(host, layout, record, directory, target)
                    idle_guard.acquire()
                if state.get("conditions_snapshot"):
                    update(directory, state, "configure", target=target)
                    sampled = SampledConditions(state["conditions_snapshot"])
                    observed = apply_conditions(host, record, layout, target, state["conditions_snapshot"], sampled=sampled)
                    atomic_json(directory / f"{target}-conditions.json", observed)
                if state.get("fault"):
                    fault_input, sysname = prepare_fault_input(host, layout, directory)
                    input_guard.allow_instrument(sysname)
                    update(directory, state, "fault", target=target, fault_injected=state["fault"], fault_uinput_sysfs=sysname)
                    if state["fault"] == "crash":
                        os.kill(os.getpid(), signal.SIGKILL)
                        raise BenchError("Crash fixture unexpectedly returned")
                    frozen = freeze_reserved_uid(host, record["uid"])
                    if not frozen:
                        raise BenchError("Hang fault could not stop any reserved-UID process")
                    update(directory, state, "fault", fault_hang_pids=frozen, fault_hang_verified=True)
                    while True:
                        signal.pause()  # PID 1's fixed 90-second worker deadline must recover it.
                update(directory, state, "observe", target=target)
                if suite_block:
                    state["system_activity"]["before-observation"] = activity.snapshot(layout.root)
                observe_session(host, record, state, layout, check=input_guard.check)
                if state["plan"].get("presentation_probe"):
                    for scenario in SCENARIOS:
                        input_guard.check()
                        verify_session(host, record, state, layout)
                        update(directory, state, "probe", target=target, scenario=scenario)
                        outcome = run_probe(host, record, directory, target, scenario, layout,
                                            physical_profile=probe_profile(state))
                        if outcome["status"] != "complete":
                            diagnostic_failures.append(f"{target}/{scenario}: {outcome.get('error', 'failed')}")
                        input_guard.check()
                        verify_session(host, record, state, layout)
                def verify_block_conditions():
                    snapshot = state["conditions_snapshot"]
                    reading = verify_conditions(host, record, layout, target, snapshot, sampled=sampled)
                    # Pre-calibration and standalone checks have no separate
                    # receipt. They can provide the only known supply state.
                    if None in snapshot["power_sources"].values():
                        state.setdefault("power_readbacks", {}).setdefault(target, []).append(reading["power_sources"])
                    return reading

                if state.get("conditions_snapshot"):
                    before = verify_block_conditions()
                def health():
                    input_guard.check()
                    if idle_guard is not None:
                        idle_guard.check()
                    verify_session(host, record, state, layout)
                    if host.run(["fgconsole"], timeout=5).stdout.strip() != str(target_vt):
                        raise BenchError("Measurement lost the active benchmark VT")
                if state["plan"].get("instrument_calibration"):
                    calibration = []
                    for condition in ("input", "input-capture", "input-delay"):
                        update(directory, state, "calibrate", target=target, scenario=condition)
                        sample = run_input(host, record, directory, target, layout, health,
                            delay=40 if condition == "input-delay" else 0,
                            physical_profile=state["conditions_snapshot"]["profile"],
                            capture_profile=state["conditions_snapshot"]["profile"] if condition == "input-capture" else None,
                            on_instrument=input_guard.allow_instrument)
                        calibration.append(sample)
                        if sample["status"] != "passed" or sample["session_accounting"]["status"] != "passed":
                            diagnostic_failures.append(f"{target}/{condition}: {sample.get('error', 'session accounting unavailable')}")
                    if calibration[0]["status"] == calibration[2]["status"] == "passed":
                        baseline = calibration[0]["metrics"]["injection_to_presentation_upper_ms"]["p50"]
                        delayed = calibration[2]["metrics"]["injection_to_presentation_upper_ms"]["p50"]
                        if delayed - baseline < 25:
                            diagnostic_failures.append(f"{target}: known 40 ms defect not distinguished by input timing")
                    atomic_json(directory / f"{target}-calibration.json", {"schema": 1, "conditions": calibration,
                        "sensitivity_minimum_difference_ms": 25, "comparative_benchmark": False})
                    before = verify_block_conditions()
                if request:
                    phase = request["block"]["phase"]
                    update(directory, state, "measure" if request["measurement_executed"] else "exercise", target=target, scenario=phase)
                    if request["measurement_executed"] and not diagnostic_failures:
                        if suite_block:
                            atomic_json(directory / f"{target}-conditions-before.json", before)
                            health()
                        workload_options = {}
                        if request["workload"] in EXTENDED_VERSIONS:
                            workload_options["on_instrument"] = input_guard.allow_instrument
                            from .desktop import run_observation as run_workload
                        else:
                            from .workloads import implementation
                            run_workload = implementation(phase).run_workload
                        workload_record = (dict(record, corpus_inventory=request["corpus_inventory"])
                                           if "corpus_inventory" in request else record)
                        if phase in ("scaling", "overhead") or request["workload"] in EXTENDED_VERSIONS:
                            workload_record = dict(workload_record,
                                measurement_conditions=state["conditions_snapshot"],
                                sampled_conditions=sampled,
                                before_input=lambda: check_input_target(input_guard, target_vt, layout),
                                output_identities=state["conditions_snapshot"]["output_identities"])
                        if suite_block:
                            state["system_activity"]["before-workload"] = activity.snapshot(layout.root)
                            state["suite_workload_start_ns"] = time.monotonic_ns()
                        measured = run_workload(host, workload_record, directory, target, layout,
                            state["conditions_snapshot"]["profile"], phase, health,
                            progress=lambda label: update(directory, state, "measure", target=target, scenario=phase + '/' + label),
                            **workload_options)
                        if suite_block:
                            state["suite_workload_end_ns"] = time.monotonic_ns()
                            state["system_activity"]["after-workload"] = activity.snapshot(layout.root)
                        if measured["status"] != "passed":
                            diagnostic_failures.append(f"{target}/{phase}: " + "; ".join(measured["failures"]))
                        after = verify_block_conditions()
                        if suite_block:
                            atomic_json(directory / f"{target}-conditions-after.json", after)
                            input_guard.check()
                            final = verify_session(host, record, state, layout, final=True)
                            atomic_json(directory / f"{target}-session-end.json", final)
                    atomic_json(directory / "block-workload.json", dict(request, status='pending'))
                if idle_guard is not None:
                    idle_guard.release()
                    idle_guard = None
                update(directory, state, "teardown", target=target)
                stopped = stop_user(host, record, layout)
                preserve_session_stop(directory, state, stopped)
                preserve_session_log(directory, state, record, layout)
                input_guard.check()
            fields = {"result": "failed" if diagnostic_failures else "passed", "lifecycle_result": "passed"}
            if diagnostic_failures:
                fields["error"] = "Presentation diagnostics failed: " + "; ".join(diagnostic_failures)
            update(directory, state, "restoring", **fields)
        except BaseException as exc:
            cause = exc
            while cause is not None:
                if isinstance(getattr(cause, "operation", None), dict):
                    atomic_json(directory / "failed-operation.json", cause.operation)
                    break
                cause = cause.__cause__
            update(directory, state, "restoring", result="failed", error=str(exc))
            raise
        finally:
            try:
                try:
                    if idle_guard is not None:
                        idle_guard.close()
                finally:
                    if input_guard is not None:
                        input_guard.close()
                        atomic_json(directory / "input-isolation.json", input_guard.evidence())
                        if input_guard.error:
                            update(directory, state, 'restoring', result='failed', error=input_guard.error)
            except BaseException as exc:
                update(directory, state, 'restoring', result='failed', error=str(exc))
                raise
            finally:
                if state.get('campaign_block'):
                    atomic_json(directory / 'block-workload.json', dict(state['campaign_block'],
                                status='passed' if state.get('result') == 'passed' else 'failed'))
    # ExecStopPost owns cleanup, including when this process is killed.


def display_manager_start_condition(host, unit, path):
    if unit not in ('sddm.service', 'plasmalogin.service'):
        raise BenchError('Invalid display-manager condition unit')
    # systemctl show prints Conditions=[unprintable] for this compound type.
    # Read the D-Bus tuple instead of relying on its human-facing formatter.
    object_path = '/org/freedesktop/systemd1/unit/' + unit.replace('.', '_2e')
    result = host.run(['busctl', '--system', '--json=short', 'get-property',
        'org.freedesktop.systemd1', object_path, 'org.freedesktop.systemd1.Unit', 'Conditions'])
    try:
        value = json.loads(result.stdout)
    except (ValueError, TypeError) as exc:
        raise BenchError('Invalid display-manager Conditions response') from exc
    if (not isinstance(value, dict) or value.get('type') != 'a(sbbsi)'
            or not isinstance(value.get('data'), list)):
        raise BenchError('Invalid display-manager Conditions signature')
    for row in value['data']:
        if (isinstance(row, list) and len(row) == 5 and row[0] == 'ConditionPathExists'
                and row[1] is False and row[2] is False and row[3] == str(path)
                and type(row[4]) is int and row[4] in (-1, 0, 1)):
            return value
    raise BenchError('Display-manager start-inhibition condition was not loaded')


def greeter_release_preflight(host, state):
    """Identify only the snapshotted greeter's login and service sessions."""
    identity = (state.get('conditions_snapshot') or {}).get('greeter') or state.get('greeter_identity')
    if identity is None:
        return None, []  # Historical snapshots and uncontrolled diagnostics.
    if (not isinstance(identity, dict) or identity.get('account') not in ('plasmalogin', 'sddm')
            or type(identity.get('uid')) is not int or identity['uid'] <= 0
            or type(identity.get('gid')) is not int or identity['gid'] < 0):
        raise BenchError('Invalid snapshotted greeter account')
    try:
        named = pwd.getpwnam(identity['account'])
        numbered = pwd.getpwuid(identity['uid'])
    except KeyError as exc:
        raise BenchError('Snapshotted greeter account disappeared') from exc
    expected = (identity['account'], identity['uid'], identity['gid'])
    if any((user.pw_name, user.pw_uid, user.pw_gid) != expected for user in (named, numbered)):
        raise BenchError('Snapshotted greeter account identity changed')
    sessions_ = logind_sessions(host)
    require_no_graphical_sessions(sessions_, after_authorization=True)
    greeters, blocked = [], []
    for row in sessions_:
        if row.get('User') != str(identity['uid']):
            continue
        if (row.get('Class') in ('manager', 'manager-early') and row.get('Service') == 'systemd-user'
                and row.get('Type') == 'unspecified' and row.get('Remote') == 'no'
                and row.get('Seat') == '' and row.get('TTY') == '' and row.get('VTNr') == '0'):
            continue  # pam_systemd registers user@UID.service itself with logind.
        session_id = row.get('Id', '')
        if (row.get('Class') == 'greeter' and row.get('Remote') == 'no' and row.get('Seat') == 'seat0'
                and re.fullmatch(r'[A-Za-z0-9_-]+', session_id)
                and row.get('Scope') == f'session-{session_id}.scope'):
            greeters.append(row)
        else:
            blocked.append({key: row.get(key, 'unknown') for key in ('Id', 'Class', 'Type', 'Service', 'Scope')})
    if blocked:
        raise BenchError('Snapshotted greeter UID has an unexpected session: ' + json.dumps(blocked))
    return identity, greeters


def stop_greeter_manager(host, directory, state, layout):
    """Release the greeter's session scopes and services outside its DM cgroup."""
    identity, greeters = greeter_release_preflight(host, state)
    if identity is None:
        return
    active = host.run(['systemctl', 'show', 'display-manager.service', '--property=ActiveState', '--value']).stdout.strip()
    if active not in ('inactive', 'failed'):
        raise BenchError('Greeter user-manager release requires a stopped display manager')
    evidence = dict(identity, status='stopping', sessions=[{key: row[key] for key in ('Id', 'Scope')} for row in greeters])
    update(directory, state, state['stage'], greeter_user_release=evidence)
    atomic_json(directory / 'greeter-user-release.json', evidence)
    for row in greeters:
        # PAM helpers can remain in their logind scope after the DM cgroup is
        # killed. Stopping user@ alone leaves those sessions and DRM VTs alive.
        unit = f"session-{row['Id']}.scope"
        command = ['systemctl', 'stop', unit]
        result = host.run(command, check=False, timeout=45)
        observed = properties(host.run(['systemctl', 'show', unit, '--property=ActiveState', '--property=LoadState'], timeout=5).stdout)
        if result.returncode and not (result.returncode == 5 and observed == {'ActiveState': 'inactive', 'LoadState': 'not-found'}):
            from .host import HostOperationError
            raise HostOperationError(command, result.returncode, result.stdout, result.stderr)
        if observed.get('ActiveState') not in ('inactive', 'failed'):
            raise BenchError('Greeter logind scope remained active after stop')
    uid = identity['uid']
    host.run(['systemctl', 'stop', f'user@{uid}.service', f'user-runtime-dir@{uid}.service'], timeout=45)
    if host.pids(uid) or layout.path(f'run/user/{uid}').exists():
        raise BenchError('Greeter UID still has processes or runtime state after stop')
    evidence['status'] = 'released'
    update(directory, state, state['stage'])
    atomic_json(directory / 'greeter-user-release.json', evidence)


def _manager_exit_state(host, unit):
    """Allow an in-flight stop to settle without acting on a transitional state."""
    for attempt in range(6):
        active = host.run(['systemctl', 'show', unit, '--property=ActiveState', '--value'], timeout=5).stdout.strip()
        if active != 'deactivating' or attempt == 5:
            return active
        time.sleep(.1)


def quiesce_display_manager(host, directory, state, layout, *, restarting=False):
    """Freeze authentication before the final session check and DM teardown.

    Freeze the cgroup before verifying no personal session opened. SIGSTOP
    keeps it paused while thawing systemd's freezer, then SIGKILL and stop.
    ExecStopPost owns mask removal/thaw even if this worker is interrupted.
    """
    stage = "restoring" if restarting else "takeover"
    greeter_release_preflight(host, state)
    unit = host.run(['systemctl', 'show', 'display-manager.service', '--property=Id', '--value']).stdout.strip()
    if unit not in ('sddm.service', 'plasmalogin.service'):
        raise BenchError('Display manager has no reviewed authentication-quiescence adapter')
    mask = layout.path('run/systemd/system') / unit
    override = mask.parent / (unit + '.d') / '99-vela-benchmark-quiescence.conf'
    mask.parent.mkdir(parents=True, exist_ok=True)
    trusted(mask.parent, directory=True)
    if mask.exists() or mask.is_symlink():
        raise BenchError('Unowned display-manager runtime override exists')
    if override.exists() or override.is_symlink():
        raise BenchError('Unowned display-manager restart override exists')
    # Keep the active unit loadable until it has been thawed and stopped.
    # A missing, root-owned pilot marker inhibits new start jobs (including
    # dependency-triggered starts) throughout the stop-to-mask transition.
    start_condition = directory / 'display-manager-start-blocked'
    if start_condition.exists() or start_condition.is_symlink():
        raise BenchError('Display-manager start-inhibition marker unexpectedly exists')
    created_override_directory = not override.parent.exists()
    override.parent.mkdir(exist_ok=True)
    trusted(override.parent, directory=True)
    guard = {'unit': unit, 'mask_requested': False, 'status': 'freezing',
             'start_condition': str(start_condition),
             'restart_override_requested': True, 'created_override_directory': created_override_directory}
    update(directory, state, stage, display_manager_quiescence=guard)
    # Write the complete override to a temporary file and publish it atomically
    # without overwriting an existing file so a crash cannot leave a 0-byte drop-in.
    fd, temporary = tempfile.mkstemp(prefix='.quiescence-', dir=override.parent)
    try:
        with os.fdopen(fd, 'w', encoding='utf-8') as stream:
            stream.write(f'[Unit]\nConditionPathExists={start_condition}\n[Service]\nRestart=no\n')
            stream.flush()
            os.fsync(stream.fileno())
        os.link(temporary, override)
        parent = os.open(override.parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(parent)
        finally:
            os.close(parent)
    finally:
        Path(temporary).unlink(missing_ok=True)
    host.run(['systemctl', 'daemon-reload'])
    if host.run(['systemctl','show',unit,'--property=Restart','--value']).stdout.strip() != 'no':
        raise BenchError('Display-manager automatic restart could not be inhibited')
    guard['conditions'] = display_manager_start_condition(host, unit, start_condition)
    update(directory, state, stage)
    try:
        host.run(['systemctl', 'freeze', unit], timeout=15)
        if host.run(['systemctl', 'show', unit, '--property=FreezerState', '--value']).stdout.strip() != 'frozen':
            raise BenchError('Display-manager authentication did not freeze')
    except (BenchError, OSError) as exc:
        # A rejecting greeter can exit while Restart=no is in force. Only
        # during recovery, release its remaining scopes under the start
        # inhibitor without signalling a replacement or claiming a clean stop.
        if not restarting:
            raise
        try:
            active = _manager_exit_state(host, unit)
        except (BenchError, OSError) as error:
            raise BenchError(f"{exc}. Cannot verify display-manager exit: {error}") from error
        if active not in ('inactive', 'failed'):
            raise
        guard['exit_before_freeze'] = {'state': active, 'error': str(exc)}
        require_no_graphical_sessions(logind_sessions(host), after_authorization=True)
        stop_greeter_manager(host, directory, state, layout)
        return
    # Do not mask/reload the frozen unit: on plasmalogin systemd can lose
    # its unit reference, making both thaw and kill/stop fail.
    require_no_graphical_sessions(logind_sessions(host), after_authorization=True)
    guard['stop_requested'] = True
    update(directory, state, stage)
    host.run(['systemctl', 'kill', '--kill-whom=all', '--signal=SIGSTOP', unit], timeout=10)
    # SIGSTOP is already pending on every greeter process. Unfreeze while
    # the unit remains resolvable, then kill and stop it. The missing-path
    # condition prevents fresh activations even if the service exits before
    # the runtime mask becomes effective.
    host.run(['systemctl', 'thaw', unit], timeout=15)
    if host.run(['systemctl', 'show', unit, '--property=FreezerState', '--value']).stdout.strip() != 'running':
        raise BenchError('Display-manager authentication did not thaw')
    host.run(['systemctl', 'kill', '--kill-whom=all', '--signal=SIGKILL', unit], timeout=10)
    host.run(['systemctl', 'stop', 'display-manager.service'], timeout=45)
    if host.run(['systemctl', 'show', unit, '--property=ActiveState', '--value']).stdout.strip() not in ('inactive','failed'):
        raise BenchError('Quiesced display manager did not stop')
    stop_greeter_manager(host, directory, state, layout)
    if restarting:
        # The missing-path condition remains in force until the caller
        # releases it for the immediate restart. No desktop will run here.
        return
    # Mask only after the service is stopped; reloading a frozen unit is the
    # plasmalogin.service failure that originally aborted the campaign.
    guard['mask_requested'] = True
    update(directory, state, 'takeover')
    mask.symlink_to('/dev/null')
    host.run(['systemctl', 'daemon-reload'])
    if host.run(['systemctl', 'show', unit, '--property=LoadState', '--value']).stdout.strip() != 'masked':
        raise BenchError('Display-manager runtime mask was not loaded')
    guard['status'] = 'stopped'
    update(directory, state, 'takeover')


@contextmanager
def _recovery_evidence(state, name):
    """Report lost evidence without blocking independent restoration steps.

    Only wrap writes. Ownership checks and intent recorded before stopping a
    greeter or resetting a rate limit must still succeed before acting.
    """
    try:
        yield
    except (OSError, ValueError, BenchError) as exc:
        state.setdefault("cleanup_errors", []).append(f"Cannot save {name}: {exc}")


def release_display_manager_quiescence(host, directory, state, layout):
    guard = state.get('display_manager_quiescence')
    if not guard or guard.get('status') == 'released':
        return
    unit = guard.get('unit')
    if unit not in ('sddm.service','plasmalogin.service'):
        raise BenchError('Invalid owned display-manager quiescence unit')
    mask = layout.path('run/systemd/system') / unit
    override = mask.parent / (unit + '.d') / '99-vela-benchmark-quiescence.conf'
    # Thaw before unlinking drop-ins and calling daemon-reload: reloading a
    # frozen plasmalogin unit can make systemd lose its unit reference.
    if not guard.get('mask_requested'):
        active = host.run(['systemctl', 'show', unit, '--property=ActiveState', '--value']).stdout.strip()
        if active in ('active', 'activating', 'reloading', 'deactivating'):
            host.run(['systemctl', 'thaw', unit], timeout=15)
            if guard.get('stop_requested'):
                host.run(['systemctl', 'kill', '--kill-whom=all', '--signal=SIGCONT', unit], timeout=10)
            if host.run(['systemctl', 'show', unit, '--property=FreezerState', '--value']).stdout.strip() != 'running':
                raise BenchError('Display-manager authentication remained frozen during recovery')
    if guard.get('mask_requested') and (mask.exists() or mask.is_symlink()):
        if not mask.is_symlink() or os.readlink(mask) != '/dev/null' or mask.lstat().st_uid != os.geteuid():
            raise BenchError('Owned display-manager mask changed; refusing removal')
        mask.unlink()
    if guard.get('restart_override_requested') and (override.exists() or override.is_symlink()):
        trusted(override)
        condition = guard.get('start_condition')
        if condition is not None and condition != str(directory / 'display-manager-start-blocked'):
            raise BenchError('Owned display-manager start condition changed; refusing removal')
        expected = (f'[Unit]\nConditionPathExists={condition}\n' if condition else '') + '[Service]\nRestart=no\n'
        if override.read_text() != expected:
            raise BenchError('Owned display-manager restart override changed; refusing removal')
        override.unlink()
        if guard.get('created_override_directory') and not any(override.parent.iterdir()):
            override.parent.rmdir()
    host.run(['systemctl', 'daemon-reload'])
    guard['status'] = 'released'
    with _recovery_evidence(state, "display-manager release"):
        update(directory, state, 'restoring')


def _release_for_recovery(host, directory, state, layout):
    """Retry a transient thaw or reload failure before giving up on login."""
    try:
        release_display_manager_quiescence(host, directory, state, layout)
    except (BenchError, OSError) as exc:
        # Recheck ownership and freezer state on retry. Never start a manager
        # while its guard may still be in effect, even on the fallback path.
        state.setdefault("cleanup_errors", []).append(f"Display-manager release failed: {exc}")
        release_display_manager_quiescence(host, directory, state, layout)


def restore_display_manager(host, directory, state):
    """Retry one rate-limited start only after a verified clean stop.

    Short qualification cases can exhaust an installed manager's start
    budget without any manager crash. Never reset a pre-existing failure or
    keep resetting a genuinely failing service. Do not change host limits.
    """
    def observe():
        return properties(host.run(["systemctl", "show", "display-manager.service",
            "--property=ActiveState", "--property=Result"], timeout=5, check=False).stdout)
    before = observe()
    evidence = {"schema": 1, "before": before, "rate_limit_reset": False, "status": "pending"}
    path = directory / "display-manager-recovery.json"
    with _recovery_evidence(state, path.name):
        atomic_json(path, evidence)
    try:
        if before.get("ActiveState") != "active":
            try:
                host.run(["systemctl", "start", "display-manager.service"], timeout=45)
            except BenchError as exc:
                blocked = observe()
                evidence.update(first_error=str(exc), blocked=blocked)
                allowed_before = ({"ActiveState": "inactive", "Result": "success"},)
                if (state.get("display_manager_quiescence") or {}).get("stop_requested"):
                    allowed_before = (*allowed_before, {"ActiveState": "failed", "Result": "signal"})
                reset_state = state.get("display_manager_rate_limit_reset")
                resuming_pending = (reset_state == "pending"
                                    and before == {"ActiveState": "failed", "Result": "start-limit-hit"})
                if (not resuming_pending and (before not in allowed_before or reset_state)) or (
                        blocked.get("Result") != "start-limit-hit" or blocked.get("ActiveState") != "failed"):
                    raise
                # Persist pending before issuing reset-failed so an interruption
                # before reset-failed can still resume once, then mark complete.
                update(directory, state, "restoring", display_manager_rate_limit_reset="pending")
                evidence["rate_limit_reset"] = True
                with _recovery_evidence(state, path.name):
                    atomic_json(path, evidence)
                host.run(["systemctl", "reset-failed", "display-manager.service"], timeout=5)
                with _recovery_evidence(state, "display-manager rate limit reset"):
                    update(directory, state, "restoring", display_manager_rate_limit_reset=True)
                host.run(["systemctl", "start", "display-manager.service"], timeout=45)
        evidence["status"] = "passed"
    except (BenchError, OSError) as exc:
        evidence.update(status="failed", error=str(exc))
        raise
    finally:
        with _recovery_evidence(state, path.name):
            atomic_json(path, evidence)


def restore_hardware_conditions(host, layout, directory, state, record):
    """Restore the exact snapshot; restart a rejecting greeter at most once.

    A successful systemd start does not imply a working DRM greeter. For
    example, amdgpu can reject KWin's chosen RA24 framebuffer format. A native
    SetConfig failure or exhausted output-announcement deadline permits this
    recovery, never another mode,
    backend, benchmark environment or an occupied personal desktop.
    """
    first = restore_conditions(host, layout, state["conditions_snapshot"], lambda: logind_sessions(host))
    path = directory / "conditions-recovery.json"
    evidence = read_json(path) if path.exists() else {"schema": 1, "attempts": [], "greeter_restart": False,
                                                    "attempt_count": 0}
    if (not isinstance(evidence, dict) or not isinstance(evidence.get("attempts"), list)
            or type(evidence.get("attempt_count")) is not int):
        raise BenchError("Invalid hardware recovery evidence")
    def save_attempt(result):
        evidence["attempts"].append(result)
        evidence["attempt_count"] += 1
        # Keep the original failure/restart evidence and the latest recovery
        # attempts, including across explicit recover invocations.
        evidence["attempts"] = evidence["attempts"][:2] + evidence["attempts"][2:][-6:]
        atomic_json(path, evidence)
    save_attempt(first)
    if (first["status"] == "passed" or not first.get("output_restart_eligible")
            or not state["display_manager_was_active"] or state.get("output_greeter_restart")):
        return first

    def require_reserved_uid_stopped():
        if host.pids(record["uid"]) or layout.path(f"run/user/{record['uid']}").exists():
            raise BenchError("Greeter restart withheld: reserved UID still has processes/runtime state")

    fallback_guard = None
    try:
        require_no_graphical_sessions(logind_sessions(host), after_authorization=True)
        require_reserved_uid_stopped()
        # Durable before stopping: interrupted recovery must not create a
        # repeated restart loop on subsequent recover invocations.
        update(directory, state, "restoring", output_greeter_restart=True)
        evidence["greeter_restart"] = True
        atomic_json(path, evidence)
        previous = state.get("display_manager_quiescence")
        quiescence_failed = False
        try:
            quiesce_display_manager(host, directory, state, layout, restarting=True)
        except (BenchError, OSError):
            quiescence_failed = True
            raise
        finally:
            guard = state.get("display_manager_quiescence")
            if guard is not previous:
                # Never leave login frozen when an opening session makes the
                # restart ineligible. Release the override before any fallback.
                try:
                    _release_for_recovery(host, directory, state, layout)
                except (BenchError, OSError) as release:
                    if not quiescence_failed:
                        raise
                    # Preserve the pending stop error and withhold fallback.
                    first["errors"].append(f"Display-manager release failed: {release}")
                else:
                    fallback_guard = guard
        occupants = logind_sessions(host)
        # A positive refusal from either check is final for this attempt.
        # A fallback must never bypass it or retry a failed start.
        fallback_guard = None
        require_no_graphical_sessions(occupants, after_authorization=True)
        require_reserved_uid_stopped()
        restore_display_manager(host, directory, state)
        # Resolve the new greeter's credentials/socket and all physical modes
        # afresh. Do not reuse the old process environment or backend mode IDs.
        second = restore_conditions(host, layout, state["conditions_snapshot"], lambda: logind_sessions(host))
        save_attempt(second)
        return second
    except (BenchError, OSError) as exc:
        evidence["restart_error"] = str(exc)
        first["errors"].append("Output greeter recovery: " + str(exc))
        if fallback_guard is not None and not isinstance(exc, _GraphicalSessionPresent):
            # A refused/failed greeter release must not leave an initially
            # active login manager off. This does not qualify restoration.
            try:
                if not fallback_guard.get("stop_requested"):
                    # The manager can exit anywhere after Restart=no, even
                    # before freeze or while we release the override. Never
                    # signal or start a service we cannot confirm has exited.
                    active = _manager_exit_state(host, fallback_guard["unit"])
                    if active not in ("inactive", "failed"):
                        return first
                try:
                    occupants = logind_sessions(host)
                except (BenchError, OSError):
                    # Preserve the last-resort login start if logind became
                    # unreadable after our own stop. A spontaneous exit
                    # still requires a positively verified empty seat.
                    if not fallback_guard.get("stop_requested"):
                        raise
                else:
                    require_no_graphical_sessions(occupants, after_authorization=True)
                require_reserved_uid_stopped()
                restore_display_manager(host, directory, state)
                evidence['display_manager_fallback'] = 'started'
                if isinstance(state.get('greeter_user_release'), dict) and state['greeter_user_release'].get('status') == 'stopping':
                    state['greeter_user_release']['status'] = 'fallback-restarted'
                    update(directory, state, 'restoring')
            except (BenchError, OSError) as error:
                evidence['display_manager_fallback'] = 'failed'
                first['errors'].append('Display manager fallback: ' + str(error))
        return first
    finally:
        with _recovery_evidence(state, path.name):
            atomic_json(path, evidence)


def preserve_input_release(directory, state):
    if not state.get('plan', {}).get('input_policy'):
        return
    path = directory / 'input-isolation.json'
    if path.exists():
        guard = read_json(path)
        if not isinstance(guard, dict):
            raise BenchError('Invalid physical-input recovery evidence')
    elif state.get('input_isolation_acquisition') == 'not-started':
        # The acquiring marker is persisted before opening any evdev node.
        # Early takeover failures therefore have a positive no-acquisition
        # receipt, rather than being confused with lost release evidence.
        guard = {'policy': state['plan']['input_policy'], 'devices': {}, 'error': None,
                 'status': 'released', 'acquisition_attempted': False,
                 'release_method': 'not-acquired-before-worker-exit'}
    else:
        return  # Missing evidence after a possible acquisition still blocks continuation.
    guard['release_verified_after_worker_exit'] = True
    if guard.get('status') == 'active':
        guard.update(status='released', release_method='worker-process-exit')
    atomic_json(path, guard)


def recover(host, layout=Layout(), *, expected_run_id=None):
    record = load_setup(host, layout)
    with control_lock(layout):
        directory = state_directory(layout)
        if expected_run_id is not None and directory.name != expected_run_id:
            return
        trusted(directory / "state.json")
        state = read_json(directory / "state.json")
        if (not isinstance(state, dict) or state.get("schema") != 1 or state.get("run_id") != directory.name
                or type(state.get("restore_required")) is not bool
                or type(state.get("display_manager_was_active")) is not bool):
            raise BenchError("Invalid or mismatched pilot state")
        if state.get("stage") in TERMINAL:
            return
        errors = state["cleanup_errors"] = []
        if os.environ.get("SERVICE_RESULT"):
            state["supervision"] = {key: os.environ.get(key) for key in ("SERVICE_RESULT", "EXIT_CODE", "EXIT_STATUS")}
            if (os.environ.get('SERVICE_RESULT') != 'timeout'
                    and os.environ.get('EXIT_STATUS') in ('TERM', 'SIGTERM', '15')):
                state['operator_cancelled'] = True
        if state.get("result") == "pending":
            state.update(result="failed", error="Pilot interrupted before completing its declared work")
        if state.get("boot_id") and state["boot_id"] != Path("/proc/sys/kernel/random/boot_id").read_text().strip():
            # Runtime units/masks vanished at boot. Do not apply an old VT or
            # display-manager snapshot to the new login environment.
            state.update(restore_required=False, masked_units=[], result="failed", error="Host rebooted during pilot")
            state.pop('display_manager_quiescence', None)
            if state.pop('fault_uinput_sysfs', None):
                state['fault_uinput_cleanup'] = 'not-applicable-reboot'
        with _recovery_evidence(state, "recovery state"):
            update(directory, state, "restoring")
        # ExecStopPost runs after the worker and its children have exited.
        try:
            preserve_input_release(directory, state)
        except (BenchError, OSError, ValueError) as exc:
            errors.append(str(exc))
        stopped = False
        try:
            released = stop_user(host, record, layout)
            try:
                # Leave the profile for a retry if its evidence cannot be saved.
                preserve_session_stop(directory, state, released)
                preserve_session_log(directory, state, record, layout)
                reset_profile(host, record, layout)
            except (BenchError, OSError) as exc:
                errors.append(f"Reserved profile cleanup failed: {exc}")
                # Unknown mount state or a full filesystem can prevent profile
                # reset after a verified stop. Recheck the UID before allowing login.
                user = check_account(record, host, layout)
                if host.pids(user.pw_uid) or layout.path(f"run/user/{user.pw_uid}").exists():
                    raise BenchError("Reserved UID regained processes/runtime state")
            stopped = True
        except (BenchError, OSError) as exc:
            errors.append(str(exc))
        if state.get("fault_uinput_sysfs"):
            sysname = state["fault_uinput_sysfs"]
            if not re.fullmatch(r"/sys/devices/virtual/input/input[0-9]+", sysname):
                state["fault_uinput_cleanup"] = "failed"
                errors.append("Invalid owned fault-input device identity")
            else:
                deadline = time.monotonic() + 2
                while Path(sysname).exists() and time.monotonic() < deadline:
                    time.sleep(.05)
                state["fault_uinput_cleanup"] = "failed" if Path(sysname).exists() else "passed"
                if state["fault_uinput_cleanup"] != "passed":
                    errors.append("Fault recovery left its virtual input device registered")
        try:
            fixture = fixture_path(state)
            if fixture.is_symlink():
                raise BenchError("Invalid symlink fixture cleanup path")
            (fixture / "sentinel").unlink(missing_ok=True)
            if fixture.exists():
                fixture.rmdir()
        except (BenchError, OSError) as exc:
            errors.append(str(exc))
        if state.get("restore_required"):
            greeter_stopped = True
            greeter_release = state.get('greeter_user_release') or {}
            if greeter_release.get('status') == 'stopping':
                try:
                    stop_greeter_manager(host, directory, state, layout)
                except (BenchError, OSError) as exc:
                    errors.append(str(exc))
                    greeter_stopped = False
            elif greeter_release.get('status') == 'fallback-restarted':
                # The display manager was restarted after a failed greeter release;
                # verify the old greeter scopes vanished without stopping the new DM.
                for item in greeter_release.get('sessions', []):
                    scope = item.get('Scope', '')
                    if re.fullmatch(r'session-[A-Za-z0-9_-]+\.scope', scope):
                        try:
                            active = host.run(['systemctl', 'show', scope, '--property=ActiveState', '--value'], timeout=5, check=False).stdout.strip()
                            if active not in ('inactive', 'failed', ''):
                                errors.append(f'Previous greeter scope still active: {scope}')
                                greeter_stopped = False
                        except (BenchError, OSError) as exc:
                            errors.append(str(exc))
                            greeter_stopped = False
            try:
                _release_for_recovery(host, directory, state, layout)
            except (BenchError, OSError) as exc:
                errors.append(str(exc))
                stopped = False
            if state["display_manager_was_active"]:
                if stopped:
                    try:
                        restore_display_manager(host, directory, state)
                        if (isinstance(state.get('greeter_user_release'), dict)
                                and state['greeter_user_release'].get('status') == 'stopping'):
                            state['greeter_user_release']['status'] = 'fallback-restarted'
                            update(directory, state, 'restoring')
                    except (BenchError, OSError) as exc:
                        errors.append(str(exc))
                else:
                    errors.append("Display manager restart withheld: reserved UID was not fully stopped")
            if state.get("conditions_snapshot") and state.get("conditions_restore_required", True):
                if stopped and greeter_stopped:
                    try:
                        state["conditions_restore"] = restore_hardware_conditions(host, layout, directory, state, record)
                        errors.extend(state["conditions_restore"]["errors"])
                    except (BenchError, OSError, KeyError, ValueError) as exc:
                        errors.append("Hardware restoration failed: " + str(exc))
                else:
                    try:
                        partial = restore_non_output_conditions(host, state["conditions_snapshot"])
                        state["conditions_restore"] = partial
                        errors.extend(partial["errors"])
                    except (BenchError, OSError, KeyError, ValueError) as exc:
                        errors.append("Brightness/power restoration failed: " + str(exc))
            try:
                observed = host.run(["systemctl", "show", "display-manager.service", "--property=ActiveState", "--value"], timeout=5, check=False).stdout.strip()
                expected = "active" if state["display_manager_was_active"] else "inactive"
                if observed != expected and not (expected == "inactive" and observed == "failed"):
                    errors.append(f"Display manager restoration mismatch: {observed}")
            except (BenchError, OSError) as exc:
                errors.append(str(exc))
            try:
                origin_vt = state.get("origin_vt")
                if type(origin_vt) is not int or not 1 <= origin_vt <= 63:
                    raise BenchError("Invalid originating virtual terminal")
                restored_vt = False
                vt_deadline = time.monotonic() + 2
                while True:
                    host.run(["chvt", str(origin_vt)], timeout=5)
                    if host.run(["fgconsole"], timeout=5).stdout.strip() == str(origin_vt):
                        restored_vt = True
                        break
                    if time.monotonic() >= vt_deadline:
                        break
                    time.sleep(.1)
                if not restored_vt:
                    errors.append("Originating TTY was not restored")
            except (BenchError, OSError) as exc:
                errors.append(str(exc))
        masks = state.get("masked_units", [])
        if not isinstance(masks, list):
            errors.append("Invalid owned VT mask list")
        elif masks:
            target_vt = state.get("target_vt")
            if type(target_vt) is not int or not 1 <= target_vt <= 63:
                errors.append("Invalid owned VT mask terminal")
            else:
                owned_units = (f"getty@tty{target_vt}.service", f"autovt@tty{target_vt}.service")
                if any(unit not in owned_units for unit in masks):
                    errors.append("Invalid owned VT mask")
                # Execute only reconstructed unit names, never strings from JSON.
                for unit in owned_units:
                    if unit in masks:
                        try:
                            host.run(["systemctl", "unmask", "--runtime", unit], timeout=5)
                        except (BenchError, OSError) as exc:
                            errors.append(str(exc))
        # The coordinator may observe a terminal state immediately. Publish
        # it only after the final journal append has succeeded.
        stage = "cleanup-failed" if errors else "done" if state.get("result") == "passed" else "failed"
        with _recovery_evidence(state, "recovery outcome"):
            _pilot_event(directory, stage, cleanup_errors=errors)
            if not errors:
                atomic_json(directory / "state.json", dict(state, stage=stage))
        if errors:
            with _recovery_evidence(state, "cleanup failure"):
                atomic_json(directory / "state.json", dict(state, stage="cleanup-failed"))
            raise BenchError("Pilot restoration failed: " + "; ".join(errors))


def desktop_environment(target, user, inherited, *, vela_sync_test=False):
    if os.getuid() != user.pw_uid or os.geteuid() != user.pw_uid or user.pw_uid == 0 or user.pw_name != ACCOUNT:
        raise BenchError("Desktop entry may only execute as the reserved unprivileged account")
    required = {"XDG_SESSION_ID", "XDG_SEAT", "XDG_VTNR"}
    if not required <= inherited.keys() or inherited["XDG_SEAT"] != "seat0":
        raise BenchError("Missing PAM/logind session environment")
    runtime = f"/run/user/{user.pw_uid}"
    environment = {"PATH": "/usr/local/bin:/usr/bin:/bin", "LANG": "C.UTF-8", "HOME": user.pw_dir,
                   "USER": ACCOUNT, "LOGNAME": ACCOUNT, "SHELL": user.pw_shell,
                   "XDG_CONFIG_HOME": user.pw_dir + "/.config", "XDG_DATA_HOME": user.pw_dir + "/.local/share",
                   "XDG_STATE_HOME": user.pw_dir + "/.local/state", "XDG_CACHE_HOME": user.pw_dir + "/.cache",
                   "XDG_DATA_DIRS": "/usr/local/share:/usr/share", "XDG_CONFIG_DIRS": "/etc/xdg",
                   "XDG_RUNTIME_DIR": runtime, "DBUS_SESSION_BUS_ADDRESS": f"unix:path={runtime}/bus",
                   "XDG_SESSION_TYPE": "wayland", "XDG_SESSION_CLASS": "user", "XDG_SESSION_DESKTOP": target,
                   "XDG_CURRENT_DESKTOP": measured(target).current_desktop}
    environment.update({key: inherited[key] for key in required})
    environment.update(cursor_environment(Path(user.pw_dir)))
    from .model import vela_environment
    flags = vela_environment(vela_sync_test)
    if flags and target != 'vela':
        raise BenchError('Sync-test flags may only be applied to Vela')
    environment.update(flags)
    return environment


def launcher_main(argv=None):
    parser = argparse.ArgumentParser(description="Fixed-operation Vela benchmark P0 launcher")
    sub = parser.add_subparsers(dest="command", required=True)
    live = sub.add_parser("session-test")
    live.add_argument("--target", action="append", choices=MEASURED)
    live.add_argument("--seconds", type=int, default=30)
    live.add_argument("--yes", action="store_true")
    live.add_argument("--probe", action="store_true")
    live.add_argument("--conditions", action="store_true")
    live.add_argument("--calibrate", action="store_true")
    for name in ("recover", "_pilot", "_recover", "results"):
        sub.add_parser(name)
    campaign_results = sub.add_parser("campaign-results")
    campaign_results.add_argument("--run-id")
    campaign_results.add_argument("--execution-id")
    child = sub.add_parser("_session")
    child.add_argument("target", choices=MEASURED)
    sub.add_parser("_resource-workload")
    capture = sub.add_parser("_capture")
    capture.add_argument("target", choices=MEASURED)
    capture.add_argument("primary")
    capture.add_argument("--one", action="store_true")
    qualify = sub.add_parser("qualify")
    qualify.add_argument("--target", action="append", choices=MEASURED)
    qualify.add_argument("--yes", action="store_true")
    campaign = sub.add_parser("campaign")
    campaign.add_argument("--case", choices=("calibrate", "all", "calibration", "crash", "hang", "observe", "suite"), default="calibrate")
    campaign.add_argument("--target", action="append", choices=MEASURED)
    campaign_ids = campaign.add_mutually_exclusive_group()
    campaign_ids.add_argument("--resume")
    campaign_ids.add_argument("--run-id")
    campaign.add_argument("--execution-id")
    campaign.add_argument("--yes", action="store_true")
    campaign.add_argument("--fast", action="store_true")
    campaign.add_argument("--seed", type=int, default=0)
    campaign.add_argument("--exercise", action="store_true")
    from .model import MEASUREMENTS
    campaign.add_argument("--phase", action="append", choices=MEASUREMENTS)
    for command in (live, campaign, child):
        command.add_argument('--vela-sync-test', action='store_true')
    args = parser.parse_args(argv)
    host = Host()
    try:
        if args.command == "_resource-workload":
            user = pwd.getpwnam(ACCOUNT)
            if os.getuid() != user.pw_uid or os.geteuid() != user.pw_uid or user.pw_uid == 0:
                raise BenchError("Local workload requires reserved unprivileged UID")
            check_profile_environment(os.environ, user.pw_dir, f"/run/user/{user.pw_uid}")
            from .resources import hash_client
            print(json.dumps(hash_client()), flush=True)
            return 0
        if args.command == "_capture":
            user = pwd.getpwnam(ACCOUNT)
            if os.getuid() != user.pw_uid or os.geteuid() != user.pw_uid or user.pw_uid == 0:
                raise BenchError("Capture may only run as the reserved unprivileged account")
            check_profile_environment(os.environ, user.pw_dir, f"/run/user/{user.pw_uid}")
            capture_worker(args.target, args.primary, Layout(), count=1 if args.one else CAPTURES)
            return 0
        if args.command == "_session":
            print("vela-benchmark-session: " + json.dumps({"stage": "entry", "pid": os.getpid(),
                  "uid": os.getuid(), "euid": os.geteuid(), "target": args.target}), file=sys.stderr, flush=True)
            user = pwd.getpwnam(ACCOUNT)
            env = desktop_environment(args.target, user, os.environ, vela_sync_test=args.vela_sync_test)
            print("vela-benchmark-session: environment validated", file=sys.stderr, flush=True)
            descriptor = resolve_targets([args.target])[args.target]
            expected_digest = os.environ.get("VELA_BENCH_APPROVED", "")
            if not re.fullmatch(r"[0-9a-f]{64}", expected_digest) or approved_target_digest(descriptor) != expected_digest:
                raise BenchError("Session target changed after operator authorization")
            os.chdir(user.pw_dir)
            print("vela-benchmark-session: exec " + descriptor["executables"][0]["path"], file=sys.stderr, flush=True)
            os.execve(descriptor["executables"][0]["path"], descriptor["argv"], env)
        require_root()
        if args.command in ("campaign", "campaign-results"):
            from .campaign import execute, latest
            if args.command == "campaign-results":
                load_setup(host)
                print(json.dumps(latest(run_id=args.run_id, execution_id=args.execution_id), allow_nan=False))
                return 0
            return execute(host, args.target, case=args.case, resume=args.resume, assume_yes=args.yes,
                           fast=args.fast, seed=args.seed, phases=args.phase, exercise=args.exercise,
                           vela_sync_test=args.vela_sync_test, run_id=args.run_id, execution_id=args.execution_id)
        if args.command == "qualify":
            from .qualification import qualify
            return qualify(host, args.target, assume_yes=args.yes)
        if args.command == "results":
            load_setup(host)
            directory = state_directory()
            print(json.dumps(pilot_results(directory, read_json(directory / "state.json")), allow_nan=False))
            return 0
        if args.command == "session-test":
            return begin(host, args.target, args.seconds, args.yes, presentation_probe=args.probe,
                         controlled=args.conditions, calibrate=args.calibrate, vela_sync_test=args.vela_sync_test)
        if args.command == "_pilot":
            return worker(host) or 0
        if args.command == "recover":
            # Keep a fresh launch from replacing active.json between checking
            # PID 1 and taking the recovery lock. ExecStopPost must not wait
            # for this lock, since an in-flight stop may be holding it.
            with _handoff_lock(Layout()):
                require_workers_stopped(host)
                require_no_graphical_sessions(logind_sessions(host))
                with _uninterruptible_recovery():
                    recover(host)
                state = read_json(state_directory() / "state.json")
            print(f"Restoration complete. Pilot result: {state.get('result')}; stage: {state.get('stage')}.")
        else:
            recover(host)
        return 0
    except (BenchError, OSError, ValueError, KeyError) as exc:
        print(f"vela-benchmark-launcher: {exc}", file=sys.stderr)
        return 2
    except KeyboardInterrupt:
        return 130
