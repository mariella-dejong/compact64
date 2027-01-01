// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See rp2350.h.

#include "rp2350.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace rp {

Chip *cur;

void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "simulation error%s%s: ", cur ? " in " : "", cur ? cur->name : "");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(3);
}

Reg::operator uint32_t() const { return cur->reg_read(&raw); }
uint32_t Reg::operator=(uint32_t v) {
    cur->reg_write(&raw, v);
    return v;
}

void Chip::power_on(const char *n) {
    memset((void *)this, 0, sizeof(*this));
    name = n;
    running = -1;
    pwm_pin = -1;
    for (unsigned g = 0; g < 48; g++) {
        func[g] = F_NULL;
    }
    f_mask[F_NULL] = (1ull << 48) - 1;
    to_core[0].depth = to_core[1].depth = 4;
    for (auto &p : pio) {
        for (auto &s : p.sm) {
            s.tx.depth = s.rx.depth = 4;
            s.bit = (uint16_t)(1u << ((&p - pio) * 4 + (&s - p.sm)));
        }
    }
    if (((uintptr_t)this + sizeof(*this)) >> 32) {
        die("not linked into the lower 4 GB (-no-pie): the firmware keeps pointers in 32 bits");
    }
    on = true;
}

void Chip::set_func(unsigned gpio, Func f) {
    if (gpio >= 48) {
        die("GPIO%u does not exist", gpio);
    }
    f_mask[func[gpio]] &= ~(1ull << gpio);
    func[gpio] = f;
    f_mask[f] |= 1ull << gpio;
    version++;
}

uint64_t Chip::out_enable() const {
    if (!on) {
        return 0;
    }
    return ((sio_oe & f_mask[F_SIO]) | (((uint64_t)pio[0].oe << pio[0].base) & f_mask[F_PIO0]) |
            (((uint64_t)pio[1].oe << pio[1].base) & f_mask[F_PIO1]) |
            (((uint64_t)pio[2].oe << pio[2].base) & f_mask[F_PIO2])) & ~oe_off;
}

uint64_t Chip::out_level() const {
    return (sio_out & f_mask[F_SIO]) | (((uint64_t)pio[0].out << pio[0].base) & f_mask[F_PIO0]) |
           (((uint64_t)pio[1].out << pio[1].base) & f_mask[F_PIO1]) |
           (((uint64_t)pio[2].out << pio[2].base) & f_mask[F_PIO2]);
}

void Chip::set_pins(uint64_t levels) {
    const uint64_t chg = levels ^ pins;
    if (!chg) {
        return;
    }
    if (pwm_pin >= 0 && (chg & pins & (1ull << pwm_pin))) {
        cas_edges++;
    }
    pins = levels;
    if (!on) {
        return;
    }
    for (auto &p : pio) {
        for (auto &s : p.sm) {
            if (s.enabled && !s.c.slow && (chg & s.sens)) {
                awake |= s.bit;
            }
        }
    }
    for (auto &c : core) {
        if (chg & c.sens) {
            c.quiet = false;
        }
    }
}

void Chip::wake_cores() {
    core[0].quiet = core[1].quiet = false;
}

// ---- PIO --------------------------------------------------------------------

static inline uint32_t low_bits(unsigned n) { return n >= 32 ? 0xFFFFFFFFu : (1u << n) - 1u; }

uint32_t Chip::in_pins(const Pio &p, const Sm &s) const {
    // 32 pins from the block's base, rotated by IN_BASE.
    const uint32_t w = (uint32_t)(pins >> p.base);
    const uint32_t r = s.c.in_base ? (w >> s.c.in_base) | (w << (32 - s.c.in_base)) : w;
    return r & low_bits(s.c.in_count ? s.c.in_count : 32);
}

static uint32_t reverse(uint32_t v) {
    uint32_t r = 0;
    for (int i = 0; i < 32; i++) {
        r = (r << 1) | ((v >> i) & 1u);
    }
    return r;
}

