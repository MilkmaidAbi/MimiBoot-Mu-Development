/*
 * Slyvixen - the micro kernel: what to do on a reset
 *
 * The smallest Slyvixen build, for boot regions of a few KB (megaAVR today):
 *
 *   - decide: start the app now, or listen for an upload first
 *   - check:  CRC-32 of the app against the record written at upload time
 *   - start:  hand the app its reset cause and boot flags (arch)
 *
 * plus, when switched on: trial boots (the app must sly_micro_confirm()),
 * staged updates written by the app itself, and the flash service for apps
 * (drivers/flash). No C runtime: no .data, no .bss; all state is on the stack
 * and every constant is in flash. The record formats are in slyvixen/micro.h.
 */
#include <avr/eeprom.h>
#include <avr/io.h>
#include <avr/wdt.h>
#include "sly/micro.h"

#ifndef F_CPU
#error "F_CPU (from the board) is required"
#endif
#if SLY_MICRO_PAGE_SIZE != SPM_PAGESIZE
#error "the page size in soc/microchip/avr/megaavr.toml doesn't match the chip"
#endif

/* ---- CRC-32 (IEEE, as zlib), a nibble at a time ---------------------------------- */
#if CONFIG_VERIFY
/* in flash, after the code: the default linker script puts .progmem *before*
 * .init9, which would move the entry point off the boot reset address */
static const uint32_t crc_tab[16] __attribute__((section(".text.mu_crc_tab"), used)) = {
    0x00000000UL, 0x1DB71064UL, 0x3B6E20C8UL, 0x26D930ACUL, 0x76DC4190UL, 0x6B6B51F4UL, 0x4DB26158UL, 0x5005713CUL,
    0xEDB88320UL, 0xF00F9344UL, 0xD6D6A3E8UL, 0xCB61B38CUL, 0x9B64C2B0UL, 0x86D3D2D4UL, 0xA00AE278UL, 0xBDBDF21CUL,
};
uint32_t sly_micro_crc_flash(sly_addr_t addr, sly_addr_t len) {
    uint32_t c = 0xFFFFFFFFUL;
    while (len--) {
        uint8_t b = sly_flash_byte(addr++);
        c = (c >> 4) ^ sly_flash_dword_table(crc_tab, (c ^ b) & 15);
        c = (c >> 4) ^ sly_flash_dword_table(crc_tab, (c ^ (b >> 4)) & 15);
    }
    return ~c;
}
static uint32_t ee32(uint16_t a) { return eeprom_read_dword((const uint32_t*)a); }

/* ---- the app record ------------------------------------------------------------------ */
void sly_micro_record_write(sly_addr_t len, uint32_t crc) {
    eeprom_update_dword((uint32_t*)(SLY_MICRO_REC_OFF + 2), (uint32_t)len);
    eeprom_update_dword((uint32_t*)(SLY_MICRO_REC_OFF + 6), crc);
#if CONFIG_LITE_TRIAL
    eeprom_update_byte((uint8_t*)(SLY_MICRO_REC_OFF + 10), SLY_MICRO_ST_TRIAL);
    eeprom_update_byte((uint8_t*)(SLY_MICRO_REC_OFF + 11), CONFIG_LITE_TRIES);
#else
    eeprom_update_byte((uint8_t*)(SLY_MICRO_REC_OFF + 10), SLY_MICRO_ST_CONFIRMED);
#endif
    eeprom_update_byte((uint8_t*)(SLY_MICRO_REC_OFF + 0), SLY_MICRO_REC_MAGIC0);
    eeprom_update_byte((uint8_t*)(SLY_MICRO_REC_OFF + 1), SLY_MICRO_REC_MAGIC1);
}
#endif

/* Is there an app worth starting? Sets SLY_MICRO_HF_* flags. Doesn't spend trials. */
static uint8_t app_check(sly_micro_t* s) {
    (void)s;
#if CONFIG_VERIFY
    if (eeprom_read_byte((const uint8_t*)SLY_MICRO_REC_OFF) == SLY_MICRO_REC_MAGIC0 &&
        eeprom_read_byte((const uint8_t*)(SLY_MICRO_REC_OFF + 1)) == SLY_MICRO_REC_MAGIC1) {
        uint32_t len32 = ee32(SLY_MICRO_REC_OFF + 2);
        sly_addr_t len = (sly_addr_t)len32;
        if (len == 0 || len32 > SLY_MICRO_BOOT_START || sly_micro_crc_flash(0, len) != ee32(SLY_MICRO_REC_OFF + 6))
            return 0;
        s->flags |= SLY_MICRO_HF_VERIFIED;
#if CONFIG_LITE_TRIAL
        if (eeprom_read_byte((const uint8_t*)(SLY_MICRO_REC_OFF + 10)) == SLY_MICRO_ST_TRIAL) {
            if (eeprom_read_byte((const uint8_t*)(SLY_MICRO_REC_OFF + 11)) == 0) return 0;     /* never confirmed */
            s->flags |= SLY_MICRO_HF_TRIAL;
        }
#endif
        return 1;
    }
    s->flags |= SLY_MICRO_HF_NO_RECORD;
#endif
    return pgm_read_word(0) != 0xFFFF;
}

