/*
 * MimiBoot-Mu - STM32 vendor part of the Cortex-M port: shared definitions
 *
 * No vendor headers and no HAL. Every address, bit position, pin and size
 * comes from the generated config header (MuConfigurator renders it from
 * soc/st/stm32/<family>.toml), so adding a chip is data, not code:
 *
 *   SLY_STM32_FLASH_{F0F1,F2F4,L4G0G4}, SLY_STM32_FLASH_REGS, SLY_STM32_BKER_BIT, SLY_STM32_BANK_PAGES
 *   SLY_RCC_BASE, SLY_RCC_CSR_OFF, SLY_RCC_RMVF_BIT, SLY_CLOCK_HZ, SLY_CLOCK_L4_HSI16, SLY_LSI_HZ
 *   SLY_GPIO_BASE/STRIDE/KIND/RCC_OFF/RCC_BIT0
 *   SLY_UART_BASE/KIND/RCC_OFF/RCC_BIT/BAUD, SLY_UART_{TX,RX}_{PORT,PIN}, SLY_UART_AF
 *   SLY_LED_*, SLY_BUTTON_* (optional), SLY_SYSMEM_ADDR, SLY_M0_VECTORS (F0)
 */
#ifndef SLY_STM32_H
#define SLY_STM32_H

#include "sly/soc.h"

/* UART kinds */
#define SLY_UART_LEGACY  0   /* F1/F2/F4: SR, DR, BRR, CR1 (UE = bit 13) */
#define SLY_UART_MODERN  1   /* F0/F3/F7/L4/G0/G4: CR1 (UE = bit 0), BRR, ISR, ICR, RDR, TDR */
#define SLY_UART_LPUART  2   /* modern registers, BRR = 256 * f / baud */

/* GPIO kinds */
#define SLY_GPIO_F1      0   /* CRL/CRH nibbles */
#define SLY_GPIO_MODER   1   /* MODER/OTYPER/OSPEEDR/PUPDR/AFR */

#endif
