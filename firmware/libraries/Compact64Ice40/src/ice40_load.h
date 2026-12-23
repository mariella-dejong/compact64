// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Loads the configuration of a Lattice iCE40 FPGA over slave SPI, from an
// RP2350 (#86). The supervisor (U1301) uses it to load U301, the
// iCE40HX1K-VQ100 that replaces the PLA (#219), at every power-up; the bench
// sketch bench/ice40-loader uses it with the iCE40 test board (#225).
//
// The sequence is that of Lattice FPGA-TN-02001 (iCE40 Programming and
// Configuration, revision 3.5), section 13.2 and appendix A, with the
// timing of the data sheet FPGA-DS-02029 (iCE40 LP/HX Family, revision 4.3),
// table 4.29:
//
//   1. SPI_SS low, SPI_SCK high, CRESET_B low for at least 200 ns
//      (tCRESET_B).
//   2. CRESET_B high while SPI_SS is low: the iCE40 enters slave SPI mode.
//   3. Wait while it clears its configuration memory: tCR_SCK is 800 us for
//      the HX1K in the data sheet, the technical note asks 1200 us for all
//      devices; ICE40_CLEAR_US is 1200 us. CDONE must be low now.
//   4. SPI_SS high, 8 dummy clocks, SPI_SS low.
//   5. The whole image without a pause, most significant bit first, with
//      SPI_SS held low. The iCE40 samples SPI_SI on the rising edge of
//      SPI_SCK and the data changes on the falling edge: SPI mode 3 (CPOL 1,
//      CPHA 1), at 1 to 25 MHz (fMAX, write), clock high and low each at
//      least 20 ns (tCCLKH, tCCLKL).
//   6. At least 100 more clocks with SPI_SS still low, then SPI_SS high;
//      CDONE must then be high. The loader goes on clocking for up to
//      ICE40_CDONE_US if it is not, so that a slow pull-up on CDONE is not
//      taken for a failure.
//   7. At least 49 more clocks after CDONE is high (tDONE_IO): then the
//      configuration pins become user I/O too.
//
// The note is not consistent about SPI_SS in step 6: figure 13.2 shows it
// high during the 100 clocks, but table A.1 ("hold previous SPI_SS state,
// no toggle") and the sample code of appendix A keep it low until the 100
// clocks are sent and raise it before CDONE is read. The loader follows
// appendix A.
//
// The image goes out by DMA from SPI hardware, so that the clock does not
// stop while the processor handles an interrupt (step 5 asks for an
// uninterrupted image). SPI_SS is driven as a GPIO, not as the SPI block's
// CSn, because it has to be low during the reset and high for the dummy
// clocks.
//
// After a successful load the loader keeps driving CRESET_B high, SPI_SS
// high and SPI_SCK high. On U301's board R307 pulls CRESET_B down: if the
// supervisor stops driving it, U301 loses its configuration. After a failed
// load CRESET_B is driven low, which leaves the iCE40 unconfigured, with its
// user pins as inputs with weak pull-ups.
//
// Runs on core 0 or core 1 and blocks for the whole load, about 15 ms at
// 18.75 MHz for the HX1K's 32,220 bytes.

#ifndef ICE40_LOAD_H
#define ICE40_LOAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hardware/spi.h"

