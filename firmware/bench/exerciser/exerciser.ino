// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Bus exerciser for the bench tests: U1401 (#159), where it plays the 6510,
// the VIC-II and the CPLD towards the RAM and ROM controller, and the CIA
// controllers (#182, `mode cia`), where it plays the 6510 towards a CIA and
// checks it against its own 6526 model, and the iCE40 that replaces the PLA
// (U301, #225, `mode u301`) on its test board (u301.h). Every jumper runs
// from GPIOn to GPIOn. Line commands over USB serial; tools/bench/bench.py
// drives them.

#include <Compact64Bus.h>

#include "engine.h"
#include "gen.h"
#include "hardware/i2c.h"
#include "hardware/pio.h"
#include "u301.h"
#include "hardware/sync.h"
#include "hardware/vreg.h"

C64BUS_CORE_VOLTAGE()

// The console of a board under test whose USB port is not free (CIA 1
// with the USB host, #228): a UART on GPIO42 (from the DUT) and GPIO43 (to
// it), on PIO2, in CIA mode only (in U1401 mode GPIO42 and GPIO43 are the
// release check's sense inputs). Started by the first `dut` command.
#define DUT_CON_RX 42
#define DUT_CON_TX 43
static SerialPIO dut_con(DUT_CON_TX, DUT_CON_RX, 512);
static bool dut_con_on = false;

static void dut_con_end() {
    if (dut_con_on) {
        dut_con.end();
        gpio_init(DUT_CON_RX);
        gpio_init(DUT_CON_TX);
        dut_con_on = false;
    }
}

// dut LINE: sends LINE to the DUT's console and prints what it answers,
// until it has been quiet for 20 ms (1 s for the first character).
static void dut_relay(const char *line) {
    if (!ex_engine_cia()) {
        Serial.println("error dut: CIA mode only");
        return;
    }
    if (!dut_con_on) {
        pio_set_gpio_base(pio2, 16);  // so that SerialPIO takes PIO2, which the engine leaves free
        dut_con.begin(115200);
        dut_con_on = true;
        // The DUT may have seen a stray character when the pin became an
        // output: end that line first, and drop its answer below.
        dut_con.print('\n');
        for (uint32_t t0 = millis(), t = t0; millis() - t < 30u && millis() - t0 < 500u;) {
            if (dut_con.available()) {
                (void)dut_con.read();
                t = millis();
            }
        }
    }
    while (dut_con.available()) {
        (void)dut_con.read();
    }
    dut_con.print(line);
    dut_con.print('\n');
    bool any = false;
    for (uint32_t t = millis();;) {
        if (dut_con.available()) {
            Serial.write((uint8_t)dut_con.read());
            any = true;
            t = millis();
        } else if (millis() - t >= (any ? 20u : 1000u)) {
            break;
        }
    }
    if (!any) {
        Serial.println("error no answer from the DUT");
    }
}

// The supervisor's side of the I2C link (#229), on core 1, so that it runs
// during the batches: I2C0 on GPIO40 (SDA) and GPIO41 (SCL), the pins of the
// link on the board, with internal pull-ups (and those of CIA mode). Two
// kinds of traffic:
//   regs: write SCRATCH, then read registers 0x00 to 0x0F (register number,
//         repeated start, 16 bytes); check ID and SCRATCH.
//   bulk: 256-byte writes to SINK (0x1F) back to back, as #97's chunks; every
//         16 blocks, read SINK_OK and SINK_BAD and check that the target got
//         them all.
#define LINK_SDA 40
#define LINK_SCL 41
#define LINK_TIMEOUT_US 20000
#define LINK_SINK 0x1F
#define LINK_SINK_OK 0x18
typedef struct {
    uint32_t rounds, errors, naks, timeouts, bad_data;
    uint32_t w_min, w_max, w_sum;  // the write's time, us (bulk: a block)
    uint32_t r_min, r_max, r_sum;  // the read's time, us
    // The bus at the last timeout (link_error()): SDA, SCL, and I2C0's
    // IC_STATUS and IC_RAW_INTR_STAT.
    uint32_t to_sda, to_scl, to_status, to_raw;
} link_stats_t;
static volatile link_stats_t lk;
static volatile uint32_t lk_khz = 0, lk_addr = 0x41, lk_gap_us = 0;
static volatile bool lk_bulk = false;
static volatile bool lk_restart = false;
static volatile bool lk_on_bus = false;  // core 1 is in a round

static void link_clear_stats() {
    memset((void *)&lk, 0, sizeof(lk));
    lk.w_min = lk.r_min = ~0u;
}

