// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's media side for the system simulation (#306): the launcher
// service, the SD card, the direct RAM load and the Datasette, from
// firmware/supervisor and its libraries, on models of the card, of the I2C
// controller and of the tape's state machine. media.c does what the setup()
// and loop() of supervisor.ino and the small files *_hw.cpp do.

#ifndef SYSTEM_MEDIA_H
#define SYSTEM_MEDIA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "dos.h"
#include "drive.h"
#include "startup.h"

#ifdef __cplusplus
extern "C" {
#endif

// What media.c needs from the machine.
void media_hw_wait_ns(uint64_t ns);  // the computer goes on for so long
uint64_t media_hw_ns(void);
// One I2C transaction at 400 kHz: writes wn bytes, then, after a repeated
// start, reads rn. 0, or negative without an answer.
int media_hw_i2c(uint8_t addr, const uint8_t *w, size_t wn, uint8_t *r, size_t rn);
bool media_hw_motor_on(void);
void media_hw_log(const char *line);

// The virtual drive's work on the SD card (drive_card.c).
int media_drive_mount(const dos_request_t *r, bool first, dos_answer_t *a);

// For the emulated 1541 (#408), as supervisor.ino: its disk, `drive mode` (drive_mode.c,
// with the ROM from the card) and why that waits, and the image for drive_insert() or
// drive_change().
const drive_1541_disk_t *media_drive_disk_1541(void);
void media_drive_mode(bool emulate);
const char *media_drive_waits(void);
void media_drive_image(const char *path);
unsigned media_drive_unsaved(void);

// drive.h, before media_init(): drive_swap() is for the swap key of the USB keyboard
// (Alt + F11), drive_insert() for the launcher.
typedef struct {
    bool (*swap)(void);
    void (*insert)(void), (*change)(void);
    drive_mode_link_t *(*mode_link)(void);
    uint8_t *(*rom_buffer)(void);
    bool (*changes_disk)(void), (*disk_answered)(void);
} media_drive_t;
void media_set_drive(const media_drive_t *d);
const char *media_drive_disk(void);  // the image in the drive, "" for none

typedef struct {
    const char *path;  // folders are made
    const uint8_t *data;
    uint32_t len;
} media_file_t;

// A card with these files, and the same programs as .tap: a KERNAL tape with
// the .prg `tape` as "/TAPES/TEST.TAP" if tape is not NULL.
void media_init(sv_t *sv, const media_file_t *files, size_t n, const uint8_t *tape, uint32_t tape_len);
// Takes the card out.
void media_card_out(void);
// The same once the card has taken so many more blocks.
void media_card_out_after(unsigned blocks);
unsigned media_card_written(void);  // blocks since the start
// A file as it is on the card, whether that is in the slot or not. For the end of a
// scenario: the supervisor has no card after that.
uint32_t media_card_read(const char *path, uint8_t *buf, uint32_t size);
// The main loop's part after sv_step().
void media_loop(uint32_t now_ms);
// The tape's state machine, up to now; returns true while it pulls CASS_RD low.
bool media_cass_rd_low(void);
bool media_sense_low(void);

// What the serial console's `run` and `load` do.
bool media_run(const char *path, bool load_only);
const char *media_state(void);
const char *media_error(void);  // the last error's text, "" if none
// `roms write`: false if a file is wrong. Its state ("idle" at the end) and result.
bool media_roms_write(void);
const char *media_roms_state(void);
const char *media_roms_result(void);
// `firmware write <unit>` (#343): unit as in fw_unit_t. Needs media_firmware_init()
// before the first start-up; `crossed` swaps the SWD lines of the two CIAs.
void media_firmware_init(bool crossed);
bool media_firmware_write(unsigned unit);
const char *media_firmware_state(void);
const char *media_firmware_result(void);
uint32_t media_firmware_written(void);  // bytes
typedef struct {
    uint32_t requests, runs, failures;
    unsigned card_violations;   // mistakes of the driver against the SD protocol
    uint32_t tape_edges, tape_underruns;
    const uint8_t *launcher;
    uint32_t launcher_len;
} media_stats_t;
media_stats_t media_stats(void);

#ifdef __cplusplus
}
#endif

#endif
