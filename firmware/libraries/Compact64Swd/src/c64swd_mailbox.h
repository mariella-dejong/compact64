// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The RAM of the target while its flash is written (#343): shared by the
// program that runs there (firmware/swd-flash) and the SWD host
// (c64swd_flash.c).

#ifndef C64SWD_MAILBOX_H
#define C64SWD_MAILBOX_H

#include <stdint.h>

#define SWF_CODE 0x20000000u     // the program, its entry first
#define SWF_CODE_SIZE 0x1000u
#define SWF_MAILBOX 0x20001000u
#define SWF_BUFFER 0x20002000u   // one sector
#define SWF_STACK_TOP 0x20004000u

#define SWF_SECTOR 4096u
#define SWF_FLASH_SIZE 0x200000u  // the RP2354B's 2 MB

#define SWF_READY 0x43363446u  // in `ready` once the program waits for commands

typedef enum {
    SWF_ERASE = 1,  // the sector at `addr`
    SWF_WRITE = 2,  // the buffer into the sector at `addr`: erased, programmed and compared
} swf_command_t;

typedef enum {
    SWF_OK = 1,
    SWF_BAD_COMMAND,  // or a wrong address
    SWF_BAD_CRC,      // the buffer did not arrive as it was sent
    SWF_NOT_ERASED,   // the flash does not read as it should
    SWF_NOT_WRITTEN,
    SWF_NO_ROM,       // a function of the boot ROM is missing; in `result`, instead of `ready`
} swf_result_t;

// The host writes command, addr and crc, then seq with another number. The
// program sets result, then done to that number.
typedef struct {
    uint32_t ready;
    uint32_t seq, command, addr, crc;
    uint32_t done, result;
} swf_mailbox_t;

// CRC-32 as in zlib, of `n` words.
static inline uint32_t swf_crc(const uint32_t *words, uint32_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        c ^= words[i];
        for (unsigned b = 0; b < 32; b++) {
            c = c >> 1 ^ (c & 1u ? 0xEDB88320u : 0);
        }
    }
    return ~c;
}

#endif
