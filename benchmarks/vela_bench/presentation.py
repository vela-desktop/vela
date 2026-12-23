# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Read-only, script-free P5 reports. Original captures stay in the archive."""

from collections import Counter
import html
import json
from pathlib import Path
from urllib.parse import quote

from . import BenchError
from .archive import atomic_text
from .model import MEASUREMENTS
from .report import case_gaps, reported_gaps
from .suite import APPLICATION_MISMATCH, actions, application_identities, consistent_application


def _e(value):
    return html.escape(str(value), quote=True)


def _number(value):
    if value is None:
        return "—"
    if isinstance(value, (tuple, list)):
        return "[" + ", ".join(_number(v) for v in value) + "]"
    if 0 < abs(value) < 0.001:
        return f"{value:.4g}"
    return f"{value:,.3f}".rstrip("0").rstrip(".")


def _json(data):
    return "<pre>" + _e(json.dumps(data, sort_keys=True, indent=2, ensure_ascii=False)) + "</pre>"


def _table(headings, rows):
    return ('<div class="scroll"><table><thead><tr>' +
            "".join(f'<th scope="col">{_e(label)}</th>' for label in headings) + "</tr></thead><tbody>" +
            "".join("<tr>" + "".join(f"<td>{_e(cell)}</td>" for cell in row) + "</tr>" for row in rows) +
            "</tbody></table></div>")


