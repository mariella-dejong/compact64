#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Run the power sequencing cases of rails.cir over their corners (#113 risk 4).

    run.py [case ...]      results in out/rails.csv and on the terminal
Needs ngspice ($NGSPICE) and numpy.
"""
import csv
import os
import random
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "out")
NGSPICE = os.environ.get("NGSPICE", "ngspice")
COLS = "jack prot main insw v5 v33 can v9 pg pon viol vcan sg i604 i605 i606 i607 qd i601 i602 gate pswg".split()

T0 = 60e-3  # the event; the board has been up since about 35 ms
ON = "1"
OFF_AT = f"PWL(0 1 {T0} 1 {T0 + 1e-6} 0)"
CMD = "PWL(0 0 20m 0 20.001m 1)"  # POWER_ON 20 ms after the adapter

NOM = dict(vin=12, vtp=0.9, vtp2=0.9, k12=0.55, k9=0.6, k5=0.8, k3=0.9, i5=0.8, i33=0.3, ican=0.12,
           ldo=3.3, cad=1e-3, vsup=2.2, watch=1, tfail=1e9, fix=0,
           sup=0, tpd=50e-6, rpd=80e3, vtn=1.05, kc603=1, iss=180e-6, sup12=0, rdiv=3377, cdiv=10e-9, kc801=1,
           # adapter and cable, F601, D602, C602's resistance, C604, drain resistances, ceramics (inrush.py varies them)
           rad=30e-3, lcab=1e-6, rcab=40e-3, rf601=40e-3, d602=0, esr602=1, kc604=1, rda=20e-3, rdb=20e-3, cv=0, pair="AO3401A")
# Loads: the corners that pull +3V3 and +5V apart, and the capacitors with them.
LOADS = [dict(i5=i5, i33=i33) for i5, i33 in ((0.05, 0.05), (0.05, 0.8), (0.4, 0.3), (1.5, 0.05), (1.5, 0.8))]
CAPS = [dict(), dict(k5=1.1, k3=0.6), dict(k5=0.5, k3=1.1)]


DIPS = (0.5, 1, 1.5, 2, 3, 5, 10, 30)


def dip(ms, sw):
    a = T0 + ms * 1e-3
    return {sw: f"PWL(0 1 {T0} 1 {T0 + 1e-6} 0 {a} 0 {a + 1e-6} 1)"}


# case: (event, corners, stop time in s)
CASES = {
    "power-up": ({}, [dict(vtp=v, vtp2=w, k12=k, vin=u) for v, w in ((0.5, 0.5), (0.9, 0.9), (1.3, 1.3), (0.5, 1.3)) for k in (0.4, 1.0) for u in (11.4, 12.6)], 60e-3),
    "power-off": ({"SP": OFF_AT}, [{**l, **c} for l in LOADS for c in CAPS], 160e-3),
    "unplug": ({"SJ": OFF_AT}, [{**l, **c} for l in LOADS for c in CAPS], 160e-3),
    "mains-off": ({"SM": OFF_AT}, [dict(cad=2.2e-3, **l, **c) for l in LOADS for c in CAPS], 260e-3),
    "power-on-low": ({"CMD": f"PWL(0 0 20m 0 20.001m 1 {T0} 1 {T0 + 1e-6} 0)"}, [{**l, **c} for l in LOADS for c in CAPS], 160e-3),
    "input-short": ({"SS": f"PWL(0 0 {T0} 0 {T0 + 1e-6} 1)", "SJ": OFF_AT}, [{**l, **c} for l in LOADS for c in CAPS], 100e-3),
    "u1001-fails": ({}, [{**l, "ldo": d, "tfail": T0} for l in LOADS for d in (3.234, 3.366)], 100e-3),
    "fixed-u1001-fails": ({}, [{**l, "ldo": d, "tfail": T0, "fix": 4700} for l in LOADS for d in (3.234, 3.366)], 100e-3),
    **{f"brown-out-{ms}ms": (dip(ms, "SJ"), [{**l, "vsup": u, "watch": w} for l in LOADS for u, w in ((2.7, 1), (1.5, 0))], 130e-3)
       for ms in DIPS},
    # the same with the proposed fast turn-off of the input switch
    **{f"fixed-{ms}ms": (dip(ms, "SJ"), [{**l, "vsup": u, "watch": w, "fix": 4700} for l in LOADS for u, w in ((2.7, 1), (1.5, 0))], 130e-3)
       for ms in DIPS},
    # and with a 2.93 V detector on +3V3 (2.85 V at its lowest) that holds Q603 off
    **{f"detector-{ms}ms": (dip(ms, "SJ"), [{**l, "vsup": 2.85, "watch": 1, "fix": 4700} for l in LOADS], 130e-3) for ms in DIPS},
    "detector-u1001-fails": ({}, [{**l, "ldo": 3.234, "tfail": T0, "vsup": 2.85, "watch": 1, "fix": 4700} for l in LOADS], 100e-3),
    "fixed-power-up": ({}, [dict(vtp=v, vtp2=w, k12=1, vin=12.6, fix=4700) for v, w in ((0.5, 0.5), (0.5, 1.3), (1.3, 1.3))], 60e-3),
    **{f"restart-{ms}ms": ({"CMD": f"PWL(0 0 20m 0 20.001m 1 {T0} 1 {T0 + 1e-6} 0 {T0 + ms * 1e-3} 0 {T0 + ms * 1e-3 + 1e-6} 1)"},
                          [dict(l, vtp=v) for l in LOADS[::2] for v in (0.5, 1.3)], 180e-3) for ms in (5, 20, 60)},
}


# Voltage supervisor TLV803EA30 on RUN (#332), alone and with changes at the
# input switch (#333). None of them relies on the firmware (watch, vsup).
#   sv      the supervisor alone
#   sv-fix  and 4.7k and 1N4148W at Q603's drain (option 2 of #333)
#   sv-12v  and 3.3k instead, and a TLV803R on 12V_MAIN behind
#           10k/4.02k, which pulls the gate of Q603 low
OPTIONS = {
    "now": {},
    "sv": dict(watch=0, vsup=0),
    "sv-fix": dict(watch=0, vsup=0, fix=4700),
    "sv-12v": dict(watch=0, vsup=0, fix=3300),
}
RANGES = dict(i5=(0.05, 2), i33=(0.05, 1), ican=(0.06, 0.26), k12=(0.15, 0.6), k5=(0.35, 0.9), k3=(0.5, 1),
              vtp=(0.5, 1.3), vtp2=(0.5, 1.3), vtn=(0.65, 1.45), kc603=(0.9, 1.1), iss=(133e-6, 244e-6),
              sup=(3.018, 3.142), tpd=(10e-6, 50e-6), rpd=(36e3, 189e3), sup12=(8.87, 9.73), vin=(11.4, 12.6),
              ldo=(3.234, 3.366), cad=(0.47e-3, 2.2e-3), kc801=(0.1, 1))


def corners(option, n, extremes=False, **more):
    """n random corners, the same ones for every option; half of the
    interruptions between 0.5 and 2 ms, the rest up to 20 ms. With extremes,
    two thirds of the values sit at an end of their range (0.5 to 3 ms)."""
    rnd = random.Random(333)
    out = []
    for i in range(n):
        c = {k: float(f"{rnd.choice((*r, rnd.uniform(*r))) if extremes else rnd.uniform(*r):.4g}") for k, r in RANGES.items()}
        ms = 0.5 * 6 ** rnd.random() if extremes else 0.5 * 4 ** rnd.random() if i % 2 else 2 * 10 ** rnd.random()
        if option == "now":
            c.update(sup=0, sup12=0, vsup=rnd.choice((1.5, 2.7)), watch=rnd.choice((0, 1)))
        elif option != "sv-12v":
            c["sup12"] = 0
        c.update(OPTIONS[option], **{k: v(ms) if callable(v) else v for k, v in more.items()})
        out.append(c)
    return out


for _o in OPTIONS:
    CASES[f"{_o}-dips"] = ({}, corners(_o, 120, ev=lambda ms: dip(round(ms, 3), "SJ")), 100e-3)
    CASES[f"{_o}-extremes"] = ({}, corners(_o, 200, True, ev=lambda ms: dip(round(ms, 3), "SJ")), 85e-3)
    CASES[f"{_o}-u1001"] = ({}, corners(_o, 40, tfail=T0), 100e-3)
    CASES[f"{_o}-short"] = (CASES["input-short"][0], corners(_o, 40), 80e-3)
    CASES[f"{_o}-off"] = ({"SP": OFF_AT}, corners(_o, 40), 100e-3)
    CASES[f"{_o}-unplugged"] = ({"SJ": OFF_AT}, corners(_o, 40), 100e-3)
    CASES[f"{_o}-rails-off"] = (CASES["power-on-low"][0], corners(_o, 40), 100e-3)
    CASES[f"{_o}-plug-power-up"] = ({}, corners(_o, 40), 60e-3)


def deck(name, event, corner, stop, extra="", back="", start=None, tmax="20u"):
    """With start, only the time from there on is saved, at the simulator's own steps."""
    p = {**NOM, **corner}
    event = {**event, **p.pop("ev", {})}
    with open(os.path.join(HERE, "rails.cir"), encoding="utf-8") as f:
        s = f.read()
    ev = {"SM": ON, "SJ": ON, "SS": "0", "SP": ON, "CMD": CMD, **event}
    if "power-up" in name:
        ev["SJ"] = "PWL(0 0 1m 0 1.001m 1)"  # hot plug into a running adapter
    s = s.replace("@PWRSW@", p.pop("pwrsw", "")).replace("{pair}", p.pop("pair"))
    s = s.replace("@TSTART@", str(start or 0)).replace("@LINEARIZE@", "linearize" if start is None else "")
    s = s.replace("@PARAMS@", "\n".join(f".param {k}={v}" for k, v in p.items()))
    s = s.replace("@CMD@", ev.pop("CMD")).replace("@EXTRA@", extra).replace("@BACK@", back)
    for k, v in ev.items():
        s = s.replace(f"@{k}@", v)
    out = os.path.join(OUT, name + ".txt")
    s = s.replace("@TSTOP@", str(stop)).replace("@TMAX@", tmax).replace("@OUT@", out)
    path = os.path.join(OUT, name + ".cir")
    for inc in ("values.inc", "parts.inc"):
        s = s.replace(f".include {inc}", f".include {os.path.join(HERE, inc)}")
    with open(path, "w", encoding="utf-8") as f:
        f.write(s)
    return path, out


