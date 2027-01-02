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
| `test/unit.c` | What the suite does not cover: reset state, ports, `~PC`, `~FLAG`, time of day with alarm and latches, the serial port. |
| `test/core.c` | The model as the controllers' bus loop runs it (`cia_core.h`) against the reference model (`cia6526.c`): 20 million cycles of random accesses and inputs, aimed at busy timers, interrupts, TOD alarms and the serial port, go through both. After every cycle all registers and outputs must be the same. |
| `test/busrules.c` | The rules the controllers' bus loop may rely on, measured on the bench exerciser's 6510 traffic (`firmware/bench/exerciser/cia_cpu.c`): a CIA read comes at least 4 cycles after a CIA write, no write falls in a cycle in which the VIC-II has the bus, and every non-JAM opcode, interrupts and RDY stalls occur. |
| `test/matrix.c` | CIA 1's keyboard matrix (#183): the controller's tables (`cia_matrix.h`) against cases worked out by hand (the KERNAL's scan, a reversed scan, ghosting, joysticks through keys) and against the exerciser's own model (`firmware/bench/exerciser/matrix_ref.h`) on random keys and lines. |
| `test/usbhost.cpp` | The hook that serves CIA 1's USB host while `PHI2` runs (`firmware/cia/usb_host.cpp`, #228), against a small model of TinyUSB's enumeration (`usbhost_stubs/`): the enumeration ends whenever `PHI2` starts during it, and the hook stops asking the stack when nothing goes on. Then RESTORE (#92) from a keyboard's reports to the pulse on `~NMI`, in steps of 1 us: a held key, bounce, repeated presses, too many keys at once, `~NMI` low already, unplugging, two keyboards. It also makes the stack end in a panic or a failed assert at many times (through the same linker `--wrap` as the firmware), and checks that the keys are released, the port loses its power for 0.5 s, the stack starts again without losing a spin lock, and a panic from elsewhere still stops the program. And the start on the board (`firmware/cia/board_watch.h`), in one loop with the driver gate (#276): with `PHI2` the gate opens after 50 ms and the host starts, without it or with noise neither does, and the gate closes when `PHI2` stops. While `PHI2` runs, the watcher must not return (#385): two and a half hours, in which the clock and the count of the cycles wrap, then wrong rates and a `gate_mode` from a debug probe, which must take effect within a second. |
| `test/keyboard.cpp` | The USB keyboard (#12), from its HID reports to the levels on CIA 1's port lines and what PRA and PRB read, through the firmware's own code (`usb_host.cpp`, `usb_keys.c`, Compact64Keys, `board_cia1.c`, `cia_matrix.c`, `board_restore.c`, `watch_hook.h`): 43 keys at many phases of the hook, Shift, Shift Lock, ghosting, `~LP`, joysticks on both ports, too many keys, unplugging with keys down, two keyboards, RUN/STOP in the matrix before RESTORE's pulse, keys while `PHI2` stands still, and random keys on three keyboards with random port outputs and joysticks. The expected levels come from the exerciser's own matrix model. It prints the longest time from a report to the matrix. |
| `test/restore.c` | RESTORE's pulse (`firmware/cia/restore.h`, #92): its length with turns on time and late, presses during a pulse, `~NMI` held low by something else, and the wrap of the clock. |
| `test/gate.c` | The board builds' driver gate (`cia_gate.c`, #276): it opens only after steady `PHI2` for 50 ms, and closes when `PHI2` stops or goes on at another rate. The watcher's own check (`cia_gate_keep()`, #385) must give the same answer as the gate for 200,000 windows, many of them at the limits. |
| `test/watch.c` | When core 0 leaves the port pins (#385): `cia_bus_watch_ports()` itself, from `cia_bus.c`, with a clock that goes on each time it is read. With the check it stays for as long as `PHI2` runs, asks once a second, only in the high half of `PHI2`, and TOD goes on; it returns when the check fails, or soon after `PHI2` stops. It does not measure time. |
| `test/handover.c` | How CIA 1's keys go from core 0 to core 1 (#290): random keys and port levels, with port writes and timer changes of PB6 and PB7 while core 0 works out the lines and while core 1 has yet to take them, a second change before the first is taken, keys set up in short steps as for the USB keyboard, with port writes between them and changes given up half way, and both cores as two threads. After every step the lines must match the exerciser's model. It includes `cia_bus.c` with stand-ins for the SDK (`test/bus_stubs`); it does not measure time. |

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
- **8521:** a setting of the model (`CIA_MODEL_8521`), with the interrupt
  one cycle earlier. The suite's tables are for the 6526, so 11 of 18 pass
  as expected; the 8521 differences are not verified yet.
- **Time of day, serial port:** tested against the data sheet only.

The third-party material is described in
[`third_party/README.md`](third_party/README.md).
