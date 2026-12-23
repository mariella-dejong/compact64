// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of the iCE40 loader (firmware/libraries/Compact64Ice40, #86).
// The loader runs against stand-ins for the Pico SDK (stubs/) and a model
// of the iCE40's slave SPI configuration port, which checks the rules of
// Lattice FPGA-TN-02001 and FPGA-DS-02029 as the loader drives the pins:
//
//   - SPI mode 3, most significant bit first, 1 to 25 MHz;
//   - CRESET_B low for at least 200 ns, SPI_SS low when it rises;
//   - no clock within 1200 us after CRESET_B rises;
//   - at least 8 clocks with SPI_SS high, then SPI_SS low and the image,
//     byte for byte;
//   - SPI_SS still low for at least 100 clocks after the image, then
//     SPI_SS high before CDONE is read (appendix A, table A.1 and its
//     sample code), and at least 49 clocks after CDONE is high.
//
// It also runs the failure cases: an image the iCE40 rejects, CDONE stuck
// high, a slow CDONE, bad arguments, no free DMA channel, and retries.
//
// The model takes bytes, not single SCK edges: it cannot check that the
// clock does not pause during the image, nor setup and hold times. Those
// are for the test board (#225).

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ice40_load.h"

// ---- Simulated time, pins and SPI ------------------------------------------

uint64_t sim_ns;

struct spi_inst {
    int index;
};
static struct spi_inst spi_blocks[2] = {{0}, {1}};
spi_inst_t *const spi0 = &spi_blocks[0];
spi_inst_t *const spi1 = &spi_blocks[1];
static spi_hw_t spi_regs = {SPI_SSPSR_TFE_BITS, 0, 0};

static struct {
    bool out[NUM_BANK0_GPIOS];
    bool dir[NUM_BANK0_GPIOS];
    int fn[NUM_BANK0_GPIOS];
    int pull[NUM_BANK0_GPIOS];  // 1 up, -1 down, 0 none; gpio_init leaves the reset pull-down
} pins;

static uint32_t spi_hz;
static bool spi_mode3, spi_msb, spi_bits8;
static int dma_free = 4;
static int dma_claimed;

// Board pins of the test (U301's, as on the supervisor).
static ice40_config_t cfg = ICE40_CONFIG_U301;

// ---- The iCE40 model --------------------------------------------------------

enum state { RESET, CLEARING, DUMMY, IMAGE, AFTER, RUNNING };

static struct {
    // Faults to put in
    bool reject;           // the CRC fails: CDONE never rises
    bool cdone_stuck;      // CDONE high all the time (wiring)
    unsigned cdone_after;  // clocks after the image before CDONE goes high
    // State
    enum state state;
    bool creset, ss;
    uint64_t creset_fall, creset_rise;
    unsigned dummy_clocks, after_clocks, clocks_at_cdone;
    bool cdone, cdone_read_high;
    unsigned cdone_reads_before;  // clocks after the image when CDONE was first read high
    unsigned ss_rose_after;       // clocks after the image when SPI_SS rose
    size_t received;
    const uint8_t *expect;
    size_t expect_len;
    bool mismatch;
    int violations;
    char first_violation[200];
} m;

static void violation(const char *fmt, ...) {
    m.violations++;
    if (m.violations == 1) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(m.first_violation, sizeof(m.first_violation), fmt, ap);
        va_end(ap);
    }
}

// The level of a line, as the iCE40 sees it.
static bool line(uint gpio) {
    if (pins.dir[gpio] && pins.fn[gpio] == GPIO_FUNC_SIO) {
        return pins.out[gpio];
    }
    if (gpio == cfg.creset) {
        return false;  // R307 pull-down
    }
    return pins.pull[gpio] > 0;
}

