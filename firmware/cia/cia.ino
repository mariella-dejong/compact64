// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Firmware of the CIA controllers: U1501 (CIA 1, #183) or U1601 (CIA 2,
// #184), chosen with CIA_UNIT (build.sh cia1|cia2). Both run the shared 6526
// model and bus interface of the Compact64Cia library (#182).
//
// This first version is the bench build for #182: it starts at once and
// reports over USB serial. On the board the controller has no USB serial
// (U1501's USB port is the keyboard host); the link to the supervisor (I2C)
// and the rule that every pin stays released until the rails are up come
// later (#48).
//
// Core 0: serial commands, the TOD edges, heartbeat. Core 1: the bus loop.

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
static unsigned tod_hz = 0;  // 0: from the bench pin (GPIO18)
static repeating_timer_t tod_timer;

static bool tod_edge(repeating_timer_t *) {
    cia_bus_tod_edges = cia_bus_tod_edges + 1;
    return true;
}

static repeating_timer_t poll_timer;

static bool poll_bus(repeating_timer_t *) {
    if (core1_ready) {
        cia_bus_poll();
    }
    return true;
}

static void start_tod(unsigned hz) {
    cancel_repeating_timer(&tod_timer);
    tod_hz = hz;
    cia_bus_tod_pin = hz == 0;
    if (hz) {
        add_repeating_timer_us(-(int64_t)(1000000 / hz), tod_edge, nullptr, &tod_timer);
    }
}

static void print_info() {
    Serial.printf("info firmware=%s-bench sys_hz=%lu vreg=%u qmi_m0=0x%08lx model=%s tod=%s%s irq=%s\n", board_name,
                  (unsigned long)rp2040.f_cpu(), (unsigned)vreg_get_voltage(), (unsigned long)qmi_hw->m[0].timing,
                  model == CIA_MODEL_6526 ? "6526" : "8521", tod_hz ? (tod_hz == 50 ? "50" : "60") : "pin",
                  tod_hz ? "hz" : "", cia_bus_irq_push_pull ? "pp" : "od");
}

