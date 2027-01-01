// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of the USB keyboard (#12): from the HID reports to the levels on
// CIA 1's port lines and to what a program reads from PRA and PRB. All code
// between them is the firmware's own: usb_host.cpp, usb_keys.c,
// Compact64Keys, board_restore.c, board_cia1.c, cia_matrix.c and the
// watcher's hook (watch_hook.h). Models: TinyUSB (it only delivers reports),
// the pins with joysticks on them, and core 1, which takes new keys at the
// end of a cycle. What should come out is worked out with the exerciser's own
// matrix (matrix_ref.h) from matrix positions written out here.
//
// Time goes in steps of 1 us, about a cycle of PHI2.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include <deque>

#include "sim.h"
#include "usb_host.h"
#include "cia_bus.h"
#include "board.h"
#include "watch_hook.h"
#include "c64cia_pins.h"
#include "matrix_ref.h"

static int checks, failures;

static void check(bool ok, const char *what, uint64_t arg = 0) {
    checks++;
    if (!ok && ++failures <= 20) {
        printf("  FAIL %s (%llx)\n", what, (unsigned long long)arg);
    }
}

// ---- The SDK and TinyUSB ------------------------------------------------------

nvic_hw_t sim_nvic;
usb_hw_t sim_usb;
sio_hw_t sim_sio;
static uint32_t now_us = 0xFFFF0000u;  // wraps early in the test

uint32_t time_us_32(void) { return now_us; }
uint32_t save_and_disable_interrupts(void) { return 0; }
void restore_interrupts(uint32_t) {}
void gpio_put(unsigned, bool) {}
uint32_t get_core_num(void) { return 0; }
uint32_t __get_current_exception(void) { return 0; }
void irq_set_enabled(unsigned, bool) {}
static spin_lock_t lock;
spin_lock_t *spin_lock_instance(unsigned) { return &lock; }
void spin_unlock_unsafe(spin_lock_t *) {}
bool spin_lock_is_claimed(unsigned) { return false; }
void spin_lock_unclaim(unsigned) {}
void Print::printf(const char *, ...) {}
void Print::println(const char *) {}

struct event_t {
    enum { MOUNT, UMOUNT, REPORT } what;
    uint8_t instance;
    uint8_t report[8];
};
static std::deque<event_t> events;

bool tusb_init(uint8_t, const tusb_rhport_init_t *) { return true; }
bool tusb_deinit(uint8_t) { return true; }
bool tuh_hid_receive_report(uint8_t, uint8_t) { return true; }
uint8_t tuh_hid_interface_protocol(uint8_t, uint8_t) { return HID_ITF_PROTOCOL_KEYBOARD; }
uint8_t tuh_hid_get_protocol(uint8_t, uint8_t) { return HID_PROTOCOL_BOOT; }
void hcd_int_handler(uint8_t, bool) { sim_usb.ints = 0; }
bool tuh_task_event_ready(void) { return !events.empty(); }
void tuh_task_ext(uint32_t, bool) {
    if (events.empty()) {
        return;
    }
    const event_t e = events.front();
    events.pop_front();
    if (e.what == event_t::MOUNT) {
        tuh_hid_mount_cb(1, e.instance, nullptr, 0);
    } else if (e.what == event_t::UMOUNT) {
        tuh_hid_umount_cb(1, e.instance);
    } else {
        tuh_hid_report_received_cb(1, e.instance, e.report, sizeof(e.report));
    }
}

static void raise(const event_t &e) {
    events.push_back(e);
    sim_usb.ints = 1;
    sim_nvic.ispr[0] |= 1u << USBCTRL_IRQ;
}

// ---- The pins -----------------------------------------------------------------

static uint64_t pulled;    // by U1501 (output enables), by GPIO
static uint64_t outside;   // held low by joysticks, or ~NMI by another source
static unsigned nmi_pulses;
static uint64_t keys_at_nmi;  // that core 1 used when ~NMI fell

static uint32_t core1_keyed;
static uint64_t core1_keys;