static void put_pins(uint32_t &word, unsigned base, unsigned count, uint32_t v) {
    for (unsigned i = 0; i < count; i++) {
        const uint32_t b = 1u << ((base + i) & 31u);
        word = (word & ~b) | ((v >> i) & 1u ? b : 0);
    }
}

// Which pins a program can look at: from its instructions, following the
// jumps from where it starts.
void Chip::sm_sens(Pio &p, Sm &s) {
    uint32_t seen = 0;
    uint8_t todo[64];
    unsigned n = 0;
    todo[n++] = s.pc;
    uint64_t rel = 0;
    const uint64_t in_mask = low_bits(s.c.in_count ? s.c.in_count : 32);
    const uint32_t in_rel = s.c.in_base ? (uint32_t)(in_mask << s.c.in_base) | (uint32_t)(in_mask >> (32 - s.c.in_base))
                                        : (uint32_t)in_mask;
    while (n) {
        const uint8_t pc = todo[--n];
        if (seen & (1u << pc)) {
            continue;
        }
        seen |= 1u << pc;
        const uint16_t ins = p.mem[pc];
        const unsigned op = ins >> 13, a = (ins >> 5) & 7u, b = ins & 31u;
        bool falls = true;
        switch (op) {
        case 0:
            todo[n++] = (uint8_t)b;
            falls = a != 0;
            if (a == 6) {
                rel |= 1ull << ((s.c.jmp_pin - p.base) & 31u);
            }
            break;
        case 1:
            if ((a & 3u) == 0) {
                rel |= 1ull << b;
            } else if ((a & 3u) == 1) {
                rel |= 1ull << ((s.c.in_base + b) & 31u);
            } else if ((a & 3u) == 3) {
                rel |= 1ull << ((s.c.jmp_pin - p.base + b) & 31u);
            }
            break;
        case 2:
            if (a == 0) {  // IN PINS takes only as many as it shifts
                const uint32_t few = (uint32_t)in_mask & low_bits(b ? b : 32);
                rel |= s.c.in_base ? (few << s.c.in_base) | (few >> (32 - s.c.in_base)) : few;
            }
            break;
        case 5:
            if ((b & 7u) == 0) {
                rel |= in_rel;
            }
            break;
        default:
            break;
        }
        if (falls) {
            todo[n++] = pc == s.c.wrap ? s.c.wrap_target : (uint8_t)((pc + 1) & 31u);
        }
    }
    s.sens = rel << p.base;
}

