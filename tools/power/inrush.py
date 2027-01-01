#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Stress of the input stage's MOSFETs and of F601 when the 12 V input returns
after a dip (#366): current, voltage, energy and junction temperature.

    inrush.py [-n runs] [case ...]      results in out/inrush.csv and on the terminal
Needs ngspice ($NGSPICE) and numpy, and uses rails.cir through run.py.
"""
import argparse
import csv
import os
import random
from concurrent.futures import ThreadPoolExecutor

import numpy as np

import run
from run import T0

# AO3401A (AOS rev 3.1), figure 11, single pulse: 0.34 K/W at 10 us, 1.2 at 0.1 ms,
# 4.4 at 1 ms and 12.5 at 10 ms (the curve times 125 K/W), fitted by a network with
# these time constants. Below 10 us, where the data sheet has no curve, it follows
# the square root of the time.
TAU = np.array([5e-7, 2e-6, 1e-5, 5e-5, 2.5e-4, 1.5e-3, 1e-2, 1e-1])  # s
RTH = np.array([0.061, 0.075, 0.129, 0.223, 1.258, 3.534, 6.964, 29.67])  # K/W
IDM = 27.0  # A, pulsed drain current
IMAX_F601 = 40.0  # A, the largest fault current of the 1812L250/24GR
T_START = 60.0  # junction at the event: 50 C in the case and 10 K from 2.5 A
TJ_MAX = 150.0


def integral(y, t):
    return float(((y[1:] + y[:-1]) / 2 * np.diff(t)).sum())


def heating(t, p):
    """Highest rise of the junction temperature for the power p(t), from cold."""
    x = np.zeros(len(TAU))
    top = 0.0
    for dt, pw in zip(np.diff(t), (p[1:] + p[:-1]) / 2):
        e = np.exp(-dt / TAU)
        x = x * e + pw * RTH * (1 - e)
        top = max(top, x.sum())
    return top


# Circuits: the one before #364 and the one of #364, which is in the schematic
BEFORE = dict(watch=0, vsup=0, sup=0, sup12=0, fix=0)
NOW = dict(watch=0, vsup=0, fix=3300)
OPTIONS = {"before": BEFORE, "now": NOW}

# The wide ranges of run.py, and for what decides the current: adapter capacitor
# and its resistance, cable with plug and jack (both conductors), F601 from Rmin
# to R1max. vtp is the threshold in the transistor's square law: figure 2 of the
# data sheet gives about 1.25 V for a part with the typical 0.9 V at 250 uA.
# rda and rdb: 32 to 65 mOhm in total at -6 V, so spread and temperature.
RANGES = {**run.RANGES, "vtp": (0.5, 1.65), "vtp2": (0.5, 1.65), "rda": (12e-3, 45e-3), "rdb": (12e-3, 45e-3),
          "cv": (0.8, 1.1), "rad": (10e-3, 50e-3), "lcab": (0.5e-6, 2e-6), "rcab": (40e-3, 150e-3),
          "rf601": (15e-3, 90e-3), "esr602": (0.3, 2), "kc604": (0.9, 1.1)}


def returns(ms, short):
    """The plug opens at T0 and the 12 V returns ms later; with short, the jack
    is shorted in between, which empties the board's capacitors at once."""
    ev = run.dip(ms, "SJ")
    if short:
        ev["SS"] = f"PWL(0 0 {T0 + 1e-6} 0 {T0 + 2e-6} 1 {T0 + ms * 1e-3 - 2e-6} 1 {T0 + ms * 1e-3 - 1e-6} 0)"
    return ev


def chatter(ms, _=None):
    """A bouncing plug: ten interruptions of ms, with the same time between them."""
    pts = [f"0 1 {T0} 1"]
    for k in range(10):
        a, b = T0 + 2 * k * ms * 1e-3, T0 + (2 * k + 1) * ms * 1e-3
        pts.append(f"{a + 1e-6} 0 {b} 0 {b + 1e-6} 1 {b + ms * 1e-3} 1")
    return {"SJ": f"PWL({' '.join(pts)})"}


def corners(n, event, short, extremes):
    rnd = random.Random(366)
    for _ in range(n):
        c = {k: float(f"{rnd.choice(r) if extremes and rnd.random() < 0.67 else rnd.uniform(*r):.4g}") for k, r in RANGES.items()}
        ms = round(0.2 * (10 if event is chatter else 100) ** rnd.random(), 3)  # 0.2 to 20 ms, or to 2 ms
        yield {**c, **FIXED, "ev": event(ms, short)}, ms


FIXED = dict(d602=1, pair="AO3401B")
CASES = {"dip": (returns, False, False), "dip-extremes": (returns, False, True),
         "short-extremes": (returns, True, True), "chatter-extremes": (chatter, False, True)}

# One value at a time, from a middle corner with a dip that empties the board
MIDDLE = dict(i5=1.5, i33=0.8, ican=0.2, sup=3.08, sup12=9.2, cv=1, vtp=1.25, vtp2=1.25, rad=30e-3, lcab=1e-6,
              rcab=80e-3, rf601=40e-3, esr602=1, **FIXED)
STIFF = dict(rad=5e-3, lcab=0.3e-6, rcab=15e-3, rf601=15e-3)
SWEEP = [("middle", {})] + [(f"{k}={x:g}", {k: x}) for k, xs in dict(
    rad=(5e-3, 50e-3), lcab=(0.3e-6, 0.5e-6, 2e-6), rcab=(15e-3, 40e-3, 150e-3, 250e-3), rf601=(15e-3, 90e-3),
    esr602=(0.03, 0.3, 2), cv=(0.5, 0.8, 1.1), cad=(0.47e-3, 2.2e-3), vin=(11.4, 12.6)).items() for x in xs] + [
    ("on-resistance low", dict(rda=12e-3, rdb=12e-3)), ("on-resistance high", dict(rda=45e-3, rdb=45e-3)),
    ("one low, one high", dict(rda=12e-3, rdb=45e-3, vtp=0.5, vtp2=1.65)),
    ("stiff source", STIFF), ("stiff source, one low, one high", dict(STIFF, rda=12e-3, rdb=45e-3, vtp=0.5, vtp2=1.65))]
MOSFETS = {"Q601": ("i601", "qd", "prot"), "Q602": ("i602", "qd", "prot"), "Q606": ("i606", "prot", "main"),
           "Q607": ("i607", "prot", "main"), "Q604": ("i604", "main", "insw"), "Q605": ("i605", "main", "insw")}
INPUT = ("Q601", "Q602", "Q606", "Q607")


def measure(t, v, ret):
    w = t >= ret - 2e-6
    t, v = t[w], {k: x[w] for k, x in v.items()}
    m = {}
    for q, (i, a, b) in MOSFETS.items():
        cur, vds = np.abs(v[i]), np.abs(v[a] - v[b])
        p = cur * vds
        k = cur.argmax()
        m[f"{q}_A"] = cur[k]
        m[f"{q}_us"] = integral((cur > cur[k] / 2) * 1.0, t) * 1e6  # width at half the peak
        m[f"{q}_V"] = vds[k]  # at the peak of the current
        m[f"{q}_W"] = p.max()
        m[f"{q}_mJ"] = integral(p, t) * 1e3
        m[f"{q}_K"] = heating(t, p)
    both = v["i601"] + v["i602"]
    m["F601_A"] = np.abs(both).max()
    m["F601_A2s"] = integral(both**2, t)
    m["pair_A"] = np.abs(v["i606"] + v["i607"]).max()
    m["vgs606_V"] = (v["prot"] - v["pswg"])[0]
    m["main_V"] = v["main"][0]
    m["prot_V"] = v["prot"].max()
    return m


def simulate(name, corner, ms):
    ret = T0 + ms * 1e-3
    stop = ret + 8e-3 + (18 * ms * 1e-3 if "chatter" in name else 0)
    for tmax in ("5u", "2u"):  # ngspice sometimes gives up on a step
        t, v = run.simulate(run.deck(name, {}, corner, stop, start=T0 - 1e-4, tmax=tmax))
        if t[-1] > stop - 1e-4:
            return measure(t, v, ret)
    print(f"{name}: no result, the simulation does not converge")
    return None


def sweep(option):
    print(f"== {option}: one value at a time, worst MOSFET of Q601, Q602, Q606 and Q607")
    jobs = [(f"inrush-sweep-{k}-{int(short)}", {**MIDDLE, **c, **OPTIONS[option], "ev": returns(2.5, short)}, 2.5)
            for k, (_, c) in enumerate(SWEEP) for short in (False, True)]
    with ThreadPoolExecutor(int(os.environ.get("JOBS", "2"))) as ex:
        ms = list(ex.map(lambda j: simulate(*j), jobs))
    for k, (name, _) in enumerate(SWEEP):
        print(f"  {name:34}" + "   ".join(
            f"{what} {m['pair_A']:5.1f} A, one {max(m[q + '_A'] for q in INPUT):5.1f} A, +{max(m[q + '_K'] for q in INPUT):3.0f} K"
            for what, m in (("dip", ms[2 * k]), ("short", ms[2 * k + 1]))))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-n", type=int, default=150, help="runs of each case")
    ap.add_argument("case", nargs="*", help="option:case, for example now:dip, or now:sweep")
    a = ap.parse_args()
    os.makedirs(run.OUT, exist_ok=True)
    for name in [x for x in a.case if x.endswith(":sweep")]:
        sweep(name.split(":")[0])
        a.case.remove(name)
        if not a.case:
            return
    names = a.case or [f"{o}:{c}" for o in OPTIONS for c in CASES]
    jobs = [(name, k, {**c, **OPTIONS[name.split(":")[0]]}, ms) for name in names
            for k, (c, ms) in enumerate(corners(a.n, *CASES[name.split(":")[1]]))]
    with ThreadPoolExecutor(int(os.environ.get("JOBS", "2"))) as ex:
        found = list(ex.map(lambda j: simulate(f"inrush-{j[0].replace(':', '-')}-{j[1]}", j[2], j[3]), jobs))
    rows = [{"case": j[0], "ms": j[3], **m, "corner": " ".join(f"{k}={x}" for k, x in j[2].items() if k != "ev")}
            for j, m in zip(jobs, found) if m]
    with open(os.path.join(run.OUT, "inrush.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, rows[0])
        w.writeheader()
        w.writerows({k: (f"{x:.4g}" if isinstance(x, float) else x) for k, x in r.items()} for r in rows)
    for name in names:
        rs = [r for r in rows if r["case"] == name]
        print(f"== {name}: {len(rs)} runs; the run with the highest current, and the hottest one")
        for q in MOSFETS:
            i, h = (max(rs, key=lambda r: r[f"{q}_{k}"]) for k in "AK")
            print(f"  {q}  {i[q + '_A']:5.1f} A ({i[q + '_A'] / IDM:4.0%} of IDM) for {i[q + '_us']:4.0f} us at {i[q + '_V']:5.2f} V"
                  f"  | hottest: {h[q + '_A']:5.1f} A, {h[q + '_W']:4.0f} W, {h[q + '_mJ']:5.2f} mJ"
                  f"  +{h[q + '_K']:3.0f} K, {h[q + '_K'] + T_START:3.0f} C; dip {h['ms']:.2g} ms, gate at {h['vgs606_V']:.1f} V")
        x = {k: max(r[k] for r in rs) for k in ("F601_A", "F601_A2s", "pair_A", "prot_V")}
        print(f"  F601  {x['F601_A']:5.1f} A ({x['F601_A'] / IMAX_F601:4.0%} of Imax)  {x['F601_A2s']:.3f} A2s;"
              f"  Q606 and Q607 together {x['pair_A']:.1f} A;  12V_PROT {x['prot_V']:.1f} V")


if __name__ == "__main__":
    main()
