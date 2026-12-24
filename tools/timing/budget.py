#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Timing budget of the C64 bus with the replacement parts (#241).

Reads the figures from budget.toml, works out the slack of every path for
PAL and NTSC at 100 % and 110 % speed, and writes the report
hardware/main-board/bus-timing.md. Change a figure in budget.toml (for
example after the iCE40 measurements, #225) and run this again.

  tools/timing/budget.py            write the report
  tools/timing/budget.py --check    exit 1 if the report is out of date
  tools/timing/budget.py --summary  print the flagged paths

Times are intervals [min, max] in ns. A path's slack is an expression of
parameters and events; its minimum over all corners is the slack reported.
Needs Python 3.11 or later (tomllib), nothing else.
"""

import argparse
import ast
import re
import sys
import tomllib
from dataclasses import dataclass
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
DATA = HERE / "budget.toml"
REPORT = ROOT / "hardware" / "main-board" / "bus-timing.md"

FLAG_KINDS = ("assumption",)
KIND_ORDER = ("datasheet", "model", "bench", "firmware", "literature", "assumption")


@dataclass(frozen=True)
class Iv:
    """A closed interval of times in ns."""

    lo: float
    hi: float

    def __add__(self, o):
        o = iv(o)
        return Iv(self.lo + o.lo, self.hi + o.hi)

    __radd__ = __add__

    def __sub__(self, o):
        o = iv(o)
        return Iv(self.lo - o.hi, self.hi - o.lo)

    def __rsub__(self, o):
        return iv(o) - self

    def __neg__(self):
        return Iv(-self.hi, -self.lo)

    def __mul__(self, k):
        if isinstance(k, Iv):
            raise TypeError("only a constant may scale an interval")
        return Iv(self.lo * k, self.hi * k) if k >= 0 else Iv(self.hi * k, self.lo * k)

    __rmul__ = __mul__


def iv(x):
    return x if isinstance(x, Iv) else Iv(float(x), float(x))


def iv_max(*xs):
    xs = [iv(x) for x in xs]
    return Iv(max(x.lo for x in xs), max(x.hi for x in xs))


def iv_min(*xs):
    xs = [iv(x) for x in xs]
    return Iv(min(x.lo for x in xs), min(x.hi for x in xs))


class Model:
    def __init__(self, data):
        self.d = data
        self.params = data["param"]
        self.events = data.get("event", {})
        self.paths = data.get("path", [])
        self.cycles = data.get("cycle", [])
        self.conds = data["condition"]
        self.margin = data["report"]["margin"]
        self.sources = data.get("source", {})
        clock = data["clock"]
        self.ref_cycle = clock["ref_cycle"]
        self.cycle_ns = {c["id"]: 8000.0 / clock["dot_mhz"][c["std"]] / c["speed"] for c in self.conds}
        self._parsed = {}
        self._check()

    # -- expressions ---------------------------------------------------------

    def parse(self, expr):
        if expr not in self._parsed:
            tree = ast.parse(expr.replace(".", "__"), mode="eval")
            for node in ast.walk(tree):
                ok = isinstance(
                    node,
                    (ast.Expression, ast.BinOp, ast.UnaryOp, ast.Call, ast.Name, ast.Constant,
                     ast.Add, ast.Sub, ast.Mult, ast.USub, ast.Load),
                )
                if not ok:
                    raise ValueError(f"not allowed in an expression: {ast.dump(node)} in {expr!r}")
                if isinstance(node, ast.Call) and not (
                    isinstance(node.func, ast.Name) and node.func.id in ("max", "min")
                ):
                    raise ValueError(f"only max() and min() may be called: {expr!r}")
            self._parsed[expr] = tree
        return self._parsed[expr]

    def names(self, expr):
        """Parameter names an expression uses, through the events."""
        out = []
        for node in ast.walk(self.parse(expr)):
            if isinstance(node, ast.Name) and node.id not in ("max", "min", "cycle"):
                name = node.id.replace("__", ".")
                if name in self.events:
                    out += [n for n in self.names(self.events[name]) if n not in out]
                elif name not in out:
                    out.append(name)
        return out

    def value(self, name, cond):
        p = self.params[name]
        if "at" in p:
            a = p["at"][cond["id"]]
            v = Iv(float(a[0]), float(a[1])) if isinstance(a, list) else iv(a)
        elif "value" in p:
            v = iv(p["value"])
        else:
            v = Iv(float(p["min"]), float(p["max"]))
        if p.get("scale") == "cycle":
            v = v * (self.cycle_ns[cond["id"]] / self.ref_cycle)
        return v

    def eval(self, expr, cond, _depth=0):
        if _depth > 20:
            raise ValueError(f"events nest too deep at {expr!r}")

        def ev(node):
            if isinstance(node, ast.Expression):
                return ev(node.body)
            if isinstance(node, ast.Constant):
                return iv(node.value)
            if isinstance(node, ast.Name):
                if node.id == "cycle":
                    return iv(self.cycle_ns[cond["id"]])  # one cycle exactly: the next PHI0 fall
                name = node.id.replace("__", ".")
                if name in self.events:
                    return self.eval(self.events[name], cond, _depth + 1)
                if name in self.params:
                    return self.value(name, cond)
                raise KeyError(f"unknown name {name!r} in {expr!r}")
            if isinstance(node, ast.UnaryOp):
                return -ev(node.operand)
            if isinstance(node, ast.BinOp):
                a, b = ev(node.left), ev(node.right)
                if isinstance(node.op, ast.Add):
                    return a + b
                if isinstance(node.op, ast.Sub):
                    return a - b
                if isinstance(node.op, ast.Mult):
                    if a.lo == a.hi:
                        return b * a.lo
                    if b.lo == b.hi:
                        return a * b.lo
                    raise ValueError(f"product of two intervals in {expr!r}")
            if isinstance(node, ast.Call):
                args = [ev(a) for a in node.args]
                return iv_max(*args) if node.func.id == "max" else iv_min(*args)
            raise ValueError(f"cannot evaluate {ast.dump(node)}")

        return ev(self.parse(expr))

    def _check(self):
        for name, p in self.params.items():
            for key in ("kind", "source", "desc"):
                if key not in p:
                    raise ValueError(f"parameter {name} has no {key}")
            if p["kind"] not in KIND_ORDER:
                raise ValueError(f"parameter {name}: unknown kind {p['kind']}")
            if p["source"] not in self.sources:
                raise ValueError(f"parameter {name}: unknown source {p['source']}")
            if "at" in p and set(p["at"]) != {c["id"] for c in self.conds}:
                raise ValueError(f"parameter {name}: `at` must name every condition")
        for path in self.paths:
            expr = path.get("value") if path.get("kind") == "info" else path.get("slack")
            if not expr:
                raise ValueError(f"path {path['id']} has no expression")
            for c in self.conds:
                self.eval(expr, c)
        for cyc in self.cycles:
            for _, expr in cyc["events"]:
                for c in self.conds:
                    self.eval(expr, c)

    # -- results ---------------------------------------------------------------

    def results(self):
        out = []
        for path in self.paths:
            kind = path.get("kind", "setup")
            expr = path["value"] if kind == "info" else path["slack"]
            vals = {c["id"]: self.eval(expr, c) for c in self.conds}
            used = self.names(expr)
            kinds = sorted({self.params[n]["kind"] for n in used}, key=KIND_ORDER.index)
            assumed = [n for n in used if self.params[n]["kind"] in FLAG_KINDS]
            worst = min(v.lo for v in vals.values())
            flags = []
            if kind != "info":
                if worst < 0:
                    flags.append("negative")
                elif worst < self.margin:
                    flags.append("tight")
                if assumed:
                    flags.append("assumption")
            out.append(dict(path=path, kind=kind, vals=vals, used=used, kinds=kinds,
                            assumed=assumed, worst=worst, flags=flags))
        return out


# -- report --------------------------------------------------------------------


def fmt(x):
    return f"{x:.1f}"


def cell(r, cid):
    v = r["vals"][cid]
    if r["kind"] == "info":
        return f"{fmt(v.lo)} to {fmt(v.hi)}"
    return fmt(v.lo)


def flag_text(r):
    words = {"negative": "**below 0**", "tight": "**under {m} ns**", "assumption": "assumption"}
    return ", ".join(words[f] for f in r["flags"]).replace("{m}", "10")


def anchor(text):
    return re.sub(r"[^a-z0-9 -]", "", text.lower()).replace(" ", "-")


def timeline(model, cyc, cond, width=72):
    span = model.cycle_ns[cond["id"]]
    pts = [(label, model.eval(expr, cond)) for label, expr in cyc["events"]]
    ns_per_col = span / width
    lw = max(len(lbl) for lbl, _ in pts) + 2
    head = " " * lw + "0" + " " * (width // 2 - 1) + f"{span / 2:.0f}".ljust(width // 2) + f"{span:.0f} ns"
    rows = [head, " " * lw + "|" + "-" * (width - 1) + "|"]
    for label, v in pts:
        a = int(round(v.lo / ns_per_col))
        b = int(round(v.hi / ns_per_col))
        a = max(0, min(width, a))
        b = max(a, min(width, b))
        bar = [" "] * (width + 1)
        for i in range(a, b + 1):
            bar[i] = "="
        bar[a] = "["
        bar[b] = "]" if b > a else "|"
        rng = fmt(v.lo) if v.lo == v.hi else f"{fmt(v.lo)} to {fmt(v.hi)}"
        rows.append(label.ljust(lw) + "".join(bar).rstrip() + "  " + rng)
    return "\n".join(rows)


def measurements(model, res):
    """`measure` texts of flagged paths and of the parameters they use, by issue."""
    by_issue = {}
    seen = set()

    def add(text, why):
        for m in re.finditer(r"(#\d+(?: and #\d+)?): (.+?)(?=; #\d+(?: and #\d+)?: |$)", text.strip()):
            issues, what = m.group(1), m.group(2).strip().rstrip(".") + "."
            what = what[0].upper() + what[1:]
            for issue in re.findall(r"#\d+", issues):
                key = (issue, what)
                if key in seen:
                    by_issue[issue][what].add(why)
                    continue
                seen.add(key)
                by_issue.setdefault(issue, {}).setdefault(what, set()).add(why)

    for r in res:
        if not r["flags"]:
            continue
        if "measure" in r["path"]:
            add(r["path"]["measure"], r["path"]["id"])
        for n in r["used"]:
            if "measure" in model.params[n]:
                add(model.params[n]["measure"], r["path"]["id"])
    return by_issue


ISSUE_NAMES = {
    "#158": "Main board bring-up (#158)",
    "#225": "iCE40 test board (#225)",
    "#159": "U1401 and CIA bench (#159), no new hardware",
}


def report(model):
    res = model.results()
    conds = model.conds
    L = []
    w = L.append
    w("<!-- Generated by tools/timing/budget.py from tools/timing/budget.toml; do not edit. -->")
    w("")
    w("# Bus timing budget")
    w("")
    w("The timing of the C64 bus with the replacement parts, path by path, for")
    w("PAL (8565) and NTSC (8562) at 100 % and at the 110 % margin the bench uses")
    w("(#241). It combines the MOS data sheets, the iCE40 timing model of U301")
    w("(#93), the 74LVC data sheets and the bench measurements of U1401 and the")
    w("CIA controllers (#159, #182 to #184).")
    w("")
    w("Regenerate it after changing a figure in")
    w("[`tools/timing/budget.toml`](../../tools/timing/budget.toml):")
    w("")
    w("```sh")
    w("tools/timing/budget.py")
    w("```")
    w("")
    w("## How to read it")
    w("")
    w("- **Slack** is the time left over in the worst corner, in ns: every")
    w("  delay at its own worst end. Corners that cannot occur together (for")
    w("  example the fastest and the slowest path in one iCE40) are combined")
    w("  anyway, so the slack is pessimistic.")
    w("- **Speed:** the VIC-II's clock-derived times (`PHI0` high and low, `~RAS`,")
    w("  `~CAS`, `BA`) scale with the cycle time; gate and access delays do not,")
    w("  as on the bench. 110 % is a margin test, not a real operating point.")
    w("- **The VIC-II figures are the 6567's** (NTSC), scaled to the PAL cycle; the")
    w("  856x has no published AC table. The 8500 is taken to have the 6510's")
    w("  timing.")
    w(f"- **Flags:** a path is flagged when its slack is under {model.margin} ns, or when it")
    w("  rests on a figure marked `assumption` in the data. \"Rests on\" lists the")
    w("  kinds of figures in the path: datasheet, model (iCE40), bench, firmware,")
    w("  literature (measured by others on original boards), assumption.")
    w("- **Hold paths and the bus charge:** several hold times of the 6510 and the")
    w("  VIC-II are not met on paper, on the original board either. They work")
    w("  because nothing drives the data bus right after a read or write, and the")
    w("  bus keeps its level for far longer than these few ns (the open bus that")
    w("  emulators model). These paths are listed, not treated as faults.")
    w("")
    w("| Condition | Cycle | Scale of the VIC-II times |")
    w("| --------- | ----: | ------------------------: |")
    for c in conds:
        w(f"| {c['name']} | {fmt(model.cycle_ns[c['id']])} ns | {model.cycle_ns[c['id']] / model.ref_cycle:.3f} |")
    w("")

    flagged = [r for r in res if r["flags"]]
    w("## Flagged paths")
    w("")
    first = conds[0]
    w(f"Sorted by the worst slack over all conditions; {first['name']} is the board's")
    w("own operating point.")
    w("")
    w(f"| Path | {first['name']} | Worst | Flags | Assumptions |")
    w("| ---- | ----: | ----: | ----- | ----------- |")
    for r in sorted(flagged, key=lambda r: r["worst"]):
        p = r["path"]
        w(f"| [{p['name']}](#{p['id']}) | {fmt(r['vals'][first['id']].lo)} | {fmt(r['worst'])} | {flag_text(r)} | "
          f"{', '.join('`' + a + '`' for a in r['assumed']) or '-'} |")
    w("")

    w("## Cycles")
    w("")
    ref = conds[0]
    w(f"Time lines for {ref['name']}, in ns from the `PHI0` fall (the start of")
    w("phase 1). A bar spans the earliest to the latest time of an event.")
    w("Events in phase 2 count from the `PHI0` rise, and those at its end from")
    w("the next `PHI0` fall, one cycle after the start, as the paths do; the")
    w("bars of the `PHI0` rise and of what follows it are wide because the")
    w("data sheet gives the high and the low time of `PHI0` as ranges whose sum")
    w("is always one cycle. `PHI2` falls after the cycle's end by its lag.")
    w("")
    for cyc in model.cycles:
        w(f"### {cyc['name']}")
        w("")
        if cyc.get("text"):
            w(cyc["text"])
            w("")
        w("```text")
        w(timeline(model, cyc, ref))
        w("```")
        w("")

    w("## Paths")
    w("")
    groups = []
    for r in res:
        g = r["path"]["group"]
        if g not in groups:
            groups.append(g)
    head = "| Path | " + " | ".join(c["name"] for c in conds) + " | Rests on | Flags |"
    sep = "| ---- | " + " | ".join("----:" for _ in conds) + " | -------- | ----- |"
    for g in groups:
        w(f"### {g}")
        w("")
        w(head)
        w(sep)
        rows = [r for r in res if r["path"]["group"] == g]
        for r in rows:
            p = r["path"]
            name = p["name"] + (" (time, not slack)" if r["kind"] == "info" else "")
            if r["kind"] == "hold":
                name += " (hold)"
            w(f"| <a id=\"{p['id']}\"></a>{name} | " + " | ".join(cell(r, c["id"]) for c in conds)
              + f" | {', '.join(r['kinds'])} | {flag_text(r) or '-'} |")
        w("")
        for r in rows:
            p = r["path"]
            expr = p["value"] if r["kind"] == "info" else p["slack"]
            w(f"- **{p['id']}:** `{expr}`." + (f" {p['note']}" if p.get("note") else ""))
        w("")

    w("## What to measure")
    w("")
    w("From the flagged paths and the figures they rest on. The path ids in")
    w("brackets link to the tables above.")
    w("")
    meas = measurements(model, res)
    for issue in sorted(meas, key=lambda i: list(ISSUE_NAMES).index(i) if i in ISSUE_NAMES else 99):
        w(f"### {ISSUE_NAMES.get(issue, issue)}")
        w("")
        for what, whys in meas[issue].items():
            refs = ", ".join(f"[{x}](#{x})" for x in sorted(whys))
            w(f"- {what} ({refs})")
        w("")

    w("## Figures")
    w("")
    w("| Name | Min | Max | Scaled | Kind | Source | Meaning |")
    w("| ---- | --: | --: | :----: | ---- | ------ | ------- |")
    for name, p in model.params.items():
        if "at" in p:
            vals = [x for a in p["at"].values() for x in (a if isinstance(a, list) else [a])]
            lo, hi = min(vals), max(vals)
            mn, mx = fmt(lo), fmt(hi)
        elif "value" in p:
            mn = mx = fmt(p["value"])
        else:
            mn, mx = fmt(p["min"]), fmt(p["max"])
        w(f"| `{name}` | {mn} | {mx} | {'yes' if p.get('scale') == 'cycle' else ''} | {p['kind']} | "
          f"[{p['source']}](#sources) | {p['desc']} |")
    w("")
    w("Figures with `at` differ per condition; the table shows their range.")
    w("")
    w("## Sources")
    w("")
    for key, text in model.sources.items():
        w(f"- `{key}`: {text}")
    w("")
    return "\n".join(L)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--data", type=Path, default=DATA)
    ap.add_argument("-o", "--output", type=Path, default=REPORT)
    ap.add_argument("--check", action="store_true", help="exit 1 if the report is out of date")
    ap.add_argument("--summary", action="store_true", help="print the flagged paths")
    a = ap.parse_args()
    with open(a.data, "rb") as f:
        model = Model(tomllib.load(f))
    text = report(model)
    if a.summary:
        for r in sorted(model.results(), key=lambda r: r["worst"]):
            if r["flags"]:
                print(f"{r['worst']:8.1f}  {r['path']['id']:16s} {', '.join(r['flags'])}")
    if a.check:
        old = a.output.read_text() if a.output.exists() else ""
        if old != text:
            print(f"{a.output} is out of date; run {Path(sys.argv[0]).name}", file=sys.stderr)
            return 1
        return 0
    if not a.summary:
        a.output.write_text(text)
        print(f"wrote {a.output}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
