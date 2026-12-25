#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Pin-to-pin timing of the routed U301 design (#93, #219).

nextpnr and icetime report only the longest path, and both leave out the
I/O buffers. This script walks the timing netlist that icetime writes for
the routed design (icetime -o) with the iCE40HX1K delays of IceStorm
(share/icebox/timings_hx1k.txt), I/O buffers included, and gives the
shortest and longest delay from every input pin to every output pin.

Usage: timing.py <u301.asc> <u301.pcf> <routed.json> <stages> <seed>

Each arc counts with the smallest of its rise and fall minimum, and the
largest of its rise and fall maximum. The analysis is topological: it does
not know the LUT functions, so a path may be one that no input change can
make (a false path). The delays are the IceStorm model's corners, not
measurements; Lattice calls its timing worst case and says that real parts
may be much faster.
"""

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

DEVICE = "hx1k"
PACKAGE = "vq100"

# Delay of the 74LVC244A input buffers in front of U301 (U303, U304, U306):
# Nexperia 74LVC244A rev. 8, table 7, nAn to nYn at VCC = 3.0 V to 3.6 V,
# CL = 50 pF and RL = 500 Ohm, -40 to +85 C: 1.5 ns min, 2.9 ns typical,
# 5.9 ns max, rounded up to 6 (#219, checked in #226). The -40 to +125 C
# column (7.5 ns max) does not apply to the board. U301's inputs load the
# buffers far less than 50 pF, so the real delays are shorter.
BUFFER_IN_NS = (1.5, 6.0)


def timing_db():
    """{cell type: [(from port, to port, min ps, max ps)]}"""
    icetime = shutil.which("icetime")
    base = os.path.dirname(os.path.dirname(os.path.realpath(icetime)))
    path = os.path.join(base, "share", "icebox", f"timings_{DEVICE}.txt")
    db = {}
    cell = None
    with open(path) as f:
        for line in f:
            w = line.split()
            if not w:
                continue
            if w[0] == "CELL":
                cell = w[1]
                db[cell] = []
            elif w[0] == "IOPATH":
                src, dst = w[1], w[2]
                if ":" in src:          # clocked arc
                    continue
                if "*" in w[3]:         # PLL, no data
                    continue
                vals = [tuple(float(x) for x in t.split(":")) for t in w[3:5]]
                lo = min(v[0] for v in vals)
                hi = max(v[2] for v in vals)
                db[cell].append((src, dst, lo, hi))
    return db


INST_RE = re.compile(r"^  (\w+)\s*(?:#\((.*?)\n  \)\s*)?(\w+)\s*\((.*?)\);",
                     re.S | re.M)
PORT_RE = re.compile(r"\.(\w+)\(([^()]*)\)")
ASSIGN_RE = re.compile(r"^  assign (\S+) = (\S+);", re.M)


def netlist(asc, pcf):
    with tempfile.TemporaryDirectory() as tmp:
        out = os.path.join(tmp, "t.v")
        subprocess.run(["icetime", "-d", DEVICE, "-P", PACKAGE, "-p", pcf,
                        "-o", out, asc], check=True, capture_output=True)
        with open(out) as f:
            return f.read()


def build_graph(text, db, cut_cells):
    """Edges: {node: [(next node, min ps, max ps)]}."""
    edges = {}

    def add(a, b, lo, hi):
        if a and b:
            edges.setdefault(a, []).append((b, lo, hi))

    for dst, src in ASSIGN_RE.findall(text):
        add(src, dst, 0.0, 0.0)
    for ctype, params, name, body in INST_RE.findall(text):
        if ctype not in db:
            continue
        ports = dict(PORT_RE.findall(body))
        if ctype == "IO_PAD":
            pin = ports.get("PACKAGEPIN")
            for src, dst, lo, hi in db[ctype]:
                if src == "DIN" and dst == "PACKAGEPIN" and ports.get("DIN"):
                    add(ports["DIN"], "out:" + pin, lo, hi)
                elif src == "PACKAGEPIN" and dst == "DOUT" and ports.get("DOUT"):
                    add("in:" + pin, ports["DOUT"], lo, hi)
            continue
        registered = (ctype == "LogicCell40" and
                      not re.search(r"\.SEQ_MODE\(4'b0000\)", params or ""))
        if name in cut_cells:
            continue
        seen = set()
        for src, dst, lo, hi in db[ctype]:
            if registered and dst == "lcout":
                continue
            if (src, dst) in seen:      # IO_PAD-style duplicates
                continue
            seen.add((src, dst))
            a, b = ports.get(src), ports.get(dst)
            if a and b and a not in ("gnd", "vcc"):
                add(a, b, lo, hi)
    return edges


def arrivals(edges, source):
    """{node: (min ps, max ps)} for everything reachable from source."""
    order = []
    state = {}
    stack = [(source, iter(edges.get(source, ())))]
    state[source] = 1
    while stack:
        node, it = stack[-1]
        for nxt, _, _ in it:
            if nxt not in state:
                state[nxt] = 1
                stack.append((nxt, iter(edges.get(nxt, ()))))
                break
        else:
            stack.pop()
            order.append(node)
    order.reverse()
    arr = {source: (0.0, 0.0)}
    for node in order:
        if node not in arr:
            continue
        lo, hi = arr[node]
        for nxt, dlo, dhi in edges.get(node, ()):
            a = (lo + dlo, hi + dhi)
            if nxt in arr:
                arr[nxt] = (min(arr[nxt][0], a[0]), max(arr[nxt][1], a[1]))
            else:
                arr[nxt] = a
    return arr


def pins(pcf):
    names = []
    with open(pcf) as f:
        for line in f:
            w = line.split("#")[0].split()
            if len(w) >= 3 and w[0] == "set_io":
                names.append(w[1])
    return names


INPUTS = ["n_cas", "n_loram", "n_hiram", "n_charen", "n_va14", "a15", "a14",
          "a13", "a12", "ba", "aec", "r_w", "n_exrom", "n_game", "va5", "va4",
          "a8", "a9", "a10", "a11", "n_dma", "pla_enable"]


def main():
    asc, pcf, routed, stages, seed = sys.argv[1:6]
    db = timing_db()
    text = netlist(asc, pcf)

    with open(routed) as f:
        cells = next(iter(json.load(f)["modules"].values()))["cells"]
    chain = set()
    for cname, c in cells.items():
        if re.match(r"u_casram_delay\.stage\[\d+\]\.inv_LC$", cname):
            bel = c["attributes"]["NEXTPNR_BEL"]          # X9/Y7/lc3
            x, y, lc = re.match(r"X(\d+)/Y(\d+)/lc(\d+)", bel).groups()
            chain.add(f"lc40_{x}_{y}_{lc}")

    full = build_graph(text, db, set())
    fast = build_graph(text, db, chain)
    outputs = [p for p in pins(pcf) if p not in INPUTS]

    table = {}
    table_fast = {}
    for i in INPUTS:
        a = arrivals(full, "in:" + i)
        b = arrivals(fast, "in:" + i)
        for o in outputs:
            if "out:" + o in a:
                table[(i, o)] = a["out:" + o]
            if "out:" + o in b:
                table_fast[(i, o)] = b["out:" + o]

    ns = lambda ps: ps / 1000.0
    lines = []
    w = lines.append
    w(f"U301 timing, iCE40HX1K-VQ100, ~CASRAM delay chain of {stages} LUTs, "
      f"nextpnr seed {seed}")
    w("Delays in ns from pin to pin of U301 (IceStorm model, I/O buffers "
      "included), min..max.")
    w("Paths through the heartbeat counter are not included.")
    w("")
    w("Worst delay to each output, and the input it comes from:")
    for o in outputs:
        cand = [(v[1], i, v) for (i, oo), v in table.items() if oo == o]
        if not cand:
            continue
        _, i, v = max(cand)
        w(f"  {o:10s} {ns(v[1]):6.2f}  from {i}")
    w("  (n_casram: through the delay chain; its short paths are below.)")
    w("")

    def pair(i, o, t=table):
        v = t.get((i, o))
        return f"{ns(v[0]):6.2f} .. {ns(v[1]):6.2f}" if v else "  none"

    w("Selected paths:")
    for i, o in (("aec", "aec_n_oe"), ("aec", "n_aec"), ("ba", "rdy"),
                 ("n_dma", "rdy"), ("aec", "caec"), ("n_cas", "gr_w"),
                 ("pla_enable", "n_buf_oe")):
        w(f"  {i:10s} -> {o:10s} {pair(i, o)}")
    w("")
    cas = table[("n_cas", "n_casram")]
    w("~CASRAM:")
    w(f"  n_cas -> n_casram, through the chain:   {pair('n_cas', 'n_casram')}")
    for i in ("va4", "va5", "n_va14", "aec", "a12", "a13", "a14", "a15",
              "r_w", "n_game", "n_exrom"):
        w(f"  {i:6s}-> n_casram, short path only:    "
          f"{pair(i, 'n_casram', table_fast)}")
    lo = ns(cas[0]) + BUFFER_IN_NS[0]
    hi = ns(cas[1]) + BUFFER_IN_NS[1]
    w(f"  At the board, with U303 ({BUFFER_IN_NS[0]} to {BUFFER_IN_NS[1]} ns): "
      f"~CAS -> ~CASRAM {lo:.1f} .. {hi:.1f} ns (requirement 20 .. 35)")
    print("\n".join(lines))


if __name__ == "__main__":
    main()
