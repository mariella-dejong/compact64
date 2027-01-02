// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Cycle-exact model of the MOS 6526 CIA, see cia6526.h.
//
// Timers. Each timer has a small delay pipeline, as in the chip, after the
// cycle analysis in Wolfgang Lorenz's C64 test suite (Test_Suite_2_15.txt,
// programs CIA1TB123, CIA1TAB, FLIPOS, LOADTH, CNTO2):
//   - START, with PHI2 as the input, reaches the counter two cycles later
//     (COUNT2, then COUNT3); the counter decrements in a cycle in which
//     COUNT3 is set. A CNT edge or a timer A underflow sets COUNT3 directly.
//   - A force load (CR bit 4) loads the latch into the counter at the end of
//     the cycle after the write (FLOAD, then LOAD1). A write to the latch high
//     byte of a stopped timer loads at the end of the same cycle.
//   - Timer B counts an underflow of timer A one cycle after it (CIA1TAB),
//     if CRB says so in the cycle of the underflow.
//   - At an underflow the counter is reloaded, and the cycle after a load
//     does not count, so a timer with latch N underflows every N + 1 cycles.
//     The reload lasts into that next cycle: a latch written then is still
//     taken (CIA1TA, CIA2TA).
//   - One-shot mode stops the timer at an underflow if the one-shot bit is
//     set in this or the previous cycle.
//
// Serial port, output. Known from the tables that the VICE project's test
// programs cia-sdr-* compare with, which were made on real chips (sources in
// tools/cia/README.md). Timer A's underflows toggle a bit clock; CNT is its
// inverse. If timer A underflows at the end of cycle U:
//   - CNT, and SP when CNT falls, change at the end of U + 3.
//   - The eighth fall of CNT, at the fifteenth underflow, sets the interrupt
//     at the end of U + 4, half a bit before CNT rises for the last time.
//     A byte that waits in SDR then follows without a gap.
//   - After a write to SDR in cycle W, U = W + 1 is the first that counts.
//   - A switch of the direction within a byte sets the interrupt. CNT, which
//     is let go then, may rise, and counts as the first bit of an input.

#include "cia6526.h"

#include <string.h>

// On the RP2350 the bus loop uses some of this (the reset and TOD), so it has
// to run from SRAM; on the host this does nothing.
#if defined(PICO_RP2350) || defined(ARDUINO_ARCH_RP2040)
#include "pico.h"
#pragma GCC optimize("O3")
#define CIA_FN(name) __not_in_flash_func(name)
#else
#define CIA_FN(name) name
#endif

// Control register bits.
#define CR_START 0x01
#define CR_PBON 0x02
#define CR_OUTMODE 0x04
#define CR_ONESHOT 0x08
#define CR_LOAD 0x10
#define CRA_INMODE 0x20
#define CRA_SPMODE 0x40
#define CRA_TODIN 0x80
#define CRB_INMODE 0x60
#define CRB_ALARM 0x80

// Timer pipeline bits (cia6526.h).
#define P_COUNT2 CIA_P_COUNT2
#define P_COUNT3 CIA_P_COUNT3
#define P_FLOAD CIA_P_FLOAD
#define P_LOAD1 CIA_P_LOAD1
#define P_ONESHOT0 CIA_P_ONESHOT0
#define P_RELOAD CIA_P_RELOAD

// Serial output pipeline bits (tx_pipe): what the next clock does.
#define T_TOGGLE 0x01   // the bit clock toggles
#define T_HELD 0x02     // it does not: an underflow right after another
#define T_CNT 0x04      // CNT follows it, SP takes the next bit
#define T_COUNTED 0x08  // a bit was counted: the interrupt after the eighth
#define T_NEXT 0x10     // the byte is done: the next one is loaded

// Four TOD bytes, word aligned: one compare. __builtin_memcpy of a
// constant 4 bytes is a single load (no call into memcpy, which lives in
// flash).
static inline bool tod_equal(const uint8_t *a, const uint8_t *b) {
    uint32_t x, y;
    __builtin_memcpy(&x, a, 4);
    __builtin_memcpy(&y, b, 4);
    return x == y;
}

