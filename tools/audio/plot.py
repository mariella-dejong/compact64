#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Plots of the #9 audio simulations, from ngspice's wrdata files in out/."""

import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

OUT = sys.argv[1] if len(sys.argv) > 1 else "out"


def load(name):
    with open(f"{OUT}/{name}") as f:
        head = f.readline().split()
    data = np.loadtxt(f"{OUT}/{name}", skiprows=1)
    return {h: data[:, i] for i, h in enumerate(head)}


# Load on the RCA output.
d = load("load.txt")
t = (d["time"] - 0.1) * 1e3
fig, ax = plt.subplots(figsize=(8, 4.5))
ax.plot(t, d["v(a1)"], label="AUDIO_OUT today (10k amplifier on the RCA jack)", lw=2.5)
ax.plot(t, d["v(ac)"], "--", label="AUDIO_OUT with option C (TPA6138A2) connected")
ax.plot(t, d["v(aa)"], label="AUDIO_OUT with option A (passive) and 32 ohm headphones")
ax.plot(t, d["v(ta)"], label="Option A: voltage on the headphones")
ax.set_xlim(0, 3)
ax.set_xlabel("time (ms)")
ax.set_ylabel("V")
ax.set_title("SID at 2.5 Vpp, 1 kHz: what each option does to the RCA output")
ax.grid(alpha=0.3)
ax.legend(fontsize=8, loc="lower right")
fig.tight_layout()
fig.savefig(f"{OUT}/load.png", dpi=110)

# Power-up and power-down pops.
d = load("power.txt")
t = d["time"]
fig, axs = plt.subplots(3, 3, figsize=(15, 8.5), sharex="col")
for col, (t0, t1, title) in enumerate(((0.0, 1.2, "power-up"), (1.95, 2.25, "power-down"), (2.45, 3.6, "off and on again"))):
    m = (t >= t0) & (t <= t1)
    tt = t[m] * 1e3
    ax = axs[0][col]
    ax.plot(tt, d["v(v12)"][m], label="12V_IN_SW")
    ax.plot(tt, d["v(v9)"][m], label="+9V")
    ax.plot(tt, d["v(ed)"][m], label="Q1701 emitter")
    ax.plot(tt, d["v(mute)"][m], label="Mute")
    ax.plot(tt, d["v(uvpd)"][m] * 5, label="UVP x 5")
    ax.axhline(1.25 * 5, color="grey", lw=0.6, ls=":")
    ax.set_title(f"Rails and controls, {title}")
    ax.set_ylabel("V")
    ax.legend(fontsize=7, ncol=2)
    ax = axs[1][col]
    ax.plot(tt, d["v(tb)"][m], label="B: NE5532 on +9V, 220 uF out")
    ax.plot(tt, d["v(tn)"][m], label="C without Mute and UVP")
    ax.plot(tt, d["v(ta)"][m], label="A: passive, 220 ohm")
    ax.set_title(f"Headphones, {title}: no mute")
    ax.set_ylabel("V on 32 ohm")
    ax.legend(fontsize=7)
    ax = axs[2][col]
    ax.plot(tt, d["v(tc)"][m] * 1e3, label="C: UVP from +9V (7.1 V)")
    ax.plot(tt, d["v(td)"][m] * 1e3, label="C: UVP from 12V_IN_SW (10.6 V), proposed")
    ax.set_title(f"Headphones, {title}: C with Mute and UVP")
    ax.set_ylabel("mV on 32 ohm")
    ax.set_xlabel("time (ms)")
    ax.legend(fontsize=7)
for ax in axs.flat:
    ax.grid(alpha=0.3)
fig.tight_layout()
fig.savefig(f"{OUT}/power.png", dpi=110)

# Frequency response.
d = load("level_ac.txt")
f = d["frequency"]
fig, ax = plt.subplots(figsize=(8, 4))
i1k = np.argmin(abs(f - 1000))
for key, label in (("vdb(ac)", "RCA jack (AUDIO_OUT, 10k load)"),
                   ("vdb(lc)", "Option C into a 10k line input"),
                   ("vdb(tc)", "Option C into 32 ohm headphones"),
                   ("vdb(tb)", "Option B into 32 ohm headphones")):
    rel = d[key] - d[key][i1k]
    ax.semilogx(f, rel, label=label)
    lo = f[np.argmax(rel > -3)]
    hi = f[len(rel) - 1 - np.argmax(rel[::-1] > -3)]
    low = f"below {f[0]:.0f} Hz" if rel[0] > -3 else f"at {lo:.1f} Hz"
    print(f"{label}: -3 dB {low} and {hi / 1e3:.1f} kHz, {d[key][i1k]:.2f} dB at 1 kHz")
ax.set_ylim(-12, 2)
ax.set_xlabel("Hz")
ax.set_ylabel("dB relative to 1 kHz")
ax.set_title("Frequency response from the SID pin")
ax.grid(alpha=0.3, which="both")
ax.legend(fontsize=8)
fig.tight_layout()
fig.savefig(f"{OUT}/response.png", dpi=110)
