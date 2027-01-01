// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Firmware of the supervisor U1301 (#46): the start-up sequence of #48, with
// the soft reset of #88, the status LEDs of #55 and the heartbeat of #132.
// The state machine is in startup.c (plain C, host tests in
// tools/supervisor/test), the hardware in hw.cpp. README.md describes the
// states, the timings and the LED patterns.
//
// U301 is loaded at every start-up with the embedded u301.bin (#86, #257,
// u301.c). The video standard comes from the SD card's settings file, or
// else from flash; PAL is the default (#156, video_card.c).
//
// The rails are watched from a timer interrupt (sv_watch_tick), so that
// nothing in the main loop can delay switching them off, and the hardware
// watchdog resets the supervisor, which switches the rails off, if the main
// loop stops for HW_WATCHDOG_MS. USB serial output never blocks for long
// (hw_printf).
//
// The launcher service of #97 (launch.c): the reset button released
// after 2 to 5 s, Alt + F12 on the USB keyboard (U1501's EVENTS on the
// link, #12), or `launch`, loads the 6502 launcher straight into the C64's
// RAM through U1401 and serves its mailbox from the SD card.
//
// The virtual Datasette of #100 (tape.c, tape_hw.cpp): a .tap from the SD
// card played into the cassette port. The launcher's RUN or LOAD on a .tap
// puts it into the deck, resets the C64, types LOAD (and RUN) and presses
// PLAY once BASIC is in LOAD; `tape <path>` puts it in and presses PLAY at
// once, for a C64 that already waits at PRESS PLAY ON TAPE. The tape stops
// (PLAY released) when the C64 is switched off or faults.
//
// USB serial commands: `status`, `log`, `reset` (soft reset), `restart`
// (everything off and start again; also leaves a fault), `pal`, `ntsc`
// (standard for the next start-up, unless the SD card has one), `launch` (start the launcher), `run
// <path>` and `load <path>` (a .prg straight into RAM, run or only
// loaded; `run <image> <file>` for a file in a .d64 or .t64; for a .tap
// the Datasette as from the launcher), `tape <path>` (insert and press
// PLAY), `tape play`, `tape stop`, `tape eject`, `tape status`.
//
// With SV_DRIVE=1 (`build.sh supervisor-drive`) the supervisor is also a
// disk drive on the serial bus (#99, drive.cpp, on core 1), with .d64
// images from the SD card (drive_card.c, `CD:name` from the C64) and the
// commands `drive` (its counters), `drive <4-30>` (device number),
// `drive off`, `drive swap` (the next disk of a game on several disks, as
// Alt + F11 on the USB keyboard) and `drive bench` (timing of its code).
// `drive mode 1541` chooses the emulated 1541 (#408, drive_1541.h), which needs its
// ROM on the card, `drive mode dos` the drive's own DOS. `drive insert <path>`
// puts an image of the card into either.
//
// `roms write [folder]` writes the C64's ROM images from the SD card into
// U1401's EEPROM (#52, rom_write.c), `roms` says how it went.
//
// `usb on` switches the C64 off and offers the SD card to the PC as a USB
// drive (#96, usb_card.h); `usb off` starts the C64 again once the PC has
// ejected it, `usb off force` at once; `usb` shows who has the card.
//
// `cold` makes a cold reset (#88). `pal`, `ntsc` and `drive <n>` are kept
// in the settings in flash (#111, settings.c).
//
// `bringup ...` sets the bring-up options (#256, README.md): skip the PHI0
// or PHI2 check, choose the RUN lines, stop in `held`, and a repeat mode
// for an analog scope. All but the repeat mode are kept in flash.

#include <Compact64Clock.h>
#include <Compact64Sd.h>
#include <Compact64SdUsb.h>

#if SV_DRIVE
#include <c64bus_clock.h>
#endif

#include "drive.h"
#include "drive_card.h"
#include "drive_rom.h"
#include "firmware_write.h"
#include "hw.h"
#include "launch.h"
#include "launch_hw.h"
#include "rom_write.h"
#include "sd_hw.h"
#include "startup.h"
#include "sv_hw.h"
#include "swd_hw.h"
#include "tape_hw.h"
#include "usb_card.h"
#include "video_card.h"

// The 6502 launcher (#97) as a C array, made by firmware/build.sh
// (firmware/launcher/build.py) in the build's output folder.
#if __has_include("launcher.h")
#include "launcher.h"
#include "swd_flash.h"
#else
#error "launcher.h is missing: build with firmware/build.sh supervisor, which makes it (firmware/launcher/README.md)"
#endif
static_assert(LAUNCHER_MB_REQ == LAUNCH_MB_REQ && LAUNCHER_MB_RSP == LAUNCH_MB_RSP &&
                  LAUNCHER_RSP_SIZE == LAUNCH_RSP_SIZE && LAUNCHER_REQ_SIZE == LAUNCH_REQ_SIZE &&
                  LAUNCHER_PAGE_ENTRIES == LAUNCH_PAGE && LAUNCHER_ENTRY_SIZE == LAUNCH_ENTRY_SIZE &&
                  LAUNCHER_TEXT_LEN == LAUNCH_TEXT_LEN && LAUNCHER_NAME_LEN == LAUNCH_NAME_LEN &&
                  LAUNCHER_MB_VERSION == LAUNCH_MB_VERSION,
              "launch.h and mailbox.inc agree");