/* ---- staged update: the app wrote an image to the upper half --------------------------- */
#if CONFIG_STAGED_UPDATE
#define STAGE_BASE  ((SLY_MICRO_BOOT_START / 2) & ~(uint32_t)(SPM_PAGESIZE - 1))
static uint8_t stage_install(sly_micro_t* s, uint8_t* buf) {
    if (eeprom_read_byte((const uint8_t*)(SLY_MICRO_REC_OFF + 12)) != SLY_MICRO_STAGE_MAGIC) return 0;
    uint32_t len32 = ee32(SLY_MICRO_STAGE_OFF), crc = ee32(SLY_MICRO_STAGE_OFF + 4);
    sly_addr_t len = (sly_addr_t)len32;
    if (len == 0 || len32 > SLY_MICRO_BOOT_START - STAGE_BASE || sly_micro_crc_flash(STAGE_BASE, len) != crc) {
        eeprom_update_byte((uint8_t*)(SLY_MICRO_REC_OFF + 12), 0xFF);   /* nothing (valid) to install */
        return 0;
    }
    /* copy; a power cut here just repeats the copy on the next boot */
    for (sly_addr_t a = 0; a < len; a += SPM_PAGESIZE) {
        for (uint16_t i = 0; i < SPM_PAGESIZE; i++)
            buf[i] = a + i < len ? sly_flash_byte(STAGE_BASE + a + i) : 0xFF;
        sly_micro_page_write(a, buf);
    }
    if (sly_micro_crc_flash(0, len) != crc) return 0;           /* didn't take: try again next boot */
    sly_micro_record_write(len, crc);
    eeprom_update_byte((uint8_t*)(SLY_MICRO_REC_OFF + 12), 0xFF);
    s->flags |= SLY_MICRO_HF_INSTALLED;
    return 1;
}
#endif

/* ---- reset --------------------------------------------------------------------------- */
void sly_micro_main(void) __attribute__((used, noinline));
void sly_micro_main(void) {
    sly_micro_t st;
    sly_micro_t* s = &st;
    uint8_t buf[SPM_PAGESIZE];
    s->top = 0;
    s->idle = 0;
    s->ext = 0;
    s->flags = 0;
    s->mcusr = MCUSR;
    MCUSR = 0;
    wdt_disable();                                       /* a watchdog reset leaves it running */

    volatile uint32_t* req = (volatile uint32_t*)SLY_MICRO_REQ_ADDR;
    volatile uint8_t* go = (volatile uint8_t*)SLY_MICRO_GO_ADDR;
    uint8_t requested = *req == SLY_MICRO_REQ_MAGIC;
    uint8_t run_now = go[0] == 'M' && go[1] == 'u' && (go[2] == 'G' || go[2] == 'R') && (s->mcusr & _BV(WDRF));
    if (run_now) {
        if (go[2] == 'G') s->flags |= SLY_MICRO_HF_UPLOADED;
        s->mcusr = go[3];                                /* the reset the app should hear about */
    }
    *req = 0;
    go[0] = 0;
#if CONFIG_STAGED_UPDATE
    stage_install(s, buf);
#endif
    s->app_ok = app_check(s);
    uint8_t listen;
#if CONFIG_ENTRY == 1                                    /* every reset, except the app's own watchdog */
    listen = !(s->mcusr & _BV(WDRF));
#else                                                    /* reset pin / DTR only */
    listen = (s->mcusr & _BV(EXTRF)) != 0;
#endif
#if CONFIG_APP_REQUEST
    listen |= requested;
#else
    (void)requested;
#endif
    if (run_now) listen = 0;
#if CONFIG_NOAPP_STAY
    if (!s->app_ok) listen = 1;
#endif
#if CONFIG_STK500
    if (listen) sly_micro_loader(s, buf);
#else
    (void)listen;
    (void)buf;
#endif
    if (s->app_ok) sly_micro_start_app(s);
    for (;;) {                                           /* nothing to run and nothing to listen with */
        sly_micro_led_toggle();
        for (volatile uint32_t i = 0; i < F_CPU / 40; i++) {}
    }
}
