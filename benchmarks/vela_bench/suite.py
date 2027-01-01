# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Versioned five-family matrix, shared by planning and offline validation."""

from collections import Counter
import statistics

from . import BenchError
from .discovery import runtime_packages_observed
from .model import MEASUREMENTS, fingerprint

VERSION = "desktop-suite-v1"
COUNTDOWN = 5
APPLICATION_MISMATCH = "Local application method, Qt version or font is missing or inconsistent within the campaign"
DESKTOP_PHASES = ("responsiveness", "motion", "slow-apps")
LOADS = ("explicit", "implicit", "cpu", "gpu")
TOOLKITS = ("qt-wayland", "gtk-wayland", "browser-wayland", "qt-xwayland")
# Unsupported optional sources are never interpreted as a zero measurement.
RESOURCES = ("idle", "active-animation", "window-interaction", "local-hash", "local-application")
OPTIONAL = tuple(f"{name}/{source}" for name in RESOURCES
                 for source in ("gpu-utilization", "gpu-memory", "component-energy", "system-energy"))


def scenarios(phase, track):
    """The auditor also checks the raw evidence for every one of these IDs."""
    if track == "desktop":
        if phase == "responsiveness":
            return ([f"{kind}-{i}" for i in range(6) for kind in ("launcher", "close")]
                    + ["launched", "desktop-hide", "desktop-restore", "alt-tab", "window-menu", "window-menu-close"])
        if phase == "motion":
            return ["window-drag", "panel-open", "panel-close", "window-resize", "snap-left", "snap-right",
                    "maximize", "restore", "workspace-out", "workspace-back"]
        if phase == "slow-apps":
            return [f"{mode}-{condition}-{name}" for mode in LOADS
                    for condition in ("control", "loaded") for name in ("launcher", "launcher-close", "drag")]
    if track == "client":
        if phase in ("motion", "responsiveness"):
            return ["neutral"]
        if phase == "slow-apps":
            return [name for mode in LOADS for name in (mode + "-control", mode)]
    if track == "platform":
        if phase == "scaling":
            return [f"{prefix}{scale}-{state}" for prefix in ("", *(f"corpus-{tool}-" for tool in TOOLKITS))
                    for scale in (100, 125, 150, 175, 200)
                    for state in ("opened", "snap-left", "snap-right", "maximized", "restored")]
        if phase == "overhead":
            return list(RESOURCES)
    raise BenchError("Unknown desktop-suite measurement selection")


def tracks(phase):
    return ("client", "desktop") if phase in DESKTOP_PHASES else ("platform",)


def case_counts(blocks):
    counts = {}
    for block in blocks:
        family = counts.setdefault(block["phase"], {"blocks": 0, "primary": 0, "optional": 0})
        family["blocks"] += 1
        family["primary"] += len(block["primary_cases"])
        family["optional"] += len(block["optional_cases"])
    return counts


def remaining_seconds(blocks, timings):
    """Use only previously accepted matching blocks within this execution."""
    total = 0
    for block in blocks:
        history = timings.get((block["target"], block["phase"], block["track"]))
        total += statistics.median(history) if history else (
            block["preparation_budget_seconds"] + block["measurement_budget_seconds"])
    return round(total, 3)


def notice_lines(plan):
    counts = plan["case_counts"]
    cases = ", ".join(f"{phase} {family['primary']} + {family['optional']}" for phase, family in counts.items())
    return (f"Cases across all sessions (required + optional): {cases}.",
            f"Uncalibrated phase budgets. Hard deadline {plan['timeout_per_block_seconds']} seconds per block, "
            "including recovery. No automatic retries.",
            "Primary monitor at native fixed refresh, scale 1, full brightness and performance power. "
            "Scaling temporarily changes the scale. Idle inhibition lasts only for the benchmark login.",
            "Sign out of personal desktops first. Personal sessions will not be terminated. "
            "The greeter may stop. The original TTY and hardware settings are restored after each block.",
            f"Takeover follows a {plan['countdown_seconds']}-second countdown. Ctrl+Alt+Esc aborts live tests. "
            "No reboot is planned.")


