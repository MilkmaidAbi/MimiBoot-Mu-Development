/*
 * MimiBoot-Mu - compile-time feature switches for the Komorebi core
 *
 * muconfigurator.py writes a config header (sly_config.h) and passes it with
 * -DSLY_CONFIG_HEADER="path". Every switch defaults to on, so a build without
 * a config header is the full build.
 *
 * Each optional module stays declared in mimiboot.h. When it is switched off
 * its file compiles to small stubs that return SLY_E_UNSUPP, so callers don't
 * need #ifs and --gc-sections drops what nothing reaches.
 */
#ifndef MIMIBOOT_FEATURES_H
#define MIMIBOOT_FEATURES_H

#ifdef SLY_CONFIG_HEADER
#include SLY_CONFIG_HEADER
#endif

/* ---- modules ------------------------------------------------------------- */
#ifndef CONFIG_CONSOLE
#define CONFIG_CONSOLE         1   /* text console: boot menu + command line */
#endif
#ifndef CONFIG_SHELL
#define CONFIG_SHELL           1   /* the console's command line (else: boot menu only) */
#endif
#ifndef CONFIG_SHELL_DIAG
#define CONFIG_SHELL_DIAG      1   /* diagnostic commands: md (memory dump), sha, log, layout, keys */
#endif
#ifndef CONFIG_RECV
#define CONFIG_RECV            1   /* image upload over the console (mbtool install/ramboot/ota) */
#endif
#ifndef CONFIG_CFG_FILE
#define CONFIG_CFG_FILE        1   /* boot config text kept in flash (else: built-in entries) */
#endif
#ifndef CONFIG_ECDSA
#define CONFIG_ECDSA           0   /* ECDSA P-256 signatures (micro-ecc), besides Ed25519 */
#endif
#ifndef CONFIG_CFG_SIGNED
#define CONFIG_CFG_SIGNED      0   /* only a config signed with a trusted key is used */
#endif
#ifndef CONFIG_GRUB
#define CONFIG_GRUB            1   /* GRUB-style menuentry syntax in the config */
#endif
#ifndef CONFIG_CONTROL
#define CONFIG_CONTROL         1   /* OS control service: versioned reboot requests from a running OS */
#endif
#ifndef CONFIG_SIGNATURES
#define CONFIG_SIGNATURES      1   /* Ed25519 image signatures */
#endif
#ifndef CONFIG_ANTI_ROLLBACK
#define CONFIG_ANTI_ROLLBACK   1   /* security_version floor for A/B images */
#endif
#ifndef CONFIG_RAM_IMAGES
#define CONFIG_RAM_IMAGES      1   /* copy-to-RAM images (SLY_LOAD_RAM), console ramboot */
#endif
#ifndef CONFIG_HANDOFF
#define CONFIG_HANDOFF         1   /* write the boot handoff struct into the image's RAM */
#endif
#ifndef CONFIG_CRASH_GUARD
#define CONFIG_CRASH_GUARD     1   /* pass over a GOOD image after repeated watchdog resets */
#endif
#ifndef CONFIG_AB_TRIAL
#define CONFIG_AB_TRIAL        1   /* new A/B images must be confirmed by the app (else rollback) */
#endif
#ifndef CONFIG_TRIAL_WATCHDOG
#define CONFIG_TRIAL_WATCHDOG  1   /* arm the watchdog for trial boots */
#endif

/* ---- image formats a slot may hold ------------------------------------------ */
#ifndef CONFIG_IMG_NATIVE
#define CONFIG_IMG_NATIVE      1   /* MimiBoot "MIMG" header (mbtool pack) */
#endif
#ifndef CONFIG_IMG_MCUBOOT
#define CONFIG_IMG_MCUBOOT     0   /* MCUboot images (Zephyr CONFIG_BOOTLOADER_MCUBOOT, imgtool sign) */
#endif
#ifndef CONFIG_IMG_RAW
#define CONFIG_IMG_RAW         0   /* bare Cortex-M vector table at the slot start (FreeRTOS, bare metal) */
#endif

/* ---- boot-time image check --------------------------------------------------------
 *   0 every boot: SHA-256 of the payload (and the signature) on every start
 *   1 once:       hash an image the first time it boots; later boots trust the log's
 *                 "hash checked" flag for that image (header CRC still checked)
 *   2 never:      header checks only (uploads through MimiBoot are still hashed before their
 *                 header is written; images written with a debugger are never checked) */