def _start(title):
    return f"""<!doctype html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src 'unsafe-inline'">
<title>{_e(title)}</title>
<style>
:root{{font:16px/1.5 system-ui,sans-serif;color:#142f3e;background:#f6f7f5}}
body{{margin:0 auto;padding:2rem max(1rem,3vw) 4rem;max-width:90rem}}
header{{padding:1.75rem;background:#13394b;color:#f6f9fa;border-radius:.65rem}}
header p{{color:#deecf1;margin:0}}h1{{line-height:1.15;margin:.25rem 0 1.2rem;font-size:clamp(1.7rem,4vw,2.7rem)}}
h2{{margin:2rem 0 .45rem;font-weight:650}}p{{max-width:90ch}}a{{color:#006866}}
nav{{display:flex;flex-wrap:wrap;gap:1.2rem;margin:1.2rem 0}}
.scroll{{overflow:auto;max-height:40rem;margin:.75rem 0 1rem}}
table{{border-collapse:separate;border-spacing:0;font: .91rem/1.45 system-ui,sans-serif;font-variant-numeric:tabular-nums;width:100%;background:#fff}}
th,td{{padding:.5rem .65rem;text-align:left;vertical-align:top;border-bottom:1px solid #dfe7ea}}
th{{background:#dcebed;color:#164257;position:sticky;top:0}}
td{{overflow-wrap:anywhere;min-width:4rem}}td:first-child{{min-width:8rem}}tr:hover td{{background:#f2faf8}}
summary{{cursor:pointer;font-weight:650;color:#13545f}}details{{margin:.7rem 0;background:white;padding:.8rem;border-radius:.35rem}}
pre{{white-space:pre-wrap;overflow-wrap:anywhere;font-size:.82rem}}
.warn,.ok{{padding:.9rem 1rem;border-left:5px solid #c97517;background:#fff2da;max-width:none}}
.ok{{background:#def2eb;border-color:#20876e}}.run{{font: .85rem ui-monospace,monospace;overflow-wrap:anywhere}}
.charts{{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,21rem),1fr));gap:.8rem}}
.chart{{background:white;padding:1rem;border-radius:.4rem}}.chart div{{display:flex;align-items:center;gap:.8rem}}
.chart b{{display:block;margin-bottom:.6rem}}meter{{width:100%;accent-color:#008578}}
.chart span{{min-width:4rem}}.chart strong{{min-width:5rem;text-align:right;font-variant-numeric:tabular-nums}}
@media print{{.scroll{{max-height:none;overflow:visible}}body{{padding:0}}details{{break-inside:avoid}}}}
</style></head><body><header><p>VELA &nbsp; / &nbsp; DESKTOP BENCHMARKS</p><h1>{_e(title)}</h1>"""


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
                  ((r["phase"], r["track"], r["scenario"], r["metric"], r["unit"], _number(r["left"]), _number(r["right"]),
                    _number(r["right_minus_left"]), _number(r["relative_percent"]),
                    _number(r["left_range"] if r["repetitions"] > 1 else None),
                    _number(r["right_range"] if r["repetitions"] > 1 else None),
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


def comparison_html(result):
    chunks = [_start("Archive comparison"), f'<p class="run">{_e(result["left"])} → {_e(result["right"])}</p></header>',
              '<p class="' + ("ok" if result["performance_comparison_available"] else "warn") + '">' +
              _e(result["reason"]) + "</p>"]
    if result.get("coverage"):
        chunks.append(_comparison_coverage(result["coverage"]))
    for target, outcome in result.get("targets", {}).items():
        chunks.append("<h2>" + _e(target) + "</h2>")
        if outcome["reasons"]:
            chunks.append('<p class="warn">' + _e(". ".join(outcome["reasons"])) + "</p>")
        chunks.append(_details("Installed artifact identity on each side",
                               _json({key: outcome[key] for key in ("left", "right")})))
        if outcome["metrics"]:
            chunks.append(_delta_table(outcome["metrics"]))
        if outcome["omitted"]:
            chunks.append(_details("Unmatched or incomplete metric series", _json(outcome["omitted"])))
        for side in ("left", "right"):
            gaps = outcome["metric_gaps"][side]
            cases = outcome["case_gaps"][side]
            if gaps or cases:
                chunks += ["<h3>" + side.capitalize() + " archive</h3>", _case_gaps(cases), _metric_gaps(gaps)]
    chunks += ["<h2>Recorded differences</h2>", _json(result["differences"]),
               "<p>Interval differences use opposing endpoints. With repeated evidence, the difference range "
               "shows all extremes compatible with the observed block ranges. It is descriptive and has no "
               "confidence level. Relative changes are omitted for intervals, "
               "counts, signed effects and baselines below 0.1 in the displayed unit.</p></body></html>"]
    return "".join(chunks)


def _charts(series, *, repetitions=None):
    panels = []
    for phase, scenario, metric, title in (
            ("responsiveness", "neutral", "injection_to_presentation_ms/p95", "Input to presentation · p95 bounds"),
            ("motion", "neutral", "presentation_intervals_ms/p95", "Animation interval · p95"),
            ("motion", "neutral", "motion/gaps_over_1_5_refresh_periods", "Intervals over 1.5 refresh periods"),
            ("slow-apps", "explicit", "injection_to_presentation_ms/p95", "Explicit sync · input p95 bounds"),
            ("slow-apps", "implicit", "injection_to_presentation_ms/p95", "Implicit sync · input p95 bounds"),
            ("overhead", "idle", "cpu_percent_one_logical_cpu", "Idle CPU"),
            ("overhead", "idle", "session_pss_mib_median", "Idle session PSS")):
        rows = [r for r in series if r["phase"] == phase and r["scenario"] == scenario and r["metric"] == metric]
        if not rows or (repetitions is not None and any(r["independent_blocks"] != repetitions for r in rows)):
            continue
        maximum = max(r["range"][1] for r in rows) or 1
        panel = '<section class="chart"><b>' + _e(title) + " (" + _e(rows[0]["unit"]) + ")</b>"
        for row in rows:
            name, value = _e(row["target"]), row["median"]
            count = row["independent_blocks"]
            # A single scalar bar would hide one endpoint of a latency bound.
            bar = (f'<meter aria-label="{name}" min="0" max="{maximum}" value="{value}"></meter>'
                   if len(rows) > 1 and not row["interval"] else "")
            panel += f'<div><span>{name} ({count})</span>{bar}<strong>{_number(value)}</strong></div>'
        panels.append(panel + "</section>")
    return ('<p>Numbers in parentheses count independent blocks for each displayed statistic.</p>'
            '<div class="charts">' + "".join(panels) + "</div>") if panels else ""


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
    chunks = [_start("Desktop benchmark report"),
              f'<p>{_e(plan["execution"]["mode"])} · {data["planned_repetitions"]} repetition(s) · '
              f'{_e(", ".join(plan["context"]["targets"]))}</p><p class="run">{_e(data["run_id"])}</p></header>',
              '<nav><a href="#coverage">Coverage</a><a href="#results">Measurements</a>'
              '<a href="#audit">Audit trail</a><a href="./summary.json">JSON</a></nav>',
              '<p class="' + ("ok" if complete and data["stage"] == "done" else "warn") + '">' +
              _e(f"Stage {data['stage']} · execution complete {data['execution_complete']} · "
                 f"selection complete {complete} · full suite complete {data['full_suite_complete']} · "
                 f"replicated selection {data['replicated_selection']}") + "</p>"]
    if plan.get("vela_sync_test"):
        chunks.append('<p class="warn">Diagnostic Vela session with scanout and readiness waiting disabled. '
                      'Normal desktop comparisons are disabled.</p>')
    if not data["consistent_load_device"]:
        chunks.append('<p class="warn">Vulkan device, driver, queue or CPU placement changed. '
                      'Desktop comparisons are withheld.</p>')
    common_app = consistent_application(application_identities(plan, data["blocks"]))
    if not common_app:
        chunks.append(f'<p class="warn">{_e(APPLICATION_MISMATCH)}. Desktop comparisons are withheld.</p>')
    inventory = data.get("runtime_packages_observed", True)
    if not inventory:
        chunks.append('<p class="warn">Runtime package inventory was unavailable. '
                      'Desktop comparisons are withheld.</p>')
    if not plan["fast"]:
        chunks.append("<p>Values are medians across independent blocks. The range shows the extremes. "
                      "Frames and actions within a block do not count as repetitions.</p>")
    else:
        chunks.append('<p class="warn">Single-pass evidence. Repeatability cannot be inferred from this run.</p>')
    if (complete and inventory and common_app and data["stage"] == "done" and not plan.get("vela_sync_test")
            and data["consistent_load_device"]):
        chunks.append(_charts(data["series"], repetitions=data["planned_repetitions"]))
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
    chunks.append(_table(("Block", "Execution", "Valid cases", "Required cases", "Unsupported primary", "Error"), summary))
    chunks += [_case_gaps(case_gaps(data)), _metric_gaps(data["metric_gaps"]), '<h2 id="results">Measurements</h2>',
               "<p>Input timing ends at software presentation feedback. Native UI observations include capture delay. "
               "Brackets preserve lower and upper bounds. Stable fingerprints only describe sampled images. "
               "Geometry and pixel differences do not score text quality. CPU is normalized to one logical core. "
               "PSS excludes shared system service costs. Energy sources remain separate. "
               "The p95 requires at least 100 observations per distribution. Warm-up actions are checks only.</p>"]
    for name in MEASUREMENTS:
        rows = [r for r in data["series"] if r["phase"] == name]
        if not rows:
            continue
        chunks.append(_details(name + f" · {len(rows)} statistics", _statistics_table(rows)))
    comparison = data["desktop_comparison"]
    if comparison["differences"]:
        chunks.append("<h2>Vela and Plasma</h2><p>Left is Plasma. Right is Vela. Differences are descriptive, "
                      "with no overall score or significance claim. Interval subtraction and the observed "
                      "difference range use opposing endpoints. Ranges have no confidence level.</p>")
        chunks.append(_details("Vela minus Plasma by scenario", _delta_table(comparison["differences"])))
    if comparison["omitted"]:
        chunks.append(_details("Omitted comparisons", _json(comparison["omitted"])))
    chunks.append('<h2 id="audit">Audit trail</h2>')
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
    chunks.append("</body></html>\n")
    atomic_text(Path(directory) / "report.html", "".join(chunks))