static void CIA_FN(timer_reset)(cia_timer_t *t) {
    t->counter = 0xFFFF;
    t->latch = 0xFFFF;
    t->cr = 0;
    t->pipe = 0;
    t->underflow = false;
    t->toggle = false;
}

void cia_init(cia_t *cia, cia_model_t model) {
    memset(cia, 0, sizeof(*cia));
    cia->model = model;
    cia_reset(cia);
}

void CIA_FN(cia_reset)(cia_t *cia) {
    const cia_model_t model = cia->model;
    memset(cia, 0, sizeof(*cia));
    cia->model = model;
    timer_reset(&cia->ta);
    timer_reset(&cia->tb);
    cia->pa_pins = 0xFF;
    cia->pb_pins = 0xFF;
    // 1:00:00.0 AM, and it stands still until the tenths are written.
    cia->tod[3] = 0x01;
    cia->tod_stopped = true;
    cia->cnt_in = true;  // CNT and ~FLAG are pulled up
    cia->cnt_prev = true;
    cia->sp_in = true;
    cia->flag_in = true;
    cia->flag_prev = true;
    cia->cnt_out = true;
    cia->sp_out = true;
}

uint8_t CIA_FN(cia_pb_dir)(const cia_t *cia) {
    uint8_t d = cia->ddrb;
    if (cia->ta.cr & CR_PBON) {
        d |= 0x40;
    }
    if (cia->tb.cr & CR_PBON) {
        d |= 0x80;
    }
    return d;
}

uint8_t CIA_FN(cia_peek)(const cia_t *cia, unsigned reg) {
    switch (reg & 0xF) {
    case CIA_PRA:
        return cia->pa_pins;
    case CIA_PRB:
        return cia->pb_pins;
    case CIA_DDRA:
        return cia->ddra;
    case CIA_DDRB:
        return cia->ddrb;
    case CIA_TALO:
        return (uint8_t)cia->ta.counter;
    case CIA_TAHI:
        return (uint8_t)(cia->ta.counter >> 8);
    case CIA_TBLO:
        return (uint8_t)cia->tb.counter;
    case CIA_TBHI:
        return (uint8_t)(cia->tb.counter >> 8);
    case CIA_TOD10:
    case CIA_TODSEC:
    case CIA_TODMIN:
    case CIA_TODHR: {
        const unsigned i = (reg & 0xF) - CIA_TOD10;
        return cia->tod_latched ? cia->tod_latch[i] : cia->tod[i];
    }
    case CIA_SDR:
        return cia->sdr;
    case CIA_ICR:
        return (uint8_t)(cia->icr | (cia->irq_out ? 0x80 : 0));
    case CIA_CRA:
        return cia->ta.cr;
    default:
        return cia->tb.cr;
    }
}

static void CIA_FN(write_cr)(cia_timer_t *t, uint8_t value) {
    if (!(t->cr & CR_START) && (value & CR_START)) {
        t->toggle = true;  // a rising edge of START sets the PB toggle
    }
    if (value & CR_LOAD) {
        t->pipe |= P_FLOAD;
    }
    t->cr = (uint8_t)(value & ~CR_LOAD);
}

// An alarm match sets ICR bit 2.
static void CIA_FN(tod_compare)(cia_t *cia) {
    const bool match = tod_equal(cia->tod, cia->alarm);
    if (match && !cia->tod_match) {
        cia->icr |= CIA_INT_ALARM;
    }
    cia->tod_match = match;
}

static void CIA_FN(write_tod)(cia_t *cia, unsigned i, uint8_t value) {
    // Tenths 4 bits, seconds and minutes 7, hours 5 and PM. (No table: a
    // const table would be read from flash on the RP2350.)
    value &= i == 0 ? 0x0F : i == 3 ? 0x9F : 0x7F;
    if (cia->tb.cr & CRB_ALARM) {
        cia->alarm[i] = value;
    } else {
        if (i == 3) {
            // The 6526 inverts AM/PM when 12 is written to the hours.
            if ((value & 0x1F) == 0x12) {
                value ^= 0x80;
            }
            cia->tod_stopped = true;
        } else if (i == 0 && cia->tod_stopped) {
            // The divider starts again only with a stopped clock.
            cia->tod_stopped = false;
            cia->tod_div = 0;
        }
        cia->tod[i] = value;
    }
    tod_compare(cia);
}