#ifndef CONFIG_BOOT_VERIFY
#define CONFIG_BOOT_VERIFY          0
#endif
#define CONFIG_BOOT_VERIFY_EVERY    0
#define CONFIG_BOOT_VERIFY_ONCE     1
#define CONFIG_BOOT_VERIFY_NEVER    2

/* ---- port-level switches (ports that can't honour one ignore it) -------------------- */
#ifndef CONFIG_BOOT_LOCK
#define CONFIG_BOOT_LOCK       0   /* write-protect the bootloader region until reset before starting an image */
#endif
#ifndef CONFIG_CONSOLE_USB
#define CONFIG_CONSOLE_USB          0   /* the console over native USB (SAM D: drivers/usb/samd-cdc.c) */
#endif
#ifndef CONFIG_SMP
#define CONFIG_SMP             0   /* mcumgr / SMP over the console (proto/smp.c) */
#endif
#ifndef CONFIG_REVOKE                  /* key revocation (REVOKE_KEYS): on when the build has revocation keys */
#ifdef SLY_REVOKE_KEY_COUNT
#define CONFIG_REVOKE          1
#else
#define CONFIG_REVOKE          0
#endif
#endif
#ifndef CONFIG_ENCRYPTED_IMAGES
#define CONFIG_ENCRYPTED_IMAGES             0   /* take encrypted images (crypto/enc.c): decrypted as they are installed */
#endif
#ifndef CONFIG_OS_HOOKS
#define CONFIG_OS_HOOKS        1   /* OS hooks: handoff v2 (how the last run ended, features, seed) + the RAM mailbox (kernel/mailbox.c) */
#endif
#ifndef CONFIG_LMS
#define CONFIG_LMS             0   /* LMS (hash-based, post-quantum) image signatures (crypto/lms.c) */
#endif
#ifndef CONFIG_BOOT_RECORD
#define CONFIG_BOOT_RECORD     0   /* measured boot: a record of what was checked and run (mimiboot/sly_record.h) */
#endif
#if defined(SLY_CM_CLIENT) || defined(SLY_RP2040_CLIENT) || defined(SLY_RP2350_CLIENT)
#undef CONFIG_ENCRYPTED_IMAGES                  /* an app never decrypts: the key stays in the bootloader */
#define CONFIG_ENCRYPTED_IMAGES             0
#endif
#ifndef CONFIG_TWO_STAGE
#define CONFIG_TWO_STAGE       0   /* fixed stage 0 + two updatable stage-1 copies (kernel/stage0.c) */
#endif
#ifndef CONFIG_LOCK_GOLDEN
#define CONFIG_LOCK_GOLDEN     0   /* with BOOT_LOCK: the golden slot is locked as well */
#endif
#ifndef CONFIG_PROTECTED_FLOOR
#define CONFIG_PROTECTED_FLOOR 0   /* rollback floors also kept in the (locked) bootloader region */
#endif
#ifndef CONFIG_FAULT_HARDENING
#define CONFIG_FAULT_HARDENING 1   /* constant-time double compares, proof tokens, recheck before the jump */
#endif
#ifndef CONFIG_CONSOLE_AUTH
#define CONFIG_CONSOLE_AUTH    0   /* state-changing console commands need a signed challenge ('unlock') */
#endif
#ifndef CONFIG_DEBUG_LOCK
#define CONFIG_DEBUG_LOCK      0   /* never open the debug port; force it closed until reset where the chip can */
#endif
#ifndef CONFIG_SCRUB_RAM
#define CONFIG_SCRUB_RAM       0   /* wipe the bootloader's own RAM (data, stack) before starting an image */
#endif
#ifndef CONFIG_BOARD_LED
#define CONFIG_BOARD_LED             1   /* light the board LED while waiting for a key */
#endif
#ifndef CONFIG_BOARD_BUTTON
#define CONFIG_BOARD_BUTTON          1   /* the board button opens the menu */
#endif

/* ---- tunables ------------------------------------------------------------------ */
#ifndef CONFIG_MENU_SECS
#define CONFIG_MENU_SECS            10      /* boot menu countdown when the config doesn't set one */
#endif
#ifndef CONFIG_TRIES
#define CONFIG_TRIES        3
#endif
#ifndef CONFIG_TRIAL_MS
#define CONFIG_TRIAL_MS     15000
#endif
#ifndef SLY_STRIKES_MAX
#define SLY_STRIKES_MAX          4       /* watchdog resets in a row before a GOOD image is passed over */
#endif

