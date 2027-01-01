// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// USB keyboard to C64 keyboard (#12): turns the keys of a USB keyboard into
// the pressed keys of the C64's 8 x 8 matrix, for the CIA 1 controller's
// matrix model (Compact64Cia, cia_matrix.h). Plain C without the Pico SDK
// or TinyUSB: the USB host code hands over each report, and passes the key
// word to board_set_keys() and the RESTORE requests to board_restore().
// The host tests are in tools/keys/test; README.md has the mapping tables.
//
// The key word is the one of cia_matrix.h: bit 8 * column + row, 1 =
// pressed, column c on PA bit c, row r on PB bit r. Ghosting, rollover in
// the matrix and the joysticks are the matrix model's business, and key
// repeat is the KERNAL's: this library only says which keys are down.
//
// Two mappings, switchable at any time (Scroll Lock on the keyboard, or
// c64keys_set_mode()):
// - positional (the default): each C64 key on the PC key in the same place
//   on a US keyboard, so what the C64's key caps show is what you get. USB
//   keyboards report key positions (HID usages), not characters, so this
//   works alike with every layout, and games that read the matrix find the
//   keys where they expect them.
// - symbolic: the character printed on a US PC key, Shift included, so that
//   Shift+2 gives '@' and ' gives an apostrophe. Where the C64 needs another
//   Shift state for that character, the library takes Shift away or adds it
//   in the matrix for as long as that key is the newest one pressed. Each
//   key's mapping is decided when it is pressed, with the Shift state of
//   that moment: letting go of Shift before the key does not turn '@' into
//   '2'. A Shift change on its own never types a key, as on a real C64.
//
// The KERNAL scans the matrix 60 times a second, column by column. A change of
// the key and of Shift in the same word can land in the middle of a scan,
// and the KERNAL then reads the new key with the old Shift. And a key that
// is down for less than the time between two scans can be missed. So the
// word that goes to board_set_keys() comes from c64keys_step(): it changes
// Shift first and then the key on a press, the key first and then Shift on a
// release, C64KEYS_STAGE_US apart, keeps each key down for at least
// C64KEYS_HOLD_US, and takes the changes in their order.

#ifndef C64KEYS_H
#define C64KEYS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Matrix positions: 8 * column (PA bit) + row (PB bit).
#define C64KEY(col, row) ((uint8_t)(8u * (col) + (row)))
enum {
    C64K_INST_DEL = C64KEY(0, 0), C64K_RETURN = C64KEY(0, 1), C64K_CRSR_RIGHT = C64KEY(0, 2), C64K_F7 = C64KEY(0, 3),
    C64K_F1 = C64KEY(0, 4), C64K_F3 = C64KEY(0, 5), C64K_F5 = C64KEY(0, 6), C64K_CRSR_DOWN = C64KEY(0, 7),
    C64K_3 = C64KEY(1, 0), C64K_W = C64KEY(1, 1), C64K_A = C64KEY(1, 2), C64K_4 = C64KEY(1, 3),
    C64K_Z = C64KEY(1, 4), C64K_S = C64KEY(1, 5), C64K_E = C64KEY(1, 6), C64K_LSHIFT = C64KEY(1, 7),
    C64K_5 = C64KEY(2, 0), C64K_R = C64KEY(2, 1), C64K_D = C64KEY(2, 2), C64K_6 = C64KEY(2, 3),
    C64K_C = C64KEY(2, 4), C64K_F = C64KEY(2, 5), C64K_T = C64KEY(2, 6), C64K_X = C64KEY(2, 7),
    C64K_7 = C64KEY(3, 0), C64K_Y = C64KEY(3, 1), C64K_G = C64KEY(3, 2), C64K_8 = C64KEY(3, 3),
    C64K_B = C64KEY(3, 4), C64K_H = C64KEY(3, 5), C64K_U = C64KEY(3, 6), C64K_V = C64KEY(3, 7),
    C64K_9 = C64KEY(4, 0), C64K_I = C64KEY(4, 1), C64K_J = C64KEY(4, 2), C64K_0 = C64KEY(4, 3),
    C64K_M = C64KEY(4, 4), C64K_K = C64KEY(4, 5), C64K_O = C64KEY(4, 6), C64K_N = C64KEY(4, 7),
    C64K_PLUS = C64KEY(5, 0), C64K_P = C64KEY(5, 1), C64K_L = C64KEY(5, 2), C64K_MINUS = C64KEY(5, 3),
    C64K_PERIOD = C64KEY(5, 4), C64K_COLON = C64KEY(5, 5), C64K_AT = C64KEY(5, 6), C64K_COMMA = C64KEY(5, 7),
    C64K_POUND = C64KEY(6, 0), C64K_ASTERISK = C64KEY(6, 1), C64K_SEMICOLON = C64KEY(6, 2),
    C64K_CLR_HOME = C64KEY(6, 3), C64K_RSHIFT = C64KEY(6, 4), C64K_EQUAL = C64KEY(6, 5),
    C64K_UP_ARROW = C64KEY(6, 6), C64K_SLASH = C64KEY(6, 7),
    C64K_1 = C64KEY(7, 0), C64K_LEFT_ARROW = C64KEY(7, 1), C64K_CTRL = C64KEY(7, 2), C64K_2 = C64KEY(7, 3),
    C64K_SPACE = C64KEY(7, 4), C64K_CBM = C64KEY(7, 5), C64K_Q = C64KEY(7, 6), C64K_RUN_STOP = C64KEY(7, 7),
    // Not in the matrix.
    C64K_RESTORE = 64,     // a pulse on ~NMI (board_restore())
    C64K_SHIFT_LOCK = 65,  // latches left Shift
    C64K_MODE = 66,        // switches positional and symbolic
    C64K_NONE = 0xFF,
};

