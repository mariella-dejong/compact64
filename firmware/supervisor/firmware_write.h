// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Writing the firmware of U1401, U1501 or U1601 from the SD card over SWD
// (#343), for the command `firmware write <unit> [file]`. Only that command
// starts it.
//
//   1. The whole file is read and checked: a firmware image for that
//      controller, and not too old for this supervisor. Nothing else has
//      happened yet if it is wrong.
//   2. A service start (sv_request_program(), startup.h): everything off,
//      then the rails on and only this controller's RUN high, ~RESET low.
//   3. Compact64Swd stops the chip in its boot ROM and writes its flash, one
//      sector per call of fw_step(). It does not need the old firmware.
//   4. A normal restart, which asks the controller for its version (#53).
//
// If step 3 is cut off, also by a loss of power (#111), the controller has no
// firmware that starts, the next start-up stops with its code (41 to 43), and
// the command can be repeated.
// Plain C with hooks, for the host tests.

#ifndef FIRMWARE_WRITE_H
#define FIRMWARE_WRITE_H

#include <c64swd_flash.h>
#include <stdbool.h>
#include <stdint.h>

#include "fatfs/ff.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FW_FOLDER "/firmware"  // <unit>.bin in it, without a file in the command
#define FW_PATH_MAX 256u
#define FW_START_MS 20000u     // longest service start; it has its own, shorter timeouts

typedef enum { FW_U1401, FW_CIA1, FW_CIA2, FW_UNITS } fw_unit_t;

typedef enum { FW_SERVICE_WAIT, FW_SERVICE_READY, FW_SERVICE_GONE } fw_service_t;

typedef struct {
    void *ctx;
    c64swd_pins_t pins[FW_UNITS];
    const uint32_t *program;     // swd_flash.h
    uint32_t program_words;
    FRESULT (*mount)(void *ctx);     // with the card's lock held
    void (*card_failed)(void *ctx);  // after a read error, with the lock held
    void (*keepalive)(void *ctx);
    void (*start_service)(void *ctx, fw_unit_t unit);
    // READY: only that controller's RUN is high. GONE: the start-up ended in
    // a fault, or somebody asked for another one.
    fw_service_t (*service)(void *ctx);
    void (*restart)(void *ctx);
    void (*log)(void *ctx, const char *line);
    uint32_t lock_ms;            // longest wait for the card's lock
} fw_config_t;

typedef enum { FW_IDLE, FW_START, FW_WRITE } fw_state_t;

typedef struct {
    fw_config_t cfg;
    fw_state_t state;
    fw_unit_t unit;
    uint32_t t_state;
    char path[FW_PATH_MAX];
    uint32_t size;               // of the file that was checked
    uint32_t written;            // bytes
    c64swd_t swd;
    c64swd_flash_t flash;
    char result[96];             // of the last command, "-" before the first
    uint32_t buf[SWF_SECTOR / 4u];
} fw_t;

void fw_init(fw_t *w, const fw_config_t *cfg);
// "u1401", "cia1", "cia2"; false if it is none of them.
bool fw_parse_unit(const char *name, size_t len, fw_unit_t *unit);
const char *fw_unit_name(fw_unit_t unit);
// The command. False: the file is wrong or missing (`result`) or a write is
// under way, and nothing was done. True: fw_step() does the rest.
bool fw_begin(fw_t *w, fw_unit_t unit, const char *path, uint32_t now_ms);
// From the main loop. The longest call takes about as long as one sector,
// or as the start of the chip, and feeds the watchdog through the pins'
// millis().
void fw_step(fw_t *w, uint32_t now_ms);
bool fw_busy(const fw_t *w);
const char *fw_state_name(const fw_t *w);

#ifdef __cplusplus
}
#endif

#endif
