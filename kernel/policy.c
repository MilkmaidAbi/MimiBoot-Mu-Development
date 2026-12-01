/*
 * MimiBoot - boot policy
 *
 * What gets booted is a config *entry*: the one-shot request if there is
 * one, else the config's default. An entry names a slot, or "ab":
 *
 *   ab      1. an update: NEW (just installed) before TRIAL (tries left), higher version first
 *           2. the active GOOD A/B slot (last confirmed), then the other GOOD one
 *           3. golden
 *   <slot>  1. that slot
 *           2. fallback: the GOOD A/B slots, then golden
 *
 * (So a pending A/B update is tried when an "ab" entry boots, not while the
 * default is some aux image.)
 *
 * Every candidate must pass: built for this target, startable by this port
 * (arch, load type), the entry's arch if it names one, security_version >=
 * the floor (A/B only), the signature (checked once per image, then cached
 * in the log), and a full SHA-256 of the payload (every boot). Failing ones
 * are marked BAD with the reason and the next candidate is tried.
 *
 * Trial attempts are spent *before* launching: a crash, a hang (watchdog), a
 * power cut or an architecture-switch reboot all cost an attempt.
 *
 * Crash-loop guard: consecutive watchdog resets of a GOOD image count as
 * strikes; at SLY_STRIKES_MAX it is passed over (as long as something else
 * is bootable) until a reset that isn't a watchdog timeout, or a confirm.
 */
#include "sly/kernel.h"
#include <stdio.h>
#include <string.h>

// The protected floors (port flash the app can't write), read once per decision.
// The effective floor is the higher of these and the log's copy.
static uint32_t hw_floor[SLY_FLOOR_COUNT];

static void load_floors(const sly_platform_t *p) { sly_floor_get(p, hw_floor); }

static uint32_t security_floor(const sly_bcl_rec_t *r) {
    return r->min_security > hw_floor[SLY_FLOOR_SECURITY] ? r->min_security : hw_floor[SLY_FLOOR_SECURITY];
}

// A golden image that is older than one already accepted must not take over.
// The log remembers which image set its golden_version (the same image may
// come back after a log wipe); the protected copy only knows the version, so
// it refuses anything strictly older.
static bool golden_too_old(const sly_bcl_rec_t *r, uint64_t id, uint32_t version) {
    if (r->golden_id && id != r->golden_id && version <= r->golden_version)
        return true;
    return version < hw_floor[SLY_FLOOR_GOLDEN];
}

static bool startable(const sly_platform_t *p, const sly_image_hdr_t *h) {
    if (strncmp(h->target, p->target, sizeof(h->target)) != 0)
        return false;
#if !CONFIG_RAM_IMAGES
    if (h->load_type == SLY_LOAD_RAM)
        return false; // this build can't stage RAM images
#endif
    if (p->boot->can_start)
        return p->boot->can_start(h);
    return h->load_type == SLY_LOAD_CHAIN && (h->arch == SLY_ARCH_ANY || h->arch == p->arch);
}

static void mark_bad(sly_bcl_rec_t *r, int slot, int reason) {
    r->slot[slot].state = SLY_ST_BAD;
    r->slot[slot].bad_reason = (uint8_t)reason;
    r->slot[slot].tries_left = 0;
}

// Bring the log in line with the slots' headers
static void reconcile(const sly_platform_t *p, sly_bcl_rec_t *r, sly_slot_info_t info[SLY_MAX_SLOTS]) {
    for (int i = 0; i < SLY_MAX_SLOTS; i++) {
        if (i >= p->layout->n_slots) {
            memset(&info[i], 0, sizeof(info[i]));
            continue;
        }
        sly_image_read_header(p, i, &info[i]);
        sly_slot_rec_t *s = &r->slot[i];
        if (sly_slot_role(p, i) == SLY_ROLE_STAGE1) {
            // the bootloader's own copies: stage 0 keeps their books, the log never does
            if (s->state != SLY_ST_EMPTY || s->image_id)
                memset(s, 0, sizeof(*s));
            continue;
        }
        if (!info[i].header_ok) {
            if (s->state != SLY_ST_EMPTY || s->image_id)
                memset(s, 0, sizeof(*s));
            continue;
        }
        uint64_t id = sly_image_id(&info[i].hdr);
        if (id == s->image_id && s->state != SLY_ST_EMPTY)
            continue; // known image
        memset(s, 0, sizeof(*s));
        s->image_id = id;
        if (!startable(p, &info[i].hdr)) {
            mark_bad(r, i, SLY_BAD_TARGET);
            continue;
        }
        if (sly_slot_role(p, i) == SLY_ROLE_GOLDEN && golden_too_old(r, id, info[i].hdr.version)) {
            mark_bad(r, i, SLY_BAD_GOLDEN_OLD); // monotonic golden: only a strictly newer one may replace it
            continue;
        }
        s->state = SLY_ST_NEW;
        s->tries_left = CONFIG_TRIES;
    }
    // Zephyr apps confirm themselves in MCUboot's trailer, not through the
    // MimiBoot client: honour that like a client confirm (it can only be
    // written by the same app that could call sly_client_confirm())
    for (int i = 0; i < p->layout->n_slots && i < SLY_MAX_SLOTS; i++) {
        sly_slot_rec_t *s = &r->slot[i];
        if (info[i].fmt != SLY_FMT_MCUBOOT || sly_slot_role(p, i) != SLY_ROLE_AB ||
            (s->state != SLY_ST_NEW && s->state != SLY_ST_TRIAL) || !sly_mcuboot_confirmed(p, i))
            continue;
        s->state = SLY_ST_GOOD;
        s->tries_left = 0;
        r->active = (uint8_t)i;
        if (info[i].hdr.security_version > r->min_security)
            r->min_security = info[i].hdr.security_version;
    }
}

static bool verify(const sly_platform_t *p, sly_bcl_rec_t *r, sly_slot_info_t info[SLY_MAX_SLOTS], int slot);

