#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Serial P5 workload runs on headless Vela and virtual KWin, without seat access."""

import argparse
from datetime import datetime, UTC
import fcntl
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import selftest
from private_runtime import private_directory
from vela_bench import BenchError, activity, corpus, series, suite
from vela_bench.archive import append_event, atomic_json, atomic_text, read_json
from vela_bench.diagnostics import FRAMES, parse_probe, read_bounded_text, SCENARIOS
from vela_bench.discovery import discover, file_hash
from vela_bench.model import fingerprint, load_campaign, make_plan, MEASUREMENTS, vela_environment
from vela_bench.qualification import calibration_evidence

TESTS = Path(__file__).resolve().parent
ROOT = TESTS.parents[1]
KIND = "private-wayland-lab-v1"
LIMITS = [
    "Virtual outputs and presentation clocks. No physical input, scanout or optical timing.",
    "Vela and KWin use different fixture protocols. No cross-desktop ranking.",
    "The CPU contention fixture pins at most two workers.",
    "Overhead uses NoNewPrivileges on both private desktops, so the scheduled priority may differ from a full login.",
    "Resource accounting covers a private user slice including the controller and clients. "
    "It does not cover an entire login UID, shared services, host-side GPU work or energy.",
    "The client and scaling fixtures isolate compositors. Shell scenarios and overhead include native shells.",
]


def schedule(targets, phases, fast, seed, client_only=False, vela_sync_test=False):
    if (any(type(flag) is not bool for flag in (fast, client_only, vela_sync_test))
            or type(seed) is not int or not 0 <= seed < 2**32):
        raise BenchError("Invalid private workload selection")
    if client_only and any(phase not in suite.DESKTOP_PHASES for phase in phases):
        raise BenchError("--client-only selects neutral responsiveness, motion or slow-apps")
    if vela_sync_test and (not client_only or targets != ["vela"]):
        raise BenchError("Private diagnostic runs require --client-only --target vela")
    config = dict(load_campaign(), seed=seed)
    inventory = {"targets": {"vela": {"backend": "headless"}, "plasma": {"backend": "virtual"}},
                 "environment": {}, "suite": {"lab": KIND}}
    plan = make_plan(config, inventory, targets=targets, phases=phases, fast=fast, vela_sync_test=vela_sync_test)
    if plan.get("execution_mode") != "suite":
        raise BenchError("The private lab supports the five measurement phases")
    result, controls = [], set()
    for block in plan["blocks"]:
        if client_only and block["track"] != "client":
            continue
        target, repetition = block["target"], block["repetition"]
        # The controls run on their own disposable desktops. No physical
        # qualification or reuse of a calibration across live sessions.
        if (target, repetition) not in controls:
            controls.add((target, repetition))
            result.append({"id": f"controls-{target}-r{repetition}", "target": target,
                           "phase": "controls", "track": "controls", "repetition": repetition})
        result.append({k: block[k] for k in ("id", "phase", "track", "target", "repetition", "workload",
                                               "measurement_spec", "primary_cases", "optional_cases")})
    return [dict(row, vela_sync_test=vela_sync_test) for row in result]


def launch(block, build):
    """Fixed commands only. Neither paths nor commands are loaded from evidence."""
    target, phase, track = block["target"], block["phase"], block["track"]
    if track in ("client", "controls"):
        args = [str(TESTS / "session_integration.py"), target]
        if block["vela_sync_test"]:
            args.append("--vela-sync-test")
        if track == "client":
            args.append("--p2-" + phase)
        timeout, variable = (1200 if phase == "slow-apps" else 240), "VELA_SELFTEST_EVIDENCE"
    elif track == "desktop":
        args = [str(TESTS / "desktop_integration.py"), *(["--plasma"] if target == "plasma" else []), phase]
        timeout, variable = 900, "VELA_P3_EVIDENCE"
    else:
        if target == "vela":
            args = [str(TESTS / "p4_integration.py")]
        else:
            args = [str(TESTS / "plasma_scaling_integration.py"), str(build / "tools/vela-bench-desktop")]
            if phase == "scaling":
                args.append("--full")
        if phase == "overhead":
            args.append("--resources")
        timeout, variable = 900, "VELA_P4_EVIDENCE"
    return [sys.executable, *args], timeout, variable


