# Power supply simulation

Simulations of the main board's power supply, for risks 4 (sequencing and
back-feeding) and 5 (buck converters) of #113. Nothing has been measured.

```sh
tools/power/netvals.py            # reads values.inc from the schematic (KiCad 10 CLI)
cd tools/power
NGSPICE=ngspice ./run.py          # power sequencing, all cases (about 30 minutes)
NGSPICE=ngspice ./run.py unplug   # one case
NGSPICE=ngspice ./sync.py         # sync clock at EN/SYNC of the buck converters
NGSPICE=ngspice ./ripple.py       # switching ripple on the rails
NGSPICE=ngspice ./run.py 'sv-12v-*'   # one group of cases, here an option of #333
NGSPICE=ngspice ./inrush.py now:dip now:sweep   # input stage after a dip (#366)
./loop.py                         # converter limits, and an estimate of the loop
```

Python 3 with numpy, and ngspice (42 used). `JOBS` sets the number of parallel
runs (2), and `KEEP=1` keeps the waveforms in `out/`.

| File | Contents |
| ---- | -------- |
| `netvals.py` | Reads the values from the netlist into `values.inc`; stops if the circuit no longer matches the model |
| `parts.inc` | Behavioural models, written from data sheet figures |
| `rails.cir`, `run.py` | Input stage, both switches, both buck converters, the backup U1002, the linear regulators, and the events |
| `inrush.py` | Current, energy and junction temperature of the input stage's MOSFETs when the input returns; uses `rails.cir` |
| `sync.cir`, `sync.py` | U1201, R1201, FB1201, C710 and C1005 into both EN/SYNC pins |
| `loop.py` | The converters against the data sheets' limits (calculated), and an estimate of the LM61440's loop |
| `ripple.cir`, `ripple.py` | The converters' switching currents in the input and output capacitors |

## Models and limits

- **Buck converters:** averaged, without switching. Soft start 5 ms, current
  limit, undervoltage lockout, `PGOOD` and the high side body diode follow TI's
  LM61440-Q1 data sheet (SNVSBE4C). TI gives no compensation figures, so **the
  loop margin is not simulated**.
- **MOSFETs, diodes and linear regulators:** typical curves of the data sheets,
  with the threshold of the AO3401A from 0.5 to 1.3 V.
