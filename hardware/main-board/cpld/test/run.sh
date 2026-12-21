#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Runs the U301 tests (#93) without ISE: the reference model's own check,
# the exhaustive simulation of u301.v against it, the ~CASRAM timing
# structure, the heartbeat test, and a
# Yosys synthesis pass whose netlist goes through the same sweep. Exits
# with an error if anything fails.
#
# Needs Icarus Verilog (iverilog, vvp), Yosys and Python 3, for example from
# the OSS CAD Suite. Set OSS_CAD_SUITE to its directory if they are not on
# the PATH. Takes about two minutes. Run from anywhere.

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

echo "== Yosys synthesis (a syntax and sanity check, not a fit)"
yosys -q -l "$work/yosys.log" -p "read_verilog ${rtl[*]}; \
    hierarchy -check -top u301; proc; tribuf; synth -top u301; \
    check -assert; tee -o $work/stat.txt stat; \
    write_verilog -noattr $work/u301_yosys.v" 2>&1 |
    { grep -v 'limited support for tri-state' || true; }
grep -E '^ +[0-9]+ +(cells|\$_)' "$work/stat.txt" | awk '!seen[$0]++'

echo "== Yosys netlist, all 2^21 input combinations"
iv -o "$work/tbs.vvp" "$work/u301_yosys.v" "$(yosys-config --datdir)/simcells.v" \
    "$here/tb_u301.v"
sweep "$work/tbs.vvp" "Yosys netlist"
