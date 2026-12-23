// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's virtual Datasette (#101): the deck (c64tape.h) and its
// hardware on the RP2350 (c64tape_rp2350.h). Needs Compact64Sd (c64img.h).
//
// COMPACT64_DATASETTE is the switch for the supervisor firmware (#100): 1
// (the default since the supervisor plays tapes) builds the virtual
// Datasette in, 0 leaves the cassette lines alone. Build with
// -DCOMPACT64_DATASETTE=0 to turn it off.

#ifndef COMPACT64TAPE_H
#define COMPACT64TAPE_H

#ifndef COMPACT64_DATASETTE
#define COMPACT64_DATASETTE 1
#endif

#include "c64tape.h"
#include "c64tape_rp2350.h"

#endif