void sim_oe(uint32_t pins, bool on) {
    if (on && (pins & (1u << CIA1_GPIO_NMI)) && !(pulled & (1u << CIA1_GPIO_NMI))) {
        nmi_pulses++;
        keys_at_nmi = core1_keys;
    }
    pulled = on ? pulled | pins : pulled & ~(uint64_t)pins;
}
void sim_oe_hi(uint32_t pins, bool on) {
    const uint64_t p = (uint64_t)pins << 32;
    pulled = on ? pulled | p : pulled & ~p;
}
static uint64_t pins_in(void) { return ~(pulled | outside); }
uint32_t sim_in_hi(void) { return ~0u; }  // no overcurrent
bool tuh_control_xfer(tuh_xfer_t *) { return false; }
bool tuh_edpt_abort_xfer(uint8_t, uint8_t) { return true; }
uint32_t sim_in(void) { return (uint32_t)pins_in(); }

// ---- Core 1 -------------------------------------------------------------------

static bool board_changed;
static bool phi2 = true;
static unsigned handovers;
static uint32_t levels = 0xFFFF;  // of the ports' outputs: PA, PB from bit 8

bool cia_bus_board_pending(void) { return board_changed; }
uint32_t cia_bus_levels(void) { return levels; }

static void core1(void) {
    if (phi2 && board_changed) {
        uint32_t joined[4];
        core1_keyed = board.refresh(levels, joined);  // sets the lines too
        core1_keys = board_keys();
        board_changed = false;
        handovers++;
    }
}

// Core 1 may take the keys as soon as core 0 has announced them, or later.
void cia_bus_board_changed(void) {
    static unsigned n;
    board_changed = true;
    if (++n % 2) {
        core1();
    }
}

// Port outputs, as a program sets them with PRA, DDRA, PRB and DDRB.
static void ports(uint8_t pra, uint8_t ddra, uint8_t prb, uint8_t ddrb) {
    const uint32_t to = (uint32_t)(uint8_t)(pra | ~ddra) | (uint32_t)(uint8_t)(prb | ~ddrb) << 8;
    const uint32_t changed = to ^ levels;
    levels = to;
    board.outputs(levels, changed);
}

// What PRA (bits 0 to 7) and PRB read, as cia_bus_watch_ports() has it.
static uint32_t read_ports(void) {
    const uint64_t in = pins_in();
    const auto fn = core1_keyed ? board.pins_levels : board.pins;
    return fn((uint32_t)in & board.in_mask, (uint32_t)(in >> 32) & board.in_mask_hi, levels) & levels;
}

// ---- What should come out -----------------------------------------------------

static int gpio_of(unsigned bit) {
    if (bit < 5) {
        return cia1_pa_gpio[bit];
    }
    if (bit == 6 || bit == 7) {
        return bit == 6 ? CIA1_GPIO_PA6 : CIA1_GPIO_PA7;
    }
    return bit >= 8 && bit < 13 ? cia1_pb_gpio[bit - 8] : -1;
}

// The port lines that joysticks hold low.
static uint16_t joysticks(void) {
    uint16_t low = 0;
    for (unsigned bit = 0; bit < 16; bit++) {
        const int g = gpio_of(bit);
        if (g >= 0 && ((outside >> g) & 1u)) {
            low |= (uint16_t)(1u << bit);
        }
    }
    return low;
}

// The registers and the pins, against `keys` with the ports as they are.
static bool lines_are(uint64_t keys) {
    if (read_ports() != ex_matrix_lines(keys, (uint16_t)(levels & ~joysticks()))) {
        return false;
    }
    // U1501 itself pulls low what the outputs and the keys leave low.
    const uint16_t own = ex_matrix_lines(keys, (uint16_t)levels);
    for (unsigned bit = 0; bit < 16; bit++) {
        const int g = gpio_of(bit);
        if (g >= 0 && ((pulled >> g) & 1u) == ((own >> bit) & 1u)) {
            return false;
        }
    }
    return true;
}

