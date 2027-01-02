# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Explicit P0 acceptance checks over archived evidence, never a ranking."""

from pathlib import Path
import uuid

from . import BenchError
from .archive import atomic_json, decode_json, read_json
from .calibration import parse_input, require_uinput
from .conditions import audit_condition_readback
from .energy import SampledConditions, merge_power_readings
from .diagnostics import SCENARIOS, distribution, parse_probe, probe_profile, read_bounded_text, verify_refresh
from .host import FAULT_UNIT, Layout, load_setup, qualification_lock, require_workers_stopped, trusted
from .input_isolation import POLICY as INPUT_POLICY
from .pixels import image_hash
from .desktop_pixels import evidence
from .session_profile import LEGACY_POLICY, POLICY as PROFILE_POLICY, autostart_inventory
from .targets import measured

P0_INSTRUMENTS = ("vela-bench-probe", "vela-bench-input", "vela-bench-desktop", "vela-screen-dump")


def evidence_name(name, files):
    if files is not None and name not in files:
        raise BenchError(f"Evidence file is absent from the export manifest: {name}")
    return name


def calibration_evidence(directory, target, *, expected_mode=None, evidence_files=None, private=False):
    if private:
        # Only the unprivileged private-session auditor selects this scope.
        # The physical auditor above the UID boundary always uses the default.
        scope = read_json(directory / "development-scope.json")
        if scope.get("physical_acceptance") is not False or scope.get("uid_isolation") is not False:
            raise BenchError("Expected private calibration evidence without UID isolation")
    samples = {}
    expected_backend = measured(target).capture
    for name, count, delay in (("input", 20, 0), ("input-capture", 20, 0), ("input-delay", 5, 40)):
        prefix = directory / f"{target}-{name}"
        for suffix in (".json", ".jsonl", ".injections.json"):
            evidence_name(prefix.with_suffix(suffix).name, evidence_files)
        saved = read_json(prefix.with_suffix(".json"))
        if not isinstance(saved, dict):
            raise BenchError(f"Invalid calibration summary: {prefix.with_suffix('.json').name}")
        rows = [decode_json(line) for line in read_bounded_text(prefix.with_suffix(".jsonl")).splitlines()]
        injections = read_json(prefix.with_suffix(".injections.json"))
        metrics = parse_input(rows, injections, count=count, delay=delay)
        if not private and expected_mode is not None:
            verify_refresh(rows, {"mode": expected_mode})
        accounting = saved.get("session_accounting")
        if (saved.get("status") != "passed" or saved.get("uinput_cleanup") != "passed"
                or not isinstance(accounting, dict)
                or accounting.get("status") not in (("passed", "unsupported") if private else ("passed",))):
            raise BenchError("Calibration did not verify input cleanup and complete UID accounting")
        saved_metrics = saved.get("metrics")
        if not isinstance(saved_metrics, dict):
            raise BenchError("Missing calibration metrics")
        actual = dict(saved_metrics)
        capture = actual.pop("capture", None)
        if actual != metrics:
            raise BenchError("Calibration statistics differ from raw input/injection evidence")
        if name != "input-capture":
            if capture is not None:
                raise BenchError("Unexpected capture payload in non-capture calibration")
        else:
            if (not isinstance(capture, dict) or capture.get("status") != "passed"
                    or capture.get("scope") != "coarse-output-state-observation"
                    or capture.get("backend") != expected_backend):
                raise BenchError("No validated unattended capture route")
            frames = capture.get("frames")
            if not isinstance(frames, list) or len(frames) != 12:
                raise BenchError("Incomplete capture calibration")
            ids = {row["frame"] for row in rows if row.get("event") == "presented"}
            commits = {row["frame"]: row for row in rows if row.get("event") == "commit"}
            seen_list = []
            previous_end = -1
            for index, row in enumerate(frames):
                if not isinstance(row, dict):
                    raise BenchError("Invalid capture frame record")
                if row.get("backend") != expected_backend:
                    raise BenchError("Capture frame backend mismatch")
                expected = f"{target}-capture-{index:02d}.png"
                evidence_name(expected, evidence_files)
                if row.get("image_file") != expected or image_hash(directory / expected) != row.get("image_sha256"):
                    raise BenchError("Capture image identity changed")
                pixels = evidence(directory / expected)
                if any(row.get(key) != pixels[key] for key in ('width', 'height', 'markers')):
                    raise BenchError('Capture metadata differs from original PNG')
                if expected_mode is not None and (pixels["width"], pixels["height"]) != (expected_mode["width"], expected_mode["height"]):
                    raise BenchError("Capture geometry differs from controlled physical mode")
                begin_ns, end_ns = row.get("begin_monotonic_ns"), row.get("end_monotonic_ns")
                if (type(begin_ns) is not int or type(end_ns) is not int or begin_ns < 0
                        or begin_ns > end_ns or begin_ns < previous_end):
                    raise BenchError("Capture request/receipt intervals are invalid or overlapping")
                previous_end = end_ns
                markers = row.get("markers", [])
                if len(markers) != 1 or not isinstance(markers[0], dict):
                    raise BenchError("Capture lost the presented frame identity")
                frame = markers[0].get("frame")
                if type(frame) is not int or frame not in ids:
                    raise BenchError("Capture lost the presented frame identity")
                if end_ns < commits[frame]["monotonic_ns"]:
                    raise BenchError("Capture predates the commit of the frame it claims to show")
                if seen_list and frame < seen_list[-1]:
                    raise BenchError("Capture observed non-monotonic frame IDs")
                seen_list.append(frame)
            distinct_count = len(set(seen_list))
            if distinct_count < 3:
                raise BenchError("Capture did not observe known visual changes")
            gaps = [b["begin_monotonic_ns"] - a["begin_monotonic_ns"] for a, b in zip(frames, frames[1:])]
            receipts = [row["end_monotonic_ns"] - row["begin_monotonic_ns"] for row in frames]
            if (capture.get("distinct_visual_ids") != distinct_count
                    or capture.get("request_intervals_ms") != distribution(gaps)
                    or capture.get("request_receipt_ms") != distribution(receipts)):
                raise BenchError("Capture summary statistics differ from audited frame evidence")
            metrics["capture"] = capture
        samples[name] = {**saved, "metrics": metrics}
    baseline = samples["input"]["metrics"]["injection_to_presentation_upper_ms"]["p50"]
    delayed = samples["input-delay"]["metrics"]["injection_to_presentation_upper_ms"]["p50"]
    if delayed - baseline < 25:
        raise BenchError("The known 40 ms input/rendering defect was not distinguished")
    return samples


