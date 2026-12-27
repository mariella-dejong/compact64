#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Compare the compiler warnings of a build with its committed baseline.

    firmware/warnings/check.py <sketch> <build log>            check
    firmware/warnings/check.py <sketch> <build log> --update   write the baseline

arduino-cli does not fail on warnings, so the pipeline runs this on the log
of every build (`CLEAN=1 firmware/build.sh <sketch>`, because a cached core
does not show its warnings again). A sketch has no warnings, unless
firmware/warnings/<sketch>.txt lists them: one line per place, with the
number of times it is reported, the file, line and column, and the flag.
Only cia1-usbhost has such a list: the core's Adafruit TinyUSB library
warns in its own code.

Any difference fails, in both directions. A filter by path would not do:
GCC reports a warning from a macro or an inline function of the library at
the place in the library, also when our code caused it with its arguments.
Here such a warning is a new line or a higher count. So is one from a new
file of ours that includes the library without cia/tinyusb.h. A new version
of the core changes the list too: look at the difference, then run this
with --update.
"""

import argparse
import collections
import posixpath
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
WARNING = re.compile(r"^(?P<where>.*?):? ?\bwarning: (?P<text>.*)$")
PLACE = re.compile(r"^(?P<file>.+?):(?P<line>\d+)(?::(?P<col>\d+))?$")
FLAG = re.compile(r" (\[-W[^\]]+\])$")
CORE = re.compile(r"^.*/packages/rp2040/hardware/rp2040/[^/]+/")
SKETCH = re.compile(r"^.*/firmware/")


def key(line):
    """The warning in this line of the log as 'place [flag]', or None."""
    m = WARNING.match(line.rstrip())
    if not m:
        return None
    text = m["text"]
    place = PLACE.match(m["where"])
    if not place:  # from the linker or another tool: the whole text counts
        return f"{m['where']}: {text}".strip(": ")
    path = place["file"]
    if CORE.match(path):
        path = "core/" + CORE.sub("", path)
    else:
        path = SKETCH.sub("firmware/", path)
    where = ":".join(p for p in (posixpath.normpath(path), place["line"], place["col"]) if p)
    flag = FLAG.search(text)
    return f"{where} {flag[1] if flag else text}"


def warnings(lines):
    return collections.Counter(k for k in map(key, lines) if k)


def read_baseline(path):
    want = collections.Counter()
    if path.exists():
        for line in path.read_text().splitlines():
            if line.strip() and not line.startswith("#"):
                count, k = line.split(None, 1)
                want[k] += int(count)
    return want


def write_baseline(path, got, sketch):
    if not got:
        path.unlink(missing_ok=True)
        return
    path.write_text(
        f"# Compiler warnings of {sketch} that are not ours to fix, see check.py.\n"
        "# Count, place and flag; core/ is the arduino-pico core's folder.\n"
        + "".join(f"{got[k]:3} {k}\n" for k in sorted(got)))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("sketch")
    ap.add_argument("log", type=Path)
    ap.add_argument("--update", action="store_true", help="write the baseline instead of checking")
    ap.add_argument("--dir", type=Path, default=HERE, help="folder of the baselines")
    args = ap.parse_args()
    path = args.dir / f"{args.sketch}.txt"
    got = warnings(args.log.read_text(errors="replace").splitlines())
    if args.update:
        write_baseline(path, got, args.sketch)
        return 0
    want = read_baseline(path)
    bad = sorted(k for k in got.keys() | want.keys() if got[k] != want[k])
    for k in bad:
        print(f"{args.sketch}: {k}: {got[k]} warnings, expected {want[k]}", file=sys.stderr)
    if bad:
        print(f"{args.sketch}: the compiler warnings differ from the baseline (firmware/warnings/check.py)",
              file=sys.stderr)
        return 1
    print(f"{args.sketch}: {sum(got.values())} compiler warnings, as expected")
    return 0


if __name__ == "__main__":
    sys.exit(main())
