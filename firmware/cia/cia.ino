// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Firmware of the CIA controllers: U1501 (CIA 1, #183) or U1601 (CIA 2,
// #184), chosen with CIA_UNIT (build.sh cia1|cia2). Both run the shared 6526
// model and bus interface of the Compact64Cia library (#182).
//
// This first version is the bench build for #182: it starts at once and
// reports over USB serial. CIA 1 takes the keys of its matrix from there
// too (`keys`), and RESTORE presses (`restore`), until the USB keyboard
// (#12). On the board the controller has no USB serial
// (U1501's USB port is the keyboard host); the link to the supervisor (I2C)
// and the rule that every pin stays released until the rails are up come
// later (#48).
//
// Built for the WeAct board (BOARD=weact), it is set up for the bench: TOD
// edges from the exerciser's pin, ~IRQ, CNT and SP push-pull, as the bench
// has no pull-ups. Built for U1501 or U1601 (BOARD=rp2354b), it makes the
// TOD reference from its crystal and leaves those three lines open drain, as
// the board needs: ~IRQ is shared with the VIC-II and the expansion port.
//
// Core 0: the port pins, the TOD edges and the heartbeat
// (cia_bus_watch_ports()), and serial commands while PHI2 stands still.
// Core 1: the bus loop.

#include <Compact64Bus.h>
#include <Compact64Cia.h>

#include "board.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/qmi.h"
#include "hardware/vreg.h"

C64BUS_CORE_VOLTAGE()

static cia_t __scratch_x("cia") cia;  // core 1's own bank: its instruction fetches do not get in the way
static volatile bool core1_ready = false;
static cia_model_t model = CIA_MODEL_6526;
#if defined(ARDUINO_WEACT_RP2350B)
#define BENCH 1
#else
#define BENCH 0
#endif

// The longest core 0 stays in cia_bus_watch_ports() while PHI2 runs: 1 s on
// the bench, so that it still answers if PHI2 never stops; on the board it
// never leaves. DUT command `watch` sets it, to measure what leaving costs.
static uint32_t watch_run_us = BENCH ? 1000000 : 0;

// The TOD reference (#157): the mains frequency of the region, as on an
// original board, 50 Hz for PAL and 60 Hz for NTSC; the chip divides it by
// 5 or 6, as CRA bit 7 says. PAL until the supervisor gives the standard
// (#156, over the link of #48). 0: edges from the bench pin (GPIO18).
static unsigned tod_hz = BENCH ? 0 : 50;
// From the crystal, through the microsecond timer: cia_bus_watch_ports()
// gives the edges (cia_bus_tod_rate()).

static void start_tod(unsigned hz) {
    tod_hz = hz;
    cia_bus_tod_pin = hz == 0;
    cia_bus_tod_rate(hz);
}

static void print_info() {
    Serial.printf("info firmware=%s-%s sys_hz=%lu vreg=%u qmi_m0=0x%08lx model=%s tod=%s%s irq=%s serial=%s sample=%u\n", board_name,
                  BENCH ? "bench" : "board",
                  (unsigned long)rp2040.f_cpu(), (unsigned)vreg_get_voltage(), (unsigned long)qmi_hw->m[0].timing,
                  model == CIA_MODEL_6526 ? "6526" : "8521", tod_hz ? (tod_hz == 50 ? "50" : "60") : "pin",
                  tod_hz ? "hz" : "", cia_bus_irq_push_pull ? "pp" : "od",
                  cia_bus_serial_push_pull ? "pp" : "od", (unsigned)CIA_BUS_SAMPLE_CLOCKS);
}

static void print_stats() {
    cia_bus_poll();
    const uint32_t irqs = save_and_disable_interrupts();  // the count and its time together
    const uint32_t tod_given = cia_bus_tod_given();
    const uint32_t tod_last = cia_bus_tod_last_us();
    restore_interrupts(irqs);
    Serial.printf("stats cycles=%lu resets=%lu overruns=%lu missed=%lu lagging=%lu early=%lu away=%lu tod_edges=%lu tod_last_us=%lu\n",
                  (unsigned long)cia_bus_stats.cycles, (unsigned long)cia_bus_stats.resets,
                  (unsigned long)cia_bus_stats.overruns, (unsigned long)cia_bus_stats.missed,
                  (unsigned long)cia_bus_stats.lagging, (unsigned long)cia_bus_stats.early,
                  (unsigned long)cia_bus_stats.away, (unsigned long)tod_given,
                  (unsigned long)tod_last);
}

