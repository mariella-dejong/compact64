// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Stand-ins for the Pico SDK, as far as c64fault.h uses it, with the
// RP2350's register bits. test_fault.cpp has the registers.

#ifndef FAULT_SIM_H
#define FAULT_SIM_H

#include <stdint.h>

struct io_bank0_hw_t {
    struct {
        uint32_t status, ctrl;
    } io[48];
};
struct pads_bank0_hw_t {
    uint32_t voltage_select, io[48];
};
struct resets_hw_t {
    uint32_t reset;
};
extern io_bank0_hw_t sim_io;
extern pads_bank0_hw_t sim_pads;
extern resets_hw_t sim_resets;
#define io_bank0_hw (&sim_io)
#define pads_bank0_hw (&sim_pads)
#define resets_hw (&sim_resets)

#define IO_BANK0_GPIO0_CTRL_OUTOVER_BITS 0x00003000u
#define IO_BANK0_GPIO0_CTRL_OUTOVER_LSB 12
#define IO_BANK0_GPIO0_CTRL_OUTOVER_VALUE_HIGH 3u
#define IO_BANK0_GPIO0_CTRL_OEOVER_BITS 0x0000C000u
#define IO_BANK0_GPIO0_CTRL_OEOVER_LSB 14
#define IO_BANK0_GPIO0_CTRL_OEOVER_VALUE_ENABLE 3u
#define PADS_BANK0_GPIO0_ISO_BITS 0x00000100u
#define PADS_BANK0_GPIO0_OD_BITS 0x00000080u
#define RESETS_RESET_I2C0_BITS 0x00000010u

static inline void hw_set_bits(uint32_t *r, uint32_t m) { *r |= m; }
static inline void hw_clear_bits(uint32_t *r, uint32_t m) { *r &= ~m; }
static inline void hw_write_masked(uint32_t *r, uint32_t v, uint32_t m) { *r = (*r & ~m) | (v & m); }

unsigned get_core_num(void);
void __wfe(void);

#endif
