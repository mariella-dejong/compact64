// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// From the USB keyboards' reports to CIA 1's keyboard matrix, see
// usb_keys.h. From flash, like the host stack: in RAM it would move the bus
// loop, and SCRATCH_Y is full.

#include "usb_host.h"

#if CIA_USB_HOST

#include <Compact64Keys.h>

#include "board.h"
#include "hardware/timer.h"
#include "usb_keys.h"

// Between two steps: the watcher's other work (the supervisor's link) gets
// a turn too.
#define STEP_US 2u
// RESTORE waits for the keys that were pressed with it, but not longer than
// this: while the bus stands still, no keys get through. Compact64Keys may
// take a change with Shift in it in three words, two of them held for 40 ms.
#define RESTORE_WAIT_US 100000u

volatile bool usb_keys_work;
volatile uint32_t usb_keys_changes;
static c64keys_t keys[USB_KEYS_INSTANCES];
static uint32_t live;     // instances with a keyboard, or with keys still to release
static uint32_t plugged;  // instances with a keyboard
static bool building;     // board_keys_step() is not through
static bool restore;      // a press of RESTORE waits
static uint32_t t_restore;
static uint32_t rekey_us, t_rekey;

void usb_keys_plug(unsigned instance) {
    if (instance < USB_KEYS_INSTANCES) {
        c64keys_init(&keys[instance], C64KEYS_POSITIONAL);
        live |= 1u << instance;
        plugged |= 1u << instance;
        usb_keys_work = true;
    }
}

void usb_keys_unplug(unsigned instance) {
    if (instance < USB_KEYS_INSTANCES) {
        c64keys_unplug(&keys[instance]);
        plugged &= ~(1u << instance);
        usb_keys_work = true;
    }
}

bool usb_keys_plugged(unsigned instance) {
    return instance < USB_KEYS_INSTANCES && (plugged & (1u << instance));
}

void usb_keys_report(unsigned instance, const uint8_t report[8]) {
    if (!usb_keys_plugged(instance)) {
        return;
    }
    c64keys_boot_report(&keys[instance], report);
    if (c64keys_take_restore(&keys[instance]) && !restore) {
        restore = true;
        t_restore = time_us_32();
    }
    usb_keys_work = true;
}

void usb_keys_rekey(uint32_t us) {
    rekey_us = us;
    t_rekey = time_us_32();
    usb_keys_work = true;
}

uint32_t usb_keys_turn(void) {
    if (building) {
        building = !board_keys_step();
        return STEP_US;
    }
    const uint32_t now = time_us_32();
    bool ready = false;  // core 1 has the keys as they should be
    if (board_keys_ready()) {
        uint64_t word = 0;
        bool busy = false;
        for (uint32_t left = live; left; left &= left - 1u) {
            const unsigned i = (unsigned)__builtin_ctz(left);
            word |= c64keys_step(&keys[i], now);
            if (c64keys_busy(&keys[i])) {
                busy = true;
            } else if (!(plugged & (1u << i))) {
                live &= ~(1u << i);  // all its keys are released
            }
        }
        const bool rekey = rekey_us && now - t_rekey >= rekey_us;
        if ((rekey || word != board_keys()) && board_keys_begin(word)) {
            t_rekey = now;
            building = true;
            usb_keys_changes = usb_keys_changes + 1;
            return STEP_US;
        }
        ready = !busy;
    }
    // RUN/STOP + RESTORE: the KERNAL's NMI routine looks for RUN/STOP in the
    // matrix, so it has to be there before the pulse.
    if (restore && (ready || now - t_restore >= RESTORE_WAIT_US)) {
        restore = false;
        board_restore_press();
        return STEP_US;
    }
    usb_keys_work = !ready || rekey_us;
    return 0;
}

#endif