static void handle_command(char *line) {
    char *cmd = strtok(line, " \t");
    char *arg = strtok(nullptr, " \t");
    if (!cmd) {
        return;
    }
    if (!strcmp(cmd, "info")) {
        print_info();
    } else if (!strcmp(cmd, "stats")) {
        print_stats();
    } else if (!strcmp(cmd, "clear")) {
        cia_bus_clear_stats();
        Serial.println("ok");
#if CIA_BUS_TRACE == 1
    } else if (!strcmp(cmd, "trace")) {
        for (unsigned i = 0; i < CIA_BUS_TRACE_N; i++) {
            const uint32_t *const q = cia_bus_trace[i];
            Serial.printf("tr %lu %lu %08lx %lu %lu %lu %lu %lu %lu %lx\n", (unsigned long)q[0],
                          (unsigned long)q[1], (unsigned long)q[2], (unsigned long)q[3], (unsigned long)q[4],
                          (unsigned long)q[5], (unsigned long)q[6], (unsigned long)q[7], (unsigned long)q[8],
                          (unsigned long)q[9]);
        }
        Serial.println("end");
#elif CIA_BUS_TRACE == 2
    } else if (!strcmp(cmd, "trace")) {
        // The light trace (cia_bus.h), since the last `trace`.
        static const char *const how[CIA_TR_BITS] = {"waited", "had_a",  "early", "waited_a", "icr_late",
                                                     "found_a", "cnt",   "flag",  "reload"};
        volatile cia_bus_count_t *const n = &cia_bus_count;
        Serial.printf("trace passes=%lu", (unsigned long)n->passes);
        for (unsigned i = 0; i < CIA_TR_BITS; i++) {
            Serial.printf(" %s=%lu", how[i], (unsigned long)n->how[i]);
        }
        Serial.printf(" ready_min=%lu ready_max=%lu\n", (unsigned long)(n->ready_min == 0xFFFFFFFFu ? 0 : n->ready_min),
                      (unsigned long)n->ready_max);
        Serial.print("trace ready");
        for (unsigned i = 0; i < CIA_BUS_COUNT_BINS; i++) {
            Serial.printf(" %lu", (unsigned long)n->ready_hist[i]);
        }
        Serial.println();
        cia_bus_count_clear();
        Serial.println("end");
#endif
    } else if (!strcmp(cmd, "regs")) {
        uint32_t image[4];
        if (!core1_ready || !cia_bus_image(image)) {
            Serial.println("error no PHI2");
            return;
        }
        Serial.print("regs");
        for (unsigned r = 0; r < 16; r++) {
            Serial.printf(" %02lx", (unsigned long)((image[r >> 2] >> (8 * (r & 3))) & 0xFF));
        }
        Serial.println();
    } else if (!strcmp(cmd, "tod") && arg) {
        const unsigned hz = !strcmp(arg, "pin") ? 0 : strtoul(arg, nullptr, 0);
        if (hz == 0 || hz == 50 || hz == 60) {
            start_tod(hz);
            Serial.println("ok");
        } else {
            Serial.println("error tod 50|60|pin");
        }
    } else if (!strcmp(cmd, "irq") && arg) {
        cia_bus_irq_push_pull = !strcmp(arg, "pp");
        Serial.println("ok");
    } else if (!strcmp(cmd, "serial") && arg) {
        cia_bus_serial_push_pull = !strcmp(arg, "pp");
        Serial.println("ok");
    } else if (!strcmp(cmd, "watch") && arg) {
        // watch RUN_US [POLL_US]: how long core 0 watches the port pins
        // while PHI2 runs before it serves the serial port (0: until PHI2
        // stops), and how often it calls cia_bus_poll() then.
        const char *poll = strtok(nullptr, " \t");
        watch_run_us = strtoul(arg, nullptr, 0);
        if (poll) {
            cia_bus_poll_run_us = strtoul(poll, nullptr, 0);
        }
        Serial.printf("watch run_us=%lu poll_us=%lu\n", (unsigned long)watch_run_us,
                      (unsigned long)cia_bus_poll_run_us);
    } else if (!strcmp(cmd, "sync") && arg) {
        cia_bus_set_sync_bypass(!strcmp(arg, "bypass"));
        Serial.println("ok");
#if CIA_UNIT == 1
    } else if (!strcmp(cmd, "keys")) {
        // The test source of the keyboard matrix until the USB keyboard
        // (#12): 16 hex digits, bit 8 * column + row; without one, the keys
        // as they are.
        if (arg) {
            if (!board_set_keys(strtoull(arg, nullptr, 16))) {
                Serial.println("error the last keys wait for PHI2");
                return;
            }
        }
        Serial.printf("keys %016llx\n", (unsigned long long)board_keys());
    } else if (!strcmp(cmd, "restore")) {
        Serial.println(board_restore() ? "ok" : "error ~NMI low");
#endif
    } else {
        Serial.println("error commands: info stats clear regs tod 50|60|pin irq od|pp serial od|pp watch run_us [poll_us] sync bypass|normal"
#if CIA_UNIT == 1
                       " keys [hex] restore"
#endif
        );
    }
}

void setup() {
    Serial.begin(115200);
    gpio_init(board_heartbeat_gpio);
    gpio_set_dir(board_heartbeat_gpio, GPIO_OUT);
    start_tod(tod_hz);
}

void loop() {
    static char line[96];
    static size_t len = 0;

    if (core1_ready) {
        cia_bus_watch_ports(&board, 100000, watch_run_us);
    }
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

void setup1() {
    cia_bus_irq_push_pull = BENCH;  // the bench has no pull-up on ~IRQ
    cia_bus_serial_push_pull = BENCH;  // nor on CNT and SP
    cia_init(&cia, model);
    board_init();
    cia_bus_init();
    core1_ready = true;
}

void loop1() {
    cia_bus_run(&cia, &board);  // never returns
}
