#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Test of tools/instrument/instrument.py (#254) against a model of the
instrument's output, without a board."""

import argparse
import os
import pathlib
import random
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent))
import instrument as ins  # noqa: E402

checks = 0
failures = 0


def check(cond, what):
    global checks, failures
    checks += 1
    if not cond:
        failures += 1
        print(f"FAIL {what}")


class FakePort:
    """Answers commands from a function of the command line."""

    def __init__(self, answer):
        self.answer = answer
        self.sent = []

    def command(self, line):
        self.sent.append(line)
        return self.answer(line)


def cap_lines(samples, width=16, rate_hz=300e6):
    """The instrument's cap output for a list of sample values."""
    out = [f"cap width={width} rate_hz={rate_hz:.3f} samples={len(samples)} timeout=0 stall=0 "
           f"first={samples[0]:x}"]
    n = 0
    for i in range(1, len(samples)):
        if samples[i] != samples[i - 1]:
            out.append(f"t {i} {samples[i]:x}")
            n += 1
    out.append(f"end transitions={n} truncated=0")
    return out


def args(**kw):
    return argparse.Namespace(**kw)


def test_parse():
    word, kv = ins.parse_kv("count gate_us=1000000 c0=985249 hz0=985249.000")
    check(word == "count" and kv["c0"] == "985249", "parse_kv")
    res = ins.parse_count(["count gate_us=1000000 c0=985249 hz0=985249.000 c1=17734475 hz1=17734475.000",
                           "ratio c0/c1=0.055555577", "end"])
    check(res["gate_us"] == 1000000 and res["counts"] == {0: 985249, 1: 17734475}, "parse_count counts")
    check(abs(res["hz"][1] - 17734475) < 1e-6 and abs(res["ratios"][(0, 1)] - 0.055555577) < 1e-12,
          "parse_count hz and ratio")
    header, first, trans = ins.parse_cap(cap_lines([0, 0, 1, 1, 3, 2]))
    check(header["width"] == "16" and first == 0 and trans == [(2, 1), (4, 3), (5, 2)], "parse_cap")
    check(header["truncated"] == "0", "parse_cap truncated")
    header, chs, frames = ins.parse_rec(["rec ch=5,6 rate_hz=500000.000 frame_hz=250000.000 frames=2 "
                                         "triggered=1 overflow=0 errors=0", "a -1 10 20", "a 0 30 40", "end"])
    check(chs == [5, 6] and frames == [(-1, [10, 20]), (0, [30, 40])], "parse_rec")
    try:
        ins.parse_cap(["end"])
        check(False, "parse_cap without header raises")
    except ValueError:
        check(True, "")
    # Lines lost or cut on the way from the board raise too.
    good = cap_lines([0, 0, 1, 1, 3, 2])
    for name, lines in (("missing", good[:2] + good[3:]), ("joined", good[:1] + [good[1] + " " + good[2]] + good[3:])):
        try:
            ins.parse_cap(lines)
            check(False, f"parse_cap with a {name} line raises")
        except ValueError:
            check(True, f"parse_cap with a {name} line raises")
    rec = ["rec ch=5,6 rate_hz=1000.000 frame_hz=500.000 frames=3 triggered=1 overflow=0 errors=0",
           "a 0 1 2", "a 1 1 2", "a 2 1 2", "end"]
    check(len(ins.parse_rec(rec)[2]) == 3, "parse_rec, all frames")
    check(len(ins.parse_rec([rec[0], rec[1], rec[3], rec[4]], 2)[2]) == 2, "parse_rec, every second frame")
    for name, lines in (("missing", rec[:2] + rec[3:]), ("cut", rec[:3] + ["a 2 1"] + rec[4:])):
        try:
            ins.parse_rec(lines)
            check(False, f"parse_rec with a {name} line raises")
        except ValueError:
            check(True, f"parse_rec with a {name} line raises")


