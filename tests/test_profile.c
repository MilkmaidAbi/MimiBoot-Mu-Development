/*
 * Smoke test for one feature profile (tests/test_profiles.py builds this once
 * per profile with a different sly_config.h): whatever is switched off, the
 * core must still pick and boot what it can.
 */
#include "tests/sim_port.h"
#include "tests/gen_signed.h"
#include <stdio.h>
#include <string.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

__attribute__((unused)) static void payload(uint8_t* b, uint32_t n, uint32_t seed) {
    uint32_t x = seed * 2654435761u + 1;
    for (uint32_t i = 0; i < n; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; b[i] = (uint8_t)x; }
}

#if CONFIG_IMG_NATIVE
static void put_native(int slot, uint32_t seed, uint32_t version) {
    static uint8_t body[3000];
    payload(body, sizeof body, seed);
    sly_image_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = SLY_IMG_MAGIC; h.hdr_version = SLY_IMG_HDR_VERSION; h.hdr_size = SLY_IMG_HDR_SIZE;
    h.load_type = SLY_LOAD_CHAIN; h.payload_offset = SLY_IMG_PAYLOAD_OFF; h.payload_size = sizeof body;
    h.version = version; h.arch = SLY_ARCH_ARM;
    memcpy(h.name, "profile", 8); memcpy(h.target, "sim", 4);
    sly_sha256_t s; sly_sha256_init(&s); sly_sha256_update(&s, body, sizeof body); sly_sha256_final(&s, h.sha256);
    sly_image_seal(&h);
    CHECK(sly_slot_erase(&sim_port, slot, sizeof body) == SLY_OK, "erase");
    CHECK(sly_slot_write(&sim_port, slot, 0, body, sizeof body) == SLY_OK, "write");
    CHECK(sly_slot_write_header(&sim_port, slot, &h) == SLY_OK, "header");
}
#endif

#if CONFIG_IMG_MCUBOOT
// A minimal MCUboot image: 0x200 header, body, TLV info + SHA256 TLV.
static void put_mcuboot(int slot, uint32_t seed) {
    uint32_t off = sim_port.layout->slot[slot].offset;
    uint8_t img[0x200 + 1024 + 4 + 36];
    memset(img, 0, sizeof img);
    uint32_t magic = 0x96f3b83du, hs = 0x200, isz = 1024;
    memcpy(img, &magic, 4);
    img[8] = (uint8_t)hs; img[9] = (uint8_t)(hs >> 8);
    memcpy(img + 12, &isz, 4);
    img[20] = 1; img[21] = 2; img[22] = 3;          // v1.2.3
    payload(img + hs, isz, seed);
    uint8_t* t = img + hs + isz;
    t[0] = 0x07; t[1] = 0x69; t[2] = 40; t[3] = 0;  // info 0x6907, total 4 + 36
    t[4] = 0x10; t[5] = 0; t[6] = 32; t[7] = 0;     // SHA256
    sly_sha256_t s; sly_sha256_init(&s); sly_sha256_update(&s, img, hs + isz); sly_sha256_final(&s, t + 8);
    memset(sim_flash + off, 0xFF, 0x2000);
    memcpy(sim_flash + off, img, sizeof img);
    uint32_t end = off + sim_port.layout->slot[slot].size;
    memset(sim_flash + end - 0x100, 0xFF, 0x100);   // a clean trailer area
}

// put_mcuboot()'s image with IMAGE_F_RAM_LOAD: MCUboot's digest covers header + image (+ protected
// TLVs); the bootloader copies the image to `load` and must check that copy against it
__attribute__((unused)) static void put_mcuboot_ram(int slot, uint32_t seed, uint32_t load) {
    uint32_t off = sim_port.layout->slot[slot].offset;
    uint8_t img[0x200 + 1024 + 4 + 36];
    memset(img, 0, sizeof img);
    uint32_t magic = 0x96f3b83du, hs = 0x200, isz = 1024, flags = 0x20;
    memcpy(img, &magic, 4);
    memcpy(img + 4, &load, 4);
    img[8] = (uint8_t)hs; img[9] = (uint8_t)(hs >> 8);
    memcpy(img + 12, &isz, 4);
    memcpy(img + 16, &flags, 4);
    img[20] = 1; img[21] = 2; img[22] = 3;
    payload(img + hs, isz, seed);
    uint8_t* t = img + hs + isz;
    t[0] = 0x07; t[1] = 0x69; t[2] = 40; t[3] = 0;
    t[4] = 0x10; t[5] = 0; t[6] = 32; t[7] = 0;
    sly_sha256_t s; sly_sha256_init(&s); sly_sha256_update(&s, img, hs + isz); sly_sha256_final(&s, t + 8);
    memset(sim_flash + off, 0xFF, 0x2000);
    memcpy(sim_flash + off, img, sizeof img);
}

