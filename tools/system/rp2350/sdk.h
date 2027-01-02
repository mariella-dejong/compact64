// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Stand-ins for the Pico SDK and Arduino functions that the bus firmware
// calls (#306), on the model in rp2350.h. The Makefile makes the headers that
// the firmware includes (hardware/pio.h, Arduino.h and so on), one line each,
// from this one. Every firmware is one translation unit with its own `chip`.
//
// Written for this simulation, by the names and the behaviour that the SDK
// documents; it contains no Pico SDK code.

#ifndef SYSTEM_SDK_H
#define SYSTEM_SDK_H

#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "firmware.h"
#include "rp2350.h"

#define PICO_RP2350 1
#define PICO_PIO_VERSION 1
#define F_CPU 300000000
#define _Static_assert static_assert
#define _Alignas alignas

typedef unsigned int uint;

static rp::Chip chip;

// ---- Placement and synchronisation ------------------------------------------

#define __not_in_flash(group)
#define __no_inline_not_in_flash_func(f) f
#define __not_in_flash_func(f) f
#define __time_critical_func(f) f
#define __force_inline inline __attribute__((always_inline))
#define __scratch_x(n)
#define __scratch_y(n)
#define __dmb() ((void)0)
#define __dsb() ((void)0)
#define __isb() ((void)0)
#define panic rp::die

static inline uint32_t save_and_disable_interrupts() { return 0; }
static inline void restore_interrupts(uint32_t) {}

typedef uint32_t spin_lock_t;
static spin_lock_t spin_locks[32];
static inline int spin_lock_claim_unused(bool) {
    static int next = 16;
    return next++;
}
static inline spin_lock_t *spin_lock_init(uint n) { return &spin_locks[n]; }
static inline void spin_lock_unsafe_blocking(spin_lock_t *) {}
static inline void spin_unlock_unsafe(spin_lock_t *) {}
static inline uint32_t spin_lock_blocking(spin_lock_t *) { return 0; }
static inline void spin_unlock(spin_lock_t *, uint32_t) {}

// ---- Time: the board's, which stands still while the chip settles -----------

static inline uint32_t time_us_32() { return (uint32_t)chip.time_us; }
static inline uint64_t time_us_64() { return chip.time_us; }
static inline uint32_t millis() { return (uint32_t)(chip.time_us / 1000u); }
static inline void busy_wait_us_32(uint32_t) {}
static inline void tight_loop_contents() { chip.access(); }  // a core that waits for the other one

// The loops of delay_loops() in bus.c, `__asm volatile("..." ...)`, are Arm
// code. They only wait, which has no meaning here.
#define __asm
#define volatile(...) ((void)0)

// ---- Registers --------------------------------------------------------------

typedef rp::SioRegs sio_hw_t;
typedef rp::PioRegs pio_hw_t;
typedef pio_hw_t *PIO;
#define sio_hw (&chip.regs.sio)
#define fifo_rd pop()
#define pio0_hw (&chip.regs.pio[0])
#define pio1_hw (&chip.regs.pio[1])
#define pio2_hw (&chip.regs.pio[2])
#define pio0 pio0_hw
#define pio1 pio1_hw
#define pio2 pio2_hw
#define dma_hw (&chip.regs.dma)
enum { clk_sys };
static inline uint32_t clock_get_hz(int) { return F_CPU; }
static inline void busy_wait_at_least_cycles(uint32_t) {}

#define SIO_FIFO_ST_VLD_BITS 1u
#define SIO_FIFO_ST_RDY_BITS 2u
#define PIO_FDEBUG_RXSTALL_LSB 0
#define PIO_FSTAT_RXFULL_LSB 0
#define PIO_FSTAT_RXEMPTY_LSB 8
#define PIO_FSTAT_TXFULL_LSB 16
#define PIO_FSTAT_TXEMPTY_LSB 24
#define PIO_FLEVEL_RX0_LSB 4
#define PIO_FLEVEL_RX1_LSB 12

