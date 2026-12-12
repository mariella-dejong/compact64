# CIA model tests

Host tests of the 6526 model that the CIA controllers U1501 and U1601 share
([`firmware/libraries/Compact64Cia`](../../firmware/libraries/Compact64Cia),
#182). They run without hardware:

```sh
make -C tools/cia/test          # all tests
make -C tools/cia/test unit     # unit tests only
make -C tools/cia/test lorenz   # Lorenz test suite only
make -C tools/cia/test quiet    # the model's fast paths against a reference
make -C tools/cia/test busrules # the bus rules of the bench's 6510 traffic
```

| Test | What it checks |
| ---- | -------------- |
| `test/lorenz.c` | Runs the 18 CIA programs of Wolfgang Lorenz's C64 Emulator Test Suite on a minimal C64: floooh's cycle-stepped 6502 (`m6502.h`), 64 KB of RAM, both CIAs and the raster line. The programs check timers, interrupts, one-shot mode, force load and PB6/PB7 at single-cycle resolution against tables measured on a real C64. The KERNAL routines they call are traps or a few bytes of our own code; no ROM image is needed. |
| `test/unit.c` | What the suite does not cover: reset state, ports, `~PC`, `~FLAG`, time of day with alarm and latches, the serial port. |
| `test/quiet.c` | The model's fast paths: 8 million cycles of random accesses and inputs, aimed at busy timers, interrupts, TOD alarms and the serial port, run through the model and through a reference build of it without fast paths (`test/ref_cia.c`, `CIA_FAST_PATHS 0`). After every cycle the whole state, every register and every output must be the same. A quarter of the writes store what the register holds already; those that `cia_write_noop()` calls no-ops are left out, as the bus loop does. |
| `test/busrules.c` | The rules the controllers' bus loop may rely on, measured on the bench exerciser's 6510 traffic (`firmware/bench/exerciser/cia_cpu.c`): a CIA read comes at least 4 cycles after a CIA write, no write falls in a cycle in which the VIC-II has the bus, and every non-JAM opcode, interrupts and RDY stalls occur. |

`lorenz` takes options before the program files: `-v` prints each test's
screen output, `-k` answers the test's "press a key" after an error so that
it reports every mismatch, `-t` traces CIA 1 accesses with their cycle
numbers to stderr, and `-8521` runs the new CIA revision.

### Fast paths

The controllers step the model once per bus cycle, about 1 µs or some 300
clocks at 300 MHz, so the model has fast paths. Most cycles are quiet: no timer
reloads or underflows, no pipeline change, no serial port activity and no
`CNT` edge. In them only the running counters, the interrupt pipeline,
`~PC` and `~FLAG` edges move, and `cia_clock_quiet()` does just that; the
model counts ahead how many cycles stay quiet (`quiet`). Writes and reads
that leave the timers' behaviour alone keep it quiet, for example a latch
load into a stopped timer or a CRA/CRB write that leaves START, ONESHOT,
INMODE and LOAD. Other CRA/CRB writes keep it quiet too while the timer is
at least 2 away from an underflow: its pipeline moves in the quiet cycles
(`quiet_pipes`, `cia_quiet_pipes_w()`) until it is steady or counting
again. A timer running from a latch of 0 underflows in every cycle, the
same way each time, which quiet cycles also take (`quiet_loop`).
`cia_clock_full()` has fast paths of its own for the usual timer cases.
Building with `CIA_FAST_PATHS 0` turns them all off; `test/quiet.c` compares
the two builds.

## Status

- **6526 (default):** all 18 Lorenz programs pass.
- **8521:** a setting of the model (`CIA_MODEL_8521`), with the interrupt
  one cycle earlier. The suite's tables are for the 6526, so 11 of 18 pass
  as expected; the 8521 differences are not verified yet.
- **Time of day, serial port:** tested against the data sheet only.

The third-party material is described in
[`third_party/README.md`](third_party/README.md).
