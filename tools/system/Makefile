# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Simulation of the whole computer with the project's real sources (#306),
# see README.md.
#   make                    build it and run all scenarios
#   make RUN='map_* -v'     only some of them (system [-v] [-j n] [-p folder] [name...])
#   make build/system       only build it
#
# Needs a C++20 compiler, GNU binutils, Python 3, ca65 and ld65 from cc65 (in
# CC65/bin, or on the PATH) and Verilator (in OSS_CAD_SUITE/bin, or on the
# PATH). x86-64 Linux.

FW := ../../firmware
LIB := $(FW)/libraries
CIA := $(LIB)/Compact64Cia/src
BUS := $(LIB)/Compact64Bus/src
CHIPS := ../cia/third_party/chips
CPLD := ../../hardware/main-board/cpld
B := build
JOBS ?= 2
RUN ?=

ifneq ($(OSS_CAD_SUITE),)
VERILATOR := $(OSS_CAD_SUITE)/bin/verilator
else
VERILATOR := verilator
endif
CA65 := $(if $(CC65),$(CC65)/bin/)ca65
LD65 := $(if $(CC65),$(CC65)/bin/)ld65

# -no-pie: the firmware keeps pointers in 32-bit words, so its data has to be
# in the lower 4 GB. _FORTIFY_SOURCE does not allow longjmp() between stacks.
OPT ?= -O3 -g
COMMON := $(OPT) -fno-pie -fno-strict-aliasing -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0
CFLAGS := $(COMMON) -std=gnu11 -Wall -Wextra
CXXFLAGS := $(COMMON) -std=gnu++20 -D_Alignas=alignas -Wall -Wextra
# The firmware is C and Arduino C++, compiled here as one C++ file each:
# -fpermissive for pointers in 32-bit words and jumps over initialisations.
FWFLAGS := $(COMMON) -std=gnu++20 -fpermissive -w

all: $(B)/system
	./$(B)/system -j $(JOBS) $(RUN)

# ---- The headers of the SDK, one line each ------------------------------------
SDK := Arduino.h pico.h pico/error.h pico/platform.h pico/time.h hardware/clocks.h hardware/dma.h hardware/gpio.h hardware/pio.h \
       hardware/pwm.h hardware/sync.h hardware/timer.h hardware/vreg.h hardware/structs/busctrl.h \
       hardware/address_mapped.h hardware/i2c.h hardware/irq.h hardware/structs/i2c.h hardware/structs/io_bank0.h \
       hardware/structs/pads_bank0.h hardware/structs/resets.h pico/bootrom.h \
       hardware/structs/nvic.h hardware/structs/qmi.h hardware/structs/sio.h hardware/structs/syscfg.h
STUBS := $(addprefix $(B)/sdk/,$(SDK))
$(STUBS):
	@mkdir -p $(@D)
	echo '#include "sdk.h"' > $@

