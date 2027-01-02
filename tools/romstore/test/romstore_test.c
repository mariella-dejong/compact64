// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of c64romstore.c (#52) against a model of the AT24C256C: the
// address counter, page writes that wrap inside the page, write cycles of
// 5 ms without an acknowledge, a power cut at any page, transfer errors, a
// stuck bus, write protect, a worn cell and a smaller part. Times are simulated at the
// I2C bit rate; they say nothing about rise times or a real part.

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c64bus_pins.h"
#include "c64romstore.h"
#include "hardware/gpio.h"
#include "pico/error.h"
#include "pico/time.h"

_Static_assert(C64RS_SIZE == C64_ROM_SIZE, "size of the ROM array");
_Static_assert(C64_ROM_BASIC == 0 && C64_ROM_KERNAL == C64RS_BASIC_SIZE &&
                   C64_ROM_CHAR == C64RS_BASIC_SIZE + C64RS_KERNAL_SIZE,
               "order of the ROM array");
_Static_assert(C64RS_SDA_PIN == C64_GPIO_EE_SDA && C64RS_SCL_PIN == C64_GPIO_EE_SCL, "pins");

struct i2c_inst {
    int unused;
};
static struct i2c_inst port;
#define I2C (&port)

static unsigned checks, failures;
#define CHECK(c)                                                          \
    do {                                                                  \
        checks++;                                                         \
        if (!(c)) {                                                       \
            failures++;                                                   \
            if (failures < 30) {                                          \
                printf("%s:%d: failed: %s\n", __func__, __LINE__, #c);    \
            }                                                             \
        }                                                                 \
    } while (0)

// The model.
static struct {
    uint8_t mem[0x8000];
    uint32_t size;  // 0x8000; smaller parts ignore the high address bits
    uint32_t counter;
    uint64_t now, busy_until;
    uint32_t baud;
    unsigned inits, page_writes;
    bool started;
    bool absent, protect;
    unsigned stuck;         // SCL clocks until SDA is released; 1000: never
    bool sda_low, scl_low;  // driven by the pins as GPIOs
    bool reading;           // in the middle of a read: it shifts out rd[] ...
    uint8_t rd[3];
    unsigned rd_slot;       // ... bit by bit, with the acknowledge in every ninth slot
    long fail_in;           // the transfer after this many fails (-1: never)
    unsigned fail_n;        // that many in a row
    int fail_how;           // 0 no acknowledge, 1 timeout, 2 half of the data
    long flip_in;           // flips a bit in the read after this many (-1)
    unsigned flip_n;
    long cut_at;            // power cut during this page write (-1: never)
    int cut_bytes;          // bytes of that page that are already written
    bool cut_garbage;       // the next byte of the page is half written
    int cut_torn;           // the whole page is half written: 1 to TORN_KINDS, 0 not
    long worn;              // a cell that keeps bit 0 at 0 (-1: none)
} m;
static jmp_buf power_cut;

// The part erases and writes all bytes of a page at the same time, so a cut can
// leave each of them as it was, erased, written, or with some of its bits done.
#define TORN_KINDS 4
static uint8_t torn(uint8_t was, uint8_t to) {
    const unsigned r = (unsigned)rand() >> 7;
    switch (m.cut_torn) {
    case 1:  // in the erase
        return was | (uint8_t)r;
    case 2:  // after the erase
        return to | (uint8_t)r;
    case 3:  // nearly done: one byte in 32 is not
        return r % 32u ? to : 0xFF;
    default:
        return r & 0x100 ? (uint8_t)r : r & 0x200 ? was : r & 0x400 ? to : 0xFF;
    }
}

uint32_t time_us_32(void) {
    m.now++;
    return (uint32_t)m.now;
}
void sleep_us(uint64_t us) { m.now += us; }

void gpio_init(unsigned gpio) {
    CHECK(gpio == 42 || gpio == 43);
    m.started = false;
}
void gpio_set_function(unsigned gpio, int fn) {
    CHECK((gpio == 42 || gpio == 43) && fn == GPIO_FUNC_I2C);
}
void gpio_pull_up(unsigned gpio) { CHECK(gpio == 42 || gpio == 43); }
void gpio_put(unsigned gpio, bool value) { CHECK((gpio == 42 || gpio == 43) && !value); }
static bool slave_low(void) {
    const unsigned bit = m.rd_slot % 9;
    return m.stuck || (m.reading && bit < 8 && !(m.rd[m.rd_slot / 9 % 3] >> (7 - bit) & 1));
}
static bool sda(void) { return !m.sda_low && !slave_low(); }
void gpio_set_dir(unsigned gpio, bool out) {
    if (gpio == 43) {
        if (m.scl_low && !out && m.stuck && m.stuck < 1000) {
            m.stuck--;
        }
        if (!m.scl_low && out) {
            m.rd_slot++;  // the next bit comes with SCL's falling edge
        } else if (m.scl_low && !out && m.rd_slot % 9 == 8 && sda()) {
            m.reading = false;  // not acknowledged: the read ends
        }
        m.scl_low = out;
    } else {
        const bool before = sda();
        m.sda_low = out;
        if (!m.scl_low && sda() != before) {
            m.reading = false;  // a start or stop condition
        }
    }
}
bool gpio_get(unsigned gpio) { return gpio == 42 ? sda() : !m.scl_low; }

unsigned i2c_init(i2c_inst_t *i2c, unsigned baud) {
    CHECK(i2c == I2C && !m.sda_low && !m.scl_low);
    m.baud = baud;
    m.inits++;
    m.started = true;
    return baud;
}

static void bytes_time(size_t n) { m.now += (uint64_t)n * 9 * 1000000 / m.baud + 1; }

// Returns 0, or the error of this transfer.
static int common(i2c_inst_t *i2c, uint8_t addr, size_t len, unsigned timeout_us, bool *half) {
    CHECK(i2c == I2C && m.started && len > 0);
    CHECK((uint64_t)(len + 1) * 9 * 1000000 / m.baud < timeout_us);
    *half = false;
    if (slave_low()) {
        m.now += timeout_us;
        return PICO_ERROR_TIMEOUT;
    }
    if (m.absent || addr != 0x57 || m.now < m.busy_until) {
        bytes_time(1);
        return PICO_ERROR_GENERIC;
    }
    if (m.fail_in >= 0 && m.fail_in-- == 0) {
        if (m.fail_n && --m.fail_n) {
            m.fail_in = 0;
        }
        if (m.fail_how == 2) {
            *half = true;
            return 0;
        }
        m.now += m.fail_how ? timeout_us : 30;
        m.stuck = m.fail_how ? 3 : 0;  // a timeout leaves the bus held
        return m.fail_how ? PICO_ERROR_TIMEOUT : PICO_ERROR_GENERIC;
    }
    return 0;
}

int i2c_write_timeout_us(i2c_inst_t *i2c, uint8_t addr, const uint8_t *src, size_t len, bool nostop,
                         unsigned timeout_us) {
    bool half;
    const int e = common(i2c, addr, len, timeout_us, &half);
    if (e) {
        return e;
    }
    const size_t sent = half ? len / 2 : len;
    bytes_time(sent + 1);
    if (sent < 2) {
        return (int)sent;
    }
    m.counter = (src[0] << 8 | src[1]) & (m.size - 1);
    if (sent == 2) {
        return (int)sent;
    }
    CHECK(!nostop);
    // A page write: the low six address bits wrap.
    CHECK(sent - 2 <= 64 && (m.counter & 63) + (sent - 2) <= 64);
    const bool cut = m.cut_at >= 0 && (long)m.page_writes == m.cut_at;
    m.page_writes++;
    const uint32_t page = m.counter & ~63u;
    for (size_t i = 0; i < sent - 2 && !m.protect; i++) {
        uint8_t *cell = &m.mem[page | ((m.counter + i) & 63)];
        if (cut && m.cut_torn) {
            *cell = torn(*cell, src[2 + i]);
            continue;
        }
        if (cut && (int)i >= m.cut_bytes) {
            if (m.cut_garbage) {
                *cell ^= 0x5A;
            }
            break;
        }
        *cell = src[2 + i];
        if (cell - m.mem == m.worn) {
            *cell &= 0xFE;
        }
    }
    if (cut) {
        longjmp(power_cut, 1);
    }
    if (!m.protect) {
        m.busy_until = m.now + 5000;
    }
    return (int)sent;
}

int i2c_read_timeout_us(i2c_inst_t *i2c, uint8_t addr, uint8_t *dst, size_t len, bool nostop, unsigned timeout_us) {
    bool half;
    const int e = common(i2c, addr, len, timeout_us, &half);
    CHECK(!nostop);
    if (e) {
        return e;
    }
    if (half) {
        return PICO_ERROR_GENERIC;
    }
    bytes_time(len + 1);
    for (size_t i = 0; i < len; i++) {
        dst[i] = m.mem[m.counter];
        m.counter = (m.counter + 1) & (m.size - 1);
    }
    if (m.flip_in >= 0 && m.flip_in-- == 0) {
        dst[len / 2] ^= 0x10;
        if (m.flip_n && --m.flip_n) {
            m.flip_in = 0;
        }
    }
    return (int)len;
}

// Everything back to a good part; its content stays.
static void heal(void) {
    m.size = 0x8000;
    m.absent = m.protect = m.sda_low = m.scl_low = m.reading = false;
    m.stuck = 0;
    m.fail_in = m.flip_in = m.cut_at = m.worn = -1;
    m.fail_n = m.flip_n = 0;
    m.page_writes = 0;
    m.cut_garbage = false;
    m.cut_torn = 0;
}

static void fresh(void) {
    memset(&m, 0, sizeof(m));
    memset(m.mem, 0xFF, sizeof(m.mem));
    heal();
    c64rs_bus_init(I2C, 0);
    CHECK(m.baud == 400000);
}

static uint8_t set_a[C64RS_SIZE], set_b[C64RS_SIZE], got[C64RS_SIZE];
static const uint8_t id_a[8] = {1, 2, 3, 4, 5, 6, 7, 8}, id_b[8] = {9, 9, 9, 9, 9, 9, 9, 9};
static c64rs_report_t r;
static c64rs_info_t info;

static bool holds(const uint8_t *set, const uint8_t *id) {
    memset(got, 0, sizeof(got));
    return c64rs_load(I2C, got, &info, &r) == C64RS_OK && !memcmp(got, set, sizeof(got)) && !memcmp(info.id, id, 8);
}

static void put32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}
static void seal(void) { put32(m.mem + 60, c64rs_crc32(m.mem, 60)); }

