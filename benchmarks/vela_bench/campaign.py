# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Common durable block executor for qualification, calibration and P1 exercises."""

import hashlib
import html
import json
import os
from pathlib import Path
import re
import shutil
import time
import uuid

from . import BenchError
from .archive import append_event, atomic_json, read_json
from .calibration import require_uinput
from .discovery import discover, file_hash
from .host import INSTRUMENTS, Layout, campaign_lock, load_setup, require_workers_stopped, trusted
from .model import MEASUREMENTS, fingerprint, load_campaign, make_plan
from .qualification import audit_pilot, qualification_summary


def identity(value):
    if not isinstance(value, str) or not re.fullmatch(r"[0-9a-f]{32}", value):
        raise BenchError("Invalid campaign identity")
    return value


def block_identity(value):
    phases = "|".join(("calibrate", *MEASUREMENTS))
    if not isinstance(value, str) or not re.fullmatch(
        rf"(?:(?:{phases})-(?:vela|plasma)-r[1-3]|(?:crash|hang)-(?:vela|plasma))", value
    ):
        raise BenchError("Invalid fixed campaign block identity")
    return value


def execution_selection(current, targets, *, case, fast, seed, phases, exercise):
    """Build trusted schedules from fixed selections, never an operator script."""
    if type(seed) is not int or not 0 <= seed <= 0xFFFFFFFF:
        raise BenchError("Campaign seed is outside uint32 range")
    if not exercise and not phases:
        return {
            "kind": "calibration-campaign",
            "case": case,
            "fast": fast,
            "seed": seed,
            "blocks": blocks_for(targets, case, seed),
            "scenario_revision": "p0-instruments-v1",
        }
    if case != "calibrate":
        raise BenchError("Phase execution cannot select fault qualification cases")
    if not exercise:
        raise BenchError("Selected measurement phases are not implemented; no sessions or settings were changed")
    config = load_campaign()
    config["seed"] = seed
    schedule = make_plan(
        config,
        {
            "targets": current["targets"],
            "environment": current.get("environment", {}),
            "suite": {"installed_files": current.get("launcher_files", {})},
        },
        phases=phases,
        targets=targets,
        fast=fast,
        exercise=True,
    )
    return {
        "kind": "execution-campaign",
        "case": "exercise",
        "fast": fast,
        "seed": seed,
        "blocks": [dict(block, fault=None) for block in schedule["blocks"]],
        "execution": schedule,
        "scenario_revision": schedule["scenario_revision"],
    }


def block_request(layout, run_id, block_id, target):
    directory = layout.base / "campaigns" / identity(run_id)
    trusted(directory, directory=True)
    for name in ("plan.json", "manifest.json"):
        trusted(directory / name)
    plan, manifest = read_json(directory / "plan.json"), read_json(directory / "manifest.json")
    if (
        plan.get("run_id") != run_id
        or plan.get("kind") != "execution-campaign"
        or plan.get("case") != "exercise"
        or manifest.get("plan_fingerprint") != fingerprint(plan)
    ):
        raise BenchError("Exercise request does not match its immutable campaign")
    matches = [block for block in plan["blocks"] if block["id"] == block_identity(block_id)]
    workload = "p1-instrument-controls-v1"
    if (
        len(matches) != 1
        or matches[0]["target"] != target
        or matches[0].get("workload") != workload
        or matches[0].get("fault")
        or matches[0].get("measurement_executed") is not False
    ):
        raise BenchError("Exercise request does not identify one fixed instrument-control block")
    return {
        "schema": 1,
        "campaign_run_id": run_id,
        "plan_fingerprint": fingerprint(plan),
        "block": matches[0],
        "workload": workload,
        "measurement_executed": False,
    }


def audit_block(source, block, plan, layout):
    audit = audit_pilot(source, block["target"], block["fault"])
    if plan["kind"] == "execution-campaign":
        expected = block_request(layout, plan["run_id"], block["id"], block["target"])
        state = read_json(source / "state.json")
        if "desktop_profile_policy" in plan.get("context", {}):
            audit["checks"]["desktop_profile_binding"] = (
                state.get("plan", {}).get("desktop_profile_policy") == plan["context"]["desktop_profile_policy"]
                and state.get("plan", {}).get("autostart_inventory") == plan["context"]["autostart_inventory"]
            )
        if audit["status"] != "passed":
            audit["error"] = state.get("error") or audit.get("error") or "Pilot did not pass lifecycle/instrument acceptance"
            return audit
        receipt = read_json(source / "block-workload.json")
        audit["checks"]["block_binding"] = state.get("campaign_block") == expected
        audit["checks"]["fixed_workload_complete"] = receipt == dict(expected, status="passed")
        audit["method"] = expected["workload"]
        audit["status"] = "passed" if all(audit["checks"].values()) else "failed"
    return audit


