/*
 * MimiBoot - console: boot menu and command line
 *
 * Reached when the port's boot key fires (RP2350: BOOT pressed in the window
 * just after power-up), when an app asks for it (SLY_REQ_MENU), or when
 * nothing is bootable. The menu lists the config's entries and boots the
 * default after the countdown unless a key is pressed:
 *
 *   up/down, 1-8, enter   boot an entry
 *   e                     edit the selected entry's args, then boot it (this boot only)
 *   c                     command line
 *   r / u                 reboot / ROM USB loader
 */
#include "sly/kernel.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if CONFIG_CONSOLE

#define LINE_MAX    128

void sly_printf(const sly_platform_t* p, const char* fmt, ...) {
    if (!p->console->write) return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(buf) - 1) n = sizeof(buf) - 1;
    if (n > 0) p->console->write(buf, (size_t)n);
}

static void put(const sly_platform_t* p, const char* s) { if (p->console->write) p->console->write(s, strlen(s)); }

static const char* state_name(int st) {
    static const char* n[] = { "empty", "NEW", "TRIAL", "GOOD", "BAD" };
    return st >= 0 && st <= SLY_ST_BAD ? n[st] : "?";
}

static const char* bad_name(int r) {
    static const char* n[] = { "", "header", "hash", "never confirmed", "rollback", "can't start here",
                               "launch failed", "rejected", "golden not newer", "signature", "CPU fault while checking" };
    return r >= 0 && r <= SLY_BAD_FAULT ? n[r] : "?";
}

__attribute__((unused)) static const char* kind_name(int k) {
    static const char* n[] = { "-", "normal", "trial", "once", "fallback", "golden", "menu", "entry" };
    return k >= 0 && k <= SLY_KIND_ENTRY ? n[k] : "?";
}

__attribute__((unused)) static const char* arch_name(int a) { return a == SLY_ARCH_ARM ? "arm" : a == SLY_ARCH_RISCV ? "riscv" : "any"; }

static void fmt_version(char* out, size_t cap, uint32_t v) {
    snprintf(out, cap, "%lu.%lu.%lu", (unsigned long)SLY_VERSION_MAJOR(v), (unsigned long)SLY_VERSION_MINOR(v),
             (unsigned long)SLY_VERSION_PATCH(v));
}

static int getc_wait(const sly_platform_t* p, uint32_t ms) { return p->console->getc ? (p->console->getc)(ms) : -1; }

/* One key for the menu or the line editor. With SMP, a line starting with an
 * SMP marker is mcumgr talking: it goes to sly_smp_frame and the caller sees
 * KEY_SMP (activity, not a key). A line that starts with 0x09 or 0x14 is what
 * is left of a frame whose first byte was eaten as the break-in key: dropped,
 * so none of its base64 reaches the menu's hotkeys. */
#define KEY_SMP (-3)
#if CONFIG_SMP
static sly_bcl_t* smp_log;
static bool console_locked(void);
static int con_getc(const sly_platform_t* p, uint32_t ms) {
    int c = getc_wait(p, ms);
    if (c == 0x06 || c == 0x04) {
        int d = getc_wait(p, 50);
        if ((c == 0x06 && d == 0x09) || (c == 0x04 && d == 0x14)) {
            sly_smp_frame(p, smp_log, console_locked(), c == 0x06);
            return KEY_SMP;
        }
        c = d;
    }
    if (c == 0x09 || c == 0x14) {
        for (int n = 0; n < 4096 && (c = getc_wait(p, 50)) >= 0 && c != '\n'; n++) {}
        return KEY_SMP;
    }
    return c;
}
#else
#define con_getc getc_wait
#endif

__attribute__((unused)) static void refresh_headers(const sly_platform_t* p, sly_slot_info_t* info) {
    for (int i = 0; i < p->layout->n_slots; i++) {
        sly_slot_info_t fresh;
        sly_image_read_header(p, i, &fresh);
        // keep check results only for the very same image
        if (!(fresh.header_ok && info[i].header_ok && !memcmp(&fresh.hdr, &info[i].hdr, sizeof(fresh.hdr)))) info[i] = fresh;
    }
}

#if CONFIG_SHELL
// ---------------------------------------------------------------------------
// Listings
// ---------------------------------------------------------------------------

static void slot_line(const sly_platform_t* p, const sly_bcl_t* log, sly_slot_info_t* info, int i) {
    const sly_slot_rec_t* s = &log->cur.slot[i];
    char ver[16] = "";
    if (info[i].header_ok) fmt_version(ver, sizeof(ver), info[i].hdr.version);
    sly_printf(p, "%-3s %-20.20s %-9s %-5s %-6s", sly_slot_name(p, i), info[i].header_ok ? info[i].hdr.name : "(empty)", ver,
              info[i].header_ok ? arch_name(info[i].hdr.arch) : "", state_name(s->state));
    if ((s->state == SLY_ST_TRIAL || s->state == SLY_ST_NEW) && sly_slot_role(p, i) == SLY_ROLE_AB)
        sly_printf(p, " %u tries left", s->tries_left);
    if (s->state == SLY_ST_BAD) sly_printf(p, " (%s)", bad_name(s->bad_reason));
    if (info[i].header_ok && (info[i].hdr.flags & SLY_IMG_F_SIGNED)) put(p, " signed");
    if (log->cur.active == i) put(p, " *active");
    if (log->cur.last_slot == i && log->cur.strikes) sly_printf(p, " %u strikes", log->cur.strikes);
}

static void cmd_ls(const sly_platform_t* p, const sly_bcl_t* log, sly_slot_info_t* info) {
    put(p, "    name                 version   arch  state\n");
    for (int i = 0; i < p->layout->n_slots; i++) {
        slot_line(p, log, info, i);
        put(p, "\n");
    }
}

static void cmd_entries(const sly_platform_t* p, const sly_config_t* cfg) {
    sly_printf(p, "config: %s (seq %lu)%s, timeout %d s\n", cfg->from_flash ? "from flash" : "built-in", (unsigned long)cfg->seq,
              cfg->errors ? ", with errors" : "", cfg->timeout_s < 0 ? CONFIG_MENU_SECS : cfg->timeout_s);
    for (int i = 0; i < cfg->n; i++) {
        const sly_entry_t* e = &cfg->e[i];
        sly_printf(p, " %c %d %-15s slot %-3s %-5s %s\n", i == cfg->def ? '*' : ' ', i + 1, e->name, sly_slot_name(p, e->slot),
                  arch_name(e->arch), e->title);
        if (e->args[0]) sly_printf(p, "        args: %s\n", e->args);
    }
}

static void cmd_info(const sly_platform_t* p, const sly_bcl_t* log, sly_slot_info_t* info, int i) {
    const sly_slot_def_t* r = &p->layout->slot[i];
    static const char* roles[] = { "-", "A/B", "golden", "aux", "stage 1" };
    sly_printf(p, "slot %s (%s): flash 0x%06lx, %lu KB\n", sly_slot_name(p, i), roles[r->role <= SLY_ROLE_STAGE1 ? r->role : 0],
              (unsigned long)r->offset,
              (unsigned long)(r->size / 1024));
    if (!info[i].header_ok) { put(p, "  no valid image header\n"); return; }
    const sly_image_hdr_t* h = &info[i].hdr;
    char ver[16];
    fmt_version(ver, sizeof(ver), h->version);
    sly_printf(p, "  name      %s\n  version   %s   security %lu\n", h->name, ver, (unsigned long)h->security_version);
    sly_printf(p, "  target    %.16s/%s   load %s", h->target, arch_name(h->arch), h->load_type == SLY_LOAD_CHAIN ? "xip" : "ram");
    if (h->load_type == SLY_LOAD_RAM) sly_printf(p, " @0x%08lx", (unsigned long)h->load_addr);
    sly_printf(p, "   %lu bytes\n", (unsigned long)h->payload_size);
    put(p, "  sha256    ");
    for (int k = 0; k < 32; k++) sly_printf(p, "%02x", h->sha256[k]);
    sly_printf(p, "\n  signed    %s", h->flags & SLY_IMG_F_SIGNED ? "yes" : "no");
    if (h->flags & SLY_IMG_F_SIGNED) sly_printf(p, " (key %08lx)", (unsigned long)h->key_id);
    if (h->handoff_addr) sly_printf(p, "   handoff @0x%08lx", (unsigned long)h->handoff_addr);
    sly_printf(p, "\n  trial watchdog %lu ms\n", (unsigned long)(h->trial_timeout_ms ? h->trial_timeout_ms : CONFIG_TRIAL_MS));
    const sly_slot_rec_t* s = &log->cur.slot[i];
    sly_printf(p, "  log       %s", state_name(s->state));
    if (s->state == SLY_ST_BAD) sly_printf(p, " (%s)", bad_name(s->bad_reason));
    sly_printf(p, ", %u trial starts, %u tries left%s\n", s->boots, s->tries_left, s->flags & SLY_SF_SIG_OK ? ", signature checked" : "");
}

