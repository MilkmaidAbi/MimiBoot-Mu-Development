/*
 * MimiBoot - image headers, verification, writing slots
 */
#include "sly/kernel.h"
#include <string.h>

_Static_assert(sizeof(sly_image_hdr_t) == SLY_IMG_HDR_SIZE, "image header must be 256 bytes");
_Static_assert(SLY_IMG_SIGNED_BYTES == 188, "signed part of the header moved");
_Static_assert(sizeof(sly_bcl_rec_t) == SLY_BCL_REC_SIZE, "log record must be 256 bytes");
_Static_assert(sizeof(sly_bcl_sect_t) == SLY_BCL_REC_SIZE, "log sector header must be one record");
_Static_assert(sizeof(sly_handoff_t) == SLY_HANDOFF_V2_SIZE && offsetof(sly_handoff_t, crc) == 156 &&
               offsetof(sly_handoff_t, features) == SLY_HANDOFF_V1_SIZE && offsetof(sly_handoff_t, crc2) == 316,
               "handoff layout moved");
_Static_assert(sizeof(sly_mailbox_t) <= SLY_HANDOFF_V2_SIZE && sizeof(sly_end_t) == 64, "mailbox doesn't fit the buffer");

const char* sly_slot_name(const sly_platform_t* p, int slot) {
    if (slot == SLY_SLOT_AB) return "ab";
    if (slot < 0 || slot >= p->layout->n_slots) return "-";
    return p->layout->slot[slot].name;
}

int sly_slot_role(const sly_platform_t* p, int slot) {
    return slot >= 0 && slot < p->layout->n_slots ? p->layout->slot[slot].role : SLY_ROLE_NONE;
}

int sly_slot_parse(const sly_platform_t* p, const char* s) {
    if (!s || !*s) return -1;
    for (int i = 0; i < p->layout->n_slots; i++) {
        const char* n = p->layout->slot[i].name;
        size_t k = 0;
        while (n[k] && (s[k] | 0x20) == n[k]) k++;
        if (!n[k] && !s[k]) return i;
    }
    if (!strcmp(s, "golden")) return SLY_SLOT_GOLDEN;
    if (s[0] >= '0' && s[0] <= '9' && !s[1] && s[0] - '0' < p->layout->n_slots) return s[0] - '0';
    return -1;
}

void sly_image_seal(sly_image_hdr_t* h) {
    h->hdr_crc = sly_crc32(0, h, offsetof(sly_image_hdr_t, hdr_crc));
}

// Structural checks only (no hash, no signature): `room` is the slot size
int sly_image_check_header(const sly_platform_t* p, const sly_image_hdr_t* h, uint32_t room) {
    if (h->magic != SLY_IMG_MAGIC) return SLY_E_CORRUPT;
    if (h->hdr_version != SLY_IMG_HDR_VERSION || h->hdr_size != SLY_IMG_HDR_SIZE) return SLY_E_CORRUPT;
    if (sly_crc32(0, h, offsetof(sly_image_hdr_t, hdr_crc)) != h->hdr_crc) return SLY_E_CORRUPT;
    if (h->payload_offset < sizeof(*h) || h->payload_offset % p->layout->sector_size) return SLY_E_CORRUPT;
    if (h->payload_size == 0 || h->payload_offset > room || h->payload_size > room - h->payload_offset) return SLY_E_CORRUPT;
    return SLY_OK;
}

// Which format does the slot hold? MIMG first, then MCUboot, then a bare
// vector table (the magics of the first two can never pass as a stack pointer).
int sly_image_read_header(const sly_platform_t* p, int slot, sly_slot_info_t* out) {
    memset(out, 0, sizeof(*out));
    if (slot < 0 || slot >= p->layout->n_slots) return SLY_E_BADARG;
    const sly_slot_def_t* r = &p->layout->slot[slot];
#if CONFIG_IMG_NATIVE
    if (sly_flash_read(p, r->offset, &out->hdr, sizeof(out->hdr)) != SLY_OK) return SLY_E_IO;
    if (sly_image_check_header(p, &out->hdr, r->size) == SLY_OK) {
        out->header_ok = true;
        out->fmt = SLY_FMT_NATIVE;
        out->hash_off = out->hdr.payload_offset;
        out->hash_len = out->hdr.payload_size;
#if CONFIG_LMS
        out->tlv_flash = r->offset + SLY_IMG_HDR_SIZE;
#endif
        return SLY_OK;
    }
    memset(out, 0, sizeof(*out));
#else
    (void)r;
#endif
#if CONFIG_IMG_MCUBOOT
    if (sly_mcuboot_probe(p, slot, out) == SLY_OK) return SLY_OK;
    memset(out, 0, sizeof(*out));
#endif
#if CONFIG_IMG_RAW
    if (sly_raw_probe(p, slot, out) == SLY_OK) return SLY_OK;
    memset(out, 0, sizeof(*out));
#endif
    return SLY_E_CORRUPT;
}

