// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of the virtual drive (#99): firmware/supervisor/iec.c (the
// bus), dos.c and d64.c, against a model of the C64's side of the serial
// bus. The model follows the KERNAL's serial routines (LISTN, TALK, SECND,
// TKSA, CIOUT, ACPTR, UNTLK, UNLSN and LOAD, SAVE, OPEN, CLOSE on top), with
// their timeouts and approximate cycle counts, and the C64's CPU stops for
// the VIC-II's bad lines (40 us every 504 us on PAL) when a test asks. Time
// is in microseconds; the device is called every `dev_poll` us, as the
// supervisor's core 1 loop calls it. The disk is a .d64 image in memory,
// built by the test.

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d64.h"
#include "dos.h"
#include "drive_reset.h"
#include "iec.h"

static int failures, checks;
static bool verbose;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        checks++;                                           \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("  FAIL %s:%d: ", __func__, __LINE__);   \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

// ---- Disk image ----

static uint8_t disk[D64_SIZE];
static unsigned next_track = 1, next_sector = 0;

static uint8_t *sec(unsigned t, unsigned s) { return disk + d64_offset(t, s); }

static unsigned reads;  // sectors read by the drive
static unsigned reads_pending;  // ... while a CD: was pending: must stay 0
static unsigned reads_held;     // ... while the DOS was held for a flash write: must stay 0
static iec_t iec;
static bool mount_pending(void);

static int img_read(void *ctx, unsigned t, unsigned s, uint8_t *buf) {
    long o = d64_offset(t, s);
    if (o < 0 || o >= (long)D64_SIZE) {
        return -1;
    }
    memcpy(buf, (uint8_t *)ctx + o, 256);
    reads++;
    if (mount_pending()) {
        reads_pending++;
    }
    if (iec.hold_dos) {
        reads_held++;
    }
    return 0;
}

static vd_image_t image = {disk, img_read, NULL};
// A second disk for CD:, made by make_other_disk().
static uint8_t disk2[D64_SIZE];
static vd_image_t image2 = {disk2, img_read, NULL};

static void pad_name(uint8_t *dst, const char *name) {
    memset(dst, 0xA0, 16);
    memcpy(dst, name, strlen(name));
}

static void bam_use(unsigned t, unsigned s) {
    uint8_t *bam = sec(18, 0);
    uint8_t *map = &bam[4 * t + 1 + s / 8];
    if (*map & (1u << (s % 8))) {
        *map &= (uint8_t)~(1u << (s % 8));
        bam[4 * t]--;
    }
}

static void format(const char *name, const char *id) {
    memset(disk, 0, sizeof(disk));
    uint8_t *bam = sec(18, 0);
    bam[0] = 18;
    bam[1] = 1;
    bam[2] = 0x41;
    for (unsigned t = 1; t <= D64_TRACKS; t++) {
        const unsigned n = d64_sectors(t);
        bam[4 * t] = (uint8_t)n;
        for (unsigned s = 0; s < n; s++) {
            bam[4 * t + 1 + s / 8] |= (uint8_t)(1u << (s % 8));
        }
    }
    pad_name(&bam[0x90], name);
    memset(&bam[0xA0], 0xA0, 11);
    bam[0xA2] = (uint8_t)id[0];
    bam[0xA3] = (uint8_t)id[1];
    bam[0xA5] = '2';
    bam[0xA6] = 'A';
    bam_use(18, 0);
    bam_use(18, 1);
    sec(18, 1)[1] = 0xFF;
    next_track = 1;
    next_sector = 0;
}

static void alloc(uint8_t *t, uint8_t *s) {
    if (next_sector >= d64_sectors(next_track)) {
        next_track++;
        next_sector = 0;
        if (next_track == 18) {
            next_track++;
        }
    }
    *t = (uint8_t)next_track;
    *s = (uint8_t)next_sector++;
    bam_use(*t, *s);
}

// A new directory entry: 8 per sector in 18/1, 18/2, ...
static uint8_t *dir_slot(void) {
    unsigned s = 1;
    for (;;) {
        uint8_t *d = sec(18, s);
        for (unsigned i = 0; i < 8; i++) {
            if (d[32 * i + 2] == 0 && d[32 * i + 3] == 0) {
                return &d[32 * i];
            }
        }
        if (d[0] == 0) {
            d[0] = 18;
            d[1] = (uint8_t)(s + 1);
            bam_use(18, s + 1);
            sec(18, s + 1)[1] = 0xFF;
        }
        s = d[1];
    }
}

// Type byte as in the directory: 0x82 for a closed PRG.
static void add_file(const char *name, uint8_t type, const uint8_t *data, unsigned len) {
    uint8_t *e = dir_slot();
    uint8_t t, s;
    alloc(&t, &s);
    e[2] = type;
    e[3] = t;
    e[4] = s;
    pad_name(&e[5], name);
    unsigned blocks = 0;
    unsigned pos = 0;
    for (;;) {
        uint8_t *b = sec(t, s);
        const unsigned n = len - pos > 254 ? 254 : len - pos;
        memcpy(&b[2], data + pos, n);
        pos += n;
        blocks++;
        if (pos == len) {
            b[0] = 0;
            b[1] = (uint8_t)(n + 1);
            break;
        }
        alloc(&t, &s);
        b[0] = t;
        b[1] = s;
    }
    e[30] = (uint8_t)blocks;
    e[31] = (uint8_t)(blocks >> 8);
}

static uint8_t hello[302], game[5002], exact[254], two[508];
static const uint8_t one[1] = {0x42}, tiny[3] = {0x00, 0xC0, 0x99};

static void fill(uint8_t *p, unsigned n, uint16_t addr, uint32_t seed) {
    p[0] = (uint8_t)addr;
    p[1] = (uint8_t)(addr >> 8);
    for (unsigned i = 2; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        p[i] = (uint8_t)(seed >> 16);
    }
}

static void make_disk(void) {
    format("TEST DISK", "64");
    fill(hello, sizeof(hello), 0x0801, 1);
    fill(game, sizeof(game), 0xC000, 2);
    fill(exact, sizeof(exact), 0x2000, 3);
    fill(two, sizeof(two), 0x3000, 4);
    add_file("HELLO", 0x82, hello, sizeof(hello));
    add_file("GAME", 0x82, game, sizeof(game));
    add_file("ONE", 0x81, one, sizeof(one));
    add_file("TINY", 0x82, tiny, sizeof(tiny));
    add_file("GONE", 0x00, tiny, sizeof(tiny));  // scratched: not listed
    add_file("EXACT", 0x82, exact, sizeof(exact));
    add_file("TWO", 0x82, two, sizeof(two));
    add_file("OPEN", 0x02, tiny, sizeof(tiny));  // not closed: *PRG
    add_file("LOCKED", 0xC2, tiny, sizeof(tiny));
    add_file("NOTES", 0x81, tiny, sizeof(tiny));  // ninth entry: second directory sector
    add_file("TOOLS", 0x83, tiny, sizeof(tiny));
}

