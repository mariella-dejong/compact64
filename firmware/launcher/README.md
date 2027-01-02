# Launcher

A small C64 program that lets the user pick a program from the SD card and
start it (#97). It shows the card's folders and disk images, and the files
in an image, one page of 20 entries at a time. It knows nothing about the
card or the file formats: it asks the supervisor for each page through a
mailbox in its own RAM, and the supervisor answers by writing into that
RAM through U1401.

The design is in the design comment on #97 ("Selection on the C64 side").
The supervisor's side (the hotkey, the directory pages, the load path) is
in [`../supervisor`](../supervisor/README.md#launcher-and-direct-ram-load-97)
(`launch.c`). This folder has the C64 side, its host test and the build.

| File | Contents |
| ---- | -------- |
| `launcher.s` | The program, in 6502 assembly for ca65 |
| `mailbox.inc` | The mailbox layout, shared by the program and the generated C header |
| `launcher.cfg` | ld65 memory map: a `.prg` file that loads at `$C000` |
| `build.py` | Assembles it and writes `launcher.prg`, `launcher.bin` and `launcher.h` |
| `test/` | Host test: runs the program in an emulated 6502 with a stub KERNAL and a model of the supervisor |

## The program

- **Size and place:** about 1.7 KB at `$C000` to `$C6FF`, started with
  `SYS 49152`. The supervisor's answer goes to `$CC00`, the requests to
  `$CF00`; the program stays below `$CC00` (`build.py` checks that). BASIC
  memory from `$0801` is not touched, nor is anything below `$C000` except
  the screen and the zero page bytes `$FB` to `$FE`.
- **No ROM code:** written for this project. It calls only the documented
  KERNAL entry points `CHROUT` (`$FFD2`), `GETIN` (`$FFE4`) and `RDTIM`
  (`$FFDE`), and reads the screen editor's `HIBASE` (`$0288`, the page of
  the screen memory) and `COLOR` (`$0286`, the text colour). It writes the
  screen memory and the colour RAM directly. The KERNAL's interrupt keeps
  running and scans the keyboard.
- **SID test:** at its start the program tests the SID for the supervisor
  (#50), see [below](#the-sid-test-50). It writes the SID's registers and
  leaves them all 0.
- **PAL and NTSC:** the program does not depend on the clock rate. The SID
  test only has an upper limit on its waiting. The timeout for an answer counts
  jiffies with `RDTIM`, and the KERNAL makes the jiffy clock tick 60 times a
  second on both. The host test checks the timeout at both clock rates.
- **Screen:** row 0 is the title (the folder's path, from the supervisor),
  rows 2 to 21 are the entries, row 23 is the status line and row 24 the
  key help. An entry shows its name (28 characters), its kind (`DIR`,
  `D64`, `T64`, `TAP`, `PRG`, `SEQ`, `USR`, `REL`) and its size in blocks.
  The cursor row is shown in reverse. The program switches to the upper
  case and graphics character set and locks it while it runs.

## Keys

| Key | What it does |
| --- | ------------ |
| Cursor down, cursor up | Move the cursor. Past the last or first row of the page, the next or previous page |
| Cursor right, cursor left | Next or previous page, cursor on the same row |
| HOME | First page of the folder |
| RETURN | On a folder, `.d64` or `.t64`: open it. On a file: load and run it |
| L | On a file: load it only (no RUN) |
| ← (left arrow) | Back to the parent folder, or out of the image |
| F1 | Ask for the same page again (after an error or a timeout) |
| RUN/STOP | Leave the launcher, back to BASIC. Also while it waits for an answer |

While the program waits for an answer, it ignores every key except
RUN/STOP. A cursor key that is held down therefore pages at the speed of
the answers, without a backlog.

## Mailbox

All numbers are little-endian. `mailbox.inc` is the reference; `build.py`
turns every line of it into a `#define LAUNCHER_<name>` in `launcher.h`.

### Request, `$CF00`, written by the launcher

| Offset | Size | Field | Contents |
| ------ | ---- | ----- | -------- |
| 0 | 1 | `REQ_SEQ` | Sequence number. One more for every request; written last |
| 1 | 1 | `REQ_CMD` | Command, see below |
| 2 | 2 | `REQ_ARG` | Argument: an entry index in the current folder |
| 4 | 4 | `REQ_MAGIC` | `LNCH` while the launcher runs, zeros after it ends |
| 8 | 1 | `REQ_VERSION` | Mailbox version, 1 |
| 9 | 1 | `REQ_SID` | Result of the SID test, written before the first request |
| 10 | 6 | | Reserved |

| `REQ_CMD` | Name | Argument | Answer |
| --------- | ---- | -------- | ------ |
| 1 | `LIST` | First entry of the page; `$FFFF`: the page with the current selection | The page |
| 2 | `OPEN` | Entry: a folder or an image | Its first page |
| 3 | `BACK` | 0 | The parent's page with the folder just left as the selection |
| 4 | `RUN` | Entry: a file | None if it works: the supervisor resets the C64 and loads and runs the file. An error answer if it fails |
| 5 | `LOAD` | Entry: a file | As `RUN`, but the file is only loaded (start mode "none") |
| 6 | `QUIT` | 0 | None: the launcher has returned to BASIC |

The launcher starts with `LIST $FFFF`, so that it opens where the user was
the last time; the supervisor keeps the current folder and selection.

| `REQ_SID` | Name | Meaning |
| --------- | ---- | ------- |
| 0 | `SID_NOT_RUN` | No result: the test has not run, or this launcher has none |
| 1 | `SID_PRESENT` | A SID answers |
| 2 | `SID_MISSING` | `OSC3` does not follow voice 3: nothing answers, or not a working SID |
| 3 | `SID_FAULTY` | `OSC3` does, but `ENV3` does not follow the gate |

`REQ_SID` came after the first launchers, without a new `REQ_VERSION`,
because a supervisor drops the requests of a version it does not know. The
supervisor clears the request area before it starts the launcher, so an
older launcher leaves 0, "not run", and not "missing". An older supervisor
ignores the byte. A supervisor takes a value it does not know as "not run".

### Answer, `$CC00`, written by the supervisor

| Offset | Size | Field | Contents |
| ------ | ---- | ----- | -------- |
| 0 | 1 | `RSP_SEQ` | The `REQ_SEQ` this answers; written last, after everything else |
| 1 | 1 | `RSP_STATUS` | 0: OK, the page below is new. 1: error, the text says what |
| 2 | 2 | `RSP_TOTAL` | Entries in the folder or image |
| 4 | 2 | `RSP_FIRST` | Index of this page's first entry |
| 6 | 1 | `RSP_COUNT` | Entries on this page, 0 to 20 |
| 7 | 1 | `RSP_FLAGS` | Reserved, 0 |
| 8 | 2 | `RSP_SELECT` | Entry for the cursor when the request was `LIST $FFFF`, `OPEN` or `BACK` |
| 10 | 6 | | Reserved |
| 16 | 32 | `RSP_TEXT` | PETSCII, padded with spaces: the title (OK) or the error message (error) |
| 48 | 20 × 32 | `RSP_ENTRIES` | The entries |

Each entry, 32 bytes:

| Offset | Size | Field | Contents |
| ------ | ---- | ----- | -------- |
| 0 | 1 | `E_KIND` | 1 folder, 2 `.d64`, 3 `.t64`, 4 `.tap`, 5 PRG, 6 SEQ, 7 USR, 8 REL, 9 other; 0 nothing |
| 1 | 1 | `E_FLAGS` | Reserved, 0 |
| 2 | 2 | `E_SIZE` | Size in blocks of 254 bytes; `$FFFF`: no size shown |
| 4 | 28 | `E_NAME` | PETSCII, padded with spaces |

The answer takes 688 bytes, `$CC00` to `$CEAF`.

### Rules for the supervisor

- **Seeing a request:** U1401's core 0 watches `REQ_SEQ` in its RAM image
  while `REQ_MAGIC` is `LNCH` and flags a change in its load status
  register; the supervisor polls that register every 20 ms and reads the
  request with `PEEK` (#97 design, registers 0x20 to 0x23 on #229's
  target).
- **Writing an answer:** first everything from offset 1 on, then `RSP_SEQ`
  alone in a second, one-byte commit. The launcher reads nothing before
  `RSP_SEQ` matches its request, so it never sees a half-written page.
- **Errors:** an error answer sets `RSP_STATUS` to 1 and only replaces
  `RSP_TEXT`; the launcher keeps its page and shows the text on the status
  line. Examples: no card, the card is with a PC (#96), a read error, a
  file that cannot be loaded.
- **Stale answers:** the first sequence number of a run differs from both
  `RSP_SEQ` and `REQ_SEQ`. So an answer left in RAM from an earlier run
  never matches the first request, and the supervisor sees the request as a
  change, also when the user starts the launcher again with `SYS 49152`.
- **Timeout:** if no answer comes within 5 s, the launcher shows
  `NO ANSWER - F1 TRIES AGAIN`. Until the answer comes it takes only F1 and
  RUN/STOP, because the page in the mailbox may change at any time. A late
  answer is shown when it comes.
- **The end:** the launcher clears `REQ_MAGIC` a few dozen cycles after it
  writes `QUIT`, so a supervisor that polls will usually miss `QUIT`. The
  missing magic is the signal that the launcher has ended. `QUIT` is only a
  hint.
- **After `RUN` and `LOAD`:** the magic and the last request stay in RAM,
  also through a reset of the C64. The supervisor has to stop serving the
  mailbox once it accepts one of them, and has to clear old contents before
  it starts the launcher.
- **Paging:** the launcher asks for `RSP_FIRST + RSP_COUNT` for the next
  page and `RSP_FIRST - 20` (at least 0) for the previous one, and stops at
  `RSP_TOTAL`. A `LIST` past the end may be answered with the last page.

## The SID test (#50)

The supervisor cannot read the SID, so the launcher does it, before its
first request. A missing SID changes nothing else: the launcher and the
programs work as before.

- **Without a SID the data bus is not driven** in a read of `$D41B`. The
  6510 then gets what is left on the bus, for example the byte that the
  VIC-II fetched in the same cycle, and that can change from read to read.
  So changing values do not prove that there is a SID. (In the simulation of
  the whole computer it is always `$FF`, a byte of the KERNAL that U1401
  drives for a moment when AEC rises. What the board gives is not known yet.)
- **`OSC3` has to follow a pattern:** with the frequency at 0 and the phase
  reset by the test bit, the pulse waveform is constant: `$FF` for pulse
  width 0, `$00` for a larger one. The program sets 32 values this way, in
  an irregular order, and reads each one back. One wrong bit ends the test
  with `SID_MISSING`. Nothing is timed here, so bad lines and interrupts do
  not matter.
- **`ENV3` has to follow the gate:** 0 before it, then `$FF` (attack 0,
  sustain 15). This needs the SID's clock.
- **Silent:** the volume stays 0, voice 3 is taken off the output (bit 7 of
  `$D418`), and voices 1 and 2 are not used. Afterwards registers `$D400` to
  `$D418` are 0.
- **Time** (host test, PAL): 4 ms with a SID, below 1 ms without one. If
  `ENV3` never moves it gives up after 57 ms for each of the two values.
  After a program that used voice 3, a start with `SYS 49152` can take some
  30 ms, until the envelope has run down.
- **Not tested:** the sound output, the filter, voices 1 and 2, the paddle
  inputs, and whether it is an 8580 or a 6581.

## Building

It needs `ca65` and `ld65` from [cc65](https://cc65.github.io/) (zlib
licence) and Python 3. On Debian and Ubuntu, `apt install cc65`; or build
the two tools from the cc65 sources with `make -C src ca65 ld65`, and set
`CC65` to the cc65 folder.

```sh
python3 firmware/launcher/build.py <output folder>
make -C firmware/launcher/test        # assembles it and runs the host test
```

`build.py` writes `launcher.prg` (with the load address `$C000`),
`launcher.bin` (without it), `launcher.map` and `launcher.h`, a C header
with the program as `launcher_code[LAUNCHER_SIZE]` and the mailbox layout.
None of them is committed: the supervisor build takes `launcher.h` from
the pipeline's `launcher` artifact or builds it (`firmware/build.sh
supervisor`), as with `u301.bin`.

The pipeline's `launcher` job ([`../azure-pipelines.yml`](../azure-pipelines.yml))
builds `ca65` and `ld65` from the pinned cc65 release (source archive
checked against its SHA-256, kept in the agent's tools directory), runs the
host test and publishes the files as the artifact `launcher`.

## Host test

`test/test_launcher.c` runs the assembled program in the m6502 emulator
([`tools/cia/third_party/chips`](../../tools/cia/third_party/chips/README.md)).
The KERNAL is a stub: `CHROUT` clears the screen (and, like the older
KERNAL revisions, sets the colour RAM to the background colour), `GETIN`
returns the test's keys, `RDTIM` counts jiffies from the cycles. A model of
the supervisor answers from a made-up card: the page 10 ms after each
request, the sequence number 10 ms after that.

It checks:

- the first request, the magic and version, the screen layout, the entry
  names, kinds and sizes, the reverse cursor and the status line;
- cursor movement and paging within and across pages, the first and the
  last page, a folder of 300 entries (16-bit indices), and more than 256
  requests (the sequence number wraps);
- opening folders and an image, going back to the entry that was left, an
  empty folder;
- `RUN` and `LOAD` requests, no `LOAD` for folders, an error answer, the
  timeout at PAL and NTSC clock rates, F1;
- that a page whose sequence number has not arrived is not shown, and that
  a stale answer from an earlier run is ignored;
- an answer that comes after the timeout: no key uses the page before it,
  and it is then shown as a whole;
- a second start with `SYS 49152` after RUN/STOP;
- RUN/STOP from the key loop and while waiting: the `QUIT` request, the
  magic cleared, the return to the caller with the stack as it was;
- a screen moved to `$0800`, and that the program writes nowhere except the
  screen, the colour RAM, the stack, `$FB` to `$FE`, its own variables, the
  SID and the request area;
- the SID test's result in the first request, with a model of voice 3, with
  broken SIDs, and without one: the open data bus as a constant, the last
  byte fetched or written, noise, `$00` and `$FF` in turn, a counter, and
  the VIC-II's fetches. That the test is silent, short, and leaves the
  registers 0.

## Licence

Apache-2.0, see [LICENSE.md](../../LICENSE.md). cc65 and m6502.h are
under the zlib licence; cc65 is only used to build, and is not part of the
repository.
