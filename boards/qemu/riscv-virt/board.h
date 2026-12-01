/*
 * Slyvixen board: QEMU riscv32 "virt" (qemu-system-riscv32 -M virt -bios none)
 *
 * The bootloader runs in place from parallel flash bank 0 (0x20000000); the
 * layout (boot log, config, slots) lives on bank 1 (0x22000000), a different
 * chip, which the CFI driver programs while the CPU runs from bank 0. RAM is
 * at 0x80000000; the bootloader keeps the top 1 MB for itself.
 *
 * Until the Kconfig build exists this header is the board's whole config:
 * features not set here take their defaults from include/sly/features.h.
 */
#ifndef BOARD_QEMU_RISCV_VIRT_H
#define BOARD_QEMU_RISCV_VIRT_H

#define SLY_BOARD_NAME      "qemu-riscv-virt"
#define SLY_TARGET          "riscv-virt"        /* images must carry this */

/* memory */
#define SLY_RV_RAM_BASE     0x80000000u
#define SLY_RV_RAM_SIZE     (128u << 20)
#define SLY_RV_LOADER_RAM   0x87F00000u         /* the bootloader's RAM: images and handoffs below */
#define SLY_PFLASH1_BASE    0x22000000u         /* the layout's flash */
#define SLY_PFLASH1_SIZE    (32u << 20)
#define SLY_PFLASH_BLOCK    (256u << 10)        /* QEMU virt's pflash erase block */

/* devices */
#define SLY_NS16550_BASE    0x10000000u
#define SLY_NS16550_CLOCK   3686400u
#define SLY_CLINT_BASE      0x02000000u
#define SLY_CLINT_HZ        10000000u
#define SLY_SIFIVE_TEST     0x00100000u         /* QEMU's test device: reset / power off */

/* features (the rest: features.h defaults) */
#define CONFIG_BAUD         115200
#define CONFIG_BREAK_IN_MS  300
#define CONFIG_IMG_MCUBOOT  1
#define CONFIG_SMP          1

#endif
