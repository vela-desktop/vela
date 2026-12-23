# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""English observations drawn from complete, audited suite statistics."""

import math

from .report import frame_rates
from .series import contrasts

_INPUT = "injection_to_presentation_ms/p95"
_EFFECT = "loaded_minus_control/" + _INPUT
SCENARIOS = {"neutral": "No load", "implicit": "Implicit sync", "explicit": "Explicit sync",
             "cpu": "CPU contention", "gpu": "GPU contention"}


def _number(value):
    if 0 < abs(value) < .01:
        return f"{value:.2g}"
    return f"{value:,.2f}".rstrip("0").rstrip(".")


def _display(value, unit):
    if isinstance(value, list):
        low, high = map(_number, value)
        return f"{low} {unit}" if low == high else f"{low} to {high} {unit}"
    if unit == "fraction":
        return _number(100 * value) + "%"
    if unit == "% of one CPU":
        return _number(value) + "% of one logical CPU"
    return f"{_number(value)} {unit}"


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


def _describe(row, names, repeated):
    values = [f"{_display(value, row['unit'])} for {name}" for name, value, _ in _observations(row, names)]
    if not repeated:
        return "A single pass measured " + " and ".join(values) + ". Repeatability is unknown."
    text = "The median across blocks was " + " and ".join(values) + "."
    return text if len(names) == 1 else text + _order(row, names)


def _load_effect(effect, control, loaded, names, repeated):
    """Report every side. An effect on one side alone can look like a new regression."""
    text = []
    for (name, change, span), (_, before, _), (_, after, _) in zip(
            *(_observations(row, names) for row in (effect, control, loaded)), strict=True):
        trend = ("Single-pass change" if not repeated else "Higher in every block, median change" if span[0] > 0
                 else "Lower in every block, median change" if span[1] < 0
                 else "No consistent direction across blocks, median change")
        text.append(f"{_sentence(name)} had an input p95 of {_display(before, 'ms')} in the control and "
                    f"{_display(after, 'ms')} under load. {trend} {_display(change, 'ms')}.")
    order = _order(loaded, names, " under load") if repeated and len(names) > 1 else ""
    return " ".join(text) + order


def _highlights(rows, names, repeated):
    findings = []
    index = {(r["phase"], r["track"], r["scenario"], r["metric"]): r for r in rows}

    def peak(row):
        return max(span[1] for _, _, span in _observations(row, names))

    def feature(phase, track, scenario, metric, title):
        if row := index.get((phase, track, scenario, metric)):
            findings.append((title, _describe(row, names, repeated)))

    feature("responsiveness", "client", "neutral", _INPUT, "Input to presentation · p95 without load")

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
        if effect and control and loaded:
            rise = max(span[0] for _, _, span in _observations(effect, names))
            if rise > 0:
                effects.append((rise, scenario, (effect, control, loaded)))
    if effects:
        _, scenario, series = max(effects, key=lambda item: item[0])
        findings.append((f"Input under load · {SCENARIOS[scenario]}", _load_effect(*series, names, repeated)))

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
    rates = frame_rates(data)
    if data["performance_comparison_available"]:
        names = [comparison[side].capitalize() for side in ("left", "right")]
        rows = comparison["differences"] + contrasts(
            rates, rates, comparison["left"], comparison["right"], data["planned_repetitions"])[0]
    else:
        names = [target.capitalize() for target in plan["execution"]["targets"]]
        if len(names) != 1:
            return []
        rows = [r for r in data["series"] + rates if r["independent_blocks"] == data["planned_repetitions"]]
    return _highlights(rows, names, data["replicated_selection"])


def comparison_findings(outcome, replicated):
    """Use only the rows admitted by the per-target archive comparison."""
    if not outcome["compatible"]:
        return []
    return _highlights(outcome["metrics"], ["the first archive", "the second archive"], replicated)
