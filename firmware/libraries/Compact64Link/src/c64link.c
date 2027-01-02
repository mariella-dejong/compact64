// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's link (#229), see c64link.h.
//
// I2C0's target engine (DesignWare) does the bits; core 0 only moves bytes.
// It holds SCL low (clock stretching) on a read request until the CPU has
// put a byte into the transmit FIFO, and, with RX_FIFO_FULL_HLD_CTRL, when
// its 16-byte receive FIFO is full. So a late core 0 makes a transaction
// slower but never loses a byte.
//
// link_service() and what it calls, and link_settings(), do not run from
// flash, so that core 0 does not wait on it. The start and the calls that
// are not on that path (link_set_build(), link_set_target(), link_set_status(), link_set_event(),
// link_stats(), link_clear()) do.

#include "c64link.h"

#include <string.h>

#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "hardware/irq.h"
#include "hardware/structs/i2c.h"
#include "hardware/sync.h"
#include "pico.h"

#pragma GCC optimize("O3")

// The service in SCRATCH_Y, with the CIA controllers' port pin watcher that
// calls it, and its state; the work for each byte in RAM.
#define HOT __attribute__((noinline, section(".scratch_y.c64link")))
#define WARM __attribute__((noinline)) __not_in_flash("c64link")
#define DATA __scratch_y("c64link_data")

#define REGS 0x20u
// Registers 0x00 to 0x1F that exist, and those the supervisor may write
// (SETTINGS too, where the unit has any: link_config_t.settings).
#define KNOWN                                                                                       \
    ((1u << LINK_REG_ID) | (1u << LINK_REG_UNIT) | (1u << LINK_REG_VERSION) | (1u << LINK_REG_MINOR) | \
     (1u << LINK_REG_PROTOCOL) | (1u << LINK_REG_CAPS) | (1u << LINK_REG_STATUS) |                    \
     (1u << LINK_REG_ERROR) | (1u << LINK_REG_SETTINGS) | (1u << LINK_REG_EVENTS) |                  \
     (0xFu << LINK_REG_SOURCES) | (1u << LINK_REG_SCRATCH) | (0xFu << LINK_REG_CYCLES) |               \
     (0xFu << LINK_REG_OPTIONS) | (0xFu << LINK_REG_SINK_OK) | (1u << LINK_REG_TARGET) | \
     (3u << LINK_REG_MHZ) | (1u << LINK_REG_SINK))
#define WRITABLE ((1u << LINK_REG_EVENTS) | (1u << LINK_REG_SCRATCH))

volatile bool DATA link_busy;

static uint8_t regs[REGS];
static link_config_t cfg;
static link_stats_t DATA st;
static uint8_t DATA ptr;          // the register of the next byte
static bool DATA in_block;        // this write goes to a block register
static bool DATA first;           // a register number came since the last STOP
static bool settings_new;
static uint8_t blk_reg, blk_sum;
static uint16_t blk_len, sink_ok, sink_bad;
static uint32_t phi2_seen, rd_idx;
static uint8_t rd_reg;       // the register of the transaction, for block reads
static uint8_t blk[LINK_BLOCK_MAX];

static inline bool is_block(uint32_t r) {
    return r == LINK_REG_SINK || (cfg.bulk && r >= LINK_REG_BULK_FIRST && r <= LINK_REG_BULK_LAST);
}

// A byte the target cannot take. It has been ACKed already: the engine
// cannot NACK a byte once a transaction runs (SLV_DATA_NACK_ONLY may only
// change while the target is idle), so the byte is dropped and ERROR says
// so.
static inline void reject(uint8_t err) {
    regs[LINK_REG_ERROR] = err;
    st.rejected++;
}

