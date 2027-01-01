// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of the launcher hotkey's way to the supervisor (#12, #97):
//
//   - firmware/cia/launch_hotkey.c, which finds Alt + F12 in a USB
//     keyboard's boot reports;
//   - the EVENTS register of the supervisor's link (Compact64Link,
//     c64link.c, #229), which keeps the hotkey until the supervisor writes
//     a 1 to clear it, and a few of the link's other registers, so that the
//     change does not break them.
//
// c64link.c runs against stand-ins for the Pico SDK (stubs/): the test plays
// the I2C0 target engine, puts each received byte, read request and STOP
// into the registers and calls link_service() once per event, as the CIA
// controllers' port pin watcher does.

#include <stdio.h>
#include <string.h>

#include "c64link.h"
#include "launch_hotkey.h"
#include "sim.h"

// ---- Stand-ins for the SDK --------------------------------------------------

struct i2c_inst {
    int unused;
};
static struct i2c_inst i2c0_inst;
i2c_inst_t *const i2c0 = &i2c0_inst;
i2c_hw_t sim_i2c0;
static int irq_depth;

uint i2c_init(i2c_inst_t *i2c, uint baudrate) {
    (void)i2c;
    return baudrate;
}
void i2c_set_slave_mode(i2c_inst_t *i2c, bool slave, uint8_t addr) {
    (void)i2c;
    (void)slave;
    (void)addr;
}
void gpio_set_function(uint gpio, int fn) {
    (void)gpio;
    (void)fn;
}
void gpio_pull_up(uint gpio) {
    (void)gpio;
}
void irq_set_exclusive_handler(uint num, void (*handler)(void)) {
    (void)num;
    (void)handler;
}
void irq_set_enabled(uint num, bool enabled) {
    (void)num;
    (void)enabled;
}
uint32_t save_and_disable_interrupts(void) {
    irq_depth++;
    return 0;
}
void restore_interrupts(uint32_t status) {
    (void)status;
    irq_depth--;
}

// ---- The supervisor's side of a transaction ----------------------------------

static void event(uint32_t raw, uint32_t data) {
    sim_i2c0.raw_intr_stat = raw;
    sim_i2c0.data_cmd = data;
    link_service();
    sim_i2c0.raw_intr_stat = 0;
}

static void stop(void) {
    sim_i2c0.status = 0;
    event(I2C_IC_RAW_INTR_STAT_STOP_DET_BITS, 0);
}

// [addr+W][reg][data...][P]
static void write_regs(uint8_t reg, const uint8_t *data, unsigned n) {
    sim_i2c0.status = I2C_IC_STATUS_SLV_ACTIVITY_BITS;
    event(I2C_IC_RAW_INTR_STAT_RX_FULL_BITS, reg | I2C_IC_DATA_CMD_FIRST_DATA_BYTE_BITS);
    for (unsigned i = 0; i < n; i++) {
        event(I2C_IC_RAW_INTR_STAT_RX_FULL_BITS, data[i]);
    }
    stop();
}

static void write_reg(uint8_t reg, uint8_t v) {
    write_regs(reg, &v, 1);
}

// [addr+W][reg][Sr][addr+R][data...][P]
static void read_regs(uint8_t reg, uint8_t *out, unsigned n) {
    sim_i2c0.status = I2C_IC_STATUS_SLV_ACTIVITY_BITS;
    event(I2C_IC_RAW_INTR_STAT_RX_FULL_BITS, reg | I2C_IC_DATA_CMD_FIRST_DATA_BYTE_BITS);
    for (unsigned i = 0; i < n; i++) {
        event(I2C_IC_RAW_INTR_STAT_RD_REQ_BITS, 0xDEAD);
        out[i] = (uint8_t)sim_i2c0.data_cmd;
    }
    stop();
}

static uint8_t read_reg(uint8_t reg) {
    uint8_t v;
    read_regs(reg, &v, 1);
    return v;
}

// ---- Checks -----------------------------------------------------------------

static int checks, failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        checks++;                                           \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__);   \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