def blocks_for(targets, case, seed=0):
    if (
        not isinstance(targets, list)
        or not targets
        or len(set(targets)) != len(targets)
        or any(target not in ("vela", "plasma") for target in targets)
    ):
        raise BenchError("Campaign requires installed Vela/Plasma targets once each")
    if type(seed) is not int or not 0 <= seed <= 0xFFFFFFFF:
        raise BenchError("Campaign seed is outside uint32 range")
    if case not in ("calibrate", "all", "calibration", "crash", "hang"):
        raise BenchError("Unknown fixed qualification selection")
    blocks = []
    if case in ("calibrate", "all", "calibration"):
        for repetition in range(1, 2 if case == "calibrate" else 3):
            offset = (seed + repetition - 1) % len(targets)
            for target in targets[offset:] + targets[:offset]:
                blocks.append({
                    "id": f"calibrate-{target}-r{repetition}",
                    "target": target,
                    "repetition": repetition,
                    "fault": None,
                })
    if case != "calibrate":
        for fault in ("crash", "hang"):
            if case not in ("all", fault):
                continue
            for target in targets:
                blocks.append({"id": f"{fault}-{target}", "target": target, "repetition": 1, "fault": fault})
    return blocks


def context(host, layout, targets):
    from .input_isolation import POLICY
    from .pilot import resolve_targets
    from .session_profile import POLICY as PROFILE_POLICY, autostart_inventory

    setup = load_setup(host, layout)
    inventory = discover()
    return {
        "account_tag": setup["account_tag"],
        "uid": setup["uid"],
        "launcher_files": setup["files"],
        "input_policy": POLICY,
        "desktop_profile_policy": PROFILE_POLICY,
        "autostart_inventory": autostart_inventory(layout),
        "targets": resolve_targets(targets),
        "environment": inventory["environment"],
    }


def condition_identity(snapshot):
    brightness = snapshot["brightness"]
    return {
        "primary": snapshot["profile"]["primary"],
        "mode": snapshot["profile"]["mode"],
        "output_identities": snapshot.get("output_identities"),
        "brightness_endpoint": {
            key: brightness.get(key) for key in ("backend", "connector", "edid_sha256", "maximum", "bus", "device")
        },
        "power_sources": snapshot["power_sources"],
    }


def verify_failed_block_restoration(host, layout, source, plan):
    """Only a failed, fully recovered pilot may yield to an independent block.

    Missing state, integrity/audit failures after a successful pilot, changed
    hardware, incomplete cleanup and operator cancellation still stop execution.
    """
    trusted(source / "state.json")
    state = read_json(source / "state.json")
    if state.get("operator_cancelled"):
        raise KeyboardInterrupt
    if (
        state.get("stage") != "failed"
        or state.get("result") != "failed"
        or state.get("cleanup_errors") != []
        or state.get("conditions_restore", {}).get("status") != "passed"
    ):
        raise BenchError("Failed block has no verified complete restoration")
    if state.get("boot_id") != Path("/proc/sys/kernel/random/boot_id").read_text().strip():
        raise BenchError("Host rebooted during the failed block")
    snapshot = state.get("conditions_snapshot")
    if not isinstance(snapshot, dict) or condition_identity(snapshot) != resolved_conditions(
        source.parent.parent / "campaigns" / plan["run_id"], plan
    ):
        raise BenchError("Failed block differs from the immutable hardware conditions")
    if state.get("plan", {}).get("input_policy"):
        path = source / "input-isolation.json"
        if not path.is_file():
            raise BenchError("Failed block has no verified physical-input release evidence")
        trusted(path)
        guard = read_json(path)
        if not isinstance(guard, dict) or guard.get("release_verified_after_worker_exit") is not True:
            raise BenchError("Physical input release was not verified")
    # The terminal state is written at the end of ExecStopPost, just before
    # systemd retires the unit. Allow that short deactivation race to settle.
    deadline = time.monotonic() + 5
    while True:
        try:
            require_workers_stopped(host)
            break
        except BenchError:
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.1)
    setup = load_setup(host, layout)
    if host.pids(setup["uid"]) or layout.path(f"run/user/{setup['uid']}").exists():
        raise BenchError("Reserved account still has live processes or runtime state")
    return {"status": "allowed", "restoration": "verified", "reserved_uid_stopped": True}


def resolved_conditions(directory, plan):
    path = directory / "conditions.json"
    if not path.exists():
        return None
    trusted(path)
    record = read_json(path)
    value = record.get("conditions")
    if (
        record.get("schema") != 1
        or not isinstance(value, dict)
        or record.get("plan_fingerprint") != fingerprint(plan)
        or record.get("conditions_fingerprint") != fingerprint(value)
    ):
        raise BenchError("Resolved campaign conditions changed or belong to another plan")
    return value


