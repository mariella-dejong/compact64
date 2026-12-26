// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host simulation of the exerciser's U301 mode (#225), without the test
// board. It links the tests of firmware/bench/exerciser/u301.c with a
// software U301 in place of u301_hw.c: the reference model with a delay per
// output, a heartbeat counter on ~CAS, PLA_ENABLE, and faults to inject. It
// checks that:
//
//   - a good U301 passes the logic test for all 2^21 vectors, the heartbeat
//     test, and the timing test, which finds the delays the model has;
//   - the logic test finds a wrong equation, and a single wrong vector;
//   - with PLA_ENABLE low, all outputs high pass, and nothing switches;
//   - the timing test sees a low pulse on ~CASRAM, and an output that is
//     later than the window, or that does not come back; it gives the
//     direction, length and end of every glitch (bench.py judges them);
//   - the heartbeat test sees a counter of the wrong length;
//   - the calibration finds the wire's delay, and no wire.
//
// Build and run: make -C tools/bench/sim. `u301sim --dump` prints the
// reference model for check.py (make u301-ref).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "u301.h"

// ---------------------------------------------------------------------------
// The software U301.

enum {
    FAULT_NONE,
    FAULT_BASIC_NO_RW,
    FAULT_ONE_VECTOR,
    FAULT_CASRAM_GLITCH,
    FAULT_VIC_LATE,
    FAULT_COLORAM_PULSE,  // not a fault: the pulse that U301's own logic makes, sw.pulse clocks long
    FAULT_SID_LOW,        // a false select
    FAULT_VIC_TWO_STEPS,  // ~VIC reaches its new level, goes back and comes again
    FAULT_CIA1_STUCK,     // ~CIA1 leaves its level and stays there
};

#define ONE_VECTOR 0x12345u
#define CAL_DELAY 3      // sw.cal_delay, if a test does not change it
#define OUT_DELAY 6      // clocks from an input edge to an output, pads included
#define CASRAM_DELAY 10  // from ~CAS to ~CASRAM, through the delay chain

static struct {
    bool enable, wire;
    int fault;
    unsigned hb_bit;     // heartbeat: this bit of the ~CAS counter
    uint32_t pulse;      // clocks
    int32_t cal_delay;   // clocks from the PIO's edge to GPIO43 through the wire
    int32_t first_k;     // u301_hw_first_k()
} sw;

static uint64_t in_mask, cur;  // the inputs as the exerciser drives them
static uint32_t hb_count;
static unsigned edge_gpio;
static bool edge_on, edge_level;  // edge_on: the PIO has edge_gpio

static uint32_t vector_of(uint64_t g) {
    uint32_t v = 0;
    for (unsigned i = 0; i < U301_N_INPUTS; i++) {
        v |= (uint32_t)((g >> u301_in_gpio[i]) & 1u) << i;
    }
    return v;
}

static uint32_t sw_outputs(uint32_t v) {
    uint32_t o = u301_ref(v, sw.enable);
    if (sw.fault == FAULT_BASIC_NO_RW) {
        const uint32_t bit = 1u << U301_O_N_BASIC;
        o = (o & ~bit) | (u301_ref(v | (1u << U301_R_W), sw.enable) & bit);
    } else if (sw.fault == FAULT_ONE_VECTOR && v == ONE_VECTOR) {
        o ^= 1u << U301_O_N_VIC;
    }
    return o;
}

static uint64_t gpio_of_outputs(uint32_t o) {
    uint64_t g = 0;
    for (unsigned k = 0; k < U301_N_OUTPUTS; k++) {
        g |= (uint64_t)((o >> k) & 1u) << u301_out_gpio[k];
    }
    return g;
}

static uint64_t side_pins(void) {
    uint64_t g = (uint64_t)sw.enable << U301_GPIO_ENABLE;
    g |= (uint64_t)((hb_count >> sw.hb_bit) & 1u) << U301_GPIO_HEARTBEAT;
    return g;
}

// New input levels: counts the rising edges of ~CAS for the heartbeat.
static void set_inputs(uint64_t g) {
    const uint64_t cas = 1ull << u301_in_gpio[U301_N_CAS];
    if (!(cur & cas) && (g & cas)) {
        hb_count++;
    }
    cur = g;
}

void u301_hw_enter(void) {
    in_mask = 0;
    for (unsigned i = 0; i < U301_N_INPUTS; i++) {
        in_mask |= 1ull << u301_in_gpio[i];
    }
    cur = u301_gpio_of(1u << U301_N_CAS);
}

