// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The firmware versions of the controllers on the supervisor's I2C link
// (#53). This one file is both what each controller reports in the VERSION
// and MINOR registers (c64link.h) and the manifest the supervisor checks
// them against at start-up (firmware/supervisor/controllers.c), so images
// built from the same commit always match.
//
// - Raise MINOR with every change that the supervisor or the system needs:
//   an older controller is then refused with code 44, 45 or 46.
// - Raise MAJOR (and set MINOR to 0) when an older supervisor can no longer
//   work with the controller: it then refuses the controller as unknown.
//
// The registers of the build ID (#358) raised neither: they are only for the
// log, and the supervisor does without them. TARGET and MHZ (#386) raised
// MINOR: without them nothing tells a bench build from a board build.
//
// The supervisor accepts the same MAJOR with the same or a higher MINOR.

#ifndef C64VERSIONS_H
#define C64VERSIONS_H

// U1401, the RAM and ROM controller (firmware/u1401).
#define U1401_VERSION_MAJOR 0
// 2: LINK_REG_ROMS (#52), 3: LINK_REG_CLEAR (#88), 5: the source of the ROM
// images in LINK_REG_ROMS (#52), 6: the direct RAM load (#97), 7:
// LINK_REG_STORE (#52), 8: LINK_REG_TARGET (#386). 4 is not used.
#define U1401_VERSION_MINOR 8
// The lowest clock that the supervisor accepts, in MHz. At 150 MHz the bench
// showed the VIC-II's reads and those that the CPU serves too slow; 300 is
// what it was tested with. firmware/u1401's board build does not compile below it.
#define U1401_MIN_MHZ 300

// U1501 and U1601, the CIA controllers (firmware/cia).
#define CIA_VERSION_MAJOR 0
// 2: LINK_REG_TARGET (#386).
#define CIA_VERSION_MINOR 2
// Slower, the read data comes after PHI2 has fallen (#386). firmware/cia
// does not compile below it either.
#define CIA_MIN_MHZ 300

#endif
