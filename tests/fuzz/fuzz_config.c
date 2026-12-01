/*
 * Fuzz target: the boot config parser (state/config.c), and what the boot
 * decision does with whatever it parsed.
 */
#include "tests/sim_port.h"
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n) {
    static sly_config_t cfg;
    char err[96];
    if (n > SLY_CFG_MAX) n = SLY_CFG_MAX;
    sly_config_parse(&sim_port, (const char*)d, n, &cfg, err, sizeof(err));
    if (cfg.def >= 0 && cfg.def < cfg.n && cfg.n <= SLY_MAX_ENTRIES) {
        // the decision over a parsed config, on an empty board: entries name slots and args
        static bool once;
        if (!once) { sim_reset(); once = true; }
        static sly_bcl_t log;
        static sly_slot_info_t info[SLY_MAX_SLOTS];
        static sly_plan_t plan;
        sly_bcl_load(&log, &sim_port);
        sly_decide(&sim_port, &log, &cfg, info, 0, &plan);
        for (int e = 0; e < cfg.n; e++) sly_plan_entry(&sim_port, &log, &cfg, info, e, NULL, &plan);
    }
    return 0;
}
