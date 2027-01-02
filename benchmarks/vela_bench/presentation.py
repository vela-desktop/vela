# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Script-free P5 reports and an offline, interactive companion."""

from collections import Counter
import base64
import hashlib
import json
from pathlib import Path
from urllib.parse import quote

from . import BenchError, explorer, findings, visuals
from .archive import atomic_text
from .model import MEASUREMENTS
from .discovery import runtime_inventory
from .report_data import pixel_edges, report_context
from .report_style import STYLE, _comparison_numbers, _e, _number, _table
from .report import (CARDS, LATENCY, OVERVIEW, SCENARIOS, case_gaps, desktop_differences, measured_series, overview_key,
                     reported_gaps)
from .suite import APPLICATION_MISMATCH, actions, application_identities, consistent_application, scenarios


def _json(data):
    return "<pre>" + _e(json.dumps(data, sort_keys=True, indent=2, ensure_ascii=False)) + "</pre>"


def _start(title, *, label="Desktop benchmarks", status="", css="", script="", highlight=""):
    policy = "default-src 'none'; base-uri 'none'; form-action 'none'; style-src 'unsafe-inline'"
    if script:
        digest = base64.b64encode(hashlib.sha256(script.encode()).digest()).decode()
        policy += f"; script-src 'sha256-{digest}'"
    return f"""<!doctype html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="{policy}">
<title>{_e(title)} · Vela benchmarks</title>
<style>{STYLE}{css}</style></head><body id="top">
<div class="brand"><a href="#top"><svg aria-hidden="true" viewBox="0 0 42 39">
<path d="M4 31 Q18 18 26 1 L22 31Z" fill="#00745e"/><path d="M26 31L29 10Q32 24 40 31Z" fill="#49b196"/>
<path d="M1 34H40L33 38H8Z" fill="#162f35"/></svg>Vela benchmarks</a><span>{_e(status)}</span></div>
<header><div class="hero"><div><div class="eyebrow">{_e(label)}</div><h1>{_e(title)}</h1></div>{highlight}</div>"""


_END = '<footer><a href="#top">Back to top ↑</a></footer></body></html>\n'


def _version(name, identity):
    revision = identity.get("binary_source_revision")
    artifact = identity.get("artifact") or {}
    version = artifact.get("version")
    parts = [name.capitalize()]
    if artifact.get("status") == "ambiguous-package" or isinstance(version, list):
        parts.append("ambiguous package inventory")
    elif version:
        parts.append(f"{artifact.get('package') or 'package'} {version}")
        if artifact.get("status") not in ("matched", "package-only"):
            parts.append(artifact.get("status") or "unverified")
    if isinstance(revision, str) and revision:
        parts.append(revision[:10])
    if artifact.get("dirty"):
        parts.append("modified build")
    return " · ".join(parts)


def _environment(data):
    context = data["plan"]["context"]
    env = context.get("environment") or {}
    mode = (data.get("resolved_conditions") or {}).get("mode")
    display = None
    if isinstance(mode, dict) and all(mode.get(k) for k in ("width", "height", "refresh_mhz")):
        display = f'{mode["width"]} × {mode["height"]} at {_number(mode["refresh_mhz"]/1000)} Hz'
    adapters = [f'{card.get("driver") or "GPU"} {card.get("vendor") or "?"}:{card.get("device") or "?"}'
                for card in env.get("gpu") or []]
    hardware = [display, (env.get("cpu") or {}).get("model"), *adapters, (env.get("os") or {}).get("PRETTY_NAME"),
                env.get("kernel")]
    software = [_version(name, info) for name, info in context["targets"].items()]
    return ('<div class="meta">' + " · ".join(_e(field) for field in hardware if field) +
            '<br>' + " &nbsp; / &nbsp; ".join(map(_e, software)) + "</div>")