def audit_pilot(directory, target, fault=None, *, instruments=True, evidence_files=None):
    if fault not in (None, "crash", "hang"):
        raise BenchError("Invalid qualification fault category")
    directory = Path(directory)
    checks = {}
    details = {}
    try:
        state = read_json(directory / evidence_name("state.json", evidence_files))
        if not isinstance(state, dict):
            raise BenchError("Invalid pilot state.json")
        restore_state = state.get("conditions_restore")
        checks = {"restored": state.get("stage") in ("done", "failed") and state.get("cleanup_errors") == [],
                  "hardware_restored": isinstance(restore_state, dict) and restore_state.get("status") == "passed",
                  "conditions_requested": isinstance(state.get("conditions_snapshot"), dict)}
        session = read_json(directory / evidence_name(f"{target}-session.json", evidence_files))
        if not isinstance(session, dict):
            raise BenchError(f"Invalid session evidence: {target}-session.json")
        checks["namespace_isolation"] = session.get("fixture_hidden_from_both_trees") is True
        checks["full_session"] = session.get("graphical_session_target") == "active"
        plan = state.get("plan") if isinstance(state.get("plan"), dict) else {}
        if 'vela_sync_test' in plan or 'vela_runtime_environment' in plan:
            from .model import vela_environment
            flags = vela_environment(plan.get('vela_sync_test', False))
            checks['vela_runtime_profile'] = (plan.get('vela_runtime_environment', {}) == flags
                and session.get('vela_runtime_environment', {}) == (flags if target == 'vela' else {}))
        elif session.get('vela_runtime_environment', {}) != {}:
            raise BenchError('Session evidence contains undeclared Vela runtime flags')
        profile_policy = plan.get('desktop_profile_policy')
        if profile_policy:
            profile = read_json(directory / evidence_name(f'{target}-desktop-profile.json', evidence_files))
            if not isinstance(profile, dict):
                raise BenchError(f"Invalid profile evidence: {target}-desktop-profile.json")
            inventory = plan.get('autostart_inventory')
            checks['quiet_desktop_profile'] = (profile_policy in (LEGACY_POLICY, PROFILE_POLICY)
                and profile.get('policy') == profile_policy
                and profile.get('secret_backend') == (profile_policy.get('vela_secret_backend') if target == 'vela' else None)
                and profile.get('autostart_inventory') == inventory
                and isinstance(inventory, list)
                and profile.get('disabled_autostarts') == sorted({row['name'] for row in inventory if not row['allowed']}))
        if plan.get('input_policy'):
            guard = read_json(directory / evidence_name('input-isolation.json', evidence_files))
            cursor = read_json(directory / evidence_name(f'{target}-cursor-profile.json', evidence_files))
            if not isinstance(guard, dict) or not isinstance(cursor, dict):
                raise BenchError("Invalid input isolation evidence")
            checks['physical_input_released'] = (guard.get('policy') == INPUT_POLICY
                and guard.get('status') == 'released' and guard.get('error') is None
                and guard.get('acquisition_attempted') is not False
                and guard.get('release_verified_after_worker_exit') is True)
            checks['transparent_cursor_profile'] = all(cursor.get(k) == v for k, v in INPUT_POLICY.items())
        conditions = read_json(directory / evidence_name(f"{target}-conditions.json", evidence_files))
        if not isinstance(conditions, dict):
            raise BenchError(f"Invalid conditions evidence: {target}-conditions.json")
        # Standalone qualification and measurement skip the suite session
        # audit. Reopen the applied panel level even for faults and overhead.
        # Older status-only receipts have no physical endpoint to compare.
        snapshot = state.get("conditions_snapshot")
        if ("brightness" in conditions or isinstance(snapshot, dict)
                and ("brightness" in snapshot or "source" in snapshot)):
            sampled = SampledConditions(snapshot)
            audit_condition_readback(snapshot, target, conditions, sampled=sampled)
            if None in snapshot["power_sources"].values():
                readings = state.get("power_readbacks", {}).get(target, [])
                if not isinstance(readings, list):
                    raise BenchError("Invalid power source readbacks")
                for reading in readings:
                    sampled.check_sources(reading)
                details["observed_power_sources"] = sampled.sources
        checks["hardware_verified"] = conditions.get("status") == "passed"
        if fault:
            supervision = state.get("supervision") if isinstance(state.get("supervision"), dict) else {}
            checks["fault_injected"] = state.get("fault_injected") == fault and state.get("unit") == FAULT_UNIT
            checks["fault_failed_run"] = state.get("stage") == "failed" and state.get("result") == "failed"
            if fault == "crash":
                exit_status = supervision.get("EXIT_STATUS")
                checks["pid1_recovered"] = (supervision.get("SERVICE_RESULT") == "signal"
                                            and (exit_status is None or exit_status in ("KILL", "9")))
            else:
                checks["pid1_recovered"] = (supervision.get("SERVICE_RESULT") == "timeout"
                                            and state.get("fault_hang_verified") is True)
            checks["fault_input_cleaned"] = state.get("fault_uinput_cleanup") == "passed"
        else:
            checks["successful_run"] = state.get("stage") == "done" and state.get("result") == "passed"
            if not instruments:
                campaign_block = state.get("campaign_block") if isinstance(state.get("campaign_block"), dict) else {}
                block_meta = campaign_block.get("block") if isinstance(campaign_block.get("block"), dict) else {}
                checks["capture_and_input_calibration_disabled"] = (
                    campaign_block.get("measurement_executed") is True
                    and block_meta.get("phase") == "overhead"
                    and plan.get("instrument_calibration") is False
                    and plan.get("presentation_probe") is False)
                return {"schema": 1, "method": "uid-resource-lifecycle-v2", "target": target, "fault": None,
                        "status": "passed" if all(checks.values()) else "failed", "checks": checks,
                        "performance_comparison_available": False, **details}
            physical_profile = probe_profile(state)
            if physical_profile is None:
                raise BenchError("Missing controlled display profile for qualification")
            for scenario, delay in SCENARIOS.items():
                prefix = directory / f"{target}-{scenario}"
                for suffix in (".json", ".jsonl"):
                    evidence_name(prefix.with_suffix(suffix).name, evidence_files)
                saved = read_json(prefix.with_suffix(".json"))
                if not isinstance(saved, dict):
                    raise BenchError(f"Invalid probe evidence: {prefix.with_suffix('.json').name}")
                raw = read_bounded_text(prefix.with_suffix(".jsonl"))
                metrics = parse_probe(raw, delay=delay, physical_profile=physical_profile)
                checks["presentation_" + scenario] = saved.get("status") == "complete" and saved.get("metrics") == metrics
            expected_mode = physical_profile.get("mode")
            if (not isinstance(expected_mode, dict)
                    or type(expected_mode.get("width")) is not int or expected_mode["width"] <= 0
                    or type(expected_mode.get("height")) is not int or expected_mode["height"] <= 0):
                raise BenchError("Missing controlled display mode geometry for capture audit")
            details["calibration"] = calibration_evidence(
                directory, target, expected_mode=expected_mode, evidence_files=evidence_files,
            )
            checks["input_capture_sensitivity_accounting"] = True
    except (BenchError, OSError, ValueError, KeyError, TypeError, AttributeError) as exc:
        checks["evidence_valid"] = False
        details["error"] = str(exc)
    return {"schema": 1, "method": "p0-instruments-v1", "target": target, "fault": fault,
            "status": "passed" if checks and all(checks.values()) else "failed", "checks": checks, **details,
            "capabilities": {"input": "software-uinput-to-reported-presentation", "capture": "coarse-output-state-only",
                             "fine_grained_desktop_motion": False}, "performance_comparison_available": False}