// The KERNAL's scan: each column low in turn.
static bool scan_is(uint64_t keys) {
    const uint32_t before = levels;
    bool ok = true;
    for (unsigned c = 0; c < 8; c++) {
        ports((uint8_t)~(1u << c), 0xFF, 0xFF, 0x00);
        ok &= lines_are(keys);
    }
    levels = before;
    board.outputs(levels, 0xFFFFu);
    return ok;
}

// ---- Core 0 -------------------------------------------------------------------

uint32_t (*volatile cia_bus_watch_hook)(void);
volatile uint32_t cia_bus_hook_us = 1000;
static uint32_t t_hook;
static uint32_t longest_wait;

static void step(void) {
    now_us++;
    core1();
    const uint32_t now = now_us;
    if (now - t_hook >= cia_bus_hook_us) {
        const uint32_t wait = watch_hook();
        longest_wait = wait > longest_wait ? wait : longest_wait;
        t_hook = cia_bus_hook_from(now, wait, cia_bus_hook_us);
        sim_nvic.ispr[0] &= ~sim_nvic.icpr[0];
        sim_nvic.icpr[0] = 0;
    }
}

static void run(uint32_t us) {
    for (uint32_t i = 0; i < us; i++) {
        step();
    }
}

// A report or an unplugging until core 1 has the keys: two calls of the
// hook, and the steps.
#define LIMIT_US 2200u
static uint32_t worst_latency;

// Until core 1 has `keys`; on the way it has `before` and nothing else. No
// longer than `most` us.
static void settle(uint64_t before, uint64_t keys, uint32_t most, const char *what) {
    uint32_t us = 0;
    while (core1_keys != keys && us <= most) {
        if (core1_keys != before) {
            check(false, "keys in between", core1_keys);
            return;
        }
        step();
        us++;
    }
    check(core1_keys == keys && us <= most, what, core1_keys);
    check(scan_is(keys), what, keys);
    if (most == LIMIT_US && us > worst_latency) {
        worst_latency = us;
    }
}

// ---- The keyboards ------------------------------------------------------------

static void plug(uint8_t i) { raise({event_t::MOUNT, i, {}}); }
static void unplug_now(uint8_t i) { raise({event_t::UMOUNT, i, {}}); }
static void report_now(uint8_t i, uint8_t mod, uint8_t k1 = 0, uint8_t k2 = 0, uint8_t k3 = 0, uint8_t k4 = 0,
                       uint8_t k5 = 0, uint8_t k6 = 0) {
    raise({event_t::REPORT, i, {mod, 0, k1, k2, k3, k4, k5, k6}});
}

// The same once the keys before were down for long enough to be released at
// once (Compact64Keys keeps a short tap for HOLD_US).
#define HOLD_US 25000u
#define STAGE_US 10000u  // between Shift and the keys
static void unplug(uint8_t i) {
    run(HOLD_US + 1000);
    unplug_now(i);
}
static void report(uint8_t i, uint8_t mod, uint8_t k1 = 0, uint8_t k2 = 0, uint8_t k3 = 0, uint8_t k4 = 0,
                   uint8_t k5 = 0, uint8_t k6 = 0) {
    run(HOLD_US + 1000);
    report_now(i, mod, k1, k2, k3, k4, k5, k6);
}

#define K(c, r) (1ull << (8 * (c) + (r)))
#define NOTHING 0ull

