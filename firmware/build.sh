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
# <sketch> is u1401, u1401-board, exerciser, cia1, cia2, cia1-usbhost, swd-loader, drive-speed,
# clocksynth, keymap, ice40-loader, sdcard, romstore, supervisor,
# supervisor-drive (the supervisor with the virtual drive, #99), datasette,
# usbdisk, usbdisk-adafruit or instrument.
# u1401 is U1401's bench build (#159), u1401-board its board build (#258),
# which embeds the ROM images named by U1401_BASIC, U1401_KERNAL and
# U1401_CHAR (u1401/rom_image.py; a stub or our own character set for those not set).
# instrument is the bench instrument of #254 (frequency counter, logic sampler,
# ADC recorder), for a WeAct board (BOARD=weact), at 300 MHz by default.
# cia1 and cia2 build the CIA controller firmware (firmware/cia) for U1501
# or U1601 (#182). cia1-usbhost builds CIA 1 with the USB host for the
# keyboard (#228); it has no USB serial, so its upload needs the board in
# its bootloader (the `bootsel` command, bench/README.md). clocksynth
# builds the example of the Compact64Clock library, which programs the clock
# synthesizer (#156). keymap builds the example of the USB keyboard mapping
# library Compact64Keys (#12).
# sdcard builds the example of the Compact64Sd library, the supervisor's SD
# card (#96); datasette the example of Compact64Tape, the virtual Datasette
# (#101); usbdisk the example of Compact64SdUsb, the card as a USB drive,
# with Arduino-Pico's own USB stack, and usbdisk-adafruit the same with the
# Adafruit TinyUSB stack.
# romstore builds the example of the Compact64RomStore library, the ROM images
# in U1401's EEPROM (#52).
# supervisor and ice40-loader (the bench sketch that loads U301's
# configuration into an iCE40, #86) embed u301.bin, which u301_image.py
# takes from U301_BIN or builds with the OSS CAD Suite (OSS_CAD_SUITE), see
# README.md. supervisor also embeds the C64-side launcher (#97), from
# LAUNCHER_H or built with cc65 (CC65), see launcher/README.md.
#
# swd-loader is the bench sketch that writes another board's flash over SWD
# (#343); it embeds swd-flash, built with the core's own compiler.
#
# BOARD selects the target board:
#   rp2354b  (default) an RP2354B board, as U1401 itself: the generic RP2350
#            target with the 48-GPIO RP2350B and the 2 MB of stacked flash
#   weact    the WeAct Studio RP2350B core board
#
# FREQ sets the clock in MHz. The Arduino core offers overclocks up to 300.
# The defaults: 300 for the controllers' board builds and the CIA sketches,
# which cannot work with less (#386), 150 for U1401's bench build (the
# RP2350's rating), and 250 for the exerciser (300 for the U301 mode's timing) and of
# supervisor-drive (default 250: the emulated 1541 needs it).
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
# U1401 and the CIA controllers get a build ID (#358, build_id.py, README.md).
#
# Set ARDUINO_CLI to use an arduino-cli that is not on PATH. The sketches are
# built with arduino-pico 6.3.2 (README.md).

set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
cli=${ARDUINO_CLI:-arduino-cli}

# The Arm compiler that the core brings along, for swd-flash; SWD_GCC
# overrides it.
swd_gcc() {
    if [ -n "${SWD_GCC:-}" ]; then
        echo "$SWD_GCC"
        return
    fi
    local dir
    dir=$("$cli" compile --fqbn "$fqbn" --show-properties=expanded "$sketch" |
        sed -n 's/^runtime\.tools\.pqt-gcc\.path=//p')
    echo "$dir/bin/arm-none-eabi-gcc"
}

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
    u1401-board|cia1|cia2|cia1-usbhost)
        FREQ=${FREQ:-300}
        ;;
