# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import json
import os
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
from .model import load_campaign, make_plan, PHASES, TARGETS, vela_environment
from .report import compare_archives, render_report
from .host import Host, Layout, SAFE_ENV, campaign_lock, install, personal_homes, require_current_launcher, require_root, setup_preview, trusted, uninstall, update_launcher
from .pilot import preview


def parser():
    root = argparse.ArgumentParser(description="Vela desktop benchmark suite (initial implementation)")
    root.add_argument("--version", action="version", version=VERSION)
    commands = root.add_subparsers(dest="command", required=True)
    setup = commands.add_parser("setup", help="Provision the dedicated account or refresh installed P0 launcher code")
    setup.add_argument("--dry-run", action="store_true", help="Show persistent resources without changing the host")
    setup.add_argument("--update", action="store_true", help="Refresh owned code, supervision units and personal-home isolation while preserving the account and PAM configuration")
    setup.add_argument("--json", action="store_true", help="Print the complete installation record")
    from .host import packaged_tools
    tools = packaged_tools()
    setup.set_defaults(packaged=tools is not None)
    if tools is None:
        setup.add_argument("--probe", type=Path, help="Install the built native vela-bench-probe executable")
        setup.add_argument("--tools-dir", type=Path, help="Install fixed input, presentation, display and capture instruments from a build tools directory")
    else:
        setup.set_defaults(probe=None, tools_dir=tools)
    pilot = commands.add_parser("session-test", help="P0 lifecycle diagnostic; no performance measurements")
    pilot.add_argument("--dry-run", action="store_true")
    pilot.add_argument("--target", action="append", choices=("vela", "plasma"))
    pilot.add_argument("--seconds", type=int, default=30)
    pilot.add_argument("--yes", action="store_true", help="Acknowledge the printed takeover notice")
    pilot.add_argument("--probe", action="store_true", help="Run both fixed presentation diagnostics in each desktop")
    pilot.add_argument("--conditions", action="store_true", help="Apply and restore verified physical display, hardware brightness and power conditions")
    pilot.add_argument("--calibrate", action="store_true", help="Add common input, capture and collector controls; implies --probe --conditions")
    pilot.add_argument("--output", type=Path, default=Path("benchmark-results"), help="Parent for the automatic diagnostic report")
    report = commands.add_parser("pilot-report", help="Export the latest pilot's diagnostic JSON and offline HTML (root)")
    report.add_argument("--output", type=Path, default=Path("benchmark-results"))
    qualification = commands.add_parser("qualify", help="Run fixed P0 instrument and crash/hang acceptance cases from a TTY")
    qualification.add_argument("--target", action="append", choices=("vela", "plasma"))
    qualification.add_argument("--case", choices=("all", "calibration", "crash", "hang"), default="all")
    qualification.add_argument("--resume", help="Resume a root-owned campaign ID, retaining accepted blocks")
    qualification.add_argument("--yes", action="store_true")
    qualification.add_argument("--dry-run", action="store_true")
    qualification.add_argument("--seed", type=int, default=0)
    qualification.add_argument("--output", type=Path, default=Path("benchmark-results"))
    observe = commands.add_parser("observe", help="P3 native launcher/window/desktop observations from a TTY")
    observe.add_argument("--target", action="append", choices=("vela", "plasma"))
    observe.add_argument("--phase", action="append", choices=("responsiveness", "motion", "slow-apps"))
    observe.add_argument("--fast", action="store_true")
    observe.add_argument("--dry-run", action="store_true", help="Show the fixed P3 plan without changing the host")
    observe.add_argument("--resume")
    observe.add_argument("--yes", action="store_true")
    observe.add_argument("--seed", type=int, default=0)
    observe.add_argument("--output", type=Path, default=Path("benchmark-results"))
    for command in (pilot, qualification, observe):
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
            command.add_argument("--resume", help="Resume a calibration, exercise or measurement campaign ID")
            command.add_argument("--yes", action="store_true")
    for name in ("status", "report"):
        command = commands.add_parser(name)
        command.add_argument("archive", type=Path)
        command.add_argument("--json", action="store_true")
    compare = commands.add_parser("compare", help="Compare archived metadata; performance comparisons are not implemented yet")
    compare.add_argument("left", type=Path)
    compare.add_argument("right", type=Path)
    compare.add_argument("--json", action="store_true")
    return root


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
        result = subprocess.run(command, env=SAFE_ENV, text=True, capture_output=True, timeout=60)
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
                "result": data["stage"],
                "selection_complete": data["selection_complete"],
            })
        )
    else:
        print(f"Report: {directory / 'report.html'}")
    return data