def _headline(data):
    """Count long intervals in every measured animation, never in one chosen load."""
    targets = data["plan"]["execution"]["targets"]
    if len(targets) > 1 and not data["performance_comparison_available"]:
        return ""
    phases = [phase for phase in ("motion", "slow-apps") if data["families"][phase] == "complete"]
    cases = [(phase, name) for phase in phases for name in scenarios(phase, "client")]
    rows = {(r["target"], r["phase"], r["scenario"], r["metric"]): r for r in measured_series(data)
            if r["track"] == "client" and r["independent_blocks"] == data["planned_repetitions"]}

    def intervals(series, field, *, controls=False):
        return sum(b[field] for r in series if not controls or r["scenario"].endswith("-control") for b in r["blocks"])

    lines = []
    for target in targets:
        shares, counts, rates = ([rows.get((target, *case, "motion/" + metric)) for case in cases] for metric in
                                 ("gap_fraction", "gaps_over_1_5_refresh_periods", "effective_fps"))
        if not cases or not all(shares + counts):
            return ""
        total, gaps = intervals(shares, "samples"), intervals(counts, "value")
        lines.append(f'<div class="row">{_e(target.capitalize())}<span><b>{gaps:,}</b> / {total:,}</span></div>')
        if "slow-apps" in phases:
            lines.append(f'<div class="small">B3 controls alone · {intervals(counts, "value", controls=True):,} / '
                         f'{intervals(shares, "samples", controls=True):,}</div>')
        delivered = [rows[(target, *case, "motion/presented")] for case in cases]
        submitted = [rows[(target, *case, "motion/submitted")] for case in cases]
        lines.append(f'<div class="small">Presented {intervals(delivered, "value"):,} / '
                     f'{intervals(submitted, "value"):,} submissions</div>')
        if not all(rates):
            lines.append('<div class="small">Overall fps withheld · missing rate or fewer than 100 intervals</div>')
        if all(rates):
            slowest = min(rates, key=lambda r: r["range"][0])
            name = slowest["scenario"]
            label = SCENARIOS[name.removesuffix("-control")] + (" control" if name.endswith("-control") else "")
            lines.append(f'<div class="small">Slowest block {_number(round(slowest["range"][0], 2))} fps · '
                         f'{_e(label)}</div>')
        durations = [rows.get((target, *case, "motion/observation_seconds")) for case in cases]
        if all(durations):
            lines.append(f'<div class="small">Observed {_number(intervals(durations, "value"))} s in total</div>')
    scope = ", ".join("no load" if phase == "motion" else "four loads and their controls" for phase in phases)
    return ('<aside>Long frame intervals · ' + scope + "".join(lines) +
            '<p>Over 1.5 refresh periods across all blocks</p></aside>')


def _finding_table(headings, rows):
    names, *columns = zip(*rows, strict=True)
    cells = [_comparison_numbers(*column) for column in columns]
    return _table(headings, zip(names, *cells, strict=True))


def _findings(items, *, repetitions=1):
    if not items:
        return ""
    note = ""
    if repetitions > 1:
        chance = _number(round(100 * findings.separation_by_chance(repetitions), 1))
        note = (f'<p class="small">With {repetitions} blocks per side, two equivalent series can still separate '
                f'completely by chance up to {chance}% of the time. This assumes exchangeable blocks and applies '
                'to one metric at a time. Repeat the campaign before relying on a small difference.</p>')
    return '<h2>Key findings</h2><div class="findings">' + "".join(
        f'<article class="finding"><h3>{_e(title)}</h3><p>{_e(text)}</p>' + "".join(
            _finding_table(headings, rows) for headings, rows in tables)
        + "</article>" for title, text, *tables in items) + "</div>" + note


def _details(summary, body):
    return "<details><summary>" + _e(summary) + "</summary>" + body + "</details>"


