#!/usr/bin/env python3
"""Write report.html next to results.json: a page to browse a benchmark report.

    benchmarks/htmlreport.py build/reports/DATE-COMMIT

The page is one file with the results inside it. It shows geometric means of
every counter against a chosen allocator, every case with its counters, the
latency percentiles, the memory probes and the programs, each as absolute
values or relative to the chosen allocator. run.py calls it after every run.
"""

import json
import sys
from pathlib import Path

CASE_KEYS = ["ns_per_op", "ns_per_op_median", "ns_per_op_spread", "cycles",
             "instructions", "branch_misses", "l1d_misses", "l2_misses",
             "dtlb_misses", "minor_faults", "rss_mb", "peak_rss_mb", "threads",
             "malloc_p50_ns", "malloc_p99_ns", "malloc_p999_ns",
             "malloc_p9999_ns", "malloc_max_ns", "free_p50_ns", "free_p99_ns",
             "free_p999_ns", "free_p9999_ns", "free_max_ns", "timer_ns"]


def compact(results):
    cases = {}
    for case, by_allocator in results["cases"].items():
        cases[case] = {
            a: {k: r[k] for k in CASE_KEYS if k in r}
            for a, r in by_allocator.items()}
    return {
        "meta": results["meta"],
        "cases": cases,
        "pressure": results["pressure"],
        "threads": results["threads"],
        "programs": results["programs"],
    }


def main():
    out = Path(sys.argv[1])
    data = compact(json.loads((out / "results.json").read_text()))
    text = json.dumps(data, separators=(",", ":")).replace("</", "<\\/")
    (out / "report.html").write_text(PAGE.replace("__DATA__", text))
    print(out / "report.html")


PAGE = r"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">
<title>nalloc bench</title>
<link rel="stylesheet" href="https://fonts.googleapis.com/css2?family=IBM+Plex+Mono:wght@400;500&family=IBM+Plex+Sans:wght@400;500;600&display=swap">
<style>
/* Layout: a sticky control bar over tabbed tables; numbers in mono, heat from
   one diverging pair (better/worse than the reference allocator). */
:root {
  --bg: #f4f6f8; --surface: #ffffff; --ink: #18212b; --muted: #596574;
  --line: #dce1e7; --accent: #0a6c75; --accent-ink: #ffffff;
  --good: #1c7d4d; --bad: #b8371f; --soft: #eaeef2;
  --sans: "IBM Plex Sans", system-ui, -apple-system, "Segoe UI", sans-serif;
  --mono: "IBM Plex Mono", ui-monospace, "SF Mono", Menlo, Consolas, monospace;
}
@media (prefers-color-scheme: dark) {
  :root:not([data-theme="light"]) {
    --bg: #12171d; --surface: #1a2129; --ink: #e6eaef; --muted: #97a2b0;
    --line: #2b343e; --accent: #4cc2cc; --accent-ink: #0b1a1c;
    --good: #46bb7d; --bad: #f08068; --soft: #232c36; color-scheme: dark;
  }
}
:root[data-theme="dark"] {
  --bg: #12171d; --surface: #1a2129; --ink: #e6eaef; --muted: #97a2b0;
  --line: #2b343e; --accent: #4cc2cc; --accent-ink: #0b1a1c;
  --good: #46bb7d; --bad: #f08068; --soft: #232c36; color-scheme: dark;
}
* { box-sizing: border-box; }
body { background: var(--bg); color: var(--ink); font: 14px/1.45 var(--sans);
  padding-inline: 16px; padding-block: 0 48px; }
.wrap { max-width: none; }
header.top { padding-block: 22px 12px; display: flex; flex-wrap: wrap;
  gap: 4px 24px; align-items: baseline; }
h1 { font-size: 22px; font-weight: 600; margin: 0; letter-spacing: -0.01em; }
.sub { color: var(--muted); font: 12.5px var(--mono); min-width: 0; overflow-wrap: anywhere; }
.bar { position: sticky; top: env(safe-area-inset-top, 0px); z-index: 5;
  background: var(--bg); border-bottom: 1px solid var(--line);
  padding-block: 10px; display: flex; flex-wrap: wrap; gap: 10px 18px;
  align-items: center; }
.field { display: flex; align-items: center; gap: 8px; min-width: 0; }
.field > label, .lab { font-size: 11.5px; text-transform: uppercase;
  letter-spacing: 0.06em; color: var(--muted); }
