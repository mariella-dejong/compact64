# Power supply simulation

Simulations of the main board's power supply, for risks 4 (sequencing and
back-feeding) and 5 (buck converters) of #113. Nothing has been measured.

```sh
tools/power/netvals.py            # reads values.inc from the schematic (KiCad 10 CLI)
cd tools/power
NGSPICE=ngspice ./run.py          # power sequencing, all cases (about 10 minutes)
NGSPICE=ngspice ./run.py unplug   # one case
NGSPICE=ngspice ./sync.py         # sync clock at EN/SYNC of the buck converters
NGSPICE=ngspice ./ripple.py       # switching ripple on the rails
```

Python 3 with numpy, and ngspice (42 used). `JOBS` sets the number of parallel
runs (2), and `KEEP=1` keeps the waveforms in `out/`.

| File | Contents |
| ---- | -------- |
| `netvals.py` | Reads the values from the netlist into `values.inc`; stops if the circuit no longer matches the model |
| `parts.inc` | Behavioural models, written from data sheet figures |
| `rails.cir`, `run.py` | Input stage, both switches, both buck converters, the backup U1002, the linear regulators, and the events |
| `sync.cir`, `sync.py` | U1201, R1201, FB1201, C710 and C1005 into both EN/SYNC pins |
| `ripple.cir`, `ripple.py` | The converters' switching currents in the input and output capacitors |

## Models and limits

- **Buck converters:** averaged, without switching. Soft start 5 ms, current
  limit, undervoltage lockout, `PGOOD` and the high side body diode follow TI's
  LM61440-Q1 data sheet (SNVSBE4C). TI gives no compensation figures, so **the
  loop margin is not simulated**.
- **MOSFETs, diodes and linear regulators:** typical curves of the data sheets,
  with the threshold of the AO3401A from 0.5 to 1.3 V.
- **Capacitors:** 35 % to 110 % of their value, for DC bias and tolerance.
- **Loads:** +5V 0.05, 0.4 and 1.5 A, +3V3 0.05, 0.3 and 0.8 A, in five
  combinations.
- **Supervisor:** drives `POWER_ON` until its own supply falls below 2.7 V or
  1.5 V, or until its rail watch has seen `PGOOD` low for 1.5 ms. After that
  the rails stay off, because a reset takes far longer than a run.
- **Criterion:** the RP2350's limit for a 5 V tolerant pin (table 1680 of its
  data sheet): 3.63 V with its supply at 0 to 1.8 V, 4.2 V at 2.5 V and 5.5 V at
  3.3 V, with straight lines between them (that part is an assumption). It is
  compared with the +5V and CAN+5V rails themselves. A pin with a pull-up sees
  the rail; an NMOS output usually stays below it.

## Results: sequencing

A positive figure is a rail above the pin limit.

| Case | Runs | +5V against the limit | CAN+5V against the limit | Longest |
| ---- | ---: | ---: | ---: | ---: |
| Adapter plugged in, then `POWER_ON` | 16 | -0.56 V | -0.42 V | - |
| Case switch off | 15 | -0.43 V | -0.37 V | - |
| Adapter unplugged | 15 | -0.43 V | -0.37 V | - |
| Mains off, 2.2 mF in the adapter | 15 | -0.43 V | -0.39 V | - |
| `POWER_ON` low, +3V3 stays | 15 | -0.43 V | -0.37 V | - |
| `POWER_ON` off for 5, 20 and 60 ms, then on | 18 | -0.50 V | -0.42 V | - |
| Interruption of 0.5 ms or 30 ms | 20 | -0.43 V | -0.38 V | - |
| **Interruption of 1 to 10 ms** | 60 | -0.41 V | **+1.49 V** | 5.7 ms |
| **U1001 fails** | 10 | **+1.35 V** | **+1.37 V** | 12.4 ms |
| **12 V input shorted** | 15 | **+0.10 V** | **+0.99 V** | 0.25 ms |

- **Normal switching on and off is safe** in every corner, with at least
  0.37 V left. The same goes for starting into charged rails.
- **Order at power-up:** +3V3 6.3 to 6.8 ms after the adapter. After
  `POWER_ON`: CAN+5V 0.5 to 1.0 ms, +9V 0.6 to 1.1 ms, +5V 6.4 to 6.9 ms.
- **Inrush:** 3 to 6 A for about 0.2 ms through each switch. The worst single
  MOSFET, with unequal thresholds, takes 24 W for 0.2 ms, against roughly 75 W
  or more in the AO3401A's single pulse curve. After an interruption the
  recharge peak reaches 19 A in Q604/Q605 and 33 A in Q606/Q607 together; each
  MOSFET is rated for 27 A pulses.
- **After the adapter is unplugged** `PGOOD` falls within 0.6 to 3.3 ms and
  +3V3 passes 2.7 V within 0.7 to 7.7 ms. The supervisor gets 0.15 ms at full
  load to a few ms at light load between the two. That is too little to save
  anything. With mains loss, the adapter's capacitor adds 9 ms or more.
