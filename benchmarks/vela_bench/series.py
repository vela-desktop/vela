# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Descriptive statistics over audited blocks. See benchmarks/statistics.md."""

import math
import statistics
from typing import NamedTuple

from . import BenchError


# Keep at least five observations in the nominal upper 5% of each distribution.
# This is a reporting floor, never a confidence or significance criterion.
MIN_P95_SAMPLES = 100
_TIMINGS = ("first_observed_response", "first_observed_stable_state")
_INPUT = "injection_to_presentation"
_GAP = "maximum_capture_gap_ms"
_PAUSE = "longest_observed_unchanged_interval_upper_ms"


class _Metric(NamedTuple):
    name: str
    unit: str
    value: int | float | list | None
    samples: int | None = None
    control_samples: int | None = None
    reason: str | None = None


def _fields(source, fields, prefix=""):
    for name, unit in fields:
        if source.get(name) is not None:
            yield _Metric(prefix + name, unit, source[name])


def _difference(left, right):
    """Right minus left, using opposite endpoints for bounded observations."""
    return [right[0] - left[1], right[1] - left[0]]


def _tail_gap(*counts):
    if any(n is None or n < MIN_P95_SAMPLES for n in counts):
        return f"p95 requires at least {MIN_P95_SAMPLES} observations per condition in this block"
    return None


def _quantiles(subject, field, *, control=None):
    """Use matched endpoint quantiles. Never subtract two upper bounds."""
    bounded = field == _INPUT + "_ms"
    fields = (_INPUT + "_lower_ms", _INPUT + "_upper_ms") if bounded else (field,)

    def counts(source):
        numbers = [source[key].get("samples") for key in fields]
        if any(n is not None and (type(n) is not int or n < 1) for n in numbers):
            raise BenchError("Invalid distribution sample count")
        if len(set(numbers)) != 1:
            raise BenchError("Inconsistent sample counts for input latency bounds")
        return numbers[0]

    def statistic(source, quantile):
        values = [source[key][quantile] for key in fields]
        return values if bounded else values[0]

    n = counts(subject)
    paired = control is not None
    baseline = counts(control) if paired else None
    reason = _tail_gap(n, baseline) if paired else _tail_gap(n)
    for q in (("p50", "p95") if paired else ("p50", "p95", "max")):
        name = f"{field}/{q}"
        if paired:
            # Keep the existing animation delta ID for comparable archives.
            name = "loaded_minus_control/" + (
                f"animation_{q}_interval_delta_ms" if field == "presentation_intervals_ms" else name)
        if q == "p95" and reason:
            yield _Metric(name, "ms", None, n, baseline, reason)
            continue
        value = statistic(subject, q)
        if paired:
            before = statistic(control, q)
            value = _difference(before, value) if bounded else value - before
        elif bounded:
            # Retain the original diagnostic columns and chart inputs.
            for key, endpoint in zip(fields, value):
                yield _Metric(f"{key}/{q}", "ms", endpoint, n)
        yield _Metric(name, "ms", value, n, baseline)


def _gap_fraction(motion):
    intervals = motion["presented"] - 1
    gaps = motion["gaps_over_1_5_refresh_periods"]
    if intervals < 1 or not 0 <= gaps <= intervals:
        raise BenchError("Invalid motion gap count or observed interval budget")
    return gaps / intervals


