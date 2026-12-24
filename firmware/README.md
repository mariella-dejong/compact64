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
| `libraries/Compact64Clock/` | Programs the clock synthesizer (Y1202, #76) for PAL or NTSC, for the supervisor (#156); see [Clock synthesizer](#clock-synthesizer) |
| `libraries/Compact64Link/` | The supervisor's I2C link (#229): the target and register map of U1401, U1501 and U1601 (`c64link.h`) |
| `libraries/Compact64Keys/` | USB keyboard to C64 keyboard matrix for CIA 1 (#12): the key mapping, Shift Lock and RESTORE, documented in its [README](libraries/Compact64Keys/README.md); host tests in `tools/keys/test` |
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
firmware/build.sh clocksynth                # the clock synthesizer example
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
- The keyboard's LEDs do not show Shift Lock or the mapping yet, and the
  port's overcurrent flag is not read yet.

**USB errors.** TinyUSB answers some errors on the bus, such as a wrong data
sequence bit, with a `panic()` that would stop the port pins, so the joysticks
too. `build.sh` links `panic()` and failed asserts through `cia/usb_host.cpp`
(`--wrap`). When one comes from TinyUSB, the firmware releases all USB keys,
turns the keyboard port off for 0.5 s, resets the USB controller and starts
the host again, and the keyboards enumerate anew, with their Shift Lock and
mapping at the start values. A keyboard with constant errors goes through this
again and again, about once a second. If the host cannot start again, the
port stays off until the next reset, and everything else goes on. The `usb`
line has `errors=`, `restarts=` and `error=`, the last message. A keyboard
that stops answering without an error is not noticed.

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
`libraries/Compact64Cia`, `libraries/Compact64Clock`,
`libraries/Compact64Link` and `libraries/Compact64Keys` into the `libraries` folder of your sketchbook. For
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
header generator (`tools/clock`) or the host tests of the key mapping
(`tools/keys`) and the CIA firmware (`tools/cia/test`), on the self-hosted `linux-x64` agents, with arduino-pico
6.3.2. A change to the main board README does not start it, because that
would run the whole firmware build for every hardware change. If a change to
the README's clock table makes the header stale, the next firmware build
fails instead. It:

- checks that the generated `.pio.h` files match their `.pio` sources;
- checks that the clock synthesizer header `c64clock_regs.h` matches the
  main board README (`tools/clock/si5351_check.py --check`);
- runs the host tests of the USB keyboard mapping (`make -C tools/keys/test`);
  an agent without `make` or `cc` fails the build;
- runs the host tests of the CIA firmware (`make -C tools/cia/test`), which
  also need `g++`;
- runs the host tests of the supervisor's link and the launcher hotkey
  (`make -C tools/link/test`) and of the warning check
  (`warnings/test.py`);
- builds U1401 at 150 and 300 MHz, the CIA controllers (`cia1`, `cia2` and
  `cia1-usbhost`) at 300 MHz, the exerciser at 250 MHz, and the clock
  synthesizer example (`clocksynth`) and the example of `Compact64Keys`
  (`keymap`) at 150 MHz, both not published, each for the RP2354B board and
  the WeAct board, with `CLEAN=1 build.sh`, and fails on any compiler
  warning that is not in the sketch's list in `warnings/` (only
  `cia1-usbhost` has one, for the core's Adafruit TinyUSB library);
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
