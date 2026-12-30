// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// An SWD host for one RP2350 as the target (#343): its debug port, its
// memory through the AHB access port of a core, and halting and starting
// that core. Plain C without hardware access: the pins are functions, so the
// host test (tools/swd/test) runs it against a model of the target.
//
// Sources: RP2350 datasheet, section 3.5 (the connection sequence, the
// addresses of the access ports, the rescue reset), and Arm's Debug
// Interface specification ADIv6 (IHI 0074) and Armv8-M Architecture
// Reference Manual for the registers.
//
// Usual order: c64swd_connect() after RUN went high, c64swd_rescue() to stop
// the chip in its boot ROM whatever is in its flash, c64swd_halt() for both
// cores, c64swd_write() of a program into RAM, c64swd_start().

#ifndef C64SWD_H
#define C64SWD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The two pins. Bits go LSB first, at most 32 at a time.
typedef struct {
    void *ctx;
    void (*write)(void *ctx, uint32_t bits, unsigned n);  // SWDIO out, changed while SWCLK is low
    uint32_t (*read)(void *ctx, unsigned n);              // SWDIO sampled before each rising edge
    void (*drive)(void *ctx, bool on);                    // SWDIO as an output or an input, without a clock
    uint32_t (*millis)(void *ctx);                        // may also feed a watchdog: called in every wait
    void (*release)(void *ctx);                           // both pins as inputs again; may be NULL
} c64swd_pins_t;

typedef enum {
    C64SWD_OK = 0,
    C64SWD_NO_ANSWER,  // no or a wrong acknowledge: no target, RUN low, not connected
    C64SWD_WAIT,       // the target kept answering WAIT
    C64SWD_FAULT,      // a memory access failed (bus error), or the access port is off
    C64SWD_PARITY,     // data from the target with wrong parity
    C64SWD_TIMEOUT,    // the target did not get to the state that was waited for
    C64SWD_ALIGN,      // address or length not a multiple of 4
} c64swd_error_t;

const char *c64swd_error_name(c64swd_error_t e);

typedef struct {
    c64swd_pins_t pins;
    uint32_t dpidr;      // of the last connect
    // What the target's registers hold, to leave out writes that change nothing.
    uint32_t select;
    bool select_known;
    uint32_t csw_ap;     // the access port whose CSW is set, 0: none
    // Statistics
    uint32_t waits, faults, parity_errors;
} c64swd_t;

void c64swd_init(c64swd_t *d, const c64swd_pins_t *pins);

// From the dormant state after RUN (or any other) to a powered debug port.
c64swd_error_t c64swd_connect(c64swd_t *d);
// Lets go of the pins, after the clocks that the last transfer needs.
void c64swd_release(c64swd_t *d);

// Rescue reset: the chip starts again and stops in the boot ROM, before
// it uses its flash. Connects again by itself. Needs an earlier connect.
c64swd_error_t c64swd_rescue(c64swd_t *d);

// Memory and memory-mapped registers, 32 bits at a time, through core 0's
// access port (secure, privileged). A block that failed can be repeated.
c64swd_error_t c64swd_write(c64swd_t *d, uint32_t addr, const uint32_t *words, size_t n);
c64swd_error_t c64swd_read(c64swd_t *d, uint32_t addr, uint32_t *words, size_t n);
c64swd_error_t c64swd_write32(c64swd_t *d, uint32_t addr, uint32_t value);
c64swd_error_t c64swd_read32(c64swd_t *d, uint32_t addr, uint32_t *value);

// Core 0 or 1.
c64swd_error_t c64swd_halt(c64swd_t *d, unsigned core);
// Starts a halted core at `entry` with interrupts masked and its MPU off, so
// that code in RAM runs, whatever the boot ROM had set up. The code there
// must set MSPLIM before it uses the stack at `sp`.
c64swd_error_t c64swd_start(c64swd_t *d, unsigned core, uint32_t entry, uint32_t sp);
// True once the core is halted (a BKPT) or locked up.
c64swd_error_t c64swd_stopped(c64swd_t *d, unsigned core, bool *stopped);

#ifdef __cplusplus
}
#endif

#endif
