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
make -C tools/cia/test usbhost  # the hook of CIA 1's USB host, and its start on the board
make -C tools/cia/test keyboard # the USB keyboard, from its reports to the port lines
make -C tools/cia/test handover # how core 1 takes up CIA 1's keys
make -C tools/cia/test restore  # RESTORE's pulse on ~NMI
make -C tools/cia/test gate     # the board builds' driver gate
make -C tools/cia/test clock    # a build below 300 MHz does not compile
```

| Test | What it checks |
| ---- | -------------- |
| `test/lorenz.c` | Runs the 18 CIA programs of Wolfgang Lorenz's C64 Emulator Test Suite on a minimal C64: floooh's cycle-stepped 6502 (`m6502.h`), 64 KB of RAM, both CIAs and the raster line. The programs check timers, interrupts, one-shot mode, force load and PB6/PB7 at single-cycle resolution against tables measured on a real C64. The KERNAL routines they call are traps or a few bytes of our own code; no ROM image is needed. |
| `test/unit.c` | What the suite does not cover: reads of ICR around a timer's interrupt, writes to CRB around an underflow of timer A that timer B counts, reset state, ports, `~PC`, `~FLAG`, time of day with alarm, latches, divider and values that are no BCD, and the serial port with the cycles of `CNT`, `SP` and the interrupt. |
| `test/core.c` | The model as the controllers' bus loop runs it (`cia_core.h`) against the reference model (`cia6526.c`): 20 million cycles of random accesses and inputs, aimed at busy timers, interrupts, TOD alarms and the serial port, go through both. After every cycle all registers and outputs must be the same. |
| `test/busrules.c` | The rules the controllers' bus loop may rely on, measured on the bench exerciser's 6510 traffic (`firmware/bench/exerciser/cia_cpu.c`): a CIA read comes at least 4 cycles after a CIA write, no write falls in a cycle in which the VIC-II has the bus, and every non-JAM opcode, interrupts and RDY stalls occur. |
| `test/matrix.c` | CIA 1's keyboard matrix (#183): the controller's tables (`cia_matrix.h`) against cases worked out by hand (the KERNAL's scan, a reversed scan, ghosting, joysticks through keys) and against the exerciser's own model (`firmware/bench/exerciser/matrix_ref.h`) on random keys and lines. |
| `test/usbhost.cpp` | The hook that serves CIA 1's USB host while `PHI2` runs (`firmware/cia/usb_host.cpp`, #228), against a small model of TinyUSB's enumeration (`usbhost_stubs/`): the enumeration ends whenever `PHI2` starts during it, and the hook stops asking the stack when nothing goes on. Then RESTORE (#92) from a keyboard's reports to the pulse on `~NMI`, in steps of 1 us: a held key, bounce, repeated presses, too many keys at once, `~NMI` low already, unplugging, two keyboards. It also makes the stack end in a panic or a failed assert at many times (through the same linker `--wrap` as the firmware), and checks that the keys are released, the port loses its power for 0.5 s, the stack starts again without losing a spin lock, and a panic from elsewhere still stops the program. And the start on the board (`firmware/cia/board_watch.h`), in one loop with the driver gate (#276): with `PHI2` the gate opens after 50 ms and the host starts, without it or with noise neither does, and the gate closes when `PHI2` stops. |
| `test/keyboard.cpp` | The USB keyboard (#12), from its HID reports to the levels on CIA 1's port lines and what PRA and PRB read, through the firmware's own code (`usb_host.cpp`, `usb_keys.c`, Compact64Keys, `board_cia1.c`, `cia_matrix.c`, `board_restore.c`, `watch_hook.h`): 43 keys at many phases of the hook, Shift, Shift Lock, ghosting, `~LP`, joysticks on both ports, too many keys, unplugging with keys down, two keyboards, RUN/STOP in the matrix before RESTORE's pulse, keys while `PHI2` stands still, and random keys on three keyboards with random port outputs and joysticks. The expected levels come from the exerciser's own matrix model. It prints the longest time from a report to the matrix. |
| `test/restore.c` | RESTORE's pulse (`firmware/cia/restore.h`, #92): its length with turns on time and late, presses during a pulse, `~NMI` held low by something else, and the wrap of the clock. |
| `test/gate.c` | The board builds' driver gate (`cia_gate.c`, #276): it opens only after steady `PHI2` for 50 ms, and closes when `PHI2` stops or goes on at another rate. |
| `test/handover.c` | How CIA 1's keys go from core 0 to core 1 (#290): random keys and port levels, with port writes and timer changes of PB6 and PB7 while core 0 works out the lines and while core 1 has yet to take them, a second change before the first is taken, keys set up in short steps as for the USB keyboard, with port writes between them and changes given up half way, and both cores as two threads. After every step the lines must match the exerciser's model. It includes `cia_bus.c` with stand-ins for the SDK (`test/bus_stubs`); it does not measure time. |

`lorenz` takes options before the program files: `-v` prints each test's
screen output, `-k` answers the test's "press a key" after an error so that
it reports every mismatch, `-t` traces CIA 1 accesses with their cycle
numbers to stderr, and `-8521` runs the new CIA revision.

`unit`, `lorenz` and `core` run twice: built as the firmware is by default, and
with the timer B bug of most 6526s (`CIA_TIMER_B_BUG=1`, see
[below](#the-timer-b-bug)).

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

A pass of the controllers' bus loop starts when the access has been sampled,
40 clocks after `PHI2` rises, and has to set the ready flag before the read
driver takes the image, 71 clocks after the next rise: 348 clocks after its
own rise at 110 % PAL and 300 MHz, 375 at 100 %. Two tuning builds
(`firmware/build.sh`) show how close it gets; each adds 10 to 20 clocks to a
pass:

- `DEFS=CIA_BUS_TRACE=1` records the cycle counts of every pass of the last
  batch, and the DUT's `trace` command prints them as `tr` lines
  (`cia_bus.h`). `passes.py` reads one or more such dumps and shows, in
  clocks from the rise, when the passes start, set the ready flag and end,
  per kind of access, and the latest ones:

  ```sh
  python3 tools/cia/passes.py dut-trace.txt
  ```

- `DEFS=CIA_BUS_TRACE=2` counts all passes: `trace` prints how many there
  were since the last `trace`, how many waited for their first word, and a
  histogram of the ready flag's time after the sample in bins of 16 clocks,
  also for the passes that began late.

## Status

- **6526 (default):** all 18 Lorenz programs pass.
- **Time of day and serial output (#362):** compared with test programs whose
  expected results were made on real chips, see below.
- **Timers and their interrupts (#378):** all of VICE's `ciavarious`,
  `cia-timer` and `CIA-AcountsB` programs that compare results pass for new
  chips. For old chips they all pass with `CIA_TIMER_B_BUG=1`; in the default
  build, which leaves out that fault of the old chips, `ciavarious` 3, 3a, 4
  and 8 and `cia-timer-oldcias` fail, as expected. Of `dd0dtest`, six tests
  fail for the old chips and three for the new ones, with either setting, see
  below.
- **8521 (`CIA_MODEL_8521`): experimental.** The boards use the 6526. The
  model differs in one thing: the interrupt comes one cycle earlier. It also
  never has the timer B bug (below), whatever the build option says. VICE's
  programs for the new chips confirm both (`irqdelay`, `icr-test`,
  `ciavarious`, `cia-timer`, the serial port's `sp-test` and `cia-sdr-icr`
  tables). The Lorenz suite's tables are for the 6526, so 11 of 18 pass, as
  expected.

### References

| Source | What was used |
| --- | --- |
| [VICE's test programs](https://svn.code.sf.net/p/vice-emu/code/testprogs/CIA/), folders `tod`, `shiftregister`, `irqdelay`, `ciavarious`, `cia-timer`, `CIA-AcountsB`, `dd0dtest` | 6502 programs that compare with tables or results from real C64s with old and new CIAs. They ran on the model outside this repository: most have no licence of their own, so none is included. What they show is in `test/unit.c`, as our own tests. |
| [The 8521 from the die](https://6502.org/forum/viewtopic.php?f=4&t=7418), Frank Wolf and Dieter Müller | A schematic of the 8521R1, read to explain the results. |
| [MOS 6526 data sheet](https://archive.org/details/mos_6526_cia_recreated) | What the chip is meant to do. |

### Time of day and serial port

What came from the test programs, and not from the data sheet:

- **After a reset** the clock stands still at 1:00:00.0 until the tenths are
  written.
- **50/60 Hz divider:** it begins again only when a stopped clock is started,
  not when the tenths are written while it runs. It is compared with 5 or 6
  only at an edge, so a switch to 50 Hz after the fifth edge makes this one
  tenth 11 edges long.
- **Values that are no BCD** count on in binary, digit by digit; only 9, and 5
  in a high digit, carry.
- **Serial output:** `CNT` and `SP` follow timer A's underflow by three
  cycles. The interrupt comes four cycles after the 15th underflow, not at
  the 16th. A switch of the direction within a byte sets the interrupt too.
  With timer A's latch at 0 nothing is shifted.

Not known, for want of a measurement on a real chip:

- **Serial input:** the model samples `SP` and sets the interrupt in the cycle
  that sees `CNT` rise. In the 8521's schematic both come some cycles later.
- **`SP` between a switch to output and the first bit:** the model keeps the
  last level.
- **Reading the hours while CRB bit 7 selects the alarm:** the model latches
  the time. The 8521's schematic does not.
- **Differences between batches:** 6526s with the date code 4485 give other
  results in VICE's `cia-sdr-icr` programs. The model follows the others.

### Timers and interrupts

Two differences from the chips showed in VICE's programs. `test/unit.c`
tests both:

- **Timer B counting timer A's underflows:** whether an underflow counts is
  settled by CRB in the cycle of the underflow. A write to CRB in the next
  cycle, in which timer B counts it, is too late (`ciavarious` 6 and 8, page
  J, and `CIA-AcountsB`). The programs show this for a start of timer B. That
  a stop, a change of the mode and the level of `CNT` behave alike is an
  assumption, which fits the structure of the chip.
- **The "timer B bug" of the 6526** was missing. It is now a build option, off
  by default, see the next section.

#### The timer B bug

On most 6526s a read of ICR in the cycle that sets timer B's flag loses the
flag, but the interrupt still comes. ICR then reads `$80`. Timer A has no such
fault.

It was found on real machines: George Hug (The Transactor, February 1989, page
62) saw it in five of six C128s and two of three C64s, and it went with the
chip when that was swapped. VICE's `ciavarious` and `cia-timer` tables, from
real chips, have it for the 6526 and not for the 6526A and the 8521.

The controllers do without it, as the newer chips do: a program meant for every
C64 cannot rely on it, and it can cost a program that polls ICR a byte, for
instance in RS-232 transfers in both directions at once. Everything else, with
the cycle in which the interrupt comes, stays that of the chosen model, the
6526 by default.

`CIA_TIMER_B_BUG=1` gives it to the 6526 setting, to compare with an old chip or
its tables. It is fixed when the firmware is built, so that the default build
has no work for it in the bus loop:

```sh
DEFS=CIA_TIMER_B_BUG=1 FREQ=300 firmware/build.sh cia1
```

On the bench, build the exerciser with the same setting: its model gives the
expected values.

#### What stays different

The model does not follow the chips here, as that would make the passes of the
controllers' bus loop longer. Only accesses to ICR in two cycles in a row show
it, as `INC $DD0D,X` makes them, or on the 8521 a read in the cycle in which an
interrupt arises. `dd0dtest` tests just that:

- **Two reads in a row** (6526: tests 0C to 0E; 8521: 17 to 19): the second
  one still sees bit 7 on the 6526, and all bits on the 8521. In the model the
  first read clears them at once. On the 8521 the interrupt output also comes
  a cycle later after a read in the cycle of the source. A trial version with
  all of this took some 50 more instructions in every pass that reads ICR, and
  2 or 3 more in a quiet one.
- **Two writes in a row** (6526: tests 11 to 13): the second write of the mask
  acts a cycle earlier on an interrupt that is about to start.

Two other failures came from the small C64 that the programs ran on, not
from the model: it had no raster interrupt (`CIA-AcountsB`), and its KERNAL
delay at `$E518` returned at once (`ciavarious` 3, pages E, I, L and M).
`cia-b-counts-a` makes the tables for the others and compares nothing.

The packed model does the work for serial output only while a byte is shifted,
but then nearly every cycle has some. The pass times with the serial port at
full speed have to be measured again on the bench (`CIA_BUS_TRACE`), with the
exerciser built from the same sources.

The third-party material is described in
[`third_party/README.md`](third_party/README.md).
