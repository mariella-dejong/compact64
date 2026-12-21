// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// A disk drive on CIA 2's serial bus, see cia_drive.h.

#include "cia_drive.h"

#include <math.h>
#include <string.h>

enum { D_BUSY, D_GAP, D_READY, D_SEND };

static uint32_t next_rnd(uint32_t *r) {
    uint32_t x = *r;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *r = x;
    return x;
}

// Cycles of padding a program can make (NOP: 2, BIT zp: 3): any but 1.
static uint8_t padded(int32_t n, int32_t min) {
    if (n < min) {
        n = min;
    }
    if (n == min + 1) {
        n++;
    }
    return (uint8_t)(n > 250 ? 250 : n);
}

void cia_drive_proto(uint32_t seed, float c64_cycle, float bus, cia_drive_proto_t *pr) {
    uint32_t r = (seed * 2654435761u) ^ 0x44524956u;
    r |= 1u;
    memset(pr, 0, sizeof(*pr));
    pr->poll = (uint8_t)(5u + next_rnd(&r) % 3u);
    pr->period = (uint8_t)(10u + next_rnd(&r) % 5u);
    pr->lead = (uint8_t)(1u + next_rnd(&r) % 4u);
    pr->gap = (uint8_t)(3u + next_rnd(&r) % 30u);
    pr->base = (uint8_t)(next_rnd(&r) & 7u);
    pr->space = pr->period;
    // The first read sees the lines as they are T_PS (0.3 us) before PHI2
    // rises, (first - 0.5) C64 cycles after the end of the ATN write's
    // cycle. ATN reaches the drive `bus` after that end, the drive sees it 0
    // to `poll` cycles later and puts the first pair on the bus `lead` cycles
    // after that: aim at the middle of what that jitter leaves of the pair,
    // less half the drift of the four reads against the drive's clock.
    const float drift = (float)pr->space * c64_cycle - (float)pr->period;
    const float mid = bus + (float)pr->lead + 0.5f * (float)(pr->poll + pr->period) - 1.5f * drift;
    int32_t first = (int32_t)lroundf((mid + 0.3f) / c64_cycle + 0.5f);
    pr->offset = next_rnd(&r) % 4u == 0;
    if (pr->offset) {
        first += (int32_t)(next_rnd(&r) % pr->period) - (int32_t)pr->period / 2;
    }
    pr->first = padded(first, 4);
    pr->ack = next_rnd(&r) & 1u;
    pr->ack_wait = padded((int32_t)(4u + next_rnd(&r) % 8u), 4);
    pr->nmi = next_rnd(&r) % 4u == 0;
    pr->nmi_latch = (uint8_t)(30u + next_rnd(&r) % 200u);
}

void cia_drive_init(cia_drive_t *d, const cia_drive_proto_t *pr, uint32_t seed, uint32_t t0, float period,
                    uint8_t c64) {
    memset(d, 0, sizeof(*d));
    d->pr = *pr;
    d->rng = (seed * 2246822519u) ^ 0x31353431u;
    d->rng |= 1u;
    d->t0 = t0;
    d->period = period;
    d->next = t0;
    d->c64 = d->c64_last = c64;
    d->own = CIA_BUS_DATA;
    d->state = D_BUSY;
    d->poll_ctr = (uint8_t)(next_rnd(&d->rng) % pr->poll);
    d->byte = (uint8_t)next_rnd(&d->rng);
    d->low = (uint8_t)((d->c64 | d->own) & (CIA_BUS_CLK | CIA_BUS_DATA));
}

void cia_drive_c64(cia_drive_t *d, uint32_t t, uint8_t pulls) {
    if (pulls == d->c64_last) {
        return;
    }
    if (d->q_n == CIA_DRIVE_QUEUE) {
        d->overflow++;
        return;
    }
    const unsigned i = (d->q_head + d->q_n++) % CIA_DRIVE_QUEUE;
    d->q_t[i] = t;
    d->q_v[i] = pulls;
    d->c64_last = pulls;
}

// One drive cycle at tick t.
static void step(cia_drive_t *d, uint32_t t) {
    const bool atn = d->c64 & CIA_BUS_ATN;
    const bool look = d->poll_ctr == 0;
    d->poll_ctr = (uint8_t)((d->poll_ctr + 1u) % d->pr.poll);
    switch (d->state) {
    case D_BUSY:
        if (look && !atn) {
            d->state = D_GAP;
            d->wait = d->pr.gap;
        }
        break;
    case D_GAP:
        if (--d->wait == 0) {
            d->own = 0;
            d->state = D_READY;
        }
        break;
    case D_READY:
        if (look && atn) {
            d->state = D_SEND;
            d->wait = d->pr.lead;
            d->pair = 0;
        }
        break;
    default:  // D_SEND
        if (--d->wait != 0) {
            break;
        }
        if (d->pair < 4) {
            const unsigned bits = (d->byte >> (2u * d->pair)) & 3u;
            d->own = (uint8_t)(((bits & 1u) ? 0u : CIA_BUS_CLK) | ((bits & 2u) ? 0u : CIA_BUS_DATA));
            if (d->pair == 0) {
                d->log[d->sent % CIA_DRIVE_LOG] = d->byte;
                d->log_t[d->sent % CIA_DRIVE_LOG] = t;
                d->sent++;
            }
            d->pair++;
            d->wait = d->pr.period;
        } else {
            d->own = CIA_BUS_DATA;
            d->state = D_BUSY;
            d->byte = (uint8_t)next_rnd(&d->rng);
        }
        break;
    }
}

static bool report(cia_drive_t *d, uint32_t tick, uint32_t *t, uint8_t *low) {
    const uint8_t l = (uint8_t)((d->c64 | d->own) & (CIA_BUS_CLK | CIA_BUS_DATA));
    if (l == d->low) {
        return false;
    }
    d->low = l;
    *t = tick;
    *low = l;
    return true;
}

bool cia_drive_next(cia_drive_t *d, uint32_t until, uint32_t *t, uint8_t *low) {
    for (;;) {
        // A change of the C64's at the drive's tick comes first: the drive
        // sees it in that cycle.
        if (d->q_n && (int32_t)(d->q_t[d->q_head] - d->next) <= 0) {
            const uint32_t tq = d->q_t[d->q_head];
            if ((int32_t)(tq - until) >= 0) {
                return false;
            }
            d->c64 = d->q_v[d->q_head];
            d->q_head = (d->q_head + 1u) % CIA_DRIVE_QUEUE;
            d->q_n--;
            if (report(d, tq, t, low)) {
                return true;
            }
            continue;
        }
        if ((int32_t)(d->next - until) >= 0) {
            return false;
        }
        const uint32_t tn = d->next;
        step(d, tn);
        d->k++;
        d->next = d->t0 + (uint32_t)llround((double)d->k * (double)d->period);
        if (report(d, tn, t, low)) {
            return true;
        }
    }
}
