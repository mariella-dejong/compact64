// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Example of the Compact64RomStore library (#52), for an AT24C256C at address
// 0x57 on I2C1 (GPIO42 SDA, GPIO43 SCL), as U1403 on the main board. It is
// built by the pipeline so that the library compiles; it has not run on
// hardware. Line commands over USB serial:
//
//   info          the header of the EEPROM
//   load          reads the set and checks it
//   store [seed]  writes a test pattern, not ROM images, marked as stubs
//   erase         makes the EEPROM count as empty
//
// `store` and `erase` destroy the set that is in the EEPROM.

#include <Compact64RomStore.h>

static uint8_t rom[C64RS_SIZE];

static void print_report(const char *what, const c64rs_report_t &r, uint32_t us) {
    Serial.printf("%s result=%s addr=0x%04x bad=%u retries=%u unchanged=%d us=%lu\n", what, c64rs_error_name(r.error),
                  r.addr, r.bad, r.retries, r.unchanged, (unsigned long)us);
}

static void print_info(const c64rs_info_t &i) {
    Serial.printf("set present=%u stubs=%u id=", i.present, i.stubs);
    for (uint8_t b : i.id) {
        Serial.printf("%02x", b);
    }
    Serial.printf(" crc=%08lx,%08lx,%08lx\n", (unsigned long)i.crc[0], (unsigned long)i.crc[1],
                  (unsigned long)i.crc[2]);
}

static void handle_command(char *line) {
    const char *cmd = strtok(line, " \t");
    const char *arg = strtok(nullptr, " \t");
    if (!cmd) {
        return;
    }
    c64rs_report_t r;
    c64rs_info_t info;
    const uint32_t t0 = micros();
    if (!strcmp(cmd, "info") || !strcmp(cmd, "load")) {
        const c64rs_error_t e =
            !strcmp(cmd, "info") ? c64rs_info(i2c1, &info, &r) : c64rs_load(i2c1, rom, &info, &r);
        print_report(cmd, r, micros() - t0);
        if (e == C64RS_OK) {
            print_info(info);
        }
    } else if (!strcmp(cmd, "store")) {
        const uint32_t seed = arg ? strtoul(arg, nullptr, 0) : 1;
        uint32_t x = seed * 2654435761u + 1u;
        for (uint8_t &b : rom) {
            x = x * 1664525u + 1013904223u;
            b = (uint8_t)(x >> 24);
        }
        uint8_t id[8] = {'T', 'E', 'S', 'T'};
        for (int i = 0; i < 4; i++) {
            id[4 + i] = (uint8_t)(seed >> (8 * i));
        }
        c64rs_store(i2c1, rom, id, C64RS_ALL, C64RS_ALL, &r);
        print_report(cmd, r, micros() - t0);
    } else if (!strcmp(cmd, "erase")) {
        c64rs_erase(i2c1, &r);
        print_report(cmd, r, micros() - t0);
    } else {
        Serial.println("error commands: info load store [seed] erase");
    }
}

void setup() {
    Serial.begin(115200);
    c64rs_bus_init(i2c1, C64RS_BAUD);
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
