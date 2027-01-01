// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See media.h.

#include "media.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c64sd_disk.h"
#include "card_model.h"
#include "chips.h"
#include "drive_card.h"
#include "drive_rom.h"
#include "fatfs/ff.h"
#include "firmware_write.h"
#include "kernal.h"
#include "launch.h"
#include "launch_card.h"
#include "launcher.h"
#define PICO_NO_HARDWARE 1  // the program words only
#include "c64tape.pio.h"
#include "pio_sim.h"
#include "rom_write.h"
#include "tape.h"

#define CARD_BLOCKS 8192u  // 4 MB
#define PIO_HZ 150000000u  // the supervisor's clock
#define RING_WORDS 2048u   // C64TAPE_RP2350_RING_WORDS
#define SPINUP_MS 100u     // C64TAPE_SPINUP_MS

static sv_t *sv;

static void die(const char *what) {
    fprintf(stderr, "simulation error in media.c: %s\n", what);
    exit(3);
}

// ---- The card -----------------------------------------------------------------

static uint8_t *card_mem;
static card_model_t card_model;
static c64sd_bus_t model_bus;
static launch_card_t card;

// Formatting and filling it goes straight to its memory.
static bool raw_read(void *ctx, uint32_t lba, uint8_t *buf, uint32_t count) {
    (void)ctx;
    memcpy(buf, card_mem + 512u * lba, 512u * count);
    return lba + count <= CARD_BLOCKS;
}
static bool raw_write(void *ctx, uint32_t lba, const uint8_t *buf, uint32_t count) {
    (void)ctx;
    memcpy(card_mem + 512u * lba, buf, 512u * count);
    return lba + count <= CARD_BLOCKS;
}
static uint32_t raw_blocks(void *ctx) {
    (void)ctx;
    return CARD_BLOCKS;
}

static void put(const char *path, const uint8_t *data, uint32_t len) {
    char dir[64];
    snprintf(dir, sizeof(dir), "%s", path);
    for (char *p = strchr(dir + 1, '/'); p; p = strchr(p + 1, '/')) {
        *p = '\0';
        (void)f_mkdir(dir);  // there already: fine
        *p = '/';
    }
    FIL f;
    UINT n = 0;
    if (f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK || f_write(&f, data, len, &n) != FR_OK || n != len ||
        f_close(&f) != FR_OK) {
        die("cannot fill the card");
    }
}

// The driver's bus: the model, whose time is the computer's time.
static void pass_time(uint64_t before) {
    media_hw_wait_ns(card_model.ns - before);
}
static uint8_t bus_xfer(void *ctx, uint8_t out) {
    const uint64_t t = card_model.ns;
    const uint8_t in = model_bus.xfer(ctx, out);
    pass_time(t);
    return in;
}
static void bus_read(void *ctx, uint8_t *buf, size_t n) {
    const uint64_t t = card_model.ns;
    model_bus.read(ctx, buf, n);
    pass_time(t);
}
static void bus_write(void *ctx, const uint8_t *buf, size_t n) {
    const uint64_t t = card_model.ns;
    model_bus.write(ctx, buf, n);
    pass_time(t);
}
static uint32_t bus_millis(void *ctx) {
    const uint64_t t = card_model.ns;
    const uint32_t ms = model_bus.millis(ctx);
    pass_time(t);
    return ms;
}

static bool in_slot = true;
static bool card_in(void) { return in_slot && card_model.kind != MODEL_NONE; }
void media_card_out(void) {
    in_slot = false;
    card_model.kind = MODEL_NONE;
}
void media_card_out_after(unsigned blocks) { card_model.dies_at = card_model.blocks_written + blocks; }
unsigned media_card_written(void) { return card_model.blocks_written; }
static void keepalive(void) {}

// ---- The Datasette: the deck on the model of its state machine -----------------------
// (c64tape_rp2350.c, which feeds the state machine by DMA, is not in here.)

static struct {
    pio_sim_t sim;
    c64tape_port_t port;
    c64tape_deck_t deck;
    uint32_t ring[RING_WORDS];
    c64tape_mark_t marks[RING_WORDS / 2];
    uint64_t toggles[256];  // of CASS_MOTOR
    uint64_t t0;
    uint32_t written, stopped_played;
    bool running, sense;
} t;
static sv_tape_t tape;