def _activity(blocks, *, private=False):
    from . import activity
    rows = []
    for name, result in blocks:
        if "system_activity" not in result:
            continue
        samples = result["system_activity"]["samples"]
        previous = None
        for stage in activity.SESSION if private else activity.PHYSICAL:
            sample = samples[stage]
            use, steal = activity.usage(previous, sample) if previous is not None else (None, None)
            zones = []
            for zone in sample["thermal_zones"]:
                temp = zone["millidegrees_c"]
                label = zone["type"] or "unknown"
                value = _number(temp / 1000) if temp is not None else "unavailable"
                zones.append(f"{zone['zone']} ({label}) {value}")
            if sample["omitted_zones"]:
                zones.append(f"{sample['omitted_zones']} more zones omitted")
            rows.append((name, stage, _number((sample["end_ns"] - sample["begin_ns"]) / 1e6),
                         _number(sample["load_1m"]), _number(sample["cpu_some_avg10_pct"]),
                         _number(use), _number(steal), ", ".join(zones) or "No thermal zones available"))
            previous = sample
    if not rows:
        return ""
    scope = ("Samples bracket each full private session, including startup and teardown. "
             if private else "Samples separate startup, observation and calibration from the workload. ")
    note = ("<p>" + scope + "CPU execution and stolen time use differences from the previous row of the same block "
            "across all logical CPUs. These include other work on the same system. Load and CPU pressure average "
            "recent history and may include the preceding block. Sensor labels identify kernel thermal zones. "
            "A dash indicates missing or inapplicable data. These readings are context only.</p>")
    return _details("System activity and thermal conditions by block", note + _table(
        ("Block", "Stage", "Read time (ms)", "Load (1 min)", "CPU pressure (10 s, %)",
         "System CPU (%)", "Stolen (%)", "Thermal zones (°C)"), rows))


def _delta_table(rows):
    return _table(("Family", "Track", "Scenario", "Metric", "Unit", "Left", "Right", "Right − left", "Change (%)",
                   "Left range", "Right range", "Difference range", "Blocks each"),
                  ((r["phase"], r["track"], r["scenario"], r["metric"], r["unit"], *_comparison_numbers(r["left"], r["right"]),
                    _number(r["right_minus_left"]), _number(r["relative_percent"]),
                    *(_comparison_numbers(r["left_range"], r["right_range"]) if r["repetitions"] > 1 else ("—", "—")),
                    _number(r["right_minus_left_range"]), r["repetitions"]) for r in rows))


def _statistics_table(rows):
    def samples(block):
        count = block.get("samples")
        if count is None:
            return "—"
        control = block.get("control_samples")
        return str(count) if control is None else f"{count}/{control}"

    return _table(("Target", "Track", "Scenario", "Metric", "Unit", "Median", "Range", "Blocks", "Values by repetition",
                   "Samples by repetition (load/control for pairs)"),
                  ((r["target"], r["track"], r["scenario"], r["metric"], r["unit"], _number(r["median"]),
                    _number(r["range"] if r["independent_blocks"] > 1 else None), r["independent_blocks"],
                    " · ".join(f"r{b['repetition']} {_number(b['value'])}" for b in r["blocks"]),
                    " · ".join(samples(b) for b in r["blocks"])) for r in rows))


def _metric_gaps(gaps):
    if not gaps:
        return ""
    gaps = reported_gaps(gaps)
    return _details(f"{len(gaps)} unavailable statistics",
                    _table(("Target", "Phase", "Track", "Scenario", "Repetition", "Metric", "Status",
                            "Samples", "Control n", "Reason"),
                           ((r["target"], r["phase"], r["track"], r["scenario"], r["repetition"], r["metric"],
                             r["status"], _number(r.get("samples")), _number(r.get("control_samples")), r["reason"])
                            for r in gaps)))


def _case_gaps(gaps):
    if not gaps:
        return ""
    return _details(f"{len(gaps)} coverage gaps by block and scenario",
                    _table(("Block", "Case", "Scope", "Status", "Reason"),
                           ((r["block"], r["case"], r["scope"], r["status"], r["reason"]) for r in gaps)))


