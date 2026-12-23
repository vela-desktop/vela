# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline exploration of the same block statistics as the script-free report."""

import html
import json

from .model import MEASUREMENTS


def _payload(data, traces, curves):
    # Keep a sparse map keyed by the original repetition. An interrupted R1
    # must never cause the browser to present the R2 result as the first one.
    fields = ("phase", "track", "scenario", "metric", "unit")

    def key(row):
        return tuple(row[k] for k in fields)

    rows = {}
    for series in data["series"]:
        item = rows.setdefault(key(series), {})
        item[series["target"]] = {"median": series["median"],
                                  "blocks": {b["repetition"]: b["value"] for b in series["blocks"]}}
    comparison = data["desktop_comparison"]
    deltas = {key(d): d["right_minus_left"] for d in comparison["differences"]}
    mode = (data.get("resolved_conditions") or {}).get("mode")
    rate = mode.get("refresh_mhz") if isinstance(mode, dict) else None
    targets = list(data["plan"]["execution"]["targets"])
    labels = [comparison["right"], comparison["left"]] if deltas else []
    table = []
    for k in sorted(rows, key=lambda k: (MEASUREMENTS.index(k[0]), k[1:])):
        table.append(dict(zip(fields, k), values=[rows[k].get(t) for t in targets], delta=deltas.get(k)))
    return {"targets": targets, "difference": " − ".join(name.capitalize() for name in labels),
            "repetitions": data["planned_repetitions"], "traces": traces, "curves": curves,
            "threshold": 1.5e6 / rate if isinstance(rate, (int, float)) and rate > 0 else None,
            "rows": table}


def render_explorer(data, traces, curves=()):
    if not data["series"]:
        return '<p class="warn">No accepted measurements to explore. Check coverage in the report.</p>', ""
    # No archive content enters executable code. A text container allows the
    # regular HTML parser to decode entities once, including literal </script>.
    traces = [t for t in traces if t["intervals"]]
    curves = [c for c in curves if c["percentiles"]]
    payload = _payload(data, traces, curves)
    encoded = html.escape(json.dumps(payload, allow_nan=False, separators=(",", ":")), quote=False)
    notes = []
    if not data["selection_complete"] or data["stage"] != "done":
        notes.append("Incomplete campaign. Medians use only available blocks.")
    if data["plan"].get("vela_sync_test"):
        notes.append("Diagnostic profile.")
    if data["planned_repetitions"] == 1:
        notes.append("Single pass. Repeatability cannot be inferred.")
    if not data["desktop_comparison"]["differences"]:
        notes.append("No desktop comparisons are available.")
    warning = '<p class="warn">' + " ".join(notes) + "</p>" if notes else ""
    return (warning + '<div hidden id="explorer-data">' + encoded + '</div>' +
            '<noscript>Open the static report to read the results without JavaScript.</noscript>' +
            (_CURVE if curves else "") + (_TIMELINE if traces else "") + _BROWSER, _SCRIPT)


STYLE = """
.card>h2:first-child{margin-top:0;font-size:clamp(1.3rem,2.4vw,1.8rem)}
.tools{display:flex;flex-wrap:wrap;align-items:end;gap:.8rem;margin:1rem 0}
.tools label{display:grid;gap:.3rem;min-width:0;font-size:.86rem;font-weight:600}
.tools .expand{flex:1 1 14rem}
.tools :is(input,select,button){min-width:0;max-width:100%;font:inherit;font-weight:500;
 color:var(--ink);border:1px solid #99aeae;background:white;border-radius:.45rem;padding:.55rem .7rem}
.tools input[type=range]{width:100%;accent-color:var(--v);padding:0}
.tools button,#metrics button{cursor:pointer}
.tools button:disabled{opacity:.55;cursor:default}
.tools #csv{background:var(--v);color:white;border-color:transparent}
#metrics button{border:0;background:transparent;padding:.25rem 0;color:var(--v);font:inherit;
 text-align:left;text-decoration:underline;text-underline-offset:.2em;overflow-wrap:anywhere}
#metrics td:first-child{min-width:14rem}
#metrics small{display:block;color:var(--muted)}
#metrics tr.selected{background:#e8f4f1}
#found{margin-right:auto;align-self:center}
.plot{display:block;width:100%;font:12px system-ui;fill:var(--muted)}
#detail-title{overflow-wrap:anywhere}
"""

_CURVE = """
<section class="card" id="input">
<h2>Input latency distribution</h2>
<p>From software input injection to presentation feedback in one block.
The solid line shows the upper bound and the dashed line the lower bound. They may overlap.</p>
<div class="tools"><label class="expand">Client recording<select id="curve-recording"></select></label>
<label class="expand">Percentile<input id="percentile" type="range" min="1" max="95" value="95"></label></div>
<svg id="curve" class="plot" role="img"></svg>
<p id="bounds" role="status"></p></section>
"""

