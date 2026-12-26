#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Builds U301's configuration file for the iCE40HX1K-VQ100 (#93, #219) with
# Yosys, nextpnr-ice40, icepack and icetime from the OSS CAD Suite. Set
# OSS_CAD_SUITE to its directory if the tools are not on the PATH.
#
# Writes u301.bin (the file the supervisor loads over SPI, #86) and
# timing.txt (the pin-to-pin timing, see timing.py) and glitches.txt (the
# glitches this routing can make, see glitches.py) to OUT, by default next
# to this script. STAGES sets the length of the ~CASRAM delay chain, SEED
# the nextpnr seed, WORK keeps the intermediate files. Takes about ten seconds.

set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/.." && pwd)
if [[ -n "${OSS_CAD_SUITE:-}" ]]; then
    PATH="$OSS_CAD_SUITE/bin:$PATH"
fi
stages=${STAGES:-15}
seed=${SEED:-1}
out=${OUT:-$here}
if [[ -n "${WORK:-}" ]]; then
    work=$WORK
    mkdir -p "$work"
else
    work=$(mktemp -d)
    trap 'rm -rf "$work"' EXIT
fi
mkdir -p "$out"

yosys -q -l "$work/yosys.log" -p "read_verilog $src/u301.v $here/casram_delay_ice40.v; \
    chparam -set STAGES $stages casram_delay; \
    synth_ice40 -top u301 -json $work/u301.json"

nextpnr-ice40 -q --hx1k --package vq100 --pcf "$here/u301.pcf" \
    --json "$work/u301.json" --asc "$work/u301.asc" --seed "$seed" \
    --write "$work/routed.json" --report "$work/report.json" \
    --log "$work/nextpnr.log"

icepack "$work/u301.asc" "$out/u301.bin"

{
    python3 "$here/timing.py" "$work/u301.asc" "$here/u301.pcf" \
        "$work/routed.json" "$stages" "$seed"
    echo
    echo "Utilisation (nextpnr):"
    sed -n 's/^Info:[[:space:]]*\(ICESTORM_LC\|SB_IO\|SB_GB\):[[:space:]]*/  \1: /p' \
        "$work/nextpnr.log" | head -3
    echo
    echo "Built with: $(yosys -V | cut -d' ' -f1-2), $(nextpnr-ice40 --version 2>&1 | head -1 | sed 's/.*(Version \(.*\))/\1/')"
} > "$out/timing.txt"
cat "$out/timing.txt"

PYTHONDONTWRITEBYTECODE=1 python3 "$here/glitches.py" "$work/u301.asc" "$here/u301.pcf" > "$out/glitches.txt"