def freeze_conditions(layout, run_id, snapshot):
    """Called by the supervised worker after its first active-VT snapshot.

    The declared plan stays immutable. This write-once resolution is bound
    to that plan and precedes any desktop launch or controlled setting.
    """
    directory = layout.base / "campaigns" / identity(run_id)
    trusted(directory, directory=True)
    plan = read_json(directory / "plan.json")
    manifest = read_json(directory / "manifest.json")
    if plan.get("run_id") != run_id or manifest.get("plan_fingerprint") != fingerprint(plan):
        raise BenchError("Campaign plan changed before hardware resolution")
    value = condition_identity(snapshot)
    previous = resolved_conditions(directory, plan)
    if previous is None:
        atomic_json(
            directory / "conditions.json",
            {
                "schema": 1,
                "plan_fingerprint": fingerprint(plan),
                "conditions_fingerprint": fingerprint(value),
                "conditions": value,
            },
        )
    elif previous != value:
        raise BenchError("Hardware conditions differ from the immutable campaign resolution")
    return value


def completion(directory, block):
    path = directory / "blocks" / block_identity(block["id"]) / "complete.json"
    if not path.exists():
        return None
    trusted(path)
    record = read_json(path)
    if record.get("block") != block or record.get("status") != "complete":
        raise BenchError("Campaign completion identity changed")
    source = directory.parent.parent / "pilots" / identity(record.get("pilot_run_id"))
    for name, digest in record.get("evidence", {}).items():
        if not re.fullmatch(r"[A-Za-z0-9_.-]+", name):
            raise BenchError("Unsafe completed-block evidence path")
        trusted(source / name)
        if file_hash(source / name) != digest:
            raise BenchError("Completed-block evidence changed; refusing resume")
    if not record.get("evidence") or record.get("audit", {}).get("status") != "passed":
        raise BenchError("Completed block has no accepted evidence")
    return record


def inspect_campaign(directory):
    directory = Path(directory)
    trusted(directory, directory=True)
    plan = read_json(directory / "plan.json")
    manifest = read_json(directory / "manifest.json")
    if (
        manifest.get("schema") != 1
        or manifest.get("plan_fingerprint") != fingerprint(plan)
        or plan.get("run_id") != directory.name
        or plan.get("kind") not in ("calibration-campaign", "execution-campaign")
    ):
        raise BenchError("Campaign plan identity or fingerprint changed")
    accepted = []
    for block in plan["blocks"]:
        record = completion(directory, block)
        if record:
            accepted.append({
                **block,
                "audit": record["audit"],
                "profile": record["profile"],
                "pilot_run_id": record["pilot_run_id"],
                "status": "complete",
            })
        else:
            block_dir = directory / "blocks" / block["id"]
            attempts = list(block_dir.glob("attempt-*.json"))
            if attempts:
                last = max(attempts, key=lambda path: int(path.stem.split("-")[-1]))
                attempt = read_json(last)
                accepted.append({
                    **block,
                    "status": attempt["status"],
                    "error": attempt.get("error"),
                    "pilot_run_id": attempt.get("pilot_run_id"),
                    "audit": attempt.get("audit", {}),
                })
            else:
                accepted.append({**block, "status": "not-run"})
    scheduled = plan["kind"] == "execution-campaign"
    qualification = (
        {"status": "not-requested", "checks": {}, "scope": "campaign-core-exercise"}
        if scheduled
        else qualification_summary(accepted, list(plan["context"]["targets"]))
    )
    conditions = resolved_conditions(directory, plan)
    if conditions is None and any(block["status"] == "complete" for block in accepted):
        raise BenchError("Completed campaign blocks have no resolved hardware conditions")
    result = {
        "schema": 1,
        "kind": plan["kind"],
        "run_id": plan["run_id"],
        "plan": plan,
        "resolved_conditions": conditions,
        "stage": manifest["stage"],
        "blocks": accepted,
        "qualification": qualification,
        "selection_complete": all(row["status"] == "complete" for row in accepted),
        "execution_complete": all(row["status"] in ("complete", "failed") for row in accepted),
        "failed_blocks": sum(row["status"] == "failed" for row in accepted),
        "full_suite_complete": False,
        "performance_comparison_available": False,
    }
    if scheduled:
        result.update(
            execution_mode="exercise",
            measurement_blocks_executed=0,
            families={
                name: (
                    "exercised-not-measured"
                    if all(b["status"] == "complete" for b in accepted if b.get("phase") == name)
                    else "exercise-incomplete"
                )
                if name in plan["execution"]["phases"]
                else "not-selected"
                for name in MEASUREMENTS
            },
        )
    return result


def require_campaign_instruments(layout, setup):
    """Fail on missing P0 instruments or uinput before asking for START."""
    for name in INSTRUMENTS:
        path = layout.helper.parent / name
        if str(path) not in setup["files"]:
            raise BenchError("Install all P0 instruments first: setup --tools-dir BUILD/tools")
        trusted(path)
    require_uinput()


