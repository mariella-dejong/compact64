// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// .prg, .d64, .t64 and .tap parsers; see c64img.h.

#include "c64img.h"

#include <string.h>

static uint16_t le16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

const char *c64img_status_name(c64img_status_t status) {
    switch (status) {
    case C64IMG_OK:
        return "ok";
    case C64IMG_ERR_IO:
        return "io";
    case C64IMG_ERR_SIZE:
        return "size";
    case C64IMG_ERR_MAGIC:
        return "magic";
    case C64IMG_ERR_RANGE:
        return "range";
    case C64IMG_ERR_LOOP:
        return "loop";
    case C64IMG_ERR_TOO_LONG:
        return "too-long";
    case C64IMG_ERR_NOT_FOUND:
        return "not-found";
    case C64IMG_ERR_ARGS:
        return "args";
    }
    return "unknown";
}

// Reads exactly len bytes at offset.
static c64img_status_t get(const c64img_reader_t *r, uint32_t offset, void *buf, uint32_t len) {
    if (offset > r->size || len > r->size - offset) {
        return C64IMG_ERR_RANGE;
    }
    const int32_t n = r->read(r->ctx, offset, buf, len);
    return n == (int32_t)len ? C64IMG_OK : C64IMG_ERR_IO;
}

typedef struct {
    const uint8_t *data;
} mem_ctx_t;

static int32_t mem_read(void *ctx, uint32_t offset, void *buf, uint32_t len) {
    memcpy(buf, (const uint8_t *)ctx + offset, len);
    return (int32_t)len;
}

void c64img_reader_mem(c64img_reader_t *reader, const void *data, uint32_t size) {
    reader->read = mem_read;
    reader->ctx = (void *)(uintptr_t)data;
    reader->size = size;
}

const char *c64img_cbm_type_name(unsigned type) {
    static const char *const names[] = {"DEL", "SEQ", "PRG", "USR", "REL"};
    return type < 5 ? names[type] : "???";
}

static uint8_t padded_len(const uint8_t *name, unsigned max, uint8_t pad) {
    unsigned n = max;
    while (n && name[n - 1] == pad) {
        n--;
    }
    return (uint8_t)n;
}

void c64img_name_ascii(const c64img_file_t *file, char *out) {
    unsigned i = 0;
    for (; i < file->name_len && i < 16; i++) {
        uint8_t c = file->name[i];
        if (c >= 0xc1 && c <= 0xda) {
            c = (uint8_t)(c - 0x80);  // shifted letters
        }
        out[i] = (c >= 0x20 && c <= 0x5d) ? (char)c : '?';
    }
    out[i] = '\0';
}

// ---- .prg -------------------------------------------------------------------

c64img_status_t c64img_prg_parse(const c64img_reader_t *reader, c64img_prg_t *prg) {
    uint8_t head[2];
    if (reader->size < 3) {
        return C64IMG_ERR_SIZE;
    }
    const c64img_status_t s = get(reader, 0, head, 2);
    if (s != C64IMG_OK) {
        return s;
    }
    prg->size = reader->size;
    prg->load = le16(head);
    prg->end = (uint32_t)prg->load + reader->size - 2;
    return prg->end > 0x10000u ? C64IMG_ERR_TOO_LONG : C64IMG_OK;
}

// ---- .d64 -------------------------------------------------------------------

unsigned c64img_d64_sectors(unsigned track) {
    if (track < 1 || track > 42) {
        return 0;
    }
    return track <= 17 ? 21 : track <= 24 ? 19 : track <= 30 ? 18 : 17;
}

static int32_t sector_index(const c64img_d64_t *disk, unsigned track, unsigned sector) {
    if (track < 1 || track > disk->tracks || sector >= c64img_d64_sectors(track)) {
        return -1;
    }
    unsigned index = 0;
    for (unsigned t = 1; t < track; t++) {
        index += c64img_d64_sectors(t);
    }
    return (int32_t)(index + sector);
}

int32_t c64img_d64_offset(const c64img_d64_t *disk, unsigned track, unsigned sector) {
    const int32_t i = sector_index(disk, track, sector);
    return i < 0 ? -1 : i * 256;
}

