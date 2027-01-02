// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The whole emulated 1541 (#408): the electronics (drive1541.c), the disk
// (gcr1541.c, disk1541.c) and a ROM of our own (rom.s). The host on the serial
// bus is a coroutine that runs in step with the drive, cycle by cycle, and
// samples the cycle-counted transfer once per pair of bits.

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>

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

static uint8_t rom[16384], img[36][21][256], want[36][21][256];
static unsigned writes;
static unsigned count(unsigned t) { return t <= 17 ? 21 : t <= 24 ? 19 : t <= 30 ? 18 : 17; }
static const uint8_t *get(void *ctx, unsigned t, unsigned s) {
    (void)ctx;
    return t >= 1 && t <= 35 && s < count(t) ? img[t][s] : NULL;
}
static void put(void *ctx, unsigned t, unsigned s, const uint8_t *b) {
    (void)ctx;
    memcpy(img[t][s], b, 256);
    writes++;
}
static gcr_disk_t disk = {NULL, get, put, NULL, {'C', '6'}};

// ---- The bus, and the host on it -----------------------------------------------------------

static d1541_t d;
static disk1541_t k;
static uint32_t start_at, host_now;  // the bus is known up to here
static uint8_t lines_at[64];         // by cycle
static uint8_t host_pulls;
static uint8_t out_now, out_next;
static uint32_t out_at;
static bool out_pending;
static ucontext_t main_ctx, host_ctx;
static bool host_done;
static int sample_offset;  // cycles that the host samples early (-) or late

static uint8_t lines(void) {
    uint8_t l = host_pulls;
    return l | d1541_pulls(out_now, l);
}
// The host: n cycles further.
static unsigned host_sleeps;
static void tick(unsigned n) {
    host_sleeps = n;
    swapcontext(&host_ctx, &main_ctx);
}
// The test cannot go on.
static void give_up(const char *why) {
    CHECK(false, "%s, pc %04x, head at %u, out %u", why, d.pc, disk1541_half(&k), out_now);
    host_done = true;
    swapcontext(&host_ctx, &main_ctx);
}
static uint8_t sync_bus(void *ctx, uint32_t cycle) {
    (void)ctx;
    while ((int32_t)(cycle - host_now) > 0) {
        host_now++;
        if (out_pending && (int32_t)(host_now - out_at) >= 0) {
            out_now = out_next;
            out_pending = false;
        }
        if (!host_done && (!host_sleeps || !--host_sleeps)) {
            swapcontext(&main_ctx, &host_ctx);
        }
        lines_at[host_now % 64] = lines();
    }
    CHECK(host_now - cycle < 60, "asks for %u cycles ago", host_now - cycle);
    return lines_at[cycle % 64];
}
static void pull(void *ctx, uint32_t cycle, uint8_t out) {
    (void)ctx;
    if (out_pending) {
        out_now = out_next;  // one cycle apart at least, so the last one is due
    }
    out_next = out;
    out_at = cycle;
    out_pending = true;
}
static void move(void *ctx, d1541_disk_t *dd) { disk1541_move(ctx, dd); }

static void host_send(uint8_t v) {
    for (int i = 7; i >= 0; i--) {
        host_pulls = (uint8_t)((v >> i & 1 ? D1541_DATA : 0) | D1541_CLK);
        tick(60);
        host_pulls = 0;
        tick(60);
    }
}
static int host_take(void) {
    host_pulls = D1541_CLK;
    unsigned t = 0;
    tick(5);
    while (!(lines() & D1541_DATA)) {
        tick(1);
        if (++t > 3000000) {
            give_up("the drive sends nothing");
        }
    }
    tick(20 + (unsigned)rand() % 30);
    host_pulls = 0;
    // The first pair comes 6 to 13 cycles later, and the line is sampled in its middle.
    tick((unsigned)(17 + sample_offset));
    unsigned v = 0;
    for (unsigned i = 0; i < 4; i++) {
        const uint8_t l = lines();
        v = v << 2 | (l & D1541_CLK ? 2u : 0) | (l & D1541_DATA ? 1u : 0);
        tick(14);
    }
    host_pulls = D1541_CLK;
    tick(30);
    return (int)v;
}
static void header(unsigned t, unsigned s, uint8_t o[5]) {
    const uint8_t h[4] = {8, (uint8_t)(t ^ s ^ 'C' ^ '6'), (uint8_t)s, (uint8_t)t};
    gcr_encode(h, o);
}
static void host_command(unsigned what, unsigned t, unsigned s) {
    uint8_t h[5];
    header(t, s, h);
    host_pulls = D1541_CLK;
    tick(100);
    host_pulls = 0;
    tick(100);
    host_send((uint8_t)what);
    host_send((uint8_t)t);
    for (unsigned i = 0; i < 5; i++) {
        host_send(h[i]);
    }
}
static int host_read(unsigned t, unsigned s, uint8_t b[256]) {
    host_command(1, t, s);
    const int st = host_take();
    uint8_t g[325], o[260];
    for (unsigned i = 0; i < 325; i++) {
        g[i] = (uint8_t)host_take();
    }
    bool good = true;
    for (unsigned i = 0; i < 65; i++) {
        good = gcr_decode(g + 5 * i, o + 4 * i) && good;
    }
    uint8_t sum = 0;
    for (unsigned i = 1; i < 258; i++) {
        sum ^= o[i];
    }
    memcpy(b, o + 1, 256);
    return st ? st : !good ? 100 : o[0] != 7 ? 101 : sum ? 102 : 0;
}
static int host_write(unsigned t, unsigned s, const uint8_t b[256]) {
    uint8_t o[260] = {7}, g[325];
    memcpy(o + 1, b, 256);
    for (unsigned i = 0; i < 256; i++) {
        o[257] ^= b[i];
    }
    for (unsigned i = 0; i < 65; i++) {
        gcr_encode(o + 4 * i, g + 5 * i);
    }
    host_command(2, t, s);
    for (unsigned i = 0; i < 325; i++) {
        host_send(g[i]);
    }
    return host_take();
}

