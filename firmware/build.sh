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
# <sketch> is u1401, exerciser, cia1, cia2, clocksynth or keymap.
# <sketch> is u1401, exerciser, cia1, cia2, clocksynth or supervisor.
# <sketch> is u1401, exerciser, cia1, cia2, clocksynth, supervisor or
# supervisor-drive (the supervisor with the virtual drive, #99).
# <sketch> is u1401, u1401-board, exerciser, cia1, cia2 or clocksynth.
# u1401 is U1401's bench build (#159), u1401-board its board build (#258),
# which embeds the ROM images named by U1401_BASIC, U1401_KERNAL and
# U1401_CHAR (u1401/rom_image.py; a stub for each one not set).
# <sketch> is u1401, exerciser, cia1, cia2, clocksynth or instrument.
# instrument is the bench instrument of #254 (frequency counter, logic sampler,
# ADC recorder), for a WeAct board (BOARD=weact), at 300 MHz by default.
# cia1 and cia2 build the CIA controller firmware (firmware/cia) for U1501
# or U1601 (#182). clocksynth builds the example of the Compact64Clock
# library, which programs the clock synthesizer (#156).
# <sketch> is u1401, exerciser, cia1, cia2 or ice40-loader. cia1 and cia2
# build the CIA controller firmware (firmware/cia) for U1501 or U1601 (#182).
# ice40-loader is the bench sketch that loads U301's configuration into an
# iCE40 (#86); it embeds u301.bin, which u301_image.py takes from U301_BIN
# or builds with the OSS CAD Suite (OSS_CAD_SUITE), see README.md.
# library, which programs the clock synthesizer (#156). keymap builds the
# example of the USB keyboard mapping library Compact64Keys (#12).
# <sketch> is u1401, exerciser, cia1, cia2 or sdcard. cia1 and cia2 build
# <sketch> is u1401, exerciser, cia1, cia2, sdcard or datasette. cia1 and cia2 build
# the CIA controller firmware (firmware/cia) for U1501 or U1601 (#182).
# sdcard builds the example of the Compact64Sd library, the supervisor's SD
# card (#96); datasette the example of Compact64Tape, the virtual Datasette
# (#101).
# <sketch> is u1401, exerciser, cia1, cia2, sdcard, usbdisk or usbdisk-adafruit.
# cia1 and cia2 build
# the CIA controller firmware (firmware/cia) for U1501 or U1601 (#182).
# sdcard builds the example of the Compact64Sd library, the supervisor's SD
# card (#96); usbdisk the example of Compact64SdUsb, the card as a USB drive,
# with Arduino-Pico's own USB stack, and usbdisk-adafruit the same with the
# Adafruit TinyUSB stack.
# <sketch> is u1401, exerciser, cia1, cia2, clocksynth, supervisor or
# ice40-loader. cia1 and cia2 build the CIA controller firmware
# (firmware/cia) for U1501 or U1601 (#182). clocksynth builds the example of
# the Compact64Clock library, which programs the clock synthesizer (#156).
# supervisor and ice40-loader (the bench sketch that loads U301's
# configuration into an iCE40, #86) embed u301.bin, which u301_image.py
# takes from U301_BIN or builds with the OSS CAD Suite (OSS_CAD_SUITE), see
# README.md.
# <sketch> is u1401, exerciser, cia1, cia2, clocksynth, sdcard or
# supervisor. cia1 and cia2 build the CIA controller firmware (firmware/cia)
# for U1501 or U1601 (#182). clocksynth builds the example of the
# Compact64Clock library, which programs the clock synthesizer (#156).
# sdcard builds the example of the Compact64Sd library, the supervisor's SD
# card (#96). supervisor embeds the C64-side launcher (#97), from
# LAUNCHER_H or built with cc65 (CC65), see launcher/README.md.
# or U1601 (#182). cia1-usbhost builds CIA 1 with the USB host for the
# keyboard (#228); it has no USB serial, so its upload needs the board in
# its bootloader (the `bootsel` command, bench/README.md).
# <sketch> is u1401, exerciser, cia1, cia2, cia1-usbhost, clocksynth, sdcard
# or supervisor. cia1 and cia2 build the CIA controller firmware (firmware/cia)
# for U1501 or U1601 (#182). cia1-usbhost builds CIA 1 with the USB host for
# the keyboard (#228); it has no USB serial, so its upload needs the board in
# its bootloader (the `bootsel` command, bench/README.md). clocksynth
# builds the example of the Compact64Clock library, which programs the
# clock synthesizer (#156).
# sdcard builds the example of the Compact64Sd library, the supervisor's SD
# card (#96). supervisor embeds the C64-side launcher (#97), from
# LAUNCHER_H or built with cc65 (CC65), see launcher/README.md.
#
# BOARD selects the target board:
#   rp2354b  (default) an RP2354B board, as U1401 itself: the generic RP2350
#            target with the 48-GPIO RP2350B and the 2 MB of stacked flash
#   weact    the WeAct Studio RP2350B core board
#
# FREQ sets the clock of U1401 and the CIA controllers in MHz (default 150,
# the RP2350's rating; the Arduino core offers overclocks up to 300).
#
# LINK=0 builds u1401, cia1 or cia2 without the supervisor's I2C link
# (#229), for comparisons.
# LOAD=0 builds u1401 with the link but without the direct RAM load
# (Compact64Load, #97).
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
            flags="-DU1401_LINK=0 -DU1401_LOAD=0"
        elif [ "${LOAD:-1}" != 1 ]; then
            flags="-DU1401_LOAD=0"  # the link without the direct RAM load (#97)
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
        # The supervisor U1301 (#46, #48), with u301.bin (#86) and the
        # launcher (#97) embedded.
        sketch=$here/supervisor
        fqbn=$board,freq=${FREQ:-150}
        u301=1
        launcher=1
        ;;
    supervisor-drive)
        # The supervisor with the virtual drive on the serial bus (#99).
        sketch=$here/supervisor
        fqbn=$board,freq=${FREQ:-150}
        flags="-DSV_DRIVE=1"
        u301=1
        launcher=1
        ;;
    instrument)
        # Bench instrument (#254): 300 MHz for the sampler's 300 MS/s.
        sketch=$here/bench/instrument
        fqbn=$board,freq=${FREQ:-300}
        ;;
    clocksynth)
        # Example of the clock synthesizer library (#156), for the supervisor.
        sketch=$here/libraries/Compact64Clock/examples/clocksynth
        fqbn=$board,freq=${FREQ:-150}
        ;;
    ice40-loader)
        # Bench loader for U301's iCE40 (#86), with u301.bin embedded.
        sketch=$here/bench/ice40-loader
        fqbn=$board,freq=${FREQ:-150}
        u301=1
        ;;
    keymap)
        # The example of Compact64Keys (#12): keyboard reports over serial.
        sketch=$here/libraries/Compact64Keys/examples/keymap
        fqbn=$board,freq=${FREQ:-150}
        ;;
    sdcard)
        # Example of the SD card library (#96).
        sketch=$here/libraries/Compact64Sd/examples/sdcard
        fqbn=$board,freq=${FREQ:-150}
        ;;
    datasette)
        # Example of the virtual Datasette library (#101).
        sketch=$here/libraries/Compact64Tape/examples/datasette
        fqbn=$board,freq=${FREQ:-150}
        ;;
    usbdisk)
        # Example of the SD card as a USB drive (#96).
        sketch=$here/libraries/Compact64SdUsb/examples/usbdisk
        fqbn=$board,freq=${FREQ:-150}
        ;;
    usbdisk-adafruit)
        sketch=$here/libraries/Compact64SdUsb/examples/usbdisk
        fqbn=$board,freq=${FREQ:-150},usbstack=tinyusb
        ;;
    cia1-usbhost)
        # CIA 1 with TinyUSB's host stack on its USB port, for the keyboard
        # (#228); its console is a UART (cia/usb_host.h).
        sketch=$here/cia
        fqbn=$board,freq=${FREQ:-150},usbstack=tinyusb_host
        unit=1
        flags="-DCIA_USB_HOST=1"
        ;;
    supervisor)
        # The supervisor U1301 (#46, #48), with the launcher embedded (#97).
        sketch=$here/supervisor
        fqbn=$board,freq=${FREQ:-150}
        launcher=1
        ;;
    clocksynth)
        # Example of the clock synthesizer library (#156), for the supervisor.
        sketch=$here/libraries/Compact64Clock/examples/clocksynth
        fqbn=$board,freq=${FREQ:-150}
        ;;
    sdcard)
        # Example of the SD card library (#96).
        sketch=$here/libraries/Compact64Sd/examples/sdcard
        fqbn=$board,freq=${FREQ:-150}
        ;;
    *)
        echo "usage: [BOARD=rp2354b|weact] $0 u1401|exerciser|cia1|cia2|clocksynth|ice40-loader|keymap|sdcard|datasette|usbdisk|usbdisk-adafruit|supervisor|supervisor-drive|cia1-usbhost|u1401-board|instrument [port]" >&2
        exit 2
        ;;
