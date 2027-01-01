// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of loading U301 in the supervisor's start-up (#86, #257):
// firmware/supervisor/u301.c and the real loader of Compact64Ice40, against
// the iCE40 model of ice40_sim.c, first on their own and then inside the
// start-up state machine (startup.c) with a small model of the board.

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ice40_sim.h"
#include "startup.h"
#include "sv_hw.h"
#include "u301.h"

static int checks, failures;

#define CHECK(cond, ...)                                     \
    do {                                                     \
        checks++;                                            \
        if (!(cond)) {                                       \
            failures++;                                      \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__);    \
            printf(__VA_ARGS__);                             \
            printf("\n");                                    \
        }                                                    \
    } while (0)

// The image: a u301.bin given on the command line (the pipeline gives the
// one the firmware embeds), or a made-up one of the HX1K's 32,220 bytes: a
// comment, the synchronisation word, then data. `other` differs in one bit,
// so the iCE40's CRC would fail.
#define IMAGE_MAX 65536
static uint8_t image[IMAGE_MAX], other[IMAGE_MAX];
static size_t image_len = 32220;

static int make_images(const char *path) {
    if (path) {
        FILE *f = fopen(path, "rb");
        if (!f) {
            perror(path);
            return -1;
        }
        image_len = fread(image, 1, sizeof(image), f);
        const bool too_big = !feof(f);
        fclose(f);
        if (too_big || image_len < 1024) {
            fprintf(stderr, "%s: not a u301.bin (%zu bytes)\n", path, image_len);
            return -1;
        }
        printf("image %s, %zu bytes\n", path, image_len);
    } else {
        const uint8_t head[] = {0xff, 0x00, 'u', '3', '0', '1', 0x00, 0xff, 0x7e, 0xaa, 0x99, 0x7e};
        for (size_t i = 0; i < image_len; i++) {
            image[i] = (uint8_t)(i * 37u + 11u);
        }
        memcpy(image, head, sizeof(head));
    }
    memcpy(other, image, image_len);
    other[image_len / 2] ^= 0x10;
    return 0;
}

// Set in main(): on the host spi1 is not a constant.
static ice40_config_t cfg;

// ---- The loader on its own ---------------------------------------------------

static void test_load(void) {
    sv_u301_t u = {0};
    ice40_sim_reset(image, image_len);
    CHECK(sv_u301_load(&u, &cfg, image, image_len) == SV_PASS, "a good image loads: %s",
          ice40_status_name(u.last.status));
    CHECK(ice40.cdone && ice40.loads == 1 && u.failed == 0 && u.loads == 1 && u.failures == 0,
          "CDONE high after one attempt: loads %u failed %u", ice40.loads, u.failed);
    CHECK(ice40.creset && ice40.ss_now, "PLA_RESET and SPI_SS stay driven high");
    CHECK(ice40.dma_claimed == 0, "the DMA channel is released: %d", ice40.dma_claimed);
    CHECK(ice40.spi_released && ice40_sim_driven_high(cfg.sck) && ice40_sim_driven_high(cfg.sdi),
          "SPI1 is released, SCK and SDI stay driven high");
    CHECK(u.last.total_us > 1200 && u.last.total_us < 30000, "about 15 ms: %lu us", (unsigned long)u.last.total_us);

    // Rejected by the iCE40 (one bit wrong): three attempts, then U301 is
    // left in reset.
    ice40_sim_reset(image, image_len);
    u = (sv_u301_t){0};
    CHECK(sv_u301_load(&u, &cfg, other, image_len) == SV_FAIL, "a rejected image fails");
    CHECK(u.failed == SV_U301_ATTEMPTS && u.last.status == ICE40_ERR_NO_CDONE && u.failures == 1,
          "after %u attempts (%u), no-cdone: %s", SV_U301_ATTEMPTS, u.failed, ice40_status_name(u.last.status));
    CHECK(!ice40.creset && !ice40.cdone, "PLA_RESET low, U301 unconfigured");
    CHECK(!ice40.spi_released, "SPI1 only released after a success");

    // Two bad attempts, then a good one.
    ice40_sim_reset(image, image_len);
    ice40.attempts_to_fail = 2;
    u = (sv_u301_t){0};
    CHECK(sv_u301_load(&u, &cfg, image, image_len) == SV_PASS && u.failed == 2,
          "the third attempt loads: failed %u, %s", u.failed, ice40_status_name(u.last.status));

    // CDONE stuck high (wiring): no attempt can succeed.
    ice40_sim_reset(image, image_len);
    ice40.cdone_stuck = true;
    u = (sv_u301_t){0};
    CHECK(sv_u301_load(&u, &cfg, image, image_len) == SV_FAIL && u.last.status == ICE40_ERR_CDONE_HIGH,
          "CDONE stuck high: %s", ice40_status_name(u.last.status));

    // No synchronisation word: one attempt only, nothing sent.
    ice40_sim_reset(image, image_len);
    static uint8_t junk[64];
    u = (sv_u301_t){0};
    CHECK(sv_u301_load(&u, &cfg, junk, sizeof(junk)) == SV_FAIL && u.last.status == ICE40_ERR_IMAGE && u.failed == 1,
          "not an image: %s after %u attempt(s)", ice40_status_name(u.last.status), u.failed);
}