#if SV_DRIVE
// Above 150 MHz, which the emulated 1541 needs: 1.20 V, and the flash at 100 MHz or less.
C64BUS_CORE_VOLTAGE()
#endif

static sv_t sv;
static sv_settings_t settings;
static launch_t lnch;

// One step of the state machine. While ~RESET is low, the launcher service
// and the Datasette are told, so that they leave the C64 that starts again
// alone; also when the user port, the serial bus or a cartridge pulls it low,
// in `running` (#336), or has done so since the last step (#373).
static void c64_step() {
    static uint32_t presses;
    sv_step(&sv);
    if (sv.presses != presses) {
        presses = sv.presses;
        launch_user_reset(&lnch);
    }
    if (sv_c64_running(&sv)) {
        return;
    }
    if (sv.state == SV_RUNNING) {
        launch_external_reset(&lnch);
    } else {
        launch_c64_stopped(&lnch);
    }
    tape_hw_c64_stopped();
}

// While the SD card is waited for, up to 1 s when it starts: the watchdog,
// and the state machine while the C64 runs, so that the reset button and
// the checks go on. (Start-up steps may take longer than the card's
// timeouts, so they wait.) sv_step() itself never uses the card. A reset
// can begin and end in here.
static void sd_service() {
    hw_watchdog_feed();
    if (sv_c64_on(&sv)) {
        c64_step();
    }
}

// The video standard of a start-up (#156): the SD card's settings file comes
// first, then the setting in flash (`pal`, `ntsc`; PAL unless set).
static_assert((int)C64SET_PAL == (int)C64CLOCK_PAL && (int)C64SET_NTSC == (int)C64CLOCK_NTSC,
              "c64set.h and c64clock.h agree");
static video_card_result_t video_source = VIDEO_CARD_NONE;

void sv_hw_standard(int *standard, uint32_t *phi0_hz) {
    static const video_card_t card = {nullptr, sd_hw_mount, sd_hw_card_failed, 200};
    c64set_video_t v = (c64set_video_t)settings.standard;
    hw_watchdog_feed();
    video_source = video_card_read(&card, &v);
    hw_watchdog_feed();
    *standard = v;
    *phi0_hz = hw_phi0_hz(v);
    hw_set_standard(v);
    tape_hw_set_standard(v);
    char line[96];
    snprintf(line, sizeof(line), "video standard=%s %s%s", c64clock_standard_name((c64clock_standard_t)v),
             video_source == VIDEO_CARD_SET ? "" : "from flash: ", video_card_text(video_source));
    sv_hw_log(line);
}

static rw_t romw;        // `roms write` (#52), see romw_setup()
static fw_t fwrite_job;  // `firmware write` (#343)

// The SD card as a USB drive (#96).
static usb_card_t usb_card;

static void usb_setup() {  // after Serial.begin()
    c64msc_hooks_t hooks = {};
    c64msc_usb_hooks(&hooks);
    usb_card_init(&usb_card, sd_hw_card(), &hooks, sv_hw_log);
    c64msc_usb_config_t cfg;
    c64msc_usb_default_config(&cfg);
    if (!c64msc_usb_begin(&usb_card.msc, &cfg)) {
        sv_hw_log("usb: no USB drive");
    }
}

#if SV_DRIVE
static bool drive_saving();  // below, with drive_card
#endif

static void usb_step() {
#if SV_DRIVE
    const bool saving = drive_busy() || drive_saving();  // a SAVE comes to its end first
#else
    const bool saving = false;
#endif
    usb_card_step(&usb_card, sv.state == SV_OFF && !sv_start_waiting(&sv) && !saving, c64msc_usb_attached());
    sv_keep_off(&sv, usb_card_keeps_off(&usb_card));
}

static void handle_usb(const char *arg) {
    if (!*arg) {
        const c64msc_t *m = &usb_card.msc;
        hw_printf("usb state=%s card=%s attached=%d start_waits=%d eject_on_pc=%d read=%lu written=%lu errors=%lu "
                  "lost=%lu\n",
                  sv.state == SV_OFF ? "on" : "off", m->owner == C64MSC_USB ? "pc" : "firmware",
                  c64msc_usb_attached() ? 1 : 0, sv_start_waiting(&sv) ? 1 : 0, usb_card_pc_holds(&usb_card) ? 1 : 0,
                  (unsigned long)m->blocks_read, (unsigned long)m->blocks_written, (unsigned long)m->errors,
                  (unsigned long)m->lost_writes);
    } else if (!strcmp(arg, "on") && (rw_busy(&romw) || fw_busy(&fwrite_job))) {
        hw_printf("error busy: %s write\n", rw_busy(&romw) ? "roms" : "firmware");  // it needs the rails
    } else if (!strcmp(arg, "on")) {
        sv_request_off(&sv);
        hw_printf("ok\n");
    } else if (!strcmp(arg, "off") || !strcmp(arg, "off force")) {
        if (sv.state != SV_OFF) {
            hw_printf("error not on\n");
            return;
        }
        sv_request_restart(&sv);
        if (arg[3]) {
            usb_card_force(&usb_card);
        }
        hw_printf("ok\n");
    } else {
        hw_printf("error usage: usb [on | off [force]]\n");
    }
}

