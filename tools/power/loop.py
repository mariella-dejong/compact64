#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Buck converters U701, U1001 and U1101 against their data sheet limits, and an
estimate of the LM61440's loop (#113 risk 5).

The limits are calculated. The loop is an ESTIMATE: TI does not publish the
internal compensation, so this fits a generic peak current mode loop to the one
load step at 400 kHz in TI's data sheet (figure 10-31) and moves it to this
board's parts. It can show a trend, not prove a phase margin.
"""
import os
import re

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
with open(os.path.join(HERE, "values.inc"), encoding="utf-8") as _f:
    VAL = {k: float(v) for k, v in re.findall(r"\.param (\w+)=(\S+)", _f.read())}

FSW = 443.4e3  # PAL sync clock; NTSC 447.4 kHz
# Capacitance left at DC bias: Samsung's curves of CL31A226KAHNNN (22 uF) and
# CL21A106KAYNNN (10 uF, used for the ceramics elsewhere on the rail).
BIAS22 = {3.3: 0.795, 5: 0.62, 6.12: 0.523}
BIAS10 = {3.3: 0.65, 5: 0.50}
LOW, HIGH = 0.9 * 0.85, 1.1  # 10 % tolerance, X5R -15 % over temperature

F = np.logspace(2, np.log10(FSW / 2 * 0.95), 3000)


def limits():
    print("== limits (calculated; the inductor +-20 %, 12.6 V in)")
    for ref, vout, l, isat, iload, dev, f in (("U701 +5V", 5.0, VAL["l701"], 5.5, 2.0, 4, FSW),
                                              ("U1001 +3V3", 3.318, VAL["l1001"], 6.5, 1.0, 4, FSW),
                                              ("U1101 CASS", 6.12, VAL["l1101"], 3.2, 1.0, 2, 580e3)):
        rip = [(12.6 - vout) * vout / 12.6 / (l * k) / f for k in (1.2, 1, 0.8)]
        print(f"{ref}: L {l * 1e6:.1f} uH, ripple {rip[0]:.2f}/{rip[1]:.2f}/{rip[2]:.2f} A "
              f"({100 * rip[0] / dev:.0f} to {100 * rip[2] / dev:.0f} % of {dev} A), "
              f"peak {iload + rip[2] / 2:.2f} A at {iload} A of {isat} A saturation, "
              f"on-time {vout / 12.6 / f * 1e9:.0f} ns, off-time at 11 V {(1 - vout / 11) / f * 1e9:.0f} ns"
              + (f", least L (TI eq. 10) {0.5 * vout / f * 1e6:.1f} uH" if dev == 4 else ""))
    c = VAL["c1104"] + VAL["c1105"]
    print(f"U1101 output: {c * 1e6:.0f} uF rated, {c * BIAS22[6.12] * 1e6:.0f} uF at 6.1 V, "
          f"{c * BIAS22[6.12] * LOW * 1e6:.0f} uF at the low end; TI's table: 20 to 68 uF")


def par(*z):
    return 1 / sum(1 / x for x in z)


def loop(f, k, fz, vout, rt, rb, cff, l, caps, mc_ramp, vin, load, fsw):
    """Loop gain and open loop output impedance. k: A/V from FB to the inductor."""
    s = 2j * np.pi * f
    zout = par(load, *[r + 1 / (s * c) for c, r in caps])
    top = par(rt, 1e3 + 1 / (s * cff))
    h = rb / (rb + top)
    d = vout / vin
    sn = (vin - vout) / l
    mc = 1 + mc_ramp / sn
    wn = np.pi * fsw
    q = 1 / (np.pi * (mc * (1 - d) - 0.5))
    fh = 1 / (1 + s / (wn * q) + (s / wn) ** 2)
    delay = np.exp(-s * 100e-9)  # comparator and gate delay, assumed
    return k * h * (1 + 2 * np.pi * fz / s) * fh * delay * zout, zout


def margins(**kw):
    t, _ = loop(F, **kw)
    a = np.abs(t)
    i = np.nonzero((a[:-1] >= 1) & (a[1:] < 1))[0]
    ph = np.unwrap(np.angle(t))
    if not len(i):
        return float("nan"), float("nan"), float("nan")
    j = np.nonzero(ph < -np.pi)[0]
    j = j[0] if len(j) else -1  # no crossing below half the switching frequency: the gain there
    return F[i[-1]], min(180 + np.degrees(ph[i])), -20 * np.log10(a[j])


def step(di, tr=2e-6, t_end=60e-6, **kw):
    """Output deviation after a load step, by the Fourier series of a slow pulse."""
    n, period = 1 << 14, 2e-3
    t = np.arange(n) * period / n
    i = di * np.clip(t / tr, 0, 1) * (t < period / 2) + di * np.clip(1 - (t - period / 2) / tr, 0, 1) * (t >= period / 2)
    f = np.fft.rfftfreq(n, period / n)
    f[0] = 1e-3
    keep = f < kw["fsw"] * 2
    tt, z = loop(np.where(keep, f, 1e3), **kw)
    v = np.fft.irfft(np.fft.rfft(i) * np.where(keep, -z / (1 + tt), 0), n)
    v -= v[-1]
    return t[t < t_end], v[t < t_end]


# TI's least inductance (equation 10) means a down slope of at most 2 A x fSW,
# 0.8 A/us at 400 kHz. It is stable in dropout, so the ramp is at least half that.
RAMPS = (0.4e6, 0.7e6, 1.2e6)

# TI's figure 10-31, read off the picture: 3.3 V, 400 kHz, 2 to 4 A in 2 us,
# 8.2 uH, 4 x 22 uF, 22 pF (table 10-5); time in us, deviation in mV.
CURVE = ((2, -50), (4.8, -95), (10, -65), (20, -30), (30, -12), (40, -5))


def fit(ceff):
    """Fit gain, zero and ramp for an assumed effective capacitance of TI's board."""
    base = dict(vout=3.3, rt=100e3, rb=43.2e3, cff=22e-12, l=8.2e-6, caps=[(ceff, 1.5e-3)], vin=13.5, load=1.1, fsw=400e3)
    fits = []
    for k in np.geomspace(20, 250, 26):
        for fz in np.geomspace(1e3, 30e3, 16):
            for ramp in RAMPS:
                kw = dict(k=k, fz=fz, mc_ramp=ramp, **base)
                if not margins(**kw)[1] > 0:
                    continue
                t, v = step(2.0, **kw)
                e = sum((np.interp(a * 1e-6, t, v) * 1e3 - b) ** 2 for a, b in CURVE)
                fits.append((np.sqrt(e / len(CURVE)), k, fz, ramp))
    fits.sort()
    good = [x for x in fits if x[0] < fits[0][0] + 5]  # as good, given how the curve was read
    use = {fits[0]} | {g(good, key=lambda x: x[i]) for i in (1, 2, 3) for g in (min, max)}
    for e, k, fz, ramp in sorted(use):
        fc, pm, _ = margins(k=k, fz=fz, mc_ramp=ramp, **base)
        print(f"TI's board with {ceff * 1e6:.0f} uF: gain {k:.0f} A/V, zero {fz / 1e3:.1f} kHz, ramp {ramp / 1e6:.1f} A/us, "
              f"rms error {e:.0f} mV; crossover {fc / 1e3:.0f} kHz, margin {pm:.0f} deg")
    return [x[1:] for x in use]


