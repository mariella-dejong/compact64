// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The SD card as a USB drive (#96): TinyUSB's MSC class on top of c64msc.
// See c64msc_usb.h.

#include "c64msc_usb.h"

#include <Arduino.h>
#include <string.h>

#ifdef USE_TINYUSB
// Adafruit TinyUSB's headers warn with -Wextra (cdc_host.h); not ours to fix.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include <Adafruit_TinyUSB.h>
#pragma GCC diagnostic pop
#else
#include <USB.h>
#include <class/msc/msc.h>
#include <device/usbd.h>
#include <tusb-msc.h>
#endif

#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "pico/platform.h"

static c64msc_t *msc;
static c64msc_usb_config_t config;

void c64msc_usb_default_config(c64msc_usb_config_t *cfg) {
    cfg->vbus_pin = C64MSC_USB_VBUS_PIN;
    cfg->vendor = "Compact";
    cfg->product = "64 SD card";
}

static uint32_t hook_millis(void *ctx) {
    (void)ctx;
    return millis();
}

#ifdef USE_TINYUSB
// The USB task runs from yield() on core 0, never in the middle of the
// main loop's code, so a flag is enough, as long as the main loop (every
// call of c64msc_poll() and the hooks) is on core 0 too. It is not a lock
// between cores: a main loop on core 1 could meet a USB callback that is
// already reading the card on core 0.
static volatile bool held;

static void hook_lock(void *ctx) {
    (void)ctx;
    hard_assert(get_core_num() == 0);  // see above
    held = true;
}

static void hook_unlock(void *ctx) {
    (void)ctx;
    held = false;
}

static bool hook_usb_enter(void *ctx) {
    (void)ctx;
    return !held;
}
#else
// The USB task runs in an interrupt and only while it holds USB.mutex; the
// main loop holds the same mutex, so the task waits for it (it skips its
// turn and runs on the next tick).
static void hook_lock(void *ctx) {
    (void)ctx;
    mutex_enter_blocking(&USB.mutex);
}

static void hook_unlock(void *ctx) {
    (void)ctx;
    mutex_exit(&USB.mutex);
}
#endif

void c64msc_usb_hooks(c64msc_hooks_t *hooks) {
    hooks->millis = hook_millis;
    hooks->lock = hook_lock;
    hooks->unlock = hook_unlock;
#ifdef USE_TINYUSB
    hooks->usb_enter = hook_usb_enter;
#else
    hooks->usb_enter = NULL;
#endif
    hooks->usb_leave = NULL;
}

bool c64msc_usb_attached(void) {
    const bool vbus = config.vbus_pin < 0 || gpio_get((uint)config.vbus_pin);
    return vbus && tud_mounted();
}

// ---- SCSI ----------------------------------------------------------------------------

static bool unit_ready(uint8_t lun) {
    bool attention;
    const bool ready = c64msc_ready(msc, &attention);
    if (!ready) {
        if (attention) {
            tud_msc_set_sense(lun, SCSI_SENSE_UNIT_ATTENTION, 0x28, 0x00);  // medium may have changed
        } else {
            tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3a, 0x00);  // medium not present
        }
    }
    return ready;
}

#ifdef USE_TINYUSB

static Adafruit_USBD_MSC usb_msc;

static int32_t ada_read(uint32_t lba, void *buffer, uint32_t bufsize) {
    return c64msc_read(msc, lba, 0, buffer, bufsize);
}

static int32_t ada_write(uint32_t lba, uint8_t *buffer, uint32_t bufsize) {
    return c64msc_write(msc, lba, 0, buffer, bufsize);
}

static void ada_flush(void) {
    (void)c64msc_flush(msc);
}

static bool ada_ready(void) {
    const bool ready = unit_ready(0);
    // The class reports the capacity it was told; keep it current.
    usb_msc.setCapacity(c64msc_blocks(msc), 512);
    return ready;
}

static bool ada_writable(void) {
    return c64msc_writable(msc);
}

static bool ada_start_stop(uint8_t power_condition, bool start, bool load_eject) {
    (void)power_condition;
    c64msc_start_stop(msc, start, load_eject);
    return true;
}

