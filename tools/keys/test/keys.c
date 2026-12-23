// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of the USB keyboard mapping (#12): every entry of both mappings
// against tables written out here from the README, then the state: Shift
// overrides, Shift Lock, rollover, error reports, unplugging, RESTORE and the
// mapping switch, and last the keys through CIA 1's matrix model as the
// KERNAL scans it.

#include <stdio.h>
#include <string.h>

#include "c64keys.h"
#include "cia_matrix.h"

static unsigned checks, failures;

#define CHECK(cond, ...)                         \
    do {                                         \
        checks++;                                \
        if (!(cond)) {                           \
            failures++;                          \
            printf("FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                 \
            printf("\n");                        \
        }                                        \
    } while (0)

#define B(k) c64keys_bit(C64K_##k)
#define S_AS 0
#define S_OFF C64KEYS_SHIFT_OFF
#define S_ON C64KEYS_SHIFT_ON

typedef struct {
    uint8_t usage;
    uint8_t key;
    uint8_t shift;
} entry_t;

// Both mappings.
static const entry_t common[] = {
    {0x04, C64K_A, S_AS}, {0x05, C64K_B, S_AS}, {0x06, C64K_C, S_AS}, {0x07, C64K_D, S_AS},
    {0x08, C64K_E, S_AS}, {0x09, C64K_F, S_AS}, {0x0A, C64K_G, S_AS}, {0x0B, C64K_H, S_AS},
    {0x0C, C64K_I, S_AS}, {0x0D, C64K_J, S_AS}, {0x0E, C64K_K, S_AS}, {0x0F, C64K_L, S_AS},
    {0x10, C64K_M, S_AS}, {0x11, C64K_N, S_AS}, {0x12, C64K_O, S_AS}, {0x13, C64K_P, S_AS},
    {0x14, C64K_Q, S_AS}, {0x15, C64K_R, S_AS}, {0x16, C64K_S, S_AS}, {0x17, C64K_T, S_AS},
    {0x18, C64K_U, S_AS}, {0x19, C64K_V, S_AS}, {0x1A, C64K_W, S_AS}, {0x1B, C64K_X, S_AS},
    {0x1C, C64K_Y, S_AS}, {0x1D, C64K_Z, S_AS},
    {0x28, C64K_RETURN, S_AS},          // Enter
    {0x29, C64K_RUN_STOP, S_AS},        // Esc
    {0x2A, C64K_INST_DEL, S_AS},        // Backspace
    {0x2B, C64K_CTRL, S_AS},            // Tab
    {0x2C, C64K_SPACE, S_AS},
    {0x39, C64K_SHIFT_LOCK, S_AS},      // Caps Lock
    {0x3A, C64K_F1, S_AS}, {0x3B, C64K_F1, S_ON}, {0x3C, C64K_F3, S_AS}, {0x3D, C64K_F3, S_ON},
    {0x3E, C64K_F5, S_AS}, {0x3F, C64K_F5, S_ON}, {0x40, C64K_F7, S_AS}, {0x41, C64K_F7, S_ON},
    {0x47, C64K_MODE, S_AS},            // Scroll Lock
    {0x4A, C64K_CLR_HOME, S_AS},        // Home
    {0x4B, C64K_RESTORE, S_AS},         // Page Up
    {0x4F, C64K_CRSR_RIGHT, S_AS},      // Right
    {0x50, C64K_CRSR_RIGHT, S_ON},      // Left
    {0x51, C64K_CRSR_DOWN, S_AS},       // Down
    {0x52, C64K_CRSR_DOWN, S_ON},       // Up
    {0x54, C64K_SLASH, S_AS}, {0x55, C64K_ASTERISK, S_AS}, {0x56, C64K_MINUS, S_AS}, {0x57, C64K_PLUS, S_AS},
    {0x58, C64K_RETURN, S_AS},          // keypad Enter
    {0x59, C64K_1, S_AS}, {0x5A, C64K_2, S_AS}, {0x5B, C64K_3, S_AS}, {0x5C, C64K_4, S_AS},
    {0x5D, C64K_5, S_AS}, {0x5E, C64K_6, S_AS}, {0x5F, C64K_7, S_AS}, {0x60, C64K_8, S_AS},
    {0x61, C64K_9, S_AS}, {0x62, C64K_0, S_AS},
    {0x63, C64K_PERIOD, S_AS},          // keypad .
    {0xE0, C64K_CBM, S_AS},             // left Ctrl
    {0xE1, C64K_LSHIFT, S_AS},
    {0xE3, C64K_CBM, S_AS},             // left GUI
    {0xE4, C64K_CTRL, S_AS},            // right Ctrl
    {0xE5, C64K_RSHIFT, S_AS},
};

static const entry_t positional[] = {
    {0x1E, C64K_1, S_AS}, {0x1F, C64K_2, S_AS}, {0x20, C64K_3, S_AS}, {0x21, C64K_4, S_AS},
    {0x22, C64K_5, S_AS}, {0x23, C64K_6, S_AS}, {0x24, C64K_7, S_AS}, {0x25, C64K_8, S_AS},
    {0x26, C64K_9, S_AS}, {0x27, C64K_0, S_AS},
    {0x2D, C64K_PLUS, S_AS},        // -
    {0x2E, C64K_MINUS, S_AS},       // =
    {0x2F, C64K_AT, S_AS},          // [
    {0x30, C64K_ASTERISK, S_AS},    // ]
    {0x31, C64K_UP_ARROW, S_AS},    // backslash
    {0x32, C64K_EQUAL, S_AS},       // ISO #
    {0x33, C64K_COLON, S_AS},       // ;
    {0x34, C64K_SEMICOLON, S_AS},   // '
    {0x35, C64K_LEFT_ARROW, S_AS},  // `
    {0x36, C64K_COMMA, S_AS}, {0x37, C64K_PERIOD, S_AS}, {0x38, C64K_SLASH, S_AS},
    {0x49, C64K_POUND, S_AS},       // Insert
    {0x4C, C64K_EQUAL, S_AS},       // Delete
};

// Symbolic, without and with the PC's Shift.
typedef struct {
    uint8_t usage;
    entry_t plain, shifted;
} sym_t;
#define E(k, s) {0, C64K_##k, s}
#define NO {0, C64K_NONE, 0}
static const sym_t symbolic[] = {
    {0x1E, E(1, S_AS), E(1, S_AS)},              // 1 !
    {0x1F, E(2, S_AS), E(AT, S_OFF)},            // 2 @
    {0x20, E(3, S_AS), E(3, S_AS)},              // 3 #
    {0x21, E(4, S_AS), E(4, S_AS)},              // 4 $
    {0x22, E(5, S_AS), E(5, S_AS)},              // 5 %
    {0x23, E(6, S_AS), E(UP_ARROW, S_OFF)},      // 6 ^
    {0x24, E(7, S_AS), E(6, S_ON)},              // 7 &
    {0x25, E(8, S_AS), E(ASTERISK, S_OFF)},      // 8 *
    {0x26, E(9, S_AS), E(8, S_ON)},              // 9 (
    {0x27, E(0, S_AS), E(9, S_ON)},              // 0 )
    {0x2D, E(MINUS, S_AS), E(LEFT_ARROW, S_OFF)},  // - _
    {0x2E, E(EQUAL, S_AS), E(PLUS, S_OFF)},      // = +
    {0x2F, E(COLON, S_ON), NO},                  // [ {
    {0x30, E(SEMICOLON, S_ON), NO},              // ] }
    {0x31, E(POUND, S_AS), E(POUND, S_AS)},      // backslash |
    {0x33, E(SEMICOLON, S_AS), E(COLON, S_OFF)},   // ; :
    {0x34, E(7, S_ON), E(2, S_ON)},              // ' "
    {0x35, E(LEFT_ARROW, S_AS), NO},             // ` ~
    {0x36, E(COMMA, S_AS), E(COMMA, S_AS)},      // , <
    {0x37, E(PERIOD, S_AS), E(PERIOD, S_AS)},    // . >
    {0x38, E(SLASH, S_AS), E(SLASH, S_AS)},      // / ?
    {0x49, E(INST_DEL, S_ON), E(INST_DEL, S_ON)},  // Insert
    {0x4C, E(INST_DEL, S_OFF), E(INST_DEL, S_OFF)},  // Delete
};

static const entry_t *find(const entry_t *t, size_t n, unsigned u) {
    for (size_t i = 0; i < n; i++) {
        if (t[i].usage == u) {
            return &t[i];
        }
    }
    return NULL;
}

#define N(t) (sizeof(t) / sizeof((t)[0]))

static void test_positional_table(void) {
    for (unsigned u = 0; u < 256; u++) {
        const entry_t *e = find(positional, N(positional), u);
        if (!e) {
            e = find(common, N(common), u);
        }
        for (int shift = 0; shift < 2; shift++) {
            const c64keys_map_t m = c64keys_lookup(C64KEYS_POSITIONAL, (uint8_t)u, shift);
            const uint8_t key = e ? e->key : C64K_NONE;
            CHECK(m.key == key && (!e || m.shift == e->shift), "positional usage %02x shift %d: %s/%u, want %s",
                  u, shift, c64keys_name(m.key), m.shift, c64keys_name(key));
        }
    }
}

static void test_symbolic_table(void) {
    for (unsigned u = 0; u < 256; u++) {
        const sym_t *s = NULL;
        for (size_t i = 0; i < N(symbolic); i++) {
            if (symbolic[i].usage == u) {
                s = &symbolic[i];
            }
        }
        const entry_t *c = find(common, N(common), u);
        for (int shift = 0; shift < 2; shift++) {
            const entry_t *e = s ? (shift ? &s->shifted : &s->plain) : c;
            const uint8_t key = e ? e->key : C64K_NONE;
            const c64keys_map_t m = c64keys_lookup(C64KEYS_SYMBOLIC, (uint8_t)u, shift);
            CHECK(m.key == key && (key == C64K_NONE || m.shift == e->shift),
                  "symbolic usage %02x shift %d: %s/%u, want %s", u, shift, c64keys_name(m.key), m.shift,
                  c64keys_name(key));
        }
    }
}

// Names: one for each matrix position, all different.
static void test_names(void) {
    for (unsigned a = 0; a < 64; a++) {
        CHECK(c64keys_name((uint8_t)a)[0] != 0, "key %u has no name", a);
        for (unsigned b = 0; b < a; b++) {
            CHECK(strcmp(c64keys_name((uint8_t)a), c64keys_name((uint8_t)b)), "keys %u and %u share a name", a, b);
        }
    }
    CHECK(!strcmp(c64keys_name(C64K_RETURN), "RETURN") && !strcmp(c64keys_name(C64K_RUN_STOP), "RUN/STOP") &&
              !strcmp(c64keys_name(C64K_LSHIFT), "left Shift") && !strcmp(c64keys_name(C64K_CBM), "Commodore"),
          "names of the matrix table");
}

// ---- State ----

static c64keys_t k;

static bool report(uint8_t mods, uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t e, uint8_t f) {
    const uint8_t r[8] = {mods, 0, a, b, c, d, e, f};
    return c64keys_boot_report(&k, r);
}
static bool keys1(uint8_t mods, uint8_t a) { return report(mods, a, 0, 0, 0, 0, 0); }

#define LCTRL 0x01
#define LSHIFT 0x02
#define LGUI 0x08
#define RCTRL 0x10
#define RSHIFT 0x20

static void test_press_release(void) {
    c64keys_init(&k, C64KEYS_POSITIONAL);
    CHECK(c64keys_matrix(&k) == 0, "nothing pressed after init");
    CHECK(keys1(0, 0x04), "A changes the matrix");
    CHECK(c64keys_matrix(&k) == B(A), "A");
    CHECK(!keys1(0, 0x04), "A again changes nothing");
    CHECK(keys1(0, 0), "release");
    CHECK(c64keys_matrix(&k) == 0, "released");
    keys1(0, 0x46);  // Print Screen: not mapped
    CHECK(c64keys_matrix(&k) == 0, "unmapped key");
}

static void test_modifiers(void) {
    c64keys_init(&k, C64KEYS_POSITIONAL);
    keys1(LSHIFT, 0);
    CHECK(c64keys_matrix(&k) == B(LSHIFT), "left Shift");
    keys1(RSHIFT, 0);
    CHECK(c64keys_matrix(&k) == B(RSHIFT), "right Shift");
    keys1(LCTRL, 0);
    CHECK(c64keys_matrix(&k) == B(CBM), "left Ctrl is Commodore");
    keys1(LGUI, 0);
    CHECK(c64keys_matrix(&k) == B(CBM), "left GUI is Commodore");
    keys1(RCTRL, 0);
    CHECK(c64keys_matrix(&k) == B(CTRL), "right Ctrl is CTRL");
    keys1(0x04 | 0x40 | 0x80, 0);  // the Alt keys and right GUI
    CHECK(c64keys_matrix(&k) == 0, "Alt and right GUI are not mapped");
    keys1(LSHIFT | LCTRL, 0x04);
    CHECK(c64keys_matrix(&k) == (B(LSHIFT) | B(CBM) | B(A)), "Shift, Commodore and A");
    // Positional: the PC's Shift passes through unchanged.
    keys1(LSHIFT, 0x1F);
    CHECK(c64keys_matrix(&k) == (B(LSHIFT) | B(2)), "positional Shift+2 is C64 Shift+2");
    keys1(0, 0x52);
    CHECK(c64keys_matrix(&k) == (B(CRSR_DOWN) | B(RSHIFT)), "Up is right Shift + CRSR down");
    keys1(LSHIFT, 0x52);
    CHECK(c64keys_matrix(&k) == (B(CRSR_DOWN) | B(LSHIFT)), "Shift+Up adds no second Shift");
    keys1(0, 0x3B);
    CHECK(c64keys_matrix(&k) == (B(F1) | B(RSHIFT)), "F2 is Shift + F1");
}

static void test_symbolic_shift(void) {
    c64keys_init(&k, C64KEYS_SYMBOLIC);
    keys1(LSHIFT, 0x1F);
    CHECK(c64keys_matrix(&k) == B(AT), "Shift+2 is @ without Shift");
    // The mapping is decided at the press (the review of #245): letting go
    // of Shift before the key keeps the @.
    keys1(0, 0x1F);
    CHECK(c64keys_matrix(&k) == B(AT), "@ stays when Shift goes first");
    keys1(0, 0);
    keys1(RSHIFT, 0x1F);
    CHECK(c64keys_matrix(&k) == B(AT), "right Shift+2 too");
    keys1(0, 0x34);
    CHECK(c64keys_matrix(&k) == (B(7) | B(RSHIFT)), "' is Shift+7");
    keys1(LSHIFT, 0x34);
    CHECK(c64keys_matrix(&k) == (B(7) | B(LSHIFT)), "Shift pressed while ' is held: still '");
    keys1(LSHIFT, 0);
    keys1(LSHIFT, 0x34);
    CHECK(c64keys_matrix(&k) == (B(2) | B(LSHIFT)), "\" is Shift+2 with the PC's Shift");
    keys1(LSHIFT, 0x33);
    CHECK(c64keys_matrix(&k) == B(COLON), "Shift+; is :");
    keys1(0, 0x2E);
    CHECK(c64keys_matrix(&k) == B(EQUAL), "=");
    keys1(LSHIFT, 0x2E);
    CHECK(c64keys_matrix(&k) == (B(EQUAL) | B(LSHIFT)), "Shift pressed while = is held: = with Shift");
    keys1(LSHIFT, 0);
    keys1(LSHIFT, 0x2E);
    CHECK(c64keys_matrix(&k) == B(PLUS), "Shift+= is +");
    keys1(0, 0x2E);
    CHECK(c64keys_matrix(&k) == B(PLUS), "+ stays when Shift goes first");
    keys1(LSHIFT, 0x2F);
    CHECK(c64keys_matrix(&k) == B(LSHIFT), "{ has no C64 key: only Shift, which types nothing");
    keys1(LSHIFT, 0x04);
    CHECK(c64keys_matrix(&k) == (B(LSHIFT) | B(A)), "Shift+A as is");
    keys1(LSHIFT | LCTRL, 0x1F);
    CHECK(c64keys_matrix(&k) == (B(CBM) | B(AT)), "Commodore stays when Shift goes");

    // The newest key decides: Shift and A held, then 2.
    keys1(LSHIFT, 0x04);
    report(LSHIFT, 0x04, 0x1F, 0, 0, 0, 0);
    CHECK(c64keys_matrix(&k) == (B(A) | B(AT)), "Shift+A, then 2: @ wins, Shift off");
    report(LSHIFT, 0x04, 0, 0, 0, 0, 0);
    CHECK(c64keys_matrix(&k) == (B(A) | B(LSHIFT)), "2 released: Shift back");
    // The same keys in the other report order: order of pressing counts, not
    // the place in the report.
    report(LSHIFT, 0x1F, 0x04, 0, 0, 0, 0);
    CHECK(c64keys_matrix(&k) == (B(A) | B(AT)), "slot order does not matter");
    report(LSHIFT, 0x1F, 0, 0, 0, 0, 0);
    report(LSHIFT, 0x04, 0x1F, 0, 0, 0, 0);
    CHECK(c64keys_matrix(&k) == (B(A) | B(LSHIFT) | B(AT)), "2 held, then A: A's Shift as is");
    // Shift Lock gives way to an override as well.
    keys1(0, 0);
    keys1(0, 0x39);
    keys1(0, 0);
    keys1(LSHIFT, 0x1F);
    CHECK(c64keys_matrix(&k) == B(AT), "Shift Lock and Shift+2: @");
    keys1(0, 0x34);
    CHECK(c64keys_matrix(&k) == (B(7) | B(LSHIFT)), "Shift Lock and ': no second Shift");
}

static void test_shift_lock(void) {
    c64keys_init(&k, C64KEYS_POSITIONAL);
    CHECK(c64keys_leds(&k) == 0, "LEDs off");
    keys1(0, 0x39);
    CHECK(c64keys_matrix(&k) == B(LSHIFT) && k.shift_lock, "Caps Lock latches left Shift");
    CHECK(c64keys_leds(&k) == 0x02, "Caps Lock LED on");
    keys1(0, 0x39);
    keys1(0, 0x39);
    CHECK(k.shift_lock, "held: no second toggle");
    keys1(0, 0);
    CHECK(c64keys_matrix(&k) == B(LSHIFT), "released: stays latched");
    keys1(0, 0x04);
    CHECK(c64keys_matrix(&k) == (B(LSHIFT) | B(A)), "Shift Lock + A");
    keys1(LSHIFT, 0x04);
    CHECK(c64keys_matrix(&k) == (B(LSHIFT) | B(A)), "and with the PC's Shift too");
    keys1(RSHIFT, 0);
    CHECK(c64keys_matrix(&k) == (B(LSHIFT) | B(RSHIFT)), "right Shift adds to it");
    keys1(0, 0x39);
    CHECK(c64keys_matrix(&k) == 0 && !k.shift_lock && c64keys_leds(&k) == 0, "second press unlatches");
}

static void test_rollover(void) {
    c64keys_init(&k, C64KEYS_POSITIONAL);
    report(LSHIFT, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09);
    const uint64_t six = B(A) | B(B) | B(C) | B(D) | B(E) | B(F) | B(LSHIFT);
    CHECK(c64keys_matrix(&k) == six, "six keys and Shift");
    // A seventh key: the keyboard sends ErrorRollOver in every slot.
    CHECK(!report(LSHIFT, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01), "rollover error changes nothing");
    CHECK(c64keys_matrix(&k) == six, "rollover error keeps the keys");
    report(0, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01);
    CHECK(c64keys_matrix(&k) == (six & ~B(LSHIFT)), "but takes the modifiers");
    report(0, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02);
    CHECK(c64keys_matrix(&k) == (six & ~B(LSHIFT)), "POST fail keeps them");
    report(0, 0x03, 0, 0, 0, 0, 0);
    CHECK(c64keys_matrix(&k) == (six & ~B(LSHIFT)), "undefined error in one slot too");
    report(0, 0x05, 0x06, 0, 0, 0, 0);
    CHECK(c64keys_matrix(&k) == (B(B) | B(C)), "good report again");
    report(0, 0, 0, 0, 0, 0, 0);
    CHECK(c64keys_matrix(&k) == 0, "all released");
    // Keys that join in the matrix (a rectangle): passed on, the matrix
    // model does the ghosting.
    report(0, 0x04, 0x1A, 0x16, 0, 0, 0);  // A (1,2), W (1,1), S (1,5)
    CHECK(c64keys_matrix(&k) == (B(A) | B(W) | B(S)), "no filtering of keys in one column");
}

static void test_list_and_bitmap(void) {
    c64keys_init(&k, C64KEYS_POSITIONAL);
    const uint8_t list[10] = {0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0, 0};
    c64keys_usages(&k, 0, list, sizeof(list));
    CHECK(c64keys_matrix(&k) == (B(A) | B(B) | B(C) | B(D) | B(E) | B(F) | B(G) | B(H)),
          "a list of 8 keys, 0 skipped");
    // ErrorRollOver in every slot (the phantom state): the keys stay, and
    // only the modifiers are taken, as in the boot protocol.
    const uint8_t phantom[6] = {0x01, 0x01, 0x01, 0x01, 0x01, 0x01};
    c64keys_usages(&k, LSHIFT, phantom, sizeof(phantom));
    CHECK(c64keys_matrix(&k) == (B(A) | B(B) | B(C) | B(D) | B(E) | B(F) | B(G) | B(H) | B(LSHIFT)),
          "a report protocol phantom state keeps the keys");
    c64keys_usages(&k, 0, list, sizeof(list));
    CHECK(k.n_down == 8, "and nothing is pressed again: %u held", k.n_down);
    uint8_t bitmap[32] = {0};
    bitmap[0x04 / 8] |= 1u << (0x04 % 8);
    bitmap[0xE1 / 8] |= 1u << (0xE1 % 8);
    c64keys_bitmap(&k, 0, bitmap, sizeof(bitmap));
    CHECK(c64keys_matrix(&k) == (B(A) | B(LSHIFT)), "bitmap with A and left Shift");
    c64keys_bitmap(&k, RCTRL, bitmap, 16);  // shorter bitmap: no modifier bits
    CHECK(c64keys_matrix(&k) == (B(A) | B(CTRL)), "short bitmap and the modifier byte");
    // More keys than the library holds: the first ones count, no overflow.
    uint8_t many[64];
    for (unsigned i = 0; i < 64; i++) {
        many[i] = (uint8_t)(0x04 + i);
    }
    c64keys_usages(&k, 0, many, sizeof(many));
    CHECK(k.n_down == C64KEYS_MAX_DOWN, "held keys capped at %u", C64KEYS_MAX_DOWN);
    CHECK(c64keys_matrix(&k) & B(A), "first keys kept");
}

static void test_unplug(void) {
    c64keys_init(&k, C64KEYS_SYMBOLIC);
    keys1(0, 0x39);
    report(LSHIFT | LCTRL, 0x04, 0x05, 0x4B, 0, 0, 0);
    CHECK(c64keys_matrix(&k) != 0, "keys down");
    c64keys_unplug(&k);
    CHECK(c64keys_matrix(&k) == 0, "unplug releases every key");
    CHECK(!k.shift_lock && c64keys_leds(&k) == 0x04, "Shift Lock off, symbolic stays");
    CHECK(!c64keys_take_restore(&k), "no RESTORE left over");
    keys1(0, 0x04);
    CHECK(c64keys_matrix(&k) == B(A), "a new keyboard starts clean");
}

static void test_restore(void) {
    c64keys_init(&k, C64KEYS_POSITIONAL);
    CHECK(!c64keys_take_restore(&k), "no request after init");
    CHECK(!keys1(0, 0x4B), "Page Up is not in the matrix");
    CHECK(c64keys_matrix(&k) == 0, "matrix empty");
    CHECK(c64keys_take_restore(&k), "Page Up requests RESTORE");
    CHECK(!c64keys_take_restore(&k), "once");
    keys1(0, 0x4B);
    CHECK(!c64keys_take_restore(&k), "held: no new request");
    keys1(0, 0);
    report(0, 0x29, 0x4B, 0, 0, 0, 0);  // RUN/STOP + RESTORE
    CHECK(c64keys_matrix(&k) == B(RUN_STOP) && c64keys_take_restore(&k), "RUN/STOP + RESTORE");
    keys1(0, 0);
    keys1(0, 0x4B);
    CHECK(c64keys_take_restore(&k), "a new press, a new request");
}

static void test_mode_switch(void) {
    c64keys_init(&k, C64KEYS_POSITIONAL);
    keys1(0, 0x34);
    CHECK(c64keys_matrix(&k) == B(SEMICOLON), "positional '");
    keys1(0, 0x47);
    CHECK(k.mode == C64KEYS_SYMBOLIC && c64keys_leds(&k) == 0x04, "Scroll Lock switches to symbolic");
    keys1(0, 0x34);
    CHECK(c64keys_matrix(&k) == (B(7) | B(RSHIFT)), "symbolic '");
    keys1(0, 0);
    keys1(0, 0x47);
    CHECK(k.mode == C64KEYS_POSITIONAL && c64keys_leds(&k) == 0, "and back");
    keys1(0, 0x34);
    c64keys_set_mode(&k, C64KEYS_SYMBOLIC);
    CHECK(c64keys_matrix(&k) == B(SEMICOLON), "a held key keeps its mapping through set_mode");
    keys1(0, 0);
    keys1(0, 0x34);
    CHECK(c64keys_matrix(&k) == (B(7) | B(RSHIFT)), "the next press is symbolic");
}

// c64keys_step() (the review of #245): a change of the keys and of Shift
// comes in two words, each held for a KERNAL scan.
static uint32_t t_us;
static uint64_t step(uint32_t dt) {
    t_us += dt;
    return c64keys_step(&k, t_us);
}

static void test_staging(void) {
    c64keys_init(&k, C64KEYS_SYMBOLIC);
    t_us = 1000;
    keys1(LSHIFT, 0);
    CHECK(step(0) == B(LSHIFT), "Shift alone: at once");
    keys1(LSHIFT, 0x1F);
    CHECK(step(1) == 0, "Shift+2: Shift goes first");
    CHECK(c64keys_busy(&k), "busy");
    CHECK(step(C64KEYS_STAGE_US - 10) == 0, "held for a scan");
    CHECK(step(20) == B(AT), "then @");
    CHECK(!c64keys_busy(&k), "done");
    keys1(LSHIFT, 0);
    CHECK(step(1) == 0, "2 released: the key goes first");
    CHECK(step(C64KEYS_STAGE_US) == B(LSHIFT), "then Shift comes back");
    keys1(0, 0);
    CHECK(step(1) == 0, "Shift released: at once");
    // Keys alone change at once, also several in a row.
    keys1(0, 0x04);
    CHECK(step(1) == B(A), "A at once");
    report(0, 0x04, 0x05, 0, 0, 0, 0);
    CHECK(step(1) == (B(A) | B(B)), "B at once");
    keys1(0, 0);
    CHECK(step(1) == 0, "released at once");
    // Positional: Up held (right Shift + CRSR down), then A: right Shift goes
    // before A comes.
    c64keys_init(&k, C64KEYS_POSITIONAL);
    keys1(0, 0x52);
    CHECK(step(1) == B(RSHIFT), "Up: right Shift first");
    CHECK(step(C64KEYS_STAGE_US) == (B(CRSR_DOWN) | B(RSHIFT)), "then CRSR down");
    report(0, 0x52, 0x04, 0, 0, 0, 0);
    CHECK(step(1) == B(CRSR_DOWN), "Up held, A pressed: Shift goes first");
    CHECK(step(C64KEYS_STAGE_US) == (B(CRSR_DOWN) | B(A)), "then A");
    // Unplugged: the word goes to no keys in steps too.
    c64keys_unplug(&k);
    CHECK(step(1) == 0, "unplugged: no keys");

    // Whatever comes, two words in a row never differ in both the keys and
    // Shift, so a change in the middle of a scan cannot mix them.
    static const uint8_t pool[] = {0x1F, 0x34, 0x2E, 0x33, 0x2F, 0x04, 0x52, 0x50, 0x3B, 0x49, 0x4C, 0x2D};
    unsigned seed = 12345, bad = 0, transitions = 0;
    for (int mode = 0; mode < 2; mode++) {
        c64keys_init(&k, mode ? C64KEYS_SYMBOLIC : C64KEYS_POSITIONAL);
        uint64_t last = 0;
        for (unsigned i = 0; i < 20000; i++) {
            seed = seed * 1103515245u + 12345u;
            const unsigned r = seed >> 16;
            const uint8_t mods = (uint8_t)((r & 1 ? LSHIFT : 0) | (r & 2 ? RSHIFT : 0) | (r & 4 && r & 8 ? LCTRL : 0));
            report(mods, r & 16 ? pool[(r >> 5) % sizeof(pool)] : 0, r & 32 && r & 64 ? pool[(r >> 9) % sizeof(pool)] : 0,
                   0, 0, 0, 0);
            for (unsigned j = 0; j < 1 + (r >> 12) % 4; j++) {
                const uint64_t w = step((r >> 3) % 2 ? 1000 : 25000);
                if (w != last) {
                    transitions++;
                    const uint64_t sh = B(LSHIFT) | B(RSHIFT);
                    if ((w & ~sh) != (last & ~sh) && (w & sh) != (last & sh)) {
                        bad++;
                    }
                    last = w;
                }
            }
        }
        for (unsigned j = 0; j < 4; j++) {
            last = step(C64KEYS_STAGE_US);
        }
        CHECK(last == c64keys_matrix(&k), "mode %d: the word reaches the matrix", mode);
    }
    CHECK(bad == 0 && transitions > 1000, "%u of %u changes mixed keys and Shift", bad, transitions);
}

// The key word through CIA 1's matrix model, scanned as the KERNAL does: one
// column (port A line) low at a time, the rows read on port B.
static uint8_t scan(uint64_t keys, unsigned col) {
    static cia_matrix_t m;
    cia_matrix_set(&m, keys);
    const uint32_t lines = cia_matrix_resolve(&m, (0xFFu & ~(1u << col)) | 0xFF00u);
    return (uint8_t)~(lines >> 8);
}

static void test_through_matrix(void) {
    c64keys_init(&k, C64KEYS_POSITIONAL);
    keys1(0, 0x28);
    CHECK(scan(c64keys_matrix(&k), 0) == 0x02 && scan(c64keys_matrix(&k), 1) == 0, "RETURN: column 0, row 1");
    report(LSHIFT, 0x29, 0, 0, 0, 0, 0);
    CHECK(scan(c64keys_matrix(&k), 7) == 0x80 && scan(c64keys_matrix(&k), 1) == 0x80,
          "RUN/STOP: column 7 row 7, left Shift: column 1 row 7");
    c64keys_init(&k, C64KEYS_SYMBOLIC);
    keys1(LSHIFT, 0x1F);
    CHECK(scan(c64keys_matrix(&k), 5) == 0x40 && scan(c64keys_matrix(&k), 1) == 0, "@: column 5 row 6, no Shift");
}

int main(void) {
    static const struct {
        const char *name;
        void (*fn)(void);
    } tests[] = {
        {"positional table", test_positional_table},
        {"symbolic table", test_symbolic_table},
        {"names", test_names},
        {"press and release", test_press_release},
        {"modifiers", test_modifiers},
        {"symbolic Shift", test_symbolic_shift},
        {"Shift Lock", test_shift_lock},
        {"rollover and errors", test_rollover},
        {"usage list and bitmap", test_list_and_bitmap},
        {"unplug", test_unplug},
        {"RESTORE", test_restore},
        {"staged changes", test_staging},
        {"mapping switch", test_mode_switch},
        {"through the matrix", test_through_matrix},
    };
    for (size_t i = 0; i < N(tests); i++) {
        const unsigned f = failures;
        tests[i].fn();
        printf("%-24s %s\n", tests[i].name, failures == f ? "ok" : "FAILED");
    }
    printf("%u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
