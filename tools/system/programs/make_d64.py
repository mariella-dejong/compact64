#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Makes a .d64 disk image with one program (#306): make_d64.py <prg> <d64> [<name> [<id>]]

The program is called TEST and the disk ID is C6, unless they are given.

Sectors of the file lie 10 apart, as a 1541 writes them.
"""

import pathlib
import sys


def sectors(track):
    return 21 if track < 18 else 19 if track < 25 else 18 if track < 31 else 17


def offset(track, sector):
    return 256 * (sum(sectors(t) for t in range(1, track)) + sector)


def pad(name, n=16):
    return name.encode("ascii") + b"\xa0" * (n - len(name))


name = sys.argv[3] if len(sys.argv) > 3 else "TEST"
disk_id = sys.argv[4].encode("ascii") if len(sys.argv) > 4 else b"C6"
prg = pathlib.Path(sys.argv[1]).read_bytes()
image = bytearray(174848)
parts = [prg[i:i + 254] for i in range(0, len(prg), 254)]
places = [(17, (10 * i) % 21) for i in range(len(parts))]
assert len(set(places)) == len(parts)
for i, part in enumerate(parts):
    link = bytes(places[i + 1]) if i + 1 < len(parts) else bytes((0, len(part) + 1))
    at = offset(*places[i])
    image[at:at + 2 + len(part)] = link + part
bam = offset(18, 0)
image[bam:bam + 4] = bytes((18, 1, 0x41, 0))
for t in range(1, 36):
    free = (1 << sectors(t)) - 1
    for track, sector in places + [(18, 0), (18, 1)]:
        if track == t:
            free &= ~(1 << sector)
    image[bam + 4 * t:bam + 4 * t + 4] = bytes((bin(free).count("1"),)) + free.to_bytes(3, "little")
image[bam + 0x90:bam + 0xAB] = pad("SYSTEM TEST") + b"\xa0\xa0" + disk_id + b"\xa02A" + b"\xa0" * 4
entry = offset(18, 1)
image[entry:entry + 2] = bytes((0, 0xFF))
image[entry + 2:entry + 5] = bytes((0x82, *places[0]))
image[entry + 5:entry + 21] = pad(name)
image[entry + 30:entry + 32] = len(parts).to_bytes(2, "little")
pathlib.Path(sys.argv[2]).write_bytes(image)
