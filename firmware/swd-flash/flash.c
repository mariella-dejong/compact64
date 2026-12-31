// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The program that writes an RP2354B's flash from its own RAM (#343). The
// supervisor puts it there over SWD, and gives it one sector at a time
// (c64swd_mailbox.h). It runs on core 0 with interrupts masked, after a rescue
// reset, so nothing but the start of the boot ROM ran before it.
//
// The host test (tools/swd/test) runs flash_setup() and flash_step() too, with
// its own flash_hw.h.

#include "flash.h"

bool flash_setup(void) {
    if (!hw_flash_start()) {
        MAILBOX->result = SWF_NO_ROM;
        return false;
    }
    MAILBOX->ready = SWF_READY;
    return true;
}

static uint32_t run(uint32_t command, uint32_t addr, uint32_t crc) {
    if ((command != SWF_ERASE && command != SWF_WRITE) || addr % SWF_SECTOR || addr >= SWF_FLASH_SIZE) {
        return SWF_BAD_COMMAND;
    }
    if (command == SWF_WRITE && swf_crc(BUFFER, SWF_SECTOR / 4u) != crc) {
        return SWF_BAD_CRC;
    }
    const volatile uint32_t *const flash = hw_flash(addr);
    hw_flash_erase(addr);
    for (unsigned i = 0; i < SWF_SECTOR / 4u; i++) {
        if (flash[i] != 0xFFFFFFFFu) {
            return SWF_NOT_ERASED;
        }
    }
    if (command == SWF_WRITE) {
        hw_flash_program(addr, BUFFER);
        for (unsigned i = 0; i < SWF_SECTOR / 4u; i++) {
            if (flash[i] != BUFFER[i]) {
                return SWF_NOT_WRITTEN;
            }
        }
    }
    return SWF_OK;
}

void flash_step(void) {
    const uint32_t seq = MAILBOX->seq;
    if (seq == MAILBOX->done) {
        return;
    }
    hw_barrier();  // seq is written last
    MAILBOX->result = run(MAILBOX->command, MAILBOX->addr, MAILBOX->crc);
    hw_barrier();
    MAILBOX->done = seq;
}
