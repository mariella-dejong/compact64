// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of the image parsers (c64img.h): .prg, .d64, .t64, .tap, with
// images that the test builds itself (images.h), good and broken.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c64img.h"
#include "check.h"
#include "images.h"

typedef struct {
    c64img_file_t files[64];
    unsigned n;
} listing_t;

static bool collect(void *ctx, const c64img_file_t *f) {
    listing_t *l = ctx;
    if (l->n < 64) {
        l->files[l->n++] = *f;
    }
    return true;
}

static void test_prg(void) {
    uint32_t size;
    uint8_t *p = make_prg(0x0801, 1000, 1, &size);
    c64img_reader_t r;
    c64img_prg_t prg;
    c64img_reader_mem(&r, p, size);
    CHECK_EQ(c64img_prg_parse(&r, &prg), C64IMG_OK);
    CHECK_EQ(prg.load, 0x0801);
    CHECK_EQ(prg.end, 0x0801 + 1000);
    // Too small: only a load address.
    c64img_reader_mem(&r, p, 2);
    CHECK_EQ(c64img_prg_parse(&r, &prg), C64IMG_ERR_SIZE);
    free(p);
    // Exactly up to 0xFFFF is fine; one byte more is not.
    p = make_prg(0xf000, 0x1000, 2, &size);
    c64img_reader_mem(&r, p, size);
    CHECK_EQ(c64img_prg_parse(&r, &prg), C64IMG_OK);
    CHECK_EQ(prg.end, 0x10000);
    free(p);
    p = make_prg(0xf000, 0x1001, 2, &size);
    c64img_reader_mem(&r, p, size);
    CHECK_EQ(c64img_prg_parse(&r, &prg), C64IMG_ERR_TOO_LONG);
    free(p);
}

static void test_d64_good(unsigned tracks, int errors) {
    d64b_t b;
    d64b_init(&b, tracks, errors);
    uint8_t data[20][3000];
    uint32_t lens[20];
    char name[20];
    for (unsigned i = 0; i < 20; i++) {
        lens[i] = i == 0 ? 2 + 1 : i == 1 ? 254 : i == 2 ? 255 : 100 * i + 7;  // one-block, exact-block and longer files
        fill(data[i], lens[i], i);
        data[i][0] = 0x01;
        data[i][1] = (uint8_t)(0x08 + i);
        snprintf(name, sizeof(name), "FILE %u", i);
        d64b_add(&b, name, 0x82, data[i], lens[i]);
    }
    c64img_reader_t r;
    c64img_d64_t d;
    c64img_reader_mem(&r, b.data, b.size);
    CHECK_EQ(c64img_d64_open(&r, &d), C64IMG_OK);
    CHECK_EQ(d.tracks, tracks);
    CHECK_EQ(d.error_table, errors);
    CHECK_EQ(d.blocks_free, 664);
    CHECK_EQ(d.name_len, 9);
    CHECK(!memcmp(d.name, "TEST DISK", 9));
    CHECK(!memcmp(d.id, "TD 2A", 5));
    listing_t l = {0};
    unsigned count;
    CHECK_EQ(c64img_d64_list(&d, collect, &l, &count), C64IMG_OK);
    CHECK_EQ(count, 20);
    CHECK_EQ(l.n, 20);
    for (unsigned i = 0; i < l.n; i++) {
        const c64img_file_t *f = &l.files[i];
        CHECK_EQ(f->type, C64IMG_PRG);
        CHECK(f->closed);
        CHECK_EQ(f->size, lens[i]);
        CHECK_EQ(f->blocks, (lens[i] + 253) / 254);
        CHECK_EQ(f->load, 0x0801 + 0x100 * i);
        CHECK_EQ(f->chain, C64IMG_OK);
        CHECK(!f->bad_sectors);
        uint8_t buf[3000];
        uint32_t len = 0;
        CHECK_EQ(c64img_d64_read(&d, f, buf, sizeof(buf), &len), C64IMG_OK);
        CHECK_EQ(len, lens[i]);
        CHECK(!memcmp(buf, data[i], lens[i]));
        // A buffer one byte short.
        CHECK_EQ(c64img_d64_read(&d, f, buf, lens[i] - 1, &len), C64IMG_ERR_TOO_LONG);
    }
    char ascii[17];
    c64img_name_ascii(&l.files[12], ascii);
    CHECK(!strcmp(ascii, "FILE 12"));
    c64img_file_t f;
    CHECK_EQ(c64img_d64_find(&d, (const uint8_t *)"FILE 7", 6, &f), C64IMG_OK);
    CHECK_EQ(f.index, 7);
    CHECK_EQ(c64img_d64_find(&d, (const uint8_t *)"*", 1, &f), C64IMG_OK);
    CHECK_EQ(f.index, 0);
    CHECK_EQ(c64img_d64_find(&d, (const uint8_t *)"NOPE", 4, &f), C64IMG_ERR_NOT_FOUND);
    // The error table: mark a sector of file 5 as bad (error 5, data block not found).
    if (errors) {
        const int32_t idx = c64img_d64_offset(&d, l.files[5].track, l.files[5].sector) / 256;
        b.data[d.sectors * 256 + idx] = 5;
        l.n = 0;
        CHECK_EQ(c64img_d64_list(&d, collect, &l, NULL), C64IMG_OK);
        CHECK(l.files[5].bad_sectors);
        CHECK(!l.files[4].bad_sectors);
        CHECK_EQ(c64img_d64_error(&d, l.files[5].track, l.files[5].sector), 5);
    }
    free(b.data);
}

