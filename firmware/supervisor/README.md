# Supervisor firmware

Firmware of the supervisor U1301 (RP2354B, #46). It keeps every rail
except `+3V3` off until the start-up checks have passed, switches the
system on in a fixed order, and releases `~RESET` last (#48). It makes the
power-on reset and the soft reset (#88), shows the state on the LED module
(#55) and blinks the heartbeat LED (#132). If a rail fails, it switches
everything off (#111).

| File | Contents |
| ---- | -------- |
| `supervisor.ino` | Set-up, main loop, USB serial commands |
| `startup.c`, `startup.h` | The start-up state machine, in plain C |
| `sv_hw.h` | The hardware interface of the state machine |
| `hw.cpp`, `hw.h` | That interface on the board, and the hooks for the pieces that come later |
| `pins.h` | The pins used, from the pin table in the main board README |
| `u301.c`, `u301.h` | Loading U301 with Compact64Ice40, in plain C (#86, #257) |
| `edge_count.pio` | PIO edge counter for `PHI0` and `PHI2` (#50) |

Build it with `firmware/build.sh supervisor` (150 MHz; see
[../README.md](../README.md)). The build embeds `u301.bin`, so it needs
`U301_BIN` or the OSS CAD Suite (Loading U301 in that README). The state machine has no Pico SDK calls, so
it also runs on the host against a model of the board:
`make -C tools/supervisor/test` (`V=1` prints the event log). The same
make runs `u301_test`: `u301.c` and the real loader against a model of
U301's configuration port, on their own and inside the start-up (a
rejected image, retries, `CDONE` stuck high, code 31 with nothing switched
on). `U301_BIN=<u301.bin>` loads a real file instead of a made-up one. The
pipeline runs those tests, with the `u301.bin` it embeds, before it builds
the firmware.

Nothing of this has run on a board yet.

## Start-up sequence

| State | What happens | Leaves when | Fault |
| ----- | ------------ | ----------- | ----- |
| `boot` | Safe state: GPIO0 high (Q1301 holds `~RESET` low), `POWER_ON`, `PLA_ENABLE`, `PLA_RESET` and the three `RUN` lines low, LEDs off. The clock synthesizer's outputs are disabled, in case the supervisor was reset while they ran. GPIO11 and GPIO12 go low first of all (erratum E9) | at once | |
| `rails-down` | Waits until `PGOOD`, `CAN5V_PROBE` and `9V_PROBE` all read low, and then 100 ms more. After a reset of the supervisor or a short dip, the rails may still be up (#111) | rails off for 100 ms | 11 if they are not off after 1 s |
| `clock` | Programs the clock synthesizer for the standard (PAL by default) with its outputs disabled, waits for the PLL to lock and reads the registers back (Compact64Clock, #156). Two attempts | programmed | 21 |
| `u301` | Loads the embedded `u301.bin` into U301 over SPI1 (Compact64Ice40, #86): up to three attempts of about 15 ms, each from the reset, then `CDONE` must read high. This comes before the controllers run, so that they never see U301's unconfigured outputs. After a failure `PLA_RESET` stays low, so U301 stays unconfigured | loaded | 31 |
| `power-up` | `POWER_ON` high. Waits until `PGOOD`, `CAN+5V` and `+9V` are up and have stayed up for 10 ms. Then `~RESET` must read low, held by Q1301. Then all three `RUN` lines go high together | rails up | 12, 13 or 14 after 100 ms (the first rail missing); 61 |
| `controllers` | With the rails up and `~RESET` low: waits for U1401, U1501 and U1601 to report ready (#229; U1401 loads its ROM images from the EEPROM first), then the ROM image check (#52) and the version check (#53) | all passed | 41 to 43 after 2 s; 51 to 53; 44 to 46 |
| `clock-check` | Enables the clock outputs (`CAN+5V` now powers their buffers), waits 10 ms, then counts `PHI0` and `PHI2` for 10 ms each with `~RESET` still low (#50). `PHI0` must be within 0.5 % of the standard's value (985.249 kHz PAL, 1.022727 MHz NTSC); `PHI2` within 0.5 % of `PHI0`. Then `PLA_ENABLE` goes high, if U301 is configured | counts good | 22 (no `PHI0`: VIC-II), 24 (`PHI0` frequency), 23 (no `PHI2`: 6510) |
| `reset-wait` | Holds `~RESET` until 500 ms after `POWER_ON`, and at least 100 ms after `PHI0` and `PHI2` were found good | both | |
| `release-check` | GPIO0 low; `~RESET` must read high within 10 ms | released | 62 |
| `running` | The C64 runs. The reset button or `reset` gives a soft reset. A low `~RESET` from another source (user port, serial bus, cartridge) is only logged | | rails: 12, 13, 14 |
| `soft-reset` | `~RESET` held low for 500 ms, then `release-check` | 500 ms | 61, 62 |
| `held` | Rails and clocks on, `~RESET` held low, `PLA_ENABLE` low: U301 is not configured (a loader that reports "skipped", as in the host tests). A bring-up state | `restart` | rails |
| `fault` | Everything off, the error code on the ERR LED | reset button or `restart`: back to `boot` | |

The rails are watched from `power-up` on, in every state, from a timer
interrupt every 0.5 ms (`sv_watch_tick()`), so that nothing in the main loop
can delay it. If `PGOOD`, `CAN5V_PROBE` or `9V_PROBE` reads low three times
in a row, the interrupt itself sets `~RESET` low, `PLA_ENABLE` low, the
three `RUN` lines low and `POWER_ON` low, 1 to 1.5 ms after the rail
dropped. The next pass of the main loop disables the clock outputs, logs it
and shows code 12, 13 or 14. One or two low samples are taken as a glitch:
`PGOOD` reaches GPIO3 as a 5 V signal through 1k.

When the firmware switches off, it goes in this order (#48, #86): `~RESET`
low, `PLA_ENABLE` low, the three `RUN` lines low, `POWER_ON` low, then the
clock outputs disabled over I2C. The controllers go into reset before their
rails fall, so that their pins are inputs by then and feed nothing into the
chips that lose their supply; for the same reason they are released only
once the rails are up (`power-up` above). The clock outputs come after
`POWER_ON`, so that a device that holds the I2C bus cannot delay the rails;
the inputs of U1201 to U1203 tolerate 3.3 V while `CAN+5V` is off.

The hardware watchdog runs with a period of 500 ms and is fed once per pass
of the main loop and before each attempt to program the clock synthesizer
(up to about 210 ms each). If the main loop stops, the watchdog resets the
supervisor, which returns GPIO2 to its reset state and so switches the
rails off (main board README, Input switch); the start-up then begins
again from `boot`.

### Timings

They are in `sv_default_config()` in `startup.c`.

| Setting | Value | Why |
| ------- | ----- | --- |
| Rails off at boot | within 1 s, then 100 ms more | the input switch turns off with a 4.8 ms time constant, and the rails' output capacitors then discharge into their loads |
| Controllers ready | 2 s | generous, until #229 gives a figure; U1401 loads 20 KB of ROM images from its EEPROM |
| Rails up | within 100 ms, then 10 ms stable | the input switch turns on with a 2.4 ms time constant, and the LM61440s soft-start in a few ms |
| Clocks to counting | 10 ms | the VIC-II's first cycles |
| Count window | 10 ms per clock | about 9850 edges at PAL, enough for 0.5 % |
| Frequency tolerance | 0.5 % | PAL and NTSC are 3.8 % apart; the crystals are within 0.01 % |
| `~RESET` after `POWER_ON` | at least 500 ms | the old power-on pulse of U20B (#88), for disk drives and cartridges |
| `~RESET` after the clocks | at least 100 ms | the controllers drive the bus only after 50 ms of `~CAS` or `PHI2` (#262, #276), and the 6510 needs them from its first cycle. It counts when the controllers take more than about 400 ms to become ready |
| `~RESET` release check | 10 ms | R201 (1k) pulls the line up in microseconds |
| Soft reset pulse | 500 ms | the same as the power-on reset, so that every device on the line sees a full reset |
| Button debounce | 20 ms | the level must be stable this long |
| Rail watch | every 0.5 ms, 3 low samples | switches off within 1.5 ms of a rail dropping, without reacting to a single glitch |
| Watchdog | 500 ms | more than the longest step of the main loop, one attempt at programming the clock synthesizer (about 210 ms) |

## Status LEDs (#55)

| State | RDY (white) | ERR (amber) | ACT (green) |
| ----- | ----------- | ----------- | ----------- |
| Start-up checks running | blinks at 2 Hz | off | on while the clock synthesizer is programmed, U301 is loaded and the controllers are asked |
| Running | on | off | off (later: supervisor activity) |
| Soft reset | on | off | off |
| Held (bring-up, U301 not loaded) | blinks at 0.5 Hz | off | off |
| Start refused or switched off | off | error code | off |

**Error code:** ERR flashes the first digit, pauses 1 s, flashes the second
digit, then pauses 2 s, and repeats. A flash is 0.25 s on and 0.25 s off.
Code 21 is two flashes, a pause, one flash.

| Code | Meaning | Look at |
| ---- | ------- | ------- |
| 11 | A rail is on while `POWER_ON` is low | J1307 (rails on) fitted? The input switch Q604/Q605 |
| 12 | `PGOOD`: `+5V` or `+3V3` not in regulation, did not come up or dropped | U701, U1001, a chip that shorts `+5V` |
| 13 | `CAN+5V` (VIC-II) did not come up or dropped | the VIC-II socket U504 |
| 14 | `+9V` (SID) did not come up or dropped | the SID socket U1701, U902 |
| 21 | Clock synthesizer: no answer at 0x60, no lock, or wrong register values | Y1202, Y1201, the I2C bus |
| 22 | No `PHI0`: the VIC-II is missing or not working | U504 |
| 23 | No `PHI2`, or not at the `PHI0` frequency: the 6510 is missing or not working | U201 |
| 24 | `PHI0` at the wrong frequency | the dot clock, the PAL/NTSC setting |
| 31 | U301 not configured (`CDONE` low after loading) | U301, its SPI lines |
| 41, 42, 43 | U1401, U1501 or U1601 did not report ready | that controller's firmware |
| 44, 45, 46 | U1401, U1501 or U1601 runs outdated firmware (#53) | |
| 51, 52, 53 | BASIC, KERNAL or character ROM image missing or invalid (#52) | the images in U1403 |
| 61 | `~RESET` reads high while Q1301 should hold it low | Q1301, R1313, R1315 |
| 62 | `~RESET` stays low after the release | J1309 (hold C64 reset) fitted? A device on the user port, serial bus or expansion port |

The reset button (or `restart`) starts a new attempt from a fault. A chip
that shorts its rail is then switched on again, which is why only the user
can do this.

## Heartbeat (#132)

D1301 on GPIO32 (bring-up boards only) toggles from the main loop: about
5 Hz while the start-up waits (and in `held` and `soft-reset`), about 1 Hz
while running or showing a fault. A loop that hangs stops it.

## Reset button and other resets (#88)

- **Button (GPIO15):** an input without pulls (erratum E9). A press that
  is stable for 20 ms gives one soft reset while running, and a new
  start-up from a fault. During the start-up and in `held` it does nothing.
- **USB:** `reset` gives the same soft reset.
- **Other sources:** a low `~RESET` while the supervisor does not hold it
  is logged (`ext_resets` in `status`), and nothing else happens.
- **RAM:** U1401 does not see `~RESET`, so a soft reset keeps the RAM.

## Not done yet

Each hook in `hw.cpp` returns "skipped", which does not stop the start-up
(#48: the checks that are available):

| Hook | Issue | Until then |
| ---- | ----- | ---------- |
| `sv_hw_controllers_ready()` | #229 | the controllers are not asked |
| `sv_hw_rom_check()` | #52 | |
| `sv_hw_version_check()` | #53 | |
| PAL/NTSC setting | #96, #156 | PAL; `ntsc` over USB for the next `restart` |

## USB serial commands

| Command | Answer |
| ------- | ------ |
| `status` | state, error code, standard, the last `PHI0` and `PHI2` counts (per 10 ms), soft and external resets, USB lines dropped; then a `status u301` line: the build ID of the embedded `u301.bin`, `CDONE` now, the result and time of the last attempt, the failed attempts of the last load, and loads and failures since start |
| `log` | the last 32 event lines (the start-up runs before a terminal is open), then `end` |
| `reset` | soft reset while running |
| `restart` | everything off, then a new start-up |
| `pal`, `ntsc` | the standard for the next start-up |

The firmware also prints each event as an `event ...` line while a terminal
is connected.

USB serial output never blocks the firmware for long. A terminal that has
the port open but does not read (a paused terminal, a script that stopped
reading) would otherwise stop arduino-pico's `Serial.write` for up to a
second. An event line goes out only if it fits into the transmit buffer at
once; a reply to a command waits at most 50 ms for room. A line that does
not fit is dropped whole, and the next ones are dropped at once until the
host reads again. `status` shows the number of dropped lines
(`usb_dropped`); the event lines stay in the ring buffer that `log` prints.

## WeAct board

`BOARD=weact` builds the same firmware with the same pins for a WeAct
RP2350B board on the bench. On that board GPIO23 (ACT here) is the user
button: do not press it, because the firmware drives the pin.
