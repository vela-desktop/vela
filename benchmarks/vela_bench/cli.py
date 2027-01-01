# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import json
import os
import signal
import subprocess
from pathlib import Path
import sys
import tomllib
import uuid

from . import BenchError, VERSION
from .archive import create_check_archive, decode_json, inspect_archive, read_json
from .campaign import blocks_for, export_campaign, export_campaign_as_operator, identity, read_export, render_export
from .diagnostics import export_report
from .discovery import discover
from .model import load_campaign, make_plan, MEASUREMENTS, PHASES, vela_environment
from .report import compare_archives, render_report
from .host import (Host, Layout, SAFE_ENV, campaign_lock, install, load_setup, personal_homes, qualification_lock,
                   require_current_launcher, require_root, require_workers_stopped, setup_preview, trusted, uninstall,
                   update_launcher)
from .pilot import TERMINAL, preview, state_directory, tty_preconditions
from .targets import MEASURED, MEASURED_TITLES, TARGETS


def parser():
    root = argparse.ArgumentParser(description="Vela desktop benchmark suite")
    root.add_argument("--version", action="version", version=VERSION)
    commands = root.add_subparsers(dest="command", required=True)
    setup = commands.add_parser("setup", help="Provision the dedicated account or refresh installed P0 launcher code")
    setup.add_argument("--dry-run", action="store_true", help="Show persistent resources without changing the host")
    setup.add_argument("--update", action="store_true", help="Refresh owned code, supervision units and personal-home isolation while preserving the account and PAM configuration")
    setup.add_argument("--json", action="store_true", help="Print the complete installation record")
    setup.add_argument("--probe", type=Path, help="Install the built native vela-bench-probe executable")
    setup.add_argument("--tools-dir", type=Path, help="Install fixed input, presentation, display and capture instruments from a build tools directory")
    pilot = commands.add_parser("session-test", help="P0 lifecycle diagnostic; no performance measurements")
    pilot.add_argument("--dry-run", action="store_true")
    pilot.add_argument("--target", action="append", choices=MEASURED)
    pilot.add_argument("--seconds", type=int, default=30)
    pilot.add_argument("--yes", action="store_true", help="Acknowledge the printed takeover notice")
    pilot.add_argument("--probe", action="store_true", help="Run both fixed presentation diagnostics in each desktop")
    pilot.add_argument("--conditions", action="store_true", help="Apply and restore verified physical display, hardware brightness and power conditions")
    pilot.add_argument("--calibrate", action="store_true", help="Add common input, capture and collector controls; implies --probe --conditions")
    pilot.add_argument("--output", type=Path, default=Path("benchmark-results"), help="Parent for the automatic diagnostic report")
    report = commands.add_parser("pilot-report", help="Export the latest pilot's diagnostic JSON and offline HTML (root)")
    report.add_argument("--output", type=Path, default=Path("benchmark-results"))
    qualification = commands.add_parser("qualify", help="Run fixed P0 instrument and crash/hang acceptance cases from a TTY")
    qualification.add_argument("--target", action="append", choices=MEASURED)
    qualification.add_argument("--case", choices=("all", "calibration", "crash", "hang"), default="all")
    qualification.add_argument("--resume", help="Resume a root-owned campaign ID, retaining accepted blocks")
    qualification.add_argument("--yes", action="store_true")
    qualification.add_argument("--dry-run", action="store_true")
    qualification.add_argument("--seed", type=int, default=0)
    qualification.add_argument("--output", type=Path, default=Path("benchmark-results"))
    observe = commands.add_parser("observe", help="P3 native launcher/window/desktop observations from a TTY")
    observe.add_argument("--target", action="append", choices=MEASURED)
    observe.add_argument("--phase", action="append", choices=("responsiveness", "motion", "slow-apps"))
    observe.add_argument("--fast", action="store_true")
    observe.add_argument("--dry-run", action="store_true", help="Show the fixed P3 plan without changing the host")
    observe.add_argument("--resume")
    observe.add_argument("--yes", action="store_true")
    observe.add_argument("--seed", type=int, default=0)
    observe.add_argument("--output", type=Path, default=Path("benchmark-results"))
    complete = commands.add_parser('run-all', help='Refresh/recover, then run all five families with one START confirmation')
    complete.add_argument('--target', action='append', choices=MEASURED)
    complete.add_argument('--fast', action='store_true', help='One repetition; default is three complete repetitions')
    complete.add_argument('--dry-run', action='store_true', help='Preview the complete campaign without changing the host')
    complete.add_argument('--yes', action='store_true')
    complete.add_argument('--seed', type=int, default=0)
    complete.add_argument('--output', type=Path, default=Path('benchmark-results'))
    complete.set_defaults(resume=None)
    for command in (pilot, qualification, observe, complete):
        command.add_argument('--vela-sync-test', action='store_true',
                             help='Vela only: VELA_SCANOUT=0 and VELA_READY_WAIT=0; archive as a distinct profile')
    campaign_report = commands.add_parser("campaign-report", help="Export the latest qualification/calibration campaign")
    campaign_report.add_argument("--output", type=Path, default=Path("benchmark-results"))
    campaign_report.add_argument("--run-id", help="Export a specific campaign instead of the latest one")
    commands.add_parser("recover", help="Retry restoration of a stopped pilot (root)")
    removal = commands.add_parser("uninstall", help="Remove owned setup resources, preserving result evidence")
    removal.add_argument("--dry-run", action="store_true")
    phases = commands.add_parser("phases", help="List phase IDs, prerequisites and implementation status")
    phases.add_argument("--json", action="store_true")
    for name in ("check", "plan", "run"):
        command = commands.add_parser(name)
        command.add_argument('--vela-sync-test', action='store_true',
                             help='Vela only: disable direct scanout and GPU-ready commit waiting')
        command.add_argument("campaign", nargs="?", help="TOML campaign; omit to discover installed targets")
        command.add_argument("--phase", action="append", choices=tuple(PHASES))
        command.add_argument("--target", action="append", choices=TARGETS)
        command.add_argument("--fast", action="store_true", help="One full repetition instead of three")
        if name in ("plan", "run"):
            command.add_argument("--exercise", action="store_true",
                                 help="Exercise scheduled phase slots with instrument controls only; no family measurements")
        command.add_argument("--json", action="store_true")
        if name == "run":
            command.add_argument("--output", type=Path, default=Path("benchmark-results"), help="Parent of a new private run directory")
            command.add_argument("--resume", help="Resume the same campaign ID and selection")
            command.add_argument("--yes", action="store_true")
    cancel = commands.add_parser("cancel", help="Request supervised restoration for a running campaign ID")
    cancel.add_argument("run_id")
    resume = commands.add_parser("resume", help="Use the original immutable selection and retry incomplete blocks")
    resume.add_argument("run_id")
    resume.add_argument("--yes", action="store_true")
    resume.add_argument("--output", type=Path, default=Path("benchmark-results"))
    resume.add_argument("--json", action="store_true")
    for name in ("status", "report"):
        command = commands.add_parser(name)
        command.add_argument("archive", type=Path, help="Local archive path or privileged campaign ID")
        command.add_argument("--json", action="store_true")
        if name == "report":
            command.add_argument("--output", type=Path, default=Path("benchmark-results"),
                                 help="Parent for a new export when using a campaign ID")
    compare = commands.add_parser("compare", help="Compare two validated offline archives and show compatibility limits")
    compare.add_argument("left", type=Path)
    compare.add_argument("right", type=Path)
    compare.add_argument("--json", action="store_true")
    compare.add_argument("--target", choices=MEASURED, help="Limit the comparison to a shared installed target")
    compare.add_argument("--output", type=Path, help="Write a new offline comparison HTML file")
    return root


