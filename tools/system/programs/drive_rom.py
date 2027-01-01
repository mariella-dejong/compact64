#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Gives our own ROM for the emulated 1541 the checksums that the supervisor
looks for (#408, firmware/supervisor/drive_rom.h): drive_rom.py <rom> <out>

In each half some bytes that are not used ($FF) are changed.
"""

import pathlib
import sys

rom = bytearray(pathlib.Path(sys.argv[1]).read_bytes())
assert len(rom) == 0x4000
for half, want in ((0, 0xC0), (0x2000, 0xE0)):
    free = rom.rindex(b"\xff" * 4, half, half + 0x1FF0)
    rom[free:free + 2] = b"\0\0"
    missing = (want - sum(rom[half:half + 0x2000])) % 255
    rom[free] = missing
    assert sum(rom[half:half + 0x2000]) % 255 == want
pathlib.Path(sys.argv[2]).write_bytes(rom)
