// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of U1401's side of the direct RAM load (#97,
// firmware/libraries/Compact64Load) against the supervisor's real client
// (firmware/supervisor/u1401_load.c) and run flow (launch.c), over a fake
// I2C link that calls the bulk handlers the way Compact64Link does (a write
// at its STOP, a read byte by byte), with U1401's main loop polled between
// transfers, and a model of the C64's RAM, reset and screen editor.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c64load.h"
#include "c64load_bench.h"
#include "launch.h"
#include "u1401_load.h"

static int checks, failures;

#define CHECK(cond, ...)                                  \
    do {                                                  \
        checks++;                                         \
        if (!(cond)) {                                    \
            failures++;                                   \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
        }                                                 \
    } while (0)

// The two sides use the same numbers.
_Static_assert((int)C64LOAD_REG_CMD == (int)UL_REG_CMD && (int)C64LOAD_REG_DATA == (int)UL_REG_DATA &&
                   (int)C64LOAD_REG_STATUS == (int)UL_REG_STATUS && (int)C64LOAD_REG_PEEK == (int)UL_REG_PEEK &&
                   (int)C64LOAD_STATUS_LEN == (int)UL_STATUS_LEN && (int)C64LOAD_PEEK_MAX == (int)UL_PEEK_MAX &&
                   (int)C64LOAD_CHUNK == (int)UL_CHUNK,
               "registers");
_Static_assert((int)C64LOAD_MODE_RAW == (int)UL_MODE_RAW && (int)C64LOAD_MODE_NONE == (int)UL_MODE_NONE &&
                   (int)C64LOAD_MODE_BASIC == (int)UL_MODE_BASIC && (int)C64LOAD_MODE_SYS == (int)UL_MODE_SYS &&
                   (int)C64LOAD_MODE_AUTOSTART == (int)UL_MODE_AUTOSTART,
               "modes");
_Static_assert((int)C64LOAD_IDLE == (int)UL_STATE_IDLE && (int)C64LOAD_RECEIVING == (int)UL_STATE_RECEIVING &&
                   (int)C64LOAD_COMPLETE == (int)UL_STATE_COMPLETE && (int)C64LOAD_WAITING == (int)UL_STATE_WAITING &&
                   (int)C64LOAD_COMMITTED == (int)UL_STATE_COMMITTED && (int)C64LOAD_ERROR == (int)UL_STATE_ERROR,
               "states");
_Static_assert((int)C64LOAD_E_CHUNK_CRC == (int)UL_E_CHUNK_CRC && (int)C64LOAD_E_SEQUENCE == (int)UL_E_SEQUENCE &&
                   (int)C64LOAD_E_RANGE == (int)UL_E_RANGE && (int)C64LOAD_E_FILE_CRC == (int)UL_E_FILE_CRC &&
                   (int)C64LOAD_E_NO_READY == (int)UL_E_NO_READY && (int)C64LOAD_E_POINTERS == (int)UL_E_POINTERS &&
                   (int)C64LOAD_E_TIMEOUT == (int)UL_E_TIMEOUT && (int)C64LOAD_E_COMMAND == (int)UL_E_COMMAND &&
                   (int)C64LOAD_E_VERIFY == (int)UL_E_VERIFY &&
                   (int)C64LOAD_E_CLEARED == (int)UL_E_CLEARED,
               "errors");
_Static_assert((int)C64LOAD_FLAG_READY == (int)UL_FLAG_READY && (int)C64LOAD_FLAG_REQUEST == (int)UL_FLAG_REQUEST &&
                   (int)C64LOAD_FLAG_LAUNCHER == (int)UL_FLAG_LAUNCHER && (int)C64LOAD_FLAG_STARTED == (int)UL_FLAG_STARTED,
               "flags");

// ---- The C64 --------------------------------------------------------------------------

static uint32_t now;  // ms
static uint8_t ram[65536];
static struct {
    bool running;        // ~RESET released
    uint32_t t_reset;
    uint32_t boot_ms;    // reset to READY
    bool booted;
    uint32_t t_keys;     // keys typed: the editor takes them a little later
    bool irq_off;        // the KERNAL's interrupt stopped (no jiffy ticks)
    uint32_t t_tick;     // the last tick of the jiffy clock
    unsigned resets;
    // Poke records
    unsigned pokes, low_pokes_after_vectors;
    int last_region;     // 0: below $0300, 1: vectors, 2: $0334 up
    bool vectors_seen;
    bool vectors_last;   // the vectors came after everything else
    bool poked_01;       // $0000 or $0001 written
    unsigned locks, unlocks;
    unsigned locked_pokes; // pokes with the lock held: the link would stand still
    void (*in_copy)(void); // called once, in the middle of a copy: the link's interrupt
    bool cursor;           // the cursor flashes on the screen during a copy
} c;

static uint8_t mem_peek(void *ctx, uint16_t a) {
    (void)ctx;
    return ram[a];
}

static void mem_poke(void *ctx, uint16_t a, uint8_t v) {
    (void)ctx;
    ram[a] = v;
    c.pokes++;
    c.locked_pokes += c.locks != c.unlocks;
    if (c.in_copy && c.pokes == 100) {
        void (*const fn)(void) = c.in_copy;
        c.in_copy = NULL;
        fn();
    }
    if (c.cursor && a == 0x0400 + 6 * 40) {
        ram[a] ^= 0x80;  // right after the copy wrote it
    }
    if (a < 2) {
        c.poked_01 = true;
    }
    const int region = a >= 0x0300 && a < 0x0334 ? 1 : 0;
    if (region == 1) {
        c.vectors_seen = true;
        c.vectors_last = true;
    } else if (c.vectors_seen && !(a == 0xAE || a == 0xAF || a == 0xBA || a == 0x2D || a == 0x2E || a == 0xC6 ||
                                   (a >= 0x0277 && a < 0x0281))) {
        c.vectors_last = false;  // file data after the vectors
    }
}

static bool use_block;
static void mem_poke_block(void *ctx, uint16_t a, const uint8_t *src, uint32_t n) {
    while (n--) {
        mem_poke(ctx, a++, *src++);
    }
}

// 1 us for every 100 pokes.
static uint32_t mem_micros(void *ctx) {
    (void)ctx;
    return c.pokes / 100u;
}