def print_comparison_gaps(label, rows):
    """Group repeated cases by cause, retaining an example and the affected side."""
    if not rows:
        return
    groups = {}
    for row in rows:
        reason = " · ".join(row[k] for k in ("scope", "status", "reason") if k in row)
        example = "/".join(row[k] for k in ("target", "phase", "track", "case", "scenario", "metric") if k in row)
        groups.setdefault(reason, []).append(example)
    print(f"  {label} · {len(rows)}")
    for reason, examples in groups.items():
        print(f"    {len(examples)} × {reason} ({examples[0]})")


def print_plan(plan):
    print(f"Mode: {plan['mode']}; repetitions: {plan['repetitions']}")
    if plan.get('vela_sync_test'):
        print('Vela sync-test: VELA_SCANOUT=0 VELA_READY_WAIT=0 (Plasma unchanged)')
    print(f"Targets: {', '.join(plan['targets'])}")
    print(f"Phases: {', '.join(plan['phases'])}; independent blocks: {len(plan['blocks'])}")
    budget = plan["estimate"]
    print(f"Estimated duration: {budget['minimum_seconds'] / 60:.1f}–{budget['maximum_seconds'] / 60:.1f} minutes")
    print(f"Estimate basis: {budget['basis']}")
    print(f"Plan fingerprint: {plan['fingerprint']}")
    if plan["takeover"]:
        print("Planned live execution requires a real TTY, isolated sessions, display control and restoration.")
        if plan.get("execution_mode") == "suite":
            print("Each client and desktop workload receives a separate session. Missing primary cases prevent completion.")
            for line in plan["operator_notice"]:
                print(line)
        if plan.get("execution_mode") == "exercise":
            print("P1 exercise: every phase slot runs fixed instrument controls only; no family measurements.")
        elif plan.get("execution_mode") == "measure":
            print("Fixed native measurements. Family coverage is partial and archive performance comparisons are pending.")
    else:
        print("Host-side checks only. No session takeover or settings changes.")


