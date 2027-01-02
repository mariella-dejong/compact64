// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Firmware of the CIA controllers: U1501 (CIA 1, #183) or U1601 (CIA 2,
// #184), chosen with CIA_UNIT (build.sh cia1|cia2). Both run the shared 6526
// model and bus interface of the Compact64Cia library (#182).
//
// This first version is the bench build for #182: it starts at once and
// reports over USB serial (or, built with CIA_USB_HOST for CIA 1, #228,
// over a UART through the exerciser, as the USB port is a host). CIA 1 takes the keys of its matrix from there
// too (`keys`), and RESTORE presses (`restore`), besides the USB keyboard
// (#12, #92). On the board the controller has no USB serial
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
#include <c64fault.h>
#include <c64heartbeat.h>

#include "board.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/qmi.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "hardware/vreg.h"
#include "pico/bootrom.h"
#if CIA_LINK
#include <c64build.h>
#include <c64link.h>
#if !CIA_WATCH_HOOK
#error "CIA_LINK needs CIA_WATCH_HOOK 1 (build.sh sets both)"
#endif
#endif
// The firmware version in the link's VERSION and MINOR registers (#229).
#include <c64fwtag.h>
#include <c64versions.h>
#include "build_check.h"  // no builds that are too slow (#386)
#include "usb_host.h"

#if CIA_USB_HOST
// CIA 1 with the USB host (#228): the USB port is the keyboard's, so the
// bench's console is a UART through the exerciser (its `dut` command), on
// GPIO42 (TX) and GPIO43 (RX), which U1501 leaves free on the board too.
#include "tinyusb.h"  // Adafruit_TinyUSB.h without its header warnings
#define CONSOLE Serial2
#define CONSOLE_TX 42
#define CONSOLE_RX 43
#else
#define CONSOLE Serial
#endif

C64BUS_CORE_VOLTAGE()

// 1: the bench build. It drives pins that the main board drives or pulls up
// itself, so the supervisor refuses it (#386).
#if defined(ARDUINO_WEACT_RP2350B)
#define BENCH 1
#define BUILT_FOR "bench"
#else
#define BENCH 0
#define BUILT_FOR "board"
#endif

// Which controller (#343), board and clock (#386) this image is for.
#if CIA_UNIT == 2
C64FWTAG("cia2", CIA_VERSION_MAJOR, CIA_VERSION_MINOR, BUILT_FOR);
#else
C64FWTAG("cia1", CIA_VERSION_MAJOR, CIA_VERSION_MINOR, BUILT_FOR);
#endif

// A fault of either core: the heartbeat LED steady on (#132). Core 0 alone
// leaves the registers working, but the port pins stand still.
C64_FAULT_HANDLER(board_heartbeat_gpio)

static cia_t __scratch_x("cia") cia;  // core 1's own bank: its instruction fetches do not get in the way
static volatile bool core1_ready = false;
static cia_model_t model = CIA_MODEL_6526;

