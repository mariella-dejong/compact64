// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The entry of the program in the target's RAM, and the boot ROM's flash
// functions.

#include "flash.h"

// First in the image (flash.ld). The supervisor sets SP and PC.
//
// The boot ROM's functions use the redundancy coprocessor (RCP, coprocessor
// 7), which faults until its salt is set (datasheet, 3.6.3.1). After a rescue
// reset the boot ROM has not got that far; setting it twice is a fault too.
__attribute__((naked, noreturn, section(".entry"))) void entry(void) {
    __asm volatile(
        "movs r0, #0\n"
        "msr msplim, r0\n"
        "ldr r0, =0xE000ED88\n"  // CPACR
        "ldr r1, [r0]\n"
        "orr r1, r1, #0xC000\n"  // CP7: full access
        "str r1, [r0]\n"
        "dsb\n"
        "isb\n"
        "mrc p7, #1, apsr_nzcv, c0, c0, #0\n"  // rcp_canary_status: N if the salt is set
        "bmi 1f\n"
        "mcrr p7, #8, r0, r1, c0\n"  // rcp_salt_core0
        "mcrr p7, #8, r0, r1, c1\n"  // rcp_salt_core1
        "1: b run\n"
        ".ltorg\n");
}

__attribute__((noreturn, used)) void run(void) {
    if (!flash_setup()) {
        for (;;) {
            __asm volatile("bkpt #0");  // the supervisor sees the core stop
        }
    }
    for (;;) {
        flash_step();
    }
}

#define CODE(a, b) ((uint32_t)(b) << 8 | (uint32_t)(a))
#define FUNC_ARM_SEC 0x0004u

typedef void *(*lookup_t)(uint32_t code, uint32_t mask);

static void (*rom_connect)(void);
static void (*rom_exit_xip)(void);
static void (*rom_erase)(uint32_t addr, uint32_t count, uint32_t block, uint8_t block_command);
static void (*rom_program)(uint32_t addr, const uint8_t *data, uint32_t count);
static void (*rom_flush)(void);

bool hw_flash_start(void) {
    const volatile uint16_t *p = (const volatile uint16_t *)0x16u;  // rom_table_lookup_val()
    __asm volatile("" : "+r"(p));  // the compiler takes an address this low for a null pointer
    const lookup_t lookup = (lookup_t)(uintptr_t)*p;
    rom_connect = lookup(CODE('I', 'F'), FUNC_ARM_SEC);
    rom_exit_xip = lookup(CODE('E', 'X'), FUNC_ARM_SEC);
    rom_erase = lookup(CODE('R', 'E'), FUNC_ARM_SEC);
    rom_program = lookup(CODE('R', 'P'), FUNC_ARM_SEC);
    rom_flush = lookup(CODE('F', 'C'), FUNC_ARM_SEC);
    if (!rom_connect || !rom_exit_xip || !rom_erase || !rom_program || !rom_flush) {
        return false;
    }
    rom_connect();
    rom_exit_xip();  // also sets up slow reads, which stay on from here
    rom_flush();
    return true;
}

void hw_flash_erase(uint32_t addr) {
    rom_erase(addr, SWF_SECTOR, 65536u, 0xD8);
    rom_flush();
}

void hw_flash_program(uint32_t addr, const uint32_t *data) {
    rom_program(addr, (const uint8_t *)data, SWF_SECTOR);
    rom_flush();
}

// The boot ROM takes whole pages. Ones leave the rest of the page as it is.
void hw_flash_program_word(uint32_t addr, uint32_t value) {
    uint32_t page[64];
    for (unsigned i = 0; i < 64; i++) {
        page[i] = i == addr / 4u % 64u ? value : 0xFFFFFFFFu;
    }
    rom_program(addr & ~255u, (const uint8_t *)page, sizeof(page));
    rom_flush();
}
