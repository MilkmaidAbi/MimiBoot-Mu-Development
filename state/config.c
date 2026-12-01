/*
 * MimiBoot - boot config (see mimiboot.h for the format)
 *
 * Storage: two sectors, each [header 256 B][text]. The header carries a
 * sequence number and CRCs of itself and the text; the newest valid copy
 * wins. A save erases the *older* copy, writes the text, and writes the
 * header last, so a power cut mid-save leaves the previous config in force.
 *
 * Parsing never fails as a whole: bad lines are counted and skipped, a bad
 * entry is dropped, and a config with no usable entry falls back to the
 * built-in one. Nothing in here can affect security (keys, signature
 * requirements and the rollback floor are not config keys).
 */
#include "sly/kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Boot services are serialized: these workspaces are shared by parsing and editing. */
#if CONFIG_CFG_FILE
static char cfg_source[SLY_CFG_MAX + 1], cfg_translated[SLY_CFG_MAX + 1];
#endif

#define CFG_MAGIC 0x4643424Du /* "MBCF" */
#define CFG_HDR 256

#define CFG_F_SIGNED 0x00000001u

typedef struct {
    uint32_t magic, seq, len, text_crc;
    uint32_t version;           /* signed configs: chosen by the signer, never goes down */
    uint32_t flags;             /* CFG_F_SIGNED */
    uint8_t sig[64];            /* Ed25519, see sly_config_save_signed() */
    uint8_t reserved[CFG_HDR - 24 - 64 - 4];
    uint32_t crc;
} cfg_hdr_t;

_Static_assert(sizeof(cfg_hdr_t) == CFG_HDR, "config header must be one page");

#if CONFIG_CFG_FILE
#define CFG_DOMAIN "MimiBoot config v1"
typedef struct {
    char domain[sizeof CFG_DOMAIN];
    char target[16];
    uint8_t version[4], len[4];
    uint8_t digest[32];
} cfg_msg_t;

static void put_le32(uint8_t *b, uint32_t v) {
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
}

#ifdef SLY_TEST_COUNTERS
uint32_t sly_cfg_sig_checks;    /* host tests: how many signature checks a load costs */
#endif

// Does a trusted key sign this config (version, length, SHA-256 of its text)?
static bool cfg_sig_ok(const sly_platform_t *p, uint32_t version, uint32_t len, const uint8_t digest[32], const uint8_t sig[64]) {
#ifdef SLY_TEST_COUNTERS
    sly_cfg_sig_checks++;
#endif
    if (!p->trust->keys || !p->trust->keys->count)
        return false;
    cfg_msg_t m;
    memset(&m, 0, sizeof m);
    memcpy(m.domain, CFG_DOMAIN, sizeof CFG_DOMAIN);
    strncpy(m.target, p->target, sizeof m.target);
    put_le32(m.version, version);
    put_le32(m.len, len);
    memcpy(m.digest, digest, 32);
    for (int k = 0; k < p->trust->keys->count; k++)
        if (sly_ed25519_verify(sig, &m, sizeof m, p->trust->keys->keys[k]))
            return true;
    return false;
}

static uint32_t config_floor(const sly_platform_t *p) {
    uint32_t f[SLY_FLOOR_COUNT];
    sly_floor_get(p, f);
    return f[SLY_FLOOR_CONFIG];
}
#endif

// ---------------------------------------------------------------------------
// Built-in
// ---------------------------------------------------------------------------

static void add_entry(sly_config_t *c, const char *name, const char *title, int slot) {
    if (c->n >= SLY_MAX_ENTRIES)
        return;
    sly_entry_t *e = &c->e[c->n++];
    memset(e, 0, sizeof(*e));
    snprintf(e->name, sizeof(e->name), "%s", name);
    snprintf(e->title, sizeof(e->title), "%s", title);
    e->slot = (uint8_t)slot;
}

void sly_config_builtin(const sly_platform_t *p, sly_config_t *c) {
    memset(c, 0, sizeof(*c));
    c->timeout_s = -1;
    add_entry(c, "os", "A/B (newest good image)", SLY_SLOT_AB);
    add_entry(c, "recovery", "golden recovery image", SLY_SLOT_GOLDEN);
    for (int i = 0; i < p->layout->n_slots; i++) {
        if (p->layout->slot[i].role != SLY_ROLE_AUX)
            continue;
        char title[32];
        snprintf(title, sizeof(title), "slot %s", p->layout->slot[i].name);
        add_entry(c, p->layout->slot[i].name, title, i);
    }
}