static void test_layout(void) {
    CHECK(c64rs_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u);
    fresh();
    memset(m.mem + 0x40, 0xA5, 0xFC0);
    memset(m.mem + 0x6000, 0xA5, 0x2000);
    CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, C64RS_CHAR, &r) == C64RS_OK);
    CHECK(!r.unchanged && r.retries == 0 && m.page_writes == 322);
    // The header as the issue describes it, byte by byte.
    uint8_t h[64] = {'C', '6', '4', 'R', 1, 7, 4, 0, 1, 2, 3, 4, 5, 6, 7, 8};
    put32(h + 16, c64rs_crc32(set_a, 0x2000));
    put32(h + 20, c64rs_crc32(set_a + 0x2000, 0x2000));
    put32(h + 24, c64rs_crc32(set_a + 0x4000, 0x1000));
    put32(h + 60, c64rs_crc32(h, 60));
    CHECK(!memcmp(m.mem, h, 64));
    CHECK(!memcmp(m.mem + 0x1000, set_a, C64RS_SIZE));
    unsigned other = 0;
    for (unsigned a = 0x40; a < 0x8000; a++) {
        other += (a < 0x1000 || a >= 0x6000) && m.mem[a] != 0xA5;
    }
    CHECK(other == 0);
    CHECK(holds(set_a, id_a) && info.stubs == C64RS_CHAR && info.present == C64RS_ALL && r.retries == 0);
    CHECK(c64rs_info(I2C, &info, NULL) == C64RS_OK && !memcmp(info.id, id_a, 8));
}

