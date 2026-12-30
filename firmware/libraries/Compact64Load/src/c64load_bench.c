// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Times a commit on the bench, see c64load_bench.h.

#include "c64load_bench.h"

#include <string.h>

#define BASE 0x0801u
#define LEN (0x10000u - BASE)
#define SESSION 0xBEu

static void poke(const c64load_t *t, uint16_t a, uint8_t v) {
    t->cfg.poke(t->cfg.ctx, a, v);
}

static void start(c64load_t *t, uint32_t now) {
    poke(t, 0xCC, 1);  // the cursor off: not at READY
    const uint8_t begin[7] = {C64LOAD_CMD_BEGIN,   SESSION,        (uint8_t)BASE,        (uint8_t)(BASE >> 8),
                              (uint8_t)(LEN & 0xFF), (uint8_t)(LEN >> 8), (uint8_t)(LEN >> 16)};
    c64load_block(t, C64LOAD_REG_CMD, begin, sizeof(begin), now);
    uint32_t crc32 = 0;
    for (uint32_t off = 0; off < LEN; off += C64LOAD_CHUNK) {
        static uint8_t b[3 + C64LOAD_CHUNK + 2];
        const uint32_t n = LEN - off < C64LOAD_CHUNK ? LEN - off : C64LOAD_CHUNK;
        const uint32_t seq = off / C64LOAD_CHUNK;
        b[0] = (uint8_t)seq;
        b[1] = (uint8_t)(seq >> 8);
        b[2] = (uint8_t)n;
        for (uint32_t i = 0; i < n; i++) {
            b[3 + i] = t->cfg.peek(t->cfg.ctx, (uint16_t)(BASE + off + i));
        }
        crc32 = c64load_crc32(crc32, &b[3], n);
        const uint16_t crc = c64load_crc16(0xFFFFu, b, 3u + n);
        b[3 + n] = (uint8_t)crc;
        b[4 + n] = (uint8_t)(crc >> 8);
        c64load_block(t, C64LOAD_REG_DATA, b, 5u + n, now);
    }
    const uint8_t commit[9] = {C64LOAD_CMD_COMMIT, SESSION, C64LOAD_MODE_BASIC, 0, 0, (uint8_t)crc32,
                               (uint8_t)(crc32 >> 8), (uint8_t)(crc32 >> 16), (uint8_t)(crc32 >> 24)};
    c64load_block(t, C64LOAD_REG_CMD, commit, sizeof(commit), now);
}

// What c64load_ready_now() and the commit look at.
static void ready_screen(const c64load_t *t) {
    static const uint8_t text[6] = {0x12, 0x05, 0x01, 0x04, 0x19, 0x2E};
    for (unsigned i = 0; i < sizeof(text); i++) {
        poke(t, (uint16_t)(0x0400u + i), text[i]);
    }
    poke(t, 0x2B, (uint8_t)BASE);  // TXTTAB
    poke(t, 0x2C, (uint8_t)(BASE >> 8));
    poke(t, 0x0288, 0x04);  // the screen at $0400
    poke(t, 0xD6, 1);       // the cursor on row 1, column 0
    poke(t, 0xD3, 0);
    poke(t, 0xC6, 0);       // no keys
    poke(t, 0xCC, 0);       // the cursor blinks
}

bool c64load_bench_step(c64load_bench_t *b, c64load_t *t, uint32_t now) {
    if (!b->running) {
        start(t, now);
        b->running = true;
        b->ready = false;
        return false;
    }
    if (t->state == C64LOAD_WAITING) {
        if (!b->ready && t->was_not_ready) {
            ready_screen(t);
            b->ready = true;
        }
        return false;
    }
    b->running = false;
    if (t->state == C64LOAD_COMMITTED) {
        b->done++;
    } else {
        b->failed++;
    }
    return true;
}
