/*
 * Slyvixen - parallel NOR flash with the CFI Intel/Sharp command set
 * (drivers/flash/cfi-intel.c). A board declares one sly_cfi_flash_t per chip
 * and makes a device of each:
 *
 *     static const sly_cfi_flash_t bank1 = { .base = 0x22000000, .size = 32 << 20, .block = 256 << 10 };
 *     static const sly_flash_t pflash1 = SLY_CFI_FLASH("pflash1", &bank1, 0x22000000);
 */
#ifndef SLY_CFI_H
#define SLY_CFI_H

#include "sly/kernel.h"

typedef struct {
    uint32_t base;      /* CPU address of the chip */
    uint32_t size;      /* bytes */
    uint32_t block;     /* erase block */
} sly_cfi_flash_t;

int sly_cfi_read(const sly_flash_t* f, uint32_t off, void* buf, size_t len);
int sly_cfi_erase(const sly_flash_t* f, uint32_t off, size_t len);
int sly_cfi_program(const sly_flash_t* f, uint32_t off, const void* buf, size_t len);

/* xip: the CPU address code runs from (the chip's base), or SLY_NO_XIP */
#define SLY_CFI_FLASH(nm, chip, xip) \
    { .name = (nm), .read = sly_cfi_read, .erase = sly_cfi_erase, .program = sly_cfi_program, \
      .xip_base = (xip), .priv = (chip) }

#endif
