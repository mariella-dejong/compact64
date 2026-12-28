// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// CIA 1 (U1501) with the USB host for the keyboard on its own USB port
// (#12, #228): TinyUSB's host stack, served by core 0 next to the port pin
// watcher. Only in the build with CIA_USB_HOST 1 (build.sh cia1-usbhost).
//
// For now this is the bench test of #228: it counts what the host stack
// does and how long core 0 spends on it. Of the keys, only RESTORE (Page Up,
// #92) and the launcher hotkey do something: it passes no keys on to the
// matrix yet (that is #12).

#ifndef USB_HOST_H
#define USB_HOST_H

#include <stdint.h>

#ifndef CIA_USB_HOST
#define CIA_USB_HOST 0
#endif

#if CIA_USB_HOST

#ifdef __cplusplus
#include <Print.h>

// Core 0: powers the keyboard port (USB_EN) and starts the host stack.
// From then on cia_bus_watch_ports() serves it, also while PHI2 runs.
void usb_host_start(void);
bool usb_host_running(void);
// Core 0, from the watcher's hook (cia_bus_watch_hook, every 1 ms): serves
// the controller and the stack when they have work. In SCRATCH_Y.
#ifdef __cplusplus
extern "C" {
#endif
void usb_host_hook(void);
#ifdef __cplusplus
}
#endif
// Core 0, from loop(), while the bus stands still: the host stack's task.
void usb_host_task(void);
// Bench: core 0 also stays away from the pins for `clocks` clocks in every
// `every`-th call of the hook, as a stand-in for the work of a keyboard's
// reports (0: none). Works with the host stack off too.
void usb_host_load(uint32_t clocks, uint32_t every);
// What the host stack did, as a `usb ...` line, and clearing the counters.
void usb_host_report(Print &out);
void usb_host_clear(void);
// Bench: the fewest and the most clocks of 100 calls of the hook in a row.
uint32_t usb_host_time(uint32_t *max_out);
// Bench: clocks of TinyUSB's calls with nothing to do, from flash, each
// twice (first, second): tuh_task_event_ready(), tuh_task_ext(), the
// controller's interrupt handler.
void usb_host_time_stack(uint32_t out[6]);
#endif

#endif

#endif
