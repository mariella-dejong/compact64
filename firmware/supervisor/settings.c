// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's settings in flash, see settings.h.

#include "settings.h"

#include <string.h>

// Record, at the start of a slot, little-endian:
//   0  magic "C64S"
//   4  sequence number (never 0 or 0xFFFFFFFF), +1 per write
//   8  payload length
//   10 format version (1)
//   12 payload
//   12 + length: CRC-32 of bytes 0 to 12 + length - 1
#define REC_MAGIC 0x53343643u
#define REC_HEADER 12u
#define REC_VERSION 1u

// The payload is the struct itself: bytes only, so no padding and no byte
// order to care about.
_Static_assert(sizeof(sv_settings_t) == 7, "sv_settings_t: bytes only, new fields at the end");

void sv_settings_default(sv_settings_t *s) {
    s->standard = 0;
    s->drive_device = 8;
    s->bringup_skip = 0;
    s->bringup_run = 7;
    s->bringup_hold = 0;
    s->bringup_stubs = 0;
    s->drive_mode = 0;
}

uint32_t sv_crc32(const void *data, size_t len) {
    const uint8_t *p = data;
    uint32_t crc = 0xFFFFFFFFu;
    while (len--) {
        crc ^= *p++;
        for (unsigned k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

// Sequence numbers wrap: a is newer than b.
static bool newer(uint32_t a, uint32_t b) {
    return (int32_t)(a - b) > 0;
}

// The record in `slot`: its sequence number and payload, or false.
static bool read_record(const sv_flash_t *f, unsigned slot, uint32_t *seq, sv_settings_t *s) {
    uint8_t rec[SV_FLASH_PAGE];
    if (f->read(f->ctx, slot, 0, rec, sizeof(rec)) < 0) {
        return false;
    }
    const uint32_t len = (uint32_t)rec[8] | (uint32_t)rec[9] << 8;
    if (get32(rec) != REC_MAGIC || len > SV_FLASH_PAGE - REC_HEADER - 4) {
        return false;
    }
    const uint32_t n = get32(&rec[4]);
    if (n == 0 || n == 0xFFFFFFFFu || sv_crc32(rec, REC_HEADER + len) != get32(&rec[REC_HEADER + len])) {
        return false;
    }
    // Known fields from the record, the rest from the defaults.
    sv_settings_default(s);
    memcpy(s, &rec[REC_HEADER], len < sizeof(*s) ? len : sizeof(*s));
    *seq = n;
    return true;
}

int sv_store_load(sv_store_t *st, const sv_flash_t *flash) {
    memset(st, 0, sizeof(*st));
    st->flash = flash;
    st->slot = -1;
    sv_settings_default(&st->cur);
    for (unsigned slot = 0; slot < SV_FLASH_SLOTS; slot++) {
        uint32_t seq;
        sv_settings_t s;
        if (read_record(flash, slot, &seq, &s) && (st->slot < 0 || newer(seq, st->seq))) {
            st->cur = s;
            st->seq = seq;
            st->slot = (int)slot;
        }
    }
    return st->slot;
}

int sv_store_save(sv_store_t *st, const sv_settings_t *s) {
    if (st->slot >= 0 && !memcmp(s, &st->cur, sizeof(*s))) {
        return 0;  // unchanged: no write, no wear
    }
    const sv_flash_t *f = st->flash;
    const unsigned slot = st->slot == 0 ? 1u : 0u;  // never the copy in use
    uint32_t seq = st->seq + 1;
    if (seq == 0 || seq == 0xFFFFFFFFu) {
        seq = 1;
    }
    uint8_t rec[SV_FLASH_PAGE];
    memset(rec, 0xFF, sizeof(rec));
    put32(rec, REC_MAGIC);
    put32(&rec[4], seq);
    rec[8] = (uint8_t)sizeof(*s);
    rec[9] = 0;
    rec[10] = REC_VERSION;
    rec[11] = 0;
    memcpy(&rec[REC_HEADER], s, sizeof(*s));
    put32(&rec[REC_HEADER + sizeof(*s)], sv_crc32(rec, REC_HEADER + sizeof(*s)));
    // Erase, then one page: until the CRC is in, the slot holds no good
    // record, and the copy in use is untouched.
    if (f->erase(f->ctx, slot) < 0 || f->program(f->ctx, slot, 0, rec, sizeof(rec)) < 0) {
        return -1;
    }
    uint32_t got;
    sv_settings_t check;
    if (!read_record(f, slot, &got, &check) || got != seq || memcmp(&check, s, sizeof(*s))) {
        return -2;
    }
    st->cur = *s;
    st->seq = seq;
    st->slot = (int)slot;
    st->writes++;
    return 0;
}