static void test_store_again(void) {
    fresh();
    CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, &r) == C64RS_OK);
    m.page_writes = 0;
    CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, &r) == C64RS_OK && r.unchanged && m.page_writes == 0);
    CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 1, &r) == C64RS_OK && !r.unchanged);  // other stubs
    CHECK(c64rs_store(I2C, set_b, id_b, C64RS_ALL, 0, &r) == C64RS_OK && !r.unchanged && holds(set_b, id_b));
    m.mem[0x3456] ^= 1;  // the same header, but a damaged image
    CHECK(c64rs_store(I2C, set_b, id_b, C64RS_ALL, 0, &r) == C64RS_OK && !r.unchanged && r.error == C64RS_OK);
    CHECK(holds(set_b, id_b));
    CHECK(c64rs_erase(I2C, &r) == C64RS_OK && c64rs_info(I2C, &info, &r) == C64RS_EMPTY);
    CHECK(c64rs_load(I2C, got, NULL, NULL) == C64RS_EMPTY);
}

static void test_damage(void) {
    static const uint16_t at[3] = {0x1000, 0x4FFF, 0x5800};
    static const uint8_t bit[3] = {C64RS_BASIC, C64RS_KERNAL, C64RS_CHAR};
    fresh();
    CHECK(c64rs_load(I2C, got, &info, &r) == C64RS_EMPTY && r.bad == C64RS_ALL);
    CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, NULL) == C64RS_OK);
    for (unsigned mask = 1; mask < 8; mask++) {
        for (int i = 0; i < 3; i++) {
            m.mem[at[i]] ^= mask >> i & 1;
        }
        unsigned bad = 0;
        for (int i = 0; i < 3; i++) {
            bad |= mask >> i & 1 ? bit[i] : 0;
        }
        CHECK(c64rs_load(I2C, got, &info, &r) == C64RS_BAD_IMAGE && r.bad == bad);
        for (unsigned i = 0; i < 3; i++) {  // the others are good
            CHECK((bad & bit[i]) || !memcmp(got + i * 0x2000, set_a + i * 0x2000, i < 2 ? 0x2000 : 0x1000));
        }
        for (int i = 0; i < 3; i++) {
            m.mem[at[i]] ^= mask >> i & 1;
        }
    }
    for (unsigned i = 0; i < 64 * 8; i++) {  // any single bit of the header
        m.mem[i / 8] ^= 1u << (i % 8);
        const c64rs_error_t e = c64rs_load(I2C, got, &info, &r);
        CHECK(e == (i < 32 ? C64RS_EMPTY : i < 40 ? C64RS_BAD_LAYOUT : C64RS_BAD_HEADER));
        m.mem[i / 8] ^= 1u << (i % 8);
    }
    CHECK(holds(set_a, id_a));
    m.mem[5] = 5;  // a valid header without a KERNAL
    seal();
    CHECK(c64rs_info(I2C, &info, &r) == C64RS_OK && info.present == 5);
    CHECK(c64rs_load(I2C, got, &info, &r) == C64RS_BAD_IMAGE && r.bad == C64RS_KERNAL);
}

