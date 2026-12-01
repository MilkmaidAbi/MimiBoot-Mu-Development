/*
 * Slyvixen - 16550-compatible UART as the console (polled)
 *
 * Byte-wide registers at SLY_NS16550_BASE, SLY_NS16550_SHIFT apart (0 on QEMU
 * virt, 2 on many SoCs), clocked at SLY_NS16550_CLOCK. Exports a console class:
 * sly_ns16550_console.
 */
#include "sly/clock.h"
#include "sly/kernel.h"

#ifndef SLY_NS16550_SHIFT
#define SLY_NS16550_SHIFT 0
#endif
#define REG(n) (*(volatile uint8_t*)(uintptr_t)(SLY_NS16550_BASE + ((n) << SLY_NS16550_SHIFT)))
#define RBR 0   /* receive (read) / THR transmit (write); DLL with DLAB */
#define IER 1   /* DLM with DLAB */
#define FCR 2
#define LCR 3
#define LSR 5
#define LSR_DR   0x01
#define LSR_THRE 0x20
#define LSR_TEMT 0x40

static bool up;

static void init(void) {
    uint32_t div = (SLY_NS16550_CLOCK + 8u * CONFIG_BAUD) / (16u * CONFIG_BAUD);
    REG(IER) = 0;
    REG(LCR) = 0x80;                    /* DLAB */
    REG(RBR) = (uint8_t)div;
    REG(IER) = (uint8_t)(div >> 8);
    REG(LCR) = 0x03;                    /* 8N1 */
    REG(FCR) = 0x07;                    /* FIFOs on and cleared */
    up = true;
}

static bool con_open(uint32_t wait_ms) {
    (void)wait_ms;
    if (!up) init();
    return true;                        /* a UART is always "there" */
}

static int con_getc(uint32_t timeout_ms) {
    if (!up) init();
    uint32_t t0 = sly_clock_ms();
    do {
        if (REG(LSR) & LSR_DR) return REG(RBR);
    } while (sly_clock_ms() - t0 < timeout_ms);
    return -1;
}

static void con_write(const char* s, size_t n) {
    if (!up) init();
    while (n--) {
        while (!(REG(LSR) & LSR_THRE)) {}
        REG(RBR) = (uint8_t)*s++;
    }
}

/* the last byte out, interrupts off again: the image finds the UART as the bootloader got it */
static void con_close(void) {
    if (!up) return;
    while (!(REG(LSR) & LSR_TEMT)) {}
    REG(IER) = 0;
}

/* a byte waiting right now (the break-in window) */
int sly_ns16550_poll(void) {
    if (!up) init();
    return (REG(LSR) & LSR_DR) ? REG(RBR) : -1;
}

const sly_console_t sly_ns16550_console = { .open = con_open, .getc = con_getc, .write = con_write, .close = con_close };
