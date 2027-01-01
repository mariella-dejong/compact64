// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Bench measurement for #408: does the emulated 1541 (Compact64Drive) keep up
// with real time on a core of its own? Core 1 runs the whole drive with the ROM
// of its host test (tools/drive1541/test/rom.s). Core 0 plays the serial bus
// and the host, one step per microsecond, all in RAM: no pin is used. The host
// reads and writes sectors with the cycle-counted transfer and checks every
// byte; where the drive is late, it reads the wrong bits.
//
// The time stands still between two accesses, as core 0 then serves the USB.
//
// Commands (one per line):
//   info        firmware and clock
//   run [n]     n rounds (default 4): each reads 9 sectors all over the disk
//               and writes one

#include <disk1541.h>
#include <stdlib.h>
#include <string.h>

#include "hardware/clocks.h"
#include "hardware/sync.h"
#include "hardware/structs/systick.h"
#include "hardware/structs/m33.h"

#if __has_include("drive_rom.h")
#include "drive_rom.h"
#else
#error "drive_rom.h is missing: build with firmware/build.sh drive-speed"
#endif

#define FAST(f) __not_in_flash_func(f)

static d1541_t drive;
static disk1541_t disk;
static uint32_t clocks;  // per cycle of the drive

// ---- The disk: 40 sectors are enough, they repeat ----

static uint8_t image[40][256];
static volatile uint32_t written_n;
static const uint8_t *FAST(get)(void *, unsigned t, unsigned s) { return t <= 35 ? image[(t * 21u + s) % 40u] : nullptr; }
static void FAST(put)(void *, unsigned t, unsigned s, const uint8_t *b) {
    uint8_t *const to = image[(t * 21u + s) % 40u];
    for (unsigned i = 0; i < 256; i++) {
        to[i] = b[i];
    }
    written_n = written_n + 1;
}
static gcr_disk_t floppy = {nullptr, get, put, nullptr, {'C', '6'}};

// ---- The bus, one step per microsecond ----

static volatile uint8_t bus[256];  // the lines in each cycle
static volatile uint32_t seen;     // the last cycle that has come
static struct {
    uint32_t cycle;
    uint8_t out;
} outs[64];  // what the drive pulls, from that cycle on
static volatile uint32_t out_put, out_got;

static inline uint32_t dwt() { return m33_hw->dwt_cyccnt; }
static void start_dwt() {
    m33_hw->demcr |= M33_DEMCR_TRCENA_BITS;
    m33_hw->dwt_ctrl |= M33_DWT_CTRL_CYCCNTENA_BITS;
}

static struct {
    uint32_t looks, late_max, late_at, late_pc;  // late: in cycles
    uint32_t late[5];                            // looks at least 1, 2, 4, 8, 16 cycles late
    uint32_t pulls, pull_late, pull_max;
    uint32_t disk_n, disk_max, core0_late;
    uint32_t disk_over[4];  // calls longer than 150, 300, 600, 1200 clocks
    uint32_t max_cycles, max_half, max_half0, max_sec, max_sec0, max_wr;  // the longest call
    uint64_t busy, in_disk;  // clocks
} st;

// ---- The host ----

static uint8_t host_pulls;
static uint8_t drive_out;
static inline uint8_t lines() { return host_pulls | d1541_pulls(drive_out, host_pulls); }

static uint8_t to_send[7 + 325], received[1 + 325];
static uint32_t send_n, sent_bits, want_n, got_n, pair_n;
static enum { REST, BEGIN1, BEGIN2, BIT_LOW, BIT_HIGH, READY, GO, PAIR, HOLD, STUCK } hs;
static uint32_t host_next, ready_since;
static bool busy;

