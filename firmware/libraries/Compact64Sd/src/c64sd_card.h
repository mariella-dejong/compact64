// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// SD card in SPI mode (#96), after the SD Association's Physical Layer
// Simplified Specification (version 9.10), chapter 7 (SPI mode):
//
//   - at most 400 kHz until the card is ready, at least 74 clocks with CS
//     high and MOSI high after power-up;
//   - CMD0 (go idle, with CS low: SPI mode), CMD8 (interface condition,
//     2.7 to 3.6 V, check pattern 0xAA; illegal on version 1 cards), CMD59
//     (CRC checks on), ACMD41 (with HCS on version 2 cards) until the card
//     leaves the idle state, at most 1 s; CMD58 (OCR: CCS = block
//     addressing, SDHC and SDXC); CMD16 (512-byte blocks, SDSC only); CMD9
//     (CSD: the size);
//   - then up to 25 MHz (default speed);
//   - reads with CMD17 and CMD18 (CMD12 to stop), writes with CMD24 and
//     CMD25 (start token 0xFC per block, stop token 0xFD), data blocks with
//     a CRC16 that is checked on reads and sent on writes.
//
// MMC cards and cards that need 1.8 V are not supported (C64SD_ERR_UNSUPPORTED).
//
// The driver talks to the card through a c64sd_bus_t, so the host tests can
// put a card model behind it; c64sd_rp2350.h has the supervisor's SPI0.

#ifndef C64SD_CARD_H
#define C64SD_CARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define C64SD_INIT_HZ 400000u
#define C64SD_FAST_HZ 25000000u
#define C64SD_INIT_TIMEOUT_MS 1000u   // ACMD41 until ready
#define C64SD_READ_TIMEOUT_MS 100u    // command to data token (spec: 100 ms)
#define C64SD_WRITE_TIMEOUT_MS 500u   // busy after a block (spec: 250 ms for SDHC; 500 ms margin)

typedef struct {
    void *ctx;
    // Chip select: true = selected (CS low).
    void (*select)(void *ctx, bool on);
    // Sends out and returns the byte that came back.
    uint8_t (*xfer)(void *ctx, uint8_t out);
    // Reads n bytes, sending 0xFF.
    void (*read)(void *ctx, uint8_t *buf, size_t n);
    // Sends n bytes, ignoring what comes back.
    void (*write)(void *ctx, const uint8_t *buf, size_t n);
    // Sets the clock; returns the clock actually used.
    uint32_t (*clock)(void *ctx, uint32_t hz);
    uint32_t (*millis)(void *ctx);
} c64sd_bus_t;

typedef enum {
    C64SD_OK = 0,
    C64SD_ERR_NO_CARD,      // no answer to CMD0: no card, or not powered
    C64SD_ERR_UNSUPPORTED,  // MMC, wrong voltage, or a version 1 card that rejects ACMD41
    C64SD_ERR_TIMEOUT,      // the card stayed busy or sent no data token
    C64SD_ERR_CMD,          // a command was answered with an error (R1)
    C64SD_ERR_CRC,          // a data block failed its CRC16, or the card rejected ours
    C64SD_ERR_DATA,         // an error token instead of data, or a write error
    C64SD_ERR_RANGE,        // a block outside the card
    C64SD_ERR_NOT_READY,    // c64sd_init() has not succeeded
} c64sd_status_t;

const char *c64sd_status_name(c64sd_status_t status);

typedef enum {
    C64SD_NONE = 0,
    C64SD_SDSC_V1,  // version 1, byte addressing
    C64SD_SDSC_V2,  // version 2, byte addressing
    C64SD_SDHC,     // SDHC or SDXC (and SDUC is not in SPI mode), block addressing
} c64sd_type_t;

typedef struct {
    const c64sd_bus_t *bus;
    c64sd_type_t type;
    uint32_t blocks;       // 512-byte blocks, from the CSD
    uint32_t clock_hz;     // clock after initialisation
    uint8_t csd[16], cid[16];
    uint8_t last_r1;       // last command response, for reports
    uint8_t last_cmd;
    uint32_t crc_errors;   // data blocks that failed their CRC, also retried ones
} c64sd_card_t;

// Initialises the card; fast_hz is the clock afterwards (C64SD_FAST_HZ or lower).
c64sd_status_t c64sd_init(c64sd_card_t *card, const c64sd_bus_t *bus, uint32_t fast_hz);

// Reads or writes count 512-byte blocks from block lba on, one block with
// CMD17 or CMD24, more with CMD18 or CMD25. A block that fails its CRC (on a
// read, or the card rejects ours on a write) is read or written again once,
// on its own, and the transfer goes on after it.
c64sd_status_t c64sd_read(c64sd_card_t *card, uint32_t lba, uint8_t *buf, uint32_t count);
c64sd_status_t c64sd_write(c64sd_card_t *card, uint32_t lba, const uint8_t *buf, uint32_t count);

// Forgets the card (after removal): c64sd_read() and c64sd_write() fail until c64sd_init().
void c64sd_eject(c64sd_card_t *card);

// The CRCs of the SD protocol (exported for the host tests' card model).
uint8_t c64sd_crc7(const uint8_t *data, size_t n);
uint16_t c64sd_crc16(const uint8_t *data, size_t n);

#ifdef __cplusplus
}
#endif

#endif
