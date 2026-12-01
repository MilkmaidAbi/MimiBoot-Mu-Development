#ifndef MIMIBOOT_CONTROL_H
#define MIMIBOOT_CONTROL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define SLY_CONTROL_API_VERSION 1
#define SLY_CAP_CONTROL (1u << 0)
#define SLY_CAP_CONFIG (1u << 1)
#define SLY_CAP_RAM (1u << 2)
#define SLY_CAP_ARM (1u << 3)
#define SLY_CAP_RISCV (1u << 4)
#define SLY_CAP_MIXED (1u << 5)
#define SLY_CAP_ARCH_SWITCH (1u << 6)
#define SLY_CAP_XIP (1u << 7)
#define SLY_CAP_MAILBOX (1u << 8)    /* the next boot reads the RAM mailbox (sly_mailbox_t): requests cost no flash write */
/* Set in sly_handoff_t.reserved by bootloaders that run the control service:
 * then bits 8..23 of `reserved` are the SLY_CAP_* bits (v2 handoffs also have
 * them in `caps`). */
#define SLY_HOFF_HAS_CAPS 0x80000000u
/* Zero means image/same-as-core0. Values 1/2 match SLY_ARCH_ARM/RISCV. */
typedef struct {
    uint8_t core0, core1;
    uint16_t reserved;
} sly_topology_t;
typedef enum {
    SLY_CONTROL_RESTART,
    SLY_CONTROL_MENU,
    SLY_CONTROL_CONFIG,
    SLY_CONTROL_ROM,
    SLY_CONTROL_FLASH,
    SLY_CONTROL_ENTRY,
    SLY_CONTROL_SLOT
} sly_control_action_t;
typedef struct {
    uint16_t version, size;
    uint32_t action;
    sly_topology_t topology;
    uint8_t slot;
    uint8_t reserved[3];
    char entry[16];
    char args[96];
} sly_control_request_t;
struct sly_platform;
uint32_t sly_control_caps(const struct sly_platform *);
int sly_topology_validate(const struct sly_platform *, sly_topology_t);
int sly_topology_resolve(const struct sly_platform *, sly_topology_t, uint8_t image_arch, sly_topology_t *);
int sly_control_submit(const struct sly_platform *, const sly_control_request_t *);
int sly_control_reboot(const struct sly_platform *, const sly_control_request_t *);
#endif
