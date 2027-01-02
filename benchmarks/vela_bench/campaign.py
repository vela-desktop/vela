# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Common durable block executor for qualification, calibration and P1 exercises."""

from contextlib import ExitStack, contextmanager
import ctypes
import errno
import fcntl
import hashlib
import html
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile
import time
import uuid

from . import BenchError, series, suite
from .archive import (
    append_event, atomic_json, atomic_text, boot_id, durable_mkdir, read_events, read_json, resume_journal, sync_directory,
)
from .calibration import require_uinput
from .discovery import campaign_targets, discover, file_hash
from .energy import SampledConditions, accepted_power_readings, merge_power_readings
from .host import Layout, campaign_lock, load_setup, qualification_lock, require_workers_stopped, trusted
from .model import MEASUREMENTS, fingerprint, load_campaign, make_plan, vela_environment
from .platform_workloads import ACTIVE_VERSIONS, CORPUS_VERSIONS, SESSION_VERSIONS
from .qualification import P0_INSTRUMENTS, audit_pilot, evidence_name, qualification_summary
from .targets import MEASURED, MEASURED_TITLES


def identity(value):
    if not isinstance(value, str) or not re.fullmatch(r"[0-9a-f]{32}", value):
        raise BenchError("Invalid campaign identity")
    return value


def tail_status(distribution):
    """Apply the offline reporting sample floor to the live console too."""
    count = distribution.get("samples")
    if type(count) is not int or count < series.MIN_P95_SAMPLES:
        return (f"p95 unavailable (n={count if type(count) is int else 'unknown'}, "
                f"minimum {series.MIN_P95_SAMPLES})")
    return f"p95 {distribution['p95']:.3f} ms (n={count})"


def block_identity(value):
    phases = "|".join(("calibrate", *MEASUREMENTS))
    targets = "|".join(MEASURED)
    if not isinstance(value, str) or not re.fullmatch(
        rf"(?:(?:desktop-)?(?:{phases})-(?:{targets})-r[1-3]|(?:crash|hang)-(?:{targets}))", value
    ):
        raise BenchError("Invalid fixed campaign block identity")
    return value


def checked_digest(value):
    if not isinstance(value, str) or not re.fullmatch(r"[0-9a-f]{64}", value):
        raise BenchError("Invalid or missing SHA-256 evidence digest")
    return value



def execution_selection(current, targets, *, case, fast, seed, phases, exercise, vela_sync_test=False):
    """Build trusted schedules from fixed selections, never an operator script."""
    if type(seed) is not int or not 0 <= seed <= 0xffffffff:
        raise BenchError("Campaign seed is outside uint32 range")
    runtime = vela_environment(vela_sync_test)
    if runtime and 'vela' not in targets:
        raise BenchError('--vela-sync-test requires the Vela target')
    profile = {'vela_sync_test': True} if runtime else {}
    if case == "suite":
        if exercise:
            raise BenchError("The complete suite requires measurement blocks")
        phases = list(MEASUREMENTS) if phases is None else phases
    if case not in ("observe", "suite") and not exercise and not phases:
        return {"kind": "calibration-campaign", "case": case, "fast": fast, "seed": seed,
                "blocks": blocks_for(targets, case, seed), "scenario_revision": "p0-instruments-v1", **profile}
    if case == "observe":
        from .desktop import PHASES as AVAILABLE, SPEC, VERSION
        phases = phases or list(AVAILABLE)
        if exercise or any(phase not in AVAILABLE for phase in phases):
            raise BenchError("Desktop observation supports responsiveness, motion and slow-apps")
        config = load_campaign()
        config["seed"] = seed
        schedule = make_plan(config, {"targets": current["targets"], "environment": current.get("environment", {}),
            "suite": {"installed_files": current.get("launcher_files", {})}},
            phases=phases, targets=targets, fast=fast, exercise=True, vela_sync_test=vela_sync_test)
        for block in schedule["blocks"]:
            block.update(workload=VERSION, measurement_executed=True, measurement_spec=SPEC,
                         measurement_budget_seconds=240 if block["phase"] == "slow-apps" else 120,
                         requirements=["input", "capture", "native-scene", "instrument-calibration"])
        schedule.update(execution_mode="observe", scenario_revision=VERSION)
        schedule["estimate"]["basis"] = "provisional desktop action/capture allowances; physical acceptance pending"
        schedule["estimate"]["minimum_seconds"] = 10 + sum(b["measurement_budget_seconds"] + b["preparation_budget_seconds"] for b in schedule["blocks"])
        schedule["estimate"]["maximum_seconds"] = 10 + sum(b["deadline_seconds"] for b in schedule["blocks"])
        schedule["estimate"]["includes"] = ["fresh profile", "session launch", "instrument controls", "desktop actions and captures", "cleanup", "report"]
        schedule.pop("fingerprint", None)
        schedule["fingerprint"] = fingerprint(schedule)
        return {"kind": "execution-campaign", "case": "observe", "fast": fast, "seed": seed,
                "blocks": [dict(block, fault=None) for block in schedule["blocks"]],
                "execution": schedule, "scenario_revision": VERSION, **profile}
    if case not in ("calibrate", "suite"):
        raise BenchError("Phase execution cannot select fault qualification cases")
    if not exercise:
        from .workloads import PHASES as AVAILABLE
        if any(phase not in AVAILABLE for phase in phases):
            raise BenchError("Selected measurement phases are not implemented; no sessions or settings were changed")
    config = load_campaign()
    config["seed"] = seed
    schedule = make_plan(config, {"targets": current["targets"], "environment": current.get("environment", {}),
        "suite": {"installed_files": current.get("launcher_files", {})}},
        phases=phases, targets=targets, fast=fast, exercise=exercise, vela_sync_test=vela_sync_test,
        include_desktop=case == "suite")
    return {"kind": "execution-campaign", "case": schedule["execution_mode"], "fast": fast, "seed": seed,
            "blocks": [dict(block, fault=None) for block in schedule["blocks"]], "execution": schedule,
            "scenario_revision": schedule["scenario_revision"], **profile}


def block_request(layout, run_id, block_id, target):
    directory = layout.base / "campaigns" / identity(run_id)
    trusted(directory, directory=True)
    for name in ("plan.json", "manifest.json"):
        trusted(directory / name)
    plan, manifest = read_json(directory / "plan.json"), read_json(directory / "manifest.json")
    if (plan.get("run_id") != run_id or plan.get("kind") != "execution-campaign"
            or plan.get("case") not in ("exercise", "measure", "observe", "suite") or manifest.get("plan_fingerprint") != fingerprint(plan)):
        raise BenchError("Block request does not match its immutable campaign")
    return planned_block_request(plan, block_id, target, verify_current=True)


def desktop_block(plan, block):
    return plan["case"] == "observe" or (plan["case"] == "suite" and block["track"] == "desktop")


def planned_block_request(plan, block_id, target, *, verify_current=False):
    if plan.get("kind") != "execution-campaign" or plan.get("case") not in ("exercise", "measure", "observe", "suite"):
        raise BenchError("Block request does not match its immutable campaign")
    matches = [block for block in plan["blocks"] if block["id"] == block_identity(block_id)]
    if len(matches) != 1 or matches[0]["target"] != target or matches[0].get("fault"):
        raise BenchError("Request does not identify one fixed campaign block")
    block = matches[0]
    measured = plan["case"] in ("measure", "observe", "suite")
    workload = block.get("workload")
    if block.get("measurement_executed") is not measured or not isinstance(workload, str):
        raise BenchError("Invalid campaign workload selection")
    if not measured and workload != "p1-instrument-controls-v1":
        raise BenchError("Invalid instrument-control workload selection")
    if measured and verify_current:
        if desktop_block(plan, block):
            from .desktop import PHASES as available, SPEC as spec, VERSION as version
            if block["phase"] not in available:
                raise BenchError("Unknown desktop observation phase")
        else:
            from .workloads import implementation
            module = implementation(block["phase"])
            spec, version = module.SPEC, module.VERSION
        if workload != version or block.get("measurement_spec") != spec:
            raise BenchError("Campaign workload differs from the installed instrument")
    return {"schema": 1, "campaign_run_id": plan["run_id"], "plan_fingerprint": fingerprint(plan),
            "block": block, "workload": workload, "measurement_executed": measured,
            **({'vela_runtime_environment': vela_environment(True)} if plan.get('vela_sync_test') is True and target == 'vela' else {}),
            **({"corpus_inventory": plan["context"]["corpus_inventory"]}
               if measured and block.get("phase")=="scaling" and workload in CORPUS_VERSIONS else {})}


def application_identity(description):
    return {key: description[key] for key in ("toolkit_version", "font_sha256")}


def verify_platform_identity(context, state, target, measurements):
    pilot = state.get("plan", {})
    # P5 attaches package metadata to the plan. The pilot records only
    # the session files it re-resolves before launching the desktop.
    launched = pilot.get("targets", {})
    planned = context["targets"][target]
    if "artifact" in planned or "packages" in planned:
        launched = campaign_targets(launched, context)
    if (not context.get("launcher_files") or state.get("launcher_files") != context["launcher_files"]
            or launched != {target: planned}
            or not context.get("input_policy") or pilot.get("input_policy") != context["input_policy"]):
        raise BenchError("Platform pilot differs from the planned tools, desktop or input policy")
    if measurements["phase"] == "overhead":
        workload = measurements["scenarios"]["local-application"]["resources"]["workload"]
        if application_identity(workload) != context.get("local_application"):
            raise BenchError("Qt version or font differs from the planned local application")


