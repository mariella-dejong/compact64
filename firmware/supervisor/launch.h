// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's side of the C64 launcher (#97): loading a program from
// the SD card straight into the C64's RAM through U1401 (u1401_load.h), and
// serving the launcher program of firmware/launcher through its mailbox.
// Plain C, run in steps from the main loop (launch_step()), so that the
// host tests (tools/supervisor/test/launch_test.c) run it against a model
// of U1401 and a RAM disk.
//
// Run flow, for a file and for the launcher itself:
//   1. Read the file from the card into a buffer (with the card's lock).
//   2. Ask for a soft reset of the C64 (#88), and send the file to U1401's
//      staging buffer while the C64 resets and boots.
//   3. Once ~RESET is released again (the start-up is back in `running`),
//      COMMIT with the start mode: BASIC (RUN) for a file at $0801,
//      autostart (Return) for one that covers the vectors at $0300 to
//      $0333, SYS 49152 for the launcher, otherwise none. U1401 waits for
//      READY, copies, and starts it. Just before that, the .d64 that the
//      file comes from goes into the virtual drive (insert_disk, #99).
//   4. Wait until U1401 reports COMMITTED.
// Any failure leaves the C64 at READY, untouched, and is reported
// (launch_t.error_text, the log, the ERR LED pattern of the caller).
//
// Launcher service: once the launcher runs, the status of U1401 is read
// every poll_ms. A new request (REQ_SEQ) is read with PEEK and answered as
// firmware/launcher/README.md says: the page first, RSP_SEQ last in a
// commit of its own. The current folder and selection stay in the
// supervisor, so the next start of the launcher opens where the user was.
//
// A .tap (#100): the launcher's RUN (Return) or LOAD (L) on a .tap entry,
// or launch_run_tape(), puts the tape into the virtual Datasette
// (tape.h, through the tape_insert hook), resets the C64, and at READY
// has U1401 type LOAD and Return (and RUN and Return for RUN, as
// Shift+RUN/STOP does): a commit in mode none of the keys into the
// keyboard buffer at $0277, then a RAW write of their number to NDX
// ($C6). Once the C64 has taken LOAD and Return (NDX went down by five),
// the tape_play hook presses PLAY. PLAY is pressed only then because the
// KERNAL's interrupt runs the motor whenever PLAY is down and no tape
// routine is active: a tape that plays at READY would run past its
// header before LOAD is typed.
//
// The listing belongs to one card: after a card change it is read again,
// and a request for an entry of the old listing (OPEN, RUN, LOAD) is
// answered with the new page instead of being carried out.

#ifndef LAUNCH_H
#define LAUNCH_H

#include <stdbool.h>
#include <stdint.h>

#include "c64media.h"
#include "u1401_load.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef LAUNCH_MAX_ENTRIES
#define LAUNCH_MAX_ENTRIES 512u  // entries of one folder or image that are kept
#endif
#define LAUNCH_NAME_MAX 96u      // bytes of a file name that is kept (UTF-8); longer ones are left out
#define LAUNCH_PATH_MAX 256u
#define LAUNCH_HOTKEY_MS 2000u   // a press of the reset button at least this long starts the launcher

// The hotkey on the USB keyboard (#12): Alt + F12, which U1501 finds in the
// keyboard's reports (firmware/cia/launch_hotkey.h) and keeps in bit 0 of
// its link register EVENTS until it is cleared by writing a 1 (c64link.h,
// #229). The same numbers as LINK_ADDR_U1501, LINK_REG_EVENTS and
// LINK_EVENT_* there.
#define LAUNCH_KEYS_ADDR 0x41u
#define LAUNCH_KEYS_REG_EVENTS 0x09u
#define LAUNCH_KEYS_EVENT_HOTKEY 0x01u
// Alt + F11, the same way: the next disk of the virtual drive (#99).
#define LAUNCH_KEYS_EVENT_SWAP 0x02u

// The launcher's mailbox (firmware/launcher/mailbox.inc). launch.c checks
// these against the generated launcher.h where it is included.
#define LAUNCH_MB_REQ 0xCF00u
#define LAUNCH_REQ_SIZE 16u
#define LAUNCH_MB_RSP 0xCC00u
#define LAUNCH_RSP_SIZE 688u
#define LAUNCH_PAGE 20u
#define LAUNCH_ENTRY_SIZE 32u
#define LAUNCH_TEXT_LEN 32u
#define LAUNCH_NAME_LEN 28u
#define LAUNCH_MB_VERSION 1u

typedef enum {
    LAUNCH_IDLE = 0,
    LAUNCH_RESET,    // soft reset asked for, sending the file meanwhile
    LAUNCH_SENT,     // all of it is in U1401, waiting for ~RESET to be released
    LAUNCH_COMMIT,   // COMMIT sent, waiting for U1401 to copy and start it
    LAUNCH_SERVE,    // the launcher runs: serving its mailbox
    LAUNCH_TAPE,     // LOAD typed for a .tap: PLAY once the C64 has taken it (#100)
} launch_state_t;

