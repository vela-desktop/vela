# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Explicit P0 acceptance checks over archived evidence, never a ranking."""

from pathlib import Path
import uuid

from . import BenchError
from .archive import atomic_json, decode_json, read_json
from .calibration import parse_input, require_uinput
from .diagnostics import SCENARIOS, parse_probe
from .host import FAULT_UNIT, INSTRUMENTS, Layout, load_setup, qualification_lock, require_workers_stopped, trusted
from .pixels import image_hash
from .desktop_pixels import evidence
from .session_profile import autostart_inventory


def calibration_evidence(directory, target):
    samples = {}
    for name, count, delay in (("input", 20, 0), ("input-capture", 20, 0), ("input-delay", 5, 40)):
        prefix = directory / f"{target}-{name}"
        saved = read_json(prefix.with_suffix(".json"))
        rows = [decode_json(line) for line in prefix.with_suffix(".jsonl").read_text().splitlines()]
        injections = read_json(prefix.with_suffix(".injections.json"))
        metrics = parse_input(rows, injections, count=count, delay=delay)
        if (saved.get("status") != "passed" or saved.get("uinput_cleanup") != "passed"
                or saved.get("session_accounting", {}).get("status") != "passed"):
            raise BenchError("Calibration did not verify input cleanup and complete UID accounting")
        actual = dict(saved.get("metrics", {}))
        capture = actual.pop("capture", None)
        if actual != metrics:
            raise BenchError("Calibration statistics differ from raw input/injection evidence")
        if name == "input-capture":
            if not isinstance(capture, dict) or capture.get("status") != "passed" or capture.get("scope") != "coarse-output-state-observation":
                raise BenchError("No validated unattended capture route")
            frames = capture.get("frames")
            if not isinstance(frames, list) or len(frames) != 12:
                raise BenchError("Incomplete capture calibration")
            ids = {row["frame"] for row in rows if row.get("event") == "presented"}
            seen = set()
            for index, row in enumerate(frames):
                expected = f"{target}-capture-{index:02d}.png"
                if row.get("image_file") != expected or image_hash(directory / expected) != row.get("image_sha256"):
                    raise BenchError("Capture image identity changed")
                pixels = evidence(directory / expected)
                if any(row.get(key) != pixels[key] for key in ('width', 'height', 'markers')):
                    raise BenchError('Capture metadata differs from original PNG')
                markers = row.get("markers", [])
                if len(markers) != 1 or markers[0].get("frame") not in ids:
                    raise BenchError("Capture lost the presented frame identity")
                seen.add(markers[0]["frame"])
            if len(seen) < 3:
                raise BenchError("Capture did not observe known visual changes")
            metrics["capture"] = capture
        samples[name] = {**saved, "metrics": metrics}
    baseline = samples["input"]["metrics"]["injection_to_presentation_upper_ms"]["p50"]
    delayed = samples["input-delay"]["metrics"]["injection_to_presentation_upper_ms"]["p50"]
    if delayed - baseline < 25:
        raise BenchError("The known 40 ms input/rendering defect was not distinguished")
    return samples


