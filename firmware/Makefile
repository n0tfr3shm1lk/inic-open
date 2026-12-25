# SPDX-License-Identifier: GPL-2.0
# Build the bare-metal debug firmware for the iNIC (MIPS32 little-endian).

CROSS_COMPILE ?= mips-openwrt-linux-
CC            := $(CROSS_COMPILE)gcc
LD            := $(CROSS_COMPILE)ld
OBJCOPY       := $(CROSS_COMPILE)objcopy

BUILD_DIR     ?= build
TARGET        ?= $(BUILD_DIR)/firmware.elf
PYTHON        ?= python3
LOAD_ADDR     ?= 0x80001000
FW_NAME       ?= inic-open

CFLAGS  := -Os -std=c11 -Wall -Wextra -ffreestanding -fno-builtin \
           -fno-pic -mno-abicalls -G0 -march=24kc -mabi=32 -EL \
           -DINIC_FW_NAME='"$(FW_NAME)"' \
           -I../include -Isrc
ASFLAGS := $(CFLAGS)
LDFLAGS := -nostdlib -EL -T arch/mips/linker.ld \
           -Wl,--defsym=LOAD_ADDR=$(LOAD_ADDR) -Wl,-Map,$(BUILD_DIR)/firmware.map

SRCS := src/main.c src/proto.c src/image.c src/lzss.c src/util.c src/wifi.c src/wifi53.c src/ap.c src/sta.c src/scan.c src/crypto.c
OBJS := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SRCS)) $(BUILD_DIR)/start.o \
        $(BUILD_DIR)/eth.o $(BUILD_DIR)/mem.o $(BUILD_DIR)/pci.o

RAW_BIN ?= $(BUILD_DIR)/firmware.raw.bin
BOOTROM_BIN ?= $(BUILD_DIR)/firmware.bootrom.bin
IMAGE_BIN ?= $(BUILD_DIR)/firmware.img

.PHONY: all clean size bootrom image

all: $(TARGET) $(BOOTROM_BIN) $(IMAGE_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/start.o: arch/mips/start.S | $(BUILD_DIR)
	$(CC) $(ASFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: src/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

# The crypto code is hot during the 4096-iteration PBKDF2 on a cache-less CPU.
$(BUILD_DIR)/crypto.o: src/crypto.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -O3 -funroll-loops -c $< -o $@

$(BUILD_DIR)/eth.o: arch/mips/eth.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/mem.o: arch/mips/mem.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/pci.o: arch/mips/pci.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET): $(OBJS) arch/mips/linker.ld
	$(CC) $(LDFLAGS) $(OBJS) -o $@

$(RAW_BIN): $(TARGET)
	$(OBJCOPY) -O binary $< $@

bootrom: $(BOOTROM_BIN)

$(BOOTROM_BIN): $(RAW_BIN) ../tools/inic_bootimg.py
	$(PYTHON) ../tools/inic_bootimg.py $(RAW_BIN) $@

image: $(IMAGE_BIN)

$(IMAGE_BIN): $(RAW_BIN) ../tools/inic_image.py
	$(PYTHON) ../tools/inic_image.py pack $(RAW_BIN) $@ \
		--entry $(LOAD_ADDR) --load $(LOAD_ADDR) --comp lzss

size: $(TARGET)
	$(CROSS_COMPILE)size $(TARGET)

clean:
	rm -f $(BUILD_DIR)/*.o $(BUILD_DIR)/*.bin $(BUILD_DIR)/*.img \
		$(BUILD_DIR)/firmware.elf $(BUILD_DIR)/firmware.map
