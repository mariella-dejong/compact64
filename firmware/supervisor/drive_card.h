// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The image source of the virtual drive (#99): .d64 images from the SD card
// (Compact64Sd, #96), for the mounter of drive.h. Plain C on FatFs, so that
// the host test (tools/supervisor/test/drive_sd_test.c) runs it against a
// model of the card. All of it runs on core 0.
//
// CD:name goes on in steps, one per drive_card_mount() call, so that the
// main loop goes on in between: start the card, look the name up, open and
// check the image, then copy it into RAM, DRIVE_CARD_CHUNK bytes per step.
// Core 1 uses only the copy, never the card.
//
// Writing (DOS_REQ_WRITE): disk_write.h says which sectors, and in which order;
// here they go to the card, DRIVE_CARD_WRITES blocks per step. They go straight
// into the place that the .d64 file has on the card: a SAVE changes nothing of
// the file system, neither the file's size nor its date nor the FAT, so a loss
// of power during it cannot damage the file system. Each block is read back, as
// worn-out cards take data without an error and do not keep it. The copy in RAM
// gets the new directory only when all of it is on the card.
//
// Before that, the card must have the disk that is in RAM: the same file with
// the same size and, if the card was out, a PC had it, or the last write failed,
// the same contents, sector by sector (but for the free ones). If not, nothing
// is written (29). The command I then reads the image again (DOS_REQ_RELOAD).
//
// There is room for one image. A new one is checked (type, size, BAM)
// before the copy starts, so a wrong name, a missing card or a damaged file
// leaves the old disk in the drive. Only when the copy itself fails (the
// card pulled out, a read error) is the old disk gone too, and the drive
// goes on without a disk.
//
// Names: CD:NAME.D64 puts in the image, CD:FOLDER changes the folder and
// keeps the disk. A path may have several parts (CD:GAMES/ONE.D64). A
// leading "/" starts at the root, ".." and the C64's left arrow go up one
// folder. In the last part, "*" and "?" match as on a 1541, for folders and
// .d64 files, which is also how to reach a name longer than the 37
// characters that fit into the command. Upper and lower case are the same.
//
// "$/name" lists a folder of the card: the folders and .d64 files in it, as
// a BASIC program in list[], in the same steps. The name is as for CD:, and a
// pattern in its last part picks the entries. The folder and the disk stay.
// Each name in the listing works as it is after CD:, see put_name().

//
// The next disk of a set (DOS_REQ_SWAP), for a game on several disks: the
// .d64 files of the same folder whose names differ from that of the disk in
// the drive only in numbers, and in letters from A to H that stand alone or at
// the end: "GAME (DISK 1).D64" and "GAME (DISK 2).D64", "GAME1A" and "GAME1B".
// They are taken in the order of the numbers and letters, and after the last
// one the first one again. Without another one the disk stays (62). One that
// is damaged or cannot be read is logged and left out, at most once around the
// set; if no other one is good, the disk stays (71 or 20).
//
// The disk of a program that the launcher starts (DOS_REQ_INSERT): the image
// whose path drive_card_insert() was given, as CD: with that path.
//
// ---- The emulated 1541 (#408) ----
//
// The emulation has no files, it writes single sectors, at any time. Core 1 puts them into data[]
// (drive_card_write_sector()), which takes effect there at once, and
// drive_card_save() brings them to the card, by the same rules as above. What
// differs:
//
//   - The order is that of the last writes to the sectors, see disk_queue.h. So
//     the card never has a BAM or directory sector before the data that the DOS
//     wrote before it, unless that data is being written again. One exception: if
//     the block of a failed write has rubbish or cannot be read, it is repaired
//     first, with what is in RAM then. That can be a BAM newer than data that
//     still waits. A second loss of power or card before that data is saved leaves
//     the card so.
//   - After the card was out, or an error, the whole image on the card must be what
//     the drive knows to be there, not only the sectors in use: a hash of all of
//     it, kept up to date with each block written. So a change on a PC is also
//     found if it is in a sector that waits to be saved. Only the block of a
//     write that failed may have anything in it, and need not be readable. It is
//     written again, so a change that a PC made in just that block is lost.
//   - If the card does not take a sector, the disk is write protected until it
//     does. Nothing is forgotten: the sectors stay in RAM, and it is tried
//     again, at the latest when the card is put back in.
//   - Another disk (any DOS_REQ_... but a listing) waits until all is saved. If
//     that is not possible, the first request is refused, with the reason as
//     its status, and the old disk stays. The next one gives the sectors up.

#ifndef DRIVE_CARD_H
#define DRIVE_CARD_H