static void model_pins(void) {
    const bool creset = line(cfg.creset);
    const bool ss = line(cfg.ss);
    if (m.creset && !creset) {
        m.creset_fall = sim_ns;
        m.state = RESET;
        m.cdone = false;
    }
    if (!m.creset && creset) {
        m.creset_rise = sim_ns;
        if (sim_ns - m.creset_fall < 200) {
            violation("CRESET_B low for only %llu ns", (unsigned long long)(sim_ns - m.creset_fall));
        }
        if (ss) {
            violation("SPI_SS high when CRESET_B rose: the iCE40 would go to master SPI mode");
        }
        m.state = CLEARING;
        m.dummy_clocks = 0;
        m.after_clocks = 0;
        m.received = 0;
        m.mismatch = false;
        m.cdone_read_high = false;
        m.cdone_reads_before = 0;
        m.ss_rose_after = 0;
    }
    if (m.state == DUMMY && m.ss && !ss) {
        if (m.dummy_clocks < 8) {
            violation("only %u dummy clocks before the image", m.dummy_clocks);
        }
        m.state = IMAGE;
    }
    if (m.state == IMAGE && !m.ss && ss) {
        violation("SPI_SS raised during the image, after %zu of %zu bytes", m.received, m.expect_len);
    }
    if (m.state == AFTER && !m.ss && ss && !m.ss_rose_after) {
        // Table A.1: the image and the 100 clocks after it without a toggle.
        if (m.after_clocks < 100) {
            violation("SPI_SS raised %u clocks after the image, before 100", m.after_clocks);
        }
        m.ss_rose_after = m.after_clocks ? m.after_clocks : 1;
    }
    m.creset = creset;
    m.ss = ss;
}

static void model_byte(uint8_t b) {
    if (!spi_mode3 || !spi_msb || !spi_bits8) {
        violation("SPI not in mode 3, 8 bits, MSB first");
    }
    if (spi_hz < 1000000u || spi_hz > 25000000u) {
        violation("SPI clock %u Hz", (unsigned)spi_hz);
    }
    if (pins.fn[cfg.sck] != GPIO_FUNC_SPI || pins.fn[cfg.sdi] != GPIO_FUNC_SPI) {
        violation("clocks while SCK or SDI is not on the SPI block");
    }
    sim_ns += 8000000000ull / spi_hz;
    switch (m.state) {
    case RESET:
        violation("clocks while CRESET_B is low");
        break;
    case CLEARING:
        if (sim_ns - m.creset_rise < 1200000ull + 8000000000ull / spi_hz) {
            violation("first clock %llu us after CRESET_B rose",
                      (unsigned long long)((sim_ns - m.creset_rise) / 1000));
        }
        if (!m.ss) {
            violation("first clocks with SPI_SS low");
        }
        m.state = DUMMY;
        m.dummy_clocks = 8;
        break;
    case DUMMY:
        m.dummy_clocks += 8;
        break;
    case IMAGE:
        if (m.received >= m.expect_len || m.expect[m.received] != b) {
            m.mismatch = true;
        }
        m.received++;
        if (m.received == m.expect_len) {
            // The iCE40 knows the end of the image from its contents.
            m.state = AFTER;
            m.after_clocks = 0;
        }
        break;
    case AFTER:
        m.after_clocks += 8;
        if (!m.cdone && !m.reject && !m.mismatch && m.received == m.expect_len &&
            m.after_clocks >= m.cdone_after) {
            m.cdone = true;
            m.clocks_at_cdone = m.after_clocks;
        }
        break;
    case RUNNING:
        break;
    }
}

static bool model_cdone(void) {
    return m.cdone_stuck || m.cdone;
}

// ---- Stand-ins for the SDK ----------------------------------------------------

void gpio_init(uint gpio) {
    pins.dir[gpio] = false;
    pins.out[gpio] = false;
    pins.fn[gpio] = GPIO_FUNC_SIO;
    model_pins();
}

void gpio_put(uint gpio, bool value) {
    pins.out[gpio] = value;
    sim_ns += 5;
    model_pins();
}

bool gpio_get(uint gpio) {
    sim_ns += 5;
    if (gpio == cfg.cdone) {
        const bool v = model_cdone();
        if (m.state == AFTER && !m.cdone_read_high) {
            if (m.after_clocks < 100) {
                violation("CDONE read after only %u clocks", m.after_clocks);
            }
            // Not a rule of the iCE40, but the order of appendix A's sample
            // code, which the loader follows.
            if (!m.ss) {
                violation("CDONE read while SPI_SS is still low");
            }
            if (v) {
                m.cdone_read_high = true;
                m.cdone_reads_before = m.after_clocks;
            }
        }
        return v;
    }
    if (gpio == cfg.sdo) {
        // SPI_SO: not driven in reset, high once the memory is cleared.
        if (m.state == RESET || (m.state == CLEARING && sim_ns - m.creset_rise < 800000)) {
            return pins.pull[gpio] > 0;
        }
        return true;
    }
    return line(gpio);
}

void gpio_set_dir(uint gpio, bool out) {
    pins.dir[gpio] = out;
    model_pins();
}

void gpio_set_function(uint gpio, enum gpio_function fn) {
    pins.fn[gpio] = fn;
    model_pins();
}

void gpio_disable_pulls(uint gpio) {
    pins.pull[gpio] = 0;
}