// Cuts the power in every page write of a store over another set, with
// several numbers of bytes already written. Afterwards the EEPROM may hold
// the old set or none, and a new store must work.
static void test_power_cut(void) {
    static const int bytes[] = {0, 1, 4, 5, 8, 16, 28, 60, 61, 63, 64};
    static uint8_t before[0x8000];
    volatile unsigned old = 0, none = 0, complete = 0;
    fresh();
    CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, NULL) == C64RS_OK);
    memcpy(before, m.mem, sizeof(before));
    for (volatile long page = 0; page < 322; page++) {
        for (volatile unsigned b = 0; b < sizeof(bytes) / sizeof(bytes[0]); b++) {
            for (volatile int garbage = 0; garbage < 2; garbage++) {
                memcpy(m.mem, before, sizeof(before));
                heal();
                m.cut_at = page;
                m.cut_bytes = bytes[b];
                m.cut_garbage = garbage;
                if (!setjmp(power_cut)) {
                    c64rs_store(I2C, set_b, id_b, C64RS_ALL, 0, NULL);
                    CHECK(!"the power cut did not come");
                }
                heal();
                m.busy_until = 0;
                c64rs_bus_init(I2C, 0);
                const c64rs_error_t e = c64rs_load(I2C, got, &info, &r);
                if (e == C64RS_OK) {
                    const bool is_old = !memcmp(got, set_a, sizeof(got)) && !memcmp(info.id, id_a, 8);
                    const bool is_new = !memcmp(got, set_b, sizeof(got)) && !memcmp(info.id, id_b, 8);
                    CHECK(is_old ? page == 0 : is_new && page == 321 && bytes[b] == 64);
                    old = old + is_old;
                    complete = complete + is_new;
                } else {
                    CHECK(e == C64RS_EMPTY || e == C64RS_BAD_HEADER || e == C64RS_BAD_LAYOUT);
                    none = none + 1;
                }
                if (page % 40 == 0 || page == 321) {
                    CHECK(c64rs_store(I2C, set_b, id_b, C64RS_ALL, 0, NULL) == C64RS_OK && holds(set_b, id_b));
                }
            }
        }
    }
    printf("power cuts: %u old set, %u no set, %u new set\n", old, none, complete);
}