// ---- Bus ----

static uint32_t now;
static uint8_t c64;   // the C64's pulls: IEC_ATN, IEC_CLK, IEC_DATA
static uint8_t dev;   // the device's pulls
static dos_t dos;
static iec_timing_t timing;
static unsigned dev_poll = 1;  // the device is called every dev_poll us
static bool badlines;
static unsigned dma_phase;

// Measurements at the bus.
static bool meas_bits;                 // the C64 is in ACPTR's bit loop
static uint32_t t_clk_rel, t_clk_pull;
static uint32_t tv_min, ts_min;        // talker: CLK released, CLK pulled within a byte
static uint32_t atn_t, atn_max;        // ATN pulled to DATA pulled by the device
static bool atn_wait;
static uint32_t ack_t, tbb_min;        // the C64's frame handshake to the next byte
static bool ack_wait;
static uint8_t prev_bus;

// A line the device releases reads low for rise_us more: the time it
// takes to rise through the pull-ups into the cable (0: at once).
static unsigned rise_us;
static uint32_t dev_release_t[2];  // CLK, DATA

static uint8_t lag(void) {
    uint8_t l = 0;
    if (rise_us && now - dev_release_t[0] < rise_us) {
        l |= IEC_CLK;
    }
    if (rise_us && now - dev_release_t[1] < rise_us) {
        l |= IEC_DATA;
    }
    return l;
}

static uint8_t bus(void) { return (uint8_t)(c64 | dev | lag()); }

// The image changer on core 0, for CD: (drive.h): it answers mount_delay_us
// after the request with mount_answer (0: there is none).
static unsigned mount_delay_us, mount_wait, mount_calls;
static const vd_image_t *mount_answer;
static bool mount_answer_ok;
static char mount_seen[DOS_NAME_MAX];

static bool mount_pending(void) { return dos.mount_pending; }

// A flash write on core 0 (#111): the DOS is held for hold_us of every
// hold_every_us (0: never).
static unsigned hold_every_us, hold_us;
// What drive_sd_test.c does once per microsecond (core 0 with the SD card).
static void (*tick_hook)(void);

// ~RESET (drive.cpp and sv_hw_reset_fell()): a pulse from outside that resets
// the C64, wherever its code is (longjmp), and the two cores' view of it. Core
// 1 is away from its loop around the pulse, as in a call of the DOS, or not.
#define PULSE_US 20u
static uint32_t reset_at;            // the pulse begins; 0: none
static uint32_t core0_late;          // ... and core 0 clears the latch this much later
static bool core1_away;
static jmp_buf c64_reset;
static uint32_t pulse_t, core0_at;   // 0: not now
static bool pulse_low, latched;
static uint32_t taken;
static drive_reset_t reset_look;
static unsigned resets, looks_low;
static void (*reset_hook)(void);     // the handshake for CD:, drive_sd_test.c

static void reset_cores(void) {
    if (pulse_low && now - pulse_t >= PULSE_US) {
        pulse_low = false;
    }
    if (core0_at && now == core0_at) {
        core0_at = 0;
        latched = false;
        taken++;
    }
}

// Core 1's look at ~RESET; true: nothing else in this pass.
static bool reset_core1(void) {
    looks_low += pulse_low;
    if (drive_reset_look(&reset_look, taken, latched, pulse_low)) {
        const iec_stats_t keep = iec.stats;
        const bool can_mount = dos.can_mount;
        resets++;
        dos_reset(&dos, dos.img, dos.device);
        dos.can_mount = can_mount;
        iec_init(&iec, &dos, &timing);
        iec.stats = keep;
        dev = 0;
        if (reset_hook) {
            reset_hook();
        }
        return true;
    }
    return pulse_low;
}

static void tick(void) {
    now++;
    reset_cores();
    const bool away = core1_away && reset_at && now - (reset_at - PULSE_US) < 3 * PULSE_US;
    if (hold_every_us) {
        iec.hold_dos = now % hold_every_us < hold_us;
    }
    if (now % dev_poll == 0 && !away && !reset_core1()) {
        const uint8_t before = dev;
        dev = iec_step(&iec, now, bus());
        if ((before & IEC_CLK) && !(dev & IEC_CLK)) {
            dev_release_t[0] = now;
        }
        if ((before & IEC_DATA) && !(dev & IEC_DATA)) {
            dev_release_t[1] = now;
        }
    }
    if (dos.mount_pending && mount_delay_us && ++mount_wait >= mount_delay_us) {
        mount_wait = 0;
        mount_calls++;
        memcpy(mount_seen, dos.mount_name, sizeof(mount_seen));
        dos_mount_done(&dos, mount_answer, mount_answer_ok ? DOS_OK : DOS_NOT_FOUND);
    }
    if (tick_hook) {
        tick_hook();
    }
    const uint8_t l = bus();
    if ((l & IEC_CLK) && !(prev_bus & IEC_CLK)) {  // CLK pulled
        if (meas_bits && t_clk_rel && now - t_clk_rel < tv_min) {
            tv_min = now - t_clk_rel;
        }
        t_clk_pull = now;
    }
    if (!(l & IEC_CLK) && (prev_bus & IEC_CLK)) {  // CLK released
        if (meas_bits && t_clk_pull && now - t_clk_pull < ts_min) {
            ts_min = now - t_clk_pull;
        }
        if (ack_wait && iec.mode == IEC_TX) {
            if (now - ack_t < tbb_min) {
                tbb_min = now - ack_t;
            }
            ack_wait = false;
        }
        t_clk_rel = now;
    }
    if ((c64 & IEC_ATN) && !(prev_bus & IEC_ATN)) {
        atn_t = now;
        atn_wait = true;
    }
    if (atn_wait && (dev & IEC_DATA)) {
        if (now - atn_t > atn_max) {
            atn_max = now - atn_t;
        }
        atn_wait = false;
    }
    prev_bus = l;
    if (reset_at && now == reset_at) {
        pulse_t = now;
        pulse_low = latched = true;
        core0_at = now + core0_late;
        longjmp(c64_reset, 1);
    }
}

static bool stalled(void) { return badlines && (now + dma_phase) % 504u < 40u; }

// n us of C64 CPU time.
static void cpu(unsigned n) {
    while (n--) {
        while (stalled()) {
            tick();
        }
        tick();
    }
}

static void power_on(uint8_t device) {
    dos_reset(&dos, &image, device);
    iec_init(&iec, &dos, &timing);
    c64 = 0;
    dev = 0;
    cpu(10);
}

static void meas_reset(void) {
    tv_min = ts_min = tbb_min = 0xFFFFFFFFu;
    atn_max = 0;
    atn_wait = ack_wait = false;
    t_clk_rel = t_clk_pull = 0;
}

// ---- KERNAL model ----