// Can `slot` be booted? Marks it bad in r if it never can.
static bool admit(const sly_platform_t *p, sly_bcl_rec_t *r, sly_slot_info_t info[SLY_MAX_SLOTS], int slot, uint8_t want_arch) {
    if (slot < 0 || slot >= p->layout->n_slots || sly_slot_role(p, slot) == SLY_ROLE_STAGE1)
        return false; // a stage-1 copy is never booted as an image
    sly_slot_rec_t *s = &r->slot[slot];
    if (s->state == SLY_ST_EMPTY || s->state == SLY_ST_BAD)
        return false;
    if (info[slot].hdr.flags & SLY_IMG_F_STAGE1) {
        mark_bad(r, slot, SLY_BAD_TARGET); // a bootloader stage 1 put in an app slot
        return false;
    }
    if (s->state == SLY_ST_TRIAL && s->tries_left == 0) {
        mark_bad(r, slot, SLY_BAD_TRIALS);
        return false;
    }
    if (want_arch != SLY_ARCH_ANY && info[slot].hdr.arch != want_arch)
        return false; // config mismatch, not the image's fault
#if CONFIG_ANTI_ROLLBACK
    if (sly_slot_role(p, slot) == SLY_ROLE_AB && info[slot].hdr.security_version < security_floor(r)) {
        mark_bad(r, slot, SLY_BAD_ROLLBACK);
        return false;
    }
#endif
    // Golden never goes back below the protected floor. reconcile() checks it only for
    // images the log hasn't seen, and the log is the app's to write: a record calling an
    // older golden image NEW would get past it. The protected copy can't be written that way.
    if (sly_slot_role(p, slot) == SLY_ROLE_GOLDEN && info[slot].hdr.version < hw_floor[SLY_FLOOR_GOLDEN]) {
        mark_bad(r, slot, SLY_BAD_GOLDEN_OLD);
        return false;
    }
    sly_checking_slot = (uint8_t)slot; // a fault from here on is this image's flash
    bool ok = verify(p, r, info, slot);
    sly_checking_slot = SLY_SLOT_NONE;
    return ok;
}

// Signature, then the payload hash (per CONFIG_BOOT_VERIFY)
static bool verify(const sly_platform_t *p, sly_bcl_rec_t *r, sly_slot_info_t info[SLY_MAX_SLOTS], int slot) {
    sly_slot_rec_t *s = &r->slot[slot];
    // The "signature checked" flag lives in the log, which a running image can
    // write. When signatures are *required* it is therefore never trusted:
    // every boot verifies. (Optional mode uses it only to save time.)
    if (p->trust->require_signature || !(s->flags & SLY_SF_SIG_OK)) {
        if (sly_image_check_sig(p, &info[slot]) != SLY_OK) {
            mark_bad(r, slot, SLY_BAD_SIGNATURE);
            return false;
        }
        if (info[slot].hdr.flags & SLY_IMG_F_SIGNED)
            s->flags |= SLY_SF_SIG_OK; // the hash still runs every boot
    } else {
        info[slot].proof_sig = SLY_PROOF_UNSIGNED; // optional signatures, checked on an earlier boot: not now
    }
#if CONFIG_BOOT_VERIFY == CONFIG_BOOT_VERIFY_NEVER
    (void)0;    // header checks only: installs were hashed as they arrived
#else
#if CONFIG_BOOT_VERIFY == CONFIG_BOOT_VERIFY_ONCE
    if (!(s->flags & SLY_SF_HASH_OK)) {  // the first boot of this image hashes it, later ones trust that
#endif
        if (sly_image_verify(p, slot, &info[slot]) != SLY_OK) {
            mark_bad(r, slot, SLY_BAD_HASH);
            return false;
        }
#if CONFIG_BOOT_VERIFY == CONFIG_BOOT_VERIFY_ONCE
        s->flags |= SLY_SF_HASH_OK;
    }
#endif
#endif
    return true;
}

// The record to write when booting `slot`
static void book(const sly_platform_t *p, sly_bcl_rec_t *r, const sly_slot_info_t info[SLY_MAX_SLOTS], int slot, int kind,
                 int entry, sly_choice_t *c) {
    sly_slot_rec_t *s = &r->slot[slot];
    c->slot = slot;
    c->kind = kind;
    c->entry = entry;
    c->trial = false;
    switch (sly_slot_role(p, slot)) {
    case SLY_ROLE_GOLDEN:
        if (s->state == SLY_ST_NEW) { // golden needs no confirmation, only a good hash
            s->state = SLY_ST_GOOD;
            r->golden_id = s->image_id;
            r->golden_version = info[slot].hdr.version;
        }
        break;
    case SLY_ROLE_AUX:
        if (s->state == SLY_ST_NEW)
            s->state = SLY_ST_GOOD;
        break;
    case SLY_ROLE_STAGE1:
        break; // unreachable: admit() never lets one through
    default:
#if !CONFIG_AB_TRIAL
        // Updates are trusted once their checks pass: no trial, no confirm.
        // Same bookkeeping as a confirm (preferred slot, security floor).
        if (s->state == SLY_ST_NEW || s->state == SLY_ST_TRIAL) {
            s->state = SLY_ST_GOOD;
            s->tries_left = 0;
            r->active = (uint8_t)slot;
            if (info[slot].hdr.security_version > r->min_security)
                r->min_security = info[slot].hdr.security_version;
        }
        if (c->kind == SLY_KIND_TRIAL)
            c->kind = SLY_KIND_NORMAL;
        break;
#endif
        if (s->state == SLY_ST_NEW || s->state == SLY_ST_TRIAL) {
            s->state = SLY_ST_TRIAL;
            s->tries_left--; // spent now, before it runs
            if (s->boots < 0xFFFF)
                s->boots++;
            c->trial = true;
            if (kind == SLY_KIND_NORMAL)
                c->kind = SLY_KIND_TRIAL;
        }
    }
    if (r->last_slot != slot)
        r->strikes = 0; // strikes belong to the image that collected them
    r->last_slot = (uint8_t)slot;
    r->last_kind = (uint8_t)c->kind;
    r->last_entry = (uint8_t)(entry < 0 ? 0xFF : entry);
}

static bool differs(const sly_bcl_rec_t *a, const sly_bcl_rec_t *b) {
    return memcmp(a, b, offsetof(sly_bcl_rec_t, seq)) ||
           memcmp(&a->slot, &b->slot, offsetof(sly_bcl_rec_t, crc) - offsetof(sly_bcl_rec_t, slot));
}

typedef struct {
    int slot[2 * SLY_MAX_SLOTS + 2];
    int kind[2 * SLY_MAX_SLOTS + 2];
    int n;
} cands_t;

static void push(cands_t *c, int slot, int kind) {
    for (int i = 0; i < c->n; i++)
        if (c->slot[i] == slot)
            return;
    if (c->n < (int)(sizeof(c->slot) / sizeof(c->slot[0]))) {
        c->slot[c->n] = slot;
        c->kind[c->n++] = kind;
    }
}

static void push_goods(cands_t *c, const sly_bcl_rec_t *r, int kind) {
    int first = r->active == SLY_SLOT_B ? SLY_SLOT_B : SLY_SLOT_A;
    if (r->slot[first].state == SLY_ST_GOOD)
        push(c, first, kind);
    if (r->slot[1 - first].state == SLY_ST_GOOD)
        push(c, 1 - first, kind);
}

