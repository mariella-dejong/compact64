#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""The glitches that the routed U301 design can make (#93, #225).

When one input changes, an output can leave its level for a moment, or go
to its new level and back once more, if the input reaches it over paths
with different delays. This script lists the pairs of input and output where
that can happen, so that the bench test of the real chip
(tools/bench/bench.py u301) can tell such a pulse from a fault.

Usage: glitches.py <u301.asc> <u301.pcf>

- Which pairs: every input vector (2^21, PLA_ENABLE high) goes through the
  LUTs of the routed design with the changing input unknown (three-valued
  simulation). An output that is then unknown, although its value is the
  same before and after, can pulse for some path delays (`low`, `high`: the
  number of vectors, and which way it pulses). One that is known there cannot
  pulse, whatever the delays are. `steps` says that there is more than one
  path, so that the output may also take more than one step to a new level.
  The script takes a LUT to be free of glitches when only one of its inputs
  changes.
- How long: every change of the output lies between the shortest and the
  longest delay from that input (`first`, `last`, as in timing.py: IceStorm's
  corners, I/O buffers included). `span` is the difference: no pulse is
  longer.

The list says what can happen, not what will: many of the pairs need delays
that the chip does not have.
"""

import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "test"))
import ref_u301  # noqa: E402
import timing  # noqa: E402

BITS = ref_u301.VECTOR_BITS
OUTPUTS = ref_u301.OUTPUT_ORDER
VECTORS = 1 << len(BITS)
ALL = (1 << VECTORS) - 1


def truth(bit):
    """Bit `bit` of the vector, for all vectors: vector v is bit v."""
    size = 1 << bit
    t = ((1 << size) - 1) << size
    size *= 2
    while size < VECTORS:
        t |= t << size
        size *= 2
    return t


def design(text, edges):
    """(LUTs {output net: (table, inputs)}, wires {net: the net before it})."""
    luts = {}
    for ctype, params, _, body in timing.INST_RE.findall(text):
        if ctype != "LogicCell40" or not re.search(r"\.SEQ_MODE\(4'b0000\)", params):
            continue
        ports = dict(timing.PORT_RE.findall(body))
        table = int(re.search(r"\.LUT_INIT\(16'b([01]{16})\)", params).group(1), 2)
        for out in ("lcout", "ltout"):
            if ports.get(out):
                luts[ports[out]] = (table, [ports.get(f"in{k}") or "gnd" for k in range(4)])
    wires, several = {}, set()      # several: the heartbeat's carry chain
    for src, nexts in edges.items():
        for dst, _, _ in nexts:
            if dst not in luts and wires.setdefault(dst, src) != src:
                several.add(dst)
    return luts, {dst: src for dst, src in wires.items() if dst not in several}


def evaluate(luts, wires, nets):
    """nets: {net: (vectors where it can be 0, where it can be 1)}, with the
    inputs given; fills in the rest and returns the function to read it."""
    def value(net):
        todo = [net]
        while todo:
            n = todo[-1]
            if n in nets:
                todo.pop()
                continue
            before = luts[n][1] if n in luts else [wires[n]]
            missing = [b for b in before if b not in nets]
            if missing:
                todo += missing
                continue
            if n in luts:
                can = [0, 0]
                table = luts[n][0]
                for row in range(16):
                    where = ALL
                    for k, b in enumerate(before):
                        where &= nets[b][(row >> k) & 1]
                    can[(table >> row) & 1] |= where
                nets[n] = tuple(can)
            else:
                nets[n] = nets[before[0]]
            todo.pop()
        return nets[net]
    return value


def known(t):
    return (ALL ^ t, t)


def main():
    text = timing.netlist(sys.argv[1], sys.argv[2])
    edges = timing.build_graph(text, timing.timing_db(), set())
    luts, wires = design(text, edges)
    inputs = {"in:" + b: known(truth(k)) for k, b in enumerate(BITS)}
    inputs.update({"in:pla_enable": known(ALL), "gnd": known(0), "vcc": known(ALL)})

    # The LUTs as read back must be the reference model, on a sample here
    # (test/run.sh checks all vectors of the same file).
    read = evaluate(luts, wires, dict(inputs))
    static = {o: read("out:" + o)[1] for o in OUTPUTS}
    for v in range(0, VECTORS, 997):
        want = ref_u301.u301(v)
        if any((static[o] >> v) & 1 != want[o] for o in OUTPUTS):
            raise SystemExit(f"glitches.py: the netlist differs from ref_u301.py at vector {v:#x}")

    def paths(net, source, seen):
        """The number of paths from source."""
        if net == source:
            return 1
        if net not in seen:
            before = luts[net][1] if net in luts else [wires[net]] if net in wires else []
            seen[net] = sum(paths(b, source, seen) for b in before)
        return seen[net]

    print("# U301: glitches that the routed design can make, by input that changes (#225).")
    print("# Made by ice40/build.sh with glitches.py, which explains the columns. PLA_ENABLE high.")
    print("# Delays in ns from pin to pin of U301; low and high in vectors of 2^21.")
    print("input output low high steps first last span")
    for k, i in enumerate(BITS):
        nets = dict(inputs)
        nets["in:" + i] = (ALL, ALL)
        read = evaluate(luts, wires, nets)
        arr = timing.arrivals(edges, "in:" + i)
        for o in OUTPUTS:
            can0, can1 = read("out:" + o)
            t = static[o]
            size = 1 << k
            other = ((t >> size) & ~truth(k) | (t << size) & truth(k)) & ALL   # with the input the other way
            quiet = can0 & can1 & ~(t ^ other)
            low, high = (quiet & t).bit_count(), (quiet & ~t).bit_count()
            steps = paths("out:" + o, "in:" + i, {}) > 1
            if low or high or steps:
                first, last = (x / 1000 for x in arr["out:" + o])
                print(f"{i} {o} {low} {high} {int(steps)} {first:.2f} {last:.2f} {last - first:.2f}")


if __name__ == "__main__":
    main()
