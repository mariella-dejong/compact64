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
// comes later (#48). Every pin stays released until the rails are up: see
// the driver gate below (#276).
//
// Built for the WeAct board (BOARD=weact), it is set up for the bench: TOD
// edges from the exerciser's pin, ~IRQ, CNT and SP push-pull, as the bench
// has no pull-ups. Built for U1501 or U1601 (BOARD=rp2354b), it makes the
// TOD reference from its crystal and leaves those three lines open drain, as
// the board needs: ~IRQ is shared with the VIC-II and the expansion port.
// The board build also keeps every pin that leads to the C64 undriven until
// PHI2 has run steadily for 50 ms, and again 2 ms after it stops (#276,
// cia_gate.h): the controller runs from +3V3 while the C64 chips may still
// be unpowered. The bench build drives from the start, as its PHI2 stops
// between batches; `gate` shows the gate and can force it on both.
//
// Core 0: the port pins, the TOD edges and the heartbeat
// (cia_bus_watch_ports()), and serial commands while PHI2 stands still.
// Core 1: the bus loop.

#include <Compact64Bus.h>
#include <Compact64Cia.h>

#include "board.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/qmi.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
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
// the bench, so that it still answers if PHI2 never stops; 0, no limit, on
// the board. DUT command `watch` sets it, to measure what leaving costs.
static uint32_t watch_run_us = BENCH ? 1000000 : 0;
// For the gate (below), core 0 does leave this often in the board build, and
// in auto mode on both: to check PHI2's rate, as noise on a floating PHI2 or
// a clock at a wrong rate would otherwise keep it in the watcher, and the
// gate open, for good; and to see a gate_mode that a debug probe wrote.
#define GATE_CHECK_US 1000000u

// The driver gate (#276), at a fixed symbol for a debug probe, as
// u1401_board (#262): `arm-none-eabi-nm cia.ino.elf | grep cia_board` gives
// its address, and OpenOCD's `mdw` reads it while the firmware runs.
// gate_mode: 0 automatic (the board build's default), 1 always open (the
// bench build's), 2 always closed; written by `gate` or the probe. Fields
// are 32-bit words, in this order, so that the offsets stay the same
// (version 1).
typedef struct {
    uint32_t magic;        // +0x00 CIA_BOARD_MAGIC
    uint32_t version;      // +0x04 1
    uint32_t unit;         // +0x08 CIA_UNIT
    uint32_t board_build;  // +0x0C 1 board build, 0 bench build
    uint32_t gate_mode;    // +0x10
    uint32_t gate_open;    // +0x14 1 while the pins may be driven
    uint32_t gate_opens;   // +0x18
    uint32_t gate_closes;  // +0x1C
    uint32_t phi2_per_ms;  // +0x20 PHI2 cycles per ms in the last window
    uint32_t uptime_ms;    // +0x24
} cia_board_state_t;

#define CIA_BOARD_MAGIC 0x41494355u  // "UCIA"
#ifndef CIA_GATE_MODE
#define CIA_GATE_MODE (BENCH ? 1u : 0u)
#endif

volatile cia_board_state_t cia_board = {
    CIA_BOARD_MAGIC, 1, CIA_UNIT, !BENCH, CIA_GATE_MODE, CIA_GATE_MODE == 1, 0, 0, 0, 0,
};

static cia_gate_t gate;
static cia_gate_config_t gate_config;
static uint32_t gate_passes, gate_start_us;

// The pins as the gate wants them: given back (open) or held undriven.
static void set_gate(bool open) {
    cia_bus_hold_lo = board_gate_lo;
    cia_bus_hold_hi = board_gate_hi;
    cia_bus_hold(!open);
    cia_board.gate_open = open;
}

// The mode, or in auto mode the gate's state, to the pins.
static void apply_gate() {
    const uint32_t mode = cia_board.gate_mode;
    const bool want = mode == 1 ? true : mode == 2 ? false : gate.open;
    if (want != (bool)cia_board.gate_open) {
        set_gate(want);
    }
}

// Core 0, after each return of cia_bus_watch_ports(): one window of about
// 1 ms. While PHI2 runs with the gate open, the watcher returns only every
// GATE_CHECK_US; such a long window can close the gate, but not open it.
static void gate_poll() {
    if (time_us_32() - gate_start_us < CIA_GATE_WINDOW_US) {
        return;
    }
    // Together: an interrupt in between would make the rate jump.
    const uint32_t irqs = save_and_disable_interrupts();
    const uint32_t now = time_us_32();
    const uint32_t passes = cia_bus_passes();
    restore_interrupts(irqs);
    const uint32_t elapsed = now - gate_start_us;
    const uint32_t cycles = passes - gate_passes;
    gate_passes = passes;
    gate_start_us = now;
    const bool changed = cia_gate_step(&gate, &gate_config, cycles, elapsed);
    cia_board.phi2_per_ms = gate.rate;
    cia_board.uptime_ms = millis();
    if (changed) {
        cia_board.gate_opens = gate.opens;
        cia_board.gate_closes = gate.closes;
    }
    apply_gate();
}

