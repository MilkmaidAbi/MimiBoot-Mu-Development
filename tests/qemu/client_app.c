/*
 * Emulator test payload using the MimiBoot client library (the app side):
 * which slot am I in, did I get a valid handoff, what are my args.
 */
#include <stdint.h>
#include "client/sly_client.h"

#define R(a) (*(volatile uint32_t*)(uintptr_t)(a))
extern const sly_platform_t sly_mcu_port;
__attribute__((section(".noinit.mb_handoff"), used, aligned(8))) volatile sly_handoff_t sly_handoff;
__attribute__((section(".noinit.runs"), used)) volatile uint32_t runs[2];     /* survives a reset if RAM does */
extern uint32_t _estack;
void reset(void);
static void spin(void) { for (;;) {} }
__attribute__((section(".isr_vector"), used)) const void* const vt[16] = {
    &_estack, (const void*)reset, (const void*)spin, (const void*)spin, (const void*)spin, (const void*)spin,
    (const void*)spin, 0, 0, 0, 0, (const void*)spin, (const void*)spin, 0, (const void*)spin, (const void*)spin,
};
extern uint32_t _sidata, _sdata, _edata, _sbss, _ebss;

static void putc_(char c) { while (!(R(UART) & (1u << 7))) {} R(UART + 4) = (uint8_t)c; }
static void puts_(const char* s) { while (*s) putc_(*s++); }
static void dec(int v) {
    char b[12];
    int i = 0;
    if (v < 0) { putc_('-'); v = -v; }
    do { b[i++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (i) putc_(b[--i]);
}

void reset(void) {
    uint32_t *s = &_sidata, *d = &_sdata;
    while (d < &_edata) *d++ = *s++;
    for (d = &_sbss; d < &_ebss;) *d++ = 0;
    R(UART + 0x0C) = (1u << 13) | (1u << 3) | (1u << 2);
    if (runs[0] != 0x52554E53u) { runs[0] = 0x52554E53u; runs[1] = 0; }
    runs[1]++;
    sly_client_init(&sly_mcu_port);
    sly_client_set_handoff(&sly_handoff);
    sly_client_status_t st;
    int rc = sly_client_status(&st);
    puts_("\r\nMU-CLIENT slot=");
    dec(st.slot);
    puts_(" status_rc=");
    dec(rc);
    puts_(" handoff=");
    dec(sly_client_handoff() != 0);
    puts_(" name=");
    puts_(st.name);
    puts_(" args=[");
    puts_(sly_client_args());
    puts_("]\r\nMU-CLIENT-DONE\r\n");
    // OS hooks: the first run asks for the recovery entry (itself) with new args and says why, through the
    // RAM mailbox (a real reset in the emulator); the second run reads it back
    sly_end_t e;
    if (sly_client_last_end(&e) == SLY_OK) {
        puts_("MU-HOOK run=");
        dec((int)runs[1]);
        puts_(" prev=");
        dec(e.reason);
        puts_(" msg=[");
        puts_(e.msg);
        puts_("] via=");
        dec(sly_client_transport());
        puts_("\r\n");
        if (e.reason != SLY_END_UPDATE) {
            int rc = sly_client_next(SLY_CONTROL_ENTRY, "recovery", "hop=2", SLY_VIA_AUTO);
            puts_("MU-HOOK next=");
            dec(rc);
            puts_("\r\n");
            sly_client_reboot(SLY_END_UPDATE, "qemu-hop");
            puts_("MU-HOOK reboot returned\r\n");
        }
    }
    for (;;) {}
}
