// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// A cycle-by-cycle model of one RP2350 PIO state machine, for the host tests
// of the virtual Datasette (#101). It runs the instruction words that
// pioasm made (c64tape.pio.h), not a copy of the program, and models what
// the program uses: JMP (all conditions), WAIT on a pin, PULL, MOV between
// registers, side-set on pin directions, delays and wrap. The TX FIFO is
// fed by a model of the DMA (the words the deck has written, 8 deep), the
// pin CASS_MOTOR follows a list of times, and every change of CASS_RD's
// direction is recorded: direction out = pulled low = a falling edge.
//
// For speed it skips through the counting loops (jmp pin / jmp x--) in one
// go while the motor pin does not change; a test runs the same stream with
// and without the skip.

#ifndef PIO_SIM_H
#define PIO_SIM_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    // Program
    const uint16_t *prog;
    unsigned len, wrap_target, wrap;
    unsigned sideset_bits;  // including the enable bit
    bool sideset_opt;
    // State
    uint32_t x, y, isr, osr;
    unsigned pc;
    unsigned delay;
    uint64_t cycle;
    bool pindir;  // CASS_RD: true = pulled low
    // TX FIFO and DMA: words come from ring[taken & mask] up to `avail`.
    const uint32_t *ring;
    uint32_t mask;
    uint32_t avail;   // words given to the DMA
    uint32_t pulled;  // words the program has pulled
    // Called when the program wants a word and the DMA has none left: the
    // DMA's "transfer done" interrupt, which may raise avail (NULL: none).
    void (*refill)(void *ctx);
    void *refill_ctx;
    // CASS_MOTOR: high (motor off) from toggles[0] to toggles[1], from
    // toggles[2] to toggles[3], ...; initially low.
    const uint64_t *toggles;
    unsigned ntoggles;
    bool fast;
    // Record
    uint64_t *falls, *rises;
    size_t nfalls, nrises, cap;
    bool stalled_pull;
} pio_sim_t;

static void sim_init(pio_sim_t *s, const uint16_t *prog, unsigned len, unsigned wrap_target, unsigned wrap,
                     size_t cap) {
    memset(s, 0, sizeof(*s));
    s->prog = prog;
    s->len = len;
    s->wrap_target = wrap_target;
    s->wrap = wrap;
    s->sideset_bits = 2;  // .side_set 1 opt
    s->sideset_opt = true;
    s->cap = cap;
    s->falls = calloc(cap, sizeof(uint64_t));
    s->rises = calloc(cap, sizeof(uint64_t));
    s->fast = true;
}

static void sim_free(pio_sim_t *s) {
    free(s->falls);
    free(s->rises);
}

// Back to the start of the program, as the RP2350 side's start(): FIFO
// empty, line released, counters cleared. Registers stay (Y is set by the
// caller, as the CPU does).
static void sim_restart(pio_sim_t *s) {
    s->pc = 0;
    s->delay = 0;
    s->cycle = 0;
    s->pindir = false;
    s->pulled = 0;
    s->avail = 0;
    s->nfalls = s->nrises = 0;
}

static bool sim_motor_off(const pio_sim_t *s, uint64_t c) {
    unsigned i = 0;
    while (i < s->ntoggles && s->toggles[i] <= c) {
        i++;
    }
    return i & 1u;
}

// The next cycle after c at which the motor pin changes (UINT64_MAX: never).
static uint64_t sim_motor_next(const pio_sim_t *s, uint64_t c) {
    for (unsigned i = 0; i < s->ntoggles; i++) {
        if (s->toggles[i] > c) {
            return s->toggles[i];
        }
    }
    return UINT64_MAX;
}

static void sim_set_pindir(pio_sim_t *s, bool out) {
    if (out == s->pindir) {
        return;
    }
    s->pindir = out;
    if (out) {
        if (s->nfalls < s->cap) {
            s->falls[s->nfalls++] = s->cycle;
        }
    } else if (s->nrises < s->cap) {
        s->rises[s->nrises++] = s->cycle;
    }
}

static uint32_t sim_read_src(pio_sim_t *s, unsigned src) {
    switch (src) {
    case 1:
        return s->x;
    case 2:
        return s->y;
    case 3:
        return 0;
    case 6:
        return s->isr;
    case 7:
        return s->osr;
    default:
        fprintf(stderr, "pio_sim: mov source %u not modelled\n", src);
        exit(2);
    }
}

static void sim_advance_pc(pio_sim_t *s) {
    s->pc = s->pc == s->wrap ? s->wrap_target : s->pc + 1u;
}