// USB usages and the C64's key at the same place, from its matrix table.
static const struct {
    uint8_t usage;
    uint64_t key;
} KEYS[] = {
    {0x04, K(1, 2)}, {0x05, K(3, 4)}, {0x06, K(2, 4)}, {0x07, K(2, 2)}, {0x08, K(1, 6)},  // A to E
    {0x09, K(2, 5)}, {0x0A, K(3, 2)}, {0x0B, K(3, 5)}, {0x0C, K(4, 1)}, {0x0D, K(4, 2)},  // F to J
    {0x0E, K(4, 5)}, {0x0F, K(5, 2)}, {0x10, K(4, 4)}, {0x11, K(4, 7)}, {0x12, K(4, 6)},  // K to O
    {0x13, K(5, 1)}, {0x14, K(7, 6)}, {0x15, K(2, 1)}, {0x16, K(1, 5)}, {0x17, K(2, 6)},  // P to T
    {0x18, K(3, 6)}, {0x19, K(3, 7)}, {0x1A, K(1, 1)}, {0x1B, K(2, 7)}, {0x1C, K(3, 1)},  // U to Y
    {0x1D, K(1, 4)},                                                                       // Z
    {0x1E, K(7, 0)}, {0x1F, K(7, 3)}, {0x20, K(1, 0)}, {0x21, K(1, 3)}, {0x22, K(2, 0)},  // 1 to 5
    {0x23, K(2, 3)}, {0x24, K(3, 0)}, {0x25, K(3, 3)}, {0x26, K(4, 0)}, {0x27, K(4, 3)},  // 6 to 0
    {0x28, K(0, 1)}, {0x2C, K(7, 4)}, {0x29, K(7, 7)}, {0x4A, K(6, 3)},  // Return, space, Esc: RUN/STOP, Home
    {0x3A, K(0, 4)}, {0x4F, K(0, 2)}, {0x51, K(0, 7)},                   // F1, cursor right and down
};
#define N_KEYS (sizeof(KEYS) / sizeof(KEYS[0]))
#define A 0x04
#define D 0x07
#define F 0x09
#define S 0x16
#define UP 0x52
#define ESC 0x29
#define PAGE_UP 0x4B
#define CAPS 0x39
#define LSHIFT 0x02
#define ROLLOVER 0x01

static uint64_t rnd64(void) {
    static uint64_t x = 0x9E3779B97F4A7C15ull;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return x;
}

static void pull(unsigned bit, bool low) {
    const uint64_t pin = 1ull << gpio_of(bit);
    outside = low ? outside | pin : outside & ~pin;
}

static void test_keys(void) {
    // Every key, at every phase of the hook in the course of it.
    for (unsigned i = 0; i < 20 * N_KEYS; i++) {
        const unsigned n = i % N_KEYS;
        report(0, 0, KEYS[n].usage);
        settle(NOTHING, KEYS[n].key, LIMIT_US, "a key goes down");
        run(37 * i % 1009);
        report(0, 0);
        settle(KEYS[n].key, NOTHING, LIMIT_US, "a key goes up");
        run(53 * i % 1013);
    }
    report(0, LSHIFT);
    settle(NOTHING, K(1, 7), LIMIT_US, "Shift");
    report(0, LSHIFT, A);
    settle(K(1, 7), K(1, 7) | K(1, 2), LIMIT_US, "Shift and A");
    report(0, 0);
    // Key first, then Shift, 10 ms later (Compact64Keys).
    settle(K(1, 7) | K(1, 2), K(1, 7), LIMIT_US, "A goes up first");
    settle(K(1, 7), NOTHING, STAGE_US + 1500, "then Shift");
    // Cursor up is Shift with cursor down: Shift first.
    report(0, 0, UP);
    settle(NOTHING, K(6, 4), LIMIT_US, "Shift comes first");
    settle(K(6, 4), K(6, 4) | K(0, 7), STAGE_US + 1500, "then the key");
    report(0, 0);
    run(50000);
    check(scan_is(NOTHING), "cursor up is released");
    // Unplugged with Shift and a key down: in the same order.
    report(0, LSHIFT);
    run(3000);
    report(0, LSHIFT, A);
    run(3000);
    unplug(0);
    settle(K(1, 7) | K(1, 2), K(1, 7), LIMIT_US, "unplugged: A goes up first");
    run(STAGE_US - 1000);
    check(core1_keys == K(1, 7), "for a scan", core1_keys);
    settle(K(1, 7), NOTHING, 2500, "unplugged: then Shift");
    plug(0);
    run(3000);
    // SHIFT LOCK stays, until the next press or unplugging.
    report(0, 0, CAPS);
    report(0, 0);
    run(5000);
    check(core1_keys == K(1, 7), "SHIFT LOCK", core1_keys);
    unplug(0);
    settle(K(1, 7), NOTHING, LIMIT_US, "unplugging releases SHIFT LOCK");
    plug(0);
    run(3000);
}

