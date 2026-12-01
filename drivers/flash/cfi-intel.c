/*
 * Slyvixen - parallel NOR flash, CFI Intel/Sharp command set
 *
 * One driver, any number of chips: each sly_flash_t points at a
 * sly_cfi_flash_t (its base address and erase block) through .priv, and the
 * operations take the device. The bus is 32 bits wide with two x16 chips side
 * by side (as QEMU's virt machine models it): every command is sent to both.
 *
 * Commands: 0x40 word program, 0x20 + 0xD0 block erase, 0x70 read status,
 * 0x50 clear status, 0xFF back to reading. Status bit 7 is "ready"; bits
 * 1, 3, 4, 5 are lock / Vpp / program / erase errors.
 *
 * The CPU must not be running from the chip it programs (a chip in command
 * mode doesn't return code): put the bootloader on another chip, or run this
 * driver from RAM. Every write is read back.
 */
#include "sly/cfi.h"
#include <string.h>

#define CMD(c)      ((uint32_t)(c) * 0x00010001u)
#define ST_READY    CMD(0x80)
#define ST_ERRORS   CMD(0x3A)
#define WAIT_LIMIT  50000000u

static volatile uint32_t* word_at(const sly_cfi_flash_t* c, uint32_t off) {
    return (volatile uint32_t*)(uintptr_t)(c->base + off);
}

static int wait_ready(volatile uint32_t* a) {
    for (uint32_t n = 0; n < WAIT_LIMIT; n++) {
        *a = CMD(0x70);
        uint32_t st = *a;
        if ((st & ST_READY) == ST_READY) {
            int rc = (st & ST_ERRORS) ? SLY_E_IO : SLY_OK;
            if (rc != SLY_OK) *a = CMD(0x50);
            *a = CMD(0xFF);
            return rc;
        }
    }
    *a = CMD(0xFF);
    return SLY_E_TIMEOUT;
}

int sly_cfi_read(const sly_flash_t* f, uint32_t off, void* buf, size_t len) {
    const sly_cfi_flash_t* c = f->priv;
    if (off > c->size || len > c->size - off) return SLY_E_BADARG;
    memcpy(buf, (const void*)(uintptr_t)(c->base + off), len);
    return SLY_OK;
}

int sly_cfi_program(const sly_flash_t* f, uint32_t off, const void* buf, size_t len) {
    const sly_cfi_flash_t* c = f->priv;
    if (off > c->size || len > c->size - off || (off & 3) || (len & 3)) return SLY_E_BADARG;
    const uint8_t* src = buf;
    for (size_t i = 0; i < len; i += 4) {
        uint32_t want;
        memcpy(&want, src + i, 4);
        volatile uint32_t* a = word_at(c, off + (uint32_t)i);
        uint32_t old = *a;
        if (want == 0xFFFFFFFFu || old == want) continue;   /* programs nothing / already holds it */
        *a = CMD(0x40);
        *a = want;
        int rc = wait_ready(a);
        if (rc != SLY_OK) return rc;
        if (*a != (old & want)) return SLY_E_IO;            /* NOR: bits only go 1 -> 0 */
    }
    return SLY_OK;
}

/* erase every block [off, off + len) touches: regions must start and end on blocks */
int sly_cfi_erase(const sly_flash_t* f, uint32_t off, size_t len) {
    const sly_cfi_flash_t* c = f->priv;
    if (off > c->size || len > c->size - off) return SLY_E_BADARG;
    uint32_t end = off + (uint32_t)len;
    for (uint32_t blk = off - off % c->block; blk < end; blk += c->block) {
        volatile uint32_t* a = word_at(c, blk);
        *a = CMD(0x20);
        *a = CMD(0xD0);
        int rc = wait_ready(a);
        if (rc != SLY_OK) return rc;
        for (uint32_t i = 0; i < c->block; i += 4)
            if (*word_at(c, blk + i) != 0xFFFFFFFFu) return SLY_E_IO;
    }
    return SLY_OK;
}
