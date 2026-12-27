// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// One controller with its firmware, as the board sees it (#306): the model
// of the chip, and the sketch's four entry points.

#ifndef SYSTEM_FIRMWARE_H
#define SYSTEM_FIRMWARE_H

#include "rp2350.h"

// The steps of an I2C transaction, as the target's I2C block sees them.
enum class I2c {
    WRITE_TO,   // a start with address *b and the write bit; false: no ACK
    WRITE,      // the byte *b; false: the FIFO is full, SCL is held
    READ_FROM,  // a start with address *b and the read bit; false: no ACK
    READ,       // the next byte is asked for
    GET,        // ... and is in *b; false: not yet, SCL is held
    STOP,
};

struct Firmware {
    rp::Chip *chip;
    // RUN high: setup() and setup1(), then loop1() on core 1. The firmware
    // starts once per process: its variables are not set up again.
    void (*start)();
    // One pass of loop() on core 0, for a firmware whose core 0 does not
    // watch the pins; else 0.
    void (*poll)();
    // CIA 1: the pressed keys. U1401: 0.
    bool (*set_keys)(uint64_t keys);
    // U1401: its memory, for a look from outside (as a debug probe has).
    const uint8_t *ram, *color, *rom;
    // Its I2C target (sdk.h).
    bool (*i2c)(I2c step, uint8_t *b);
};

// U1401 with the bring-up ROM, the same with BUS_BANK_SOURCE=1, and with
// programs/memmap.s, programs/serial.s (twice) and programs/os.s in place of the KERNAL.
extern const Firmware fw_u1401, fw_u1401_writes, fw_u1401_map, fw_u1401_serial, fw_u1401_os, fw_u1401_cd, fw_cia1, fw_cia2;

#endif
