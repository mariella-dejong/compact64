// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The virtual drive on core 1, see drive.h and README.md (Virtual drive).
//
// Why core 1 and not PIO: the serial bus of the KERNAL protocol is slow,
// with bits of 20 us or more, and the host test (tools/supervisor/test,
// drive_test) shows the device keeps up when it looks at the bus only every
// 20 us, through the C64's bad lines. A polled loop does that with room to
// spare. PIO would only help with timing below a microsecond, which fast
// loaders need (a later level of #99) and this protocol does not, while
// the protocol's many timeouts and the turnaround would split between PIO
// programs and the CPU. Core 0 is not fast enough to answer in time: it
// runs the start-up and watch loop, USB serial and later the SD card, with
// waits of milliseconds; ATN needs an answer within 1 ms and a C64 bit is
// valid for only 20 us. So the bus has core 1 to itself, without
// interrupts, and core 0 talks to it through a few variables.

#include "drive.h"

#if SV_DRIVE

#include <Arduino.h>
#include <string.h>

#include "dos.h"
#include "drive_1541.h"
#include "drive_reset.h"
#include "hardware/gpio.h"
#include "hardware/structs/io_bank0.h"
#include "hardware/structs/sio.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "hw.h"
#include "pins.h"
#include "sv_hw.h"

// Core 1 gets a stack of its own from the heap (8 KB), so that core 0 has
// both scratch banks (8 KB) for its own, as without the drive. In 4 KB each,
// opening a file on the SD card for the launcher (about 2.9 KB, most of it
// FatFs's buffers for long names) with the interrupts of USB and the rail
// watch on top of it reaches core 1's stack.
bool core1_separate_stack = true;

static dos_t dos;
static iec_t iec;
static dos_writer_t writer;

// Core 0 to core 1. A request carries a sequence number; the other core
// answers with the same number once it is done. __dmb() orders the data
// before the number on the way there and after it on the way back.
static volatile bool ready;
static const vd_image_t *volatile image_request;
static volatile uint32_t image_seq, image_ack;  // drive_set_image()
static volatile int device_request = -1;

// CD: and "$/": core 1 asks (mount_seq, with the request), core 0 answers
// (mount_done, with the image to go on with or the listing).
static dos_request_t mount_request;
static volatile uint32_t mount_seq, mount_done;
static dos_answer_t mount_answer;
static volatile uint8_t mount_status;
static volatile bool mount_posted;  // core 1: asked, no answer yet
static drive_mounter_t mounter;

// drive_swap(): core 0 counts up, core 1 follows once it has let go of the disk.
static volatile uint32_t swap_seq, swap_taken;
static volatile uint32_t insert_seq, insert_taken;  // drive_insert() and drive_change(), the same way
static volatile bool insert_starts;                 // it was drive_insert()
#define SWAP_LIGHT_US 500000u  // ACT after a swap
static uint32_t card_steps, swap_done_us;  // core 0
// ACT while the DOS has an error to tell: every 500 ms activity for 150 ms, which
// the LED shows for about 250 ms (act_hold_ms of startup.c).
#define ERROR_BLINK_US 500000u
#define ERROR_LIGHT_US 150000u
static bool swap_light;

// Flash writes (#111): core 0 asks with flash_hold; core 1 answers with
// flash_held once it runs only code in RAM, with its interrupts off.
static volatile bool flash_hold, flash_held;

// Edges of ~RESET that core 0 has cleared in the latch (drive_reset.h).
static volatile uint32_t reset_taken;

// Core 1 to core 0.
static volatile uint32_t loops, resets;

// The emulated 1541 (#408, drive_1541.h). When it runs: drive_mode.h. number_1541: its
// device number, 0 if it is off. The ROM's place also serves drive_bench(), which needs
// 11 KB and runs only without the 1541.
static union {
    uint8_t rom[0x4000];
    struct {
        dos_t d;
        iec_t b;
    } bench;
} shared;
static bool have_1541;
static drive_mode_link_t mode_link;
static uint32_t disk_mode;  // core 0: mode_link.runs when the mounter last answered for a disk
// Core 1: a disk was asked for and is not in yet. Set before insert_taken and swap_taken.
static volatile bool changes_disk;
static volatile uint8_t number_1541;