#include <stdbool.h>
#include <stdint.h>

#include "c64media.h"
#include "d64.h"
#include "disk_queue.h"
#include "dos.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DRIVE_CARD_CHUNK 4096u    // bytes copied in one step
#define DRIVE_CARD_PATH_MAX 256u  // folder and name, in bytes of UTF-8
#define DRIVE_CARD_SCAN 8u        // folder entries looked at in one step
#define DRIVE_CARD_LIST_MAX 8192u  // a listing: about 200 entries
#define DRIVE_CARD_NAME_MAX 37u   // of a name in it: what fits into CD:
#define DRIVE_CARD_WRITES 4u      // blocks of 512 bytes written in one step
#define DRIVE_CARD_LOCK_MS 2000u  // how long a step may find the card busy

#define DRIVE_CARD_SAVES 2u       // sectors of the emulated 1541 saved in one step
#define DRIVE_CARD_RETRY_MS 1000u  // after a failed save; twice as long each time, up to 32 s
#define DRIVE_CARD_SETTLE_MS 200u  // after the card was put in

#define DRIVE_CARD_BUSY (-1)  // DRIVE_MOUNT_BUSY of drive.h

typedef struct {
    void *ctx;
    // The card, as the hooks of launch_card.h: called with its lock held.
    FRESULT (*mount)(void *ctx);           // starts and mounts it if needed
    void (*card_failed)(void *ctx);        // after a disk error: unmounts it
    uint32_t (*card_generation)(void *ctx);  // changes when the card does
    bool (*card_in)(void *ctx);            // the card detect switch
    uint32_t (*now_ms)(void *ctx);
    void (*log)(void *ctx, const char *line);  // an event line, or NULL
    bool (*may_write)(void *ctx);  // false: not now, as the supply drops; or NULL
} drive_card_hooks_t;

typedef enum {
    DRIVE_CARD_IDLE,
    DRIVE_CARD_START,
    DRIVE_CARD_SCAN_DIR,
    DRIVE_CARD_OPEN,
    DRIVE_CARD_COPY,
    DRIVE_CARD_LIST,
    DRIVE_CARD_NEXT,
    DRIVE_CARD_COMPARE,  // the card with data[]
    DRIVE_CARD_PLAN,     // the next round of the job
    DRIVE_CARD_WRITE,    // ... to the card
} drive_card_state_t;

#define RAW_NO_BLOCK 0xFFFFu

// For the emulated 1541, on core 0 but for what core 1 reads or has in `queue`.
typedef struct {
    bool wanted;                // the next image is for it
    volatile bool on;           // the one in data[] is
    volatile bool read_only;
    volatile uint8_t status;    // why sectors cannot be saved (write protected meanwhile), or DOS_OK
    enum { RAW_OPEN, RAW_COMPARE, RAW_WRITE } state;
    bool known;                 // the card had what `hash` says when it was card number same_as
    uint32_t same_as;
    uint32_t generation;        // of the card with the open file
    uint32_t hash;              // of all sectors as they are on the card, if none is in doubt
    uint16_t doubt;             // a block of which that is not known, or RAW_NO_BLOCK
    uint32_t rest;              // ... then the hash of all others
    uint32_t there[2], sent;    // of its two sectors before the write, and of what was written
    uint32_t sum;               // RAW_COMPARE, so far, without that block
    bool gate;                  // a request waits for the sectors
    bool refused;               // one was refused: the next one gives them up
    bool out;                   // the card is out since the last failure
    uint8_t fails;
    uint32_t failed_ms, failed_as;  // when, and the card's number after it
    uint32_t saved, lost;       // sectors, since power-on
    disk_queue_t queue;
} drive_card_raw_t;

