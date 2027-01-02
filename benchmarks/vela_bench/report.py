# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Offline archive validation and a self-contained, escaped HTML report."""

import html
import json
from pathlib import Path
import re

from . import BenchError
from .archive import atomic_json, atomic_text, inspect_archive, read_json
from .discovery import runtime_inventory, runtime_packages_observed
from .model import MEASUREMENTS, canonical
from .suite import APPLICATION_MISMATCH, application_identities, consistent_application


def render_report(directory):
    directory = Path(directory)
    manifest, plan, summary = inspect_archive(directory)
    atomic_json(directory / "summary.json", summary)

    def escaped(value):
        return html.escape(str(value), quote=True)

    document = """<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src 'unsafe-inline'">
<title>Vela benchmark preflight</title><style>
body{font:16px/1.5 system-ui,sans-serif;max-width:70rem;margin:3rem auto;padding:0 1rem;color:#18232b;background:#fafbfc}
pre{white-space:pre-wrap;overflow-wrap:anywhere;background:#edf1f4;padding:1rem;border-radius:.4rem}
table{border-collapse:collapse;width:100%}td,th{padding:.5rem;text-align:left;border-bottom:1px solid #ccd4dc}
</style><h1>Vela benchmark preflight</h1>
<p>This archive contains host-side checks only. It contains no performance measurements.</p>"""
    document += f"<p>Run: {escaped(manifest['run_id'])}. Check: {escaped(summary['check_status'])}.</p>"
    document += "<table><thead><tr><th>Property</th><th>Value</th></tr></thead><tbody>"
    for key in ("execution_complete", "selection_complete", "full_suite_complete", "planned_repetitions", "valid_measurement_repetitions"):
        document += f"<tr><td>{escaped(key)}</td><td>{escaped(summary[key])}</td></tr>"
    document += "</tbody></table>"
    for title, value in (("Selection and provisional budgets", plan), ("Observed environment", manifest["environment"]),
                         ("Suite identity", manifest["suite"])):
        document += f"<h2>{escaped(title)}</h2><pre>{escaped(json.dumps(value, indent=2, sort_keys=True))}</pre>"
    document += "</html>\n"
    # Reports are derived output; they never modify the canonical evidence.
    atomic_text(directory / "report.html", document)
    return summary


def differences(left, right, prefix=""):
    if isinstance(left, dict) and isinstance(right, dict):
        rows = []
        for key in sorted(left.keys() | right.keys()):
            path = f"{prefix}.{key}" if prefix else key
            if key not in left or key not in right:
                rows.append({"field": path, "left": left.get(key), "right": right.get(key)})
            else:
                rows.extend(differences(left[key], right[key], path))
        return rows
    return [] if left == right else [{"field": prefix, "left": left, "right": right}]


def _compare_preflight(left_dir, right_dir):
    left, left_plan, left_summary = inspect_archive(left_dir)
    right, right_plan, right_summary = inspect_archive(right_dir)
    changes = []
    for name, a, b in (("environment", left["environment"], right["environment"]),
                       ("suite", left["suite"], right["suite"]),
                       ("targets", left_plan["targets"], right_plan["targets"]),
                       ("display_policy", left_plan["display_policy"], right_plan["display_policy"]),
                       ("scenario_revision", left_plan["scenario_revision"], right_plan["scenario_revision"])):
        changes.extend(differences(a, b, name))
    return {"left": left_summary["run_id"], "right": right_summary["run_id"], "differences": changes,
            "observed_metadata_match": not changes, "performance_comparison_available": False,
            "reason": "Preflight archives contain no performance measurements; matching inventory is not runtime qualification."}


