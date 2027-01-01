# Bring-up ROM

A diagnostic program for the first main boards (#259), in place of the KERNAL
($E000 to $FFFF), with a character set of its own. It is written for this
project and contains no Commodore code or data (NOTICE.md). It tests the
board from the reset vector on, so that the board can be tested before
anyone has put a KERNAL on it. It runs in stage 7 of the bring-up plan
(#158), and later stages when more chips are fitted. It repeats its tests
until reset and counts the errors. Its loops give the analog scope
repeating signals.

| File | Contents |
| ---- | -------- |
| `bringup.s` | The program (ca65) |
| `results.inc` | The result block layout |
| `font.py` | The character set: a 5 x 7 font drawn for this project |
| `bringup.cfg` | ld65 memory map |
| `build.py` | Builds the images and a C header |
| `test/` | Host test in the m6502 emulator |

## Building

It needs ca65 and ld65 from cc65, the release that the launcher uses
(2.19, `firmware/launcher/README.md`). Set `CC65` to cc65's folder if they
are not on the `PATH`:

```sh
CC65=~/cc65 python3 firmware/bringup-rom/build.py build/bringup
```

This writes `bringup-kernal.bin` (8 KB), `bringup-char.bin` (4 KB), `bringup.h`
and `bringup.map`. None of them is committed. The pipeline's launcher job
builds and tests them, and publishes the `bringup-rom` artifact. U1401's board
build (#258) takes the two images:

```sh
U1401_KERNAL=build/bringup/bringup-kernal.bin U1401_CHAR=build/bringup/bringup-char.bin \
    FREQ=300 firmware/build.sh u1401-board
```

Any BASIC image may be there or not: the ROM only reports its checksum.
Without one, the supervisor refuses to start (code 51) until `bringup stubs on`
allows the stub in its place. Images in U1401's EEPROM go before the built-in
ones, so use an empty EEPROM for the bring-up ROM.

## What it needs

- **To start:** U1401, U301, the VIC-II with its clocks, and the 6510. It
  uses no RAM before the zero page test, and no CIA before the CIA tests.
- **CIA 2:** needed for the bank test. Without it, that test is skipped.
- **CIA 1:** needed for the menu, which reads the joystick. The repetition
  needs no CIA, no keyboard and no SID.
- **Not needed:** the SID and the cassette circuits; their tests fail
  instead.

## Tests

In this order. The border colour shows the step, in the first pass while the
screen is not usable yet:

1. **Set-up, without RAM** (border light blue): the VIC-II from a table, the
   CIAs and the SID silenced. A scope loop requested in the result block
   starts now (see below).
2. **Zero page and stack** (green), without RAM: `$0002` to `$01FF` with three
   patterns. After a failure the test runs once more, because an NMI (RESTORE)
   writes to the stack; if that passes, the row says `2ND TRY` and
   `RB_ZP_RETRY` is 1. Without a press of RESTORE, that means RAM that fails
   at times. After a second failure the border flashes red and black, the
   background shows the low four bad bits, and the program stops. A probe can
   read the address and bits in the result block, if U1401's RAM holds them.
3. **RAM** (yellow, then orange):
   - **Address lines:** from `$4300`, one address line at a time changed. A
     stuck or shorted line makes two of these addresses one. The full test
     would then overwrite the zero page or the stack, so it is skipped.
   - **Full test:** `$0200` to `$FFFF`, `$0800` to `$9FFF` first, with the
     pattern (address low EOR address high EOR k), for k = `$00` and `$FF`.
     Every bit is 0 and 1 once, and two addresses that alias get different
     values.
   - **`$0200` to `$07FF`**, with the result block and the screen, are tested
     while their contents are at `$0A00`, where the VIC-II then shows the
     screen. If `$0800` to `$0FFF` has an error, this part is left out.
   - **Under the ROMs and I/O:** `$A000` to `$BFFF` and `$D000` to `$FFFF`
     are tested from a copy of the test at `$C000`, with `$01` = `$34`.
4. **Colour RAM** (cyan): the low four bits of `$D800` to `$DBFF`, four
   patterns. The upper four bits are open and ignored.
5. **Checksums:** this ROM (`$E000` to `$FFF5`, then the vectors at `$FFFA`
   to `$FFFF`) and the character ROM, read at `$D000` with `CHAREN` low. Both
   are Fletcher-16 sums, so bytes in the wrong place count. They are compared with the values that `build.py` stored at
   `$FFF6` and `$FFF8`. The BASIC area's sum is reported only.
6. **VIC-II registers:** sprite positions, `$D010`, `$D015`, `$D017`,
   `$D01B` to `$D01D` with four patterns. The colour registers are tested
   with `$05` and `$0A`, so each of their four bits is 0 once and 1 once.
7. **Raster lines:** the highest raster line gives the lines per frame: 312
   (PAL), 263 or 262 (NTSC). Until this works, waits are timed delays.
8. **The VIC-II's address lines** (#398), in bank 0, and so without CIA 2:
   - **How:** eight sprites lie over a dash, one raster line high, in the bottom
     row. Their pointers differ in one bit each, and with it in one address
     line, A6 to A13. One of their eight data blocks at a time is solid: only
     its sprite may touch the dash. Then all have the same pointer, and lie
     so that one byte of each, 2^n, is on the dash, which does the same for
     A0 to A5.
   - **What it covers:** each line from A0 to A13 in the VIC-II's fetches, and
     D0 to D7 on the way back, because the pointers come over them: stuck,
     open, or exchanged with another line.
   - **Skipped** when the RAM test found a bad address line, and so are the
     banks: their screens could overwrite the zero page.
9. **CIA 1 and CIA 2:**
   - **Timers:** timers A and B count, and set their interrupt flag on an
     underflow.
   - **Ports:** both data direction registers read back.
   - **TOD:** 50 Hz on PAL, 60 Hz on NTSC. After 0.3 s it must show 1 to 5
     tenths.
   - **Interrupts:** CIA 1's timer A must raise IRQs, and CIA 2's must raise
     NMIs, at least two in 5 frames each; for the IRQs 6 to 20 (12 on PAL,
     10 on NTSC). A `~IRQ` line held low would make the CPU take the IRQ
     again at every `RTI`: after 32 entries the handler returns with IRQs
     masked, so the test ends with 32 and fails instead of hanging. Do not
     press RESTORE while the tests run: in the RAM test under the ROMs the
     CPU would take the NMI vector from RAM that holds a test pattern, and
     crash.
10. **VIC-II banks:**
   - **Set-up:** each bank b has a screen at +$0800 with one solid character
     in row 0, column 10 b, and a solid sprite at +$3040. Banks 1 and 3 have
     no character ROM, so they get a character set in RAM at +$1000. Their
     character is solid there and blank in the character ROM: if the ROM
     answers in these banks (`~VA14` stuck high at U301), the test fails.
   - **A12 and A13 (`VA4`, `VA5`):** the screen has both 0, the sprite both
     1, in all four banks (#398). With one of them wrong at U1401, or at
     U301, which selects the character ROM with them, the VIC-II gets a blank
     sprite, screen or character.
   - **Check:** sprite 0 is put over each of the four columns in each bank.
     The sprite-to-background collision register shows where the VIC-II saw
     the character, which tests the bank lines through CIA 2 (`~VA14`,
     `~VA15`) and U1401's VIC-II side.
11. **SID**, with the method of the launcher's test (#50, #372):
    - **Why not just changing values:** without a SID nobody drives the data
      bus in a read, and what is left on it can change from read to read.
    - **`OSC3` has to follow a pattern:** at frequency 0 and phase 0 the
      pulse waveform is `$FF` for pulse width 0 and `$00` for a larger one.
      The ROM sets 32 values this way, in an irregular order, and all 32
      have to read back right.
    - **`ENV3` has to follow the gate:** 0 before it, `$FF` one to two frames
      after it (attack 0, sustain 15).
    - **Silent:** the volume is 0, and voice 3 is off the output. The tone
      after the tests is the sound to listen for. The test leaves all
      registers of the SID 0.
12. **Control ports:** CIA 1 ports A and B, all inputs, must read `$FF` with
    nothing pressed. The cassette key sense (`$01` bit 4) is shown.

Then it shows the results. Each row has a label, a status (PASS in green,
FAIL in red, SKIP in yellow, `----` for a value that is only reported) and
details. The details are the first bad address and bits (or `LINE` and the
bad address lines, when the address line test failed), the sums, the
lines, the bank matrix (`1248` when right), the CIA flags, the counts, the
SID's values (`20 00 FF` when right: the number of right `OSC3` values in
hex, `ENV3` before and after the gate), the port values, and for the VIC-II's
address lines `LINE` with bit n for a wrong result with An changed (that is
mostly more than the one line that is bad). An empty SID
socket that always reads `$FF` gives `11 FF FF`, one that reads `$00` gives
`0F 00 00`. Below them come the 16 colours, eight sprites on the bottom
row (below the hint on row 23) and a 0.3 s tone of 440 Hz. Fire on control
port 2 then opens the menu of scope loops.

On the 8565 at 985 kHz the tests take about 9 s, most of it the RAM test.

## Repetition

After the first pass the ROM repeats all tests until reset (#398), because the
bring-up plan asks for an hour without errors. A pass takes about 10 s, so an
hour has about 360. Nothing has to be chosen: a board without CIAs, keyboard
and SID does it too, and nobody can take a single pass for a long run.

- **On the screen:** the rows keep the results of the first pass. At the end of
  a row, under `ER PASS`, stands how often its test failed (up to 99) and in
  which pass first. Row 22 has the number of complete passes, and of passes
  with a **new** error: a test failed that passed in the first pass. Parts that
  are not fitted fail in every pass and do not count there. The number of
  passes has to go up: if it stands still, and row 1 does not say `HOLDING`,
  the program hangs.
- **In the result block:** the same, and all details of the first pass with a
  new error, such as the address and the bits.
- **The picture:** the results stay on the screen during the tests. The
  colours of the text and the border change for a moment, the sprites are
  there in a part of the pass only, and the bank test shows its own screens
  for about 1 s.
- **To hold the picture,** for measurements of the video and to set the
  colours: connect contact F-6 (sense) of the cassette port to A-1 (ground),
  as the PLAY key does, with the power off. Or write 1 to `RB_HOLD` (`$0252`)
  with a debug probe; a reset clears it. The ROM stops after the pass
  that is running, and row 1 says `HOLDING`. Without the wire, or with 0 in
  `RB_HOLD`, it goes on.
- **Sound:** the 0.3 s tone comes after the first pass only. Loop 14 gives a
  continuous one.
- **Zero page:** a second try is an error from the second pass on. After two
  failures the program stops as in the first pass, and `RB_PASSES` tells how
  many passes were complete.
- **Do not touch** the control ports or RESTORE meanwhile: a pressed line is an
  error of CONTROL PORTS, and RESTORE can crash the RAM test. Fire on port 2 is
  taken between two passes: hold it until the menu comes (up to 10 s). The
  menu ends the repetition; the result block keeps its counters until reset.

## Result block

At `$0200` in RAM, `RB_SIZE` bytes, for a debug probe (U1401's copy of RAM,
`bus_ram` + `$0200`, #255) or the supervisor. `results.inc` has every field:

| Address | Field |
| ------- | ----- |
| `$0200` | `BRUP` |
| `$0204` | Version, 2 |
| `$0205` | State: 1 first pass running, 2 first pass done (and stays while the tests repeat), 3 halted (zero page or stack) |
| `$0208` | One status per test, `T_*` in `results.inc`: 0 none, 1 pass, 2 fail, 3 skipped |
| `$0220` | The details, as listed in `results.inc` |
| `$0250` | From version 2 on, also all that follows: the result of the address line test |
| `$0252` | To write: not 0 holds the picture after this pass |
| `$0254` | Complete passes, 2 bytes, low byte first as everywhere |
| `$0256` | Passes with a new error, 2 bytes; the first and the last of them at `$0258` and `$025A` |
| `$025C` | One byte per test: passes in which it failed, up to 255 |
| `$0274` | Two bytes per test: the first pass in which it failed |
| `$02A4` | The bytes `$0200` to `$0251` as the first pass with a new error had them |

The fields up to `$0251` are those of the first pass. The block is not there
for about 0.13 s in every pass, while its own RAM is tested: read it again if
it does not begin with `BRUP`, which comes back last. The screen has the
decimal numbers, the block binary ones.

## The lines between the VIC-II and U1401

What a line fault does (#398). "Test" means that the ROM reports FAIL. The
host test injects every case of the first four rows, and the simulation of the
whole computer (`tools/system`) those marked with *.

| Line | Stuck low or high | Exchanged with its neighbour |
| ---- | ----------------- | ---------------------------- |
| A0 to A7 from latch U508 (`VA0` to `VA7`), A8 to A11 from the VIC-II | Test: VIC-II address (* A6, A11) | Test: VIC-II address |
| `VA4`, `VA5` (A12, A13) at U1401 | Test: VIC-II address, banks (* all four) | Test: both (*) |
| `VA4`, `VA5` at U301 | Test: banks | Test: banks (*) |
| `~VA14`, `~VA15` at U1401 | Test: banks (* high) | Test: banks (*) |
| D0 to D7 at the VIC-II | Test: VIC-II address | Test: VIC-II address (* D0, D1). The register test does not see this, because a register reads back what was written |
| `COLORD0` to `COLORD3` | **Screen only:** each colour is there twice among the 16 bars (* `COLORD0` low, `COLORD3` high) | **Screen only:** the bars are in the wrong order (* all four reversed) |

**Not covered:**

- **The colours that the VIC-II gets.** No register tells the 6510 which colour
  was fetched. Compare the 16 bars with the order black, white, red, cyan,
  purple, green, blue, yellow, orange, brown, light red, dark grey, grey, light
  green, light blue, light grey.
- **Lines between other parts than these**, such as `AEC` at U1401
  (`tools/system`, "A fault that it does not see").
- **Two faults at once** can hide each other.
- **Timing**: a line that is right but late at times fails only if it is late
  while a test looks. The repetition gives it more chances, no certainty.
- **RAM address lines:** with A0 to A8 stuck low at the RAM, the zero page test
  stops the program, A11 to A15 show in the RAM row. With A9 or A10 the program
  crashes, without results.

## Scope loops

Each loop repeats one access, without RAM, until reset. The scope can then
trigger on the select line of that access.

| Loop | Access |
| ---- | ------ |
| 1 | `$DD00` = `$07`, then `$06`: VIC-II bank 0 and 1 in turn, `~VA14` toggles |
| 2, 3 | Colour RAM read, write (`$D800`) |
| 4, 5 | RAM read, write (`$C000`) |
| 6 | This ROM read (`$E000`) |
| 7 | BASIC ROM read (`$A000`) |
| 8 | Character ROM read (`$D000`, `CHAREN` low) |
| 9, 10 | CIA 1, CIA 2 read (timer A low byte) |
| 11 | SID read (`OSC3`, with voice 3 on noise and silent, so that the data changes) |
| 12 | VIC-II read (raster) |
| 13 | Cassette motor bit toggled every 20 ms (25 Hz) |
| 14 | A continuous tone on voice 1 |

There are two ways to start one:

- **From the menu:** fire on control port 2 after the tests, then up and
  down, then fire.
- **Before reset, over SWD:** write n to `$02FE` and n EOR `$FF` to `$02FF`
  in U1401's RAM while `~RESET` is held. The loop then starts right after
  the VIC-II set-up, before any test. This also works when RAM or the CIAs
  do not. The ROM clears the request, so the next reset runs the tests.

## Host test

```sh
CC65=~/cc65 make -C firmware/bringup-rom/test
```

The test runs the ROM from reset in the m6502 emulator, in a model of the
C64:

- RAM with the 6510 port's banking and the ROMs;
- colour RAM with open upper bits;
- a VIC-II with registers, a raster counter, banks and the collisions of its
  eight sprites with the characters;
- a SID with `OSC3` (noise and pulse) and `ENV3` of voice 3;
- both CIAs from the 6526 model of the CIA controllers.

It checks the result block and the screen on a good PAL and NTSC model.
It then injects one fault at a time and checks that the ROM reports the
right tests as failed:

- RAM bits stuck, also under the KERNAL;
- address line A13 stuck;
- a colour RAM bit;
- a VIC-II register bit, and colour register bits stuck at 1;
- `~IRQ` held low;
- a dead raster counter;
- swapped bank lines, and the character ROM in all four banks or in none;
- every line between the VIC-II and U1401, as in the table above, but for the
  colours;
- no CIA 1, no CIA 2, no TOD clock;
- a SID whose `ENV3` stays 0 or `$FF`, with a data line stuck low, or that no
  write reaches;
- no SID, with the open data bus as a constant, the last byte fetched or
  written, noise, `$00` and `$FF` at random or in turn, and a counter;
- a stuck port line;
- damaged, swapped or missing ROM bytes;
- a zero page or stack bit;
- one NMI during the zero page test, and NMIs all the time.

It lets the ROM repeat its tests, on a good model, with one fault in the third
pass only, without the CIAs and the SID, with a zero page error in a later
pass, and with the picture held, and checks the counters, the kept details, the
length of a pass and that the results stay on the screen.

It also runs every scope loop from the result block request, and loop 3 from
the menu.
