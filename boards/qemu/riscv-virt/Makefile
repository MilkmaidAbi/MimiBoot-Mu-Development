# Slyvixen on QEMU riscv32 virt. From the top of the tree:
#     make -f boards/qemu/riscv-virt/Makefile [O=build/qemu-riscv-virt]
# (Until the Kconfig build exists: the kernel list below matches tools/mu/sources.py.)
BOARD   := boards/qemu/riscv-virt
O       ?= build/qemu-riscv-virt
CROSS   ?= riscv64-unknown-elf-
CC      := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
SIZE    := $(CROSS)size

KERNEL  := crypto/hash.c crypto/ed25519.c kernel/image.c state/bootlog.c state/config.c kernel/policy.c \
           proto/recv.c console/console.c kernel/control.c state/grub.c kernel/formats.c state/store.c \
           crypto/ecdsa.c kernel/stage0.c proto/smp.c crypto/enc.c crypto/lms.c kernel/mailbox.c kernel/platform.c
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
