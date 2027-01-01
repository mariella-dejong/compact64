#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Drives the bench tests over USB serial: U1401 (#159), with `--mode cia`
the CIA controllers (#182), and with `u301` the iCE40 that replaces the PLA
(U301, #225) on its test board.

The exerciser plays the bus; the DUT runs the U1401 firmware or a CIA
controller's bench build. Both print `key=value` lines
(firmware/bench/README.md). Examples:

  bench.py run --ex /dev/ttyACM0 --dut /dev/ttyACM1 --batches 100
  bench.py sweep sample_off 40 200 4 --ex /dev/ttyACM0 --dut /dev/ttyACM1 \\
      --set sample_mode=1 --batches 20 --csv sweep.csv
  bench.py shmoo --ex /dev/ttyACM0 --dut /dev/ttyACM1 --speeds 100:200:10 \\
      --offsets 40:200:8 --batches 10 --csv shmoo.csv
  bench.py cal 47 0 -4 12 --ex /dev/ttyACM0
  bench.py trace --ex /dev/ttyACM0 --dut /dev/ttyACM1 --cycles 4
  bench.py timings --ex /dev/ttyACM0 --dut /dev/ttyACM1 --batches 2 --csv timings.csv
  bench.py speeds --mode cia --ex /dev/ttyACM0 --dut /dev/ttyACM1 --speeds 25,40,60,100
  bench.py outputs --mode cia --ex /dev/ttyACM0 --dut /dev/ttyACM1 --batches 200
  bench.py tod --mode cia --ex /dev/ttyACM0 --dut /dev/ttyACM1 --seconds 60
  bench.py keys --mode cia --ex /dev/ttyACM0 --dut /dev/ttyACM1 --sets 50 --batches 20
  bench.py restore --mode cia --ex /dev/ttyACM0 --dut /dev/ttyACM1
  bench.py pins --mode cia --ex /dev/ttyACM0 --dut /dev/ttyACM1 --batches 500 --set cia_cpu_pct=100
  bench.py hold --mode cia --ex /dev/ttyACM0 --dut /dev/ttyACM1 --set cia_cpu_pct=100
  bench.py drive --mode cia --ex /dev/ttyACM0 --dut /dev/ttyACM1 --batches 1000 --speeds 40,60,100,110
  bench.py u301 --ex /dev/ttyACM0 --csv u301.csv
  bench.py u301 --ex /dev/ttyACM0 --only timing --inputs n_cas --count 0

Requires pyserial.
"""

import argparse
import bisect
import csv
import math
import os
import random
import sys
import time

import serial


class Port:
    """A line-based command port."""

    def __init__(self, device):
        self.s = serial.Serial(device, 115200, timeout=60)
        time.sleep(0.2)
        self.s.reset_input_buffer()

    def command(self, line, until=("end",)):
        """Sends a command and returns its output lines, up to the first line
        that is `ok`, starts with `error`, or starts with one of `until`."""
        self.s.write((line + "\n").encode())
        out = []
        while True:
            raw = self.s.readline()
            if not raw:
                raise TimeoutError(f"no answer to {line!r}")
            text = raw.decode(errors="replace").strip()
            if not text:
                continue
            out.append(text)
            if text == "ok" or text.startswith("error") or text.split(" ", 1)[0] in until:
                if text.startswith("error"):
                    raise RuntimeError(f"{line!r}: {text}")
                return out


class Relay:
    """The console of a DUT whose USB port is not free (CIA 1 with the USB
    host, #228), through the exerciser's `dut` command and a UART on GPIO42
    and GPIO43 (`--dut ex`)."""

    def __init__(self, ex):
        self.ex = ex

    def command(self, line, until=("end",)):
        return self.ex.command("dut " + line, until)


def open_dut(args, ex):
    """The DUT's port: its own, or the exerciser's relay with `--dut ex`."""
    if not args.dut:
        return None
    if args.dut == "ex":
        ex.command("mode cia")  # the relay works in CIA mode only
        return Relay(ex)
    return Port(args.dut)


def fields(line):
    """Parses `word key=value key=value ...`."""
    word, _, rest = line.partition(" ")
    d = {"_": word}
    for item in rest.split():
        k, _, v = item.partition("=")
        d[k] = v
    return d


def run_step(ex, dut, batches):
    """Runs `batches` batches; returns the summary, per-check counts,
    failures and the DUT's `stats` fields for this step (None without a
    DUT)."""
    if dut:
        dut.command("clear")
    lines = ex.command(f"run {batches}")
    summary, checks, fails = {}, {}, []
    for line in lines:
        f = fields(line)
        if f["_"] == "result":
            summary = f
        elif f["_"] == "check":
            checks[f["name"]] = (int(f["n"]), int(f["err"]))
        elif f["_"] == "fail":
            fails.append(line)
    stats = None
    if dut:
        stats = fields(dut.command("stats", until=("stats",))[-1])
    return summary, checks, fails, stats


# DUT `stats` fields worth a column, per mode: a CIA controller counts its
# lost cycle samples, the reads it was too late for and the loop's clocks per
# cycle; U1401 (BUS_BANK_SOURCE builds only) its writes to CIA 2's port A,
# the mismatches with the pins and the resets it saw.
DUT_FIELDS = {"u1401": ("bank_writes", "bank_mismatch", "bank_fixes", "bank_vectors"),
              "cia": ("overruns", "missed", "lagging", "away")}


def dut_columns(args, stats):
    """The DUT's counters of this mode, as `dut_<name>` columns."""
    if stats is None:
        return {}
    return {f"dut_{k}": int(stats[k]) for k in DUT_FIELDS[args.mode] if k in stats}


def valid(summary):
    return all(summary.get(k, "0") == "0" for k in ("tx_stall", "rx_stall", "timeout", "overflow"))


def apply_sets(ex, sets):
    for item in sets or []:
        name, _, value = item.partition("=")
        ex.command(f"set {name} {value}")


def prepare(args):
    ex = Port(args.ex)
    dut = open_dut(args, ex)
    ex.command(f"mode {args.mode}")
    ex.command("ntsc" if args.ntsc else "pal")
    if args.mode == "u1401":  # the memory model; a CIA has none
        ex.command(f"fill {args.seed}")
        if dut:
            dut.command(f"fill {args.seed}")
    elif dut:
        # The port pins differ per controller: check them as the DUT has them.
        firmware = fields(dut.command("info", until=("info",))[-1]).get("firmware", "")
        unit = {"cia1-bench": 1, "cia2-bench": 2}.get(firmware)
        if unit is None:
            sys.exit(f"bench.py: the DUT runs {firmware or 'unknown firmware'}, not a CIA controller")
        ex.command(f"set cia_unit {unit}")
        ex.command("set cia_ports 1")
    apply_sets(ex, args.set)
    return ex, dut


def u1401_only(args):
    if args.mode != "u1401":
        sys.exit(f"bench.py {args.cmd}: U1401 mode only")


def span(text):
    a, b, step = (int(x) for x in text.split(":"))
    return list(range(a, b + 1, step))


def cmd_info(args):
    ex = Port(args.ex)
    print(ex.command("info", until=("info",))[-1])
    print("\n".join(ex.command("get")[:-1]))
    if args.dut:
        print(open_dut(args, ex).command("info", until=("info",))[-1])


def cmd_run(args):
    ex, dut = prepare(args)
    summary, checks, fails, stats = run_step(ex, dut, args.batches)
    print(" ".join(f"{k}={v}" for k, v in summary.items() if k != "_"))
    for name, (n, err) in checks.items():
        print(f"  {name:15} n={n:<8} err={err}")
    for line in fails:
        print("  " + line)
    cols = dut_columns(args, stats)
    if cols:
        print("  " + " ".join(f"{k}={v}" for k, v in cols.items()))
    return 0 if valid(summary) and summary.get("errors") == "0" else 1


def cmd_sweep(args):
    ex, dut = prepare(args)
    rows = []
    for value in range(args.start, args.stop + 1, args.step):
        ex.command(f"set {args.param} {value}")
        summary, checks, _, stats = run_step(ex, dut, args.batches)
        row = {args.param: value, "valid": int(valid(summary)), **dut_columns(args, stats)}
        for name, (n, err) in checks.items():
            row[f"{name}_n"] = n
            row[f"{name}_err"] = err
        rows.append(row)
        bad = {k: v[1] for k, v in checks.items() if v[1]}
        dut_text = " ".join(f"{k[4:]}={v}" for k, v in dut_columns(args, stats).items())
        print(f"{args.param}={value:<6} valid={row['valid']} errors={summary.get('errors')} "
              f"{dut_text} {bad or ''}".rstrip(), flush=True)
    write_csv(args.csv, rows)


def cmd_shmoo(args):
    """Error rate of the chosen checks over speed (rows) and sample offset
    after the select (columns)."""
    ex, dut = prepare(args)
    ex.command("set sample_mode 1")
    speeds, offsets = span(args.speeds), span(args.offsets)
    wanted = (args.checks or SHMOO_CHECKS[args.mode]).split(",")
    rows, grid = [], {}
    for speed in speeds:
        ex.command(f"set speed {speed}")
        for off in offsets:
            ex.command(f"set sample_off {off}")
            summary, checks, _, stats = run_step(ex, dut, args.batches)
            n = sum(checks.get(c, (0, 0))[0] for c in wanted)
            err = sum(checks.get(c, (0, 0))[1] for c in wanted)
            rate = err / n if n and valid(summary) else None
            grid[speed, off] = rate
            rows.append({"speed": speed, "sample_off": off, "n": n, "err": err,
                         "valid": int(valid(summary)), **dut_columns(args, stats)})
    after = "the select" if args.mode == "u1401" else "PHI2 rises"
    print(f"error rate of {','.join(wanted)}: rows speed %, columns ns after {after}")
    print("speed " + "".join(f"{o:>5}" for o in offsets))
    for speed in speeds:
        cells = []
        for off in offsets:
            r = grid[speed, off]
            cells.append("    ?" if r is None else "    ." if r == 0 else "    #" if r == 1 else f"{r:5.2f}")
        print(f"{speed:>5} " + "".join(cells))
    print("legend: . no errors, # all wrong, ? invalid run (stall, timeout or overflow)")
    write_csv(args.csv, rows)


def cmd_speeds(args):
    """Errors per check and the DUT's counters at each speed, sampled at the
    latch point (sample mode 0)."""
    ex, dut = prepare(args)
    rows = []
    for speed in [int(x) for x in args.speeds.split(",")]:
        ex.command(f"set speed {speed}")
        summary, checks, _, stats = run_step(ex, dut, args.batches)
        row = {"speed": speed, "valid": int(valid(summary)), "cycles": int(summary.get("cycles", 0)),
               "errors": int(summary.get("errors", 0)), **dut_columns(args, stats)}
        for name, (n, err) in checks.items():
            row[f"{name}_n"] = n
            row[f"{name}_err"] = err
        rows.append(row)
        bad = {k: f"{v[1]}/{v[0]}" for k, v in checks.items() if v[1]}
        dut_text = " ".join(f"{k[4:]}={v}" for k, v in dut_columns(args, stats).items())
        print(f"speed={speed:<4} valid={row['valid']} cycles={row['cycles']} errors={row['errors']} "
              f"{dut_text} {bad or ''}".rstrip(), flush=True)
    write_csv(args.csv, rows)
    return 0 if all(r["valid"] and not r["errors"] for r in rows) else 1


def cmd_outputs(args):
    """How fast a CIA controller's output pins follow: the part of the
    changes that the pins do not show yet, by the time after the fall of
    PHI2 that ends the cycle of the write or the timer underflow."""
    if args.mode != "cia":
        sys.exit("bench.py outputs: --mode cia only")
    if not args.dut:
        sys.exit("bench.py outputs: needs --dut, for the controller's pins")
    ex, dut = prepare(args)
    half = next(int(f["half_ns"]) for f in map(fields, ex.command("get")) if "half_ns" in f)
    ex.command("set sample_mode 1")
    rows, ok = [], True
    for speed in [int(x) for x in args.speeds.split(",")]:
        ex.command(f"set speed {speed}")
        print(f"speed {speed} %: changes not there yet, by ns after PHI2 falls")
        print(f"{'ns':>6} " + " ".join(f"{c:>12}" for c in OUTPUT_CHECKS))
        for t in span(args.times):
            # sample_off counts from the rise of PHI2, half a cycle later.
            ex.command(f"set sample_off {round(t - half * 100 / speed)}")
            summary, checks, _, stats = run_step(ex, dut, f"{args.batches} {args.seed_run}")
            row = {"speed": speed, "ns": t, "valid": int(valid(summary)), **dut_columns(args, stats)}
            cells = []
            for name in OUTPUT_CHECKS:
                n, err = checks.get(name, (0, 0))
                row[f"{name}_n"], row[f"{name}_late"] = n, err
                cells.append(f"{f'{err}/{n}' if n else '-':>12}")
            rows.append(row)
            ok = ok and row["valid"]
            print(f"{t:>6} " + " ".join(cells) + ("" if row["valid"] else "  invalid run"), flush=True)
    write_csv(args.csv, rows)
    return 0 if ok else 1


def cmd_tod(args):
    """A CIA controller's TOD reference from its crystal (#157): for each
    rate, the mean period between the edges by the controller's own clock
    (`stats`), which must be exactly 1/50 or 1/60 s, while the exerciser runs
    traffic. Its model knows nothing of these edges, so this command does not
    count errors: a batch is too short (under 1 ms) to see one anyway."""
    if args.mode != "cia" or not args.dut:
        sys.exit("bench.py tod: --mode cia with --dut only")
    ex, dut = prepare(args)
    ex.command("set cia_tod 0")

    def stats():
        f = fields(dut.command("stats", until=("stats",))[-1])
        return {k: int(f[k]) for k in ("tod_edges", "tod_last_us", "cycles")}

    ok = True
    for hz in [int(x) for x in args.hz.split(",")]:
        dut.command(f"tod {hz}")
        time.sleep(0.2)
        a = stats()
        t_end, batch = time.time() + args.seconds, args.seed_run
        while time.time() < t_end:
            ex.command(f"run 1 {batch}")
            batch += 1
        b = stats()
        n = b["tod_edges"] - a["tod_edges"]
        period = ((b["tod_last_us"] - a["tod_last_us"]) & 0xFFFFFFFF) / n if n else 0.0  # 32-bit us
        good = n > 0 and abs(period - 1e6 / hz) < 0.05
        ok = ok and good
        print(f"tod {hz} Hz: {n} edges, period {period:.3f} us (exactly {1e6 / hz:.3f}); "
              f"{batch - args.seed_run} batches, "
              f"{b['cycles'] - a['cycles']} cycles{'' if good else '  FAIL'}", flush=True)
    dut.command("tod pin")
    return 0 if ok else 1


def key_sets(n, seed):
    """Key sets for CIA 1's matrix (bit 8 * column + row): single keys, keys
    in one column or row, the three corners of a rectangle (ghosting), rows 6
    and 7 (PB6 and PB7 are timer outputs too), and random sets, from sparse
    to all keys."""
    rng = random.Random(seed)

    def key(c, r):
        return 1 << (8 * c + r)

    fixed = [key(0, 1),                                  # RETURN
             key(7, 7) | key(1, 7),                      # RUN/STOP, left Shift
             key(0, 0) | key(0, 1) | key(1, 0),          # ghost at (1, 1)
             sum(key(c, 6) | key(c, 7) for c in range(8)),
             (1 << 64) - 1]
    sets = fixed[:n]
    while len(sets) < n:
        kind = rng.randrange(5)
        if kind == 0:
            k = key(rng.randrange(8), rng.randrange(8))
        elif kind == 1:
            c = rng.randrange(8)
            k = sum(key(c, r) for r in rng.sample(range(8), rng.randint(2, 4)))
        elif kind == 2:
            r = rng.randrange(8)
            k = sum(key(c, r) for c in rng.sample(range(8), rng.randint(2, 4)))
        elif kind == 3:
            c1, c2 = rng.sample(range(8), 2)
            r1, r2 = rng.sample(range(8), 2)
            k = key(c1, r1) | key(c1, r2) | key(c2, r1)
        else:
            k = rng.getrandbits(64)
            for _ in range(rng.randrange(4)):
                k &= rng.getrandbits(64)
        sets.append(k)
    return sets


def set_keys(ex, dut, keys):
    """Gives CIA 1 and the exerciser's model the same keys. The DUT takes
    them at its next cycle; if it still waits for one with the last keys, a
    batch gives it that."""
    try:
        dut.command(f"keys {keys:016x}", until=("keys",))
    except RuntimeError as e:
        if "wait for PHI2" not in str(e):
            raise
        ex.command("run 1 1")
        dut.command(f"keys {keys:016x}", until=("keys",))
    ex.command(f"set cia_keys_lo {keys & 0xFFFFFFFF:#x}")
    ex.command(f"set cia_keys_hi {keys >> 32:#x}")


def cmd_keys(args):
    """CIA 1's keyboard matrix (#183): sets keys on the DUT (`keys`) and in
    the exerciser's model, then runs traffic with the joystick lines pulled
    low in some batches, and checks every read of PRA and PRB and every
    port pin, as `run` does. Each key set gets the same batch seeds."""
    if args.mode != "cia" or not args.dut:
        sys.exit("bench.py keys: --mode cia with --dut only")
    ex, dut = prepare(args)
    if fields(dut.command("info", until=("info",))[-1]).get("firmware") != "cia1-bench":
        sys.exit("bench.py keys: the DUT must run the CIA 1 bench build")
    ok, total = True, {}
    for speed in [int(x) for x in args.speeds.split(",")]:
        ex.command(f"set speed {speed}")
        bad = 0
        for i, k in enumerate(key_sets(args.sets, args.seed_run)):
            set_keys(ex, dut, k)
            summary, checks, fails, stats = run_step(ex, dut, f"{args.batches} {args.seed_run}")
            errors = int(summary.get("errors", 0))
            for name, (n, err) in checks.items():
                tn, te = total.get(name, (0, 0))
                total[name] = (tn + n, te + err)
            if errors or not valid(summary):
                bad += 1
                ok = False
                print(f"speed {speed} % keys {k:016x}: {errors} errors"
                      f"{'' if valid(summary) else ', invalid run'}", flush=True)
                for line in fails[:3]:
                    print("  " + line)
        print(f"speed {speed} %: {bad} of {args.sets} key sets with errors, {args.batches} batches each",
              flush=True)
    set_keys(ex, dut, 0)
    print("checks " + " ".join(f"{name}={err}/{n}" for name, (n, err) in sorted(total.items())))
    return 0 if ok else 1


def cmd_drive(args):
    """A fast loader and a disk drive on CIA 2's serial bus (#184): in every
    batch the C64 receives bytes two bits at a time on CLK and DATA, which
    the drive sets at its own 1 MHz, and CLK and DATA follow the C64's own
    pulls on the bus too (exerciser/cia_drive.h). Runs the same batches at
    each speed; prints the errors of each check."""
    if args.mode != "cia" or not args.dut:
        sys.exit("bench.py drive: --mode cia with --dut only")
    ex, dut = prepare(args)
    firmware = fields(dut.command("info", until=("info",))[-1]).get("firmware", "")
    if firmware != "cia2-bench":
        sys.exit(f"bench.py drive: needs CIA 2's bench build on the DUT, not {firmware or 'unknown firmware'}")
    ex.command(f"set cia_drive {args.percent}")
    rows = []
    for speed in [int(x) for x in args.speeds.split(",")]:
        ex.command(f"set speed {speed}")
        summary, checks, fails, stats = run_step(ex, dut, f"{args.batches} {args.seed_run}")
        row = {"speed": speed, "valid": int(valid(summary)), "errors": int(summary.get("errors", 0)),
               **dut_columns(args, stats)}
        for name, (n, err) in checks.items():
            row[f"{name}_n"] = n
            row[f"{name}_err"] = err
        rows.append(row)
        port = checks.get("cia_port", (0, 0))
        bad = {k: f"{v[1]}/{v[0]}" for k, v in checks.items() if v[1] and k != "cia_port"}
        print(f"speed={speed:<4} valid={row['valid']} cia_port={port[1]}/{port[0]} {bad or ''}".rstrip(), flush=True)
        for line in fails[:args.show]:
            print("  " + line)
    ex.command("set cia_drive 0")
    write_csv(args.csv, rows)
    return 0 if all(r["valid"] and not r["errors"] for r in rows) else 1


def cmd_pins(args):
    """Port lines that change in a batch (#184): the exerciser pulls a line
    low or lets it go in `cia_pins` percent of the cycles, `cia_pin_at` ns
    before PHI2 rises, and a read of PRA or PRB must show every change made
    `cia_pin_setup` ns or more before the rise (the 6526's T_PS). Runs the
    same batches at each speed and time; prints the errors of each check."""
    if args.mode != "cia" or not args.dut:
        sys.exit("bench.py pins: --mode cia with --dut only")
    ex, dut = prepare(args)
    ex.command(f"set cia_pins {args.percent}")
    rows = []
    for speed in [int(x) for x in args.speeds.split(",")]:
        ex.command(f"set speed {speed}")
        for at in [int(x) for x in args.times.split(",")]:
            ex.command(f"set cia_pin_at {at}")
            summary, checks, fails, stats = run_step(ex, dut, f"{args.batches} {args.seed_run}")
            row = {"speed": speed, "at": at, "valid": int(valid(summary)),
                   "errors": int(summary.get("errors", 0)), **dut_columns(args, stats)}
            for name, (n, err) in checks.items():
                row[f"{name}_n"] = n
                row[f"{name}_err"] = err
            rows.append(row)
            port = checks.get("cia_port", (0, 0))
            bad = {k: f"{v[1]}/{v[0]}" for k, v in checks.items() if v[1] and k != "cia_port"}
            print(f"speed={speed:<4} at={'random' if at < 0 else at:<6} valid={row['valid']} "
                  f"cia_port={port[1]}/{port[0]} {bad or ''}".rstrip(), flush=True)
            for line in fails[:args.show]:
                print("  " + line)
    ex.command("set cia_pins 0")
    write_csv(args.csv, rows)
    return 0 if all(r["valid"] and not r["errors"] for r in rows) else 1


# `hold`: the DUT's `watch` settings, and whether core 0 must stay on the pins.
HOLD_WATCH = (("1000000 1000000", "leaves every second, as the board build before #385", False),
              ("1000 1000000", "leaves every ms", False),
              ("1000000 1000000 stay", "checks PHI2 every second and stays, as the board build", True))


def cmd_hold(args):
    """Core 0 and the port pins while PHI2 runs for longer than a second
    (#385): the exerciser plays one batch again and again with port lines that
    change, as `pins`, with pauses too short for the DUT to see, and the DUT
    leaves the pins every second, every millisecond, or not at all. Prints
    the late reads and the DUT's `away` (the most clocks between two looks at
    the pins; only in a build with DEFS=CIA_BUS_AWAY=1). Fails if there are
    errors, or `away` is above --max-away, in the setting that stays."""
    if args.mode != "cia" or not args.dut:
        sys.exit("bench.py hold: --mode cia with --dut only")
    ex, dut = prepare(args)
    ex.command(f"set cia_pins {args.percent}")
    ex.command(f"set cia_pin_at {args.at}")
    ex.command(f"set speed {args.speed}")
    rows = []
    good = True
    for watch, what, stays in HOLD_WATCH:
        answer = fields(dut.command(f"watch {watch}", until=("watch",))[-1])
        if "stay" not in answer:
            sys.exit("bench.py hold: the DUT's firmware has no `watch ... stay` (#385)")
        row = {"watch": watch, "valid": 1, "rounds": 0, "reads": 0, "late": 0, "errors": 0, "max_gap_us": 0, "away": 0}
        for seed in range(args.seed_run, args.seed_run + args.seeds):
            dut.command("clear")
            lines = ex.command(f"hold {args.ms} {seed}")
            stats = fields(dut.command("stats", until=("stats",))[-1])
            held = next(f for f in map(fields, lines) if f["_"] == "hold")
            last = next(f for f in map(fields, lines) if f["_"] == "result")
            row["valid"] &= int(held["valid"]) & valid(last)
            for k in ("rounds", "reads", "late"):
                row[k] += int(held[k])
            row["errors"] += int(last["errors"])
            row["max_gap_us"] = max(row["max_gap_us"], int(held["max_gap_us"]))
            row["away"] = max(row["away"], int(stats["away"]))
        rows.append(row)
        ok = bool(row["valid"] and row["reads"])
        if stays:
            ok = ok and not row["late"] and not row["errors"] and 0 < row["away"] <= args.max_away
        good = good and ok
        print(f"watch {watch:<21} valid={row['valid']} late={row['late']}/{row['reads']} errors={row['errors']} "
              f"away={row['away']} max_gap_us={row['max_gap_us']}  {what}{'' if ok else '  FAIL'}", flush=True)
    dut.command("watch 1000000 1000000", until=("watch",))
    ex.command("set cia_pins 0")
    if not any(r["away"] for r in rows):
        print("away: not measured, the DUT needs a build with DEFS=CIA_BUS_AWAY=1")
    write_csv(args.csv, rows)
    return 0 if good else 1


def cmd_restore(args):
    """CIA 1's RESTORE (#92, #183): `restore` on the DUT pulls ~NMI (GPIO27)
    low once, which the exerciser times; it must be about 20 us, the length
    of the original one-shot's pulse. Then with ~NMI held low by the
    exerciser, as by another source: the DUT must refuse."""
    if args.mode != "cia" or not args.dut:
        sys.exit("bench.py restore: --mode cia with --dut only")
    ex, dut = prepare(args)
    nmi = 27
    lengths = []
    for _ in range(args.presses):
        ex.command(f"pulse {nmi} 1000", until=("armed",))
        time.sleep(0.05)  # the exerciser waits 10 ms before it looks
        dut.command("restore")
        line = _read_until(ex, "pulse")
        f = fields(line)
        if "low_ns" not in f:
            print(f"restore: {line}")
            return 1
        lengths.append(int(f["low_ns"]))
    good = all(18000 <= x <= 22000 for x in lengths)
    print(f"restore: {len(lengths)} presses, ~NMI low {min(lengths)} to {max(lengths)} ns"
          f"{'' if good else '  FAIL (18 to 22 us)'}")
    ex.command(f"pull {1 << nmi:x}")
    try:
        dut.command("restore")
        refused = False
    except RuntimeError:
        refused = True
    ex.command("pull 0")
    print(f"restore with ~NMI held low: {'refused' if refused else 'pulsed  FAIL'}")
    return 0 if good and refused else 1


def _read_until(port, word):
    """Reads lines from `port` up to one that starts with `word`."""
    while True:
        raw = port.s.readline()
        if not raw:
            raise TimeoutError(f"no {word!r} line")
        text = raw.decode(errors="replace").strip()
        if text.split(" ", 1)[0] == word or text.startswith("error"):
            return text


def cmd_cal(args):
    u1401_only(args)
    ex = Port(args.ex)
    for line in ex.command(f"cal {args.out} {args.inp} {args.start} {args.stop} {args.reps}")[:-1]:
        print(line)


# Default checks of `shmoo`, per mode.
SHMOO_CHECKS = {"u1401": "ram_read,ram_readback,vic_ram,cacc_ram",
                "cia": "cia_reg,cia_timer,cia_tod,cia_icr"}


# Checks of `outputs`: port lines, CIA 2's serial bus outputs, ~PC, CNT and SP.
OUTPUT_CHECKS = ("cia_out", "cia_serial", "cia_pc", "cia_sp", "cia_bank")

# Trace columns: name, GPIO, active low. Exerciser outputs come from `out`,
# the DUT's pins from the samples (rx0: GPIO0 to 15, rx1: GPIO32 to 47).
TRACE_OUT = [("PHI2", 46, False), ("AEC", 35, False), ("~CAS", 47, True), ("~CASRAM", 24, True),
             ("~BASIC", 25, True), ("~KERNAL", 26, True), ("~CHAROM", 27, True),
             ("~COLORAM", 28, True), ("R/~W", 29, False), ("GR/~W", 32, False)]
SELECT_OF = {"ram_read": 24, "ram_readback": 24, "release": 24, "vic_ram": 24, "cacc_ram": 24,
             "basic": 25, "kernal": 26, "char": 27, "vic_char": 27,
             "color_read": 28, "color_readback": 28}
D_MASK = {"color_read": 0x0F, "color_readback": 0x0F}


def parse_trace(lines):
    rows = []
    for line in lines:
        f = fields(line)
        if f["_"] != "trace":
            continue
        rows.append({"tick": int(f["tick"]), "cycle": int(f["cycle"]), "out": int(f["out"], 16),
                     "d": int(f["d"], 16), "rx0": int(f["rx0"], 16), "rx1": int(f["rx1"], 16),
                     "kind": f["kind"], "addr": int(f["addr"], 16), "exp_d": int(f["exp_d"], 16),
                     "exp_c": int(f["exp_c"], 16)})
    return rows


def answer_times(rows, skew, hold=2):
    """For each checked read: when its select fell and rose (as the pins saw
    them, `skew` clocks after the exerciser set them), when D first held the
    expected value for `hold` entries in a row while the select was low or
    just after, and when the DUT's GPIO44 and GPIO45 were first high."""
    out = []
    for i, r in enumerate(rows):
        gpio = SELECT_OF.get(r["kind"])
        if gpio is None:
            continue
        kf = None
        for k in range(i, 0, -1):
            if not (rows[k]["out"] >> gpio) & 1 and (rows[k - 1]["out"] >> gpio) & 1:
                kf = k
                break
        if kf is None:
            continue
        kr = next((k for k in range(kf, len(rows)) if (rows[k]["out"] >> gpio) & 1), len(rows) - 1)
        fall, rise = rows[kf]["tick"] + skew, rows[kr]["tick"] + skew
        mask = D_MASK.get(r["kind"], 0xFF)
        window = [k for k in range(kf, len(rows)) if rows[k]["tick"] >= fall and rows[k]["tick"] <= rise + 2 * skew]
        answer = None
        for n, k in enumerate(window):
            if all(not ((rows[m]["rx0"] ^ r["exp_d"]) & mask) for m in window[n:n + hold]):
                answer = rows[k]["tick"]
                break
        first = lambda bit: next((rows[k]["tick"] for k in window if (rows[k]["rx1"] >> bit) & 1), None)
        out.append({"cycle": r["cycle"], "kind": r["kind"], "addr": r["addr"], "fall": fall, "rise": rise,
                    "sample": r["tick"], "answer": answer, "g44": first(12), "g45": first(13),
                    "ok": not ((r["rx0"] ^ r["exp_d"]) & mask)})
    return out


def cmd_trace(args):
    u1401_only(args)
    ex, dut = prepare(args)
    hz = int(fields(ex.command("info", until=("info",))[-1])["sys_hz"])
    ns = 1e9 / hz
    if dut:
        print(dut.command("info", until=("info",))[-1])
    # The same batch with the sample phase shifted by one clock per pass;
    # merged, the passes give one sample per clock.
    passes = args.passes if args.passes else args.step
    rows, bad = [], 0
    for phase in range(passes):
        lines = ex.command(f"trace {args.cycles} {args.step} {phase % args.step} {args.seed_run}")
        for line in lines:
            f = fields(line)
            if f["_"] == "result" and not valid(f):
                bad += 1
                print(line)
            if f["_"] == "fail" and phase == 0:
                print(line)
        rows += parse_trace(lines)
    if bad:
        print(f"{bad} of {passes} passes stalled; their samples are not valid")
    rows.sort(key=lambda r: r["tick"])
    dedup = []
    for r in rows:
        if dedup and dedup[-1]["tick"] == r["tick"]:
            if r["kind"] != "-":
                dedup[-1] = r  # a checked sample is the same in every pass
            continue
        dedup.append(r)
    rows = dedup
    if not rows:
        print("no trace entries (stall or timeout?)")
        return 1
    t0 = rows[0]["tick"]
    if args.csv:
        write_csv(args.csv, [dict(r, ns=round((r["tick"] - t0) * ns, 1)) for r in rows])

    # Exerciser outputs are shown `skew` clocks late, as the pins see them.
    ticks = [r["tick"] for r in rows]
    names = [n for n, _, _ in TRACE_OUT]
    head = f"{'ns':>7} {'cyc':>3} " + " ".join(f"{n:>{max(len(n), 1)}}" for n in names)
    head += "   exD  dir |  D  COL G44 G45 | sample"
    print(head)
    last = None
    for r in rows:
        k = bisect.bisect_right(ticks, r["tick"] - args.skew) - 1
        o = rows[k] if k >= 0 else rows[0]
        outs = [(o["out"] >> g) & 1 for _, g, _ in TRACE_OUT]
        exd, exdir = o["d"] & 0xFF, o["d"] >> 8
        din, col = r["rx0"] & 0xFF, (r["rx1"] >> 4) & 0xF
        g44, g45 = (r["rx1"] >> 12) & 1, (r["rx1"] >> 13) & 1
        state = (tuple(outs), exd if exdir else None, exdir, din, col, g44, g45)
        checked = r["kind"] != "-"
        if not args.all and state == last and not checked:
            continue
        last = state
        line = f"{(r['tick'] - t0) * ns:7.0f} {r['cycle']:3} "
        line += " ".join(f"{v:>{len(n)}}" for v, n in zip(outs, names))
        line += f"   {exd:02x}   {exdir:02x} | {din:02x}  {col:x}   {g44}   {g45} |"
        if checked:
            mask = D_MASK.get(r["kind"], 0xFF)
            good = not ((din ^ r["exp_d"]) & mask)
            line += f" {r['kind']} {r['addr']:04x} exp {r['exp_d']:02x} {'ok' if good else 'BAD'}"
        print(line)

    print()
    print("reads, in ns after the select fell at the pins (- = not seen while it was low):")
    print(f"  {'cycle':>5} {'check':<15} {'addr':4} {'low for':>7} {'answer':>6} {'gpio44':>6} {'gpio45':>6} "
          f"{'sample':>6}")
    fmt = lambda t, a: f"{(t - a['fall']) * ns:6.0f}" if t is not None else f"{'-':>6}"
    for a in answer_times(rows, args.skew):
        print(f"  {a['cycle']:5} {a['kind']:<15} {a['addr']:04x} {(a['rise'] - a['fall']) * ns:7.0f} "
              f"{fmt(a['answer'], a)} {fmt(a['g44'], a)} {fmt(a['g45'], a)} {fmt(a['sample'], a)} "
              f"{'ok' if a['ok'] else 'BAD'}")


# Access types for `timings`: the check, and the half-cycle kinds that make
# it (refresh and idle halves fill the rest).
TIMING_KINDS = [
    ("ram_read", {"w_ram_r": 4}),
    ("ram_readback", {"w_ram_w": 2, "w_readback": 2}),
    ("basic", {"w_basic": 4}),
    ("kernal", {"w_kernal": 4}),
    ("char", {"w_char": 4}),
    ("color_read", {"w_col_r": 4}),
    ("color_readback", {"w_col_w": 2, "w_readback": 2}),
    ("vic_ram", {"w_v_ram": 4}),
    ("vic_char", {"w_v_char": 4}),
    ("cacc_ram", {"w_cacc": 4}),
    ("cacc_color", {"w_cacc": 4}),
]
WEIGHTS = ["w_v_refresh", "w_v_ram", "w_v_char", "w_ram_r", "w_ram_w", "w_basic", "w_kernal", "w_char",
           "w_col_r", "w_col_w", "w_idle", "w_release", "w_readback", "w_cacc"]


def cmd_timings(args):
    """Per access type: the sample offset after the select from which reads
    pass (minus the calibration), and pass or fail at the latch point."""
    u1401_only(args)
    ex, dut = prepare(args)
    offsets = span(args.offsets)
    speeds = span(args.speeds)
    rows = []

    def run_check(check, batches):
        _, checks, _, _ = run_step(ex, dut, batches)
        return checks.get(check, (0, 0))

    for check, weights in TIMING_KINDS:
        if args.only and check not in args.only.split(","):
            continue
        ex.command("ntsc" if args.ntsc else "pal")
        apply_sets(ex, args.set)
        for w in WEIGHTS:
            ex.command(f"set {w} {weights.get(w, 1 if w in ('w_v_refresh', 'w_idle') else 0)}")
        if check == "vic_char":
            ex.command("set bank 0")  # the character ROM is in banks 0 and 2
        ex.command("set sample_mode 1")
        results = []
        for off in offsets:
            ex.command(f"set sample_off {off}")
            n, err = run_check(check, args.batches)
            if n:
                results.append((off, n, err))
        # The first window with fewer errors than --max-rate: reads pass from
        # its start until the DUT lets go after the select rises.
        ok = lambda n, e: e <= n * args.max_rate
        first_ok = next((o for o, n, e in results if ok(n, e)), None)
        last_err = max((o for o, n, e in results if not ok(n, e) and (first_ok is None or o < first_ok)),
                       default=None)
        ok_until, win_n, win_err = None, 0, 0
        if first_ok is not None:
            for o, n, e in results:
                if o >= first_ok:
                    if not ok(n, e):
                        break
                    ok_until, win_n, win_err = o, win_n + n, win_err + e
        ex.command("set sample_mode 0")
        latch = []
        for sp in speeds:
            ex.command(f"set speed {sp}")
            n, err = run_check(check, args.batches)
            latch.append((sp, n, err))
        ex.command("set speed 100")
        cal = args.cal_ns
        row = {"check": check,
               "errors_until": None if last_err is None else last_err - cal,
               "ok_from": None if first_ok is None else first_ok - cal,
               "ok_until": None if ok_until is None else ok_until - cal,
               "window_errors": f"{win_err}/{win_n}"}
        for sp, n, err in latch:
            row[f"latch_{sp}"] = f"{err}/{n}"
        rows.append(row)
        print(f"{check:<15} last error {fmt_ns(row['errors_until'])}  error free {fmt_ns(row['ok_from'])} "
              f"to {fmt_ns(row['ok_until'])} ({win_err}/{win_n})  "
              + "  ".join(f"{sp}%:{err}/{n}" for sp, n, err in latch), flush=True)
    write_csv(args.csv, rows)


def fmt_ns(v):
    return f"{v:4d} ns" if v is not None else "   - ns"


def write_csv(path, rows):
    if not path or not rows:
        return
    keys = []
    for row in rows:
        keys += [k for k in row if k not in keys]
    with open(path, "w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=keys)
        w.writeheader()
        w.writerows(rows)
    print(f"wrote {path}")


U301_INPUTS = ("n_cas", "n_loram", "n_hiram", "n_charen", "n_va14", "a15", "a14", "a13", "a12", "ba", "aec",
               "r_w", "n_exrom", "n_game", "va5", "va4", "a8", "a9", "a10", "a11", "n_dma")


# What the routed design can do by itself (glitches.py there says how the list
# is made).
U301_GLITCHES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "hardware", "main-board",
                             "cpld", "ice40", "glitches.txt")
# Added to the design's longest delay for the end of a glitch, in ns: the
# exerciser's pads if --cal was not used, the cables, and one sample.
U301_END_SLACK_NS = 10.0


def u301_glitch_list(path=U301_GLITCHES):
    """{(input, output): {"low", "high", "steps": can it, "last", "span": ns}}"""
    with open(path) as fh:
        rows = [line.split() for line in fh if line.strip() and not line.startswith("#")]
    return {(r["input"], r["output"]): {**{k: r[k] != "0" for k in ("low", "high", "steps")},
                                        "last": float(r["last"]), "span": float(r["span"])}
            for r in (dict(zip(rows[0], row)) for row in rows[1:])}


def u301_glitch_faults(name, f, known, clock_ns):
    """Why the glitches of a `u301 tout` line are faults: a list, empty if the
    design explains all of them."""
    if f["glitch"] == "0":
        return []
    if f["name"] == "n_casram":
        # U1401 starts and ends its accesses with the edges of ~CASRAM, so it
        # has no time at which a pulse is harmless.
        return ["glitch on ~CASRAM"]
    pair = known.get((name, f["name"]))
    faults = [f"{what} the design cannot make" for key, what in
              (("low", "low pulse"), ("high", "high pulse"), ("steps", "extra step"))
              if f[key] != "0" and not (pair and pair[key])]
    if pair:
        # One sample more than the span can cover, and one for the pads.
        most = math.ceil(pair["span"] / clock_ns) + 1
        if int(f["glitch_len"]) > most:
            faults.append(f"glitch of {f['glitch_len']} clocks, at most {most} explained")
        if float(f["glitch_end_ns"]) > pair["last"] + U301_END_SLACK_NS:
            faults.append(f"glitch until {f['glitch_end_ns']} ns, the longest path takes {pair['last']} ns")
    return faults


def cmd_u301(args):
    """The U301 mode of the exerciser (firmware/bench/README.md): the logic
    for every input vector, the heartbeat, and the delay from each input's
    edges to each output that changes. No DUT port: the iCE40 has none."""
    ex = Port(args.ex)
    ex.s.timeout = 900  # an exhaustive pass takes minutes
    ex.command("mode u301")
    info = fields(ex.command("info", until=("info",))[-1])
    hz = int(info["sys_hz"])
    print(f"exerciser at {hz / 1e6:.0f} MHz: {1e9 / hz:.2f} ns per step"
          + ("" if hz >= 300_000_000 else " (build it with FREQ=300 for 3.3 ns)"))
    state = fields(ex.command("u301 state", until=("u301",))[-1])
    print(f"PLA_ENABLE {state['enable']}, heartbeat {state['heartbeat']}")
    enable = "0" if args.expect_disabled else "1"
    if state["enable"] != enable:
        # Low, every output is high and nothing switches: that tests nothing.
        print(f"u301: FAIL: PLA_ENABLE is {state['enable']}, expected {enable} (`enable 1` on the configuration "
              "board, or --expect-disabled to test the disabled state)")
        return 1
    known = u301_glitch_list()
    only = set(args.only.split(",")) if args.only else {"logic", "heartbeat", "timing"}
    ok = True
    if args.cal:
        line = ex.command(f"u301 cal {args.reps}", until=("u301",))[-1]
        print(line)
        if fields(line).get("at_most", "0") != "0":
            print("The wire's edge was there at the first sample already: the calibration is at most this, and "
                  "the delays below may be up to that much too short.")
    elif args.cal_clocks is not None:
        ex.command(f"u301 cal set {args.cal_clocks}")
    if "logic" in only:
        lines = ex.command(f"u301 logic {args.first} {args.vectors} {args.settle}")
        for line in lines[:-1]:
            print(line)
        f = fields(lines[0])
        good = f["errors"] == "0" and f["enable_changed"] == "0" and f["enable"] == enable
        print("logic:", "pass" if good else "FAIL")
        ok &= good
    if "heartbeat" in only:
        f = fields(ex.command(f"u301 heartbeat {args.edges} {args.settle}")[0])
        good = f["bad"] == "0" and int(f["good"]) >= max(1, args.edges // (1 << 20) - 1)
        print(f"heartbeat: {f['changes']} changes in {f['edges']} rising edges of ~CAS, {f['good']} intervals of "
              f"2^20, {f['bad']} others (min {f['min']}, max {f['max']}):", "pass" if good else "FAIL")
        ok &= good
    rows = []
    if "timing" in only:
        explained = 0
        inputs = U301_INPUTS if args.inputs == "all" else args.inputs.split(",")
        print(f"\n{'input':<9} {'output':<10} {'fall ns':>13} {'rise ns':>13} {'n':>8} early late glitch")
        for name in inputs:
            lines = ex.command(f"u301 timing {name} {args.count} {args.seed} {args.window} {args.settle}")
            head = fields(lines[0])
            if head["casram_low"] != "0" or head["enable_changed"] != "0" or head["enable"] != enable:
                ok = False
                print(f"{name}: casram_low={head['casram_low']} enable={head['enable']} "
                      f"enable_changed={head['enable_changed']}: FAIL")
            for line in lines[1:-1]:
                f = fields(line)
                n_f, n_r = int(f["fall_n"]), int(f["rise_n"])
                fall = f"{f['fall_min_ns']}-{f['fall_max_ns']}" if n_f else "-"
                rise = f"{f['rise_min_ns']}-{f['rise_max_ns']}" if n_r else "-"
                faults = u301_glitch_faults(name, f, known, 1e9 / hz)
                if f["late"] != "0":
                    faults.insert(0, "late")
                ok &= not faults
                explained += int(f["glitch"]) if not faults else 0
                note = f"  FAIL: {'; '.join(faults)}" if faults else ""
                if f["glitch"] != "0":
                    note = (f"  ({f['low']} low, {f['high']} high, {f['steps']} steps, up to {f['glitch_len_ns']} ns, "
                            f"over at {f['glitch_end_ns']} ns)") + note
                print(f"{name:<9} {f['name']:<10} {fall:>13} {rise:>13} {n_f + n_r:>8} {f['early']:>5} {f['late']:>4} "
                      f"{f['glitch']:>6}" + note)
                rows.append({"input": name, "output": f["name"], **{k: f[k] for k in (
                    "fall_n", "fall_min", "fall_max", "fall_min_ns", "fall_max_ns", "rise_n", "rise_min", "rise_max",
                    "rise_min_ns", "rise_max_ns", "early", "late", "glitch", "low", "high", "steps", "glitch_len", "glitch_end")}, "cal": head["cal"], "sys_hz": hz})
        print("\nDelays in clocks from the edge less the calibration (cal), first sample at clock 2: "
              "`early` counts edges whose output had changed by then.")
        print(f"{explained} glitches that the design explains (hardware/main-board/cpld/ice40/glitches.txt): "
              "not counted as faults.")
    if args.csv and rows:
        write_csv(args.csv, rows)
    print("u301:", "pass" if ok else "FAIL")
    return 0 if ok else 1


def main():
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--ex", required=True, help="serial port of the exerciser")
    common.add_argument("--dut", help="serial port of the board under test, or `ex` for its console "
                        "through the exerciser (CIA 1 with the USB host)")
    common.add_argument("--mode", choices=("u1401", "cia"), default="u1401",
                        help="exerciser mode: U1401 (#159) or a CIA controller (#182)")
    common.add_argument("--seed", type=int, default=1, help="test pattern seed (fill)")
    common.add_argument("--ntsc", action="store_true", help="NTSC timing instead of PAL")
    common.add_argument("--set", action="append", metavar="NAME=VALUE", help="exerciser parameter")
    common.add_argument("--batches", type=int, default=20)
    common.add_argument("--csv", help="write the results to this file")
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info", parents=[common])
    sub.add_parser("run", parents=[common])
    sp = sub.add_parser("sweep", parents=[common])
    sp.add_argument("param")
    sp.add_argument("start", type=int)
    sp.add_argument("stop", type=int)
    sp.add_argument("step", type=int)
    sh = sub.add_parser("shmoo", parents=[common])
    sh.add_argument("--speeds", default="100:200:10", help="from:to:step, percent")
    sh.add_argument("--offsets", default="40:200:8", help="from:to:step, ns after the select")
    sh.add_argument("--checks", help="comma-separated checks (default: " +
                    "; ".join(f"{m}: {c}" for m, c in SHMOO_CHECKS.items()) + ")")
    cp = sub.add_parser("cal", parents=[common])
    cp.add_argument("out", type=int)
    cp.add_argument("inp", type=int)
    cp.add_argument("start", type=int)
    cp.add_argument("stop", type=int)
    cp.add_argument("--reps", type=int, default=64)
    tm = sub.add_parser("timings", parents=[common])
    tm.add_argument("--offsets", default="0:400:8", help="from:to:step, ns after the select")
    tm.add_argument("--speeds", default="100:150:25", help="from:to:step, percent, at the latch point")
    tm.add_argument("--cal-ns", type=int, default=12, help="calibration offset in ns, subtracted")
    tm.add_argument("--only", help="comma-separated checks")
    tm.add_argument("--max-rate", type=float, default=0.005, help="error rate that still counts as passing")
    sd = sub.add_parser("speeds", parents=[common])
    sd.add_argument("--speeds", default="25,40,60,80,100,110", help="comma-separated, percent")
    op = sub.add_parser("outputs", parents=[common])
    op.add_argument("--speeds", default="100", help="comma-separated, percent")
    op.add_argument("--times", default="200:900:50", help="from:to:step, ns after PHI2 falls")
    op.add_argument("--seed-run", type=int, default=1, help="first batch seed: every step plays the same traffic")
    td = sub.add_parser("tod", parents=[common])
    td.add_argument("--hz", default="50,60", help="comma-separated: 50, 60")
    td.add_argument("--seconds", type=float, default=60, help="per rate")
    td.add_argument("--seed-run", type=int, default=1, help="first batch seed")
    kp = sub.add_parser("keys", parents=[common])
    kp.add_argument("--speeds", default="100,110", help="comma-separated, percent")
    kp.add_argument("--sets", type=int, default=50, help="key sets")
    kp.add_argument("--seed-run", type=int, default=1, help="key sets and first batch seed")
    pp = sub.add_parser("pins", parents=[common])
    pp.add_argument("--speeds", default="100,110", help="comma-separated, percent")
    pp.add_argument("--times", default="450,400,350,-1", help="comma-separated: ns before PHI2 rises, -1 random")
    pp.add_argument("--percent", type=int, default=50, help="cia_pins: percent of cycles with a change")
    pp.add_argument("--seed-run", type=int, default=1, help="first batch seed: every step plays the same traffic")
    pp.add_argument("--show", type=int, default=3, help="failures to print per step")
    dp = sub.add_parser("drive", parents=[common])
    dp.add_argument("--speeds", default="60,100,110", help="comma-separated, percent")
    dp.add_argument("--percent", type=int, default=100, help="cia_drive: percent of batches with the drive")
    dp.add_argument("--seed-run", type=int, default=1, help="first batch seed: every step plays the same traffic")
    dp.add_argument("--show", type=int, default=3, help="failures to print per step")
    hp = sub.add_parser("hold", parents=[common])
    hp.add_argument("--ms", type=int, default=3500, help="length of a run; the DUT checks PHI2 once a second")
    hp.add_argument("--seeds", type=int, default=5, help="batches to hold, one after the other")
    hp.add_argument("--seed-run", type=int, default=1, help="first batch seed")
    hp.add_argument("--speed", type=int, default=100, help="percent; the DUT takes 800 to 1400 cycles per ms")
    hp.add_argument("--at", type=int, default=400, help="cia_pin_at: ns before PHI2 rises, -1 random")
    hp.add_argument("--percent", type=int, default=50, help="cia_pins: percent of cycles with a change")
    hp.add_argument("--max-away", type=int, default=300, help="most clocks away from the pins when core 0 stays")
    rp = sub.add_parser("restore", parents=[common])
    rp.add_argument("--presses", type=int, default=20)
    tp = sub.add_parser("trace", parents=[common])
    tp.add_argument("--cycles", type=int, default=4, help="cycles to trace")
    tp.add_argument("--step", type=int, default=6, help="exerciser clocks between samples in one pass (6 or more)")
    tp.add_argument("--passes", type=int, default=0, help="passes with shifted phase (default: step, one sample per clock)")
    tp.add_argument("--seed-run", type=int, default=1, help="batch seed")
    tp.add_argument("--skew", type=int, default=3, help="calibration offset in exerciser clocks")
    tp.add_argument("--all", action="store_true", help="print every sample, not only changes")
    up = sub.add_parser("u301", help="U301 on its test board (no --dut)")
    up.add_argument("--ex", required=True, help="serial port of the exerciser")
    up.add_argument("--only", help="comma-separated: logic, heartbeat, timing (default: all)")
    up.add_argument("--first", type=lambda x: int(x, 0), default=0, help="logic: first vector")
    up.add_argument("--vectors", type=lambda x: int(x, 0), default=0, help="logic: vectors (0: all 2^21)")
    up.add_argument("--edges", type=int, default=4 << 20, help="heartbeat: rising edges of ~CAS")
    up.add_argument("--inputs", default="all", help="timing: comma-separated inputs, or all")
    up.add_argument("--count", type=int, default=4096,
                    help="timing: settings of the other inputs per input, random (0: all 2^20, in order)")
    up.add_argument("--seed", type=int, default=1, help="timing: seed of the random settings")
    up.add_argument("--window", type=int, default=48, help="timing: clocks sampled after each edge (4 to 64)")
    up.add_argument("--settle", type=int, default=100, help="ns each level is held before a look or an edge")
    up.add_argument("--cal", action="store_true", help="calibrate first, with a wire from GPIO42 to GPIO43")
    up.add_argument("--reps", type=int, default=64, help="cal: edges each way")
    up.add_argument("--cal-clocks", type=int, help="calibration offset in clocks, without the wire")
    up.add_argument("--expect-disabled", action="store_true",
                    help="test with PLA_ENABLE low: every output high (a normal run fails then)")
    up.add_argument("--csv", help="write the timing per input and output to this file")
    args = ap.parse_args()
    handler = {"info": cmd_info, "run": cmd_run, "sweep": cmd_sweep, "shmoo": cmd_shmoo, "cal": cmd_cal,
               "trace": cmd_trace, "timings": cmd_timings, "speeds": cmd_speeds,
               "outputs": cmd_outputs, "tod": cmd_tod, "keys": cmd_keys, "restore": cmd_restore, "hold": cmd_hold,
               "pins": cmd_pins, "drive": cmd_drive, "u301": cmd_u301}
    return handler[args.cmd](args) or 0


if __name__ == "__main__":
    sys.exit(main())
