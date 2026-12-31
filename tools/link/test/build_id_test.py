#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Host test of the controllers' build ID (firmware/build_id.py, #358).

It changes files in a copy of the firmware's sources and compares the IDs.
That arduino-cli then compiles the changed files is not tested here.
"""

import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

FIRMWARE = pathlib.Path(__file__).resolve().parents[3] / "firmware"
OPTIONS = ["--option", "MHz 300", "--option=-DCIA_UNIT=1"]
checks = failures = 0


def check(ok, text):
    global checks, failures
    checks += 1
    if not ok:
        failures += 1
        print(f"  FAIL {text}")


def copy(to):
    ignore = shutil.ignore_patterns("build", "__pycache__")
    for part in ("cia", "u1401", "libraries"):
        shutil.copytree(FIRMWARE / part, to / part, ignore=ignore)
    shutil.copy(FIRMWARE / "build_id.py", to)
    return to


def run(root, unit, *options, check_only=False):
    return subprocess.run([sys.executable, "-B", str(root / "build_id.py"), str(root / "out" / unit), unit, *options,
                           *(["--check"] if check_only else [])], capture_output=True, text=True)


def ids(root, unit, *options):
    r = run(root, unit, *options)
    if r.returncode:
        sys.exit(r.stderr)
    text = (root / "out" / unit / "c64build_id.h").read_text()
    return dict(re.findall(r"#define (\w+) 0x([0-9a-f]{8})u", text))


def main():
    with tempfile.TemporaryDirectory() as tmp:
        a, b = copy(pathlib.Path(tmp, "a")), copy(pathlib.Path(tmp, "b", "deeper"))
        cia, u1401, supervisor = ids(a, "cia", *OPTIONS), ids(a, "u1401"), ids(a, "supervisor")
        check(cia == ids(b, "cia", *OPTIONS) and u1401 == ids(b, "u1401"), "another folder, another ID")
        check(supervisor == {"C64BUILD_U1401_SOURCES": u1401["C64BUILD_SOURCES"],
                             "C64BUILD_CIA_SOURCES": cia["C64BUILD_SOURCES"]}, "the supervisor's IDs are others")

        other = ids(a, "cia", "--option", "MHz 150", "--option=-DCIA_UNIT=1")
        check(other["C64BUILD_SOURCES"] == cia["C64BUILD_SOURCES"], "an option changed the sources' ID")
        check(other["C64BUILD_OPTIONS"] != cia["C64BUILD_OPTIONS"], "an option did not change the options' ID")
        rom = a / "rom.h"
        rom.write_text("1")
        first = ids(a, "u1401", "--file", str(rom))
        rom.write_text("2")
        check(first["C64BUILD_OPTIONS"] != ids(a, "u1401", "--file", str(rom))["C64BUILD_OPTIONS"], "another ROM image")

        # file, and whether it is part of the CIA controllers' and of U1401's firmware
        lib = "libraries/"
        for name, in_cia, in_u1401 in (
                ("cia/cia.ino", True, False), ("cia/usb_keys.c", True, False), ("u1401/bus.c", False, True),
                (lib + "Compact64Cia/src/cia_bus.c", True, False), (lib + "Compact64Keys/src/c64keys.h", True, False),
                (lib + "Compact64Link/src/c64link.c", True, True), (lib + "Compact64Load/src/c64load.c", False, True),
                (lib + "Compact64Sd/src/c64img.c", False, False), (lib + "Compact64Keys/README.md", False, False),
                ("u1401/rom_image.py", False, False)):
            path = b / name
            before, stat = path.read_bytes(), path.stat()
            path.write_bytes(before + b"\n")
            os.utime(path, ns=(stat.st_atime_ns, stat.st_mtime_ns))  # the time says nothing
            now = ids(b, "supervisor")
            check((now["C64BUILD_CIA_SOURCES"] != cia["C64BUILD_SOURCES"]) == in_cia, f"{name}: CIA")
            check((now["C64BUILD_U1401_SOURCES"] != u1401["C64BUILD_SOURCES"]) == in_u1401, f"{name}: U1401")
            path.write_bytes(before)
        check(ids(b, "supervisor") == supervisor, "all changes undone")
        (b / "cia/new.c").write_text("")
        check(ids(b, "supervisor")["C64BUILD_CIA_SOURCES"] != cia["C64BUILD_SOURCES"], "a new file")
        (b / "cia/new.c").unlink()

        # With a new ID, and only then, our objects go; the core's stay.
        objects = [a / "o" / d / "x.o" for d in ("sketch", "libraries/Compact64Cia", "libraries/TinyUSB", "core")]
        for o in objects:
            o.parent.mkdir(parents=True)
            o.write_text("")
        args = [*OPTIONS, "--objects", str(a / "o")]
        ids(a, "cia", *args)  # new: the last one had other options
        check([o.exists() for o in objects] == [False, False, True, True], "objects of ours deleted, others kept")
        objects[0].parent.mkdir()
        objects[0].write_text("")
        header = a / "out/cia/c64build_id.h"
        time = header.stat().st_mtime_ns
        ids(a, "cia", *args)
        check(objects[0].exists() and header.stat().st_mtime_ns == time, "the same ID changes nothing")

        # A change during the build.
        check(run(a, "cia", *args, check_only=True).returncode == 0, "--check without a change")
        with (a / "cia/cia.ino").open("a") as f:
            f.write("\n")
        check(run(a, "cia", *args, check_only=True).returncode != 0 and not header.exists(), "--check after a change")
    print(f"build ID: {checks} checks, {failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
