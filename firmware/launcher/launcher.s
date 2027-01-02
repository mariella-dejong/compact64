; SPDX-License-Identifier: Apache-2.0
; SPDX-FileCopyrightText: 2026 Compact 64 contributors
;
; The Compact 64 launcher (#97): a C64 program that shows the SD card's
; folders and images, and the files in an image, and asks the supervisor
; to run one. It knows nothing about the card: it sends requests through a
; mailbox in its own RAM (mailbox.inc), and the supervisor answers with
; one page of entries at a time. See README.md.
;
; Written for this project. It uses only the documented KERNAL entry
; points CHROUT, GETIN and RDTIM, the screen editor's HIBASE ($0288) and
; COLOR ($0286), and the colour RAM. It times with the jiffy clock, which
; ticks 60 times a second on PAL and NTSC machines alike, so it runs the
; same on both. Zero page: only $FB to $FE, which are free for programs.
;
; At its start it also tests the SID (#50), silently, and leaves the result
; in the mailbox for the supervisor, which cannot read the SID itself.

        .include "mailbox.inc"

CHROUT  = $FFD2
GETIN   = $FFE4
RDTIM   = $FFDE
HIBASE  = $0288                 ; page of the screen memory
COLOR   = $0286                 ; text colour
COLRAM  = $D800                 ; colour RAM, always here
SID     = $D400
SID_PWHI3 = SID+$11             ; voice 3: pulse width, high nibble
SID_CTRL3 = SID+$12             ; ... waveform, test bit, gate
SID_SR3   = SID+$14             ; ... sustain and release
SID_VOL   = SID+$18             ; volume; bit 7 takes voice 3 off the output
SID_OSC3  = SID+$1B             ; the upper 8 bits of voice 3's waveform
SID_ENV3  = SID+$1C             ; voice 3's envelope

ptr     = $FB                   ; screen pointer
src     = $FD                   ; mailbox pointer

ROWS    = 25
COLS    = 40
ROW_TITLE  = 0
ROW_FIRST  = 2                  ; the first entry row
ROW_STATUS = 23
ROW_HELP   = 24
COL_KIND   = 30
COL_SIZE   = 34

TIMEOUT = 300                   ; jiffies (1/60 s on PAL and NTSC): 5 s

; PETSCII keys
K_STOP  = $03
K_RET   = $0D
K_DOWN  = $11
K_HOME  = $13
K_RIGHT = $1D
K_L     = $4C
K_BACK  = $5F                   ; the left arrow key
K_F1    = $85
K_UP    = $91
K_LEFT  = $9D

        .segment "LOADADDR"
        .word   LAUNCHER_LOAD

        .segment "CODE"

start:  tsx
        stx     saved_sp
        lda     #$8E            ; upper case and graphics
        jsr     CHROUT
        lda     #$08            ; no case switch with Shift and C=
        jsr     CHROUT
        lda     #$93            ; clear the screen
        jsr     CHROUT
        ; Colour RAM in the text colour: some KERNALs clear it to the
        ; background colour, which would hide what goes to the screen.
        lda     COLOR
        ldx     #0
@col:   sta     COLRAM,x
        sta     COLRAM+$100,x
        sta     COLRAM+$200,x
        sta     COLRAM+$2E8,x
        inx
        bne     @col
        ldx     #3
@magic: lda     magic,x
        sta     REQ_MAGIC,x
        dex
        bpl     @magic
        lda     #MB_VERSION
        sta     REQ_VERSION
        lda     #0
        sta     count
        sta     cursor
        sta     first
        sta     first+1
        sta     total
        sta     total+1
        ; The first number is this plus one. It must differ from RSP_SEQ, or
        ; an old answer would pass for the new one, and from REQ_SEQ, or the
        ; supervisor would see no change (a start with SYS after QUIT).
        ldx     RSP_SEQ
        inx
        cpx     REQ_SEQ
        beq     @seq            ; start from REQ_SEQ: one past it
        dex
@seq:   stx     seq
        jsr     draw_help
        jsr     sid_test        ; before the first request, which brings the result along
        ; Where the supervisor was: the page with its selection.
        lda     #$FF
        sta     want
        lda     #CMD_LIST
        ldx     #$FF
        ldy     #$FF
        jsr     request

; ---- Keys ------------------------------------------------------------------------

loop:   lda     waiting
        beq     @key
        ; The last request timed out. Its answer may still come, and the page
        ; in the mailbox may change at any time until then, so nothing is
        ; read from it: only F1 and RUN/STOP work.
        lda     RSP_SEQ
        cmp     seq
        bne     @key
        jsr     show_answer
@key:   jsr     GETIN
        beq     loop
        ldx     waiting
        beq     @any
        cmp     #K_F1
        beq     @any
        cmp     #K_STOP
        bne     loop
@any:   ldx     #KEYS-1
@find:  cmp     keys,x
        beq     @found
        dex
        bpl     @find
        bmi     loop            ; not one of ours
@found: lda     handlers_hi,x   ; RTS jumps to the handler
        pha
        lda     handlers_lo,x
        pha
        rts

key_down:
        ldx     cursor
        inx
        cpx     count
        bcs     @next
        jsr     move_cursor
        jmp     loop
@next:  lda     #0              ; to the top of the next page
        sta     want
        jsr     next_page
        jmp     loop

key_up: ldx     cursor
        beq     @prev
        dex
        jsr     move_cursor
        jmp     loop
@prev:  lda     #PAGE_ENTRIES-1 ; to the bottom of the previous page
        sta     want
        jsr     prev_page
        jmp     loop

key_right:
        lda     cursor
        sta     want
        jsr     next_page
        jmp     loop

key_left:
        lda     cursor
        sta     want
        jsr     prev_page
        jmp     loop

key_home:
        lda     #0
        sta     want
        tax
        tay
        lda     #CMD_LIST
        jsr     request
        jmp     loop

key_f1: lda     cursor          ; the same page again (also after an error)
        sta     want
        lda     #CMD_LIST
        ldx     first
        ldy     first+1
        jsr     request
        jmp     loop

key_back:
        lda     #$FF
        sta     want
        lda     #CMD_BACK
        ldx     #0
        ldy     #0
        jsr     request
        jmp     loop

key_return:
        jsr     entry_kind
        bcs     @done           ; nothing on this page
        cmp     #KIND_DIR
        beq     @open
        cmp     #KIND_D64
        beq     @open
        cmp     #KIND_T64
        beq     @open
        lda     #CMD_RUN
        bne     @send
@open:  lda     #$FF
        sta     want
        lda     #CMD_OPEN
@send:  jsr     request_entry
@done:  jmp     loop

key_load:
        jsr     entry_kind
        bcs     @done
        cmp     #KIND_DIR       ; folders and images cannot be loaded as one file
        beq     @done
        cmp     #KIND_D64
        beq     @done
        cmp     #KIND_T64
        beq     @done
        lda     #CMD_LOAD
        jsr     request_entry
@done:  jmp     loop

; Leaves through RTS to whoever called the launcher (BASIC's SYS), from
; any depth.
quit:   lda     #CMD_QUIT
        sta     REQ_CMD
        lda     #0
        sta     REQ_ARG
        sta     REQ_ARG+1
        inc     seq
        lda     seq
        sta     REQ_SEQ
        lda     #0
        ldx     #3
@clr:   sta     REQ_MAGIC,x
        dex
        bpl     @clr
        lda     #$93
        jsr     CHROUT
        lda     #$09            ; case switch allowed again
        jsr     CHROUT
        ldx     saved_sp
        txs
        rts

; ---- Paging ----------------------------------------------------------------------

; The page after this one, if there is one: LIST first + count.
next_page:
        clc
        lda     first
        adc     count
        tax
        lda     first+1
        adc     #0
        tay
        cpy     total+1
        bne     @cmp
        cpx     total
@cmp:   bcs     @none           ; first + count >= total
        lda     #CMD_LIST
        jmp     request
@none:  rts

; The page before this one: LIST max(first - PAGE_ENTRIES, 0).
prev_page:
        lda     first
        ora     first+1
        beq     @none
        sec
        lda     first
        sbc     #PAGE_ENTRIES
        tax
        lda     first+1
        sbc     #0
        tay
        bcs     @go
        ldx     #0
        ldy     #0
@go:    lda     #CMD_LIST
        jmp     request
@none:  rts

; ---- Requests --------------------------------------------------------------------

; Command A for the entry under the cursor.
request_entry:
        pha
        clc
        lda     first
        adc     cursor
        tax
        lda     first+1
        adc     #0
        tay
        pla
; Sends command A with argument Y:X, then waits for the answer and shows
; it. The request is complete before REQ_SEQ changes.
request:
        sta     REQ_CMD
        sta     last_cmd
        stx     REQ_ARG
        sty     REQ_ARG+1
        inc     seq
        lda     seq
        sta     REQ_SEQ
        lda     #1
        sta     waiting
        ldx     #<msg_wait
        ldy     #>msg_wait
        lda     last_cmd
        cmp     #CMD_RUN
        beq     @loading
        cmp     #CMD_LOAD
        bne     @show
@loading:
        ldx     #<msg_loading
        ldy     #>msg_loading
@show:  jsr     status_text
        jsr     RDTIM
        sta     t0
        stx     t0+1
@wait:  lda     RSP_SEQ
        cmp     seq
        beq     @answer
        jsr     GETIN
        cmp     #K_STOP
        bne     @time
        jmp     quit
@time:  jsr     RDTIM           ; A: low byte, X: middle byte
        sec
        sbc     t0
        sta     tmp
        txa
        sbc     t0+1
        cmp     #>TIMEOUT       ; elapsed >= TIMEOUT (high byte, then low)
        bcc     @wait
        bne     @late
        lda     tmp
        cmp     #<TIMEOUT
        bcc     @wait
@late:  ldx     #<msg_late
        ldy     #>msg_late
        jmp     status_text
@answer:
        ; fall through
; Shows the answer in the mailbox, whose RSP_SEQ is that of the last request.
show_answer:
        lda     #0
        sta     waiting
        lda     RSP_STATUS
        beq     @ok
        ; An error: the page stays as it is, the text goes on the status line.
        lda     #<RSP_TEXT
        sta     src
        lda     #>RSP_TEXT
        sta     src+1
        ldx     #ROW_STATUS
        jsr     row_ptr
        jsr     clear_row
        ldy     #0
@err:   lda     (src),y
        jsr     petscii_to_screen
        sta     (ptr),y
        iny
        cpy     #TEXT_LEN
        bne     @err
        rts
@ok:    lda     RSP_TOTAL
        sta     total
        lda     RSP_TOTAL+1
        sta     total+1
        lda     RSP_FIRST
        sta     first
        lda     RSP_FIRST+1
        sta     first+1
        lda     RSP_COUNT
        cmp     #PAGE_ENTRIES+1
        bcc     @count
        lda     #PAGE_ENTRIES
@count: sta     count
        ; The cursor: `want` on this page, or the supervisor's selection.
        lda     want
        cmp     #$FF
        bne     @clamp
        sec
        lda     RSP_SELECT
        sbc     first
        tax
        lda     RSP_SELECT+1
        sbc     first+1
        bne     @top            ; not on this page
        txa
@clamp: cmp     count
        bcc     @set
        ldx     count
        beq     @top
        dex
        txa
        jmp     @set
@top:   lda     #0
@set:   sta     cursor
        jmp     draw_page

; ---- Drawing ---------------------------------------------------------------------

; The whole page: title, entries, status line.
draw_page:
        ldx     #ROW_TITLE
        jsr     row_ptr
        jsr     clear_row
        lda     #<RSP_TEXT
        sta     src
        lda     #>RSP_TEXT
        sta     src+1
        ldy     #0
@title: lda     (src),y
        jsr     petscii_to_screen
        sta     (ptr),y
        iny
        cpy     #TEXT_LEN
        bne     @title
        ldx     #0
@rows:  stx     row_i
        jsr     draw_entry
        ldx     row_i
        inx
        cpx     #PAGE_ENTRIES
        bne     @rows
        jmp     draw_status

; Moves the cursor to entry X of the page.
move_cursor:
        lda     cursor
        stx     cursor
        tax
        jsr     draw_entry      ; the old row, now plain
        ldx     cursor
        jmp     draw_entry

; Entry X of the page on its row, reversed under the cursor; a blank row
; past the end of the page.
draw_entry:
        stx     row_i
        txa
        clc
        adc     #ROW_FIRST
        tax
        jsr     row_ptr
        jsr     clear_row
        ldx     row_i
        cpx     count
        bcc     @entry
        txa
        bne     @done
        lda     count           ; an empty page: say so on the first row
        bne     @done
        ldx     #<msg_empty
        ldy     #>msg_empty
        jmp     put_text
@done:  rts
@entry: jsr     entry_ptr
        ; The name, columns 1 to 28.
        ldx     #0
@name:  txa
        clc
        adc     #E_NAME
        tay
        lda     (src),y
        jsr     petscii_to_screen
        pha
        txa
        tay
        iny
        pla
        sta     (ptr),y
        inx
        cpx     #NAME_LEN
        bne     @name
        ; The kind, columns 30 to 32.
        ldy     #E_KIND
        lda     (src),y
        cmp     #KIND_OTHER+1
        bcc     @kind
        lda     #KIND_OTHER
@kind:  sta     tmp
        asl     a
        adc     tmp             ; 3 characters per kind
        tax
        ldy     #COL_KIND
@k:     lda     kinds,x
        jsr     petscii_to_screen
        sta     (ptr),y
        inx
        iny
        cpy     #COL_KIND+3
        bne     @k
        ; The size in blocks, right-aligned in columns 34 to 38.
        ldy     #E_SIZE
        lda     (src),y
        sta     num
        iny
        lda     (src),y
        sta     num+1
        and     num
        cmp     #$FF
        beq     @rev            ; $FFFF: no size
        jsr     decimal
        ldx     #0
        ldy     #COL_SIZE
@sz:    lda     digits,x
        sta     (ptr),y
        inx
        iny
        cpx     #5
        bne     @sz
@rev:   lda     row_i
        cmp     cursor
        bne     @plain
        ldy     #COLS-1
@inv:   lda     (ptr),y
        ora     #$80
        sta     (ptr),y
        dey
        bpl     @inv
@plain: rts

; The status line: which entries this page shows.
draw_status:
        ldx     #ROW_STATUS
        jsr     row_ptr
        jsr     clear_row
        lda     total
        ora     total+1
        bne     @range
        ldx     #<msg_none
        ldy     #>msg_none
        jmp     put_text
@range: ldx     #<msg_entries
        ldy     #>msg_entries
        jsr     put_text        ; leaves Y at the column after it
        clc
        lda     first
        adc     #1
        sta     num
        lda     first+1
        adc     #0
        sta     num+1
        jsr     put_number
        lda     #'-'
        jsr     put_char
        clc
        lda     first
        adc     count
        sta     num
        lda     first+1
        adc     #0
        sta     num+1
        jsr     put_number
        ldx     #<msg_of
        ldy     #>msg_of
        jsr     put_text_at
        lda     total
        sta     num
        lda     total+1
        sta     num+1
        jmp     put_number

draw_help:
        ldx     #ROW_HELP
        jsr     row_ptr
        ldx     #<msg_help
        ldy     #>msg_help
        jmp     put_text

; Shows the zero-terminated PETSCII text at Y:X on the status line.
status_text:
        txa
        pha
        tya
        pha
        ldx     #ROW_STATUS
        jsr     row_ptr
        jsr     clear_row
        pla
        tay
        pla
        tax
        ; fall through
; Writes the zero-terminated PETSCII text at Y:X from column 0 of the row
; at ptr; returns the next column in Y (col).
put_text:
        lda     #0
        sta     col
put_text_at:
        stx     src
        sty     src+1
        ldx     #0
@c:     txa
        tay
        lda     (src),y
        beq     @end
        jsr     put_char
        inx
        bne     @c
@end:   ldy     col
        rts

; One PETSCII character at column `col` of the row at ptr.
put_char:
        jsr     petscii_to_screen
        ldy     col
        sta     (ptr),y
        inc     col
        rts

; num in decimal without leading spaces at column `col`.
put_number:
        jsr     decimal
        ldx     #0
@skip:  lda     digits,x
        cmp     #' '
        bne     @put
        inx
        bne     @skip
@put:   lda     digits,x
        ldy     col
        sta     (ptr),y
        inc     col
        inx
        cpx     #5
        bne     @put
        rts

; ---- The SID test (#50) ----------------------------------------------------------

; Leaves SID_* in REQ_SID and all SID registers 0. Silent: the volume stays
; 0, and voice 3, the only one used, is off the output.
;
; Without a SID nobody drives the data bus in a read, and the 6510 gets what
; is left on it, such as the VIC-II's last fetch. That can change from read to
; read, so changing values prove nothing. OSC3 has to follow a pattern
; instead: at frequency 0 and phase 0 the pulse waveform is all ones for
; pulse width 0 and all zeros for any other, so the program sets each value
; itself. No timing is involved, so bad lines and interrupts do not matter.
; Then ENV3, which needs the clock: 0 with the gate off, $FF after the gate.
sid_test:
        jsr     sid_clear       ; frequency, pulse width and envelope 0
        lda     #$80
        sta     SID_VOL
        lda     #$48            ; pulse with the test bit: phase 0
        sta     SID_CTRL3
        lda     #$40
        sta     SID_CTRL3
        ldx     #SID_BYTES-1
@byte:  lda     sid_bits,x
        sta     tmp
        ldy     #8
@bit:   lda     #0
        asl     tmp
        bcs     @width          ; 1: OSC3 has to be $FF, 0: $00
        lda     #$0F
@width: sta     SID_PWHI3
        lda     #0
        sbc     #0              ; the opposite: $00 for 1, $FF for 0
        eor     SID_OSC3
        cmp     #$FF
        bne     @none
        dey
        bne     @bit
        dex
        bpl     @byte
        lda     #0
        jsr     wait_env3
        bcs     @bad
        lda     #$F0            ; attack 0 (2 ms), sustain 15
        sta     SID_SR3
        lda     #$41            ; the gate
        sta     SID_CTRL3
        lda     #$FF
        jsr     wait_env3
        bcs     @bad
        lda     #SID_PRESENT
        bne     @end
@none:  lda     #SID_MISSING
        bne     @end
@bad:   lda     #SID_FAULTY
@end:   sta     REQ_SID
        ; fall through
; Volume first, so that nothing is heard.
sid_clear:
        ldx     #$18
        lda     #0
@c:     sta     SID,x
        dex
        bpl     @c
        rts

; Waits until ENV3 is A; carry set if it is not after 20 * 256 reads of at
; least 11 cycles, 57 ms. Usually it takes 0 or 2.3 ms. The limit is for a
; start with SYS after a program that used voice 3: then the envelope's rate
; counter may first run through its 32768 cycles, and the envelope fall from
; $FF (6804 cycles).
wait_env3:
        ldx     #0
        ldy     #20
@w:     cmp     SID_ENV3
        beq     @ok
        dex
        bne     @w
        dey
        bne     @w
        sec
        rts
@ok:    clc
        rts

; ---- Helpers ---------------------------------------------------------------------

; ptr = the start of screen row X.
row_ptr:
        lda     row_lo,x
        sta     ptr
        lda     row_hi,x
        clc
        adc     HIBASE
        sta     ptr+1
        rts

clear_row:
        lda     #' '
        ldy     #COLS-1
@c:     sta     (ptr),y
        dey
        bpl     @c
        rts

; src = entry X of the page in the mailbox.
entry_ptr:
        lda     #0
        sta     src+1
        txa
        ldy     #5              ; X * ENTRY_SIZE
@s:     asl     a
        rol     src+1
        dey
        bne     @s
        clc
        adc     #<RSP_ENTRIES
        sta     src
        lda     src+1
        adc     #>RSP_ENTRIES
        sta     src+1
        rts

; The kind of the entry under the cursor in A; carry set if there is none.
entry_kind:
        lda     cursor
        cmp     count
        bcs     @none
        tax
        jsr     entry_ptr
        ldy     #E_KIND
        lda     (src),y
        clc
@none:  rts

; num as five screen code digits in `digits`, leading zeros as spaces.
decimal:
        ldx     #0
@pow:   lda     #'0'
        sta     digits,x
@sub:   lda     num
        sec
        sbc     pow_lo,x
        tay
        lda     num+1
        sbc     pow_hi,x
        bcc     @next
        sta     num+1
        sty     num
        inc     digits,x
        bne     @sub
@next:  inx
        cpx     #5
        bne     @pow
        ldx     #0              ; leading zeros, but not the last digit
@lead:  lda     digits,x
        cmp     #'0'
        bne     @done
        lda     #' '
        sta     digits,x
        inx
        cpx     #4
        bne     @lead
@done:  rts

; PETSCII in A to a screen code (upper case and graphics set); control
; codes become spaces.
petscii_to_screen:
        cmp     #$20
        bcc     @space
        cmp     #$40
        bcc     @same
        cmp     #$60
        bcc     @sub40
        cmp     #$80
        bcc     @sub20
        cmp     #$A0
        bcc     @space
        cmp     #$C0
        bcc     @sub40
        cmp     #$FF
        beq     @pi
        sec                     ; $C0 to $FE
        sbc     #$80
        rts
@sub40: sec
        sbc     #$40
        rts
@sub20: sec
        sbc     #$20
        rts
@space: lda     #$20
@same:  rts
@pi:    lda     #$5E
        rts

        .segment "RODATA"

; The keys and their handlers; every handler ends by jumping to loop.
keys:   .byte   K_DOWN, K_UP, K_RIGHT, K_LEFT, K_HOME, K_RET, K_L, K_BACK, K_F1, K_STOP
KEYS = * - keys
handlers_lo:
        .lobytes key_down-1, key_up-1, key_right-1, key_left-1, key_home-1
        .lobytes key_return-1, key_load-1, key_back-1, key_f1-1, quit-1
handlers_hi:
        .hibytes key_down-1, key_up-1, key_right-1, key_left-1, key_home-1
        .hibytes key_return-1, key_load-1, key_back-1, key_f1-1, quit-1

magic:  .byte   "LNCH"
; The values of OSC3 in the SID test, a bit each: no short period, and
; neither all the same nor alternating.
sid_bits: .byte $1A, $6E, $C5, $D3
SID_BYTES = * - sid_bits
kinds:  .byte   "   DIRD64T64TAPPRGSEQUSRREL???"
pow_lo: .byte   <10000, <1000, <100, <10, <1
pow_hi: .byte   >10000, >1000, >100, >10, >1

row_lo:
        .repeat ROWS, i
        .byte   <(i * COLS)
        .endrepeat
row_hi:
        .repeat ROWS, i
        .byte   >(i * COLS)
        .endrepeat

msg_wait:    .byte "PLEASE WAIT", 0
msg_loading: .byte "LOADING ...", 0
msg_late:    .byte "NO ANSWER - F1 TRIES AGAIN", 0
msg_empty:   .byte " (EMPTY)", 0
msg_none:    .byte "NO ENTRIES", 0
msg_entries: .byte "ENTRIES ", 0
msg_of:      .byte " OF ", 0
msg_help:    .byte "RETURN RUN  L LOAD  ", $5F, " BACK  STOP END", 0 ; 36 columns

        .segment "BSS"

saved_sp: .res  1
seq:      .res  1
last_cmd: .res  1
waiting:  .res  1               ; not 0: the last request has no answer yet
want:     .res  1               ; cursor after a LIST answer; $FF: the selection
cursor:   .res  1
count:    .res  1
first:    .res  2
total:    .res  2
t0:       .res  2
num:      .res  2
digits:   .res  5
row_i:    .res  1
col:      .res  1
tmp:      .res  1