def execute(
    host,
    targets=None,
    *,
    case="calibrate",
    resume=None,
    assume_yes=False,
    fast=False,
    seed=0,
    phases=None,
    exercise=False,
    layout=Layout(),
):
    from .pilot import begin, resolve_targets, tty_preconditions

    selected = list(resolve_targets(targets))
    tty_preconditions(host)
    require_workers_stopped(host)
    setup = load_setup(host, layout)
    with campaign_lock(layout):
        root = layout.base / "campaigns"
        root.mkdir(mode=0o700, exist_ok=True)
        trusted(root, directory=True)
        current = context(host, layout, selected)
        selection = execution_selection(
            current,
            selected,
            case=case,
            fast=fast,
            seed=seed,
            phases=phases,
            exercise=exercise,
        )
        selection["failure_policy"] = "continue-after-verified-restoration-v1"
        require_campaign_instruments(layout, setup)
        if resume:
            directory = root / identity(resume)
            previous = inspect_campaign(directory)
            plan = previous["plan"]
            if plan["context"] != current or any(plan.get(key) != value for key, value in selection.items()):
                raise BenchError("Resume requires identical installed versions, host, account, selection and mode")
        else:
            run_id = uuid.uuid4().hex
            directory = root / run_id
            directory.mkdir(mode=0o700)
            plan = {
                "schema": 1,
                "run_id": run_id,
                **selection,
                "context": current,
                "conditions": "primary/native/fixed/scale1/brightness100/performance",
            }
            atomic_json(directory / "plan.json", plan)
            atomic_json(directory / "manifest.json", {"schema": 1, "plan_fingerprint": fingerprint(plan), "stage": "planned"})
        atomic_json(layout.base / "campaign-active.json", {"run_id": plan["run_id"]})
        pending = [block for block in plan["blocks"] if completion(directory, block) is None]
        print(f"Campaign {plan['run_id']}: {len(pending)} pending blocks; completed blocks are retained.", flush=True)
        nominal = sum(block.get("measurement_budget_seconds", 30) + block.get("preparation_budget_seconds", 60) for block in pending)
        print(
            f"Provisional duration: about {max(1, round(nominal / 60))}–{max(1, round(nominal / 30))} minutes; "
            "hard per-block budget 900 seconds.",
            flush=True,
        )
        print("This takes over the machine, changes/restores hardware conditions and launches fresh isolated desktops.", flush=True)
        print("After START, the supervised worker activates the greeter VT to resolve and freeze the hardware profile.", flush=True)
        print(
            "A failed block is retained and later blocks continue after verified restoration. "
            "Cancellation, incomplete recovery or changed conditions stop the campaign.",
            flush=True,
        )
        print(
            "Physical keyboard/mouse input is blocked in benchmark desktops; the cursor is invisible. "
            "Ctrl+Alt+Esc aborts and restores the machine. Input hotplug invalidates the block.",
            flush=True,
        )
        if any(block["fault"] for block in pending):
            print("Fault qualification kills its worker or freezes only benchmark-UID processes; PID 1 must restore the machine.", flush=True)
        print("These are instrument/feasibility checks, not the five performance benchmarks.", flush=True)
        if exercise:
            print(
                f"P1 exercise: {', '.join(plan['execution']['phases'])}; "
                f"{plan['execution']['repetitions']} complete repetitions per target.",
                flush=True,
            )
            print("Every phase slot runs the same fixed instrument controls. Measurement scenarios are NOT executed.", flush=True)
        if not assume_yes and pending:
            try:
                authorized = input("Type START to run all selected blocks: ") == "START"
            except EOFError:
                authorized = False
            if not authorized:
                raise BenchError("Campaign not authorized")
        manifest = read_json(directory / "manifest.json")
        manifest["stage"] = "running"
        manifest.pop("error", None)
        atomic_json(directory / "manifest.json", manifest)
        active_phase = None
        for block in pending:
            block_dir = directory / "blocks" / block["id"]
            block_dir.mkdir(parents=True, exist_ok=True, mode=0o700)
            attempts = max((int(path.stem.split("-")[-1]) for path in block_dir.glob("attempt-*.json")), default=0) + 1
            attempt = {"attempt": attempts, "block": block, "pilot_run_id": uuid.uuid4().hex, "status": "running"}
            attempt_path = block_dir / f"attempt-{attempts:04d}.json"
            atomic_json(attempt_path, attempt)
            phase = block.get("phase", "qualify" if block["fault"] else "calibrate")
            if phase != active_phase:
                active_phase = phase
                append_event(directory / "events.jsonl", {"event": "phase-start", "phase": phase})
                print(f"[phase {phase}]", flush=True)
            append_event(directory / "events.jsonl", {"event": "block-start", **attempt})
            print(f"[{block['id']}] fresh profile/session/calibration; attempt {attempts}", flush=True)
            source = layout.base / "pilots" / attempt["pilot_run_id"]
            try:
                if context(host, layout, selected) != plan["context"]:
                    raise BenchError("Installed versions or environment changed during campaign")
                options = {"campaign_block_id": block["id"]} if exercise else {}
                outcome = begin(
                    host,
                    [block["target"]],
                    seconds=5,
                    assume_yes=True,
                    layout=layout,
                    presentation_probe=not block["fault"],
                    controlled=True,
                    calibrate=not block["fault"],
                    countdown=False,
                    run_id=attempt["pilot_run_id"],
                    fault=block["fault"],
                    campaign_run_id=plan["run_id"],
                    **options,
                )
                if outcome == 130:
                    raise KeyboardInterrupt
                audit = audit_block(source, block, plan, layout)
                attempt["audit"] = audit
                if audit["status"] != "passed":
                    raise BenchError(audit.get("error") or "Selected block did not pass its acceptance checks")
                state = read_json(source / "state.json")
                if condition_identity(state["conditions_snapshot"]) != resolved_conditions(directory, plan):
                    raise BenchError("Executed hardware condition differs from the immutable campaign condition")
                evidence = {}
                for path in source.iterdir():
                    if path.is_file() and not path.is_symlink():
                        trusted(path)
                        with path.open("rb") as stream:
                            os.fsync(stream.fileno())
                        evidence[path.name] = file_hash(path)
                source_fd = os.open(source, os.O_RDONLY | os.O_DIRECTORY)
                try:
                    os.fsync(source_fd)
                finally:
                    os.close(source_fd)
                attempt.update(status="complete", evidence=evidence, profile=state["conditions_snapshot"]["profile"])
                atomic_json(block_dir / "complete.json", attempt)
                atomic_json(attempt_path, attempt)
                append_event(directory / "events.jsonl", {"event": "block-complete", "block_id": block["id"], "attempt": attempts})
                print(f"Block passed: {block['id']}; acceptance checks and restoration verified.", flush=True)
                remaining_phase = [row for row in plan["blocks"] if row.get("phase", "qualify" if row["fault"] else "calibrate") == phase]
                if all(completion(directory, row) is not None for row in remaining_phase):
                    append_event(directory / "events.jsonl", {"event": "phase-complete", "phase": phase})
            except (BenchError, OSError, ValueError, KeyboardInterrupt) as exc:
                cancelled = isinstance(exc, KeyboardInterrupt)
                continuation = None
                if not cancelled:
                    try:
                        continuation = verify_failed_block_restoration(host, layout, source, plan)
                    except KeyboardInterrupt:
                        cancelled = True
                    except (BenchError, OSError, ValueError, KeyError, TypeError) as recovery_error:
                        attempt["continuation_blocked"] = str(recovery_error)
                attempt.update(
                    status="interrupted" if cancelled else "failed",
                    error="Operator interrupted the campaign" if cancelled else str(exc),
                )
                if continuation:
                    attempt["continuation"] = continuation
                atomic_json(attempt_path, attempt)
                manifest.update(stage="running" if continuation else "interrupted", error=attempt["error"])
                atomic_json(directory / "manifest.json", manifest)
                append_event(
                    directory / "events.jsonl",
                    {"event": "block-interrupted" if cancelled else "block-failed", "block_id": block["id"], "error": attempt["error"]},
                )
                print(f"Block {attempt['status']}: {attempt['error']}. Resume ID: {plan['run_id']}", flush=True)
                if continuation:
                    append_event(directory / "events.jsonl", {"event": "continue-after-failure", "block_id": block["id"], **continuation})
                    print("Restoration verified; continuing with the next independent block.", flush=True)
                    continue
                if attempt.get("continuation_blocked"):
                    print("Campaign stopped: " + attempt["continuation_blocked"], flush=True)
                return 130 if cancelled else 1
        result = inspect_campaign(directory)
        acceptable = result["selection_complete"]
        if case in ("all", "calibration"):
            checks = result["qualification"]["checks"]
            acceptable = acceptable and all(
                value for name, value in checks.items() if case == "all" or name.endswith(("/independent-calibrations", "/A-A-repeatability"))
            )
        manifest["stage"] = "done" if acceptable else "completed-with-failures" if result["failed_blocks"] else "qualification-failed"
        if acceptable:
            manifest.pop("error", None)
        atomic_json(directory / "manifest.json", manifest)
        print(
            f"Execution complete: {result['execution_complete']}; failed blocks: {result['failed_blocks']}; "
            f"selection passed: {result['selection_complete']}; P0 qualification: {result['qualification']['status']}",
            flush=True,
        )
        return 0 if acceptable else 1


