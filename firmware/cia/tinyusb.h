// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The core's Adafruit TinyUSB library, for the cia1-usbhost build (#228).
// Include it through this header, never directly: its cdc_host.h warns
// (-Wmissing-field-initializers) in every file that includes it, so the
// warning is turned off here for its headers only. Our own code keeps
// every warning.
//
// The library's own sources warn as well when the core compiles them. Those
// warnings are listed in firmware/warnings/cia1-usbhost.txt, and the
// pipeline fails on any difference (firmware/warnings/check.py), also when
// a file of ours includes the library directly.

#ifndef CIA_TINYUSB_H
#define CIA_TINYUSB_H

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include <Adafruit_TinyUSB.h>
#pragma GCC diagnostic pop

#endif
