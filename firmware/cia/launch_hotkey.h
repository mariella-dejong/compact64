// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The launcher hotkey on the USB keyboard (#12, #97): Alt + F12. CIA 1
// (U1501) watches the keyboard's reports for it and sets bit 0 of the
// link's EVENTS register (c64link.h), which the supervisor polls and
// clears; the supervisor then starts the launcher, as it does when the
// reset button is released after 2 to 5 s.
//
// Why Alt + F12: neither key gives a C64 key in the key mapping of #12
// (Compact64Keys, positional and symbolic, with and without Shift: see
// its README), so no C64 program can see the hotkey, nor can it type
// anything by mistake. F12 also opens the menu of VICE's SDL version.
// Alt is needed so that a lone F12, pressed by accident, does nothing.
//
// The rule: the hotkey fires once when F12 and either Alt key (left or
// right) are down together, in either order, and again only after F12 or
// both Alt keys have been let go. Other keys held at the same time do not
// stop it. A report in the phantom state (error usages 0x01 to 0x03, too
// many keys at once) is ignored: it says nothing about which keys are down.
//
// Several keyboards (a hub, or a keyboard with more than one keyboard
// interface) each have their own state: Alt on one and F12 on another do not
// make the hotkey, and a report from one does not end the press on another.
//
// Plain C without the Pico SDK or TinyUSB, for the host test in
// tools/link/test.

#ifndef LAUNCH_HOTKEY_H
#define LAUNCH_HOTKEY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAUNCH_HOTKEY_USAGE 0x45u  // F12 (HID Keyboard/Keypad page)
#define LAUNCH_HOTKEY_MODS 0x44u   // left Alt (bit 2) or right Alt (bit 6) of the modifier byte

typedef struct {
    bool down;         // the combination is down now
    uint32_t presses;  // times it fired
} launch_hotkey_t;

void launch_hotkey_init(launch_hotkey_t *h);
// A boot protocol keyboard report: the modifier byte, a reserved byte and
// up to six usages (0 = none). True once for each press of the hotkey.
bool launch_hotkey_report(launch_hotkey_t *h, const uint8_t *report, size_t len);
// The keyboard is gone: nothing is down any more.
void launch_hotkey_unplug(launch_hotkey_t *h);

// One state for each HID instance of the USB host (TinyUSB's index, below
// CFG_TUH_HID; usb_host.cpp checks that there are enough). Starts as zeros.
#define LAUNCH_HOTKEY_INSTANCES 12u

typedef struct {
    launch_hotkey_t h[LAUNCH_HOTKEY_INSTANCES];
} launch_hotkeys_t;

// The same for one instance; an instance that does not exist never fires.
bool launch_hotkeys_report(launch_hotkeys_t *all, unsigned instance, const uint8_t *report, size_t len);
void launch_hotkeys_unplug(launch_hotkeys_t *all, unsigned instance);

#ifdef __cplusplus
}
#endif

#endif
