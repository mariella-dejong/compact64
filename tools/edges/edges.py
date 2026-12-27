#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Edge times and logic levels of the main board, worst case (#113, #288).

    edges.py [--netlist compact64.xml]     writes results.md

Pull-up values and their rails come from the netlist, the bus deadlines from
tools/timing/budget.toml. The serial bus is an ngspice transient ($NGSPICE);
everything else is an RC network with a closed solution.
"""
import argparse
import math
import os
import re
import subprocess
import sys
import tempfile
import tomllib

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
sys.path[:0] = [os.path.join(TOOLS, "netcheck"), os.path.join(TOOLS, "timing")]
import budget  # noqa: E402
import netlist  # noqa: E402

V5 = (4.75, 5.25)
V33 = (3.135, 3.465)
RTOL = 0.01  # 1 % resistors, and as much again for temperature is ignored
# RP2350 (data sheet, table 1683): VIH 2.0 V, VIL 0.8 V, VOH 2.62 V and VOL 0.5 V at the
# rated current of the drive setting
VIH, VIL, VOH, VOL = 2.0, 0.8, 2.62, 0.5
CAPS = (40, 70, 100, 150, 200)

# net, pull-up, rail
PULLUPS = {
    "~VA14": ("R1629", "+5V"), "~VA15": ("R1630", "+5V"),
    "~IRQ": ("R1533", "+5V"), "~NMI": ("R1627", "+5V"),
    "PB0 (user port)": ("R1615", "+5V"), "CNT, SP": ("R1532", "+5V"),
    "CASS_RD, SRQ": ("R1534", "+5V"), "joystick lines": ("R1511", "+5V"),
    "~RESET": ("R201", "+5V"),
    "I2C SDA": ("R1306", "+3V3"), "I2C SCL": ("R1312", "+3V3"),
    "EEPROM SDA": ("R1407", "+3V3"), "EEPROM SCL": ("R1408", "+3V3"),
    "serial DATA": ("R1607", "+5V"), "serial ATN": ("R1608", "+5V"), "serial CLK": ("R1609", "+5V"),
}


def ohms(text):
    m = re.fullmatch(r"([\d.]+)([kKM]?)(\d*)", text)
    if not m:
        raise SystemExit(f"cannot read the value {text!r}")
    mul = {"": 1, "k": 1e3, "K": 1e3, "M": 1e6}[m[2]]
    return float(m[1] + ("." + m[3] if m[3] else "")) * mul


def pullups(nl):
    out = {}
    for name, (ref, rail) in PULLUPS.items():
        nets = {n.net for n in nl.parts[ref].pins.values()}
        if rail not in nets:
            raise SystemExit(f"{ref} ({name}) no longer goes to {rail}: {nets}")
        out[name] = ohms(nl.parts[ref].value)
    return out


def rise_ns_per_pf(r, supply, level):
    """From 0 V to `level`: a little pessimistic, as the line starts at VOL."""
    return r * (1 + RTOL) * math.log(supply / (supply - level)) * 1e-3


def fall_ns(r, supply, ma, c):
    """From the rail to 0.8 V with an output of the given drive setting."""
    ron = VOL / ma * 1e3
    low = supply * ron / (r * (1 - RTOL) + ron)
    return r * ron / (r + ron) * c * 1e-3 * math.log((supply - low) / (VIL - low))


def table(head, rows):
    return ["| " + " | ".join(head) + " |", "| " + " | ".join(["---"] + ["---:"] * (len(head) - 1)) + " |"] + [
        "| " + " | ".join(r) + " |" for r in rows]


def bank(model, r):
    """Largest C on ~VA14, ~VA15 that still meets each deadline of the budget."""
    rows = []
    k = rise_ns_per_pf(r, V5[0], VIH)
    paths = {p["id"]: p for p in model.paths}
    rise = model.params["cia.bank_rise"]["max"]
    for pid in ("bank-u1401", "bank-u301"):
        allowed = [model.eval(paths[pid]["slack"], c).lo + rise for c in model.conds]
        rows.append([f"`{pid}`: time for the rise"] + [f"{a:.1f} ns" for a in allowed])
        for rr in (r, 1000.0):
            rows.append([f"`{pid}`: largest C with {rr / 1000:g}k"] + [f"{a / (k * rr / r):.0f} pF" for a in allowed])
    return table(["", *[c["name"] for c in model.conds]], rows)


def serial(ndev, seg_m, corner):
    """One sender at the far end, or U1602, on a daisy chain of ndev devices."""
    hot = corner == "worst"
    vcc = 5.25 if hot else 5.0
    ron = 33 if hot else 17  # SN74LVC06A: 0.8 V at 24 mA (125 C) or about 0.4 V
    rdev = 950 if hot else 1000
    cdev = "100p" if hot else "50p"
    cpm = 150e-12 if hot else 100e-12  # shielded DIN cable per metre, an assumption
    lines = [f"serial bus {ndev} {seg_m}", f"V5 v5 0 {vcc}", f"R1609 v5 brd {1000 * (0.99 if hot else 1)}",
             "Vg g 0 PWL(0 0 1u 0 1.003u 1 21u 1 21.003u 0)",
             ".model SW SW(vt=0.5 vh=0.1 ron=%g roff=10meg)" % ron, "S1 brd 0 g 0 SW",
             "Cbrd brd 0 40p",
             "Lfb brd n0 0.15u", "Rfb brd n0 100"]
    for i in range(1, ndev + 1):
        lines.append(f"T{i} n{i - 1} 0 n{i} 0 Z0=60 TD={cpm * 60 * seg_m}")
        lines += [f"Rd{i} v5 n{i} {rdev}", f"Cd{i} n{i} 0 {cdev}", f"D{i} 0 n{i} DCL"]
    lines += [".model DCL D(Is=1e-12 Rs=10)", "Dtvs 0 brd DCL", f".tran 1n 40u 0 2n", ".control", "run",
              f"let far=v(n{ndev})",
              "meas tran vol find far at=20u",
              "meas tran vbrd find v(brd) at=20u",
              f"meas tran tf trig v(g) val=0.5 rise=1 targ far val={VIL} fall=last",
              f"meas tran tr trig v(g) val=0.5 fall=1 targ far val={VIH} rise=last",
              "meas tran vmin min v(brd)", ".endc", ".end"]
    with tempfile.TemporaryDirectory() as d:
        deck = os.path.join(d, "serial.cir")
        with open(deck, "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
        r = subprocess.run([os.environ.get("NGSPICE", "ngspice"), "-b", deck], capture_output=True, text=True)
    got = dict(re.findall(r"^(\w+)\s*=\s*([-\d.e+]+)", r.stdout, re.M))
    f = lambda k, s=1: f"{float(got[k]) * s:.2f}" if k in got else "never"
    i_ma = (ndev * vcc / rdev + vcc / 1000) * 1e3
    return [f"{ndev} x {seg_m} m, {corner}", f"{i_ma:.0f} mA", f("vbrd") + " V", f("vol") + " V",
            (f("tf", 1e6) + " us") if float(got["vol"]) < VIL else "not reached", f("tr", 1e6) + " us", f("vmin") + " V"]


# Levels: driver, its worst high and low under the board's load, receivers with
# their VIH and VIL, note
LEVELS = [
    ("U1401, U1501, U1601 D0 to D7 (rated current)", VOH, VOL, "6510, 8565, SID data", 2.0, 0.8),
    ("U305, U505, U506, U508 (74LVC, 100 uA)", V33[0] - 0.2, 0.2, "6510, 8565, SID, cartridge", 2.0, 0.8),
    ("U305, U505, U506, U508 (74LVC, 12 mA)", 2.2, 0.4, "6510, 8565, SID, cartridge", 2.0, 0.8),
    ("U1202, U1203 (AHCT, 8 mA)", 3.8, 0.44, "8565 colour and dot clock", 2.0, 0.8),
    ("Y1202 (3.3 V, 4 mA)", V33[0] - 0.6, 0.6, "U1201 to U1203 (AHCT)", 2.0, 0.8),
    ("6510 A0 to A15, D, R/~W", 2.4, 0.5, "RP2354B, 74LVC", 2.0, 0.8),
    ("8565 VA, D, ~RAS, ~CAS, AEC, BA (6567 figures)", 2.4, 0.4, "RP2354B, 74LVC", 2.0, 0.8),
    ("8565 PHI0 (6567 figures)", 2.4, 0.4, "6510 clock input", 2.4, 0.4),
    ("SID D0 to D7 (6581 figures)", 2.4, 0.4, "6510 data", 2.0, 0.8),
]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--netlist", help="kicadxml export; without it the schematic is exported")
    a = ap.parse_args()
    path = a.netlist
    if not path:
        path = os.path.join(tempfile.mkdtemp(), "compact64.xml")
        netlist.export(path)
    pu = pullups(netlist.load(path))
    with open(os.path.join(TOOLS, "timing", "budget.toml"), "rb") as f:
        model = budget.Model(tomllib.load(f))

    out = ["<!-- Written by tools/edges/edges.py; do not edit by hand. -->", "", "# Edges and levels, worst case", "",
           "## Rise of a released line", "",
           "Time from release to 2.0 V in ns (3.3 V nets: 30 % to 70 %, as the I2C specification counts it),"
           " with the supply 5 % low and the resistor 1 % high.", ""]
    rows = []
    for name, r in pu.items():
        if PULLUPS[name][1] == "+5V":
            k = rise_ns_per_pf(r, V5[0], VIH)
        else:
            k = r * (1 + RTOL) * math.log(0.7 / 0.3) * 1e-3
        rows.append([f"{name} ({PULLUPS[name][0]}, {r / 1000:g}k)"] + [f"{k * c:.0f}" for c in CAPS])
    out += table(["Net", *[f"{c} pF" for c in CAPS]], rows)
    out += ["", "## Fall to 0.8 V, ns", "", "RP2350 output at its worst VOL (0.5 V at the rated current), supply 5 % high.", ""]
    out += table(["Pull-up, drive", *[f"{c} pF" for c in CAPS]],
                 [[f"{r / 1000:g}k, {ma} mA"] + [f"{fall_ns(r, V5[1], ma, c):.0f}" for c in CAPS]
                  for r, ma in ((1500, 4), (1500, 8), (3300, 4), (1000, 8))])
    out += ["", "## ~VA14, ~VA15 against bus-timing.md", ""] + bank(model, pu["~VA14"])
    k33 = rise_ns_per_pf(3300, V5[0], VIH)
    out += ["", "## Largest capacitance of the other lines", ""]
    ph2 = {c["id"]: model.value("vic.tph", c).lo for c in model.conds}
    rows = [["~IRQ, ~NMI high within one half cycle"] + [f"{t / k33:.0f} pF" for t in ph2.values()],
            ["User port, CNT, SP high within one cycle, less 100 ns for the controller"] +
            [f"{(model.cycle_ns[c] - 100) / k33:.0f} pF" for c in ph2],
            ["I2C at 400 kHz (300 ns), 4.7k"] + [f"{300 / (4.7 * (1 + RTOL) * math.log(7 / 3)):.0f} pF"] * 4,
            ["I2C at 400 kHz (300 ns), 2.2k"] + [f"{300 / (2.2 * (1 + RTOL) * math.log(7 / 3)):.0f} pF"] * 4,
            ["I2C at 100 kHz (1000 ns), 4.7k"] + [f"{1000 / (4.7 * (1 + RTOL) * math.log(7 / 3)):.0f} pF"] * 4]
    out += table(["", *[c["name"] for c in model.conds]], rows)
    out += ["", "## Data bus driven by an RP2354B", "",
            "3.3 V push-pull output at its worst resistance into the bus: time to 2.0 V and to 0.8 V, ns.", ""]
    rows = []
    for ma in (2, 4, 8, 12):
        rh, rl = (3.3 - VOH) / ma * 1e3, VOL / ma * 1e3
        rows.append([f"{ma} mA"] + [f"{rh * c * 1e-3 * math.log(3.3 / 1.3):.0f} / {rl * c * 1e-3 * math.log(5 / 0.8):.0f}" for c in CAPS])
    out += table(["Drive setting", *[f"{c} pF" for c in CAPS]], rows)
    out += ["", "## Serial bus", "",
            "U1602 pulls a line low and releases it; ngspice, a daisy chain with a 1k pull-up in every device.", ""]
    out += table(["Devices", "Sink current", "Low at U1602", "Low at the far end", "Fall to 0.8 V", "Rise to 2.0 V", "Lowest at U1602"],
                 [serial(n, m, c) for c in ("typical", "worst") for n, m in ((1, 1), (2, 1), (3, 2), (4, 2), (5, 2))])
    out += ["", "A board that is off, with `n` devices switched on (all pull-ups 1k, +5V held at 0 V): "
            + ", ".join(f"{n}: {5 * n / (n + 1):.2f} V" for n in range(1, 6)) + ". The RP2350 allows 3.63 V without its supply.",
            "", "## Levels", ""]
    out += table(["Driver", "Receiver", "High", "Margin", "Low", "Margin "],
                 [[d, rc, f"{h:.2f} V", f"{h - ih:.2f} V", f"{lo:.2f} V", f"{il - lo:.2f} V"] for d, h, lo, rc, ih, il in LEVELS])
    text = "\n".join(out) + "\n"
    with open(os.path.join(HERE, "results.md"), "w", encoding="utf-8") as f:
        f.write(text)
    print(text)


if __name__ == "__main__":
    main()
