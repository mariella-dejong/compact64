// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Unit tests of the 6526 model for what the Lorenz test suite does not cover:
// reset state, ports, ~PC, ~FLAG, time of day and the serial port. Expected
// behaviour from the 6526 data sheet (MOS, 1982), and where that says nothing
// from measurements on real chips (tools/cia/README.md, "Status").

#include <stdio.h>
#include <string.h>

#include "cia6526.h"

static int failures, checks;

#define CHECK(cond)                                                     \
    do {                                                                \
        checks++;                                                       \
        if (!(cond)) {                                                  \
            failures++;                                                 \
            printf("%s:%d: %s: FAIL %s\n", __FILE__, __LINE__, __func__, #cond); \
        }                                                               \
    } while (0)

#define CHECK_EQ(a, b)                                                  \
    do {                                                                \
        checks++;                                                       \
        const unsigned va = (unsigned)(a), vb = (unsigned)(b);          \
        if (va != vb) {                                                 \
            failures++;                                                 \
            printf("%s:%d: %s: FAIL %s == 0x%02x, expected 0x%02x\n", __FILE__, __LINE__, \
                   __func__, #a, va, vb);                               \
        }                                                               \
    } while (0)

static void cycles(cia_t *c, int n) {
    while (n-- > 0) {
        cia_clock(c);
    }
}

static void test_reset(void) {
    cia_t c;
    cia_init(&c, CIA_MODEL_6526);
    CHECK_EQ(cia_peek(&c, CIA_DDRA), 0x00);
    CHECK_EQ(cia_peek(&c, CIA_DDRB), 0x00);
    CHECK_EQ(cia_pa_out(&c), 0xFF);  // all inputs, pulled up
    CHECK_EQ(cia_pb_out(&c), 0xFF);
    CHECK_EQ(cia_peek(&c, CIA_TALO), 0xFF);
    CHECK_EQ(cia_peek(&c, CIA_TAHI), 0xFF);
    CHECK_EQ(cia_peek(&c, CIA_CRA), 0x00);
    CHECK_EQ(cia_peek(&c, CIA_CRB), 0x00);
    CHECK_EQ(cia_peek(&c, CIA_ICR), 0x00);
    CHECK(!cia_irq(&c));
    CHECK_EQ(cia_peek(&c, CIA_TODHR), 0x01);
}

static void test_ports(void) {
    cia_t c;
    cia_init(&c, CIA_MODEL_6526);
    cia_write(&c, CIA_DDRA, 0x0F);
    cia_write(&c, CIA_PRA, 0x05);
    CHECK_EQ(cia_pa_out(&c), 0xF5);  // inputs high, outputs as written
    c.pa_pins = 0x35;
    CHECK_EQ(cia_peek(&c, CIA_PRA), 0x35);  // a read returns the pins
    CHECK_EQ(cia_peek(&c, CIA_DDRA), 0x0F);

    // PB6/PB7 carry the timer outputs when PBON is set, as outputs.
    cia_write(&c, CIA_DDRB, 0x00);
    cia_write(&c, CIA_CRA, 0x06);  // PBON, toggle, stopped
    CHECK_EQ(cia_pb_dir(&c) & 0xC0, 0x40);
    CHECK_EQ(cia_pb_out(&c) & 0x40, 0x00);  // toggle starts low after reset
    cia_write(&c, CIA_CRA, 0x07);           // start: rising START sets it
    CHECK_EQ(cia_pb_out(&c) & 0x40, 0x40);
}

static void test_pc(void) {
    cia_t c;
    cia_init(&c, CIA_MODEL_6526);
    cia_clock(&c);
    CHECK(!c.pc);
    (void)cia_read(&c, CIA_PRB);
    CHECK(!c.pc);  // not yet in the cycle of the access
    cia_clock(&c);
    CHECK(c.pc);   // low for the next cycle
    cia_clock(&c);
    CHECK(!c.pc);
    cia_write(&c, CIA_PRB, 0x12);
    cia_clock(&c);
    CHECK(c.pc);
    (void)cia_read(&c, CIA_PRA);  // port A does not pulse ~PC
    cia_clock(&c);
    CHECK(!c.pc);
}

static void test_flag(void) {
    cia_t c;
    cia_init(&c, CIA_MODEL_6526);
    cia_write(&c, CIA_ICR, 0x90);
    c.flag_in = false;  // falling edge
    cia_clock(&c);
    CHECK_EQ(cia_peek(&c, CIA_ICR) & 0x1F, CIA_INT_FLAG);
    cia_clock(&c);
    CHECK_EQ(cia_peek(&c, CIA_ICR), 0x90);
    cia_clock(&c);
    CHECK(cia_irq(&c));
    (void)cia_read(&c, CIA_ICR);
    cycles(&c, 3);  // still low, no new edge
    CHECK_EQ(cia_peek(&c, CIA_ICR), 0x00);
    CHECK(!cia_irq(&c));
}

static void tod_ticks(cia_t *c, int tenths, int per_tenth) {
    for (int i = 0; i < tenths * per_tenth; i++) {
        cia_tod_tick(c);
    }
}

static void test_tod(void) {
    cia_t c;
    cia_init(&c, CIA_MODEL_6526);
    cia_write(&c, CIA_CRA, 0x80);  // 50 Hz: five pin edges per tenth

    // Writing the hours stops the clock until the tenths are written.
    cia_write(&c, CIA_TODHR, 0x11);
    cia_write(&c, CIA_TODMIN, 0x59);
    cia_write(&c, CIA_TODSEC, 0x59);
    tod_ticks(&c, 3, 5);
    CHECK_EQ(cia_peek(&c, CIA_TOD10), 0x00);
    cia_write(&c, CIA_TOD10, 0x08);
    tod_ticks(&c, 1, 5);
    CHECK_EQ(cia_peek(&c, CIA_TOD10), 0x09);

    // 11:59:59.9 AM to 12:00:00.0 PM.
    tod_ticks(&c, 1, 5);
    CHECK_EQ(cia_peek(&c, CIA_TODHR), 0x92);
    CHECK_EQ(cia_peek(&c, CIA_TODMIN), 0x00);
    CHECK_EQ(cia_peek(&c, CIA_TODSEC), 0x00);
    CHECK_EQ(cia_peek(&c, CIA_TOD10), 0x00);

    // Reading the hours latches all four until the tenths are read.
    (void)cia_read(&c, CIA_TODHR);
    tod_ticks(&c, 12, 5);
    CHECK_EQ(cia_read(&c, CIA_TODSEC), 0x00);
    CHECK_EQ(cia_read(&c, CIA_TOD10), 0x00);
    CHECK_EQ(cia_read(&c, CIA_TODSEC), 0x01);
    CHECK_EQ(cia_read(&c, CIA_TOD10), 0x02);

    // 60 Hz: six edges per tenth.
    cia_write(&c, CIA_CRA, 0x00);
    cia_write(&c, CIA_TODHR, 0x01);
    cia_write(&c, CIA_TOD10, 0x00);
    tod_ticks(&c, 1, 5);
    CHECK_EQ(cia_peek(&c, CIA_TOD10), 0x00);
    cia_tod_tick(&c);
    CHECK_EQ(cia_peek(&c, CIA_TOD10), 0x01);

    // 12:59:59.9 PM to 1:00:00.0 PM.
    cia_write(&c, CIA_CRA, 0x80);
    cia_write(&c, CIA_TODHR, 0x92 ^ 0x80);  // writing 12 inverts AM/PM
    CHECK_EQ(cia_peek(&c, CIA_TODHR), 0x92);
    cia_write(&c, CIA_TODMIN, 0x59);
    cia_write(&c, CIA_TODSEC, 0x59);
    cia_write(&c, CIA_TOD10, 0x09);
    tod_ticks(&c, 1, 5);
    CHECK_EQ(cia_peek(&c, CIA_TODHR), 0x81);
}

static void test_alarm(void) {
    cia_t c;
    cia_init(&c, CIA_MODEL_6526);
    cia_write(&c, CIA_CRA, 0x80);
    cia_write(&c, CIA_CRB, 0x80);  // writes go to the alarm
    cia_write(&c, CIA_TODHR, 0x01);
    cia_write(&c, CIA_TODMIN, 0x00);
    cia_write(&c, CIA_TODSEC, 0x01);
    cia_write(&c, CIA_TOD10, 0x00);
    cia_write(&c, CIA_CRB, 0x00);
    CHECK_EQ(cia_peek(&c, CIA_TODSEC), 0x00);  // the time is unchanged
    cia_write(&c, CIA_TOD10, 0x00);            // start the clock
    // While the alarm is written one register at a time it passed through
    // the current time (1:00:00.0), which the comparator catches.
    (void)cia_read(&c, CIA_ICR);
    cia_write(&c, CIA_ICR, 0x84);
    tod_ticks(&c, 9, 5);
    CHECK_EQ(cia_peek(&c, CIA_ICR) & 0x04, 0x00);
    tod_ticks(&c, 1, 5);
    CHECK_EQ(cia_peek(&c, CIA_ICR) & 0x04, 0x04);
    cycles(&c, 2);  // ICR bit 7 one cycle after the source
    CHECK_EQ(cia_peek(&c, CIA_ICR), 0x84);
    CHECK(!cia_irq(&c));
    cia_clock(&c);  // the pin one cycle after bit 7
    CHECK(cia_irq(&c));
}

// Edges of the TOD pin until the tenths change.
static int edges_to_change(cia_t *c) {
    const uint8_t before = c->tod[0];
    int n = 0;
    while (c->tod[0] == before && n < 100) {
        cia_tod_tick(c);
        n++;
    }
    return n;
}

// The divider of the TOD pin, and what starts and stops the clock.
static void test_tod_divider(void) {
    cia_t c;
    cia_init(&c, CIA_MODEL_6526);
    cia_write(&c, CIA_CRA, 0x80);
    // After a reset it stands still at 1:00:00.0 until the tenths are written.
    CHECK_EQ(edges_to_change(&c), 100);
    cia_write(&c, CIA_TODSEC, 0x00);
    cia_write(&c, CIA_TODMIN, 0x00);
    CHECK_EQ(edges_to_change(&c), 100);
    cia_write(&c, CIA_TOD10, 0x00);
    CHECK_EQ(edges_to_change(&c), 5);
    CHECK_EQ(edges_to_change(&c), 5);
    // Tenths written while it runs: the divider goes on.
    tod_ticks(&c, 1, 3);
    cia_write(&c, CIA_TOD10, 0x00);
    CHECK_EQ(edges_to_change(&c), 2);
    // After a stop it begins again.
    tod_ticks(&c, 1, 3);
    cia_write(&c, CIA_TODHR, 0x01);
    tod_ticks(&c, 1, 4);
    cia_write(&c, CIA_TOD10, 0x00);
    CHECK_EQ(edges_to_change(&c), 5);
    // 50 or 60 Hz counts at the edge that ends the tenth.
    cia_write(&c, CIA_CRA, 0x00);
    CHECK_EQ(edges_to_change(&c), 6);
    tod_ticks(&c, 1, 4);
    cia_write(&c, CIA_CRA, 0x80);
    CHECK_EQ(edges_to_change(&c), 1);
    // Set to 50 Hz after the fifth edge: it goes round once more.
    cia_write(&c, CIA_CRA, 0x00);
    tod_ticks(&c, 1, 5);
    cia_write(&c, CIA_CRA, 0x80);
    CHECK_EQ(edges_to_change(&c), 1 + 5);
    // With the alarm selected, writes neither stop nor start it.
    cia_write(&c, CIA_CRB, 0x80);
    cia_write(&c, CIA_TODHR, 0x05);
    CHECK_EQ(edges_to_change(&c), 5);
    cia_write(&c, CIA_CRB, 0x00);
    cia_write(&c, CIA_TODHR, 0x01);
    cia_write(&c, CIA_CRB, 0x80);
    cia_write(&c, CIA_TOD10, 0x00);
    CHECK_EQ(edges_to_change(&c), 100);
}

// Values that are no BCD, and 12 o'clock.
static void test_tod_digits(void) {
    cia_t c;
    cia_init(&c, CIA_MODEL_6526);
    cia_write(&c, CIA_CRA, 0x80);
    // Written, read back, and one hour later.
    static const uint8_t hours[][3] = {
        {0x00, 0x00, 0x01}, {0x09, 0x09, 0x10}, {0x0A, 0x0A, 0x0B}, {0x0F, 0x0F, 0x00}, {0x10, 0x10, 0x11},
        {0x11, 0x11, 0x92}, {0x12, 0x92, 0x81}, {0x13, 0x13, 0x14}, {0x19, 0x19, 0x1A}, {0x1F, 0x1F, 0x10},
        {0x91, 0x91, 0x12}, {0x92, 0x12, 0x01}, {0x8F, 0x8F, 0x80}, {0xFF, 0x9F, 0x90},
    };
    for (unsigned i = 0; i < sizeof(hours) / sizeof(hours[0]); i++) {
        cia_write(&c, CIA_TODHR, hours[i][0]);
        cia_write(&c, CIA_TODMIN, 0x59);
        cia_write(&c, CIA_TODSEC, 0x59);
        cia_write(&c, CIA_TOD10, 0x09);
        CHECK_EQ(cia_peek(&c, CIA_TODHR), hours[i][1]);
        tod_ticks(&c, 1, 5);
        CHECK_EQ(cia_peek(&c, CIA_TODHR), hours[i][2]);
        CHECK_EQ(cia_peek(&c, CIA_TODMIN), 0x00);
    }
    // Seconds and minutes: written, one later, and the carry.
    static const uint8_t sixty[][3] = {
        {0x09, 0x10, 0}, {0x0A, 0x0B, 0}, {0x0F, 0x00, 0}, {0x1F, 0x10, 0}, {0x59, 0x00, 1},
        {0x5F, 0x50, 0}, {0x69, 0x70, 0}, {0x79, 0x00, 0}, {0x7F, 0x70, 0}, {0xD9, 0x00, 1},
    };
    for (unsigned i = 0; i < sizeof(sixty) / sizeof(sixty[0]); i++) {
        cia_write(&c, CIA_TODHR, 0x01);
        cia_write(&c, CIA_TODMIN, 0x20);
        cia_write(&c, CIA_TODSEC, sixty[i][0]);
        cia_write(&c, CIA_TOD10, 0x09);
        tod_ticks(&c, 1, 5);
        CHECK_EQ(cia_peek(&c, CIA_TODSEC), sixty[i][1]);
        CHECK_EQ(cia_peek(&c, CIA_TODMIN), 0x20 + sixty[i][2]);
        cia_write(&c, CIA_TODMIN, sixty[i][0]);
        cia_write(&c, CIA_TODSEC, 0x59);
        cia_write(&c, CIA_TOD10, 0x09);
        tod_ticks(&c, 1, 5);
        CHECK_EQ(cia_peek(&c, CIA_TODMIN), sixty[i][1]);
        CHECK_EQ(cia_peek(&c, CIA_TODHR), 0x01 + sixty[i][2]);
    }
    // Tenths.
    cia_write(&c, CIA_TODSEC, 0x00);
    cia_write(&c, CIA_TOD10, 0x0A);
    tod_ticks(&c, 6, 5);
    CHECK_EQ(cia_peek(&c, CIA_TOD10), 0x00);
    CHECK_EQ(cia_peek(&c, CIA_TODSEC), 0x00);
}

// The alarm compares all the time, also when the time or the alarm is
// written, and sets the flag when they become equal, not while they are.
static void test_alarm_written(void) {
    cia_t c;
    cia_init(&c, CIA_MODEL_6526);
    // Reset: the alarm is 0:00:00.0, which the clock never reaches itself.
    cia_write(&c, CIA_TODHR, 0x00);
    CHECK_EQ(cia_read(&c, CIA_ICR) & 0x04, 0x04);
    cia_write(&c, CIA_TODMIN, 0x00);
    cia_write(&c, CIA_TOD10, 0x00);
    CHECK_EQ(cia_read(&c, CIA_ICR) & 0x04, 0x00);
    cia_write(&c, CIA_TODMIN, 0x01);
    CHECK_EQ(cia_read(&c, CIA_ICR) & 0x04, 0x00);
    cia_write(&c, CIA_CRB, 0x80);
    cia_write(&c, CIA_TODMIN, 0x01);
    CHECK_EQ(cia_read(&c, CIA_ICR) & 0x04, 0x04);
    // The alarm's 12 is not flipped: 12 written to it is 12 AM.
    cia_write(&c, CIA_TODHR, 0x12);
    cia_write(&c, CIA_CRB, 0x00);
    cia_write(&c, CIA_TODHR, 0x12);
    CHECK_EQ(cia_read(&c, CIA_ICR) & 0x04, 0x00);
    cia_write(&c, CIA_TODHR, 0x92);
    CHECK_EQ(cia_read(&c, CIA_ICR) & 0x04, 0x04);
}

static void test_serial_out(void) {
    cia_t c;
    cia_init(&c, CIA_MODEL_6526);
    cia_write(&c, CIA_TALO, 0x01);
    cia_write(&c, CIA_TAHI, 0x00);
    cia_write(&c, CIA_CRA, 0x51);  // serial out, force load, start
    cia_write(&c, CIA_SDR, 0xA5);
    uint8_t got = 0;
    int bits = 0;
    bool prev_cnt = c.cnt_out;
    for (int i = 0; i < 200 && bits < 8; i++) {
        cia_clock(&c);
        if (c.cnt_out && !prev_cnt) {  // receivers sample on the rising edge
            got = (uint8_t)((got << 1) | (c.sp_out ? 1 : 0));
            bits++;
        }
        prev_cnt = c.cnt_out;
    }
    CHECK_EQ(bits, 8);
    CHECK_EQ(got, 0xA5);
    cycles(&c, 4);
    CHECK_EQ(cia_peek(&c, CIA_ICR) & CIA_INT_SP, CIA_INT_SP);
    CHECK(c.cnt_out);  // CNT idles high
}

// Timer B counting CNT counts the CIA's own pulses: CNT reads its pin.
static void test_serial_own_cnt(void) {
    cia_t c;
    cia_init(&c, CIA_MODEL_6526);
    cia_write(&c, CIA_TALO, 0x03);
    cia_write(&c, CIA_TAHI, 0x00);
    cia_write(&c, CIA_TBLO, 0xFF);
    cia_write(&c, CIA_TBHI, 0x00);
    cia_clock(&c);
    cia_write(&c, CIA_CRB, 0x21);  // count CNT, start
    cia_clock(&c);
    cia_write(&c, CIA_CRA, 0x51);
    cia_clock(&c);
    cia_write(&c, CIA_SDR, 0x5A);
    for (int i = 0; i < 100; i++) {
        c.cnt_in = c.cnt_out;
        cia_clock(&c);
    }
    CHECK_EQ(cia_peek(&c, CIA_TBLO), 0xFF - 8);  // eight bits
}

static void test_serial_in(void) {
    cia_t c;
    cia_init(&c, CIA_MODEL_6526);
    const uint8_t byte = 0x3C;
    for (int b = 7; b >= 0; b--) {
        c.sp_in = (byte >> b) & 1;
        c.cnt_in = false;
        cia_clock(&c);
        c.cnt_in = true;  // shifted in on the rising edge
        cia_clock(&c);
    }
    CHECK_EQ(cia_peek(&c, CIA_SDR), byte);
    CHECK_EQ(cia_peek(&c, CIA_ICR) & CIA_INT_SP, CIA_INT_SP);
}

// Serial output, clock by clock after timer A's underflows.
typedef struct {
    int underflows;    // since the start
    int last;          // clock of the last one
    int now;
    int interrupt;     // clock that set the interrupt, and the underflow before
    int interrupt_at;
    bool cnt;
    uint8_t bits[8];   // bytes seen at rising CNT
    int nbits;
} serial_t;

static void serial_clock(cia_t *c, serial_t *s) {
    const bool sp_before = c->icr & CIA_INT_SP;
    c->cnt_in = c->cnt_out;  // the line is the CIA's own
    c->sp_in = !(c->ta.cr & 0x40) || c->sp_out;
    cia_clock(c);
    s->now++;
    if (c->ta.underflow) {
        s->underflows++;
        s->last = s->now;
    }
    if (!sp_before && (c->icr & CIA_INT_SP)) {
        s->interrupt = s->now;
        s->interrupt_at = s->underflows;
    }
    if (c->cnt_out && !s->cnt) {
        s->bits[s->nbits / 8] = (uint8_t)((s->bits[s->nbits / 8] << 1) | (c->sp_out ? 1 : 0));
        s->nbits++;
    }
    s->cnt = c->cnt_out;
}

static void serial_start(cia_t *c, serial_t *s, uint8_t latch) {
    memset(s, 0, sizeof(*s));
    s->cnt = true;
    cia_init(c, CIA_MODEL_6526);
    cia_write(c, CIA_TALO, latch);
    cia_write(c, CIA_TAHI, 0x00);
    cia_clock(c);
    cia_write(c, CIA_CRA, 0x51);
    serial_clock(c, s);
}

static void test_serial_timing(void) {
    cia_t c;
    serial_t s;
    // CNT changes three clocks after an underflow, and the interrupt comes
    // four after the fifteenth, before the last rise of CNT.
    serial_start(&c, &s, 9);
    cia_write(&c, CIA_SDR, 0xA5);
    int falls = 0;
    while (s.now < 400) {
        const bool cnt = c.cnt_out;
        serial_clock(&c, &s);
        if (c.cnt_out != cnt) {
            CHECK_EQ(s.now - s.last, 3);
            falls += cnt;
        }
        if (s.interrupt == s.now) {
            CHECK_EQ(s.now - s.last, 4);
            CHECK_EQ(s.interrupt_at, 15);
            CHECK_EQ(falls, 8);
            CHECK_EQ(s.nbits, 7);
        }
    }
    CHECK(s.interrupt);
    CHECK_EQ(falls, 8);  // and no more after the byte
    CHECK_EQ(s.nbits, 8);
    CHECK_EQ(s.bits[0], 0xA5);
    CHECK(c.cnt_out);

    // The first underflow that counts is that of the clock after the write's.
    for (int wait = 0; wait < 2; wait++) {
        serial_start(&c, &s, 9);
        while (!c.ta.underflow) {
            serial_clock(&c, &s);
        }
        for (int i = 0; i < 8 + wait; i++) {
            serial_clock(&c, &s);
        }
        CHECK_EQ(s.now - s.last, 8 + wait);
        cia_write(&c, CIA_SDR, 0x00);  // in the clock before the underflow's, or in it
        while (c.cnt_out) {
            serial_clock(&c, &s);
        }
        CHECK_EQ(s.underflows, 2 + wait);
    }

    // Latch 0 gives an underflow in every cycle, which is no clock.
    serial_start(&c, &s, 0);
    cia_write(&c, CIA_SDR, 0xA5);
    while (s.now < 100) {
        serial_clock(&c, &s);
    }
    CHECK_EQ(s.nbits, 0);
    CHECK_EQ(s.interrupt, 0);
}

static void test_serial_second_byte(void) {
    cia_t c;
    // A byte written at any time while the first is shifted follows without
    // a gap: CNT goes on at the same pace. Up to the fifteenth underflow.
    for (int at = 5; at < 150; at++) {
        serial_t s;
        serial_start(&c, &s, 9);
        cia_write(&c, CIA_SDR, 0xC3);
        int rises = 0, last = 0;
        while (s.now < 500) {
            if (s.now == at) {
                cia_write(&c, CIA_SDR, 0x5A);
            }
            const bool cnt = c.cnt_out;
            serial_clock(&c, &s);
            if (c.cnt_out && !cnt) {
                CHECK(!last || s.now - last == 20);
                last = s.now;
                rises++;
            }
        }
        CHECK_EQ(rises, 16);
        CHECK_EQ(s.bits[0], 0xC3);
        CHECK_EQ(s.bits[1], 0x5A);
    }
}

// Switching CRA bit 6.
static void test_serial_direction(void) {
    cia_t c;
    serial_t s;
    // Between bytes: no interrupt.
    serial_start(&c, &s, 9);
    cia_write(&c, CIA_CRA, 0x01);
    serial_clock(&c, &s);
    cia_write(&c, CIA_CRA, 0x41);
    serial_clock(&c, &s);
    CHECK_EQ(cia_peek(&c, CIA_ICR) & CIA_INT_SP, 0);
    // In a byte: the interrupt, and with CNT low its rise counts as a bit of
    // an input, so the switch back sets the interrupt again.
    for (int low = 0; low < 2; low++) {
        serial_start(&c, &s, 9);
        cia_write(&c, CIA_SDR, 0x00);
        while (s.underflows < 4 - low || s.now - s.last < 6) {
            serial_clock(&c, &s);
        }
        CHECK_EQ(c.cnt_out, !low);
        CHECK_EQ(cia_read(&c, CIA_ICR) & CIA_INT_SP, 0);
        cia_write(&c, CIA_CRA, 0x01);
        CHECK(c.cnt_out);  // released at once
        serial_clock(&c, &s);
        CHECK_EQ(cia_read(&c, CIA_ICR) & CIA_INT_SP, CIA_INT_SP);
        for (int i = 0; i < 50; i++) {
            serial_clock(&c, &s);
        }
        CHECK_EQ(cia_read(&c, CIA_ICR) & CIA_INT_SP, 0);
        cia_write(&c, CIA_CRA, 0x41);
        serial_clock(&c, &s);
        CHECK_EQ(cia_read(&c, CIA_ICR) & CIA_INT_SP, low ? CIA_INT_SP : 0);
        // The byte that was cut short does not go on.
        s.nbits = 0;
        for (int i = 0; i < 300; i++) {
            serial_clock(&c, &s);
        }
        CHECK_EQ(s.nbits, 0);
        cia_write(&c, CIA_SDR, 0x3C);
        for (int i = 0; i < 300; i++) {
            serial_clock(&c, &s);
        }
        CHECK_EQ(s.nbits, 8);
        CHECK_EQ(s.bits[0], 0x3C);
    }
}

static void test_timer_basics(void) {
    cia_t c;
    cia_init(&c, CIA_MODEL_6526);
    cia_write(&c, CIA_TALO, 0x03);
    cia_write(&c, CIA_TAHI, 0x00);  // stopped: loads the counter
    cia_clock(&c);
    CHECK_EQ(cia_peek(&c, CIA_TALO), 0x03);
    cia_write(&c, CIA_ICR, 0x81);
    cia_write(&c, CIA_CRA, 0x01);
    // Continuous mode with latch 3 underflows every 4 cycles.
    int underflows = 0;
    for (int i = 0; i < 40; i++) {
        cia_clock(&c);
        underflows += c.ta.underflow;
    }
    CHECK_EQ(underflows, 9);  // the first after the 2-cycle start delay
    CHECK(cia_irq(&c));
    CHECK_EQ(cia_read(&c, CIA_ICR), 0x81);
    CHECK_EQ(cia_peek(&c, CIA_ICR), 0x00);
}

// Starts a timer in one-shot mode with the given latch. Returns how many
// clocks from here set its flag.
static int clocks_to_flag(cia_t *c, unsigned reg, uint8_t latch) {
    cia_write(c, reg, latch);
    cia_write(c, reg + 1, 0);
    cia_clock(c);
    cia_write(c, reg == CIA_TALO ? CIA_CRA : CIA_CRB, 0x19);
    cia_t d = *c;
    int n = 0;
    while (!d.icr && n < 1000) {
        cia_clock(&d);
        n++;
    }
    return n;
}

// The Makefile builds this file twice: as the firmware is by default, which
// must be without the timer B bug, and with it. WANT_TIMER_B_BUG is what the
// model has to do, so that a wrong default fails too.
#ifndef WANT_TIMER_B_BUG
#define WANT_TIMER_B_BUG 0
#endif

// Reads of ICR around the cycle in which a timer's flag is set.
static void test_icr_read(void) {
    for (int model = 0; model < 2; model++) {
        const bool old = model == 0;
        for (int b = 0; b < 2; b++) {
            const uint8_t bit = b ? CIA_INT_TB : CIA_INT_TA;
            for (int masked = 0; masked < 2; masked++) {
                for (int at = -2; at <= 2; at++) {
                    // One read in cycle n + at; the flag is set by the clock
                    // of cycle n - 1, so the read in cycle n is the first
                    // that sees it.
                    cia_t c;
                    cia_init(&c, old ? CIA_MODEL_6526 : CIA_MODEL_8521);
                    if (!masked) {
                        cia_write(&c, CIA_ICR, 0x80 | bit);
                    }
                    const int n = clocks_to_flag(&c, b ? CIA_TBLO : CIA_TALO, 20);
                    for (int i = 0; i < n + at; i++) {
                        cia_clock(&c);
                    }
                    const uint8_t v = cia_read(&c, CIA_ICR);
                    bool irq = false;
                    for (int i = 0; i < 6; i++) {
                        cia_clock(&c);
                        irq |= cia_irq(&c);
                    }
                    const uint8_t later = cia_peek(&c, CIA_ICR);
                    const uint8_t ir = masked ? 0 : 0x80;
                    if (at < 0) {
                        // With the timer B bug the 6526 loses timer B's flag,
                        // but not its interrupt, to a read in the cycle that
                        // sets it.
                        const bool lost = WANT_TIMER_B_BUG && old && b && at == -1;
                        CHECK_EQ(v, 0);
                        CHECK_EQ(later, (lost ? 0 : bit) | ir);
                        CHECK_EQ(irq, !masked);
                    } else {
                        // Bit 7 one cycle after the source, or with it.
                        CHECK_EQ(v, bit | (old && at == 0 ? 0 : ir));
                        CHECK_EQ(later, 0);
                        CHECK_EQ(irq, !masked && !(old && at == 0));
                    }
                }
            }
        }
    }
}

// Timer B counts an underflow of timer A if it is started and set to do so
// in the cycle of the underflow; a write to CRB in the next one is too late.
static void test_cascade_write(void) {
    static const uint8_t count = 0x41, modes[][2] = {
        // CRB before the write and after it
        {0x40, 0x41}, {0x41, 0x40}, {0x21, 0x41}, {0x41, 0x21},
    };
    for (unsigned m = 0; m < sizeof(modes) / sizeof(modes[0]); m++) {
        for (int at = -2; at <= 3; at++) {
            cia_t c;
            cia_init(&c, CIA_MODEL_6526);
            cia_write(&c, CIA_TBLO, 9);
            cia_write(&c, CIA_TBHI, 0);
            cia_clock(&c);
            cia_write(&c, CIA_CRB, modes[m][0]);
            const int n = clocks_to_flag(&c, CIA_TALO, 20);
            // Clock n is the underflow's, so the write before it is in its
            // cycle.
            for (int i = 1; i < n + 8; i++) {
                if (i == n + at) {
                    cia_write(&c, CIA_CRB, modes[m][1]);
                }
                cia_clock(&c);
            }
            const bool counts = modes[m][at <= 0 ? 1 : 0] == count;
            CHECK_EQ(cia_peek(&c, CIA_TBLO), counts ? 8 : 9);
        }
    }
}

int main(void) {
    test_reset();
    test_ports();
    test_pc();
    test_flag();
    test_tod();
    test_tod_divider();
    test_tod_digits();
    test_alarm();
    test_alarm_written();
    test_serial_out();
    test_serial_timing();
    test_serial_second_byte();
    test_serial_direction();
    test_serial_own_cnt();
    test_serial_in();
    test_timer_basics();
    test_icr_read();
    test_cascade_write();
    printf("unit, timer B bug %s: %d of %d checks passed\n", WANT_TIMER_B_BUG ? "on" : "off", checks - failures,
           checks);
    return failures ? 1 : 0;
}