def run_calibration_campaign(args, targets, case, seed=0, *, phases=None, exercise=False):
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
        if target not in ("vela", "plasma"):
            raise BenchError("Calibration is currently implemented only for Vela/Plasma")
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
    # The installed parser revalidates fixed selections; no shell or agent RPC.
    as_json = getattr(args, 'json', False)
    status = subprocess.call(command, env=SAFE_ENV, stdout=sys.stderr if as_json else None)  # NOSONAR S8705: explicit local administrator invocation.
    if status in (0, 1):
        export_latest_campaign(helper, args.output, as_json=as_json, run_id=run_id, execution_id=execution_id)
    return status


def main(argv=None):
    args = parser().parse_args(argv)
    try:
        if args.command == "observe":
            current = discover()
            selected = args.target or [name for name in ("vela", "plasma") if name in current["targets"]]
            if args.dry_run:
                from .campaign import execution_selection
                print(json.dumps(execution_selection(current, selected, case="observe", fast=args.fast, seed=args.seed,
                    phases=args.phase, exercise=False, vela_sync_test=args.vela_sync_test), indent=2))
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
                print("Launcher code: up to date with this package" if args.packaged else
                      "Launcher code: up to date with this checkout")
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
            status = subprocess.call(command, env=SAFE_ENV)  # NOSONAR S8705: fixed launcher/parser, shell-free local CLI.
            if args.command == "session-test" and status in (0, 1):
                try:
                    export_latest_pilot(helper, args.output)
                except (BenchError, OSError, subprocess.TimeoutExpired) as exc:
                    print(f"vela-bench: automatic report export failed: {exc}", file=sys.stderr)
            return status
        if args.command == "phases":
            from .workloads import PHASES as AVAILABLE
            from .measurements import PHASES as CLIENT
            from .platform_workloads import PHASES as PLATFORM
            data = {name: dict(info, implemented=name in ("check", "calibrate", "report") or name in AVAILABLE,
                               client_measurements_available=name in CLIENT,
                               platform_measurements_available=name in PLATFORM,
                               exercise_available=name not in ("check", "calibrate", "report")) for name, info in PHASES.items()}
            if args.json:
                print(json.dumps(data, indent=2))
            else:
                for name, info in data.items():
                    state = "available" if info["implemented"] else "planned"
                    if info["client_measurements_available"]:
                        state = "client-only"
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
                    return run_calibration_campaign(args, list(plan["targets"]), "calibrate", campaign["seed"], phases=plan["phases"])
                if args.resume:
                    raise BenchError("Requested phase cannot be resumed: its measurement scenarios are not implemented")
                if plan["takeover"]:
                    raise BenchError("Selected measurement scenarios are not implemented. No sessions or settings were changed.")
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
            result = compare_archives(args.left, args.right)
            print(json.dumps(result, indent=2) if args.json else result["reason"] + "\n" + json.dumps(result["differences"], indent=2))
            return 0
        if args.command in ("status", "report") and (args.archive / "manifest.json").exists():
            manifest = read_json(args.archive / "manifest.json")
            if not isinstance(manifest, dict):
                raise BenchError('Archive manifest must be a JSON object')
            if manifest.get("kind") in ("calibration-campaign-export", "execution-campaign-export"):
                result = read_export(args.archive)
                if args.command == "report":
                    render_export(args.archive, result)
                print(json.dumps(result, indent=2) if args.json else
                      f"Stage: {result['stage']}; selection complete: {result['selection_complete']}; P0: {result['qualification']['status']}; full suite: False")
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
