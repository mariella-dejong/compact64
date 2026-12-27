; SPDX-License-Identifier: Apache-2.0
; SPDX-FileCopyrightText: 2026 Compact 64 contributors
;
; The memory map as a program sees it, for the system simulation (#306).
; It takes the place of the KERNAL, or with ULTIMAX defined that of an
; Ultimax cartridge's ROM at $E000.
;
;   - Writes to all of RAM, also under the ROMs and I/O.
;   - Reads one byte in each 4 KB page, one of colour RAM and one of I/O 1,
;     for each of the eight settings of $01, into RESULTS + 32 * setting.
;   - Shows the VIC-II each bank for two frames.
;   - Writes $A5 to DONE and stops.
;
; The simulation compares RESULTS with the documented tables.

.setcpu "6502"

PTR      = $02
VALUE    = $04
CONFIG   = $05
PROBES   = 18
DONE     = $0FFF
PROBE_AT = $0C00
.ifdef ULTIMAX
RESULTS  = $0800
.else
RESULTS  = $4000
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
        lda #$1B
        sta $D011
        lda #$08
        sta $D016
.ifdef ULTIMAX
        lda #$1C                ; screen $0400, characters $3000: the cartridge
.else
        lda #$14                ; screen $0400, characters $1000
.endif
        sta $D018

        ; Colour RAM, all of it: address low EOR high.
        ldx #$00
@col:   txa
        sta $D800,x
        eor #$01
        sta $D900,x
        eor #$03
        sta $DA00,x
        eor #$01
        sta $DB00,x
        inx
        bne @col

.ifdef ULTIMAX
        ; Only $0000 to $0FFF is RAM. The writes to the other pages go to
        ; the cartridge or nowhere.
        lda #$04
        ldx #$08
        jsr fill
        ldx #PROBES - 1
@probe: lda probe_lo,x
        sta PTR
        lda probe_hi,x
        sta PTR+1
        ldy #$00
        lda (PTR),y
        sta RESULTS,x
        dex
        bpl @probe
.else
        ; Pages $04 to $FF, with the character ROM in place of I/O, so that
        ; the writes to $D000 reach RAM.
        lda #$33
        sta $01
        lda #$04
        ldx #$00
        jsr fill
        lda #$37
        sta $01
        ; The rest runs in RAM: the KERNAL area comes and goes.
        ldx #$00
@copy:  lda probe,x
        sta PROBE_AT,x
        inx
        cpx #probe_end - probe
        bne @copy
        jsr PROBE_AT
.endif

        ; Each VIC-II bank for two frames.
        lda #$3F
        sta $DD02
        ldx #$03
@bank:  txa
        ora #$04
        sta $DD00
        jsr frame
        jsr frame
        dex
        bpl @bank
        lda #$07
        sta $DD00
        lda #$A5
        sta DONE
@stop:  jmp @stop

; Fills pages A to X - 1 with bytes that differ from page to page.
fill:   sta PTR+1
        stx CONFIG
        ldy #$00
        sty PTR
        lda #$5A
        sta VALUE
@byte:  lda VALUE
        asl
        bcc @no
        eor #$1D
@no:    sta VALUE
        eor PTR+1
        sta (PTR),y
        iny
        bne @byte
        inc PTR+1
        lda PTR+1
        cmp CONFIG
        bne @byte
        rts

frame:  bit $D011
        bpl frame
@low:   bit $D011
        bmi @low
        rts

probe_lo: .repeat 16, n
        .byte $23
        .endrepeat
        .byte $23, $23
probe_hi: .repeat 16, n
        .byte n * $10 + 1
        .endrepeat
        .byte $D9, $DE

.ifndef ULTIMAX
; Runs at PROBE_AT, position independent but for its tables, which it reads
; from the copy.
probe:  lda #$00
        sta CONFIG
        lda #<RESULTS
        sta PTR
        lda #>RESULTS
        sta PTR+1
p_cfg:  lda CONFIG
        ora #$30
        sta $01
        ldy #$00
p_one:  lda PROBE_AT + (p_lo - probe),y
        sta PROBE_AT + (p_read - probe) + 1
        lda PROBE_AT + (p_hi - probe),y
        sta PROBE_AT + (p_read - probe) + 2
p_read: lda $FFFF
        sta (PTR),y
        iny
        cpy #PROBES
        bne p_one
        lda PTR
        clc
        adc #$20
        sta PTR
        inc CONFIG
        lda CONFIG
        cmp #$08
        bne p_cfg
        lda #$37
        sta $01
        rts
p_lo:   .repeat 16, n
        .byte $23
        .endrepeat
        .byte $23, $23
p_hi:   .repeat 16, n
        .byte n * $10 + 1
        .endrepeat
        .byte $D9, $DE
probe_end:
        .assert probe_end - probe < 256, error, "probe too long"
.endif

rti_:   rti

.segment "VECTORS"
        .word rti_, reset, rti_
