// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of the drive's mode (firmware/supervisor/drive_mode.c, #408): the real core 0
// side and the real inline functions of core 1, with a model of what drive.cpp does
// around them. Commands, ROMs that cannot be read, LOADs, other disks, resets and flash writes come
// at random moments, and core 1 goes on in the middle of whatever core 0 does.
//
//   drive_mode_test [runs [first seed]]

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drive_mode.h"

static int failures, checks;
static uint32_t seed;

#define CHECK(cond, ...)                                       \
    do {                                                       \
        checks++;                                              \
        if (!(cond) && failures++ < 20) {                      \
            printf("  FAIL line %d, run %u: ", __LINE__, seed); \
            printf(__VA_ARGS__);                               \
            printf("\n");                                      \
        }                                                      \
    } while (0)

static uint32_t rng;
static uint32_t rnd(uint32_t n) {
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return (rng >> 4) % n;
}

static uint32_t now_us;
static bool calm;  // the C64 leaves the drive alone

// ---- Shared, as in drive.cpp ----

static drive_mode_link_t link;
static drive_mode_t mode;
enum { ROM_BAD, ROM_GOOD };
static uint8_t rom[4];
static uint32_t insert_seq, insert_taken, swap_seq, swap_taken, mount_seq, mount_done, disk_mode;
static uint32_t image_seq, image_ack;  // drive_set_image(NULL)
static bool mount_posted, changes_disk, flash_hold, flash_held, reset_fell;
static bool mount_swaps;

typedef struct {
    drive_disk_kind_t kind;
    unsigned image;  // which one, 0 for none
} disk_t;
static disk_t card;    // drive_card.current
static disk_t answer;

// ---- Core 1 ----

static enum { DOS, BEGINS, EMULATES, ENDS } core1;
static disk_t in_drive;
static bool file_open, file_writes, bus_busy, motor, stopped, mount_pending, pending_swap;
static unsigned unsaved, lost_sectors, cut_transfers, changes;
static enum { C_NONE, C_OUT, C_OPEN, C_IN, C_START } change;
static uint32_t change_us;
static bool change_swaps;
static drive_mode_quiet_t quiet;
static const disk_t no_disk = {DRIVE_DISK_NONE, 0}, demo = {DRIVE_DISK_DEMO, 0};

static bool rom_ok(void) { return rom[0] == ROM_GOOD && rom[1] == ROM_GOOD && rom[2] == ROM_GOOD && rom[3] == ROM_GOOD; }

static void post(bool swaps) {
    mount_swaps = swaps;
    mount_posted = true;
    mount_seq++;
}

static void dos_step(void) {
    flash_held = flash_hold;
    if (flash_hold) {
        return;
    }
    if (image_seq != image_ack) {
        in_drive = no_disk;
        image_ack = image_seq;
    }
    if (mount_posted && mount_done == mount_seq) {
        in_drive = answer;
        mount_posted = mount_pending = false;
    }
    if (insert_seq != insert_taken && !bus_busy && !mount_pending) {
        mount_pending = true;
        pending_swap = false;
        changes_disk = true;
        insert_taken = insert_seq;
    }
    if (swap_seq != swap_taken && !bus_busy && !mount_pending && !file_open) {
        mount_pending = pending_swap = true;
        changes_disk = true;
        swap_taken = swap_seq;
    }
    if (mount_pending && !mount_posted) {
        in_drive = no_disk;
        post(pending_swap);
    }
    changes_disk = mount_posted || mount_pending;
    if (reset_fell) {
        reset_fell = false;
        bus_busy = file_open = file_writes = false;
        swap_taken = swap_seq;
        return;
    }
    if (calm) {
        bus_busy = file_open = file_writes = false;
    }
    if (drive_mode_wanted(&link)) {
        const drive_waits_t w = mount_pending ? DRIVE_WAITS_DISK : bus_busy ? DRIVE_WAITS_BUS : file_open ? DRIVE_WAITS_FILE : DRIVE_WAITS_NOT;
        link.waits = (uint8_t)w;
        if (w == DRIVE_WAITS_NOT) {
            core1 = BEGINS;
        }
        return;
    }
    if (!calm && rnd(6) == 0) {  // a LOAD or SAVE, or the next part of it
        bus_busy = !bus_busy;
        file_open = bus_busy || rnd(3) != 0;
        file_writes = file_open && rnd(2);
    }
}

static void insert_card(void) { in_drive = answer.kind == DRIVE_DISK_1541 ? answer : no_disk; }

