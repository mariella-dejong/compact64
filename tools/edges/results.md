<!-- Written by tools/edges/edges.py; do not edit by hand. -->

# Edges and levels, worst case

## Rise of a released line

Time from release to 2.0 V in ns (3.3 V nets: 30 % to 70 %, as the I2C specification counts it), with the supply 5 % low and the resistor 1 % high.

| Net | 40 pF | 70 pF | 100 pF | 150 pF | 200 pF |
| --- | ---: | ---: | ---: | ---: | ---: |
| ~VA14 (R1629, 1.5k) | 33 | 58 | 83 | 124 | 166 |
| ~VA15 (R1630, 1.5k) | 33 | 58 | 83 | 124 | 166 |
| ~IRQ (R1533, 3.3k) | 73 | 128 | 182 | 273 | 364 |
| ~NMI (R1627, 3.3k) | 73 | 128 | 182 | 273 | 364 |
| PB0 (user port) (R1615, 3.3k) | 73 | 128 | 182 | 273 | 364 |
| CNT, SP (R1532, 3.3k) | 73 | 128 | 182 | 273 | 364 |
| CASS_RD, SRQ (R1534, 3.3k) | 73 | 128 | 182 | 273 | 364 |
| joystick lines (R1511, 10k) | 221 | 386 | 552 | 828 | 1104 |
| ~RESET (R201, 1k) | 22 | 39 | 55 | 83 | 110 |
| I2C SDA (R1306, 4.7k) | 161 | 282 | 402 | 603 | 804 |
| I2C SCL (R1312, 4.7k) | 161 | 282 | 402 | 603 | 804 |
| EEPROM SDA (R1407, 4.7k) | 161 | 282 | 402 | 603 | 804 |
| EEPROM SCL (R1408, 4.7k) | 161 | 282 | 402 | 603 | 804 |
| serial DATA (R1607, 1k) | 22 | 39 | 55 | 83 | 110 |
| serial ATN (R1608, 1k) | 22 | 39 | 55 | 83 | 110 |
| serial CLK (R1609, 1k) | 22 | 39 | 55 | 83 | 110 |

## Fall to 0.8 V, ns

RP2350 output at its worst VOL (0.5 V at the rated current), supply 5 % high.

| Pull-up, drive | 40 pF | 70 pF | 100 pF | 150 pF | 200 pF |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1.5k, 4 mA | 12 | 20 | 29 | 43 | 58 |
| 1.5k, 8 mA | 5 | 9 | 13 | 19 | 26 |
| 3.3k, 4 mA | 10 | 18 | 26 | 38 | 51 |
| 1k, 8 mA | 5 | 10 | 14 | 20 | 27 |

## ~VA14, ~VA15 against bus-timing.md

|  | PAL 100 % | PAL 110 % | NTSC 100 % | NTSC 110 % |
| --- | ---: | ---: | ---: | ---: |
| `bank-u1401`: time for the rise | 81.1 ns | 53.2 ns | 63.0 ns | 36.8 ns |
| `bank-u1401`: largest C with 1.5k | 98 pF | 64 pF | 76 pF | 44 pF |
| `bank-u1401`: largest C with 1k | 147 pF | 96 pF | 114 pF | 67 pF |
| `bank-u301`: time for the rise | 100.4 ns | 83.5 ns | 93.6 ns | 77.2 ns |
| `bank-u301`: largest C with 1.5k | 121 pF | 101 pF | 113 pF | 93 pF |
| `bank-u301`: largest C with 1k | 182 pF | 151 pF | 170 pF | 140 pF |

## Largest capacitance of the other lines

|  | PAL 100 % | PAL 110 % | NTSC 100 % | NTSC 110 % |
| --- | ---: | ---: | ---: | ---: |
| ~IRQ, ~NMI high within one half cycle | 265 pF | 241 pF | 255 pF | 232 pF |
| User port, CNT, SP high within one cycle, less 100 ns for the controller | 502 pF | 452 pF | 482 pF | 433 pF |
| I2C at 400 kHz (300 ns), 4.7k | 75 pF | 75 pF | 75 pF | 75 pF |
| I2C at 400 kHz (300 ns), 2.2k | 159 pF | 159 pF | 159 pF | 159 pF |
| I2C at 100 kHz (1000 ns), 4.7k | 249 pF | 249 pF | 249 pF | 249 pF |