def audit_block(source, block, plan, state, *, evidence_files=None):
    instruments = not (plan.get("case") in ("measure", "suite") and block.get("phase") == "overhead")
    audit = dict(audit_pilot(source, block["target"], block["fault"], instruments=instruments, evidence_files=evidence_files))
    if audit["status"] != "passed":
        audit["error"] = state.get("error") or audit.get("error") or "Pilot did not pass lifecycle/instrument acceptance"
        return audit
    checks = audit["checks"] = dict(audit.get("checks", {}))
    context = plan["context"]
    # Reconstruct missing initial power states from every available receipt,
    # without changing the snapshot or the summary of historical blocks.
    sampled = None
    if "observed_power_sources" in audit:
        sampled = SampledConditions(state["conditions_snapshot"])
        sampled.check_sources(audit["observed_power_sources"])
    if plan.get("case") == "suite":
        # A package transaction after the coordinator's last inventory must
        # not silently attribute a different executable to this campaign.
        target = block["target"]
        from .pilot import audit_suite_session
        audit_suite_session(source, target, context, state, evidence_files, sampled=sampled)
        if "system_activity" in state:
            from . import activity
            audit["system_activity"] = {"method": activity.METHOD, "samples": state["system_activity"]}
        launched = state.get("plan", {}).get("targets", {})
        checks["launched_target_binding"] = (set(launched) == {target} and
            campaign_targets(launched, context) == {target: context["targets"][target]})
        checks["launcher_files_binding"] = (state.get("launcher_files") == context["launcher_files"])
    if "desktop_profile_policy" in context:
        pilot_plan = state.get("plan", {})
        checks["desktop_profile_binding"] = (
            pilot_plan.get("desktop_profile_policy") == context["desktop_profile_policy"]
            and pilot_plan.get("autostart_inventory") == context["autostart_inventory"]
        )
    if plan["kind"] == "execution-campaign":
        expected = planned_block_request(plan, block["id"], block["target"])
        receipt = read_json(source / evidence_name("block-workload.json", evidence_files))
        checks["block_binding"] = state.get("campaign_block") == expected
        checks["fixed_workload_complete"] = receipt == dict(expected, status="passed")
        audit["method"] = expected["workload"]
        if plan["case"] in ("measure", "suite") and not desktop_block(plan, block):
            from .measurements import PAIRED_VERSIONS
            from .workloads import audit_measurements
            audit["measurements"] = audit_measurements(source, block["target"],
                state["conditions_snapshot"]["profile"], block["phase"], sampled)
            checks["measurement_raw_evidence"] = True
            if expected['workload'] in PAIRED_VERSIONS and block['phase']=='slow-apps':
                checks['contention_uid_binding']=audit['measurements'].get('contention_uid')==plan['context']['uid']
                checks['producer_uid_binding']=all(sample['producer']['device'].get('uid')==plan['context']['uid']
                    for sample in audit['measurements']['scenarios'].values() if 'producer' in sample)
            if "corpus_inventory" in expected:
                checks['corpus_inventory_binding']=(audit['measurements'].get('corpus_inventory')==expected['corpus_inventory']
                    and audit['measurements'].get('corpus_uid')==plan['context']['uid'])
            if block["phase"] == "overhead" or expected["workload"] in ACTIVE_VERSIONS:
                # Bind the actual login even when the scaling corpus has no
                # supported clients from which to obtain a process UID.
                session = read_json(source / evidence_name(f"{block['target']}-session.json", evidence_files))
                if session["session"]["User"] != str(context["uid"]):
                    raise BenchError("Platform session differs from the planned benchmark account")
            checks['measurement_method_binding']=(audit['measurements'].get('method')==expected['workload']
                and audit['measurements'].get('spec')==expected['block']['measurement_spec'])
            if expected["workload"] in ACTIVE_VERSIONS and checks["measurement_method_binding"]:
                verify_platform_identity(context, state, block["target"], audit["measurements"])
        if desktop_block(plan, block):
            from .desktop import EXTENDED_VERSIONS, audit_observation
            audit["desktop_observation"] = audit_observation(source, block["target"],
                state["conditions_snapshot"]["profile"], block["phase"])
            checks["desktop_raw_evidence"] = True
            if expected['workload'] in EXTENDED_VERSIONS:
                checks['desktop_uid_binding']=audit['desktop_observation'].get('uid')==plan['context']['uid']
            checks['desktop_method_binding']=(audit['desktop_observation'].get('method')==expected['workload']
                and audit['desktop_observation'].get('spec')==expected['block']['measurement_spec'])
    if plan.get("case") == "suite" and block["phase"] == "slow-apps":
        suite.gpu_identity(dict(block, audit=audit))
        suite.load_placement(dict(block, audit=audit))
        checks["load_device_identity"] = True
    if sampled is not None:
        audit["observed_power_sources"] = sampled.sources
    audit["status"] = "passed" if all(checks.values()) else "failed"
    return audit


def blocks_for(targets, case, seed=0):
    if (
        not isinstance(targets, list)
        or not targets
        or len(set(targets)) != len(targets)
        or any(target not in MEASURED for target in targets)
    ):
        raise BenchError(f"Campaign requires installed {MEASURED_TITLES} targets once each")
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
    from .pilot import resolve_targets
    from .input_isolation import POLICY
    from .session_profile import POLICY as PROFILE_POLICY, autostart_inventory
    setup = load_setup(host, layout)
    inventory = discover()
    return {"account_tag": setup["account_tag"], "uid": setup["uid"], "launcher_files": setup["files"],
            "input_policy": POLICY,
            "desktop_profile_policy": PROFILE_POLICY, "autostart_inventory": autostart_inventory(layout),
            "targets": campaign_targets(resolve_targets(targets), inventory), "environment": inventory["environment"]}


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
    restoration = state.get("conditions_restore")
    hardware_restored = isinstance(restoration, dict) and restoration.get("status") == "passed"
    hardware_unchanged = restoration is None and state.get("conditions_restore_required") is False
    if (
        state.get("stage") != "failed"
        or state.get("result") != "failed"
        or state.get("cleanup_errors") != []
        or not (hardware_restored or hardware_unchanged)
    ):
        raise BenchError("Failed block has no verified complete restoration")
    if state.get("boot_id") != boot_id():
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
    return {
        "status": "allowed", "restoration": "verified", "reserved_uid_stopped": True,
        "hardware_restoration": "passed" if hardware_restored else "not-required",
    }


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


def completion(directory, block, *, required=False):
    path = directory / "blocks" / block_identity(block["id"]) / "complete.json"
    if not path.exists():
        if required:
            raise BenchError("Missing completion checkpoint for " + block["id"])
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
        if file_hash(source / name) != checked_digest(digest):
            raise BenchError("Completed-block evidence changed; refusing resume")
    if not record.get("evidence") or record.get("audit", {}).get("status") != "passed":
        raise BenchError("Completed block has no accepted evidence")
    return record


def campaign_header(directory):
    directory = Path(directory)
    trusted(directory, directory=True)
    plan = read_json(directory / "plan.json")
    manifest = read_json(directory / "manifest.json")
    if (manifest.get("schema") != 1 or manifest.get("plan_fingerprint") != fingerprint(plan)
            or plan.get("run_id") != directory.name or plan.get("kind") not in ("calibration-campaign", "execution-campaign")):
        raise BenchError("Campaign plan identity or fingerprint changed")
    return plan, manifest


def _coordinator_alive(directory, execution_id):
    """Only this execution holds the exclusive lock, released even on SIGKILL."""
    path = directory / f"coordinator-{identity(execution_id)}.lock"
    try:
        with path.open("rb") as stream:
            fcntl.flock(stream, fcntl.LOCK_SH | fcntl.LOCK_NB)
    except FileNotFoundError:
        return False
    except BlockingIOError:
        return True
    return False


def running_progress(layout, run_id):
    """Return a provisional snapshot without reading evidence during a run."""
    directory = layout.base / "campaigns" / identity(run_id)
    plan, manifest = campaign_header(directory)
    if manifest["stage"] != "running":
        return None
    count = manifest.get("checkpoint_count")
    total = len(plan["blocks"])
    if count is not None and (type(count) is not int or not 0 <= count <= total):
        raise BenchError("Invalid running campaign checkpoint count")
    status = {"schema": 1, "kind": "campaign-progress", "run_id": run_id, "stage": "running",
              "provisional": True, "execution_id": manifest.get("execution_id"),
              "checkpoint_count": count, "scheduled_blocks": total, "progress": manifest.get("progress")}
    if plan.get("case") == "suite":
        status.update(mode=plan["execution"]["mode"], planned_repetitions=plan["execution"]["repetitions"])
    if not _coordinator_alive(directory, manifest.get("execution_id")):
        # A normal exit can race our first manifest read.
        current = read_json(directory / "manifest.json")
        if current["stage"] != "running":
            return None
        if current.get("execution_id") != manifest["execution_id"]:
            raise BenchError("Campaign resumed during status check. Request status again")
        status.update(stage="orphaned", progress=None)
    return status


def execution_order(blocks, events):
    """Match the accepted pilots, excluding abandoned attempts and failed predecessors."""
    accepted = {b["pilot_run_id"]: b["id"] for b in blocks if b["status"] == "complete"}
    order = []
    for event in events:
        if event["event"] != "block-start" or event.get("pilot_run_id") not in accepted:
            continue
        name = accepted[event["pilot_run_id"]]
        if event["block"]["id"] != name or name in order:
            raise BenchError("Ambiguous execution order for completed campaign block")
        order.append(name)
    if len(order) != len(accepted):
        raise BenchError("Journal does not identify every completed campaign block")
    return order


def inspect_campaign(directory):
    directory = Path(directory)
    plan, manifest = campaign_header(directory)
    accepted = []
    for block in plan["blocks"]:
        record = completion(directory, block, required=manifest["stage"] == "done")
        if record is None:
            block_dir = directory / "blocks" / block["id"]
            attempts = list(block_dir.glob("attempt-*.json"))
            if not attempts:
                accepted.append({**block, "status": "not-run"})
                continue
            last = max(attempts, key=lambda path: int(path.stem.split("-")[-1]))
            attempt = read_json(last)
            if manifest["stage"] == "interrupted" and attempt["status"] == "running":
                # Keep the partial attempt verbatim, but it no longer has a live worker.
                attempt.update(status="interrupted", error=manifest.get("error"))
            if attempt["status"] != "complete":
                accepted.append({**block, "status": attempt["status"], "error": attempt.get("error"),
                                 "pilot_run_id": attempt.get("pilot_run_id"), "audit": attempt.get("audit", {})})
                continue
            # A live status read can straddle checkpoint publication. Only the
            # checkpoint binds an accepted block to its verified evidence.
            record = completion(directory, block, required=True)
        accepted.append({**block, "audit": record["audit"], "profile": record["profile"],
                         "pilot_run_id": record["pilot_run_id"], "status": "complete"})
    accepted_power_readings(accepted)
    scheduled = plan["kind"] == "execution-campaign"
    measured = scheduled and plan["case"] == "measure"
    observed = scheduled and plan["case"] == "observe"
    scope = ("fixed-native-workloads" if any(b.get("phase") in ("scaling", "overhead") for b in accepted)
             else "neutral-client-measurements")
    qualification = ({"status": "not-requested", "checks": {},
                      "scope": "coarse-desktop-observation" if observed else scope if measured else "campaign-core-exercise"} if scheduled else
                     qualification_summary(accepted, list(plan["context"]["targets"])))
    conditions = resolved_conditions(directory, plan)
    if conditions is None and any(block["status"] == "complete" for block in accepted):
        raise BenchError("Completed campaign blocks have no resolved hardware conditions")
    result = {"schema": 1, "kind": plan["kind"], "run_id": plan["run_id"], "plan": plan,
            "resolved_conditions": conditions,
            "stage": manifest["stage"], "revision": manifest.get("revision", 1),
            "execution_id": manifest.get("execution_id"), "blocks": accepted, "qualification": qualification,
            "selection_complete": all(row["status"] == "complete" for row in accepted),
            "execution_complete": all(row['status'] in ('complete', 'failed') for row in accepted),
            "failed_blocks": sum(row['status'] == 'failed' for row in accepted),
            "full_suite_complete": False, "performance_comparison_available": False}
    if scheduled and plan["case"] == "suite":
        qualification["scope"] = "primary desktop-suite measurements"
        result.update(suite.summarize(plan, accepted, finalized=manifest["stage"] == "done"))
        if manifest["stage"] == "done":
            result["execution_order"] = execution_order(accepted, read_events(directory / "events.jsonl"))
        if manifest["stage"] == "running":
            result["progress"] = manifest.get("progress")
    elif scheduled and not measured and not observed:
        result.update(exercise_coverage(plan, accepted))
    if measured:
        from .measurements import aggregate
        valid = [row for row in accepted if row["status"] == "complete"]
        result.update(execution_mode="measure", measurement_blocks_executed=len(valid),
                      measurement_scope="fixed-native-workloads", measurements=aggregate(accepted),
                      families=measurement_families(plan, valid))
    if observed:
        valid = [row for row in accepted if row["status"] == "complete"]
        result.update(execution_mode="observe", measurement_blocks_executed=len(valid),
                      measurement_scope="coarse-desktop-observation", observations=[
                          {"id":row["id"],"target":row["target"],"phase":row["phase"],
                           "result":row["audit"]["desktop_observation"]} for row in valid],
                      families=observation_families(plan, valid))
    return result


