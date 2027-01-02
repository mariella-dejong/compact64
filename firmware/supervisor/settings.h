// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's settings in its own flash (#111): two copies in two
// flash sectors, written alternately, each with a sequence number and a
// CRC-32. A write erases and programs the sector of the older copy, so a
// loss of power at any moment leaves the newer copy intact: at the next
// start the newest copy with a good CRC wins, and with none the defaults
// apply. Plain C; the flash is behind sv_flash_t, so the host tests can cut
// the power in the middle of every step.

#ifndef SV_SETTINGS_H
#define SV_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// What is stored. New fields go at the end: an older record that is
// shorter gets the defaults for them.
typedef struct {
    uint8_t standard;      // 0 PAL, 1 NTSC (#156)
    uint8_t drive_device;  // virtual drive (#99): 4 to 30, 0 off
    // Bring-up options (#256). The repeat mode is not stored: it would
    // cycle the board at every power-up until someone noticed.
    uint8_t bringup_skip;  // bit 0: no PHI0 check, bit 1: no PHI2 check
    uint8_t bringup_run;   // the RUN lines raised (SV_RUN_... of startup.h), 7: all
    uint8_t bringup_hold;  // 1: stop in `held`
    uint8_t bringup_stubs; // 1: start with stub ROM images (#52)
    uint8_t drive_mode;    // virtual drive: 0 the DOS of dos.c, 1 an emulated 1541 (#408)
} sv_settings_t;

void sv_settings_default(sv_settings_t *s);

#define SV_FLASH_SLOTS 2u
#define SV_FLASH_SLOT_SIZE 4096u  // one erasable sector each
#define SV_FLASH_PAGE 256u        // a record fits in one page

// The two sectors. Each function returns 0, or negative on an error.
typedef struct {
    void *ctx;
    int (*read)(void *ctx, unsigned slot, uint32_t off, void *buf, size_t len);
    int (*erase)(void *ctx, unsigned slot);  // the whole sector to 0xFF
    int (*program)(void *ctx, unsigned slot, uint32_t off, const void *data, size_t len);  // within one page
} sv_flash_t;

typedef struct {
    const sv_flash_t *flash;
    sv_settings_t cur;
    uint32_t seq;      // of the copy in use; 0: defaults, nothing stored
    int slot;          // where that copy is, -1: none
    unsigned writes;   // since start
} sv_store_t;

// Reads both copies and takes the newest good one, or the defaults.
// Returns the slot used, or -1 for the defaults.
int sv_store_load(sv_store_t *st, const sv_flash_t *flash);

// Writes `s` into the other slot, if it differs from what is stored.
// Returns 0 (also when nothing had to be written), or negative: the flash
// reported an error, or the copy did not read back. The old copy then
// stays in use.
int sv_store_save(sv_store_t *st, const sv_settings_t *s);

uint32_t sv_crc32(const void *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif
