#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Writes binary files as C arrays (#306): c_arrays.py <header> name=file..."""

import pathlib
import sys

lines = ["#pragma once", "#include <stdint.h>"]
for arg in sys.argv[2:]:
    name, path = arg.split("=", 1)
    data = pathlib.Path(path).read_bytes()
    lines.append(f"static const uint8_t {name}[{len(data)}] = {{")
    lines += ["    " + ", ".join(f"0x{b:02x}" for b in data[i:i + 16]) + "," for i in range(0, len(data), 16)]
    lines.append("};")
pathlib.Path(sys.argv[1]).write_text("\n".join(lines) + "\n")