def _export_as_operator(output, data, uid, gid):
    read_fd, write_fd = os.pipe()
    pid = os.fork()
    if pid == 0:
        os.close(read_fd)
        try:
            os.setgroups([])
            os.setgid(gid)
            os.setuid(uid)
            directory = export_report(output, data)
            payload = json.dumps({"directory": str(directory)}).encode("utf-8")
            os.write(write_fd, payload)
            os._exit(0)
        except BaseException as exc:
            try:
                os.write(write_fd, json.dumps({"error": str(exc)}).encode("utf-8"))
            except OSError:
                pass
            os._exit(1)
    os.close(write_fd)
    chunks = []
    try:
        while chunk := os.read(read_fd, 4096):
            chunks.append(chunk)
    finally:
        os.close(read_fd)
    _, status = os.waitpid(pid, 0)
    raw = b"".join(chunks).decode("utf-8", errors="replace")
    try:
        parsed = json.loads(raw) if raw else {}
    except ValueError:
        parsed = {}
    if not os.WIFEXITED(status) or os.WEXITSTATUS(status) != 0 or "directory" not in parsed:
        raise BenchError(parsed.get("error") or "Operator report export failed")
    return Path(parsed["directory"])


def _sudo_operator_ids():
    uid, gid = os.environ.get("SUDO_UID", ""), os.environ.get("SUDO_GID", "")
    if (
        os.geteuid() == 0
        and uid.isascii()
        and uid.isdigit()
        and int(uid) > 0
    ):
        if not (gid.isascii() and gid.isdigit()):
            raise BenchError("Invalid sudo operator group")
        return int(uid), int(gid)
    return None


def export_latest_pilot(helper, output):
    result = subprocess.run(["/usr/bin/python3", "-I", str(helper), "results"], env=SAFE_ENV,
                            text=True, capture_output=True, timeout=20)
    if result.returncode:
        raise BenchError(result.stderr.strip() or "Cannot inspect pilot results")
    try:
        data = decode_json(result.stdout)
    except ValueError as exc:
        raise BenchError(f"Malformed pilot results JSON: {exc}") from exc
    if not isinstance(data, dict):
        raise BenchError("Malformed pilot results payload")
    # Write derived reports as the invoking operator when invoked under sudo so
    # root never mutates or chowns paths inside an operator-writable directory.
    operator = _sudo_operator_ids()
    if operator is not None:
        directory = _export_as_operator(output, data, *operator)
    else:
        directory = export_report(output, data)
    diagnostics = ("not requested" if not data.get("diagnostics_requested") else
                   "complete" if data["diagnostics_complete"] else "incomplete")
    print(f"Pilot: {data['result']}; presentation diagnostics: {diagnostics}")
    print(f"Report: {directory / 'report.html'}")


def export_latest_campaign(helper, output, *, as_json=False, run_id=None, execution_id=None):
    command = ["/usr/bin/python3", "-I", str(helper), "campaign-results"]
    if run_id is not None:
        command += ["--run-id", identity(run_id)]
    if execution_id is not None:
        command += ["--execution-id", identity(execution_id)]
    # Keep a resume from changing the checkpoint between inspection and export.
    with campaign_lock(Layout()):
        # campaign-results rehashes the full local archive. Thousands of
        # captures can take longer than a fixed control-command timeout.
        result = subprocess.run(command, env=SAFE_ENV, text=True, capture_output=True)
        if result.returncode:
            raise BenchError(result.stderr.strip() or "Cannot inspect calibration campaign")
        try:
            data = decode_json(result.stdout)
        except ValueError as exc:
            raise BenchError(f"Malformed campaign results JSON: {exc}") from exc
        if not isinstance(data, dict):
            raise BenchError("Malformed campaign results payload")
        if (
            (run_id is not None and data.get("run_id") != run_id)
            or (execution_id is not None and data.get("execution_id") != execution_id)
        ):
            raise BenchError("Campaign results do not match the requested checkpoint")
        operator = _sudo_operator_ids()
        if operator is not None:
            directory = export_campaign_as_operator(output, data, *operator)
        else:
            directory = export_campaign(output, data)
    if as_json:
        print(
            json.dumps({
                "archive": str(directory),
                "report": str(directory / "report.html"),
                **({"explorer": str(directory / "explorer.html")} if data.get("execution_mode") == "suite" else {}),
                "result": data["stage"],
                "selection_complete": data["selection_complete"],
                "execution_complete": data.get("execution_complete"),
                "full_suite_complete": data.get("full_suite_complete", False),
                "run_id": data.get("run_id"),
            })
        )
    else:
        print(f"Report: {directory / 'report.html'}")
        if data.get("execution_mode") == "suite":
            print(f"Explorer: {directory / 'explorer.html'}")
    return data