// One instruction. False: it stalls, and has to run again.
bool Chip::exec(Pio &p, Sm &s, uint16_t ins, bool direct) {
    const unsigned pidx = (unsigned)(&p - pio), sidx = (unsigned)(&s - p.sm);
    const unsigned op = ins >> 13, a = (ins >> 5) & 7u, b = ins & 31u;
    const unsigned n = b ? b : 32;
    int jump = -1;
    switch (op) {
    case 0: {  // JMP
        bool t = false;
        switch (a) {
        case 0: t = true; break;
        case 1: t = !s.x; break;
        case 2: t = s.x-- != 0; break;
        case 3: t = !s.y; break;
        case 4: t = s.y-- != 0; break;
        case 5: t = s.x != s.y; break;
        case 6: t = (pins >> s.c.jmp_pin) & 1u; break;
        case 7: t = s.osr_count < s.c.pull_thresh; break;
        }
        if (t) {
            jump = (int)b;
        }
        break;
    }
    case 1: {  // WAIT
        const bool pol = a & 4u;
        bool v = false;
        switch (a & 3u) {
        case 0: v = (pins >> (p.base + b)) & 1u; break;
        case 1: v = (pins >> (p.base + ((s.c.in_base + b) & 31u))) & 1u; break;
        case 2:
            if (b & 0x18u) {
                die("PIO WAIT IRQ with an index mode is not modelled");
            }
            v = (p.irq >> (b & 7u)) & 1u;
            if (v && pol) {
                p.irq &= ~(1u << (b & 7u));
                s.effects++;
            }
            break;
        case 3: v = (pins >> (s.c.jmp_pin + b)) & 1u; break;
        }
        if (v != pol) {
            return false;
        }
        break;
    }
    case 2: {  // IN
        uint32_t v = 0;
        switch (a) {
        case 0: v = in_pins(p, s); break;
        case 1: v = s.x; break;
        case 2: v = s.y; break;
        case 3: v = 0; break;
        case 6: v = s.isr; break;
        case 7: v = s.osr; break;
        default: die("PIO IN source %u", a);
        }
        v &= low_bits(n);
        if (n == 32) {
            s.isr = v;
        } else if (s.c.in_right) {
            s.isr = (s.isr >> n) | (v << (32 - n));
        } else {
            s.isr = (s.isr << n) | v;
        }
        s.isr_count = (uint8_t)(s.isr_count + n > 32 ? 32 : s.isr_count + n);
        if (s.c.autopush && s.isr_count >= s.c.push_thresh) {
            if (s.rx.full()) {
                die("PIO autopush into a full FIFO is not modelled");
            }
            s.rx.push(s.isr);
            s.isr = 0;
            s.isr_count = 0;
            s.effects++;
            version++;
        }
        break;
    }
    case 3: {  // OUT
        if (s.c.autopull && s.osr_count >= s.c.pull_thresh) {
            if (s.tx.empty()) {
                return false;
            }
            s.osr = s.tx.pop();
            s.osr_count = 0;
            s.effects++;
        }
        uint32_t v;
        if (n == 32) {
            v = s.osr;
            s.osr = 0;
        } else if (s.c.out_right) {
            v = s.osr & low_bits(n);
            s.osr >>= n;
        } else {
            v = s.osr >> (32 - n);
            s.osr <<= n;
        }
        s.osr_count = (uint8_t)(s.osr_count + n > 32 ? 32 : s.osr_count + n);
        switch (a) {
        case 0: put_pins(p.out, s.c.out_base, s.c.out_count, v); break;
        case 1: s.x = v; break;
        case 2: s.y = v; break;
        case 3: break;
        case 4: put_pins(p.oe, s.c.out_base, s.c.out_count, v); break;
        case 5: jump = (int)(v & 31u); break;
        case 6:
            s.isr = v;
            s.isr_count = (uint8_t)n;
            break;
        default: die("PIO OUT EXEC is not modelled");
        }
        break;
    }
    case 4: {
        if (b & 0x10u) {  // MOV to or from the RX FIFO used as registers
            const unsigned i = (b & 8u) ? (b & 3u) : (s.y & 3u);
            if (a & 4u) {
                if (s.c.join != JOIN_TXGET && s.c.join != JOIN_PUTGET) {
                    die("PIO%u sm%u: MOV OSR, RXFIFO without FJOIN_RX_GET", pidx, sidx);
                }
                s.osr = s.putget[i];
                s.osr_count = 0;
            } else {
                die("PIO MOV RXFIFO, ISR is not modelled");
            }
        } else if (a & 4u) {  // PULL
            const bool ifempty = a & 2u, block = a & 1u;
            if (ifempty && s.osr_count < s.c.pull_thresh) {
                break;
            }
            if (s.tx.empty()) {
                if (block) {
                    return false;
                }
                s.osr = s.x;
            } else {
                s.osr = s.tx.pop();
                s.effects++;
                version++;
            }
            s.osr_count = 0;
        } else {  // PUSH
            const bool iffull = a & 2u, block = a & 1u;
            if (iffull && s.isr_count < s.c.push_thresh) {
                break;
            }
            if (s.c.join & (JOIN_TXGET | JOIN_TXPUT)) {
                die("PIO PUSH with the RX FIFO as registers");
            }
            if (s.rx.full()) {
                p.fdebug |= 1u << sidx;  // RXSTALL
                if (block) {
                    return false;
                }
            } else {
                s.rx.push(s.isr);
                dma_work = true;
                version++;
                wake_cores();
            }
            s.effects++;
            s.isr = 0;
            s.isr_count = 0;
        }
        break;
    }
    case 5: {  // MOV
        uint32_t v = 0;
        switch (b & 7u) {
        case 0: v = in_pins(p, s); break;
        case 1: v = s.x; break;
        case 2: v = s.y; break;
        case 3: v = 0; break;
        case 5:
            if (s.c.status_sel != 2) {
                die("PIO MOV STATUS other than IRQ_SET is not modelled");
            }
            v = (p.irq >> s.c.status_n) & 1u ? 0xFFFFFFFFu : 0;
            break;
        case 6: v = s.isr; break;
        case 7: v = s.osr; break;
        default: die("PIO MOV source");
        }
        const unsigned how = (b >> 3) & 3u;
        if (how == 1) {
            v = ~v;
        } else if (how == 2) {
            v = reverse(v);
        }
        switch (a) {
        case 0: put_pins(p.out, s.c.out_base, s.c.out_count, v); break;
        case 1: s.x = v; break;
        case 2: s.y = v; break;
        case 3: put_pins(p.oe, s.c.out_base, s.c.out_count, v); break;
        case 5: jump = (int)(v & 31u); break;
        case 6:
            s.isr = v;
            s.isr_count = 0;
            break;
        case 7:
            s.osr = v;
            s.osr_count = 0;
            break;
        default:  // EXEC: v runs as an instruction in the next clock, with its own delay
            if (((v >> 13) & 7u) != 3) {
                die("PIO MOV EXEC of 0x%04x: only OUT is modelled", v & 0xFFFFu);  // sm_sens() does not see it
            }
            s.exec_ins = (uint16_t)v;
            s.exec_due = true;
            break;
        }
        break;
    }
    case 6: {  // IRQ
        if (b & 0x18u || a & 1u) {
            die("PIO IRQ with an index mode or a wait is not modelled");
        }
        const uint32_t bit = 1u << (b & 7u), before = p.irq;
        p.irq = (a & 2u) ? p.irq & ~bit : p.irq | bit;
        if (p.irq != before) {
            s.effects++;
            version++;
            for (auto &o : p.sm) {
                if (o.enabled && !o.c.slow) {
                    awake |= o.bit;
                }
            }
        }
        break;
    }
    case 7:  // SET
        switch (a) {
        case 0: put_pins(p.out, s.c.set_base, s.c.set_count, b); break;
        case 1: s.x = b; break;
        case 2: s.y = b; break;
        case 4: put_pins(p.oe, s.c.set_base, s.c.set_count, b); break;
        default: die("PIO SET destination %u", a);
        }
        break;
    }
    if (direct) {
        if (jump >= 0) {
            s.pc = (uint8_t)jump;
        }
        return true;
    }
    s.delay = s.exec_due ? 0 : (ins >> 8) & 31u;  // MOV EXEC has none of its own
    const uint8_t from = s.pc;
    s.pc = jump >= 0 ? (uint8_t)jump : s.pc == s.c.wrap ? s.c.wrap_target : (uint8_t)((s.pc + 1) & 31u);
    if (s.pc <= from) {
        // Back to an earlier instruction. If everything is as it was the
        // last time, it will stay so until something changes from outside.
        auto &l = s.loop;
        if (l.pc == s.pc && l.x == s.x && l.y == s.y && l.isr == s.isr && l.osr == s.osr &&
            l.isr_count == s.isr_count && l.osr_count == s.osr_count && l.effects == s.effects && !s.exec_due) {
            awake &= (uint16_t)~s.bit;
        }
        l = {s.pc, s.isr_count, s.osr_count, s.x, s.y, s.isr, s.osr, s.effects};
    }
    return true;
}

