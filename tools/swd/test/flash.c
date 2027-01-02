// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of writing the flash over SWD (#343): the host side
// (c64swd_flash.c) with the program's own code (firmware/swd-flash/flash.c)
// on core 0 of the model, and a model of the flash. The entry code and the
// calls of the boot ROM (firmware/swd-flash/target) are not in this test.

#include "flash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c64swd_flash.h"
#include "target.h"

static int failures, checks;

#define CHECK(cond, ...)                                  \
    do {                                                  \
        checks++;                                         \
        if (!(cond)) {                                    \
            failures++;                                   \
            printf("  FAIL %s:%d: ", __func__, __LINE__); \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
        }                                                 \
    } while (0)
#define EXPECT(e, want)                                                                                    \
    do {                                                                                                   \
        const c64swd_flash_error_t e_ = (e);                                                               \
        CHECK(e_ == (want), #e ": %s, SWD %s, result %u, at 0x%x", c64swd_flash_error_name(e_),            \
              c64swd_error_name(f.link), f.result, f.addr);                                                \
    } while (0)

static target_t t;
uint32_t *const model_ram = t.ram;
static c64swd_t d;
static c64swd_flash_t f;

static uint8_t flash[SWF_FLASH_SIZE], image[SWF_FLASH_SIZE];
static const uint32_t program[70] = {0x12345678u, 1, 2, 3, [69] = 0xCAFE};

// ---- The flash, and the program's faults ----

static struct {
    bool no_rom, crash_at_start, no_erase;
    unsigned erases, programs;
    int crash_after;       // commands until the program crashes, -1: never
    unsigned damage;       // so many buffers arrive with a wrong bit
    uint32_t bad_sector;   // a bit that cannot be programmed, 0: none
    bool bad_order;
} m;
static bool started;

// The power goes in the operation with this number, counted from 0: -1, never.
// An operation is the erase of a sector or the programming of one page.
typedef enum { TEAR_NOTHING, TEAR_RANDOM, TEAR_MOSTLY, TEAR_END, TEAR_ALL, TEARS } tear_t;
static long cut_at = -1;
static tear_t tear;
static bool dead;
static unsigned ops;

// Whether a bit that the cut operation should change has changed. TEAR_END:
// those in the second half have.
static bool bit_changes(bool second_half) {
    return tear == TEAR_ALL || (tear == TEAR_END && second_half) || (tear == TEAR_RANDOM && (rand() >> 7 & 1)) || (tear == TEAR_MOSTLY && (rand() >> 7 & 31));
}

// False once the power is off. `to` is what the operation should leave.
static bool operation(uint8_t *at, const uint8_t *to, uint32_t n) {
    if (dead) {
        return false;
    }
    dead = cut_at >= 0 && (long)ops == cut_at;
    ops++;
    for (uint32_t i = 0; i < n; i++) {
        for (unsigned bit = 1; bit < 256; bit <<= 1) {
            if (((at[i] ^ to[i]) & bit) && (!dead || bit_changes(i >= n / 2))) {
                at[i] ^= (uint8_t)bit;
            }
        }
    }
    return !dead;
}

// Programming only clears bits.
static void program_page(uint32_t addr, const uint8_t *data) {
    uint8_t to[256];
    for (unsigned i = 0; i < 256; i++) {
        to[i] = flash[addr + i] & data[i];
    }
    (void)operation(&flash[addr], to, 256);
}

const volatile uint32_t *hw_flash(uint32_t addr) { return (const volatile uint32_t *)(const void *)&flash[addr]; }
bool hw_flash_start(void) { return !m.no_rom; }

void hw_flash_erase(uint32_t addr) {
    m.erases++;
    if (!m.no_erase) {
        static uint8_t ones[SWF_SECTOR];
        memset(ones, 0xFF, sizeof(ones));
        (void)operation(&flash[addr], ones, SWF_SECTOR);
    }
}

void hw_flash_program(uint32_t addr, const uint32_t *data) {
    m.programs++;
    for (unsigned i = 0; i < SWF_SECTOR; i += 256) {
        program_page(addr + i, (const uint8_t *)data + i);
    }
    if (m.bad_sector && addr == m.bad_sector) {
        flash[addr + 100] |= 1;
    }
    // The first sector has to be blank until everything else is there.
    if (addr) {
        for (unsigned i = 0; i < SWF_SECTOR; i++) {
            m.bad_order |= flash[i] != 0xFF;
        }
    }
}