static uint32_t mem_lock(void *ctx) {
    (void)ctx;
    c.locks++;
    return 0x1234;
}

static void mem_unlock(void *ctx, uint32_t saved) {
    (void)ctx;
    if (saved == 0x1234) {
        c.unlocks++;
    }
}

static const uint8_t ready_codes[6] = {0x12, 0x05, 0x01, 0x04, 0x19, 0x2E};

// The state after the cold start: "READY." on row 5, the cursor on row 6.
static void c64_at_ready(void) {
    ram[0x2B] = 0x01;
    ram[0x2C] = 0x08;
    ram[0x2D] = 0x03;
    ram[0x2E] = 0x08;
    ram[0x0801] = ram[0x0802] = 0;
    ram[0x0288] = 0x04;
    memset(&ram[0x0400], 0x20, 1000);
    memcpy(&ram[0x0400 + 5 * 40], ready_codes, 6);
    ram[0xD6] = 6;
    ram[0xD3] = 0;
    ram[0xCC] = 0;
    ram[0xC6] = 0;
    c.booted = true;
}

static void c64_power_on(void) {
    memset(ram, 0x5A, sizeof(ram));
    memset(&c, 0, sizeof(c));
    c.running = true;
    c.boot_ms = 400;
    c64_at_ready();
}

static void c64_reset(void *ctx) {
    (void)ctx;
    c.running = false;
    c.booted = false;
    c.t_reset = now;
    c.resets++;
}

static bool c64_running(void *ctx) {
    (void)ctx;
    return c.running;
}

static void c64_tick(void) {
    if (!c.running && now - c.t_reset >= 500) {
        c.running = true;
        // RAMTAS: pages 0, 2 and 3 cleared (the vectors set again), the
        // screen cleared.
        memset(&ram[0x0002], 0, 0xFE);
        memset(&ram[0x0200], 0, 0x200);
        memset(&ram[0x0400], 0x20, 1000);
    }
    if (c.running && !c.booted && now - c.t_reset >= 500 + c.boot_ms) {
        c64_at_ready();
    }
    // The KERNAL's interrupt every 20 ms (PAL) once running: the jiffy
    // clock counts at its start.
    if (c.running && !c.irq_off && now % 20 == 7) {
        ram[0xA2]++;
        c.t_tick = now;
    }
    // The editor takes typed keys after a few ms; the program then runs
    // with the cursor off.
    if (ram[0xC6] && c.booted) {
        if (!c.t_keys) {
            c.t_keys = now;
        } else if (now - c.t_keys >= 5) {
            ram[0xC6] = 0;
            ram[0xCC] = 1;
            c.t_keys = 0;
        }
    }
}

// ---- U1401 and the fake link ------------------------------------------------------------

static uint8_t stage[C64LOAD_STAGE_SIZE];
static c64load_t t;
static struct {
    unsigned transfers;
    int corrupt_seq;   // flip a bit in that chunk once (-1 none)
    bool poll_between; // run U1401's main loop between transfers
    unsigned cut_at;   // write number n hangs (0: none) ...
    size_t cut_len;    // ... after so many bytes: the supervisor frees the bus, whose STOP ends the block
    unsigned writes;
} f;

static void u1401_reset(void) {
    c64load_config_t cfg;
    c64load_default_config(&cfg);
    cfg.peek = mem_peek;
    cfg.poke = mem_poke;
    cfg.poke_block = use_block ? mem_poke_block : NULL;
    cfg.micros = mem_micros;
    cfg.lock = mem_lock;
    cfg.unlock = mem_unlock;
    cfg.stage = stage;
    c64load_init(&t, &cfg);
    memset(&f, 0, sizeof(f));
    f.corrupt_seq = -1;
    f.poll_between = true;
}

static void tick(void) {
    c64_tick();
    c64load_poll(&t, now);
}

static int link_write(void *ctx, uint8_t addr, const uint8_t *buf, size_t len) {
    (void)ctx;
    f.transfers++;
    if (addr != 0x40 || len < 1) {
        return -1;
    }
    const bool cut = f.cut_at && ++f.writes == f.cut_at;
    if (cut && f.cut_len < len) {
        len = f.cut_len;
    }
    if (len < 2) {
        return cut ? -1 : 0;  // no byte for the block: no handler is called
    }
    // Compact64Link: a block register takes the whole write (at most 320
    // bytes) and gives it to the handler at the STOP.
    if (buf[0] >= 0x20 && buf[0] <= 0x2F && len - 1 <= 320) {
        uint8_t copy[320];
        memcpy(copy, buf + 1, len - 1);
        if (buf[0] == UL_REG_DATA && f.corrupt_seq >= 0 && (copy[0] | copy[1] << 8) == f.corrupt_seq) {
            f.corrupt_seq = -1;
            copy[20] ^= 0x01;
        }
        c64load_block(&t, buf[0], copy, len - 1, now);
    }
    if (f.poll_between) {
        c64load_poll(&t, now);
    }
    return cut ? -1 : 0;
}

static int link_write_read(void *ctx, uint8_t addr, const uint8_t *w, size_t wlen, uint8_t *r, size_t rlen) {
    (void)ctx;
    f.transfers++;
    if (addr != 0x40 || wlen != 1) {
        return -1;
    }
    for (size_t i = 0; i < rlen; i++) {
        r[i] = w[0] >= 0x20 && w[0] <= 0x2F ? c64load_read(&t, w[0], (uint32_t)i) : 0xFF;
    }
    if (f.poll_between) {
        c64load_poll(&t, now);
    }
    return 0;
}

static void link_wait(void *ctx, uint32_t ms) {
    (void)ctx;
    now += ms;
}

static const ul_link_t link = {link_write, link_write_read, NULL, UL_ADDR, link_wait};

static void run_ms(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
        now++;
        tick();
    }
}

static ul_status_t status(void) {
    ul_status_t s;
    memset(&s, 0xEE, sizeof(s));
    (void)ul_read_status(&link, &s);
    return s;
}

// Sends a whole file (BEGIN and chunks) with the client.
static ul_result_t send(uint8_t session, uint16_t base, const uint8_t *data, uint32_t len, ul_send_t *s) {
    ul_result_t r = ul_send_start(s, &link, session, base, data, len);
    while (r == UL_OK || r == UL_PENDING) {
        r = ul_send_step(s);
        if (r != UL_PENDING) {
            break;
        }
    }
    return r;
}

