; SPDX-License-Identifier: Apache-2.0
; SPDX-FileCopyrightText: 2026 Compact 64 contributors
;
; Loads a program from device 8 on the serial bus and starts it, for the
; system simulation (#306). It takes the place of the KERNAL.
;
; Our own code, written from the timing chart of the serial bus in the
; Commodore 64 Programmer's Reference Guide (1982), chapter 6, and Jim
; Butterfield's description in Compute! 38 (July 1983). It contains nothing
; of Commodore's KERNAL.
;
;   OPEN with the name, TALK, bytes to the load address in the first two,
;   CLOSE, then the drive's status message into MESSAGE. The end address goes
;   to ENDING, the outcome to RESULT ($A5 good, else the step that failed),
;   and the program starts with JMP to its load address.
;   With -D CHANGE it first sends CD: for another disk on the SD card. With
;   -D LISTING it loads the listing of a folder of the card to $0801 instead,
;   as LOAD"$/DISKS",8 does, and stops.
;   With -D CHANGE -D SWAP it is a game on two disks: it loads TEST from disk 1,
;   sets STEP to 1, wipes what it has loaded, sets STEP to 2 and asks for the
;   file PART2 until the user has put in disk 2. TRIES counts that.
;   With -D SWAP -D LAUNCHED it is the same game as a program at $0801, which the
;   launcher starts from disk 1. It sends no CD:, and it loads from the device that
;   it was loaded from itself ($BA).
;   With -D CHANGE -D SAVING it makes $0600 bytes at $3000, saves them as MINE, puts
;   the status into SAVE_MESSAGE, wipes the memory and loads the file again, and
;   stops. After a reset it does not save, but only loads: SAVED tells it.

.setcpu "6502"

PRA     = $DD00                 ; CIA 2: 3 ATN, 4 CLK, 5 DATA out (1 pulls the
DDRA    = $DD02                 ; line low); 6 CLK, 7 DATA in (1 high)
ATN     = $08
CLK     = $10
DATA    = $20

PTR     = $02
BYTE    = $04
EOI     = $05                   ; to send: bit 7; received: bit 7
COUNT   = $06
START   = $08
PART    = $0A                   ; -D SWAP: the file's name, its offset from `name`
RESULT  = $0340
ENDING  = $0342
STEP    = $0341
TRIES   = $0346
BEGAN   = $0347                 ; -D LAUNCHED: $A5 once it runs
FA      = $BA
MESSAGE = $0350
CD_MESSAGE = $0370
SAVED   = $0348                 ; -D SAVING: $A5 once the SAVE is over
SAVE_MESSAGE = $0390
REFUSED = $0B                   ; 1 in the data of a SAVE, 2 if the drive has let go
MINE    = $3000
MINE_PAGES = 6

.macro  listen
.ifdef LAUNCHED
        lda #$20
        ora FA
.else
        lda #$28                ; LISTEN 8
.endif
        jsr command
.endmacro

.macro  talk
.ifdef LAUNCHED
        lda #$40
        ora FA
.else
        lda #$48                ; TALK 8
.endif
        jsr command
.endmacro

.ifdef LAUNCHED
.segment "LOADADDR"
        .word stub
.segment "STUB"                 ; 10 SYS2061
stub:   .word @next, 10
        .byte $9E, "2061", 0
@next:  .word 0
        .assert * = 2061, error
.endif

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
        lda #$07                ; bank 0, the bus released
        sta PRA
        lda #$3F
        sta DDRA

        ; Spaces on the screen, and the picture on: bad lines take their
        ; cycles from the routines below.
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
        stx RESULT
.ifdef LAUNCHED
        lda #$A5
        sta BEGAN
.endif
        lda #$1B
        sta $D011
        lda #$08
        sta $D016
        lda #$14
        sta $D018
        ldx #$00                ; the drive has seen the reset
@wait:  jsr ms
        inx
        cpx #20
        bne @wait

.ifdef CHANGE
        ; Another disk: CD: on the command channel, then its status
        listen
        lda #$6F                ; channel 15
        jsr second
        ldy #$00
@cd:    lda cd,y
        cpy #cd_end - cd - 1
        ror EOI
        jsr send
        iny
        cpy #cd_end - cd
        bne @cd
        jsr unlisten
        jsr status
        ldx #$1F
@keep:  lda MESSAGE,x
        sta CD_MESSAGE,x
        dex
        bpl @keep
.endif

.ifdef SAVING
        lda #$00
        sta REFUSED
        lda SAVED
        cmp #$A5
        beq @wipe_it
        jsr make
        jsr save
        jsr status
        ldx #$1F
@keep2: lda MESSAGE,x
        sta SAVE_MESSAGE,x
        dex
        bpl @keep2
        lda #$A5
        sta SAVED
@wipe_it:
        jsr at_mine
        tya
@zero:  sta (PTR),y
        iny
        bne @zero
        inc PTR+1
        dex
        bne @zero
.endif

.ifdef SWAP
        lda #$00
        sta STEP
        sta TRIES
        sta PART
        jsr open
        jsr load
        inc STEP                ; "insert disk 2": 20 ms to look at RAM
        ldx #$00
@look:  jsr ms
        inx
        cpx #20
        bne @look
        lda START
        sta PTR
        lda START+1
        sta PTR+1
        ldx #$04
        ldy #$00
        tya
@wipe:  sta (PTR),y
        iny
        bne @wipe
        inc PTR+1
        dex
        bne @wipe
        inc STEP
        lda #part2 - name
        sta PART
@again: inc TRIES
        jsr open
        jsr status
        lda MESSAGE
        cmp #'0'                ; 00, OK, or 62, FILE NOT FOUND
        bne @again
.else
        jsr open                ; OPEN 1,8,0,"TEST"
.ifdef SAVING
        jsr status
        lda MESSAGE
        cmp #'0'
        beq @there
        lda #$F1
        jmp fail
@there:
.endif
.endif
        jsr load
        jsr status
        lda #$A5
        sta RESULT
.if .defined(LISTING) .or .defined(SAVING)
@stop:  jmp @stop
.else
        jmp (START)
.endif

open:   listen
        lda #$F0                ; OPEN channel 0
        jsr second
        ldy #$00
.ifdef SWAP
        ldy PART                ; "TEST", or "PART2" behind it
        beq @name
@part2: lda name,y
        cpy #part2_end - name - 1
        ror EOI
        jsr send
        iny
        cpy #part2_end - name
        bne @part2
        jmp unlisten
.endif
@name:  lda name,y
        cpy #name_end - name - 1
        ror EOI                 ; carry: the last one, with EOI
        jsr send
        iny
        cpy #name_end - name
        bne @name
        jmp unlisten

.ifdef SAVING
at_mine:
        lda #<MINE
        sta PTR
        lda #>MINE
        sta PTR+1
        ldx #MINE_PAGES
        ldy #$00
        rts

        ; 5 * the byte before + 1, and the page on top: no two pages are alike
make:   jsr at_mine
        lda #$01
@make:  sta BYTE
        eor PTR+1
        sta (PTR),y
        lda BYTE
        asl
        asl
        sec
        adc BYTE
        iny
        bne @make
        inc PTR+1
        dex
        bne @make
        rts

        ; SAVE: OPEN channel 1 with the name, the load address and the bytes, CLOSE
save:   listen
        lda #$F1
        jsr second
        ldy #$00
@name1: lda name,y
        cpy #name_end - name - 1
        ror EOI
        jsr send
        iny
        cpy #name_end - name
        bne @name1
        jsr unlisten
        listen
        lda #$61
        jsr second
        lda #$01
        sta REFUSED
        lda #<MINE
        jsr send
        lda #>MINE
        jsr send
        lda #<MINE
        sta PTR
        lda #>MINE
        sta PTR+1
@bytes: ldy #$00
        lda PTR
        cmp #$FF
        bne @more
        lda PTR+1
        cmp #(>MINE) + MINE_PAGES - 1
@more:  clc
        bne @not_last
        sec
@not_last:
        ror EOI
        lda (PTR),y
        jsr send
        lda REFUSED
        cmp #$02
        beq @close
        inc PTR
        bne @bytes
        inc PTR+1
        lda PTR+1
        cmp #(>MINE) + MINE_PAGES
        bne @bytes
@close: lda #$00
        sta REFUSED
        jsr unlisten
        listen
        lda #$E1
        jsr second
        jmp unlisten
.endif

        ; The file, and CLOSE
load:   talk
        lda #$60                ; channel 0
        jsr talk_second
        jsr receive
        sta PTR
        sta START
        jsr receive
        sta PTR+1
        sta START+1
        lda EOI
        bmi nofile
.ifdef LISTING
        lda #<$0801             ; LOAD without ,1
        sta PTR
        lda #>$0801
        sta PTR+1
.endif
@load:  jsr receive
        ldy #$00
        sta (PTR),y
        inc PTR
        bne @same
        inc PTR+1
@same:  bit EOI
        bpl @load
        jsr untalk
        lda PTR
        sta ENDING
        lda PTR+1
        sta ENDING+1
        listen
        lda #$E0                ; CLOSE channel 0
        jsr second
        jmp unlisten

nofile: jsr untalk
        jsr status
        lda #$F1
        jmp fail

; The status message of channel 15
status: talk
        lda #$6F
        jsr talk_second
        ldx #$00
@byte:  stx COUNT
        jsr receive
        ldx COUNT
        sta MESSAGE,x
        inx
        bit EOI
        bpl @byte
        lda #$00
        sta MESSAGE,x
        jmp untalk

; ---- The bus ----

on:     ora PRA                 ; pulls the lines in A low
        sta PRA
        rts
off:    eor #$FF                ; releases them
        and PRA
        sta PRA
        rts

; 1 ms: 985 cycles. Keeps X and Y.
ms:     txa
        pha
        ldx #196
@loop:  dex                     ; 5 cycles
        bne @loop
        pla
        tax
        rts

; A byte under ATN: ATN and CLK low, 1 ms for the devices to answer.
command:
        pha
        lda #DATA
        jsr off
        lda #ATN | CLK
        jsr on
        jsr ms
        lsr EOI                 ; no EOI under ATN
        pla
        jmp send

second: jsr send
        lda #ATN
        jmp off

unlisten:
        lda #$3F
        .byte $2C               ; skips the next instruction
untalk: lda #$5F
        jsr command
        lda #ATN | CLK | DATA
        jsr off
        jmp ms

; The secondary address of a talker, then the turnaround: we take DATA, the
; device takes CLK.
talk_second:
        jsr send
        lda #DATA
        jsr on
        lda #ATN | CLK
        jsr off
@clk:   bit PRA                 ; until the device holds CLK low
        bvs @clk
        rts

; Sends A. The listener holds DATA low until it is ready.
send:   sta BYTE
        lda #DATA
        jsr off
        bit PRA
        bmi absent              ; nobody holds DATA
        lda #CLK
        jsr off                 ; ready to send
@ready: bit PRA
        bpl @ready              ; ready for data
        bit EOI
        bpl @bits
@ack:   bit PRA                 ; no CLK for 200 us: the listener answers
        bmi @ack
@done:  bit PRA
        bpl @done
        lsr EOI
@bits:  lda #CLK
        jsr on
        ldx #$08
@bit:   lsr BYTE
        lda #DATA
        bcs @one
        jsr on
        jmp @out
@one:   jsr off
@out:   jsr short
        lda #CLK
        jsr off                 ; the bit is valid
        jsr short
        lda #CLK
        jsr on
        lda #DATA
        jsr off
        dex
        bne @bit
        ldx #$FF                ; the listener takes DATA within 1 ms
@frame: bit PRA
        bpl @taken
        dex
        bne @frame
        lda #$F2
        jmp fail
@taken: jsr short
        jmp short

absent:
.ifdef SAVING
        lda REFUSED             ; the KERNAL sets ST and goes on, too
        beq @fail
        lda #$02
        sta REFUSED
        rts
@fail:
.endif
        lda #$F0
fail:   sta RESULT
@stop:  jmp @stop

short:  nop                     ; with JSR and RTS 20 cycles
        nop
        nop
        nop
        rts

; Receives a byte into A; EOI bit 7 set if it is the last one.
receive:
        lsr EOI
@talk:  bit PRA                 ; ready to send
        bvc @talk
        lda #DATA
        jsr off                 ; ready for data
        ldx #30                 ; 30 * 10 cycles
@wait:  bit PRA
        bvc @go
        dex
        bne @wait
        sec                     ; EOI: acknowledge it with DATA low
        ror EOI
        lda #DATA
        jsr on
        jsr short
        jsr short
        jsr short
        lda #DATA
        jsr off
@first: bit PRA
        bvs @first
@go:    ldx #$08
@high:  bit PRA
        bvc @high
        lda PRA
        asl                     ; DATA into the carry
        ror BYTE
@low:   bit PRA
        bvs @low
        dex
        bne @high
        lda #DATA
        jsr on                  ; taken
        lda BYTE
        rts

.ifdef CHANGE
.ifdef SWAP
cd:     .byte "CD:DISKS/GAME1.D64"
.else
cd:     .byte "CD:DISKS/TEST.D64"
.endif
cd_end:
.endif
.ifdef LISTING
name:   .byte "$/DISKS"
.elseif .defined(SAVING)
name:   .byte "MINE"
.else
name:   .byte "TEST"
.endif
.ifdef SWAP
name_end:
part2:  .byte "PART2"
part2_end:
.else
name_end:
.endif

.ifndef LAUNCHED
rti_:   rti

.segment "VECTORS"
        .word rti_, reset, rti_
.endif