def _client(sample, control=None):
    if "input" in sample:
        data = sample["input"]
        yield from _quantiles(data, "injection_to_presentation_ms")
        for field in ("client_receipt_to_presentation_ms", "injection_to_client_receipt_ms", "injection_interval_ms"):
            if field in data:
                yield from _quantiles(data, field)
        yield from _fields(data, (("actions", "count"), ("failed_actions", "count")), "input/")
    if "motion" in sample:
        data = sample["motion"]
        for field in ("presentation_intervals_ms", "submission_to_presentation_ms"):
            yield from _quantiles(data, field)
        yield from _fields(data, (("gaps_over_1_5_refresh_periods", "count"), ("submitted", "count"),
                                  ("presented", "count"), ("discarded", "count")), "motion/")
        yield _Metric("motion/gap_fraction", "fraction", _gap_fraction(data), data["presented"] - 1)
    if "producer" in sample:
        data = sample["producer"]
        yield from _quantiles(data, "gpu_duration_ms")
        yield from _fields(data, (("submitted", "count"), ("completed", "count"), ("presented", "count"),
                                  ("discarded", "count"), ("pending_feedback_at_stop", "count"),
                                  ("max_commit_gap_ms", "ms")), "producer/")
    yield from _fields(sample.get("contention", {}), (
        ("cpu_seconds", "s"), ("worker_count", "count"), ("mean_worker_cpu_fraction", "fraction"),
        ("gpu_timestamp_seconds", "s"), ("timestamp_span_fraction", "fraction"), ("mean_job_ms", "ms"),
        ("jobs", "count"), ("sampled_elapsed_seconds", "s")), "contention/")
    if "degradation" in sample:
        if control is None:
            raise BenchError("Missing same-block slow-application control")
        for subject, field in (("input", "injection_to_presentation_ms"),
                               ("input", "client_receipt_to_presentation_ms"),
                               ("motion", "presentation_intervals_ms")):
            yield from _quantiles(sample[subject], field, control=control[subject])
        yield _Metric("loaded_minus_control/animation_gap_count_delta", "count",
                      sample["degradation"]["animation_gap_count_delta"])
        yield _Metric("loaded_minus_control/animation_gap_fraction_delta", "fraction",
                      _gap_fraction(sample["motion"]) - _gap_fraction(control["motion"]),
                      sample["motion"]["presented"] - 1, control["motion"]["presented"] - 1)


def _resources(data):
    yield from _fields(data, (
        ("cpu_seconds", "s"), ("cpu_percent_one_logical_cpu", "% of one CPU"),
        ("pss_mib_median", "MiB"), ("session_pss_mib_median", "MiB"), ("pss_mib_max", "MiB"),
        ("samples", "count"), ("elapsed_seconds", "s"), ("inventory_process_identities", "count"),
        ("work_end_to_cpu_sample_ms", "ms"), ("worker_end_to_inventory_ms", "ms"),
        ("workload_samples_during_run", "count"),
        ("vanished_during_inventory", "count"), ("maximum_inventory_span_ms", "ms"),
        ("collector_cpu_seconds", "s"), ("collector_children_cpu_seconds", "s"), ("collector_transport_samples", "count"),
        ("idle_control_cpu_seconds", "s"), ("idle_control_pss_mib_median", "MiB"),
        ("collector_transport_cpu_seconds_observed", "s"), ("collector_transport_pss_mib_max", "MiB")))
    if "elapsed_seconds" in data:
        if data["elapsed_seconds"] <= 0 or data["samples"] < 2:
            raise BenchError("Invalid resource sampling window")
        yield _Metric("sampling_rate_hz", "Hz", (data["samples"] - 1) / data["elapsed_seconds"])
    if data.get("collector_transport_in_uid_cpu_totals") is not None and not data["collector_transport_samples"]:
        for field, unit in (("collector_transport_cpu_seconds_observed", "s"),
                            ("collector_transport_pss_mib_max", "MiB")):
            yield _Metric(field, unit, None, 0, reason="registered collector transport was never observed alive")
    work = data.get("workload", {})
    yield from _fields(work, (
        ("submitted", "count"), ("presented", "count"), ("discarded", "count"), ("verified_actions", "count"),
        ("verified_steps", "count"), ("viewport_paints", "count"), ("chunks", "count"), ("bytes", "bytes")),
        "workload/")
    if "begin_monotonic_ns" in work and "end_monotonic_ns" in work:
        yield _Metric("workload/elapsed_seconds", "s", (work["end_monotonic_ns"] - work["begin_monotonic_ns"]) / 1e9)
    energy = data.get("energy")
    if not isinstance(energy, dict):  # Historical resource records have no counter series.
        return
    system = energy["system-energy"]
    quantities = (("energy_j", "J"), ("mean_power_w", "W"))
    if system["status"] == "valid":
        yield from _fields(system, quantities, f"system/{system['source']}/{system['method']}/")
    components = energy["component-energy"]
    for domain, value in components.get("domains", {}).items():
        if value["status"] == "valid":
            yield from _fields(value, quantities, f"component/{domain}/{value['name']}/")
        elif components["status"] == "valid":
            # Other domains may work and make the source class valid overall.
            for field, unit in quantities:
                yield _Metric(f"component/{domain}/{field}", unit, None, reason=value["reason"])


