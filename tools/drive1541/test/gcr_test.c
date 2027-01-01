// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of gcr1541.c: a small "DOS" in C reads, writes and formats through
// the head, and a plainly built track is the reference for every byte.

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk1541.h"

static unsigned checks, failures;
#define CHECK(c, ...) check((c) != 0, __LINE__, __VA_ARGS__)
static void check(bool ok, int line, const char *fmt, ...) {
    checks++;
    if (!ok && ++failures <= 30) {
        va_list ap;
        va_start(ap, fmt);
        printf("  FAIL line %d: ", line);
        vprintf(fmt, ap);
        printf("\n");
        va_end(ap);
    }
}

// ---- The image -----------------------------------------------------------------------------

static uint8_t img[36][21][256], errors[36][21];
static unsigned writes, last_track, last_sector;

static unsigned count(unsigned t) { return t <= 17 ? 21 : t <= 24 ? 19 : t <= 30 ? 18 : 17; }
static unsigned zone(unsigned t) { return t <= 17 ? 3 : t <= 24 ? 2 : t <= 30 ? 1 : 0; }

static const uint8_t *get(void *ctx, unsigned t, unsigned s) {
    (void)ctx;
    return t >= 1 && t <= 35 && s < count(t) ? img[t][s] : NULL;
}
static void put(void *ctx, unsigned t, unsigned s, const uint8_t *b) {
    (void)ctx;
    CHECK(t >= 1 && t <= 35 && s < count(t), "write to %u/%u", t, s);
    memcpy(img[t][s], b, 256);
    writes++;
    last_track = t;
    last_sector = s;
}
static uint8_t err(void *ctx, unsigned t, unsigned s) {
    (void)ctx;
    return errors[t][s];
}
static gcr_disk_t disk = {NULL, get, put, err, {'A', 'B'}};

static gcr_t g;
static uint32_t now;

// The next byte as the DOS sees it with BVC *, or -1 after `limit` cycles.
static int next_byte(uint8_t out, unsigned limit) {
    for (const uint32_t end = now + limit; now != end;) {
        now++;
        if (now == g.next && (gcr_event(&g, out) & GCR_BYTE_READY)) {
            return g.data;
        }
    }
    return -1;
}
// The first byte after the next sync mark, or -1.
static int after_sync(unsigned limit) {
    const uint32_t end = now + limit;
    bool seen = false;
    while (now != end) {
        now++;
        if (now == g.next) {
            gcr_event(&g, 0x55);
        }
        if (g.sync) {
            seen = true;
        } else if (seen) {
            return next_byte(0x55, 40);
        }
    }
    return -1;
}
static bool group(uint8_t out[4], int first) {
    uint8_t in[5];
    for (unsigned i = 0; i < 5; i++) {
        const int v = i == 0 && first >= 0 ? first : next_byte(0x55, 40);
        if (v < 0) {
            return false;
        }
        in[i] = (uint8_t)v;
    }
    return gcr_decode(in, out);
}

// DOS error numbers, 0: fine.
static int find_header(unsigned t, unsigned s, const uint8_t id[2]) {
    bool sync = false, mismatch = false, bad = false;
    for (unsigned n = 0; n < 90; n++) {
        const int first = after_sync(20000);
        if (first < 0) {
            return sync ? 20 : 21;
        }
        sync = true;
        uint8_t h[8];
        if (!group(h, first) || h[0] != 8 || !group(h + 4, -1)) {
            continue;
        }
        if ((h[1] ^ h[2] ^ h[3] ^ h[4] ^ h[5]) != 0) {
            bad = true;
            continue;
        }
        if (h[2] == s && h[3] == t) {
            if (h[5] == id[0] && h[4] == id[1]) {
                return 0;
            }
            mismatch = true;
        }
    }
    return mismatch ? 29 : bad ? 27 : 20;
}
static int read_block(uint8_t out[256]) {
    uint8_t b[260];
    const int first = after_sync(20000);
    for (unsigned i = 0; i < 65; i++) {
        if (!group(b + 4 * i, i ? -1 : first)) {
            return 24;
        }
    }
    uint8_t sum = 0;
    for (unsigned i = 1; i <= 257; i++) {
        sum ^= b[i];
    }
    memcpy(out, b + 1, 256);
    return b[0] != 7 ? 22 : sum ? 23 : 0;
}
static int read_sector(unsigned t, unsigned s, uint8_t out[256]) {
    const int e = find_header(t, s, disk.id);
    return e ? e : read_block(out);
}