// ---- Demo disk: sectors made on the fly, nothing stored ----

static const char demo_text[] = "HELLO FROM COMPACT 64";

// 10 PRINT"HELLO FROM COMPACT 64", at $0801.
static unsigned demo_program(uint8_t *p) {
    const unsigned text = (unsigned)strlen(demo_text);
    const unsigned next = 0x0801 + 2 + 2 + 1 + 1 + text + 1 + 1;
    unsigned n = 0;
    p[n++] = 0x01;  // load address
    p[n++] = 0x08;
    p[n++] = (uint8_t)next;  // link to the next line
    p[n++] = (uint8_t)(next >> 8);
    p[n++] = 10;  // line number
    p[n++] = 0;
    p[n++] = 0x99;  // PRINT
    p[n++] = '"';
    memcpy(&p[n], demo_text, text);
    n += text;
    p[n++] = '"';
    p[n++] = 0;  // end of the line
    p[n++] = 0;  // end of the program
    p[n++] = 0;
    return n;
}

static void pad_name(uint8_t *dst, const char *name) {
    memset(dst, 0xA0, 16);
    memcpy(dst, name, strlen(name));
}

static int demo_read(void *ctx, unsigned track, unsigned sector, uint8_t *b) {
    (void)ctx;
    memset(b, 0, 256);
    if (track == 18 && sector == 0) {  // BAM
        b[0] = 18;
        b[1] = 1;
        b[2] = 0x41;
        for (unsigned t = 1; t <= D64_TRACKS; t++) {
            uint32_t map = (1u << d64_sectors(t)) - 1u;
            if (t == 18) {
                map &= ~3u;  // BAM and directory
            } else if (t == 17) {
                map &= ~1u;  // the program
            }
            b[4 * t] = (uint8_t)__builtin_popcount(map);
            b[4 * t + 1] = (uint8_t)map;
            b[4 * t + 2] = (uint8_t)(map >> 8);
            b[4 * t + 3] = (uint8_t)(map >> 16);
        }
        pad_name(&b[0x90], "COMPACT 64 DEMO");
        memset(&b[0xA0], 0xA0, 11);
        b[0xA2] = 'C';
        b[0xA3] = '6';
        b[0xA5] = '2';
        b[0xA6] = 'A';
    } else if (track == 18 && sector == 1) {  // directory
        b[1] = 0xFF;
        b[2] = 0x82;  // PRG, closed
        b[3] = 17;
        b[4] = 0;
        pad_name(&b[5], "HELLO");
        b[30] = 1;
    } else if (track == 17 && sector == 0) {
        const unsigned n = demo_program(&b[2]);
        b[0] = 0;
        b[1] = (uint8_t)(n + 1);
    }
    return 0;
}

static const vd_image_t demo_image = {nullptr, demo_read, nullptr};

const vd_image_t *drive_demo_image(void) { return &demo_image; }

// ---- Core 0 side ----

void drive_set_1541(const drive_1541_disk_t *disk) { have_1541 = d41_init(disk); }

drive_mode_link_t *drive_mode_link(void) { return &mode_link; }

bool drive_has_1541(void) { return have_1541; }

bool __not_in_flash_func(drive_runs_1541)(void) { return mode_link.runs & 1u; }

bool drive_changes_disk(void) {
    if (insert_seq != insert_taken || swap_seq != swap_taken) {
        return true;
    }
    __dmb();
    return changes_disk;
}

bool drive_disk_answered(void) { return disk_mode == mode_link.runs; }

uint8_t *drive_rom_buffer(void) { return shared.rom; }

uint8_t __not_in_flash_func(drive_1541_number)(uint8_t device) {
    return device == 0 || (device >= 8 && device <= 11) ? device : 8;
}

static unsigned device_number(void) { return drive_runs_1541() ? number_1541 : dos.device; }

void drive_init(uint8_t device) {
    // Inputs without pulls: the bus has its own 1k pull-ups. GPIO11 and
    // GPIO12 are outputs, low, since hw_init() (erratum E9).
    const uint pins[] = {SV_PIN_SER_ATN, SV_PIN_SER_CLK, SV_PIN_SER_DATA};
    for (uint pin : pins) {
        gpio_init(pin);
        gpio_disable_pulls(pin);
    }
    dos_set_writer(&dos, &writer);
    dos_reset(&dos, drive_demo_image(), device);
    dos.can_mount = mounter != nullptr;
    iec_init(&iec, &dos, nullptr);
    char line[64];
    snprintf(line, sizeof(line), "drive on, device %u, demo disk", (unsigned)device);
    sv_hw_log(line);
    ready = true;
}

