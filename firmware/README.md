# Firmware

Firmware for the microcontrollers of Compact 64, written in C against the
Raspberry Pi Pico SDK and built with the Arduino tools and the
[arduino-pico](https://github.com/earlephilhower/arduino-pico) core, which
contains the Pico SDK.

| Path | Contents |
| ---- | -------- |
| `u1401/` | RAM and ROM controller (U1401, #11). For now the bench build of #159 |
| `cia/` | CIA controllers U1501 (CIA 1, #25) and U1601 (CIA 2, #68), one sketch for both. For now the bench build of #182 |
| `bench/exerciser/` | Bus exerciser for the bench tests of U1401 (#159) and the CIA controllers (#182), see [bench/README.md](bench/README.md) |
| `libraries/Compact64Bus/` | Header-only library shared by the sketches: U1401's pin map and the test patterns |
| `libraries/Compact64Cia/` | The 6526 model of the CIA controllers (#182), also used by the exerciser; host tests in [`tools/cia`](../tools/cia/README.md) |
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
FREQ=300 BOARD=weact firmware/build.sh cia1-usbhost  # CIA 1 with the USB keyboard host (#228)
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

**Launcher hotkey.** `cia1-usbhost` watches the USB keyboard for **Alt + F12**
(either Alt key) and sets bit 0 of the link's `EVENTS` register (0x09,
`c64link.h`). The supervisor polls that register, starts the launcher (#97),
and clears the bit by writing a 1 to it. Neither key gives a C64 key in the
key mapping of #12, so no C64 program can see the hotkey or type anything
with it. `firmware/cia/launch_hotkey.h` has the exact rule, and
`tools/link/test` is its host test. The `usb` console line counts the
presses as `hotkeys=`.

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
`libraries/Compact64Cia` and `libraries/Compact64Link` into the `libraries` folder of your sketchbook. For
an RP2354B board select "Generic RP2350" with chip variant RP2350B and 2 MB
flash; then the CPU speed above, and open the sketch.

The PIO programs are in `u1401/bus.pio`, `bench/exerciser/exerciser.pio`,
`libraries/Compact64Cia/src/cia_bus.pio` and `cia/cia_bank.pio`; the Arduino
tools do not assemble them, so the generated `.pio.h` files are in the
repository. After changing a program, run the `pioasm` that comes with the
core:

```sh
pioasm=$(echo ~/.arduino15/packages/rp2040/tools/pqt-pioasm/*/pioasm)
$pioasm -v 1 -o c-sdk firmware/u1401/bus.pio firmware/u1401/bus.pio.h
$pioasm -v 1 -o c-sdk firmware/bench/exerciser/exerciser.pio firmware/bench/exerciser/exerciser.pio.h
$pioasm -v 1 -o c-sdk firmware/libraries/Compact64Cia/src/cia_bus.pio firmware/libraries/Compact64Cia/src/cia_bus.pio.h
$pioasm -v 1 -o c-sdk firmware/cia/cia_bank.pio firmware/cia/cia_bank.pio.h
```

## Continuous integration

[`azure-pipelines.yml`](azure-pipelines.yml) builds every sketch on pushes to
`main` and on pull requests that change `firmware/` or the 6510 emulator the
exerciser uses (`tools/cia/third_party/chips`), on the self-hosted `linux-x64`
agents, with arduino-pico 6.3.2. It:

- checks that the generated `.pio.h` files match their `.pio` sources;
- runs the host tests of the launcher hotkey and the link's `EVENTS`
  register (`make -C tools/link/test`) and of the warning check
  (`warnings/test.py`);
- builds U1401 at 150 and 300 MHz, the CIA controllers (`cia1`, `cia2` and
  `cia1-usbhost`) at 300 MHz and the exerciser at 250 MHz, each for the
  RP2354B board and the WeAct board, with `CLEAN=1 build.sh`, and fails on
  any compiler warning that is not in the sketch's list in `warnings/`
  (only `cia1-usbhost` has one, for the core's Adafruit TinyUSB library);
- publishes three pipeline artifacts, `u1401-firmware`, `cia-firmware` and
  `exerciser-firmware`: the `.uf2` and `.elf` files named after the board,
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
