#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Puts one fault after the other into a copy of drive1541.c and runs the tests
on it: each must be found. Shows that the tests are worth something.

  faults.py [WORD]   only the faults whose name contains WORD
"""

import os
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
LIB = os.path.join(HERE, "../../../firmware/libraries/Compact64Drive/src")
CHIPS = os.path.join(HERE, "../../cia/third_party/chips")

# Name, old text (must occur exactly once), new text.
FAULTS = [
    ("timer 1 a cycle late", "v->t1_end = c + v->t1_latch + 2u;\n        break;\n    case 4:",
     "v->t1_end = c + v->t1_latch + 3u;\n        break;\n    case 4:"),
    ("timer 1 period one short", "const uint32_t period = v->t1_latch + 2u;", "const uint32_t period = v->t1_latch + 1u;"),
    ("timer 1 one shot sets its flag again", "v->t1_armed = false;\n            v->pb7 = true;", "v->pb7 = true;"),
    ("timer 1 latch ignored in the cycle it reloads", "if (c == v->t1_last) {", "if (false) {"),
    ("timer 1 reads the latch for $FFFF", "c == v->t1_last ? 0xFFFFu :", "false ? 0xFFFFu :"),
    ("timer 2 a cycle early", "v->t2_end = c + v->t2_held + 2u;", "v->t2_end = c + v->t2_held + 1u;"),
    ("timer 2 wrong after counting pulses", "v->t2_end = c + 2u + v->t2_held;", "v->t2_end = c + 1u + v->t2_held;"),
    ("PB7 not inverted for an even number of periods", "v->pb7 ^= !(more & 1u);", "v->pb7 = !v->pb7;"),
    ("IFR bit 7 without IER", "(v->ifr & v->ier ? 0x80u : 0u)", "(v->ifr ? 0x80u : 0u)"),
    ("T1L-H does not clear the flag", "<< 8);\n            v->ifr &= (uint8_t)~IFR_T1;", "<< 8);"),
    ("IRQ of a 6522 a cycle late", "v->irq_at = v->t1_end;", "v->irq_at = v->t1_end + 1u;"),
    ("IRQ of timer 2 forgotten behind timer 1", "(!v->irq_on || !REACHED(v->t2_end, v->irq_at))", "!v->irq_on"),
    ("CA1 flag in the same cycle", "via_irq(v, c + 1u);\n    }\n}\n\n// CA2 or CB2", "via_irq(v, c);\n    }\n}\n\n// CA2 or CB2"),
    ("port A latch follows later bytes", "if (!(v->ifr & IFR_CA1)) {", "if (true) {"),
    ("port A never latched", "const bool latched = (v->acr & ACR_PA_LATCH) && (v->ifr & IFR_CA1);", "const bool latched = false;"),
    ("byte ready without SOE", "if (d->disk.byte_ready && soe(&d->via[1])) {", "if (d->disk.byte_ready) {"),
    ("disk told too late about a new density", "disk_to(d, c);  // with the old signals", ";"),
    ("disk runs past a byte", "if (n > d->disk.quiet + 1u) {", "if (n > d->disk.quiet + 2u) {"),
    ("new signals do not end the quiet time", "d->disk.quiet = 0;\n        d->disk_next", "d->disk_next"),
    ("ATN edge of the wrong direction", "if (d->atn == (d->via[0].pcr & 1u)) {", "if (d->atn != (d->via[0].pcr & 1u)) {"),
    ("ATN edge with the new PCR", "atn_to(d, c);  // with the old active edge", ";"),
    ("no ATN gate", "lines |= d1541_pulls(d->out, (uint8_t)lines);", "lines |= d->out & 6u;"),
    ("outputs a cycle early", "bus_outputs(d, c + 1u);", "bus_outputs(d, c);"),
    ("wrong jumpers", "(uint32_t)d->jumpers << 5", "(uint32_t)d->jumpers << 4"),
    ("RAM not mirrored", "value = d->ram[addr & 0x7FFu];", "value = addr < 0x800u ? d->ram[addr & 0x7FFu] : addr >> 8;"),
    ("IRQ seen a cycle late", "const uint32_t look = t - 2u - late;", "const uint32_t look = t - 3u - late;"),
    ("taken branches do not delay IRQ", "late = true;\n                goto event;", "goto event;"),
    ("IRQ forgotten when the last cycle clears it", "if (d->acc && REACHED(d->acc_at, look)) {", "if (false) {"),
    ("IRQ before two accesses in a row forgotten", "again ? d->acc_irq & 3u : irq_in(d, c - 1u)", "irq_in(d, c - 1u)"),
    ("ATN in the last cycles taken for earlier", "            atn_to(d, c - 2u);\n", ""),
    ("ATN looked at a cycle off before a late branch", "const uint32_t at = now - 3u - late;", "const uint32_t at = now - 3u;"),
    ("CLI acts at once", "case I_CLI: m = id & ~FLAG_I; goto new_id;", "case I_CLI: id &= ~FLAG_I; d->id = (uint8_t)id; d->next = d->due = now; goto next;"),
    ("SEI acts at once", "case I_SEI: m = id | FLAG_I; goto new_id;", "case I_SEI: id |= FLAG_I; d->id = (uint8_t)id; d->next = d->due = now; goto next;"),
    ("RTI restores I late", "d->next = d->due = now;  // the I flag counts already", ";"),
    ("interrupt pushes B", "PUSH(now + 4u, pack(nz, id, carry, d->v) & ~0x10u);", "PUSH(now + 4u, pack(nz, id, carry, d->v));"),
    ("BVC sees SO a cycle early", "V_TO(now);\n                taken = d->v;", "V_TO(now + 1u);\n                taken = d->v;"),
    ("PHP sees SO a cycle early", "V_TO(now);\n        PUSH", "V_TO(now + 1u);\n        PUSH"),
    ("SO lost against the end of ADC", "d->v = (uint8_t)((value) | (d->so_at == now - 1u));", "d->v = (uint8_t)(value);"),
    ("no dummy read at the uncorrected address", "DUMMY((base & 0xFF00u) | (ea & 0xFFu), c);", ";"),
    ("dummy read at the corrected address", "DUMMY((base & 0xFF00u) | (ea & 0xFFu), c);", "DUMMY(ea, c);"),
    ("indexed stores a cycle short", "if (what >= O_ASL || ((ea ^ base) & 0xFF00u)) {", "if ((ea ^ base) & 0xFF00u) {"),
    ("no first write of INC", "WRITE(ea, c + 1u, m);\n", ""),
    ("JMP () without the page error", "(ea & 0xFF00u) | ((ea + 1u) & 0xFFu)", "(ea + 1u) & 0xFFFFu"),
    ("(zp,X) leaves the zero page", "b = (b + x) & 0xFFu;\n        ea", "b = b + x;\n        ea"),
    ("JSR reads the high byte first", "pc = b | READ(pc, now + 5u) << 8;", "pc = b | READ(pc, now + 2u) << 8;"),
    ("decimal ADC: N after the correction", "| (sum & 0x80u) << 8;", "| ((sum > 0x9Fu ? sum + 0x60u : sum) & 0x80u) << 8;"),
    ("decimal SBC: no borrow into the high digit", "lo = ((lo - 6) & 15) - 16;", "lo = (lo - 6) & 15;"),
    ("ARR: V from the wrong bits", "v = (a >> 6 ^ a >> 5) & 1u;", "v = (a >> 7 ^ a >> 6) & 1u;"),
    ("SHA: no high byte from the value", "ea = (ea & 0xFFu) | m << 8;", ";"),
    ("SBX with the carry", "nz = x = (b - m) & 0xFFu;", "nz = x = (b - m - !carry) & 0xFFu;"),
    ("port B short way: PB7 of timer 1 forgotten", " && !(v->acr & ACR_T1_PB7)) {", ") {"),
    ("port B short way: past the next event", "d->due = REACHED(c + 2u + d->ahead, d->firm) ? d->firm : c + 2u + d->ahead;",
     "d->due = c + 2u + d->ahead;"),
    ("record of the lines a cycle off", "(c + d->ring_at) % D1541_RING", "(c + d->ring_at + 1u) % D1541_RING"),
    ("record read past its end", "if (d->ring && REACHED(d->seen, c)) {", "if (d->ring && REACHED(d->seen + 1u, c)) {"),
    ("record: short pulses of ATN missed", "for (int32_t n = (int32_t)(c - d->atn_at); n > 0;) {",
     "at = c;\n    for (int32_t n = 1; n > 0;) {"),
    ("record: one of four cycles forgotten", "mask >>= 8 * (4 - n);", "mask >>= 8 * (5 - n);"),
    ("old interrupts seem to lie ahead", "v->irq_at = t - 8u;", ";"),
]


def run(fault, source, folder, number):
    name, old, new = fault
    if source.count(old) != 1:
        return name, f"the text to change occurs {source.count(old)} times"
    here = os.path.join(folder, str(number))
    os.mkdir(here)
    with open(os.path.join(here, "drive1541.c"), "w", encoding="utf-8") as f:
        f.write(source.replace(old, new))
    found = []
    for test, limit in (("unit", []), ("lockstep", ["20"])):
        # The faulty copy comes before the library in the search path.
        program = os.path.join(here, test)
        subprocess.run(["cc", "-O1", "-w", "-std=c11", f"-I{here}", f"-I{LIB}", "-isystem", CHIPS, "-iquote", HERE,
                        "-o", program, os.path.join(HERE, f"{test}.c"), os.path.join(here, "drive1541.c")],
                       check=True)
        try:
            bad = subprocess.run([program, *limit], capture_output=True, timeout=60).returncode != 0
        except subprocess.TimeoutExpired:
            bad = True
        if bad:
            found.append(test)
    return name, found


def main():
    with open(os.path.join(LIB, "drive1541.c"), encoding="utf-8") as f:
        source = f.read()
    faults = [f for f in FAULTS if len(sys.argv) < 2 or sys.argv[1] in f[0]]
    missed = 0
    with tempfile.TemporaryDirectory() as folder, ThreadPoolExecutor(4) as pool:
        jobs = [pool.submit(run, f, source, folder, i) for i, f in enumerate(faults)]
        for job in jobs:
            name, found = job.result()
            good = isinstance(found, list) and found
            missed += not good
            text = "found by " + " and ".join(found) if good else f"NOT FOUND {found or ''}"
            print(f"{name:50} {text}", flush=True)
    print(f"faults: {len(faults)} put in, {len(faults) - missed} found")
    return missed != 0


if __name__ == "__main__":
    sys.exit(main())
