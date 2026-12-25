// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Example of the Compact64Tape library (#101): a virtual Datasette on the
// supervisor, controlled over USB serial. It mounts the SD card
// (Compact64Sd), reads the video standard from /compact64.ini, and plays a
// .tap image into the cassette port (GPIO24 to GPIO26).
//
// The pipeline builds it so that the library keeps compiling (build.sh
// datasette). It has not run on hardware. On a bench board, GPIO24 and
// GPIO25 only ever pull low or float, and GPIO26 needs a level (low =
// motor on), for example a jumper to GND.
//
// Commands (one per line):
//   insert <path>   put a .tap image into the deck
//   play            press PLAY (refused if CASS_SENSE is already low)
//   stop            press STOP
//   rewind          rewind to the start
//   wind <counter>  wind to a counter position
//   eject
//   status          state, position, counter, motor, underruns

#include <Compact64Sd.h>
#include <Compact64Tape.h>
#include <stdlib.h>
#include <string.h>

static c64sd_bus_t bus;
static c64sd_card_t card;
static c64sd_blockdev_t dev;
static c64sd_detect_t detect;
static FATFS fs;
static bool mounted;
static c64media_image_t img;
static bool img_open;
static char text[C64SET_MAX_SIZE];

static c64tape_port_t port;
static c64tape_deck_t deck;
static bool tape_ok;

static void mount() {
    if (c64sd_init(&card, &bus, C64SD_FAST_HZ) != C64SD_OK) {
        Serial.println("card error");
        return;
    }
    c64sd_disk_card(&dev, &card);
    c64sd_disk_attach(&dev);
    if (f_mount(&fs, "", 1) != FR_OK) {
        f_unmount("");
        c64sd_disk_attach(nullptr);
        Serial.println("mount error");
        return;
    }
    mounted = true;
    // The deck plays in real time; the standard only matters for the
    // C64TAPE_TARGET_CYCLES timing and for the status.
    uint32_t len = 0;
    c64set_video_source_t src;
    const FRESULT rs = c64media_read_file(C64SET_PATH, text, sizeof(text), &len);
    const c64set_video_t video = c64set_video(rs == FR_OK ? text : nullptr, len, &src);
    deck.cfg.target_phi2_hz = video == C64SET_NTSC ? C64TAPE_NTSC_PHI2_HZ : C64TAPE_PAL_PHI2_HZ;
    Serial.printf("card in, video %s\n", c64set_video_name(video));
}

static void close_image() {
    c64tape_eject(&deck);
    if (img_open) {
        c64media_image_close(&img);
        img_open = false;
    }
}

static void unmount() {
    close_image();  // the tape comes out with the card
    if (mounted) {
        f_unmount("");
        mounted = false;
    }
    c64sd_disk_attach(nullptr);
    c64sd_eject(&card);
    Serial.println("card out");
}

static void insert(const char *path) {
    close_image();
    const c64img_status_t s = c64media_image_open(&img, path);
    if (s != C64IMG_OK || img.kind != C64MEDIA_TAP) {
        if (s == C64IMG_OK) {
            c64media_image_close(&img);
        }
        Serial.printf("error: not a .tap (%s)\n", c64img_status_name(s));
        return;
    }
    img_open = true;
    const c64tape_status_t t = c64tape_insert(&deck, &img.tap);
    Serial.printf("insert: %s, version %u, platform %u, video %u, %lu bytes%s\n", c64tape_status_name(t),
                  img.tap.version, img.tap.platform, img.tap.video, (unsigned long)img.tap.data_size,
                  img.tap.size_mismatch ? " (header size differs)" : "");
}

static void status() {
    static const char *const names[] = {"empty", "stopped", "playing"};
    Serial.printf("status %s pos=%.2fs counter=%03u motor=%s sense=%s underruns=%lu%s\n", names[deck.state],
                  c64tape_position_seconds(&deck), c64tape_position_counter(&deck),
                  port.motor_on(port.ctx) ? "on" : "off", port.sense_low(port.ctx) ? "low" : "high",
                  (unsigned long)deck.underruns, deck.at_end ? " end" : "");
}

static void handle_command(char *line) {
    char *cmd = strtok(line, " \t");
    char *arg = strtok(nullptr, "");
    if (!cmd) {
        return;
    }
    if (!tape_ok) {
        Serial.println("error: no PIO state machine or DMA channel free");
    } else if (!strcmp(cmd, "status")) {
        status();
    } else if (!strcmp(cmd, "insert") && arg) {
        if (mounted) {
            insert(arg);
        } else {
            Serial.println("error: no card");
        }
    } else if (!strcmp(cmd, "play")) {
        Serial.printf("play: %s\n", c64tape_status_name(c64tape_play(&deck)));
    } else if (!strcmp(cmd, "stop")) {
        c64tape_stop(&deck);
        status();
    } else if (!strcmp(cmd, "rewind")) {
        Serial.printf("rewind: %s\n", c64tape_status_name(c64tape_rewind(&deck)));
    } else if (!strcmp(cmd, "wind") && arg) {
        const uint32_t t0 = millis();
        const c64tape_status_t s = c64tape_wind_counter(&deck, atof(arg));
        Serial.printf("wind: %s in %lu ms\n", c64tape_status_name(s), (unsigned long)(millis() - t0));
        status();
    } else if (!strcmp(cmd, "eject")) {
        close_image();
        Serial.println("ejected");
    } else {
        Serial.println("error: insert <path>, play, stop, rewind, wind <counter>, eject, status");
    }
}

void setup() {
    Serial.begin(115200);
    c64sd_rp2350_init(&bus);
    c64sd_detect_init(&detect, C64SD_DEBOUNCE_MS);
    c64tape_rp2350_config_t cfg;
    c64tape_rp2350_default_config(&cfg);
    tape_ok = c64tape_rp2350_init(&cfg, &port);
    c64tape_config_t tc;
    c64tape_default_config(&tc, c64tape_rp2350_pio_hz(), C64TAPE_PAL_PHI2_HZ);
    c64tape_deck_init(&deck, &port, &tc, c64tape_rp2350_ring(), c64tape_rp2350_marks(), C64TAPE_RP2350_RING_WORDS);
}

void loop() {
    static char line[300];
    static size_t len = 0;
    switch (c64sd_detect_update(&detect, c64sd_rp2350_card_in(), millis())) {
    case C64SD_DETECT_INSERTED:
        mount();
        break;
    case C64SD_DETECT_REMOVED:
        unmount();
        break;
    default:
        break;
    }
    const c64tape_state_t before = deck.state;
    c64tape_poll(&deck, 256);  // at most 256 edges per call, to keep the loop short
    if (before == C64TAPE_PLAYING && deck.state != C64TAPE_PLAYING) {
        Serial.printf("tape stopped%s\n", deck.error ? ": read error" : deck.at_end ? ": end of tape" : "");
    }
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
