#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""The character ROM for programs/os.s (#306): os_font.py <bringup-char.bin> <output>

The bring-up ROM's own character set, which has ASCII codes, with its letters
also at the C64's screen codes ($00 to $1F), and the characters from $80 on in
reverse. Characters $20 to $7F stay as they are.
"""

import pathlib
import sys

font = bytearray(pathlib.Path(sys.argv[1]).read_bytes())
font[0x000:0x100] = font[0x200:0x300]
font[0x400:0x800] = bytes(b ^ 0xFF for b in font[0x000:0x400])
pathlib.Path(sys.argv[2]).write_bytes(font)