bool drive_set_image(const vd_image_t *img, uint32_t timeout_ms) {
    image_request = img;
    __dmb();
    const uint32_t seq = image_seq + 1;
    image_seq = seq;
    const uint32_t t0 = time_us_32();
    while (image_ack != seq) {
        if (time_us_32() - t0 >= timeout_ms * 1000u) {
            return false;
        }
        tight_loop_contents();
    }
    __dmb();
    return true;
}

void drive_set_mounter(drive_mounter_t fn) { mounter = fn; }

bool drive_swap(void) {
    if (!mounter || swap_seq != swap_taken) {
        return false;
    }
    swap_seq = swap_seq + 1;
    return true;
}

static void insert(bool starts) {
    if (mounter) {
        insert_starts = starts;
        __dmb();
        insert_seq = insert_seq + 1;
    }
}

void drive_insert(void) { insert(true); }

void drive_change(void) { insert(false); }

bool drive_busy(void) { return dos.busy; }

void drive_poll(void) {
    // As the LED of a 1541, which BASIC leaves to tell that a SAVE has failed.
    const uint8_t code = dos.status_code;
    if (drive_runs_1541()) {
        card_steps += d41_status().led;  // its own LED, which its ROM also uses for errors
    } else if (code >= DOS_READ_ERROR && code != DOS_VERSION && dos.device && time_us_32() % ERROR_BLINK_US < ERROR_LIGHT_US) {
        card_steps++;
    }
    if (swap_light) {
        card_steps++;
        swap_light = time_us_32() - swap_done_us < SWAP_LIGHT_US;
    }
    static uint32_t serving;
    static bool first;
    const uint32_t seq = mount_seq;
    if (seq == mount_done || !mounter) {
        return;
    }
    __dmb();  // the request, written before mount_seq
    if (seq != serving) {
        serving = seq;
        first = true;
    }
    dos_answer_t a = {};
    const int r = mounter(&mount_request, first, &a);
    first = false;
    card_steps++;
    if (r == DRIVE_MOUNT_BUSY) {
        return;  // again in the next pass of the loop
    }
    char line[120];
    if (mount_request.op == DOS_REQ_SWAP) {
        snprintf(line, sizeof(line), "drive swap status=%d disk=%s", r, a.disk);
        swap_light = r == DOS_OK;
        swap_done_us = time_us_32();
    } else if (mount_request.op == DOS_REQ_INSERT) {
        const unsigned device = device_number();
        snprintf(line, sizeof(line), "drive insert status=%d device=%u disk=%s", r, device, a.disk);
        if (insert_starts && device != DRIVE_LAUNCH_DEVICE) {
            sv_hw_log("drive insert: the program is told device 8, the drive has another number or is off");
        }
    } else if (mount_request.op == DOS_REQ_WRITE) {
        static const char *const ops[] = {"open", "save", "scratch", "rename", "validate", "format"};
        const disk_op_t op = mount_request.job->op;
        // (A file that was opened without an error says so at its end.)
        snprintf(line, sizeof(line), "drive %s %s status=%d", ops[op],
                 op == DISK_SCRATCH ? mount_request.job->text : op == DISK_VALIDATE ? "" : mount_request.job->name, r);
        if (op == DISK_OPEN && r == DOS_OK) {
            line[0] = '\0';
        }
    } else if (mount_request.op == DOS_REQ_RELOAD) {
        snprintf(line, sizeof(line), "drive reload status=%d disk=%s", r, a.disk);
    } else {
        snprintf(line, sizeof(line), "drive %s %s status=%d", mount_request.op == DOS_REQ_LIST ? "list" : "cd",
                 mount_request.name, r);
    }
    if (line[0]) {
        sv_hw_log(line);
    }
    if (mount_request.op != DOS_REQ_WRITE && mount_request.op != DOS_REQ_LIST) {
        disk_mode = mode_link.runs;  // that stays while a request is under way
    }
    mount_answer = a;
    mount_status = (uint8_t)r;
    __dmb();
    mount_done = seq;
}