void gpio_pull_down(uint gpio) {
    pins.pull[gpio] = -1;
}

uint spi_get_index(const spi_inst_t *spi) {
    return (uint)spi->index;
}

// As the SDK's spi_set_baudrate(): the fastest clock at or below the one
// asked for, from a 150 MHz peripheral clock, an even prescaler 2 to 254
// and a divider 1 to 256.
uint spi_init(spi_inst_t *spi, uint baudrate) {
    (void)spi;
    const uint32_t fin = 150000000u;
    uint32_t best = 0;
    for (uint32_t pre = 2; pre <= 254; pre += 2) {
        for (uint32_t post = 1; post <= 256; post++) {
            const uint32_t f = fin / (pre * post);
            if (f <= baudrate && f > best) {
                best = f;
            }
        }
    }
    spi_hz = best;
    spi_mode3 = spi_msb = false;
    spi_bits8 = true;
    return best;
}

void spi_set_format(spi_inst_t *spi, uint bits, spi_cpol_t cpol, spi_cpha_t cpha, spi_order_t order) {
    (void)spi;
    spi_bits8 = bits == 8;
    spi_mode3 = cpol == SPI_CPOL_1 && cpha == SPI_CPHA_1;
    spi_msb = order == SPI_MSB_FIRST;
}

int spi_write_blocking(spi_inst_t *spi, const uint8_t *src, size_t len) {
    (void)spi;
    for (size_t i = 0; i < len; i++) {
        model_byte(src[i]);
    }
    return (int)len;
}

bool spi_is_readable(const spi_inst_t *spi) {
    (void)spi;
    return false;
}

spi_hw_t *spi_get_hw(spi_inst_t *spi) {
    (void)spi;
    return &spi_regs;
}

uint spi_get_dreq(spi_inst_t *spi, bool is_tx) {
    return (uint)(spi->index * 2 + (is_tx ? 0 : 1));
}

int dma_claim_unused_channel(bool required) {
    (void)required;
    if (dma_free == 0) {
        return -1;
    }
    dma_free--;
    dma_claimed++;
    return 0;
}

void dma_channel_unclaim(uint channel) {
    (void)channel;
    dma_free++;
    dma_claimed--;
}

dma_channel_config dma_channel_get_default_config(uint channel) {
    (void)channel;
    return (dma_channel_config){0};
}

void channel_config_set_transfer_data_size(dma_channel_config *c, enum dma_channel_transfer_size size) {
    if (size != DMA_SIZE_8) {
        violation("DMA not in bytes");
    }
    (void)c;
}

void channel_config_set_read_increment(dma_channel_config *c, bool incr) {
    if (!incr) {
        violation("DMA does not step through the image");
    }
    (void)c;
}

void channel_config_set_write_increment(dma_channel_config *c, bool incr) {
    if (incr) {
        violation("DMA steps the SPI data register");
    }
    (void)c;
}

void channel_config_set_dreq(dma_channel_config *c, uint dreq) {
    if (dreq != spi_get_dreq(cfg.spi, true)) {
        violation("DMA paced by the wrong DREQ");
    }
    (void)c;
}

void dma_channel_configure(uint channel, const dma_channel_config *config, volatile void *write_addr,
                           const volatile void *read_addr, uint32_t transfer_count, bool trigger) {
    (void)channel;
    (void)config;
    if (write_addr != &spi_regs.dr) {
        violation("DMA does not write the SPI data register");
    }
    if (!trigger) {
        violation("DMA not started");
    }
    const volatile uint8_t *p = read_addr;
    for (uint32_t i = 0; i < transfer_count; i++) {
        model_byte(p[i]);
    }
}

bool dma_channel_is_busy(uint channel) {
    (void)channel;
    return false;
}

void dma_channel_abort(uint channel) {
    (void)channel;
}

uint32_t time_us_32(void) {
    return (uint32_t)(sim_ns / 1000);
}

void busy_wait_us_32(uint32_t us) {
    sim_ns += (uint64_t)us * 1000;
}

void tight_loop_contents(void) {
    sim_ns += 100;
}

// ---- Tests ------------------------------------------------------------------

static uint8_t *image;
static size_t image_len;
static int failures;

// Without a file: the size of the HX1K's image, the header icepack writes,
// and pseudo-random bytes. The model only compares bytes.
static void make_image(void) {
    static const uint8_t head[8] = {0xff, 0x00, 0x00, 0xff, 0x7e, 0xaa, 0x99, 0x7e};
    image_len = 32220;
    image = malloc(image_len);
    uint32_t x = 1;
    for (size_t i = 0; i < image_len; i++) {
        x = x * 1103515245u + 12345u;
        image[i] = i < sizeof(head) ? head[i] : (uint8_t)(x >> 16);
    }
}

