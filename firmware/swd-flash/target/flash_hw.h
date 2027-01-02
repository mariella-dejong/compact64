// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The flash on the chip, through the boot ROM (RP2350 datasheet, chapter 5).

#ifndef FLASH_HW_H
#define FLASH_HW_H

#include <stdbool.h>
#include <stdint.h>

#include "c64swd_mailbox.h"

#define MAILBOX ((volatile swf_mailbox_t *)SWF_MAILBOX)
#define BUFFER ((uint32_t *)SWF_BUFFER)

// Not cached and without address translation.
static inline const volatile uint32_t *hw_flash(uint32_t addr) {
    return (const volatile uint32_t *)(0x1C000000u + addr);
}
static inline void hw_barrier(void) { __asm volatile("dmb" ::: "memory"); }

bool hw_flash_start(void);
void hw_flash_erase(uint32_t addr);
void hw_flash_program(uint32_t addr, const uint32_t *data);  // a sector
void hw_flash_program_word(uint32_t addr, uint32_t value);

#endif
