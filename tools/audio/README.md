# Audio output simulations

Simulations for the headphone and line output jack of #9. They compare
three ways of putting a 3.5 mm jack on the SID's audio output.

- **A, passive:** the jack hangs off `AUDIO_OUT` through resistors.
- **B, op-amp:** an NE5532 follower on `+9V`, with output capacitors.
- **C, headphone driver:** a TPA6138A2 DirectPath driver on `+3V3`, with
  no output capacitors. This is the proposal.

The simulations check three things: whether the new output changes the
level of the white RCA jack, the levels and frequency response at the new
jack, and the clicks in the headphones when the power goes on and off.

```sh
tools/audio/run.sh                       # all simulations, plots in tools/audio/out
NGSPICE=/path/to/ngspice tools/audio/run.sh
```

They need ngspice (`apt install ngspice`, tested with ngspice 42) and
Python 3 with numpy and matplotlib. `out/` is not committed.

| File | What it is |
| ---- | ---------- |
| `sid_stage.inc` | The existing output stage as drawn on the `SID and internal audio output` sheet: R1702, C1709, Q1701 (generic 2N3904 model), R1703, C1712 and C1714, plus R502 at the RCA jack. The SID is a voltage source through 200 Ohm. R1701 is left out, as it is not fitted with the 8580 (#352). The source gives 4.75 V DC at pin 27, which follows VDD, and 3 Vpp is its maximum. |
| `tpa.inc` | A behavioural TPA6138A2 channel. It is an inverting stage with gain -1 (Rin = Rfb = 22k) and an output limit of +3.1/-3.05 V. It plays only while Mute is above half of VDD and UVP is above 1.25 V; its own pop suppression is modelled as a 2 ms ramp. The output goes through 33 Ohm and 1 nF to the jack. |
| `load.cir` | The white RCA jack, loaded by a 10k amplifier, with each option attached. Headphones are plugged in for A. |
| `level.cir` | Levels and distortion at 1 and 3 Vpp from the SID, into 32 Ohm headphones and into a 10k line input; AC response. |
| `power.cir` | Power-up, power-down, and off-and-on-again with each option. The rails are behavioural: `+9V` drops out about 2 V below `12V_IN_SW`, and `+3V3` stays up. C is run with UVP on `+9V` and with UVP on `12V_IN_SW`, which is the proposal. |
| `plot.py` | Draws `out/load.png`, `out/power.png` and `out/response.png`. |

## Results

| Quantity | A, passive | B, NE5532 | C, TPA6138A2 |
| -------- | ---------- | --------- | ------------ |
| RCA output with the option attached (2.78 Vpp alone) | 1.22 Vpp, 29 % THD (with headphones plugged in) | 2.78 Vpp | 2.77 Vpp (-0.05 dB) |
| Headphones (32 Ohm), SID at 3 Vpp | 0.16 Vpp, clipped | 1.35 Vpp | 1.36 Vpp, 0.06 % THD |
| Line input (10k), SID at 3 Vpp | | 2.73 Vpp | 2.76 Vpp |
| Low-frequency limit (-3 dB) | | 11.5 Hz | 2.5 Hz |
| Click at power-up | 0.25 V | 1.44 V | below 0.1 mV |
| Click at power-down | 0.03 V | 0.46 V | 0.09 V (see below) |
| Click when switched on again 0.5 s after switching off | 0.25 V | 2.4 V | below 0.1 mV (shorter: see below) |

The power-down click of C depends on how close to its input `U902`
(CJ78M09) keeps regulating, because `+9V` and with it the SID's output level
start to fall before UVP mutes the driver:

| Dropout of U902 | 1.5 V | 1.7 V | 2.0 V | 2.5 V |
| --------------- | ----- | ----- | ----- | ----- |
| Click at power-down | 6 mV | 22 mV | 88 mV | 196 mV |

The table comes from `power.cir` with the 2 V in the line of `B9` changed
by hand.

An interruption shorter than about 0.2 s clicks with C too. The Mute
capacitor empties through its diode only when `+9V` is gone, so the driver
plays again at once while the SID's level is still moving. The circuit of #9
needs a change so that the capacitor is also emptied when UVP trips. These
come from `power.cir` with an earlier second switch-on in the line of `V12`:

| Power back after | `12V_IN_SW` fell to | Click, B | Click, C |
| ---------------- | ------------------- | -------- | -------- |
| 50 ms | 8 V | 0.46 V | 0.17 V |
| 100 ms | 4 V | 1.29 V | 0.67 V |
| 200 ms | 0 V | 2.4 V | 0.09 V, from the power-down |

Without Mute and UVP, C clicks with 1.5 V at power-up and 0.9 V at
power-down. With UVP on `+9V` (7.1 V) instead of `12V_IN_SW`, it clicks
with 0.39 V at power-down.

What the models do not cover: the SID's real output impedance and how its
DC level follows VDD, the TPA6138A2's internal ramps and the delay of its
UVP comparator, ESD, and noise from the rails. The SID's level comes from
secondary sources (about 4.75 V DC and up to 3 Vpp unloaded), not from a
measurement on this board.