static void push_updates(cands_t *c, const sly_bcl_rec_t *r, const sly_slot_info_t *info, unsigned flags) {
    if (flags & SLY_F_NO_TRIAL)
        return;
    int upd[2], nu = 0;
    for (int slot = SLY_SLOT_A; slot <= SLY_SLOT_B; slot++) {
        int st = r->slot[slot].state;
        if (st == SLY_ST_TRIAL || st == SLY_ST_NEW)
            upd[nu++] = slot;
    }
    if (nu == 2) { // NEW before TRIAL (the latest install wins), then the newer version
        int ra = r->slot[upd[0]].state == SLY_ST_NEW ? 0 : 1, rb = r->slot[upd[1]].state == SLY_ST_NEW ? 0 : 1;
        if (rb < ra || (rb == ra && info[upd[1]].hdr.version > info[upd[0]].hdr.version)) {
            int t = upd[0];
            upd[0] = upd[1];
            upd[1] = t;
        }
    }
    for (int k = 0; k < nu; k++)
        push(c, upd[k], SLY_KIND_TRIAL);
}

static void candidates(const sly_bcl_rec_t *r, const sly_slot_info_t *info, const sly_entry_t *e, int first_kind,
                       unsigned flags, cands_t *c) {
    c->n = 0;
    if (!e || e->slot == SLY_SLOT_AB) {
        push_updates(c, r, info, flags);
        push_goods(c, r, first_kind);
    } else {
        int st = r->slot[e->slot].state;
        if (!((flags & SLY_F_NO_TRIAL) && (st == SLY_ST_NEW || st == SLY_ST_TRIAL) && e->slot <= SLY_SLOT_B))
            push(c, e->slot, first_kind);
        push_goods(c, r, SLY_KIND_FALLBACK);
    }
    push(c, SLY_SLOT_GOLDEN, SLY_KIND_GOLDEN);
}

static void set_args(sly_choice_t *ch, const char *args) {
    snprintf(ch->args, sizeof(ch->args), "%s", args ? args : "");
}

// Walk the candidates; on success fill plan (base = r before booking)
static bool pick(const sly_platform_t *p, const sly_bcl_t *log, sly_bcl_rec_t *r, sly_slot_info_t info[SLY_MAX_SLOTS],
                 const cands_t *c, const sly_entry_t *e, int entry, const char *args, int suspect, sly_plan_t *plan) {
    for (int pass = 0; pass < 2; pass++) {
        bool skipped = false;
        for (int k = 0; k < c->n; k++) {
            int slot = c->slot[k];
            if (pass == 0 && slot == suspect) {
                skipped = true;
                continue;
            }
            uint8_t want = e && e->slot == slot ? e->arch : SLY_ARCH_ANY;
            if (!admit(p, r, info, slot, want)) {
                skipped = skipped || r->slot[slot].state != SLY_ST_EMPTY;
                continue;
            }
            sly_topology_t profile = plan->choice.topology;
            bool own_profile = e && (e->slot == slot || (e->slot == SLY_SLOT_AB && slot <= SLY_SLOT_B));
            if (!profile.core0 && !profile.core1 && own_profile)
                profile = e->topology;
            sly_topology_t resolved;
            if (sly_topology_resolve(p, profile, info[slot].hdr.arch, &resolved) != SLY_OK)
                continue;
            plan->choice.topology = resolved;
            plan->base = *r;
            int kind = c->kind[k];
            if (skipped && (kind == SLY_KIND_NORMAL || kind == SLY_KIND_ENTRY))
                kind = SLY_KIND_FALLBACK;
            // the entry's args belong to the entry's own slot (or the A/B pair it names)
            bool own = e && (e->slot == slot || (e->slot == SLY_SLOT_AB && slot <= SLY_SLOT_B));
            book(p, r, info, slot, kind, own ? entry : -1, &plan->choice);
            set_args(&plan->choice, own ? args : "");
            plan->boot = *r;
            plan->base_dirty = differs(&plan->base, &log->cur);
            plan->boot_dirty = differs(&plan->boot, &log->cur);
            return true;
        }
        if (suspect == SLY_SLOT_NONE)
            break; // no second pass needed
    }
    return false;
}

int sly_decide(const sly_platform_t *p, const sly_bcl_t *log, const sly_config_t *cfg, sly_slot_info_t info[SLY_MAX_SLOTS],
              unsigned flags, sly_plan_t *plan) {
    memset(plan, 0, sizeof(*plan));
    plan->choice.slot = SLY_SLOT_NONE;
    plan->choice.entry = -1;
    sly_bcl_rec_t r = log->cur;
    load_floors(p);
    reconcile(p, &r, info);

    // crash-loop guard (an architecture handover reboot is not a crash: the
    // reset hardware may report it as one, so it is flagged in the log)
    int suspect = SLY_SLOT_NONE;
    if (r.flags & SLY_LF_HANDOVER) {
        r.flags &= (uint8_t)~SLY_LF_HANDOVER;
    }
#if CONFIG_CRASH_GUARD
    else if (!(flags & SLY_F_AGAIN)) {
        // a crash: a watchdog reset, or the OS saying it panicked / faulted (in the mailbox)
        uint32_t cause = p->sys->reset_cause ? p->sys->reset_cause() : 0;
        bool crash = (cause & SLY_RESET_WATCHDOG) || sly_mailbox_crashed();
        if (crash && r.last_slot < p->layout->n_slots && r.slot[r.last_slot].state == SLY_ST_GOOD) {
            if (r.strikes < 0xFF)
                r.strikes++;
            if (r.strikes >= SLY_STRIKES_MAX)
                suspect = r.last_slot;
        } else if (!crash && r.strikes) {
            r.strikes = 0;
        }
    }
#endif

    // which entry
    int entry = cfg->def, once_slot = -1;
    int first_kind = SLY_KIND_NORMAL;
    const char *args = NULL;
    char once_args[SLY_ARGS_MAX];
    int action = -1;
    int control = 0;
    // A request from the RAM mailbox goes into this copy of the log record (never into
    // flash) and is consumed below exactly like one an app wrote to the log. One that
    // is already in the log (written to flash, so it survives a power cut) comes first.
#if CONFIG_OS_HOOKS
    if (sly_mailbox_next.version) {
        if (r.request == SLY_REQ_NONE)
            control = sly_control_put(p, &r, cfg, &sly_mailbox_next);
        sly_mailbox_next.version = 0;
    }
#endif
    if (control == 0)
        control = sly_control_consume(p, &r, cfg, &plan->choice.topology, &action);
    if (control < 0) {
        r.request = SLY_REQ_NONE;
        r.request_arg = 0;
        memset(r.args, 0, sizeof r.args);
        plan->base = plan->boot = r;
        plan->base_dirty = plan->boot_dirty = true;
        plan->choice.want_menu = plan->choice.config_mode = true;
        plan->choice.control_error = control;
        return control;
    }
    if (control > 0) {
        switch (action) {
        case SLY_CONTROL_MENU:
            r.request = SLY_REQ_MENU;
            break;
        case SLY_CONTROL_CONFIG:
            r.request = SLY_REQ_MENU;
            plan->choice.config_mode = true;
            break;
        case SLY_CONTROL_ROM:
            r.request = SLY_REQ_BOOTSEL;
            break;
        case SLY_CONTROL_FLASH:
            r.request = SLY_REQ_FLASH;
            break;
        case SLY_CONTROL_ENTRY:
            r.request = SLY_REQ_ENTRY_ONCE;
            break;
        case SLY_CONTROL_SLOT:
            r.request = SLY_REQ_BOOT_ONCE;
            break;
        default:
            r.request = SLY_REQ_NONE;
            break;
        }
    }
    switch (r.request) {
    case SLY_REQ_MENU:
        plan->choice.want_menu = true;
        break;
    case SLY_REQ_BOOTSEL:
        plan->choice.want_rom = true;
        break;
    case SLY_REQ_FLASH:
        plan->choice.want_menu = plan->choice.flash_mode = true;
        break;
    case SLY_REQ_BOOT_ONCE:
        if (r.request_arg < p->layout->n_slots)
            once_slot = r.request_arg;
        break;
    case SLY_REQ_ENTRY_ONCE:
        if (r.request_arg < cfg->n) {
            entry = r.request_arg;
            first_kind = SLY_KIND_ENTRY;
            if (r.args[0]) {
                snprintf(once_args, sizeof(once_args), "%.*s", SLY_ARGS_MAX - 1, r.args);
                args = once_args;
            }
        }
        break;
    }
    if ((once_slot >= 0 || (control > 0 && action == SLY_CONTROL_RESTART)) && r.args[0]) {
        snprintf(once_args, sizeof once_args, "%.*s", SLY_ARGS_MAX - 1, r.args);
        args = once_args;
    }
    r.request = SLY_REQ_NONE;
    r.request_arg = 0;
    memset(r.args, 0, sizeof(r.args));
    if (flags & SLY_F_MENU)
        plan->choice.want_menu = true;

    const sly_entry_t *e = entry >= 0 && entry < cfg->n ? &cfg->e[entry] : NULL;
    if (!args && e)
        args = e->args;
    cands_t c;
    if (once_slot >= 0) {
        sly_entry_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.slot = (uint8_t)once_slot;
        tmp.topology = plan->choice.topology;
        candidates(&r, info, &tmp, SLY_KIND_ONCE, flags, &c);
        if (pick(p, log, &r, info, &c, &tmp, -1, args ? args : "", suspect, plan))
            return SLY_OK;
    } else {
        candidates(&r, info, e, first_kind, flags, &c);
        if (pick(p, log, &r, info, &c, e, entry, args, suspect, plan))
            return SLY_OK;
    }
    // nothing bootable
    plan->base = plan->boot = r;
    plan->base_dirty = plan->boot_dirty = differs(&r, &log->cur);
    plan->choice.want_menu = true;
    return SLY_E_CORRUPT;
}