// One state machine cycle.
static void sim_step(pio_sim_t *s) {
    if (s->delay) {
        s->delay--;
        s->cycle++;
        return;
    }
    const uint16_t ins = s->prog[s->pc];
    const unsigned field = (ins >> 8) & 0x1fu;
    const unsigned delay_bits = 5u - s->sideset_bits;
    if (s->sideset_bits) {
        const unsigned ss = field >> delay_bits;
        if (!s->sideset_opt || (ss >> (s->sideset_bits - 1u))) {
            sim_set_pindir(s, ss & 1u);
        }
    }
    const unsigned delay = field & ((1u << delay_bits) - 1u);
    const unsigned op = ins >> 13;
    bool stall = false;
    s->stalled_pull = false;
    switch (op) {
    case 0: {  // JMP
        const unsigned cond = (ins >> 5) & 7u, addr = ins & 0x1fu;
        bool take;
        switch (cond) {
        case 0:
            take = true;
            break;
        case 1:
            take = !s->x;
            break;
        case 2:
            take = s->x != 0;
            s->x--;
            break;
        case 3:
            take = !s->y;
            break;
        case 4:
            take = s->y != 0;
            s->y--;
            break;
        case 5:
            take = s->x != s->y;
            break;
        case 6:
            take = sim_motor_off(s, s->cycle);
            break;
        default:
            fprintf(stderr, "pio_sim: jmp !osre not modelled\n");
            exit(2);
        }
        if (take) {
            s->pc = addr;
        } else {
            sim_advance_pc(s);
        }
        break;
    }
    case 1: {  // WAIT
        const unsigned pol = (ins >> 7) & 1u, src = (ins >> 5) & 3u, idx = ins & 0x1fu;
        if (src != 1 || idx != 0) {
            fprintf(stderr, "pio_sim: only wait on pin 0 is modelled\n");
            exit(2);
        }
        if ((unsigned)sim_motor_off(s, s->cycle) != pol) {
            stall = true;
        } else {
            sim_advance_pc(s);
        }
        break;
    }
    case 4: {  // PUSH / PULL
        if (!((ins >> 7) & 1u)) {
            fprintf(stderr, "pio_sim: push not modelled\n");
            exit(2);
        }
        if (s->pulled == s->avail && s->refill) {
            s->refill(s->refill_ctx);
        }
        if (s->pulled == s->avail) {
            if ((ins >> 5) & 1u) {
                stall = true;
                s->stalled_pull = true;
            } else {
                s->osr = s->x;
                sim_advance_pc(s);
            }
        } else {
            s->osr = s->ring[s->pulled & s->mask];
            s->pulled++;
            sim_advance_pc(s);
        }
        break;
    }
    case 5: {  // MOV
        const unsigned dst = (ins >> 5) & 7u, mop = (ins >> 3) & 3u, src = ins & 7u;
        uint32_t v = sim_read_src(s, src);
        if (mop == 1) {
            v = ~v;
        } else if (mop == 2) {
            uint32_t r = 0;
            for (unsigned i = 0; i < 32; i++) {
                r |= ((v >> i) & 1u) << (31u - i);
            }
            v = r;
        }
        switch (dst) {
        case 1:
            s->x = v;
            break;
        case 2:
            s->y = v;
            break;
        case 6:
            s->isr = v;
            break;
        case 7:
            s->osr = v;
            break;
        default:
            fprintf(stderr, "pio_sim: mov destination %u not modelled\n", dst);
            exit(2);
        }
        sim_advance_pc(s);
        break;
    }
    default:
        fprintf(stderr, "pio_sim: opcode %u not modelled\n", op);
        exit(2);
    }
    if (!stall) {
        s->delay = delay;
    }
    s->cycle++;
}

// Is the instruction at pc a "jmp pin" that is followed by "jmp x--, pc"?
static bool sim_count_loop(const pio_sim_t *s) {
    if (s->pc + 1u >= s->len) {
        return false;
    }
    const uint16_t a = s->prog[s->pc], b = s->prog[s->pc + 1u];
    return (a & 0xe0e0u) == 0x00c0u && (b & 0xe0e0u) == 0x0040u && (b & 0x1fu) == s->pc && !((a | b) & 0x1f00u);
}

// Runs to cycle `until`. Returns true if the program ran out of words on
// the way (it then waits at a pull to `until`).
static bool sim_run(pio_sim_t *s, uint64_t until) {
    while (s->cycle < until) {
        if (s->fast && !s->delay && s->x > 1 && sim_count_loop(s) && !sim_motor_off(s, s->cycle)) {
            // Skip whole iterations (2 cycles each) while the motor stays on.
            const uint64_t change = sim_motor_next(s, s->cycle);
            uint64_t k = s->x - 1u;
            const uint64_t room = (until - s->cycle) / 2u;
            if (k > room) {
                k = room;
            }
            if (change != UINT64_MAX) {
                const uint64_t safe = (change - s->cycle) / 2u;
                if (k > safe) {
                    k = safe;
                }
            }
            if (k) {
                s->x -= (uint32_t)k;
                s->cycle += 2u * k;
                continue;
            }
        }
        sim_step(s);
        if (s->stalled_pull && s->pulled == s->avail) {
            s->cycle = until;  // starved: time passes with the program waiting
            return true;
        }
    }
    return false;
}

#endif
