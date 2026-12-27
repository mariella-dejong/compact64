# Firmware

Firmware for the microcontrollers of Compact 64, written in C against the
Raspberry Pi Pico SDK and built with the Arduino tools and the
[arduino-pico](https://github.com/earlephilhower/arduino-pico) core, which
contains the Pico SDK.

| Path | Contents |
| ---- | -------- |
| `u1401/` | RAM and ROM controller (U1401, #11): the bench build of #159 and the board build of #258, see [U1401 board build](#u1401-board-build) |
| `cia/` | CIA controllers U1501 (CIA 1, #25) and U1601 (CIA 2, #68), one sketch for both. For now the bench build of #182 |
| `supervisor/` | Supervisor U1301 (#46): the start-up sequence of #48, soft reset, status LEDs, and the virtual drive on the serial bus (#99, off by default); see [supervisor/README.md](supervisor/README.md). Host tests in [`tools/supervisor/test`](../tools/supervisor/test) |
| `bench/exerciser/` | Bus exerciser for the bench tests of U1401 (#159) and the CIA controllers (#182), see [bench/README.md](bench/README.md) |
| `libraries/Compact64Bus/` | Header-only library shared by the sketches: U1401's pin map and the test patterns |
| `libraries/Compact64Cia/` | The 6526 model of the CIA controllers (#182), also used by the exerciser; host tests in [`tools/cia`](../tools/cia/README.md) |
| `libraries/Compact64Link/` | The supervisor's I2C link (#229): the target and register map of U1401, U1501 and U1601 (`c64link.h`) |
| `bringup-rom/` | The bring-up ROM (#259), a diagnostic 6502 program of our own in place of the KERNAL for the first boards, see [bringup-rom/README.md](bringup-rom/README.md) |
| `launcher/` | The C64-side launcher (#97), a 6502 program that the supervisor loads to let the user pick a program from the SD card, see [launcher/README.md](launcher/README.md) |
| `libraries/Compact64Load/` | U1401's side of the direct RAM load (#97) on the link's registers 0x20 to 0x23, see [Direct RAM load](#direct-ram-load); host tests in [`tools/load`](../tools/load/test/test_load.c) |
| `libraries/Compact64Clock/` | Programs the clock synthesizer (Y1202, #76) for PAL or NTSC, for the supervisor (#156); see [Clock synthesizer](#clock-synthesizer) |
| `libraries/Compact64Ice40/` | Loads an iCE40's configuration over slave SPI: the supervisor's loader for U301 (#86), see [Loading U301](#loading-u301) |
| `bench/ice40-loader/` | Bench sketch that loads `u301.bin` into the iCE40 test board (#225) with that library, see [bench/README.md](bench/README.md#ice40-loader) |
| `libraries/Compact64Sd/` | The supervisor's SD card (#96): card detect, SPI mode, FatFs, `.prg`, `.d64`, `.t64` and `.tap`, the folder and image model and the settings file, see [SD card](#sd-card); host tests in [`tools/sd`](../tools/sd/README.md) |
| `libraries/Compact64Keys/` | USB keyboard to C64 keyboard matrix for CIA 1 (#12): the key mapping, Shift Lock and RESTORE, documented in its [README](libraries/Compact64Keys/README.md); host tests in `tools/keys/test` |
| `build.sh` | Builds and uploads a sketch with `arduino-cli` |
| `u301_image.py` | Makes `u301_image.h`, U301's configuration file as a C array, for the sketches that load U301 |
| `azure-pipelines.yml` | Azure Pipeline: builds every sketch and publishes the images, see [Continuous integration](#continuous-integration) |

The host side of the bench test is in [`tools/bench`](../tools/bench).

## Building

You need `arduino-cli` (it is also inside the Arduino IDE 2) and version
6.3.2 of the arduino-pico core, the one the pipeline uses:

```sh
arduino-cli config add board_manager.additional_urls \
    https://github.com/earlephilhower/arduino-pico/releases/download/global/package_rp2040_index.json
arduino-cli core update-index
arduino-cli core install rp2040:rp2040@6.3.2
```

Then, from the repository root:

```sh
firmware/build.sh u1401                    # compile
firmware/build.sh exerciser /dev/ttyACM0   # compile and upload
BOARD=weact firmware/build.sh u1401        # for a WeAct RP2350B board
FREQ=300 firmware/build.sh cia1            # CIA 1 controller; cia2 for CIA 2
FREQ=300 BOARD=weact firmware/build.sh cia1-usbhost  # CIA 1 with the USB keyboard host (#228)
firmware/build.sh clocksynth                # the clock synthesizer example
FREQ=300 firmware/build.sh u1401-board     # U1401's board build, stub ROM images
BOARD=weact firmware/build.sh ice40-loader # needs u301.bin, see below
firmware/build.sh supervisor                # the supervisor U1301
firmware/build.sh supervisor-drive          # ... with the virtual drive (#99)
make -C tools/supervisor/test               # its start-up and drive, on the host
```

`cia1-usbhost` uses the core's "Adafruit TinyUSB Host (native)" USB stack:
the USB port is a host, so the build has no USB serial (its bench console
and uploads are in [bench/README.md](bench/README.md), CIA 1's USB host).
The core's Adafruit TinyUSB library warns in its own sources and in a
header (`cdc_host.h`). Our files include it only through
`cia/tinyusb.h`, which turns that header's warning off around the include.
The warnings that remain, all in the library's own code, are listed in
`warnings/cia1-usbhost.txt`. The pipeline compares each build with that list
(`warnings/check.py`) and fails on any difference, so a new warning at a
place in the library, for example from one of its macros that we use, is not
hidden. A new version of the core needs a new list (`--update`).

Set `ARDUINO_CLI` if `arduino-cli` is not on your `PATH`. `CLEAN=1` builds
from scratch instead of reusing `arduino-cli`'s build cache. `TRACE_PINS=1`
builds U1401 with trace pins for the bench test's trace (bench/README.md).
`LINK=0` builds `u1401`, `cia1` or `cia2` without the supervisor's I2C
link (#229), for comparisons; `LOAD=0` builds `u1401` with the link but
without the direct RAM load (#97). (The CIA builds need `-DCIA_LINK=1
-DCIA_WATCH_HOOK=1` for the link, as the library reads the second too;
`build.sh` sets both.)
The port may be a link such as `/dev/serial/by-id/...`. U1401 and the CIA
controllers run at 150 MHz, the RP2350's rated speed, unless `FREQ` (in MHz)
says otherwise; the bench needs about 300 (bench/README.md). The exerciser
runs at 250 MHz, for 4 ns steps. Above 150 MHz they all raise the core
voltage from 1.10 to 1.20 V before they switch the clock (`c64bus_clock.h`):
at 300 MHz and 1.10 V, U1401 failed 5 to 17 % of its starts.
`BOARD` selects the board:

| `BOARD` | Board | FQBN |
| ------- | ----- | ---- |
| `rp2354b` (default) | An RP2354B board, as U1401 | `rp2040:rp2040:generic_rp2350:variantchip=RP2350B,flash=2097152_0` |
| `weact` | WeAct Studio RP2350B core board | `rp2040:rp2040:weact_rp2350b:flash=16777216_0` |

In the Arduino IDE, link or copy `libraries/Compact64Bus`,
`libraries/Compact64Cia`, `libraries/Compact64Clock`,
`libraries/Compact64Keys`, `libraries/Compact64Ice40`,
`libraries/Compact64Link`, `libraries/Compact64Load` and
`libraries/Compact64Sd` into the
`libraries` folder of your sketchbook. For
an RP2354B board select "Generic RP2350" with chip variant RP2350B and 2 MB
flash; then the CPU speed above, and open the sketch. `ice40-loader` needs
the generated `u301_image.h`, so build it with `build.sh`.

## Loading U301

U301, the iCE40HX1K that replaces the PLA, keeps its configuration in SRAM,
so the supervisor loads it at every power-up (#86), before it lets the other
controllers run. The loader is the `Compact64Ice40` library
(`libraries/Compact64Ice40/src/ice40_load.h`): Lattice's slave SPI sequence
(FPGA-TN-02001, FPGA-DS-02029) on SPI1 with DMA, 18.75 MHz by default, about
15 ms for the 32,220 bytes, with a status, timing and retries. The header
describes the sequence and where each wait comes from, and
[`tools/ice40`](../tools/ice40/README.md) tests it on the host against a
model of the iCE40's configuration port. The supervisor firmware itself does
not exist yet; until then the bench sketch `bench/ice40-loader` uses the
library.

**Where `u301.bin` comes from.** It is not in the repository
([Configuration file](../hardware/main-board/cpld/README.md#configuration-file)).
`build.sh` runs `u301_image.py` for the sketches that need it, which writes
`u301_image.h` into the build's output folder (for example
`build/weact/ice40-loader/u301/`), from:

1. `U301_BIN`, the path of a `u301.bin`, for example the `u301-<build>.bin`
   of the pipeline's `u301-configuration` artifact. The pipeline does this.
2. Otherwise a build with `hardware/main-board/cpld/ice40/build.sh`, with
   the OSS CAD Suite in `OSS_CAD_SUITE` or on the `PATH`. A different
   release than the pipeline's may give a different file; the script then
   says that the timing report differs from the committed `timing.txt`.

```sh
OSS_CAD_SUITE=/path/to/oss-cad-suite BOARD=weact firmware/build.sh ice40-loader
U301_BIN=~/Downloads/u301-configuration/u301-20261223.1.bin BOARD=weact firmware/build.sh ice40-loader
```

**Build ID.** The iCE40 has no USERCODE, and the supervisor does not ask U301
what it runs: it always loads what it carries. The header gives the
firmware `U301_IMAGE_SIZE`, `U301_IMAGE_SHA256`, `U301_BUILD_ID` (the
first 16 hex digits of the SHA-256) and `U301_IMAGE_ORIGIN` (the pipeline
build, or a local build with the tool versions and the commit of
`hardware/main-board/cpld`). The build is reproducible, so the same sources
and tools give the same ID.

The PIO programs are in `u1401/bus.pio`, `bench/exerciser/exerciser.pio`,
`libraries/Compact64Cia/src/cia_bus.pio`, `cia/cia_bank.pio` and
`supervisor/edge_count.pio`; the Arduino
tools do not assemble them, so the generated `.pio.h` files are in the
repository. After changing a program, run the `pioasm` that comes with the
core:

```sh
pioasm=$(echo ~/.arduino15/packages/rp2040/tools/pqt-pioasm/*/pioasm)
$pioasm -v 1 -o c-sdk firmware/u1401/bus.pio firmware/u1401/bus.pio.h
$pioasm -v 1 -o c-sdk firmware/bench/exerciser/exerciser.pio firmware/bench/exerciser/exerciser.pio.h
$pioasm -v 1 -o c-sdk firmware/libraries/Compact64Cia/src/cia_bus.pio firmware/libraries/Compact64Cia/src/cia_bus.pio.h
$pioasm -v 1 -o c-sdk firmware/cia/cia_bank.pio firmware/cia/cia_bank.pio.h
$pioasm -v 1 -o c-sdk firmware/supervisor/edge_count.pio firmware/supervisor/edge_count.pio.h
```

## U1401 board build

`firmware/build.sh u1401-board` builds U1401's firmware for the main board
(#258), from the same sketch as the bench build (`U1401_BOARD=1`). It differs
from the bench build in three ways.

**Pins until the rails are up.** U1401 runs from `+3V3`, which is always on,
and the supervisor lets it run while the other rails are still off (main
board README, RAM and ROM replacement, Power and back-feeding). So D0 to D7
and `COLORD0` to `COLORD3` stay inputs until the rails are up, and become
inputs again when they go down. The firmware cannot see the rails, but it
sees `~CAS` (GPIO47): the VIC-II makes it in every half cycle once it has
`CAN+5V` and its clocks, also before a 6510 is fitted. A PWM slice counts its
falling edges, and core 0 checks the count every millisecond
(`u1401/gate.c`):

- The drivers go on after 50 ms in a row with 800 to 2600 edges per ms. The
  board makes about 1970 at PAL and 2045 at NTSC.
- They go off after 2 ms in a row outside that range, for example when
  `~CAS` stops.

The supervisor (#235) holds `~RESET` for at least 100 ms after it found the
clocks good, so the pins are driven before the 6510 starts.

The serial command `gate [auto|open|closed]` shows the gate and can force it,
for the bench. The gate does not open by itself during the exerciser's runs:
a batch gives about 985 edges per ms, but lasts only about 0.5 ms, and
`~CAS` stops between batches. So use `gate open` there for ordinary runs. To
see the gate open and close by itself, it needs a continuous `~CAS`, which no
exerciser command gives: load a small sketch on the exerciser's board that
makes a square wave of about 985 kHz on GPIO47 with a PWM slice and leaves
all other pins as inputs. Host tests of the gate are in
[`tools/u1401/test`](../tools/u1401/test) (`make -C tools/u1401/test`).

**ROM images.** The BASIC, KERNAL and character ROM images are embedded at
build time from files named by `U1401_BASIC` (8 KB), `U1401_KERNAL` (8 KB) and
`U1401_CHAR` (4 KB). `u1401/rom_image.py` checks their sizes and writes
them as a header into the build folder, never into the repository: the
Commodore images are not part of this project (NOTICE.md). Each one that is
not set is replaced by a stub. The stub KERNAL changes the border colour in a
loop (`INC $D020`) and the stub character ROM draws a box for every
character, so that a first board shows signs of life without any ROM image.
RAM and colour RAM start at zero. `info` reports the ROM ID (the first 16
hex digits of the SHA-256) and which parts are stubs. Loading the images
from the EEPROM U1403 comes later (#52, #229).

```sh
U1401_KERNAL=~/roms/bringup.bin FREQ=300 firmware/build.sh u1401-board
```

**Drive strength without USB.** The board build starts D0 to D7 and
`COLORD0` to `COLORD3` at 12 mA with fast edges (`U1401_DRIVE_MA`,
`U1401_DRIVE_FAST`; the bench build keeps 2 mA and slow edges). On the board
there is no USB, so the strength can be changed over SWD in `u1401_board`, a
structure at a fixed symbol (see the next section):

| Offset | Field | |
| ------ | ----- | - |
| `0x00` | `magic` | `0x31343155` ("U141") |
| `0x04` | `version` | 1 |
| `0x08` | `drive_ma` | 2, 4, 8 or 12 |
| `0x0C` | `drive_fast` | 1 fast edges, 0 slow |
| `0x10` | `drive_mask` | bits 0 to 7 D0 to D7, bits 8 to 11 `COLORD0` to `COLORD3` |
| `0x14` | `drive_seq` | increment it after writing the three fields above |
| `0x18` | `drive_applied` | the last `drive_seq` applied (at once) |
| `0x1C` | `gate_mode` | 0 automatic, 1 always open, 2 always closed |
| `0x20` | `gate_open` | 1 while D and `COLORD` are driven |
| `0x24`, `0x28` | `gate_opens`, `gate_closes` | since start |
| `0x2C` | `cas_per_ms` | falling `~CAS` edges in the last millisecond |
| `0x30` | `uptime_ms` | |
| `0x34` | `rom_stub_mask` | bit 0 BASIC, 1 KERNAL, 2 character ROM: stubs |
| `0x38` | `board_build` | 1 in the board build |

The access counters are in `bus_stats` (`u1401/bus.h`). The serial commands
of the bench build stay in the board build: on the board they are unused,
on the bench they are the way in. `drive` goes through `u1401_board` as well.

## Debug probe and OpenOCD

On the main board, U1401, U1501 and U1601 have no USB. Their SWD headers
J1401, J1504 and J1603 (#169), and the supervisor's J1305, are the way to
load firmware and to read memory while it runs (#255).

**Probe.** A Raspberry Pi Pico or Pico 2 with Raspberry Pi's `debugprobe`
firmware (`debugprobe_on_pico.uf2` or `debugprobe_on_pico2.uf2` from its
releases) is a CMSIS-DAP probe: GPIO2 is SWCLK and GPIO3 is SWDIO. The Pico 2
build should also run on a spare WeAct RP2350B board, which has the same
GPIO2 and GPIO3; this is untested. Wire it to the 1x3 header:

| Header pin | Signal | Probe |
| ---------- | ------ | ----- |
| 1 | SWCLK | GPIO2 |
| 2 | GND | GND |
| 3 | SWDIO | GPIO3 |

Connect GND first. The probe runs from its own USB; do not connect its
3.3 V.

**OpenOCD.** It needs RP2350 support (`target/rp2350.cfg`): Raspberry Pi's
build of OpenOCD, for example the one the Pico SDK's tools install, or a
newer upstream one. To flash a build and start it:

```sh
openocd -f interface/cmsis-dap.cfg -f target/rp2350.cfg -c "adapter speed 5000" \
    -c "program firmware/build/rp2354b/u1401-board-300mhz/u1401.ino.elf verify reset exit"
```

To read a variable of the running firmware, find its address in the `.elf`
and read it without stopping the cores (OpenOCD reads over the AHB access
port while the cores run):

```sh
arm-none-eabi-nm firmware/build/rp2354b/u1401-board-300mhz/u1401.ino.elf | grep -E ' (u1401_board|bus_stats)$'
openocd -f interface/cmsis-dap.cfg -f target/rp2350.cfg -c "adapter speed 5000" \
    -c init -c "mdw 0x2000135c 15" -c exit
```

`mww` writes a word the same way, for example `drive_ma` and then
`drive_seq` of `u1401_board`. `arm-none-eabi-nm` is in the arduino-pico
core's `pqt-gcc` tools. The address in the example is only an example: it
changes with every build.

**Rules on the board:**

- A controller only runs while its `RUN` is high, from the supervisor or from
  its override header J1402, J1505 or J1604 (#172). With `RUN` low the probe
  cannot reach it.
- The supervisor's GPIOs drive the same SWD lines through R1405 and R1406
  (and their counterparts for U1501 and U1601), for #53. While a probe is
  connected, the supervisor must leave them as inputs. The start-up firmware
  of #48 (PR #235) leaves them in their reset state, as inputs.
- Program the supervisor itself through J1305 the same way, with the
  controllers' `RUN` low or their bus pins as inputs (the start-up order).

## Clock synthesizer

`libraries/Compact64Clock` is the supervisor's (U1301) driver for the clock
synthesizer Y1202 (MS5351M) at 0x60 on I2C0, GPIO40 and GPIO41 (#76, #156):

- `c64clock_program()` writes the register set of a standard with the
  outputs disabled, in AN619's order (outputs off and powered down, PLL,
  multisynths, outputs powered up, PLL reset 0xAC), waits for the PLL to lock
  and reads every configuration register back. Only the bits that do
  something on the 10-pin part are compared: not the bits of CLK3 to CLK7
  (bit 7 of 22 and 23, bits 7:6 of 24), not reserved bits (15, 28, 44, 52,
  60, 165 to 167, 183), which the MS5351M may not keep; the masks are in
  `tools/clock/si5351_check.py` and still need a register dump of the real
  part (#158). `c64clock_set_outputs()` enables the outputs later, once
  `CAN+5V` is up (#48), and reads back only the enables of CLK0 to CLK2
  (bits 2:0 of register 3). Errors (no answer, bus held low,
  no lock, a register that reads back wrong) come back as a code and a
  report with the register concerned.
- `c64clock_bus_init()` clears the bus first (nine clocks on SCL and a
  stop), and every call does the same after a bus timeout, so that a retry
  starts on a free bus. The bus is shared with U1401 and the CIA
  controllers, which the supervisor resets through `RUN`, possibly in the
  middle of a transfer.
- PAL is the default (`C64CLOCK_STANDARD_DEFAULT`). `c64clock_parse_standard()`
  reads "PAL" or "NTSC", for a setting on the SD card.
- `c64clock_frequencies()` gives the exact clocks of a standard, including
  `PHI0` for the chip check of #50: 985.249 kHz (PAL) and 1.022727 MHz
  (NTSC).

The register values are in `src/c64clock_regs.h`, which
[`tools/clock/si5351_check.py`](../tools/clock/si5351_check.py) generates from
the Frequencies table of the main board README (System clocks), the only
source of the settings. After changing the table, run
`tools/clock/si5351_check.py --header`; the pipeline fails when the header is
out of date. The example sketch `examples/clocksynth` (`build.sh clocksynth`)
programs the synthesizer and takes the commands `pal`, `ntsc`, `verify`,
`on`, `off` and `status` over USB serial. The pipeline builds it so that the
library compiles; it has not run on hardware yet.

`make -C tools/clock/test` runs host tests of the library against a model of
the synthesizer on I2C0: both register sequences, the read-back with the bits
a 10-pin part does not keep, a part that does not answer during its
power-up, no lock, the lock time when reprogramming, and a slave that holds
SDA low. The pipeline runs them too; an agent without `make` or `cc` fails
the build.

## SD card

`libraries/Compact64Sd` is the supervisor's SD card (#96). The supervisor
firmware (#48) calls it; its example `examples/sdcard` (`build.sh sdcard`)
mounts a card and lists it over USB serial. None of it has run on hardware
yet.

- **Card:** SPI mode on SPI0 (GPIO34 to GPIO36, chip select GPIO39), 400 kHz
  until the card is ready, then 25 MHz; SDSC, SDHC and SDXC cards, with CRC
  checks on commands and data, a block with a bad CRC read again once
  (`c64sd_card.h`). The driver talks through a small bus interface, so the
  host tests run it against a card model.
- **Card detect:** GPIO33, debounced for 50 ms (`c64sd_detect.h`). The
  socket's drawing does not say whether the switch closes or opens with a
  card in; the library assumes low means a card (`C64SD_DET_CARD_LEVEL`),
  to be checked on the prototype.
- **File system:** [FatFs](libraries/Compact64Sd/src/fatfs/README.md) R0.16
  by ChaN, built in: FAT12, FAT16, FAT32 and exFAT, long file names in
  UTF-8, read and write. FatFs is plain C, so the host tests run the same
  code on RAM disks; it has a permissive BSD-style licence, and is the
  usual choice on small systems. The Arduino-Pico core's own SdFat (MIT,
  C++, tied to the Arduino SPI and file classes) and its FatFS library (set
  up for the flash) are not used.
- **Images:** `.prg`, `.d64` (35, 40 and 42 tracks, error tables), `.t64`
  and `.tap` (header and pulse stream) in `c64img.h`, listing and reading
  only, every offset and chain checked. `c64media.h` shows the card as
  folders and images, and an image as files with name, type, size and load
  address, for #97 and #99.
- **Settings:** `/compact64.ini`, `key = value` lines; `video = PAL` or
  `video = NTSC` (#156). No card, no file, no line or a wrong value give
  PAL (`c64set.h`). `c64set_video_t` has the values of the clock library's
  `c64clock_standard_t` (PAL 0, NTSC 1).
- **Both cores:** one lock guards the card, SPI0 and FatFs
  (`c64sd_lock.h`). Every FatFs call takes it by itself and gives up with
  `FR_TIMEOUT` after 1 s; card start-up, `f_mount` and `f_unmount` need it
  held. It is recursive per core and never for interrupt handlers. A
  time-critical loop, such as the virtual drive's bus loop on core 1 (#99),
  uses `c64sd_lock_try()` and comes back later, or leaves the card work
  (mounting an image) to core 0. With long file names FatFs needs about
  1.1 KB of stack per call.
- **Not yet:** USB mass storage for a PC, writing images, `.d71`, `.d81`
  and `.g64`, and the status indicator (#55).

## Direct RAM load

`libraries/Compact64Load` is U1401's side of the direct RAM load (#97): the
supervisor writes a program into a 64 KB staging buffer on U1401 over the
I2C link and commits it into the C64's RAM, at READY or at once. The
protocol (registers 0x20 to 0x23, chunks with a CRC-16, a CRC-32 of the
file, the start modes) is in
[supervisor/README.md](supervisor/README.md#launcher-and-direct-ram-load-97);
the supervisor's client is `supervisor/u1401_load.c`. None of it has run on
hardware yet.

- **Where it runs:** the link's block handlers, in I2C0's interrupt on core
  0, check each chunk and copy it into the staging buffer; a COMMIT is only
  recorded. `c64load_poll()` in core 0's main loop does the rest: the
  CRC-32, the copy into `bus_ram` and the VIC-II's table
  (`bus_poke_block()`, which runs from RAM), the timeouts and the READY
  detector. All of the long work runs with interrupts on, so the link keeps
  answering (WAITING) and never comes near the supervisor's 25 ms timeout;
  commands and chunks that arrive while the staging buffer is in use are
  dropped and counted (`refused`). The bench command `load` shows how long
  the last and the longest commit took (`commit_us`, `copy_us`);
  `loadstress` repeats the copy while the bench runs, or times whole
  commits. Core 1's bus loop is unchanged: the
  same code at the same address as without the load, and its accesses
  have priority on the bus fabric.
- **Cold reset (#88):** when the firmware has cleared the C64's RAM, it has
  to call `c64load_ram_cleared()`. That drops a commit that is still
  waiting, which would otherwise write into the clean RAM. A copy that has
  begun is over before the clearing starts, as both run in core 0's main
  loop.
- **READY:** read from RAM every 10 ms, nothing on the bus is watched:
  the cursor blinks (BLNSW $CC = 0), the keyboard buffer is empty (NDX $C6
  = 0), the cursor is in column 0 (PNTR $D3) and the row above it (TBLX
  $D6, screen at HIBASE $0288) starts with `READY.`, for 200 ms in a row.
  An old READY left in RAM does not count: the detector must have seen it
  go away since BEGIN, which the C64's reset does (RAMTAS clears pages 0
  and 2). The supervisor resets the C64 for every load.
- **The 6510 keeps running:** at READY it loops in the editor, which
  writes only BLNSW ($CC) and $0292, and every 1/50 s (1/60 s) the
  KERNAL's interrupt writes pages 0 to 3, the stack and the cursor's
  screen bytes. A commit at READY therefore waits for the interrupt (the
  jiffy clock at $A2 counts at its start) and copies 4 to 8 ms after it,
  when the interrupt is over and the next one is at least 8 ms away, so
  `copy_us_max` must stay below 8000; with
  no interrupt for 100 ms it copies anyway. If the 6510 writes a byte at
  the moment core 0 does, one of the two values wins and both copies
  (`bus_ram`, the VIC-II's table) hold it: `bus_poke()` reads `bus_ram`
  back until it stays.
- **Commit:** as in the design on #97: never $0000/$0001; pages $04 up,
  then $02 to $02FF and $0334 to $03FF, the vectors $0300 to $0333 last;
  a read back of $0400 up, without the screen memory, where the cursor
  flashes; then EAL, FA = 8, and for BASIC VARTAB and the
  line links, and the keys (`RUN`, `SYS<n>`, Return) with NDX last.
  TXTTAB must be $0801 and the keyboard buffer empty, or the load fails
  with the RAM untouched.
- **Memory:** 64 KB of staging buffer, so U1401's static RAM goes from
  52 % to 64 % of 512 KB.
- **Build:** on by default with the link; `LOAD=0` leaves it out.

## Continuous integration

[`azure-pipelines.yml`](azure-pipelines.yml) builds every sketch on pushes to
`main` and on pull requests that change `firmware/`, the 6510 emulator the
exerciser uses (`tools/cia/third_party/chips`), the clock synthesizer's
header generator (`tools/clock`), the supervisor's host tests
(`tools/supervisor`) or the host tests of the key mapping (`tools/keys`), on
the self-hosted `linux-x64` agents, with arduino-pico 6.3.2. A change to the
main board README does not start it, because that would run the whole firmware
build for every hardware change. If a change to the README's clock table makes
the header stale, the next firmware build fails instead. It:

- checks that the generated `.pio.h` files match their `.pio` sources;
- checks that the clock synthesizer header `c64clock_regs.h` matches the
  main board README (`tools/clock/si5351_check.py --check`);
- runs the host test of the supervisor's link (`make -C tools/link/test`);
- runs the host tests of the clock synthesizer library
  (`make -C tools/clock/test`);
- runs the host tests of the supervisor's start-up and virtual drive
  (`make -C tools/supervisor/test`); an agent without `make` or `cc` fails
  the build;
- runs the host tests of the USB keyboard mapping (`make -C tools/keys/test`);
  an agent without `make` or `cc` fails the build;
- tests the check of the compiler warnings (`warnings/test.py`);
- builds U1401 at 150 and 300 MHz, the CIA controllers (`cia1`, `cia2` and
  `cia1-usbhost`, CIA 1 with the USB host) at 300 MHz, the exerciser at 250 and 300 MHz, the iCE40 loader and the
  supervisor (without and with the virtual drive) at 150 MHz, and at 150 MHz
  the examples of the clock synthesizer (`clocksynth`), `Compact64Keys`
  (`keymap`) and the SD card (`sdcard`), which are not published, each for the
  RP2354B board and the WeAct board, with `CLEAN=1 build.sh`, and fails on any
  compiler warning that is not in the sketch's list in `warnings/` (only
  `cia1-usbhost` has one, for the core's Adafruit TinyUSB library);
- publishes five pipeline artifacts, `u1401-firmware`, `cia-firmware`,
  `exerciser-firmware`, `ice40-loader-firmware` and `supervisor-firmware`: the
  `.uf2` and `.elf` files named after the board, the clock and the build
  number (for example `u1401-weact-300mhz-20261125.1.uf2`), a `BUILD_INFO.txt`
  with the commit (and, for the loader, the build ID of the embedded
  `u301.bin`), and `SHA256SUMS`.

A second job, `cpld`, which also runs on changes to
`hardware/main-board/cpld/`, builds U301's configuration file `u301.bin`
(#93) with a pinned OSS CAD Suite release, runs the tests in
`hardware/main-board/cpld/test/run.sh` on it, fails if its timing report
differs from the committed `timing.txt`, and publishes the tested file as
the artifact `u301-configuration`, see
[Configuration file](../hardware/main-board/cpld/README.md#configuration-file).
The firmware job waits for it, downloads that artifact, checks it against
its `SHA256SUMS` and embeds it (`U301_BIN`), so the firmware only carries a
tested `u301.bin`, and fails when the `cpld` job fails.
It downloads the release once per agent (about 690 MB, checked against its
SHA-256) and keeps it in the agent's tools directory.

A third job, `launcher`, builds the C64-side launcher (#97) with `ca65` and
`ld65` from a pinned cc65 release, runs its host test
(`firmware/launcher/test`) and publishes `launcher.prg` and the C header
`launcher.h` for the supervisor as the artifact `launcher`, see
[launcher/README.md](launcher/README.md#building). cc65 has no Linux
binaries, so the job builds the two tools from the release's source archive
(checked against its SHA-256) once per agent and keeps them in the agent's
tools directory; this needs a C compiler and `make` on the agent. The same
job builds and tests the bring-up ROM (#259, `firmware/bringup-rom/test`) and
publishes its two images as the artifact `bringup-rom`.

### Setting it up in Azure DevOps

1. **New pipeline:** GitHub, repository `mariella-dejong/compact64` (service
   connection `mariella-dejong`), existing Azure Pipelines YAML file,
   path `firmware/azure-pipelines.yml`.
2. **No builds from forks.** The repository is public, and a pull request
   from a fork runs the fork's version of `azure-pipelines.yml` and
   `build.sh` on our agents. Nothing in the repository can prevent that, so
   it is switched off in Azure DevOps:
   - in the pipeline: Edit, the "..." menu, Triggers, Pull request
     validation: clear "Build pull requests from forks of this repository";
   - for the whole project as well: Project settings, Pipelines, Settings,
     "Limit building pull requests from forked GitHub repositories": "Do not
     build pull requests from forks".

   As a second line, the pipeline skips its stage when
   `System.PullRequest.IsFork` is true. A maintainer builds a fork's change
   after review by pushing it to a branch of this repository.

## Licence

Apache-2.0, see [LICENSE.md](../LICENSE.md).
