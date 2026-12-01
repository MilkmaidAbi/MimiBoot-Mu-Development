/*
 * Slyvixen - the micro kernel's internal interfaces
 *
 * The micro kernel is the smallest Slyvixen build: the boot decision, an app
 * check, uploads and the app record, for parts whose boot region is a few KB
 * (megaAVR today). Its pieces live where the rest of the tree keeps them:
 *
 *   arch/<isa>/            entry (head.S), reset, jump to the app with its handoff
 *   drivers/flash/         page writes (the flash service apps call, too)
 *   drivers/serial/        the upload UART
 *   drivers/timer/         a tick for timeouts
 *   drivers/gpio/          the activity LED
 *   proto/stk500.c         STK500v1 uploads (avrdude -c arduino)
 *   kernel/micro/micro.c   what to do on a reset
 *
 * They are built together with link-time optimisation, so splitting them
 * costs no code space. The on-flash and in-RAM formats shared with apps are
 * in include/slyvixen/micro.h.
 */
#ifndef SLY_MICRO_INTERNAL_H
#define SLY_MICRO_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>
#include "sly/arch.h"
#include "slyvixen/micro.h"

/* what one boot knows */
typedef struct {
    sly_addr_t top;         /* end of the highest flash page written in this session */
    uint16_t idle;          /* ticks without a byte */
    uint8_t  ext;           /* address bits 16+ (ATmega2560: STK universal 0x4D) */
    uint8_t  mcusr;
    uint8_t  flags;         /* SLY_MICRO_HF_* for the handoff */
    uint8_t  app_ok;
} sly_micro_t;

/* ---- arch -------------------------------------------------------------------------- */
void sly_micro_main(void) __attribute__((noreturn));            /* head.S jumps here */
void sly_micro_reset_now(void) __attribute__((noreturn));       /* a clean reset (the watchdog) */
/* reset, then start the app straight away from that reset (kind: 'G' uploaded, 'R' nobody came) */
void sly_micro_reset_into_app(sly_micro_t* s, uint8_t kind) __attribute__((noreturn));
void sly_micro_start_app(sly_micro_t* s) __attribute__((noreturn));

/* ---- drivers ----------------------------------------------------------------------- */
void sly_micro_page_write(sly_addr_t addr, const uint8_t* buf);  /* erase + write one page (never the boot section) */
void sly_micro_uart_init(void);
void sly_micro_uart_putc(uint8_t c);
bool sly_micro_uart_ready(void);                                /* a byte is waiting */
uint8_t sly_micro_uart_getc(void);                               /* that byte */
void sly_micro_tick_init(void);
bool sly_micro_tick(void);                                      /* true once per tick (SLY_MICRO_TICK_HZ) */
void sly_micro_led_on(void);
void sly_micro_led_toggle(void);

#define SLY_MICRO_TICK_HZ 100

/* ---- kernel -------------------------------------------------------------------------- */
uint32_t sly_micro_crc_flash(sly_addr_t addr, sly_addr_t len);
void sly_micro_record_write(sly_addr_t len, uint32_t crc);

/* ---- protocols ----------------------------------------------------------------------- */
void sly_micro_loader(sly_micro_t* s, uint8_t* buf) __attribute__((noreturn));

#endif
