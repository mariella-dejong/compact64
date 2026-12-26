// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// PIO and DMA engine of the bus exerciser. Five state machines play four
// lists, all started on the same clock:
//
//   PIO0 (GPIO base 0)   SM0 wave24   GPIO8 to GPIO31: A0-A15, selects, R/~W, VA4, VA5
//                        SM1 data8    GPIO0 to GPIO7: D0-D7, values and directions
//                        SM2 sample16 reads GPIO0 to GPIO15
//   PIO1 (GPIO base 16)  SM0 wave16   GPIO32 to GPIO47: GR/~W, ~VA14, ~VA15, AEC, PHI2, ~CAS,
//                                     and MARK when enabled
//                            (wave16od in CIA mode: pulls the port lines of
//                            ex_set_dyn() low)
//                        SM1 sample16 reads GPIO32 to GPIO47: COLORD, sense wires, DUT trigger
//                            (sample32 in CIA mode: GPIO16 to GPIO47)

#ifndef EXERCISER_ENGINE_H
#define EXERCISER_ENGINE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Exerciser-only pins (the firmware under test leaves these free on the bench).
#define EX_GPIO_SENSE_D0 42  // D0 on the DUT side of its series resistor
#define EX_GPIO_SENSE_D7 43  // D7 on the DUT side of its series resistor
#define EX_GPIO_MARK     45  // high during each batch, for a logic analyser; off by default,
                             // because the DUT drives its heartbeat LED on GPIO45

// Outputs driven by wave16 (PIO1), as GPIO_HI bits.
#define EX_W1_OUTPUTS ((1u << (35 - 32)) | (1u << (34 - 32)) | (1u << (33 - 32)) | (1u << (32 - 32)) | \
                       (1u << (46 - 32)) | (1u << (47 - 32)))

// List capacities, in words.
#define EX_W0_WORDS 16384
#define EX_W1_WORDS 8192
#define EX_D_WORDS  4096
#define EX_S_WORDS  2048

extern uint32_t ex_w0[EX_W0_WORDS];
extern uint32_t ex_w1[EX_W1_WORDS];
extern uint32_t ex_d[EX_D_WORDS];
extern uint32_t ex_s[EX_S_WORDS];   // sampler hold times, shared by both samplers
extern uint32_t ex_rx0[EX_S_WORDS]; // GPIO0 to GPIO15 at each sample
extern uint32_t ex_rx1[EX_S_WORDS]; // GPIO32 to GPIO47 at each sample, GPIO16 to GPIO47 in CIA mode

typedef struct {
    uint32_t n_w0, n_w1, n_d, n_s;
    uint32_t total_ticks;  // run length, including the padding at the end
} ex_lists_t;

typedef struct {
    bool tx_stall;  // a list ran dry before its end: timing invalid
    bool rx_stall;  // a sampler could not push: timing invalid
    bool timeout;   // the run did not finish
} ex_run_result_t;

void ex_engine_init(void);
// U301 mode (u301.h): stops the state machines and makes every pin an
// input; ex_engine_attach() gives the pins back for U1401 or CIA mode.
void ex_engine_release(void);
void ex_engine_attach(bool cia);
// CIA mode (#182): only A0 to A3, the bench TOD pin (GPIO18), ~RESET,
// ~FLAG, PHI2, R/~W and ~CS are outputs (plus D0 to D7 as the lists say, and
// CNT and SP after ex_set_serial()); every other pin is an input with its pull-up, as the CIA
// controller's lines are open drain; the second sampler reads GPIO16 to
// GPIO47 instead of GPIO32 to GPIO47. Off: the U1401 set-up of #159.
void ex_engine_set_cia(bool on);
bool ex_engine_cia(void);
// CIA mode: the lines of the controllers' ports that the exerciser may pull
// low, open drain (GPIO15 to GPIO17 and GPIO27 to GPIO39). Not GPIO36, GPIO38
// and GPIO39 with CIA 2, which drives them high too. Nothing in U1401 mode.
#define EX_PORT_PINS 0x000000FFF8038000ull
void ex_set_pulls(uint64_t mask);
// CIA mode: the port lines on GPIO32 to GPIO39 in `mask` follow the second
// wave list during a run (1 pulls the line low), starting from `first`'s
// bits; the others go back to ex_set_pulls(). Open drain, except the lines
// in `pp`, which the exerciser drives high too: only lines the DUT never
// drives. Leave out ex_set_pulls()'s lines, and lines the DUT drives.
#define EX_DYN_PINS 0x000000FF00000000ull
void ex_set_dyn(uint64_t mask, uint64_t first, uint64_t pp);
// CIA mode: drives CNT and SP (GPIO12, GPIO13) as the lists say, or leaves
// them to the CIA. Only between runs, and only drive them after a run that
// ended with ~RESET low, so that the CIA has let go of them.
#define EX_SERIAL_PINS 0x3000ull
void ex_set_serial(bool drive);
// Drives MARK (GPIO45) or leaves it an input. Only enable it when GPIO45 is
// not connected to the DUT.
void ex_set_mark(bool on);
bool ex_mark_enabled(void);
uint32_t ex_sys_hz(void);
// Sets all exerciser outputs to an idle state: `pins` holds the values for
// GPIO0 to GPIO47, D0 to D7 are inputs.
void ex_set_idle(uint64_t pins);
void ex_run(const ex_lists_t *lists, uint64_t first_pins, ex_run_result_t *result);

#ifdef __cplusplus
}
#endif

#endif