static uint8_t st;           // STATUS
static bool c3po, r2d2;      // a byte buffered by CIOUT; send it with EOI
static uint8_t bsour;
static bool hung;            // a wait that the real KERNAL makes forever ran out
// ISOUR: from CLKHI's store to the next one, Tv, is 10 us of the model's
// CLKHI plus c64_tv: 16 for the KERNAL's 26 cycles (RTS, 4 NOPs, LDA, AND,
// ORA, STA), 10 for the chart's minimum of 20 us.
#define C64_TV_KERNAL 16u
#define C64_TV_MIN 10u
static unsigned c64_tv = C64_TV_KERNAL;

static uint32_t hang_us = 200000u;

// One look at $DD00 (LDA), and the lines it reads.
static uint8_t rd(void) {
    cpu(1);
    return bus();
}

// JSR CLKHI and the like: about 20 cycles, the store in the middle.
static void lines(uint8_t pull, uint8_t release) {
    cpu(10);
    c64 = (uint8_t)((c64 | pull) & ~release);
    cpu(10);
}
static void clkhi(void) { lines(0, IEC_CLK); }
static void clklo(void) { lines(IEC_CLK, 0); }
static void datahi(void) { lines(0, IEC_DATA); }
static void datalo(void) { lines(IEC_DATA, 0); }
static void atn_on(void) { lines(IEC_ATN, 0); }
static void scatn(void) { lines(0, IEC_ATN); }

// Polls every `loop` us until `mask` is pulled (or released); false on
// `timeout` (0: none, as in the KERNAL, but hang_us here).
static bool wait_line(uint8_t mask, bool pulled, unsigned loop, uint32_t timeout, uint8_t *seen) {
    const uint32_t t0 = now;
    for (;;) {
        const uint8_t l = rd();
        if (((l & mask) != 0) == pulled) {
            if (seen) {
                *seen = l;
            }
            return true;
        }
        if (now - t0 >= (timeout ? timeout : hang_us)) {
            if (!timeout) {
                hung = true;
            }
            return false;
        }
        cpu(loop);
    }
}

static void dladlh(void) {
    cpu(50);
    clkhi();
    datahi();
}

static void dlabye(void) {
    scatn();
    dladlh();
}

static void isour(void) {
    datahi();
    if (!(rd() & IEC_DATA)) {  // nobody pulls DATA: DEVICE NOT PRESENT
        st |= 0x80;
        dlabye();
        return;
    }
    clkhi();
    if (r2d2) {  // EOI: wait for ready for data, then for its acknowledge
        if (!wait_line(IEC_DATA, false, 20, 0, NULL) || !wait_line(IEC_DATA, true, 20, 0, NULL)) {
            return;
        }
    }
    if (!wait_line(IEC_DATA, false, 20, 0, NULL)) {  // ready for data
        return;
    }
    clklo();
    uint8_t b = bsour;
    for (unsigned i = 0; i < 8; i++) {
        if (rd() & IEC_DATA) {  // the listener must not hold DATA here
            st |= 0x03;
            dlabye();
            return;
        }
        cpu(6);
        if (b & 1) {
            datahi();
        } else {
            datalo();
        }
        b >>= 1;
        clkhi();
        cpu(c64_tv);
        c64 = (uint8_t)((c64 | IEC_CLK) & ~IEC_DATA);  // one store: DATA released, CLK pulled
        cpu(8);
    }
    if (!wait_line(IEC_DATA, true, 30, 1024, NULL)) {  // frame handshake within 1 ms
        st |= 0x03;
        dlabye();
    }
}

static void isoura(void) {
    clklo();
    datahi();
    cpu(930);  // W1MS
    isour();
}

static void list1(uint8_t a) {
    if (c3po) {
        r2d2 = true;
        isour();
        c3po = r2d2 = false;
    }
    bsour = a;
    datahi();
    if (a == 0x3F) {
        clkhi();
    }
    atn_on();
    isoura();
}

static void listn(uint8_t fa) { list1(fa | 0x20); }
static void talk(uint8_t fa) { list1(fa | 0x40); }

static void secnd(uint8_t sa) {
    bsour = sa;
    isoura();
    scatn();
}

static void tksa(uint8_t sa) {
    bsour = sa;
    isoura();
    datalo();
    scatn();
    clkhi();
    wait_line(IEC_CLK, true, 20, 0, NULL);  // the device takes CLK over
}

static void ciout(uint8_t b) {
    if (c3po) {
        isour();
    } else {
        c3po = true;
    }
    bsour = b;
}

static void untlk(void) {
    clklo();
    atn_on();
    list1(0x5F);
    dlabye();
}

static void unlsn(void) {
    list1(0x3F);
    dlabye();
}

// ACPTR, with a hook to stop after `abort_bits` bits (8: never), and one
// to leave out the frame handshake (a listener that does not acknowledge).
static unsigned abort_bits = 8;
static bool no_frame_ack;

static uint8_t acptr(void) {
    unsigned count = 0;
    clkhi();
    if (!wait_line(IEC_CLK, false, 14, 0, NULL)) {  // the talker is ready to send
        return 0;
    }
    for (;;) {
        const uint32_t t0 = now;  // timer B, 256 cycles
        cpu(8);
        datahi();
        bool started = false;
        while (now - t0 < 260) {
            if (rd() & IEC_CLK) {
                started = true;
                break;
            }
            cpu(24);
        }
        if (started) {
            break;
        }
        if (count) {  // a second timeout: nothing to read
            st |= 0x02;
            dlabye();
            return 0;
        }
        datalo();  // EOI acknowledge
        clkhi();
        st |= 0x40;
        cpu(30);
        count++;
    }
    meas_bits = true;
    uint8_t v = 0, l = 0;
    for (unsigned i = 0; i < 8; i++) {
        if (i == abort_bits) {
            meas_bits = false;
            return v;
        }
        if (!wait_line(IEC_CLK, false, 14, 0, &l)) {
            return 0;
        }
        v = (uint8_t)((v >> 1) | ((l & IEC_DATA) ? 0x00 : 0x80));
        if (!wait_line(IEC_CLK, true, 14, 0, NULL)) {
            return 0;
        }
    }
    meas_bits = false;
    if (no_frame_ack) {
        return v;
    }
    cpu(10);  // JSR DATALO: the frame handshake
    c64 |= IEC_DATA;
    ack_t = now;
    ack_wait = true;
    cpu(10);
    if (st & 0x40) {
        dladlh();
    }
    return v;
}

// KERNAL errors.
enum { K_OK = 0, K_NOT_FOUND = 4, K_NOT_PRESENT = 5, K_MISSING_NAME = 8, K_HANG = 99 };

static int openi(uint8_t fa, uint8_t sa, const char *name, unsigned len) {
    if (len == 0) {
        return K_OK;
    }
    st = 0;
    listn(fa);
    secnd(sa | 0xF0);
    if (st & 0x80) {
        return K_NOT_PRESENT;
    }
    for (unsigned i = 0; i < len; i++) {
        ciout((uint8_t)name[i]);
    }
    unlsn();
    return hung ? K_HANG : K_OK;
}

