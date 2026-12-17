# SPDX-License-Identifier: GPL-2.0
CC ?= gcc
PYTHON ?= python3
CFLAGS ?= -O2 -std=c11 -Wall -Wextra -Iinclude -Ifirmware/src

BUILD := build

.PHONY: all tools test firmware-mips clean

all: tools

tools: $(BUILD)/inicctl $(BUILD)/inic_boot

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/inicctl: tools/inicctl.c include/inic_proto.h | $(BUILD)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD)/inic_boot: tools/inic_boot.c | $(BUILD)
	$(CC) $(CFLAGS) -D_GNU_SOURCE $< -o $@

$(BUILD)/test_image: tests/test_image.c firmware/src/image.c firmware/src/lzss.c firmware/src/util.c include/inic_image.h | $(BUILD)
	$(CC) $(CFLAGS) $^ -o $@

$(BUILD)/test_proto: tests/test_proto.c firmware/src/proto.c firmware/src/image.c firmware/src/lzss.c firmware/src/util.c include/inic_proto.h include/inic_image.h firmware/src/proto.h | $(BUILD)
	$(CC) $(CFLAGS) $< firmware/src/proto.c firmware/src/image.c firmware/src/lzss.c firmware/src/util.c -o $@

$(BUILD)/test_ap: tests/test_ap.c firmware/src/ap.c firmware/src/util.c firmware/src/ap.h include/inic_proto.h | $(BUILD)
	$(CC) $(CFLAGS) $< firmware/src/ap.c firmware/src/util.c -o $@

$(BUILD)/test_raw.bin: | $(BUILD)
	$(PYTHON) -c 'd=(b"open-inic-debug-"*100 + bytes(range(256))*8 + b"\0"*4096 + b"ABABAB"*300); open("$@","wb").write(d)'

test: $(BUILD)/test_image $(BUILD)/test_proto $(BUILD)/test_ap $(BUILD)/test_raw.bin
	$(PYTHON) tools/inic_image.py pack $(BUILD)/test_raw.bin $(BUILD)/test_lzss.img --comp lzss
	$(PYTHON) tools/inic_image.py pack $(BUILD)/test_raw.bin $(BUILD)/test_raw.img --comp raw
	$(PYTHON) tools/inic_image.py info $(BUILD)/test_lzss.img
	$(PYTHON) tools/inic_image.py unpack $(BUILD)/test_lzss.img $(BUILD)/test_out.bin
	cmp $(BUILD)/test_raw.bin $(BUILD)/test_out.bin
	$(BUILD)/test_image $(BUILD)/test_raw.bin $(BUILD)/test_lzss.img
	$(BUILD)/test_image $(BUILD)/test_raw.bin $(BUILD)/test_raw.img
	$(BUILD)/test_proto
	$(BUILD)/test_ap

firmware-mips:
	$(MAKE) -C firmware CROSS_COMPILE=$(CROSS_COMPILE)

clean:
	rm -f $(BUILD)/*
	$(MAKE) -C firmware clean