int sly_plan_entry(const sly_platform_t *p, const sly_bcl_t *log, const sly_config_t *cfg, sly_slot_info_t info[SLY_MAX_SLOTS],
                  int entry, const char *args, sly_plan_t *plan) {
    memset(plan, 0, sizeof(*plan));
    plan->choice.slot = SLY_SLOT_NONE;
    plan->choice.entry = -1;
    if (entry < 0 || entry >= cfg->n)
        return SLY_E_BADARG;
    sly_bcl_rec_t r = log->cur;
    load_floors(p);
    reconcile(p, &r, info);
    r.request = SLY_REQ_NONE;
    const sly_entry_t *e = &cfg->e[entry];
    cands_t c;
    candidates(&r, info, e, SLY_KIND_MENU, 0, &c);
    // picked by hand: only the entry's own choices (no silent fallback to something else)
    c.n = e->slot == SLY_SLOT_AB ? c.n - 1 : 1;
    if (c.n < 1)
        c.n = 1;
    if (pick(p, log, &r, info, &c, e, entry, args ? args : e->args, SLY_SLOT_NONE, plan)) {
        plan->choice.kind = SLY_KIND_MENU;
        plan->boot.last_kind = SLY_KIND_MENU;
        plan->boot_dirty = differs(&plan->boot, &log->cur);
        return SLY_OK;
    }
    plan->base = r;
    plan->base_dirty = differs(&r, &log->cur);
    return SLY_E_REFUSED;
}

int sly_plan_slot(const sly_platform_t *p, const sly_bcl_t *log, sly_slot_info_t info[SLY_MAX_SLOTS], int slot, bool force,
                 const char *args, sly_plan_t *plan) {
    memset(plan, 0, sizeof(*plan));
    plan->choice.slot = SLY_SLOT_NONE;
    plan->choice.entry = -1;
    if (slot < 0 || slot >= p->layout->n_slots)
        return SLY_E_BADARG;
    sly_bcl_rec_t r = log->cur;
    load_floors(p);
    reconcile(p, &r, info);
    r.request = SLY_REQ_NONE;
    bool ok = admit(p, &r, info, slot, SLY_ARCH_ANY);
    plan->base = r;
    plan->base_dirty = differs(&r, &log->cur);
    if (!ok) {
        // forced: a header, a startable image, a good signature and hash; its
        // state stays as it is. Never past the rollback floors, though: forcing
        // an old signed image is exactly the attack the floors exist for.
        if (!force || !info[slot].header_ok || !startable(p, &info[slot].hdr))
            return SLY_E_REFUSED;
        const sly_image_hdr_t *fh = &info[slot].hdr;
        if (sly_slot_role(p, slot) == SLY_ROLE_STAGE1 || (fh->flags & SLY_IMG_F_STAGE1))
            return SLY_E_REFUSED; // not even forced: stage 1 is started by stage 0 only
        if (CONFIG_ANTI_ROLLBACK && sly_slot_role(p, slot) == SLY_ROLE_AB && fh->security_version < security_floor(&log->cur))
            return SLY_E_REFUSED;
        if (sly_slot_role(p, slot) == SLY_ROLE_GOLDEN && golden_too_old(&log->cur, sly_image_id(fh), fh->version))
            return SLY_E_REFUSED;
        if (sly_image_check_sig(p, &info[slot]) != SLY_OK || sly_image_verify(p, slot, &info[slot]) != SLY_OK)
            return SLY_E_REFUSED;
        r = log->cur;
        r.last_slot = (uint8_t)slot;
        r.last_kind = SLY_KIND_MENU;
        r.last_entry = 0xFF;
        plan->choice.slot = slot;
        plan->choice.kind = SLY_KIND_MENU;
    } else {
        book(p, &r, info, slot, SLY_KIND_MENU, -1, &plan->choice);
    }
    if (sly_topology_resolve(p, (sly_topology_t){0}, info[slot].hdr.arch, &plan->choice.topology))
        return SLY_E_UNSUPP;
    set_args(&plan->choice, args);
    plan->boot = r;
    plan->boot_dirty = differs(&r, &log->cur);
    return SLY_OK;
}