def _comparison_profile(profile):
    """KScreen assigns mode IDs per query. Compare the physical modes instead."""
    if not isinstance(profile, dict) or "outputs" not in profile:
        return profile
    outputs = []
    try:
        for original in profile["outputs"]:
            row = dict(original)
            current = row.pop("current_mode_id")
            modes = row["modes"]
            if row["enabled"]:
                selected = [mode for mode in modes if mode["id"] == current]
                if len(selected) != 1:
                    raise BenchError("Missing or ambiguous active display mode")
                row["active_mode"] = {k: selected[0][k] for k in ("width", "height", "refresh_mhz")}
            # Enumeration order can change with the IDs. Keep all advertised
            # physical modes and their flags, including on disabled outputs.
            row["modes"] = sorted(({k: v for k, v in mode.items() if k != "id"} for mode in modes), key=canonical)
            outputs.append(row)
        return dict(profile, outputs=sorted(outputs, key=lambda row: row["name"]))
    except (AttributeError, KeyError, TypeError, ValueError) as exc:
        raise BenchError("Incomplete display mode evidence for comparison") from exc


def _conditions(data):
    plan = data["plan"]
    context, schedule = plan["context"], plan.get("execution", {})
    # The account ownership token is local administrative bookkeeping. The
    # accounting boundary, installed tools, session policy and UID are material.
    return {"environment": context.get("environment"), "resolved_conditions": data.get("resolved_conditions"),
            "load_devices": data.get("load_devices", {}), "execution_order": data.get("execution_order"),
            "local_application": application_identities(plan, data["blocks"]),
            "display_policy": schedule.get("display_policy"), "scenario_revision": plan.get("scenario_revision"),
            "profiles": {b["id"]: _comparison_profile(b.get("profile")) for b in data["blocks"]},
            "runtime": schedule.get("vela_runtime_environment", {}),
            "mode": schedule.get("mode"), "seed": plan.get("seed"), "phases": schedule.get("phases"),
            "workloads": {b["id"]: {k: b.get(k) for k in ("workload", "measurement_spec", "requirements")}
                          for b in plan["blocks"]},
            "installation": {k: v for k, v in context.items() if k not in ("targets", "account_tag", "environment")}}


def _target_identity(descriptor):
    files = descriptor.get("components", {})
    return bool(files) and all(isinstance(file, dict) and isinstance(file.get("sha256"), str)
                               and re.fullmatch(r"[a-f0-9]{64}", file["sha256"]) for file in files.values())


def _case_reason(block, case, status):
    """Keep the original capability or block failure visible on both sides."""
    audit = block.get("audit", {})
    if status != "unsupported":
        default = {"failed": "Block failed", "invalid": "Block interrupted or evidence rejected",
                   "not-run": "Block has not completed" if block["status"] == "running" else "Block did not run"}
        return block.get("error") or audit.get("error") or default[status]
    result = audit.get("measurements", {})
    label, _, source = case.partition("/")
    if source in ("gpu-utilization", "gpu-memory"):
        return "No qualified session GPU counter"
    if source in ("system-energy", "component-energy"):
        resource = result.get("scenarios", {}).get(label, {}).get("resources", {})
        energy = resource.get("energy", {}).get(source, {})
        reason = energy.get("reason") or "No valid energy source"
        details = [f"{zone} ({row['reason']})" for zone, row in sorted(energy.get("domains", {}).items())
                   if row.get("status") == "unsupported" and row.get("reason")]
        return " — ".join([reason, *details])
    for tool, item in result.get("corpus_availability", {}).items():
        if case.startswith(f"corpus-{tool}-"):
            return item.get("reason") or "Toolkit unavailable"
    return "Required capability unavailable"


def case_gaps(data):
    """Case coverage includes sources that produced no numeric series at all."""
    gaps = []
    for block in data["blocks"]:
        states = data.get("case_status", {}).get(block["id"], {})
        for case, status in sorted(states.items()):
            if status != "valid":
                gaps.append({"block": block["id"], "target": block["target"], "phase": block["phase"],
                             "track": block["track"], "repetition": block["repetition"], "case": case,
                             "scope": "optional" if case in block["optional_cases"] else "primary",
                             "status": status, "reason": _case_reason(block, case, status)})
    return gaps