static void change_step(void) {
    const bool answered = mount_posted && mount_done == mount_seq;
    switch (change) {
    case C_NONE:
        if (insert_seq != insert_taken || swap_seq != swap_taken) {
            changes_disk = true;
            change_us = now_us;
            in_drive = no_disk;
            change_swaps = insert_seq == insert_taken;
            if (change_swaps) {
                swap_taken = swap_seq;
            } else {
                insert_taken = insert_seq;
                if (rnd(2)) {
                    post(false);
                    change = C_START;
                    return;
                }
            }
            change = C_OUT;
        }
        break;
    case C_OUT:
        if (now_us - change_us >= 100000) {
            post(change_swaps);
            change = C_OPEN;
        }
        break;
    case C_OPEN:
        if (answered) {
            mount_posted = false;
            change_us = now_us;
            change = C_IN;
        }
        break;
    case C_IN:
        if (now_us - change_us >= 100000) {
            insert_card();
            change = C_NONE;
        }
        break;
    case C_START:
        if (answered) {
            mount_posted = false;
            insert_card();
            change = C_NONE;
        }
        break;
    }
}

static void drive_step(void) {
    flash_held = flash_hold;
    if (flash_hold) {
        return;
    }
    CHECK(rom_ok(), "the 1541 runs without a good ROM");
    if (reset_fell) {
        reset_fell = false;
        stopped = true;
    }
    image_ack = image_seq;
    if (!stopped && !calm && rnd(8) == 0) {
        motor = rnd(3) != 0;
        bus_busy = rnd(2);
        unsaved += motor && in_drive.kind == DRIVE_DISK_1541 && rnd(4) == 0;
    } else if (calm) {
        motor = bus_busy = false;
    }
    change_step();
    changes_disk = change != C_NONE || mount_posted;
    const bool was_busy = (bus_busy || motor) && !stopped;
    if (!drive_mode_unwanted(&link)) {
        quiet.counts = false;
    } else if (drive_mode_may_stop(&link, &quiet, now_us, bus_busy ? 2 : 0, changes_disk, unsaved != 0, motor, stopped)) {
        cut_transfers += was_busy;
        lost_sectors += unsaved;
        core1 = ENDS;
        return;
    }
    if (change != C_START && stopped) {
        stopped = motor = bus_busy = false;
    }
}

static void core1_step(void) {
    now_us += rnd(calm ? 4000 : rnd(20) ? 300 : 300000);
    switch (core1) {
    case DOS:
        dos_step();
        break;
    case BEGINS:
        CHECK(rom_ok(), "the 1541 starts without a good ROM");
        CHECK(!file_writes, "a file was being written");
        in_drive = no_disk;
        stopped = true;
        change = C_NONE;
        quiet.counts = false;
        core1 = EMULATES;
        changes++;
        drive_mode_changed(&link, true);
        break;
    case EMULATES:
        drive_step();
        break;
    case ENDS:
        in_drive = demo;
        bus_busy = motor = false;
        core1 = DOS;
        changes++;
        drive_mode_changed(&link, false);
        break;
    }
}

static void other_core(void) {
    for (uint32_t n = rnd(5); n; n--) {
        core1_step();
    }
}

// ---- Core 0 ----

static unsigned missing;  // an image that the card does not have
static unsigned asked_image, loads, bad_loads, inserts_again, logs_waiting;
static bool reads_ok, card_failed;  // the card gave no disk the last time

static bool load_rom(void *ctx) {
    (void)ctx;
    loads++;
    const bool good = calm ? reads_ok : rnd(3) != 0;
    for (unsigned i = 0; i < 8; i++) {
        CHECK(core1 == DOS && !(link.want & 1u), "the buffer is written while core 1 has it");
        rom[i % 4] = i >= 4 && good ? ROM_GOOD : ROM_BAD;
        other_core();
    }
    bad_loads += !good;
    return good;
}

static bool hook_changes(void *ctx) {
    (void)ctx;
    const bool asked = insert_seq != insert_taken || swap_seq != swap_taken;
    other_core();
    return asked || changes_disk;
}
static bool hook_answered(void *ctx) {
    (void)ctx;
    return disk_mode == link.runs;
}
static drive_disk_kind_t hook_disk(void *ctx) {
    (void)ctx;
    return card.kind;
}
static void insert(unsigned image) {
    asked_image = image;
    other_core();
    insert_seq++;
    other_core();
}
static void hook_insert(void *ctx, bool emulates) {
    (void)ctx, (void)emulates;
    inserts_again++;
    insert(card.image);
}
static void hook_no_disk(void *ctx) {
    (void)ctx;
    image_seq++;
}
static void hook_log(void *ctx, const char *line) {
    (void)ctx;
    logs_waiting += strstr(line, "waits") != NULL;
}

