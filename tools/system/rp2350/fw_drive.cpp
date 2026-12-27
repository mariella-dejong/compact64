// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's virtual drive (#99) for the host (#306): core 1 of the
// build with SV_DRIVE=1, drive.cpp with iec.c, dos.c and d64.c, as they are.
// Core 0's part, the start-up, runs in the simulation itself (startup.c).

#define SV_DRIVE 1
#include "sdk.h"

#include "d64.c"
#include "dos.c"
#include "iec.c"
#include "drive.cpp"

#include "drive_board.h"
#include "firmware.h"

void hw_printf(const char *, ...) {}

static const uint8_t *disk;
static int read_disk(void *, unsigned track, unsigned sector, uint8_t *buf) {
    const long at = d64_offset(track, sector);
    if (at < 0) {
        return -1;
    }
    memcpy(buf, disk + at, 256);
    return 0;
}
static const vd_image_t image = {nullptr, read_disk, nullptr};

static void start() {
    rp::cur = &chip;
    chip.power_on("supervisor");
    // With or without the device number, as this version of drive.h has it.
    [](auto device) {
        if constexpr (requires { drive_init(device); }) {
            drive_init(device);
        } else {
            ((void (*)())drive_init)();
        }
    }((uint8_t)8);
    // hw_init() makes them outputs, low.
    const uint out[] = {SV_PIN_SER_CLK_IN, SV_PIN_SER_DATA_IN};
    for (const uint g : out) {
        gpio_init(g);
        gpio_set_dir(g, GPIO_OUT);
    }
    setup1();
    // The loop reads the pins once per round and writes twice.
    chip.start_core(1, loop1, 1ull << SV_PIN_RESET_LINE | 1ull << SV_PIN_SER_ATN | 1ull << SV_PIN_SER_CLK | 1ull << SV_PIN_SER_DATA, 12);
    rp::cur = nullptr;
}

extern const DriveBoard fw_drive = {
    {&chip, start, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr},
    [](const uint8_t *d64) {
        disk = d64;
        image_request = &image;  // as drive_set_image(), without waiting
        image_seq = image_seq + 1;
    },
    [] { return (unsigned)iec.stats.frame_errors + (unsigned)iec.stats.aborts; },
#if __has_include("drive_card.h")
    [] {
        rp::cur = &chip;
        drive_poll();
        rp::cur = nullptr;
    },
    [](int (*fn)(const char *, bool, const void **)) { drive_set_mounter((drive_mounter_t)fn); },
#else
    nullptr,
    nullptr,
#endif
};