def environment(build, targets):
    observed = discover()
    binaries = [*sorted((build / "tools").glob("vela-*")), build / "compositor/vela-compositor", build / "shell/vela-shell"]
    files = {str(path.relative_to(build)): file_hash(path) for path in binaries if path.is_file() and os.access(path, os.X_OK)}
    if (not all(files.values()) or "tools/vela-bench-probe" not in files
            or ("vela" in targets and "compositor/vela-compositor" not in files)):
        raise BenchError("Build the native tools and desktops before starting the private lab")
    system_tools = {}
    if "plasma" in targets:
        from desktop_integration import activity_manager
        for name in ("kwin_wayland", "plasmashell", "kactivitymanagerd", "kbuildsycoca6"):
            try:
                path = activity_manager() if name == "kactivitymanagerd" else shutil.which(name, path="/usr/bin:/bin")
            except FileNotFoundError:
                path = None
            system_tools[name] = {"executable": path, "sha256": file_hash(path) if path else None}
        if not system_tools["kwin_wayland"]["sha256"]:
            raise BenchError("The private lab requires kwin_wayland for Plasma")
    return {"source_fingerprint": selftest.source_fingerprint(), "binaries": files,
            "python": sys.version, "environment": observed["environment"], "plasma": system_tools}


def private_run(block, directory, build):
    command, timeout, variable = launch(block, build)
    with private_directory(prefix="vela-lab-") as runtime:
        env = {"XDG_RUNTIME_DIR": runtime,
               "VELA_BUILD": str(build), "VELA_SELFTEST_PRIVATE_BUS": "1",
               "VELA_SELFTEST_SLICE": "vela_selftest_" + uuid.uuid4().hex + ".slice",
               variable: str(directory / "evidence")}
        if block["phase"] == "scaling":
            env["VELA_TEST_CORPUS"] = "full"
        status, error = selftest.execute(command, directory / "test.log", env, timeout)
    if error or status:
        raise BenchError(error or f"Private controller exited with status {status}. See {directory.name}/test.log")


def require_binary(binaries, tool, digest):
    if (not isinstance(digest, str) or not re.fullmatch("[0-9a-f]{64}", digest)
            or not isinstance(binaries, dict) or binaries.get("tools/" + tool) != digest):
        raise BenchError(f"Private {tool} identity differs from the plan")


def audit_corpus_binaries(inventory, binaries):
    # Full private scaling describes every installed helper, even if a runtime
    # capability (such as the browser sandbox) prevents measuring its cases.
    for item in corpus.validate_inventory(inventory).values():
        require_binary(binaries, item["tool"], item.get("binary_sha256"))


def audit_controls(directory, target, binaries):
    receipt = read_json(directory / "selftest-result.json")
    expected = [*SCENARIOS, "input", "input-capture", "input-delay"]
    if (receipt.get("status") != "passed" or receipt.get("target") != target
            or receipt.get("controls") != expected or receipt.get("physical_acceptance") is not False
            or receipt.get("real_user_manager") is not True or receipt.get("cleanup_verified") is not True):
        raise BenchError("Private controls did not verify the entire selection")
    for label, delay in SCENARIOS.items():
        data = read_json(directory / f"{target}-{label}.json")
        numbers = {"returncode": 0, "frames": FRAMES, "client_delay_ms": delay}
        if (not isinstance(data, dict) or data.get("status") != "complete"
                or data.get("target") != target or data.get("scenario") != label
                or any(type(data.get(key)) is not int or data[key] != value for key, value in numbers.items())):
            raise BenchError(f"Invalid private {target} {label} control receipt")
        require_binary(binaries, "vela-bench-probe", data.get("probe_sha256"))
        raw = read_bounded_text(directory / f"{target}-{label}.jsonl")
        if parse_probe(raw, delay=delay) != data.get("metrics"):
            raise BenchError("Control feedback differs from the original stream")
    results = calibration_evidence(directory, target, expected_mode={"width": 1920, "height": 1080}, private=True)
    if any(v.get("target") != target or v.get("method") != v["metrics"]["method"] for v in results.values()):
        raise BenchError("Private input calibration target or method changed")
    return {name: v["metrics"]["injection_to_presentation_upper_ms"]["p50"] for name, v in results.items()}