static void lnch_reset(void *) {
    sv_request_reset(&sv);
}

static bool lnch_running(void *) {
    return sv_c64_running(&sv);
}

static void lnch_log(void *, const char *line) {
    sv_hw_log(line);
}

static void lnch_keepalive(void *) {
    hw_watchdog_feed();
}

static const char *lnch_tape_insert(void *, const char *path) {
    return sv_tape_insert(tape_hw(), path);
}

static const char *lnch_tape_play(void *) {
    return sv_tape_play(tape_hw());
}

#if SV_DRIVE
static bool lnch_swap_disk(void *) {
    return drive_swap();
}

static void lnch_insert_disk(void *, const char *path);  // below, with drive_card
#endif

static void launch_setup() {
    launch_config_t cfg;
    launch_default_config(&cfg);
    cfg.link = &launch_hw_link;
    cfg.reset_c64 = lnch_reset;
    cfg.c64_running = lnch_running;
    cfg.mount = sd_hw_mount;
    cfg.card_failed = sd_hw_card_failed;
    cfg.card_generation = sd_hw_card_generation;
    cfg.log = lnch_log;
    cfg.keepalive = lnch_keepalive;
    cfg.launcher = launcher_code;
    cfg.launcher_len = LAUNCHER_SIZE;
    cfg.launcher_load = LAUNCHER_LOAD;
    if (tape_hw_init(sd_hw_mount, sd_hw_card_failed, lnch_running)) {
        sd_hw_on_unmount(tape_hw_card_gone);  // its image stays open on the card
        tape_hw_set_standard(sv.cfg.standard);
        cfg.tape_insert = lnch_tape_insert;
        cfg.tape_play = lnch_tape_play;
    }
#if SV_DRIVE
    cfg.swap_disk = lnch_swap_disk;
    cfg.insert_disk = lnch_insert_disk;
#endif
    launch_init(&lnch, &cfg);
}

// `roms write` (#52, rom_write.h).
static void romw_service(void *) {
    sv_request_service(&sv);
}

static void romw_restart(void *) {
    sv_request_restart(&sv);
}

static rw_service_t romw_state(void *) {
    if (sv.restart_request) {
        return RW_SERVICE_WAIT;
    }
    if (!sv.service) {  // a fault, or another restart
        return RW_SERVICE_GONE;
    }
    return sv.state == SV_HELD ? RW_SERVICE_READY : RW_SERVICE_WAIT;
}

static void romw_setup() {
    rw_config_t cfg = {};
    cfg.link = &launch_hw_link;
    cfg.mount = sd_hw_mount;
    cfg.card_failed = sd_hw_card_failed;
    cfg.keepalive = lnch_keepalive;
    cfg.start_service = romw_service;
    cfg.service = romw_state;
    cfg.restart = romw_restart;
    cfg.log = lnch_log;
    cfg.lock_ms = 200;  // well below the watchdog's time
    rw_init(&romw, &cfg);
}

// `roms`: how the last write went. `roms write [folder]`: the ROM images from
// the SD card into U1401's EEPROM. It switches the C64 off and on again.
static void handle_roms(const char *arg) {
    if (!*arg) {
        hw_printf("roms state=%s result=\"%s\"\n", rw_state_name(&romw), romw.result);
    } else if (strcmp(arg, "write") && strncmp(arg, "write ", 6)) {
        hw_printf("error usage: roms [write [folder]]\n");
    } else if (rw_busy(&romw) || fw_busy(&fwrite_job) || (lnch.state != LAUNCH_IDLE && lnch.state != LAUNCH_SERVE)) {
        hw_printf("error busy\n");
    } else if (sv.cfg.repeat_on_ms) {
        hw_printf("error the repeat mode is on (bringup off)\n");
    } else if (rw_begin(&romw, arg[5] ? arg + 6 : "", millis())) {
        hw_printf("ok\n");
    } else {
        hw_printf("error %s\n", romw.result);
    }
}

// `firmware write` (#343, firmware_write.h).
static void fwj_start(void *, fw_unit_t unit) {
    static const uint8_t run[FW_UNITS] = {SV_RUN_U1401, SV_RUN_CIA1, SV_RUN_CIA2};
    sv_request_program(&sv, run[unit]);
}

static fw_service_t fwj_state(void *) {
    if (sv.restart_request) {
        return FW_SERVICE_WAIT;
    }
    if (!sv.program) {  // a fault, or another restart
        return FW_SERVICE_GONE;
    }
    return sv.state == SV_HELD ? FW_SERVICE_READY : FW_SERVICE_WAIT;
}

static void firmware_setup() {
    fw_config_t cfg = {};
    swd_hw_pins(cfg.pins);
    cfg.program = swd_flash_program;
    cfg.program_words = SWD_FLASH_WORDS;
    cfg.mount = sd_hw_mount;
    cfg.card_failed = sd_hw_card_failed;
    cfg.keepalive = lnch_keepalive;
    cfg.start_service = fwj_start;
    cfg.service = fwj_state;
    cfg.restart = romw_restart;
    cfg.log = lnch_log;
    cfg.lock_ms = 200;  // well below the watchdog's time
    fw_init(&fwrite_job, &cfg);
}