static int hash_flash(const sly_platform_t* p, uint32_t off, uint32_t len, uint8_t out[32]) {
    if (p->flash->hash && p->flash->hash(p->flash, off, len, out) == SLY_OK) return SLY_OK;
    sly_sha256_t s;
    uint8_t buf[256];
    sly_sha256_init(&s);
    for (uint32_t done = 0; done < len;) {
        uint32_t n = len - done < sizeof(buf) ? len - done : (uint32_t)sizeof(buf);
        if (sly_flash_read(p, off + done, buf, n) != SLY_OK) return SLY_E_IO;
        sly_sha256_update(&s, buf, n);
        done += n;
        sly_wdt_feed(p);                        // a big image takes a while: a watchdog the app left running
    }
    sly_sha256_final(&s, out);
    return SLY_OK;
}

volatile uint8_t sly_checking_slot = SLY_SLOT_NONE;

// Two-stage builds: what may go into (and start from) a slot. A stage-1 slot
// takes only a stage 1 for this target, linked for that very slot; every other
// slot refuses a stage 1 (the flag is in the signed bytes, so it can't be
// stripped). Stage 0 and uploads both ask this; "not the copy that is
// running" is the upload's own rule (sly_sink_slot_begin).
int sly_stage1_accepts(const sly_platform_t* p, int slot, const sly_image_hdr_t* h) {
    if (slot < 0 || slot >= p->layout->n_slots) return SLY_E_BADARG;
    bool s1 = (h->flags & SLY_IMG_F_STAGE1) != 0;
    if (sly_slot_role(p, slot) != SLY_ROLE_STAGE1) return s1 ? SLY_E_REFUSED : SLY_OK;
    if (!s1 || h->load_type != SLY_LOAD_CHAIN) return SLY_E_REFUSED;
    if (strncmp(h->target, p->target, sizeof(h->target))) return SLY_E_UNSUPP;
    if (h->entry != p->layout->slot[slot].offset + h->payload_offset) return SLY_E_REFUSED;   // linked for the other copy
    return SLY_OK;
}

// The header's `entry` is only a claim: the payload's own reset vector must
// point into it where it says it is linked. A build for the other copy (or
// anything else) fails here, before stage 0 jumps into it.
int sly_stage1_vectors_ok(const sly_platform_t* p, int slot, const sly_image_hdr_t* h) {
    uint32_t v[2];
    if (h->payload_size < 8 || sly_flash_read(p, p->layout->slot[slot].offset + h->payload_offset, v, sizeof(v)) != SLY_OK)
        return SLY_E_IO;
    uint32_t lo = p->flash->xip_base + h->entry, pc = v[1] & ~1u;
    return pc >= lo && pc - lo < h->payload_size ? SLY_OK : SLY_E_REFUSED;
}

// A stage 1's signature, against the stage-1 keys only: a leaked app key must
// not be enough to replace the bootloader.
int sly_stage1_check_sig(const sly_platform_t* p, sly_slot_info_t* info) {
    sly_trust_t t = *p->trust;
    t.keys = p->trust->stage1_keys;
    t.p256_keys = p->trust->stage1_p256_keys;
    t.lms_keys = p->trust->stage1_lms_keys;
    sly_platform_t q = *p;
    q.trust = &t;
    return sly_image_check_sig(&q, info);
}

uint32_t sly_ct_diff(const void* a, const void* b, size_t n) {
    const volatile uint8_t* x = a;
    const volatile uint8_t* y = b;
    volatile uint32_t d = 0;
    for (size_t i = 0; i < n; i++) d |= (uint32_t)(x[i] ^ y[i]);
    return d;
}