def reported_gaps(gaps):
    """P3 v4/v5 record one shared gap for both panel motion statistics.

    Show both affected metrics without changing archived summary hashes.
    """
    repeat = "unchanged_adjacent_observations"

    def key(row):
        return row["target"], row["scenario"], row["repetition"]

    known = {key(r) for r in gaps if r["metric"] == repeat}
    rows = []
    for row in gaps:
        rows.append(row)
        if (row["metric"] == "longest_observed_unchanged_interval_upper_ms"
                and row["scenario"] in ("panel-open", "panel-close") and key(row) not in known):
            rows.append(dict(row, metric=repeat, unit="count"))
    return rows


def _packages_observed(data):
    environment = data["plan"]["context"].get("environment") or {}
    return data.get("runtime_packages_observed", True) is True and runtime_packages_observed(environment)


# A compact selection of absolute observations for the two archive summaries.
# Only contrasts() may supply changes, including their sign and uncertainty.
CARDS = {
    ("responsiveness", "client", "neutral", "injection_to_presentation_ms/p50"): "Input to presentation · p50 bounds",
    ("responsiveness", "client", "neutral", "injection_to_presentation_ms/p95"): "Input to presentation · p95 bounds",
    ("motion", "client", "neutral", "presentation_intervals_ms/p95"): "Animation interval · p95",
    ("overhead", "platform", "idle", "session_pss_mib_median"): "Idle session PSS",
}

SCENARIOS = {"neutral": "No load", "implicit": "Implicit sync", "explicit": "Explicit sync",
             "cpu": "CPU contention", "gpu": "GPU contention"}

# A p95 alone can move by a whole refresh while typical inputs stay the same.
LATENCY = {("responsiveness" if name == "neutral" else "slow-apps", "client", name, f"injection_to_presentation_ms/{q}"):
           f"{'Input to presentation' if name == 'neutral' else label} · {'' if name == 'neutral' else 'input '}{q} bounds"
           for name, label in SCENARIOS.items() for q in ("p50", "p95")}

OVERVIEW = {
    **LATENCY,
    **CARDS,
    ("motion", "client", "neutral", "motion/gaps_over_1_5_refresh_periods"): "Intervals over 1.5 refresh periods",
    ("slow-apps", "client", "implicit", "motion/gaps_over_1_5_refresh_periods"): "Implicit sync · long intervals",
    ("slow-apps", "client", "implicit", "presentation_intervals_ms/p95"): "Implicit sync · interval p95",
    ("slow-apps", "client", "implicit", "motion/effective_fps"): "Implicit sync · effective rate",
    ("slow-apps", "client", "explicit", "motion/gaps_over_1_5_refresh_periods"): "Explicit sync · long intervals",
    ("slow-apps", "client", "cpu", "motion/discarded"): "CPU contention · discarded frames",
    ("scaling", "platform", "175-snap-left", "offscreen_fraction"): "175% · left snap offscreen share",
    ("scaling", "platform", "175-snap-right", "offscreen_fraction"): "175% · right snap offscreen share",
    ("overhead", "platform", "active-animation", "cpu_percent_one_logical_cpu"): "Animation CPU",
    ("overhead", "platform", "active-animation", "elapsed_seconds"): "Animation sampling window",
    ("overhead", "platform", "active-animation", "cpu_seconds"): "Animation CPU time",
    ("overhead", "platform", "active-animation", "workload/presented"): "Animation frames presented",
    ("overhead", "platform", "active-animation", "workload/discarded"): "Animation frames discarded",
    ("overhead", "platform", "active-animation", "cpu_ms_per_presented_frame"): "Animation CPU per presented frame",
}


def overview_key(row):
    return row["phase"], row["track"], row["scenario"], row["metric"]


