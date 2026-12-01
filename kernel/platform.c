/*
 * Slyvixen - device classes with no device behind them
 *
 * A platform points every class at something. One without a console or a
 * watchdog points at these: every operation is NULL, and the kernel checks
 * each operation before calling it.
 */
#include "sly/kernel.h"

const sly_console_t sly_console_none;
const sly_watchdog_t sly_watchdog_none;
