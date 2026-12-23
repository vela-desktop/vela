# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""English observations drawn from complete, audited suite statistics."""

_INPUT = "injection_to_presentation_ms/p95"
_SCENARIOS = {"neutral": "No load", "implicit": "Implicit sync", "explicit": "Explicit sync",
              "cpu": "CPU contention", "gpu": "GPU contention"}


def _number(value):
    if 0 < abs(value) < .01:
        return f"{value:.2g}"
    return f"{value:,.2f}".rstrip("0").rstrip(".")


def _display(value, unit):
    if isinstance(value, list):
        return f"{_number(value[0])} to {_number(value[1])} {unit}"
    if unit == "fraction":
        return _number(100 * value) + "%"
    if unit == "% of one CPU":
        return _number(value) + "% of one logical CPU"
    return f"{_number(value)} {unit}"


def _observations(row, names):
    if len(names) == 1:
        return [(names[0], row["median"], row["range"])]
    return [(names[0], row["left"], row["left_range"]), (names[1], row["right"], row["right_range"])]


def _describe(row, names, repeated):
    values = [f"{_display(value, row['unit'])} for {name}" for name, value, _ in _observations(row, names)]
    if not repeated:
        return "A single pass measured " + " and ".join(values) + ". Repeatability is unknown."
    text = "The median across blocks was " + " and ".join(values) + "."
    if len(names) == 1:
        return text
    # A separation of medians alone cannot establish consistent ordering.
    low, high = row["right_minus_left_range"]
    if low <= 0 <= high:
        return text + " The observed ranges overlap, so the order is inconclusive."
    direction = "lower" if high < 0 else "higher"
    relative = row["relative_percent"]
    if relative is not None and abs(relative) >= .1:
        return text + f" The median for {names[1]} was {abs(relative):.1f}% {direction}."
    return text + f" {names[1].capitalize()} had {direction} values across all observed blocks."


def _highlights(rows, names, repeated):
    findings = []
    index = {(r["phase"], r["track"], r["scenario"], r["metric"]): r for r in rows}

    def peak(row):
        return max(span[1] for _, _, span in _observations(row, names))

    def feature(phase, track, scenario, metric, title):
        if row := index.get((phase, track, scenario, metric)):
            findings.append((title, _describe(row, names, repeated)))

    feature("responsiveness", "client", "neutral", _INPUT, "Input to presentation · p95 without load")

    # Keep isolated stalls visible even when the median gap rate is zero.
    gaps = [r for r in rows if r["track"] == "client" and r["metric"] == "motion/gap_fraction"
            and r["scenario"] in _SCENARIOS]
    if gaps:
        row = max(gaps, key=peak)
        parts = [f"{_display(span[1], 'fraction')} for {name}" for name, _, span in _observations(row, names)]
        label = "The highest share per block" if repeated else "The single-pass share"
        text = f"{label} of intervals over 1.5 refresh periods was " + " and ".join(parts) + "."
        drops = index.get((row["phase"], "client", row["scenario"], "motion/discarded"))
        if drops and peak(drops):
            counts = [f"{_number(span[1])} for {name}" for name, _, span in _observations(drops, names)]
            text += " Discarded submissions per block peaked at " + " and ".join(counts) + "."
        findings.append((f"Long frame intervals · {_SCENARIOS[row['scenario']]}", text))

    # Select a sustained increase using the smallest lower bound, never
    # the difference between medians of separate load and control series.
    effects = [(span[0], name, r["scenario"], value) for r in rows
               if r["track"] == "client" and r["metric"] == "loaded_minus_control/" + _INPUT
               and r["scenario"] in _SCENARIOS
               for name, value, span in _observations(r, names) if span[0] > 0]
    if effects:
        _, name, scenario, value = max(effects, key=lambda effect: effect[0])
        effect = _display(value, "ms")
        text = (f"Input p95 exceeded its matched control in every block. The median increase was {effect}."
                if repeated else f"Input p95 exceeded its matched control by {effect} in this single pass.")
        findings.append((f"{_SCENARIOS[scenario]} · {name}", text))

    # Compare shares of the checked area, since the canvases may differ.
    for metric, title in (("offscreen_fraction", "Content outside the display"),
                          ("different_pixel_fraction", "Visible pixels differing from the reference")):
        candidates = [r for r in rows if r["phase"] == "scaling" and r["metric"] == metric]
        row = max(candidates, key=peak, default=None)
        if row and peak(row) > 0:
            parts = [f"{_display(span[1], 'fraction')} for {name}" for name, _, span in _observations(row, names)]
            label = "The largest share in a block" if repeated else "The single-pass share"
            findings.append((f"{title} · {row['scenario']}", label + " was " + " and ".join(parts) + "."))
            break
    feature("overhead", "platform", "idle", "session_pss_mib_median", "Session memory at idle · PSS")
    feature("overhead", "platform", "active-animation", "cpu_percent_one_logical_cpu",
            "Account CPU use during animation")
    return findings


def suite_findings(data):
    """Keep single-target observations separate from eligible comparisons."""
    plan = data["plan"]
    if (data["stage"] != "done" or not data["selection_complete"] or not data["execution_complete"]
            or plan.get("vela_sync_test") or not data["consistent_load_device"]):
        return []
    comparison = data["desktop_comparison"]
    if data["performance_comparison_available"]:
        names = [comparison[side].capitalize() for side in ("left", "right")]
        rows = comparison["differences"]
    else:
        names = [target.capitalize() for target in plan["execution"]["targets"]]
        if len(names) != 1:
            return []
        rows = [r for r in data["series"] if r["independent_blocks"] == data["planned_repetitions"]]
    return _highlights(rows, names, data["replicated_selection"])


def comparison_findings(outcome, replicated):
    """Use only the rows admitted by the per-target archive comparison."""
    if not outcome["compatible"]:
        return []
    return _highlights(outcome["metrics"], ["the first archive", "the second archive"], replicated)
