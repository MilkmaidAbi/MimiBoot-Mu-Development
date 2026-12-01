/*
 * Slyvixen - what arch/riscv offers a board (machine mode), and what it needs
 */
#ifndef SLY_RISCV_H
#define SLY_RISCV_H

#include "sly/kernel.h"

/* arch/riscv/boot.c: for a board's sly_boot_t (wrap the launches to pass the platform) */
bool  sly_rv_can_start(const sly_image_hdr_t* h);
void* sly_rv_ram_ptr(uint32_t addr, uint32_t len);
int   sly_rv_launch(const sly_platform_t* p, const sly_image_hdr_t* h, uint32_t slot_off, uint32_t slot_size);
int   sly_rv_launch_ram(const sly_platform_t* p, const sly_image_hdr_t* h);
int   sly_rv_fault_slot(void);                  /* for a board's sly_sys_t.fault_slot */
void  sly_rv_fault(void);                       /* head.S's trap entry calls this */

/* the board provides: reset the chip (no return) */
void  sly_rv_reset(void) __attribute__((noreturn));

#endif