static void host(void) {
    uint8_t b[256];
    tick(3000);  // the ROM starts
    static const uint8_t tracks[] = {18, 1, 35, 17, 24, 25, 30, 31, 2};
    for (unsigned i = 0; i < sizeof(tracks); i++) {
        const unsigned t = tracks[i], s = (unsigned)rand() % count(t);
        const int st = host_read(t, s, b);
        CHECK(!st && !memcmp(b, img[t][s], 256), "%u/%u: %d", t, s, st);
        CHECK(disk1541_half(&k) == 2 * t, "the head is at %u", disk1541_half(&k));
    }
    for (unsigned n = 0; n < 12; n++) {
        const unsigned t = 1 + (unsigned)rand() % 35, s = (unsigned)rand() % count(t);
        for (unsigned i = 0; i < 256; i++) {
            b[i] = (uint8_t)(rand() >> 4);
        }
        memcpy(want, img, sizeof(want));
        memcpy(want[t][s], b, 256);
        int st = host_write(t, s, b);
        CHECK(!st && writes == n + 1 && !memcmp(want, img, sizeof(want)), "write %u/%u: %d, %u writes", t, s, st, writes);
        st = host_read(t, s, b);
        CHECK(!st && !memcmp(b, want[t][s], 256), "%u/%u back: %d", t, s, st);
    }
    CHECK(host_read(5, 21, b) == 1, "a sector that is not there");
    // The pairs are 14 cycles long: how far off may the host sample?
    int early = 0, late = 0;
    for (sample_offset = -1; sample_offset >= -12 && !early; sample_offset--) {
        early = host_read(18, 3, b) ? sample_offset : 0;
    }
    for (sample_offset = 1; sample_offset <= 12 && !late; sample_offset++) {
        late = host_read(18, 3, b) ? sample_offset : 0;
    }
    sample_offset = 0;
    printf("  the host may sample %d to +%d cycles off\n", early + 1, late - 1);
    CHECK(early <= -2 && late >= 2, "the transfer has margin both ways");
    host_done = true;
    swapcontext(&host_ctx, &main_ctx);
}

int main(int argc, char **argv) {
    FILE *const f = fopen(argc > 1 ? argv[1] : "build/rom.bin", "rb");
    if (!f || fread(rom, 1, sizeof(rom), f) != sizeof(rom)) {
        printf("no ROM\n");
        return 2;
    }
    fclose(f);
    for (unsigned t = 1; t <= 35; t++) {
        for (unsigned i = 0; i < sizeof(img[t]); i++) {
            img[t][i / 256][i % 256] = (uint8_t)(rand() >> 4);
        }
    }
    disk1541_init(&k);
    disk1541_set_disk(&k, &disk);
    const d1541_hooks_t hooks = {sync_bus, pull, move, &k};
    d1541_init(&d, rom, 8, &hooks);
    start_at = 0;
    d1541_reset(&d, start_at);
    static uint8_t stack[1 << 16];
    getcontext(&host_ctx);
    host_ctx.uc_stack.ss_sp = stack;
    host_ctx.uc_stack.ss_size = sizeof(stack);
    makecontext(&host_ctx, host, 0);
    while (!host_done && d.now < 400000000u && !d.jam) {
        d1541_run(&d, d.now + 1000);
    }
    CHECK(host_done, "the host is done, pc %04x, jam %d", d.pc, d.jam);
    printf("drive_test: %u.%u s of drive time, %u checks, %u failures\n", d.now / 1000000u, d.now / 100000u % 10u, checks,
           failures);
    return failures != 0;
}