static void cmd_verify(const sly_platform_t* p, sly_slot_info_t* info, int i) {
    if (!info[i].header_ok) { sly_printf(p, "%s: no image\n", sly_slot_name(p, i)); return; }
    info[i].hash_state = 0;
    info[i].sig_state = 0;
    uint32_t t0 = p->sys->time_ms ? p->sys->time_ms() : 0;
    int rc = sly_image_verify(p, i, &info[i]);
    uint32_t t1 = p->sys->time_ms ? p->sys->time_ms() : 0;
    int sr = sly_image_check_sig(p, &info[i]);
    uint32_t t2 = p->sys->time_ms ? p->sys->time_ms() : 0;
    bool signd = info[i].hdr.flags & SLY_IMG_F_SIGNED;
    sly_printf(p, "%s: sha256 %s (%lu KB in %lu ms), signature %s", sly_slot_name(p, i), rc == SLY_OK ? "OK" : "MISMATCH",
              (unsigned long)(info[i].hdr.payload_size / 1024), (unsigned long)(t1 - t0),
              signd ? (sr == SLY_OK ? "OK" : "BAD") : (sr == SLY_OK ? "none (allowed)" : "none (REQUIRED)"));
    if (signd) sly_printf(p, " in %lu ms", (unsigned long)(t2 - t1));
    put(p, "\n");
}

#if CONFIG_OS_HOOKS && CONFIG_SHELL
// How the previous run ended: the OS's note in the mailbox, or what the reset hardware says
static void cmd_last(const sly_platform_t* p) {
    static const char* const why[] = { "unknown (a reset nobody announced)", "power-on", "reboot", "reboot for an update",
                                       "power-off", "panic", "fault", "watchdog", "the bootloader reset" };
    const sly_end_t* e = &sly_last_end;
    sly_printf(p, "last run ended: %s%s\n", e->reason <= SLY_END_LOADER ? why[e->reason] : "?",
              e->flags & SLY_ENDF_NOTED ? " (the OS said so)" : " (from the reset cause)");
    if (e->msg[0]) sly_printf(p, "  \"%s\"\n", e->msg);
    if (e->reason == SLY_END_PANIC || e->reason == SLY_END_FAULT)
        sly_printf(p, "  pc 0x%08lx  lr 0x%08lx  info 0x%08lx\n", (unsigned long)e->pc, (unsigned long)e->lr, (unsigned long)e->info);
    if (e->flags & SLY_ENDF_CRASH) put(p, "  counted as a crash (crash-loop guard)\n");
}
#endif

#if CONFIG_SHELL_DIAG
static void cmd_log(const sly_platform_t* p, const sly_bcl_t* log) {
    const sly_bcl_rec_t* r = &log->cur;
    sly_printf(p, "log: %s, sector %d, generation %lu, record seq %lu, next free +0x%lx\n", log->fresh ? "empty" : "ok",
              log->sector, (unsigned long)log->generation, (unsigned long)r->seq, (unsigned long)log->next_off);
    sly_printf(p, "active %s, last boot %s (%s, entry %d), strikes %u, security floor %lu, golden v%lu, %lu logged boots\n",
              sly_slot_name(p, r->active), sly_slot_name(p, r->last_slot), kind_name(r->last_kind),
              r->last_entry == 0xFF ? 0 : r->last_entry + 1, r->strikes, (unsigned long)r->min_security,
              (unsigned long)r->golden_version, (unsigned long)r->boot_count);
    for (int i = 0; i < p->layout->n_slots; i++)
        sly_printf(p, "  %-3s id %08lx%08lx %s\n", sly_slot_name(p, i), (unsigned long)(r->slot[i].image_id >> 32),
                  (unsigned long)r->slot[i].image_id, state_name(r->slot[i].state));
}

static void cmd_layout(const sly_platform_t* p) {
    const sly_layout_t* l = p->layout;
    sly_printf(p, "flash %lu KB, sector %lu, page %lu\n", (unsigned long)(l->flash_size / 1024), (unsigned long)l->sector_size,
              (unsigned long)l->page_size);
    sly_printf(p, "  boot   0x%06lx %5lu KB\n", (unsigned long)l->boot.offset, (unsigned long)(l->boot.size / 1024));
    for (int i = 0; i < 2; i++) sly_printf(p, "  log%d   0x%06lx %5lu KB\n", i, (unsigned long)l->log[i].offset, (unsigned long)(l->log[i].size / 1024));
    for (int i = 0; i < 2; i++) sly_printf(p, "  cfg%d   0x%06lx %5lu KB\n", i, (unsigned long)l->cfg[i].offset, (unsigned long)(l->cfg[i].size / 1024));
    for (int i = 0; i < l->n_slots; i++)
        sly_printf(p, "  %-6s 0x%06lx %5lu KB\n", sly_slot_name(p, i), (unsigned long)l->slot[i].offset, (unsigned long)(l->slot[i].size / 1024));
    sly_printf(p, "  data   0x%06lx %5lu KB\n", (unsigned long)l->data.offset, (unsigned long)(l->data.size / 1024));
}

static void cmd_md(const sly_platform_t* p, uint32_t off, uint32_t len) {
    if (len > 1024) len = 1024;
    if(off>UINT32_MAX-len)return;
    const uint8_t*ram=p->boot->ram_ptr?p->boot->ram_ptr(off,len):NULL;
    for (uint32_t a = off; a < off + len; a += 16) {
        uint8_t b[16];
        if(ram){size_t n=off+len-a<16?off+len-a:16;memset(b,0,16);memcpy(b,ram+a-off,n);}
        else if (sly_flash_read(p, a, b, 16) != SLY_OK) return;
        sly_printf(p, "%06lx ", (unsigned long)a);
        for (int k = 0; k < 16; k++) sly_printf(p, "%s%02x", k == 8 ? "  " : " ", b[k]);
        put(p, "  |");
        for (int k = 0; k < 16; k++) sly_printf(p, "%c", b[k] >= 32 && b[k] < 127 ? b[k] : '.');
        put(p, "|\n");
    }
}

static void cmd_sha(const sly_platform_t* p, uint32_t off, uint32_t len) {
    sly_sha256_t s;
    uint8_t buf[256], d[32];
    sly_sha256_init(&s);
    for (uint32_t done = 0; done < len;) {
        uint32_t n = len - done < sizeof(buf) ? len - done : (uint32_t)sizeof(buf);
        if (sly_flash_read(p, off + done, buf, n) != SLY_OK) { put(p, "read error\n"); return; }
        sly_sha256_update(&s, buf, n);
        done += n;
    }
    sly_sha256_final(&s, d);
    for (int k = 0; k < 32; k++) sly_printf(p, "%02x", d[k]);
    sly_printf(p, "  flash 0x%06lx +%lu\n", (unsigned long)off, (unsigned long)len);
}