int sly_image_verify(const sly_platform_t* p, int slot, sly_slot_info_t* info) {
    if (!info->header_ok) return SLY_E_CORRUPT;
    if (info->hash_state) return info->hash_state > 0 ? SLY_OK : SLY_E_CORRUPT;
    if (info->fmt == SLY_FMT_RAW) {              // nothing to check against: bootable as it is
        info->hash_state = 1;
        info->proof_hash = SLY_PROOF_HASH;
        return SLY_OK;
    }
    const sly_slot_def_t* r = &p->layout->slot[slot];
    uint32_t off = info->hdr.payload_offset, len = info->hdr.payload_size;
    if (info->fmt == SLY_FMT_MCUBOOT) { off = info->hash_off; len = info->hash_len; }
    uint8_t got[32];
    if (hash_flash(p, r->offset + off, len, got) != SLY_OK) return SLY_E_IO;
    info->hash_state = -1;
    // compared twice, independently: one skipped branch doesn't pass a wrong hash
    if (sly_ct_diff(got, info->hdr.sha256, 32) != 0) return SLY_E_CORRUPT;
    if (sly_ct_diff(info->hdr.sha256, got, 32) == 0) {
        info->hash_state = 1;
        info->proof_hash = SLY_PROOF_HASH;
    }
    return info->hash_state > 0 ? SLY_OK : SLY_E_CORRUPT;
}

#if CONFIG_SIGNATURES
static uint32_t key_id_of(const uint8_t* key) {
    return (uint32_t)key[0] | (uint32_t)key[1] << 8 | (uint32_t)key[2] << 16 | (uint32_t)key[3] << 24;
}
#endif

// Revocation counts only on a board built to take it (REVOKE_KEYS): elsewhere
// an entry in the store (an app can write one on chips that can't lock it) means nothing.
bool sly_key_revoked(const sly_platform_t* p, uint32_t key_id) {
    return CONFIG_REVOKE && p->trust->revoke_keys && p->trust->revoke_keys->count && p->store &&
           sly_store_count(p, SLY_STORE_KEY_REVOKED, key_id) > 0;
}

#if CONFIG_SIGNATURES && CONFIG_REVOKE
// Keys in one family (image keys, or stage-1 keys) still trusted, leaving `except` out
static int usable(const sly_platform_t* p, const sly_keyring_t* ed, const sly_keyring_p256_t* ec, const sly_keyring_lms_t* lms,
                  uint32_t except, bool* has) {
    int n = 0;
    for (int k = 0; CONFIG_LMS && lms && k < lms->count; k++) {
        uint32_t id = sly_lms_key_id(lms->keys[k]);
        if (id == except) *has = true;
        else if (!sly_key_revoked(p, id)) n++;
    }
    for (int k = 0; ed && k < ed->count; k++) {
        uint32_t id = key_id_of(ed->keys[k]);
        if (id == except) *has = true;
        else if (!sly_key_revoked(p, id)) n++;
    }
    for (int k = 0; ec && k < ec->count; k++) {
        uint32_t id = key_id_of(ec->keys[k]);
        if (id == except) *has = true;
        else if (!sly_key_revoked(p, id)) n++;
    }
    return n;
}
#endif

int sly_key_revoke(const sly_platform_t* p, uint32_t key_id, const uint8_t sig[64]) {
#if CONFIG_SIGNATURES && CONFIG_REVOKE
    if (!p->trust->revoke_keys || !p->trust->revoke_keys->count || !p->store) return SLY_E_UNSUPP;
    bool in_image = false, in_s1 = false;
    int left_image = usable(p, p->trust->keys, p->trust->p256_keys, p->trust->lms_keys, key_id, &in_image);
    int left_s1 = usable(p, p->trust->stage1_keys, p->trust->stage1_p256_keys, p->trust->stage1_lms_keys, key_id, &in_s1);
    if (!in_image && !in_s1) return SLY_E_BADARG;                    // not a key this board trusts
    if ((in_image && !left_image) || (in_s1 && !left_s1)) return SLY_E_REFUSED;     // the last one: nothing could be signed again
    if (sly_key_revoked(p, key_id)) return SLY_OK;
    static const char domain[] = "MimiBoot revoke v1";                 // + its NUL, as mbtool signs it
    uint8_t msg[sizeof(domain) + 16 + 4];
    memcpy(msg, domain, sizeof(domain));
    memset(msg + sizeof(domain), 0, 16);
    for (int i = 0; i < 16 && p->target[i]; i++) msg[sizeof(domain) + i] = (uint8_t)p->target[i];
    for (int i = 0; i < 4; i++) msg[sizeof(domain) + 16 + i] = (uint8_t)(key_id >> (8 * i));
    for (int k = 0; k < p->trust->revoke_keys->count; k++)
        if (sly_ed25519_verify(sig, msg, sizeof(msg), p->trust->revoke_keys->keys[k]))
            return sly_store_append(p, SLY_STORE_KEY_REVOKED, key_id);
    return SLY_E_SIGNATURE;
#else
    (void)p; (void)key_id; (void)sig;
    return SLY_E_UNSUPP;
#endif
}