// Waits for COMMITTED or an error, polling as the supervisor does.
static ul_status_t wait_commit(uint32_t ms) {
    ul_status_t s = status();
    for (uint32_t i = 0; i < ms && s.state == UL_STATE_WAITING; i++) {
        run_ms(1);
        if (i % 20 == 0) {
            s = status();
        }
    }
    return status();
}

static void fill(uint8_t *p, uint32_t n, uint32_t seed) {
    for (uint32_t i = 0; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        p[i] = (uint8_t)(seed >> 16);
    }
}

// A BASIC program of `lines` lines with the line links left at zero.
static uint32_t basic_program(uint8_t *p, unsigned lines) {
    uint32_t n = 0;
    for (unsigned i = 0; i < lines; i++) {
        p[n++] = 0;  // link, to be set
        p[n++] = 0x99;  // nonzero high byte: a line follows
        p[n++] = (uint8_t)(10 * (i + 1));
        p[n++] = 0;
        const unsigned text = 3 + i % 7;
        for (unsigned k = 0; k < text; k++) {
            p[n++] = (uint8_t)(0x41 + k);
        }
        p[n++] = 0;
    }
    p[n++] = 0;
    p[n++] = 0;
    return n;
}

// The program in RAM at $0801 is `p` but for the line links, and the
// links chain the lines.
static bool basic_in_ram(const uint8_t *p, uint32_t n) {
    uint32_t q = 0;
    while (q + 2 < n && p[q + 1] != 0) {
        uint32_t e = q + 4;
        while (p[e] != 0) {
            e++;
        }
        const uint16_t link = (uint16_t)(ram[0x0801 + q] | ram[0x0802 + q] << 8);
        if (link != 0x0801 + e + 1 || memcmp(&ram[0x0801 + q + 2], p + q + 2, e + 1 - (q + 2))) {
            return false;
        }
        q = e + 1;
    }
    return !memcmp(&ram[0x0801 + q], p + q, n - q);
}

// ---- Tests --------------------------------------------------------------------------------

static void test_crc(void) {
    static uint8_t d[5000];
    fill(d, sizeof(d), 3);
    u1401_reset();
    CHECK(c64load_crc16(0xFFFFu, d, sizeof(d)) == ul_crc16(0xFFFFu, d, sizeof(d)), "CRC-16 tables match the client");
    CHECK(c64load_crc32(0, d, sizeof(d)) == ul_crc32(0, d, sizeof(d)), "CRC-32 tables match the client");
    CHECK(c64load_crc32(0, (const uint8_t *)"123456789", 9) == 0xCBF43926u, "CRC-32 check value");
}

static void test_raw(void) {
    c64_power_on();
    u1401_reset();
    static uint8_t page[688];
    fill(page, sizeof(page), 7);
    ul_status_t st;
    CHECK(ul_write_raw(&link, 5, 0xCC01, page + 1, 687, &st) == UL_OK && st.state == UL_STATE_COMMITTED,
          "a RAW write of a launcher page: state %u error %u", st.state, st.error);
    CHECK(!memcmp(&ram[0xCC01], page + 1, 687), "lands in RAM");
    CHECK(t.stats.raw_commits == 1 && c.locks == c.unlocks, "one RAW commit, the lock balanced");
    // Without the main loop between transfers, the client waits through
    // WAITING and gives up cleanly.
    f.poll_between = false;
    CHECK(ul_write_raw(&link, 6, 0xCC00, page, 1, &st) == UL_ERR_REFUSED && st.state == UL_STATE_WAITING,
          "no main loop: refused while WAITING");
    c64load_poll(&t, now);
    CHECK(status().state == UL_STATE_COMMITTED && ram[0xCC00] == page[0], "and done at the next poll");
    f.poll_between = true;
    // $0000 and $0001 are never written.
    c.poked_01 = false;
    CHECK(ul_write_raw(&link, 7, 0x0000, page, 16, &st) == UL_OK && !c.poked_01 && ram[2] == page[2],
          "a write at $0000 skips the 6510's port");
}

