/*
 * Slyvixen - what a platform provides
 *
 * The kernel (image checks, boot log, config, policy, console, crypto) is
 * plain C with no SDK in it. Everything chip-specific comes in through the
 * device classes at the end of this file, which drivers export and a
 * platform composes. Optional operations may be NULL; the kernel then falls
 * back (software SHA-256, no watchdog, no console, no RAM images, no handoff).
 */
#ifndef SLY_PLATFORM_H
#define SLY_PLATFORM_H

#include "sly/features.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "slyvixen/layout.h"
#include "slyvixen/image.h"
#include "slyvixen/handoff.h"
#include "slyvixen/control.h"

/* How big an image's handoff buffer is: v2 when its header says so, else v1 */
static inline uint32_t sly_handoff_size(const sly_image_hdr_t* h) {
    return h->handoff_size >= SLY_HANDOFF_V2_SIZE ? SLY_HANDOFF_V2_SIZE : SLY_HANDOFF_V1_SIZE;
}

/* errors */
#define SLY_OK           0
#define SLY_E_IO         (-1)
#define SLY_E_BADARG     (-2)
#define SLY_E_CORRUPT    (-3)
#define SLY_E_NOSPACE    (-4)
#define SLY_E_UNSUPP     (-5)
#define SLY_E_TIMEOUT    (-6)
#define SLY_E_REFUSED    (-7)
#define SLY_E_SIGNATURE  (-8)

/* Trusted Ed25519 public keys: fixed at build time. Nothing in flash (the
 * config, the log) can add a key or turn signature checks off. */
typedef struct {
    int count;
    const uint8_t (*keys)[32];
} sly_keyring_t;

/* Trusted ECDSA P-256 keys (CONFIG_ECDSA): the raw point X || Y */
typedef struct {
    int count;
    const uint8_t (*keys)[64];
} sly_keyring_p256_t;

/* Trusted LMS keys (CONFIG_LMS): u32 lms type || u32 ots type || I[16] || T[1],
 * 56 bytes (SHA-256/192 keys use the first 48) */
#define SLY_LMS_PUB_MAX 56
typedef struct {
    int count;
    const uint8_t (*keys)[SLY_LMS_PUB_MAX];
} sly_keyring_lms_t;

/* Protected rollback floors (state/store.c): one erase unit the running
 * image can't write (the port locks it), read and programmed through these
 * functions, which bypass the port's "never the bootloader region" check.
 * program is NULL on the app side: apps may read the floors, not raise them. */
#define SLY_FLOOR_SECURITY   0       /* anti-rollback floor for A/B images */
#define SLY_FLOOR_GOLDEN     1       /* newest golden version accepted */
#define SLY_FLOOR_CONFIG     2       /* newest signed config version accepted (CONFIG_CFG_SIGNED) */
#define SLY_FLOOR_STAGE1     3       /* two-stage: anti-rollback floor for stage 1 (security_version) */
#define SLY_FLOOR_COUNT      4
/* Counted entries (two-stage), value = the low 32 bits of a stage 1's image id.
 * Kept far from the floor tags so a new floor can never read them as one. */
#define SLY_STORE_KEY_REVOKED 13     /* value = key_id of a signing key no longer trusted (REVOKE_KEYS) */
#define SLY_STORE_S1_GOOD    14      /* this stage 1 started an image: it works */
#define SLY_STORE_S1_ATTEMPT 15      /* one boot of an unconfirmed stage 1 */
#define SLY_STORE_GEN        12      /* two-unit stores: first entry of a compacted unit, value = generation */
#define SLY_STORE_RESERVE    8       /* attempts never take the last entries: floors still fit */
_Static_assert(SLY_FLOOR_COUNT <= SLY_STORE_GEN, "floor tags would overlap the counted ones");
typedef struct sly_floor_store {
    uint32_t off, size;         /* flash offset and size of the store */
    uint32_t entry;             /* bytes per entry: 16, or the chip's program unit if larger */
    int (*read)(uint32_t off, void* buf, size_t len);
    int (*program)(uint32_t off, const void* buf, size_t len);
    /* Two erase units (size = 2 * unit) and an erase: a full unit is compacted
     * into the other (state/store.c). unit 0 or no erase: one append-only unit. */
    uint32_t unit;
    int (*erase)(uint32_t off, size_t len);
} sly_floor_store_t;

