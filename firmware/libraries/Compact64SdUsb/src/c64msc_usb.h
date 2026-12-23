// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The SD card as a USB drive on the supervisor's USB-C port (#96): the USB
// side of c64msc.h (Compact64Sd), with TinyUSB's mass storage class.
//
// The drive is added to the USB device next to the USB serial console, as
// a composite device (CDC + MSC), with either USB stack of Arduino-Pico:
//
//   - "Pico SDK" (the default, and what the pipeline builds): the core's
//     TinyUSB with its own MSC class (library tusb-msc), the interface
//     added through the core's USB class as its FatFSUSB library does. The
//     USB task runs in an interrupt; the main loop's lock is the stack's
//     own mutex, so the task never runs while the main loop uses the card.
//   - "Adafruit TinyUSB" (USE_TINYUSB): Adafruit_USBD_MSC. Its USB task
//     runs from yield() after loop(), so it never meets the main loop.
//
// Timing: the card work for the PC (reads, and writing out the write
// buffer) runs in the USB task: with "Pico SDK" a user interrupt on core 0,
// which c64msc_usb_begin() sets to the lowest priority, with "Adafruit
// TinyUSB" yield() on core 0. While the PC reads or writes, the main loop
// of core 0 can be held up for one card command at a time: a few ms
// usually, up to C64SD_WRITE_TIMEOUT_MS (500 ms) while the card does its
// own housekeeping. Interrupts at the default priority still run. So the
// supervisor (#48) must not rely on core 0's main loop alone for anything
// with a deadline (rail checks, the reset button, power loss, #111): use
// an interrupt or core 1. Call c64msc_usb_begin() on core 0, and with
// "Adafruit TinyUSB" keep the main loop (c64msc_poll() and the hooks) on
// core 0 as well.
//
// A PC is "attached" while VBUS_DET (GPIO13: VBUS through R1304/R1305) is
// high and the PC has configured the device. On a board without VBUS_DET
// (vbus_pin -1), only the configuration counts.
//
// Use (see examples/usbdisk):
//
//   setup():  c64msc_usb_hooks(&hooks) fills millis and the lock; add the
//             firmware's release and acquire; c64msc_init(&msc, &hooks);
//             c64msc_usb_begin(&msc, &cfg) after Serial.begin().
//   loop():   on card detect events, c64msc_card(&msc, &dev or NULL);
//             c64msc_host(&msc, c64msc_usb_attached());
//             c64msc_allow(&msc, policy); c64msc_poll(&msc).
//
// Never call delay() or yield() from the release or acquire hooks while
// holding files open on the card; and never print from inside the lock.

#ifndef C64MSC_USB_H
#define C64MSC_USB_H

#include <stdbool.h>

#include "c64msc.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int vbus_pin;         // 13 (VBUS_DET), or -1: none
    const char *vendor;   // SCSI inquiry, at most 8 characters
    const char *product;  // at most 16 characters
} c64msc_usb_config_t;

#define C64MSC_USB_VBUS_PIN 13

void c64msc_usb_default_config(c64msc_usb_config_t *cfg);

// Fills millis and the lock of the hooks for the USB stack in use; the
// caller adds ctx, release and acquire.
void c64msc_usb_hooks(c64msc_hooks_t *hooks);

// Adds the drive to the USB device (it re-enumerates once). After Serial.begin().
bool c64msc_usb_begin(c64msc_t *msc, const c64msc_usb_config_t *cfg);

// A PC is attached and has configured the device.
bool c64msc_usb_attached(void);

#ifdef __cplusplus
}
#endif

#endif