static void test_run_modes(void) {
    static uint8_t prog[40000], before[65536];
    ul_send_t s;

    // BASIC, with the reset in between as the supervisor does it.
    c64_power_on();
    u1401_reset();
    const uint32_t n = basic_program(prog, 200);
    CHECK(send(1, 0x0801, prog, n, &s) == UL_OK && status().state == UL_STATE_COMPLETE, "BASIC: all chunks in");
    c64_reset(NULL);
    run_ms(600);  // ~RESET released, booting
    CHECK(ul_commit(&link, 1, UL_MODE_BASIC, 0, s.crc32) == UL_OK, "COMMIT");
    run_ms(100);
    CHECK(status().state == UL_STATE_WAITING, "waits for READY while booting");
    ul_status_t st = wait_commit(3000);
    CHECK(st.state == UL_STATE_COMMITTED, "committed at READY: state %u error %s", st.state, ul_error_name(st.error));
    CHECK(basic_in_ram(prog, n), "the program is in RAM, the lines linked");
    const uint16_t first_link = (uint16_t)(ram[0x0801] | ram[0x0802] << 8);
    CHECK(first_link == 0x0801 + 4 + 3 + 1, "the line links are set (LINKPRG): $%04x", first_link);
    const uint16_t end = (uint16_t)(0x0801 + n);
    CHECK((ram[0x2D] | ram[0x2E] << 8) == end && (ram[0xAE] | ram[0xAF] << 8) == end && ram[0xBA] == 8,
          "VARTAB, EAL = end, FA = 8");
    CHECK(!memcmp(&ram[0x0277], "RUN\r", 4), "RUN typed");
    CHECK(t.stats.commit_tick_ms >= 4 && t.stats.commit_tick_ms <= 8,
          "copied in the quiet time after the KERNAL's interrupt: %u ms after it", t.stats.commit_tick_ms);
    run_ms(30);
    CHECK((status().flags & UL_FLAG_STARTED), "started once the editor took the keys");

    // A stale READY in RAM (the C64 in reset, RAM not cleared yet) does not
    // count: without the reset there is no commit.
    c64_power_on();
    u1401_reset();
    memcpy(before, ram, sizeof(before));
    CHECK(send(2, 0x0801, prog, n, &s) == UL_OK, "sent");
    run_ms(500);
    CHECK(status().flags & UL_FLAG_READY, "READY is in RAM");
    CHECK(ul_commit(&link, 2, UL_MODE_BASIC, 0, s.crc32) == UL_OK, "COMMIT");
    st = wait_commit(7000);
    CHECK(st.state == UL_STATE_ERROR && st.error == UL_E_NO_READY, "no reset after BEGIN: no READY (%s)",
          ul_error_name(st.error));
    before[0xA2] = ram[0xA2];  // the jiffy clock runs
    CHECK(!memcmp(before, ram, sizeof(before)), "the RAM is untouched");

    // Autostart over the vectors: the vectors come last.
    c64_power_on();
    u1401_reset();
    fill(prog, 1000, 11);
    CHECK(send(3, 0x02A7, prog, 1000, &s) == UL_OK, "autostart file sent");
    c64_reset(NULL);
    CHECK(ul_commit(&link, 3, UL_MODE_AUTOSTART, 0, s.crc32) == UL_OK, "COMMIT during the reset");
    run_ms(1200);
    st = status();
    CHECK(st.state == UL_STATE_COMMITTED, "committed: %u %s", st.state, ul_error_name(st.error));
    CHECK(c.vectors_last, "the vectors are written last");
    CHECK(!memcmp(&ram[0x02A7], prog, 1000) && ram[0xC6] == 0 && ram[0x0277] == '\r', "Return typed and taken");

    // With the interrupt off (no jiffy ticks), the commit goes ahead after
    // 100 ms without one.
    c64_power_on();
    u1401_reset();
    fill(prog, 500, 13);
    CHECK(send(10, 0xC000, prog, 500, &s) == UL_OK, "sent");
    c64_reset(NULL);
    run_ms(950);
    c.irq_off = true;
    CHECK(ul_commit(&link, 10, UL_MODE_NONE, 0, s.crc32) == UL_OK, "COMMIT");
    run_ms(50);
    CHECK(status().state == UL_STATE_WAITING, "waits for an interrupt first");
    st = wait_commit(3000);
    CHECK(st.state == UL_STATE_COMMITTED && t.stats.commit_tick_ms > 100,
          "then copies without one: %s, %u ms after the last", ul_error_name(st.error), t.stats.commit_tick_ms);

    // SYS for the launcher, and none.
    c64_power_on();
    u1401_reset();
    fill(prog, 3856, 12);
    CHECK(send(4, 0xC000, prog, 3856, &s) == UL_OK, "launcher sent");
    c64_reset(NULL);
    run_ms(600);
    CHECK(ul_commit(&link, 4, UL_MODE_SYS, 0xC000, s.crc32) == UL_OK && wait_commit(3000).state == UL_STATE_COMMITTED,
          "SYS committed");
    CHECK(!memcmp(&ram[0x0277], "SYS49152\r", 9), "SYS49152 typed");
    c64_power_on();
    u1401_reset();
    CHECK(send(5, 0xC000, prog, 500, &s) == UL_OK, "sent");
    c64_reset(NULL);
    run_ms(600);
    CHECK(ul_commit(&link, 5, UL_MODE_NONE, 0, s.crc32) == UL_OK && wait_commit(3000).state == UL_STATE_COMMITTED,
          "none committed");
    run_ms(50);
    CHECK(ram[0xC6] == 0 && !(status().flags & UL_FLAG_STARTED), "nothing typed, not started");

    // A BASIC program that is only loaded (#399): ready for RUN, LIST and
    // SAVE, and nothing typed. A file elsewhere leaves BASIC's pointers.
    c64_power_on();
    u1401_reset();
    const uint32_t only = basic_program(prog, 200);
    CHECK(send(8, 0x0801, prog, only, &s) == UL_OK, "sent");
    c64_reset(NULL);
    run_ms(600);
    CHECK(ul_commit(&link, 8, UL_MODE_NONE, 0, s.crc32) == UL_OK && wait_commit(3000).state == UL_STATE_COMMITTED,
          "load only committed");
    run_ms(50);
    const uint16_t only_end = (uint16_t)(0x0801 + only);
    CHECK(basic_in_ram(prog, only) && (ram[0x0801] | ram[0x0802] << 8) == first_link, "load only: the lines linked");
    for (unsigned a = 0x2D; a <= 0x31; a += 2) {
        CHECK((ram[a] | ram[a + 1] << 8) == only_end, "load only: $%02x = end: $%04x", a, ram[a] | ram[a + 1] << 8);
    }
    CHECK(ram[0xC6] == 0 && !(status().flags & UL_FLAG_STARTED), "load only: nothing typed, not started");
    c64_power_on();
    u1401_reset();
    CHECK(send(9, 0x0277, prog, 10, &s) == UL_OK, "sent");
    c64_reset(NULL);
    run_ms(950);
    memcpy(before, ram, sizeof(before));
    CHECK(ul_commit(&link, 9, UL_MODE_NONE, 0, s.crc32) == UL_OK && wait_commit(3000).state == UL_STATE_COMMITTED,
          "the keys of a tape start committed");
    CHECK(!memcmp(&before[0x2B], &ram[0x2B], 8) && !memcmp(&ram[0x0277], prog, 10), "BASIC's pointers left alone");

    // BASIC pointers not as expected.
    c64_power_on();
    u1401_reset();
    CHECK(send(6, 0x0801, prog, 500, &s) == UL_OK, "sent");
    c64_reset(NULL);
    run_ms(950);
    ram[0x2C] = 0x10;  // TXTTAB $1001, as with an expansion
    memcpy(before, ram, sizeof(before));
    CHECK(ul_commit(&link, 6, UL_MODE_BASIC, 0, s.crc32) == UL_OK, "COMMIT");
    st = wait_commit(3000);
    CHECK(st.state == UL_STATE_ERROR && st.error == UL_E_POINTERS, "TXTTAB not $0801: %s", ul_error_name(st.error));
    before[0xA2] = ram[0xA2];  // the jiffy clock runs
    CHECK(!memcmp(before, ram, sizeof(before)), "the RAM is untouched");
    // The same for a machine code program: TXTTAB is checked in every mode.
    c64_power_on();
    u1401_reset();
    CHECK(send(8, 0xC000, prog, 500, &s) == UL_OK, "sent");
    c64_reset(NULL);
    run_ms(950);
    ram[0x2C] = 0x10;
    CHECK(ul_commit(&link, 8, UL_MODE_SYS, 0xC000, s.crc32) == UL_OK && wait_commit(3000).error == UL_E_POINTERS,
          "SYS with TXTTAB $1001: POINTERS");
    // A key still in the buffer.
    c64_power_on();
    u1401_reset();
    CHECK(send(9, 0xC000, prog, 500, &s) == UL_OK, "sent");
    c64_reset(NULL);
    run_ms(950);
    CHECK(ul_commit(&link, 9, UL_MODE_SYS, 0xC000, s.crc32) == UL_OK, "COMMIT");
    t.ready = true;  // READY held, then a key comes in before the commit runs
    t.cfg.tick_delay_ms = 0;
    ram[0xC6] = 1;
    c64load_poll(&t, now);
    CHECK(status().error == UL_E_POINTERS, "a key in the buffer: POINTERS");

    // Wrong file CRC.
    c64_power_on();
    u1401_reset();
    memcpy(before, ram, sizeof(before));
    CHECK(send(7, 0x2000, prog, 3000, &s) == UL_OK, "sent");
    CHECK(ul_commit(&link, 7, UL_MODE_RAW, 0, s.crc32 ^ 1) == UL_OK, "COMMIT");
    st = status();
    CHECK(st.state == UL_STATE_ERROR && st.error == UL_E_FILE_CRC, "file CRC: %s", ul_error_name(st.error));
    before[0xA2] = ram[0xA2];  // the jiffy clock runs
    CHECK(!memcmp(before, ram, sizeof(before)), "the RAM is untouched");
}