def latest(layout=Layout()):
    pointer = layout.base / "campaign-active.json"
    trusted(pointer)
    return inspect_campaign(layout.base / "campaigns" / identity(read_json(pointer).get("run_id")))


def render_export(directory, data):
    def escape(value):
        return html.escape(str(value), quote=True)

    exercise = data.get("execution_mode") == "exercise"
    document = """<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; img-src 'self'; style-src 'unsafe-inline'">
<title>Vela campaign evidence</title><style>
body{font:16px/1.5 system-ui;max-width:75rem;margin:3rem auto;padding:0 1rem;background:#fafbfc;color:#18232b}
table{border-collapse:collapse;width:100%}td,th{text-align:left;padding:.5rem;border-bottom:1px solid #ccd4dc}
pre{white-space:pre-wrap;overflow-wrap:anywhere}img{max-width:100%}
</style>"""
    document += (
        "<h1>P1 campaign core exercise</h1><p>Scheduled phase slots ran fixed instrument controls only. "
        "Zero measurement blocks executed. The named benchmark families were not measured.</p>"
        if exercise
        else "<h1>Qualification and calibration</h1><p>Instrument acceptance evidence.</p>"
    )
    document += "<p>No comparative desktop performance ranking; the five-family suite is incomplete.</p>"
    document += (
        f"<p>Run: {escape(data['run_id'])}. Stage: {escape(data['stage'])}. "
        f"Selection complete: {escape(data['selection_complete'])}. P0: {escape(data['qualification']['status'])}.</p>"
    )
    if "execution_complete" in data:
        document += (
            f"<p>Execution finished: {escape(data['execution_complete'])}. Failed blocks: {escape(data['failed_blocks'])}. "
            "Failed blocks retain their diagnostics and are excluded from performance statistics.</p>"
        )
    if exercise:
        document += "<h2>Family coverage</h2><pre>" + escape(json.dumps(data["families"], indent=2)) + "</pre>"
    document += "<table><tr><th>Block</th><th>Phase</th><th>Target</th><th>Repetition</th><th>State</th><th>Acceptance</th></tr>"
    for block in data["blocks"]:
        document += (
            "<tr>"
            + "".join(
                f"<td>{escape(value)}</td>"
                for value in (
                    block["id"],
                    block.get("phase", "qualify" if block.get("fault") else "calibrate"),
                    block["target"],
                    block["repetition"],
                    block["status"],
                    block.get("audit", {}).get("status", "not-run"),
                )
            )
            + "</tr>"
        )
        if block.get("error"):
            document += f"<tr><td colspan='6'>{escape(block['error'])}</td></tr>"
    document += (
        "</table><h2>"
        + ("Qualification scope" if exercise else "P0 checks and repeatability")
        + "</h2><pre>"
        + escape(json.dumps(data["qualification"], indent=2))
        + "</pre>"
    )
    for block in data["blocks"]:
        calibration = block.get("audit", {}).get("calibration", {})
        if calibration:
            document += f"<h2>{escape(block['id'])}: instrument controls</h2>"
            document += "<table><tr><th>Condition</th><th>Actions</th><th>Input → reported presentation p50 (ms)</th><th>Reserved UID CPU (ms)</th></tr>"
            for name, sample in calibration.items():
                accounting, metrics = sample["session_accounting"], sample["metrics"]
                cpu = (accounting["cpu_usage_end_usec"] - accounting["cpu_usage_begin_usec"]) / 1000
                document += (
                    "<tr>"
                    + "".join(
                        f"<td>{escape(value)}</td>"
                        for value in (
                            name,
                            metrics["actions"],
                            f"{metrics['injection_to_presentation_upper_ms']['p50']:.3f}",
                            f"{cpu:.3f}",
                        )
                    )
                    + "</tr>"
                )
            document += "</table><p>Small instrument samples; CPU totals include each condition's complete workload and setup. No p99 or desktop ranking is inferred.</p>"
        document += f"<h2>{escape(block['id'])}</h2><pre>{escape(json.dumps(block.get('audit', {}), indent=2))}</pre>"
        for image in (f"{block['id']}/{block['target']}-capture-00.png", f"{block['id']}/{block['target']}-capture-11.png"):
            if (directory / image).is_file():
                document += f"<p><img src='{escape(image)}' alt='Original isolated-session calibration capture'></p>"
    document += "<p>Capture is calibrated for coarse state observations only; fine-grained desktop motion remains unsupported.</p>"
    document += "</html>\n"
    (directory / "report.html").write_text(document, encoding="utf-8")  # NOSONAR S8707: derived HTML inside newly created local export directory.


