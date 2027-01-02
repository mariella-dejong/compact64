// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See gcr1541.h.

#include "gcr1541.h"

#include <string.h>

// On the RP2350 all of this has to run from SRAM, as drive1541.c does.
#if defined(PICO_RP2350) || defined(ARDUINO_ARCH_RP2040) || defined(D1541_TARGET)
// No tables in flash for a switch, and no calls of memset() and memcpy().
#pragma GCC optimize("O2", "no-tree-switch-conversion", "no-tree-loop-distribute-patterns")
#define FAST(name) __attribute__((noinline, section(".time_critical." #name))) name
#define TABLE __attribute__((section(".data.gcr1541")))
#else
#define FAST(name) name
#define TABLE
#endif

// A sector on the track: sync, header, gap, sync, data block, and a gap up to
// the next one.
enum {
    SYNC_LEN = 5,
    HEAD_AT = SYNC_LEN,
    HEAD_LEN = 10,
    GAP_AT = HEAD_AT + HEAD_LEN,
    GAP_LEN = 9,
    DSYNC_AT = GAP_AT + GAP_LEN,
    DATA_AT = DSYNC_AT + SYNC_LEN,
    DATA_LEN = 325,
    TAIL_AT = DATA_AT + DATA_LEN,
};
#define GAP 0x55u
#define MARK_HEAD 0x08u
#define MARK_DATA 0x07u
// A data block that begins this many bytes after a header, or more, is not that
// header's: header, gap, sync and block take about 350.
#define HEAD_REACH 340u

static TABLE uint8_t code[16] = {0x0A, 0x0B, 0x12, 0x13, 0x0E, 0x0F, 0x16, 0x17,
                                 0x09, 0x19, 0x1A, 0x1B, 0x0D, 0x1D, 0x1E, 0x15};
static TABLE uint8_t decode[32] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x08, 0x00, 0x01, 0xFF, 0x0C, 0x04, 0x05,
    0xFF, 0xFF, 0x02, 0x03, 0xFF, 0x0F, 0x06, 0x07, 0xFF, 0x09, 0x0A, 0x0B, 0xFF, 0x0D, 0x0E, 0xFF};

void FAST(gcr_encode)(const uint8_t in[4], uint8_t out[5]) {
    const uint32_t a = (uint32_t)code[in[0] >> 4] << 15 | (uint32_t)code[in[0] & 15u] << 10 |
                       (uint32_t)code[in[1] >> 4] << 5 | code[in[1] & 15u];
    const uint32_t b = (uint32_t)code[in[2] >> 4] << 15 | (uint32_t)code[in[2] & 15u] << 10 |
                       (uint32_t)code[in[3] >> 4] << 5 | code[in[3] & 15u];
    out[0] = (uint8_t)(a >> 12);
    out[1] = (uint8_t)(a >> 4);
    out[2] = (uint8_t)(a << 4 | b >> 16);
    out[3] = (uint8_t)(b >> 8);
    out[4] = (uint8_t)b;
}

bool FAST(gcr_decode)(const uint8_t in[5], uint8_t out[4]) {
    const uint32_t a = (uint32_t)in[0] << 12 | (uint32_t)in[1] << 4 | in[2] >> 4;
    const uint32_t b = (uint32_t)(in[2] & 15u) << 16 | (uint32_t)in[3] << 8 | in[4];
    uint8_t bad = 0;
    for (unsigned i = 0; i < 4; i++) {
        const uint32_t ten = (i < 2 ? a : b) >> (i & 1u ? 0 : 10);
        const uint8_t hi = decode[ten >> 5 & 31u], lo = decode[ten & 31u];
        bad |= hi | lo;
        out[i] = (uint8_t)(hi << 4 | (lo & 15u));
    }
    return !(bad & 0x80u);
}

// ---- The track as the image has it ------------------------------------------------------

static inline unsigned zone_of(unsigned track) { return track <= 17 ? 3 : track <= 24 ? 2 : track <= 30 ? 1 : 0; }

static inline void sum_step(gcr_t *g) {
    for (unsigned i = 0; i < 4 && g->sum_words < 64; i++, g->sum_words++) {
        const uint8_t *const p = g->buf + 4u * g->sum_words;
        g->sum ^= (uint8_t)(p[0] ^ p[1] ^ p[2] ^ p[3]);
    }
}

