# mu: configuring and building Slyvixen

`mu` (MuConfigurator) turns the tree into a bootloader for one board: it
holds the configuration, checks it, plans the flash, builds, and tells other
tools what it built. It is a command line, a menu, a Makefile front end and a
CMake module over the same engine.

```
./mu defconfig nucleo-f411re hobby     # a board, then a preset
./mu menuconfig                         # change things in the menu
./mu set DATA_SIZE=128K TRIES=5         # ...or from a script
./mu build                              # -> ~/MimiBoot/nucleo-f411re/ (OUTPUT_DIR)
./mu space                              # where the flash went
```

`make nucleo-f411re_defconfig && make menuconfig && make` does the same, and
`mu.cmd` runs it on Windows. Python 3.11+; nothing to install (kconfiglib is
vendored in `tools/kconfig/`).

## Where the configuration comes from

| what | where |
|---|---|
| options, their defaults and dependencies | `Kconfig` files next to the code they switch (`kernel/Kconfig.slots`, `crypto/Kconfig`, `proto/Kconfig`, ...), arranged into menus by the top-level `Kconfig` |
| boards | `boards/<vendor>/<board>/`: `Kconfig.board`, `board.toml`, `defconfig` ([boards/README.md](../boards/README.md)) |
| chips | `soc/<vendor>/<series>/`: `Kconfig.soc`, `<family>.toml` ([soc/README.md](../soc/README.md)) |
| small-chip and board defaults | `Kconfig.defconfig` in a board or SoC directory |
| presets | `configs/<name>.config`: minimal, hobby, product, secure |

