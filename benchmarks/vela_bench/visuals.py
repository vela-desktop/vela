# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Static views of complete block series in an eligible P5 selection."""

import math
import statistics

from . import suite
from .report import SCENARIOS, measured_series
from .report_style import _comparison_places, _e, _number, _table


CSS = """
.measures{display:grid;grid-template-columns:auto minmax(1.5rem,1fr) auto;gap:.3rem .6rem;
  font-size:.88rem;font-variant-numeric:tabular-nums;align-items:center}
.measures b{grid-column:1/-1;margin-top:.7rem}
.measure{display:contents}
.measure svg,.strip svg{width:100%;display:block;background:var(--line)}
.measure svg{height:.65rem;border-radius:1rem}
.measure strong{color:var(--ink);font-weight:550;text-align:right}
.strip{margin:.65rem 0;break-inside:avoid}
.strip svg{height:3rem;margin-top:.3rem;background:transparent;border-bottom:1px solid var(--line)}
.percentiles{display:block;width:100%;max-width:54rem;margin:auto;font-size:12px;fill:var(--muted)}
@media screen{.percentiles{min-width:28rem}}
"""

_INPUT = "injection_to_presentation_ms/"
_FPS = "motion/effective_fps"
_GAPS = "motion/gaps_over_1_5_refresh_periods"
_LOADS = {"explicit": "Explicit sync", "implicit": "Implicit sync", "cpu": "CPU contention", "gpu": "GPU contention"}


def _card(title, body, note=""):
    caption = f'<p class="small">{_e(note)}</p>' if note else ""
    return f'<div class="card"><h3>{_e(title)}</h3>{body}{caption}</div>'


def _pair(left, right):
    return f'<div class="grid">{left}{right}</div>' if left and right else left or right


def _color(target):
    return {"vela": "vt", "plasma": "pt", "first": "pt", "second": "vt"}.get(target, "")


def _value(rows, scenario, metric):
    row = rows.get((scenario, metric))
    return _number(row["median"]) if row else "—"


def _bars(title, by_target, metrics, note):
    """Use a common zero-based axis. A bounded time gets two endpoint markers."""
    groups = []
    maximum = 0
    for label, scenario, metric in metrics:
        values = []
        for target, rows in by_target.items():
            row = rows.get((scenario, metric))
            if row:
                value = row["median"]
                lo, hi = value if row["interval"] else (0, value)
                values.append((target, value, lo, hi, row["interval"]))
                maximum = max(maximum, hi)
        if values:
            groups.append((label, values))
    return _bar_card(title, groups, maximum, note)


def release_latency(times):
    """Use only the two bounds from each admitted comparison."""
    maximum = max((value[1] for row in times.values() for value in (row["left"], row["right"])), default=0)
    cards = []
    # One axis for both cards, because a tail can move while typical inputs do not.
    for quantile in ("p50", "p95"):
        groups = [(SCENARIOS[scenario], [(label, value, *value, True) for label, value in
                                         (("first", row["left"]), ("second", row["right"]))])
                  for (_, _, scenario, metric), row in times.items() if metric.endswith("/" + quantile)]
        cards.append(_bar_card(f"Input latency · {quantile} · ms", groups, maximum,
                               "Both endpoints include software injection uncertainty."))
    return _pair(*cards)


def _bar_card(title, groups, maximum, note):
    if not groups:
        return ""
    parts = ['<div class="measures">']
    for label, values in groups:
        parts.append(f"<b>{_e(label)}</b>")
        places = _comparison_places(*(row[1] for row in values))
        for target, value, lo, hi, bounded in values:
            start, end = (100 * x / (maximum or 1) for x in (lo, hi))
            shape = f'<rect width="{end:.4f}%" height="100%" fill="currentColor"/>'
            if bounded:
                shape = (f'<rect width="{start:.4f}%" height="100%" fill="currentColor" opacity=".3"/>'
                         f'<rect x="{start:.4f}%" width="{end-start:.4f}%" height="100%" fill="currentColor"/>'
                         + "".join(f'<path d="M{x:.4f} 0v10" stroke="currentColor" stroke-width="2" '
                                   'vector-effect="non-scaling-stroke"/>' for x in (start, end)))
            parts.append(f'<div class="measure {_color(target)}"><span>{_e(target.capitalize())}</span>'
                         f'<svg aria-hidden="true" viewBox="0 0 100 10" preserveAspectRatio="none">{shape}</svg>'
                         f'<strong>{_number(value, places=places)}</strong></div>')
    parts.append("</div>")
    return _card(title, "".join(parts), note)


