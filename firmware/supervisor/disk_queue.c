// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See disk_queue.h. A sequence lock per sector.

#include "disk_queue.h"

#include <string.h>

// Core 1's part runs from RAM: it may be called while core 0 writes the flash.
#if defined(ARDUINO_ARCH_RP2040) || defined(PICO_ON_DEVICE)
#include "pico.h"
#define DISK_FAST(f) __not_in_flash_func(f)
#else
#define DISK_FAST(f) f
#endif

// The host test lets the other core run here.
#ifndef DISK_QUEUE_STEP
#define DISK_QUEUE_STEP() ((void)0)
#endif

#define GET(v) __atomic_load_n(&(v), __ATOMIC_RELAXED)
#define SET(v, x) __atomic_store_n(&(v), (x), __ATOMIC_RELAXED)

// How far stamp a is after b, below 0 if it is before.
static inline int after(uint16_t a, uint16_t b) { return (int16_t)(uint16_t)(a - b); }

void disk_queue_reset(disk_queue_t *q) {
    memset(q, 0, sizeof(*q));
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

// ---- Core 1 ----

bool DISK_FAST(disk_queue_far)(const disk_queue_t *q) {
    return (uint16_t)(q->seq - GET(q->done)) >= DISK_QUEUE_FAR;
}

bool DISK_FAST(disk_queue_empty)(const disk_queue_t *q) { return GET(q->done) == q->seq; }

bool DISK_FAST(disk_queue_put)(disk_queue_t *q, unsigned index, uint8_t *sector, const uint8_t *buf) {
    const uint16_t done = GET(q->done);
    uint16_t n = (uint16_t)(q->seq + 1u);
    n = n ? n : 1;
    if ((uint16_t)(n - done) > DISK_QUEUE_MAX) {
        return false;
    }
    const uint16_t old = q->stamp[q->sweep];
    if (old && after(old, done) <= 0) {
        SET(q->stamp[q->sweep], 0);
    }
    q->sweep = q->sweep + 1u < D64_MAX_SECTORS ? q->sweep + 1u : 0;
    SET(q->stamp[index], n);
    DISK_QUEUE_STEP();
    __atomic_thread_fence(__ATOMIC_RELEASE);  // the stamp before any of the bytes
    uint32_t *to = (uint32_t *)(void *)sector;
    // Written out, as the size optimization keeps a loop of single words, which takes
    // about twice as long. The compiler makes a plain load of each memcpy().
#define WORD(k) (memcpy(&w, buf + 4 * (k), 4), SET(to[k], w))
    for (const uint32_t *const end = to + 64; to != end; to += 8, buf += 32) {
        uint32_t w;
        WORD(0);
        WORD(1);
        WORD(2);
        WORD(3);
        DISK_QUEUE_STEP();
        WORD(4);
        WORD(5);
        WORD(6);
        WORD(7);
    }
#undef WORD
    DISK_QUEUE_STEP();
    __atomic_store_n(&q->seq, n, __ATOMIC_RELEASE);  // all of the bytes before seq
    return true;
}

// ---- Core 0 ----

bool disk_queue_any(const disk_queue_t *q) { return __atomic_load_n(&q->seq, __ATOMIC_ACQUIRE) != q->done; }

bool disk_queue_has(const disk_queue_t *q, unsigned index) {
    const uint16_t t = GET(q->stamp[index]);
    return t && after(t, q->done) > 0;
}

unsigned disk_queue_count(const disk_queue_t *q) {
    unsigned n = 0;
    for (unsigned i = 0; i < D64_MAX_SECTORS; i++) {
        n += disk_queue_has(q, i);
    }
    return n;
}

bool disk_queue_next(const disk_queue_t *q, unsigned *index, uint16_t *stamp) {
    const uint16_t last = __atomic_load_n(&q->seq, __ATOMIC_ACQUIRE);
    int best = after(last, q->done) + 1;
    bool found = false;
    DISK_QUEUE_STEP();
    for (unsigned i = 0; i < D64_MAX_SECTORS; i++) {
        const uint16_t t = GET(q->stamp[i]);
        const int d = after(t, q->done);
        if (t && d > 0 && d < best) {  // those after `last` are not complete
            best = d;
            *index = i;
            *stamp = t;
            found = true;
        }
        if (i % 256 == 100) {
            DISK_QUEUE_STEP();
        }
    }
    return found;
}

// True if the stamp was the same before and after.
static bool copy(const disk_queue_t *q, unsigned index, uint16_t stamp, const uint8_t *sector, uint8_t *buf) {
    const uint32_t *from = (const uint32_t *)(const void *)sector;
    for (unsigned i = 0; i < 64; i++) {
        const uint32_t w = GET(from[i]);
        memcpy(buf + 4 * i, &w, 4);
        if (i % 16 == 7) {
            DISK_QUEUE_STEP();
        }
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);  // the bytes before the second look
    DISK_QUEUE_STEP();
    return GET(q->stamp[index]) == stamp;
}

bool disk_queue_copy(const disk_queue_t *q, unsigned index, uint16_t stamp, const uint8_t *sector, uint8_t *buf) {
    return copy(q, index, stamp, sector, buf);
}

bool disk_queue_copy_now(const disk_queue_t *q, unsigned index, const uint8_t *sector, uint8_t *buf) {
    const uint16_t t = GET(q->stamp[index]);
    DISK_QUEUE_STEP();
    const uint16_t last = __atomic_load_n(&q->seq, __ATOMIC_ACQUIRE);
    return (!t || after(t, last) <= 0) && copy(q, index, t, sector, buf);
}

void disk_queue_done(disk_queue_t *q, uint16_t stamp) {
    __atomic_store_n(&q->done, stamp, __ATOMIC_RELEASE);
    DISK_QUEUE_STEP();
}
