/*
 * Slyvixen - AVR: resets, and starting the app
 */
#include <avr/eeprom.h>
#include <avr/io.h>
#include <avr/wdt.h>
#include "sly/micro.h"

/* the watchdog is the only clean way back to a reset state */
void sly_micro_reset_now(void) {
    wdt_enable(WDTO_15MS);
    for (;;) {}
}

/* Start the app from a real reset: leave a word saying so (and the reset
 * cause it should be told about), let the watchdog reset the chip, and the
 * next boot jumps to the app before touching any peripheral. */
void sly_micro_reset_into_app(sly_micro_t* s, uint8_t kind) {
    volatile uint8_t* go = (volatile uint8_t*)SLY_MICRO_GO_ADDR;
    go[0] = 'M';
    go[1] = 'u';
    go[2] = kind;
    go[3] = s->mcusr;
    sly_micro_reset_now();
}

void sly_micro_start_app(sly_micro_t* s) {
#if CONFIG_LITE_TRIAL
    if (s->flags & SLY_MICRO_HF_TRIAL) {                    /* spend the try before it runs */
        uint8_t left = eeprom_read_byte((const uint8_t*)(SLY_MICRO_REC_OFF + 11));
        eeprom_update_byte((uint8_t*)(SLY_MICRO_REC_OFF + 11), left ? left - 1 : 0);
        wdt_enable(WDTO_8S);                                /* a hang is a failed try too */
    }
#endif
    /* peripherals are at their reset values: this boot never touched them */
#if CONFIG_LITE_HANDOFF
    GPIOR0 = SLY_MICRO_HANDOFF_SIG;
    GPIOR1 = s->mcusr;
    GPIOR2 = s->flags;
#endif
    __asm__ volatile("mov r2, %0\n jmp 0\n" ::"r"(s->mcusr));     /* r2: MCUSR, Optiboot's convention */
    __builtin_unreachable();
}
