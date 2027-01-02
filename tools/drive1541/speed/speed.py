#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""How long the 1541 model takes on a Cortex-M33, without a board (#408).

  speed.py [--cc PATH/arm-none-eabi-gcc] [--cycles N]

Compiles the model as the firmware does, runs the machine code in a small
simulator of the instructions it uses, and compares the result with the same
run on the host. It prints, per 6502 program:

  instructions  Thumb-2 instructions per drive cycle. Counted, so exact.
  clocks        an ESTIMATE: 1 per instruction, 1 more for a load, 2 more for
                a taken branch or call, 3 more for a table branch or a return
                from memory, 1 per further register of a multiple load or store,
                11 more for a division. Arm publishes no table for the M33;
                these are meant to be a little too high: for a loop that waits for
                the bus they gave 119 and 95 (with and without interrupts by ATN)
                where a board took 96 and 78 (firmware/bench/drive-speed).
                What a program needs depends on its accesses to the 6522s, so
                look at the line that fits, not at the lowest. Waits for SRAM
                that the DMA or the other core uses are not in it.

Without --cc it takes the compiler of the Arduino core that env ARDUINO_CLI and
ARDUINO_DIRECTORIES_DATA name, as firmware/build.sh does.
"""

import argparse
import ctypes
import glob
import os
import random
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
LIB = os.path.join(HERE, "../../../firmware/libraries/Compact64Drive/src")
# As in platform.txt and boards.txt of Arduino-Pico 6.3.2 for the RP2350.
FLAGS = ("-mcpu=cortex-m33 -mthumb -march=armv8-m.main+fp+dsp -mfloat-abi=softfp -mcmse "
         "-ffunction-sections -fdata-sections -Os -std=gnu23 -fno-builtin -DD1541_TARGET").split()
RAM = 0x20000000
SIZE = 0x20000
MASK = 0xFFFFFFFF

# ---- The simulator ----------------------------------------------------------

CONDS = {
    "eq": "F[1]", "ne": "not F[1]", "cs": "F[2]", "cc": "not F[2]", "mi": "F[0]", "pl": "not F[0]",
    "vs": "F[3]", "vc": "not F[3]", "hi": "(F[2] and not F[1])", "ls": "(not F[2] or F[1])",
    "ge": "F[0] == F[3]", "lt": "F[0] != F[3]", "gt": "(not F[1] and F[0] == F[3])",
    "le": "(F[1] or F[0] != F[3])",
}
REGS = {f"r{i}": i for i in range(13)}
REGS.update(sb=9, sl=10, fp=11, ip=12, sp=13, lr=14, pc=15)
BASES = ("ldrsb ldrsh ldrb ldrh ldrd ldr strb strh strd str ldmia ldmdb stmia stmdb push pop movw movt "
         "mov mvn add adc sub sbc rsb neg and orr eor bic orn lsl lsr asr ror cmp cmn tst teq ubfx "
         "sbfx bfi bfc uxtb uxth sxtb sxth uxtab uxtah sxtab sxtah mul mla mls udiv sdiv clz cbz "
         "cbnz tbb tbh blx bl bx b nop").split()


def add_flags(a, b, c):
    """a + b + c with the flags N, Z, C, V."""
    total = a + b + c
    r = total & MASK
    return r, r >> 31, r == 0, total >> 32, (~(a ^ b) & (a ^ r)) >> 31 & 1


class Cpu:
    def __init__(self, image, listing):
        self.mem = bytearray(SIZE)
        self.mem[:len(image)] = image
        view = memoryview(self.mem)
        self.B, self.H, self.W = view, view.cast("H"), view.cast("I")
        self.R = [0] * 16
        self.F = [0, 0, 0, 0]
        self.blocks = {}
        self.code = {}
        for line in listing.splitlines():
            m = re.match(r"^([0-9a-f]{8}):\t(\S+)(?:\t(.*?))?\s*(?:@.*)?$", line.strip())
            if m and not m[2].startswith("."):
                ops = re.sub(r"\s*(<.*|@.*|;.*)$", "", m[3] or "")
                self.code[int(m[1], 16)] = (m[2], ops)
        self.order = {}
        prev = None
        for a in sorted(self.code):
            if prev is not None:
                self.order[prev] = a
            prev = a

    # Operands.
    @staticmethod
    def reg(name):
        return f"R[{REGS[name]}]"

    def value(self, parts):
        """The flexible second operand: '#n', 'rX' or 'rX, lsl #n'."""
        if parts[0].startswith("#"):
            return str(int(parts[0][1:], 0) & MASK)
        r = self.reg(parts[0])
        if len(parts) > 1:
            kind, n = parts[1].split()
            r = self.shift(kind, r, n[1:])
        return r

    @staticmethod
    def shift(kind, a, n):
        if kind == "lsl":
            return f"(({a} << {n}) & {MASK})"
        if kind == "lsr":
            return f"({a} >> {n})"
        if kind == "asr":
            return f"((({a} ^ 0x80000000) - 0x80000000 >> {n}) & {MASK})"
        if kind == "ror":
            return f"(({a} >> {n} | {a} << (32 - {n})) & {MASK})"
        raise ValueError(kind)

    def translate(self, pc):
        """One instruction as Python lines; returns (lines, ends_block)."""
        name, text = self.code[pc]
        name = name.replace(".w", "").replace(".n", "")
        base = next((b for b in BASES if name.startswith(b) and
                     re.fullmatch(r"s?(%s)?" % "|".join(CONDS), name[len(b):])), None)
        # 'bls', 'bcs' and 'blt' are branches, 'bics' is not.
        if name[0] == "b" and name[1:] in CONDS:
            base, rest = "b", name[1:]
        elif base is None:
            raise NotImplementedError(f"{pc:08x}: {name} {text}")
        else:
            rest = name[len(base):]
        sets = rest.startswith("s") and rest not in CONDS
        cond = rest[1:] if sets else rest
        p = [x.strip() for x in re.split(r",\s*(?![^\[{]*[\]}])", text)] if text else []
        out = []
        end = False
        nxt = self.order.get(pc, pc + 4)
        cost = 1

        def nz(r):
            out.append(f"F[0] = {r} >> 31; F[1] = {r} == 0")

        def jump(expr, extra):
            out.append(f"T[0] += {extra}")
            out.append(f"return {expr}")

        def address(text, then):
            m = re.fullmatch(r"\[(.*?)\](!)?", text)
            q = [x.strip() for x in m[1].split(",")]
            b = self.reg(q[0]) if q[0] != "pc" else str((pc + 4) & ~3)
            if then:  # [rX], #n
                return b, b, then[0][1:]
            if len(q) == 1:
                return b, None, None
            if q[1].startswith("#"):
                e = f"{b} + {int(q[1][1:], 0)}"
                return (e, b, None) if m[2] else (e, None, None)
            return f"{b} + {self.value(q[1:])}", None, None

        if base in ("nop",):
            pass
        elif base in ("ldr", "ldrb", "ldrh", "ldrsb", "ldrsh", "ldrd", "str", "strb", "strh", "strd"):
            n = 2 if base.endswith("d") else 1
            e, wb, post = address(p[n], p[n + 1:])
            out.append(f"a = ({e}) - {RAM} & {MASK}")
            load = base.startswith("ldr")
            cost = 2 if load else 1
            kind = base[3:]
            cell = {"": "W[a >> 2]", "b": "B[a]", "h": "H[a >> 1]", "sb": "B[a]", "sh": "H[a >> 1]",
                    "d": "W[a >> 2]"}[kind]
            if kind == "d":
                out.append("assert not a & 3")
            if load:
                if kind == "":  # the M33 allows unaligned words
                    cell = "(W[a >> 2] if not a & 3 else int.from_bytes(B[a:a + 4], 'little'))"
                if kind == "sb":
                    cell = f"(({cell} ^ 0x80) - 0x80 & {MASK})"
                elif kind == "sh":
                    cell = f"(({cell} ^ 0x8000) - 0x8000 & {MASK})"
                if kind == "h":
                    out.append("if L[0] <= a < L[1]: L[2]()")
                if kind == "d":
                    cost = 3
                    out.append("v, w = W[a >> 2], W[(a >> 2) + 1]")
                    out.append(f"{self.reg(p[0])} = v; {self.reg(p[1])} = w")
                elif p[0] == "pc":
                    out.append(f"v = {cell}")
                else:
                    out.append(f"{self.reg(p[0])} = {cell}")
            else:
                keep = {"": "", "b": " & 0xFF", "h": " & 0xFFFF", "d": ""}[kind]
                if kind == "":
                    out.append(f"if a & 3: B[a:a + 4] = {self.reg(p[0])}.to_bytes(4, 'little')")
                    out.append(f"else: {cell} = {self.reg(p[0])}")
                else:
                    out.append(f"{cell} = {self.reg(p[0])}{keep}")
                if kind == "d":
                    cost = 2
                    out.append(f"W[(a >> 2) + 1] = {self.reg(p[1])}")
            if wb:
                out.append(f"{wb} = {wb} + ({post}) & {MASK}" if post else f"{wb} = a + {RAM}")
            if load and p[0] == "pc":
                jump("v & ~1", 3)
                end = True
        elif base in ("push", "pop", "ldmia", "ldmdb", "stmia", "stmdb"):
            names = p[-1].strip("{}").split(",")
            regs = []
            for x in names:
                x = x.strip()
                if "-" in x:
                    lo, hi = x.split("-")
                    regs += range(REGS[lo], REGS[hi] + 1)
                else:
                    regs.append(REGS[x])
            b = "sp" if base in ("push", "pop") else p[0].rstrip("!")
            back = base in ("push", "pop") or p[0].endswith("!")
            down = base in ("push", "stmdb", "ldmdb")
            load = base in ("pop", "ldmia", "ldmdb")
            cost = 1 + len(regs)
            out.append(f"a = ({self.reg(b)} - {RAM + (4 * len(regs) if down else 0)}) >> 2")
            if back:
                out.append(f"{self.reg(b)} += {-4 * len(regs) if down else 4 * len(regs)}")
            for i, r in enumerate(regs):
                out.append(f"R[{r}] = W[a + {i}]" if load else f"W[a + {i}] = R[{r}]")
            if load and 15 in regs:
                jump("R[15] & ~1", 3)
                end = True
        elif base in ("movw", "mov", "mvn", "movt"):
            if base == "movt":
                out.append(f"{self.reg(p[0])} = {self.reg(p[0])} & 0xFFFF | {int(p[1][1:], 0) << 16}")
            else:
                v = self.value(p[1:])
                out.append(f"v = {v}" if base != "mvn" else f"v = {v} ^ {MASK}")
                out.append(f"{self.reg(p[0])} = v")
                if sets:
                    nz("v")
        elif base in ("add", "adc", "sub", "sbc", "rsb", "neg", "cmp", "cmn"):
            if base in ("cmp", "cmn"):
                p = ["-"] + p
                sets = True
            if base == "neg":
                p = [p[0], p[1], "#0"]
                base = "rsb"
            if len(p) == 2 or (len(p) > 2 and " " in p[2]):
                p = [p[0]] + p
            a = self.reg(p[1]) if p[1] != "pc" else str((pc + 4) & ~3)
            b = self.value(p[2:])
            if base == "rsb":
                a, b = b, a
            carry = {"add": "0", "cmn": "0", "adc": "F[2]", "sbc": "F[2]"}.get(base, "1")
            if base in ("sub", "sbc", "rsb", "cmp"):
                b = f"({b} ^ {MASK})"
            if sets:
                out.append(f"v, F[0], F[1], F[2], F[3] = add_flags({a}, {b}, {carry})")
            else:
                out.append(f"v = {a} + {b} + {carry} & {MASK}")
            if p[0] != "-":
                out.append(f"{self.reg(p[0])} = v")
        elif base in ("and", "orr", "eor", "bic", "orn", "tst", "teq"):
            if base in ("tst", "teq"):
                p = ["-"] + p
                sets = True
            if len(p) == 2 or (len(p) > 2 and " " in p[2]):
                p = [p[0]] + p
            b = self.value(p[2:])
            sign = {"and": "&", "tst": "&", "orr": "|", "eor": "^", "teq": "^", "bic": "&", "orn": "|"}[base]
            if base in ("bic", "orn"):
                b = f"({b} ^ {MASK})"
            if sets and len(p) > 3:
                # The shifter's carry.
                kind, n = p[3].split()
                n = int(n[1:])
                r = self.reg(p[2])
                out.append(f"F[2] = {r} >> {32 - n if kind == 'lsl' else n - 1} & 1")
            elif sets and p[2].startswith("#") and int(p[2][1:], 0) & MASK > 255:
                n = int(p[2][1:], 0) & MASK
                if n != (n & 0xFF) * 0x10001 and n != (n >> 8 & 0xFF) * 0x1000100 and n != (n & 0xFF) * 0x1010101:
                    out.append(f"F[2] = {n >> 31}")
            out.append(f"v = {self.reg(p[1])} {sign} {b}")
            if p[0] != "-":
                out.append(f"{self.reg(p[0])} = v")
            if sets:
                nz("v")
        elif base in ("lsl", "lsr", "asr", "ror"):
            if len(p) == 2:
                p = [p[0]] + p
            a = self.reg(p[1])
            if p[2].startswith("#"):
                n = int(p[2][1:])
                if sets:
                    out.append(f"F[2] = {a} >> {32 - n if base == 'lsl' else n - 1} & 1")
                out.append(f"v = {self.shift(base, a, n)}")
            else:
                out.append(f"n = {self.reg(p[2])} & 255")
                if sets:
                    bit = {"lsl": "32 - n", "lsr": "n - 1", "asr": "min(n, 32) - 1", "ror": "n - 1 & 31"}[base]
                    past = "n <= 32 and " if base in ("lsl", "lsr") else ""
                    out.append(f"F[2] = F[2] if n == 0 else {past}{a} >> ({bit}) & 1")
                out.append(f"v = {self.shift(base, a, 'n')}")
            out.append(f"{self.reg(p[0])} = v")
            if sets:
                nz("v")
        elif base in ("ubfx", "sbfx"):
            lsb, width = int(p[2][1:]), int(p[3][1:])
            e = f"{self.reg(p[1])} >> {lsb} & {(1 << width) - 1}"
            if base == "sbfx":
                e = f"(({e}) ^ {1 << width - 1}) - {1 << width - 1} & {MASK}"
            out.append(f"{self.reg(p[0])} = {e}")
        elif base in ("bfi", "bfc"):
            lsb, width = int(p[-2][1:]), int(p[-1][1:])
            m = (1 << width) - 1 << lsb
            v = f" | {self.reg(p[1])} << {lsb} & {m}" if base == "bfi" else ""
            out.append(f"{self.reg(p[0])} = {self.reg(p[0])} & {m ^ MASK}{v}")
        elif base in ("uxtb", "uxth", "sxtb", "sxth", "uxtab", "uxtah", "sxtab", "sxtah"):
            if len(p) == 1:
                p = p * 2
            plus = "a" in base[3:]
            rest = p[2 if plus else 1:]
            v = self.value(rest)
            bits = 8 if base.endswith("b") else 16
            v = f"({v} & {(1 << bits) - 1})"
            if base[0] == "s":
                v = f"(({v} ^ {1 << bits - 1}) - {1 << bits - 1})"
            if plus:
                v = f"{self.reg(p[1])} + {v}"
            out.append(f"{self.reg(p[0])} = {v} & {MASK}")
        elif base in ("mul", "mla", "mls"):
            if len(p) == 2:
                p = [p[0]] + p
            e = f"{self.reg(p[1])} * {self.reg(p[2])}"
            if base == "mla":
                e = f"{self.reg(p[3])} + {e}"
            elif base == "mls":
                e = f"{self.reg(p[3])} - {e}"
            out.append(f"v = {e} & {MASK}")
            out.append(f"{self.reg(p[0])} = v")
            if sets:
                nz("v")
        elif base == "udiv":
            cost = 12
            out.append(f"v = {self.reg(p[2])}")
            out.append(f"{self.reg(p[0])} = {self.reg(p[1])} // v if v else 0")
        elif base == "clz":
            out.append(f"{self.reg(p[0])} = 32 - {self.reg(p[1])}.bit_length()")
        elif base in ("cbz", "cbnz"):
            out.append(f"if {self.reg(p[0])} {'==' if base == 'cbz' else '!='} 0:")
            out.append("    T[0] += 2")
            out.append(f"    return {int(p[1], 16)}")
        elif base in ("tbb", "tbh"):
            q = re.fullmatch(r"\[pc, (\w+)(?:, lsl #1)?\]", p[0])
            at = pc + 4 - RAM
            cell = f"B[{at} + {self.reg(q[1])}]" if base == "tbb" else f"H[{at} + 2 * {self.reg(q[1])} >> 1]"
            jump(f"{pc + 4} + 2 * {cell}", 3)
            end = True
        elif base == "b":
            jump(int(p[0], 16), 2)
            end = not cond
        elif base == "bl":
            out.append(f"R[14] = {nxt | 1}")
            jump(int(p[0], 16), 2)
            end = True
        elif base == "blx":
            out.append(f"v = {self.reg(p[0])} & ~1")
            out.append(f"R[14] = {nxt | 1}")
            jump("v", 2)
            end = True
        elif base == "bx":
            jump(f"{self.reg(p[0])} & ~1", 2)
            end = not cond
        else:
            raise NotImplementedError(name)
        if cond:
            out = [f"if {CONDS[cond]}:"] + ["    " + x for x in out]
            end = False
        return [f"T[0] += {cost}; T[1] += 1"] + out, end

    def block(self, pc):
        lines = []
        at = pc
        for _ in range(40):
            name, _text = self.code[at]
            if re.fullmatch(r"it[te]*", name):
                lines.append("T[0] += 1; T[1] += 1")
                # Inside an IT block the flags are those from before it, unless
                # an instruction sets them, which the compiler does not do here.
                at = self.order[at]
                continue
            more, end = self.translate(at)
            lines += more
            if end:
                break
            at = self.order[at]
        else:
            end = False
        if not end:
            lines.append(f"return {at}")
        source = "def f(R, F, B, H, W, T, L):\n" + "\n".join("    " + x for x in lines)
        scope = {"add_flags": add_flags}
        exec(compile(source, f"{pc:08x}", "exec"), scope)
        self.blocks[pc] = scope["f"]
        return scope["f"]

    def call(self, pc, args, on_lookup=None, table=(0, 0), hooks=()):
        """Calls a function; returns [clocks, instructions] of it and of `hooks`."""
        R, F, B, H, W = self.R, self.F, self.B, self.H, self.W
        R[:len(args)] = args
        R[13] = RAM + SIZE - 16
        R[14] = 0xFFFFFFFF
        own, other = [0, 0], [0, 0]
        L = (table[0] - RAM, table[1] - RAM, lambda: on_lookup(own, other))
        blocks = self.blocks
        while pc != 0xFFFFFFFE:
            f = blocks.get(pc) or self.block(pc)
            pc = f(R, F, B, H, W, other if pc in hooks else own, L)
        return own, other


# ---- 6502 programs ----------------------------------------------------------

OPCODES = {
    "lda#": 0xA9, "ldx#": 0xA2, "ldy#": 0xA0, "and#": 0x29, "ora#": 0x09, "eor#": 0x49, "adc#": 0x69,
    "cmp#": 0xC9, "lda": 0xA5, "sta": 0x85, "ldx": 0xA6, "stx": 0x86, "inc": 0xE6, "dec": 0xC6,
    "asl": 0x06, "rol": 0x26, "ror": 0x66, "eor": 0x45, "ora": 0x05, "adc": 0x65, "lda,x": 0xB5,
    "sta,x": 0x95, "lda(),y": 0xB1, "sta(),y": 0x91, "eor(),y": 0x51, "slo(),y": 0x13, "rra(),y": 0x73,
    "LDA": 0xAD, "STA": 0x8D, "STX": 0x8E, "LDX": 0xAE, "BIT": 0x2C, "INC": 0xEE, "DEC": 0xCE,
    "CPX": 0xEC, "ORA": 0x0D, "LDA,x": 0xBD, "LDA,y": 0xB9, "STA,x": 0x9D, "INC,x": 0xFE, "RRA,x": 0x7F,
    "JMP": 0x4C, "JSR": 0x20, "bpl": 0x10, "bmi": 0x30, "bvc": 0x50, "bcc": 0x90, "bcs": 0xB0,
    "bne": 0xD0, "beq": 0xF0, "clv": 0xB8, "sei": 0x78, "cli": 0x58, "clc": 0x18, "sec": 0x38,
    "inx": 0xE8, "dex": 0xCA, "iny": 0xC8, "dey": 0x88, "tax": 0xAA, "txa": 0x8A, "asl.a": 0x0A,
    "lsr.a": 0x4A, "ror.a": 0x6A, "rol.a": 0x2A, "pha": 0x48, "pla": 0x68, "rts": 0x60, "rti": 0x40,
    "nop": 0xEA, "sed": 0xF8, "cld": 0xD8, "php": 0x08, "plp": 0x28,
}


def assemble(text, at):
    """'label:', 'op', 'op operand'; capitals take two bytes, b.. a label."""
    labels = {}
    for final in (False, True):
        out = bytearray()
        for word in [w.strip() for w in text.replace("\n", ";").split(";") if w.strip()]:
            op, *arg = word.split()
            while op.endswith(":"):
                labels[op[:-1]] = at + len(out)
                op, *arg = arg or [""]
            if not op:
                continue
            out.append(OPCODES[op])
            if not arg:
                continue
            value = int(arg[0], 16) if re.fullmatch(r"[0-9A-F]+", arg[0]) else labels.get(arg[0], at)
            if op[0].isupper():
                out += value.to_bytes(2, "little")
            elif op[0] == "b":
                out.append((value - at - len(out) - 1) & 0xFF if final else 0)
            else:
                out.append(value)
    return bytes(out)


# Own programs, in the manner of what a drive does.
START = "sei; cld; lda# 1A; STA 1802; lda# 6F; STA 1C02; lda# 00; STA 1800; "
MOTOR = "lda# 64; STA 1C00; lda# EE; STA 1C0C; lda# 01; STA 1C0B; "
HANDLER = "pha; LDA 1C0D; bpl other; LDA 1C04; dec 20; pla; rti; other: LDA 1801; inc 21; pla; rti"
PROGRAMS = {
    # Waiting, with interrupts from timer 1 and ATN allowed.
    "main loop": (START + """lda# 82; STA 180E; lda# 01; STA 180C; lda# C0; STA 1C0E; lda# 40; STA 1C0B
        lda# 3A; STA 1C05; cli
        again: lda 7C; beq none; lda# 00; sta 7C
        none: ldx# 05; scan: lda,x 00; bmi job; next: dex; bpl scan; lda 20; eor 21; sta 30; JMP again
        job: inc 31; JMP next""", 14),
    # Waiting for a line of the bus, in the two shortest ways.
    "bus wait": (START + """lda# 82; STA 180E; lda# 01; STA 180C; lda# C0; STA 1C0E; lda# 40; STA 1C0B
        lda# 3A; STA 1C05; cli
        again: BIT 1800; bpl again; JMP again""", 31),
    "wait, no ATN": (START + """lda# 40; STA 1C0B; lda# 3A; STA 1C05; lda# C0; STA 1C0E; cli
        again: BIT 1800; bpl again; JMP again""", 31),
    # Bytes from the disk at the highest density.
    "read a sector": (START + MOTOR + """lda# 00; sta 30; lda# 03; sta 31; ldy# 00
        byte: bvc byte; clv; LDA 1C01; sta(),y 30; iny; bne byte
        inc 32; JMP byte""", 31),
    # Two bits at a time to the serial bus, with fixed times.
    "fast loader": (START + """ldy# 00
        byte: wait: LDA 1800; and# 04; cmp# 08; beq wait
        LDA,y 0300; sta 20; and# 0F; tax; LDA,x 0400; STA 1800; asl.a; and# 0F; STA 1800
        lda 20; ror.a; ror.a; ror.a; ror.a; and# 0F; STA 1800; asl.a; and# 0F; nop; STA 1800
        iny; bne byte; JMP byte""", 31),
    # GCR into bytes: shifts, tables, zero page.
    "decode": (START + """ldy# 00; lda# 03; sta 31; lda# 00; sta 30
        loop: lda(),y 30; sta 40; lda# 00; asl 40; rol.a; asl 40; rol.a; asl 40; rol.a; asl 40; rol.a
        tax; lda,x 50; asl.a; asl.a; ora 40; eor 41; sta 41; STA,x 0500; clc; adc 42; sta 42
        iny; bne loop; JMP loop""", 31),
    # Nothing but accesses to the 6522s, both sending interrupts.
    "6522s only": (START + MOTOR + """lda# 82; STA 180E; lda# 01; STA 180C; lda# C2; STA 1C0E
        lda# 41; STA 1C0B; lda# 30; STA 1C04; lda# 00; STA 1C05; cli; ldx# 00
        loop: INC 1800; INC,x 1C00; LDA 1C01; LDA 1C04; INC 180F; DEC 1C00; LDA 180D; LDA 1800
        BIT 1C00; INC 1C06; DEC 1C06; RRA,x 1C0A; JMP loop""", 6),
    # The fewest drive cycles for the events that come.
    "short ones": (START + MOTOR + """lda# 82; STA 180E; lda# 01; STA 180C; lda# C2; STA 1C0E; cli
        loop: cli; sed; adc# 19; cld; sei; clv; cli; adc# 77; sei; cli; php; plp; nop; clv; LDA 1C01
        JMP loop""", 7),
}


def random_rom(seed):
    """Random opcodes over RAM and the 6522s, without JAM and JMP."""
    r = random.Random(seed)
    out = bytearray(assemble(START + MOTOR + "lda# C2; STA 1C0E; lda# 41; STA 1C0B; lda# 90; STA 1C05; cli", 0xC000))
    sizes = {0x0: 2, 0x1: 2, 0x3: 2, 0x4: 2, 0x5: 2, 0x6: 2, 0x7: 2, 0x8: 1, 0xA: 1, 0xC: 3, 0xD: 3, 0xE: 3, 0xF: 3}
    while len(out) < 0x3F00:
        op = r.randrange(256)
        low = op & 15
        if low == 2 or op in (0x00, 0x20, 0x40, 0x60, 0x4C, 0x6C, 0x9B, 0x9C, 0x9E, 0x9F, 0x93, 0xBB, 0x9A):
            continue
        size = 3 if low in (9, 11) and op & 16 else 2 if low in (9, 11) else sizes[low]
        out.append(op)
        if op & 0x1F == 0x10:
            out.append(r.randrange(8))
        elif size == 2:
            out.append(r.randrange(256))
        elif size == 3:
            a = r.choice([0x1800, 0x1C00]) + r.choice([0, 1, 4, 5, 6, 8, 13, 15]) if r.random() < 0.2 else \
                0x200 + r.randrange(0x500)
            out += a.to_bytes(2, "little")
    out += assemble("JMP C080", 0)
    return bytes(out)


# ---- Measurement ------------------------------------------------------------

def tool(cc, name):
    return re.sub(r"gcc$", name, cc)


def find_cc():
    data = os.environ.get("ARDUINO_DIRECTORIES_DATA", "")
    found = sorted(glob.glob(f"{data}/packages/rp2040/tools/pqt-gcc/*/bin/arm-none-eabi-gcc")) if data else []
    if not found:
        sys.exit("no compiler: give --cc, or set ARDUINO_DIRECTORIES_DATA")
    return found[-1]


def host_run(host, rom, atn_shift, cycles):
    """Runs a program on the host. Returns the cycle of each opcode, the last
    cycle and a hash of the final state."""
    ctypes.memmove((ctypes.c_uint8 * 0x4000).in_dll(host, "rom"), bytes(rom), 0x4000)
    ctypes.c_uint32.in_dll(host, "atn_shift").value = atn_shift
    fetched = ctypes.c_uint32.in_dll(host, "fetched")
    fetched.value = 0
    host.digest.restype = ctypes.c_uint32
    host.setup()
    last = 1007 + cycles
    host.d1541_run(ctypes.byref(ctypes.c_uint8.in_dll(host, "drive")), ctypes.c_uint32(last))
    fetches = (ctypes.c_uint32 * 1000000).in_dll(host, "fetches")
    return list(fetches[:fetched.value]), last, host.digest()


def simulate(image, listing, at, table, hooks, rom, atn_shift, last):
    """The same in the simulator, in one call. Returns the model's and the
    hooks' clocks and instructions, the clock at each opcode, and the hash."""
    cpu = Cpu(image, listing)
    cpu.mem[at("rom") - RAM:at("rom") - RAM + 0x4000] = rom
    cpu.W[at("atn_shift") - RAM >> 2] = atn_shift
    cpu.call(at("setup"), [])
    marks = []
    own, other = cpu.call(at("d1541_run"), [at("drive"), last],
                          lambda own, other: marks.append((own[0], own[1])), table, hooks)
    cpu.call(at("digest"), [])
    return own, other, marks, cpu.R[0]


