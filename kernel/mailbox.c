/*
 * MimiBoot - the RAM mailbox: what the running image leaves for the next boot
 * (format in mimiboot/sly_handoff.h)
 *
 * First thing on a boot, before the decision, the bootloader looks in the
 * handoff buffer of the image it started last (and, should the log not know,
 * of the other slots' images). A mailbox there that was written by that very
 * image (its image_id) and has a good CRC says why it reset (a reason, a
 * message, where it crashed) and maybe what to boot next. It is cleared before
 * anything acts on it, so it is used once, and reading or clearing it writes
 * no flash.
 *
 * Without a mailbox, the reset hardware is all there is to go on: power-on,
 * watchdog, or a soft reset nobody explained. Only ports whose RAM survives a
 * reset (port->sys->retains_ram) look at all.
 */
#include "sly/kernel.h"
#include <string.h>

#if !CONFIG_OS_HOOKS
void sly_mailbox_take(const sly_platform_t* p, const sly_bcl_rec_t* log) { (void)p; (void)log; }
bool sly_mailbox_crashed(void) { return false; }
#else

sly_end_t sly_last_end;
sly_control_request_t sly_mailbox_next;
static bool crashed;

// The mailbox in one slot's image's buffer, if that image left one
static bool take_from(const sly_platform_t* p, int slot, sly_mailbox_t* m) {
    sly_slot_info_t in;
    sly_checking_slot = (uint8_t)slot;                   // a fault reading it is this slot's flash
    int rc = sly_image_read_header(p, slot, &in);
    sly_checking_slot = SLY_SLOT_NONE;
    if (rc != SLY_OK || in.fmt != SLY_FMT_NATIVE) return false;
    const sly_image_hdr_t* h = &in.hdr;
    if (!h->handoff_addr || h->handoff_size < SLY_HANDOFF_V2_SIZE) return false;     // no room for one there
    volatile sly_mailbox_t* ram = p->boot->ram_ptr(h->handoff_addr, sizeof(*m));
    if (!ram || ram->magic != SLY_MAILBOX_MAGIC) return false;
    memcpy(m, (const void*)ram, sizeof(*m));
    if (m->image_id != sly_image_id(h)) return false;   // another image's (at the same address): not this one's to take
    ram->magic = 0;                                     // used once, whatever else it holds
    return m->version == SLY_MAILBOX_VERSION && m->size == sizeof(*m) &&
           sly_crc32(0, m, offsetof(sly_mailbox_t, crc)) == m->crc && m->end.reason <= SLY_END_LOADER;
}

// The image that ran last left it: the log says which. When the log doesn't know
// (a board whose log couldn't be written), every slot's image is asked.
static bool take(const sly_platform_t* p, const sly_bcl_rec_t* log, sly_mailbox_t* m) {
    if (!p->boot->ram_ptr || !p->sys->retains_ram) return false;
    if (log->last_slot < p->layout->n_slots) return take_from(p, log->last_slot, m);
    for (int s = 0; s < p->layout->n_slots; s++)
        if (take_from(p, s, m)) return true;
    return false;
}

void sly_mailbox_take(const sly_platform_t* p, const sly_bcl_rec_t* log) {
    memset(&sly_last_end, 0, sizeof(sly_last_end));
    memset(&sly_mailbox_next, 0, sizeof(sly_mailbox_next));
    crashed = false;
    uint32_t cause = p->sys->reset_cause ? p->sys->reset_cause() : 0;
    sly_mailbox_t m;
    if (take(p, log, &m)) {
        sly_last_end = m.end;
        sly_last_end.msg[sizeof(sly_last_end.msg) - 1] = 0;
        sly_last_end.flags = SLY_ENDF_NOTED;
        crashed = m.end.reason == SLY_END_PANIC || m.end.reason == SLY_END_FAULT;
        if (CONFIG_CONTROL && m.next.version) sly_mailbox_next = m.next;
    } else {
        sly_last_end.reason = (cause & SLY_RESET_WATCHDOG) ? SLY_END_WATCHDOG
                           : (cause & SLY_RESET_POWER)    ? SLY_END_POWER_ON
                           : (log->flags & SLY_LF_HANDOVER) ? SLY_END_LOADER
                                                          : SLY_END_UNKNOWN;
    }
    if (crashed || (cause & SLY_RESET_WATCHDOG)) sly_last_end.flags |= SLY_ENDF_CRASH;
}

bool sly_mailbox_crashed(void) { return crashed; }

#endif /* CONFIG_OS_HOOKS */