def check_workloads(identities, block):
    """Rebuild the series inputs from verified files, including on resume."""
    target, phase = block["target"], block["phase"]
    if phase == "slow-apps":
        inputs = {("placement", block["track"]): suite.load_placement(block)}
    elif phase == "scaling":
        inventory = block["audit"]["measurements"]["corpus_inventory"]
        qt = inventory["qt-wayland"]["description"]
        inputs = {("corpus",): inventory, ("application",): suite.application_identity(qt, description=True)}
    elif phase == "overhead":
        sample = block["audit"]["measurements"]["scenarios"]["local-application"]
        inputs = {("application",): suite.application_identity(sample["resources"]["workload"])}
    else:
        return
    for kind, value in inputs.items():
        key = (target, *kind)
        if identities.get(key, value) != value:
            raise BenchError(f"Private {' '.join(kind)} changed for {target} in {block['id']}")
    identities.update({(target, *k): v for k, v in inputs.items()})


def audit_case(block, directory, binaries, *, identities=None):
    """Independently reopen raw files. A clean process exit is insufficient."""
    import private_renderer
    target, phase, track = block["target"], block["phase"], block["track"]
    scope = read_json(directory / "development-scope.json")
    if scope.get("physical_acceptance") is not False or scope.get("target", target) != target:
        raise BenchError("Invalid private evidence scope")
    renderer = private_renderer.audit(directory, target)
    runtime = directory / "runtime-profile.json"
    if block["vela_sync_test"] != runtime.exists():
        raise BenchError("Private runtime profile differs from plan")
    if track == "controls":
        if block["vela_sync_test"]:
            receipt = read_json(runtime)
            if (target != "vela" or receipt.get("environment") != vela_environment(True)
                    or receipt.get("scanout_policy", {}).get("envDisabled") is not True
                    or receipt.get("gpu_wait_log_verified") is not True or receipt.get("physical_acceptance") is not False):
                raise BenchError("Invalid private diagnostic profile")
        return {"control_p50_ms": audit_controls(directory, target, binaries), "renderer": renderer}
    if track == "client":
        import private_p2
        saved = private_p2.audit(directory)
        if (saved["target"] != target or saved["workload"] != phase or saved["method"] != block["workload"]
                or saved["vela_sync_test"] is not block["vela_sync_test"]):
            raise BenchError("Private P2 workload or runtime mismatch")
        result = read_json(directory / phase / f"{target}-measurements.json")
    elif track == "desktop":
        import desktop_integration
        result = desktop_integration.audit_private(directory, target, phase)
        receipt = read_json(directory / "controller-complete.json")
        if (receipt["target"] != target or receipt["phase"] != phase or receipt["raw_audit"] is not True
                or receipt["real_user_manager"] is not True or receipt["actions"] != len(suite.actions(result))
                or receipt["physical_acceptance"] is not False):
            raise BenchError("Missing complete private desktop receipt")
    elif phase == "scaling":
        import p4_fixture
        if scope.get("mode") != "full":
            raise BenchError("Expected complete pattern and toolkit selection")
        result = p4_fixture.audit(directory)
        audit_corpus_binaries(result["corpus_inventory"], binaries)
    else:
        import private_resources
        result = private_resources.audit(directory)
    key = "desktop_observation" if track == "desktop" else "measurements"
    verified = dict(block, status="complete", audit={"status": "passed", key: result})
    states = suite.case_coverage(verified)
    gaps = []
    record = {"profile": scope["profile"], "case_status": states, "renderer": renderer,
              "series": series.statistics_by_block([verified], gaps=gaps), "metric_gaps": gaps,
              "primary_complete": all(states[name] == "valid" for name in block["primary_cases"])}
    if phase == "slow-apps":
        record["device"] = suite.gpu_identity(verified)
    if phase == "scaling":
        record["toolkits"] = result["corpus_availability"]
    if identities is not None:
        check_workloads(identities, verified)
    return record


