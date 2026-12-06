// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Checks the cycles ahead (cia_ahead.h) as the bus loop (cia_bus.c) uses
// them: runs random accesses and inputs through the reference model
// (ref_cia.c, no fast paths), cycle by cycle, and through the model with
// cycles ahead, which in every cycle takes the cycle ahead (if
// cia_ahead_holds), or else drops them if the cycle is not as expected and
// steps the model as usual, and works out cycles ahead at random times. Like
// the bus loop, it also runs quiet stretches, in which only the counters
// move. After each cycle outside a stretch it compares the whole state, the
// register image the read driver would show and the outputs; in a stretch,
// the counters.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cia_ahead.h"

void ref_cia_init(cia_t *cia, cia_model_t model);
void ref_cia_reset(cia_t *cia);
uint8_t ref_cia_peek(const cia_t *cia, unsigned reg);
void ref_cia_read_effects(cia_t *cia, unsigned reg);
void ref_cia_write(cia_t *cia, unsigned reg, uint8_t value);
unsigned ref_cia_tod_tick(cia_t *cia);
void ref_cia_clock_full(cia_t *cia);
uint8_t ref_cia_pb_out(const cia_t *cia);

static uint32_t rng;

static uint32_t rnd(void) {
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

// Values that keep the timers, interrupts and the serial port busy, as in
// quiet.c, with now and then a longer latch for quiet stretches.
static uint8_t value_for(unsigned reg) {
    const uint32_t r = rnd();
    switch (reg) {
    case CIA_TALO:
    case CIA_TBLO:
        return (r & 3u) ? (uint8_t)((r >> 8) & 0x0Fu) : (uint8_t)(r >> 8);
    case CIA_TAHI:
    case CIA_TBHI:
        return (r & 7u) ? 0 : (uint8_t)((r >> 8) & 3u);
    case CIA_CRA:
    case CIA_CRB:
        return (uint8_t)(((r >> 8) & 0x7Fu) | ((r & 0x10u) ? 0x01 : 0) | ((r & 0x3E0u) ? 0 : 0x80));
    default:
        return (uint8_t)(r >> 8);
    }
}

static void strip(const cia_t *c, cia_t *out) {
    memcpy(out, c, sizeof(*out));
    out->quiet = 0;
    out->quiet_dec_a = 0;
    out->quiet_dec_b = 0;
}

static unsigned seed_now, cycle_now;

static int fail(const char *what) {
    printf("seed %u cycle %u: %s\n", seed_now, cycle_now, what);
    return 1;
}

// The state, image and outputs after a cycle; img: the image the bus loop
// would show (the precomputed one after a taken cycle).
static int compare(const cia_t *a, const uint32_t *img, const cia_t *ref) {
    cia_t sa, sb;
    strip(a, &sa);
    strip(ref, &sb);
    if (memcmp(&sa, &sb, sizeof(sa)) != 0) {
        return fail("state differs");
    }
    for (unsigned w = 0; w < 4; w++) {
        if (img[w] != cia_ahead_image_word(ref, w)) {
            return fail("image differs");
        }
    }
    for (unsigned r = 0; r < 16; r++) {
        if (((img[r >> 2] >> ((r & 3u) * 8)) & 0xFFu) != ref_cia_peek(ref, r)) {
            return fail("image is not what the reference reads");
        }
    }
    if (cia_irq(a) != ref->irq_pin || cia_pb_out(a) != ref_cia_pb_out(ref) || a->pc != ref->pc) {
        return fail("outputs differ");
    }
    return 0;
}

int main(int argc, char **argv) {
    const unsigned seeds = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 400;
    const unsigned n = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 20000;
    unsigned long total = 0, taken = 0, dropped = 0, worked = 0, stretched = 0, stretch_taken = 0;
    int failed = 0;
    static cia_ahead_t ah;
    for (unsigned seed = 1; seed <= seeds && !failed; seed++) {
        seed_now = seed;
        rng = seed * 2654435761u | 1u;
        // Per seed: how busy the bus is, how often inputs move, how often the
        // loop has time to work out cycles ahead, and how often it stretches.
        const uint32_t access_in = 2u + (rnd() % 64u);
        const uint32_t edge_in = 4u + (rnd() % 400u);
        const uint32_t pins_in = 8u + (rnd() % 200u);
        const uint32_t extend_pct = rnd() % 101u;
        const uint32_t stretch_pct = rnd() % 101u;
        const cia_model_t model = (seed & 1) ? CIA_MODEL_6526 : CIA_MODEL_8521;
        cia_t ref, cia;
        ref_cia_init(&ref, model);
        cia_init(&cia, model);
        cia_ahead_init(&ah);
        uint32_t img[4];
        for (unsigned w = 0; w < 4; w++) {
            img[w] = cia_ahead_image_word(&cia, w);
        }
        bool cnt = true, flag = true;
        // Quiet stretch, as in cia_bus.c: counters (word 1), decrement and
        // cycles left.
        bool stretch = false;
        uint32_t st_w1 = 0, st_dec = 0, st_q = 0;
        for (unsigned c = 0; c < n && !failed; c++) {
            cycle_now = c;
            total++;
            if (rnd() % edge_in == 0) {
                cnt = !cnt;
            }
            flag = rnd() % edge_in != 0;
            const bool sp = rnd() & 1u;
            const bool access = rnd() % access_in == 0;
            const unsigned reg = rnd() & 0xFu;
            const bool read = rnd() & 1u;
            const uint8_t value = value_for(reg);
            const bool tod = rnd() % (edge_in * 4u) == 0;
            const bool pins = rnd() % pins_in == 0;
            const uint8_t pa = (uint8_t)rnd(), pb = (uint8_t)rnd();
            const bool reset = rnd() % 50000u == 0;

            // The reference, cycle by cycle.
            if (reset) {
                ref_cia_reset(&ref);
            } else {
                ref.cnt_in = cnt;
                ref.flag_in = flag;
                ref.sp_in = sp;
                if (access) {
                    if (read) {
                        ref_cia_read_effects(&ref, reg);
                    } else {
                        ref_cia_write(&ref, reg, value);
                    }
                }
                if (tod) {
                    ref_cia_tod_tick(&ref);
                }
                ref_cia_clock_full(&ref);
                if (pins) {
                    ref.pa_pins = pa;
                    ref.pb_pins = pb;
                }
            }

            cia_t *const cur = &cia;
            if (stretch) {
                const cia_t *last = cur;
                if (!reset && !access && !tod && !pins && cnt == last->cnt_prev && flag == last->flag_prev &&
                    st_q) {
                    st_q--;
                    st_w1 -= st_dec;
                    stretched++;
                    if (st_w1 != cia_ahead_image_word(&ref, 1) || cia_irq(last) != ref.irq_pin) {
                        failed = fail("stretch differs");
                    }
                    if (rnd() % 100u < extend_pct) {
                        worked += cia_ahead_extend(&ah, cur);
                    }
                    continue;
                }
                cur->ta.counter = (uint16_t)st_w1;
                cur->tb.counter = (uint16_t)(st_w1 >> 16);
                cur->quiet = (uint16_t)st_q;
                img[1] = st_w1;
                stretch = false;
                stretch_taken += !reset && cia_ahead_holds(&ah, cur, access, read, reg, tod, cnt, flag);
            }

            if (reset) {
                cia_reset(cur);
                cia_ahead_drop(&ah);
                for (unsigned w = 0; w < 4; w++) {
                    img[w] = cia_ahead_image_word(cur, w);
                }
                failed |= compare(cur, img, &ref);
                continue;
            }

            bool quiet_pass = false;
            if (cia_ahead_holds(&ah, cur, access, read, reg, tod, cnt, flag)) {
                // As the bus loop: the image from the cycle ahead (word 0
                // again if the pins changed), then the copy.
                const uint32_t *aimg;
                cia_t *next = cia_ahead_take(&ah, sp, &aimg);
                taken++;
                memcpy(img, aimg, sizeof(img));
                if (pins) {
                    next->pa_pins = pa;
                    next->pb_pins = pb;
                    img[0] = cia_ahead_image_word(next, 0);
                    cia_ahead_set_pins(&ah, next);
                }
                cia_ahead_copy(cur, next);
            } else {
                if (ah.n && !cia_ahead_expected(cur, access, read, reg, tod, cnt, flag)) {
                    dropped++;
                    cia_ahead_drop(&ah);
                }
                cur->cnt_in = cnt;
                cur->flag_in = flag;
                cur->sp_in = sp;
                if (access) {
                    if (read) {
                        cia_read_effects(cur, reg);
                    } else {
                        cia_write(cur, reg, value);
                    }
                }
                if (tod) {
                    cia_tod_tick(cur);
                }
                if (cia_clock_quiet(cur)) {
                    quiet_pass = !access;
                } else {
                    cia_clock_full(cur);
                }
                if (pins) {
                    cur->pa_pins = pa;
                    cur->pb_pins = pb;
                    cia_ahead_set_pins(&ah, cur);
                }
                for (unsigned w = 0; w < 4; w++) {
                    img[w] = cia_ahead_image_word(cur, w);
                }
            }
            failed |= compare(cur, img, &ref);

            if (rnd() % 100u < extend_pct) {
                worked += cia_ahead_extend(&ah, cur);
            }
            // A quiet pass with ~IRQ and ~PC settled may start a stretch.
            if (quiet_pass && !pins && cur->quiet && !cur->pc && !cur->pc_next && !cur->irq_pipe &&
                cur->irq_pin == cur->irq_out && cur->irq_prev == cur->irq_out && rnd() % 100u < stretch_pct) {
                stretch = true;
                st_w1 = img[1];
                st_dec = cur->quiet_dec_a | ((uint32_t)cur->quiet_dec_b << 16);
                st_q = cur->quiet;
            }
        }
    }
    printf("ahead: %lu cycles, %lu taken ahead (%lu at a stretch's end), %lu in stretches, %lu worked out, "
           "%lu times dropped\n",
           total, taken, stretch_taken, stretched, worked, dropped);
    printf(failed ? "ahead: FAIL\n" : "ahead: all cycles match the reference\n");
    return failed;
}
