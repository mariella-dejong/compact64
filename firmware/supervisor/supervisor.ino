// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Firmware of the supervisor U1301 (#46): the start-up sequence of #48, with
// the soft reset of #88, the status LEDs of #55 and the heartbeat of #132.
// The state machine is in startup.c (plain C, host tests in
// tools/supervisor/test), the hardware in hw.cpp. README.md describes the
// states, the timings and the LED patterns.
//
// Not there yet, as hooks in hw.cpp that return "skipped": loading U301
// (#86), the controllers' readiness over I2C (#229), the ROM image check
// (#52), the version check (#53). The PAL/NTSC setting from the SD card
// (#96, #156) is not read yet: the standard is PAL, the default.
//
// The rails are watched from a timer interrupt (sv_watch_tick), so that
// nothing in the main loop can delay switching them off, and the hardware
// watchdog resets the supervisor, which switches the rails off, if the main
// loop stops for HW_WATCHDOG_MS. USB serial output never blocks for long
// (hw_printf).
//
// The launcher service of #97 (launch.c): the reset button held for 2 s,
// or `launch`, loads the 6502 launcher straight into the C64's RAM through
// U1401 and serves its mailbox from the SD card.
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
// (standard for the next start-up), `launch` (start the launcher), `run
// <path>` and `load <path>` (a .prg straight into RAM, run or only
// loaded; `run <image> <file>` for a file in a .d64 or .t64; for a .tap
// the Datasette as from the launcher), `tape <path>` (insert and press
// PLAY), `tape play`, `tape stop`, `tape eject`, `tape status`.
//
// With SV_DRIVE=1 (`build.sh supervisor-drive`) the supervisor is also a
// disk drive on the serial bus (#99, drive.cpp, on core 1), with the
// commands `drive` (its counters), `drive <4-30>` (device number),
// `drive off` and `drive bench` (timing of its code).

#include <Compact64Clock.h>
#include <Compact64Sd.h>

#include "drive.h"
#include "hw.h"
#include "launch.h"
#include "launch_hw.h"
#include "startup.h"
#include "sv_hw.h"
#include "tape_hw.h"

// The 6502 launcher (#97) as a C array, made by firmware/build.sh
// (firmware/launcher/build.py) in the build's output folder.
#if __has_include("launcher.h")
#include "launcher.h"
#else
#error "launcher.h is missing: build with firmware/build.sh supervisor, which makes it (firmware/launcher/README.md)"
#endif
static_assert(LAUNCHER_MB_REQ == LAUNCH_MB_REQ && LAUNCHER_MB_RSP == LAUNCH_MB_RSP &&
                  LAUNCHER_RSP_SIZE == LAUNCH_RSP_SIZE && LAUNCHER_REQ_SIZE == LAUNCH_REQ_SIZE &&
                  LAUNCHER_PAGE_ENTRIES == LAUNCH_PAGE && LAUNCHER_ENTRY_SIZE == LAUNCH_ENTRY_SIZE &&
                  LAUNCHER_TEXT_LEN == LAUNCH_TEXT_LEN && LAUNCHER_NAME_LEN == LAUNCH_NAME_LEN &&
                  LAUNCHER_MB_VERSION == LAUNCH_MB_VERSION,
              "launch.h and mailbox.inc agree");

static sv_t sv;
static launch_t lnch;

static void lnch_reset(void *) {
    sv_request_reset(&sv);
}

static bool lnch_running(void *) {
    return sv.state == SV_RUNNING;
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

static void launch_setup() {
    launch_config_t cfg;
    launch_default_config(&cfg);
    cfg.link = &launch_hw_link;
    cfg.reset_c64 = lnch_reset;
    cfg.c64_running = lnch_running;
    cfg.mount = launch_hw_mount;
    cfg.card_failed = launch_hw_card_failed;
    cfg.card_generation = launch_hw_card_generation;
    cfg.log = lnch_log;
    cfg.keepalive = lnch_keepalive;
    cfg.launcher = launcher_code;
    cfg.launcher_len = LAUNCHER_SIZE;
    cfg.launcher_load = LAUNCHER_LOAD;
    launch_hw_init();
    if (tape_hw_init(launch_hw_mount, launch_hw_card_failed)) {
        tape_hw_set_standard(sv.cfg.standard);
        cfg.tape_insert = lnch_tape_insert;
        cfg.tape_play = lnch_tape_play;
    }
    launch_init(&lnch, &cfg);
}

static void print_launch() {
    hw_printf("launch state=%s path=%s image=%s select=%u runs=%lu failures=%lu requests=%lu card=%s error=\"%s\"\n",
              launch_state_name(lnch.state), lnch.path, lnch.image[0] ? lnch.image : "-", lnch.select,
              (unsigned long)lnch.runs, (unsigned long)lnch.failures, (unsigned long)lnch.requests,
              launch_hw_mounted() ? "mounted" : "-", lnch.error_text);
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
    } else if (sv.state != SV_RUNNING) {
        err = "C64 NOT RUNNING";
    } else if (!strcmp(arg, "play")) {
        err = sv_tape_play(t);
    } else {
        err = sv_tape_insert(t, arg);
        if (!err) {
            err = sv_tape_play(t);
        }
    }
    if (err) {
        hw_printf("error %s\n", err);
    } else {
        hw_printf("ok\n");
    }
}

