# Bench instrument

A frequency counter, a logic sampler and a slow ADC recorder on a WeAct
Studio RP2350B core board (#254). It is for the bring-up of the main board
(#158), where the only scope is a 30 MHz analog one without storage. That
scope shows only repeating waveforms, with a rise time of about 12 ns. It
cannot measure the exact clock frequencies, delays of a few nanoseconds, or
single events such as a power-up ramp.

The host side is [`tools/instrument/instrument.py`](../../../tools/instrument/instrument.py)
(pyserial). Host tests of both are in
[`tools/instrument/test`](../../../tools/instrument/test).

```sh
BOARD=weact firmware/build.sh instrument /dev/ttyACM0   # build and flash, 300 MHz
```

It runs at 300 MHz and 1.20 V (`c64bus_clock.h`), for 300 MS/s in the
sampler. Core 1 makes the measurements from RAM with interrupts off: the
three measurement functions are kept out of line in RAM, and their loops call
nothing in flash. Core 0 handles USB.

## Pins

| GPIO | Use |
| ---- | --- |
| 1, 3, 5, 7 | Counter inputs 0 to 3: PWM slices 0 to 3, channel B, rising edges |
| 26 to 41 | Sampler inputs 0 to 15 |
| 40 to 47 | ADC channels 0 to 7 (the recorder) |
| 24 | Sync output: high while the sampler captures, a scope trigger |
| 8 | Test output: a square wave for checking the counter and the sampler |
| 25 | The board's LED: blinks once a second when idle, faster while measuring |

Sampler inputs 14 and 15 are the same pins as ADC channels 0 and 1. Use
ADC 5, 6 and 7 (the default) to keep all sampler inputs free.

## Wiring

- **Power first:** power the instrument from USB before you connect it to a
  board under test. Its digital GPIOs tolerate 5 V signals only while it is
  powered. GPIO40 to GPIO47 (ADC, and sampler inputs 14 and 15) never
  tolerate more than 3.3 V.
- **Series resistors:** put a 1k resistor in series with every input that
  goes to a 5 V signal of the C64 side. It limits the current if the
  instrument loses power, and it hardly slows the edges into the
  instrument's few pF. Connect GND first, close to the signals measured.
- **ADC dividers:** the ADC reads 0 to 3.3 V. For a rail, use a divider, for
  example 10k over 10k for `+5V` (scale 2) or 30k over 10k for `+12V`
  (scale 4). Give the scale to the host script with `--scale`. The source
  resistance should stay at about 10k or less: the ADC's sample capacitor
  needs a low source impedance at 500 kS/s.
- **No pulls:** the inputs have no pull-ups or pull-downs (RP2350 erratum
  E9). An open input reads at random.

## Accuracy

- **Counter:** counts within a gate of 1 to 60000 ms, timed by the board's
  1 MHz timer from its 12 MHz crystal. A count is exact to plus or minus one
  edge. The frequency carries the crystal's error, typically some 10 to
  30 ppm. Two inputs counted in the same gate give a ratio that does not
  depend on the crystal. That is the check for the exact clock ratios, for
  example PHI0 = colour clock / 18 on PAL. The 16-bit counters are read
  often enough for inputs up to well above the 17.7 MHz colour clock; check
  high frequencies against the test output. The gate stops on the first
  look at the timer after it ends, up to about 0.3 µs late. That is about
  0.3 ppm of a 1 s gate, 3 ppm at 100 ms and 300 ppm at 1 ms, so use gates
  of 100 ms or more for results in ppm.
- **Sampler:** one sample every `div` system clocks, so 3.33 ns at
  `div=1`. 16 inputs give up to 163840 samples (546 µs at 300 MS/s), 8 inputs
  up to 327680. The inputs pass the RP2350's two-flip-flop synchronizer, so
  every input has the same fixed delay of about two clocks. A single capture
  places an edge within one sample step. The `delay` command repeats a
  capture many times. The sample clock is not locked to the board under
  test, so the edges fall at random phases of it, and the mean resolves the
  delay to a fraction of a step. Its standard error is printed. This holds
  at `div=1` only: the capture starts on the first system clock after the
  trigger, so at a larger `div` the phase moves the samples by at most one
  clock, not by a whole step, and the mean can be off by up to a step. The
  host script warns then. The trigger starts the capture two to three clocks
  after the edge, so a delay is always measured between two edges inside
  the capture, never from the trigger.
- **Delay range:** between two inputs, `delay` takes the `to` edge nearest
  the `from` edge, before or after it, so a delay can be zero or negative.
  By default it looks within half the `from` input's period, measured in
  the same capture; `--window-ns` narrows that, for signals where a nearer
  edge of another cycle could be taken. On one input (`--from 0:rise --to
  0:fall`), it is the next edge after the `from` edge: a pulse width or a
  period.
- **Recorder:** 12-bit conversions, at up to 500 kS/s for all channels
  together, in round robin. The channels of one frame are converted one
  after the other, 2 µs apart at full speed. The reference is the board's
  3.3 V rail, about 1 % accurate. Check it with the multimeter and give it
  with `--vref`.

## Commands

The firmware takes one command per line over USB serial, with `key=value`
arguments. The host script builds these lines. Every answer ends with an
`end` line, except `info` and `test`, which answer with one line. An `error`
line reports a wrong argument. The firmware waits up to 20 s for a host that
reads slowly; the host script stops with an error if a line of a capture or a
recording is missing or damaged.

| Command | Arguments (default) | Answer |
| ------- | ------------------- | ------ |
| `info` | | Firmware, clock, pins, buffer size; `counter_oe=off` when the counter inputs' output enable is forced off, read back from the pins (`PWM` means that a slice could drive one) |
| `count` | `gate_ms` (1000), `mask` (0xf: inputs) | `count gate_us=… c0=… hz0=… …`, a `ratio cA/cB=…` line for each pair, `end` |
| `test` | frequency in Hz, or `off` (at 300 MHz: 18 Hz to 150 MHz) | `test hz=… div=… wrap=…`: a square wave on GPIO8 |
| `cap` | `width` 8 or 16 (16), `div` (1), `samples` (the buffer), `trig` `none` `rise` `fall` `high` `low` `pattern` (none), `ch` trigger input (0), `pmask` and `pvalue` for `pattern`, `mask` inputs to report (0xffff), `max` lines (100000), `timeout_ms` (1000) | `cap width=… rate_hz=… samples=… timeout=… stall=… first=…`, a `t <sample> <value>` line per change, `end transitions=… truncated=…` |
| `rec` | `ch` up to three ADC channels, ascending (5,6,7), `rate` conversions per second (500000), `frames` (the buffer), `pre` frames before the trigger (a tenth), `trig` `none` `rise` `fall` `gpio_rise` `gpio_fall` (none), `tchan` index in `ch` (0) and `level` 0 to 4095 (2048) for `rise` and `fall`, `dch` sampler input for the `gpio_` triggers (0), `every` (1), `timeout_ms` (10000) | `rec ch=… rate_hz=… frame_hz=… frames=… triggered=… timeout=… overflow=… errors=…`, an `a <frame> <codes>` line per frame (frame 0 is the trigger), `end` |

`stall=1` means that the DMA did not keep up during the capture and samples
are missing. Use a larger `div` or 8 inputs. The state machine runs on for a
few clocks after the last sample until it is stopped; a stall then loses
nothing and is not reported. `timeout_ms` is the wait for the trigger; the
firmware adds the capture's own time (samples × `div` system clocks), and
the host script waits that long plus 30 s for the output. A `rec` with
`timeout=1` found no trigger in that time and gives the last frames before it;
once triggered, it always records all its frames. A `pattern` trigger is checked by core 1 in a
loop, so it starts the capture some 20 to 50 ns after the pattern appears.
The edge and level triggers start it in the PIO, within three clocks. The
sync output (GPIO24) goes high with the first sample, as a scope trigger.

The recorder's trigger compares every frame with the frame before, also in
the part before the trigger (`pre`), and fires from frame `pre` on. An edge
in the part before the trigger is not taken as the trigger. A `gpio_rise` or
`gpio_fall` trigger turns its pin's digital input on, also on GPIO40 and
GPIO41 after a recording on ADC 0 or 1.

## Self-test

Wire GPIO8 (test output) through 1k to GPIO1 (counter 0) and to GPIO26
(sampler input 0), then:

```sh
tools/instrument/instrument.py test --port /dev/ttyACM0 1000000
tools/instrument/instrument.py count --port /dev/ttyACM0 --mask 1 --expect 0=1000000
tools/instrument/instrument.py cap --port /dev/ttyACM0 --trig rise --ch 0 --samples 2000 --table 6
```

The counter should give 1000000 Hz within the crystal's tolerance. The
sampler should show edges 150 samples apart at 300 MS/s.

## Uses in the bring-up plan

These are examples from #158. The host script's help has more.

- **Clocks (stage 3):** count `PHI0`, the colour clock and the dot clock in
  one gate, and check the ratios (`count --ratio 0/1=1:18`).
- **Timing (stages 7 and 8):** measure `~CAS` to `~CASRAM`, `~CIA1` to
  `PHI2`, or the data release after a select, with `delay --from 0:fall --to
  1:fall --repeat 200`. These are the "What to measure" items of the timing
  budget of #241 (PR #246).
- **Power-up (stages 1 and 2):** record three rails through dividers with
  `rec`, triggered when the first rises through a level. `--levels 10,90`
  prints the 10 % and 90 % times of each rail, for the order and ramp times
  of the regulator review (#237).