uint8_t c64img_d64_error(const c64img_d64_t *disk, unsigned track, unsigned sector) {
    const int32_t i = sector_index(disk, track, sector);
    uint8_t e = 1;
    if (!disk->error_table || i < 0 || get(disk->reader, disk->sectors * 256u + (uint32_t)i, &e, 1) != C64IMG_OK) {
        return 1;
    }
    return e;
}

static c64img_status_t read_sector(const c64img_d64_t *disk, unsigned track, unsigned sector, uint8_t *buf) {
    const int32_t off = c64img_d64_offset(disk, track, sector);
    if (off < 0) {
        return C64IMG_ERR_RANGE;
    }
    return get(disk->reader, (uint32_t)off, buf, 256);
}

c64img_status_t c64img_d64_open(const c64img_reader_t *reader, c64img_d64_t *disk) {
    static const struct {
        uint8_t tracks;
        uint16_t sectors;
    } layouts[] = {{35, 683}, {40, 768}, {42, 802}};
    memset(disk, 0, sizeof(*disk));
    disk->reader = reader;
    for (unsigned i = 0; i < sizeof(layouts) / sizeof(layouts[0]); i++) {
        const uint32_t plain = layouts[i].sectors * 256u;
        if (reader->size == plain || reader->size == plain + layouts[i].sectors) {
            disk->tracks = layouts[i].tracks;
            disk->sectors = layouts[i].sectors;
            disk->error_table = reader->size != plain;
        }
    }
    if (!disk->tracks) {
        return C64IMG_ERR_SIZE;
    }
    uint8_t bam[256];
    const c64img_status_t s = read_sector(disk, 18, 0, bam);
    if (s != C64IMG_OK) {
        return s;
    }
    disk->dir_track = bam[0];
    disk->dir_sector = bam[1];
    if (c64img_d64_offset(disk, disk->dir_track, disk->dir_sector) < 0) {
        return C64IMG_ERR_RANGE;
    }
    memcpy(disk->name, bam + 0x90, 16);
    disk->name_len = padded_len(disk->name, 16, 0xa0);
    disk->id[0] = bam[0xa2];
    disk->id[1] = bam[0xa3];
    disk->id[2] = ' ';
    disk->id[3] = bam[0xa5];
    disk->id[4] = bam[0xa6];
    unsigned free_blocks = 0;
    for (unsigned t = 1; t <= 35; t++) {
        if (t != 18) {
            const uint8_t n = bam[4 * t];
            free_blocks += n <= c64img_d64_sectors(t) ? n : 0;
        }
    }
    disk->blocks_free = (uint16_t)free_blocks;
    return C64IMG_OK;
}

typedef struct {
    uint8_t bits[(C64IMG_D64_MAX_SECTORS + 7) / 8];
} visited_t;

static bool visit(visited_t *v, int32_t index) {
    const uint8_t bit = (uint8_t)(1u << (index & 7));
    if (v->bits[index >> 3] & bit) {
        return false;
    }
    v->bits[index >> 3] |= bit;
    return true;
}

// Follows a file's chain. With buf, copies the data (up to cap). Returns
// the data size, the load address and whether a sector has an error mark.
static c64img_status_t walk_chain(const c64img_d64_t *disk, unsigned track, unsigned sector, uint8_t *buf,
                                  uint32_t cap, uint32_t *size, uint8_t load[2], bool *bad) {
    visited_t seen;
    memset(&seen, 0, sizeof(seen));
    uint8_t data[256];
    uint32_t total = 0;
    *bad = false;
    for (;;) {
        const int32_t index = sector_index(disk, track, sector);
        if (index < 0) {
            return C64IMG_ERR_RANGE;
        }
        if (!visit(&seen, index)) {
            return C64IMG_ERR_LOOP;
        }
        const c64img_status_t s = read_sector(disk, track, sector, data);
        if (s != C64IMG_OK) {
            return s;
        }
        const uint8_t e = c64img_d64_error(disk, track, sector);
        if (e != 0 && e != 1) {
            *bad = true;
        }
        // The last sector: byte 1 is the offset of the last used byte.
        const unsigned used = data[0] ? 254u : (data[1] >= 2 ? data[1] - 1u : 0u);
        if (total < 2) {
            for (unsigned i = 0; i < used && total + i < 2; i++) {
                load[total + i] = data[2 + i];
            }
        }
        if (buf) {
            if (total + used > cap) {
                return C64IMG_ERR_TOO_LONG;
            }
            memcpy(buf + total, data + 2, used);
        }
        total += used;
        if (!data[0]) {
            break;
        }
        track = data[0];
        sector = data[1];
    }
    *size = total;
    return C64IMG_OK;
}

