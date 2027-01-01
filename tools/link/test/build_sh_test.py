#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Host test of the clock and the image tag in firmware/build.sh (#386).

It runs build.sh in a copy of the firmware's sources, with a stand-in for
arduino-cli that compiles nothing: it notes its arguments and writes an
"image" with only a tag in it.
"""

import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

FIRMWARE = pathlib.Path(__file__).resolve().parents[3] / "firmware"
CLI = """#!/usr/bin/env python3
import os, pathlib, sys
a = sys.argv[1:]
if "--show-properties=expanded" in a:
    print("version=6.3.2")
    sys.exit()
out = pathlib.Path(a[a.index("--output-dir") + 1])
out.mkdir(parents=True, exist_ok=True)
(out / (pathlib.Path(a[-1]).name + ".ino.bin")).write_bytes(b"xx" + os.environ["TAG"].encode() + b"\\0")
pathlib.Path(os.environ["ARGS"]).write_text(f"{a[a.index('--fqbn') + 1]}\\n{out}\\n")
"""
checks = failures = 0


def check(ok, text):
    global checks, failures
    checks += 1
    if not ok:
        failures += 1
        print(f"  FAIL {text}")


def main():
    with tempfile.TemporaryDirectory() as tmp:
        root, cli, args = pathlib.Path(tmp, "firmware"), pathlib.Path(tmp, "cli"), pathlib.Path(tmp, "args")
        root.mkdir()
        for part in ("cia", "u1401", "libraries", "bringup-rom"):
            shutil.copytree(FIRMWARE / part, root / part, ignore=shutil.ignore_patterns("build", "__pycache__"))
        for file in ("build.sh", "build_id.py"):
            shutil.copy(FIRMWARE / file, root)
        cli.write_text(CLI)
        cli.chmod(0o755)
        keep = {k: v for k, v in os.environ.items()
                if k not in ("BOARD", "FREQ", "DEFS", "VREG", "LINK", "LOAD", "CLEAN", "TRACE_PINS")
                and not k.startswith("U1401_")}

        def build(sketch, tag, **env):
            args.unlink(missing_ok=True)
            r = subprocess.run(["bash", str(root / "build.sh"), sketch], capture_output=True, text=True,
                               env={**keep, "ARDUINO_CLI": str(cli), "ARGS": str(args), "TAG": tag, **env})
            fqbn, out = args.read_text().split() if args.exists() else ("", "")
            freq = re.search(r"freq=(\d+)", fqbn)
            return r.returncode, freq and int(freq[1]), str(pathlib.Path(out).relative_to(root)) if out else r.stderr

        def tag(unit, target, mhz):
            return f"compact64-firmware:{unit}:0.9;{target},{mhz}000000L;"

        # sketch, BOARD, FREQ or None, and what must come out: unit, target, clock, folder
        for sketch, board, freq, unit, target, mhz, folder in (
                ("cia1", "rp2354b", None, "cia1", "board", 300, "cia1-300mhz"),
                ("cia2", "rp2354b", None, "cia2", "board", 300, "cia2-300mhz"),
                ("cia1-usbhost", "rp2354b", None, "cia1", "board", 300, "cia1-usbhost-300mhz"),
                ("cia1-usbhost", "weact", None, "cia1", "bench", 300, "cia1-usbhost-300mhz"),
                ("cia1", "weact", "300", "cia1", "bench", 300, "cia1-300mhz"),
                ("cia2", "rp2354b", "150", "cia2", "board", 150, "cia2"),
                ("u1401", "rp2354b", None, "u1401", "bench", 150, "u1401"),
                ("u1401-board", "rp2354b", None, "u1401", "board", 300, "u1401-board-300mhz"),
                ("u1401-board", "weact", "300", "u1401", "board", 300, "u1401-board-300mhz")):
            env = {"BOARD": board, **({"FREQ": freq} if freq else {})}
            name = f"{sketch} {board} {freq}"
            good = tag(unit, target, mhz)
            r = build(sketch, good, **env)
            check(r == (0, mhz, f"build/{board}/{folder}"), f"{name}: {r}")
            # An image that says anything else is an error.
            for wrong in (tag(unit, "bench" if target == "board" else "board", mhz), tag(unit, target, 200),
                          tag("cia3", target, mhz), good.split(";")[0] + ";"):
                check(build(sketch, wrong, **env)[0] != 0, f"{name}: accepts {wrong}")
    print(f"build.sh: {checks} checks, {failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
