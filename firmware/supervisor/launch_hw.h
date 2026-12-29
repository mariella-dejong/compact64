// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The board side of the launcher service (launch.h): the I2C transport to
// U1401 on I2C0. The SD card is in sd_hw.h.

#ifndef LAUNCH_HW_H
#define LAUNCH_HW_H

#include "launch.h"

#ifdef __cplusplus
extern "C" {
#endif

// Transport over I2C0 (set up by hw_init(), 400 kHz) to U1401.
extern const ul_link_t launch_hw_link;

#ifdef __cplusplus
}
#endif

#endif
