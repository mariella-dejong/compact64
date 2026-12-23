#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Compare the output of tb_u301.v with the reference model (#93).

Usage: check.py <testbench output> [first vector]
Line n of the file holds the outputs for vector first + n.
"""

import sys

import ref_u301


def main():
    path = sys.argv[1]
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 0
    names = ref_u301.OUTPUT_ORDER
    errors = 0
    per_output = dict.fromkeys(names, 0)
    n = 0
    with open(path) as f:
        for n, line in enumerate(f):
            got = line.strip()
            v = first + n
            want = ref_u301.u301_line(v)
            if got != want:
                errors += 1
                for name, g, w in zip(names, got, want):
                    if g != w:
                        per_output[name] += 1
                if errors <= 10:
                    print(f"FAIL v={v:06x} got {got} want {want}")
        n += 1
    print(f"{path}: {n} vectors from {first}, {errors} mismatches")
    for name, count in per_output.items():
        if count:
            print(f"  {name}: {count}")
    return 1 if errors or n == 0 else 0


if __name__ == "__main__":
    sys.exit(main())
