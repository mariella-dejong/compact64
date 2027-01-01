; SPDX-License-Identifier: Apache-2.0
; SPDX-FileCopyrightText: 2026 Compact 64 contributors
;
; Bring-up ROM of Compact 64 (#259): a diagnostic program of our own in
; place of the KERNAL ($E000 to $FFFF), for the first main boards (#158).
; It contains no Commodore code. README.md describes the tests, the result
; block and the scope loops.
;
; Order of the tests:
;   1. VIC-II set up from a table, CIAs and SID quiet, all without RAM.
;   2. A scope loop requested over SWD (MODE, MODE+1) runs at once.
;   3. Zero page and stack ($0002 to $01FF), without RAM: on a failure the
;      border flashes red and the program stops.
;   4. RAM $0200 to $FFFF; the part under the ROMs and I/O from a copy of
;      the test at $C000.
;   5. Colour RAM, checksums, VIC-II registers, raster lines and address
;      lines, CIA 1 and CIA 2 (timers, ports, TOD, IRQ, NMI), the VIC-II banks, the SID, the
;      control ports.
;   6. The results on the screen and in the result block at $0200.
;   7. Again from 3, until reset (#398): the first results stay, and every
;      failure is counted, with its pass. A closed cassette sense line or
;      RB_HOLD holds the picture; fire on control port 2 opens a menu of
;      scope loops.
;
; RB_PASSES is 0 in the first pass: that is how the code knows it. It lies in
; page 2, which the zero page test leaves alone and the RAM test moves away
; while it tests that page.

.setcpu "6502"

.include "results.inc"

VIC     = $D000
SID     = $D400
COLRAM  = $D800
CIA1    = $DC00
CIA2    = $DD00
SCREEN  = $0400

; Zero page, used after its own test.
PTR     = $02       ; 2 bytes
PTR2    = $04
STRP    = $06
SCR     = $08       ; text cursor in screen RAM
CPTR    = $0A       ; the same cell in colour RAM
CNT     = $0C
K       = $0E       ; test pattern
START   = $0F       ; RAM test: first page
ENDPG   = $10       ; RAM test: page after the last (0: $FFFF)
T0      = $11
T1      = $12
T2      = $13
T3      = $14
BNK     = $15
POS     = $16
ERRS    = $17       ; RAM test: bad bytes, up to 255
FAILA   = $18       ; 2 bytes: first bad address
FAILB   = $1A       ; its bad bits
IRQCNT  = $1B
NMICNT  = $1C
SEL     = $1D
PALF    = $1E       ; 1 on PAL (312 lines)
RASTOK  = $1F       ; 1 once the raster counter works
COLOUR  = $20
SUM     = $21       ; 2 bytes
LINES   = $23       ; 2 bytes
ALINES  = $25       ; 2 bytes: address lines found bad
ZPRETRY = $27       ; 1: the zero page test passed only the second time
ZPA     = $28       ; 2 bytes: where the first try failed, ZPB: the bits
ZPB     = $2A
PASS    = $2B       ; 2 bytes: number of this pass, from 1
NEWERR  = $2D       ; tests that fail now and did not in the first pass
WAIT    = $2E       ; frames until the next pass
REGF    = $30       ; 16 bytes: RAM test, bad bytes seen in 4 KB block n

NLOOPS  = 14

; The tests write into the work block, which has the layout of the result
; block's first RB_RUN_SIZE bytes. In the first pass publish copies it to the
; result block; in every pass tally counts the errors from it. It lies above
; sprite data that the results show at $0340.
W_BASE  = $0380
W_BANKS         = RB_BANKS - RB + W_BASE
W_BSUM          = RB_BSUM - RB + W_BASE
W_CIA1          = RB_CIA1 - RB + W_BASE
W_CIA2          = RB_CIA2 - RB + W_BASE
W_COL_ADDR      = RB_COL_ADDR - RB + W_BASE
W_COL_BITS      = RB_COL_BITS - RB + W_BASE
W_COL_ERRS      = RB_COL_ERRS - RB + W_BASE
W_CSUM          = RB_CSUM - RB + W_BASE
W_CSUM_EXP      = RB_CSUM_EXP - RB + W_BASE
W_ENV3          = RB_ENV3 - RB + W_BASE
W_ENV3_OFF      = RB_ENV3_OFF - RB + W_BASE
W_IRQS          = RB_IRQS - RB + W_BASE
W_KSUM          = RB_KSUM - RB + W_BASE
W_KSUM_EXP      = RB_KSUM_EXP - RB + W_BASE
W_LINES         = RB_LINES - RB + W_BASE
W_MAGIC         = RB_MAGIC - RB + W_BASE
W_NMIS          = RB_NMIS - RB + W_BASE
W_OSC3          = RB_OSC3 - RB + W_BASE
W_PA            = RB_PA - RB + W_BASE
W_PB            = RB_PB - RB + W_BASE
W_PORT01        = RB_PORT01 - RB + W_BASE
W_RAM_ADDR      = RB_RAM_ADDR - RB + W_BASE
W_RAM_ALINES    = RB_RAM_ALINES - RB + W_BASE
W_RAM_BITS      = RB_RAM_BITS - RB + W_BASE
W_RAM_BLOCKS    = RB_RAM_BLOCKS - RB + W_BASE
W_RAM_ERRS      = RB_RAM_ERRS - RB + W_BASE
W_RAM_HIGH_SKIPPED = RB_RAM_HIGH_SKIPPED - RB + W_BASE
W_STATE         = RB_STATE - RB + W_BASE
W_STATUS        = RB_STATUS - RB + W_BASE
W_TOD1          = RB_TOD1 - RB + W_BASE
W_TOD2          = RB_TOD2 - RB + W_BASE
W_VIC_BITS      = RB_VIC_BITS - RB + W_BASE
W_VIC_REG       = RB_VIC_REG - RB + W_BASE
W_ZP_ADDR       = RB_ZP_ADDR - RB + W_BASE
W_ZP_BITS       = RB_ZP_BITS - RB + W_BASE
W_ZP_RETRY      = RB_ZP_RETRY - RB + W_BASE
W_VLINES        = RB_VLINES - RB + W_BASE

; About 20 ms without RAM: 16 x 256 x 5 cycles. Uses X and Y.
.macro jsr_free_delay
        .local d
        ldy #$10
        ldx #$00
d:      dex
        bne d
        dey
        bne d
.endmacro

.import __RAMCODE_LOAD__, __RAMCODE_RUN__, __RAMCODE_SIZE__

; ---------------------------------------------------------------------------
.segment "CODE"

reset:
        sei
        cld
        ldx #$FF
        txs
        lda #$37                ; 6510 port: KERNAL, BASIC, I/O, motor off;
        sta $01                 ; the data first, while all lines are still
        lda #$2F                ; inputs with pull-ups
        sta $00
        ldx #VIC_TAB_LEN - 1
@vic:   lda vic_tab,x
        sta VIC,x
        dex
        bpl @vic
        lda #$7F                ; CIAs: no interrupts, timers stopped
        sta CIA1+$0D
        sta CIA2+$0D
        lda #$00
        sta CIA1+$0E
        sta CIA1+$0F
        sta CIA2+$0E
        sta CIA2+$0F
        lda CIA1+$0D
        lda CIA2+$0D
        ldx #$18                ; SID silent
        lda #$00
@sid:   sta SID,x
        dex
        bpl @sid

        ; A scope loop requested over SWD: MODE = n, MODE+1 = n EOR $FF.
        lda RB_MODE
        eor RB_MODE+1
        cmp #$FF
        bne @tests
        ldx RB_MODE
        beq @tests
        cpx #NLOOPS + 1
        bcs @tests
        lda #$00                ; only once: the next reset runs the tests
        sta RB_MODE
        sta RB_MODE+1
        jmp run_loop
@tests: lda #$00                ; the first pass; no old results meanwhile
        sta RB_PASSES
        sta RB_PASSES+1
        sta RB_HOLD
        sta RB_STATE
        jmp zp_test

; The next pass.
repeat:
        sei
        ldx #$FF                ; the zero page test counts its tries with S
        txs
        jmp zp_test

; --- Zero page and stack, without RAM --------------------------------------

.macro ZP_FILL k
        .local w0, w1
        ldx #$02
w0:     txa
        eor #k
        sta $00,x
        inx
        bne w0
w1:     txa
        eor #(k ^ $01)
        sta $0100,x
        inx
        bne w1
.endmacro

.macro ZP_CHECK k
        .local r0, r1, ok0, ok1
        ldx #$02
r0:     txa
        eor #k
        eor $00,x
        beq ok0
        ldy #$00
        jmp zp_fail
ok0:    inx
        bne r0
r1:     txa
        eor #(k ^ $01)
        eor $0100,x
        beq ok1
        ldy #$01
        jmp zp_fail
ok1:    inx
        bne r1
.endmacro

zp_test:
        lda #$05                ; border green: zero page test
        sta VIC+$20
        ZP_FILL $00
        ZP_CHECK $00
        ZP_FILL $FF
        ZP_CHECK $FF
        ZP_FILL $55
        ZP_CHECK $55
        ldy #$00                ; S = $FE: this was the second try
        tsx
        cpx #$FF
        beq @first
        iny
        ldx #$FF
        txs
        lda W_ZP_ADDR
        sta ZPA
        lda W_ZP_ADDR+1
        sta ZPA+1
        lda W_ZP_BITS
        sta ZPB
@first: sty ZPRETRY
        jmp ram_test

; A = bad bits, X = address low byte, Y = page. Written into the work block,
; and after the second failure into the result block for a probe, in case
; U1401 holds it. There RB_PASSES then tells how many passes were complete. The first failure only starts
; the test again: an NMI (RESTORE, the expansion port) writes to the stack
; and to NMICNT, and that is a single event. The stack pointer keeps count,
; because no RAM can be trusted here: $FF first, $FE the second time. A
; second failure halts, and the border flashes.
zp_fail:
        sta W_ZP_BITS
        stx W_ZP_ADDR
        sty W_ZP_ADDR+1
        tsx
        cpx #$FF
        bne @halt
        dex
        txs
        jmp zp_test
@halt:  sta RB_ZP_BITS
        tay                     ; the bad bits, for the background
        lda W_ZP_ADDR
        sta RB_ZP_ADDR
        lda W_ZP_ADDR+1
        sta RB_ZP_ADDR+1
        lda #'B'
        sta RB_MAGIC
        lda #'R'
        sta RB_MAGIC+1
        lda #'U'
        sta RB_MAGIC+2
        lda #'P'
        sta RB_MAGIC+3
        lda #RB_VERSION_2
        sta RB_VERSION
        lda #ST_FAIL
        sta RB_STATUS+T_ZP
        lda #STATE_HALTED
        sta RB_STATE
        tya
        and #$0F
        sta VIC+$21             ; background: the low four bad bits
zp_flash:
        lda #$02
        sta VIC+$20
        jsr_free_delay
        lda #$00
        sta VIC+$20
        jsr_free_delay
        jmp zp_flash

; --- RAM -------------------------------------------------------------------

; The body of the RAM test, used twice: from the ROM, and from the copy at
; $C000 with the ROMs and I/O switched off. Tests pages START to ENDPG - 1
; with the patterns (address low EOR high EOR k) for k = $00 and $FF:
; every bit is 0 and 1 once, and two addresses that alias get different
; values. Records the first bad byte in FAILA and FAILB, counts bad bytes
; in ERRS, and marks the 4 KB blocks in REGF.
.macro RAM_BODY
        .local pass, wpg, wr, rpg, rd, ok, have, nosat
        lda #$00
        sta K
pass:   lda START
        sta PTR+1
        lda #$00
        sta PTR
wpg:    ldy #$00
wr:     tya
        eor PTR+1
        eor K
        sta (PTR),y
        iny
        bne wr
        inc PTR+1
        lda PTR+1
        cmp ENDPG
        bne wpg
        lda START
        sta PTR+1
rpg:    ldy #$00
rd:     tya
        eor PTR+1
        eor K
        eor (PTR),y
        beq ok
        pha
        lda ERRS
        bne have
        sty FAILA
        lda PTR+1
        sta FAILA+1
        pla
        pha
        sta FAILB
have:   inc ERRS
        bne nosat
        dec ERRS
nosat:  lda PTR+1
        lsr
        lsr
        lsr
        lsr
        tax
        lda #$01
        sta REGF,x
        pla
ok:     iny
        bne rd
        inc PTR+1
        lda PTR+1
        cmp ENDPG
        bne rpg
        lda K
        eor #$FF
        sta K
        bne pass
.endmacro

ram_range_rom:
        RAM_BODY
        rts

; Address lines first: from $4300, one address line at a time changed (all
; of them in RAM, none in the zero page or the stack). $4300 gets 0, the
; address with line n changed gets n + 1. A line that is stuck or shorted
; makes two of these addresses one: then the full test would overwrite the
; zero page or the stack, so it is skipped. ALINES gets bit n for line n.
ALINE_BASE = $4300

ram_test:
        lda #$00
        sta ERRS
        sta ALINES
        sta ALINES+1
        sta FAILA               ; the zero page test left its pattern here
        sta FAILA+1
        sta FAILB
        ldx #$0F
@clr:   sta REGF,x
        dex
        bpl @clr
        lda #$07                ; border yellow: RAM
        sta VIC+$20
        lda #$00
        sta ALINE_BASE
        ldx #$0F
@aw:    lda aline_lo,x
        sta PTR
        lda aline_hi,x
        sta PTR+1
        txa
        clc
        adc #$01
        ldy #$00
        sta (PTR),y
        dex
        bpl @aw
        lda ALINE_BASE
        beq @ar
        sec                     ; the base got line (value - 1)'s byte
        sbc #$01
        and #$0F
        tax
        jsr aline_mark
@ar:    ldx #$0F
@ar1:   lda aline_lo,x
        sta PTR
        lda aline_hi,x
        sta PTR+1
        ldy #$00
        txa
        clc
        adc #$01
        cmp (PTR),y
        beq @ar2
        jsr aline_mark
@ar2:   dex
        bpl @ar1
        lda ALINES
        ora ALINES+1
        beq @full
        lda #$01                ; no full test
        sta T3
        sta ERRS
        jmp @done
@full:  lda #$00
        sta T3
        lda #$08
        sta START
        lda #$A0
        sta ENDPG
        jsr ram_range_rom
        ; $0200 to $07FF hold the result block and the screen: move them up
        ; by $0800, into RAM that has just passed, and show the screen there.
        lda REGF
        beq @low
        lda #$01                ; no good place: not tested
        sta T3
        bne @mid
@low:   lda #$02
        ldy #$0A
        jsr copy_low
        lda #$34
        sta VIC+$18
        lda #$02
        sta START
        lda #$08
        sta ENDPG
        jsr ram_range_rom
        lda #$0A
        ldy #$02
        jsr copy_low
        lda #$14
        sta VIC+$18
@mid:
        lda #$C0
        sta START
        lda #$D0
        sta ENDPG
        jsr ram_range_rom
        lda REGF+$0C            ; $C000 to $CFFF bad: no copy there
        beq @copy
        lda #$01
        sta T3                  ; the part under ROM and I/O not tested
        jmp @done
@copy:  ldx #<(__RAMCODE_SIZE__ - 1)
@cp:    lda __RAMCODE_LOAD__,x
        sta __RAMCODE_RUN__,x
        dex
        cpx #$FF
        bne @cp
        lda #$08                ; border orange: RAM under ROM and I/O
        sta VIC+$20
        lda #$A0
        sta START
        lda #$C0
        sta ENDPG
        jsr ram_range_ram
        lda #$D0
        sta START
        lda #$00
        sta ENDPG
        jsr ram_range_ram
@done:  jsr results_init
        lda ALINES
        sta W_RAM_ALINES
        lda ALINES+1
        sta W_RAM_ALINES+1
        ldx #ST_PASS            ; the zero page test
        lda ZPRETRY             ; a second try is an error in a long run
        beq @zp
        jsr is_first
        beq @zp
        ldx #ST_FAIL
@zp:    stx W_STATUS+T_ZP
        lda ERRS
        ora T3
        beq @pass
        lda #ST_FAIL
        .byte $2C               ; BIT abs: skip the next LDA
@pass:  lda #ST_PASS
        sta W_STATUS+T_RAM
        lda ERRS
        sta W_RAM_ERRS
        lda FAILA
        sta W_RAM_ADDR
        lda FAILA+1
        sta W_RAM_ADDR+1
        lda FAILB
        sta W_RAM_BITS
        lda T3
        sta W_RAM_HIGH_SKIPPED
        ; REGF to a 16-bit mask, bit n for block n
        ldx #$0F
@pack:  lda REGF,x
        cmp #$01
        rol W_RAM_BLOCKS
        rol W_RAM_BLOCKS+1
        dex
        bpl @pack
        jmp colour_test

; Six pages from page A to page Y. Each from its end, so that RB_MAGIC comes
; back last: a probe that sees it sees the whole block.
copy_low:
        sta PTR+1
        sty PTR2+1
        ldy #$00
        sty PTR
        sty PTR2
        ldx #$06
@b:     dey
        lda (PTR),y
        sta (PTR2),y
        tya
        bne @b
        inc PTR+1
        inc PTR2+1
        dex
        bne @b
        rts

; Sets bit X of ALINES. Keeps X.
aline_mark:
        txa
        pha
        cpx #$08
        bcs @hi
        lda bits8,x
        ora ALINES
        sta ALINES
        pla
        tax
        rts
@hi:    lda bits8-8,x
        ora ALINES+1
        sta ALINES+1
        pla
        tax
        rts

aline_lo:
        .repeat 16, n
        .byte <(ALINE_BASE ^ (1 << n))
        .endrepeat
aline_hi:
        .repeat 16, n
        .byte >(ALINE_BASE ^ (1 << n))
        .endrepeat
bits8:  .byte $01, $02, $04, $08, $10, $20, $40, $80

; Clears the work block and writes its header. In the first pass also the
; result block, but not RB_HOLD, which a probe may have set by now.
results_init:
        ldx #RB_RUN_SIZE - 1
        lda #$00
@clr:   sta W_BASE,x
        dex
        bpl @clr
        ldx #$04
@head:  lda INFO_ID,x
        sta W_MAGIC,x
        dex
        bpl @head
        lda #STATE_RUNNING
        sta W_STATE
        lda ZPRETRY
        sta W_ZP_RETRY
        beq @first
        lda ZPA                 ; where the first try failed
        sta W_ZP_ADDR
        lda ZPA+1
        sta W_ZP_ADDR+1
        lda ZPB
        sta W_ZP_BITS
@first: jsr is_first
        bne @o
        ldx RB_HOLD
        ldy #RB_SIZE
        lda #$00
@rb:    sta RB-1,y
        dey
        bne @rb
        stx RB_HOLD
        jmp publish
@o:     rts

; Z set in the first pass.
is_first:
        lda RB_PASSES
        ora RB_PASSES+1
        rts

; The work block to the result block, in the first pass only: a probe can
; follow the tests, and the results of the first pass then stay. Z set in the
; first pass.
publish:
        jsr is_first
        bne @o
        ldx #RB_RUN_SIZE - 1
@c:     lda W_BASE,x
        sta RB,x
        dex
        bpl @c
        lda #$00
@o:     rts

; --- Colour RAM ------------------------------------------------------------

colour_test:
        lda #$03                ; border cyan: colour RAM
        sta VIC+$20
        lda #$00
        sta ERRS
        ldx #$03
@kl:    lda col_pat,x
        sta K
        txa
        pha
        ; write
        lda #$D8
        sta PTR+1
        lda #$00
        sta PTR
@wpg:   ldy #$00
@wr:    tya
        eor PTR+1
        eor K
        sta (PTR),y
        iny
        bne @wr
        inc PTR+1
        lda PTR+1
        cmp #$DC
        bne @wpg
        ; check the low four bits
        lda #$D8
        sta PTR+1
@rpg:   ldy #$00
@rd:    tya
        eor PTR+1
        eor K
        eor (PTR),y
        and #$0F
        beq @ok
        tax
        lda ERRS
        bne @have
        sty W_COL_ADDR
        lda PTR+1
        sta W_COL_ADDR+1
        stx W_COL_BITS
@have:  inc ERRS
        bne @ok
        dec ERRS
@ok:    iny
        bne @rd
        inc PTR+1
        lda PTR+1
        cmp #$DC
        bne @rpg
        pla
        tax
        dex
        bpl @kl
        lda ERRS
        sta W_COL_ERRS
        beq @pass
        lda #ST_FAIL
        .byte $2C
@pass:  lda #ST_PASS
        sta W_STATUS+T_COLOR
        jsr is_first
        beq @new
        jsr draw                ; the colours of the results again
        jmp sum_test
@new:   jsr publish
        jsr clear_screen
        jsr print
        .byte 0, 0, "COMPACT 64 BRING-UP ROM 1", 0
        jsr print
        .byte 2, 0, "TESTING...", 0
        jmp sum_test

col_pat: .byte $00, $0F, $05, $0A

; --- Checksums -------------------------------------------------------------

; Checksums are Fletcher-16 (with an end-around carry, so modulo 255),
; so that bytes in the wrong place count: for every byte, S1 = S1 + byte
; and S2 = S2 + S1; the checksum is S1 + 256 S2 (build.py: fletcher()).
; All zeros give $0000, all $FF give $FFFF.

; SUM = the checksum of pages A to X - 1.
sum_pages:
        sta PTR+1
        stx ENDPG
        lda #$00
        sta PTR
        sta SUM
        sta SUM+1
@pg:    ldy #$00
@b:     lda (PTR),y
        jsr sum_add
        iny
        bne @b
        inc PTR+1
        lda PTR+1
        cmp ENDPG
        bne @pg
        rts

sum_add:
        clc
        adc SUM
        adc #$00                ; end-around carry: modulo 255
        sta SUM
        clc
        adc SUM+1
        adc #$00
        sta SUM+1
        rts

sum_test:
        ; This ROM from $E000 to $FFF5, up to the checksum itself, then
        ; the vectors at $FFFA to $FFFF (as build.py sums them).
        lda #$E0
        ldx #$FF
        jsr sum_pages
        ldy #$00
@k:     lda $FF00,y
        jsr sum_add
        iny
        cpy #<INFO_KSUM
        bne @k
        ldy #$FA
@v:     lda $FF00,y
        jsr sum_add
        iny
        bne @v
        lda SUM
        sta W_KSUM
        lda SUM+1
        sta W_KSUM+1
        lda INFO_KSUM
        sta W_KSUM_EXP
        lda INFO_KSUM+1
        sta W_KSUM_EXP+1
        ldx #T_KERNAL
        lda W_KSUM
        cmp W_KSUM_EXP
        bne @kf
        lda W_KSUM+1
        cmp W_KSUM_EXP+1
        bne @kf
        jsr set_pass
        jmp @char
@kf:    jsr set_fail
@char:  ; character ROM at $D000 with CHAREN low
        lda #$33
        sta $01
        lda #$D0
        ldx #$E0
        jsr sum_pages
        lda #$37
        sta $01
        lda SUM
        sta W_CSUM
        lda SUM+1
        sta W_CSUM+1
        lda INFO_CSUM
        sta W_CSUM_EXP
        lda INFO_CSUM+1
        sta W_CSUM_EXP+1
        ldx #T_CHAR
        lda W_CSUM
        cmp W_CSUM_EXP
        bne @cf
        lda W_CSUM+1
        cmp W_CSUM_EXP+1
        bne @cf
        jsr set_pass
        jmp @basic
@cf:    jsr set_fail
@basic: lda #$A0                ; BASIC: reported only
        ldx #$C0
        jsr sum_pages
        lda SUM
        sta W_BSUM
        lda SUM+1
        sta W_BSUM+1
        jmp vic_test

; X = test number.
set_pass:
        lda #ST_PASS
        sta W_STATUS,x
        rts
set_fail:
        lda #ST_FAIL
        sta W_STATUS,x
        rts
set_skip:
        lda #ST_SKIP
        sta W_STATUS,x
        rts

; --- VIC-II ----------------------------------------------------------------

vic_test:
        jsr publish
        ldx #$00                ; register list index
@reg:   lda vic_regs,x
        cmp #$FF
        beq @colours
        sta T0                  ; register
        ldy #$03
@pat:   lda vic_pats,y
        sta T1
        txa
        pha
        ldx T0
        lda T1
        sta VIC,x
        lda VIC,x
        eor T1
        beq @ok
        sta W_VIC_BITS
        stx W_VIC_REG
        pla
        tax
        jmp @fail
@ok:    pla
        tax
        dey
        bpl @pat
        inx
        bne @reg
@colours:
        ldx #$20                ; $D020 to $D02E: four bits
@cr:    ldy #$01
@cp:    lda col_pat+2,y         ; $05, $0A: each of the four bits 0 and 1
        sta T1
        sta VIC,x
        lda VIC,x
        eor T1
        and #$0F
        beq @cok
        sta W_VIC_BITS
        stx W_VIC_REG
        jmp @fail
@cok:   dey
        bpl @cp
        inx
        cpx #$2F
        bne @cr
        ldx #T_VIC
        jsr set_pass
        jmp @restore
@fail:  ldx #T_VIC
        jsr set_fail
@restore:
        jsr vic_init
        jmp raster_test

vic_init:
        ldx #VIC_TAB_LEN - 1
@v:     lda vic_tab,x
        sta VIC,x
        dex
        bpl @v
        rts

; The read-write registers with all eight bits, ending with $FF, and the
; patterns written to each.
vic_regs: .byte $00, $01, $02, $03, $04, $05, $06, $07, $08, $09, $0A, $0B
          .byte $0C, $0D, $0E, $0F, $10, $15, $17, $1B, $1C, $1D, $FF
vic_pats: .byte $00, $FF, $55, $AA

; Lines per frame: bit 8 of the raster counter is set from line 256 to the
; last line; the highest low byte seen while it is set gives the count.
raster_test:
        lda #$00
        sta RASTOK
        sta PALF
        sta LINES
        sta LINES+1
        sta T0                  ; highest low byte
        ; wait for bit 8 clear, then set
        jsr raster_wait_clear
        bcs @fail
        jsr raster_wait_set
        bcs @fail
@hi:    lda VIC+$12
        cmp T0
        bcc @lo
        sta T0
@lo:    bit VIC+$11
        bmi @hi
        lda T0
        clc
        adc #$01                ; lines = 256 + highest + 1
        sta LINES
        lda #$01
        adc #$00
        sta LINES+1
        sta W_LINES+1
        lda LINES
        sta W_LINES
        ; 312 (PAL), 263 (NTSC), 262 (early NTSC)
        lda LINES+1
        cmp #$01
        bne @fail
        lda LINES
        cmp #<312
        beq @pal
        cmp #<263
        beq @ntsc
        cmp #<262
        beq @ntsc
        bne @fail
@pal:   lda #$01
        sta PALF
@ntsc:  lda #$01
        sta RASTOK
        ldx #T_RASTER
        jsr set_pass
        jmp vaddr_test
@fail:  ldx #T_RASTER
        jsr set_fail
        jmp vaddr_test

; Carry set on a timeout (about 0.8 s).
raster_wait_set:
        lda #$00
        sta CNT
        sta CNT+1
@w:     bit VIC+$11
        bmi @ok
        inc CNT
        bne @w
        inc CNT+1
        bne @w
        sec
        rts
@ok:    clc
        rts

raster_wait_clear:
        lda #$00
        sta CNT
        sta CNT+1
@w:     bit VIC+$11
        bpl @ok
        inc CNT
        bne @w
        inc CNT+1
        bne @w
        sec
        rts
@ok:    clc
        rts

; One frame, by the raster counter once it works, otherwise about 20 ms.
; Keeps X and Y.
wait_frame:
        txa
        pha
        tya
        pha
        lda RASTOK
        beq @delay
        jsr raster_wait_set
        jsr raster_wait_clear
        jmp @out
@delay: ldy #$10
        ldx #$00
@d:     dex
        bne @d
        dey
        bne @d
@out:   pla
        tay
        pla
        tax
        rts

; A frames.
wait_frames:
        sta T3
@f:     jsr wait_frame
        dec T3
        bne @f
        rts

; --- The VIC-II's address lines ---------------------------------------------

; A0 to A13 of the VIC-II's fetches, one at a time (#398), in bank 0 and so
; without CIA 2. All eight sprites lie over one cell with a dash, which is one
; raster line high, and the sprite-to-background collision register has a bit
; for each. The RAM they can see is blank but for the bytes under test:
;
;   A6 to A13: sprite n has the pointer VA_PTR with bit n changed, so its data
;   lie at VA_BASE with A(n+6) changed. One of these blocks at a time is solid:
;   only its sprite may collide. The pointers come over D0 to D7, so
;   these lines are tested as well.
;   A0 to A5: all have the pointer VA_PTR, and sprite n lies so that its byte
;   2^n is the one on the dash. One byte at a time is solid. Sprites 6 and 7
;   show bytes 5 and 7, which stay blank.
;
; A line that is stuck, open or exchanged with another one brings a blank byte
; where the solid one should be. W_VLINES gets bit n for a wrong result with
; An changed. That does not name the line: most faults also bring wrong
; pointers, codes or dots of the dash, and so more than one wrong result.
VA_BASE = $2C00         ; no address in the character ROM ($1000 to $1FFF)
VA_PTR  = VA_BASE / 64
VA_CELL = SCREEN + 24 * 40 + 29 ; no text within two columns, nor in row 23

vaddr_test:
        lda W_RAM_ALINES
        ora W_RAM_ALINES+1
        beq @go
        ldx #T_VADDR            ; $0800 may be the zero page here
        jsr set_skip
        jmp cia_tests
@go:    lda #$00
        sta PTR
        ldx #$08
        stx PTR+1
        jsr fill_pages
        ldx #$20
        stx PTR+1
        jsr fill_pages
        lda #'-'
        sta VA_CELL
        ldx #$07
@spr:   txa
        asl
        tay
        lda va_x,x
        sta VIC+$00,y
        lda va_y,x
        sta VIC+$01,y
        lda bits8,x
        eor #VA_PTR
        sta SCREEN+$03F8,x
        dex
        bpl @spr
        lda #$FF
        sta VIC+$15
        ldx #$07                ; A6 to A13
@hi:    lda SCREEN+$03F8,x      ; the block: pointer x 64
        lsr
        sta PTR+1
        lda #$00
        ror
        lsr PTR+1
        ror
        sta PTR
        lda #$FF
        jsr fill_block
        jsr collisions
        cmp bits8,x
        beq @hok
        txa
        clc
        adc #$06
        jsr vline_mark
@hok:   lda #$00
        jsr fill_block
        dex
        bpl @hi
        lda #VA_PTR
        ldx #$07
@ptr:   sta SCREEN+$03F8,x
        dex
        bpl @ptr
        ldx #$05                ; A0 to A5
@lo:    ldy bits8,x
        lda #$FF
        sta VA_BASE,y
        jsr collisions
        cmp bits8,x
        beq @lok
        txa
        jsr vline_mark
@lok:   ldy bits8,x
        lda #$00
        sta VA_BASE,y
        dex
        bpl @lo
        lda #' '
        sta VA_CELL
        jsr vic_init
        ldx #T_VADDR
        lda W_VLINES
        ora W_VLINES+1
        bne @f
        jsr set_pass
        jmp cia_tests
@f:     jsr set_fail
        jmp cia_tests

; The sprites that touch the background in one whole frame, in A. Keeps X, Y.
collisions:
        jsr wait_frame
        lda VIC+$1F             ; clears it
        jsr wait_frame
        lda VIC+$1F
        rts

; Sets bit A of W_VLINES. Keeps X.
vline_mark:
        tay
        cpy #$08
        bcs @hi
        lda bits8,y
        ora W_VLINES
        sta W_VLINES
        rts
@hi:    lda bits8-8,y
        ora W_VLINES+1
        sta W_VLINES+1
        rts

; The dash is in column 29, sprite coordinate 256, on raster line 246, and a
; sprite at Y starts on line Y + 1: byte 3 r + c is there at X = 256 - 8 c and
; Y = 245 - r.
va_x:   .byte 248, 240, 248, 240, 248, 240, 240, 248   ; bytes 1, 2, 4, 8, 16, 32, 5, 7
va_y:   .byte 245, 245, 244, 243, 240, 235, 244, 243

; --- CIAs ------------------------------------------------------------------

; Flags in A: 1 timer A counts, 2 timer A sets its ICR bit, 4 timer B
; counts, 8 timer B sets its ICR bit, $10 both DDRs read back.
.macro CIA_TEST base
        .local ta_ok, ta_u, tb_ok, tb_u, d1, d2, bad, wait1, wait2
        lda #$00
        sta T0
        lda #$7F
        sta base+$0D
        lda base+$0D
        lda #$00
        sta base+$0E
        sta base+$0F
        ; timer A counts
        lda #$FF
        sta base+$04
        sta base+$05
        lda #$11
        sta base+$0E
        lda base+$04
        sta T1
        nop
        nop
        nop
        nop
        lda base+$04
        cmp T1
        beq ta_ok
        lda T0
        ora #$01
        sta T0
ta_ok:  ; timer A underflow
        lda #$00
        sta base+$0E
        lda #$40
        sta base+$04
        lda #$00
        sta base+$05
        lda base+$0D
        lda #$19                ; one-shot, force load, start
        sta base+$0E
        ldx #$28
wait1:  dex
        bne wait1
        lda base+$0D
        and #$01
        beq ta_u
        lda T0
        ora #$02
        sta T0
ta_u:   ; timer B counts
        lda #$FF
        sta base+$06
        sta base+$07
        lda #$11
        sta base+$0F
        lda base+$06
        sta T1
        nop
        nop
        nop
        nop
        lda base+$06
        cmp T1
        beq tb_ok
        lda T0
        ora #$04
        sta T0
tb_ok:  lda #$00
        sta base+$0F
        lda #$40
        sta base+$06
        lda #$00
        sta base+$07
        lda base+$0D
        lda #$19
        sta base+$0F
        ldx #$28
wait2:  dex
        bne wait2
        lda base+$0D
        and #$02
        beq tb_u
        lda T0
        ora #$08
        sta T0
tb_u:   ; data direction registers
        ldx #$01
d1:     lda vic_pats+2,x
        sta base+$02
        cmp base+$02
        bne bad
        sta base+$03
        cmp base+$03
        bne bad
        dex
        bpl d1
        lda T0
        ora #$10
        sta T0
bad:    lda #$00
        sta base+$02
        sta base+$03
        sta base+$0E
        sta base+$0F
        lda base+$0D
        lda T0
.endmacro

cia_tests:
        jsr publish
        bne :+                  ; not the first pass: the results stay
        jsr print
        .byte 2, 0, "TESTING CIAS...", 0
:
        CIA_TEST CIA1
        sta W_CIA1
        ldx #T_CIA1
        jsr flags_status
        CIA_TEST CIA2
        sta W_CIA2
        ldx #T_CIA2
        jsr flags_status
        ; CIA 2 port A as the KERNAL sets it: bank 0, serial bus released
        lda #$07
        sta CIA2
        lda #$3F
        sta CIA2+$02
        jsr tod_test
        jsr irq_test
        jsr nmi_test
        jmp bank_test

; Status X from flags A: pass if all five are set.
flags_status:
        and #$1F
        cmp #$1F
        beq @p
        jmp set_fail
@p:     jmp set_pass

; TOD: set to 1:00:00.0 in both, wait 15 frames (0.3 s), read the tenths.
.macro TOD_SET base
        lda PALF
        beq :+
        lda #$80                ; 50 Hz
:       sta base+$0E
        lda #$00
        sta base+$0F
        lda #$01
        sta base+$0B            ; hours: stops the clock
        lda #$00
        sta base+$0A
        sta base+$09
        sta base+$08            ; tenths: starts it
.endmacro

tod_test:
        TOD_SET CIA1
        TOD_SET CIA2
        lda #15
        jsr wait_frames
        lda CIA1+$0B            ; latches
        lda CIA1+$08            ; releases
        sta W_TOD1
        lda CIA2+$0B
        lda CIA2+$08
        sta W_TOD2
        lda W_TOD1
        ldx #T_TOD1
        jsr tod_status
        lda W_TOD2
        ldx #T_TOD2
tod_status:
        cmp #$01
        bcc @f
        cmp #$06
        bcs @f
        jmp set_pass
@f:     jmp set_fail

; IRQ from CIA 1 timer A ($2000 cycles), for 5 frames: 12 on PAL, 10 on
; NTSC. Passes with IRQ_MIN to IRQ_MAX_PASS of them. A ~IRQ line that is
; held low (a short, a pin not set up, the expansion port) would enter the
; handler again at every RTI and never let this code go on: the handler
; masks IRQs after IRQ_STUCK entries, so the test ends with that count
; and fails.
IRQ_MIN      = 6
IRQ_MAX_PASS = 20
IRQ_STUCK    = 32
irq_test:
        lda #$00
        sta IRQCNT
        sta CIA1+$04
        lda #$20
        sta CIA1+$05
        lda #$11
        sta CIA1+$0E
        lda #$81
        sta CIA1+$0D
        cli
        lda #5
        jsr wait_frames
        sei
        lda #$7F
        sta CIA1+$0D
        lda #$00
        sta CIA1+$0E
        lda CIA1+$0D
        lda IRQCNT
        sta W_IRQS
        ldx #T_IRQ
        cmp #IRQ_MIN
        bcc @f
        cmp #IRQ_MAX_PASS+1
        bcs @f
        jmp set_pass
@f:     jmp set_fail

; NMI from CIA 2 timer A, the same way.
nmi_test:
        lda #$00
        sta NMICNT
        sta CIA2+$04
        lda #$20
        sta CIA2+$05
        lda #$11
        sta CIA2+$0E
        lda #$81
        sta CIA2+$0D
        lda #5
        jsr wait_frames
        lda #$7F
        sta CIA2+$0D
        lda #$00
        sta CIA2+$0E
        lda CIA2+$0D
        lda NMICNT
        sta W_NMIS
        ldx #T_NMI
        cmp #$02
        bcc @f
        jmp set_pass
@f:     jmp set_fail

; --- VIC-II banks ----------------------------------------------------------

; Each bank b gets a screen at +$0800 with one solid character, in row 0
; and column 10 b, a solid sprite 0 (data at +$3040), and a character set at
; +$1000 in RAM. In banks 1 and 3, which have no character ROM, its character
; 1 is solid, and blank in the character ROM, so that a character ROM that
; answers there is noticed (#317). Banks 0 and 2 use the character ROM, and
; the set in RAM under it stays blank, for a U301 that selects RAM there.
; The sprite's data have A12 and A13 = 1 (#398), the screen has both 0. With
; one of them wrong, the sprite comes from +$1040 or +$2040, which are blank in
; RAM and in the character ROM. For every bank, sprite 0 is put over each of
; the four columns;
; the sprite-to-background collision register tells where the VIC-II saw
; the character. W_BANKS+b gets bit p for column 10 p: 1, 2, 4, 8 when
; the bank lines are right.
bank_test:
        lda W_STATUS+T_CIA2
        cmp #ST_PASS
        bne @skip
        lda W_RAM_ALINES        ; $0800 or $1000 may be the zero page here
        ora W_RAM_ALINES+1
        beq @go
@skip:  ldx #T_BANK
        jsr set_skip
        jmp sid_test
@go:    jsr publish
        bne @rep
        jsr print
        .byte 2, 0, "TESTING VIC-II BANKS...", 0
@rep:
        lda #$33                ; writes to $D000 go to RAM
        sta $01
        ldx #$00
@prep:  stx BNK
        txa
        asl
        asl
        asl
        asl
        asl
        asl
        sta T2                  ; the bank's high address byte
        ora #$08
        sta PTR+1
        lda #$00
        sta PTR
        lda #$20
        ldx #$04
        jsr fill_pages
        lda T2                  ; the character set in RAM
        ora #$10
        sta PTR+1
        lda #$00
        ldx #$08
        jsr fill_pages
        lda T2
        ora #$08
        sta PTR+1
        ldx BNK
        ldy times10,x
        lda bank_char,x
        sta (PTR),y
        lda T2
        ora #$0B
        sta PTR+1
        lda #$F8
        sta PTR
        ldy #$00
        lda #BANK_SPRITE
        sta (PTR),y
        lda #$40
        sta PTR
        lda T2
        ora #$20
        sta PTR+1
        lda #$00
        jsr fill_block
        lda T2
        ora #$30
        sta PTR+1
        lda #$FF
        jsr fill_block
        lda BNK
        and #$01
        beq @next
        lda T2
        ora #$10                ; character 1
        sta PTR+1
        lda #$08
        sta PTR
        ldy #$07
        lda #$FF
@glyph: sta (PTR),y
        dey
        bpl @glyph
@next:  ldx BNK
        inx
        cpx #$04
        beq @sprite
        jmp @prep

@sprite:
        lda #$37
        sta $01
        lda #50
        sta VIC+$01
        lda #$01
        sta VIC+$27
        sta VIC+$15
        lda #$24                ; screen +$0800, characters +$1000
        sta VIC+$18
        ldx #$00
@bank:  stx BNK
        lda #$03
        sec
        sbc BNK
        sta T0
        lda CIA2
        and #$FC
        ora T0
        sta CIA2
        lda #$00
        sta T1
        ldy #$00
@pos:   sty POS
        lda spr_xlo,y
        sta VIC+$00
        lda spr_xhi,y
        sta VIC+$10
        lda #2
        jsr wait_frames
        lda VIC+$1F             ; clears it
        jsr wait_frame
        lda VIC+$1F
        and #$01
        beq @none
        ldy POS
        lda bits,y
        ora T1
        sta T1
@none:  ldy POS
        iny
        cpy #$04
        bne @pos
        ldx BNK
        lda T1
        sta W_BANKS,x
        inx
        cpx #$04
        bne @bank
        lda CIA2
        ora #$03
        sta CIA2
        jsr vic_init
        ldx #$03
@chk:   lda W_BANKS,x
        cmp bits,x
        bne @f
        dex
        bpl @chk
        ldx #T_BANK
        jsr set_pass
        jmp sid_test
@f:     ldx #T_BANK
        jsr set_fail
        jmp sid_test

; 64 bytes from PTR with A.
fill_block:
        ldy #63
@b:     sta (PTR),y
        dey
        bpl @b
        rts

BANK_SPRITE = $3040 / 64

; X pages from PTR with A.
fill_pages:
        ldy #$00
@b:     sta (PTR),y
        iny
        bne @b
        inc PTR+1
        dex
        bne @b
        rts

times10: .byte 0, 10, 20, 30
bank_char: .byte $A0, $01, $A0, $01
spr_xlo: .byte 16, 96, 176, 0
spr_xhi: .byte 0, 0, 0, 1
bits:    .byte $01, $02, $04, $08

; --- SID -------------------------------------------------------------------

; The launcher's method (firmware/launcher/launcher.s, sid_test; a copy, as
; the two programs share no source). Without a SID nobody drives the data bus
; in a read, and what is left on it can change from read to read: changing
; values prove nothing (#372). So OSC3 has to follow a pattern. At frequency
; 0 and phase 0 the pulse waveform is all ones for pulse width 0 and all
; zeros for any other: the program sets each value itself, and no timing is
; involved. Then ENV3, which needs the clock, has to be 0 before the gate and
; $FF after it (attack 0, which takes 2.3 ms, and sustain 15).
; Silent: the volume is 0 and voice 3 is off the output. The tone after the
; tests is the one to listen to. Leaves the SID's registers 0, as at reset.
sid_test:
        jsr publish
        jsr sid_clear
        lda #$80                ; voice 3 off the output, volume 0
        sta SID+$18
        lda #$48                ; pulse with the test bit: phase 0
        sta SID+$12
        lda #$40
        sta SID+$12
        lda #$00
        sta T0                  ; right values of OSC3
        ldx #SID_BYTES - 1
@byte:  lda sid_bits,x
        sta T1
        ldy #$08
@bit:   lda #$00
        asl T1
        bcs @width              ; 1: OSC3 has to be $FF, 0: $00
        lda #$0F
@width: sta SID+$11
        lda #$00
        sbc #$00                ; the opposite: $00 for 1, $FF for 0
        eor SID+$1B
        cmp #$FF
        bne @wrong
        inc T0
@wrong: dey
        bne @bit
        dex
        bpl @byte
        lda SID+$1C
        sta W_ENV3_OFF
        lda #$F0
        sta SID+$14
        lda #$41                ; the gate
        sta SID+$12
        lda #2                  ; the first may be a part of a frame
        jsr wait_frames
        lda SID+$1C
        sta W_ENV3
        jsr sid_clear
        lda T0
        sta W_OSC3
        ldx #T_SID
        cmp #8 * SID_BYTES
        bne @f
        lda W_ENV3_OFF
        bne @f
        lda W_ENV3
        cmp #$FF
        bne @f
        jsr set_pass
        jmp port_test
@f:     jsr set_fail
        jmp port_test

; All SID registers to 0, the volume first.
sid_clear:
        ldx #$18
        lda #$00
@c:     sta SID,x
        dex
        bpl @c
        rts

; The values of OSC3, a bit each: no short period, and neither all the same
; nor alternating.
sid_bits: .byte $1A, $6E, $C5, $D3
SID_BYTES = * - sid_bits

; --- Control ports, cassette sense ------------------------------------------

port_test:
        lda #$00
        sta CIA1+$02
        sta CIA1+$03
        lda CIA1
        sta W_PA
        lda CIA1+$01
        sta W_PB
        lda $01
        sta W_PORT01
        ldx #T_PORTS
        lda W_PA
        and W_PB
        cmp #$FF
        bne @f
        jsr set_pass
        jmp show
@f:     jsr set_fail

; --- Results ---------------------------------------------------------------

show:
        jsr publish
        php                     ; Z: the first pass
        jsr tally
        jsr draw
        jsr sprites_on
        plp
        bne @again
        jsr tone
        lda #STATE_DONE
        sta RB_STATE
@again: lda #WAIT_FRAMES
        sta WAIT
        jmp idle

; Counts the errors of this pass, RB_PASSES + 1, from the work block. What
; fails in the first pass too, such as the test of a chip that is not fitted,
; is counted for its test, but is not a new error.
tally:
        lda RB_PASSES
        clc
        adc #$01
        sta PASS
        lda RB_PASSES+1
        adc #$00
        sta PASS+1
        bcc @n
        lda #$FF                ; 65535 passes: stay there
        sta PASS
        sta PASS+1
@n:     lda #$00
        sta NEWERR
        ldx #T_COUNT - 1
@t:     lda W_STATUS,x
        cmp #ST_FAIL
        bne @next
        lda RB_ERR_COUNT,x
        bne @inc
        txa                     ; its first error: keep the pass
        asl
        tay
        lda PASS
        sta RB_ERR_PASS,y
        lda PASS+1
        sta RB_ERR_PASS+1,y
@inc:   inc RB_ERR_COUNT,x
        bne @was
        dec RB_ERR_COUNT,x
@was:   lda RB_STATUS,x
        cmp #ST_FAIL
        beq @next
        inc NEWERR
@next:  dex
        bpl @t
        lda NEWERR
        beq @done
        inc RB_ERR_PASSES
        bne :+
        inc RB_ERR_PASSES+1
:       lda PASS
        sta RB_ERR_LAST
        lda PASS+1
        sta RB_ERR_LAST+1
        lda RB_ERR_FIRST
        ora RB_ERR_FIRST+1
        bne @done
        lda PASS
        sta RB_ERR_FIRST
        lda PASS+1
        sta RB_ERR_FIRST+1
        ldx #RB_RUN_SIZE - 1    ; all the details of that pass
@c:     lda W_BASE,x
        sta RB_ERR_BLOCK,x
        dex
        bpl @c
@done:  ldx #$04                ; the RAM test may have hit it, if it found
@head:  lda INFO_ID,x           ; a bad address line
        sta RB_MAGIC,x
        dex
        bpl @head
        lda PASS
        sta RB_PASSES
        lda PASS+1
        sta RB_PASSES+1
        rts

; The results of the first pass and the counters.
draw:
        jsr clear_screen
        jsr print
        .byte 0, 0, "COMPACT 64 BRING-UP ROM 1", 0
        jsr print
        .byte 1, 33, "ER PASS", 0
        ldx #$00
@row:   stx SEL                 ; row index into the table
        lda row_label_lo,x
        sta PTR2
        lda row_label_hi,x
        sta PTR2+1
        txa
        clc
        adc #$02
        tax
        ldy #$00
        jsr gotoxy
        jsr puts_ptr2
        lda SEL
        clc
        adc #$02
        tax
        ldy #18
        jsr gotoxy
        ldx SEL
        lda row_test,x
        tax
        lda RB_STATUS,x
        jsr print_status
        lda #' '
        jsr putc
        lda #$0F
        sta COLOUR
        ldx SEL
        lda row_detail_lo,x
        sta PTR2
        lda row_detail_hi,x
        sta PTR2+1
        jsr call_ptr2
        jsr draw_errors
        ldx SEL
        inx
        cpx #ROWS
        bne @row
        jsr colour_bars
        jsr print
        .byte 22, 0, "PASSES ", 0
        lda RB_PASSES
        ldx RB_PASSES+1
        ldy #DIGITS_5
        jsr print_num
        jsr text
        .byte ", WITH NEW ERRORS ", 0
        lda RB_ERR_PASSES
        ora RB_ERR_PASSES+1
        beq @good
        lda #$02
        sta COLOUR
@good:  lda RB_ERR_PASSES
        ldx RB_ERR_PASSES+1
        ldy #DIGITS_5
        jsr print_num
        lda #$0F
        sta COLOUR
        jsr print
        .byte 23, 0, "FIRE ON PORT 2: SCOPE LOOPS", 0
        rts

; At the end of row SEL: how often its test failed, up to 99, and in which
; pass first, up to 9999. Nothing for 0.
draw_errors:
        ldx SEL
        lda row_test,x
        tax
        lda RB_ERR_COUNT,x
        beq @o
        pha
        txa
        pha
        lda SEL
        clc
        adc #$02
        tax
        ldy #33
        jsr gotoxy
        lda #$02
        sta COLOUR
        pla
        sta T3
        pla
        cmp #100
        bcc :+
        lda #99
:       ldx #$00
        ldy #DIGITS_2
        jsr print_num
        lda #' '
        jsr putc
        lda T3
        asl
        tay
        ldx RB_ERR_PASS+1,y
        lda RB_ERR_PASS,y
        cpx #>10000
        bcc @p
        bne @max
        cmp #<10000
        bcc @p
@max:   lda #<9999
        ldx #>9999
@p:     ldy #DIGITS_4
        jsr print_num
        lda #$0F
        sta COLOUR
@o:     rts

call_ptr2:
        jmp (PTR2)

; Rows of the result screen: test, label, detail routine.
ROWS = 19

row_test:
        .byte T_ZP, T_RAM, T_COLOR, T_KERNAL, T_CHAR, T_BASIC, T_VIC, T_RASTER
        .byte T_BANK, T_CIA1, T_CIA2, T_IRQ, T_NMI, T_TOD1, T_TOD2, T_SID
        .byte T_PORTS, T_CASS, T_VADDR
row_label_lo:
        .lobytes l_zp, l_ram, l_col, l_kernal, l_char, l_basic, l_vic, l_raster
        .lobytes l_bank, l_cia1, l_cia2, l_irq, l_nmi, l_tod1, l_tod2, l_sid
        .lobytes l_ports, l_cass, l_vaddr
row_label_hi:
        .hibytes l_zp, l_ram, l_col, l_kernal, l_char, l_basic, l_vic, l_raster
        .hibytes l_bank, l_cia1, l_cia2, l_irq, l_nmi, l_tod1, l_tod2, l_sid
        .hibytes l_ports, l_cass, l_vaddr
row_detail_lo:
        .lobytes d_zp, d_ram, d_col, d_kernal, d_char, d_basic, d_vic, d_raster
        .lobytes d_bank, d_cia1, d_cia2, d_irq, d_nmi, d_tod1, d_tod2, d_sid
        .lobytes d_ports, d_cass, d_vaddr
row_detail_hi:
        .hibytes d_zp, d_ram, d_col, d_kernal, d_char, d_basic, d_vic, d_raster
        .hibytes d_bank, d_cia1, d_cia2, d_irq, d_nmi, d_tod1, d_tod2, d_sid
        .hibytes d_ports, d_cass, d_vaddr

l_zp:     .byte "ZERO PAGE, STACK", 0
l_ram:    .byte "RAM", 0
l_col:    .byte "COLOUR RAM", 0
l_kernal: .byte "THIS ROM", 0
l_char:   .byte "CHARACTER ROM", 0
l_basic:  .byte "BASIC ROM SUM", 0
l_vic:    .byte "VIC-II REGISTERS", 0
l_raster: .byte "RASTER LINES", 0
l_bank:   .byte "VIC-II BANKS", 0
l_cia1:   .byte "CIA 1", 0
l_cia2:   .byte "CIA 2", 0
l_irq:    .byte "IRQ FROM CIA 1", 0
l_nmi:    .byte "NMI FROM CIA 2", 0
l_tod1:   .byte "CIA 1 TOD", 0
l_tod2:   .byte "CIA 2 TOD", 0
l_sid:    .byte "SID", 0
l_ports:  .byte "CONTROL PORTS", 0
l_cass:   .byte "CASSETTE KEYS", 0
l_vaddr:  .byte "VIC-II ADDRESS", 0

d_zp:     lda RB_ZP_RETRY         ; an NMI during the test, or RAM that fails at times
          beq @o
          jsr text
          .byte "2ND TRY", 0
@o:       rts
d_ram:    lda RB_RAM_ALINES       ; an address line: no byte was tested
          ora RB_RAM_ALINES+1
          beq @e
          jsr text
          .byte "LINE ", 0
          lda RB_RAM_ALINES
          ldx RB_RAM_ALINES+1
          jmp print_word
@e:       lda RB_RAM_ERRS
          beq @o
          lda RB_RAM_ADDR
          ldx RB_RAM_ADDR+1
          jsr print_word
          lda #' '
          jsr putc
          lda RB_RAM_BITS
          jmp print_hex8
@o:       rts
d_col:    lda RB_COL_ERRS
          beq @o
          lda RB_COL_ADDR
          ldx RB_COL_ADDR+1
          jsr print_word
          lda #' '
          jsr putc
          lda RB_COL_BITS
          jmp print_hex8
@o:       rts
d_kernal: lda RB_KSUM
          ldx RB_KSUM+1
          jmp print_word
d_char:   lda RB_CSUM
          ldx RB_CSUM+1
          jmp print_word
d_basic:  lda RB_BSUM
          ldx RB_BSUM+1
          jmp print_word
d_vic:    lda RB_STATUS+T_VIC
          cmp #ST_FAIL
          bne @o
          lda RB_VIC_REG
          jsr print_hex8
          lda #' '
          jsr putc
          lda RB_VIC_BITS
          jmp print_hex8
@o:       rts
d_raster: lda RB_LINES
          ldx RB_LINES+1
          ldy #DIGITS_3
          jsr print_num
          lda RB_STATUS+T_RASTER
          cmp #ST_PASS
          bne @o
          lda #' '
          jsr putc
          lda RB_LINES          ; not PALF, which belongs to this pass
          cmp #<312
          bne @n
          jsr text
          .byte "PAL", 0
          rts
@n:       jsr text
          .byte "NTSC", 0
@o:       rts
d_bank:   ldx #$00
@b:       txa
          pha
          lda RB_BANKS,x
          jsr hex_digit
          pla
          tax
          inx
          cpx #$04
          bne @b
          rts
d_cia1:   lda RB_CIA1
          jmp print_hex8
d_cia2:   lda RB_CIA2
          jmp print_hex8
d_irq:    lda RB_IRQS
          jmp print_hex8
d_nmi:    lda RB_NMIS
          jmp print_hex8
d_tod1:   lda RB_TOD1
          jmp print_hex8
d_tod2:   lda RB_TOD2
          jmp print_hex8
d_sid:    lda RB_OSC3
          jsr print_hex8
          lda #' '
          jsr putc
          lda RB_ENV3_OFF
          jsr print_hex8
          lda #' '
          jsr putc
          lda RB_ENV3
          jmp print_hex8
d_ports:  lda RB_PA
          jsr print_hex8
          lda #' '
          jsr putc
          lda RB_PB
          jmp print_hex8
d_cass:   lda RB_PORT01
          and #$10
          beq @p
          jsr text
          .byte "RELEASED", 0
          rts
@p:       jsr text
          .byte "PRESSED", 0
          rts

d_vaddr:  lda RB_VLINES
          ora RB_VLINES+1
          beq @o
          jsr text
          .byte "LINE ", 0
          lda RB_VLINES
          ldx RB_VLINES+1
          jmp print_word
@o:       rts

; The 16 colours in row 21, two cells each.
colour_bars:
        ldx #21
        ldy #4
        jsr gotoxy
        ldx #$00
@c:     stx COLOUR
        lda #$A0
        jsr putc
        lda #$A0
        jsr putc
        ldx COLOUR
        inx
        cpx #$10
        bne @c
        lda #$0F
        sta COLOUR
        rts

; Eight solid sprites on the bottom text row (24; the border hides the
; rest of them), in colours 1 to 8, below the menu hint on row 23.
sprites_on:
        ldy #63
        lda #$FF
@d:     sta $0340,y
        dey
        bpl @d
        ldx #$07
@s:     lda #13
        sta SCREEN+$03F8,x
        txa
        clc
        adc #$01
        sta VIC+$27,x
        txa
        asl
        tay
        lda spr8_x,x
        sta VIC+$00,y
        lda #242                ; lines 243 to 250 visible
        sta VIC+$01,y
        dex
        bpl @s
        lda #$00
        sta VIC+$10
        lda #$FF
        sta VIC+$15
        rts
spr8_x: .byte 32, 64, 96, 128, 160, 192, 224, 248

; A 440 Hz triangle for 0.3 s on voice 1.
tone:
        lda PALF
        beq @n
        lda #$45
        ldx #$1D
        bne @f
@n:     lda #$32
        ldx #$1C
@f:     sta SID+$00
        stx SID+$01
        lda #$09
        sta SID+$05
        lda #$00
        sta SID+$06
        lda #$0F
        sta SID+$18
        lda #$11
        sta SID+$04
        lda #15
        jsr wait_frames
        lda #$10
        sta SID+$04
        rts

; --- Between two passes, and the menu of scope loops -------------------------

; The picture stands still for WAIT_FRAMES. It stays so, without tests, while
; the cassette sense line is low (PLAY, or a wire from contact F-6 to A-1 of
; the cassette port; it is the 6510's own port, so no CIA is needed), or while
; RB_HOLD is not 0.
WAIT_FRAMES = 50
idle:
        jsr wait_frame
        lda RB_STATUS+T_CIA1
        cmp #ST_PASS
        bne @nojoy              ; no CIA 1: no joystick
        lda CIA1
        and #$10
        beq menu
@nojoy: lda $01
        and #$10
        beq @hold
        lda RB_HOLD
        bne @hold
        jsr print
        .byte 1, 0, "REPEATING, PLAY HOLDS", 0
        dec WAIT
        bne idle
        jmp repeat
@hold:  jsr print
        .byte 1, 0, "HOLDING              ", 0
        jmp idle

menu:
        jsr clear_screen
        lda #$00
        sta VIC+$15
        jsr print
        .byte 0, 0, "SCOPE LOOPS: UP, DOWN, FIRE", 0
        ldx #$00
@n:     stx SEL
        lda loop_name_lo,x
        sta PTR2
        lda loop_name_hi,x
        sta PTR2+1
        txa
        clc
        adc #$02
        tax
        ldy #$02
        jsr gotoxy
        jsr puts_ptr2
        ldx SEL
        inx
        cpx #NLOOPS
        bne @n
        lda #$01
        sta SEL
@rel:   lda CIA1                ; fire released first
        and #$10
        beq @rel
@draw:  ldx #$01
@m:     txa
        pha
        clc
        adc #$01
        tax
        ldy #$00
        jsr gotoxy
        pla
        tax
        lda #' '
        cpx SEL
        bne @sp
        lda #'>'
@sp:    jsr putc
        inx
        cpx #NLOOPS + 1
        bne @m
@in:    lda CIA1
        tax
        and #$10
        beq @go
        txa
        and #$01
        bne @down
        lda SEL
        cmp #$02
        bcc @in
        dec SEL
        jmp @moved
@down:  txa
        and #$02
        bne @in
        lda SEL
        cmp #NLOOPS
        bcs @in
        inc SEL
@moved: lda #8
        jsr wait_frames
        jmp @draw
@go:    jsr print
        .byte 23, 0, "LOOP RUNNING, RESET TO END", 0
        ldx SEL
        jmp run_loop

loop_name_lo:
        .lobytes n1, n2, n3, n4, n5, n6, n7, n8, n9, n10, n11, n12, n13, n14
loop_name_hi:
        .hibytes n1, n2, n3, n4, n5, n6, n7, n8, n9, n10, n11, n12, n13, n14
n1:  .byte "1 BANK SWITCH, $DD00", 0
n2:  .byte "2 COLOUR RAM READ", 0
n3:  .byte "3 COLOUR RAM WRITE", 0
n4:  .byte "4 RAM READ $C000", 0
n5:  .byte "5 RAM WRITE $C000", 0
n6:  .byte "6 THIS ROM READ $E000", 0
n7:  .byte "7 BASIC ROM READ $A000", 0
n8:  .byte "8 CHARACTER ROM READ", 0
n9:  .byte "9 CIA 1 READ $DC04", 0
n10: .byte "10 CIA 2 READ $DD04", 0
n11: .byte "11 SID READ $D41B", 0
n12: .byte "12 VIC-II READ $D012", 0
n13: .byte "13 CASSETTE MOTOR, 25 HZ", 0
n14: .byte "14 SID TONE", 0

; --- Scope loops: no RAM, so that they also run before its test ------------

; X = loop number, 1 to NLOOPS.
run_loop:
        cpx #1
        bne :+
        jmp loop1
:       cpx #2
        bne :+
        jmp loop2
:       cpx #3
        bne :+
        jmp loop3
:       cpx #4
        bne :+
        jmp loop4
:       cpx #5
        bne :+
        jmp loop5
:       cpx #6
        bne :+
        jmp loop6
:       cpx #7
        bne :+
        jmp loop7
:       cpx #8
        bne :+
        jmp loop8
:       cpx #9
        bne :+
        jmp loop9
:       cpx #10
        bne :+
        jmp loop10
:       cpx #11
        bne :+
        jmp loop11
:       cpx #12
        bne :+
        jmp loop12
:       cpx #13
        bne :+
        jmp loop13
:       jmp loop14

loop1:  lda #$3F                ; bank 0 and bank 1 in turn: ~VA14 toggles
        sta CIA2+$02
@l:     lda #$07
        sta CIA2
        lda #$06
        sta CIA2
        jmp @l
loop2:  lda COLRAM
        jmp loop2
loop3:  sta COLRAM
        jmp loop3
loop4:  lda $C000
        jmp loop4
loop5:  sta $C000
        jmp loop5
loop6:  lda $E000
        jmp loop6
loop7:  lda $A000
        jmp loop7
loop8:  lda #$33
        sta $01
@l:     lda $D000
        jmp @l
loop9:  lda CIA1+$04
        jmp loop9
loop10: lda CIA2+$04
        jmp loop10
loop11: lda #$FF                ; voice 3 on noise, silent: the data changes
        sta SID+$0E
        sta SID+$0F
        lda #$80
        sta SID+$12
@l:     lda SID+$1B
        jmp @l
loop12: lda VIC+$12
        jmp loop12
loop13: lda $01                 ; motor bit, low = on, every 20 ms
        eor #$20
        sta $01
        jsr_free_delay
        jmp loop13
loop14: lda #$45                ; 440 Hz on PAL (457 Hz on NTSC)
        sta SID+$00
        lda #$1D
        sta SID+$01
        lda #$00
        sta SID+$05
        lda #$F0
        sta SID+$06
        lda #$0F
        sta SID+$18
        lda #$11
        sta SID+$04
@l:     jmp @l

; --- Text ------------------------------------------------------------------

; Screen at $0400 to spaces, colour RAM to light grey.
clear_screen:
        lda #$04
        sta PTR+1
        lda #$00
        sta PTR
        lda #' '
        ldx #$04
        jsr fill_pages
        lda #$D8
        sta PTR+1
        lda #$0F
        ldx #$04
        jsr fill_pages
        lda #$0F
        sta COLOUR
        rts

; X = row, Y = column.
gotoxy:
        tya
        clc
        adc row_lo,x
        sta SCR
        sta CPTR
        lda row_hi,x
        adc #$00
        sta SCR+1
        clc
        adc #(>COLRAM - >SCREEN)
        sta CPTR+1
        rts

; A at the cursor, in COLOUR. Keeps X.
putc:
        ldy #$00
        sta (SCR),y
        lda COLOUR
        sta (CPTR),y
        inc SCR
        inc CPTR
        bne @o
        inc SCR+1
        inc CPTR+1
@o:     rts

; JSR print, then .byte row, column, "text", 0.
print:
        pla
        sta STRP
        pla
        sta STRP+1
        jsr str_byte
        pha
        jsr str_byte
        tay
        pla
        tax
        jsr gotoxy
        jmp text_loop
; JSR text, then .byte "text", 0: at the cursor.
text:
        pla
        sta STRP
        pla
        sta STRP+1
text_loop:
        jsr str_byte
        beq @end
        jsr putc
        jmp text_loop
@end:   lda STRP+1
        pha
        lda STRP
        pha
        rts
str_byte:
        inc STRP
        bne :+
        inc STRP+1
:       ldy #$00
        lda (STRP),y
        rts

; The string at PTR2.
puts_ptr2:
        lda #$00
        sta T2
@c:     ldy T2
        lda (PTR2),y
        beq @o
        jsr putc
        inc T2
        bne @c
@o:     rts

print_word:                     ; A low, X high
        pha
        txa
        jsr print_hex8
        pla
print_hex8:
        pha
        lsr
        lsr
        lsr
        lsr
        jsr hex_digit
        pla
        and #$0F
hex_digit:
        tax
        lda hex_chars,x
        jmp putc

; A low, X high, in decimal with leading zeros; Y = DIGITS_n for n digits.
print_num:
        sta SUM
        stx SUM+1
@d:     ldx #$00
@s:     lda SUM
        sec
        sbc tens_lo,y
        sta T0
        lda SUM+1
        sbc tens_hi,y
        bcc @o
        sta SUM+1
        lda T0
        sta SUM
        inx
        bne @s
@o:     sty T0
        txa
        jsr hex_digit
        ldy T0
        iny
        cpy #$05
        bne @d
        rts
tens_lo:  .lobytes 10000, 1000, 100, 10, 1
tens_hi:  .hibytes 10000, 1000, 100, 10, 1
DIGITS_5 = 0
DIGITS_4 = 1
DIGITS_3 = 2
DIGITS_2 = 3

; A = status: PASS in green, FAIL in red, SKIP in yellow, ---- otherwise.
print_status:
        cmp #$04
        bcc :+
        lda #$00
:       tax
        lda status_colour,x
        sta COLOUR
        txa
        asl
        asl
        tax
        ldy #$04
@c:     txa
        pha
        tya
        pha
        lda status_text,x
        jsr putc
        pla
        tay
        pla
        tax
        inx
        dey
        bne @c
        lda #$0F
        sta COLOUR
        rts

status_text:   .byte "----PASSFAILSKIP"
status_colour: .byte $0F, $05, $02, $07
hex_chars:     .byte "0123456789ABCDEF"

row_lo:
        .repeat 25, r
        .byte <(SCREEN + r * 40)
        .endrepeat
row_hi:
        .repeat 25, r
        .byte >(SCREEN + r * 40)
        .endrepeat

; --- Interrupts ------------------------------------------------------------

irq:    pha
        inc IRQCNT
        lda IRQCNT
        cmp #IRQ_STUCK
        bcc @ok
        txa                     ; too many: RTI returns with I set
        pha
        tsx                     ; $0101,x: X, $0102,x: A, $0103,x: P
        lda $0103,x
        ora #$04
        sta $0103,x
        pla
        tax
@ok:    lda CIA1+$0D
        pla
        rti

nmi:    pha
        inc NMICNT
        lda CIA2+$0D
        pla
        rti

; --- Tables ----------------------------------------------------------------

; $D000 to $D02E at reset: sprites off, text mode, 25 rows, 40 columns,
; screen at $0400, characters at $1000 (the character ROM), no
; interrupts, light blue border on blue.
vic_tab:
        .byte 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0    ; $D000
        .byte $00, $1B, $00, $00, $00, $00, $08, $00            ; $D010
        .byte $14, $0F, $00, $00, $00, $00, $00, $00            ; $D018
        .byte $0E, $06, $00, $00, $00, $00, $00                 ; $D020
        .byte $00, $00, $00, $00, $00, $00, $00, $00            ; $D027
VIC_TAB_LEN = * - vic_tab

; ---------------------------------------------------------------------------
.segment "RAMCODE"

; Runs at $C000 with the ROMs and I/O off ($01 = $34).
ram_range_ram:
        lda #$34
        sta $01
        RAM_BODY
        lda #$37
        sta $01
        rts

; ---------------------------------------------------------------------------
.segment "INFO"

; $FFF0: ID, version, then the checksums that build.py fills in.
INFO_ID:
        .byte "BRUP"
        .byte RB_VERSION_2
        .byte 0
INFO_KSUM:
        .word 0                 ; $FFF6: checksum of $E000 to $FFF5
INFO_CSUM:
        .word 0                 ; $FFF8: checksum of the character ROM

.segment "VECTORS"
        .word nmi, reset, irq