// Registers whose effect does not matter here: plain memory.
static struct { uint32_t priority; } busctrl_regs;
#define busctrl_hw (&busctrl_regs)
#define BUSCTRL_BUS_PRIORITY_PROC1_BITS 0x10u
#define BUSCTRL_BUS_PRIORITY_DMA_R_BITS 0x100u
#define BUSCTRL_BUS_PRIORITY_DMA_W_BITS 0x1000u
static struct { uint32_t proc_in_sync_bypass, proc_in_sync_bypass_hi; } syscfg_regs;
#define syscfg_hw (&syscfg_regs)
static struct { uint32_t ispr[2], iser[2]; } nvic_regs;
#define nvic_hw (&nvic_regs)
static struct { struct { uint32_t timing; } m[2]; } qmi_regs = {{{3u}, {3u}}};
#define qmi_hw (&qmi_regs)
#define QMI_M0_TIMING_CLKDIV_BITS 0xFFu
#define QMI_M0_TIMING_CLKDIV_LSB 0
static struct { struct { uint32_t ctrl; } io[48]; uint32_t intr[6]; } io_bank0_regs;
#define io_bank0_hw (&io_bank0_regs)
#define IO_BANK0_GPIO0_CTRL_OEOVER_BITS 0xC000u
#define IO_BANK0_GPIO0_CTRL_OEOVER_LSB 14
#define IO_BANK0_GPIO0_CTRL_OEOVER_VALUE_ENABLE 3u
#define IO_BANK0_GPIO0_CTRL_OUTOVER_BITS 0x3000u
#define IO_BANK0_GPIO0_CTRL_OUTOVER_LSB 12
#define IO_BANK0_GPIO0_CTRL_OUTOVER_VALUE_HIGH 3u
static struct { uint32_t io[48]; } pads_bank0_regs;
#define pads_bank0_hw (&pads_bank0_regs)
#define PADS_BANK0_GPIO0_ISO_BITS 0x100u
#define PADS_BANK0_GPIO0_OD_BITS 0x80u
static struct { uint32_t reset; } resets_regs;
#define resets_hw (&resets_regs)
#define RESETS_RESET_I2C0_BITS 0x10u
static inline void hw_set_bits(uint32_t *r, uint32_t m) { *r |= m; }
static inline void hw_clear_bits(uint32_t *r, uint32_t m) { *r &= ~m; }
static inline void hw_write_masked(uint32_t *r, uint32_t v, uint32_t m) { *r = (*r & ~m) | (v & m); }
static inline uint get_core_num() { return chip.running == 1; }
static inline void __wfe() { rp::die("a core waits for ever in its fault handler"); }
static inline void reset_usb_boot(uint32_t, uint32_t) { rp::die("reset to the USB bootloader"); }
static inline void delay(uint32_t) {}

enum vreg_voltage { VREG_VOLTAGE_1_10 = 11, VREG_VOLTAGE_1_15, VREG_VOLTAGE_1_20, VREG_VOLTAGE_1_25, VREG_VOLTAGE_1_30 };
static vreg_voltage vreg_now = VREG_VOLTAGE_1_10;
static inline vreg_voltage vreg_get_voltage() { return vreg_now; }
static inline void vreg_set_voltage(vreg_voltage v) { vreg_now = v; }

// ---- GPIO -------------------------------------------------------------------

enum gpio_drive_strength { GPIO_DRIVE_STRENGTH_2MA, GPIO_DRIVE_STRENGTH_4MA, GPIO_DRIVE_STRENGTH_8MA, GPIO_DRIVE_STRENGTH_12MA };
enum gpio_slew_rate { GPIO_SLEW_RATE_SLOW, GPIO_SLEW_RATE_FAST };
enum gpio_function_t { GPIO_FUNC_SIO, GPIO_FUNC_PWM, GPIO_FUNC_I2C };
enum gpio_irq_level { GPIO_IRQ_EDGE_FALL = 4 };  // in intr[], which the machine sets
enum { GPIO_OVERRIDE_NORMAL, GPIO_OVERRIDE_INVERT, GPIO_OVERRIDE_LOW, GPIO_OVERRIDE_HIGH };
#define GPIO_OUT true
#define GPIO_IN false

