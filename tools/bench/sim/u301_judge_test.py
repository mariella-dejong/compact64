#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Host test of `bench.py u301`'s verdict: a stand-in for the exerciser
answers, and the run must pass or fail for the right reason. Run by
make -C tools/bench/sim; needs no serial port and no pyserial."""

import contextlib
import io
import os
import sys
import types

sys.dont_write_bytecode = True
sys.modules.setdefault("serial", types.ModuleType("serial"))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import bench  # noqa: E402

BASE = dict(fall_n=10, fall_min=3, fall_max=4, fall_min_ns="10.0", fall_max_ns="13.3", rise_n=10, rise_min=3,
            rise_max=4, rise_min_ns="10.0", rise_max_ns="13.3", early=0, late=0, glitch=0, low=0, high=0, steps=0,
            glitch_len=0, glitch_len_ns="0.0", glitch_end=0, glitch_end_ns="0.0")


def glitch(kind, clocks, end_ns, n=5):
    return {"glitch": n, kind: n, "glitch_len": clocks, "glitch_len_ns": f"{clocks / 0.3:.1f}",
            "glitch_end": round(end_ns * 0.3), "glitch_end_ns": f"{end_ns:.1f}"}


def run(argv, enable=1, head=None, **outputs):
    """bench.py's exit code and text; outputs: {output: fields that differ}."""
    top = {"enable": enable, "enable_changed": 0, "casram_low": 0, "cal": 0, **(head or {})}
    top_text = " ".join(f"{k}={v}" for k, v in top.items())

    class Port:
        def __init__(self, dev):
            self.s = types.SimpleNamespace(timeout=1)

        def command(self, line, until=("end",)):
            if line == "info":
                return ["info firmware=exerciser sys_hz=300000000 mode=u301"]
            if line == "u301 state":
                return [f"u301 state enable={enable} heartbeat=0 outputs=0x0 gpio=0x0"]
            if line.startswith("u301 logic"):
                return [f"u301 logic errors=0 {top_text}", "end"]
            if line.startswith("u301 heartbeat"):
                return ["u301 heartbeat edges=4194304 changes=4 good=3 bad=0 min=1048576 max=1048576", "end"]
            if line.startswith("u301 timing"):
                return [f"u301 timing {top_text}"] + [
                    "u301 tout " + " ".join(f"{k}={v}" for k, v in {"name": o, **BASE, **f}.items())
                    for o, f in outputs.items()] + ["end"]
            return ["ok"]

    bench.Port = Port
    sys.argv = ["bench.py", "u301", "--ex", "none"] + argv
    text = io.StringIO()
    with contextlib.redirect_stdout(text):
        code = bench.main()
    return code, text.getvalue()


AEC = ["--only", "timing", "--inputs", "aec"]
CASES = [
    # name, exit code, text that must appear, run
    ("a good U301", 0, "u301: pass", run([], n_vic={})),
    ("no glitches, timing only", 0, "u301: pass", run(AEC, n_coloram={}, n_vic={})),
    ("the pulse of the logic itself", 0, "5 glitches that the design explains",
     run(AEC, n_coloram=glitch("high", 1, 13))),
    ("the longest explained", 0, "u301: pass", run(AEC, n_coloram=glitch("high", 3, 22))),
    ("too long", 1, "at most 3 explained", run(AEC, n_coloram=glitch("high", 4, 20))),
    ("too late", 1, "the longest path takes", run(AEC, n_coloram=glitch("high", 1, 30))),
    ("a false select", 1, "low pulse the design cannot make", run(AEC, n_coloram=glitch("low", 1, 13))),
    ("on an output that cannot", 1, "high pulse the design cannot make", run(AEC, n_vic=glitch("high", 1, 13))),
    ("extra step that cannot be", 1, "extra step the design cannot make", run(AEC, n_vic=glitch("steps", 1, 13))),
    ("~CASRAM, any", 1, "glitch on ~CASRAM", run(AEC, n_casram=glitch("steps", 1, 13))),
    ("~CASRAM low pulse", 1, "casram_low=1", run(AEC, head={"casram_low": 1})),
    ("late", 1, "FAIL: late", run(AEC, n_vic={"late": 1})),
    ("PLA_ENABLE low", 1, "PLA_ENABLE is 0, expected 1", run(["--only", "logic,timing"], enable=0)),
    ("PLA_ENABLE low, all tests", 1, "PLA_ENABLE is 0, expected 1", run([], enable=0)),
    ("PLA_ENABLE goes low after the start", 1, "logic: FAIL", run(["--only", "logic"], head={"enable": 0})),
    ("the disabled state, asked for", 0, "u301: pass", run(["--expect-disabled"], enable=0)),
    ("asked for, but enabled", 1, "PLA_ENABLE is 1, expected 0", run(["--expect-disabled"], enable=1)),
]

failed = 0
print("bench.py u301's verdict")
for name, code, want, (got, text) in CASES:
    good = got == code and want in text
    failed += not good
    print(f"  {'PASS' if good else 'FAIL'}: {name}")
    if not good:
        print(f"    exit {got}, expected {code} and {want!r} in:\n{text}")
sys.exit(1 if failed else 0)