static void test_d64_broken(void) {
    d64b_t b;
    c64img_reader_t r;
    c64img_d64_t d;
    listing_t l;
    uint8_t data[600];
    fill(data, sizeof(data), 9);

    // Wrong sizes.
    d64b_init(&b, 35, 0);
    c64img_reader_mem(&r, b.data, b.size - 1);
    CHECK_EQ(c64img_d64_open(&r, &d), C64IMG_ERR_SIZE);
    c64img_reader_mem(&r, b.data, 0);
    CHECK_EQ(c64img_d64_open(&r, &d), C64IMG_ERR_SIZE);
    free(b.data);

    // A directory that points off the disk.
    d64b_init(&b, 35, 0);
    d64b_sector(&b, 18, 0)[0] = 36;
    c64img_reader_mem(&r, b.data, b.size);
    CHECK_EQ(c64img_d64_open(&r, &d), C64IMG_ERR_RANGE);
    free(b.data);

    // A directory chain that loops back to itself.
    d64b_init(&b, 35, 0);
    for (unsigned i = 0; i < 9; i++) {
        d64b_add(&b, "X", 0x82, data, 10);
    }
    d64b_sector(&b, 18, 2)[0] = 18;
    d64b_sector(&b, 18, 2)[1] = 1;
    c64img_reader_mem(&r, b.data, b.size);
    CHECK_EQ(c64img_d64_open(&r, &d), C64IMG_OK);
    CHECK_EQ(c64img_d64_list(&d, NULL, NULL, NULL), C64IMG_ERR_LOOP);
    free(b.data);

    // A file chain that loops, one that leaves the disk, a sector number
    // past the end of its track: those files are listed with the error, the
    // others are fine.
    d64b_init(&b, 35, 0);
    uint8_t *e0 = d64b_add(&b, "LOOP", 0x82, data, 600);
    uint8_t *e1 = d64b_add(&b, "OFFDISK", 0x82, data, 600);
    uint8_t *e2 = d64b_add(&b, "BADSECTOR", 0x82, data, 600);
    d64b_add(&b, "GOOD", 0x82, data, 600);
    d64b_sector(&b, e0[3], e0[4])[0] = e0[3];  // first sector links to itself
    d64b_sector(&b, e0[3], e0[4])[1] = e0[4];
    d64b_sector(&b, e1[3], e1[4])[0] = 41;
    d64b_sector(&b, e2[3], e2[4])[1] = 21;      // track 1 has sectors 0 to 20
    c64img_reader_mem(&r, b.data, b.size);
    CHECK_EQ(c64img_d64_open(&r, &d), C64IMG_OK);
    l.n = 0;
    CHECK_EQ(c64img_d64_list(&d, collect, &l, NULL), C64IMG_OK);
    CHECK_EQ(l.n, 4);
    CHECK_EQ(l.files[0].chain, C64IMG_ERR_LOOP);
    CHECK_EQ(l.files[1].chain, C64IMG_ERR_RANGE);
    CHECK_EQ(l.files[2].chain, C64IMG_ERR_RANGE);
    CHECK_EQ(l.files[3].chain, C64IMG_OK);
    CHECK_EQ(l.files[3].size, 600);
    uint8_t buf[1000];
    uint32_t len;
    CHECK_EQ(c64img_d64_read(&d, &l.files[0], buf, sizeof(buf), &len), C64IMG_ERR_LOOP);
    free(b.data);

    // Scratched entries are skipped; directory art (DEL without blocks) is
    // listed; a "splat" file (not closed) is listed as not closed; a last
    // sector with a used-bytes value below 2 holds no data.
    d64b_init(&b, 35, 0);
    uint8_t *s0 = d64b_add(&b, "SCRATCHED", 0x82, data, 300);
    s0[2] = 0x00;
    uint8_t *art = d64b_add(&b, "----------------", 0x80, NULL, 0);
    art[3] = 0;
    art[4] = 0;
    d64b_add(&b, "SPLAT", 0x02, data, 300);
    uint8_t *odd = d64b_add(&b, "ODD END", 0x82, data, 100);
    d64b_sector(&b, odd[3], odd[4])[1] = 1;
    c64img_reader_mem(&r, b.data, b.size);
    CHECK_EQ(c64img_d64_open(&r, &d), C64IMG_OK);
    l.n = 0;
    CHECK_EQ(c64img_d64_list(&d, collect, &l, NULL), C64IMG_OK);
    CHECK_EQ(l.n, 3);
    CHECK_EQ(l.files[0].type, C64IMG_DEL);
    CHECK_EQ(l.files[0].size, 0);
    CHECK(!l.files[0].has_load);
    CHECK(!l.files[1].closed);
    CHECK_EQ(l.files[1].size, 300);
    CHECK_EQ(l.files[2].size, 0);
    free(b.data);
}

