# SD card library tests

Host tests of the supervisor's SD card library
([`firmware/libraries/Compact64Sd`](../../firmware/libraries/Compact64Sd),
#96). They need gcc (or `CC`) and make, and no hardware:

```sh
tools/sd/test/run.sh                 # all tests
make -C tools/sd/test img            # one of them: img, set, fat, msc
make -C tools/sd/test SAN= test      # without the sanitizers
```

Every image, file system and card the tests use is made by the tests
themselves (`test/images.h`, `test/card_model.h`), from made-up bytes; no
image with someone else's content is in the repository. The tests build
with AddressSanitizer and UndefinedBehaviorSanitizer by default, so a read
past a buffer fails the test.

| Test | What it checks |
| ---- | -------------- |
| `test/test_img.c` | The image parsers (`c64img.c`). `.prg`: load address, end address, the 64 KB limit. `.d64`: 35, 40 and 42 tracks, with and without an error table; disk name, ID, blocks free; directory over several sectors; every file read back byte for byte, with one-block, exact-block and longer files; find by name and `*`; error table marks; wrong sizes, a directory off the disk, a directory chain that loops, file chains that loop, leave the disk or name a sector past the end of the track (listed with the error, the other files still fine); scratched entries, directory art, "splat" files, a last sector with no data. `.t64`: listing and reading, wrong end addresses (size from the offsets), entries that are not files, `max_entries` 0, a bad signature, too many entries, offsets past the end or inside the directory, a file past 0xFFFF. `.tap`: versions 0 and 1, long pulses, a long pulse cut off, a header size larger and smaller than the file, a bad signature and version. Then 3000 randomly damaged `.d64` and `.t64` images, which must not crash or hang. |
| `test/test_set.c` | The settings file (`c64set.c`): PAL without a file or setting, PAL and NTSC in any case, spaces, CR LF, a byte order mark, comments, the last value counts, invalid values (PAL, reported), similar keys, malformed lines counted, too-long values, a NUL in the text. The card-detect debounce (`c64sd_detect.c`): a card at power-up, bounces, a short glitch, the wrap of the millisecond counter. |
| `test/test_fat.c` | The SD card driver (`c64sd_card.c`) against a model of a card in SPI mode (`test/card_model.h`): CRC7 and CRC16 against known values; SDHC, SDSC version 2 and version 1 cards (type, size from the CSD, 25 MHz afterwards, CRC checks on); single and multiple block reads and writes; the last block and past it; a multi-block read that ends at the last block on a card that reads ahead (data bytes after CMD12, then OUT_OF_RANGE), which must still succeed; a block with a bad CRC read again, twice bad an error; an error token; a card that stays busy; no card, an MMC card, a card that never gets ready; a lower clock. The model checks the driver too: no command above 400 kHz before the card is ready, 74 clocks first. Then FatFs (`fatfs/`) with the folder and image model (`c64media.c`) on FAT12, FAT16, FAT32 and exFAT volumes on a RAM disk, and on FAT32 on the card model: long and UTF-8 names, folders, a 64 KB `.prg`, a `.d64`, a `.t64` and a `.tap` read through the file system, hidden and dot files left out, a renamed text file that is not a `.d64`, missing files and folders, read errors, the settings file (none, NTSC, too large), no card. It prints the bus time of reading a 64 KB `.prg` at 25 MHz. Last, the SD card lock (`c64sd_lock.c`, built with a 50 ms timeout): two threads, standing in for the two cores, read two files and the directory through one volume 300 times each and must see their data intact (without the lock they do not); while another thread holds the lock, `c64sd_lock_try()` fails at once and a FatFs call returns `FR_TIMEOUT` after the timeout; the lock is recursive. |

| `test/test_msc.c` | The SD card as a USB drive (`c64msc.c`) on the card model, with the PC's side played as TinyUSB does it (pieces of 64 or 512 bytes, the end of each write command) and the PC's own FatFs on top: the handover (a new card to the firmware first, a firmware that says "not yet", the unit attention, eject, load, unplug in the middle of a write, plug in again, withdrawing while the PC is busy and then quiet, withdrawing while the PC prevents medium removal (it keeps the card until it allows removal), taking the card back at once with what the PC sent written out, card out on either side); the PC and the firmware see each other's files; one CMD25 and one CMD18 per 8 blocks; the read cache; reads that see unflushed writes; writes that start and end inside blocks; non-consecutive writes; the delayed write; the end of the card; the lock; read and write errors; lost writes; a write-protected card; the card-side speed. `test_fat.c` also checks the driver's multi-block writes: one CMD25, a rejected block written again alone, write errors, the end of the card |

What they do not cover: a real card's timing and its quirks, the RP2350 SPI
code (`c64sd_rp2350.c`), the card-detect polarity of the socket, and
performance on hardware.
