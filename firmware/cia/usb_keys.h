// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// From the USB keyboards' reports to CIA 1's keyboard matrix (#12), and
// their RESTORE key (#92). Compact64Keys maps the keys; the keys of all
// keyboards together go to the matrix model (board_keys_begin()), which adds
// ghosting and the joysticks (cia_matrix.h).
//
// All on core 0. The callbacks of the host stack only note what changed.
// The work happens in usb_keys_turn(), from the port pin watcher's hook, in
// steps short enough for the watcher: core 1 gets the new keys at once, with
// the last step.
//
// tools/cia/test/keyboard.cpp runs this file on the host.

#ifndef USB_KEYS_H
#define USB_KEYS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define USB_KEYS_INSTANCES 12u  // CFG_TUH_HID: HID interfaces, counted over all devices

// A keyboard came or went (all its keys are released), and its boot
// protocol report.
void usb_keys_plug(unsigned instance);
void usb_keys_unplug(unsigned instance);
void usb_keys_report(unsigned instance, const uint8_t report[8]);
bool usb_keys_plugged(unsigned instance);

// Whether usb_keys_turn() has something to do.
extern volatile bool usb_keys_work;
// One step. Returns in how many microseconds it wants the next one, or 0:
// with the next regular call of the hook.
uint32_t usb_keys_turn(void);

// Bench: every `us` microseconds or so (0: never), sets the matrix up again
// with the same keys, which changes nothing but takes all the work
// of a change. And how many times the matrix was set up.
void usb_keys_rekey(uint32_t us);
extern volatile uint32_t usb_keys_changes;

#ifdef __cplusplus
}
#endif

#endif
