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
// u301.c). Not there yet, as hooks in hw.cpp that return "skipped": the
// controllers' readiness over I2C (#229), the ROM image check (#52), the
// version check (#53). The PAL/NTSC setting from the SD card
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
// disk drive on the serial bus (#99, drive.cpp, on core 1), with the
// commands `drive` (its counters), `drive <4-30>` (device number),
// `drive off` and `drive bench` (timing of its code).
//
// `cold` makes a cold reset (#88). `pal`, `ntsc` and `drive <n>` are kept
// in the settings in flash (#111, settings.c).

#include <Compact64Clock.h>

#include "drive.h"
#include "hw.h"
#include "sv_hw.h"
#include "startup.h"

static sv_t sv;
static sv_settings_t settings;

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
    int slot;
    uint32_t seq;
    hw_settings_info(&slot, &seq);
    hw_printf("status firmware=supervisor state=%s error=%d standard=%s phi0=%lu phi2=%lu "
              "soft_resets=%lu cold_resets=%lu ext_resets=%lu dip_restarts=%u u301=%s boot=%s "
              "settings_slot=%d settings_seq=%lu usb_dropped=%lu t_ms=%lu\n",
              sv_state_name(sv.state), (int)sv.error,
              c64clock_standard_name((c64clock_standard_t)sv.cfg.standard), (unsigned long)sv.phi0_count,
              (unsigned long)sv.phi2_count, (unsigned long)sv.soft_resets, (unsigned long)sv.cold_resets,
              (unsigned long)sv.ext_resets, sv.dip_restarts, sv.u301_loaded ? "loaded" : "not-loaded",
              sv_boot_reason_name(sv.boot_reason), slot, (unsigned long)seq, (unsigned long)hw_usb_dropped(),
              (unsigned long)millis());
    hw_u301_info_t u;
    hw_u301_info(&u);
    hw_printf("status u301 build=%s cdone=%d last=%s load_us=%lu attempts_failed=%u loads=%lu failures=%lu\n",
              u.build_id, u.cdone ? 1 : 0, u.status, (unsigned long)u.load_us, u.attempts_failed,
              (unsigned long)u.loads, (unsigned long)u.failures);
}

// Stores the settings (#111). Writes only when the state machine allows it
// (no rail failing). The virtual drive goes on during the write; a bus
// transfer at that moment pauses for up to the erase time (README, Power
// loss). TODO(#100, #96): once the Datasette and USB mass storage are
// linked in, also wait until they are idle, as their interrupts stop
// during the write.
static void save_settings() {
    const char *why = nullptr;
    if (!sv_flash_write_allowed(&sv)) {
        why = "state-or-power";
    }
    if (!why && hw_settings_save(&settings) < 0) {
        why = "flash-error";
    }
    if (why) {
        hw_printf("ok not-saved=%s\n", why);
    } else {
        hw_printf("ok\n");
    }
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
    } else if (!strcmp(line, "cold")) {
        sv_request_cold_reset(&sv);
        hw_printf("ok\n");
    } else if (!strcmp(line, "restart")) {
        sv_request_restart(&sv);
        hw_printf("ok\n");
    } else if (c64clock_parse_standard(line, &s)) {
        // Takes effect at the next start-up (`restart`).
        sv.cfg.standard = s;
        sv.cfg.phi0_hz = hw_phi0_hz(s);
        hw_set_standard(s);
        settings.standard = (uint8_t)s;
        save_settings();
#if SV_DRIVE
    } else if (!strcmp(line, "drive")) {
        drive_print_status();
    } else if (!strcmp(line, "drive bench")) {
        drive_bench();
    } else if (!strcmp(line, "drive off")) {
        drive_set_device(0);
        settings.drive_device = 0;
        save_settings();
    } else if (!strncmp(line, "drive ", 6)) {
        const int n = atoi(line + 6);
        if (n >= 4 && n <= 30) {
            drive_set_device((uint8_t)n);
            settings.drive_device = (uint8_t)n;
            save_settings();
        } else {
            hw_printf("error drive: device 4 to 30, or off\n");
        }
#endif
    } else {
        hw_printf("error commands: status log reset cold restart pal ntsc" SV_DRIVE_HELP "\n");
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
#if SV_DRIVE
    drive_init(settings.drive_device);  // starts core 1
#endif
    Serial.begin(115200);
    // TODO(#96, #156): a standard set on the SD card comes first.
    configure(settings.standard);
    hw_watch_start(&sv);
    hw_watchdog_start();
}

void loop() {
    hw_watchdog_feed();
    sv_step(&sv);
#if SV_DRIVE
    drive_poll();  // CD: from the C64, on this core (no mounter yet: #96)
    static bool core1_logged;
    if (!core1_logged && hw_core1_faulted()) {
        core1_logged = true;
        sv_hw_log("fault on core 1: the virtual drive stopped");
    }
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