def _call_launcher(command, *, stdout=None, on_interrupt=None):
    # The foreground terminal sends Ctrl+C to the whole process group.
    # The exec'd helper handles it and supervises restoration. A simultaneous
    # KeyboardInterrupt in subprocess.call would prematurely kill that helper.
    previous = signal.signal(signal.SIGINT, on_interrupt or (lambda *_: None))
    try:
        return subprocess.call(command, env=SAFE_ENV, stdout=stdout)  # NOSONAR S8705: fixed launcher/parser, shell-free local CLI.
    finally:
        signal.signal(signal.SIGINT, previous)


def run_calibration_campaign(args, targets, case, seed=0, *, phases=None, exercise=False, with_result=False):
    require_root()
    helper = Layout().helper
    trusted(helper)
    require_current_launcher()
    execution_id = uuid.uuid4().hex
    run_id = identity(args.resume) if args.resume is not None else uuid.uuid4().hex
    command = [
        "/usr/bin/python3", "-I", str(helper), "campaign", "--case", case, "--seed", str(seed),
        "--execution-id", execution_id, "--resume" if args.resume is not None else "--run-id", run_id,
    ]
    for target in targets:
        if target not in MEASURED:
            raise BenchError(f"Calibration is currently implemented only for {MEASURED_TITLES}")
        command += ["--target", target]
    if args.yes:
        command.append("--yes")
    if getattr(args, "fast", False):
        command.append("--fast")
    if getattr(args, 'vela_sync_test', False):
        command.append('--vela-sync-test')
    if exercise:
        command.append("--exercise")
    for phase in phases or []:
        command += ["--phase", phase]
    if case == "suite":
        print(f"Offline results will be exported under {args.output}.", file=sys.stderr, flush=True)
    # The installed parser revalidates fixed selections; no shell or agent RPC.
    as_json = getattr(args, 'json', False)
    status = _call_launcher(command, stdout=sys.stderr if as_json else None)
    result = None
    if status in (0, 1, 130):
        try:
            result = export_latest_campaign(helper, args.output, as_json=as_json, run_id=run_id, execution_id=execution_id)
        except (BenchError, OSError, subprocess.TimeoutExpired) as exc:
            if status != 130:
                raise
            print(f"Interrupted. No automatic export for {run_id}: {exc}", file=sys.stderr)
    return (status, result) if with_result else status


def _pilot_stage(directory):
    path = directory / "state.json"
    trusted(path)
    state = read_json(path)
    if (not isinstance(state, dict) or state.get("run_id") != directory.name
            or not isinstance(state.get("stage"), str) or not state["stage"]):
        raise BenchError("Invalid previous pilot identity or stage")
    return state["stage"]


def _recover_before_update(host, layout, previous):
    stage = _pilot_stage(previous)
    if stage in TERMINAL:
        return False
    require_workers_stopped(host)
    trusted(layout.record)
    record = read_json(layout.record)
    if isinstance(record, dict) and record.get("status") == "updating":
        # Let update_launcher resume its journal. Never run mixed versions.
        return False
    setup = load_setup(host, layout)
    if str(layout.helper) not in setup["files"]:
        raise BenchError("Previous launcher is not part of the managed installation")
    # A stopped cleanup failure may need a fix from the new launcher.
    uid = setup["uid"]
    return stage != "cleanup-failed" or bool(host.pids(uid)) or layout.path(f"run/user/{uid}").exists()


def _recover_pilot(layout, previous):
    # The installed command independently checks worker state, graphical
    # sessions and the exclusive control lock.
    trusted(layout.helper)
    # The helper ignores Ctrl+C during restoration. Remember the request in
    # this parent so it cannot launch a fresh campaign after cleanup returns.
    interrupted = False

    def cancel_after_recovery(*_):
        nonlocal interrupted
        interrupted = True

    status = _call_launcher(["/usr/bin/python3", "-I", str(layout.helper), "recover"],
                            on_interrupt=cancel_after_recovery)
    if status:
        return status
    if state_directory(layout) != previous or _pilot_stage(previous) not in TERMINAL:
        raise BenchError("The previous pilot did not finish restoration")
    return 130 if interrupted else 0


def _prepare_launcher(host, layout):
    """Recover an interrupted worker before trying to replace its launcher."""
    pointer = layout.base / "active.json"
    restored = None
    if pointer.exists():
        trusted(layout.base, directory=True)
        with campaign_lock(layout), qualification_lock(layout):
            previous = state_directory(layout)
            if _recover_before_update(host, layout, previous):
                status = _recover_pilot(layout, previous)
                if status:
                    return status
                restored = previous
    update_launcher(host)
    trusted(layout.helper)
    require_current_launcher()
    if pointer.exists():
        with campaign_lock(layout), qualification_lock(layout):
            previous = state_directory(layout)
            if previous != restored:
                return _recover_pilot(layout, previous)
    return 0


