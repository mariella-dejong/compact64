// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// SD card in SPI mode; see c64sd_card.h.

#include "c64sd_card.h"

#include <string.h>

#define R1_IDLE 0x01
#define R1_ILLEGAL 0x04
#define R1_CRC 0x08
#define TOKEN_START 0xfe
#define TOKEN_MULTI 0xfc
#define TOKEN_STOP 0xfd
#define ACMD 0x80  // flag: send CMD55 first

const char *c64sd_status_name(c64sd_status_t status) {
    switch (status) {
    case C64SD_OK:
        return "ok";
    case C64SD_ERR_NO_CARD:
        return "no-card";
    case C64SD_ERR_UNSUPPORTED:
        return "unsupported";
    case C64SD_ERR_TIMEOUT:
        return "timeout";
    case C64SD_ERR_CMD:
        return "cmd";
    case C64SD_ERR_CRC:
        return "crc";
    case C64SD_ERR_DATA:
        return "data";
    case C64SD_ERR_RANGE:
        return "range";
    case C64SD_ERR_NOT_READY:
        return "not-ready";
    }
    return "unknown";
}

uint8_t c64sd_crc7(const uint8_t *data, size_t n) {
    uint8_t crc = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t b = data[i];
        for (unsigned j = 0; j < 8; j++) {
            crc = (uint8_t)(crc << 1);
            if ((b ^ crc) & 0x80) {
                crc ^= 0x09;
            }
            b = (uint8_t)(b << 1);
        }
    }
    return crc & 0x7f;
}

// CRC-16-CCITT (polynomial 0x1021, start 0), a byte at a time.
uint16_t c64sd_crc16(const uint8_t *data, size_t n) {
    uint16_t crc = 0;
    for (size_t i = 0; i < n; i++) {
        crc = (uint16_t)((crc >> 8) | (crc << 8));
        crc ^= data[i];
        crc ^= (uint16_t)((crc & 0xff) >> 4);
        crc ^= (uint16_t)(crc << 12);
        crc ^= (uint16_t)((crc & 0xff) << 5);
    }
    return crc;
}

static uint8_t xfer(const c64sd_card_t *c, uint8_t out) {
    return c->bus->xfer(c->bus->ctx, out);
}

static uint32_t now(const c64sd_card_t *c) {
    return c->bus->millis(c->bus->ctx);
}

static void deselect(const c64sd_card_t *c) {
    c->bus->select(c->bus->ctx, false);
    xfer(c, 0xff);  // the card releases MISO on the next clocks
}

// Waits until the card is not busy (it answers 0xFF).
static bool wait_ready(const c64sd_card_t *c, uint32_t timeout_ms) {
    const uint32_t start = now(c);
    do {
        if (xfer(c, 0xff) == 0xff) {
            return true;
        }
    } while (now(c) - start < timeout_ms);
    return false;
}

// Sends a command with CS low and returns R1 (0xFF: no answer). The card
// stays selected; the caller reads the rest and deselects.
static uint8_t command(c64sd_card_t *c, uint8_t cmd, uint32_t arg) {
    if (cmd & ACMD) {
        const uint8_t r = command(c, 55, 0);
        deselect(c);
        if (r > R1_IDLE) {
            return r;
        }
        cmd &= (uint8_t)~ACMD;
    }
    c->bus->select(c->bus->ctx, true);
    if (cmd != 0 && cmd != 12 && !wait_ready(c, C64SD_WRITE_TIMEOUT_MS)) {
        c->last_cmd = cmd;
        c->last_r1 = 0xff;
        return 0xff;
    }
    uint8_t frame[6] = {(uint8_t)(0x40 | cmd), (uint8_t)(arg >> 24), (uint8_t)(arg >> 16), (uint8_t)(arg >> 8),
                        (uint8_t)arg, 0};
    frame[5] = (uint8_t)((c64sd_crc7(frame, 5) << 1) | 1);
    c->bus->write(c->bus->ctx, frame, sizeof(frame));
    if (cmd == 12) {
        xfer(c, 0xff);  // stuff byte
    }
    uint8_t r = 0xff;
    for (unsigned i = 0; i < 10 && (r & 0x80); i++) {
        r = xfer(c, 0xff);
    }
    c->last_cmd = cmd;
    c->last_r1 = r;
    return r;
}