def digests(directory):
    values = {}
    for path in sorted(directory.rglob("*")):
        if path.is_symlink() or not (path.is_dir() or path.is_file()):
            raise BenchError("Unexpected file in private evidence")
        if path.is_file():
            digest = file_hash(path)
            if not digest:
                raise BenchError("Unreadable private evidence")
            values[path.relative_to(directory).as_posix()] = digest
    return values


def read_plan(output, *, historical=False):
    plan = read_json(output / "plan.json")
    if (not isinstance(plan, dict) or plan.get("kind") != KIND or plan.get("physical_acceptance") is not False
            or output.joinpath("plan.json").is_symlink()
            or plan.get("limitations") != LIMITS or not isinstance(plan.get("blocks"), list)
            or plan.get("fingerprint") != fingerprint({k: v for k, v in plan.items() if k != "fingerprint"})):
        raise BenchError("Private campaign selection or scope changed")
    if plan.get("activity_method") != activity.METHOD and (not historical or "activity_method" in plan):
        raise BenchError("Unexpected private system activity method")
    expected = schedule(**plan["selection"])
    if historical:
        expected = suite.archive_methods(expected, plan["blocks"])
    if plan["blocks"] != expected:
        raise BenchError("Private campaign selection or scope changed")
    return plan


def records(output, plan, *, reopen, identities=None):
    completed = []
    if identities is None:
        identities = {}
    for block in plan["blocks"]:
        path = output / block["id"]
        checkpoint = path / "complete.json"
        if path.is_symlink() or checkpoint.is_symlink():
            raise BenchError("Unexpected symlink in the private campaign")
        if not checkpoint.exists():
            continue
        data = read_json(checkpoint)
        attempt = data["attempt"]
        if (data["id"] != block["id"] or type(attempt) is not int or attempt < 1
                or data["plan_fingerprint"] != plan["fingerprint"]):
            raise BenchError("Private checkpoint does not match the fixed block")
        if reopen:
            folder = path / f"attempt-{attempt}"
            if (not folder.is_dir() or folder.is_symlink() or not data["files"]
                    or (folder / "failed.json").exists() or data["files"] != digests(folder)):
                raise BenchError("Changed evidence in " + block["id"])
            actual = audit_case(block, folder / "evidence", plan["identity"]["binaries"], identities=identities)
            if "activity_method" in plan:
                actual["system_activity"] = activity.audit(read_json(folder / "activity.json"), activity.SESSION)
            if fingerprint(actual) != fingerprint(data["result"]):
                raise BenchError("Reopened private metrics disagree with " + block["id"])
        completed.append(data)
    return completed


def failed_records(output, plan, completed):
    failed = {}
    finished = {row["id"] for row in completed}
    for block in plan["blocks"]:
        name = block["id"]
        if name in finished:
            continue
        base = output / name
        if base.is_symlink():
            raise BenchError("Unexpected symlink in the private campaign")
        for marker in base.glob("attempt-*/failed.json"):
            row = read_json(marker)
            attempt = row["attempt"]
            if (marker.is_symlink() or marker.parent.is_symlink() or type(attempt) is not int or attempt < 1
                    or marker.parent.name != f"attempt-{attempt}" or row["id"] != name
                    or row["plan_fingerprint"] != plan["fingerprint"] or not isinstance(row["error"], str)):
                raise BenchError("Invalid private failure receipt")
            if attempt > failed.get(name, {}).get("attempt", 0):
                failed[name] = {"attempt": attempt, "error": row["error"]}
    return failed


