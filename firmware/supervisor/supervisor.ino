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
// USB serial commands: `status`, `log`, `reset` (soft reset), `restart`
// (everything off and start again; also leaves a fault), `pal`, `ntsc`
// (standard for the next start-up).
//
// With SV_DRIVE=1 (`build.sh supervisor-drive`) the supervisor is also a
// disk drive on the serial bus (#99, drive.cpp, on core 1), with .d64
// images from the SD card (drive_card.c, `CD:name` from the C64) and the
// commands `drive` (its counters), `drive <4-30>` (device number),
// `drive off` and `drive bench` (timing of its code).

#include <Compact64Clock.h>
#include <Compact64Sd.h>

#include "drive.h"
#include "drive_card.h"
#include "hw.h"
#include "sd_hw.h"
#include "startup.h"

static sv_t sv;

#if SV_DRIVE
#define SV_DRIVE_HELP " drive"

// The drive's disks, from the SD card.
static drive_card_t drive_card;

static_assert(DRIVE_CARD_BUSY == DRIVE_MOUNT_BUSY, "drive_card.h and drive.h agree");

static int drive_card_step(const char *name, bool first, const vd_image_t **img) {
    return drive_card_mount(&drive_card, name, first, img);
}

static uint32_t drive_card_now(void *) {
    return millis();
}

// While the SD card is waited for, up to 1 s when it starts: the watchdog,
// and the state machine while the C64 runs, so that the reset button and
// the checks go on. (Start-up steps may take longer than the card's
// timeouts, so they wait.) sv_step() itself never uses the card.
static void sd_service() {
    hw_watchdog_feed();
    if (sv.state == SV_RUNNING || sv.state == SV_SOFT_RESET) {
        sv_step(&sv);
    }
}

static void drive_setup() {
    static const drive_card_hooks_t hooks = {nullptr,       sd_hw_mount,    sd_hw_card_failed,
                                             sd_hw_card_generation, sd_hw_card_in, drive_card_now};
    sd_hw_init(sd_service);
    drive_card_init(&drive_card, &hooks, drive_demo_image());
    drive_set_mounter(drive_card_step);
    drive_init();  // starts core 1
}

static void print_drive_card() {
    hw_printf("drive disk=%s folder=%s/ card=%s\n",
              drive_card.current == nullptr                ? "none"
              : drive_card.current == &drive_card.loaded ? drive_card.image
                                                           : "demo",
              drive_card.folder, sd_hw_mounted() ? "mounted" : "-");
}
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
        hw_printf("ok\n");
#if SV_DRIVE
    } else if (!strcmp(line, "drive")) {
        drive_print_status();
        print_drive_card();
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
        hw_printf("error commands: status log reset restart pal ntsc" SV_DRIVE_HELP "\n");
    }
}

void setup() {
    hw_init();  // first: the safe state
#if SV_DRIVE
    drive_setup();
#endif
    Serial.begin(115200);
    // TODO(#96, #156): the standard from the setting on the SD card.
    configure(C64CLOCK_STANDARD_DEFAULT);
    hw_watch_start(&sv);
    hw_watchdog_start();
}

void loop() {
    hw_watchdog_feed();
    sv_step(&sv);
#if SV_DRIVE
    sd_hw_poll(millis());
    drive_poll();  // CD: from the C64, on this core
#endif

    static char line[32];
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
