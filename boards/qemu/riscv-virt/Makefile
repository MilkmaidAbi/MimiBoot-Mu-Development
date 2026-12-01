# Slyvixen on QEMU riscv32 virt. From the top of the tree:
#     make -f boards/qemu/riscv-virt/Makefile [O=build/qemu-riscv-virt]
# The kernel's sources come from the Kbuild files.
BOARD   := boards/qemu/riscv-virt
O       ?= build/qemu-riscv-virt
CROSS   ?= riscv64-unknown-elf-
CC      := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
SIZE    := $(CROSS)size
PYTHON  ?= python3

KERNEL  := $(shell $(PYTHON) tools/mu/kbuild.py boot KERNEL_FULL --format make)
ifeq ($(KERNEL),)
$(error tools/mu/kbuild.py gave no sources)
endif
ARCH    := arch/riscv/head.S arch/riscv/boot.c
DRIVERS := drivers/flash/cfi-intel.c drivers/serial/ns16550.c drivers/timer/riscv-clint.c
SRCS    := $(ARCH) $(KERNEL) $(DRIVERS) $(BOARD)/board.c

CFLAGS  := -march=rv32imac_zicsr_zifencei -mabi=ilp32 -Os -g -std=c11 -Wall -Wextra -Wno-unused-parameter \
           -ffunction-sections -fdata-sections -ffreestanding -fno-common \
           -I. -Iinclude -DSLY_CONFIG_HEADER='"$(BOARD)/board.h"'
LDFLAGS := --specs=picolibc.specs -nostartfiles -T $(BOARD)/link.ld -Wl,--gc-sections -Wl,-Map=$(O)/slyvixen.map

all: $(O)/slyvixen.bin

$(O)/slyvixen.elf: $(SRCS) $(BOARD)/board.h $(BOARD)/link.ld
	@mkdir -p $(O)
	$(CC) $(CFLAGS) $(SRCS) $(LDFLAGS) -o $@
	$(SIZE) $@

$(O)/slyvixen.bin: $(O)/slyvixen.elf
	$(OBJCOPY) -O binary $< $@

clean:
	rm -rf $(O)

.PHONY: all clean
