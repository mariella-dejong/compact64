; SPDX-License-Identifier: Apache-2.0
; SPDX-FileCopyrightText: 2026 Compact 64 contributors
;
; Reads of the reset vector, for U1401 with BUS_BANK_SOURCE=1 (#288). It takes
; the place of the KERNAL.
;
;   - Shows the VIC-II bank 2, and reads $FFFC and $FFFD with other cycles in
;     between, from code in RAM and, if there is a cartridge, in ROML ($8000).
;     That is no reset: the bank has to stay.
;   - Leaves port A of CIA 2 at 3 (bank 0), writes $A5 to DONE and stops.
;   - After the next reset, which has to clear that 3, it writes only DDRA.
;     Port A is then 0: bank 3. It writes $5A to DONE and stops.
;
; The simulation's scoreboard checks the bank of every fetch.

.setcpu "6502"

DONE  = $0FFF
IN_RAM = $0C00

.segment "CODE"

reset:  sei
        cld
        ldx #$FF
        txs
        lda #$37
        sta $01
        lda #$2F
        sta $00
        lda #$1B
        sta $D011
        lda #$14
        sta $D018
        lda DONE
        cmp #$A5
        beq again

        ; Another byte on the screen of each bank, so that a wrong bank shows.
        ldx #$00
@fill:  lda #$11
        sta $0400,x
        sta $0500,x
        sta $0600,x
        sta $0700,x
        lda #$22
        sta $8400,x
        sta $8500,x
        sta $8600,x
        sta $8700,x
        lda #$33
        sta $C400,x
        sta $C500,x
        sta $C600,x
        sta $C700,x
        inx
        bne @fill

        lda #$05                ; bank 2
        sta $DD00
        lda #$3F
        sta $DD02
        jsr frame

        ldx #sums_end - sums - 1
@copy:  lda sums,x
        sta IN_RAM,x
        dex
        bpl @copy
        jsr IN_RAM
        jsr frame
        jsr $8000               ; the same bytes, in the cartridge
        jsr frame

        lda #$07
        sta $DD00
        lda #$A5
        sta DONE
@stop:  jmp @stop

again:  lda #$3F
        sta $DD02
        jsr frame
        lda #$5A
        sta DONE
@stop:  jmp @stop

; As a program that adds up the KERNAL does it.
sums:   clc
        lda $FFFC
        adc $FFFD
        sta $0C80
        rts
sums_end:

frame:  bit $D011
        bpl frame
@low:   bit $D011
        bmi @low
        rts

nmi:    rti

.segment "VECTORS"
        .word nmi, reset, nmi
