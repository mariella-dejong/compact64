#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Runs the U301 tests (#93): the reference model's own check, the
# exhaustive simulation of u301.v against it, the ~CASRAM timing structure,
# the heartbeat test, a Yosys synthesis check, the iCE40 build, and the same
# exhaustive simulation of the committed ice40/u301.bin, read back into
# Verilog. Exits with an error if anything fails.
#
# Needs Icarus Verilog (iverilog, vvp), Yosys, nextpnr-ice40, the IceStorm
# tools and Python 3, for example from
# the OSS CAD Suite. Set OSS_CAD_SUITE to its directory if they are not on
# the PATH. Takes about two minutes. Runs from any directory.
#
# With STRICT_BUILD=1 (as in the pipeline, firmware/azure-pipelines.yml) a
# build that differs from the committed ice40/u301.bin or ice40/timing.txt
# is an error; otherwise it is a warning, because other tool versions may
# place the design differently.

set -euo pipefail
export PYTHONDONTWRITEBYTECODE=1

here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/.." && pwd)
if [[ -n "${OSS_CAD_SUITE:-}" ]]; then
    PATH="$OSS_CAD_SUITE/bin:$PATH"
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

iv() { iverilog -g2001 -Wall -Wno-timescale "$@"; }

echo "== reference model against appendix A"
python3 -I "$here/ref_u301.py"

# The full sweep in four parts of 2^19 vectors, to keep the files small.
sweep() {  # sweep <vvp file> <label>
    local first
    for first in 0 524288 1048576 1572864; do
        vvp -n "$1" +FIRST=$first +LAST=$((first + 524288)) \
            +OUT="$work/out.txt" $([[ $first -eq 0 ]] || echo +NO_OFF) |
            grep -v '\$finish'
        (cd "$here" && python3 check.py "$work/out.txt" $first) |
            sed "s|$work/out.txt|$2|"
    done
}

rtl=("$src/u301.v" "$src/casram_delay.v")

echo "== u301.v, all 2^21 input combinations"
iv -o "$work/tb.vvp" "${rtl[@]}" "$here/tb_u301.v"
sweep "$work/tb.vvp" "u301.v"

echo "== ~CASRAM timing structure, with a 25 ns delay model"
iv -o "$work/casram.vvp" "$src/u301.v" "$here/delay_model.v" "$here/tb_casram.v"
vvp -n "$work/casram.vvp" | grep -v '\$finish'

echo "== heartbeat"
iv -o "$work/hb.vvp" "${rtl[@]}" "$here/tb_heartbeat.v"
vvp -n "$work/hb.vvp" | grep -v '\$finish'

echo "== Yosys synthesis to generic gates (a syntax and sanity check)"
yosys -q -l "$work/yosys.log" -p "read_verilog ${rtl[*]}; \
    hierarchy -check -top u301; proc; synth -top u301; \
    check -assert; tee -o $work/stat.txt stat" 2>&1
grep -E '^ +[0-9]+ +(cells|\$_)' "$work/stat.txt" | awk '!seen[$0]++'

echo "== iCE40 build (ice40/build.sh)"
OUT="$work/build" "$src/ice40/build.sh" > /dev/null
build_differs=0
for f in u301.bin timing.txt; do
    if cmp -s "$work/build/$f" "$src/ice40/$f"; then
        echo "the build reproduces ice40/$f"
    else
        build_differs=1
        echo "the build differs from ice40/$f (sources changed, or other" \
             "tool versions; see ice40/timing.txt)"
        [[ $f == timing.txt ]] && diff -u "$src/ice40/$f" "$work/build/$f" || true
    fi
done
if [[ $build_differs -eq 1 ]]; then
    if [[ ${STRICT_BUILD:-0} == 1 ]]; then
        echo "ERROR: rebuild with ice40/build.sh and commit u301.bin and" \
             "timing.txt" >&2
        exit 1
    fi
    echo "WARNING: the committed configuration file does not match the sources"
fi
grep 'At the board' "$work/build/timing.txt"

echo "== ice40/u301.bin read back (iceunpack, icebox_vlog), all 2^21 input combinations"
iceunpack "$src/ice40/u301.bin" "$work/u301.asc"
icebox_vlog -p "$src/ice40/u301.pcf" -d vq100 -n u301 -s "$work/u301.asc" |
    python3 "$here/nonansi.py" > "$work/u301_bin.v"
iv -o "$work/tbb.vvp" "$work/u301_bin.v" "$here/tb_u301.v"
sweep "$work/tbb.vvp" "u301.bin"