// Stores one of two sets, and the power goes in this page. False: it was done
// before.
static bool store_cut(bool second, long page, int kind) {
    heal();
    m.cut_at = page;
    m.cut_torn = kind;
    m.cut_bytes = 0;  // kind 0: nothing of the page
    if (!setjmp(power_cut)) {
        CHECK(c64rs_store(I2C, second ? set_b : set_a, second ? id_b : id_a, C64RS_ALL, 0, NULL) == C64RS_OK);
        heal();
        return false;
    }
    heal();
    m.busy_until = 0;
    c64rs_bus_init(I2C, 0);
    return true;
}

// The same with a page that is torn as a whole, for every page, and with a
// second cut in the store that follows. What loads is one of the two sets.
static void test_torn_pages(void) {
    static uint8_t before[0x8000];
    volatile unsigned whole = 0, none = 0;
    fresh();
    CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, NULL) == C64RS_OK);
    memcpy(before, m.mem, sizeof(before));
    for (volatile long page = 0; page < 322; page++) {
        for (volatile int kind = 0; kind <= TORN_KINDS; kind++) {
            memcpy(m.mem, before, sizeof(before));
            CHECK(store_cut(true, page, kind));
            for (volatile int again = 0; again < 2; again++) {
                const c64rs_error_t e = c64rs_load(I2C, got, &info, &r);
                if (e == C64RS_OK) {
                    CHECK((!memcmp(got, set_a, sizeof(got)) && !memcmp(info.id, id_a, 8)) ||
                          (!memcmp(got, set_b, sizeof(got)) && !memcmp(info.id, id_b, 8)));
                    whole = whole + 1;
                } else {
                    CHECK(e == C64RS_EMPTY || e == C64RS_BAD_HEADER || e == C64RS_BAD_LAYOUT);
                    none = none + 1;
                }
                if (!again) {
                    (void)store_cut(rand() >> 7 & 1, rand() % 324, rand() % (TORN_KINDS + 1));
                }
            }
            if (page % 40 == 0 || page == 321) {
                CHECK(c64rs_store(I2C, set_b, id_b, C64RS_ALL, 0, NULL) == C64RS_OK && holds(set_b, id_b));
            }
        }
    }
    printf("torn pages: %u times a whole set, %u times no set\n", whole, none);
    CHECK(whole && none);
}

