// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The ROM images of U1401 in the EEPROM U1403 (#52): an AT24C256C with 32 KB
// at address 0x57 on U1401's I2C1 (GPIO42 SDA, GPIO43 SCL, pulled up by R1407
// and R1408). Only U1401 is on that bus. The EEPROM holds one set of images:
//
//   0x0000  header, one page of 64 bytes
//   0x0040  free
//   0x1000  the 20 KB array that U1401 serves: BASIC (8 KB), KERNAL (8 KB)
//           and character ROM (4 KB), in the order of c64bus_pins.h
//   0x6000  free
//
// Header, little endian:
//
//   0   4   magic "C64R"
//   4   1   layout version, 1
//   5   1   parts present: bit 0 BASIC, bit 1 KERNAL, bit 2 character ROM
//   6   1   parts that are stubs, the same bits
//   7   1   0
//   8   8   ROM ID: the start of the SHA-256 of the 20 KB (rom_image.py), with
//           zeros for a part that is not present
//   16  12  CRC-32 of each part, in the order above; 0 if not present
//   28  32  0
//   60  4   CRC-32 of bytes 0 to 59
//
// c64rs_store() erases the header first and writes it last. After a loss of
// power in between, the EEPROM holds no valid set, never a mixed one.
//
// All calls block, with timeouts. At 400 kHz a load takes about 0.5 s and a
// store up to about 2.7 s. Without an EEPROM they return after about 10 ms.

#ifndef C64ROMSTORE_H
#define C64ROMSTORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hardware/i2c.h"

#ifdef __cplusplus
extern "C" {
#endif

#define C64RS_SDA_PIN 42u
#define C64RS_SCL_PIN 43u
#define C64RS_ADDRESS 0x57u
#define C64RS_BAUD 400000u

#define C64RS_PAGE 64u
#define C64RS_HEADER_AT 0x0000u
#define C64RS_IMAGES_AT 0x1000u
#define C64RS_LAYOUT 1u

#define C64RS_PARTS 3u
#define C64RS_BASIC_SIZE 0x2000u
#define C64RS_KERNAL_SIZE 0x2000u
#define C64RS_CHAR_SIZE 0x1000u
#define C64RS_SIZE (C64RS_BASIC_SIZE + C64RS_KERNAL_SIZE + C64RS_CHAR_SIZE)

// The bits of the part masks.
#define C64RS_BASIC 0x01u
#define C64RS_KERNAL 0x02u
#define C64RS_CHAR 0x04u
#define C64RS_ALL 0x07u

typedef enum {
    C64RS_OK = 0,
    C64RS_NO_ANSWER,    // no acknowledge at 0x57: missing or unpowered
    C64RS_BUS_TIMEOUT,  // a transfer did not finish: SDA or SCL held low
    C64RS_EMPTY,        // no header: never written, erased, or a store was cut off
    C64RS_BAD_HEADER,   // the header's CRC is wrong: a store was cut off, or damage
    C64RS_BAD_LAYOUT,   // a header of another layout version
    C64RS_BAD_IMAGE,    // a part is missing or its CRC is wrong; the others are good
    C64RS_VERIFY,       // the EEPROM did not keep what was written (`addr` in the report)
    C64RS_BAD_ARGUMENT,
} c64rs_error_t;

// What the header says about the set.
typedef struct {
    uint8_t present;            // C64RS_BASIC, C64RS_KERNAL and C64RS_CHAR
    uint8_t stubs;              // the parts that are stubs
    uint8_t id[8];              // the ROM ID
    uint32_t crc[C64RS_PARTS];  // BASIC, KERNAL, character ROM
} c64rs_info_t;

typedef struct {
    c64rs_error_t error;
    uint16_t addr;     // where the first failing transfer or comparison was
    uint8_t bad;       // c64rs_load(): the parts that were not loaded, after any error
    uint8_t retries;   // transfers and parts that were tried again (at most 255)
    bool unchanged;    // c64rs_store(): the EEPROM had this set, nothing written
} c64rs_report_t;

// Clears the bus (nine clocks on SCL and a stop, in case U1401 was reset in
// the middle of a transfer), sets GPIO42 and GPIO43 to I2C and starts `i2c`
// (i2c1 on U1401). Call it before anything else.
void c64rs_bus_init(i2c_inst_t *i2c, uint32_t baud);

// Reads and checks the header. `report` may be NULL, here and below.
c64rs_error_t c64rs_info(i2c_inst_t *i2c, c64rs_info_t *info, c64rs_report_t *report);

// Reads the set into `rom` (C64RS_SIZE bytes) and checks the CRC of every
// part. Each part stands on its own: `bad` in the report names those that are
// missing, damaged or could not be read, whatever the error, and the others
// are good. The content of `rom` for a bad part is undefined; the caller puts
// a default there or refuses to start.
c64rs_error_t c64rs_load(i2c_inst_t *i2c, uint8_t *rom, c64rs_info_t *info, c64rs_report_t *report);

// Writes the parts in `present` (at least one) and reads them back. They
// replace the whole old set: a part that is not in `present` is missing
// afterwards. `stubs` has the parts that are stubs, `id` is the ROM ID, which
// the caller has to work out. If the EEPROM already holds the same set,
// undamaged, nothing is written. The caller makes sure that the C64 does not
// run (~RESET low).
c64rs_error_t c64rs_store(i2c_inst_t *i2c, const uint8_t *rom, const uint8_t id[8], uint8_t present, uint8_t stubs,
                          c64rs_report_t *report);

// Erases the header, so that the EEPROM counts as empty.
c64rs_error_t c64rs_erase(i2c_inst_t *i2c, c64rs_report_t *report);

// CRC-32 as in zlib.
uint32_t c64rs_crc32(const uint8_t *data, size_t len);

// A short name of an error, such as "no-answer".
const char *c64rs_error_name(c64rs_error_t error);

#ifdef __cplusplus
}
#endif

#endif