// Taps of a millisecond or more reach the matrix for HOLD_US, one after the
// other, also when they are over before Shift has made way.
static void test_taps(void) {
    static const uint64_t WANT[] = {K(6, 4) | K(0, 7), K(1, 2)};
    static uint32_t us[2];
    static unsigned order;
    const auto count = [](uint32_t t) {
        while (t--) {
            step();
            for (unsigned k = 0; k < 2; k++) {
                if (core1_keys == WANT[k]) {
                    us[k]++;
                    order |= k ? 2 : order & 2 ? 4 : 1;
                }
            }
        }
    };
    for (unsigned i = 0; i < 200; i++) {
        us[0] = us[1] = order = 0;
        report(0, 0, UP);
        count(1000 + 53 * i);
        report_now(0, 0);
        count(2000);
        report_now(0, 0, A);
        count(1000 + 31 * i);
        report_now(0, 0);
        count(120000);
        check(us[0] >= HOLD_US && us[0] < HOLD_US + 2500, "a short tap on cursor up", us[0]);
        check(us[1] >= HOLD_US && us[1] < HOLD_US + 2500, "and one on A after it", us[1]);
        check(order == 3, "in this order", order);
        check(core1_keys == NOTHING, "both released", core1_keys);
    }
}

static void test_matrix(void) {
    // Ghosting: A, S and D are three corners of a rectangle, F the fourth.
    report(0, 0, A, S, D);
    settle(NOTHING, K(1, 2) | K(1, 5) | K(2, 2), LIMIT_US, "three keys");
    ports(0xFB, 0xFF, 0xFF, 0x00);  // column 2: D, and F as a ghost
    check((read_ports() >> 8) == (uint8_t)~((1u << 2) | (1u << 5)), "the ghost of F", read_ports());
    // Read the other way round, rows as outputs.
    ports(0xFF, 0x00, 0xDF, 0xFF);
    check((read_ports() & 0xFF) == (uint8_t)~((1u << 1) | (1u << 2)), "the ghost, reversed", read_ports());
    report(0, 0);
    settle(K(1, 2) | K(1, 5) | K(2, 2), NOTHING, LIMIT_US, "released");

    // A key in row 4 pulls ~LP (PB4) low with its column.
    report(0, 0, 0x2C);  // space: column 7, row 4
    run(3000);
    ports(0x7F, 0xFF, 0xFF, 0x00);
    check(pulled & (1ull << CIA1_GPIO_LP), "space pulls ~LP low");
    ports(0xFF, 0xFF, 0xFF, 0x00);
    check(!(pulled & (1ull << CIA1_GPIO_LP)), "and lets it go");

    // A joystick on port 2 (PA4, fire) selects its column like the KERNAL's
    // scan; one on port 1 (PB4) reads as space in every column.
    report(0, 0, 0x10);  // M: column 4, row 4
    run(3000);
    ports(0xFF, 0xFF, 0xFF, 0x00);
    pull(4, true);
    check(read_ports() == (0xFFEFu & ~0x1000u), "joystick 2 through a key", read_ports());
    check(!(pulled & (1ull << CIA1_GPIO_LP)), "but U1501 does not hold a joystick's low");
    pull(4, false);
    pull(12, true);
    check(read_ports() == (0xEFFFu & ~0x0010u), "joystick 1 through a key", read_ports());
    pull(12, false);
    check(read_ports() == 0xFFFF, "nothing stays low", read_ports());
    report(0, 0);
    run(3000);
}