static void print_gate() {
    static const char *const modes[] = {"auto", "open", "closed"};
    const uint32_t m = cia_board.gate_mode;
    Serial.printf("gate mode=%s open=%lu opens=%lu closes=%lu phi2_per_ms=%lu\n", m < 3 ? modes[m] : "?",
                  (unsigned long)cia_board.gate_open, (unsigned long)cia_board.gate_opens,
                  (unsigned long)cia_board.gate_closes, (unsigned long)cia_board.phi2_per_ms);
}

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
    Serial.printf("stats cycles=%lu resets=%lu overruns=%lu missed=%lu lagging=%lu away=%lu tod_edges=%lu tod_last_us=%lu\n",
                  (unsigned long)cia_bus_stats.cycles, (unsigned long)cia_bus_stats.resets,
                  (unsigned long)cia_bus_stats.overruns, (unsigned long)cia_bus_stats.missed,
                  (unsigned long)cia_bus_stats.lagging, (unsigned long)cia_bus_stats.away, (unsigned long)tod_given,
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
        for (unsigned n = 0; n < CIA_BUS_TRACE_N; n++) {
            const uint32_t *const q = cia_bus_trace[n];
            Serial.printf("tr %lu %lu %lu %08lx\n", (unsigned long)q[0], (unsigned long)q[1], (unsigned long)q[2],
                          (unsigned long)q[3]);
        }
        Serial.println("end");
#elif CIA_BUS_TRACE == 2
    } else if (!strcmp(cmd, "trace")) {
        volatile cia_bus_count_t *const n = &cia_bus_count;
        Serial.printf("count passes=%lu waited=%lu ready_max=%lu ready", (unsigned long)n->passes,
                      (unsigned long)n->waited, (unsigned long)n->ready_max);
        for (unsigned b = 0; b < CIA_BUS_COUNT_BINS; b++) {
            Serial.printf(" %lu", (unsigned long)n->ready[b]);
        }
        Serial.println("\nend");
        memset((void *)n, 0, sizeof(*n));  // between batches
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
    } else if (!strcmp(cmd, "gate")) {
        // gate [auto|open|closed]: the driver gate (#276). On the bench,
        // `closed` checks that the pins are not driven; `auto` stays closed,
        // as PHI2 stops between batches.
        if (arg) {
            if (!strcmp(arg, "auto")) {
                cia_board.gate_mode = 0;
            } else if (!strcmp(arg, "open")) {
                cia_board.gate_mode = 1;
            } else if (!strcmp(arg, "closed")) {
                cia_board.gate_mode = 2;
            }
            if (core1_ready) {  // otherwise once the pins are set up
                apply_gate();
            }
        }
        print_gate();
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
        Serial.println("error commands: info stats clear regs tod 50|60|pin irq od|pp serial od|pp watch run_us [poll_us] gate [auto|open|closed] sync bypass|normal"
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
        // With the gate open in auto mode, the watcher returns soon after
        // PHI2 stops, so that the gate closes in about 2 ms; while the gate
        // is closed, every millisecond, to count PHI2. While PHI2 seems to
        // run, at least every GATE_CHECK_US, in the board build in every
        // mode. The bench build with a forced gate: as before.
        const bool gate_auto = cia_board.gate_mode == 0;
        uint32_t run_us = watch_run_us;
        if (gate_auto || !BENCH) {
            const uint32_t most = !gate_auto || cia_board.gate_open ? GATE_CHECK_US : CIA_GATE_WINDOW_US;
            run_us = run_us && run_us < most ? run_us : most;
        }
        cia_bus_watch_ports(&board, gate_auto ? CIA_GATE_WINDOW_US : 100000, run_us);
        gate_poll();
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
    gate_config = cia_gate_default_config();
    cia_gate_init(&gate);
    if (!cia_board.gate_open) {
        cia_bus_hold_lo = board_gate_lo;  // cia_bus_init() holds them before the state machines start
        cia_bus_hold_hi = board_gate_hi;
    }
    cia_bus_init();
    gate_passes = cia_bus_passes();
    gate_start_us = time_us_32();
    __dmb();  // the gate's state before core 0 sees core1_ready
    core1_ready = true;
}

void loop1() {
    cia_bus_run(&cia, &board);  // never returns
}