bool c64msc_usb_begin(c64msc_t *m, const c64msc_usb_config_t *cfg) {
    msc = m;
    config = *cfg;
    if (cfg->vbus_pin >= 0) {
        gpio_init((uint)cfg->vbus_pin);
        gpio_disable_pulls((uint)cfg->vbus_pin);
    }
    usb_msc.setID(cfg->vendor, cfg->product, "1.0");
    usb_msc.setReadWriteCallback(ada_read, ada_write, ada_flush);
    usb_msc.setReadyCallback(ada_ready);
    usb_msc.setWritableCallback(ada_writable);
    usb_msc.setStartStopCallback(ada_start_stop);
    usb_msc.setCapacity(0, 512);
    usb_msc.setUnitReady(true);  // the ready callback decides
    if (!usb_msc.begin()) {
        return false;
    }
    // Re-enumerate so that the PC sees the new interface.
    if (TinyUSBDevice.mounted()) {
        TinyUSBDevice.detach();
        delay(10);
        TinyUSBDevice.attach();
    }
    return true;
}

#else  // Arduino-Pico's own USB stack

static uint8_t ep_in, ep_out;
static uint8_t itf_id;

bool c64msc_usb_begin(c64msc_t *m, const c64msc_usb_config_t *cfg) {
    msc = m;
    config = *cfg;
    if (cfg->vbus_pin >= 0) {
        gpio_init((uint)cfg->vbus_pin);
        gpio_disable_pulls((uint)cfg->vbus_pin);
    }
    // The USB task interrupt (core 0) reads and writes the card for the PC,
    // which can take up to C64SD_WRITE_TIMEOUT_MS while a card is busy.
    // At the lowest priority every other interrupt of core 0 at the default
    // priority still runs meanwhile; only the main loop of core 0 waits.
    if (get_core_num() == 0) {
        irq_set_priority(USB.usbTaskIRQ, PICO_LOWEST_IRQ_PRIORITY);
    }
    USB.disconnect();
    ep_in = USB.registerEndpointIn();
    ep_out = USB.registerEndpointOut();
    // The interface number (1) is a placeholder: the core sets it.
    static uint8_t desc[] = {TUD_MSC_DESCRIPTOR(1, 0, ep_out, ep_in, CFG_TUD_MSC_EP_BUFSIZE)};
    itf_id = USB.registerInterface(1, USBClass::simpleInterface, desc, sizeof(desc), 2, 0);
    USB.connect();
    return true;
}

extern "C" uint8_t tud_msc_get_maxlun_cb(void) {
    return 1;
}

extern "C" void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor_id[8], uint8_t product_id[16],
                                   uint8_t product_rev[4]) {
    (void)lun;
    memset(vendor_id, ' ', 8);
    memset(product_id, ' ', 16);
    memcpy(vendor_id, config.vendor, strnlen(config.vendor, 8));
    memcpy(product_id, config.product, strnlen(config.product, 16));
    memcpy(product_rev, "1.0 ", 4);
}

extern "C" bool tud_msc_test_unit_ready_cb(uint8_t lun) {
    return unit_ready(lun);
}

extern "C" void tud_msc_capacity_cb(uint8_t lun, uint32_t *block_count, uint16_t *block_size) {
    (void)lun;
    *block_count = c64msc_blocks(msc);
    *block_size = 512;
}

extern "C" int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize) {
    (void)lun;
    return c64msc_read(msc, lba, offset, buffer, bufsize);
}

extern "C" bool tud_msc_is_writable_cb(uint8_t lun) {
    (void)lun;
    return c64msc_writable(msc);
}

extern "C" int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer,
                                      uint32_t bufsize) {
    (void)lun;
    return c64msc_write(msc, lba, offset, buffer, bufsize);
}

extern "C" void tud_msc_write10_complete_cb(uint8_t lun) {
    (void)lun;
    // TinyUSB calls this once the command's status (CSW) is queued, so the
    // PC has already heard "done": the buffer goes to the card right after,
    // before the USB task handles the PC's next command. If that write
    // fails, c64msc fails the PC's next read or write (write_failed).
    (void)c64msc_flush(msc);
}

extern "C" bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power_condition, bool start, bool load_eject) {
    (void)lun;
    (void)power_condition;
    c64msc_start_stop(msc, start, load_eject);
    return true;
}

extern "C" bool tud_msc_prevent_allow_medium_removal_cb(uint8_t lun, uint8_t prohibit_removal, uint8_t control) {
    (void)lun;
    (void)control;
    c64msc_prevent(msc, prohibit_removal != 0);
    return true;
}

extern "C" int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const scsi_cmd[16], void *buffer, uint16_t bufsize) {
    (void)buffer;
    (void)bufsize;
    if (scsi_cmd[0] == 0x35) {  // SYNCHRONIZE CACHE (10)
        if (c64msc_flush(msc)) {
            return 0;
        }
        tud_msc_set_sense(lun, SCSI_SENSE_MEDIUM_ERROR, 0x0c, 0x00);  // write error
        return -1;
    }
    tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);  // invalid command
    return -1;
}

#endif
