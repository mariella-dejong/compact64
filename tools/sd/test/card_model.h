// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// A model of an SD card in SPI mode, byte by byte, behind a c64sd_bus_t,
// for the host tests of c64sd_card.c. It follows the SPI mode chapter of
// the SD Physical Layer Simplified Specification as far as the driver uses
// it: CMD0, CMD8, CMD9, CMD10, CMD12, CMD16, CMD17, CMD18, CMD24, CMD55,
// ACMD41, CMD58, CMD59, with CRC7 and CRC16 checks once CMD59 turns them on.
// It also checks the driver: no command above 400 kHz before the card is
// ready, and the 74 clocks with CS high before the first command.
//
// Faults: no card, an MMC card, a card that never gets ready, corrupted
// read blocks, an error token, a card that stays busy.

#ifndef CARD_MODEL_H
#define CARD_MODEL_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "c64sd_card.h"

typedef enum { MODEL_SDHC, MODEL_SDSC_V2, MODEL_SDSC_V1, MODEL_MMC, MODEL_NONE } model_kind_t;

typedef struct {
    model_kind_t kind;
    uint8_t *mem;
    uint32_t blocks;
    // State
    bool selected, ready, app, crc_on, power_clocks_done;
    unsigned clocks_cs_high;
    unsigned acmd41_calls, ready_after;
    uint8_t frame[6];
    unsigned frame_len;
    uint8_t out[1100];  // bytes to send
    unsigned out_head, out_len;
    // Multi-block read
    bool multi;
    uint32_t multi_lba;
    // Write: waiting for the token, then collecting the block
    int write_state;  // 0 none, 1 waiting for the token, 2 collecting
    bool wmulti;      // a CMD25: blocks until the stop token
    uint32_t write_lba;
    uint8_t wbuf[514];
    unsigned wlen;
    // Faults
    unsigned corrupt_reads;  // corrupt the CRC of this many next blocks
    bool error_token;        // answer reads with an error token
    bool never_ready;
    bool stuck_busy;         // always answer 0x00 after a write
    bool read_ahead;         // after a CMD18 past the end: data bytes, then OUT_OF_RANGE on CMD12
    unsigned corrupt_writes; // reject this many next written blocks as if their CRC were wrong
    bool write_error;        // answer every written block with a write error (0x0D)
    bool forgets;            // take written blocks without an error, and do not keep them
    bool read_only;          // PERM_WRITE_PROTECT in the CSD
    unsigned dies_at;        // no answer any more once so many blocks are written (0: never)
    // Statistics
    unsigned cmd24, cmd25, blocks_written, cmd17, cmd18;
    // Bus
    uint32_t hz;
    uint64_t ns;             // simulated time, from the clocks
    unsigned violations;
    char first_violation[160];
    unsigned commands;
} card_model_t;

static void model_violation(card_model_t *m, const char *what) {
    if (!m->violations++) {
        strncpy(m->first_violation, what, sizeof(m->first_violation) - 1);
    }
}

static void model_put(card_model_t *m, uint8_t b) {
    if (m->out_len < sizeof(m->out)) {
        m->out[m->out_len++] = b;
    }
}

static void model_put_block(card_model_t *m, const uint8_t *data, unsigned n) {
    model_put(m, 0xff);  // access time
    if (m->error_token) {
        model_put(m, 0x08);  // out of range error token
        return;
    }
    model_put(m, 0xfe);
    for (unsigned i = 0; i < n; i++) {
        model_put(m, data[i]);
    }
    uint16_t crc = c64sd_crc16(data, n);
    if (m->corrupt_reads) {
        m->corrupt_reads--;
        crc ^= 0x1234;
    }
    model_put(m, (uint8_t)(crc >> 8));
    model_put(m, (uint8_t)crc);
}

