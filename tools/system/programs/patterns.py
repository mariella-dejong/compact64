#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Writes ROM images of pseudorandom bytes in which every address differs
from its neighbours (#306): basic.bin and roml.bin, 8 KB each.

    patterns.py <output folder>
"""

import hashlib
import pathlib
import sys

out = pathlib.Path(sys.argv[1])
for name in ("basic", "roml", "romh"):
    data = b"".join(hashlib.sha256(f"{name} {i}".encode()).digest() for i in range(256))
    (out / f"{name}.bin").write_bytes(data)
