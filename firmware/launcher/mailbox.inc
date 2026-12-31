; SPDX-License-Identifier: Apache-2.0
; SPDX-FileCopyrightText: 2026 Compact 64 contributors
;
; The launcher's mailbox (#97): requests from the launcher at MB_REQ,
; answers from the supervisor at MB_RSP, both in the C64's RAM. U1401's
; core 0 watches REQ_SEQ; the supervisor reads the request and writes the
; answer through U1401 (README.md). build.py turns every NAME = value line
; into a #define LAUNCHER_NAME in the generated launcher.h for C.

LAUNCHER_LOAD   = $C000     ; load and start address (SYS 49152)

MB_REQ          = $CF00     ; written by the launcher
REQ_SEQ         = MB_REQ+0  ; new request: written last, one more than before
REQ_CMD         = MB_REQ+1  ; CMD_*
REQ_ARG         = MB_REQ+2  ; 16 bits, low byte first
REQ_MAGIC       = MB_REQ+4  ; "LNCH" (4 bytes), while the launcher runs
REQ_VERSION     = MB_REQ+8  ; MB_VERSION
REQ_SID         = MB_REQ+9  ; SID_*: the SID test (#50), before the first request
REQ_SIZE        = 16

MB_RSP          = $CC00     ; written by the supervisor
RSP_SEQ         = MB_RSP+0  ; the REQ_SEQ answered: written last
RSP_STATUS      = MB_RSP+1  ; STATUS_*
RSP_TOTAL       = MB_RSP+2  ; entries in the folder or image (16 bits)
RSP_FIRST       = MB_RSP+4  ; index of the first entry of this page (16 bits)
RSP_COUNT       = MB_RSP+6  ; entries on this page, 0 to PAGE_ENTRIES
RSP_FLAGS       = MB_RSP+7  ; reserved, 0
RSP_SELECT      = MB_RSP+8  ; entry to put the cursor on (16 bits)
RSP_TEXT        = MB_RSP+16 ; title, or the error with STATUS_ERROR (PETSCII)
TEXT_LEN        = 32
RSP_ENTRIES     = MB_RSP+48 ; PAGE_ENTRIES entries of ENTRY_SIZE bytes
PAGE_ENTRIES    = 20
ENTRY_SIZE      = 32
RSP_SIZE        = 48 + PAGE_ENTRIES * ENTRY_SIZE

E_KIND          = 0         ; KIND_*
E_FLAGS         = 1         ; reserved, 0
E_SIZE          = 2         ; blocks (16 bits), $FFFF: none shown
E_NAME          = 4         ; PETSCII, padded with spaces
NAME_LEN        = 28

MB_VERSION      = 1

CMD_LIST        = 1         ; the page from entry ARG on; ARG $FFFF: the page with the selection
CMD_OPEN        = 2         ; open entry ARG (folder or image): its first page
CMD_BACK        = 3         ; up to the parent folder (or out of the image)
CMD_RUN         = 4         ; load and run entry ARG (the supervisor resets the C64)
CMD_LOAD        = 5         ; load entry ARG only
CMD_QUIT        = 6         ; the launcher has ended; no answer

; The result of the SID test. The supervisor clears the request area before
; it starts the launcher, so a launcher without the test leaves SID_NOT_RUN.
SID_NOT_RUN     = 0
SID_PRESENT     = 1
SID_MISSING     = 2         ; OSC3 does not follow voice 3: nothing answers, or not a SID
SID_FAULTY      = 3         ; OSC3 does, but ENV3 does not follow the gate

STATUS_OK       = 0
STATUS_ERROR    = 1         ; RSP_TEXT says what; the page fields are unchanged

KIND_NONE       = 0
KIND_DIR        = 1
KIND_D64        = 2
KIND_T64        = 3
KIND_TAP        = 4
KIND_PRG        = 5
KIND_SEQ        = 6
KIND_USR        = 7
KIND_REL        = 8
KIND_OTHER      = 9
