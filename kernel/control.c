#include "sly/kernel.h"
#include <stdio.h>
#include <string.h>
/* BCL v2 keeps its 256-byte size. Its CRC covers this reserved-space extension. */
#define CONTROL_MAGIC 0x314e424du
typedef struct {
    uint32_t magic;
    uint8_t version, action, core0, core1;
    char entry[16];
} stored_t;
_Static_assert(sizeof(stored_t) == 24, "BCL extension ABI");
uint32_t sly_control_caps(const sly_platform_t *p) {
    if (!p)
        return 0;
    if (p->boot->capabilities)
        return p->boot->capabilities();
    return SLY_CAP_CONTROL | SLY_CAP_CONFIG | (p->boot->ram_ptr && p->boot->launch_ram ? SLY_CAP_RAM : 0) |
           (p->arch == SLY_ARCH_ARM ? SLY_CAP_ARM : SLY_CAP_RISCV) | (p->boot->launch ? SLY_CAP_XIP : 0) |
           (p->boot->switch_arch ? SLY_CAP_ARCH_SWITCH : 0);
}
int sly_topology_validate(const sly_platform_t *p, sly_topology_t t) {
    if (!p || t.reserved || t.core0 > 2 || t.core1 > 2)
        return SLY_E_BADARG;
    uint8_t a = t.core0 ? t.core0 : p->arch, b = t.core1 ? t.core1 : a;
    uint32_t caps = sly_control_caps(p);
    if ((a == SLY_ARCH_ARM || b == SLY_ARCH_ARM) && !(caps & SLY_CAP_ARM))
        return SLY_E_UNSUPP;
    if ((a == SLY_ARCH_RISCV || b == SLY_ARCH_RISCV) && !(caps & SLY_CAP_RISCV))
        return SLY_E_UNSUPP;
    if (a != b && !(caps & SLY_CAP_MIXED))
        return SLY_E_UNSUPP;
    return SLY_OK;
}
int sly_topology_resolve(const sly_platform_t *p, sly_topology_t t, uint8_t image, sly_topology_t *out) {
    if (!p || !out || image > 2 || t.reserved || t.core0 > 2 || t.core1 > 2)
        return SLY_E_BADARG;
    bool explicit = t.core0 || t.core1;
    uint8_t primary = image ? image : p->arch;
    if (t.core0 && t.core0 != primary)
        return SLY_E_UNSUPP;
    t.core0 = primary;
    if (!t.core1)
        t.core1 = primary;
    /* Legacy ports have no topology service; preserve their existing launch path. */
    if (t.core0 != t.core1 && (!p->boot->prepare_topology || (t.core0 != p->arch && !p->boot->switch_arch)))
        return SLY_E_UNSUPP;
    int rc = explicit || p->boot->capabilities ? sly_topology_validate(p, t) : SLY_OK;
    if (!rc)
        *out = t;
    return rc;
}
#if !CONFIG_CONTROL
/* No OS control service: requests are refused, the log's control area is ignored. */
int sly_control_submit(const sly_platform_t *p, const sly_control_request_t *q) { (void)p; (void)q; return SLY_E_UNSUPP; }
int sly_control_reboot(const sly_platform_t *p, const sly_control_request_t *q) { (void)p; (void)q; return SLY_E_UNSUPP; }
int sly_control_put(const sly_platform_t *p, sly_bcl_rec_t *r, const sly_config_t *c, const sly_control_request_t *q) {
    (void)p; (void)r; (void)c; (void)q;
    return SLY_E_UNSUPP;
}
int sly_control_consume(const sly_platform_t *p, sly_bcl_rec_t *r, const sly_config_t *cfg, sly_topology_t *t, int *action) {
    (void)p; (void)cfg; (void)t; (void)action;
    if (r->request == SLY_REQ_CONTROL) { memset(r->reserved, 0, sizeof r->reserved); r->request = SLY_REQ_NONE; }
    return 0;
}
void sly_control_requeue(sly_bcl_rec_t *r, const sly_config_t *cfg, const struct sly_choice *c) { (void)r; (void)cfg; (void)c; }
#else
static void store(sly_bcl_rec_t *r, unsigned action, sly_topology_t t, const char *entry) {
    stored_t s = {0};
    s.magic = CONTROL_MAGIC;
    s.version = 1;
    s.action = action;
    s.core0 = t.core0;
    s.core1 = t.core1;
    if (entry)
        snprintf(s.entry, sizeof s.entry, "%s", entry);
    memcpy(r->reserved, &s, sizeof s);
    r->request = SLY_REQ_CONTROL;
}
// The one check every control request gets, whichever way it came: written to the
// boot log by an app (sly_control_submit) or left in the RAM mailbox (sly_control_put
// from the boot decision). Version, size, action, reserved bytes, terminated strings,
// topology, and the entry or slot it names. SLY_OK: *arg and entry[] are what to store.
static int check(const sly_platform_t *p, const sly_config_t *c, const sly_control_request_t *q, unsigned *arg,
                 char entry[16]) {
    if (!p || !q || q->version != SLY_CONTROL_API_VERSION || q->size != sizeof *q || q->action > SLY_CONTROL_SLOT ||
        q->reserved[0] || q->reserved[1] || q->reserved[2] || !memchr(q->entry, 0, sizeof q->entry) ||
        !memchr(q->args, 0, sizeof q->args))
        return SLY_E_BADARG;
    int rc = sly_topology_validate(p, q->topology);
    if (rc)
        return rc;
    if ((q->topology.core0 || q->topology.core1) && q->action != SLY_CONTROL_ENTRY && q->action != SLY_CONTROL_SLOT &&
        q->action != SLY_CONTROL_RESTART)
        return SLY_E_BADARG;
    *arg = 0;
    memset(entry, 0, 16);
    if (q->action == SLY_CONTROL_ENTRY) {
        int i = c ? sly_config_find(c, q->entry) : -1;
        if (i < 0)
            return SLY_E_BADARG;
        *arg = (unsigned)i;
        snprintf(entry, 16, "%s", c->e[i].name);
    }
    if (q->action == SLY_CONTROL_SLOT) {
        if (q->slot >= p->layout->n_slots)
            return SLY_E_BADARG;
        *arg = q->slot;
    }
    return SLY_OK;
}