def simulate(job):
    path, out = job
    if os.path.exists(out):
        os.remove(out)
    r = subprocess.run([NGSPICE, "-b", path], capture_output=True, text=True, timeout=900)
    if not os.path.exists(out):
        raise RuntimeError(f"{path}: " + (r.stdout + r.stderr)[-1500:])
    d = np.loadtxt(out, skiprows=1)
    if not os.environ.get("KEEP"):  # 7 MB each
        os.remove(out)
    return d[:, 0], dict(zip(COLS, d[:, 1:].T))


def first(t, cond, after):
    i = np.nonzero(cond & (t > after))[0]
    return t[i[0]] if len(i) else float("nan")


def measure(case, t, v, stop):
    dt = np.gradient(t)
    end = t[-1] < stop * 0.99
    ev = t > (0 if case.endswith("power-up") else T0)
    m = {"ended_early": int(end)}
    for k, n in (("viol", "5V"), ("vcan", "CAN")):  # the rail against the RP2350's pin limit
        m[f"over_{n}_V"] = v[k].max()
        m[f"over_{n}_us"] = (dt * (v[k] > 0)).sum() * 1e6
        # the plain criterion: over 3.63 V while +3V3 is below 2.97 V, its lowest valid value
        r = v["v5" if n == "5V" else "can"]
        low = ev & (v["v33"] < 2.97)
        m[f"plain_{n}_V"] = (r[low] - 3.63).max() if low.any() else float("nan")
        m[f"plain_{n}_us"] = (dt * (low & (r > 3.63))).sum() * 1e6
    m["gap_max_V"] = (v["v5"] - v["v33"])[ev].max()
    low = ev & (v["v33"] < 3.0)
    m["gap_below_3V_V"] = (v["v5"] - v["v33"])[low].max() if low.any() else float("nan")
    m["v33_min_V"] = v["v33"][t > (15e-3 if case.endswith("power-up") else T0)].min()
    m["main_min_V"] = v["main"][t > (15e-3 if case.endswith("power-up") else T0)].min()
    on = t > 0.1e-3
    m["i_sw_pk_A"] = np.abs(v["i604"] + v["i605"])[on].max()
    m["i_pwr_pk_A"] = np.abs(v["i606"] + v["i607"])[on].max()
    if case.endswith("power-up"):
        for r, lvl in (("v33", 3.15), ("v5", 4.75), ("can", 4.8), ("v9", 8.55)):
            m[f"t_{r}_ms"] = (first(t, v[r] > lvl, 1e-4) - (1e-3 if r == "v33" else 20e-3)) * 1e3
    else:
        for r, lvl in (("pg", 0.8), ("can", 1.176), ("v5", 3.63), ("v33", 3.135), ("v33", 2.7)):
            m[f"t_{r}<{lvl}_ms"] = (first(t, v[r] < lvl, T0) - T0) * 1e3
        m["v5_end_V"] = v["v5"][-1]
    # energy in each MOSFET during a turn-on
    for q, i, a, b in (("604", "i604", "main", "insw"), ("605", "i605", "main", "insw"), ("606", "i606", "prot", "main"), ("607", "i607", "prot", "main")):
        p = np.abs(v[i] * (v[a] - v[b]))
        w = on & (t < 45e-3) & (p > 1)  # the first turn-on only
        m[f"e{q}_mJ"] = (p * dt)[w].sum() * 1e3
        m[f"t{q}_us"] = dt[on & (p > p[on].max() / 2)].sum() * 1e6
        m[f"p{q}_W"] = p[on].max()
        w = (t > T0) & (p > 1)  # the event
        m[f"event_p{q}_W"] = p[t > T0].max() if (t > T0).any() else float("nan")
        m[f"event_e{q}_mJ"] = (p * dt)[w].sum() * 1e3
    return m


