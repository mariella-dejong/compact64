# U301 logic: the PLA replacement

The logic of U301 on the `PLA Replacement` sheet (#83, #93). It takes over
the PLA 906114-01 (U17), the 74LS139 (U15), two gates of the 7408 (U27) and
the `~AEC` inverter (U8 gate B), and passes `AEC` through to the address
latch U508 (#135). See [PLA replacement](../README.md#pla-replacement) in the
main board README for the circuit.

U301 is a Lattice iCE40HX1K-VQ100 FPGA (#219). It replaces the XC9572XL,
which is discontinued. The logic in `u301.v` does not depend on the chip;
the chip-specific parts are in `ice40/`.

| File | Contents |
| ---- | -------- |
| `u301.v` | The logic, plain Verilog-2001 without vendor attributes |
| `casram_delay.v` | The `~CASRAM` delay element; this generic version has no delay, see [`~CASRAM` delay](#casram-delay) |
| `test/ref_u301.py` | Reference model, independent of the HDL |
| `test/tb_u301.v` | Exhaustive testbench |
| `test/check.py` | Compares the testbench output with the reference model |
| `test/tb_casram.v`, `test/delay_model.v` | Test of the `~CASRAM` timing structure with a 25 ns delay model |
| `test/tb_heartbeat.v` | Test of the heartbeat LED |
| `test/nonansi.py` | Helper for the read-back test of `u301.bin` |
| `test/run.sh` | Runs all tests, the Yosys check and the iCE40 build |
| `ice40/u301.pcf` | Pin constraints |
| `ice40/casram_delay_ice40.v` | The `~CASRAM` delay element for the iCE40 |
| `ice40/build.sh` | Builds `u301.bin`, `timing.txt` and `glitches.txt` |
| `ice40/timing.py` | Pin-to-pin timing of the routed design |
| `ice40/glitches.py` | Finds the glitches that the routed design can make (see [Glitches](#glitches)) |
| `ice40/glitches.txt` | Its result, for the bench test of the chip (#225) |
| `ice40/timing.txt` | Timing of `u301.bin`, the configuration file that the supervisor loads (#86); `u301.bin` itself is built, not committed |

## Logic

- **PLA:** the equations of the 906114-01 from section 2.7 of
  [The C64 PLA Dissected](http://skoe.de/docs/c64-dissected/pla/c64_pla_dissected_a4ds.pdf)
  by Thomas 'skoe' Giesel. `u301.v` groups the product terms by memory area
  and cartridge mode; it is written for this project and copies neither the
  paper's VHDL nor the DodgyPLA's Verilog.
- **PLA input I10** is `~AEC`. The board has `AEC`, so the HDL inverts it.
- **`~I/O`** (PLA F5), `~COLOR` and `~CIAS` (U15 1Y2 and 1Y3) are internal.
- **U15:** `~I/O` enables the first half, `A10` and `A11` select `~VIC`,
  `~SID`, `~COLOR` and `~CIAS`. `~CIAS` enables the second half, `A8` and
  `A9` select `~CIA1`, `~CIA2`, `~I/O1` and `~I/O2`.
- **U27 and U8:** `~COLORAM` = `~COLOR` AND `AEC`, `CAEC` = `AEC` AND
  `~DMA`, `RDY` = `BA` AND `~DMA`, `~AEC` = NOT `AEC`; `AEC_~{OE}` = `AEC`.
- **`PLA_ENABLE`:** from the supervisor (GPIO14), with a 4.7k pull-down.
  - Low: every output is driven high, and `n_buf_oe` turns off U305, the
    buffer for `~VIC`, `~SID`, `~ROML`, `~ROMH`, `~I/O1`, `~I/O2`, `CAEC` and
    `RDY`. High selects nothing: all selects are active low, `GR/~W` high
    means read, and `~AEC` and `AEC_~{OE}` high keep U505, U506 and U508
    off. The direct outputs are not tri-stated: they go to 3.3 V chips that
    are always powered.
  - High: the logic runs, and U305 is on.
- **Heartbeat (#131):** a counter on `~CAS` blinks D301, about once a second
  on PAL. It shows that U301 is configured and that the VIC-II runs. It is
  the only register in the design, it keeps running while `PLA_ENABLE` is
  low, and it does not touch the bus logic. `HEARTBEAT = 0` removes it.

### Before configuration

The iCE40 holds its configuration in SRAM, so the supervisor loads
`u301.bin` at every power-up (#86). Until then, and while it loads, every
I/O pin is an input with a weak pull-up to 3.3 V (11 to 128 uA, data sheet
FPGA-DS-02029). R303, R304 and R308 hold `~AEC`, `AEC_~{OE}` and U305's
`~OE` high, so U505, U506, U508 and U305 stay off. The other direct
outputs (`~CASRAM`, the ROM selects, `GR/~W`, `~COLORAM` and the CIA
selects) have only the weak pull-up: a pull-down in a receiving chip, for
example the RP2354B's default input pull-down of about 50k, can win and
read them as low. Load U301 before U1401, U1501 and U1601 look at these
lines (#86). After configuration, unused pins have no pull-up.

## Pins

From the netlist of the `PLA Replacement` sheet (KiCad 10, `kicad-cli sch
export netlist`, branch `219-ice40`), in `ice40/u301.pcf`. All banks are at
3.3 V (LVCMOS33). The 5 V inputs come through the 74LVC244A buffers U303,
U304 and U306, which are always on. U306's inputs for pins 15, 16 and 18
are tied to ground; the design does not use those pins. Pins 43 to 49 are
the configuration pins (`CDONE`, `CRESET_B`, SPI) to the supervisor.

| Port | Net | Dir | iCE40 pin | Through | Original function |
| ---- | --- | --- | --------- | ------- | ----------------- |
| `n_cas` | `~CAS` | in | 62 (GBIN3) | U303 | PLA I0 |
| `n_loram`, `n_hiram`, `n_charen` | `~LORAM`, `~HIRAM`, `~CHAREN` | in | 54, 53, 56 | U303 | PLA I1, I2, I3 |
| `n_va14` | `~VA14` | in | 21 | U306 | PLA I4 |
| `a15`, `a14`, `a13`, `a12` | `A15` to `A12` | in | 74, 73, 72, 71 | U304 | PLA I5 to I8 |
| `ba` | `BA` | in | 59 | U303 | PLA I9, U27 |
| `aec` | `AEC` | in | 24 | U306 | PLA I10 (inverted), U27, U8 |
| `r_w` | `R/~W` | in | 57 | U303 | PLA I11 |
| `n_exrom`, `n_game` | `~EXROM`, `~GAME` | in | 51, 52 | U303 | PLA I12, I13 |
| `va5`, `va4` | `VA5`, `VA4` | in | 20, 19 | U306 | PLA I14, I15 (VA13, VA12) |
| `a8`, `a9`, `a10`, `a11` | `A8` to `A11` | in | 65, 66, 68, 69 | U304 | U15 |
| `n_dma` | `~DMA` | in | 25 | U306 | U27 |
| `pla_enable` | `PLA_ENABLE` | in | 90 (GBIN0) | direct | Output enable |
| `n_casram` | `~CASRAM` | out | 82 | direct | PLA F0 |
| `n_basic`, `n_kernal`, `n_charom` | `~BASIC`, `~KERNAL`, `~CHAROM` | out | 81, 80, 79 | direct | PLA F1, F2, F3 |
| `gr_w` | `GR/~W` | out | 7 | direct | PLA F4 |
| `n_roml`, `n_romh` | `~ROML`, `~ROMH` | out | 34, 33 | U305 | PLA F6, F7 |
| `n_vic`, `n_sid` | `~VIC`, `~SID_ENABLE` | out | 36, 28 | U305 | U15 1Y0, 1Y1 |
| `n_cia1`, `n_cia2` | `~SELECT` of U1501, of U1601 | out | 85, 83 | direct | U15 2Y0, 2Y1 |
| `n_io1`, `n_io2` | `~I/O1`, `~I/O2` | out | 30, 29 | U305 | U15 2Y2, 2Y3 |
| `n_coloram` | `~COLORAM` | out | 3 | direct | U27 |
| `n_aec` | `~AEC` | out | 2 | direct | U8 gate B |
| `caec` | `CAEC` | out | 27 | U305 | U27 |
| `rdy` | `RDY` | out | 26 | U305 | U27 |
| `aec_n_oe` | `AEC_~{OE}` | out | 1 | direct | None (#135) |
| `n_buf_oe` | both `~OE` of U305, R308 10k pull-up | out | 99 | direct | None (#219) |
| `heartbeat` | to R305, D301 | out | 100 | direct | None (#131) |

## Tests

The tests need no hardware and no vendor tools: Icarus Verilog, Yosys,
nextpnr-ice40, the IceStorm tools and Python 3, all in the
[OSS CAD Suite](https://github.com/YosysHQ/oss-cad-suite-build/releases).

```sh
OSS_CAD_SUITE=/path/to/oss-cad-suite hardware/main-board/cpld/test/run.sh
```

Leave out `OSS_CAD_SUITE` if the tools are on the `PATH`. The run takes about
two minutes and stops with an error at the first failure.

- **Reference model** (`test/ref_u301.py`): evaluates the PLA straight from
  the paper's fuse table (section 2.6), copied character for character. The
  HDL is written from the equations (section 2.7), so the two come from
  different parts of the paper. The model's own check compares the table
  with the memory maps of the paper's appendix A, a third form of the same
  logic: 1298 cells, all CPU and VIC-II maps. U15, U27 and U8 are modelled
  from the 74LS139 truth table and the gates, as wired on the original
  board.
- **Exhaustive test** (`test/tb_u301.v`, `test/check.py`): all 2^21
  combinations of the 21 logic inputs (the 16 PLA inputs, `A8` to `A11` and
  `~DMA`), every output compared with the model. That covers all 65,536 PLA
  input combinations for every value of the glue logic's inputs. With
  `PLA_ENABLE` low, all 65,536 PLA input combinations must leave every
  output high.
- **`~CASRAM` timing structure** (`test/tb_casram.v`): replaces the delay
  element with a 25 ns transport delay (`test/delay_model.v`) and checks
  that both edges of `~CASRAM` follow `~CAS` by 25 ns, and that the cases of
  [`~CASRAM` delay](#casram-delay) give no low pulse on `~CASRAM`: an I/O
  write followed 10 ns after `~CAS` rises by a RAM address or by a VIC-II
  cycle, and a VIC-II character ROM fetch whose `VA4` settles 10 ns after
  `~CAS` falls. With only `~CAS` delayed, the first two fail; with the whole
  term delayed, the third fails.
- **Heartbeat** (`test/tb_heartbeat.v`): with a 4-bit counter, the LED
  toggles every 8 rising edges of `~CAS`, also with `PLA_ENABLE` low; with
  `HEARTBEAT = 0` it stays low.
- **Yosys:** synthesises the design to generic gates (`synth`, `check
  -assert`) as a syntax and sanity check.
- **iCE40 build:** runs `ice40/build.sh` and checks that its timing report
  matches the committed `ice40/timing.txt`, and its glitches
  `ice40/glitches.txt`. With other tool versions they may
  differ; the script then warns (with `STRICT_BUILD=1`, it fails).
- **The configuration file:** reads the `u301.bin` of that build back into
  Verilog (`iceunpack`, `icebox_vlog`) and runs the same 2^21 sweep and the
  `PLA_ENABLE` low check on it. This checks the file that goes to the
  board, after synthesis, placement and routing, including the delay chain.

Result on 2026-12-22: 1298 of 1298 memory map cells, 2,097,152 of 2,097,152
vectors for the HDL and for `u301.bin`, 65,536 vectors with `PLA_ENABLE`
low for both, the five `~CASRAM` timing cases and the heartbeat test pass.
Yosys reports no problems. The build reproduces `timing.txt`. A separate run
checked the heartbeat of `u301.bin` over 2^21 edges of `~CAS`. The test
does find errors: changed equations (for example `BA` left out of the I/O
select, `~CIA2` on the wrong address, the Ultimax condition left out of
`~ROMH`) give mismatches.

Apart from the `~CASRAM` structure test, the tests check the logic, not the
timing: the simulation has no delays.

## `~CASRAM` delay

On the original board, `~CASRAM` follows `~CAS` by the PLA's delay, 20 to
35 ns (table 3.4 of the paper). U1401 times its RAM accesses from both
edges of `~CASRAM`: it starts on the falling edge and stops driving the data
bus on the rising edge. The PAL 8565 may need the longer end of the range
(#152). A fast programmable chip needs about 10 ns or less, so the delay has
to be added on purpose.

**Requirement:** both edges of `~CASRAM` follow `~CAS` by 20 to 35 ns,
measured from pin to pin, at the chip's worst case and at its fastest. The
delay element must pass short pulses and must survive synthesis.

**Structure** (`u301.v`): `~CASRAM` = delayed(`~CAS` OR `not_ram`) OR
`not_ram`, where `not_ram` is the PLA's select logic without `~CAS`.
Statically this is the PLA's `~CASRAM` (the exhaustive test checks that).
The structure avoids two short low pulses on `~CASRAM` that would make
U1401 touch RAM in the wrong cycle:

- **Trailing edge:** when the address or `AEC` changes shortly after `~CAS`
  rises, for example from an I/O write to a RAM address, a design that only
  delays `~CAS` would let `~CASRAM` drop for a moment. Here the change
  reaches the delayed path only together with the risen `~CAS`, so
  `~CASRAM` stays high.
- **Leading edge:** in VIC-II cycles `VA4` and `VA5` (VA12 and VA13) settle
  only after `~CAS` falls. A design that delays everything would let
  `~CASRAM` fall on the old values and rise again when the character ROM or
  ROMH is selected. Here the short path through `not_ram` holds `~CASRAM`
  high, as long as `VA4` and `VA5` settle before the delayed `~CAS` arrives.

**`GR/~W`** also contains `~CAS` (PLA term p31) but is not delayed. On the
original board it followed `~CAS` by the PLA's delay too. U1401 latches
colour RAM writes on its rising edge, which now comes about 15 ns earlier,
still well after the 6510 has put the data on the bus. Check this with
U1401 on the prototype.

**Mechanism:** `casram_delay.v` is the generic version without delay, for
the logic tests. The iCE40 build uses `ice40/casram_delay_ice40.v`: a chain
of 15 LUTs, each an inverter, with the `keep` attribute so that Yosys does
not remove them. Inverters instead of buffers, so that differences between
rising and falling edges cancel. `STAGES=<n> ice40/build.sh` builds another
length; each LUT adds about 0.7 to 1.0 ns with its routing.

**Result** (`ice40/timing.txt`): `~CAS` to `~CASRAM` takes 19.7 to 26.3 ns
from pin to pin of U301. With U303 in front (74LVC244A, about 1.5 to 6 ns)
that is 21.2 to 32.3 ns at the board, inside the 20 to 35 ns of the
original PLA. The short paths through `not_ram` take at most 12.7 ns from
`VA4` and `VA5`, so these may settle up to about 7 ns after `~CAS` at
U301's pins before they could cause a short low pulse on `~CASRAM`. Check how late
they settle with an 8565 (#158).

The numbers come from IceStorm's timing model of the HX1K, whose slowest
corner is only about a third slower than its fastest. Lattice calls its timing worst case
and says real parts may be much faster, so a real chip may sit below the
model's minimum. Measure the delay on the prototype (#158) and change the
chain length if needed. Each build with the same sources, tools and seed
gives the same `u301.bin`, with the same delay; a change to the logic moves
the placement and can change the delay by about a nanosecond, so check
`timing.txt` after every build.

## Glitches

The original board decoded the I/O selects in two stages: the PLA, then the
74LS139. Both were slow, and LS-TTL swallows very short pulses. U301 decodes
in one stage, faster. When several address lines change at once, for
example at the start of a 6510 cycle, any decoder can produce a short
select pulse for an address in between. In U301 that pulse can be shorter,
but it is not filtered.

- **On-board chips:** the 6526 controllers, the VIC-II and the SID take
  their chip select with `PHI2`; U1401 times its accesses from `~CASRAM`,
  `~CAS` and `PHI2`. A short pulse outside those windows does no harm.
- **Expansion port:** `~I/O1`, `~I/O2`, `~ROML` and `~ROMH`. A cartridge that
  clocks a register on an edge of `~I/O1` or `~I/O2` without `PHI2` could
  see an extra edge. This is the case to check with a logic analyser on the
  prototype, as #93 lists, and with the cartridges listed there.
- **`~CASRAM`:** see above.

The HDL does not filter glitches: a filter would need a clock or a delay,
and `PHI2` is not an input of U301.

**When only one input changes**, most outputs cannot glitch at all.
`ice40/glitches.py` works this out for the routed design, for every input
and all 2^21 vectors, whatever the path delays are, and `ice40/glitches.txt`
is its list. Apart from `~CASRAM`, only four outputs can leave their level
and come back, and all of them only upwards, so a chip is deselected for a
moment and none is selected by mistake:

| Input | Output | Longest pulse (`span`) | Over by (`last`) |
| ----- | ------ | ---------------------- | ---------------- |
| `AEC` | `~COLORAM` | 5.6 ns | 12.9 ns |
| `AEC` | `~CHAROM` | 3.4 ns | 13.1 ns |
| `AEC` | `~ROMH` | 3.0 ns | 11.7 ns |
| `~EXROM` | `~ROML` | 2.6 ns | 11.4 ns |

`~COLORAM` is the likely one: it is `~COLOR AND AEC`, and `AEC` is there
before `~COLOR` has fallen. These pulses end before the output's longest
delay from that input. Until then the output may still be at its old level
after a normal change too, so nothing on the board may use it yet. For
`~CASRAM` the list also has low pulses. They would need a path around the
delay chain that is slower than the chain, so the bench test counts any
glitch there as a fault.

## Timing

From `ice40/timing.txt`, pin to pin of U301, IceStorm model, I/O buffers of
the iCE40 included. The board adds U303, U304 or U306 (about 1.5 to 6 ns)
before U301, and U305 (the same) after it for `~VIC`, `~SID`, `~ROML`,
`~ROMH`, `~I/O1`, `~I/O2`, `CAEC` and `RDY`. The 1.5 to 6 ns are Nexperia's
limits for the 74LVC244A at 3.0 V to 3.6 V, 50 pF and 500 Ohm, -40 to
+85 °C (1.5 ns minimum, 5.9 ns maximum, 2.9 ns typical; checked in #226).

| Path | U301 | At the board, worst |
| ---- | ---- | ------------------- |
| Address to chip selects, worst (`~I/O1`, `~I/O2`) | up to 14.0 ns | about 26 ns |
| Address to `~CIA1`, `~CIA2`, `~COLORAM`, `~CHAROM` | up to 13.3 ns | about 19 ns |
| `AEC` to `AEC_~{OE}` | 6.9 to 8.7 ns | 8.4 to 14.7 ns |
| `AEC` to `~AEC` | 6.9 to 8.7 ns | 8.4 to 14.7 ns |
| `BA` to `RDY` | 6.6 to 8.2 ns | 9.6 to 20.2 ns |
| `AEC` to `CAEC` | 6.5 to 8.1 ns | 9.5 to 20.1 ns |
| `~CAS` to `GR/~W` | 7.4 to 9.3 ns | 8.9 to 15.3 ns |
| `~CAS` to `~CASRAM` | 19.7 to 26.3 ns | 21.2 to 32.3 ns |

On the original board the chip selects took about 25 ns (the PLA) and the
I/O selects another 74LS139 stage, so U301 is faster everywhere except
`~CASRAM`, which is delayed on purpose. `AEC_~{OE}` was expected at about
10 ns (#93); at the board it is 8 to 15 ns. The design uses 89 of the 1280
logic cells.

## Configuration file

`u301.bin` is the file the supervisor loads into U301 over SPI at every
power-up (#86); the iCE40 keeps its configuration in SRAM. It is not in the
repository: the pipeline builds it, tests it and publishes it.

The build is reproducible. With the same sources, the same OSS CAD Suite
release and the same nextpnr seed, every build gives the same `u301.bin`
byte for byte, so the same placement and the same `~CASRAM` delay. The
pipeline pins the release, `2026-12-21`, with its SHA-256.

- **Pipeline:** the `cpld` job in
  [`firmware/azure-pipelines.yml`](../../../firmware/azure-pipelines.yml)
  runs on every pull request that changes `cpld/` or `firmware/`. It runs
  `test/run.sh` with `STRICT_BUILD=1`, which builds `u301.bin`, checks it
  exhaustively, and fails if the timing report or the glitches differ from
  the committed `ice40/timing.txt` and `ice40/glitches.txt`. It publishes the tested file as the artifact
  `u301-configuration` (`u301-<build>.bin`, with `timing.txt`,
  `BUILD_INFO.txt` and `SHA256SUMS`).
- **Firmware:** the firmware job of the same pipeline waits for the `cpld`
  job, downloads `u301-configuration` and embeds its `u301.bin` as a C array
  (`firmware/u301_image.py`, which writes `u301_image.h` into the build
  folder, never into the repository). A local firmware build takes the file
  from `U301_BIN` or runs `ice40/build.sh` itself when the OSS CAD Suite is
  there. The loader is the `Compact64Ice40` library in
  `firmware/libraries/`, see
  [Loading U301](../../../firmware/README.md#loading-u301); the bench
  sketch `firmware/bench/ice40-loader` tries it on the test board (#225).
- **`timing.txt` stays in the repository:** it is text, so a pull request
  shows how a change moves the delays, and as the pipeline compares it, a
  change to the sources or the tools without a new `timing.txt` fails.
- **After a change** to `u301.v`, `ice40/casram_delay_ice40.v` or
  `ice40/u301.pcf`, build with the pinned release, check the delays and
  commit `ice40/timing.txt` and `ice40/glitches.txt`:

  ```sh
  OSS_CAD_SUITE=/path/to/oss-cad-suite-2026-12-21 hardware/main-board/cpld/ice40/build.sh
  ```

  `build.sh` writes `u301.bin` next to `timing.txt`; git ignores it.
- **Newer tools:** change the release and its checksum in the pipeline and
  commit the `timing.txt` and `glitches.txt` of that release in the same
  pull request.
- **The prototype** is measured with a specific build (#158): note the
  build number of the `u301-configuration` artifact it was loaded with.

## Design identification

The iCE40 has no USERCODE. Because it loses its configuration at every
power-down, the supervisor always loads the `u301.bin` it carries, so it
does not need to compare versions before it programs.

- **Build ID:** the firmware build embeds the SHA-256 of `u301.bin` with
  it; its first 16 hex digits are the build ID that the firmware reports
  (`U301_BUILD_ID` in the generated `u301_image.h`), with the file's origin
  (pipeline build number, or local build and commit). As the build is
  reproducible, the ID names the design and the tools.

To know that the load worked:

- **`CDONE`:** goes high only after a complete configuration; the iCE40
  checks the file's CRC while it loads. The supervisor reads it on `PLA_CDONE`.
- **Heartbeat:** D301 blinks once the VIC-II runs.
- **Proposal, not implemented:** after configuration the SPI pins (43 to
  49) are ordinary I/O. The design could shift out a 32-bit ID, for example
  the version or part of a hash of the sources, on `PLA_SDO` while the
  supervisor holds `PLA_SS` low and clocks `PLA_SCK`. That takes about 40
  logic cells and lets the supervisor confirm which design runs. The pins
  must then be declared in `u301.pcf`, and the supervisor must keep driving
  `PLA_SS` and `PLA_SCK` after configuration.