static void cmd_keys(const sly_platform_t* p) {
    sly_printf(p, "signatures: %s\n", p->trust->require_signature ? "REQUIRED (unsigned images are refused)" : "optional (checked when present)");
    bool lms = CONFIG_LMS && p->trust->lms_keys && p->trust->lms_keys->count;
    if ((!p->trust->keys || !p->trust->keys->count) && !lms) { put(p, "no trusted keys built in\n"); return; }
    for (int k = 0; lms && k < p->trust->lms_keys->count; k++) {
        const uint8_t* key = p->trust->lms_keys->keys[k];
        uint32_t id = sly_lms_key_id(key);
        sly_printf(p, "  LMS key %d  id %08lx  H%u W%u%s\n", k, (unsigned long)id,
                  key[3] >= 0x0A ? 5u * (key[3] - 9u) : 5u * (key[3] - 4u), 1u << ((key[7] - 1u) & 3u),
                  CONFIG_REVOKE && sly_key_revoked(p, id) ? "  REVOKED" : "");
    }
    for (int k = 0; p->trust->keys && k < p->trust->keys->count; k++) {
        const uint8_t* key = p->trust->keys->keys[k];
        uint32_t id = (uint32_t)key[0] | (uint32_t)key[1] << 8 | (uint32_t)key[2] << 16 | (uint32_t)key[3] << 24;
        sly_printf(p, "  key %d  ", k);
        for (int i = 0; i < 32; i++) sly_printf(p, "%02x", key[i]);
        sly_printf(p, "  id %08lx%s\n", (unsigned long)id, CONFIG_REVOKE && sly_key_revoked(p, id) ? "  REVOKED" : "");
    }
    for (int k = 0; p->trust->p256_keys && k < p->trust->p256_keys->count; k++) {
        const uint8_t* key = p->trust->p256_keys->keys[k];
        uint32_t id = (uint32_t)key[0] | (uint32_t)key[1] << 8 | (uint32_t)key[2] << 16 | (uint32_t)key[3] << 24;
        sly_printf(p, "  P-256 key %d  id %08lx%s\n", k, (unsigned long)id, CONFIG_REVOKE && sly_key_revoked(p, id) ? "  REVOKED" : "");
    }
    if (CONFIG_REVOKE && p->trust->revoke_keys && p->trust->revoke_keys->count)
        sly_printf(p, "%d revocation key(s): 'revoke <id>' takes a statement from mbtool revoke\n", p->trust->revoke_keys->count);
}

#endif /* CONFIG_SHELL_DIAG */

static int commit_state(const sly_platform_t* p, sly_bcl_t* log, int slot, int state, int reason, int tries) {
    sly_bcl_rec_t r = log->cur;
    r.slot[slot].state = (uint8_t)state;
    r.slot[slot].bad_reason = (uint8_t)reason;
    r.slot[slot].tries_left = (uint8_t)tries;
    int rc = sly_bcl_commit(log, &r);
    sly_printf(p, "%s -> %s%s\n", sly_slot_name(p, slot), state_name(state), rc ? "  (log write FAILED)" : "");
    return rc;
}
#endif /* CONFIG_SHELL */

// ---------------------------------------------------------------------------
// Line input
// ---------------------------------------------------------------------------

// Idle limit for the prompt (flash mode): read_line gives up after this long without input
static uint32_t idle_limit_ms;

// Read a line, starting from `init` (for editing args). Esc / Ctrl-C cancels: returns -1.
// -2: nothing typed for idle_limit_ms.
static int read_line(const sly_platform_t* p, char* buf, int cap, const char* init) {
    uint32_t idle = 0;
    int n = 0;
    if (init) {
        n = (int)strlen(init);
        if (n > cap - 1) n = cap - 1;
        memcpy(buf, init, (size_t)n);
        buf[n] = 0;
        put(p, buf);
    }
    for (;;) {
        int c = con_getc(p, 1000);
        if (c == KEY_SMP) { idle = 0; continue; }           // mcumgr is talking: not idle, not typing
        if (c < 0) {
            idle += 1000;
            if (idle_limit_ms && idle >= idle_limit_ms) { buf[0] = 0; return -2; }
            continue;
        }
        idle = 0;
        if (c == '\r' || c == '\n') { put(p, "\n"); buf[n] = 0; return n; }
        if ((c == 0x7F || c == 0x08) && n) { n--; put(p, "\b \b"); continue; }
        if (c == 0x15) { while (n) { n--; put(p, "\b \b"); } continue; }      // Ctrl-U
        if (c == 0x03 || c == 0x1B) { put(p, " (cancelled)\n"); buf[0] = 0; return -1; }
        if (c >= 32 && c < 127 && n < cap - 1) { buf[n++] = (char)c; char e[2] = { (char)c, 0 }; put(p, e); }
    }
}

#if CONFIG_SHELL
static int split(char* s, char** argv, int max) {
    int n = 0;
    while (*s && n < max) {
        while (*s == ' ') *s++ = 0;
        if (!*s) break;
        argv[n++] = s;
        while (*s && *s != ' ') s++;
    }
    return n;
}

// the rest of the line after the first `skip` words, for args
static const char* rest(const char* line, int skip) {
    const char* s = line;
    for (int i = 0; i < skip; i++) {
        while (*s == ' ') s++;
        while (*s && *s != ' ') s++;
    }
    while (*s == ' ') s++;
    return s;
}
#endif /* CONFIG_SHELL */

// ---------------------------------------------------------------------------
// Booting from the console
// ---------------------------------------------------------------------------

static void report_refused(const sly_platform_t* p, const sly_bcl_t* log, int slot) {
    if (slot < 0 || slot >= p->layout->n_slots) { put(p, "not bootable\n"); return; }
    const sly_slot_rec_t* s = &log->cur.slot[slot];
    sly_printf(p, "%s: not bootable (%s%s%s)\n", sly_slot_name(p, slot), state_name(s->state), s->state == SLY_ST_BAD ? ": " : "",
              s->state == SLY_ST_BAD ? bad_name(s->bad_reason) : "");
}

static void launch_plan(const sly_platform_t* p, sly_bcl_t* log, sly_config_t* cfg, sly_slot_info_t* info, const sly_plan_t* plan) {
    sly_printf(p, "booting %s%s%s%s...\n", sly_slot_name(p, plan->choice.slot), plan->choice.trial ? " (trial)" : "",
              plan->choice.args[0] ? ", args: " : "", plan->choice.args);
    if (p->console->close) p->console->close();
    int rc = sly_boot(p, log, cfg, info, plan);
    sly_printf(p, "launch failed (%d)\n", rc);
}

static void boot_entry(const sly_platform_t* p, sly_bcl_t* log, sly_config_t* cfg, sly_slot_info_t* info, int entry, const char* args) {
    sly_plan_t plan;
    if (sly_plan_entry(p, log, cfg, info, entry, args, &plan) != SLY_OK) {
        if (plan.base_dirty) sly_bcl_commit(log, &plan.base);       // keep what we learned (a bad hash...)
        sly_printf(p, "entry %s: ", cfg->e[entry].name);
        report_refused(p, log, cfg->e[entry].slot == SLY_SLOT_AB ? (int)log->cur.active : cfg->e[entry].slot);
        return;
    }
    launch_plan(p, log, cfg, info, &plan);
}

#if CONFIG_SHELL
static void boot_slot(const sly_platform_t* p, sly_bcl_t* log, sly_config_t* cfg, sly_slot_info_t* info, int slot, bool force, const char* args) {
    sly_plan_t plan;
    if (sly_plan_slot(p, log, info, slot, force, args, &plan) != SLY_OK) {
        if (plan.base_dirty) sly_bcl_commit(log, &plan.base);
        report_refused(p, log, slot);
        if (!force) put(p, "  ('boot <slot> force' boots an image with a good hash and signature regardless of its state)\n");
        return;
    }
    launch_plan(p, log, cfg, info, &plan);
}

// ---------------------------------------------------------------------------
// recv / ramboot / cfg recv
// ---------------------------------------------------------------------------

// I/O adapters: every sink context starts with the port pointer
typedef struct { const sly_platform_t* p; } io_ctx_t;
static int io_getc(void* ctx, uint32_t ms) { return getc_wait(((io_ctx_t*)ctx)->p, ms); }
static void io_puts(void* ctx, const char* s) { put(((io_ctx_t*)ctx)->p, s); }