void u301_hw_leave(void) {
}

void u301_hw_put(uint64_t g) {
    uint64_t mask = in_mask;
    if (edge_on) {
        mask &= ~(1ull << edge_gpio);  // the PIO has that pin
    }
    set_inputs((cur & ~mask) | (g & mask));
}

uint64_t u301_hw_get(void) {
    uint64_t g = cur | gpio_of_outputs(sw_outputs(vector_of(cur))) | side_pins();
    if (sw.wire && edge_on && edge_gpio == U301_GPIO_CAL_OUT) {
        g |= (uint64_t)edge_level << U301_GPIO_CAL_IN;
    }
    return g;
}

void u301_hw_wait_ns(uint32_t ns) {
    (void)ns;
}

uint32_t u301_hw_sys_hz(void) {
    return 300000000u;
}

bool u301_hw_sync(void) {
    return true;
}

void u301_hw_edge_begin(unsigned gpio) {
    edge_gpio = gpio;
    edge_on = true;
    edge_level = (cur >> gpio) & 1u;
}

int32_t u301_hw_first_k(void) {
    return sw.first_k;
}

void u301_hw_edge(bool level, uint32_t settle, int32_t k, uint64_t s[4]) {
    (void)settle;
    const uint64_t bit = 1ull << edge_gpio;
    const bool cal = edge_gpio == U301_GPIO_CAL_OUT;
    if (!cal) {
        set_inputs(level ? cur & ~bit : cur | bit);
    }
    const uint64_t ga = cur;
    const uint32_t hb_a = hb_count;
    if (!cal) {
        set_inputs(level ? cur | bit : cur & ~bit);
    }
    edge_level = level;
    const uint64_t gb = cur;
    const uint32_t hb_b = hb_count;
    // The outputs before and after, for the last edge only.
    static uint64_t last_a = ~0ull, last_b = ~0ull;
    static uint32_t oa, ob;
    if (ga != last_a || gb != last_b) {
        last_a = ga;
        last_b = gb;
        oa = sw_outputs(vector_of(ga));
        ob = sw_outputs(vector_of(gb));
    }
    const bool cas = edge_gpio == u301_in_gpio[U301_N_CAS];
    for (unsigned i = 0; i < 4; i++) {
        const int32_t t = k + 2 + (int32_t)i;
        uint32_t o = 0;
        for (unsigned n = 0; n < U301_N_OUTPUTS; n++) {
            int32_t d = OUT_DELAY;
            if (n == U301_O_N_CASRAM && cas) {
                d = CASRAM_DELAY;
            }
            if (n == U301_O_N_VIC && sw.fault == FAULT_VIC_LATE) {
                d = 70;
            }
            o |= ((t >= d ? ob : oa) >> n & 1u) << n;
        }
        if (sw.fault == FAULT_CASRAM_GLITCH && !cas && (oa & ob & 1u) && t == 7) {
            o &= ~1u;  // ~CASRAM low for a clock
        }
        const bool in_pulse = t >= 7 && t < 7 + (int32_t)sw.pulse;
        const uint32_t color = 1u << U301_O_N_COLORAM, sid = 1u << U301_O_N_SID, vic = 1u << U301_O_N_VIC,
                       cia1 = 1u << U301_O_N_CIA1;
        if (sw.fault == FAULT_COLORAM_PULSE && in_pulse && !((oa | ob) & color)) {
            o |= color;
        } else if (sw.fault == FAULT_SID_LOW && in_pulse && (oa & ob & sid)) {
            o &= ~sid;
        } else if (sw.fault == FAULT_VIC_TWO_STEPS && in_pulse && ((oa ^ ob) & vic)) {
            o ^= vic;
        } else if (sw.fault == FAULT_CIA1_STUCK && t >= 7 && (oa & ob & cia1)) {
            o &= ~cia1;
        }
        uint64_t g = (t >= sw.cal_delay ? gb : ga) | gpio_of_outputs(o);
        g |= (uint64_t)sw.enable << U301_GPIO_ENABLE;
        g |= (uint64_t)(((t >= OUT_DELAY ? hb_b : hb_a) >> sw.hb_bit) & 1u) << U301_GPIO_HEARTBEAT;
        if (cal && sw.wire) {
            g |= (uint64_t)(t >= sw.cal_delay ? level : !level) << U301_GPIO_CAL_IN;
        }
        s[i] = g;
    }
}

void u301_hw_edge_end(void) {
    edge_on = false;
}

