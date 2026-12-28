#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Test of firmware/u1401/rom_image.py (#258).

    test_rom_image.py <rom_image.py> <scratch folder>
"""

import hashlib
import os
import pathlib
import re
import shutil
import subprocess
import sys
import zlib

checks = 0
failures = 0


def check(cond, what):
    global checks, failures
    checks += 1
    if not cond:
        failures += 1
        print(f"FAIL {what}")


def run(script, out, env):
    e = {k: v for k, v in os.environ.items() if not k.startswith("U1401_")}
    e.update(env)
    return subprocess.run([sys.executable, "-I", str(script), str(out)], env=e,
                          capture_output=True, text=True)


def image_of(header):
    text = header.read_text()
    body = text[text.index("{") + 1:text.rindex("}")]
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9a-f]{2})", body)), text


def check_default_charset(char, folder):
    """The order of the screen codes, and that text can be told apart."""
    sys.path.insert(0, str(folder.parent / "bringup-rom"))
    import font
    sets = [[char[b + 8 * c:b + 8 * c + 8] for c in range(256)] for b in (0, 2048)]
    ascii_ = {ch: bytes(font.glyph_bytes(rows)) for ch, rows in font.GLYPHS.items()}
    for n, s in enumerate(sets):
        check(all(s[c + 128] == bytes(b ^ 0xFF for b in s[c]) for c in range(128)), f"set {n}: reverse video")
        check(all(s[c] == ascii_[chr(c)] for c in range(0x20, 0x40)), f"set {n}: digits and punctuation")
        check(s[0x20] == s[0x60] == bytes(8), f"set {n}: spaces are blank")
        check(len(set(s[:0x40])) == 0x40, f"set {n}: $00 to $3F all differ")
        check([c for c in range(128) if s[c] == bytes(8)] == [0x20, 0x60], f"set {n}: nothing else is blank")
    upper = [ascii_[chr(ord("A") + i)] for i in range(26)]
    check(sets[0][1:27] == upper, "first set: upper case at $01")
    check(sets[1][0x41:0x5B] == upper, "second set: upper case at $41")
    check(len(set(sets[1][1:27] + upper)) == 52, "second set: 52 different letters")
    # Codes that touch: lines and blocks fill the cell up to its edges.
    s = sets[0]
    check(s[0x40][3:5] == b"\xff\xff" and all(b & 0x18 == 0x18 for b in s[0x5D]), "lines reach both edges")
    left, right, top, bottom = 0x80, 0x01, 0, 7
    for code, edges in {0x5B: "lrtb", 0x6B: "rtb", 0x73: "ltb", 0x71: "lrt", 0x72: "lrb", 0x70: "rb",
                        0x6E: "lb", 0x6D: "rt", 0x7D: "lt", 0x55: "rb", 0x49: "lb", 0x4A: "rt",
                        0x4B: "lt"}.items():
        g = s[code]
        got = "".join(e for e, hit in (("l", g[3] & left and g[4] & left), ("r", g[3] & right and g[4] & right),
                                       ("t", g[top] == 0x18), ("b", g[bottom] == 0x18)) if hit)
        check(got == edges, f"line character ${code:02X} joins {edges}, got {got}")
    for code, quarter in {0x7E: (0, 0), 0x7C: (1, 0), 0x7B: (0, 1), 0x6C: (1, 1)}.items():
        want = bytes((0x0F if quarter[0] else 0xF0) if (y >= 4) == bool(quarter[1]) else 0 for y in range(8))
        check(s[code] == want, f"block ${code:02X}")


def main():
    script = pathlib.Path(sys.argv[1]).resolve()
    scratch = pathlib.Path(sys.argv[2])
    shutil.rmtree(scratch, ignore_errors=True)
    scratch.mkdir(parents=True)

    # Stubs only.
    r = run(script, scratch / "stub", {})
    check(r.returncode == 0, f"stubs: exit 0 ({r.stderr.strip()})")
    image, text = image_of(scratch / "stub" / "u1401_rom_image.h")
    check(len(image) == 0x5000, "stubs: 20 KB")
    check(image[:0x2000] == bytes(0x2000), "stub BASIC: zeros")
    kernal = image[0x2000:0x4000]
    check(kernal[0x1FFC:0x1FFE] == bytes([0x00, 0xE0]), "stub KERNAL: reset at $E000")
    check(kernal[0x1FFA:0x1FFC] == bytes([0x0B, 0xE0]) and kernal[0x1FFE:] == bytes([0x0B, 0xE0]),
          "stub KERNAL: NMI and IRQ at $E00B")
    check(kernal[0x0B] == 0x40, "stub KERNAL: RTI at $E00B")
    check(kernal[:11] == bytes([0x78, 0xD8, 0xA2, 0xFF, 0x9A, 0xEE, 0x20, 0xD0, 0x4C, 0x05, 0xE0]),
          "stub KERNAL: code")
    char = image[0x4000:]
    check_default_charset(char, script.parent)
    check("char=default" in text, "default character ROM: named in the origin")
    digest = hashlib.sha256(image).hexdigest()
    check(f'U1401_ROM_SHA256 "{digest}"' in text, "SHA-256 of the array")
    check(f'U1401_ROM_ID "{digest[:16]}"' in text, "ID")
    check("U1401_ROM_STUB_MASK 3u" in text, "stub mask 3")

    # Files, made up here (no ROM content).
    basic = bytes((i * 7) & 0xFF for i in range(0x2000))
    kern = bytearray((i * 13) & 0xFF for i in range(0x2000))
    kern[0x1FFC:0x1FFE] = bytes([0x00, 0xE0])
    chars = bytes((i * 3) & 0xFF for i in range(0x1000))
    files = {"U1401_BASIC": ("basic test.bin", basic), "U1401_KERNAL": ("kernal\"x.bin", bytes(kern)),
             "U1401_CHAR": ("char.bin", chars)}
    env = {}
    for var, (name, data) in files.items():
        (scratch / name).write_bytes(data)
        env[var] = str(scratch / name)
    r = run(script, scratch / "files", env)
    check(r.returncode == 0 and "warning" not in r.stderr, f"files: exit 0 ({r.stderr.strip()})")
    image, text = image_of(scratch / "files" / "u1401_rom_image.h")
    check(image == basic + bytes(kern) + chars, "files: layout BASIC, KERNAL, character ROM")
    check("U1401_ROM_STUB_MASK 0u" in text, "files: stub mask 0")
    crcs = ", ".join(f"0x{zlib.crc32(d):08x}u" for d in (basic, bytes(kern), chars))
    check(f"#define U1401_ROM_CRC32 {crcs}\n" in text, "files: CRC-32 of each part")
    check('kernal=kernal_x.bin' in text and 'basic=basic_test.bin' in text, "file names made plain")

    # KERNAL only, as with the bring-up ROM.
    r = run(script, scratch / "kernal", {"U1401_KERNAL": env["U1401_KERNAL"]})
    image, text = image_of(scratch / "kernal" / "u1401_rom_image.h")
    check(r.returncode == 0 and image[0x2000:0x4000] == bytes(kern), "KERNAL only")
    check("U1401_ROM_STUB_MASK 1u" in text, "KERNAL only: stub mask 1")

    # Wrong sizes and missing files fail.
    (scratch / "short.bin").write_bytes(bytes(100))
    for var in files:
        r = run(script, scratch / "bad", {var: str(scratch / "short.bin")})
        check(r.returncode != 0 and "100 bytes" in r.stderr, f"{var}: wrong size fails")
    r = run(script, scratch / "bad", {"U1401_CHAR": str(scratch / "missing.bin")})
    check(r.returncode != 0 and "cannot read" in r.stderr, "missing file fails")
    check(not (scratch / "bad").exists(), "no header after a failure")

    # A KERNAL whose reset vector points into RAM gets a warning.
    kern[0x1FFC:0x1FFE] = bytes([0x00, 0x08])
    (scratch / "ram.bin").write_bytes(bytes(kern))
    r = run(script, scratch / "warn", {"U1401_KERNAL": str(scratch / "ram.bin")})
    check(r.returncode == 0 and "reset vector at $0800" in r.stderr, "reset vector warning")

    # Unchanged output is not rewritten (arduino-cli's cache).
    h = scratch / "stub" / "u1401_rom_image.h"
    before = h.stat().st_mtime_ns
    os.utime(h, ns=(before - 10**9, before - 10**9))
    before = h.stat().st_mtime_ns
    run(script, scratch / "stub", {})
    check(h.stat().st_mtime_ns == before, "unchanged header kept")

    print(f"rom_image: {checks} checks, {failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
