// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// USB keyboard to C64 keyboard, see c64keys.h and README.md.

#include "c64keys.h"

#include <string.h>

#define ON C64KEYS_SHIFT_ON
#define OFF C64KEYS_SHIFT_OFF
#define M(k, s) {(uint8_t)(k), (uint8_t)(s)}
#define NONE M(C64K_NONE, 0)

// HID usages (USB HID Usage Tables, Keyboard/Keypad page 0x07).
enum {
    U_A = 0x04, U_1 = 0x1E, U_0 = 0x27, U_ENTER = 0x28, U_ESC = 0x29, U_BACKSPACE = 0x2A, U_TAB = 0x2B,
    U_SPACE = 0x2C, U_MINUS = 0x2D, U_EQUAL = 0x2E, U_LBRACKET = 0x2F, U_RBRACKET = 0x30, U_BACKSLASH = 0x31,
    U_NONUS_HASH = 0x32, U_SEMICOLON = 0x33, U_QUOTE = 0x34, U_GRAVE = 0x35, U_COMMA = 0x36, U_PERIOD = 0x37,
    U_SLASH = 0x38, U_CAPS = 0x39, U_F1 = 0x3A, U_SCROLL = 0x47, U_INSERT = 0x49, U_HOME = 0x4A, U_PGUP = 0x4B,
    U_DELETE = 0x4C, U_RIGHT = 0x4F, U_LEFT = 0x50, U_DOWN = 0x51, U_UP = 0x52, U_KP_SLASH = 0x54,
    U_KP_STAR = 0x55, U_KP_MINUS = 0x56, U_KP_PLUS = 0x57, U_KP_ENTER = 0x58, U_KP_1 = 0x59, U_KP_0 = 0x62,
    U_KP_PERIOD = 0x63, U_LCTRL = 0xE0, U_LSHIFT = 0xE1, U_LGUI = 0xE3, U_RCTRL = 0xE4, U_RSHIFT = 0xE5,
};

static const uint8_t letters[26] = {
    C64K_A, C64K_B, C64K_C, C64K_D, C64K_E, C64K_F, C64K_G, C64K_H, C64K_I, C64K_J, C64K_K, C64K_L, C64K_M,
    C64K_N, C64K_O, C64K_P, C64K_Q, C64K_R, C64K_S, C64K_T, C64K_U, C64K_V, C64K_W, C64K_X, C64K_Y, C64K_Z,
};
// 1 to 9, then 0: the order of the usages.
static const uint8_t digits[10] = {C64K_1, C64K_2, C64K_3, C64K_4, C64K_5, C64K_6, C64K_7, C64K_8, C64K_9, C64K_0};

// The keys that are the same in both mappings.
static c64keys_map_t common(uint8_t u) {
    if (u >= U_A && u < U_A + 26) {
        return (c64keys_map_t)M(letters[u - U_A], 0);
    }
    if (u >= U_KP_1 && u <= U_KP_0) {
        return (c64keys_map_t)M(digits[u - U_KP_1], 0);
    }
    if (u >= U_F1 && u < U_F1 + 8) {  // F2 = Shift + F1, and so on
        static const uint8_t f[4] = {C64K_F1, C64K_F3, C64K_F5, C64K_F7};
        const unsigned i = u - U_F1;
        return (c64keys_map_t)M(f[i / 2], i % 2 ? ON : 0);
    }
    switch (u) {
    case U_ENTER:
    case U_KP_ENTER:
        return (c64keys_map_t)M(C64K_RETURN, 0);
    case U_ESC:
        return (c64keys_map_t)M(C64K_RUN_STOP, 0);
    case U_BACKSPACE:
        return (c64keys_map_t)M(C64K_INST_DEL, 0);
    case U_TAB:
    case U_RCTRL:
        return (c64keys_map_t)M(C64K_CTRL, 0);
    case U_LCTRL:
    case U_LGUI:
        return (c64keys_map_t)M(C64K_CBM, 0);
    case U_LSHIFT:
        return (c64keys_map_t)M(C64K_LSHIFT, 0);
    case U_RSHIFT:
        return (c64keys_map_t)M(C64K_RSHIFT, 0);
    case U_SPACE:
        return (c64keys_map_t)M(C64K_SPACE, 0);
    case U_CAPS:
        return (c64keys_map_t)M(C64K_SHIFT_LOCK, 0);
    case U_SCROLL:
        return (c64keys_map_t)M(C64K_MODE, 0);
    case U_HOME:
        return (c64keys_map_t)M(C64K_CLR_HOME, 0);
    case U_PGUP:
        return (c64keys_map_t)M(C64K_RESTORE, 0);
    case U_RIGHT:
        return (c64keys_map_t)M(C64K_CRSR_RIGHT, 0);
    case U_LEFT:
        return (c64keys_map_t)M(C64K_CRSR_RIGHT, ON);
    case U_DOWN:
        return (c64keys_map_t)M(C64K_CRSR_DOWN, 0);
    case U_UP:
        return (c64keys_map_t)M(C64K_CRSR_DOWN, ON);
    case U_KP_SLASH:
        return (c64keys_map_t)M(C64K_SLASH, 0);
    case U_KP_STAR:
        return (c64keys_map_t)M(C64K_ASTERISK, 0);
    case U_KP_MINUS:
        return (c64keys_map_t)M(C64K_MINUS, 0);
    case U_KP_PLUS:
        return (c64keys_map_t)M(C64K_PLUS, 0);
    case U_KP_PERIOD:
        return (c64keys_map_t)M(C64K_PERIOD, 0);
    default:
        return (c64keys_map_t)NONE;
    }
}

