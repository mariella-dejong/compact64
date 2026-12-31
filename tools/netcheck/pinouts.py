#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Compare the C64 chips and ports with their original pinouts (#113).

The nets on U201 (8500), U504 (8565), U1701 (8580), U1702 (4066), the
expansion, user, cassette, serial and control ports are compared, pin by
pin, with the tables below. Sources: Commodore's schematic of assembly
250469 rev. B, service manual 314001-03 (page 13, serial and user port),
and, as a second source for the ports, the replica's 250407 layout.

For the serial socket the pin numbers are not enough: its maker numbers the
contacts in another order than Commodore, and a serial cable connects
positions, not numbers. So the net in each hole of the footprint is checked
too. Exits with status 1 on a mismatch.
"""

import argparse
import os
import re
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from netlist import REPO, export, load, short  # noqa: E402

DIN = os.path.join(REPO, "hardware", "components", "compact64.pretty",
                   "DIN-6_Minlenda_MLD-DS-6-03-08_Horizontal.kicad_mod")


def bus(name, bits, first, step=1):
    return {str(first + i * step): f"{name}{b}" for i, b in enumerate(bits)}


def table(text):
    return dict(x.split("=", 1) for x in text.split())


# Signals as net names without the sheet path. Lines behind a series
# resistor or a ferrite bead are followed one step (see `reach`).
CHIPS = {
    "U201": {**table(r"1=PHI0_IN 2=RDY 3=~{IRQ} 4=~{NMI} 5=CAEC 6=+5V 21=GND 22=A14 23=A15 "
                     r"24=CASS_MOTOR 25=CASS_SENSE 26=CASS_WRT 27=~{CHAREN} 28=~{HIRAM} "
                     r"29=~{LORAM} 38=R\~{W} 39=PHI2 40=~{RESET}"),
             **bus("A", range(14), 7), **bus("D", range(7, -1, -1), 30)},
    "U504": {**table(r"8=~{IRQ} 9=~{LP} 10=~{VIC} 11=R\~{W} 12=BA 13=CAN+5V 14=CHROMA "
                     r"15=SYNC_LUMA 16=AEC 17=PHI0_IN 18=~{RAS} 19=~{CAS} 20=GND 21=COLOR_CLK "
                     r"22=DOT_CLOCK_IN 23=A11 39=D7 40=CAN+5V"),
             **bus("D", range(6, -1, -1), 1), **bus("VA", range(8), 24),
             **bus("A", range(8, 11), 32), **bus("COLORD", range(3, -1, -1), 35)},
    "U1701": {**table(r"5=~{RESET} 6=PHI2 7=R\~{W} 8=~{SID_ENABLE} 14=GND 25=+5V 28=+9V"),
              **bus("A", range(5), 9), **bus("D", range(8), 15)},
    "U1702": table("1=POTBX 4=POTBY 5=CIA1_PA7 6=CIA1_PA6 7=GND 8=POTAX 11=POTAY "
                   "12=CIA1_PA6 13=CIA1_PA7 14=+5V"),
}

PORTS = {
    "J201": {**table(r"1=GND 2=+5V 3=+5V 4=~{IRQ} 5=R\~{W} 6=DOT_CLOCK_IN 7=~{I/O1} 8=~{GAME} "
                     r"9=~{EXROM} 10=~{I/O2} 11=~{ROML} 12=BA 13=~{DMA} 22=GND A=GND B=~{ROMH} "
                     r"C=~{RESET} D=~{NMI} E=PHI2 Z=GND"),
             **bus("D", range(7, -1, -1), 14),
             **{p: f"A{15 - i}" for i, p in enumerate("FHJKLMNPRSTUVWXY")}},
    "J202": {"A,1": "GND", "B,2": "+5V", "C,3": "CASS_POWER", "D,4": "CASS_RD",
             "E,5": "CASS_WRT", "F,6": "CASS_SENSE"},
    "J1502": table("1=JOYB0 2=JOYB1 3=JOYB2 4=JOYB3 5=POTBY 6=JOYBTNB 7=+5V 8=GND 9=POTBX"),
    "J1503": table("1=JOYA0 2=JOYA1 3=JOYA2 4=JOYA3 5=POTAY 6=JOYBTNA 7=+5V 8=GND 9=POTAX"),
    # 10 and 11 carried 9 V AC and are left open on purpose (#37).
    "J1602": {**table(r"1=GND 2=+5V 3=~{RESET} 4=/CIA1/CNT 5=/CIA1/SP 6=/CIA2/CNT 7=/CIA2/SP "
                      r"8=~{PC} 9=ATN 12=GND A=GND B=~{FLAG} M=PA2 N=GND"),
              **{p: f"PB{i}" for i, p in enumerate("CDEFHJKL")}},
}

# Commodore's contact numbers of the serial port.
SERIAL = {1: "CASS_RD", 2: "GND", 3: "ATN", 4: "CLK", 5: "DATA", 6: "~{RESET}"}
# Holes of the socket's footprint (mm, front of the socket towards +y) and
# Commodore's number of the contact there. Seen from the front, key at the
# top: 1 top right, 2 lower right, 3 bottom, 4 lower left, 5 top left, 6 centre.
SERIAL_HOLES = {(0.0, 0.0): 1, (-2.5, -2.5): 2, (-7.5, 0.0): 3, (-12.5, -2.5): 4,
                (-15.0, 0.0): 5, (-7.5, -5.1): 6}


def reach(nl, net):
    """The net and the nets one series resistor (up to 100 Ohm) or bead away."""
    out = {net}
    if net in ("GND", "+5V", "+3V3", "+9V"):
        return out
    for nd in nl.nets.get(net, []):
        p = nl.parts[nd.ref]
        if len(p.pins) == 2 and (nd.ref.startswith("FB") or
                                 (nd.ref.startswith("R") and p.value in ("27", "33", "100"))):
            out |= {x.net for x in p.pins.values()}
    return out


def matches(nl, net, want):
    m = re.fullmatch(r"/(CIA[12])/(.*)", want)
    if m:  # the same name on two sheets
        return any(n.startswith("/" + m[1]) and short(n) == m[2] for n in reach(nl, net))
    return any(short(n) == want or short(n).endswith("/" + want) for n in reach(nl, net))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--netlist", help="kicadxml netlist (default: export it)")
    a = ap.parse_args()
    if a.netlist:
        nl = load(a.netlist)
    else:
        with tempfile.TemporaryDirectory() as d:
            nl = load(export(os.path.join(d, "net.xml")))
    bad = checked = 0

    def check(where, net, want):
        nonlocal bad, checked
        checked += 1
        if net is None or not matches(nl, net, want):
            bad += 1
            print(f"[MISMATCH] {where}: {short(net) if net else 'no such pin'}, original: {want}")

    for ref, pins in {**CHIPS, **PORTS}.items():
        for pin, want in pins.items():
            check(f"{ref}.{pin}", nl.net_of(ref, pin), want)

    with open(DIN, encoding="utf-8") as f:
        pads = re.findall(r'\(pad\s+"(\w+)"\s+\w+\s+\w+\s+\(at\s+(\S+)\s+([^\s)]+)', f.read())
    holes = {(float(x), float(y)): n for n, x, y in pads}
    for xy, contact in SERIAL_HOLES.items():
        pad = holes.get(xy)
        check(f"J1601, contact {contact} of the C64 serial port (pad {pad})",
              nl.net_of("J1601", pad) if pad else None, SERIAL[contact])

    print(f"{checked} pins checked, {bad} mismatches")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