def _comparison_coverage(coverage):
    rows = []
    gaps = []
    for side, data in coverage.items():
        families = " · ".join(f"{key} {value}" for key, value in data["families"].items())
        rows.append((side.capitalize(), data["stage"], data["planned_repetitions"] or "—", data["execution_complete"],
                     data["selection_complete"], data["full_suite_complete"], data["runtime_packages_observed"],
                     data["qualification"] or "—", families or "—"))
        if data["other_primary_gaps"]:
            gaps.append(f"<h3>{_e(side.capitalize())} archive · missing required cases on other targets</h3>")
            gaps.append(_case_gaps(data["other_primary_gaps"]))
        optional, missing = data.get("other_optional_gaps", []), data.get("other_metric_gaps", [])
        if optional or missing:
            gaps.append(f"<h3>{_e(side.capitalize())} archive · optional cases and statistics missing on other targets</h3>")
            gaps.extend((_case_gaps(optional), _metric_gaps(missing)))
    table = _table(("Archive", "Stage", "Planned repetitions", "Execution complete", "Selection complete",
                    "Full suite complete", "Packages observed", "Qualification", "Family coverage"), rows)
    return _details("Coverage and execution by archive", table) + "".join(gaps)


def _release_changes(metrics):
    """List what separated, next to how much could separate without any change."""
    changes, tested, bookkeeping = findings.release_changes(metrics)
    if not tested:
        return ""
    repetitions = metrics[0]["repetitions"]
    chance = findings.separation_by_chance(repetitions)
    separated = sum(len(c["rows"]) for c in changes)
    note = (f"{separated} of {tested:,} outcomes have ranges that do not overlap. If the blocks are exchangeable, "
            f"two equivalent releases could still produce up to {_number(chance * tested)} on average "
            f"with {repetitions} blocks per side.")
    if bookkeeping:
        note += (f" {bookkeeping} more separated values only describe the instruments, the generated load or the "
                 "checked canvas. These appear under all matched measurements.")
    if not changes:
        return "<h3>What changed</h3><p>" + _e(note) + "</p>"

    def direction(change):
        return " · ".join(f"{change[side]} {side}" for side in ("higher", "lower") if change[side])

    rows = []
    for change in changes:
        top = change["rows"][0]
        rows.append((change["phase"], change["metric"], f'{len(change["rows"])} of {change["tested"]}', direction(change),
                     top["scenario"], *_comparison_numbers(top["left"], top["right"]),
                     _number(top["right_minus_left"]), top["unit"]))
    full = [r for change in changes for r in change["rows"]]
    return ("<h3>What changed</h3><p>" + _e(note) + '</p><div class="full">' + _table(
        ("Family", "Metric", "Separated cases", "Second vs first", "Clearest case", "First", "Second", "Second − first", "Unit"), rows)
        + "</div>" + _details(f"All {separated} separated outcomes", _delta_table(full)))


def _condition_changes(changes):
    return _table(("What differs", "First → second"), ((c["condition"], c["change"]) for c in changes)) if changes else ""


def _release_summary(outcome):
    if not outcome["compatible"]:
        snapshots = outcome.get("observations")
        if not snapshots or not any(snapshots.values()):
            return ""
        cards = []
        for side in ("left", "right"):
            rows = [(OVERVIEW[overview_key(r)], _number(r["median"]), r["unit"],
                     " / ".join(_number(b["value"]) for b in r["blocks"]))
                    for r in snapshots[side]]
            cards.append(f'<div class="card"><h3>{side.capitalize()} archive</h3>' +
                         (_table(("Observation", "Median", "Unit", "Per block"), rows) if rows
                          else "<p>No complete overview series.</p>") + "</div>")
        return ('<p>Independent observations only. Conditions changed between these archives. '
                'These values cannot establish a gain or a regression.</p><div class="grid full">' +
                "".join(cards) + "</div>")
    index = {overview_key(r): r for r in outcome["metrics"]}
    rows, times = [], {}
    for key, title in OVERVIEW.items():
        if r := index.get(key):
            span = r["right_minus_left_range"]
            direction = ("One pass" if span is None else "Lower" if span[1] < 0 else
                         "Higher" if span[0] > 0 else "Ranges overlap")
            rows.append((title, r["unit"], *_comparison_numbers(r["left"], r["right"]),
                         _number(r["right_minus_left"]), _number(r["relative_percent"]), direction))
            if key in LATENCY:
                times[key] = r
    if not rows:
        return ""
    return (visuals.release_latency(times) + '<h3>Selected measurements</h3><div class="full">' + _table(
        ("Metric", "Unit", "First", "Second", "Second − first", "Change (%)", "Second vs first"), rows) + "</div>")