// Positional: the C64 key in the same place on a US keyboard.
static c64keys_map_t positional(uint8_t u) {
    if (u >= U_1 && u <= U_0) {
        return (c64keys_map_t)M(digits[u - U_1], 0);
    }
    switch (u) {
    case U_GRAVE:
        return (c64keys_map_t)M(C64K_LEFT_ARROW, 0);
    case U_MINUS:
        return (c64keys_map_t)M(C64K_PLUS, 0);
    case U_EQUAL:
        return (c64keys_map_t)M(C64K_MINUS, 0);
    case U_LBRACKET:
        return (c64keys_map_t)M(C64K_AT, 0);
    case U_RBRACKET:
        return (c64keys_map_t)M(C64K_ASTERISK, 0);
    case U_BACKSLASH:
        return (c64keys_map_t)M(C64K_UP_ARROW, 0);
    case U_SEMICOLON:
        return (c64keys_map_t)M(C64K_COLON, 0);
    case U_QUOTE:
        return (c64keys_map_t)M(C64K_SEMICOLON, 0);
    case U_NONUS_HASH:  // ISO keyboards: the key left of Enter, where the C64 has '='
    case U_DELETE:
        return (c64keys_map_t)M(C64K_EQUAL, 0);
    case U_INSERT:
        return (c64keys_map_t)M(C64K_POUND, 0);
    case U_COMMA:
        return (c64keys_map_t)M(C64K_COMMA, 0);
    case U_PERIOD:
        return (c64keys_map_t)M(C64K_PERIOD, 0);
    case U_SLASH:
        return (c64keys_map_t)M(C64K_SLASH, 0);
    default:
        return common(u);
    }
}

