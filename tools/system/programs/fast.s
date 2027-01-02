; SPDX-License-Identifier: Apache-2.0
; SPDX-FileCopyrightText: 2026 Compact 64 contributors
;
; A fast loader of our own, for the emulated 1541 (#408) in the system
; simulation. It takes the place of the KERNAL. The drive's side is
; tools/drive1541/test/rom.s, which has the protocol: four pairs of bits on CLK and
; DATA, each after a fixed number of cycles, with nothing to wait for in between. So
; both sides have to keep the time, as with the fast loaders of games. This side
; also does the GCR.
;
;   1. With the joystick's fire button (port 2): loads the first file of the disk with the ID C6
;      to its address. STEP is 1.
;   2. Writes a pattern to track 1, sector 0, and reads it back. STEP is 2.
;   3. Wipes the file, and waits for "up" on the joystick, by which time there
;      is another disk in the drive. MOVES: how often the drive has
;      seen the light barrier change.
;   4. Loads the first file of the disk with the ID D2, sets OUTCOME to $A5, and starts it.
;
; TRIES counts the sectors that had to be read again. OUTCOME $F1: the pattern did not
; come back; $F2: it could not be written; $F3: CLK and DATA were not what the drive's gate
; should make of ATN; $F4: the drive has not seen every edge of ATN. SENDING is not 0 while the
; drive only listens, or while the lines are its gate's.

.setcpu "6502"

PRA     = $DD00                 ; CIA 2: 3 ATN, 4 CLK, 5 DATA out (1 pulls the
DDRA    = $DD02                 ; line low); 6 CLK, 7 DATA in (1 high)
FREE    = $07
CLKLOW  = $17
JOY     = $DC00

SRC     = $02
DST     = $04
COUNT   = $06
GROUP   = $07                   ; five bytes of GCR
PLAIN   = $0C                   ; ... and the four that they stand for
BYTE    = $10
T       = $11
PAIR    = $12                   ; four of them
TRACK   = $16
SECTOR  = $17
ID      = $18                   ; the two bytes of the disk's ID, EOR
TO      = $19
FIRST   = $1B
LAST    = $1C
START   = $1D
X0      = $1F

RAW     = $0800                 ; 325 bytes, as on the disk
BLOCK   = $0A00                 ; 260 bytes: $07, the sector, its sum, two 0
DATA    = BLOCK + 1

OUTCOME = $0340
STEP    = $0341
MOVES   = $0342
TRIES   = $0343
SENDING = $0345

.segment "CODE"

reset:  sei
        cld
        ldx #$FF
        txs
        lda #$37
        sta $01
        lda #$2F
        sta $00
        lda #$7F
        sta $DC0D
        sta $DD0D
        lda #FREE
        sta PRA
        lda #$3F
        sta DDRA
        lda #$FF                ; port 2 is read, nothing else
        sta JOY
        sta $DC02
        lda #$00
        sta $DC02
        sta $DC03
        sta $D015
        sta $0344               ; RESULT of loaded.s
        sta OUTCOME
        sta STEP
        sta MOVES
        sta TRIES
        sta SENDING
        lda #$0B                ; the picture off: no bad lines
        sta $D011
        lda #$08
        sta $D016
        lda #$14
        sta $D018
        ldx #$00
        lda #$20
@clear: sta $0400,x
        sta $0500,x
        sta $0600,x
        sta $0700,x
        inx
        bne @clear
        lda #$01
@col:   sta $D800,x
        sta $D900,x
        sta $DA00,x
        sta $DB00,x
        inx
        bne @col
        ldx #40                 ; to the next picture
@wait:  jsr ms
        dex
        bne @wait

@fire:  lda JOY
        and #$10
        bne @fire
        lda #'C' ^ '6'
        sta ID
        lda #$04                ; a reset leaves the head where it is: to the stop
        jsr command
        jsr take
        jsr gate
        bne fail
        jsr load
        inc STEP

        jsr pattern
        jsr save
        beq @saved
        lda #$F2
        jmp fail
@saved: ldx #$00
        txa
@wipe:  sta RAW,x
        sta RAW+256,x
        sta BLOCK,x
        inx
        bne @wipe
        jsr read
        ldx #$00
        lda #$01
@same:  cmp DATA,x
        bne @differ
        sta T                   ; the next one: 5 * it + 1
        asl a
        asl a
        sec
        adc T
        inx
        bne @same
        beq good
@differ:
        lda #$F1
fail:   sta OUTCOME
@stop:  jmp @stop
good:   inc STEP

        lda START
        sta DST
        lda START+1
        sta DST+1
        ldx #$04
        ldy #$00
        tya
@zero:  sta (DST),y
        iny
        bne @zero
        inc DST+1
        dex
        bne @zero
        inc STEP
@up:    lda JOY
        and #$01
        bne @up
        lda #$03
        jsr command
        jsr take
        sta MOVES
        lda #'D' ^ '2'
        sta ID
        jsr load
        lda #$1B
        sta $D011
        lda #FREE               ; the last byte has left CLK low
        sta PRA
        lda #$A5
        sta OUTCOME
        jmp (START)

; ---- Files -------------------------------------------------------------------

; The first file in the directory, to its address.
load:   lda #18
        sta TRACK
        lda #1
        sta SECTOR
        jsr read
        lda DATA+3
        sta TRACK
        lda DATA+4
        sta SECTOR
        jsr read
        lda DATA+2
        sta TO
        sta START
        lda DATA+3
        sta TO+1
        sta START+1
        ldx #$04
@sector:
        lda #$FF                ; the last byte of this one
        ldy DATA
        bne @more
        lda DATA+1
@more:  sta LAST
        ldy #$00
@copy:  lda DATA,x
        sta (TO),y
        inc TO
        bne :+
        inc TO+1
:       cpx LAST
        beq @next
        inx
        bne @copy
@next:  lda DATA
        beq @end
        sta TRACK
        lda DATA+1
        sta SECTOR
        jsr read
        ldx #$02
        bne @sector
@end:   rts

; TRACK, SECTOR to BLOCK, until it is right.
read:   lda #$01
        jsr command
        jsr take
        pha
        ldx #$00
:       stx X0
        jsr take
        ldx X0
        sta RAW,x
        inx
        bne :-
:       stx X0
        jsr take
        ldx X0
        sta RAW+256,x
        inx
        cpx #325-256
        bne :-
        jsr decode
        pla
        bne @again
        lda BLOCK
        cmp #$07
        bne @again
        ldx #$00
        txa
:       eor DATA,x
        inx
        bne :-
        eor DATA+256
        bne @again
        rts
@again: inc TRIES
        jmp read

pattern:
        lda #1
        sta TRACK
        lda #0
        sta SECTOR
        sta COUNT               ; the sum
        ldx #$00
        lda #$07
        sta BLOCK
        lda #$01
@fill:  sta DATA,x
        sta T
        eor COUNT
        sta COUNT
        lda T
        asl a
        asl a
        sec
        adc T
        inx
        bne @fill
        lda COUNT
        sta DATA+256
        stx DATA+257
        stx DATA+258
        rts

; The gate in the drive pulls DATA low while ATN is low and ATNA 0, or ATN high and ATNA
; 1, whatever its processor is doing. Z: it does, and the drive has counted the edges.
gate:   lda #$05
        jsr command
        jsr take
        lda #FREE
        sta PRA
        jsr pause
        inc SENDING
        lda #$C0                ; CLK and DATA with ATN high
        ldx #$40                ; ... and low
        jsr pulses
        bne @wrong
        lda #$40
        ldx #$C0
        jsr pulses
        bne @wrong
        dec SENDING
        jsr take
        cmp #2 * PULSES
        beq @end
        lda #$F4
        rts
@wrong: lda #$F3
@end:   rts

PULSES  = 20
pulses: sta PAIR
        stx PAIR+1
        ldx #PULSES
@pulse: lda #FREE | $08
        sta PRA
        nop
        nop
        lda PRA
        and #$C0
        cmp PAIR+1
        bne @end
        jsr pause
        lda #FREE
        sta PRA
        nop
        nop
        lda PRA
        and #$C0
        cmp PAIR
        bne @end
        jsr pause
        dex
        bne @pulse
        lda #CLKLOW             ; the drive goes on
        sta PRA
        jsr pause
        jsr pause
        lda #FREE
        sta PRA
        ldx #$05                ; it may be late
:       jsr pause
        dex
        bne :-
@end:   rts

; BLOCK to TRACK, SECTOR. Z: done.
save:   jsr encode
        lda #$02
        jsr command
        inc SENDING
        ldx #$00
:       stx X0
        lda RAW,x
        jsr send
        ldx X0
        inx
        bne :-
:       stx X0
        lda RAW+256,x
        jsr send
        ldx X0
        inx
        cpx #325-256
        bne :-
        dec SENDING
        jsr take
        cmp #$00
        rts

; ---- The bus -----------------------------------------------------------------

; A: the command.
command:
        pha
        inc SENDING
        lda #CLKLOW
        sta PRA
        jsr pause
        jsr pause
        lda #FREE
        sta PRA
        jsr pause
        jsr pause
        pla
        jsr send
        lda TRACK
        jsr send
        lda #$08                ; the header that the drive looks for
        sta PLAIN
        lda TRACK
        sta PLAIN+3
        eor SECTOR
        eor ID
        sta PLAIN+1
        lda SECTOR
        sta PLAIN+2
        jsr to_gcr
        ldx #$00
:       stx X0
        lda GROUP,x
        jsr send
        ldx X0
        inx
        cpx #$05
        bne :-
        dec SENDING
        rts

send:   sta BYTE
        ldx #$08
@bit:   lda #CLKLOW
        asl BYTE
        bcc :+
        lda #CLKLOW | $20
:       sta PRA
        jsr pause
        lda #FREE
        sta PRA
        jsr pause
        dex
        bne @bit
        rts

; 60 cycles with the JSR.
pause:  ldy #$09
:       dey
        bne :-
        nop
        rts

; One byte, with the cycles counted. From letting go of CLK to the first look at the
; lines 17 cycles, then 14 for each pair: 14.2 us against the drive's 14.
take:   lda #CLKLOW
        sta PRA
        nop
        nop
:       bit PRA                 ; the drive pulls DATA low: it has a byte
        bmi :-
        jsr pause
        lda #FREE
        sta PRA
        nop
        nop
        nop
        nop
        nop
        bit T
        lda PRA
        sta PAIR
        nop
        nop
        bit T
        lda PRA
        sta PAIR+1
        nop
        nop
        bit T
        lda PRA
        sta PAIR+2
        nop
        nop
        bit T
        lda PRA
        sta PAIR+3
        lda #CLKLOW
        sta PRA
        ldx #$00
@pair:  lda PAIR,x              ; CLK is the higher bit, and low is 1
        asl a
        asl a
        rol BYTE
        lda PAIR,x
        asl a
        rol BYTE
        inx
        cpx #$04
        bne @pair
        lda BYTE
        eor #$FF
        rts

; A millisecond, or a little more.
ms:     ldy #200
:       dey
        bne :-
        rts

; ---- GCR ---------------------------------------------------------------------

both:   lda #<RAW
        sta SRC
        lda #>RAW
        sta SRC+1
        lda #<BLOCK
        sta DST
        lda #>BLOCK
        sta DST+1
        lda #65
        sta COUNT
        rts

further:
        lda SRC
        clc
        adc #5
        sta SRC
        bcc :+
        inc SRC+1
:       lda DST
        clc
        adc #4
        sta DST
        bcc :+
        inc DST+1
:       dec COUNT
        rts

decode: jsr both
@group: ldy #4
:       lda (SRC),y
        sta GROUP,y
        dey
        bpl :-
        ldx #0
@byte:  jsr five
        asl a
        asl a
        asl a
        asl a
        sta T
        jsr five
        ora T
        sta PLAIN,x
        inx
        cpx #4
        bne @byte
        ldy #3
:       lda PLAIN,y
        sta (DST),y
        dey
        bpl :-
        jsr further
        bne @group
        rts

; The next five bits of GROUP as a nibble.
five:   ldy #5
        lda #0
:       asl GROUP+4
        rol GROUP+3
        rol GROUP+2
        rol GROUP+1
        rol GROUP
        rol a
        dey
        bne :-
        tay
        lda nibble,y
        rts

encode: jsr both
@group: ldy #3
:       lda (DST),y
        sta PLAIN,y
        dey
        bpl :-
        jsr to_gcr
        ldy #4
:       lda GROUP,y
        sta (SRC),y
        dey
        bpl :-
        jsr further
        bne @group
        rts

; PLAIN to GROUP.
to_gcr: ldx #0
@byte:  lda PLAIN,x
        lsr a
        lsr a
        lsr a
        lsr a
        jsr @five
        lda PLAIN,x
        and #$0F
        jsr @five
        inx
        cpx #4
        bne @byte
        rts
@five:  tay
        lda code,y              ; the code in bits 7 to 3
        ldy #5
:       asl a
        rol GROUP+4
        rol GROUP+3
        rol GROUP+2
        rol GROUP+1
        rol GROUP
        dey
        bne :-
        rts

; The five-bit codes of Commodore's GCR, as the 1541's service manual lists them.
code:   .byte $50, $58, $90, $98, $70, $78, $B0, $B8, $48, $C8, $D0, $D8, $68, $E8, $F0, $A8
nibble: .byte $FF, $FF, $FF, $FF, $FF, $FF, $FF, $FF, $FF, $08, $00, $01, $FF, $0C, $04, $05
        .byte $FF, $FF, $02, $03, $FF, $0F, $06, $07, $FF, $09, $0A, $0B, $FF, $0D, $0E, $FF
irq:    rti

.segment "VECTORS"
        .word irq, reset, irq