// ---------------------------------------------------------------------------
// Handoff and launch
// ---------------------------------------------------------------------------

// What the bootloader was built with, for the OS (sly_handoff_t.features)
uint64_t sly_handoff_features(const sly_platform_t *p) {
    return (CONFIG_SIGNATURES ? SLY_HF_SIGNATURES : 0) | (CONFIG_ECDSA ? SLY_HF_ECDSA : 0) | (CONFIG_LMS ? SLY_HF_LMS : 0) |
           (p->trust->require_signature ? SLY_HF_REQUIRE_SIGNATURE : 0) | (CONFIG_ANTI_ROLLBACK ? SLY_HF_ANTI_ROLLBACK : 0) |
           (CONFIG_AB_TRIAL ? SLY_HF_AB_TRIAL : 0) | (CONFIG_TRIAL_WATCHDOG ? SLY_HF_TRIAL_WATCHDOG : 0) |
           (CONFIG_CRASH_GUARD ? SLY_HF_CRASH_GUARD : 0) | (CONFIG_CONSOLE ? SLY_HF_CONSOLE : 0) |
           (CONFIG_SHELL ? SLY_HF_SHELL : 0) | (CONFIG_RECV ? SLY_HF_RECV : 0) | (CONFIG_SMP ? SLY_HF_SMP : 0) |
           (CONFIG_CFG_FILE ? SLY_HF_CFG_FILE : 0) | (CONFIG_CFG_SIGNED ? SLY_HF_CFG_SIGNED : 0) |
           (CONFIG_CONSOLE_AUTH ? SLY_HF_CONSOLE_AUTH : 0) | (CONFIG_ENCRYPTED_IMAGES ? SLY_HF_ENCRYPTED_IMAGES : 0) |
           (CONFIG_BOOT_RECORD ? SLY_HF_BOOT_RECORD : 0) | (CONFIG_TWO_STAGE ? SLY_HF_TWO_STAGE : 0) |
           (CONFIG_PROTECTED_FLOOR ? SLY_HF_PROTECTED_FLOOR : 0) | (CONFIG_BOOT_LOCK ? SLY_HF_BOOT_LOCK : 0) |
           (CONFIG_DEBUG_LOCK ? SLY_HF_DEBUG_LOCK : 0) | (CONFIG_REVOKE ? SLY_HF_REVOKE : 0) |
           (CONFIG_RAM_IMAGES ? SLY_HF_RAM_IMAGES : 0) | (CONFIG_IMG_MCUBOOT ? SLY_HF_IMG_MCUBOOT : 0) |
           (CONFIG_IMG_RAW ? SLY_HF_IMG_RAW : 0) | (CONFIG_SCRUB_RAM ? SLY_HF_SCRUB_RAM : 0) |
           (CONFIG_FAULT_HARDENING ? SLY_HF_FAULT_HARDENING : 0) | (CONFIG_CONTROL ? SLY_HF_CONTROL : 0) |
           (CONFIG_OS_HOOKS && p->sys->retains_ram ? SLY_HF_MAILBOX : 0) | (CONFIG_CONSOLE_USB ? SLY_HF_CONSOLE_USB : 0);
}

static uint32_t boot_caps(const sly_platform_t *p) {
    return (sly_control_caps(p) & ~SLY_CAP_MAILBOX) | (CONFIG_OS_HOOKS && p->sys->retains_ram ? SLY_CAP_MAILBOX : 0);
}

// How much of the handoff this build writes: v2 needs OS_HOOKS and an image buffer that big
static uint32_t handoff_size(const sly_image_hdr_t *hdr) {
    return CONFIG_OS_HOOKS ? sly_handoff_size(hdr) : SLY_HANDOFF_V1_SIZE;
}

// The handoff for the image about to start: v1 (160 bytes), or v2 (320) when the
// build has OS_HOOKS and the image's buffer is that big. h must have room for v2.
void sly_handoff_build(const sly_platform_t *p, const sly_bcl_rec_t *log, const sly_config_t *cfg, const sly_image_hdr_t *hdr,
                      const sly_choice_t *c, sly_handoff_t *h) {
    memset(h, 0, sizeof(*h));
    bool v2 = handoff_size(hdr) == SLY_HANDOFF_V2_SIZE;
    h->magic = SLY_HANDOFF_MAGIC;
    h->version = v2 ? 2 : 1;
    h->size = (uint16_t)handoff_size(hdr);
    h->image_id = sly_image_id(hdr);
    h->boot_count = log->boot_count;
    h->slot = (uint8_t)c->slot;
    h->kind = (uint8_t)c->kind;
    h->entry = (uint8_t)(c->entry < 0 ? 0xFF : c->entry);
    h->arch = hdr->arch;
    h->reset_cause = p->sys->reset_cause ? p->sys->reset_cause() : 0;
    h->loader_version = MIMIBOOT_VERSION_NUM;
    h->reserved =
        SLY_HOFF_HAS_CAPS | c->topology.core0 | ((uint32_t)c->topology.core1 << 2) | ((boot_caps(p) & 0xffffu) << 8);
    snprintf(h->slot_name, sizeof(h->slot_name), "%s", c->slot == 0xFF ? "ram" : sly_slot_name(p, c->slot));
    if (cfg && c->entry >= 0 && c->entry < cfg->n)
        snprintf(h->entry_name, sizeof(h->entry_name), "%s", cfg->e[c->entry].name);
    snprintf(h->args, sizeof(h->args), "%s", c->args);
    h->crc = sly_crc32(0, h, offsetof(sly_handoff_t, crc));
#if CONFIG_OS_HOOKS
    if (!v2)
        return;
    h->features = sly_handoff_features(p);
    h->caps = boot_caps(p);
    h->boot_ms = p->sys->time_ms ? p->sys->time_ms() : 0;
    h->min_security = security_floor(log);
    h->active = log->active;
    h->strikes = log->strikes;
    if (c->slot < p->layout->n_slots)
        h->tries_left = log->slot[c->slot].tries_left;
    if (c->trial) {
        h->hflags |= SLY_HO_TRIAL;
        if (CONFIG_TRIAL_WATCHDOG && p->wdt->arm)
            h->trial_ms = hdr->trial_timeout_ms ? hdr->trial_timeout_ms : CONFIG_TRIAL_MS;
    }
    h->prev = sly_last_end;
    if (p->sys->random && p->sys->random(h->seed, sizeof(h->seed)) == SLY_OK)
        h->hflags |= SLY_HO_SEED;
    h->crc2 = sly_crc32(0, h, offsetof(sly_handoff_t, crc2));
#else
    (void)v2;
#endif
}

