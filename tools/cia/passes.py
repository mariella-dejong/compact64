#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Reads the pass trace of a CIA controller's tuning build (DEFS=CIA_BUS_TRACE=1,
DUT command `trace`: one `tr` line per pass, see cia_bus.h) and shows when the
passes start, set the ready flag and end, in clocks of the DUT from the rise
of PHI2 in their cycle.

  passes.py trace.txt [--worst 20]

The file may hold several `trace` dumps (each ends with `end`): each is one
batch, taken on its own, as the cycle counter wraps every 14 s.

A pass that waited for its word starts right after the access is sampled, 40
clocks after the rise (CIA_BUS_SAMPLE_CLOCKS, --sample). For one that did not,
the rise is that of the last one that waited, plus whole cycles. The image is
due 71 clocks after the next rise, but no read comes in the three cycles after
a write, whose own pass writes none: `late` counts only the passes with a read
in the next cycle.
"""

import argparse
import statistics

TAKE = 71  # clocks after the rise at which cia_read takes the image (cia_bus.c)
LATENCY = 6  # from the sample to the start of a pass that waits for it, about
WAITED, CS, RW = 1 << 31, 1 << 26, 1 << 25
REGS = ("PRA", "PRB", "DDRA", "DDRB", "TALO", "TAHI", "TBLO", "TBHI",
        "TOD10", "TODSEC", "TODMIN", "TODHR", "SDR", "ICR", "CRA", "CRB")


def read(path):
    """The batches of the file: lists of (start, ready, end, word)."""
    batches, rows = [], []
    with open(path, errors="replace") as f:
        for line in f:
            p = line.split()
            if p and p[0] == "end":
                batches.append(rows)
                rows = []
            elif len(p) == 5 and p[0] == "tr" and p[4] != "00000000":
                rows.append((int(p[1]), int(p[2]), int(p[3]), int(p[4], 16)))
    batches.append(rows)
    return [b for b in batches if b]


def diff(a, b):
    return (a - b) & 0xFFFFFFFF


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("trace")
    ap.add_argument("--worst", type=int, default=10, help="how many of the latest ready flags to list")
    ap.add_argument("--sample", type=int, default=40, help="the build's CIA_BUS_SAMPLE_CLOCKS")
    a = ap.parse_args()
    batches = read(a.trace)
    steps = [diff(y[0], x[0]) for b in batches for x, y in zip(b, b[1:]) if x[3] & y[3] & WAITED]
    if not steps:
        raise SystemExit("no two passes in a row that waited for their word")
    cycle = statistics.median(steps)
    due = cycle + TAKE
    print(f"{sum(map(len, batches))} passes in {len(batches)} batches, cycle {cycle:.0f} clocks, image due at {due:.0f}")

    kinds, worst = {}, []
    for n, b in enumerate(batches):
        rise = None
        for i, (start, ready, end, word) in enumerate(b):
            if word & WAITED:
                rise = (start - a.sample - LATENCY) & 0xFFFFFFFF
            elif rise is None:
                continue
            else:
                rise = (rise + round(cycle)) & 0xFFFFFFFF
            kind = "idle" if word & CS else "read" if word & RW else "write"
            row = [diff(t + 1000, rise) - 1000 for t in (start, ready, end)]
            read_next = i + 1 < len(b) and not b[i + 1][3] & CS and bool(b[i + 1][3] & RW)
            kinds.setdefault(kind, []).append(row + [read_next and row[1] > due])
            what = kind if kind == "idle" else f"{kind} {REGS[(word >> 8) & 15]}"
            worst.append((row[1], n, i, what, row))
    print(f"{'':8}{'passes':>8}{'late':>8}   start, ready, end: median / 99 % / max")
    for kind, rows in sorted(kinds.items()):
        cols = [sorted(c) for c in zip(*rows)]
        late = sum(cols.pop())
        print(f"{kind:8}{len(rows):8}{late:8}   " +
              "   ".join(f"{c[len(c) // 2]:4} {c[len(c) * 99 // 100]:4} {c[-1]:4}" for c in cols))
    print("latest ready flags (batch, pass, what, start, ready, end):")
    for _, n, i, what, row in sorted(worst, reverse=True)[:a.worst]:
        print(f"  {n:3} {i:4} {what:14} {row[0]:5} {row[1]:5} {row[2]:5}")


if __name__ == "__main__":
    main()
