# iCE40 test board

KiCad project of a small bench tool for U301, the iCE40HX1K-VQ100 that
replaces the PLA on the main board (#219, #271). It carries the same chip on
the same pins and supplies as U301, so the same `u301.bin` runs unchanged.
With it, U301's configuration, logic and timing can be checked on real
silicon before the first main boards are made. Open
`ice40-test-board.kicad_pro` in KiCad 10.

The board is 62 x 63 mm with four copper layers; see "PCB" below.

We looked for a development board with this exact chip and package, and
found none that is affordable. Most iCE40 boards use other members of the
family or other packages, so they cannot run `u301.bin` on U301's pins.

## What it is for

Two WeAct RP2350B boards connect to it with the bench ribbon cables:

- **Configuration:** one board runs the iCE40 loader of #232
  (`firmware/bench/ice40-loader`) and plays the supervisor. It loads
  `u301.bin` over slave SPI, with the supervisor's GPIO numbers, and drives
  `PLA_ENABLE`.
- **Exerciser:** the other board drives U301's 21 inputs and reads its
  outputs, as the exhaustive test does in simulation
  (`hardware/main-board/cpld/test/`). It also measures `~CAS` to `~CASRAM`
  and the chip selects with PIO at 300 MHz (3.3 ns steps), as a first check
  of the iCE40 timing model (#158).

## Schematic

| Page | Contents |
| ---- | -------- |
| 1, connectors and power | Exerciser headers J1 to J4, configuration headers J5 to J8, USB-C input J9, the 3.3 V regulator U3, the 3.3 V source jumper JP1, the 1.2 V regulator U2, the power LED D1 and the mounting holes |
| 2, iCE40 | U1 in five units (banks 0 to 3, and power and configuration), the decoupling, the `CRESET_B` and `CDONE` resistors, the `CDONE` LED, the heartbeat LED, the `~CAS` and `~CASRAM` paths with U4, and test points TP1 to TP6 |

The signal names are the same as on the main board's `PLA Replacement`
sheet and in `hardware/main-board/cpld/ice40/u301.pcf`.

## Connectors

Both sides use the bench cable set, the same headers and pinout as the bench
interposer: a 2x10 header for GPIO0 to GPIO19, a 2x10 header for GPIO20 to
GPIO39, a 2x4 header for GPIO40 to GPIO47 and a 2x4 power header. On the
signal headers, odd pin 2k+1 is GPIOk and even pin 2k+2 is GPIO(k+10) (2x4:
odd pins GPIO40 to 43, even pins GPIO44 to 47). The power header has 3V3 on
pin 1, SWCLK on 3, SWDAT on 5, RUN on 7 and ground on all even pins. Every
signal runs from GPIOn on the WeAct board to GPIOn on this board; there is no
cross wiring.

### Exerciser (J1 to J4)

| GPIO | Signal | iCE40 pin | Direction |
| ---- | ------ | --------- | --------- |
| 0 to 4 | `~EXROM`, `~GAME`, `~HIRAM`, `~LORAM`, `~CHAREN` | 51, 52, 53, 54, 56 | to the iCE40 |
| 5 | `BA` | 59 | to the iCE40 |
| 6 | `~DMA` | 25 | to the iCE40 |
| 8, 9 | `~CIA1`, `~CIA2` | 85, 83 | from the iCE40 |
| 10 | `~VIC` | 36 | from the iCE40 |
| 11, 12 | `~ROML`, `~ROMH` | 34, 33 | from the iCE40 |
| 13, 14 | `~I/O1`, `~I/O2` | 30, 29 | from the iCE40 |
| 15 | `~SID` | 28 | from the iCE40 |
| 16 to 23 | A8 to A15 | 65, 66, 68, 69, 71, 72, 73, 74 | to the iCE40 |
| 24 | `~CASRAM` (`EX_~CASRAM`) | 82 | from the iCE40 |
| 25 | `~BASIC` | 81 | from the iCE40 |
| 26 | `~KERNAL` | 80 | from the iCE40 |
| 27 | `~CHAROM` | 79 | from the iCE40 |
| 28 | `~COLORAM` | 3 | from the iCE40 |
| 29 | `R/~W` | 57 | to the iCE40 |
| 30, 31 | `VA4`, `VA5` | 19, 20 | to the iCE40 |
| 32 | `GR/~W` | 7 | from the iCE40 |
| 33 | `~VA14` | 21 | to the iCE40 |
| 35 | `AEC` | 24 | to the iCE40 |
| 36, 37 | `CAEC`, `RDY` | 27, 26 | from the iCE40 |
| 38, 39 | `~AEC`, `AEC_~OE` | 2, 1 | from the iCE40 |
| 40 | U305 `~OE` | 99 | from the iCE40 |
| 41 | `PLA_ENABLE` (read only) | 90 | from the configuration board |
| 45 | heartbeat | 100 | from the iCE40 |
| 47 | `~CAS` (`EX_~CAS`) | 62 | to the iCE40 |

The GPIOs of A8 to A15, the chip selects, `R/~W`, `VA4`, `VA5`, `GR/~W`,
`~VA14`, `AEC`, heartbeat and `~CAS` are the ones the U1401 bench already
uses for these signals (see "Wiring" in `firmware/bench/README.md`), so the
exerciser's timing code applies unchanged. GPIO7, 34, 42, 43, 44 and 46
(`PHI2`) are not connected. The exerciser's 3V3, SWCLK, SWDAT and RUN pins
are not connected; its four grounds are.

`~AEC` and `AEC` are two different signals: pin 2 is the output `~AEC`
(GPIO38), pin 24 is the input `AEC` (GPIO35).

On the exerciser side, `~CAS` and `~CASRAM` are named `EX_~CAS` and
`EX_~CASRAM`, because the measurement aids below sit between the header and
the iCE40.

### Configuration (J5 to J8)

Only the loader's GPIOs are connected; all others are open.

| GPIO | Signal | iCE40 pin | Direction |
| ---- | ------ | --------- | --------- |
| 14 | `PLA_ENABLE` | 90 (GBIN0) | to the iCE40 |
| 20 | `CRESET_B` | 44 | to the iCE40 |
| 31 | `CDONE` | 43 | from the iCE40 |
| 44 | `SPI_SO` | 45 | from the iCE40 |
| 45 | `SPI_SS` | 49 | to the iCE40 |
| 46 | `SPI_SCK` | 48 | to the iCE40 |
| 47 | `SPI_SI` | 46 | to the iCE40 |

The power header J8 connects all four grounds and the board's 3V3 (pin 1),
which goes to JP1. SWCLK, SWDAT and RUN are not connected.

`PLA_ENABLE` has a 4.7k pull-down (R4), as R1348 on the main board, so the
iCE40's outputs stay off while the loader does not drive GPIO14.

### USB-C (J9)

5 V input only, the same connector as J1301 on the main board. CC1 and CC2
have 5.1k pull-downs (R1, R2), so any USB-C supply gives 5 V. The data pins
are not connected.

## PCB

- **Size and layers:** 62 x 63 mm, 1.6 mm, four layers: signals and ground
  on the top, a solid ground plane, a 3.3 V plane, and signals and ground on
  the bottom. All parts are on the top side.
- **Cables:** the exerciser's headers are on the left and the configuration
  board's on the right, so the ribbon cables of the two boards can leave to
  opposite sides. The spacing is for 2.54 mm IDC sockets without a shroud on
  the board, from the drawing of the Wuerth WR-BHD series (61202023021 and
  61200823021: 30.1 mm and 14.8 mm long, 6 mm wide plus a 1 mm key). The
  outlines of the sockets are on the `User.Drawings` layer. Neighbouring
  sockets are 0.8 mm (end to end) and 2.5 mm (side by side) apart. Boxed headers do
  not fit in place of the pin headers.
- **Header orientation:** on both sides, the odd pins face the board's edge.
  Pin 1 is at the top of each header on the left, and at the bottom of each
  header on the right, because that side is turned by 180 degrees. Every
  header pin of a signal has its GPIO number on the silkscreen; `G` is
  ground.
- **Design rules:** 0.15 mm tracks and clearance, 0.3 mm holes and 0.5 mm
  vias at the least. `ice40-test-board.kicad_dru` allows 0.18 mm between the
  USB-C connector's outer ground pads and its peg holes.
- **Silkscreen:** the name, the version and the date (year/month) are on both
  sides. The version comes from the revision in the board's title block; the
  date is part of the text, so change both for a new version.

## Jumper

JP1 chooses where the 3.3 V comes from. Only one source can feed the board.

| JP1 | 3.3 V from |
| --- | ---------- |
| 1-2 | USB-C (J9), through the AMS1117-3.3 (U3) |
| 2-3 | The configuration board's 3V3 pin (J8 pin 1) |

The exerciser's 3V3 is never connected. The TLV75512 (U2) makes the 1.2 V
core supply from the 3.3 V, as U302 on the main board.

## Configuration and LEDs

- `CRESET_B` has a 4.7k pull-down (R5, as R307), so the iCE40 stays in reset
  until the loader releases it.
- `CDONE` has a 10k pull-up (R6, as R306). The red `CDONE` LED (D2) is
  driven through Q1, so it does not load `CDONE`.
- There is no SPI flash: the iCE40 starts in slave SPI mode, because
  `SPI_SS` is low when `CRESET_B` rises.
- There is no reset button: after a load the loader drives `CRESET_B` high
  push-pull, so a button to ground would short its GPIO. The loader's
  `reset` command does the same.
- The red heartbeat LED (D3) is on pin 100 through 220 Ohm (R8), as R305 and
  D301. It blinks once `~CAS` toggles.
- The red power LED (D1) is on 3.3 V. All three LEDs are red: green and
  white have too little headroom at 3.3 V.

## Measurement aids

- **`~CAS` and `~CASRAM` paths:** both signals pass through a 74LVC244A (U4,
  the type of U303 to U306), so that its effect is part of the measurement.
  The `~CAS` to `~CASRAM` delay that the exerciser measures includes U4
  twice, and the delays from `~CAS` to the other outputs and from the other
  inputs to `~CASRAM` include it once. For U4's own delay, compare
  `EX_~CAS` on J3 pin 8 with TP1, or TP2 with `EX_~CASRAM` on J2 pin 9.
- **Test points:** TP1 to TP6 are 1x2 pin headers with the signal on pin 1
  and ground on pin 2, for `~CAS`, `~CASRAM`, `CRESET_B`, `SPI_SS`,
  `SPI_SCK` and `CDONE`. The BK Precision 2120 (30 MHz) is only good enough
  for the configuration signals; the exerciser measures the fast ones.

## Use

1. Set JP1 to 1-2 (USB-C) for tests with the exerciser. On 2-3 the iCE40
   has no supply until the configuration board is on, which is step 5, and
   the exerciser would drive its inputs before that. Use 2-3 only for tests
   of the loader alone.
2. Connect the configuration board to J5 to J8 and the exerciser to J1 to
   J4, each with the four bench ribbon cables, pin 1 to pin 1.
3. Keep the configuration board off for now: the loader (#232) loads the
   iCE40 as soon as it starts. Power the test board from J9, then the
   exerciser from its own USB port. The iCE40 is not configured yet (R5
   holds `CRESET_B` low), so its I/Os are inputs.
4. Send `mode u301` to the exerciser (#272), and check that it answers `ok`.
   It starts in U1401 mode, in which it drives GPIO8 to GPIO15, 24 to 28 and
   32. Those are outputs of the iCE40, and there are no series resistors, so
   the iCE40 must not be loaded before this step. U4 drives `~CASRAM`
   (GPIO24) as soon as the test board has power, so do not start a run in
   any other mode while the two boards are connected.
5. Power the configuration board from its own USB port, with the loader
   built and uploaded to it before. It loads `u301.bin` at start-up; the
   `CDONE` LED lights when the load succeeds. Its README lists the tests:
   `load 100` at the default clock and at 25 MHz, `bad`, and the scope
   checks on TP3 to TP6.
6. Send `enable 1` to the loader to turn on the iCE40's outputs
   (`PLA_ENABLE`).
7. Run `tools/bench/bench.py u301 --ex <port>` (#272). It drives the inputs
   and compares the outputs with the reference model; see "U301 mode" in
   `firmware/bench/README.md`. The heartbeat LED blinks while `~CAS`
   toggles.

Before the exerciser is reset, flashed or set to another mode, send `reset`
to the loader or unplug the configuration board, and start again at step 4.

## Parts

All parts except the mounting holes have an LCSC part number in the
`LCSC Part #` field.

`BOM Comment` holds the part's name or value for the BOM, as the schematic's
values, such as "Probe", do not always name a part. KiCad's BOM export
(Tools > Generate Bill of Materials) is set up for JLCPCB: it has the columns
`Designator`, `Comment`, `Footprint` and `JLCPCB Part#`, and leaves out the
mounting holes.

JLCPCB has its own origin and zero rotation for some packages. The footprints
whose names end in `_Aligned` follow them, so the position file fits without
corrections. When you replace a part, compare its footprint with the drawing
of the new part number at LCSC, and check JLCPCB's preview before ordering.

| Ref | Part | Footprint | LCSC |
| --- | ---- | --------- | ---- |
| U1 | ICE40HX1K-VQ100 | `compact64:TQFP-100_14x14mm_P0.5mm_Aligned` | C1519043 |
| U2 | TLV75512PDRV | `Package_SON:WSON-6-1EP_2x2mm_P0.65mm_EP1x1.6mm` | C2866903 |
| U3 | AMS1117-3.3 | `compact64:SOT-223-3_TabPin2_Aligned` | C6186 |
| U4 | 74LVC244APW | `compact64:TSSOP-20_4.4x6.5mm_P0.65mm_Aligned` | C6079 |
| Q1 | 2N7002 | `compact64:SOT-23_Aligned` | C8545 |
| D1 to D3 | Red LED, 0603 | `LED_SMD:LED_0603_1608Metric` | C2286 |
| J1, J2, J5, J6 | 2x10 pin header, 2.54 mm | `compact64:PinHeader_2x10_P2.54mm_Vertical_Aligned` | C492427 |
| J3, J4, J7, J8 | 2x4 pin header, 2.54 mm | `compact64:PinHeader_2x04_P2.54mm_Vertical_Aligned` | C53207328 |
| J9 | USB-C receptacle, HCTL HC-TYPE-C-16P-01A | `compact64:USB_C_Receptacle_HCTL_HC-TYPE-C-16P-01A_Aligned` | C2894897 |
| JP1 | 1x3 pin header and a jumper | `compact64:PinHeader_1x03_P2.54mm_Vertical_Aligned` | C32713269 |
| TP1 to TP6 | 1x2 pin header | `compact64:PinHeader_1x02_P2.54mm_Vertical_Aligned` | C32713268 |
| R1, R2 | 5.1k, 0402 | `Resistor_SMD:R_0402_1005Metric` | C25905 |
| R3, R7 | 1k, 0402 | `Resistor_SMD:R_0402_1005Metric` | C11702 |
| R4, R5 | 4.7k, 0402 | `Resistor_SMD:R_0402_1005Metric` | C25900 |
| R6 | 10k, 0402 | `Resistor_SMD:R_0402_1005Metric` | C25744 |
| R8 | 220, 0402 | `Resistor_SMD:R_0402_1005Metric` | C25091 |
| C1, C2, C4 | 4.7 uF, 0603 | `Capacitor_SMD:C_0603_1608Metric` | C19666 |
| C3 | 100 uF tantalum, case B | `Capacitor_Tantalum_SMD:CP_EIA-3528-21_Kemet-B` | C16133 |
| C5, C6 | 1 uF, 0402 | `Capacitor_SMD:C_0402_1005Metric` | C52923 |
| C7 to C17 | 100 nF, 0402 | `Capacitor_SMD:C_0402_1005Metric` | C1525 |
| H1 to H4 | M2.5 mounting hole | `MountingHole:MountingHole_2.7mm_M2.5_ISO7380` | |

## Manufacturing files

`dfm/<version>/` holds the files exported for JLCPCB for each version of the
board:

- `gerbers/`: Gerber layers, PTH and NPTH drill files and the Gerber job file
- `bom.csv`: bill of materials
- `ice40-test-board-all-pos.csv`: component placement (CPL) file, with
  JLCPCB's column headers

`hardware/.gitignore` never ignores files in a `dfm` folder, so a plain
`git add` takes all of them, including the two CSV files.

## Licence

Copyright (c) 2026 Mariella de Jong and contributors.

Licensed under the
[CERN Open Hardware Licence Version 2 - Strongly Reciprocal](../../../LICENSES/CERN-OHL-S-2.0.txt)
(CERN-OHL-S-2.0). See [LICENSE.md](../../../LICENSE.md) for how the licences
apply to this repository.