static void FAST(host_step)() {
    const uint32_t c = host_next;
    switch (hs) {
    case REST:
    case STUCK:
        host_next = c + 1000;
        if (!busy) {
            return;
        }
        host_pulls = D1541_CLK;
        host_next = c + 100;
        hs = BEGIN1;
        return;
    case BEGIN1:
        host_pulls = 0;
        host_next = c + 100;
        sent_bits = 0;
        hs = BEGIN2;
        return;
    case BEGIN2:
    case BIT_HIGH:
        if (sent_bits == 8 * send_n) {
            host_pulls = D1541_CLK;
            host_next = c + 5;
            ready_since = c;
            got_n = 0;
            hs = READY;
            return;
        }
        host_pulls = (uint8_t)(D1541_CLK | (to_send[sent_bits / 8] >> (7 - sent_bits % 8) & 1 ? D1541_DATA : 0));
        sent_bits++;
        host_next = c + 60;
        hs = BIT_LOW;
        return;
    case BIT_LOW:
        host_pulls = 0;
        host_next = c + 60;
        hs = BIT_HIGH;
        return;
    case READY:
        host_next = c + 4;
        if (lines() & D1541_DATA) {
            host_next = c + 20 + (c & 15u);
            hs = GO;
        } else if (c - ready_since > 3000000u) {
            hs = STUCK;
            busy = false;
        }
        return;
    case GO:
        host_pulls = 0;
        host_next = c + 17;
        pair_n = 0;
        hs = PAIR;
        return;
    case PAIR: {
        const uint8_t l = lines();
        received[got_n] = (uint8_t)(received[got_n] << 2 | (l & D1541_CLK ? 2 : 0) | (l & D1541_DATA ? 1 : 0));
        host_next = c + 14;
        if (++pair_n == 4) {
            hs = HOLD;
        }
        return;
    }
    case HOLD:
        host_pulls = D1541_CLK;
        host_next = c + 30;
        ready_since = c;
        hs = READY;
        if (++got_n == want_n) {
            hs = REST;
            __dmb();
            busy = false;
        }
        return;
    }
}

static uint32_t working_since;
#ifdef DS_PROFILE
static uint32_t last_now;
static struct {
    uint32_t clocks, cycles, n;
} prof[0x400];  // the ROM is shorter than 1 KB
#endif

static uint8_t FAST(sync_bus)(void *, uint32_t cycle) {
    st.looks++;
    {
        const uint32_t now = dwt(), n = now - working_since;
        st.busy += n;
        working_since = now;
#ifdef DS_PROFILE
        const uint32_t pc = drive.pc & 0x3FFu;
        prof[pc].clocks += n;
        prof[pc].cycles += drive.now - last_now;
        prof[pc].n++;
        last_now = drive.now;
#endif
    }
    const int32_t late = (int32_t)(seen - cycle);
    if (late <= 0) {
        while ((int32_t)(seen - cycle) < 0) {
        }
        working_since = dwt();
    } else {
        for (unsigned i = 0; i < 5 && late >= 1 << i; i++) {
            st.late[i]++;
        }
        if ((uint32_t)late > st.late_max) {
            st.late_max = (uint32_t)late;
            st.late_at = cycle;
            st.late_pc = drive.pc;
        }
    }
    __dmb();
#ifndef DS_NO_RECORD
    // As drive_1541.cpp: the model looks up the next ones by itself. (So the looks
    // that are counted here are the calls.)
    drive.seen = late > 16 ? cycle + 16u : cycle + (uint32_t)(late > 0 ? late : 0);
#endif
    return bus[cycle % 256u];
}
static void FAST(pull)(void *, uint32_t cycle, uint8_t out) {
    const int32_t late = (int32_t)(seen - cycle) + 1;
    st.pulls++;
    if (late > 0) {
        st.pull_late++;
        if ((uint32_t)late > st.pull_max) {
            st.pull_max = (uint32_t)late;
        }
    }
    outs[out_put % 64u] = {cycle, out};
    __dmb();
    out_put = out_put + 1;
}
static void FAST(move)(void *ctx, d1541_disk_t *d) {
    const uint32_t cyc = d->cycles, half0 = disk.gcr.half, sec0 = disk.gcr.sec, w0 = written_n;
    const uint32_t from = dwt();
    disk1541_move((disk1541_t *)ctx, d);
    const uint32_t n = dwt() - from;
    st.in_disk += n;
    st.disk_n++;
    for (unsigned i = 0; i < 4 && n > 150u << i; i++) {
        st.disk_over[i]++;
    }
    if (n > st.disk_max) {
        st.disk_max = n;
        st.max_cycles = cyc;
        st.max_half0 = half0;
        st.max_half = disk.gcr.half;
        st.max_sec0 = sec0;
        st.max_sec = disk.gcr.sec;
        st.max_wr = written_n - w0;
    }
}

// ---- Core 1 ----

static volatile bool go;

static void FAST(run_drive)() {
    save_and_disable_interrupts();
    start_dwt();
    d1541_reset(&drive, 10);
    working_since = dwt();
    for (;;) {
        d1541_run(&drive, drive.now + 1000);
    }
}

bool core1_separate_stack = true;
void setup1() {
    while (!go) {
        tight_loop_contents();
    }
}
void loop1() { run_drive(); }

// ---- Core 0 ----

