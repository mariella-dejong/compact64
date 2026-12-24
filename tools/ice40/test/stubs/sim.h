// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host stand-ins for the few Pico SDK calls of the iCE40 loader
// (firmware/libraries/Compact64Ice40), connected to the iCE40 model in
// ../load.c. Time is simulated: sim_ns moves on with waits and SPI clocks.

#ifndef SIM_H
#define SIM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef unsigned int uint;

#define NUM_BANK0_GPIOS 48u

extern uint64_t sim_ns;

// GPIO
enum gpio_function { GPIO_FUNC_SPI = 1, GPIO_FUNC_SIO = 5 };
#define GPIO_OUT 1
#define GPIO_IN 0
void gpio_init(uint gpio);
void gpio_put(uint gpio, bool value);
bool gpio_get(uint gpio);
void gpio_set_dir(uint gpio, bool out);
void gpio_set_function(uint gpio, enum gpio_function fn);
void gpio_disable_pulls(uint gpio);
void gpio_pull_down(uint gpio);

// SPI
typedef struct {
    uint32_t sr, dr, icr;
} spi_hw_t;
typedef struct spi_inst spi_inst_t;
extern spi_inst_t *const spi0;
extern spi_inst_t *const spi1;
#define SPI_SSPSR_TFE_BITS 0x1u
#define SPI_SSPSR_BSY_BITS 0x10u
#define SPI_SSPICR_RORIC_BITS 0x1u
typedef enum { SPI_CPOL_0 = 0, SPI_CPOL_1 = 1 } spi_cpol_t;
typedef enum { SPI_CPHA_0 = 0, SPI_CPHA_1 = 1 } spi_cpha_t;
typedef enum { SPI_LSB_FIRST = 0, SPI_MSB_FIRST = 1 } spi_order_t;
uint spi_get_index(const spi_inst_t *spi);
uint spi_init(spi_inst_t *spi, uint baudrate);
void spi_deinit(spi_inst_t *spi);
void spi_set_format(spi_inst_t *spi, uint bits, spi_cpol_t cpol, spi_cpha_t cpha, spi_order_t order);
int spi_write_blocking(spi_inst_t *spi, const uint8_t *src, size_t len);
bool spi_is_readable(const spi_inst_t *spi);
spi_hw_t *spi_get_hw(spi_inst_t *spi);
uint spi_get_dreq(spi_inst_t *spi, bool is_tx);

// DMA
typedef struct {
    uint32_t ctrl;
} dma_channel_config;
enum dma_channel_transfer_size { DMA_SIZE_8 = 0, DMA_SIZE_16 = 1, DMA_SIZE_32 = 2 };
int dma_claim_unused_channel(bool required);
void dma_channel_unclaim(uint channel);
dma_channel_config dma_channel_get_default_config(uint channel);
void channel_config_set_transfer_data_size(dma_channel_config *c, enum dma_channel_transfer_size size);
void channel_config_set_read_increment(dma_channel_config *c, bool incr);
void channel_config_set_write_increment(dma_channel_config *c, bool incr);
void channel_config_set_dreq(dma_channel_config *c, uint dreq);
void dma_channel_configure(uint channel, const dma_channel_config *config, volatile void *write_addr,
                           const volatile void *read_addr, uint32_t transfer_count, bool trigger);
bool dma_channel_is_busy(uint channel);
void dma_channel_abort(uint channel);

// Timer
uint32_t time_us_32(void);
void busy_wait_us_32(uint32_t us);
void tight_loop_contents(void);

#endif