static inline void gpio_set_dir(uint g, bool out) {
    chip.sio_oe = (chip.sio_oe & ~(1ull << g)) | ((uint64_t)out << g);
    chip.version++;
}
static inline void gpio_put(uint g, bool v) {
    chip.sio_out = (chip.sio_out & ~(1ull << g)) | ((uint64_t)v << g);
    chip.version++;
}
static inline bool gpio_get(uint g) { return (chip.pins >> g) & 1u; }
static inline void gpio_set_function(uint g, gpio_function_t f) {
    chip.set_func(g, f == GPIO_FUNC_PWM ? rp::F_PWM : f == GPIO_FUNC_I2C ? rp::F_NULL : rp::F_SIO);
    io_bank0_regs.io[g].ctrl = 0;  // the whole register: the overrides too
    chip.oe_off &= ~(1ull << g);
}
static inline void gpio_set_oeover(uint g, uint v) {
    io_bank0_regs.io[g].ctrl = v << IO_BANK0_GPIO0_CTRL_OEOVER_LSB;
    chip.oe_off = (chip.oe_off & ~(1ull << g)) | ((uint64_t)(v == GPIO_OVERRIDE_LOW) << g);
}
static inline void gpio_init(uint g) {
    gpio_set_dir(g, false);
    gpio_put(g, false);
    gpio_set_function(g, GPIO_FUNC_SIO);
}
static inline void gpio_disable_pulls(uint) {}
static inline void gpio_pull_up(uint) {}
static inline void gpio_set_input_enabled(uint, bool) {}
static inline void gpio_set_drive_strength(uint, gpio_drive_strength) {}
static inline void gpio_set_slew_rate(uint, gpio_slew_rate) {}

// ---- I2C1 as a controller, by whole transfers (fw_u1401.cpp) ---------------------

struct i2c_inst_t;
#define i2c1 ((i2c_inst_t *)nullptr)
#define PICO_ERROR_GENERIC (-1)
#define PICO_ERROR_TIMEOUT (-2)

// ---- I2C0 as a target, byte by byte ---------------------------------------------
// The registers of the DesignWare block that Compact64Link uses, as the
// RP2350 datasheet describes them. The other end is i2c_step(), which the
// machine calls for each step of a transaction. No bits, no arbitration.

#define I2C0_IRQ 36
#define I2C_IC_CON_RX_FIFO_FULL_HLD_CTRL_BITS 0x00000200u
#define I2C_IC_DATA_CMD_FIRST_DATA_BYTE_BITS 0x00000800u
#define I2C_IC_INTR_MASK_M_STOP_DET_BITS 0x00000200u
#define I2C_IC_INTR_MASK_M_TX_ABRT_BITS 0x00000040u
#define I2C_IC_INTR_MASK_M_RD_REQ_BITS 0x00000020u
#define I2C_IC_INTR_MASK_M_RX_FULL_BITS 0x00000004u
#define I2C_IC_RAW_INTR_STAT_STOP_DET_BITS 0x00000200u
#define I2C_IC_RAW_INTR_STAT_TX_ABRT_BITS 0x00000040u
#define I2C_IC_RAW_INTR_STAT_RD_REQ_BITS 0x00000020u
#define I2C_IC_RAW_INTR_STAT_RX_FULL_BITS 0x00000004u
#define I2C_IC_STATUS_SLV_ACTIVITY_BITS 0x00000040u

static struct {
    uint16_t rx[16];
    uint n;
    bool first, active, rd_req, stop, sent;
    uint8_t tx, addr;
    void (*irq)();
    bool irq_on;
} i2c_state;

struct i2c_hw_t {
    uint32_t con, intr_mask, rx_tl, enable;
    struct {
        operator uint32_t() const {
            return (i2c_state.n ? I2C_IC_RAW_INTR_STAT_RX_FULL_BITS : 0) |
                   (i2c_state.rd_req ? I2C_IC_RAW_INTR_STAT_RD_REQ_BITS : 0) |
                   (i2c_state.stop ? I2C_IC_RAW_INTR_STAT_STOP_DET_BITS : 0);
        }
    } raw_intr_stat;
    struct {
        operator uint32_t() const {
            if (!i2c_state.n) {
                rp::die("a read of the empty I2C receive FIFO");
            }
            const uint32_t v = i2c_state.rx[0];
            i2c_state.n--;
            memmove(i2c_state.rx, i2c_state.rx + 1, sizeof(i2c_state.rx) - sizeof(i2c_state.rx[0]));
            return v;
        }
        void operator=(uint32_t v) {
            i2c_state.tx = (uint8_t)v;
            i2c_state.sent = true;
        }
    } data_cmd;
    struct {
        operator uint32_t() const { return i2c_state.active ? I2C_IC_STATUS_SLV_ACTIVITY_BITS : 0; }
    } status;
    // The sources clear a flag with `(void)hw->clr_x`, a read; see RxFifoRef.
    int clear_rd_req() { return i2c_state.rd_req = false; }
    int clear_stop_det() { return i2c_state.stop = false; }
    int clear_tx_abrt() { return 0; }  // never set here
};
#define clr_rd_req clear_rd_req()
#define clr_stop_det clear_stop_det()
#define clr_tx_abrt clear_tx_abrt()
static i2c_hw_t i2c0_regs;
#define i2c0_hw (&i2c0_regs)
#define i2c0 (&i2c0_regs)
static inline uint i2c_init(i2c_hw_t *, uint baud) { return baud; }
static inline void i2c_set_slave_mode(i2c_hw_t *, bool, uint8_t addr) {
    i2c_state.addr = addr;
    i2c0_regs.enable = 1;
}
static inline void irq_set_exclusive_handler(uint n, void (*f)()) {
    if (n != I2C0_IRQ) {
        rp::die("interrupt %u is not modelled", n);
    }
    i2c_state.irq = f;
}
static inline void irq_set_enabled(uint, bool on) { i2c_state.irq_on = on; }