static void clsei(uint8_t fa, uint8_t sa) {
    listn(fa);
    secnd((sa & 0xEF) | 0xE0);
    unlsn();
}

static uint8_t mem[65536];
static uint16_t load_start, load_end;

// LOAD"name",fa(,1): returns a KERNAL error; mem[load_start..load_end) loaded.
static int k_load(uint8_t fa, const char *name, bool own_address) {
    const unsigned len = (unsigned)strlen(name);
    if (len == 0) {
        return K_MISSING_NAME;
    }
    st = 0;
    hung = false;
    int r = openi(fa, 0x60, name, len);
    if (r) {
        return r;
    }
    talk(fa);
    tksa(0x60);
    const uint8_t lo = acptr();
    if (st & 0x02) {
        return K_NOT_FOUND;
    }
    const uint8_t hi = acptr();
    uint16_t addr = own_address ? (uint16_t)(lo | hi << 8) : 0x0801;
    load_start = addr;
    unsigned timeouts = 0;
    for (;;) {
        if (hung || timeouts > 3) {
            return K_HANG;
        }
        st &= (uint8_t)~0x02;
        const uint8_t b = acptr();
        if (st & 0x02) {
            timeouts++;
            continue;
        }
        mem[addr++] = b;
        if (st & 0x40) {
            break;
        }
    }
    load_end = addr;
    untlk();
    clsei(fa, 0x60);
    return hung ? K_HANG : K_OK;
}

// SAVE"name",fa of mem[start..end).
static int k_save(uint8_t fa, const char *name, uint16_t start, uint16_t end) {
    st = 0;
    hung = false;
    int r = openi(fa, 0x61, name, (unsigned)strlen(name));
    if (r) {
        return r;
    }
    listn(fa);
    secnd(0x61);
    ciout((uint8_t)start);
    ciout((uint8_t)(start >> 8));
    for (unsigned a = start; a < end; a++) {
        ciout(mem[a]);
    }
    unlsn();
    clsei(fa, 0x61);
    return hung ? K_HANG : K_OK;
}

// OPEN 15,fa,15 / INPUT#15 up to the CR / CLOSE 15.
static int k_status(uint8_t fa, char *out, size_t size) {
    st = 0;
    hung = false;
    talk(fa);
    tksa(0x6F);
    if (st & 0x80) {
        return K_NOT_PRESENT;
    }
    size_t n = 0;
    for (;;) {
        const uint8_t b = acptr();
        if (hung || (st & 0x02)) {
            break;
        }
        if (n + 1 < size) {
            out[n++] = (char)b;
        }
        if (b == '\r' || (st & 0x40)) {
            break;
        }
    }
    out[n] = '\0';
    untlk();
    return hung ? K_HANG : K_OK;
}

// PRINT#15,cmd (CHKOUT, CIOUT, CLRCHN).
static int k_command(uint8_t fa, const char *cmd) {
    st = 0;
    hung = false;
    listn(fa);
    secnd(0x6F);
    if (st & 0x80) {
        return K_NOT_PRESENT;
    }
    for (const char *p = cmd; *p; p++) {
        ciout((uint8_t)*p);
    }
    ciout('\r');
    unlsn();
    return hung ? K_HANG : K_OK;
}

// ---- Tests ----

static void setup(uint8_t device) {
    memset(&timing, 0, sizeof(timing));
    timing = iec_timing_default;
    rise_us = 0;
    no_frame_ack = false;
    hold_every_us = hold_us = 0;
    reads_held = 0;
    mount_delay_us = mount_wait = mount_calls = 0;
    reads_pending = 0;
    dev_poll = 1;
    badlines = false;
    dma_phase = 0;
    c64_tv = C64_TV_KERNAL;
    abort_bits = 8;
    reset_at = core0_at = 0;
    pulse_low = latched = core1_away = false;
    make_disk();
    power_on(device);
    meas_reset();
}

static void expect_status(uint8_t fa, const char *want) {
    char s[64];
    const int r = k_status(fa, s, sizeof(s));
    CHECK(r == K_OK, "status read: error %d", r);
    CHECK(!strcmp(s, want), "status \"%s\", expected \"%s\"", s, want);
}

static bool loaded(const uint8_t *file, unsigned len, uint16_t at) {
    return load_start == at && load_end == at + len - 2 && !memcmp(&mem[at], file + 2, len - 2);
}

static void t_power_on_status(void) {
    setup(8);
    expect_status(8, "73,COMPACT 64 DOS V0.1,00,00\r");
    expect_status(8, "00, OK,00,00\r");
}

// The listing as text lines (without the line links), "blocks text".
static int listing(char lines[][40], int max) {
    int n = 0;
    unsigned p = 0x0801;
    while (n < max && p < load_end) {
        if (mem[p] == 0 && mem[p + 1] == 0) {
            break;
        }
        const unsigned number = mem[p + 2] | mem[p + 3] << 8;
        p += 4;
        int k = snprintf(lines[n], 40, "%u ", number);
        while (mem[p] && k < 39) {
            lines[n][k++] = (char)mem[p++];
        }
        lines[n][k] = '\0';
        p++;
        n++;
    }
    return n;
}

static void t_load_directory(void) {
    setup(8);
    const int r = k_load(8, "$", false);
    CHECK(r == K_OK, "LOAD\"$\": error %d", r);
    CHECK(st & 0x40, "no EOI at the end of the listing");
    CHECK(mem[load_end - 1] == 0 && mem[load_end - 2] == 0, "listing does not end with $00 $00");
    char lines[20][40];
    const int n = listing(lines, 20);
    static const char *const want[] = {
        "0 \x12\"TEST DISK       \" 64 2A",
        "2    \"HELLO\"            PRG ",
        "20   \"GAME\"             PRG ",
        "1    \"ONE\"              SEQ ",
        "1    \"TINY\"             PRG ",
        "1    \"EXACT\"            PRG ",
        "2    \"TWO\"              PRG ",
        "1    \"OPEN\"            *PRG ",
        "1    \"LOCKED\"           PRG<",
        "1    \"NOTES\"            SEQ ",
        "1    \"TOOLS\"            USR ",
        "632 BLOCKS FREE.",
    };
    const int nwant = (int)(sizeof(want) / sizeof(want[0]));
    CHECK(n == nwant, "%d lines, expected %d", n, nwant);
    for (int i = 0; i < n && i < nwant; i++) {
        CHECK(!strcmp(lines[i], want[i]), "line %d \"%s\", expected \"%s\"", i, lines[i], want[i]);
    }
    if (verbose) {
        for (int i = 0; i < n; i++) {
            printf("    %s\n", lines[i]);
        }
    }
    // With a pattern.
    CHECK(k_load(8, "$:T*", false) == K_OK, "LOAD\"$:T*\" failed");
    const int m = listing(lines, 20);
    CHECK(m == 5 && !strncmp(lines[1], "1    \"TINY\"", 11) && !strncmp(lines[2], "2    \"TWO\"", 10) &&
              !strncmp(lines[3], "1    \"TOOLS\"", 12),
          "LOAD\"$:T*\": %d lines", m);
}