static void test_t64(void) {
    c64img_reader_t r;
    c64img_t64_t t;
    listing_t l;
    uint32_t size, len;
    uint8_t buf[70000];

    const t64_entry_t good[] = {{"FIRST", 0x0801, 1234, 0, 0}, {"SECOND", 0xc000, 300, 0, 0}};
    uint8_t *p = make_t64(good, 2, 4, &size);
    c64img_reader_mem(&r, p, size);
    CHECK_EQ(c64img_t64_open(&r, &t), C64IMG_OK);
    CHECK_EQ(t.max_entries, 4);
    CHECK_EQ(t.used_entries, 2);
    CHECK_EQ(t.name_len, 9);
    l.n = 0;
    unsigned count;
    CHECK_EQ(c64img_t64_list(&t, collect, &l, &count), C64IMG_OK);
    CHECK_EQ(count, 2);
    CHECK_EQ(l.files[0].size, 1236);
    CHECK_EQ(l.files[0].load, 0x0801);
    CHECK(!l.files[0].size_fixed);
    CHECK_EQ(l.files[1].load, 0xc000);
    CHECK_EQ(c64img_t64_read(&t, &l.files[1], buf, sizeof(buf), &len), C64IMG_OK);
    CHECK_EQ(len, 302);
    CHECK_EQ(buf[0], 0x00);
    CHECK_EQ(buf[1], 0xc0);
    CHECK(!memcmp(buf + 2, p + 64 + 32 * 4 + 1234, 300));
    CHECK_EQ(c64img_t64_read(&t, &l.files[1], buf, 301, &len), C64IMG_ERR_TOO_LONG);
    free(p);

    // The common fault: an end address that is wrong (0xC3C6 from an old
    // converter, or below the start). The size then comes from the offsets.
    const t64_entry_t wrong[] = {{"WRONG END", 0x0801, 5000, 0xc3c6, 0}, {"BELOW", 0x2000, 100, 0x1000, 0}};
    p = make_t64(wrong, 2, 2, &size);
    c64img_reader_mem(&r, p, size);
    CHECK_EQ(c64img_t64_open(&r, &t), C64IMG_OK);
    l.n = 0;
    CHECK_EQ(c64img_t64_list(&t, collect, &l, NULL), C64IMG_OK);
    CHECK_EQ(l.n, 2);
    CHECK_EQ(l.files[0].size, 5002);
    CHECK(l.files[0].size_fixed);
    CHECK_EQ(l.files[1].size, 102);
    CHECK(l.files[1].size_fixed);
    free(p);

    // A snapshot entry (type 3) and a free one are skipped; max_entries 0
    // means 1.
    const t64_entry_t mixed[] = {{"SNAPSHOT", 0x0801, 10, 0, 3}, {"PROGRAM", 0x0801, 10, 0, 1}};
    p = make_t64(mixed, 2, 3, &size);
    c64img_reader_mem(&r, p, size);
    CHECK_EQ(c64img_t64_open(&r, &t), C64IMG_OK);
    l.n = 0;
    CHECK_EQ(c64img_t64_list(&t, collect, &l, NULL), C64IMG_OK);
    CHECK_EQ(l.n, 1);
    CHECK_EQ(l.files[0].index, 1);
    free(p);
    const t64_entry_t one[] = {{"ONE", 0x0801, 50, 0, 0}};
    p = make_t64(one, 1, 1, &size);
    p[34] = 0;
    c64img_reader_mem(&r, p, size);
    CHECK_EQ(c64img_t64_open(&r, &t), C64IMG_OK);
    CHECK_EQ(t.max_entries, 1);

    // Broken headers and entries.
    p[0] = 'X';
    CHECK_EQ(c64img_t64_open(&r, &t), C64IMG_ERR_MAGIC);
    p[0] = 'C';
    p[34] = 0xff;
    p[35] = 0xff;
    CHECK_EQ(c64img_t64_open(&r, &t), C64IMG_ERR_SIZE);
    p[34] = 10;
    p[35] = 0;
    CHECK_EQ(c64img_t64_open(&r, &t), C64IMG_ERR_RANGE);  // 10 entries do not fit the file
    p[34] = 1;
    p[64 + 8] = 0xff;
    p[64 + 9] = 0xff;
    CHECK_EQ(c64img_t64_open(&r, &t), C64IMG_OK);
    CHECK_EQ(c64img_t64_list(&t, NULL, NULL, NULL), C64IMG_ERR_RANGE);  // data offset past the end
    p[64 + 8] = 10;
    p[64 + 9] = 0;
    CHECK_EQ(c64img_t64_list(&t, NULL, NULL, NULL), C64IMG_ERR_RANGE);  // data inside the directory
    c64img_reader_mem(&r, p, 50);
    CHECK_EQ(c64img_t64_open(&r, &t), C64IMG_ERR_SIZE);
    free(p);

    // A file that would run past 0xFFFF is cut there.
    const t64_entry_t high[] = {{"HIGH", 0xff00, 0x200, 0xff10, 0}};
    p = make_t64(high, 1, 1, &size);
    c64img_reader_mem(&r, p, size);
    CHECK_EQ(c64img_t64_open(&r, &t), C64IMG_OK);
    l.n = 0;
    CHECK_EQ(c64img_t64_list(&t, collect, &l, NULL), C64IMG_OK);
    CHECK_EQ(l.files[0].size, 0x10 + 2);
    free(p);
}

