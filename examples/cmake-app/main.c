/*
 * hello: an app for a slot. Prints what the bootloader handed over on USART1
 * (STM32F4: PA9/PA10, the netduinoplus2's console), then idles.
 * Startup is here too: copy .data, clear .bss (symbols from cmake/slyvixen-app.ld).
 */
#include <stdint.h>
#include <string.h>
#include "slyvixen/handoff.h"

#define USART1 0x40011000u
#define R(a) (*(volatile uint32_t*)(uintptr_t)(a))

SLY_HANDOFF_BUFFER;

extern uint32_t _estack, _sidata, _sdata, _edata, _sbss, _ebss;
void Reset_Handler(void);
static void spin(void) { for (;;) {} }

__attribute__((section(".isr_vector"), used)) const void* const vectors[16] = {
    &_estack, (const void*)Reset_Handler, (const void*)spin, (const void*)spin, (const void*)spin,
    (const void*)spin, (const void*)spin, 0, 0, 0, 0, (const void*)spin, (const void*)spin, 0,
    (const void*)spin, (const void*)spin,
};

static void out(char c) {
    while (!(R(USART1) & (1u << 7))) {}
    R(USART1 + 4) = (uint8_t)c;
}
static void say(const char* s) { while (*s) out(*s++); }
static void say_n(const volatile char* s, int n) { for (int i = 0; i < n && s[i]; i++) out(s[i]); }

static const char greeting[] = "hello from a CMake-built app";     /* .rodata */
static char copied[32] = "data section ok";                         /* .data: copied at startup */

void Reset_Handler(void) {
    uint32_t *src = &_sidata, *dst = &_sdata;
    while (dst < &_edata) *dst++ = *src++;
    for (dst = &_sbss; dst < &_ebss; dst++) *dst = 0;

    R(USART1 + 0x0C) = (1u << 13) | (1u << 3) | (1u << 2);          /* UE TE RE */
    say("\r\n");
    say(greeting);
    say(", ");
    say(copied);
    if (sly_handoff.magic == SLY_HANDOFF_MAGIC) {
        say(", slot ");
        say_n(sly_handoff.slot_name, (int)sizeof(sly_handoff.slot_name));
    }
    say("\r\nHELLO-DONE\r\n");
    for (;;) {}
}