static void FAST(enter_sector)(gcr_t *g) {
    const gcr_disk_t *const d = g->disk;
    g->buf = d->sector(d->ctx, g->track, g->sec);
    g->err = d->error ? d->error(d->ctx, g->track, g->sec) : 1;
    g->sum = 0;
    g->sum_words = 0;
    const uint8_t id1 = g->err == 11 ? (uint8_t)(g->id[0] ^ 0xFFu) : g->id[0], id2 = g->id[1];
    uint8_t h[8] = {MARK_HEAD, (uint8_t)(g->sec ^ g->track ^ id2 ^ id1), g->sec, g->track, id2, id1, 0x0F, 0x0F};
    if (g->err == 2) {
        h[0] = 0;  // no header
    } else if (g->err == 9) {
        h[1] ^= 0xFFu;
    }
    g->grp_n = 0xFF;
    gcr_encode(h, g->head);
    gcr_encode(h + 4, g->head + 5);
}

// Five bytes of the data block: group 0 to 64 of four bytes.
static void FAST(data_group)(gcr_t *g, unsigned n) {
    uint8_t b[4];
    const uint8_t *const d = g->buf;
    if (n == 0) {
        b[0] = g->err == 4 ? 0 : MARK_DATA;
        memcpy(b + 1, d, 3);
    } else if (n < 64) {
        memcpy(b, d + 4u * n - 1u, 4);
    } else {
        while (g->sum_words < 64) {
            sum_step(g);  // only if the head came in the middle of the block
        }
        b[0] = d[255];
        b[1] = g->err == 5 ? g->sum ^ 0xFFu : g->sum;
        b[2] = b[3] = 0;
    }
    gcr_encode(b, g->grp);
    g->grp_n = (uint8_t)n;
}

static inline uint8_t noise(gcr_t *g) {
    g->noise = g->noise * 1664525u + 1013904223u;
    return (uint8_t)(g->noise >> 24 & 0x7Fu);  // never a sync mark
}

static inline bool readable(const gcr_t *g) {
    const int d = (int)g->density - (int)g->zone;
    return g->track && d >= -1 && d <= 1;
}

// The byte at pos.
static uint8_t FAST(byte_here)(gcr_t *g) {
    if (g->touched && g->marks[g->pos / 32u] >> (g->pos % 32u) & 1u) {
        return g->raw[g->pos];
    }
    if (!g->buf) {
        return noise(g);
    }
    const unsigned off = g->off;
    if (off >= DATA_AT && off < TAIL_AT) {
        const unsigned i = off - DATA_AT, n = i / 5u, k = i - 5u * n;
        if (k == 0 || n != g->grp_n) {
            data_group(g, n);
        }
        return g->grp[k];
    }
    if (off < SYNC_LEN || (off >= DSYNC_AT && off < DATA_AT)) {
        return g->err == 3 ? GAP : 0xFF;  // 3: no sync mark
    }
    if (off < GAP_AT) {
        return g->head[off - HEAD_AT];
    }
    return GAP;
}

// To the next byte of the track.
static void FAST(advance)(gcr_t *g) {
    if (++g->pos == g->len) {
        g->pos = 0;
        g->sec = 0;
        g->off = 0;
    } else if (++g->off == g->sec_len && g->sec + 1u < g->sectors) {
        g->sec++;
        g->off = 0;
    } else {
        if (g->buf) {
            sum_step(g);
        }
        return;
    }
    if (g->track) {
        enter_sector(g);
    }
}