static void link_error(int rc) {
    lk.errors++;
    if (rc == PICO_ERROR_TIMEOUT) {
        // Who holds the bus? The SDK also waits for a STOP that never comes
        // when this master lost the arbitration (it saw SDA low where it
        // sent a 1). Both lines are high then.
        lk.timeouts++;
        lk.to_sda = gpio_get(LINK_SDA);
        lk.to_scl = gpio_get(LINK_SCL);
        lk.to_status = i2c0_hw->status;
        lk.to_raw = i2c0_hw->raw_intr_stat;
    } else {
        lk.naks++;
    }
    lk_restart = true;  // the bus may be left in a transaction
}

static void link_time(uint32_t t, volatile uint32_t *mn, volatile uint32_t *mx, volatile uint32_t *sum) {
    *sum += t;
    *mn = t < *mn ? t : *mn;
    *mx = t > *mx ? t : *mx;
}

// Register `reg`, then `n` bytes read after a repeated start. Its time in
// the read figures.
static bool link_read(uint8_t addr, uint8_t reg, uint8_t *buf, size_t n) {
    const uint32_t t0 = time_us_32();
    int rc = i2c_write_timeout_us(i2c0, addr, &reg, 1, true, LINK_TIMEOUT_US);
    if (rc == 1) {
        rc = i2c_read_timeout_us(i2c0, addr, buf, n, false, LINK_TIMEOUT_US);
        rc = rc == (int)n ? 1 : rc < 0 ? rc : PICO_ERROR_GENERIC;
    } else if (rc >= 0) {
        rc = PICO_ERROR_GENERIC;
    }
    if (rc != 1) {
        link_error(rc);
        return false;
    }
    link_time(time_us_32() - t0, &lk.r_min, &lk.r_max, &lk.r_sum);
    return true;
}

// SINK_OK and SINK_BAD.
static bool link_sink_counts(uint8_t addr, uint32_t *ok, uint32_t *bad) {
    uint8_t b[4];
    if (!link_read(addr, LINK_SINK_OK, b, 4)) {
        return false;
    }
    *ok = b[0] | (uint32_t)b[1] << 8;
    *bad = b[2] | (uint32_t)b[3] << 8;
    return true;
}

void setup1() {
    link_clear_stats();
}

// Core 0: stops the traffic and waits until core 1 is off the bus. A round
// takes at most three timeouts of 20 ms, or its gap.
static void link_stop() {
    lk_khz = 0;
    __dmb();
    while (lk_on_bus) {
        tight_loop_contents();
    }
}

static void link_round();

void loop1() {
    lk_on_bus = true;
    __dmb();  // before lk_khz is read: link_stop() then sees one or the other
    if (lk_khz) {
        link_round();
    }
    __dmb();
    lk_on_bus = false;
}

static void link_round() {
    static uint8_t seq = 0;
    static uint32_t base_ok, base_bad, sent;
    static bool based = false;
    const uint8_t addr = (uint8_t)lk_addr;
    if (lk_restart) {
        // The standard recovery: up to nine clocks until a target that holds
        // SDA low lets go, then a STOP.
        gpio_init(LINK_SDA);
        gpio_init(LINK_SCL);
        gpio_pull_up(LINK_SDA);
        gpio_pull_up(LINK_SCL);
        for (int i = 0; i < 9 && !gpio_get(LINK_SDA); i++) {
            gpio_set_dir(LINK_SCL, GPIO_OUT);  // low (the output latch is 0)
            sleep_us(5);
            gpio_set_dir(LINK_SCL, GPIO_IN);
            sleep_us(5);
        }
        gpio_set_dir(LINK_SDA, GPIO_OUT);
        sleep_us(5);
        gpio_set_dir(LINK_SDA, GPIO_IN);  // SDA rises while SCL is high: STOP
        sleep_us(5);
        const uint32_t khz = lk_khz;
        if (!khz) {
            return;  // stopped meanwhile
        }
        i2c_init(i2c0, khz * 1000u);
        gpio_set_function(LINK_SDA, GPIO_FUNC_I2C);
        gpio_set_function(LINK_SCL, GPIO_FUNC_I2C);
        gpio_pull_up(LINK_SDA);
        gpio_pull_up(LINK_SCL);
        lk_restart = false;
        based = false;
    }
    const uint8_t v = ++seq;
    if (lk_bulk) {
        if (!based) {
            based = link_sink_counts(addr, &base_ok, &base_bad);
            sent = 0;
            return;
        }
        static uint8_t blk[1 + 256];
        uint8_t sum = 0;
        blk[0] = LINK_SINK;
        for (uint32_t i = 1; i < 256; i++) {
            blk[i] = (uint8_t)(v + i);
            sum += blk[i];
        }
        blk[256] = (uint8_t)-sum;
        const uint32_t t0 = time_us_32();
        const int rc = i2c_write_timeout_us(i2c0, addr, blk, sizeof(blk), false, LINK_TIMEOUT_US);
        if (rc != (int)sizeof(blk)) {
            link_error(rc);
            return;
        }
        link_time(time_us_32() - t0, &lk.w_min, &lk.w_max, &lk.w_sum);
        lk.rounds++;
        if (++sent % 16 == 0) {
            uint32_t ok, bad;
            if (link_sink_counts(addr, &ok, &bad) &&
                (((ok - base_ok) & 0xFFFFu) != (sent & 0xFFFFu) || bad != base_bad)) {
                lk.bad_data++;
                based = false;  // count again from here
            }
        }
    } else {
        const uint8_t w[2] = {0x0F, v};
        const uint32_t t0 = time_us_32();
        const int rc = i2c_write_timeout_us(i2c0, addr, w, 2, false, LINK_TIMEOUT_US);
        if (rc != 2) {
            link_error(rc);
            return;
        }
        link_time(time_us_32() - t0, &lk.w_min, &lk.w_max, &lk.w_sum);
        uint8_t buf[16];
        if (!link_read(addr, 0x00, buf, sizeof(buf))) {
            return;
        }
        if (buf[0] != 0xC6 || buf[15] != v) {
            lk.bad_data++;
        }
        lk.rounds++;
    }
    if (lk_gap_us) {
        sleep_us(lk_gap_us);
    }
}