typedef struct { const sly_platform_t* p; sly_image_hdr_t hdr; uint8_t* mem; } ram_sink_t;

static int ram_begin(void* ctx, const sly_image_hdr_t* hdr) {
    ram_sink_t* s = ctx;
    if (hdr->load_type != SLY_LOAD_RAM) return SLY_E_UNSUPP;
    if (strncmp(hdr->target, s->p->target, sizeof(hdr->target))) return SLY_E_UNSUPP;
    s->mem = s->p->boot->ram_ptr ? s->p->boot->ram_ptr(hdr->load_addr, hdr->payload_size) : NULL;
    if (!s->mem) return SLY_E_REFUSED;
    sly_slot_info_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.hdr = *hdr;
    tmp.header_ok = true;
    if (CONFIG_LMS && (hdr->flags & SLY_IMG_F_LMS)) {     // the signature that came with it ('S' frame)
#if CONFIG_LMS
        tmp.sig_ram = sly_upload_sig.buf;
        tmp.sig_ram_len = sly_upload_sig.len;
#endif
    }
    if (sly_image_check_sig(s->p, &tmp) != SLY_OK) return SLY_E_SIGNATURE;
    s->hdr = *hdr;
    return SLY_OK;
}

static int ram_data(void* ctx, uint32_t off, const void* d, size_t n) {
    ram_sink_t* s = ctx;
    memcpy(s->mem + off, d, n);
    return SLY_OK;
}

static int ram_end(void* ctx) {
    ram_sink_t* s = ctx;
    sly_sha256_t h;
    uint8_t got[32];
    sly_sha256_init(&h);
    sly_sha256_update(&h, s->mem, s->hdr.payload_size);
    sly_sha256_final(&h, got);
    return memcmp(got, s->hdr.sha256, 32) ? SLY_E_CORRUPT : SLY_OK;
}

_Static_assert(offsetof(sly_slot_sink_t, p) == 0 && offsetof(ram_sink_t, p) == 0, "sinks must start with the port");

static void cmd_recv(const sly_platform_t* p, int slot, bool force) {
    if (sly_slot_role(p, slot) == SLY_ROLE_GOLDEN && !force) {
        put(p, "golden is the recovery image: 'recv g force' (and it must be a newer version)\n");
        return;
    }
    sly_slot_sink_t sink = { .p = p, .slot = slot };
    sly_recv_t r = { .ctx = &sink, .getc = io_getc, .puts = io_puts, .max_frame = 1024, .where = sly_slot_name(p, slot),
                    .enc_key = p->trust->enc_key, .begin = sly_sink_slot_begin, .data = sly_sink_slot_data, .end = sly_sink_slot_end };
    sly_recv(&r, NULL);
}

static void cmd_ramboot(const sly_platform_t* p, sly_bcl_t* log, sly_config_t* cfg, const char* args) {
    if (!p->boot->ram_ptr || !p->boot->launch_ram) { put(p, "this port can't run RAM images\n"); return; }
    ram_sink_t sink = { .p = p };
    sly_recv_t r = { .ctx = &sink, .getc = io_getc, .puts = io_puts, .max_frame = 1024, .where = "ram",
                    .enc_key = p->trust->enc_key, .begin = ram_begin, .data = ram_data, .end = ram_end };
    sly_image_hdr_t hdr;
    if (sly_recv(&r, &hdr) != SLY_OK) return;
    sly_printf(p, "starting %s from RAM at 0x%08lx...\n", hdr.name, (unsigned long)hdr.load_addr);
    if (p->console->close) p->console->close();
    int rc = sly_boot_ram(p, log, cfg, &hdr, args);
    sly_printf(p, "launch failed (%d)\n", rc);
}

#if CONFIG_CFG_FILE
// one text buffer for both config commands (they never run at the same time)
static char cfg_text[SLY_CFG_MAX + 1];

// config text upload: "MB CFG READY <max>\n", then u16 length + text + u32 crc
static void cmd_cfg_recv(const sly_platform_t* p, sly_config_t* cfg) {
    char* text = cfg_text;
    // the target and whether a signature must follow, for mbtool
    sly_printf(p, "MB CFG READY %d %.16s %s\n", SLY_CFG_MAX, p->target, CONFIG_CFG_SIGNED ? "signed" : "plain");
    uint8_t h[2], t[4];
    for (int i = 0; i < 2; i++) { int c = getc_wait(p, 5000); if (c < 0) { put(p, "MB ERR timeout\n"); return; } h[i] = (uint8_t)c; }
    size_t len = (size_t)h[0] | (size_t)h[1] << 8;
    if (len > SLY_CFG_MAX) { put(p, "MB ERR too long\n"); return; }
    for (size_t i = 0; i < len; i++) { int c = getc_wait(p, 2000); if (c < 0) { put(p, "MB ERR timeout\n"); return; } text[i] = (char)c; }
    for (int i = 0; i < 4; i++) { int c = getc_wait(p, 2000); if (c < 0) { put(p, "MB ERR timeout\n"); return; } t[i] = (uint8_t)c; }
    uint32_t crc = (uint32_t)t[0] | (uint32_t)t[1] << 8 | (uint32_t)t[2] << 16 | (uint32_t)t[3] << 24;
    if (sly_crc32(0, text, len) != crc) { put(p, "MB ERR crc\n"); return; }
#if CONFIG_CFG_SIGNED
    // then u32 version + the 64-byte signature
    uint8_t vs[68];
    for (int i = 0; i < 68; i++) { int c = getc_wait(p, 2000); if (c < 0) { put(p, "MB ERR timeout\n"); return; } vs[i] = (uint8_t)c; }
    uint32_t version = (uint32_t)vs[0] | (uint32_t)vs[1] << 8 | (uint32_t)vs[2] << 16 | (uint32_t)vs[3] << 24;
#endif
    sly_config_t c;
    char err[64];
    if (sly_config_parse(p, text, len, &c, err, sizeof(err)) != SLY_OK) { sly_printf(p, "MB ERR %s\n", err); return; }
    if (c.errors) {sly_printf(p,"MB ERR config: %s\n",err);return;}
#if CONFIG_CFG_SIGNED
    int rc = sly_config_save_signed(p, text, len, version, vs + 4);
    if (rc != SLY_OK) {
        put(p, rc == SLY_E_SIGNATURE ? "MB ERR signature\n" : rc == SLY_E_REFUSED ? "MB ERR older than the config in force\n" : "MB ERR flash\n");
        return;
    }
#else
    if (sly_config_validate_save(p, text, len,err,sizeof err) != SLY_OK) { put(p, "MB ERR flash\n"); return; }
#endif
    sly_config_load(p, cfg);
    put(p, "MB DONE\n");
}

static void cmd_cfg(const sly_platform_t* p, sly_config_t* cfg, int argc, char** argv) {
    char* text = cfg_text;
    const char* sub = argc > 1 ? argv[1] : "show";
    if (!strcmp(sub, "show")) {
        uint32_t seq;
        int n = sly_config_read_text(p, text, sizeof(cfg_text), &seq);
        if (n < 0) { put(p, "(no config in flash: built-in entries)\n"); cmd_entries(p, cfg); return; }
        sly_printf(p, "# config seq %lu, %d bytes\n", (unsigned long)seq, n);
        p->console->write(text, (size_t)n);
        if (n && text[n - 1] != '\n') put(p, "\n");
    } else if (!strcmp(sub, "recv")) {
        cmd_cfg_recv(p, cfg);
    } else if (!strcmp(sub, "reset")) {
        // no entries: the built-in ones apply (a signed-config build can't write
        // an unsigned one, so it erases both copies)
        int rc = CONFIG_CFG_SIGNED ? sly_config_erase(p) : sly_config_save(p, "# built-in\n", 11);
        sly_config_load(p, cfg);
        sly_printf(p, "%s\n", rc == SLY_OK ? "config reset to built-in" : "flash write FAILED");
    } else {
        put(p, "cfg show | cfg recv (from mbtool) | cfg reset\n");
    }
}
#else
static void cmd_cfg(const sly_platform_t* p, sly_config_t* cfg, int argc, char** argv) {
    (void)argc; (void)argv;
    put(p, "this build has no config file: the built-in entries apply\n");
    cmd_entries(p, cfg);
}
#endif
#endif /* CONFIG_SHELL */

