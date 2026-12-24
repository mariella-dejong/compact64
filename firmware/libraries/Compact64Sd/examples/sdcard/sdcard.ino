// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Example of the Compact64Sd library (#96), for the supervisor's SD card
// slot (SPI0 on GPIO34 to GPIO36, CS on GPIO39, card detect on GPIO33):
// mounts the card when it goes in, reads the video standard from
// /compact64.ini, and lists folders and images over USB serial.
//
// The pipeline builds it so that the library keeps compiling (build.sh
// sdcard). It has not run on hardware: the slot is on the main board, and
// the bench boards have none. A WeAct board with a micro SD breakout on the
// same GPIOs would do.
//
// Commands (one per line):
//   info          card type, size, clock, file system, video standard
//   ls [path]     folders and images (default "/")
//   la [path]     the same, with all files
//   img <path>    the files of an image
//   read <path>   reads an image's first file (or a .prg) and times it

#include <Compact64Sd.h>
#include <stdlib.h>
#include <string.h>

static c64sd_bus_t bus;
static c64sd_card_t card;
static c64sd_blockdev_t dev;
static c64sd_detect_t detect;
static FATFS fs;
static bool mounted;
static c64set_video_t video = C64SET_PAL;
static c64set_video_source_t video_source = C64SET_VIDEO_DEFAULT;
static c64media_image_t img;
static uint8_t buf[65536 + 2];
static char text[C64SET_MAX_SIZE];

static const char *fs_name(BYTE type) {
    switch (type) {
    case FS_FAT12:
        return "FAT12";
    case FS_FAT16:
        return "FAT16";
    case FS_FAT32:
        return "FAT32";
    case FS_EXFAT:
        return "exFAT";
    }
    return "none";
}

static void mount() {
    const c64sd_status_t s = c64sd_init(&card, &bus, C64SD_FAST_HZ);
    if (s != C64SD_OK) {
        Serial.printf("card error %s (cmd %u, r1 0x%02x)\n", c64sd_status_name(s), card.last_cmd, card.last_r1);
        return;
    }
    c64sd_disk_card(&dev, &card);
    c64sd_disk_attach(&dev);
    const FRESULT r = f_mount(&fs, "", 1);
    if (r != FR_OK) {
        f_unmount("");  // FatFs keeps fs registered after a failed mount
        c64sd_disk_attach(nullptr);
        Serial.printf("mount error %d\n", (int)r);
        return;
    }
    mounted = true;
    uint32_t len = 0;
    const FRESULT rs = c64media_read_file(C64SET_PATH, text, sizeof(text), &len);
    video = c64set_video(rs == FR_OK ? text : nullptr, len, &video_source);
    Serial.printf("card in: %s, video %s%s\n", fs_name(fs.fs_type), c64set_video_name(video),
                  video_source == C64SET_VIDEO_INVALID ? " (invalid setting, using PAL)" : "");
}

static void unmount() {
    if (mounted) {
        f_unmount("");
        mounted = false;
    }
    c64sd_disk_attach(nullptr);
    c64sd_eject(&card);
    video = C64SET_PAL;
    video_source = C64SET_VIDEO_DEFAULT;
    Serial.println("card out");
}

static void list(const char *path, bool all) {
    c64media_dir_t d;
    c64media_entry_t e;
    FRESULT r = c64media_dir_open(&d, path, all);
    if (r != FR_OK) {
        Serial.printf("error %d\n", (int)r);
        return;
    }
    while (c64media_dir_next(&d, &e, &r)) {
        Serial.printf("%-5s %10lu %s\n", c64media_kind_name(e.kind), (unsigned long)e.size, e.name);
    }
    c64media_dir_close(&d);
    if (r != FR_OK) {
        Serial.printf("error %d\n", (int)r);
    }
}

static bool print_file(void *ctx, const c64img_file_t *f) {
    (void)ctx;
    char name[17];
    c64img_name_ascii(f, name);
    Serial.printf("%5u \"%s\" %s%s size=%lu load=$%04x%s\n", f->blocks, name, c64img_cbm_type_name(f->type),
                  f->closed ? "" : "*", (unsigned long)f->size, f->load,
                  f->chain != C64IMG_OK ? " broken-chain" : f->bad_sectors ? " bad-sectors" : "");
    return true;
}

static void show_image(const char *path) {
    const c64img_status_t s = c64media_image_open(&img, path);
    if (s != C64IMG_OK) {
        Serial.printf("error %s (fs %d)\n", c64img_status_name(s), (int)img.fres);
        return;
    }
    unsigned n = 0;
    const c64img_status_t l = c64media_image_list(&img, print_file, nullptr, &n);
    Serial.printf("%u files, %s\n", n, c64img_status_name(l));
    c64media_image_close(&img);
}

static bool first_file(void *ctx, const c64img_file_t *f) {
    *(c64img_file_t *)ctx = *f;
    return false;
}

static void read_image(const char *path) {
    const uint32_t t0 = millis();
    c64img_status_t s = c64media_image_open(&img, path);
    c64img_file_t f;
    memset(&f, 0, sizeof(f));
    uint32_t len = 0;
    if (s == C64IMG_OK) {
        s = c64media_image_list(&img, first_file, &f, nullptr);
    }
    if (s == C64IMG_OK) {
        s = c64media_image_read(&img, &f, buf, sizeof(buf), &len);
    }
    c64media_image_close(&img);
    Serial.printf("read %s: %lu bytes in %lu ms\n", c64img_status_name(s), (unsigned long)len,
                  (unsigned long)(millis() - t0));
}

static void handle_command(char *line) {
    char *cmd = strtok(line, " \t");
    char *arg = strtok(nullptr, "");  // the rest: paths may contain spaces
    if (!cmd) {
        return;
    }
    if (!strcmp(cmd, "info")) {
        Serial.printf("info card=%u blocks=%lu clock_hz=%lu crc_errors=%lu fs=%s video=%s\n", (unsigned)card.type,
                      (unsigned long)card.blocks, (unsigned long)card.clock_hz, (unsigned long)card.crc_errors,
                      mounted ? fs_name(fs.fs_type) : "none", c64set_video_name(video));
    } else if (!mounted) {
        Serial.println("error: no card");
    } else if (!strcmp(cmd, "ls") || !strcmp(cmd, "la")) {
        list(arg ? arg : "/", cmd[1] == 'a');
    } else if (!strcmp(cmd, "img") && arg) {
        show_image(arg);
    } else if (!strcmp(cmd, "read") && arg) {
        read_image(arg);
    } else {
        Serial.println("error: info, ls [path], la [path], img <path>, read <path>");
    }
}

void setup() {
    Serial.begin(115200);
    c64sd_rp2350_init(&bus);
    c64sd_detect_init(&detect, C64SD_DEBOUNCE_MS);
}

void loop() {
    static char line[300];
    static size_t len = 0;
    switch (c64sd_detect_update(&detect, c64sd_rp2350_card_in(), millis())) {
    // Card start-up, f_mount and f_unmount are not covered by FatFs's own
    // locking (c64sd_lock.h); the other FatFs calls below take the lock by
    // themselves.
    case C64SD_DETECT_INSERTED:
        c64sd_lock();
        mount();
        c64sd_unlock();
        break;
    case C64SD_DETECT_REMOVED:
        c64sd_lock();
        unmount();
        c64sd_unlock();
        break;
    default:
        break;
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