def frame_rates(data):
    """Derive effective frame rates from audited intervals without changing archived statistics."""
    from .series import combine_series
    rates = []
    for block in data["blocks"]:
        if (block["status"] != "complete" or block["track"] != "client"
                or block["phase"] not in ("motion", "slow-apps")):
            continue
        for scenario, sample in block["audit"]["measurements"]["scenarios"].items():
            motion = sample["motion"]
            intervals = motion["presentation_intervals_ms"]
            # The first/last visible interval excludes leading and trailing losses.
            # Report coverage and the entire commit-to-feedback observation too.
            def add(metric, unit, value, samples):
                rates.append(dict(phase=block["phase"], track="client", target=block["target"], scenario=scenario,
                                  metric="motion/" + metric, interval=False, unit=unit,
                                  blocks=[dict(repetition=block["repetition"], value=value, samples=samples)]))
            add("presented_fraction", "fraction", motion["presented"] / motion["submitted"], motion["submitted"])
            if "window_monotonic_ns" in motion:
                first, last = motion["window_monotonic_ns"]
                if last > first:
                    add("observation_seconds", "s", (last-first)/1e9, motion["submitted"])
            if intervals.get("mean", 0) > 0 and intervals["samples"] >= 100:
                # The reciprocal of the mean interval is the interval count
                # divided by the time between the first and last presentations.
                add("effective_fps", "fps", 1000 / intervals["mean"], intervals["samples"])
    return combine_series([rates])


def _legacy_animation_costs(data):
    """Enrich older block reports without changing their archived series."""
    from .platform_workloads import SESSION_VERSIONS
    from .series import animation_cost, combine_series
    rows = []
    for block in data["blocks"]:
        if (block["status"] != "complete" or block["phase"] != "overhead"
                or block.get("workload") not in SESSION_VERSIONS[:-1]):
            continue
        sample = block["audit"]["measurements"]["scenarios"]["active-animation"]
        if cost := animation_cost(sample["resources"]):
            value = dict(repetition=block["repetition"], value=cost.value, samples=cost.samples)
            rows.append(dict(phase="overhead", track="platform", target=block["target"], scenario="active-animation",
                             metric=cost.name, interval=False, unit=cost.unit, blocks=[value]))
    return combine_series([rows])


def measured_series(data):
    """Archived statistics plus the derived frame rate, for every table and view."""
    return data["series"] + frame_rates(data) + _legacy_animation_costs(data)


def _with_relative_rates(rows):
    """A frame rate has a true zero, so its relative change is meaningful."""
    return [dict(row, relative_percent=100 * row["right_minus_left"] / row["left"])
            if row["metric"] == "motion/effective_fps" and row["left"] >= .1 else row for row in rows]


def desktop_differences(data):
    """Only an eligible pair of desktops has differences, including the derived rate."""
    from .series import contrasts, idle_total
    if not data["performance_comparison_available"] or not _packages_observed(data):
        return []
    pair, rates = data["desktop_comparison"], frame_rates(data) + _legacy_animation_costs(data)
    rows, _ = contrasts(rates, rates, pair["left"], pair["right"], data["planned_repetitions"])
    return [r for r in pair["differences"] if not idle_total(r)] + _with_relative_rates(rows)


def _snapshot(data, target):
    rows = {overview_key(r): r for r in measured_series(data) if r["target"] == target
            and r["independent_blocks"] == data["planned_repetitions"]}
    return [rows[key] for key in OVERVIEW if key in rows]


def _brief_change(row):
    def brief(value):
        if value is None:
            return "not recorded"
        if isinstance(value, (dict, list)):
            return "recorded"
        text = str(value)
        return text[:12] + "…" if re.fullmatch(r"[a-f0-9]{40,64}", text) else text

    before, after = brief(row["left"]), brief(row["right"])
    return f"{before} → {after}" if before != after else "changed"