static void test_tap(void) {
    c64img_reader_t r;
    c64img_tap_t tap;
    c64img_tap_stream_t s;
    uint32_t size;

    // Version 1: short pulses, and a long one as 00 + 24-bit count.
    const uint8_t v1[] = {0x30, 0x42, 0x00, 0x10, 0x27, 0x00, 0x56, 0xff};
    uint8_t *p = make_tap(1, v1, sizeof(v1), sizeof(v1), &size);
    c64img_reader_mem(&r, p, size);
    CHECK_EQ(c64img_tap_open(&r, &tap), C64IMG_OK);
    CHECK_EQ(tap.version, 1);
    CHECK(!tap.size_mismatch);
    c64img_tap_stream(&tap, &s);
    CHECK_EQ(c64img_tap_next(&s), 0x30 * 8);
    CHECK_EQ(c64img_tap_next(&s), 0x42 * 8);
    CHECK_EQ(c64img_tap_next(&s), 10000);
    CHECK_EQ(c64img_tap_next(&s), 0x56 * 8);
    CHECK_EQ(c64img_tap_next(&s), 0xff * 8);
    CHECK_EQ(c64img_tap_next(&s), 0);
    CHECK_EQ(s.status, C64IMG_OK);
    // Tell and seek (rewind and wind of the virtual Datasette, #101).
    CHECK_EQ(c64img_tap_tell(&s), sizeof(v1));
    c64img_tap_seek(&s, 2);
    CHECK_EQ(c64img_tap_tell(&s), 2);
    CHECK_EQ(c64img_tap_next(&s), 10000);
    CHECK_EQ(c64img_tap_tell(&s), 6);
    CHECK_EQ(c64img_tap_next(&s), 0x56 * 8);
    c64img_tap_seek(&s, 1000);  // past the end: at the end
    CHECK_EQ(c64img_tap_tell(&s), sizeof(v1));
    CHECK_EQ(c64img_tap_next(&s), 0);
    free(p);

    // Version 0: a zero is a pulse of unknown length.
    const uint8_t v0[] = {0x30, 0x00, 0x31};
    p = make_tap(0, v0, sizeof(v0), sizeof(v0), &size);
    c64img_reader_mem(&r, p, size);
    CHECK_EQ(c64img_tap_open(&r, &tap), C64IMG_OK);
    c64img_tap_stream(&tap, &s);
    CHECK_EQ(c64img_tap_next(&s), 0x30 * 8);
    CHECK_EQ(c64img_tap_next(&s), 2048);
    CHECK_EQ(c64img_tap_next(&s), 0x31 * 8);
    CHECK_EQ(c64img_tap_next(&s), 0);
    free(p);

    // A long pulse cut off by the end of the data.
    const uint8_t cut[] = {0x30, 0x00, 0x10};
    p = make_tap(1, cut, sizeof(cut), sizeof(cut), &size);
    c64img_reader_mem(&r, p, size);
    CHECK_EQ(c64img_tap_open(&r, &tap), C64IMG_OK);
    c64img_tap_stream(&tap, &s);
    CHECK_EQ(c64img_tap_next(&s), 0x30 * 8);
    CHECK_EQ(c64img_tap_next(&s), 0);
    CHECK_EQ(s.status, C64IMG_ERR_SIZE);
    free(p);

    // The header's size: larger than the file (use what is there), smaller
    // (ignore the rest).
    uint8_t many[1000];
    for (unsigned i = 0; i < sizeof(many); i++) {
        many[i] = (uint8_t)(0x20 + i % 50);
    }
    p = make_tap(1, many, sizeof(many), 5000, &size);
    c64img_reader_mem(&r, p, size);
    CHECK_EQ(c64img_tap_open(&r, &tap), C64IMG_OK);
    CHECK(tap.size_mismatch);
    CHECK_EQ(tap.data_size, 1000);
    c64img_tap_stream(&tap, &s);
    unsigned n = 0;
    uint64_t cycles = 0;
    for (uint32_t c; (c = c64img_tap_next(&s)) != 0; n++) {
        cycles += c;
    }
    CHECK_EQ(n, 1000);
    uint64_t want = 0;
    for (unsigned i = 0; i < sizeof(many); i++) {
        want += many[i] * 8u;
    }
    CHECK_EQ(cycles, want);
    free(p);
    p = make_tap(1, many, sizeof(many), 10, &size);
    c64img_reader_mem(&r, p, size);
    CHECK_EQ(c64img_tap_open(&r, &tap), C64IMG_OK);
    CHECK_EQ(tap.data_size, 10);

    // Bad signature, version, size.
    p[0] = 'X';
    CHECK_EQ(c64img_tap_open(&r, &tap), C64IMG_ERR_MAGIC);
    p[0] = 'C';
    p[12] = 3;
    CHECK_EQ(c64img_tap_open(&r, &tap), C64IMG_ERR_MAGIC);
    c64img_reader_mem(&r, p, 19);
    CHECK_EQ(c64img_tap_open(&r, &tap), C64IMG_ERR_SIZE);
    free(p);
}

