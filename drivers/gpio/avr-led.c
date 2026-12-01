/*
 * Slyvixen - AVR activity LED (the board's pin, from the generated config:
 * SLY_MICRO_LED_PORT_<B|C|D>, SLY_MICRO_LED_BIT). Without CONFIG_LED, or on a
 * board without one, these do nothing.
 */
#include <avr/io.h>
#include "sly/micro.h"

#if CONFIG_LED && defined(SLY_MICRO_LED_BIT)
#if defined(SLY_MICRO_LED_PORT_B)
#define LED_DDR DDRB
#define LED_PIN PINB
#elif defined(SLY_MICRO_LED_PORT_C)
#define LED_DDR DDRC
#define LED_PIN PINC
#elif defined(SLY_MICRO_LED_PORT_D)
#define LED_DDR DDRD
#define LED_PIN PIND
#endif
void sly_micro_led_on(void) { LED_DDR |= _BV(SLY_MICRO_LED_BIT); }
void sly_micro_led_toggle(void) { LED_PIN = _BV(SLY_MICRO_LED_BIT); }       /* writing PINx toggles PORTx */
#else
void sly_micro_led_on(void) {}
void sly_micro_led_toggle(void) {}
#endif