def comparison_html(result):
    chunks = [_start("Archive comparison", label="Installed releases", status="First → second", css=visuals.CSS),
              f'<p class="run">{_e(result["left"])} → {_e(result["right"])}</p></header>',
              '<p class="' + ("ok" if result["performance_comparison_available"] else "warn") + '">' +
              _e(result["reason"]) + "</p>", _condition_changes(result.get("condition_changes"))]
    for target, outcome in result.get("targets", {}).items():
        chunks.append("<h2>" + _e(target.capitalize()) + "</h2><p>" +
                      " → ".join(_e(_version(target, outcome[side])) for side in ("left", "right")) + "</p>")
        extra = [r for r in outcome["reasons"] if r not in result["reason"]]
        if extra:
            chunks.append('<p class="warn">' + _e(". ".join(extra)) + "</p>")
        chunks.append(_findings(findings.comparison_findings(outcome, result["replicated"]),
                                repetitions=max((r["repetitions"] for r in outcome["metrics"]), default=1)))
        if any(row["phase"] == "overhead" and row["scenario"] == "idle" for row in outcome["metrics"]):
            chunks.append("<p>Idle windows vary in length. Comparisons use CPU percentage and mean power. "
                          "Each archive retains the window totals.</p>")
        chunks.append(_release_changes(outcome["metrics"]))
        chunks.append(_release_summary(outcome))
        chunks.append(_details("Installed artifact identity on each side",
                               _json({key: outcome[key] for key in ("left", "right")})))
        if outcome["metrics"]:
            chunks.append(_details("All matched measurements", _delta_table(outcome["metrics"])))
        if outcome["omitted"]:
            chunks.append(_details("Unmatched or incomplete metric series", _json(outcome["omitted"])))
        for side in ("left", "right"):
            gaps = outcome["metric_gaps"][side]
            cases = outcome["case_gaps"][side]
            if gaps or cases:
                chunks += ["<h3>" + side.capitalize() + " archive</h3>", _case_gaps(cases), _metric_gaps(gaps)]
    if result.get("coverage"):
        chunks.append(_comparison_coverage(result["coverage"]))
    chunks += ['<h2>Methodology</h2>', _details("Recorded differences", _json(result["differences"])),
               "<p>Effective frame rate divides the interval count by the time between the first and last measured "
               "presentations in each block. Interval differences use opposing endpoints. With repeated evidence, the difference range "
               "shows all extremes compatible with the observed block ranges. It is descriptive and has no "
               "confidence level. Relative changes are omitted for intervals, "
               "counts, fractions, signed effects and baselines below 0.1 in the displayed unit.</p>", _END]
    return "".join(chunks)


