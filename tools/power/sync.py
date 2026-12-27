#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""EN/SYNC of the two LM61440 against TI's limits, over the corners (sync.cir)."""
import os
import subprocess

import numpy as np

from run import HERE, NGSPICE, OUT

# LM61440-Q1 (SNVSBE4C): edge at least 2.4 V high, reaching it within 30 ns;
# high and low at least 100 ns, shorter than the blanking time (4 us at least);
# EN falling threshold at most 1.263 V x 1.05 x (1 - 0.24) = 1.008 V
CORNERS = {
    "nominal": {},
    "slow, low, much load": dict(vcan=4.75, rout=45, cwire=200e-12, cpin=30e-12, kc=0.9, duty=0.45, vin=11.2),
    "fast, high, no load": dict(vcan=5.25, rout=15, cwire=10e-12, cpin=3e-12, kc=1.1, duty=0.55, vin=12.6),
    "CAN+5V at 4.0 V": dict(vcan=4.0, rout=45, cwire=100e-12, cpin=30e-12, kc=0.9),
}


def main():
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(HERE, "sync.cir"), encoding="utf-8") as f:
        src = f.read().replace(".include values.inc", ".include " + os.path.join(HERE, "values.inc"))
    print("standard corner | pin | edge V | rise to 2.4 V ns | high ns | low ns | lowest V after start | highest V")
    for std, freq in (("PAL", 443.369e3), ("NTSC", 447.443e3)):
        for i, (name, c) in enumerate(CORNERS.items()):
            p = {**dict(vin=12, vcan=5, rout=30, cwire=60e-12, cpin=10e-12, kc=1, duty=0.5, f=freq), **c}
            out = os.path.join(OUT, f"sync-{std}-{i}.txt")
            deck = out[:-4] + ".cir"
            with open(deck, "w", encoding="utf-8") as f:
                f.write(src.replace("@PARAMS@", "\n".join(f".param {k}={v}" for k, v in p.items())).replace("@OUT@", out))
            subprocess.run([NGSPICE, "-b", deck], check=True, capture_output=True)
            d = np.loadtxt(out)
            t = d[:, 0]
            for pin, v in (("U701", d[:, 1]), ("U1001", d[:, 2])):
                w = (t > 1.2e-3) & (t < 1.38e-3)
                tw, vw = t[w], v[w]
                lo, hi = np.percentile(vw, 10), np.percentile(vw, 90)
                mid = vw > (lo + hi) / 2
                e = np.nonzero(np.diff(mid.astype(int)))[0]
                ups = [k for k in e if not mid[k]]
                k = ups[2]
                base = vw[(tw > tw[k] - 60e-9) & (tw < tw[k] - 20e-9)].mean()
                a = tw[(tw > tw[k] - 50e-9) & (vw > base + 0.1)][0]
                b = tw[(tw > a) & (vw > base + 2.4)][0]
                dn = [j for j in e if mid[j] and j > k][0]
                up2 = [j for j in ups if j > dn][0]
                run_ = t > (0.5e-3 if pin == "U701" else 1e-5)
                print(f"{std} {name} | {pin} | {hi - lo:.2f} | {(b - a) * 1e9:.0f} | {(tw[dn] - tw[k]) * 1e9:.0f} | "
                      f"{(tw[up2] - tw[dn]) * 1e9:.0f} | {v[run_].min():.2f} | {v.max():.2f}")


if __name__ == "__main__":
    main()
