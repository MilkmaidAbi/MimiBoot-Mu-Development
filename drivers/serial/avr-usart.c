/*
 * Slyvixen - AVR USART0, polled (the upload UART of the micro kernel)
 */
#include <avr/io.h>
#include "sly/micro.h"

void sly_micro_uart_init(void) {
    UCSR0A = _BV(U2X0);
    UBRR0 = (uint16_t)((F_CPU + 4UL * CONFIG_BAUD) / (8UL * CONFIG_BAUD) - 1);
    UCSR0C = _BV(UCSZ01) | _BV(UCSZ00);
    UCSR0B = _BV(RXEN0) | _BV(TXEN0);
}

void sly_micro_uart_putc(uint8_t c) {
    while (!(UCSR0A & _BV(UDRE0))) {}
    UDR0 = c;
}

bool sly_micro_uart_ready(void) { return (UCSR0A & _BV(RXC0)) != 0; }

uint8_t sly_micro_uart_getc(void) { return UDR0; }