int sly_control_put(const sly_platform_t *p, sly_bcl_rec_t *r, const sly_config_t *c, const sly_control_request_t *q) {
    unsigned arg;
    char entry[16];
    int rc = check(p, c, q, &arg, entry);
    if (rc)
        return rc;
    store(r, q->action, q->topology, entry);
    r->request_arg = (uint8_t)arg;
    memset(r->args, 0, sizeof r->args);
    memcpy(r->args, q->args, strlen(q->args));
    return SLY_OK;
}

int sly_control_submit(const sly_platform_t *p, const sly_control_request_t *q) {
    if (!p || !q)
        return SLY_E_BADARG;
    sly_config_t c;
    if (q->action == SLY_CONTROL_ENTRY) // (only an entry name needs the config)
        sly_config_load(p, &c);
    sly_bcl_t b;
    if (sly_bcl_load(&b, p) != SLY_OK)
        return SLY_E_IO;
    sly_bcl_rec_t r = b.cur;
    int rc = sly_control_put(p, &r, q->action == SLY_CONTROL_ENTRY ? &c : NULL, q);
    return rc ? rc : sly_bcl_commit(&b, &r);
}
int sly_control_reboot(const sly_platform_t *p, const sly_control_request_t *q) {
    if (!p || !p->sys->reboot)
        return SLY_E_UNSUPP;
    int rc = sly_control_submit(p, q);
    if (rc)
        return rc;
    p->sys->reboot();
    return SLY_E_UNSUPP;
}
int sly_control_consume(const sly_platform_t *p, sly_bcl_rec_t *r, const sly_config_t *cfg, sly_topology_t *t, int *action) {
    if (r->request != SLY_REQ_CONTROL)
        return 0;
    stored_t s;
    memcpy(&s, r->reserved, sizeof s);
    memset(r->reserved, 0, sizeof r->reserved);
    *action = -1;
    if (s.magic != CONTROL_MAGIC || s.version != 1 || s.action > SLY_CONTROL_SLOT)
        return SLY_E_CORRUPT;
    if (!memchr(s.entry, 0, sizeof s.entry))
        return SLY_E_CORRUPT;
    if (s.action == SLY_CONTROL_ENTRY) {
        int i = sly_config_find(cfg, s.entry);
        if (i < 0)
            return SLY_E_BADARG;
        r->request_arg = (uint8_t)i;
    } else
        for (unsigned i = 0; i < sizeof s.entry; i++)
            if (s.entry[i])
                return SLY_E_CORRUPT;
    *t = (sly_topology_t){s.core0, s.core1, 0};
    int rc = sly_topology_validate(p, *t);
    if (rc)
        return rc;
    *action = s.action;
    return 1;
}
void sly_control_requeue(sly_bcl_rec_t *r, const sly_config_t *cfg, const struct sly_choice *c) {
    store(r, c->entry >= 0 ? SLY_CONTROL_ENTRY : SLY_CONTROL_SLOT, c->topology,
          c->entry >= 0 ? cfg->e[c->entry].name : NULL);
    r->request_arg = (uint8_t)(c->entry >= 0 ? c->entry : c->slot);
    memcpy(r->args, c->args, sizeof r->args);
}
#endif /* CONFIG_CONTROL */
