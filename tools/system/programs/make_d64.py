#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Makes a .d64 disk image with programs (#306):

make_d64.py <prg> <d64> [<name> [<id> [<prg> <name>]...]]

The program is called TEST and the disk ID is C6, unless they are given. More
programs, each with its name, come after it in the directory.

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
files = [(sys.argv[1], name)] + list(zip(sys.argv[5::2], sys.argv[6::2]))
image = bytearray(174848)
places = []
entry = offset(18, 1)
image[entry:entry + 2] = bytes((0, 0xFF))
assert len(files) <= 8
for path, file_name in files:
    prg = pathlib.Path(path).read_bytes()
    parts = [prg[i:i + 254] for i in range(0, len(prg), 254)]
    own = [(17, (10 * (len(places) + i)) % 21) for i in range(len(parts))]
    places += own
    for i, part in enumerate(parts):
        link = bytes(own[i + 1]) if i + 1 < len(parts) else bytes((0, len(part) + 1))
        at = offset(*own[i])
        image[at:at + 2 + len(part)] = link + part
    image[entry + 2:entry + 5] = bytes((0x82, *own[0]))
    image[entry + 5:entry + 21] = pad(file_name)
    image[entry + 30:entry + 32] = len(parts).to_bytes(2, "little")
    entry += 32
assert len(set(places)) == len(places) <= 21
bam = offset(18, 0)
image[bam:bam + 4] = bytes((18, 1, 0x41, 0))
for t in range(1, 36):
    free = (1 << sectors(t)) - 1
    for track, sector in places + [(18, 0), (18, 1)]:
        if track == t:
            free &= ~(1 << sector)
    image[bam + 4 * t:bam + 4 * t + 4] = bytes((bin(free).count("1"),)) + free.to_bytes(3, "little")
image[bam + 0x90:bam + 0xAB] = pad("SYSTEM TEST") + b"\xa0\xa0" + disk_id + b"\xa02A" + b"\xa0" * 4
pathlib.Path(sys.argv[2]).write_bytes(image)
