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
| `bench/exerciser/` | Bus exerciser for the bench tests of U1401 (#159) and the CIA controllers (#182), see [bench/README.md](bench/README.md) |
| `libraries/Compact64Bus/` | Header-only library shared by the sketches: U1401's pin map, the test patterns, and the [heartbeat LEDs](#heartbeat-leds) |
| `libraries/Compact64Cia/` | The 6526 model of the CIA controllers (#182), also used by the exerciser; host tests in [`tools/cia`](../tools/cia/README.md) |
| `libraries/Compact64Clock/` | Programs the clock synthesizer (Y1202, #76) for PAL or NTSC, for the supervisor (#156); see [Clock synthesizer](#clock-synthesizer) |
| `libraries/Compact64Link/` | The supervisor's I2C link (#229): the target and register map of U1401, U1501 and U1601 (`c64link.h`) |
| `build.sh` | Builds and uploads a sketch with `arduino-cli` |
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
firmware/build.sh clocksynth                # the clock synthesizer example
FREQ=300 firmware/build.sh u1401-board     # U1401's board build, stub ROM images
firmware/build.sh supervisor                # the supervisor U1301
firmware/build.sh supervisor-drive          # ... with the virtual drive (#99)
make -C tools/supervisor/test               # its start-up, drive and settings, on the host
FREQ=300 BOARD=weact firmware/build.sh cia1-usbhost  # CIA 1 with the USB keyboard host (#228)
```

`cia1-usbhost` uses the core's "Adafruit TinyUSB Host (native)" USB stack:
the USB port is a host, so the build has no USB serial (its bench console
and uploads are in [bench/README.md](bench/README.md), CIA 1's USB host).
The pipeline does not build it yet, as the Adafruit TinyUSB library itself
compiles with warnings.

Set `ARDUINO_CLI` if `arduino-cli` is not on your `PATH`. `CLEAN=1` builds
from scratch instead of reusing `arduino-cli`'s build cache. `TRACE_PINS=1`
builds U1401 with trace pins for the bench test's trace (bench/README.md).
`LINK=0` builds `u1401`, `cia1` or `cia2` without the supervisor's I2C
link (#229), for comparisons. (The CIA builds need `-DCIA_LINK=1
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
`libraries/Compact64Cia`, `libraries/Compact64Clock` and
`libraries/Compact64Link` into the `libraries` folder of your sketchbook. For
an RP2354B board select "Generic RP2350" with chip variant RP2350B and 2 MB
flash; then the CPU speed above, and open the sketch.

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
  board makes about 1970 at PAL and 2045 at NTSC, the bench exerciser about
  985 while it runs batches.
- They go off after 2 ms in a row outside that range, for example when
  `~CAS` stops.

The supervisor holds `~RESET` for 500 ms after `POWER_ON`, so the 50 ms cost
nothing. The serial command `gate [auto|open|closed]` shows the gate and can
force it, for the bench: the exerciser pauses between batches, so use
`gate open` there for ordinary runs. Host tests of the gate are in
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
from the EEPROM U1403 comes later (#52). At start, U1401 checks the three
parts in RAM against the CRC-32 of the build, and the supervisor reads the
result over the I2C link before it lets the C64 start (#52).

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
  and reads every configuration register back. `c64clock_set_outputs()`
  enables the outputs later, once `CAN+5V` is up (#48). Errors (no answer,
  bus held low, no lock, a register that reads back wrong) come back as a
  code and a report with the register concerned.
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

## Continuous integration

[`azure-pipelines.yml`](azure-pipelines.yml) builds every sketch on pushes to
`main` and on pull requests that change `firmware/`, the 6510 emulator the
exerciser uses (`tools/cia/third_party/chips`), the clock synthesizer's
header generator (`tools/clock`) or the supervisor's host tests
(`tools/supervisor`), on the self-hosted `linux-x64` agents, with
arduino-pico 6.3.2. A change to the main board README does not start it,
because that would run the whole firmware build for every hardware change. If
a change to the README's clock table makes the header stale, the next
firmware build fails instead. It:

- checks that the generated `.pio.h` files match their `.pio` sources;
- checks that the clock synthesizer header `c64clock_regs.h` matches the
  main board README (`tools/clock/si5351_check.py --check`);
- runs the host tests of the supervisor's start-up
  (`make -C tools/supervisor/test`); an agent without `make` or `cc` fails
  the build;
- runs the host test of the supervisor's link (`make -C tools/link/test`);
- builds U1401 at 150 and 300 MHz, the CIA controllers (`cia1` and `cia2`) at
  300 MHz, the exerciser at 250 MHz, the supervisor (without and with the
  virtual drive) and the clock synthesizer
  example (`clocksynth`, not published) at 150 MHz, each for the RP2354B board and the
  WeAct board, with `CLEAN=1 build.sh`, and fails on any compiler warning;
- publishes four pipeline artifacts, `u1401-firmware`, `cia-firmware`,
  `exerciser-firmware` and `supervisor-firmware`: the `.uf2` and `.elf` files named after the board,
  the clock and the build number (for example
  `u1401-weact-300mhz-20261125.1.uf2`), a `BUILD_INFO.txt` with the commit,
  and `SHA256SUMS`.

A second job, `cpld`, which also runs on changes to
`hardware/main-board/cpld/`, builds U301's configuration file `u301.bin`
(#93) with a pinned OSS CAD Suite release, runs the tests in
`hardware/main-board/cpld/test/run.sh` on it, fails if its timing report
differs from the committed `timing.txt`, and publishes the tested file as
the artifact `u301-configuration`, see
[Configuration file](../hardware/main-board/cpld/README.md#configuration-file).
It downloads the release once per agent (about 690 MB, checked against its
SHA-256) and keeps it in the agent's tools directory.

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