// The link's interrupt in the middle of a copy: a new session with its
// first chunk, an ABORT, and a status read.
static ul_status_t copy_status;
static void other_session(void) {
    static uint8_t junk[256];
    memset(junk, 0xEE, sizeof(junk));
    f.poll_between = false;
    (void)ul_begin(&link, 77, 0x0801, 1000);
    (void)ul_chunk(&link, 0, junk, 256);
    (void)ul_abort(&link, t.session);
    copy_status = status();
    f.poll_between = true;
}

static void test_link_during_commit(void) {
    static uint8_t prog[40000];
    ul_send_t s;
    ul_status_t st;
    for (unsigned mode = 0; mode < 2; mode++) {
        use_block = mode == 1;
        // A RAW commit.
        c64_power_on();
        u1401_reset();
        fill(prog, 5000, 31 + mode);
        c.in_copy = other_session;
        CHECK(ul_write_raw(&link, 5, 0x4000, prog, 5000, &st) == UL_OK && !memcmp(&ram[0x4000], prog, 5000),
              "a RAW commit with a BEGIN in the middle: state %u session %u", st.state, st.session);
        CHECK(c.in_copy == NULL && copy_status.state == UL_STATE_WAITING && copy_status.session == 5,
              "the link answers meanwhile: WAITING");
        CHECK(t.stats.refused == 3 && c.locked_pokes == 0, "the rest is dropped (%u), no byte copied under the lock (%u)",
              t.stats.refused, c.locked_pokes);
        CHECK(t.stats.copy_us == 50 && t.stats.commit_us >= 50 && t.stats.commit_us_max == t.stats.commit_us,
              "the copy's time: %u us, the commit's: %u us", t.stats.copy_us, t.stats.commit_us);
        CHECK(ul_write_raw(&link, 6, 0x4000, prog, 200, &st) == UL_OK && t.stats.copy_us == 2 &&
                  t.stats.copy_us_max == 50 && t.stats.commit_us_max >= 50,
              "a shorter one: %u us, the longest stays %u us", t.stats.copy_us, t.stats.copy_us_max);
        // At READY.
        c64_power_on();
        u1401_reset();
        const uint32_t n = basic_program(prog, 200);
        CHECK(send(1, 0x0801, prog, n, &s) == UL_OK, "sent");
        c64_reset(NULL);
        run_ms(600);
        c.pokes = 0;
        c.in_copy = other_session;
        CHECK(ul_commit(&link, 1, UL_MODE_BASIC, 0, s.crc32) == UL_OK, "COMMIT");
        st = wait_commit(3000);
        CHECK(st.state == UL_STATE_COMMITTED && st.session == 1 && c.in_copy == NULL && basic_in_ram(prog, n),
              "a commit at READY with a BEGIN in the middle: %s", ul_error_name(st.error));
        CHECK(c.locked_pokes == 0 && t.stats.refused == 3, "not under the lock (%u pokes)", c.locked_pokes);
        // The next session is taken again.
        CHECK(send(2, 0x3000, prog, 300, &s) == UL_OK, "a session after it");

        // A file over the screen, where the cursor flashes meanwhile.
        c64_power_on();
        u1401_reset();
        fill(prog, 4000, 41);
        CHECK(send(3, 0x0400, prog, 4000, &s) == UL_OK, "sent");
        c64_reset(NULL);
        run_ms(600);
        c.cursor = true;
        CHECK(ul_commit(&link, 3, UL_MODE_NONE, 0, s.crc32) == UL_OK, "COMMIT");
        st = wait_commit(3000);
        CHECK(st.state == UL_STATE_COMMITTED && !memcmp(&ram[0x07E8], prog + 1000, 3000),
              "a file over the screen: %s", ul_error_name(st.error));
    }
    use_block = false;
}

// The bench's timing of a commit (loadstress commit).
static void test_bench(void) {
    memset(&c, 0, sizeof(c));  // no C64 on the bus: nothing but core 0 writes
    c.irq_off = true;
    fill(ram, sizeof(ram), 51);
    u1401_reset();
    c64load_bench_t b;
    memset(&b, 0, sizeof(b));
    static uint8_t before[65536];
    memcpy(before, ram, sizeof(before));
    for (unsigned k = 1; k <= 3; k++) {
        unsigned ms = 0;
        bool done = false;
        while (!done && ms < 2000) {
            now++;
            ms++;
            c64load_poll(&t, now);
            done = c64load_bench_step(&b, &t, now);
        }
        CHECK(done && b.done == k && b.failed == 0 && ms < 600, "commit %u after %u ms: %s", k, ms,
              ul_error_name(t.error));
        CHECK(t.stats.copy_us == (0x10000 - 0x0801) / 100u || t.stats.copy_us == (0x10000 - 0x0801) / 100u + 1u,
              "the copy is the whole file: %u", t.stats.copy_us);
    }
    CHECK(t.stats.commits == 3, "three commits at READY");
}