void CIA_FN(cia_write)(cia_t *cia, unsigned reg, uint8_t value) {
    switch (reg & 0xF) {
    case CIA_PRA:
        cia->pra = value;
        break;
    case CIA_PRB:
        cia->prb = value;
        cia->pc_next = true;
        break;
    case CIA_DDRA:
        cia->ddra = value;
        break;
    case CIA_DDRB:
        cia->ddrb = value;
        break;
    case CIA_TALO:
        cia->ta.latch = (uint16_t)((cia->ta.latch & 0xFF00) | value);
        break;
    case CIA_TAHI:
        cia->ta.latch = (uint16_t)((cia->ta.latch & 0x00FF) | (value << 8));
        if (!(cia->ta.cr & CR_START)) {
            cia->ta.pipe |= P_LOAD1;  // a stopped timer loads it
        }
        break;
    case CIA_TBLO:
        cia->tb.latch = (uint16_t)((cia->tb.latch & 0xFF00) | value);
        break;
    case CIA_TBHI:
        cia->tb.latch = (uint16_t)((cia->tb.latch & 0x00FF) | (value << 8));
        if (!(cia->tb.cr & CR_START)) {
            cia->tb.pipe |= P_LOAD1;  // a stopped timer loads it
        }
        break;
    case CIA_TOD10:
    case CIA_TODSEC:
    case CIA_TODMIN:
    case CIA_TODHR:
        write_tod(cia, (reg & 0xF) - CIA_TOD10, value);
        break;
    case CIA_SDR:
        cia->sdr = value;
        cia->sdr_new = cia->ta.cr & CRA_SPMODE;
        break;
    case CIA_ICR:
        if (value & 0x80) {
            cia->imr |= value & 0x1F;
        } else {
            cia->imr &= (uint8_t)~value;
        }
        break;
    case CIA_CRA:
        if ((value ^ cia->ta.cr) & CRA_SPMODE) {
            // Switching the serial port's direction ends a transfer, in or
            // out. One cut short within a byte sets the interrupt. The bit
            // counter is cleared, but not if it counts a bit just then.
            if (cia->sr_busy) {
                cia->icr |= CIA_INT_SP;
            }
            const bool counts = (cia->tx_pipe & T_TOGGLE) && !cia->tx_clk;
            cia->sr_count = counts ? (cia->sr_count + 1) & 7 : 0;
            cia->sr_busy = cia->sr_count != 0;
            cia->sdr_full = false;
            cia->tx_active = false;
            cia->tx_clk = false;
            cia->tx_pipe = 0;
            cia->cnt_out = true;
        }
        write_cr(&cia->ta, value);
        break;
    default:
        write_cr(&cia->tb, value);
        break;
    }
}

// Counts one TOD register: its digits are separate binary counters, a low one
// of four bits and a high one of three, that go back to 0 after 9 and 5 and
// only then carry. Another value, which is no BCD, counts on to its last one
// and to 0, without a carry. Returns the carry.
static bool CIA_FN(tod_count)(uint8_t *v) {
    uint8_t low = *v & 0x0F, high = *v >> 4;
    bool carry = false;
    if (low != 9) {
        low = (low + 1) & 0x0F;
    } else {
        low = 0;
        carry = high == 5;
        high = carry ? 0 : (high + 1) & 0x07;
    }
    *v = (uint8_t)((high << 4) | low);
    return carry;
}

