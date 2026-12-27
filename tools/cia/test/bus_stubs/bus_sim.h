// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Stand-ins for the Pico SDK, as far as cia_bus.c and board_cia1.c need them
// to compile for handover.c. The registers are plain memory: enough for the
// functions that the test calls, not for the bus loop itself.

#ifndef BUS_SIM_H
#define BUS_SIM_H

#include <stdbool.h>
#include <stdint.h>

typedef unsigned uint;

#define __scratch_x(group)
#define __scratch_y(group)
#define __not_in_flash_func(name) name
#define __force_inline inline __attribute__((always_inline))
#define __dmb() __atomic_thread_fence(__ATOMIC_SEQ_CST)

typedef struct {
    volatile uint32_t gpio_in, gpio_hi_in, gpio_set, gpio_clr, gpio_togl, gpio_oe_set, gpio_oe_clr, gpio_oe_togl;
    volatile uint32_t gpio_hi_oe_set, gpio_hi_oe_clr, gpio_hi_togl, fifo_st, fifo_wr, fifo_rd;
} sio_hw_t;
typedef struct {
    volatile uint32_t ctrl, fstat, fdebug, flevel, irq, irq_force, input_sync_bypass, rxf[4], rxf_putget[4][4];
} pio_hw_t;
typedef struct {
    volatile uint32_t iser[2], ispr[2], icpr[2];
} nvic_hw_t;
typedef struct {
    volatile uint32_t proc_in_sync_bypass;
} syscfg_hw_t;
typedef struct {
    volatile uint32_t priority;
} busctrl_hw_t;
typedef pio_hw_t *PIO;
extern sio_hw_t sim_sio;
extern pio_hw_t sim_pio0;
extern nvic_hw_t sim_nvic;
extern syscfg_hw_t sim_syscfg;
extern busctrl_hw_t sim_busctrl;
#define sio_hw (&sim_sio)
#define pio0 (&sim_pio0)
#define nvic_hw (&sim_nvic)
#define syscfg_hw (&sim_syscfg)
#define busctrl_hw (&sim_busctrl)

#define SIO_FIFO_ST_VLD_BITS 1u
#define SIO_FIFO_ST_RDY_BITS 2u
#define PIO_FSTAT_RXEMPTY_LSB 8
#define PIO_FDEBUG_RXSTALL_LSB 0
#define PIO_FLEVEL_RX1_LSB 12
#define BUSCTRL_BUS_PRIORITY_PROC1_BITS 0x10u

uint32_t time_us_32(void);
void panic(const char *text) __attribute__((noreturn));
static inline uint32_t save_and_disable_interrupts(void) { return 0; }
static inline void restore_interrupts(uint32_t status) { (void)status; }
static inline void busy_wait_at_least_cycles(uint32_t cycles) { (void)cycles; }
static inline void busy_wait_us_32(uint32_t us) { (void)us; }

// What sets up the pins and the state machines does nothing here.
#define pio1 pio0
typedef struct {
    int unused;
} pio_sm_config;
typedef struct pio_program {
    const uint16_t *instructions;
    uint8_t length;
    int8_t origin;
    uint8_t pio_version;
} pio_program_t;
static inline pio_sm_config pio_get_default_sm_config(void) { return (pio_sm_config){0}; }
static inline uint pio_add_program(PIO pio, const pio_program_t *program) {
    (void)pio, (void)program;
    return 0;
}
#define gpio_init(...) ((void)0)
#define gpio_disable_pulls(...) ((void)0)
#define gpio_set_input_enabled(...) ((void)0)
#define gpio_set_drive_strength(...) ((void)0)
#define gpio_put(...) ((void)0)
#define gpio_set_dir(...) ((void)0)
#define gpio_set_oeover(...) ((void)0)
#define pio_gpio_init(...) ((void)0)
#define pio_claim_sm_mask(...) ((void)0)
#define pio_set_sm_mask_enabled(...) ((void)0)
#define pio_sm_init(...) ((void)0)
#define pio_sm_set_pindirs_with_mask(...) ((void)0)
#define sm_config_set_in_pins(...) ((void)0)
#define sm_config_set_in_pin_count(...) ((void)0)
#define sm_config_set_in_shift(...) ((void)0)
#define sm_config_set_out_pins(...) ((void)0)
#define sm_config_set_out_shift(...) ((void)0)
#define sm_config_set_jmp_pin(...) ((void)0)
#define sm_config_set_mov_status(...) ((void)0)
#define sm_config_set_clkdiv_int_frac8(...) ((void)0)
#define sm_config_set_fifo_join(...) ((void)0)
#define sm_config_set_wrap(...) ((void)0)

#endif