void drive_set_device(uint8_t device) { device_request = device; }

uint32_t drive_activity(void) { return iec.stats.rx + iec.stats.tx + card_steps; }

bool drive_flash_hold(bool on, uint32_t timeout_ms) {
    if (!on) {
        flash_hold = false;
        return true;
    }
    const uint32_t t0 = time_us_32();
    // Core 1 may still have to answer the end of the write before. Its old
    // answer does not count: it may be on its way back to code in flash.
    while (flash_held) {
        if (!ready || time_us_32() - t0 >= timeout_ms * 1000u) {
            return false;
        }
        tight_loop_contents();
    }
    flash_hold = true;
    while (!flash_held) {
        if (!ready || time_us_32() - t0 >= timeout_ms * 1000u) {
            flash_hold = false;
            return false;
        }
        tight_loop_contents();
    }
    __dmb();
    return true;
}

void drive_reset_taken(void) {
    __dmb();  // the latch is clear before the count goes up
    reset_taken = reset_taken + 1;
    __dmb();  // and the count is up before ~RESET is released, if core 0 holds it
}

static void print_1541(void) {
    const d41_status_t s = d41_status();
    hw_printf("drive device=%u pc=%04x%s track=%u%s motor=%d led=%d cycles=%lu behind_max_us=%lu late=%lu "
              "out_max_us=%lu lost=%lu resets=%lu cd=%s swap=%s\n",
              (unsigned)number_1541, s.pc, s.jam ? " jam" : "", s.half / 2u, s.half & 1u ? ".5" : "", s.motor, s.led,
              (unsigned long)s.cycles, (unsigned long)s.worst, (unsigned long)s.late, (unsigned long)s.worst_out,
              (unsigned long)s.lost, (unsigned long)resets, mount_posted ? "pending" : "idle",
              swap_seq != swap_taken ? "waiting" : "idle");
}

void drive_print_status(void) {
    if (drive_runs_1541()) {
        print_1541();
        return;
    }
    const iec_stats_t s = iec.stats;  // a copy; counters may be a step apart
    hw_printf("drive device=%u mode=%s listener=%d talker=%d atn=%lu rx=%lu tx=%lu eoi_rx=%lu eoi_tx=%lu "
              "frame_errors=%lu aborts=%lu resets=%lu loops=%lu gap_max_us=%lu cd=%s swap=%s saved=%lu lost=%lu\n",
              (unsigned)dos.device, iec_mode_name(iec.mode), (int)iec.listener, (int)iec.talker,
              (unsigned long)s.atn, (unsigned long)s.rx, (unsigned long)s.tx, (unsigned long)s.eoi_rx,
              (unsigned long)s.eoi_tx, (unsigned long)s.frame_errors, (unsigned long)s.aborts, (unsigned long)resets,
              (unsigned long)loops, (unsigned long)s.gap_max_us, mount_posted ? "pending" : "idle",
              swap_seq != swap_taken ? "waiting" : "idle", (unsigned long)writer.saved, (unsigned long)writer.lost);
}

// Timing on core 0, for the CPU budget (README.md, Virtual drive): an idle
// bus step, and the longest DOS calls, the OPEN of "$" and of a file, on
// scratch copies over the demo disk. Core 1's own figure is gap_max_us.
void drive_bench(void) {
    if (!drive_mode_free(&mode_link)) {
        hw_printf("error drive: the 1541 is on, or about to be (drive mode dos)\n");
        return;
    }
    dos_t &d = shared.bench.d;
    iec_t &b = shared.bench.b;
    dos_reset(&d, drive_demo_image(), 8);
    iec_init(&b, &d, nullptr);
    const unsigned n = 100000;
    uint32_t t0 = time_us_32();
    for (unsigned i = 0; i < n; i++) {
        (void)iec_step(&b, t0 + i, 0);
    }
    const uint32_t steps_us = time_us_32() - t0;
    static const char *const names[] = {"$", "HELLO"};
    uint32_t open_us[2];
    for (unsigned k = 0; k < 2; k++) {
        t0 = time_us_32();
        dos_listen(&d, 0xF0);
        for (const char *p = names[k]; *p; p++) {
            dos_byte_in(&d, (uint8_t)*p, false);
        }
        dos_unlisten(&d);
        open_us[k] = time_us_32() - t0;
    }
    hw_printf("drive bench step_ns=%lu open_dir_us=%lu open_file_us=%lu\n", (unsigned long)(steps_us * 1000ull / n),
              (unsigned long)open_us[0], (unsigned long)open_us[1]);
}