def _scaling(data):
    yield from _fields(data, (("span_error_pixels", "physical pixels"),
                              ("excluded_corner_side_pixels", "physical pixels")))
    for field in ("buffer_size", "matching_coordinate_extent_pixels",
                  "expected_physical_scale", "observed_physical_scale"):
        if field in data:
            unit = "scale factor" if field.endswith("scale") else "physical pixels"
            for axis, value in zip(("x", "y"), data[field], strict=True):
                yield _Metric(f"{field}/{axis}", unit, value)
    total = data.get("checked_pixels")
    if total is not None:
        yield _Metric("checked_pixels", "physical pixels", total)
    elif "canvas_bounds" in data:
        x0, y0, x1, y1 = data["canvas_bounds"]
        total = (x1 - x0) * (y1 - y0)
        yield _Metric("canvas_pixels", "physical pixels", total)
    if "offscreen_pixels" in data:
        clipped = data["offscreen_pixels"]
        yield _Metric("offscreen_pixels", "physical pixels", clipped, total)
        if total is not None:
            if not 0 <= clipped < total:
                raise BenchError("Invalid inspected pixel area")
            yield _Metric("offscreen_fraction", "fraction", clipped / total, total)
    if "different_pixels" in data:
        # The coordinate oracle includes offscreen positions in checked_pixels
        # but can compare RGB only where an output pixel actually exists.
        visible = total - data["offscreen_pixels"] if total is not None else None
        different = data["different_pixels"]
        yield _Metric("different_pixels", "physical pixels", different, visible)
        if visible is not None:
            if not 0 <= different <= visible:
                raise BenchError("Invalid count of different visible pixels")
            yield _Metric("different_pixel_fraction", "fraction", different / visible, visible)


def _desktop_actions(actions, *, separate_panel_gaps=False):
    # These three controls check functionality without a timed UI stimulus.
    controls = {"launched", "desktop-hide", "desktop-restore"}
    groups = {"launcher": [], "close": []}
    for action in actions:
        name = action["id"]
        if name in ("launcher-0", "close-0"):
            continue
        metrics = action["metrics"]
        movement_gap = ("destination verified but capture missed the trajectory"
                        if metrics.get("movement_observation") == "endpoint-only" else None)
        prefix, _, index = name.partition("-")
        if prefix in groups and index in ("1", "2", "3", "4", "5"):
            groups[prefix].append(metrics)
        if name not in controls:
            for field in _TIMINGS:
                upper = metrics.get(field + "_upper_ms")
                if upper is None:
                    yield name, _Metric(field, "ms", None, reason=movement_gap or "no sampled bound for this visual state")
                else:
                    yield name, _Metric(field, "ms", [metrics[field + "_lower_ms"], upper])
        if "captures" in action:
            yield name, _Metric("capture_count", "count", len(action["captures"]))
        for point in _fields(metrics, ((_GAP, "ms"), ("unchanged_adjacent_observations", "count"),
                                       ("distance_pixels", "physical pixels"))):
            yield name, point
        if _PAUSE in metrics:
            upper = metrics[_PAUSE]
            if upper is None:
                reason = movement_gap or "insufficient observations during active motion"
                yield name, _Metric(_PAUSE, "ms", None, reason=reason)
                repeat = "unchanged_adjacent_observations"
                if separate_panel_gaps and metrics.get(repeat) is None:
                    yield name, _Metric(repeat, "count", None, reason=reason)
            else:
                yield name, _Metric(_PAUSE, "ms", [0, upper])

    # The five trials belong to one block. Never filter to the fastest
    # successful subset when the stable suffix is missing on one trial.
    for name, trials in groups.items():
        if not trials:
            continue
        for field in _TIMINGS:
            observed = [m for m in trials if m.get(field + "_upper_ms") is not None]
            for label, reducer in (("p50", statistics.median), ("max", max)):
                metric = f"{field}/{label}"
                if len(observed) != 5:
                    yield name, _Metric(metric, "ms", None, len(observed), reason="requires all five measured actions")
                else:
                    bounds = [reducer(m[field + suffix] for m in observed) for suffix in ("_lower_ms", "_upper_ms")]
                    yield name, _Metric(metric, "ms", bounds, len(observed))