static void t_load_files(void) {
    setup(8);
    int r = k_load(8, "HELLO", false);
    CHECK(r == K_OK && loaded(hello, sizeof(hello), 0x0801), "LOAD\"HELLO\",8: error %d, %04X-%04X", r, load_start,
          load_end);
    memset(mem, 0, sizeof(mem));
    r = k_load(8, "GAME", true);
    CHECK(r == K_OK && loaded(game, sizeof(game), 0xC000), "LOAD\"GAME\",8,1: error %d, %04X-%04X", r, load_start,
          load_end);
    r = k_load(8, "EXACT", true);
    CHECK(r == K_OK && loaded(exact, sizeof(exact), 0x2000), "LOAD\"EXACT\",8,1 (one full sector): error %d", r);
    r = k_load(8, "TWO", true);
    CHECK(r == K_OK && loaded(two, sizeof(two), 0x3000), "LOAD\"TWO\",8,1 (two full sectors): error %d", r);
    CHECK(iec.stats.frame_errors == 0 && iec.stats.aborts == 0, "frame errors %u, aborts %u",
          (unsigned)iec.stats.frame_errors, (unsigned)iec.stats.aborts);
    expect_status(8, "00, OK,00,00\r");  // the OPENs replaced the power-on message
}

static void t_wildcards(void) {
    setup(8);
    int r = k_load(8, "*", true);
    CHECK(r == K_OK && loaded(hello, sizeof(hello), 0x0801), "LOAD\"*\" after power-on: the first file (%d)", r);
    r = k_load(8, "GA*", true);
    CHECK(r == K_OK && loaded(game, sizeof(game), 0xC000), "LOAD\"GA*\",8,1: error %d", r);
    r = k_load(8, "*", true);
    CHECK(r == K_OK && loaded(game, sizeof(game), 0xC000), "LOAD\"*\" loads the last file again (%d)", r);
    r = k_load(8, "?ELLO", false);
    CHECK(r == K_OK && loaded(hello, sizeof(hello), 0x0801), "LOAD\"?ELLO\": error %d", r);
    r = k_load(8, "0:TW?", true);
    CHECK(r == K_OK && loaded(two, sizeof(two), 0x3000), "LOAD\"0:TW?\": error %d", r);
    r = k_load(8, "TINY,P", true);
    CHECK(r == K_OK && load_start == 0xC000 && load_end == 0xC001 && mem[0xC000] == 0x99, "LOAD\"TINY,P\": %d", r);
    r = k_load(8, "TOOLS,P", true);
    CHECK(r == K_NOT_FOUND, "LOAD\"TOOLS,P\" (a USR file): error %d, expected 4", r);
    r = k_load(8, "GONE", true);
    CHECK(r == K_NOT_FOUND, "LOAD\"GONE\" (scratched): error %d, expected 4", r);
    // A drive or ':' before the '*' means the disk's first file, not the last.
    r = k_load(8, "GA*", true);
    CHECK(r == K_OK, "LOAD\"GA*\",8,1: error %d", r);
    r = k_load(8, ":*", true);
    CHECK(r == K_OK && loaded(hello, sizeof(hello), 0x0801), "LOAD\":*\": the first file (%d)", r);
    r = k_load(8, "GA*", true);
    r = k_load(8, "0:*", true);
    CHECK(r == K_OK && loaded(hello, sizeof(hello), 0x0801), "LOAD\"0:*\": the first file (%d)", r);
    // ... and the first PRG, past a SEQ file at the start of the directory.
    format("SEQ FIRST", "66");
    add_file("DATA", 0x81, one, sizeof(one));
    add_file("MAIN", 0x82, hello, sizeof(hello));
    r = k_load(8, "0:*", true);
    CHECK(r == K_OK && loaded(hello, sizeof(hello), 0x0801), "LOAD\"0:*\" skips a SEQ file (%d)", r);
    make_disk();
}

static void t_not_found(void) {
    setup(8);
    int r = k_load(8, "NOPE", false);
    CHECK(r == K_NOT_FOUND, "LOAD\"NOPE\": error %d, expected 4", r);
    expect_status(8, "62,FILE NOT FOUND,00,00\r");
    expect_status(8, "00, OK,00,00\r");
    r = k_load(8, "HELLO", false);
    CHECK(r == K_OK && loaded(hello, sizeof(hello), 0x0801), "LOAD after FILE NOT FOUND: error %d", r);
    CHECK(k_load(8, "", false) == K_MISSING_NAME, "LOAD\"\" is the KERNAL's MISSING FILE NAME");
}

// OPEN 2,8,2,name: CHKIN, n bytes of GET#, CLRCHN.
static unsigned get_bytes(uint8_t *out, unsigned n) {
    talk(8);
    tksa(0x62);
    unsigned i = 0;
    while (i < n && !hung) {
        out[i++] = acptr();
        if (st & 0x42) {
            break;
        }
    }
    untlk();
    return i;
}

static void t_atn_abort(void) {
    setup(8);
    st = 0;
    CHECK(openi(8, 2, "GAME,P,R", 8) == K_OK, "OPEN 2,8,2 failed");
    uint8_t buf[sizeof(game)];
    unsigned n = get_bytes(buf, 10);
    CHECK(n == 10 && !memcmp(buf, game, 10), "the first 10 bytes");
    // The next byte: 3 bits, then ATN (UNTALK) in the middle of it.
    talk(8);
    tksa(0x62);
    abort_bits = 3;
    acptr();
    abort_bits = 8;
    const uint32_t t_abort = now;
    clklo();
    atn_on();
    const bool acked = wait_line(IEC_DATA, true, 1, 1000, NULL);
    CHECK(acked, "no DATA within 1 ms of ATN in the middle of a byte");
    CHECK(!(dev & IEC_CLK), "the device still holds CLK under ATN");
    CHECK(now - t_abort < 100, "the device answered ATN after %u us", (unsigned)(now - t_abort));
    list1(0x5F);
    dlabye();
    CHECK(iec.stats.aborts == 1, "aborts %u, expected 1", (unsigned)iec.stats.aborts);
    // Reading on: the aborted byte comes again, then the rest.
    st = 0;
    n = get_bytes(buf + 10, sizeof(game));
    CHECK(n == sizeof(game) - 10 && !memcmp(buf, game, sizeof(game)), "after the abort: %u bytes, %s", n,
          memcmp(buf, game, sizeof(game)) ? "different" : "same");
    clsei(8, 2);

    // ATN while the device listens to a file name: 3 bits of a byte, then UNLISTEN.
    listn(8);
    secnd(0xF0);
    datahi();
    clkhi();
    wait_line(IEC_DATA, false, 20, 0, NULL);
    clklo();
    for (unsigned i = 0; i < 3; i++) {
        datalo();
        clkhi();
        cpu(20);
        clklo();
        datahi();
    }
    atn_on();
    CHECK(wait_line(IEC_DATA, true, 1, 1000, NULL), "no DATA within 1 ms of ATN while listening");
    list1(0x3F);
    dlabye();
    int r = k_load(8, "HELLO", false);
    CHECK(r == K_OK && loaded(hello, sizeof(hello), 0x0801), "LOAD after an aborted OPEN: error %d", r);
    CHECK(!hung, "a wait hung");
}