## Data bus driven by an RP2354B

3.3 V push-pull output at its worst resistance into the bus: time to 2.0 V and to 0.8 V, ns.

| Drive setting | 40 pF | 70 pF | 100 pF | 150 pF | 200 pF |
| --- | ---: | ---: | ---: | ---: | ---: |
| 2 mA | 13 / 18 | 22 / 32 | 32 / 46 | 48 / 69 | 63 / 92 |
| 4 mA | 6 / 9 | 11 / 16 | 16 / 23 | 24 / 34 | 32 / 46 |
| 8 mA | 3 / 5 | 6 / 8 | 8 / 11 | 12 / 17 | 16 / 23 |
| 12 mA | 2 / 3 | 4 / 5 | 5 / 8 | 8 / 11 | 11 / 15 |

## Serial bus

U1602 pulls a line low and releases it; ngspice, a daisy chain with a 1k pull-up in every device.

| Devices | Sink current | Low at U1602 | Low at the far end | Fall to 0.8 V | Rise to 2.0 V | Lowest at U1602 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 x 1 m, typical | 10 mA | 0.16 V | 0.16 V | 0.01 us | 0.04 us | 0.04 V |
| 2 x 1 m, typical | 15 mA | 0.24 V | 0.24 V | 0.02 us | 0.05 us | 0.09 V |
| 3 x 2 m, typical | 20 mA | 0.32 V | 0.32 V | 0.04 us | 0.12 us | 0.16 V |
| 4 x 2 m, typical | 25 mA | 0.39 V | 0.39 V | 0.06 us | 0.09 us | 0.22 V |
| 5 x 2 m, typical | 30 mA | 0.46 V | 0.46 V | 0.35 us | 0.07 us | 0.28 V |
| 1 x 1 m, worst | 11 mA | 0.33 V | 0.33 V | 0.02 us | 0.05 us | -0.02 V |
| 2 x 1 m, worst | 16 mA | 0.49 V | 0.49 V | 0.03 us | 0.07 us | 0.13 V |
| 3 x 2 m, worst | 22 mA | 0.63 V | 0.63 V | 0.34 us | 0.12 us | 0.23 V |
| 4 x 2 m, worst | 27 mA | 0.77 V | 0.77 V | 0.81 us | 0.09 us | 0.29 V |
| 5 x 2 m, worst | 33 mA | 0.90 V | 0.90 V | not reached | 0.11 us | 0.40 V |

A board that is off, with `n` devices switched on (all pull-ups 1k, +5V held at 0 V): 1: 2.50 V, 2: 3.33 V, 3: 3.75 V, 4: 4.00 V, 5: 4.17 V. The RP2350 allows 3.63 V without its supply.

## Levels

| Driver | Receiver | High | Margin | Low | Margin  |
| --- | ---: | ---: | ---: | ---: | ---: |
| U1401, U1501, U1601 D0 to D7 (rated current) | 6510, 8565, SID data | 2.62 V | 0.62 V | 0.50 V | 0.30 V |
| U305, U505, U506, U508 (74LVC, 100 uA) | 6510, 8565, SID, cartridge | 2.93 V | 0.93 V | 0.20 V | 0.60 V |
| U305, U505, U506, U508 (74LVC, 12 mA) | 6510, 8565, SID, cartridge | 2.20 V | 0.20 V | 0.40 V | 0.40 V |
| U1202, U1203 (AHCT, 8 mA) | 8565 colour and dot clock | 3.80 V | 1.80 V | 0.44 V | 0.36 V |
| Y1202 (3.3 V, 4 mA) | U1201 to U1203 (AHCT) | 2.53 V | 0.53 V | 0.60 V | 0.20 V |
| 6510 A0 to A15, D, R/~W | RP2354B, 74LVC | 2.40 V | 0.40 V | 0.50 V | 0.30 V |
| 8565 VA, D, ~RAS, ~CAS, AEC, BA (6567 figures) | RP2354B, 74LVC | 2.40 V | 0.40 V | 0.40 V | 0.40 V |
| 8565 PHI0 (6567 figures) | 6510 clock input | 2.40 V | 0.00 V | 0.40 V | 0.00 V |
| SID D0 to D7 (6581 figures) | 6510 data | 2.40 V | 0.40 V | 0.40 V | 0.40 V |