def qualification_summary(blocks, targets):
    checks, repeatability = {}, {}
    for target in targets:
        selected = [block for block in blocks if block["target"] == target and block.get("status") == "complete"]
        for fault in ("crash", "hang"):
            checks[f"{target}/{fault}"] = any(block.get("fault") == fault and block.get("audit", {}).get("status") == "passed" for block in selected)
        baselines = [block for block in selected if not block.get("fault") and block.get("audit", {}).get("status") == "passed"]
        checks[f"{target}/independent-calibrations"] = len(baselines) >= 2
        if len(baselines) >= 2:
            values = [block["audit"]["calibration"]["input"]["metrics"]["injection_to_presentation_upper_ms"]["p50"] for block in baselines]
            refreshes = [block["profile"]["mode"]["refresh_mhz"] for block in baselines]
            refresh = refreshes[0]
            if type(refresh) is not int or refresh <= 0 or any(item != refresh for item in refreshes):
                raise BenchError(f"Invalid or inconsistent refresh rate across {target} baseline blocks")
            # Versioned before any desktop/version comparison; no automatic
            # tolerance widening after seeing a preferred target's numbers.
            tolerance = max(5., 2_000_000 / refresh)
            repeatability[target] = {"independent_blocks": len(values), "p50_range_ms": max(values) - min(values),
                                     "tolerance_ms": tolerance, "qualification_only": True}
            checks[f"{target}/A-A-repeatability"] = max(values) - min(values) <= tolerance
    return {"schema": 1, "method": "p0-instruments-v1", "status": "passed" if checks and all(checks.values()) else "pending",
            "checks": checks, "repeatability": repeatability,
            "scope": "initial-machine-declared-adapters-input-and-coarse-capture", "full_suite_complete": False,
            "fine_grained_desktop_motion_supported": False, "performance_comparison_available": False}