// ---------------------------------------------------------------------------
// Scenarios.

static int failures;

#define CHECK(cond, ...)                   \
    do {                                   \
        if (cond) {                        \
            printf("  PASS: " __VA_ARGS__); \
        } else {                           \
            printf("  FAIL: " __VA_ARGS__); \
            failures++;                    \
        }                                  \
        printf("\n");                      \
    } while (0)

static void reset_sw(void) {
    sw.enable = true;
    sw.wire = true;
    sw.fault = FAULT_NONE;
    sw.hb_bit = 20;
    sw.pulse = 1;
    sw.cal_delay = CAL_DELAY;
    sw.first_k = -4;
    u301_hw_enter();
}

static u301_logic_t lr;
static u301_timing_t tr;

static unsigned input_of(const char *name) {
    for (unsigned i = 0; i < U301_N_INPUTS; i++) {
        if (!strcmp(name, u301_input_names[i])) {
            return i;
        }
    }
    abort();
}

static uint32_t glitches(const u301_tout_t *t) {
    return t->glitch_low + t->glitch_high + t->glitch_steps;
}

// Every output measured with min = max = clocks, or not changed at all;
// no early, late or glitch.
static bool timing_clean(const u301_timing_t *r, unsigned o_slow, int32_t slow, int32_t fast, unsigned *n_out) {
    *n_out = 0;
    for (unsigned o = 0; o < U301_N_OUTPUTS; o++) {
        const u301_tout_t *t = &r->o[o];
        if (t->early || t->late || glitches(t)) {
            return false;
        }
        const int32_t want = o == o_slow ? slow : fast;
        for (unsigned e = 0; e < 2; e++) {
            if (t->n[e] && (t->min[e] != want || t->max[e] != want)) {
                return false;
            }
        }
        *n_out += t->n[0] || t->n[1];
    }
    return true;
}

