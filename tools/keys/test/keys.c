// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of the USB keyboard mapping (#12): every entry of both mappings
// against tables written out here from the README, then the state: Shift
// overrides, Shift Lock, rollover, error reports, unplugging, RESTORE and the
// mapping switch, the keys through CIA 1's matrix model, and short taps
// against a model of the KERNAL's scan.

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
// comes in two words, further apart than a KERNAL scan is long.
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
    CHECK(step(C64KEYS_HOLD_US - 1) == B(AT), "2 released: held for a scan");
    CHECK(step(1) == 0, "the key goes first");
    CHECK(step(C64KEYS_STAGE_US) == B(LSHIFT), "then Shift comes back");
    keys1(0, 0);
    step(C64KEYS_HOLD_US);
    CHECK(step(1) == 0, "Shift released: at once");
    step(C64KEYS_STAGE_US);
    // Keys alone change at once, also several in a row.
    keys1(0, 0x04);
    CHECK(step(1) == B(A), "A at once");
    report(0, 0x04, 0x05, 0, 0, 0, 0);
    CHECK(step(1) == (B(A) | B(B)), "B at once");
    keys1(0, 0);
    CHECK(step(C64KEYS_HOLD_US - 2) == (B(A) | B(B)), "both too new");
    CHECK(step(1) == B(B), "A released, B is newer");
    CHECK(step(1) == 0, "both released");
    step(C64KEYS_HOLD_US);
    // Taps shorter than the hold time come one after the other, all of them.
    keys1(0, 0x04);
    keys1(0, 0);
    keys1(0, 0x05);
    keys1(0, 0);
    CHECK(c64keys_busy(&k), "taps that are over already are still to come");
    CHECK(step(1) == B(A), "the first one");
    CHECK(step(C64KEYS_HOLD_US - 1) == B(A), "still down");
    CHECK(step(1) == B(B), "then the next one");
    CHECK(c64keys_busy(&k), "busy with it");
    CHECK(step(C64KEYS_HOLD_US) == 0 && !c64keys_busy(&k), "and up");
    keys1(0, 0x04);
    step(1);
    step(C64KEYS_HOLD_US);
    keys1(0, 0);
    CHECK(step(1) == 0, "released at once after a longer press");
    step(C64KEYS_HOLD_US);
    keys1(LSHIFT, 0);
    keys1(0, 0);
    CHECK(step(1) == B(LSHIFT) && step(C64KEYS_HOLD_US - 1) == B(LSHIFT) && step(1) == 0, "a tap on Shift alone");
    step(C64KEYS_STAGE_US);
    // Unplugged: what is still to come does not come.
    keys1(0, 0x04);
    keys1(0, 0);
    keys1(0, 0x05);
    step(1);
    c64keys_unplug(&k);
    CHECK(step(C64KEYS_HOLD_US) == 0 && !c64keys_busy(&k), "unplugged with a key to come");
    step(C64KEYS_HOLD_US);
    // One key for another in the same report.
    keys1(0, 0x04);
    step(1);
    keys1(0, 0x05);
    CHECK(step(1) == B(A) && step(C64KEYS_HOLD_US - 1) == B(B), "not both at once");
    keys1(0, 0);
    step(C64KEYS_HOLD_US);
    // The same key twice: up for a scan in between. Another key can go down.
    step(C64KEYS_HOLD_US);
    keys1(0, 0x04);
    step(1);
    keys1(0, 0);
    CHECK(step(C64KEYS_HOLD_US) == 0, "A up");
    report(0, 0x04, 0x05, 0, 0, 0, 0);
    CHECK(step(1) == B(B) && c64keys_busy(&k), "B goes down, A waits");
    CHECK(step(C64KEYS_HOLD_US - 2) == B(B) && step(1) == (B(A) | B(B)), "then A");
    step(C64KEYS_HOLD_US);
    keys1(0, 0);
    step(1);
    // More changes than the queue takes: the last word counts.
    for (unsigned i = 0; i < 3 * C64KEYS_QUEUE; i++) {
        keys1(0, i % 2 ? 0 : 0x04);
    }
    keys1(0, 0x05);
    for (unsigned i = 0; i < 100; i++) {
        step(C64KEYS_HOLD_US);
    }
    CHECK(step(1) == B(B) && !c64keys_busy(&k), "the last keys after too many changes");
    // Positional: Up held (right Shift + CRSR down), then A: right Shift goes
    // before A comes.
    c64keys_init(&k, C64KEYS_POSITIONAL);
    keys1(0, 0x52);
    CHECK(step(1) == B(RSHIFT), "Up: right Shift first");
    CHECK(step(C64KEYS_STAGE_US) == (B(CRSR_DOWN) | B(RSHIFT)), "then CRSR down");
    step(C64KEYS_STAGE_US);
    report(0, 0x52, 0x04, 0, 0, 0, 0);
    CHECK(step(1) == B(CRSR_DOWN), "Up held, A pressed: Shift goes first");
    CHECK(step(C64KEYS_STAGE_US) == (B(CRSR_DOWN) | B(A)), "then A");
    // Unplugged: the word goes to no keys in steps too.
    c64keys_unplug(&k);
    CHECK(c64keys_matrix(&k) == 0, "unplugged: no keys");
    CHECK(step(C64KEYS_HOLD_US) == 0 && !c64keys_busy(&k), "nor on the matrix");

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
        for (unsigned j = 0; j < 3 * C64KEYS_QUEUE; j++) {
            last = step(C64KEYS_HOLD_US);
        }
        CHECK(last == c64keys_matrix(&k), "mode %d: the word reaches the matrix", mode);
    }
    CHECK(bad == 0 && transitions > 1000, "%u of %u changes mixed keys and Shift", bad, transitions);
}

