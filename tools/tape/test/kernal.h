// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The C64 KERNAL's tape format, for the host tests of the virtual Datasette
// (#101): an encoder that writes a block as .tap pulses, and a model of the
// loader that reads blocks back from the falling edges that the C64 sees,
// measured in its own PHI2 cycles.
//
// The format (as documented for the KERNAL and in VICE's TAP notes):
//   - pulses: short (TAP byte 0x30, 384 cycles), medium (0x42, 528) and
//     long (0x56, 688);
//   - a leader of short pulses;
//   - each byte: a marker (long, medium), then bits 0 to 7, each as
//     (short, medium) for 0 and (medium, short) for 1, then a check bit
//     (1 XOR all eight bits), coded the same way;
//   - a block: nine countdown bytes ($89 to $81 for the first copy, $09 to
//     $01 for the repeat), the data, a checksum byte (XOR of the data), and
//     the end-of-data marker (long, short);
//   - each block is written twice, the repeat after a short gap.
// The KERNAL adapts its thresholds to the tape speed; the model uses fixed
// thresholds halfway between the pulse lengths, which a pulse that is
// several percent off still meets.

#ifndef KERNAL_H
#define KERNAL_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define K_SHORT 0x30u
#define K_MEDIUM 0x42u
#define K_LONG 0x56u

typedef struct {
    uint8_t *buf;
    uint32_t len, cap;
} kenc_t;

static void kenc_pulse(kenc_t *k, uint8_t p) {
    if (k->len < k->cap) {
        k->buf[k->len++] = p;
    }
}

static void kenc_byte(kenc_t *k, uint8_t b) {
    kenc_pulse(k, K_LONG);
    kenc_pulse(k, K_MEDIUM);
    unsigned check = 1;
    for (unsigned i = 0; i < 9; i++) {
        const unsigned bit = i < 8 ? (b >> i) & 1u : check;
        check ^= i < 8 ? bit : 0;
        kenc_pulse(k, bit ? K_MEDIUM : K_SHORT);
        kenc_pulse(k, bit ? K_SHORT : K_MEDIUM);
    }
}

// A block and its repeat, after a leader of `leader` short pulses.
static void kenc_block(kenc_t *k, const uint8_t *data, unsigned n, unsigned leader) {
    for (unsigned i = 0; i < leader; i++) {
        kenc_pulse(k, K_SHORT);
    }
    for (unsigned copy = 0; copy < 2; copy++) {
        for (unsigned c = 9; c >= 1; c--) {
            kenc_byte(k, (uint8_t)((copy ? 0x00 : 0x80) | c));
        }
        uint8_t sum = 0;
        for (unsigned i = 0; i < n; i++) {
            kenc_byte(k, data[i]);
            sum ^= data[i];
        }
        kenc_byte(k, sum);
        kenc_pulse(k, K_LONG);
        kenc_pulse(k, K_SHORT);
        for (unsigned i = 0; i < 79; i++) {
            kenc_pulse(k, K_SHORT);  // the gap before the repeat, and after it
        }
    }
}

// A tape header block: type 1 (relocatable program), start and end
// address, the name (PETSCII, padded with spaces), and spaces to 192 bytes.
static void kenc_header(uint8_t hdr[192], const char *name, uint16_t start, uint16_t end) {
    memset(hdr, 0x20, 192);
    hdr[0] = 1;
    hdr[1] = (uint8_t)start;
    hdr[2] = (uint8_t)(start >> 8);
    hdr[3] = (uint8_t)end;
    hdr[4] = (uint8_t)(end >> 8);
    for (unsigned i = 0; name[i] && i < 16; i++) {
        hdr[5 + i] = (uint8_t)name[i];
    }
}

// ---- The loader model -------------------------------------------------------------

typedef enum { KP_SHORT, KP_MEDIUM, KP_LONG, KP_BAD } kpulse_t;

static kpulse_t kdec_class(double cycles) {
    if (cycles < 200) {
        return KP_BAD;
    }
    if (cycles < (K_SHORT + K_MEDIUM) * 4.0) {
        return KP_SHORT;
    }
    if (cycles < (K_MEDIUM + K_LONG) * 4.0) {
        return KP_MEDIUM;
    }
    if (cycles < 1000) {
        return KP_LONG;
    }
    return KP_BAD;
}

typedef struct {
    uint8_t data[2][400];  // the bytes after the countdown, with the checksum
    unsigned len[2];
    uint8_t countdown[2][9];
    unsigned copies;
    unsigned parity_errors, bad_pulses;
    unsigned leader;       // short pulses before the first byte
} kdec_t;

// Reads blocks from edge intervals (in the C64's PHI2 cycles). Returns the
// number of copies read in full (up to 2).
static unsigned kdec_run(kdec_t *k, const double *iv, size_t n) {
    memset(k, 0, sizeof(*k));
    size_t i = 0;
    unsigned shorts = 0;
    while (i + 1 < n && k->copies < 2) {
        const kpulse_t a = kdec_class(iv[i]);
        if (a == KP_SHORT) {
            shorts++;
            i++;
            continue;
        }
        if (a != KP_LONG || kdec_class(iv[i + 1]) != KP_MEDIUM || shorts < 16) {
            if (a == KP_BAD) {
                k->bad_pulses++;
            }
            shorts = 0;
            i++;
            continue;
        }
        if (!k->copies) {
            k->leader = shorts;
        }
        // A copy: bytes until the end-of-data marker.
        const unsigned c = k->copies;
        unsigned nbytes = 0;
        bool ok = true;
        while (i + 1 < n) {
            const kpulse_t m0 = kdec_class(iv[i]), m1 = kdec_class(iv[i + 1]);
            i += 2;
            if (m0 == KP_LONG && m1 == KP_SHORT) {
                break;  // end of data
            }
            if (m0 != KP_LONG || m1 != KP_MEDIUM || i + 18 > n) {
                ok = false;
                break;
            }
            unsigned b = 0, check = 1, bits[9];
            for (unsigned j = 0; j < 9; j++) {
                const kpulse_t p0 = kdec_class(iv[i]), p1 = kdec_class(iv[i + 1]);
                i += 2;
                if (p0 == KP_SHORT && p1 == KP_MEDIUM) {
                    bits[j] = 0;
                } else if (p0 == KP_MEDIUM && p1 == KP_SHORT) {
                    bits[j] = 1;
                } else {
                    ok = false;
                    break;
                }
            }
            if (!ok) {
                break;
            }
            for (unsigned j = 0; j < 8; j++) {
                b |= bits[j] << j;
                check ^= bits[j];
            }
            if (check != bits[8]) {
                k->parity_errors++;
            }
            if (nbytes < 9) {
                k->countdown[c][nbytes] = (uint8_t)b;
            } else if (nbytes - 9 < sizeof(k->data[0])) {
                k->data[c][nbytes - 9] = (uint8_t)b;
            }
            nbytes++;
        }
        if (ok && nbytes > 9) {
            k->len[c] = nbytes - 9;
            k->copies++;
        }
        shorts = 0;
    }
    return k->copies;
}

#endif