// ---------------------------------------------------------------------------
// Boot menu
// ---------------------------------------------------------------------------

typedef enum { MENU_AUTO, MENU_BOOT, MENU_EDIT, MENU_SHELL, MENU_REBOOT, MENU_ROM } menu_result_t;

// One line saying what this build enforces, yellow when it is weaker than
// signed-only + hash every boot + a locked bootloader (where the port can).
static void security_line(const sly_platform_t* p) {
    bool keys = p->trust->keys && p->trust->keys->count;
    bool weak = !p->trust->require_signature || CONFIG_BOOT_VERIFY != CONFIG_BOOT_VERIFY_EVERY ||
                (p->sys->lockdown && strstr(p->sys->lockdown, "NOT"));
    sly_printf(p, "  %ssecurity: %s, hash %s, %s%s%s\033[0m\n", weak ? "\033[33m" : "\033[2m",
              p->trust->require_signature ? "signed images only" : keys ? "unsigned images ALLOWED" : "no signature checks",
              CONFIG_BOOT_VERIFY == CONFIG_BOOT_VERIFY_EVERY ? "every boot" : CONFIG_BOOT_VERIFY == CONFIG_BOOT_VERIFY_ONCE ? "once per image" : "never",
              !CONFIG_ANTI_ROLLBACK ? "no anti-rollback" : p->store ? "rollback floors in the bootloader's flash" : "rollback floor in the boot log",
              p->sys->lockdown ? ", " : "", p->sys->lockdown ? p->sys->lockdown : "");
    // two-stage: which copy of stage 1 is running (mbtool reads "stage 1 from <slot>")
    int s = p->boot->stage1_slot ? p->boot->stage1_slot() : -1;
    sly_image_hdr_t h;
    if (s >= 0 && s < p->layout->n_slots && sly_flash_read(p, p->layout->slot[s].offset, &h, sizeof(h)) == SLY_OK &&
        sly_image_check_header(p, &h, p->layout->slot[s].size) == SLY_OK)
        sly_printf(p, "  \033[2mstage 1 from %s, v%lu.%lu.%lu, security %lu\033[0m\n", sly_slot_name(p, s),
                  (unsigned long)SLY_VERSION_MAJOR(h.version), (unsigned long)SLY_VERSION_MINOR(h.version),
                  (unsigned long)SLY_VERSION_PATCH(h.version), (unsigned long)h.security_version);
}

static void draw_menu(const sly_platform_t* p, const sly_bcl_t* log, const sly_config_t* cfg, sly_slot_info_t* info, int sel, int dflt, int secs) {
    sly_printf(p, "\033[H\033[2J\033[1;38;5;208m  MimiBoot-Mu %s \"%s\"\033[0m   %s, %s\n", MIMIBOOT_VERSION, MIMIBOOT_CODENAME,
              p->name, p->sys->reset_reason ? p->sys->reset_reason() : "");
    security_line(p);
    put(p, "\n");
    for (int i = 0; i < cfg->n; i++) {
        const sly_entry_t* e = &cfg->e[i];
        int slot = e->slot == SLY_SLOT_AB ? (log->cur.active < 2 ? log->cur.active : SLY_SLOT_A) : e->slot;
        bool has = slot < p->layout->n_slots && info[slot].header_ok;
        sly_printf(p, "%s %d  %-28.28s", i == sel ? "\033[7m>" : " ", i + 1, e->title);
        if (!has) put(p, "\033[2m");
        if (has) {
            char v[16];
            fmt_version(v, sizeof(v), info[slot].hdr.version);
            sly_printf(p, " %-3s %-16.16s %-8s %s", sly_slot_name(p, e->slot), info[slot].hdr.name, v, state_name(log->cur.slot[slot].state));
        } else {
            sly_printf(p, " %-3s (empty)", sly_slot_name(p, e->slot));
        }
        sly_printf(p, "%s\033[0m\n", i == dflt ? "  <- default" : "");
    }
    put(p, CONFIG_SHELL ? "\n   e  edit args    c  command line    r  reboot" : "\n   e  edit args    r  reboot");
    put(p, p->sys->reboot_rom ? "    u  ROM loader\n\n" : "\n\n");
    if (secs >= 0) sly_printf(p, "   booting %s in %d s, any key stops the countdown   ", cfg->e[dflt].name, secs);
    else put(p, "   up/down + enter, or 1-8                                    ");
}

static menu_result_t menu(const sly_platform_t* p, const sly_bcl_t* log, const sly_config_t* cfg, sly_slot_info_t* info, int dflt, int* pick) {
    int sel = dflt >= 0 && dflt < cfg->n ? dflt : 0;
    int secs = dflt >= 0 && dflt < cfg->n ? (cfg->timeout_s < 0 ? CONFIG_MENU_SECS : cfg->timeout_s) : -1;
    if (secs == 0) secs = 1;                            // the menu was asked for: show it at least briefly
    draw_menu(p, log, cfg, info, sel, dflt, secs);
    for (;;) {
        int c = con_getc(p, 1000);
        if (c == KEY_SMP) { secs = -1; continue; }         // mcumgr: stop the countdown, don't redraw over it
        if (c < 0) {
            if (secs > 0 && --secs == 0) { *pick = dflt; return MENU_AUTO; }
            if (secs > 0) draw_menu(p, log, cfg, info, sel, dflt, secs);
            continue;
        }
        secs = -1;
        if (c == 0x1B) {                                    // ESC [ A / B
            int a = getc_wait(p, 50), b = getc_wait(p, 50);
            if (a == '[' && b == 'A') sel = (sel + cfg->n - 1) % cfg->n;
            if (a == '[' && b == 'B') sel = (sel + 1) % cfg->n;
        } else if (c >= '1' && c < '1' + cfg->n) { *pick = c - '1'; return MENU_BOOT; }
        else if (c == '\r' || c == '\n') { *pick = sel; return MENU_BOOT; }
        else if (c == 'e' || c == 'E') { *pick = sel; return MENU_EDIT; }
        else if (CONFIG_SHELL && (c == 'c' || c == 'C')) return MENU_SHELL;
        else if (c == 'r' || c == 'R') return MENU_REBOOT;
        else if (c == 'u' || c == 'U') return MENU_ROM;
        draw_menu(p, log, cfg, info, sel, dflt, secs);
    }
}

#if CONFIG_SHELL
// ---------------------------------------------------------------------------
// Command line
// ---------------------------------------------------------------------------

static const char* help =
    "  ls                      slots and their state\n"
    "  entries                 config entries (* = default)\n"
    "  info <slot>             image header and log entry\n"
    "  verify [slot]           SHA-256 + signature check (all slots when none given)\n"
    "  boot <entry|slot> [args...]   boot it now (a new A/B image boots as a trial)\n"
    "  boot <slot> force       boot an image with a good hash/signature whatever its state\n"
    "  once <entry> [args...]  boot it on the next reset only (args for that boot), then reboot\n"
    "  confirm|reject <slot>   mark GOOD (+active) | BAD\n"
    "  retry <slot> [n]        give an image n more tries\n"
    "  recv <slot>             install an image sent by mbtool (install)\n"
    "  ramboot [args...]       receive a RAM image (mbtool ramboot) and start it, flash untouched\n"
    "  erase <slot>            wipe a slot (asks first)\n"
    "  cfg show|recv|reset     the boot config\n"
#if CONFIG_OS_HOOKS
    "  last                    how the previous run ended (what the OS said, or the reset cause)\n"
#endif
#if CONFIG_SHELL_DIAG
    "  keys                    signature policy and trusted keys\n"
    "  log | layout            boot log state | flash map\n"