c64img_status_t c64img_d64_list(const c64img_d64_t *disk, c64img_file_fn fn, void *ctx, unsigned *count) {
    visited_t seen;
    memset(&seen, 0, sizeof(seen));
    unsigned track = disk->dir_track, sector = disk->dir_sector, n = 0, index = 0;
    uint8_t dir[256];
    if (count) {
        *count = 0;
    }
    while (track) {
        const int32_t si = sector_index(disk, track, sector);
        if (si < 0) {
            return C64IMG_ERR_RANGE;
        }
        if (!visit(&seen, si)) {
            return C64IMG_ERR_LOOP;
        }
        c64img_status_t s = read_sector(disk, track, sector, dir);
        if (s != C64IMG_OK) {
            return s;
        }
        for (unsigned e = 0; e < 8; e++, index++) {
            const uint8_t *d = dir + 32 * e;
            const uint8_t type = d[2];
            const uint16_t blocks = le16(d + 30);
            if (type == 0) {
                continue;  // empty, or scratched (the DOS clears the type and keeps the rest)
            }
            c64img_file_t f;
            memset(&f, 0, sizeof(f));
            memcpy(f.name, d + 5, 16);
            f.name_len = padded_len(f.name, 16, 0xa0);
            f.type = type & 7;
            f.closed = (type & 0x80) != 0;
            f.locked = (type & 0x40) != 0;
            f.blocks = blocks;
            f.track = d[3];
            f.sector = d[4];
            f.index = (uint16_t)index;
            uint8_t load[2] = {0, 0};
            // Lines of "directory art" are DEL entries without blocks; their
            // track and sector point anywhere. Other files: follow the chain,
            // and keep a broken chain to this file.
            if (blocks != 0 || f.type != C64IMG_DEL) {
                f.chain = walk_chain(disk, f.track, f.sector, NULL, 0, &f.size, load, &f.bad_sectors);
            }
            f.has_load = f.size >= 2;
            f.load = f.has_load ? le16(load) : 0;
            n++;
            if (count) {
                *count = n;
            }
            if (fn && !fn(ctx, &f)) {
                return C64IMG_OK;
            }
        }
        track = dir[0];
        sector = dir[1];
    }
    return C64IMG_OK;
}

typedef struct {
    const uint8_t *name;
    size_t len;
    c64img_file_t *out;
    bool found;
} find_ctx_t;

static bool find_fn(void *ctx, const c64img_file_t *file) {
    find_ctx_t *f = ctx;
    const bool wild = f->len == 1 && f->name[0] == '*';
    if ((wild && file->type == C64IMG_PRG) ||
        (!wild && file->name_len == f->len && !memcmp(file->name, f->name, f->len))) {
        *f->out = *file;
        f->found = true;
        return false;
    }
    return true;
}

c64img_status_t c64img_d64_find(const c64img_d64_t *disk, const uint8_t *name, size_t len, c64img_file_t *file) {
    find_ctx_t f = {name, len, file, false};
    if (!name || len == 0 || len > 16) {
        return C64IMG_ERR_ARGS;
    }
    const c64img_status_t s = c64img_d64_list(disk, find_fn, &f, NULL);
    return s != C64IMG_OK ? s : f.found ? C64IMG_OK : C64IMG_ERR_NOT_FOUND;
}