static void t_refill(void *ctx) {
    (void)ctx;
    t.sim.avail = t.written;
}
static void t_run(void) {
    if (!t.running) {
        return;
    }
    const uint64_t until = (uint64_t)((double)(media_hw_ns() - t.t0) * (PIO_HZ / 1e9));
    const bool off = t.sim.ntoggles & 1u;
    if (off == media_hw_motor_on()) {  // a change since the last look
        if (t.sim.ntoggles == sizeof(t.toggles) / sizeof(t.toggles[0])) {
            die("too many changes of the motor");
        }
        t.toggles[t.sim.ntoggles++] = t.sim.cycle;
    }
    (void)sim_run(&t.sim, until);
}
static void t_start(void *ctx) {
    (void)ctx;
    sim_restart(&t.sim);
    t.sim.y = PIO_HZ / 1000u * SPINUP_MS / C64TAPE_PIO_STEP;
    t.sim.ring = t.ring;
    t.sim.mask = RING_WORDS - 1u;
    t.sim.refill = t_refill;
    t.sim.toggles = t.toggles;
    t.sim.ntoggles = 0;
    t.t0 = media_hw_ns();
    t.written = 0;
    t.running = true;
}
static void t_stop(void *ctx) {
    (void)ctx;
    if (t.running) {
        t.stopped_played = t.sim.pulled;
    }
    t.running = false;
    sim_set_pindir(&t.sim, false);
}
static void t_written(void *ctx, uint32_t words) {
    t.written = words;
    if (t.sim.pulled == t.sim.avail) {
        t_refill(ctx);
    }
}
static uint32_t t_given(void *ctx) {
    (void)ctx;
    return t.sim.avail;
}
static uint32_t t_played(void *ctx) {
    (void)ctx;
    return t.running ? t.sim.pulled : t.stopped_played;
}
static bool t_idle(void *ctx) {
    (void)ctx;
    return !t.running || (t.sim.pulled == t.written && t.sim.pc == 0 && !t.sim.pindir);
}
static bool t_sense_low(void *ctx) {
    (void)ctx;
    return t.sense;
}
static void t_sense_drive(void *ctx, bool low) {
    (void)ctx;
    t.sense = low;
}
static bool t_motor_on(void *ctx) {
    (void)ctx;
    return media_hw_motor_on();
}

bool media_cass_rd_low(void) {
    t_run();
    return t.running && t.sim.pindir;
}
bool media_sense_low(void) { return t.sense; }

// A tape as the C64 writes it: a gap, the header, the program.
static void put_tape(const uint8_t *prg, uint32_t len) {
    static uint8_t buf[200000];
    static uint8_t hdr[192];
    const uint16_t start = (uint16_t)(prg[0] | prg[1] << 8);
    kenc_t k = {buf + 20, 0, sizeof(buf) - 20};
    kenc_header(hdr, "TEST", start, (uint16_t)(start + len - 2));
    kenc_block(&k, hdr, 192, 1500);
    kenc_block(&k, prg + 2, len - 2, 1500);
    if (k.len >= k.cap) {
        die("the tape is too long");
    }
    memcpy(buf, "C64-TAPE-RAW", 12);
    buf[12] = 1;
    for (unsigned i = 0; i < 4; i++) {
        buf[16 + i] = (uint8_t)(k.len >> (8 * i));
    }
    put("/TAPES/TEST.TAP", buf, 20 + k.len);
}

// ---- The launcher service (launch_hw.cpp, tape_hw.cpp, supervisor.ino) ---------------------

static launch_t lnch;
static uint32_t presses;

static int link_write(void *ctx, uint8_t addr, const uint8_t *buf, size_t len) {
    (void)ctx;
    return media_hw_i2c(addr, buf, len, NULL, 0);
}
static int link_write_read(void *ctx, uint8_t addr, const uint8_t *w, size_t wlen, uint8_t *r, size_t rlen) {
    (void)ctx;
    return media_hw_i2c(addr, w, wlen, r, rlen);
}
static void link_wait_ms(void *ctx, uint32_t ms) {
    (void)ctx;
    media_hw_wait_ns(1000000ull * ms);
}
static const ul_link_t u1401_link = {link_write, link_write_read, NULL, UL_ADDR, link_wait_ms};