// One entry of the current folder or image.
typedef struct {
    uint8_t kind;     // LAUNCHER_KIND_* of mailbox.inc
    uint16_t blocks;  // 0xFFFF: none shown
    union {
        char name[LAUNCH_NAME_MAX];  // folder: the file name, UTF-8
        c64img_file_t file;          // image: the file
    } u;
} launch_entry_t;

typedef struct {
    const ul_link_t *link;
    void *ctx;
    // Soft reset of the C64 (#88), as the reset button does.
    void (*reset_c64)(void *ctx);
    // True while the start-up is in `running` and ~RESET is high, whoever
    // pulls it (sv_c64_running()).
    bool (*c64_running)(void *ctx);
    // The card, mounted. Called with the card's lock held; FR_OK if a file
    // system is there.
    FRESULT (*mount)(void *ctx);
    // After a disk error, with the card's lock held and the files closed:
    // unmounts the card, so that the next mount starts it again. Or NULL.
    void (*card_failed)(void *ctx);
    // A number that changes whenever another card may be in the slot
    // (taken out, dropped, mounted). Or NULL: the card never changes.
    uint32_t (*card_generation)(void *ctx);
    void (*log)(void *ctx, const char *line);
    // Called during long card work (a big folder), for the watchdog; or NULL.
    void (*keepalive)(void *ctx);
    // The launcher program (launcher.h), without its load address.
    const uint8_t *launcher;
    uint32_t launcher_len;
    uint16_t launcher_load;
    uint32_t poll_ms;        // status polls while the launcher runs (20)
    uint32_t reset_ms;       // longest wait for ~RESET to end, once the file is sent (2000)
    uint32_t commit_ms;      // longest wait for COMMITTED: U1401's 5 s for READY and more (8000)
    uint32_t start_ms;       // longest wait for the launcher's magic after it was started (3000)
    uint32_t lock_ms;        // longest wait for the card's lock (200, below the watchdog's 500 ms)
    uint32_t keys_poll_ms;   // polls of U1501's EVENTS for the USB keyboard's hotkey (50; 0: none)
    uint32_t keys_retry_ms;  // the same after LAUNCH_KEYS_FAILS failed polls in a row (1000)
    // The virtual Datasette (#100, tape.h): puts the .tap at path into the
    // deck, rewound and stopped, and presses PLAY. NULL, or the text of
    // the error. Without them a .tap is refused.
    const char *(*tape_insert)(void *ctx, const char *path);
    const char *(*tape_play)(void *ctx);
    // The swap key (Alt + F11): the next disk into the virtual drive. False
    // if the last one still waits. NULL: there is no virtual drive.
    bool (*swap_disk)(void *ctx);
    // The .d64 that the program to be started comes from, into the virtual
    // drive: called once ~RESET is high again and before COMMIT, so after the
    // reset of the drive and before the program can use it. It must not wait.
    // NULL: there is no virtual drive.
    void (*insert_disk)(void *ctx, const char *path);
    uint32_t keys_ms;        // longest wait for the C64 to take a typed LOAD (3000)
} launch_config_t;

#define LAUNCH_KEYS_FAILS 3u  // failed polls of U1501 in a row before they slow down

typedef struct {
    launch_config_t cfg;
    launch_state_t state;
    uint32_t t_state;
    uint8_t session;
    // The file being run
    uint8_t buf[65536 + 2];
    uint32_t len;            // bytes in buf, load address included
    ul_mode_t mode;
    uint16_t sys;
    bool is_launcher;        // the file is the launcher: serve it afterwards
    char disk[LAUNCH_PATH_MAX];  // the .d64 it comes from, "" if none
    uint8_t tape_keys;       // a .tap: the keys typed (LOAD, or LOAD and RUN), 0 otherwise
    bool seen_reset;         // the start-up left `running` after the request
    bool gone;               // a reset during card work, in COMMIT, SERVE or TAPE
    bool external;           // a reset from outside the supervisor: it ends any run
    ul_send_t send;
    ul_status_t status;
    // The folder or image the launcher shows
    char path[LAUNCH_PATH_MAX];   // folder, "/" for the root
    char image[LAUNCH_NAME_MAX];  // an image in that folder that is open, or ""
    launch_entry_t entries[LAUNCH_MAX_ENTRIES];
    c64media_dir_t dir;           // scratch for listings
    c64media_image_t img;         // scratch for images
    uint16_t count;          // entries kept
    uint16_t select;         // the selection, for LIST $FFFF
    bool listed;             // entries[] belongs to path and image, on the card of listed_gen
    uint32_t listed_gen;
    bool shown;              // the launcher's page is one of entries[] as they are now
    bool place_bad;          // the last listing failed on path or image, not on the card
    bool truncated;          // the folder had more entries than LAUNCH_MAX_ENTRIES
    // The mailbox
    uint8_t rsp[LAUNCH_RSP_SIZE];  // the last answer, as the launcher has it
    uint8_t last_req;        // REQ_SEQ answered last
    bool served;             // last_req is valid
    bool magic_seen;
    uint32_t t_poll;
    // Results
    char error_text[LAUNCH_TEXT_LEN + 1];  // ASCII, the last error, "" if none
    uint32_t runs, failures, requests;
    // The hotkey
    bool held, cancelled, pending;
    uint32_t t_held;         // start of the press, then its release
    // The USB keyboard's hotkey (U1501's EVENTS)
    uint32_t t_keys;         // last poll
    uint8_t keys_clearing;   // bits whose press is taken, but which are not cleared yet
    uint32_t usb_hotkeys;    // presses taken
    uint32_t keys_errors;    // polls or clears that failed on the link
    uint8_t keys_fails;      // the same in a row, up to LAUNCH_KEYS_FAILS
} launch_t;