def _charts(series, *, repetitions=None):
    panels = []
    # Private lab reports use the same cards but have no family sections.
    # Keep their original statistics and per-row repetition counts visible.
    cards = CARDS.copy()
    if repetitions is None:
        cards.update({
            ("motion", "client", "neutral", "motion/gaps_over_1_5_refresh_periods"): "Intervals over 1.5 refresh periods",
            ("slow-apps", "client", "explicit", "injection_to_presentation_ms/p95"): "Explicit sync · input p95 bounds",
            ("slow-apps", "client", "implicit", "injection_to_presentation_ms/p95"): "Implicit sync · input p95 bounds",
            ("overhead", "platform", "idle", "cpu_percent_one_logical_cpu"): "Idle CPU",
        })
    for key, title in cards.items():
        rows = [r for r in series if overview_key(r) == key]
        if not rows or (repetitions is not None and any(r["independent_blocks"] != repetitions for r in rows)):
            continue
        maximum = max(r["range"][1] for r in rows) or 1
        panel = '<section class="chart"><b>' + _e(title) + " (" + _e(rows[0]["unit"]) + ")</b>"
        labels = _comparison_numbers(*(row["median"] for row in rows))
        for row, label in zip(rows, labels, strict=True):
            name, value = _e(row["target"].capitalize()), row["median"]
            if repetitions is None:
                name += f' ({row["independent_blocks"]} blocks)'
            color = {"vela": "vt", "plasma": "pt"}.get(row["target"], "")
            # A single scalar bar would hide one endpoint of a latency bound.
            bar = (f'<meter aria-label="{name}" min="0" max="{maximum}" value="{value}"></meter>'
                   if len(rows) > 1 and not row["interval"] else "")
            panel += f'<div class="{color}"><span>{name}</span>{bar}<strong>{label}</strong></div>'
        panels.append(panel + "</section>")
    return '<div class="charts">' + "".join(panels) + "</div>" if panels else ""


def _evidence_link(block, image, label):
    if not image or Path(image).name != image or not image.endswith(".png"):
        raise BenchError("Invalid image reference")
    return f'<a href="./{quote(block, safe="")}/{quote(image, safe="")}">{_e(label)}</a>'


def _evidence(block):
    identifier = block["id"]
    result = block.get("audit", {})
    links = []
    if "desktop_observation" in result:
        for action in actions(result["desktop_observation"]):
            frames = action["captures"]
            links.append(_e(action["id"]) + " · " + " · ".join(
                _evidence_link(identifier, frame["image_file"], name)
                for frame, name in ((frames[0], "before"), (frames[-1], "after"))))
    for label, item in result.get("measurements", {}).get("scenarios", {}).items():
        if "image_file" in item:
            link = _evidence_link(identifier, item["image_file"], label)
            if "crop_file" in item:
                link += " · " + _evidence_link(identifier, item["crop_file"], "unscaled crop")
            links.append(link)
    return _details(identifier + " · original captures", "<br>".join(links)) if links else ""


