# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Shared inline styles for portable HTML, including the installed CLI."""

import html


def _e(value):
    return html.escape(str(value), quote=True)


def _number(value, *, places=3):
    if value is None:
        return "—"
    if isinstance(value, (tuple, list)):
        return "[" + ", ".join(_number(v, places=places) for v in value) + "]"
    if places == 2 and 0 < abs(value) < .01:
        return f"{value:.2g}"
    if 0 < abs(value) < .001:
        return f"{value:.{places+1}g}"
    return f"{value:,.{places}f}".rstrip("0").rstrip(".")


def _comparison_places(*measurements, minimum=3):
    """Keep distinct measurements and interval endpoints distinguishable after rounding."""
    values = {v for side in measurements for v in (side if isinstance(side, (list, tuple)) else (side,))}
    for places in (minimum, 6, 9, 12, 15, 18):
        if len({_number(v, places=places) for v in values}) == len(values):
            return places
    return 21


def _comparison_numbers(*values):
    places = _comparison_places(*values)
    return tuple(_number(value, places=places) for value in values)


def _table(headings, rows):
    return ('<div class="scroll"><table><thead><tr>' +
            "".join(f'<th scope="col">{_e(label)}</th>' for label in headings) + "</tr></thead><tbody>" +
            "".join("<tr>" + "".join(f"<td>{_e(cell)}</td>" for cell in row) + "</tr>" for row in rows) +
            "</tbody></table></div>")