void hw_flash_program_word(uint32_t addr, uint32_t value) {
    uint8_t page[256];
    memset(page, 0xFF, sizeof(page));
    memcpy(&page[addr % 256u], &value, 4);
    program_page(addr & ~255u, page);
}

static void core0(void) {
    if (dead) {
        t.present = false;
        return;
    }
    if (!started) {
        started = true;
        CHECK(!memcmp(t.ram, program, sizeof(program)), "the program is in the RAM");
        CHECK(t.core[0].reg[15] == SWF_CODE && t.core[0].reg[13] == SWF_STACK_TOP, "PC and SP");
        CHECK(t.rescues == 1 && t.core[1].halted, "after a rescue reset, with core 1 halted");
        if (m.crash_at_start) {
            t.core[0].lockup = true;
        } else if (!flash_setup()) {
            t.core[0].halted = true;  // the BKPT
        }
        return;
    }
    if (MAILBOX->seq != MAILBOX->done) {
        if (m.crash_after == 0) {
            t.core[0].lockup = true;
            return;
        }
        m.crash_after -= m.crash_after > 0;
        if (m.damage && MAILBOX->command == SWF_WRITE) {
            m.damage--;
            t.ram[(SWF_BUFFER - SWF_CODE) / 4u + 5] ^= 4;
        }
    }
    flash_step();
}

// ---- The image ----

static uint32_t fail_read_at;
static uint32_t last_progress, progress_calls;

static bool image_read(void *ctx, uint32_t offset, void *buf, uint32_t n) {
    (void)ctx;
    if (fail_read_at && offset == fail_read_at) {
        return false;
    }
    memcpy(buf, &image[offset], n);
    return true;
}

static void progress(void *ctx, uint32_t done) {
    (void)ctx;
    CHECK(done >= last_progress, "progress goes back: %u after %u", done, last_progress);
    last_progress = done;
    progress_calls++;
}

static c64swd_image_t of(uint32_t size) {
    last_progress = progress_calls = 0;
    return (c64swd_image_t){NULL, size, image_read, progress};
}

static void fresh(void) {
    CHECK(t.violations == 0, "%u violations, first: %s", t.violations, t.first_violation);
    CHECK(!m.bad_order, "the first sector was written before the others");
    memset(&t, 0, sizeof(t));
    memset(&m, 0, sizeof(m));
    memset(flash, 0x5A, sizeof(flash));  // an old firmware
    m.crash_after = -1;
    fail_read_at = 0;
    started = false;
    t.present = true;
    t.restart_ms = 5;
    t.program = core0;
    target_reset(&t);
    c64swd_pins_t pins;
    target_pins(&t, &pins);
    c64swd_init(&d, &pins);
}

static bool all(uint32_t from, uint32_t to, uint8_t v) {
    for (uint32_t i = from; i < to; i++) {
        if (flash[i] != v) {
            return false;
        }
    }
    return true;
}

static c64swd_flash_error_t begin(void) { return c64swd_flash_begin(&f, &d, program, 70); }

// ---- Tests ----

static void test_write(void) {
    static const uint32_t sizes[] = {1, 4095, 4096, 4097, 100001, 300000};
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        const uint32_t n = sizes[i], end = (n + SWF_SECTOR - 1) / SWF_SECTOR * SWF_SECTOR;
        fresh();
        const c64swd_image_t img = of(n);
        EXPECT(begin(), C64SWD_FLASH_OK);
        EXPECT(c64swd_flash_write(&f, &img), C64SWD_FLASH_OK);
        CHECK(!memcmp(flash, image, n), "%u bytes written", n);
        CHECK(all(n, end, 0xFF) && all(end, sizeof(flash), 0x5A), "%u bytes: nothing else", n);
        CHECK(last_progress == n && progress_calls == end / SWF_SECTOR, "progress %u, %u calls", last_progress,
              progress_calls);
        c64swd_flash_end(&f);
        CHECK(!t.host_drives, "the pins are released");
    }
    fresh();
    EXPECT(begin(), C64SWD_FLASH_OK);
    c64swd_image_t img = of(0);
    EXPECT(c64swd_flash_write(&f, &img), C64SWD_FLASH_SIZE);
    img = of(SWF_FLASH_SIZE + 1);
    EXPECT(c64swd_flash_write(&f, &img), C64SWD_FLASH_SIZE);
    CHECK(m.erases == 0, "nothing erased for a wrong size");
}

