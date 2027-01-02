# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the supervisor firmware:
# - startup_test: the start-up state machine (firmware/supervisor/startup.c)
#   against a model of the board;
# - u301_test: loading U301 in it (u301.c with Compact64Ice40);
# - drive_test: the virtual drive (iec.c, dos.c, d64.c) against a model of
#   the C64's KERNAL on the serial bus;
# - drive_sd_test: the same drive and C64 with .d64 images from the SD card
#   (drive_card.c, launch_card.c, Compact64Sd), on a model of the card;
# - drive_save_test: writing to these images (disk_write.c), with the supply cut
#   and the card pulled out at any point, and damaged images;
# - drive_1541_test: what core 0 does for the emulated 1541 (#408): single
#   sectors to the card (disk_queue.c, drive_card.c) and the drive's ROM
#   (drive_rom.c);
# - drive_mode_test: the change between the two (drive_mode.c), with both cores
#   in any order;
# - settings_test: the settings in flash (settings.c), with the power cut
#   at every point of a write;
# - controllers_test: the readiness and version checks of the controllers
#   over the I2C link (controllers.c), against a model of the three targets;
# - launch_test: the launcher's supervisor side (launch.c, launch_card.c,
#   u1401_load.c, #97) against a model of U1401 and a FAT RAM disk;
# - video_card_test: the video standard from the SD card (video_card.c, #156);
# - usb_card_test: the SD card as a USB drive (usb_card.c, #96);
# - rom_write_test: writing the ROM images from the SD card (rom_write.c,
#   #52) against U1401's real side of it;
# - tape_test: the virtual Datasette (tape.c, #100) on the PIO model of
#   tools/tape/test, and the settings in flash while a tape plays.
# - power_loss_test: a power cut while U1401 writes ROM images into the EEPROM,
#   and what the next start-up makes of it (#111);
# - firmware_write_test: writing a controller's firmware (firmware_write.c,
#   #343) into the model of an RP2350 of tools/swd/test.
#   make                    build and run the tests
#   make V=1                also print the event log and the directory listing
#   make U301_BIN=u301.bin  load a real u301.bin in the U301 test

SV := ../../../firmware/supervisor
ICE40 := ../../../firmware/libraries/Compact64Ice40/src
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
CPPFLAGS += -I$(SV) -I../../../firmware/libraries/Compact64Bus/src
HEARTBEAT := ../../../firmware/libraries/Compact64Bus/src/c64heartbeat.h
LINK := ../../../firmware/libraries/Compact64Link/src
U1401 := ../../../firmware/u1401

DRIVE := $(SV)/iec.c $(SV)/dos.c $(SV)/d64.c $(SV)/disk_write.c
DRIVECARD := $(SV)/drive_card.c $(SV)/drive_card_raw.c $(SV)/disk_queue.c
SD := ../../../firmware/libraries/Compact64Sd/src
TAPE := ../../../firmware/libraries/Compact64Tape/src
SDSRC := $(SD)/c64img.c $(SD)/c64media.c $(SD)/c64sd_lock.c $(SD)/c64sd_disk.c $(SD)/c64sd_card.c \
         $(SD)/c64sd_detect.c \
         $(SD)/fatfs/ff.c $(SD)/fatfs/ffunicode.c

all: build/startup_test build/u301_test build/drive_test build/drive_sd_test build/drive_save_test build/drive_1541_test build/drive_mode_test build/settings_test \
		build/controllers_test build/launch_test build/rom_write_test build/video_card_test \
		build/usb_card_test build/tape_test build/firmware_write_test build/power_loss_test
	./build/startup_test $(if $(V),-v)
	./build/u301_test $(if $(V),-v) $(U301_BIN)
	./build/drive_test $(if $(V),-v)
	./build/drive_sd_test
	./build/drive_save_test
	./build/drive_1541_test
	./build/drive_mode_test
	./build/settings_test
	./build/controllers_test
	./build/launch_test $(if $(V),-v)
	./build/video_card_test
	./build/usb_card_test
	./build/rom_write_test
	./build/tape_test $(if $(V),-v)
	./build/firmware_write_test
	./build/power_loss_test

build/startup_test: startup_test.c $(SV)/startup.c $(SV)/startup.h $(SV)/sv_hw.h $(HEARTBEAT) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ startup_test.c $(SV)/startup.c

# Loading U301 (#257): u301.c and the real loader against an iCE40 model,
# with the Pico SDK stand-ins of tools/ice40/test.
build/u301_test: u301_test.c ice40_sim.c ice40_sim.h $(SV)/u301.c $(SV)/u301.h $(SV)/startup.c $(ICE40)/ice40_load.c | build
	$(CC) $(CPPFLAGS) -I../../ice40/test/stubs -I$(ICE40) $(CFLAGS) -o $@ u301_test.c ice40_sim.c $(SV)/u301.c \
		$(SV)/startup.c $(ICE40)/ice40_load.c