// ---- Core 1 ----

void setup1() {
    while (!ready) {
        tight_loop_contents();
    }
}

// Requests between the cores, between two bus steps (also during a bus
// reset, so that core 0 never waits for one).
static void __not_in_flash_func(handshakes)(bool *mount_stale) {
    const uint32_t iseq = image_seq;
    if (iseq != image_ack) {
        __dmb();
        dos_set_image(&dos, image_request);
        __dmb();
        image_ack = iseq;
    }
    if (device_request >= 0) {
        dos_forget_files(&dos);
        dos.device = (uint8_t)device_request;
        device_request = -1;
    }
    if (mount_posted && mount_done == mount_seq) {
        __dmb();
        dos_answer(&dos, &mount_request, *mount_stale, mount_status, &mount_answer);
        mount_posted = false;
        *mount_stale = false;
    }
    const uint32_t nseq = insert_seq;
    if (nseq != insert_taken && iec_idle(&iec, time_us_32(), 0) && dos_insert(&dos)) {
        changes_disk = true;
        __dmb();
        insert_taken = nseq;  // also while an answer from before the reset is on its way
    }
    const uint32_t sseq = swap_seq;
    if (sseq != swap_taken && !mount_posted && iec_idle(&iec, time_us_32(), 0) &&
        dos_swap(&dos, iec_idle(&iec, time_us_32(), DRIVE_SWAP_QUIET_US))) {
        changes_disk = true;
        __dmb();
        swap_taken = sseq;  // the rest is as for a CD:
    }
    if (!mount_posted && dos_request(&dos, &mount_request)) {
        // For a CD:, dos.img is NULL from here on: core 1 has let go of the
        // old image. For a listing, no channel reads the last one any more.
        // For a change to the disk, the DOS is busy and leaves the image alone.
        __dmb();
        mount_posted = true;
        mount_seq = mount_seq + 1;
    }
    // (busy: an insert may wait for the end of a change to the disk.)
    changes_disk = mount_posted || dos.mount_pending || dos.busy;
}

// ~RESET: true once for each reset, see drive_reset.h. *in: the pins.
static inline __attribute__((always_inline)) bool look_at_reset(drive_reset_t *reset, uint32_t *in) {
    const uint32_t fell_bit = (uint32_t)GPIO_IRQ_EDGE_FALL << (4u * (SV_PIN_RESET_LINE % 8u));
    // In this order, see drive_reset.h.
    const uint32_t taken = reset_taken;
    __dmb();
    const bool latched = (io_bank0_hw->intr[SV_PIN_RESET_LINE / 8u] & fell_bit) != 0;
    __dmb();
    *in = sio_hw->gpio_in;
    return drive_reset_look(reset, taken, latched, !(*in & (1u << SV_PIN_RESET_LINE)));
}

// ---- Core 1 with the emulated 1541 ----

// A disk change. CHANGE_OUT to CHANGE_IN are what a hand does, see drive.h; in
// CHANGE_START the drive is in reset until the disk of a program is there.
typedef enum { CHANGE_NONE, CHANGE_OUT, CHANGE_OPEN, CHANGE_IN, CHANGE_START } change_t;

static void __not_in_flash_func(ask_for_disk)(dos_req_op_t op) {
    mount_request.op = op;
    mount_request.name[0] = '\0';
    mount_request.job = nullptr;
    __dmb();
    mount_posted = true;
    mount_seq = mount_seq + 1;
}

