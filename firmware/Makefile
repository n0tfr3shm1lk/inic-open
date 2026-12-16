# SPDX-License-Identifier: GPL-2.0
# Build the bare-metal debug firmware for the iNIC (MIPS32 little-endian).

CROSS_COMPILE ?= mips-openwrt-linux-
CC            := $(CROSS_COMPILE)gcc
LD            := $(CROSS_COMPILE)ld
OBJCOPY       := $(CROSS_COMPILE)objcopy

BUILD_DIR     ?= build
TARGET        ?= $(BUILD_DIR)/firmware.elf
PYTHON        ?= python3

CFLAGS  := -Os -std=c11 -Wall -Wextra -ffreestanding -fno-builtin \
           -fno-pic -mno-abicalls -G0 -march=24kc -mabi=32 -EL \
           -I../include -Isrc
ASFLAGS := $(CFLAGS)
LDFLAGS := -nostdlib -EL -T arch/mips/linker.ld -Wl,-Map,$(BUILD_DIR)/firmware.map

SRCS := src/main.c src/proto.c src/image.c src/lzss.c src/util.c
OBJS := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SRCS)) $(BUILD_DIR)/start.o \
        $(BUILD_DIR)/eth.o

BOOTROM_BIN ?= $(BUILD_DIR)/firmware.bootrom.bin

.PHONY: all clean size bootrom

all: $(TARGET) $(BOOTROM_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/start.o: arch/mips/start.S | $(BUILD_DIR)
	$(CC) $(ASFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: src/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/eth.o: arch/mips/eth.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET): $(OBJS) arch/mips/linker.ld
	$(CC) $(LDFLAGS) $(OBJS) -o $@

bootrom: $(BOOTROM_BIN)

$(BOOTROM_BIN): $(TARGET) ../tools/inic_bootimg.py
	$(OBJCOPY) -O binary $(TARGET) $(BUILD_DIR)/firmware.raw.bin
	$(PYTHON) ../tools/inic_bootimg.py $(BUILD_DIR)/firmware.raw.bin $@

size: $(TARGET)
	$(CROSS_COMPILE)size $(TARGET)

clean:
	rm -f $(BUILD_DIR)/*.o $(BUILD_DIR)/firmware.elf $(BUILD_DIR)/firmware.map $(BUILD_DIR)/firmware.raw.bin $(BUILD_DIR)/firmware.bootrom.bin