esac

out=$here/build/${BOARD:-rp2354b}/$1
if [ "$1" = u1401 ] && [ "${LINK:-1}" != 1 ]; then
    out=$out-nolink
elif [ "$1" = u1401 ] && [ "${LOAD:-1}" != 1 ]; then
    out=$out-noload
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
# u301_image.h (u301.bin as a C array) goes into the output folder, not into
# the repository.
if [ -n "${u301:-}" ]; then
    python3 "$here/u301_image.py" "$out/u301"
    flags="$flags -I$out/u301"
fi
# launcher.h (the C64-side launcher as a C array, #97) goes into the output
# folder, not into the repository: from LAUNCHER_H (the launcher.h of the
# pipeline's launcher artifact) or built with ca65 and ld65 (CC65 or PATH).
if [ -n "${launcher:-}" ]; then
    mkdir -p "$out/launcher"
    if [ -n "${LAUNCHER_H:-}" ]; then
        cp "$LAUNCHER_H" "$out/launcher/launcher.h"
    else
        python3 "$here/launcher/build.py" "$out/launcher"
    fi
    flags="$flags -I$out/launcher"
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
    --library "$here/libraries/Compact64Ice40" \
    --library "$here/libraries/Compact64Keys" \
    --library "$here/libraries/Compact64Sd" \
    --library "$here/libraries/Compact64Tape" \
    --library "$here/libraries/Compact64SdUsb" \
    --library "$here/libraries/Compact64Link" \
    --library "$here/libraries/Compact64Link" \
    --library "$here/libraries/Compact64Load" \
    --output-dir "$out" "$sketch"

if [ -n "${2:-}" ]; then
    # arduino-cli does not follow links such as /dev/serial/by-id/...
    port=$(readlink -f "$2")
    "$cli" upload --fqbn "$fqbn" --port "$port" --input-dir "$out" "$sketch"
fi
