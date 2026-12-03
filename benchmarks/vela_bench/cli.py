# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import json
import os
import subprocess
from pathlib import Path
import sys

from . import BenchError, VERSION
from .archive import decode_json
from .diagnostics import export_report
from .host import Host, Layout, SAFE_ENV, install, personal_homes, require_current_launcher, require_root, setup_preview, trusted, uninstall, update_launcher
from .pilot import preview
from .qualification import qualification_blocks


def parser():
    root = argparse.ArgumentParser(description="Vela benchmark P0 session and instrument checks")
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
    qualification.add_argument("--yes", action="store_true")
    qualification.add_argument("--dry-run", action="store_true")
    commands.add_parser("recover", help="Retry restoration of a stopped P0 pilot (root)")
    removal = commands.add_parser("uninstall", help="Remove owned setup resources, preserving result evidence")
    removal.add_argument("--dry-run", action="store_true")
    return root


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
    uid, gid = os.environ.get("SUDO_UID", ""), os.environ.get("SUDO_GID", "")
    if (os.geteuid() == 0 and uid.isascii() and uid.isdigit() and gid.isascii() and gid.isdigit()
            and int(uid) > 0 and int(gid) > 0):
        directory = _export_as_operator(output, data, int(uid), int(gid))
    else:
        directory = export_report(output, data)
    diagnostics = ("not requested" if not data.get("diagnostics_requested") else
                   "complete" if data["diagnostics_complete"] else "incomplete")
    print(f"Pilot: {data['result']}; presentation diagnostics: {diagnostics}")
    print(f"Report: {directory / 'report.html'}")


def main(argv=None):
    args = parser().parse_args(argv)
    try:
        if args.command == "qualify":
            if args.dry_run:
                selected = list(preview(args.target)["targets"])
                print(json.dumps({"kind": "p0-qualification", "blocks": qualification_blocks(selected),
                                  "hardware_required": True, "qualification_proven": False}, indent=2))
                return 0
            require_root()
            helper = Layout().helper
            trusted(helper)
            require_current_launcher()
            command = ["/usr/bin/python3", "-I", str(helper), "qualify"]
            for target in args.target or []:
                command += ["--target", target]
            if args.yes:
                command.append("--yes")
            return subprocess.call(command, env=SAFE_ENV)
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
                print(json.dumps(preview(args.target, args.seconds, args.probe, args.conditions, args.calibrate), indent=2))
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
            status = subprocess.call(command, env=SAFE_ENV)  # NOSONAR S8705: fixed launcher/parser, shell-free local CLI.
            if args.command == "session-test" and status in (0, 1):
                try:
                    export_latest_pilot(helper, args.output)
                except (BenchError, OSError, subprocess.TimeoutExpired) as exc:
                    print(f"vela-bench: automatic report export failed: {exc}", file=sys.stderr)
            return status
    except (BenchError, OSError, subprocess.TimeoutExpired) as exc:
        print(f"vela-bench: {exc}", file=sys.stderr)
        return 2
    except KeyboardInterrupt:
        return 130