def observation_families(plan, completed):
    selected = set(plan["execution"]["phases"])
    observed = {block["phase"] for block in completed}
    return {
        name: ("partial-desktop-observation" if name in observed else "observation-incomplete")
        if name in selected else "not-selected"
        for name in MEASUREMENTS
    }


def measurement_families(plan, completed):
    selected = set(plan["execution"]["phases"])
    measured = {block["phase"] for block in completed}
    corpus_supported = any(
        item.get("status") == "supported"
        for block in completed if block["phase"] == "scaling"
        for item in block.get("audit", {}).get("measurements", {}).get("corpus_availability", {}).values()
    )
    coverage = dict.fromkeys(measured, "partial-client-only")
    coverage["scaling"] = "partial-pattern-and-corpus-evidence" if corpus_supported else "partial-pattern-only"
    coverage["overhead"] = "partial-session-resources"
    return {
        name: (coverage[name] if name in measured else "measurement-incomplete")
        if name in selected else "not-selected"
        for name in MEASUREMENTS
    }


def exercise_coverage(plan, rows):
    return {
        "execution_mode": "exercise",
        "measurement_blocks_executed": 0,
        "families": {
            name: (
                "exercised-not-measured"
                if all(row["status"] == "complete" for row in rows if row.get("phase") == name)
                else "exercise-incomplete"
            )
            if name in plan["execution"]["phases"]
            else "not-selected"
            for name in MEASUREMENTS
        },
    }



def require_selection_instruments(host, layout, setup, current, selection):
    """Check installed instruments before any session takeover."""
    from .measurements import PHASES as neutral_phases
    phases = selection["execution"]["phases"] if selection["case"] in ("measure", "suite") else []
    neutral = any(phase in neutral_phases for phase in phases)
    if "scaling" in phases:
        from .corpus import describe_inventory
        pattern = layout.helper.parent / "vela-pattern"
        if str(pattern) not in setup["files"]:
            raise BenchError("Scaling requires installed vela-pattern. Run setup --tools-dir BUILD/tools")
        trusted(pattern)
        current["corpus_inventory"] = describe_inventory(host, layout, setup)
    if "overhead" in phases:
        from .platform_workloads import require_local_application
        if str(layout.probe) not in setup["files"]:
            raise BenchError("Resource animation requires installed vela-bench-probe before takeover")
        trusted(layout.probe)
        for name in ("vela-pattern", "vela-bench-input", "vela-bench-desktop"):
            path = layout.helper.parent / name
            if str(path) not in setup["files"]:
                raise BenchError(f"Resource interactions require installed {name} before takeover")
            trusted(path)
        current["local_application"] = application_identity(require_local_application(host, layout, setup))
    if phases != ["overhead"]:
        for name in P0_INSTRUMENTS:
            path = layout.helper.parent / name
            if str(path) not in setup["files"]:
                raise BenchError("Install all P0 instruments first: setup --tools-dir BUILD/tools")
            trusted(path)
    require_uinput()
    if "scaling" in phases or "overhead" in phases:
        from .platform_workloads import require_window_instruments
        require_window_instruments(host, layout, phases)
    if selection["case"] == "suite":
        adapter = layout.helper.parent / "vela-bench-desktop"
        if str(adapter) not in setup["files"]:
            raise BenchError("Missing desktop idle inhibitor. Refresh setup --tools-dir BUILD/tools")
        trusted(adapter)
        if "--idle-inhibit" not in host.run([str(adapter), "--help"], timeout=10).stdout:
            raise BenchError("Installed adapter lacks temporary idle control. Rebuild and refresh setup before takeover")
    if selection["case"] == "observe" or (selection["case"] == "suite" and neutral):
        require_desktop_instruments(host, layout, setup)
    if selection["case"] in ("observe", "measure", "suite") and "slow-apps" in selection["execution"]["phases"]:
        require_load_instruments(host, layout, setup, selection["case"])


def require_desktop_instruments(host, layout, setup):
    from .desktop import INPUT_COMMANDS, SPEC

    def capabilities(name):
        tool = layout.helper.parent / name
        if str(tool) not in setup["files"]:
            raise BenchError(f"Desktop observation requires the installed {name} instrument before takeover")
        trusted(tool)
        return host.run([str(tool), "--help"], timeout=10).stdout

    scene = set(capabilities("vela-bench-scene").split())
    if not {"--observe", "--peer", SPEC["scene_method"]} <= scene:
        raise BenchError(f"Installed scene lacks {SPEC['scene_method']}. Rebuild instruments and refresh setup")
    # Older adapters also advertised --workspace, but assumed every
    # compositor supplied stable IDs and could mutate Vela workspaces.
    adapter_help = capabilities("vela-bench-desktop")
    if any(f"--workspace {target} state" not in adapter_help for target in MEASURED):
        raise BenchError("Installed adapter lacks P3 workspace support. Rebuild instruments and refresh setup")
    accepted = set(capabilities("vela-bench-input").split())
    missing = [command for command in INPUT_COMMANDS if command not in accepted]
    if missing:
        raise BenchError(f"Installed input helper lacks P3 commands ({', '.join(missing)}). Rebuild and refresh setup")


def require_load_instruments(host, layout, setup, case):
    from .measurements import PRODUCER_ACQUIRE_EVIDENCE
    producer = layout.helper.parent / "vela-slowgpu"
    if str(producer) not in setup["files"]:
        raise BenchError("Selected slow-apps phase requires the installed vela-slowgpu instrument before takeover")
    trusted(producer)
    cpu = layout.helper.parent / "vela-bench-cpuload"
    if str(cpu) not in setup["files"]:
        raise BenchError("Slow-apps requires the installed vela-bench-cpuload. Refresh setup --tools-dir BUILD/tools")
    trusted(cpu)
    capabilities = host.run([str(producer), "--help"], timeout=10).stdout
    if "--contention" not in capabilities:
        raise BenchError("Installed GPU producer lacks the fixed contention workload. Rebuild and refresh setup")
    if case != "measure" and "--desktop-load" not in capabilities:
        raise BenchError("Installed GPU helper lacks P3 observed load support")
    if case != "observe" and "--timeout 1..240" not in capabilities:
        raise BenchError("Installed GPU producer lacks the extended slow-apps deadline. Rebuild and refresh setup")
    if "gpu-timestamp-calibration-v1" not in capabilities:
        raise BenchError("Installed GPU producer lacks GPU timestamp calibration. Rebuild and refresh setup")
    if case == "suite" and "vulkan-driver-identity-v1" not in capabilities:
        raise BenchError("Rebuild vela-slowgpu with Vulkan driver identity and refresh setup before measuring")
    if PRODUCER_ACQUIRE_EVIDENCE not in capabilities:
        raise BenchError("Installed GPU producer lacks verified acquire evidence at client flush. Rebuild and refresh setup")
    cpu_help = host.run([str(cpu), "--help"], timeout=10).stdout
    if case != "observe" and "--timeout 1..240" not in cpu_help:
        raise BenchError("Installed CPU helper lacks the bounded contention deadline. Rebuild and refresh setup")
    if "cpu-clock-bracket-v2" not in cpu_help.split():
        raise BenchError("Installed helper lacks timestamps around the thread CPU clock read. Rebuild and refresh setup")


@contextmanager
def cancellation_gate(directory):
    """Keep the last cancellation check and terminal publication indivisible."""
    with (directory / "plan.json").open("rb") as stream:
        fcntl.flock(stream.fileno(), fcntl.LOCK_EX)
        yield


def request_cancel(run_id, layout=Layout()):
    """Request supervised cleanup for one specific invocation, without PID lookup."""
    run_id = identity(run_id)
    pointer = layout.base / "campaign-active.json"
    trusted(pointer)
    directory = layout.base / "campaigns" / run_id
    trusted(directory, directory=True)
    trusted(directory / "manifest.json")
    with cancellation_gate(directory):
        checkpoint = read_json(directory / "manifest.json")
        if read_json(pointer).get("run_id") != run_id or checkpoint["stage"] != "running":
            raise BenchError("Only the active running campaign can be cancelled")
        execution = identity(checkpoint.get("execution_id"))
        if not _coordinator_alive(directory, execution):
            raise BenchError("Campaign coordinator exited. Check status and recover after the worker stops")
        atomic_json(directory / f"cancel-{execution}.json", {"run_id": run_id, "execution_id": execution})


def cancel_requested(directory, run_id, execution_id):
    path = directory / f"cancel-{identity(execution_id)}.json"
    if not path.exists():
        return False
    trusted(path)
    if read_json(path) != {"run_id": run_id, "execution_id": execution_id}:
        raise BenchError("Invalid campaign cancellation request")
    return True


def publish_cancellation(directory, manifest, run_id, *, interrupted=False):
    execution_id = manifest["execution_id"]
    if not interrupted and not cancel_requested(directory, run_id, execution_id):
        return False
    manifest.update(stage="interrupted", error="Operator cancelled the campaign")
    atomic_json(directory / "manifest.json", manifest)
    append_event(directory / "events.jsonl", {"event": "campaign-cancelled", "execution_id": execution_id}, campaign=True)
    return True