// MCUboot's image trailer at the end of the slot (bootutil_misc.h): magic in the
// last 16 bytes, image_ok at ALIGN_DOWN(size - 16 - align, align). align 8 has
// its own 16-byte magic; other values put the align in the first two bytes.
static void put_trailer(int slot, uint32_t align, int image_ok) {
    static const uint8_t magic8[16] = { 0x77, 0xc2, 0x95, 0xf3, 0x60, 0xd2, 0xef, 0x7f,
                                        0x35, 0x52, 0x50, 0x0f, 0x2c, 0xb6, 0x79, 0x80 };
    static const uint8_t magic14[14] = { 0x2d, 0xe1, 0x5d, 0x29, 0x41, 0x0b, 0x8d, 0x77, 0x67, 0x9c, 0x11, 0x0f, 0x1f, 0x8a };
    uint32_t off = sim_port.layout->slot[slot].offset, size = sim_port.layout->slot[slot].size;
    uint8_t* m = sim_flash + off + size - 16;
    if (align == 8) memcpy(m, magic8, 16);
    else { m[0] = (uint8_t)align; m[1] = (uint8_t)(align >> 8); memcpy(m + 2, magic14, 14); }
    uint32_t ok_off = (size - 16 - align) / align * align;
    sim_flash[off + ok_off] = (uint8_t)image_ok;
}

#if CONFIG_ECDSA
// put_mcuboot()'s image plus an ECDSA_SIG TLV (0x22, DER) made by tests/gen_signed.py
static void put_mcuboot_ecdsa(int slot, int corrupt) {
    put_mcuboot(slot, MCUBOOT_ECDSA_SEED);
    uint32_t at = sim_port.layout->slot[slot].offset + 0x200 + 1024;
    uint32_t n = sizeof mcuboot_ecdsa_der;
    uint8_t* t = sim_flash + at;
    t[2] = (uint8_t)(40 + 4 + n);                   // the TLV area grows by one entry
    uint8_t* e = t + 40;
    e[0] = 0x22; e[1] = 0; e[2] = (uint8_t)n; e[3] = 0;
    memcpy(e + 4, mcuboot_ecdsa_der, n);
    if (corrupt) e[4 + n - 3] ^= 0x01;              // a bit of s
}
#endif

// An MCUboot image with security counters (TLV 0x50): `prot` in the protected
// TLV area (which the digest and signature cover), `unprot` in the unprotected
// one (which nothing covers: anyone can add to it). -1: none there.
static void put_mcuboot_seccnt(int slot, int32_t prot, int32_t unprot) {
    uint32_t off = sim_port.layout->slot[slot].offset;
    static uint8_t img[0x200 + 1024 + 12 + 48];
    memset(img, 0, sizeof img);
    uint32_t magic = 0x96f3b83du, hs = 0x200, isz = 1024, psz = prot >= 0 ? 12 : 0;
    memcpy(img, &magic, 4);
    img[8] = (uint8_t)hs; img[9] = (uint8_t)(hs >> 8);
    img[10] = (uint8_t)psz;
    memcpy(img + 12, &isz, 4);
    img[20] = 1;
    payload(img + hs, isz, 11);
    uint8_t* t = img + hs + isz;
    if (prot >= 0) {
        t[0] = 0x08; t[1] = 0x69; t[2] = 12; t[3] = 0;      // protected info 0x6908, total 12
        t[4] = 0x50; t[5] = 0; t[6] = 4; t[7] = 0;
        memcpy(t + 8, &prot, 4);
        t += 12;
    }
    uint8_t total = (uint8_t)(4 + 36 + (unprot >= 0 ? 8 : 0));
    t[0] = 0x07; t[1] = 0x69; t[2] = total; t[3] = 0;       // unprotected info 0x6907
    t[4] = 0x10; t[5] = 0; t[6] = 32; t[7] = 0;              // SHA256 of header + body + protected TLVs
    sly_sha256_t s; sly_sha256_init(&s); sly_sha256_update(&s, img, hs + isz + psz); sly_sha256_final(&s, t + 8);
    if (unprot >= 0) {
        t[40] = 0x50; t[41] = 0; t[42] = 4; t[43] = 0;
        memcpy(t + 44, &unprot, 4);
    }
    memset(sim_flash + off, 0xFF, 0x2000);
    memcpy(sim_flash + off, img, sizeof img);
}

