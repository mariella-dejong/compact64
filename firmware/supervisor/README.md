# Supervisor firmware

Firmware of the supervisor U1301 (RP2354B, #46). It keeps every rail
except `+3V3` off until the start-up checks have passed, switches the
system on in a fixed order, and releases `~RESET` last (#48). It makes the
power-on reset and the soft reset (#88), shows the state on the LED module
(#55) and blinks the heartbeat LED (#132). If a rail fails, it switches
everything off (#111). Built with `SV_DRIVE=1`, it is also a disk drive on
the serial bus (#99, [Virtual drive](#virtual-drive)).

| File | Contents |
| ---- | -------- |
| `supervisor.ino` | Set-up, main loop, USB serial commands |
| `startup.c`, `startup.h` | The start-up state machine, in plain C |
| `sv_hw.h` | The hardware interface of the state machine |
| `hw.cpp`, `hw.h` | That interface on the board, and the hooks for the pieces that come later |
| `link_bus.h` | When to free a stuck I2C bus, and when to log it, in plain C |
| `pins.h` | The pins used, from the pin table in the main board README |
| `u301.c`, `u301.h` | Loading U301 with Compact64Ice40, in plain C (#86, #257) |
| `settings.c`, `settings.h` | The settings in flash, two copies that survive a power loss (#111) |
| `edge_count.pio` | PIO edge counter for `PHI0` and `PHI2` (#50) |
| `u1401_load.c`, `u1401_load.h` | Client of U1401's load registers: the direct RAM load of #97, in plain C |
| `launch.c`, `launch.h` | The run flow and the launcher service of #97, in plain C |
| `launch_hw.cpp`, `launch_hw.h` | The I2C transport to U1401 on the board |
| `rom_write.c`, `rom_write.h` | `roms write`: the ROM images from the SD card into U1401's EEPROM (#52), in plain C |
| `tape.c`, `tape.h` | The virtual Datasette of #100 over Compact64Tape and the SD card, in plain C |
| `tape_hw.cpp`, `tape_hw.h` | The deck on the cassette lines, PIO2 and a DMA channel |
| `firmware_write.c`, `firmware_write.h` | `firmware write`: a controller's firmware from the SD card over SWD (#343), in plain C |
| `swd_hw.cpp`, `swd_hw.h` | the SWD lines of the three controllers as GPIOs |
| `iec.c`, `iec.h` | Virtual drive: the device side of the serial bus, in plain C |
| `dos.c`, `dos.h` | Virtual drive: channels, the command channel, the directory listing |
| `d64.c`, `d64.h` | Virtual drive: the image interface and the `.d64` format |
| `disk_write.c`, `disk_write.h` | Virtual drive: what a `SAVE` or a command changes on a `.d64` image, and in which order, in plain C |
| `drive.cpp`, `drive.h` | Virtual drive: core 1's loop, the demo disk, the hooks for the image and the device number |
| `drive_reset.h` | Virtual drive: finds a reset of the C64 from the level of `~RESET`, the latch of its falling edge and core 0's count, in plain C |
| `usb_card.c`, `usb_card.h` | The SD card as a USB drive for a PC (#96), in plain C |
| `video_card.c`, `video_card.h` | The video standard from the SD card's settings file (#156), in plain C |
| `drive_card.c`, `drive_card.h` | Virtual drive: `CD:name`, `.d64` images from the SD card and writing to them, in plain C |
| `launch_card.c`, `launch_card.h` | Starts, mounts and unmounts the SD card, in plain C |
| `sd_hw.cpp`, `sd_hw.h` | The one SD card on the board, for its users: the launcher service and the virtual drive |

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
| `clock` | Reads the video standard from the SD card (see [Video standard](#video-standard-156)), programs the clock synthesizer for it (PAL by default) with its outputs disabled, waits for the PLL to lock and reads the registers back (Compact64Clock, #156). Two attempts | programmed | 21 |
| `u301` | Loads the embedded `u301.bin` into U301 over SPI1 (Compact64Ice40, #86): up to three attempts of about 15 ms, each from the reset, then `CDONE` must read high. This comes before the controllers run, so that they never see U301's unconfigured outputs. After a failure `PLA_RESET` stays low, so U301 stays unconfigured | loaded | 31 |
| `power-up` | `POWER_ON` high. Waits until `PGOOD`, `CAN+5V` and `+9V` are up and have stayed up for 10 ms. Then `~RESET` must read low, held by Q1301. Then all three `RUN` lines go high together | rails up | 12, 13 or 14 after 500 ms (the first rail missing); 61 |
| `controllers` | With the rails up and `~RESET` low: waits for U1401, U1501 and U1601 to report ready (#229; U1401 loads its ROM images from the EEPROM first), then the version check (#53), tells the CIA controllers the video standard for their TOD clocks (50 Hz for PAL, 60 Hz for NTSC; #293, one that does not take it is only logged), and the ROM image check (#52) | all passed | 41 to 43 after 2 s; 44 to 46; 51 to 53 |
| `clock-check` | Enables the clock outputs (`CAN+5V` now powers their buffers), waits 10 ms, then counts `PHI0` and `PHI2` for 10 ms each with `~RESET` still low (#50). `PHI0` must be within 0.5 % of the standard's value (985.249 kHz PAL, 1.022727 MHz NTSC); `PHI2` within 0.5 % of `PHI0`. Then `PLA_ENABLE` goes high, if U301 is configured | counts good | 22 (no `PHI0`: VIC-II), 24 (`PHI0` frequency), 23 (no `PHI2`: 6510) |
| `reset-wait` | Holds `~RESET` until 500 ms after `POWER_ON`, and at least 100 ms after `PHI0` and `PHI2` were found good | both | |
| `release-check` | GPIO0 low; waits until `~RESET` reads high, and for 20 ms more if something outside has pulled it (#373). If it is still low after 10 ms, something outside holds it: the C64 stays in reset with the rails and clocks on, without a limit in time, and code 62 is shown meanwhile (#368, see [Other resets](#reset-button-and-other-resets-88)) | `~RESET` high | rails |
| `running` | The C64 runs. The reset button or `reset` gives a soft reset. A low `~RESET` from another source (user port, serial bus, cartridge), also a short pulse (#373), is logged and ends a load that is under way (#336); the state stays | | rails: 12, 13, 14 |
| `soft-reset` | `~RESET` held low for 500 ms, then `release-check` | 500 ms | 61 |
| `held` | Rails and clocks on, `~RESET` held low, `PLA_ENABLE` low: U301 is not configured (a loader that reports "skipped", as in the host tests). A bring-up state; also on request (`bringup hold on`), then with `PLA_ENABLE` high if U301 is loaded | `restart` | rails |
| `repeat-off` | Only in the repeat mode (`bringup repeat`): everything off for the set time, then `boot` again | the off time; the reset button ends the repeat mode | |
| `fault` | Everything off, the error code on the ERR LED | reset button or `restart`: back to `boot` | |
| `off` | Everything off on request (`usb on`), so that a PC can have the SD card, see [SD card as a USB drive](#sd-card-as-a-usb-drive-96) | reset button, `usb off` or `restart`: back to `boot`, once the PC has let go of the card | |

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
(up to about 210 ms each). Starting an SD card can take longer than the
period (up to 1 s, and up to 500 ms for a busy card), so every wait of the
card driver on core 0 feeds it too; each of these waits has a limit. If the
main loop stops, the watchdog resets the
supervisor, which returns GPIO2 to its reset state and so switches the
rails off (main board README, Input switch); the start-up then begins
again from `boot`.

### Timings

They are in `sv_default_config()` in `startup.c`.

| Setting | Value | Why |
| ------- | ----- | --- |
| Rails off at boot | within 1 s, then 100 ms more | the input switch turns off in well under 1 ms (#333), and the rails' output capacitors then discharge into their loads |
| Controllers ready | 2 s | generous, until #229 gives a figure; U1401 loads 20 KB of ROM images from its EEPROM, about 0.5 s |
| Rails up | within 500 ms, then 10 ms stable | the rails need only some 10 ms, but U601 holds the input switch off for up to 280 ms after the 12 V input is good (#333), and the supervisor may already run by then |
| Clocks to counting | 10 ms | the VIC-II's first cycles |
| Count window | 10 ms per clock | about 9850 edges at PAL, enough for 0.5 %. The real length is measured and the count scaled to 10 ms, as an interrupt can make it longer |
| Frequency tolerance | 0.5 % | PAL and NTSC are 3.8 % apart; the crystals are within 0.01 % |
| `~RESET` after `POWER_ON` | at least 500 ms | the old power-on pulse of U20B (#88), for disk drives and cartridges |
| `~RESET` after the clocks | at least 100 ms | the controllers drive the bus only after 50 ms of `~CAS` or `PHI2` (#262, #276), and the 6510 needs them from its first cycle. It counts when the controllers take more than about 400 ms to become ready |
| `~RESET` release check | 10 ms | R201 (1k) pulls the line up in microseconds; low for longer means that something else holds it |
| Soft reset pulse | 500 ms | the same as the power-on reset, so that every device on the line sees a full reset |
| Button debounce | 20 ms | the level must be stable this long |
| Rail watch | every 0.5 ms, 3 low samples | switches off within 1.5 ms of a rail dropping, without reacting to a single glitch |
| Watchdog | 500 ms | more than the longest step of the main loop, one attempt at programming the clock synthesizer (about 210 ms) |
| Cold reset | button held 5 s | long enough not to happen by accident; a release after 2 to 5 s starts the launcher (#97) |
| RAM clearing | at most 500 ms | U1401 clears 64 KB in well under a frame; after that the reset goes on as a soft reset |
| Restart after a power dip | 1 s after the fault, only after 10 s of running, at most 3 times | see [Power loss](#power-loss-111) |
| ACT after activity | 100 ms | a single byte stays visible |

## Status LEDs (#55)

| State | RDY (white) | ERR (amber) | ACT (green) |
| ----- | ----------- | ----------- | ----------- |
| Start-up checks running | blinks at 2 Hz | off | on while the clock synthesizer is programmed, U301 is loaded and the controllers are asked |
| Running | on | off | activity |
| `~RESET` held from outside (`release-check`) | blinks at 2 Hz | error code 62 | off |
| Soft reset | on | off | activity |
| Cold reset (button held 5 s, or `cold`) | blinks at 5 Hz | off | on while U1401 clears the RAM |
| Held (bring-up, U301 not loaded) | blinks at 0.5 Hz | off | activity |
| Start refused or switched off | off | error code | activity |
| Off for the USB drive | a short flash every 2 s; blinks at 5 Hz while a start waits for the PC | off | activity |
| Firmware crashed (fault handler) | off | steady on | off |

**ACT:** the start-up sequence owns it for its own steps. In every other
state it shows activity: on for at least 100 ms after each byte of the
virtual drive (#99) and each step of its work on the SD card, for 0.5 s after
a disk swap, later also other SD card access (#96), and while a cold reset
clears the RAM. During a LOAD it stays on. While the virtual drive has an error
message that nobody has read (a status from 20 on, but 73), ACT blinks at 2 Hz, as
the LED of a 1541 does. ERR is for faults of the board only.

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
| 41, 42, 43 | U1401, U1501 or U1601 did not report ready within 2 s | that controller's firmware, the I2C bus; `log` shows what it answered |
| 44, 45, 46 | U1401, U1501 or U1601 runs outdated or unknown firmware (#53), or a build for the bench or for too slow a clock (#386) | `log` shows its version, what it was built for, and what is needed; flash it, see [Controllers](#controllers-over-i2c-229-52-53) |
| 51, 52, 53 | BASIC, KERNAL or character ROM image missing, a stub, or invalid (#52) | the images in U1403, or those U1401 was built with; `log` names them |
| 61 | `~RESET` reads high while Q1301 should hold it low | Q1301, R1313, R1315 |
| 62 | `~RESET` stays low after the release. Not a fault: everything stays on and the C64 starts when the line goes high (RDY blinks as well) | J1309 (hold C64 reset) fitted? A device on the user port, serial bus or expansion port; a short circuit on the line |

The reset button (or `restart`) starts a new attempt from a fault. A chip
that shorts its rail is then switched on again, which is why only the user
can do this. The one exception is a rail that drops after the system has
run for 10 s: that is most likely a dip of the input, and the supervisor
starts again by itself, see [Power loss](#power-loss-111).

## Controllers over I2C (#229, #52, #53)

Once their `RUN` lines are high, the supervisor asks U1401, U1501 and U1601
over the I2C link (`c64link.h`), while `~RESET` is held low
(`controllers.c`):

- **Ready:** every 10 ms it reads the registers ID to STATUS of each one.
  A controller is ready if it answers with the right ID and unit number and
  its ready bit is set. All have 2 s; then the first one that is not ready
  gives code 41, 42 or 43.
- **Firmware version:** then it compares each controller's version with the
  one in `c64versions.h` and logs it. It accepts the same major version
  with the same or a higher minor version, and the same version of the
  register map. Anything else is code 44, 45 or 46, and the rails go off.
- **Where the expected versions come from:** `c64versions.h` in the
  library `Compact64Link` is the only place. The controllers' sketches
  report the numbers in it, and the supervisor checks against the same
  file. So images of one commit always match. A change that the supervisor
  or the system needs raises the minor version there; a change that an
  older supervisor cannot work with raises the major version.
- **Board and clock (#386):** the same log line says what the firmware was
  built for, for example `target=board,300MHz`, see
  [Board and clock](../README.md#board-and-clock). A bench build, or a
  clock below 300 MHz, is also code 44, 45 or 46, and a second line says why.
  - **It is a fault, not a warning,** as for a wrong version: such a firmware
    cannot work on the main board, and a bench build drives lines against
    other outputs. The rails go off again before `~RESET` is released.
  - **Firmware from before these registers** is refused for its version, as
    they raised the minor version of all three controllers. `target=none` is
    one that does not say what it was built for.
- **Build ID (#358):** the same log line has the controller's build ID, which
  tells two builds of one version apart
  ([Build ID](../README.md#build-id)). **It never stops the start**, because
  the controllers are often flashed one at a time during development.
  - If a controller's sources are not the ones beside this supervisor's when
    it was built, the log says `is from other sources than this supervisor's`.
  - `build=none` is a firmware from before the ID, `unknown` one that was
    built without `build.sh`, and `no-answer` three lost transfers.
  - A new ID does not raise the version, so older controllers still start.
- **ROM images:** U1401 takes each of BASIC, KERNAL and character ROM from
  its EEPROM or, if the EEPROM has no good one, from its firmware, and
  checks them. It reports the result, with the ROM ID and what it found in
  the EEPROM, in the link register `ROMS`. An image that is missing or wrong
  is code 51, 52 or 53, and the rails go off.
  - **Defaults:** a missing character ROM does not stop the start, as U1401's
    firmware has one of our own. The log says which images did not come from
    the EEPROM.
  - **Stubs are refused** like a missing image: a C64 that starts with one
    does not show what is wrong. `bringup stubs on` allows them, for the
    first bring-up and for the bring-up ROM, which has a stub for BASIC.
  - **No proper answer** is code 41.
- **Another controller:** a line in `ct_units` (`controllers.c`), its
  version in `c64versions.h`, and in `startup.h` its `RUN` line and codes.
- **Not on the board yet, or without the link** (`LINK=0`, or a supervisor
  on a bench board of its own): the start-up ends with code 41 to 43.
  `bringup run <lines>` leaves out the controllers that are not there; see
  [Bring-up options](#bring-up-options-256).
- **Log:** each start-up logs what every controller answers, `no answer`
  included, and again when it changes.
- **Bus errors:** a question is two transfers (the register number and the
  answer) of at most 10 ms each. After a timeout, or when SDA stays low
  after a failed transfer, the supervisor clocks SCL until SDA is free,
  sends a STOP and tries again. It logs the first of these recoveries in a
  row for each controller, and `controllers` shows their number
  (`bus_recoveries`). The launcher's transfers do the same. It cannot
  free a bus whose SCL a controller holds low. The version check tries three
  times.

The supervisor does not update the controllers' firmware by itself. The
command `firmware write` does it from the SD card, see
[Controller firmware from the SD card](#controller-firmware-from-the-sd-card-343).

## Heartbeat (#132)

D1301 on GPIO32 (bring-up boards only) toggles from the main loop: about
5 Hz while the start-up waits (and in `held` and `soft-reset`), about 1 Hz
while running or showing a fault. A loop that hangs stops it. In the repeat
mode of the bring-up options it is the scope trigger instead (see Bring-up
options). The other controllers use the same patterns, see
[firmware/README.md](../README.md#heartbeat-leds).

**Steady on** means the fault handler: a HardFault, or a `panic()` of the
SDK (its breakpoint becomes a HardFault without a debugger). The handler
(`isr_hardfault()` in `hw.cpp`) only writes registers:

- it releases the serial bus;
- it stops core 1 (the virtual drive);
- it sets the outputs of `sv_panic_levels()` in the order of a normal
  switch-off: `~RESET` held, `PLA_ENABLE` low, the controllers in reset,
  `POWER_ON` low;
- it turns ERR and the heartbeat on, steady, a pattern that no state of
  the state machine shows.

The reset button then restarts the supervisor. The handler switches the
watchdog off, so that a fault that comes back does not restart the system
again and again. A fault on core 1 only stops the drive: it releases the
bus and waits, while core 0 goes on watching the system and logs it. Before
the next flash write, core 0 holds core 1 in reset, because the handler's
loop runs from flash.

## Reset button and other resets (#88)

- **Button (GPIO15):** an input without pulls (erratum E9).
  - **While running:** a press that is stable for 20 ms starts a soft
    reset at once. `~RESET` stays low while the button is held, and at
    least 500 ms.
  - **Held for 5 s:** the reset becomes a cold reset. RDY blinks fast to
    show it, and U1401 clears the RAM while `~RESET` is still low.
  - **From a fault:** a press starts a new attempt.
  - **During the start-up and in `held`:** it does nothing, except while
    something outside holds `~RESET` (#368, below).
  - **No double press:** it would delay every soft reset while it waits
    for a second press.
- **USB:** `reset` gives the same soft reset, `cold` the cold reset.
- **Cold reset (`sv_hw_clear_ram()`, over the link of #229):** the
  supervisor asks U1401 to set its RAM and colour RAM to the contents they
  have after U1401's own power-on, then polls until U1401 is done.
  - `~RESET` stays low all the while.
  - U1401 keeps serving the VIC-II meanwhile.
  - Nothing survives, not even a program that hooks the reset through
    "CBM80" at $8004.
  - The request goes to the link register `CLEAR` with a number, which
    U1401 repeats in its answer; a request that got lost is sent again.
  - The RAM is never cleared once the 6510 can run. The supervisor keeps
    `~RESET` low until the clear is done, or for 500 ms, and sends no
    request in the last 100 ms of them. U1401 drops a request that it cannot
    begin within 20 ms (`clear.h`), so one that was held up anywhere does no
    harm.
  - If U1401 is not done within 500 ms, or does not run (`bringup run`),
    the supervisor logs it and the reset goes on as a soft reset.
- **Other sources:** a low `~RESET` while the supervisor does not hold it
  is logged (`ext_resets` in `status`), and the state stays `running`. The
  launcher service and the Datasette are told (#336, `sv_c64_running()`,
  `launch_external_reset()`): the launcher's service ends, and a load or a
  `.tap` run that is under way is given up. While the line is low, and for
  20 ms after it, `tape play` answers "C64 NOT RUNNING" and a hotkey waits.
  A tape that already plays goes on, as after a soft reset. The virtual
  drive watches the line and the latch of its falling edge by itself, see
  **Reset** in [Virtual drive](#virtual-drive).
- **Short pulses from outside (#373):** the main loop can be away for about
  6.5 ms (one chunk of a load) or 20 ms (a page for the launcher; both
  worked out from the bus speed, not measured). A pulse that begins and ends
  in that time is not missed: the RP2350 remembers a falling edge on GPIO1
  in its raw interrupt register (`INTR0`), without an interrupt, and
  `sv_hw_reset_fell()` reads it.
  - **Order:** first the edge, then the level. A pulse that begins between
    the two is found by the level or at the next look.
  - **The supervisor's own pulses** do not count: the edge is forgotten just
    before GPIO0 releases the line, while Q1301 still holds it low.
  - **One reset is counted once:** it is over when the line has been high for
    20 ms without another edge, so a bouncing button does not count twice.
    After the supervisor's own release, `release-check` waits for the same
    20 ms if something outside has pulled the line; edges in that time
    belong to that reset. With nothing outside, it does not wait.
  - **Every edge counts, however short the pulse:** the board has no filter
    on `~RESET`. There is only R201 (1k to `+5V`) and no capacitor, and R1315
    (4.7k) with the few pF of the pin passes everything longer than some
    tens of ns. The latch does not say how long the pulse was. The 6510
    needs only a few cycles of about 1 us, so a longer minimum would miss
    real resets.
  - **What a mistake costs:** a glitch too short for the 6510 ends a load
    with "RESET BEFORE LOAD", or the launcher's service, and is counted; the
    user starts it again. Without a load under way it only counts. A missed
    reset writes a program into a C64 that has started again, or presses PLAY
    at it. If `ext_resets` goes up on a board without a reset from outside,
    look for noise on the line.
- **Held from outside after the supervisor's own reset (#368):** if
  something else still holds `~RESET` low when the supervisor lets go of it,
  the C64 stays in reset until the line goes high, as an original C64 does.
  This is the same at the start-up, for the reset button, and for `reset`,
  `cold`, `run` and `load`.
  - **No limit in time:** somebody may hold a button on the user port for as
    long as they like. Waiting is safe: the line carries only the 5 mA of
    R201 (and of any pull-up in other devices), the jumper J1309 is meant
    for the same, and the chips are in the state of any long reset.
  - **Still visible:** a short circuit or a forgotten J1309 looks the same.
    So after 10 ms the supervisor logs it once, counts it in `ext_resets`
    (unless this reset was counted before), and shows code 62 on ERR and in
    `status` (`state=release-check error=62`) for as long as it lasts.
  - **Meanwhile** the reset button, `reset`, `cold`, `restart`, `usb on` and
    the rail watch work as in `running`, also during the first start-up.
    Settings can be written. The time counts as running for the restart
    after a [power dip](#power-loss-111).
  - **Length:** the line stays low from the supervisor's own pulse on, so every
    device has seen at least the full 500 ms when it goes high.
  - **A program or tape start** waits up to 2 s after the file is sent, then
    it ends with "RESET HELD LOW" and U1401 drops the file. A press of the
    reset button for the launcher is dropped after 2 s as well.
- **RAM:** U1401 does not see `~RESET`, so a soft reset keeps the RAM; only
  the cold reset clears it.

## Power loss (#111)

The supervisor gets no warning in hardware, and no hold-up time: once
`+5V` collapses, `+3V3` follows within milliseconds (#110). So the firmware
is built to lose power at any moment.

- **Every start is a full start-up.** The firmware does not trust anything
  from before:
  - it sets the safe state at once and waits until every rail reads off;
  - it programs the clock synthesizer again;
  - it loads U301 again and checks the controllers again.

  It logs why the supervisor itself started (`boot=` in `status`: power-on,
  brown-out, RUN pin, watchdog, debugger, glitch), but does nothing
  differently.
- **Early warning while running:** `CAN+5V`'s regulator drops out at about
  10 V of input, long before `+5V` (about 5.5 V) and `+3V3`. So a failing
  input shows first as a low `CAN5V_PROBE` or `PGOOD`. The state machine
  then switches everything off in the same pass (code 12, 13 or 14), and
  refuses flash writes. This is the only warning there is, and only while
  the rails are on.
- **Short dips:** if the supervisor is still there 1 s after such a drop,
  it was a dip, and the supervisor starts again by itself. This happens
  only if the system had been running for at least 10 s, so a chip that
  shorts a rail at power-up never cycles, and at most 3 times until the
  button or `restart` starts it again. In between, ERR shows the code.
- **Brown-out detector:** the RP2350's detector watches its core supply.
  The firmware keeps it enabled at its reset level of 0.946 V. It only
  sees the core supply, which the RP2350's own regulator holds at 1.10 V
  until `+3V3` is far below what the flash and the I/O need. A higher
  level would therefore not notice a sagging `+3V3` any earlier, and would
  only add the risk of resets from load steps. A sagging `+3V3` itself is
  caught by the voltage supervisor U1305 on RUN (#332): it resets the
  supervisor below 3.02 to 3.14 V, and lets it start 130 to 270 ms after
  `+3V3` is back.
- **Settings in flash (`settings.c`):** the supervisor stores only small
  settings: the video standard (`pal`, `ntsc`), the drive's device
  number (`drive <n>`) and its mode (`drive mode`), and the bring-up options.
  - **Where:** two copies in the last two 4 KB sectors below the end of the
    flash. One is the sector that arduino-pico keeps for its EEPROM
    library, which this firmware does not use; the other is the sector
    below it.
  - **What a copy holds:** a magic number, a sequence number, the length,
    a format version, the settings and a CRC-32.
  - **How it writes:** a write erases and programs the sector of the older
    copy and reads it back. The copy in use is never touched.
  - **At start:** the newest copy with a good CRC wins. With none, the
    defaults apply (PAL, device 8).
  - **Power loss:** a loss at any moment of a write leaves the old or the
    new settings, never a mix. The host test cuts the power at every point
    of a write.
  - **Unchanged settings:** they are not written again.
- **When it writes:** only on a USB command. It writes only in `running`,
  `held`, `fault` or `off`, or while something outside holds `~RESET`, only
  while no rail that should be up reads low, not
  within 1 s of a rail drop (`sv_flash_write_allowed()`). If a write is not
  allowed, the change applies at once and is written later, from the main
  loop, as soon as the same rules allow it (the log says `settings saved`);
  the answer is then `ok later=state-or-power`. While a tape plays in the
  virtual Datasette, the write also waits for a moment that does not
  disturb it, and the answer is `ok later=tape` (see [Virtual
  Datasette](#virtual-datasette-100)), and while the emulated 1541 ends its work
  before a change of `drive mode` it waits for that (`ok later=drive`). A flash error answers `ok
  not-saved=flash-error`.
- **What a write stops:** while the flash erases or programs, nothing may
  run from it.
  - Core 0 runs with its interrupts off for the sector erase: about 45 ms,
    at most 400 ms for a flash of this kind. That includes the rail watch,
    so a rail that drops during the erase is switched off up to that much
    later. The rails are checked again before each page is programmed, and
    a rail that dropped stops the write; the store keeps the old copy. The
    watchdog is fed just before the erase.
  - Core 1 is not parked. It goes on from RAM with its interrupts off
    (`drive_flash_hold()`) and keeps answering the bus, but calls nothing
    of the DOS, which is in flash. A transfer at that moment pauses with
    the drive holding CLK or DATA, which the C64 waits for without a
    timeout, and ATN is still answered within 1 ms. A bus reset during the
    write is done after it. If core 1 does not answer within 10 ms, nothing
    is written.
  - The Datasette's interrupt stops too. Its DMA plays on, and
    `flash_begin()` waits until it has enough of the tape for the erase or
    the page (#100).
  - The USB drive (#96) stops for the write: its interrupt reads and writes
    the card only between two writes to the flash, and the PC waits.
- **Later writers:** one that makes or replaces files on the SD card (#96)
  should write a temporary file and rename it. The firmware has none yet: the
  virtual drive writes inside an image, in an order that a cut cannot harm (see
  [Saving](#saving)). Every writer starts only when `sv_flash_write_allowed()`
  says so, and has to survive a cut anyway.

### What a sudden loss of power can leave behind

No write that was cut off goes on by itself: give the command again.

| The power goes ... | Afterwards | What to do |
| ------------------ | ---------- | ---------- |
| while nothing is written | everything as before. Programs and data in the C64's RAM are gone, as on any C64 | |
| while a setting is stored (`pal`, `drive 9`, ...) | the old or the new settings, never a mix. After `ok later=...` the old ones, until the log says `settings saved` | look at `status`, give the command again |
| during `roms write` | the old set, the new one, or none, never a mix. With none, U1401 uses the images in its firmware and the log says so (`not usable from the EEPROM`); if it has none, the start-up stops with code 51 | `roms write` again |
| during `firmware write` | that controller has no firmware, and the start-up stops with code 41, 42 or 43. The old firmware is gone as soon as the write begins. In the first and the last moment it can also be the whole old or the whole new one | `firmware write` again. It needs a PC on the USB port and the file on the card |
| while the C64 saves to a disk image | see [Saving](#what-a-loss-of-power-can-do) and, for the 1541, [Saving sectors](#saving-sectors) | |
| while a PC writes to the card (`usb on`) | the same as when a USB stick is pulled out: files, and the card's file system, can be damaged | let the PC check the card; eject it first the next time |
| while the supervisor's own firmware is written over USB | a part of a firmware, which may start or not. No test covers this | hold BOOTSEL (see the board's README) and write it again |

The clock synthesizer and U301 keep nothing without power: both are set up again
at every start-up.

**A short dip** can leave the computer off, with code 12, 13 or 14 (a rail
dropped) or 11 (a rail was still up after 1 s). It starts again by itself only
after a run of at least 10 s and at most three times. Otherwise press the reset
button.

**What was tested:** all of this is from tests on a PC, with models of the
flash, the EEPROM, the card and the rails. They cut the power at every erase, page
or block, leave that one half done in several ways, and then start the
same code again. A real flash or EEPROM can do more: a bit that was cut off in
the middle can read well once and badly later. No board has been tested.

## Video standard (#156)

The board has an 8565 (PAL) by default; an 8562 (NTSC) fits the same socket.
The supervisor has to know which one it is, for the clocks, the check of
`PHI0` and the TOD clocks of the CIAs. At every start-up it takes the first of
these that there is:

1. The SD card: `video = PAL` or `video = NTSC` in `/compact64.ini`.
2. The setting in flash, from the USB commands `pal` and `ntsc`.
3. PAL.

No card, no file, no `video` line, another value, a file over 4 KB or a card
that cannot be read all lead to the setting in flash. The log says which
standard is used and why (`video standard=PAL from flash: no SD card, or it
does not start`), and `status` shows `standard`, where it is from (`standard_from=card` or `flash`)
and the setting in flash (`standard_flash`).

A card that is changed counts from the next start-up on (`restart` or power),
not after a soft reset. Without a card the start-up takes no longer. A card
usually starts within a few 100 ms; one that does not answer costs about 1 s.

If the setting does not match the VIC-II, the frequencies are wrong for it and
the picture too. The check of `PHI0` cannot notice that, because `PHI0`
follows the clock that the supervisor sets.

## SD card as a USB drive (#96)

`usb on` over the USB serial port switches the C64 off (state `off`) and
offers the SD card to the PC as a USB drive, next to the serial port
(`usb_card.c`, with the handover of `Compact64Sd` and `Compact64SdUsb`, see
[SD card as a USB drive](../README.md#sd-card-as-a-usb-drive)). At any other
time the PC sees a drive without a medium. So the C64 and the PC never have
the card at the same time.

To go back, eject the drive on the PC, then press the reset button or send
`usb off` or `restart`.

- **The PC still has the drive mounted:** the start waits, and RDY blinks
  fast. The PC keeps file system data in its memory, and taking the card away
  would damage the file system. Eject the drive, or pull the cable.
- **`usb off force`** takes the card at once. What the PC has not written yet
  is lost.
- **A card without a file system** is offered too, so that the PC can format
  it. A card that is changed while the PC has it is offered again.
- **A card that does not start** is tried once. `usb off` and `usb on`, the
  USB cable out and in, or the card out and in try again.
- **During a `roms write` or `firmware write`** the answer to `usb on` is
  `error busy`. While the PC has the card, everything that reads it (`run`,
  `roms write`, `firmware write`) fails and leaves the card with the PC.
- **`usb`** shows who has the card (`card=pc` or `firmware`), whether a start
  waits (`start_waits`), whether the drive has to be ejected (`eject_on_pc`),
  and the blocks read and written.

While the PC uses the card, the USB interrupt can hold up the main loop until
the card is done, up to 0.5 s. The card driver feeds the watchdog meanwhile.
Nothing else is urgent then, as all rails are off.

## Bring-up options (#256)

For the first boards, which are brought up one part at a time (the staged
plan on #158). All are off by default, and the normal start-up is then
unchanged. `bringup` lists them, and `status` adds the same `bringup ...`
line whenever one is on, as a reminder. They are kept in flash, except the
repeat mode. The start-up reads them as it goes, so a change acts from the
next start-up on (`restart`), or for the rest of the one in progress if it
has not passed that step yet; the repeat mode acts at once. `bringup` and
`status` show the options as set, which after a change can differ from
what the start-up in progress used (`bringup run none` while running
leaves the `RUN` lines high until the next start-up). During the repeat
mode, with a short on time, the state machine never reaches `running`,
`held` or `fault`, so a change is written once it does, for example after
`bringup off` (see "Settings in flash" above).

| Command | What it does | Use it for |
| ------- | ------------ | ---------- |
| `bringup phi0 skip` (`check`) | no `PHI0` check in `clock-check`: no code 22 or 24. The counts are still taken and logged | the VIC-II not fitted (skip `phi2` too, as there is no `PHI2` without `PHI0`) |
| `bringup phi2 skip` (`check`) | no `PHI2` check: no code 23. With `PHI0` skipped but `PHI2` checked, `PHI2` is checked against the standard's frequency instead of the `PHI0` count | the 6510 not fitted |
| `bringup run <lines>` | the `RUN` lines that go high: `all` (the default), `none`, or a list of `u1401`, `cia1`, `cia2` such as `u1401,cia1`. Only those controllers are asked for readiness (#229) and versions (#53), and the ROM check (#52) needs U1401 | stages with only some of the controllers flashed |
| `bringup stubs on` (`off`) | start with stubs in place of the BASIC and KERNAL images: no code 51 or 52 for them. The log still names each stub | a first board without ROM images, or with the bring-up ROM |
| `bringup hold on` (`off`) | stop in `held` instead of releasing `~RESET`: rails and clocks on, `PLA_ENABLE` as usual | measuring with the 6510 held in reset |
| `bringup repeat <on_ms> <off_ms>` | the repeat mode: each start-up is cut `on_ms` (20 to 60000) after `POWER_ON` rose, whatever state it has reached; everything goes off as in a fault, and `boot` follows `off_ms` (100 to 60000) later. GPIO32 (D1301) is then the scope trigger: it rises just before `POWER_ON` and falls with it. A fault ends the repeat mode, so that the start-up after it (reset button, `restart`) is a normal one; so does the reset button during the off time. Not kept in flash; `bringup repeat off` ends it | the analog scope, which cannot store a single power-up |
| `bringup off` | all options back to their defaults, the repeat mode off | |

The `RUN` lines always go high only once the rails are up, whatever the
options (see Start-up sequence). The plan on #158 asked for a choice of
before or after the rails; since the start-up itself now raises them after
the rails, there is nothing left to choose.

A cycle of the repeat mode is longer than `on_ms` + `off_ms`: `boot` waits
100 ms after the rails read off, and programming the clock synthesizer
takes up to about 210 ms per attempt. Each cycle is a
full start-up, so the scope sees the real sequence. An `on_ms` of about 20
cuts it before `PLA_ENABLE` and the release of `~RESET`, for the rail ramps
alone.

## ROM images from the SD card (#52)

`roms write [folder]` puts the C64's ROM images into U1401's EEPROM, from
which U1401 loads them at every start. Nothing else writes them: a card with
images in it changes nothing by itself. No ROM images are part of this project.

Put these files into the folder `/roms` of the card (or name another folder):

| File | Size |
| ---- | ---- |
| `basic.bin` | 8192 bytes |
| `kernal.bin` | 8192 bytes |
| `char.bin` | 4096 bytes |

The files are the whole new set. An image without a file is not in the EEPROM
afterwards, even if it was before; U1401 then uses the one in its firmware, if
that has one (see ROM images above).

**Which KERNAL (#359).** Take the third revision, 901227-03, for PAL and for
NTSC. The supervisor does not compare the KERNAL with the video standard,
because no Commodore revision below is made for one standard and fails on the
other:

| KERNAL | `PEEK(65408)` | CRC-32 | PAL and NTSC |
| ------ | ------------- | ------ | ------------ |
| 901227-03 | 3 | `dbe3e7c7` | both: it finds out which VIC-II there is at every reset |
| 901227-02 | 0 | `a5c687b3` | both, in the same way. Characters that a program pokes into a cleared screen are invisible |
| 251104-04 (SX-64) | 67 | `2c5965d4` | both, based on 901227-03, but without the Datasette |
| 901227-01 | 170 | `dce782fa` | starts on both, exact on neither, see below |

The first revision, 901227-01, has one set of timer values, for a clock of
1 MHz that no C64 has:

- **Clock:** `TI` and `TI$`, the cursor and the keyboard repeat are 1.5 % slow
  on PAL (53 s in an hour) and 2.3 % fast on NTSC (82 s in an hour).
- **RS-232:** the baud rates are off by the same 1.5 % and 2.3 %.
- **PAL/NTSC flag:** it leaves the flag at `$02A6` at 0, which means NTSC in
  the later ones. A program that reads the flag takes a PAL board for NTSC.

The picture does not depend on the KERNAL's revision. The 64C's ROM 251913-01
(16 KB) is BASIC in the first 8 KB and 901227-03 in the second: split it into
`basic.bin` and `kernal.bin`. Other KERNALs are not refused either; whether
one fits PAL or NTSC is in its own documentation. All of this is from
published sources, not from a run on a board: the
[KERNAL sources](https://github.com/mist64/cbmsrc), the
[funet archive](https://www.nic.funet.fi/pub/cbm/firmware/computers/c64/index-t.html)
and *Mapping the Commodore 64*; the CRC-32 values are those in the lists of
[MAME](https://github.com/mamedev/mame/blob/master/src/mame/commodore/c64.cpp)
and TOSEC.

1. The files are read and checked: the size, not one byte throughout (an
   empty chip), and a KERNAL whose reset vector points into the KERNAL. If one
   is wrong, the command says so and the C64 goes on running.
2. **The C64 is switched off** and starts for service: the rails, U301 and
   U1401 only, no check of the ROM images, `~RESET` low. So it also works on
   a board that stops with code 51 because it has no images yet.
3. The images go to U1401 over the I2C link, with the registers of the direct
   RAM load, and U1401 writes them into the EEPROM and reads them back.
4. The C64 starts normally, with the new images.

It takes about 5 s. `roms` and `log` say how it went. If the power goes during
step 3, the EEPROM counts as empty, never as half written: write again.

`make -C tools/supervisor/test` runs it against U1401's side of the
registers, with every single transfer failing once. `power_loss_test.c` cuts the
power at every page of the EEPROM and follows it to the next start-up. Not run on
a board yet.

## Controller firmware from the SD card (#343)

`firmware write <unit> [file]` writes the firmware of U1401 (`u1401`), U1501
(`cia1`) or U1601 (`cia2`) over the SWD lines that the supervisor has to them.
Without a file it takes `/firmware/<unit>.bin`: the `.ino.bin` of
`firmware/build.sh`, renamed. **It has never run on a board.**

1. The whole file is read and checked: an RP2350 image with the text
   `compact64-firmware:<unit>:<version>;<board>,<clock>;` in it
   (`libraries/Compact64Link/src/c64fwtag.h`), for this controller, and with a
   version, board and clock that this supervisor accepts at the start-up
   ([Board and clock](../README.md#board-and-clock)). If it is wrong, the
   command says so and the C64 goes on running.
2. **The C64 is switched off** and starts for service: the rails and U301,
   `~RESET` low, and only this controller's `RUN` high.
3. The supervisor stops the chip in its boot ROM (a rescue reset), puts a small
   program into its RAM (`firmware/swd-flash`), and sends it one 4 KB sector at
   a time. The program writes the sector and compares it. The old firmware is
   never needed, so an empty or broken controller can be written too.
4. The C64 starts normally, and the version check (#53) sees the new firmware.

`firmware` and `log` say how it went. If the power goes or the card is pulled
during step 3, that controller has no firmware that starts: the start-up stops
with code 41, 42 or 43. Give the command again. For this, the number by which the
boot ROM knows a firmware is cleared before anything else and written last, when
all the rest is in the flash and compared (#111).

**Not with a debug probe connected** to the same controller (J1401, J1504 or
J1603): both would drive the lines. The supervisor's SWD pins are only
outputs during the command.

`make -C tools/supervisor/test` runs it against a model of the chip, and cuts
it off at every sector; `make -C tools/swd/test` cuts the power at every erase
and every page. The [simulation of the whole computer](../../tools/system) runs
it with the real start-up sequence, for each of the three controllers.

## Launcher and direct RAM load (#97)

The supervisor loads programs from the SD card straight into the C64's RAM
through U1401, and serves the C64-side launcher
([../launcher/README.md](../launcher/README.md)). The design is the comment
on #97 ("Design proposal: bulk load over I2C into U1401's RAM"). The logic
is plain C (`launch.c`, `u1401_load.c`); `make -C tools/supervisor/test`
runs it against a model of U1401, a model of the C64's reset and boot, a
stand-in for the launcher and a FAT RAM disk with folders, `.prg`, `.d64`,
`.t64` and `.tap` files.

**Run flow.** For `run`, for the launcher's `RUN` and `LOAD`, and for the
launcher itself:

1. The file is read from the card into a 64 KB buffer, with the card's
   lock (`c64sd_lock.h`) held for the whole read.
2. The supervisor asks for a soft reset (#88) and sends the file to U1401's
   staging buffer while the C64 resets and boots, one 256-byte chunk per
   pass of the main loop (about 6.5 ms at 400 kHz).
3. Once the start-up is back in `running`, it sends COMMIT with the start
   mode: BASIC (`RUN`) for a file at `$0801`, autostart (Return only) for a
   file that covers part of the vectors at `$0300` to `$0333`, `SYS 49152`
   for the launcher, otherwise none (`LOAD`, or a file elsewhere). If the
   file comes from a `.d64`, that image goes into the virtual drive just
   before (see "The disk of a program" below).
4. U1401 waits for READY, copies, starts the program and reports
   COMMITTED. The supervisor gives up after 8 s.

A reset from outside (user port, serial bus, cartridge) ends the run in
each of these steps ("RESET BEFORE LOAD"): the supervisor sends ABORT, so
that U1401 does not write the program at the READY of the C64 that has
started again (#336). So do a press of the reset button, also a short one,
and the commands `reset` and `cold` (#405); the launcher still starts when a
press of 2 s or more is released. If
something outside holds `~RESET` low after the reset of step 2, the run
ends 2 s after the file is sent ("RESET HELD LOW", #368).

A missing file, a card error or a link error leaves the C64 untouched at
READY, and is logged and kept as the last error (`status`). A transfer to
U1401 that hangs is given up after 25 ms and the bus is freed, as in
[Controllers over I2C](#controllers-over-i2c-229-52-53); U1401 drops the
block that was cut off, and the next load can start at once. The launcher
is started with the program padded with zeros up to `$CF0F`, which clears
an old answer and an old `LNCH` that an earlier run left in RAM.

**The disk of a program (#99).** With the [virtual drive](#virtual-drive) in
the build, a program that is started from a `.d64` image finds that image in the
drive, as if `CD:` had been sent for it. So a game can load its other files, and
the swap key puts in its next disk. This goes for `RUN` and `LOAD` in the
launcher, and for `run <image> <file>` and `load <image> <file>` on the serial
console. The image is the one that was opened to pick the file.

- **The program itself** still goes straight into RAM, not over the serial bus.
- **When:** after `~RESET` is high again and before COMMIT. Earlier, the drive's
  own reset could come in the middle, and the drive would say
  `74,DRIVE NOT READY` until the copy is done. Later, the program might already
  be running. From this moment on, any access to the drive waits until the image
  is there, so the program cannot see the old disk. The copy takes about 0.1 s,
  in steps between the other work of the main loop. It does not compete with the
  load for the card: the program has been read completely before the reset.
- **Device number:** U1401 writes 8 to `$BA`, the KERNAL's last device, with each
  load. Programs on several disks read it to load the rest from the same drive.
  If the virtual drive has another number, the disk still goes in, but the
  program is told 8; an event line says so. COMMIT has no field for the number,
  so this needs a change of the protocol with U1401. Until then, use `drive 8`
  for such programs.
- **Other files:** for a `.prg` on the card, a `.t64` or a `.tap`, the drive keeps
  its disk. They do not say which disk they belong to, and the user may have put
  one in for them with `CD:`. Starting the launcher itself changes nothing either.
- **The image cannot be used** (the card was pulled out, or it cannot be read):
  the program starts all the same, and the event line says why, for example
  `drive insert status=74 device=8 disk=`. The drive then has what it has after a
  `CD:` that failed (see [Status](#status)), mostly the disk from before; its name
  is in the event line.
- **If the start fails** before COMMIT, the drive keeps its disk. If it fails
  later, the new disk is in.
- **Status and folder:** the command channel gives `73`, as after any reset, and
  the current folder for `CD:` stays.
- **`drive off`:** the disk goes in, but the drive does not answer until it is
  switched on again with `drive <n>`.
- **A real drive with the same number** answers at the same time as the virtual
  one, as two real drives with one number do. Use `drive off`, or another number
  for one of them. The program is told 8 in any case, so it then loads from the
  real drive 8 if there is one.
- **A build without the virtual drive** does none of this. `$BA` is 8 there too.

**Hotkey.** The reset button released after 2 to 5 s starts the launcher.
The press itself already gave the soft reset of #88; the launcher's own
reset follows once the C64 is back in `running`, if that is within 2 s
(#368). Held for 5 s, the press is
a cold reset instead and the launcher does not start.

On the USB keyboard (#12) the hotkey is **Alt + F12** (either Alt key). It
starts the launcher at once. Neither key gives a C64 key in #12's key
mapping, so no C64 program can see it. U1501 finds the hotkey in the
keyboard's reports and sets bit 0 of its link register `EVENTS` (0x09 at
address 0x41, #229), which stays set until the supervisor clears it.

- **Polling:** while the start-up is in `running`, `launch_step()` reads
  `EVENTS` every 50 ms. A set bit starts the launcher, and the supervisor
  clears it by writing a 1. A failed poll loses nothing. If the clear fails,
  the next poll clears the same press again without starting the launcher
  twice.
- **While `~RESET` is low** (start-up, reset button, cold reset) nothing is
  read. A press from that time starts the launcher once the C64 runs, also
  after a cold reset, and however long something outside holds the line.
- **With the reset button:** if the button's release starts the launcher
  too, it starts only once.
- **While the launcher runs,** the hotkey starts it again. During a run it
  is logged, cleared and ignored.
- **The swap key, Alt + F11,** comes the same way, as bit 1 of `EVENTS`: the
  next disk of a game on several disks, see
  [Swapping disks](#swapping-disks). It does not reset the C64, and a build
  without the virtual drive only logs it.
- **U1501 without the hotkey:** a firmware without the register reads 0xFF
  and is left alone. A build without the USB host always reads 0. Only a
  U1501 that does not answer at all (a build with `LINK=0`, no chip, or no
  firmware) counts in `keys_errors` of the `launch` status line, next to
  `usb_hotkeys`.
- **Errors in a row:** after three failed polls the supervisor asks once a
  second until a poll succeeds. A transfer on a stuck bus takes 25 ms until
  it is given up, which at every 50 ms would take half of the main loop.

**Launcher service.** While the launcher runs, the supervisor reads U1401's
status every 20 ms. A new request (`REQ_SEQ`) is read with `PEEK` and
answered as the launcher's README says: the page from `RSP_STATUS` on in
one RAW commit, then `RSP_SEQ` alone in a second. The folder is listed
with `c64media` and sorted, folders first and then by name without regard
to case; an image's files come in directory order. At most 512 entries of
a folder are kept (the title then ends in `(FIRST 512)`), and names longer
than 95 bytes are left out. Names are shown in PETSCII for the upper case
character set: letters in capitals, `_` as PETSCII's underscore, anything
else outside ASCII as `?`. The folder and the selection stay in the
supervisor, so the next start of the launcher opens where the user was.

A listing belongs to the card it was read from. When the card is taken out,
or after a disk error (a card swapped faster than the 50 ms debounce time
gives one), the card is unmounted and the next request starts it and reads
the folder again. The launcher may still show the old page then, and the
same index can be another program on the new card. So `OPEN`, `RUN` and
`LOAD` are not carried out in that case; they are answered with the new
page. If the new card does not have the folder or image, the launcher goes
to the root.

The service ends at `QUIT`, when the launcher's magic is gone, or at a
reset, also one from outside; an answer that is under way then stops.
`RUN` or `LOAD` on a `.tap` goes to the virtual Datasette (see below);
`OPEN` on one gives "TAP: USE THE DATASETTE".

**Protocol with U1401.** On the I2C link of #229 (U1401 at 0x40, block
registers 0x20 to 0x2F), little endian, as `u1401_load.h` defines it:

| Register | Access | Content |
| -------- | ------ | ------- |
| 0x20 `LOAD_CMD` | write | `01` BEGIN: session, base (2), length (3, 1 to 65536); drops an older session. `02` COMMIT: session, mode, SYS address (2), CRC-32 of the file (4). `03` ABORT: session |
| 0x21 `LOAD_DATA` | write | sequence (2), length (1, 0 = 256), the data, CRC-16 (2). Chunk n holds bytes n × 256 on; all but the last have 256 bytes |
| 0x22 `LOAD_STATUS` | read 8 | state, session, next sequence (2), error, flags, the launcher's `REQ_SEQ`, reserved |
| 0x23 `PEEK` | write, then read | write address (2) and length (1, 1 to 64), then read that many bytes of RAM |

- **CRCs:** CRC-16/CCITT-FALSE (polynomial 0x1021, start 0xFFFF) over
  sequence, length and data; CRC-32 as in Ethernet and zip.
- **States:** 0 idle, 1 receiving, 2 complete, 3 waiting for READY, 4
  committed, 5 error.
- **Errors:** 1 chunk CRC, 2 sequence, 3 range, 4 file CRC, 5 no READY
  within 5 s, 6 BASIC pointers (`TXTTAB` not `$0801` or keys in the
  buffer), 7 no chunk for 1 s while receiving, 8 command (unknown, wrong
  session, or COMMIT before every byte is in), 9 verify after the copy,
  10 the RAM was cleared before the commit was done.
  After a chunk error U1401 stays in "receiving" with the error set and
  `next` at the chunk it wants; the supervisor sends again from there, at
  most three times in a row. A complete session waits for COMMIT; it is
  not dropped after 1 s.
- **Flags:** bit 0 BASIC idle at READY now, bit 1 `REQ_SEQ` changed since
  the last status read, bit 2 the launcher's magic `LNCH` is in RAM, bit 3
  the program started (the editor took the mode's keys: the keyboard
  buffer is empty again).
- **READY** is read from the C64's RAM (cursor blinking, keyboard buffer
  empty, cursor in column 0, `READY.` on the row above), see
  [../README.md](../README.md#direct-ram-load); it counts only once it has
  gone away since BEGIN, so a load that waits for READY needs the reset
  that the run flow gives.
- **Unknown registers:** #229's target cannot NACK a byte, so a write to a
  register it does not have is ACKed, dropped and flagged in its ERROR
  register (0x07). The client does not rely on NACKs: it checks the load's
  status.
- **Modes of COMMIT:** 0 RAW (copy at once, nothing else; for the
  mailbox), 1 none, 2 BASIC, 3 SYS, 4 autostart, as in the design's table.
  Modes 1 to 4 wait for READY.

The status is read every 16 chunks and after the last one. U1401's link
handler runs in an interrupt and only records a COMMIT; its main loop
checks the CRC-32 and copies, so a RAW commit reads WAITING for a moment
before COMMITTED (the client reads the status every 1 ms, for at most
50 ms).

**What is missing.** U1401's side is `libraries/Compact64Load` (#97), on
#229's target; `make -C tools/load/test` runs it against this client. The
I2C timings have not been measured (#229). Nothing of this has run on a
board.

## Virtual Datasette (#100)

The supervisor plays `.tap` images from the SD card into the cassette
port with the Compact64Tape library of #101
([../libraries/Compact64Tape](../libraries/Compact64Tape)): GPIO24
`CASS_RD` and GPIO25 `CASS_SENSE` open drain (low only), GPIO26
`CASS_MOTOR` as an input (low = motor on), GPIO27 `CASS_WRT` unused, as in
the main board README's pin table (`pins.h` names them, and `tape_hw.cpp`
checks the library's pin numbers against it). The deck takes one state
machine of PIO2 (the start-up's edge counter is on PIO0), one DMA channel
with its interrupt on `DMA_IRQ_1` of core 0, one spin lock and 24 KB of
RAM for its ring of 1024 edges. The logic is plain C (`tape.c`);
`make -C tools/supervisor/test` runs it on the PIO model and the KERNAL
loader model of `tools/tape/test`, with the images on a FAT RAM disk.

**Starting a tape.** The launcher's `RUN` (Return) or `LOAD` (L) on a
`.tap`, or `run`/`load` of a `.tap` over USB:

1. The tape goes into the deck, rewound and stopped (an error, for
   example a damaged file, is shown by the launcher, which goes on).
2. A soft reset; at READY, U1401 writes `LOAD`, Return (and for `RUN`
   also `RUN`, Return, as Shift+RUN/STOP types) into the keyboard buffer
   at `$0277` in a commit of mode none, then their number into `NDX`
   (`$C6`) in a RAW write of its own.
3. Once the C64 has taken `LOAD` and Return (`NDX` went down by five,
   read with `PEEK` every 20 ms), the supervisor presses PLAY. BASIC's
   `LOAD` is then waiting at "PRESS PLAY ON TAPE"; `RUN` stays in the
   buffer until the load is done.

PLAY is pressed only after `LOAD` because the KERNAL's interrupt runs the
motor whenever PLAY is down and no tape routine is active: a tape that
plays at READY would run past its first header before `LOAD` is typed. If
the C64 does not take the keys within 3 s ("LOAD NOT TYPED") or is reset
first ("RESET BEFORE LOAD", "RESET BEFORE PLAY"), PLAY is not pressed and
the tape stays in the deck. This also holds for a reset from the user port,
the serial bus or a cartridge (#336), and for one that begins and ends
while the supervisor waits for the card, which `sd_service()` reports to
the launcher service and the Datasette.

`tape <path>` puts a tape in and presses PLAY at once, for a C64 that
already shows "PRESS PLAY ON TAPE" (type `LOAD` first, as with a real
Datasette).

**While it plays.** The image stays open and the deck reads it from the
main loop, at most 256 edges per pass. Every read holds the card's lock:
`tape` and PLAY wait for it at most 200 ms, the main loop only tries and
comes back at the next pass (the ring holds at least 0.2 s of the fastest
turbo tape). When the card is taken out the tape comes out first. The
tape stops at its end (PLAY comes up, as on a Datasette), and when the C64
is switched off or faults; a soft reset keeps PLAY down.

**Flash writes (#243).** Erasing a 4 KB sector of the supervisor's flash
keeps the interrupts of core 0 off for up to 400 ms, and with them the
DMA interrupt that hands the ring to the DMA. `tape_hw_flash_wait()` is
the rule: it polls the deck until it plays on by itself for the write's
worst case (`SV_TAPE_ERASE_US`, 400 ms, or `SV_TAPE_PROGRAM_US`, 3 ms,
plus 15 ms), feeding the watchdog, and gives up after 1.2 s.
`flash_begin()` (`hw.cpp`) calls it before the erase and before each page,
and does not write when it returns false.

The main loop does not wait for this. A settings save asks
`tape_hw_flash_ok()` first, and if the tape is in the way it is done later
(`ok later=tape`), at the first pass of the main loop that finds enough
time. A KERNAL tape gives such a moment right after each handover of the
ring; a turbo tape never does for an erase, so the save then happens when
the tape is stopped or has ended.

## USB serial commands

| Command | Answer |
| ------- | ------ |
| `status` | state, error code, standard, the last `PHI0` and `PHI2` counts (per 10 ms), soft, cold and external resets, restarts after power dips, why the supervisor started (`boot=`), the settings copy in use (`settings_slot`, `settings_seq`), USB lines dropped; then a `status u301` line: the build ID of the embedded `u301.bin`, `CDONE` now, the result and time of the last attempt, the failed attempts of the last load, and loads and failures since start |
| `log` | the last 32 event lines (the start-up runs before a terminal is open), then `end` |
| `reset` | soft reset while running, or while something outside holds `~RESET` |
| `restart` | everything off, then a new start-up |
| `pal`, `ntsc` | the standard for the next start-up, kept in flash; a setting on the SD card comes first |
| `cold` | cold reset while running: the soft reset, and U1401 clears the RAM |
| `roms` | how the last `roms write` went |
| `roms write [folder]` | writes the ROM images from the SD card (`/roms` without a folder) into U1401's EEPROM; **switches the C64 off and on again**. See [ROM images from the SD card](#rom-images-from-the-sd-card-52) |
| `firmware` | how the last `firmware write` went |
| `firmware write u1401\|cia1\|cia2 [file]` | writes that controller's firmware from the SD card (`/firmware/<unit>.bin` without a file); **switches the C64 off and on again**. See [Controller firmware from the SD card](#controller-firmware-from-the-sd-card-343) |
| `launch` | start the launcher (as the reset button released after 2 to 5 s) |
| `run <path>`, `load <path>` | a `.prg` on the card straight into RAM, run or only loaded; `run <image> <file>` for a file in a `.d64` or `.t64`, by name in any case. The image ends at the first `.d64` or `.t64` before a space; without a file name the answer is an error. A `.tap` goes to the Datasette, with `LOAD` (and `RUN`) typed |
| `tape <path>` | put the `.tap` into the Datasette and press PLAY (the C64 must be running) |
| `tape play`, `tape stop`, `tape eject` | press PLAY, press STOP, take the tape out |
| `tape status` | state, file, counter, position, motor, `CASS_SENSE`, end, underruns, missed card locks, flash writes allowed and refused, last error |
| `drive` | with `SV_DRIVE=1`: the drive's device number, mode, counters (ATN, bytes in and out, EOI, frame errors, aborts, resets) and `gap_max_us` |
| `drive <4-30>`, `drive off` | device number, or the drive switched off; kept in flash |
| `drive swap` | the next disk of a game on several disks, as Alt + F11 on the USB keyboard, see [Swapping disks](#swapping-disks). An event line says which disk is in, or why not |
| `drive mode dos`, `drive mode 1541` | the drive's own DOS (default), or the emulated 1541 with the drive's ROM from the card; kept in flash. See [The emulated 1541](#the-emulated-1541-408) |
| `drive insert <path>` | puts a `.d64` from the card into the drive, as if by hand; the way to change disks for the emulated 1541, which has no `CD:` |
| `drive bench` | the time of a bus step and of the DOS's OPEN of "$" and of a file |
| `controllers`, `controllers <list>` | asks all controllers, or those in the list (`u1401`, `cia1`, `cia2`, with commas), the questions of the start-up over the I2C link, at any time and whatever the `RUN` lines are; for the bench |
| `controllers clear` | only in `held` and `fault`: has U1401 clear its RAM and prints how long that took; for the bench (`cold` is the normal way) |
| `usb`, `usb on`, `usb off [force]` | the SD card as a USB drive for the PC; `usb on` switches the C64 off, see [SD card as a USB drive](#sd-card-as-a-usb-drive-96) |
| `bringup ...` | the bring-up options, see Bring-up options |

`status` also prints a `launch` line: the service's state, the folder and
image the launcher shows, the selection, runs, failures, requests, whether
the card is mounted, and the last error, and the `tape status` line.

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

## Virtual drive

Issue #99, level 1: the supervisor acts as a disk drive on the serial bus
with the plain KERNAL protocol, as SD2IEC does. No fast loaders yet. It is
built only with `SV_DRIVE=1`: `firmware/build.sh supervisor-drive`. The
default build, `supervisor`, leaves it out until it has run with a real C64
or on the Compact 64 board. It has run on a WeAct board on the bench, with a
second board playing the C64 (results in #239); the host test runs it
against a model of the C64.

### What it does

- **Bus (`iec.c`):** answers ATN within 1 ms, takes LISTEN, TALK,
  UNLISTEN, UNTALK and the secondary addresses ($60 data, $E0 CLOSE, $F0
  OPEN), receives and sends bytes with the handshake and EOI, and takes the
  CLK line over from the C64 when it becomes the talker (turnaround). ATN
  stops whatever it is doing, also in the middle of a byte; a byte cut off
  that way is sent again. Under a LISTEN or TALK for another device it
  acknowledges that byte and then lets go of the bus until ATN ends, as the
  1541 does, so a LOAD from a device number that nobody has gives `DEVICE
  NOT PRESENT`.
- **DOS (`dos.c`):** channels 0 to 15. LOAD"$" (also "$0", "$:pattern")
  makes the directory listing as a BASIC program, as a 1541 does. LOAD of a
  file by name with the 1541's patterns (`*` for the rest of the name, `?`
  for one character, an optional `0:` and `,P`, `,S`, `,U` for the type);
  LOAD"*" loads the file loaded last, or the first PRG file; LOAD":*" and
  LOAD"0:*" always load the first PRG file. LOAD"$/" lists the SD card, see
  [Images from the SD card](#images-from-the-sd-card). Files opened on
  channels 2 to 14 can be read with GET# and INPUT#.
- **Command channel 15:** the status message, read once, then
  `00, OK,00,00`. At power-on and after a reset of the drive:
  `73,COMPACT 64 DOS V0.1,00,00`. `62,FILE NOT FOUND,00,00`,
  `31,SYNTAX ERROR,00,00`, `74,DRIVE NOT READY,00,00` (no image) and
  `26,WRITE PROTECT ON,00,00`, and those of [Saving](#saving). Commands: `S`,
  `R`, `V`, `N` (see there), `I`, `UI` or `UJ` (reset),
  `U0>` + `CHR$(n)` (device number 4 to 30), `CD:name` (another
  image or folder on the SD card, see
  [Images from the SD card](#images-from-the-sd-card)).
- **Writing:** SAVE, `PRINT#` to files, and the commands that change a disk,
  for images from the SD card. See [Saving](#saving).
- **Device number:** 8 by default, kept in the settings in flash. The USB
  command `drive <n>` changes and stores it, `drive off` switches the drive
  off: it then does not answer at all, as a drive that is switched off.
  `U0>` changes it until the next power-up, as on a 1541.
- **Reset:** a low `~RESET` (GPIO1) resets the drive, as on a 1541: the
  channels close and the status is `73` again. The image stays, and so does
  a device number set with `U0>` or `drive <n>`. That is a choice: a 1541
  goes back to its jumpered number at reset, but here the number has no
  jumper, and a reset of the C64 should not move the drive away from the
  number the user gave it.
- **Short reset pulses:** core 1 can be away from its loop for a while, in a
  call of the DOS (`gap_max_us` was 78 to 93 us on the bench, #239), and a
  pulse that is over by then still resets the drive.
  - **How:** core 1 reads the latch of GPIO1's falling edge (#373) in every
    pass, before the level. The RP2350 has one latch for both cores (only
    the interrupt enables are separate), and core 0 clears it, up to about
    20 ms later. So core 1 never clears it, and core 0 counts the edges that
    it has cleared. Latch plus count goes up once per edge, at the edge
    (`drive_reset.h`, with the order of the accesses).
  - **Why not only a word from core 0:** the drive would then reset up to
    20 ms late. The KERNAL tests the RAM first and is not back on the bus by
    then, but a cartridge can be, and the late reset would end its transfer.
    The host test shows this when the latch is left out.
  - **The supervisor's own pulses** last 500 ms: the drive finds them by the
    level, and the count that follows is not a second reset.
  - **Another edge before core 0 has cleared the latch** is found by the
    level only. That is within about 20 ms of a reset, as with a bouncing
    button, and the drive has been reset already.
  - **During a flash write** the drive lets go of the bus at once and resets
    when the write is over (an erase takes about 45 ms, at most 400 ms).
  - **A reset in the middle of a `CD:`:** core 0 finishes that `CD:`, and the
    disk then changes. Until then the drive has no disk, and a LOAD gives
    `74,DRIVE NOT READY`. A new `CD:` waits for the old one and then runs.

### Timing

From the timing chart of the Commodore 64 Programmer's Reference Guide
(chapter 6, serial bus), with the KERNAL's own timeouts (the routines from
$ED09 to $EE13) and Jim Butterfield's description in Compute! 38 (July
1983). The values are in `iec_timing_default` in `iec.c`:

| Time | Chart | Here | Note |
| ---- | ----- | ---- | ---- |
| ATN response Tat | 1000 us max | the next loop pass | a few us |
| Bit setup Ts (talker) | 20 us min, 70 typ | 70 us | |
| Bit valid Tv (talker) | 20 us min; 60 us for a device as talker | 70 us | the C64 can be 40 us late through a bad line |
| Between bytes Tbb | 100 us min | 100 us | |
| Non-EOI response Tne | 40 us typ, 200 max | 40 us | |
| Turnaround Ttk, Tda | 20 to 100 us; 80 us min | 30 us, 100 us | |
| EOI timeout Tye (listener) | 200 us min, 250 typ | 250 us | the KERNAL waits 256 cycles |
| EOI acknowledge Tei | 60 us min | 80 us | |
| Frame handshake Tf | 1000 us max | at once | the DOS gets the byte one loop pass later, after the handshake is out |

With these, a file loads at about 760 bytes per second in the host test
(LOAD"GAME", 5000 bytes in 6.6 s); a real 1541 manages about 400.

### Core 1, not PIO

The bus runs in a polled loop of its own on core 1 (`loop1()` in
`drive.cpp`), without interrupts. Core 0 keeps the start-up and watch loop
and USB serial, and gets the SD card later (#96), which can block for
milliseconds: too slow for an ATN answer within 1 ms or a C64 bit that is
valid for only 20 us. PIO is not needed for this protocol: the host test
shows the device still works when it looks at the bus only every 20 us,
through the C64's bad lines and with the C64's shortest bits, and a pass of
the loop is a few dozen instructions when no byte is complete (`drive
bench` measures it on the board). PIO would only help with the
sub-microsecond timing of fast loaders, a later level of #99, and the
protocol's timeouts and turnaround would then be split between PIO programs
and the CPU. GPIO8 to GPIO12 are in one PIO window for that later step.

The budget therefore is: no single call of `iec_step()` may take more than
about 20 us, longer than that only where the bus waits for the device. The
DOS's work happens in those calls: the OPEN of a file (a directory search)
and the directory listing (up to 19 sectors) when the C64 sends UNLISTEN,
and a sector at the end of each 254 bytes of a file. That holds if the
image's `read_sector` returns within about 100 us, which an image in RAM
does: a `.d64` is 171 KB, and the RP2354B has 520 KB. So the SD card code
(#96) copies the image into RAM when it mounts it. What a `SAVE` changes goes to
the card by core 0, see [Saving](#saving).

The bus loop (`loop1()` and the bus layer in `iec.c`) runs from RAM, not
from flash: core 0's code and data share the XIP cache, and a miss costs
about 0.3 to 0.5 us, which a loop with a 20 us budget should not depend
on. The DOS stays in flash, as it runs only at byte boundaries while the
device holds CLK or DATA.

At the end of each byte the device releases DATA, and only a low DATA from
3 us after that release counts as the listener's acknowledge: the line
rises through the 1k pull-ups into the cable, so a read straight after the
release can still see the device's own pull.

On the board, `drive` shows `gap_max_us`, the longest time between two
calls on core 1, and `drive bench` times a call and the two DOS calls on
core 0, for the bench. `gap_max_us` should be read with USB traffic
running as well.

### Image source

`d64.h` defines the image as a `vd_image_t` with a `read_sector` function
and a `write_sector` function (NULL if it is read-only). The drive starts with a demo disk made on
the fly: `COMPACT 64 DEMO` with one program, `HELLO`
(`10 PRINT"HELLO FROM COMPACT 64"`). It stays until the first `CD:` that
puts in an image from the SD card, or a program is started from one.

The rules between the cores are in `drive.h`:

- **Core 1 never touches the SD card.** Everything that needs the card
  runs on core 0, under the SD card lock of Compact64Sd (`c64sd_lock()`,
  #96), which the USB mass storage and the Datasette share.
- **Handing over an image:** `drive_set_image(img, timeout_ms)` on core 0
  waits until core 1 has switched to the new image between two bus steps.
  Only when it returns true may core 0 free or overwrite the old one.
- **LOAD"$/":** goes the same way: core 1 asks, and core 0 reads the folder in
  steps and makes the listing in a buffer of its own, which core 1 then sends.
  The image and the files opened on it stay. Core 0 writes that buffer only
  for the next `$/`, and core 1 closes the channel that reads it before it
  asks. One request is under way at a time; a second one waits.
- **Writing:** while core 0 has a job that changes the disk, core 1 leaves the image
  alone. At other times core 1 may write into its free sectors.
- **`CD:name`:** the DOS lets go of the image at once, so that nothing on
  core 1 reads it any more, and asks core 0 with a sequence number.
  `drive_poll()` in core 0's main loop calls the mounter (`drive_card.c`),
  registered with `drive_set_mounter()`, again and again while it
  returns "busy", so that a copy of 171 KB from the card can be split into
  steps of a few milliseconds (the watchdog, the rail watch and USB need
  the loop). The mounter answers with the image to go on with: the new one,
  or after a failure the old one if it is still intact. Meanwhile the bus
  goes on (ATN is answered), and the command channel and any file opened
  in the meantime, such as LOAD"*" straight after `CD:`, hold CLK until the
  answer is there; the C64 waits for that without a timeout. The status is
  then `00, OK` or the reason of the failure. A second `CD:` while one is
  pending is ignored. Without a mounter, `CD:` is a syntax error.

### Images from the SD card

`drive_card.c` is the mounter: it reads `.d64` images through Compact64Sd
(#96) into RAM, and core 1 only uses the copy.

| Command | What it does |
| ------- | ------------ |
| `CD:NAME.D64` | puts this image into the drive |
| `CD:GAMES` | changes the folder; the disk stays in the drive |
| `CD:GAMES/NAME.D64` | an image in a folder; the current folder stays |
| `CD:/`, `CD:/GAMES` | from the root |
| `CD:..`, `CD:` and the left arrow | up one folder |
| `CD:G*` | the first folder or `.d64` file that matches; `*` and `?` as on a 1541, in the last part only |

`CD/` works as `CD:` does. Upper and lower case are the same. A command has
room for 37 characters of name; a longer name needs a pattern.

From BASIC: `OPEN 15,8,15,"CD:GAMES/NAME.D64":CLOSE 15`, then `LOAD"$",8`.

**The folders on the card:** `LOAD"$/",8` and then `LIST` shows the current
folder. `LOAD"$",8` still shows the disk in the drive.

| Name | What it lists |
| ---- | ------------- |
| `$/` | the current folder |
| `$/GAMES`, `$/GAMES/RPG` | a folder in it |
| `$//`, `$//GAMES` | from the root |
| `$/..` | the folder above |
| `$/G*`, `$/GAMES/G*` | only the folders and images that match |

What follows `$/` is a name as after `CD:`. `$/:G*` and `$/GAMES/:G*`, as
SD2IEC and CMD drives write it, work too. The disk in the drive, its open
files and the current folder stay.

```
0 "GAMES           " SD 2A
0    "RPG"              DIR
689  "ELITE.D64"        PRG
689  "MANIAC MANSION (SIDE 1).D64" PRG
0 BLOCKS FREE.
```

- **Entries:** folders (`DIR`) and `.d64` files (`PRG`, as SD2IEC shows them),
  in the order of the card. Other files are left out, as `CD:` cannot use them.
- **Names:** each one works as it is after `CD:`. So up to 37 characters are
  shown, more than the 16 of a disk. A longer name appears as its short name on
  the card (`MANIAC~1.D64`), as on SD2IEC. The C64 shows `~` as the pi sign and
  `CD:` takes that for it. A letter that the C64 does not have is `?`, which
  matches it.
- **Difference from SD2IEC:** there, `$` lists the card until an image is
  mounted, and `CD:` with the left arrow takes the image out. Here the disk stays
  in the drive when the folder changes, so the card has a name of its own.
- **Limit:** the listing has 8 KB, about 190 entries with long names. If there
  are more, the last line says how many (`111 MORE NOT LISTED.`); a pattern
  shows them.
- **Errors:** the same status as `CD:` gives, and `FILE NOT FOUND` for the LOAD.
- **Blocks free** is 0: the free space of the card does not fit there.

#### Swapping disks

For a game on several disks: **Alt + F11** on the USB keyboard, or `drive swap`
on the serial console, puts the next disk of the set into the drive. Press it
when the game asks for the disk. In the host test the new disk is in after
about 0.11 s.

- **Which disk is next:** the `.d64` files in the folder of the disk that is in,
  whose names differ from its name only in numbers, and in letters from A to H
  that stand alone or at the end. They come in the order of the numbers and
  letters, and after the last one the first one again.

  | In the drive | Next |
  | ------------ | ---- |
  | `Quest (Disk 1).d64` | `Quest (Disk 2).d64` |
  | `Duo side B.d64`, and there is no C | `Duo side A.d64` |
  | `Flip1b.d64` | `Flip2a.d64` |

- **Why by name and not by a list:** SD2IEC has a text file with the images
  (`AUTOSWAP.LST`), which somebody has to write for each game. Images of one game
  are mostly named like this already, so nothing has to be prepared, and the
  other games in the folder are not in the way. Games whose names differ only
  in a number (`1942`, `1943`) count as a set too; that matters only if the key
  is pressed. Sets with other names need `CD:`.
- **During a transfer** the swap waits: until no file is open, or, as some
  programs leave files open, until the bus has been quiet for 1 s. So a LOAD
  always comes to its end. A file that is open for writing always holds it up. Another press while one waits is ignored; during the
  copy it counts, so two presses go two disks further.
- **What the program sees:** nothing at the moment of the swap, and the new
  disk at its next access: the directory, the disk name and the ID come from
  the new image, and LOAD"*" loads its first program. An access during the copy
  waits for the new disk.
- **Files still open** on the old disk end: reading one gives no more data, and
  the status is `29,DISK ID MISMATCH`, as when a 1541 finds another disk.
- **Not there:** the write-protect signal, which changes on a real drive while
  the disk is taken out. Programs can see it only with code of their own in the
  drive or by reading the drive's memory, which this level of the drive does not
  have.
- **Feedback:** ACT lights for about 0.6 s after a swap, and only for a moment
  if the disk stays. The event line is `drive swap status=0 disk=/GAMES/Quest (Disk 2).d64`.
- **A damaged image is left out,** and the one after it goes in, so that the
  later disks can still be reached. That goes for a `.d64` file with a wrong size
  or without a valid BAM (71), and for one that the card cannot read (20). Each
  gives an event line, `drive swap skips status=71 disk=/GAMES/Quest (Disk 2).d64`.
  The search goes at most once around the set.
- **The old disk stays** if there is no other disk of the set (status 62 in the
  event line), none that is good (71 or 20), no card (74), or the disk in the
  drive is not from the card. The command channel does not change. If the card
  is taken out during the copy, there is no disk, and the next press tries the
  same one again.
- **`CD:` from the program** during a swap comes after it, so the program's
  disk is in at the end. **A reset** of the C64 drops a swap that still waits; one
  that is being copied goes on.
- **No `CD:` is needed** for a game that was started from its `.d64` image: that
  disk is in the drive, see "The disk of a program" in
  [Launcher](#launcher-and-direct-ram-load-97).

#### Status of `CD:`

The status on the command channel:

| Status | When | Disk in the drive afterwards |
| ------ | ---- | ---------------------------- |
| `00, OK` | new image, or folder changed | the new one, or as before |
| `62,FILE NOT FOUND` | no such file or folder | as before |
| `64,FILE TYPE MISMATCH` | not a `.d64` file | as before |
| `71,DIR ERROR` | a `.d64` file with a wrong size or without a valid BAM | as before |
| `74,DRIVE NOT READY` | no card, or a card or file system that cannot be read | as before |
| `74,DRIVE NOT READY` | card taken out while the image was copied | none |
| `20,READ ERROR` | the card is in but gives errors | none if it was during the copy, else as before |

- **One image in RAM:** images have 35, 40 or 42 tracks, with or without an
  error table (which only matters for writing), so the buffer has 205,312 bytes. Two do
  not fit next to the launcher (#97) and the rest. A new image is opened
  and checked while the old one is still there; the copy then overwrites
  the old one. If the copy fails, the drive has no disk until the next
  `CD:`.
- **Card taken out later:** the image in RAM stays usable. Another card
  starts at its root folder.
- **In steps:** each pass of the main loop does one step: start the card,
  look at 8 folder entries, open and check the image, or copy 4 KB. In the
  host test a step takes at most about 4 ms of card time, and a 35-track
  image is there after about 0.1 s. Only the start of a card, once after it
  is put in, takes longer, up to 1 s by the specification. The main loop
  waits for it, but the waits call `sd_service()`, which feeds the watchdog
  and runs the state machine while the C64 runs. The rail watch is an
  interrupt and goes on anyway. A reset can begin and end within such a
  wait; the launcher service is told, and then writes no answer into the
  RAM of the C64 that has started again.
- **Stacks:** with the drive, each core has 8 KB (`core1_separate_stack` in
  `drive.cpp`), as FatFs needs about 2.9 KB on core 0.

`drive` also prints the disk, the folder and whether the card is mounted, and how
many files were `saved` and `lost` since power-on.

### Saving

`SAVE"NAME",8` and files opened for writing go into the `.d64` image on the SD
card, in the same file. Nothing has to be switched on, and nothing is written
back later: when the CLOSE at the end of a `SAVE` is over, the file is on the
card, or the status tells why not. This has run in the host tests and in the
simulation of the computer, on models of the SD card, and not on a board yet.

| From BASIC | What it does |
| ---------- | ------------ |
| `SAVE"NAME",8` | a new PRG file |
| `SAVE"@:NAME",8` | the same, and replaces a file with this name |
| `OPEN 2,8,2,"NAME,S,W"` | a new file for `PRINT#`; `S`, `P` or `U`. `"@:NAME,S,W"` replaces one |
| `OPEN 2,8,2,"NAME,S,A"` | goes on at the end of a file |
| `OPEN 15,8,15,"S:NAME"` | deletes files; patterns and several names, `"S:OLD*,TEST"`, work |
| `"R:NEW=OLD"` | renames a file |
| `"V"` | makes the BAM again from the files, and removes files without an end |
| `"N:NAME,ID"`, `"N:NAME"` | empties the disk; without an ID it keeps the old one. The contents of the sectors stay on the card, as nothing is formatted |

The sectors of a file lie as a 1541 lays them out (from the track next to 18
outwards, 10 apart, the directory 3 apart). A file that gets no data has one
carriage return, as on a 1541. Names are cut to 16 characters.

**Not there:** relative files (`64`), `C` (copy, `31`), commands that write
sectors or drive memory (`U2`, `B-W`, `B-A`, `M-W`, `31`), new files on tracks above 35, and
images other than `.d64`. An image of 40 or 42 tracks gets new sectors on tracks 1 to 35.
What is above stays as it is, but for the last sector of a file there that is added to.
Writing works only in the image in the drive: a folder of the card before the name, as in
`"S/GAMES/:NAME"`, is refused (`30`).

**Look at the status after a `SAVE`.** As with a 1541, BASIC does not show an
error of the drive. ACT blinks at 2 Hz until the status is read or the next command
is good.

| Status | Why | What to do |
| ------ | --- | ---------- |
| `25,WRITE ERROR` | the card did not take the data, or did not keep it: each block is read back | `I`, then save again; then another card |
| `26,WRITE PROTECT ON` | the demo disk; a file with the read-only attribute; a card that protects itself (microSD cards have no switch); an image whose error table marks bad sectors; a locked file; `V` on a GEOS disk | |
| `29,DISK ID MISMATCH` | the image on the card is not the one in the drive any more: changed on a PC, or another card | `I` reads the image again |
| `30` to `34,SYNTAX ERROR` | the command, its length (`32`), a pattern in a new name (`33`), no name (`34`) | |
| `60,WRITE FILE OPEN` | the file is open already; also for reading a file without an end (`*PRG` in the directory), as on a 1541 | `V` removes such a file; `,M` after the name reads it |
| `61,FILE NOT OPEN` | data for a channel without a file for writing | |
| `63,FILE EXISTS` | | `@:`, or another name |
| `64,FILE TYPE MISMATCH` | the file there has another type | |
| `70,NO CHANNEL` | a second append at the same time | |
| `71,DIR ERROR` | the image is damaged: see below | `V`, or a PC |
| `72,DISK FULL` | no free sector, or 144 files. A file that does not fit is not kept in part | |
| `74,DRIVE NOT READY` | no card, or taken out during the write | put it in, `I`, save again |

If a file cannot be written, the drive lets go of the bus at the first byte, as a
1541 does, and `ST` is then negative.

#### What a loss of power can do

Nothing is on the card before the CLOSE. Then the blocks go to the card one
after the other, in an order in which each step leaves a disk that works: the
data into free sectors, the BAM with these sectors taken, the directory entry, and
then the BAM without the sectors of a file that was replaced. The blocks go
straight into the place that the image has on the card. So the card's file
system is not written at all, neither the FAT nor the file's size or date
(which therefore does not change), and cannot be damaged by a cut.

| What happens | The file that was being saved | The other files |
| ------------ | ----------------------------- | --------------- |
| Power or card gone before the CLOSE | not there; with `@:` the old one; an append is missing | as before |
| ... during the CLOSE | whole or not there; with `@:` the old one or the new one, whole; an append is whole or missing | as before. Sectors can be marked as taken that no file has: `V` frees them. After an append the directory can show too few blocks |
| ... during `S` with several files | some are deleted and some not | as before |
| ... during `N` | | the old disk, or an empty one that needs `V` |
| The C64 is reset or switched off before the CLOSE, or the program never closes the file | not there; with `@:` the old one. A 1541 leaves a file marked `*` | as before |
| ... during the CLOSE | the write goes on and the file is there. If it fails, the status says so after the reset | as before |
| `CD:`, `UI`, `UJ`, `N`, `I` after an error of the card, `drive off`, `drive <n>`, or a program from the launcher before the CLOSE | not there, as after a reset | as before |
| ... during the CLOSE | the write ends first, then the rest happens | as before |
| The swap key with a file open for writing | the swap waits for the CLOSE | as before |
| `usb on` during the CLOSE | the PC gets the card after the write | as before |

This counts on a card that writes a block of 512 bytes whole or not at all, and that
keeps what it has given back once. Cards are not obliged to that: one that
loses power in a write can damage that block and others next to it, and no
order of writing helps then. The BAM shares its block with sector 20 of track 17.
Copies of images that matter belong on a PC.

After an error the drive shows the disk as it was before the change, while the
card may have the new one. So the drive compares the image in RAM with the one on
the card before it writes again (29 if they differ, apart from free sectors),
and `I` reads it from the card.

**Damaged images:** before each change the drive follows the chains of all files and
compares them with the BAM. If a chain leaves the disk, runs in a circle or into another
file, or a sector of a file is free in the BAM, the status is `71`, and nothing is
written. `V` repairs only a wrong BAM and files without an end. Loading from such an
image works as before.

**While the drive writes, the bus stands still,** also for other devices, as the C64 waits
with DATA held low. ATN is still answered. In the host test, with a card that answers at
once, a `SAVE` of 1200 bytes takes 0.8 s, nearly all of it on the bus.

#### How it works

- **Core 1 (`dos.c`)** takes the data and puts it into free sectors of the image in
  RAM, where nothing refers to it. Everything else is a job for core 0
  (`DOS_REQ_WRITE`): the OPEN, the CLOSE and the commands. During a job core 1 does not
  use the image, and holds DATA until the answer is there. So it never computes for longer
  than one sector takes, and ATN is answered in time.
- **Core 0 (`drive_card.c`)** asks `disk_write.c` what to write, writes it in steps of at
  most 4 blocks, and changes the directory and the BAM in RAM when all of it is on the card.
  The main loop goes on between the steps. While a rail is low, or within 1 s of it, no step
  starts (`sv_flash_write_allowed()`).
- **`disk_write.c`** has no hardware and no file system: from an image and a job it makes a
  list of sectors, in order.
- **The comparison with the card** is needed once after the card was out, a PC had it, or a write
  failed. Then the first write takes about as long as a `CD:`.

### The emulated 1541 (#408)

Level 3 of #99 is a complete, emulated 1541 that runs the drive's own ROM on
core 1 of `supervisor-drive`, in place of the DOS above. Fast loaders and copy
protections that count cycles then find the chips that they expect. The model is
[`Compact64Drive`](../libraries/Compact64Drive/src/drive1541.h): the 6502, both 6522s, and
the disk under the head as GCR, each exact to the cycle. `drive_1541.cpp` connects it to
the pins, `drive.cpp` does what core 0 asks for.

**Not tried with a ROM of Commodore's, nor on a real bus.** What has run is a ROM of our own
(`tools/drive1541/test/rom.s`), on a board without a bus
([drive-speed](../bench/README.md#drive-speed)) and in the
[system simulation](../../tools/system/README.md).

#### Real time

The drive has its own 1 MHz, as a 1541 has its own crystal. It comes from the supervisor's
clock and does not follow PHI2.

- **Inputs.** A PIO state machine samples ATN, CLK and DATA once per microsecond, and a DMA channel puts
  the samples into a ring of 256. The DMA's count is the time: cycle n of
  the drive is sample n. So the drive sees the bus of the right cycle also when core 1
  is behind. The model reads the ring by itself, including short pulses of ATN.
- **Outputs.** The model runs ahead where nobody can see it, and waits with each output until
  its cycle has come. If it is behind, the output is late; that is the only harm.
- **The ATN gate.** A 1541 pulls DATA by hardware when ATN changes. A second state machine
  does this: it chooses between two values for the outputs, one for ATN low and one for high, which core 1
  writes ahead. From the edge to the output it takes at most 8 clocks, 32 ns at 250 MHz, whatever core 1 does.

Falling behind is never hidden: core 1 then catches up and leaves out no cycle. `drive` shows

```
drive device=8 pc=.... track=18 motor=0 led=0 cycles=... behind_max_us=.. late=.. out_max_us=.. lost=0 ...
```

| | |
| - | - |
| `behind_max_us` | the most that the drive was behind when it asked for the bus |
| `late` | how often it was behind by more than 5 us |
| `out_max_us` | the most that an output came too late. Above 1 or 2, a fast loader may fail |
| `lost` | how often it was behind by more than the 212 us that the ring covers, so that it read wrong samples |

**The clock.** At 150 MHz a board does not keep up. `supervisor-drive` therefore runs at
250 MHz with 1.20 V (the limit is 1.30 V), and the flash at 83 MHz; `supervisor` stays at 150 MHz.
What else depends on the clock:

| Part | At 250 MHz |
| ---- | ---------- |
| SD card (SPI0) | 24 MHz in place of 25: above 150 MHz the Arduino core runs the peripheral clock from the USB PLL, at 48 MHz. `spi_set_baudrate()` works it out |
| U301's loader (SPI) | the same function, never above what is asked for |
| I2C | `i2c_init()` works it out from the clock |
| SWD | half a clock is `delayMicroseconds(1)`, by the timer |
| Datasette (PIO2) | words and spin-up are computed from the clock |
| Edge counter (PIO0) | counts for a time by the timer; the PIO only samples more often |
| 1 MHz of the 1541 (PIO1) | divider from the clock: 250 |
| Other waits | `busy_wait_us()`, by the timer |
| UART, ADC, PWM | not used |
| Flash | the boot ROM's divider of 3 stays: 83 MHz, below the 100 MHz that the firmware allows |

**What it takes:** PIO1 with two state machines and 4 instructions, one DMA channel, and in RAM 16 KB for
the ROM, 11 KB for the drive and its disk, and about 12 KB of code. The benchmark of the DOS mode shares the
place of the ROM, so it is refused while the emulation runs. About 39 KB stay free, 8 KB of them core 1's stack.

#### What it does as a device

- **Reset of the C64** resets the drive, also for a pulse that core 1 was too busy to see
  ([above](#virtual-drive) for the latch). The head stays where it is, as in a 1541.
- **Another disk** (launcher, swap key, `drive insert`): the light barrier is covered for 100 ms, then
  open, then covered again for 100 ms with the new disk, as by hand, so that the DOS notices. It waits while the
  head writes. With the launcher the drive stays in reset until the disk is in.
- **No image** is a drive without a disk.
- **Flash writes** of core 0 (settings) stop the whole drive, and it goes on where it was. A transfer at that moment fails.
- **Device number:** 8 to 11, as with the jumpers of a 1541. For another number it is 8, and an event line says so.
- **`drive mode`** may have to wait ([below](#the-mode-and-the-rom)).
  The image comes again from the card, as the two modes keep it differently, so the card has to be in.
- **LED:** the activity LED shows the drive's own.
- **A fault on core 1** lets go of the bus.

#### The mode and the ROM

`drive mode 1541` chooses the emulation, `drive mode dos` the DOS above (the default).
The choice is kept in flash. When the ROM is missing or wrong,
the drive stays with its own DOS and an event line says why, once after power-on
and after the command. `drive` shows both (`runs=dos set=1541`), and after `waits:` why they
still differ.

The change happens when the drive has nothing to do (`drive_mode.c`):

| To | It waits until |
| -- | -------------- |
| the 1541 | the DOS has no work on the card, no file is open for writing, and none for reading or the bus has been quiet for 1 s |
| the DOS | the motor is off, all sectors are on the card, and ATN, CLK and DATA have been high for 0.5 s |

After 10 s an event line says what it waits for. A fast loader that stays in the drive may
keep the motor on or a line low for good. Resetting the C64 then lets the change happen at once; only
sectors that the card does not have yet still count. To give those up, put in another disk.
Until the change has happened, the other `drive mode` calls it off. While the 1541 has to end its
work, settings are written to the flash later (`ok later=drive`), as that would stop the drive in the middle of it.

The ROM is not part of this project. Put it on the card, beside the
[C64's ROM images](#rom-images-from-the-sd-card-52):

| File | Size |
| ---- | ---- |
| `/roms/1541.bin` | 16384 bytes, `$C000` to `$FFFF` |
| or `/roms/1541-c000.bin` and `/roms/1541-e000.bin` | 8192 bytes each, as the drive's two chips |

If `1541.bin` is there, the other two are not looked at. `drive_rom.c` refuses
a file of another size, a half with the same byte throughout, a reset vector that does not
point into the ROM, and swapped halves.

It also makes the checksum of the drive's own test at power-on: all bytes of a half, added with
the carry, give `$C0` for the lower half and `$E0` for the upper one
([funet's notes](https://www.commodore.ca/manuals/funet/cbm/firmware/drives/new/1541/index.html), also for the 1541-II).
A ROM with another checksum is used, with a warning in the event line, as there are modified ROMs. If
yours is meant to be an original one, the file is damaged.

| Event line `drive mode 1541: ...` | What to do |
| --------------------------------- | ---------- |
| `waits, the drive's motor runs; a reset of the C64 ends that` (also `drive mode dos: ...`) | wait, or reset the C64 |
| `the ROM is good (/roms/1541.bin)` | |
| `WARNING: /roms/1541.bin is modified or damaged: checksum $12, not $C0; used anyway` | nothing for a modified ROM, else another file |
| `no ROM on the SD card: /roms/1541.bin (16384 bytes) is missing`, `/roms/1541-e000.bin is missing` | copy the file |
| `/roms/1541.bin has 32768 bytes, not 16384`, `... is the same byte throughout`, `... are swapped`, `... its reset vector is $1234` | another file |
| `no SD card`, `the SD card cannot be read (error 1)`, `the SD card is busy` | the card |

#### Saving sectors

The 1541's DOS writes single sectors when it likes, and nobody knows what they
belong to. Core 1 puts each into the image in RAM, and core 0 brings it to the
`.d64` on the card, in steps of two sectors from the main loop
(`drive_card_save()`), by the rules of [Saving](#saving): straight into the
file's place, each block read back, no change to the file system, nothing while a rail is low. In the
host test a step takes at most 2.1 ms of card time, and a single sector 0.9 ms, on a card that answers
at once. A 1541 needs at least 10 ms to write one.

**The handover (`disk_queue.c`)** has no lock, so core 1 never waits:

- Each sector has a stamp, the number of the last write to it. Core 1 sets the stamp,
  then copies the 256 bytes, and then counts `seq` up. Core 0 takes the sector with the lowest stamp
  above `done`, copies it, and looks at the stamp again. If it has changed, the copy may be
  torn: it is dropped, and the sector's turn comes later, as its new stamp is higher.
- When a copy is on the card, `done` becomes its stamp. That says at once that it and all before it
  are saved. A write that comes meanwhile has a higher stamp, so it cannot be forgotten.
- The stamps and `seq` are written only by core 1, `done` only by core 0.

**The order:** a sector goes to the card at the place of its *last* write. So when a BAM
or directory sector is on the card, everything that the DOS wrote before it is there too, except
sectors that the DOS has written once more since: those follow. The one exception is the repair
of a block whose write failed (below): it gets what is in RAM at that moment, and that can be a BAM newer
than data that still waits. If the power or the card goes a second time before that data is saved, the
card has a BAM or directory without its data. When core 0 keeps up, each
write is on the card before the next one comes, and the card then has
exactly what a real disk would have.

**The card must be the right one.** After the card was out, a PC had it, or an error, core 0 reads the
whole image on the card before the next write, and compares a hash of it with that of
what it had put there. So any change on a PC is found, also in a sector that still waits. If a
write failed, its block of two sectors may have anything in it, and only the rest must be right;
that block is then repaired first, also if the card cannot read it any more. If the image is another one, nothing is written (29).

**What can be lost:**

| What happens | What is lost |
| ------------ | ------------ |
| Power off, or the supervisor starts again | the sectors that are not on the card yet: usually none or one, more if the card was out or is slow. The image is as if the drive had been switched off a moment earlier, with the limits of the order above. A file that was being saved may be in the directory without an end (`*`), as on a 1541 |
| The C64 is reset, or switched off while the supervisor runs | nothing that the drive has written: it still goes to the card. What the 1541's DOS has only in its own RAM is lost, as in a real one |
| The card is pulled out | nothing, if it comes back: the sectors stay in RAM, and the disk is write protected until they are saved, so that programs get `26` instead of losing more. Switched off before that, they are lost |
| The card has errors | the same. It is tried again after 1 s, 2 s, and so on up to 32 s |
| The image was changed on a PC, or another card is in | nothing is written. With the right card back, it goes on. The PC's changes and the waiting sectors do not fit together: one of them has to go |
| The card is pulled out in the very moment of a write, and a PC then changes the same block of two sectors, and nothing else in the image | the PC's change to that block: it counts as damaged and is written again. A change anywhere else is found, and nothing is written |
| Another disk (launcher, swap key, `CD:`) | nothing: the new disk waits until all is saved. If that is not possible, the first request is refused and the old disk stays. The next one gives the sectors up. An event line says how many, and which block (`17/20 and the next`, which is 18/0) may be left damaged on the card by a write that failed |
| `usb on` | nothing: it waits until all is saved, but not for a card that does not take them. After a change on the PC it is as above for an image changed on a PC |

As above, all this counts on a card that writes a block whole or not at all when the power goes.
For a card that is only pulled out, a torn block is repaired when it is back. A torn block that hits
other parts of the image is seen as another image (29).

Images with errors in their error table, files with the read-only attribute and cards that protect
themselves are write protected from the start. The demo disk is not for the emulation.

**Memory:** 1.7 KB, most of it for the 802 stamps, and 0.5 KB of code in RAM for
core 1 once it is used.

`drive_1541_test.c` checks all this: the two cores in random turns at each step of the handover and as
two threads; random writes, also while core 0 uses the card, with the supply cut, the card stopped,
blocks torn and the image changed at random; a card model with errors, pulled out and swapped;
and made-up ROMs. Turns and threads on a PC do not show a missing memory barrier of the RP2350.

The system simulation runs the firmware of core 1 with a fast loader of our own (`media_drive_1541*`): it loads a
program, writes a sector that is then in the `.d64` on the card, gets another disk, and is disturbed by a
reset, a stop of core 1 and a flash write.

### Host test

`make -C tools/supervisor/test` also runs `drive_test.c`: a model of the
C64's KERNAL serial routines (LISTN, TALK, SECND, TKSA, CIOUT, ACPTR,
UNTLK, UNLSN, and LOAD, SAVE, OPEN, CLOSE on top), with their timeouts, the
C64's CPU stopped for 40 us of every 504 us by the bad lines, and the
device called every 1 us (or more, see below), against a `.d64` image in
memory. It checks:

- the power-on status, LOAD"$" line by line, also with a pattern;
- LOAD"name",8 and LOAD"name",8,1, files of one and two full sectors;
- the patterns, LOAD"*", the type suffixes, a scratched file;
- FILE NOT FOUND and its status, and MISSING FILE NAME;
- ATN in the middle of a byte while the device talks (the byte comes
  again) and while it listens;
- EOI on a 1-byte file, reading past its end;
- a device number nobody has (DEVICE NOT PRESENT), changing it with
  `U0>`, a drive switched off;
- the command channel and SAVE on the read-only image;
- `CD:` with a mounter that answers 50 ms later: the status and LOAD"*"
  wait for it, a failed `CD:` gives `62`, the bus answers other devices
  meanwhile, and no sector of the old image is read while it is pending;
- a DATA line that rises 2 us late after the device releases it, and a
  byte that the C64 does not acknowledge (a frame error);
- the DOS held for 40 ms of every 100 ms, as for a flash write, and for
  150 ms at once: LOADs, a directory, a missing device and the command
  channel still work, and no sector is read while it is held;
- the timing on the bus (Tv, Ts, Tbb, the ATN answer) against the chart;
- every phase of the bad lines with the C64's shortest bits;
- a reset of the C64 at many points of a LOAD, a directory, a SAVE, a command, a
  status read and with many files open, seen by core 1 as a level or only by
  the latch: the drive is as after power-on when the C64 is back 1 ms later,
  and core 0 clears the latch up to 20 ms late, in the next transfer;
- the orders of the two cores' accesses around one pulse, with core 0 counting
  within one pass of core 1: always one reset;
- that the model catches a talker with bits that are too short;
- how far apart the calls of `iec_step()` can be (20 us).

`drive_sd_test.c` runs the same drive and C64 with images from the SD card,
down to a model of the card behind SPI (`tools/sd/test/card_model.h`), with
FatFs on two generated cards. It loads files from several images and checks the
folders, their listing, the patterns and every status above, cards pulled out
in the middle of a copy and swapped, a CRC error, a card that takes 0.9 s to
start and one that never does, and bad lines meanwhile. It also resets the C64
at many points of a `CD:`, and while the `CD:` waits for a card that is in use.
For the disk swap it checks which disk is next, damaged images among them, a
program that loads from two disks, the key at many points of a LOAD and between
a program's retries, open files, a `CD:` meanwhile, and the card out or a reset
in each phase. For the disk of a program from the launcher it checks a LOAD at
many points of the copy, images that cannot be used, and resets in a `CD:`, in
a listing and during the copy. It has a copy of a part of the handshake between
the cores; the one in `drive.cpp` itself runs in the simulation of the whole
computer (`tools/system`: `media_drive*`, `media_launch_disk*`, `serial_*`).

`drive_save_test.c` is about [Saving](#saving). After each change it reads the image on
the card with a check of its own, which shares no code with the firmware: the chains, the
BAM, the block counts, and the contents of all files.

- **From the C64,** over the bus: SAVE and LOAD, all statuses in the table, append, several
  files at a time, the commands, the layout of a file and of a full directory, a full disk,
  protected images; the card pulled out after each block of a write, a card that gives
  errors or forgets the data, an image that was changed on a PC; a reset at many points of a SAVE; `CD:`,
  the swap key, `drive off` and the launcher in the middle of one.
- **Without the bus:** 60 images with 150 random changes each. In one of three the supply or the card
  goes after a random number of blocks; the files are then the old or the new ones. Eight
  changes are also stopped after each single block. No block outside the image's file changes.
  Writes are only allowed in three of five steps, as if a rail dropped again and again.
- **3000 damaged images:** each change ends and stays within the image. Where the files themselves
  were whole and only the BAM was wrong, the others keep their contents.

Images from the SD card have not run on a board yet, neither loading nor saving.

Fast loaders are not there yet. ACT shows the drive's activity (see [Status LEDs](#status-leds-55)).

## WeAct board

`BOARD=weact` builds the same firmware with the same pins for a WeAct
RP2350B board on the bench. On that board GPIO23 (ACT here) is the user
button: do not press it, because the firmware drives the pin.