static void t_eoi(void) {
    setup(8);
    st = 0;
    CHECK(openi(8, 2, "ONE,S,R", 7) == K_OK, "OPEN 2,8,2,\"ONE,S,R\" failed");
    uint8_t b[4];
    st = 0;
    const unsigned n = get_bytes(b, 4);
    CHECK(n == 1 && b[0] == 0x42 && st == 0x40, "a 1-byte file: %u bytes, $%02X, ST $%02X (EOI $40 expected)", n,
          b[0], st);
    // Reading past the end: nothing (ST bit 1, read timeout).
    st = 0;
    get_bytes(b, 1);
    CHECK(st & 0x02, "after the end: ST $%02X, expected a timeout", st);
    clsei(8, 2);
    const int r = k_load(8, "TINY", true);
    CHECK(r == K_OK && load_end == 0xC001 && mem[0xC000] == 0x99, "LOAD\"TINY\",8,1 (1 data byte): %d", r);
    CHECK(iec.stats.eoi_tx == 2, "EOI sent %u times, expected 2", (unsigned)iec.stats.eoi_tx);
}

static void t_device_number(void) {
    setup(8);
    int r = k_load(9, "$", false);
    CHECK(r == K_NOT_PRESENT, "LOAD\"$\",9 with device 8: error %d, expected 5", r);
    CHECK(dos.ch[0].kind == DOS_CH_CLOSED, "device 8 opened a channel for device 9");
    r = k_load(8, "HELLO", false);
    CHECK(r == K_OK, "LOAD on 8 after 9: error %d", r);
    // To 9 with a command, then 9 works and 8 does not.
    CHECK(k_command(8, "U0>\x09") == K_OK, "PRINT#15,\"U0>\"+CHR$(9)");
    r = k_load(9, "HELLO", false);
    CHECK(r == K_OK && loaded(hello, sizeof(hello), 0x0801), "LOAD on 9: error %d", r);
    r = k_load(8, "HELLO", false);
    CHECK(r == K_NOT_PRESENT, "LOAD on 8 after the change: error %d, expected 5", r);
    // Through OPEN 15,9,15,"U0>"+CHR$(10).
    st = 0;
    CHECK(openi(9, 15, "U0>\x0a", 4) == K_OK, "OPEN 15,9,15,\"U0>\"+CHR$(10)");
    r = k_load(10, "HELLO", false);
    CHECK(r == K_OK, "LOAD on 10: error %d", r);
    // Switched off: nobody answers ATN.
    setup(0);
    r = k_load(8, "$", false);
    CHECK(r == K_NOT_PRESENT, "a switched-off drive: error %d, expected 5", r);
    CHECK(dev == 0, "a switched-off drive pulls lines");
}

static void t_command_channel(void) {
    setup(8);
    st = 0;
    CHECK(openi(8, 15, "I", 1) == K_OK, "OPEN 15,8,15,\"I\"");
    expect_status(8, "00, OK,00,00\r");
    CHECK(k_command(8, "XYZ") == K_OK, "PRINT#15,\"XYZ\"");
    expect_status(8, "31,SYNTAX ERROR,00,00\r");
    CHECK(k_command(8, "UI") == K_OK, "PRINT#15,\"UI\"");
    expect_status(8, "73,COMPACT 64 DOS V0.1,00,00\r");
    CHECK(k_command(8, "CD:OTHER.D64") == K_OK, "PRINT#15,\"CD:...\"");
    expect_status(8, "31,SYNTAX ERROR,00,00\r");  // no image changer in this test
    clsei(8, 15);
}

static void make_other_disk(void) {
    format("OTHER DISK", "65");
    add_file("OTHER", 0x82, hello, sizeof(hello));
    memcpy(disk2, disk, sizeof(disk2));
    make_disk();
}

// CD: (the review of #239): the DOS lets go of the image and asks; core 0
// mounts and answers later. Meanwhile the drive answers the bus and holds
// CLK on the command channel and on files opened in the meantime.
static void t_change_image(void) {
    setup(8);
    make_other_disk();
    dos.can_mount = true;
    mount_delay_us = 50000;
    mount_answer = &image2;
    mount_answer_ok = true;
    st = 0;
    CHECK(k_command(8, "CD:OTHER.D64") == K_OK, "PRINT#15,\"CD:OTHER.D64\"");
    CHECK(dos.mount_pending && dos.img == NULL, "the DOS let go of the image: pending %d", dos.mount_pending);
    const uint32_t t0 = now;
    expect_status(8, "00, OK,00,00\r");
    CHECK(now - t0 >= 40000, "the status came after the mount: %u us", (unsigned)(now - t0));
    CHECK(mount_calls == 1 && !strcmp(mount_seen, "OTHER.D64"), "mounter called %u times with \"%s\"",
          mount_calls, mount_seen);
    int r = k_load(8, "OTHER", false);
    CHECK(r == K_OK && loaded(hello, sizeof(hello), 0x0801), "LOAD\"OTHER\" from the new disk: error %d", r);
    r = k_load(8, "GAME", false);
    CHECK(r == K_NOT_FOUND, "GAME is not on the new disk: error %d", r);

    // LOAD"*" straight after CD: waits for the new image.
    mount_answer = &image;
    CHECK(k_command(8, "CD:TEST.D64") == K_OK, "PRINT#15,\"CD:TEST.D64\"");
    r = k_load(8, "*", false);
    CHECK(r == K_OK && loaded(hello, sizeof(hello), 0x0801), "LOAD\"*\" after CD:: error %d", r);
    CHECK(dos.img == &image, "back on the first disk");

    // A CD: that fails: 62, and the image the mounter gives back.
    mount_answer_ok = false;
    CHECK(k_command(8, "CD:NONE.D64") == K_OK, "PRINT#15,\"CD:NONE.D64\"");
    expect_status(8, "62,FILE NOT FOUND,00,00\r");
    r = k_load(8, "GAME", true);
    CHECK(r == K_OK && loaded(game, sizeof(game), 0xC000), "LOAD after a failed CD:: error %d", r);

    // The bus goes on while a mount is pending: another device number gets
    // DEVICE NOT PRESENT at once.
    mount_answer_ok = true;
    mount_delay_us = 150000;
    CHECK(k_command(8, "CD:TEST.D64") == K_OK, "PRINT#15,\"CD:\" again");
    const uint32_t t1 = now;
    r = k_load(9, "$", false);
    CHECK(r == K_NOT_PRESENT && dos.mount_pending, "device 9 during the mount: error %d, pending %d", r,
          dos.mount_pending);
    CHECK(now - t1 < 20000, "answered within %u us", (unsigned)(now - t1));
    expect_status(8, "00, OK,00,00\r");
    CHECK(reads_pending == 0, "%u sectors read while a mount was pending", reads_pending);
    CHECK(!hung, "a wait hung");
}