def render_suite(directory, data):
    plan = data["plan"]
    complete = data["selection_complete"]
    common_app = consistent_application(application_identities(plan, data["blocks"]))
    coverage = runtime_inventory(plan["context"].get("environment") or {})
    inventory = data.get("runtime_packages_observed", True) and coverage == "observed"
    ready = (complete and data["execution_complete"] and inventory and common_app and data["stage"] == "done"
             and not plan.get("vela_sync_test") and data["consistent_load_device"])
    timing, traces, curves = report_context(directory, data)
    accepted = sum(b["status"] == "complete" for b in data["blocks"])
    status = f'{accepted} of {len(data["blocks"])} blocks complete'
    names = [name.capitalize() for name in plan["execution"]["targets"]]
    title = " and ".join(names)
    repeats = data["planned_repetitions"]
    run = (f'<p>{_e(plan["execution"]["mode"].capitalize())} · {repeats} repetition{"" if repeats == 1 else "s"} '
           f'per desktop · Seed&nbsp;{_e(plan.get("seed", "—"))}</p><p>{_e(timing)}</p>')
    links = []
    if ready:
        labels = ("Input", "Motion", "Load", "Scaling", "Resources")
        links = [f'<a href="#b{i}">B{i} · {label}</a>' for i, (phase, label) in enumerate(zip(MEASUREMENTS, labels), 1)
                 if data["families"][phase] == "complete"]
    chunks = [_start(title, label="Desktop benchmark report", status=status, css=visuals.CSS,
                     highlight=_headline(data) if ready else ""),
              run, _environment(data), "</header><nav>", *links,
              '<a href="#coverage">Coverage</a><a href="#results">Measurements</a>'
              '<a href="#audit">Methodology</a><a class="action" href="./explorer.html">Explore data →</a></nav>']
    if order := data.get("execution_order"):
        if order != [block["id"] for block in data["blocks"]]:
            chunks.append('<p class="warn">Accepted blocks ran out of the planned order. '
                          'Check for thermal drift and retry effects before interpreting differences.</p>')
        chunks.append(_details("Actual order of accepted blocks", "<ol>" +
                               "".join(f"<li>{_e(item)}</li>" for item in order) + "</ol>"))
    if not ready or not data["full_suite_complete"]:
        scope = "Selected subset" if ready else "Limited evidence"
        chunks.append(f'<p class="warn">{scope} · Stage {_e(data["stage"])} · '
                      f'Selection complete {_e(complete)} · Full suite complete {_e(data["full_suite_complete"])}</p>')
    if plan.get("vela_sync_test"):
        chunks.append('<p class="warn">Diagnostic Vela session with scanout and readiness waiting disabled. '
                      'Normal desktop comparisons are disabled.</p>')
    if not data["consistent_load_device"]:
        chunks.append('<p class="warn">Vulkan device, driver, queue or CPU placement changed. '
                      'Desktop comparisons are withheld.</p>')
    if not common_app:
        chunks.append(f'<p class="warn">{_e(APPLICATION_MISMATCH)}. Desktop comparisons are withheld.</p>')
    if coverage == "partial":
        chunks.append('<p class="warn">Partial runtime inventory. Qt, Wayland and graphics versions are required.</p>')
    elif not inventory:
        chunks.append('<p class="warn">Runtime package inventory was unavailable. '
                      'Desktop comparisons are withheld.</p>')
    if plan["fast"]:
        chunks.append('<p class="warn">Single-pass evidence. Repeatability cannot be inferred from this run.</p>')
    else:
        chunks.append('<p class="small">Values are medians across independent blocks. Brackets preserve timing bounds. '
                      'Frames and actions within a block do not count as repetitions.</p>')
    if ready:
        edges = pixel_edges(directory, data)
        chunks.extend((_findings(findings.suite_findings(data, curves, edges), repetitions=(
                           data["planned_repetitions"] if data["performance_comparison_available"] else 1)),
                       _charts(data["series"], repetitions=data["planned_repetitions"]),
                       visuals.sections(data, traces, curves, edges)))
    chunks += ['<h2 id="coverage">Family coverage</h2>',
               _table(("Family", "Coverage", "Accepted blocks", "Planned blocks"),
                      ((name, data["families"][name], sum(b["phase"] == name and b["status"] == "complete" for b in data["blocks"]),
                        sum(b["phase"] == name for b in data["blocks"])) for name in MEASUREMENTS)),
               "<p>Unsupported toolkit cases prevent complete scaling coverage. Optional GPU and energy counters "
               "may be unavailable. Missing readings are never zero-filled.</p>"]
    summary = []
    for b in data["blocks"]:
        states = data["case_status"][b["id"]]
        counts = Counter(states[name] for name in b["primary_cases"])
        summary.append((b["id"], b["status"], counts["valid"], len(b["primary_cases"]),
                        counts["unsupported"], b.get("error") or ""))
    chunks.append(_details("Block execution and valid cases", _table(
        ("Block", "Execution", "Valid cases", "Required cases", "Unsupported primary", "Error"), summary)))
    chunks += [_case_gaps(case_gaps(data)), _metric_gaps(data["metric_gaps"]), '<h2 id="results">Measurements</h2>',
               "<p>Input timing ends at software presentation feedback. Native UI observations include capture delay. "
               "Brackets preserve lower and upper bounds. Stable fingerprints only describe sampled images. "
               "Geometry and pixel differences do not score text quality. CPU is normalized to one logical core. "
               "PSS excludes shared system service costs. Energy sources remain separate. "
               "The p95 requires at least 100 observations per distribution. Warm-up actions are checks only.</p>"]
    series = measured_series(data)
    for name in MEASUREMENTS:
        rows = [r for r in series if r["phase"] == name]
        if not rows:
            continue
        chunks.append(_details(name + f" · {len(rows)} statistics", _statistics_table(rows)))
    comparison = data["desktop_comparison"]
    if ready and comparison["differences"]:
        chunks.append("<h2>Vela and Plasma</h2><p>Left is Plasma. Right is Vela. Differences are descriptive, "
                      "with no overall score or significance claim. Interval subtraction and the observed "
                      "difference range use opposing endpoints. Ranges have no confidence level.</p>")
        chunks.append(_details("Vela minus Plasma by scenario", _delta_table(desktop_differences(data))))
    if comparison["omitted"]:
        chunks.append(_details("Omitted comparisons", _json(comparison["omitted"])))
    chunks += ['<h2 id="audit">Methodology and audit trail</h2>', f'<p class="run">{_e(data["run_id"])}</p>',
               _table(("Stage", "Execution complete", "Selection complete", "Full suite complete", "Replicated selection"),
                      [(data["stage"], data["execution_complete"], complete, data["full_suite_complete"],
                        data["replicated_selection"])]),
               '<p>Observed ranges span the extremes of the accepted blocks. They have no confidence level. '
               'Timing bounds include measurement uncertainty. Missing observations are listed under coverage.</p>',
               '<p><a href="./summary.json">Summary JSON</a></p>']
    chunks.append(_activity((b["id"], b["audit"]) for b in data["blocks"] if b["status"] == "complete"))
    if data.get("qualification", {}).get("status") == "not-requested":
        chunks.append("<p>Independent A/A qualification was not requested for this campaign. "
                      "The table below lists the checks recorded for each accepted block.</p>")
        checks = ((b["id"], ", ".join(sorted(k for k, passed in b["audit"].get("checks", {}).items() if passed)))
                  for b in data["blocks"] if b["status"] == "complete")
        chunks.append(_details("Block acceptance checks", _table(("Block", "Passed checks"), checks)))
    chunks += [_details("Installed targets and runtime environment", _json(plan["context"])),
               _details("Display and power conditions", _json(data["resolved_conditions"])),
               _details("Vulkan devices, queues, synchronization and CPU placement", _json(data["load_devices"])),
               _details("Valid repetitions by case", _json(data["valid_repetitions"])),
               '<p><a href="./campaign-plan.json">Frozen measurement plan</a> · '
               '<a href="./campaign-events.jsonl">Event journal</a> · <a href="./manifest.json">Evidence digests</a></p>']
    for block in data["blocks"]:
        if block["status"] != "complete":
            continue
        chunks.append(_evidence(block))
        if block["phase"] == "overhead":
            samples = block["audit"]["measurements"]["scenarios"]
            chunks.append(_details(block["id"] + " · energy sources, sampling cost and exclusions",
                                   _json({name: s["resources"]["energy"] for name, s in samples.items()})))
    chunks.append(_END)

    body, script = explorer.render_explorer(data, traces, curves)
    companion = [_start("Data explorer", label=title, status=status, css=explorer.STYLE, script=script),
                 run, f'<p class="run">{_e(data["run_id"])}</p></header>',
                 '<nav><a href="./report.html">← Benchmark report</a></nav>', body]
    if script:
        companion.append(f"<script>{script}</script>")
    companion.append(_END)
    atomic_text(Path(directory) / "explorer.html", "".join(companion))
    atomic_text(Path(directory) / "report.html", "".join(chunks))