[[maybe_unused]] static bool i2c_step(I2c step, uint8_t *b) {
    auto &s = i2c_state;
    if (!chip.on || !i2c0_regs.enable) {
        return false;
    }
    bool ok = true;
    switch (step) {
    case I2c::WRITE_TO:
        ok = *b == s.addr;
        s.active = s.first = ok;
        break;
    case I2c::WRITE:
        ok = s.n < 16;
        if (ok) {
            s.rx[s.n++] = (uint16_t)(*b | (s.first ? I2C_IC_DATA_CMD_FIRST_DATA_BYTE_BITS : 0));
            s.first = false;
        }
        break;
    case I2c::READ_FROM:
        ok = *b == s.addr;
        s.active = ok;
        break;
    case I2c::READ:
        s.sent = false;
        s.rd_req = true;
        break;
    case I2c::GET:
        ok = s.sent;
        *b = s.tx;
        break;
    case I2c::STOP:
        s.stop = s.stop || s.active;
        s.active = false;
        break;
    }
    // The interrupt, on core 0; or the polling core looks again.
    rp::Chip *const before = rp::cur;
    rp::cur = &chip;
    while (s.irq_on && ((uint32_t)i2c0_regs.raw_intr_stat & i2c0_regs.intr_mask)) {
        s.irq();
    }
    rp::cur = before;
    chip.version++;
    chip.wake_cores();
    return ok;
}

// ---- PWM: only counting falling edges on an input ---------------------------

typedef struct { int mode; } pwm_config;
enum { PWM_DIV_FREE_RUNNING, PWM_DIV_B_HIGH, PWM_DIV_B_RISING, PWM_DIV_B_FALLING };
static inline uint pwm_gpio_to_slice_num(uint g) {
    chip.pwm_pin = (int)g;
    return g < 32 ? (g >> 1) & 7u : 8u + ((g >> 1) & 3u);
}
static inline pwm_config pwm_get_default_config() { return {0}; }
static inline void pwm_config_set_clkdiv_mode(pwm_config *c, int m) { c->mode = m; }
static inline void pwm_config_set_clkdiv_int(pwm_config *, uint) {}
static inline void pwm_config_set_wrap(pwm_config *, uint16_t) {}
static inline void pwm_init(uint, pwm_config *c, bool) {
    if (c->mode != PWM_DIV_B_FALLING) {
        rp::die("PWM mode %d is not modelled", c->mode);
    }
}
static inline uint16_t pwm_get_counter(uint) { return (uint16_t)chip.cas_edges; }

// ---- PIO --------------------------------------------------------------------

typedef struct pio_program {
    const uint16_t *instructions;
    uint8_t length;
    int8_t origin;
    uint8_t pio_version;
    uint8_t used_gpio_ranges;
} pio_program_t;
typedef rp::SmConfig pio_sm_config;
enum pio_fifo_join {
    PIO_FIFO_JOIN_NONE = rp::JOIN_NONE,
    PIO_FIFO_JOIN_TX = rp::JOIN_TX,
    PIO_FIFO_JOIN_RX = rp::JOIN_RX,
    PIO_FIFO_JOIN_TXGET = rp::JOIN_TXGET,
};
enum pio_src_dest { pio_pins = 0, pio_x = 1, pio_y = 2, pio_null = 3, pio_pindirs = 4, pio_isr = 6, pio_osr = 7 };
enum pio_mov_status_type { STATUS_TX_LESSTHAN, STATUS_RX_LESSTHAN, STATUS_IRQ_SET };

