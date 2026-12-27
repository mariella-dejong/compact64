; SPDX-License-Identifier: Apache-2.0
; SPDX-FileCopyrightText: 2026 Compact 64 contributors
;
; The program on the simulated disk, tape and card (#306): checks that it has
; arrived whole, writes to the screen and stops. It is four sectors long, so
; that sector chains, page crossings and bad lines all come in.

.setcpu "6502"

RESULT = $0344                  ; $5A: every byte is right

.segment "LOADADDR"
.ifdef BASIC
        .word stub

.segment "STUB"                 ; 10 SYS2061
stub:   .word @next, 10
        .byte $9E, "2061", 0
@next:  .word 0
        .assert * = 2061, error
.else
        .word start
.endif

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
        cpy #<TABLE_LEN
        bne @byte
        ldy #$00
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

.ifdef SHORT                     ; for the tape, which takes minutes to simulate
TABLE_PAGES = 1
TABLE_LEN = 64
.else
TABLE_PAGES = 3
TABLE_LEN = 256
.endif
table:
        .repeat TABLE_PAGES, p
        .repeat TABLE_LEN, i
        .byte <(i ^ (p * 37))
        .endrepeat
        .endrepeat