select, input[type="search"] { font: 13px var(--sans); color: var(--ink);
  background: var(--surface); border: 1px solid var(--line); border-radius: 4px;
  padding: 5px 8px; min-width: 0; }
select:focus-visible, input:focus-visible, button:focus-visible, summary:focus-visible {
  outline: 2px solid var(--accent); outline-offset: 1px; }
.seg { display: inline-flex; border: 1px solid var(--line); border-radius: 4px; overflow: hidden; }
.seg button, .tabs button, .chip { font: 13px var(--sans); color: var(--ink);
  background: var(--surface); border: 0; padding: 5px 11px; cursor: pointer; }
.seg button + button { border-left: 1px solid var(--line); }
.seg button[aria-pressed="true"], .tabs button[aria-selected="true"], .chip[aria-pressed="true"] {
  background: var(--accent); color: var(--accent-ink); }
.chips { display: flex; flex-wrap: wrap; gap: 6px; }
.chip { border: 1px solid var(--line); border-radius: 12px; padding: 3px 10px; font-size: 12.5px; }
.tabs { display: flex; flex-wrap: wrap; gap: 2px; padding-block: 14px 0; border-bottom: 1px solid var(--line); }
.tabs button { background: transparent; border-radius: 4px 4px 0 0; padding: 8px 14px; font-weight: 500; }
.tabs button[aria-selected="true"] { background: var(--accent); }
section.panel { padding-block: 18px; display: flex; flex-direction: column; gap: 22px; }
h2 { font-size: 15px; font-weight: 600; margin: 0 0 8px; }
p.note { color: var(--muted); margin: 0 0 10px; max-width: 78ch; font-size: 13px; }
.scroll { overflow-x: auto; background: var(--surface); border: 1px solid var(--line); border-radius: 6px; }
html { scrollbar-gutter: stable; }
/* Fixed layout: the first column and every data column keep their width
   whatever numbers a view shows, so nothing moves when the view changes. */
table { border-collapse: collapse; width: 100%; table-layout: fixed; font-variant-numeric: tabular-nums; }
th, td { padding: 6px 12px; text-align: right; white-space: nowrap; overflow: hidden;
  text-overflow: ellipsis; border-bottom: 1px solid var(--line); }
th:first-child, td:first-child { text-align: left; width: var(--first, 24ch); }
table.cases { --first: 46ch; }
td:first-child:not(.name) { white-space: normal; overflow-wrap: anywhere; }
thead th { font-size: 11.5px; text-transform: uppercase; letter-spacing: 0.05em;
  color: var(--muted); font-weight: 500; background: var(--surface); position: sticky; top: 0; }
th.sortable { cursor: pointer; user-select: none; }
th.sortable:hover { color: var(--ink); }
tbody tr:last-child td { border-bottom: 0; }
td.num { font-family: var(--mono); font-size: 12.5px; }
td.name { font-family: var(--mono); font-size: 12.5px; }
td.heat.good { background: color-mix(in srgb, var(--good) calc(var(--p) * 1%), transparent); }
td.heat.bad { background: color-mix(in srgb, var(--bad) calc(var(--p) * 1%), transparent); }
td.ref { color: var(--muted); }
td.best { font-weight: 600; }
tr.case { cursor: pointer; }
tr.case:hover td { background: var(--soft); }
tr.case:hover td.heat { background-clip: padding-box; }
tr.detail > td { background: var(--soft); padding: 12px 16px; }
tr.detail table { background: var(--surface); min-width: 0; }
.muted { color: var(--muted); }
.cols { display: grid; grid-template-columns: repeat(auto-fit, minmax(min(100%, 760px), 1fr)); gap: 22px; }
.cols > div { min-width: 0; }
.groupgm td.name { font-family: var(--sans); font-size: 13px; }
.barcell { position: relative; }
.barcell i { position: absolute; inset: 3px auto 3px 0; background: color-mix(in srgb, var(--accent) 22%, transparent); }
.barcell span { position: relative; }
dl.meta { display: grid; grid-template-columns: max-content minmax(0, 1fr); gap: 4px 18px; margin: 0; font-size: 13px; }
dl.meta dt { color: var(--muted); }
dl.meta dd { margin: 0; font-family: var(--mono); font-size: 12.5px; overflow-wrap: anywhere; }
.count { color: var(--muted); font-size: 12.5px; }
@media (max-width: 640px) { .bar { gap: 8px 12px; } th, td { padding: 6px 8px; } }
@media (prefers-reduced-motion: no-preference) { td.heat { transition: background-color 0.15s; } }
</style>
</head>
<body>
<div class="wrap">
<header class="top">
  <h1>nalloc bench</h1>
  <div class="sub" id="hostline"></div>