void CIA_FN(cia_tod_tick)(cia_t *cia) {
    if (cia->tod_stopped) {
        return;
    }
    // The divider counts to 6 and is compared with 5 or 6 only at an edge:
    // set to 50 Hz too late, it goes round once more.
    if (cia->tod_div != ((cia->ta.cr & CRA_TODIN) ? 4 : 5)) {
        cia->tod_div = cia->tod_div == 5 ? 0 : cia->tod_div + 1;
        return;
    }
    cia->tod_div = 0;
    uint8_t *t = cia->tod;
    if (t[0] != 9) {
        t[0] = (uint8_t)((t[0] + 1) & 0x0F);
    } else {
        t[0] = 0;
        if (tod_count(&t[1]) && tod_count(&t[2])) {
            // Hours: from 9 to 10 and from 12 to 1, by the low digit alone,
            // and one bit for the high one. PM changes when 12 is reached.
            uint8_t h = t[3] & 0x1F, pm = t[3] & 0x80;
            if (h == 0x12) {
                h = 0x01;
            } else if (h == 0x09) {
                h = 0x10;
            } else {
                h = (uint8_t)((h & 0x10) | ((h + 1) & 0x0F));
            }
            if (h == 0x12) {
                pm ^= 0x80;
            }
            t[3] = h | pm;
        }
    }
    tod_compare(cia);
}

// One cycle of a timer. phi2: counts PHI2; step: a CNT edge or timer A
// underflow to count in this cycle.
static void timer_clock(cia_timer_t *t, bool phi2, bool step) {
    const uint8_t cr = t->cr;
    const uint8_t pipe = t->pipe;
    if ((pipe & P_COUNT3) && t->counter) {
        t->counter--;
    }
    const bool start = cr & CR_START;
    uint8_t next = (cr & CR_ONESHOT) ? P_ONESHOT0 : 0;
    if (start && phi2) {
        next |= P_COUNT2;
    }
    if ((pipe & P_COUNT2) || step) {
        next |= P_COUNT3;
    }
    if (pipe & P_FLOAD) {
        next |= P_LOAD1;
    }
    bool load = pipe & P_LOAD1;
    if (pipe & P_RELOAD) {
        // Second cycle of an underflow reload: takes a latch written in it.
        t->counter = t->latch;
    }
    t->underflow = false;
    if (t->counter == 0 && (next & P_COUNT3)) {
        t->underflow = true;
        t->toggle = !t->toggle;
        load = true;
        next |= P_RELOAD;
        if ((cr & CR_ONESHOT) || (pipe & P_ONESHOT0)) {
            t->cr = (uint8_t)(cr & ~CR_START);
            next &= (uint8_t)~P_COUNT2;
        }
    }
    if (load) {
        t->counter = t->latch;
        next &= (uint8_t)~P_COUNT3;
    }
    t->pipe = next;
}

// The serial port in output mode. underflow: timer A's, of the last cycle.
static void serial_out(cia_t *cia, bool underflow) {
    const uint8_t pipe = cia->tx_pipe;
    uint8_t next = 0;
    // CNT follows the bit clock. When it falls, SP takes the next bit.
    if (pipe & T_CNT) {
        cia->cnt_out = !cia->tx_clk;
        if (cia->tx_clk) {
            cia->sp_out = cia->sr & 0x80;
            cia->sr = (uint8_t)(cia->sr << 1);
            cia->sr_count = (cia->sr_count + 1) & 7;
            next |= T_COUNTED;
        }
    }
    // The interrupt comes with the eighth bit, half a bit before its end.
    if (pipe & T_COUNTED) {
        cia->sr_busy = cia->sr_count != 0;
        if (!cia->sr_busy) {
            cia->icr |= CIA_INT_SP;
            next |= T_NEXT;
        }
    }
    // The bit clock toggles when the underflows begin: not again while timer
    // A underflows in every cycle (latch 0).
    if (pipe & T_TOGGLE) {
        cia->tx_clk = !cia->tx_clk;
        next |= T_CNT;
    }
    // After the interrupt the next byte follows without a gap, if there is
    // one. Without, the bit clock still goes back to its idle level.
    if ((pipe & T_NEXT) && !cia->sdr_full) {
        cia->tx_active = false;
    }
    if (underflow && (cia->tx_active || cia->tx_clk)) {
        next |= (pipe & (T_TOGGLE | T_HELD)) ? T_HELD : T_TOGGLE;
    }
    if (cia->sdr_full && (!cia->tx_active || (pipe & T_NEXT))) {
        cia->sr = cia->sdr;
        cia->tx_active = true;
        cia->sdr_full = false;
    }
    // A write to SDR counts from the next cycle on.
    if (cia->sdr_new) {
        cia->sdr_full = true;
        cia->sdr_new = false;
    }
    cia->tx_pipe = next;
}

