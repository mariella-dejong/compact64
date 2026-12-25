#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Host side of the bench instrument (#254, firmware/bench/instrument).

The instrument is a WeAct RP2350B board with a frequency counter, a logic
sampler and a slow ADC recorder, for the bring-up of the main board (#158).
Examples, with the steps of the #158 plan they are for:

  # Stage 3, clocks: PHI0 and the colour clock, counted in the same gate
  instrument.py count --port /dev/ttyACM0 --gate-ms 1000 \\
      --expect 0=985248.6 --expect 1=17734475 --ratio 0/1=1:18

  # Stage 3: the instrument's own check, test output wired to counter 0
  instrument.py test --port /dev/ttyACM0 1000000
  instrument.py count --port /dev/ttyACM0 --mask 1 --expect 0=1000000

  # Stage 7, timing: ~CAS (input 0) to ~CASRAM (input 1), 200 captures
  instrument.py delay --port /dev/ttyACM0 --from 0:fall --to 1:fall \\
      --repeat 200 --names 0=CAS,1=CASRAM

  # One capture as a table and a VCD file for a waveform viewer
  instrument.py cap --port /dev/ttyACM0 --trig fall --ch 0 --samples 3000 \\
      --names 0=CAS,1=CASRAM,2=PHI2 --vcd cas.vcd

  # Stages 1 and 2, power-up: three rails through dividers, triggered when
  # the first one passes 1.0 V, with 10 % and 90 % times of each
  instrument.py rec --port /dev/ttyACM0 --ch 5,6,7 --rate 300000 \\
      --scale 5=2.0 --scale 6=2.0 --scale 7=4.0 --trig rise --tchan 0 \\
      --level-v 1.0 --levels 10,90 --csv powerup.csv

Requires pyserial for the port; the parsing and arithmetic below run without
it (tools/instrument/test).
"""

import argparse
import math
import statistics
import sys
import time

VREF = 3.3        # the WeAct board's ADC reference, its 3.3 V rail
ADC_MAX = 4095


# --- Parsing of the instrument's lines.

def parse_kv(line):
    """`word k=v k=v ...` to (word, {k: v})."""
    parts = line.split()
    out = {}
    for p in parts[1:]:
        if "=" in p:
            k, v = p.split("=", 1)
            out[k] = v
    return (parts[0] if parts else ""), out


def parse_count(lines):
    """count output to {"gate_us": int, "counts": {ch: int}, "hz": {ch: float},
    "ratios": {(a, b): float}}."""
    result = {"gate_us": 0, "counts": {}, "hz": {}, "ratios": {}}
    for line in lines:
        word, kv = parse_kv(line)
        if word == "count":
            result["gate_us"] = int(kv["gate_us"])
            for k, v in kv.items():
                if k.startswith("c") and k[1:].isdigit():
                    result["counts"][int(k[1:])] = int(v)
                elif k.startswith("hz") and k[2:].isdigit():
                    result["hz"][int(k[2:])] = float(v)
        elif word == "ratio":
            for k, v in kv.items():
                a, b = k.split("/")
                result["ratios"][(int(a[1:]), int(b[1:]))] = float(v)
    return result


def parse_cap(lines):
    """cap output to (header dict, first value, [(index, value)])."""
    header = None
    transitions = []
    for line in lines:
        if line.startswith("cap "):
            _, header = parse_kv(line)
        elif line.startswith("t "):
            parts = line.split()
            if len(parts) != 3:
                raise ValueError(f"damaged line from the instrument: {line!r}")
            transitions.append((int(parts[1]), int(parts[2], 16)))
        elif line.startswith("end"):
            _, kv = parse_kv(line)
            if header is not None:
                header["truncated"] = kv.get("truncated", "0")
            # The firmware says how many changes there are; with fewer lines
            # than that, some were lost on the way.
            want = int(kv.get("transitions", len(transitions)))
            if kv.get("truncated", "0") == "0" and want != len(transitions):
                raise ValueError(f"{len(transitions)} of {want} transitions arrived from the instrument")
    if header is None:
        raise ValueError("no cap line")
    return header, int(header.get("first", "0"), 16), transitions


def parse_rec(lines, every=1):
    """rec output to (header dict, channels, [(frame, [codes])]). Raises when
    frames are missing: the firmware sends every `every`th of them."""
    header = None
    frames = []
    for line in lines:
        if line.startswith("rec "):
            _, header = parse_kv(line)
        elif line.startswith("a "):
            parts = line.split()
            frames.append((int(parts[1]), [int(x) for x in parts[2:]]))
    if header is None:
        raise ValueError("no rec line")
    channels = [int(c) for c in header["ch"].split(",")]
    want = -(-int(header["frames"]) // every)
    if len(frames) != want or any(len(v) != len(channels) for _, v in frames):
        raise ValueError(f"{len(frames)} of {want} frames arrived from the instrument, or a damaged line")
    return header, channels, frames


# --- Arithmetic.

def ppm(measured, expected):
    return (measured - expected) / expected * 1e6


def edges(first, transitions, width):
    """Per input, the list of (sample index, new level) of its edges."""
    out = {ch: [] for ch in range(width)}
    prev = first
    for index, value in transitions:
        changed = prev ^ value
        for ch in range(width):
            if changed >> ch & 1:
                out[ch].append((index, value >> ch & 1))
        prev = value
    return out


def first_edge(ch_edges, kind, after=-1):
    """Index of the first `kind` ("rise", "fall", "any") edge after `after`."""
    for index, level in ch_edges:
        if index <= after:
            continue
        if kind == "any" or (kind == "rise") == (level == 1):
            return index
    return None


def delay_samples(first, transitions, width, frm, to, window=None):
    """Samples from the first `frm` edge to a `to` edge, or None. frm and to
    are (input, "rise"|"fall"|"any").

    On the same input, the `to` edge is the next one after the `frm` edge
    (a pulse width or a period). On another input, it is the `to` edge
    nearest the `frm` edge, before or after it, so that a delay can come out
    zero or negative. It must lie within `window` samples of the `frm` edge;
    without a window, within half the `frm` input's period, when the capture
    has a second `frm` edge of the same kind to tell it (a nearer edge of the
    next or the last period would be the wrong one), else the nearest one."""
    e = edges(first, transitions, width)
    start = first_edge(e[frm[0]], frm[1])
    if start is None:
        return None
    if to[0] == frm[0]:
        end = first_edge(e[to[0]], to[1], after=start)
        return None if end is None else end - start
    if window is None:
        again = first_edge(e[frm[0]], frm[1], after=start)
        if again is not None:
            window = (again - start) / 2
    best = None
    for index, level in e[to[0]]:
        if to[1] != "any" and (to[1] == "rise") != (level == 1):
            continue
        d = index - start
        if window is not None and abs(d) > window:
            continue
        # The nearest; of two as near, the one after the `frm` edge.
        if best is None or abs(d) < abs(best) or (abs(d) == abs(best) and d > best):
            best = d
    return best


def summarize(values):
    """n, mean, standard deviation, min, max of a list (empty: None)."""
    if not values:
        return None
    sd = statistics.stdev(values) if len(values) > 1 else 0.0
    return {"n": len(values), "mean": statistics.fmean(values), "sd": sd,
            "min": min(values), "max": max(values)}


def code_to_volts(code, scale=1.0, vref=VREF):
    return code / ADC_MAX * vref * scale


def volts_to_code(volts, scale=1.0, vref=VREF):
    code = round(volts / scale / vref * ADC_MAX)
    if not 0 <= code <= ADC_MAX:
        raise ValueError(f"{volts} V is outside the ADC range at scale {scale}")
    return code


def crossing_time(times, values, level, rising=True):
    """The first time at which values cross `level` (linear between two
    samples), or None."""
    for k in range(1, len(values)):
        a, b = values[k - 1], values[k]
        if (rising and a < level <= b) or (not rising and a > level >= b):
            if b == a:
                return times[k]
            return times[k - 1] + (level - a) / (b - a) * (times[k] - times[k - 1])
    return None


def vcd(first, transitions, width, sample_ns, names=None, timescale_ps=None):
    """A VCD file of a capture: one wire per input, time in picoseconds."""
    names = names or {}
    ids = [chr(33 + ch) for ch in range(width)]
    lines = ["$date (bench instrument) $end", "$version instrument.py $end",
             "$timescale 1 ps $end", "$scope module instrument $end"]
    for ch in range(width):
        name = names.get(ch, f"in{ch}")
        lines.append(f"$var wire 1 {ids[ch]} {name} $end")
    lines += ["$upscope $end", "$enddefinitions $end", "#0", "$dumpvars"]
    for ch in range(width):
        lines.append(f"{first >> ch & 1}{ids[ch]}")
    lines.append("$end")
    prev = first
    for index, value in transitions:
        lines.append(f"#{round(index * sample_ns * 1000)}")
        changed = prev ^ value
        for ch in range(width):
            if changed >> ch & 1:
                lines.append(f"{value >> ch & 1}{ids[ch]}")
        prev = value
    return "\n".join(lines) + "\n"


def parse_names(items):
    names = {}
    for item in items or []:
        for part in item.split(","):
            ch, name = part.split("=", 1)
            names[int(ch)] = name
    return names


def parse_edge(text):
    ch, _, kind = text.partition(":")
    kind = kind or "any"
    if kind not in ("rise", "fall", "any"):
        raise argparse.ArgumentTypeError(f"edge {text!r}: use <input>:rise|fall|any")
    return int(ch), kind


# --- The port.

def command_timeout_s(line):
    """How long to wait for the answer to a command line: its own time (the
    gate, the wait for a trigger, the capture or the recording) and 30 s for
    the output over USB. The capture time assumes 150 MHz, the slowest
    clock the firmware is built for."""
    word, kv = parse_kv(line)
    t = 30.0
    if word == "count":
        t += int(kv.get("gate_ms", 1000)) / 1000
    elif word == "cap":
        width = int(kv.get("width", 16))
        samples = int(kv.get("samples", 80 * 1024 * (32 // width)))
        t += int(kv.get("timeout_ms", 1000)) / 1000 + samples * int(kv.get("div", 1)) / 150e6
    elif word == "rec":
        # The buffer holds 160 K conversions; the recording comes on top of
        # the wait for the trigger.
        nch = len(kv.get("ch", "5,6,7").split(","))
        conversions = int(kv["frames"]) * nch if "frames" in kv else 160 * 1024
        t += int(kv.get("timeout_ms", 10000)) / 1000 + conversions / int(kv.get("rate", 500000))
    return t


class Port:
    """Line-based commands over USB serial."""

    def __init__(self, device, timeout=90):
        import serial  # only needed with a board
        self.s = serial.Serial(device, 115200, timeout=timeout)
        time.sleep(0.2)
        self.s.reset_input_buffer()

    def command(self, line):
        """Sends a command; returns its lines up to `end`, or one line for
        info and test. Raises on `error`."""
        self.s.timeout = command_timeout_s(line)
        self.s.write((line + "\n").encode())
        one_line = line.split()[0] in ("info", "test")
        out = []
        while True:
            raw = self.s.readline()
            if not raw:
                raise TimeoutError(f"no answer to {line!r}")
            text = raw.decode(errors="replace").strip()
            if not text:
                continue
            if text.startswith("error"):
                raise RuntimeError(text)
            out.append(text)
            if one_line or text.startswith("end"):
                return out


# --- Commands.

def cap_command(a):
    parts = [f"cap width={a.width} div={a.div}"]
    if a.samples:
        parts.append(f"samples={a.samples}")
    parts.append(f"trig={a.trig} ch={a.ch} timeout_ms={a.timeout_ms}")
    if getattr(a, "mask", None) is not None:
        parts.append(f"mask={a.mask:#x}")
    if a.trig == "pattern":
        parts.append(f"pmask={a.pmask} pvalue={a.pvalue}")
    return " ".join(parts)


def do_count(port, a, out=print):
    expect = {}
    for e in a.expect or []:
        ch, hz = e.split("=")
        expect[int(ch)] = float(hz)
    ratio_expect = {}
    for r in a.ratio or []:
        pair, value = r.split("=")
        x, y = pair.split("/")
        if ":" in value:
            n, d = value.split(":")
            value = float(n) / float(d)
        ratio_expect[(int(x), int(y))] = float(value)
    for _ in range(a.repeat):
        res = parse_count(port.command(f"count gate_ms={a.gate_ms} mask={a.mask}"))
        for ch, hz in sorted(res["hz"].items()):
            line = f"input {ch}: {hz:.3f} Hz ({res['counts'][ch]} edges in {res['gate_us']} us)"
            if ch in expect:
                line += f", {ppm(hz, expect[ch]):+.1f} ppm from {expect[ch]}"
            out(line)
        for (x, y), value in sorted(res["ratios"].items()):
            line = f"ratio {x}/{y}: {value:.9f}"
            if (x, y) in ratio_expect:
                line += f", {ppm(value, ratio_expect[(x, y)]):+.1f} ppm from {ratio_expect[(x, y)]:.9f}"
            out(line)


def do_cap(port, a, out=print):
    header, first, trans = parse_cap(port.command(cap_command(a)))
    width = int(header["width"])
    rate = float(header["rate_hz"])
    sample_ns = 1e9 / rate
    names = parse_names(a.names)
    out(f"{header['samples']} samples at {rate / 1e6:.3f} MS/s ({sample_ns:.3f} ns), "
        f"{len(trans)} transitions, timeout={header['timeout']} stall={header['stall']}")
    if header.get("truncated") == "1":
        out("warning: more transitions than were sent (max)")
    if a.table:
        e = edges(first, trans, width)
        for ch in range(width):
            if e[ch] or ch in names:
                desc = " ".join(f"{'r' if lvl else 'f'}{i * sample_ns:.1f}" for i, lvl in e[ch][:a.table])
                out(f"{names.get(ch, f'in{ch}')}: start {first >> ch & 1} {desc}")
    if a.vcd:
        with open(a.vcd, "w") as f:
            f.write(vcd(first, trans, width, sample_ns, names))
        out(f"wrote {a.vcd}")


def do_delay(port, a, out=print):
    """Delay from one edge to another, averaged over many captures. Both
    edges are taken from the samples, not from the trigger: each capture
    triggers on the opposite edge of the `from` input, so that the `from`
    edge comes inside the capture. The sample clock is not locked to the
    signals, so the edges fall at random phases of it, and the mean of many
    captures resolves the delay below one sample step."""
    frm_ch, frm_kind = a.from_edge
    a.ch = frm_ch
    a.trig = {"rise": "fall", "fall": "rise"}.get(frm_kind, "none")
    # Only the two inputs: open inputs read at random and would send lines
    # that the delay does not need.
    a.mask = (1 << frm_ch) | (1 << a.to_edge[0])
    if not a.samples:
        a.samples = 4096
    if a.div != 1:
        # The capture starts on the first system clock after the trigger, so
        # its phase moves the sample grid by at most one clock, not by a whole
        # sample step of `div` clocks: the mean does not settle below a step.
        out(f"warning: at --div {a.div} the mean is only good to about one sample step "
            f"({a.div} system clocks); use --div 1 for less")
    window = None
    values = []
    sample_ns = None
    misses = 0
    for _ in range(a.repeat):
        header, first, trans = parse_cap(port.command(cap_command(a)))
        sample_ns = 1e9 / float(header["rate_hz"])
        if getattr(a, "window_ns", None):
            window = a.window_ns / sample_ns
        d = delay_samples(first, trans, int(header["width"]), a.from_edge, a.to_edge, window)
        if d is None:
            misses += 1
            continue
        values.append(d * sample_ns)
    s = summarize(values)
    names = parse_names(a.names)
    label = (f"{names.get(a.from_edge[0], f'in{a.from_edge[0]}')} {a.from_edge[1]} to "
             f"{names.get(a.to_edge[0], f'in{a.to_edge[0]}')} {a.to_edge[1]}")
    if not s:
        out(f"{label}: no edge found in {a.repeat} captures")
        return None
    out(f"{label}: mean {s['mean']:.2f} ns, sd {s['sd']:.2f}, min {s['min']:.2f}, max {s['max']:.2f} "
        f"over {s['n']} captures ({misses} without the edge), step {sample_ns:.3f} ns, "
        f"standard error {s['sd'] / math.sqrt(s['n']):.2f} ns")
    return s


def do_rec(port, a, out=print):
    scales = {}
    for item in a.scale or []:
        ch, factor = item.split("=")
        scales[int(ch)] = float(factor)
    chs = [int(c) for c in a.ch.split(",")]
    cmd = f"rec ch={a.ch} rate={a.rate} trig={a.trig} timeout_ms={a.timeout_ms} every={a.every}"
    if a.frames:
        cmd += f" frames={a.frames}"
    if a.pre is not None:
        cmd += f" pre={a.pre}"
    if a.trig in ("rise", "fall"):
        tch = chs[a.tchan]
        cmd += f" tchan={a.tchan} level={volts_to_code(a.level_v, scales.get(tch, 1.0), a.vref)}"
    if a.trig in ("gpio_rise", "gpio_fall"):
        cmd += f" dch={a.dch}"
    header, channels, frames = parse_rec(port.command(cmd), a.every)
    frame_hz = float(header["frame_hz"])
    times = [f / frame_hz for f, _ in frames]
    volts = {ch: [code_to_volts(v[k], scales.get(ch, 1.0), a.vref) for _, v in frames]
             for k, ch in enumerate(channels)}
    out(f"{len(frames)} frames at {frame_hz:.1f} Hz per channel, triggered={header['triggered']} "
        f"overflow={header['overflow']} errors={header['errors']}")
    if header.get("timeout") == "1":
        out(f"warning: no trigger within {a.timeout_ms} ms; these are the last frames before that")
    for ch in channels:
        v = volts[ch]
        if not v:
            continue
        line = f"ADC {ch}: min {min(v):.3f} V, max {max(v):.3f} V, last {v[-1]:.3f} V"
        for pct in [float(p) for p in (a.levels.split(",") if a.levels else [])]:
            t = crossing_time(times, v, v[-1] * pct / 100)
            line += f", {pct:g} % at {t * 1e3:.3f} ms" if t is not None else f", {pct:g} % not reached"
        out(line)
    if a.csv:
        with open(a.csv, "w") as f:
            f.write("time_s," + ",".join(f"adc{ch}_v" for ch in channels) + "\n")
            for i, t in enumerate(times):
                f.write(f"{t:.7f}," + ",".join(f"{volts[ch][i]:.4f}" for ch in channels) + "\n")
        out(f"wrote {a.csv}")


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    def add(name, **kw):
        sp = sub.add_parser(name, **kw)
        sp.add_argument("--port", required=True)
        return sp

    add("info")
    sp = add("test", help="square wave on GPIO8")
    sp.add_argument("hz", help="frequency in Hz, or off")
    sp = add("count", help="frequency counter on GPIO1, 3, 5, 7")
    sp.add_argument("--gate-ms", type=int, default=1000)
    sp.add_argument("--mask", default="0xf")
    sp.add_argument("--repeat", type=int, default=1)
    sp.add_argument("--expect", action="append", help="input=Hz")
    sp.add_argument("--ratio", action="append", help="a/b=value or a/b=n:d")
    for name in ("cap", "delay"):
        sp = add(name, help="logic sampler on GPIO26 to GPIO41")
        sp.add_argument("--width", type=int, default=16, choices=(8, 16))
        sp.add_argument("--div", type=int, default=1, help="sample every div system clocks")
        sp.add_argument("--samples", type=int, default=0)
        sp.add_argument("--timeout-ms", type=int, default=1000)
        sp.add_argument("--names", action="append", help="input=name,...")
        if name == "cap":
            sp.add_argument("--trig", default="none",
                            choices=("none", "rise", "fall", "high", "low", "pattern"))
            sp.add_argument("--ch", type=int, default=0)
            sp.add_argument("--pmask", default="0")
            sp.add_argument("--pvalue", default="0")
            sp.add_argument("--table", type=int, default=0, help="list up to n edges per input")
            sp.add_argument("--vcd")
        else:
            sp.add_argument("--from", dest="from_edge", type=parse_edge, required=True)
            sp.add_argument("--to", dest="to_edge", type=parse_edge, required=True)
            sp.add_argument("--repeat", type=int, default=100)
            sp.add_argument("--window-ns", type=float,
                            help="take the --to edge within this many ns of the --from edge "
                                 "(default: half the --from input's period)")
    sp = add("rec", help="ADC recorder on GPIO40 to GPIO47")
    sp.add_argument("--ch", default="5,6,7")
    sp.add_argument("--rate", type=int, default=500000, help="conversions per second, all channels")
    sp.add_argument("--frames", type=int, default=0)
    sp.add_argument("--pre", type=int)
    sp.add_argument("--trig", default="none", choices=("none", "rise", "fall", "gpio_rise", "gpio_fall"))
    sp.add_argument("--tchan", type=int, default=0, help="index in --ch of the trigger channel")
    sp.add_argument("--level-v", type=float, default=1.0)
    sp.add_argument("--dch", type=int, default=0, help="sampler input for gpio_rise, gpio_fall")
    sp.add_argument("--scale", action="append", help="adc=factor of its divider")
    sp.add_argument("--vref", type=float, default=VREF)
    sp.add_argument("--levels", help="percent of the last value, e.g. 10,90")
    sp.add_argument("--timeout-ms", type=int, default=10000)
    sp.add_argument("--every", type=int, default=1)
    sp.add_argument("--csv")
    a = p.parse_args(argv)

    port = Port(a.port)
    if a.cmd == "info":
        print(port.command("info")[0])
    elif a.cmd == "test":
        print(port.command(f"test {a.hz}")[0])
    elif a.cmd == "count":
        do_count(port, a)
    elif a.cmd == "cap":
        do_cap(port, a)
    elif a.cmd == "delay":
        do_delay(port, a)
    elif a.cmd == "rec":
        do_rec(port, a)
    return 0


if __name__ == "__main__":
    sys.exit(main())
