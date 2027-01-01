# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""English observations drawn from complete, audited suite statistics.

Each finding has a title, a sentence or more, and optionally a small table.
"""

import math

from .model import MEASUREMENTS
from .report import SCENARIOS, desktop_differences, measured_series
from .report_style import _comparison_places, _number

_INPUT = "injection_to_presentation_ms/p95"
_TYPICAL = "injection_to_presentation_ms/p50"
_EFFECT = "loaded_minus_control/" + _INPUT
_LAUNCHER = ("responsiveness", "desktop", "launcher", "first_observed_stable_state/p50")


def _display(value, unit, *, places=2):
    if isinstance(value, list):
        low, high = (_number(v, places=places) for v in value)
        return f"{low} {unit}" if low == high else f"{low} to {high} {unit}"
    if unit == "fraction":
        return _number(100 * value, places=places) + "%"
    if unit == "% of one CPU":
        return _number(value, places=places) + "% of one logical CPU"
    return f"{_number(value, places=places)} {unit}"


def _observations(row, names):
    if len(names) == 1:
        return [(names[0], row["median"], row["range"])]
    return [(names[0], row["left"], row["left_range"]), (names[1], row["right"], row["right_range"])]


def _sentence(text):
    return text[0].upper() + text[1:]


def _order(row, names, where=""):
    """Compare repeated blocks of two sides, always with the size of the difference."""
    # A separation of medians alone cannot establish consistent ordering.
    low, high = row["right_minus_left_range"]
    if low <= 0 <= high:
        return f" The observed ranges{where} overlap, so the order is inconclusive."
    direction = "lower" if high < 0 else "higher"
    relative = row["relative_percent"]
    if relative is not None and abs(relative) >= .1:
        return f" The median for {names[1]}{where} was {abs(relative):.1f}% {direction}."
    size = _display(sorted((abs(low), abs(high))), row["unit"])
    return f" {_sentence(names[1])} was {direction}{where} in every pairing of blocks, by {size}."


def separation_by_chance(repetitions):
    """Upper bound for full separation of two exchangeable groups of blocks."""
    return 2 / math.comb(2 * repetitions, repetitions)


def _medians(row, names):
    observations = _observations(row, names)
    places = _comparison_places(*(value for _, value, _ in observations), minimum=2)
    return " and ".join(f"{_display(value, row['unit'], places=places)} for {name}" for name, value, _ in observations)


def _describe(row, names, repeated):
    if not repeated:
        return f"A single pass measured {_medians(row, names)}. Repeatability is unknown."
    text = f"The median across blocks was {_medians(row, names)}."
    return text if len(names) == 1 else text + _order(row, names)


def _slow_inputs(curves, names, repetitions):
    """Shares over 1.5 refresh periods across blocks. Every planned block is required."""
    parts = []
    for name in names:
        shares = [[count / c["inputs"] for count in c["slow"]] for c in curves if c["target"] == name.lower()
                  and c["phase"] == "responsiveness" and c["scenario"] == "neutral" and "slow" in c]
        if len(shares) != repetitions:
            return ""
        low, high = min(s[0] for s in shares), max(s[1] for s in shares)
        parts.append((f"{_number(100 * low)}%" if low == high else
                      f"{_number(100 * low)} to {_number(100 * high)}%") + f" for {name}")
    scope = "across blocks" if repetitions > 1 else "in this pass"
    return f" The share of inputs over 1.5 refresh periods {scope} was " + " and ".join(parts) + "."


def _input_latency(tail, typical, names, repeated, slow):
    """Keep p50 next to p95. A tail crossing one refresh can hide equal typical inputs."""
    text = []
    for label, row in (("p95", tail), ("p50", typical)):
        text.append(f"The median {label} across blocks was {_medians(row, names)}." +
                    (_order(row, names, " at " + label) if len(names) > 1 else "") if repeated else
                    f"A single pass measured a {label} of {_medians(row, names)}.")
    return " ".join(text) + ("" if repeated else " Repeatability is unknown.") + slow


def _load_effect(effect, control, loaded, typical, names, repeated):
    """Report every side. An effect on one side alone can look like a new regression."""
    parts = []
    observations = _observations(effect, names)
    places = _comparison_places(*(change for _, change, _ in observations), minimum=2)
    for name, change, span in observations:
        trend = ("" if not repeated else ", higher in every block" if span[0] > 0 else ", lower in every block"
                 if span[1] < 0 else ", with no consistent direction across blocks")
        parts.append(f"{_display(change, 'ms', places=places)} for {name}{trend}")
    text = ("The median change in p95 within a block was " if repeated else
            "The single-pass change in p95 was ") + ("; and " if len(parts) > 1 else "").join(parts) + "."
    series = (*typical, control, loaded)
    if repeated and len(names) > 1:
        text += _order(loaded, names, " at p95 under load") + _order(typical[1], names, " at p50 under load")
    table = [(_sentence(name), *(_observations(row, names)[i][1] for row in series)) for i, name in enumerate(names)]
    return text, (("ms", "Control p50", "Loaded p50", "Control p95", "Loaded p95"), table)


def _pixel_location(row, names, edges):
    """A difference count cannot tell a shadow over the border from wrong content."""
    parts = []
    for name, _, span in _observations(row, names):
        item = edges.get((name.lower(), row["scenario"]))
        if item and span[1] > 0:
            depth, sides = max(item["sides"].values()), " and ".join(sorted(item["sides"]))
            parts.append(f" For {name}, every differing pixel lay within {depth} px of the {sides} window edge"
                         f"{'s' if len(item['sides']) > 1 else ''}." if _at_border(item) else
                         f" For {name}, differences reached {depth} px into the window.")
    return "".join(parts) + (" A panel shadow over the window also counts as a difference, so this alone does not "
                             "establish a scaling error.")


def _at_border(item):
    return max(item["sides"].values()) <= item["border"]


def _highlights(rows, names, repeated, *, slow="", edges=()):
    findings = []
    index = {(r["phase"], r["track"], r["scenario"], r["metric"]): r for r in rows}

    def peak(row):
        return max(span[1] for _, _, span in _observations(row, names))

    edges = dict(edges)

    def feature(phase, track, scenario, metric, title, note=""):
        if row := index.get((phase, track, scenario, metric)):
            findings.append((title, _describe(row, names, repeated) + note))

    tail, typical = (index.get(("responsiveness", "client", "neutral", metric)) for metric in (_INPUT, _TYPICAL))
    if tail and typical:
        findings.append(("Input to presentation · without load", _input_latency(tail, typical, names, repeated, slow)))
    feature(*_LAUNCHER, "Launcher open · stable image",
            " These bounds include the opening animation and the time between captures.")

    def slowest(row):
        rate = index.get((row["phase"], "client", row["scenario"], "motion/effective_fps"))
        return min(span[0] for _, _, span in _observations(rate, names)) if rate else math.inf

    # Keep isolated stalls visible even when the median gap rate is zero.
    gaps = [r for r in rows if r["track"] == "client" and r["metric"] == "motion/gap_fraction"
            and r["scenario"] in SCENARIOS]
    if gaps:
        row = max(gaps, key=lambda r: (peak(r), -slowest(r)))
        parts = [f"{_display(span[1], 'fraction')} for {name}" for name, _, span in _observations(row, names)]
        label = "The highest share per block" if repeated else "The single-pass share"
        text = f"{label} of intervals over 1.5 refresh periods was " + " and ".join(parts) + "."
        # The share alone hides how long each interval lasted.
        rate = index.get((row["phase"], "client", row["scenario"], "motion/effective_fps"))
        if rate:
            rates = [f"{_display(span[0], 'fps')} for {name}" for name, _, span in _observations(rate, names)]
            label = "The lowest effective rate in a block" if repeated else "The effective rate"
            text += f" {label} was " + " and ".join(rates) + "."
        drops = index.get((row["phase"], "client", row["scenario"], "motion/discarded"))
        if drops and peak(drops):
            counts = [f"{_number(span[1])} for {name}" for name, _, span in _observations(drops, names)]
            text += " Discarded submissions per block peaked at " + " and ".join(counts) + "."
        findings.append((f"Long frame intervals · {SCENARIOS[row['scenario']]}", text))

    # Select a sustained increase using the smallest lower bound, never
    # the difference between medians of separate load and control series.
    effects = []
    for scenario in SCENARIOS:
        effect, control, loaded = (index.get(("slow-apps", "client", *key)) for key in
                                   ((scenario, _EFFECT), (scenario + "-control", _INPUT), (scenario, _INPUT)))
        typical = [index.get(("slow-apps", "client", name, _TYPICAL)) for name in (scenario + "-control", scenario)]
        if effect and control and loaded and all(typical):
            rise = max(span[0] for _, _, span in _observations(effect, names))
            if rise > 0:
                effects.append((rise, scenario, (effect, control, loaded, typical)))
    if effects:
        _, scenario, series = max(effects, key=lambda item: item[0])
        findings.append((f"Input under load · {SCENARIOS[scenario]}", *_load_effect(*series, names, repeated)))

    # Compare shares of the checked area, since the canvases may differ.
    for metric, title in (("offscreen_fraction", "Content outside the display"),
                          ("different_pixel_fraction", "Visible pixels differing from the reference")):
        candidates = [r for r in rows if r["phase"] == "scaling" and r["metric"] == metric]
        if metric == "different_pixel_fraction":
            # Differences inside the window outrank those confined to its border.
            def rank(r):
                items = [edges.get((name.lower(), r["scenario"])) for name in names]
                return any(item and not _at_border(item) for item in items), peak(r)
        else:
            rank = peak
        row = max(candidates, key=rank, default=None)
        if row and peak(row) > 0:
            parts = [f"{_display(span[1], 'fraction')} for {name}" for name, _, span in _observations(row, names)]
            label = "The largest share in a block" if repeated else "The single-pass share"
            findings.append((f"{title} · {row['scenario']}", label + " was " + " and ".join(parts) + "." +
                             (_pixel_location(row, names, edges) if metric == "different_pixel_fraction" else "")))
            break
    feature("overhead", "platform", "idle", "session_pss_mib_median", "Session memory at idle · PSS")
    animation = {metric: row for (phase, _, scenario, metric), row in index.items()
                 if phase == "overhead" and scenario == "active-animation"}
    if cpu := animation.get("cpu_percent_one_logical_cpu"):
        columns = [("Window (s)", "elapsed_seconds"), ("CPU (s)", "cpu_seconds"),
                   ("Presented", "workload/presented"), ("Discarded", "workload/discarded"),
                   ("CPU (ms/presented frame)", "cpu_ms_per_presented_frame")]
        available = [(label, animation[key]) for label, key in columns if key in animation]
        text = _describe(cpu, names, repeated)
        tables = []
        if available:
            text += " A longer run or fewer presented frames can lower the CPU percentage."
            headings = ["Block medians" if repeated else "Single pass", *(label for label, _ in available)]
            values = [(name, *(_observations(row, names)[i][1] for _, row in available))
                      for i, name in enumerate(names)]
            tables.append((headings, values))
        findings.append(("Account CPU use during animation", text, *tables))
    return findings


def suite_findings(data, curves=(), edges=()):
    """Keep single-target observations separate from eligible comparisons."""
    plan = data["plan"]
    if (data["stage"] != "done" or not data["selection_complete"] or not data["execution_complete"]
            or plan.get("vela_sync_test") or not data["consistent_load_device"]):
        return []
    comparison = data["desktop_comparison"]
    if data["performance_comparison_available"]:
        names = [comparison[side].capitalize() for side in ("left", "right")]
        rows = desktop_differences(data)
    else:
        names = [target.capitalize() for target in plan["execution"]["targets"]]
        if len(names) != 1:
            return []
        rows = [r for r in measured_series(data) if r["independent_blocks"] == data["planned_repetitions"]]
    return _highlights(rows, names, data["replicated_selection"], edges=edges,
                       slow=_slow_inputs(curves, names, data["planned_repetitions"]))


def comparison_findings(outcome, replicated):
    """Use only the rows admitted by the per-target archive comparison."""
    if not outcome["compatible"]:
        return []
    return _highlights(outcome["metrics"], ["the first archive", "the second archive"], replicated)


# Properties of the tools, the generated load and the checked canvas. Pixel
# counts repeat the fractions, which stay comparable when a canvas changes.
# Capture gaps describe sampling. Repeated positions describe observed motion.
_BOOKKEEPING = (
    "buffer_size/", "canvas_pixels", "capture_count", "checked_pixels", "collector_", "contention/", "different_pixels",
    "distance_pixels", "elapsed_seconds", "excluded_corner_side_pixels", "expected_physical_scale/", "gpu_duration_ms/",
    "idle_control_", "injection_interval_ms/", "input/", "inventory_process_identities", "matching_coordinate_extent_pixels/",
    "maximum_capture_gap_ms", "maximum_inventory_span_ms", "offscreen_pixels",
    "producer/", "samples", "sampling_rate_hz", "vanished_during_inventory",
    "work_end_to_cpu_sample_ms", "worker_end_to_inventory_ms", "workload/", "workload_samples_during_run")


def _separated(row):
    span = row["right_minus_left_range"]
    return span is not None and not span[0] <= 0 <= span[1]


def _outcome(row):
    from .series import idle_total
    metric = row["metric"].removeprefix("loaded_minus_control/")
    if row["phase"] == "overhead" and row["scenario"] == "active-animation":
        if metric in ("elapsed_seconds", "workload/presented", "workload/discarded"):
            return True
    if metric in ("motion/presented", "motion/submitted"):
        return False
    return not idle_total(row) and not metric.startswith(_BOOKKEEPING)


def release_changes(metrics):
    """Group every separated outcome by metric. Return groups, tested and bookkeeping counts."""
    outcomes = [r for r in metrics if r["right_minus_left_range"] is not None and _outcome(r)]
    tested, groups = {}, {}
    for row in outcomes:
        key = row["phase"], row["track"], row["metric"]
        tested[key] = tested.get(key, 0) + 1
        if _separated(row):
            groups.setdefault(key, []).append(row)
    changes = []
    # A metric that separates in most of its cases is the least likely to do so by chance.
    for key in sorted(groups, key=lambda key: (-len(groups[key]) / tested[key], MEASUREMENTS.index(key[0]), key[1:])):
        relative = all(r["relative_percent"] is not None for r in groups[key])
        # Rank by the smallest change over all pairings of blocks, as a share where every row has one.
        rows = sorted(groups[key], reverse=True, key=lambda r: min(map(abs, r["right_minus_left_range"])) /
                      (r["left"] if relative else 1))
        higher = sum(r["right_minus_left_range"][0] > 0 for r in rows)
        changes.append({"phase": key[0], "metric": key[2], "tested": tested[key], "higher": higher,
                        "lower": len(rows) - higher, "rows": rows})
    return changes, len(outcomes), sum(map(_separated, metrics)) - sum(len(c["rows"]) for c in changes)