static void out_block(const uint8_t d[256], uint8_t spoil) {
    uint8_t b[260] = {7}, o[5];
    memcpy(b + 1, d, 256);
    for (unsigned i = 0; i < 256; i++) {
        b[257] ^= d[i];
    }
    b[257] ^= spoil;
    for (unsigned i = 0; i < 5; i++) {
        next_byte(0xFF, 40);
    }
    for (unsigned i = 0; i < 65; i++) {
        gcr_encode(b + 4 * i, o);
        for (unsigned k = 0; k < 5; k++) {
            next_byte(o[k], 40);
        }
    }
}
// As the DOS: after the header, the gap, then sync and data. `skip`: of the gap.
static void write_block(const uint8_t d[256], unsigned skip, uint8_t spoil) {
    for (unsigned i = 0; i < skip; i++) {
        next_byte(0x55, 40);
    }
    gcr_set_writing(&g, true, now);
    out_block(d, spoil);
    gcr_set_writing(&g, false, now);
}

static void fill(void) {
    for (unsigned t = 1; t <= 35; t++) {
        for (unsigned s = 0; s < 21; s++) {
            errors[t][s] = 1;
            for (unsigned i = 0; i < 256; i++) {
                img[t][s][i] = (uint8_t)(rand() >> 4);
            }
        }
    }
    memset(img[5][3], 0xFF, 256);
    memset(img[5][4], 0x00, 256);
}
static void go(unsigned t) {
    gcr_set_density(&g, zone(t), now);
    gcr_set_head(&g, 2 * t, now);
}
static void start(void) {
    fill();
    disk.id[0] = 'A';
    disk.id[1] = 'B';
    disk.write_sector = put;
    gcr_init(&g, now);
    gcr_set_disk(&g, &disk, now);
    gcr_set_motor(&g, true, now);
}

// ---- The tests ---------------------------------------------------------------------------------

static void test_code(void) {
    for (unsigned v = 0; v < 65536; v++) {
        const uint8_t in[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)~v, (uint8_t)(v * 7u)};
        uint8_t o[5], back[4];
        gcr_encode(in, o);
        CHECK(gcr_decode(o, back) && !memcmp(in, back, 4), "%04x", v);
    }
    uint8_t o[5];
    gcr_encode((const uint8_t[4]){0x08, 0x00, 0x00, 0x00}, o);
    CHECK(o[0] == 0x52, "a header begins with $52: %02x", o[0]);
    gcr_encode((const uint8_t[4]){0x07, 0x00, 0x00, 0x00}, o);
    CHECK(o[0] == 0x55, "a data block begins with $55: %02x", o[0]);
    CHECK(!gcr_decode((const uint8_t[5]){0, 0, 0, 0, 0}, o), "no code");
}

static void test_read(void) {
    start();
    uint8_t b[256];
    for (unsigned t = 1; t <= 35; t++) {
        go(t);
        for (unsigned n = 0; n < count(t); n++) {
            const unsigned s = n * 10 % count(t);
            const int e = read_sector(t, s, b);
            CHECK(!e && !memcmp(b, img[t][s], 256), "%u/%u: %d", t, s, e);
        }
        // One turn is 200 ms, 300 rpm.
        find_header(t, 0, disk.id);
        const uint32_t t0 = now;
        find_header(t, 0, disk.id);
        CHECK(now - t0 > 199900 && now - t0 <= 200000, "track %u: a turn takes %u cycles", t, now - t0);
    }
}

// The whole track, built at once.
static unsigned reference(unsigned t, uint8_t *o) {
    static const unsigned len[4] = {6250, 6666, 7142, 7692};
    const unsigned all = len[zone(t)], each = all / count(t);
    memset(o, 0x55, all);
    for (unsigned s = 0; s < count(t); s++) {
        uint8_t *p = o + s * each;
        memset(p, 0xFF, 5);
        const uint8_t h[8] = {8, (uint8_t)(s ^ t ^ 'A' ^ 'B'), (uint8_t)s, (uint8_t)t, 'B', 'A', 15, 15};
        gcr_encode(h, p + 5);
        gcr_encode(h + 4, p + 10);
        memset(p + 24, 0xFF, 5);
        uint8_t b[260] = {7};
        memcpy(b + 1, img[t][s], 256);
        for (unsigned i = 0; i < 256; i++) {
            b[257] ^= img[t][s][i];
        }
        for (unsigned i = 0; i < 65; i++) {
            gcr_encode(b + 4 * i, p + 29 + 5 * i);
        }
    }
    return all;
}