/* ---------------------------------------------------------------------------
 * Device classes. A driver exports one of these; a platform (arch glue today,
 * MuConfigurator-generated board glue later) wires them together below.
 * Every member of the platform is required, but a class may have all of its
 * operations NULL (sly_console_none etc.): the kernel checks each operation
 * before it calls it, and falls back (no console, no watchdog, ...).
 * ------------------------------------------------------------------------- */

/* Who decides what runs: build-time constants on a real board. Nothing in
 * flash (the config, the log) can add a key or turn signature checks off. */
typedef struct sly_trust {
    const sly_keyring_t* keys;              /* image keys, Ed25519 (NULL: none) */
    const sly_keyring_p256_t* p256_keys;    /* CONFIG_ECDSA: P-256 image keys */
    const sly_keyring_lms_t* lms_keys;      /* CONFIG_LMS: hash-based (post-quantum) image keys */
    bool require_signature;                 /* refuse unsigned images */
    const sly_keyring_t* unlock_keys;       /* CONFIG_CONSOLE_AUTH: who may unlock the console */
    const sly_keyring_t* revoke_keys;       /* who may revoke a signing key (NULL: revocation off, entries ignored) */
    const uint8_t* enc_key;                 /* CONFIG_ENCRYPTED_IMAGES: X25519 private key (NULL: encrypted uploads refused) */
    /* two-stage builds: the keys stage 0 checks stage 1 images with (stage 1
     * carries them too, so an upload with the wrong key is refused at once) */
    const sly_keyring_t* stage1_keys;
    const sly_keyring_p256_t* stage1_p256_keys;
    const sly_keyring_lms_t* stage1_lms_keys;
} sly_trust_t;

/* An erasable, programmable store: internal flash, an SPI NOR chip, ...
 * Offsets are from the device's start. erase/program take whole erase units /
 * pages (the kernel aligns); read takes anything. */
#define SLY_NO_XIP 0xFFFFFFFFu
typedef struct sly_flash sly_flash_t;
struct sly_flash {
    const char* name;
    int (*read)(const sly_flash_t* f, uint32_t off, void* buf, size_t len);
    int (*erase)(const sly_flash_t* f, uint32_t off, size_t len);
    int (*program)(const sly_flash_t* f, uint32_t off, const void* buf, size_t len);
    /* optional: hash a range with a hardware engine (NULL: software SHA-256) */
    int (*hash)(const sly_flash_t* f, uint32_t off, uint32_t len, uint8_t out[32]);
    uint32_t xip_base;          /* CPU address of offset 0 when code can run from it in place, else SLY_NO_XIP */
    const void* priv;           /* the driver's own data (an instance's base address, chip select, ...) */
};

/* A byte stream for the menu, the shell and uploads: a UART, USB CDC, ... */
typedef struct sly_console {
    bool (*open)(uint32_t wait_ms);         /* bring it up; true once someone is there */
    int  (*getc)(uint32_t timeout_ms);      /* -1: nothing */
    void (*write)(const char* s, size_t n);
    void (*close)(void);
} sly_console_t;

typedef struct sly_watchdog {
    void (*arm)(uint32_t ms);               /* for trial boots */
    void (*disarm)(void);                   /* stop it, or (when it can't be stopped) feed it */
    /* feed it if it runs, including one the last app started (STM32, nRF and SAM D
     * watchdogs survive a soft reset and can't be stopped): the kernel calls this
     * through long checks, hashing images and verifying signatures */
    void (*feed)(void);
} sly_watchdog_t;