static FRESULT mount(void *ctx) {
    (void)ctx;
    return launch_card_mount(&card);
}
static void card_failed(void *ctx) {
    (void)ctx;
    launch_card_drop(&card);
}
static uint32_t card_generation(void *ctx) {
    (void)ctx;
    return card.generation;
}
static void unmounting(void) { sv_tape_card_gone(&tape); }
static void reset_c64(void *ctx) {
    (void)ctx;
    sv_request_reset(sv);
}
static bool c64_running(void *ctx) {
    (void)ctx;
    return sv_c64_running(sv);
}
static void log_line(void *ctx, const char *line) {
    (void)ctx;
    media_hw_log(line);
}
static const char *tape_insert(void *ctx, const char *path) {
    (void)ctx;
    return sv_tape_insert(&tape, path);
}
static const char *tape_play(void *ctx) {
    (void)ctx;
    return sv_tape_play(&tape);
}

// ---- `roms write` (supervisor.ino) ---------------------------------------------

static rw_t romw;

static void romw_service(void *ctx) {
    (void)ctx;
    sv_request_service(sv);
}
static void romw_restart(void *ctx) {
    (void)ctx;
    sv_request_restart(sv);
}
static rw_service_t romw_state(void *ctx) {
    (void)ctx;
    if (sv->restart_request) {
        return RW_SERVICE_WAIT;
    }
    if (!sv->service) {
        return RW_SERVICE_GONE;
    }
    return sv->state == SV_HELD ? RW_SERVICE_READY : RW_SERVICE_WAIT;
}
static void romw_keepalive(void *ctx) { (void)ctx; }

static void romw_start(void) {
    rw_config_t cfg = {0};
    cfg.link = &u1401_link;
    cfg.mount = mount;
    cfg.card_failed = card_failed;
    cfg.keepalive = romw_keepalive;
    cfg.start_service = romw_service;
    cfg.service = romw_state;
    cfg.restart = romw_restart;
    cfg.log = log_line;
    cfg.lock_ms = 200;
    rw_init(&romw, &cfg);
}
// A console command runs in the supervisor's main loop, which goes on when the
// command is done. Here a transfer of the command takes simulated time, in
// which the machine calls media_loop(): a run would be stepped before it is set
// up.
static bool in_command;

bool media_roms_write(void) {
    in_command = true;
    const bool ok = rw_begin(&romw, "", (uint32_t)(media_hw_ns() / 1000000u));
    in_command = false;
    return ok;
}
const char *media_roms_state(void) { return rw_state_name(&romw); }
const char *media_roms_result(void) { return romw.result; }

// ---- `firmware write` (supervisor.ino) ------------------------------------------

static fw_t fwrite_job;
static bool fw_ready;

static void fwj_start(void *ctx, fw_unit_t unit) {
    (void)ctx;
    static const uint8_t run[FW_UNITS] = {SV_RUN_U1401, SV_RUN_CIA1, SV_RUN_CIA2};
    sv_request_program(sv, run[unit]);
}
static fw_service_t fwj_state(void *ctx) {
    (void)ctx;
    if (sv->restart_request) {
        return FW_SERVICE_WAIT;
    }
    if (!sv->program) {
        return FW_SERVICE_GONE;
    }
    return sv->state == SV_HELD ? FW_SERVICE_READY : FW_SERVICE_WAIT;
}