- **Interruption of 1 to 10 ms** (a loose plug; the case switch filters its own
  bounce with about 9 ms): +3V3 has collapsed, but C603 still holds the input
  switch on. When the input returns, U801 brings CAN+5V back at once, while
  U1001 needs its 5 ms soft start. The VIC-II is then powered for up to 5.7 ms
  while the RP2354Bs are not. +5V does not have the problem, because U701 has
  the same soft start.
- **U1001 fails:** U1002 can feed about 0.3 A. The rails then exceed the limit by
  0.05 to 0.26 V for about 11 ms until the switch is off. At 0.8 A +3V3
  collapses.
- **Shorted input:** both bucks discharge their outputs backwards into the short
  through their high side body diodes. CAN+5V has no such path and remains for
  0.1 to 0.25 ms.

**Possible change, simulated as `fixed-*`:** a 4.7k from the drain of Q603 to
`12V_MAIN`, and a 1N4148W from that drain (anode) to the gates of Q604 and Q605.
They empty C603 in about 0.3 ms instead of 5 ms. The exposure after a failure of
U1001 falls from 12.4 to 3.4 ms. After an interruption it falls to at most 1.7
ms if the supervisor releases `POWER_ON` at 2.7 V, but it stays at 5.6 ms if it
only does so at 1.5 V. A 2.93 V detector on +3V3 that also holds Q603 off
(`detector-*`) brings that down to about 1.3 ms, and to nothing from 3 ms of
interruption on. Neither removes the exposure completely.

## Results: sync clock

| At both EN/SYNC pins, PAL and NTSC | Simulated | LM61440 needs |
| ---- | ---: | ---: |
| Edge | 3.9 V (CAN+5V at 4.0 V) to 5.3 V | 2.4 V |
| Rise to 2.4 V | 3 to 20 ns | under 30 ns |
| High and low time | 1004 to 1242 ns | over 100 ns, under 4 us |
| Lowest voltage while the clock starts, runs and stops | 8.9 V | over 1.33 V to stay enabled |
| Highest voltage | 18.4 V | under 42 V |

The coupling therefore cannot switch a converter off. The clock is gated by
`PGOOD`, so it is off while they start. TI allows 200 to 2200 kHz; the converters
free-run at about 400 kHz without the clock.

## Results: ripple at 443 kHz

Peak to peak below 5 MHz, in mV. "Worst" is 12.6 V, 2 A on +5V, 1 A on +3V3 and
capacitors at 35 to 60 %.

| | 12V_MAIN | 12V_IN_SW | +5V | +3V3 | U801 in | U902 in | U501 in |
| ---- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Typical | 10 | 18 | 2.2 | 1.9 | 3.3 | 0.4 | 0.02 |
| Worst | 49 | 70 | 4.2 | 3.4 | 20 | 2.6 | 0.09 |
| Worst, C801 10 uF (#279) | 49 | 70 | 4.2 | 3.4 | 2.0 | 2.6 | 0.09 |

ST gives the L78M05 58 dB at 100 kHz. Taken down by 40 dB per decade, 32 dB
remain at 443 kHz, so CAN+5V gets at most 0.5 mV (0.05 mV with 10 uF for C801).
The CJ78M09 has no curve; even without any rejection +9V gets no more than 2.6
mV. Spikes above 5 MHz depend on the layout and are not included.

## Inductors and loop

- **Ripple current:** 0.44 A in L701 and 0.54 A in L1001. TI asks for at least
  10 % of 4 A, 0.4 A. L701 meets that with 10 % to spare, so not with an
  inductor 20 % above its value.
- **Saturation:** TI asks for a saturation current of at least the high side
  limit, 6 to 8.1 A. The FCH0650-150M (L701) has 5.5 A and the FCH0650-100M
  (L1001) 6.5 A. At the board's 2 A and 1 A the peaks are about 2.2 A and 1.3 A,
  so this only matters while an output is overloaded or shorted.
- **Loop:** the output capacitors match TI's examples for 400 kHz (3 or 4 times
  22 uF, 8.2 uH), but the inductors are larger and the rail has more
  capacitance behind it. That needs a load step on the first board.

## To measure on the first board

1. Unplug the adapter at light and at full load, and also interrupt it for
   about 3 ms: +5V, CAN+5V and +3V3 on one screen, against the limits above.
2. Input current and 12V_MAIN at `POWER_ON`: under 7 A, above 10 V.
3. EN/SYNC of U701 and U1001 with a low capacitance probe: 2.4 V within 30 ns;
   the SW nodes at 443.4 kHz (PAL).
4. A load step of 0.2 to 1.2 A on +5V and 0.1 to 0.6 A on +3V3: under 5 %
   deviation and no more than two rings.
5. Ripple at U801 pin 1, CAN+5V and +9V with a 20 MHz limit.