static change_t __not_in_flash_func(change_step)(change_t phase, bool writing) {
    static uint32_t since;
    static dos_req_op_t op;
    const uint32_t now = time_us_32();
    const bool answered = mount_posted && mount_done == mount_seq;
    switch (phase) {
    case CHANGE_NONE: {
        if (writing || mount_posted) {
            return CHANGE_NONE;
        }
        const uint32_t iseq = insert_seq, sseq = swap_seq;
        if (iseq != insert_taken || sseq != swap_taken) {
            changes_disk = true;
            __dmb();
        }
        if (iseq != insert_taken) {
            const bool starts = insert_starts;
            insert_taken = iseq;
            op = DOS_REQ_INSERT;
            if (starts) {
                d41_insert(false);
                ask_for_disk(op);
                return CHANGE_START;
            }
        } else if (sseq != swap_taken) {
            swap_taken = sseq;
            op = DOS_REQ_SWAP;
        } else {
            return CHANGE_NONE;
        }
        d41_insert(false);
        d41_cover(true);
        since = now;
        return CHANGE_OUT;
    }
    case CHANGE_OUT:
        if (now - since < DRIVE_HAND_US) {
            return CHANGE_OUT;
        }
        d41_cover(false);
        ask_for_disk(op);  // core 1 has no pointer into the old image any more
        since = now;
        return CHANGE_OPEN;
    case CHANGE_OPEN:
        if (!answered || now - since < DRIVE_HAND_US) {
            return CHANGE_OPEN;
        }
        __dmb();
        mount_posted = false;
        d41_cover(true);
        since = now;
        return CHANGE_IN;
    case CHANGE_IN:
        if (now - since < DRIVE_HAND_US) {
            return CHANGE_IN;
        }
        d41_cover(false);
        d41_insert(true);
        return CHANGE_NONE;
    case CHANGE_START:
        if (!answered) {
            return CHANGE_START;
        }
        __dmb();
        mount_posted = false;
        d41_insert(true);
        return CHANGE_NONE;
    }
    return CHANGE_NONE;
}

// Instead of the loop below, until core 0 wants the DOS again. Between two slices of
// the drive it looks at the same things; that takes none of the drive's time, as the
// bus is sampled meanwhile. All of it is in RAM, but it stops for a flash write all the
// same, like the DOS: a transfer that counts cycles does not survive that.
static void __not_in_flash_func(loop_1541)(drive_reset_t *reset) {
    change_t change = CHANGE_NONE;
    bool stopped = true;  // and resets when it goes on
    drive_mode_quiet_t quiet = {false, 0};
    for (;;) {
        if (flash_hold) {
            const uint32_t irq = save_and_disable_interrupts();
            const uint32_t at = d41_pause();
            __dmb();
            flash_held = true;
            while (flash_hold) {
                tight_loop_contents();
            }
            d41_resume(at);
            flash_held = false;
            restore_interrupts(irq);
        }
        uint32_t in;
        if (look_at_reset(reset, &in)) {
            resets = resets + 1;
            stopped = true;
        }
        const int device = device_request;
        if (device >= 0) {
            dos.device = (uint8_t)device;
            device_request = -1;
            number_1541 = drive_1541_number((uint8_t)device);
            stopped = true;
        }
        if (image_seq != image_ack) {  // drive_set_image() is for the DOS
            image_ack = image_seq;
        }
        const bool writing = !stopped && d41_writing();
        change = change_step(change, writing);
        changes_disk = change != CHANGE_NONE || mount_posted;
        if (!drive_mode_unwanted(&mode_link)) {
            quiet.counts = false;
        } else if (drive_mode_may_stop(&mode_link, &quiet, time_us_32(), (uint8_t)((~in >> SV_PIN_SER_ATN) & 7u),
                                       writing || change != CHANGE_NONE || mount_posted, d41_unsaved(), d41_motor(), stopped)) {
            return;
        }
        const bool reset_low = !(in & (1u << SV_PIN_RESET_LINE));
        if (reset_low || number_1541 == 0) {
            stopped = true;
            d41_stop(false);
        } else if (change == CHANGE_START) {
            stopped = true;
            d41_stop(true);
        } else if (stopped) {
            stopped = false;
            d41_start(number_1541);
        } else {
            d41_run();
        }
    }
}

// What the 1541 waits for. A LOAD lets go of the bus between its OPEN and its TALK, but
// its file is open then.
static drive_waits_t dos_waits() {
    if (mount_posted || dos.busy || dos.mount_pending || dos.list_pending) {
        return DRIVE_WAITS_DISK;
    }
    if (!iec_idle(&iec, time_us_32(), 0)) {
        return DRIVE_WAITS_BUS;
    }
    if (dos_file_open(&dos, true) || (dos_file_open(&dos, false) && !iec_idle(&iec, time_us_32(), DRIVE_SWAP_QUIET_US))) {
        return DRIVE_WAITS_FILE;
    }
    return DRIVE_WAITS_NOT;
}