void Chip::sm_exec(Pio &p, Sm &s, uint16_t ins) {
    if (!exec(p, s, ins & ~0x1F00u, true)) {
        die("an instruction given to a state machine (0x%04x) stalls", ins);
    }
    wake(s);
}

void Chip::step_sm(Pio &p, Sm &s) {
    if (s.delay) {
        s.delay--;
        return;
    }
    const uint32_t out = p.out, oe = p.oe;
    if (s.exec_due) {
        // The program goes on after the MOV EXEC, unless this one jumps.
        s.exec_due = false;
        if (exec(p, s, s.exec_ins, true)) {
            s.delay = (s.exec_ins >> 8) & 31u;
        } else {
            s.exec_due = true;
            awake &= (uint16_t)~s.bit;
        }
    } else if (!exec(p, s, p.mem[s.pc], false)) {
        awake &= (uint16_t)~s.bit;
        s.loop.pc = 0xFF;  // not a loop
    }
    pio_steps++;
    if (p.out != out || p.oe != oe) {
        s.effects++;
        version++;
        // The others drive the same pins: one that sets them again and again
        // (char_drive, while ~CHAROM is low) does so once more.
        for (auto &o : p.sm) {
            if (&o != &s && o.enabled && !o.c.slow && o.loop.pc != 0xFF) {
                awake |= o.bit;
            }
        }
    }
}