// ---------------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------------

#if CONFIG_CFG_FILE
static const char *skip_ws(const char *s, const char *end) {
    while (s < end && (*s == ' ' || *s == '\t'))
        s++;
    return s;
}

static bool word_is(const char *w, size_t n, const char *kw) { return strlen(kw) == n && !memcmp(w, kw, n); }
#endif

int sly_config_find(const sly_config_t *c, const char *name) {
    if (!name || !*name)
        return -1;
    for (int i = 0; i < c->n; i++)
        if (!strcmp(c->e[i].name, name))
            return i;
    char *end;
    long v = strtol(name, &end, 10);
    if (!*end && v >= 1 && v <= c->n)
        return (int)v - 1; // menu numbers are 1-based
    return -1;
}

#if !CONFIG_CFG_FILE
/* No config in flash: the built-in entries (A/B, golden, each aux slot) are
 * the whole config. The cfg regions of the layout are left alone. */
int sly_config_parse(const sly_platform_t *p, const char *text, size_t len, sly_config_t *c, char *err, size_t cap) {
    (void)text; (void)len;
    if (err && cap) snprintf(err, cap, "config files are not built in");
    if (p && c) sly_config_builtin(p, c);
    return SLY_E_UNSUPP;
}
int sly_config_load(const sly_platform_t *p, sly_config_t *c) { sly_config_builtin(p, c); return SLY_OK; }
int sly_config_read_text(const sly_platform_t *p, char *buf, size_t cap, uint32_t *seq) { (void)p; (void)buf; (void)cap; (void)seq; return SLY_E_UNSUPP; }
int sly_config_save(const sly_platform_t *p, const char *text, size_t len) { (void)p; (void)text; (void)len; return SLY_E_UNSUPP; }
int sly_config_validate_save(const sly_platform_t *p, const char *t, size_t len, char *err, size_t cap) {
    (void)p; (void)t; (void)len;
    if (err && cap) snprintf(err, cap, "config files are not built in");
    return SLY_E_UNSUPP;
}
int sly_config_set_default(const sly_platform_t *p, const char *name) { (void)p; (void)name; return SLY_E_UNSUPP; }
int sly_config_save_signed(const sly_platform_t *p, const char *text, size_t len, uint32_t version, const uint8_t sig[64]) {
    (void)p; (void)text; (void)len; (void)version; (void)sig;
    return SLY_E_UNSUPP;
}
int sly_config_erase(const sly_platform_t *p) { (void)p; return SLY_E_UNSUPP; }
#else

static void note(int line, const char *what, char *err, size_t cap, int *errors) {
    if (!*errors && err && cap)
        snprintf(err, cap, "line %d: %s", line, what);
    (*errors)++;
}