// i2c KHZ [ADDR [GAP_US [regs|bulk]]]: start (KHZ 0 stops) the link traffic
// on core 1; without arguments, its counters. i2c clear: the counters. And
// single transactions, below.
static void link_command(int argc, char **argv) {
    if (argc >= 4 && (!strcmp(argv[1], "w") || !strcmp(argv[1], "r"))) {
        // i2c w ADDR REG [BYTE...] / i2c r ADDR REG [N]: one transaction at
        // 100 kHz, with the traffic stopped.
        link_stop();
        i2c_init(i2c0, 100000);
        gpio_set_function(LINK_SDA, GPIO_FUNC_I2C);
        gpio_set_function(LINK_SCL, GPIO_FUNC_I2C);
        gpio_pull_up(LINK_SDA);
        gpio_pull_up(LINK_SCL);
        const uint8_t addr = (uint8_t)strtoul(argv[2], nullptr, 0);
        uint8_t buf[33];
        buf[0] = (uint8_t)strtoul(argv[3], nullptr, 0);
        int rc;
        if (argv[1][0] == 'w') {
            size_t n = 1;
            for (int i = 4; i < argc && n < sizeof(buf); i++) {
                buf[n++] = (uint8_t)strtoul(argv[i], nullptr, 0);
            }
            rc = i2c_write_timeout_us(i2c0, addr, buf, n, false, LINK_TIMEOUT_US);
            Serial.printf("i2c w rc=%d of %u\n", rc, (unsigned)n);
        } else {
            size_t n = argc >= 5 ? strtoul(argv[4], nullptr, 0) : 1;
            n = n > 32 ? 32 : n;
            rc = i2c_write_timeout_us(i2c0, addr, buf, 1, true, LINK_TIMEOUT_US);
            if (rc == 1) {
                rc = i2c_read_timeout_us(i2c0, addr, buf + 1, n, false, LINK_TIMEOUT_US);
            }
            Serial.printf("i2c r rc=%d", rc);
            for (size_t i = 0; rc > 0 && i < (size_t)rc; i++) {
                Serial.printf(" %02x", buf[1 + i]);
            }
            Serial.println();
        }
        gpio_init(LINK_SDA);
        gpio_init(LINK_SCL);
        return;
    }
    if (argc >= 2 && !strcmp(argv[1], "clear")) {
        const uint32_t khz = lk_khz;
        link_stop();
        link_clear_stats();
        lk_khz = khz;
    } else if (argc >= 2) {
        const uint32_t khz = strtoul(argv[1], nullptr, 0);
        link_stop();
        if (argc >= 3) {
            lk_addr = strtoul(argv[2], nullptr, 0);
        }
        lk_gap_us = argc >= 4 ? strtoul(argv[3], nullptr, 0) : 0;
        lk_bulk = argc >= 5 && !strcmp(argv[4], "bulk");
        if (khz) {
            link_clear_stats();
            lk_restart = true;
            lk_khz = khz;
        } else {
            gpio_init(LINK_SDA);
            gpio_init(LINK_SCL);
        }
    }
    const uint32_t n = lk.rounds;
    Serial.printf("i2c khz=%lu addr=0x%02lx gap_us=%lu kind=%s rounds=%lu errors=%lu naks=%lu timeouts=%lu "
                  "bad_data=%lu write_us=%lu/%lu/%lu read_us=%lu/%lu/%lu "
                  "to_sda=%lu to_scl=%lu to_status=0x%02lx to_raw=0x%04lx\n",
                  (unsigned long)lk_khz, (unsigned long)lk_addr, (unsigned long)lk_gap_us, lk_bulk ? "bulk" : "regs",
                  (unsigned long)n, (unsigned long)lk.errors, (unsigned long)lk.naks, (unsigned long)lk.timeouts,
                  (unsigned long)lk.bad_data, (unsigned long)(n ? lk.w_min : 0), (unsigned long)(n ? lk.w_sum / n : 0),
                  (unsigned long)lk.w_max, (unsigned long)(lk.r_max ? lk.r_min : 0),
                  (unsigned long)(lk.r_max ? lk.r_sum / (lk_bulk ? (n / 16 ? n / 16 : 1) : n ? n : 1) : 0),
                  (unsigned long)lk.r_max, (unsigned long)lk.to_sda, (unsigned long)lk.to_scl,
                  (unsigned long)lk.to_status, (unsigned long)lk.to_raw);
}