// The words that come out after reports in a row without a step in between, up
// to `most`; each differs from the one before.
static unsigned words(uint64_t *w, unsigned most) {
    unsigned n = 0;
    uint64_t last = 0;
    for (unsigned i = 0; i < 1000; i++) {
        const uint64_t now = step(1000);
        if (now != last && n < most) {
            w[n++] = now;
        }
        last = now;
    }
    CHECK(!c64keys_busy(&k), "all words are out");
    return n;
}

// The limit of the queue: 16 changes (README, Short taps) all come out in their
// order; of more, the first ones and the last one do. Taps of A, B, C ... in a
// row: each key comes in the step in which the one before is released.
static void test_queue(void) {
    const uint64_t tapped[8] = {B(A), B(B), B(C), B(D), B(E), B(F), B(G), B(H)};
    uint64_t w[64];
    c64keys_init(&k, C64KEYS_SYMBOLIC);
    t_us = 1000;
    for (unsigned i = 0; i < 16; i++) {
        keys1(0, i % 2 ? 0 : (uint8_t)(0x04 + i / 2));
    }
    unsigned n = words(w, 64);
    CHECK(n == 9 && !memcmp(w, tapped, sizeof(tapped)) && w[8] == 0, "16 changes: %u words, not all 8 keys", n);
    // Seven more, the last one a key that stays down.
    for (unsigned i = 0; i < 22; i++) {
        keys1(0, i % 2 ? 0 : (uint8_t)(0x04 + i / 2));
    }
    keys1(0, 0x1D);
    n = words(w, 64);
    CHECK(n == 9 && !memcmp(w, tapped, sizeof(tapped)), "23 changes: %u words, not the first keys", n);
    CHECK(n && w[n - 1] == B(Z) && c64keys_matrix(&k) == B(Z), "23 changes: the last keys count");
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

// ---- The KERNAL's scan --------------------------------------------------------

// SCNKEY ($EA87): a look at all columns, then one column after the other,
// 16 cycles for each key and 30 more for each column; `stretch` for bad lines
// and interrupts (in percent). It takes the last key that is down, with the
// Shift state of the same scan, and types it if it is not the one before.
// The jiffy interrupt is CIA 1's timer: 16,421 cycles at PAL, 17,045 at NTSC.
// The third is a program that scans once a PAL frame.
static const struct {
    const char *name;
    double period_us, cycle_us;
} scans[] = {
    {"PAL", 16422 / 0.985248, 1 / 0.985248},
    {"NTSC", 17046 / 1.022727, 1 / 1.022727},
    {"PAL frame", 19656 / 0.985248, 1 / 0.985248},
};

// Reports at given times, a call of c64keys_step() every millisecond.
typedef struct {
    uint32_t at;
    uint8_t mods, usage;
} event_t;
static const event_t *events;
static unsigned n_events, next_event;
static uint32_t t_step;
static uint64_t word;

static uint64_t word_at(uint32_t t) {
    while ((int32_t)(t - t_step) >= 0) {
        while (next_event < n_events && events[next_event].at <= t_step) {
            keys1(events[next_event].mods, events[next_event].usage);
            next_event++;
        }
        word = c64keys_step(&k, t_step);
        t_step += 1000;
    }
    return word;
}

typedef struct {
    uint8_t key;
    bool shift;
} typed_t;

// Runs the events and scans for `us`; returns how many keys were typed.
static unsigned type(c64keys_mode_t mode, const event_t *e, unsigned n, uint32_t us, unsigned s, unsigned stretch,
                     uint32_t phase, typed_t *out, unsigned max) {
    c64keys_init(&k, mode);
    events = e;
    n_events = n;
    next_event = 0;
    t_step = 0;
    word = 0;
    unsigned count = 0;
    uint8_t before = 64;
    for (double t0 = phase; t0 < us; t0 += scans[s].period_us) {
        uint8_t key = 64;
        bool shift = false;
        if (word_at((uint32_t)t0)) {
            for (unsigned c = 0; c < 8; c++) {
                const double t = t0 + (60 + 158 * c) * scans[s].cycle_us * stretch / 100;
                const uint8_t rows = (uint8_t)(word_at((uint32_t)t) >> (8 * c));
                for (unsigned i = 0; i < 8; i++) {
                    if (rows & (1u << i)) {
                        const uint8_t code = C64KEY(c, i);
                        if (code == C64K_LSHIFT || code == C64K_RSHIFT) {
                            shift = true;
                        } else if (code != C64K_CBM && code != C64K_CTRL) {
                            key = code;
                        }
                    }
                }
            }
        }
        if (key != before && key != 64 && count < max) {
            out[count++] = (typed_t){key, shift};
        }
        before = key;
    }
    return count;
}

#define PHASE_US 250u
static void test_scan(void) {
    static const uint32_t taps[] = {1000, 4000, 8000, 16000, 24000, 40000, 56000, 100000};
    unsigned cases = 0, bad = 0, shifted = 0;
    for (int mode = 0; mode < 2; mode++) {
        for (unsigned u = 4; u < 0x64; u++) {
            for (int pc_shift = 0; pc_shift < 3; pc_shift++) {
                const c64keys_map_t m = c64keys_lookup((c64keys_mode_t)mode, (uint8_t)u, pc_shift > 0);
                if (m.key >= 64 || m.key == C64K_CTRL || m.key == C64K_CBM) {
                    continue;
                }
                const bool shift = m.shift == S_ON || (m.shift == S_AS && pc_shift);
                shifted += shift;
                for (unsigned i = 0; i < N(taps); i++) {
                    // The PC's Shift key: none, in the same reports as the
                    // key, or held since before it and until after it.
                    const uint8_t mods = pc_shift ? LSHIFT : 0, held = pc_shift == 2 ? LSHIFT : 0;
                    const event_t e[] = {
                        {1000, held, 0}, {43000, mods, (uint8_t)u}, {43000 + taps[i], held, 0}, {180000, 0, 0}};
                    for (unsigned s = 0; s < N(scans); s++) {
                        for (uint32_t phase = 0; phase < 20000; phase += PHASE_US) {
                            typed_t t[4];
                            const unsigned stretch = phase / PHASE_US % 2 ? 100 : 250;
                            const unsigned n =
                                type((c64keys_mode_t)mode, e, N(e), 220000, s, stretch, phase + mode * 97, t, 4);
                            cases++;
                            if (n != 1 || t[0].key != m.key || t[0].shift != shift) {
                                if (!bad++) {
                                    printf("  %s: usage %02x mode %d Shift %d, tap %u us, phase %u: %u keys\n",
                                           scans[s].name, u, mode, pc_shift, (unsigned)taps[i], (unsigned)phase, n);
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    CHECK(!bad && cases > 100000 && shifted > 20, "%u of %u taps typed wrong", bad, cases);

    // Quick taps in a row: Up, A, Shift+B, F2, Left. All typed, in order.
    static const event_t row[] = {{2000, 0, 0x52},       {12000, 0, 0}, {20000, 0, 0x04}, {30000, 0, 0},
                                  {38000, LSHIFT, 0x05}, {48000, 0, 0}, {56000, 0, 0x3B}, {66000, 0, 0},
                                  {74000, 0, 0x50},      {84000, 0, 0}};
    static const typed_t want[] = {
        {C64K_CRSR_DOWN, true}, {C64K_A, false}, {C64K_B, true}, {C64K_F1, true}, {C64K_CRSR_RIGHT, true}};
    // And without Shift, from the first column of the scan to the last: with two of
    // them down at once, a scan would take only the later one.
    static const event_t plain[] = {{2000, 0, 0x28},  {10000, 0, 0}, {18000, 0, 0x04},
                                    {26000, 0, 0},    {34000, 0, 0x14}, {42000, 0, 0}};
    static const typed_t want_plain[] = {{C64K_RETURN, false}, {C64K_A, false}, {C64K_Q, false}};
    for (int which = 0; which < 2; which++) {
        const typed_t *const w = which ? want_plain : want;
        const unsigned n_want = which ? N(want_plain) : N(want);
        bad = 0;
        for (unsigned s = 0; s < N(scans); s++) {
            for (uint32_t phase = 0; phase < 20000; phase += 50) {
                typed_t t[8];
                const unsigned n = type(C64KEYS_POSITIONAL, which ? plain : row, which ? N(plain) : N(row), 600000, s,
                                        150, phase, t, 8);
                bool ok = n == n_want;
                for (unsigned i = 0; ok && i < n; i++) {
                    ok = t[i].key == w[i].key && t[i].shift == w[i].shift;
                }
                bad += !ok;
            }
        }
        CHECK(!bad, "quick taps in a row (%d): %u phases wrong", which, bad);
    }

    // One key twice, with a short gap (#400), without and with Shift.
    static const uint32_t gaps[] = {1000, 8000, 16000, 24000, 40000};
    for (unsigned g = 0; g < N(gaps); g++) {
        for (int shift = 0; shift < 2; shift++) {
            const uint32_t d = gaps[g];
            const uint8_t mods = shift ? LSHIFT : 0;
            const event_t twice[] = {
                {2000, mods, 0x04}, {2000 + d, mods, 0}, {2000 + 2 * d, mods, 0x04}, {2000 + 3 * d, 0, 0}};
            bad = 0;
            for (unsigned s = 0; s < N(scans); s++) {
                for (uint32_t phase = 0; phase < 20000; phase += 50) {
                    typed_t t[4];
                    const unsigned n = type(C64KEYS_POSITIONAL, twice, N(twice), 400000, s, 150, phase, t, 4);
                    bad += n != 2 || t[0].key != C64K_A || t[1].key != C64K_A || t[0].shift != shift ||
                           t[1].shift != shift;
                }
            }
            CHECK(!bad, "one key twice, %u us apart, Shift %d: %u phases wrong", (unsigned)d, shift, bad);
        }
    }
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
        {"full queue", test_queue},
        {"mapping switch", test_mode_switch},
        {"through the matrix", test_through_matrix},
        {"short taps", test_scan},
    };
    for (size_t i = 0; i < N(tests); i++) {
        const unsigned f = failures;
        tests[i].fn();
        printf("%-24s %s\n", tests[i].name, failures == f ? "ok" : "FAILED");
    }
    printf("%u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