_TIMELINE = """
<section class="card" id="pacing">
<h2>Frame pacing</h2>
<p>Inspect consecutive presentation intervals after warm-up. The dashed line marks 1.5 refresh periods when
the refresh rate is known. Discarded submissions are counted separately in the measurements.</p>
<div class="tools">
<label class="expand">Client recording<select id="trace"></select></label>
<label>Visible intervals<select id="window"><option>40</option><option>120</option><option value="0">All</option></select></label>
<button id="peak">Jump to longest</button></div>
<svg id="timeline" class="plot" role="img"></svg>
<div class="tools"><label class="expand"><span id="slice"></span><input id="offset" type="range" min="0" value="0"></label></div>
<p id="stats"></p></section>
"""

_BROWSER = """
<h2 id="measurements">Explore measurements</h2>
<p>Choose a metric to inspect its individual blocks. Brackets preserve timing bounds. Only eligible
desktop comparisons show differences, calculated from medians. A dash means unavailable.
Check the report for coverage, missing samples and the observation method.</p>
<section class="card">
<div class="tools">
<label>Family<select id="phase"><option value="">All</option></select></label>
<label>Track<select id="track"><option value="">All</option></select></label>
<label>Value<select id="rep"><option value="">Median</option></select></label>
<label class="expand">Search<input id="search" type="search" placeholder="Scenario, metric or unit"></label>
<button id="reset">Reset</button><button id="csv">Export selection as CSV</button></div>
<div id="inspector" aria-live="polite"><h3 id="detail-title"></h3>
<div id="individual" class="tools"><label>Inspect one desktop<select id="desktop"></select></label>
<span class="small">This row has no eligible comparison.</span></div>
<svg id="detail" class="plot" role="img"></svg></div>
<div class="tools"><span id="found" role="status"></span>
<button id="prev">Previous</button><button id="next">Next</button></div>
<div class="scroll"><table><thead><tr id="columns"></tr></thead><tbody id="metrics"></tbody></table></div>
<p>The CSV includes every filtered row across all pages, with separate columns for interval endpoints.
Scalar values fill both columns.
The selected repetition applies to the table and CSV. The chart always shows all available repetitions.</p>
</section>
"""

