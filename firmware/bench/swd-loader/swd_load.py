#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Writes an image into the target of the swd-loader sketch (#343).

    swd_load.py PORT IMAGE.bin [--half NS] [--no-run]

IMAGE.bin is the .bin file that firmware/build.sh leaves in its output
folder. Afterwards the target is restarted, unless --no-run is given.
"""
import argparse
import pathlib
import sys

import serial


def line(port, limit=30):
    """The next line of the sketch."""
    port.timeout = limit
    raw = port.readline()
    if not raw.endswith(b"\n"):
        sys.exit(f"no answer from the sketch within {limit} s")
    return raw.decode("ascii", "replace").strip()


def command(port, text):
    port.write(text.encode() + b"\n")
    answer = line(port)
    if answer != "ok":
        sys.exit(f"{text}: {answer}")


def main():
    args = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    args.add_argument("port")
    args.add_argument("image", type=pathlib.Path)
    args.add_argument("--half", type=int, help="half an SWCLK period in ns")
    args.add_argument("--no-run", action="store_true", help="do not restart the target")
    args = args.parse_args()

    image = args.image.read_bytes()
    with serial.Serial(args.port, 115200, exclusive=True) as port:
        port.reset_input_buffer()
        if args.half:
            command(port, f"half {args.half}")
        port.write(f"write {len(image)}\n".encode())
        while True:
            answer = line(port)
            word = answer.split()
            if word[:1] == ["core0"]:  # after an error
                print(answer)
                continue
            if word[:1] != ["need"]:
                break
            offset, n = int(word[1]), int(word[2])
            port.write(image[offset:offset + n])
        print(answer)
        if not answer.startswith("write ok"):
            sys.exit(1)
        if not args.no_run:
            command(port, "run")
            print("target restarted")


if __name__ == "__main__":
    main()