</header>
<div class="bar" role="toolbar" aria-label="Report controls">
  <div class="field"><label for="ref">Reference</label><select id="ref"></select></div>
  <div class="field"><span class="lab" id="modelab">Values</span>
    <div class="seg" role="group" aria-labelledby="modelab">
      <button id="m-norm" aria-pressed="true">Normalized</button>
      <button id="m-abs" aria-pressed="false">Absolute</button>
    </div></div>
  <div class="field"><label for="search">Filter</label><input id="search" type="search" placeholder="case name"></div>
  <div class="chips" id="groups" role="group" aria-label="Case groups"></div>
</div>
<nav class="tabs" role="tablist" id="tabs"></nav>
<main id="main"></main>
</div>
<script>
const DATA = __DATA__;
(function () {
"use strict";
const ALLOCS = Object.keys(DATA.cases[Object.keys(DATA.cases)[0]]);
if (ALLOCS.includes("nalloc")) { ALLOCS.splice(ALLOCS.indexOf("nalloc"), 1); ALLOCS.unshift("nalloc"); }
const METRICS = [
  { key: "ns_per_op", label: "Time", unit: "ns/op", kind: "cpu" },
  { key: "cycles", label: "Cycles", unit: "/op", kind: "cpu" },
  { key: "instructions", label: "Instructions", unit: "/op", kind: "cpu" },
  { key: "branch_misses", label: "Branch misses", unit: "/op", kind: "miss" },
  { key: "l1d_misses", label: "L1d misses", unit: "/op", kind: "miss" },
  { key: "l2_misses", label: "L2 misses", unit: "/op", kind: "miss" },
  { key: "dtlb_misses", label: "dTLB misses", unit: "/op", kind: "miss" },
  { key: "minor_faults", label: "Page faults", unit: "/op", kind: "mem" },
  { key: "rss_mb", label: "RSS at end", unit: "MB", kind: "mem" },
  { key: "peak_rss_mb", label: "Peak RSS", unit: "MB", kind: "mem" },
  { key: "worst", label: "Time, worst repetition (max)", unit: "ns/op", kind: "cpu" },
];
const KINDS = { cpu: "CPU", miss: "Cache and branch", mem: "Memory" };
const CASES = Object.keys(DATA.cases).filter(c => c !== "latency");
const state = { ref: ALLOCS[0], mode: "norm", groups: new Set(), search: "", metric: "ns_per_op",
  tab: "summary", sort: { col: null, dir: 1 }, open: new Set(), probe: "wall_s" };

function groupOf(c) {
  const p = c.split("/");
  if (p[0] === "allocation") return "allocation/" + p[1];
  if (/[<]|^map_of|^vectors/.test(p[0])) return "containers";
  if (/^(handoff|producer_consumer|larson|thread_churn|false_sharing)$/.test(p[0])) return "threads";
  return p[0];
}
const GROUPS = [...new Set(CASES.map(groupOf))];
function val(c, a, m) {
  const r = DATA.cases[c] && DATA.cases[c][a];
  if (!r) return NaN;
  if (m === "worst") return r.ns_per_op * (1 + (r.ns_per_op_spread || 0));
  return r[m] === undefined ? NaN : r[m];
}
function visible(c) {
  if (state.groups.size && !state.groups.has(groupOf(c))) return false;
  return !state.search || c.toLowerCase().includes(state.search.toLowerCase());
}
const cur = () => CASES.filter(visible);
function gmean(xs) { return xs.length ? Math.exp(xs.reduce((s, x) => s + Math.log(x), 0) / xs.length) : NaN; }
function sig(x, d) {
  if (!isFinite(x)) return "–";
  if (x === 0) return "0";
  const a = Math.abs(x);
  if (a >= 1e6) return x.toExponential(d - 1).replace("e+", "e");
  if (a >= 1000) return Math.round(x).toLocaleString("en-US");
  return Number(x.toPrecision(d)).toString();
}
const ratioText = r => !isFinite(r) ? "–" : (r === 0 ? "0" : sig(r, 3) + "×");
function esc(s) { return String(s).replace(/[&<>"]/g, c => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c])); }
function ratio(v, r) {
  if (!isFinite(v) || !isFinite(r)) return NaN;
  if (r === 0) return v === 0 ? 1 : NaN;
  return v / r;
}
function attrs(r, extra) {
  // the attributes of a number cell: heat from the ratio to the reference
  const hot = isFinite(r) && r > 0 && Math.abs(r - 1) >= 0.03;
  const cls = ["num", hot ? "heat " + (r < 1 ? "good" : "bad") : "", extra || ""].join(" ").replace(/\s+/g, " ").trim();
  return hot ? `class="${cls}" style="--p:${Math.min(55, Math.abs(Math.log2(r)) * 38).toFixed(0)}"` : `class="${cls}"`;
}
function cell(v, r, extra) {
  // one table cell: a relative value with heat, or an absolute value
  if (state.mode === "norm") return `<td ${attrs(r, extra)}>${ratioText(r)}</td>`;
  return `<td ${attrs(NaN, extra)}>${sig(v, 3)}</td>`;
}

/* ---------- summary ---------- */
function geoRow(m, cases) {
  const out = {};
  const common = cases.filter(c => ALLOCS.every(a => val(c, a, m.key) > 0));
  for (const a of ALLOCS) {
    if (state.mode === "norm") {
      const xs = [];
      for (const c of cases) {
        const v = val(c, a, m.key), r = val(c, state.ref, m.key);
        if (v > 0 && r > 0) xs.push(v / r);
      }
      out[a] = { g: gmean(xs), n: xs.length };
    } else {
      out[a] = { g: gmean(common.map(c => val(c, a, m.key))), n: common.length };
    }
  }
  return out;
}
function geoTable(cases) {
  let h = `<thead><tr><th></th>${ALLOCS.map(a => `<th>${esc(a)}</th>`).join("")}<th>cases</th></tr></thead><tbody>`;
  let lastKind = "";
  for (const m of METRICS) {
    if (m.kind !== lastKind) {
      h += `<tr><td colspan="${ALLOCS.length + 2}" class="lab" style="padding-top:10px">${KINDS[m.kind]}</td></tr>`;
      lastKind = m.kind;
    }
    const row = geoRow(m, cases);
    const ns = ALLOCS.map(a => row[a].n);
    const best = Math.min(...ALLOCS.map(a => row[a].g).filter(isFinite));
    h += `<tr><td>${esc(m.label)} <span class="muted">${esc(m.unit)}</span></td>`;
    for (const a of ALLOCS) {
      const g = row[a].g;
      const isRef = a === state.ref && state.mode === "norm";
      h += state.mode === "norm"
        ? `<td ${attrs(g, (isRef ? "ref " : "") + (g === best ? "best" : ""))}>${ratioText(g)}</td>`
        : `<td ${attrs(NaN, g === best ? "best" : "")}>${sig(g, 3)}</td>`;
    }
    h += `<td class="num muted">${state.mode === "norm" ? Math.min(...ns) + "–" + Math.max(...ns) : ns[0]}</td></tr>`;
  }
  return h + "</tbody>";
}
function winsTable(cases) {
  const wins = {}, near = {};
  ALLOCS.forEach(a => { wins[a] = 0; near[a] = 0; });
  let n = 0;
  for (const c of cases) {
    const vs = ALLOCS.map(a => val(c, a, "ns_per_op"));
    if (!vs.every(isFinite)) continue;
    n++;
    const b = Math.min(...vs);
    ALLOCS.forEach((a, i) => { if (vs[i] === b) wins[a]++; if (vs[i] <= b * 1.03) near[a]++; });
  }
  const mx = Math.max(1, ...ALLOCS.map(a => near[a]));
  return `<thead><tr><th>cases (${n})</th>${ALLOCS.map(a => `<th>${esc(a)}</th>`).join("")}</tr></thead><tbody>
  <tr><td>fastest</td>${ALLOCS.map(a => `<td class="num ${wins[a] === Math.max(...Object.values(wins)) ? "best" : ""}">${wins[a]}</td>`).join("")}</tr>
  <tr><td>within 3% of the fastest</td>${ALLOCS.map(a => `<td class="num barcell"><i style="width:${(100 * near[a] / mx).toFixed(0)}%"></i><span>${near[a]}</span></td>`).join("")}</tr></tbody>`;
}
function groupTable(cases) {
  const gs = [...new Set(cases.map(groupOf))].sort();
  const rows = gs.map(g => {
    const cs = cases.filter(c => groupOf(c) === g);
    const t = geoRow(METRICS[0], cs);
    return `<tr class="groupgm"><td class="name">${esc(g)} <span class="count">${cs.length}</span></td>` +
      ALLOCS.map(a => {
        const g1 = t[a].g;
        return state.mode === "norm"
          ? `<td ${attrs(g1, a === state.ref ? "ref" : "")}>${ratioText(g1)}</td>`
          : `<td ${attrs(NaN)}>${sig(g1, 3)}</td>`;
      }).join("") + "</tr>";
  });
  return `<thead><tr><th>Time by group</th>${ALLOCS.map(a => `<th>${esc(a)}</th>`).join("")}</tr></thead><tbody>${rows.join("")}</tbody>`;
}
function summary() {
  const cases = cur();
  const how = state.mode === "norm"
    ? `Geometric mean of each case's value divided by ${esc(state.ref)}'s value for the same case; below 1× is better than ${esc(state.ref)}. A case counts only where both values are above zero.`
    : `Geometric mean of the absolute values, over the cases where every allocator has a value above zero.`;
  return `<section class="panel">
  <div><h2>Geometric means over ${cases.length} cases</h2><p class="note">${how} Each case comes from its best repetition. The worst-repetition row is the best repetition's time scaled by the spread between its best and worst runs.</p>
  <div class="scroll"><table>${geoTable(cases)}</table></div></div>
  <div class="cols"><div><h2>Winners</h2><div class="scroll"><table>${winsTable(cases)}</table></div></div>
  <div><h2>By group</h2><div class="scroll"><table>${groupTable(cases)}</table></div></div></div></section>`;
}

/* ---------- cases ---------- */
function caseRows() {
  const m = state.metric;
  let cs = cur().map(c => ({ c, vals: ALLOCS.map(a => val(c, a, m)) }));
  const col = state.sort.col;
  if (col !== null) {
    const key = r => col === -1 ? r.c : (state.mode === "norm" ? ratio(r.vals[col], r.vals[ALLOCS.indexOf(state.ref)]) : r.vals[col]);
    cs.sort((x, y) => {
      const a = key(x), b = key(y);
      if (typeof a === "string") return state.sort.dir * a.localeCompare(b);
      return state.sort.dir * ((isFinite(a) ? a : Infinity) - (isFinite(b) ? b : Infinity));
    });
  }
  return cs;
}
function detail(c) {
  let h = `<tr class="detail"><td colspan="${ALLOCS.length + 1}"><div class="scroll"><table><thead><tr><th>${esc(c)}</th>` +
    ALLOCS.map(a => `<th>${esc(a)}</th>`).join("") + `</tr></thead><tbody>`;
  for (const m of METRICS) {
    const rv = val(c, state.ref, m.key);
    h += `<tr><td>${esc(m.label)} <span class="muted">${esc(m.unit)}</span></td>` +
      ALLOCS.map(a => {
        const v = val(c, a, m.key), r = ratio(v, rv);
        return `<td ${attrs(r, a === state.ref ? "ref" : "")}>${state.mode === "norm" ? ratioText(r) : sig(v, 3)}<span class="muted"> ${state.mode === "norm" ? "" : ratioText(r)}</span></td>`;
      }).join("") + "</tr>";
  }
  const th = DATA.cases[c][ALLOCS[0]].threads;
  return h + `</tbody></table></div><p class="note" style="margin-top:8px">${th} thread${th === 1 ? "" : "s"}. Shown: ${state.mode === "norm" ? "relative to " + esc(state.ref) : "absolute, with the ratio to " + esc(state.ref) + " beside it"}.</p></td></tr>`;
}
function cases() {
  const rows = caseRows();
  const mi = METRICS.find(m => m.key === state.metric);
  const si = (c) => state.sort.col === c ? (state.sort.dir > 0 ? " ▲" : " ▼") : "";
  let h = `<section class="panel"><div><div class="field" style="margin-bottom:10px"><label for="metric">Counter</label>
    <select id="metric">${METRICS.map(m => `<option value="${m.key}" ${m.key === state.metric ? "selected" : ""}>${esc(m.label)} (${esc(m.unit)})</option>`).join("")}</select>
    <span class="count">${rows.length} cases. Click a column to sort and a row for every counter.</span></div>
    <div class="scroll"><table class="cases"><thead><tr><th class="sortable" data-col="-1">case${si(-1)}</th>${ALLOCS.map((a, i) => `<th class="sortable" data-col="${i}">${esc(a)}${si(i)}</th>`).join("")}</tr></thead><tbody>`;
  const ri = ALLOCS.indexOf(state.ref);
  for (const r of rows) {
    const best = Math.min(...r.vals.filter(isFinite));
    h += `<tr class="case" data-case="${esc(r.c)}"><td class="name" title="${esc(r.c)}">${esc(r.c)}</td>`;
    r.vals.forEach((v, i) => {
      const rr = ratio(v, r.vals[ri]);
      h += cell(v, rr, (i === ri && state.mode === "norm" ? "ref " : "") + (v === best ? "best" : ""));
    });
    h += "</tr>";
    if (state.open.has(r.c)) h += detail(r.c);
  }
  return h + "</tbody></table></div></div></section>";
}

/* ---------- latency ---------- */
function latency() {
  const L = DATA.cases.latency;
  if (!L) return `<section class="panel"><p class="note">This report has no latency case.</p></section>`;
  const rows = [["p50", "p50"], ["p99", "p99"], ["p99.9", "p999"], ["p99.99", "p9999"], ["max", "max"]];
  const one = op => {
    let h = `<thead><tr><th>${op}</th>${ALLOCS.map(a => `<th>${esc(a)}</th>`).join("")}</tr></thead><tbody>`;
    for (const [lab, k] of rows) {
      const key = `${op}_${k}_ns`, rv = L[state.ref] && L[state.ref][key];
      const vs = ALLOCS.map(a => L[a] ? L[a][key] : NaN), best = Math.min(...vs.filter(isFinite));
      h += `<tr><td>${lab} <span class="muted">ns</span></td>` + ALLOCS.map((a, i) => cell(vs[i], ratio(vs[i], rv), (a === state.ref && state.mode === "norm" ? "ref " : "") + (vs[i] === best ? "best" : ""))).join("") + "</tr>";
    }
    return h + "</tbody>";
  };
  const t = L[ALLOCS[0]].timer_ns;
  const extra = [["Time per operation", "ns_per_op", "ns"], ["Cycles", "cycles", ""], ["Instructions", "instructions", ""], ["Peak RSS", "peak_rss_mb", "MB"]];
  const ex = `<thead><tr><th>whole run</th>${ALLOCS.map(a => `<th>${esc(a)}</th>`).join("")}</tr></thead><tbody>` +
    extra.map(([lab, k, u]) => {
      const rv = L[state.ref][k], vs = ALLOCS.map(a => L[a][k]);
      return `<tr><td>${lab} <span class="muted">${u}</span></td>` + vs.map((v, i) => cell(v, ratio(v, rv), ALLOCS[i] === state.ref && state.mode === "norm" ? "ref" : "")).join("") + "</tr>";
    }).join("") + "</tbody>";
  return `<section class="panel"><div><h2>Latency of each call</h2><p class="note">Every malloc and free of a random replacement among 4,096 objects of 16 B to 4 MiB, timed on its own, so memory freed early is given back during the run. Times include about ${sig(t, 3)} ns of the timer itself.</p>
  <div class="cols"><div class="scroll"><table>${one("malloc")}</table></div><div class="scroll"><table>${one("free")}</table></div></div></div>
  <div class="scroll"><table>${ex}</table></div></section>`;
}

/* ---------- memory probes and programs ---------- */
const PRESSURE = [["wall_s", "wall s"], ["cpu_s", "CPU s"], ["user_s", "user s"], ["sys_s", "system s"], ["faults", "faults"],
  ["resident_per_live", "resident / live"], ["peak_mb", "peak MB"], ["freed_mb", "MB after freeing"], ["later_mb", "MB 300 ms later"]];
const THREADS = [["alive_mb", "MB alive"], ["exited_mb", "MB after exit"], ["later_mb", "MB later"], ["huge_mb", "huge pages MB"]];
function probeTable(title, items, rowsObj, groupLabel) {
  let h = "";
  for (const [key, runs] of Object.entries(rowsObj)) {
    const al = ALLOCS.filter(a => runs[a]);
    h += `<div><h2>${esc(groupLabel(key))}</h2><div class="scroll"><table><thead><tr><th></th>${al.map(a => `<th>${esc(a)}</th>`).join("")}</tr></thead><tbody>`;
    for (const [k, lab] of items) {
      const vs = al.map(a => runs[a][k]), rv = runs[state.ref] ? runs[state.ref][k] : NaN;
      if (vs.every(v => !isFinite(v) || v === 0) && k === "resident_per_live") continue;
      const best = Math.min(...vs.filter(v => isFinite(v) && v > 0));
      h += `<tr><td>${lab}</td>` + vs.map((v, i) => cell(v, ratio(v, rv), (al[i] === state.ref && state.mode === "norm" ? "ref " : "") + (v === best ? "best" : ""))).join("") + "</tr>";
    }
    h += "</tbody></table></div></div>";
  }
  return h;
}
function probes() {
  return `<section class="panel"><p class="note">Pressure probe: threads allocate and free sizes from 16 B to 16 MiB with random lifetimes while the live set cycles between a trough and a peak. Thread probe: threads that each allocate and free batches of small objects, then exit. Lower is better in every row.</p>
  <div class="cols">${probeTable("pressure", PRESSURE, DATA.pressure, k => "Pressure, " + k.split(":")[0] + " thread" + (k.split(":")[0] === "1" ? "" : "s"))}
  ${probeTable("threads", THREADS, DATA.threads, k => "Thread memory, " + k.split(" ")[0] + " threads, batch " + k.split(" ")[1])}</div></section>`;
}
const PROG = [["wall_s", "Wall s"], ["user_s", "User s"], ["sys_s", "System s"], ["peak_mb", "Peak RSS MB"], ["faults", "Page faults"],
  ["instructions", "Instructions"], ["cycles", "Cycles"], ["ipc", "Instructions per cycle"], ["l2_misses", "L2 misses"],
  ["dtlb_misses", "dTLB misses"], ["branch_misses", "Branch misses"], ["dram_fills", "DRAM fills"], ["switches", "Context switches"]];
function programs() {
  const names = Object.keys(DATA.programs);
  const p = state.probe, lab = PROG.find(x => x[0] === p)[1];
  const g = {};
  for (const a of ALLOCS) {
    const xs = [];
    for (const n of names) {
      const v = DATA.programs[n][a] && DATA.programs[n][a][p], r = DATA.programs[n][state.ref] && DATA.programs[n][state.ref][p];
      if (v > 0 && r > 0) xs.push(state.mode === "norm" ? v / r : v);
    }
    g[a] = gmean(xs);
  }
  let h = `<section class="panel"><div class="field"><label for="prog">Counter</label><select id="prog">${PROG.map(x => `<option value="${x[0]}" ${x[0] === p ? "selected" : ""}>${x[1]}</option>`).join("")}</select>
    <span class="count">Real programs run one at a time under each allocator; the best repetition of each.</span></div>
    <div class="scroll"><table><thead><tr><th>${esc(lab)}</th>${ALLOCS.map(a => `<th>${esc(a)}</th>`).join("")}</tr></thead><tbody>`;
  for (const n of names) {
    const vs = ALLOCS.map(a => DATA.programs[n][a] ? DATA.programs[n][a][p] : NaN), rv = DATA.programs[n][state.ref] ? DATA.programs[n][state.ref][p] : NaN;
    const best = Math.min(...vs.filter(v => isFinite(v) && v > 0));
    h += `<tr><td>${esc(n)}</td>` + vs.map((v, i) => cell(v, ratio(v, rv), (ALLOCS[i] === state.ref && state.mode === "norm" ? "ref " : "") + (v === best ? "best" : ""))).join("") + "</tr>";
  }
  h += `<tr><td><b>geometric mean</b></td>` + ALLOCS.map(a => state.mode === "norm"
    ? `<td ${attrs(g[a], a === state.ref ? "ref" : "")}>${ratioText(g[a])}</td>` : `<td ${attrs(NaN)}>${sig(g[a], 3)}</td>`).join("") + "</tr>";
  return h + "</tbody></table></div></section>";
}

/* ---------- host ---------- */
function host() {
  const m = DATA.meta;
  const al = Object.entries(m.allocators).map(([n, a]) => `<tr><td>${esc(n)}</td><td class="name" style="white-space:normal;overflow-wrap:anywhere">${esc(a.path)}</td><td class="num">${esc((a.sha256 || "").slice(0, 12))}</td><td>${esc(a.package || "")}</td></tr>`).join("");
  return `<section class="panel"><div><h2>Run</h2><dl class="meta">
   <dt>date</dt><dd>${esc(m.date)}</dd><dt>nalloc commit</dt><dd>${esc(m.commit)}${m.dirty ? " (working tree changed)" : ""}</dd>
   <dt>cpu</dt><dd>${esc(m.cpu)}, ${m.cpu_count} threads</dd><dt>kernel</dt><dd>${esc(m.kernel)}</dd>
   <dt>repetitions</dt><dd>${m.repetitions}, at least ${esc(m.min_time)} each</dd><dt>scheduling</dt><dd>${m.serial ? "one run at a time" : "side by side on separate cores"}</dd></dl></div>
   <div><h2>Allocators</h2><div class="scroll"><table><thead><tr><th>name</th><th>library</th><th>sha256</th><th>package</th></tr></thead><tbody>${al}</tbody></table></div></div>
   <p class="note">Every case runs in a fresh process for each allocator, selected by LD_PRELOAD. Per-operation counters are user-mode and summed over threads. A case's numbers come from its best repetition; the worst-repetition time (max) scales that by the spread across repetitions.</p></section>`;
}

/* ---------- wiring ---------- */
const TABS = [["summary", "Summary", summary], ["cases", "Cases", cases], ["latency", "Latency", latency],
  ["memory", "Memory probes", probes], ["programs", "Programs", programs], ["host", "Run", host]];
function fit() {
  // a table is never narrower than its columns need; the page scrolls it sideways instead
  document.querySelectorAll("#main table").forEach(t => {
    const head = t.querySelector("thead tr");
    if (head && !t.closest("tr.detail table, td table")) t.style.minWidth = `calc(var(--first, 24ch) + ${head.children.length - 1} * 6.4rem)`;
  });
}
function render() {
  document.getElementById("tabs").innerHTML = TABS.map(t => `<button role="tab" data-tab="${t[0]}" aria-selected="${t[0] === state.tab}">${t[1]}</button>`).join("");
  document.getElementById("main").innerHTML = TABS.find(t => t[0] === state.tab)[2]();
  fit();
  document.getElementById("m-norm").setAttribute("aria-pressed", state.mode === "norm");
  document.getElementById("m-abs").setAttribute("aria-pressed", state.mode === "abs");
  document.querySelectorAll(".chip").forEach(c => c.setAttribute("aria-pressed", state.groups.has(c.dataset.g)));
}
function save() { try { localStorage.setItem("nalloc-bench", JSON.stringify({ ref: state.ref, mode: state.mode, metric: state.metric })); } catch (e) {} }
function load() {
  try {
    const s = JSON.parse(localStorage.getItem("nalloc-bench") || "{}");
    if (ALLOCS.includes(s.ref)) state.ref = s.ref;
    if (s.mode === "abs" || s.mode === "norm") state.mode = s.mode;
    if (METRICS.some(m => m.key === s.metric)) state.metric = s.metric;
  } catch (e) {}
  const h = location.hash.slice(1);
  if (TABS.some(t => t[0] === h)) state.tab = h;
}
function init() {
  load();
  const m = DATA.meta;
  document.getElementById("hostline").textContent = `${m.date} · commit ${m.commit}${m.dirty ? "+" : ""} · ${m.cpu}`;
  const ref = document.getElementById("ref");
  ref.innerHTML = ALLOCS.map(a => `<option ${a === state.ref ? "selected" : ""}>${esc(a)}</option>`).join("");
  ref.onchange = () => { state.ref = ref.value; save(); render(); };
  document.getElementById("m-norm").onclick = () => { state.mode = "norm"; save(); render(); };
  document.getElementById("m-abs").onclick = () => { state.mode = "abs"; save(); render(); };
  document.getElementById("search").oninput = e => { state.search = e.target.value; render(); };
  document.getElementById("groups").innerHTML = GROUPS.sort().map(g => `<button class="chip" data-g="${esc(g)}" aria-pressed="false">${esc(g)}</button>`).join("");
  document.getElementById("groups").onclick = e => {
    const g = e.target.dataset && e.target.dataset.g;
    if (!g) return;
    state.groups.has(g) ? state.groups.delete(g) : state.groups.add(g);
    render();
  };
  document.getElementById("tabs").onclick = e => {
    const t = e.target.dataset && e.target.dataset.tab;
    if (t) { state.tab = t; try { history.replaceState(null, "", "#" + t); } catch (x) {} render(); }
  };
  document.getElementById("main").addEventListener("click", e => {
    const th = e.target.closest("th.sortable");
    if (th) {
      const c = +th.dataset.col;
      state.sort = state.sort.col === c ? { col: c, dir: -state.sort.dir } : { col: c, dir: 1 };
      return render();
    }
    const tr = e.target.closest("tr.case");
    if (tr) { const c = tr.dataset.case; state.open.has(c) ? state.open.delete(c) : state.open.add(c); render(); }
  });
  document.getElementById("main").addEventListener("change", e => {
    if (e.target.id === "metric") { state.metric = e.target.value; save(); render(); }
    if (e.target.id === "prog") { state.probe = e.target.value; render(); }
  });
  render();
}
init();
})();
</script>
</body>
</html>
"""

if __name__ == "__main__":
    main()