# ---- ROM images ----------------------------------------------------------------
$(B)/bringup.h: $(wildcard $(FW)/bringup-rom/*.s $(FW)/bringup-rom/*.inc $(FW)/bringup-rom/*.cfg $(FW)/bringup-rom/*.py)
	python3 -I $(FW)/bringup-rom/build.py $(B)
$(B)/basic.bin: programs/patterns.py
	@mkdir -p $(B)
	python3 -I $< $(B)
$(B)/map-kernal.bin $(B)/map-ultimax.bin: programs/memmap.s programs/kernal.cfg
	@mkdir -p $(B)
	$(CA65) -o $(@:.bin=.o) $(if $(findstring ultimax,$@),-D ULTIMAX) $<
	$(LD65) -C programs/kernal.cfg -o $@ $(@:.bin=.o)
$(B)/serial-kernal.bin: programs/serial.s programs/kernal.cfg
	@mkdir -p $(B)
	$(CA65) -o $(@:.bin=.o) $<
	$(LD65) -C programs/kernal.cfg -o $@ $(@:.bin=.o)
$(B)/vector-kernal.bin: programs/vector.s programs/kernal.cfg
	@mkdir -p $(B)
	$(CA65) -o $(@:.bin=.o) $<
	$(LD65) -C programs/kernal.cfg -o $@ $(@:.bin=.o)
$(B)/cd-kernal.bin: programs/serial.s programs/kernal.cfg
	@mkdir -p $(B)
	$(CA65) -o $(@:.bin=.o) -D CHANGE $<
	$(LD65) -C programs/kernal.cfg -o $@ $(@:.bin=.o)
$(B)/list-kernal.bin: programs/serial.s programs/kernal.cfg
	@mkdir -p $(B)
	$(CA65) -o $(@:.bin=.o) -D LISTING $<
	$(LD65) -C programs/kernal.cfg -o $@ $(@:.bin=.o)
$(B)/swap-kernal.bin: programs/serial.s programs/kernal.cfg
	@mkdir -p $(B)
	$(CA65) -o $(@:.bin=.o) -D CHANGE -D SWAP $<
	$(LD65) -C programs/kernal.cfg -o $@ $(@:.bin=.o)
$(B)/save-kernal.bin: programs/serial.s programs/kernal.cfg
	@mkdir -p $(B)
	$(CA65) -o $(@:.bin=.o) -D CHANGE -D SAVING $<
	$(LD65) -C programs/kernal.cfg -o $@ $(@:.bin=.o)
$(B)/fast-kernal.bin: programs/fast.s programs/kernal.cfg
	@mkdir -p $(B)
	$(CA65) -o $(@:.bin=.o) $<
	$(LD65) -C programs/kernal.cfg -o $@ $(@:.bin=.o)
# Our own ROM for the emulated 1541 (#408).
ROM1541 := ../drive1541/test
$(B)/1541.bin: $(ROM1541)/rom.s $(ROM1541)/rom.cfg programs/drive_rom.py
	@mkdir -p $(B)
	$(CA65) -o $(B)/1541.o $<
	$(LD65) -C $(ROM1541)/rom.cfg -o $(B)/1541-raw.bin $(B)/1541.o
	python3 -I programs/drive_rom.py $(B)/1541-raw.bin $@
$(B)/loaded.prg: programs/loaded.s programs/loaded.cfg
	@mkdir -p $(B)
	$(CA65) -o $(B)/loaded.o $<
	$(LD65) -C programs/loaded.cfg -o $@ $(B)/loaded.o
$(B)/test.d64: programs/make_d64.py $(B)/loaded.prg
	python3 -I $< $(B)/loaded.prg $@
$(B)/disk2.d64: programs/make_d64.py $(B)/loaded.prg
	python3 -I $< $(B)/loaded.prg $@ PART2 D2
$(B)/game.prg: programs/serial.s programs/loaded-basic.cfg
	@mkdir -p $(B)
	$(CA65) -o $(@:.prg=.o) -D SWAP -D LAUNCHED $<
	$(LD65) -C programs/loaded-basic.cfg -o $@ $(@:.prg=.o)
$(B)/disk1.d64: programs/make_d64.py $(B)/game.prg $(B)/loaded.prg
	python3 -I $< $(B)/game.prg $@ GAME D1 $(B)/loaded.prg TEST
$(B)/images.h: $(B)/basic.bin $(B)/map-ultimax.bin $(B)/loaded.prg $(B)/test.d64 programs/c_arrays.py
	python3 -I programs/c_arrays.py $@ image_roml=$(B)/roml.bin image_romh=$(B)/romh.bin image_ultimax=$(B)/map-ultimax.bin \
	    image_loaded=$(B)/loaded.prg image_d64=$(B)/test.d64
$(B)/os-kernal.bin: programs/os.s programs/os.cfg
	@mkdir -p $(B)
	$(CA65) -o $(@:.bin=.o) $<
	$(LD65) -C programs/os.cfg -o $@ $(@:.bin=.o)
$(B)/os-char.bin: programs/os_font.py $(B)/bringup.h
	python3 -I $< $(B)/bringup-char.bin $@
$(B)/loaded-basic.prg $(B)/loaded-tape.prg: programs/loaded.s programs/loaded-basic.cfg
	@mkdir -p $(B)
	$(CA65) -o $(@:.prg=.o) -D BASIC $(if $(findstring tape,$@),-D SHORT) $<
	$(LD65) -C programs/loaded-basic.cfg -o $@ $(@:.prg=.o)
$(B)/media_images.h: $(B)/test.d64 $(B)/disk1.d64 $(B)/disk2.d64 $(B)/game.prg $(B)/loaded.prg $(B)/loaded-basic.prg $(B)/loaded-tape.prg $(B)/os-char.bin $(B)/os-kernal.bin \
		$(B)/basic.bin $(B)/1541.bin programs/c_arrays.py
	python3 -I programs/c_arrays.py $@ image_rom_1541=$(B)/1541.bin image_basic_prg=$(B)/loaded-basic.prg image_tape_prg=$(B)/loaded-tape.prg \
	    image_os_font=$(B)/os-char.bin image_card_d64=$(B)/test.d64 image_disk2_d64=$(B)/disk2.d64 \
	    image_part=$(B)/loaded.prg image_disk1_d64=$(B)/disk1.d64 image_game=$(B)/game.prg \
	    image_rom_basic=$(B)/basic.bin image_rom_kernal=$(B)/os-kernal.bin image_rom_char=$(B)/os-char.bin
$(B)/launcher/launcher.h: $(wildcard $(FW)/launcher/*.*)
	@mkdir -p $(@D)
	python3 -I $(FW)/launcher/build.py $(@D)
$(B)/rom-os/u1401_rom_image.h: $(B)/os-kernal.bin $(B)/os-char.bin $(B)/basic.bin $(FW)/u1401/rom_image.py
	U1401_BASIC=$(B)/basic.bin U1401_KERNAL=$< U1401_CHAR=$(B)/os-char.bin \
	    python3 -I $(FW)/u1401/rom_image.py $(@D)
# A build without ROM images.
$(B)/rom-stubs/u1401_rom_image.h: $(FW)/u1401/rom_image.py
	env -u U1401_BASIC -u U1401_KERNAL -u U1401_CHAR python3 -I $< $(@D)
# As firmware/build.sh does for the board build.
$(B)/rom/u1401_rom_image.h: $(B)/bringup.h $(B)/basic.bin $(FW)/u1401/rom_image.py
	U1401_BASIC=$(B)/basic.bin U1401_KERNAL=$(B)/bringup-kernal.bin U1401_CHAR=$(B)/bringup-char.bin \
	    python3 -I $(FW)/u1401/rom_image.py $(@D)
$(B)/rom-%/u1401_rom_image.h: $(B)/%-kernal.bin $(B)/bringup.h $(B)/basic.bin $(FW)/u1401/rom_image.py
	U1401_BASIC=$(B)/basic.bin U1401_KERNAL=$< U1401_CHAR=$(B)/bringup-char.bin \
	    python3 -I $(FW)/u1401/rom_image.py $(@D)

# ---- The build IDs (#358), as firmware/build.sh makes them, with other options ---------
$(B)/id/%/c64build_id.h: $(FW)/build_id.py $(wildcard $(FW)/u1401/* $(FW)/cia/* $(LIB)/*/src/*)
	python3 -I $< $(@D) $* $(if $(filter supervisor,$*),,--option simulation)
	touch $@

# ---- The controllers' firmware, one object each ------------------------------------
# Only its Firmware struct stays visible, as two of them have the same names. Its
# variables get sections of their own, for start_firmware() in machine.cpp.
FWDEPS := Makefile rp2350/rp2350.h rp2350/sdk.h rp2350/firmware.h $(STUBS)
FWINC := -Irp2350 -I$(B)/sdk -I$(BUS) -I$(LIB)/Compact64Link/src -I$(LIB)/Compact64RomStore/src \
         -I$(LIB)/Compact64Load/src
define seal
	ld -r --force-group-allocation -o $@.all.o $@.tmp.o $(2)
	objcopy --keep-global-symbol=$(1) --rename-section .data=fwdata_$(1) --rename-section .bss=fwbss_$(1) $@.all.o $@
	rm $@.tmp.o $@.all.o
endef
U1401 := $(wildcard $(FW)/u1401/*.c $(FW)/u1401/*.h $(FW)/u1401/*.ino $(BUS)/*.h)
$(B)/fw_u1401.o: ROM := rom
$(B)/fw_u1401_writes.o: ROM := rom
$(B)/fw_u1401_writes.o: DEFS := -DBUS_BANK_SOURCE=1
$(B)/fw_u1401_vector.o: ROM := rom-vector
$(B)/fw_u1401_vector.o: DEFS := -DBUS_BANK_SOURCE=1
$(B)/fw_u1401_map.o: ROM := rom-map
$(B)/fw_u1401_serial.o: ROM := rom-serial
$(B)/fw_u1401_os.o: ROM := rom-os
$(B)/fw_u1401_cd.o: ROM := rom-cd
$(B)/fw_u1401_list.o: ROM := rom-list
$(B)/fw_u1401_swap.o: ROM := rom-swap
$(B)/fw_u1401_save.o: ROM := rom-save
$(B)/fw_u1401_fast.o: ROM := rom-fast
$(B)/fw_u1401_stubs.o: ROM := rom-stubs
$(B)/fw_u1401_stubs.o: $(B)/rom-stubs/u1401_rom_image.h
$(B)/fw_u1401_cd.o: $(B)/rom-cd/u1401_rom_image.h
$(B)/fw_u1401_list.o: $(B)/rom-list/u1401_rom_image.h
$(B)/fw_u1401_swap.o: $(B)/rom-swap/u1401_rom_image.h
$(B)/fw_u1401_save.o: $(B)/rom-save/u1401_rom_image.h
$(B)/fw_u1401_fast.o: $(B)/rom-fast/u1401_rom_image.h
$(B)/fw_u1401_os.o: $(B)/rom-os/u1401_rom_image.h
$(B)/fw_u1401.o $(B)/fw_u1401_writes.o: $(B)/rom/u1401_rom_image.h
$(B)/fw_u1401_map.o: $(B)/rom-map/u1401_rom_image.h
$(B)/fw_u1401_vector.o: $(B)/rom-vector/u1401_rom_image.h
$(B)/fw_u1401_serial.o: $(B)/rom-serial/u1401_rom_image.h
$(B)/fw_u1401.o $(B)/fw_u1401_writes.o $(B)/fw_u1401_vector.o $(B)/fw_u1401_map.o $(B)/fw_u1401_serial.o $(B)/fw_u1401_os.o $(B)/fw_u1401_cd.o $(B)/fw_u1401_list.o $(B)/fw_u1401_swap.o $(B)/fw_u1401_save.o $(B)/fw_u1401_fast.o $(B)/fw_u1401_stubs.o: rp2350/fw_u1401.cpp $(B)/id/u1401/c64build_id.h eeprom.h $(wildcard $(LIB)/Compact64RomStore/src/*) $(U1401) $(FWDEPS)
	$(CXX) $(FWFLAGS) $(FWINC) -I. -I$(FW)/u1401 -I$(B)/id/u1401 -I$(B)/$(ROM) -DU1401_BOARD=1 $(DEFS) -DFW_NAME=$(basename $(@F)) \
	    -c -o $@.tmp.o $<
	$(call seal,$(basename $(@F)))
CIASRC := $(wildcard $(FW)/cia/* $(CIA)/*.c $(CIA)/*.h)
$(B)/fw_cia1.o $(B)/fw_cia2.o: $(B)/fw_cia%.o: rp2350/fw_cia.cpp $(B)/id/cia/c64build_id.h $(CIASRC) $(FWDEPS)
	$(CXX) $(FWFLAGS) $(FWINC) -I$(CIA) -I$(FW)/cia -I$(B)/id/cia -DCIA_LINK=1 -DCIA_WATCH_HOOK=1 \
	    -DCIA_UNIT=$* -DFW_NAME=fw_cia$* -c -o $@.tmp.o $<
	$(call seal,fw_cia$*)
SVSRC := $(wildcard $(FW)/supervisor/*)
DRV := $(LIB)/Compact64Drive/src
DRVOBJS := $(addprefix $(B)/,drive1541.o disk1541.o gcr1541.o)
$(DRVOBJS): $(B)/%.o: $(DRV)/%.c $(wildcard $(DRV)/*.h)
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -c -o $@ $<
$(B)/fw_drive.o: rp2350/fw_drive.cpp rp2350/drive_board.h $(SVSRC) $(DRVOBJS) $(FWDEPS)
	$(CXX) $(FWFLAGS) $(FWINC) -DSV_DRIVE=1 -I$(FW)/supervisor -I$(DRV) -c -o $@.tmp.o $<
	$(call seal,fw_drive,$(DRVOBJS))

# ---- U301 ------------------------------------------------------------------------------
$(B)/u301/Vu301.mk: $(CPLD)/u301.v $(CPLD)/casram_delay.v
	@mkdir -p $(B)/u301
	$(VERILATOR) --cc --Mdir $(B)/u301 --top-module u301 -Wno-fatal $^
	$(VERILATOR) --getenv VERILATOR_ROOT > $(B)/u301/root
$(B)/u301.o: u301.cpp u301.h $(B)/u301/Vu301.mk
	V=$$(cat $(B)/u301/root); $(CXX) $(COMMON) -std=gnu++20 -I$(B)/u301 -I$$V/include -I$$V/include/vltstd -c -o $@ u301.cpp
$(B)/libu301.a: $(B)/u301/Vu301.mk
	V=$$(cat $(B)/u301/root); cd $(B)/u301 && rm -f *.o && \
	    $(CXX) $(COMMON) -std=gnu++20 -w -I. -I$$V/include -I$$V/include/vltstd -c \
	    Vu301*.cpp $$V/include/verilated.cpp $$(ls $$V/include/verilated_threads.cpp)
	rm -f $@
	ar rcs $@ $(B)/u301/*.o

# ---- The rest -----------------------------------------------------------------------------
INC := -DSV_DRIVE=1 -I. -I$(B) -I$(B)/id/supervisor -I$(CIA) -I$(BUS) -I$(CHIPS) -I$(FW)/supervisor -I$(LIB)/Compact64Link/src
HEADERS := machine.h eeprom.h vic.h u301.h rp2350/rp2350.h rp2350/firmware.h rp2350/drive_board.h $(wildcard $(FW)/supervisor/*.h) $(CIA)/cia6526.h
$(B)/main.o $(B)/controllers.o: $(B)/id/supervisor/c64build_id.h
$(B)/main.o: $(B)/bringup.h $(B)/images.h
$(B)/%.o: %.cpp $(HEADERS)
	@mkdir -p $(B)
	$(CXX) $(CXXFLAGS) $(INC) -c -o $@ $<
$(B)/rp2350.o: rp2350/rp2350.cpp rp2350/rp2350.h
	@mkdir -p $(B)
	$(CXX) $(CXXFLAGS) -c -o $@ $<
$(B)/cpu.o: cpu.c $(CHIPS)/m6502.h
	@mkdir -p $(B)
	$(CC) $(CFLAGS) $(INC) -c -o $@ $<
$(B)/startup.o: $(FW)/supervisor/startup.c $(HEADERS)
	@mkdir -p $(B)
	$(CC) $(CFLAGS) $(INC) -c -o $@ $<
# The supervisor's side of the link, once it is there.
$(B)/controllers.o: $(FW)/supervisor/controllers.c $(HEADERS)
	@mkdir -p $(B)
	$(CC) $(CFLAGS) $(INC) -c -o $@ $<
$(B)/cia6526.o: $(CIA)/cia6526.c $(CIA)/cia6526.h
	@mkdir -p $(B)
	$(CC) $(CFLAGS) $(INC) -c -o $@ $<

# The supervisor's media side.
SD := $(LIB)/Compact64Sd/src
TAPE := $(LIB)/Compact64Tape/src
SWD := $(LIB)/Compact64Swd/src
SWDTEST := ../swd/test
MEDIASRC := $(addprefix $(FW)/supervisor/,drive_card.c drive_card_raw.c drive_rom.c drive_mode.c disk_queue.c disk_write.c d64.c launch.c launch_card.c u1401_load.c tape.c rom_write.c) \
            $(FW)/supervisor/firmware_write.c $(SWD)/c64swd.c $(SWD)/c64swd_flash.c $(FW)/swd-flash/flash.c \
            $(SWDTEST)/target.c $(TAPE)/c64tape.c \
            $(addprefix $(SD)/,c64img.c c64media.c c64sd_lock.c c64sd_disk.c c64sd_card.c c64sd_detect.c fatfs/ff.c \
            fatfs/ffunicode.c)
MEDIAOBJS := $(addprefix $(B)/,media.o chips.o media_scenarios.o fw_u1401_os.o fw_u1401_cd.o fw_u1401_list.o fw_u1401_swap.o fw_u1401_save.o fw_u1401_fast.o fw_u1401_stubs.o \
             $(addprefix media/,$(notdir $(MEDIASRC:.c=.o))))
MEDIAINC := $(INC) -I$(SWD) -I$(SWDTEST) -I$(SWDTEST)/host -I$(FW)/swd-flash -I$(B)/launcher -I$(SD) -I$(TAPE) -I../sd/test -I../tape/test -DC64SD_MKFS=1 -pthread
$(B)/media.o: media.c media.h $(B)/launcher/launcher.h $(HEADERS) ../sd/test/card_model.h $(wildcard ../tape/test/*.h)
	$(CC) $(CFLAGS) -Wno-unused-function $(MEDIAINC) -c -o $@ $<
$(B)/chips.o: chips.c chips.h $(HEADERS) $(SWDTEST)/target.h $(SWDTEST)/host/flash_hw.h $(FW)/swd-flash/flash.h $(wildcard $(SWD)/*.h)
	$(CC) $(CFLAGS) $(MEDIAINC) -c -o $@ $<
$(B)/media.o: chips.h
$(B)/media_scenarios.o: $(B)/media_images.h media.h chips.h scenarios.h
$(B)/media_scenarios.o: INC += -I$(SWD)
$(B)/main.o: scenarios.h
vpath %.c $(sort $(dir $(MEDIASRC)))
$(B)/media/%.o: %.c $(HEADERS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(MEDIAINC) -c -o $@ $<

OBJS := $(MEDIAOBJS) $(addprefix $(B)/,main.o machine.o eeprom.o vic.o u301.o rp2350.o cpu.o startup.o cia6526.o \
        fw_u1401.o fw_u1401_writes.o fw_u1401_vector.o fw_u1401_map.o fw_u1401_serial.o fw_cia1.o \
        fw_cia2.o fw_drive.o $(if $(wildcard $(FW)/supervisor/controllers.c),controllers.o))
$(B)/system: $(OBJS) $(B)/libu301.a
	$(CXX) $(COMMON) -no-pie -o $@ $(OBJS) $(B)/libu301.a -pthread

clean:
	rm -rf $(B)

.PHONY: all clean
