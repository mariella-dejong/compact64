#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Ripple of the buck converters on every rail (ripple.cir), in mV peak to peak
in the first 5 MHz: faster spikes depend on the layout, not on these parts."""
import os
import subprocess

import numpy as np

from run import HERE, NGSPICE, OUT

NETS = ["12V_MAIN", "12V_IN_SW", "+5V", "+3V3", "U801 in", "U902 in", "U501 in"]
# Supply rejection at 445 kHz. L78M05 figure 12: 58 dB at 100 kHz and falling;
# 20 dB per decade gives 45 dB, 40 dB per decade 32 dB. No curve for the
# CJ78M09 and the UTC 78L05: the same 32 dB assumed.
SVR = 32
CORNERS = {
    "typical": dict(vin=12, i5=0.8, i33=0.3, k12=0.55, k5=0.75, k3=0.85, kl=1.0, ican=0.12, c801n=1e-6),
    "worst": dict(vin=12.6, i5=2.0, i33=1.0, k12=0.35, k5=0.5, k3=0.6, kl=0.8, ican=0.26, c801n=1e-6),
    "worst, 12 V ceramics at 18 %": dict(vin=12.6, i5=2.0, i33=1.0, k12=0.18, k5=0.5, k3=0.6, kl=0.8, ican=0.26, c801n=1e-6),
    "worst, C801 10 uF": dict(vin=12.6, i5=2.0, i33=1.0, k12=0.35, k5=0.5, k3=0.6, kl=0.8, ican=0.26, c801n=10e-6),
}


def main():
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(HERE, "ripple.cir"), encoding="utf-8") as f:
        src = f.read()
    for inc in ("values.inc", "parts.inc"):
        src = src.replace(f".include {inc}", ".include " + os.path.join(HERE, inc))
    print("corner | " + " | ".join(NETS) + " | CAN+5V | +9V | HF 5 V")
    for i, (name, c) in enumerate(CORNERS.items()):
        p = {"f": 443.369e3, "vtp": 0.9, "vtp2": 0.9, **c}
        out = os.path.join(OUT, f"ripple-{i}.txt")
        with open(out[:-4] + ".cir", "w", encoding="utf-8") as f:
            f.write(src.replace("@PARAMS@", "\n".join(f".param {k}={v}" for k, v in p.items())).replace("@OUT@", out))
        subprocess.run([NGSPICE, "-b", out[:-4] + ".cir"], check=True, capture_output=True)
        raw = np.loadtxt(out)
        t = np.arange(raw[0, 0], raw[-1, 0], 10e-9)
        d = np.column_stack([t] + [np.interp(t, raw[:, 0], y) for y in raw[:, 1:].T])
        pp = []
        for v in d[:, 1:].T:
            s = np.fft.rfft((v - np.polyval(np.polyfit(t, v, 1), t)) * np.hanning(len(t)))
            fr = np.fft.rfftfreq(len(t), (t[-1] - t[0]) / (len(t) - 1))
            s[(fr > 5e6) | (fr < 200e3)] = 0
            x = np.fft.irfft(s, len(t))[len(t) // 2 - 600:len(t) // 2 + 600]
            pp.append((x.max() - x.min()) * 1e3)
        after = [x * 10 ** (-SVR / 20) for x in pp[4:]]
        print(f"{name} | " + " | ".join(f"{x:.2f}" for x in pp + after))


if __name__ == "__main__":
    main()
