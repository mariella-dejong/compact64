// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See c64swd.h.

#include "c64swd.h"

// Debug port registers: address, and bank in SELECT where it has one.
#define DP_DPIDR 0x0u      // read
#define DP_ABORT 0x0u      // write
#define DP_CTRL_STAT 0x4u  // bank 0
#define DP_SELECT 0x8u     // write
#define DP_RDBUFF 0xCu     // read

#define ABORT_CLEAR 0x1Eu  // all four sticky error flags
#define CTRL_POWER_UP 0x50000000u   // CDBGPWRUPREQ and CSYSPWRUPREQ
#define CTRL_POWER_ACK 0xA0000000u
#define STAT_STICKY_ERR 0x00000020u

// Access ports (datasheet, figure 10) and their registers (ADIv6, MEM-APv2).
#define AP_CORE0 0x02000u
#define AP_CORE1 0x04000u
#define AP_RP 0x80000u
#define AP_CSW 0xD00u
#define AP_TAR 0xD04u
#define AP_DRW 0xD0Cu
#define AP_IDR 0xDFCu
#define RP_CTRL 0x000u
#define RP_RESCUE_RESTART 0x80000000u

// Debug master, privileged data, secure; 32 bits; the address goes up by
// itself, but only within 1 KB.
#define CSW_WORDS 0xA2000012u
#define TAR_BLOCK 0x400u

// The core's debug registers.
#define DHCSR 0xE000EDF0u
#define DCRSR 0xE000EDF4u
#define DCRDR 0xE000EDF8u
#define MPU_CTRL 0xE000ED94u
#define DHCSR_KEY 0xA05F0000u
#define C_DEBUGEN 0x1u
#define C_HALT 0x2u
#define C_MASKINTS 0x8u
#define S_REGRDY 0x00010000u
#define S_HALT 0x00020000u
#define S_LOCKUP 0x00080000u
#define REG_SP 13u
#define REG_PC 15u
#define REG_XPSR 16u
#define REG_WRITE 0x00010000u
#define XPSR_THUMB 0x01000000u

#define ACK_OK 1u
#define ACK_WAIT 2u
#define ACK_FAULT 4u

#define WAIT_MS 20u      // a target that answers WAIT, or a register that is not ready
#define POWER_MS 100u    // the power-up of the switched domain, by the 32 kHz oscillator
#define RESTART_MS 200u  // a rescue reset, until the access ports answer

const char *c64swd_error_name(c64swd_error_t e) {
    static const char *const names[] = {"ok",           "no answer", "target busy", "bus fault",
                                        "parity error", "timeout",   "not aligned"};
    return (unsigned)e < sizeof(names) / sizeof(names[0]) ? names[e] : "?";
}

static void out(c64swd_t *d, uint32_t bits, unsigned n) { d->pins.write(d->pins.ctx, bits, n); }
static uint32_t in(c64swd_t *d, unsigned n) { return d->pins.read(d->pins.ctx, n); }
static void drive(c64swd_t *d, bool on) { d->pins.drive(d->pins.ctx, on); }
static uint32_t ms(c64swd_t *d) { return d->pins.millis(d->pins.ctx); }

static uint32_t parity(uint32_t v) {
    v ^= v >> 16;
    v ^= v >> 8;
    v ^= v >> 4;
    return (0x6996u >> (v & 15u)) & 1u;
}

void c64swd_init(c64swd_t *d, const c64swd_pins_t *pins) {
    *d = (c64swd_t){.pins = *pins};
}

static void forget(c64swd_t *d) {
    d->select_known = false;
    d->csw_ap = 0;
}

static void line_reset(c64swd_t *d) {
    out(d, 0xFFFFFFFFu, 32);
    out(d, 0xFFFFFFFFu, 28);  // at least 50 in all
    out(d, 0, 4);
}