def qualification_blocks(targets):
    return [{"target": target, "case": case, "fault": fault}
            for target in targets
            for case, fault in (("calibration-1", None), ("calibration-2", None),
                                ("crash", "crash"), ("hang", "hang"))]


def condition_identity(snapshot):
    brightness = snapshot["brightness"]
    return {"primary": snapshot["profile"]["primary"], "mode": snapshot["profile"]["mode"],
            "output_identities": snapshot["output_identities"],
            "brightness_endpoint": {key: brightness.get(key) for key in
                                    ("backend", "connector", "edid_sha256", "maximum", "bus", "device")},
            "power_sources": snapshot["power_sources"]}


def qualify(host, targets, *, assume_yes=False, layout=Layout()):
    """Run the fixed P0 acceptance sequence; keep each pilot's original evidence."""
    from .pilot import begin, resolve_targets, tty_preconditions

    selected = resolve_targets(targets)
    origin = tty_preconditions(host)
    setup = load_setup(host, layout)
    autostarts = autostart_inventory(layout)
    require_workers_stopped(host)
    for name in P0_INSTRUMENTS:
        path = layout.helper.parent / name
        if str(path) not in setup["files"]:
            raise BenchError("Install all P0 instruments first: setup --tools-dir BUILD/tools")
        trusted(path)
    require_uinput()

    with qualification_lock(layout):
        blocks = qualification_blocks(selected)
        print(f"P0 qualification: {len(blocks)} isolated pilots for {', '.join(selected)}.", flush=True)
        print("Each pilot reserves a VT, controls display, hardware brightness and power, and verifies restoration.", flush=True)
        print("Two calibrations and a supervised worker crash and UID hang are exercised per desktop.", flush=True)
        print("Physical input is isolated in each pilot. Ctrl+Alt+Esc aborts through supervised recovery.", flush=True)
        if not assume_yes:
            try:
                authorized = input("Type START to authorize P0 qualification: ") == "START"
            except EOFError:
                authorized = False
            if not authorized:
                raise BenchError("Qualification not authorized")

        root = layout.base / "qualifications"
        root.mkdir(mode=0o700, exist_ok=True)
        trusted(root, directory=True)
        directory = root / uuid.uuid4().hex
        directory.mkdir(mode=0o700)
        summary_path = directory / "summary.json"
        report = {"schema": 1, "targets": list(selected), "stage": "running", "blocks": blocks}
        atomic_json(summary_path, report)
        print(f"Qualification evidence: {summary_path}", flush=True)

        reference = None
        known_power = {}
        try:
            for block in blocks:
                if tty_preconditions(host) != origin:
                    raise BenchError("TTY/logind conditions changed during qualification")
                if load_setup(host, layout) != setup or resolve_targets(list(selected)) != selected:
                    raise BenchError("Installed instruments or desktop identities changed during qualification")
                if autostart_inventory(layout) != autostarts:
                    raise BenchError("System autostarts changed during qualification")
                fault = block["fault"]
                run_id = uuid.uuid4().hex
                block.update(status="running", pilot_run_id=run_id)
                atomic_json(summary_path, report)
                print(f"[{block['target']}/{block['case']}]", flush=True)
                recovery_errors = []
                outcome = begin(host, [block["target"]], seconds=5, assume_yes=True, layout=layout,
                                controlled=True, calibrate=fault is None, countdown=False, run_id=run_id,
                                fault=fault, expected_conditions=reference, on_recovery_error=recovery_errors.append)
                if outcome == 130:
                    if recovery_errors:
                        block["cleanup_errors"] = recovery_errors
                    raise KeyboardInterrupt
                pilot_dir = layout.base / "pilots" / run_id
                trusted(pilot_dir / "state.json")
                audit = audit_pilot(pilot_dir, block["target"], fault)
                block["audit"] = audit
                if audit["status"] != "passed" or outcome != (1 if fault else 0):
                    block["status"] = "failed"
                    raise BenchError(f"P0 acceptance failed for {block['target']}/{block['case']}")
                state = read_json(pilot_dir / "state.json")
                target = block["target"]
                plan = state.get("plan") if isinstance(state.get("plan"), dict) else {}
                required_checks = {"quiet_desktop_profile", "physical_input_released", "transparent_cursor_profile"}
                if (state["launcher_files"] != setup["files"] or plan.get("targets") != {target: selected[target]}
                        or plan.get("autostart_inventory") != autostarts
                        or plan.get("desktop_profile_policy") != PROFILE_POLICY
                        or plan.get("input_policy") != INPUT_POLICY
                        or not required_checks <= set(audit.get("checks", {}))):
                    block["status"] = "failed"
                    raise BenchError("Pilot identity differs from authorized qualification")
                snapshot = state["conditions_snapshot"]
                reference = condition_identity(snapshot)
                merge_power_readings(known_power, audit)
                block.update(status="complete", profile=snapshot["profile"])
                atomic_json(summary_path, report)
                if block["case"] == "calibration-2":
                    interim = qualification_summary(blocks, [target])
                    report["qualification"] = qualification_summary(blocks, selected)
                    atomic_json(summary_path, report)
                    if not interim["checks"].get(f"{target}/A-A-repeatability"):
                        raise BenchError(f"P0 A/A repeatability failed for {target}; stopping before fault pilots")
            final_qualification = qualification_summary(blocks, selected)
            passed = final_qualification["status"] == "passed"
            final_stage = "done" if passed else "failed"
            final_report = {**report, "qualification": final_qualification, "stage": final_stage}
            atomic_json(summary_path, final_report)
            report.update(qualification=final_qualification, stage=final_stage)
            print(f"P0 qualification: {final_qualification['status']}.", flush=True)
            return 0 if passed else 1
        except KeyboardInterrupt:
            report["stage"] = "interrupted"
            return 130
        except (BenchError, OSError, ValueError, KeyError, TypeError, AttributeError) as exc:
            report.update(stage="failed", error=str(exc))
            print(f"P0 qualification stopped: {exc}", flush=True)
            return 1
        finally:
            for block in blocks:
                if block.get("status") == "running":
                    block["status"] = report["stage"]
            try:
                atomic_json(summary_path, report)
            except OSError as exc:
                print(f"P0 qualification summary write failed (last checkpoint: {summary_path}): {exc}", flush=True)