def expand(plan):
    """Give native actions a fresh desktop and calibration of their own."""
    from . import desktop, idle
    blocks = []
    for original in plan["blocks"]:
        phase = original["phase"]
        for track in tracks(phase):
            block = dict(original, track=track, primary_cases=scenarios(phase, track),
                         optional_cases=list(OPTIONAL) if phase == "overhead" else [])
            if track == "desktop":
                block.update(id="desktop-" + block["id"], workload=desktop.VERSION,
                             measurement_spec=desktop.SPEC, measurement_budget_seconds=240 if phase == "slow-apps" else 120,
                             requirements=["input", "capture", "native-scene", "instrument-calibration"]
                             + (["load"] if phase == "slow-apps" else []))
            blocks.append(block)
    plan.update(execution_mode="suite", scenario_revision=VERSION, blocks=blocks,
                idle_control={"policy": idle.POLICY, "backends": {k: idle.BACKENDS[k] for k in plan["targets"]}},
                measurement_scope="primary client, desktop observation, scaling and resource scenarios")
    plan.update(case_counts=case_counts(blocks), countdown_seconds=COUNTDOWN,
                timeout_per_block_seconds=max(b["deadline_seconds"] for b in blocks))
    plan["operator_notice"] = list(notice_lines(plan))
    plan["estimate"]["minimum_seconds"] = 10 + sum(
        b["measurement_budget_seconds"] + b["preparation_budget_seconds"] for b in blocks)
    plan["estimate"]["maximum_seconds"] = 10 + sum(b["deadline_seconds"] for b in blocks)


def archive_methods(expected, recorded):
    """Permit complete older P2, P3 and P4 matrices only when reopening evidence.

    Never take a measurement specification or an action list from the
    archive. Each track must use one method across all targets and blocks.
    """
    from .desktop import SPEC_V4, SPEC_V5, SPEC_V6, SPEC_V7 as desktop_v7
    from .measurements import SPEC_V4 as client_v4
    from .platform_workloads import SPEC_V7, SPEC_V8, SPEC_V9, SPEC_V10
    if not isinstance(recorded, list) or not all(isinstance(b, dict) for b in recorded):
        raise BenchError("Invalid archived measurement schedule")
    for track, methods in (("client", (client_v4,)), ("desktop", (SPEC_V4, SPEC_V5, SPEC_V6, desktop_v7)),
                           ("platform", (SPEC_V7, SPEC_V8, SPEC_V9, SPEC_V10))):
        for spec in methods:
            if any(b.get("workload") == spec["version"] for b in recorded):
                expected = [dict(b, workload=spec["version"], measurement_spec=spec)
                            if b["track"] == track else b for b in expected]
                break
    return expected


def verify_schedule(plan):
    """Rebuild the required target × repetition × workload product, even for rehashed exports."""
    from .model import load_campaign, make_plan
    schedule = plan["execution"]
    context = plan["context"]
    phases = schedule["phases"]
    if (plan["case"] != "suite" or plan["scenario_revision"] != VERSION
            or type(plan["fast"]) is not bool or type(plan["seed"]) is not int or not 0 <= plan["seed"] < 2**32
            or not phases or phases != [name for name in MEASUREMENTS if name in phases]):
        raise BenchError("Invalid five-family schedule identity or coverage")
    # Regenerate from fixed definitions, independent of the archived block
    # list. This binds methods/specs, profiles, versions and every case to the
    # same policy on all targets and repetitions, including in offline reads.
    inventory = {"targets": context["targets"], "environment": context["environment"],
                 "suite": {"installed_files": context["launcher_files"]}}
    config = dict(load_campaign(), seed=plan["seed"])
    expected = make_plan(config, inventory, targets=list(context["targets"]), phases=phases,
                         fast=plan["fast"], vela_sync_test=plan.get("vela_sync_test", False))
    expected["blocks"] = archive_methods(expected["blocks"], plan["blocks"])
    # Before P4 v10 even a resource-only plan listed calibration in its
    # estimate. Preserve that exact fingerprint when reopening old suites.
    if phases == ["overhead"]:
        from .platform_workloads import ACTIVE_VERSIONS
        if expected["blocks"][0]["workload"] not in ACTIVE_VERSIONS:
            expected["estimate"]["includes"].insert(2, "calibration")
    expected.pop("fingerprint")
    expected["fingerprint"] = fingerprint(expected)
    if (fingerprint(schedule) != fingerprint(expected)
            or fingerprint(plan["blocks"]) != fingerprint([dict(b, fault=None) for b in expected["blocks"]])):
        raise BenchError("Campaign differs from the fixed desktop-suite matrix or runtime identity")


def actions(result):
    return result.get("base", {}).get("actions", []) + result["actions"]