def report(name, fetches, own, other, marks, hash_target, hash_host):
    if hash_target != hash_host or len(marks) != len(fetches):
        sys.exit(f"{name}: the simulated run ends in another state than the host's "
                 f"({hash_target:08x} {hash_host:08x}, {len(marks)} and {len(fetches)} opcodes)")
    cycles = fetches[-1] - fetches[0]
    instructions, clocks = (marks[-1][i] - marks[0][i] for i in (1, 0))
    worst = (0, 0, 0)
    dense = 0
    budgets = (150, 110, 70)
    behind, most = [0] * 3, [0] * 3
    # From opcode to opcode; an interrupt counts with the instruction before it.
    for i in range(len(fetches) - 1):
        c = fetches[i + 1] - fetches[i]
        n = marks[i + 1][0] - marks[i][0]
        dense = max(dense, (marks[i + 1][1] - marks[i][1]) / c)
        worst = max(worst, (n / c, n, c))
        for k, b in enumerate(budgets):
            behind[k] = max(0, behind[k] + n - b * c)
            most[k] = max(most[k], behind[k])
    worst_text = f"{worst[1]} in {worst[2]}: {worst[0]:.0f}"
    print(f"{name:14}{instructions / cycles:14.1f}{clocks / cycles:7.1f}{other[0] / cycles:7.1f}"
          f"{f'at most {dense:.0f}':>17}{worst_text:>20}{most[0]:12}{most[1]:8}{most[2]:7}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--cc")
    ap.add_argument("--cycles", type=int, default=20000, help="drive cycles per program")
    ap.add_argument("--no-record", action="store_true", help="call hooks.sync for every look at the bus")
    ap.add_argument("--budget", type=int, default=150, help="clocks per drive cycle")
    args = ap.parse_args()
    cc = args.cc or find_cc()
    sources = [os.path.join(HERE, "target.c"), os.path.join(LIB, "drive1541.c")]
    with tempfile.TemporaryDirectory() as tmp:
        record = [] if args.no_record else ["-DRECORD"]
        elf, binary, lib = f"{tmp}/t.elf", f"{tmp}/t.bin", f"{tmp}/t.so"
        subprocess.run([cc, *FLAGS, *record, f"-I{LIB}", "-nostdlib", "-Wl,--no-warn-rwx-segments",
                        f"-Wl,-T,{HERE}/target.ld,-e,setup", *sources, "-o", elf], check=True)
        subprocess.run([tool(cc, "objcopy"), "-O", "binary", elf, binary], check=True)
        subprocess.run(["cc", "-O1", "-shared", "-fPIC", "-DD1541_FETCH=note_fetch", *record, f"-I{LIB}", *sources, "-o", lib], check=True)
        listing = subprocess.run([tool(cc, "objdump"), "-d", "--no-show-raw-insn", elf], check=True,
                                 capture_output=True, text=True).stdout
        names = subprocess.run([tool(cc, "nm"), "-S", elf], check=True, capture_output=True, text=True).stdout
        image = open(binary, "rb").read()
        host = ctypes.CDLL(lib)
    symbols = {}
    for line in names.splitlines():
        f = line.split()
        symbols[f[-1]] = (int(f[0], 16), int(f[1], 16) if len(f) == 4 else 0)
    at = lambda name: symbols[name][0] & ~1
    table = (at("ops"), at("ops") + symbols["ops"][1])
    hooks = set()
    for name in ("hook_sync", "hook_pull", "hook_disk"):
        hooks.update(range(at(name), at(name) + symbols[name][1], 2))
    print(f"code for SRAM: {at('fast_end') - at('fast_start')} bytes, table {symbols['ops'][1]} bytes, "
          f"d1541_t {symbols['drive'][1]} bytes (2048 of them the drive's RAM), ROM 16384 bytes\n")
    print(f"{'':14}{'per drive cycle':>28}{'instructions':>17}{'slowest 6502':>20}{'most behind, clocks,':>24}")
    print(f"{'':14}{'instructions':>14}{'clocks':>7}{'hooks':>7}{'per drive cycle':>17}{'instruction':>20}"
          f"{'at 150':>12}{'at 110':>8}{'at 70':>7}")
    programs = dict(PROGRAMS)
    programs["random"] = (None, 7)
    for name, (text, atn_shift) in programs.items():
        rom = bytearray(0x4000)
        code = assemble(text, 0xC000) if text else random_rom(408)
        rom[:len(code)] = code
        handler = assemble(HANDLER, 0xFF00)
        rom[0x3F00:0x3F00 + len(handler)] = handler
        rom[0x3FFC:] = bytes([0x00, 0xC0, 0x00, 0xFF])
        fetches, last, digest = host_run(host, rom, atn_shift, args.cycles)
        report(name, fetches, *simulate(image, listing, at, table, hooks, rom, atn_shift, last), digest)
    return 0


if __name__ == "__main__":
    sys.exit(main())