// A cold reset (#88) clears the RAM while a commit waits: nothing of the
// file may get into the clean RAM, neither at the next poll (RAW) nor at
// the READY after the reset.
static bool ram_is(uint8_t v) {
    for (uint32_t a = 0; a < sizeof(ram); a++) {
        if (ram[a] != v) {
            return false;
        }
    }
    return true;
}

static void test_ram_cleared(void) {
    static uint8_t prg[3000];
    const uint32_t n = basic_program(prg, 200);
    ul_send_t s;
    // RAW, with the COMMIT arriving before the clearing or during it.
    for (unsigned during = 0; during < 2; during++) {
        c64_power_on();
        u1401_reset();
        CHECK(send(9, 0x0801, prg, n, &s) == UL_OK, "sent");
        f.poll_between = false;
        if (!during) {
            CHECK(ul_commit(&link, 9, UL_MODE_RAW, 0, s.crc32) == UL_OK, "commit");
        }
        memset(ram, 0xA5, sizeof(ram));
        if (during) {
            CHECK(ul_commit(&link, 9, UL_MODE_RAW, 0, s.crc32) == UL_OK, "commit during the clearing");
        }
        c64load_ram_cleared(&t);
        for (unsigned i = 0; i < 100; i++) {
            c64load_poll(&t, ++now);
        }
        CHECK(ram_is(0xA5), "a RAW commit got into the cleared RAM");
        const ul_status_t st = status();
        CHECK(st.state == UL_STATE_ERROR && st.error == UL_E_CLEARED, "state %u error %u", st.state, st.error);
        CHECK(c.locks == c.unlocks, "the lock balanced");
    }
    CHECK(!strcmp(ul_error_name(UL_E_CLEARED), "ram-cleared"), "its name");
    // At READY: the C64 starts again after the cold reset, without the program.
    c64_power_on();
    u1401_reset();
    c64_reset(NULL);
    CHECK(send(10, 0x0801, prg, n, &s) == UL_OK, "sent");
    CHECK(ul_commit(&link, 10, UL_MODE_BASIC, 0, s.crc32) == UL_OK, "commit");
    run_ms(100);
    CHECK(status().state == UL_STATE_WAITING, "waits for READY");
    c64_reset(NULL);
    memset(ram, 0, sizeof(ram));
    c64load_ram_cleared(&t);
    run_ms(3000);
    CHECK(c.booted && t.stats.commits == 0 && ram[0x0277] == 0 && ram[0x0802] == 0,
          "the program started after a cold reset");
    CHECK(status().state == UL_STATE_ERROR, "state %u", status().state);
    // A file that is only staged stays: the launcher sends it during the
    // reset and commits after it.
    c64_reset(NULL);
    CHECK(send(11, 0x0801, prg, n, &s) == UL_OK, "sent");
    memset(ram, 0, sizeof(ram));
    c64load_ram_cleared(&t);
    CHECK(ul_commit(&link, 11, UL_MODE_BASIC, 0, s.crc32) == UL_OK, "commit after the clearing");
    run_ms(3000);
    CHECK(status().state == UL_STATE_COMMITTED && basic_in_ram(prg, n), "a staged file is loaded");
}

