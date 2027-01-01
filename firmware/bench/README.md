# U1401 bench test

The bench test of #159 runs the RAM and ROM controller firmware (U1401,
[`../u1401`](../u1401)) against a bus exerciser on a second board, before the
6510, the VIC-II, the CPLD or the PCB exist. U1401 is risk 1 in the risk
register (#113).

- **Board under test (DUT):** an RP2350B board running the U1401 firmware,
  with U1401's pin map (main-board README, RAM and ROM replacement, Pins).
- **Exerciser:** a second RP2350B board that plays the 6510, the VIC-II and
  the CPLD, and checks the data that comes back.
- **Host:** [`tools/bench/bench.py`](../../tools/bench/bench.py) runs the
  tests and sweeps over USB serial.

The same exerciser also tests the CIA controllers (U1501, U1601, #182) in
its CIA mode, and the iCE40 that replaces the PLA (U301) on its test board in
its U301 mode: see [CIA mode](#cia-mode) and [U301 mode](#u301-mode) below.
The rest of this page, up to those sections, is about U1401.

## Boards

Both boards need an RP2354B or RP2350B with:

- all 48 GPIOs on headers, ideally in GPIO order with ground pins in
  between, so that one straight ribbon cable connects the two boards;
- USB and a 12 MHz crystal, for uploads and the serial commands. A blank
  RP2354B starts the USB bootloader by itself; a BOOTSEL button or pads
  recover a board whose firmware hangs, and a RUN button or pad resets it;
- no PSRAM: the RP2350's PSRAM chip select can only be GPIO0, GPIO8, GPIO19
  or GPIO47, and U1401 uses all four;
- nothing else on the GPIOs, such as LEDs or buttons.

`firmware/build.sh` builds for an RP2354B board by default (`BOARD=rp2354b`:
the generic RP2350 target with the RP2350B and 2 MB of flash, as U1401).
`BOARD=weact` builds for the WeAct Studio RP2350B core board instead; on that
board the LED is on GP25 (`~BASIC`, a small load) and the user button on GP23
(`A15`, do not press it during a test).

A Raspberry Pi Pico 2 does not work: its RP2350A has 30 GPIOs, and only 26
reach the headers. A spare Pico 2 can run a logic analyser firmware, for
example [LogicAnalyzer](https://github.com/gusmanb/logicanalyzer).

## Wiring

Every signal runs from GPIOn on one board to GPIOn on the other; there is no
cross wiring. All 48 GPIOs may be connected straight through, so with the
same header order on both boards one ribbon cable does it. Keep the cable or
jumpers short (under 10 cm) and connect at least six grounds. Power each
board from its own USB port; do not connect `3V3` or `VBUS` between them.

| GPIO | Signal | Direction | Notes |
| ---- | ------ | --------- | ----- |
| 0 to 7 | D0 to D7 | both | 330 Ohm in series |
| 8 to 23 | A0 to A15 | exerciser to DUT | |
| 24 to 28 | `~CASRAM`, `~BASIC`, `~KERNAL`, `~CHAROM`, `~COLORAM` | exerciser to DUT | |
| 29 | `R/~W` | exerciser to DUT | |
| 30, 31 | `VA4`, `VA5` | exerciser to DUT | |
| 32 | `GR/~W` | exerciser to DUT | |
| 33, 34 | `~VA14`, `~VA15` | exerciser to DUT | |
| 35 | `AEC` | exerciser to DUT | |
| 36 to 39 | `COLORD0` to `COLORD3` | DUT to exerciser | 330 Ohm in series |
| 40 to 43 | | | Unused: inputs without pulls on both boards. On the exerciser, GPIO42 and GPIO43 are the sense inputs of the release check; in CIA mode they can be the console UART of CIA 1's USB host build (`dut`) |
| 44 | | | Unused: an input on both boards |
| 45 | | | DUT heartbeat output. The exerciser leaves it an input unless `mark on` |
| 46, 47 | `PHI2`, `~CAS` | exerciser to DUT | |

The 330 Ohm resistors keep both boards safe if both drive a data line at
once. They slow the edges by a few nanoseconds. With a ribbon cable, put
them on a small interposer between two cables, at the exerciser end.

**Release check (optional):** connect the DUT side of the D0 resistor to
exerciser GPIO42 and the DUT side of the D7 resistor to exerciser GPIO43,
then set `w_release` above 0. After each such read the exerciser drives the
inverse data right after the select rises, and these two wires show whether
the DUT still holds the bus. On an interposer, take GPIO42 and GPIO43 from
the exerciser's cable to these taps only, not on to the DUT.

**Logic analyser trigger:** `mark on` makes exerciser GPIO45 high during
each batch. Only use it when GPIO45 is not connected to the DUT, whose
heartbeat LED output is on that pin.

## Running

1. Build and upload (see [../README.md](../README.md)):
   `firmware/build.sh u1401 <DUT port>` and
   `firmware/build.sh exerciser <exerciser port>`.
2. **Calibrate the exerciser** with the DUT disconnected. Jumper exerciser
   GPIO47 (`~CAS`, an output of PIO1) to GPIO0 (read by PIO0) and to GPIO36
   (read by PIO1), then:

   ```sh
   tools/bench/bench.py cal 47 0 -4 12 --ex <port>
   tools/bench/bench.py cal 47 36 -4 12 --ex <port>
   ```

   The first offset with `high` equal to `reps` is the delay from an output
   change to the sampler seeing it, in exerciser clocks. Both should match;
   a difference is a skew between the two PIO blocks.
3. **Smoke test** with both boards wired:
   `tools/bench/bench.py run --ex <port> --dut <port> --batches 100`.
   Expect no errors at the default (PAL) timing.
4. **Latency per access type:** sample earlier and earlier after the select:

   ```sh
   tools/bench/bench.py sweep sample_off 20 200 4 --ex <port> --dut <port> \
       --set sample_mode=1 --csv latency.csv
   ```

   The first offset without errors is the DUT's latency plus the calibration
   offset. The budget for RAM reads is about 135 ns after `~CASRAM` (main
   board README, RAM and ROM replacement, Timing), an estimate; leave about
   20 to 25 ns for the real bus and U1402, which the bench does not have.
5. **Speed against sample point:**

   ```sh
   tools/bench/bench.py shmoo --ex <port> --dut <port> \
       --speeds 100:200:10 --offsets 40:200:8 --csv shmoo.csv
   ```

   The goal is no errors up to about 125 % speed at the real latch points.
6. **Soak:** `run --batches 100000`, at PAL and with `--ntsc`.

7. **Trace,** to see where the time goes:

   ```sh
   TRACE_PINS=1 firmware/build.sh u1401 <DUT port>
   tools/bench/bench.py trace --ex <port> --dut <port> --cycles 8
   ```

   The exerciser samples its inputs (GPIO0 to GPIO15 and GPIO32 to
   GPIO47) every 6 clocks (24 ns) during the first cycles of a batch, on
   top of the checked samples, which keep their timing. `bench.py` prints
   one row each time a signal changes, with the exerciser's outputs shifted
   by the calibration offset (`--skew`, 3 clocks), and then, for each
   read, when the select fell and rose, when D first held the expected
   value, and when the DUT's GPIO44 and GPIO45 were first high. In the
   `TRACE_PINS=1` build GPIO45 is high while the DUT's CPU serves an
   access, so the heartbeat is off. `--passes 6` replays the batch with the sample
   point shifted by one clock per pass, for 4 ns steps; this only lines up
   where the DUT answers the same way every time.

Other parameters to sweep: `d_casram` (`~CAS` to `~CASRAM`, 20 to 35 ns from
the CPLD, #93), `t_col` (column address after `~CAS`, #152), `t_dv` and
`t_dhold` (6510 write data). On the DUT, `sync bypass` skips the input
synchronizer.

8. **Timings of every access type:**

   ```sh
   tools/bench/bench.py timings --ex <port> --dut <port> --batches 3 --csv timings.csv
   ```

   For each access type the exerciser makes only that access (with refresh
   and idle halves in between) and sweeps the sample point after the
   select. It prints the window in which fewer than `--max-rate` (0.5 %) of
   the reads fail, in ns after the select minus the calibration
   (`--cal-ns`, 12), the errors within that window, and the result at the
   latch point (sample mode 0) for each of `--speeds`. U1401 needs about
   300 MHz to pass everything at the latch point
   (`FREQ=300 firmware/build.sh u1401 <port>`); at the rated 150 MHz the
   VIC-II and the reads the CPU serves are too slow. Above 150 MHz the
   firmware runs the core at 1.20 V; `info` shows the setting as `vreg`
   (11 is 1.10 V, 13 is 1.20 V).

9. **VIC-II bank switches (#184):**

   ```sh
   tools/bench/bench.py sweep bank_at 100 220 10 --ex <port> --dut <port> \
       --batches 100 --set bank_switch=20
   ```

   In a fifth of the cycles the bank changes `bank_at` ns after `PHI2`
   falls, as CIA 2 changes it after a write to `$DD00` or `$DD02` in the
   cycle before, and the VIC-II reads in that cycle must come from the new
   bank (about 10,000 switches per step). Measured at 300 MHz: no errors up
   to 160 ns at 100 % PAL and up to 140 ns at 110 % (the VIC-II address
   comes sooner); 7 at 170 ns and 100 %, then more and more.

10. **The bank from the writes (#241, an option):** a U1401 build with
    `DEFS=BUS_BANK_SOURCE=1` takes the bank from the 6510's writes to CIA
    2's PRA and DDRA, which it sees on the bus, instead of from `~VA14` and
    `~VA15`; `BUS_BANK_SOURCE=2` takes it from the pins and also works it out
    from the writes, to compare (`info` shows `bank=pins`, `writes` or
    `compare`; `stats` counts `bank_writes`, `bank_mismatch` and
    `bank_fixes`). Run step 9 with `--set bank_writes=1`; with
    `bank_writes=2` the pins stay low, so that only a build that uses the
    writes passes. `make -C tools/bench/sim` plays both against a model.

## Exerciser commands

| Command | Does |
| ------- | ---- |
| `info` | Clock and seeds |
| `get` | All parameters |
| `set <name> <value>` | One parameter |
| `pal`, `ntsc` | Reset the parameters to PAL or NTSC |
| `fill [seed]` | Reset the memory model to a test pattern (also send it to the DUT) |
| `run [batches] [seed]` | Run batches; prints `result`, a `check` line per check, up to eight `fail` lines, and `end` |
| `cal <out> <in> <from> <to> [reps]` | Calibration, DUT disconnected |
| `trace [cycles] [step] [phase] [seed]` | One batch with extra samples every `step` clocks (default 6; less stalls the DMA) from `phase` on, during its first `cycles` cycles; prints the run report and a `trace` line per sample |
| `mark on\|off` | GPIO45 high during each batch, for a logic analyser; off by default |
| `mode u1401\|cia\|u301` | Bus and checks for U1401 (the default), a CIA controller (see [CIA mode](#cia-mode)) or U301 (see [U301 mode](#u301-mode)); `trace` and `cal` work in U1401 mode only |
| `pulse <gpio> [ms]` | CIA mode: prints `armed`, waits up to `ms` (default 1000) for a low pulse on the pin, and prints its length (`pulse low_ns=`) |
| `hold [ms] [seed]` | CIA mode: one batch again and again for `ms` (default 2500), as one long run of `PHI2` (#385). Prints `hold` with the rounds, the reads of PRA and PRB in all of them (`reads`, `late`) and the longest pause between two (`max_gap_us`; `valid=0` from 50 us on, when the DUT takes the bus for standing still), then the report of the last round |
| `pull <hex>` | CIA mode: holds the port lines in the mask (bit n for GPIOn) low, `pull 0` lets go |
| `dut <line>` | CIA mode: sends the line to the DUT's console UART (GPIO43, from PIO2) and prints its answer (GPIO42), for a DUT whose USB port is a host; see CIA 1's USB host below |
| `i2c <khz> [addr [gap_us [regs\|bulk]]]` | The supervisor's side of the link (#229), on the exerciser's core 1, so it runs during batches: I2C0 on GPIO40 and GPIO41 to the DUT's target at `addr` (default 0x41). `regs`: write SCRATCH, read registers 0x00 to 0x0F; `bulk`: 256-byte writes to SINK, its counters read every 16. `i2c 0` stops, `i2c` alone prints the counters, the times of the writes and reads (min/avg/max us) and the bus at the last timeout (`to_sda`, `to_scl`, and I2C0's status and raw interrupt registers), `i2c clear` clears them |
| `i2c w <addr> <reg> [bytes]`, `i2c r <addr> <reg> [n]` | One write or read (register, repeated start, up to 32 bytes) at 100 kHz, with the traffic stopped |

`result` reports `moved` and `max_move_ns`: one list cannot change its pins
more often than every three clocks (12 ns), so when two edges of different
signals fall closer together the later one moves. Moves of one clock at the
half-cycle boundaries are normal. A run with `tx_stall`, `rx_stall`,
`timeout` or `overflow` is not valid.

## Parameters

Cycle times are in ns and scale with `speed`; chip delays are in ns and do
not. The defaults are PAL (8565): estimates from the datasheets and the
README timing notes, to be replaced by measurements on the prototype (#158).

| Parameter | Default | Meaning |
| --------- | ------- | ------- |
| `half_ns` | 507 | Half cycle (489 NTSC) |
| `t_cas` | 260 | `~CAS` falls, after the half starts |
| `t_addr` | 100 | 6510 address and `R/~W` valid |
| `t_vaddr` | 200 | VIC-II A0 to A11 valid |
| `t_dv` | 200 | 6510 write data valid |
| `t_setup` | 100 | Reader's setup time before the half ends (sample mode 0) |
| `t_cas_rise` | 0 | `~CAS` rises, relative to the end of the half (not scaled) |
| `d_casram` | 25 | `~CAS` to `~CASRAM`, both edges |
| `t_col` | 10 | `~CAS` to the column address on `VA4`, `VA5` |
| `t_pla` | 15 | Address to chip select |
| `t_dhold` | 30 | 6510 write data hold after the half |
| `t_pre_start`, `t_pre_end` | 60, 20 | Precharge of D to the inverse data before a read, so that a late answer cannot pass on the charge left on the bus |
| `t_rel_drive`, `t_rel_sample` | 5, 40 | Release check, after the select rises |
| `sample_mode`, `sample_off` | 0, 100 | 0: sample at the end of the half minus `t_setup`; 1: `sample_off` ns after the select falls |
| `speed` | 100 | Percent of the real cycle rate |
| `cycles` | 512 | Cycles per batch |
| `bank` | 4 | VIC-II bank 0 to 3; 4 picks one per batch |
| `bank_switch` | 0 | Percent of cycles in which the bank changes, as after a write to CIA 2's `$DD00`: the VIC-II reads of that cycle are from the new bank |
| `bank_at` | 100 | ... ns after `PHI2` falls at which `~VA14` and `~VA15` change |
| `bank_writes` | 0 | 1: each bank switch is also a 6510 write to CIA 2's PRA or DDRA (`$DDx0`, `$DDx2`, no select) in the cycle before, the first two cycles of a batch set DDRA and PRA, and an eighth of the RAM writes go to those addresses in RAM; 2: the same, but `~VA14` and `~VA15` stay low; 0: the pins only. For a U1401 build that takes the bank from the writes (see below) |
| `w_*` | | Weights of the half-cycle kinds (`gen.h`) |
| `cia_*` | | CIA mode only, see [CIA mode](#cia-mode) |

## Board under test commands

`info`, `stats`, `clear`, `fill [seed]`, `sync bypass|normal`,
`aecsettle <loops>`, `drive <mA> fast|slow [mask]` (D and COLORD outputs,
2 mA slow by default; the mask picks pins, bits 0 to 7 for D0 to D7 and 8 to
11 for COLORD0 to COLORD3), `peek <addr>`, `regs` (PIO0 state machine
registers), `link [clear]` (the I2C target's counters, #229; also in the CIA
builds, with `link off|on` to stop and start serving it). U1401 also has
`load` (the direct RAM load's state and counters, #97), `loadstress` and
`vicdiff`, for checking that a commit does not disturb the bus loop:

- `loadstress ram [passes]` or `loadstress scratch [passes]` (default
  100, 0 until `loadstress off`) runs passes of 64 KB on core 0, one pass
  per turn of the main loop, so that the console stays free and `bench.py` can run with `--dut` meanwhile.
  `ram` writes every byte of RAM back with its own value (`bus_poke_block`, as a commit copies); a
  6510 write that lands between the read and the write of a byte is lost,
  which a commit never does (it writes the file's bytes, it does not read
  RAM first), so a few errors there are expected. `scratch` makes the same
  memory traffic in the staging buffer and leaves RAM alone: errors with
  `scratch` would mean that core 0's traffic slows core 1. `loadstress`
  alone prints the mode, the passes and the longest pass.
- `loadstress commit [passes]` times whole commits at READY, without a
  supervisor: the file from `$0801` to `$FFFF` in BASIC mode, about 0.35 s
  each. `load` then prints `commit_us` and `copy_us` (the last commit) and
  `commit_us_max` and `copy_us_max`. `copy_us_max` must stay below 8000,
  the quiet time after the KERNAL's interrupt. It changes RAM, so run it
  with the exerciser idle, and `fill` afterwards.
- `vicdiff [repair]` counts the bytes where the VIC-II's copy differs from
  RAM, and with `repair` copies RAM over them.

Run `bench.py` with `--dut` (or `fill` both sides with the same seed
first): without it the exerciser starts from a fresh pattern while U1401
keeps the RAM of the run before, and every byte written since reads as
an error.

## Board under test firmware

The CPU is too slow to sit between the address and the data: every SIO or
PIO register access costs it several clocks. So the reads run in PIO state
machines fed by DMA (`firmware/u1401/bus.pio`):

- PIO1 watches the address bus and hands pointers into tables to DMA,
  which copies the entries into registers of the state machines in PIO0
  that drive D0 to D7: `ram_drive` for `~CASRAM` (the 6510 byte, or one of
  four VIC-II candidates for A12 and A13 picked by `VA4` and `VA5` when
  `~CASRAM` falls) and `char_drive` for `~CHAROM`.
- PIO2 watches the VIC-II bank (`~VA14`, `~VA15`) for the VIC-II table and
  drives COLORD0 to COLORD3 from colour RAM.
- The CPU serves BASIC, KERNAL and colour RAM reads (through `cpu_drive`)
  and all writes, which it also copies into the VIC-II table.

**Glitches.** The DUT's own D and COLORD edges couple into its inputs
through the flat cables. On a 2x10 header the cable alternates between the
rows, so its wires run GPIO0, GPIO10, GPIO1, GPIO11 and so on: A2 to A9
each lie between two D lines, and `~COLORAM` (GPIO28) and `R/~W` (GPIO29)
between COLORD lines. Rising edges then make an input at 0 read as 1 for
a moment. The number of ground wires in the cable made no difference. With
D and COLORD at 12 mA and fast edges:

- a glitched address made the watchers look up a wrong byte, which
  `char_drive` and `colord_out` drive as long as the select (or, for
  COLORD, the cycle) lasts: 4 % of the VIC-II character reads and 0.8 % of
  the colour nibbles were wrong;
- a glitched `~COLORAM` made `ram_drive` take a VIC-II cycle for a 6510
  cycle and drive the 6510 byte: about 0.05 % of the VIC-II RAM reads.

The firmware now tolerates this: the RAM, character and colour watchers
run one program (`watch16`), which looks up a changed address only after a
second sample, about 17 ns later; and `ram_drive` checks `~COLORAM` again
before it takes the 6510 path. With those, every access type the PIO
serves reads clean even at 12 mA with fast edges. The reads and writes
that core 1 serves can still fail there (about 1 in 10,000), so the bench
drives 2 mA with slow edges, at which it reads clean.

On the board, D0 to D7 drive the C64 data bus directly, with the 6510,
the VIC-II, the SID, the CIAs and the expansion port on it, and COLORD0 to
COLORD3 drive the VIC-II: the strength for those loads comes from the
prototype. Its layout should keep D and COLORD away from the address and
select lines, which the flat cables here do not.

PIO0's 32 instructions are all but used (31); PIO1 uses 23. The state
machines in a PIO block share the pin directions, so each lets go as
soon as its select rises.

## CIA mode

`mode cia` turns the exerciser into the 6510 for a CIA controller (#182):
U1501 (CIA 1) or U1601 (CIA 2), which share the bus pins. The board under
test runs the controller's bench build. The checks come from the 6526 model
in [`libraries/Compact64Cia`](../libraries/Compact64Cia), the one the
controllers run; the exerciser keeps its own copy and steps it with the
same accesses and inputs as the DUT, in the same order. So the checks
find faults in the DUT's bus interface and timing, not in the model: the
model itself is tested on the host against Wolfgang Lorenz's test suite
([`tools/cia`](../../tools/cia/README.md)).

**Wiring:** the same straight cable, GPIOn to GPIOn. In CIA mode the
exerciser drives only:

| GPIO | Signal | Notes |
| ---- | ------ | ----- |
| 0 to 7 | D0 to D7 | in phi2 of a write; before a read, a precharge to the inverse of the expected value in phi1 |
| 8 to 11 | A0 to A3 (RS0 to RS3) | |
| 12, 13 | `CNT`, `SP` | only in some batches, see below |
| 18 | TOD | bench only: one pulse per `cia_tod` cycles, instead of the controller's crystal |
| 21 | `~RESET` | low for the first and the last three cycles of a batch |
| 23 | `~FLAG` | |
| 24 to 26 | `PHI2`, `R/~W`, `~CS` | |

Every other pin is an input with its pull-up, since the controllers' port
lines are open drain. With `cia_ports 1` the exerciser also pulls port lines
low, as a joystick does: in half of the batches, a random quarter of them.
`CNT` and `SP` are outputs of the CIA while its serial port is in output mode
(CRA bit 6), so only one side may drive them. In `cia_serial` percent of the
batches the exerciser does, with random edges (at least two cycles apart) and
data, and takes bit 6 out of every write to CRA: this tests the input mode and
the timers that count `CNT`. In the other batches it lets go and checks both
pins, and the controller sees its own `CNT`, which timer B can count. Every
batch ends with a reset, so that the controller has let go before the
exerciser drives the lines.

**Port lines that change (#184):** with `cia_pins` above 0, the port lines
on GPIO32 to GPIO39 (CIA 1: PA0, PA1, PA4 and PB0 to PB4; CIA 2: PB5 to
PB7 and the serial bus inputs PA6 and PA7) do not keep their pulls for the
whole batch. In `cia_pins` percent of the cycles the exerciser pulls one of
them low or lets it go, `cia_pin_at` ns before `PHI2` rises, or at a random
time in the cycle. The first wave list's state machine on PIO1 runs
`wave16od` in CIA mode, which sets levels and directions of GPIO32 to
GPIO39, so the lines stay open drain (and the drive's lines below can be
push-pull). A read of PRA or PRB must show every change made
`cia_pin_setup` ns or more before `PHI2` rises (300 ns, the 6526's port
setup time T_PS); a line that changes after that, until the cycle ends, is
not checked in that read. A released line counts as unknown for
`cia_settle` ns, since the bench's pull-ups are slow, so in effect this
tests pulls, as a joystick or a key makes them. `bench.py pins` runs the
same batches at several times and speeds.

**A drive on the serial bus (#184):** in `cia_drive` percent of the batches
(CIA 2 with `cia_ports 1` and 6510 traffic), the program is a fast loader's
receive loop, and the exerciser plays a disk drive on CLK and DATA
([`exerciser/cia_drive.h`](exerciser/cia_drive.h)). The drive pulls DATA
low while it is busy and lets go when it has a byte. The C64 waits for DATA
high (`BIT $DD00` / `BPL`), pulls ATN, and reads `$DD00` four times at fixed
cycles after that write, shifting the pairs together with `LSR` and `EOR`.
The drive sees ATN in its own wait loop, 0 to 6 of its cycles late, and puts
the byte on CLK and DATA two bits at a time, then pulls DATA again until ATN
is released. Its clock is its own 1 MHz against the C64's 0.985 MHz, so its
edges drift through the C64's cycles. Each batch picks the drive's loop, its
delays and the spacing of the reads; in a quarter of them the reads are
moved by up to half a pair, near the edges, in a quarter timer A's `~NMI`
interrupts the loop, and in half the C64 also pulls CLK after each byte and
reads it back.

CLK and DATA also follow the C64's own pulls, as the bus does: CIA 2's
outputs pull the bus through U1602 and its inputs PA6 and PA7 read it, so a
write to `$DD00` reaches them `cia_bus_ns` after the end of its cycle
(1000 ns: T_PD at most 960 ns, plus U1602). The C64's pulls after a reset,
with PA3 to PA5 inputs held high, hold CLK and DATA low until the program
sets DDRA. These two lines are inputs of the DUT alone, so the exerciser
drives them push-pull, as fast as the bus's 1 kOhm pull-ups; a read must
show every change made `cia_pin_setup` ns before `PHI2` rises, as above.
The host test `tools/cia/test/drive.c` runs the drive and the receive loop
against the 6526 model with the same timing: without NMIs, RDY stalls and
moved reads, every byte arrives, at 100 % and 110 % PAL and on NTSC, so the
reads fall where a working fast loader's would. `bench.py drive` runs the
batches at several speeds.

Both controllers work on the same cable. The second sampler reads GPIO16 to
GPIO47 instead of GPIO32 to GPIO47, for `~IRQ` (GPIO22; CIA 2 drives `~NMI`
there) and the port lines. The pull-up is too slow for `~IRQ` at full speed,
so the bench build of the controller drives it push-pull. The same goes for
`CNT` and `SP`. The controller's commands `irq od` and `serial od` switch
them to open drain, as on the board; with the bench's pull-ups, all traffic
is clean that way up to `speed=40`. A build for the board itself
(`BOARD=rp2354b`) starts with open drain and the TOD reference from its
crystal.

**Driver gate (#276):** the board build also keeps every pin that leads to
the C64 undriven until `PHI2` has run steadily for 50 ms, and releases them
again 2 ms after it stops. It counts core 1's passes, one per cycle, in
windows of 1 ms: 800 to 1400 per ms, at most 32 per ms from one window to
the next. It counts with `~RESET` low too, so that it can open before the
6510 starts. While the gate is open, the watcher checks the rate once a
second, so that noise or a wrong clock on `PHI2`, which look to
the watcher as if `PHI2` ran, close the gate too. It does so without leaving
the port pins (#385, see "Core 0 stays on the pins" below). Only the pads' output
enable overrides change, so the bus loop and the watcher keep their timing.
The bench build starts with the gate open,
because the bench stops `PHI2` between batches. On the bench, the command
`gate [auto|open|closed]` shows the gate and can force it. `gate closed`
leaves every read undriven, and `gate auto` stays closed through the
pauses between batches. The pins are in `board_gate_lo` and `board_gate_hi`
(`firmware/cia/board_cia1.c`, `board_cia2.c`), and the state is at the
symbol `cia_board` for a debug probe, as `u1401_board` is (#262).

`PHI2` comes from the 6510. **Without a 6510 the gate of a board build never
opens**, although `PHI0` and `~CAS` run. To test a CIA's pins without one,
with the rails up, force it with a debug probe: `gate_mode` is the word at
`cia_board` + 0x10 (`arm-none-eabi-nm cia.ino.elf | grep cia_board` gives the
address). In OpenOCD, `mww <address + 0x10> 1` opens the gate, 2 closes it and
0 goes back to automatic; the firmware takes it within about a second. Or build with
`DEFS=CIA_GATE_MODE=1`. Never with the rails off: the controller would then
feed the unpowered chips.

The exerciser starts in U1401 mode, in which it drives pins that the
controllers drive too (GPIO46 on CIA 1, GPIO47 on CIA 2). So send it
`mode cia` after it starts and before the controller's firmware runs, and
set `cia_unit` to match the controller before `cia_ports 1`. `bench.py` with
`--dut` does the last two itself.

**What a batch does:** by default (`cia_cpu 1`) a 6502 core runs a random
program against the CIA, so every access is one a real 6510 can make:
opcode and operand fetches, dummy reads, read-modify-write cycles (the old
value written back, then the new one), illegal opcodes, the interrupt
sequence when the CIA's interrupt is active, and RDY stalls of badlines and
sprite DMA, in which the 6510 repeats a read. The core is floooh's
cycle-exact `m6502.h` (`exerciser/cia_cpu.c`, the program generator; see
[`tools/cia/third_party`](../../tools/cia/third_party/README.md)). The CIA
sits at `$DC00` on `~IRQ` (`cia_unit 1`) or at `$DD00` on `~NMI`
(`cia_unit 2`); `cia_cpu_pct` of the memory operands point into its page, so
it sees many more accesses than in a real program. The host test
`tools/cia/test/busrules.c` checks the rules this traffic follows, such as
at least 4 cycles from a CIA write to the next CIA read.

This is the traffic the controllers' timing is measured against. Two things
a C64 can do are left out on purpose: code run from `$D000` to `$DFFF`, so
from the CIA's own registers (the generator moves such an opcode fetch to
its code area), and DMA from the expansion port.

With `cia_cpu 0` each cycle is instead an idle cycle, a read of a random
register or a write of a random value to a random register (weights
`cia_w_idle`, `cia_w_read`, `cia_w_write`), for example a read straight
after a write, which no 6510 makes. It is a stress test of the model and
the bus interface at lower speeds. Timer latch writes are mostly small
values, so the timers underflow often.

The exerciser checks D at the 6510's latch point for each read (or at
`sample_off` ns after `PHI2` rises in sample mode 1), and `~IRQ` in every
cycle. The read checks are grouped:

| Check | Registers |
| ----- | --------- |
| `cia_port` | PRA, PRB (only with `cia_ports 1`) |
| `cia_timer` | TA, TB |
| `cia_tod` | TOD |
| `cia_icr` | ICR |
| `cia_reg` | the rest: DDRA, DDRB, SDR, CRA, CRB |
| `cia_irq` | `~IRQ`, every cycle |

With `cia_ports 1` it also checks the controller's output pins in every
cycle. At the latch point they must show what the model drives after the
previous cycle, so a change has about 0.9 us at 100 % PAL:

| Check | Pins |
| ----- | ---- |
| `cia_out` | the port lines, with PB6 and PB7 as timer outputs |
| `cia_serial` | CIA 2's serial bus outputs (GPIO36, GPIO38, GPIO39) |
| `cia_pc` | CIA 2's `~PC` |
| `cia_sp` | `CNT` and `SP`, in batches in which the exerciser does not drive them |
| `cia_bank` | CIA 2's VIC-II bank, `~VA14` and `~VA15` (PA0 and PA1) |

For these, `n` counts the cycles after a change that can be seen, and `err`
every wrong sample. The lines are open drain, except the serial bus outputs,
`CNT` and `SP`, and the bench's pull-ups are slow, so only their falling edges show how fast
the firmware is; a released line is checked after `cia_settle`.

| Parameter | Default | Meaning |
| --------- | ------- | ------- |
| `cia_cpu` | 1 | 1: 6510 traffic from the 6502 core; 0: random accesses (stress test) |
| `cia_cpu_pct` | 50 | 6510 traffic: percent of memory operands aimed at the CIA |
| `cia_rdy` | 1 | 6510 traffic: 1 for badline and sprite RDY stalls |
| `cia_poll` | 50 | 6510 traffic: percent of batches that run a polling program (short timers, loops that read the CIA) instead of a random one |
| `cia_poll_serial` | 50 | 6510 traffic: percent of the polling programs that use the serial port: bytes to SDR, timer A with a latch of 1 or more (the 6526's limit is one bit in four cycles), timer B mostly counting `CNT`, switches of the direction |
| `cia_poll_min` | 0 | 6510 traffic: added to the timer latches of the polling programs (0 to 61), up to 194: for longer timers (not in those that use the serial port) |
| `cia_unit` | 1 | 6510 traffic: 1 for CIA 1 (`$DC00`, `~IRQ`), 2 for CIA 2 (`$DD00`, `~NMI`), and whose port pins `cia_ports` checks; the interrupt reaches the core either way, the bench samples it on GPIO22 |
| `cia_w_idle`, `cia_w_read`, `cia_w_write` | 2, 4, 2 | `cia_cpu 0`: weights of the cycle kinds |
| `cia_ports` | 0 | 1: check reads of PRA and PRB, with lines pulled low by the exerciser, and the output pins (1 with `bench.py --dut`) |
| `cia_settle` | 4000 | `cia_ports 1`: ns after a port line is released before its level is checked. The RP2350's pull-ups need 1.5 to 3 us to raise a line of this bench |
| `cia_tod` | 23 | Cycles between TOD pulses, 0 for none |
| `cia_flag` | 97 | Cycles between `~FLAG` pulses, 0 for none |
| `cia_serial` | 50 | Percent of batches in which the exerciser drives `CNT` and `SP` |
| `cia_cnt` | 0 | Cycles between `CNT` edges in them, 0 for random |
| `cia_model` | 0 | 0: 6526, 1: 8521; set the DUT to the same |
| `cia_keys_lo`, `cia_keys_hi` | 0, 0 | CIA 1 with `cia_ports 1`: the keys pressed in the controller's matrix (its `keys` command), bit 8 * column + row; columns 0 to 3 in `_lo`, 4 to 7 in `_hi` |
| `cia_pins` | 0 | `cia_ports 1`: percent of cycles in which a port line on GPIO32 to GPIO39 is pulled low or let go; 0 keeps the pulls for the whole batch |
| `cia_pin_at` | -1 | ... ns before `PHI2` rises at which it changes, -1 for a random time in the cycle |
| `cia_pin_setup` | 300 | ... ns before `PHI2` rises from which a read of PRA or PRB must show a change (T_PS) |
| `cia_drive` | 0 | CIA 2, 6510 traffic, `cia_ports 1`: percent of batches with a fast loader and a drive on the serial bus (see above) |
| `cia_bus_ns` | 1000 | ... ns from the end of a cycle in which CIA 2 changes its serial outputs to the change on CLK and DATA in |
| `cia_cs_at` | 114 | ns after `PHI2` rises at which `~CS` falls, A0 to A3 and `R/~W` `t_pla` before it, as on the board (#247, see below); -1: as before #247, the address `t_addr` into the first half of the cycle and `~CS` `t_pla` later |
| `cia_cs_off` | -14 | `cia_cs_at` 0 or more: ns after `PHI2` falls at which `~CS` rises again (negative: before the fall) |

`half_ns`, `t_addr`, `t_pla`, `t_dv`, `t_dhold`, `t_setup`, `t_pre_start`,
`t_pre_end`, `speed`, `cycles` and the sample mode work as in U1401 mode
(`t_addr` only with `cia_cs_at` -1).

**`~CS` after the rise (#247):** on the board the 6510 drives its address
only once AEC is high, and U301 decodes `~CIA1` and `~CIA2` from it, so
`~CS` falls up to about 114 ns after `PHI2` rises (the worst case of
`hardware/main-board/bus-timing.md`, #241), and rises again when AEC falls,
up to about 14 ns before `PHI2` falls. In the first half of the cycle the
VIC-II has the bus: A0 to A3 then carry its address and `R/~W` is high. The
default `cia_cs_at` and `cia_cs_off` play that. Until #247 the bench set the
address and `~CS` in the first half of the cycle, and the controllers took
their one look at the access when `PHI2` rose. They now look
`CIA_BUS_SAMPLE_CLOCKS` (40, 133 ns at 300 MHz) after the rise
(`firmware/libraries/Compact64Cia/src/cia_bus.h`; the DUT's `info` shows it as
`sample`), and still take the register image for a read 71 clocks after the
rise, as core 0's port watcher expects. `bench.py sweep cia_cs_at` finds the
latest `~CS` that still works; a build with
`DEFS=CIA_BUS_SAMPLE_CLOCKS=2` looks at the rise, about as before, for a
comparison: it should pass with `cia_cs_at` -1 and fail with the default.

Measured with the firmware of #247 at 300 MHz and 1.20 V, `~CS` at its
default time:

- No errors at 40, 60 and 100 % PAL and at 100 % NTSC on either controller:
  1,000 programs per speed, and 4,000 at 100 % PAL.
- 110 % PAL: 7 errors in 7,000 programs on CIA 2, 35 on CIA 1 (30 of them in
  one program). Before the image words were rotated (`image_word()`) it was
  none and 3.
- 110 % NTSC and 120 % PAL are too fast: 47 and 98 errors in 1,000 programs
  on CIA 2, 100 and 164 on CIA 1. Before the rotation it was 19 and 87, 56
  and 156.
- `sweep cia_cs_at` at 110 %: no errors up to 128 ns, nearly every access
  wrong from 132 ns.
- `sweep t_setup` (how long before the fall of `PHI2` the exerciser takes
  read data): no errors up to 190 ns at 110 % and 220 ns at 100 %, and then
  all registers fail together. Before every register was driven at the same
  time it was 150 and 190 ns.

The numbers with the rotated words are from the bus loop before #291, #303 and
#290 changed it. The rotation has not been on the bench with the present loop.

Measured again with the shorter passes of #303, at the same clock and voltage:

- 100 % PAL: no errors in 7,000 programs per controller.
- 110 % PAL: none in 21,000 programs on CIA 2; on CIA 1, one wrong read in
  21,000 (program 200802, in every try). In it the serial port shifts out at
  full speed while PB6 pulses, and the loop does not catch up.

**Running:** give `bench.py` `--mode cia`:

```sh
tools/bench/bench.py run --mode cia --ex <port> --dut <port> --batches 20 --set speed=40
tools/bench/bench.py speeds --mode cia --ex <port> --dut <port> --speeds 25,40,60,100
tools/bench/bench.py tod --mode cia --ex <port> --dut <port> --seconds 60
tools/bench/bench.py shmoo --mode cia --ex <port> --dut <port> --speeds 40:100:20 --offsets 100:500:50
tools/bench/bench.py outputs --mode cia --ex <port> --dut <port> --batches 400 --set cia_poll=0
tools/bench/bench.py keys --mode cia --ex <port> --dut <port> --sets 100 --batches 20 --speeds 100,110
tools/bench/bench.py restore --mode cia --ex <port> --dut <port>
tools/bench/bench.py pins --mode cia --ex <port> --dut <port> --batches 500 --set cia_cpu_pct=100
tools/bench/bench.py drive --mode cia --ex <port> --dut <port> --batches 1000 --speeds 40,60,100,110
tools/bench/bench.py hold --mode cia --ex <port> --dut <port> --set cia_cpu_pct=100
```

`speeds` runs the batches at each speed and prints the errors of each check
and the DUT's counters: `overruns` (cycles it lost), `missed` (it was too
late for a read) and `lagging` (passes of its loop that ended after the next
cycle was over, too; before #247: had begun). `shmoo` takes its sample point from the
rise of `PHI2` in CIA mode. `outputs` moves the sample point over the cycle
after a change and prints how many changes the output pins do not show yet.
`cal`, `trace` and `timings` are U1401 only.

**CIA 1's keyboard matrix (#183):** besides the USB keyboard (#12, see CIA 1's
USB host below), the controller takes keys from its serial link: `keys <hex>`, 16 hex digits,
bit 8 * column + row (column c on PA bit c, row r on PB bit r; RETURN is
`0000000000000002`), takes effect at the end of the next cycle; `keys` alone
prints them. `restore` pulls `~NMI` (GPIO27) low for 20 us, unless it is low
already. `bench.py keys` gives the controller and the exerciser the same keys
(single keys, keys in one column or row, three corners of a rectangle for
ghosting, rows 6 and 7, which PB6 and PB7 also drive as timer outputs, and
random sets up to all 64 keys), and runs the same batches for each set. The
exerciser's own model of the matrix (`exerciser/matrix_ref.h`) goes key by
key; the controller's uses tables (`cia_matrix.h`); `tools/cia/test/matrix.c`
checks both against cases worked out by hand. Every read of PRA and PRB and
every port line is checked, with the joystick lines pulled low as in any
batch. `bench.py restore` times the `~NMI` pulse with the exerciser, 20
presses, then holds `~NMI` low and checks that the controller does nothing.

Measured at 300 MHz and 1.20 V, 100 key sets of 20 batches each: no errors at
100 % PAL, and every read of PRA and PRB right at 110 % too (18,818 reads).
Since #291, no key set has errors at 110 % either; before, 38 to 43 of the 43
sets with keys in rows 6 or 7 did, in the few programs that make PB6 or PB7 a
timer output that toggles every few cycles.

Each key set of `bench.py keys` runs the same 20 programs, which are not the
hardest. 1,500 other programs (from seed 8200000) with each of the key sets
`c0c0c0c0c0c0c0c0`, `8000000000008000`, `4000000080000000` and
`4800a3104429080d` have no errors at 100 %, but 5, 3, 6 and 5 programs with
errors at 110 %: with keys on PB6 or PB7 the loop has more to set at each
timer pulse, and the busiest programs then run late.

**Keys that change (#290):** `rekey <us>` makes the controller set up its
matrix again every so many microseconds while `PHI2` runs, and hand it from
core 0 to core 1 as for a key pressed or released (`rekey 0` stops it, `rekey`
prints how often it did). The keys stay the same, so the exerciser's model
holds, and any batch can run with it. The take-up on core 1 must fit between
two passes of the bus loop. With `rekey 5000`, about one change per program,
and 9,000 programs (from seed 8200000) at 100 % and at 110 % each:

| Extra clocks in the take-up (a test build) | Errors before #290, 100 % / 110 % | Since #290 |
| ---: | ---: | ---: |
| 0 | 0 / 1 | 0 / 0 |
| 100 | 2 / 5 | 0 / 1 |
| 200 | 6 / 11 | 3 / 6 |

So the bench hardly shows the fault itself, but since #290 the take-up has
about 100 clocks more to spare. While core 0 works out a new matrix (up to
about 35,000 clocks, 115 us, in one go), it does not look at the port pins,
and a read of PRA or PRB in that time gets the levels from before. `pins` with
`rekey 5000` shows this as late reads, about as many before as since #290:
under 0.1 % on `cia1`, where most changes fall between the batches, and 15 %
on `cia1-usbhost`, where they fall into them. With the handover alone, without
working out the matrix, there are none. (Measured before #12 divided the work
into steps. `rekey` still does all of them in one go, the USB keyboard one at
a time: `usb rekey`, see CIA 1's USB host below.)

Without keys, both
controllers stayed without errors at 100 % and 110 % (1,000 programs each, on
two seed ranges; for the firmware since #184, see below). RESTORE: `~NMI` low for 20.1 to 21.6 us (the bench's
pull-up adds the rise).

**Port lines that change, measured (#184):** at 300 MHz and 1.20 V, with
`bench.py pins --batches 500 --set cia_cpu_pct=100` (`cia_pins` 50, the
same 500 batches at each step): no errors in the reads of PRA and PRB on
either controller, at 100 % and 110 %, with the changes 450, 400 or 350 ns
before the rise or at random times (2,909 reads per step on CIA 1, 2,282 on
CIA 2). Until #184 the controllers looked at the pins in the pass before
the read, before `PHI2` fell, and CIA 2 had 230 errors in those 2,282 reads
at 110 % and 400 ns. Now core 0 watches the pins (`cia_bus_watch_ports()`)
and the read driver takes the image 62 clocks after the rise. The traffic
with all of `cia_cpu_pct` in the CIA (100) is far from a real program's; at
110 % it also brings one error in another check (`cia_out` in batch 7482,
also with the firmware before the watcher).

With the watcher, both controllers stay without errors at 100 % and 110 %
(1,000 programs on each of the two seed ranges, also without TOD ticks and
without the serial port), and CIA 2 at 120 % without the serial port too.
The key sets of `bench.py keys`: none with errors at 100 %; at 110 %, 28 of
100 (38 before) with late PB6 and PB7 timer outputs, every read of PRA and
PRB right (18,818). TOD from the crystal, given by the watcher: 20,000.000
us at 50 Hz and 16,666.667 us at 60 Hz over 60 s of traffic.

**The drive, measured (#184):** at 300 MHz and 1.20 V, `bench.py drive
--batches 1000` on CIA 2 (about 31,400 reads of `$DD00` per speed): no
errors at 40, 100, 110 and 120 % PAL and at 100 and 110 % NTSC, with the
batches from seed 9300000; none at 40, 60, 80, 100 and 110 % PAL from seed
1. The first run found errors at 40 % (4) and 60 % (3), none from 80 % up:
reads that missed a change of DATA made 970 ns before the rise. Core 0's
watcher took the bus for standing still when core 1 had made no pass in 16
of its own looks, which take less than a cycle at low speeds, and then let
the USB interrupts run while `PHI2` ran. It now waits for 50 us without a
pass (`CIA_BUS_IDLE_US`). The check does find late reads: with
`cia_pin_setup` at -300 (a change up to 300 ns after the rise must be
seen), 88 of 9,436 reads were wrong at 100 %.

**Core 0 stays on the pins (#184):** until this change the watcher returned
every 100 ms while `PHI2` ran, so that `loop()` could answer the serial port
and blink the heartbeat, and it called `cia_bus_poll()` from flash every
10 ms. On the bench, `PHI2` stops between batches, so neither ever happened
there; on a board, `PHI2` never stops. Each return let the USB and timer
interrupts run and took core 0 away from the pins. Measured with a build
made with `DEFS=CIA_BUS_AWAY=1` (the stat `away`: the most clocks between
two looks at the pins), at 100 % on CIA 2, 150 batches of `bench.py pins`:

| Setting (`watch run_us poll_us`) | `away` | Late reads |
| -------------------------------- | -----: | ---------: |
| `watch 100 1000000`: return every 100 us while `PHI2` runs | 969 | 3 of 2,647 |
| `watch 1000000 1000000`: the bench default | 67 | 0 of 2,647 |

Since then the watcher returns while `PHI2` runs only when `run_us` is not 0:
1 s on the bench, so that the serial commands are still answered. The board
build had no limit at first. With the driver gate (#276) it got the same 1 s,
for the gate's check of the rate, and so left the pins once a second while the
C64 ran, until #385 (below). `cia_bus_poll()` and `cia_bus_tod_edge()` run from SCRATCH_Y, the
poll every second while `PHI2` runs (`cia_bus_poll_run_us`), and the watcher
blinks the heartbeat (`cia_board_t.heartbeat_hi`). Results at 300 MHz and
1.20 V:

- CIA 1 and CIA 2: no programs with errors at 100 % and 110 % (1,000
  programs on each of the two seed ranges); `drive` on CIA 2 without errors
  at 40, 100, 110 and 120 %; `speeds` without errors.
- CIA 1: `pins` without late reads at 40, 100 and 110 % (2,891 reads per
  step); `keys` at 100 % without errors; RESTORE 20.2 to 21.7 us.
- CIA 2, `pins` at 110 %: six rounds of 500 batches (about 58,500 reads)
  with each build, flashed in turns: 2 late reads with this change, 1 with
  the firmware before it. Changes 320 to 340 ns before the rise: none late
  with either.
- TOD from the crystal: 19,999.999 us at 50 Hz and 16,666.666 us at 60 Hz.

Core 0's other work (the time, TOD, the poll, the heartbeat) took up to 85
clocks at once with the first bus loop of #247. On CIA 1, `pins` then found 5
late reads in about 11,600 at 110 % and 1 at 100 %. It now does it in four steps, with
looks at the pins between them. Since then `pins` finds no late read at 40,
100 and 110 % on either controller, and `drive` none at 40, 100, 110 and
120 %.

**The board build stays, too (#385):** every second, the watcher of the board
build now calls a check (`cia_bus_watch_stay`, `gate_stay()` in
[`cia/board_watch.h`](../cia/board_watch.h)) instead of returning. It compares
the passes since the last check with the gate's limits, 800 to 1400 per ms, and
looks whether a debug probe has written another `gate_mode`. If all is well,
core 0 stays. Otherwise it returns, and the gate closes at once. So a wrong rate
closes the gate within about a second, as before; if the rate goes wrong in the
middle of a second whose mean is still plausible, the next check finds it.
`PHI2` standing still ends the watch after 50 us, as before.

- The check runs in the high half of `PHI2`, as the hooks, from RAM. It takes
  about 140 clocks (0.5 us) once a second, counted by hand in the disassembly,
  not measured. Every other look at the pins has the same instructions as
  before.
- Interrupts are held for as long as core 0 is in the watcher. So on a board no
  interrupt (USB serial, timers) runs on core 0 while `PHI2` runs, and **the
  console of a board build answers only while `PHI2` stands still** (before
  #385, once a second). `watch 1000000`, sent before `PHI2` starts, brings that
  back.
- What core 0 serves from the watcher still takes it away from the pins: the
  supervisor's link and the USB host (measured below), a key's way into the
  matrix, and RESTORE. A new video standard from the supervisor
  (`take_settings()`) runs from flash; the supervisor sends it at the start.
- With the USB host, core 0 returns every 0.1 s until the host has started,
  about 0.2 s after `PHI2`.

On the bench, `watch RUN_US POLL_US stay` does the same as the board build.
`PHI2` has to run for longer than a second to show the difference, so the
exerciser's `hold` plays one batch again and again with pauses of a few
microseconds, and `bench.py hold` compares three settings: leaving every second
(the board build before #385), every millisecond, and staying. It needs a DUT
built with `DEFS=CIA_BUS_AWAY=1`. `away` shows each return. Once a second is too
rare for late reads to show it reliably; every millisecond should give some.
None of this has run on the bench yet.

**Output timing:** measured with `outputs` (the command above) at 300 MHz,
1.20 V and 100 % PAL, in ns after the fall of `PHI2` that ends the cycle of
the write:

| Pins | Changes | Most by | All by |
| ---- | ------: | ------: | -----: |
| CIA 1 port lines | 169 | 400 | 500 |
| CIA 2 serial bus outputs | 65 | 400 | 500 |
| CIA 2 port lines | 144 | 400 | 500 |
| CIA 2 VIC-II bank (`~VA14`, `~VA15`) | 70 | 50 | 50 |
| CIA 2 `~PC` | 484 | 250 | 500 |
| `CNT` and `SP` | 5745 | 250 | 800 |

The controller works out a write's outputs before `PHI2` falls, from the
data as they are about 85 clocks after the rise, and again after the fall if
the data have changed since then (#247). A write to a port register is the
exception: its data go into the model after the fall. The datasheet of the 1 MHz 6526 allows at most
960 ns (T_PD, output delay from `PHI2`).

The `CNT` and `SP` row is from serial programs (`--set cia_poll=100 --set
cia_poll_serial=100 --set cia_serial=0`) on CIA 2, the VIC-II bank row from
500 batches with the defaults (also at 110 %), the other rows from
`--set cia_poll=0`. The controller's own count of `CNT` does not depend on
this delay. At 80 ns and 100 %, and only there, every group shows a few more
late changes than at 70 and 90 ns, also `CNT` and `SP`, which nothing here
changed: the exerciser's sample point, not the controller.

**The VIC-II bank (#184):** on the original board the VIC-II's fetch in the
first half of the cycle after a write to `$DD00` or `$DD02` is already from
the new bank (VICE, `c64gluelogic.c`, discrete glue logic as on the 250407
board; the custom glue IC of later boards has quirks that this board does
not need). The bus loop sets the port lines 400 to 600 ns after `PHI2`
falls, too late for that fetch: U1401 needs the bank within about 160 ns
(see step 9 of [Running](#running)). So a state machine on PIO1 sets
`~VA14` and `~VA15` itself (`firmware/cia/cia_bank.pio`). After the rise,
when the read driver looks at the access (#247), it looks whether it is a
write to PRA or DDRA; when `PHI2` falls, D1
and D0 of the write pick one of four words: the lines to pull low after the
write. The bank lines then follow 50 ns after the fall, at 100 % and 110 %.
These are falling edges. On the board the 4.7k pull-ups to +5V add about
0.1 us to a rising edge (main board README), which makes about 150 ns,
against U1401's 160 ns at 100 % and 140 ns at 110 %: too little margin for
a released line.

The four words depend on PRA and DDRA, so the CPU changes them after a
write to either (`cia_board_t.port_a`): a DMA channel copies them from a
table of all 16 cases, and the CPU also sets the lines once more. It does
so at the end of the next cycle's pass: done at the end of the write's own
pass, it made `CNT` and `SP` late at 110 % in one program of 1,000. A 6510
writes to `$DD00` or `$DD02` again 3 cycles later at the earliest. The
random accesses of `cia_cpu 0` can come sooner; the lines are then wrong
for a cycle. `lagging` (out of 102,400 cycles) went from about 300 to 480
at 100 % and from 600 to 770 at 110 %, without errors; at 115 % to 130 %
both builds have about the same errors (0, 0, 6 and 929 against 0, 1, 6
and 928 before). CIA 1's loop does not test for it (`CIA_CORE_PORT_A` is 0
in a build for CIA 1) and is the same as before.

**CIA 1's USB host (#228):** U1501's USB port is the keyboard's host on the
board (J1501), so TinyUSB's host stack has to run next to the bus loop
(core 1) and the port pin watcher (core 0). `firmware/build.sh cia1-usbhost`
builds CIA 1 with Arduino-Pico's "Adafruit TinyUSB Host (native)" stack
([`cia/usb_host.cpp`](../cia/usb_host.cpp)). Core 0 serves it from the
watcher: `cia_bus_watch_ports()` calls a hook every millisecond
(`CIA_WATCH_HOOK`, also used by the link of #229), in the high half of
`PHI2`. The
hook looks at the NVIC's pending bit of the USB interrupt and, when it is
set, calls TinyUSB's interrupt handler and then its task itself, with
interrupts still held. The interrupt itself stays off, also while `PHI2`
stands still, so that a panic in TinyUSB can be caught (below). It also runs the task for a second after the stack
last had work, because an enumeration has timed steps without an interrupt;
that includes work that began while `PHI2` stood still. The controller polls a keyboard's interrupt
endpoint and retries its NAKs in hardware, so the CPU only works on attach,
the enumeration and each report.

A panic or a failed assert in TinyUSB ends in `usb_host.cpp` instead of
stopping the firmware: the host starts again (see
[firmware/README.md](../README.md), USB errors). `usb error` tests this: it
makes the controller raise a data sequence error, which TinyUSB answers with
`panic()`. The two calls of the hook that take the stack down and bring it up
again are the longest ones; `work_max` shows how long core 0 was away from the
port pins. The WeAct board cannot switch its port's power, so a keyboard there
probably needs to be unplugged and plugged in after it.

A silent keyboard and an overcurrent also turn the port off
([firmware/README.md](../README.md)). In a turn of the hook with nothing to do
this adds three instructions, and in every 16th turn up to eight more. The
rest runs from flash, at most every 10 s with nothing to do. Not tried with a
keyboard yet. To do so:

1. Several keyboards, low and full speed, each idle for an hour, with a key
   held for ten minutes, and while somebody types: `silent=` and `errors=` must
   stay 0. `timeouts=` should too; if it counts with a keyboard that works, the
   firmware asks more often than needed. `work_max` and `away` show what a
   request costs the port pins.
2. A second RP2350 as a USB keyboard that holds a key and then stops: once with
   its pull-up still on but its endpoints off (no answer), once in an endless
   loop with interrupts off (NAK). `keys` must be 0 within about 2 s and
   `silent=` count one. `timeouts=` in the first case shows whether the
   controller raises its timeout for a keyboard's polls at all.
3. On the main board only: an electronic load of 1.5 A at J1501, on `VBUS`.
   With a scope on `VBUS` and `USB_FLT`: how long the port is on in each try,
   the waits of 2 s to 64 s, and no fault when a keyboard is plugged in or the
   port charges C1520.
4. On the main board only: a keyboard whose program hangs must come back after
   0.5 s without power. Look at how low `VBUS` gets in that time.

The keys of the reports go to the matrix (#12, `cia/usb_keys.c`). The report
only notes them. The hook's next call works out the matrix word, and 40 calls
after that, 2 us or more apart, each set up a part of the matrix tables (an
estimated 200 to 350 clocks each, from the instructions; not measured). One
more call works out the lines to pull low for the port levels of that moment
(#290) and hands everything to core 1 at once, which takes it at the end of a
cycle. `keys` in the `usb` line counts the changes.

RESTORE (#92): Page Up on the keyboard gives one pulse on `~NMI`
per press. Core 0 does not wait for the pulse, as it does for the console's
`restore`: one call of the hook pulls `~NMI` low and asks for the next call
20 us later, which releases it, and the port pins are served in between.
`restore key` on the console asks for the same pulse without a keyboard.
The `usb` line counts the pulses (`restores`), the presses that found `~NMI`
low already (`restore_blocked`) and the longest pulse (`restore_max_us`; the
host tests expect 20 to 22 us).

That build has no USB serial. Its console is a UART on GPIO42 (TX) and
GPIO43 (RX), which U1501 leaves free on the board too, and the exerciser
relays it: `dut <line>` (CIA mode only) sends the line on GPIO43 from PIO2
and prints the answer it gets on GPIO42. The straight cable already
connects both, so no wiring changes. `bench.py ... --dut ex` uses the relay.
To upload, `dut bootsel` sends the DUT to its USB bootloader (in every CIA
build), and the `.uf2` goes on its drive. A host build that hears nothing on
its console in the first two minutes goes there by itself.

DUT commands of the host build: `usb` (counters: hook calls, interrupts,
task runs, the clocks of the calls that had work, reports, the last
report), `usb on` (keyboard port power and the host stack), `usb poll US`
(the hook's period), `usb load CLOCKS [EVERY]` (core 0 also stays away for
CLOCKS clocks in every EVERY-th call of the hook: a stand-in for a
keyboard's reports), `usb rekey US` (sets the matrix up again every US
microseconds with the same keys, so with all the work of a change but no
effect on the batches; 0 stops it), `usb report INSTANCE HEX` (a boot
protocol report, 8 bytes, as if a keyboard had sent it; the host stack is not
involved), `usb unplug INSTANCE` (that keyboard goes away), `usb error` (a data sequence
error in the host stack), `usb clear`, `usb
time` (clocks of the hook and of TinyUSB's calls with nothing to do). For
example, `dut usb report 0 0000040000000000` presses A, and `dut keys` then
prints `0000000000000400`.

Measured at 300 MHz and 1.20 V with `DEFS=CIA_BUS_AWAY=1`, no device on the
DUT's USB port (it stays plugged into the PC, which is a host too, so
nothing attaches). `pins` with 500 batches, `cia_cpu_pct=100`, `cia_pins`
50, late reads of PRA and PRB of about 2,891 per step, for changes 450,
400, 350 ns before the rise and at random times; programs with errors of
1,000 from seed 9300000:

| Build | `away` | Late at 100 % | Late at 110 % | Programs, 100 / 110 % |
| ----- | -----: | ------------: | ------------: | --------------------: |
| `cia1`, as on main | 66 to 68 | 0 0 0 0 | 0 0 1 0 | 0 / 0 |
| `cia1-usbhost`, stack off | 72 to 75 | 0 1 0 0 | 0 1 3 0 | 0 / 0 |
| `cia1-usbhost`, stack on, hook every 1 ms | 125 to 128 | 0 1 0 1 | 1 1 2 1 | 0 / 0 |
| ... hook every 100 us | 125 to 132 | 0 0 0 0 | 2 2 4 0 | 0 / - |
| ... every 1 ms, only in the high half of `PHI2` (as built) | 127 to 128 | 0 0 0 0 | 1 3 2 0 | - |

With no device, the controller raised no interrupt in about 1.2 million
hook calls, and core 1's counters did not move (`lagging` about 775 at
100 % and 1,685 at 110 %, no `missed`, no `overruns`). What the stack costs
then is the hook itself, about 55 clocks (a read of the NVIC's pending
register is slow; `usb_hw->ints` and the timer were slower, 135 to 144
`away`). The late reads at 110 % are at the edge the bench measures with
any build: changes 350 to 400 ns before the rise.

A keyboard's report takes the hook microseconds: TinyUSB's interrupt
handler runs from flash, 48 clocks when it is in the flash cache and 1,611
(5.4 us) when it is not, its task 280 clocks with nothing to do. The stand-in
load shows what time away costs (late reads at 400 ns, 350 ns, random; the
hook every 1 ms, so EVERY 1 is 1,000 times a second):

| Load | Every | Late at 100 % | Late at 110 % |
| ---: | ----: | ------------: | ------------: |
| 150 clocks (0.5 us) | 1 | 0 0 0 | 3 3 0 |
| 300 (1 us) | 1 | 1 1 0 | 2 1 0 |
| 1,500 (5 us) | 1 | 4 5 6 | 6 6 6 |
| 6,000 (20 us) | 1 | 31 43 31 | 41 39 36 |
| 6,000 (20 us) | 8 | 11 6 8 | 5 4 5 |
| 30,000 (100 us) | 8 | 22 36 26 | 31 44 26 |

So the late reads grow with the time core 0 spends away per second: about
1 % of the reads for 20 ms a second, with a port line that changes in half
of all cycles. A late read shows the line as it was at most that long
before (one report's work), and only for a change made while the hook
worked. A keyboard sends a report when a key goes down or up, so typing
fast makes some 20 reports a second. If each takes 5 us, core 0 is away
for 0.01 % of the time, and a joystick that moves five times a second gives
one late read in about half an hour, a few microseconds late. That is not visible to a program, but it is not 0 either: the
bench's own check cannot pass at full strength while a keyboard types.
Ways to 0 are firmware work for #12 (for example the report's work split
over several cycles, or the port lines that only joysticks drive watched by
a PIO state machine), not a board change. Not measured yet: a keyboard
attached, which needs a USB-C OTG adapter and a keyboard (#228).

**The supervisor's link (#229):** the supervisor talks to U1401, U1501 and
U1601 over its I2C0 (GPIO40 SDA, GPIO41 SCL on each controller), for #48,
#53, #156 and #97. Each controller is an I2C target on its own I2C0, with
the register map in
[`libraries/Compact64Link/src/c64link.h`](../libraries/Compact64Link/src/c64link.h).
The addresses are 0x40 (U1401), 0x41 (U1501) and 0x42 (U1601). The
registers are ID, unit, firmware version, map version, capabilities,
status (ready, `PHI2` ran, settings taken), error, settings, scratch, the
`PHI2` cycle count, and a test block register (SINK) that takes 256-byte
writes like #97's chunks. 0x20 to 0x2F are block registers for #97: a
write of up to 320 bytes goes to the firmware's handler at the STOP, and a
read comes from its read handler.

The target engine does the bits. It holds SCL low (clock stretching) in
two cases: on a read request until core 0 has put a byte into its FIFO,
and when its 16-byte receive FIFO is full (`RX_FIFO_FULL_HLD_CTRL`). So a
late core 0 makes a transaction slower and loses nothing. The engine
cannot NACK one byte while a transaction runs, so a write to a register
that does not exist is taken and dropped, and ERROR says so. Only a wrong
address is NACKed.

- **U1501 and U1601:** core 0 has no interrupts while `PHI2` runs, so the
  port pin watcher serves the target. Every 16 looks, when nothing else is
  due and only in the high half of `PHI2`, it calls `link_service()`. It
  does this when SCL is low or a transaction is not over
  (`cia_bus_watch_fast`); otherwise it costs one read of SIO. Each call does
  one step: one byte from the FIFO, one answer to a read request, an abort
  or the end of a transaction. The service is in SCRATCH_Y and the rest of
  the link in RAM. New settings are taken when a transaction has ended.
- **U1401:** core 0 only runs the console and the heartbeat, with
  interrupts on. Core 1's bus loop runs with interrupts off and shares
  nothing with core 0's work. So the target runs from I2C0's interrupt on
  core 0, as the #97 design asks, and core 1 is not touched.

On the bench, the exerciser plays the supervisor. Its core 1 is free, so it
runs I2C0 as the master on the same pins during the batches (`i2c`
command), with the pull-ups inside both chips. The board has 2.2k pull-ups.
With the bench's pull-ups, a set 400 kHz runs at about 310 kHz (the master
waits for the slow rise), and a set 1 MHz at about 615 kHz. Traffic modes:

- `regs`: write SCRATCH, then read 0x00 to 0x0F, without a gap;
- `bulk`: 257-byte writes to SINK, with SINK_OK and SINK_BAD read every 16
  blocks.

CIA 1, `DEFS=CIA_BUS_AWAY=1` build. "Late" is `bench.py pins` (500
batches) at 450 ns, 400 ns, 350 ns and random. `progs` is 1,000 programs
from seed 9300000. `away` is core 0's longest turn away from the port pins,
in clocks:

| Build, traffic | `away` | Late at 100 % | Late at 110 % | Programs with errors |
| --- | ---: | --- | --- | --- |
| `LINK=0` | 66-69 | 0 0 0 0 | 0 0 1 0 | 0 and 0 |
| link, none | 85-87 | 0 0 1 0 | 0 0 3 1 | 0 and 0 |
| link, 100 kHz `regs` | 247-252 | 1 0 1 0 | 1 3 5 1 | 0 and 0 |
| link, 400 kHz `regs` | 248-265 | 3 2 0 0 | 7 5 3 4 | 0 and 0 |
| link, 400 kHz `bulk` | 229-239 | 0 0 0 0 | 0 0 3 0 | 0 and 0 |
| link, 1 MHz `bulk` | 228-239 | 0 0 0 1 | 2 4 3 2 | 0 and 0 |

Each `pins` run has 2,891 checks (2,898 at 110 % random). `lagging`,
`missed` and `overruns` do not change with the link. The cost is in the
reads: a read request takes a register read and a write to the engine in
one turn. At 400 kHz `regs` the bench reads about 27,000 bytes a second.
The supervisor polls a few status bytes a second, thousands of times
fewer, so its share of late reads is that much smaller.

The master's times (minimum, mean, maximum, in µs):

| Traffic | CIA 1 write | CIA 1 read | U1401 write | U1401 read |
| --- | --- | --- | --- | --- |
| 100 kHz `regs` (2 bytes, 16 bytes) | 297/306/333 | 1905/1945/2174 | | |
| 400 kHz `regs` | 86/91/112 | 559/582/943 | 88/104/116 | 561/653/682 |
| 400 kHz `bulk` (257 bytes, 4 bytes) | 7379/7382/7415 | 209/219/323 | 7389/8577/8790 | 209/242/253 |
| 1 MHz `bulk` | 3754/3759/3866 | 108/117/222 | 3761/3783/5158 | 107/109/152 |

The upper bound of a stretch, while `PHI2` runs, is one turn of the watcher
(`away`, under 1 µs) plus the low half of `PHI2` (0.5 µs). It is shorter
than one bit at 400 kHz. A 257-byte block at 400 kHz takes 7.38 ms, the
same as on the bus without stretching. On U1401 the stretch is the
interrupt's latency on core 0, at most 34 µs a byte (mean 33 µs at 310 kHz
against 29 µs for the bits alone). In `cia1-usbhost`, the build U1501 needs
for the keyboard, a turn can also hold TinyUSB's work: 5.4 µs for one
handler that is not in the flash cache (CIA 1's USB host above), more while
a keyboard attaches, which is not measured yet. The 10 ms timeout has room
for that. While `PHI2` stands still, a CIA serves
the link only while `loop()` is in the watcher, not during a console
command. Over 400 kHz `bulk` (38,355 blocks) and `regs` (388,665 rounds)
there were no errors, NAKs or timeouts, and every block arrived (SINK_BAD
0). At a set 1 MHz, 9 blocks in 75,171 (CIA 1) and 4 in 7,045 (U1401) took
longer than the master's 20 ms timeout. The master then recovered the bus
(nine clocks and a STOP) and went on. The cause is not found yet. The
supervisor runs at 400 kHz.

What reading the code says about them: the SDK reports a timeout in two
cases. Either the target holds SCL low for the whole 20 ms, or the master
gave the byte up and waits for a STOP that never comes. The second happens
when it lost the arbitration, that is, when it read SDA low where it sent a
1: it then lets go of the bus without a STOP. With only the chips' own
pull-ups SDA rises slowly, so at 1 MHz this is the likely one. It would also
explain why a U1401 (served from an interrupt) and a CIA (served from the
watcher) both show it. To tell the two apart, `i2c` prints the bus at the
last timeout:

1. Repeat `i2c 1000 0x41 0 bulk` for about five minutes (75,000 blocks) and
   read `i2c`. `to_scl=0`: the target or a short holds the clock; then
   `link` on the DUT says which step it is at. `to_scl=1 to_sda=1`, with
   bit 5 of `to_status` (master active) 0: the arbitration was lost.
2. Fit 2.2k from GPIO40 and from GPIO41 to 3V3, as on the board, and repeat.
   With a lost arbitration as the cause, the timeouts should go away, and
   the mean write time should come down towards 2.4 ms.

U1401 at 300 MHz, 300 batches per speed: 0 errors at 100 %, 110 % and
120 %, both with `LINK=0` and with the link under 400 kHz `bulk`, 1 MHz
`bulk` or 400 kHz `regs`. The `sample_off` sweep (60 to 140, `sample_mode=1`,
50 batches) gives the same error counts with and without traffic, within
2 % (for example 7,138 and 7,222 at 100, 4,394 and 4,378 at 140). So
core 1 does not notice the link.

The register map read back as expected (`i2c r 0x41 0 8` gives `c6 02 00 01
01 00 01 00`, and on U1401 `c6 01 ...`). A write to SCRATCH reads back. A
write to a read-only register sets ERROR to 2, and a write to an unknown
register sets it to 1; both are ACKed and counted as `rejected`. A SETTINGS
write turns STATUS to 0x05 (ready, settings taken). A short SINK block
counts in SINK_BAD. After these runs, SETTINGS became strict: a value with a
bit the unit does not have sets ERROR to 5 and is not taken, and on U1401,
which has no settings, the register is read-only (ERROR 2).
`tools/link/test` checks that on the host.

**Not covered** in CIA mode: code run from the CIA's registers and DMA from
the expansion port (see above); the rise time of the open-drain lines with the
board's pull-ups; an external device that pulls `CNT` low while the CIA drives
it; timer A latch 0 in serial output mode, where `CNT` would change in every
cycle; the TOD edges from the controller's crystal in the bus loop, as a batch
(under 1 ms) is much shorter than one period: `bench.py tod` checks only their
rate, from the controller's own clock; `~IRQ`, `CNT` and `SP` as open-drain
outputs at full speed, which needs pull-ups on the bench; keys that change
during a batch (they change only between batches); RESTORE during traffic
(`bench.py restore` runs between batches); on the serial bus, the KERNAL's
own protocol and other kinds of fast loader than the one of `cia_drive`,
and the drive's automatic answer to ATN (its loader is assumed to have
switched it off); CLK and DATA rising slower than the bus's pull-ups
allow; CIA 2 and U1401 together: the bank lines are timed on each of them
alone, the rising edges of `~VA14` and `~VA15` not at all.

## U301 mode

`mode u301` tests the iCE40HX1K that replaces the PLA, U15, U27 and U8B as
U301 (#219, HDL in `hardware/main-board/cpld`, #220), on its test board
(#271, `hardware/bench-tools/ice40-test-board/`).
The exerciser drives U301's 21 inputs and `~CAS`, reads its 19 outputs, the
heartbeat and `PLA_ENABLE`, and compares the outputs with the reference model
of `hardware/main-board/cpld/test/ref_u301.py`, ported to C
(`exerciser/u301_ref.c`; `make -C tools/bench/sim u301-ref` checks the port
against the Python model for all 2^21 vectors). There is no DUT port: the
iCE40 has no USB. Part of #225.

### Wiring and power-up

The test board's exerciser header (J1 to J4) is the bench cable set, GPIOn
to GPIOn, as for the other DUTs, with the four grounds of J4. Do not connect
`3V3` or `VBUS`. The configuration board (`ice40-loader`, on J5 to J8) loads
the iCE40 and drives `PLA_ENABLE`. The map is the "Exerciser header" of
#271; `exerciser/u301.c` has it, and it must match the board's schematic
and the board as built:

| GPIO | Signal | Direction | GPIO | Signal | Direction |
| ---- | ------ | --------- | ---- | ------ | --------- |
| 0 | `~EXROM` | to the iCE40 | 24 | `~CASRAM` | from the iCE40 |
| 1 | `~GAME` | to the iCE40 | 25 to 27 | `~BASIC`, `~KERNAL`, `~CHAROM` | from the iCE40 |
| 2 | `~HIRAM` | to the iCE40 | 28 | `~COLORAM` | from the iCE40 |
| 3 | `~LORAM` | to the iCE40 | 29 | `R/~W` | to the iCE40 |
| 4 | `~CHAREN` | to the iCE40 | 30, 31 | `VA4`, `VA5` | to the iCE40 |
| 5 | `BA` | to the iCE40 | 32 | `GR/~W` | from the iCE40 |
| 6 | `~DMA` | to the iCE40 | 33 | `~VA14` | to the iCE40 |
| 8, 9 | `~CIA1`, `~CIA2` | from the iCE40 | 35 | `AEC` | to the iCE40 |
| 10 | `~VIC` | from the iCE40 | 36, 37 | `CAEC`, `RDY` | from the iCE40 |
| 11, 12 | `~ROML`, `~ROMH` | from the iCE40 | 38, 39 | `~AEC`, `AEC_~OE` | from the iCE40 |
| 13, 14 | `~I/O1`, `~I/O2` | from the iCE40 | 40 | `U305_~OE` | from the iCE40 |
| 15 | `~SID` | from the iCE40 | 41 | `PLA_ENABLE` | read only |
| 16 to 23 | `A8` to `A15` | to the iCE40 | 45 | heartbeat | from the iCE40 |
| | | | 47 | `~CAS` | to the iCE40 |

GPIO7, 34, 42, 43, 44 and 46 are open on the board. If the board puts a
buffer in the path of `~CAS` or `~CASRAM`, the delays below include it.

The exerciser starts in U1401 mode and then drives GPIO8 to GPIO35, 46 and 47,
where the iCE40 drives GPIO8 to GPIO15, GPIO24 to GPIO28 and GPIO32. So that
the two never drive the same line:

1. Leave the iCE40 unconfigured (`CRESET_B` low, or no load yet) while the
   exerciser starts: its I/Os are then inputs.
2. Send `mode u301` (`bench.py u301` does it first). Every pin the iCE40
   drives is then an input on the exerciser, and the 21 inputs are outputs.
3. Load the iCE40 and set `PLA_ENABLE` high on the configuration board.

`mode u301` needs PIO2 and GPIO40 to GPIO43 for itself. It answers with an
error, and changes no pin, if another part of the exerciser has them (a
console to the DUT or I2C traffic), and those commands are refused in U301
mode.

Do the same after an exerciser reset. `mode u1401` or `mode cia` give the
pins back to the bus engine: unload or hold the iCE40 in reset first.

### Commands

| Command | Does |
| ------- | ---- |
| `u301 state` | `PLA_ENABLE`, the heartbeat and the outputs as they are |
| `u301 logic [first] [count] [settle_ns]` | Every vector from `first` (default all 2^21), each held `settle_ns` (default 100) before the outputs are read and compared; prints `u301 logic` with the error count, a `u301 out` line per output with errors, up to eight `u301 fail` lines (vector, outputs read, expected, difference; bit n is output n of `OUTPUT_ORDER` in `ref_u301.py`) and `end`. With `PLA_ENABLE` low every output is expected high; `enable_changed` counts vectors where it differed from the start |
| `u301 heartbeat [edges] [settle_ns]` | `edges` rising edges of `~CAS` (default 4 x 2^20), the other inputs at 0; the heartbeat must change every 2^20 rising edges (`good`), and never at another interval (`bad`) |
| `u301 timing <input> [count] [seed] [window] [settle_ns]` | The delays from the edges of one input (a name from `ref_u301.VECTOR_BITS`, e.g. `n_cas`, `a12`) to every output: `count` settings of the other 20 inputs (default 4096 at random from `seed`; 0: all 2^20 in order), both edges each, every output sampled every clock for `window` clocks (default 48, at most 64) after the edge. Prints `u301 timing` and a `u301 tout` line per output that changed or failed: per edge (`fall_` and `rise_` are the output's edge) the count `n` and the `min` and `max` delay in clocks and ns, `early` (already changed in the first sample, 2 clocks after the edge: at most that), `late` (not changed within the window, or did not come back), and `glitch`, the edges with a glitch: `low` and `high` for an output that should not change and left its level that way for a moment, `steps` for one that went back once more on its way to the new level; `glitch_len` is the longest, from its first to its last change, and `glitch_end` the latest end. `casram_low` counts low pulses on `~CASRAM` where it should stay high. `count 0` should take under a minute per input at 300 MHz (an estimate) |
| `u301 cal [reps]` | The exerciser's own delay from an edge to a sample, through a wire from GPIO42 to GPIO43 (both open on the test board); `u301 timing` subtracts it. It samples from 2 clocks before the edge if the samplers start early enough. If they cannot, and the edge is in the first sample (clock 2) already, it says `at_most=1`: the offset may be shorter, and the delays then come out too short by as much. `u301 cal set <clocks>` sets it without the wire |

How the timing works: a PIO block sees only 32 GPIOs, so three take part.
PIO2 makes the edge on the input (GPIO base 0 or 16, whichever holds it), and
PIO0 (GPIO0 to GPIO31) and PIO1 (GPIO32 to GPIO47) each sample every clock
after it, four samples per trial, started by PIO2's interrupt flag before
the edge. Before each run, `u301_hw_sync()` measures where the samplers are
against the edge on edges of A12 (GPIO20), which all three see (an error if
they do not see it in step; the pin is an input of the iCE40). The inputs
are sampled without the synchroniser, so the resolution is one clock: build
the exerciser with `FREQ=300 firmware/build.sh exerciser` for 3.3 ns steps
(the pipeline publishes it as `exerciser-*-300mhz`); the 250 MHz build gives
4 ns. The delays include the exerciser's output and input pads and the
cables: `u301 cal` measures the pads.

The iCE40's timing report (`hardware/main-board/cpld/ice40/timing.txt`)
gives `~CAS` to `~CASRAM` through the delay chain 19.7 to 26.3 ns, and the
other paths up to about 14 ns. On the test board both signals pass through
the buffer U4 (74LVC244A), so the measured delay from `~CAS` to `~CASRAM` is
longer by two passes of U4, and any other delay from `~CAS` or to `~CASRAM` by
one. The board's README says how to measure U4 alone. With the default window of 48 clocks (160 ns
at 300 MHz) all of them fit.

`tools/bench/bench.py u301 --ex <port>` runs it all: `logic`, `heartbeat` and
`timing` for every input (`--only`, `--inputs`, `--count 0` for all
settings, `--cal` with the wire, `--csv` for the delays per input and
output). It prints a table of the delays per input and output and `u301:
pass` or `FAIL`. A pass needs:

- `PLA_ENABLE` high. Low, every output is high and nothing switches, so the
  run would test nothing: it stops at once and fails. `--expect-disabled`
  tests that state on purpose, and fails if `PLA_ENABLE` is high.
- No logic error, and a heartbeat change every 2^20 edges.
- No late output.
- No glitch on `~CASRAM`. U1401 times its accesses with the edges of
  `~CASRAM`, so no pulse there is harmless.
- No other glitch that the design cannot explain. U301's logic makes a few
  short pulses itself, for example a high one on `~COLORAM` when `AEC` rises
  with a colour RAM address (`hardware/main-board/cpld/README.md`,
  Glitches). Such a pulse is not a fault of the chip. The run prints it and
  goes on if the pair of input and output is in
  `hardware/main-board/cpld/ice40/glitches.txt` for that direction, if it
  is no longer than the design's paths differ (`span`, plus one sample),
  and if it is over by the longest of them (`last`, plus 10 ns for the
  exerciser's pads, the cables and one sample). Nothing on the board may
  use the output before that time, as a normal change can take as long.

## Simulation

`make -C tools/bench/sim` runs the exerciser's generator and checker against
a model of the PIO lists and of the U1401 firmware, without hardware. It
checks that an ideal firmware passes, that a slow one fails, that the sweep
finds its latency, and that the release check works.

It also runs `u301sim`: the U301 mode's tests (`exerciser/u301.c`) against a
software U301, the reference model with a delay per output, in place of
`u301_hw.c`. It checks that a good U301 passes the logic test for all 2^21
vectors, the heartbeat and the timing test, which finds the model's delays
(also for an input and an output in different PIO windows); that the logic
test finds a wrong equation and a single wrong vector; that `PLA_ENABLE` low
passes with all outputs high; that the timing test sees a low pulse on
`~CASRAM`, an output later than the window and one that does not come back,
and gives the direction, length and end of a glitch; that the heartbeat test sees
a counter of the wrong length; and the calibration with and without the
wire. `u301_judge_test.py` checks the verdict of `bench.py u301` with a
stand-in for the exerciser: what passes, and what fails for which reason.
The PIO programs themselves (`u301.pio`) are not simulated.
`make -C tools/bench/sim u301-ref` compares the C reference model with
`ref_u301.py` for all 2^21 vectors (about a minute).

## Not covered

In U1401 mode:

- U1402 and the 5 V side of the bus: everything here runs at 3.3 V.
- The load of the real data bus, and the drive strength it needs (see the
  firmware's design above).
- The 6510's real write data hold time: the exerciser holds write data
  30 ns after `PHI2` falls (`t_dhold`), and U1401 keeps the last sample
  taken while it still sees `PHI2` high, through U1402 on the board.
- The real timing of the 6510, the VIC-II and the CPLD; the margins measured
  here say how much of it the firmware can absorb.
- The EEPROM and the I2C link to the supervisor.

## iCE40 loader

[`ice40-loader/`](ice40-loader) loads U301's configuration (`u301.bin`) into
an iCE40HX1K over slave SPI from a WeAct RP2350B board, with the
`Compact64Ice40` library that the supervisor uses (#86), and reports
`CDONE` and the timing. It is for the iCE40 test board (#271, next section),
which has U301's chip and the same configuration pins. Not tried on hardware
yet: the test board has not been made.

The sketch uses the supervisor's GPIOs, so the library runs with the same
pins and the same SPI block (SPI1) as on the main board:

| WeAct GPIO | Signal | iCE40 pin (VQ100) | Direction | Notes |
| ---------- | ------ | ----------------- | --------- | ----- |
| 20 | `PLA_RESET` | 44 (`CRESET_B`) | to the iCE40 | The test board has a 4.7k pull-down (R5, as R307) |
| 31 | `PLA_CDONE` | 43 (`CDONE`) | from the iCE40 | The test board has a 10k pull-up to 3.3 V (R6, as R306); the WeAct pin has no pull |
| 45 | `PLA_SS` | 49 (`SPI_SS`) | to the iCE40 | Driven as a GPIO |
| 46 | `PLA_SCK` | 48 (`SPI_SCK`) | to the iCE40 | SPI1 SCK, 18.75 MHz by default |
| 47 | `PLA_SDI` | 46 (`SPI_SI`) | to the iCE40 | SPI1 TX |
| 44 | `PLA_SDO` | 45 (`SPI_SO`) | from the iCE40 | Only read as a diagnostic, with the pin's pull-down |
| 14 | `PLA_ENABLE` | 90 (`GBIN0`) | to the iCE40 | Low until `enable 1` |

Connect the WeAct board to the test board's configuration headers J5 to J8
with the bench ribbon cables, GPIOn to GPIOn, and keep the cables short. JP1
on the test board chooses its 3.3 V: its own USB-C supply or the WeAct
board's 3V3 pin. The iCE40 is not 5 V tolerant. The board's README has the
pinout and the order in which to power the boards.

Build and upload; `build.sh` embeds `u301.bin`, from `U301_BIN` or built
with the OSS CAD Suite (`../README.md`):

```sh
OSS_CAD_SUITE=/path/to/oss-cad-suite BOARD=weact firmware/build.sh ice40-loader <port>
```

At start-up the sketch loads the image once, with up to three attempts, as
the supervisor will. Commands over USB serial (115200 baud, one per line):

| Command | Does |
| ------- | ---- |
| `info` | Image size, SHA-256, build ID and origin, the pins, the SPI clock, `PLA_ENABLE`, and the result of the start-up load |
| `load [n]` | Loads the image n times (default 1), one line per load, then a summary |
| `bad` | Loads a copy with one bit flipped in the middle: the iCE40's CRC check must reject it, so the line must say `bad expected no-cdone` |
| `spi <hz>` | SPI clock to ask for, 1000000 to 25000000; the RP2350 rounds it down to its peripheral clock divided by an even number |
| `reset` | `PLA_ENABLE` low and `CRESET_B` low: the iCE40 drops its configuration |
| `enable 0\|1` | `PLA_ENABLE`; refused while `CDONE` is low |
| `cdone` | `CDONE` and `SPI_SO` now |

A load line looks like this:

```text
load ok spi_hz=18750000 dma=1 clear_us=1201 image_us=13760 cdone_clocks=104 total_us=15100 sdo_reset=0 sdo_clear=1 cdone=1
```

(the numbers are what the timing should give, not a measurement). `clear_us`
is the wait after `CRESET_B` rises (at least 1200 us), `image_us` the
image, `cdone_clocks` the clocks after the image until `CDONE` read high (104
when it is high at the first look), `sdo_reset` and `sdo_clear` the level of
`SPI_SO` during the reset and after the wait (the iCE40 drives it high once it
has cleared its memory). The statuses are `ok`, `no-cdone` (the iCE40
rejected the image or a wire is bad), `cdone-high` (`CDONE` was high while
the iCE40 was clearing its memory: no pull-down from the chip, check the
wiring and the supply), `timeout` and `image`.

What to check on the test board:

- `load 100` at the default clock and with `spi 25000000`: every load `ok`.
- `bad`: `no-cdone`, and a `load` after it `ok` again.
- The heartbeat output (pin 100) toggles with `~CAS`, and with
  `PLA_ENABLE` low every output is high; then the logic tests of #225.
- On a scope: `CRESET_B`, `SPI_SS`, `SPI_SCK` and `CDONE` follow the
  sequence in `libraries/Compact64Ice40/src/ice40_load.h`, and `SPI_SCK`
  does not pause during the image.

## SWD loader

[`swd-loader/`](swd-loader) writes the flash of a second RP2350 board over
SWD, with the `Compact64Swd` library and the program in `../swd-flash` that
the supervisor will use for U1401, U1501 and U1601 (#343).

The loader is a WeAct RP2350B board, and so is the target. The sketch uses the
supervisor's GPIOs for U1401:

| Loader GPIO | Target | Notes |
| ----------- | ------ | ----- |
| 17 | `RUN` | Only pulled low, never driven high: the target needs its own pull-up |
| 18 | `SWCLK` | |
| 19 | `SWDIO` | With the loader's pull-up |
| GND | GND | Next to the SWD wires |

Keep the wires short. Do not connect the two boards' 3V3 or VBUS: each has
its own USB cable. No debug probe may be connected to the target.

**The target's flash is overwritten** by `write`, and `ram` stops whatever it
runs. Nothing touches the target until a command does.

```sh
BOARD=weact firmware/build.sh swd-loader <loader port>
BOARD=weact firmware/build.sh keymap
firmware/bench/swd-loader/swd_load.py <loader port> firmware/build/weact/keymap/keymap.ino.bin
```

`swd_load.py` needs pyserial. It sends the image in pieces as the sketch asks
for them, and restarts the target. Commands over USB serial (one per line):

| Command | Does |
| ------- | ---- |
| `info` | Pins and their levels, half a clock, size of the program for the target |
| `half <ns>` | Half an `SWCLK` period, 20 to 10000, default 1000. The code around it adds to that |
| `connect [n]` | n times: restarts the target, connects, stops it with a rescue reset, halts both cores, and reads its IDs. A line for the first and for each failure, then a summary |
| `ram [kb]` | Random words into the target's RAM and back, default 64 KB, at most 256 |
| `write <size>` | Writes an image; `swd_load.py` does this |
| `read <addr> <n>` | n words of the target's memory, at most 1024, after `connect` or `ram` |
| `hold` | `RUN` low |
| `run` | Lets go of SWD and restarts the target |

What to check:

- `connect`: `cpuid` is `411fd210` (Cortex-M33 r1p0), and `chip_id` ends in
  `0004927` (RP2350). Then `connect 1000` without a failure.
- `ram 256`: `ok`, no wrong words. The same with a shorter `half` until it
  fails, for the margin.
- `write` of a small and of a large image: `write ok`, and the target starts
  it and shows up on USB.
- Stop `swd_load.py` in mid-write (or pull the loader's USB plug), then `run`:
  the target stays in its boot ROM and shows up as a USB drive. The next
  `write` works.
- With the wire to `SWDIO` or `RUN` off, `connect` and `write` report an
  error and do not hang.

After `write error: program stopped`, the lines `core0` show where the
target's core is and its fault registers.

First run on 2026-12-30, with two WeAct boards and short wires: 256 KB of RAM
without a wrong word at every `half` from 1000 down to 20 (420 kHz to about
3 MHz with the code around it), 1000 connects without a failure, and images of
74 and 85 KB written in 6 to 7 s at the default, or about 5 s with a `half` of
100 or 20. Both started. After a write that was
cut off, the target stayed in its boot ROM and could be written again. The
wires were not taken off, and no controller of the main board was a target.
## iCE40 test board

U301, the iCE40HX1K that replaces the PLA, is tested on its own small board:
[`hardware/bench-tools/ice40-test-board`](../../hardware/bench-tools/ice40-test-board)
(#271). It has U301's chip on U301's pins, a configuration side for the
board that runs the iCE40 loader (#232) with the supervisor's GPIO numbers,
and an exerciser side with the bench cable pinout and the GPIO map of its
README. Both sides use the bench ribbon cables, GPIOn to GPIOn.