static void write_handoff(const sly_platform_t *p, const sly_bcl_rec_t *log, const sly_config_t *cfg,
                          const sly_image_hdr_t *hdr, const sly_choice_t *c) {
    if (!CONFIG_HANDOFF || !hdr->handoff_addr || !p->boot->ram_ptr)
        return;
    uint32_t size = handoff_size(hdr); // never more than the image's buffer holds
    sly_handoff_t *dst = p->boot->ram_ptr(hdr->handoff_addr, size);
    if (!dst)
        return; // not somewhere we may write: the app falls back to flash
    sly_handoff_t h;
    sly_handoff_build(p, log, cfg, hdr, c, &h);
    memcpy(dst, &h, size);
}

// Measured boot: tell the image what was checked and what ran (mimiboot/sly_record.h).
// Called once every check has passed, before the watchdog is armed (hashing the
// loader takes a moment on a slow part).
static void write_record(const sly_platform_t *p, const sly_bcl_rec_t *log, const sly_slot_info_t *in, bool trial) {
#if CONFIG_BOOT_RECORD
    const sly_image_hdr_t *hdr = &in->hdr;
    if (!hdr->record_addr || !p->boot->ram_ptr)
        return;
    sly_boot_record_t *dst = p->boot->ram_ptr(hdr->record_addr, sizeof(sly_boot_record_t));
    if (!dst)
        return; // not somewhere we may write
    sly_boot_record_t r;
    memset(&r, 0, sizeof(r));
    r.magic = SLY_RECORD_MAGIC;
    r.version = SLY_RECORD_VERSION;
    r.size = sizeof(r);
    bool signed_ok = in->proof_sig == SLY_PROOF_SIG;
    r.flags = (signed_ok ? SLY_REC_SIGNED : 0) | (in->proof_hash == SLY_PROOF_HASH ? SLY_REC_HASHED : 0) |
              (trial ? SLY_REC_TRIAL : 0) | (hdr->load_type == SLY_LOAD_RAM ? SLY_REC_RAM : 0);
    r.key_id = signed_ok ? hdr->key_id : 0;
    r.image_version = hdr->version;
    r.security_version = hdr->security_version;
    r.floor = security_floor(log);
    r.loader_version = MIMIBOOT_VERSION_NUM;
    memcpy(r.image_sha256, hdr->sha256, 32);
    if (p->boot->loader_hash && p->boot->loader_hash(r.loader_sha256) == SLY_OK)
        r.flags |= SLY_REC_LOADER;
    sly_sha256_t s;
    sly_sha256_init(&s);
    sly_sha256_update(&s, SLY_RECORD_DOMAIN, sizeof(SLY_RECORD_DOMAIN));
    sly_sha256_update(&s, r.loader_sha256, 32);
    sly_sha256_update(&s, hdr, SLY_IMG_SIGNED_BYTES);
    sly_sha256_final(&s, r.measurement);
    r.crc = sly_crc32(0, &r, offsetof(sly_boot_record_t, crc));
    memcpy(dst, &r, sizeof(r));
#else
    (void)p; (void)log; (void)in; (void)trial;
#endif
}

static int hash_ram(const sly_platform_t *p, const void *mem, uint32_t len, uint8_t out[32]) {
    if (p->boot->hash_mem && p->boot->hash_mem(mem, len, out) == SLY_OK)
        return SLY_OK;
    sly_sha256_t s;
    sly_sha256_init(&s);
    sly_sha256_update(&s, mem, len);
    sly_sha256_final(&s, out);
    return SLY_OK;
}

#if CONFIG_IMG_MCUBOOT
// feed `len` bytes of flash into a hash
static int hash_flash_part(const sly_platform_t *p, uint32_t off, uint32_t len, sly_sha256_t *s) {
    uint8_t buf[64];
    while (len) {
        uint32_t n = len < sizeof buf ? len : (uint32_t)sizeof buf;
        if (sly_flash_read(p, off, buf, n) != SLY_OK)
            return SLY_E_IO;
        sly_sha256_update(s, buf, n);
        off += n;
        len -= n;
    }
    return SLY_OK;
}
#endif

// copy a RAM image's payload from its slot and check the copy (that is what runs)
static int stage_ram(const sly_platform_t *p, int slot, const sly_slot_info_t *in) {
    const sly_image_hdr_t *hdr = &in->hdr;
    if (!CONFIG_RAM_IMAGES || !p->boot->ram_ptr || !p->boot->launch_ram)
        return SLY_E_UNSUPP;
    uint8_t *dst = p->boot->ram_ptr(hdr->load_addr, hdr->payload_size);
    if (!dst)
        return SLY_E_REFUSED;
    uint32_t base = p->layout->slot[slot].offset;
    if (sly_flash_read(p, base + hdr->payload_offset, dst, hdr->payload_size) != SLY_OK)
        return SLY_E_IO;
    uint8_t got[32];
    uint32_t start = in->hash_off, end = in->hash_off + in->hash_len;
    uint32_t pay = hdr->payload_offset, pend = hdr->payload_offset + hdr->payload_size;
    if (start == pay && end == pend) {
        hash_ram(p, dst, hdr->payload_size, got);           // the digest is the payload's (MimiBoot images)
    } else {
#if !CONFIG_IMG_MCUBOOT
        return SLY_E_CORRUPT;                               // only MCUboot digests cover more than the payload
#else
        // the digest covers more than the payload (MCUboot: header + image + protected TLVs):
        // the bytes around the image from flash, the image itself from the copy in RAM
        if (start > pay || end < pend)
            return SLY_E_CORRUPT;
        sly_sha256_t s;
        sly_sha256_init(&s);
        if (hash_flash_part(p, base + start, pay - start, &s) != SLY_OK)
            return SLY_E_IO;
        sly_sha256_update(&s, dst, hdr->payload_size);
        if (hash_flash_part(p, base + pend, end - pend, &s) != SLY_OK)
            return SLY_E_IO;
        sly_sha256_final(&s, got);
#endif
    }
    if (sly_ct_diff(got, hdr->sha256, 32) != 0)
        return SLY_E_CORRUPT;
    return sly_ct_diff(hdr->sha256, got, 32) == 0 ? SLY_OK : SLY_E_CORRUPT;
}

// An XIP image for the other architecture: don't do its bookkeeping here.
// Leave a one-shot request for it (entry + args, or the slot) and switch;
// the bootloader half on the other cores consumes the request and does the
// trial accounting itself, so every attempt is counted exactly once.
static int switch_for(const sly_platform_t *p, sly_bcl_t *log, const sly_plan_t *plan, const sly_config_t *cfg, uint8_t arch) {
    sly_bcl_rec_t r = plan->base;
    const sly_choice_t *c = &plan->choice;
    if (c->entry >= 0) {
        r.request = SLY_REQ_ENTRY_ONCE;
        r.request_arg = (uint8_t)c->entry;
        snprintf(r.args, sizeof(r.args), "%s", c->args);
    } else {
        r.request = SLY_REQ_BOOT_ONCE;
        r.request_arg = (uint8_t)c->slot;
    }
    if (p->boot->capabilities)
        sly_control_requeue(&r, cfg, c);
    r.flags |= SLY_LF_HANDOVER;
    if (sly_bcl_commit(log, &r) != SLY_OK)
        return SLY_E_IO;
    p->boot->switch_arch(arch);
    return SLY_E_UNSUPP; // still here: the switch didn't happen
}