// `firmware`: how the last write went. `firmware write <unit> [file]`: a
// controller's firmware from the SD card. It switches the C64 off and on again.
static void handle_firmware(const char *arg) {
    fw_unit_t unit;
    const char *name = arg + 6;
    const size_t len = !strncmp(arg, "write ", 6) ? strcspn(name, " ") : 0;
    if (!*arg) {
        hw_printf("firmware state=%s written=%lu size=%lu result=\"%s\"\n", fw_state_name(&fwrite_job),
                  (unsigned long)fwrite_job.written, (unsigned long)fwrite_job.size, fwrite_job.result);
    } else if (!len || !fw_parse_unit(name, len, &unit)) {
        hw_printf("error usage: firmware [write u1401|cia1|cia2 [file]]\n");
    } else if (fw_busy(&fwrite_job) || rw_busy(&romw) || (lnch.state != LAUNCH_IDLE && lnch.state != LAUNCH_SERVE)) {
        hw_printf("error busy\n");
    } else if (sv.cfg.repeat_on_ms) {
        hw_printf("error the repeat mode is on (bringup off)\n");
    } else if (fw_begin(&fwrite_job, unit, name[len] ? name + len + 1 : "", millis())) {
        hw_printf("ok\n");
    } else {
        hw_printf("error %s\n", fwrite_job.result);
    }
}

static void print_launch() {
    hw_printf("launch state=%s path=%s image=%s select=%u runs=%lu failures=%lu requests=%lu card=%s "
              "usb_hotkeys=%lu keys_errors=%lu error=\"%s\"\n",
              launch_state_name(lnch.state), lnch.path, lnch.image[0] ? lnch.image : "-", lnch.select,
              (unsigned long)lnch.runs, (unsigned long)lnch.failures, (unsigned long)lnch.requests,
              sd_hw_mounted() ? "mounted" : "-", (unsigned long)lnch.usb_hotkeys,
              (unsigned long)lnch.keys_errors, lnch.error_text);
}

// `run <path>` or `run <image> <file>` (also `load`): the file straight
// into RAM (#97). The file in an image is the rest of the line.
static void run_command(const char *args, bool load_only) {
    static char path[LAUNCH_PATH_MAX];
    snprintf(path, sizeof(path), "%s", args);
    const char *inner = launch_split_image(path);
    if (launch_run_path(&lnch, path, inner, load_only, millis())) {
        hw_printf("ok\n");
    } else {
        hw_printf("error %s\n", lnch.error_text[0] ? lnch.error_text : "busy");
    }
}

static void print_tape() {
    if (!tape_hw()) {
        hw_printf("tape state=none\n");
        return;
    }
    char line[400];
    sv_tape_status_line(tape_hw(), line, sizeof(line));
    hw_printf("%s\n", line);
}

// `tape <path>|play|stop|eject|status` (#100).
static void tape_command(const char *arg) {
    sv_tape_t *t = tape_hw();
    if (!t) {
        hw_printf("error no Datasette\n");
        return;
    }
    const char *err = nullptr;
    if (!strcmp(arg, "status")) {
        print_tape();
        return;
    } else if (!strcmp(arg, "stop")) {
        sv_tape_stop(t);
    } else if (!strcmp(arg, "eject")) {
        if (!sv_tape_eject(t)) {
            err = "CARD BUSY";
        }
    } else if (!sv_c64_running(&sv)) {
        err = "C64 NOT RUNNING";
    } else if (!strcmp(arg, "play")) {
        err = sv_tape_play(t);
    } else {
        err = sv_tape_insert_play(t, arg);
    }
    if (err) {
        hw_printf("error %s\n", err);
    } else {
        hw_printf("ok\n");
    }
}

#if SV_DRIVE
#define SV_DRIVE_HELP " drive"

// The drive's disks, from the SD card.
static drive_card_t drive_card;

static_assert(DRIVE_CARD_BUSY == DRIVE_MOUNT_BUSY, "drive_card.h and drive.h agree");

static int drive_card_step(const dos_request_t *r, bool first, dos_answer_t *a) {
    if (first) {
        drive_card_raw(&drive_card, drive_runs_1541());
    }
    return drive_card_mount(&drive_card, r, first, a);
}

static void lnch_insert_disk(void *, const char *path) {
    drive_card_insert(&drive_card, path);
    drive_insert();
}

static uint32_t drive_card_now(void *) {
    return millis();
}

// As for the settings in flash: nothing is written while a rail drops.
static bool drive_may_write(void *) {
    return sv_flash_write_allowed(&sv);
}

static const drive_card_hooks_t drive_hooks = {nullptr,       sd_hw_mount,    sd_hw_card_failed, sd_hw_card_generation,
                                               sd_hw_card_in, drive_card_now, lnch_log, drive_may_write};

// Sectors from the emulated 1541 are on their way to the card (#408).
static bool drive_saving() {
    return drive_card_busy(&drive_card);
}

// Core 1's side of the card, for the emulated 1541.
static bool __not_in_flash_func(drive_protected)(void *) {
    return drive_card_protected(&drive_card);
}

