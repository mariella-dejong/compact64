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
#include "hardware/gpio.h"
#include "hardware/structs/sio.h"
#include "hardware/timer.h"
#include "pins.h"
#include "sv_hw.h"

static dos_t dos;
static iec_t iec;

// Core 0 to core 1.
static volatile bool ready;
static const vd_image_t *volatile image_request;
static volatile bool image_requested;
static volatile int device_request = -1;

// Core 1 to core 0.
static volatile uint32_t loops, resets;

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

static const vd_image_t demo_image = {nullptr, demo_read, nullptr, nullptr};

const vd_image_t *drive_demo_image(void) { return &demo_image; }

// ---- Core 0 side ----

void drive_init(void) {
    // Inputs without pulls: the bus has its own 1k pull-ups. GPIO11 and
    // GPIO12 are outputs, low, since hw_init() (erratum E9).
    const uint pins[] = {SV_PIN_SER_ATN, SV_PIN_SER_CLK, SV_PIN_SER_DATA};
    for (uint pin : pins) {
        gpio_init(pin);
        gpio_disable_pulls(pin);
    }
    dos_reset(&dos, drive_demo_image(), SV_DRIVE_DEVICE);
    iec_init(&iec, &dos, nullptr);
    char line[64];
    snprintf(line, sizeof(line), "drive on, device %u, demo disk", (unsigned)SV_DRIVE_DEVICE);
    sv_hw_log(line);
    ready = true;
}

void drive_set_image(const vd_image_t *img) {
    image_request = img;
    image_requested = true;
}

void drive_set_device(uint8_t device) { device_request = device; }

void drive_print_status(void) {
    const iec_stats_t s = iec.stats;  // a copy; counters may be a step apart
    Serial.printf("drive device=%u mode=%s listener=%d talker=%d atn=%lu rx=%lu tx=%lu eoi_rx=%lu eoi_tx=%lu "
                  "frame_errors=%lu aborts=%lu resets=%lu loops=%lu gap_max_us=%lu\n",
                  (unsigned)dos.device, iec_mode_name(iec.mode), (int)iec.listener, (int)iec.talker,
                  (unsigned long)s.atn, (unsigned long)s.rx, (unsigned long)s.tx, (unsigned long)s.eoi_rx,
                  (unsigned long)s.eoi_tx, (unsigned long)s.frame_errors, (unsigned long)s.aborts,
                  (unsigned long)resets, (unsigned long)loops, (unsigned long)s.gap_max_us);
}

// Timing on core 0, for the CPU budget (README.md, Virtual drive): an idle
// bus step, and the longest DOS calls, the OPEN of "$" and of a file, on
// scratch copies over the demo disk. Core 1's own figure is gap_max_us.
void drive_bench(void) {
    static dos_t d;
    static iec_t b;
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
    Serial.printf("drive bench step_ns=%lu open_dir_us=%lu open_file_us=%lu\n",
                  (unsigned long)(steps_us * 1000ull / n), (unsigned long)open_us[0], (unsigned long)open_us[1]);
}

// ---- Core 1 ----

void setup1() {
    while (!ready) {
        tight_loop_contents();
    }
}

void loop1() {
    const uint32_t out_mask = (1u << SV_PIN_SER_CLK_IN) | (1u << SV_PIN_SER_DATA_IN);
    bool in_reset = false;
    for (;;) {
        const uint32_t in = sio_hw->gpio_in;
        // ~RESET (GPIO1) resets the drive, as on a 1541.
        if (!(in & (1u << SV_PIN_RESET_LINE))) {
            if (!in_reset) {
                in_reset = true;
                resets = resets + 1;
                sio_hw->gpio_clr = out_mask;
                const iec_stats_t keep = iec.stats;
                dos_reset(&dos, dos.img, dos.device);
                iec_init(&iec, &dos, nullptr);
                iec.stats = keep;
            }
            continue;
        }
        in_reset = false;
        if (image_requested) {
            image_requested = false;
            dos_set_image(&dos, image_request);
        }
        if (device_request >= 0) {
            dos.device = (uint8_t)device_request;
            device_request = -1;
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