STYLE = """
*{box-sizing:border-box}
[hidden]{display:none!important}
:root{--ink:#172e35;--muted:#4e656a;--line:#dbe4e2;--v:#00745e;--p:#365bb3;--pale:#e7f4ed}
body{max-width:80rem;margin:auto;padding:0 clamp(14px,4vw,48px) 4rem;color:var(--ink);background:#f6f7f3;
 font:16px/1.53 system-ui,sans-serif;font-variant-numeric:tabular-nums;overflow-wrap:anywhere}
h1,h2,h3{line-height:1.13;text-wrap:balance;letter-spacing:-.036em;margin:0 0 .85rem}
h1{font-size:clamp(2rem,4.6vw,4.2rem);letter-spacing:-.054em}h2{font-size:clamp(1.6rem,3vw,2.4rem);margin-top:2.4rem}
h3{font-size:1.16rem;letter-spacing:-.02em}p{margin:.5rem 0;max-width:88ch}
a,.vt{color:var(--v)}.pt{color:var(--p)}a{text-underline-offset:.2em}
.small,small,figcaption,.run{font-size:.875rem;color:var(--muted)}
.run,pre{font: .84rem/1.5 ui-monospace,monospace;white-space:pre-wrap}
.lead{font-size:1.125rem}.eyebrow{font-size:.76rem;letter-spacing:.105em;text-transform:uppercase;
 color:var(--v);font-weight:680;margin-bottom:.6rem}.eyebrow+h2{margin-top:0}
.brand,.row,nav{display:flex;align-items:center;gap:.8rem;flex-wrap:wrap}
.brand,.row{justify-content:space-between}.brand{min-height:4.6rem;padding:.75rem 0;font-weight:650}
.brand a{display:flex;align-items:center;gap:.6rem;text-decoration:none;color:var(--ink)}
.brand svg{height:2rem;width:2rem}.brand span{font-size:.85rem;color:var(--muted);font-weight:500}
header{padding:clamp(1.25rem,3vw,2.5rem);border-radius:1.15rem;color:white;background:#132e35}
header p,header .run,header .small{color:#d8e9e7}header .eyebrow{color:#89e1bf}
.meta{border-top:1px solid #416068;margin-top:1.3rem;padding-top:1rem;font-size:.88rem;color:#deeeec}
nav{padding:.95rem 0;border-bottom:1px solid var(--line);margin-bottom:1rem;font-size:.91rem;gap:.5rem 1rem}
nav a{text-decoration:none;color:var(--ink);font-weight:570}nav a:hover{text-decoration:underline}
nav a.action{color:white;background:var(--v);border-radius:.5rem;margin-left:auto;padding:.45rem .8rem}
:focus-visible{outline:3px solid #d88a30;outline-offset:3px}
section{margin-top:2.6rem;scroll-margin-top:1.5rem}
.grid,.charts,.findings{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:1rem;margin:1rem 0}
.card,.chart,details,.finding{border:1px solid var(--line);border-radius:1rem;background:white;
 padding:clamp(.95rem,2vw,1.45rem);margin:1rem 0;min-width:0}
.grid>.card,.chart,.finding{margin:0}.finding h3{margin-bottom:.4rem}.finding p{margin:0;color:#43595e}
.charts{grid-template-columns:repeat(auto-fit,minmax(min(100%,16rem),1fr))}
.chart b{display:block;color:var(--muted);font-size:.86rem;margin-bottom:.8rem}
.chart div{display:flex;align-items:center;gap:.45rem;justify-content:space-between;font-size:.87rem}
.chart strong{font-size:1.07rem;letter-spacing:-.03em;white-space:nowrap}.chart span{min-width:3rem}
meter{appearance:none;width:100%;min-width:1rem;height:.6rem;border:0;border-radius:1rem;overflow:hidden;background:var(--line)}
meter::-webkit-meter-bar{height:100%;border:0;background:var(--line)}
meter::-webkit-meter-optimum-value{background:currentColor}
meter::-moz-meter-bar{background:currentColor}
summary{cursor:pointer;font-weight:640}summary::marker{color:var(--v)}details[open] summary{margin-bottom:1rem}
.warn,.ok{padding:.85rem 1rem;border-radius:.6rem;font-size:.92rem;max-width:none}
.warn{background:#ffefd6;color:#783c0e}.ok{background:var(--pale);color:#075945}
.scroll{overflow:auto;max-height:40rem;margin:.75rem 0;max-width:100%}
.finding :is(th,td){overflow-wrap:normal}.full .scroll{max-height:none}
table{border-collapse:separate;border-spacing:0;font-size:.89rem;width:100%;background:white}
th,td{padding:.65rem .62rem;text-align:left;vertical-align:middle;border-bottom:1px solid #e4ebe9}
th{background:#e5efeb;color:#27484d;position:sticky;top:0;font-size:.81rem;z-index:1}
td{min-width:4rem}td:first-child{min-width:6rem}tr:hover td{background:#f5faf7}
.card h2:first-child{margin-top:0}.card td{min-width:5rem}
.hero{display:flex;align-items:center;justify-content:space-between;gap:1.6rem;flex-wrap:wrap}
.hero aside{flex:1;min-width:min(100%,17rem);max-width:22rem;background:#20434a;padding:1rem 1.3rem;border-radius:.9rem}
.hero b{color:#88f5cf;font-size:1.4rem;letter-spacing:-.03em}.hero .row{margin-top:.35rem}
details table{width:max-content;min-width:100%}details td{max-width:23rem}
footer{padding-top:2rem;text-align:right}
@media(max-width:735px){.grid,.findings{grid-template-columns:1fr}nav a.action{margin-left:0}}
@media print{
 body{background:white;padding:0;font-size:10pt}nav,footer,.brand span{display:none}
 header{background:white;border:1px solid var(--line)}header,header p,header .eyebrow,header .meta,header .run,header .small,.hero b{color:black}
 .hero aside{background:white;padding:0}
 h2,h3{break-after:avoid}.chart,.card,.finding,tr,svg{break-inside:avoid}
 .scroll{max-height:none;overflow:visible}table,details table{table-layout:fixed;width:100%;font-size:7pt}
 th,td,.card td{position:static;font-size:inherit;min-width:0;padding:2pt}details{padding:.5rem}
}
"""
