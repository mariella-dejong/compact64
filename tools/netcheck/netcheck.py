#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Desk check of the main board netlist for 5 V on 3.3 V pins and for
back-feeding (#226).

Checks, from the netlist of hardware/main-board/compact64.kicad_sch:

  L  Levels: every signal pin of a 3.3 V part on a net that can carry more
     than 3.6 V (a 5 V part that drives it, a pull-up or a tie to a 5 V or
     higher rail, a pin of an external port), with the protection found:
     5 V tolerant pin, divider, series resistor. A pin that is not protected
     is a finding.
  B  Back-feeding: pins of parts on a switched rail (+5V, CAN+5V, +9V, ...,
     off while the supervisor keeps the input switch off) that a part on the
     always-on +3V3 rail, or a pull-up to +3V3, can drive high. Also pull-ups
     to a switched rail that an always-on part can drive into.
  X  Board off: pins of 3.3 V parts that an external device with its own
     supply (serial bus, user port, USB host) can drive while the board, and
     so +3V3, is off.
  V  Input levels: 5 V CMOS inputs (VIH above 2.4 V) driven by 3.3 V parts
     without a pull-up to 5 V.

Every finding has an id. tools/netcheck/decisions.toml records a decision
for findings that are accepted by design or are known problems; the script
exits with status 1 while any finding has no decision. See README.md.
"""

import argparse
import fnmatch
import os
import sys
import tempfile
import tomllib
from collections import defaultdict
from dataclasses import dataclass, field

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from netlist import export, load, ohms, short  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))

# --------------------------------------------------------------------------
# Rails. Net name (full, with sheet path) -> (volts, domain). Domains:
#   always   +3V3 and the core supplies: on whenever the supervisor runs
#   switched off until the supervisor turns on the input switch (#47)
#   main     12V_MAIN, on with the power switch
#   adapter  on while the adapter is plugged in
#   host     from a USB host on the supervisor's USB-C port
# Nets fed from a rail through a ferrite bead or an inductor get its rail.
RAILS = {
    "+3V3": (3.3, "always"),
    "+5V": (5.0, "switched"),
    "+9V": (9.0, "switched"),
    "/Power Supply/CAN+5V": (5.0, "switched"),
    "/Power Supply/12V_IN_SW": (12.0, "switched"),
    "/Power Supply/12V_MAIN": (12.0, "main"),
    "/Power Supply/12V_PROT": (12.0, "adapter"),
    "/Power Supply/9V Stabilized Rail/9V_IN": (12.0, "switched"),
    "/CPU, Cassette and Expansion Port/CASS_POWER": (6.2, "switched"),
    "/VIC-II, HF Module Replacement and AV out/+5V_HF_M_REPL": (5.0, "switched"),
    "/CIA1, Keyboard and Joysticks/VBUS": (5.0, "switched"),
    "/Supervisor and SD card slot/VBUS": (5.0, "host"),
    "Net-(D1001-A)": (3.3, "switched"),  # U1002 output, the backup from +5V (#110)
    "Net-(D804-K)": (12.0, "switched"),  # U801 input
    "Net-(U501-IN)": (12.0, "switched"),  # U501 input, behind R501
    "Net-(U701-VCC)": (5.0, "switched"),  # LM61440 internal bias
    "Net-(U1001-VCC)": (5.0, "main"),
    "Net-(U601-VDD)": (3.4, "main"),  # 12V_MAIN behind the divider R609 and R610 (#333)
}
# Parts with more than one supply rail: the rail of their logic pins.
PART_SUPPLY = {"U1701": "+5V"}  # 8580: VCC on +5V, VDD (+9V) only for the analogue part
CORE_SUFFIXES = ("/+1V1", "/+1.2V", "/VREG_AVDD", "/VREG_LX")
GND = "GND"

# --------------------------------------------------------------------------
# External ports. Every signal pin is taken to carry up to 5 V from outside,
# except where PORT_PIN_VOLTS says otherwise. `own`: devices on this port
# may have their own supply, so they can drive it while the board is off.
PORTS = {
    "J201": ("expansion port", False),
    "J202": ("cassette port", False),
    "J1502": ("control port 2", False),
    "J1503": ("control port 1", False),
    "J1501": ("USB keyboard port", False),
    "J1601": ("serial port", True),
    "J1602": ("user port", True),
    "J1301": ("USB-C port (host)", True),
    "J501": ("S-video out", False),
    "J502": ("A/V out", False),
}
PORT_PIN_VOLTS = {
    ("J1301", "A6"): 3.6, ("J1301", "B6"): 3.6, ("J1301", "A7"): 3.6, ("J1301", "B7"): 3.6,
    ("J1301", "A5"): 5.0, ("J1301", "B5"): 5.0,
    ("J1501", "2"): 3.6, ("J1501", "3"): 3.6,
    # Video and audio outputs into a TV or amplifier: no DC from outside.
    ("J501", "1"): 0.0, ("J501", "2"): 0.0, ("J501", "3"): 0.0, ("J501", "4"): 0.0,
    ("J502", "1"): 0.0, ("J502", "3"): 0.0, ("J502", "5"): 0.0,
}

# --------------------------------------------------------------------------
# Pin tolerance of the 3.3 V parts: (match on the part value, rule).
# A rule gives, for a pin, (max volts with the part powered, max volts with
# the part unpowered, why).
VCC33 = 3.3


def tol_rp2354(node):
    # RP2350 datasheet, table 1674 (pin types) and 1680 (absolute maximum):
    # Digital IO (FT) pins take 5.5 V with IOVDD at 3.3 V and 3.63 V with
    # IOVDD at 0 V. GPIO40 to GPIO47 (ADC), QSPI, XIN/XOUT and USB are
    # standard pins: IOVDD + 0.5 V.
    f = node.func
    if f.startswith("GPIO"):
        n = int(f[4:].split("_")[0])
        if n < 40:
            return 5.5, 3.63, "RP2350 FT GPIO"
        return VCC33 + 0.5, 0.5, f"RP2350 GPIO{n} (ADC pin, not 5 V tolerant)"
    if f in ("RUN", "SWCLK", "SWD"):
        return 5.5, 3.63, "RP2350 FT pin"
    return VCC33 + 0.5, 0.5, "RP2350 standard pin"


def tol_lvc_ioff(node):
    # 5 V tolerant inputs, and outputs while off (3-state or open drain); IOFF.
    if node.type == "output":
        return VCC33 + 0.5, 5.5, "LVC push-pull output (VCC + 0.5 V while driving)"
    return 5.5, 5.5, "LVC 5 V tolerant, IOFF"


def tol_plain(why):
    return lambda node: (VCC33 + 0.3, 0.5, why)


TOLERANCE = [
    # Nexperia 74LVC244A rev. 8: 5 V tolerant inputs and 3-state outputs,
    # IOFF 10 uA at 5.5 V with VCC = 0 V.
    ("74LVC244A", tol_lvc_ioff),
    # Nexperia 74LVC257A and 74LVC373A: the same (main board README, VIC-II
    # parts, #133, #135).
    ("Nexperia 74LVC257ABQ", tol_lvc_ioff),
    ("Nexperia 74LVC373A", tol_lvc_ioff),
    # 74LVC2G17 (TI SCES381): inputs to 5.5 V, IOFF.
    ("74LVC2G17", tol_lvc_ioff),
    # SN74LVC06A (TI SCAS596): inputs and open-drain outputs to 5.5 V, IOFF.
    ("SN74LVC06ADR", tol_lvc_ioff),
    ("RP2354B", tol_rp2354),
    # iCE40 LP/HX datasheet (FPGA-DS-02029): I/O absolute maximum 3.6 V.
    ("ICE40HX1K-VQ100", lambda n: (3.6, 0.5, "iCE40 I/O, absolute maximum 3.6 V")),
    # AT24C256C: -1.0 V to +7.0 V on any pin (absolute maximum).
    ("AT24C256C-SSHL-T", lambda n: (7.0, 7.0, "AT24C256C, any pin to 7 V")),
    ("MS5351M", tol_plain("MS5351M, VDD + 0.3 V")),
    ("TLV75512PDRV", lambda n: (6.0, 6.0, "TLV755P EN, 6 V")),
    ("Micro_SD_Card_Det1", tol_plain("SD card, VDD + 0.3 V")),
]

# Parts on a switched rail whose inputs have no clamp to their supply, so
# they cannot back-feed it: (value, why).
NO_CLAMP_INPUTS = {
    "74AHCT1G08": "AHCT input: VI to 7 V whatever VCC is (TI SCLS315), no clamp to VCC",
    "74AHCT1G125": "AHCT input: VI to 7 V whatever VCC is (TI SCLS378), no clamp to VCC",
    "TPS2051CDBV": "TPS2051C EN and FLT rated 6 V absolute, independent of IN",
}

# 5 V parts with CMOS input levels: value -> (VIH, pins).
VIH = {"CD4066BM96": (3.5, ("5", "6", "12", "13"))}

# Parts whose pins conduct between nets: 4066 switch pairs.
SWITCHES = {"CD4066BM96": [("1", "2"), ("4", "3"), ("8", "9"), ("11", "10")]}

DRIVE = {"output", "bidirectional", "tri_state", "passive", "open_emitter", "unspecified"}
NOT_SIGNAL = {"power_in", "power_out"}
DIODES = {"D", "D_Schottky", "D_Small_ALT", "D_Small", "LED_Small", "LED"}


# --------------------------------------------------------------------------
@dataclass
class Edge:
    other: str
    ohms: float
    ref: str
    note: str = ""


@dataclass
class Finding:
    id: str
    kind: str
    text: str
    details: list = field(default_factory=list)
    decision: dict = None


class Board:
    def __init__(self, nl):
        self.nl = nl
        self.rail = {}  # net -> (volts, domain)
        self.edges = defaultdict(list)  # net -> [Edge], conduction towards the key net
        self.pulls = defaultdict(list)  # net -> [(rail net, ohms, ref)] resistors to a rail or GND
        self.root = {}  # rail net fed through a bead -> the rail it comes from
        self._rails()
        self._edges()
        self.cls = {ref: self._classify(ref) for ref in nl.parts}

    # rails ---------------------------------------------------------------
    def _rails(self):
        nl = self.nl
        for n in nl.nets:
            if n in RAILS:
                self.rail[n] = RAILS[n]
            elif n.endswith(CORE_SUFFIXES):
                self.rail[n] = (1.2, "always")
        changed = True
        while changed:  # through ferrite beads and inductors
            changed = False
            for ref, p in nl.parts.items():
                if ref[:2] == "FB" or (ref[0] == "L" and len(p.pins) == 2):
                    a, b = [x.net for x in p.pins.values()]
                    for x, y in ((a, b), (b, a)):
                        if x in self.rail and y not in self.rail and y != GND:
                            if any(nd.type == "power_in" for nd in nl.nets[y]) or ref[0] == "L":
                                self.rail[y] = self.rail[x]
                                self.root[y] = self.root.get(x, x)
                                changed = True

    def is_rail(self, net):
        return net in self.rail or net == GND

    def volts(self, net):
        return 0.0 if net == GND else self.rail[net][0]

    # conduction ------------------------------------------------------------
    def _edges(self):
        for ref, p in self.nl.parts.items():
            pins = p.pins
            if ref[0] == "R" and not ref.startswith("RV") and len(pins) == 2:
                r = ohms(p.value)
                a, b = [x.net for x in pins.values()]
                if r is None or a == b:
                    continue
                self._both(a, b, r, ref)
                for x, y in ((a, b), (b, a)):
                    if self.is_rail(y) and not self.is_rail(x):
                        self.pulls[x].append((y, r, ref))
            elif ref.startswith("RV"):
                ns = sorted({x.net for x in pins.values()})
                for i in range(len(ns)):
                    for j in range(i + 1, len(ns)):
                        self._both(ns[i], ns[j], 0.0, ref, "potentiometer")
            elif ref[:2] == "FB" or (ref[0] == "L" and len(pins) == 2):
                a, b = [x.net for x in pins.values()]
                self._both(a, b, 0.0, ref)
            elif ref[:2] == "JP":
                a, b = [x.net for x in pins.values()]
                self._both(a, b, 0.0, ref, "if the jumper is closed")
            elif ref[0] == "D" and p.lib in DIODES and set(pins) == {"1", "2"}:
                k, a = pins["1"].net, pins["2"].net  # KiCad diodes: 1 = K, 2 = A
                self.edges[k].append(Edge(a, 0.0, ref, "diode"))  # from A into K
            elif p.value in SWITCHES:
                for x, y in SWITCHES[p.value]:
                    self._both(pins[x].net, pins[y].net, 0.0, ref, "analog switch")

    def _both(self, a, b, r, ref, note=""):
        self.edges[a].append(Edge(b, r, ref, note))
        self.edges[b].append(Edge(a, r, ref, note))

    def reach(self, net, depth=4):
        """Nets from which current can flow into `net` through resistors,
        beads, jumpers, diodes and analog switches: {net: (ohms, path)}.
        Rails end a path."""
        best = {net: (0.0, [])}
        todo = [net]
        for _ in range(depth):
            nxt = []
            for n in todo:
                if self.is_rail(n) and n != net:
                    continue
                r0, path = best[n]
                for e in self.edges[n]:
                    r = r0 + e.ohms
                    if e.other not in best or r < best[e.other][0]:
                        best[e.other] = (r, path + [e])
                        nxt.append(e.other)
            todo = nxt
        return best

    # parts ---------------------------------------------------------------
    def _classify(self, ref):
        """(rail net, volts, domain) of the part's supply, or None."""
        p = self.nl.parts[ref]
        if ref in PORTS or ref[0] in "RCLDFHJ" or ref.startswith(("TP", "SW", "JP", "RV", "Y1201")):
            if ref != "J1302":  # the SD card is a 3.3 V part
                return None
        rails = {nd.net for nd in p.pins.values() if nd.type == "power_in"
                 and nd.net in self.rail and not nd.net.endswith(CORE_SUFFIXES)}
        if ref in PART_SUPPLY:
            rails = {PART_SUPPLY[ref]}
        rails = {self.root.get(r, r) for r in rails}
        if len(rails) != 1:
            return None  # no supply pin (ESD arrays, transistors) or a regulator between rails
        r = rails.pop()
        return (r,) + self.rail[r]

    def part_volts(self, ref):
        c = self.cls[ref]
        return c[1] if c else None

    def tolerance(self, node):
        val = self.nl.parts[node.ref].value
        for v, rule in TOLERANCE:
            if val == v:
                return rule(node)
        return VCC33 + 0.3, 0.5, "3.3 V part, VDD + 0.3 V assumed"

    def signal_pins(self, ref):
        return [nd for nd in self.nl.parts[ref].pins.values()
                if nd.type not in NOT_SIGNAL and "no_connect" not in nd.type
                and not (self.is_rail(nd.net) and self.volts(nd.net) <= 3.6)]

    # sources ---------------------------------------------------------------
    def sources(self, net, scenario="on"):
        """Things that can put more than 3.6 V on `net`: [(volts, ohms, what, path)].
        scenario "on": all rails up. "off": the board is off, only ports
        with their own supply drive."""
        out = []
        for n, (r, path) in self.reach(net).items():
            if n in self.rail and self.volts(n) > 3.6 and (scenario == "on" or self.rail[n][1] == "host"):
                out.append((self.volts(n), r, f"rail {short(n)}", path))
            for nd in self.nl.nets.get(n, []):
                if nd.ref in PORTS:
                    v = PORT_PIN_VOLTS.get((nd.ref, nd.pin), 5.0)
                    if n in self.rail or n == GND or v <= 3.6:
                        continue
                    if scenario == "off" and not PORTS[nd.ref][1]:
                        continue
                    out.append((v, r, f"{PORTS[nd.ref][0]} {nd.ref}.{nd.pin}", path))
                elif scenario == "on" and nd.type in DRIVE and nd.ref in self.cls:
                    pv = self.part_volts(nd.ref)
                    if pv and pv > 3.6 and self.nl.parts[nd.ref].value not in SWITCHES:
                        out.append((pv, r, f"{nd} of {self.nl.parts[nd.ref].value}", path))
        return out

    def thevenin(self, net, scenario="on"):
        """Resistors from `net` to rails that hold it below 3.6 V: (volts, ohms) or None."""
        g = gv = 0.0
        for rnet, r, _ in self.pulls[net]:
            if scenario == "on":
                v = self.volts(rnet)
                if v > 3.6:
                    continue
            else:
                v = 0.0  # every rail is off
            g += 1 / r
            gv += v / r
        return (gv / g, 1 / g) if g else None


def label(b, net):
    """The net name without its sheet path, with the sheet's first word where
    two sheets use the same name (CIA1/CNT, CIA2/CNT)."""
    if not hasattr(b, "_names"):
        b._names = defaultdict(set)
        for n in b.nl.nets:
            b._names[short(n)].add(n)
    s = short(net)
    if len(b._names[s]) > 1 and net.startswith("/"):
        return net.split("/")[1].split(",")[0].split()[0] + "/" + s
    return s


def at_pin(vs, rs, th):
    if not th:
        return vs
    vt, rt = th
    return vt + (vs - vt) * rt / (rt + rs)


def fmt_path(path):
    if not path:
        return "direct"
    return " -> ".join(f"{e.ref}" + (f" {ohm(e.ohms)}" if e.ohms else "") + (f" ({e.note})" if e.note else "")
                       for e in path)


def ohm(r):
    return f"{r / 1000:g}k" if r >= 1000 else f"{r:g} Ohm"


# --------------------------------------------------------------------------
def check_levels(b, findings):
    ok = defaultdict(list)
    for ref in sorted(b.nl.parts, key=refkey):
        c = b.cls[ref]
        if not c or c[1] > 3.6:
            continue
        for nd in b.signal_pins(ref):
            src = b.sources(nd.net)
            if not src:
                continue
            th = b.thevenin(nd.net)
            worst = max(src, key=lambda s: at_pin(s[0], s[1], th))
            v = at_pin(worst[0], worst[1], th)
            if v <= 3.6:
                ok["divider"].append(f"{nd} on {label(b, nd.net)}: at most {v:.2f} V")
                continue
            vmax, _, why = b.tolerance(nd)
            if v <= vmax:
                ok[why].append(f"{nd} on {label(b, nd.net)}")
                continue
            det = []
            for s in sorted(src, key=lambda s: -at_pin(s[0], s[1], th))[:6]:
                vv = at_pin(s[0], s[1], th)
                line = f"{s[2]} ({s[0]:g} V) via {fmt_path(s[3])}: {vv:.2f} V at the pin"
                if s[1] > 0:
                    line += f", at most {(s[0] - vmax) / s[1] * 1000:.2f} mA into a clamp"
                det.append(line)
            findings.append(Finding(f"L {ref}.{nd.pin} {label(b, nd.net)}", "L",
                                    f"{nd} of {b.nl.parts[ref].value} on {label(b, nd.net)}: "
                                    f"up to {v:.2f} V, limit {vmax:g} V ({why})", det))
    return ok


def check_backfeed(b, findings, info):
    """Always-on drivers into parts on switched rails (or into pull-ups to them).
    The id names the kinds of drivers, so that a new kind on a net (a pull-up
    to +3V3, say) makes a new finding."""
    for net in sorted(b.nl.nets):
        if b.is_rail(net):
            continue
        sinks, safe = [], []
        for nd in b.nl.nets[net]:
            c = b.cls.get(nd.ref)
            if not c or c[2] != "switched" or nd.type in NOT_SIGNAL or "no_connect" in nd.type:
                continue
            val = b.nl.parts[nd.ref].value
            (safe if val in NO_CLAMP_INPUTS else sinks).append(nd)
        pulls = [(r, o, ref) for r, o, ref in b.pulls[net] if r != GND and b.rail[r][1] == "switched"]
        if not sinks and not pulls and not safe:
            continue
        feeders = []
        for n, (r, path) in b.reach(net, depth=2).items():
            if b.is_rail(n):
                v, dom = b.rail.get(n, (0.0, ""))
                if dom == "always" and v >= 3.0:
                    feeders.append(("pull-up" if r else "tie", f"{short(n)}", r, path))
                continue
            for nd in b.nl.nets[n]:
                c = b.cls.get(nd.ref)
                if not c or c[2] != "always" or nd.type not in DRIVE or nd.type in NOT_SIGNAL:
                    continue
                k = driver_kind(b, nd)
                who = str(nd)
                if k == "3-state":
                    ens = []
                    for x in b.nl.parts[nd.ref].pins.values():
                        if "OE" in x.func:
                            pu = ", ".join(f"{ref} {ohm(o)} to {short(rn)}" for rn, o, ref in b.pulls[x.net])
                            ens.append(f"{x.func} on {label(b, x.net)}" + (f", {pu}" if pu else ""))
                    who += f" (enable: {'; '.join(sorted(set(ens)))})"
                feeders.append((k, who, r, path))
        if not feeders:
            continue
        what = [f"{nd} of {b.nl.parts[nd.ref].value} ({short(b.cls[nd.ref][0])})" for nd in sinks]
        what += [f"pull-up {ref} {ohm(o)} to {short(r)}" for r, o, ref in pulls]
        det = [f"into: {', '.join(what)}"]
        if safe:
            det.append("no clamp: " + ", ".join(f"{nd} ({NO_CLAMP_INPUTS[b.nl.parts[nd.ref].value]})"
                                                for nd in safe))
        kinds = set()
        for k, who, r, path in sorted(feeders, key=lambda f: (f[0], f[1])):
            kinds.add(k)
            cur = f", up to {(3.3 - 0.5) / r * 1000:.2f} mA" if k == "pull-up" else ""
            det.append(f"from: [{k}] {who} via {fmt_path(path)}{cur}")
        if not sinks and not pulls:
            info.append(f"{label(b, net)}: from {', '.join(sorted({f[1] for f in feeders}))} into "
                        + ", ".join(f"{nd} ({NO_CLAMP_INPUTS[b.nl.parts[nd.ref].value]})" for nd in safe))
            continue
        findings.append(Finding(f"B {'+'.join(sorted(kinds))} {label(b, net)}", "B",
                                f"{label(b, net)}: driven from +3V3 side ({', '.join(sorted(kinds))}) "
                                f"into a switched rail", det))


def driver_kind(b, nd):
    val = b.nl.parts[nd.ref].value
    if val == "RP2354B":
        return "firmware"
    if val == "ICE40HX1K-VQ100":
        return "fpga"
    if nd.type == "tri_state":
        return "3-state"
    return "push-pull"


def solve(b, pin_net, src_net, vsrc, rsrc, depth=4):
    """Voltage at `pin_net` with every rail at 0 V (board off) and `src_net`
    driven to `vsrc` through `rsrc`. Resistors, beads, jumpers (closed) and
    analog switches conduct; diodes and the pins themselves do not."""
    nodes, todo = {pin_net}, [pin_net]
    for _ in range(depth):
        nxt = []
        for n in todo:
            for e in b.edges[n]:
                if e.note == "diode" or b.is_rail(e.other) or e.other in nodes:
                    continue
                nodes.add(e.other)
                nxt.append(e.other)
        todo = nxt
    nodes.add(src_net)
    idx = {n: i for i, n in enumerate(sorted(nodes))}
    m = len(idx)
    a = [[0.0] * (m + 1) for _ in range(m)]
    for n, i in idx.items():
        for e in b.edges[n]:
            if e.note == "diode":
                continue
            g = 1 / max(e.ohms, 1e-3)
            a[i][i] += g
            if e.other in idx:
                a[i][idx[e.other]] -= g
            # else: a rail (0 V) or a net beyond the depth, taken as 0 V
    k = idx[src_net]
    g = 1 / max(rsrc, 1e-3)
    a[k][k] += g
    a[k][m] += g * vsrc
    for c in range(m):  # Gaussian elimination
        p = max(range(c, m), key=lambda r: abs(a[r][c]))
        a[c], a[p] = a[p], a[c]
        if abs(a[c][c]) < 1e-15:
            continue
        for r in range(m):
            if r != c and a[r][c]:
                f = a[r][c] / a[c][c]
                for cc in range(c, m + 1):
                    a[r][cc] -= f * a[c][cc]
    i = idx[pin_net]
    return a[i][m] / a[i][i] if a[i][i] else vsrc


def check_board_off(b, findings, info):
    """Ports whose devices may have their own supply, into 3.3 V pins while
    the board is off: the rails are taken as 0 V. Two device models: a 1k
    pull-up to 5 V (the serial bus of a 1541) and a stiff 5 V output. A
    lower bound: a device that drives several lines feeds the unpowered
    rails through the other pull-ups and lifts them above 0 V."""
    for ref in sorted(b.nl.parts, key=refkey):
        c = b.cls[ref]
        if not c or c[1] > 3.6:
            continue
        for nd in b.signal_pins(ref):
            src = b.sources(nd.net, "off")
            if not src:
                continue
            _, voff, why = b.tolerance(nd)
            det, worst_1k, worst = [], 0.0, 0.0
            for v, r, what, path in src:
                sn = path[-1].other if path else nd.net
                v_stiff = solve(b, nd.net, sn, v, 0.0)
                v_1k = solve(b, nd.net, sn, v, 1000.0)
                worst, worst_1k = max(worst, v_stiff), max(worst_1k, v_1k)
                det.append(f"{what} via {fmt_path(path)}: {v_1k:.2f} V with a 1k pull-up in the device, "
                           f"{v_stiff:.2f} V with a stiff 5 V output")
            if worst <= voff:
                continue
            if worst_1k <= voff:
                info.append(f"{nd} on {label(b, nd.net)}: {worst_1k:.2f} V with a 1k pull-up in the device, "
                            f"{worst:.2f} V with a stiff 5 V output (limit {voff:g} V)")
                continue
            det.append(f"limit with the part unpowered: {voff:g} V ({why}); the board's rails taken as 0 V, "
                       f"so these are lower bounds: with several lines driven, the unpowered +5V rises")
            findings.append(Finding(f"X {ref}.{nd.pin} {label(b, nd.net)}", "X",
                                    f"{nd} of {b.nl.parts[ref].value} on {label(b, nd.net)}: "
                                    f"a device with its own supply can take it to at least {worst_1k:.2f} V "
                                    f"through a 1k pull-up while the board is off", det))


def check_vih(b, findings):
    for ref, p in b.nl.parts.items():
        if p.value not in VIH:
            continue
        vih, pins = VIH[p.value]
        for pin in pins:
            net = p.pins[pin].net
            up = [x for x in b.pulls[net] if x[0] in b.rail and b.volts(x[0]) >= 4.5]
            drv = [nd for nd in b.nl.nets[net] if b.cls.get(nd.ref) and b.cls[nd.ref][1] <= 3.6
                   and nd.type in DRIVE]
            if drv and not up:
                findings.append(Finding(f"V {ref}.{pin} {label(b, net)}", "V",
                                        f"{ref}.{pin} needs {vih} V, driven by 3.3 V parts without a 5 V pull-up",
                                        [str(d) for d in drv]))


def refkey(r):
    i = len(r.rstrip("0123456789"))
    return (r[:i], int(r[i:] or 0))


# --------------------------------------------------------------------------
def load_decisions(path):
    if not os.path.exists(path):
        return []
    with open(path, "rb") as f:
        return tomllib.load(f).get("decision", [])


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--netlist", help="read this kicadxml netlist instead of exporting one")
    ap.add_argument("--decisions", default=os.path.join(HERE, "decisions.toml"))
    ap.add_argument("-v", "--verbose", action="store_true", help="also list the pins that are OK")
    a = ap.parse_args()

    if a.netlist:
        nl = load(a.netlist)
    else:
        with tempfile.TemporaryDirectory() as d:
            nl = load(export(os.path.join(d, "compact64.xml")))
    b = Board(nl)

    unknown = sorted({nd.net for p in nl.parts.values() for nd in p.pins.values()
                      if nd.type == "power_in" and not b.is_rail(nd.net)})
    findings = []
    for n in unknown:
        findings.append(Finding(f"R {short(n)}", "R", f"supply net {n} has no rail; add it to RAILS"))
    ok = check_levels(b, findings)
    feed_info = []
    check_backfeed(b, findings, feed_info)
    off_info = []
    check_board_off(b, findings, off_info)
    check_vih(b, findings)

    decisions = load_decisions(a.decisions)
    used = set()
    for f in findings:
        for i, d in enumerate(decisions):
            if fnmatch.fnmatchcase(f.id, d["id"]):
                f.decision = d
                used.add(i)
                break

    print("Parts by supply")
    by = defaultdict(list)
    for ref, c in b.cls.items():
        if c:
            by[(c[1], c[2], short(c[0]))].append(ref)
    for (v, dom, r), refs in sorted(by.items()):
        print(f"  {r} ({v:g} V, {dom}): {' '.join(sorted(refs, key=refkey))}")
    rest = [r for r, c in b.cls.items() if not c and r[0] in "UY" and r != "Y1201"]
    print(f"  not checked (no supply pin, or a regulator between rails): {' '.join(sorted(rest, key=refkey))}")
    print()
    print("3.3 V pins on nets that can carry more than 3.6 V, protected:")
    for why, items in sorted(ok.items()):
        print(f"  {why}: {len(items)} pins")
        if a.verbose:
            for it in items:
                print(f"    {it}")
    print()
    print("Back-feeding: inputs on switched rails without a clamp to their supply, so not fed:")
    for x in feed_info:
        print(f"  {x}")
    print()
    print("Board off: pins over their limit only if a device with its own supply drives a stiff 5 V output:")
    for x in off_info:
        print(f"  {x}")
    print()
    titles = {"R": "Rails", "L": "Levels (5 V on 3.3 V pins)", "B": "Back-feeding (+3V3 up, switched rails off)",
              "X": "Board off, external device powered", "V": "Input levels of 5 V CMOS inputs"}
    open_ = 0
    for k in "RLBXV":
        fs = [f for f in findings if f.kind == k]
        print(f"{titles[k]}: {len(fs)} findings")
        for f in fs:
            d = f.decision
            tag = f"[{d['verdict']}]" if d else "[OPEN]"
            if not d:
                open_ += 1
            print(f"  {tag} {f.id}\n      {f.text}")
            for x in f.details:
                print(f"      - {x}")
            if d:
                print(f"      decision: {d['why']}" + (f" (see {d['see']})" if d.get("see") else ""))
        print()
    stale = [d["id"] for i, d in enumerate(decisions) if i not in used]
    if stale:
        print("Decisions that match no finding (remove them):")
        for s in stale:
            print(f"  {s}")
        print()
    problems = sum(1 for f in findings if f.decision and f.decision["verdict"] == "problem")
    print(f"{len(findings)} findings: {open_} without a decision, {problems} known problems.")
    return 1 if open_ or stale else 0


if __name__ == "__main__":
    sys.exit(main())
