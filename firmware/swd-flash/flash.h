// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See flash.c. flash_hw.h has the flash and the addresses of the mailbox and
// the buffer: the one here, or the host test's.

#ifndef FLASH_H
#define FLASH_H

#include <stdbool.h>
#include <stdint.h>

#include "c64swd_mailbox.h"
#include "flash_hw.h"

// False: it cannot work, `result` says why.
bool flash_setup(void);
// One look at the mailbox, and the command in it if it is new.
void flash_step(void);

#endif