def audit_pilot(directory, target, fault=None):
    directory = Path(directory)
    state = read_json(directory / "state.json")
    checks = {"restored": state.get("stage") in ("done", "failed") and not state.get("cleanup_errors"),
              "hardware_restored": state.get("conditions_restore", {}).get("status") == "passed",
              "conditions_requested": isinstance(state.get("conditions_snapshot"), dict)}
    details = {}
    try:
        session = read_json(directory / f"{target}-session.json")
        checks["namespace_isolation"] = session.get("fixture_hidden_from_both_trees") is True
        checks["full_session"] = session.get("graphical_session_target") == "active"
        profile_policy = state.get('plan', {}).get('desktop_profile_policy')
        if profile_policy:
            from .session_profile import LEGACY_POLICY, POLICY
            profile = read_json(directory / f'{target}-desktop-profile.json')
            inventory = state['plan'].get('autostart_inventory')
            checks['quiet_desktop_profile'] = (profile_policy in (LEGACY_POLICY, POLICY)
                and profile.get('policy') == profile_policy
                and profile.get('secret_backend') == (profile_policy.get('vela_secret_backend') if target == 'vela' else None)
                and profile.get('autostart_inventory') == inventory
                and profile.get('disabled_autostarts') == sorted({row['name'] for row in inventory if not row['allowed']}))
        if state.get('plan', {}).get('input_policy'):
            from .input_isolation import POLICY
            guard = read_json(directory / 'input-isolation.json')
            cursor = read_json(directory / f'{target}-cursor-profile.json')
            checks['physical_input_released'] = (guard.get('policy') == POLICY
                and guard.get('status') == 'released' and guard.get('error') is None
                and guard.get('acquisition_attempted') is not False
                and guard.get('release_verified_after_worker_exit') is True)
            checks['transparent_cursor_profile'] = all(cursor.get(k) == v for k, v in POLICY.items())
        conditions = read_json(directory / f"{target}-conditions.json")
        checks["hardware_verified"] = conditions.get("status") == "passed"
        if fault:
            supervision = state.get("supervision", {})
            checks["fault_injected"] = state.get("fault_injected") == fault and state.get("unit") == FAULT_UNIT
            checks["fault_failed_run"] = state.get("stage") == "failed" and state.get("result") == "failed"
            checks["pid1_recovered"] = supervision.get("SERVICE_RESULT") == ("signal" if fault == "crash" else "timeout")
            checks["fault_input_cleaned"] = state.get("fault_uinput_cleanup") == "passed"
        else:
            checks["successful_run"] = state.get("stage") == "done" and state.get("result") == "passed"
            for scenario, delay in SCENARIOS.items():
                prefix = directory / f"{target}-{scenario}"
                saved = read_json(prefix.with_suffix(".json"))
                metrics = parse_probe(prefix.with_suffix(".jsonl").read_text(), delay=delay)
                checks["presentation_" + scenario] = saved.get("status") == "complete" and saved.get("metrics") == metrics
            details["calibration"] = calibration_evidence(directory, target)
            checks["input_capture_sensitivity_accounting"] = True
    except (BenchError, OSError, ValueError, KeyError, TypeError) as exc:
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
            refresh = baselines[0]["profile"]["mode"]["refresh_mhz"]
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
    for name in INSTRUMENTS:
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
                outcome = begin(host, [block["target"]], seconds=5, assume_yes=True, layout=layout,
                                controlled=True, calibrate=fault is None, countdown=False, run_id=run_id,
                                fault=fault, expected_conditions=reference)
                if outcome == 130:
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
                if (state["launcher_files"] != setup["files"] or state["plan"]["targets"] != {target: selected[target]}
                        or state["plan"]["autostart_inventory"] != autostarts):
                    block["status"] = "failed"
                    raise BenchError("Pilot identity differs from authorized qualification")
                snapshot = state["conditions_snapshot"]
                reference = condition_identity(snapshot)
                block.update(status="complete", profile=snapshot["profile"])
                atomic_json(summary_path, report)
            report["qualification"] = qualification_summary(blocks, selected)
            passed = report["qualification"]["status"] == "passed"
            report["stage"] = "done" if passed else "failed"
            print(f"P0 qualification: {report['qualification']['status']}.", flush=True)
            return 0 if passed else 1
        except KeyboardInterrupt:
            report["stage"] = "interrupted"
            return 130
        except (BenchError, OSError, ValueError, KeyError) as exc:
            report.update(stage="failed", error=str(exc))
            print(f"P0 qualification stopped: {exc}", flush=True)
            return 1
        finally:
            for block in blocks:
                if block.get("status") == "running":
                    block["status"] = report["stage"]
            atomic_json(summary_path, report)
