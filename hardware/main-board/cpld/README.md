# U301 logic: the PLA replacement

The logic of U301 on the `PLA Replacement` sheet (#83, #93). It takes over
the PLA 906114-01 (U17), the 74LS139 (U15), two gates of the 7408 (U27) and
the `~AEC` inverter (U8 gate B), and passes `AEC` through to the address
latch U508 (#135). See [PLA replacement](../README.md#pla-replacement) in the
main board README for the circuit.

The schematic still has an XC9572XL. That chip is being replaced (#219), so
this directory holds only the parts that do not depend on the chip: the HDL
and its tests. The pin constraints, the build scripts, the `~CASRAM` delay
element and the programming file follow once the chip is chosen.

| File | Contents |
| ---- | -------- |
| `u301.v` | The logic, plain Verilog-2001 without vendor attributes |
| `casram_delay.v` | The `~CASRAM` delay element; this generic version has no delay, see [`~CASRAM` delay](#casram-delay) |
| `test/ref_u301.py` | Reference model, independent of the HDL |
| `test/tb_u301.v` | Exhaustive testbench |
| `test/check.py` | Compares the testbench output with the reference model |
| `test/tb_casram.v`, `test/delay_model.v` | Test of the `~CASRAM` timing structure with a 25 ns delay model |
| `test/tb_heartbeat.v` | Test of the heartbeat LED |
| `test/run.sh` | Runs all tests and the Yosys check |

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
- **Output enable:** every output except the heartbeat is in high impedance
  while `EN_OUTPUT` is low. The new chip must do this with a global output
  enable on one pin, not with logic per output.
- **Heartbeat (#131):** a counter on `~CAS` blinks D301, about once a second
  on PAL. It shows that U301 is programmed and that the VIC-II runs. It is
  the only register in the design, it is not switched off by `EN_OUTPUT`,
  and it does not touch the bus logic. `HEARTBEAT = 0` removes it.

## Pins

The schematic's netlist (KiCad 10, `kicad-cli sch export netlist`) matches
the pin table of #93 and of the main board README, with these notes:

- Pin 57 drives the heartbeat LED D301 through R305 (#131). The table in #93
  still lists it as free.
- Some nets have other names: `~SID` is `~SID_ENABLE`, `~CIA1` and `~CIA2`
  are `~SELECT` on the CIA sheets, and `EN_OUTPUT` is the global net
  `EN_PLA`.

The pin numbers below are those of the XC9572XL (VQ64) on the current
schematic. They change with #219; the HDL port names stay.

| Port | Net | Dir | XC9572XL pin | Original function |
| ---- | --- | --- | ------------ | ----------------- |
| `n_cas` | `~CAS` | in | 16 | PLA I0 |
| `n_loram`, `n_hiram`, `n_charen` | `~LORAM`, `~HIRAM`, `~CHAREN` | in | 12, 11, 13 | PLA I1, I2, I3 |
| `n_va14` | `~VA14` | in | 8 | PLA I4 |
| `a15`, `a14`, `a13`, `a12` | `A15` to `A12` | in | 64, 63, 62, 61 | PLA I5 to I8 |
| `ba` | `BA` | in | 19 | PLA I9, U27 |
| `aec` | `AEC` | in | 20 | PLA I10 (inverted), U27, U8 |
| `r_w` | `R/~W` | in | 15 | PLA I11 |
| `n_exrom`, `n_game` | `~EXROM`, `~GAME` | in | 9, 10 | PLA I12, I13 |
| `va5`, `va4` | `VA5`, `VA4` | in | 18, 17 | PLA I14, I15 (VA13, VA12) |
| `a8`, `a9`, `a10`, `a11` | `A8` to `A11` | in | 7, 58, 59, 60 | U15 |
| `n_dma` | `~DMA` | in | 23 | U27 |
| `en_output` | `EN_PLA` | in | 5 (GTS1) | Output enable |
| `n_casram` | `~CASRAM` | out | 27 | PLA F0 |
| `n_basic`, `n_kernal`, `n_charom` | `~BASIC`, `~KERNAL`, `~CHAROM` | out | 31, 32, 33 | PLA F1, F2, F3 |
| `gr_w` | `GR/~W` | out | 34 | PLA F4 |
| `n_roml`, `n_romh` | `~ROML`, `~ROMH` | out | 24, 25 | PLA F6, F7 |
| `n_vic`, `n_sid` | `~VIC`, `~SID_ENABLE` | out | 22, 35 | U15 1Y0, 1Y1 |
| `n_cia1`, `n_cia2` | `~SELECT` (CIA 1), `~SELECT` (CIA 2) | out | 38, 39 | U15 2Y0, 2Y1 |
| `n_io1`, `n_io2` | `~I/O1`, `~I/O2` | out | 40, 42 | U15 2Y2, 2Y3 |
| `n_coloram` | `~COLORAM` | out | 36 | U27 |
| `n_aec` | `~AEC` | out | 43 | U8 gate B |
| `caec` | `CAEC` | out | 44 | U27 |
| `rdy` | `RDY` | out | 45 | U27 |
| `aec_n_oe` | `AEC_~{OE}` | out | 46 | None (#135) |
| `heartbeat` | to R305, D301 | out | 57 | None (#131) |

`~ROML`, `~ROMH`, `~I/O1` and `~I/O2` go to the expansion port. If the new
chip has a slow slew rate option, use it for these four.

## Tests

The tests need no hardware and no vendor tools: Icarus Verilog, Yosys and
Python 3, for example from the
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
  `EN_OUTPUT` low, all 65,536 PLA input combinations must leave every output
  in high impedance.
- **`~CASRAM` timing structure** (`test/tb_casram.v`): replaces the delay
  element with a 25 ns transport delay (`test/delay_model.v`) and checks
  that both edges of `~CASRAM` follow `~CAS` by 25 ns, and that the cases of
  [`~CASRAM` delay](#casram-delay) give no low pulse on `~CASRAM`: an I/O
  write followed 10 ns after `~CAS` rises by a RAM address or by a VIC-II
  cycle, and a VIC-II character ROM fetch whose `VA4` settles 10 ns after
  `~CAS` falls. With only `~CAS` delayed, the first two fail; with the whole
  term delayed, the third fails.
- **Heartbeat** (`test/tb_heartbeat.v`): with a 4-bit counter, the LED
  toggles every 8 rising edges of `~CAS`, also with the outputs off; with
  `HEARTBEAT = 0` it stays low.
- **Yosys:** synthesises the design to generic gates (`synth`, `check
  -assert`) as a syntax and sanity check. It is not a fit to a chip. The
  Yosys netlist then goes through the same 2^21 sweep.

Result on 2026-12-21: 1298 of 1298 memory map cells, 2,097,152 of 2,097,152
vectors for the HDL and for the Yosys netlist, 65,536 vectors with the
outputs off, the five `~CASRAM` timing cases and the heartbeat test pass. Yosys reports no problems and
uses 18 tri-state buffers and 21 flip-flops (the heartbeat counter). The
test does find errors: changed equations (for example `BA` left out of the
I/O select, `~CIA2` on the wrong address, the Ultimax condition left out of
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
colour RAM writes on its rising edge, which now comes 10 to 25 ns earlier,
still well after the 6510 has put the data on the bus. Check this with
U1401 on the prototype.

**Mechanism:** depends on the chip (#219). `casram_delay.v` is the generic
version without delay; the chip's build replaces it. Options are a chain of
logic cells that the tools are told to keep, a carry chain, or a loop
through an unused pin. The value is then checked in the chip's timing
report, at its slowest and fastest corners, and measured on the prototype
(#158).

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

## Design identification

The supervisor checks at start-up that U301 holds the current design (#86).
On the XC9572XL that was the 32-bit USERCODE. How the new chip identifies
its design, and how the build sets the value, is chosen with #219.
