<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- SPDX-FileCopyrightText: 2026 Compact 64 contributors -->

# Simulation of the whole computer

The bench tests and the host tests look at one controller at a time. This
simulation (#306) puts them together on one bus, on the host: a 6510 runs the
bring-up ROM (#259) from reset, and every byte it reads or writes goes through
U301's logic and U1401's firmware, as on the main board.

```bash
make -C tools/system                              # build it, run all scenarios
make -C tools/system RUN='-v bringup_pal'         # one of them, with the log and the screen
make -C tools/system RUN='-p /tmp map_*'          # some, with a picture of each (.ppm)
make -C tools/system RUN='-f fault_*'             # each fault to the end of the ROM
```

It needs x86-64 Linux, `g++` with C++20, GNU binutils, Python 3, cc65 (folder
in `CC65`, or on the `PATH`) and Verilator (from the OSS CAD Suite in
`OSS_CAD_SUITE`, or on the `PATH`). `JOBS` scenarios run at the same time.

## What it shows, and what it does not

It is a functional simulation in steps of half a bus cycle. After each change
of a level the simulation waits until every part has settled. So it shows that
the parts agree on **what** happens in each phase: who drives the bus, which
byte, which address bit is on which pin, in which order things start.

It does **not** show **when**. A firmware loop that is too slow by 10 ns works
here. U1401's core 0 copies a loaded program into RAM in one moment here, so
the simulation cannot show what the copy does to core 1's timing. Nanoseconds
are the subject of the [timing budget](../timing) and the bench tests, and
analogue behaviour needs the board.

One thing had to be taken from the budget. At the end of the 6510's half of
the cycle, `~CAS` rises and AEC and PHI2 fall within some 25 ns. U301 and the
multiplexers follow each edge, but the controllers do not react faster than
that, so the simulation lets them react after the last one. Two scenarios give
them the time after each edge, in two orders (`bringup_cas_first`,
`bringup_edges`). Two others show what depends on the budget here:
`fault_aec_early`, where U1401 puts character ROM data into the end of a CIA
register write (#314), and `fault_bank_writes_cas`, where the option
`BUS_BANK_SOURCE=1` takes a write to the RAM under `$DD00` for one to CIA 2.

The simulation is also only as right as the wiring in `machine.cpp`, which was
written from the main board README and the pin headers, not generated from the
schematic.

## What is real and what is a model

| Part | In the simulation |
|---|---|
| U1401 (RAM, ROM, colour RAM) | **Real source**, unmodified: `firmware/u1401` in its board build with `bus.c`, `gate.c`, `u1401.ino` and the ROM image of `rom_image.py`. Its PIO programs run as assembled in `bus.pio.h` |
| CIA 1 and CIA 2 (U1501, U1601) | **Real source**, unmodified: `firmware/cia` and `Compact64Cia`, with their PIO programs, in the scenarios `*_firmware`, `bringup_edges` and `fault_aec_early`. The others use only the 6526 model `cia6526.c` from the same library, called directly, because that is faster |
| U301 | **Real source**: `u301.v` and `casram_delay.v`, compiled by Verilator. The delay has no length here |
| Supervisor | **Real source**: the state machine `startup.c`. Its hardware functions (`sv_hw.h`) are played by the simulation: the clock synthesizer always answers, and the load of U301 always works |
| Virtual drive | **Real source**, in the scenarios `serial_*`: core 1 of the supervisor, `drive.cpp`, `iec.c`, `dos.c`, `disk_write.c` and `d64.c`. The disk is an image in memory, made by `programs/make_d64.py` |
| I2C link to the supervisor | **Real source** in the controllers (`Compact64Link`), in the scenarios with their firmware. The I2C blocks are models that pass whole bytes, without bits or arbitration. The supervisor asks them with its own `controllers.c`; `link_firmware` is a test of ours |
| Programs from the SD card | **Real source**, in the scenarios `media_*`: the supervisor's `launch.c`, `launch_card.c`, `u1401_load.c`, `tape.c`, `drive_card.c` and `controllers.c`, the SD card driver and FatFs, `Compact64Link` and `Compact64Load` in the controllers, `c64tape.c`, and the launcher that runs on the C64. `media.c` does what `loop()` in `supervisor.ino` does. The SD card, the I2C blocks (byte by byte, no bits) and the state machine of the tape output are models. `c64tape_rp2350.c`, which feeds that state machine by DMA, is not in here |
| ROM images in the EEPROM | **Real source**: `Compact64RomStore` and `store.c` in U1401, and in the scenarios `roms_*` the supervisor's `rom_write.c`. The EEPROM (`eeprom.cpp`) is a model that takes whole transfers, with its write cycles of 5 ms. In the other scenarios none is fitted, and U1401 serves the images it was built with |
| Firmware from the SD card | **Real source**, in the scenarios `firmware_write_*`: the supervisor's `firmware_write.c` and `startup.c`, the SWD host `Compact64Swd`, and the flash program of `firmware/swd-flash`. The SWD port of the chips is the model of `tools/swd/test`, and `chips.c` has their flash. The images on the card are stand-ins with the right header and tag, and random bytes: the controllers' firmware is compiled for the host here, and a controller starts it only if its flash holds every byte of the image |
| KERNAL and BASIC for these | A stand-in of our own (`programs/os.s`): READY., the keyboard, `RUN`, `SYS`, `LOAD` from tape, and three KERNAL entries. It shows that the parts work together, not that they work with the real KERNAL |
| Bring-up ROM | **Real source**, built by its own `build.py` |
| RP2350B | Model (`rp2350/`): GPIOs, the PIO instructions these programs use, DMA, SIO, FIFOs, and two cores. The firmware is compiled for the host, so no Arm code runs. `rp2350/sdk.h` stands in for the Pico SDK. When the supervisor switches a controller off and on, its firmware starts again with fresh variables. Something that is not modelled ends the simulation with an error |
| 6510 | Model: `m6502.h` of the bus exerciser, with the port at `$00` and `$01` added |
| VIC-II | Model (`vic.cpp`): the order of accesses, bad lines, sprites, BA and AEC, interrupts, collisions, and the picture |
| KERNAL for the serial bus | A program of our own (`programs/serial.s`), written from the documented protocol. It has the protocol's steps, but it is not the KERNAL, and its timing is its own |
| SID | Model: only the two read registers that the ROM looks at |
| U305, U505, U506, U508, U1602, pull-ups | Model (`machine.cpp`) |

On `main` the supervisor's own `sv_hw_u301_load()` does not load U301 yet, so
the real computer would stay in reset; `startup_no_loader` shows that the
state machine does so. All other scenarios run as if the loader were there.

## How it finds errors

- **The ROM's own tests**, from its result block at `$0200`.
- **A scoreboard** that knows from the 6510's writes alone what memory should
  hold, and from the documented memory map (written down a second time in
  `machine.cpp`, not taken from U301) which chip should answer. It checks every
  read of the 6510, every fetch of the VIC-II and every colour, and that never
  two chips drive the data bus.
- **All of U1401's memory** compared with the scoreboard's at the end.
- **The picture**, read back from the pixels with the character set.

## Scenarios

- `startup*`: order of the supervisor's start-up, U1401's bus gate, the reset
  button, a `~RESET` that is still held from outside after the start-up or a
  soft reset, and the start without a loader for U301.
- `bringup_*`: the whole bring-up ROM. PAL, NTSC, with the CIA controllers'
  firmware, with `BUS_BANK_SOURCE=1` in U1401, and with the edges at the end of
  the cycle far apart, in two orders, the second with late write data.
- `bank_vector*`: with `BUS_BANK_SOURCE=1`, U1401 takes the 6510's fetch of its
  reset vector for a reset. A program (`programs/vector.s`) reads `$FFFC` and
  `$FFFD` with other cycles in between, which must not change the VIC-II bank,
  and a reset in bank 0 has to clear U1401's copy of CIA 2's port A.
  `bank_vector_clean` leaves out the short pulses on `~KERNAL` that U301 gives
  here while the address settles. They hid the fault that this is a test for
  (#288); whether a real board has them is not known.
- `map_*`: a test program (`programs/memmap.s`) reads every 4 KB page in all
  eight settings of `$01`, without a cartridge, with 8K, 16K and Ultimax, and
  shows the VIC-II all four banks.
- `serial_*`: a 6502 program opens a file on the virtual drive over ATN, CLK
  and DATA, loads it, reads the status, and starts it. The loaded program
  checks its own bytes. Once with the CIA model, once with the CIA firmware.
  In `serial_short_reset`, `~RESET` goes low for 20 us in the middle of the
  file name and of the LOAD, while the drive's loop is away as in a call of its
  DOS: the drive resets once, and the C64 that has started again loads it all.
- `link_firmware`: the supervisor's place on the I2C bus asks all three
  controllers who they are, and writes and reads a register, while the 6510 and
  the VIC-II use their buses. `link_ntsc` does the same on an NTSC machine.
  Both check that the CIA controllers were told the video standard, and that the
  build IDs (#358) in the registers and in the supervisor's log are the ones of
  the sources.
- `media_*`: a `.prg` on the SD card goes over the I2C link into RAM and
  starts; the launcher is called with the reset button, shows folders and
  starts a program; a `.tap` plays into CIA 1's FLAG; `CD:` on the virtual
  drive changes to a `.d64` on the card, also after short resets in the middle
  of a `CD:`; `LOAD"$/DISKS",8` lists a folder of the card; a game on two disks
  gets its second one from `drive swap` or from the swap key in CIA 1's
  firmware; in `media_launch_disk*` the launcher starts such a game from the
  image of disk 1, and the game finds that disk in the drive that `$BA` names, or
  starts without it if the card is pulled out; in `media_drive_save*` a program saves
  a file to an image on the card and loads it again, also after a reset, with a
  reset while the file goes to the card, and with the card pulled out during the
  SAVE, and the scenario then reads the image on the card; the reset button held for 5 s
  clears RAM; a short press in the middle of a start ends it
  (`media_button_cancels`); a `~RESET` from outside
  in the middle of a start leaves the C64 alone, also one of 20 us that the
  supervisor's main loop does not see, and one that is held for longer than the
  start ends it.
- `media_drive_1541*`: the emulated 1541 (#408) with a fast loader of our own. The supervisor's
  `drive_1541.cpp` and the model in `Compact64Drive` are the real sources. The drive
  runs the test ROM of `tools/drive1541`, put on the card as `/roms/1541.bin`; the C64 runs
  `programs/fast.s` in place of the KERNAL. Both sides count cycles. The C64 first moves ATN
  and compares DATA with what the drive's ATN gate should make of it, for both states of ATNA, and the
  drive counts the edges. Then it loads a file, writes
  a sector and reads it back, gets another disk and starts its program, and the
  scenario compares the whole image on the card. The variants:
  - `_reset`: `~RESET` low for 20 us in the middle of a transfer while core 1 is away; and at the end
    `drive mode dos`, which waits for the motor until another reset;
  - `_late`: core 1 is away for 20 to 150 us again and again while the C64 sends and while it moves
    ATN: outputs come late, but every bit has to be right;
  - `_hold`: a flash write that stops core 1, and `drive mode dos` during a transfer, which is not cut;
  - `_launch`: a start as from the launcher;
  - `_firmware`: the CIA controllers' firmware.

  The cores and state machines still take no time here, except that the 1541's sampling runs once per
  microsecond, so these scenarios do not say whether core 1 is fast enough:
  `firmware/bench/drive-speed` does.
- `roms_write*`: a board without ROM images refuses to start. `roms write`
  brings them from the SD card into U1401's EEPROM, and the C64 starts with
  them and runs a program. A second `roms write` leaves the EEPROM alone. In
  `roms_write_cut` U1401 is switched off in the middle of the write: the board
  refuses to start again, and the next `roms write` succeeds.
- `firmware_write_*`: a controller with a blank flash stops the start-up with
  its code (41 to 43). `firmware write` writes it from the SD card, the C64
  starts, and a second write replaces the firmware while it runs. In
  `firmware_write_cut` the board is switched off in the middle of the write: it
  refuses to start, and the next write succeeds. All of them check that SWD is
  used only with `~RESET` and `PLA_ENABLE` low and the other two controllers in
  reset, and that their flash does not change. In `fault_swd_swap` the SWD lines
  of the two CIA controllers are crossed: the command fails and erases nothing.
- `write_end`: the end of each write gets a fixed number of PIO clocks between
  the moment U1401 can see `~CHAROM` fall and the last sample of the byte. The
  timing budget leaves at most 7 (#314). With 12 clocks (`fault_write_end`)
  the load has to fail.
- `fault_*`: one wiring fault each, such as crossed bank lines, a select with
  the wrong polarity or a missing CIA. The table in `main.cpp` names what has to
  notice each of them: tests of the ROM, the scoreboard, or both. The scenario
  passes only if all of these do. They show that the checks above can fail.

## A fault that it does not see

With AEC stuck high at U1401 (`unseen_aec_u1401_high`), the whole bring-up ROM
passes and the scoreboard finds nothing. U1401 then takes the `~COLORAM` of
each VIC-II cycle for a colour RAM access of the 6510 and drives a colour onto
D0 to D3, until its own answer to the VIC-II replaces it. Here only the last
value counts. On the board it is a matter of timing, so AEC at U1401 has to be
checked with an oscilloscope; neither this simulation nor the ROM can do it.

## A known fault

When the 6510 writes a byte that the VIC-II is already pointing at in the
next half cycle, U1401 gives the VIC-II the value from before the write
(#313). The scoreboard counts these fetches apart from the wrong ones and
prints them; everything else has to be right.