static void test_reference(void) {
    start();
    static uint8_t ref[8000];
    for (unsigned round = 0; round < 400; round++) {
        const unsigned t = 1 + (unsigned)rand() % 35;
        go(t);
        for (unsigned i = (unsigned)rand() % 3000; i; i--) {
            next_byte(0x55, 40);
        }
        go(t % 35 + 1);  // the head starts anew, with no bits before it
        go(t);
        const unsigned len = reference(t, ref), cycles = gcr_byte_cycles(zone(t));
        unsigned pos = g.pos;
        CHECK(pos < len, "position %u", pos);
        // Bytes without a sync mark, and the sync signal, at their times.
        unsigned ones = 0;
        bool sync = false;
        uint32_t at = now;
        for (unsigned n = 0; n < 1500; n++, pos = (pos + 1) % len, at += cycles) {
            uint32_t edge = 0;
            for (unsigned k = 0; k < 8; k++) {
                const bool one = ref[pos] << k & 0x80;
                ones = one ? ones + 1 : 0;
                if (!sync == (ones >= 10) && !edge && (sync ? !one : ones >= 10)) {
                    edge = at + ((k + 1) * cycles + 7) / 8;
                    sync = !sync;
                }
            }
            for (unsigned c = 0; c < cycles; c++) {
                now++;
                const bool was = g.sync;
                const unsigned ev = now == g.next ? gcr_event(&g, 0x55) : 0;
                if (g.sync != was) {
                    CHECK(now == edge, "track %u byte %u: edge %u cycles off", t, pos, now - edge);
                    edge = 0;
                }
                if (now == at + cycles) {
                    CHECK((ev & GCR_BYTE_READY) == (sync ? 0 : GCR_BYTE_READY), "track %u byte %u: ready %u", t, pos, ev);
                    CHECK(sync || g.data == ref[pos], "track %u byte %u: %02x, not %02x", t, pos, g.data, ref[pos]);
                } else {
                    CHECK(!ev, "track %u byte %u: a byte at the wrong time", t, pos);
                }
            }
            CHECK(!edge, "track %u byte %u: no edge", t, pos);
        }
    }
}

static void test_write(void) {
    start();
    static uint8_t want[36][21][256];
    uint8_t d[256], b[256];
    writes = 0;
    for (unsigned n = 0; n < 600; n++) {
        const unsigned t = 1 + (unsigned)rand() % 35, s = (unsigned)rand() % count(t), skip = 6 + (unsigned)rand() % 6;
        for (unsigned i = 0; i < 256; i++) {
            d[i] = n % 7 == 0 ? 0xFF : (uint8_t)(rand() >> 4);
        }
        go(t);
        memcpy(want, img, sizeof(want));
        memcpy(want[t][s], d, 256);
        CHECK(!find_header(t, s, disk.id), "header %u/%u", t, s);
        write_block(d, skip, 0);
        CHECK(writes == n + 1 && last_track == t && last_sector == s, "written to %u/%u, not %u/%u (%u)", last_track,
              last_sector, t, s, writes);
        CHECK(!memcmp(want, img, sizeof(want)), "the image after %u/%u", t, s);
        // The next sector in the same turn, then the written one.
        const unsigned next = (s + 1) % count(t);
        int e = read_sector(t, next, b);
        CHECK(!e && !memcmp(b, img[t][next], 256), "the next sector, %u/%u: %d", t, next, e);
        e = read_sector(t, s, b);
        CHECK(!e && !memcmp(b, d, 256), "%u/%u back: %d", t, s, e);
    }
    // A wrong checksum and a block that is cut off do not reach the image.
    memcpy(want, img, sizeof(want));
    go(9);
    CHECK(!find_header(9, 4, disk.id), "header");
    write_block(d, 9, 1);
    CHECK(read_sector(9, 4, b) == 23, "its checksum is wrong on the track");
    CHECK(!find_header(9, 7, disk.id), "header");
    for (unsigned i = 0; i < 9; i++) {
        next_byte(0x55, 40);
    }
    gcr_set_writing(&g, true, now);
    for (unsigned i = 0; i < 103; i++) {
        next_byte(i < 5 ? 0xFF : 0x55, 40);
    }
    gcr_set_writing(&g, false, now);
    CHECK(read_sector(9, 7, b) != 0, "a block that is cut off is not readable");
    CHECK(writes == 600 && !memcmp(want, img, sizeof(want)), "the image is as it was");
    // Write protected.
    disk.write_sector = NULL;
    go(3);
    CHECK(!find_header(3, 1, disk.id), "header");
    write_block(d, 9, 0);
    CHECK(!read_sector(3, 1, b) && !memcmp(b, img[3][1], 256) && !memcmp(want, img, sizeof(want)), "write protected");
}

