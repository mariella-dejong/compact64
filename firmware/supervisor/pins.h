// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Pins of the supervisor U1301 (RP2354B) used by this firmware, from the pin
// table in hardware/main-board/README.md (Supervisor microcontroller, Pins).
// VBUS_DET (GPIO13) is left in its reset state, and so are the SWD lines,
// except while a controller's firmware is written (swd_hw.cpp, #343). The SD
// card has GPIO33 to GPIO39 (sd_hw.cpp). U301's SPI lines (GPIO44 to GPIO47,
// #86) belong to Compact64Ice40 (ICE40_CONFIG_U301). The cassette lines
// (GPIO24 to GPIO27) belong to the virtual Datasette (Compact64Tape,
// tape_hw.cpp), which checks its own pin numbers against these. The serial
// bus inputs (GPIO8 to GPIO10) are only set up by the virtual drive
// (drive.cpp, #99).

#ifndef SV_PINS_H
#define SV_PINS_H

#define SV_PIN_RESET_HOLD 0u   // gate of Q1301: high pulls ~RESET low
#define SV_PIN_RESET_LINE 1u   // ~RESET through R1315; no pulls (erratum E9)
#define SV_PIN_POWER_ON 2u     // high turns on every rail except +3V3
#define SV_PIN_PGOOD 3u        // PGOOD_PROBE; never driven
#define SV_PIN_CAN5V 4u        // CAN5V_PROBE; never driven
#define SV_PIN_9V 5u           // 9V_PROBE; never driven
#define SV_PIN_PHI0 6u         // PHI0_PROBE; never driven
#define SV_PIN_PHI2 7u         // PHI2_PROBE; never driven
#define SV_PIN_SER_ATN 8u      // serial bus ATN through R1335; input, for the drive (#99)
#define SV_PIN_SER_CLK 9u      // serial bus CLK through R1336; input
#define SV_PIN_SER_DATA 10u    // serial bus DATA through R1337; input
#define SV_PIN_SER_CLK_IN 11u  // U1602 gate E: high pulls the serial bus CLK low
#define SV_PIN_SER_DATA_IN 12u // U1602 gate F: high pulls the serial bus DATA low
#define SV_PIN_PLA_ENABLE 14u  // high enables U301's outputs
#define SV_PIN_RESET_REQ 15u   // case reset button, high while pressed; no pulls
#define SV_PIN_RUN_CIA1 16u    // RUN of U1501
#define SV_PIN_RUN_U1401 17u   // RUN of U1401
#define SV_PIN_SWCLK_U1401 18u // SWD of U1401 through R1405 and R1406
#define SV_PIN_SWDIO_U1401 19u
#define SV_PIN_PLA_RESET 20u   // CRESET_B of U301: low holds it in reset
#define SV_PIN_LED_RDY 21u     // white
#define SV_PIN_LED_ERR 22u     // amber
#define SV_PIN_LED_ACT 23u     // green
#define SV_PIN_CASS_RD 24u     // CASS_RD through R1338: open drain, low = a falling edge on the read line
#define SV_PIN_CASS_SENSE 25u  // CASS_SENSE through R1339: open drain, low = PLAY pressed
#define SV_PIN_CASS_MOTOR 26u  // CASS_MOTOR (6510 P5) through R1340; never driven, low = motor on
#define SV_PIN_CASS_WRT 27u    // CASS_WRT (6510 P3) through R1341; never driven (recording: not yet)
#define SV_PIN_SWCLK_CIA2 28u  // SWD of U1601 through R1605 and R1606
#define SV_PIN_SWDIO_CIA2 29u
#define SV_PIN_RUN_CIA2 30u    // RUN of U1601
#define SV_PIN_PLA_CDONE 31u   // CDONE of U301, R306 pull-up
#define SV_PIN_HEARTBEAT 32u   // D1301, bring-up boards only
#define SV_PIN_SWCLK_CIA1 42u  // SWD of U1501 through R1505 and R1506
#define SV_PIN_SWDIO_CIA1 43u

#endif
