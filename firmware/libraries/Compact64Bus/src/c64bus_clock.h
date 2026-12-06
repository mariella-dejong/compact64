// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Core voltage for overclocked builds. The RP2350 is rated for 150 MHz at
// its default 1.10 V, and arduino-pico only raises the voltage for the
// RP2040. On the bench, U1401 at 300 MHz and 1.10 V failed 5 to 17 % of its
// starts (USB not coming up, or core 1 stopping in its init); at 1.15 V and
// 1.20 V none of 250 starts failed, at 150 MHz none either.
//
// C64BUS_CORE_VOLTAGE() defines a constructor that sets C64BUS_VREG (default
// 1.20 V) when F_CPU is above 150 MHz, also lowering it: the setting survives
// a reset, so a margin-test build would otherwise leave it high. Constructors
// run after the SDK has started the clocks at 150 MHz and before main()
// switches to F_CPU. Use it once per sketch.
//
// C64BUS_VREG is a bench setting for margin tests: it may never exceed
// 1.30 V, the RP2350's limit without vreg_disable_voltage_limit() (which
// this code never calls). The constructor also keeps the flash clock at
// 100 MHz or less: the boot ROM leaves QMI M0 at clk_sys / 3, which is
// 100 MHz at 300 MHz but more above it.

#ifndef C64BUS_CLOCK_H
#define C64BUS_CLOCK_H

#include "hardware/structs/qmi.h"
#include "hardware/sync.h"
#include "hardware/vreg.h"
#include "pico/platform.h"

#ifndef C64BUS_VREG
#define C64BUS_VREG VREG_VOLTAGE_1_20
#endif

#define C64BUS_FLASH_MAX_HZ 100000000u

#define C64BUS_CORE_VOLTAGE()                                                    \
    static_assert(C64BUS_VREG <= VREG_VOLTAGE_1_30, "core voltage above 1.30 V"); \
    static void __not_in_flash_func(c64bus_flash_clkdiv)(uint32_t div) {         \
        /* Runs from RAM: no XIP fetch while the divider changes. */             \
        uint32_t t = qmi_hw->m[0].timing;                                        \
        t = (t & ~QMI_M0_TIMING_CLKDIV_BITS) | (div << QMI_M0_TIMING_CLKDIV_LSB); \
        qmi_hw->m[0].timing = t;                                                 \
        __dsb();                                                                 \
        __isb();                                                                 \
    }                                                                            \
    __attribute__((constructor)) static void c64bus_core_voltage(void) {         \
        if (F_CPU > 150000000 && vreg_get_voltage() != C64BUS_VREG) {            \
            vreg_set_voltage(C64BUS_VREG);                                       \
            busy_wait_at_least_cycles(150000); /* 1 ms to settle at 150 MHz */  \
        }                                                                        \
        const uint32_t div = (F_CPU + C64BUS_FLASH_MAX_HZ - 1) / C64BUS_FLASH_MAX_HZ; \
        if ((qmi_hw->m[0].timing & QMI_M0_TIMING_CLKDIV_BITS) < div) {           \
            c64bus_flash_clkdiv(div);                                            \
        }                                                                        \
    }

#endif
