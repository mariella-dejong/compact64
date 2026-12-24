// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Stand-ins for the Pico SDK calls of Compact64Link (c64link.c) on the host:
// I2C0's registers as plain memory, which link_test.c fills before each
// call of link_service() as the DesignWare target engine would.

#ifndef LINK_TEST_SIM_H
#define LINK_TEST_SIM_H

#include <stdbool.h>
#include <stdint.h>

typedef unsigned int uint;

#define __scratch_y(group) __attribute__((section(".scratch_y_" group)))
#define __not_in_flash(group) __attribute__((section(".ram_" group)))

#define GPIO_FUNC_I2C 3
#define I2C0_IRQ 36

#define I2C_IC_CON_RX_FIFO_FULL_HLD_CTRL_BITS 0x00000200u
#define I2C_IC_DATA_CMD_FIRST_DATA_BYTE_BITS 0x00000800u
#define I2C_IC_INTR_MASK_M_STOP_DET_BITS 0x00000200u
#define I2C_IC_INTR_MASK_M_TX_ABRT_BITS 0x00000040u
#define I2C_IC_INTR_MASK_M_RD_REQ_BITS 0x00000020u
#define I2C_IC_INTR_MASK_M_RX_FULL_BITS 0x00000004u
#define I2C_IC_RAW_INTR_STAT_STOP_DET_BITS 0x00000200u
#define I2C_IC_RAW_INTR_STAT_TX_ABRT_BITS 0x00000040u
#define I2C_IC_RAW_INTR_STAT_RD_REQ_BITS 0x00000020u
#define I2C_IC_RAW_INTR_STAT_RX_FULL_BITS 0x00000004u
#define I2C_IC_STATUS_SLV_ACTIVITY_BITS 0x00000040u

typedef struct {
    uint32_t con, data_cmd, raw_intr_stat, intr_mask, rx_tl, enable, status;
    uint32_t clr_rd_req, clr_tx_abrt, clr_stop_det;
} i2c_hw_t;

typedef struct i2c_inst i2c_inst_t;
extern i2c_inst_t *const i2c0;
extern i2c_hw_t sim_i2c0;
#define i2c0_hw (&sim_i2c0)

uint i2c_init(i2c_inst_t *i2c, uint baudrate);
void i2c_set_slave_mode(i2c_inst_t *i2c, bool slave, uint8_t addr);
void gpio_set_function(uint gpio, int fn);
void gpio_pull_up(uint gpio);
void irq_set_exclusive_handler(uint num, void (*handler)(void));
void irq_set_enabled(uint num, bool enabled);
uint32_t save_and_disable_interrupts(void);
void restore_interrupts(uint32_t status);

static inline void hw_set_bits(volatile uint32_t *addr, uint32_t mask) {
    *addr |= mask;
}

#endif
