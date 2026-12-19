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
#if defined(ARDUINO_WEACT_RP2350B)
#define BENCH 1
#else
#define BENCH 0
#endif

// The TOD reference (#157): the mains frequency of the region, as on an
// original board, 50 Hz for PAL and 60 Hz for NTSC; the chip divides it by
// 5 or 6, as CRA bit 7 says. PAL until the supervisor gives the standard
// (#156, over the link of #48). 0: edges from the bench pin (GPIO18).
static unsigned tod_hz = BENCH ? 0 : 50;
static repeating_timer_t tod_timer;
static unsigned tod_phase;
static volatile uint64_t tod_last_us;  // when the last edge was given (stats)

// From the crystal, through the microsecond timer, so the edges do not
// drift: each period counts from the time the last one was due. 60 Hz
// takes 16,667, 16,667 and 16,666 us in turn, exactly 50 ms per three.
static bool tod_edge(repeating_timer_t *t) {
    cia_bus_tod_edge();
    tod_last_us = time_us_64();
    if (tod_hz == 60) {
        tod_phase = tod_phase == 2 ? 0 : tod_phase + 1;
        t->delay_us = tod_phase == 2 ? -16666 : -16667;
    }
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
    tod_phase = 0;
    cia_bus_tod_pin = hz == 0;
    if (hz) {
        add_repeating_timer_us(hz == 60 ? -16667 : -20000, tod_edge, nullptr, &tod_timer);
    }
}

static void print_info() {
    Serial.printf("info firmware=%s-%s sys_hz=%lu vreg=%u qmi_m0=0x%08lx model=%s tod=%s%s irq=%s serial=%s\n", board_name,
                  BENCH ? "bench" : "board",
                  (unsigned long)rp2040.f_cpu(), (unsigned)vreg_get_voltage(), (unsigned long)qmi_hw->m[0].timing,
                  model == CIA_MODEL_6526 ? "6526" : "8521", tod_hz ? (tod_hz == 50 ? "50" : "60") : "pin",
                  tod_hz ? "hz" : "", cia_bus_irq_push_pull ? "pp" : "od",
                  cia_bus_serial_push_pull ? "pp" : "od");
}

static void print_stats() {
    cia_bus_poll();
    const uint32_t irqs = save_and_disable_interrupts();  // the count and its time together
    const uint32_t tod_given = cia_bus_tod_given();
    const uint64_t tod_last = tod_last_us;
    restore_interrupts(irqs);
    Serial.printf("stats cycles=%lu resets=%lu overruns=%lu missed=%lu lagging=%lu tod_edges=%lu tod_last_us=%llu\n",
                  (unsigned long)cia_bus_stats.cycles, (unsigned long)cia_bus_stats.resets,
                  (unsigned long)cia_bus_stats.overruns, (unsigned long)cia_bus_stats.missed,
                  (unsigned long)cia_bus_stats.lagging, (unsigned long)tod_given,
                  (unsigned long long)tod_last);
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
#if CIA_BUS_TRACE
    } else if (!strcmp(cmd, "trace")) {
        for (unsigned i = 0; i < CIA_BUS_TRACE_N; i++) {
            const uint32_t *const q = cia_bus_trace[i];
            Serial.printf("tr %lu %lu %08lx %lu %lu %lu %lu\n", (unsigned long)q[0], (unsigned long)q[1],
                          (unsigned long)q[2], (unsigned long)q[3], (unsigned long)q[4], (unsigned long)q[5],
                          (unsigned long)q[6]);
        }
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
        Serial.println("error commands: info stats clear regs tod 50|60|pin irq od|pp serial od|pp sync bypass|normal"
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
