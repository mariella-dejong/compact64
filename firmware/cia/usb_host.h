// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// CIA 1 (U1501) with the USB host for the keyboard on its own USB port
// (#12, #228): TinyUSB's host stack, served by core 0 next to the port pin
// watcher. Only in the build with CIA_USB_HOST 1 (build.sh cia1-usbhost).
//
// The keyboards' keys go to the matrix and to RESTORE (usb_keys.h), and the
// hotkeys (launcher, disk swap) to the supervisor. It also counts what the host stack
// does and how long core 0 spends on it, for the bench (#228).

#ifndef USB_HOST_H
#define USB_HOST_H

#include <stdint.h>

#ifndef CIA_USB_HOST
#define CIA_USB_HOST 0
#endif

#if CIA_USB_HOST

#ifdef __cplusplus
#include <Print.h>

// Core 0: starts the host stack and powers the keyboard port (USB_EN).
// From then on cia_bus_watch_ports() serves it, also while PHI2 runs. An
// error in the stack releases all keys and starts it again (usb_host.cpp).
void usb_host_start(void);
bool usb_host_running(void);
// It could not start again after an error, and stays off.
bool usb_host_failed(void);
// Core 0, from the watcher's hook (cia_bus_watch_hook, every 1 ms): serves
// the controller and the stack when they have work. In SCRATCH_Y.
#ifdef __cplusplus
extern "C" {
#endif
void usb_host_hook(void);
#ifdef __cplusplus
}
#endif
// Core 0, from loop(), while the bus stands still: the same.
void usb_host_task(void);
// Bench: a data sequence error, as if the controller had raised it.
void usb_host_error(void);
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