esac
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
        # and U1401_CHAR (u1401/rom_image.py; defaults for those not set), and
        # D0 to D7 and COLORD0 to COLORD3 inputs until the rails are up.
        sketch=$here/u1401
        fqbn=$board,freq=$FREQ
        flags="-DU1401_BOARD=1"
        rom=1
        ;;
    exerciser)
        # 250 MHz gives the exerciser 4 ns steps. FREQ=300 gives 3.3 ns, for
        # the U301 mode's timing (bench/README.md).
        sketch=$here/bench/exerciser
        default_freq=250
        fqbn=$board,freq=${FREQ:-250}
        # The CIA mode's cia_cpu.c runs m6502.h, which the host tests in
        # tools/cia also use.
        flags="-I$here/../tools/cia/third_party/chips"
        ;;
    cia1|cia2)
        # CIA controllers (#182): one sketch, the controller set by CIA_UNIT.
        sketch=$here/cia
        fqbn=$board,freq=$FREQ
        unit=${1#cia}
        ;;
    supervisor)
        # The supervisor U1301 (#46, #48), with u301.bin (#86) and the
        # launcher (#97) embedded.
        sketch=$here/supervisor
        fqbn=$board,freq=${FREQ:-150}
        launcher=1
        swd=1
        u301=1
        ;;
    supervisor-drive)
        # The supervisor with the virtual drive on the serial bus (#99).
        # 250 MHz for the emulated 1541 on core 1 (#408).
        sketch=$here/supervisor
        default_freq=250
        fqbn=$board,freq=${FREQ:-250}
        launcher=1
        swd=1
        flags="-DSV_DRIVE=1"
        u301=1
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
    cia1-usbhost)
        # CIA 1 with TinyUSB's host stack on its USB port, for the keyboard
        # (#228); its console is a UART (cia/usb_host.h).
        sketch=$here/cia
        fqbn=$board,freq=$FREQ,usbstack=tinyusb_host
        unit=1
        flags="-DCIA_USB_HOST=1"
        # TinyUSB's panics must not stop the controller (cia/usb_host.cpp).
        ldflags="-Wl,--wrap=panic -Wl,--wrap=__assert_func"
        ;;
    ice40-loader)
        # Bench loader for U301's iCE40 (#86), with u301.bin embedded.
        sketch=$here/bench/ice40-loader
        fqbn=$board,freq=${FREQ:-150}
        u301=1
        ;;
    swd-loader)
        # Bench sketch of the SWD host (#343), with swd-flash embedded.
        sketch=$here/bench/swd-loader
        fqbn=$board,freq=${FREQ:-150}
        swd=1
        ;;
    drive-speed)
        # Bench sketch: the emulated 1541 in real time (#408), with the ROM of
        # its host test, built with ca65 and ld65 (CC65 or PATH).
        sketch=$here/bench/drive-speed
        fqbn=$board,freq=${FREQ:-150}
        driverom=1
        ;;
    sdcard)
        # Example of the SD card library (#96).
        sketch=$here/libraries/Compact64Sd/examples/sdcard
        fqbn=$board,freq=${FREQ:-150}
        ;;
    romstore)
        # Example of the ROM image store in the EEPROM (#52).
        sketch=$here/libraries/Compact64RomStore/examples/romstore
        fqbn=$board,freq=${FREQ:-150}
        ;;
    keymap)
        # The example of Compact64Keys (#12): keyboard reports over serial.
        sketch=$here/libraries/Compact64Keys/examples/keymap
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
    *)
        echo "usage: [BOARD=rp2354b|weact] $0 u1401|u1401-board|exerciser|cia1|cia2|cia1-usbhost|clocksynth|keymap|ice40-loader|swd-loader|drive-speed|sdcard|romstore|supervisor|supervisor-drive|datasette|usbdisk|usbdisk-adafruit|instrument [port]" >&2
        exit 2
        ;;
esac

out=$here/build/${BOARD:-rp2354b}/$1
if [ "$1" = u1401 ] && [ "${LINK:-1}" != 1 ]; then
    out=$out-nolink
elif [ "$1" = u1401 ] && [ "${LOAD:-1}" != 1 ]; then
    out=$out-noload