static uint32_t next_seed = 1;
static uint32_t pattern_seed = 1;
static bool u301_on;  // mode u301: the bus engine has let go of the pins

static const char *mode_name() {
    return u301_on ? "u301" : ex_engine_cia() ? "cia" : "u1401";
}

// Tenths of ns as text, e.g. "19.9".
static const char *ns_text(char *buf, int32_t tenths) {
    const bool neg = tenths < 0;
    const uint32_t t = (uint32_t)(neg ? -tenths : tenths);
    snprintf(buf, 16, "%s%lu.%lu", neg ? "-" : "", (unsigned long)(t / 10u), (unsigned long)(t % 10u));
    return buf;
}

static void u301_print_logic(const u301_logic_t &r, uint32_t settle_ns) {
    Serial.printf("u301 logic first=%lu count=%lu vectors=%lu errors=%lu enable=%u enable_changed=%lu settle_ns=%lu\n",
                  (unsigned long)r.first, (unsigned long)r.count, (unsigned long)r.vectors, (unsigned long)r.errors,
                  (unsigned)r.enable, (unsigned long)r.enable_changed, (unsigned long)settle_ns);
    for (unsigned k = 0; k < U301_N_OUTPUTS; k++) {
        if (r.err[k]) {
            Serial.printf("u301 out name=%s err=%lu\n", u301_output_names[k], (unsigned long)r.err[k]);
        }
    }
    for (unsigned i = 0; i < r.n_fail; i++) {
        Serial.printf("u301 fail v=0x%06lx got=0x%05lx exp=0x%05lx diff=0x%05lx\n", (unsigned long)r.fail[i].v,
                      (unsigned long)r.fail[i].got, (unsigned long)r.fail[i].exp,
                      (unsigned long)(r.fail[i].got ^ r.fail[i].exp));
    }
    Serial.println("end");
}

static void u301_print_timing(const u301_timing_t &r, uint32_t settle_ns) {
    Serial.printf("u301 timing input=%s bases=%lu edges=%lu trials=%lu window=%lu cal=%ld sys_hz=%lu enable=%u "
                  "enable_changed=%lu casram_low=%lu settle_ns=%lu\n",
                  u301_input_names[r.input], (unsigned long)r.bases, (unsigned long)r.edges,
                  (unsigned long)r.trials, (unsigned long)r.window, (long)r.cal, (unsigned long)u301_hw_sys_hz(),
                  (unsigned)r.enable, (unsigned long)r.enable_changed, (unsigned long)r.casram_low,
                  (unsigned long)settle_ns);
    for (unsigned k = 0; k < U301_N_OUTPUTS; k++) {
        const u301_tout_t &t = r.o[k];
        const uint32_t glitches = t.glitch_low + t.glitch_high + t.glitch_steps;
        if (!t.n[0] && !t.n[1] && !t.late && !glitches) {
            continue;
        }
        char b[6][16];
        Serial.printf("u301 tout name=%s fall_n=%lu fall_min=%ld fall_max=%ld fall_min_ns=%s fall_max_ns=%s "
                      "rise_n=%lu rise_min=%ld rise_max=%ld rise_min_ns=%s rise_max_ns=%s early=%lu late=%lu "
                      "glitch=%lu low=%lu high=%lu steps=%lu glitch_len=%lu glitch_len_ns=%s glitch_end=%ld "
                      "glitch_end_ns=%s\n",
                      u301_output_names[k], (unsigned long)t.n[0], (long)t.min[0], (long)t.max[0],
                      ns_text(b[0], u301_tenths_ns(t.min[0])), ns_text(b[1], u301_tenths_ns(t.max[0])),
                      (unsigned long)t.n[1], (long)t.min[1], (long)t.max[1],
                      ns_text(b[2], u301_tenths_ns(t.min[1])), ns_text(b[3], u301_tenths_ns(t.max[1])),
                      (unsigned long)t.early, (unsigned long)t.late, (unsigned long)glitches,
                      (unsigned long)t.glitch_low, (unsigned long)t.glitch_high, (unsigned long)t.glitch_steps,
                      (unsigned long)t.glitch_len, ns_text(b[4], u301_tenths_ns((int32_t)t.glitch_len)),
                      (long)t.glitch_end, ns_text(b[5], u301_tenths_ns(t.glitch_end)));
    }
    Serial.println("end");
}