def _native(desktop, phase):
    names = (["launcher", "close", "alt-tab", "window-menu", "window-menu-close"] if phase == "responsiveness"
             else suite.scenarios(phase, "desktop"))
    table = []
    for name in names:
        suffix = "/p50" if name in ("launcher", "close") else ""
        label = {"launcher": "Launcher open · p50", "close": "Launcher close · p50",
                 "alt-tab": "Alt+Tab"}.get(name, name.replace("-", " ").capitalize())
        for target, rows in desktop.items():
            table.append((label, target.capitalize(),
                          _value(rows, name, "first_observed_response" + suffix),
                          _value(rows, name, "first_observed_stable_state" + suffix)))
    return _card("Desktop actions · ms", _table(("Action", "Desktop", "First response", "Stable image"), table),
                 "Each interval includes capture delay. A stable sampled image alone cannot establish usability. "
                 "A dash marks unavailable or incomplete measurements.")


def _strips(traces, phase, scenario, title, note=""):
    samples = [t for t in traces if t["phase"] == phase and t["scenario"] == scenario and t["intervals"]]
    if not samples:
        return ""
    ceiling = max(max(t["intervals"]) for t in samples)
    if ceiling <= 0:
        return ""
    lines = []
    for trace in samples:
        values = trace["intervals"]
        duration = sum(values)
        rate = f"{1000 * len(values) / duration:.2f} fps" if duration > 0 and len(values) >= 100 else "—"
        if "presented" in trace:
            rate += f' · {trace["presented"]}/{trace["submitted"]} presented'
        if trace.get("window"):
            begin, end = trace["window"]
            rate += f' · {(end-begin)/1e9:.2f} s observed'
        points = " ".join(f"{i},{100 - 100 * v / ceiling:.2f}" for i, v in enumerate(values))
        target = trace["target"]
        peak = max(values)
        lines.append(f'<div class="strip {_color(target)}"><b>{_e(target.capitalize())} · '
                     f'R{_e(trace["repetition"])}</b> · {rate} · {_number(peak)} ms peak'
                     f'<svg role="img" aria-label="{len(values)} intervals, peak at interval {values.index(peak)+1}" '
                     f'viewBox="0 -3 {max(1, len(values)-1)} 106" preserveAspectRatio="none">'
                     f'<polyline points="{points}" stroke="currentColor" stroke-width="1.6" fill="none" '
                     'stroke-linejoin="round" vector-effect="non-scaling-stroke"/></svg></div>')
    return _card(title, "".join(lines),
                 f"{note}Successive presentation intervals on a shared vertical scale from 0 to {_number(ceiling)} ms. "
                 "Each line spans one block. Effective fps divides the interval count by elapsed presentation time.")


