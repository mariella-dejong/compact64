// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's request to write ROM images into the EEPROM (#52,
// LINK_REG_STORE in c64link.h). The images come in through the staging
// buffer of the direct RAM load (Compact64Load, #97). The request comes in
// from the link's interrupt; the main loop on core 0 does the work, so that
// the link answers meanwhile. Plain C, with host tests in tools/u1401/test.

#ifndef U1401_STORE_H
#define U1401_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// `done` is written by the main loop, and by the interrupt once, before the
// first request; the result only by the main loop; the rest by the interrupt.
typedef struct {
    volatile bool asked;         // there has been a request
    volatile uint8_t seq;        // the number of the last request
    volatile uint8_t done;       // the number of the last one that was done
    volatile uint8_t present;    // the images to write: LINK_ROMS_BASIC, ...
    volatile uint32_t crc32;     // of the 20 KB in the staging buffer
    volatile uint8_t error;      // the result of the last one: c64rs_error_t or LINK_STORE_E_STAGE
    volatile bool unchanged;     // the EEPROM had the same images already
} u1401_store_t;

// A write to LINK_REG_STORE; returns 0 or the error for ERROR (LINK_ERR_*).
// A repeat of the last request is dropped, and so is a new one while the
// last is not done (with an error).
uint8_t u1401_store_write(u1401_store_t *s, const uint8_t *data, size_t len);

// Byte `index` of the answer to a read of LINK_REG_STORE.
uint8_t u1401_store_read(const u1401_store_t *s, uint32_t index);

// Main loop: if there is a request, calls store(), which takes up to about
// 3 s, and keeps its result.
void u1401_store_poll(u1401_store_t *s, uint8_t (*store)(uint8_t present, uint32_t crc32, bool *unchanged));

#ifdef __cplusplus
}
#endif

#endif