static inline uint pio_index(PIO p) { return (uint)(p - &chip.regs.pio[0]); }
static inline rp::Pio &pio_of(PIO p) { return chip.pio[pio_index(p)]; }

static inline pio_sm_config pio_get_default_sm_config() {
    pio_sm_config c;
    memset(&c, 0, sizeof(c));
    c.wrap = 31;
    c.in_right = c.out_right = true;
    c.push_thresh = c.pull_thresh = 32;
    c.in_count = 32;
    c.set_count = 5;
    return c;
}
static inline void sm_config_set_wrap(pio_sm_config *c, uint t, uint w) {
    c->wrap_target = (uint8_t)t;
    c->wrap = (uint8_t)w;
}
static inline void sm_config_set_fifo_join(pio_sm_config *c, pio_fifo_join j) { c->join = (uint8_t)j; }
static inline void sm_config_set_in_pins(pio_sm_config *c, uint b) { c->in_base = (uint8_t)b; }
static inline void sm_config_set_in_pin_base(pio_sm_config *c, uint b) { c->in_base = (uint8_t)b; }
static inline void sm_config_set_in_pin_count(pio_sm_config *c, uint n) { c->in_count = (uint8_t)n; }
static inline void sm_config_set_in_shift(pio_sm_config *c, bool right, bool autopush, uint t) {
    c->in_right = right;
    c->autopush = autopush;
    c->push_thresh = (uint8_t)t;
}
static inline void sm_config_set_out_pins(pio_sm_config *c, uint b, uint n) {
    c->out_base = (uint8_t)b;
    c->out_count = (uint8_t)n;
}
static inline void sm_config_set_set_pins(pio_sm_config *c, uint b, uint n) {
    c->set_base = (uint8_t)b;
    c->set_count = (uint8_t)n;
}
static inline void sm_config_set_out_shift(pio_sm_config *c, bool right, bool autopull, uint t) {
    c->out_right = right;
    c->autopull = autopull;
    c->pull_thresh = (uint8_t)t;
}
static inline void sm_config_set_jmp_pin(pio_sm_config *c, uint p) { c->jmp_pin = (uint8_t)p; }
static inline void sm_config_set_mov_status(pio_sm_config *c, pio_mov_status_type t, uint n) {
    c->status_sel = (uint8_t)t;
    c->status_n = (uint8_t)n;
}
static inline void sm_config_set_out_pin_count(pio_sm_config *c, uint n) { c->out_count = (uint8_t)n; }
// Everything settles here, whatever its clock, but for a divider to 1 MHz.
static inline void sm_config_set_clkdiv_int_frac8(pio_sm_config *c, uint n, uint8_t) { c->slow = n == F_CPU / 1000000u; }