// What the DOS's N: does with a track: patterns that are measured, then headers
// and data with a new ID.
static void test_format(void) {
    start();
    for (unsigned t = 1; t <= 35; t++) {
        go(t);
        gcr_set_writing(&g, true, now);
        for (unsigned i = 0; i < 9000; i++) {
            next_byte(0x55, 40);
        }
        for (unsigned i = 0; i < 2500; i++) {
            next_byte(0xFF, 40);
        }
        gcr_set_writing(&g, false, now);
        uint32_t on = 0, off = 0;
        while (g.sync || off == 0) {  // to the end of a mark
            now++;
            if (now == g.next) {
                gcr_event(&g, 0x55);
            }
            off += g.sync;
        }
        for (off = 0; !g.sync; off++) {
            now++;
            if (now == g.next) {
                gcr_event(&g, 0x55);
            }
        }
        for (; g.sync; on++) {
            now++;
            if (now == g.next) {
                gcr_event(&g, 0x55);
            }
        }
        const unsigned c = gcr_byte_cycles(zone(t));
        CHECK(on / c >= 2498 && on / c <= 2500, "track %u: %u bytes of sync", t, on / c);
        CHECK(on + off == g.len * c, "track %u: a turn of %u", t, on + off);

        static uint8_t zero[256];
        gcr_set_writing(&g, true, now);
        for (unsigned s = 0; s < count(t); s++) {
            const uint8_t h[8] = {8, (uint8_t)(s ^ t ^ 'X' ^ 'Y'), (uint8_t)s, (uint8_t)t, 'Y', 'X', 15, 15};
            uint8_t o[10];
            gcr_encode(h, o);
            gcr_encode(h + 4, o + 5);
            for (unsigned i = 0; i < 5; i++) {
                next_byte(0xFF, 40);
            }
            for (unsigned i = 0; i < 10; i++) {
                next_byte(o[i], 40);
            }
            for (unsigned i = 0; i < 9; i++) {
                next_byte(0x55, 40);
            }
            out_block(zero, 0);
            for (unsigned i = 0; i < 8; i++) {
                next_byte(0x55, 40);
            }
        }
        gcr_set_writing(&g, false, now);
        disk.id[0] = 'X';
        disk.id[1] = 'Y';
        uint8_t b[256];
        for (unsigned s = 0; s < count(t); s++) {
            CHECK(!memcmp(img[t][s], zero, 256), "%u/%u is empty in the image", t, s);
            const int e = read_sector(t, s, b);
            CHECK(!e && !memcmp(b, zero, 256), "%u/%u: %d", t, s, e);
        }
        go(t == 35 ? 1 : t + 1);
        go(t);
        CHECK(!read_sector(t, 2, b), "track %u after the head was away", t);
        disk.id[0] = 'A';
        disk.id[1] = 'B';
    }
}

static void test_bad(void) {
    start();
    uint8_t b[256];
    static const struct {
        uint8_t code;
        int dos;
    } codes[] = {{2, 20}, {4, 22}, {5, 23}, {9, 27}, {11, 29}};
    for (unsigned i = 0; i < 5; i++) {
        errors[20][6] = codes[i].code;
        go(20);
        go(21);
        go(20);
        const int e = read_sector(20, 6, b);
        CHECK(e == codes[i].dos, "code %u: %d, not %d", codes[i].code, e, codes[i].dos);
        CHECK(!read_sector(20, 7, b) && !memcmp(b, img[20][7], 256), "its neighbour");
    }
    memset(errors[20], 3, 21);
    go(21);
    go(20);
    CHECK(read_sector(20, 6, b) == 21, "no sync mark on the track");
    memset(errors[20], 1, 21);

    gcr_set_head(&g, 41, now);
    CHECK(read_sector(20, 6, b) == 21, "between two tracks");
    gcr_set_head(&g, 72, now);
    CHECK(read_sector(36, 0, b) == 21, "track 36 of an image with 35");
    go(20);
    for (unsigned d = 0; d < 4; d++) {
        gcr_set_density(&g, d, now);
        const int e = read_sector(20, 6, b);
        CHECK(e == (d == 0 ? 21 : 0), "track 20 at density %u: %d", d, e);
    }
    go(20);
    gcr_set_motor(&g, false, now);
    CHECK(next_byte(0x55, 300000) == -1 && !g.sync, "no bytes with the motor off");
    gcr_set_motor(&g, true, now);
    CHECK(!read_sector(20, 6, b), "and again with the motor on");
}