#endif
    "  capabilities           query OS services and supported CPU modes\n"
    "  default <entry>        save the default boot entry\n"
    "  request <mode>         restart/menu/config/flash/bootsel\n"
    "  profile <entry> <cpu0> <cpu1>   one-shot topology, then reboot\n"
#if CONFIG_SHELL_DIAG
    "  md <off> [len]          dump flash        sha <off> <len>   hash a flash range\n"
#endif
#if CONFIG_REVOKE
    "  revoke <keyid>          stop trusting a signing key (mbtool revoke)\n"
#endif
    "  menu | reboot | bootsel | exit\n"
#if CONFIG_CONSOLE_AUTH
    "  unlock                  answer a signed challenge (mbtool does it); until then only\n"
    "                          looking and booting an entry as configured are allowed\n"
#endif
    ;

// ---------------------------------------------------------------------------
// Console unlock (CONFIG_CONSOLE_AUTH): a challenge signed with a key from
// the build's UNLOCK_KEYS. Until then only commands that change nothing run.
// ---------------------------------------------------------------------------
#endif /* CONFIG_SHELL */

#if CONFIG_CONSOLE_AUTH
#define UNLOCK_DOMAIN       "MimiBoot console unlock v1"    /* + NUL: never a valid image header prefix */
#define UNLOCK_MAX_FAILS    5
static bool unlocked;
static uint8_t unlock_fails;

static bool console_locked(void) { return !unlocked; }

// 32 bytes that never repeat: hardware randomness where the port has it, mixed
// with the boot count, a per-session counter and the clock. Without a hardware
// RNG those could come back after a reset (same boot count, same session, same
// millisecond), so the boot log first takes a record: its sequence number only
// ever grows, so no challenge is ever made twice (unless someone who can write
// the flash wipes the log: docs/SECURITY.md). No record, no challenge.
static int make_nonce(const sly_platform_t* p, sly_bcl_t* log, uint8_t out[32]) {
    static uint32_t session;
    uint8_t rnd[32];
    memset(rnd, 0, sizeof rnd);
    if (p->sys->random) {
        p->sys->random(rnd, sizeof rnd);
    } else {
        sly_bcl_rec_t r = log->cur;
        if (sly_bcl_commit(log, &r) != SLY_OK)
            return SLY_E_IO;
    }
    uint32_t extra[4] = { log->cur.boot_count, ++session, p->sys->time_ms ? p->sys->time_ms() : 0, log->cur.seq };
    sly_sha256_t s;
    sly_sha256_init(&s);
    sly_sha256_update(&s, rnd, sizeof rnd);
    sly_sha256_update(&s, extra, sizeof extra);
    sly_sha256_update(&s, p->target, strlen(p->target));
    sly_sha256_final(&s, out);
    memset(rnd, 0, sizeof rnd);
    return SLY_OK;
}

static int hexval(int c) {
    return c >= '0' && c <= '9' ? c - '0' : (c | 0x20) >= 'a' && (c | 0x20) <= 'f' ? (c | 0x20) - 'a' + 10 : -1;
}

static void cmd_unlock(const sly_platform_t* p, sly_bcl_t* log) {
    if (unlocked) { put(p, "MB UNLOCKED (already)\n"); return; }
    if (unlock_fails >= UNLOCK_MAX_FAILS) { put(p, "MB ERR locked out until reset\n"); return; }
    if (!p->trust->unlock_keys || !p->trust->unlock_keys->count) { put(p, "MB ERR this build has no unlock keys\n"); return; }
    struct { char domain[sizeof UNLOCK_DOMAIN]; char target[16]; uint8_t nonce[32]; } msg;
    memset(&msg, 0, sizeof msg);
    memcpy(msg.domain, UNLOCK_DOMAIN, sizeof UNLOCK_DOMAIN);
    strncpy(msg.target, p->target, sizeof msg.target);
    if (make_nonce(p, log, msg.nonce) != SLY_OK) { put(p, "MB ERR can't make a fresh challenge (log write)\n"); return; }
    sly_printf(p, "MB CHALLENGE %.16s ", p->target);
    for (int i = 0; i < 32; i++) sly_printf(p, "%02x", msg.nonce[i]);
    put(p, "\n");
    char line[160];
    int n = read_line(p, line, sizeof line, NULL);
    uint8_t sig[64];
    bool ok = n == 128;
    for (int i = 0; ok && i < 64; i++) {
        int hi = hexval(line[2 * i]), lo = hexval(line[2 * i + 1]);
        ok = hi >= 0 && lo >= 0;
        sig[i] = (uint8_t)(hi << 4 | lo);
    }
    bool good = false;
    for (int k = 0; ok && !good && k < p->trust->unlock_keys->count; k++)
        good = sly_ed25519_verify(sig, &msg, sizeof msg, p->trust->unlock_keys->keys[k]);
    memset(&msg, 0, sizeof msg);            // a nonce is used once
    if (good) {
        unlocked = true;
        put(p, "MB UNLOCKED\n");
        return;
    }
    unlock_fails++;
    // each failure costs more time; after UNLOCK_MAX_FAILS, nothing until a reset
    if (p->sys->time_ms) {
        uint32_t t0 = p->sys->time_ms();
        while (p->sys->time_ms() - t0 < 1000u * unlock_fails) {}
    }
    sly_printf(p, "MB ERR bad response (%u of %u)\n", unlock_fails, UNLOCK_MAX_FAILS);
}

// What a locked console may still do: look, and boot an entry as configured
static bool allowed_locked(const char* cmd, int argc) {
    static const char* const open_cmds[] = { "help", "?", "ls", "entries", "info", "verify", "version", "capabilities",
                                             "menu", "exit", "reboot", "keys", "log", "layout", "unlock", "last" };
    for (unsigned i = 0; i < sizeof open_cmds / sizeof open_cmds[0]; i++)
        if (!strcmp(cmd, open_cmds[i])) return true;
    return !strcmp(cmd, "boot") && argc == 2;           // no args, no force
}
#else
static bool console_locked(void) { return false; }
#endif

#if CONFIG_SHELL
#if CONFIG_REVOKE
// revoke <keyid>: stop trusting a signing key. The statement comes on the next
// line (128 hex digits), signed by a REVOKE_KEYS key; mbtool revoke makes it.
static void cmd_revoke(const sly_platform_t* p, const char* arg) {
    if (!arg) { put(p, "revoke <keyid, 8 hex digits> (mbtool revoke makes the statement)\n"); return; }
    uint32_t id = 0;
    int n = 0;
    for (; arg[n] && n < 9; n++) {
        int c = arg[n] | 0x20, v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0) break;
        id = id << 4 | (uint32_t)v;
    }
    if (n != 8 || arg[n]) { put(p, "MB ERR key id: 8 hex digits\n"); return; }
    sly_printf(p, "MB REVOKE %08lx statement?\n", (unsigned long)id);
    char line[160];
    uint8_t sig[64];
    bool ok = read_line(p, line, sizeof line, NULL) == 128;
    for (int i = 0; ok && i < 128; i++) {
        int c = line[i] | 0x20, v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        ok = v >= 0;
        sig[i / 2] = (uint8_t)(i & 1 ? (sig[i / 2] << 4) | v : v);
    }
    if (!ok) { put(p, "MB ERR statement: 128 hex digits\n"); return; }
    int rc = sly_key_revoke(p, id, sig);
    put(p, rc == SLY_OK ? "MB REVOKED\n" : rc == SLY_E_SIGNATURE ? "MB ERR not signed by a revocation key\n"
           : rc == SLY_E_REFUSED ? "MB ERR it is the last trusted key of its kind\n"
           : rc == SLY_E_BADARG ? "MB ERR no such key in this build\n"
           : rc == SLY_E_UNSUPP ? "MB ERR this build takes no revocations (REVOKE_KEYS)\n" : "MB ERR store write\n");
}
#endif /* CONFIG_REVOKE */