// The listener's acknowledge at the end of a byte (the review of #239):
// with a slow DATA line the device must not take its own pull for it.
static void t_frame_ack(void) {
    setup(8);
    rise_us = 2;
    st = 0;
    CHECK(openi(8, 2, "GAME,P,R", 8) == K_OK, "OPEN 2,8,2");
    uint8_t buf[4];
    CHECK(get_bytes(buf, 2) == 2 && !memcmp(buf, game, 2), "two bytes with a slow line");
    CHECK(iec.stats.frame_errors == 0, "frame errors %u", (unsigned)iec.stats.frame_errors);
    // A byte that the C64 does not acknowledge: a frame error after 1 ms.
    talk(8);
    tksa(0x62);
    no_frame_ack = true;
    (void)acptr();
    cpu(2000);
    no_frame_ack = false;
    CHECK(iec.stats.frame_errors == 1, "a byte without an acknowledge: frame errors %u",
          (unsigned)iec.stats.frame_errors);
    untlk();
    clsei(8, 2);
    const int r = k_load(8, "GAME", true);
    CHECK(r == K_OK && loaded(game, sizeof(game), 0xC000), "LOAD with a slow line: error %d", r);
    CHECK(iec.stats.frame_errors == 1, "frame errors %u after the LOAD", (unsigned)iec.stats.frame_errors);
}

// Flash writes on core 0 (the review of #243): core 1 goes on, but calls
// nothing of the DOS, which is in flash. The C64 waits for the held line.
// Here the DOS is held for 40 ms of every 100 ms, the time of a sector
// erase, through LOADs, a directory, a missing device and the command
// channel.
static void t_flash_hold(void) {
    setup(8);
    hold_every_us = 100000;
    hold_us = 40000;
    int r = k_load(8, "GAME", true);
    CHECK(r == K_OK && loaded(game, sizeof(game), 0xC000), "LOAD\"GAME\" through the holds: error %d", r);
    r = k_load(8, "$", false);
    CHECK(r == K_OK, "LOAD\"$\" through the holds: error %d", r);
    r = k_load(9, "$", false);
    CHECK(r == K_NOT_PRESENT, "device 9: error %d, expected 5", r);
    st = 0;
    CHECK(k_command(8, "XYZ") == K_OK, "PRINT#15 through the holds");
    expect_status(8, "31,SYNTAX ERROR,00,00\r");
    r = k_load(8, "TWO", true);
    CHECK(r == K_OK && loaded(two, sizeof(two), 0x3000), "LOAD\"TWO\": error %d", r);
    CHECK(reads_held == 0, "%u sectors read while the DOS was held", reads_held);
    CHECK(iec.stats.frame_errors == 0, "frame errors %u", (unsigned)iec.stats.frame_errors);
    CHECK(!hung, "a wait hung");
    // A hold much longer than the C64's 1 ms ATN window, from its start
    // (the model's waits give up at 200 ms, the KERNAL's do not).
    hold_every_us = 1000000;
    hold_us = 150000;
    cpu(hold_every_us - now % hold_every_us);
    r = k_load(8, "HELLO", false);
    CHECK(r == K_OK && loaded(hello, sizeof(hello), 0x0801), "LOAD in a 300 ms hold: error %d", r);
}

static void t_save(void) {
    setup(8);
    for (unsigned i = 0; i < 100; i++) {
        mem[0x1000 + i] = (uint8_t)i;
    }
    const int r = k_save(8, "NEW", 0x1000, 0x1064);
    // As a 1541: the drive lets go of the bus at the first byte.
    CHECK(r == K_OK && (st & 0x83) == 0x80, "SAVE: error %d, ST $%02X", r, st);
    expect_status(8, "26,WRITE PROTECT ON,00,00\r");
    CHECK(d64_find(&image, "NEW", D64_DEL, &(d64_entry_t){0}) == 0, "SAVE wrote to a read-only image");
}

static void t_timing(void) {
    setup(8);
    const uint32_t t0 = now;
    const int r = k_load(8, "GAME", true);
    CHECK(r == K_OK && loaded(game, sizeof(game), 0xC000), "LOAD\"GAME\": error %d", r);
    printf("    %u bytes in %.2f s; Tv %u us, Ts %u us, Tbb %u us, ATN to DATA %u us\n", (unsigned)sizeof(game),
           (now - t0) / 1e6, (unsigned)tv_min, (unsigned)ts_min, (unsigned)tbb_min, (unsigned)atn_max);
    CHECK(tv_min >= 60, "Tv %u us, at least 60 us for a talker", (unsigned)tv_min);
    CHECK(ts_min >= 20, "Ts %u us, at least 20 us", (unsigned)ts_min);
    CHECK(tbb_min >= 100, "Tbb %u us, at least 100 us", (unsigned)tbb_min);
    CHECK(atn_max <= 1000, "ATN to DATA %u us, at most 1000 us (Tat)", (unsigned)atn_max);
    CHECK(iec.stats.frame_errors == 0, "frame errors %u", (unsigned)iec.stats.frame_errors);
}

// The C64 stops for bad lines; across their phase, with the C64's shortest
// bits (Tv about 20 us) when it talks.
static void t_badlines(void) {
    unsigned bad = 0;
    for (unsigned phase = 0; phase < 504; phase += 29) {
        setup(8);
        badlines = true;
        dma_phase = phase;
        c64_tv = C64_TV_MIN;
        int r = k_load(8, "HELLO", false);
        const bool ok1 = r == K_OK && loaded(hello, sizeof(hello), 0x0801);
        r = k_load(8, "$", false);
        const bool ok2 = r == K_OK && (st & 0x40);
        if (!ok1 || !ok2) {
            bad++;
            printf("    phase %u: %s %s\n", phase, ok1 ? "" : "file", ok2 ? "" : "directory");
        }
    }
    CHECK(bad == 0, "%u of 18 bad-line phases failed", bad);
}

// The model has teeth: a talker with bits shorter than the chart's 60 us
// loses bytes to the bad lines.
static void t_short_bits(void) {
    unsigned bad = 0;
    for (unsigned phase = 0; phase < 504; phase += 29) {
        setup(8);
        timing.valid_us = 25;
        iec_init(&iec, &dos, &timing);
        badlines = true;
        dma_phase = phase;
        const int r = k_load(8, "HELLO", false);
        if (r != K_OK || !loaded(hello, sizeof(hello), 0x0801)) {
            bad++;
        }
    }
    printf("    Tv 25 us: %u of 18 phases fail\n", bad);
    CHECK(bad > 0, "bits of 25 us pass the bad-line model: it is too kind");
}