def run_all(args):
    current = discover()
    config = load_campaign()
    config["seed"] = args.seed
    plan = make_plan(config, current, targets=args.target, fast=args.fast, vela_sync_test=args.vela_sync_test)
    targets = list(plan["targets"])
    from .campaign import execution_selection, context, require_selection_instruments
    observed = [b for b in plan["blocks"] if b["track"] == "desktop"]
    preview_data = {"command": "run-all", "mode": plan["mode"], "targets": targets,
        "repetitions": plan["repetitions"], "preparation": ["recover-interrupted-pilot", "update-launcher", "recover"],
        "measure": {"phases": plan["phases"], "blocks": len(plan["blocks"]) - len(observed)},
        "observe": {"phases": list(dict.fromkeys(b["phase"] for b in observed)), "blocks": len(observed)},
        "total_blocks": len(plan["blocks"]), "campaigns": 1, "scenario_revision": plan["scenario_revision"],
        "case_counts": plan["case_counts"], "operator_notice": plan["operator_notice"],
        "countdown_seconds": plan["countdown_seconds"], "timeout_per_block_seconds": plan["timeout_per_block_seconds"],
        "vela_runtime_environment": vela_environment(args.vela_sync_test),
        "estimate_seconds": {key: plan["estimate"][key + "_seconds"] for key in ("minimum", "maximum")},
        "confirmation": "one START for the selected desktops and all five families"}
    if args.dry_run:
        print(json.dumps(preview_data, indent=2))
        return 0
    require_root()
    host = Host()
    origin = tty_preconditions(host)
    print(f"Complete run: {preview_data['total_blocks']} blocks; {plan['repetitions']} repetitions per desktop.", flush=True)
    estimate = preview_data['estimate_seconds']
    print(f"Provisional duration: {estimate['minimum'] / 60:.1f}–{estimate['maximum'] / 60:.1f} minutes.", flush=True)
    print(f"Targets: {', '.join(targets)}. All five families. Offline archive under {args.output}.", flush=True)
    for line in plan["operator_notice"]:
        print(line, flush=True)
    print("After START, finish interrupted pilot recovery, refresh the owned launcher and retry any pending cleanup before measuring.", flush=True)
    print('Vela profile: ' + (str(vela_environment(True)) if args.vela_sync_test else 'normal (no comparison flags).'), flush=True)
    print('Physical keyboard/mouse input is blocked during measurement and the cursor is hidden.', flush=True)
    if not args.yes:
        try:
            authorized = input('Type START to run the complete campaign: ') == 'START'
        except EOFError:
            authorized = False
        if not authorized:
            raise BenchError('Complete run not authorized')
    layout = Layout()
    status = _prepare_launcher(host, layout)
    if status:
        return status
    # Recovery can return to the previous pilot's VT. Re-activate only the
    # caller's already verified local VT before the ordinary live preflight.
    if host.run(['fgconsole']).stdout.strip() != str(origin['origin_vt']):
        host.run(['chvt', str(origin['origin_vt'])], timeout=5)
    setup = load_setup(host, layout)
    inventory = context(host, layout, targets)
    selection = execution_selection(inventory, targets, case="suite", fast=args.fast, seed=args.seed,
                                    phases=list(MEASUREMENTS), exercise=False, vela_sync_test=args.vela_sync_test)
    require_selection_instruments(host, layout, setup, inventory, selection)
    active = tty_preconditions(host)
    if any(active[key] != origin[key] for key in ("origin_vt", "origin_session")):
        raise BenchError("Complete run requires the same active local TTY session")
    previous_id = None
    pointer = layout.base / "campaign-active.json"
    if pointer.exists():
        trusted(pointer)
        previous = read_json(pointer)
        if not isinstance(previous, dict):
            raise BenchError("Invalid previous campaign identity")
        previous_id = identity(previous.get("run_id"))
    child = argparse.Namespace(**dict(vars(args), yes=True))
    status, result = run_calibration_campaign(child, targets, "suite", args.seed,
                                               phases=list(MEASUREMENTS), with_result=True)
    if status not in (0, 1):
        return status
    # Bind this decision to the helper's in-memory result, never to the
    # operator-writable export or a previous run's global pointer.
    if not isinstance(result, dict):
        raise BenchError("Missing complete campaign evidence")
    verified = result.get("plan", {})
    if (identity(result.get("run_id")) == previous_id or verified.get("case") != "suite"
            or verified.get("vela_sync_test", False) is not args.vela_sync_test
            or verified.get("blocks") != selection["blocks"]):
        raise BenchError("Complete run result differs from the authorized campaign")
    if status == 0 and (result.get("stage") != "done" or result.get("execution_complete") is not True
                        or result.get("selection_complete") is not True or result.get("full_suite_complete") is not True):
        raise BenchError("Successful run lacks complete five-family evidence")
    if status == 1 and result.get("stage") == "done":
        raise BenchError("Complete run status differs from verified evidence")
    return status


