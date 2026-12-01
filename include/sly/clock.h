/*
 * Slyvixen - the system's millisecond clock
 *
 * One timer driver (drivers/timer/) provides it; drivers that need timeouts
 * (a console's getc) use it. It starts near 0 at reset and wraps after 49 days.
 */
#ifndef SLY_CLOCK_H
#define SLY_CLOCK_H

#include <stdint.h>

uint32_t sly_clock_ms(void);

#endif
