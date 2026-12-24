// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Example of the Compact64Clock library (#156): programs the clock
// synthesizer at 0x60 on I2C0 (GPIO40 SDA, GPIO41 SCL) for the default
// standard (PAL), enables its outputs and reports over USB serial. It is
// built by the pipeline so that the library compiles; it has not run on
// hardware. Line commands: `pal`, `ntsc` (program and enable), `verify`,
// `on`, `off` (outputs) and `status`.

#include <Compact64Clock.h>

static c64clock_standard_t standard = C64CLOCK_STANDARD_DEFAULT;

static void print_report(const char *what, c64clock_error_t e, const c64clock_report_t &r) {
    Serial.printf("%s standard=%s result=%s reg=%u expected=0x%02x got=0x%02x mismatches=%u status=0x%02x "
                  "lock_us=%lu\n",
                  what, c64clock_standard_name(standard), c64clock_error_name(e), r.reg, r.expected, r.got,
                  r.mismatches, r.status, (unsigned long)r.lock_us);
}

static void start(c64clock_standard_t s) {
    standard = s;
    c64clock_report_t r;
    c64clock_error_t e = c64clock_program(i2c0, standard, &r);
    print_report("program", e, r);
    if (e == C64CLOCK_OK) {
        e = c64clock_set_outputs(i2c0, true, &r);
        print_report("outputs", e, r);
    }
    const c64clock_frequencies_t *f = c64clock_frequencies(standard);
    Serial.printf("clocks colour_hz=%lu dot_hz=%lu sync_hz=%lu phi0_hz=%lu\n", (unsigned long)f->colour.hz,
                  (unsigned long)f->dot.hz, (unsigned long)f->sync.hz, (unsigned long)f->phi0.hz);
}

static void handle_command(const char *line) {
    c64clock_standard_t s;
    c64clock_report_t r;
    if (c64clock_parse_standard(line, &s)) {
        start(s);
    } else if (!strcmp(line, "verify")) {
        print_report("verify", c64clock_verify(i2c0, standard, &r), r);
    } else if (!strcmp(line, "on") || !strcmp(line, "off")) {
        print_report("outputs", c64clock_set_outputs(i2c0, !strcmp(line, "on"), &r), r);
    } else if (!strcmp(line, "status")) {
        uint8_t v = 0;
        const c64clock_error_t e = c64clock_read(i2c0, 0, &v);
        Serial.printf("status result=%s value=0x%02x\n", c64clock_error_name(e), v);
    } else {
        Serial.println("error commands: pal ntsc verify on off status");
    }
}

void setup() {
    Serial.begin(115200);
    c64clock_bus_init(i2c0, 400000);
    start(standard);
}

void loop() {
    static char line[32];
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