// Reads a data block of n bytes after a read command: start token, data, CRC16.
static c64sd_status_t read_block(c64sd_card_t *c, uint8_t *buf, size_t n) {
    const uint32_t start = now(c);
    uint8_t token;
    for (;;) {
        token = xfer(c, 0xff);
        if (token != 0xff) {
            break;
        }
        if (now(c) - start >= C64SD_READ_TIMEOUT_MS) {
            return C64SD_ERR_TIMEOUT;
        }
    }
    if (token != TOKEN_START) {
        return (token & 0xf0) == 0 ? C64SD_ERR_DATA : C64SD_ERR_TIMEOUT;
    }
    c->bus->read(c->bus->ctx, buf, n);
    uint8_t crc[2];
    c->bus->read(c->bus->ctx, crc, 2);
    if (c64sd_crc16(buf, n) != (uint16_t)((crc[0] << 8) | crc[1])) {
        c->crc_errors++;
        return C64SD_ERR_CRC;
    }
    return C64SD_OK;
}

// A command whose answer is a data block (CMD9, CMD10, CMD17).
static c64sd_status_t read_cmd(c64sd_card_t *c, uint8_t cmd, uint32_t arg, uint8_t *buf, size_t n) {
    const uint8_t r = command(c, cmd, arg);
    c64sd_status_t s = r == 0 ? read_block(c, buf, n) : r == 0xff ? C64SD_ERR_TIMEOUT : C64SD_ERR_CMD;
    deselect(c);
    return s;
}

static uint32_t csd_blocks(const uint8_t *csd) {
    if ((csd[0] >> 6) == 1) {
        const uint32_t c_size = ((uint32_t)(csd[7] & 0x3f) << 16) | ((uint32_t)csd[8] << 8) | csd[9];
        return (c_size + 1) * 1024u;
    }
    const unsigned read_bl_len = csd[5] & 0x0f;
    const uint32_t c_size = ((uint32_t)(csd[6] & 0x03) << 10) | ((uint32_t)csd[7] << 2) | (csd[8] >> 6);
    const unsigned mult = ((csd[9] & 0x03) << 1) | (csd[10] >> 7);
    const int shift = (int)(mult + 2 + read_bl_len) - 9;
    return shift >= 0 ? (c_size + 1) << shift : (c_size + 1) >> -shift;
}