// The head is somewhere else, or on another disk: the same angle there.
static void FAST(settle)(gcr_t *g, uint32_t now) {
    const uint32_t old_pos = g->pos, old_len = g->len;
    const unsigned track = g->half / 2u;
    g->track = g->disk && !(g->half & 1u) && g->disk->sector(g->disk->ctx, track, 0) ? (uint8_t)track : 0;
    g->zone = (uint8_t)zone_of(track);
    static TABLE uint8_t per_zone[4] = {17, 18, 19, 21};
    static TABLE uint16_t len[4] = {6250, 6666, 7142, 7692};
    g->sectors = per_zone[g->zone];
    g->len = len[g->zone];
    g->sec_len = (uint16_t)(g->len / g->sectors);
    g->pos = old_len ? (uint16_t)(old_pos * g->len / old_len) : 0;
    g->sec = (uint8_t)(g->pos / g->sec_len);
    if (g->sec >= g->sectors) {
        g->sec = (uint8_t)(g->sectors - 1u);
    }
    g->off = (uint16_t)(g->pos - g->sec * g->sec_len);
    g->buf = NULL;
    if (g->touched) {
        for (unsigned i = 0; i < sizeof(g->marks) / sizeof(g->marks[0]); i++) {
            g->marks[i] = 0;
        }
        g->touched = false;
    }
    if (g->track) {
        enter_sector(g);
    }
    g->ones = 0;
    g->sync = false;
    g->w_n = -1;
    g->w_ffs = 0;
    g->own_heads = false;
    g->h_sec = 0xFF;
    g->t_byte = now;
}

// ---- Time ----------------------------------------------------------------------------------

// The byte at pos goes under the head at t_byte: what comes next?
static void FAST(begin_byte)(gcr_t *g) {
    const unsigned cycles = gcr_byte_cycles(g->writing || !g->track ? g->density : g->zone);
    g->edge = false;
    g->next = g->t_end = g->t_byte + cycles;
    if (g->writing) {
        return;
    }
    g->cur = readable(g) || (g->touched && !g->track) ? byte_here(g) : noise(g);
    // The sync signal comes with the tenth 1 bit in a row and goes with the
    // first 0 bit. A bit takes cycles / 8.
    unsigned bits = 0;
    if (g->cur == 0xFF) {
        if (!g->sync && g->ones + 8u >= 10u) {
            bits = g->ones < 10u ? 10u - g->ones : 1u;
        }
    } else if (g->sync) {
        bits = 1;
        while (g->cur << (bits - 1u) & 0x80u) {
            bits++;
        }
    }
    if (bits) {
        g->edge = true;
        g->next = g->t_byte + (bits * cycles + 7u) / 8u;
    }
}

static void FAST(stop_or_go)(gcr_t *g, uint32_t now) {
    g->t_byte = now;
    if (g->motor) {
        begin_byte(g);
    } else {
        g->sync = false;
        g->ones = 0;
        g->next = g->t_end = now + GCR_NEVER_CYCLES;
    }
}

// ---- Writing ---------------------------------------------------------------------------------

// Five more bytes of a block, written or read. Of what is read, only the headers
// matter.
static void FAST(block_group)(gcr_t *g, unsigned n) {
    uint8_t *const d = g->w_buf + 4u * n;
    if (!gcr_decode(g->w_grp, d)) {
        g->stats.bad_blocks += g->w_kind != 0 && g->writing;
        g->w_n = -1;
        return;
    }
    if (n == 0) {
        g->w_kind = d[0] == MARK_HEAD || d[0] == MARK_DATA ? d[0] : 0;
        if (!g->w_kind) {
            g->w_n = -1;
            return;
        }
        if (g->w_kind == MARK_HEAD) {
            g->own_heads |= g->writing;
            g->h_sec = 0xFF;  // until the rest of it is right
        } else if (!g->writing) {
            g->w_n = -1;
            return;
        }
        g->w_sum = 0;
        g->w_dsec = !g->own_heads ? g->sec : g->h_age < HEAD_REACH ? g->h_sec : 0xFF;
    }
    if (g->w_kind == MARK_HEAD) {
        if (n == 1) {
            if (d[-1] == g->track && d[-2] < g->sectors && (d[-1] ^ d[-2] ^ d[0] ^ d[1]) == d[-3]) {
                g->h_sec = d[-2];
                g->h_age = 0;
                if (g->writing) {
                    g->id[1] = d[0];
                    g->id[0] = d[1];
                }
            } else if (g->writing) {
                g->stats.bad_blocks++;
            }
            g->w_n = -1;
        }
        return;
    }
    g->w_sum ^= (uint8_t)(d[0] ^ d[1] ^ d[2] ^ d[3]);
    if (n == 64) {
        g->w_n = -1;
        g->h_sec = 0xFF;
        // The XOR of all: the mark, the data and its checksum, and the two
        // bytes after it.
        if ((uint8_t)(g->w_sum ^ MARK_DATA ^ d[2] ^ d[3]) == 0 && g->track && g->w_dsec != 0xFF) {
            g->disk->write_sector(g->disk->ctx, g->track, g->w_dsec, g->w_buf + 1);
            g->stats.written++;
        } else {
            g->stats.bad_blocks++;
        }
    }
}