static inline void pio_claim_sm_mask(PIO p, uint mask) {
    if (pio_of(p).claimed & mask) {
        rp::die("PIO%u: a state machine is claimed twice", pio_index(p));
    }
    pio_of(p).claimed |= (uint8_t)mask;
}
static inline int pio_claim_unused_sm(PIO p, bool) {
    for (uint i = 0; i < 4; i++) {
        if (!(pio_of(p).claimed & (1u << i))) {
            pio_claim_sm_mask(p, 1u << i);
            return (int)i;
        }
    }
    rp::die("PIO%u: no state machine left", pio_index(p));
}
static inline bool pio_can_add_program(PIO, const pio_program_t *) { return true; }  // else pio_add_program() ends it
static inline void pio_set_gpio_base(PIO p, uint base) {
    if (pio_of(p).used) {
        rp::die("PIO%u: GPIO base set after a program was loaded", pio_index(p));
    }
    pio_of(p).base = (uint8_t)base;
}
// From the top of the instruction memory down, as the SDK does.
static inline uint pio_add_program(PIO p, const pio_program_t *g) {
    rp::Pio &q = pio_of(p);
    if (q.base && (g->used_gpio_ranges & 1u)) {
        rp::die("PIO%u: the program uses GPIO0 to GPIO15 with base 16", pio_index(p));
    }
    const uint32_t bits = g->length >= 32 ? 0xFFFFFFFFu : (1u << g->length) - 1u;
    for (int off = 32 - g->length; off >= 0; off--) {
        if (q.used & (bits << off)) {
            continue;
        }
        q.used |= bits << off;
        for (uint i = 0; i < g->length; i++) {
            const uint16_t ins = g->instructions[i];
            q.mem[off + (int)i] = (ins >> 13) == 0 ? (uint16_t)(ins + off) : ins;
        }
        return (uint)off;
    }
    rp::die("PIO%u: no room for a program of %u instructions", pio_index(p), g->length);
}
static inline void pio_sm_init(PIO p, uint sm, uint pc, const pio_sm_config *c) {
    rp::Sm &s = pio_of(p).sm[sm];
    if (c->jmp_pin && (c->jmp_pin < pio_of(p).base || c->jmp_pin >= pio_of(p).base + 32u)) {
        rp::die("PIO%u sm%u: jmp_pin GPIO%u out of its reach", pio_index(p), sm, c->jmp_pin);
    }
    const uint base = pio_of(p).base;
    s.c = *c;
    // The configuration names GPIOs; the block works from its base.
    s.c.in_base = (uint8_t)((c->in_base - base) & 31u);
    s.c.out_base = (uint8_t)((c->out_base - base) & 31u);
    s.c.set_base = (uint8_t)((c->set_base - base) & 31u);
    s.enabled = false;
    s.pc = (uint8_t)pc;
    s.isr = s.osr = 0;
    s.isr_count = 0;
    s.osr_count = 32;
    s.exec_due = false;
    s.tx.clear();
    s.rx.clear();
    s.tx.depth = c->join == rp::JOIN_TX ? 8 : c->join == rp::JOIN_RX ? 0 : 4;
    s.rx.depth = c->join == rp::JOIN_RX ? 8 : c->join == rp::JOIN_NONE ? 4 : 0;
    s.loop.pc = 0xFF;
}
static inline void pio_set_sm_mask_enabled(PIO p, uint32_t mask, bool on) {
    for (uint i = 0; i < 4; i++) {
        if (mask & (1u << i)) {
            rp::Sm &s = pio_of(p).sm[i];
            s.enabled = on;
            chip.awake &= (uint16_t)~s.bit;
            if (on) {
                chip.sm_sens(pio_of(p), s);
                chip.wake(s);
            }
        }
    }
}
static inline void pio_sm_set_enabled(PIO p, uint sm, bool on) { pio_set_sm_mask_enabled(p, 1u << sm, on); }
static inline void pio_sm_exec(PIO p, uint sm, uint ins) { chip.sm_exec(pio_of(p), pio_of(p).sm[sm], (uint16_t)ins); }
static inline void pio_sm_put_blocking(PIO p, uint sm, uint32_t v) { p->txf[sm] = v; }
static inline void set_masked(uint32_t &w, uint32_t v, uint32_t m) { w = (w & ~m) | (v & m); }
static inline void pio_sm_set_pindirs_with_mask(PIO p, uint, uint32_t v, uint32_t m) {
    set_masked(pio_of(p).oe, v >> pio_of(p).base, m >> pio_of(p).base);
}
static inline void pio_sm_set_pins_with_mask(PIO p, uint, uint32_t v, uint32_t m) {
    set_masked(pio_of(p).out, v >> pio_of(p).base, m >> pio_of(p).base);
}
static inline void pio_sm_set_consecutive_pindirs(PIO p, uint, uint pin, uint n, bool out) {
    const uint32_t m = ((1u << n) - 1u) << (pin - pio_of(p).base);
    set_masked(pio_of(p).oe, out ? m : 0, m);
}
static inline void pio_gpio_init(PIO p, uint g) {
    const uint base = pio_of(p).base;
    if (g < base || g >= base + 32u) {
        rp::die("GPIO%u is out of reach of PIO%u", g, pio_index(p));
    }
    chip.set_func(g, (rp::Func)(rp::F_PIO0 + pio_index(p)));
}
static inline uint pio_get_dreq(PIO p, uint sm, bool is_tx) { return pio_index(p) * 8u + (is_tx ? 0 : 4u) + sm; }

