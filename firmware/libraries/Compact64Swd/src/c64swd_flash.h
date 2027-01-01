// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Writes the flash of an RP2354B over SWD (#343), with a small program in
// its RAM (firmware/swd-flash) that calls the boot ROM's flash functions.
// Whatever is in the flash does not matter, and is never started.

#ifndef C64SWD_FLASH_H
#define C64SWD_FLASH_H

#include "c64swd.h"
#include "c64swd_mailbox.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    C64SWD_FLASH_OK = 0,
    C64SWD_FLASH_SIZE,     // the image is empty or larger than the flash
    C64SWD_FLASH_SOURCE,   // read() failed
    C64SWD_FLASH_LINK,     // SWD: see `link`
    C64SWD_FLASH_PROGRAM,  // the program did not start, or stopped
    C64SWD_FLASH_CHIP,     // the program reported an error: see `result`
    C64SWD_FLASH_PENDING,  // c64swd_flash_step(): not done yet
} c64swd_flash_error_t;

typedef struct {
    c64swd_t *swd;
    c64swd_error_t link;
    uint32_t result;  // swf_result_t
    uint32_t addr;    // the sector at the time of an error
    uint32_t seq;
    uint32_t next;    // the sector that c64swd_flash_step() writes
} c64swd_flash_t;

// The image: `n` bytes at `offset` into `buf`. False on an error.
typedef struct {
    void *ctx;
    uint32_t size;
    bool (*read)(void *ctx, uint32_t offset, void *buf, uint32_t n);
    void (*progress)(void *ctx, uint32_t done);  // bytes; may be NULL
} c64swd_image_t;

// Right after RUN went high. Connects, stops the chip with a rescue reset, and
// starts the program (`words` words of swd_flash.h).
c64swd_flash_error_t c64swd_flash_begin(c64swd_flash_t *f, c64swd_t *swd, const uint32_t *program, uint32_t words);
// Writes and verifies the image. Its first sector, without which the boot
// ROM starts nothing, is erased first and written last: a write that is cut
// off leaves a chip that stays in its boot ROM, not half a firmware. Within that
// sector the program (firmware/swd-flash) does the same with the block's marker.
c64swd_flash_error_t c64swd_flash_write(c64swd_flash_t *f, const c64swd_image_t *image);
// The same in parts, for a main loop: start, then step until it is not
// PENDING. Each writes at most one sector.
c64swd_flash_error_t c64swd_flash_start(c64swd_flash_t *f, const c64swd_image_t *image);
c64swd_flash_error_t c64swd_flash_step(c64swd_flash_t *f, const c64swd_image_t *image);
// Lets go of the pins. RUN low and high then starts the new firmware.
void c64swd_flash_end(c64swd_flash_t *f);

const char *c64swd_flash_error_name(c64swd_flash_error_t e);

#ifdef __cplusplus
}
#endif

#endif