// One transfer, once. The data phase only comes after an OK (overrun
// detection is off).
static c64swd_error_t once(c64swd_t *d, bool ap, bool rd, uint32_t addr, uint32_t *data) {
    const uint32_t head = (ap ? 1u : 0) | (rd ? 2u : 0) | (addr & 0xCu);
    out(d, 0x81u | head << 1 | parity(head) << 5, 8);  // start 1, stop 0, park 1
    drive(d, false);
    (void)in(d, 1);  // turnaround
    const uint32_t ack = in(d, 3);
    if (ack == ACK_OK && rd) {
        const uint32_t v = in(d, 32), p = in(d, 1);
        (void)in(d, 1);
        drive(d, true);
        out(d, 0, 2);
        if (p != parity(v)) {
            d->parity_errors++;
            return C64SWD_PARITY;
        }
        *data = v;
        return C64SWD_OK;
    }
    if (ack != ACK_OK && ack != ACK_WAIT && ack != ACK_FAULT) {
        // Nobody there, or out of step: past the longest data phase, then a
        // reset of the line. Only a read of DPIDR is allowed after that.
        (void)in(d, 32);
        (void)in(d, 2);
        drive(d, true);
        line_reset(d);
        forget(d);
        return C64SWD_NO_ANSWER;
    }
    (void)in(d, 1);
    drive(d, true);
    if (ack == ACK_OK) {
        out(d, *data, 32);
        out(d, parity(*data), 1);
        out(d, 0, 2);
        return C64SWD_OK;
    }
    out(d, 0, 2);
    return ack == ACK_WAIT ? C64SWD_WAIT : C64SWD_FAULT;
}

static c64swd_error_t transfer(c64swd_t *d, bool ap, bool rd, uint32_t addr, uint32_t *data) {
    const uint32_t t0 = ms(d);
    c64swd_error_t e;
    while ((e = once(d, ap, rd, addr, data)) == C64SWD_WAIT) {
        d->waits++;
        if (ms(d) - t0 >= WAIT_MS) {
            break;
        }
    }
    return e;
}

static c64swd_error_t dp_write(c64swd_t *d, uint32_t reg, uint32_t v) { return transfer(d, false, false, reg, &v); }

// After an error: the sticky flags off, so that the next access works.
static c64swd_error_t clear(c64swd_t *d, c64swd_error_t e) {
    if (e != C64SWD_OK) {
        if (e == C64SWD_FAULT) {
            d->faults++;
        }
        d->csw_ap = 0;
        (void)dp_write(d, DP_ABORT, ABORT_CLEAR | (e == C64SWD_WAIT ? 1u : 0));  // DAPABORT for a stuck access
    }
    return e;
}

static c64swd_error_t choose(c64swd_t *d, uint32_t select) {
    if (d->select_known && d->select == select) {
        return C64SWD_OK;
    }
    const c64swd_error_t e = dp_write(d, DP_SELECT, select);
    d->select = select;
    d->select_known = e == C64SWD_OK;
    return e;
}

static c64swd_error_t ctrl_stat(c64swd_t *d, uint32_t *v) {
    const c64swd_error_t e = choose(d, d->select_known ? d->select & ~0xFu : 0);
    return e ? e : transfer(d, false, true, DP_CTRL_STAT, v);
}

// A write to an access port is done some time after its transfer: this waits
// for it, and finds out whether it worked.
static c64swd_error_t finish(c64swd_t *d) {
    uint32_t v;
    c64swd_error_t e = transfer(d, false, true, DP_RDBUFF, &v);
    if (!e) {
        e = ctrl_stat(d, &v);
    }
    return e ? e : v & STAT_STICKY_ERR ? C64SWD_FAULT : C64SWD_OK;
}

static c64swd_error_t ap_write(c64swd_t *d, uint32_t reg, uint32_t v) {
    const c64swd_error_t e = choose(d, reg & ~0xFu);
    return e ? e : transfer(d, true, false, reg, &v);
}

static c64swd_error_t ap_read(c64swd_t *d, uint32_t reg, uint32_t *v) {
    c64swd_error_t e = choose(d, reg & ~0xFu);
    if (!e) {
        e = transfer(d, true, true, reg, v);  // starts the read; the value is an older one
    }
    return e ? e : transfer(d, false, true, DP_RDBUFF, v);
}

static c64swd_error_t power_up(c64swd_t *d) {
    c64swd_error_t e = dp_write(d, DP_ABORT, ABORT_CLEAR);
    if (!e) {
        e = choose(d, 0);
    }
    if (!e) {
        e = dp_write(d, DP_CTRL_STAT, CTRL_POWER_UP);
    }
    const uint32_t t0 = ms(d);
    uint32_t v = 0;
    while (!e && (v & CTRL_POWER_ACK) != CTRL_POWER_ACK) {
        if (ms(d) - t0 >= POWER_MS) {
            return C64SWD_TIMEOUT;
        }
        e = transfer(d, false, true, DP_CTRL_STAT, &v);
    }
    return e;
}

c64swd_error_t c64swd_connect(c64swd_t *d) {
    // The 128 bits of ADIv6 that wake a dormant port, in the order they are sent.
    static const uint32_t alert[4] = {0x6209F392u, 0x86852D95u, 0xE3DDAFE9u, 0x19BC0EA2u};
    forget(d);
    drive(d, true);
    // A port that is in SWD already takes this for a line reset with
    // rubbish after it, and the line reset at the end brings it back.
    out(d, 0xFFFFFFFFu, 32);
    for (unsigned i = 0; i < 4; i++) {
        out(d, alert[i], 32);
    }
    out(d, 0, 4);
    out(d, 0x1A, 8);
    line_reset(d);
    const c64swd_error_t e = transfer(d, false, true, DP_DPIDR, &d->dpidr);
    return e ? e : power_up(d);
}

void c64swd_release(c64swd_t *d) {
    out(d, 0, 8);
    drive(d, false);
    if (d->pins.release) {
        d->pins.release(d->pins.ctx);
    }
}

static uint32_t core_ap(unsigned core) { return core ? AP_CORE1 : AP_CORE0; }

static c64swd_error_t mem_start(c64swd_t *d, uint32_t ap, uint32_t addr) {
    c64swd_error_t e = C64SWD_OK;
    if (d->csw_ap != ap) {
        e = ap_write(d, ap + AP_CSW, CSW_WORDS);
        d->csw_ap = e ? 0 : ap;
    }
    return e ? e : ap_write(d, ap + AP_TAR, addr);
}

static size_t block(uint32_t addr, size_t n) {
    const size_t room = (TAR_BLOCK - (addr & (TAR_BLOCK - 1u))) / 4u;
    return n < room ? n : room;
}

static c64swd_error_t mem_write(c64swd_t *d, uint32_t ap, uint32_t addr, const uint32_t *words, size_t n) {
    if (addr & 3u) {
        return C64SWD_ALIGN;
    }
    while (n) {
        const size_t m = block(addr, n);
        c64swd_error_t e = mem_start(d, ap, addr);
        for (size_t i = 0; i < m && !e; i++) {
            e = ap_write(d, ap + AP_DRW, words[i]);
        }
        if (!e) {
            e = finish(d);
        }
        if (e) {
            return clear(d, e);
        }
        addr += (uint32_t)m * 4u;
        words += m;
        n -= m;
    }
    return C64SWD_OK;
}

static c64swd_error_t mem_read(c64swd_t *d, uint32_t ap, uint32_t addr, uint32_t *words, size_t n) {
    if (addr & 3u) {
        return C64SWD_ALIGN;
    }
    while (n) {
        const size_t m = block(addr, n);
        uint32_t old;
        c64swd_error_t e = mem_start(d, ap, addr);
        if (!e) {
            e = choose(d, (ap + AP_DRW) & ~0xFu);
        }
        // Each read gives the value of the one before.
        for (size_t i = 0; i < m && !e; i++) {
            e = transfer(d, true, true, AP_DRW, i ? &words[i - 1] : &old);
        }
        if (!e) {
            e = transfer(d, false, true, DP_RDBUFF, &words[m - 1]);
        }
        if (!e) {
            e = finish(d);
        }
        if (e) {
            return clear(d, e);
        }
        addr += (uint32_t)m * 4u;
        words += m;
        n -= m;
    }
    return C64SWD_OK;
}

c64swd_error_t c64swd_write(c64swd_t *d, uint32_t addr, const uint32_t *words, size_t n) {
    return mem_write(d, AP_CORE0, addr, words, n);
}

