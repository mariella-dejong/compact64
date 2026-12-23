#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Checks the clock synthesizer settings in the main board README (#76, #227).

The single source of the settings is the table under "System clocks",
"Frequencies" in hardware/main-board/README.md: per standard the crystal, the
PLL multiplier a + b/c, the output dividers of CLK0 (colour clock) and CLK1
(dot clock), and the multisynth and R divider of CLK2 (buck converter sync).
This script reads that table and the "Clock test headers" table and, with the
formulas of Skyworks application note AN619 ("Manually Generating an Si5351
Register Map"), the same for the MS5351M:

- checks the PLL and multisynth limits: a from 15 to 90, b < c, c at most
  1048575, the VCO from 600 to 900 MHz, even integer output dividers from 8
  to 2048, an R divider for outputs below 500 kHz;
- computes the exact frequencies and their error in ppm against the nominal
  colour clocks (PAL 4 x 4.43361875 MHz, NTSC 4 x 315/88 MHz) and dot clocks
  (4/9 and 4/7 of the colour clock), checks the exact ratios, and that the
  sync clock is the colour clock / 40 (PAL) or / 32 (NTSC);
- checks every frequency printed in the two tables against the exact value,
  rounded to the digits printed;
- prints the register map the supervisor writes (registers 15 to 183, in the
  order of AN619's programming procedure), with register 24 = 0x00 (outputs
  low when disabled) and register 183 = 0xD2 (10 pF crystal load).

The frequencies are exact for the nominal crystal: on the board the only
error is the crystal's (Y1201, 10 ppm). What remains for bring-up (#158) is
to measure the clocks of the real MS5351M, which the supervisor programs.

Usage, from the repository root (Python 3, standard library only):

    tools/clock/si5351_check.py            # check, print the register map
    tools/clock/si5351_check.py --quiet    # check only

It exits with 1 if a check fails, so it can run in CI.
"""

import argparse
import re
import sys
from fractions import Fraction
from pathlib import Path

README = Path(__file__).resolve().parents[2] / "hardware/main-board/README.md"

I2C_ADDRESS = 0x60
MHZ = 1_000_000

# Nominal colour clocks: four times the colour subcarrier.
NOMINAL_COLOUR = {
    "PAL": 4 * Fraction(443361875, 100),  # 4.43361875 MHz
    "NTSC": 4 * Fraction(315 * MHZ, 88),  # 315/88 MHz
}
# Dot clock / colour clock, and colour clock / sync clock.
DOT_RATIO = {"PAL": Fraction(4, 9), "NTSC": Fraction(4, 7)}
SYNC_DIVIDE = {"PAL": 40, "NTSC": 32}

# Si5351 limits (AN619 and the Si5351A/B/C-B datasheet).
VCO_MIN, VCO_MAX = 600 * MHZ, 900 * MHZ
PLL_A_MIN, PLL_A_MAX = 15, 90
PLL_C_MAX = 1_048_575
MS_MIN, MS_MAX = 8, 2048
R_NEEDED_BELOW = 500_000
OUT_MAX = 150 * MHZ  # above this the multisynth needs divide by 4

UNITS = {"Hz": 1, "kHz": 1000, "MHz": MHZ}

failures = []


def check(ok, text):
    if not ok:
        failures.append(text)
    return ok


def section(text, heading):
    """The text of a `### heading` section, up to the next heading."""
    m = re.search(rf"^### {re.escape(heading)}\n(.*?)(?=^#)", text, re.M | re.S)
    if not m:
        sys.exit(f"si5351_check: no section '### {heading}' in {README}")
    return m.group(1)


def table_rows(text):
    rows = []
    for line in text.splitlines():
        if line.startswith("|") and not re.match(r"^\|\s*-", line):
            rows.append([c.strip() for c in line.strip().strip("|").split("|")])
    return rows[1:]  # without the header


def quantity(text):
    """'17.734475 MHz' -> (Fraction in Hz, the printed string, unit)."""
    m = re.fullmatch(r"([0-9.]+) (Hz|kHz|MHz)", text.strip())
    if not m:
        raise ValueError(f"not a frequency: {text!r}")
    return Fraction(m.group(1)) * UNITS[m.group(2)], m.group(1), m.group(2)


def printed_matches(exact, printed, unit):
    """Whether `printed` (in `unit`) is `exact` rounded to its digits."""
    digits = len(printed.partition(".")[2])
    scaled = exact / UNITS[unit] * 10**digits
    return round(scaled) == Fraction(printed) * 10**digits


def read_settings(text):
    """Parses the Frequencies table into one dict per standard."""
    settings = {}
    pll_re = re.compile(r"([0-9.]+ MHz) \(([0-9.]+) MHz x \((\d+) \+ (\d+)/(\d+)\)\)")
    out_re = re.compile(r"PLL / (\d+) = ([0-9.]+ [kM]?Hz)")
    sync_re = re.compile(r"PLL / (\d+) / (\d+) = ([0-9.]+ [kM]?Hz)")
    for row in table_rows(section(text, "Frequencies")):
        std, pll, colour, dot, sync = row
        mp, mc, md, ms = pll_re.fullmatch(pll), out_re.fullmatch(colour), out_re.fullmatch(dot), sync_re.fullmatch(sync)
        if not (mp and mc and md and ms):
            sys.exit(f"si5351_check: cannot parse the {std} row of the Frequencies table: {row}")
        settings[std] = {
            "pll_printed": quantity(mp.group(1)),
            "xtal": Fraction(mp.group(2)) * MHZ,
            "a": int(mp.group(3)),
            "b": int(mp.group(4)),
            "c": int(mp.group(5)),
            "ms0": int(mc.group(1)),
            "colour_printed": quantity(mc.group(2)),
            "ms1": int(md.group(1)),
            "dot_printed": quantity(md.group(2)),
            "ms2": int(ms.group(1)),
            "r2": int(ms.group(2)),
            "sync_printed": quantity(ms.group(3)),
        }
    if set(settings) != {"PAL", "NTSC"}:
        sys.exit(f"si5351_check: expected PAL and NTSC rows, found {sorted(settings)}")
    return settings


def pll_params(a, b, c):
    """AN619 equations 2 to 4, for the PLL (MSNA) and the multisynths."""
    f = (128 * b) // c
    return 128 * a + f - 512, 128 * b - c * f, c


def divider_regs(p1, p2, p3, r_code=0):
    """The eight bytes of a divider (MSNA at 26, MS0 at 42, ...)."""
    return [
        (p3 >> 8) & 0xFF,
        p3 & 0xFF,
        (r_code << 4) | ((p1 >> 16) & 0x03),
        (p1 >> 8) & 0xFF,
        p1 & 0xFF,
        ((p3 >> 12) & 0xF0) | ((p2 >> 16) & 0x0F),
        (p2 >> 8) & 0xFF,
        p2 & 0xFF,
    ]


def check_standard(std, s):
    """Checks one standard; returns its frequencies and register map."""
    a, b, c = s["a"], s["b"], s["c"]
    check(PLL_A_MIN <= a <= PLL_A_MAX, f"{std}: PLL a = {a} outside {PLL_A_MIN} to {PLL_A_MAX}")
    check(0 <= b < c <= PLL_C_MAX, f"{std}: PLL b/c = {b}/{c} not with 0 <= b < c <= {PLL_C_MAX}")
    vco = s["xtal"] * (a + Fraction(b, c))
    check(VCO_MIN <= vco <= VCO_MAX, f"{std}: VCO {float(vco) / MHZ:.6f} MHz outside 600 to 900 MHz")

    f = {"pll": vco}
    for name, ms, r in (("colour", s["ms0"], 1), ("dot", s["ms1"], 1), ("sync", s["ms2"], s["r2"])):
        check(MS_MIN <= ms <= MS_MAX and ms % 2 == 0, f"{std}: {name} divider {ms} is not an even integer from 8 to 2048")
        check(r in (1, 2, 4, 8, 16, 32, 64, 128), f"{std}: {name} R divider {r} is not a power of two up to 128")
        check(vco / ms <= OUT_MAX, f"{std}: {name} multisynth output above 150 MHz")
        f[name] = vco / ms / r
        check(r > 1 or f[name] >= R_NEEDED_BELOW, f"{std}: {name} below 500 kHz needs the R divider")
    f["phi0"] = f["dot"] / 8

    nominal_colour = NOMINAL_COLOUR[std]
    nominal = {
        "colour": nominal_colour,
        "dot": nominal_colour * DOT_RATIO[std],
        "sync": nominal_colour / SYNC_DIVIDE[std],
    }
    ppm = {k: (f[k] / v - 1) * MHZ for k, v in nominal.items()}
    for k, e in ppm.items():
        check(e == 0, f"{std}: {k} clock is {float(e):+.4f} ppm off its nominal frequency")
    check(f["dot"] / f["colour"] == DOT_RATIO[std], f"{std}: dot / colour clock is {f['dot'] / f['colour']}, not {DOT_RATIO[std]}")
    check(f["colour"] / f["sync"] == SYNC_DIVIDE[std], f"{std}: colour / sync clock is not {SYNC_DIVIDE[std]}")

    for key in ("pll", "colour", "dot", "sync"):
        value, printed, unit = s[f"{key}_printed"]
        check(printed_matches(f[key], printed, unit),
              f"{std}: Frequencies table gives {key} as {printed} {unit}, exact {float(f[key] / UNITS[unit]):.9f} {unit}")

    # Register map. Every output divider is an even integer: integer mode
    # (MSx_INT) and b = 0, c = 1.
    msna = pll_params(a, b, c)
    r_code = {1: 0, 2: 1, 4: 2, 8: 3, 16: 4, 32: 5, 64: 6, 128: 7}.get(s["r2"], 0)
    regs = [
        (3, 0xFF, "CLK0 to CLK7 disabled while programming"),
        (16, 0x80, "CLK0 powered down while programming"),
        (17, 0x80, "CLK1 powered down"),
        (18, 0x80, "CLK2 powered down"),
        (19, 0x80, "CLK3 powered down (not bonded on the 10-pin part)"),
        (20, 0x80, "CLK4 powered down"),
        (21, 0x80, "CLK5 powered down"),
        (22, 0x80, "CLK6 powered down, FBA_INT = 0: PLLA fractional"),
        (23, 0x80, "CLK7 powered down"),
        (15, 0x00, "PLLA and PLLB from the crystal"),
        (24, 0x00, "CLK0 to CLK3 low when disabled"),
        (25, 0x00, "CLK4 to CLK7 low when disabled"),
    ]
    names = ("P3[15:8]", "P3[7:0]", "P1[17:16]", "P1[15:8]", "P1[7:0]", "P3[19:16] P2[19:16]", "P2[15:8]", "P2[7:0]")
    for base, label, p, rc in (
        (26, "MSNA", msna, 0),
        (42, "MS0", pll_params(s["ms0"], 0, 1), 0),
        (50, "MS1", pll_params(s["ms1"], 0, 1), 0),
        (58, "MS2", pll_params(s["ms2"], 0, 1), r_code),
    ):
        for i, v in enumerate(divider_regs(*p, rc)):
            note = f"{label} {names[i]}"
            if i == 2 and rc:
                note = f"{label} R2_DIV = {rc} (divide by {s['r2']}), P1[17:16]"
            regs.append((base + i, v, note))
    regs += [
        (149, 0x00, "spread spectrum off"),
        (165, 0x00, "CLK0 phase offset 0"),
        (166, 0x00, "CLK1 phase offset 0"),
        (167, 0x00, "CLK2 phase offset 0"),
        (183, 0xD2, "crystal load 10 pF (bits 7:6 = 11, bits 5:0 = 010010)"),
        (16, 0x4F, "CLK0 on: integer mode, PLLA, MS0, 8 mA"),
        (17, 0x4F, "CLK1 on: integer mode, PLLA, MS1, 8 mA"),
        (18, 0x4F, "CLK2 on: integer mode, PLLA, MS2, 8 mA"),
        (177, 0xAC, "PLLA and PLLB soft reset"),
        (3, 0xF8, "CLK0 to CLK2 enabled (later, in the start-up order of #48)"),
    ]
    return f, ppm, msna, regs


def check_test_headers(text, freqs):
    """The PAL and NTSC columns of the Clock test headers table."""
    net_to_clock = {"COLOR_CLK": "colour", "DOT_CLOCK_IN": "dot", "PHI0_IN": "phi0", "PHI2": "phi0", "SYNC_CLK_IN": "sync"}
    seen = 0
    for ref, _sheet, net, pal, ntsc in table_rows(section(text, "Clock test headers")):
        m = re.match(r"`([A-Z0-9_]+)`", net)
        clock = net_to_clock.get(m.group(1)) if m else None
        if not check(clock is not None, f"{ref}: unknown net {net!r} in the Clock test headers table"):
            continue
        for std, cell in (("PAL", pal), ("NTSC", ntsc)):
            _, printed, unit = quantity(cell)
            exact = freqs[std][clock]
            check(printed_matches(exact, printed, unit),
                  f"{ref} ({std}): table gives {printed} {unit}, exact {float(exact / UNITS[unit]):.9f} {unit}")
        seen += 1
    check(seen == 5, f"expected 5 clock test headers, checked {seen}")


def check_text(text):
    """Settings stated in the prose of the System clocks section."""
    body = text[text.index("### Frequencies"):text.index("## Supervisor microcontroller")]
    check("register 24 = 0x00" in body, "the README no longer says register 24 = 0x00")
    check("10 pF" in body, "the README no longer gives the 10 pF crystal load")
    check(f"0x{I2C_ADDRESS:02X}" in body, f"the README no longer gives the I2C address 0x{I2C_ADDRESS:02X}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--readme", type=Path, default=README, help="the main board README")
    ap.add_argument("--quiet", action="store_true", help="print only failures")
    args = ap.parse_args()
    text = args.readme.read_text()

    settings = read_settings(text)
    freqs = {}
    for std, s in settings.items():
        f, ppm, msna, regs = check_standard(std, s)
        freqs[std] = f
        if args.quiet:
            continue
        print(f"{std}: crystal {float(s['xtal']) / MHZ:g} MHz, PLLA = {s['a']} + {s['b']}/{s['c']}"
              f" = {float(f['pll']) / MHZ:.6f} MHz (P1 = {msna[0]}, P2 = {msna[1]}, P3 = {msna[2]})")
        for key, label, ms in (("colour", "CLK0 colour", s["ms0"]), ("dot", "CLK1 dot", s["ms1"]),
                               ("sync", "CLK2 sync", s["ms2"])):
            r = f" / {s['r2']}" if key == "sync" else ""
            nominal = f"{float(ppm[key]):+.3f} ppm" if key in ppm else ""
            print(f"  {label:12s} PLL / {ms}{r} = {float(f[key]):,.4f} Hz  ({f[key]} Hz exactly, {nominal})")
        print(f"  dot / colour = {f['dot'] / f['colour']}, colour / sync = {f['colour'] / f['sync']},"
              f" PHI0 = dot / 8 = {float(f['phi0']):,.4f} Hz")
        print(f"  register map, in write order (I2C address 0x{I2C_ADDRESS:02X}):")
        for reg, value, note in regs:
            print(f"    {reg:3d} = 0x{value:02X}  {note}")
        print()
    check_test_headers(text, freqs)
    check_text(text)

    for line in failures:
        print(f"FAIL {line}")
    if not failures:
        print("PASS: the clock synthesizer settings in the README are consistent and exact")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
