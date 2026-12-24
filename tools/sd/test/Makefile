# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the SD card library (firmware/libraries/Compact64Sd), #96:
#   make -C tools/sd/test          build and run all tests
#   make -C tools/sd/test img      one of them: img, set, fat, msc
# SAN= (empty) builds without the address and undefined-behaviour sanitizers.

LIB := ../../../firmware/libraries/Compact64Sd/src
SAN ?= -fsanitize=address,undefined
CFLAGS ?= -O1 -g
CFLAGS += -std=c11 -Wall -Wextra -Werror $(SAN) -I$(LIB) -DC64SD_MKFS=1 -DC64SD_LOCK_TIMEOUT_MS=50 -pthread
OUT := build

LIBSRC := $(LIB)/c64img.c $(LIB)/c64set.c $(LIB)/c64sd_detect.c $(LIB)/c64sd_card.c \
          $(LIB)/c64sd_disk.c $(LIB)/c64sd_lock.c $(LIB)/c64media.c $(LIB)/c64msc.c $(LIB)/fatfs/ff.c \
          $(LIB)/fatfs/ffunicode.c
HDRS := $(wildcard $(LIB)/*.h $(LIB)/fatfs/*.h) check.h images.h card_model.h

all: test

$(OUT)/test_img: test_img.c $(LIB)/c64img.c $(HDRS)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ test_img.c $(LIB)/c64img.c

$(OUT)/test_set: test_set.c $(LIB)/c64set.c $(LIB)/c64sd_detect.c $(HDRS)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ test_set.c $(LIB)/c64set.c $(LIB)/c64sd_detect.c

$(OUT)/test_fat: test_fat.c $(LIBSRC) $(HDRS)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ test_fat.c $(filter-out $(LIB)/c64sd_detect.c,$(LIBSRC))

$(OUT)/test_msc: test_msc.c $(LIBSRC) $(HDRS)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ test_msc.c $(filter-out $(LIB)/c64sd_detect.c,$(LIBSRC))

img: $(OUT)/test_img
	./$(OUT)/test_img
set: $(OUT)/test_set
	./$(OUT)/test_set
fat: $(OUT)/test_fat
	./$(OUT)/test_fat
msc: $(OUT)/test_msc
	./$(OUT)/test_msc

test: img set fat msc

clean:
	rm -rf $(OUT)

.PHONY: all test img set fat msc clean