@contextmanager
def _checkpoint_abort(directory, run_id, execution_id):
    """Stop provisional status on Ctrl+C or errors outside the worker loop."""
    try:
        yield
    except (KeyboardInterrupt, BenchError, OSError) as exc:
        with cancellation_gate(directory):
            # The last atomic rename may have completed before Ctrl+C.
            # Never demote a terminal checkpoint or a previous execution.
            path = directory / "manifest.json"
            manifest = read_json(path)
            if manifest["stage"] == "running" and manifest.get("execution_id") == execution_id:
                manifest.pop("progress", None)
                journal = directory / "events.jsonl"
                if isinstance(exc, KeyboardInterrupt):
                    resume_journal(journal)
                    publish_cancellation(directory, manifest, run_id, interrupted=True)
                else:
                    manifest.update(stage="interrupted", error=str(exc))
                    atomic_json(path, manifest)
                    # The error may have interrupted a write to this journal.
                    resume_journal(journal)
                    append_event(journal, {"event": "campaign-failed", "error": str(exc)},
                                 campaign=True)
        raise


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
    vela_sync_test=False,
    run_id=None,
    execution_id=None,
):
    from .pilot import begin, resolve_targets, tty_preconditions

    if resume is not None and run_id is not None:
        raise BenchError("Select either a new campaign identity or a resume identity")
    selected_id = resume if resume is not None else run_id
    run_id = identity(selected_id if selected_id is not None else uuid.uuid4().hex)
    execution_id = identity(execution_id if execution_id is not None else uuid.uuid4().hex)
    selected = list(resolve_targets(targets))
    tty_preconditions(host)
    require_workers_stopped(host)
    setup = load_setup(host, layout)
    with campaign_lock(layout), qualification_lock(layout), ExitStack() as lifecycle:
        root = layout.base / "campaigns"
        durable_mkdir(root, exist_ok=True)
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
            vela_sync_test=vela_sync_test,
        )
        selection["failure_policy"] = "continue-after-verified-restoration-v1"
        require_selection_instruments(host, layout, setup, current, selection)
        directory = root / run_id
        if resume is not None:
            previous = inspect_campaign(directory)
            plan = previous["plan"]
            if plan["context"] != current or any(plan.get(key) != value for key, value in selection.items()):
                raise BenchError("Resume requires identical installed versions, host, account, selection and mode")
            if previous["stage"] == "done":
                raise BenchError("This campaign already completed. Use report to export the archived result")
            if previous["stage"] in ("completed-with-failures", "qualification-failed") and all(
                    b["status"] == "complete" for b in previous["blocks"]):
                raise BenchError("No retryable blocks. Check unsupported capabilities and start a new campaign")
        else:
            durable_mkdir(directory)
            plan = {
                "schema": 1,
                "run_id": run_id,
                **selection,
                "context": current,
                "conditions": "primary/native/fixed/scale1/brightness100/performance",
            }
            atomic_json(directory / "plan.json", plan)
            atomic_json(directory / "manifest.json", {"schema": 1, "plan_fingerprint": fingerprint(plan), "stage": "planned"})
        completed = {}
        pending = []
        for block in plan["blocks"]:
            record = completion(directory, block)
            if record is None:
                pending.append(block)
            else:
                completed[block["id"]] = record
        known_power = accepted_power_readings(completed.values())
        print(f"Campaign {plan['run_id']}: {len(pending)} pending blocks; completed blocks are retained.", flush=True)
        nominal = sum(block.get("measurement_budget_seconds", 30) + block.get("preparation_budget_seconds", 60) for block in pending)
        print(
            f"Provisional duration: about {max(1, round(nominal / 60))}–{max(1, len(pending) * 15)} minutes; "
            "hard per-block budget 900 seconds.",
            flush=True,
        )
        print("This takes over the machine, changes/restores hardware conditions and launches fresh isolated desktops.", flush=True)
        print("The display manager may stop. The original session, display, brightness and power conditions "
              "will be restored. No target installation or reboot is planned.", flush=True)
        print(f"Cancel from another console with sudo scripts/vela-bench cancel {run_id}", flush=True)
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
        measured = plan.get("case") in ("measure", "suite")
        observed = plan.get("case") == "observe"
        if plan["case"] == "suite":
            print(f"Suite {plan['execution']['mode']}: {', '.join(plan['execution']['phases'])}. "
                  f"Targets: {', '.join(selected)}. {plan['execution']['repetitions']} repetition(s).", flush=True)
            print("One fresh session per workload. Desktop capture bounds include observation delay. "
                  "Automatic cleanup and offline export follow the measurements.", flush=True)
            for line in plan["execution"]["operator_notice"]:
                print(line, flush=True)
            print(f"Durable campaign evidence: {directory}", flush=True)
        elif observed:
            print("P3 native launcher/window/desktop actions; coarse captures only, no frame-level motion ranking.", flush=True)
        elif measured:
            print(f"Fixed measurements for {', '.join(plan['execution']['phases'])}. Family coverage is partial.", flush=True)
        else:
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
        revision = manifest.get("revision", 1) + 1 if resume is not None else 1
        journal = directory / "events.jsonl"
        if resume is not None:
            resume_journal(journal)
            for block_id, record in completed.items():
                attempt_path = directory / "blocks" / block_id / f"attempt-{record['attempt']:04d}.json"
                if not attempt_path.exists() or read_json(attempt_path) != record:
                    atomic_json(attempt_path, record)
        # The global campaign lock is also taken by exports and unrelated
        # campaigns. Bind liveness to one invocation before publishing running.
        coordinator = lifecycle.enter_context((directory / f"coordinator-{execution_id}.lock").open("xb"))
        fcntl.flock(coordinator, fcntl.LOCK_EX)
        lifecycle.enter_context(_checkpoint_abort(directory, run_id, execution_id))
        checkpoint_ids = set(completed)
        manifest.update(stage="running", revision=revision, execution_id=execution_id, checkpoint_count=len(checkpoint_ids))
        manifest.pop("error", None)
        manifest.pop("progress", None)
        atomic_json(directory / "manifest.json", manifest)
        atomic_json(layout.base / "campaign-active.json", {"run_id": run_id})
        append_event(
            journal, {"event": "campaign-resume" if resume is not None else "campaign-start", "revision": revision}, campaign=True,
        )
        active_phase = None
        started = time.monotonic()
        timings = {}
        if case == "suite" and pending:
            append_event(journal, {"event": "countdown", "seconds": suite.COUNTDOWN,
                                   "notice": plan["execution"]["operator_notice"]}, campaign=True)
            try:
                for seconds in range(suite.COUNTDOWN, 0, -1):
                    if publish_cancellation(directory, manifest, run_id):
                        return 130
                    print(f"Starting in {seconds} s. Press Ctrl+C to cancel.", flush=True)
                    time.sleep(1)
            except KeyboardInterrupt:
                publish_cancellation(directory, manifest, run_id, interrupted=True)
                return 130
        remaining = nominal
        for index, block in enumerate(pending):
            if publish_cancellation(directory, manifest, run_id):
                return 130
            block_dir = directory / "blocks" / block["id"]
            durable_mkdir(block_dir, parents=True, exist_ok=True)
            attempts = max((int(path.stem.split("-")[-1]) for path in block_dir.glob("attempt-*.json")), default=0) + 1
            attempt = {"attempt": attempts, "block": block, "pilot_run_id": uuid.uuid4().hex, "status": "running"}
            attempt_path = block_dir / f"attempt-{attempts:04d}.json"
            atomic_json(attempt_path, attempt)
            phase = block.get("phase", "qualify" if block["fault"] else "calibrate")
            if phase != active_phase:
                active_phase = phase
                append_event(journal, {"event": "phase-start", "phase": phase}, campaign=True)
                print(f"[phase {phase}]", flush=True)
            block_started = time.monotonic()
            elapsed = round(block_started - started, 3)
            artifact = plan["context"]["targets"][block["target"]].get("artifact", {})
            version = artifact.get("version") or artifact.get("reported_version") or "unreported"
            if case == "suite":
                remaining = suite.remaining_seconds(pending[index:], timings)
                manifest["progress"] = {"block": block["id"], "target_version": version, "attempt": attempts,
                                        "elapsed_seconds": elapsed, "estimated_remaining_seconds": remaining}
                atomic_json(directory / "manifest.json", manifest)
            append_event(journal, {"event": "block-start", **attempt, "elapsed_seconds": elapsed,
                                   "estimated_remaining_seconds": remaining, "target_version": version}, campaign=True)
            print(f"[{block['id']}] version {version}, attempt {attempts}, elapsed {elapsed:.0f} s, "
                  f"roughly {remaining / 60:.1f} min remaining. Preparing fresh session.", flush=True)
            remaining -= block.get("measurement_budget_seconds", 30) + block.get("preparation_budget_seconds", 60)
            instruments = not block["fault"] and not (measured and phase == "overhead")
            source = layout.base / "pilots" / attempt["pilot_run_id"]
            pilot_returned = False
            recovery_errors = []
            try:
                refreshed = context(host, layout, selected)
                if "corpus_inventory" in plan["context"]:
                    from .corpus import describe_inventory
                    refreshed["corpus_inventory"] = describe_inventory(host, layout, load_setup(host, layout))
                if "local_application" in plan["context"]:
                    from .platform_workloads import require_local_application
                    description = require_local_application(host, layout, load_setup(host, layout))
                    refreshed["local_application"] = application_identity(description)
                if refreshed != plan["context"]:
                    raise BenchError("Installed versions or environment changed during campaign")
                options = {"campaign_block_id": block["id"]} if exercise or measured or observed else {}
                options["cancel_requested"] = lambda: cancel_requested(directory, run_id, execution_id)
                if vela_sync_test and block['target'] == 'vela':
                    options['vela_sync_test'] = True
                outcome = begin(
                    host,
                    [block["target"]],
                    seconds=5,
                    assume_yes=True,
                    layout=layout,
                    presentation_probe=instruments,
                    controlled=True,
                    calibrate=instruments,
                    countdown=False,
                    run_id=attempt["pilot_run_id"],
                    fault=block["fault"],
                    campaign_run_id=plan["run_id"],
                    on_recovery_error=recovery_errors.append,
                    **options,
                )
                pilot_returned = True
                if outcome == 130:
                    raise KeyboardInterrupt
                state = read_json(source / "state.json")
                audit = audit_block(source, block, plan, state)
                attempt["audit"] = audit
                if audit["status"] != "passed":
                    raise BenchError(audit.get("error") or "Selected block did not pass its acceptance checks")
                if condition_identity(state["conditions_snapshot"]) != resolved_conditions(directory, plan):
                    raise BenchError("Executed hardware condition differs from the immutable campaign condition")
                evidence = {}
                for path in source.iterdir():
                    if path.is_file() and not path.is_symlink():
                        trusted(path)
                        with path.open("rb") as stream:
                            os.fsync(stream.fileno())
                        evidence[path.name] = checked_digest(file_hash(path))
                sync_directory(source)
                merge_power_readings(known_power, audit)
                attempt.update(status="complete", evidence=evidence, profile=state["conditions_snapshot"]["profile"])
            except (BenchError, OSError, ValueError, KeyboardInterrupt) as exc:
                cancelled = isinstance(exc, KeyboardInterrupt)
                continuation = None
                # Only a completed handoff can report a local workload failure.
                # A coordinator error may itself have forced the worker to stop.
                if not cancelled and pilot_returned:
                    try:
                        continuation = verify_failed_block_restoration(host, layout, source, plan)
                    except KeyboardInterrupt:
                        cancelled = True
                    except (BenchError, OSError, ValueError, KeyError, TypeError) as recovery_error:
                        attempt["continuation_blocked"] = str(recovery_error)
                attempt.update(
                    status="interrupted" if cancelled else "failed",
                    error="; ".join(["Operator interrupted the campaign", *recovery_errors]) if cancelled else str(exc),
                )
                if continuation:
                    attempt["continuation"] = continuation
                atomic_json(attempt_path, attempt)
                manifest.update(stage="running" if continuation else "interrupted", error=attempt["error"])
                manifest.pop("progress", None)
                atomic_json(directory / "manifest.json", manifest)
                append_event(
                    journal,
                    {"event": "block-interrupted" if cancelled else "block-failed", "block_id": block["id"], "error": attempt["error"]},
                    campaign=True,
                )
                try:
                    print(f"Block {attempt['status']}: {attempt['error']}. Resume ID: {plan['run_id']}", flush=True)
                except (OSError, ValueError):
                    if not cancelled:
                        raise
                if continuation:
                    append_event(journal, {"event": "continue-after-failure", "block_id": block["id"], **continuation}, campaign=True)
                    print("Restoration verified; continuing with the next independent block.", flush=True)
                    continue
                if attempt.get("continuation_blocked"):
                    print("Campaign stopped: " + attempt["continuation_blocked"], flush=True)
                return 130 if cancelled else 1
            # The completion record is the checkpoint. Later bookkeeping can
            # fail independently, and export can recover the attempt from it.
            atomic_json(block_dir / "complete.json", attempt)
            try:
                # The manifest is advisory. Resume, export and final acceptance
                # still reopen every checkpoint and verify its original files.
                checkpoint_ids.add(block["id"])
                manifest["checkpoint_count"] = len(checkpoint_ids)
                manifest.pop("progress", None)
                atomic_json(directory / "manifest.json", manifest)
                atomic_json(attempt_path, attempt)
                duration = round(time.monotonic() - block_started, 3)
                if case == "suite":
                    timings.setdefault((block["target"], block["phase"], block["track"]), []).append(duration)
                append_event(journal, {"event": "block-complete", "block_id": block["id"],
                                       "attempt": attempts, "duration_seconds": duration}, campaign=True)
                remaining_phase = [row for row in plan["blocks"] if row.get("phase", "qualify" if row["fault"] else "calibrate") == phase]
                if all(row["id"] in checkpoint_ids for row in remaining_phase):
                    append_event(journal, {"event": "phase-complete", "phase": phase}, campaign=True)
            except OSError as exc:
                manifest.update(stage="interrupted", error=f"Block checkpoint committed; campaign bookkeeping failed: {exc}")
                atomic_json(directory / "manifest.json", manifest)
                print(f"{manifest['error']}. Resume ID: {run_id}", file=sys.stderr, flush=True)
                return 1
            print(f"Block passed: {block['id']}; acceptance checks and restoration verified.", flush=True)
            observation = audit.get("desktop_observation")
            if observation:
                actions=observation.get('base',{}).get('actions',[])+observation['actions']
                print(f"  P3 {block['phase']}: {len(actions)} verified native action sequences; coarse output observations only.",flush=True)
            for scenario, sample in audit.get("measurements", {}).get("scenarios", {}).items():
                if 'resources' in sample:
                    metric=sample['resources']
                    print(f"  P4 {scenario}: UID CPU {metric['cpu_percent_one_logical_cpu']:.2f}% of one logical CPU; median PSS {metric['pss_mib_median']:.2f} MiB; {metric['samples']} samples; capture off.",flush=True)
                    if scenario=='window-interaction':
                        print(f"    {metric['workload']['verified_actions']} native window actions verified; configure/buffer evidence, not presentation latency.",flush=True)
                if phase=='scaling' and 'metrics' in sample:
                    metric=sample['metrics']
                    if 'span_error_pixels' in metric:
                        print(f"  P4 {scenario}: canvas span error {metric['span_error_pixels']:.2f} physical pixels; {metric['offscreen_pixels']} offscreen; original and unscaled crop retained; text quality not scored.",flush=True)
                    else:
                        print(f"  P4 {scenario}: {metric['different_pixels']} different pixels, {metric['offscreen_pixels']} offscreen; original capture retained.",flush=True)
                if "input" in sample:
                    metric = sample["input"]["injection_to_presentation_upper_ms"]
                    print(f"  P2 {scenario}: software presentation upper bound p50 {metric['p50']:.3f} ms, "
                          f"{tail_status(metric)}.", flush=True)
                if "motion" in sample:
                    metric = sample["motion"]
                    print(f"  P2 {scenario}: {metric['presented']} presented, {metric['discarded']} discarded. "
                          f"Animation interval {tail_status(metric['presentation_intervals_ms'])}.", flush=True)
                if "producer" in sample:
                    metric = sample["producer"]
                    print(f"  P2 {scenario}: {metric['completed']} GPU jobs; measured GPU duration p50 {metric['gpu_duration_ms']['p50']:.3f} ms; visible production verified.", flush=True)
                if 'contention' in sample:
                    load=sample['contention']
                    detail=(f"{load['worker_count']} pinned CPU workers; mean achieved CPU fraction {load['mean_worker_cpu_fraction']:.3f}" if load['kind']=='cpu' else
                            f"{load['jobs']} completed GPU jobs; timestamp span / elapsed {load['timestamp_span_fraction']:.3f}; global GPU utilization unmeasured")
                    print(f"    P2 {scenario} contention: {detail}; paired control and complete measurement-window coverage verified.",flush=True)
            for client,availability in audit.get('measurements',{}).get('corpus_availability',{}).items():
                print(f"  P4 corpus {client}: {availability['status']}"+
                      (f" ({availability['reason']})" if availability.get('reason') else ''),flush=True)
        result = inspect_campaign(directory)
        acceptable = result["selection_complete"]
        if case in ("all", "calibration"):
            checks = result["qualification"]["checks"]
            acceptable = acceptable and all(
                value for name, value in checks.items() if case == "all" or name.endswith(("/independent-calibrations", "/A-A-repeatability"))
            )
        with cancellation_gate(directory):
            if publish_cancellation(directory, manifest, run_id):
                return 130
            manifest["stage"] = ("done" if acceptable else "completed-with-failures"
                                 if result["failed_blocks"] or case == "suite" else "qualification-failed")
            if acceptable:
                manifest.pop("error", None)
            atomic_json(directory / "manifest.json", manifest)
        print(
            f"Execution complete: {result['execution_complete']}; failed blocks: {result['failed_blocks']}; "
            f"selection passed: {result['selection_complete']}; P0 qualification: {result['qualification']['status']}",
            flush=True,
        )
        return 0 if acceptable else 1


