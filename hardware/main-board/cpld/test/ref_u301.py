#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Reference model of U301, independent of the HDL (#93).

The PLA part is evaluated straight from the fuse table of the 906114-01 in
"The C64 PLA Dissected" by Thomas 'skoe' Giesel (2012), section 2.6 ("Full
Logic Table"), copied below character for character. The HDL (u301.v) is
written from the equations of section 2.7 instead, so the two come from
different representations in the paper.

The glue logic follows the original board: the 74LS139 truth table (U15),
the 7408 gates (U27) and the 7406 inverter (U8 gate B), wired as in issue
#93.

Run directly, the module checks the table against the memory maps of the
paper's appendix A, which are a third representation.
"""

import functools

# Section 2.6. '*' = input true, '/' = input inverted, '.' = not used.
# Columns are product terms p0 to p31.
PLA_INPUTS = [  # (name, PLA input number, row)
    ("#CAS",    0,  "........*..................../*/"),
    ("#LORAM",  1,  "*...*......**..**..*............"),
    ("#HIRAM",  2,  "****.*...**..**....*.*.........."),
    ("#CHAREN", 3,  "...///...********..............."),
    ("#VA14",   4,  "......**........................"),
    ("A15",     5,  "******..***************.///**..*"),
    ("A14",     6,  "/*****..***********///*.//*/*..*"),
    ("A13",     7,  "***///../////////////**..*.*/../"),
    ("A12",     8,  "...***..***********.....*.../..*"),
    ("BA",      9,  ".........*.*.*.*.*.............."),
    ("#AEC",    10, "//////**///////////////*......./"),
    ("R/#W",    11, "******../*/*/*/*/*/*.*........./"),
    ("#EXROM",  12, "../.././.....////**/*/*******..."),
    ("#GAME",   13, "**/**/*/.****//////./////////..."),
    ("VA13",    14, "......//...............*........"),
    ("VA12",    15, "......**...............*........"),
]

# '+' = the product term is in the sum. Outputs marked NOT are the inverted
# sum; #CASRAM is the sum itself.
PLA_OUTPUTS = [  # (name, inverted, row)
    ("#CASRAM",  False, "++++++++.++++++++++++++++++++.+."),
    ("#BASIC",   True,  "+..............................."),
    ("#KERNAL",  True,  ".++............................."),
    ("#CHARROM", True,  "...+++++........................"),
    ("#GRW",     True,  "...............................+"),
    ("#IO",      True,  ".........++++++++++............."),
    ("#ROML",    True,  "...................++..........."),
    ("#ROMH",    True,  ".....................+++........"),
]

N_TERMS = 32


def _compile():
    """Turn the table into (care mask, value) pairs per product term."""
    terms = []
    for p in range(N_TERMS):
        care = 0
        value = 0
        for _, bit, row in PLA_INPUTS:
            c = row[p]
            if c == "*":
                care |= 1 << bit
                value |= 1 << bit
            elif c == "/":
                care |= 1 << bit
            else:
                assert c == ".", (row, p)
        terms.append((care, value))
    sums = []
    for name, inverted, row in PLA_OUTPUTS:
        assert len(row) == N_TERMS
        sums.append((name, inverted, [p for p in range(N_TERMS) if row[p] == "+"]))
    return terms, sums


_TERMS, _SUMS = _compile()


@functools.lru_cache(maxsize=None)
def pla(i):
    """Outputs of the PLA for the 16-bit input word i (bit n = input In).

    Returns a dict of the output names above to 0 or 1 (pin levels). Do not
    change the dict: it is cached.
    """
    active = [(i & care) == value for care, value in _TERMS]
    out = {}
    for name, inverted, plist in _SUMS:
        s = any(active[p] for p in plist)
        out[name] = int(not s) if inverted else int(s)
    return out


def _ls139(n_g, a, b):
    """One half of a 74LS139: returns (Y0, Y1, Y2, Y3)."""
    if n_g:
        return (1, 1, 1, 1)
    sel = a + 2 * b
    return tuple(0 if k == sel else 1 for k in range(4))


# Board-level inputs of U301 in the order of the test vector (bit 0 first).
# test/tb_u301.v drives the same order.
VECTOR_BITS = [
    "n_cas", "n_loram", "n_hiram", "n_charen", "n_va14",
    "a15", "a14", "a13", "a12", "ba", "aec", "r_w",
    "n_exrom", "n_game", "va5", "va4",
    "a8", "a9", "a10", "a11", "n_dma",
]

# Outputs in the order test/tb_u301.v prints them.
OUTPUT_ORDER = [
    "n_casram", "n_basic", "n_kernal", "n_charom", "gr_w", "n_roml",
    "n_romh", "n_vic", "n_sid", "n_cia1", "n_cia2", "n_io1", "n_io2",
    "n_coloram", "n_aec", "caec", "rdy", "aec_n_oe", "n_buf_oe",
]


def u301(v):
    """Expected U301 outputs for the 21-bit test vector v, PLA_ENABLE high."""
    s = {name: (v >> k) & 1 for k, name in enumerate(VECTOR_BITS)}
    # PLA input word: the pins map 1:1 to I0 to I15, except that the PLA's
    # I10 is ~AEC, which the CPLD makes from AEC.
    i = v & 0xFFFF
    i ^= 1 << 10
    f = pla(i)
    # U15A: G = ~I/O, A = A10, B = A11 -> ~VIC, ~SID, ~COLOR, ~CIAS
    vic, sid, color, cias = _ls139(f["#IO"], s["a10"], s["a11"])
    # U15B: G = ~CIAS, A = A8, B = A9 -> ~CIA1, ~CIA2, ~I/O1, ~I/O2
    cia1, cia2, io1, io2 = _ls139(cias, s["a8"], s["a9"])
    return {
        "n_casram": f["#CASRAM"],
        "n_basic": f["#BASIC"],
        "n_kernal": f["#KERNAL"],
        "n_charom": f["#CHARROM"],
        "gr_w": f["#GRW"],
        "n_roml": f["#ROML"],
        "n_romh": f["#ROMH"],
        "n_vic": vic,
        "n_sid": sid,
        "n_cia1": cia1,
        "n_cia2": cia2,
        "n_io1": io1,
        "n_io2": io2,
        "n_coloram": color & s["aec"],          # U27
        "n_aec": 1 - s["aec"],                  # U8 gate B
        "caec": s["aec"] & s["n_dma"],          # U27
        "rdy": s["ba"] & s["n_dma"],            # U27
        "aec_n_oe": s["aec"],                   # #135
        "n_buf_oe": 0,                          # U305 on (#219)
    }


def u301_line(v):
    """Expected output line of the testbench for vector v."""
    o = u301(v)
    return "".join(str(o[name]) for name in OUTPUT_ORDER)


# ---------------------------------------------------------------------------
# Appendix A of the paper: memory maps, one character per 4k block $0xxx to
# $Fxxx. r = RAM, B = BASIC, K = KERNAL, C = CHARROM, I = I/O, L = ROML,
# H = ROMH, - = nothing selected.

# CPU maps: LHGX (~LORAM ~HIRAM ~GAME ~EXROM, x = either) ->
# {~CHAREN: (read map, write map)}
CPU_MAPS = {
    "1111": {1: ("rrrrrrrrrrBBrIKK", "rrrrrrrrrrrrrIrr"),
             0: ("rrrrrrrrrrBBrCKK", "rrrrrrrrrrrrrrrr")},  # A.1
    "011x": {1: ("rrrrrrrrrrrrrIKK", "rrrrrrrrrrrrrIrr"),
             0: ("rrrrrrrrrrrrrCKK", "rrrrrrrrrrrrrrrr")},  # A.2
    "1000": {1: ("rrrrrrrrrrrrrIrr", "rrrrrrrrrrrrrIrr"),
             0: ("rrrrrrrrrrrrrrrr", "rrrrrrrrrrrrrrrr")},  # A.3
    "101x": {1: ("rrrrrrrrrrrrrIrr", "rrrrrrrrrrrrrIrr"),
             0: ("rrrrrrrrrrrrrCrr", "rrrrrrrrrrrrrrrr")},  # A.4
    "001x": {c: ("rrrrrrrrrrrrrrrr", "rrrrrrrrrrrrrrrr") for c in (0, 1)},  # A.5
    "00x0": {c: ("rrrrrrrrrrrrrrrr", "rrrrrrrrrrrrrrrr") for c in (0, 1)},  # A.5
    "1100": {1: ("rrrrrrrrLLHHrIKK", "rrrrrrrrrrrrrIrr"),
             0: ("rrrrrrrrLLHHrCKK", "rrrrrrrrrrrrrrrr")},  # A.6
    "0100": {1: ("rrrrrrrrrrHHrIKK", "rrrrrrrrrrrrrIrr"),
             0: ("rrrrrrrrrrHHrCKK", "rrrrrrrrrrrrrrrr")},  # A.7
    "1110": {1: ("rrrrrrrrLLBBrIKK", "rrrrrrrrrrrrrIrr"),
             0: ("rrrrrrrrLLBBrCKK", "rrrrrrrrrrrrrrrr")},  # A.8
    "xx01": {c: ("r-------LL---IHH", "r-------LL---IHH") for c in (0, 1)},  # A.9
}

# VIC-II maps: VIC-II address blocks $0000 to $3000.
# A.10, GX = 1x or 00: {~VA14: map}; A.11 and A.12, GX = 01, with A15 to
# A12 at 1111 (pull-ups) and 0111 (a cartridge drives them).
VIC_MAPS = {
    "normal": {0: "rrrr", 1: "rCrr"},
    "ultimax": {0b1111: "rrrH", 0b0111: "---H"},
}


def _what(f):
    """Which device the PLA outputs select, as a map character."""
    sel = [c for c, name in (("B", "#BASIC"), ("K", "#KERNAL"),
                             ("C", "#CHARROM"), ("I", "#IO"),
                             ("L", "#ROML"), ("H", "#ROMH"))
           if f[name] == 0]
    ram = f["#CASRAM"] == 0
    if ram:
        sel.append("r")
    assert len(sel) <= 1, sel
    return sel[0] if sel else "-"


def _expand(pattern):
    """All 4-bit values a pattern like '011x' stands for, as bit lists."""
    out = [[]]
    for c in pattern:
        out = [o + [b] for o in out for b in ((0, 1) if c == "x" else (int(c),))]
    return out


def _pla_word(**bits):
    names = {"n_cas": 0, "n_loram": 1, "n_hiram": 2, "n_charen": 3,
             "n_va14": 4, "a15": 5, "a14": 6, "a13": 7, "a12": 8, "ba": 9,
             "n_aec": 10, "r_w": 11, "n_exrom": 12, "n_game": 13,
             "va13": 14, "va12": 15}
    return sum(v << names[k] for k, v in bits.items())


def check_memory_maps():
    """Check the fuse table against appendix A. Returns the number of
    checked cells."""
    n = 0
    for lhgx, by_charen in CPU_MAPS.items():
        for lo, hi, game, exrom in _expand(lhgx):
            for charen, (rmap, wmap) in by_charen.items():
                for rw, m in ((1, rmap), (0, wmap)):
                    for block in range(16):
                        f = pla(_pla_word(
                            n_cas=0, n_loram=lo, n_hiram=hi, n_charen=charen,
                            n_va14=1, a15=block >> 3 & 1, a14=block >> 2 & 1,
                            a13=block >> 1 & 1, a12=block & 1, ba=1, n_aec=0,
                            r_w=rw, n_exrom=exrom, n_game=game, va13=0, va12=0))
                        got = _what(f)
                        assert got == m[block], (lhgx, charen, rw, hex(block), got, m[block])
                        n += 1
    # VIC-II, not Ultimax: GX = 1x or 00. In VIC-II cycles the PLA sees
    # A15 to A12 pulled up and R/~W high.
    for game, exrom in ((1, 0), (1, 1), (0, 0)):
        for va14, m in VIC_MAPS["normal"].items():
            for lo in (0, 1):
                for hi in (0, 1):
                    for charen in (0, 1):
                        for block in range(4):
                            f = pla(_pla_word(
                                n_cas=0, n_loram=lo, n_hiram=hi, n_charen=charen,
                                n_va14=va14, a15=1, a14=1, a13=1, a12=1, ba=1,
                                n_aec=1, r_w=1, n_exrom=exrom, n_game=game,
                                va13=block >> 1, va12=block & 1))
                            assert _what(f) == m[block], (game, exrom, va14, block)
                            n += 1
    # VIC-II in Ultimax.
    for addr, m in VIC_MAPS["ultimax"].items():
        for va14 in (0, 1):
            for block in range(4):
                f = pla(_pla_word(
                    n_cas=0, n_loram=1, n_hiram=1, n_charen=1, n_va14=va14,
                    a15=addr >> 3 & 1, a14=addr >> 2 & 1, a13=addr >> 1 & 1,
                    a12=addr & 1, ba=1, n_aec=1, r_w=1, n_exrom=1, n_game=0,
                    va13=block >> 1, va12=block & 1))
                assert _what(f) == m[block], (bin(addr), va14, block)
                n += 1
    # Appendix A, introduction: CPU reads of I/O while BA is low go to RAM;
    # writes still reach I/O.
    for rw, want in ((1, "r"), (0, "I")):
        f = pla(_pla_word(n_cas=0, n_loram=1, n_hiram=1, n_charen=1, n_va14=1,
                          a15=1, a14=1, a13=0, a12=1, ba=0, n_aec=0, r_w=rw,
                          n_exrom=1, n_game=1, va13=0, va12=0))
        assert _what(f) == want, (rw, _what(f))
        n += 1
    # With ~CAS high, ~CASRAM is high whatever else (p30).
    for i in range(1 << 16):
        if i & 1:
            assert pla(i)["#CASRAM"] == 1
    return n


if __name__ == "__main__":
    print(f"appendix A: {check_memory_maps()} memory map cells match the fuse table")