def summary(plan, completed, failures):
    profiles, devices, accepted, renderers = {}, {}, {}, {}
    batches, gaps = [], []
    for row in completed:
        result = row["result"]
        block = next(b for b in plan["blocks"] if b["id"] == row["id"])
        target = block["target"]
        key = "/".join(block[k] for k in ("target", "phase", "track"))
        if renderers.setdefault(key, result["renderer"]) != result["renderer"]:
            raise BenchError("Renderer identity changed within a series")
        accepted[row["id"]] = {"attempt": row["attempt"], "seconds": row["seconds"],
                               "checkpoint": fingerprint(row), "primary_complete": result.get("primary_complete", True)}
        if "system_activity" in result:
            accepted[row["id"]]["system_activity"] = result["system_activity"]
        if "control_p50_ms" in result:
            accepted[row["id"]]["control_p50_ms"] = result["control_p50_ms"]
            continue
        if f"controls-{target}-r{block['repetition']}" not in accepted:
            raise BenchError("Private measurements lack the controls for this repetition")
        if profiles.setdefault(key, result["profile"]) != result["profile"]:
            raise BenchError("Virtual output profile changed within a series")
        if "device" in result and devices.setdefault(key, result["device"]) != result["device"]:
            raise BenchError("GPU identity changed within a series")
        accepted[row["id"]]["case_status"] = result["case_status"]
        if "toolkits" in result:
            accepted[row["id"]]["toolkits"] = result["toolkits"]
        batches.append(result["series"])
        gaps.extend(result["metric_gaps"])
    done = len(completed) == len(plan["blocks"]) and all(v["primary_complete"] for v in accepted.values())
    return {"kind": KIND, "run_id": plan["run_id"], "plan_fingerprint": plan["fingerprint"],
            "selection": plan["selection"], "virtual_matrix_complete": done,
            "physical_acceptance": False, "full_suite_complete": False, "performance_comparison_available": False,
            "limitations": LIMITS, "accepted": accepted, "failed": failures, "profiles": profiles,
            "load_devices": devices, "renderers": renderers, "series": series.combine_series(batches), "metric_gaps": gaps}


def render(output, data):
    from vela_bench.presentation import _activity, _charts, _details, _e, _json, _metric_gaps, _start, _statistics_table
    chunks = [_start("Private Wayland lab"), f'<p class="run">{_e(data["run_id"])}</p></header>',
              '<p class="warn">Virtual outputs and fixture input. Physical acceptance and performance ranking are '
              'outside the scope of this archive.</p>', "<h2>Scope</h2><ul>",
              *["<li>" + _e(item) + "</li>" for item in LIMITS], "</ul>",
              '<p>Animation intervals use the presentation timestamps reported to the client. A virtual backend '
              'can report a commit before the compositor simulates the next refresh. An interval over 1.5 periods '
              'counts a gap in this client stream. It cannot establish a missed display refresh.</p>',
              f'<p>Virtual matrix complete <b>{data["virtual_matrix_complete"]}</b></p>',
              _details("Selection and virtual output modes", _json([data["selection"], data["profiles"]])),
              _details("Compositor renderers", _json(data["renderers"])),
              _details("Vulkan load devices", _json(data["load_devices"])),
              _details("Accepted blocks and coverage", _json(data["accepted"]))]
    chunks.append(_activity(data["accepted"].items(), private=True))
    if data["selection"]["vela_sync_test"]:
        chunks.append('<p class="warn">Diagnostic Vela session. Both scanout and readiness waiting are disabled. '
                      'These samples must stay separate from the default profile.</p>')
    if data["failed"]:
        chunks += ["<h2>Failed blocks</h2>", _json(data["failed"])]
    chunks.append(_metric_gaps(data["metric_gaps"]))
    for target in data["selection"]["targets"]:
        chunks.append("<h2>" + _e(target) + "</h2><p>Each row gives the median of independent block values. "
                      "Brackets preserve interval bounds. A single block has no replication. "
                      "The p95 requires at least 100 observations within a block.</p>")
        chunks.append(_charts([r for r in data["series"] if r["target"] == target]))
        for phase in data["selection"]["phases"]:
            rows = [r for r in data["series"] if r["target"] == target and r["phase"] == phase]
            chunks.append(_details(phase + f" · {len(rows)} statistics", _statistics_table(rows)))
    chunks.append('<p><a href="./plan.json">Plan and build identities</a> · '
                  '<a href="./summary.json">Machine-readable statistics</a></p></body></html>')
    atomic_text(output / "report.html", "".join(chunks))