typedef struct {
    drive_card_hooks_t hooks;
    const vd_image_t *current;  // what the drive has now (NULL: no disk)
    vd_image_t loaded;          // the image in data[]
    drive_card_state_t state;
    dos_req_op_t op;
    uint32_t generation;        // of the card that folder[] and the open file are on
    uint32_t since_ms;          // the card's lock is busy since then
    bool waiting;
    char insert[DRIVE_CARD_PATH_MAX];  // for DOS_REQ_INSERT
    char folder[DRIVE_CARD_PATH_MAX];  // "" for the root, else "/GAMES"
    char path[DRIVE_CARD_PATH_MAX];    // what is being looked up
    char pattern[DOS_NAME_MAX];        // the last part, when it is a pattern
    char image[DRIVE_CARD_PATH_MAX];   // path of the image in data[], "" for none
    // The image that was copied into data[] last, or was to be: if that
    // failed, the swap tries it again, with the card back in.
    char wanted[DRIVE_CARD_PATH_MAX];
    // While the next disk is looked for: names in the folder of the one in the
    // drive, its own, the one to go on from (its own, or the last one left
    // out), the next one, and the first of the set.
    char from[DRIVE_CARD_PATH_MAX], at[DRIVE_CARD_PATH_MAX];
    char next[DRIVE_CARD_PATH_MAX], lowest[DRIVE_CARD_PATH_MAX];
    uint32_t others, skipped;   // disks of the set to choose from; left out so far
    int skip_status;            // why the last one was, 0 if none
    c64media_dir_t dir;
    c64media_image_t file;
    uint32_t size, copied;      // bytes of sectors: without the error table
    uint32_t file_size;         // of the image in data[], with the error table
    // The card had the same as data[] when it was card number `same_as`.
    bool same;
    uint32_t same_as;
    disk_job_t *job;            // DOS_REQ_WRITE
    unsigned pos;               // the next sector to compare or write
    disk_change_t change;
    uint16_t list_len;
    uint16_t left_out;          // entries that did not fit into list[]
    uint8_t list[DRIVE_CARD_LIST_MAX];  // read by core 1 until the next "$/"
    // Core 1 writes into free sectors only, or through raw.queue. With raw.on, the
    // error table is behind the sectors, if there is one and it fits.
    _Alignas(4) uint8_t data[D64_MAX_SECTORS * 256u];
    drive_card_raw_t raw;
} drive_card_t;

// `start` is the disk in the drive until the first CD: (the demo disk).
void drive_card_init(drive_card_t *c, const drive_card_hooks_t *hooks, const vd_image_t *start);

// The image for the next DOS_REQ_INSERT: its path from the root of the card, as
// FatFs takes it (UTF-8, with or without the first slash).
void drive_card_insert(drive_card_t *c, const char *path);

// One step of CD:name, "$/name", the next disk or the launcher's disk, as
// drive_mounter_t of drive.h: `first` on the first call for a request. Returns
// DRIVE_CARD_BUSY until it is done, then the DOS status, with the disk to go on with and the listing in *a:
//   00  the new image, the folder was changed, or the listing;
//   20  the card gave a read error;
//   62  no such file or folder, or no other disk of the set;
//   64  not a .d64 file;
//   71  a .d64 file with a wrong size or without a valid BAM;
//   74  no card, not one that can be read, or it was taken out.
// For a job (DOS_REQ_WRITE), besides the status of disk_plan():
//   25  the card did not take the data, or did not keep it;
//   26  the demo disk, a file or a card that is read-only, or an image whose error table
//       marks bad sectors: a write would not be what a 1541 does;
//   29  the image on the card is gone, or is not the one in RAM any more.
int drive_card_mount(drive_card_t *c, const dos_request_t *r, bool first, dos_answer_t *a);

// ---- The emulated 1541, core 0 ----

// From the next image on (DOS_REQ_RELOAD loads the same one again), the disk is for
// the emulation, or for the DOS of dos.h again. The one in the drive does not change.
void drive_card_raw(drive_card_t *c, bool on);
// From the main loop: one step of saving, at most DRIVE_CARD_SAVES sectors. DOS_OK if
// all sectors are on the card, DRIVE_CARD_BUSY if there is more to do, else the
// reason why it cannot go on for now: 20, 25, 26, 29 or 74, as above.
int drive_card_save(drive_card_t *c);
// Sectors that are not on the card yet.
unsigned drive_card_unsaved(const drive_card_t *c);
// Some are, and are on their way: power, the card and core 0 should stay for a moment.
// False when they cannot be saved: nobody should wait for that.
bool drive_card_busy(const drive_card_t *c);

// ---- Core 1: for gcr_disk_t (gcr1541.h), with the drive_card_t as ctx ----
// Only from the answer with the image until core 1 lets go of it for the next
// request.

// NULL: no such sector, or the image is not for the emulation.
const uint8_t *drive_card_sector(void *ctx, unsigned track, unsigned sector);
// Runs from RAM, without the DOS or the card. Never waits. Ignored if the image
// is read-only, as the real drive's electronics do.
void drive_card_write_sector(void *ctx, unsigned track, unsigned sector, const uint8_t *buf256);
// The error table's code for a sector, 1 without one.
uint8_t drive_card_sector_error(void *ctx, unsigned track, unsigned sector);
// The write protect sensor.
bool drive_card_protected(const drive_card_t *c);
// Everything that core 1 has written is on the card.
bool drive_card_all_saved(const drive_card_t *c);

#ifdef __cplusplus
}
#endif

#endif
