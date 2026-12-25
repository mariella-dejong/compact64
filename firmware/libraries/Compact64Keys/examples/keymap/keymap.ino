// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Example of the Compact64Keys library (#12), compiled by the pipeline so
// that the library builds for the RP2350: type a HID boot protocol report
// as 16 hex digits on the USB serial port (for example 0200040000000000 for
// Shift + A) and the sketch prints the C64 keys it gives, the key word for
// the CIA 1 matrix and a RESTORE request. `u` is an unplug, `m` switches the
// mapping.
//
// It also prints each word that c64keys_step() publishes (`word ...`): a
// change of a key and of Shift together comes as two words, 10 ms apart.
// In the CIA 1 controller the reports come from the USB host instead, and
// those words go to board_set_keys() (firmware/cia/board_cia1.c).

#include <Compact64Keys.h>
#include <stdlib.h>
#include <string.h>

static c64keys_t keys;

static void show(void) {
    const uint64_t m = c64keys_matrix(&keys);
    Serial.printf("keys %016llx:", (unsigned long long)m);
    for (uint8_t i = 0; i < 64; i++) {
        if (m & c64keys_bit(i)) {
            Serial.printf(" [%s]", c64keys_name(i));
        }
    }
    if (c64keys_take_restore(&keys)) {
        Serial.print(" RESTORE");
    }
    Serial.printf(" (LEDs %02x, %s)\n", c64keys_leds(&keys),
                  keys.mode == C64KEYS_SYMBOLIC ? "symbolic" : "positional");
}

void setup() {
    Serial.begin(115200);
    c64keys_init(&keys, C64KEYS_POSITIONAL);
}

void loop() {
    static uint64_t published;
    const uint64_t w = c64keys_step(&keys, time_us_32());
    if (w != published) {
        published = w;
        Serial.printf("word %016llx\n", (unsigned long long)w);
    }
    static char line[24];
    static size_t n;
    while (Serial.available()) {
        const char c = (char)Serial.read();
        if (c != '\n' && c != '\r') {
            if (n < sizeof(line) - 1) {
                line[n++] = c;
            }
            continue;
        }
        line[n] = 0;
        n = 0;
        if (!strcmp(line, "u")) {
            c64keys_unplug(&keys);
        } else if (!strcmp(line, "m")) {
            c64keys_set_mode(&keys, keys.mode == C64KEYS_SYMBOLIC ? C64KEYS_POSITIONAL : C64KEYS_SYMBOLIC);
        } else if (strlen(line) == 16) {
            uint8_t report[8];
            for (unsigned i = 0; i < 8; i++) {
                const char hex[3] = {line[2 * i], line[2 * i + 1], 0};
                report[i] = (uint8_t)strtoul(hex, nullptr, 16);
            }
            c64keys_boot_report(&keys, report);
        } else {
            if (line[0]) {
                Serial.println("error: 16 hex digits, u or m");
            }
            continue;
        }
        show();
    }
}