def verify(output):
    with (output / "plan.json").open() as lock:
        fcntl.flock(lock.fileno(), fcntl.LOCK_SH | fcntl.LOCK_NB)
        plan = read_plan(output, historical=True)
        saved = read_json(output / "summary.json")
        completed = records(output, plan, reopen=True)
        data = summary(plan, completed, failed_records(output, plan, completed))
        if fingerprint(data) != fingerprint(saved):
            raise BenchError("Private campaign summary differs from reopened evidence")
        return data


def run(output, plan, build):
    if environment(build, plan["selection"]["targets"]) != plan["identity"]:
        raise BenchError("Build, sources or environment changed. Start a new private campaign")
    identities = {}
    completed = records(output, plan, reopen=True, identities=identities)
    finished = {r["id"] for r in completed}
    if len(finished) == len(plan["blocks"]) and any(
            not row["result"].get("primary_complete", True) for row in completed):
        # A crash can separate the last durable checkpoint from summary/report
        # publication. Rebuild below without repeating an unsupported workload.
        print("No retryable blocks. Check unsupported capabilities and start a new private campaign", file=sys.stderr)
    failures = failed_records(output, plan, completed)
    journal = output / "events.jsonl"
    for i, block in enumerate(plan["blocks"], 1):
        name = block["id"]
        if name in finished:
            continue
        if block["track"] != "controls" and f"controls-{block['target']}-r{block['repetition']}" not in finished:
            append_event(journal, {"event": "deferred", "block": name, "reason": "missing controls"})
            continue
        if environment(build, plan["selection"]["targets"]) != plan["identity"]:
            raise BenchError("Sources, binaries or guest identity changed during the campaign")
        base = output / name
        if base.is_symlink():
            raise BenchError("Unexpected symlink in the private campaign")
        base.mkdir(mode=0o700, exist_ok=True)
        number = 1
        while (base / f"attempt-{number}").exists():
            number += 1
        directory = base / f"attempt-{number}"
        directory.mkdir(mode=0o700)
        print(f"[lab {i}/{len(plan['blocks'])}] {name}, attempt {number}", flush=True)
        append_event(journal, {"event": "start", "block": name, "attempt": number})
        start = time.monotonic()
        try:
            # Context belongs to the guest, outside the private desktop and
            # its B5 slice. No polling inside a measurement window.
            samples = {"before-session": activity.snapshot()}
            private_run(block, directory, build)
            samples["after-session"] = activity.snapshot()
            atomic_json(directory / "activity.json", samples)
            # A rejected attempt must not establish the reference for a retry.
            candidate = identities.copy()
            result = audit_case(block, directory / "evidence", plan["identity"]["binaries"], identities=candidate)
            result["system_activity"] = activity.audit(samples, activity.SESSION)
            if environment(build, plan["selection"]["targets"]) != plan["identity"]:
                raise BenchError("Build or runtime identity changed during a block")
            seconds = round(time.monotonic() - start, 3)
            row = {"id": name, "attempt": number, "seconds": seconds, "result": result,
                   "plan_fingerprint": plan["fingerprint"], "files": digests(directory)}
            # Reject a changed renderer, mode or load device before publishing
            # an immutable checkpoint. Earlier repetitions remain retryable.
            by_id = {entry["id"]: entry for entry in [*completed, row]}
            ordered = [by_id[b["id"]] for b in plan["blocks"] if b["id"] in by_id]
            summary(plan, ordered, {})
        except (BenchError, OSError, RuntimeError, ValueError, KeyError, TypeError,
                subprocess.TimeoutExpired, KeyboardInterrupt) as exc:
            interrupted = isinstance(exc, KeyboardInterrupt)
            event = "interrupted" if interrupted else "failed"
            failures[name] = {"attempt": number, "error": "Interrupted by operator" if interrupted else str(exc)}
            atomic_json(directory / "failed.json", {"id": name, "plan_fingerprint": plan["fingerprint"],
                                                    **failures[name]})
            append_event(journal, {"event": event, "block": name, **failures[name]})
            print(f"[lab] {name} {event} · {failures[name]['error']}", flush=True)
            if interrupted or isinstance(exc, selftest.CleanupError):
                # private_run has already unwound the owned scope. Do not
                # start a new session after cancellation or uncertain cleanup.
                data = summary(plan, completed, failures)
                atomic_json(output / "summary.json", data)
                render(output, data)
                raise
        else:
            atomic_json(base / "complete.json", row)
            identities = candidate
            completed = ordered
            finished.add(name)
            failures.pop(name, None)
            append_event(journal, {"event": "complete", "block": name, "attempt": number, "seconds": seconds})
            print(f"[lab] {name} audited ({seconds:.1f} s)", flush=True)
        atomic_json(output / "summary.json", summary(plan, completed, failures))
    data = summary(plan, completed, failures)
    atomic_json(output / "summary.json", data)
    render(output, data)
    return data


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--plan", action="store_true", help="Print the private schedule without invoking instruments")
    mode.add_argument("--output", type=Path, help="New evidence directory")
    mode.add_argument("--resume", type=Path, help="Reopen and retain accepted checkpoints, retry incomplete blocks")
    mode.add_argument("--audit", type=Path, help="Reopen evidence and recompute statistics without a compositor")
    parser.add_argument("--build", type=Path, default=Path("build"))
    parser.add_argument("--phase", action="append", choices=MEASUREMENTS)
    parser.add_argument("--target", action="append", choices=("vela", "plasma"))
    parser.add_argument("--client-only", action="store_true", help="Run the neutral client and controls only")
    parser.add_argument("--vela-sync-test", action="store_true",
                        help="Separate diagnostic client run with Vela scanout and readiness waiting disabled")
    parser.add_argument("--fast", action="store_true", help="One complete repetition per target and phase")
    parser.add_argument("--seed", type=int)
    args = parser.parse_args(argv)
    try:
        if (args.audit or args.resume) and (args.phase or args.target or args.fast or args.seed is not None
                                            or args.client_only or args.vela_sync_test):
            parser.error("Audit and resume use the archived selection")
        if args.audit:
            data = verify(args.audit)
            print(f"Verified {len(data['accepted'])} private checkpoints. Physical acceptance is excluded.")
            return 0 if data["virtual_matrix_complete"] else 1
        phases = suite.DESKTOP_PHASES if args.client_only else MEASUREMENTS
        selection = {"targets": args.target or ["vela", "plasma"], "phases": args.phase or list(phases),
                     "fast": args.fast, "seed": args.seed or 0, "client_only": args.client_only,
                     "vela_sync_test": args.vela_sync_test}
        if args.plan:
            blocks = schedule(**selection)
            print(json.dumps({"scope": KIND, "selection": selection, "limitations": LIMITS,
                              "order": [b["id"] for b in blocks]}, indent=2))
            return 0
        if os.geteuid() == 0 or not __debug__:
            parser.error("Use an unprivileged user with a user manager and Python checks enabled")
        output = (args.output or args.resume).resolve()
        build = args.build.resolve()
        if args.output:
            slots = schedule(**selection)
            identity = environment(build, selection["targets"])
            plan = {"kind": KIND, "run_id": uuid.uuid4().hex, "started": datetime.now(UTC).isoformat(),
                    "selection": selection, "blocks": slots, "physical_acceptance": False, "limitations": LIMITS,
                    "identity": identity, "activity_method": activity.METHOD}
            plan["fingerprint"] = fingerprint(plan)
            output.mkdir(mode=0o700, parents=True, exist_ok=False)
            atomic_json(output / "plan.json", plan)
        with (output / "plan.json").open() as lock:
            fcntl.flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
            data = run(output, read_plan(output), build)
        print(f"Private matrix complete {data['virtual_matrix_complete']} · {output / 'report.html'}")
        return 0 if data["virtual_matrix_complete"] else 1
    except (BenchError, OSError, RuntimeError, KeyError, ValueError, TypeError, subprocess.TimeoutExpired) as exc:
        print(f"vela-bench-lab: {exc}", file=sys.stderr)
        return 2
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    raise SystemExit(main())