def latest(layout=Layout(), *, run_id=None, execution_id=None):
    if run_id is None:
        pointer = layout.base / "campaign-active.json"
        trusted(pointer)
        run_id = read_json(pointer).get("run_id")
    data = inspect_campaign(layout.base / "campaigns" / identity(run_id))
    if execution_id is not None and data["execution_id"] != identity(execution_id):
        raise BenchError("Campaign checkpoint changed before export")
    return data


def render_export(directory, data):
    if data.get("execution_mode") == "suite":
        from .presentation import render_suite
        return render_suite(directory, data)

    def escape(value):
        return html.escape(str(value), quote=True)

    exercise = data.get("execution_mode") == "exercise"
    measured = data.get("execution_mode") == "measure"
    observed = data.get("execution_mode") == "observe"
    document = """<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; img-src 'self'; style-src 'unsafe-inline'">
<title>Vela campaign evidence</title><style>
body{font:16px/1.5 system-ui;max-width:75rem;margin:3rem auto;padding:0 1rem;background:#fafbfc;color:#18232b}
table{border-collapse:collapse;width:100%}td,th{text-align:left;padding:.5rem;border-bottom:1px solid #ccd4dc}
pre{white-space:pre-wrap;overflow-wrap:anywhere}img{max-width:100%}
</style>"""
    platform = measured and any(b["phase"] in ("scaling", "overhead") for b in data["blocks"])
    document += ("<h1>P3 desktop observation</h1><p>Native launcher, window and desktop actions verified through coarse output captures. No frame-level motion or optical latency claims.</p>" if observed else
                 "<h1>Native benchmark measurements</h1><p>Scaling uses original captures. Resource measurements run without capture.</p>" if platform else
                 "<h1>P2 native-client measurements</h1><p>Fixed input, animation and paired contention workloads. "
                 "Presentation metrics use software timestamps.</p>" if measured else
                 "<h1>P1 campaign core exercise</h1><p>Scheduled phase slots ran fixed instrument controls only. "
                 "Zero measurement blocks executed. The named benchmark families were not measured.</p>" if exercise else
                 "<h1>Qualification and calibration</h1><p>Instrument acceptance evidence.</p>")
    document += "<p>No comparative desktop performance ranking; the five-family suite is incomplete.</p>"
    document += f"<p>Run: {escape(data['run_id'])}. Stage: {escape(data['stage'])}. Selection complete: {escape(data['selection_complete'])}. P0: {escape(data['qualification']['status'])}.</p>"
    if data['plan'].get('vela_sync_test'):
        document += '<p>Vela sync-test profile: VELA_SCANOUT=0, VELA_READY_WAIT=0. Plasma uses its normal profile. Keep this campaign separate from normal Vela runs.</p>'
    if "revision" in data:
        document += f"<p>Checkpoint revision: {escape(data['revision'])}.</p>"
    if 'execution_complete' in data:
        document += (f"<p>Execution finished: {escape(data['execution_complete'])}. Failed blocks: {escape(data['failed_blocks'])}. "
                     "Failed blocks retain their diagnostics and are excluded from performance statistics.</p>")
    if exercise or measured or observed:
        document += "<h2>Family coverage</h2><pre>" + escape(json.dumps(data["families"], indent=2)) + "</pre>"
    if observed:
        document += "<h2>Verified desktop actions</h2><table><tr><th>Block</th><th>Action</th><th>Observation</th><th>Captures</th></tr>"
        for block in data["observations"]:
            for action in block["result"].get("base", {}).get("actions", []) + block["result"]["actions"]:
                metric = action["metrics"]
                if metric.get("first_observed_response_upper_ms") is not None:
                    detail = (f"First observed response: {metric['first_observed_response_lower_ms']:.1f}–"
                              f"{metric['first_observed_response_upper_ms']:.1f} ms")
                    if action["kind"] in ("drag", "resize"):
                        detail += f"; {metric['distance_pixels']:.1f} physical pixels"
                elif metric.get("movement_observation") == "endpoint-only":
                    detail = f"Destination verified · trajectory unobserved · {metric['distance_pixels']:.1f} physical pixels"
                elif action["kind"] in ("drag", "resize"):
                    detail = f"Identified movement: {metric['distance_pixels']:.1f} physical pixels"
                else:
                    detail = "Final state verified"
                if metric.get("first_observed_stable_state_upper_ms") is not None:
                    # The earliest observation formats recorded only the upper bound.
                    detail += (f"; sampled stable state {metric.get('first_observed_stable_state_lower_ms', 0):.1f}–"
                               f"{metric['first_observed_stable_state_upper_ms']:.1f} ms")
                if "longest_observed_unchanged_interval_upper_ms" in metric:
                    pause = metric["longest_observed_unchanged_interval_upper_ms"]
                    if pause is None:
                        detail += " · Too few intermediate samples to estimate repeats or pause bounds"
                    else:
                        detail += f" · Longest observed pause upper bound {pause:.1f} ms"
                        if "unchanged_adjacent_observations" in metric:
                            detail += f" · Unchanged adjacent observations {metric['unchanged_adjacent_observations']}"
                if "maximum_capture_gap_ms" in metric:
                    detail += f" · Maximum capture gap {metric['maximum_capture_gap_ms']:.1f} ms"
                links = " · ".join("<a href='" + escape(block["id"] + "/" + image["image_file"]) + "'>" + label + "</a>"
                                    for image, label in ((action["captures"][0], "before"), (action["captures"][-1], "after")))
                document += "<tr>" + "".join("<td>" + escape(value) + "</td>" for value in (block["id"], action["id"], detail)) + "<td>" + links + "</td></tr>"
        document += "</table><h2>Observed load effects</h2><pre>" + escape(json.dumps({b["id"]: b["result"].get("paired_effects", {}) for b in data["observations"] if b["phase"] == "slow-apps"}, indent=2)) + "</pre>"
        document += "<p>Stable-state bounds describe sampled fingerprints. Loaded minus control bounds range from loaded lower minus control upper to loaded upper minus control lower. They include capture delay and cannot establish frame-level degradation.</p>"
        document += "<p>The launcher-0 and close-0 pair is warm-up. Captures are evidence of coarse state changes, not frame cadence.</p>"
    if measured:
        document += "<h2>Independent block statistics</h2><p>Each row is a scenario/target. Values are the median and range of independent block statistics, in the displayed units; actions/frames are not pooled as repetitions. No p99 or significance claim.</p>"
        document += "<table><tr><th>Phase</th><th>Target</th><th>Scenario</th><th>Blocks</th><th>Statistic</th><th>Median</th><th>Range</th></tr>"
        for group in data["measurements"]:
            for metric, values in group["block_statistics"].items():
                document += "<tr>" + "".join(f"<td>{escape(value)}</td>" for value in
                    (group["phase"], group["target"], group["scenario"], group["independent_blocks"], metric + ' (' + values['unit'] + ')',
                     f"{values['median']:.3f}", f"{values['min']:.3f}–{values['max']:.3f}")) + "</tr>"
        document += "</table><h2>Raw-derived scenario results and paired load effects</h2><pre>" + escape(json.dumps(data["measurements"], indent=2)) + "</pre>"
    if measured and any(b["phase"] == "scaling" for b in data["blocks"]):
        document += '<h2>Original scaling captures</h2>'
        for block in data['blocks']:
            if block.get('status')=='complete' and block.get('phase')=='scaling':
                for name, sample in block['audit']['measurements']['scenarios'].items():
                    link=block['id']+'/'+sample['image_file']
                    document += "<p><a href='"+escape(link)+"'>"+escape(block['id']+' / '+name)+"</a>"
                    if sample.get('crop_file'):
                        document += " · <a href='"+escape(block['id']+'/'+sample['crop_file'])+"'>physical pixel crop</a>"
                    document += '</p>'
                corpus=block['audit']['measurements'].get('corpus_availability')
                if corpus is not None:
                    document += '<p>Controlled Qt, GTK, embedded Qt WebEngine and Xwayland fixtures. Geometry and original visual evidence; text quality is not scored.</p><pre>'+escape(json.dumps(corpus,indent=2))+'</pre>'
    document += "<table><tr><th>Block</th><th>Phase</th><th>Target</th><th>Repetition</th><th>State</th><th>Acceptance</th></tr>"
    for block in data["blocks"]:
        document += "<tr>" + "".join(f"<td>{escape(value)}</td>" for value in
            (block["id"], block.get("phase", "qualify" if block.get("fault") else "calibrate"), block["target"],
             block["repetition"], block["status"], block.get("audit", {}).get("status", "not-run"))) + "</tr>"
        if block.get("error"):
            document += f"<tr><td colspan='6'>{escape(block['error'])}</td></tr>"
    document += "</table><h2>" + ("Qualification scope" if exercise or measured or observed else "P0 checks and repeatability") + "</h2><pre>" + escape(json.dumps(data["qualification"], indent=2)) + "</pre>"
    for block in data["blocks"]:
        calibration = block.get("audit", {}).get("calibration", {})
        if calibration:
            document += f"<h2>{escape(block['id'])}: instrument controls</h2>"
            document += "<table><tr><th>Condition</th><th>Actions</th><th>Input → reported presentation p50 upper bound (ms)</th><th>Reserved UID CPU (ms)</th></tr>"
            for name, sample in calibration.items():
                accounting, metrics = sample["session_accounting"], sample["metrics"]
                cpu = (accounting["cpu_usage_end_usec"] - accounting["cpu_usage_begin_usec"]) / 1000
                document += "<tr>" + "".join(f"<td>{escape(value)}</td>" for value in
                    (name, metrics["actions"], f"{metrics['injection_to_presentation_upper_ms']['p50']:.3f}", f"{cpu:.3f}")) + "</tr>"
            document += "</table><p>Small instrument samples; CPU totals include each condition's complete workload and setup. No p99 or desktop ranking is inferred.</p>"
        document += f"<h2>{escape(block['id'])}</h2><pre>{escape(json.dumps(block.get('audit', {}), indent=2))}</pre>"
        for image in (f"{block['id']}/{block['target']}-capture-00.png", f"{block['id']}/{block['target']}-capture-11.png"):
            if (directory / image).is_file():
                document += f"<p><img src='{escape(image)}' alt='Original isolated-session calibration capture'></p>"
    if measured and {b.get('phase') for b in data['blocks']}=={'overhead'}:
        document += '<p>Resource measurements keep capture off. Native state records do not establish presentation or optical latency.</p>'
    else:
        document += "<p>Capture is calibrated for coarse state observations only; fine-grained desktop motion remains unsupported.</p>"
    document += '</html>\n'
    atomic_text(directory / "report.html", document)


