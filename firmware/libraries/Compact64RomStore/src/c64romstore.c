// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors

#include "c64romstore.h"

#include <string.h>

#include "hardware/gpio.h"
#include "pico/error.h"
#include "pico/time.h"

// AT24C256C: a write cycle takes at most 5 ms, and the part does not
// acknowledge its address meanwhile.
#define READY_TIMEOUT_US 10000u
#define READY_POLL_US 100u
#define TRIES 3u
// Bytes per read transfer: long enough that the address costs little, short
// enough that a retry is cheap.
#define READ_CHUNK 256u
// Bus clear: SCL half period as a GPIO, about 100 kHz.
#define CLEAR_HALF_US 5u

#define HEADER_CRC_AT 60u

static const uint8_t magic[4] = {'C', '6', '4', 'R'};

static const struct {
    uint16_t offset, size;
} parts[C64RS_PARTS] = {
    {0, C64RS_BASIC_SIZE},
    {C64RS_BASIC_SIZE, C64RS_KERNAL_SIZE},
    {C64RS_BASIC_SIZE + C64RS_KERNAL_SIZE, C64RS_CHAR_SIZE},
};

static uint32_t bus_baud = C64RS_BAUD;

uint32_t c64rs_crc32(const uint8_t *data, size_t len) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        c ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
        }
    }
    return ~c;
}

static void put32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