// ---- DMA --------------------------------------------------------------------

bool Chip::is_reg(uint32_t a) const {
    return a >= (uint32_t)(uintptr_t)&regs && a < (uint32_t)(uintptr_t)&regs + sizeof(regs);
}

uint32_t Chip::dma_load(uint32_t a, unsigned size) {
    if (a % size) {
        die("DMA read from 0x%08x is not aligned", a);
    }
    if (is_reg(a)) {
        return reg_read((const volatile uint32_t *)(uintptr_t)a);
    }
    if (size == 1) {
        return *(const volatile uint8_t *)(uintptr_t)a * 0x01010101u;
    }
    return *(const volatile uint32_t *)(uintptr_t)a;
}

void Chip::dma_store(uint32_t a, unsigned size, uint32_t v) {
    if (is_reg(a)) {
        reg_write((volatile uint32_t *)(uintptr_t)(a & ~3u), v);  // narrow writes are replicated
    } else if (size == 1) {
        *(volatile uint8_t *)(uintptr_t)a = (uint8_t)v;
    } else {
        *(volatile uint32_t *)(uintptr_t)a = v;
    }
}

void Chip::dma_trigger(unsigned ch) {
    dma[ch].busy = true;
    dma[ch].count = dma[ch].reload;
    dma_work = true;
    version++;
}

bool Chip::step_dma() {
    bool did = false;
    for (unsigned i = 0; i < 16 && dma[i].claimed; i++) {
        DmaCh &d = dma[i];
        if (!d.busy) {
            continue;
        }
        if (d.dreq != DREQ_NONE) {
            const Sm &s = pio[d.dreq >> 3].sm[d.dreq & 3u];
            if ((d.dreq & 4u) ? s.rx.empty() : s.tx.full()) {
                continue;
            }
        }
        auto &r = regs.dma.ch[i];
        const uint32_t from = r.read_addr.raw, to = r.write_addr.raw;
        if (!d.endless && --d.count == 0) {
            d.busy = d.again;
            d.count = d.again ? d.reload : 0;
        }
        if (d.rinc) {
            r.read_addr.raw = from + d.size;
        }
        if (d.winc) {
            r.write_addr.raw = d.ring ? (to & ~(d.ring - 1)) | ((to + d.size) & (d.ring - 1)) : to + d.size;
        }
        dma_store(to, d.size, dma_load(from, d.size));
        did = true;
    }
    return did;
}

void Chip::run_pio(unsigned clocks) {
    for (unsigned clk = 0; (awake || dma_work) && clk < clocks; clk++) {
        if (clk > 100000) {
            die("the state machines do not settle");
        }
        // In the order of their numbers. One that another one wakes in this
        // clock starts in the next.
        for (unsigned m = awake; m; m &= m - 1) {
            const unsigned i = (unsigned)__builtin_ctz(m);
            step_sm(pio[i >> 2], pio[i >> 2].sm[i & 3u]);
        }
        if (dma_work) {
            dma_work = step_dma();
        }
    }
}