static void start_u1501(void) {
    memset(&sim_i2c0, 0, sizeof(sim_i2c0));
    link_config_t c = {0};
    c.addr = LINK_ADDR_U1501;
    c.unit = LINK_UNIT_U1501;
    c.version = 0;
    c.minor = 1;
    c.caps = LINK_CAPS_HOTKEY;
    c.settings = LINK_SETTINGS_NTSC;
    link_start(&c);
    link_set_build(0x12345678, 0x9ABCDEF0);
    link_clear();
}

// ---- The EVENTS register ------------------------------------------------------

static void test_events(void) {
    printf("events register\n");
    start_u1501();
    CHECK(read_reg(LINK_REG_ID) == LINK_ID, "ID");
    CHECK(read_reg(LINK_REG_CAPS) == LINK_CAPS_HOTKEY, "CAPS has the hotkey bit");
    CHECK(read_reg(LINK_REG_EVENTS) == 0, "EVENTS 0 after the start");
    CHECK(read_reg(LINK_REG_ERROR) == 0, "no error after reads");

    link_set_event(LINK_EVENT_HOTKEY);
    CHECK(irq_depth == 0, "interrupts restored after link_set_event()");
    CHECK(read_reg(LINK_REG_EVENTS) == LINK_EVENT_HOTKEY, "hotkey bit set");
    CHECK(read_reg(LINK_REG_EVENTS) == LINK_EVENT_HOTKEY, "a read does not clear it");
    (void)read_reg(LINK_REG_STATUS);
    CHECK(read_reg(LINK_REG_EVENTS) == LINK_EVENT_HOTKEY, "nor does a read of STATUS");

    write_reg(LINK_REG_EVENTS, 0x00);
    CHECK(read_reg(LINK_REG_EVENTS) == LINK_EVENT_HOTKEY, "writing 0 clears nothing");
    write_reg(LINK_REG_EVENTS, 0xFE);
    CHECK(read_reg(LINK_REG_EVENTS) == LINK_EVENT_HOTKEY, "writing other bits leaves bit 0");
    CHECK(read_reg(LINK_REG_ERROR) == 0, "EVENTS is writable: no error");
    write_reg(LINK_REG_EVENTS, LINK_EVENT_HOTKEY);
    CHECK(read_reg(LINK_REG_EVENTS) == 0, "writing 1 clears it");

    // A press between the read and the clear of an earlier one is kept if it
    // comes after the clear, and merged if before (one launcher start).
    link_set_event(LINK_EVENT_HOTKEY);
    link_set_event(LINK_EVENT_HOTKEY);
    CHECK(read_reg(LINK_REG_EVENTS) == LINK_EVENT_HOTKEY, "two presses before a read: one bit");
    write_reg(LINK_REG_EVENTS, 0xFF);
    CHECK(read_reg(LINK_REG_EVENTS) == 0, "writing 0xFF clears it");
    link_set_event(LINK_EVENT_HOTKEY);
    CHECK(read_reg(LINK_REG_EVENTS) == LINK_EVENT_HOTKEY, "set again after the clear");

    // In one transaction with its neighbours, by the register auto-increment.
    uint8_t three[3];
    read_regs(LINK_REG_SETTINGS, three, 3);
    CHECK(three[0] == 0 && three[1] == LINK_EVENT_HOTKEY && three[2] == 0x12,
          "SETTINGS, EVENTS, SOURCES read as %02x %02x %02x", three[0], three[1], three[2]);
    const uint8_t w[2] = {LINK_SETTINGS_NTSC, LINK_EVENT_HOTKEY};
    write_regs(LINK_REG_SETTINGS, w, 2);
    uint8_t v = 0;
    CHECK(link_settings(&v) && v == LINK_SETTINGS_NTSC, "SETTINGS taken from a two-byte write");
    CHECK(read_reg(LINK_REG_EVENTS) == 0, "EVENTS cleared by the second byte");
    CHECK(read_reg(LINK_REG_ERROR) == 0, "no error from the two-byte write");

    // Never 0xFF, the value of a firmware without the register.
    for (unsigned i = 0; i < 4; i++) {
        link_set_event(LINK_EVENT_HOTKEY);
        CHECK(read_reg(LINK_REG_EVENTS) != 0xFF, "EVENTS is never 0xFF");
    }
}