def _curve(client, curves):
    """Summarize within-block percentiles, retaining both injection bounds."""
    lines = {}
    for target, rows in client.items():
        p95 = rows.get(("neutral", _INPUT + "p95"))
        points = {c["repetition"]: c["percentiles"] for c in curves if c["target"] == target
                  and c["phase"] == "responsiveness" and c["scenario"] == "neutral"}
        if (not p95 or points.keys() != {b["repetition"] for b in p95["blocks"]}
                or any(len(block) != 95 for block in points.values())):
            return ""
        lines[target] = [[statistics.median(values) for values in zip(*bounds, strict=True)]
                         for bounds in zip(*points.values(), strict=True)]
    ceiling = max(1, math.ceil(max(line[-1][1] for line in lines.values()) / 4)) * 4
    chart = ['<div class="scroll"><svg class="percentiles" role="img" '
             'aria-label="Software input to presentation, percentiles 1 to 95 in milliseconds" viewBox="0 0 640 214">']
    for tick in range(5):
        y = 178 - 40 * tick
        chart.append(f'<text x="42" y="{y+4}" text-anchor="end">{ceiling*tick//4}</text>'
                     f'<path d="M50 {y}h564" stroke="var(--line)"/>')
    for q in (1, 25, 50, 75, 95):
        chart.append(f'<text x="{50+(q-1)*6}" y="202" text-anchor="middle">p{q}</text>')
    legend = []
    for target, line in sorted(lines.items(), key=lambda item: item[0] == "plasma"):
        dashed = target == "plasma"
        legend.append(f'<b class="{_color(target)}">{_e(target.capitalize())} · '
                      f'{"dashed" if dashed else "solid"}</b>')
        chart.append(f'<g class="{_color(target)}" fill="none" stroke="currentColor" stroke-width="1.8" '
                     f'stroke-dasharray="{"5 3" if dashed else "none"}">')
        for endpoint in zip(*line, strict=True):
            coords = " ".join(f"{50+i*6},{178-160*v/ceiling:.2f}" for i, v in enumerate(endpoint))
            chart.append(f'<polyline points="{coords}"/>')
        chart.append("</g>")
    return _card("Input latency distribution · ms", " &nbsp; ".join(legend) + "".join(chart) + "</svg></div>",
                 "Each pair of lines shows the lower and upper bounds at each percentile, summarized separately "
                 "across blocks. Narrow bounds can appear as a single line.")


def _input(client, desktop, curves):
    def chart(title, metric, note):
        return _bars(title, client, [(q, "neutral", metric + q) for q in ("p50", "p95", "max")], note)

    injection = chart("Input to presentation · ms", _INPUT,
                      "Bounds account for software injection time. Physical device and panel delays are excluded.")
    receipt = chart("Client receipt to presentation · ms", "client_receipt_to_presentation_ms/",
                    "Timing starts when the client receives the event. The maximum is summarized across blocks.")
    return _curve(client, curves) + _pair(injection, receipt) + _native(desktop, "responsiveness")


def _motion(client, desktop, traces):
    table = [(target.capitalize(), *(_value(rows, "neutral", key) for key in
              ("presentation_intervals_ms/p50", "presentation_intervals_ms/p95", "submission_to_presentation_ms/p95",
               "motion/presented", "motion/discarded", _GAPS))) for target, rows in client.items()]
    return (_card("Continuous client animation", _table(
        ("Desktop", "Interval p50 · ms", "Interval p95 · ms", "Submission to presentation p95 · ms",
         "Presented", "Discarded", "Long intervals"), table),
        "An interval over 1.5 refresh periods counts as long. A discarded frame can also produce a long interval.")
        + _strips(traces, "motion", "neutral", "Frame pacing without load") + _native(desktop, "motion"))


def _load(client, traces):
    def counts(rows, mode, metric):
        row = rows.get((mode, metric))
        return " / ".join(_number(b["value"]) for b in row["blocks"]) if row else "—"

    def pacing(mode):
        """The same choice as the findings, so the plot always shows the reported stalls."""
        shares, rates = ([rows[mode, metric]["range"] for rows in client.values() if (mode, metric) in rows]
                         for metric in ("motion/gap_fraction", _FPS))
        # A partial rate cannot break a tie, even when it is the lowest one.
        rate = min(span[0] for span in rates) if rates and len(rates) == len(client) else math.inf
        return max((span[1] for span in shares), default=0), -rate

    def slowest(rows, mode):
        row = rows.get((mode, _FPS))
        return _number(row["range"][0]) if row else "—"

    scores = {mode: pacing(mode) for mode in sorted(_LOADS)}
    worst = max(scores, key=scores.get)
    if scores[worst][0]:
        reason = "This load had the highest share of long intervals in one block. "
    elif all(math.isfinite(score[1]) for score in scores.values()):
        reason = "No load produced a long interval. This load had the lowest effective rate in one block. "
    elif math.isfinite(scores[worst][1]):
        reason = "Only some loads have complete frame rates. This trace shows an eligible load. "
    else:
        reason = "No load has enough intervals in every repetition to rank frame rates. This trace is an example. "
    table = []
    for mode, name in _LOADS.items():
        for target, rows in client.items():
            table.append((name, target.capitalize(), _value(rows, mode, _INPUT + "p50"),
                          _value(rows, mode + "-control", _INPUT + "p95"), _value(rows, mode, _INPUT + "p95"),
                          _value(rows, mode, "loaded_minus_control/" + _INPUT + "p95"),
                          slowest(rows, mode), counts(rows, mode, _GAPS), counts(rows, mode, "motion/discarded")))
    return (_card("Input timing and client motion", _table(
        ("Load", "Desktop", "Loaded p50 · ms", "Control p95 · ms", "Loaded p95 · ms",
         "Change in p95 · ms", "Lowest fps", "Long intervals", "Discarded"), table),
        "Each load has its own control. The change pairs the two observations within each block before taking "
        "the median. Positive bounds mean longer input latency under load. Lowest fps requires at least "
        "100 observed intervals in every repetition of that load. Long intervals and discarded "
        "frames are listed separately for each loaded repetition.")
        + _strips(traces, "slow-apps", worst, "Frame pacing under load · " + _LOADS[worst], reason))