static inline uint pio_encode_jmp(uint a) { return a; }
static inline uint pio_encode_pull(bool if_empty, bool block) {
    return 0x8080u | (if_empty ? 0x40u : 0) | (block ? 0x20u : 0);
}
static inline uint pio_encode_push(bool if_full, bool block) {
    return 0x8000u | (if_full ? 0x40u : 0) | (block ? 0x20u : 0);
}
static inline uint pio_mov_dest(pio_src_dest d) { return d == pio_pindirs ? 3u : (uint)d; }
static inline uint pio_encode_mov(pio_src_dest d, pio_src_dest s) { return 0xA000u | (pio_mov_dest(d) << 5) | (uint)s; }
static inline uint pio_encode_mov_not(pio_src_dest d, pio_src_dest s) { return pio_encode_mov(d, s) | 8u; }
static inline uint pio_encode_set(pio_src_dest d, uint v) { return 0xE000u | ((uint)d << 5) | (v & 31u); }

// ---- DMA --------------------------------------------------------------------

enum dma_channel_transfer_size { DMA_SIZE_8, DMA_SIZE_16, DMA_SIZE_32 };
typedef struct {
    uint8_t size, dreq;
    bool rinc, winc;
    uint32_t ring;
} dma_channel_config;
#define DREQ_FORCE rp::DREQ_NONE

static inline int dma_claim_unused_channel(bool) {
    for (int i = 0; i < 16; i++) {
        if (!chip.dma[i].claimed) {
            chip.dma[i].claimed = true;
            return i;
        }
    }
    rp::die("no DMA channel left");
}
static inline dma_channel_config dma_channel_get_default_config(uint) { return {DMA_SIZE_32, DREQ_FORCE, true, false, 0}; }
static inline void channel_config_set_transfer_data_size(dma_channel_config *c, dma_channel_transfer_size s) { c->size = (uint8_t)s; }
static inline void channel_config_set_read_increment(dma_channel_config *c, bool on) { c->rinc = on; }
static inline void channel_config_set_write_increment(dma_channel_config *c, bool on) { c->winc = on; }
static inline void channel_config_set_dreq(dma_channel_config *c, uint d) { c->dreq = (uint8_t)d; }
static inline void channel_config_set_high_priority(dma_channel_config *, bool) {}
static inline void channel_config_set_ring(dma_channel_config *c, bool write, uint bits) {
    if (!write) {
        rp::die("a DMA ring of read addresses is not modelled");
    }
    c->ring = 1u << bits;
}
static inline uint32_t dma_encode_transfer_count_with_self_trigger(uint32_t n) { return n | 1u << 28; }
static inline uint32_t dma_encode_endless_transfer_count() { return 0xF0000000u; }
static inline void dma_channel_configure(uint ch, const dma_channel_config *c, volatile void *to, const volatile void *from,
                                         uint32_t count, bool start) {
    rp::DmaCh &d = chip.dma[ch];
    d.size = (uint8_t)(1u << c->size);
    d.dreq = c->dreq;
    d.rinc = c->rinc;
    d.winc = c->winc;
    d.endless = (count >> 28) == 0xFu;
    d.again = (count >> 28) == 1u;
    d.ring = c->ring;
    d.reload = d.count = d.again ? count & 0x0FFFFFFFu : count;
    chip.regs.dma.ch[ch].write_addr.raw = (uint32_t)(uintptr_t)to;
    chip.regs.dma.ch[ch].read_addr.raw = (uint32_t)(uintptr_t)from;
    if (start) {
        chip.dma_trigger(ch);
    }
}

// ---- Arduino ----------------------------------------------------------------

struct HostSerial {
    char in[128];
    unsigned rd, wr;
    void begin(unsigned long) {}
    int available() { return (int)(wr - rd); }
    int read() { return rd < wr ? in[rd++] : -1; }
    void type(const char *s) {
        rd = 0;
        wr = (unsigned)snprintf(in, sizeof(in), "%s\n", s);
    }
    int printf(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
        va_list ap;
        va_start(ap, fmt);
        const int n = vfprintf(stdout, fmt, ap);
        va_end(ap);
        return n;
    }
    void print(const char *s) { fputs(s, stdout); }
    void println(const char *s = "") { puts(s); }
    void flush() {}
};
static HostSerial Serial;
static struct {
    uint32_t f_cpu() { return F_CPU; }
} rp2040;

#endif
