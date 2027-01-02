// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The host test's flash for firmware/swd-flash/flash.c: the mailbox and the
// buffer are in the RAM of the model.

#ifndef FLASH_HW_H
#define FLASH_HW_H

#include <stdbool.h>
#include <stdint.h>

#include "c64swd_mailbox.h"

extern uint32_t *const model_ram;

#define MAILBOX ((volatile swf_mailbox_t *)&model_ram[(SWF_MAILBOX - SWF_CODE) / 4u])
#define BUFFER ((uint32_t *)&model_ram[(SWF_BUFFER - SWF_CODE) / 4u])

const volatile uint32_t *hw_flash(uint32_t addr);
static inline void hw_barrier(void) {}
bool hw_flash_start(void);
void hw_flash_erase(uint32_t addr);
void hw_flash_program(uint32_t addr, const uint32_t *data);
void hw_flash_program_word(uint32_t addr, uint32_t value);

#endif
