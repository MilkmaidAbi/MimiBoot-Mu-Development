# Boards

A board is a directory, `boards/<vendor>/<board>/`, where the vendor is who
made the board (arduino, adafruit, st, ...), not the chip. The directory's
name is the board's name everywhere else: `mu defconfig uno`.

| file | |
|---|---|
| `Kconfig.board` | its entry in the board list: a title, and `select SOC_<CHIP>` |
| `board.toml` | how it is wired: console pins, LED, button; how far it has been tested |
| `defconfig` | where `mu defconfig <board>` starts: `CONFIG_BOARD_<NAME>=y`, and any options the board wants different from the usual defaults |
| `Kconfig.defconfig` | optional: defaults of its own, as Kconfig (`config BAUD` / `default 57600 if BOARD_PRO_MINI_3V3`) |
| other files | a board with code of its own (`qemu/riscv-virt`: `board.c`, a linker script) |

What a board says is a suggestion, not a limit. Its defaults are only
defaults, any option can be changed, and a board.toml key overrides the
chip's (`flash = "16M"` for a board with a bigger flash chip than usual).

## `board.toml`

| key | meaning |
|---|---|
| `category` | the group it is listed under in the picker |
| `status` | `hardware` (ran on a real board), `emulator` (booted in QEMU / simavr), `built` (compiles and fits, never ran) |
| `uart`, `tx`, `rx` | the console: which UART, and its pins |
| `af`, `rx_af` | STM32 (not F1): the pins' alternate function |
| `sercom`, `mux`, `rxpo`, `txpo` | SAM D: the SERCOM used as the UART, the PORT function letter, CTRLA's RXPO / TXPO (as in Zephyr's board files; the D21 and D51 encodings differ) |
| `led`, `button` | pins the bootloader may use (BOARD_LED, BOARD_BUTTON) |
| `led_active_high`, `button_active_high` | `true` when on = high (default: active low) |
| `f_cpu` | AVR: the clock (`-DF_CPU`) |
| `pico_board` | RP: the Pico SDK's `PICO_BOARD` |
| `console` | a board-built board: its console, for the picker |
| `probe` | the debug probe on the board, for `mu flash` with OpenOCD: `stlink`, `jlink`, `cmsis-dap` |
| `[qemu]` | the board runs in QEMU (`mu run`): `machine`, and for parallel-flash machines `pflash`, `bank_size`, `slots` (tools/mu/run.py) |
| `flash` | a board whose flash differs from its chip's |

Pins: `"A9"` / `"PC13"` on STM32, AVR and SAM D; `"P0.06"` on nRF.

## Boards with code of their own

Most boards are data: their chip's family has a builder (bare-metal Cortex-M,
AVR, the Pico SDK) that generates everything from the SoC and board data. A
board on a new architecture or machine can instead bring its platform as
code, as `qemu/riscv-virt` does. Its SoC selects `BUILD_GENERIC` and the
drivers it uses (`DRIVER_CFI_INTEL`, `DRIVER_NS16550`, ...); the board adds:

| file | |
|---|---|
| `board.c` | the platform: layout, flash devices, console, reset (`include/sly/platform.h`) |
| `board.h` | its hardware constants; the generated config header includes it |
| `link.ld` | its memory map |
| `Kbuild` | `boot-y += board.c` (and `boards/Kbuild` descends into it) |
| `board.toml` `[toolchain]` | how to build it: `cc`, `cflags`, `ldflags`, `link`, `header`, `flash_base`, `region` |

`mu build` then compiles the kernel, the drivers its SoC selected and the
board's own files with that recipe.

## Adding a board

For a chip that's already in `soc/`, copy a board of the same chip and
change the three files. No C. `mu boards` should list it, and
`mu defconfig <name> && mu build` builds it.