// Symbolic: the character on a US PC key. Unshifted, then with Shift.
static c64keys_map_t symbolic(uint8_t u, bool shift) {
    if (u >= U_1 && u <= U_0) {
        if (!shift) {
            return (c64keys_map_t)M(digits[u - U_1], 0);
        }
        // ! @ # $ % ^ & * ( )
        static const c64keys_map_t shifted[10] = {
            M(C64K_1, 0),        M(C64K_AT, OFF), M(C64K_3, 0), M(C64K_4, 0), M(C64K_5, 0),
            M(C64K_UP_ARROW, OFF), M(C64K_6, ON), M(C64K_ASTERISK, OFF), M(C64K_8, ON), M(C64K_9, ON),
        };
        return shifted[u - U_1];
    }
    switch (u) {
    case U_MINUS:  // - _
        return shift ? (c64keys_map_t)M(C64K_LEFT_ARROW, OFF) : (c64keys_map_t)M(C64K_MINUS, 0);
    case U_EQUAL:  // = +
        return shift ? (c64keys_map_t)M(C64K_PLUS, OFF) : (c64keys_map_t)M(C64K_EQUAL, 0);
    case U_LBRACKET:  // [ {
        return shift ? (c64keys_map_t)NONE : (c64keys_map_t)M(C64K_COLON, ON);
    case U_RBRACKET:  // ] }
        return shift ? (c64keys_map_t)NONE : (c64keys_map_t)M(C64K_SEMICOLON, ON);
    case U_BACKSLASH:  // \ |: the pound sign has the code of the backslash
        return (c64keys_map_t)M(C64K_POUND, 0);
    case U_SEMICOLON:  // ; :
        return shift ? (c64keys_map_t)M(C64K_COLON, OFF) : (c64keys_map_t)M(C64K_SEMICOLON, 0);
    case U_QUOTE:  // ' "
        return shift ? (c64keys_map_t)M(C64K_2, ON) : (c64keys_map_t)M(C64K_7, ON);
    case U_GRAVE:  // ` ~: the left arrow has the code of the underscore
        return shift ? (c64keys_map_t)NONE : (c64keys_map_t)M(C64K_LEFT_ARROW, 0);
    case U_COMMA:  // , <
        return (c64keys_map_t)M(C64K_COMMA, 0);
    case U_PERIOD:  // . >
        return (c64keys_map_t)M(C64K_PERIOD, 0);
    case U_SLASH:  // / ?
        return (c64keys_map_t)M(C64K_SLASH, 0);
    case U_INSERT:  // INST is Shift + INST/DEL
        return (c64keys_map_t)M(C64K_INST_DEL, ON);
    case U_DELETE:
        return (c64keys_map_t)M(C64K_INST_DEL, OFF);
    default:
        return common(u);
    }
}

c64keys_map_t c64keys_lookup(c64keys_mode_t mode, uint8_t usage, bool pc_shift) {
    return mode == C64KEYS_SYMBOLIC ? symbolic(usage, pc_shift) : positional(usage);
}

// ---- State ----

static bool is_error(uint8_t u) { return u >= 0x01 && u <= 0x03; }

// The matrix from the held keys. The PC's Shift keys give the C64's, and
// Shift Lock holds left Shift down. The newest pressed key decides whether
// that passes through, is taken away or is added.
static void compute(c64keys_t *k) {
    const bool pc_shift = (k->modifiers & 0x22u) != 0;
    uint64_t keys = 0, shift = 0;
    for (unsigned i = 0; i < 8; i++) {
        if (k->modifiers & (1u << i)) {
            const c64keys_map_t m = c64keys_lookup(k->mode, (uint8_t)(0xE0u + i), pc_shift);
            if (m.key == C64K_LSHIFT || m.key == C64K_RSHIFT) {
                shift |= c64keys_bit(m.key);
            } else {
                keys |= c64keys_bit(m.key);
            }
        }
    }
    if (k->shift_lock) {
        shift |= c64keys_bit(C64K_LSHIFT);
    }
    int last = -1;  // the shift rule of the newest key in the matrix
    for (unsigned i = 0; i < k->n_down; i++) {
        const c64keys_map_t m = k->map[i];  // decided when it was pressed
        if (m.key < 64) {
            keys |= c64keys_bit(m.key);
            last = m.shift;
        }
    }
    if (last == C64KEYS_SHIFT_OFF) {
        shift = 0;
    } else if (last == C64KEYS_SHIFT_ON && !shift) {
        shift = c64keys_bit(C64K_RSHIFT);
    }
    if (k->matrix != (keys | shift)) {
        k->matrix = keys | shift;
        if (k->n_queue == C64KEYS_QUEUE) {
            k->n_queue--;
        }
        k->queue[k->n_queue++] = k->matrix;
    }
}

void c64keys_init(c64keys_t *k, c64keys_mode_t mode) {
    memset(k, 0, sizeof(*k));
    k->mode = mode;
    k->stage_us = C64KEYS_STAGE_US;
    k->hold_us = C64KEYS_HOLD_US;
}

void c64keys_set_mode(c64keys_t *k, c64keys_mode_t mode) {
    k->mode = mode;
    compute(k);
}