static bool __not_in_flash_func(drive_unsaved)(void *) {
    return !drive_card_all_saved(&drive_card);
}

static const drive_1541_disk_t drive_disk = {&drive_card,           drive_card_sector, drive_card_write_sector,
                                             drive_card_sector_error, drive_protected,   drive_unsaved};

// The drive with its own DOS or the emulated 1541 (#408), as the setting says:
// drive_mode.h. The 1541 needs its ROM from the card.
static drive_mode_t drive_mode;

static bool drive_load_rom(void *) {
    char rom[DRIVE_ROM_TEXT];
    char line[DRIVE_ROM_TEXT + 80];
    const drive_rom_t r = drive_rom_load(&drive_hooks, drive_rom_buffer(), rom, sizeof(rom));
    snprintf(line, sizeof(line), "drive mode 1541: %s", rom);
    sv_hw_log(line);
    return r == DRIVE_ROM_OK;
}

static drive_disk_kind_t drive_disk_kind(void *) {
    return drive_card.current == nullptr                ? DRIVE_DISK_NONE
           : drive_card.current != &drive_card.loaded ? DRIVE_DISK_DEMO
           : drive_card.raw.on                         ? DRIVE_DISK_1541
                                                        : DRIVE_DISK_DOS;
}

static void drive_insert_again(void *, bool emulates) {
    drive_card_insert(&drive_card, drive_card.image);
    if (emulates) {
        drive_insert();  // in reset until it is in
    } else {
        drive_change();
    }
}

static void drive_no_disk(void *) {
    (void)drive_set_image(nullptr, 20);
}

static void drive_number_report() {
    const unsigned n = drive_1541_number(settings.drive_device);
    if (drive_runs_1541() && n != settings.drive_device) {
        char line[80];
        snprintf(line, sizeof(line), "drive mode 1541: its number is %u, as it can only be 8 to 11, not %u", n,
                 (unsigned)settings.drive_device);
        sv_hw_log(line);
    }
}

static void drive_mode_log(void *, const char *line) {
    sv_hw_log(line);
    if (!strcmp(line, "drive mode 1541: on")) {
        drive_number_report();
    }
}

static const drive_mode_hooks_t drive_mode_hooks = {
    nullptr,
    drive_load_rom,
    [](void *) { return drive_changes_disk(); },
    [](void *) { return drive_disk_answered(); },
    drive_disk_kind,
    drive_insert_again,
    drive_no_disk,
    drive_mode_log,
};

static void drive_setup() {
    drive_card_init(&drive_card, &drive_hooks, drive_demo_image());
    drive_set_mounter(drive_card_step);
    drive_set_1541(&drive_disk);
    drive_mode_init(&drive_mode, &drive_mode_hooks, drive_mode_link(), drive_has_1541(), settings.drive_mode != 0);
    drive_init(settings.drive_device);  // starts core 1
}

// The emulated 1541 still has to end its work: a flash write would stop it in the
// middle of a transfer.
static bool drive_mode_ends() {
    return drive_runs_1541() && *drive_mode_waiting(&drive_mode);
}

static void print_drive_card() {
    const char *const waits = drive_mode_waiting(&drive_mode);
    hw_printf("drive disk=%s folder=%s/ card=%s runs=%s set=%s unsaved=%u%s%s\n",
              !drive_mode_shows_disk(&drive_mode)          ? "none"
              : drive_card.current == &drive_card.loaded ? drive_card.image
                                                           : "demo",
              drive_card.folder, sd_hw_mounted() ? "mounted" : "-", drive_runs_1541() ? "1541" : "dos",
              settings.drive_mode ? "1541" : "dos", drive_card_unsaved(&drive_card), *waits ? " waits: " : "", waits);
}
#else
#define SV_DRIVE_HELP ""
static bool drive_mode_ends() {
    return false;
}
#endif

static void save_settings();

static void configure(int standard) {
    sv_config_t cfg;
    sv_default_config(&cfg);
    cfg.standard = standard;
    cfg.phi0_hz = hw_phi0_hz(standard);
    cfg.skip_phi0 = (settings.bringup_skip & 1) != 0;
    cfg.skip_phi2 = (settings.bringup_skip & 2) != 0;
    cfg.run_mask = settings.bringup_run & SV_RUN_ALL;
    cfg.hold = settings.bringup_hold != 0;
    cfg.stubs = settings.bringup_stubs != 0;
    hw_set_standard(standard);
    sv_init(&sv, &cfg);
}

// The bring-up options as one line, for `bringup` and `status`.
static void print_bringup() {
    const sv_config_t *c = &sv.cfg;
    char run[20] = "";
    if (c->run_mask == 0) {
        strcpy(run, "none");
    } else {
        if (c->run_mask & SV_RUN_U1401) {
            strcat(run, ",u1401");
        }
        if (c->run_mask & SV_RUN_CIA1) {
            strcat(run, ",cia1");
        }
        if (c->run_mask & SV_RUN_CIA2) {
            strcat(run, ",cia2");
        }
    }
    char repeat[24] = "off";
    if (c->repeat_on_ms) {
        snprintf(repeat, sizeof(repeat), "%lu/%lu", (unsigned long)c->repeat_on_ms, (unsigned long)c->repeat_off_ms);
    }
    hw_printf("bringup phi0=%s phi2=%s run=%s stubs=%s hold=%s repeat=%s repeats=%lu\n", c->skip_phi0 ? "skip" : "check",
              c->skip_phi2 ? "skip" : "check", run[0] == ',' ? run + 1 : run, c->stubs ? "on" : "off",
              c->hold ? "on" : "off", repeat, (unsigned long)sv.repeats);
}

