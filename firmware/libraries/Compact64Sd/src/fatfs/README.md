# FatFs

The FAT file system of the SD card library: FatFs by ChaN, a generic FAT
and exFAT module for small embedded systems.

| | |
| --- | --- |
| What | FatFs R0.16 with patches 1 and 2: `ff.c`, `ff.h`, `diskio.h`, `ffunicode.c`, `ffconf.h`, `00readme.txt`, `00history.txt` and `LICENSE.txt` from `source/` and the top folder of the archive |
| Origin | <http://elm-chan.org/fsw/ff/>, archive `ff16.zip` (SHA-256 `99f7dc1f7e095356e4a9e3dbe29959090d8b948afe2bbc5441e52fdf4b85449e`), fetched 2026-12-23 |
| Licence | The FatFs licence, a BSD-style licence with one condition: keep the copyright notice, the condition and the disclaimer with the source ([`LICENSE.txt`](LICENSE.txt), and the header of each file). It allows inclusion in this Apache-2.0 firmware |

Two files differ from the archive. `ff.c` has the two official patches for
R0.16 from <http://elm-chan.org/fsw/ff/patches.html> applied, in this order:

- `ff16p1.diff` (2025-09-13): the smallest volumes that FatFs accepts;
- `ff16p2.diff` (2026-07-10): checks against a damaged or hostile card, for
  CVE-2026-6682 (FAT size), CVE-2026-6683 (exFAT cluster count) and
  CVE-2026-6687 (exFAT volume label).

`ffconf.h`, the configuration, keeps its original layout and comments. Its
changes:

| Option | R0.16 | Here | Why |
| ------ | ----- | ---- | --- |
| `FF_USE_MKFS` | 0 | `C64SD_MKFS`, default 0 | The host tests format their volumes (`-DC64SD_MKFS=1`); the firmware does not format cards |
| `FF_USE_LABEL` | 0 | 1 | The volume label, for the selection UI (#97) |
| `FF_CODE_PAGE` | 932 | 437 | Short names in the US code page, as PCs write them |
| `FF_USE_LFN` | 0 | 2 | Long file names, with the work buffer on the stack: about 1.1 KB per call ((`FF_MAX_LFN` + 1) x 2 bytes and 608 bytes for exFAT). FatFs refuses the static buffer with `FF_FS_REENTRANT` |
| `FF_LFN_UNICODE` | 0 | 2 | File names in UTF-8 |
| `FF_FS_EXFAT` | 0 | 1 | Cards over 32 GB come with exFAT (#96) |
| `FF_FS_NORTC`, `FF_NORTC_YEAR` | 0, 2025 | 1, 2026 | The supervisor has no clock; written files get 2026-01-01 |
| `FF_FS_REENTRANT`, `FF_FS_TIMEOUT` | 0, 1000 | 1, `C64SD_LOCK_TIMEOUT_MS` (1000 ms) | Both cores of the supervisor use the card (#99); every call takes the SD card lock of `../c64sd_lock.h` and returns `FR_TIMEOUT` after waiting this long |

`ffsystem.c` (memory and mutex functions) and the example `diskio.c` are
left out: the mutex functions are in `../c64sd_lock.c`, no memory functions
are needed with this configuration, and the disk functions are in
`../c64sd_disk.c`.

To update: fetch the new archive and any patches for it, copy the same
files, apply the patches (they need CRLF line ends, as `ff.c`), carry the changes
above over into the new `ffconf.h`, record the version and checksum here,
and run the host tests (`tools/sd`).