def live_checkpoint(args):
    from .campaign import latest, request_cancel, running_progress
    run_id = identity(args.run_id if hasattr(args, "run_id") else str(args.archive))
    require_root()
    layout = Layout()
    trusted(layout.helper)
    require_current_launcher()
    if args.command == "cancel":
        request_cancel(run_id, layout)
        print(f"Cancellation requested for {run_id}. Check status before using the seat.")
        return 0
    if args.command == "report":
        export_latest_campaign(layout.helper, args.output, run_id=run_id, as_json=args.json)
        return 0
    if args.command == "status":
        data = running_progress(layout, run_id) or latest(layout, run_id=run_id)
        if data["stage"] == "orphaned":
            try:
                require_workers_stopped(Host())
            except (BenchError, OSError):
                data.update(workers_stopped=False, action="Wait for supervised cleanup and check status again")
            else:
                data.update(workers_stopped=True, action="Verify the seat is available before resuming")
                if (layout.base / "active.json").exists():
                    state = read_json(state_directory(layout) / "state.json")
                    if state.get("campaign_run_id") == run_id and state.get("stage") not in TERMINAL:
                        data["action"] = "Run recover before resuming"
            print(json.dumps(data, indent=2) if args.json else
                  f"{run_id} · orphaned · coordinator exited. {data['action']}.")
            return 1
        if args.json:
            print(json.dumps(data, indent=2))
        elif data.get("provisional"):
            count = data["checkpoint_count"]
            schedule = ""
            if "mode" in data:
                count_label = "repetition" if data["planned_repetitions"] == 1 else "repetitions"
                schedule = f"{data['mode']} · {data['planned_repetitions']} {count_label} · "
            print(f"{run_id} · running · {schedule}{count if count is not None else '?'}/{data['scheduled_blocks']} "
                  "checkpoints · provisional, pending final audit")
        else:
            print(f"{run_id} · {data['stage']} · {sum(b['status'] == 'complete' for b in data['blocks'])}/"
                  f"{len(data['blocks'])} blocks accepted · full suite {data['full_suite_complete']}")
        if not args.json and (progress := data.get("progress")):
            print(f"{progress['block']} · version {progress['target_version']} · attempt {progress['attempt']} · "
                  f"{progress['elapsed_seconds'] / 60:.1f} min elapsed and about "
                  f"{progress['estimated_remaining_seconds'] / 60:.1f} min remaining at block start")
        return 0
    data = latest(layout, run_id=run_id)
    plan = data["plan"]
    if data["stage"] == "done":
        raise BenchError("The campaign already completed. Use report to export the archived result")
    case = plan["case"]
    execution = plan.get("execution", {})
    original = argparse.Namespace(**vars(args), resume=run_id, fast=plan["fast"],
                                  vela_sync_test=plan.get("vela_sync_test", False))
    targets = list(plan["context"]["targets"])
    if plan["kind"] == "calibration-campaign":
        # Sorted JSON object keys lose the original order of P0 targets.
        # Reverse the first repetition's rotation, including odd seeds.
        targets = [row["target"] for row in plan["blocks"][:len(targets)]]
        if case in ("calibrate", "calibration", "all"):
            offset = plan["seed"] % len(targets)
            targets = targets[-offset:] + targets[:-offset]
    return run_calibration_campaign(original, targets,
                                    "calibrate" if case in ("exercise", "measure") else case,
                                    plan["seed"], phases=execution.get("phases"), exercise=case == "exercise")