// drive_poll() with the mounter.
static void mounter(void) {
    static uint32_t serving;
    static unsigned left, image;
    static drive_disk_kind_t kind;
    if (mount_seq == mount_done) {
        return;
    }
    if (serving != mount_seq) {
        serving = mount_seq;
        left = rnd(6);
        image = mount_swaps ? 1 + rnd(5) : asked_image;
        kind = link.runs & 1u ? DRIVE_DISK_1541 : DRIVE_DISK_DOS;
    }
    other_core();
    if (left) {
        left--;
        return;
    }
    const uint32_t how = image == missing ? 1 : calm ? 9 : rnd(10);
    card_failed = how <= 2;
    if (how == 0) {
        card = no_disk;  // it broke off in the middle
    } else if (how > 2) {
        card = (disk_t){kind, image};
        unsaved = 0;
    }
    disk_mode = link.runs;
    answer = card;
    mount_done = mount_seq;
}

static void core0_pass(void) {
    mounter();
    if (unsaved && rnd(calm ? 2 : 10) == 0) {
        unsaved--;
    }
    other_core();
    drive_mode_step(&mode, now_us / 1000u, calm || rnd(200) == 0);
    other_core();
}

static void hold_flash(void) {
    flash_hold = true;
    while (!flash_held) {
        core1_step();
    }
    other_core();
    flash_hold = false;
}

static void setup(bool emulate) {
    static const drive_mode_hooks_t hooks = {NULL,      load_rom,    hook_changes, hook_answered,
                                             hook_disk, hook_insert, hook_no_disk, hook_log};
    memset(&link, 0, sizeof(link));
    memset(rom, 0, sizeof(rom));
    insert_seq = insert_taken = swap_seq = swap_taken = mount_done = mount_seq = disk_mode = image_seq = image_ack = 0;
    mount_posted = changes_disk = flash_hold = flash_held = reset_fell = false;
    file_open = file_writes = bus_busy = motor = stopped = mount_pending = false;
    unsaved = 0;
    core1 = DOS;
    change = C_NONE;
    quiet.counts = false;
    card = in_drive = demo;
    calm = false;
    drive_mode_init(&mode, &hooks, &link, true, emulate);
}

// All of it at random, then peace: setting, mode and disk agree.
static void random_run(void) {
    setup(rnd(2));
    for (unsigned n = 20 + rnd(400); n; n--) {
        switch (rnd(24)) {
        case 0:
        case 1:
            drive_mode_set(&mode, true);
            break;
        case 2:
        case 3:
            drive_mode_set(&mode, false);
            break;
        case 4:
            drive_mode_set(&mode, rnd(2));
            drive_mode_set(&mode, rnd(2));
            break;
        case 5:
        case 6:
            insert(1 + rnd(5));
            break;
        case 7:
            if (swap_seq == swap_taken) {
                swap_seq++;
            }
            break;
        case 8:
            reset_fell = true;
            break;
        case 9:
            hold_flash();
            break;
        case 10:  // drive_bench()
            if (drive_mode_free(&link)) {
                memset(rom, ROM_BAD, sizeof(rom));
            }
            break;
        default:
            break;
        }
        core0_pass();
    }
    if (rnd(2)) {
        drive_mode_set(&mode, rnd(2));
    }
    unsigned chosen = 0;  // a disk in the middle of a change: the old one must not come after it
    if (swap_seq == swap_taken && !changes_disk && rnd(2)) {
        for (unsigned n = rnd(4); n; n--) {
            drive_mode_step(&mode, now_us / 1000u, true);
            other_core();
        }
        chosen = swap_seq == swap_taken && !changes_disk ? 6 : 0;
        if (chosen) {
            insert(chosen);
        }
    }
    calm = true;
    reads_ok = rnd(4) != 0;
    for (const uint32_t end = now_us + 5000000u; (int32_t)(end - now_us) > 0;) {
        core0_pass();
    }
    const bool runs = link.runs & 1u;
    CHECK(runs == (mode.setting && !mode.refused), "set %d, refused %d, runs %d", mode.setting, mode.refused, runs);
    CHECK(runs == (core1 == EMULATES), "what core 1 does");
    CHECK(!*drive_mode_waiting(&mode), "it still waits: %s", drive_mode_waiting(&mode));
    const disk_t shown = drive_mode_shows_disk(&mode) ? card : no_disk;
    CHECK(in_drive.kind == shown.kind && in_drive.image == shown.image, "the drive has %u (%u), shown is %u (%u)",
          in_drive.image, in_drive.kind, shown.image, shown.kind);
    CHECK(!chosen || shown.image == chosen, "image %u instead of the one that was chosen", shown.image);
    CHECK(card.image == 0 || card_failed || (card.kind == DRIVE_DISK_1541) == runs, "image %u is for the other drive", card.image);
}

