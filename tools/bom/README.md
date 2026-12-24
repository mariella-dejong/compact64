# BOM and footprint audit

`audit.py` checks the main board's bill of materials and footprints before an
order at JLCPCB (#238). It exports the BOM and the netlist of
`hardware/main-board/compact64.kicad_sch` with the KiCad 10 CLI, then looks
every LCSC number up on JLCPCB's public part pages.

```
tools/bom/audit.py                 # fetch part data older than 30 days, print the report
tools/bom/audit.py --offline       # use only the cached part data
tools/bom/audit.py --suggest       # also search JLCPCB for basic drop-ins
tools/bom/audit.py --boards 10     # stock check for 10 boards (default 5)
tools/bom/audit.py -o report.md    # write the report to a file
```

The script exits with status 1 if a check finds an error. It needs Python 3.11
or later (for `tomllib`) and a KiCad 10 `kicad-cli`. It looks for one in
`$KICAD_CLI`, then in a mounted KiCad AppImage (`/tmp/.mount_kicad*`), then
on the `PATH`. It reads the KiCad footprint libraries next to that
`kicad-cli`, and the project library in `hardware/components`.

## Part data

The part data comes from JLCPCB's part detail page and parts search. Only LCSC
numbers are sent, plus a value and a package for `--suggest`. Each part's data
is cached as JSON in `$XDG_CACHE_HOME/compact64-bom` (by default
`~/.cache/compact64-bom`) and fetched again after 30 days (`--max-age`). If
JLCPCB cannot be reached, the report lists the parts that could not be
checked.

JLCPCB's data has no life-cycle status. End-of-life parts only show up as low
stock.

## Checks

| Check | What it does |
| ----- | ------------ |
| M | Every fitted part has an LCSC number that JLCPCB knows. Lists the parts that are not fitted (DNP, excluded from the BOM), the through-hole parts and the sockets. |
| P | The footprint matches the LCSC part's package (table `PACKAGES` in `audit.py`). Connectors and other parts without a table entry need a comparison by hand; the result goes into `[footprint_review]` in `pinouts.toml`. |
| V | The value of resistors, capacitors, inductors and ferrite beads matches the LCSC part. |
| U | A capacitor's voltage rating covers the highest voltage of its nets. The voltages come from `rails.toml` and are carried through resistors, ferrite beads, inductors and diodes. *transient* means below the 21.5 V that the input TVS lets through; *margin* means below 1.5 times the steady voltage. |
| S | Enough stock for `--boards` boards: error below the need, *low* below twice the need or below 100. |
| E | Extended parts, which add a setup fee per unique part, and preferred extended parts, which do not. Reviewed replacements go into `[dropin]` in `pinouts.toml`. `--suggest` searches for a basic part with the same value and package and at least the same voltage, dielectric, tolerance and power. |
| F | Every symbol pin has a footprint pad, and every footprint has a courtyard and a fab layer. Pads without a pin are listed, except those in `[extra_pads]`. |
| N | The symbol's pin functions match the manufacturer's pinout in `pinouts.toml`, for transistors, diodes, regulators, logic and other ICs. Each entry names the datasheet it was checked against. Pins without a name are checked by their KiCad pin type (`type:input`). |
| T | The JLCPCB placement rotation correction for each footprint, from `rotations.toml`. |

## Files

| File | Contents |
| ---- | -------- |
| `audit.py` | The checks and the report |
| `kicad.py` | KiCad CLI export, netlist and footprint parser |
| `jlcpcb.py` | JLCPCB part data with the on-disk cache |
| `pinouts.toml` | Manufacturer pinouts, footprints reviewed by hand, extra pads, reviewed drop-ins |
| `rails.toml` | Steady and transient voltages of the supply nets |
| `rotations.toml` | Placement rotation corrections |

## Rotations

The rotation corrections are the ones that the community tools for KiCad and
JLCPCB use: JLCKicadTools' `cpl_rotations_db.csv` and the kicad-jlcpcb-tools
plugin. They do not come from JLCPCB, and they disagree for some packages.
Always check every part in JLCPCB's placement preview after uploading the
position file. Footprints marked `?` have no known rule; check their pin 1
or their polarity there as well.

## Adding a part

When a new transistor, diode, regulator or IC is added to the schematic, the
N check lists it under "Not in `pinouts.toml` yet". Add its pinout from the
datasheet, with the datasheet's name and revision in the comment.