def test_edges_and_delay():
    # Input 0 falls at 10 and rises at 40, input 1 falls at 17.
    s = []
    for i in range(60):
        v = (0 if 10 <= i < 40 else 1) | ((0 if i >= 17 else 1) << 1)
        s.append(v)
    _, first, trans = ins.parse_cap(cap_lines(s))
    e = ins.edges(first, trans, 16)
    check(e[0] == [(10, 0), (40, 1)] and e[1] == [(17, 0)], f"edges {e[0]} {e[1]}")
    check(ins.delay_samples(first, trans, 16, (0, "fall"), (1, "fall")) == 7, "delay 7 samples")
    check(ins.delay_samples(first, trans, 16, (0, "fall"), (0, "rise")) == 30, "same input: pulse width")
    # Input 1's only fall is 23 samples before input 0's rise: the nearest,
    # a negative delay; with a window of 10 samples there is none.
    check(ins.delay_samples(first, trans, 16, (0, "rise"), (1, "fall")) == -23, "negative delay")
    check(ins.delay_samples(first, trans, 16, (0, "rise"), (1, "fall"), window=10) is None, "outside the window")
    check(ins.delay_samples(first, trans, 16, (2, "rise"), (1, "fall")) is None, "no from edge")
    check(ins.first_edge(e[0], "any") == 10, "any edge")


def test_delay_average():
    """A delay of 7.3 samples, at random phases of the sample clock: the
    mean over many captures comes out below one step."""
    rng = random.Random(1)
    step_ns = 1e9 / 300e6
    true_ns = 7.3 * step_ns

    def answer(line):
        _, kv = ins.parse_kv(line)
        if kv["trig"] != "rise" or kv["ch"] != "0":
            wrong.append(line)
        phase = rng.random()
        t_from = 20 + phase  # in samples
        t_to = t_from + 7.3
        s = []
        for i in range(64):
            a = 0 if i >= t_from else 1  # input 0 falls
            b = 0 if i >= t_to else 1    # input 1 falls
            s.append(a | b << 1)
        return cap_lines(s)

    wrong = []
    port = FakePort(answer)
    out = []
    s = ins.do_delay(port, args(from_edge=(0, "fall"), to_edge=(1, "fall"), repeat=2000, width=16, div=1,
                                samples=0, timeout_ms=1000, names=["0=CAS,1=CASRAM"]), out.append)
    check(s is not None and abs(s["mean"] - true_ns) < 0.05 * step_ns,
          f"mean {s and s['mean']:.3f} ns, true {true_ns:.3f}")
    check(s["min"] >= 7 * step_ns - 1e-9 and s["max"] <= 8 * step_ns + 1e-9, "every capture 7 or 8 steps")
    check("CAS fall to CASRAM fall" in out[0], f"label: {out[0]}")
    check("samples=4096" in port.sent[0], "delay default samples")
    check(not wrong, f"delay triggers on the opposite edge of input 0: {wrong[:1]}")