// The last look before the jump (CONFIG_FAULT_HARDENING), from a different
// place in the code than admit(): the checks must have left their proof
// tokens, and the image must still be at or above the rollback floor. A glitch
// that skipped a branch in admit() now has to skip this one too. Each
// condition is tested twice, the second time the other way round.
static bool launch_checks(const sly_platform_t *p, const sly_bcl_rec_t *r, const sly_slot_info_t *in, int slot) {
#if CONFIG_FAULT_HARDENING
    volatile uint32_t sig = in->proof_sig, hash = in->proof_hash;
    volatile bool ok = true;
    if (sig != SLY_PROOF_SIG && sig != SLY_PROOF_UNSIGNED)
        ok = false;
    if (p->trust->require_signature && sig != SLY_PROOF_SIG)
        ok = false;
    if (CONFIG_BOOT_VERIFY == CONFIG_BOOT_VERIFY_EVERY && hash != SLY_PROOF_HASH)
        ok = false;
    if (CONFIG_ANTI_ROLLBACK && sly_slot_role(p, slot) == SLY_ROLE_AB && in->hdr.security_version < security_floor(r))
        ok = false;
    volatile uint32_t sig_x = in->proof_sig ^ SLY_PROOF_SIG, hash_x = in->proof_hash ^ SLY_PROOF_HASH;
    if (p->trust->require_signature && sig_x != 0)
        ok = false;
    if (CONFIG_BOOT_VERIFY == CONFIG_BOOT_VERIFY_EVERY && hash_x != 0)
        ok = false;
    return ok;
#else
    (void)p; (void)r; (void)in; (void)slot;
    return true;
#endif
}

int sly_boot(const sly_platform_t *p, sly_bcl_t *log, const sly_config_t *cfg, sly_slot_info_t info[SLY_MAX_SLOTS],
            const sly_plan_t *plan) {
    int slot = plan->choice.slot;
    if (slot == SLY_SLOT_NONE)
        return SLY_E_BADARG;
    const sly_image_hdr_t *xh = &info[slot].hdr;
    if ((xh->load_type == SLY_LOAD_CHAIN || plan->choice.topology.core0 != plan->choice.topology.core1) &&
        xh->arch != SLY_ARCH_ANY && xh->arch != p->arch) {
        if (!p->boot->switch_arch)
            return SLY_E_UNSUPP;
        int rc = switch_for(p, log, plan, cfg, xh->arch);
        sly_bcl_rec_t r = log->cur; // clear the request: it can't be honoured
        r.request = SLY_REQ_NONE;
        mark_bad(&r, slot, SLY_BAD_LAUNCH);
        sly_bcl_commit(log, &r);
        return rc;
    }
    if (p->boot->prepare_topology && plan->choice.topology.core0 == p->arch) {
        int prepared = p->boot->prepare_topology(plan->choice.topology);
        if (prepared)
            return prepared;
    }
    // The log copy of the floors never drops below the protected copy (apps
    // read the floor from the log)
    load_floors(p);
    bool lift = plan->boot.min_security < hw_floor[SLY_FLOOR_SECURITY] ||
                plan->boot.golden_version < hw_floor[SLY_FLOOR_GOLDEN];
    if (plan->boot_dirty || lift) {
        sly_bcl_rec_t r = plan->boot;
        if (r.min_security < hw_floor[SLY_FLOOR_SECURITY])
            r.min_security = hw_floor[SLY_FLOOR_SECURITY];
        if (r.golden_version < hw_floor[SLY_FLOOR_GOLDEN])
            r.golden_version = hw_floor[SLY_FLOOR_GOLDEN];
        if (plan->boot_dirty)
            r.boot_count++;
        int rc = sly_bcl_commit(log, &r);
        // a trial that can't be recorded mustn't run: it could loop forever
        if (rc != SLY_OK && plan->choice.trial)
            return SLY_E_IO;
    }
    const sly_image_hdr_t *hdr = &info[slot].hdr;
    // Raise the protected floors to a *confirmed* image that is about to run:
    // never higher than a real, signed, accepted image, so an app that writes
    // a silly floor into the log can't brick everything it doesn't like. A
    // failed raise doesn't stop the boot (the log copy still holds).
    const sly_slot_rec_t *bs = &plan->boot.slot[slot];
    if (bs->state == SLY_ST_GOOD) {
        int role = sly_slot_role(p, slot);
        if (CONFIG_ANTI_ROLLBACK && role == SLY_ROLE_AB && hdr->security_version > hw_floor[SLY_FLOOR_SECURITY])
            sly_floor_raise(p, SLY_FLOOR_SECURITY, hdr->security_version);
        if (role == SLY_ROLE_GOLDEN && hdr->version > hw_floor[SLY_FLOOR_GOLDEN])
            sly_floor_raise(p, SLY_FLOOR_GOLDEN, hdr->version);
    }
    // a signed config in force: an older signed one may not come back
    if (CONFIG_CFG_SIGNED && cfg && cfg->from_flash && cfg->version > hw_floor[SLY_FLOOR_CONFIG])
        sly_floor_raise(p, SLY_FLOOR_CONFIG, cfg->version);
    // two-stage: this stage 1 got as far as starting an image, so it works
    if (p->boot->stage1_slot)
        sly_stage1_confirm(p);
    uint32_t wd = hdr->trial_timeout_ms ? hdr->trial_timeout_ms : CONFIG_TRIAL_MS;
    int rc;
    bool checked = launch_checks(p, &plan->boot, &info[slot], slot);
    if (checked)
        write_record(p, &plan->boot, &info[slot], plan->choice.trial);
    if (!checked) {
        rc = SLY_E_REFUSED;                      // a check that "passed" without its proof: glitch or bug
    } else if (hdr->load_type == SLY_LOAD_RAM) {
        rc = stage_ram(p, slot, &info[slot]);
        if (rc == SLY_OK) {
            if (CONFIG_TRIAL_WATCHDOG && plan->choice.trial && p->wdt->arm)
                p->wdt->arm(wd);
            write_handoff(p, &log->cur, cfg, hdr, &plan->choice);
            rc = p->boot->launch_ram(hdr);
        }
    } else {
        if (CONFIG_TRIAL_WATCHDOG && plan->choice.trial && p->wdt->arm)
            p->wdt->arm(wd);
        write_handoff(p, &log->cur, cfg, hdr, &plan->choice);
        const sly_slot_def_t *reg = &p->layout->slot[slot];
        rc = p->boot->launch(hdr, reg->offset, reg->size);
    }
    // still here: it didn't start
    if (p->wdt->disarm)
        p->wdt->disarm();
    sly_bcl_rec_t r = log->cur;
    mark_bad(&r, slot, rc == SLY_E_CORRUPT ? SLY_BAD_HASH : SLY_BAD_LAUNCH);
    sly_bcl_commit(log, &r);
    return rc;
}