static int parse_legacy(const sly_platform_t *p, const char *text, size_t len, sly_config_t *c, char *err, size_t errcap) {
    memset(c, 0, sizeof(*c));
    c->timeout_s = -1;
    if (err && errcap)
        err[0] = 0;
    char def_name[16] = "";
    sly_entry_t *cur = NULL;
    bool cur_ok = false;
    int line = 0;
    const char *end = text + len;
    for (const char *s = text; s < end;) {
        const char *eol = s;
        while (eol < end && *eol != '\n')
            eol++;
        line++;
        const char *e = eol;
        while (e > s && (e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'))
            e--;
        const char *w = skip_ws(s, e);
        s = eol < end ? eol + 1 : end;
        if (w >= e || *w == '#')
            continue;
        const char *we = w;
        while (we < e && *we != ' ' && *we != '\t')
            we++;
        size_t wl = (size_t)(we - w);
        const char *arg = skip_ws(we, e);
        size_t al = (size_t)(e - arg);
        // strings must not contain NULs (binary garbage)
        if (memchr(w, 0, (size_t)(e - w))) {
            note(line, "binary data", err, errcap, &c->errors);
            continue;
        }

        if (word_is(w, wl, "entry")) {
            if (cur && !cur_ok)
                c->n--; // drop the previous one: it never got a slot
            cur = NULL;
            if (c->n >= SLY_MAX_ENTRIES) {
                note(line, "too many entries", err, errcap, &c->errors);
                continue;
            }
            if (!al || al >= sizeof(cur->name) || memchr(arg, ' ', al)) {
                note(line, "bad entry name", err, errcap, &c->errors);
                continue;
            }
            bool duplicate = false;
            for (int k = 0; k < c->n; k++)
                if (strlen(c->e[k].name) == al && !memcmp(c->e[k].name, arg, al))
                    duplicate = true;
            if (duplicate) {
                note(line, "duplicate entry ID", err, errcap, &c->errors);
                continue;
            }
            cur = &c->e[c->n++];
            memset(cur, 0, sizeof(*cur));
            memcpy(cur->name, arg, al);
            cur_ok = false;
        } else if (word_is(w, wl, "timeout")) {
            char *x;
            char tmp[12] = "";
            memcpy(tmp, arg, al < sizeof(tmp) - 1 ? al : sizeof(tmp) - 1);
            long v = strtol(tmp, &x, 10);
            if (x == tmp || *x || v < 0 || v > 600)
                note(line, "timeout: 0..600 seconds", err, errcap, &c->errors);
            else
                c->timeout_s = (int)v;
        } else if (word_is(w, wl, "default")) {
            if (!al || al >= sizeof(def_name))
                note(line, "bad default", err, errcap, &c->errors);
            else {
                memset(def_name, 0, sizeof(def_name));
                memcpy(def_name, arg, al);
            }
        } else if (!cur) {
            note(line, "unknown setting (or entry setting outside an entry)", err, errcap, &c->errors);
        } else if (word_is(w, wl, "title")) {
            size_t n = al < sizeof(cur->title) - 1 ? al : sizeof(cur->title) - 1;
            memcpy(cur->title, arg, n);
            cur->title[n] = 0;
        } else if (word_is(w, wl, "args")) {
            if (al >= sizeof(cur->args)) {
                note(line, "args longer than 95 characters", err, errcap, &c->errors);
                continue;
            }
            memcpy(cur->args, arg, al);
            cur->args[al] = 0;
        } else if (word_is(w, wl, "slot")) {
            char tmp[8] = "";
            if (al >= sizeof(tmp)) {
                note(line, "bad slot", err, errcap, &c->errors);
                continue;
            }
            memcpy(tmp, arg, al);
            int sl = !strcmp(tmp, "ab") ? SLY_SLOT_AB : sly_slot_parse(p, tmp);
            if (sl < 0) {
                note(line, "no such slot", err, errcap, &c->errors);
                continue;
            }
            if (sl != SLY_SLOT_AB && sly_slot_role(p, sl) == SLY_ROLE_STAGE1) {
                note(line, "a stage-1 slot holds the bootloader, not an image to boot", err, errcap, &c->errors);
                continue;
            }
            cur->slot = (uint8_t)sl;
            cur_ok = true;
        } else if (word_is(w, wl, "topology")) {
            char a[12] = {0}, b[12] = {0};
            char row[40] = {0};
            if (al >= sizeof row) {
                note(line, "invalid topology", err, errcap, &c->errors);
                continue;
            }
            memcpy(row, arg, al);
            size_t na = strcspn(row, " \t");
            const char *second = row + na;
            second += strspn(second, " \t");
            size_t nb = strcspn(second, " \t");
            const char *tail = second + nb;
            tail += strspn(tail, " \t");
            if (!na || na >= sizeof a || !nb || nb >= sizeof b || *tail) {
                note(line, "topology requires two CPUs", err, errcap, &c->errors);
                continue;
            }
            memcpy(a, row, na);
            memcpy(b, second, nb);
            int cpus[2] = {-1, -1};
            char *names[2] = {a, b};
            for (int k = 0; k < 2; k++) {
                if (!strcmp(names[k], "arm"))
                    cpus[k] = SLY_ARCH_ARM;
                else if (!strcmp(names[k], "riscv"))
                    cpus[k] = SLY_ARCH_RISCV;
                else if (!strcmp(names[k], "auto"))
                    cpus[k] = SLY_ARCH_ANY;
            }
            if (cpus[0] < 0 || cpus[1] < 0)
                note(line, "CPU must be arm/riscv/auto", err, errcap, &c->errors);
            else
                cur->topology = (sly_topology_t){(uint8_t)cpus[0], (uint8_t)cpus[1], 0};
        } else if (word_is(w, wl, "arch")) {
            if (word_is(arg, al, "arm"))
                cur->arch = SLY_ARCH_ARM;
            else if (word_is(arg, al, "riscv"))
                cur->arch = SLY_ARCH_RISCV;
            else if (word_is(arg, al, "any"))
                cur->arch = SLY_ARCH_ANY;
            else
                note(line, "arch: arm, riscv or any", err, errcap, &c->errors);
        } else {
            note(line, "unknown entry setting", err, errcap, &c->errors);
        }
    }
    if (cur && !cur_ok)
        c->n--;
    for (int i = 0; i < c->n; i++)
        if (!c->e[i].title[0])
            snprintf(c->e[i].title, sizeof(c->e[i].title), "%s", c->e[i].name);
    if (!c->n) {
        int errors = c->errors;
        sly_config_builtin(p, c);
        c->errors = errors;
        if (err && errcap && !err[0])
            snprintf(err, errcap, "no usable entry: built-in config");
        return SLY_E_CORRUPT;
    }
    c->def = 0;
    if (def_name[0]) {
        int d = sly_config_find(c, def_name);
        if (d >= 0)
            c->def = d;
        else
            note(0, "default names no entry", err, errcap, &c->errors);
    }
    return SLY_OK;
}

// ---------------------------------------------------------------------------
// Storage
// ---------------------------------------------------------------------------

// A copy whose header and text are intact (magic, CRCs); digest: its text's SHA-256 (CFG_SIGNED)
static bool read_copy(const sly_platform_t *p, int i, cfg_hdr_t *h, uint8_t digest[32]) {
    const sly_region_t *r = &p->layout->cfg[i];
    if (!r->size || sly_flash_read(p, r->offset, h, sizeof(*h)) != SLY_OK)
        return false;
    if (h->magic != CFG_MAGIC || sly_crc32(0, h, offsetof(cfg_hdr_t, crc)) != h->crc)
        return false;
    if (h->len > r->size - CFG_HDR || h->len > SLY_CFG_MAX)
        return false;
    // the text must match its CRC (and, for a signed config, its signature)
    uint32_t crc = 0;
    uint8_t buf[128];
    sly_sha256_t s;
    sly_sha256_init(&s);
    for (uint32_t done = 0; done < h->len;) {
        uint32_t n = h->len - done < sizeof(buf) ? h->len - done : (uint32_t)sizeof(buf);
        if (sly_flash_read(p, r->offset + CFG_HDR + done, buf, n) != SLY_OK)
            return false;
        crc = sly_crc32(crc, buf, n);
        if (CONFIG_CFG_SIGNED) sly_sha256_update(&s, buf, n);
        done += n;
    }
    if (crc != h->text_crc)
        return false;
    if (CONFIG_CFG_SIGNED)
        sly_sha256_final(&s, digest);
    return true;
}

// CFG_SIGNED: only a config a trusted key signed, and not older than one already used
static bool trusted(const sly_platform_t *p, const cfg_hdr_t *h, const uint8_t digest[32]) {
#if CONFIG_CFG_SIGNED
    return (h->flags & CFG_F_SIGNED) && h->version >= config_floor(p) && cfg_sig_ok(p, h->version, h->len, digest, h->sig);
#else
    (void)p, (void)h, (void)digest;
    return true;
#endif
}

// The copy in force: the newer of the intact ones that is trusted. Signatures cost
// seconds on a slow part, so only the newer copy is checked, and the older one only
// if that fails: one check per load, not one per copy.
static int newest(const sly_platform_t *p, cfg_hdr_t *h) {
    cfg_hdr_t c[2];
    uint8_t d[2][32];
    bool ok[2] = { read_copy(p, 0, &c[0], d[0]), read_copy(p, 1, &c[1], d[1]) };
    int first = ok[0] && ok[1] ? (int32_t)(c[1].seq - c[0].seq) > 0 : ok[1];
    for (int k = 0; k < 2; k++) {
        int i = k ? 1 - first : first;
        if (ok[i] && trusted(p, &c[i], d[i])) {
            *h = c[i];
            return i;
        }
    }
    return -1;
}

// the text of the copy in force, and its header
static int read_text(const sly_platform_t *p, char *buf, size_t cap, cfg_hdr_t *hp) {
    cfg_hdr_t h;
    int i = newest(p, &h);
    if (i < 0)
        return SLY_E_CORRUPT;
    if (h.len + 1 > cap)
        return SLY_E_NOSPACE;
    if (sly_flash_read(p, p->layout->cfg[i].offset + CFG_HDR, buf, h.len) != SLY_OK)
        return SLY_E_IO;
    buf[h.len] = 0;
    *hp = h;
    return (int)h.len;
}

int sly_config_read_text(const sly_platform_t *p, char *buf, size_t cap, uint32_t *seq) {
    cfg_hdr_t h;
    int n = read_text(p, buf, cap, &h);
    if (n >= 0 && seq)
        *seq = h.seq;
    return n;
}

int sly_config_load(const sly_platform_t *p, sly_config_t *c) {
    char *text = cfg_source;
    cfg_hdr_t h;
    int n = read_text(p, text, sizeof(cfg_source), &h);    // one pass: the text and its version
    if (n < 0) {
        sly_config_builtin(p, c);
        return SLY_OK;
    }
    sly_config_parse(p, text, (size_t)n, c, NULL, 0);
    c->from_flash = true;
    c->seq = h.seq;
    c->version = h.version;
    return SLY_OK;
}

// Write the text, then the header that makes it count, into the older copy
static int write_copy(const sly_platform_t *p, const char *text, size_t len, uint32_t version, uint32_t flags,
                      const uint8_t sig[64]) {
    if (len > SLY_CFG_MAX)
        return SLY_E_NOSPACE;
    cfg_hdr_t cur;
    int have = newest(p, &cur);
    int to = have < 0 ? 0 : 1 - have;
    const sly_region_t *r = &p->layout->cfg[to];
    if (!r->size || len > r->size - CFG_HDR)
        return SLY_E_NOSPACE;
    int rc = sly_flash_erase(p, r->offset, r->size);
    if (rc != SLY_OK)
        return rc;
    // text first, page by page
    uint32_t page = p->layout->page_size;
    uint8_t buf[256];
    if (page > sizeof(buf))
        return SLY_E_UNSUPP;
    for (uint32_t done = 0; done < len; done += page) {
        uint32_t n = len - done < page ? (uint32_t)(len - done) : page;
        memset(buf, 0xFF, page);
        memcpy(buf, text + done, n);
        if ((rc = sly_flash_program(p, r->offset + CFG_HDR + done, buf, page)) != SLY_OK)
            return rc;
    }
    // the header makes it real
    cfg_hdr_t h;
    memset(&h, 0, sizeof(h));
    h.magic = CFG_MAGIC;
    h.seq = have < 0 ? 1 : cur.seq + 1;
    h.len = (uint32_t)len;
    h.text_crc = sly_crc32(0, text, len);
    h.version = version;
    h.flags = flags;
    if (sig)
        memcpy(h.sig, sig, 64);
    h.crc = sly_crc32(0, &h, offsetof(cfg_hdr_t, crc));
    return sly_flash_program(p, r->offset, &h, sizeof(h));
}

int sly_config_save(const sly_platform_t *p, const char *text, size_t len) {
    if (CONFIG_CFG_SIGNED)
        return SLY_E_REFUSED;    // it wouldn't be used: only signed configs count in this build
    return write_copy(p, text, len, 0, 0, NULL);
}

int sly_config_save_signed(const sly_platform_t *p, const char *text, size_t len, uint32_t version, const uint8_t sig[64]) {
    if (len > SLY_CFG_MAX)
        return SLY_E_NOSPACE;
    uint8_t digest[32];
    sly_sha256_t s;
    sly_sha256_init(&s);
    sly_sha256_update(&s, text, len);
    sly_sha256_final(&s, digest);
    if (!cfg_sig_ok(p, version, (uint32_t)len, digest, sig))
        return SLY_E_SIGNATURE;
    if (version < config_floor(p))
        return SLY_E_REFUSED;    // older than a config already in force: a rollback
    return write_copy(p, text, len, version, CFG_F_SIGNED, sig);
}

int sly_config_erase(const sly_platform_t *p) {
    int rc = SLY_OK;
    for (int i = 0; i < 2 && rc == SLY_OK; i++)
        if (p->layout->cfg[i].size)
            rc = sly_flash_erase(p, p->layout->cfg[i].offset, p->layout->cfg[i].size);
    return rc;
}

int sly_config_parse(const sly_platform_t *p, const char *text, size_t len, sly_config_t *c, char *err, size_t cap) {
    if (!p || !text || !c || len > SLY_CFG_MAX)
        return SLY_E_BADARG;
    char *translated = cfg_translated;
    int rc = sly_grub_translate(text, len, translated, sizeof cfg_translated, err, cap);
    if (rc < 0) {
        sly_config_builtin(p, c);
        c->errors = 1;
        return rc;
    }
    return parse_legacy(p, rc ? translated : text, rc ? strlen(translated) : len, c, err, cap);
}
int sly_config_validate_save(const sly_platform_t *p, const char *t, size_t len, char *err, size_t cap) {
    static sly_config_t c;
    int rc = sly_config_parse(p, t, len, &c, err, cap);
    if (rc || c.errors)
        return SLY_E_BADARG;
    for (int i = 0; i < c.n; i++)
        if (c.e[i].topology.core0 || c.e[i].topology.core1) {
            rc = sly_topology_validate(p, c.e[i].topology);
            if (rc) {
                if (err && cap)
                    snprintf(err, cap, "entry %s: topology unsupported by this board", c.e[i].name);
                return rc;
            }
        }
    return sly_config_save(p, t, len);
}
int sly_config_set_default(const sly_platform_t *p, const char *name) {
    sly_config_t c;
    sly_config_load(p, &c);
    int index = sly_config_find(&c, name);
    if (index < 0)
        return SLY_E_BADARG;
    char selected[16];
    snprintf(selected, sizeof selected, "%s", c.e[index].name);
    char *source = cfg_source;
    int n = sly_config_read_text(p, source, sizeof cfg_source, 0);
    if (n < 0) {
        size_t at = 0;
        source[0] = 0;
        for (int i = 0; i < c.n; i++) {
            int k = snprintf(source + at, sizeof cfg_source - at, "entry %s\ntitle %s\nslot %s\nargs %s\n", c.e[i].name,
                             c.e[i].title, sly_slot_name(p, c.e[i].slot), c.e[i].args);
            if (k < 0 || (size_t)k >= sizeof cfg_source - at)
                return SLY_E_NOSPACE;
            at += (size_t)k;
        }
        n = (int)at;
    }
    int rc = sly_grub_translate(source, (size_t)n, cfg_translated, sizeof cfg_translated, 0, 0);
    if (rc < 0)
        return rc;
    if (rc)
        memcpy(source, cfg_translated, strlen(cfg_translated) + 1);
    size_t at = 0;
    size_t total = strlen(source);
    for (size_t pos = 0; pos < total;) {
        const char *s = source + pos;
        const char *end = memchr(s, '\n', total - pos);
        if (!end)
            end = source + total;
        const char *w = s;
        while (w < end && (*w == ' ' || *w == '\t'))
            w++;
        bool def = end - w >= 7 && !memcmp(w, "default", 7) && (w + 7 == end || w[7] == ' ' || w[7] == '\t');
        size_t len = (size_t)(end - s);
        size_t next = (size_t)(end - source) + (end < source + total ? 1 : 0);
        if (!def) {
            if (at + len + 1 >= sizeof cfg_source)
                return SLY_E_NOSPACE;
            memmove(source + at, s, len);
            at += len;
            source[at++] = '\n';
        }
        pos = next;
    }
    source[at] = 0;
    char row[32];
    int k = snprintf(row, sizeof row, "default %s\n", selected);
    if (k < 0 || at + (size_t)k >= sizeof cfg_source)
        return SLY_E_NOSPACE;
    memmove(source + k, source, at + 1);
    memcpy(source, row, (size_t)k);
    return sly_config_validate_save(p, source, at + (size_t)k, 0, 0);
}

#endif /* CONFIG_CFG_FILE */
