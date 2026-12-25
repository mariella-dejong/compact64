// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The clock synthesizer Y1202 (MS5351M, or the Si5351A-B-GT in its place)
// makes the VIC-II's colour and dot clocks and the buck converter sync from
// one PLL (#76, main board README, System clocks). The supervisor (U1301)
// programs it at address 0x60 on I2C0 (GPIO40 SDA, GPIO41 SCL, pulled up by
// R1306 and R1312) before `POWER_ON`, and enables its outputs later, once
// `CAN+5V` is up and before the controllers and the 6510 are released (#48).
//
// The register values come from c64clock_regs.h, which
// tools/clock/si5351_check.py generates from the README's Frequencies table.
//
// A typical start-up:
//
//   c64clock_bus_init(i2c0, 400000);
//   c64clock_report_t r;
//   if (c64clock_program(i2c0, standard, &r) != C64CLOCK_OK) { report r }
//   ... POWER_ON, wait for CAN+5V ...
//   c64clock_set_outputs(i2c0, true, &r);
//
// All calls block, with timeouts. c64clock_program() waits at most about
// 200 ms (100 ms for the end of the power-up, 100 ms for the lock, plus the
// transfers); the other calls at most a few transfer timeouts of 5 ms.

#ifndef C64CLOCK_H
#define C64CLOCK_H

#include <stdbool.h>
#include <stdint.h>

#include "hardware/i2c.h"

#ifdef __cplusplus
extern "C" {
#endif

#define C64CLOCK_SDA_PIN 40u
#define C64CLOCK_SCL_PIN 41u
#define C64CLOCK_ADDRESS 0x60u

// The video standard. PAL is the default (#152, #156): the board has an
// 8565. NTSC is for a board with an 8562. The setting must match the VIC-II.
typedef enum {
    C64CLOCK_PAL = 0,
    C64CLOCK_NTSC = 1,
} c64clock_standard_t;

#define C64CLOCK_STANDARD_DEFAULT C64CLOCK_PAL

typedef enum {
    C64CLOCK_OK = 0,
    C64CLOCK_NO_ANSWER,     // no acknowledge at 0x60: missing, unpowered or another address
    C64CLOCK_BUS_TIMEOUT,   // a transfer did not finish: SDA or SCL held low
    C64CLOCK_NOT_READY,     // SYS_INIT stayed set: the device did not finish its power-up
    C64CLOCK_NO_LOCK,       // LOL_A stayed set after the PLL reset: no crystal, or PLLA out of range
    C64CLOCK_MISMATCH,      // a register read back differs from what was written
    C64CLOCK_BAD_STANDARD,  // not C64CLOCK_PAL or C64CLOCK_NTSC
} c64clock_error_t;

// What a call found. `reg`, `expected` and `got` describe the first failing
// access or mismatch; `status` is register 0 as last read.
typedef struct {
    c64clock_error_t error;
    uint8_t reg;
    uint8_t expected;
    uint8_t got;
    uint8_t status;
    uint8_t mismatches;  // registers that read back wrong
    uint32_t lock_us;    // from LOL_A seen set after the PLL reset to LOL_A clear
} c64clock_report_t;

// A frequency in Hz: exactly num / den, and rounded.
typedef struct {
    uint64_t num;
    uint32_t den;
    uint32_t hz;
} c64clock_hz_t;

typedef struct {
    c64clock_hz_t colour;  // CLK0, VIC-II pin 21
    c64clock_hz_t dot;     // CLK1, VIC-II pin 22
    c64clock_hz_t sync;    // CLK2, buck converter sync
    c64clock_hz_t phi0;    // the VIC-II's PHI0 output, dot clock / 8 (chip check, #50)
} c64clock_frequencies_t;

// Sets GPIO40 and GPIO41 to I2C and starts `i2c` (i2c0 on the supervisor)
// at `baud`; the synthesizer takes up to 400 kHz. The board has 4.7k
// pull-ups; the pads' pull-ups are switched on as well, for a bench board
// without them. The controllers share this bus. Clears the bus first (nine
// clocks on SCL and a stop), in case a slave was reset in mid-transfer.
void c64clock_bus_init(i2c_inst_t *i2c, uint32_t baud);

// Clears the bus and starts `i2c` again at the rate given to
// c64clock_bus_init(). The calls below do this themselves after a
// C64CLOCK_BUS_TIMEOUT, so that a retry starts on a free bus.
void c64clock_bus_recover(i2c_inst_t *i2c);

// Programs the synthesizer for `standard` with its outputs disabled (low):
// waits for the end of its power-up (a part that does not acknowledge yet
// counts as still powering up), writes the register sequence, waits for
// PLLA to lock and reads every configuration register back, except the
// bits that the 10-pin part does not have and reserved bits (the masks are in
// c64clock_regs.h). The outputs stay disabled; c64clock_set_outputs() enables them. `report` may be NULL.
c64clock_error_t c64clock_program(i2c_inst_t *i2c, c64clock_standard_t standard, c64clock_report_t *report);

// Reads the configuration registers back and compares them with `standard`,
// and checks that PLLA is locked.
c64clock_error_t c64clock_verify(i2c_inst_t *i2c, c64clock_standard_t standard, c64clock_report_t *report);

// Enables CLK0 to CLK2, or disables all outputs (low), and reads it back.
c64clock_error_t c64clock_set_outputs(i2c_inst_t *i2c, bool on, c64clock_report_t *report);

// Reads one register.
c64clock_error_t c64clock_read(i2c_inst_t *i2c, uint8_t reg, uint8_t *value);

// The exact frequencies of `standard`, or NULL for an invalid one.
const c64clock_frequencies_t *c64clock_frequencies(c64clock_standard_t standard);

// "PAL" or "NTSC" ("?" for an invalid value).
const char *c64clock_standard_name(c64clock_standard_t standard);

// Parses "PAL" or "NTSC", in any case, for example from a setting on the SD
// card. Returns false, and leaves `standard` unchanged, for anything else.
bool c64clock_parse_standard(const char *text, c64clock_standard_t *standard);

// A short name of an error, such as "no-answer".
const char *c64clock_error_name(c64clock_error_t error);

#ifdef __cplusplus
}
#endif

#endif