// Random damage must never crash or loop: flip bytes of good images and
// run every parser on them.
static void test_fuzz(void) {
    d64b_t b;
    uint8_t data[2000];
    fill(data, sizeof(data), 5);
    d64b_init(&b, 35, 1);
    for (unsigned i = 0; i < 12; i++) {
        d64b_add(&b, "F", 0x82, data, 200 + 150 * i);
    }
    const t64_entry_t te[] = {{"A", 0x0801, 900, 0, 0}, {"B", 0x1000, 700, 0, 0}, {"C", 0x2000, 50, 0, 0}};
    uint32_t tsize;
    uint8_t *t64 = make_t64(te, 3, 3, &tsize);
    uint8_t *copy = malloc(b.size);
    uint8_t *tcopy = malloc(tsize);
    uint32_t seed = 77;
    unsigned listed = 0;
    for (unsigned round = 0; round < 3000; round++) {
        memcpy(copy, b.data, b.size);
        memcpy(tcopy, t64, tsize);
        for (unsigned k = 0; k < 8; k++) {
            seed = seed * 1103515245u + 12345u;
            // Every other round only track 18: the BAM and the directory.
            const uint32_t track18 = 357u * 256u;
            const uint32_t where = round & 1 ? (seed >> 8) % b.size : track18 + (seed >> 8) % (19u * 256u);
            copy[where] = (uint8_t)(seed >> 3);
            tcopy[(seed >> 5) % tsize] = (uint8_t)(seed >> 11);
        }
        c64img_reader_t r;
        c64img_d64_t d;
        listing_t l = {0};
        c64img_reader_mem(&r, copy, b.size);
        if (c64img_d64_open(&r, &d) == C64IMG_OK && c64img_d64_list(&d, collect, &l, NULL) == C64IMG_OK) {
            listed++;
            uint8_t buf[70000];
            uint32_t len;
            for (unsigned i = 0; i < l.n; i++) {
                (void)c64img_d64_read(&d, &l.files[i], buf, sizeof(buf), &len);
            }
        }
        c64img_t64_t t;
        c64img_reader_mem(&r, tcopy, tsize);
        if (c64img_t64_open(&r, &t) == C64IMG_OK) {
            l.n = 0;
            if (c64img_t64_list(&t, collect, &l, NULL) == C64IMG_OK) {
                uint8_t buf[70000];
                uint32_t len;
                for (unsigned i = 0; i < l.n; i++) {
                    CHECK(l.files[i].offset + l.files[i].size - 2 <= tsize);
                    (void)c64img_t64_read(&t, &l.files[i], buf, sizeof(buf), &len);
                }
            }
        }
    }
    CHECK(listed > 0);
    printf("fuzz: 3000 damaged .d64 and .t64 images, %u .d64 still listed\n", listed);
    free(copy);
    free(tcopy);
    free(t64);
    free(b.data);
}

int main(void) {
    test_prg();
    test_d64_good(35, 0);
    test_d64_good(35, 1);
    test_d64_good(40, 0);
    test_d64_good(40, 1);
    test_d64_good(42, 0);
    test_d64_broken();
    test_t64();
    test_tap();
    test_fuzz();
    return check_report("test_img");
}
