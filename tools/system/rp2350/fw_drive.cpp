// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's virtual drive (#99) for the host (#306): core 1 of the
// build with SV_DRIVE=1, drive.cpp with iec.c, dos.c and d64.c, as they are.
// The
// emulated 1541 (drive_1541.cpp) is here too; the model of its electronics and disk,
// Compact64Drive, is compiled as C and linked to it. Core 0's part, the start-up, runs in the simulation itself (startup.c).

#include "sdk.h"

#include "d64.c"
#include "disk_write.c"
#include "dos.c"
#include "iec.c"
#include "drive.cpp"
#include "drive_1541.cpp"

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

static const drive_1541_disk_t *disk_1541;
static void start() {
    rp::cur = &chip;
    chip.power_on("supervisor");
    if (disk_1541) {
        drive_set_1541(disk_1541);
    }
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

FW_VARIABLES(fw_drive);
extern const DriveBoard fw_drive = {
    {&chip, start, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, FW_SECTIONS(fw_drive)},
    [](const uint8_t *d64) {
        disk = d64;
        image_request = &image;  // as drive_set_image(), without waiting
        image_seq = image_seq + 1;
    },
    [] { return (unsigned)iec.stats.frame_errors + (unsigned)iec.stats.aborts; },
    [] {
        rp::cur = &chip;
        drive_poll();
        rp::cur = nullptr;
    },
    drive_set_mounter,
    drive_swap,
    drive_insert,
    drive_change,
    [](const drive_1541_disk_t *d) { disk_1541 = d; },
    drive_mode_link,
    drive_changes_disk,
    drive_disk_answered,
    drive_runs_1541,
    drive_rom_buffer,
    d41_status,
    drive_set_device,
    [](bool on) { flash_hold = on; },
    [] { return (bool)flash_held; },
    [](bool fell) {
        const uint32_t bit = GPIO_IRQ_EDGE_FALL << 4 * SV_PIN_RESET_LINE;
        io_bank0_regs.intr[0] = fell ? bit : 0;
    },
    drive_reset_taken,
    [] { return (unsigned)resets; },
    [] {
        bool open = false;
        for (const dos_channel_t &c : dos.ch) {
            open = open || c.kind != DOS_CH_CLOSED;
        }
        return open;
    },
    [] { return iec_mode_name(iec.mode); },
};
