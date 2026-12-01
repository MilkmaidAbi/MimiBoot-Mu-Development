/*
 * Slyvixen - STK500v1 uploads (the micro kernel's protocol: avrdude -c arduino,
 * the Arduino IDE). Written from Atmel's AVR061; no code from other bootloaders.
 *
 * Nothing heard for CONFIG_TIMEOUT_MS: start the app (from a real reset), or,
 * with no app, keep listening (CONFIG_NOAPP_STAY) or reset.
 */
#include <avr/eeprom.h>
#include "sly/micro.h"

#if CONFIG_STK500

#define STK_OK          0x10
#define STK_INSYNC      0x14
#define STK_NOSYNC      0x15
#define CRC_EOP         0x20

#define TICKS(ms)       ((uint16_t)((uint32_t)(ms) * SLY_MICRO_TICK_HZ / 1000))

static uint8_t getch(sly_micro_t* s) {
    for (;;) {
        if (sly_micro_uart_ready()) {
            s->idle = 0;
            return sly_micro_uart_getc();
        }
        if (sly_micro_tick()) {
            if ((s->idle & 7) == 0) sly_micro_led_toggle();
            if (++s->idle >= TICKS(CONFIG_TIMEOUT_MS)) {
                if (s->app_ok) sly_micro_reset_into_app(s, 'R');    /* nobody came: run the app */
                s->idle = 0;
#if !CONFIG_NOAPP_STAY
                sly_micro_reset_now();
#endif
            }
        }
    }
}

static void skip(sly_micro_t* s, uint8_t n) { while (n--) getch(s); }

static void sync_ok(sly_micro_t* s) {
    if (getch(s) != CRC_EOP) {                              /* lost sync: start over */
        sly_micro_uart_putc(STK_NOSYNC);
        sly_micro_reset_now();
    }
    sly_micro_uart_putc(STK_INSYNC);
}

void sly_micro_loader(sly_micro_t* s, uint8_t* buf) {
    uint16_t word = 0;
    sly_micro_uart_init();
    sly_micro_tick_init();
    sly_micro_led_on();
    for (;;) {
        uint8_t ch = getch(s);
#if SLY_ARCH_FAR
        sly_addr_t addr = ((uint32_t)s->ext << 16) | ((uint32_t)word << 1);
#else
        sly_addr_t addr = (sly_addr_t)(word << 1);
#endif
        if (ch == 'A') {                                     /* GET_PARAMETER */
            uint8_t p = getch(s);
            sync_ok(s);
            sly_micro_uart_putc(p == 0x81 ? 8 : p == 0x82 ? 1 : 3);     /* SW major/minor, else "3" */
        } else if (ch == 'B') {                              /* SET_DEVICE */
            skip(s, 20);
            sync_ok(s);
        } else if (ch == 'E') {                              /* SET_DEVICE_EXT */
            skip(s, 5);
            sync_ok(s);
        } else if (ch == 'U') {                              /* LOAD_ADDRESS: a word address */
            word = getch(s);
            word |= (uint16_t)getch(s) << 8;
            sync_ok(s);
        } else if (ch == 'V') {                              /* UNIVERSAL */
            uint8_t b0 = getch(s);
            getch(s);
            uint8_t b2 = getch(s);
            getch(s);
            sync_ok(s);
            if (b0 == 0x4D) s->ext = b2;                     /* load extended address */
            sly_micro_uart_putc(0);
        } else if (ch == 'd') {                              /* PROG_PAGE */
            uint16_t len = (uint16_t)getch(s) << 8;
            len |= getch(s);
            uint8_t type = getch(s);
            for (uint16_t i = 0; i < SPM_PAGESIZE; i++) buf[i] = 0xFF;
            for (uint16_t i = 0; i < len; i++) {
                uint8_t b = getch(s);
                if (i < SPM_PAGESIZE) buf[i] = b;
            }
            sync_ok(s);
            if (type == 'F') {
                sly_micro_page_write(addr, buf);
                if (addr < SLY_MICRO_BOOT_START && addr + SPM_PAGESIZE > s->top) s->top = addr + SPM_PAGESIZE;
            }
#if CONFIG_EEPROM_RW
            else if (type == 'E') {
                for (uint16_t i = 0; i < len && i < SPM_PAGESIZE; i++)
                    eeprom_update_byte((uint8_t*)(uint16_t)(addr + i), buf[i]);
            }
#endif
        } else if (ch == 't') {                              /* READ_PAGE */
            uint16_t len = (uint16_t)getch(s) << 8;
            len |= getch(s);
            uint8_t type = getch(s);
            sync_ok(s);
            for (uint16_t i = 0; i < len; i++) {
#if CONFIG_EEPROM_RW
                if (type == 'E') { sly_micro_uart_putc(eeprom_read_byte((const uint8_t*)(uint16_t)(addr + i))); continue; }
#else
                (void)type;
#endif
                sly_micro_uart_putc(sly_flash_byte(addr + i));
            }
        } else if (ch == 'u') {                              /* READ_SIGN */
            sync_ok(s);
            sly_micro_uart_putc(SLY_MICRO_SIG0);
            sly_micro_uart_putc(SLY_MICRO_SIG1);
            sly_micro_uart_putc(SLY_MICRO_SIG2);
        } else if (ch == 'Q') {                              /* LEAVE_PROGMODE: done */
            sync_ok(s);
            sly_micro_uart_putc(STK_OK);
#if CONFIG_VERIFY
            if (s->top) sly_micro_record_write(s->top, sly_micro_crc_flash(0, s->top));
#endif
            sly_micro_reset_into_app(s, 'G');                /* the app starts from a real reset */
        } else {                                             /* GET_SYNC, ENTER_PROGMODE, ... */
            sync_ok(s);
        }
        sly_micro_uart_putc(STK_OK);
    }
}

#endif /* CONFIG_STK500 */