static bool model_addr(card_model_t *m, uint32_t arg, uint32_t *lba) {
    if (m->kind == MODEL_SDHC) {
        *lba = arg;
    } else {
        if (arg % 512) {
            return false;
        }
        *lba = arg / 512;
    }
    return *lba < m->blocks;
}

static void model_csd(const card_model_t *m, uint8_t *csd) {
    memset(csd, 0, 16);
    if (m->kind == MODEL_SDHC) {
        const uint32_t c_size = m->blocks / 1024 - 1;
        csd[0] = 0x40;
        csd[5] = 0x09;
        csd[7] = (uint8_t)((c_size >> 16) & 0x3f);
        csd[8] = (uint8_t)(c_size >> 8);
        csd[9] = (uint8_t)c_size;
    } else {
        // READ_BL_LEN 9 (512), C_SIZE_MULT 7 (x512): blocks = (C_SIZE + 1) * 512.
        const uint32_t c_size = m->blocks / 512 - 1;
        csd[5] = 0x09;
        csd[6] = (uint8_t)((c_size >> 10) & 0x03);
        csd[7] = (uint8_t)(c_size >> 2);
        csd[8] = (uint8_t)((c_size & 0x03) << 6);
        csd[9] = 0x03;   // C_SIZE_MULT bits 2..1
        csd[10] = 0x80;  // C_SIZE_MULT bit 0
    }
    csd[14] = m->read_only ? 0x20 : 0;
    csd[15] = (uint8_t)((c64sd_crc7(csd, 15) << 1) | 1);
}

static void model_command(card_model_t *m) {
    const uint8_t cmd = m->frame[0] & 0x3f;
    const uint32_t arg = ((uint32_t)m->frame[1] << 24) | ((uint32_t)m->frame[2] << 16) |
                         ((uint32_t)m->frame[3] << 8) | m->frame[4];
    const bool app = m->app;
    m->app = false;
    m->commands++;
    if (!m->power_clocks_done) {
        model_violation(m, "command before 74 clocks with CS high");
    }
    if (!m->ready && m->hz > 400000) {
        model_violation(m, "command above 400 kHz before the card is ready");
    }
    const uint8_t idle = m->ready ? 0 : 1;
    if ((cmd == 0 || m->crc_on || cmd == 8) &&
        ((uint8_t)((c64sd_crc7(m->frame, 5) << 1) | 1)) != m->frame[5]) {
        model_put(m, 0xff);
        model_put(m, (uint8_t)(idle | 0x08));  // command CRC error
        return;
    }
    model_put(m, 0xff);  // NCR
    uint8_t buf[16];
    uint32_t lba;
    switch (cmd) {
    case 0:
        m->ready = false;
        m->crc_on = false;
        m->multi = false;
        m->acmd41_calls = 0;
        model_put(m, 0x01);
        break;
    case 8:
        if (m->kind == MODEL_SDSC_V1 || m->kind == MODEL_MMC) {
            model_put(m, 0x05);
        } else {
            model_put(m, idle);
            model_put(m, 0);
            model_put(m, 0);
            model_put(m, (uint8_t)((arg >> 8) & 0x0f));
            model_put(m, (uint8_t)arg);
        }
        break;
    case 59:
        m->crc_on = arg & 1;
        model_put(m, idle);
        break;
    case 55:
        if (m->kind == MODEL_MMC) {
            model_put(m, (uint8_t)(idle | 0x04));
        } else {
            m->app = true;
            model_put(m, idle);
        }
        break;
    case 41:
        if (!app) {
            model_put(m, (uint8_t)(idle | 0x04));
            break;
        }
        if (++m->acmd41_calls >= m->ready_after && !m->never_ready &&
            (m->kind != MODEL_SDHC || (arg & 0x40000000u))) {
            m->ready = true;
        }
        model_put(m, m->ready ? 0 : 1);
        break;
    case 58:
        model_put(m, idle);
        model_put(m, (uint8_t)(0x80 | (m->kind == MODEL_SDHC ? 0x40 : 0)));
        model_put(m, 0xff);
        model_put(m, 0x80);
        model_put(m, 0x00);
        break;
    case 16:
        model_put(m, arg == 512 ? idle : (uint8_t)(idle | 0x40));
        break;
    case 9:
    case 10:
        model_put(m, idle);
        if (cmd == 9) {
            model_csd(m, buf);
        } else {
            memcpy(buf, "\x03" "CM" "MODEL" "\x10\x12\x34\x56\x78\x01\x6a", 15);
            buf[15] = (uint8_t)((c64sd_crc7(buf, 15) << 1) | 1);
        }
        model_put_block(m, buf, 16);
        break;
    case 17:
    case 18:
        if (!model_addr(m, arg, &lba)) {
            model_put(m, (uint8_t)(idle | 0x40));  // parameter error
            break;
        }
        model_put(m, idle);
        if (cmd == 17) {
            m->cmd17++;
            model_put_block(m, m->mem + 512u * lba, 512);
        } else {
            m->cmd18++;
            m->multi = true;
            m->multi_lba = lba;
        }
        break;
    case 12:
        m->multi = false;
        m->out_len = m->out_head = 0;
        model_put(m, 0xff);  // stuff byte
        if (m->read_ahead && m->multi_lba >= m->blocks) {
            // A card that read ahead past the last block: two more bytes
            // of data, then R1 with the parameter error bit (OUT_OF_RANGE).
            model_put(m, 0x12);
            model_put(m, 0x34);
            model_put(m, (uint8_t)(idle | 0x40));
        } else {
            model_put(m, 0xff);
            model_put(m, idle);
        }
        model_put(m, 0x00);  // busy
        break;
    case 24:
    case 25:
        if (!model_addr(m, arg, &lba)) {
            model_put(m, (uint8_t)(idle | 0x40));
            break;
        }
        model_put(m, idle);
        m->write_state = 1;
        m->write_lba = lba;
        m->wmulti = cmd == 25;
        if (cmd == 24) {
            m->cmd24++;
        } else {
            m->cmd25++;
        }
        break;
    default:
        model_put(m, (uint8_t)(idle | 0x04));  // illegal command
        break;
    }
}