// ---- Registers --------------------------------------------------------------

#define OFF(m) (offsetof(Regs, m) / 4)

void Chip::take_plain_writes() {
    SioRegs &s = regs.sio;
    if (s.gpio_togl.raw | s.gpio_oe_togl.raw | s.gpio_hi_togl.raw | s.gpio_hi_oe_togl.raw) {
        sio_out ^= s.gpio_togl.raw | ((uint64_t)s.gpio_hi_togl.raw << 32);
        sio_oe ^= s.gpio_oe_togl.raw | ((uint64_t)s.gpio_hi_oe_togl.raw << 32);
        s.gpio_togl.raw = 0;
        s.gpio_oe_togl.raw = 0;
        s.gpio_hi_togl.raw = 0;
        s.gpio_hi_oe_togl.raw = 0;
        version++;
    }
    for (unsigned i = 0; i < 16 && dma[i].claimed; i++) {
        auto &r = regs.dma.ch[i];
        if (r.al3_read_addr_trig.raw) {
            r.read_addr.raw = r.al3_read_addr_trig.raw;
            r.al3_read_addr_trig.raw = 0;
            dma_trigger(i);
        }
    }
}

uint32_t Chip::reg_read(const volatile uint32_t *r) {
    const size_t o = (size_t)((const uint32_t *)r - (const uint32_t *)&regs);
    uint32_t v = 0;
    if (o == OFF(sio.gpio_in)) {
        access();
        return (uint32_t)pins;
    }
    if (o == OFF(sio.gpio_hi_in)) {
        access();
        return (uint32_t)(pins >> 32);
    }
    take_plain_writes();
    if (o < sizeof(SioRegs) / 4) {
        access();
        if (o == OFF(sio.fifo_st)) {
            const int me = running == 1;
            v = (to_core[me].empty() ? 0 : 1u) | (to_core[!me].full() ? 0 : 2u);
        } else if (o == OFF(sio.fifo_rd)) {
            const int me = running == 1;
            if (to_core[me].empty()) {
                die("a read of the empty SIO FIFO");
            }
            v = to_core[me].pop();
            version++;
        } else if (o == OFF(sio.gpio_oe)) {
            v = (uint32_t)sio_oe;
        } else if (o == OFF(sio.gpio_hi_oe)) {
            v = (uint32_t)(sio_oe >> 32);
        } else if (o == OFF(sio.gpio_out)) {
            v = (uint32_t)sio_out;
        } else if (o == OFF(sio.gpio_hi_out)) {
            v = (uint32_t)(sio_out >> 32);
        } else {
            die("read of SIO register %zu", o);
        }
        return v;
    }
    if (o < OFF(dma)) {
        const size_t po = o - OFF(pio);
        const unsigned n = (unsigned)(po / (sizeof(PioRegs) / 4));
        const size_t f = po % (sizeof(PioRegs) / 4);
        Pio &p = pio[n];
#define POFF(m) (offsetof(PioRegs, m) / 4)
        if (running >= 0) {
            access();
        }
        if (f == POFF(fstat)) {
            for (unsigned i = 0; i < 4; i++) {
                v |= (p.sm[i].rx.full() ? 1u : 0) << i | (p.sm[i].rx.empty() ? 1u : 0) << (8 + i) |
                     (p.sm[i].tx.full() ? 1u : 0) << (16 + i) | (p.sm[i].tx.empty() ? 1u : 0) << (24 + i);
            }
        } else if (f == POFF(flevel)) {
            for (unsigned i = 0; i < 4; i++) {
                v |= ((uint32_t)p.sm[i].tx.level << (8 * i)) | ((uint32_t)p.sm[i].rx.level << (8 * i + 4));
            }
        } else if (f == POFF(fdebug)) {
            v = p.fdebug;
        } else if (f == POFF(irq)) {
            v = p.irq;
        } else if (f >= POFF(rxf) && f < POFF(rxf) + 4) {
            Sm &s = p.sm[f - POFF(rxf)];
            if (s.rx.empty()) {
                die("PIO%u: a read of an empty RX FIFO", n);
            }
            v = s.rx.pop();
            wake(s);
            dma_work = true;
        } else if (f >= POFF(sm)) {
            v = *r;
        } else {
            die("read of PIO%u register %zu", n, f);
        }
        return v;
    }
    const size_t c = (o - OFF(dma)) / (sizeof(DmaChRegs) / 4), f = (o - OFF(dma)) % (sizeof(DmaChRegs) / 4);
    if (f == offsetof(DmaChRegs, transfer_count) / 4) {
        access();  // a core may wait for it
        return dma[c].count;
    }
    return *r;  // DMA addresses
}

