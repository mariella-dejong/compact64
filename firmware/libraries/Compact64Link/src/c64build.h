// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The build ID (#358) from c64build_id.h, which firmware/build_id.py writes
// for each build with firmware/build.sh. Without it (the Arduino IDE, the host
// tests) everything is 0: no ID.

#ifndef C64BUILD_H
#define C64BUILD_H

#if __has_include("c64build_id.h")
#include "c64build_id.h"
#endif

// This image, in the controllers' builds: LINK_REG_SOURCES, LINK_REG_OPTIONS.
#ifndef C64BUILD_SOURCES
#define C64BUILD_SOURCES 0u
#define C64BUILD_OPTIONS 0u
#endif

// The controllers' sources beside the supervisor's, in the supervisor's build.
#ifndef C64BUILD_U1401_SOURCES
#define C64BUILD_U1401_SOURCES 0u
#define C64BUILD_CIA_SOURCES 0u
#endif

#endif
