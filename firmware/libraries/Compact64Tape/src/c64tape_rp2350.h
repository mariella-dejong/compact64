// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The virtual Datasette's hardware on the supervisor (#101): the cassette
// lines, a PIO state machine and a DMA channel.
//
//   GPIO24  CASS_RD     through R1338 (220 Ohm), open drain: the PIO program
//   GPIO25  CASS_SENSE  through R1339 (220 Ohm), open drain: PLAY pressed
//   GPIO26  CASS_MOTOR  through R1340 (1k), input, low = motor on
//   GPIO27  CASS_WRT    through R1341 (1k), input (recording: not yet)
//
// Resources, all chosen in c64tape_rp2350_config_t so that they can be
// moved out of the way of the rest of the supervisor:
//
//   - one state machine and 23 instructions of program memory, on PIO2 by
//     default (the supervisor's start-up code uses PIO0);
//   - one DMA channel (any free one by default), which feeds the state
//     machine from a ring of words in RAM; its "transfer done" interrupt,
//     on DMA_IRQ_1 by default as a shared handler, restarts it with the
//     words written since. The handler is short: no tape work runs in it;
//   - one hardware spin lock (any free one), between that interrupt and
//     the deck, so that the deck may run on the other core than the
//     interrupt;
//   - RAM: the ring of C64TAPE_RP2350_RING_WORDS words (8 KB, aligned to its
//     size for the DMA ring mode) and its marks (16 KB);
//   - CPU: c64tape_poll() from the main loop, which reads the image and
//     computes the words; nothing else. The state machine times every edge
//     by itself, so the timing does not depend on what the cores do, and
//     the supervisor's other work (the start-up loop, the virtual drive on
//     core 1 or another PIO) only has to call c64tape_poll() often enough:
//     the ring holds 1024 edges, at least 0.2 s of the fastest turbo tape.
//
// The DMA interrupt is enabled on the core that calls c64tape_rp2350_init();
// the deck (c64tape_poll() and the other c64tape_* calls) may run on either
// core, but all of it on one.
//
// Interrupts off: the state machine and the DMA play on without the CPU,
// but only the words the DMA has been given; the interrupt gives it more
// when it has moved them all. Before anything that keeps the interrupts of
// the DMA interrupt's core off or parks the cores for longer than a few
// ms (a flash erase: 45 ms typical, 400 ms at most for a 4 KB sector),
// check c64tape_unattended_us() (c64tape.h). With the default ring it
// reaches about 0.2 s with turbo loaders and 0.4 s with the KERNAL's
// format right after a handover; a larger ring
// (-DC64TAPE_RP2350_RING_LOG2=12 or 13, 24 bytes of RAM per edge) covers
// more, or the operation waits until the tape is stopped.
//
// Nothing is touched before c64tape_rp2350_init(): without it the cassette
// lines stay inputs.

#ifndef C64TAPE_RP2350_H
#define C64TAPE_RP2350_H

#include <stdbool.h>
#include <stdint.h>

#include "c64tape.h"

#ifdef __cplusplus
extern "C" {
#endif

#define C64TAPE_PIN_RD 24
#define C64TAPE_PIN_SENSE 25
#define C64TAPE_PIN_MOTOR 26
#define C64TAPE_PIN_WRT 27

#ifndef C64TAPE_RP2350_RING_LOG2
#define C64TAPE_RP2350_RING_LOG2 11  // words: 1024 edges
#endif
#define C64TAPE_RP2350_RING_WORDS (1u << C64TAPE_RP2350_RING_LOG2)

// A Datasette motor takes a moment to come up to speed; the KERNAL waits
// for it after it switches the motor on. The tape stands for this long
// after CASS_MOTOR goes low (0: at once).
#define C64TAPE_SPINUP_MS 100u

typedef struct {
    unsigned pio;        // 0, 1 or 2 (default 2)
    int sm;              // state machine, -1: any free one (default)
    int dma;             // DMA channel, -1: any free one (default)
    unsigned dma_irq;    // 0 or 1: DMA_IRQ_0 or DMA_IRQ_1 (default 1)
    uint32_t spinup_ms;  // default C64TAPE_SPINUP_MS
    unsigned pin_rd, pin_sense, pin_motor;
} c64tape_rp2350_config_t;

void c64tape_rp2350_default_config(c64tape_rp2350_config_t *cfg);

// Claims the resources, loads the program and makes the port for the deck
// (c64tape_deck_init with c64tape_rp2350_ring() and c64tape_rp2350_marks()).
// CASS_RD and CASS_SENSE stay released. False if no state machine, program
// space, DMA channel or spin lock is free.
bool c64tape_rp2350_init(const c64tape_rp2350_config_t *cfg, c64tape_port_t *port);

uint32_t *c64tape_rp2350_ring(void);
c64tape_mark_t *c64tape_rp2350_marks(void);
// The state machine's clock (the system clock: no divider).
uint32_t c64tape_rp2350_pio_hz(void);

#ifdef __cplusplus
}
#endif

#endif