// u301 state | logic | heartbeat | timing | cal
static void u301_command(int argc, char **argv) {
    const char *sub = argc > 1 ? argv[1] : "";
    if (!strcmp(sub, "state")) {
        const uint64_t g = u301_hw_get();
        Serial.printf("u301 state enable=%u heartbeat=%u outputs=0x%05lx gpio=0x%04lx%08lx\n",
                      (unsigned)((g >> U301_GPIO_ENABLE) & 1u), (unsigned)((g >> U301_GPIO_HEARTBEAT) & 1u),
                      (unsigned long)u301_outputs_of(g), (unsigned long)(g >> 32), (unsigned long)(uint32_t)g);
    } else if (!strcmp(sub, "logic")) {
        const uint32_t first = argc > 2 ? strtoul(argv[2], nullptr, 0) : 0;
        const uint32_t count = argc > 3 ? strtoul(argv[3], nullptr, 0) : 0;
        const uint32_t settle = argc > 4 ? strtoul(argv[4], nullptr, 0) : 100;
        static u301_logic_t r;
        u301_logic(first, count, settle, &r);
        u301_print_logic(r, settle);
    } else if (!strcmp(sub, "heartbeat")) {
        const uint32_t edges = argc > 2 ? strtoul(argv[2], nullptr, 0) : 4u * U301_HB_EDGES;
        const uint32_t settle = argc > 3 ? strtoul(argv[3], nullptr, 0) : 100;
        u301_heartbeat_t r;
        u301_heartbeat(edges, settle, &r);
        Serial.printf("u301 heartbeat edges=%lu changes=%lu good=%lu bad=%lu min=%lu max=%lu expect=%lu\n",
                      (unsigned long)r.edges, (unsigned long)r.changes, (unsigned long)r.good,
                      (unsigned long)r.bad, (unsigned long)r.min, (unsigned long)r.max,
                      (unsigned long)U301_HB_EDGES);
        Serial.println("end");
    } else if (!strcmp(sub, "timing") && argc > 2) {
        unsigned input = U301_N_INPUTS;
        for (unsigned i = 0; i < U301_N_INPUTS; i++) {
            if (!strcmp(argv[2], u301_input_names[i])) {
                input = i;
            }
        }
        if (input == U301_N_INPUTS) {
            Serial.println("error unknown input");
            return;
        }
        const uint32_t count = argc > 3 ? strtoul(argv[3], nullptr, 0) : 4096;
        const uint32_t seed = argc > 4 ? strtoul(argv[4], nullptr, 0) : 1;
        const uint32_t window = argc > 5 ? strtoul(argv[5], nullptr, 0) : 48;
        const uint32_t settle = argc > 6 ? strtoul(argv[6], nullptr, 0) : 100;
        static u301_timing_t r;
        u301_timing(input, count, seed, window, settle, &r);
        if (!r.synced) {
            Serial.println("error the samplers do not see A12 (GPIO20) change in step");
            return;
        }
        u301_print_timing(r, settle);
    } else if (!strcmp(sub, "cal") && argc > 3 && !strcmp(argv[2], "set")) {
        u301_cal_clocks = (int32_t)strtol(argv[3], nullptr, 0);
        Serial.println("ok");
    } else if (!strcmp(sub, "cal")) {
        const uint32_t reps = argc > 2 ? strtoul(argv[2], nullptr, 0) : 64;
        uint32_t lo, hi;
        bool at_most;
        if (u301_cal(reps, &lo, &hi, &at_most)) {
            Serial.printf("u301 cal min=%lu max=%lu cal=%ld at_most=%u\n", (unsigned long)lo, (unsigned long)hi,
                          (long)u301_cal_clocks, (unsigned)at_most);
        } else {
            Serial.println("error no wire from GPIO42 to GPIO43, or the samplers do not see A12 change in step");
        }
    } else {
        Serial.println("error u301 state | logic [first] [count] [settle_ns] | heartbeat [edges] [settle_ns] | "
                       "timing <input> [count] [seed] [window] [settle_ns] | cal [reps] | cal set <clocks>");
    }
}