static void test_start(void) {
    fresh();
    m.no_rom = true;
    EXPECT(begin(), C64SWD_FLASH_CHIP);
    CHECK(f.result == SWF_NO_ROM, "result %u", f.result);
    fresh();
    m.crash_at_start = true;
    EXPECT(begin(), C64SWD_FLASH_PROGRAM);
    fresh();
    t.present = false;
    EXPECT(begin(), C64SWD_FLASH_LINK);
    CHECK(f.link == C64SWD_NO_ANSWER, "%s", c64swd_error_name(f.link));
    fresh();
    EXPECT(c64swd_flash_begin(&f, &d, program, SWF_CODE_SIZE / 4 + 1), C64SWD_FLASH_PROGRAM);
}

static void test_errors(void) {
    const uint32_t n = 5 * SWF_SECTOR;
    // A buffer that arrives wrong is sent again; three times is an error.
    fresh();
    c64swd_image_t img = of(n);
    EXPECT(begin(), C64SWD_FLASH_OK);
    m.damage = 2;
    EXPECT(c64swd_flash_write(&f, &img), C64SWD_FLASH_OK);
    CHECK(!memcmp(flash, image, n) && m.programs == 5, "written, %u sectors", m.programs);
    m.damage = 3;
    img = of(n);
    EXPECT(c64swd_flash_write(&f, &img), C64SWD_FLASH_CHIP);
    CHECK(f.result == SWF_BAD_CRC && f.addr == SWF_SECTOR, "result %u at 0x%x", f.result, f.addr);
    CHECK(all(0, SWF_SECTOR, 0xFF), "does not start");
    // Flash that cannot be written or erased.
    fresh();
    EXPECT(begin(), C64SWD_FLASH_OK);
    m.bad_sector = 2 * SWF_SECTOR;
    image[2 * SWF_SECTOR + 100] = 0;
    EXPECT(c64swd_flash_write(&f, &img), C64SWD_FLASH_CHIP);
    CHECK(f.result == SWF_NOT_WRITTEN && f.addr == 2 * SWF_SECTOR, "result %u at 0x%x", f.result, f.addr);
    fresh();
    EXPECT(begin(), C64SWD_FLASH_OK);
    m.no_erase = true;
    EXPECT(c64swd_flash_write(&f, &img), C64SWD_FLASH_CHIP);
    CHECK(f.result == SWF_NOT_ERASED && m.programs == 0, "result %u, %u programmed", f.result, m.programs);
    // The card is pulled, the program crashes, or the target goes away: at
    // every one of these the first sector is blank, and a repeat works.
    for (unsigned what = 0; what < 3; what++) {
        fresh();
        img = of(n);
        EXPECT(begin(), C64SWD_FLASH_OK);
        if (what == 0) {
            fail_read_at = 3 * SWF_SECTOR;
            EXPECT(c64swd_flash_write(&f, &img), C64SWD_FLASH_SOURCE);
        } else if (what == 1) {
            m.crash_after = 3;
            EXPECT(c64swd_flash_write(&f, &img), C64SWD_FLASH_PROGRAM);
        } else {
            fail_read_at = 3 * SWF_SECTOR;
            (void)c64swd_flash_write(&f, &img);
            t.present = false;
            EXPECT(c64swd_flash_write(&f, &img), C64SWD_FLASH_LINK);
            t.present = true;
        }
        CHECK(all(0, SWF_SECTOR, 0xFF), "case %u: does not start", what);
        fail_read_at = 0;
        m.crash_after = -1;
        started = false;
        t.rescues = 0;
        target_reset(&t);
        img = of(n);
        EXPECT(begin(), C64SWD_FLASH_OK);
        EXPECT(c64swd_flash_write(&f, &img), C64SWD_FLASH_OK);
        CHECK(!memcmp(flash, image, n), "case %u: the repeat", what);
    }
    // Wrong parity now and then is repeated.
    fresh();
    img = of(n);
    EXPECT(begin(), C64SWD_FLASH_OK);
    t.flip_parity = 2;
    EXPECT(c64swd_flash_write(&f, &img), C64SWD_FLASH_OK);
    CHECK(d.parity_errors == 2 && !memcmp(flash, image, n), "%u parity errors", d.parity_errors);
}

// ---- Power loss (#111) ----

#define BLOCK_START 0xFFFFDED3u
#define CUT_SECTORS 4u

// A block as the SDK makes it: start marker, IMAGE_DEF, last item, link, end marker.
static const uint32_t block[5] = {BLOCK_START, 0x10210142u, 0x000001FFu, 0, 0xAB123579u};