static void header(unsigned t, unsigned s, uint8_t *o) {
    const uint8_t h[4] = {8, (uint8_t)(t ^ s ^ 'C' ^ '6'), (uint8_t)s, (uint8_t)t};
    gcr_encode(h, o);
}
static void encode(const uint8_t *b, uint8_t *g) {
    static uint8_t o[260];
    memset(o, 0, sizeof(o));
    o[0] = 7;
    memcpy(o + 1, b, 256);
    for (unsigned i = 0; i < 256; i++) {
        o[257] ^= b[i];
    }
    for (unsigned i = 0; i < 65; i++) {
        gcr_encode(o + 4 * i, g + 5 * i);
    }
}
// The bus and the host, until the host is done.
static bool FAST(run_bus)() {
    const uint32_t irq = save_and_disable_interrupts();
    uint32_t c = seen, due = dwt() + clocks;
    while (busy) {
        c++;
        while ((int32_t)(dwt() - due) < 0) {
        }
        if (dwt() - due > clocks) {
            st.core0_late++;
        }
        due += clocks;
        while (out_got != out_put && (int32_t)(c - outs[out_got % 64u].cycle) >= 0) {
            drive_out = outs[out_got % 64u].out;
            out_got = out_got + 1;
        }
        if ((int32_t)(c - host_next) >= 0) {
            host_step();
        }
        bus[c % 256u] = lines();
        __dmb();
        seen = c;
    }
    restore_interrupts(irq);
    return hs != STUCK;
}
static bool access(unsigned what, unsigned t, unsigned s, const uint8_t *data) {
    to_send[0] = (uint8_t)what;
    to_send[1] = (uint8_t)t;
    header(t, s, to_send + 2);
    send_n = 7;
    want_n = 326;
    if (what == 2) {
        encode(data, to_send + 7);
        send_n = 7 + 325;
        want_n = 1;
    }
    __dmb();
    hs = REST;
    host_next = seen + 100;
    busy = true;
    return run_bus() && received[0] == 0;
}

static void measure(const char *name, unsigned what, unsigned rounds, unsigned *bad) {
    static const uint8_t tracks[9] = {18, 1, 35, 17, 24, 25, 30, 31, 2};
    static uint8_t data[256], want[325];
    memset(&st, 0, sizeof(st));  // the drive waits
    const uint32_t from = seen;
    for (unsigned r = 0; r < rounds; r++) {
        const unsigned t = tracks[r % 9], s = r * 5 % 17;
        if (what == 2) {
            for (unsigned i = 0; i < 256; i++) {
                data[i] = (uint8_t)rand();
            }
            const uint32_t before = written_n;
            const bool ok = access(2, t, s, data);
            *bad += !(ok && written_n == before + 1 && !memcmp(get(nullptr, t, s), data, 256));
        } else {
            encode(get(nullptr, t, s), want);
            const bool ok = access(1, t, s, nullptr);
            *bad += !(ok && !memcmp(received + 1, want, 325));
        }
    }
    const uint32_t cycles = seen - from;
    const uint32_t hundredths = (uint32_t)(st.busy * 100 / cycles), head = (uint32_t)(st.in_disk * 100 / cycles);
    Serial.printf("%s cycles=%lu clocks_per_cycle=%lu.%02lu of %lu (disk %lu.%02lu, %lu calls, longest %lu) bad=%u of %u\n",
                  name, (unsigned long)cycles, (unsigned long)(hundredths / 100), (unsigned long)(hundredths % 100),
                  (unsigned long)clocks, (unsigned long)(head / 100), (unsigned long)(head % 100),
                  (unsigned long)st.disk_n, (unsigned long)st.disk_max, *bad, rounds);
    Serial.printf("  disk calls over 1us=%lu 2us=%lu 4us=%lu 8us=%lu; longest: cycles=%lu half %lu>%lu sector %lu>%lu written=%lu\n",
                  (unsigned long)st.disk_over[0], (unsigned long)st.disk_over[1], (unsigned long)st.disk_over[2],
                  (unsigned long)st.disk_over[3], (unsigned long)st.max_cycles, (unsigned long)st.max_half0,
                  (unsigned long)st.max_half, (unsigned long)st.max_sec0, (unsigned long)st.max_sec, (unsigned long)st.max_wr);
    Serial.printf("  looks=%lu late by 1us=%lu 2us=%lu 4us=%lu 8us=%lu 16us=%lu, most %lu us at pc=%04lx; "
                  "outputs=%lu late=%lu most %lu us; core0_late=%lu\n",
                  (unsigned long)st.looks, (unsigned long)st.late[0], (unsigned long)st.late[1],
                  (unsigned long)st.late[2], (unsigned long)st.late[3], (unsigned long)st.late[4],
                  (unsigned long)st.late_max, (unsigned long)st.late_pc, (unsigned long)st.pulls,
                  (unsigned long)st.pull_late, (unsigned long)st.pull_max, (unsigned long)st.core0_late);
}