int sly_boot_ram(const sly_platform_t *p, const sly_bcl_t *log, const sly_config_t *cfg, const sly_image_hdr_t *hdr,
                const char *args) {
    if (!CONFIG_RAM_IMAGES || !p->boot->ram_ptr || !p->boot->launch_ram || hdr->load_type != SLY_LOAD_RAM)
        return SLY_E_UNSUPP;
    if (!startable(p, hdr) || (hdr->flags & SLY_IMG_F_STAGE1))
        return SLY_E_UNSUPP;
    // With signatures required, a RAM image is held to the same floor, or an
    // old signed image with a known hole could be run this way. (With them
    // optional anyone may upload an unsigned image, so a floor would only get
    // in the way of lab tools.)
    load_floors(p);
    if (CONFIG_ANTI_ROLLBACK && p->trust->require_signature && hdr->security_version < security_floor(&log->cur))
        return SLY_E_REFUSED;
    sly_slot_info_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.hdr = *hdr;
    tmp.header_ok = true;
    if (CONFIG_LMS && (hdr->flags & SLY_IMG_F_LMS)) { // a RAM image's LMS signature: the one its upload brought
#if CONFIG_LMS
        tmp.sig_ram = sly_upload_sig.buf;
        tmp.sig_ram_len = sly_upload_sig.len;
#endif
    }
    if (sly_image_check_sig(p, &tmp) != SLY_OK)
        return SLY_E_SIGNATURE;
    const uint8_t *mem = p->boot->ram_ptr(hdr->load_addr, hdr->payload_size);
    if (!mem)
        return SLY_E_REFUSED;
    uint8_t got[32];
    hash_ram(p, mem, hdr->payload_size, got);
    if (sly_ct_diff(got, hdr->sha256, 32) != 0)
        return SLY_E_CORRUPT;
    if (sly_ct_diff(hdr->sha256, got, 32) == 0)
        tmp.proof_hash = SLY_PROOF_HASH;
    if (!launch_checks(p, &log->cur, &tmp, -1))
        return SLY_E_REFUSED;
    sly_choice_t c;
    memset(&c, 0, sizeof(c));
    c.slot = 0xFF;
    c.kind = SLY_KIND_MENU;
    c.entry = -1;
    int topo = sly_topology_resolve(p, (sly_topology_t){0}, hdr->arch, &c.topology);
    if (topo)
        return topo;
    /* A console RAM upload cannot survive a loader reboot. */
    if (p->boot->prepare_topology && c.topology.core0 == p->arch) {
        topo = p->boot->prepare_topology(c.topology);
        if (topo)
            return topo;
    }
    set_args(&c, args);
    if (p->boot->stage1_slot)
        sly_stage1_confirm(p);
    write_record(p, &log->cur, &tmp, false);
    write_handoff(p, &log->cur, cfg, hdr, &c);
    return p->boot->launch_ram(hdr);
}

__attribute__((weak)) void sly_boot_progress(unsigned stage) {(void)stage;}
void sly_main(const sly_platform_t *p) {
    sly_boot_progress(1);
    // the key is read once per power-up: if nobody opens the console, the
    // normal boot goes ahead even while the key is still held
    unsigned flags = p->sys->button && p->sys->button() ? SLY_F_MENU : 0;
    // The CPU faulted while checking a slot last time (an ECC error or bus
    // fault on damaged flash): that image is bad, so the next pass falls back
    int faulted = p->sys->fault_slot ? p->sys->fault_slot() : -1;
    bool mailbox_read = false;      // the mailbox: read once per power-up, before the first decision
    for (;;) {
        static sly_bcl_t log;
        static sly_config_t cfg;
        static sly_slot_info_t info[SLY_MAX_SLOTS];
        static sly_plan_t plan;
        sly_boot_progress(2);
        sly_bcl_load(&log, p);
        if (faulted >= 0 && faulted < p->layout->n_slots) {
            sly_bcl_rec_t r = log.cur;
            // the check never finished, so the log may not know this image yet:
            // name it, or the next reconcile would treat it as a new one
            if (sly_image_read_header(p, faulted, &info[faulted]) == SLY_OK)
                r.slot[faulted].image_id = sly_image_id(&info[faulted].hdr);
            mark_bad(&r, faulted, SLY_BAD_FAULT);
            sly_bcl_commit(&log, &r);
            faulted = -1;
        }
        if (!mailbox_read) { // once per power-up: why the last run ended, and what it asked for
            sly_mailbox_take(p, &log.cur);
            mailbox_read = true;
        }
#ifdef SLY_BOOT_DIAGNOSTICS
        if(log.cur.request==SLY_REQ_NONE)flags|=SLY_F_MENU;
        else if(log.cur.request==SLY_REQ_BOOT_ONCE||log.cur.request==SLY_REQ_ENTRY_ONCE||log.cur.request==SLY_REQ_CONTROL)flags&=~SLY_F_MENU;
#endif
        sly_boot_progress(3);
        sly_config_load(p, &cfg);
        sly_boot_progress(4);
        sly_decide(p, &log, &cfg, info, flags, &plan);
        flags &= ~SLY_F_MENU;
        flags |= SLY_F_AGAIN;        // a later decision this power-up (after the menu) counts no crash again
        if (plan.choice.want_rom && p->sys->reboot_rom) {
            if (plan.base_dirty)
                sly_bcl_commit(&log, &plan.base);
            p->sys->reboot_rom();
        }
        if (plan.choice.want_menu || plan.choice.slot == SLY_SLOT_NONE) {
            if (plan.base_dirty)
                sly_bcl_commit(&log, &plan.base);
            sly_boot_progress(5);
            sly_menu(p, &log, &cfg, info, &plan); // returns when it wants a fresh decision
                                                 // (text console by default; the watch UI overrides it)
            continue;
        }
        sly_boot_progress(6);
        int rc = sly_boot(p, &log, &cfg, info, &plan); // returns only on failure
        // the log can't record a trial attempt: boot only what needs no write
        if (rc == SLY_E_UNSUPP || rc == SLY_E_BADARG || rc == SLY_E_TIMEOUT)
            flags |= SLY_F_MENU;
        if (rc == SLY_E_IO && plan.choice.trial)
            flags |= SLY_F_NO_TRIAL;
    }
}
