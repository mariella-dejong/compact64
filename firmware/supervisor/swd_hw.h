// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The SWD lines of U1401, U1501 and U1601 as GPIOs, for firmware_write.h
// (#343). They are inputs except during a write: a debug probe on the same
// lines (#255) must be able to drive them.

#ifndef SWD_HW_H
#define SWD_HW_H

#include "firmware_write.h"

void swd_hw_pins(c64swd_pins_t pins[FW_UNITS]);

#endif