static void model_write_byte(card_model_t *m, uint8_t in) {
    if (m->write_state == 1) {
        if (!m->wmulti && in == 0xfe) {
            m->write_state = 2;
            m->wlen = 0;
        } else if (m->wmulti && in == 0xfc) {
            m->write_state = 2;
            m->wlen = 0;
        } else if (m->wmulti && in == 0xfd) {
            // Stop token: one byte, then busy while it finishes.
            m->wmulti = false;
            m->write_state = 0;
            model_put(m, 0xff);
            for (unsigned i = 0; i < 3; i++) {
                model_put(m, 0x00);
            }
        } else if (in == 0xfe || in == 0xfc || in == 0xfd) {
            model_violation(m, "wrong data token for the write command");
        }
        return;
    }
    m->wbuf[m->wlen++] = in;
    if (m->wlen < 514) {
        return;
    }
    // A CMD25 waits for the next token; a CMD24 is done.
    m->write_state = m->wmulti ? 1 : 0;
    const uint16_t crc = (uint16_t)((m->wbuf[512] << 8) | m->wbuf[513]);
    if (m->crc_on && crc != c64sd_crc16(m->wbuf, 512)) {
        model_violation(m, "a written block with a wrong CRC");
        model_put(m, 0x0b);
        return;
    }
    if (m->corrupt_writes) {
        m->corrupt_writes--;
        model_put(m, 0x0b);
        return;
    }
    if (m->write_error || m->write_lba >= m->blocks) {
        model_put(m, 0x0d);
        return;
    }
    if (!m->forgets) {
        memcpy(m->mem + 512u * m->write_lba, m->wbuf, 512);
    }
    m->write_lba++;
    if (++m->blocks_written == m->dies_at) {
        m->kind = MODEL_NONE;
    }
    model_put(m, 0x05);
    for (unsigned i = 0; i < 4; i++) {
        model_put(m, 0x00);  // busy while it programs
    }
}

