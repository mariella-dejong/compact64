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
    // RUN high: setup() and setup1(), then loop1() on core 1. To start it
    // again, start_firmware() puts its variables back first.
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
    // Its variables, .data and .bss: sections of their own (`seal` in the
    // Makefile), whose start and end the linker names.
    struct { char *begin, *end; } data, bss;
    // CIA 1: a hotkey of its USB keyboard, as a bit of the link's EVENTS.
    void (*set_event)(uint8_t bits);
};

#define FW_CAT_(a, b) a##b
#define FW_CAT(a, b) FW_CAT_(a, b)
#define FW_VARIABLES(name)                                                                  \
    extern char FW_CAT(__start_fwdata_, name)[], FW_CAT(__stop_fwdata_, name)[];            \
    extern char FW_CAT(__start_fwbss_, name)[], FW_CAT(__stop_fwbss_, name)[]
#define FW_SECTIONS(name)                                                                   \
    {FW_CAT(__start_fwdata_, name), FW_CAT(__stop_fwdata_, name)},                          \
        {FW_CAT(__start_fwbss_, name), FW_CAT(__stop_fwbss_, name)}

// U1401 with the bring-up ROM, the same with BUS_BANK_SOURCE=1, and that with
// programs/vector.s in place of the KERNAL; U1401 with programs/memmap.s,
// programs/serial.s (several times), programs/fast.s and programs/os.s in place of it; and with stubs for
// BASIC and the KERNAL, as a build without ROM images.
extern const Firmware fw_u1401, fw_u1401_writes, fw_u1401_vector, fw_u1401_map, fw_u1401_serial, fw_u1401_os, fw_u1401_cd, fw_u1401_list, fw_u1401_swap, fw_u1401_save,
    fw_u1401_fast, fw_u1401_stubs, fw_cia1, fw_cia2;

#endif
