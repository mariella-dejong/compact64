// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Writing the C64's ROM images from the SD card into U1401's EEPROM (#52),
// for the command `roms write [folder]`. Only that command starts it.
//
//   1. The files basic.bin, kernal.bin (8 KB each) and char.bin (4 KB) are
//      read and checked. Nothing else has happened yet if one is wrong.
//   2. A service start (sv_request_service(), startup.h): everything off,
//      then the rails and U1401 on, with ~RESET low. It does not check the
//      ROM images, so it works on a board that has none.
//   3. The 20 KB go into U1401's staging buffer, with the direct RAM load's
//      registers (#97), but without a COMMIT: the C64's RAM is not touched.
//   4. U1401 writes them into the EEPROM (LINK_REG_STORE) and reads them back.
//   5. A normal restart, in which U1401 loads and the supervisor checks them.
//
// The files in the folder are the whole new set: an image without a file is
// not in the EEPROM afterwards. Plain C with hooks, for the host tests.

#ifndef ROM_WRITE_H
#define ROM_WRITE_H

#include <stdbool.h>
#include <stdint.h>

#include "fatfs/ff.h"
#include "u1401_load.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RW_SIZE 0x5000u          // BASIC, KERNAL, character ROM
#define RW_FOLDER "/roms"        // without a folder in the command
#define RW_PATH_MAX 256u
#define RW_START_MS 20000u       // longest service start; it has its own, shorter timeouts
#define RW_STORE_MS 15000u       // longest store: 2.7 s, more with a worn or slow EEPROM
#define RW_POLL_MS 20u

typedef enum { RW_SERVICE_WAIT, RW_SERVICE_READY, RW_SERVICE_GONE } rw_service_t;

typedef struct {
    void *ctx;
    const ul_link_t *link;       // to U1401
    FRESULT (*mount)(void *ctx);       // with the card's lock held
    void (*card_failed)(void *ctx);    // after a read error, with the lock held
    void (*keepalive)(void *ctx);
    void (*start_service)(void *ctx);
    // READY: U1401 runs and ~RESET is low, for the service start. GONE: the
    // start-up ended in a fault, or somebody asked for another one.
    rw_service_t (*service)(void *ctx);
    void (*restart)(void *ctx);
    void (*log)(void *ctx, const char *line);
    uint32_t lock_ms;            // longest wait for the card's lock
} rw_config_t;

typedef enum { RW_IDLE, RW_START, RW_SEND, RW_STORE } rw_state_t;

typedef struct {
    rw_config_t cfg;
    rw_state_t state;
    uint32_t t_state, t_poll;
    uint8_t present;             // LINK_ROMS_BASIC, ...
    uint8_t seq;                 // the store request's number
    bool sent;
    ul_send_t send;
    char result[80];             // of the last command, "-" before the first
    uint8_t buf[RW_SIZE];
} rw_t;

void rw_init(rw_t *w, const rw_config_t *cfg);
// The command. False: a file is wrong or missing (`result`) or one is under
// way, and nothing was done. True: rw_step() does the rest.
bool rw_begin(rw_t *w, const char *folder, uint32_t now_ms);
// From the main loop.
void rw_step(rw_t *w, uint32_t now_ms);
bool rw_busy(const rw_t *w);
const char *rw_state_name(const rw_t *w);

#ifdef __cplusplus
}
#endif

#endif