void cia_clock(cia_t *cia) {
    const bool cnt_in = cia->cnt_in;
    const bool cnt_rise = cnt_in && !cia->cnt_prev;
    cia->cnt_prev = cnt_in;

    // Timer A: PHI2 or CNT.
    const uint8_t cra = cia->ta.cr, crb = cia->tb.cr;
    timer_clock(&cia->ta, !(cra & CRA_INMODE), (cra & CRA_INMODE) && (cra & CR_START) && cnt_rise);

    // Timer B: PHI2, CNT, timer A underflows, or those while CNT is high.
    const bool tb_cnt = (crb & CRB_INMODE) == 0x20 && (crb & CR_START) && cnt_rise;
    timer_clock(&cia->tb, !(crb & CRB_INMODE), tb_cnt || cia->tb_step);
    const bool ta_underflow = cia->ta_underflow_prev;
    cia->ta_underflow_prev = cia->ta.underflow;
    // Whether timer B counts it is settled now, although it does so in the
    // next cycle: a write to CRB then is too late (ciavarious, CIA6).
    cia->tb_step = cia->ta.underflow && (cia->tb.cr & CR_START) && (cia->tb.cr & 0x40) &&
                   (!(cia->tb.cr & 0x20) || cnt_in);

    if (cia->ta.underflow) {
        cia->icr |= CIA_INT_TA;
    }
    if (cia->tb.underflow) {
        cia->icr |= CIA_INT_TB;
    }

    // Serial port.
    if (cia->ta.cr & CRA_SPMODE) {
        serial_out(cia, ta_underflow);
    } else if (cnt_rise) {
        cia->sr = (uint8_t)((cia->sr << 1) | (cia->sp_in ? 1 : 0));
        cia->sr_busy = ++cia->sr_count != 8;
        if (!cia->sr_busy) {
            cia->sdr = cia->sr;
            cia->sr_count = 0;
            cia->icr |= CIA_INT_SP;
        }
    }

    // ~FLAG: falling edge.
    if (!cia->flag_in && cia->flag_prev) {
        cia->icr |= CIA_INT_FLAG;
    }
    cia->flag_prev = cia->flag_in;

    // Interrupt output: the 6526 sets ICR bit 7 one cycle after the source,
    // the 8521 in the same cycle. The pin follows bit 7 one cycle later, as
    // it was at the end of that cycle: a read of ICR does not take back an
    // interrupt that bit 7 has already shown (ICR01, IMR, CIA2TA).
    cia->irq_pin = cia->irq_prev;
    if (cia->irq_pipe) {
        cia->irq_out = true;
    }
    cia->irq_pipe = false;
    if (!cia->irq_out && (cia->icr & cia->imr)) {
        if (cia->model == CIA_MODEL_8521) {
            cia->irq_out = true;
        } else {
            cia->irq_pipe = true;
        }
    }
    cia->irq_prev = cia->irq_out;

    // The "timer B bug" of the 6526, if built with it: a read of ICR in the
    // cycle that sets timer B's flag loses it, but not its interrupt: ICR is
    // 0x80 then.
    if (CIA_TIMER_B_BUG && cia->icr_read && cia->tb.underflow && cia->model == CIA_MODEL_6526) {
        cia->icr &= (uint8_t)~CIA_INT_TB;
    }
    cia->icr_read = false;

    cia->pc = cia->pc_next;
    cia->pc_next = false;
}