def _desktop(result):
    from .suite import actions
    separate = result.get("spec", {}).get("panel_gaps") == "separate-pause-and-repeat-count"
    yield from _desktop_actions(actions(result), separate_panel_gaps=separate)
    for mode, observation in result.get("loads", {}).items():
        name = "producer" if mode in ("explicit", "implicit") else "contention"
        for point in _client({name: observation["metrics"]}):
            yield mode, point
    for load, by_action in result.get("paired_effects", {}).items():
        for action, effects in by_action.items():
            name = f"{load}-{action}"
            for field in _TIMINGS:
                key = field + "_ms"
                bounds = effects[key]["loaded_minus_control_bounds"]
                reason = "missing sampled bound in the control or load" if bounds is None else None
                yield name, _Metric("loaded_minus_control/" + key, "ms", bounds, reason=reason)
            if _GAP in effects:
                yield name, _Metric("loaded_minus_control/" + _GAP, "ms", effects[_GAP]["loaded_minus_control"])
            if _PAUSE in effects:
                # A pause has only an upper bound on each side.
                value = effects[_PAUSE]
                if value["control"] is None or value["loaded"] is None:
                    yield name, _Metric("loaded_minus_control/" + _PAUSE, "ms", None,
                                        reason="missing pause bound in the control or load")
                else:
                    yield name, _Metric("loaded_minus_control/" + _PAUSE, "ms", [-value["control"], value["loaded"]])


def animation_cost(data):
    """Keep the CPU and frame count of each block together before taking medians."""
    frames = data.get("workload", {}).get("presented")
    if frames is None:
        return None
    if type(frames) is not int or frames < 1:
        raise BenchError("No presented animation frames for CPU accounting")
    return _Metric("cpu_ms_per_presented_frame", "ms/frame", 1000 * data["cpu_seconds"] / frames, frames)


def _metrics(block):
    if block["track"] == "desktop":
        yield from _desktop(block["audit"]["desktop_observation"])
        return
    scenarios = block["audit"]["measurements"]["scenarios"]
    for name, sample in scenarios.items():
        if block["track"] == "client":
            points = _client(sample, scenarios.get(name + "-control"))
        elif "resources" in sample:
            resources = sample["resources"]
            points = _resources(resources)
            if name == "active-animation":
                from .platform_workloads import VERSION
                if block["audit"]["measurements"].get("method") == VERSION and (cost := animation_cost(resources)):
                    yield name, cost
        else:
            points = _scaling(sample["metrics"])
        for point in points:
            yield name, point


def _check_value(value):
    bounds = isinstance(value, list)
    points = value if bounds else [value]
    if (any(type(v) not in (int, float) or not math.isfinite(v) for v in points)
            or (bounds and (len(points) != 2 or points[0] > points[1]))):
        raise BenchError("Invalid measured scalar or interval")
    return bounds


def statistics_by_block(blocks, *, gaps=None):
    """Keep intervals intact. Optionally collect unavailable metrics in gaps."""
    groups = {}
    missing = []
    for block in blocks:
        if block["status"] != "complete":
            continue
        for scenario, metric in _metrics(block):
            key = (block["phase"], block["track"], block["target"], scenario, metric.name)
            rep = block["repetition"]
            counts = {k: v for k, v in (("samples", metric.samples), ("control_samples", metric.control_samples))
                      if v is not None}
            if any(type(n) is not int or n < (0 if metric.reason else 1) for n in counts.values()):
                raise BenchError("Invalid statistic sample count")
            if metric.reason:
                counts.setdefault("samples", None)
                missing.append(dict(phase=key[0], track=key[1], target=key[2], repetition=rep, scenario=scenario,
                                    metric=metric.name, unit=metric.unit, status="unsupported", reason=metric.reason,
                                    **counts))
                continue
            bounds = _check_value(metric.value)
            row = groups.setdefault(key, dict(phase=key[0], track=key[1], target=key[2],
                scenario=scenario, metric=metric.name, unit=metric.unit, interval=bounds, blocks=[]))
            if (metric.unit != row["unit"] or bounds != row["interval"]
                    or any(previous["repetition"] == rep for previous in row["blocks"])):
                raise BenchError("Duplicate or incompatible block statistic")
            row["blocks"].append({"repetition": rep, "value": metric.value, **counts})
    if gaps is not None:
        gaps.extend(sorted(missing, key=lambda g: (g["phase"], g["track"], g["target"], g["repetition"],
                                                    g["scenario"], g["metric"])))
    return _summarize(groups)