static uint8_t WARM reg_read(uint32_t r) {
    if (is_block(rd_reg)) {  // reads of a block register: its handler, byte by byte
        return cfg.bulk_read && rd_reg >= LINK_REG_BULK_FIRST ? cfg.bulk_read(rd_reg, rd_idx++) : 0xFF;
    }
    if (r >= REGS) {
        return 0xFF;
    }
    switch (r) {
    case LINK_REG_STATUS: {
        const uint32_t now = cfg.cycles ? cfg.cycles() : 0;
        const uint8_t v = regs[r] | (now != phi2_seen ? LINK_STATUS_PHI2 : 0);
        phi2_seen = now;
        return v;
    }
    case LINK_REG_ERROR: {
        const uint8_t v = regs[r];
        regs[r] = 0;
        return v;
    }
    case LINK_REG_CYCLES: {
        const uint32_t c = cfg.cycles ? cfg.cycles() : 0;
        regs[r] = (uint8_t)c;
        regs[r + 1] = (uint8_t)(c >> 8);
        regs[r + 2] = (uint8_t)(c >> 16);
        regs[r + 3] = (uint8_t)(c >> 24);
        return regs[r];
    }
    case LINK_REG_SINK_OK:
        return (uint8_t)sink_ok;
    case LINK_REG_SINK_OK + 1:
        return (uint8_t)(sink_ok >> 8);
    case LINK_REG_SINK_BAD:
        return (uint8_t)sink_bad;
    case LINK_REG_SINK_BAD + 1:
        return (uint8_t)(sink_bad >> 8);
    default:
        return (KNOWN >> r) & 1u ? regs[r] : 0xFF;
    }
}

// The first data byte of a write: the register number.
static void WARM begin(uint32_t r) {
    ptr = (uint8_t)r;
    rd_reg = (uint8_t)r;
    rd_idx = 0;
    in_block = is_block(r);
    blk_reg = (uint8_t)r;
    blk_len = 0;
    blk_sum = 0;
}

static void WARM data(uint8_t d) {
    if (in_block) {
        if (blk_len < LINK_BLOCK_MAX) {
            blk[blk_len++] = d;
            blk_sum += d;
        } else {
            reject(LINK_ERR_TOO_LONG);
        }
    } else if (ptr == LINK_REG_SETTINGS && cfg.settings) {
        // Only what this unit does: TAKEN must not confirm anything else.
        regs[LINK_REG_STATUS] &= (uint8_t)~LINK_STATUS_TAKEN;
        if (d & ~cfg.settings) {
            reject(LINK_ERR_VALUE);
        } else {
            regs[ptr] = d;
            settings_new = true;
        }
        ptr++;
    } else if (ptr < REGS && (WRITABLE >> ptr) & 1u) {
        if (ptr == LINK_REG_EVENTS) {
            regs[ptr] &= (uint8_t)~d;  // write 1 to clear
        } else {
            regs[ptr] = d;
        }
        ptr++;
    } else {
        reject(ptr < REGS && (KNOWN >> ptr) & 1u ? LINK_ERR_READ_ONLY : LINK_ERR_UNKNOWN);
        ptr++;
    }
}

static inline void sink(const uint8_t *d, size_t len, uint8_t sum) {
    (void)d;
    if (len == LINK_SINK_LEN && sum == 0) {
        sink_ok++;
    } else {
        sink_bad++;
    }
}

// The write that went to a block register is over (STOP, a repeated start
// or a new register number): its handler, at once.
static void WARM end_block(void) {
    if (in_block && blk_len) {
        st.blocks++;
        if (blk_reg == LINK_REG_SINK) {
            sink(blk, blk_len, blk_sum);
        } else if (cfg.bulk) {
            cfg.bulk(blk_reg, blk, blk_len, blk_sum);
        }
    }
    in_block = false;
    blk_len = 0;
}

// One step per call, so that no call keeps core 0 long from the CIA
// controllers' port pins: a byte from the receive FIFO, the answer to a read
// request, or the end of a transaction. The FIFO and clock stretching wait
// for the next call.
void HOT link_service(void) {
    i2c_hw_t *const h = i2c0_hw;
    st.services++;
    const uint32_t raw = h->raw_intr_stat;
    if (raw & I2C_IC_RAW_INTR_STAT_RX_FULL_BITS) {
        // First the bytes in the FIFO (rx_tl 0: at least one): the
        // register number before a read request that follows it.
        const uint32_t d = h->data_cmd;
        st.writes++;
        if (d & I2C_IC_DATA_CMD_FIRST_DATA_BYTE_BITS) {
            end_block();
            begin(d & 0xFFu);
            first = true;
        } else {
            data((uint8_t)d);
        }
    } else if (raw & I2C_IC_RAW_INTR_STAT_TX_ABRT_BITS) {
        // Before a read request: after a master gave up a read, the engine
        // flushes the old byte when the next request comes and sets both.
        // It drops what is written to its FIFO until the abort is cleared.
        (void)h->clr_tx_abrt;
        st.aborts++;
        regs[LINK_REG_ERROR] = LINK_ERR_ABORT;
    } else if (raw & I2C_IC_RAW_INTR_STAT_RD_REQ_BITS) {
        end_block();  // a write before a repeated start
        h->data_cmd = reg_read(ptr);
        if (!is_block(rd_reg)) {
            ptr++;
        }
        (void)h->clr_rd_req;
        st.reads++;
    } else if (raw & I2C_IC_RAW_INTR_STAT_STOP_DET_BITS) {
        (void)h->clr_stop_det;
        // A STOP from before a register number taken since the last one
        // belongs to the transaction before: this one goes on if the engine
        // is still in it.
        if (!first || !(h->status & I2C_IC_STATUS_SLV_ACTIVITY_BITS)) {
            first = false;
            st.stops++;
            end_block();
            link_busy = false;
            return;
        }
        first = false;
    }
    // Most calls come in the middle of a byte, with nothing to do: one read.
    link_busy = true;
}

