# netcheck: 5 V on 3.3 V pins, back-feeding, pin maps and pinouts

Three desk checks of the main board schematic (#226, #113), run on the netlist
that the KiCad 10 CLI exports from `hardware/main-board/compact64.kicad_sch`:

- `netcheck.py`: every pin of a 3.3 V part on a net that can carry more than
  3.6 V, with the protection found, and the paths that can back-feed a part
  whose supply is off.
- `pinmap.py`: the GPIO maps of the firmware, the FPGA pin constraints and
  the pin tables of the main board README against the schematic, net by net.
- `pinouts.py`: the 8500, 8565, 8580 and 4066 and the C64's ports against
  Commodore's pinouts, and for the serial socket J1601 the net in each hole
  of the footprint, because its maker numbers the contacts differently.

All exit with status 0 when everything is accounted for, and with 1
otherwise, so they can run in a pipeline once it has the KiCad CLI.

## Running

From the repository root:

```sh
python3 tools/netcheck/netcheck.py        # levels and back-feeding
python3 tools/netcheck/netcheck.py -v     # also list every protected pin
python3 tools/netcheck/pinmap.py          # pin maps; -v lists the matches
python3 tools/netcheck/pinouts.py         # chips and ports against the C64
```

- **KiCad CLI:** the scripts export the netlist themselves with the KiCad 10
  CLI. They take `$KICAD_CLI`, else the `kicad-cli` of a mounted KiCad
  AppImage (`/tmp/.mount_kicad*/usr/bin/kicad-cli`), else `kicad-cli` on the
  `PATH`, and stop if it is not KiCad 10.
- **Exported netlist:** `--netlist file.xml` reads a netlist exported
  before, for example with
  `kicad-cli sch export netlist --format kicadxml -o file.xml hardware/main-board/compact64.kicad_sch`.
- **Python:** 3.11 or later (for `tomllib`), no other packages. A run takes
  about 10 s, most of it for the export.

## What netcheck.py checks

The script sorts the parts by the rail on their supply pins (VCC, VDD,
IOVDD; the core supplies of the RP2354Bs and of U301 do not count) and
prints that table first. Rails are recognised by name (`RAILS`), and a net
fed from a rail through a ferrite bead takes its rail, such as the VIC-II's
`VCC` from `CAN+5V`. `+3V3` is the only rail that stays on while the
supervisor runs; `+5V`, `CAN+5V`, `+9V` and the others are switched by the
input switch (main board README, Input switch).

Current can flow between nets through resistors, ferrite beads, solder
jumpers (taken as closed), potentiometers, the 4066's switches and diodes
(from anode to cathode). Connectors inside the board (bring-up headers)
are taken as open.

**L, levels.** For each signal pin of a 3.3 V part, everything that can put
more than 3.6 V on its net, up to four steps away:

- a pin of a 5 V part that can drive (output, bidirectional, 3-state,
  open emitter, passive; not open collector and not inputs),
- a rail above 3.6 V, directly or through a pull-up,
- a pin of an external port (`PORTS`): expansion, cassette, control,
  serial and user port, the USB ports, the A/V outputs (no DC from
  outside). Every signal pin of a port counts as 5 V except the USB data
  lines (3.6 V).

The voltage at the pin takes resistors from the pin's net to GND or `+3V3`
into account (dividers). The pin is protected if that voltage is within the
limit of the pin (`TOLERANCE`, from the datasheets):

| Part | Limit while powered | While unpowered |
| ---- | ------------------- | --------------- |
| RP2354B GPIO0 to GPIO39, RUN, SWCLK, SWDIO (fault tolerant) | 5.5 V | 3.63 V |
| RP2354B GPIO40 to GPIO47 (ADC), QSPI, XIN, USB | IOVDD + 0.5 V | |
| Nexperia 74LVC244A, 74LVC257A, 74LVC373A; 74LVC2G17; SN74LVC06A: inputs, and outputs while off or open drain | 5.5 V | 5.5 V (IOFF) |
| The same, push-pull outputs while driving | VCC + 0.5 V | |
| iCE40HX1K (U301) | 3.6 V | |
| AT24C256C | 7 V | 7 V |
| Other 3.3 V parts (MS5351M, SD card) | VDD + 0.3 V | |

RP2350: datasheet tables 1673, 1674 and 1680. A pin over its limit is a
finding, with the paths and the current a series resistor would let into a
clamp.

**B, back-feeding.** With `+3V3` up and the switched rails off: every net
where a part on `+3V3` (or a pull-up or tie to `+3V3`), on the net or up
to two steps away, can drive a pin of a part on a switched rail, or a
pull-up to a switched rail. The drivers are sorted by kind: `firmware`
(an RP2354B: input with pull-down in reset, the firmware decides), `fpga`
(U301), `3-state` (with the nets of its enable pins and their pull-ups),
`push-pull`, `pull-up` and `tie`. The kinds are part of the finding's id,
so a new kind of driver on a net makes a new finding. Inputs without a
clamp to their supply (the 74AHCT1G08 and 74AHCT1G125, the TPS2051C's EN
and FLT, `NO_CLAMP_INPUTS`) cannot be fed; those nets are listed apart.

**X, board off.** With the whole board off, a device with its own supply on
the serial port, the user port or the USB-C port can still drive its lines.
For each 3.3 V pin such a port reaches, the script solves the resistor
network with all rails at 0 V for two kinds of device: one with a 1k
pull-up to 5 V (as on the serial bus of a 1541) and one with a stiff 5 V
output. A pin over its unpowered limit with the 1k device is a finding; one
that is only over it with a stiff output is listed apart. The figures are
a lower bound, not a worst case: a device that drives several lines high
feeds the unpowered `+5V` rail through the other pull-ups (R1615 to R1628
on the user port) and lifts it above 0 V, so each pin can rise towards the
figure for a stiff output.

**V, input levels.** 5 V CMOS inputs that need more than 2.4 V for a high
(the 4066's control inputs, 3.5 V) and that a 3.3 V part drives without a
pull-up to 5 V.

**R, rails.** A supply pin on a net that is not a known rail: add it to
`RAILS`.

## Decisions

`decisions.toml` records a decision for each finding, matched by its id
with a shell-style pattern: `accepted` (by design, with the README section
that says why) or `problem` (needs a change or a decision; listed in #226).
The script prints the decision under each finding and exits with status 1
while a finding has no decision, or a decision matches no finding (remove
it). After a schematic change, run the script, look at every finding
marked `[OPEN]`, and add a decision or fix the schematic.

## What pinmap.py checks

- **U1401:** `C64_GPIO_*` in `firmware/libraries/Compact64Bus/src/c64bus_pins.h`.
- **U1501 and U1601:** `CIA_GPIO_*`, `CIA1_GPIO_*`, `CIA2_GPIO_*`,
  `cia1_pa_gpio` and `cia1_pb_gpio` in
  `firmware/libraries/Compact64Cia/src/c64cia_pins.h`, and
  `board_heartbeat_gpio` in `firmware/cia/board_cia1.c` and `board_cia2.c`.
- **U1301 (the supervisor):** `SV_PIN_*` in `firmware/supervisor/pins.h`, and
  the pins that Compact64Sd, Compact64SdUsb, Compact64Link, Compact64Tape and
  Compact64Ice40 define for the SD card, `VBUS_DET`, the I2C link, the
  cassette lines and U301.
- **U301:** every `set_io` in `hardware/main-board/cpld/ice40/u301.pcf`,
  the global buffer pins for `~CAS` and `PLA_ENABLE`, and every connected
  pin of U301 that has no constraint (except the configuration pins and
  U306's three unused outputs).
- **README:** the `Pins` tables of the supervisor, the RAM and ROM
  controller and the CIA controllers (GPIO, pin number and net), the U301
  table of the PLA replacement, and the supervisor GPIOs named in the
  `Programming and start-up` text of each controller.

The expected net of each firmware symbol is in the tables at the top of
`pinmap.py`. A pin matches when that net is on the pin, or one step away
through a series resistor, a ferrite bead or a buffer channel (U1402,
U1602, U303 to U306); a heartbeat pin must reach an LED through a resistor.
A new pin of a firmware needs a line in its table: the script reports a symbol
of the table that the firmware does not define, but not the other way round.