- **Capacitors:** 35 % to 110 % of their value, for DC bias and tolerance. The
  cases of [the options of #333](#results-options-of-333-and-the-voltage-supervisor-of-332)
  use Samsung's own DC bias curves instead: at 12 V only 26 % of the 22 uF
  CL31A226KAHNNNE and 18 % of the 10 uF CL21A106KAYNNNE is left, so the ceramics
  on the 12 V nets are taken at 15 to 60 %. The older cases are too optimistic
  there.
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

## Results: options of #333 and the voltage supervisor of #332

The cases `now-*`, `sv-*`, `sv-fix-*` and `sv-12v-*` draw random corners (the
same ones for each option) over loads (+5V 0.05 to 2 A, +3V3 0.05 to 1 A,
CAN+5V 0.06 to 0.26 A), capacitors, MOSFET thresholds, C603, the converters' soft
start (3.5 to 7 ms), the adapter and the supervisor's tolerances. No option gets
any help from the firmware. Pulling RUN low does not drive `POWER_ON` low: the pin
only stops driving, and its pull-down (36k to 189k), R602 and R603 discharge the
gate of Q603. That path is in the model.

| Option | Parts |
| ------ | ----- |
| `now` | the schematic before #332 and #333 |
| `sv` | TLV803EA30 on +3V3 pulls RUN of U1301 low (#332) |
| `sv-fix` | also 4.7k from Q603's drain to 12V_MAIN and a 1N4148W to the gates of Q604 and Q605 (option 2 of #333) |
| `sv-12v` | the schematic now: as `sv-fix` with 3.3k, and a TLV803R behind 10k and 4.02k (10 nF) on 12V_MAIN, whose output pulls the gate of Q603 low |

Runs in which a 5 V rail exceeded the limit, and the worst CAN+5V. "Extremes" are
interruptions of 0.5 to 3 ms with two thirds of the values at an end of their
range:

| Case | Runs | `now` | `sv` | `sv-fix` | `sv-12v` |
| ---- | ---: | ---: | ---: | ---: | ---: |
| Interruption of 0.5 to 20 ms | 120 | 71: 7.8 ms, +1.67 V | 69: 7.7 ms, +1.69 V | 18: 1.6 ms, +1.40 V | **0**: -0.22 V |
| Interruption, extremes | 200 | 119: 8.2 ms, +1.73 V | 138: 8.1 ms, +1.61 V | 64: 2.0 ms, +1.49 V | 12: 0.52 ms, +1.36 V |
| U1001 fails | 40 | 40: whole run, +1.37 V | 39: 12.8 ms, +1.37 V | 39: 1.6 ms, +1.37 V | 39: 1.3 ms, +1.37 V |
| 12 V input shorted | 40 | 39: 0.51 ms, +1.37 V | 40: 0.50 ms | 40: 0.50 ms | 40: 0.50 ms |
| Case switch off, adapter unplugged, `POWER_ON` low, plug-in and `POWER_ON` | 160 | 0: -0.27 V | 0: -0.25 V | 0: -0.22 V | 0: -0.22 V |

+5V exceeds the limit too: after an interruption for up to 2.7 ms (extremes: 7.4 ms
with `sv`, 1.2 ms with `sv-fix`, never with `sv-12v`), and after a failure of U1001
for 14 ms (`sv`), 2.6 ms (`sv-fix`) and 2.3 ms (`sv-12v`).

- **The supervisor alone changes little** after an interruption, because C603 still
  holds the switch on for milliseconds. It does help when U1001 fails: without it,
  U1002 can keep +3V3 near 2 V and the rails on until the firmware reacts.
- **`sv-fix` is better but not good enough:** +3V3 falls only when 12V_MAIN is
  already below about 4 V. If the input returns in the 0.5 ms after that, CAN+5V
  comes up without +3V3.
- **`sv-12v` removes the exposure except in stacked extremes.** All 12 of those have
  +5V loaded with 1.6 to 2 A, most of them also 10 uF for C801 (#279) and a CAN+5V
  load of 60 mA. Another 240 extreme corners, not kept in `run.py`, gave 9 exposures of
  at most 1.3 ms. The second detector acts at 8.9 to 9.73 V on 12V_MAIN, before +3V3
  starts to fall, and then holds the switch off for at least 120 ms, longer than any
  soft start. 12V_MAIN stays above 10.7 V while the rails switch on, so it does not
  trip there.
- **C801 is 10 uF on the board now (#279).** The table varies it from 1 to 10 uF.
  Fixed at 10 uF, `sv-12v` exceeds the limit in 18 instead of 12 of the 200 extreme
  runs, by at most the same +1.36 V and 0.52 ms, and still in none of the 120 others.
- **Weak points of the model:** both detectors are latches with a delay; what a
  TLV803E does while its own supply collapses and returns is not modelled. The
  converters are averaged, and the MOSFETs are typical curves with a varied threshold.
- **The switch-on does not change:** CAN+5V 0.86 ms after `POWER_ON` at most, the
  inrush stays under 5 A, and the worst single MOSFET takes 17 W and 2.9 mJ.
  After an interruption Q604 and Q605 take up to 35 W for well under 0.1 ms; the
  AO3401A's single pulse curve allows roughly 100 W for 0.1 ms. The current when
  the input returns falls from 21 to 14 A (Q604 and Q605 together).
- **Cost:** 3.8 mA while the rails are on (48 mW in the 3.3k, so 0603), and 0.8 mA
  in the divider. An interruption that takes 12V_MAIN below 9 V now always
  switches the rails off, and the firmware restarts them.
- **The detector and its divider:** a TLV803R (TLV803RDBZR, 2.58 to 2.70 V) with 10k
  and 4.02k, 1 %. At the 21.5 V to which D602 lets a transient rise, it sees 6.2 V:
  above the recommended 6 V, but below the absolute maximum of 6.5 V. A TLV803EA30
  with 10k and 5.1k, simulated first with the same results, would see 7.3 V.
- **What stays:** a failure of U1001 and a short on the 12 V input. Both are single
  faults, and no option changes the short.
- **"Over the limit"** uses the criterion above. With the plain rule "over 3.63 V
  while +3V3 is below 2.97 V", `sv-12v` still shows +5V for up to 0.25 ms at up to
  4.4 V, while +3V3 falls through 2.97 to 2.5 V. The data sheet allows 4.2 V at
  2.5 V.

**The voltage supervisor of #332.** 2.93 V is too low for an RP2354: its data sheet
asks for at least 2.97 V on QSPI_IOVDD (the flash die alone, a W25Q16JV, needs
2.7 V), and a 2.93 V part may act as late as 2.87 V. The TLV803EA30DBZR has 3.08 V:

| | V |
| - | -: |
| Lowest +3V3 at DC (reference -1 %, R1004 and R1005 1 %) | 3.24 |
| After a load step of 0.5 A (`loop.py`, an estimate) | 3.20 |
| Highest release threshold (3.08 V +2 %, hysteresis 1.5 %) | 3.19 |
| Highest reset threshold (+2 %) | 3.14 |
| Lowest reset threshold (-2 %) | 3.02 |
| Lowest QSPI_IOVDD of the RP2354 | 2.97 |

## Results: current when the input returns (#366)

When the input returns after a dip, C604 still holds the power switch Q606 and Q607
on, so nothing limits the current except the resistance and the inductance of the
adapter, its cable and the board. `inrush.py` compares that pulse with the AO3401A's
data sheet (AOS, rev 3.1).

**Result: no change of the circuit is needed.** The MOSFETs are far from their
thermal limit, and the pulse current stays within its rating for every interrupted
plug that was simulated. At the stacked extremes it just reaches the rating.

Worst values over 150 random corners per case, with the circuit of #364. The junction
starts at 60 °C (50 °C in the case and 10 K from the load):

| MOSFET | Limit | Plug out 0.2 to 20 ms | Same, extremes | Plug bounces 10 times, extremes | Jack shorted meanwhile, extremes (149) |
| ------ | ----: | ----: | ----: | ----: | ----: |
| Q601, Q602 | 27 A, 150 °C | 16.0 A, 62 °C | 25.8 A, 65 °C | 21.8 A, 64 °C | **32.6 A**, 69 °C |
| Q606, Q607 | 27 A, 150 °C | 18.9 A, 78 °C | 26.8 A, 80 °C | 22.0 A, 64 °C | **33.4 A**, 98 °C |
| Q604, Q605 | 27 A, 150 °C | 9.2 A, 65 °C | 11.3 A, 76 °C | 12.4 A, 67 °C | 8.7 A, 77 °C |
| F601 | 40 A | 25.3 A | 40.6 A | 34.1 A | **50.9 A** |

- **Shape of the pulse:** the highest peaks last about 10 us at half their height, with
  0.7 to 2 V across the MOSFET: it is fully on. After dips of about 7 to 20 ms the gate is
  only at 1.4 to 1.7 V, and the MOSFET works in its linear region. It then takes up to
  141 W for some microseconds, or about 25 W for longer, 2.2 mJ at most.
- **Safe operating area:** the data sheet allows 27 A up to about 16 V for 10 us and up to
  about 4 V for 0.1 ms. Its lines for 0.1 and 1 ms follow constant power, so the
  temperature rise, calculated from its single pulse curve (figure 11), covers
  the linear region too.
- **Uneven sharing** is included: thresholds of 0.5 to 1.65 V and 32 to 65 mOhm. With the
  gate near the threshold, one of the two can take all of the current, but that current
  is then smaller. At the highest peaks one takes up to about 80 %.
- **Jack shorted:** a bound, not an expected event. It empties 12V_MAIN within
  microseconds and assumes an adapter capacitor that stays charged. In 8 of 149
  runs a MOSFET exceeds 27 A, for at most 12 us; it stays below 100 °C.
- **F601:** at most 0.064 A2s, against a trip time of up to 2.5 s at 8 A (160 A2s). It does
  not trip. Its 40 A is the largest fault current at 24 V.

**What decides the current:** the inductance and the resistance of the path from the
adapter's capacitor to the board. One value at a time, for a 2.5 ms dip from a middle
corner (22 A for Q606 and Q607 together):

| Value | Range | Together |
| ----- | ----- | -------: |
| Cable inductance | 0.3, 0.5, 2 uH | 31, 27, 18 A |
| Cable with plug and jack | 15, 40, 150, 250 mOhm | 26, 25, 20, 17 A |
| F601 | 15 to 90 mOhm | 23 to 20 A |
| Resistance of C602 | 0.03, 0.3, 2 Ohm | 30, 24, 22 A |
| 12 V ceramics | 50 to 110 % | 18 to 23 A |
| Adapter's capacitor, its resistance | 0.47 to 2.2 mF, 5 to 50 mOhm | 22 to 23 A |
| On-resistance of the MOSFETs | 32 to 65 mOhm | 23 to 22 A |
| Stiff source: 0.3 uH, 15 mOhm cable, 5 mOhm capacitor, 15 mOhm F601 | | 43 A |

- **Realistic range:** 15 to 25 A together. A Mean Well GST36E has 1 m of 16 AWG cable: 26
  mOhm for both conductors by the wire table, plus plug and jack, and roughly 0.7 uH.
  Common adapters have 1.5 m of thinner cable, so less current.
- **The 35 A (`now`) and 26 A (`sv-12v`)** of the sections above come from 1 uH and 110
  mOhm in the cable, capacitor and F601, and from ceramics with a fixed value. Here the
  ceramics follow their voltage: full value at 0 V, 21 % at 12 V.
- **Stiff source:** a bench supply or a battery on short thick leads gives 21 to 22 A for
  each MOSFET, and 30 A for one of them if the two are as unequal as possible. That
  exceeds the 27 A, at under 70 °C.
- **C602 must stay an electrolytic capacitor of about 1 Ohm.** A polymer part would raise
  the current by a third.
- **The adapter's own current limit** plays no role, because the pulse comes from its
  output capacitor. If the mains fails instead of the plug, that capacitor is empty too,
  and the adapter's limit then applies.
- **Limits:** nothing was measured. The cable's values are estimates, 12V_PROT and
  12V_MAIN have no trace inductance, and the thermal curve is for the data sheet's board
  (for pulses this short the board hardly matters). A step of 0.5 us instead of
  5 us changes the peaks by 2 %. One run with the shorted jack does not converge
  and is left out.
- **Before #364** (`before:*`, 149 of 150 runs each) a MOSFET carried up to 19.3 A and 99 °C,
  and 29.8 A at the extremes.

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
| Worst, 12 V ceramics at 18 % | 108 | 129 | 4.2 | 3.4 | 37 | 9.0 | 0.16 |
| Worst, C801 10 uF (the board since #279) | 49 | 70 | 4.2 | 3.4 | 2.0 | 2.6 | 0.09 |

ST gives the L78M05 58 dB at 100 kHz. Taken down by 40 dB per decade, 32 dB
remain at 443 kHz, so CAN+5V gets at most 0.5 mV with 1 uF for C801, and 0.05 mV with the 10 uF of the board.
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
- **Subharmonic oscillation:** TI's equation 10 asks for at least 5.6 uH (+5V) and
  3.7 uH (+3V3) at 443 kHz. With -20 % the board has 12 and 8 uH.
- **On-time and off-time:** at least 594 ns and 1230 ns, against limits of 70 and
  85 ns.
- **Output capacitors, compared with TI's table 10-3:** the rated values match its
  minimum for 400 kHz (3 or 4 times 22 uF). TI assumes 16 V X7R parts. By
  Samsung's curves, 62 % (+5V, 41 uF) and 80 % (+3V3, 70 uF) of the X5R parts
  is left. The other ceramics on the rails add about 18 and 23 uF.
- **Loop, only an estimate:** TI gives neither the compensation nor a Bode plot.
  `loop.py` fits a generic peak current mode loop to TI's one load step at
  400 kHz (figure 10-31) and moves it to this board. Over the capacitors, loads,
  inductors +-20 % and a gain of -30 to +40 %, the phase margin comes out at 37 to
  80 degrees on +5V and 27 to 61 degrees on +3V3. No corner oscillates, but +3V3
  can ring at the low end. 22 pF for C1008 instead of 10 pF adds 3 to 8 degrees in
  the model; decide that after the load step on the first board. 470 uF
  outside on a rail does no harm.
- **U1101 (TPS562208):** L1101 is within TI's table (3.3 to 4.7 uH). C1104 and
  C1105 have 23 uF left at 6.1 V, and 18 uF with tolerance and temperature. TI's
  table says 20 to 68 uF without saying whether that is the rated value.

## To measure on the first board

1. Unplug the adapter at light and at full load, and also interrupt it for
   about 3 ms: +5V, CAN+5V and +3V3 on one screen, against the limits above.
2. Input current and 12V_MAIN at `POWER_ON`: under 7 A, above 10 V. Input current when the
   plug returns after about 1 to 5 ms (#366): 15 to 25 A for some 10 us is expected.
   Above 40 A, look at the adapter and its cable first.
3. EN/SYNC of U701 and U1001 with a low capacitance probe: 2.4 V within 30 ns;
   the SW nodes at 443.4 kHz (PAL).
4. A load step of 0.2 to 1.2 A on +5V and 0.1 to 0.6 A on +3V3: under 5 %
   deviation and no more than two rings.
   Above two rings on +3V3: C1008 to 22 pF.
5. Ripple at U801 pin 1, CAN+5V and +9V with a 20 MHz limit.
6. RUN of U1301 and +3V3 with the adapter pulled while the rails are off: RUN low
   between 3.02 and 3.14 V.
7. With the second detector fitted: the gate of Q603 low when 12V_MAIN falls below
   8.9 to 9.73 V, and no trip at `POWER_ON`.
