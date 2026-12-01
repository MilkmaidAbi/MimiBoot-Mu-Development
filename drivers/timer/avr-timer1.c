/*
 * Slyvixen - AVR Timer/Counter1 as a polled tick (CTC, /1024, SLY_MICRO_TICK_HZ)
 */
#include <avr/io.h>
#include "sly/micro.h"

void sly_micro_tick_init(void) {
    TCCR1A = 0;
    OCR1A = (uint16_t)(F_CPU / 1024 / SLY_MICRO_TICK_HZ - 1);
    TCCR1B = _BV(WGM12) | _BV(CS12) | _BV(CS10);
}

bool sly_micro_tick(void) {
    if (!(TIFR1 & _BV(OCF1A))) return false;
    TIFR1 = _BV(OCF1A);
    return true;
}