def _collect_evidence_entries(data, layout):
    """Return validated (relative_path, source_path) pairs and required subdirs."""
    subdirs = []
    entries = []
    campaign = layout.base / "campaigns" / identity(data["run_id"])
    if campaign.exists():
        trusted(campaign, directory=True)
        for name in ("events.jsonl", "plan.json", "conditions.json"):
            if (campaign / name).exists():
                trusted(campaign / name)
                entries.append(("campaign-" + name, campaign / name))
        subdirs.append("attempts")
        for block in data["blocks"]:
            source = campaign / "blocks" / block_identity(block["id"])
            if not source.exists():
                continue
            trusted(source, directory=True)
            for path in sorted(source.iterdir()):
                if re.fullmatch(r"(?:attempt-[0-9]+|complete)\.json", path.name):
                    trusted(path)
                    entries.append((f"attempts/{block['id']}-{path.name}", path))
    for block in data["blocks"]:
        block_identity(block["id"])
        if not block.get("pilot_run_id"):
            continue
        source = layout.base / "pilots" / identity(block["pilot_run_id"])
        if not source.exists():
            continue
        trusted(source, directory=True)
        subdirs.append(block["id"])
        for path in sorted(source.iterdir()):
            if not re.fullmatch(r"[A-Za-z0-9_.-]+", path.name) or path.suffix not in (".json", ".jsonl", ".png", ".stderr"):
                continue
            trusted(path)
            entries.append((f"{block['id']}/{path.name}", path))
    return subdirs, entries