static void print_params() {
    for (unsigned i = 0; i < ex_param_count; i++) {
        Serial.printf("param %s=%ld\n", ex_param_refs[i].name, (long)*ex_param_refs[i].value);
    }
    Serial.println("end");
}

static bool set_param(const char *name, const char *value) {
    for (unsigned i = 0; i < ex_param_count; i++) {
        if (!strcmp(ex_param_refs[i].name, name)) {
            *ex_param_refs[i].value = (int32_t)strtoll(value, nullptr, 0);  // 0xFFFFFFFF too
            return true;
        }
    }
    return false;
}

static void report(const ex_stats_t &st, uint32_t seed) {
    Serial.printf("result batches=%lu cycles=%lu samples=%lu errors=%lu moved=%lu max_move_ns=%lu overflow=%lu "
                  "tx_stall=%lu rx_stall=%lu timeout=%lu speed=%ld sample_mode=%ld sample_off=%ld seed=%lu\n",
                  (unsigned long)st.batches, (unsigned long)st.cycles, (unsigned long)st.samples,
                  (unsigned long)st.errors, (unsigned long)st.moved,
                  (unsigned long)((uint64_t)st.max_move * 1000000000u / ex_sys_hz()), (unsigned long)st.overflow,
                  (unsigned long)st.tx_stall, (unsigned long)st.rx_stall, (unsigned long)st.timeout,
                  (long)ex_params.speed, (long)ex_params.sample_mode, (long)ex_params.sample_off,
                  (unsigned long)seed);
    for (unsigned c = 0; c < CK_COUNT; c++) {
        if (st.n[c]) {
            Serial.printf("check name=%s n=%lu err=%lu\n", ex_check_names[c], (unsigned long)st.n[c],
                          (unsigned long)st.err[c]);
        }
    }
    for (unsigned i = 0; i < ex_failure_count; i++) {
        const ex_failure_t *f = &ex_failures[i];
        Serial.printf("fail batch=%lu cycle=%lu check=%s addr=0x%04x exp_d=0x%02x got_d=0x%02x mask_d=0x%02x "
                      "exp_c=0x%x got_c=0x%x mask_c=0x%x exp_s=%u got_s=%u mask_s=%u "
                      "exp_o=0x%08lx got_o=0x%08lx mask_o=0x%08lx\n",
                      (unsigned long)f->batch, (unsigned long)f->cycle, ex_check_names[f->check], f->addr,
                      f->exp_d, f->got_d, f->mask_d, f->exp_c, f->got_c, f->mask_c, f->exp_s, f->got_s,
                      f->mask_s, (unsigned long)f->exp_o, (unsigned long)f->got_o, (unsigned long)f->mask_o);
    }
}

static void run(uint32_t batches, uint32_t seed) {
    ex_stats_t st;
    memset(&st, 0, sizeof(st));
    ex_failure_count = 0;
    if (ex_engine_cia()) {
        ex_cia_run_batches(batches, seed, &st);
    } else {
        ex_run_batches(batches, seed, &st);
    }
    report(st, seed);
    Serial.println("end");
}

// CIA mode: one batch again and again for `ms`, without a pause that the
// controller would see (#385), then the report of its last round.
static void hold(uint32_t ms, uint32_t seed) {
    ex_stats_t st;
    ex_hold_t h;
    memset(&st, 0, sizeof(st));
    ex_failure_count = 0;
    if (!ex_cia_hold(ms, seed, &h, &st)) {
        Serial.println("error the batch does not fit");
        return;
    }
    Serial.printf("hold run_us=%lu rounds=%lu bad=%lu reads=%lu late=%lu max_gap_us=%lu valid=%u\n",
                  (unsigned long)h.run_us, (unsigned long)h.rounds, (unsigned long)h.bad, (unsigned long)h.reads,
                  (unsigned long)h.late, (unsigned long)h.max_gap_us,
                  !h.bad && h.max_gap_us < EX_HOLD_MAX_GAP_US ? 1u : 0u);
    report(st, seed);
    Serial.println("end");
}