def board():
    print("== loop (estimate, generic model fitted to TI's figure 10-31)")
    rails = (("+5V", 5.0, 120e3, 30e3, 15e-12, VAL["l701"], 66e-6, VAL["ctot_5v"] - VAL["c714"] - 66e-6, [(100e-6 * 0.8, 1.0)], (0.05, 2.0), 1.0),
             ("+3V3", 3.318, 51e3, 22e3, 10e-12, VAL["l1001"], 88e-6, VAL["ctot_3v3"] - 88e-6, [], (0.05, 1.0), 0.5))
    worst = {}
    for ceff in (60e-6, 75e-6):
        fits = fit(ceff)
        for name, vout, rt, rb, cff, l, cbuck, crest, extra, loads, di in rails:
            v = 3.3 if vout < 4 else 5
            sets = {"buck capacitors only, low": [(cbuck * BIAS22[v] * LOW, 1.5e-3)],
                    "all ceramics, typical": [(cbuck * BIAS22[v] + crest * BIAS10[v], 1.5e-3)] + extra,
                    "all ceramics, high": [(cbuck * BIAS22[v] * HIGH + crest * HIGH, 1e-3)] + extra,
                    "typical and 470 uF, 50 mOhm outside": [(cbuck * BIAS22[v] + crest * BIAS10[v], 1.5e-3), (470e-6, 0.05)] + extra}
            for sn, caps in sets.items():
                rs = []
                for k, fz, ramp in [(k * kg, fz, r) for k, fz, r in fits for kg in (0.7, 1.4)]:  # spread of the gain, assumed
                    for kl in (0.8, 1.2):
                        for il in loads:
                            for vin in (11, 12.6):
                                kw = dict(k=k, fz=fz, vout=vout, rt=rt, rb=rb, cff=cff, l=l * kl, caps=caps,
                                          mc_ramp=ramp, vin=vin, load=vout / il, fsw=FSW)
                                fc, pm, gm = margins(**kw)
                                _, dv = step(di, **kw)
                                rs.append((fc, pm, gm, -dv.min()))
                rs = np.array(rs)
                key = (name, sn)
                worst[key] = np.vstack([worst[key], rs]) if key in worst else rs
    for (name, sn), r in worst.items():
        print(f"{name:5} {sn:36} crossover {r[:, 0].min() / 1e3:4.0f} to {r[:, 0].max() / 1e3:4.0f} kHz, phase margin {r[:, 1].min():3.0f} to {r[:, 1].max():3.0f} deg, "
              f"gain margin at least {r[:, 2].min():2.0f} dB, step of {1.0 if name == '+5V' else 0.5} A at most {r[:, 3].max() * 1e3:.0f} mV")


if __name__ == "__main__":
    limits()
    board()