def _finalize_export_directory(directory, data, hashes):
    atomic_json(directory / "summary.json", data)
    (directory / "summary.json").chmod(0o644)
    hashes["summary.json"] = file_hash(directory / "summary.json")
    kind = "execution-campaign-export" if data["kind"] == "execution-campaign" else "calibration-campaign-export"
    atomic_json(directory / "manifest.json", {"schema": 1, "kind": kind, "run_id": data["run_id"], "files": hashes})
    (directory / "manifest.json").chmod(0o644)
    render_export(directory, data)
    (directory / "report.html").chmod(0o644)


def export_campaign(parent, data, layout=Layout()):
    parent = Path(parent)
    parent.mkdir(parents=True, exist_ok=True)  # NOSONAR S8707: operator-selected local export parent, no agent/server.
    directory = parent / ("campaign-" + identity(data["run_id"]))
    directory.mkdir(mode=0o755)  # NOSONAR S8707: exclusive validated run name beneath the operator-selected export parent.
    subdirs, entries = _collect_evidence_entries(data, layout)
    for subdir in subdirs:
        (directory / subdir).mkdir(mode=0o755)
    hashes = {}
    for relative, source in entries:
        trusted(source)
        before = file_hash(source)
        output = directory / relative
        shutil.copyfile(source, output)
        output.chmod(0o644)
        if file_hash(output) != before or file_hash(source) != before:
            raise BenchError("Source evidence changed during export")
        hashes[relative] = before
    _finalize_export_directory(directory, data, hashes)
    return directory


def _write_exact(fd, chunk):
    view = memoryview(chunk)
    while view:
        written = os.write(fd, view)
        if written <= 0:
            raise OSError("Short write to operator export stream")
        view = view[written:]


def _read_exact(stream, size):
    data = stream.read(size)
    if len(data) != size:
        raise BenchError("Truncated operator export stream")
    return data


def _receive_operator_export(parent, data, subdirs, read_fd):
    parent = Path(parent)
    parent.mkdir(parents=True, exist_ok=True)  # NOSONAR S8707: operator-selected local export parent under operator UID.
    directory = parent / ("campaign-" + identity(data["run_id"]))
    directory.mkdir(mode=0o755)  # NOSONAR S8707: exclusive validated run name beneath operator-selected parent.
    for subdir in subdirs:
        (directory / subdir).mkdir(mode=0o755)
    hashes = {}
    with os.fdopen(read_fd, "rb") as stream:
        while True:
            header_line = stream.readline()
            if not header_line:
                raise BenchError("Operator export stream ended unexpectedly")
            header = json.loads(header_line.decode("utf-8"))
            if header.get("end") is True:
                break
            relative = header["path"]
            size = header["size"]
            expected = header["sha256"]
            parts = Path(relative).parts
            if Path(relative).is_absolute() or ".." in parts or len(parts) > 2 or any(
                not re.fullmatch(r"[A-Za-z0-9_.-]+", part) for part in parts
            ):
                raise BenchError("Unsafe exported evidence path")
            output = directory / relative
            digest = hashlib.sha256()
            remaining = size
            with output.open("wb") as target:
                while remaining:
                    chunk = _read_exact(stream, min(65536, remaining))
                    digest.update(chunk)
                    target.write(chunk)
                    remaining -= len(chunk)
            output.chmod(0o644)
            if digest.hexdigest() != expected:
                raise BenchError("Source evidence changed during export")
            hashes[relative] = expected
    _finalize_export_directory(directory, data, hashes)
    return directory