build/settings_test: settings_test.c $(SV)/settings.c $(SV)/settings.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ settings_test.c $(SV)/settings.c

build/controllers_test: controllers_test.c $(SV)/controllers.c $(SV)/controllers.h $(SV)/link_bus.h $(U1401)/clear.c $(U1401)/clear.h $(wildcard $(LINK)/*.h) | build
	$(CC) $(CPPFLAGS) -I$(LINK) -DC64BUILD_U1401_SOURCES=0x1401A0A1u -DC64BUILD_CIA_SOURCES=0x0C1AA0A1u $(CFLAGS) \
		-o $@ controllers_test.c $(SV)/controllers.c $(U1401)/clear.c

build/drive_test: drive_test.c $(SV)/drive_reset.h $(DRIVE) $(DRIVE:.c=.h) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ drive_test.c $(DRIVE)

# drive_test.c is included for its model of the C64; not all of it is used.
build/drive_sd_test: drive_sd_test.c drive_test.c $(SV)/drive_reset.h $(DRIVE) $(DRIVE:.c=.h) $(DRIVECARD) $(SV)/drive_card.h \
		$(SV)/disk_queue.h \
		$(SV)/launch_card.c $(SV)/launch_card.h ../../sd/test/card_model.h $(SDSRC) | build
	$(CC) $(CPPFLAGS) -I$(SD) -I../../sd/test -DC64SD_MKFS=1 $(CFLAGS) -Wno-unused-function -pthread \
		-o $@ drive_sd_test.c $(DRIVE) $(DRIVECARD) $(SV)/launch_card.c $(SDSRC)

# The same with drive_sd_test.c included.
build/drive_save_test: drive_save_test.c drive_sd_test.c drive_test.c $(SV)/drive_reset.h $(DRIVE) $(DRIVE:.c=.h) $(DRIVECARD) \
		$(SV)/drive_card.h $(SV)/disk_queue.h $(SV)/launch_card.c $(SV)/launch_card.h ../../sd/test/card_model.h $(SDSRC) | build
	$(CC) $(CPPFLAGS) -I$(SD) -I../../sd/test -DC64SD_MKFS=1 $(CFLAGS) -Wno-unused-function -pthread \
		-o $@ drive_save_test.c $(DRIVE) $(DRIVECARD) $(SV)/launch_card.c $(SDSRC)

# The emulated 1541's side of the card (#408), with drive_save_test.c included.
# disk_queue.c is included too, with the other core running in between.
build/drive_1541_test: drive_1541_test.c drive_save_test.c drive_sd_test.c drive_test.c $(SV)/drive_reset.h $(DRIVE) $(DRIVE:.c=.h) \
		$(DRIVECARD) $(SV)/drive_card.h $(SV)/disk_queue.h $(SV)/drive_rom.c $(SV)/drive_rom.h $(SV)/launch_card.c \
		$(SV)/launch_card.h ../../sd/test/card_model.h $(SDSRC) | build
	$(CC) $(CPPFLAGS) -I$(SD) -I../../sd/test -DC64SD_MKFS=1 $(CFLAGS) -Wno-unused-function -pthread \
		-o $@ drive_1541_test.c $(DRIVE) $(SV)/drive_card.c $(SV)/drive_card_raw.c $(SV)/drive_rom.c $(SV)/launch_card.c $(SDSRC)

build/drive_mode_test: drive_mode_test.c $(SV)/drive_mode.c $(SV)/drive_mode.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ drive_mode_test.c $(SV)/drive_mode.c

# The launcher's supervisor side (#97): launch.c and u1401_load.c against a
# model of U1401 and a FAT RAM disk (Compact64Sd, images from tools/sd/test).
# With the virtual Datasette (tape.c) on a port without timing: the .tap
# entries of the launcher (#100).
build/launch_test: launch_test.c $(SV)/launch.c $(SV)/launch.h $(SV)/launch_card.c $(SV)/launch_card.h \
		../../sd/test/card_model.h $(SV)/u1401_load.c $(SV)/u1401_load.h \
		$(SV)/tape.c $(SV)/tape.h $(TAPE)/c64tape.c $(TAPE)/c64tape.h $(LINK)/c64link.h $(SDSRC) | build
	$(CC) $(CPPFLAGS) -I$(LINK) -I$(SD) -I$(TAPE) -I../../sd/test -DC64SD_MKFS=1 $(CFLAGS) -pthread -o $@ launch_test.c \
		$(SV)/launch.c $(SV)/launch_card.c $(SV)/u1401_load.c $(SV)/tape.c $(TAPE)/c64tape.c $(SDSRC)

# The virtual Datasette (#100): tape.c and Compact64Tape on the PIO model
# and the KERNAL loader model of tools/tape/test, .tap files on a FAT RAM disk.
build/tape_test: tape_test.c $(SV)/tape.c $(SV)/tape.h $(SV)/settings.c $(SV)/settings.h $(wildcard $(TAPE)/*.c $(TAPE)/*.h) \
		../../tape/test/pio_sim.h ../../tape/test/kernal.h $(SDSRC) | build
	$(CC) $(CPPFLAGS) -I$(SD) -I$(TAPE) -I../../sd/test -I../../tape/test -DC64SD_MKFS=1 $(CFLAGS) -pthread \
		-o $@ tape_test.c $(SV)/tape.c $(SV)/settings.c $(TAPE)/c64tape.c $(SDSRC)

# The video standard (#156): video_card.c with a model of the card.
build/video_card_test: video_card_test.c $(SV)/video_card.c $(SV)/video_card.h $(SV)/launch_card.c $(SV)/launch_card.h \
		../../sd/test/card_model.h $(SD)/c64set.c $(SD)/c64set.h $(SDSRC) | build
	$(CC) $(CPPFLAGS) -I$(SD) -I../../sd/test -DC64SD_MKFS=1 $(CFLAGS) -pthread -o $@ video_card_test.c \
		$(SV)/video_card.c $(SV)/launch_card.c $(SD)/c64set.c $(SDSRC)

LOAD := ../../../firmware/libraries/Compact64Load/src
build/rom_write_test: rom_write_test.c $(SV)/rom_write.c $(SV)/rom_write.h $(SV)/u1401_load.c $(SV)/u1401_load.h \
		$(U1401)/store.c $(U1401)/store.h $(LOAD)/c64load.c $(LOAD)/c64load.h $(LINK)/c64link.h $(SDSRC) | build
	$(CC) $(CPPFLAGS) -I$(SD) -I$(LINK) -I$(LOAD) -I$(U1401) -DC64SD_MKFS=1 $(CFLAGS) -pthread -o $@ rom_write_test.c \
		$(SV)/rom_write.c $(SV)/u1401_load.c $(U1401)/store.c $(LOAD)/c64load.c $(SDSRC)

# A controller's firmware over SWD (#343): firmware_write.c with the program
# for the target's RAM, on the model of the target.
SWD := ../../../firmware/libraries/Compact64Swd/src
SWDFLASH := ../../../firmware/swd-flash
SWDTEST := ../../swd/test
build/firmware_write_test: firmware_write_test.c $(SV)/firmware_write.c $(SV)/firmware_write.h $(wildcard $(SWD)/*) \
		$(SWDFLASH)/flash.c $(SWDFLASH)/flash.h $(SWDTEST)/target.c $(SWDTEST)/target.h $(SWDTEST)/host/flash_hw.h \
		$(LINK)/c64fwtag.h $(LINK)/c64versions.h $(SDSRC) | build
	$(CC) $(CPPFLAGS) -I$(SD) -I$(LINK) -I$(SWD) -I$(SWDFLASH) -I$(SWDTEST) -I$(SWDTEST)/host -DC64SD_MKFS=1 $(CFLAGS) \
		-pthread -o $@ firmware_write_test.c $(SV)/firmware_write.c $(SWD)/c64swd.c $(SWD)/c64swd_flash.c \
		$(SWDFLASH)/flash.c $(SWDTEST)/target.c $(SDSRC)

# A power cut while the ROM images are written (#111): Compact64RomStore on the
# model of the EEPROM in tools/romstore/test, whose test file is included for it,
# U1401's choice of the images (roms.c) and the supervisor's check (controllers.c).
ROMSTORE := ../../../firmware/libraries/Compact64RomStore/src
ROMTEST := ../../romstore/test
build/power_loss_test: power_loss_test.c $(ROMTEST)/romstore_test.c $(ROMSTORE)/c64romstore.c $(ROMSTORE)/c64romstore.h \
		$(U1401)/roms.c $(U1401)/roms.h $(SV)/controllers.c $(SV)/controllers.h $(wildcard $(LINK)/*.h) | build
	$(CC) $(CPPFLAGS) -I../../clock/test/stub -I$(ROMSTORE) -I$(LINK) -I$(U1401) -I$(ROMTEST) $(CFLAGS) -Wno-unused-function \
		-o $@ power_loss_test.c $(ROMSTORE)/c64romstore.c $(U1401)/roms.c $(SV)/controllers.c

# The SD card as a USB drive (#96): usb_card.c with a model of the card.
build/usb_card_test: usb_card_test.c $(SV)/usb_card.c $(SV)/usb_card.h $(SV)/launch_card.c $(SV)/launch_card.h \
		../../sd/test/card_model.h $(SD)/c64msc.c $(SD)/c64msc.h $(SDSRC) | build
	$(CC) $(CPPFLAGS) -I$(SD) -I../../sd/test -DC64SD_MKFS=1 $(CFLAGS) -pthread -o $@ usb_card_test.c \
		$(SV)/usb_card.c $(SV)/launch_card.c $(SD)/c64msc.c $(SDSRC)

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all clean