c64img_status_t c64img_d64_read(const c64img_d64_t *disk, const c64img_file_t *file, uint8_t *buf, uint32_t cap,
                                uint32_t *len) {
    uint8_t load[2];
    bool bad;
    if (!buf) {
        return C64IMG_ERR_ARGS;
    }
    return walk_chain(disk, file->track, file->sector, buf, cap, len, load, &bad);
}

// ---- .t64 -------------------------------------------------------------------

c64img_status_t c64img_t64_open(const c64img_reader_t *reader, c64img_t64_t *tape) {
    uint8_t h[64];
    memset(tape, 0, sizeof(*tape));
    tape->reader = reader;
    if (reader->size < 64 + 32) {
        return C64IMG_ERR_SIZE;
    }
    const c64img_status_t s = get(reader, 0, h, 64);
    if (s != C64IMG_OK) {
        return s;
    }
    if (memcmp(h, "C64", 3) != 0) {
        return C64IMG_ERR_MAGIC;
    }
    tape->version = le16(h + 32);
    tape->max_entries = le16(h + 34);
    tape->used_entries = le16(h + 36);
    memcpy(tape->name, h + 40, 24);
    tape->name_len = padded_len(tape->name, 24, 0x20);
    if (tape->max_entries == 0) {
        tape->max_entries = 1;  // some tools write 0; one entry follows the header
    }
    if (tape->max_entries > C64IMG_T64_MAX_ENTRIES) {
        return C64IMG_ERR_SIZE;
    }
    if (64u + 32u * tape->max_entries > reader->size) {
        return C64IMG_ERR_RANGE;
    }
    return C64IMG_OK;
}

// Offset of the data that follows offset: the next entry's, or the end of the file.
static c64img_status_t next_offset(const c64img_t64_t *tape, uint32_t offset, uint32_t *next) {
    uint32_t best = tape->reader->size;
    uint8_t e[32];
    for (unsigned i = 0; i < tape->max_entries; i++) {
        const c64img_status_t s = get(tape->reader, 64u + 32u * i, e, 32);
        if (s != C64IMG_OK) {
            return s;
        }
        const uint32_t o = le32(e + 8);
        if (e[0] != 0 && o > offset && o < best) {
            best = o;
        }
    }
    *next = best;
    return C64IMG_OK;
}

c64img_status_t c64img_t64_list(const c64img_t64_t *tape, c64img_file_fn fn, void *ctx, unsigned *count) {
    const uint32_t data_start = 64u + 32u * tape->max_entries;
    unsigned n = 0;
    uint8_t e[32];
    if (count) {
        *count = 0;
    }
    for (unsigned i = 0; i < tape->max_entries; i++) {
        c64img_status_t s = get(tape->reader, 64u + 32u * i, e, 32);
        if (s != C64IMG_OK) {
            return s;
        }
        if (e[0] != 1) {
            continue;  // free (0), or a memory snapshot or other entry that is not a file
        }
        c64img_file_t f;
        memset(&f, 0, sizeof(f));
        memcpy(f.name, e + 16, 16);
        f.name_len = padded_len(f.name, 16, 0x20);
        // C64 file type: 0x82 is PRG as in a directory; files without bit 7
        // (0 or 1, from older tools) are PRG too.
        f.type = (e[1] & 0x80) && (e[1] & 7) <= C64IMG_REL ? (e[1] & 7) : C64IMG_PRG;
        f.closed = true;
        f.load = le16(e + 2);
        f.has_load = true;
        f.offset = le32(e + 8);
        f.index = (uint16_t)i;
        if (f.offset < data_start || f.offset >= tape->reader->size) {
            return C64IMG_ERR_RANGE;
        }
        const uint16_t end = le16(e + 4);
        uint32_t next;
        s = next_offset(tape, f.offset, &next);
        if (s != C64IMG_OK) {
            return s;
        }
        uint32_t len = end > f.load ? (uint32_t)(end - f.load) : 0;
        if (len == 0 || f.offset + len > next) {
            len = next - f.offset;
            f.size_fixed = true;
        }
        if ((uint32_t)f.load + len > 0x10000u) {
            len = 0x10000u - f.load;  // the rest would not fit in memory
            f.size_fixed = true;
        }
        f.size = len + 2;
        f.blocks = (uint16_t)((f.size + 253) / 254);
        n++;
        if (count) {
            *count = n;
        }
        if (fn && !fn(ctx, &f)) {
            break;
        }
    }
    return C64IMG_OK;
}