def _scaling(platform, edges):
    def peak(rows, cases, key, percent=False):
        if any((case, key) not in rows for case in cases):
            return "—"
        value = max(rows[case, key]["range"][1] for case in cases)
        return _number(100 * value) + "%" if percent else _number(value)

    def clipped(rows, scale):
        counts = []
        for case in cases_by_scale[scale]:
            series = rows.get((case, "offscreen_fraction"))
            if not series:
                return "—"
            counts.extend(b["value"] > 0 for b in series["blocks"])
        return f"{sum(counts)} / {len(counts)}"

    def depth(rows, target, cases):
        """Farthest differing pixel from the window border over all states of one scale."""
        if any((case, "different_pixel_fraction") not in rows for case in cases):
            return "—"
        different = [case for case in cases if rows[case, "different_pixel_fraction"]["range"][1] > 0]
        if not different:
            return "None"
        if any((target, case) not in edges for case in different):
            return "—"
        sides = {}
        for case in different:
            for side, value in edges[target, case]["sides"].items():
                sides[side] = max(sides.get(side, 0), value)
        return " · ".join(f"{side} {value}" for side, value in sorted(sides.items()))

    pattern = [s for s in suite.scenarios("scaling", "platform") if not s.startswith("corpus-")]
    scales = dict.fromkeys(s.split("-")[0] for s in pattern)
    states = dict.fromkeys(s.split("-", 1)[1] for s in pattern)
    prefixes = ["", *(f"corpus-{tool}-" for tool in suite.TOOLKITS)]
    cases_by_scale = {s: [f"{prefix}{s}-{state}" for prefix in prefixes for state in states] for s in scales}
    cells = [(f"{scale}%", target.capitalize(),
              *(peak(rows, [f"{scale}-{state}"], "different_pixel_fraction", True) for state in states),
              depth(rows, target, [f"{scale}-{state}" for state in states]), clipped(rows, scale))
             for scale in scales for target, rows in platform.items()]
    geometry = []
    for tool in ("", *suite.TOOLKITS):
        cases = [f"corpus-{tool}-{s}" for s in pattern] if tool else pattern
        for target, rows in platform.items():
            geometry.append((tool or "Native pattern", target.capitalize(),
                             peak(rows, cases, "span_error_pixels") if tool else "n/a",
                             peak(rows, cases, "offscreen_fraction", True)))
    return (_card("Reference pattern and screen edges", _table(
        ("Scale", "Desktop", *(s.replace("-", " ").capitalize() for s in states), "Depth · px", "Clipped cases"), cells),
        "Each state shows the peak percentage of visible checked pixels differing from the reference, excluding "
        "corners. Depth is the greatest distance of those pixels from their nearest window edge. A few pixels "
        "along one edge can be the shadow of a panel drawn over the window. The final column counts cases with offscreen pixels across all patterns, apps and repetitions. "
        "Differences alone cannot establish text quality.")
        + _card("Application geometry", _table(("Canvas", "Desktop", "Max span error · px", "Max offscreen"), geometry),
                "Maxima span all scales, window states and repetitions. Offscreen share uses the full checked "
                "area. A dash means some measurements were unavailable."))


