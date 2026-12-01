/*
 * Slyvixen - AVR memory model (what kernel code may assume on this ISA)
 *
 * Code and constants live in flash, a separate address space read with LPM
 * (ELPM past 64 KB). Kernel code never dereferences a flash address: it reads
 * through sly_flash_byte() and keeps flash addresses in sly_addr_t.
 */
#ifndef SLY_ARCH_AVR_H
#define SLY_ARCH_AVR_H

#include <avr/io.h>
#include <avr/pgmspace.h>
#include <stdint.h>

#define SLY_ARCH_FAR (FLASHEND > 0xFFFFUL)     /* > 64 KB of flash: 24-bit addresses, ELPM */

#if SLY_ARCH_FAR
typedef uint32_t sly_addr_t;
#define sly_flash_byte(a) pgm_read_byte_far(a)
#define sly_flash_dword_table(tab, i) pgm_read_dword_far(pgm_get_far_address(tab) + 4u * (i))
#else
typedef uint16_t sly_addr_t;
#define sly_flash_byte(a) pgm_read_byte((uint16_t)(a))
#define sly_flash_dword_table(tab, i) pgm_read_dword(&(tab)[i])
#endif

#endif