static int state_of(int slot) {
    sly_bcl_t lg;
    sly_bcl_load(&lg, &sim_port);
    return lg.cur.slot[slot].state;
}
#endif

int main(void) {
    printf("profile:%s%s%s%s%s%s%s\n", CONFIG_CONSOLE ? " console" : "", CONFIG_SIGNATURES ? " sig" : "",
           CONFIG_CFG_FILE ? " cfg" : "", CONFIG_CONTROL ? " control" : "", CONFIG_IMG_NATIVE ? " native" : "",
           CONFIG_IMG_MCUBOOT ? " mcuboot" : "", CONFIG_IMG_RAW ? " raw" : "");

    // nothing installed: no boot, and the core neither crashes nor loops forever
    sim_reset();
    sim_outcome_t o = sim_power_on();
    CHECK(o != SIM_BOOTED && o != SIM_RETURNED, "empty flash booted something (%d)", o);

#if CONFIG_IMG_NATIVE
    // golden only: boots without a trial; then an A/B update is tried first
    sim_reset();
    put_native(SLY_SLOT_GOLDEN, 7, SLY_VERSION(1, 0, 0));
    CHECK(sim_power_on() == SIM_BOOTED && sim.booted_slot == SLY_SLOT_GOLDEN, "golden (slot %d)", sim.booted_slot);
    put_native(SLY_SLOT_A, 9, SLY_VERSION(2, 0, 0));
    CHECK(sim_power_on() == SIM_BOOTED && sim.booted_slot == SLY_SLOT_A, "update in A (slot %d)", sim.booted_slot);
    // never confirmed: with trials it is rolled back after CONFIG_TRIES boots,
    // without them it stays (firmware that doesn't know about MimiBoot)
    for (int i = 0; i < CONFIG_TRIES + 1; i++) sim_power_on();
    CHECK(sim.outcome == SIM_BOOTED && sim.booted_slot == (CONFIG_AB_TRIAL ? SLY_SLOT_GOLDEN : SLY_SLOT_A),
          "unconfirmed update after %d boots: slot %d", CONFIG_TRIES + 1, sim.booted_slot);
    if (!CONFIG_AB_TRIAL) put_native(SLY_SLOT_A, 9, SLY_VERSION(2, 0, 0));    // same image: no-op rewrite
    // corrupt the payload of an image that has already booted
    sim_flash[sim_port.layout->slot[SLY_SLOT_A].offset + SLY_IMG_PAYLOAD_OFF + 10] ^= 1;
#if CONFIG_BOOT_VERIFY == CONFIG_BOOT_VERIFY_EVERY || CONFIG_AB_TRIAL
    CHECK(sim_power_on() == SIM_BOOTED && sim.booted_slot == SLY_SLOT_GOLDEN, "corrupt A skipped (slot %d)", sim.booted_slot);
#else
    // BOOT_VERIFY once / never: the documented trade-off - an image already
    // checked (or never checked) boots on its header alone
    CHECK(sim_power_on() == SIM_BOOTED && sim.booted_slot == SLY_SLOT_A, "header-only boot of the known A (slot %d)", sim.booted_slot);
#endif
#if CONFIG_BOOT_VERIFY != CONFIG_BOOT_VERIFY_EVERY
    // a *new* image that is corrupt before its first boot
    sim_reset();
    put_native(SLY_SLOT_GOLDEN, 7, SLY_VERSION(1, 0, 0));
    put_native(SLY_SLOT_A, 21, SLY_VERSION(3, 0, 0));
    sim_flash[sim_port.layout->slot[SLY_SLOT_A].offset + SLY_IMG_PAYLOAD_OFF + 99] ^= 1;
    o = sim_power_on();
#if CONFIG_BOOT_VERIFY == CONFIG_BOOT_VERIFY_ONCE
    CHECK(o == SIM_BOOTED && sim.booted_slot == SLY_SLOT_GOLDEN, "once: the first boot hashes, corrupt new A refused (slot %d)", sim.booted_slot);
    sly_bcl_t lg;
    sly_bcl_load(&lg, &sim_port);
    CHECK(lg.cur.slot[SLY_SLOT_GOLDEN].flags & SLY_SF_HASH_OK, "once: golden's hash recorded as checked");
    CHECK(lg.cur.slot[SLY_SLOT_A].state == SLY_ST_BAD, "once: the corrupt new A is marked bad");
#else
    CHECK(o == SIM_BOOTED && sim.booted_slot == SLY_SLOT_A, "never: header checks only (slot %d)", sim.booted_slot);
#endif
#endif
#endif

#if CONFIG_IMG_MCUBOOT
    sim_reset();
    put_mcuboot(SLY_SLOT_A, 3);
    CHECK(sim_power_on() == SIM_BOOTED && sim.booted_slot == SLY_SLOT_A, "mcuboot in A (slot %d)", sim.booted_slot);
    CHECK(sim.booted_hdr.payload_offset == 0x200 && sim.booted_hdr.version == SLY_VERSION(1, 2, 3), "mcuboot hdr");
    sim_flash[sim_port.layout->slot[SLY_SLOT_A].offset + 0x200 + 5] ^= 0x80;     // flip a code byte
    o = sim_power_on();                             // same flash, same log: the trial image is re-hashed
#if CONFIG_BOOT_VERIFY == CONFIG_BOOT_VERIFY_EVERY
    CHECK(o != SIM_BOOTED || sim.booted_slot != SLY_SLOT_A, "corrupt mcuboot image booted");
#else
    CHECK(o == SIM_BOOTED && sim.booted_slot == SLY_SLOT_A, "hash checked once: known mcuboot image boots on its header");
#endif

    // direct-xip confirmation: a Zephyr app's boot_write_img_confirmed() (or
    // imgtool --confirm) sets image_ok in the trailer; that confirms the image
    // like sly_client_confirm() would
    sim_reset();
    put_mcuboot(SLY_SLOT_A, 4);
    CHECK(sim_power_on() == SIM_BOOTED && sim.booted_slot == SLY_SLOT_A, "mcuboot in A boots");
    CHECK(state_of(SLY_SLOT_A) == (CONFIG_AB_TRIAL ? SLY_ST_TRIAL : SLY_ST_GOOD), "first boot: %s",
          CONFIG_AB_TRIAL ? "a trial" : "trusted (no trials)");
    put_trailer(SLY_SLOT_A, 8, 0xFF);                // magic, image_ok not set yet
    sim_power_on();
    CHECK(state_of(SLY_SLOT_A) == (CONFIG_AB_TRIAL ? SLY_ST_TRIAL : SLY_ST_GOOD), "trailer without image_ok: still a trial");
    put_trailer(SLY_SLOT_A, 8, 0x01);                // the app confirmed itself
    CHECK(sim_power_on() == SIM_BOOTED && sim.booted_slot == SLY_SLOT_A, "boots");
    CHECK(state_of(SLY_SLOT_A) == SLY_ST_GOOD, "image_ok in the trailer: confirmed (state %d)", state_of(SLY_SLOT_A));
    for (int i = 0; i < CONFIG_TRIES + 1; i++) sim_power_on();
    CHECK(sim.outcome == SIM_BOOTED && sim.booted_slot == SLY_SLOT_A, "and it stays (no rollback)");

    // BOOT_MAX_ALIGN 32: the other magic layout, image_ok further down
    sim_reset();
    put_mcuboot(SLY_SLOT_B, 5);
    put_trailer(SLY_SLOT_B, 32, 0x01);               // confirmed before its first boot (a permanent upgrade)
    CHECK(sim_power_on() == SIM_BOOTED && sim.booted_slot == SLY_SLOT_B, "align-32 trailer image boots");
    CHECK(state_of(SLY_SLOT_B) == SLY_ST_GOOD, "align-32 trailer: confirmed (state %d)", state_of(SLY_SLOT_B));

    // the security counter counts only from the protected TLVs: an unprotected one
    // is unsigned, so anyone could raise or invent it (BUGS.md 1, as MCUboot's CVE-2024-32883)
    {
        sly_slot_info_t inf;
        sim_reset();
        put_mcuboot_seccnt(SLY_SLOT_A, 1, 99);
        CHECK(sly_mcuboot_probe(&sim_port, SLY_SLOT_A, &inf) == SLY_OK && inf.hdr.security_version == 1,
              "SEC_CNT: the protected one (1), not the unprotected one (got %u)", (unsigned)inf.hdr.security_version);
        put_mcuboot_seccnt(SLY_SLOT_A, -1, 99);
        CHECK(sly_mcuboot_probe(&sim_port, SLY_SLOT_A, &inf) == SLY_OK && inf.hdr.security_version == 0,
              "SEC_CNT only in the unprotected TLVs: ignored (got %u)", (unsigned)inf.hdr.security_version);
        put_mcuboot_seccnt(SLY_SLOT_A, 7, -1);
        CHECK(sly_mcuboot_probe(&sim_port, SLY_SLOT_A, &inf) == SLY_OK && inf.hdr.security_version == 7,
              "SEC_CNT in the protected TLVs: taken (got %u)", (unsigned)inf.hdr.security_version);
    }

#if CONFIG_RAM_IMAGES
    // an MCUboot RAM-load image: the copy in RAM is checked against MCUboot's digest, which also
    // covers the header (BUGS.md 6: compared with the copy alone, it could never boot)
    sim_reset();
    put_mcuboot_ram(SLY_SLOT_A, 12, SIM_RAM_BASE + 0x8000);
    o = sim_power_on();
    CHECK(o == SIM_BOOTED && sim.booted_slot == SLY_SLOT_A, "MCUboot RAM-load image boots (%d, slot %d)", o, sim.booted_slot);
    CHECK(!memcmp(sim_ram + 0x8000, sim_flash + sim_port.layout->slot[SLY_SLOT_A].offset + 0x200, 1024),
          "its image is in RAM at its load address");
    sim_reset();
    put_mcuboot_ram(SLY_SLOT_A, 12, SIM_RAM_BASE + 0x8000);
    sim_flash[sim_port.layout->slot[SLY_SLOT_A].offset + 0x200 + 77] ^= 0x01;      // the image changed after signing
    o = sim_power_on();
    CHECK(o != SIM_BOOTED || sim.booted_slot != SLY_SLOT_A, "a damaged MCUboot RAM-load image doesn't start");
#endif

    // anything that isn't a trailer magic is ignored
    sim_reset();
    put_mcuboot(SLY_SLOT_A, 6);
    put_trailer(SLY_SLOT_A, 8, 0x01);
    sim_flash[sim_port.layout->slot[SLY_SLOT_A].offset + sim_port.layout->slot[SLY_SLOT_A].size - 3] ^= 0x40;
    sim_power_on();
    CHECK(state_of(SLY_SLOT_A) == (CONFIG_AB_TRIAL ? SLY_ST_TRIAL : SLY_ST_GOOD), "damaged magic: no confirmation");

#if CONFIG_ECDSA
    // imgtool-style ECDSA P-256 (DER, over the image digest), signatures required
    sim_reset();
    sim_trust.require_signature = true;
    put_mcuboot_ecdsa(SLY_SLOT_A, 0);
    CHECK(sim_power_on() == SIM_BOOTED && sim.booted_slot == SLY_SLOT_A, "MCUboot + ECDSA_SIG TLV boots with signatures required");
    sim_reset();
    sim_trust.require_signature = true;
    put_mcuboot_ecdsa(SLY_SLOT_A, 1);
    o = sim_power_on();
    CHECK(o != SIM_BOOTED, "MCUboot + a damaged ECDSA signature: refused");
    sim_trust.require_signature = false;
#endif
#endif

#if CONFIG_IMG_RAW
    sim_reset();
    uint32_t vt[2] = { 0x20008000u, 0x00040101u };
    memcpy(sim_flash + sim_port.layout->slot[SLY_SLOT_GOLDEN].offset, vt, sizeof vt);
    CHECK(sim_power_on() == SIM_BOOTED && sim.booted_slot == SLY_SLOT_GOLDEN, "raw golden (slot %d)", sim.booted_slot);
#endif

    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