#ifdef __cplusplus
extern "C" {
#endif

// Timing (see above).
#define ICE40_RESET_US 2          // CRESET_B low; at least 200 ns
#define ICE40_CLEAR_US 1200       // CRESET_B high to the first clock
#define ICE40_CDONE_CLOCKS 104    // after the image, before CDONE is read: at least 100, whole bytes
#define ICE40_CDONE_US 1000       // then keep clocking for up to this long until CDONE is high
#define ICE40_IO_CLOCKS 56        // after CDONE is high: at least 49, whole bytes
#define ICE40_SPI_HZ_MIN 1000000u
#define ICE40_SPI_HZ_MAX 25000000u
// The default asks for 20 MHz, which a 150 or 300 MHz peripheral clock
// gives as 18.75 MHz: 26.7 ns high and low, some margin on the 20 ns
// minimum. 25 MHz is allowed (exactly 25 MHz from 150 or 300 MHz).
#define ICE40_SPI_HZ_DEFAULT 20000000u

// No GPIO, for sdo: the loader does not need SPI_SO.
#define ICE40_NO_GPIO 0xff

typedef struct {
    spi_inst_t *spi;   // the SPI block of sck and sdi
    uint8_t sck;       // to SPI_SCK
    uint8_t sdi;       // SPI TX, to SPI_SI (the iCE40's data input)
    uint8_t sdo;       // from SPI_SO, or ICE40_NO_GPIO; only read as a diagnostic
    uint8_t ss;        // to SPI_SS, driven as a GPIO
    uint8_t creset;    // to CRESET_B
    uint8_t cdone;     // from CDONE, which needs a pull-up (R306 on the board)
    uint32_t spi_hz;   // clock asked for, ICE40_SPI_HZ_MIN to ICE40_SPI_HZ_MAX
} ice40_config_t;

// U301 on the supervisor's pins (main board README, Supervisor, Pins):
// SPI1 on GPIO44 to GPIO47, PLA_RESET on GPIO20, PLA_CDONE on GPIO31.
// PLA_ENABLE (GPIO14) is not the loader's business; keep it low while
// loading.
#define ICE40_U301_GPIO_SDO 44     // PLA_SDO, SPI1 RX
#define ICE40_U301_GPIO_SS 45      // PLA_SS
#define ICE40_U301_GPIO_SCK 46     // PLA_SCK, SPI1 SCK
#define ICE40_U301_GPIO_SDI 47     // PLA_SDI, SPI1 TX
#define ICE40_U301_GPIO_CRESET 20  // PLA_RESET
#define ICE40_U301_GPIO_CDONE 31   // PLA_CDONE
#define ICE40_U301_GPIO_ENABLE 14  // PLA_ENABLE, high = U301's outputs on
#define ICE40_CONFIG_U301                                                     \
    {spi1, ICE40_U301_GPIO_SCK, ICE40_U301_GPIO_SDI, ICE40_U301_GPIO_SDO,     \
     ICE40_U301_GPIO_SS, ICE40_U301_GPIO_CRESET, ICE40_U301_GPIO_CDONE,       \
     ICE40_SPI_HZ_DEFAULT}

typedef enum {
    ICE40_OK = 0,
    ICE40_ERR_ARGS,        // a pin does not belong to the SPI block, or the clock is out of range
    ICE40_ERR_IMAGE,       // no synchronisation word 7E AA 99 7E near the start of the image
    ICE40_ERR_CDONE_HIGH,  // CDONE was high while the iCE40 was clearing its memory: wiring or pull-up
    ICE40_ERR_TIMEOUT,     // the image did not leave the SPI block in time
    ICE40_ERR_NO_CDONE,    // CDONE stayed low after the image: the iCE40 rejected it, or a connection is bad
} ice40_status_t;

typedef struct {
    ice40_status_t status;
    uint32_t spi_hz;        // clock actually used
    bool dma;               // image sent by DMA (false: no free DMA channel, sent by the processor)
    bool sdo_valid;         // sdo was read: the next two fields mean something
    bool sdo_in_reset;      // SPI_SO during the reset (expected: low, with the pull-down on sdo;
                            // RP2350 erratum E9 can keep it high after the pin was driven high)
    bool sdo_after_clear;   // SPI_SO at the end of the clearing time (expected: high, housekeeping done)
    uint32_t clear_us;      // CRESET_B rising to the first clock
    uint32_t image_us;      // the image, from the first byte to the end of the last
    uint32_t cdone_clocks;  // clocks after the image until CDONE read high
    uint32_t total_us;      // the whole load
} ice40_result_t;

// Loads image (an icepack .bin) into the iCE40. Returns the status, which is
// also in *result if result is not NULL. On success the iCE40 runs the
// design; on failure CRESET_B is driven low.
ice40_status_t ice40_load(const ice40_config_t *cfg, const uint8_t *image, size_t len,
                          ice40_result_t *result);

// As ice40_load(), up to attempts times (at least once), each time from the
// reset. *result is that of the last attempt; *failed (if not NULL) counts
// the attempts that failed, also when a later one succeeded.
ice40_status_t ice40_load_retry(const ice40_config_t *cfg, const uint8_t *image, size_t len,
                                unsigned attempts, ice40_result_t *result, unsigned *failed);

// Drives CRESET_B low: the iCE40 drops its configuration, and its user pins
// become inputs with weak pull-ups. Also sets SPI_SS low.
void ice40_hold_reset(const ice40_config_t *cfg);

// CDONE: high once a configuration is loaded and running.
bool ice40_cdone(const ice40_config_t *cfg);

// A short name for a status, for reports: "ok", "args", "image",
// "cdone-high", "timeout", "no-cdone".
const char *ice40_status_name(ice40_status_t status);

#ifdef __cplusplus
}
#endif

#endif
