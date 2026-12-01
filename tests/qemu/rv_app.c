/*
 * A tiny RISC-V image for tests/qemu/test_riscv.py (QEMU virt): prints its
 * name and what the bootloader's handoff says, then powers the machine off.
 * Linked to run in place from a slot (link address = slot + 0x1000).
 */
#include <stdint.h>
#include "slyvixen/handoff.h"

SLY_HANDOFF_BUFFER;

#define UART ((volatile uint8_t*)0x10000000u)
static void out(char c) { while (!(UART[5] & 0x20)) {} UART[0] = (uint8_t)c; }
static void say(const char* s) { while (*s) out(*s++); }
static void say_v(const volatile char* s, int n) { for (int i = 0; i < n && s[i]; i++) out(s[i]); }

void app_main(void) {
    say("rv app: " NAME "\n");
    if (sly_handoff.magic == SLY_HANDOFF_MAGIC) {
        say("handoff slot ");
        say_v(sly_handoff.slot_name, (int)sizeof(sly_handoff.slot_name));
        say(" args [");
        say_v(sly_handoff.args, (int)sizeof(sly_handoff.args));
        say("]\n");
    } else {
        say("no handoff\n");
    }
    *(volatile uint32_t*)0x00100000u = 0x5555;      /* QEMU's test device: power off */
    for (;;) {}
}

__asm__(".section .text.start, \"ax\"\n"
        ".global _start\n"
        "_start:\n"
        "  li sp, 0x80100000\n"
        "  call app_main\n"
        "1: j 1b\n");
