// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of the supervisor's link (Compact64Link, c64link.c, #229)
// against stand-ins for the Pico SDK (stubs/): SETTINGS on a CIA controller
// and on U1401, the block registers, and an abort that comes with a read
// request. The test plays the I2C0 target engine: it puts each event into
// the registers and calls link_service() once.

#include <stdio.h>
#include <string.h>

#include "c64link.h"
#include "sim.h"

// ---- Stand-ins for the SDK --------------------------------------------------

struct i2c_inst {
    int unused;
};
static struct i2c_inst i2c0_inst;
i2c_inst_t *const i2c0 = &i2c0_inst;
i2c_hw_t sim_i2c0;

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
void gpio_pull_up(uint gpio) { (void)gpio; }
void irq_set_exclusive_handler(uint num, void (*handler)(void)) {
    (void)num;
    (void)handler;
}
void irq_set_enabled(uint num, bool enabled) {
    (void)num;
    (void)enabled;
}
uint32_t save_and_disable_interrupts(void) { return 0; }
void restore_interrupts(uint32_t status) { (void)status; }

// ---- The supervisor's side --------------------------------------------------

#define UNTOUCHED 0xDEADu

static uint32_t event(uint32_t raw, uint32_t data) {
    sim_i2c0.raw_intr_stat = raw;
    sim_i2c0.data_cmd = data;
    link_service();
    sim_i2c0.raw_intr_stat = 0;
    return sim_i2c0.data_cmd;
}

static void reg_number(uint8_t reg) {
    sim_i2c0.status = I2C_IC_STATUS_SLV_ACTIVITY_BITS;
    event(I2C_IC_RAW_INTR_STAT_RX_FULL_BITS, reg | I2C_IC_DATA_CMD_FIRST_DATA_BYTE_BITS);
}

static void stop(void) {
    sim_i2c0.status = 0;
    event(I2C_IC_RAW_INTR_STAT_STOP_DET_BITS, 0);
}

static void write_reg(uint8_t reg, uint8_t v) {
    reg_number(reg);
    event(I2C_IC_RAW_INTR_STAT_RX_FULL_BITS, v);
    stop();
}

static uint8_t read_reg(uint8_t reg) {
    reg_number(reg);
    const uint8_t v = (uint8_t)event(I2C_IC_RAW_INTR_STAT_RD_REQ_BITS, UNTOUCHED);
    stop();
    return v;
}

// ---- Checks -----------------------------------------------------------------

static int checks, failures;