The language is Kconfig and the engine is
[kconfiglib](https://github.com/ulfalizer/Kconfiglib), as in Zephyr. Two
kinds of symbol: **options**, which have a prompt and are what you set, and
**platform symbols** (`BOARD_x`, `SOC_x`, `ARCH_x`, `KERNEL_FULL`/`KERNEL_MICRO`,
`BUILD_x`), which the board selects. An option that depends on platform
symbols simply doesn't exist for other boards. `mu explain <OPTION>` shows
both sides.

A board's defaults are suggestions. A small chip's `Kconfig.defconfig`
turns signatures off so the bootloader fits, but `mu set SIGNATURES=y` still
works; the build then says if it doesn't fit. The SoC fixes only what the
hardware really requires, with `select` (RP2040: RAM images).

## The .config

A `.config` is Kconfig's format, with every option listed:

```
CONFIG_BOARD_NUCLEO_F411RE=y
CONFIG_LAYOUT_AB_GOLDEN=y
# CONFIG_AB_TRIAL is not set
CONFIG_TRIES=3
CONFIG_KEYS="keys/release.pub"
```

`-c FILE` or `$SLY_CONFIG` picks another file. A **fragment** is the same
format with only some lines, and may name a board. `mu defconfig BOARD A B`
applies the board's `defconfig`, then A, then B; `mu merge A` applies A to the
current `.config`. `mu savedefconfig` writes only what differs from the board's
defaults: the file to keep in version control. `mu olddefconfig` rewrites a
`.config` for the current tree, dropping options that no longer exist. It also
reads MimiBoot-Mu's `MU_` files.

Choices take their value names (`LAYOUT=ab+golden`) or their member symbols
(`LAYOUT_AB_GOLDEN=y`).

## Commands

| | |
|---|---|
| `boards [--arch A] [--status S] [--vendor V]` | the boards |
| `defconfig BOARD [FRAGMENT\|PRESET ...]` | start a `.config` |
| `menuconfig [--classic]`, `guiconfig` | the menu; `--classic` and `guiconfig` are kconfiglib's own |
| `set ID=VALUE ...`, `unset ID ...` | change options, or put them back to their defaults |
| `get [ID ...]` | the values the build sees, plus `BOARD SOC ARCH KERNEL BUILD OUTPUT BOARD_DIR` |
| `show [--changed]` | every option by menu (`*` = not the default), and the problems |
| `preset [NAME]` | start over from a preset (a small chip's trims stay) |
| `merge`, `olddefconfig`, `savedefconfig [-o FILE]` | fragments; see above |
| `diff [A [B]]` | two configs (files or board names); default: the board's defaults vs `.config` |
| `explain ID` | where an option is defined, every default and which one wins here, what it needs, what needs it |
| `search WORDS` | options matching all the words |
| `check` | the problems; exit status 1 if one is an error |
| `build [-o DIR]` | build |
| `matrix [--boards B,..] [--presets P,..] [--set ID=V] [-j N]` | many boards × presets in parallel; `matrix.json` |
| `space [-o DIR] [--no-build]` | flash and RAM by directory, file and symbol; the layout; the biggest savings |
| `layout [-o DIR]` | the flash layout without building (`-o`: also its files) |
| `flash [--tool T] [--interface I] [--programmer P] [--fuses] [--image F] [--dry-run]` | onto a board: probe-rs (any probe) or OpenOCD (the board's `probe`, or `--interface`) for Cortex-M, avrdude over ISP for AVR (fuses only with `--fuses`), picotool for RP. Prints each command before it runs |
| `run [--image F [--slot a]] [--seconds N] [--fresh]` | the bootloader in QEMU, this terminal its console (Ctrl-A X quits): netduinoplus2, netduino2, stm32vldiscovery, microbit, riscv-virt (board.toml `[qemu]`) |
| `export json\|cmake\|make\|env\|header` | the configuration for another tool |
| `toolchains`, `sizes`, `docs`, `site DIR` | maintenance |

## Scripting

* Exit status: 0 done, 1 failed (a build, `check`, a value that isn't
  allowed), 2 bad usage.
* `--json` on `boards get show diff search check build matrix space layout
  toolchains`: one JSON document on stdout, messages on stderr.
* `mu get BAUD` prints just the value: `BAUD=$(./mu get BAUD)`.
* Every write is deterministic and files are only rewritten when their
  content changes, so Make, Ninja and CMake don't rebuild for nothing.

A CI job that builds everything:

```sh
./mu matrix --presets defaults,minimal,hobby -j 4 --json > matrix.json || exit 1
```

## What a build leaves

Next to the images (`mimiboot.bin/.hex/.elf`, `mimiboot-lite.hex`, the RP UF2s):

| file | for |
|---|---|
| `layout.txt`, `layout.json` | where everything is in flash; where apps link |
| `app-slot-<x>.ld` | the `MEMORY` of an app in slot x |
| `zephyr-partitions.overlay` | the same as a devicetree overlay for Zephyr apps |
| `config.json` | board, SoC, every option, the problems, the sizes, the layout |
| `sly_config.cmake` / `.mk` / `.env` | the same for CMake (`include()`), Make (`include`), shells (`source`) |
| `build.d` | a depfile: every source, header and Kconfig file the build read |
| `compile_commands.json` | for clangd and IDEs |
| `.config` | the configuration it was built from |

## CMake

```cmake
include(<slyvixen>/cmake/Slyvixen.cmake)       # or find_package(Slyvixen PATHS <slyvixen>)

slyvixen_bootloader(boot BOARD nucleo-f411re PRESET hobby FRAGMENTS boot.config SET TRIES=5)
add_executable(app main.c)
slyvixen_app(app BOOTLOADER boot SLOT a VERSION 1.0.0)   # linked for slot a, packed as app.mimg
```

The bootloader becomes a target, rebuilt when a source or Kconfig file it
used changes (through `build.d`). Its settings are variables at configure
time: `boot_CONFIG_SIGNATURES`, `boot_SLYVIXEN_SLOT_A_LINK`, ... Targets
`boot-menuconfig`, `boot-space`, `boot-check`, `boot-savedefconfig` come with
it. `cmake/arm-none-eabi.cmake` is a toolchain file for Cortex-M apps, and
`examples/cmake-app/` is a complete project (`tests/test_cmake.py` builds it
with Ninja and Make, then boots it in QEMU).

## Space

`mu space` builds, then attributes every symbol of the bootloader to its
source file and sums them per directory:

```
nucleo-f411re
  bootloader    38.9 KB of   48.0 KB  [##########################......] 80%   free 9.1 KB
  RAM           11.1 KB of   12.0 KB  [##############################..] 92%   (5.1 KB + 6.0 KB stack)

  by directory            flash       RAM   (sized symbols: tables and padding make up the rest)
    kernel/                 8.6 KB    4.0 KB
    console/                7.8 KB       8 B
    crypto/                 6.4 KB      12 B
    (libc, libgcc, asm)     5.1 KB      97 B
    state/                  1.8 KB       0 B
    ...
  biggest symbols
      4.6 KB  shell  (console/console.c)
      1.2 KB  sly_ed25519_verify  (crypto/ed25519.c)
    ...
  flash (512.0 KB)
    boot   0x08000000   48.0 KB  the bootloader
    log0   0x0800c000   16.0 KB  boot log
    log1   0x08010000   64.0 KB  boot log
    a      0x08020000  128.0 KB  A/B
    b      0x08040000  256.0 KB  A/B

  biggest switches (cost measured on nucleo-f411re)
    CONSOLE            ~ 16.7 KB  Console with boot menu
    SHELL              ~ 13.3 KB  Command line (ls, boot, confirm, recv, erase, cfg ...)
    SIGNATURES         ~  5.5 KB  Ed25519 signatures
```

(The default nucleo-f411re build, abridged.)

`DATA_SIZE` keeps the end of flash for the app's own data: settings, a file
system, logs. It is rounded up to whole erase sectors and the slots share
what is left. No slot, log or config ever touches it. Zephyr apps get it as
`storage_partition`; others find it in `layout.json` and `sly_config.cmake`.

## Adding things

* **An option.** A `config` entry in the Kconfig file of the directory whose
  code it switches, with a help text. It becomes `CONFIG_<NAME>` (0/1 for
  bools) in the generated header. If only MuConfigurator reads it (a path, a
  size for the layout), add it to `TOOL_ONLY` in `tools/mu/model.py`.
* **A source file.** A line in its directory's `Kbuild`, under the symbol that
  needs it: `boot-$(CONFIG_SOC_NRF) += nrf-nvmc.c` (`boot-` the bootloader,
  `stage0-` a two-stage build's stage 0, `client-` the library apps link;
  `subdir-$(CONFIG_X) += dir` descends). MuConfigurator, the Pico SDK build,
  the client CMake file and the host tests all read the same lists;
  `mu sources` prints what the current `.config` compiles.
* **A board for a known chip.** A directory under `boards/<vendor>/`:
  `Kconfig.board` (title, `select SOC_x`), `board.toml`, `defconfig`.
* **A chip in a known family.** A `[chip.x]` table in the family's `.toml`
  and a `config SOC_X` in its `Kconfig.soc`.
* **Checks Kconfig can't express** (a key file exists, a combination is
  unsafe) go in `Config.problems()` in `tools/mu/model.py`: errors stop a
  build, warnings don't.

`python3 tests/test_mu.py` checks the tree is consistent (every board selects
one SoC, the Kconfig and the data agree, every option has help text) and the
commands.