void Chip::reg_write(volatile uint32_t *r, uint32_t v) {
    take_plain_writes();
    const size_t o = (size_t)((uint32_t *)r - (uint32_t *)&regs);
    if (o < sizeof(SioRegs) / 4) {
        const uint64_t out = sio_out, oe = sio_oe;
        const uint64_t hi = (uint64_t)v << 32;
        if (o == OFF(sio.gpio_set)) {
            sio_out |= v;
        } else if (o == OFF(sio.gpio_clr)) {
            sio_out &= ~(uint64_t)v;
        } else if (o == OFF(sio.gpio_togl)) {
            sio_out ^= v;
        } else if (o == OFF(sio.gpio_oe_set)) {
            sio_oe |= v;
        } else if (o == OFF(sio.gpio_oe_clr)) {
            sio_oe &= ~(uint64_t)v;
        } else if (o == OFF(sio.gpio_oe_togl)) {
            sio_oe ^= v;
        } else if (o == OFF(sio.gpio_hi_set)) {
            sio_out |= hi;
        } else if (o == OFF(sio.gpio_hi_clr)) {
            sio_out &= ~hi;
        } else if (o == OFF(sio.gpio_hi_togl)) {
            sio_out ^= hi;
        } else if (o == OFF(sio.gpio_hi_oe_set)) {
            sio_oe |= hi;
        } else if (o == OFF(sio.gpio_hi_oe_clr)) {
            sio_oe &= ~hi;
        } else if (o == OFF(sio.gpio_hi_oe_togl)) {
            sio_oe ^= hi;
        } else if (o == OFF(sio.fifo_wr)) {
            const int other = running != 1;
            if (!to_core[other].full()) {
                to_core[other].push(v);
            }
            core[other].quiet = false;
            version++;
        } else {
            die("write to SIO register %zu", o);
        }
        if (out != sio_out || oe != sio_oe) {
            version++;
        }
        access();
        return;
    }
    if (o < OFF(dma)) {
        const size_t po = o - OFF(pio);
        const unsigned n = (unsigned)(po / (sizeof(PioRegs) / 4));
        const size_t f = po % (sizeof(PioRegs) / 4);
        Pio &p = pio[n];
        if (f >= POFF(txf) && f < POFF(txf) + 4) {
            Sm &s = p.sm[f - POFF(txf)];
            if (s.tx.full()) {
                die("PIO%u sm%zu: a write to a full TX FIFO is lost", n, f - POFF(txf));
            }
            s.tx.push(v);
            wake(s);
        } else if (f >= POFF(rxf_putget) && f < POFF(rxf_putget) + 16) {
            const size_t i = f - POFF(rxf_putget);
            Sm &s = p.sm[i / 4];
            if (s.putget[i % 4] != v) {
                s.putget[i % 4] = v;
                wake(s);
            }
        } else if (f == POFF(irq) || f == POFF(irq_force)) {
            const uint32_t before = p.irq;
            p.irq = f == POFF(irq) ? p.irq & ~v : p.irq | (v & 0xFFu);
            if (p.irq != before) {
                for (auto &s : p.sm) {
                    if (s.enabled) {
                        wake(s);
                    }
                }
            }
        } else if (f == POFF(fdebug)) {
            p.fdebug &= ~v;
        } else if (f == POFF(input_sync_bypass)) {
            // No effect here: levels are settled.
        } else if (f >= POFF(sm) && (f - POFF(sm)) % (sizeof(PioSmRegs) / 4) == offsetof(PioSmRegs, instr) / 4) {
            sm_exec(p, p.sm[(f - POFF(sm)) / (sizeof(PioSmRegs) / 4)], (uint16_t)v);
        } else {
            die("write to PIO%u register %zu", n, f);
        }
        if (running >= 0) {
            access();
        }
        return;
    }
    const size_t c = (o - OFF(dma)) / (sizeof(DmaChRegs) / 4), f = (o - OFF(dma)) % (sizeof(DmaChRegs) / 4);
    if (f == offsetof(DmaChRegs, al3_read_addr_trig) / 4) {
        regs.dma.ch[c].read_addr.raw = v;
        dma_trigger((unsigned)c);
    } else {
        *r = v;
    }
}

