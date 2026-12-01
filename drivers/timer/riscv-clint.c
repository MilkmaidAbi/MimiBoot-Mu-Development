/*
 * Slyvixen - RISC-V CLINT / ACLINT machine timer as the millisecond clock
 *
 * mtime is a free-running 64-bit counter at SLY_CLINT_HZ (QEMU virt: 10 MHz),
 * at SLY_CLINT_BASE + 0xBFF8. Read high, low, high again so a carry between
 * the two halves can't give a wrong value.
 */
#include "sly/clock.h"
#include "sly/kernel.h"

#define MTIME_LO (*(volatile uint32_t*)(uintptr_t)(SLY_CLINT_BASE + 0xBFF8u))
#define MTIME_HI (*(volatile uint32_t*)(uintptr_t)(SLY_CLINT_BASE + 0xBFFCu))

uint32_t sly_clock_ms(void) {
    uint32_t hi, lo;
    do {
        hi = MTIME_HI;
        lo = MTIME_LO;
    } while (hi != MTIME_HI);
    return (uint32_t)((((uint64_t)hi << 32) | lo) / (SLY_CLINT_HZ / 1000u));
}
