# Firmware

Firmware for the microcontrollers of Compact 64, written in C against the
Raspberry Pi Pico SDK and built with the Arduino tools and the
[arduino-pico](https://github.com/earlephilhower/arduino-pico) core, which
contains the Pico SDK.

| Path | Contents |
| ---- | -------- |
| `u1401/` | RAM and ROM controller (U1401, #11): the bench build of #159 and the board build of #258, see [U1401 board build](#u1401-board-build) |
| `cia/` | CIA controllers U1501 (CIA 1, #25) and U1601 (CIA 2, #68), one sketch for both. For now the bench build of #182 |
| `supervisor/` | Supervisor U1301 (#46): the start-up sequence of #48, soft and cold reset, status LEDs, settings in flash that survive a power loss (#111), and the virtual drive on the serial bus (#99, off by default); see [supervisor/README.md](supervisor/README.md). Host tests in [`tools/supervisor/test`](../tools/supervisor/test) |
| `bench/instrument/` | Bench instrument for the bring-up (#254): frequency counter, logic sampler and ADC recorder on a WeAct RP2350B, see [bench/instrument/README.md](bench/instrument/README.md); host side in [`tools/instrument`](../tools/instrument) |
| `bench/exerciser/` | Bus exerciser for the bench tests of U1401 (#159) and the CIA controllers (#182), see [bench/README.md](bench/README.md) |
| `libraries/Compact64Bus/` | Header-only library shared by the sketches: U1401's pin map, the test patterns, and the [heartbeat LEDs](#heartbeat-leds) |
| `libraries/Compact64Cia/` | The 6526 model of the CIA controllers (#182), also used by the exerciser; host tests in [`tools/cia`](../tools/cia/README.md) |
| `libraries/Compact64Clock/` | Programs the clock synthesizer (Y1202, #76) for PAL or NTSC, for the supervisor (#156); see [Clock synthesizer](#clock-synthesizer) |
| `libraries/Compact64Link/` | The supervisor's I2C link (#229): the target and register map of U1401, U1501 and U1601 (`c64link.h`) |
| `libraries/Compact64Load/` | U1401's side of the direct RAM load (#97) on the link's registers 0x20 to 0x23, see [Direct RAM load](#direct-ram-load); host tests in [`tools/load`](../tools/load/test/test_load.c) |
| `bringup-rom/` | The bring-up ROM (#259), a diagnostic 6502 program of our own in place of the KERNAL for the first boards, see [bringup-rom/README.md](bringup-rom/README.md) |
| `launcher/` | The C64-side launcher (#97), a 6502 program that the supervisor loads to let the user pick a program from the SD card, see [launcher/README.md](launcher/README.md) |
| `libraries/Compact64Ice40/` | Loads an iCE40's configuration over slave SPI: the supervisor's loader for U301 (#86), see [Loading U301](#loading-u301) |
| `bench/ice40-loader/` | Bench sketch that loads `u301.bin` into the iCE40 test board (#225) with that library, see [bench/README.md](bench/README.md#ice40-loader) |
| `bench/swd-loader/` | Bench sketch that writes another RP2350 board's flash over SWD (#343), see [bench/README.md](bench/README.md#swd-loader) |
| `libraries/Compact64Swd/` | An SWD host in plain C: memory, cores and flash of another RP2350, for writing the controllers' firmware from the supervisor (#343). Used by the supervisor's `firmware write` and by `bench/swd-loader/`; host tests in `tools/swd/test` |
| `swd-flash/` | The program that `Compact64Swd` puts into the other chip's RAM to write its flash with the boot ROM's functions; `build.py` makes a C array of it with the Arm compiler of Arduino-Pico |
| `libraries/Compact64Sd/` | The supervisor's SD card (#96): card detect, SPI mode, FatFs, `.prg`, `.d64`, `.t64` and `.tap`, the folder and image model and the settings file, see [SD card](#sd-card); host tests in [`tools/sd`](../tools/sd/README.md) |
| `libraries/Compact64RomStore/` | Keeps U1401's ROM images in the EEPROM U1403 (#52), see [ROM images in the EEPROM](#rom-images-in-the-eeprom); host tests in `tools/romstore/test` |
| `libraries/Compact64Keys/` | USB keyboard to C64 keyboard matrix for CIA 1 (#12): the key mapping, Shift Lock and RESTORE, documented in its [README](libraries/Compact64Keys/README.md); host tests in `tools/keys/test` |
| `libraries/Compact64Tape/` | The supervisor's virtual Datasette (#101): plays `.tap` images into the cassette port, see [Virtual Datasette](#virtual-datasette); host tests in [`tools/tape`](../tools/tape/README.md) |
| `libraries/Compact64SdUsb/` | The SD card as a USB drive for a PC (#96), next to the USB serial console, see [SD card as a USB drive](#sd-card-as-a-usb-drive) |
| `build.sh` | Builds and uploads a sketch with `arduino-cli` |
| `build_id.py` | Makes `c64build_id.h`, the build ID that U1401, U1501 and U1601 report to the supervisor, see [Build ID](#build-id) |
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
firmware/build.sh cia1                     # CIA 1 controller, 300 MHz; cia2 for CIA 2
firmware/build.sh cia1-usbhost             # CIA 1 with the USB keyboard host (#228), for the main board
BOARD=weact firmware/build.sh cia1-usbhost # the same for the bench, not for the main board
firmware/build.sh clocksynth                # the clock synthesizer example
firmware/build.sh romstore                  # the example of the ROM image store
FREQ=300 firmware/build.sh u1401-board     # U1401's board build, stub ROM images
BOARD=weact firmware/build.sh ice40-loader # needs u301.bin, see below
BOARD=weact firmware/build.sh swd-loader
firmware/build.sh supervisor                # the supervisor U1301; needs u301.bin
firmware/build.sh supervisor-drive          # ... with the virtual drive (#99)
make -C tools/supervisor/test               # its start-up, drive and settings, on the host
BOARD=weact firmware/build.sh instrument   # the bench instrument, 300 MHz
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

**USB keyboard.** `cia1-usbhost` puts the keys of the USB keyboard in CIA 1's
keyboard matrix (#12, `cia/usb_keys.c`). The
[README of Compact64Keys](libraries/Compact64Keys/README.md) has the key
mapping: positional by default, symbolic after Scroll Lock.

- The matrix model adds the ghosting and the joysticks (`cia_matrix.h`), so a
  program sees the same as with the original keyboard and its wiring.
- Several keyboards share the matrix (the host stack takes one hub with up to
  four devices; not tried yet). A key is up when it is up on all of them.
  Each keyboard has its own Shift Lock and mapping. Unplugging one releases
  its keys.
- If too many keys are down for a report (a keyboard then sends only error
  codes), the last good keys stay until the next good report.
- The firmware adds at most about 2.1 ms from a report to the matrix, plus 10
  ms if one report changes Shift together with a key, or if the C64 needs Shift
  for the key, as for cursor up. A key stays down for at least 25 ms, so that
  the KERNAL does not miss a short tap (see the library's README). How often the
  keyboard sends reports comes on top.
- The board build turns the keyboard port on once `PHI2` has run for 0.1 s:
  U1502 gets +5V only with the other rails, and U1501 runs before them
  (`cia/board_watch.h`). When the rails go down again, the driver gate of #276
  turns it off. On the bench, the console's `usb on` does it, as the port is
  on the PC there.
- The keyboard's LEDs do not show Shift Lock or the mapping yet.

**USB errors.** TinyUSB answers some errors on the bus, such as a wrong data
sequence bit, with a `panic()` that would stop the port pins, so the joysticks
too. `build.sh` links `panic()` and failed asserts through `cia/usb_host.cpp`
(`--wrap`). When one comes from TinyUSB, the firmware releases all USB keys,
turns the keyboard port off for 0.5 s, resets the USB controller and starts
the host again, and the keyboards enumerate anew, with their Shift Lock and
mapping at the start values. A keyboard with constant errors goes through this
again and again, about once a second. If the host cannot start again, the
port stays off until the next reset, and everything else goes on. The `usb`
line has `errors=`, `restarts=` and `error=`, the last message.

**A silent keyboard.** A keyboard that stops answering raises no error, and
its last keys would stay down. No reports is no sign of it: an idle keyboard
sends none for hours. TinyUSB does not help either. Its RP2 driver drops the
controller's timeout when a poll of the keyboard gets no answer, and a keyboard
whose program hangs may still answer the polls with NAK. So the firmware asks
the keyboard for its status (`GET_STATUS`, which every USB device must answer):

- 1 s after its last report or answer while one of its keys is down, and 10 s
  after it otherwise, or 0.5 s after a timeout on the bus. Typing asks for
  nothing.
- A refusal (STALL) is an answer too. Two failed requests in a row, each tried
  four times by TinyUSB, or no end of a request within 1 s, mean that the
  keyboard is silent: its keys are released, and the port goes off for 0.5 s
  and on again, as after an error. With a key down that takes at most about
  2 s. All keyboards on a hub start again with it.
- A device that has never answered this request since it was plugged in is not
  asked again, and is not taken for silent.
- If the keyboard does not enumerate after that, it has to be unplugged.

The `usb` line has `silent=`, the keyboards found silent, and `timeouts=`, the
turns that found the controller's timeout flag.

**Overcurrent.** U1502 pulls `USB_FLT` (GPIO47) low when the keyboard port
takes too much current. The hook looks at it every 16 ms. The port then goes
off, all USB keys are released, and the port is tried again after 2 s, then 4,
8, 16, 32 and 64 s, and from then on every 64 s. So a short gets current for
well under 0.1 s of each try, and a keyboard without the short works again
without a reset. After 64 s without a fault, the next wait is 2 s again. While
it waits, the `usb` line begins with `usb host=overcurrent`; `fault=` is the
flag now, `overcurrents=` the count and `wait_ms=` the last wait. Bench builds
(`BOARD=weact`) do not read the flag, as the exerciser drives GPIO47 there.

Neither has run on hardware; the host tests are in
`tools/cia/test/usbhost.cpp`.

**RESTORE.** **Page Up** on the USB keyboard is RESTORE (#92): one pulse of
about 20 us on `~NMI` per press, however long the key is held
(`cia/restore.h`, host tests in `tools/cia/test`). The pulse waits until the
keys of the same report are in the matrix, for at most 0.1 s, so the KERNAL
finds RUN/STOP (Esc) for RUN/STOP + RESTORE.

**Launcher hotkey.** `cia1-usbhost` watches the USB keyboard for **Alt + F12**
(either Alt key) and sets bit 0 of the link's `EVENTS` register (0x09,
`c64link.h`). The supervisor polls that register, starts the launcher (#97),
and clears the bit by writing a 1 to it. Neither key gives a C64 key in the
key mapping of #12, so no C64 program can see the hotkey or type anything
with it. `firmware/cia/launch_hotkey.h` has the exact rule, and
`tools/link/test` is its host test. The `usb` console line counts the
presses as `hotkeys=`.

**Disk swap key.** **Alt + F11** sets bit 1 of `EVENTS` in the same way: the
next disk of a game on several disks goes into the supervisor's virtual drive
(#99, `supervisor/README.md`, Swapping disks).

Set `ARDUINO_CLI` if `arduino-cli` is not on your `PATH`. `CLEAN=1` builds
from scratch instead of reusing `arduino-cli`'s build cache. `TRACE_PINS=1`
builds U1401 with trace pins for the bench test's trace (bench/README.md).
`LINK=0` builds `u1401`, `cia1` or `cia2` without the supervisor's I2C
link (#229), for comparisons; `LOAD=0` builds `u1401` with the link but
without the direct RAM load (#97). (The CIA builds need `-DCIA_LINK=1
-DCIA_WATCH_HOOK=1` for the link, as the library reads the second too;
`build.sh` sets both.)
`CCACHE=ccache` compiles through [ccache](https://ccache.dev) 4, if you have
it: most of each build is the core, which is the same for most sketches. The
images are the same with and without it.
The port may be a link such as `/dev/serial/by-id/...`. `FREQ` sets the clock
in MHz. Without it, `u1401-board` and the CIA controllers run at 300 MHz, and
the bench build `u1401` at 150 MHz, the RP2350's rated speed, although the
bench needs about 300 for it too (bench/README.md). The exerciser runs at
250 MHz, for 4 ns steps. Above 150 MHz they all raise the core voltage from
1.10 to 1.20 V before they switch the clock (`c64bus_clock.h`):
at 300 MHz and 1.10 V, U1401 failed 5 to 17 % of its starts.
`BOARD` selects the board:

| `BOARD` | Board | FQBN |
| ------- | ----- | ---- |
| `rp2354b` (default) | An RP2354B board, as U1401 | `rp2040:rp2040:generic_rp2350:variantchip=RP2350B,flash=2097152_0` |
| `weact` | WeAct Studio RP2350B core board | `rp2040:rp2040:weact_rp2350b:flash=16777216_0` |

In the Arduino IDE, link or copy `libraries/Compact64Bus`,
`libraries/Compact64Cia`, `libraries/Compact64Clock`,
`libraries/Compact64Keys`, `libraries/Compact64Ice40`,
`libraries/Compact64Link`, `libraries/Compact64Load`,
`libraries/Compact64RomStore`, `libraries/Compact64Sd`,
`libraries/Compact64Tape` and `libraries/Compact64SdUsb` into the
`libraries` folder of your sketchbook. For
an RP2354B board select "Generic RP2350" with chip variant RP2350B and 2 MB
flash; then the CPU speed above (300 MHz for `cia`), and open the sketch. `supervisor` and
`ice40-loader` need the generated `u301_image.h`, so build them with
`build.sh`.

## Build ID

`build.sh` gives the firmware of U1401, U1501 and U1601 a build ID (#358),
because the version in `c64versions.h` only changes when someone raises it.
The supervisor reads the ID over the I2C link and logs it, for example
`build=d525ac35-fed5713b`. `build.sh` prints it too.

- **First half, the sources:** a hash of the C and C++ files of the sketch and
  of the libraries in `libraries/` that it includes. U1501 and U1601 have one
  sketch, so also the same first half.
- **Second half, the options:** a hash of the board, clock, `-D` options, the
  version of Arduino-Pico and, for `u1401-board`, the ROM images built in.
- **The same sources give the same ID** in every folder, in the pipeline and
  on a machine without the Git history, as there is no commit, path or time
  in it. A change that is not committed gives another ID. So does a changed
  comment, although the firmware does the same.
- **From an ID to a commit:** check the commit out and run
  `python3 firmware/build_id.py <any folder> supervisor`. It prints the
  first half for both sketches.
- **It fits the image also without `CLEAN=1`:** `arduino-cli` decides by the
  files' times what to compile again, so it can miss a changed file with an
  old time. With every new ID, `build_id.py` therefore deletes our compiled
  files (not the core's), and `build.sh` fails if a source changes during
  the build.
- **Without `build.sh`** (the Arduino IDE) there is no ID, and the supervisor
  shows `build=unknown`.

`tools/link/test` tests the script.

## Board and clock

Two kinds of controller image cannot work on the main board, although they
start (#386):

- **Below 300 MHz:** at 150 MHz the read data comes about 520 ns after `PHI2`
  rises, when `PHI2` has already fallen. `build.sh` builds the CIA sketches
  for 300 MHz, and a lower `FREQ` does not compile (`cia/build_check.h`).
  `DEFS=CIA_ALLOW_SLOW=1` allows it, for measurements on the bench.
  The same goes for `u1401-board`, whose reads for the VIC-II are too slow at
  150 MHz; there it is `DEFS=U1401_ALLOW_SLOW=1`. The bench build `u1401` has
  no such check.
- **A bench build** (`BOARD=weact`): it always drives the data bus when it is
  selected, without the driver gate, and drives the interrupt line, `CNT` and
  `SP` push-pull, against other outputs on the main board.

So each image of U1401, U1501 and U1601 says what it was built for:

- **In the image:** the text `compact64-firmware:cia1:0.2;board,300000000L;`
  (`libraries/Compact64Link/src/c64fwtag.h`). `build.sh` checks it after the
  build.
- **Over the I2C link:** the registers `TARGET` and `MHZ` (`c64link.h`).

The supervisor **refuses a wrong image twice**: at the start-up, with code 44,
45 or 46, and in `firmware write` before it switches anything off. `board`
means the build for the main board: for U1401 that is `u1401-board`, on
either `BOARD`. The lowest clocks are in `c64versions.h` (`U1401_MIN_MHZ`,
`CIA_MIN_MHZ`).

## Loading U301

U301, the iCE40HX1K that replaces the PLA, keeps its configuration in SRAM,
so the supervisor loads it at every power-up (#86), before it lets the other
controllers run. The loader is the `Compact64Ice40` library
(`libraries/Compact64Ice40/src/ice40_load.h`): Lattice's slave SPI sequence
(FPGA-TN-02001, FPGA-DS-02029) on SPI1 with DMA, 18.75 MHz by default, about
15 ms for the 32,220 bytes, with a status, timing and retries. The header
describes the sequence and where each wait comes from, and
[`tools/ice40`](../tools/ice40/README.md) tests it on the host against a
model of the iCE40's configuration port. The supervisor calls it in the
`u301` step of its start-up (`supervisor/u301.c`, three attempts, code 31
on failure), and the bench sketch `bench/ice40-loader` uses it on its own.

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
`libraries/Compact64Cia/src/cia_bus.pio`, `cia/cia_bank.pio`,
`supervisor/edge_count.pio` and `libraries/Compact64Tape/src/c64tape.pio`; the
Arduino tools do not assemble them, so the generated `.pio.h` files are in the
repository. After changing a program, run the `pioasm` that comes with the
core:

```sh
pioasm=$(echo ~/.arduino15/packages/rp2040/tools/pqt-pioasm/*/pioasm)
$pioasm -v 1 -o c-sdk firmware/u1401/bus.pio firmware/u1401/bus.pio.h
$pioasm -v 1 -o c-sdk firmware/bench/exerciser/exerciser.pio firmware/bench/exerciser/exerciser.pio.h
$pioasm -v 1 -o c-sdk firmware/libraries/Compact64Cia/src/cia_bus.pio firmware/libraries/Compact64Cia/src/cia_bus.pio.h
$pioasm -v 1 -o c-sdk firmware/cia/cia_bank.pio firmware/cia/cia_bank.pio.h
$pioasm -v 1 -o c-sdk firmware/supervisor/edge_count.pio firmware/supervisor/edge_count.pio.h
$pioasm -v 1 -o c-sdk firmware/libraries/Compact64Tape/src/c64tape.pio firmware/libraries/Compact64Tape/src/c64tape.pio.h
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
Commodore images are not part of this project (NOTICE.md). Those not set are
replaced:

- **BASIC and KERNAL** by a stub. The stub KERNAL changes the border colour
  in a loop (`INC $D020`), so that a first board shows signs of life without
  any ROM image.
- **The character ROM** by the project's own character set
  (`u1401/default_charset.py`). It has the C64's order of characters, with
  both sets, so text and boxes on the screen look right. Its shapes are drawn
  for this project and differ a little from the original.
  `u1401/default_charset.py` prints it, or writes the 4 KB image.

At start, U1401 loads the images from the EEPROM U1403
([ROM images in the EEPROM](#rom-images-in-the-eeprom), #52), and serves
each built-in one only where the EEPROM has no good image, or only a stub.
It then checks all three in RAM once more, and the supervisor reads the
result over the I2C link before it lets the C64 start. The supervisor
refuses a stub, unless `bringup stubs on` allows it. RAM and colour RAM start at zero. `info` reports the ID of
the ROMs served (the first 16 hex digits of the SHA-256), which are stubs,
which came from the EEPROM, and what is built in.

```sh
U1401_KERNAL=~/roms/bringup.bin FREQ=300 firmware/build.sh u1401-board
```

**Drive strength without USB.** The board build starts D0 to D7 and
`COLORD0` to `COLORD3` at 4 mA with slow edges (`U1401_DRIVE_MA`,
`U1401_DRIVE_FAST`; the bench build uses 2 mA and slow edges). On the bench,
12 mA with fast edges had read errors, and by calculation 4 mA is fast enough
up to about 100 pF on the data bus (#323). If the board's bus is slower than
that, 8 mA is the next step. On the board there is no USB, so the strength
can be changed over SWD in `u1401_board`, a structure at a fixed symbol (see
the next section):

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
| `0x3C` | `rom_from_eeprom` | the ROM images that came from the EEPROM, bits as in `rom_stub_mask` |
| `0x40` | `rom_eeprom` | what U1401 found there: 0 a whole set, 1 none, 2 damaged, 3 no answer, 4 a set without some images |

The access counters are in `bus_stats` (`u1401/bus.h`). The serial commands
of the bench build stay in the board build: on the board they are unused,
on the bench they are the way in. `drive` goes through `u1401_board` as well.

## ROM images in the EEPROM

`libraries/Compact64RomStore` keeps one set of ROM images (BASIC, KERNAL and
character ROM, 20 KB) in the EEPROM U1403, an AT24C256C at 0x57 on U1401's
I2C1 (#52). U1401's board build loads them at its start. The supervisor's
command `roms write` puts them there from the SD card
([supervisor/README.md](supervisor/README.md#rom-images-from-the-sd-card-52)).

- `c64rs_load()` reads the set into the array that U1401 serves, and checks
  the CRC-32 of each part. It names the parts that are missing or damaged;
  the others are good, so U1401 can use a default for a missing one or refuse
  to start. `c64rs_info()` reads only the header, with the ROM
  ID and which parts are stubs.
- `c64rs_store()` writes a set, with all three parts or only some, and reads
  it back. It erases
  the header first and writes it last, so a loss of power leaves the EEPROM
  empty, never with a mixed set. If the EEPROM already has the same set, it
  writes nothing.
- A failed transfer is tried three times, and every wait has a time limit. A
  missing EEPROM or a stuck bus gives an error, not a hang.

The layout and the header are described in `src/c64romstore.h`. No ROM images
are part of this project (NOTICE.md). The example sketch `examples/romstore`
(`build.sh romstore`) writes and reads a test pattern over USB serial
commands (`info`, `load`, `store [seed]`, `erase`). It has not run on
hardware.

`make -C tools/romstore/test` runs host tests against a model of the EEPROM:
the layout, damaged headers and images, transfer errors, a stuck bus, write
protect, a worn cell, parts that are too small, and a power cut in every page write of a
store. In the model a load takes 0.47 s and a store 2.6 s, at 400 kHz and
with write cycles of 5 ms, the longest that the part may take.

## Heartbeat LEDs

Each controller blinks its own LED on the main board (D1301, D1401, D1502
and D1603; main board README, Heartbeat LEDs), with the same patterns (#132,
`libraries/Compact64Bus/src/c64heartbeat.h`):

| Pattern | Meaning |
| ------- | ------- |
| Off | No firmware, held in reset (`RUN` low), or hung with the LED off |
| Blinks about once a second | Running |
| Blinks fast, about 5 times a second | Running, and waiting |
| Steady on | The fault handler, or hung with the LED on |

- **Supervisor:** waits during the start-up, in `held` and during a reset.
  More in [supervisor/README.md](supervisor/README.md#heartbeat-132).
- **U1401** waits while there is no `~CAS`: the rails are off, or the
  VIC-II is missing or has no clock.
- **U1501 and U1601** wait while `PHI2` stands still: the rails are off, or
  the VIC-II or the 6510 is missing. Now and then one flash is cut short.
- **U301** has no firmware. Its LED D301 blinks about once a second while
  `~CAS` runs, and stands still without it.
- **From the main loop:** the LED is toggled there and not by a timer, so a
  loop that hangs stops it.
- **Fault handler** (`c64fault.h`): a HardFault or the SDK's `panic()`, on
  either core. Only the core that faulted stops. If that is core 0, core 1
  goes on serving the bus, so the C64 may still run, without the I2C link,
  the port pins of the CIAs and U1401's driver gate. The controller then no
  longer answers on the I2C bus, but the others still do: the handler puts
  the I2C block into reset, as it would hold SCL low otherwise. If it is
  core 1, the bus loop has stopped, and core 0 takes back the ready bit on
  the link. The `fault` command over the console provokes one on core 0.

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
  PAL (`c64set.h`), in the supervisor its setting in flash.
  `c64set_video_t` has the values of the clock library's
  `c64clock_standard_t` (PAL 0, NTSC 1).
- **Both cores:** one lock guards the card, SPI0 and FatFs
  (`c64sd_lock.h`). Every FatFs call takes it by itself and gives up with
  `FR_TIMEOUT` after 1 s; card start-up, `f_mount` and `f_unmount` need it
  held. It is recursive per core and never for interrupt handlers. A
  time-critical loop, such as the virtual drive's bus loop on core 1 (#99),
  uses `c64sd_lock_try()` and comes back later, or leaves the card work
  (mounting an image) to core 0. With long file names FatFs needs about
  1.1 KB of stack per call.
- **Not yet:** writing images, `.d71`, `.d81` and `.g64`, and the status
  indicator (#55).

### SD card as a USB drive

On the supervisor's USB-C port the card is also a USB drive for a PC, next
to the USB serial console (a composite device). The handover is in
`c64msc.h` (Compact64Sd, plain C, host-tested); the USB side, TinyUSB's mass
storage class, is in `libraries/Compact64SdUsb`, with the example
`examples/usbdisk` (`build.sh usbdisk`). None of it has run on hardware yet.

- **One owner at a time:** the card is either mounted by the firmware
  (FatFs, and everything that reads it: the virtual drive, the Datasette,
  ROM images) or the PC's, never both. A new card always goes to the
  firmware first, which reads `/compact64.ini`.
- **To the PC:** when a PC is attached (`VBUS_DET` on GPIO13 high and the
  device configured) and the firmware allows it, the library calls the
  firmware's release hook: pause what uses the card, close files,
  `f_unmount`. The hook may answer "not yet"; the PC sees no medium until
  it is done, then a new one.
- **Back to the firmware:** at once when the PC ejects the drive or is
  unplugged; when the firmware withdraws it (`c64msc_allow(false)`, for
  example when the C64 is switched on, as the issue suggests), once the PC
  allows medium removal and has not read or written for 1 s. A PC that
  keeps the volume mounted (Linux prevents removal then, because it keeps
  file system data in its cache) keeps the card, and `c64msc_pc_holds()`
  tells the firmware to ask the user to eject it on the PC.
  `c64msc_take_back()` takes it at once, like pulling a USB stick, for an
  explicit user action only. Everything the PC wrote is on the card
  before the acquire hook mounts it again. A PC that is still attached
  after ejecting gets the drive again only after it is plugged in again
  or loads it.
- **Speed:** the PC's reads go through a read-ahead cache of 8 blocks (one
  CMD18), its writes through a buffer of 8 blocks (one CMD25), written out
  at the end of every write command. On the card side 1 MB takes about
  0.35 s at 25 MHz, more than USB full speed carries (about 1 MB/s).
- **Timing:** the card work for the PC runs in the USB task on core 0, an
  interrupt that `c64msc_usb_begin()` sets to the lowest priority. While
  the PC reads or writes, core 0's main loop can wait for one card command:
  a few ms, up to 500 ms when the card is busy with its own housekeeping.
  Interrupts at the default priority still run, so the supervisor (#48)
  keeps anything with a deadline (rail checks, the reset button, power
  loss) in an interrupt or on core 1.
- **Both cores:** the release hook takes the SD card lock with
  `c64sd_lock_try()` and answers "not yet" while the other core holds it;
  the acquire hook mounts under the lock.
- **USB stack:** Arduino-Pico's own (the default "Pico SDK" stack, and its
  MSC class, as its FatFSUSB library uses it) is what the pipeline builds:
  it needs no change of the supervisor's board options, and keeps `Serial`
  as it is. The library also works with "Adafruit TinyUSB"
  (`build.sh usbdisk-adafruit`), but that stack's own sources compile with
  warnings, which the pipeline does not accept.
- **Supervisor:** `c64msc_card()` on card detect events, `c64msc_host()`
  with `c64msc_usb_attached()`, `c64msc_allow()` with its policy, and
  `c64msc_poll()` in the main loop; the release and acquire hooks pause and
  resume its features (`c64msc_usb.h`).

## Virtual Datasette

`libraries/Compact64Tape` plays `.tap` images from the SD card into the
cassette port (#101), as a Datasette would: the C64's own loader, or a
turbo loader, reads them in real time. Its example `examples/datasette`
(`build.sh datasette`) is controlled over USB serial. It has not run on
hardware yet. The supervisor firmware builds it in (#100, see
[supervisor/README.md](supervisor/README.md), "Virtual Datasette");
`COMPACT64_DATASETTE=0` (`Compact64Tape.h`, default 1) leaves the cassette
lines alone.

- **Lines:** `CASS_RD` (GPIO24) and `CASS_SENSE` (GPIO25) are only ever
  pulled low or released. `CASS_MOTOR` (GPIO26) is read; `CASS_WRT`
  (GPIO27) is not used yet.
- **Formats:** `.tap` versions 0, 1 and 2 (`c64img.h` of Compact64Sd). A
  pulse is the time between two falling edges of `CASS_RD`, which is what
  CIA 1's `~FLAG` reacts to; after each falling edge the line stays low for
  half of the next pulse, at most 500 us. Version 0's zero byte plays as
  2048 cycles; version 2 (half waves) plays the first half released and the
  second low.
- **Timing:** real time from the clock of the machine that recorded the
  tape (the header's platform and video standard), so a PAL tape plays as
  long on an NTSC Compact 64 as on a PAL C64. `C64TAPE_TARGET_CYCLES`
  plays the tape's cycles as cycles of this C64's PHI2 instead, for loaders
  that need it. A PIO state machine times the edges in steps of two system
  clock cycles (6.7 ns at 300 MHz); the edge times are computed from the
  start of the tape, so the rounding never adds up.
- **Motor:** the state machine reads `CASS_MOTOR` and stops counting while
  it is high, so a pause keeps the position to the cycle. When the motor
  runs again the tape waits 100 ms of spin-up (`C64TAPE_SPINUP_MS`). A
  pause during an edge's low time releases the line and does not pull it
  low again, so no extra edge appears.
- **PLAY:** `CASS_SENSE` is low while the virtual tape is playing. If it is
  already low, a real Datasette is playing, and PLAY is refused. STOP, eject
  and the end of the tape release both lines.
- **Controls:** insert, play, stop, rewind, wind to a counter position or a
  time, eject (`c64tape.h`). The counter approximates the Datasette's
  three-digit counter, which counts turns of the take-up reel; its gear
  ratio is a guess, to calibrate on a real Datasette. Winding reads the
  image from the start; stopping keeps the position at the first edge not
  played.
- **Resources:** one state machine (PIO2 by default), 23 instructions, one
  DMA channel (any free one), a shared handler on `DMA_IRQ_1`, one hardware
  spin lock, 24 KB of RAM, all set in `c64tape_rp2350_config_t`. The spin
  lock lets the deck run on the other core than the DMA interrupt (all
  `c64tape_*` calls on one core). The DMA feeds the state
  machine from a ring of 1024 edges; `c64tape_poll()` from the main loop
  refills it from the image, and must run at least every 0.2 s during
  playback (one turbo pulse is about 0.2 ms). If it is late, the line stays
  released until the ring has words again, and the deck counts an underrun.
- **Interrupts off:** the state machine and the DMA play on without the
  CPU, but only the words the DMA has been given; its interrupt gives it
  more when it has moved them all. Anything that keeps interrupts off or
  parks the cores for longer than a few ms, such as erasing a flash sector
  for the settings (#111, 45 ms typical, 400 ms at most), first calls
  `c64tape_poll()` and goes ahead only if `c64tape_unattended_us()` covers
  its worst case; otherwise it polls on and asks again. Right after a
  handover that is nearly the whole ring: about 0.2 s with the fastest
  turbo loaders, about 0.45 s with the KERNAL's format. Longer operations
  wait until the tape is stopped, or use a larger ring
  (`C64TAPE_RP2350_RING_LOG2`, 24 bytes of RAM per edge).
- **Not yet:** recording (`CASS_WRT`), and winding, rewinding or the
  counter from the launcher (#97); the supervisor starts a tape from its
  beginning.

## Direct RAM load

`libraries/Compact64Load` is U1401's side of the direct RAM load (#97): the
supervisor writes a program into a 64 KB staging buffer on U1401 over the
I2C link and commits it into the C64's RAM, at READY or at once. The
protocol (registers 0x20 to 0x23, chunks with a CRC-16, a CRC-32 of the
file, the start modes) is in
[supervisor/README.md](supervisor/README.md#launcher-and-direct-ram-load-97);
the supervisor's client is `supervisor/u1401_load.c`. It has not run
with a supervisor on hardware yet.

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
  flashes; then EAL, FA = 8, and for a BASIC program (also one at $0801
  that is only loaded, #399) VARTAB, ARYTAB, STREND and the line links, and
  the keys (`RUN`, `SYS<n>`, Return) with NDX last.
  TXTTAB must be $0801 and the keyboard buffer empty, or the load fails
  with the RAM untouched.
- **Memory:** 64 KB of staging buffer, so U1401's static RAM goes from
  52 % to 65 % of 512 KB.
- **Build:** on by default with the link; `LOAD=0` leaves it out.

## Continuous integration

[`azure-pipelines.yml`](azure-pipelines.yml) builds every sketch on pushes to
`main` and on pull requests that change `firmware/`, the 6510 emulator the
exerciser uses (`tools/cia/third_party/chips`), the clock synthesizer's
header generator (`tools/clock`), the supervisor's host tests
(`tools/supervisor`), the host tests of the key mapping (`tools/keys`) and of
the CIA firmware (`tools/cia/test`) or the
simulation of the whole computer (`tools/system`), on the self-hosted
`linux-x64` agents, with arduino-pico 6.3.2. A change to the main board README
does not start it, because that would run the whole firmware build for every
hardware change. If a change to the README's clock table makes
the header stale, the next firmware build fails instead. It:

- checks that the generated `.pio.h` files match their `.pio` sources;
- checks that the clock synthesizer header `c64clock_regs.h` matches the
  main board README (`tools/clock/si5351_check.py --check`);
- runs the host tests of the supervisor's link, the build ID, `build.sh`'s clock and image tag, and the launcher hotkey
  (`make -C tools/link/test`);
- runs the host tests of the ROM image store (`make -C tools/romstore/test`);
- runs the host tests of the clock synthesizer library
  (`make -C tools/clock/test`);
- runs the host tests of the supervisor's start-up and virtual drive
  (`make -C tools/supervisor/test`); an agent without `make` or `cc` fails
  the build;
- runs the host tests of the USB keyboard mapping (`make -C tools/keys/test`);
  an agent without `make` or `cc` fails the build;
- runs the host tests of the CIA firmware (`make -C tools/cia/test`), which
  also need `g++`;
- tests the check of the compiler warnings (`warnings/test.py`);
- builds U1401 at 150 and 300 MHz, the CIA controllers (`cia1`, `cia2` and
  `cia1-usbhost`, CIA 1 with the USB host) at 300 MHz, the exerciser at 250 and 300 MHz, the iCE40 loader and the
  supervisor (without and with the virtual drive) at 150 MHz, and at 150 MHz
  the examples of the clock synthesizer (`clocksynth`), `Compact64Keys`
  (`keymap`), the SD card (`sdcard`), the ROM image store (`romstore`) and
  the virtual Datasette (`datasette`) and the card as a USB drive
  (`usbdisk`), which are not published, two at a time, each for the
  RP2354B board and the WeAct board, with `CLEAN=1 build.sh`, and fails on any
  compiler warning that is not in the sketch's list in `warnings/` (only
  `cia1-usbhost` has one, for the core's Adafruit TinyUSB library);
- publishes five pipeline artifacts, `u1401-firmware`, `cia-firmware`,
  `exerciser-firmware`, `ice40-loader-firmware` and `supervisor-firmware`: the
  `.uf2` and `.elf` files named after the board, the clock and the build
  number (for example `u1401-weact-300mhz-20261125.1.uf2`), a `BUILD_INFO.txt`
  with the commit (and, for the supervisor and the loader, the build ID of
  the embedded `u301.bin`), and `SHA256SUMS`.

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

Another job, `system`, runs the simulation of the whole computer (#306): the
sources of U1401, of both CIA controllers, of the supervisor's start-up and
virtual drive, and U301's Verilog, together with the bring-up ROM on a
modelled 6510 and VIC-II, and then the same with one wiring fault at a time,
see [`tools/system`](../tools/system/README.md). It needs `g++` with C++20 and
GNU binutils on the agent, uses the OSS CAD Suite and cc65 of the other jobs,
and publishes nothing.

The jobs `build` and `system` compile through ccache, a pinned release that
they download once per agent (checked against its SHA-256). Its cache, at most
500 MB, is in the agent's tools directory too. It looks at what the compiler
gets to see, its options and the compiler itself, and repeats the warnings of
a compilation that it skips, so `warnings/check.py` still sees them.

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

A push to a pull request cancels the build of the commit that it replaces.

## Licence

Apache-2.0, see [LICENSE.md](../LICENSE.md).