// ---- Inside the start-up -----------------------------------------------------

static struct {
    uint32_t now;
    bool out[SV_OUT_COUNT];
    // In events (seq), not ms: several happen in one step.
    uint32_t seq;
    uint32_t first_high[SV_OUT_COUNT], last_low[SV_OUT_COUNT];
    uint32_t t_power;
    bool clocks_on;
    const uint8_t *load;  // the image sv_hw_u301_load() sends
    uint32_t t_load;  // seq of the last load
    unsigned u301_calls;
} b;

#define NEVER 0xFFFFFFFFu

static sv_u301_t u301;
static sv_t sv;

static void board_reset(const uint8_t *load) {
    memset(&b, 0, sizeof(b));
    for (unsigned i = 0; i < SV_OUT_COUNT; i++) {
        b.first_high[i] = b.last_low[i] = NEVER;
    }
    b.now = 1000;
    b.t_power = NEVER;
    b.t_load = NEVER;
    b.load = load;
    u301 = (sv_u301_t){0};
    ice40_sim_reset(image, image_len);
}

static bool rails(void) {
    return b.out[SV_OUT_POWER_ON] && b.t_power != NEVER && b.now - b.t_power >= 3;
}

uint32_t sv_hw_now_ms(void) {
    return b.now;
}
void sv_hw_set(sv_out_t out, bool level) {
    if (out == SV_OUT_POWER_ON && level && !b.out[out]) {
        b.t_power = b.now;
    }
    b.seq++;
    if (level && b.first_high[out] == NEVER) {
        b.first_high[out] = b.seq;
    }
    if (!level) {
        b.last_low[out] = b.seq;
    }
    b.out[out] = level;
}
bool sv_hw_get(sv_in_t in) {
    switch (in) {
    case SV_IN_RESET_LINE:
        return rails() && !b.out[SV_OUT_RESET_HOLD];
    case SV_IN_PGOOD:
    case SV_IN_CAN5V:
    case SV_IN_9V:
        return rails();
    case SV_IN_CDONE:
        return ice40_cdone(&cfg);
    default:
        return false;
    }
}
bool sv_hw_reset_fell(bool clear) {
    (void)clear;
    return false;  // nothing outside pulls it here
}
uint32_t sv_hw_count_edges(sv_in_t in, uint32_t window_us) {
    (void)in;
    return b.clocks_on && rails() ? (uint32_t)((uint64_t)sv.cfg.phi0_hz * window_us / 1000000u) : 0;
}
void sv_hw_standard(int *standard, uint32_t *phi0_hz) {
    (void)standard;
    (void)phi0_hz;
}
sv_result_t sv_hw_clock_program(int standard) {
    (void)standard;
    return SV_PASS;
}
sv_result_t sv_hw_clock_outputs(bool on) {
    b.clocks_on = on;
    return SV_PASS;
}
// As hw.cpp's, with the model's pins.
sv_result_t sv_hw_u301_load(void) {
    b.u301_calls++;
    b.t_load = ++b.seq;
    return sv_u301_load(&u301, &cfg, b.load, image_len);
}
sv_result_t sv_hw_controllers_ready(uint8_t run, unsigned *which) {
    (void)run;
    *which = 0;
    return SV_SKIP;
}
sv_result_t sv_hw_rom_check(bool stubs, unsigned *which) {
    (void)stubs;
    *which = 0;
    return SV_SKIP;
}
sv_result_t sv_hw_version_check(uint8_t run, unsigned *which) {
    (void)run;
    *which = 0;
    return SV_SKIP;
}
void sv_hw_controller_settings(uint8_t run, int standard) {
    (void)run;
    (void)standard;
}
// The hooks of #111 (cold reset, activity, boot reason); not used here.
sv_result_t sv_hw_clear_ram(bool start, uint32_t left_ms) {
    (void)left_ms;
    (void)start;
    return SV_PASS;
}
uint32_t sv_hw_activity(void) {
    return 0;
}
sv_boot_reason_t sv_hw_boot_reason(void) {
    return SV_BOOT_POWER_ON;
}
static bool verbose;
void sv_hw_log(const char *line) {
    if (verbose) {
        printf("    t=%lu %s\n", (unsigned long)b.now, line);
    }
}