c64swd_error_t c64swd_read(c64swd_t *d, uint32_t addr, uint32_t *words, size_t n) {
    return mem_read(d, AP_CORE0, addr, words, n);
}

c64swd_error_t c64swd_write32(c64swd_t *d, uint32_t addr, uint32_t value) { return c64swd_write(d, addr, &value, 1); }

c64swd_error_t c64swd_read32(c64swd_t *d, uint32_t addr, uint32_t *value) { return c64swd_read(d, addr, value, 1); }

c64swd_error_t c64swd_rescue(c64swd_t *d) {
    c64swd_error_t e = ap_write(d, AP_RP + RP_CTRL, RP_RESCUE_RESTART);
    if (!e) {
        e = ap_write(d, AP_RP + RP_CTRL, 0);
    }
    if (!e) {
        e = finish(d);
    }
    if (e) {
        return clear(d, e);
    }
    // The access ports answer once the chip has powered up again, read its
    // OTP and started its clock.
    const uint32_t t0 = ms(d);
    for (;;) {
        uint32_t idr = 0;
        d->csw_ap = 0;
        e = power_up(d);
        if (!e) {
            e = clear(d, ap_read(d, AP_CORE0 + AP_IDR, &idr));
        }
        if (!e && idr) {
            return C64SWD_OK;
        }
        if (ms(d) - t0 >= RESTART_MS) {
            return e ? e : C64SWD_TIMEOUT;
        }
        if (e == C64SWD_NO_ANSWER) {
            (void)c64swd_connect(d);
        }
    }
}

static c64swd_error_t wait_dhcsr(c64swd_t *d, uint32_t ap, uint32_t bit) {
    const uint32_t t0 = ms(d);
    for (;;) {
        uint32_t v = 0;
        const c64swd_error_t e = mem_read(d, ap, DHCSR, &v, 1);
        if (e || v & bit) {
            return e;
        }
        if (ms(d) - t0 >= WAIT_MS) {
            return C64SWD_TIMEOUT;
        }
    }
}

static c64swd_error_t dhcsr(c64swd_t *d, uint32_t ap, uint32_t bits) {
    const uint32_t v = DHCSR_KEY | bits;
    return mem_write(d, ap, DHCSR, &v, 1);
}

c64swd_error_t c64swd_halt(c64swd_t *d, unsigned core) {
    const uint32_t ap = core_ap(core);
    const c64swd_error_t e = dhcsr(d, ap, C_DEBUGEN | C_HALT);
    return e ? e : wait_dhcsr(d, ap, S_HALT);
}

static c64swd_error_t reg_write(c64swd_t *d, uint32_t ap, uint32_t reg, uint32_t v) {
    const uint32_t select = REG_WRITE | reg;
    c64swd_error_t e = mem_write(d, ap, DCRDR, &v, 1);
    if (!e) {
        e = mem_write(d, ap, DCRSR, &select, 1);
    }
    return e ? e : wait_dhcsr(d, ap, S_REGRDY);
}

c64swd_error_t c64swd_start(c64swd_t *d, unsigned core, uint32_t entry, uint32_t sp) {
    const uint32_t ap = core_ap(core);
    // The boot ROM leaves its MPU on, which does not let code run in RAM.
    static const uint32_t off = 0;
    c64swd_error_t e = mem_write(d, ap, MPU_CTRL, &off, 1);
    if (!e) {
        e = reg_write(d, ap, REG_XPSR, XPSR_THUMB);
    }
    if (!e) {
        e = reg_write(d, ap, REG_SP, sp);
    }
    if (!e) {
        e = reg_write(d, ap, REG_PC, entry & ~1u);
    }
    if (!e) {
        e = dhcsr(d, ap, C_DEBUGEN | C_HALT | C_MASKINTS);  // may only change while halted
    }
    return e ? e : dhcsr(d, ap, C_DEBUGEN | C_MASKINTS);
}

c64swd_error_t c64swd_stopped(c64swd_t *d, unsigned core, bool *stopped) {
    uint32_t v = 0;
    const c64swd_error_t e = mem_read(d, core_ap(core), DHCSR, &v, 1);
    *stopped = (v & (S_HALT | S_LOCKUP)) != 0;
    return e;
}