// Without a disk the drive's electronics count bytes all the same. The DOS waits
// for them with BVC and no time-out, also when it formats.
static void test_no_disk(void) {
    start();
    uint8_t b[256];
    go(20);
    gcr_set_disk(&g, NULL, now);
    for (unsigned d = 0; d < 4; d++) {
        gcr_set_density(&g, d, now);
        next_byte(0x55, 40);
        for (unsigned w = 0; w < 2; w++) {
            gcr_set_writing(&g, w, now);
            const uint32_t from = now;
            for (unsigned i = 0; i < 10000; i++) {
                const int v = next_byte(0xFF, 40);
                CHECK(v >= 0 && !g.sync, "byte %u without a disk, density %u, writing %u: %d", i, d, w, v);
            }
            CHECK(now - from == 10000 * gcr_byte_cycles(d), "their time: %u", now - from);
        }
        gcr_set_writing(&g, false, now);
    }
    next_byte(0x55, 9);  // in the middle of a byte
    gcr_set_disk(&g, &disk, now);
    CHECK(next_byte(0x55, 40) >= 0, "the first byte of a new disk");
    go(21);
    go(20);
    CHECK(!read_sector(20, 6, b) && !memcmp(b, img[20][6], 256), "a sector of it");
    gcr_set_disk(&g, NULL, now);
    gcr_set_motor(&g, false, now);
    CHECK(next_byte(0x55, 300000) == -1 && !g.sync, "no bytes with the motor off");
}

// Erases the track, then headers and empty blocks from where the head is, the sectors
// `step` apart, with `tail` bytes behind each.
static void format(unsigned t, unsigned step, unsigned tail) {
    static const uint8_t zero[256];
    gcr_set_writing(&g, true, now);
    for (unsigned i = 0; i < g.len; i++) {
        next_byte(0x55, 40);
    }
    for (unsigned i = 0, s = 0; i < count(t); i++, s = (s + step) % count(t)) {
        const uint8_t h[8] = {8, (uint8_t)(s ^ t ^ 'A' ^ 'B'), (uint8_t)s, (uint8_t)t, 'B', 'A', 15, 15};
        uint8_t o[10];
        gcr_encode(h, o);
        gcr_encode(h + 4, o + 5);
        for (unsigned k = 0; k < 5; k++) {
            next_byte(0xFF, 40);
        }
        for (unsigned k = 0; k < 19; k++) {
            next_byte(k < 10 ? o[k] : 0x55, 40);
        }
        out_block(zero, 0);
        for (unsigned k = 0; k < tail; k++) {
            next_byte(0x55, 40);
        }
    }
    gcr_set_writing(&g, false, now);
}

// Single sectors on a track that the drive has just formatted: they are not where
// the image has them, and have to go to the right place in it all the same.
static void test_write_after_format(void) {
    start();
    static uint8_t want[36][21][256];
    uint8_t d[256], b[256];
    for (unsigned n = 0; n < 60; n++) {
        const unsigned t = n < 20 ? 18 : 1 + (unsigned)rand() % 35;
        go(t == 1 ? 2 : t - 1);
        go(t);
        for (unsigned i = (unsigned)rand() % 7000; i > 0; i--) {
            next_byte(0x55, 40);
        }
        format(t, n % 3 ? 1 : count(t) == 18 ? 5 : 2, 3 + n % 6);
        for (unsigned i = 0; i < 12; i++) {
            const unsigned s = (unsigned)rand() % count(t), before = writes;
            for (unsigned k = 0; k < 256; k++) {
                d[k] = (uint8_t)(rand() >> 4);
            }
            memcpy(want, img, sizeof(want));
            memcpy(want[t][s], d, 256);
            CHECK(!find_header(t, s, disk.id), "header %u/%u", t, s);
            write_block(d, 9, 0);
            CHECK(writes == before + 1 && last_track == t && last_sector == s, "%u/%u went to %u/%u", t, s, last_track, last_sector);
            CHECK(!memcmp(want, img, sizeof(want)), "the image after %u/%u", t, s);
            const int e = read_sector(t, s, b);
            CHECK(!e && !memcmp(b, d, 256), "%u/%u back: %d", t, s, e);
        }
        // A block far behind a header is nobody's.
        CHECK(!find_header(t, 3, disk.id), "header");
        memcpy(want, img, sizeof(want));
        write_block(d, 345, 0);
        CHECK(!memcmp(want, img, sizeof(want)), "a block without a header");
    }
}