def combine_series(batches):
    """Combine independent checkpoints, keeping each original value once."""
    groups = {}
    for batch in batches:
        for original in batch:
            key = tuple(original[k] for k in ("phase", "track", "target", "scenario", "metric"))
            row = groups.setdefault(key, dict(original, blocks=[]))
            for sample in original["blocks"]:
                if (original["unit"] != row["unit"] or _check_value(sample["value"]) != row["interval"]
                        or original["interval"] != row["interval"]
                        or any(prev["repetition"] == sample["repetition"] for prev in row["blocks"])):
                    raise BenchError("Incompatible checkpoint statistics")
                row["blocks"].append(sample)
    return _summarize(groups)


def _summarize(groups):
    for row in groups.values():
        row["blocks"].sort(key=lambda s: s["repetition"])
        values = [sample["value"] for sample in row["blocks"]]
        row["independent_blocks"] = len(values)
        if row["interval"]:
            row["median"] = [statistics.median(c) for c in zip(*values)]
            row["range"] = [min(v[0] for v in values), max(v[1] for v in values)]
        else:
            row["median"] = statistics.median(values)
            row["range"] = [min(values), max(values)]
    return [groups[key] for key in sorted(groups)]


def _index(rows, target):
    # Individual injection endpoints remain available for instrumentation
    # diagnostics. Differences between endpoints would hide the uncertainty.
    diagnostics = ("injection_to_presentation_lower_ms/", "injection_to_presentation_upper_ms/",
                   "injection_to_client_receipt_ms/", "loaded_minus_control/input_p50_upper_delta_ms",
                   "loaded_minus_control/input_p95_upper_delta_ms")
    return {(r["phase"], r["track"], r["scenario"], r["metric"], r["unit"]): r
            for r in rows if r["target"] == target and not r["metric"].startswith(diagnostics)}


def idle_total(row):
    """Idle windows end at a sampling tick, so raw totals have different exposure."""
    return (row["phase"] == "overhead" and row["scenario"] == "idle"
            and (row["metric"] in ("cpu_seconds", "collector_cpu_seconds", "collector_children_cpu_seconds",
                                   "idle_control_cpu_seconds", "collector_transport_cpu_seconds_observed")
                 or row["metric"].endswith("/energy_j")))


def contrasts(left, right, left_target, right_target, repetitions, *, legacy_idle_totals=False):
    """Right minus left. Signed effects, counts and intervals use absolute units."""
    before, after = _index(left, left_target), _index(right, right_target)
    comparisons, excluded = [], []
    for key in sorted(before.keys() | after.keys()):
        item = dict(zip(("phase", "track", "scenario", "metric", "unit"), key))
        a, b = before.get(key), after.get(key)
        if not a or not b or a["interval"] != b["interval"] or any(
                row["independent_blocks"] != repetitions for row in (a, b)):
            excluded.append(dict(item, reason="unmatched metric or missing repetitions"))
            continue
        if not legacy_idle_totals and idle_total(item):
            continue
        if item["metric"] in ("offscreen_pixels", "different_pixels"):
            areas = {s.get("samples") for row in (a, b) for s in row["blocks"]}
            if None in areas or len(areas) != 1:
                excluded.append(dict(item, reason="pixel counts lack a common denominator"))
                continue
        start, end = a["median"], b["median"]
        relative = None
        if a["interval"]:
            delta = _difference(start, end)
        else:
            delta = end - start
            # Ratios of signed effects or very small baselines are misleading.
            if (item["unit"] in ("ms", "s", "MiB", "% of one CPU") and start >= 0.1
                    and end >= 0 and not item["metric"].startswith("loaded_minus_control/")):
                relative = 100 * delta / start
        spread = _difference(a["range"], b["range"]) if repetitions > 1 else None
        comparisons.append(dict(item, left=start, right=end, left_range=a["range"], right_range=b["range"],
                                right_minus_left=delta, right_minus_left_range=spread,
                                relative_percent=relative, repetitions=repetitions))
    return comparisons, excluded
