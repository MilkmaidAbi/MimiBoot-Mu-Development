/*
 * Slyvixen - AVR self-programming (SPM): page writes, and the flash service
 *
 * SPM only runs from the boot section, so apps that want to write their own
 * flash (staged updates, data) call the service through a fixed table at
 * FLASHEND-7 (CONFIG_SPM_API): 'M' 'u' version 0, then a jump to
 * sly_micro_spm(op, byte_address, page).
 */
#include <avr/boot.h>
#include <avr/eeprom.h>
#include <avr/io.h>
#include "sly/micro.h"

void sly_micro_page_write(sly_addr_t addr, const uint8_t* buf) {
    if (addr >= SLY_MICRO_BOOT_START) return;              /* never the bootloader */
    uint8_t sreg = SREG;
    __asm__ volatile("cli");
    eeprom_busy_wait();
    boot_page_erase(addr);
    boot_spm_busy_wait();
    for (uint16_t i = 0; i < SPM_PAGESIZE; i += 2)
        boot_page_fill(addr + i, buf[i] | (uint16_t)buf[i + 1] << 8);
    boot_page_write(addr);
    boot_spm_busy_wait();
    boot_rww_enable();
    SREG = sreg;
}

#if CONFIG_SPM_API
/* op: SLY_MICRO_SPM_ERASE / SLY_MICRO_SPM_WRITE */
void sly_micro_spm(uint8_t op, uint32_t addr, const uint8_t* page) __attribute__((used, noinline));
void sly_micro_spm(uint8_t op, uint32_t addr, const uint8_t* page) {
    addr &= ~(uint32_t)(SPM_PAGESIZE - 1);
    if (addr >= SLY_MICRO_BOOT_START) return;
    if (op == SLY_MICRO_SPM_WRITE) {
        sly_micro_page_write(addr, page);
    } else if (op == SLY_MICRO_SPM_ERASE) {
        uint8_t sreg = SREG;
        __asm__ volatile("cli");
        eeprom_busy_wait();
        boot_page_erase(addr);
        boot_spm_busy_wait();
        boot_rww_enable();
        SREG = sreg;
    }
}
#define STR_(x) #x
#define STR(x) STR_(x)
__attribute__((naked, used, section(".mu_api"))) void sly_micro_api_table(void) {
    /* magic first: linker relaxation may shrink the jmp to an rjmp, the entry stays at +4 */
    __asm__ volatile(".byte 'M', 'u', " STR(SLY_MICRO_API_VERSION) ", 0\n jmp sly_micro_spm\n");
}
#endif