c64sd_status_t c64sd_init(c64sd_card_t *card, const c64sd_bus_t *bus, uint32_t fast_hz) {
    memset(card, 0, sizeof(*card));
    card->bus = bus;
    bus->clock(bus->ctx, C64SD_INIT_HZ);
    bus->select(bus->ctx, false);
    for (unsigned i = 0; i < 10; i++) {
        xfer(card, 0xff);  // 80 clocks with CS and MOSI high
    }

    uint8_t r = 0xff;
    for (unsigned i = 0; i < 10 && r != R1_IDLE; i++) {
        r = command(card, 0, 0);
        deselect(card);
    }
    if (r != R1_IDLE) {
        return C64SD_ERR_NO_CARD;
    }

    bool v2 = false;
    r = command(card, 8, 0x1aa);
    if (r == R1_IDLE) {
        uint8_t r7[4];
        bus->read(bus->ctx, r7, 4);
        deselect(card);
        if ((r7[2] & 0x0f) != 0x01 || r7[3] != 0xaa) {
            return C64SD_ERR_UNSUPPORTED;  // no 2.7 to 3.6 V, or a garbled answer
        }
        v2 = true;
    } else {
        deselect(card);
        if (!(r & R1_ILLEGAL)) {
            return C64SD_ERR_CMD;
        }
    }

    // CRC checks on, so that a corrupted command or written block is refused.
    r = command(card, 59, 1);
    deselect(card);
    if (r > R1_IDLE) {
        return C64SD_ERR_CMD;
    }

    const uint32_t start = now(card);
    for (;;) {
        r = command(card, ACMD | 41, v2 ? 0x40000000u : 0);
        deselect(card);
        if (r == 0) {
            break;
        }
        if (r != R1_IDLE) {
            return (r & R1_ILLEGAL) ? C64SD_ERR_UNSUPPORTED : C64SD_ERR_CMD;  // MMC: no ACMD41
        }
        if (now(card) - start >= C64SD_INIT_TIMEOUT_MS) {
            return C64SD_ERR_TIMEOUT;
        }
    }

    card->type = C64SD_SDSC_V1;
    if (v2) {
        r = command(card, 58, 0);
        uint8_t ocr[4] = {0};
        if (r == 0) {
            bus->read(bus->ctx, ocr, 4);
        }
        deselect(card);
        if (r != 0) {
            return C64SD_ERR_CMD;
        }
        card->type = (ocr[0] & 0x40) ? C64SD_SDHC : C64SD_SDSC_V2;
    }
    if (card->type != C64SD_SDHC) {
        r = command(card, 16, 512);
        deselect(card);
        if (r != 0) {
            return C64SD_ERR_CMD;
        }
    }

    c64sd_status_t s = read_cmd(card, 9, 0, card->csd, 16);
    if (s == C64SD_OK) {
        s = read_cmd(card, 10, 0, card->cid, 16);
    }
    if (s != C64SD_OK) {
        card->type = C64SD_NONE;
        return s;
    }
    card->blocks = csd_blocks(card->csd);
    card->clock_hz = bus->clock(bus->ctx, fast_hz);
    return C64SD_OK;
}

void c64sd_eject(c64sd_card_t *card) {
    card->type = C64SD_NONE;
    card->blocks = 0;
}

static uint32_t address(const c64sd_card_t *c, uint32_t lba) {
    return c->type == C64SD_SDHC ? lba : lba * 512u;
}

static c64sd_status_t check(const c64sd_card_t *c, uint32_t lba, uint32_t count) {
    if (c->type == C64SD_NONE) {
        return C64SD_ERR_NOT_READY;
    }
    if (lba >= c->blocks || count > c->blocks - lba) {
        return C64SD_ERR_RANGE;
    }
    return C64SD_OK;
}

// CMD18 from lba; reads until count blocks are done or one fails. *done
// gets the number of good blocks.
static c64sd_status_t read_multi(c64sd_card_t *c, uint32_t lba, uint8_t *buf, uint32_t count, uint32_t *done) {
    *done = 0;
    const uint8_t r = command(c, 18, address(c, lba));
    if (r != 0) {
        deselect(c);
        return r == 0xff ? C64SD_ERR_TIMEOUT : C64SD_ERR_CMD;
    }
    c64sd_status_t s = C64SD_OK;
    while (*done < count) {
        s = read_block(c, buf + 512u * *done, 512);
        if (s != C64SD_OK) {
            break;
        }
        (*done)++;
    }
    // The R1 of CMD12 is not checked: a card that has read ahead past the
    // last block raises OUT_OF_RANGE here although every block asked for
    // arrived with a good CRC (SD Physical Layer Simplified Specification
    // 4.3.3), and a card may clock out a byte or two of the next block after
    // the stop command, which the R1 loop can take for its answer. The CRC of
    // each block already tells whether the data is good, so only the busy
    // time after the stop counts.
    (void)command(c, 12, 0);
    const bool ready = wait_ready(c, C64SD_WRITE_TIMEOUT_MS);
    deselect(c);
    if (s == C64SD_OK && !ready) {
        s = C64SD_ERR_TIMEOUT;
    }
    return s;
}

c64sd_status_t c64sd_read(c64sd_card_t *card, uint32_t lba, uint8_t *buf, uint32_t count) {
    c64sd_status_t s = check(card, lba, count);
    while (s == C64SD_OK && count) {
        uint32_t done = 0;
        if (count == 1) {
            s = read_cmd(card, 17, address(card, lba), buf, 512);
            done = s == C64SD_OK;
        } else {
            s = read_multi(card, lba, buf, count, &done);
        }
        lba += done;
        buf += 512u * done;
        count -= done;
        if (s == C64SD_ERR_CRC) {
            // Once more, on its own.
            s = read_cmd(card, 17, address(card, lba), buf, 512);
            if (s == C64SD_OK) {
                lba++;
                buf += 512;
                count--;
            }
        }
    }
    return s;
}