static void print_stats() {
    cia_bus_poll();
    const uint32_t n = cia_bus_stats.cycles;
#if !CIA_BUS_KINDS
    // The rest needs a tuning build (CIA_BUS_KINDS).
    Serial.printf("stats cycles=%lu resets=%lu overruns=%lu missed=%lu lagging=%lu ready_max=%lu\n",
                  (unsigned long)n, (unsigned long)cia_bus_stats.resets, (unsigned long)cia_bus_stats.overruns,
                  (unsigned long)cia_bus_stats.missed, (unsigned long)cia_bus_stats.lagging,
                  (unsigned long)cia_bus_stats.ready_max);
    return;
#endif
    Serial.printf("stats cycles=%lu reads=%lu writes=%lu resets=%lu quiet=%lu overruns=%lu missed=%lu lagging=%lu "
                  "ready_max=%lu ready_avg=%lu loop_max=%lu loop_avg=%lu\n",
                  (unsigned long)n, (unsigned long)cia_bus_stats.reads,
                  (unsigned long)cia_bus_stats.writes, (unsigned long)cia_bus_stats.resets,
                  (unsigned long)cia_bus_stats.quiet, (unsigned long)cia_bus_stats.overruns,
                  (unsigned long)cia_bus_stats.missed, (unsigned long)cia_bus_stats.lagging,
                  (unsigned long)cia_bus_stats.ready_max,
                  (unsigned long)(n ? cia_bus_stats.ready_sum / n : 0),
                  (unsigned long)cia_bus_stats.loop_max,
                  (unsigned long)(n ? cia_bus_stats.loop_sum / n : 0));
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
#if CIA_BUS_KINDS
    } else if (!strcmp(cmd, "kinds")) {
        static const char *const names[CIA_BUS_KINDS_N] = {"idle", "idle_full", "read", "read_full",
                                                            "write", "write_full", "stretch", "medium", "event",
                                                            "lean_write", "timer"};
        for (unsigned k = 0; k < CIA_BUS_KINDS_N; k++) {
            const uint32_t n = cia_bus_stats.kind_n[k];
            Serial.printf("kind %s n=%lu avg=%lu max=%lu\n", names[k], (unsigned long)n,
                          (unsigned long)(n ? cia_bus_stats.kind_sum[k] / n : 0),
                          (unsigned long)cia_bus_stats.kind_max[k]);
        }
        Serial.println("end");
#endif
#if CIA_BUS_LATE
    } else if (!strcmp(cmd, "late")) {
        static const char *const names[16] = {"I", "IF", "R", "RF", "W", "WF", "S", "M", "E", "Wl"};
        for (unsigned i = 0; i < cia_bus_late_n; i++) {
            Serial.print("late");
            for (unsigned k = 0; k < CIA_BUS_LATE_LEN; k++) {
                const uint32_t e = cia_bus_late[i][k];
                const uint32_t e2 = cia_bus_late2[i][k];
                char w[8];
                unsigned wn = 0;
                for (unsigned b = 0; b < 7; b++) {
                    if ((e2 >> 16) & (1u << b)) {
                        w[wn++] = "IPOTFLU"[b];
                    }
                }
                w[wn] = '\0';
                Serial.printf(" %s%s%lx%s:%lu/%lu%s%s", names[e & 15u] ? names[e & 15u] : "?", (e & 0x10u) ? "*" : "",
                              (unsigned long)((e >> 5) & 15u), (e & 0x200u) ? "!" : "", (unsigned long)(e >> 10), (unsigned long)(e2 & 0xFFFFu),
                              wn ? "." : "", w);
            }
            Serial.println();
        }
        Serial.printf("period %lu\n", (unsigned long)cia_bus_period);
        cia_bus_late_n = 0;
        if (arg) {
            cia_bus_late_min = strtoul(arg, nullptr, 0);
        }
        Serial.println("end");
#endif
#if CIA_BUS_TRACE
    } else if (!strcmp(cmd, "trace")) {
        for (unsigned i = 0; i < CIA_BUS_TRACE_N; i++) {
            Serial.printf("tr %lu %lu %08lx\n", (unsigned long)cia_bus_trace[i][0], (unsigned long)cia_bus_trace[i][1],
                          (unsigned long)cia_bus_trace[i][2]);
        }
        Serial.println("end");
#endif
    } else if (!strcmp(cmd, "regs")) {
        // A snapshot taken while core 1 runs: for debugging only.
        Serial.print("regs");
        for (unsigned r = 0; r < 16; r++) {
            Serial.printf(" %02x", cia_peek(&cia, r));
        }
        Serial.printf(" irq=%d\n", cia_irq(&cia));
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
    } else if (!strcmp(cmd, "sync") && arg) {
        cia_bus_set_sync_bypass(!strcmp(arg, "bypass"));
        Serial.println("ok");
    } else {
        Serial.println("error commands: info stats clear regs tod 50|60|pin irq od|pp sync bypass|normal");
    }
}

void setup() {
    Serial.begin(115200);
    gpio_init(board_heartbeat_gpio);
    gpio_set_dir(board_heartbeat_gpio, GPIO_OUT);
    start_tod(tod_hz);
    add_repeating_timer_us(-CIA_BUS_POLL_US, poll_bus, nullptr, &poll_timer);
}

void loop() {
    static char line[96];
    static size_t len = 0;
    static uint32_t last_beat = 0;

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
    if (core1_ready && millis() - last_beat >= 500) {
        last_beat = millis();
        gpio_xor_mask64(1ull << board_heartbeat_gpio);
    }
}

void setup1() {
    cia_bus_irq_push_pull = true;  // bench: no pull-up on ~IRQ
    cia_init(&cia, model);
    board_init();
    cia_bus_init();
    core1_ready = true;
}

void loop1() {
    cia_bus_run(&cia, &board);  // never returns
}