def condition_changes(rows):
    """Name what differs between two campaigns without listing every digest."""
    methods, settings, files, groups = {}, set(), 0, {}
    for row in rows:
        area, _, field = row["field"].partition(".")
        if area == "workloads":
            block, _, key = field.partition(".")
            family = next((name for name in MEASUREMENTS if name in block), block)
            if key == "workload":
                methods.setdefault(_brief_change(row), set()).add(family)
            else:
                settings.add(family)
        elif row["field"].startswith("installation.launcher_files."):
            files += 1
        else:
            # Two levels keep a package update apart from a kernel update.
            groups.setdefault(".".join(row["field"].split(".")[:2]), []).append(row)

    def families(names):
        return ", ".join(name for name in MEASUREMENTS if name in names) or ", ".join(sorted(names))

    changes = [{"condition": "Measurement method · " + families(names), "change": change}
               for change, names in sorted(methods.items())]
    # A new method normally brings new settings. Repeat them only when they stand alone.
    settings -= set().union(*methods.values())
    if settings:
        changes.append({"condition": "Measurement settings · " + families(settings), "change": "changed"})
    if files:
        changes.append({"condition": "Installed benchmark files", "change": f"{files} changed"})
    for name, items in sorted(groups.items()):
        if len(items) > 3:
            changes.append({"condition": name, "change": f"{len(items)} changed values"})
        else:
            changes += [{"condition": row["field"], "change": _brief_change(row)}
                        for row in items]
    return changes