void media_firmware_init(bool crossed) {
    // The model runs flash.c itself; these words only have to arrive.
    static const uint32_t program[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    fw_config_t cfg = {0};
    for (unsigned i = 0; i < FW_UNITS; i++) {
        chips_pins(crossed && i ? FW_UNITS - i : i, &cfg.pins[i]);
    }
    cfg.program = program;
    cfg.program_words = 8;
    cfg.mount = mount;
    cfg.card_failed = card_failed;
    cfg.keepalive = romw_keepalive;
    cfg.start_service = fwj_start;
    cfg.service = fwj_state;
    cfg.restart = romw_restart;
    cfg.log = log_line;
    cfg.lock_ms = 200;
    fw_init(&fwrite_job, &cfg);
    fw_ready = true;
}
bool media_firmware_write(unsigned unit) {
    return fw_begin(&fwrite_job, (fw_unit_t)unit, "", (uint32_t)(media_hw_ns() / 1000000u));
}
const char *media_firmware_state(void) { return fw_state_name(&fwrite_job); }
const char *media_firmware_result(void) { return fwrite_job.result; }
uint32_t media_firmware_written(void) { return fwrite_job.written; }

static drive_card_t drive_card;
const char *media_drive_disk(void) { return drive_card.image; }
static media_drive_t drive;
void media_set_drive(const media_drive_t *d) { drive = *d; }
static bool emulated(void) { return drive.mode_link && (drive.mode_link()->runs & 1u); }
static void insert_disk(void *ctx, const char *path) {  // lnch_insert_disk()
    (void)ctx;
    drive_card_insert(&drive_card, path);
    drive.insert();
}
static bool swap_disk(void *ctx) {
    (void)ctx;
    return drive.swap();
}
static bool drive_card_in(void *ctx) {
    (void)ctx;
    return card_in();
}
static uint32_t drive_now_ms(void *ctx) {
    (void)ctx;
    return (uint32_t)(media_hw_ns() / 1000000u);
}
static bool drive_may_write(void *ctx) {
    (void)ctx;
    return sv_flash_write_allowed(sv);
}
static const drive_card_hooks_t drive_hooks = {NULL, mount, card_failed, card_generation, drive_card_in,
                                               drive_now_ms, log_line, drive_may_write};
static bool drive_protected(void *ctx) {
    (void)ctx;
    return drive_card_protected(&drive_card);
}
static bool drive_unsaved(void *ctx) {
    (void)ctx;
    return !drive_card_all_saved(&drive_card);
}
const drive_1541_disk_t *media_drive_disk_1541(void) {
    static const drive_1541_disk_t d = {&drive_card, drive_card_sector, drive_card_write_sector, drive_card_sector_error,
                                        drive_protected, drive_unsaved};
    return &d;
}
static drive_mode_t drive_mode;
static bool load_rom(void *ctx) {
    (void)ctx;
    char text[DRIVE_ROM_TEXT];
    in_command = true;
    const drive_rom_t r = drive_rom_load(&drive_hooks, drive.rom_buffer(), text, sizeof(text));
    in_command = false;
    log_line(NULL, text);
    return r == DRIVE_ROM_OK;
}
static bool changes_disk(void *ctx) {
    (void)ctx;
    return drive.changes_disk();
}
static bool disk_answered(void *ctx) {
    (void)ctx;
    return drive.disk_answered();
}
static drive_disk_kind_t disk_kind(void *ctx) {
    (void)ctx;
    return !drive_card.current ? DRIVE_DISK_NONE : drive_card.raw.on ? DRIVE_DISK_1541 : DRIVE_DISK_DOS;
}
static void insert_again(void *ctx, bool emulates) {
    (void)ctx;
    drive_card_insert(&drive_card, drive_card.image);
    (emulates ? drive.insert : drive.change)();
}
static void no_disk(void *ctx) { (void)ctx; }
static void drive_card_start(void) {
    drive_card_init(&drive_card, &drive_hooks, NULL);
    static const drive_mode_hooks_t hooks = {NULL,      load_rom,     changes_disk, disk_answered,
                                             disk_kind, insert_again, no_disk,      log_line};
    if (drive.mode_link) {
        drive_mode_init(&drive_mode, &hooks, drive.mode_link(), true, false);
    }
}
void media_drive_mode(bool emulate) { drive_mode_set(&drive_mode, emulate); }
const char *media_drive_waits(void) { return drive_mode_waiting(&drive_mode); }
void media_drive_image(const char *path) { drive_card_insert(&drive_card, path); }
unsigned media_drive_unsaved(void) { return drive_card_unsaved(&drive_card); }
int media_drive_mount(const dos_request_t *r, bool first, dos_answer_t *a) {
    if (first) {
        drive_card_raw(&drive_card, emulated());
    }
    return drive_card_mount(&drive_card, r, first, a);
}

void media_init(sv_t *s, const media_file_t *files, size_t n, const uint8_t *prg, uint32_t prg_len) {
    sv = s;
    static FATFS fs;
    static BYTE work[FF_MAX_SS * 8];
    static c64sd_blockdev_t dev;
    card_mem = calloc(CARD_BLOCKS, 512);
    dev = (c64sd_blockdev_t){NULL, NULL, raw_read, raw_write, raw_blocks, false};
    c64sd_disk_attach(&dev);
    const MKFS_PARM opt = {FM_FAT, 0, 0, 0, 0};
    if (f_mkfs("", &opt, work, sizeof(work)) != FR_OK || f_mount(&fs, "", 1) != FR_OK) {
        die("cannot make the card's file system");
    }
    for (size_t i = 0; i < n; i++) {
        put(files[i].path, files[i].data, files[i].len);
    }
    if (prg) {
        put_tape(prg, prg_len);
    }
    (void)f_unmount("");

    model_init(&card_model, &model_bus, MODEL_SDHC, CARD_BLOCKS);
    free(card_model.mem);
    card_model.mem = card_mem;
    c64sd_bus_t bus = model_bus;
    bus.xfer = bus_xfer;
    bus.read = bus_read;
    bus.write = bus_write;
    bus.millis = bus_millis;
    launch_card_init(&card, &bus, card_in, keepalive);
    card.unmounting = unmounting;

    sim_init(&t.sim, c64tape_program_instructions, sizeof(c64tape_program_instructions) / 2, c64tape_wrap_target,
             c64tape_wrap, 400000);
    t.port = (c64tape_port_t){NULL,   t_start,     t_stop,        t_written,  t_played,
                              t_idle, t_sense_low, t_sense_drive, t_motor_on, t_given};
    c64tape_config_t tc;
    c64tape_default_config(&tc, PIO_HZ, sv->cfg.standard ? C64TAPE_NTSC_PHI2_HZ : C64TAPE_PAL_PHI2_HZ);
    c64tape_deck_init(&t.deck, &t.port, &tc, t.ring, t.marks, RING_WORDS);
    sv_tape_config_t vc;
    sv_tape_default_config(&vc);
    vc.deck = &t.deck;
    vc.mount = mount;
    vc.card_failed = card_failed;
    vc.c64_running = c64_running;
    vc.log = log_line;
    sv_tape_init(&tape, &vc);

    launch_config_t cfg;
    launch_default_config(&cfg);
    cfg.link = &u1401_link;
    cfg.reset_c64 = reset_c64;
    cfg.c64_running = c64_running;
    cfg.mount = mount;
    cfg.card_failed = card_failed;
    cfg.card_generation = card_generation;
    cfg.log = log_line;
    cfg.launcher = launcher_code;
    cfg.launcher_len = LAUNCHER_SIZE;
    cfg.launcher_load = LAUNCHER_LOAD;
    cfg.tape_insert = tape_insert;
    cfg.tape_play = tape_play;
    cfg.swap_disk = drive.swap ? swap_disk : NULL;
    cfg.insert_disk = drive.insert ? insert_disk : NULL;
    launch_init(&lnch, &cfg);
    presses = sv->presses;
    romw_start();
    drive_card_start();
}

uint32_t media_card_read(const char *path, uint8_t *buf, uint32_t size) {
    static FATFS fs;
    static c64sd_blockdev_t dev;
    dev = (c64sd_blockdev_t){NULL, NULL, raw_read, raw_write, raw_blocks, false};
    (void)f_unmount("");
    c64sd_disk_attach(&dev);
    FIL f;
    UINT n = 0;
    if (f_mount(&fs, "", 1) != FR_OK || f_open(&f, path, FA_READ) != FR_OK || f_read(&f, buf, size, &n) != FR_OK) {
        return 0;
    }
    return n;
}

void media_loop(uint32_t now) {
    if (in_command) {
        return;
    }
    if (sv->presses != presses) {  // c64_step()
        presses = sv->presses;
        launch_user_reset(&lnch);
    }
    if (!sv_c64_running(sv)) {  // c64_step()
        if (sv->state == SV_RUNNING) {
            launch_external_reset(&lnch);
        } else {
            launch_c64_stopped(&lnch);
        }
        sv_tape_c64_stopped(&tape);
    }
    launch_button(&lnch, sv_button_held(sv), sv->cold || !sv_c64_on(sv), now);
    launch_step(&lnch, now);
    launch_card_poll(&card, now);
    rw_step(&romw, now);
    if (fw_ready) {
        fw_step(&fwrite_job, now);
    }
    (void)drive_card_save(&drive_card);
    if (drive.mode_link) {
        drive_mode_step(&drive_mode, now, sv_c64_running(sv));
    }
    sv_tape_poll(&tape);
    if (t.deck.state == C64TAPE_PLAYING && !sv_c64_on(sv)) {
        sv_tape_stop(&tape);
    }
}

bool media_run(const char *path, bool load_only) {
    in_command = true;
    const bool ok = launch_run_path(&lnch, path, NULL, load_only, (uint32_t)(media_hw_ns() / 1000000u));
    in_command = false;
    return ok;
}
const char *media_state(void) { return launch_state_name(lnch.state); }
const char *media_error(void) { return lnch.error_text; }

media_stats_t media_stats(void) {
    return (media_stats_t){lnch.requests,          lnch.runs,         lnch.failures, card_model.violations,
                           (uint32_t)t.sim.nfalls, t.deck.underruns, launcher_code, LAUNCHER_SIZE};
}