#define CHECK(cond)                                                  \
    do {                                                             \
        checks++;                                                    \
        if (!(cond)) {                                               \
            failures++;                                              \
            printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                            \
    } while (0)

static size_t block_len;
static uint8_t block_sum;
static uint8_t block_error;  // not 0: the handler does not take the write
static void block(uint8_t reg, const uint8_t *d, size_t len, uint8_t sum) {
    (void)d;
    (void)reg;
    if (block_error) {
        link_reject(block_error);
    }
    block_len = len;
    block_sum = sum;
}

static void start(uint8_t unit, uint8_t settings) {
    memset(&sim_i2c0, 0, sizeof(sim_i2c0));
    link_config_t c = {0};
    c.unit = unit;
    c.settings = settings;
    c.bulk = block;
    link_start(&c);
    link_set_build(0x12345678, 0x9ABCDEF0);
    link_set_target(LINK_TARGET_BOARD, 300);
    link_clear();
    uint8_t v;
    (void)link_settings(&v);
}

static void test_settings_cia(void) {
    start(LINK_UNIT_U1501, LINK_SETTINGS_NTSC);
    uint8_t v = 0xAA;
    CHECK(!link_settings(&v));
    write_reg(LINK_REG_SETTINGS, LINK_SETTINGS_NTSC);
    CHECK(!(read_reg(LINK_REG_STATUS) & LINK_STATUS_TAKEN));  // not before the firmware says so
    CHECK(link_settings(&v) && v == LINK_SETTINGS_NTSC);
    link_set_status(LINK_STATUS_TAKEN, true);
    CHECK(!link_settings(&v));
    CHECK(read_reg(LINK_REG_STATUS) & LINK_STATUS_TAKEN);
    CHECK(read_reg(LINK_REG_ERROR) == 0);

    // A bit this unit does not have, alone and with one it has.
    const uint8_t bad[] = {0x02, 0x03, 0x80, 0xFF};
    for (unsigned i = 0; i < sizeof(bad); i++) {
        link_set_status(LINK_STATUS_TAKEN, true);
        write_reg(LINK_REG_SETTINGS, bad[i]);
        CHECK(!link_settings(&v));
        CHECK(!(read_reg(LINK_REG_STATUS) & LINK_STATUS_TAKEN));
        CHECK(read_reg(LINK_REG_ERROR) == LINK_ERR_VALUE);
        CHECK(read_reg(LINK_REG_SETTINGS) == LINK_SETTINGS_NTSC);  // the one before
    }
    write_reg(LINK_REG_SETTINGS, 0);
    CHECK(link_settings(&v) && v == 0);
    CHECK(read_reg(LINK_REG_ERROR) == 0);
}

static void test_settings_u1401(void) {
    start(LINK_UNIT_U1401, 0);
    uint8_t v;
    for (unsigned d = 0; d < 4; d++) {
        write_reg(LINK_REG_SETTINGS, (uint8_t)d);
        CHECK(!link_settings(&v));
        CHECK(read_reg(LINK_REG_ERROR) == LINK_ERR_READ_ONLY);
        CHECK(read_reg(LINK_REG_SETTINGS) == 0);
        CHECK(!(read_reg(LINK_REG_STATUS) & (LINK_STATUS_TAKEN | LINK_STATUS_PHI2)));
    }
    write_reg(LINK_REG_SCRATCH, 0x5A);
    CHECK(read_reg(LINK_REG_SCRATCH) == 0x5A);
}

// The engine drops what it is given while an abort is not cleared, so the
// answer to a read request must wait for that.
static void test_abort_first(void) {
    start(LINK_UNIT_U1501, LINK_SETTINGS_NTSC);
    reg_number(LINK_REG_ID);
    const uint32_t both = I2C_IC_RAW_INTR_STAT_TX_ABRT_BITS | I2C_IC_RAW_INTR_STAT_RD_REQ_BITS;
    CHECK(event(both, UNTOUCHED) == UNTOUCHED);
    CHECK(link_busy);
    CHECK((uint8_t)event(I2C_IC_RAW_INTR_STAT_RD_REQ_BITS, UNTOUCHED) == LINK_ID);
    stop();
    CHECK(!link_busy);
    link_stats_t s;
    link_stats(&s);
    CHECK(s.aborts == 1 && s.reads == 1);
    CHECK(read_reg(LINK_REG_ERROR) == LINK_ERR_ABORT);
}

// `n` registers from `reg` on in one transaction.
static void read_regs(uint8_t reg, uint8_t *out, unsigned n) {
    reg_number(reg);
    for (unsigned i = 0; i < n; i++) {
        out[i] = (uint8_t)event(I2C_IC_RAW_INTR_STAT_RD_REQ_BITS, UNTOUCHED);
    }
    stop();
}

// The build ID (#358): two words of four registers, read only.
static void test_build_id(void) {
    static const uint8_t want[2][4] = {{0x12, 0x34, 0x56, 0x78}, {0x9A, 0xBC, 0xDE, 0xF0}};
    static const uint8_t reg[2] = {LINK_REG_SOURCES, LINK_REG_OPTIONS};
    start(LINK_UNIT_U1501, LINK_SETTINGS_NTSC);
    for (unsigned w = 0; w < 2; w++) {
        uint8_t r[4];
        read_regs(reg[w], r, 4);
        CHECK(!memcmp(r, want[w], 4));
        for (unsigned i = 0; i < 4; i++) {
            write_reg((uint8_t)(reg[w] + i), 0x55);
            CHECK(read_reg(LINK_REG_ERROR) == LINK_ERR_READ_ONLY);
            CHECK(read_reg((uint8_t)(reg[w] + i)) == want[w][i]);
        }
    }
    // The registers around them are as before.
    CHECK(read_reg(LINK_REG_EVENTS) == 0);
    write_reg(LINK_REG_SCRATCH, 0x5A);
    CHECK(read_reg(LINK_REG_SCRATCH) == 0x5A);
    const uint8_t free_regs[] = {0x0E};
    for (unsigned i = 0; i < sizeof(free_regs); i++) {
        CHECK(read_reg(free_regs[i]) == 0xFF);
        write_reg(free_regs[i], 1);
        CHECK(read_reg(LINK_REG_ERROR) == LINK_ERR_UNKNOWN);
    }
    uint8_t cycles[4];
    read_regs(LINK_REG_CYCLES, cycles, 4);
    CHECK(!cycles[0] && !cycles[1] && !cycles[2] && !cycles[3]);
}

// What it was built for (#386): three registers, read only.
static void test_target(void) {
    static const uint8_t want[3] = {LINK_TARGET_BOARD, 300 >> 8, 300 & 0xFF};
    start(LINK_UNIT_U1501, LINK_SETTINGS_NTSC);
    uint8_t r[3];
    read_regs(LINK_REG_TARGET, r, 3);
    CHECK(!memcmp(r, want, 3));
    for (unsigned i = 0; i < 3; i++) {
        write_reg((uint8_t)(LINK_REG_TARGET + i), 0x55);
        CHECK(read_reg(LINK_REG_ERROR) == LINK_ERR_READ_ONLY);
        CHECK(read_reg((uint8_t)(LINK_REG_TARGET + i)) == want[i]);
    }
}

static void test_blocks(void) {
    start(LINK_UNIT_U1401, 0);
    reg_number(LINK_REG_BULK_FIRST);
    for (unsigned i = 0; i < 300; i++) {
        event(I2C_IC_RAW_INTR_STAT_RX_FULL_BITS, (uint8_t)i);
    }
    CHECK(block_len == 0);
    stop();
    CHECK(block_len == 300);
    CHECK(block_sum == (uint8_t)(299u * 300u / 2 - 256u * 44u));
    CHECK(read_reg(LINK_REG_ERROR) == 0);
    reg_number(LINK_REG_BULK_FIRST);
    for (unsigned i = 0; i <= LINK_BLOCK_MAX; i++) {
        event(I2C_IC_RAW_INTR_STAT_RX_FULL_BITS, 1);
    }
    stop();
    CHECK(block_len == LINK_BLOCK_MAX);
    CHECK(read_reg(LINK_REG_ERROR) == LINK_ERR_TOO_LONG);

    // The handler does not take it: ERROR says so, and it is counted.
    link_stats_t before, after;
    link_stats(&before);
    block_error = LINK_ERR_READ_ONLY;
    write_reg(LINK_REG_BULK_FIRST, 1);
    block_error = 0;
    CHECK(read_reg(LINK_REG_ERROR) == LINK_ERR_READ_ONLY);
    CHECK(read_reg(LINK_REG_ERROR) == 0);
    link_stats(&after);
    CHECK(after.rejected == before.rejected + 1);
}

int main(void) {
    test_settings_cia();
    test_settings_u1401();
    test_abort_first();
    test_build_id();
    test_target();
    test_blocks();
    printf("link target: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