static inline uint64_t c64keys_bit(uint8_t key) { return key < 64 ? 1ull << key : 0; }

typedef enum {
    C64KEYS_POSITIONAL,
    C64KEYS_SYMBOLIC,
} c64keys_mode_t;

// Shift as the C64 sees it, for one mapped key.
enum {
    C64KEYS_SHIFT_AS_IS = 0,  // the PC's Shift keys and Shift Lock pass through
    C64KEYS_SHIFT_OFF = 1,    // no Shift (PC Shift+2 = '@')
    C64KEYS_SHIFT_ON = 2,     // Shift (Up = Shift + CRSR down)
};

typedef struct {
    uint8_t key;    // C64K_..., C64K_NONE: not mapped
    uint8_t shift;  // C64KEYS_SHIFT_...
} c64keys_map_t;

// The mapping of HID usage `usage` (Keyboard/Keypad page) in `mode`, with
// the PC's Shift up or down. Modifier usages (0xE0 to 0xE7) are included.
c64keys_map_t c64keys_lookup(c64keys_mode_t mode, uint8_t usage, bool pc_shift);

#define C64KEYS_MAX_DOWN 32u  // keys held at once that count; more are ignored

// The least time between a change of Shift and one of the keys in the words
// of c64keys_step(). The KERNAL decodes a key with the Shift state that it
// reads in the same scan, so this has to be longer than one scan: about 1.3 ms
// (some 1,270 cycles), more with bad lines and other interrupts.
#define C64KEYS_STAGE_US 10000u
// The least time a key stays down in those words, however short the tap: longer
// than the time between two scans and one scan. That is 16.7 ms for the
// KERNAL (CIA 1's timer, at PAL and NTSC), and a frame, 20 ms at PAL, for a
// program that scans in its raster interrupt.
#define C64KEYS_HOLD_US 25000u
// A key that comes up stays up for that long too, or a scan might miss that
// it was pressed twice (#400).
// Changes that c64keys_step() has not made yet. With more, the middle ones
// are left out.
#define C64KEYS_QUEUE 16u

typedef struct {
    c64keys_mode_t mode;
    uint8_t modifiers;                 // HID modifier byte
    uint8_t down[C64KEYS_MAX_DOWN];    // usages held, oldest first
    c64keys_map_t map[C64KEYS_MAX_DOWN];  // their mappings, decided at the press
    uint8_t n_down;
    bool shift_lock;                   // latched
    bool restore_request;              // a RESTORE press not taken yet
    uint64_t matrix;                   // the keys as they should be
    // c64keys_step(): the word published last, and the words after it.
    uint64_t out;
    uint64_t queue[C64KEYS_QUEUE];
    uint8_t n_queue;
    bool keys_moved, shift_moved;      // less than stage_us ago
    uint32_t t_keys, t_shift;
    uint32_t t_down[64];               // when each key of `out` went down
    uint64_t resting;                  // keys, not Shift, that came up less than hold_us ago
    uint32_t t_up[64];                 // when
    uint32_t stage_us, hold_us;        // C64KEYS_STAGE_US, C64KEYS_HOLD_US after c64keys_init()
} c64keys_t;

void c64keys_init(c64keys_t *k, c64keys_mode_t mode);
void c64keys_set_mode(c64keys_t *k, c64keys_mode_t mode);

// A boot protocol report: modifiers, reserved, six usages (0 = none).
// A report with the error codes 0x01 to 0x03 (too many keys, POST fail,
// undefined) keeps the keys of the last good one and takes only the
// modifiers. Returns whether the matrix changed; a RESTORE press does not
// change it, so check c64keys_take_restore() after every report.
bool c64keys_boot_report(c64keys_t *k, const uint8_t report[8]);
// A report protocol keyboard: the modifier byte and the usages that are
// down, from a parsed report (any order; 0 skipped). With an error code
// 0x01 to 0x03 among them (phantom state, HID 1.11 appendix C), the keys of
// the last good report stay and only the modifiers are taken, as for a
// boot report.
bool c64keys_usages(c64keys_t *k, uint8_t modifiers, const uint8_t *usages, size_t n);
// A bitmap keyboard (n-key rollover): bit u of the bitmap is usage u.
// Usages 0xE0 to 0xE7 in it count as modifiers, ORed with `modifiers`.
bool c64keys_bitmap(c64keys_t *k, uint8_t modifiers, const uint8_t *bitmap, size_t bytes);
// The keyboard is gone: every key released, Shift Lock off.
void c64keys_unplug(c64keys_t *k);

// The keys as they should be, once every step is through.
static inline uint64_t c64keys_matrix(const c64keys_t *k) { return k->matrix; }
// The word to publish with board_set_keys() at now_us (a microsecond clock
// that may wrap). Call it after every report and then regularly, every
// millisecond or so, while c64keys_busy(): some changes come in steps, see
// above. If board_set_keys() refuses a word, keep calling and publishing the
// latest one; never drop it, or a release can be lost.
uint64_t c64keys_step(c64keys_t *k, uint32_t now_us);
// Whether c64keys_step() still has a change to make.
static inline bool c64keys_busy(const c64keys_t *k) { return k->n_queue || k->out != k->matrix; }
// True once for each press of the RESTORE key: call board_restore().
bool c64keys_take_restore(c64keys_t *k);
// The HID LED output report: Caps Lock (bit 1) = Shift Lock latched,
// Scroll Lock (bit 2) = symbolic mapping.
uint8_t c64keys_leds(const c64keys_t *k);

const char *c64keys_name(uint8_t key);

#ifdef __cplusplus
}
#endif

#endif