static uint8_t model_xfer_byte(card_model_t *m, uint8_t in) {
    m->ns += 8000000000ull / m->hz;
    if (m->kind == MODEL_NONE) {
        return 0xff;
    }
    if (!m->selected) {
        m->clocks_cs_high += 8;
        if (m->clocks_cs_high >= 74) {
            m->power_clocks_done = true;
        }
        return 0xff;
    }
    // Output first: what the card sends during this byte was decided before.
    uint8_t out = 0xff;
    if (m->out_head < m->out_len) {
        out = m->out[m->out_head++];
        if (m->out_head == m->out_len) {
            m->out_head = m->out_len = 0;
        }
    } else if (m->multi) {
        // The next block of a CMD18.
        if (m->multi_lba < m->blocks) {
            model_put_block(m, m->mem + 512u * m->multi_lba, 512);
            m->multi_lba++;
        }
    } else if (m->stuck_busy && m->commands > 0 && m->ready) {
        out = 0x00;
    }
    // Input.
    if (m->write_state) {
        model_write_byte(m, in);
    } else if (m->frame_len || (in & 0xc0) == 0x40) {
        m->frame[m->frame_len++] = in;
        if (m->frame_len == 6) {
            m->frame_len = 0;
            if ((m->frame[0] & 0x3f) == 12) {
                m->multi = false;
                m->out_head = m->out_len = 0;
            }
            model_command(m);
        }
    }
    return out;
}

// ---- The bus ------------------------------------------------------------------

static void mb_select(void *ctx, bool on) {
    card_model_t *m = ctx;
    if (!on) {
        m->out_head = m->out_len = 0;
        m->frame_len = 0;
        m->multi = false;
        m->write_state = 0;
        m->wmulti = false;
    }
    m->selected = on;
}

static uint8_t mb_xfer(void *ctx, uint8_t out) {
    return model_xfer_byte(ctx, out);
}

static void mb_read(void *ctx, uint8_t *buf, size_t n) {
    for (size_t i = 0; i < n; i++) {
        buf[i] = model_xfer_byte(ctx, 0xff);
    }
}

static void mb_write(void *ctx, const uint8_t *buf, size_t n) {
    for (size_t i = 0; i < n; i++) {
        (void)model_xfer_byte(ctx, buf[i]);
    }
}

// As the RP2350 rounds: 150 MHz / even divider, at most what is asked.
static uint32_t mb_clock(void *ctx, uint32_t hz) {
    card_model_t *m = ctx;
    uint32_t best = 0;
    for (uint32_t pre = 2; pre <= 254; pre += 2) {
        for (uint32_t post = 1; post <= 256; post++) {
            const uint32_t f = 150000000u / (pre * post);
            if (f <= hz && f > best) {
                best = f;
            }
        }
    }
    m->hz = best;
    return best;
}

static uint32_t mb_millis(void *ctx) {
    card_model_t *m = ctx;
    m->ns += 1000;  // each look at the clock costs a microsecond
    return (uint32_t)(m->ns / 1000000u);
}

static void model_init(card_model_t *m, c64sd_bus_t *bus, model_kind_t kind, uint32_t blocks) {
    memset(m, 0, sizeof(*m));
    m->kind = kind;
    m->blocks = blocks;
    m->mem = calloc(blocks, 512);
    m->ready_after = 3;
    m->hz = 400000;
    bus->ctx = m;
    bus->select = mb_select;
    bus->xfer = mb_xfer;
    bus->read = mb_read;
    bus->write = mb_write;
    bus->clock = mb_clock;
    bus->millis = mb_millis;
}

#endif
