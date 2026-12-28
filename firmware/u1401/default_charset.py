#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""The default character ROM of U1401 (#52): used when the user has no
character ROM image, so that the C64 starts with readable text.

    firmware/u1401/default_charset.py [image file]

prints both character sets, or writes the 4 KB image.

The order is that of the C64's screen codes, as the KERNAL, BASIC and
programs expect it: 128 characters and the same in reverse video, first the
set with upper case and graphics, then the set with lower and upper case.
All shapes are drawn for this project. Upper case, digits and punctuation
are those of the bring-up ROM (../bringup-rom/font.py); lines, corners and
blocks are made by rule below. Nothing is copied from the Commodore
character ROM, so pictures made of these characters look a little
different.
"""

import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / "bringup-rom"))
import font  # noqa: E402

LOWER = {
    "a": [".....", ".....", ".###.", "....#", ".####", "#...#", ".####"],
    "b": ["#....", "#....", "####.", "#...#", "#...#", "#...#", "####."],
    "c": [".....", ".....", ".####", "#....", "#....", "#....", ".####"],
    "d": ["....#", "....#", ".####", "#...#", "#...#", "#...#", ".####"],
    "e": [".....", ".....", ".###.", "#...#", "#####", "#....", ".####"],
    "f": ["..##.", ".#...", "####.", ".#...", ".#...", ".#...", ".#..."],
    # g, j, p, q and y reach into the eighth row (DESCENDERS).
    "g": [".....", ".....", ".####", "#...#", "#...#", ".####", "....#"],
    "h": ["#....", "#....", "####.", "#...#", "#...#", "#...#", "#...#"],
    "i": ["..#..", ".....", ".##..", "..#..", "..#..", "..#..", ".###."],
    "j": ["...#.", ".....", "..##.", "...#.", "...#.", "...#.", "...#."],
    "k": ["#....", "#....", "#..#.", "#.#..", "##...", "#.#..", "#..#."],
    "l": [".##..", "..#..", "..#..", "..#..", "..#..", "..#..", ".###."],
    "m": [".....", ".....", "##.#.", "#.#.#", "#.#.#", "#.#.#", "#.#.#"],
    "n": [".....", ".....", "####.", "#...#", "#...#", "#...#", "#...#"],
    "o": [".....", ".....", ".###.", "#...#", "#...#", "#...#", ".###."],
    "p": [".....", ".....", "####.", "#...#", "#...#", "####.", "#...."],
    "q": [".....", ".....", ".####", "#...#", "#...#", ".####", "....#"],
    "r": [".....", ".....", "#.##.", "##...", "#....", "#....", "#...."],
    "s": [".....", ".....", ".####", "#....", ".###.", "....#", "####."],
    "t": [".#...", ".#...", "####.", ".#...", ".#...", ".#...", "..##."],
    "u": [".....", ".....", "#...#", "#...#", "#...#", "#...#", ".####"],
    "v": [".....", ".....", "#...#", "#...#", "#...#", ".#.#.", "..#.."],
    "w": [".....", ".....", "#...#", "#.#.#", "#.#.#", "#.#.#", ".#.#."],
    "x": [".....", ".....", "#...#", ".#.#.", "..#..", ".#.#.", "#...#"],
    "y": [".....", ".....", "#...#", "#...#", "#...#", ".####", "....#"],
    "z": [".....", ".....", "#####", "...#.", "..#..", ".#...", "#####"],
}
DESCENDERS = {"g": ".###.", "j": ".##..", "p": "#....", "q": "....#", "y": ".###."}

POUND = ["..##.", ".#..#", ".#...", "###..", ".#...", ".#...", "#####"]
UP_ARROW = ["..#..", ".###.", "#.#.#", "..#..", "..#..", "..#..", "..#.."]
LEFT_ARROW = [".....", "..#..", ".#...", "#####", ".#...", "..#..", "....."]


def text(rows, last="....."):
    out = font.glyph_bytes(rows)
    out[7] = sum(0x40 >> i for i, c in enumerate(last) if c == "#")
    return bytes(out)


def plot(f):
    """The pixels (x, y) for which f is true; (0, 0) is at the top left."""
    return bytes(sum(0x80 >> x for x in range(8) if f(x, y)) for y in range(8))


def picture(*rows):
    return bytes(int(r.replace(".", "0").replace("#", "1"), 2) for r in rows)


def box(up=False, down=False, left=False, right=False):
    """Lines two pixels wide from the centre to the edges given."""
    return plot(lambda x, y: (x in (3, 4) and (3 <= y <= 4 or (up and y < 3) or (down and y > 4)))
                or (y in (3, 4) and ((left and x < 3) or (right and x > 4))))


def curve(down, right):
    """A round corner between the centre lines and two edges."""
    base = ["........", "........", "........", ".....###", "....####", "...###..", "...##...", "...##..."]
    rows = [r if right else r[::-1] for r in base]
    return picture(*(rows if down else rows[::-1]))


def rows_of(first, last):
    return plot(lambda x, y: first <= y <= last)


def columns(first, last):
    return plot(lambda x, y: first <= x <= last)


SHADE = plot(lambda x, y: (x // 2 + y // 2) % 2 == 0)

# Screen codes $40 to $7F of the first set.
GRAPHICS = {
    0x40: rows_of(3, 4),
    0x41: picture("...##...", "..####..", ".######.", "########", "########", "...##...", "..####..", "........"),  # spade
    0x42: columns(3, 4),
    0x43: rows_of(3, 4),
    0x44: rows_of(2, 3),
    0x45: rows_of(1, 2),
    0x46: rows_of(5, 6),
    0x47: columns(2, 3),
    0x48: columns(5, 6),
    0x49: curve(down=True, right=False),
    0x4A: curve(down=False, right=True),
    0x4B: curve(down=False, right=False),
    0x4C: plot(lambda x, y: x <= 1 or y >= 6),
    0x4D: plot(lambda x, y: x - y in (0, 1)),
    0x4E: plot(lambda x, y: x + y in (7, 6)),
    0x4F: plot(lambda x, y: x <= 1 or y <= 1),
    0x50: plot(lambda x, y: x >= 6 or y <= 1),
    0x51: picture("........", "..####..", ".######.", ".######.", ".######.", ".######.", "..####..", "........"),
    0x52: rows_of(5, 6),
    0x53: picture(".##..##.", "########", "########", "########", ".######.", "..####..", "...##...", "........"),  # heart
    0x54: columns(1, 2),
    0x55: curve(down=True, right=True),
    0x56: plot(lambda x, y: x == y or x + y == 7 or x - y == 1 or x + y == 6),
    0x57: picture("........", "..####..", ".##..##.", ".#....#.", ".#....#.", ".##..##.", "..####..", "........"),
    0x58: picture("...##...", "..####..", "...##...", ".##..##.", "########", ".######.", "...##...", "..####.."),  # club
    0x59: columns(5, 6),
    0x5A: plot(lambda x, y: abs(2 * x - 7) + abs(2 * y - 6) <= 7),  # diamond
    0x5B: box(up=True, down=True, left=True, right=True),
    0x5C: plot(lambda x, y: x < 4 and (x // 2 + y // 2) % 2 == 0),
    0x5D: columns(3, 4),
    0x5E: picture("........", "........", ".######.", "..#..#..", "..#..#..", "..#..#..", ".##..##.", "........"),  # pi
    0x5F: plot(lambda x, y: x >= y),
    0x60: bytes(8),
    0x61: columns(0, 3),
    0x62: rows_of(4, 7),
    0x63: rows_of(0, 0),
    0x64: rows_of(7, 7),
    0x65: columns(0, 0),
    0x66: SHADE,
    0x67: columns(7, 7),
    0x68: plot(lambda x, y: y >= 4 and (x // 2 + y // 2) % 2 == 0),
    0x69: plot(lambda x, y: x + y <= 7),
    0x6A: columns(6, 7),
    0x6B: box(up=True, down=True, right=True),
    0x6C: plot(lambda x, y: x >= 4 and y >= 4),
    0x6D: box(up=True, right=True),
    0x6E: box(down=True, left=True),
    0x6F: rows_of(6, 7),
    0x70: box(down=True, right=True),
    0x71: box(up=True, left=True, right=True),
    0x72: box(down=True, left=True, right=True),
    0x73: box(up=True, down=True, left=True),
    0x74: columns(0, 1),
    0x75: columns(0, 2),
    0x76: columns(5, 7),
    0x77: rows_of(0, 1),
    0x78: rows_of(0, 2),
    0x79: rows_of(5, 7),
    0x7A: plot(lambda x, y: x >= 6 or y >= 6),
    0x7B: plot(lambda x, y: x < 4 and y >= 4),
    0x7C: plot(lambda x, y: x >= 4 and y < 4),
    0x7D: box(up=True, left=True),
    0x7E: plot(lambda x, y: x < 4 and y < 4),
    0x7F: plot(lambda x, y: (x < 4) == (y < 4)),
}

# What the second set has in place of graphics, apart from upper case.
SECOND = {
    0x5E: SHADE,
    0x5F: plot(lambda x, y: (x - y) % 4 < 2),
    0x69: plot(lambda x, y: (x + y) % 4 < 2),
    0x7A: picture(".......#", "......##", ".....##.", "#...##..", "##.##...", ".###....", "..#.....", "........"),  # check mark
}


def half(second):
    codes = {}
    # $00 to $3F: @, letters, [ pound ] arrows, then ASCII $20 to $3F.
    for code in range(0x20):
        ch = chr(0x40 + code)
        if ch in font.GLYPHS:
            codes[code] = text(font.GLYPHS[ch])
    codes[0x1C], codes[0x1E], codes[0x1F] = text(POUND), text(UP_ARROW), text(LEFT_ARROW)
    for code in range(0x20, 0x40):
        codes[code] = text(font.GLYPHS[chr(code)])
    codes.update(GRAPHICS)
    if second:
        codes.update(SECOND)
        for i in range(26):
            codes[0x41 + i] = codes[1 + i]
            low = chr(ord("a") + i)
            codes[1 + i] = text(LOWER[low], DESCENDERS.get(low, "....."))
    normal = b"".join(codes[code] for code in range(128))
    return normal + bytes(b ^ 0xFF for b in normal)


def charset():
    """The 4 KB character ROM image."""
    return half(False) + half(True)


def show(image):
    for base, name in ((0, "upper case and graphics"), (2048, "lower and upper case")):
        print(name)
        for line in range(0, 128, 16):
            for y in range(8):
                row = (image[base + (line + c) * 8 + y] for c in range(16))
                print(" ".join(f"{b:08b}".replace("0", ".").replace("1", "#") for b in row))
            print()


if __name__ == "__main__":
    if len(sys.argv) == 2:
        pathlib.Path(sys.argv[1]).write_bytes(charset())
    elif len(sys.argv) == 1:
        show(charset())
    else:
        sys.exit("usage: default_charset.py [image file]")