fi
default_freq=${default_freq:-150}
if [ "${FREQ:-$default_freq}" != "$default_freq" ]; then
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
    rom=$out/rom/u1401_rom_image.h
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
# drive_rom.h (the emulated 1541's test ROM as a C array, #408), too.
if [ -n "${driverom:-}" ]; then
    make -C "$here/../tools/drive1541/test" build/rom.bin
    mkdir -p "$out/drive-rom"
    python3 - "$here/../tools/drive1541/test/build/rom.bin" > "$out/drive-rom/drive_rom.h" <<'EOF'
import sys
data = open(sys.argv[1], "rb").read()
print("static uint8_t drive_rom[%d] = {" % len(data))
for i in range(0, len(data), 16):
    print("    " + ", ".join("0x%02X" % b for b in data[i:i + 16]) + ",")
print("};")
EOF
    flags="$flags -I$out/drive-rom"
fi
# swd_flash.h (the program that writes the other chip's flash, #343) goes into
# the output folder too.
if [ -n "${swd:-}" ]; then
    python3 "$here/swd-flash/build.py" "$(swd_gcc)" "$out/swd-flash"
    flags="$flags -I$out/swd-flash"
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
if [ -n "${ldflags:-}" ]; then
    extra+=(--build-property "compiler.c.elf.extra_flags=$ldflags")
fi
# c64build_id.h (#358) goes into the output folder too: the build ID that a
# controller reports over the link, and in the supervisor the controllers'
# IDs to compare with. After the last change of $flags, $fqbn and $out.
build_id=()
case $1 in
    u1401|u1401-board|cia1|cia2|cia1-usbhost)
        core=$("$cli" compile --fqbn "$fqbn" --show-properties=expanded "$sketch" | sed -n 's/^version=//p')
        build_id=("$out/build-id" "$(basename "$sketch")" --option "core $core" --option "$fqbn"
                  --option "MHz ${FREQ:-150}" --option "ldflags ${ldflags:-}" --objects "$out/build")
        for f in $flags; do
            case $f in
                -I*) ;;  # a folder's path; what is in it follows
                *) build_id+=(--option="$f") ;;
            esac
        done
        if [ -n "${rom:-}" ]; then
            build_id+=(--file "$rom")
        fi
        python3 "$here/build_id.py" "${build_id[@]}"
        flags="$flags -I$out/build-id"
        ;;
    supervisor|supervisor-drive)
        python3 "$here/build_id.py" "$out/build-id" supervisor
        flags="$flags -I$out/build-id"
        ;;
esac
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
    --library "$here/libraries/Compact64Swd" \
    --library "$here/libraries/Compact64Load" \
    --library "$here/libraries/Compact64Ice40" \
    --library "$here/libraries/Compact64Sd" \
    --library "$here/libraries/Compact64RomStore" \
    --library "$here/libraries/Compact64Keys" \
    --library "$here/libraries/Compact64Tape" \
    --library "$here/libraries/Compact64SdUsb" \
    --library "$here/libraries/Compact64Drive" \
    --output-dir "$out" "$sketch"

if [ ${#build_id[@]} != 0 ]; then
    python3 "$here/build_id.py" "${build_id[@]}" --check
fi

# The supervisor writes only images that say which controller (#343), board
# and clock (#386) they are for (libraries/Compact64Link/src/c64fwtag.h).
case $1 in
    u1401|u1401-board|cia1|cia2|cia1-usbhost)
        target=board
        if [ "$1" = u1401 ] || { [ -n "${unit:-}" ] && [ "${BOARD:-rp2354b}" = weact ]; }; then
            target=bench
        fi
        tag="compact64-firmware:${1%-*}:[0-9]*\.[0-9]*;$target,${FREQ:-150}000000L\?;"
        if ! grep -aq "$tag" "$out/$(basename "$sketch").ino.bin"; then
            echo "error: no \"$tag\" in the image" >&2
            exit 1
        fi
        ;;
esac

if [ -n "${2:-}" ]; then
    # arduino-cli does not follow links such as /dev/serial/by-id/...
    port=$(readlink -f "$2")
    "$cli" upload --fqbn "$fqbn" --port "$port" --input-dir "$out" "$sketch"
fi