#if SV_DRIVE
#define SV_DRIVE_HELP " drive"
#else
#define SV_DRIVE_HELP ""
#endif

static void configure(int standard) {
    sv_config_t cfg;
    sv_default_config(&cfg);
    cfg.standard = standard;
    cfg.phi0_hz = hw_phi0_hz(standard);
    hw_set_standard(standard);
    sv_init(&sv, &cfg);
}

static void print_status() {
    hw_printf("status firmware=supervisor state=%s error=%d standard=%s phi0=%lu phi2=%lu "
              "soft_resets=%lu ext_resets=%lu u301=%s usb_dropped=%lu t_ms=%lu\n",
              sv_state_name(sv.state), (int)sv.error, c64clock_standard_name((c64clock_standard_t)sv.cfg.standard),
              (unsigned long)sv.phi0_count, (unsigned long)sv.phi2_count, (unsigned long)sv.soft_resets,
              (unsigned long)sv.ext_resets, sv.u301_loaded ? "loaded" : "not-loaded", (unsigned long)hw_usb_dropped(),
              (unsigned long)millis());
}

static void handle_command(const char *line) {
    c64clock_standard_t s;
    if (!strcmp(line, "status")) {
        print_status();
        print_launch();
        print_tape();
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
        sv_request_reset(&sv);
        hw_printf("ok\n");
    } else if (!strcmp(line, "restart")) {
        sv_request_restart(&sv);
        hw_printf("ok\n");
    } else if (c64clock_parse_standard(line, &s)) {
        // Takes effect at the next start-up (`restart`).
        sv.cfg.standard = s;
        sv.cfg.phi0_hz = hw_phi0_hz(s);
        hw_set_standard(s);
        tape_hw_set_standard(s);
        hw_printf("ok\n");
#if SV_DRIVE
    } else if (!strcmp(line, "drive")) {
        drive_print_status();
    } else if (!strcmp(line, "drive bench")) {
        drive_bench();
    } else if (!strcmp(line, "drive off")) {
        drive_set_device(0);
        hw_printf("ok\n");
    } else if (!strncmp(line, "drive ", 6)) {
        const int n = atoi(line + 6);
        if (n >= 4 && n <= 30) {
            drive_set_device((uint8_t)n);
            hw_printf("ok\n");
        } else {
            hw_printf("error drive: device 4 to 30, or off\n");
        }
#endif
    } else {
        hw_printf("error commands: status log reset restart pal ntsc launch run load tape" SV_DRIVE_HELP "\n");
    }
}

void setup() {
    hw_init();  // first: the safe state
#if SV_DRIVE
    drive_init();  // starts core 1
#endif
    Serial.begin(115200);
    // TODO(#96, #156): the standard from the setting on the SD card.
    configure(C64CLOCK_STANDARD_DEFAULT);
    launch_setup();
    hw_watch_start(&sv);
    hw_watchdog_start();
}

void loop() {
    hw_watchdog_feed();
    sv_step(&sv);
    // #97: the reset button held for 2 s starts the launcher; the press
    // itself is the soft reset of #88.
    const uint32_t now = millis();
    launch_button(&lnch, sv_button_held(&sv), now);
    launch_step(&lnch, now);
    launch_hw_poll(now);
    // #100: the deck reads the card and fills its ring; PLAY comes up when
    // the C64 is switched off or faults (a soft reset keeps it down).
    tape_hw_poll();
    if (tape_hw() && tape_hw()->cfg.deck->state == C64TAPE_PLAYING && !sv_c64_on(&sv)) {
        sv_tape_stop(tape_hw());
    }
#if SV_DRIVE
    drive_poll();  // CD: from the C64, on this core (no mounter yet: #96)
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