def _pilot_entries(layout, run_id, prefix, accepted=None):
    source = layout.base / "pilots" / identity(run_id)
    if accepted is None and not source.exists():
        return
    trusted(source, directory=True)
    names = accepted if accepted is not None else sorted(path.name for path in source.iterdir())
    for name in names:
        if name in (".", "..") or not re.fullmatch(r"[A-Za-z0-9_.-]+", name):
            raise BenchError("Unsafe pilot evidence filename")
        path = source / name
        trusted(path)
        digest = checked_digest(accepted[name]) if accepted is not None else None
        yield f"{prefix}/{name}", path, digest


def _collect_evidence_entries(data, layout):
    campaign = layout.base / "campaigns" / identity(data["run_id"])
    trusted(campaign, directory=True)
    for name in ("manifest.json", "plan.json", "events.jsonl", "conditions.json"):
        path = campaign / name
        if name in ("manifest.json", "plan.json") or path.exists():
            trusted(path)
            yield "campaign-" + name, path, None
    for path in sorted(campaign.glob("events-interrupted-*.txt")):
        trusted(path)
        yield "campaign-" + path.name, path, None
    for row in data["blocks"]:
        block_id = block_identity(row["id"])
        block_dir = campaign / "blocks" / block_id
        if not block_dir.exists() and row["status"] != "complete":
            continue
        trusted(block_dir, directory=True)
        accepted = completion(campaign, row_from_plan(data["plan"], block_id), required=row["status"] == "complete")
        if accepted and accepted["pilot_run_id"] != row.get("pilot_run_id"):
            raise BenchError("Campaign checkpoint changed while collecting evidence")
        for path in sorted(block_dir.iterdir()):
            if not re.fullmatch(r"(?:attempt-[0-9]+|complete)\.json", path.name):
                continue
            trusted(path)
            yield f"attempts/{block_id}-{path.name}", path, None
            if path.name != "complete.json":
                attempt = read_json(path)
                run_id = attempt["pilot_run_id"]
                if run_id != row.get("pilot_run_id"):
                    yield from _pilot_entries(layout, run_id, f"attempts/{block_id}-{path.stem}")
        if row.get("pilot_run_id"):
            yield from _pilot_entries(layout, row["pilot_run_id"], block_id, accepted["evidence"] if accepted else None)


def row_from_plan(plan, block_id):
    matches = [row for row in plan["blocks"] if row["id"] == block_id]
    if len(matches) != 1:
        raise BenchError("Export block does not match the campaign plan")
    return matches[0]


def _finalize_export_directory(directory, data, hashes):
    atomic_json(directory / "summary.json", data)
    hashes["summary.json"] = checked_digest(file_hash(directory / "summary.json"))
    kind = "execution-campaign-export" if data["kind"] == "execution-campaign" else "calibration-campaign-export"
    atomic_json(directory / "manifest.json", {"schema": 1, "kind": kind, "run_id": data["run_id"], "files": hashes})
    render_export(directory, data)


