// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Example of the Compact64SdUsb library (#96): the SD card as a USB drive
// on the supervisor's USB-C port, next to the USB serial console. The
// firmware mounts the card itself while no PC has it; when a PC is
// attached it lets go, and it takes the card back when the PC ejects the
// drive or is unplugged.
//
// The pipeline builds it so that the library keeps compiling (build.sh
// usbdisk, and usbdisk-adafruit with the Adafruit TinyUSB stack). It has
// not run on hardware. On a WeAct board without VBUS_DET, set
// cfg.vbus_pin = -1.
//
// Commands (one per line):
//   status        owner, card, PC, counters
//   allow on|off  whether the PC may have the card (off: as when the C64 runs;
//                 waits while the PC keeps the drive mounted)
//   take          takes the card back from the PC now, as pulling a USB stick
//   ls            the root folder, while the firmware has the card

#include <Compact64Sd.h>
#include <Compact64SdUsb.h>
#include <string.h>

static c64sd_bus_t bus;
static c64sd_card_t card;
static c64sd_blockdev_t dev;
static c64sd_detect_t detect;
static FATFS fs;
static bool mounted;
static c64msc_t msc;
static char text[C64SET_MAX_SIZE];
static c64msc_owner_t shown = C64MSC_NO_CARD;

// The firmware lets go of the card. A real supervisor pauses the virtual
// drive, the Datasette and anything else that reads the card here, and
// returns false while one of them is in the middle of a transfer. The SD
// card lock (c64sd_lock.h) keeps the other core out meanwhile: if it holds
// the lock, the answer is "not yet" (forced: wait for it).
static bool release(void *ctx, bool forced) {
    (void)ctx;
    if (forced) {
        c64sd_lock();
    } else if (!c64sd_lock_try()) {
        return false;
    }
    if (mounted) {
        f_unmount("");
        mounted = false;
    }
    c64sd_disk_attach(nullptr);
    c64sd_unlock();
    return true;
}

// The firmware takes the card (again): mount, read the settings, resume.
static void acquire(void *ctx, const c64sd_blockdev_t *d) {
    (void)ctx;
    c64sd_lock();
    c64sd_disk_attach(d);
    const FRESULT m = f_mount(&fs, "", 1);
    if (m != FR_OK) {
        f_unmount("");
        c64sd_disk_attach(nullptr);
    }
    c64sd_unlock();
    if (m != FR_OK) {
        return;
    }
    mounted = true;
    uint32_t len = 0;
    c64set_video_source_t src;
    const FRESULT r = c64media_read_file(C64SET_PATH, text, sizeof(text), &len);
    (void)c64set_video(r == FR_OK ? text : nullptr, len, &src);
}

static void status() {
    Serial.printf("status owner=%s pc=%s%s mounted=%s read=%lu written=%lu errors=%lu lost=%lu handovers=%lu\n",
                  c64msc_owner_name(msc.owner), c64msc_usb_attached() ? "yes" : "no",
                  c64msc_pc_holds(&msc) ? " (still mounted on the PC: eject it there, or take)" : "",
                  mounted ? "yes" : "no",
                  (unsigned long)msc.blocks_read, (unsigned long)msc.blocks_written, (unsigned long)msc.errors,
                  (unsigned long)msc.lost_writes, (unsigned long)msc.handovers);
}

static void list() {
    if (!mounted) {
        Serial.println("error: the firmware does not have the card");
        return;
    }
    c64media_dir_t d;
    c64media_entry_t e;
    FRESULT r;
    if (c64media_dir_open(&d, "/", true) != FR_OK) {
        Serial.println("error");
        return;
    }
    while (c64media_dir_next(&d, &e, &r)) {
        Serial.printf("%-5s %10lu %s\n", c64media_kind_name(e.kind), (unsigned long)e.size, e.name);
    }
    c64media_dir_close(&d);
}

static void handle_command(char *line) {
    if (!strcmp(line, "status")) {
        status();
    } else if (!strcmp(line, "allow on")) {
        c64msc_allow(&msc, true);
    } else if (!strcmp(line, "allow off")) {
        c64msc_allow(&msc, false);
    } else if (!strcmp(line, "take")) {
        c64msc_take_back(&msc);
    } else if (!strcmp(line, "ls")) {
        list();
    } else {
        Serial.println("error: status, allow on, allow off, take, ls");
    }
}

void setup() {
    Serial.begin(115200);
    c64sd_rp2350_init(&bus);
    c64sd_detect_init(&detect, C64SD_DEBOUNCE_MS);
    c64msc_hooks_t hooks;
    memset(&hooks, 0, sizeof(hooks));
    c64msc_usb_hooks(&hooks);
    hooks.release = release;
    hooks.acquire = acquire;
    c64msc_init(&msc, &hooks);
    c64msc_usb_config_t cfg;
    c64msc_usb_default_config(&cfg);
    c64msc_usb_begin(&msc, &cfg);
}

void loop() {
    static char line[100];
    static size_t len = 0;
    switch (c64sd_detect_update(&detect, c64sd_rp2350_card_in(), millis())) {
    case C64SD_DETECT_INSERTED:
        // The card was out, so neither the PC nor FatFs uses it; the lock
        // keeps the other core's FatFs calls away from SPI0 meanwhile.
        c64sd_lock();
        if (c64sd_init(&card, &bus, C64SD_FAST_HZ) == C64SD_OK) {
            c64sd_disk_card(&dev, &card);
            c64msc_card(&msc, &dev);
        } else {
            Serial.println("card error");
        }
        c64sd_unlock();
        break;
    case C64SD_DETECT_REMOVED:
        c64msc_card(&msc, nullptr);
        c64msc_poll(&msc);  // lets go of it before the card is forgotten
        c64sd_eject(&card);
        break;
    default:
        break;
    }
    c64msc_host(&msc, c64msc_usb_attached());
    const c64msc_owner_t owner = c64msc_poll(&msc);
    if (owner != shown) {
        shown = owner;
        status();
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