_SCRIPT = r"""
'use strict';
const byId = id => document.getElementById(id);
const {targets, rows, traces, curves, threshold, difference, repetitions} = JSON.parse(byId('explorer-data').textContent);
const names = targets.map(t => t[0].toUpperCase() + t.slice(1));
const color = t => t === 'vela' ? 'var(--v)' : t === 'plasma' ? 'var(--p)' : 'var(--ink)';
const format = new Intl.NumberFormat('en-US', {maximumSignificantDigits: 6});
function show(x) {
    if (x == null) return '—';
    return Array.isArray(x) ? '[' + x.map(show).join(', ') + ']' : format.format(x);
}
function append(parent, tag, text) {
    const node = document.createElement(tag);
    node.textContent = text;
    parent.append(node);
    return node;
}
function draw(svg, tag, attrs, text) {
    const part = document.createElementNS('http://www.w3.org/2000/svg', tag);
    for (const [k,v] of Object.entries(attrs)) part.setAttribute(k, v);
    if (text != null) part.textContent = text;
    svg.append(part);
    return part;
}
function plot(id, height, label) {
    const svg = byId(id);
    svg.replaceChildren();
    const width = Math.max(290, svg.clientWidth);
    svg.setAttribute('viewBox', '0 0 ' + width + ' ' + height);
    svg.setAttribute('aria-label', label);
    return {svg, width};
}
function recording(t) {
    return new Option([t.target, t.phase, t.scenario, 'R'+t.repetition].join(' · '));
}
function axes(id, caption, top, count) {
    const {svg, width} = plot(id, 221, caption);
    const x = i => 60 + (width - 82)*i/Math.max(1, count - 1);
    const y = ms => 189 - 165*ms/top;
    draw(svg, 'text', {x:54, y:12, 'text-anchor':'end'}, 'ms');
    for (const level of [0, top/2, top]) {
        draw(svg, 'line', {x1:60, x2:width-22, y1:y(level), y2:y(level), stroke:'var(--line)'});
        draw(svg, 'text', {x:54, y:y(level)+4, 'text-anchor':'end'}, level.toFixed(2));
    }
    return {svg, width, x, y};
}
function curve() {
    const block = curves[byId('curve-recording').selectedIndex];
    const a = block.percentiles, ink = color(block.target);
    const slider = byId('percentile');
    slider.max = a.length;
    const k = +slider.value-1;
    const {svg,x,y} = axes('curve', 'Client latency bounds by percentile', Math.max(1,a.at(-1)[1]), a.length);
    for (const p of [1,25,50,75,a.length])
        draw(svg, 'text', {x:x(p-1), y:212, 'text-anchor':'middle'}, 'p'+p);
    draw(svg, 'line', {x1:x(k), x2:x(k), y1:16, y2:189, stroke:'var(--muted)'});
    for (const side of [1,0]) {
        draw(svg, 'polyline', {points:a.map((v,i) => x(i)+','+y(v[side])).join(' '),
                               fill:'none', stroke:ink, 'stroke-width':2, 'stroke-linejoin':'round',
                               'stroke-dasharray':side ? 'none' : '5 3'});
        draw(svg, 'circle', {cx:x(k), cy:y(a[k][side]), r:4, fill:ink});
    }
    byId('bounds').textContent = 'p' + (k+1) + ' · ' + show(a[k]) + ' ms';
}
if (curves.length) {
    for (const c of curves) byId('curve-recording').add(recording(c));
    byId('percentile').oninput = byId('curve-recording').onchange = curve;
    curve();
}
function timeline() {
    const trace = traces[byId('trace').selectedIndex];
    const a = trace.intervals;
    const count = Math.min(+byId('window').value || a.length, a.length);
    const offset = byId('offset');
    offset.max = a.length - count;
    offset.disabled = count === a.length;
    const start = +offset.value;
    const peak = Math.max(...a), largest = a.indexOf(peak);
    const top = Math.max(peak, threshold || 0, 1);
    const {svg,width,x,y} = axes('timeline', 'Time between presentations in milliseconds', top, count);
    if (threshold) draw(svg, 'line', {x1:60, x2:width-22, y1:y(threshold), y2:y(threshold),
                                     stroke:'#a05e22', 'stroke-dasharray':'5 3'});
    const values = a.slice(start, start+count);
    const ink = color(trace.target);
    draw(svg, 'polyline', {points:values.map((n,i) => x(i)+','+y(n)).join(' '),
                           fill:'none', stroke:ink, 'stroke-width':2, 'stroke-linejoin':'round'});
    for (const i of new Set([0, Math.floor(count/2), count-1]))
        draw(svg, 'text', {x:x(i), y:212, 'text-anchor':'middle'}, start+i+1);
    values.forEach((v,i) => {
        const point = draw(svg, 'circle', {cx:x(i), cy:y(v), r:4, fill:ink,
            'fill-opacity':i+start === largest || (threshold && v > threshold) ? 1 : 0});
        draw(point, 'title', {}, 'Interval ' + (start+i+1) + ' · ' + show(v) + ' ms');
    });
    byId('slice').textContent = 'Intervals ' + (start+1) + '–' + (start+count) + ' of ' + a.length;
    byId('stats').textContent = 'Longest in this recording · ' + show(peak) + ' ms at interval ' + (largest+1) +
        (threshold ? ' · ' + a.filter(v => v > threshold).length + ' above ' + show(threshold) + ' ms' : '');
    byId('peak').onclick = () => {offset.value = Math.max(0, largest - Math.floor(count/2)); timeline()};
}
if (traces.length) {
    for (const t of traces) byId('trace').add(recording(t));
    byId('trace').onchange = () => {byId('offset').value = 0; timeline()};
    byId('offset').oninput = byId('window').onchange = timeline;
    timeline();
}

const pageSize = 14;
let selection = [], start = 0, current;
const desktop = byId('desktop');
for (const name of names) desktop.add(new Option(name));
desktop.onchange = detail;
function detail() {
    byId('inspector').hidden = !current;
    if (!current) return;
    const caption = [current.phase, current.track, current.scenario, current.metric, current.unit].join(' · ');
    byId('detail-title').textContent = caption;
    const separate = targets.length > 1 && current.delta == null;
    byId('individual').hidden = !separate;
    if (separate) {
        current.values.forEach((s,i) => {desktop.options[i].disabled = !s});
        if (!current.values[desktop.selectedIndex]) desktop.selectedIndex = current.values.findIndex(Boolean);
    }
    const records = [];
    current.values.forEach((s,i) => {
        if (separate && i !== desktop.selectedIndex) return;
        if (s) for (const [r,v] of Object.entries(s.blocks))
            records.push({label:names[i]+' R'+r, bounds:[v].flat(), ink:color(targets[i])});
    });
    const numbers = records.flatMap(t => t.bounds);
    const lo = Math.min(0,...numbers), span = Math.max(0,...numbers)-lo || 1;
    const {svg,width} = plot('detail', records.length*43, caption + '. ' +
        records.map(t => t.label+' '+show(t.bounds)).join('. '));
    const x = v => 6+(v-lo)*(width-12)/span;
    records.forEach(({label,bounds,ink},i) => {
        const y = i*43+28;
        draw(svg, 'text', {x:5, y:y-12}, label+' · '+show(bounds.length === 2 ? bounds : bounds[0]));
        draw(svg, 'line', {x1:6, x2:width-6, y1:y, y2:y, stroke:'var(--line)'});
        draw(svg, 'line', {x1:x(bounds.length === 2 ? bounds[0] : 0), x2:x(bounds.at(-1)), y1:y, y2:y,
                           stroke:ink, 'stroke-width':6, 'stroke-linecap':'round'});
    });
}
function columns() {
    return [...names, ...(difference && !byId('rep').value ? [difference] : [])];
}
function values(row) {
    const rep = byId('rep').value;
    const cells = row.values.map(s => rep ? s?.blocks[rep] : s?.median);
    if (difference && !rep) cells.push(row.delta);
    return cells;
}
function page() {
    const body = byId('metrics');
    body.replaceChildren();
    byId('columns').replaceChildren();
    for (const label of ['Scenario and metric', 'Unit', ...columns()])
        append(byId('columns'), 'th', label).scope = 'col';
    const visible = selection.slice(start, start+pageSize);
    current = visible[0];
    byId('found').textContent = visible.length ?
        (start+1) + '–' + (start+visible.length) + ' of ' + selection.length + ' rows' : 'No matching measurements';
    byId('prev').disabled = start === 0;
    byId('next').disabled = start+pageSize >= selection.length;
    byId('csv').disabled = !visible.length;
    for (const row of visible) {
        const tr = append(body,'tr',''), cell = append(tr,'td','');
        if (row === current) tr.className = 'selected';
        append(cell,'small',[row.phase,row.track,row.scenario].join(' · '));
        append(cell,'button',row.metric).onclick = () => {
            body.querySelector('.selected').className = '';
            tr.className = 'selected';
            current = row;
            detail();
        };
        append(tr,'td',row.unit);
        values(row).forEach((value,i) => {
            const cell = append(tr,'td',show(value));
            const series = row.values[i];
            if (!series || byId('rep').value) return;
            const n = Object.keys(series.blocks).length;
            if (n < repetitions) append(cell,'small',n+' of '+repetitions+' blocks');
        });
    }
    detail();
}
function filter() {
    const words = byId('search').value.toLowerCase().trim().split(/\s+/);
    const phase = byId('phase').value, track = byId('track').value;
    selection = rows.filter(r => (!phase || phase === r.phase) && (!track || track === r.track) &&
        words.every(w => [r.phase, r.track, r.scenario, r.metric, r.unit].some(s => s.toLowerCase().includes(w))));
    start = 0;
    page();
}
for (const name of ['phase','track'])
    for (const value of new Set(rows.map(r => r[name]))) byId(name).add(new Option(value));
for (let i=1; i<=repetitions; i++) byId('rep').add(new Option('R'+i,i));
for (const name of ['phase','track','rep','search']) byId(name).oninput = filter;
byId('reset').onclick = () => {
    for (const name of ['phase','track','rep','search']) byId(name).value = '';
    filter();
};
byId('prev').onclick = () => {start -= pageSize; page()};
byId('next').onclick = () => {start += pageSize; page()};

// Only numbers are unquoted. Keep text literal when opened by a spreadsheet.
function csvCell(value) {
    if (value == null) return '';
    if (typeof value === 'number') return String(value);
    const safe = /^\s*[=+@-]|^[\t\r\n]/.test(value) ? "'" + value : value;
    return '"' + safe.replaceAll('"', '""') + '"';
}
byId('csv').onclick = () => {
    const lines = [['Family','Track','Scenario','Metric','Unit','Statistic',
        ...columns().flatMap(c => [c+' lower',c+' upper'])]];
    const statistic = byId('rep').selectedOptions[0].textContent;
    for (const row of selection)
        lines.push([row.phase,row.track,row.scenario,row.metric,row.unit,statistic,
                    ...values(row).flatMap(v => Array.isArray(v) ? v : [v,v])]);
    const csv = lines.map(r => r.map(csvCell).join(',')).join('\r\n')+'\r\n';
    const link = document.createElement('a');
    link.href = URL.createObjectURL(new Blob([csv], {type:'text/csv;charset=utf-8'}));
    link.download = 'vela-bench.csv';
    link.click();
    setTimeout(() => URL.revokeObjectURL(link.href), 10000);
};
window.addEventListener('resize', () => {
    if (curves.length) curve();
    if (traces.length) timeline();
    detail();
});
filter();
"""