// The registers next to it still behave as before.
static void test_neighbours(void) {
    printf("other registers\n");
    start_u1501();
    write_reg(LINK_REG_ID, 0x12);
    CHECK(read_reg(LINK_REG_ERROR) == LINK_ERR_READ_ONLY, "a write to ID is refused");
    CHECK(read_reg(LINK_REG_ERROR) == 0, "ERROR is 0 once read");
    CHECK(read_reg(LINK_REG_ID) == LINK_ID, "ID unchanged");
    write_reg(0x0E, 0x12);
    CHECK(read_reg(LINK_REG_ERROR) == LINK_ERR_UNKNOWN, "0x0E does not exist");
    CHECK(read_reg(0x0E) == 0xFF, "0x0E reads as 0xFF");
    write_reg(LINK_REG_SCRATCH, 0x5A);
    CHECK(read_reg(LINK_REG_SCRATCH) == 0x5A, "SCRATCH");
    CHECK(read_reg(LINK_REG_EVENTS) == 0, "EVENTS untouched by the other writes");
    write_reg(LINK_REG_SETTINGS, LINK_SETTINGS_NTSC);
    uint8_t v = 0;
    CHECK(link_settings(&v) && v == LINK_SETTINGS_NTSC, "SETTINGS");
    CHECK(read_reg(LINK_REG_EVENTS) == 0, "EVENTS untouched by SETTINGS");
}

// ---- The hotkey --------------------------------------------------------------

#define LALT 0x04u
#define RALT 0x40u
#define LCTRL 0x01u
#define LGUI 0x08u
#define F12 0x45u
#define F10 0x43u
#define KEY_A 0x04u

static bool rep(launch_hotkey_t *h, uint8_t mods, uint8_t k0, uint8_t k1) {
    const uint8_t r[8] = {mods, 0, k0, k1, 0, 0, 0, 0};
    return launch_hotkey_report(h, r, sizeof(r));
}

static void test_hotkey(void) {
    printf("hotkey\n");
    launch_hotkey_t h;
    launch_hotkey_init(&h);
    CHECK(!rep(&h, 0, 0, 0), "nothing down");
    CHECK(!rep(&h, LALT, 0, 0), "Alt alone");
    CHECK(rep(&h, LALT, F12, 0), "left Alt + F12 fires");
    CHECK(!rep(&h, LALT, F12, 0), "held: no second press");
    CHECK(!rep(&h, LALT, F12, KEY_A), "another key while held: no second press");
    CHECK(!rep(&h, LALT, 0, 0), "F12 let go");
    CHECK(rep(&h, LALT, F12, 0), "F12 again with Alt still down fires");
    CHECK(!rep(&h, 0, F12, 0), "Alt let go, F12 held");
    CHECK(rep(&h, RALT, F12, 0), "right Alt + F12 fires");
    CHECK(!rep(&h, LALT | RALT, F12, 0), "the other Alt too: same press");
    CHECK(!rep(&h, LALT, F12, 0), "one Alt let go of two: same press");
    CHECK(!rep(&h, 0, 0, 0), "all let go");
    CHECK(h.presses == 3, "three presses counted, not %u", (unsigned)h.presses);

    CHECK(!rep(&h, 0, F12, 0), "F12 alone");
    CHECK(rep(&h, LALT, F12, 0), "F12 first, then Alt: fires");
    rep(&h, 0, 0, 0);
    CHECK(!rep(&h, LCTRL, F12, 0), "Ctrl + F12 does not fire");
    CHECK(!rep(&h, LGUI, F12, 0), "GUI + F12 does not fire");
    CHECK(!rep(&h, LALT, F10, 0), "Alt + F10 does not fire");  // F11: test_swap_key()
    rep(&h, 0, 0, 0);
    CHECK(rep(&h, LALT | LCTRL, KEY_A, F12), "with Ctrl and another key down too: fires");
    rep(&h, 0, 0, 0);

    // F12 in the last of the six slots.
    const uint8_t last[8] = {LALT, 0, 0x04, 0x05, 0x06, 0x07, 0x08, F12};
    CHECK(launch_hotkey_report(&h, last, 8), "F12 in the sixth slot");
    rep(&h, 0, 0, 0);
    // A reserved byte that happens to be 0x45 is not a key.
    const uint8_t reserved[8] = {LALT, F12, 0, 0, 0, 0, 0, 0};
    CHECK(!launch_hotkey_report(&h, reserved, 8), "0x45 in the reserved byte is no key");
    // Longer reports: only the boot layout's eight bytes count.
    const uint8_t longer[10] = {LALT, 0, 0, 0, 0, 0, 0, 0, F12, 0};
    CHECK(!launch_hotkey_report(&h, longer, 10), "bytes past the eighth ignored");
    // Short ones are read as far as they go.
    const uint8_t shrt[3] = {LALT, 0, F12};
    CHECK(launch_hotkey_report(&h, shrt, 3), "a three-byte report");
    rep(&h, 0, 0, 0);
    CHECK(!launch_hotkey_report(&h, shrt, 1), "a one-byte report is ignored");
    CHECK(!launch_hotkey_report(&h, shrt, 0), "an empty report is ignored");

    // Phantom state: too many keys. It says nothing, so nothing changes.
    const uint8_t phantom[8] = {LALT, 0, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01};
    CHECK(rep(&h, LALT, F12, 0), "pressed before the phantom state");
    CHECK(!launch_hotkey_report(&h, phantom, 8), "phantom report while held");
    CHECK(h.down, "still down after the phantom report");
    CHECK(!rep(&h, LALT, F12, 0), "back from the phantom state, still held: no second press");
    rep(&h, 0, 0, 0);
    CHECK(!launch_hotkey_report(&h, phantom, 8), "phantom report while up");
    CHECK(!h.down, "still up after the phantom report");
    const uint8_t phantom3[8] = {LALT, 0, F12, 0x03, 0, 0, 0, 0};
    CHECK(!launch_hotkey_report(&h, phantom3, 8), "an error usage next to F12: ignored");

    // Unplugged while held: the next press after plugging in counts.
    CHECK(rep(&h, LALT, F12, 0), "pressed");
    launch_hotkey_unplug(&h);
    CHECK(!h.down, "up after the unplug");
    CHECK(rep(&h, LALT, F12, 0), "held while plugged in again: fires once");
}