static bool run_until(sv_state_t state, uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
        if (sv.state == state) {
            return true;
        }
        sv_step(&sv);
        b.now++;
    }
    return sv.state == state;
}

static void test_startup(void) {
    board_reset(image);
    sv_init(&sv, NULL);
    CHECK(run_until(SV_RUNNING, 3000), "the start-up loads U301 and runs: %s error %d", sv_state_name(sv.state),
          sv.error);
    CHECK(b.u301_calls == 1 && sv.u301_loaded && ice40.cdone, "loaded once, CDONE high");
    CHECK(b.t_load < b.first_high[SV_OUT_POWER_ON], "U301 is loaded before POWER_ON");
    CHECK(b.first_high[SV_OUT_RUN_U1401] > b.t_load, "and before the controllers run");
    CHECK(b.first_high[SV_OUT_PLA_ENABLE] != NEVER && b.first_high[SV_OUT_PLA_ENABLE] < b.last_low[SV_OUT_RESET_HOLD],
          "PLA_ENABLE high before ~RESET is released");
    CHECK(ice40.creset, "PLA_RESET stays high while running");
    // A restart loads it again.
    sv_request_restart(&sv);
    sv_step(&sv);
    CHECK(run_until(SV_RUNNING, 3000) && b.u301_calls == 2 && u301.loads == 2, "loaded again after a restart: %u",
          b.u301_calls);

    // An image that U301 rejects: code 31, nothing switched on.
    board_reset(other);
    sv_init(&sv, NULL);
    CHECK(run_until(SV_FAULT, 3000) && sv.error == SV_ERR_U301, "a failed load: %s error %d",
          sv_state_name(sv.state), sv.error);
    CHECK(u301.failed == SV_U301_ATTEMPTS, "after %u attempts", u301.failed);
    CHECK(b.first_high[SV_OUT_POWER_ON] == NEVER && b.first_high[SV_OUT_PLA_ENABLE] == NEVER &&
              b.first_high[SV_OUT_RUN_U1401] == NEVER && b.first_high[SV_OUT_RUN_CIA1] == NEVER &&
              b.first_high[SV_OUT_RUN_CIA2] == NEVER,
          "no rail, no PLA_ENABLE, no controller");
    CHECK(b.out[SV_OUT_RESET_HOLD] && !ice40.creset, "~RESET held, U301 in reset");

    // A bad first attempt does not stop the start-up.
    board_reset(image);
    ice40.attempts_to_fail = 1;
    sv_init(&sv, NULL);
    CHECK(run_until(SV_RUNNING, 3000) && u301.failed == 1, "one failed attempt, then running: %s, %u failed",
          sv_state_name(sv.state), u301.failed);
}

// The supervisor is reset while it loads U301, which keeps its power in a short
// dip and waits for the rest of the image (#111). The next start-up has to begin
// from U301's reset.
static void test_cut_off(void) {
    static unsigned wrong, cuts;  // static: longjmp() leaves them alone
    static size_t at;
    static bool high;
    for (at = 0; at <= image_len + 64; at += at < 300 || at > image_len - 40 ? 1 : 997) {
        board_reset(image);
        ice40_sim_stop_after(at);
        sv_init(&sv, NULL);
        const bool cut = !setjmp(ice40_sim_stopped) && run_until(SV_POWER_UP, 3000) ? false : true;
        cuts += cut;
        ice40_sim_release_pins(high);
        high = !high;
        b.out[SV_OUT_POWER_ON] = b.out[SV_OUT_PLA_ENABLE] = false;
        b.now += 130;  // U1305
        u301 = (sv_u301_t){0};
        sv_init(&sv, NULL);
        wrong += !run_until(SV_RUNNING, 3000) || !ice40.cdone || !ice40.match || u301.failed != 0;
    }
    CHECK(cuts > 300 && wrong == 0, "%u cuts, %u start-ups after them failed", cuts, wrong);
}

// u301_test [-v] [u301.bin]
int main(int argc, char **argv) {
    const char *path = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) {
            verbose = true;
        } else {
            path = argv[i];
        }
    }
    if (make_images(path)) {
        return EXIT_FAILURE;
    }
    cfg = (ice40_config_t)ICE40_CONFIG_U301;
    const struct {
        const char *name;
        void (*fn)(void);
    } tests[] = {
        {"U301 loader", test_load},
        {"U301 in the start-up", test_startup},
        {"U301: a load that is cut off", test_cut_off},
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        const int before = failures;
        printf("%s\n", tests[i].name);
        tests[i].fn();
        if (failures != before) {
            printf("  %d failed\n", failures - before);
        }
    }
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
