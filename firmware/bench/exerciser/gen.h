// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Bus cycle generator and checker of the exerciser. A batch is a run of C64
// cycles, each a VIC-II half (PHI2 low) and a 6510 half (PHI2 high). Every
// edge is placed from a timing model in nanoseconds; the cycle times scale
// with `speed`, the chip delays do not. Reads are checked against a model of
// the memory, which starts from the shared test pattern (c64bus_bench.h).

#ifndef EXERCISER_GEN_H
#define EXERCISER_GEN_H

#include <stdbool.h>
#include <stdint.h>

#include "engine.h"

#ifdef __cplusplus
extern "C" {
#endif

// Kinds of half cycle; the weights choose how often each one occurs.
enum {
    K_V_REFRESH,  // VIC-II half without a select (refresh, idle)
    K_V_RAM,      // VIC-II reads RAM (A12, A13 late on VA4, VA5)
    K_V_CHAR,     // VIC-II reads the character ROM
    K_C_RAM_R,    // 6510 reads RAM
    K_C_RAM_W,    // 6510 writes RAM
    K_C_BASIC,    // 6510 reads the BASIC ROM
    K_C_KERNAL,   // 6510 reads the KERNAL ROM
    K_C_CHAR,     // 6510 reads the character ROM
    K_C_COL_R,    // 6510 reads colour RAM (D0 to D3)
    K_C_COL_W,    // 6510 writes colour RAM
    K_C_IDLE,     // 6510 accesses I/O: no select, sometimes data on the bus
    K_C_RELEASE,  // 6510 reads RAM, then the exerciser checks the release (sense wires)
    K_C_READBACK, // 6510 reads back a recent RAM or colour RAM write
    K_B_CACC,     // bad line: VIC-II c-access in the 6510 half (AEC low)
    K_C_IO_W,     // 6510 writes CIA 2's PRA or DDRA (bank_writes; not picked by weight)
    K_COUNT
};

// Checks, as reported.
enum {
    CK_RAM_R, CK_RAM_RB, CK_BASIC, CK_KERNAL, CK_CHAR, CK_COL_R, CK_COL_RB,
    CK_VIC_RAM, CK_VIC_CHAR, CK_CACC_RAM, CK_CACC_COL, CK_RELEASE,
    // CIA mode (gen_cia.c): reads by register group, ~IRQ every cycle, and the
    // output pins: port lines, CIA 2's serial bus outputs, ~PC, CNT and SP,
    // and CIA 2's VIC-II bank (~VA14, ~VA15: PA0, PA1, not in cia_out).
    CK_CIA_PORT, CK_CIA_REG, CK_CIA_TIMER, CK_CIA_TOD, CK_CIA_ICR, CK_CIA_IRQ,
    CK_CIA_OUT, CK_CIA_SERIAL, CK_CIA_PC, CK_CIA_SP, CK_CIA_BANK,
    CK_COUNT
};
extern const char *const ex_check_names[CK_COUNT];

typedef struct {
    // Cycle times, scaled by 100 / speed (ns).
    int32_t half_ns;      // half cycle: 507 PAL, 489 NTSC
    int32_t t_cas;        // ~CAS falls, after the half starts
    int32_t t_addr;       // 6510 address and R/~W valid
    int32_t t_vaddr;      // VIC-II A0 to A11 valid (after ~RAS and the latch)
    int32_t t_dv;         // 6510 write data valid
    int32_t t_setup;      // reader's setup time before the half ends (sample mode 0)
    // Chip delays, not scaled (ns).
    int32_t t_cas_rise;   // ~CAS rises, relative to the end of the half
    int32_t d_casram;     // ~CAS to ~CASRAM, both edges (CPLD, #93)
    int32_t t_col;        // ~CAS to the column address on VA4 and VA5
    int32_t t_pla;        // address to chip select (CPLD)
    int32_t t_dhold;      // 6510 write data hold after the half ends
    int32_t t_pre_start;  // precharge of D to the inverse data, after the half starts
    int32_t t_pre_end;    // precharge released this long before the select falls
    int32_t t_rel_drive;  // release check: drive D this long after the select rises
    int32_t t_rel_sample; // release check: sample the sense wires this long after it rises
    int32_t sample_mode;  // 0: at the end of the half minus t_setup; 1: select fall + sample_off
    int32_t sample_off;   // ns, sample mode 1
    int32_t speed;        // percent of the real cycle rate
    int32_t cycles;       // cycles per batch
    int32_t bank;         // VIC-II bank 0 to 3, or 4 for a random bank per batch
    int32_t bank_switch;  // percent of cycles in which the bank changes, as after a write to CIA 2's $DD00
    int32_t bank_at;      // ... ns after PHI2 falls (the cycle starts) at which ~VA14 and ~VA15 change
    int32_t bank_writes;  // 1: each bank switch is a 6510 write to CIA 2 ($DDx0, $DDx2) in the cycle
                          //   before; 2: the same, but ~VA14 and ~VA15 stay low (bank 3); 0: pins only
    int32_t weight[K_COUNT];
    // CIA mode (gen_cia.c).
    int32_t cia_w_idle;   // weights: cycle without an access to the CIA,
    int32_t cia_w_read;   //   a read of a random register,
    int32_t cia_w_write;  //   a write of a random value to a random register
    int32_t cia_ports;    // 1: check reads of PRA and PRB, with lines pulled low, and the output pins (see README)
    int32_t cia_settle;   // ns from a port line's release until its level is checked
    int32_t cia_tod;      // cycles between TOD edges on GPIO18, 0 for none
    int32_t cia_flag;     // cycles between ~FLAG pulses, 0 for none
    int32_t cia_serial;   // percent of batches in which the exerciser drives CNT and SP; else the CIA may
    int32_t cia_cnt;      // ... cycles between CNT edges in them, 0 for random
    int32_t cia_model;    // 0: 6526, 1: 8521 (set the DUT to the same)
    int32_t cia_cpu;      // 1: 6510 traffic from a 6502 core (cia_cpu.c); 0: random accesses (stress)
    int32_t cia_cpu_pct;  // 6510 traffic: percent of memory operands aimed at the CIA
    int32_t cia_rdy;      // 6510 traffic: 1 for badline and sprite RDY stalls
    int32_t cia_poll;     // 6510 traffic: percent of batches that run a polling program
    int32_t cia_poll_serial; // ... percent of those that use the serial port
    int32_t cia_poll_min; // ... added to its timer latches (0 to 61), up to 194
    int32_t cia_unit;     // 6510 traffic: the CIA's interrupt on ~IRQ (1) or ~NMI (2)
    int32_t cia_keys_lo;  // CIA 1 with cia_ports: the keys pressed in the DUT's matrix (its `keys`),
    int32_t cia_keys_hi;  //   bit 8 * column + row; columns 0 to 3 here, 4 to 7 in _hi
    int32_t cia_pins;     // cia_ports: percent of cycles in which a port line on GPIO32 to GPIO39 is pulled
                          //   low or released (0: the pulls stay for the whole batch)
    int32_t cia_pin_at;   // ... ns before PHI2 rises at which it changes (0 to half a cycle), -1 for random
    int32_t cia_pin_setup; // ... ns before PHI2 rises from which a read must see a change (6526 T_PS: 300)
    int32_t cia_drive;    // CIA 2, 6510 traffic, cia_ports: percent of batches with a fast loader and a drive
                          //   on the serial bus (cia_drive.h); CLK and DATA in then follow the bus
    int32_t cia_bus_ns;   // ... ns from the end of a cycle to the C64's change on the bus (6526 T_PD and U1602)
    int32_t cia_cs_at;    // ns after PHI2 rises at which ~CS falls (A0 to A3 and R/~W t_pla before), as on
                          //   the board (#247); -1: as before, the address t_addr into phase 1
    int32_t cia_cs_off;   // cia_cs_at >= 0: ns after PHI2 falls at which ~CS rises (negative: before it)
} ex_params_t;

typedef struct {
    const char *name;
    int32_t *value;
} ex_param_ref_t;

extern ex_params_t ex_params;
extern const ex_param_ref_t ex_param_refs[];
extern const unsigned ex_param_count;

void ex_params_default_pal(void);
void ex_params_ntsc(void);

typedef struct {
    uint32_t n[CK_COUNT];
    uint32_t err[CK_COUNT];
    uint32_t batches, cycles, samples, errors;
    uint32_t moved;      // edges moved because they were closer than a list allows
    uint32_t max_move;   // largest such move, in clocks (at most 3)
    uint32_t overflow;   // batches cut short because a list was full
    uint32_t tx_stall, rx_stall, timeout;
} ex_stats_t;

typedef struct {
    uint32_t batch, cycle;
    uint8_t check;
    uint16_t addr;
    uint8_t exp_d, got_d, mask_d, exp_c, got_c, mask_c, exp_s, got_s, mask_s;
    uint32_t exp_o, got_o, mask_o;  // CIA mode: the output pins, GPIO12 to GPIO43
} ex_failure_t;

#define EX_MAX_FAILURES 8
extern ex_failure_t ex_failures[EX_MAX_FAILURES];
extern unsigned ex_failure_count;

// Resets the memory model to the test pattern `seed` (as `fill` on the DUT).
void ex_model_fill(uint32_t seed);
uint8_t ex_model_ram(uint16_t addr);

// Puts the bus in its idle state: selects high, AEC high, D0 to D7 released.
void ex_go_idle(void);

// Builds, runs and checks `batches` batches, adding to `stats`.
void ex_run_batches(uint32_t batches, uint32_t seed, ex_stats_t *stats);

// CIA mode (gen_cia.c): the exerciser plays the 6510 towards a CIA
// controller and checks it against its own copy of the 6526 model.
void ex_cia_go_idle(void);
void ex_cia_run_batches(uint32_t batches, uint32_t seed, ex_stats_t *stats);

// The batch `seed` again and again for `ms`, as one long run of PHI2 (#385):
// the controller must take the few microseconds between two rounds for PHI2
// running (CIA_BUS_IDLE_US, 50 us). Checks the reads of PRA and PRB in every
// round, and everything, into `stats`, in the last. False if the batch does
// not fit.
typedef struct {
    uint32_t rounds;
    uint32_t reads, late;  // reads of PRA and PRB, and wrong ones
    uint32_t bad;          // rounds that stalled, not checked
    uint32_t max_gap_us;   // the longest time between two rounds
    uint32_t run_us;       // from the first round's start to the last one's end
} ex_hold_t;
#define EX_HOLD_MAX_GAP_US 50u
bool ex_cia_hold(uint32_t ms, uint32_t seed, ex_hold_t *h, ex_stats_t *stats);

// Trace: one batch with extra samples every `step` clocks, starting `phase`
// clocks into the batch, during its first `cycles` cycles, as a logic
// analyser on the exerciser's inputs. The DMA keeps up with a step of 6
// clocks; replaying the same seed with phases 0 to step - 1 fills in the
// clocks between (equivalent-time sampling). Every
// sample in that window, extra or checked, becomes an entry with the
// exerciser's outputs at that tick. Extra samples give way to checked ones,
// so the checks see the same timing as in `run`.
typedef struct {
    uint32_t tick;   // exerciser clocks from the start of the batch
    uint64_t out;    // exerciser outputs (GPIO8 to GPIO47) as set at `tick`
    uint16_t d;      // exerciser D0 to D7: values | directions << 8
    uint8_t kind;    // a CK_* value for a checked sample, EX_TRACE_EXTRA otherwise
    uint8_t exp_d, exp_c;
    uint16_t addr;
    uint32_t cycle;
    uint32_t rx0;    // GPIO0 to GPIO15 as sampled
    uint32_t rx1;    // GPIO32 to GPIO47 as sampled
} ex_trace_t;

#define EX_TRACE_EXTRA 0xFF
#define EX_TRACE_MAX   1024
extern ex_trace_t ex_trace[EX_TRACE_MAX];
extern unsigned ex_trace_n;

// Runs one batch with the trace on; `stats` as for ex_run_batches.
void ex_trace_batch(uint32_t seed, uint32_t step, uint32_t cycles, uint32_t phase, ex_stats_t *stats);

// Calibration with the DUT disconnected and a jumper from `out_gpio` to
// `in_gpio`: drives a rising edge and samples `offset` clocks later. Returns
// how many of `reps` samples read high.
uint32_t ex_calibrate(uint32_t out_gpio, uint32_t in_gpio, int32_t offset, uint32_t reps, bool *ok);

#ifdef __cplusplus
}
#endif

#endif