def compare_results(left, right, *, target=None):
    """Compare already reopened exports. Only the chosen artifact may vary."""
    from .energy import accepted_power_readings
    from .series import contrasts
    identity = [d["plan"]["context"]["targets"] for d in (left, right)]
    shared = set(identity[0]) & set(identity[1])
    if target is not None and target not in shared:
        raise BenchError("The requested target must occur in both archives")
    conditions = [_conditions(side) for side in (left, right)]
    changed = differences(*conditions)
    a, b = (accepted_power_readings(side["blocks"]) for side in (left, right))
    for name in sorted(a.keys() & b.keys()):
        changed.extend(differences(a[name], b[name], f"observed_power_sources.{name}"))
    artifact_changes = differences(*identity, "targets")
    diagnostics = []
    if left["run_id"] == right["run_id"]:
        diagnostics.append("The two exports belong to the same campaign")
    if any(d.get("execution_mode") != "suite" or d["plan"].get("case") != "suite" for d in (left, right)):
        diagnostics.append("Only versioned five-family campaigns support measurement comparisons")
    if any(d["stage"] != "done" or not d.get("selection_complete") or not d.get("execution_complete")
           for d in (left, right)):
        diagnostics.append("Both selected matrices must be complete")
    if any(not d.get("consistent_load_device", True) for d in (left, right)):
        diagnostics.append("Vulkan device, driver, queue or CPU placement varied within one campaign")
    if not all(consistent_application(side["local_application"]) for side in conditions):
        diagnostics.append(APPLICATION_MISMATCH)
    if any(d["plan"].get("vela_sync_test") for d in (left, right)):
        diagnostics.append("Diagnostic Vela profiles are excluded from normal-session comparisons")
    if any(not d.get("resolved_conditions") or not d["plan"]["context"].get("environment")
           or not d["plan"]["context"].get("launcher_files") for d in (left, right)):
        diagnostics.append("Missing runtime, hardware or instrument identity")
    if not all(_packages_observed(d) for d in (left, right)):
        if any(runtime_inventory(d["plan"]["context"].get("environment") or {}) == "partial" for d in (left, right)):
            diagnostics.append("Partial runtime inventory. Require Qt, Wayland and graphics package versions")
        else:
            diagnostics.append("Runtime package inventory was unavailable")
    # Individually accepted campaigns can still illustrate their own observations
    # if an update changed the environment. Never pair these as performance deltas.
    show_context = bool(changed) and not diagnostics
    if changed:
        diagnostics.append("Environment, configuration, workload or instrument identity differs")
    if not shared:
        diagnostics.append("No common installed targets")
    targets = {}
    sides = {"left": left, "right": right}
    missing = {side: case_gaps(data) for side, data in sides.items()}
    unavailable = {side: reported_gaps(data.get("metric_gaps", [])) for side, data in sides.items()}
    for name in sorted([target] if target else shared):
        blocked = list(diagnostics)
        if any(not _target_identity(targets_[name]) for targets_ in identity):
            blocked.append("Missing component identities")
        if any(not row["field"].startswith(f"targets.{name}.") for row in artifact_changes):
            blocked.append("Another installed desktop changed")
        rows, omitted = [], []
        if not blocked:
            rows, omitted = contrasts(measured_series(left), measured_series(right), name, name,
                                      left["planned_repetitions"])
            rows = _with_relative_rates(rows)
            if not rows:
                blocked.append("No matched metrics with all required repetitions")
        gaps = {side: [r for r in values if r["target"] == name] for side, values in unavailable.items()}
        cases = {side: [r for r in values if r["target"] == name] for side, values in missing.items()}
        targets[name] = {"compatible": not blocked, "reasons": blocked, "metric_gaps": gaps, "case_gaps": cases,
                         "left": identity[0][name], "right": identity[1][name], "metrics": rows, "omitted": omitted}
        if show_context and all(_target_identity(t[name]) for t in identity):
            targets[name]["observations"] = {side: _snapshot(data, name) for side, data in sides.items()}
    comparable = any(item["compatible"] for item in targets.values())
    replicated = comparable and all(d.get("replicated_selection") for d in (left, right))
    coverage = {side: {"stage": data["stage"], "families": data.get("families", {}),
                       "planned_repetitions": data.get("planned_repetitions"),
                       "execution_complete": data.get("execution_complete"),
                       "selection_complete": data.get("selection_complete"),
                       "full_suite_complete": data.get("full_suite_complete"),
                       "qualification": (data.get("qualification") or {}).get("status"),
                       # Completeness is campaign-wide even with an explicit target filter.
                       "other_primary_gaps": [r for r in missing[side] if r["scope"] == "primary"
                                              and r["target"] not in targets],
                       "other_optional_gaps": [r for r in missing[side] if r["scope"] == "optional"
                                               and r["target"] not in targets],
                       "other_metric_gaps": [r for r in unavailable[side] if r["target"] not in targets],
                       "runtime_packages_observed": _packages_observed(data)}
                for side, data in sides.items()}
    return {"left": left["run_id"], "right": right["run_id"], "targets": targets, "coverage": coverage,
            "condition_changes": condition_changes(changed),
            "differences": changed + artifact_changes, "observed_metadata_match": not (changed or artifact_changes),
            "performance_comparison_available": comparable, "replicated": replicated,
            "reason": ("Descriptive differences of independent block medians, right minus left. "
                       + ("Three repetitions per selection." if replicated else "Single repetition only.")
                       + " No significance or causal attribution." if comparable else
                       "Performance deltas withheld. " + (". ".join(diagnostics) if diagnostics else
                                                           "See target-specific compatibility gaps."))}


def compare_archives(left_dir, right_dir, *, target=None):
    from .campaign import read_export
    paths = (Path(left_dir), Path(right_dir))
    kinds = []
    for path in paths:
        manifest = read_json(path / "manifest.json")
        if not isinstance(manifest, dict):
            raise BenchError("Archive manifest must be an object")
        kinds.append(manifest.get("kind"))
    if kinds == ["preflight", "preflight"]:
        if target is not None:
            raise BenchError("Preflight archives have no target measurements")
        return _compare_preflight(*paths)
    if "preflight" in kinds:
        raise BenchError("Preflight and performance archives are different kinds of evidence")
    return compare_results(*(read_export(path) for path in paths), target=target)