@contextmanager
def staged_export(parent, data):
    """Publish a fully written archive with a single no-replace rename."""
    parent = Path(parent)
    durable_mkdir(parent, mode=0o755, parents=True, exist_ok=True)
    revision = data.get("revision", 1)
    if type(revision) is not int or revision < 1:
        raise BenchError("Invalid campaign checkpoint revision")
    suffix = f"-r{revision}" if revision > 1 else ""
    destination = parent / ("campaign-" + identity(data["run_id"]) + suffix)
    if os.path.lexists(destination):
        raise FileExistsError(errno.EEXIST, os.strerror(errno.EEXIST), str(destination))
    staging = Path(tempfile.mkdtemp(prefix=".campaign-", dir=parent))
    try:
        yield staging, destination
        sync_directory(staging)
        # Linux renameat2 with RENAME_NOREPLACE prevents a concurrent
        # publisher from replacing even an empty destination directory.
        rename = ctypes.CDLL(None, use_errno=True).renameat2
        rename.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_uint]
        at_fdcwd, rename_noreplace = -100, 1
        if rename(at_fdcwd, os.fsencode(staging), at_fdcwd, os.fsencode(destination), rename_noreplace):
            error = ctypes.get_errno()
            raise OSError(error, os.strerror(error), str(destination))
        sync_directory(parent)
    finally:
        if staging.exists():
            shutil.rmtree(staging)


def _export_path(relative):
    path = Path(relative)
    if (
        relative != path.as_posix()
        or path.is_absolute()
        or not path.parts
        or len(path.parts) > 3
        or (len(path.parts) == 3 and path.parts[0] != "attempts")
        or any(part in (".", "..") or not re.fullmatch(r"[A-Za-z0-9_.-]+", part) for part in path.parts)
    ):
        raise BenchError("Unsafe exported evidence path")
    return path


def _write_evidence(directory, relative, chunks, expected):
    output = directory / _export_path(relative)
    durable_mkdir(output.parent, parents=True, exist_ok=True)
    digest = hashlib.sha256()
    fd = os.open(output, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, "wb") as target:
        for chunk in chunks:
            digest.update(chunk)
            target.write(chunk)
        target.flush()
        os.fsync(target.fileno())
    sync_directory(output.parent)
    if digest.hexdigest() != expected:
        raise BenchError("Source evidence changed during export")
    return expected


def export_campaign(parent, data, layout=Layout()):
    with staged_export(parent, data) as (directory, destination):
        hashes = {}
        for relative, source, expected in _collect_evidence_entries(data, layout):
            expected = expected or checked_digest(file_hash(source))
            with os.fdopen(os.open(source, os.O_RDONLY | os.O_NOFOLLOW), "rb") as stream:
                hashes[relative] = _write_evidence(directory, relative, iter(lambda: stream.read(65536), b""), expected)
        _finalize_export_directory(directory, data, hashes)
    return destination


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


def _stream_chunks(stream, remaining):
    while remaining:
        chunk = _read_exact(stream, min(65536, remaining))
        remaining -= len(chunk)
        yield chunk


def _receive_operator_export(parent, data, read_fd):
    with os.fdopen(read_fd, "rb") as stream, staged_export(parent, data) as (directory, destination):
        hashes = {}
        while True:
            header_line = stream.readline()
            if not header_line:
                raise BenchError("Operator export stream ended unexpectedly")
            header = json.loads(header_line.decode("utf-8"))
            if header.get("end") is True:
                break
            relative = header["path"]
            size = header["size"]
            if type(size) is not int or size < 0:
                raise BenchError("Invalid operator export stream size")
            hashes[relative] = _write_evidence(directory, relative, _stream_chunks(stream, size), checked_digest(header["sha256"]))
        _finalize_export_directory(directory, data, hashes)
    return destination


def export_campaign_as_operator(parent, data, uid, gid, layout=Layout()):
    """Stream root-owned evidence to a forked unprivileged child so root never touches output."""
    entries = list(_collect_evidence_entries(data, layout))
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
            directory = _receive_operator_export(parent, data, data_r)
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
        for relative, source, expected in entries:
            trusted(source)
            before = expected or checked_digest(file_hash(source))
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


def _archived_file(directory, relative):
    path = directory
    for part in _export_path(relative).parts:
        path = path / part
        if path.is_symlink():
            raise BenchError("Exported campaign evidence changed")
    if not path.is_file():
        raise BenchError("Exported campaign evidence changed")
    return path


def _read_export_evidence(directory, files, name):
    return read_json(_archived_file(directory, evidence_name(name, files)))


def _verify_export_plan(directory, files, data):
    plan = _read_export_evidence(directory, files, "campaign-plan.json")
    if plan != data["plan"] or plan.get("run_id") != data["run_id"] or plan.get("kind") != data["kind"]:
        raise BenchError("Exported campaign plan differs from the accepted plan")
    digest = fingerprint(plan)
    if "revision" in data or "campaign-manifest.json" in files:
        manifest = _read_export_evidence(directory, files, "campaign-manifest.json")
        if (
            manifest.get("plan_fingerprint") != digest
            or manifest["stage"] != data["stage"]
            or manifest.get("revision", 1) != data["revision"]
            or manifest.get("execution_id") != data["execution_id"]
        ):
            raise BenchError("Exported campaign checkpoint differs from the accepted checkpoint")
    conditions = data.get("resolved_conditions")
    if conditions is not None or "campaign-conditions.json" in files:
        record = _read_export_evidence(directory, files, "campaign-conditions.json")
        if (
            not isinstance(conditions, dict)
            or record.get("schema") != 1
            or record.get("plan_fingerprint") != digest
            or record.get("conditions") != conditions
            or record.get("conditions_fingerprint") != fingerprint(conditions)
        ):
            raise BenchError("Exported hardware conditions differ from the accepted resolution")
    blocks = plan["blocks"]
    rows = data["blocks"]
    if (
        not isinstance(blocks, list)
        or not blocks
        or not isinstance(rows, list)
        or len(rows) != len(blocks)
        or len({block_identity(block["id"]) for block in blocks}) != len(blocks)
        or any(any(row.get(key) != value for key, value in block.items()) for row, block in zip(rows, blocks))
    ):
        raise BenchError("Exported result rows differ from the immutable schedule")
    if plan["kind"] == "execution-campaign":
        execution = plan["execution"]
        phases = execution["phases"]
        if (
            not phases
            or any(phase not in MEASUREMENTS for phase in phases)
            or {block["phase"] for block in blocks} != set(phases)
            or blocks != [dict(block, fault=None) for block in execution["blocks"]]
        ):
            raise BenchError("Exported exercise schedule changed")
        if plan.get("case") == "observe":
            # Unstarted and interrupted blocks have no captured evidence to
            # bind them to the same observation method as completed blocks.
            from .desktop import SPECS
            from .desktop_base import PHASES as BASE_PHASES
            revision = plan.get("scenario_revision")
            spec = SPECS.get(revision)
            if (spec is None or execution.get("scenario_revision") != revision
                    or any(b["phase"] not in spec.get("phases", BASE_PHASES) or b.get("measurement_executed") is not True
                           or b.get("workload") != revision or b.get("measurement_spec") != spec for b in blocks)):
                raise BenchError("Exported desktop observation method differs from the planned revision")
    return plan


def _audit_export_block(directory, files, data, plan, block):
    block_id = block_identity(block["id"])
    complete = _read_export_evidence(directory, files, f"attempts/{block_id}-complete.json")
    if (
        complete.get("block") != row_from_plan(plan, block_id)
        or complete.get("status") != "complete"
        or any(complete.get(key) != block.get(key) for key in ("audit", "profile", "pilot_run_id"))
        or not complete.get("evidence")
        or any(files.get(f"{block_id}/{name}") != checked_digest(digest) for name, digest in complete["evidence"].items())
    ):
        raise BenchError("Exported result differs from the block completion record: " + block_id)
    pilot_files = {name.removeprefix(block_id + "/") for name in files if name.startswith(block_id + "/")}
    if pilot_files != set(complete["evidence"]):
        raise BenchError("Exported evidence differs from the block completion record: " + block_id)
    source = directory / block_id
    if {path.name for path in source.iterdir()} != pilot_files:
        raise BenchError("Unlisted evidence in exported block: " + block_id)
    state = _read_export_evidence(directory, files, f"{block_id}/state.json")
    snapshot = state["conditions_snapshot"]
    if snapshot["profile"] != block["profile"] or condition_identity(snapshot) != data["resolved_conditions"]:
        raise BenchError("Exported block differs from the immutable hardware conditions: " + block_id)
    if state.get("run_id") != identity(block["pilot_run_id"]) or state.get("campaign_run_id") != data["run_id"]:
        raise BenchError("Exported pilot identity differs from the campaign block: " + block_id)
    verify_export_runtime(directory, files, plan, block)
    fresh = audit_block(source, block, plan, state, evidence_files=pilot_files)
    saved = block["audit"]
    checks = fresh.get("checks", {})
    if "revision" not in data and data["kind"] == "calibration-campaign" and "desktop_profile_binding" not in saved.get("checks", {}):
        checks = {key: value for key, value in checks.items() if key != "desktop_profile_binding"}
    if (
        fresh["status"] != "passed"
        or saved.get("status") != "passed"
        or checks != saved.get("checks", {})
        or fresh.get("observed_power_sources") != saved.get("observed_power_sources")
        or fresh.get("calibration") != saved.get("calibration")
        or fresh.get("measurements") != saved.get("measurements")
        or fresh.get("desktop_observation") != saved.get("desktop_observation")
        or ("system_activity" in fresh) != ("system_activity" in saved)
        or fingerprint(fresh.get("system_activity")) != fingerprint(saved.get("system_activity"))
    ):
        reason = fresh.get("error") or ", ".join(key for key, value in fresh.get("checks", {}).items() if not value)
        raise BenchError("Exported lifecycle acceptance differs from raw pilot evidence: " + block_id + ": " + reason)
    return dict(block, audit=fresh)


def read_export(directory):
    try:
        return _read_export(Path(directory))
    except (AttributeError, KeyError, TypeError, ValueError) as exc:
        raise BenchError(f"Malformed campaign export: {exc}") from exc


def verify_export_runtime(directory, files, plan, block):
    block_id = block_identity(block["id"])
    state = _read_export_evidence(directory, files, f"{block_id}/state.json")
    target = block["target"]
    sync_test = plan.get("vela_sync_test", False)
    session_name = f"{block_id}/{target}-session.json"
    session = _read_export_evidence(directory, files, session_name) if sync_test or session_name in files else {}
    expected = vela_environment(sync_test and target == "vela")
    pilot_plan = state.get("plan", {})
    if (
        pilot_plan.get("vela_sync_test", False) is not bool(expected)
        or pilot_plan.get("vela_runtime_environment", {}) != expected
        or session.get("vela_runtime_environment", {}) != expected
        or (plan.get("kind", "execution-campaign") == "execution-campaign"
            and state.get("campaign_block", {}).get("vela_runtime_environment", {}) != expected)
    ):
        raise BenchError("Exported live session runtime flags differ from the campaign")