void link_start(const link_config_t *c) {
    cfg = *c;
    memset(regs, 0, sizeof(regs));
    regs[LINK_REG_ID] = LINK_ID;
    regs[LINK_REG_UNIT] = cfg.unit;
    regs[LINK_REG_VERSION] = cfg.version;
    regs[LINK_REG_MINOR] = cfg.minor;
    regs[LINK_REG_PROTOCOL] = LINK_PROTOCOL;
    regs[LINK_REG_CAPS] = cfg.caps;
    i2c_init(i2c0, 400000);
    i2c_set_slave_mode(i2c0, true, cfg.addr);
    i2c0_hw->enable = 0;
    // Hold SCL when the receive FIFO is full, instead of losing bytes.
    hw_set_bits(&i2c0_hw->con, I2C_IC_CON_RX_FIFO_FULL_HLD_CTRL_BITS);
    i2c0_hw->rx_tl = 0;  // RX_FULL from the first byte
    i2c0_hw->enable = 1;
    gpio_set_function(LINK_GPIO_SDA, GPIO_FUNC_I2C);
    gpio_set_function(LINK_GPIO_SCL, GPIO_FUNC_I2C);
    gpio_pull_up(LINK_GPIO_SDA);
    gpio_pull_up(LINK_GPIO_SCL);
    if (cfg.irq) {
        i2c0_hw->intr_mask = I2C_IC_INTR_MASK_M_RX_FULL_BITS | I2C_IC_INTR_MASK_M_RD_REQ_BITS |
                             I2C_IC_INTR_MASK_M_STOP_DET_BITS | I2C_IC_INTR_MASK_M_TX_ABRT_BITS;
        irq_set_exclusive_handler(I2C0_IRQ, link_service);
        irq_set_enabled(I2C0_IRQ, true);
    } else {
        i2c0_hw->intr_mask = 0;
    }
}

// From flash, unlike the rest: only a wrong write needs it.
void link_reject(uint8_t err) {
    reject(err);
}

void link_set_build(uint32_t sources, uint32_t options) {
    for (unsigned i = 0; i < 4; i++) {
        regs[LINK_REG_SOURCES + i] = (uint8_t)(sources >> (24 - 8 * i));
        regs[LINK_REG_OPTIONS + i] = (uint8_t)(options >> (24 - 8 * i));
    }
}

void link_set_target(uint8_t target, uint32_t mhz) {
    regs[LINK_REG_TARGET] = target;
    regs[LINK_REG_MHZ] = (uint8_t)(mhz >> 8);
    regs[LINK_REG_MHZ + 1] = (uint8_t)mhz;
}

void link_set_status(uint8_t bits, bool on) {
    const uint32_t irqs = save_and_disable_interrupts();
    if (on) {
        regs[LINK_REG_STATUS] |= bits;
    } else {
        regs[LINK_REG_STATUS] &= (uint8_t)~bits;
    }
    restore_interrupts(irqs);
}

void link_set_event(uint8_t bits) {
    const uint32_t irqs = save_and_disable_interrupts();
    regs[LINK_REG_EVENTS] |= bits;
    restore_interrupts(irqs);
}

bool WARM link_settings(uint8_t *v) {
    if (!settings_new) {
        return false;
    }
    settings_new = false;
    *v = regs[LINK_REG_SETTINGS];
    return true;
}

void link_stats(link_stats_t *out) {
    const uint32_t irqs = save_and_disable_interrupts();
    *out = st;
    restore_interrupts(irqs);
}

void link_clear(void) {
    const uint32_t irqs = save_and_disable_interrupts();
    memset(&st, 0, sizeof(st));
    sink_ok = sink_bad = 0;
    restore_interrupts(irqs);
}