// ---- Cases by hand ----

static void run_for(uint32_t ms) {
    for (const uint32_t end = now_us + 1000u * ms; (int32_t)(end - now_us) > 0;) {
        core0_pass();
    }
}

static void cases(void) {
    calm = true;
    setup(false);
    calm = true;
    reads_ok = true;
    run_for(100);
    CHECK(!loads, "no ROM is read for the DOS");
    insert(3);
    run_for(100);
    drive_mode_set(&mode, true);
    run_for(1000);
    CHECK(core1 == EMULATES && in_drive.image == 3 && in_drive.kind == DRIVE_DISK_1541, "the 1541 with the same disk");

    // Another disk that is not there, during the change: the one from before comes back.
    drive_mode_set(&mode, false);
    run_for(1000);
    CHECK(core1 == DOS && in_drive.image == 3 && in_drive.kind == DRIVE_DISK_DOS, "the DOS with it");
    drive_mode_set(&mode, true);
    while (core1 != EMULATES) {
        drive_mode_step(&mode, now_us / 1000u, true);
        core1_step();
    }
    insert(4);
    missing = 4;
    run_for(1000);
    CHECK(in_drive.image == 3 && in_drive.kind == DRIVE_DISK_1541, "the disk from before: %u", in_drive.image);
    missing = 0;

    // The DOS waits for the motor, and says so once. A reset ends it.
    drive_mode_set(&mode, false);
    logs_waiting = 0;
    calm = false;
    const uint32_t from = now_us;
    while (now_us - from < 15000000u && core1 == EMULATES) {
        motor = true;
        bus_busy = false;
        rng |= 1;
        now_us += 1000;
        quiet.counts = quiet.counts && !stopped;
        link.waits = DRIVE_WAITS_MOTOR;
        CHECK(!drive_mode_may_stop(&link, &quiet, now_us, 0, false, false, true, false), "the motor runs");
        drive_mode_step(&mode, now_us / 1000u, true);
    }
    CHECK(logs_waiting == 1, "told %u times", logs_waiting);
    CHECK(strstr(drive_mode_waiting(&mode), "motor") != NULL, "why: %s", drive_mode_waiting(&mode));
    CHECK(!drive_mode_may_stop(&link, &quiet, now_us, 0, false, true, false, true), "a reset does not lose sectors");
    CHECK(drive_mode_may_stop(&link, &quiet, now_us, 0, false, false, true, true), "a reset ends it");
    drive_mode_set(&mode, false);
    CHECK(logs_waiting == 2, "the command again tells it too");

    // The bus: all lines high for the whole time.
    drive_mode_quiet_t q = {false, 0};
    uint32_t t = 0xFFFFFF00u;
    CHECK(!drive_mode_may_stop(&link, &q, t, 0, false, false, false, false), "not at once");
    CHECK(!drive_mode_may_stop(&link, &q, t + DRIVE_MODE_QUIET_US - 1, 0, false, false, false, false), "nor before the time");
    CHECK(!drive_mode_may_stop(&link, &q, t += DRIVE_MODE_QUIET_US, 2, false, false, false, false), "an edge");
    CHECK(!drive_mode_may_stop(&link, &q, t + DRIVE_MODE_QUIET_US - 1, 0, false, false, false, false), "counts from there");
    CHECK(drive_mode_may_stop(&link, &q, t + DRIVE_MODE_QUIET_US, 0, false, false, false, false), "then it may");

    // Without hardware: said once for each command, no ROM is read.
    setup(true);
    calm = true;
    mode.possible = false;
    loads = 0;
    run_for(500);
    CHECK(mode.refused && !loads && core1 == DOS, "not possible");
}

int main(int argc, char **argv) {
    const unsigned runs = argc > 1 ? (unsigned)atoi(argv[1]) : 20000;
    const unsigned first = argc > 2 ? (unsigned)atoi(argv[2]) : 1;
    rng = 1;
    cases();
    loads = bad_loads = changes = inserts_again = 0;
    for (seed = first; seed < first + runs; seed++) {
        rng = seed * 2654435761u | 1u;
        random_run();
    }
    CHECK(!cut_transfers && !lost_sectors, "%u transfers cut, %u sectors lost", cut_transfers, lost_sectors);
    CHECK(runs < 1000 || (changes > runs && bad_loads > runs / 10 && inserts_again > runs / 10), "too little has happened");
    printf("drive_mode_test: %u runs, %u changes of the mode, %u ROMs read (%u bad), %u disks inserted again; %d checks, "
           "%d failed\n",
           runs, changes, loads, bad_loads, inserts_again, checks, failures);
    return failures ? 1 : 0;
}