int sly_tlv_find(const uint8_t* area, size_t n, uint8_t type, size_t* at, size_t* len) {
    size_t i = 0;
    bool found = false, seen_env = false, seen_lms = false;
    while (i < n && area[i] != 0xFF) {
        if (n - i < 4 || area[i + 1] != 0) return SLY_E_CORRUPT;
        size_t l = (size_t)area[i + 2] | (size_t)area[i + 3] << 8;
        if (l > n - i - 4) return SLY_E_CORRUPT;
        bool* seen = area[i] == SLY_ENC_TLV_X25519 ? &seen_env : area[i] == SLY_TLV_LMS_SIG ? &seen_lms : NULL;
        if (!seen || *seen) return SLY_E_CORRUPT;            // unknown, or twice
        *seen = true;
        if (area[i] == type) { *at = i + 4; *len = l; found = true; }
        i += 4 + l;
    }
    for (; i < n; i++)
        if (area[i] != 0xFF) return SLY_E_CORRUPT;
    return found ? SLY_OK : SLY_E_BADARG;
}

#if CONFIG_LMS
typedef struct { const sly_platform_t* p; uint32_t base, len; } flash_sig_t;
static int read_flash_sig(void* ctx, uint32_t off, void* buf, size_t n) {
    const flash_sig_t* f = ctx;
    if (off > f->len || n > f->len - off) return SLY_E_CORRUPT;
    return sly_flash_read(f->p, f->base + off, buf, n);
}

// The LMS signature of an image in a slot: walk the header sector's TLV list in flash
static int lms_in_flash(const sly_platform_t* p, uint32_t tlv, flash_sig_t* out) {
    uint32_t at = 0;
    while (at + 4 <= SLY_TLV_AREA) {
        uint8_t h[4];
        if (sly_flash_read(p, tlv + at, h, 4) != SLY_OK) return SLY_E_IO;
        if (h[0] == 0xFF) break;
        uint32_t l = (uint32_t)h[2] | (uint32_t)h[3] << 8;
        if (h[1] != 0 || l > SLY_TLV_AREA - at - 4) return SLY_E_CORRUPT;
        if (h[0] == SLY_TLV_LMS_SIG) { out->p = p; out->base = tlv + at + 4; out->len = l; return SLY_OK; }
        at += 4 + l;
    }
    return SLY_E_BADARG;
}

static int lms_check(const sly_platform_t* p, sly_slot_info_t* info) {
    const sly_image_hdr_t* h = &info->hdr;
    const sly_keyring_lms_t* ring = p->trust->lms_keys;
    if (!ring || !ring->count) {
        if (p->trust->require_signature) return SLY_E_SIGNATURE;
        info->sig_state = 1;
        info->proof_sig = SLY_PROOF_UNSIGNED;    // nothing to check it against: counts as unsigned
        return SLY_OK;
    }
    if (info->fmt != SLY_FMT_NATIVE && info->fmt != SLY_FMT_NONE) return SLY_E_SIGNATURE;
    sly_lms_ram_t ram = {info->sig_ram, info->sig_ram_len};
    flash_sig_t fl;
    sly_lms_read_t rd;
    void* ctx;
    uint32_t len;
    if (info->sig_ram) {
        rd = sly_lms_read_ram; ctx = &ram; len = info->sig_ram_len;
    } else {
        if (!info->tlv_flash || lms_in_flash(p, info->tlv_flash, &fl) != SLY_OK) return SLY_E_SIGNATURE;
        rd = read_flash_sig; ctx = &fl; len = fl.len;
    }
    for (int k = 0; k < ring->count; k++) {
        const uint8_t* key = ring->keys[k];
        if (sly_lms_key_id(key) != h->key_id || sly_key_revoked(p, h->key_id)) continue;
        sly_wdt_feed(p);
        if (sly_lms_verify(h, SLY_IMG_SIGNED_BYTES, key, rd, ctx, len)) {
            info->sig_state = 1;
            info->proof_sig = SLY_PROOF_SIG;
            return SLY_OK;
        }
    }
    return SLY_E_SIGNATURE;
}
#endif

