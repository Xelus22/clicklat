# clicklat for the CH32V307 (bare metal). Same toolchain as x2_mini/fw_v4/dongle/ch32.
#   make         build/clicklat.{elf,bin,hex}
#   make check   host tests, then the real binary in an emulated CH32V307 with a simulated mouse and PC
#   make web     serve the live page on http://localhost:8765
#   make flash   over the board's WCH-Link, needs wlink
TC ?= /bin/qmk_toolchain/bin/riscv32-unknown-elf-
CC = $(TC)gcc
B = build
# 1: the hot code runs from RAM. 0: from flash, measured about 13 % faster on the chip. (make clean when changing a switch)
HOT_RAM ?= 0
# 1: the board times its own hot paths and prints them with 's'
PROFILE ?= 0
# 1: test build that times itself without a mouse, see src/selftest.c
SELFTEST ?= 0
T = $(B)/clicklat

CFLAGS = -march=rv32imac_zicsr_zifencei -mabi=ilp32 -msmall-data-limit=8 -O2 -g -std=gnu11 -ffreestanding -fno-builtin \
	-ffunction-sections -fdata-sections -fno-common -fno-tree-loop-distribute-patterns -Wall -Wextra -MMD \
	-flto -DHOT_RAM=$(HOT_RAM) -DPROFILE=$(PROFILE) -DSELFTEST=$(SELFTEST)
# -flto: calls between files are inlined too, so the linker compiles again and needs the same flags
LDFLAGS = $(filter-out -MMD,$(CFLAGS)) -march=rv32imac_zicsr_zifencei -mabi=ilp32 -nostdlib -nostartfiles -T link.ld -Wl,--gc-sections \
	-Wl,-Map=$(T).map -Wl,--print-memory-usage

OBJ = $(patsubst src/%,$(B)/%.o,$(wildcard src/*.c) src/startup.S)

all: $(T).bin $(T).hex

$(B)/%.o: src/% Makefile
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -c $< -o $@

# the compiler may add calls to memcpy and memset after LTO has already dropped them
$(B)/mem.c.o: CFLAGS += -fno-lto

$(T).elf: $(OBJ) link.ld
	$(CC) $(LDFLAGS) $(OBJ) -lgcc -o $@

# Whole flash pages: wlink silently loses the last word of a file that ends 4 bytes into a 64-byte block (seen 2026-12-27).
$(T).bin: $(T).elf
	$(TC)objcopy -O binary $< $@
	truncate -s %256 $@

$(T).hex: $(T).elf
	$(TC)objcopy -O ihex $< $@

$(B)/test_core: tests/test_core.c src/hid.c src/pair.c src/measure.c src/hid.h src/pair.h src/measure.h
	@mkdir -p $(B)
	gcc -std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -Isrc tests/test_core.c src/hid.c src/pair.c src/measure.c -lm -o $@

check: all $(B)/test_core
	$(B)/test_core
	python3 tests/emu.py $(T).elf

# Serves the page on this computer only; from Windows, WSL forwards localhost.
web:
	@echo "Open http://localhost:8765 in Chrome or Edge"
	python3 -m http.server 8765 --bind 127.0.0.1 -d web

flash: $(T).bin
	wlink flash --address 0x08000000 $(T).bin

clean:
	rm -rf $(B)

.PHONY: all check web flash clean
-include $(wildcard $(B)/*.d)
