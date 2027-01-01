; SPDX-License-Identifier: Apache-2.0
; SPDX-FileCopyrightText: 2026 Compact 64 contributors
;
; A ROM of our own for the emulated 1541 (#408), in place of Commodore's DOS,
; which is not part of this repository. It moves raw GCR between the disk and
; the host with a fast, cycle-counted transfer, as the fast loaders of games do:
; the host encodes and decodes. Written from the schematic of the drive.
;
; A command from the host: CLK low and high, then what, track, and the first five GCR bytes of the
; header to look for. Bit 7 first, each with the bit on DATA (low: 1) while CLK
; goes low. CLK is low and high for at least 50 cycles each.
;   1  sends a status byte (0: good, 1: no header, 2: no data block) and the 325
;      bytes of the data block as they are on the disk
;   2  takes 325 bytes in the same way as the command, writes them as the data
;      block and sends the status
;   3  sends how often the light barrier of the write protect sensor has changed
;      since the reset: 4 times for a new disk by drive.cpp. Track and header do not
;      matter
;   4  moves the head to the stop at track 1 and sends 0. After a reset the ROM takes it
;      to be at track 18, where it is after power-on
;   5  sends 0, and leaves ATNA at 0 until CLK has been high, low and high again. Then ATNA is 1,
;      also until CLK has been low and high. Meanwhile the host looks at what the gate makes of
;      ATN. Then it sends how often ATN has gone low or high, whichever its 6522 notes
; To send a byte the drive pulls DATA low and waits until the host lets go of CLK.
; 6 to 12 cycles later the four pairs of bits begin, 14 cycles each, CLK with the
; higher bit (low: 1). The host pulls CLK low again after the last one.

.setcpu "6502"

BUS     = $1800                 ; 0 DATA in, 1 DATA out, 2 CLK in, 3 CLK out,
DDRBUS  = $1802                 ; 4 ATNA, 7 ATN in. In: 1 low. Out: 1 pulls low.
DSK     = $1C00                 ; 0-1 phase, 2 motor, 3 LED, 4 write protect,
HEAD    = $1C01                 ; 5-6 density, 7 no sync mark
DDRDSK  = $1C02
DDRHEAD = $1C03
IFRBUS  = $180D
IERBUS  = $180E
T1L     = $1C04
T1H     = $1C05
ACR     = $1C0B
PCR     = $1C0C
IER     = $1C0E
READING = $EE                   ; byte ready to the V flag, head reads
WRITING = $CE
SIZE    = 325

.zeropage
command: .res 1
track:  .res 1
header: .res 5
half:   .res 1                  ; half track under the head
byte:   .res 1
tries:  .res 1
ticks:  .res 1                  ; of the interrupt, 1 ms each
t:      .res 1
p0:     .res 1
p1:     .res 1
p3:     .res 1
keep:   .res 1
light:  .res 1                  ; the light barrier, as last seen
moves:  .res 1                  ; ... and how often it has changed
atns:   .res 1                  ; edges of ATN

.bss
block:  .res SIZE

.code
reset:  sei
        cld
        ldx #$FF
        txs
        lda #$1A
        sta DDRBUS
        lda #0
        sta BUS
        sta ticks
        lda #$6F
        sta DDRDSK
        lda #$62                ; motor off, phase 2 (track 18), density 3
        sta DSK
        lda #0
        sta DDRHEAD
        lda #READING
        sta PCR
        lda #$40                ; timer 1 free-running: about 1 ms, but no whole
                                ; part of a turn of the disk
        sta ACR
        lda #<995
        sta T1L
        lda #>995
        sta T1H
        lda DSK
        and #$10
        sta light
        lda #0
        sta moves
        lda #$7F
        sta IER
        lda #$C0
        sta IER
        sta IERBUS              ; (bit 7 alone changes nothing)
        lda #$82                ; ATN may interrupt at any time, as in the DOS,
        sta IERBUS              ; which leaves the model little room to run ahead
        cli
        lda #36                 ; where the head is after power-on: track 18
        sta half

main:   lda #$04                ; CLK low and high again: a command begins
:       bit BUS
        beq :-
:       bit BUS
        bne :-
        ldx #0
:       jsr take
        sta command,x
        inx
        cpx #7
        bne :-
        lda command
        cmp #2
        bne :+
        jmp write
:       cmp #3
        beq hand
        cmp #4
        beq bump
        cmp #5
        bne :+
        jmp gate
:
        jsr seek
        jsr read
        jsr send
        ldx #0
:       stx keep
        lda block,x
        jsr send
        ldx keep
        inx
        bne :-
:       stx keep
        lda block+256,x
        jsr send
        ldx keep
        inx
        cpx #SIZE-256
        bne :-
        jmp main

; The head to the stop at track 1. That is a whole number of turns of the coils when
; it ends with phase 0.
bump:   lda DSK
        ora #$0C
        sta DSK
        lda #80
        sta tries
@step:  lda DSK
        sec
        sbc #1
        and #$03
        sta t
        lda DSK
        and #$FC
        ora t
        sta DSK
        lda #6
        jsr wait
        lda tries
        beq @last
        dec tries
        bne @step
@last:  lda DSK
        and #$03
        bne @step
        lda #2
        sta half
        lda #0
        jsr send
        jmp main

hand:   lda moves
        jsr send
        jmp main

gate:   lda #0
        sta atns
        bit BUS+1               ; forget earlier edges
        jsr send
        sei                     ; the edges are counted here, not by interrupts
        lda #$04
:       bit BUS                 ; the host still has CLK low from the byte
        bne :-
        jsr edges
        lda #$10
        sta BUS
        jsr edges
        lda #0
        sta BUS
        lda BUS+1               ; no interrupt is left
        cli
        lda atns
        jsr send
        jmp main

; Counts until CLK has been low and high.
edges:  lda IFRBUS
        and #$02
        beq :+
        lda BUS+1               ; clears the flag
        inc atns
:       lda BUS
        and #$04
        beq edges
:       lda BUS
        and #$04
        bne :-
        rts

write:  ldx #0
:       jsr take
        sta block,x
        inx
        bne :-
:       jsr take
        sta block+256,x
        inx
        cpx #SIZE-256
        bne :-
        jsr seek
        jsr save
        jsr send
        jmp main

; ---- The bus -----------------------------------------------------------------

take:   ldy #8
@bit:   lda #$04
:       bit BUS                 ; CLK goes low
        beq :-
        lda BUS
        lsr a                   ; DATA
        rol byte
        lda #$04
:       bit BUS
        bne :-
        dey
        bne @bit
        lda byte
        rts

; The bits of a pair: the higher one to CLK out (8), the other to DATA out (2).
.macro  pair    shift
        .repeat 256, i
        .byte ((i >> (shift + 1)) & 1) * 8 + ((i >> shift) & 1) * 2
        .endrepeat
.endmacro

send:   sei
        tax
        lda pair6,x
        sta p0
        lda pair4,x
        sta p1
        ldy pair2,x
        lda pair0,x
        sta p3
        ldx p0
        lda #$04
:       bit BUS                 ; the host holds CLK low until it is ready
        beq :-
        lda #$02                ; the drive is: DATA low
        sta BUS
        lda #$04
:       bit BUS
        bne :-                  ; 7 cycles a round
        stx BUS
        ldx p1                  ; 14 cycles to the next pair
        nop
        nop
        bit p1
        stx BUS
        ldx p3
        nop
        nop
        bit p1
        sty BUS
        ldy #0
        nop
        nop
        nop
        nop
        stx BUS
        nop
        nop
        nop
        nop
        nop
        sty BUS                 ; both lines free
        cli
        rts

; ---- The disk ------------------------------------------------------------------

; Motor on, head to the track, its density.
seek:   lda DSK
        and #$04
        bne @on
        lda DSK
        ora #$0C
        sta DSK
        lda #20
        jsr wait
@on:    lda track
        asl a
        cmp half
        beq @there
        lda #1
        bcs :+
        lda #$FF
:       pha
        clc
        adc half
        sta half
        pla
        clc
        adc DSK
        and #$03
        sta t
        lda DSK
        and #$FC
        ora t
        sta DSK
        lda #6
        jsr wait
        jmp @on
@there: ldx #$60
        lda track
        cmp #18
        bcc @set
        ldx #$40
        cmp #25
        bcc @set
        ldx #$20
        cmp #31
        bcc @set
        ldx #$00
@set:   stx t
        lda DSK
        and #$9F
        ora t
        sta DSK
        rts

wait:   clc
        adc ticks
:       cmp ticks
        bne :-
        rts

; To the first byte after the next sync mark, with interrupts off. Carry set:
; none within 30 ms.
mark:   lda ticks
        clc
        adc #30
        sta t
:       lda ticks
        cmp t
        beq @none
        cli                     ; interrupts only here: one between the look at the
        nop                     ; sync mark and the first byte could take longer than
        sei                     ; the rest of the mark
        bit DSK
        bmi :-
        lda HEAD
        clv
        clc
        rts
@none:  cli
        sec
        rts

; Waits for the header, and returns with interrupts off. Carry set: not found.
find:   lda #90
        sta tries
@next:  cli
        dec tries
        beq @none
        jsr mark
        bcs @none
        ldy #0
:       bvc :-
        clv
        lda HEAD
        cmp header,y
        bne @next
        iny
        cpy #5
        bne :-
        clc                     ; still without interrupts: save counts bytes from here
        rts
@none:  sec
        rts

read:   jsr find
        lda #1
        bcs @end
        jsr mark
        lda #2
        bcs @end
        ldx #0
:       bvc :-
        clv
        lda HEAD
        sta block,x
        inx
        bne :-
:       bvc :-
        clv
        lda HEAD
        sta block+256,x
        inx
        cpx #SIZE-256
        bne :-
        cli
        lda #0
@end:   rts

save:   jsr find
        lda #1
        bcs @end
        sei
        ldx #5+9                ; the rest of the header, and the gap
:       bvc :-
        clv
        dex
        bne :-
        lda #$FF
        sta DDRHEAD
        sta HEAD
        lda #WRITING
        sta PCR
        ldx #5                  ; the sync mark
:       bvc :-
        clv
        dex
        bne :-
:       lda block,x
:       bvc :-
        clv
        sta HEAD
        inx
        bne :--
:       lda block+256,x
:       bvc :-
        clv
        sta HEAD
        inx
        cpx #SIZE-256
        bne :--
:       bvc :-                  ; the last one is taken
        clv
:       bvc :-                  ; ... and on the disk
        clv
        lda #READING
        sta PCR
        lda #0
        sta DDRHEAD
        cli
@end:   rts

irq:    pha
        lda T1L
        inc ticks
        lda DSK
        and #$10
        cmp light
        beq :+
        sta light
        inc moves
:       pla
nmi:    rti

.segment "TABLES"
pair6:  pair 6
pair4:  pair 4
pair2:  pair 2
pair0:  pair 0

.segment "VECTORS"
        .word nmi, reset, irq