// returns true for "exit" (boot normally), false for "menu"
static bool shell(const sly_platform_t* p, sly_bcl_t* log, sly_config_t* cfg, sly_slot_info_t* info) {
    put(p, "\nMimiBoot-Mu command line. 'help' for commands.\n");
    char line[LINE_MAX], copy[LINE_MAX];
    char* argv[8];
    for (;;) {
        put(p, "\033[38;5;208mmimiboot\033[0m> ");
        int got = read_line(p, line, sizeof(line), NULL);
        if (got == -2) { put(p, "\nidle: leaving flash mode, booting normally\n"); return true; }
        if (got < 0) continue;
        memcpy(copy, line, sizeof(copy));
        int argc = split(line, argv, 8);
        if (!argc) continue;
        const char* cmd = argv[0];
        int slot = argc > 1 ? sly_slot_parse(p, argv[1]) : -1;
        bool needs_slot = !strcmp(cmd, "info") || !strcmp(cmd, "confirm") || !strcmp(cmd, "reject") || !strcmp(cmd, "retry") ||
                          !strcmp(cmd, "recv") || !strcmp(cmd, "erase");
        if (needs_slot && slot < 0) {
            sly_printf(p, "%s: which slot? (", cmd);
            for (int i = 0; i < p->layout->n_slots; i++) sly_printf(p, "%s%s", i ? ", " : "", sly_slot_name(p, i));
            put(p, ")\n");
            continue;
        }
#if CONFIG_CONSOLE_AUTH
        if (!strcmp(cmd, "unlock")) { cmd_unlock(p, log); continue; }
        if (console_locked() && !allowed_locked(cmd, argc)) {
            put(p, "locked: 'unlock' first (mbtool --unlock-key <key>)\n");
            continue;
        }
#endif
        // a stage-1 copy is the bootloader: it is uploaded, erased, looked at; never booted or confirmed
        if (slot >= 0 && sly_slot_role(p, slot) == SLY_ROLE_STAGE1 && strcmp(cmd, "recv") && strcmp(cmd, "erase") &&
            strcmp(cmd, "info") && strcmp(cmd, "verify")) {
            sly_printf(p, "%s holds a copy of the bootloader (stage 1): recv, erase, info and verify only\n", sly_slot_name(p, slot));
            continue;
        }
        if (slot >= 0 && p->boot->stage1_slot && p->boot->stage1_slot() == slot && (!strcmp(cmd, "recv") || !strcmp(cmd, "erase"))) {
            sly_printf(p, "%s is the stage 1 running now: update the other copy\n", sly_slot_name(p, slot));
            continue;
        }
        refresh_headers(p, info);
        if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) put(p, help);
        else if (!strcmp(cmd, "ls")) cmd_ls(p, log, info);
        else if (!strcmp(cmd, "entries")) cmd_entries(p, cfg);
        else if (!strcmp(cmd, "info")) cmd_info(p, log, info, slot);
        else if (!strcmp(cmd, "verify")) {
            if (slot >= 0) cmd_verify(p, info, slot);
            else for (int i = 0; i < p->layout->n_slots; i++) cmd_verify(p, info, i);
        } else if (!strcmp(cmd, "boot")) {
            if (argc < 2) { put(p, "boot <entry|slot> [args...]\n"); continue; }
            int e = sly_config_find(cfg, argv[1]);
            if (argc > 2 && !strcmp(argv[2], "force") && slot >= 0) boot_slot(p, log, cfg, info, slot, true, NULL);
            else if (e >= 0) boot_entry(p, log, cfg, info, e, argc > 2 ? rest(copy, 2) : NULL);
            else if (slot >= 0) boot_slot(p, log, cfg, info, slot, false, rest(copy, 2));
            else sly_printf(p, "no entry or slot '%s'\n", argv[1]);
#ifdef SLY_BOOT_DIAGNOSTICS
        } else if (!strcmp(cmd,"trace")) {
            const volatile uint32_t *v=(const volatile uint32_t*)0x401000bcu;
            char row[10];row[8]='\n';row[9]=0;
            for(unsigned j=0;j<5;j++){uint32_t x=v[j];for(unsigned k=0;k<8;k++)row[k]="0123456789abcdef"[(x>>(28-k*4))&15];put(p,row);}
#endif
        } else if (!strcmp(cmd, "once")) {
            int e = argc > 1 ? sly_config_find(cfg, argv[1]) : -1;
            sly_bcl_rec_t r = log->cur;
            if (e >= 0) {
                r.request = SLY_REQ_ENTRY_ONCE;
                r.request_arg = (uint8_t)e;
                snprintf(r.args, sizeof(r.args), "%s", argc > 2 ? rest(copy, 2) : "");
            } else if (slot >= 0) {
                r.request = SLY_REQ_BOOT_ONCE;
                r.request_arg = (uint8_t)slot;
            } else { put(p, "once <entry|slot> [args...]\n"); continue; }
            if (sly_bcl_commit(log, &r) == SLY_OK && p->sys->reboot) { put(p, "rebooting for one boot of it\n"); p->sys->reboot(); }
        } else if (!strcmp(cmd, "confirm")) {
            if (!info[slot].header_ok) { put(p, "no image\n"); continue; }
            sly_bcl_rec_t r = log->cur;
            r.slot[slot].state = SLY_ST_GOOD;
            r.slot[slot].bad_reason = SLY_BAD_NONE;
            r.slot[slot].tries_left = 0;
            r.slot[slot].image_id = sly_image_id(&info[slot].hdr);
            if (sly_slot_role(p, slot) == SLY_ROLE_AB) {
                r.active = (uint8_t)slot;
                if (info[slot].hdr.security_version > r.min_security) r.min_security = info[slot].hdr.security_version;
            }
            if (r.last_slot == slot) r.strikes = 0;
            sly_printf(p, "%s\n", sly_bcl_commit(log, &r) == SLY_OK ? "confirmed" : "log write FAILED");
        } else if (!strcmp(cmd, "reject")) commit_state(p, log, slot, SLY_ST_BAD, SLY_BAD_REJECTED, 0);
        else if (!strcmp(cmd, "retry")) {
            int n = argc > 2 ? atoi(argv[2]) : CONFIG_TRIES;
            if (n < 1 || n > 255) n = CONFIG_TRIES;
            commit_state(p, log, slot, sly_slot_role(p, slot) == SLY_ROLE_AB ? SLY_ST_TRIAL : SLY_ST_NEW, SLY_BAD_NONE, n);
        } else if (!strcmp(cmd, "recv")) cmd_recv(p, slot, argc > 2 && !strcmp(argv[2], "force"));
        else if (!strcmp(cmd, "ramboot")) cmd_ramboot(p, log, cfg, rest(copy, 1));
        else if (!strcmp(cmd, "erase")) {
            sly_printf(p, "erase slot %s? type 'yes': ", sly_slot_name(p, slot));
            char ans[8];
            if (read_line(p, ans, sizeof(ans), NULL) < 0 || strcmp(ans, "yes")) { put(p, "kept\n"); continue; }
            int rc = sly_slot_erase(p, slot, p->layout->slot[slot].size - SLY_IMG_PAYLOAD_OFF);
            sly_printf(p, "%s\n", rc == SLY_OK ? "erased" : "erase FAILED");
        } else if (!strcmp(cmd, "cfg")) cmd_cfg(p, cfg, argc, argv);
#if CONFIG_OS_HOOKS
        else if (!strcmp(cmd, "last")) cmd_last(p);
#endif
#if CONFIG_SHELL_DIAG
        else if (!strcmp(cmd, "keys")) cmd_keys(p);
        else if (!strcmp(cmd, "log")) cmd_log(p, log);
        else if (!strcmp(cmd, "layout")) cmd_layout(p);
        else if (!strcmp(cmd, "md")) cmd_md(p, argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 0) : 0, argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : 256);
        else if (!strcmp(cmd, "sha")) {
            if (argc < 3) { put(p, "sha <offset> <length>\n"); continue; }
            cmd_sha(p, (uint32_t)strtoul(argv[1], NULL, 0), (uint32_t)strtoul(argv[2], NULL, 0));
        }
