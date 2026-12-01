/*
 * Slyvixen - AVR reset entry (the micro kernel's first instructions)
 *
 * The first thing at the boot reset address (.init9 is where the linker puts
 * the start of .text without the C runtime): the zero register, interrupts
 * off, the stack below the bytes that survive a watchdog reset, then C.
 */
#include <avr/io.h>
#include "slyvixen/micro.h"

    .section .init9,"ax",@progbits
    .global sly_micro_entry
sly_micro_entry:
    clr     r1
    out     _SFR_IO_ADDR(SREG), r1
    ldi     r28, lo8(RAMEND - SLY_MICRO_RAM_RESERVED)
    ldi     r29, hi8(RAMEND - SLY_MICRO_RAM_RESERVED)
    out     _SFR_IO_ADDR(SPL), r28
    out     _SFR_IO_ADDR(SPH), r29
    jmp     sly_micro_main