static void load_image(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        exit(2);
    }
    image = malloc(65536);
    image_len = fread(image, 1, 65536, f);
    fclose(f);
}

static void reset_model(void) {
    memset(&m, 0, sizeof(m));
    m.cdone_after = 40;
    m.expect = image;
    m.expect_len = image_len;
    m.creset = false;
    // As at power-up: every pin an input with the pad's pull-down.
    for (uint i = 0; i < NUM_BANK0_GPIOS; i++) {
        pins.dir[i] = false;
        pins.out[i] = false;
        pins.fn[i] = 0;
        pins.pull[i] = -1;
    }
    cfg = (ice40_config_t)ICE40_CONFIG_U301;
}

static void check(bool ok, const char *name, const char *what) {
    if (!ok) {
        printf("FAIL %s: %s\n", name, what);
        failures++;
    }
}

static void expect_clean(const char *name) {
    if (m.violations) {
        printf("FAIL %s: %d rule violations, first: %s\n", name, m.violations, m.first_violation);
        failures++;
    }
    check(dma_claimed == 0, name, "DMA channel not released");
}

static void print_result(const char *name, const ice40_result_t *r) {
    printf("%-22s %-10s spi_hz=%u dma=%d clear_us=%u image_us=%u cdone_clocks=%u total_us=%u",
           name, ice40_status_name(r->status), (unsigned)r->spi_hz, r->dma, (unsigned)r->clear_us,
           (unsigned)r->image_us, (unsigned)r->cdone_clocks, (unsigned)r->total_us);
    if (r->sdo_valid) {
        printf(" sdo_reset=%d sdo_clear=%d", r->sdo_in_reset, r->sdo_after_clear);
    }
    printf("\n");
}

static void test_ok(const char *name, uint32_t hz) {
    reset_model();
    cfg.spi_hz = hz;
    ice40_result_t r;
    const ice40_status_t s = ice40_load(&cfg, image, image_len, &r);
    print_result(name, &r);
    expect_clean(name);
    check(s == ICE40_OK && r.status == ICE40_OK, name, "status not ok");
    check(m.received == image_len && !m.mismatch, name, "the iCE40 did not get the image byte for byte");
    check(m.cdone && m.state == AFTER, name, "CDONE not high");
    check(m.after_clocks - m.cdone_reads_before >= 49, name, "fewer than 49 clocks after CDONE read high");
    check(m.after_clocks - m.clocks_at_cdone >= 49, name, "fewer than 49 clocks after CDONE rose");
    check(m.after_clocks >= 100, name, "fewer than 100 clocks after the image");
    check(m.ss_rose_after >= 100, name, "SPI_SS not held low for 100 clocks after the image");
    check(line(cfg.creset) && pins.dir[cfg.creset], name, "CRESET_B not driven high afterwards");
    check(line(cfg.ss), name, "SPI_SS not high afterwards");
    check(r.clear_us >= 1200, name, "clear time below 1200 us");
    check(r.sdo_valid && !r.sdo_in_reset && r.sdo_after_clear, name, "SPI_SO diagnostic");
    check(r.dma, name, "not sent by DMA");
}

static void test_reject(void) {
    const char *name = "rejected image";
    reset_model();
    m.reject = true;
    ice40_result_t r;
    const ice40_status_t s = ice40_load(&cfg, image, image_len, &r);
    print_result(name, &r);
    expect_clean(name);
    check(s == ICE40_ERR_NO_CDONE, name, "not no-cdone");
    check(!line(cfg.creset) && pins.dir[cfg.creset], name, "CRESET_B not driven low after the failure");
    check(r.total_us >= 1200 + 1000, name, "gave up on CDONE too early");
}

static void test_corrupt(void) {
    // A flipped bit: the model compares with the good image, as the CRC would.
    const char *name = "corrupt image";
    reset_model();
    uint8_t *bad = malloc(image_len);
    memcpy(bad, image, image_len);
    bad[image_len / 2] ^= 0x10;
    ice40_result_t r;
    const ice40_status_t s = ice40_load(&cfg, bad, image_len, &r);
    print_result(name, &r);
    expect_clean(name);
    check(s == ICE40_ERR_NO_CDONE, name, "not no-cdone");
    free(bad);
}