// Alt + F11 (#99), by the same rule, next to Alt + F12.
static void test_swap_key(void) {
    printf("swap key\n");
    _Static_assert(LAUNCH_HOTKEY_LAUNCHER == LINK_EVENT_HOTKEY && LAUNCH_HOTKEY_SWAP == LINK_EVENT_SWAP,
                   "launch_hotkey.h and c64link.h agree");
    launch_hotkey_t h;
    launch_hotkey_init(&h);
    const uint8_t f11[8] = {0, 0, 0x44}, alt_f11[8] = {0x04, 0, 0x44}, altgr_f11[8] = {0x40, 0, 0x04, 0x44},
                  both[8] = {0x04, 0, 0x44, 0x45}, f12[8] = {0x04, 0, 0x45}, phantom[8] = {0x04, 0, 1, 1, 1, 1, 1, 1},
                  none[8] = {0};
    CHECK(launch_hotkey_report(&h, f11, 8) == 0, "F11 alone");
    CHECK(launch_hotkey_report(&h, alt_f11, 8) == LAUNCH_HOTKEY_SWAP, "Alt + F11");
    CHECK(launch_hotkey_report(&h, alt_f11, 8) == 0, "held: once");
    CHECK(launch_hotkey_report(&h, phantom, 8) == 0 && launch_hotkey_report(&h, alt_f11, 8) == 0, "still held");
    CHECK(launch_hotkey_report(&h, both, 8) == LAUNCH_HOTKEY_LAUNCHER, "F12 as well: only that one is new");
    CHECK(launch_hotkey_report(&h, f12, 8) == 0 && launch_hotkey_report(&h, both, 8) == LAUNCH_HOTKEY_SWAP,
          "F11 let go and pressed again");
    CHECK(launch_hotkey_report(&h, none, 8) == 0 && launch_hotkey_report(&h, altgr_f11, 8) == LAUNCH_HOTKEY_SWAP,
          "right Alt + F11, next to another key");
    launch_hotkey_unplug(&h);
    CHECK(launch_hotkey_report(&h, both, 8) == (LAUNCH_HOTKEY_SWAP | LAUNCH_HOTKEY_LAUNCHER), "both in one report");
    CHECK(h.presses == 6, "%u presses", (unsigned)h.presses);
    link_set_event(LINK_EVENT_SWAP);
    CHECK(read_reg(LINK_REG_EVENTS) == LINK_EVENT_SWAP, "its bit in EVENTS");
    write_reg(LINK_REG_EVENTS, LINK_EVENT_HOTKEY);
    CHECK(read_reg(LINK_REG_EVENTS) == LINK_EVENT_SWAP, "stays when the other one is cleared");
    write_reg(LINK_REG_EVENTS, LINK_EVENT_SWAP);
    CHECK(read_reg(LINK_REG_EVENTS) == 0, "cleared");
}