def main(argv=None):
    args = parser().parse_args(argv)
    try:
        if args.command in ("cancel", "resume") or (
                args.command in ("status", "report") and not args.archive.exists()
                and len(str(args.archive)) == 32 and args.archive.name == str(args.archive)):
            return live_checkpoint(args)
        if args.command == 'run-all':
            return run_all(args)
        if args.command == "observe":
            current = discover()
            selected = args.target or [name for name in MEASURED if name in current['targets']]
            if args.dry_run:
                from .campaign import execution_selection
                print(json.dumps(execution_selection(current,selected,case="observe",fast=args.fast,seed=args.seed,
                    phases=args.phase,exercise=False,vela_sync_test=args.vela_sync_test),indent=2))
                return 0
            return run_calibration_campaign(args, selected, "observe", args.seed,
                                            phases=args.phase or ["responsiveness", "motion", "slow-apps"])
        if args.command == "qualify":
            if args.dry_run:
                selected = list(preview(args.target, vela_sync_test=args.vela_sync_test)["targets"])
                print(json.dumps({"kind": "p0-qualification", "blocks": blocks_for(selected, args.case, args.seed),
                                  "hardware_required": True, "changes": "controlled hardware, fresh sessions, selected worker/UID faults",
                                  "qualification_proven": False,
                                  "vela_runtime_environment": vela_environment(args.vela_sync_test)}, indent=2))
                return 0
            return run_calibration_campaign(args, args.target or list(preview()["targets"]), args.case, args.seed)
        if args.command == "campaign-report":
            require_root()
            trusted(Layout().helper)
            require_current_launcher()
            export_latest_campaign(Layout().helper, args.output, run_id=args.run_id)
            return 0
        if args.command == "setup":
            if args.dry_run:
                result = ({"operation": "update installed launcher code", "account_and_pam": "preserved",
                           "personal_home_isolation": "refresh NSS homes; retain previously protected paths",
                           "requires": "stopped workers and reserved UID; terminal or cleanup-failed pilot; trusted existing setup"} if args.update else setup_preview())
                if args.probe:
                    result["native_probe_source"] = str(args.probe)
                if args.tools_dir:
                    result["native_tools_source"] = str(args.tools_dir)
            else:
                require_root()
                result = (update_launcher(Host(), probe=args.probe, tools_dir=args.tools_dir) if args.update else
                          install(Host(), private_homes=personal_homes(), probe=args.probe, tools_dir=args.tools_dir))
            if args.dry_run or args.json:
                print(json.dumps(result, indent=2))
            else:
                print(f"Setup ready: {result['account']} (UID {result['uid']})")
                print(f"Home: {result['home']}")
                print("Launcher code: up to date with this checkout")
                if args.probe or args.tools_dir:
                    print(f"Native probe installed: {Layout().probe}")
                print("Session test has not started.")
            return 0
        if args.command == "uninstall":
            if args.dry_run:
                result = {"remove": setup_preview()["persistent_resources"][1:] +
                          [str(Layout().base / name) for name in ("home", "tmp", "var-tmp", "mail")],
                          "account": "vela-benchmark", "group": "vela-benchmark",
                          "preserve": ["pilot evidence and ownership record under /var/lib/vela-benchmark",
                                       "benchmark result archives", "normal system logs"]}
            else:
                require_root()
                result = uninstall(Host())
            print(json.dumps(result, indent=2))
            return 0
        if args.command in ("session-test", "recover", "pilot-report"):
            if args.command == "session-test" and args.dry_run:
                print(json.dumps(preview(args.target, args.seconds, args.probe, args.conditions, args.calibrate,
                                         vela_sync_test=args.vela_sync_test), indent=2))
                return 0
            require_root()
            helper = Layout().helper
            trusted(helper)
            if args.command == "pilot-report":
                require_current_launcher()
                export_latest_pilot(helper, args.output)
                return 0
            command = ["/usr/bin/python3", "-I", str(helper), args.command]
            if args.command == "session-test":
                require_current_launcher()
                command += ["--seconds", str(args.seconds)]
                for target in args.target or []:
                    command += ["--target", target]
                if args.yes:
                    command.append("--yes")
                if args.probe:
                    command.append("--probe")
                if args.conditions:
                    command.append("--conditions")
                if args.calibrate:
                    command.append("--calibrate")
                if args.vela_sync_test:
                    command.append('--vela-sync-test')
            status = _call_launcher(command)
            if args.command == "session-test" and status in (0, 1):
                try:
                    export_latest_pilot(helper, args.output)
                except (BenchError, OSError, subprocess.TimeoutExpired) as exc:
                    print(f"vela-bench: automatic report export failed: {exc}", file=sys.stderr)
            return status
        if args.command == "phases":
            from .workloads import PHASES as AVAILABLE
            from .desktop import PHASES as DESKTOP
            from .measurements import PHASES as CLIENT
            from .platform_workloads import PHASES as PLATFORM
            data = {name: dict(info, implemented=name in ("check", "calibrate", "report") or name in AVAILABLE,
                               client_measurements_available=name in CLIENT,
                               desktop_observations_available=name in DESKTOP,
                               platform_measurements_available=name in PLATFORM,
                               exercise_available=name not in ("check", "calibrate", "report")) for name, info in PHASES.items()}
            if args.json:
                print(json.dumps(data, indent=2))
            else:
                for name, info in data.items():
                    state = "available" if info["implemented"] else "planned"
                    if info["client_measurements_available"]:
                        state = "client+UI" if info["desktop_observations_available"] else "client-only"
                    elif info["platform_measurements_available"]:
                        state = "platform"
                    print(f"{name:16} {state:10} {info['description']}")
                    print(f"  requires: {', '.join(info['requirements']) or 'none'}; takeover: {info['takeover']}")
                    if info["exercise_available"]:
                        print("  --exercise available: fixed instrument controls only")
            return 0
        if args.command in ("plan", "check", "run"):
            campaign = load_campaign(args.campaign)
            phases = args.phase
            if args.command == "check":
                if phases and phases != ["check"]:
                    raise BenchError("The check command only accepts --phase check")
                phases = ["check"]
            discovery = discover()
            plan = make_plan(campaign, discovery, phases=phases, targets=args.target, fast=args.fast,
                             exercise=getattr(args, "exercise", False), vela_sync_test=args.vela_sync_test)
            if args.command == "run":
                if args.exercise:
                    return run_calibration_campaign(args, list(plan["targets"]), "calibrate", campaign["seed"],
                                                    phases=plan["phases"], exercise=True)
                if plan["phases"] == ["calibrate"]:
                    return run_calibration_campaign(args, list(plan["targets"]), "calibrate", campaign["seed"])
                from .workloads import PHASES as AVAILABLE
                if all(phase in AVAILABLE for phase in plan["phases"]):
                    return run_calibration_campaign(args, list(plan["targets"]), "suite", campaign["seed"], phases=plan["phases"])
                if args.resume:
                    raise BenchError("A fresh preflight is required for a host check")
                if plan["takeover"]:
                    raise BenchError("The installed suite cannot run this selection. No sessions or settings were changed.")
                directory = create_check_archive(args.output, plan, discovery)
                summary = render_report(directory)
                if args.json:
                    print(json.dumps({"archive": str(directory.resolve()), "summary": summary}, indent=2))
                else:
                    print_plan(plan)
                    print(f"Archive: {directory.resolve()}")
                    print(f"Report: {(directory / 'report.html').resolve()}")
                return 0
            if args.json:
                print(json.dumps(plan if args.command == "plan" else {"plan": plan, "discovery": discovery}, indent=2))
            else:
                print_plan(plan)
                for limitation in discovery["limitations"]:
                    print(f"Note: {limitation}")
                for rejected in discovery["rejected_sessions"]:
                    print(f"Excluded {rejected['target']}: {rejected['reason']}")
            return 0
        if args.command == "compare":
            result = compare_archives(args.left, args.right, target=args.target)
            if args.output:
                from .presentation import comparison_html
                document = comparison_html(result)
                with args.output.open("x", encoding="utf-8") as file:
                    file.write(document)
            if args.json:
                print(json.dumps(result, indent=2))
            else:
                print(result["reason"])
                for change in result.get("condition_changes", []):
                    print(f"  {change['condition']}: {change['change']}")
                for side, coverage in result.get("coverage", {}).items():
                    print_comparison_gaps(f"{side} · other targets missing required cases", coverage["other_primary_gaps"])
                    print_comparison_gaps(f"{side} · other targets missing optional cases", coverage["other_optional_gaps"])
                    print_comparison_gaps(f"{side} · other targets missing statistics", coverage["other_metric_gaps"])
                for name, outcome in result.get("targets", {}).items():
                    print(f"{name} · {len(outcome['metrics'])} matched metrics")
                    for reason in outcome["reasons"]:
                        print(f"  {reason}")
                    for side in ("left", "right"):
                        print_comparison_gaps(f"{side} · case gaps", outcome["case_gaps"][side])
                        print_comparison_gaps(f"{side} · unavailable statistics", outcome["metric_gaps"][side])
                    print_comparison_gaps("Unmatched or incomplete metric series", outcome["omitted"])
                    for row in outcome["metrics"]:
                        print(f"  {row['phase']}/{row['track']}/{row['scenario']} {row['metric']} ({row['unit']}) "
                              f"{row['left']} → {row['right']} (Δ {row['right_minus_left']})")
                if result["differences"]:
                    print(json.dumps(result["differences"], indent=2))
            return 0
        if args.command in ("status", "report") and (args.archive / "manifest.json").exists():
            manifest = read_json(args.archive / "manifest.json")
            if not isinstance(manifest, dict):
                raise BenchError('Archive manifest must be a JSON object')
            if manifest.get("kind") in ("calibration-campaign-export", "execution-campaign-export"):
                result = read_export(args.archive)
                if args.command == "report":
                    render_export(args.archive, result)
                    if not args.json and result.get("execution_mode") == "suite":
                        print(f"Report: {args.archive / 'report.html'}")
                        print(f"Explorer: {args.archive / 'explorer.html'}")
                print(json.dumps(result, indent=2) if args.json else
                      f"Stage: {result['stage']}; selection complete: {result['selection_complete']}; P0: {result['qualification']['status']}; full suite: {result['full_suite_complete']}")
                return 0
        if args.command == "report":
            result = render_report(args.archive)
        else:
            _, _, result = inspect_archive(args.archive)
        print(json.dumps(result, indent=2) if args.json else f"Check: {result['check_status']}; "
              f"performance measurements: none; full suite complete: {result['full_suite_complete']}")
        return 0
    except (BenchError, OSError, tomllib.TOMLDecodeError, subprocess.TimeoutExpired) as exc:
        print(f"vela-bench: {exc}", file=sys.stderr)
        return 2
    except KeyboardInterrupt:
        return 130