// ---- Cores ------------------------------------------------------------------

static Chip *entry_chip;
static int entry_core;

static void core_entry() {
    Chip *const c = entry_chip;
    const int n = entry_core;
    c->core[n].fn();
    die("core %d returned", n);
}

void Chip::start_core(int n, void (*fn)(), uint64_t sens, uint32_t patience) {
    Core &c = core[n];
    c.fn = fn;
    c.sens = sens;
    c.patience = patience;
    c.quiet = false;
    c.started = false;
    c.stack = (char *)malloc(256 * 1024);
}

// Called for each register access of a core. After `patience` accesses in
// which nothing on the chip has changed, the core only polls: it stops until
// something wakes it. Otherwise it goes on, but the state machines get their
// turn at every change.
void Chip::access() {
    if (running < 0) {
        return;
    }
    accesses++;
    Core &c = core[running];
    if (c.same + 1 >= c.patience) {
        take_plain_writes();  // so that a core does not stop on one of them
    }
    if (c.version == version) {
        if (++c.same >= c.patience) {
            c.quiet = true;
            c.same = 0;
        } else if (++c.steps < 4096) {
            return;
        }
    } else {
        c.version = version;
        c.same = 0;
    }
    if (!_setjmp(c.jb)) {
        _longjmp(jb_board, 1);
    }
}

void Chip::run_core(int n) {
    Core &c = core[n];
    running = n;
    c.steps = 0;
    if (!_setjmp(jb_board)) {
        if (!c.started) {
            c.started = true;
            getcontext(&c.uc);
            c.uc.uc_stack.ss_sp = c.stack;
            c.uc.uc_stack.ss_size = 256 * 1024;
            c.uc.uc_link = nullptr;
            makecontext(&c.uc, core_entry, 0);
            entry_chip = this;
            entry_core = n;
            setcontext(&c.uc);
        }
        _longjmp(c.jb, 1);
    }
    running = -1;
}

void Chip::settle() {
    if (!on) {
        return;
    }
    Chip *const before = cur;
    cur = this;
    for (unsigned i = 0;; i++) {
        if (i > 1000000) {
            die("does not settle");
        }
        run_pio();
        if (core[1].fn && !core[1].quiet) {
            run_core(1);
        } else if (core[0].fn && !core[0].quiet) {
            run_core(0);
        } else {
            take_plain_writes();
            if (!awake && !dma_work) {
                break;
            }
        }
        take_plain_writes();
    }
    cur = before;
}

void Chip::clocks(unsigned n) {
    Chip *const before = cur;
    cur = this;
    run_pio(n);
    cur = before;
}

bool Chip::tick() {
    Chip *const before = cur;
    cur = this;
    bool any = false;
    for (auto &p : pio) {
        for (auto &s : p.sm) {
            if (on && s.enabled && s.c.slow) {
                step_sm(p, s);
                any = dma_work = true;
            }
        }
    }
    version += any;
    cur = before;
    return any;
}

void Chip::settle_core1() {
    Chip *const before = cur;
    cur = this;
    while (on && core[1].fn && !core[1].quiet) {
        run_core(1);
    }
    cur = before;
}

}  // namespace rp
