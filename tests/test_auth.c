/*
 * MimiBoot host tests: the console lock (built with CONFIG_CONSOLE_AUTH=1).
 * What a locked console refuses and allows, bad unlock answers, the lockout.
 * A good answer needs a signature over a fresh nonce: the QEMU test does that
 * end to end with mbtool's own signing code.
 */
#include "tests/sim_port.h"
#include "tests/gen_signed.h"
#if CONFIG_SMP
#include "tests/gen_smp.h"
#include "tests/smp_rx.h"
#endif
#include <stdio.h>
#include <string.h>

#if !CONFIG_CONSOLE_AUTH
#error "build with -DCONFIG_CONSOLE_AUTH=1"
#endif

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const sly_keyring_t unlock_ring = { 1, (const uint8_t (*)[32])sim_test_public };

static sim_outcome_t console(const char* script) {
    sim.console = true;
    sim.button = true;
    sim_input(script, strlen(script));
    sim_outcome_t o = sim_power_on();
    sim.console = false;
    sim.button = false;
    return o;
}

static void put_golden(void) {
    // a minimal golden image so the menu has something (content irrelevant here)
    static uint8_t body[4096];
    for (unsigned i = 0; i < sizeof body; i++) body[i] = (uint8_t)(i * 7);
    sly_image_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = SLY_IMG_MAGIC;
    h.hdr_version = SLY_IMG_HDR_VERSION;
    h.hdr_size = SLY_IMG_HDR_SIZE;
    h.flags = SLY_IMG_F_GOLDEN;
    h.load_type = SLY_LOAD_CHAIN;
    h.payload_offset = SLY_IMG_PAYLOAD_OFF;
    h.payload_size = sizeof body;
    sly_sha256_t s;
    sly_sha256_init(&s);
    sly_sha256_update(&s, body, sizeof body);
    sly_sha256_final(&s, h.sha256);
    h.version = SLY_VERSION(1, 0, 0);
    h.arch = SLY_ARCH_ARM;
    strcpy(h.name, "rescue");
    strcpy(h.target, "sim");
    sly_image_seal(&h);
    uint32_t off = sim_port.layout->slot[SLY_SLOT_GOLDEN].offset;
    memcpy(sim_flash + off, &h, sizeof h);
    memcpy(sim_flash + off + SLY_IMG_PAYLOAD_OFF, body, sizeof body);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("console lock\n");
    sim_reset();
    sim_trust.unlock_keys = &unlock_ring;
    put_golden();

    console("c\rerase g\rreject g\rcfg reset\rboot g force\rramboot\rmd 0 16\rretry g\r");
    CHECK(strstr(sim.out, "locked: 'unlock' first") != NULL, "state-changing commands refused");
    CHECK(!strstr(sim.out, "erase slot g?") && !strstr(sim.out, "g -> BAD") && !strstr(sim.out, "MB READY"),
          "none of them ran");
    sly_bcl_t log;
    sly_bcl_load(&log, &sim_port);
    CHECK(log.cur.slot[SLY_SLOT_GOLDEN].state != SLY_ST_BAD, "golden not rejected");

    console("c\rls\rinfo g\rverify g\rversion\rhelp\r");
    CHECK(strstr(sim.out, "rescue") && strstr(sim.out, "g: sha256 OK") && strstr(sim.out, "unlock "), "looking is allowed");
    CHECK(!strstr(sim.out, "locked:"), "nothing refused while looking");

    CHECK(console("c\rboot g\r") == SIM_BOOTED && sim.booted_slot == SLY_SLOT_GOLDEN, "booting an entry as configured is allowed");

    printf("console lock: menu keys\n");
    console("e");
    CHECK(strstr(sim.out, "locked: editing args") != NULL, "menu 'e' (edit args) refused");
    CHECK(console("u") != SIM_ROM && strstr(sim.out, "locked: the ROM loader"), "menu 'u' (ROM loader) refused");

    printf("console lock: no hardware RNG, so a challenge takes a log record first (BUGS.md 7)\n");
    {
        sly_bcl_load(&log, &sim_port);
        uint32_t seq0 = log.cur.seq;
        console("c\runlock\rx\r");              // (one bad answer: the lockout counts below start at 2)
        sly_bcl_load(&log, &sim_port);
        CHECK(strstr(sim.out, "MB CHALLENGE sim ") != NULL && log.cur.seq == seq0 + 1,
              "the log's sequence number (only ever grows) went into the challenge: %u -> %u",
              (unsigned)seq0, (unsigned)log.cur.seq);
    }

    printf("console lock: bad answers, lockout\n");
    console("c\runlock\rnot-a-signature\r");
    CHECK(strstr(sim.out, "MB CHALLENGE sim ") != NULL, "challenge names the target");
    CHECK(strstr(sim.out, "MB ERR bad response (2 of 5)") != NULL, "garbage answer refused");
    static char zero[600] = "c\runlock\r";
    for (int i = 0; i < 128; i++) strcat(zero, "0");
    strcat(zero, "\runlock\r");
    for (int i = 0; i < 128; i++) strcat(zero, "a");
    strcat(zero, "\runlock\r1\runlock\r2\runlock\rerase g\r");
    console(zero);
    CHECK(strstr(sim.out, "(3 of 5)") && strstr(sim.out, "(5 of 5)"), "well-formed wrong signatures refused");
    CHECK(strstr(sim.out, "MB ERR locked out until reset") != NULL, "sixth attempt: locked out");
    CHECK(!strstr(sim.out, "erase slot g?"), "still locked");
    console("c\runlock\r");
    CHECK(strstr(sim.out, "MB ERR locked out until reset") != NULL, "lockout holds for the session (no reset in the sim)");

#if CONFIG_SMP
    printf("console lock: SMP (mcumgr)\n");
    {
        // requests from the smp package (tests/gen_smp.h): echo, list, then an upload and an erase
        static uint8_t s[20000];
        size_t n = 0;
        memcpy(s + n, smp_echo, sizeof smp_echo); n += sizeof smp_echo;
        memcpy(s + n, smp_list, sizeof smp_list); n += sizeof smp_list;
        memcpy(s + n, smp_upload_cut, sizeof smp_upload_cut); n += sizeof smp_upload_cut;
        memcpy(s + n, smp_erase_b, sizeof smp_erase_b); n += sizeof smp_erase_b;
        sim.console = true;
        sim.button = true;
        sim_input(s, n);
        sim_power_on();
        sim.console = false;
        sim.button = false;
        smp_collect();
        CHECK(smp_rx_n == 6, "every request answered (%d)", smp_rx_n);
        CHECK(SMP_HAS(0, "\x61r\x6bhi from smp") && SMP_HAS(1, "\x66images"), "reading is allowed: echo, list");
        int denied = 0;
        for (int k = 2; k < smp_rx_n; k++) denied += SMP_HAS(k, "\x62rc\x0b");     // {"rc": 11}: access denied
        CHECK(denied == 4, "the three upload chunks and the erase: access denied (%d)", denied);
        sly_slot_info_t in;
        CHECK(sly_image_read_header(&sim_port, SLY_SLOT_B, &in) != SLY_OK, "nothing written");
    }
#endif

#if CONFIG_CFG_SIGNED
    printf("signed boot config\n");
    sim_reset();
    sim_trust.unlock_keys = &unlock_ring;
    put_golden();
    size_t tl = sizeof cfg_text;
    CHECK(sly_config_save(&sim_port, "default g\n", 10) == SLY_E_REFUSED, "an unsigned config can't be written");
    uint8_t bad[64];
    memcpy(bad, cfg_v5_sig, 64);
    bad[10] ^= 1;
    CHECK(sly_config_save_signed(&sim_port, (const char*)cfg_text, tl, CFG_V5_VERSION, bad) == SLY_E_SIGNATURE, "bad signature refused");
    CHECK(sly_config_save_signed(&sim_port, (const char*)cfg_text, tl, CFG_OTHER_KEY_VERSION, cfg_other_key_sig) == SLY_E_SIGNATURE,
          "signed by an untrusted key: refused");
    CHECK(sly_config_save_signed(&sim_port, (const char*)cfg_text, tl, CFG_V5_VERSION + 1, cfg_v5_sig) == SLY_E_SIGNATURE,
          "version changed after signing: refused");
    CHECK(sly_config_save_signed(&sim_port, (const char*)cfg_text, tl, CFG_V5_VERSION, cfg_v5_sig) == SLY_OK, "signed config saved");
    sly_config_t cfg;
    extern uint32_t sly_cfg_sig_checks;
    sly_cfg_sig_checks = 0;
    sly_config_load(&sim_port, &cfg);
    CHECK(cfg.from_flash && cfg.version == CFG_V5_VERSION && !strcmp(cfg.e[cfg.def].name, "rescue"), "signed config in force (v%u)",
          (unsigned)cfg.version);
    // seconds each on a slow part (13 s on an STM32F103): one per load, not one per copy per read (BUGS.md 5)
    CHECK(sly_cfg_sig_checks == 1, "a load checks one signature (%u)", (unsigned)sly_cfg_sig_checks);
    CHECK(sim_power_on() == SIM_BOOTED && sim.booted_slot == SLY_SLOT_GOLDEN, "boots by it");
    uint32_t fl[SLY_FLOOR_COUNT];
    sly_floor_get(&sim_port, fl);
    CHECK(fl[SLY_FLOOR_CONFIG] == CFG_V5_VERSION, "boot recorded its version as the config floor (%u)", (unsigned)fl[SLY_FLOOR_CONFIG]);
    CHECK(sly_config_save_signed(&sim_port, (const char*)cfg_text, tl, CFG_V3_VERSION, cfg_v3_sig) == SLY_E_REFUSED,
          "an older signed config is refused");
    // tamper with the text in flash: the copy no longer counts, the built-in config applies
    const sly_region_t* r0 = &sim_port.layout->cfg[0];
    const sly_region_t* r1 = &sim_port.layout->cfg[1];
    for (int i = 0; i < 2; i++) sim_flash[(i ? r1 : r0)->offset + 256 + 3] ^= 0x20;
    sly_config_load(&sim_port, &cfg);
    CHECK(!cfg.from_flash, "tampered config ignored: built-in entries");
    // console: 'default' can't change it, 'cfg reset' erases it
    CHECK(sly_config_save_signed(&sim_port, (const char*)cfg_text, tl, CFG_V5_VERSION, cfg_v5_sig) == SLY_OK, "signed again");
    CHECK(sly_config_set_default(&sim_port, "a") != SLY_OK, "'default' can't rewrite a signed config");
    CHECK(sly_config_erase(&sim_port) == SLY_OK, "cfg reset (erase)");
    sly_config_load(&sim_port, &cfg);
    CHECK(!cfg.from_flash, "after reset: built-in entries");
#endif

    printf("\n%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
