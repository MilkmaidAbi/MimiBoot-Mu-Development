/*
 * Slyvixen board: QEMU riscv32 virt - the platform, wired from drivers
 *
 *   flash     drivers/flash/cfi-intel.c    bank 1 (bank 0 holds the bootloader)
 *   console   drivers/serial/ns16550.c
 *   clock     drivers/timer/riscv-clint.c
 *   boot      arch/riscv/boot.c
 *   reset     QEMU's test device (sifive_test), below
 */
#include "sly/cfi.h"
#include "sly/clock.h"
#include "sly/kernel.h"
#include "sly/riscv.h"

/* ---- flash layout on bank 1: every region on a 256 KB erase block ------------------- */
#define K 1024u
#define M (1024u * 1024u)
static const sly_layout_t layout = {
    .flash_size = SLY_PFLASH1_SIZE, .sector_size = 4096, .page_size = 256,
    .boot = { 0, 0 },                   /* the bootloader is on bank 0, not in this flash */
    .log = { { 0 * 256 * K, 256 * K }, { 1 * 256 * K, 256 * K } },
    .cfg = { { 2 * 256 * K, 256 * K }, { 3 * 256 * K, 256 * K } },
    .n_slots = 4,
    .slot = { { 1 * M, 4 * M, SLY_ROLE_AB, "a" }, { 5 * M, 4 * M, SLY_ROLE_AB, "b" },
              { 9 * M, 2 * M, SLY_ROLE_GOLDEN, "g" }, { 11 * M, 4 * M, SLY_ROLE_AUX, "c" } },
    .data = { 15 * M, SLY_PFLASH1_SIZE - 15 * M },
};
_Static_assert(SLY_PFLASH_BLOCK == 256 * K, "the layout above assumes 256 KB erase blocks");

static const sly_cfi_flash_t bank1 = { .base = SLY_PFLASH1_BASE, .size = SLY_PFLASH1_SIZE, .block = SLY_PFLASH_BLOCK };
static const sly_flash_t pflash1 = SLY_CFI_FLASH("pflash1", &bank1, SLY_PFLASH1_BASE);

extern const sly_console_t sly_ns16550_console;
int sly_ns16550_poll(void);

/* ---- resets ---------------------------------------------------------------------------
 * The virt machine has no reset-cause register: a note in RAM that survives the
 * reset says "the bootloader / app asked for this one"; without it, power-on. */
#define SOFT_MAGIC 0x52534654u          /* "TFSR" */
__attribute__((section(".noinit"))) static volatile uint32_t soft_note;
static uint32_t cause_now;

void sly_rv_reset(void) {
    soft_note = SOFT_MAGIC;
    *(volatile uint32_t*)(uintptr_t)SLY_SIFIVE_TEST = 0x7777;      /* reset */
    for (;;) {}
}

static void reboot(void) {
    sly_ns16550_console.close();
    sly_rv_reset();
}

static uint32_t reset_cause(void) { return cause_now; }
static const char* reset_reason(void) { return cause_now & SLY_RESET_SOFT ? "software reset" : "power-on"; }
static uint32_t time_ms(void) { return sly_clock_ms(); }

/* the menu key: any byte on the console within CONFIG_BREAK_IN_MS of reset */
static bool button(void) {
    uint32_t t0 = sly_clock_ms();
    while (sly_clock_ms() - t0 < CONFIG_BREAK_IN_MS)
        if (sly_ns16550_poll() >= 0) return true;
    return false;
}

/* ---- the platform ------------------------------------------------------------------ */
extern const sly_platform_t board;
static int launch(const sly_image_hdr_t* h, uint32_t off, uint32_t size) { return sly_rv_launch(&board, h, off, size); }
static int launch_ram(const sly_image_hdr_t* h) { return sly_rv_launch_ram(&board, h); }
static uint32_t caps(void) { return SLY_CAP_CONTROL | SLY_CAP_CONFIG | SLY_CAP_RAM | SLY_CAP_RISCV | SLY_CAP_XIP; }

static const sly_trust_t trust = { .require_signature = false };   /* no keys built in yet */
static const sly_sys_t sys = {
    .time_ms = time_ms, .reboot = reboot, .reset_cause = reset_cause, .reset_reason = reset_reason,
    .fault_slot = sly_rv_fault_slot, .button = button, .retains_ram = true,
    .lockdown = "bootloader on its own flash bank, NOT locked (QEMU)",
};
static const sly_boot_t boot = {
    .can_start = sly_rv_can_start, .launch = launch, .ram_ptr = sly_rv_ram_ptr, .launch_ram = launch_ram,
    .capabilities = caps,
};
const sly_platform_t board = {
    .name = SLY_BOARD_NAME, .target = SLY_TARGET, .arch = SLY_ARCH_RISCV, .layout = &layout,
    .trust = &trust, .flash = &pflash1, .console = &sly_ns16550_console, .wdt = &sly_watchdog_none,
    .sys = &sys, .boot = &boot,
};

int main(void) {
    cause_now = soft_note == SOFT_MAGIC ? SLY_RESET_SOFT : SLY_RESET_POWER;
    soft_note = 0;
    sly_main(&board);
    return 0;
}