/* ---- consistency: a hand-edited config can't build something broken -------------- */
#if CONFIG_RECV && !CONFIG_CONSOLE
#error "CONFIG_RECV needs CONFIG_CONSOLE (uploads arrive over the console)"
#endif
#if CONFIG_RECV && !CONFIG_SHELL
#error "CONFIG_RECV needs CONFIG_SHELL (mbtool drives uploads from the command line)"
#endif
#if CONFIG_SHELL && !CONFIG_CONSOLE
#error "CONFIG_SHELL needs CONFIG_CONSOLE"
#endif
#if CONFIG_SHELL_DIAG && !CONFIG_SHELL
#error "CONFIG_SHELL_DIAG needs CONFIG_SHELL"
#endif
#if CONFIG_BOOT_VERIFY < 0 || CONFIG_BOOT_VERIFY > 2
#error "CONFIG_BOOT_VERIFY is 0 (every boot), 1 (once) or 2 (never)"
#endif
#if defined(CONFIG_REQUIRE_SIGNATURE) && CONFIG_REQUIRE_SIGNATURE && CONFIG_BOOT_VERIFY != CONFIG_BOOT_VERIFY_EVERY
#error "required signatures need the payload hash on every boot (CONFIG_BOOT_VERIFY 0): a signed header says nothing about a payload nobody hashed"
#endif
#if CONFIG_CONSOLE_AUTH && (!CONFIG_SHELL || !CONFIG_SIGNATURES)
#error "CONFIG_CONSOLE_AUTH needs CONFIG_SHELL (the 'unlock' command) and CONFIG_SIGNATURES (Ed25519)"
#endif
#if CONFIG_PROTECTED_FLOOR && !CONFIG_BOOT_LOCK
#error "CONFIG_PROTECTED_FLOOR needs CONFIG_BOOT_LOCK: an unlocked copy protects nothing"
#endif
#if defined(SLY_BOOT_DIAGNOSTICS) && defined(CONFIG_REQUIRE_SIGNATURE) && CONFIG_REQUIRE_SIGNATURE
#error "SLY_BOOT_DIAGNOSTICS is a bench-only build (it adds raw register dumps): not with required signatures"
#endif
#if CONFIG_MENU_SECS < 1 || CONFIG_MENU_SECS > 600
#error "CONFIG_MENU_SECS must be 1..600"
#endif
#if CONFIG_ENCRYPTED_IMAGES && !CONFIG_RECV
#error "CONFIG_ENCRYPTED_IMAGES needs CONFIG_RECV: encrypted images are decrypted as they are uploaded"
#endif
#if CONFIG_SMP && (!CONFIG_RECV || !CONFIG_CONSOLE)
#error "CONFIG_SMP needs CONFIG_RECV (its uploads write slots the same way) and the console"
#endif
#if CONFIG_TWO_STAGE && !CONFIG_IMG_NATIVE
#error "CONFIG_TWO_STAGE needs CONFIG_IMG_NATIVE: stage-1 copies are MimiBoot images"
#endif
#if CONFIG_CFG_SIGNED && (!CONFIG_CFG_FILE || !CONFIG_SIGNATURES)
#error "CONFIG_CFG_SIGNED needs CONFIG_CFG_FILE and CONFIG_SIGNATURES"
#endif
#if CONFIG_OS_HOOKS && !CONFIG_HANDOFF
#error "CONFIG_OS_HOOKS needs CONFIG_HANDOFF: they extend the handoff, and the mailbox lives in its buffer"
#endif
#if CONFIG_GRUB && !CONFIG_CFG_FILE
#error "CONFIG_GRUB needs CONFIG_CFG_FILE"
#endif
#if !CONFIG_IMG_NATIVE && !CONFIG_IMG_MCUBOOT && !CONFIG_IMG_RAW
#error "enable at least one image format (CONFIG_IMG_NATIVE / _MCUBOOT / _RAW)"
#endif
#if defined(CONFIG_REQUIRE_SIGNATURE) && CONFIG_REQUIRE_SIGNATURE && !CONFIG_SIGNATURES && !CONFIG_LMS
#error "CONFIG_REQUIRE_SIGNATURE needs CONFIG_SIGNATURES or CONFIG_LMS"
#endif
#if CONFIG_TRIES < 1 || CONFIG_TRIES > 255
#error "CONFIG_TRIES must be 1..255"
#endif

#endif