// Signed: the key named by key_id must be in the build's keyring and the
// signature must verify. Unsigned: fine unless the build requires signatures.
// LMS (SLY_IMG_F_LMS): against the LMS keys only, the signature from the header
// sector (or the upload's, in RAM).
// Ed25519 (the default) signs the first SLY_IMG_SIGNED_BYTES of the header;
// ECDSA P-256 (SLY_IMG_F_ECDSA) signs their SHA-256. MCUboot images: the
// signature is over the image's 32-byte SHA-256 digest (imgtool's default,
// non-pure mode) and any key of the right kind may match; sly_image_verify then
// makes sure the digest is the real one.
int sly_image_check_sig(const sly_platform_t* p, sly_slot_info_t* info) {
    if (info->sig_state) return info->sig_state > 0 ? SLY_OK : SLY_E_SIGNATURE;
    const sly_image_hdr_t* h = &info->hdr;
    info->sig_state = -1;
    if (!(h->flags & SLY_IMG_F_SIGNED)) {
        if (!p->trust->require_signature) { info->sig_state = 1; info->proof_sig = SLY_PROOF_UNSIGNED; }
        return info->sig_state > 0 ? SLY_OK : SLY_E_SIGNATURE;
    }
    if (h->flags & SLY_IMG_F_LMS) {
#if CONFIG_LMS
        return lms_check(p, info);
#else
        // built without LMS: like any signature this build can't check, it counts as unsigned
        if (!p->trust->require_signature) { info->sig_state = 1; info->proof_sig = SLY_PROOF_UNSIGNED; }
        return info->sig_state > 0 ? SLY_OK : SLY_E_SIGNATURE;
#endif
    }
#if CONFIG_SIGNATURES
    bool ecdsa = (h->flags & SLY_IMG_F_ECDSA) != 0;
    bool have_keys = ecdsa ? (CONFIG_ECDSA && p->trust->p256_keys && p->trust->p256_keys->count) : (p->trust->keys && p->trust->keys->count);
    if (!have_keys) {
        if (p->trust->require_signature) return SLY_E_SIGNATURE;
        info->sig_state = 1;
        info->proof_sig = SLY_PROOF_UNSIGNED;      // nothing to check it against: counts as unsigned
        return SLY_OK;
    }
    if (ecdsa) {
#if CONFIG_ECDSA
        uint8_t digest[32];
        if (info->fmt == SLY_FMT_MCUBOOT) {
            memcpy(digest, h->sha256, 32);
        } else {
            sly_sha256_t s;
            sly_sha256_init(&s);
            sly_sha256_update(&s, h, SLY_IMG_SIGNED_BYTES);
            sly_sha256_final(&s, digest);
        }
        for (int k = 0; k < p->trust->p256_keys->count; k++) {
            const uint8_t* key = p->trust->p256_keys->keys[k];
            if (info->fmt != SLY_FMT_MCUBOOT && key_id_of(key) != h->key_id) continue;
            if (sly_key_revoked(p, key_id_of(key))) continue;
            sly_wdt_feed(p);
            if (sly_ecdsa_p256_verify(h->signature, digest, key)) {
                info->sig_state = 1;
                info->proof_sig = SLY_PROOF_SIG;
                return SLY_OK;
            }
        }
#endif
        return SLY_E_SIGNATURE;
    }
    for (int k = 0; k < p->trust->keys->count; k++) {
        const uint8_t* key = p->trust->keys->keys[k];
        if (sly_key_revoked(p, key_id_of(key))) continue;
        sly_wdt_feed(p);                            // a check can take seconds on a slow part
        bool ok;
        if (info->fmt == SLY_FMT_MCUBOOT) {
            ok = sly_ed25519_verify(h->signature, h->sha256, 32, key);
        } else {
            if (key_id_of(key) != h->key_id) continue;
            ok = sly_ed25519_verify(h->signature, h, SLY_IMG_SIGNED_BYTES, key);
        }
        if (ok) { info->sig_state = 1; info->proof_sig = SLY_PROOF_SIG; return SLY_OK; }
    }
    return SLY_E_SIGNATURE;
#else
    // Built without signature support: a signed image counts as unsigned.
    if (!p->trust->require_signature) { info->sig_state = 1; info->proof_sig = SLY_PROOF_UNSIGNED; }
    return info->sig_state > 0 ? SLY_OK : SLY_E_SIGNATURE;
#endif
}

