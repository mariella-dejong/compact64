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
| `libraries/Compact64Ice40/` | Loads an iCE40's configuration over slave SPI: the supervisor's loader for U301 (#86), see [Loading U301](#loading-u301) |
| `bench/ice40-loader/` | Bench sketch that loads `u301.bin` into the iCE40 test board (#225) with that library, see [bench/README.md](bench/README.md#ice40-loader) |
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
BOARD=weact firmware/build.sh ice40-loader # needs u301.bin, see below
```

Set `ARDUINO_CLI` if `arduino-cli` is not on your `PATH`. `CLEAN=1` builds
from scratch instead of reusing `arduino-cli`'s build cache. `TRACE_PINS=1`
builds U1401 with trace pins for the bench test's trace (bench/README.md).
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
`libraries/Compact64Cia` and `libraries/Compact64Ice40` into the `libraries`
folder of your sketchbook. For an RP2354B board select "Generic RP2350" with
chip variant RP2350B and 2 MB flash; then the CPU speed above, and open the
sketch. `ice40-loader` needs the generated `u301_image.h`, so build it with
`build.sh`.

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
- builds U1401 at 150 and 300 MHz, the CIA controllers (`cia1` and `cia2`) at
  300 MHz, the exerciser at 250 MHz and the iCE40 loader at 150 MHz, each
  for the RP2354B board and the WeAct board, with `CLEAN=1 build.sh`, and
  fails on any compiler warning;
- publishes four pipeline artifacts, `u1401-firmware`, `cia-firmware`,
  `exerciser-firmware` and `ice40-loader-firmware`: the `.uf2` and `.elf`
  files named after the board, the clock and the build number (for example
  `u1401-weact-300mhz-20261125.1.uf2`), a `BUILD_INFO.txt` with the commit
  (and, for the loader, the build ID of the embedded `u301.bin`), and
  `SHA256SUMS`.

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