void launch_default_config(launch_config_t *cfg);
void launch_init(launch_t *l, const launch_config_t *cfg);
void launch_step(launch_t *l, uint32_t now_ms);

// Starts the launcher (the hotkey, or `launch` over USB). False if a run
// is in progress.
bool launch_start_launcher(launch_t *l, uint32_t now_ms);
// Runs a file of the card directly: a .prg, or with `inner` the file of
// that name in a .d64 or .t64 (`load_only`: start mode none).
bool launch_run_path(launch_t *l, const char *path, const char *inner, bool load_only, uint32_t now_ms);
// A .tap (#100): puts it into the deck, resets the C64, types LOAD at
// READY (and RUN, unless `load_only`), and presses PLAY once the C64 has
// taken the LOAD, as a user who types LOAD first and then presses PLAY.
bool launch_run_tape(launch_t *l, const char *path, bool load_only, uint32_t now_ms);
// Runs a program from memory (load address first), as the launcher does.
bool launch_run_mem(launch_t *l, const uint8_t *prg, uint32_t len, bool load_only, uint32_t now_ms);

// The reset button's debounced state, from the main loop: a press of at
// least LAUNCH_HOTKEY_MS starts the launcher when it is released (#97).
// `cancel` is true once the press means something else: it became a cold
// reset (held for 5 s, #88), or the C64 went off. The press itself already
// gave a soft reset; the launcher's own reset follows once the C64 is back
// in `running`, or not at all if that takes longer than reset_ms (#368).
void launch_button(launch_t *l, bool held, bool cancel, uint32_t now_ms);
// The USB keyboard's hotkey is polled by launch_step(): every keys_poll_ms
// while the start-up is in `running`, EVENTS of U1501 is read; a set
// hotkey bit starts the launcher at once and is cleared. A press while
// ~RESET is low waits in U1501 until the C64 runs. Call launch_button()
// before launch_step(): if the button starts the launcher in the same pass,
// the bit is cleared without a second start. A firmware without the register
// reads 0xFF and is left alone; a build without the USB host always reads 0.
// A U1501 that does not answer (a build with LINK=0, no chip, or in reset)
// only counts in keys_errors. After LAUNCH_KEYS_FAILS failures in a row the
// polls are keys_retry_ms apart, until one succeeds.

// The C64 has left `running`. For a state machine that also runs while the
// card is waited for (sd_service()): a reset can begin and end within one
// such wait, so that launch_step() never sees it. No answer is written any
// more to a launcher that the reset has ended, and a .tap run ends with
// RESET BEFORE LOAD. It only sets flags.
void launch_c64_stopped(launch_t *l);
// The user port, the serial bus or a cartridge pulls ~RESET low while the
// start-up stays in `running` (#336). Never the reset that a run asked for,
// so it ends a run in every state, a program's too: RESET BEFORE LOAD, and
// U1401 drops what it has. It only sets flags.
void launch_external_reset(launch_t *l);
// The user asks for a reset: a press of the button, also a short one, or
// `reset` and `cold`. Call it at the start of the press. It ends a run as a
// reset from outside does (#405). launch_c64_stopped() cannot, as it does not
// know whose reset it is, and a run begins with one of its own. It only sets
// flags.
void launch_user_reset(launch_t *l);

// Splits `<image> <file>` (the arguments of run and load) after the first
// .d64 or .t64 that a space follows: line then ends after the image, and
// the file's name is returned. NULL if there is no such image.
const char *launch_split_image(char *line);

const char *launch_state_name(launch_state_t s);
// The start mode for a program at load..end-1 (end = load + data bytes).
ul_mode_t launch_mode_for(uint16_t load, uint32_t end, bool load_only);
// A file name (UTF-8) as PETSCII for the launcher's upper case character
// set, padded with spaces to n.
void launch_petscii(uint8_t *out, const char *in, unsigned n);

#ifdef __cplusplus
}
#endif

#endif
