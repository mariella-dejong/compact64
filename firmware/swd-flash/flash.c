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

// The boot ROM starts what is in the flash if it finds the start marker of a
// block in the first 4 KB (RP2350 datasheet, 5.9). It does not check the rest.
// So the marker goes before the first sector is erased, and comes back when all
// of the sector is there (#111): a loss of power in between leaves a chip that
// stays in its boot ROM, never one that starts half a firmware. Programming
// only clears bits, so neither needs an erase. If the same number is in the
// sector more than once, the first is the block's (crt0 has it behind the vector
// table): it is cleared first and written last.
#define BLOCK_START 0xFFFFDED3u

static bool clear_markers(void) {
    const volatile uint32_t *const flash = hw_flash(0);
    for (unsigned i = 0; i < SWF_SECTOR / 4u; i++) {
        if (flash[i] == BLOCK_START) {
            hw_flash_program_word(4u * i, 0);
            if (flash[i] != 0) {
                return false;
            }
        }
    }
    return true;
}

// The buffer into the erased sector.
static bool program(uint32_t addr) {
    const volatile uint32_t *const flash = hw_flash(addr);
    uint32_t marker[SWF_SECTOR / 4u / 32u];
    for (unsigned i = 0; i < SWF_SECTOR / 4u; i++) {
        const uint32_t bit = 1u << (i % 32u);
        if (bit == 1u) {
            marker[i / 32u] = 0;
        }
        if (addr == 0 && BUFFER[i] == BLOCK_START) {
            marker[i / 32u] |= bit;
            BUFFER[i] = 0xFFFFFFFFu;
        }
    }
    hw_flash_program(addr, BUFFER);
    for (unsigned i = 0; i < SWF_SECTOR / 4u; i++) {
        if (flash[i] != BUFFER[i]) {
            return false;
        }
    }
    for (unsigned i = SWF_SECTOR / 4u; i-- > 0;) {
        if (marker[i / 32u] >> (i % 32u) & 1u) {
            hw_flash_program_word(addr + 4u * i, BLOCK_START);
            if (flash[i] != BLOCK_START) {
                return false;
            }
        }
    }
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
    if (addr == 0 && !clear_markers()) {
        return SWF_NOT_ERASED;
    }
    hw_flash_erase(addr);
    for (unsigned i = 0; i < SWF_SECTOR / 4u; i++) {
        if (flash[i] != 0xFFFFFFFFu) {
            return SWF_NOT_ERASED;
        }
    }
    return command == SWF_WRITE && !program(addr) ? SWF_NOT_WRITTEN : SWF_OK;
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