// What the boot ROM looks for in the first 4 KB: such a block. That the rest of
// the firmware is there is not checked.
static bool starts(void) {
    for (unsigned i = 0; i + sizeof(block) <= SWF_SECTOR; i += 4) {
        if (!memcmp(&flash[i], block, sizeof(block))) {
            return true;
        }
    }
    return false;
}

static void power_on(void) {
    dead = started = false;
    cut_at = -1;
    ops = 0;
    t.present = true;
    t.rescues = 0;
    target_reset(&t);
}

// The power goes at every step of a write over an older firmware, and leaves the
// sector or page of that moment in several states. Then the chip may only start
// with the whole old or the whole new firmware, and a second write works.
static void test_power_cut(void) {
    static uint8_t old[CUT_SECTORS * SWF_SECTOR], saved[CUT_SECTORS * SWF_SECTOR];
    const uint32_t n = sizeof(old) - 1000u;
    memcpy(saved, image, sizeof(saved));
    for (unsigned i = 0; i < sizeof(old); i++) {
        old[i] = (uint8_t)(rand() >> 7);
    }
    memcpy(&old[0x124], block, sizeof(block));  // where the SDK has it
    memcpy(&old[0xF00], block, 4);              // the same number in a program's data
    memcpy(&image[0x124], block, sizeof(block));
    memcpy(&image[0xFFC], block, 4);
    unsigned cuts = 0, is_old = 0, is_new = 0, none = 0, bad = 0;
    for (unsigned how = 0; how < TEARS; how++) {
        bool done = false;
        for (long at = 0; !done; at++) {
            fresh();
            power_on();
            memcpy(flash, old, sizeof(old));
            c64swd_image_t img = of(n);
            EXPECT(begin(), C64SWD_FLASH_OK);
            tear = how;
            cut_at = at;
            const c64swd_flash_error_t e = c64swd_flash_write(&f, &img);
            done = !dead;
            CHECK((e == C64SWD_FLASH_OK) == done, "cut at %ld: %s", at, c64swd_flash_error_name(e));
            const bool whole_old = !memcmp(flash, old, sizeof(old)), whole_new = !memcmp(flash, image, n);
            if (!done) {
                cuts++;
                is_old += starts() && whole_old;
                is_new += starts() && whole_new;
                none += !starts();
                if (starts() && !whole_old && !whole_new && bad++ < 5) {
                    printf("    tear %u, cut at %ld: starts with a part of a firmware\n", how, at);
                }
                power_on();
                img = of(n);
                EXPECT(begin(), C64SWD_FLASH_OK);
                EXPECT(c64swd_flash_write(&f, &img), C64SWD_FLASH_OK);
            }
            CHECK(starts() && !memcmp(flash, image, n), "cut at %ld: written at last", at);
        }
    }
    memcpy(image, saved, sizeof(saved));
    printf("%u power cuts: %u old firmware, %u new, %u none\n", cuts, is_old, is_new, none);
    CHECK(bad == 0, "%u cuts left a part of a firmware that starts", bad);
    CHECK(is_old && is_new && none, "the cuts cover all three");
    // 2 markers off, 1 + 4 erases, 4 sectors of 16 pages, 2 markers on.
    CHECK(cuts == TEARS * (2 + 5 + 64 + 2), "%u cuts", cuts);
}

static void test_commands(void) {
    fresh();
    EXPECT(begin(), C64SWD_FLASH_OK);
    static const uint32_t bad[][2] = {{0, 0}, {3, 0}, {SWF_ERASE, 4}, {SWF_WRITE, SWF_FLASH_SIZE}};
    for (unsigned i = 0; i < 4; i++) {
        MAILBOX->command = bad[i][0];
        MAILBOX->addr = bad[i][1];
        MAILBOX->seq++;
        flash_step();
        CHECK(MAILBOX->result == SWF_BAD_COMMAND && MAILBOX->done == MAILBOX->seq, "command %u", i);
    }
    CHECK(m.erases == 0, "nothing erased");
    const uint32_t check[] = {0x34333231u, 0x38373635u};  // "12345678"
    CHECK(swf_crc(check, 2) == 0x9AE0DAAFu, "CRC 0x%08x", swf_crc(check, 2));
}

int main(void) {
    srand(343);
    for (unsigned i = 0; i < sizeof(image); i++) {
        image[i] = (uint8_t)(rand() >> 7);
    }
    test_write();
    test_start();
    test_errors();
    test_power_cut();
    test_commands();
    fresh();
    printf("flash: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