#endif
        else if (!strcmp(cmd, "menu")) return false;
        else if (!strcmp(cmd, "exit")) return true;
        else if (!strcmp(cmd, "reboot")) { if (p->sys->reboot) p->sys->reboot(); }
        else if (!strcmp(cmd, "bootsel")) { if (p->sys->reboot_rom) p->sys->reboot_rom(); }

        else if(!strcmp(cmd,"capabilities")){sly_printf(p,"api %u caps 0x%08lx target %s primary %s\n",SLY_CONTROL_API_VERSION,(unsigned long)sly_control_caps(p),p->target,arch_name(p->arch));}
        else if(!strcmp(cmd,"default")){int rc=argc==2?sly_config_set_default(p,argv[1]):SLY_E_BADARG;if(!rc)sly_config_load(p,cfg);sly_printf(p,"default: %d\n",rc);}
        else if(!strcmp(cmd,"request")||!strcmp(cmd,"profile")){
            sly_control_request_t q={0};q.version=1;q.size=sizeof q;bool valid=true;
            if(!strcmp(cmd,"profile")){
                valid=argc==4;if(valid){q.action=SLY_CONTROL_ENTRY;snprintf(q.entry,sizeof q.entry,"%s",argv[1]);q.topology.core0=!strcmp(argv[2],"arm")?SLY_ARCH_ARM:!strcmp(argv[2],"riscv")?SLY_ARCH_RISCV:255;q.topology.core1=!strcmp(argv[3],"arm")?SLY_ARCH_ARM:!strcmp(argv[3],"riscv")?SLY_ARCH_RISCV:255;}
            }else{valid=argc==2;if(valid){if(!strcmp(argv[1],"restart"))q.action=SLY_CONTROL_RESTART;else if(!strcmp(argv[1],"menu"))q.action=SLY_CONTROL_MENU;else if(!strcmp(argv[1],"config"))q.action=SLY_CONTROL_CONFIG;else if(!strcmp(argv[1],"flash"))q.action=SLY_CONTROL_FLASH;else if(!strcmp(argv[1],"bootsel"))q.action=SLY_CONTROL_ROM;else valid=false;}}
            int rc=valid?sly_control_submit(p,&q):SLY_E_BADARG;sly_printf(p,"control: %d\n",rc);if(!rc&&p->sys->reboot)p->sys->reboot();
        }
#if CONFIG_REVOKE
        else if (!strcmp(cmd, "revoke")) cmd_revoke(p, argc > 1 ? argv[1] : NULL);
#endif
        else if (!strcmp(cmd, "version")) {
            sly_printf(p, "MimiBoot-Mu %s \"%s\" on %s (%s)\n", MIMIBOOT_VERSION, MIMIBOOT_CODENAME, p->name, arch_name(p->arch));
            security_line(p);
        }
        else sly_printf(p, "unknown command '%s' (help)\n", cmd);
    }
}
#endif /* CONFIG_SHELL */

void sly_console(const sly_platform_t* p, sly_bcl_t* log, sly_config_t* cfg, sly_slot_info_t info[SLY_MAX_SLOTS], const sly_plan_t* plan) {
    bool bootable = plan->choice.slot != SLY_SLOT_NONE;
#if CONFIG_SMP
    smp_log = log;
#endif
    // Wait for someone to open the console. With an image to boot, give up
    // after a while and boot it; with nothing, hand over to the ROM loader
    // so the device can still be flashed.
    uint32_t wait = plan->choice.flash_mode ? SLY_FLASH_WAIT_MS : bootable ? 15000 : 120000;
    if (!p->console->open || !p->console->open(wait)) {
        if (bootable) return;                       // the caller boots the normal choice
        if (p->sys->reboot_rom) p->sys->reboot_rom();
        return;
    }
#if CONFIG_SHELL                                   /* without a command line both fall back to the menu */
    if (plan->choice.config_mode) {
        if(plan->choice.control_error)sly_printf(p,"control request refused (%d)\n",plan->choice.control_error);
        put(p,"MimiBoot-Mu configuration mode (no countdown)\n");
        if(shell(p,log,cfg,info))return;
    }
    if (plan->choice.flash_mode) {
        // Asked for by the running OS: straight to the command line, no
        // countdown; mbtool takes it from here. Idle for 5 min: boot normally.
        sly_printf(p, "\nMB FLASH READY %s %s\n", MIMIBOOT_VERSION, p->name);
        put(p, "MimiBoot flash mode: waiting for mbtool (install / ramboot / cfg push), 'exit' boots normally\n");
        idle_limit_ms = SLY_FLASH_IDLE_MS;
        bool leave = shell(p, log, cfg, info);
        idle_limit_ms = 0;
        if (leave) return;
    }
#endif
    if (!bootable) put(p, p->sys->reboot_rom ? "\n\033[33mnothing bootable: install an image (mbtool.py install) or 'u' for the ROM loader\033[0m\n"
                                        : "\n\033[33mnothing bootable: install an image (mbtool.py install)\033[0m\n");
    int dflt = bootable ? cfg->def : -1;
    for (;;) {
        int pick = dflt;
        menu_result_t m = menu(p, log, cfg, info, dflt, &pick);
        put(p, "\n");
        switch (m) {
            case MENU_AUTO:                                 // countdown ran out: the normal boot
                sly_printf(p, "booting %s...\n", cfg->e[pick].name);
                return;
            case MENU_BOOT:
                boot_entry(p, log, cfg, info, pick, NULL);  // returns only if it didn't boot
                put(p, "(press a key)\n");
                getc_wait(p, 60000);
                break;
            case MENU_EDIT: {
                if (console_locked()) { put(p, "locked: editing args needs 'unlock' in the command line\n"); getc_wait(p, 3000); break; }
                char args[SLY_ARGS_MAX];
                sly_printf(p, "args for %s (enter boots, esc cancels):\n> ", cfg->e[pick].name);
                if (read_line(p, args, sizeof(args), cfg->e[pick].args) >= 0) {
                    boot_entry(p, log, cfg, info, pick, args);
                    put(p, "(press a key)\n");
                    getc_wait(p, 60000);
                }
                break;
            }
            case MENU_SHELL:
#if CONFIG_SHELL
                if (shell(p, log, cfg, info)) return;
#endif
                break;
            case MENU_REBOOT:
                if (p->sys->reboot) p->sys->reboot();
                return;
            case MENU_ROM:
                // the chip's ROM loader can read and write flash: as much as the console itself
                if (console_locked()) { put(p, "locked: the ROM loader needs 'unlock' in the command line\n"); getc_wait(p, 3000); break; }
                if (p->sys->reboot_rom) p->sys->reboot_rom();
                return;
        }
        dflt = -1;              // state may have changed: no countdown on a stale choice
    }
}

#else /* !CONFIG_CONSOLE */

void sly_printf(const sly_platform_t* p, const char* fmt, ...) { (void)p; (void)fmt; }

// No console: nobody to talk to. With something bootable the caller boots it.
// With nothing: hand over to the chip's own ROM loader so the board can still
// be flashed (STM32 system memory, RP BOOTSEL); without one, wait a second
// (a debugger may be writing a slot) and let sly_main decide again.
void sly_console(const sly_platform_t* p, sly_bcl_t* log, sly_config_t* cfg, sly_slot_info_t info[SLY_MAX_SLOTS], const sly_plan_t* plan) {
    (void)log; (void)cfg; (void)info;
    if (plan->choice.slot != SLY_SLOT_NONE) return;
    if (p->sys->reboot_rom) p->sys->reboot_rom();
    if (p->sys->time_ms) {
        uint32_t t0 = p->sys->time_ms();
        while (p->sys->time_ms() - t0 < 1000) {}
    }
}

#endif /* CONFIG_CONSOLE */

// The default menu is the text console. A port that wants a different UI (the
// watch's graphical menu) sets sly_menu_override at startup.
sly_menu_fn sly_menu_override;

void sly_menu(const sly_platform_t* p, sly_bcl_t* log, sly_config_t* cfg,
             sly_slot_info_t info[SLY_MAX_SLOTS], const sly_plan_t* plan) {
    if (sly_menu_override) sly_menu_override(p, log, cfg, info, plan);
    else sly_console(p, log, cfg, info, plan);
}
