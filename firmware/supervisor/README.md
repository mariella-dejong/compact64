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
| `edge_count.pio` | PIO edge counter for `PHI0` and `PHI2` (#50) |
| `u1401_load.c`, `u1401_load.h` | Client of U1401's load registers: the direct RAM load of #97, in plain C |
| `launch.c`, `launch.h` | The run flow and the launcher service of #97, in plain C |
| `launch_card.c`, `launch_card.h` | The SD card for them: start, mount, removal, and the watchdog meanwhile, in plain C |
| `launch_hw.cpp`, `launch_hw.h` | The I2C transport and the card's bus on the board |
| `tape.c`, `tape.h` | The virtual Datasette of #100 over Compact64Tape and the SD card, in plain C |
| `tape_hw.cpp`, `tape_hw.h` | The deck on the cassette lines, PIO2 and a DMA channel |

Build it with `firmware/build.sh supervisor` (150 MHz; see
[../README.md](../README.md)). The state machine has no Pico SDK calls, so
it also runs on the host against a model of the board:
`make -C tools/supervisor/test` (`V=1` prints the event log). The pipeline
runs those tests before it builds the firmware.

Nothing of this has run on a board yet.

## Start-up sequence

| State | What happens | Leaves when | Fault |
| ----- | ------------ | ----------- | ----- |
| `boot` | Safe state: GPIO0 high (Q1301 holds `~RESET` low), `POWER_ON`, `PLA_ENABLE`, `PLA_RESET` and the three `RUN` lines low, LEDs off. The clock synthesizer's outputs are disabled, in case the supervisor was reset while they ran. GPIO11 and GPIO12 go low first of all (erratum E9) | at once | |
| `rails-down` | Waits until `PGOOD`, `CAN5V_PROBE` and `9V_PROBE` all read low, and then 100 ms more. After a reset of the supervisor or a short dip, the rails may still be up (#111) | rails off for 100 ms | 11 if they are not off after 1 s |
| `clock` | Programs the clock synthesizer for the standard (PAL by default) with its outputs disabled, waits for the PLL to lock and reads the registers back (Compact64Clock, #156). Two attempts | programmed | 21 |
| `u301` | Loads U301's configuration (#86) and checks `CDONE`. This comes before the controllers run, so that they never see U301's unconfigured outputs | loaded, or no loader yet | 31 |
| `power-up` | `POWER_ON` high. Waits until `PGOOD`, `CAN+5V` and `+9V` are up and have stayed up for 10 ms. Then `~RESET` must read low, held by Q1301. Then all three `RUN` lines go high together | rails up | 12, 13 or 14 after 100 ms (the first rail missing); 61 |
| `controllers` | With the rails up and `~RESET` low: waits for U1401, U1501 and U1601 to report ready (#229; U1401 loads its ROM images from the EEPROM first), then the ROM image check (#52) and the version check (#53) | all passed | 41 to 43 after 2 s; 51 to 53; 44 to 46 |
| `clock-check` | Enables the clock outputs (`CAN+5V` now powers their buffers), waits 10 ms, then counts `PHI0` and `PHI2` for 10 ms each with `~RESET` still low (#50). `PHI0` must be within 0.5 % of the standard's value (985.249 kHz PAL, 1.022727 MHz NTSC); `PHI2` within 0.5 % of `PHI0`. Then `PLA_ENABLE` goes high, if U301 is configured | counts good | 22 (no `PHI0`: VIC-II), 24 (`PHI0` frequency), 23 (no `PHI2`: 6510) |
| `reset-wait` | Holds `~RESET` until 500 ms after `POWER_ON`, and at least 100 ms after `PHI0` and `PHI2` were found good | both | |
| `release-check` | GPIO0 low; `~RESET` must read high within 10 ms | released | 62 |
| `running` | The C64 runs. The reset button or `reset` gives a soft reset. A low `~RESET` from another source (user port, serial bus, cartridge) is only logged | | rails: 12, 13, 14 |
| `soft-reset` | `~RESET` held low for 500 ms, then `release-check` | 500 ms | 61, 62 |
| `held` | Rails and clocks on, `~RESET` held low, `PLA_ENABLE` low: U301 could not be loaded because the loader of #86 is not there yet. A bring-up state | `restart` | rails |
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
| `sv_hw_u301_load()` | #86 (loader library in progress) | U301 stays unconfigured, so the start-up ends in `held` with `~RESET` low |
| `sv_hw_controllers_ready()` | #229 | the controllers are not asked |
| `sv_hw_rom_check()` | #52 | |
| `sv_hw_version_check()` | #53 | |
| PAL/NTSC setting | #96, #156 | PAL; `ntsc` over USB for the next `restart` |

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
   for the launcher, otherwise none (`LOAD`, or a file elsewhere).
4. U1401 waits for READY, copies, starts the program and reports
   COMMITTED. The supervisor gives up after 8 s.

A missing file, a card error or a link error leaves the C64 untouched at
READY, and is logged and kept as the last error (`status`). The launcher
is started with the program padded with zeros up to `$CF0F`, which clears
an old answer and an old `LNCH` that an earlier run left in RAM.

**Hotkey.** The reset button held for 2 s starts the launcher. The press
itself already gave the soft reset of #88; the launcher's own reset
follows it, 2 s after the press. A key on the USB keyboard (#12) would need a status bit of
U1501 on the link (#229); not done yet.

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
soft reset. `RUN` or `LOAD` on a `.tap` goes to the virtual Datasette
(see below); `OPEN` on one gives "TAP: USE THE DATASETTE".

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
  session, or COMMIT before every byte is in), 9 verify after the copy.
  After a chunk error U1401 stays in "receiving" with the error set and
  `next` at the chunk it wants; the supervisor sends again from there, at
  most three times in a row. A complete session waits for COMMIT; it is
  not dropped after 1 s.
- **Flags:** bit 0 BASIC idle at READY now, bit 1 `REQ_SEQ` changed since
  the last status read, bit 2 the launcher's magic `LNCH` is in RAM, bit 3
  the program started (the input loop stopped after the mode's keys).
- **Modes of COMMIT:** 0 RAW (copy at once, nothing else; for the
  mailbox), 1 none, 2 BASIC, 3 SYS, 4 autostart, as in the design's table.
  Modes 1 to 4 wait for READY.

The status is read every 16 chunks and after the last one. U1401's link
handler runs in an interrupt and only records a COMMIT; its main loop
checks the CRC-32 and copies, so a RAW commit reads WAITING for a moment
before COMMITTED (the client reads the status every 1 ms, for at most
50 ms).

**What is missing.** U1401's side of these registers (on #229's target)
does not exist yet, nor have the I2C timings been measured (#229). Until
#257 loads U301, the start-up ends in `held` and never reaches `running`,
so a soft reset is not possible and the run flow stops with "NO RESET". Nothing of this
has run on a board.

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
first, PLAY is not pressed and the tape stays in the deck.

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
plus 5 ms), feeding the watchdog, and gives up after 1.2 s. A KERNAL tape
gives such a window right after each handover of the ring; a turbo tape
never does for an erase, so a settings save then waits until the tape is
stopped. #243's settings code is not on this branch: once both are in,
its `flash_begin()` calls `tape_hw_flash_wait()` with the operation's
worst case and refuses the write when it returns false (the save then
answers `ok not-saved=...`).

## USB serial commands

| Command | Answer |
| ------- | ------ |
| `status` | state, error code, standard, the last `PHI0` and `PHI2` counts (per 10 ms), soft and external resets, USB lines dropped |
| `log` | the last 32 event lines (the start-up runs before a terminal is open), then `end` |
| `reset` | soft reset while running |
| `restart` | everything off, then a new start-up |
| `pal`, `ntsc` | the standard for the next start-up |
| `launch` | start the launcher (as the reset button held for 2 s) |
| `run <path>`, `load <path>` | a `.prg` on the card straight into RAM, run or only loaded; `run <image> <file>` for a file in a `.d64` or `.t64`, by name in any case. The image ends at the first `.d64` or `.t64` before a space; without a file name the answer is an error; a `.tap` goes to the Datasette, with `LOAD` (and `RUN`) typed |
| `tape <path>` | put the `.tap` into the Datasette and press PLAY (the C64 must be running) |
| `tape play`, `tape stop`, `tape eject` | press PLAY, press STOP, take the tape out |
| `tape status` | state, file, counter, position, motor, `CASS_SENSE`, end, underruns, missed card locks, flash writes allowed and refused, last error |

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

## WeAct board

`BOARD=weact` builds the same firmware with the same pins for a WeAct
RP2350B board on the bench. On that board GPIO23 (ACT here) is the user
button: do not press it, because the firmware drives the pin.
