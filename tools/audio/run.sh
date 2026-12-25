#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
# Runs the #9 audio simulations and draws their plots into out/.
# Needs ngspice (apt install ngspice) and Python 3 with numpy and matplotlib.
set -e
cd "$(dirname "$0")"
mkdir -p out
NGSPICE=${NGSPICE:-ngspice}
rm -f out/*.log out/*.txt out/*.png    # never show the results of an older run
pids=
for f in load level power; do
    "$NGSPICE" -b "$f.cir" > "out/$f.log" 2>&1 &
    pids="$pids $!"
done
failed=0
for p in $pids; do
    wait "$p" || failed=1
done
if [ "$failed" != 0 ]; then
    echo "ngspice failed, see $PWD/out/*.log" >&2
    exit 1
fi
for f in load level power; do
    echo "== $f"
    grep -E '^[a-z0-9_]+ += |THD' "out/$f.log" | sed 's/ *from=.*//; s/, Gridsize.*//'
done
echo "== response"
python3 plot.py out