// The next byte of the track, written or read: finds the blocks in it.
static void FAST(scan)(gcr_t *g, uint8_t v) {
    if (g->h_age < HEAD_REACH) {
        g->h_age++;
    }
    if (v == 0xFF) {
        // No GCR code has more than eight 1 bits in a row: two are a sync mark.
        if (++g->w_ffs >= 2) {
            g->w_n = -1;
            return;
        }
    } else {
        if (g->w_ffs >= 2) {
            g->w_n = 0;
            g->w_kind = 0;
        }
        g->w_ffs = 0;
    }
    if (g->w_n >= 0) {
        const unsigned n = (unsigned)g->w_n++, k = n % 5u;
        g->w_grp[k] = v;
        if (k == 4) {
            block_group(g, n / 5u);
        }
    }
}

static void FAST(written)(gcr_t *g, uint8_t v) {
    g->raw[g->pos] = v;
    g->marks[g->pos / 32u] |= 1u << (g->pos % 32u);
    g->touched = true;
    scan(g, v);
}

// ---- The caller's side ------------------------------------------------------------------------

unsigned FAST(gcr_event)(gcr_t *g, uint8_t out) {
    if (!g->motor) {
        g->next = g->t_end = g->next + GCR_NEVER_CYCLES;
        return 0;
    }
    if (g->edge) {
        g->edge = false;
        g->sync = !g->sync;
        g->next = g->t_end;
        return 0;
    }
    unsigned ev = 0;
    if (g->writing) {
        if (g->disk && g->disk->write_sector) {
            written(g, out);
        }
        ev = GCR_BYTE_READY;
    } else {
        if (!g->sync) {
            g->data = g->cur;
            ev = GCR_BYTE_READY;
        }
        if (g->own_heads) {
            scan(g, g->cur);
        }
        if (g->cur == 0xFF) {
            g->ones = g->ones < 8u ? (uint8_t)(g->ones + 8u) : 16u;
        } else {
            g->ones = 0;
            while (g->cur >> g->ones & 1u) {
                g->ones++;
            }
        }
    }
    g->t_byte = g->next;
    advance(g);
    begin_byte(g);
    return ev;
}

void gcr_init(gcr_t *g, uint32_t now) {
    memset(g, 0, sizeof(*g));
    g->half = 36;
    g->noise = 1;
    settle(g, now);
    stop_or_go(g, now);
}

void FAST(gcr_set_disk)(gcr_t *g, const gcr_disk_t *disk, uint32_t now) {
    g->disk = disk;
    if (disk) {
        g->id[0] = disk->id[0];
        g->id[1] = disk->id[1];
    }
    settle(g, now);
    stop_or_go(g, now);
}

void FAST(gcr_set_motor)(gcr_t *g, bool on, uint32_t now) {
    if (on != g->motor) {
        g->motor = on;
        stop_or_go(g, now);
    }
}

void FAST(gcr_set_head)(gcr_t *g, unsigned half, uint32_t now) {
    half = half < 2u ? 2u : half > GCR_MAX_HALF ? GCR_MAX_HALF : half;
    if (half != g->half) {
        g->half = (uint8_t)half;
        settle(g, now);
        stop_or_go(g, now);
    }
}

void FAST(gcr_set_density)(gcr_t *g, unsigned density, uint32_t now) {
    (void)now;
    g->density = density & 3u;  // from the next byte on
}

void FAST(gcr_set_writing)(gcr_t *g, bool on, uint32_t now) {
    if (on != g->writing) {
        g->writing = on;
        g->sync = false;
        g->ones = 0;
        g->w_n = -1;
        g->w_ffs = 0;
        stop_or_go(g, now);
    }
}
