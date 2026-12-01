/*
 * Slyvixen - RISC-V: starting images, faults (machine mode)
 *
 * An image is started the way a reset would start it, as far as the bootloader
 * can arrange: interrupts off, mie cleared, the instruction stream synced
 * (fence.i, so code just copied to RAM is what runs), then a jump to its first
 * instruction with a0 = hart id (0) and a1 = 0. The image sets up its own trap
 * vector, gp and stack.
 *
 * Board facts come from the board header: SLY_RV_RAM_BASE / SLY_RV_RAM_SIZE
 * (all of RAM) and SLY_RV_LOADER_RAM (the bootloader's own RAM: images and
 * handoffs below it only).
 */
#include "sly/kernel.h"
#include "sly/riscv.h"
#include <string.h>

static bool in_ram(uint32_t a, uint32_t n) {
    return a >= SLY_RV_RAM_BASE && a < SLY_RV_LOADER_RAM && n <= SLY_RV_LOADER_RAM - a;
}

void* sly_rv_ram_ptr(uint32_t addr, uint32_t len) { return in_ram(addr, len) ? (void*)(uintptr_t)addr : NULL; }

bool sly_rv_can_start(const sly_image_hdr_t* h) {
    if (h->arch != SLY_ARCH_ANY && h->arch != SLY_ARCH_RISCV) return false;
    if (h->load_type == SLY_LOAD_CHAIN) return true;
    return h->load_type == SLY_LOAD_RAM && in_ram(h->load_addr, h->payload_size);
}

static __attribute__((noreturn)) void jump(uint32_t pc) {
    __asm__ volatile("csrw mie, zero\n csrci mstatus, 8\n fence\n fence.i" ::: "memory");
    register uint32_t a0 __asm__("a0") = 0, a1 __asm__("a1") = 0;
    __asm__ volatile("jr %0" ::"r"(pc), "r"(a0), "r"(a1) : "memory");
    __builtin_unreachable();
}

/* the layout's flash must be one the CPU executes from (sly_flash_t.xip_base) */
int sly_rv_launch(const sly_platform_t* p, const sly_image_hdr_t* h, uint32_t slot_off, uint32_t slot_size) {
    if (p->flash->xip_base == SLY_NO_XIP) return SLY_E_UNSUPP;
    if (h->payload_offset >= slot_size || (h->payload_offset & 3)) return SLY_E_CORRUPT;
    if (p->console->close) p->console->close();
    jump(p->flash->xip_base + slot_off + h->payload_offset);
}

int sly_rv_launch_ram(const sly_platform_t* p, const sly_image_hdr_t* h) {
    if (!sly_rv_can_start(h) || h->load_type != SLY_LOAD_RAM) return SLY_E_REFUSED;
    uint32_t pc = h->entry ? h->entry : h->load_addr;
    if (pc < h->load_addr || pc - h->load_addr >= h->payload_size || (pc & 1)) return SLY_E_CORRUPT;
    if (p->console->close) p->console->close();
    jump(pc);
}

/* ---- faults ------------------------------------------------------------------------
 * A trap while the bootloader runs (a bus error reading a damaged slot, a bug)
 * leaves a note in RAM that survives the reset (.noinit, magic + complement)
 * naming the slot being checked, then resets; the next boot marks that slot bad. */
#define CRUMB_MAGIC 0x56524654u                     /* "TFRV" */
__attribute__((section(".noinit"))) static volatile uint32_t crumb[3];

void sly_rv_fault(void) {
    uint32_t s = sly_checking_slot;
    crumb[0] = CRUMB_MAGIC;
    crumb[1] = s;
    crumb[2] = ~s;
    sly_rv_reset();
}

int sly_rv_fault_slot(void) {
    int s = -1;
    if (crumb[0] != CRUMB_MAGIC) return -1;
    if (crumb[2] == ~crumb[1] && crumb[1] < SLY_SLOT_NONE) s = (int)crumb[1];
    crumb[0] = 0;
    return s;
}