// One line per vector, as hardware/main-board/cpld/test/check.py reads them.
static void dump(void) {
    u301_ref_init();
    char line[U301_N_OUTPUTS + 2];
    line[U301_N_OUTPUTS] = '\n';
    line[U301_N_OUTPUTS + 1] = 0;
    for (uint32_t v = 0; v < U301_VECTORS; v++) {
        const uint32_t o = u301_ref(v, true);
        for (unsigned k = 0; k < U301_N_OUTPUTS; k++) {
            line[k] = (char)('0' + ((o >> k) & 1u));
        }
        fputs(line, stdout);
    }
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--dump")) {
        dump();
        return 0;
    }
    printf("u301 mode against a software U301\n");

    reset_sw();
    printf("good U301\n");
    u301_logic(0, 0, 100, &lr);
    CHECK(lr.vectors == U301_VECTORS && lr.errors == 0 && lr.enable, "logic: %lu vectors, %lu errors",
          (unsigned long)lr.vectors, (unsigned long)lr.errors);
    uint32_t lo, hi;
    bool at_most;
    const bool cal_ok = u301_cal(16, &lo, &hi, &at_most);
    CHECK(cal_ok && !at_most && lo == CAL_DELAY && hi == CAL_DELAY && u301_cal_clocks == CAL_DELAY,
          "cal: %lu to %lu clocks through the wire", (unsigned long)lo, (unsigned long)hi);
    u301_heartbeat_t hr;
    u301_heartbeat(4u * U301_HB_EDGES, 100, &hr);
    CHECK(hr.changes >= 3 && hr.bad == 0 && hr.good == hr.changes - 1 && hr.min == U301_HB_EDGES,
          "heartbeat: %lu changes in %lu edges, %lu intervals of 2^20", (unsigned long)hr.changes,
          (unsigned long)hr.edges, (unsigned long)hr.good);
    u301_timing(U301_N_CAS, 0, 1, 48, 100, &tr);
    unsigned n_out;
    bool clean = timing_clean(&tr, U301_O_N_CASRAM, CASRAM_DELAY - CAL_DELAY, OUT_DELAY - CAL_DELAY, &n_out);
    CHECK(clean && tr.bases == U301_VECTORS / 2 && tr.casram_low == 0 && tr.o[U301_O_N_CASRAM].n[0] &&
              tr.o[U301_O_N_CASRAM].n[1] && tr.o[U301_O_GR_W].n[0] && n_out == 2,
          "timing n_cas, all 2^20 settings: ~CASRAM %ld clocks (%lu falls, %lu rises), GR/~W %ld, nothing else",
          (long)tr.o[U301_O_N_CASRAM].min[0], (unsigned long)tr.o[U301_O_N_CASRAM].n[0],
          (unsigned long)tr.o[U301_O_N_CASRAM].n[1], (long)tr.o[U301_O_GR_W].min[0]);
    u301_timing(input_of("a12"), 4096, 7, 48, 100, &tr);
    clean = timing_clean(&tr, U301_N_OUTPUTS, 0, OUT_DELAY - CAL_DELAY, &n_out);
    if (getenv("U301_DEBUG")) {
        for (unsigned o = 0; o < U301_N_OUTPUTS; o++) {
            const u301_tout_t *t = &tr.o[o];
            printf("    %s n=%lu/%lu min=%ld/%ld max=%ld/%ld early=%lu late=%lu glitch=%lu\n", u301_output_names[o],
                   (unsigned long)t->n[0], (unsigned long)t->n[1], (long)t->min[0], (long)t->min[1], (long)t->max[0],
                   (long)t->max[1], (unsigned long)t->early, (unsigned long)t->late, (unsigned long)glitches(t));
        }
    }
    CHECK(clean && tr.o[U301_O_N_VIC].n[0] && tr.o[U301_O_N_CIA1].n[0] && tr.o[U301_O_N_CASRAM].n[0] &&
              tr.o[U301_O_N_CHAROM].n[0] && tr.o[U301_O_GR_W].n[0] && !tr.o[U301_O_N_KERNAL].n[0],
          "timing a12, 4096 settings: %u outputs switch (not ~KERNAL), all %d clocks", n_out,
          OUT_DELAY - CAL_DELAY);

    u301_timing(U301_N_DMA, 4096, 3, 48, 100, &tr);
    clean = timing_clean(&tr, U301_N_OUTPUTS, 0, OUT_DELAY - CAL_DELAY, &n_out);
    CHECK(clean && tr.o[U301_O_CAEC].n[0] && tr.o[U301_O_CAEC].n[1] && tr.o[U301_O_RDY].n[0] && n_out == 2,
          "timing n_dma (GPIO6): CAEC and RDY (GPIO36, GPIO37) switch, %d clocks", OUT_DELAY - CAL_DELAY);
    u301_timing(U301_AEC, 4096, 5, 48, 100, &tr);
    clean = timing_clean(&tr, U301_N_OUTPUTS, 0, OUT_DELAY - CAL_DELAY, &n_out);
    CHECK(clean && tr.o[U301_O_N_VIC].n[0] && tr.o[U301_O_N_AEC].n[0] && tr.o[U301_O_AEC_N_OE].n[1],
          "timing aec (GPIO35): ~VIC (GPIO10), ~AEC and AEC_~OE switch, %u outputs", n_out);

    printf("wrong equation: ~BASIC without R/~W\n");
    reset_sw();
    sw.fault = FAULT_BASIC_NO_RW;
    u301_logic(0, 0, 100, &lr);
    unsigned others = 0;
    for (unsigned o = 0; o < U301_N_OUTPUTS; o++) {
        others += o != U301_O_N_BASIC && lr.err[o];
    }
    CHECK(lr.errors > 0 && lr.err[U301_O_N_BASIC] == lr.errors && others == 0 && lr.n_fail == U301_MAX_FAILS,
          "logic: %lu errors, all on n_basic", (unsigned long)lr.errors);

    printf("one wrong vector\n");
    reset_sw();
    sw.fault = FAULT_ONE_VECTOR;
    u301_logic(0, 0, 100, &lr);
    CHECK(lr.errors == 1 && lr.err[U301_O_N_VIC] == 1 && lr.n_fail == 1 && lr.fail[0].v == ONE_VECTOR,
          "logic: %lu error, at v=0x%06lx", (unsigned long)lr.errors,
          (unsigned long)(lr.n_fail ? lr.fail[0].v : 0));

    printf("PLA_ENABLE low\n");
    reset_sw();
    sw.enable = false;
    u301_logic(0, 0, 100, &lr);
    CHECK(lr.errors == 0 && !lr.enable, "logic: all high, %lu errors", (unsigned long)lr.errors);
    u301_timing(U301_N_CAS, 4096, 1, 48, 100, &tr);
    clean = timing_clean(&tr, U301_N_OUTPUTS, 0, 0, &n_out);
    CHECK(clean && n_out == 0 && !tr.enable, "timing n_cas: no output switches");
    printf("  (PLA_ENABLE high again)\n");

    printf("~CASRAM low pulse after an address change\n");
    reset_sw();
    sw.fault = FAULT_CASRAM_GLITCH;
    u301_timing(input_of("a12"), 4096, 7, 48, 100, &tr);
    CHECK(tr.casram_low > 0 && tr.o[U301_O_N_CASRAM].glitch_low == tr.casram_low, "timing a12: casram_low=%lu",
          (unsigned long)tr.casram_low);

    printf("~VIC later than the window\n");
    reset_sw();
    sw.fault = FAULT_VIC_LATE;
    u301_timing(input_of("a12"), 4096, 7, 48, 100, &tr);
    CHECK(tr.o[U301_O_N_VIC].late > 0 && tr.o[U301_O_N_VIC].n[0] == 0 && tr.o[U301_O_N_SID].late == 0,
          "timing a12: n_vic late=%lu", (unsigned long)tr.o[U301_O_N_VIC].late);

    printf("glitches: which way, how long, until when\n");
    reset_sw();
    sw.fault = FAULT_COLORAM_PULSE;
    sw.pulse = 2;
    u301_timing(U301_AEC, 4096, 5, 48, 100, &tr);
    const u301_tout_t *c = &tr.o[U301_O_N_COLORAM];
    CHECK(c->glitch_high > 0 && !c->glitch_low && !c->glitch_steps && !c->late && c->glitch_len == 2 &&
              c->glitch_end == 9 - CAL_DELAY && glitches(&tr.o[U301_O_N_VIC]) == 0,
          "timing aec: n_coloram %lu high pulses of %lu clocks, over at %ld", (unsigned long)c->glitch_high,
          (unsigned long)c->glitch_len, (long)c->glitch_end);
    sw.fault = FAULT_SID_LOW;
    sw.pulse = 5;
    u301_timing(input_of("a12"), 4096, 7, 48, 100, &tr);
    c = &tr.o[U301_O_N_SID];
    CHECK(c->glitch_low > 0 && !c->glitch_high && c->glitch_len == 5 && c->glitch_end == 12 - CAL_DELAY &&
              tr.casram_low == 0,
          "timing a12: n_sid %lu low pulses of %lu clocks", (unsigned long)c->glitch_low,
          (unsigned long)c->glitch_len);
    sw.fault = FAULT_VIC_TWO_STEPS;
    sw.pulse = 3;
    u301_timing(input_of("a12"), 4096, 7, 48, 100, &tr);
    c = &tr.o[U301_O_N_VIC];
    CHECK(c->glitch_steps > 0 && c->glitch_steps == c->n[0] + c->n[1] && c->glitch_len == 4 &&
              c->min[0] == 10 - CAL_DELAY,
          "timing a12: n_vic in two steps, %lu times, %lu clocks", (unsigned long)c->glitch_steps,
          (unsigned long)c->glitch_len);
    sw.fault = FAULT_CIA1_STUCK;
    u301_timing(input_of("a12"), 4096, 7, 48, 100, &tr);
    c = &tr.o[U301_O_N_CIA1];
    CHECK(c->late > 0 && glitches(c) == 0, "timing a12: n_cia1 does not come back: late=%lu, no glitch",
          (unsigned long)c->late);

    printf("heartbeat on bit 19\n");
    reset_sw();
    sw.hb_bit = 19;
    u301_heartbeat(4u * U301_HB_EDGES, 100, &hr);
    CHECK(hr.good == 0 && hr.bad > 0 && hr.max == U301_HB_EDGES / 2, "heartbeat: %lu intervals of %lu edges",
          (unsigned long)hr.bad, (unsigned long)hr.max);

    printf("no calibration wire\n");
    reset_sw();
    sw.wire = false;
    CHECK(!u301_cal(4, &lo, &hi, &at_most), "cal: no wire");

    printf("a wire faster than the timing's first sample\n");
    reset_sw();
    sw.cal_delay = 1;
    bool ok = u301_cal(4, &lo, &hi, &at_most);
    CHECK(ok && !at_most && lo == 1 && u301_cal_clocks == 1, "cal: %lu clock, sampled from before the edge",
          (unsigned long)lo);
    sw.first_k = 0;
    ok = u301_cal(4, &lo, &hi, &at_most);
    CHECK(ok && at_most && lo == 2, "cal: at most %lu clocks, if the samplers start at clock 2", (unsigned long)lo);

    printf(failures ? "u301sim: %d failed\n" : "u301sim: all passed\n", failures);
    return failures != 0;
}