// One batch with the trace on: the run report, then a `trace` line per
// sample in the first `cycles` cycles.
static void trace(uint32_t cycles, uint32_t step, uint32_t phase, uint32_t seed) {
    ex_stats_t st;
    memset(&st, 0, sizeof(st));
    ex_failure_count = 0;
    ex_trace_batch(seed, step, cycles, phase, &st);
    report(st, seed);
    for (unsigned i = 0; i < ex_trace_n; i++) {
        const ex_trace_t *t = &ex_trace[i];
        Serial.printf("trace tick=%lu cycle=%lu out=%010llx d=%04x rx0=%04lx rx1=%04lx kind=%s addr=%04x "
                      "exp_d=%02x exp_c=%x\n",
                      (unsigned long)t->tick, (unsigned long)t->cycle, (unsigned long long)t->out, t->d,
                      (unsigned long)t->rx0, (unsigned long)t->rx1,
                      t->kind == EX_TRACE_EXTRA ? "-" : ex_check_names[t->kind], t->addr, t->exp_d, t->exp_c);
    }
    Serial.println("end");
}

static void calibrate(uint32_t out, uint32_t in, int32_t from, int32_t to, uint32_t reps) {
    for (int32_t k = from; k <= to; k++) {
        bool ok;
        const uint32_t high = ex_calibrate(out, in, k, reps, &ok);
        if (!ok) {
            Serial.printf("error cal out=%lu in=%lu offset=%ld\n", (unsigned long)out, (unsigned long)in, (long)k);
            break;
        }
        Serial.printf("cal offset=%ld high=%lu reps=%lu\n", (long)k, (unsigned long)high, (unsigned long)reps);
    }
    Serial.println("end");
}

// CIA mode: the next low pulse on `gpio` (CIA 1's RESTORE on ~NMI, #183),
// within timeout_ms: prints "armed" when it waits, then its length from the
// cycle counter. It waits with interrupts off, so USB sends nothing then:
// "armed" goes out first, and the pulse must come at least 10 ms after it.
static void pulse(uint32_t gpio, uint32_t timeout_ms) {
    volatile uint32_t *const demcr = (volatile uint32_t *)0xE000EDFCu;
    volatile uint32_t *const dwt_ctrl = (volatile uint32_t *)0xE0001000u;
    volatile uint32_t *const cyccnt = (volatile uint32_t *)0xE0001004u;
    *demcr |= 1u << 24;  // TRCENA
    *dwt_ctrl |= 1u;     // CYCCNTENA
    if (!gpio_get(gpio)) {
        Serial.println("error pin low");
        return;
    }
    Serial.println("armed");
    Serial.flush();
    sleep_ms(10);  // for USB to send it
    const uint32_t irqs = save_and_disable_interrupts();
    const uint32_t t0 = time_us_32();
    uint32_t fall = 0, rise = 0;
    bool seen = false, ended = false;
    while (time_us_32() - t0 < timeout_ms * 1000u) {
        if (!gpio_get(gpio)) {
            fall = *cyccnt;
            seen = true;
            break;
        }
    }
    if (seen) {
        const uint32_t t1 = time_us_32();
        while (time_us_32() - t1 < 100000u) {
            if (gpio_get(gpio)) {
                rise = *cyccnt;
                ended = true;
                break;
            }
        }
    }
    restore_interrupts(irqs);
    if (!seen) {
        Serial.println("pulse none");
    } else if (!ended) {
        Serial.println("pulse stuck");
    } else {
        Serial.printf("pulse low_ns=%lu\n", (unsigned long)((uint64_t)(rise - fall) * 1000000000u / ex_sys_hz()));
    }
}