static void test_stuck(void) {
    const char *name = "CDONE stuck high";
    reset_model();
    m.cdone_stuck = true;
    ice40_result_t r;
    const ice40_status_t s = ice40_load(&cfg, image, image_len, &r);
    print_result(name, &r);
    expect_clean(name);
    check(s == ICE40_ERR_CDONE_HIGH, name, "not cdone-high");
    check(m.received == 0, name, "sent the image anyway");
    check(!line(cfg.creset), name, "CRESET_B not low after the failure");
}

static void test_slow_cdone(void) {
    const char *name = "slow CDONE";
    reset_model();
    m.cdone_after = 3000;
    ice40_result_t r;
    const ice40_status_t s = ice40_load(&cfg, image, image_len, &r);
    print_result(name, &r);
    expect_clean(name);
    check(s == ICE40_OK, name, "not ok");
    check(r.cdone_clocks >= 3000, name, "cdone_clocks too low");
    check(m.after_clocks - m.cdone_reads_before >= 49, name, "fewer than 49 clocks after CDONE");
}

static void test_no_dma(void) {
    const char *name = "no DMA channel";
    reset_model();
    dma_free = 0;
    ice40_result_t r;
    const ice40_status_t s = ice40_load(&cfg, image, image_len, &r);
    dma_free = 4;
    print_result(name, &r);
    check(m.violations == 0, name, m.first_violation);
    check(s == ICE40_OK && !r.dma, name, "not ok without DMA");
    check(m.received == image_len && !m.mismatch, name, "image not received");
}

static void test_args(void) {
    const char *name = "bad arguments";
    ice40_result_t r;
    reset_model();
    cfg.spi_hz = 26000000;
    check(ice40_load(&cfg, image, image_len, &r) == ICE40_ERR_ARGS, name, "26 MHz accepted");
    cfg.spi_hz = 999999;
    check(ice40_load(&cfg, image, image_len, &r) == ICE40_ERR_ARGS, name, "below 1 MHz accepted");
    reset_model();
    cfg.sck = 45;  // CSn, not SCK
    check(ice40_load(&cfg, image, image_len, &r) == ICE40_ERR_ARGS, name, "wrong SCK pin accepted");
    reset_model();
    cfg.spi = spi0;  // GPIO46 and 47 are SPI1
    check(ice40_load(&cfg, image, image_len, &r) == ICE40_ERR_ARGS, name, "wrong SPI block accepted");
    reset_model();
    check(ice40_load(&cfg, image + 8, image_len - 8, &r) == ICE40_ERR_IMAGE, name, "image without sync word accepted");
    check(ice40_load(&cfg, NULL, 0, &r) == ICE40_ERR_IMAGE, name, "no image accepted");
    check(m.creset_rise == 0 && m.state == RESET, name, "touched the iCE40 on bad arguments");
    printf("%-22s ok\n", name);
}

static void test_retry(void) {
    const char *name = "retry";
    reset_model();
    // A failed load, then a retry on the same pins: the reset of the second
    // load must start a clean configuration.
    m.reject = true;
    ice40_result_t r;
    unsigned failed = 99;
    ice40_status_t s = ice40_load(&cfg, image, image_len, &r);
    check(s == ICE40_ERR_NO_CDONE, name, "first load not rejected");
    m.reject = false;
    s = ice40_load_retry(&cfg, image, image_len, 3, &r, &failed);
    print_result(name, &r);
    expect_clean(name);
    check(s == ICE40_OK && failed == 0, name, "retry after a failed load");
    m.reject = true;
    s = ice40_load_retry(&cfg, image, image_len, 3, &r, &failed);
    check(s == ICE40_ERR_NO_CDONE && failed == 3, name, "three failed attempts not counted");
    s = ice40_load_retry(&cfg, image + 8, image_len - 8, 3, &r, &failed);
    check(s == ICE40_ERR_IMAGE && failed == 1, name, "a bad image retried");
}

int main(int argc, char **argv) {
    if (argc > 2) {
        fprintf(stderr, "usage: %s [u301.bin]\n", argv[0]);
        return 2;
    }
    if (argc == 2) {
        load_image(argv[1]);
    } else {
        make_image();
    }
    printf("image %zu bytes%s\n", image_len, argc == 2 ? "" : " (made up)");
    test_ok("default clock", ICE40_SPI_HZ_DEFAULT);
    test_ok("25 MHz", 25000000);
    test_ok("1 MHz", 1000000);
    test_reject();
    test_corrupt();
    test_stuck();
    test_slow_cdone();
    test_no_dma();
    test_args();
    test_retry();
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("all tests pass\n");
    return 0;
}