// ---------------------------------------------------------------------------
// Writing. Erase the header sector first (the slot is now "empty"), write
// the payload, and only then the header: a power cut anywhere before the
// header lands leaves an empty slot, never one that claims a payload.
// ---------------------------------------------------------------------------

int sly_slot_erase(const sly_platform_t* p, int slot, uint32_t bytes) {
    if (slot < 0 || slot >= p->layout->n_slots) return SLY_E_BADARG;
    const sly_slot_def_t* r = &p->layout->slot[slot];
    uint32_t ss = p->layout->sector_size;
    uint32_t need = SLY_IMG_PAYLOAD_OFF + bytes;
    if (bytes > r->size || need > r->size) return SLY_E_NOSPACE;
    uint32_t len = (need + ss - 1) / ss * ss;
    // A slot needn't be a multiple of sector_size (1 KB STM32 pages: a 38 KB slot),
    // but it always ends on a real erase boundary: erase up to there.
    if (len > r->size) len = r->size;
    int rc = sly_flash_erase(p, r->offset, ss);
    if (rc == SLY_OK && len > ss) rc = sly_flash_erase(p, r->offset + ss, len - ss);
#if CONFIG_IMG_MCUBOOT
    // an MCUboot trailer left at the end of the slot by an earlier image would
    // confirm the next one before it ever ran (sly_mcuboot_confirmed)
    if (rc == SLY_OK && len < r->size) rc = sly_flash_erase(p, r->offset + r->size - ss, ss);
#endif
    return rc;
}

int sly_slot_write(const sly_platform_t* p, int slot, uint32_t payload_off, const void* data, size_t len) {
    if (slot < 0 || slot >= p->layout->n_slots) return SLY_E_BADARG;
    const sly_slot_def_t* r = &p->layout->slot[slot];
    uint32_t page = p->layout->page_size;
    uint32_t start = SLY_IMG_PAYLOAD_OFF + payload_off;
    if (start + len > r->size) return SLY_E_NOSPACE;
    uint8_t buf[256];
    if (page > sizeof(buf)) return SLY_E_UNSUPP;
    const uint8_t* src = data;
    while (len) {
        uint32_t at = start % page;
        uint32_t n = page - at < len ? page - at : (uint32_t)len;
        memset(buf, 0xFF, page);                        // 0xFF programs nothing
        memcpy(buf + at, src, n);
        int rc = sly_flash_program(p, r->offset + start - at, buf, page);
        if (rc != SLY_OK) return rc;
        start += n; src += n; len -= n;
    }
    return SLY_OK;
}

// An LMS signature into the (erased) header sector's TLV list: TLV head + signature,
// page by page, each page programmed once (write-once flash units), the rest 0xFF.
int sly_slot_write_lms(const sly_platform_t* p, int slot, const uint8_t* sig, size_t len) {
    if (slot < 0 || slot >= p->layout->n_slots || len > SLY_TLV_AREA - 4) return SLY_E_BADARG;
    uint32_t page = p->layout->page_size;
    uint8_t buf[256];
    if (page > sizeof(buf) || SLY_IMG_HDR_SIZE % page) return SLY_E_UNSUPP;
    const uint8_t head[4] = {SLY_TLV_LMS_SIG, 0, (uint8_t)len, (uint8_t)(len >> 8)};
    for (uint32_t at = 0; at < 4 + len; at += page) {
        for (uint32_t i = 0; i < page; i++) {
            uint32_t k = at + i;
            buf[i] = k < 4 ? head[k] : k - 4 < len ? sig[k - 4] : 0xFF;
        }
        int rc = sly_flash_program(p, p->layout->slot[slot].offset + SLY_IMG_HDR_SIZE + at, buf, page);
        if (rc != SLY_OK) return rc;
    }
    return SLY_OK;
}

int sly_slot_write_header(const sly_platform_t* p, int slot, const sly_image_hdr_t* hdr) {
    if (slot < 0 || slot >= p->layout->n_slots) return SLY_E_BADARG;
    uint8_t buf[256];
    memcpy(buf, hdr, sizeof(*hdr));
    return sly_flash_program(p, p->layout->slot[slot].offset, buf, sizeof(buf));
}
