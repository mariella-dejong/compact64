#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Rewrite the module header that icebox_vlog writes into the non-ANSI
form, so that Icarus Verilog accepts the wire and reg lines that declare
the ports again. Reads stdin, writes stdout."""

import re
import sys

text = sys.stdin.read()
m = re.search(r"module (\w+) \((.*?)\);", text, re.S)
ports = [p.strip().split() for p in m.group(2).split(",")]
header = "module %s (%s);\n" % (m.group(1), ", ".join(p[-1] for p in ports))
header += "".join("%s %s;\n" % (p[0], p[-1]) for p in ports)
sys.stdout.write(text[:m.start()] + header + text[m.end():])