// The options other than the repeat mode, into the stored settings.
static void bringup_to_settings() {
    settings.bringup_skip = (uint8_t)((sv.cfg.skip_phi0 ? 1 : 0) | (sv.cfg.skip_phi2 ? 2 : 0));
    settings.bringup_run = sv.cfg.run_mask;
    settings.bringup_hold = sv.cfg.hold ? 1 : 0;
    settings.bringup_stubs = sv.cfg.stubs ? 1 : 0;
}

static bool parse_run(const char *arg, uint8_t *mask) {
    if (!strcmp(arg, "all")) {
        *mask = SV_RUN_ALL;
        return true;
    }
    if (!strcmp(arg, "none")) {
        *mask = 0;
        return true;
    }
    uint8_t m = 0;
    char buf[24];
    strncpy(buf, arg, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    for (char *p = strtok(buf, ","); p; p = strtok(nullptr, ",")) {
        if (!strcmp(p, "u1401")) {
            m |= SV_RUN_U1401;
        } else if (!strcmp(p, "cia1")) {
            m |= SV_RUN_CIA1;
        } else if (!strcmp(p, "cia2")) {
            m |= SV_RUN_CIA2;
        } else {
            return false;
        }
    }
    *mask = m;
    return m != 0;
}

// `controllers [<list>|clear]`: the checks of the start-up over the I2C link, at
// any time and whatever the RUN lines are, for the bench: there, the
// start-up does not get this far without the clock synthesizer and rails.
static void handle_controllers(const char *arg) {
    uint8_t run;
    if (!strcmp(arg, "clear")) {
        if (sv.state == SV_HELD || sv.state == SV_FAULT) {
            hw_clear_ram_now(sv.cfg.clear_ram_timeout_ms);
        } else {
            hw_printf("error only in held or fault; use cold\n");
        }
        return;
    }
    if (!parse_run(arg, &run) || run == 0) {
        hw_printf("error usage: controllers [u1401,cia1,cia2|clear]\n");
        return;
    }
    hw_ask_controllers(run, sv.cfg.stubs);
}

// `bringup` and its options (#256). The state machine reads them as it
// goes: from the next start-up on (`restart`), or for the rest of the one
// in progress if it has not passed that step yet. The repeat mode acts at
// once.
static void handle_bringup(const char *arg) {
    sv_config_t *c = &sv.cfg;
    if (!*arg) {
        print_bringup();
        return;
    }
    if (!strcmp(arg, "repeat off")) {
        c->repeat_on_ms = 0;
        hw_printf("ok\n");
        return;
    }
    if (!strncmp(arg, "repeat ", 7)) {
        char *end;
        const unsigned long on = strtoul(arg + 7, &end, 10);
        const unsigned long off = strtoul(end, &end, 10);
        if (*end || on < 20 || on > 60000 || off < 100 || off > 60000) {
            hw_printf("error bringup repeat <on_ms 20-60000> <off_ms 100-60000>, or off\n");
            return;
        }
        if (rw_busy(&romw) || fw_busy(&fwrite_job)) {
            hw_printf("error busy\n");  // it would cut the power during the write
            return;
        }
        c->repeat_off_ms = off;
        c->repeat_on_ms = on;  // last: sv_step() acts on it
        sv.repeats = 0;
        hw_printf("ok\n");  // not stored
        return;
    }
    if (!strcmp(arg, "off")) {
        c->skip_phi0 = c->skip_phi2 = c->hold = c->stubs = false;
        c->run_mask = SV_RUN_ALL;
        c->repeat_on_ms = 0;
    } else if (!strcmp(arg, "phi0 skip") || !strcmp(arg, "phi0 check")) {
        c->skip_phi0 = arg[5] == 's';
    } else if (!strcmp(arg, "phi2 skip") || !strcmp(arg, "phi2 check")) {
        c->skip_phi2 = arg[5] == 's';
    } else if (!strcmp(arg, "stubs on") || !strcmp(arg, "stubs off")) {
        c->stubs = arg[7] == 'n';
    } else if (!strcmp(arg, "hold on") || !strcmp(arg, "hold off")) {
        c->hold = arg[6] == 'n';
    } else if (!strncmp(arg, "run ", 4)) {
        uint8_t m;
        if (!parse_run(arg + 4, &m)) {
            hw_printf("error bringup run all|none|<u1401,cia1,cia2>\n");
            return;
        }
        c->run_mask = m;
    } else {
        hw_printf("error bringup [off | phi0 skip|check | phi2 skip|check | run <lines> | stubs on|off | hold on|off | "
                  "repeat <on_ms> <off_ms>|off]\n");
        return;
    }
    bringup_to_settings();
    save_settings();
}

static void print_status() {
    int slot;
    uint32_t seq;
    hw_settings_info(&slot, &seq);
    hw_printf("status firmware=supervisor state=%s error=%d standard=%s standard_from=%s standard_flash=%s phi0=%lu phi2=%lu "
              "soft_resets=%lu cold_resets=%lu ext_resets=%lu dip_restarts=%u u301=%s boot=%s "
              "settings_slot=%d settings_seq=%lu usb_dropped=%lu t_ms=%lu\n",
              sv_state_name(sv.state), (int)sv.error,
              c64clock_standard_name((c64clock_standard_t)sv.cfg.standard),
              video_source == VIDEO_CARD_SET ? "card" : "flash",
              c64clock_standard_name((c64clock_standard_t)settings.standard), (unsigned long)sv.phi0_count,
              (unsigned long)sv.phi2_count, (unsigned long)sv.soft_resets, (unsigned long)sv.cold_resets,
              (unsigned long)sv.ext_resets, sv.dip_restarts, sv.u301_loaded ? "loaded" : "not-loaded",
              sv_boot_reason_name(sv.boot_reason), slot, (unsigned long)seq, (unsigned long)hw_usb_dropped(),
              (unsigned long)millis());
    hw_u301_info_t u;
    hw_u301_info(&u);
    hw_printf("status u301 build=%s cdone=%d last=%s load_us=%lu attempts_failed=%u loads=%lu failures=%lu\n",
              u.build_id, u.cdone ? 1 : 0, u.status, (unsigned long)u.load_us, u.attempts_failed,
              (unsigned long)u.loads, (unsigned long)u.failures);
    if (sv_bringup_active(&sv.cfg)) {
        print_bringup();  // a reminder that the start-up is not the normal one
    }
}

// Stores the settings (#111). Writes only when the state machine allows it
// (no rail failing) and the Datasette plays on by itself meanwhile (#100).
// The virtual drive goes on during the write; a bus transfer at that moment
// pauses for up to the erase time (README, Power loss), and so does the USB
// drive (#96).
// A change that could not be written in the state, power or tape of the
// moment (the repeat mode of #256 never reaches `running`, `held` or `fault`
// with a short on time; a turbo tape never leaves enough time) is written
// later, from loop(), once the same rules allow it.
static bool settings_pending = false;

static void save_settings() {
    if (!sv_flash_write_allowed(&sv)) {
        settings_pending = true;
        hw_printf("ok later=state-or-power\n");
        return;
    }
    if (!tape_hw_flash_ok(SV_TAPE_ERASE_US)) {
        settings_pending = true;
        hw_printf("ok later=tape\n");
        return;
    }
    if (drive_mode_ends()) {
        settings_pending = true;
        hw_printf("ok later=drive\n");
        return;
    }
    settings_pending = false;
    if (hw_settings_save(&settings) < 0) {
        hw_printf("ok not-saved=flash-error\n");
    } else {
        hw_printf("ok\n");
    }
}

static void save_settings_pending() {
    if (settings_pending && !drive_mode_ends() && sv_flash_write_allowed(&sv) && tape_hw_flash_ok(SV_TAPE_ERASE_US)) {
        settings_pending = false;
        sv_hw_log(hw_settings_save(&settings) < 0 ? "settings not saved: flash error" : "settings saved");
    }
}

static void handle_command(const char *line) {
    c64clock_standard_t s;
    if (!strcmp(line, "status")) {
        print_status();
        print_launch();
        print_tape();
    } else if (!strcmp(line, "roms") || !strncmp(line, "roms ", 5)) {
        handle_roms(line[4] ? line + 5 : "");
    } else if (!strcmp(line, "firmware") || !strncmp(line, "firmware ", 9)) {
        handle_firmware(line[8] ? line + 9 : "");
    } else if ((rw_busy(&romw) || fw_busy(&fwrite_job)) &&
               (!strcmp(line, "launch") || !strncmp(line, "run ", 4) || !strncmp(line, "load ", 5))) {
        hw_printf("error busy: roms or firmware write\n");  // the staging buffer in U1401, or no U1401
    } else if (!strcmp(line, "launch")) {
        if (launch_start_launcher(&lnch, millis())) {
            hw_printf("ok\n");
        } else {
            hw_printf("error %s\n", lnch.error_text[0] ? lnch.error_text : "busy");
        }
    } else if (!strncmp(line, "run ", 4)) {
        run_command(line + 4, false);
    } else if (!strncmp(line, "load ", 5)) {
        run_command(line + 5, true);
    } else if (!strncmp(line, "tape ", 5)) {
        tape_command(line + 5);
    } else if (!strcmp(line, "log")) {
        hw_print_log();
        hw_printf("end\n");
    } else if (!strcmp(line, "reset")) {
        launch_user_reset(&lnch);
        sv_request_reset(&sv);
        hw_printf("ok\n");
    } else if (!strcmp(line, "cold")) {
        launch_user_reset(&lnch);
        sv_request_cold_reset(&sv);
        hw_printf("ok\n");
    } else if (!strcmp(line, "restart")) {
        sv_request_restart(&sv);
        hw_printf("ok\n");
    } else if (!strcmp(line, "controllers") || !strncmp(line, "controllers ", 12)) {
        handle_controllers(line[11] ? line + 12 : "all");
    } else if (!strcmp(line, "usb") || !strncmp(line, "usb ", 4)) {
        handle_usb(line[3] ? line + 4 : "");
    } else if (!strcmp(line, "bringup") || !strncmp(line, "bringup ", 8)) {
        handle_bringup(line[7] ? line + 8 : "");
    } else if (c64clock_parse_standard(line, &s)) {
        // Takes effect at the next start-up (`restart`), if the SD card has
        // no setting (sv_hw_standard()).
        settings.standard = (uint8_t)s;
        save_settings();
#if SV_DRIVE
    } else if (!strcmp(line, "drive")) {
        drive_print_status();
        print_drive_card();
    } else if (!strcmp(line, "drive swap")) {
        if (drive_swap()) {
            hw_printf("ok\n");  // the event line tells which disk it is
        } else {
            hw_printf("error drive: the last swap still waits for a file to be closed\n");
        }
    } else if (!strcmp(line, "drive bench")) {
        drive_bench();
    } else if (!strncmp(line, "drive insert ", 13)) {
        drive_card_insert(&drive_card, line + 13);
        drive_change();
        hw_printf("ok\n");  // the event line tells how it went
    } else if (!strcmp(line, "drive mode dos") || !strcmp(line, "drive mode 1541")) {
        const bool emulate = line[11] == '1';
        settings.drive_mode = emulate;
        drive_mode_set(&drive_mode, emulate);
        save_settings();  // the event lines tell what comes of the mode
    } else if (!strcmp(line, "drive off")) {
        drive_set_device(0);
        settings.drive_device = 0;
        save_settings();
    } else if (!strncmp(line, "drive ", 6)) {
        const int n = atoi(line + 6);
        if (n >= 4 && n <= 30) {
            drive_set_device((uint8_t)n);
            settings.drive_device = (uint8_t)n;
            drive_number_report();
            save_settings();
        } else {
            hw_printf("error drive: device 4 to 30, off, insert <path>, swap, bench, mode dos or mode 1541\n");
        }
#endif
    } else {
        hw_printf("error commands: status log reset cold restart pal ntsc launch run load tape roms usb controllers firmware bringup" SV_DRIVE_HELP "\n");
    }
}

void setup() {
    hw_init();  // first: the safe state
    // #111: the newest good copy of the settings, or the defaults. Every
    // start-up runs the full sequence, whatever ended the last one.
    hw_settings_load(&settings);
    if (settings.standard > 1) {
        settings.standard = C64CLOCK_STANDARD_DEFAULT;
    }
    if (settings.drive_device != 0 && (settings.drive_device < 4 || settings.drive_device > 30)) {
        settings.drive_device = 8;
    }
    settings.drive_mode = settings.drive_mode == 1;
    settings.bringup_skip &= 3;
    settings.bringup_run &= SV_RUN_ALL;
    settings.bringup_hold = settings.bringup_hold == 1;
    settings.bringup_stubs = settings.bringup_stubs == 1;
    sd_hw_init(sd_service);  // before core 1 starts
#if SV_DRIVE
    drive_setup();  // starts core 1, with the device number from the settings
#endif
    Serial.begin(115200);
    usb_setup();
    // Each start-up asks sv_hw_standard(): the SD card's setting comes first.
    configure(settings.standard);
    launch_setup();
    romw_setup();
    firmware_setup();
    hw_watch_start(&sv);
    hw_watchdog_start();
}

void loop() {
    hw_watchdog_feed();
    c64_step();
    save_settings_pending();
    // #97: a press of the reset button of 2 s or more starts the launcher
    // when it is released; the press itself is the soft reset of #88. Held
    // for 5 s it becomes a cold reset instead.
    const uint32_t now = millis();
    launch_button(&lnch, sv_button_held(&sv), sv.cold || !sv_c64_on(&sv), now);
    launch_step(&lnch, now);
    usb_step();
    sd_hw_poll(now);
    rw_step(&romw, now);
    fw_step(&fwrite_job, now);
    // #100: the deck reads the card and fills its ring; PLAY comes up when
    // the C64 is switched off or faults (a soft reset keeps it down).
    tape_hw_poll();
    if (tape_hw() && tape_hw()->cfg.deck->state == C64TAPE_PLAYING && !sv_c64_on(&sv)) {
        sv_tape_stop(tape_hw());
    }
#if SV_DRIVE
    drive_poll();  // CD: from the C64, on this core
    (void)drive_card_save(&drive_card);  // the sectors that the emulated 1541 wrote
    drive_mode_step(&drive_mode, now, sv_c64_running(&sv));
    static bool core1_logged;
    if (!core1_logged && hw_core1_faulted()) {
        core1_logged = true;
        sv_hw_log("fault on core 1: the virtual drive stopped");
    }
#endif

    static char line[300];
    static size_t len = 0;
    while (Serial.available()) {
        const int c = Serial.read();
        if (c == '\n' || c == '\r') {
            line[len] = '\0';
            if (len) {
                handle_command(line);
            }
            len = 0;
        } else if (len < sizeof(line) - 1) {
            line[len++] = (char)c;
        }
    }
}
