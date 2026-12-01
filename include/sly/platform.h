/*
 * MimiBoot - what a port provides
 *
 * The core (image checks, boot log, config, policy, console, crypto) is
 * plain C with no SDK in it. Everything chip-specific comes in through this
 * table. Optional entries may be NULL; the core then falls back (software
 * SHA-256, no watchdog, no key, no console, no RAM images, no handoff).
 */
#ifndef MIMIBOOT_PORT_H
#define MIMIBOOT_PORT_H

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

typedef struct sly_port {
    const char* name;           /* "rp2350", "sim" */
    const char* target;         /* images must carry this in hdr.target */
    const sly_layout_t* layout;
    uint8_t arch;               /* the architecture the bootloader itself is running on */

    /* security policy: build-time constants */
    const sly_keyring_t* keys;   /* NULL: no keys, signatures can't be checked */
    const sly_keyring_p256_t* p256_keys;     /* CONFIG_ECDSA: P-256 keys (NULL: none) */
    bool require_signature;     /* refuse unsigned images */
    const sly_keyring_t* unlock_keys;    /* CONFIG_CONSOLE_AUTH: who may unlock the console */
    const sly_keyring_t* revoke_keys;    /* who may revoke a signing key (NULL: revocation off, entries ignored) */
    const uint8_t* enc_key;             /* CONFIG_ENCRYPTED_IMAGES: X25519 private key for image envelopes (NULL: encrypted uploads refused) */
    int (*loader_hash)(uint8_t out[32]);/* CONFIG_BOOT_RECORD: SHA-256 of the bootloader's own image (NULL: can't) */

    /* flash: offsets from the start of flash. erase/program take whole
     * sectors / pages (the core aligns); read takes anything. */
    int (*flash_read)(uint32_t off, void* buf, size_t len);
    int (*flash_erase)(uint32_t off, size_t len);
    int (*flash_program)(uint32_t off, const void* buf, size_t len);

    /* optional: hash a flash range / memory fast (hardware SHA-256) */
    int (*hash_flash)(uint32_t off, uint32_t len, uint8_t out[32]);
    int (*hash_mem)(const void* p, uint32_t len, uint8_t out[32]);

    /* can this image be started at all? (arch, load type) */
    bool (*can_start)(const sly_image_hdr_t* hdr);

    /* start an image in place (SLY_LOAD_CHAIN); returns only on failure */
    int (*launch)(const sly_image_hdr_t* hdr, uint32_t slot_off, uint32_t slot_size);

    /* RAM images: ram_ptr says where [addr, addr+len) is, or NULL if an image
     * (or the handoff) may not use it (the bootloader's own RAM, not RAM at
     * all). launch_ram starts a payload already copied and checked there. */
    void* (*ram_ptr)(uint32_t addr, uint32_t len);
    int (*launch_ram)(const sly_image_hdr_t* hdr);

    /* optional: reboot the chip into the other architecture, where the other
     * half of a universal bootloader runs (and finds the request left for it
     * in the log). Doesn't return on success. With it, can_start may accept
     * XIP images for either architecture. */
    void (*switch_arch)(uint8_t arch);

    /* optional: hardware random bytes (SLY_OK), for console unlock challenges */
    int (*random)(void* buf, size_t len);

    /* optional */
    uint32_t (*time_ms)(void);
    void (*watchdog_arm)(uint32_t ms);      /* for trial boots */
    void (*watchdog_disarm)(void);
    bool (*button)(void);                   /* the "open the menu" key */
    bool (*console_open)(uint32_t wait_ms); /* bring the console up; true once someone is there */
    int  (*getc)(uint32_t timeout_ms);      /* -1: nothing */
    void (*write)(const char* s, size_t n);
    void (*console_close)(void);
    void (*reboot)(void);
    void (*reboot_rom)(void);               /* the chip's own USB/UART loader */
    uint32_t (*reset_cause)(void);          /* SLY_RESET_* */
    const char* (*reset_reason)(void);      /* for people */

    /* client side (apps): which slot is this image running from? */
    int (*self_slot)(void);

    /* optional: protected copies of the rollback floors (NULL: the log only) */
    const sly_floor_store_t* floor;

    /* two-stage builds (stage 1 only): the slot this stage 1 runs from, or -1,
     * and the keys stage 0 checks stage 1 images with (so an upload with the
     * wrong key is refused at once; stage 0 checks again at every boot) */
    int (*stage1_slot)(void);
    uint32_t flash_base;        /* address of flash offset 0 (a stage 1's vector table is checked against it) */
    const sly_keyring_t* stage1_keys;
    const sly_keyring_p256_t* stage1_p256_keys;

    /* optional: what the port does to protect itself, for the console's
     * security line, e.g. "flash locked at handoff, debug forced shut".
     * A text containing "NOT" is shown as a warning. */
    const char* lockdown;

    /* optional: the slot whose check was running when the CPU faulted before
     * the last reset (the fault handler leaves a note and resets), or -1.
     * Reading it clears it. The core marks that slot bad. */
    int (*fault_slot)(void);

    /* Optional Komorebi services; runtime capability checks include silicon policy. */
    uint32_t (*capabilities)(void);
    int (*prepare_topology)(sly_topology_t profile);

    /* CONFIG_LMS: hash-based (post-quantum) image keys, and the stage-1 ones (two-stage) */
    const sly_keyring_lms_t* lms_keys;
    const sly_keyring_lms_t* stage1_lms_keys;

    /* OS hooks: RAM keeps its contents across a reset that isn't a power cut (the
     * RAM mailbox is read only then), and the app side can power the chip off */
    bool retains_ram;
    void (*poweroff)(void);
} sly_port_t;

#endif