static void test_protocol(void) {
    static uint8_t data[5000];
    fill(data, sizeof(data), 21);
    ul_send_t s;
    c64_power_on();
    u1401_reset();

    // A corrupted chunk: resent from where U1401 wants it.
    f.corrupt_seq = 3;
    CHECK(send(1, 0x3000, data, 5000, &s) == UL_OK && s.resends_total == 1, "a bad chunk is sent again: %u",
          s.resends_total);
    CHECK(t.stats.chunk_errors >= 1 && !memcmp(stage, data, 5000), "the staging copy is right (%u chunks refused)", t.stats.chunk_errors);

    // COMMIT before every byte is in; wrong session; unknown mode.
    CHECK(ul_begin(&link, 2, 0x3000, 5000) == UL_OK && ul_chunk(&link, 0, data, 256) == UL_OK, "a start");
    CHECK(ul_commit(&link, 2, UL_MODE_RAW, 0, 0) == UL_OK && status().error == UL_E_COMMAND, "COMMIT too early");
    CHECK(send(3, 0x3000, data, 300, &s) == UL_OK && ul_commit(&link, 9, UL_MODE_RAW, 0, s.crc32) == UL_OK &&
              status().error == UL_E_COMMAND,
          "COMMIT of another session");
    CHECK(send(4, 0x3000, data, 300, &s) == UL_OK && ul_commit(&link, 4, (ul_mode_t)7, 0, s.crc32) == UL_OK &&
              status().error == UL_E_COMMAND,
          "unknown mode");

    // A chunk out of order, then the right one; a chunk sent twice.
    CHECK(ul_begin(&link, 5, 0x3000, 1000) == UL_OK, "BEGIN");
    CHECK(ul_chunk(&link, 1, data + 256, 256) == UL_OK && status().error == UL_E_SEQUENCE &&
              status().next_seq == 0 && status().state == UL_STATE_RECEIVING,
          "out of order: SEQUENCE, still receiving");
    CHECK(ul_chunk(&link, 0, data, 256) == UL_OK && ul_chunk(&link, 0, data, 256) == UL_OK && status().next_seq == 1 &&
              status().error == UL_E_NONE,
          "the right one, and a repeat is ignored");
    CHECK(ul_chunk(&link, 1, data + 256, 256) == UL_OK && ul_chunk(&link, 0, data, 256) == UL_OK &&
              status().next_seq == 2 && !memcmp(stage, data, 512),
          "an older chunk again does not go back");
    // A short chunk that is not the last.
    CHECK(ul_chunk(&link, 2, data, 100) == UL_OK && status().error == UL_E_RANGE, "short chunk mid-file: RANGE");

    // BEGIN past $FFFF; ABORT.
    const uint8_t past[8] = {UL_REG_CMD, UL_CMD_BEGIN, 6, 0x00, 0xFF, 0x00, 0x02, 0x00};
    CHECK(link_write(NULL, 0x40, past, sizeof(past)) == 0 && status().error == UL_E_RANGE, "past $FFFF: RANGE");
    CHECK(ul_begin(&link, 7, 0x3000, 1000) == UL_OK && ul_abort(&link, 7) == UL_OK && status().state == UL_STATE_IDLE,
          "ABORT");

    // No chunk for 1 s.
    CHECK(ul_begin(&link, 8, 0x3000, 1000) == UL_OK && ul_chunk(&link, 0, data, 256) == UL_OK, "a start");
    run_ms(990);
    CHECK(status().state == UL_STATE_RECEIVING, "1 s is not yet a timeout");
    run_ms(20);
    CHECK(status().state == UL_STATE_ERROR && status().error == UL_E_TIMEOUT, "then TIMEOUT");
    // A complete session waits for COMMIT longer.
    CHECK(send(9, 0x3000, data, 1000, &s) == UL_OK, "complete");
    run_ms(5000);
    CHECK(status().state == UL_STATE_COMPLETE, "still complete after 5 s");

    // The I2C interrupt stores a newer time than the one the poll began with.
    f.poll_between = false;
    CHECK(ul_begin(&link, 10, 0x3000, 256) == UL_OK, "BEGIN");
    c64load_poll(&t, now - 1);
    CHECK(status().state == UL_STATE_RECEIVING, "BEGIN during a poll: no timeout, state %u", status().state);
    CHECK(ul_chunk(&link, 0, data, 256) == UL_OK && ul_begin(&link, 11, 0x3000, 1000) == UL_OK &&
              ul_chunk(&link, 0, data, 256) == UL_OK,
          "a chunk");
    c64load_poll(&t, now - 1);
    CHECK(status().state == UL_STATE_RECEIVING, "chunk during a poll: no timeout, state %u", status().state);
    CHECK(ul_begin(&link, 12, 0x3000, 256) == UL_OK && ul_chunk(&link, 0, data, 256) == UL_OK &&
              ul_commit(&link, 12, UL_MODE_NONE, 0, c64load_crc32(0, data, 256)) == UL_OK,
          "a COMMIT");
    c64load_poll(&t, now - 1);
    CHECK(status().state == UL_STATE_WAITING, "COMMIT during a poll: still waiting, state %u error %u", status().state,
          status().error);
    CHECK(ul_abort(&link, 12) == UL_OK, "ABORT");
    f.poll_between = true;

    // PEEK.
    memcpy(&ram[0xFFC0], data, 64);
    uint8_t p[64];
    CHECK(ul_peek(&link, 0xFFC0, p, 64) == UL_OK && !memcmp(p, data, 64), "PEEK 64 bytes");
    const uint8_t bad[4] = {UL_REG_PEEK, 0, 0, 65};
    CHECK(link_write(NULL, 0x40, bad, 4) == 0, "PEEK of 65");
    uint8_t one = 0;
    const uint8_t reg = UL_REG_PEEK;
    CHECK(link_write_read(NULL, 0x40, &reg, 1, &one, 1) == 0 && one == 0xFF, "reads 0xFF");

    // The mailbox flags.
    ram[0xCF00] = 0x41;
    ul_status_t st = status();
    CHECK((st.flags & UL_FLAG_REQUEST) && st.req_seq == 0x41, "REQ_SEQ changed: REQUEST, req_seq %02x", st.req_seq);
    CHECK(!(status().flags & UL_FLAG_REQUEST), "cleared by the read");
    CHECK(!(st.flags & UL_FLAG_LAUNCHER), "no magic");
    memcpy(&ram[0xCF04], "LNCH", 4);
    CHECK(status().flags & UL_FLAG_LAUNCHER, "LNCH: LAUNCHER");
    CHECK(c.locks == c.unlocks, "the lock is balanced");
}

static void test_ready_signature(void) {
    c64_power_on();
    u1401_reset();
    CHECK(c64load_ready_now(&t), "the cold start screen");
    ram[0xCC] = 1;
    CHECK(!c64load_ready_now(&t), "cursor off: a program runs");
    ram[0xCC] = 0;
    ram[0xC6] = 1;
    CHECK(!c64load_ready_now(&t), "a key in the buffer");
    ram[0xC6] = 0;
    ram[0xD3] = 3;
    CHECK(!c64load_ready_now(&t), "cursor not in column 0");
    ram[0xD3] = 0;
    ram[0xD6] = 0;
    CHECK(!c64load_ready_now(&t), "cursor on the top row");
    ram[0xD6] = 6;
    // Screen at $0800.
    ram[0x0288] = 0x08;
    CHECK(!c64load_ready_now(&t), "the screen moved, READY. not there");
    memcpy(&ram[0x0800 + 5 * 40], ready_codes, 6);
    CHECK(c64load_ready_now(&t), "the screen at $0800");
    // The flag needs 200 ms.
    u1401_reset();
    ram[0xCC] = 1;
    run_ms(20);
    ram[0xCC] = 0;
    run_ms(150);
    CHECK(!(status().flags & UL_FLAG_READY), "not after 150 ms");
    run_ms(80);
    CHECK(status().flags & UL_FLAG_READY, "after 200 ms");
}

// The supervisor's run flow (launch.c) against U1401's side.
static launch_t l;

static void slog(void *ctx, const char *line) {
    (void)ctx;
    (void)line;
}

static void test_launch(void) {
    c64_power_on();
    u1401_reset();
    launch_config_t cfg;
    launch_default_config(&cfg);
    cfg.link = &link;
    cfg.reset_c64 = c64_reset;
    cfg.c64_running = c64_running;
    cfg.log = slog;
    static uint8_t prg[30002];
    prg[0] = 0x01;
    prg[1] = 0x08;
    const uint32_t n = basic_program(prg + 2, 1200);
    launch_init(&l, &cfg);
    const uint32_t t0 = now;
    CHECK(launch_run_mem(&l, prg, n + 2, false, now), "run a BASIC program");
    for (unsigned i = 0; i < 6000 && l.state != LAUNCH_IDLE; i++) {
        run_ms(1);
        launch_step(&l, now);
    }
    CHECK(l.state == LAUNCH_IDLE && !l.error_text[0] && l.failures == 0, "done: %s", l.error_text);
    CHECK(basic_in_ram(prg + 2, n) && !memcmp(&ram[0x0277], "RUN\r", 4), "loaded, RUN typed");
    CHECK(t.stats.commits == 1 && c.resets == 1, "one commit, one reset");
    CHECK(now - t0 < 2500, "within the boot: %u ms", now - t0);
}

