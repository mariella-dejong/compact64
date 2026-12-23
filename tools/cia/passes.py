#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Reads the pass trace of a CIA controller's tuning build (DEFS=CIA_BUS_TRACE=1,
DUT command `trace`: one `tr` line per pass, see cia_bus.h) and shows where
the time of a pass goes, in clocks of the DUT (DWT cycle counts).

  passes.py trace.txt [--hz 300e6] [--worst 20]

The file may hold several `trace` dumps (each ends with `end`): each is one
batch, taken on its own (the DWT counts wrap every 14.3 s at 300 MHz), and
the figures are over all of them.

Times are from the PHI2 rise, as the pass that waited for its rise word saw
it (CIA_TR_WAITED: the start is a few clocks after the rise); for a pass that
did not wait (it was behind), the rise is that of the last pass that waited
plus whole cycles. The cycle is the median time between the starts of two
passes in a row that both waited. Lines of the older 7-word format (before
the access word's time was traced) are read too, without those columns.
"""

import argparse
import statistics
import sys

WAITED, HAD_A, EARLY, WAITED_A, ICR_LATE = 0x1, 0x2, 0x4, 0x8, 0x10
FOUND_A, WHY_CNT, WHY_FLAG, WHY_RELOAD = 0x20, 0x40, 0x80, 0x100
HOW_TAGS = ((WAITED, "waited"), (HAD_A, "had_a"), (EARLY, "early"), (WAITED_A, "waited_a"), (ICR_LATE, "icr_late"),
            (FOUND_A, "found_a"), (WHY_CNT, "cnt"), (WHY_FLAG, "flag"), (WHY_RELOAD, "reload"))
F_FELL, F_LEVELS, F_BEHIND, F_SERIAL, F_RELOAD = 1 << 27, 1 << 28, 1 << 29, 1 << 30, 1 << 31


def read(path):
    """The batches of the file: lists of passes, in the order of the trace
    (which is the order of the passes)."""
    batches, rows = [], []
    with open(path, errors="replace") as f:
        for line in f:
            p = line.split()
            if p and p[0] == "end":
                if rows:
                    batches.append(rows)
                rows = []
                continue
            if not p or p[0] != "tr" or len(p) < 8:
                continue
            v = [int(p[1]), int(p[2]), int(p[3], 16)] + [int(x) for x in p[4:8]]
            if len(p) >= 11:
                v += [int(p[8]), int(p[9]), int(p[10], 16)]
            else:
                v += [None, None, None]
            r = dict(start=v[0], ready=v[1], flags=v[2], clock=v[3], pins=v[4], fall_wait=v[5], end=v[6],
                     clock_begins=v[7], a_in=v[8], how=v[9])
            if r["start"] == 0 and r["end"] == 0:
                continue  # not written in this batch
            rows.append(r)
    if rows:
        batches.append(rows)
    return batches


def wrap(x):
    return x & 0xFFFFFFFF


def diff(a, b):
    """a - b of two DWT counts, signed."""
    d = wrap(a - b)
    return d - (1 << 32) if d >= 1 << 31 else d


def cycle_of(rows):
    d = [wrap(b["start"] - a["start"]) for a, b in zip(rows, rows[1:])
         if a["how"] is not None and a["how"] & WAITED and b["how"] & WAITED]
    if not d:
        # Old format: the shortest gaps between starts are in-time passes.
        d = sorted(wrap(b["start"] - a["start"]) for a, b in zip(rows, rows[1:]))[: max(1, len(rows) // 2)]
    if not d:
        return None
    d = [x for x in d if x < 4 * statistics.median(d)]
    return statistics.median(d)


def place(rows, cycle):
    """The rise of each pass's cycle, in DWT counts."""
    rise = None
    for r in rows:
        how = r["how"]
        waited = (how & WAITED) if how is not None else not (r["flags"] & F_BEHIND)
        if waited or rise is None:
            rise = r["start"] - 4  # the PIO's 2 clocks and the poll
        else:
            n = max(1, round(wrap(r["start"] - rise) / cycle))
            rise = wrap(rise + round(n * cycle))
        r["rise"] = rise


def rel(r, key):
    """Clocks from the rise, signed: a pass that is behind starts before
    its own cycle's rise is due."""
    v = r[key]
    if v is None or v == 0:
        return None
    return diff(v, r["rise"])


def summary(name, xs):
    xs = [x for x in xs if x is not None]
    if not xs:
        return f"{name:<22} -"
    xs.sort()
    p90 = xs[min(len(xs) - 1, int(0.9 * len(xs)))]
    return f"{name:<22} n={len(xs):<5} min={xs[0]:<5} med={statistics.median(xs):<7g} p90={p90:<5} max={xs[-1]}"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("trace")
    ap.add_argument("--hz", type=float, default=300e6)
    ap.add_argument("--worst", type=int, default=15)
    args = ap.parse_args()
    rows, cycles = [], []
    for batch in read(args.trace):
        cycle = cycle_of(batch) if len(batch) >= 3 else None
        if cycle is None:
            continue
        place(batch, cycle)
        rows += batch
        cycles.append(cycle)
    if not rows:
        print("too few passes in the trace")
        return 1
    cycle = statistics.median(cycles)
    ns = 1e9 / args.hz
    print(f"{len(rows)} passes in {len(cycles)} batches; cycle {cycle:g} clocks ({cycle * ns:.0f} ns); "
          "times in clocks from the rise")
    new = rows[0]["how"] is not None
    groups = {"all": rows}
    if new:
        groups["clock first"] = [r for r in rows if r["how"] & EARLY]
        groups["clock first, ICR read after"] = [r for r in rows if r["how"] & ICR_LATE]
        groups["access first"] = [r for r in rows if not r["how"] & EARLY]
        groups["access word in at start"] = [r for r in rows if r["how"] & HAD_A]
        groups["waited for the rise"] = [r for r in rows if r["how"] & WAITED]
        groups["waited, access first"] = [r for r in rows if r["how"] & WAITED and not r["how"] & EARLY]
    groups["write (fell in pass)"] = [r for r in rows if r["flags"] & F_FELL]
    groups["behind at the end"] = [r for r in rows if r["flags"] & F_BEHIND]
    for g, rs in groups.items():
        print(f"\n{g}: {len(rs)} passes")
        if not rs:
            continue
        print(summary("  start", [rel(r, "start") for r in rs]))
        if new:
            print(summary("  clock begins", [rel(r, "clock_begins") for r in rs]))
            print(summary("  access word in", [rel(r, "a_in") for r in rs]))
            print(summary("  clock length", [diff(r["clock"], r["clock_begins"]) for r in rs]))
        print(summary("  clock done", [rel(r, "clock") for r in rs]))
        print(summary("  pins done", [rel(r, "pins") for r in rs]))
        print(summary("  fall wait begins", [rel(r, "fall_wait") for r in rs]))
        print(summary("  ready flag set", [rel(r, "ready") for r in rs]))
        print(summary("  end", [rel(r, "end") for r in rs]))
        print(summary("  ready to end", [diff(r["end"], r["ready"]) for r in rs]))
        print(summary("  length", [wrap(r["end"] - r["start"]) for r in rs]))
        if new:
            why = [(t, sum(1 for r in rs if r["how"] & b)) for b, t in HOW_TAGS[5:]]
            print("  not clock first for: " + ", ".join(f"{t} {n}" for t, n in why))
    print(f"\nlongest {args.worst} passes (from the start):")
    for r in sorted(rows, key=lambda r: wrap(r["end"] - r["start"]), reverse=True)[: args.worst]:
        how = r["how"]
        tags = []
        if how is not None:
            tags += [t for b, t in HOW_TAGS if how & b]
        tags += [t for b, t in ((F_FELL, "fell"), (F_LEVELS, "levels"), (F_BEHIND, "behind"),
                                (F_SERIAL, "serial"), (F_RELOAD, "reload")) if r["flags"] & b]
        cols = " ".join(f"{k}={rel(r, k)}" for k in ("start", "clock_begins", "a_in", "clock", "pins", "fall_wait",
                                                     "ready", "end") if rel(r, k) is not None)
        print(f"  len={wrap(r['end'] - r['start'])} {cols} sample={r['flags'] & 0x07FFFFFF:07x} {','.join(tags)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
