#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Builds the program that writes a controller's flash from its RAM (#343).

    build.py GCC OUTPUT_FOLDER

GCC is arm-none-eabi-gcc (Arduino-Pico's pqt-gcc has one). Writes
swd_flash.h, a C array for the supervisor, and swd_flash.elf.
"""
import pathlib
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
LIB = HERE.parent / "libraries/Compact64Swd/src"


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    gcc, out = sys.argv[1], pathlib.Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    elf, binary = out / "swd_flash.elf", out / "swd_flash.bin"
    subprocess.run(
        [gcc, "-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=soft", "-Os", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
         "-ffreestanding", "-fno-builtin", "-nostdlib", "-Wl,--build-id=none,--no-warn-rwx-segments", f"-T{HERE / 'target/flash.ld'}",
         f"-I{HERE / 'target'}", f"-I{HERE}", f"-I{LIB}", "-o", elf, HERE / "target/start.c", HERE / "flash.c",
         "-lgcc"], check=True)
    objcopy = gcc[:-3] + "objcopy"
    subprocess.run([objcopy, "-O", "binary", "--set-section-flags", ".image=alloc,load,contents", elf, binary],
                   check=True)
    data = binary.read_bytes()
    data += bytes(-len(data) % 4)
    words = [int.from_bytes(data[i:i + 4], "little") for i in range(0, len(data), 4)]
    lines = [", ".join(f"0x{w:08x}" for w in words[i:i + 8]) for i in range(0, len(words), 8)]
    (out / "swd_flash.h").write_text(
        "// Made by firmware/swd-flash/build.py; do not edit.\n#include <stdint.h>\n"
        f"#define SWD_FLASH_WORDS {len(words)}u\n"
        "static const uint32_t swd_flash_program[SWD_FLASH_WORDS] = {\n    " + ",\n    ".join(lines) + "};\n")
    print(f"swd_flash.h: {len(data)} bytes")


if __name__ == "__main__":
    main()