c64img_status_t c64img_t64_read(const c64img_t64_t *tape, const c64img_file_t *file, uint8_t *buf, uint32_t cap,
                                uint32_t *len) {
    if (!buf || file->size < 2) {
        return C64IMG_ERR_ARGS;
    }
    if (file->size > cap) {
        return C64IMG_ERR_TOO_LONG;
    }
    buf[0] = (uint8_t)file->load;
    buf[1] = (uint8_t)(file->load >> 8);
    const c64img_status_t s = get(tape->reader, file->offset, buf + 2, file->size - 2);
    if (s == C64IMG_OK) {
        *len = file->size;
    }
    return s;
}

// ---- .tap -------------------------------------------------------------------

c64img_status_t c64img_tap_open(const c64img_reader_t *reader, c64img_tap_t *tap) {
    uint8_t h[20];
    memset(tap, 0, sizeof(*tap));
    tap->reader = reader;
    if (reader->size < 20) {
        return C64IMG_ERR_SIZE;
    }
    const c64img_status_t s = get(reader, 0, h, 20);
    if (s != C64IMG_OK) {
        return s;
    }
    if (memcmp(h, "C64-TAPE-RAW", 12) != 0 && memcmp(h, "C16-TAPE-RAW", 12) != 0) {
        return C64IMG_ERR_MAGIC;
    }
    tap->version = h[12];
    tap->platform = h[13];
    tap->video = h[14];
    if (tap->version > 2) {
        return C64IMG_ERR_MAGIC;
    }
    const uint32_t stated = le32(h + 16);
    const uint32_t there = reader->size - 20;
    tap->data_size = stated < there ? stated : there;
    tap->size_mismatch = stated != there;
    return C64IMG_OK;
}

void c64img_tap_stream(const c64img_tap_t *tap, c64img_tap_stream_t *s) {
    memset(s, 0, sizeof(*s));
    s->tap = tap;
}

// Next data byte; false at the end or on an error.
static bool tap_byte(c64img_tap_stream_t *s, uint8_t *b) {
    if (s->buf_pos == s->buf_len) {
        const uint32_t left = s->tap->data_size - s->pos;
        if (left == 0) {
            return false;
        }
        const uint32_t n = left < sizeof(s->buf) ? left : (uint32_t)sizeof(s->buf);
        s->status = get(s->tap->reader, 20u + s->pos, s->buf, n);
        if (s->status != C64IMG_OK) {
            return false;
        }
        s->pos += n;
        s->buf_pos = 0;
        s->buf_len = n;
    }
    *b = s->buf[s->buf_pos++];
    return true;
}

uint32_t c64img_tap_next(c64img_tap_stream_t *s) {
    uint8_t b;
    if (s->status != C64IMG_OK || !tap_byte(s, &b)) {
        return 0;
    }
    if (b) {
        return b * 8u;
    }
    if (s->tap->version == 0) {
        return 256u * 8u;
    }
    uint8_t c[3];
    for (unsigned i = 0; i < 3; i++) {
        if (!tap_byte(s, &c[i])) {
            if (s->status == C64IMG_OK) {
                s->status = C64IMG_ERR_SIZE;  // a long pulse cut off by the end of the data
            }
            return 0;
        }
    }
    const uint32_t cycles = c[0] | ((uint32_t)c[1] << 8) | ((uint32_t)c[2] << 16);
    // A zero count would look like the end; it is a pulse of unknown length too.
    return cycles ? cycles : 256u * 8u;
}

uint32_t c64img_tap_tell(const c64img_tap_stream_t *s) {
    return s->pos - (s->buf_len - s->buf_pos);
}

void c64img_tap_seek(c64img_tap_stream_t *s, uint32_t offset) {
    s->pos = offset < s->tap->data_size ? offset : s->tap->data_size;
    s->buf_pos = s->buf_len = 0;
    s->status = C64IMG_OK;
}