def main():
    os.makedirs(OUT, exist_ok=True)
    names = [c for a in sys.argv[1:] for c in CASES if c == a or (a.endswith("*") and c.startswith(a[:-1]))] or list(CASES)
    jobs = []
    for c in names:
        event, corners, stop = CASES[c]
        for n, corner in enumerate(corners):
            jobs.append((c, corner, stop, deck(f"{c}-{n}", event, corner, stop)))
    rows = []

    def one(j):
        case, corner, stop, files = j
        t, v = simulate(files)
        return {"case": case, "corner": " ".join(f"{k}={x}" for k, x in corner.items()), **measure(case, t, v, stop)}

    with ThreadPoolExecutor(int(os.environ.get("JOBS", "2"))) as ex:
        rows = list(ex.map(one, jobs))
    keys = []
    for r in rows:
        keys += [k for k in r if k not in keys]
    with open(os.path.join(OUT, "rails.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, keys)
        w.writeheader()
        for r in rows:
            w.writerow({k: (f"{x:.4g}" if isinstance(x, float) else x) for k, x in r.items()})
    for c in names:
        print(f"== {c}")
        rs = [r for r in rows if r["case"] == c]
        for k in keys[2:]:
            xs = [r[k] for r in rs if k in r and r[k] == r[k]]
            if xs:
                print(f"  {k:18} {min(xs):10.4g} .. {max(xs):10.4g}   worst at {max(rs, key=lambda r: r.get(k, -1e9) if r.get(k, 0) == r.get(k, 0) else -1e9)['corner']}")


if __name__ == "__main__":
    main()