// The supervisor loop calls iec_step() every few us: find how far apart the
// calls can be.
static void t_call_gap(void) {
    unsigned limit = 0;
    for (unsigned gap = 1; gap <= 40; gap++) {
        bool ok = true;
        for (unsigned phase = 0; phase < 504 && ok; phase += 101) {
            setup(8);
            dev_poll = gap;
            badlines = true;
            dma_phase = phase;
            c64_tv = C64_TV_MIN;
            const int r = k_load(8, "TWO", true);
            ok = r == K_OK && loaded(two, sizeof(two), 0x3000);
        }
        if (!ok) {
            break;
        }
        limit = gap;
    }
    printf("    calls up to %u us apart work, with bad lines and the C64's shortest bits\n", limit);
    CHECK(limit >= 10, "calls %u us apart are the limit; 10 us expected", limit);
}

// Runs `op` of the C64 and resets the C64 `after` us from its start. The CIA's
// pins are inputs until the C64 has started again, boot_us later, and U1602
// pulls all three lines low for them. False: `op` was over before.
static bool reset_in(void (*op)(void), uint32_t after, unsigned boot_us) {
    reset_at = now + after;
    resets = looks_low = 0;
    if (!setjmp(c64_reset)) {
        op();
        reset_at = 0;
        return false;
    }
    c64 = IEC_ATN | IEC_CLK | IEC_DATA;
    abort_bits = 8;
    c3po = r2d2 = hung = meas_bits = false;
    cpu(boot_us);
    c64 = 0;
    cpu(100);
    reset_at = 0;
    return true;
}

static void op_load(void) { (void)k_load(8, "TWO", true); }
static void op_directory(void) { (void)k_load(8, "$", false); }
static void op_save(void) { (void)k_save(8, "NEW", 0x1000, 0x1020); }
static void op_command(void) { (void)k_command(8, "XYZ"); }
static void op_status(void) {
    char s[64];
    (void)k_status(8, s, sizeof(s));
}
static void op_open(void) {
    for (uint8_t sa = 2; sa < 15; sa++) {
        (void)openi(8, sa, "GAME,P,R", 8);
    }
}
static void op_other(void) { (void)k_load(9, "$", false); }

// A reset of the C64 at many points, which core 1 sees as a level or only by the
// latch (#99): the drive is as after power-on when the C64 comes back, also if
// that is after 1 ms, and core 0 clears the latch in the middle of the next
// transfer. Before the reset LOAD"*" means TINY, after it the first file.
static void t_reset(void) {
    static const struct {
        const char *name;
        void (*op)(void);
    } ops[] = {{"LOAD", op_load},       {"LOAD\"$\"", op_directory}, {"SAVE", op_save},  {"a command", op_command},
               {"the status", op_status}, {"13 files", op_open},      {"device 9", op_other}};
    static const uint32_t late[] = {1, 30, 1500, 5000, 20000};
    for (unsigned away = 0; away < 2; away++) {
        for (unsigned i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
            unsigned runs = 0, bad = 0;
            for (uint32_t after = 50;; after += after < 30000 ? 433 : 20011) {
                setup(8);
                (void)k_load(8, "TINY", true);
                core1_away = away;
                core0_late = late[runs % 5];
                if (!reset_in(ops[i].op, after, 1000)) {
                    break;
                }
                runs++;
                const unsigned errors = iec.stats.frame_errors;
                const unsigned at_once = resets;
                const bool seen = looks_low != 0;
                char s[64];
                int r = k_status(8, s, sizeof(s));
                const bool status = r == K_OK && !strcmp(s, "73,COMPACT 64 DOS V0.1,00,00\r");
                r = k_load(8, "*", true);
                const bool first = r == K_OK && loaded(hello, sizeof(hello), 0x0801);
                if (at_once != 1 || resets != 1 || seen == (away != 0) || !status || !first ||
                    iec.stats.frame_errors != errors) {
                    if (!bad++) {
                        printf("    %s, reset after %u us: %u then %u resets, seen %d, status \"%.20s\", LOAD %d\n",
                               ops[i].name, (unsigned)after, at_once, resets, seen, s, first);
                    }
                }
            }
            CHECK(runs > 5 && bad == 0, "%s, %s: %u of %u resets are not as after power-on", ops[i].name,
                  away ? "only the latch" : "the level", bad, runs);
        }
    }
}

// Each order of what the two cores and the line do (drive_reset.h): one reset,
// whatever falls between which accesses. Positions count the accesses of
// core 1, three in a pass; an event at p is seen by the accesses from p on.
static void t_reset_order(void) {
    enum { PASSES = 8, N = 3 * PASSES };
    unsigned runs = 0, bad = 0;
    for (int own = 0; own < 2; own++) {  // the supervisor's own pulse: cleared and counted while low
        for (int fall = 0; fall < N - 9; fall++) {
            for (int rise = fall; rise < N - 9; rise++) {
                for (int clear = fall; clear <= (own ? rise : N - 9); clear++) {
                    // Core 0 counts at once: in less than a pass of core 1.
                    for (int count = clear; count <= (own && rise < clear + 3 ? rise : clear + 3); count++) {
                        drive_reset_t r = {0xFFFFFFFFu, 0};  // the count wraps
                        uint32_t t = 0;
                        bool l = false;
                        unsigned n = 0;
                        for (int p = 0; p < N; p++) {
                            if (p % 3 == 0) {
                                t = 0xFFFFFFFFu + (p >= count);
                            } else if (p % 3 == 1) {
                                l = p >= fall && p < clear;
                            } else {
                                n += drive_reset_look(&r, t, l, p >= fall && p < rise);
                            }
                        }
                        runs++;
                        bad += n != 1;
                    }
                }
            }
        }
    }
    CHECK(bad == 0, "%u of %u orders do not give one reset", bad, runs);
    printf("    %u orders\n", runs);
}

#ifndef DRIVE_TEST_NO_MAIN  // drive_sd_test.c includes this file for its C64
int main(int argc, char **argv) {
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    static const struct {
        const char *name;
        void (*fn)(void);
    } tests[] = {
        {"power-on status", t_power_on_status},
        {"LOAD\"$\"", t_load_directory},
        {"LOAD of files", t_load_files},
        {"patterns", t_wildcards},
        {"file not found", t_not_found},
        {"ATN in the middle of a byte", t_atn_abort},
        {"EOI on 1-byte files", t_eoi},
        {"device number", t_device_number},
        {"command channel", t_command_channel},
        {"CD: changes the image", t_change_image},
        {"frame acknowledge", t_frame_ack},
        {"DOS held for a flash write", t_flash_hold},
        {"SAVE on a read-only image", t_save},
        {"reset at many points", t_reset},
        {"reset, each order of the two cores", t_reset_order},
        {"timing", t_timing},
        {"bad lines", t_badlines},
        {"short bits fail", t_short_bits},
        {"call gap", t_call_gap},
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        const int f = failures;
        printf("%s\n", tests[i].name);
        tests[i].fn();
        if (failures == f) {
            printf("  ok\n");
        }
    }
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
#endif
