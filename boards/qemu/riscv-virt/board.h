/*
 * Slyvixen board: QEMU riscv32 "virt" (qemu-system-riscv32 -M virt -bios none)
 *
 * The bootloader runs in place from parallel flash bank 0 (0x20000000); the
 * layout (boot log, config, slots) lives on bank 1 (0x22000000), a different
 * chip, which the CFI driver programs while the CPU runs from bank 0. RAM is
 * at 0x80000000; the bootloader keeps the top 1 MB for itself.
 *
 * The hardware only: the options (CONFIG_*) come from Kconfig, in the header
 * MuConfigurator generates, which includes this one (board.toml: header).
 */
#ifndef BOARD_QEMU_RISCV_VIRT_H
#define BOARD_QEMU_RISCV_VIRT_H

#define SLY_BOARD_NAME      "riscv-virt"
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

#endif