def _load_source(block, mode):
    data = block["audit"]
    producer = mode in ("explicit", "implicit")
    if block["track"] == "desktop":
        metrics = data["desktop_observation"]["loads"][mode]["metrics"]
        return metrics["device" if producer else "source"]
    sample = data["measurements"]["scenarios"][mode]
    return sample["producer"]["device"] if producer else sample["contention"]["source"]


def gpu_identity(block):
    """Distinguish Vulkan drivers even with identical guest DRM modules."""
    producers = [_load_source(block, mode) for mode in ("explicit", "implicit")]
    gpu = _load_source(block, "gpu")
    fields = ("vendor_id", "device_id", "drm_major", "drm_minor", "driver_id", "driver_version", "api_version")
    device = {name: gpu.get(name) for name in fields}
    if (any(type(value) is not int or value < 0 for value in device.values())
            or not device["driver_id"] or not device["api_version"]
            or any(any(item.get(key) != value for key, value in device.items()) for item in producers)
            or producers[0].get("sync_fd_source") not in ("semaphore", "submission-fence")
            or producers[0].get("sync_fd_source") != producers[1].get("sync_fd_source")):
        raise BenchError("Incomplete or inconsistent Vulkan producer and load identity")
    return dict(device, sync_fd_source=producers[0]["sync_fd_source"])


def load_placement(block):
    """Compare the CPUs selected by the helper, never worker PIDs or timings."""
    source = _load_source(block, "cpu")
    allowed = source["allowed_cpus"]
    cpus = [worker["cpu"] for worker in source["workers"]]
    if (type(allowed) is not int or not 1 <= allowed <= 65536
            or any(type(cpu) is not int or not 0 <= cpu < 65536 for cpu in cpus)
            or len(cpus) != min(allowed, 32) or len(set(cpus)) != len(cpus)):
        raise BenchError("Incomplete CPU contention placement")
    # Producers prefer a compute-only queue. The GPU competitor must use
    # graphics-capable compute. Keep a separate identity for each mode.
    queues = {}
    for mode in ("explicit", "implicit", "gpu"):
        device = _load_source(block, mode)
        capability = "graphics_queue" if mode == "gpu" else "compute_only_queue"
        if type(device.get(capability)) is not bool:
            raise BenchError("Missing Vulkan queue capability")
        queues[mode] = {key: device[key] for key in
                        ("queue_family", capability, "timestamp_valid_bits", "timestamp_period_ns")}
    return {"allowed_cpus": allowed, "worker_cpus": sorted(cpus), "queues": queues}


def application_identity(source, *, description=False):
    return {"method": source.get("local_workload" if description else "method"),
            "toolkit_version": source.get("toolkit_version"), "font_sha256": source.get("font_sha256")}


def application_identities(plan, blocks):
    """Use the verified B5 events, excluding per-run process and timing data."""
    if plan.get("case") != "suite":
        return {}
    identities = {}
    for block in blocks:
        if block["phase"] != "overhead" or block["status"] != "complete":
            continue
        sample = block["audit"]["measurements"]["scenarios"]["local-application"]
        work = sample["resources"]["workload"]
        identities[block["id"]] = application_identity(work)
    # Scaling and local application use the same Qt tool. Standalone B5
    # selections have no B4 description and still need the runtime checks.
    toolkit = plan["context"].get("corpus_inventory", {}).get("qt-wayland")
    if identities and toolkit is not None:
        identities["qt-wayland"] = application_identity(toolkit.get("description", {}), description=True)
    return identities


def consistent_application(identities):
    first = next(iter(identities.values()), None)
    return all(all(row.values()) and row == first for row in identities.values())


def case_coverage(block):
    """A completed block can still be missing a required toolkit."""
    status = block["status"]
    if status != "complete":
        state = {"failed": "failed", "interrupted": "invalid"}.get(status, "not-run")
        if status == "failed" and block.get("audit", {}).get("status") == "failed":
            state = "invalid"
        return dict.fromkeys(block["primary_cases"] + block["optional_cases"], state)
    if block["audit"]["status"] != "passed":
        raise BenchError("Completed block requires accepted evidence")
    desktop = block["track"] == "desktop"
    result = block["audit"]["desktop_observation" if desktop else "measurements"]
    if (result["method"] != block["workload"] or result["spec"] != block["measurement_spec"]
            or result["phase"] != block["phase"] or result["status"] != "passed"):
        raise BenchError("Completed block does not match its planned workload")
    observed = [a["id"] for a in actions(result)] if desktop else list(result["scenarios"])
    available = result.get("corpus_availability", {})
    missing = set()
    if block["phase"] == "scaling":
        if set(available) != set(TOOLKITS):
            raise BenchError("Missing toolkit capability records")
        for tool, item in available.items():
            if item["status"] == "unsupported":
                missing.update(name for name in block["primary_cases"] if name.startswith(f"corpus-{tool}-"))
            elif item["status"] != "supported":
                raise BenchError("Unknown toolkit capability")
    if Counter(observed) != Counter(name for name in block["primary_cases"] if name not in missing):
        raise BenchError("Accepted scenarios differ from the planned primary matrix")
    optional = dict.fromkeys(block["optional_cases"], "unsupported")
    for name in optional:
        label, metric = name.split("/")
        if metric in ("component-energy", "system-energy"):
            source = result["scenarios"][label]["resources"]["energy"][metric]
            if source["status"] not in ("valid", "unsupported"):
                raise BenchError("Unknown optional energy source status")
            optional[name] = source["status"]
    return {**dict.fromkeys(observed, "valid"), **dict.fromkeys(sorted(missing), "unsupported"), **optional}


