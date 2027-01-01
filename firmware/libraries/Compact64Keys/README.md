# Compact64Keys

The USB keyboard to C64 keyboard mapping of the CIA 1 controller U1501
(#12). It turns the reports of a USB keyboard into the pressed keys of the
C64's 8 x 8 keyboard matrix, as the 64-bit key word that CIA 1's matrix model
takes (`cia_matrix.h` in Compact64Cia, `board_set_keys()` in
`firmware/cia/board_cia1.c`): bit 8 x column + row, 1 = pressed, column c on
port A bit c and row r on port B bit r.

The library is plain C with no Pico SDK or TinyUSB in it, so the host tests
in [`tools/keys/test`](../../../tools/keys/test) run every mapping entry on
a PC. It only says which keys are down. The rest stays where the original
has it:

- Ghosting and the joysticks are the matrix model's business. The library
  passes on every key, also three keys of a rectangle.
- Key repeat is done by the KERNAL, from a key that stays down.
- RESTORE is not in the matrix. The library asks for a pulse on `~NMI`, and
  the firmware makes it with `board_restore()`.

## Use

```c
#include <Compact64Keys.h>

static c64keys_t keys;
static uint64_t accepted;  // the word board_set_keys() took last

c64keys_init(&keys, C64KEYS_POSITIONAL);

// For each report of a boot protocol keyboard (8 bytes):
c64keys_boot_report(&keys, report);
// Send c64keys_leds(&keys) as the keyboard's LED output report when it changes.

// When the keyboard is unplugged or stops responding:
c64keys_unplug(&keys);

// After every report and then about every millisecond, from the main loop:
const uint64_t word = c64keys_step(&keys, time_us_32());
if (word != accepted && board_set_keys(word)) {
    accepted = word;
}
if (accepted == word && c64keys_take_restore(&keys)) {
    board_restore();  // after the matrix with RUN/STOP is in
}
```

`c64keys_step()` gives the word to publish. It differs from
`c64keys_matrix()`, the keys as they should be, for a while after some
changes (`c64keys_busy()`): it changes a key and Shift one after the other,
10 ms apart (`C64KEYS_STAGE_US`, see Shift handling), and keeps every key down
for at least 25 ms (`C64KEYS_HOLD_US`), however short the tap.

`board_set_keys()` refuses a word while core 1 has not taken the last one.
The caller must then try again with the latest word from `c64keys_step()`
and never drop it, or a release can be lost and a key stays down. For
RUN/STOP+RESTORE, the matrix with RUN/STOP must be in before
`board_restore()`, because the KERNAL's NMI handler looks for RUN/STOP at
once.

A keyboard in report protocol can hand over its keys in two ways. If its
report descriptor gives an array of usages, call `c64keys_usages()` with the
modifier byte and that array. If it gives a bitmap (n-key rollover), call
`c64keys_bitmap()`. Parsing the descriptor is the USB host's job.

A report always gives every key that is down, so a lost or repeated report
does no harm. A report with an error code (0x01 too many keys
(ErrorRollOver), 0x02 POST fail, 0x03 undefined) in any slot keeps the keys
of the last good report and takes only its modifier byte. This holds for
boot reports and for the usage arrays of report protocol keyboards, which
send 0x01 in every slot in the phantom state (HID 1.11, appendix C). This is what the
HID specification asks for: such a report says that the keyboard cannot tell
which keys are down.

The library keeps up to 32 keys down at once, in the order they were
pressed. More are ignored, and no USB keyboard reports that many.

`examples/keymap` is a sketch that takes reports as hex digits on the serial
port and prints the C64 keys. The pipeline compiles it (`build.sh keymap`) so
that the library always builds for the RP2350.

## Positional or symbolic

Both mappings are built in. **Scroll Lock** switches between them, and the
Scroll Lock LED is on while the symbolic mapping is in use.
`c64keys_set_mode()` sets the mapping from firmware, for example from a
setting kept by the supervisor.

**Positional** (the default) puts each C64 key on the PC key in the same
place on a US keyboard. Typing gives what the key caps of a C64 show, which
is what C64 manuals, magazine listings and games expect. Games read the
matrix rather than characters and find their keys where they expect them. A
USB keyboard reports key positions (HID usages), not characters, so the
positional mapping works the same way with every national layout: only the
legends on the PC keys differ.

**Symbolic** gives the character printed on a US PC key, Shift included:
Shift+2 gives `@` and `'` gives an apostrophe, as on a PC. This suits typing
BASIC by touch, but games that read the matrix get keys in places they do
not expect. Characters the C64 has no key for (`{ } ~`) give no key. Only the
US layout is built in.

The positional mapping is the default because it is the one that cannot
mislead a program. Every key behaves as the C64 key in its place, Shift
included.

## Keys that are the same in both mappings

| PC key | C64 key |
| ------ | ------- |
| A to Z | A to Z |
| Enter, keypad Enter | RETURN |
| Backspace | INST/DEL |
| Esc | RUN/STOP |
| Tab, right Ctrl | CTRL |
| left Ctrl, left GUI (Windows key) | Commodore |
| left Shift, right Shift | left Shift, right Shift |
| Caps Lock | SHIFT LOCK (latches left Shift, see below) |
| Space | SPACE |
| Home | CLR/HOME |
| **Page Up** | **RESTORE** (pulse on `~NMI`) |
| Right, Down | CRSR right, CRSR down |
| Left, Up | Shift + CRSR right, Shift + CRSR down |
| F1, F3, F5, F7 | F1, F3, F5, F7 |
| F2, F4, F6, F8 | Shift + F1, Shift + F3, Shift + F5, Shift + F7 |
| keypad 0 to 9 | 0 to 9 |
| keypad `/ * - + .` | `/ * - + .` |
| Scroll Lock | switches positional and symbolic |

The C64 has no keys of its own for Left, Up, F2, F4, F6 and F8: on the
original they are Shift with CRSR right, CRSR down, F1, F3, F5 and F7. The
library adds right Shift for these keys, the Shift next to the cursor keys
on the C64. If a PC Shift key is already down, no second Shift is added.

RESTORE is on Page Up. It is in the cluster above the cursor keys next to
Home (CLR/HOME), so it is easy to find but hard to hit by accident, and VICE
uses the same key. Esc and Page Up together give RUN/STOP + RESTORE. Pressing
Page Up asks for one pulse; holding it down does not ask for more, as on the
original, where RESTORE fires a one-shot.

The Commodore key is on left Ctrl, in its place at the bottom left of the
C64 keyboard. CTRL is on Tab, where the C64 has it, left of Q. Alt, right
GUI, the Menu key, F9 to F12, Print Screen, Pause, End, Page Down, Num Lock
and the keys of other HID pages give no C64 key.

## Positional mapping

The rows of a US keyboard against those of the C64. The C64 has more keys
in its rows than a US keyboard has, so pound, CLR/HOME, `=` and RESTORE are
on the keys above the cursor keys.

| PC key (US legend) | C64 key |
| ------------------ | ------- |
| `` ` `` | left arrow |
| 1 to 0 | 1 to 0 |
| `-` | `+` |
| `=` | `-` |
| `[` | `@` |
| `]` | `*` |
| `\` | up arrow |
| `;` | `:` |
| `'` | `;` |
| `#` (ISO keyboards, left of Enter) | `=` |
| `, . /` | `, . /` |
| Insert | pound |
| Delete | `=` |

The PC's Shift keys pass through as they are. Shift with a key gives what
the C64 prints for Shift with the key in that place, for example Shift+2 is
`"` and Shift+`'` is `]`.

## Symbolic mapping

Each US PC key, without and with Shift. "No Shift" means that the library
takes Shift away in the matrix, and "Shift" that it adds right Shift, for as
long as that key is the newest one held.

| PC key | Without Shift | With Shift |
| ------ | ------------- | ---------- |
| 1 | 1 | `!`: Shift + 1 |
| 2 | 2 | `@`: @, no Shift |
| 3 | 3 | `#`: Shift + 3 |
| 4 | 4 | `$`: Shift + 4 |
| 5 | 5 | `%`: Shift + 5 |
| 6 | 6 | `^`: up arrow, no Shift |
| 7 | 7 | `&`: Shift + 6 |
| 8 | 8 | `*`: *, no Shift |
| 9 | 9 | `(`: Shift + 8 |
| 0 | 0 | `)`: Shift + 9 |
| `-` | `-` | `_`: left arrow, no Shift |
| `=` | `=` | `+`: +, no Shift |
| `[` | `[`: Shift + `:` | `{`: no key |
| `]` | `]`: Shift + `;` | `}`: no key |
| `\` | pound | Shift + pound |
| `;` | `;` | `:`: `:`, no Shift |
| `'` | `'`: Shift + 7 | `"`: Shift + 2 |
| `` ` `` | left arrow | `~`: no key |
| `,` | `,` | `<`: Shift + `,` |
| `.` | `.` | `>`: Shift + `.` |
| `/` | `/` | `?`: Shift + `/` |
| Insert | INST: Shift + INST/DEL | the same |
| Delete | DEL: INST/DEL, no Shift | the same |

The pound sign is on `\` because it has the backslash's code in PETSCII, and
the left arrow on `` ` `` and on Shift+`-` because the C64 prints it for the
underscore's code. Letters, Shift+letter and every key of the table above
that is not listed here (`, . /` with Shift too) behave as in the positional
mapping.

### Shift handling

On a PC, Shift+2 gives `@`; on the C64, `@` is a key of its own, and Shift
with it gives a graphic character. So for each key the mapping says whether
the PC's Shift keys and Shift Lock pass through ("as is"), are taken away
("no Shift") or whether right Shift is added ("Shift").

Each key's mapping is decided when it is pressed, with the Shift state of
that moment, and stays while it is held. Releasing Shift a moment before
the 2 keeps the `@`, and pressing Shift while `=` is held gives Shift with
`=`, not `+`. A Shift change on its own never types anything, as on a C64:
the KERNAL types a character only when the key changes.

The newest key held decides the Shift rule. With Shift and A held, pressing 2
gives `@` without Shift, and the KERNAL sees the A without Shift as well
while the 2 is down. Releasing the 2 gives Shift and A again. That is the
price of Shift being one line in the matrix for all keys together. When
typing, keys overlap only briefly. The Commodore and CTRL keys always pass
through.

Shift changing together with a key would race with the KERNAL's scan. The
KERNAL reads the columns one after the other, and if the word changed
between the column with a Shift key and the column with the new key, it
would decode the new key with the old Shift. It would not correct that in
the next scan, because the key is the same. So `c64keys_step()` changes
Shift first and the key 10 ms later on a press, and the key first and Shift
10 ms later on a release. Two words in a row never differ in both. The KERNAL
takes the key and Shift from the same scan, so this time only has to be longer
than one scan. A scan takes about 1.3 ms, by the instructions of the KERNAL's
routine, and somewhat longer with bad lines. A key then reaches the C64 10 ms
later than otherwise.

### Short taps

The KERNAL scans 60 times a second, at PAL and at NTSC, and misses a key that
goes down and up between two scans. So `c64keys_step()` keeps every key down
for at least 25 ms: more than the 16.7 ms between two scans, or the 20 ms of a
PAL frame for a program that scans once a frame, plus one scan. A key that is
held longer is released at once. A key that came up also stays up for 25 ms
before it goes down again, so that two quick presses count as two (#400); other
keys do not wait for it. The changes that come meanwhile follow in
their order (up to 16 of them), so a quick tap is not lost while Shift
goes first. `tools/keys/test` taps every key against a model of the scan, at
every phase, with taps from 1 ms up.

A program that spreads one scan over more than 10 ms could still see the wrong
Shift; none is known.

## Shift Lock

Caps Lock is SHIFT LOCK. Like the C64's latching key, each press holds left
Shift down until the next press. The Caps Lock LED shows it. Shift Lock
holds left Shift in the matrix, so a program sees the same as with the
original key down. The PC's Shift keys add to it. Unplugging the keyboard
releases it, together with every other key.

## Not covered

- National layouts in the symbolic mapping: only the US legends are built
  in. The positional mapping does not depend on the layout.
- USB hubs and more than one keyboard: this is for the USB host code (#228).
  More than one keyboard can each have a `c64keys_t`, and their key words
  can be ORed together, as `firmware/cia/usb_keys.c` does.
