#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Builds, and optionally uploads, one of the firmware sketches with arduino-cli
# and the arduino-pico core.
#
#   firmware/build.sh <sketch>          compile
#   firmware/build.sh <sketch> <port>   compile and upload, for example
#                                       /dev/ttyACM0
#
# <sketch> is u1401, u1401-board, exerciser, cia1, cia2, cia1-usbhost,
# clocksynth, supervisor or supervisor-drive (the supervisor with the
# virtual drive, #99).
# u1401 is U1401's bench build (#159), u1401-board its board build (#258),
# which embeds the ROM images named by U1401_BASIC, U1401_KERNAL and
# U1401_CHAR (u1401/rom_image.py; a stub for each one not set).
# cia1 and cia2 build the CIA controller firmware (firmware/cia) for U1501
# or U1601 (#182). cia1-usbhost builds CIA 1 with the USB host for the
# keyboard (#228); it has no USB serial, so its upload needs the board in
# its bootloader (the `bootsel` command, bench/README.md). clocksynth builds
# the example of the Compact64Clock library, which programs the clock
# synthesizer (#156).
#
# BOARD selects the target board:
#   rp2354b  (default) an RP2354B board, as U1401 itself: the generic RP2350
#            target with the 48-GPIO RP2350B and the 2 MB of stacked flash
#   weact    the WeAct Studio RP2350B core board
#
# FREQ sets the clock of U1401 and the CIA controllers in MHz (default 150,
# the RP2350's rating; the Arduino core offers overclocks up to 300).
#
# LINK=0 builds u1401, u1401-board, cia1 or cia2 without the supervisor's
# I2C link (#229), for comparisons.
#
# TRACE_PINS=1 builds U1401 with the trace pins (BUS_TRACE_PINS in
# u1401/bus.h): GPIO44 and GPIO45 show where the bus loop is.
#
# CLEAN=1 rebuilds from scratch (arduino-cli --clean): arduino-cli keeps a copy
# of the sketch in a build cache, where a deleted source file would still be
# compiled. The pipeline (azure-pipelines.yml) always sets it.
#
# Set ARDUINO_CLI to use an arduino-cli that is not on PATH. The sketches are
# built with arduino-pico 6.3.2 (README.md).

set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
cli=${ARDUINO_CLI:-arduino-cli}

case ${BOARD:-rp2354b} in
    rp2354b)
        board=rp2040:rp2040:generic_rp2350:variantchip=RP2350B,flash=2097152_0
        ;;
    weact)
        board=rp2040:rp2040:weact_rp2350b:flash=16777216_0
        ;;
    *)
        echo "unknown BOARD '${BOARD}': use rp2354b or weact" >&2
        exit 2
        ;;
esac

flags=
case ${1:-} in
    u1401)
        # U1401 runs at the RP2350's rated 150 MHz (README, Timing).
        sketch=$here/u1401
        fqbn=$board,freq=${FREQ:-150}
        if [ "${LINK:-1}" != 1 ]; then
            flags="-DU1401_LINK=0"
        fi
        ;;
    u1401-board)
        # The board build (#258): ROM images from U1401_BASIC, U1401_KERNAL
        # and U1401_CHAR (u1401/rom_image.py; stubs for those not set), and
        # D0 to D7 and COLORD0 to COLORD3 inputs until the rails are up.
        sketch=$here/u1401
        fqbn=$board,freq=${FREQ:-150}
        flags="-DU1401_BOARD=1"
        rom=1
        if [ "${LINK:-1}" != 1 ]; then
            flags="$flags -DU1401_LINK=0"
        fi
        ;;
    exerciser)
        # 250 MHz gives the exerciser 4 ns steps.
        sketch=$here/bench/exerciser
        fqbn=$board,freq=250
        # The CIA mode's cia_cpu.c runs m6502.h, which the host tests in
        # tools/cia also use.
        flags="-I$here/../tools/cia/third_party/chips"
        ;;
    cia1|cia2)
        # CIA controllers (#182): one sketch, the controller set by CIA_UNIT.
        sketch=$here/cia
        fqbn=$board,freq=${FREQ:-150}
        unit=${1#cia}
        ;;
    supervisor)
        # The supervisor U1301 (#46, #48).
        sketch=$here/supervisor
        fqbn=$board,freq=${FREQ:-150}
        ;;
    supervisor-drive)
        # The supervisor with the virtual drive on the serial bus (#99).
        sketch=$here/supervisor
        fqbn=$board,freq=${FREQ:-150}
        flags="-DSV_DRIVE=1"
        ;;
    clocksynth)
        # Example of the clock synthesizer library (#156), for the supervisor.
        sketch=$here/libraries/Compact64Clock/examples/clocksynth
        fqbn=$board,freq=${FREQ:-150}
        ;;
    cia1-usbhost)
        # CIA 1 with TinyUSB's host stack on its USB port, for the keyboard
        # (#228); its console is a UART (cia/usb_host.h).
        sketch=$here/cia
        fqbn=$board,freq=${FREQ:-150},usbstack=tinyusb_host
        unit=1
        flags="-DCIA_USB_HOST=1"
        ;;
    *)
        echo "usage: [BOARD=rp2354b|weact] $0 u1401|u1401-board|exerciser|cia1|cia2|cia1-usbhost|clocksynth|supervisor|supervisor-drive [port]" >&2
        exit 2
        ;;