def summarize(plan, blocks, *, finalized=True):
    """Derive coverage independently of checkpoint success and repetition count."""
    from .series import statistics_by_block, contrasts
    verify_schedule(plan)
    if len(blocks) != len(plan["blocks"]) or any(
            any(row.get(k) != v for k, v in spec.items()) for row, spec in zip(blocks, plan["blocks"])):
        raise BenchError("Coverage rows differ from the planned schedule")
    coverage = {}
    families = dict.fromkeys(MEASUREMENTS, "not-selected")
    valid = []
    counts = {}
    for block in blocks:
        phase, target = block["phase"], block["target"]
        states = case_coverage(block)
        coverage[block["id"]] = states
        if block["status"] == "complete":
            valid.append(block)
        passed = all(states[name] == "valid" for name in block["primary_cases"])
        if not passed or families[phase] == "not-selected":
            families[phase] = "complete" if passed else "incomplete"
        by_target = counts.setdefault(target, {}).setdefault(phase, {})
        track = by_target.setdefault(block["track"], {})
        for name, state in states.items():
            track[name] = track.get(name, 0) + int(state == "valid")
    complete = "incomplete" not in families.values()
    full = finalized and complete and "not-selected" not in families.values()
    loads = [b for b in valid if b["phase"] == "slow-apps"]
    devices = {b["id"]: gpu_identity(b) for b in loads}
    common_load = len({fingerprint(v) for v in devices.values()}) <= 1
    placements = {}
    for block in loads:
        placement = load_placement(block)
        devices[block["id"]]["placement"] = placement
        if placements.setdefault(block["track"], placement) != placement:
            common_load = False
    common_app = consistent_application(application_identities(plan, valid))
    environment = plan["context"].get("environment", {})
    from . import desktop, measurements, platform_workloads
    current = (desktop.VERSION, measurements.VERSION, platform_workloads.VERSION)
    historical = all(b["workload"] not in current for b in plan["blocks"])
    packages_observed = runtime_packages_observed(environment, historical=historical)
    gaps = []
    series = statistics_by_block(valid, gaps=gaps)
    paired = (finalized and common_load and common_app and packages_observed and complete
              and len(plan["execution"]["targets"]) == 2 and not plan.get("vela_sync_test", False))
    # The original totals are part of the saved summary of older archives.
    # Views and new comparisons always use rates for variable idle windows.
    legacy = any(b["workload"] in platform_workloads.SESSION_VERSIONS[:-1] for b in valid)
    comparisons, omitted = contrasts(series, series, "plasma", "vela", plan["execution"]["repetitions"],
                                     legacy_idle_totals=legacy) if paired else ([], [])
    if not common_app:
        omitted.append({"phase": "overhead", "track": "platform", "scenario": "local-application",
                        "reason": APPLICATION_MISMATCH})
    return {"execution_mode": "suite", "measurement_scope": plan["execution"]["measurement_scope"],
            "families": families, "case_status": coverage, "selection_complete": complete,
            "planned_repetitions": plan["execution"]["repetitions"], "valid_repetitions": counts,
            "full_suite_complete": full,
            "replicated_selection": finalized and complete and common_load and common_app and not plan["fast"],
            "measurement_blocks_executed": len(valid), "series": series, "metric_gaps": gaps, "load_devices": devices,
            "consistent_load_device": common_load, "runtime_packages_observed": packages_observed,
            "desktop_comparison": {"left": "plasma", "right": "vela", "differences": comparisons, "omitted": omitted},
            "performance_comparison_available": bool(comparisons)}