def audit_legacy_export(directory, files, data):
    accepted = []
    for block in data['blocks']:
        if block.get('status') != 'complete':
            accepted.append(block)
            continue
        verify_export_runtime(directory, files, data["plan"], block)
        fresh = audit_pilot(directory / block_identity(block['id']), block['target'], block.get('fault'),
                            instruments=not (data.get('execution_mode')=='measure' and block.get('phase')=='overhead'))
        saved = block.get('audit', {})
        if (fresh.get('status') != 'passed' or saved.get('status') != 'passed'
                or any(saved.get('checks', {}).get(key) != value for key,value in fresh.get('checks', {}).items())
                or fresh.get('calibration') != saved.get('calibration')):
            reason = fresh.get('error') or ', '.join(key for key,value in fresh.get('checks', {}).items() if not value)
            raise BenchError('Exported lifecycle acceptance differs from raw pilot evidence: ' + block['id'] + ': ' + reason)
        accepted.append(dict(block, audit=fresh))
    return accepted


def _normalize_v11_comparison(data, expected, accepted):
    # Early v11 exports excluded session CPU and joules but still compared
    # collector totals. Require an exact replay of that whole comparison
    # before replacing it in memory. Never trust a subset of saved deltas.
    pair = expected["desktop_comparison"]
    saved = data.get("desktop_comparison")
    if (not pair["differences"] or fingerprint(saved) == fingerprint(pair)
            or not any(b.get("workload") == "p4-pattern-resources-v11" and b["phase"] == "overhead" for b in accepted)):
        return
    rows = expected["series"]
    deltas, omitted = series.contrasts(rows, rows, pair["left"], pair["right"],
                                       expected["planned_repetitions"], legacy_idle_totals=True)
    old = [row for row in deltas if not series.idle_total(row) or
           row["metric"].startswith(("collector_", "idle_control_"))]
    if fingerprint(saved) == fingerprint(dict(pair, differences=old, omitted=omitted)):
        data["desktop_comparison"] = pair


def _read_export(directory):
    manifest = read_json(_archived_file(directory, "manifest.json"))
    if manifest.get("kind") not in ("calibration-campaign-export", "execution-campaign-export") or manifest.get("schema") != 1:
        raise BenchError("Not a supported campaign export")
    files = manifest["files"]
    for name, digest in files.items():
        expected = checked_digest(digest)
        if file_hash(_archived_file(directory, name)) != expected:
            raise BenchError("Exported campaign evidence changed")
    data = _read_export_evidence(directory, files, "summary.json")
    if identity(data["run_id"]) != manifest.get("run_id"):
        raise BenchError("Exported campaign identity/coverage changed")
    if manifest["kind"] != data.get("kind", "") + "-export":
        raise BenchError("Exported campaign kind changed")
    checkpoint = "revision" in data or "campaign-manifest.json" in files
    # Native observation was introduced after checkpointed exports.
    if not checkpoint and (data.get("execution_mode") == "observe" or data.get("plan", {}).get("case") == "observe"):
        raise BenchError("Exported desktop observation has no verified checkpoint")
    plan = _verify_export_plan(directory, files, data) if checkpoint else data["plan"]
    frozen_plan = (_read_export_evidence(directory, files, "campaign-plan.json")
                   if "campaign-plan.json" in files else {})
    if not checkpoint:
        # P4 v7 and later always exported a checkpoint. Do not let a
        # stripped manifest route those blocks through the legacy reader.
        for source in (data, plan, frozen_plan):
            if any(row.get("workload") in SESSION_VERSIONS for row in source.get("blocks", [])):
                raise BenchError("Exported platform measurement has no verified checkpoint")
    if plan.get("vela_sync_test") is not None or frozen_plan.get("vela_sync_test") is not None:
        flags = vela_environment(plan.get("vela_sync_test", False))
        if not flags or plan != frozen_plan or plan.get("execution", {}).get("vela_runtime_environment", flags) != flags:
            raise BenchError("Exported Vela runtime profile differs from the immutable campaign")
    events = []
    if "campaign-events.jsonl" in files:
        events = read_events(_archived_file(directory, "campaign-events.jsonl"))
    elif checkpoint and any(row["status"] != "not-run" for row in data["blocks"]):
        raise BenchError("Exported campaign has no journal for its recorded blocks")
    unified = plan.get("case") == "suite"
    if unified and (not checkpoint or data["kind"] != "execution-campaign"):
        raise BenchError("A five-family export requires a complete campaign checkpoint")
    if not unified and data.get("full_suite_complete") is not False:
        raise BenchError("Exported campaign identity/coverage changed")
    if not unified and data.get("selection_complete") is not all(row["status"] == "complete" for row in data["blocks"]):
        raise BenchError("Exported selection acceptance changed")
    if checkpoint:
        accepted = []
        for block in data["blocks"]:
            if block["status"] not in ("complete", "failed", "interrupted", "running", "not-run"):
                raise BenchError("Unknown exported block status")
            accepted.append(_audit_export_block(directory, files, data, plan, block)
                            if block["status"] == "complete" else block)
    else:
        accepted = audit_legacy_export(directory, files, data)
    accepted_power_readings(accepted)
    if data["kind"] == "calibration-campaign":
        qualification = qualification_summary(accepted, list(plan["context"]["targets"]))
        if qualification != data.get("qualification"):
            raise BenchError("Exported P0 qualification differs from raw pilot acceptance")
    elif checkpoint:
        if data.get("execution_mode") != plan["case"]:
            raise BenchError("Exported execution mode differs from the accepted plan")
        if plan["case"] == "exercise" and any(
            data.get(key) != value for key, value in exercise_coverage(plan, data["blocks"]).items()
        ):
            raise BenchError("Exported exercise coverage changed")
    if unified:
        expected = suite.summarize(plan, accepted, finalized=data["stage"] == "done")
        _normalize_v11_comparison(data, expected, accepted)
        if data["stage"] == "done":
            order = execution_order(accepted, events)
            if "execution_order" in data and data["execution_order"] != order:
                raise BenchError("Exported execution order differs from the accepted pilots")
            # Early archives have the same journal but no order in the summary.
            data["execution_order"] = order
        expected["qualification"] = {"status": "not-requested", "checks": {},
                                     "scope": "primary desktop-suite measurements"}
        expected["execution_complete"] = all(row["status"] in ("complete", "failed") for row in accepted)
        expected["failed_blocks"] = sum(row["status"] == "failed" for row in accepted)
        if any(fingerprint(data.get(key)) != fingerprint(value) for key, value in expected.items()):
            raise BenchError("Exported five-family results or coverage changed")
        if data.get("stage") == "done" and not expected["selection_complete"]:
            raise BenchError("Completed campaign omits mandatory results")
    elif data.get("performance_comparison_available", None if checkpoint else False) is not False:
        raise BenchError("Exported campaign claims unavailable performance results")
    if "execution_complete" in data and data["execution_complete"] is not all(
        row["status"] in ("complete", "failed") for row in data["blocks"]
    ):
        raise BenchError("Exported execution coverage changed")
    if "failed_blocks" in data and (
        type(data["failed_blocks"]) is not int or data["failed_blocks"] != sum(row["status"] == "failed" for row in data["blocks"])
    ):
        raise BenchError("Exported failed-block count changed")
    if data.get("execution_mode") == "measure":
        from .measurements import PAIRED_VERSIONS, aggregate
        from .workloads import audit_measurements
        valid = [block for block in data["blocks"] if block.get("status") == "complete"]
        for block in valid:
            actual = (block["audit"]["measurements"] if checkpoint else
                      audit_measurements(directory / block_identity(block["id"]), block["target"], block["profile"], block["phase"]))
            if actual.get('method')!=block.get('workload') or actual.get('spec')!=block.get('measurement_spec'):
                raise BenchError('Exported measurement method differs from its planned block')
            if actual.get('method') in PAIRED_VERSIONS and block.get('phase')=='slow-apps':
                if 'campaign-plan.json' not in manifest['files']:
                    raise BenchError('Exported contention has no hashed immutable plan')
                plan=read_json(directory/'campaign-plan.json')
                if actual.get('contention_uid')!=plan['context']['uid']:
                    raise BenchError('Exported contention UID differs from the planned benchmark account')
                if any(sample.get('producer',{}).get('device',{}).get('uid')!=plan['context']['uid']
                       for sample in actual['scenarios'].values() if 'producer' in sample):
                    raise BenchError('Exported producer UID differs from the planned benchmark account')
            if not checkpoint and block.get("phase") in ("scaling", "overhead"):
                if not frozen_plan or plan != frozen_plan:
                    raise BenchError("Exported platform measurement differs from its frozen plan")
                if block["phase"] == "overhead":
                    session = _read_export_evidence(directory, files, f"{block['id']}/{block['target']}-session.json")
                    if session["session"]["User"] != str(plan["context"]["uid"]):
                        raise BenchError("Exported resource session differs from the planned benchmark account")
                elif actual.get("method") in CORPUS_VERSIONS and (
                        actual.get("corpus_inventory") != plan["context"].get("corpus_inventory")
                        or actual.get("corpus_uid") != plan["context"]["uid"]):
                    raise BenchError('Exported corpus differs from frozen campaign tools/session')
            if actual != block.get("audit", {}).get("measurements"):
                raise BenchError("Exported measurement audit differs from raw evidence")
        if (data.get("measurement_blocks_executed") != len(valid) or data.get("measurements") != aggregate(data["blocks"])
                or data.get("families") != measurement_families(plan, valid)
                or data.get("performance_comparison_available") is not False):
            raise BenchError("Exported measurement aggregation or coverage changed")
    if data.get("execution_mode") == "observe":
        from .desktop import EXTENDED_VERSIONS
        valid = [block for block in accepted if block.get("status") == "complete"]
        observations = []
        for block in valid:
            actual = block["audit"]["desktop_observation"]
            if actual.get("method") != block.get("workload") or actual.get("spec") != block.get("measurement_spec"):
                raise BenchError("Exported desktop method differs from planned block")
            if actual.get("method") in EXTENDED_VERSIONS and actual.get("uid") != plan["context"]["uid"]:
                raise BenchError("Exported desktop UID differs from planned benchmark account")
            observations.append({"id": block["id"], "target": block["target"], "phase": block["phase"], "result": actual})
        if (data.get("observations") != observations
                or data.get("measurement_blocks_executed") != len(valid)
                or data.get("families") != observation_families(plan, valid)):
            raise BenchError("Exported desktop observation summary changed")
    return data