static void cut_next(size_t len) {
    f.writes = 0;
    f.cut_at = 1;
    f.cut_len = len;
}

// A transfer that hangs is given up, and the STOP that frees the bus gives
// U1401 the part of the block that it has: nothing of that may count.
static void test_cut_off(void) {
    c64_power_on();
    u1401_reset();
    uint8_t data[600];
    fill(data, sizeof(data), 77);
    static uint8_t before[65536];
    memcpy(before, ram, sizeof(ram));
    const uint32_t crc = c64load_crc32(0, data, sizeof(data));

    // BEGIN: 8 bytes with the register number.
    unsigned bad = 0;
    for (size_t n = 0; n < 8; n++) {
        CHECK(ul_begin(&link, 1, 0x3000, 600) == UL_OK && ul_chunk(&link, 0, data, 256) == UL_OK, "a session");
        cut_next(n);
        bad += ul_begin(&link, 2, 0x5000, 100) != UL_ERR_LINK;
        const ul_status_t s = status();
        bad += s.session != 1 || s.state != UL_STATE_RECEIVING || s.next_seq != 1;
    }
    CHECK(bad == 0, "a BEGIN cut off anywhere leaves the session as it was: %u", bad);

    // A chunk of 256 bytes and the last one, cut off after every byte.
    CHECK(ul_begin(&link, 3, 0x3000, 600) == UL_OK, "BEGIN");
    for (uint16_t seq = 0; seq < 3; seq++) {
        const unsigned len = seq < 2 ? 256 : 88;
        bad = 0;
        for (size_t n = 0; n < 6u + len; n++) {
            cut_next(n);
            bad += ul_chunk(&link, seq, data + seq * 256u, len) != UL_ERR_LINK;
            const ul_status_t s = status();
            bad += s.state != UL_STATE_RECEIVING || s.next_seq != seq;
        }
        CHECK(bad == 0, "chunk %u cut off anywhere is not taken: %u", seq, bad);
        CHECK(ul_chunk(&link, seq, data + seq * 256u, len) == UL_OK && status().next_seq == seq + 1u,
              "the whole one is, right after it");
    }
    CHECK(status().state == UL_STATE_COMPLETE, "complete");

    // COMMIT: 10 bytes with the register number.
    bad = 0;
    for (size_t n = 0; n < 10; n++) {
        cut_next(n);
        bad += ul_commit(&link, 3, UL_MODE_RAW, 0, crc) != UL_ERR_LINK;
        run_ms(2);
        bad += status().state != UL_STATE_COMPLETE;
    }
    CHECK(bad == 0 && !memcmp(&ram[0x3000], &before[0x3000], 0x1000), "a COMMIT cut off anywhere copies nothing: %u",
          bad);
    CHECK(ul_commit(&link, 3, UL_MODE_RAW, 0, crc) == UL_OK, "the whole one");
    run_ms(2);
    CHECK(status().state == UL_STATE_COMMITTED && !memcmp(&ram[0x3000], data, sizeof(data)), "copies the file");

    // The run flow: a hang in the BEGIN, in a chunk, after the last byte of
    // one, and in the COMMIT. It ends with an error, no byte of the file is
    // in RAM, and the next run works.
    static const struct {
        const char *what;
        unsigned at;
        size_t len;
    } cuts[] = {{"BEGIN", 1, 5}, {"a chunk", 4, 100}, {"a chunk, all of it there", 4, 262}, {"COMMIT", 0, 7},
                {"COMMIT, all of it there", 0, 10}};
    static uint8_t prg[8002];
    prg[0] = 0x01;
    prg[1] = 0x08;
    const uint32_t n = basic_program(prg + 2, 200);
    for (size_t i = 0; i < sizeof(cuts) / sizeof(cuts[0]); i++) {
        c64_power_on();
        u1401_reset();
        launch_config_t cfg;
        launch_default_config(&cfg);
        cfg.link = &link;
        cfg.reset_c64 = c64_reset;
        cfg.c64_running = c64_running;
        cfg.log = slog;
        launch_init(&l, &cfg);
        f.cut_at = cuts[i].at ? cuts[i].at : 2u + (n + 255u) / 256u;
        f.cut_len = cuts[i].len;
        (void)launch_run_mem(&l, prg, n + 2, false, now);
        for (unsigned k = 0; k < 6000 && l.state != LAUNCH_IDLE; k++) {
            run_ms(1);
            launch_step(&l, now);
        }
        CHECK(l.state == LAUNCH_IDLE && l.failures == 1 && !strcmp(l.error_text, "LINK ERROR"), "%s: %s",
              cuts[i].what, l.error_text);
        run_ms(8000);
        CHECK(t.stats.commits == 0 && ram[0x0801] == 0 && ram[0x0802] == 0 && t.state == C64LOAD_IDLE,
              "%s: nothing in RAM, no session left (state %u)", cuts[i].what, t.state);
        CHECK(launch_run_mem(&l, prg, n + 2, false, now), "%s: the next run", cuts[i].what);
        for (unsigned k = 0; k < 6000 && l.state != LAUNCH_IDLE; k++) {
            run_ms(1);
            launch_step(&l, now);
        }
        CHECK(!l.error_text[0] && l.failures == 1 && basic_in_ram(prg + 2, n) && t.stats.commits == 1,
              "%s: which works: %s", cuts[i].what, l.error_text);
    }
}

int main(void) {
    const struct {
        const char *name;
        void (*fn)(void);
    } tests[] = {
        {"CRC", test_crc},
        {"RAW commits", test_raw},
        {"commit at READY", test_run_modes},
        {"link during a commit", test_link_during_commit},
        {"timing a commit", test_bench},
        {"cold reset during a commit", test_ram_cleared},
        {"protocol", test_protocol},
        {"READY signature", test_ready_signature},
        {"supervisor run flow", test_launch},
        {"transfers cut off", test_cut_off},
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        const int before = failures;
        printf("%s\n", tests[i].name);
        tests[i].fn();
        if (failures != before) {
            printf("  %d failed\n", failures - before);
        }
    }
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
