# CIA model tests

Host tests of the 6526 model that the CIA controllers U1501 and U1601 share
([`firmware/libraries/Compact64Cia`](../../firmware/libraries/Compact64Cia),
#182). They run without hardware:

```sh
make -C tools/cia/test          # all tests
make -C tools/cia/test unit     # unit tests only
make -C tools/cia/test lorenz   # Lorenz test suite only
make -C tools/cia/test core     # the bus loop's model against the reference
make -C tools/cia/test busrules # the bus rules of the bench's 6510 traffic
make -C tools/cia/test matrix   # CIA 1's keyboard matrix
```

| Test | What it checks |
| ---- | -------------- |
| `test/lorenz.c` | Runs the 18 CIA programs of Wolfgang Lorenz's C64 Emulator Test Suite on a minimal C64: floooh's cycle-stepped 6502 (`m6502.h`), 64 KB of RAM, both CIAs and the raster line. The programs check timers, interrupts, one-shot mode, force load and PB6/PB7 at single-cycle resolution against tables measured on a real C64. The KERNAL routines they call are traps or a few bytes of our own code; no ROM image is needed. |
| `test/unit.c` | What the suite does not cover: reset state, ports, `~PC`, `~FLAG`, time of day with alarm and latches, the serial port. |
| `test/core.c` | The model as the controllers' bus loop runs it (`cia_core.h`) against the reference model (`cia6526.c`): 20 million cycles of random accesses and inputs, aimed at busy timers, interrupts, TOD alarms and the serial port, go through both. After every cycle all registers and outputs must be the same. |
| `test/busrules.c` | The rules the controllers' bus loop may rely on, measured on the bench exerciser's 6510 traffic (`firmware/bench/exerciser/cia_cpu.c`): a CIA read comes at least 4 cycles after a CIA write, no write falls in a cycle in which the VIC-II has the bus, and every non-JAM opcode, interrupts and RDY stalls occur. |
| `test/matrix.c` | CIA 1's keyboard matrix (#183): the controller's tables (`cia_matrix.h`) against cases worked out by hand (the KERNAL's scan, a reversed scan, ghosting, joysticks through keys) and against the exerciser's own model (`firmware/bench/exerciser/matrix_ref.h`) on random keys and lines. |

`lorenz` takes options before the program files: `-v` prints each test's
screen output, `-k` answers the test's "press a key" after an error so that
it reports every mismatch, `-t` traces CIA 1 accesses with their cycle
numbers to stderr, and `-8521` runs the new CIA revision.

### Two models

`cia6526.c` is written to be read: one step of the chip after the other. The
unit tests and the Lorenz suite run on it, and so does the bench exerciser.

The controllers step the model once per bus cycle, about 1 µs or some 300
clocks at 300 MHz, and have to do the bus work in that time too. They run
`cia_core.h`, the same model packed into a few words: both timers are stepped
at once, with their counters, latches and delay pipelines side by side in one
word each, and the other registers are kept as the bus interface shows them.
So every cycle costs about the same, whatever the timers do. `test/core.c`
checks that both models do the same; change `cia6526.c` first, then
`cia_core.h`.

### Pass traces

A tuning build of a controller with `DEFS=CIA_BUS_TRACE=1`
(`firmware/build.sh`) records the cycle counts of every pass of the last
batch; its `trace` command prints them as `tr` lines (the words are listed
in `cia_bus.h`). `passes.py` reads such a log and shows, in clocks from the
PHI2 rise, when the passes start, run the model's clock, get the access
word, set the ready flag and end, for all passes and per kind (clock before
or after the access, a read of ICR after the clock, writes, passes that end
behind), and the longest passes:

```sh
python3 tools/cia/passes.py dut-trace.txt --hz 300e6
```

`DEFS="CIA_BUS_TRACE=1 CIA_BUS_EARLY=0"` builds the same with the clock
always after the access, for comparison. A file with several `trace` dumps
is read batch by batch.

The trace takes about 20 clocks per pass, so at 110 % hardly a pass is in
time. The light trace, `DEFS=CIA_BUS_TRACE=2`, takes a few: per pass it only
counts what the pass did (`waited`, `had_a`, `early`, `waited_a`,
`icr_late`) and, if the clock did not go first, every reason that held
(`found_a`: the access word was in by the decision; `cnt`, `flag`: an edge;
`reload`: a timer reloads), and for the passes that waited for their rise
the clock of the ready flag from the start (min, max, and a histogram of
16-clock bins). Its `trace` prints the counts since the last `trace`, and
clears them:

```text
trace passes=... waited=... had_a=... early=... waited_a=... icr_late=... found_a=... cnt=... flag=... reload=... ready_min=... ready_max=...
trace ready <24 counts: 0-15, 16-31, ... clocks, the last one 368 and more>
end
```

`make -C tools/cia/test core` runs the decision itself (`cia_pass.h`: the
edges from the rise words and whether the clock goes first) on rise words
as the rise sampler pushes them, with random levels on the pins it does not
look at, and fails if the clock goes first in less than half of the passes
that are in time.

## Status

- **6526 (default):** all 18 Lorenz programs pass.
- **8521:** a setting of the model (`CIA_MODEL_8521`), with the interrupt
  one cycle earlier. The suite's tables are for the 6526, so 11 of 18 pass
  as expected; the 8521 differences are not verified yet.
- **Time of day, serial port:** tested against the data sheet only.

The third-party material is described in
[`third_party/README.md`](third_party/README.md).
