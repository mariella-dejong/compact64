# Edge times and logic levels

A desk check of the lines that depend on a pull-up, of the serial bus, and
of the logic levels between the 3.3 V parts and the NMOS chips (#113 risks 7
and 10 and the rise times of its table, #288). The results are in
[`results.md`](results.md).

```sh
NGSPICE=ngspice tools/edges/edges.py                   # exports the netlist with the KiCad 10 CLI
NGSPICE=ngspice tools/edges/edges.py --netlist board.xml
```

Python 3.11 or later and ngspice (42 used). The pull-up values and their
rails are read from the netlist, and the script stops if a pull-up no longer
goes to the rail it expects. The deadlines of `~VA14` and `~VA15` come from
[`tools/timing/budget.toml`](../timing/budget.toml), so run this script again
when that budget changes.

## How it works

- **Released lines** are an RC network: `t = R C ln(V / (V - 2.0 V))`, with
  the supply 5 % low and the resistor 1 % high. The start is taken as 0 V,
  which is a little pessimistic.
- **Pulled lines** use the RP2350's guaranteed low level (0.5 V at the rated
  current of the drive setting) as a resistor, with the supply 5 % high.
- **The serial bus** is an ngspice transient: U1602, its ferrite bead, and a
  daisy chain of devices with a 1k pull-up and 50 to 100 pF each on 60 Ohm
  cable of 100 to 150 pF per metre. The device and cable figures are
  assumptions; the 24 mA low level of the SN74LVC06A is TI's (0.55 V, and
  0.8 V up to 125 C, which is the "worst" case here).
- **Levels** compare the guaranteed output levels with the guaranteed input
  levels: Nexperia and TI 74LVC data sheets at 3.0 V to 3.6 V, the RP2350
  data sheet (table 1683), the MS5351M data sheet, the 6510 data sheet (page
  3), the preliminary 6567 specification and the 6581 data sheet. The 8565
  and the 8580 have no public DC table; the NMOS figures stand in for them.

What it does not contain: the real capacitance of the board, crosstalk and
ground bounce. Those need the layout.

## What it shows

- **`~VA14`, `~VA15` (1.5k, #288):** the limit is 98 pF at PAL 100 %, 76 pF
  at NTSC 100 %, 64 pF at PAL 110 % and 44 pF at NTSC 110 %. Each line has
  two RP2354B pins, and `~VA14` one 74LVC244A input (4 pF). If the layout
  keeps each line under about 40 pF, everything fits on paper. That leaves
  roughly 25 cm of trace at 1 pF per cm, with 5 pF assumed per RP2354B pin
  (the data sheet gives no figure). With 1k the limit at NTSC 110 % is 67 pF, at 5 mA
  per line, which needs the 8 mA drive setting in U1601.
- **`~IRQ`, `~NMI` (3.3k):** high within half a cycle up to 232 pF in every
  condition. These are the values of the original board.
- **User port, `CNT`, `SP` (3.3k):** high within one cycle up to 433 pF,
  about 3 m of cable at 150 pF per metre.
- **I2C (4.7k):** the 300 ns rise time of the 400 kHz mode is only met up to
  75 pF. Four RP2354B, the clock synthesizer, the header J1306 and the traces
  across the board can come close to that or exceed it. 2.2k (R1306, R1312) moves the limit
  to 159 pF at 1.5 mA. At 100 kHz 4.7k is fine up to 249 pF.
- **Serial bus:** with three devices U1602 sinks 20 to 22 mA, inside its 24
  mA. With four it needs 25 to 27 mA and still reaches 0.4 V typical and
  0.77 V at worst; five no longer reach 0.8 V in the worst case. The edges
  take under 1 us, far below the tens of microseconds of the KERNAL's
  protocol.
- **Serial bus with the board off:** three or more switched-on devices with
  1k pull-ups put 3.75 V or more on the serial lines, above the 3.63 V the
  RP2350 allows without its supply. One device gives 2.5 V, two give 3.3 V.
- **Data bus:** U1401's 12 mA setting reaches 2.0 V and 0.8 V within 8 ns at
  100 pF. The CIA controllers' 4 mA setting takes 16 and 23 ns, most of the
  20 to 25 ns that the timing budget allows for the bus; 8 mA halves it.
- **Levels:** every pair has a positive worst-case margin except `PHI0` from
  the VIC-II into the 6510, which has 0 V on paper (2.4 V against 2.4 V, 0.4 V
  against 0.4 V), as on the original board. The smallest margins that this
  board adds are 0.30 V low from the RP2354B at its rated current and 0.2 V
  from the clock synthesizer into the 74AHCT buffers at 4 mA. The CMOS and
  NMOS inputs take microamps, so the real levels are close to the rails.

## To measure on the first board

1. `~VA14` at U306 pin 13 and at U1401: from 0.4 V to 2.0 V after a write that
   releases it. The capacitance is that time divided by 0.51 x 1.5k. It must
   be under 44 pF for every condition, or 64 pF for PAL 110 %.
2. `SCL` at J1306: 30 % to 70 % at most 300 ns.
3. `D0` at the 6510 while U1501 answers a read: 2.0 V and 0.8 V within 25 ns
   of the controller's enable.
4. `DATA` at J1601 with all the devices that will be used: at most 0.6 V low.
5. `DOT_CLOCK_IN` and `COLOR_CLK` at U504 (TP502, TP503): high above 2.0 V
   and low under 0.8 V, without crossing either twice on an edge.