// The density may change in the middle of a byte, on any track and while writing.
static void test_density(void) {
    start();
    for (unsigned n = 0; n < 400000; n++) {
        if (n % 20000 == 0) {
            gcr_set_writing(&g, false, now);
            gcr_set_head(&g, 30 + n / 20000, now);
        }
        const unsigned r = (unsigned)rand() >> 4;
        gcr_set_density(&g, r & 3u, now);
        if (r % 512 == 0) {
            gcr_set_writing(&g, !g.writing, now);
        }
        for (unsigned i = r >> 2 & 31u; i > 0; i--) {
            now++;
            while (now == g.next) {  // an edge of sync can come with the end of a byte
                gcr_event(&g, r & 0x10000u ? 0xFF : 0x55);
            }
            CHECK(g.next - now - 1u < 32u && g.t_end - now - 1u < 32u, "the next event in %u, the next byte in %u",
                  g.next - now, g.t_end - now);
        }
    }
}

// The stepper's coils, through the hook of the electronics.
static disk1541_t k;
static d1541_disk_t io;
static unsigned coil(unsigned phase, bool motor) {
    io.phase = (uint8_t)phase;
    io.motor = motor;
    io.density = 3;
    io.cycles = 1;
    for (unsigned i = 0; i < 3; i++) {
        disk1541_move(&k, &io);
    }
    return disk1541_half(&k);
}
static void test_stepper(void) {
    start();
    memset(&io, 0, sizeof(io));
    disk1541_init(&k);
    disk1541_set_disk(&k, &disk);
    CHECK(coil(0, true) == 36, "track 18, its opposite coil: %u", disk1541_half(&k));
    CHECK(coil(2, true) == 36, "its own coil: %u", disk1541_half(&k));
    CHECK(coil(3, true) == 37 && coil(0, true) == 38, "one track in: %u", disk1541_half(&k));
    CHECK(coil(2, true) == 38 && coil(1, true) == 39, "the opposite coil, then the next: %u", disk1541_half(&k));
    for (unsigned i = 0; i < 9; i++) {
        CHECK(coil(i, false) == 39, "no current with the motor off: %u", disk1541_half(&k));
    }
    CHECK(coil(0, false) == 39 && coil(0, true) == 38, "the coil works when the motor starts: %u", disk1541_half(&k));
    // The DOS's bump: 92 steps out, the last one to phase 0.
    for (unsigned i = 92; i-- > 0;) {
        coil(i & 3u, true);
    }
    CHECK(disk1541_half(&k) == 2, "after the bump: %u", disk1541_half(&k));
    for (unsigned h = 3; h <= GCR_MAX_HALF; h++) {
        CHECK(coil((h - 2) & 3u, true) == h, "half track %u: %u", h, disk1541_half(&k));
    }
    CHECK(coil((GCR_MAX_HALF - 1) & 3u, true) == GCR_MAX_HALF, "the inner stop: %u", disk1541_half(&k));
}

int main(void) {
    now = 0xFFF00000u;  // the time wraps in the tests
    static const struct {
        const char *name;
        void (*run)(void);
    } tests[] = {{"GCR codes", test_code}, {"reading", test_read}, {"every byte at its time", test_reference},
                 {"writing", test_write}, {"formatting", test_format}, {"errors, half tracks, motor", test_bad},
                 {"no disk", test_no_disk}, {"sectors after formatting", test_write_after_format},
                 {"density changes", test_density}, {"stepper", test_stepper}};
    for (unsigned i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        const unsigned f = failures;
        tests[i].run();
        printf("%s %s\n", failures == f ? "ok  " : "FAIL", tests[i].name);
    }
    printf("gcr_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