static c64sd_status_t write_one(c64sd_card_t *c, uint32_t lba, const uint8_t *buf) {
    const uint8_t r = command(c, 24, address(c, lba));
    if (r != 0) {
        deselect(c);
        return r == 0xff ? C64SD_ERR_TIMEOUT : (r & R1_CRC) ? C64SD_ERR_CRC : C64SD_ERR_CMD;
    }
    const uint16_t crc = c64sd_crc16(buf, 512);
    const uint8_t tail[2] = {(uint8_t)(crc >> 8), (uint8_t)crc};
    xfer(c, 0xff);
    xfer(c, TOKEN_START);
    c->bus->write(c->bus->ctx, buf, 512);
    c->bus->write(c->bus->ctx, tail, 2);
    const uint8_t resp = xfer(c, 0xff) & 0x1f;
    const bool ready = wait_ready(c, C64SD_WRITE_TIMEOUT_MS);
    deselect(c);
    if (resp == 0x0b) {
        return C64SD_ERR_CRC;
    }
    if (resp != 0x05) {
        return C64SD_ERR_DATA;
    }
    return ready ? C64SD_OK : C64SD_ERR_TIMEOUT;
}

// CMD25 from lba; writes until count blocks are done or one fails. *done
// gets the number of blocks the card accepted.
static c64sd_status_t write_multi(c64sd_card_t *c, uint32_t lba, const uint8_t *buf, uint32_t count,
                                  uint32_t *done) {
    *done = 0;
    const uint8_t r = command(c, 25, address(c, lba));
    if (r != 0) {
        deselect(c);
        return r == 0xff ? C64SD_ERR_TIMEOUT : (r & R1_CRC) ? C64SD_ERR_CRC : C64SD_ERR_CMD;
    }
    xfer(c, 0xff);
    c64sd_status_t s = C64SD_OK;
    while (*done < count) {
        const uint8_t *b = buf + 512u * *done;
        const uint16_t crc = c64sd_crc16(b, 512);
        const uint8_t tail[2] = {(uint8_t)(crc >> 8), (uint8_t)crc};
        xfer(c, TOKEN_MULTI);
        c->bus->write(c->bus->ctx, b, 512);
        c->bus->write(c->bus->ctx, tail, 2);
        const uint8_t resp = xfer(c, 0xff) & 0x1f;
        if (resp != 0x05) {
            s = resp == 0x0b ? C64SD_ERR_CRC : C64SD_ERR_DATA;
            break;
        }
        if (!wait_ready(c, C64SD_WRITE_TIMEOUT_MS)) {
            s = C64SD_ERR_TIMEOUT;
            break;
        }
        (*done)++;
    }
    // The stop token, then the card is busy until it has programmed all.
    xfer(c, TOKEN_STOP);
    xfer(c, 0xff);
    const bool ready = wait_ready(c, C64SD_WRITE_TIMEOUT_MS);
    deselect(c);
    if (s == C64SD_OK && !ready) {
        s = C64SD_ERR_TIMEOUT;
    }
    return s;
}

c64sd_status_t c64sd_write(c64sd_card_t *card, uint32_t lba, const uint8_t *buf, uint32_t count) {
    c64sd_status_t s = check(card, lba, count);
    while (s == C64SD_OK && count) {
        uint32_t done = 0;
        if (count == 1) {
            s = write_one(card, lba, buf);
            done = s == C64SD_OK;
        } else {
            s = write_multi(card, lba, buf, count, &done);
        }
        lba += done;
        buf += 512u * done;
        count -= done;
        if (s == C64SD_ERR_CRC) {
            // Once more, on its own.
            s = write_one(card, lba, buf);
            if (s == C64SD_OK) {
                lba++;
                buf += 512;
                count--;
            }
        }
    }
    return s;
}