void c64keys_unplug(c64keys_t *k) {
    // The word on the matrix stays what it is until c64keys_step() takes
    // it to no keys, in steps like any other change.
    k->modifiers = 0;
    k->n_down = 0;
    k->shift_lock = false;
    k->restore_request = false;
    k->matrix = 0;
    k->n_queue = 0;
}

static bool held(const c64keys_t *k, uint8_t u) {
    for (unsigned i = 0; i < k->n_down; i++) {
        if (k->down[i] == u) {
            return true;
        }
    }
    return false;
}

// A press: the keys outside the matrix act on it.
static void pressed(c64keys_t *k, uint8_t u) {
    switch (c64keys_lookup(k->mode, u, false).key) {
    case C64K_SHIFT_LOCK:
        k->shift_lock = !k->shift_lock;
        break;
    case C64K_MODE:
        k->mode = k->mode == C64KEYS_SYMBOLIC ? C64KEYS_POSITIONAL : C64KEYS_SYMBOLIC;
        break;
    case C64K_RESTORE:
        k->restore_request = true;
        break;
    default:
        break;
    }
}

bool c64keys_usages(c64keys_t *k, uint8_t modifiers, const uint8_t *usages, size_t n) {
    const uint64_t before = k->matrix;
    for (size_t j = 0; j < n; j++) {
        if (is_error(usages[j])) {
            // Too many keys or a fault: the keys of the last good report stay.
            k->modifiers = modifiers;
            compute(k);
            return k->matrix != before;
        }
    }
    // Keep the held keys that are still down, in their order and with
    // their mappings, then add the new ones.
    uint8_t now[C64KEYS_MAX_DOWN];
    c64keys_map_t now_map[C64KEYS_MAX_DOWN];
    unsigned m = 0;
    for (unsigned i = 0; i < k->n_down; i++) {
        for (size_t j = 0; j < n; j++) {
            if (usages[j] == k->down[i]) {
                now_map[m] = k->map[i];
                now[m++] = k->down[i];
                break;
            }
        }
    }
    uint8_t old[C64KEYS_MAX_DOWN];
    const unsigned n_old = k->n_down;
    memcpy(old, k->down, n_old);
    memcpy(k->down, now, m);
    memcpy(k->map, now_map, m * sizeof(now_map[0]));
    k->n_down = (uint8_t)m;
    const bool pc_shift = (modifiers & 0x22u) != 0;  // at the time of the press
    for (size_t j = 0; j < n && k->n_down < C64KEYS_MAX_DOWN; j++) {
        const uint8_t u = usages[j];
        if (u == 0 || u >= 0xE0 || held(k, u)) {
            continue;  // modifiers come in the modifier byte
        }
        bool was = false;
        for (unsigned i = 0; i < n_old; i++) {
            was |= old[i] == u;
        }
        if (!was) {
            pressed(k, u);  // may switch the mode first: Scroll Lock maps to nothing
        }
        k->map[k->n_down] = c64keys_lookup(k->mode, u, pc_shift);
        k->down[k->n_down++] = u;
    }
    k->modifiers = modifiers;
    compute(k);
    return k->matrix != before;
}

bool c64keys_boot_report(c64keys_t *k, const uint8_t report[8]) {
    return c64keys_usages(k, report[0], &report[2], 6);
}

#define SHIFTS (c64keys_bit(C64K_LSHIFT) | c64keys_bit(C64K_RSHIFT))

// The bits of `bits` that went down less than hold_us ago.
static uint64_t young(const c64keys_t *k, uint64_t bits, uint32_t now_us) {
    uint64_t y = 0;
    for (; bits; bits &= bits - 1u) {
        const unsigned i = (unsigned)__builtin_ctzll(bits);
        if (now_us - k->t_down[i] < k->hold_us) {
            y |= 1ull << i;
        }
    }
    return y;
}

// The next word on the way to `to`: the word as it is if it has to wait.
// First the keys that are released, then Shift, then the new keys.
static uint64_t next_word(const c64keys_t *k, uint64_t to, uint32_t now_us) {
    const uint64_t kf = k->out & ~SHIFTS, kt = to & ~SHIFTS;
    const uint64_t sf = k->out & SHIFTS, st = to & SHIFTS;
    const uint64_t release = kf & ~kt, keep = young(k, release, now_us);
    if (kf != kt && k->shift_moved && (sf == st || release)) {
        return k->out;
    }
    if (sf == st) {
        // New keys not before the released ones are up, or a scan might see
        // only one of two short taps.
        return keep ? (k->out & ~release) | keep : to;
    }
    if (release) {
        return (k->out & ~release) | keep;
    }
    if (k->keys_moved) {
        return k->out;
    }
    // Shift on its own is a key like the others.
    return kf | st | (kf == kt ? young(k, sf & ~st, now_us) : 0);
}

