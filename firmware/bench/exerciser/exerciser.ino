// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Bus exerciser for the bench tests: U1401 (#159), where it plays the 6510,
// the VIC-II and the CPLD towards the RAM and ROM controller, and the CIA
// controllers (#182, `mode cia`), where it plays the 6510 towards a CIA and
// checks it against its own 6526 model. Every jumper runs from GPIOn to
// GPIOn. Line commands over USB serial; tools/bench/bench.py drives them.

#include <Compact64Bus.h>

#include "engine.h"
#include "gen.h"
#include "hardware/pio.h"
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

static uint32_t next_seed = 1;
static uint32_t pattern_seed = 1;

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
    if (!strncmp(line, "dut ", 4)) {
        dut_relay(line + 4);
        return;
    }
    char *argv[6] = {};
    int argc = 0;
    for (char *t = strtok(line, " \t"); t && argc < 6; t = strtok(nullptr, " \t")) {
        argv[argc++] = t;
    }
    if (!argc) {
        return;
    }
    const char *cmd = argv[0];
    if (!strcmp(cmd, "info")) {
        Serial.printf("info firmware=exerciser sys_hz=%lu vreg=%u pattern_seed=%lu next_seed=%lu mark=%s mode=%s\n",
                      (unsigned long)ex_sys_hz(), (unsigned)vreg_get_voltage(), (unsigned long)pattern_seed,
                      (unsigned long)next_seed, ex_mark_enabled() ? "on" : "off",
                      ex_engine_cia() ? "cia" : "u1401");
    } else if (!strcmp(cmd, "mode") && argc == 2 && (!strcmp(argv[1], "cia") || !strcmp(argv[1], "u1401"))) {
        if (strcmp(argv[1], "cia")) {
            dut_con_end();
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
    } else if (!strcmp(cmd, "cal") && argc >= 5 && !ex_engine_cia()) {
        calibrate(strtoul(argv[1], nullptr, 0), strtoul(argv[2], nullptr, 0), strtol(argv[3], nullptr, 0),
                  strtol(argv[4], nullptr, 0), argc > 5 ? strtoul(argv[5], nullptr, 0) : 64);
    } else {
        Serial.println("error commands: info get set <name> <value> pal ntsc fill [seed] "
                       "run [batches] [seed] trace [cycles] [step] [phase] [seed] cal <out> <in> <from> <to> [reps] "
                       "mark on|off mode u1401|cia pulse <gpio> [ms] pull <hex> dut <line> "
                       "(trace and cal: u1401 only; pulse, pull and dut: cia only)");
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