/* The chip as a whole: time, resets, power, randomness, the menu key */
typedef struct sly_sys {
    uint32_t (*time_ms)(void);
    void (*reboot)(void);
    void (*reboot_rom)(void);               /* the chip's own USB/UART loader */
    void (*poweroff)(void);                 /* app side: power the chip off */
    uint32_t (*reset_cause)(void);          /* SLY_RESET_* */
    const char* (*reset_reason)(void);      /* for people */
    /* the slot whose check was running when the CPU faulted before the last
     * reset (the fault handler leaves a note and resets), or -1. Reading it
     * clears it. The kernel marks that slot bad. */
    int (*fault_slot)(void);
    int (*random)(void* buf, size_t len);   /* hardware random bytes (SLY_OK), for console unlock challenges */
    bool (*button)(void);                   /* the "open the menu" key */
    /* RAM keeps its contents across a reset that isn't a power cut (the RAM
     * mailbox is read only then) */
    bool retains_ram;
    /* what the port does to protect itself, for the console's security line,
     * e.g. "flash locked at handoff, debug forced shut". "NOT" shows as a warning. */
    const char* lockdown;
} sly_sys_t;

/* Starting code: the architecture's side of a boot */
typedef struct sly_boot {
    bool (*can_start)(const sly_image_hdr_t* hdr);     /* arch, load type */
    /* start an image in place (SLY_LOAD_CHAIN); returns only on failure */
    int (*launch)(const sly_image_hdr_t* hdr, uint32_t slot_off, uint32_t slot_size);
    /* RAM images: ram_ptr says where [addr, addr+len) is, or NULL if an image
     * (or the handoff) may not use it (the bootloader's own RAM, not RAM at
     * all). launch_ram starts a payload already copied and checked there. */
    void* (*ram_ptr)(uint32_t addr, uint32_t len);
    int (*launch_ram)(const sly_image_hdr_t* hdr);
    int (*hash_mem)(const void* p, uint32_t len, uint8_t out[32]);     /* optional hardware SHA-256 */
    /* reboot the chip into the other architecture, where the other half of a
     * universal bootloader runs (and finds the request left for it in the log).
     * Doesn't return on success. With it, can_start may accept XIP images for
     * either architecture. */
    void (*switch_arch)(uint8_t arch);
    uint32_t (*capabilities)(void);
    int (*prepare_topology)(sly_topology_t profile);
    int (*loader_hash)(uint8_t out[32]);    /* CONFIG_BOOT_RECORD: SHA-256 of the bootloader's own image */
    int (*stage1_slot)(void);               /* two-stage, stage 1: the slot it runs from, or -1 */
    int (*self_slot)(void);                 /* app side: which slot is this image running from? */
} sly_boot_t;

/* One board: the devices above, its flash layout, its trust settings */
typedef struct sly_platform {
    const char* name;           /* "rp2350", "sim" */
    const char* target;         /* images must carry this in hdr.target */
    uint8_t arch;               /* the architecture the bootloader itself runs on */
    const sly_layout_t* layout;
    const sly_trust_t* trust;
    const sly_flash_t* flash;   /* the flash the layout's offsets are in */
    const sly_console_t* console;
    const sly_watchdog_t* wdt;
    const sly_sys_t* sys;
    const sly_boot_t* boot;
    const sly_floor_store_t* store;     /* protected copies of the rollback floors (NULL: the log only) */
} sly_platform_t;

/* all-NULL classes, for platforms without one */
extern const sly_console_t sly_console_none;
extern const sly_watchdog_t sly_watchdog_none;

static inline void sly_wdt_feed(const sly_platform_t* p) {
    if (p->wdt && p->wdt->feed) p->wdt->feed();
}

/* the layout's flash */
static inline int sly_flash_read(const sly_platform_t* p, uint32_t off, void* buf, size_t len) {
    return p->flash->read(p->flash, off, buf, len);
}
static inline int sly_flash_erase(const sly_platform_t* p, uint32_t off, size_t len) {
    return p->flash->erase(p->flash, off, len);
}
static inline int sly_flash_program(const sly_platform_t* p, uint32_t off, const void* buf, size_t len) {
    return p->flash->program(p->flash, off, buf, len);
}


#endif