static uint32_t get32(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void count_retry(c64rs_report_t *report) {
    if (report->retries < 255) {
        report->retries++;
    }
}

static c64rs_error_t fail(c64rs_report_t *report, c64rs_error_t error, uint32_t addr) {
    report->error = error;
    report->addr = (uint16_t)addr;
    return error;
}

// One clock on SCL.
static void clock_scl(void) {
    gpio_set_dir(C64RS_SCL_PIN, GPIO_OUT);  // low
    sleep_us(CLEAR_HALF_US);
    gpio_set_dir(C64RS_SCL_PIN, GPIO_IN);
    sleep_us(CLEAR_HALF_US);
}

// Frees the bus and resets the EEPROM's interface, with the pins as
// open-drain GPIOs. U1401 may have been reset in the middle of a transfer,
// and the EEPROM keeps its power and its place in it. First up to 9 clocks
// until SDA is high. It may only be a 1 of the data then, with a 0 after it,
// so a stop condition is not sure to work: it needs a clock before it. A
// start condition works at once. Then the rest of the reset that the
// AT24C256C's datasheet gives: nine clocks with SDA high, a start and a stop.
static void bus_clear(void) {
    const unsigned scl = C64RS_SCL_PIN, sda = C64RS_SDA_PIN;
    gpio_init(scl);
    gpio_init(sda);
    gpio_pull_up(scl);
    gpio_pull_up(sda);
    gpio_put(scl, false);
    gpio_put(sda, false);
    gpio_set_dir(sda, GPIO_IN);  // released
    gpio_set_dir(scl, GPIO_IN);
    sleep_us(CLEAR_HALF_US);
    for (unsigned i = 0; i < 9 && !gpio_get(sda); i++) {
        clock_scl();
    }
    for (unsigned n = 0; n < 2; n++) {
        // Start: SDA low while SCL is high.
        gpio_set_dir(sda, GPIO_OUT);
        sleep_us(CLEAR_HALF_US);
        gpio_set_dir(scl, GPIO_OUT);
        sleep_us(CLEAR_HALF_US);
        if (n == 0) {
            gpio_set_dir(sda, GPIO_IN);
            sleep_us(CLEAR_HALF_US);
            gpio_set_dir(scl, GPIO_IN);  // the first of the nine clocks
            sleep_us(CLEAR_HALF_US);
            for (unsigned i = 0; i < 8; i++) {
                clock_scl();
            }
        }
    }
    // Stop: SDA high while SCL is high.
    gpio_set_dir(scl, GPIO_IN);
    sleep_us(CLEAR_HALF_US);
    gpio_set_dir(sda, GPIO_IN);
    sleep_us(CLEAR_HALF_US);
}

static void bus_start(i2c_inst_t *i2c) {
    bus_clear();
    i2c_init(i2c, bus_baud);
    gpio_set_function(C64RS_SDA_PIN, GPIO_FUNC_I2C);
    gpio_set_function(C64RS_SCL_PIN, GPIO_FUNC_I2C);
    gpio_pull_up(C64RS_SDA_PIN);
    gpio_pull_up(C64RS_SCL_PIN);
}

void c64rs_bus_init(i2c_inst_t *i2c, uint32_t baud) {
    bus_baud = baud ? baud : C64RS_BAUD;
    bus_start(i2c);
}

// Twice the time that `len` bytes, the device address and some room take.
static uint32_t timeout_us(size_t len) {
    return (uint32_t)((uint64_t)(len + 4) * 9u * 2u * 1000000u / bus_baud) + 500u;
}

static c64rs_error_t transfer_error(int result) {
    return result == PICO_ERROR_TIMEOUT ? C64RS_BUS_TIMEOUT : C64RS_NO_ANSWER;
}

// Waits until the EEPROM answers: at first use, as U1401 may have been reset
// during a write cycle, and after every page.
static c64rs_error_t wait_ready(i2c_inst_t *i2c, uint32_t addr, c64rs_report_t *report) {
    const uint32_t t0 = time_us_32();
    unsigned timeouts = 0;
    for (;;) {
        // A read of one byte, which cannot start a write cycle.
        uint8_t dummy;
        const int n = i2c_read_timeout_us(i2c, C64RS_ADDRESS, &dummy, 1, false, timeout_us(1));
        if (n == 1) {
            return C64RS_OK;
        }
        if (transfer_error(n) == C64RS_BUS_TIMEOUT) {
            bus_start(i2c);
            if (++timeouts == TRIES) {
                return fail(report, C64RS_BUS_TIMEOUT, addr);
            }
            count_retry(report);
        } else if (time_us_32() - t0 > READY_TIMEOUT_US) {
            return fail(report, C64RS_NO_ANSWER, addr);
        }
        sleep_us(READY_POLL_US);
    }
}

static c64rs_error_t read_once(i2c_inst_t *i2c, uint32_t addr, uint8_t *dst, size_t len) {
    const uint8_t a[2] = {(uint8_t)(addr >> 8), (uint8_t)addr};
    int n = i2c_write_timeout_us(i2c, C64RS_ADDRESS, a, 2, true, timeout_us(2));
    if (n != 2) {
        return transfer_error(n);
    }
    n = i2c_read_timeout_us(i2c, C64RS_ADDRESS, dst, len, false, timeout_us(len));
    return n == (int)len ? C64RS_OK : transfer_error(n);
}

static c64rs_error_t read_at(i2c_inst_t *i2c, uint32_t addr, uint8_t *dst, size_t len, c64rs_report_t *report) {
    while (len) {
        const size_t n = len < READ_CHUNK ? len : READ_CHUNK;
        for (unsigned attempt = 1;; attempt++) {
            const c64rs_error_t e = read_once(i2c, addr, dst, n);
            if (e == C64RS_OK) {
                break;
            }
            if (e == C64RS_BUS_TIMEOUT) {
                bus_start(i2c);  // leave a free bus, also for the next call
            }
            if (attempt == TRIES) {
                return fail(report, e, addr);
            }
            count_retry(report);
        }
        addr += n;
        dst += n;
        len -= n;
    }
    return C64RS_OK;
}

// Writes one page and waits for the end of its write cycle. A transfer that
// is cut off can leave part of the page written; the next try writes all of it.
static c64rs_error_t write_page(i2c_inst_t *i2c, uint32_t addr, const uint8_t *src, c64rs_report_t *report) {
    uint8_t buf[2 + C64RS_PAGE];
    buf[0] = (uint8_t)(addr >> 8);
    buf[1] = (uint8_t)addr;
    memcpy(buf + 2, src, C64RS_PAGE);
    for (unsigned attempt = 1;; attempt++) {
        const int n = i2c_write_timeout_us(i2c, C64RS_ADDRESS, buf, sizeof(buf), false, timeout_us(sizeof(buf)));
        const c64rs_error_t e = n == (int)sizeof(buf) ? C64RS_OK : transfer_error(n);
        if (e == C64RS_BUS_TIMEOUT) {
            bus_start(i2c);
        }
        if (e != C64RS_OK && attempt == TRIES) {
            return fail(report, e, addr);
        }
        const c64rs_error_t ready = wait_ready(i2c, addr, report);
        if (ready != C64RS_OK) {
            return ready;
        }
        if (e == C64RS_OK) {
            return C64RS_OK;
        }
        count_retry(report);
    }
}

// Compares the EEPROM with `want`, or with 0xFF if it is NULL. A difference
// is read again, as the transfer may have been at fault.
static c64rs_error_t compare(i2c_inst_t *i2c, uint32_t addr, const uint8_t *want, size_t len,
                             c64rs_report_t *report) {
    uint8_t got[C64RS_PAGE];
    for (size_t at = 0; at < len; at += C64RS_PAGE) {
        for (unsigned attempt = 1;; attempt++) {
            const c64rs_error_t e = read_at(i2c, addr + at, got, C64RS_PAGE, report);
            if (e != C64RS_OK) {
                return e;
            }
            size_t i = 0;
            while (i < C64RS_PAGE && got[i] == (want ? want[at + i] : 0xFFu)) {
                i++;
            }
            if (i == C64RS_PAGE) {
                break;
            }
            if (attempt == TRIES) {
                return fail(report, C64RS_VERIFY, addr + at + i);
            }
            count_retry(report);
        }
    }
    return C64RS_OK;
}

static void make_header(uint8_t *h, const c64rs_info_t *info) {
    memset(h, 0, C64RS_PAGE);
    memcpy(h, magic, sizeof(magic));
    h[4] = C64RS_LAYOUT;
    h[5] = info->present;
    h[6] = info->stubs;
    memcpy(h + 8, info->id, sizeof(info->id));
    for (unsigned i = 0; i < C64RS_PARTS; i++) {
        put32(h + 16 + 4 * i, info->crc[i]);
    }
    put32(h + HEADER_CRC_AT, c64rs_crc32(h, HEADER_CRC_AT));
}

static c64rs_error_t parse_header(const uint8_t *h, c64rs_info_t *info) {
    if (memcmp(h, magic, sizeof(magic))) {
        return C64RS_EMPTY;
    }
    if (h[4] != C64RS_LAYOUT) {
        return C64RS_BAD_LAYOUT;
    }
    if (get32(h + HEADER_CRC_AT) != c64rs_crc32(h, HEADER_CRC_AT)) {
        return C64RS_BAD_HEADER;
    }
    info->present = h[5] & C64RS_ALL;
    info->stubs = h[6];
    memcpy(info->id, h + 8, sizeof(info->id));
    for (unsigned i = 0; i < C64RS_PARTS; i++) {
        info->crc[i] = get32(h + 16 + 4 * i);
    }
    return C64RS_OK;
}

static c64rs_error_t read_header(i2c_inst_t *i2c, c64rs_info_t *info, c64rs_report_t *report) {
    memset(info, 0, sizeof(*info));
    for (unsigned attempt = 1;; attempt++) {
        uint8_t h[C64RS_PAGE];
        c64rs_error_t e = read_at(i2c, C64RS_HEADER_AT, h, sizeof(h), report);
        if (e != C64RS_OK) {
            return e;
        }
        e = parse_header(h, info);
        if (e == C64RS_OK) {
            return e;
        }
        if (attempt == TRIES) {
            return fail(report, e, C64RS_HEADER_AT);
        }
        count_retry(report);
    }
}

static c64rs_error_t erase_header(i2c_inst_t *i2c, c64rs_report_t *report) {
    uint8_t blank[C64RS_PAGE];
    memset(blank, 0xFF, sizeof(blank));
    const c64rs_error_t e = write_page(i2c, C64RS_HEADER_AT, blank, report);
    return e == C64RS_OK ? compare(i2c, C64RS_HEADER_AT, NULL, C64RS_PAGE, report) : e;
}

static c64rs_report_t *start_report(c64rs_report_t *report, c64rs_report_t *local) {
    report = report ? report : local;
    memset(report, 0, sizeof(*report));
    return report;
}

c64rs_error_t c64rs_info(i2c_inst_t *i2c, c64rs_info_t *info, c64rs_report_t *report) {
    c64rs_report_t local;
    report = start_report(report, &local);
    if (!info) {
        return fail(report, C64RS_BAD_ARGUMENT, 0);
    }
    const c64rs_error_t e = wait_ready(i2c, C64RS_HEADER_AT, report);
    return e == C64RS_OK ? read_header(i2c, info, report) : e;
}

c64rs_error_t c64rs_load(i2c_inst_t *i2c, uint8_t *rom, c64rs_info_t *info, c64rs_report_t *report) {
    c64rs_report_t local;
    c64rs_info_t local_info;
    report = start_report(report, &local);
    report->bad = C64RS_ALL;  // cleared part by part
    info = info ? info : &local_info;
    if (!rom) {
        return fail(report, C64RS_BAD_ARGUMENT, 0);
    }
    c64rs_error_t e = wait_ready(i2c, C64RS_HEADER_AT, report);
    if (e == C64RS_OK) {
        e = read_header(i2c, info, report);
    }
    if (e != C64RS_OK) {
        return e;
    }
    for (unsigned i = 0; i < C64RS_PARTS; i++) {
        if (!(info->present & (1u << i))) {
            continue;
        }
        const uint32_t addr = C64RS_IMAGES_AT + parts[i].offset;
        for (unsigned attempt = 1;; attempt++) {
            e = read_at(i2c, addr, rom + parts[i].offset, parts[i].size, report);
            if (e != C64RS_OK) {
                return e;  // the bus or the EEPROM is gone: the other parts stay bad
            }
            if (c64rs_crc32(rom + parts[i].offset, parts[i].size) == info->crc[i]) {
                report->bad &= (uint8_t)~(1u << i);
                break;
            }
            if (attempt == TRIES) {
                break;
            }
            count_retry(report);
        }
    }
    for (unsigned i = 0; i < C64RS_PARTS; i++) {
        if (report->bad & (1u << i)) {
            return fail(report, C64RS_BAD_IMAGE, C64RS_IMAGES_AT + parts[i].offset);
        }
    }
    return C64RS_OK;
}

// Compares the parts in `present` with `rom`.
static c64rs_error_t compare_parts(i2c_inst_t *i2c, const uint8_t *rom, uint8_t present, c64rs_report_t *report) {
    c64rs_error_t e = C64RS_OK;
    for (unsigned i = 0; e == C64RS_OK && i < C64RS_PARTS; i++) {
        if (present & (1u << i)) {
            e = compare(i2c, C64RS_IMAGES_AT + parts[i].offset, rom + parts[i].offset, parts[i].size, report);
        }
    }
    return e;
}

c64rs_error_t c64rs_store(i2c_inst_t *i2c, const uint8_t *rom, const uint8_t id[8], uint8_t present, uint8_t stubs,
                          c64rs_report_t *report) {
    c64rs_report_t local;
    report = start_report(report, &local);
    if (!rom || !id || !present || (present & ~C64RS_ALL) || (stubs & ~present)) {
        return fail(report, C64RS_BAD_ARGUMENT, 0);
    }
    c64rs_info_t info = {.present = present, .stubs = stubs};
    memcpy(info.id, id, sizeof(info.id));
    for (unsigned i = 0; i < C64RS_PARTS; i++) {
        if (present & (1u << i)) {
            info.crc[i] = c64rs_crc32(rom + parts[i].offset, parts[i].size);
        }
    }
    uint8_t header[C64RS_PAGE];
    make_header(header, &info);

    c64rs_error_t e = wait_ready(i2c, C64RS_HEADER_AT, report);
    if (e != C64RS_OK) {
        return e;
    }
    // Spare the EEPROM if it has the same set already.
    uint8_t old[C64RS_PAGE];
    e = read_at(i2c, C64RS_HEADER_AT, old, sizeof(old), report);
    if (e != C64RS_OK) {
        return e;
    }
    if (!memcmp(old, header, sizeof(header))) {
        e = compare_parts(i2c, rom, present, report);
        if (e == C64RS_OK) {
            report->unchanged = true;
            return C64RS_OK;
        }
        if (e != C64RS_VERIFY) {
            return e;
        }
        report->error = C64RS_OK;  // damaged: write it again
        report->addr = 0;
    }

    e = erase_header(i2c, report);
    for (unsigned i = 0; i < C64RS_PARTS; i++) {
        if (!(present & (1u << i))) {
            continue;
        }
        for (uint32_t at = parts[i].offset; e == C64RS_OK && at < (uint32_t)parts[i].offset + parts[i].size;
             at += C64RS_PAGE) {
            e = write_page(i2c, C64RS_IMAGES_AT + at, rom + at, report);
        }
    }
    // Read back only when everything is written: this also finds a smaller
    // part, where high addresses overwrite low ones.
    if (e == C64RS_OK) {
        e = compare_parts(i2c, rom, present, report);
    }
    if (e == C64RS_OK) {
        e = compare(i2c, C64RS_HEADER_AT, NULL, C64RS_PAGE, report);
    }
    if (e == C64RS_OK) {
        e = write_page(i2c, C64RS_HEADER_AT, header, report);
    }
    if (e == C64RS_OK) {
        e = compare(i2c, C64RS_HEADER_AT, header, C64RS_PAGE, report);
    }
    return e;
}

c64rs_error_t c64rs_erase(i2c_inst_t *i2c, c64rs_report_t *report) {
    c64rs_report_t local;
    report = start_report(report, &local);
    const c64rs_error_t e = wait_ready(i2c, C64RS_HEADER_AT, report);
    return e == C64RS_OK ? erase_header(i2c, report) : e;
}

const char *c64rs_error_name(c64rs_error_t error) {
    switch (error) {
    case C64RS_OK:
        return "ok";
    case C64RS_NO_ANSWER:
        return "no-answer";
    case C64RS_BUS_TIMEOUT:
        return "bus-timeout";
    case C64RS_EMPTY:
        return "empty";
    case C64RS_BAD_HEADER:
        return "bad-header";
    case C64RS_BAD_LAYOUT:
        return "bad-layout";
    case C64RS_BAD_IMAGE:
        return "bad-image";
    case C64RS_VERIFY:
        return "verify";
    case C64RS_BAD_ARGUMENT:
        return "bad-argument";
    }
    return "?";
}