uint64_t c64keys_step(c64keys_t *k, uint32_t now_us) {
    k->keys_moved = k->keys_moved && now_us - k->t_keys < k->stage_us;
    k->shift_moved = k->shift_moved && now_us - k->t_shift < k->stage_us;
    for (uint64_t up = k->resting; up; up &= up - 1u) {
        const unsigned i = (unsigned)__builtin_ctzll(up);
        if (now_us - k->t_up[i] >= k->hold_us) {
            k->resting &= ~(1ull << i);
        }
    }
    for (;;) {
        const uint64_t to = k->n_queue ? k->queue[0] : k->matrix;
        if (k->out == to) {
            if (!k->n_queue) {
                return k->out;
            }
            k->n_queue--;
            memmove(&k->queue[0], &k->queue[1], k->n_queue * sizeof(k->queue[0]));
            continue;
        }
        uint64_t w = next_word(k, to, now_us);
        w &= ~(k->resting & ~k->out);  // not down again yet
        const uint64_t changed = w ^ k->out;
        if (!changed) {
            return k->out;
        }
        for (uint64_t down = changed & w; down; down &= down - 1u) {
            k->t_down[__builtin_ctzll(down)] = now_us;
        }
        for (uint64_t up = changed & k->out & ~SHIFTS; up; up &= up - 1u) {
            k->t_up[__builtin_ctzll(up)] = now_us;
            k->resting |= up & -up;
        }
        if (changed & SHIFTS) {
            k->shift_moved = true;
            k->t_shift = now_us;
        }
        if (changed & ~SHIFTS) {
            k->keys_moved = true;
            k->t_keys = now_us;
        }
        k->out = w;
    }
}

bool c64keys_bitmap(c64keys_t *k, uint8_t modifiers, const uint8_t *bitmap, size_t bytes) {
    uint8_t list[C64KEYS_MAX_DOWN];
    size_t n = 0;
    for (size_t u = 0; u < 8 * bytes && u < 256; u++) {
        if (bitmap[u / 8] & (1u << (u % 8))) {
            if (u >= 0xE0 && u <= 0xE7) {
                modifiers |= (uint8_t)(1u << (u - 0xE0));
            } else if (n < C64KEYS_MAX_DOWN) {
                list[n++] = (uint8_t)u;
            }
        }
    }
    return c64keys_usages(k, modifiers, list, n);
}

bool c64keys_take_restore(c64keys_t *k) {
    const bool r = k->restore_request;
    k->restore_request = false;
    return r;
}

uint8_t c64keys_leds(const c64keys_t *k) {
    return (uint8_t)((k->shift_lock ? 0x02u : 0) | (k->mode == C64KEYS_SYMBOLIC ? 0x04u : 0));
}

const char *c64keys_name(uint8_t key) {
    static const char *const names[64] = {
        "INST/DEL", "RETURN", "CRSR right", "F7", "F1", "F3", "F5", "CRSR down",
        "3", "W", "A", "4", "Z", "S", "E", "left Shift",
        "5", "R", "D", "6", "C", "F", "T", "X",
        "7", "Y", "G", "8", "B", "H", "U", "V",
        "9", "I", "J", "0", "M", "K", "O", "N",
        "+", "P", "L", "-", ".", ":", "@", ",",
        "pound", "*", ";", "CLR/HOME", "right Shift", "=", "up arrow", "/",
        "1", "left arrow", "CTRL", "2", "SPACE", "Commodore", "Q", "RUN/STOP",
    };
    if (key < 64) {
        return names[key];
    }
    switch (key) {
    case C64K_RESTORE:
        return "RESTORE";
    case C64K_SHIFT_LOCK:
        return "SHIFT LOCK";
    case C64K_MODE:
        return "mapping switch";
    default:
        return "";
    }
}