def square_capture(rng, skew_samples, half=150, n=1000):
    """A capture as delay takes it: triggered on input 0's fall (the trigger
    of a `--from 0:rise`), input 0 a square wave of `half` samples high and
    low, input 1 the same wave `skew_samples` later. The trigger falls at a
    random phase of the sample clock, within the sample before the first."""
    phase = rng.random()
    s = []
    for i in range(n):
        t = i + phase  # samples since input 0 fell
        a = int(t // half) % 2           # input 0: low, then high from `half` on
        b = int((t - skew_samples) // half) % 2 if t >= skew_samples else 1
        s.append(a | b << 1)
    return cap_lines(s)


def test_delay_signs():
    """The review's case: two inputs on one square wave whose thresholds
    differ by a fraction of a sample. Zero and negative delays must come out
    as such, not one period later."""
    step_ns = 1e9 / 300e6
    for skew_ns in (1.0, 0.0, -0.33, -1.0, -5.0):
        rng = random.Random(7)
        port = FakePort(lambda line: square_capture(rng, skew_ns / step_ns))
        out = []
        s = ins.do_delay(port, args(from_edge=(0, "rise"), to_edge=(1, "rise"), repeat=500, width=16, div=1,
                                    samples=0, timeout_ms=1000, names=None), out.append)
        check(s is not None and abs(s["mean"] - skew_ns) < 0.15 and abs(s["max"] - s["min"]) <= step_ns + 1e-9,
              f"skew {skew_ns} ns: mean {s and s['mean']:.3f}, min {s and s['min']:.2f}, max {s and s['max']:.2f}")
    check("mask=0x3" in port.sent[0], f"delay sends only its two inputs: {port.sent[0]}")
    # --window-ns: a delay of 20 ns falls outside a window of 10 ns.
    rng = random.Random(3)
    port = FakePort(lambda line: square_capture(rng, 20 / step_ns))
    s = ins.do_delay(port, args(from_edge=(0, "rise"), to_edge=(1, "rise"), repeat=20, width=16, div=1, samples=0,
                                timeout_ms=1000, names=None, window_ns=10.0), [].append)
    check(s is None, "window excludes a later edge")
    # Without a second `from` edge in the capture to tell the period, the
    # nearest edge.
    _, first, trans = ins.parse_cap(cap_lines([0] * 10 + [1] * 5 + [3] * 5))
    check(ins.delay_samples(first, trans, 16, (0, "rise"), (1, "rise")) == 5, "one period only: the nearest")


def test_delay_div_warning():
    rng = random.Random(5)
    out = []
    ins.do_delay(FakePort(lambda line: square_capture(rng, 2.0)),
                 args(from_edge=(0, "rise"), to_edge=(1, "rise"), repeat=5, width=16, div=2, samples=0,
                      timeout_ms=1000, names=None), out.append)
    check(out[0].startswith("warning: at --div 2"), f"div warning: {out[:1]}")
    out = []
    ins.do_delay(FakePort(lambda line: square_capture(rng, 2.0)),
                 args(from_edge=(0, "rise"), to_edge=(1, "rise"), repeat=5, width=16, div=1, samples=0,
                      timeout_ms=1000, names=None), out.append)
    check(not out[0].startswith("warning"), "no warning at div 1")


def test_timeouts():
    t = ins.command_timeout_s
    check(t("rec ch=5 rate=1000 trig=rise timeout_ms=600000 every=1") >= 630, "rec: its own timeout")
    check(t("rec ch=5 rate=1000 trig=none timeout_ms=10000 every=1") >= 30 + 10 + 163,
          "rec: the recording on top of the trigger wait")
    check(t("rec ch=5,6 rate=1000 frames=50000 trig=rise timeout_ms=10000 every=1") >= 30 + 10 + 100,
          "rec: frames of two channels")
    check(t("cap width=8 div=65535 samples=327680 trig=none ch=0 timeout_ms=1000") >= 30 + 1 + 143,
          "cap: the capture time at 150 MHz on top of the trigger wait")
    check(t("cap width=8 div=65535 trig=none ch=0 timeout_ms=1000") >= 30 + 1 + 143, "cap: the whole buffer")
    check(t("count gate_ms=60000 mask=1") >= 90, "count: the gate")
    check(t("info") == 30, "info")


def test_vcd():
    text = ins.vcd(1, [(3, 0), (5, 2)], 2, 10.0, {0: "CAS"})
    lines = text.splitlines()
    check("$timescale 1 ps $end" in lines, "vcd timescale")
    check("$var wire 1 ! CAS $end" in lines and "$var wire 1 \" in1 $end" in lines, "vcd names")
    i = lines.index("$dumpvars")
    check(lines[i + 1:i + 3] == ["1!", "0\""], "vcd initial values")
    j = lines.index("#30000")
    check(lines[j + 1] == "0!", "vcd edge at 30 ns")
    k = lines.index("#50000")
    check(lines[k + 1:] == ["1\""], "vcd 50 ns: input 1 rises, nothing else")


def test_adc_scaling():
    check(abs(ins.code_to_volts(4095) - 3.3) < 1e-9, "full scale")
    check(abs(ins.code_to_volts(2048, scale=2.0) - 2 * 2048 / 4095 * 3.3) < 1e-9, "scaled")
    check(ins.volts_to_code(1.65) == 2048, "1.65 V")
    check(ins.volts_to_code(5.0, scale=2.0) == round(2.5 / 3.3 * 4095), "5 V at scale 2")
    try:
        ins.volts_to_code(5.0)
        check(False, "5 V unscaled raises")
    except ValueError:
        check(True, "")
    t = ins.crossing_time([0, 1, 2, 3], [0.0, 1.0, 2.0, 3.0], 1.5)
    check(abs(t - 1.5) < 1e-12, "crossing interpolated")
    check(ins.crossing_time([0, 1], [0.0, 1.0], 2.0) is None, "never crossed")
    check(abs(ins.crossing_time([0, 1, 2], [3.0, 2.0, 1.0], 1.5, rising=False) - 1.5) < 1e-12, "falling")


def test_count_command():
    def answer(line):
        check(line == "count gate_ms=1000 mask=0x3", f"count line {line}")
        return ["count gate_us=1000000 c0=985250 hz0=985250.000 c1=17734475 hz1=17734475.000",
                "ratio c0/c1=0.055555633", "end"]
    out = []
    ins.do_count(FakePort(answer), args(gate_ms=1000, mask="0x3", repeat=1, expect=["0=985248.6"],
                                        ratio=["0/1=1:18"]), out.append)
    check(out[0].startswith("input 0: 985250.000 Hz") and "+1.4 ppm" in out[0], f"ppm: {out[0]}")
    check(out[2].startswith("ratio 0/1: 0.055555633") and "ppm from 0.055555556" in out[2], f"ratio: {out[2]}")


def test_rec_command():
    # A ramp from 0 to 5 V over 1 ms on ADC 5 (divider 2), 3.3 V on ADC 6.
    frame_hz = 100000.0
    frames = []
    for f in range(-10, 200):
        t = f / frame_hz
        v5 = min(max(t, 0) / 1e-3, 1.0) * 5.0
        frames.append(f"a {f} {round(v5 / 2 / 3.3 * 4095)} 4095")

    def answer(line):
        _, kv = ins.parse_kv(line)
        check(kv["ch"] == "5,6" and kv["trig"] == "rise" and kv["level"] == str(round(1.0 / 2 / 3.3 * 4095)),
              f"rec line {line}")
        return ([f"rec ch=5,6 rate_hz=200000.000 frame_hz={frame_hz:.3f} frames={len(frames)} "
                 "triggered=1 overflow=0 errors=0"] + frames + ["end"])

    with tempfile.TemporaryDirectory() as d:
        csv = os.path.join(d, "r.csv")
        out = []
        ins.do_rec(FakePort(answer), args(ch="5,6", rate=200000, frames=0, pre=None, trig="rise", tchan=0,
                                          level_v=1.0, dch=0, scale=["5=2.0"], vref=3.3, levels="10,90",
                                          timeout_ms=1000, every=1, csv=csv), out.append)
        rows = open(csv).read().splitlines()
    check(rows[0] == "time_s,adc5_v,adc6_v" and len(rows) == len(frames) + 1, "csv")
    line5 = [x for x in out if x.startswith("ADC 5")][0]
    m10 = float(line5.split("10 % at ")[1].split(" ms")[0])
    m90 = float(line5.split("90 % at ")[1].split(" ms")[0])
    check(abs(m10 - 0.1) < 0.01 and abs(m90 - 0.9) < 0.01, f"10 and 90 % times: {line5}")
    check("max 5.00" in line5 or "max 4.99" in line5, f"scaled max: {line5}")


def test_cap_command():
    a = args(width=8, div=3, samples=1000, trig="pattern", ch=0, timeout_ms=50, pmask="0x3", pvalue="0x1")
    check(ins.cap_command(a) == "cap width=8 div=3 samples=1000 trig=pattern ch=0 timeout_ms=50 "
          "pmask=0x3 pvalue=0x1", ins.cap_command(a))
    with tempfile.TemporaryDirectory() as d:
        vcd = os.path.join(d, "c.vcd")
        out = []
        ins.do_cap(FakePort(lambda line: cap_lines([0, 1, 1, 0], width=8, rate_hz=100e6)),
                   args(width=8, div=3, samples=0, trig="none", ch=0, timeout_ms=50, pmask="0", pvalue="0",
                        names=["0=PHI2"], table=4, vcd=vcd), out.append)
        check(os.path.exists(vcd) and "#10000" in open(vcd).read(), "cap writes vcd")
    check(out[0].startswith("4 samples at 100.000 MS/s (10.000 ns), 2 transitions"), out[0])
    check(out[1] == "PHI2: start 0 r10.0 f30.0", out[1])


def main():
    test_parse()
    test_edges_and_delay()
    test_delay_average()
    test_delay_signs()
    test_delay_div_warning()
    test_timeouts()
    test_vcd()
    test_adc_scaling()
    test_count_command()
    test_rec_command()
    test_cap_command()
    print(f"instrument.py: {checks} checks, {failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