// Two keyboards on a hub: each instance has its own state.
static void test_instances(void) {
    printf("two keyboards\n");
    launch_hotkeys_t a;
    memset(&a, 0, sizeof(a));
    const uint8_t none[8] = {0};
    const uint8_t key_a[8] = {0, 0, KEY_A};
    const uint8_t both[8] = {LALT, 0, F12};
    const uint8_t both_a[8] = {LALT, 0, F12, KEY_A};
    const uint8_t alt[8] = {LALT};
    const uint8_t f12[8] = {0, 0, F12};
    CHECK(launch_hotkeys_report(&a, 0, both, 8), "keyboard 0 fires");
    CHECK(!launch_hotkeys_report(&a, 1, key_a, 8), "a key on keyboard 1");
    CHECK(!launch_hotkeys_report(&a, 0, both_a, 8), "keyboard 0 still holds it: no second press");
    CHECK(launch_hotkeys_report(&a, 1, both, 8), "keyboard 1 fires by itself");
    launch_hotkeys_unplug(&a, 1);
    CHECK(!launch_hotkeys_report(&a, 0, both, 8), "keyboard 1 unplugged: keyboard 0 still holds it");
    CHECK(launch_hotkeys_report(&a, 1, both, 8), "keyboard 1 plugged in again fires");
    launch_hotkeys_report(&a, 0, none, 8);
    launch_hotkeys_report(&a, 1, none, 8);
    CHECK(!launch_hotkeys_report(&a, 0, alt, 8), "Alt on one keyboard ...");
    CHECK(!launch_hotkeys_report(&a, 1, f12, 8), "... and F12 on the other: no hotkey");
    CHECK(launch_hotkeys_report(&a, LAUNCH_HOTKEY_INSTANCES - 1, both, 8), "the last instance");
    CHECK(!launch_hotkeys_report(&a, LAUNCH_HOTKEY_INSTANCES, both, 8), "an instance that does not exist");
    launch_hotkeys_unplug(&a, LAUNCH_HOTKEY_INSTANCES);  // writes nothing (the sanitizer build would tell)
    CHECK(a.h[0].presses == 1 && a.h[1].presses == 2, "presses per keyboard: %u and %u", (unsigned)a.h[0].presses,
          (unsigned)a.h[1].presses);
}

// From the keyboard to the register and back, as usb_host.cpp and the
// supervisor (#97, launch.c) use them.
static void test_end_to_end(void) {
    printf("keyboard to supervisor\n");
    start_u1501();
    launch_hotkey_t h;
    launch_hotkey_init(&h);
    unsigned starts = 0;
    for (unsigned round = 0; round < 3; round++) {
        if (rep(&h, LALT, F12, 0)) {
            link_set_event(LINK_EVENT_HOTKEY);
        }
        for (unsigned poll = 0; poll < 3; poll++) {
            const uint8_t e = read_reg(LINK_REG_EVENTS);
            if (e != 0xFF && (e & LINK_EVENT_HOTKEY)) {
                starts++;
                write_reg(LINK_REG_EVENTS, LINK_EVENT_HOTKEY);
            }
            (void)rep(&h, LALT, F12, 0);  // still held while the supervisor polls
        }
        rep(&h, 0, 0, 0);
    }
    CHECK(starts == 3, "three presses, three starts, not %u", starts);
    CHECK(read_reg(LINK_REG_EVENTS) == 0, "nothing left over");
}

int main(void) {
    test_events();
    test_neighbours();
    test_hotkey();
    test_swap_key();
    test_instances();
    test_end_to_end();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