// One to three failed transfers in a row, at any point of a load and at many
// of a store.
static void test_transfer_errors(void) {
    fresh();
    CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, NULL) == C64RS_OK);
    for (int how = 0; how < 3; how++) {
        for (long at = 0; at < 160; at++) {
            for (unsigned n = 1; n <= 2; n++) {
                heal();
                m.fail_in = at;
                m.fail_n = n;
                m.fail_how = how;
                CHECK(holds(set_a, id_a));
            }
            heal();
            m.fail_in = at;
            m.fail_n = 1000000;
            m.fail_how = how;
            const c64rs_error_t e = c64rs_load(I2C, got, &info, &r);
            CHECK(e == (how == 1 ? C64RS_BUS_TIMEOUT : C64RS_NO_ANSWER));
            // What was read before the failure counts, the rest is bad.
            CHECK(r.bad == 7 || r.bad == 6 || r.bad == 4);
            CHECK((r.bad & 1) || !memcmp(got, set_a, 0x2000));
            CHECK((r.bad & 2) || !memcmp(got + 0x2000, set_a + 0x2000, 0x2000));
            heal();
        }
        for (long at = 0; at < 1500; at += 7) {
            heal();
            m.busy_until = 0;
            CHECK(c64rs_erase(I2C, NULL) == C64RS_OK);
            m.fail_in = at;
            m.fail_n = 1 + at % 2;
            m.fail_how = how;
            CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, &r) == C64RS_OK && r.error == C64RS_OK);
            heal();
            CHECK(holds(set_a, id_a));
        }
    }
    for (long at = 1; at < 82; at++) {  // a bit read wrong
        heal();
        m.flip_in = at;
        m.flip_n = 1;
        CHECK(holds(set_a, id_a) && r.retries == 1);
    }
}

static void test_bus(void) {
    fresh();
    CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, NULL) == C64RS_OK);
    // U1401 was reset while the EEPROM held SDA low.
    for (unsigned clocks = 1; clocks <= 9; clocks++) {
        m.stuck = clocks;
        c64rs_bus_init(I2C, 400000);
        CHECK(m.stuck == 0 && holds(set_a, id_a) && r.retries == 0);
    }
    // ... or in the middle of a read, at any bit of any two bytes.
    for (unsigned v = 0; v < 0x10000; v++) {
        for (unsigned slot = 0; slot < 9; slot++) {
            m.rd[0] = (uint8_t)(v >> 8);
            m.rd[1] = m.rd[2] = (uint8_t)v;
            m.rd_slot = slot;
            m.reading = true;
            c64rs_bus_init(I2C, 400000);
            CHECK(!m.reading);
        }
    }
    // ... or during a write cycle.
    m.busy_until = m.now + 5000;
    CHECK(holds(set_a, id_a));
    // Stuck for good, and no EEPROM: an error soon, not a hang.
    m.stuck = 1000;
    uint64_t t0 = m.now;
    CHECK(c64rs_load(I2C, got, &info, &r) == C64RS_BUS_TIMEOUT);
    printf("stuck bus: %u us\n", (unsigned)(m.now - t0));
    CHECK(m.now - t0 < 20000);
    heal();
    m.absent = true;
    t0 = m.now;
    CHECK(c64rs_load(I2C, got, &info, &r) == C64RS_NO_ANSWER);
    printf("no EEPROM: %u us\n", (unsigned)(m.now - t0));
    CHECK(m.now - t0 < 20000);
    CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, &r) == C64RS_NO_ANSWER);
    heal();
    CHECK(holds(set_a, id_a));  // works again without a new bus_init
}

static void test_wrong_parts(void) {
    fresh();
    CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, NULL) == C64RS_OK);
    m.protect = true;  // the old set must survive
    CHECK(c64rs_store(I2C, set_b, id_b, C64RS_ALL, 0, &r) == C64RS_VERIFY && r.addr == 0 && m.page_writes == 323);
    m.protect = false;
    CHECK(holds(set_a, id_a));
    for (uint32_t size = 0x1000; size < 0x8000; size *= 2) {
        fresh();
        m.size = size;
        CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, &r) == C64RS_VERIFY);
        CHECK(c64rs_load(I2C, got, &info, &r) != C64RS_OK);
    }
}

// A cell that does not keep its data: in the header or in an image, the store
// reports it, and no set counts as valid afterwards.
static void test_worn_cell(void) {
    unsigned found = 0;
    for (long at = 0x1000; at < 0x6000; at += 1237) {
        fresh();
        m.worn = at;
        const bool differs = set_a[at - 0x1000] & 1;
        const c64rs_error_t e = c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, &r);
        CHECK(differs ? e == C64RS_VERIFY && r.addr == at : e == C64RS_OK);
        CHECK(c64rs_load(I2C, got, &info, &r) == (differs ? C64RS_EMPTY : C64RS_OK));
        found += differs;
    }
    CHECK(found > 3);
    fresh();
    m.worn = 8;
    CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, &r) == C64RS_VERIFY && r.addr == 8);
}