// The DOS has nothing to do, and no transfer is under way: the 1541 can take over.
static void __not_in_flash_func(change_over)(drive_reset_t *reset) {
    const drive_waits_t waits = dos_waits();
    mode_link.waits = (uint8_t)waits;
    if (waits != DRIVE_WAITS_NOT) {
        return;
    }
    dos_forget_files(&dos);
    number_1541 = drive_1541_number(dos.device);
    d41_begin(shared.rom);
    drive_mode_changed(&mode_link, true);
    loop_1541(reset);
    d41_end();
    dos_reset(&dos, drive_demo_image(), dos.device);
    dos.can_mount = mounter != nullptr;
    const iec_stats_t keep = iec.stats;
    iec_init(&iec, &dos, nullptr);
    iec.stats = keep;
    drive_mode_changed(&mode_link, false);
}

// While core 0 writes the flash (flash_hold), this loop goes on from RAM
// and keeps answering the bus: iec_step() with hold_dos calls nothing of
// the DOS, which is in flash, and only holds the line it holds; the C64
// waits for that without a timeout. The handshakes and a bus reset wait
// for the end of the write.
void __not_in_flash_func(loop1)() {
    const uint32_t out_mask = (1u << SV_PIN_SER_CLK_IN) | (1u << SV_PIN_SER_DATA_IN);
    drive_reset_t reset = {0, 0};
    bool reset_due = false;
    bool mount_stale = false;
    uint32_t irq = 0;
    for (;;) {
        uint32_t in;
        const bool fell = look_at_reset(&reset, &in);
        const bool hold = flash_hold;
        if (hold != iec.hold_dos) {
            if (hold) {
                irq = save_and_disable_interrupts();  // their handlers are in flash
            }
            iec.hold_dos = hold;
            __dmb();
            flash_held = hold;
            if (!hold) {
                restore_interrupts(irq);
            }
        }
        if (!hold) {
            handshakes(&mount_stale);
        }
        if (!hold && !fell && !reset_due && drive_mode_wanted(&mode_link)) {
            const uint32_t runs = mode_link.runs;
            change_over(&reset);
            if (mode_link.runs != runs) {
                continue;  // `in` is old
            }
        }
        // ~RESET (GPIO1) resets the drive, as on a 1541, also with a pulse
        // that is over already.
        const bool reset_low = !(in & (1u << SV_PIN_RESET_LINE));
        if (fell) {
            reset_due = true;
            sio_hw->gpio_clr = out_mask;
        }
        if (reset_due) {
            if (hold) {
                continue;  // lines released; the reset after the write
            }
            reset_due = false;
            resets = resets + 1;
            const iec_stats_t keep = iec.stats;
            dos_reset(&dos, dos.img, dos.device);
            dos.can_mount = mounter != nullptr;
            mount_stale = mount_posted;
            swap_taken = swap_seq;  // a swap that still waits is dropped
            iec_init(&iec, &dos, nullptr);
            iec.stats = keep;
            continue;  // `in` is from before the reset
        }
        if (reset_low) {
            continue;
        }
        // A line pulled low reads 0; iec.c wants a 1 for it.
        const uint8_t low = (uint8_t)(((in & (1u << SV_PIN_SER_ATN)) ? 0 : IEC_ATN) |
                                      ((in & (1u << SV_PIN_SER_CLK)) ? 0 : IEC_CLK) |
                                      ((in & (1u << SV_PIN_SER_DATA)) ? 0 : IEC_DATA));
        const uint8_t pulls = iec_step(&iec, time_us_32(), low);
        // A high output pulls the line low through U1602.
        const uint32_t want = ((pulls & IEC_CLK) ? (1u << SV_PIN_SER_CLK_IN) : 0) |
                              ((pulls & IEC_DATA) ? (1u << SV_PIN_SER_DATA_IN) : 0);
        sio_hw->gpio_set = want;
        sio_hw->gpio_clr = out_mask & ~want;
        loops = loops + 1;
    }
}

#endif
