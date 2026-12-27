; SPDX-License-Identifier: Apache-2.0
; SPDX-FileCopyrightText: 2026 Compact 64 contributors
;
; The program on the simulated disk, tape and card (#306): checks that it has
; arrived whole, writes to the screen and stops. It is four sectors long, so
; that sector chains, page crossings and bad lines all come in.

.setcpu "6502"

RESULT = $0344                  ; $5A: every byte is right

.segment "LOADADDR"
        .word start

.segment "CODE"
start:  ldx #$00
@text:  lda text,x
        beq @sum
        sta $0400,x
        inx
        bne @text
@sum:   lda #<table
        sta $FB
        lda #>table
        sta $FC
        ldx #TABLE_PAGES
        ldy #$00
        sty $FD
@byte:  tya                     ; the table has offset EOR page * 37 ...
        eor $FD
        cmp ($FB),y
        bne @bad
        iny
        bne @byte
        inc $FC
        lda $FD
        clc
        adc #37
        sta $FD
        dex
        bne @byte
        lda #$5A
        .byte $2C
@bad:   lda #$BD
        sta RESULT
        lda #$05
        sta $D020
@stop:  jmp @stop

text:   .byte "LOADED AND RUNNING", 0  ; the bring-up character set has ASCII codes

TABLE_PAGES = 3
table:
        .repeat TABLE_PAGES, p
        .repeat 256, i
        .byte <(i ^ (p * 37))
        .endrepeat
        .endrepeat
