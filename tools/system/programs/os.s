; SPDX-License-Identifier: Apache-2.0
; SPDX-FileCopyrightText: 2026 Compact 64 contributors
;
; A stand-in for the KERNAL and BASIC, for the system simulation (#306): just
; enough for what firmware/libraries/Compact64Load, the launcher and the
; supervisor's Datasette rely on. It shows READY., takes keys from the
; keyboard matrix and from the buffer, understands RUN, SYS<number> and LOAD
; (from tape), and has CHROUT, GETIN and RDTIM at their documented places.
;
; Our own code. The zero page and buffer addresses are those of the
; Commodore 64 Programmer's Reference Guide's memory map. The tape format (short,
; medium and long pulses, the leader, the countdown, a header and a program
; block with a repeat each) is the one that tools/tape/test/kernal.h describes.
; It contains nothing of Commodore's ROMs. In particular, its tape routine
; measures each pulse against fixed limits, and does not follow the tape's speed.

.setcpu "6502"

TXTTAB  = $2B
VARTAB  = $2D
MEMSIZ  = $37
TIME    = $A0                   ; $A2 counts fastest
EAL     = $AE
FA      = $BA
NDX     = $C6
BLNSW   = $CC
PNT     = $D1
PNTR    = $D3
TBLX    = $D6
LINE    = $0200
KEYD    = $0277
COLOR   = $0286
HIBASE  = $0288
TBUFFR  = $033C

NUM     = $02                   ; free bytes of the zero page
LEN     = $04
LASTKEY = $05
CPTR    = $06                   ; colour RAM of the line
PTR     = $08
ENDP    = $0A
BYTE    = $0C
PARITY  = $0D
SUM     = $0E
VERIFY  = $0F
COUNT   = $10
FIRST   = $11
ERRORS  = $12

TAPEST  = $02A7                 ; $A5: loaded from tape; $E0 and up: the step that failed

.segment "CODE"

reset:  sei
        cld
        ldx #$FF
        txs
        lda #$37
        sta $01
        lda #$2F                ; bit 4, CASS_SENSE, is an input
        sta $00
        lda #$7F
        sta $DC0D
        sta $DD0D
        lda $DC0D
        lda #$07                ; VIC-II bank 0, the serial bus released
        sta $DD00
        lda #$3F
        sta $DD02
        lda #$FF                ; the keyboard: columns out, rows in
        sta $DC02
        lda #$00
        sta $DC03
        lda #$04
        sta HIBASE
        lda #14
        sta COLOR
        lda #$01
        sta TXTTAB
        lda #$08
        sta TXTTAB+1
        lda #$03
        sta VARTAB
        lda #$08
        sta VARTAB+1
        lda #$00
        sta MEMSIZ
        sta $0800
        sta $0801
        sta $0802
        sta NDX
        sta TIME
        sta TIME+1
        sta TIME+2
        sta LEN
        sta LASTKEY
        sta TAPEST
        lda #$A0
        sta MEMSIZ+1
        lda #$01
        sta BLNSW
        lda #$1B
        sta $D011
        lda #$08
        sta $D016
        lda #$14
        sta $D018
        lda #14
        sta $D020
        lda #6
        sta $D021
        lda #$93
        jsr CHROUT
        jsr irq_on

ready:  lda #$0D
        jsr CHROUT
        ldx #ready_text - texts
        jsr print
edit:   lda #$00
        sta LEN
@key:   lda #$00
        sta BLNSW               ; the cursor blinks: waiting
@wait:  lda NDX
        beq @wait
        inc BLNSW
        jsr GETIN
        cmp #$0D
        beq @line
        ldx LEN
        sta LINE,x
        inc LEN
        jsr CHROUT
        jmp @key
@line:  jsr CHROUT
        ldx LEN
        beq edit
        lda #$00
        sta LINE,x
        lda LINE
        cmp #'R'
        beq run
        cmp #'S'
        beq sys
        cmp #'L'
        beq load
        ldx #error_text - texts
        jsr print
        jmp ready

; RUN: a program whose first line is SYS with a number (token $9E).
run:    ldy #$04
        lda (TXTTAB),y
        cmp #$9E
        bne ready
        ldx #$00
@copy:  iny
        lda (TXTTAB),y
        sta LINE+3,x
        inx
        cmp #$00
        bne @copy
; SYS<number>
sys:    lda #$00
        sta NUM
        sta NUM+1
        ldx #$03
@digit: lda LINE,x
        beq @go
        cmp #' '
        beq @next
        sec
        sbc #'0'
        pha
        lda NUM                 ; times ten
        asl
        rol NUM+1
        sta NUM
        ldy NUM+1
        asl
        rol NUM+1
        asl
        rol NUM+1
        clc
        adc NUM
        sta NUM
        tya
        adc NUM+1
        sta NUM+1
        pla
        clc
        adc NUM
        sta NUM
        bcc @next
        inc NUM+1
@next:  inx
        bne @digit
@go:    jsr @jump
        jmp ready
@jump:  jmp (NUM)

load:   ldx #play_text - texts
        jsr print
        jsr tape
        sta TAPEST
        cmp #$A5
        beq @good
        ldx #error_text - texts
        jsr print
@good:  jmp ready

texts:
ready_text: .byte "READY.", $0D, 0
error_text: .byte "?ERROR", $0D, 0
play_text:  .byte "PRESS PLAY ON TAPE", $0D, 0

print:  lda texts,x
        beq @end
        jsr CHROUT
        inx
        bne print
@end:   rts

; ---- The keyboard and the clock ----

irq_on: lda #$25                ; 60 Hz: 16421 cycles
        sta $DC04
        lda #$40
        sta $DC05
        lda #$81
        sta $DC0D
        lda #$11
        sta $DC0E
        cli
        rts

irq:    pha
        txa
        pha
        tya
        pha
        lda $DC0D
        inc TIME+2
        bne @keys
        inc TIME+1
        bne @keys
        inc TIME
@keys:  ldx #$00                ; the first key pressed, as 8 * column + row
        lda #$FE
        sta $DC00
@column:
        lda $DC01
        cmp #$FF
        bne @found
        txa
        clc
        adc #$08
        tax
        sec
        rol $DC00
        cpx #64
        bne @column
        lda #$00
        sta LASTKEY
        beq @end
@found: lsr
        bcc @which
        inx
        bne @found
@which: lda keymap,x
        beq @end
        cmp LASTKEY             ; no repeat
        beq @end
        sta LASTKEY
        ldy NDX
        cpy #10
        bcs @end
        sta KEYD,y
        inc NDX
@end:   pla
        tay
        pla
        tax
        pla
nmi:    rti

keymap: .byte 0, $0D, $1D, 0, $85, 0, 0, $11    ; Return, cursor right, F1, cursor down
        .res 32, 0
        .byte 0, 0, 'L', 0, 0, 0, 0, 0
        .byte 0, 0, 0, $13, 0, 0, 0, 0          ; HOME
        .byte 0, $5F, 0, 0, 0, 0, 0             ; left arrow
        .byte $03                               ; RUN/STOP
        .assert * - keymap = 64, error

getin:  lda NDX
        beq @none
        sei
        tya
        pha
        txa
        pha
        ldy KEYD
        ldx #$00
@move:  lda KEYD+1,x
        sta KEYD,x
        inx
        cpx #$09
        bne @move
        dec NDX
        sty BYTE
        pla
        tax
        pla
        tay
        cli
        lda BYTE
@none:  rts

rdtim:  sei
        lda TIME+2
        ldx TIME+1
        ldy TIME
        cli
        rts

; ---- The screen ----

; Printing characters, Return, home and clear. Keeps the registers. At the
; bottom it starts again at the top with an empty screen.
chrout: sta BYTE
        pha
        txa
        pha
        tya
        pha
        lda BYTE
        cmp #$93
        beq @clear
        cmp #$0D
        beq @return
        cmp #$40
        bcc @put
        and #$1F
@put:   ldy PNTR
        sta (PNT),y
        lda COLOR
        sta (CPTR),y
        iny
        sty PNTR
        cpy #40
        bne @done
@return:
        lda #$00
        sta PNTR
        inc TBLX
        lda TBLX
        cmp #25
        bne @line
@clear: ldx #$00
@fill:  lda #$20
        sta $0400,x
        sta $0500,x
        sta $0600,x
        sta $06E8,x
        lda COLOR
        sta $D800,x
        sta $D900,x
        sta $DA00,x
        sta $DAE8,x
        inx
        bne @fill
        stx PNTR
        stx TBLX
@line:  ldx TBLX
        lda rows_lo,x
        sta PNT
        sta CPTR
        lda rows_hi,x
        sta PNT+1
        ora #$D8                ; $04xx to $07xx: $D8xx to $DBxx
        and #$DB
        sta CPTR+1
@done:  pla
        tay
        pla
        tax
        pla
        rts

rows_lo:
        .repeat 25, i
        .byte <($0400 + 40 * i)
        .endrepeat
rows_hi:
        .repeat 25, i
        .byte >($0400 + 40 * i)
        .endrepeat

; ---- The tape ----

; Loads the next program. Returns $A5, or the step that failed.
tape:
@sense: lda $01                 ; until PLAY is down
        and #$10
        bne @sense
        sei
        lda #$7F
        sta $DC0D
        lda #$0B                ; no picture, so no cycles for the VIC-II
        sta $D011
        lda #$FF
        sta $DC06
        sta $DC07
        lda #$00
        sta ERRORS
        jsr motor_on
        lda #<TBUFFR            ; the header
        sta PTR
        lda #>TBUFFR
        sta PTR+1
        lda #<(TBUFFR + 192)
        sta ENDP
        lda #>(TBUFFR + 192)
        sta ENDP+1
        jsr block_twice
        bne @bad
        lda TBUFFR
        cmp #$01
        bne @bad
        jsr motor_off           ; the tape stands for a while
        ldx #200
@pause: dey
        bne @pause
        dex
        bne @pause
        jsr motor_on
        lda TBUFFR+1            ; the program
        sta PTR
        lda TBUFFR+2
        sta PTR+1
        lda TBUFFR+3
        sta ENDP
        sta VARTAB
        sta EAL
        lda TBUFFR+4
        sta ENDP+1
        sta VARTAB+1
        sta EAL+1
        jsr block_twice
        bne @bad
        lda #$A5
        .byte $2C
@bad:   lda #$E0
        pha
        jsr motor_off
        lda #$1B
        sta $D011
        jsr irq_on
        pla
        rts

motor_on:
        lda $01
        and #$DF
        sta $01
        rts
motor_off:
        lda $01
        ora #$20
        sta $01
        rts

; The block at PTR up to ENDP, then its repeat, which has to be the same.
; Z set: no error.
block_twice:
        lda PTR
        pha
        lda PTR+1
        pha
        lda #$00
        sta VERIFY
        lda #$89
        jsr block
        pla
        sta PTR+1
        pla
        sta PTR
        inc VERIFY
        lda #$09
        jsr block
        lda ERRORS
        rts

; A block with the countdown from A.
block:  sta FIRST
        sta COUNT
@down:  jsr tape_byte
        cmp COUNT
        beq @next
        lda FIRST               ; from the start again: a gap or the rest of
        sta COUNT               ; the block before
        jmp @down
@next:  dec COUNT
        lda COUNT
        and #$0F
        bne @down
        sta SUM
        ldy #$00
@data:  jsr tape_byte
        ldx VERIFY
        bne @compare
        sta (PTR),y
@compare:
        cmp (PTR),y
        beq @same
        inc ERRORS
@same:  eor SUM
        sta SUM
        inc PTR
        bne @more
        inc PTR+1
@more:  lda PTR
        cmp ENDP
        bne @data
        lda PTR+1
        cmp ENDP+1
        bne @data
        jsr tape_byte
        cmp SUM
        beq @end
        inc ERRORS
@end:   rts

; A byte: long, medium, eight bits from bit 0 on, odd parity. Keeps Y.
tape_byte:
        jsr pulse
        cmp #$02
        bne tape_byte
        jsr pulse
        cmp #$01
        bne tape_byte
        lda #$01
        sta PARITY
        ldx #$08
@bit:   jsr pulse               ; short, medium: 0. medium, short: 1
        sta NUM
        jsr pulse
        cmp NUM
        bne @differ
        inc ERRORS
@differ:
        lda NUM
        eor PARITY
        sta PARITY
        lsr NUM
        ror BYTE
        dex
        bne @bit
        jsr pulse
        cmp PARITY
        beq @good
        inc ERRORS
@good:  jsr pulse
        lda BYTE
        rts

; The next pulse: 0 short, 1 medium, 2 long. Timer B runs from the falling
; edge before; about 20 cycles of each pulse are lost to stop and start it.
pulse:  lda $DC0D
        and #$10                ; ~FLAG fell
        beq pulse
        lda #$00
        sta $DC0F
        lda $DC06
        eor #$FF
        sta NUM+1
        lda $DC07
        eor #$FF
        pha
        lda #$11
        sta $DC0F
        pla
        cmp #$02
        beq @two
        bcs @long
        cmp #$01
        bcc @short
        lda NUM+1
        cmp #<436
        bcc @short
@medium:
        lda #$01
        rts
@two:   lda NUM+1
        cmp #<588
        bcc @medium
@long:  lda #$02
        rts
@short: lda #$00
        rts

.segment "JUMPS"
CHROUT: jmp chrout              ; $FFD2
        .res 9, $EA
RDTIM:  jmp rdtim               ; $FFDE
        .res 3, $EA
GETIN:  jmp getin               ; $FFE4

.segment "VECTORS"
        .word nmi, reset, irq