def export_campaign_as_operator(parent, data, uid, gid, layout=Layout()):
    """Stream root-owned evidence to a forked unprivileged child so root never touches output."""
    subdirs, entries = _collect_evidence_entries(data, layout)
    data_r, data_w = os.pipe()
    res_r, res_w = os.pipe()
    pid = os.fork()
    if pid == 0:
        os.close(data_w)
        os.close(res_r)
        try:
            os.setgroups([])
            os.setgid(gid)
            os.setuid(uid)
            directory = _receive_operator_export(parent, data, subdirs, data_r)
            _write_exact(res_w, json.dumps({"directory": str(directory)}).encode("utf-8"))
            os._exit(0)
        except BaseException as exc:
            try:
                _write_exact(res_w, json.dumps({"error": str(exc)}).encode("utf-8"))
            except OSError:
                pass
            os._exit(1)
    os.close(data_r)
    os.close(res_w)
    stream_error = None
    try:
        for relative, source in entries:
            trusted(source)
            before = file_hash(source)
            fd = os.open(source, os.O_RDONLY | os.O_NOFOLLOW)
            try:
                size = os.fstat(fd).st_size
                header = json.dumps({"path": relative, "size": size, "sha256": before}, separators=(",", ":")).encode("utf-8") + b"\n"
                _write_exact(data_w, header)
                digest = hashlib.sha256()
                sent = 0
                with os.fdopen(fd, "rb") as stream:
                    fd = -1
                    while True:
                        chunk = stream.read(65536)
                        if not chunk:
                            break
                        digest.update(chunk)
                        _write_exact(data_w, chunk)
                        sent += len(chunk)
                if sent != size or digest.hexdigest() != before or file_hash(source) != before:
                    raise BenchError("Source evidence changed during export")
            finally:
                if fd >= 0:
                    os.close(fd)
        _write_exact(data_w, b'{"end":true}\n')
    except BaseException as exc:
        stream_error = exc
    finally:
        os.close(data_w)
    chunks = []
    try:
        while chunk := os.read(res_r, 4096):
            chunks.append(chunk)
    finally:
        os.close(res_r)
    _, status = os.waitpid(pid, 0)
    raw = b"".join(chunks).decode("utf-8", errors="replace")
    try:
        parsed = json.loads(raw) if raw else {}
    except ValueError:
        parsed = {}
    if stream_error is not None:
        if isinstance(stream_error, BrokenPipeError) and parsed.get("error"):
            raise BenchError(parsed["error"]) from stream_error
        raise stream_error
    if not os.WIFEXITED(status) or os.WEXITSTATUS(status) != 0 or "directory" not in parsed:
        raise BenchError(parsed.get("error") or "Operator campaign export failed")
    return Path(parsed["directory"])


def read_export(directory):
    directory = Path(directory)
    manifest = read_json(directory / "manifest.json")
    if manifest.get("kind") not in ("calibration-campaign-export", "execution-campaign-export") or manifest.get("schema") != 1:
        raise BenchError("Not a supported campaign export")
    if "summary.json" not in manifest.get("files", {}):
        raise BenchError("Export has no hashed summary")
    for name, digest in manifest["files"].items():
        relative = Path(name)
        if relative.is_absolute() or ".." in relative.parts or len(relative.parts) > 2 or any(
            not re.fullmatch(r"[A-Za-z0-9_.-]+", part) for part in relative.parts
        ):
            raise BenchError("Unsafe exported evidence path")
        path = directory / relative
        if path.is_symlink() or file_hash(path) != digest:
            raise BenchError("Exported campaign evidence changed")
    data = read_json(directory / "summary.json")
    if data.get("run_id") != manifest.get("run_id") or data.get("full_suite_complete") is not False:
        raise BenchError("Exported campaign identity/coverage changed")
    if manifest["kind"] != data.get("kind", "") + "-export":
        raise BenchError("Exported campaign kind changed")
    if data.get("selection_complete") is not all(row["status"] == "complete" for row in data["blocks"]):
        raise BenchError("Exported selection acceptance changed")
    accepted = []
    for block in data["blocks"]:
        if block.get("status") != "complete":
            accepted.append(block)
            continue
        fresh = audit_pilot(directory / block_identity(block["id"]), block["target"], block.get("fault"))
        saved = block.get("audit", {})
        if (
            fresh.get("status") != "passed"
            or saved.get("status") != "passed"
            or any(saved.get("checks", {}).get(key) != value for key, value in fresh.get("checks", {}).items())
            or fresh.get("calibration") != saved.get("calibration")
        ):
            reason = fresh.get("error") or ", ".join(key for key, value in fresh.get("checks", {}).items() if not value)
            raise BenchError("Exported lifecycle acceptance differs from raw pilot evidence: " + block["id"] + ": " + reason)
        accepted.append(dict(block, audit=fresh))
    if data["kind"] == "calibration-campaign":
        qualification = qualification_summary(accepted, list(data["plan"]["context"]["targets"]))
        if qualification != data.get("qualification"):
            raise BenchError("Exported P0 qualification differs from raw pilot acceptance")
    if "execution_complete" in data and data["execution_complete"] is not all(
        row["status"] in ("complete", "failed") for row in data["blocks"]
    ):
        raise BenchError("Exported execution coverage changed")
    if "failed_blocks" in data and (
        type(data["failed_blocks"]) is not int or data["failed_blocks"] != sum(row["status"] == "failed" for row in data["blocks"])
    ):
        raise BenchError("Exported failed-block count changed")
    return data