// The bare model with hooks that do nothing, core 1 idle: clocks for n cycles.
static uint8_t FAST(no_sync)(void *, uint32_t cycle) {
    drive.seen = cycle + 16u;
    return 0;
}
static void FAST(no_pull)(void *, uint32_t, uint8_t) {}
static void FAST(no_disk)(void *, d1541_disk_t *d) {
    d->byte_ready = 0;
    d->sync = 1;
    d->quiet = 1000;
}
static uint32_t FAST(free_run)(uint32_t n) {
    const uint32_t irq = save_and_disable_interrupts();
    const uint32_t from = dwt();
    d1541_run(&drive, drive.now + n);
    const uint32_t t = dwt() - from;
    restore_interrupts(irq);
    return t;
}
static uint32_t bare[6];
static void bare_model() {
    static d1541_hooks_t none = {no_sync, no_pull, no_disk, nullptr};
    static d1541_hooks_t head = {no_sync, no_pull, move, &disk};
    for (unsigned k = 0; k < 2; k++) {
        d1541_init(&drive, drive_rom, 8, k ? &head : &none);
#ifndef DS_NO_RECORD
        d1541_record(&drive, (const uint8_t *)bus, 0, 0);
#endif
        d1541_reset(&drive, 10);
        free_run(100000);  // past the start
        bare[3 * k] = free_run(1000000) / 10000;
        bare[3 * k + 1] = drive.pc;
        drive.via[0].ier = 0;
        bare[3 * k + 2] = free_run(1000000) / 10000;
    }
}

void setup() {
    Serial.begin(115200);
    clocks = clock_get_hz(clk_sys) / 1000000u;
    for (auto &s : image) {
        for (auto &b : s) {
            b = (uint8_t)rand();
        }
    }
    disk1541_init(&disk);
    disk1541_set_disk(&disk, &floppy);
    start_dwt();
    bare_model();
    disk1541_init(&disk);
    disk1541_set_disk(&disk, &floppy);
    static d1541_hooks_t hooks = {sync_bus, pull, move, &disk};
    d1541_init(&drive, drive_rom, 8, &hooks);
#ifndef DS_NO_RECORD
    d1541_record(&drive, (const uint8_t *)bus, 0, 0);
#endif
    start_dwt();
    __dmb();
    go = true;
}

void loop() {
    static char line[40];
    static unsigned n;
    while (Serial.available()) {
        const char c = (char)Serial.read();
        if (c != '\n' && c != '\r') {
            if (n < sizeof(line) - 1) {
                line[n++] = c;
            }
            continue;
        }
        line[n] = 0;
        if (n == 0) {
            continue;
        }
        n = 0;
        if (!strcmp(line, "info")) {
            Serial.printf("drive-speed clk_sys=%lu drive_bytes=%u disk_bytes=%u jam=%d\n",
                          (unsigned long)clock_get_hz(clk_sys), (unsigned)sizeof(drive), (unsigned)sizeof(disk), drive.jam);
            Serial.printf("bare, 1/100 clocks per cycle: %lu at %lx, no ATN interrupt %lu; with the disk %lu at %lx, %lu\n",
                          (unsigned long)bare[0], (unsigned long)bare[1], (unsigned long)bare[2], (unsigned long)bare[3],
                          (unsigned long)bare[4], (unsigned long)bare[5]);
        } else if (!strncmp(line, "run", 3)) {
            const unsigned rounds = line[3] ? (unsigned)atoi(line + 4) : 4;
            unsigned bad = 0;
            measure("read", 1, rounds * 9, &bad);
            measure("write", 2, rounds, &bad);
#ifdef DS_PROFILE
            for (unsigned i = 0; i < 0x400; i++) {
                if (prof[i].n > 2000) {
                    Serial.printf("prof %03x n=%lu cycles=%lu clocks=%lu\n", i, (unsigned long)prof[i].n,
                                  (unsigned long)prof[i].cycles, (unsigned long)prof[i].clocks);
                }
            }
#endif
            Serial.printf("done bad=%u jam=%d\n", bad, drive.jam);
        } else {
            Serial.println("error commands: info, run [n]");
        }
    }
}