// The longest core 0 stays in cia_bus_watch_ports() while PHI2 runs: 1 s on
// the bench, so that it still answers if PHI2 never stops; 0, no limit, on
// the board. DUT command `watch` sets it, to measure what leaving costs.
static uint32_t watch_run_us = BENCH ? 1000000 : 0;
// The driver gate (below) makes it shorter: watch_limits() in board_watch.h.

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
    CONSOLE.printf("gate mode=%s open=%lu opens=%lu closes=%lu phi2_per_ms=%lu\n", m < 3 ? modes[m] : "?",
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

// The USB port: the console (serial), or the keyboard's host, on or not yet.
static const char *usb_mode() {
#if CIA_USB_HOST
    return usb_host_running() ? "host" : "host-off";
#else
    return "serial";
#endif
}

#if CIA_LINK
// Settings from the supervisor (#229): the TOD reference follows the video
// standard (#156), except on the bench, whose TOD edges come from its pin.
// The same standard again leaves the reference's phase alone.
static void take_settings(uint8_t v) {
    const unsigned hz = v & LINK_SETTINGS_NTSC ? 60 : 50;
    if (tod_hz && tod_hz != hz) {
        start_tod(hz);
    }
    link_set_status(LINK_STATUS_TAKEN, true);
}

// The link's turn in the port pin watcher, whenever SCL is low or a
// transaction is not over; new settings when one has ended (rare: the port
// pins may wait a few microseconds then).
static bool __attribute__((noinline, section(".scratch_y.watch_hook"))) link_turn() {
    link_service();
    const bool busy = link_busy;
    uint8_t v;
    if (!busy && link_settings(&v)) {
        take_settings(v);
    }
    return busy;
}
#endif

#if CIA_USB_HOST
#include "watch_hook.h"  // here, so that its place in SCRATCH_Y stays
#endif
#include "board_watch.h"

#if CIA_UNIT == 1
// Keys that change while PHI2 runs (#290, `rekey`): every rekey_us, core 0
// sets up the matrix again and hands it to core 1, as for a key pressed or
// released. The keys stay the same, so that the exerciser's model holds.
static uint32_t rekey_us, rekey_last, rekey_count;
#endif

static void print_info() {
    CONSOLE.printf("info firmware=%s-%s sys_hz=%lu vreg=%u qmi_m0=0x%08lx model=%s tod=%s%s irq=%s serial=%s sample=%u usb=%s\n", board_name,
                  BENCH ? "bench" : "board",
                  (unsigned long)rp2040.f_cpu(), (unsigned)vreg_get_voltage(), (unsigned long)qmi_hw->m[0].timing,
                  model == CIA_MODEL_6526 ? "6526" : "8521", tod_hz ? (tod_hz == 50 ? "50" : "60") : "pin",
                  tod_hz ? "hz" : "", cia_bus_irq_push_pull ? "pp" : "od",
                  cia_bus_serial_push_pull ? "pp" : "od", (unsigned)CIA_BUS_SAMPLE_CLOCKS, usb_mode());
}

static void print_stats() {
    cia_bus_poll();
    const uint32_t irqs = save_and_disable_interrupts();  // the count and its time together
    const uint32_t tod_given = cia_bus_tod_given();
    const uint32_t tod_last = cia_bus_tod_last_us();
    restore_interrupts(irqs);
    CONSOLE.printf("stats cycles=%lu resets=%lu overruns=%lu missed=%lu lagging=%lu away=%lu tod_edges=%lu tod_last_us=%lu\n",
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
        CONSOLE.println("ok");
#if CIA_BUS_TRACE == 1
    } else if (!strcmp(cmd, "trace")) {
        for (unsigned n = 0; n < CIA_BUS_TRACE_N; n++) {
            const uint32_t *const q = cia_bus_trace[n];
            CONSOLE.printf("tr %lu %lu %lu %08lx\n", (unsigned long)q[0], (unsigned long)q[1], (unsigned long)q[2],
                          (unsigned long)q[3]);
        }
        CONSOLE.println("end");
#elif CIA_BUS_TRACE == 2
    } else if (!strcmp(cmd, "trace")) {
        volatile cia_bus_count_t *const n = &cia_bus_count;
        CONSOLE.printf("count passes=%lu waited=%lu ready_max=%lu ready", (unsigned long)n->passes,
                      (unsigned long)n->waited, (unsigned long)n->ready_max);
        for (unsigned b = 0; b < CIA_BUS_COUNT_BINS; b++) {
            CONSOLE.printf(" %lu", (unsigned long)n->ready[b]);
        }
        CONSOLE.println("\nend");
        memset((void *)n, 0, sizeof(*n));  // between batches
#endif
    } else if (!strcmp(cmd, "regs")) {
        uint32_t image[4];
        if (!core1_ready || !cia_bus_image(image)) {
            CONSOLE.println("error no PHI2");
            return;
        }
        CONSOLE.print("regs");
        for (unsigned r = 0; r < 16; r++) {
            CONSOLE.printf(" %02lx", (unsigned long)((image[r >> 2] >> (8 * (r & 3))) & 0xFF));
        }
        CONSOLE.println();
    } else if (!strcmp(cmd, "tod") && arg) {
        const unsigned hz = !strcmp(arg, "pin") ? 0 : strtoul(arg, nullptr, 0);
        if (hz == 0 || hz == 50 || hz == 60) {
            start_tod(hz);
            CONSOLE.println("ok");
        } else {
            CONSOLE.println("error tod 50|60|pin");
        }
    } else if (!strcmp(cmd, "irq") && arg) {
        cia_bus_irq_push_pull = !strcmp(arg, "pp");
        CONSOLE.println("ok");
    } else if (!strcmp(cmd, "serial") && arg) {
        cia_bus_serial_push_pull = !strcmp(arg, "pp");
        CONSOLE.println("ok");
    } else if (!strcmp(cmd, "watch") && arg) {
        // watch RUN_US [POLL_US]: how long core 0 watches the port pins
        // while PHI2 runs before it serves the serial port (0: until PHI2
        // stops), and how often it calls cia_bus_poll() then.
        const char *poll = strtok(nullptr, " \t");
        watch_run_us = strtoul(arg, nullptr, 0);
        if (poll) {
            cia_bus_poll_run_us = strtoul(poll, nullptr, 0);
        }
        CONSOLE.printf("watch run_us=%lu poll_us=%lu\n", (unsigned long)watch_run_us,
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
    } else if (!strcmp(cmd, "fault")) {
        // Tests the fault handler: core 0 stops, until RUN goes low.
        CONSOLE.println("ok");
        CONSOLE.flush();
        __builtin_trap();
    } else if (!strcmp(cmd, "bootsel")) {
        // To the USB bootloader, for the next upload: the only way in when
        // the USB port is a host.
        CONSOLE.println("ok");
        CONSOLE.flush();
        delay(10);
        reset_usb_boot(0, 0);
#if CIA_USB_HOST
    } else if (!strcmp(cmd, "usb")) {
        // usb: what the host stack did; usb on: start it; usb poll US: how
        // often the watcher serves it; usb load CLOCKS [EVERY]: a stand-in
        // for a keyboard's work; usb rekey US: sets the matrix up again
        // with the same keys (0: stops); usb report INSTANCE HEX: a boot
        // report as from a keyboard (plugged in with the first one), without
        // the host stack; usb unplug INSTANCE; usb error: a data
        // sequence error in the host stack; usb clear: the counters.
        const char *v1 = strtok(nullptr, " \t");
        if (arg && !strcmp(arg, "on")) {
            usb_host_start();
        } else if (arg && !strcmp(arg, "poll") && v1) {
            cia_bus_hook_us = strtoul(v1, nullptr, 0);
        } else if (arg && !strcmp(arg, "load") && v1) {
            const char *v2 = strtok(nullptr, " \t");
            usb_host_load(strtoul(v1, nullptr, 0), v2 ? strtoul(v2, nullptr, 0) : 1);
        } else if (arg && !strcmp(arg, "rekey") && v1) {
            usb_keys_rekey(strtoul(v1, nullptr, 0));
        } else if (arg && !strcmp(arg, "report") && v1) {
            const char *hex = strtok(nullptr, " \t");
            const unsigned instance = strtoul(v1, nullptr, 0);
            if (!hex || strlen(hex) != 16 || instance >= USB_KEYS_INSTANCES) {
                CONSOLE.println("error usb report INSTANCE and 16 hex digits");
                return;
            }
            if (!usb_keys_plugged(instance)) {
                usb_keys_plug(instance);
            }
            const uint64_t v = strtoull(hex, nullptr, 16);
            uint8_t report[8];
            for (unsigned i = 0; i < 8; i++) {
                report[i] = (uint8_t)(v >> (56 - 8 * i));
            }
            usb_keys_report(instance, report);
            CONSOLE.println("ok");
            return;
        } else if (arg && !strcmp(arg, "unplug") && v1) {
            usb_keys_unplug(strtoul(v1, nullptr, 0));
            CONSOLE.println("ok");
            return;
        } else if (arg && !strcmp(arg, "error")) {
            usb_host_error();
        } else if (arg && !strcmp(arg, "clear")) {
            usb_host_clear();
        } else if (arg && !strcmp(arg, "time")) {
            uint32_t hi;
            const uint32_t lo = usb_host_time(&hi);
            uint32_t t[6];
            usb_host_time_stack(t);
            CONSOLE.printf("usb time hook_min=%lu hook_max=%lu ready=%lu,%lu task=%lu,%lu irq=%lu,%lu\n",
                           (unsigned long)lo, (unsigned long)hi, (unsigned long)t[0], (unsigned long)t[1],
                           (unsigned long)t[2], (unsigned long)t[3], (unsigned long)t[4], (unsigned long)t[5]);
            return;
        } else if (arg) {
            CONSOLE.println("error usb [on|poll US|load CLOCKS [EVERY]|rekey US|report INSTANCE HEX|unplug INSTANCE|error|clear|time]");
            return;
        }
        usb_host_report(CONSOLE);
#endif
#if CIA_LINK
    } else if (!strcmp(cmd, "link")) {
        // link: what the I2C target served; link clear: the counters; link
        // off|on: the watcher stops or starts serving it (for comparisons).
        if (arg && !strcmp(arg, "clear")) {
            link_clear();
        } else if (arg && !strcmp(arg, "off")) {
            cia_bus_watch_fast = nullptr;
        } else if (arg && !strcmp(arg, "on")) {
            cia_bus_watch_fast = link_turn;
        }
        link_stats_t ls;
        link_stats(&ls);
        CONSOLE.printf("link services=%lu reads=%lu writes=%lu stops=%lu aborts=%lu rejected=%lu blocks=%lu\n",
                       (unsigned long)ls.services, (unsigned long)ls.reads, (unsigned long)ls.writes,
                       (unsigned long)ls.stops, (unsigned long)ls.aborts, (unsigned long)ls.rejected,
                       (unsigned long)ls.blocks);
#endif
    } else if (!strcmp(cmd, "sync") && arg) {
        cia_bus_set_sync_bypass(!strcmp(arg, "bypass"));
        CONSOLE.println("ok");
#if CIA_UNIT == 1
    } else if (!strcmp(cmd, "keys")) {
        // A test source of the keyboard matrix: 16 hex digits, bit 8 *
        // column + row; without one, the keys as they are. The next change
        // on a USB keyboard replaces them.
        if (arg) {
            if (!board_set_keys(strtoull(arg, nullptr, 16))) {
                CONSOLE.println("error the last keys wait for PHI2");
                return;
            }
        }
        CONSOLE.printf("keys %016llx\n", (unsigned long long)board_keys());
    } else if (!strcmp(cmd, "rekey")) {
        // rekey US: the matrix again every US microseconds while PHI2 runs;
        // 0 stops it. Core 0 is away from the port pins each time, for as
        // long as it takes to work out the matrix. rekey: how often so far.
        if (arg) {
            rekey_us = strtoul(arg, nullptr, 0);
            rekey_count = 0;
        }
        CONSOLE.printf("rekey us=%lu changes=%lu\n", (unsigned long)rekey_us, (unsigned long)rekey_count);
#if CIA_USB_HOST
    } else if (!strcmp(cmd, "restore") && arg && !strcmp(arg, "key")) {
        // As the key on the USB keyboard: the watcher's hook makes the pulse.
        board_restore_press();
        CONSOLE.println("ok");
#endif
    } else if (!strcmp(cmd, "restore")) {
        CONSOLE.println(board_restore() ? "ok" : "error ~NMI low");
#endif
    } else {
        CONSOLE.println("error commands: info stats clear regs tod 50|60|pin irq od|pp serial od|pp watch run_us [poll_us] gate [auto|open|closed] sync bypass|normal fault bootsel"
#if CIA_USB_HOST
                       " usb [on|poll US|load CLOCKS [EVERY]|rekey US|report INSTANCE HEX|unplug INSTANCE|error|clear|time] restore key"
#endif
#if CIA_LINK
                       " link [clear|off|on]"
#endif
#if CIA_UNIT == 1
                       " keys [hex] rekey [us] restore"
#endif
        );
    }
}

void setup() {
#if CIA_USB_HOST
    CONSOLE.setTX(CONSOLE_TX);
    CONSOLE.setRX(CONSOLE_RX);
#endif
    CONSOLE.begin(115200);
    gpio_init(board_heartbeat_gpio);
    gpio_set_dir(board_heartbeat_gpio, GPIO_OUT);
    start_tod(tod_hz);
#if CIA_LINK
    link_config_t lc = {};
    lc.addr = CIA_UNIT == 1 ? LINK_ADDR_U1501 : LINK_ADDR_U1601;
    lc.unit = CIA_UNIT == 1 ? LINK_UNIT_U1501 : LINK_UNIT_U1601;
    lc.version = CIA_VERSION_MAJOR;
    lc.minor = CIA_VERSION_MINOR;
#if CIA_USB_HOST
    lc.caps = LINK_CAPS_USB_KEYBOARD | LINK_CAPS_HOTKEY;  // the hotkey in EVENTS (launch_hotkey.h)
#endif
    lc.settings = LINK_SETTINGS_NTSC;
    lc.cycles = cia_bus_passes;  // in SCRATCH_Y, as the watcher
    link_start(&lc);
    link_set_build(C64BUILD_SOURCES, C64BUILD_OPTIONS);
    link_set_target(BENCH ? LINK_TARGET_BENCH : LINK_TARGET_BOARD, F_CPU / 1000000);
    cia_bus_fast_low_hi = 1u << (LINK_GPIO_SCL - 32);
    cia_bus_watch_fast = link_turn;
#endif
#if CIA_USB_HOST
    cia_bus_watch_hook = watch_hook;
#endif
}

// The watcher blinks the heartbeat slowly while it runs, and it only comes
// back while PHI2 stands still (or, on the bench, after watch_run_us). Then
// this blinks it fast: waiting for the clocks (#132). The watcher's own
// toggle every 500 ms cuts one of the flashes short; its code stays as it
// is, as its timing counts.
static void waiting_beat() {
    static uint32_t passes, t_beat;
    static bool level;
    const uint32_t p = cia_bus_passes();
    const uint32_t now = millis();
    if (p != passes) {
        passes = p;
        t_beat = now;
    } else if (now - t_beat >= c64_heartbeat_half_ms(true)) {
        t_beat = now;
        level = !level;
        gpio_put(board_heartbeat_gpio, level);
    }
}

void loop() {
    static char line[96];
    static size_t len = 0;

    if (core1_ready) {
#if CIA_LINK
        static bool told = false;
        if (!told) {
            link_set_status(LINK_STATUS_READY, true);
            told = true;
        }
        // The watcher returns when the bus loop makes no more passes.
        if (c64_core1_faulted) {
            link_set_status(LINK_STATUS_READY, false);
        }
#endif
        uint32_t want_us = watch_run_us;
#if CIA_UNIT == 1
        if (rekey_us) {
            want_us = rekey_us;
            if (time_us_32() - rekey_last >= rekey_us && board_set_keys(board_keys())) {
                rekey_last = time_us_32();
                rekey_count++;
            }
        }
#endif
        uint32_t idle_us, run_us;
        watch_limits(cia_board.gate_mode, cia_board.gate_open, want_us, &idle_us, &run_us);
#if CIA_USB_HOST && !BENCH
        board_watch(&board, idle_us, run_us);  // also starts the USB host
#else
        // On the bench `usb on` starts the host: the port is on the PC there.
        cia_bus_watch_ports(&board, idle_us, run_us);
#endif
#if CIA_USB_HOST
        board_restore_finish();  // the watcher may have returned during RESTORE's pulse
#endif
        gate_poll();
        waiting_beat();
    }
#if CIA_USB_HOST
    usb_host_task();
#if BENCH
    // Without a word on the console in the first two minutes (the UART or
    // the exerciser's relay does not work), off to the USB bootloader, so
    // that the bench can upload again without a press of BOOTSEL.
    static bool heard = false;
    if (!heard && millis() > 120000) {
        reset_usb_boot(0, 0);
    }
#endif
#endif
    while (CONSOLE.available()) {
        const int c = CONSOLE.read();
#if CIA_USB_HOST && BENCH
        heard = true;
#endif
        if (c == '\n' || c == '\r') {
            line[len] = '\0';
            if (len) {
                handle_command(line);
            }
            len = 0;
        } else if (len < sizeof(line) - 1 && c >= ' ' && c <= '~') {
            // Printable only: a UART console (CIA_USB_HOST) sees a stray
            // character when the exerciser starts its end.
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