def _resources(platform):
    cpu = "cpu_percent_one_logical_cpu"
    memory_rows = [(s.replace("-", " ").capitalize(), s, "session_pss_mib_median") for s in suite.RESOURCES]
    cpu_rows = [(label, s, cpu) for label, s, _ in memory_rows if s != "local-hash"]
    reference = ", ".join(f"{target.capitalize()} {_value(rows, 'local-hash', cpu)}%"
                          for target, rows in platform.items() if ("local-hash", cpu) in rows)
    charts = _pair(_bars("Session PSS · MiB", platform, memory_rows,
                         "Shared pages are apportioned across processes. Identified test tools are excluded."),
                   _bars("Account CPU · % of one logical CPU", platform, cpu_rows,
                         "Local hash values appear separately to keep smaller loads legible. "
                         + (reference + "." if reference else "")))
    energy = [(scenario, target.capitalize(), metric, _number(row["median"]), row["unit"])
              for target, rows in platform.items() for (scenario, metric), row in rows.items()
              if metric.startswith(("system/", "component/"))]
    readings = (_table(("Scenario", "Desktop", "Source and metric", "Reading", "Unit"), energy)
                if energy else "<p>No energy source has complete readings.</p>")
    columns = ("elapsed_seconds", "cpu_seconds", "workload/presented", "workload/discarded", "cpu_ms_per_presented_frame")
    animation = [(target.capitalize(), *(_value(rows, "active-animation", column) for column in columns))
                 for target, rows in platform.items()]
    observer = [(scenario, target.capitalize(), _value(rows, scenario, "collector_cpu_seconds"),
                 _value(rows, scenario, "collector_children_cpu_seconds"))
                for target, rows in platform.items() for scenario in suite.RESOURCES
                if (scenario, "collector_cpu_seconds") in rows]
    charts += _card("Animation work", _table(
        ("Desktop", "Window (s)", "CPU (s)", "Presented", "Discarded", "CPU (ms/presented frame)"), animation),
        "Account CPU includes client startup and completion. Each block uses its own presented frame count.")
    if observer:
        charts += _card("Collector CPU", _table(("Scenario", "Desktop", "Controller (s)", "Exited children (s)"), observer),
                        "Children include health checks and reaped launch transports. Transport observations can overlap. "
                        "Collector costs remain in the measured energy.")
    return charts + _card("Energy and GPU counters", readings,
                          "System and component measurements have different scopes. CPU usage cannot establish "
                          "power draw. Idle windows vary in length, so compare watts. See coverage for missing readings.")


def sections(data, traces, curves=(), edges=None):
    """Keep incomplete series in the audit tables only. Never pool repetitions."""
    targets = data["plan"]["execution"]["targets"]
    series = measured_series(data)
    families = []
    for i, (phase, title) in enumerate((
        ("responsiveness", "Responsiveness"), ("motion", "Motion and smoothness"),
        ("slow-apps", "Performance under load"), ("scaling", "Scaling and visual accuracy"),
        ("overhead", "Resource usage"),
    ), 1):
        if data["families"][phase] != "complete":
            continue
        tracks = {track: {target: {} for target in targets} for track in suite.tracks(phase)}
        for row in series:
            if row["phase"] == phase and row["independent_blocks"] == data["planned_repetitions"]:
                tracks[row["track"]][row["target"]][row["scenario"], row["metric"]] = row
        if phase == "responsiveness":
            body = _input(**tracks, curves=curves)
        elif phase == "motion":
            body = _motion(**tracks, traces=traces)
        elif phase == "slow-apps":
            body = _load(tracks["client"], traces)
        elif phase == "scaling":
            body = _scaling(**tracks, edges=edges or {})
        else:
            body = _resources(**tracks)
        families.append(f'<section id="b{i}"><div class="eyebrow">B{i}</div><h2>{title}</h2>{body}</section>')
    return "".join(families)