static void test_reports(void) {
    // More keys than a report holds: the last good keys stay.
    report(0, 0, A, F);
    run(3000);
    const unsigned n = handovers;
    for (unsigned i = 0; i < 5; i++) {
        report(0, 0, ROLLOVER, ROLLOVER, ROLLOVER, ROLLOVER, ROLLOVER, ROLLOVER);
        run(8000);
    }
    check(core1_keys == (K(1, 2) | K(2, 5)), "a phantom report keeps the keys", core1_keys);
    for (unsigned i = 0; i < 5; i++) {
        report(0, 0, F, A);  // the same keys in another order
        run(8000);
    }
    check(handovers == n, "no work for core 1 without a change", handovers - n);
    report(0, 0, F);
    settle(K(1, 2) | K(2, 5), K(2, 5), LIMIT_US, "and a release after it counts");
    report(0, 0);
    run(3000);
    // Six keys.
    report(0, 0, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09);
    settle(NOTHING, K(1, 2) | K(3, 4) | K(2, 4) | K(2, 2) | K(1, 6) | K(2, 5), LIMIT_US, "six keys");
    unplug(0);
    settle(K(1, 2) | K(3, 4) | K(2, 4) | K(2, 2) | K(1, 6) | K(2, 5), NOTHING, LIMIT_US, "unplugged with them");
    report(0, 0, A);  // a late report
    run(5000);
    check(scan_is(NOTHING), "no keys without a keyboard");
    plug(0);
    report(0, 0, A);
    settle(NOTHING, K(1, 2), LIMIT_US * 2, "plugged in again");
    report(0, 0);
    run(3000);
    // The bench's rebuild with the same keys.
    report(0, 0, S);
    run(3000);
    const unsigned m = handovers;
    usb_keys_rekey(2000);
    for (unsigned i = 0; i < 1000; i++) {
        run(200);
        check(core1_keys == K(1, 5), "rekey keeps the keys", core1_keys);
    }
    check(handovers - m >= 60 && handovers - m <= 100, "and does the work", handovers - m);
    usb_keys_rekey(0);
    run(3000);
    check(!usb_keys_work, "nothing to do any more");
    report(0, 0);
    run(3000);
}

static void test_two(void) {
    plug(1);
    report(0, 0, A);
    report(1, 0, F);
    run(4000);
    check(scan_is(K(1, 2) | K(2, 5)), "two keyboards", core1_keys);
    // The same key on both: up when both are.
    report(1, 0, A);
    run(3000);
    report(0, 0);
    run(3000);
    check(scan_is(K(1, 2)), "held on the other keyboard", core1_keys);
    report(0, 0, S);
    run(3000);
    unplug(1);
    run(3000);
    check(scan_is(K(1, 5)), "unplugging releases only its own keys", core1_keys);
    report(0, 0);
    run(3000);
    check(scan_is(NOTHING), "all released", core1_keys);
}

static void test_restore(void) {
    nmi_pulses = 0;
    // In one report, at every phase of the hook.
    for (unsigned i = 0; i < 1000; i++) {
        report(0, 0, ESC, PAGE_UP);
        run(6000 + i);
        check(nmi_pulses == i + 1, "one pulse", nmi_pulses);
        check(keys_at_nmi == K(7, 7), "RUN/STOP is in the matrix when ~NMI falls", keys_at_nmi);
        report(0, 0);
        run(5000);
    }
    nmi_pulses = 0;
    keys_at_nmi = 0;
    // RUN/STOP on one keyboard, RESTORE on the other.
    plug(1);
    report(1, 0, ESC);
    report(0, 0, PAGE_UP);
    run(8000);
    check(nmi_pulses == 1 && keys_at_nmi == K(7, 7), "on two keyboards", keys_at_nmi);
    report(0, 0);
    report(1, 0);
    run(5000);
    unplug(1);
    // With Shift in the same report, which comes 10 ms earlier than the key.
    report(0, LSHIFT, ESC, PAGE_UP);
    run(60000);
    check(nmi_pulses == 2 && keys_at_nmi == (K(7, 7) | K(1, 7)), "after a staged change", keys_at_nmi);
    report(0, 0);
    run(60000);
    // The console's keys, all at once; the next ones must wait for core 1.
    phi2 = false;
    check(board_set_keys(K(3, 3)), "keys from the console");
    check(!board_set_keys(K(4, 4)), "no others before core 1 has them");
    phi2 = true;
    run(5);
    check(scan_is(K(3, 3)), "core 1 has them", core1_keys);
    check(board_set_keys(NOTHING), "and none again");
    run(5);
    // The bus stands still: no matrix, but the pulse comes.
    phi2 = false;
    report(0, 0, ESC, PAGE_UP);
    run(90000);
    check(nmi_pulses == 2, "RESTORE waits for the matrix", nmi_pulses);
    run(20000);
    check(nmi_pulses == 3, "but not for ever", nmi_pulses);
    // Released while the bus stood still: not lost, once it runs.
    report(0, 0);
    run(20000);
    phi2 = true;
    run(2200);
    check(scan_is(NOTHING), "a release while the bus stood still", core1_keys);
    check(!(pulled & (1u << CIA1_GPIO_NMI)), "~NMI is released");
}