esac

out=$here/build/${BOARD:-rp2354b}/$1
if [[ "$1" = u1401* ]] && [ "${LINK:-1}" != 1 ]; then
    out=$out-nolink
fi
if [ "$1" != exerciser ] && [ "${FREQ:-150}" != 150 ]; then
    out=$out-${FREQ}mhz
fi
extra=()
if [ -n "${unit:-}" ]; then
    flags="$flags -DCIA_UNIT=$unit"
    # The supervisor's I2C link (#229), served by the port pin watcher's
    # hooks; LINK=0 builds the controller without it, for comparisons.
    if [ "${LINK:-1}" = 1 ]; then
        flags="$flags -DCIA_LINK=1 -DCIA_WATCH_HOOK=1"
    else
        out=$out-nolink
        if [ "$1" = cia1-usbhost ]; then
            flags="$flags -DCIA_WATCH_HOOK=1"
        fi
    fi
fi
# u1401_rom_image.h (the board build's ROM images as a C array) goes into
# the output folder, not into the repository.
if [ -n "${rom:-}" ]; then
    python3 "$here/u1401/rom_image.py" "$out/rom"
    flags="$flags -I$out/rom"
fi
# Bench margin tests only: FREQ above the board menu's 300 MHz, and VREG
# (a VREG_VOLTAGE_x_yy name, at most 1_30) for the core voltage.
if [ "$1" != exerciser ] && [ "${FREQ:-150}" -gt 300 ]; then
    fqbn=${fqbn%,freq=*},freq=300
    extra+=(--build-property "build.f_cpu=${FREQ}000000L")
fi
# Tuning builds: DEFS adds -D options, e.g. DEFS="CIA_BUS_SEGS=1 CIA_BUS_LATE=1".
if [ -n "${DEFS:-}" ]; then
    out=$out-tune
    for d in $DEFS; do
        flags="$flags -D$d"
    done
fi
if [ -n "${VREG:-}" ]; then
    out=$out-vreg$VREG
    flags="$flags -DC64BUS_VREG=VREG_VOLTAGE_$VREG"
fi
if [ "${CLEAN:-0}" = 1 ]; then
    extra+=(--clean)
fi
if [ "${TRACE_PINS:-0}" = 1 ]; then
    out=$out-trace
    flags="$flags -DBUS_TRACE_PINS=1"
fi
if [ -n "$flags" ]; then
    extra+=(--build-property "compiler.c.extra_flags=$flags"
            --build-property "compiler.cpp.extra_flags=$flags")
fi
# Each output folder has its own build folder and core cache: by default
# arduino-cli shares them between builds of a sketch and keys the core by
# board and menu options only, so a build.f_cpu override (FREQ above 300)
# would reuse a core built for another clock.
ARDUINO_BUILD_CACHE_PATH="$out/cache" \
"$cli" compile --fqbn "$fqbn" --warnings all ${extra[@]+"${extra[@]}"} \
    --build-path "$out/build" \
    --library "$here/libraries/Compact64Bus" \
    --library "$here/libraries/Compact64Cia" \
    --library "$here/libraries/Compact64Clock" \
    --library "$here/libraries/Compact64Link" \
    --output-dir "$out" "$sketch"

if [ -n "${2:-}" ]; then
    # arduino-cli does not follow links such as /dev/serial/by-id/...
    port=$(readlink -f "$2")
    "$cli" upload --fqbn "$fqbn" --port "$port" --input-dir "$out" "$sketch"
fi