static void handle_command(char *line) {
    if (!strncmp(line, "dut ", 4) && !u301_on) {
        dut_relay(line + 4);
        return;
    }
    char *argv[8] = {};
    int argc = 0;
    for (char *t = strtok(line, " \t"); t && argc < 8; t = strtok(nullptr, " \t")) {
        argv[argc++] = t;
    }
    if (!argc) {
        return;
    }
    const char *cmd = argv[0];
    if (!strcmp(cmd, "info")) {
        Serial.printf("info firmware=exerciser sys_hz=%lu vreg=%u pattern_seed=%lu next_seed=%lu mark=%s mode=%s\n",
                      (unsigned long)ex_sys_hz(), (unsigned)vreg_get_voltage(), (unsigned long)pattern_seed,
                      (unsigned long)next_seed, ex_mark_enabled() ? "on" : "off", mode_name());
    } else if (!strcmp(cmd, "mode") && argc == 2 && !strcmp(argv[1], "u301")) {
        if (!u301_on) {
            const char *why = u301_hw_claim();
            if (why) {
                Serial.printf("error %s\n", why);
                return;
            }
            ex_engine_release();
            u301_hw_enter();
            u301_on = true;
        }
        Serial.println("ok");
    } else if (!strcmp(cmd, "u301") && u301_on) {
        u301_command(argc, argv);
    } else if (u301_on && (!strcmp(cmd, "run") || !strcmp(cmd, "trace") || !strcmp(cmd, "cal") ||
                           !strcmp(cmd, "pulse") || !strcmp(cmd, "pull") || !strcmp(cmd, "mark") ||
                           // PIO2 and GPIO40 to GPIO43, which U301 mode has:
                           !strcmp(cmd, "dut") || !strcmp(cmd, "i2c"))) {
        Serial.println("error not in mode u301");
    } else if (!strcmp(cmd, "mode") && argc == 2 && (!strcmp(argv[1], "cia") || !strcmp(argv[1], "u1401"))) {
        if (strcmp(argv[1], "cia")) {
            dut_con_end();
        }
        if (u301_on) {
            u301_hw_leave();
            ex_engine_attach(!strcmp(argv[1], "cia"));
            u301_on = false;
        }
        ex_engine_set_cia(!strcmp(argv[1], "cia"));
        if (ex_engine_cia()) {
            ex_cia_go_idle();
        } else {
            ex_go_idle();
        }
        Serial.println("ok");
    } else if (!strcmp(cmd, "get")) {
        print_params();
    } else if (!strcmp(cmd, "set") && argc == 3) {
        Serial.println(set_param(argv[1], argv[2]) ? "ok" : "error unknown parameter");
    } else if (!strcmp(cmd, "pal")) {
        ex_params_default_pal();
        Serial.println("ok");
    } else if (!strcmp(cmd, "ntsc")) {
        ex_params_default_pal();
        ex_params_ntsc();
        Serial.println("ok");
    } else if (!strcmp(cmd, "mark") && argc == 2) {
        ex_set_mark(!strcmp(argv[1], "on"));
        Serial.println("ok");
    } else if (!strcmp(cmd, "fill")) {
        pattern_seed = argc > 1 ? strtoul(argv[1], nullptr, 0) : 1;
        ex_model_fill(pattern_seed);
        Serial.println("ok");
    } else if (!strcmp(cmd, "run")) {
        const uint32_t batches = argc > 1 ? strtoul(argv[1], nullptr, 0) : 1;
        const uint32_t seed = argc > 2 ? strtoul(argv[2], nullptr, 0) : next_seed;
        next_seed = seed + batches;
        run(batches, seed);
    } else if (!strcmp(cmd, "hold") && !u301_on && ex_engine_cia()) {
        hold(argc > 1 ? strtoul(argv[1], nullptr, 0) : 2500, argc > 2 ? strtoul(argv[2], nullptr, 0) : 1);
    } else if (!strcmp(cmd, "trace") && !ex_engine_cia()) {
        const uint32_t cycles = argc > 1 ? strtoul(argv[1], nullptr, 0) : 4;
        const uint32_t step = argc > 2 ? strtoul(argv[2], nullptr, 0) : 6;
        const uint32_t phase = argc > 3 ? strtoul(argv[3], nullptr, 0) : 0;
        const uint32_t seed = argc > 4 ? strtoul(argv[4], nullptr, 0) : next_seed++;
        trace(cycles, step, phase, seed);
    } else if (!strcmp(cmd, "pulse") && argc >= 2 && ex_engine_cia()) {
        pulse(strtoul(argv[1], nullptr, 0), argc > 2 ? strtoul(argv[2], nullptr, 0) : 1000);
    } else if (!strcmp(cmd, "pull") && argc == 2 && ex_engine_cia()) {
        ex_set_pulls(strtoull(argv[1], nullptr, 16));  // port lines to hold low, by GPIO
        Serial.println("ok");
    } else if (!strcmp(cmd, "i2c")) {
        link_command(argc, argv);
    } else if (!strcmp(cmd, "cal") && argc >= 5 && !ex_engine_cia()) {
        calibrate(strtoul(argv[1], nullptr, 0), strtoul(argv[2], nullptr, 0), strtol(argv[3], nullptr, 0),
                  strtol(argv[4], nullptr, 0), argc > 5 ? strtoul(argv[5], nullptr, 0) : 64);
    } else {
        Serial.println("error commands: info get set <name> <value> pal ntsc fill [seed] "
                       "run [batches] [seed] trace [cycles] [step] [phase] [seed] cal <out> <in> <from> <to> [reps] "
                       "mark on|off mode u1401|cia|u301 pulse <gpio> [ms] pull <hex> dut <line> i2c [khz [addr [gap_us [regs|bulk]]]|clear|w addr reg bytes|r addr reg n] u301 ... "
                       "hold [ms] [seed] "
                       "(trace and cal: u1401 only; hold, pulse, pull and dut: cia only; u301: u301 only)");
    }
}

void setup() {
    ex_params_default_pal();
    ex_model_fill(pattern_seed);
    ex_engine_init();
    ex_go_idle();  // selects inactive, D0 to D7 released
    Serial.begin(115200);
}

void loop() {
    static char line[128];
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