// Random keys on three keyboards, coming and going, random port outputs and
// joysticks; at every microsecond the lines are those of the keys core 1
// has, and in the end those of the keyboards.
static void test_random(void) {
    uint64_t down[3] = {0, 0, 0};
    bool in[3] = {true, false, false};
    for (unsigned n = 0; n < 3000; n++) {
        const uint64_t r = rnd64();
        const unsigned i = (unsigned)(r % 3);
        if (!in[i] || (r >> 8) % 16 == 0) {
            in[i] = !in[i];
            down[i] = 0;
            if (in[i]) {
                plug((uint8_t)i);
            } else {
                unplug_now((uint8_t)i);
            }
        } else {
            uint8_t k[6] = {0, 0, 0, 0, 0, 0};
            down[i] = 0;
            for (unsigned j = 0; j < (r >> 16) % 7; j++) {
                const unsigned key = (unsigned)(rnd64() % N_KEYS);
                k[j] = KEYS[key].usage;
                down[i] |= KEYS[key].key;
            }
            report_now((uint8_t)i, 0, k[0], k[1], k[2], k[3], k[4], k[5]);
        }
        for (unsigned bit = 0; bit < 16; bit++) {
            if (gpio_of(bit) >= 0) {
                pull(bit, (rnd64() & 15) == 0);
            }
        }
        // Some come before the last one is through.
        for (unsigned us = (r >> 24) % 4 ? 2200 : 300; us; us--) {
            step();
            if (us % 16 == 0) {
                const uint64_t p = rnd64();
                ports((uint8_t)p, (uint8_t)(p >> 8), (uint8_t)(p >> 16), (uint8_t)(p >> 24));
            }
            check(lines_are(core1_keys), "the lines at any time", core1_keys);
        }
        if ((r >> 24) % 4) {
            // All of them, with those kept back for a scan.
            for (unsigned ms = 0; ms < 1000 && usb_keys_work; ms++) {
                run(1000);
            }
            run(100);
            check(core1_keys == (down[0] | down[1] | down[2]), "random keys", core1_keys);
        }
    }
    outside = 0;
}

int main(void) {
    // The cycle counter's registers (DEMCR, DWT), at their own addresses.
    void *const ppb = mmap((void *)0xE0000000u, 0x10000, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (ppb != (void *)0xE0000000u) {
        printf("keyboard: cannot map the core's registers at 0xE0000000\n");
        return 1;
    }
    board_init();
    uint32_t joined[4];
    core1_keyed = board.refresh(levels, joined);
    ports(0xFF, 0xFF, 0xFF, 0x00);
    usb_host_start();
    run(2000);
    check(scan_is(NOTHING), "no keyboard, no keys");
    plug(0);
    run(3000);
    test_keys();
    test_taps();
    test_matrix();
    test_reports();
    test_two();
    test_restore();
    test_random();
    check(longest_wait <= 20, "the hook's waits", longest_wait);
    printf("keyboard: %d checks, %d failures; at most %lu us from a report to the matrix\n", checks, failures,
           (unsigned long)worst_latency);
    return failures ? 1 : 0;
}