// Sets with only some of the parts, over a complete one.
static void test_partial_sets(void) {
    static const uint16_t offset[3] = {0, 0x2000, 0x4000}, size[3] = {0x2000, 0x2000, 0x1000};
    for (uint8_t present = 1; present < 8; present++) {
        fresh();
        CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, NULL) == C64RS_OK);
        m.page_writes = 0;
        CHECK(c64rs_store(I2C, set_b, id_b, present, present & 4, &r) == C64RS_OK && !r.unchanged);
        unsigned pages = 2;
        for (int i = 0; i < 3; i++) {
            pages += present >> i & 1 ? size[i] / 64u : 0;
        }
        CHECK(m.page_writes == pages);
        const c64rs_error_t e = c64rs_load(I2C, got, &info, &r);
        CHECK(e == (present == 7 ? C64RS_OK : C64RS_BAD_IMAGE) && r.bad == (7 & ~present));
        CHECK(info.present == present && info.stubs == (present & 4) && r.retries == 0);
        for (int i = 0; i < 3; i++) {
            CHECK((r.bad >> i & 1) || !memcmp(got + offset[i], set_b + offset[i], size[i]));
            CHECK((present >> i & 1) || info.crc[i] == 0);
        }
        CHECK(c64rs_store(I2C, set_b, id_b, present, present & 4, &r) == C64RS_OK && r.unchanged);
    }
}

static void test_arguments(void) {
    fresh();
    CHECK(c64rs_info(I2C, NULL, &r) == C64RS_BAD_ARGUMENT && r.error == C64RS_BAD_ARGUMENT);
    CHECK(c64rs_load(I2C, NULL, &info, NULL) == C64RS_BAD_ARGUMENT);
    CHECK(c64rs_store(I2C, NULL, id_a, C64RS_ALL, 0, NULL) == C64RS_BAD_ARGUMENT);
    CHECK(c64rs_store(I2C, set_a, NULL, C64RS_ALL, 0, NULL) == C64RS_BAD_ARGUMENT);
    CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 8, NULL) == C64RS_BAD_ARGUMENT);
    CHECK(c64rs_store(I2C, set_a, id_a, 0, 0, NULL) == C64RS_BAD_ARGUMENT);
    CHECK(c64rs_store(I2C, set_a, id_a, 8, 0, NULL) == C64RS_BAD_ARGUMENT);
    CHECK(c64rs_store(I2C, set_a, id_a, 3, 4, NULL) == C64RS_BAD_ARGUMENT);
    CHECK(m.page_writes == 0);
    for (int e = C64RS_OK; e <= C64RS_BAD_ARGUMENT; e++) {
        CHECK(strcmp(c64rs_error_name((c64rs_error_t)e), "?"));
    }
    CHECK(!strcmp(c64rs_error_name((c64rs_error_t)99), "?"));
}

static void test_time(void) {
    fresh();
    uint64_t t0 = m.now;
    CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, NULL) == C64RS_OK);
    const unsigned store = (unsigned)(m.now - t0);
    t0 = m.now;
    CHECK(holds(set_a, id_a));
    const unsigned load = (unsigned)(m.now - t0);
    printf("at 400 kHz, 5 ms per page: store %u us, load %u us\n", store, load);
    CHECK(load < 500000 && store < 3000000);
}

int main(void) {
    srand(52);
    for (unsigned i = 0; i < C64RS_SIZE; i++) {
        set_a[i] = (uint8_t)(rand() >> 7);
        set_b[i] = (uint8_t)(rand() >> 7);
    }
    test_layout();
    test_store_again();
    test_damage();
    test_power_cut();
    test_torn_pages();
    test_transfer_errors();
    test_bus();
    test_wrong_parts();
    test_worn_cell();
    test_partial_sets();
    test_arguments();
    test_time();
    printf("romstore_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
