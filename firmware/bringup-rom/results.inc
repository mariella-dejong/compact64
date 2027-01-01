; SPDX-License-Identifier: Apache-2.0
; SPDX-FileCopyrightText: 2026 Compact 64 contributors
;
; The result block of the bring-up ROM (#259), at $0200, for the supervisor
; or a debug probe (U1401's copy of RAM). build.py turns these lines into
; #defines (BRINGUP_*) for C. Statuses: ST_NONE not run or not a test,
; ST_PASS, ST_FAIL, ST_SKIP (a part it needs failed).
;
; The ROM repeats its tests until reset (#398). The results are those of the
; first pass; RB_PASSES and what follows it count over all passes. While a
; pass tests the RAM at $0200 (0.13 s) the block holds other bytes: read it
; again if RB_MAGIC is not there. It comes back last.

RB              = $0200
RB_MAGIC        = RB + $00      ; "BRUP"
RB_VERSION      = RB + $04      ; RB_VERSION_2
RB_STATE        = RB + $05      ; STATE_*
RB_STATUS       = RB + $08      ; one byte per test, T_*
RB_RAM_ADDR     = RB + $20      ; 2 bytes: first bad RAM address
RB_RAM_BITS     = RB + $22      ; its bad bits
RB_RAM_ERRS     = RB + $23      ; bad bytes, up to 255
RB_RAM_BLOCKS   = RB + $24      ; 2 bytes: bit n for a bad byte in 4 KB block n
RB_RAM_HIGH_SKIPPED = RB + $26  ; 1: not all of RAM tested (bad address line, or bad $C000 page)
RB_COL_ADDR     = RB + $28      ; 2 bytes: first bad colour RAM address
RB_COL_BITS     = RB + $2A
RB_COL_ERRS     = RB + $2B
RB_KSUM         = RB + $2C      ; 2 bytes: sum of this ROM
RB_KSUM_EXP     = RB + $2E      ; 2 bytes: the sum build.py put in
RB_CSUM         = RB + $30      ; 2 bytes: sum of the character ROM
RB_CSUM_EXP     = RB + $32
RB_BSUM         = RB + $34      ; 2 bytes: sum of the BASIC ROM, reported only
RB_LINES        = RB + $36      ; 2 bytes: raster lines per frame
RB_VIC_REG      = RB + $38      ; first VIC-II register that failed
RB_VIC_BITS     = RB + $39
RB_BANKS        = RB + $3A      ; 4 bytes: bank b saw sprite position p (bit p)
RB_CIA1         = RB + $3E      ; flags: 1 TA counts, 2 TA ICR, 4 TB counts, 8 TB ICR, $10 DDRs
RB_CIA2         = RB + $3F
RB_IRQS         = RB + $40      ; IRQs from CIA 1 in 5 frames
RB_NMIS         = RB + $41      ; NMIs from CIA 2 in 5 frames
RB_TOD1         = RB + $42      ; TOD tenths after 15 frames
RB_TOD2         = RB + $43
RB_OSC3         = RB + $44      ; right values of OSC3, of 32: $20 with a SID
RB_ENV3         = RB + $45      ; ENV3 after the gate: $FF with a SID
RB_PA           = RB + $46      ; CIA 1 port A and B, all inputs
RB_PB           = RB + $47
RB_PORT01       = RB + $48      ; the 6510 port $01 (bit 4: cassette sense)
RB_ENV3_OFF     = RB + $49      ; ENV3 before the gate: 0 with a SID
RB_ZP_ADDR      = RB + $4A      ; 2 bytes: zero page test, the bad address
RB_ZP_BITS      = RB + $4C
RB_ZP_RETRY     = RB + $4D      ; 1: the zero page test failed once, then passed
RB_RAM_ALINES   = RB + $4E      ; 2 bytes: bit n for a bad address line An (no full RAM test then)
; From version 2 on:
RB_VLINES       = RB + $50      ; 2 bytes: bit n for a wrong fetch of the VIC-II with An changed
RB_RUN_SIZE     = $52           ; up to here: the results of the first pass
RB_HOLD         = RB + $52      ; not 0: no more passes, the picture stands still; for a probe to write
RB_PASSES       = RB + $54      ; 2 bytes: complete passes, 1 when the state is STATE_DONE
RB_ERR_PASSES   = RB + $56      ; 2 bytes: passes with a new error: a test failed that passed in the first
RB_ERR_FIRST    = RB + $58      ; 2 bytes: the first of these passes, 0: none
RB_ERR_LAST     = RB + $5A      ; 2 bytes: the last
RB_ERR_COUNT    = RB + $5C      ; a byte per test, T_*: passes in which it failed, up to 255
RB_ERR_PASS     = RB + $74      ; 2 bytes per test: the first pass in which it failed
RB_ERR_BLOCK    = RB + $A4      ; RB_RUN_SIZE bytes: all results of pass RB_ERR_FIRST
RB_SIZE         = $F6

; A scope loop requested before reset: RB_MODE = n (1 to 14), RB_MODE + 1 =
; n EOR $FF. Cleared when taken.
RB_MODE         = $02FE

RB_VERSION_2    = 2

STATE_NONE      = 0
STATE_RUNNING   = 1
STATE_DONE      = 2
STATE_HALTED    = 3             ; zero page or stack failed

ST_NONE         = 0
ST_PASS         = 1
ST_FAIL         = 2
ST_SKIP         = 3

T_ZP            = 0
T_RAM           = 1
T_COLOR         = 2
T_KERNAL        = 3
T_CHAR          = 4
T_BASIC         = 5             ; reported only: always ST_NONE
T_VIC           = 6
T_RASTER        = 7
T_BANK          = 8
T_CIA1          = 9
T_CIA2          = 10
T_IRQ           = 11
T_NMI           = 12
T_TOD1          = 13
T_TOD2          = 14
T_SID           = 15
T_PORTS         = 16
T_CASS          = 17            ; reported only
T_VADDR         = 18            ; from version 2 on
T_COUNT         = 19
