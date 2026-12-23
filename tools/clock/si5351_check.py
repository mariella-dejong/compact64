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

It also writes the C header with these register values that the supervisor
firmware uses (firmware/libraries/Compact64Clock/src/c64clock_regs.h, #156),
so that the README table stays their only source. The pipeline runs it with
`--check`, which fails if the committed header differs from what the table
gives.

Usage, from the repository root (Python 3, standard library only):

    tools/clock/si5351_check.py            # check, print the register map
    tools/clock/si5351_check.py --quiet    # check only
    tools/clock/si5351_check.py --header   # check, write the C header
    tools/clock/si5351_check.py --check    # check, and that the header is current

It exits with 1 if a check fails, so it can run in CI.
"""

import argparse
import re
import sys
from fractions import Fraction
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
README = ROOT / "hardware/main-board/README.md"
HEADER = ROOT / "firmware/libraries/Compact64Clock/src/c64clock_regs.h"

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


# Registers left out of the read-back check: the output enables (written first
# and last) and the PLL reset, which clears itself; and the control and
# disable state of CLK3 to CLK7 (19 to 21, 25), which the 10-pin part does not
# bond out, so that a clone may not keep them. The others are compared only in
# the bits that do something on the 3-output part (AN619), since a mismatch
# stops the board and nobody has dumped the MS5351M's registers yet (#158):
# 15 PLLA_SRC and PLLB_SRC (bits 3:2; CLKIN_DIV is the Si5351C's, the rest is
# reserved); 22 and 23 FBA_INT and FBB_INT (bit 6; bit 7 is the power-down of
# CLK6 and CLK7); 24 the disable state of CLK0 to CLK2 (bits 5:0); 28 MSNA
# P1[17:16] (bits 1:0, the rest reserved); 44, 52 and 60 without the reserved
# bit 7; the phase offsets 165 to 167 without the reserved bit 7; 183 XTAL_CL
# (bits 7:6; AN619 says to write 010010b to bits 5:0, not that they read back
# so).
NOT_VERIFIED = (3, 19, 20, 21, 25, 177)
VERIFY_MASK = {
    15: 0x0C,
    22: 0x40,
    23: 0x40,
    24: 0x3F,
    28: 0x03,
    44: 0x7F,
    52: 0x7F,
    60: 0x7F,
    165: 0x7F,
    166: 0x7F,
    167: 0x7F,
    183: 0xC0,
}
# Register 3: only the enables of CLK0 to CLK2 (bits 2:0); bits 7:3 are CLK3
# to CLK7, which the 10-pin part does not have.
OUTPUT_ENABLE_MASK = 0x07


def c_fraction(x):
    """A Fraction as (numerator, denominator) for C."""
    return x.numerator, x.denominator


def render_header(results):
    """The C header of the register sequences and frequencies."""
    out = [
        "// SPDX-License-Identifier: Apache-2.0",
        "// SPDX-FileCopyrightText: 2026 Compact 64 contributors",
        "//",
        "// Generated by tools/clock/si5351_check.py from the Frequencies table in",
        "// hardware/main-board/README.md (System clocks). Do not edit: change the",
        "// table and run `tools/clock/si5351_check.py --header`. The pipeline fails",
        "// when this file is out of date.",
        "//",
        "// Per standard:",
        "// - C64CLOCK_<STD>_PROGRAM: the writes, in order, that program the MS5351M",
        "//   (or Si5351A) with its outputs disabled: outputs off and powered down,",
        "//   crystal load, PLLA, the multisynths of CLK0 to CLK2, outputs powered up,",
        "//   PLL soft reset (AN619's programming procedure). The outputs stay",
        "//   disabled: C64CLOCK_OUTPUT_ENABLE switches them on, last, in the",
        "//   start-up order of #48.",
        "// - C64CLOCK_<STD>_EXPECT: every configuration register written, with its",
        "//   final value, for the read-back check: not the output enables (3), the",
        "//   PLL reset (177), or the controls of CLK3 to CLK5 and the disable state",
        "//   of CLK4 to CLK7 (19 to 21, 25), which the 10-pin part does not have.",
        "//   Only the bits in `mask` are compared: those that do something on the",
        "//   3-output part, without reserved bits and the bits of CLK3 to CLK7",
        "//   (tools/clock/si5351_check.py, VERIFY_MASK).",
        "// - The exact frequencies in Hz as numerator / denominator, and rounded.",
        "// Include it in one C file only: the tables are static.",
        "",
        "#ifndef C64CLOCK_REGS_H",
        "#define C64CLOCK_REGS_H",
        "",
        "#include <stdint.h>",
        "",
        f"#define C64CLOCK_I2C_ADDRESS 0x{I2C_ADDRESS:02X}u",
        "",
        "#define C64CLOCK_REG_STATUS 0u      // SYS_INIT bit 7, LOL_B bit 6, LOL_A bit 5",
        "#define C64CLOCK_STATUS_SYS_INIT 0x80u",
        "#define C64CLOCK_STATUS_LOL_A 0x20u",
        "#define C64CLOCK_REG_OUTPUT_ENABLE 3u",
        "#define C64CLOCK_OUTPUT_DISABLE 0xFFu",
        "#define C64CLOCK_OUTPUT_ENABLE 0xF8u  // CLK0, CLK1, CLK2 on",
        f"#define C64CLOCK_OUTPUT_ENABLE_MASK 0x{OUTPUT_ENABLE_MASK:02X}u  // read back: CLK0 to CLK2 only",
        "",
        "typedef struct {",
        "    uint8_t reg;",
        "    uint8_t value;",
        "} c64clock_write_t;",
        "",
        "typedef struct {",
        "    uint8_t reg;",
        "    uint8_t value;",
        "    uint8_t mask;  // the bits that are compared",
        "} c64clock_expect_t;",
    ]
    for std in ("PAL", "NTSC"):
        s, f, regs = results[std]
        program = regs[:-1]  # without the final output enable
        assert regs[-1][:2] == (3, 0xF8) and program[-1][0] == 177
        expect = {}
        for reg, value, _ in program:
            if reg not in NOT_VERIFIED:
                expect[reg] = value
        out += [
            "",
            f"// {std}: PLLA = {s['xtal'] / MHZ} MHz x ({s['a']} + {s['b']}/{s['c']}), "
            f"CLK0 = PLL / {s['ms0']}, CLK1 = PLL / {s['ms1']}, CLK2 = PLL / {s['ms2']} / {s['r2']}.",
            f"static const c64clock_write_t C64CLOCK_{std}_PROGRAM[] = {{",
        ]
        for reg, value, note in program:
            out.append(f"    {{{reg}, 0x{value:02X}}},  // {note}")
        out += ["};", "", f"static const c64clock_expect_t C64CLOCK_{std}_EXPECT[] = {{"]
        line = "   "
        for reg in sorted(expect):
            mask = VERIFY_MASK.get(reg, 0xFF)
            item = f" {{{reg}, 0x{expect[reg] & mask:02X}, 0x{mask:02X}}},"
            if len(line) + len(item) > 79:
                out.append(line)
                line = "   "
            line += item
        out += [line, "};", ""]
        for key, name in (("colour", "COLOUR"), ("dot", "DOT"), ("sync", "SYNC"), ("phi0", "PHI0")):
            num, den = c_fraction(f[key])
            out += [
                f"#define C64CLOCK_{std}_{name}_HZ_NUM {num}ull",
                f"#define C64CLOCK_{std}_{name}_HZ_DEN {den}u",
                f"#define C64CLOCK_{std}_{name}_HZ {round(f[key])}u",
            ]
    out += ["", "#endif", ""]
    return "\n".join(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--readme", type=Path, default=README, help="the main board README")
    ap.add_argument("--quiet", action="store_true", help="print only failures")
    ap.add_argument("--header", action="store_true", help=f"write the C header {HEADER.relative_to(ROOT)}")
    ap.add_argument("--check", action="store_true", help="also fail if the C header is out of date")
    args = ap.parse_args()
    text = args.readme.read_text()

    settings = read_settings(text)
    freqs = {}
    results = {}
    for std, s in settings.items():
        f, ppm, msna, regs = check_standard(std, s)
        freqs[std] = f
        results[std] = (s, f, regs)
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

    header = render_header(results)
    if args.check:
        current = HEADER.read_text() if HEADER.exists() else ""
        check(current == header, f"{HEADER.relative_to(ROOT)} is out of date: run tools/clock/si5351_check.py --header")
    if args.header and not failures:
        HEADER.write_text(header)
        print(f"wrote {HEADER.relative_to(ROOT)}")

    for line in failures:
        print(f"FAIL {line}")
    if not failures:
        print("PASS: the clock synthesizer settings in the README are consistent and exact")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
