# SoCs

Each directory under `soc/<vendor>/<series>/` describes a set of chips twice:

| file | what it says | read by |
|---|---|---|
| `Kconfig.soc` | what each chip *is*: `SOC_<CHIP>` selects its series, which selects the architecture, the kernel and how it is built (`ARCH_ARM`, `KERNEL_FULL`, `BUILD_MCU`, ...) | Kconfig: options that only exist on some parts depend on these |
| `<family>.toml` | the hardware facts code is generated from: flash and RAM, erase sectors, peripheral registers | MuConfigurator (`tools/mu/gen.py`) |
| `Kconfig.defconfig` | optional: defaults for small parts (features off so the bootloader fits) | Kconfig, before the options themselves, so these win |
| C sources | what the generated macros can't express (`periph.c`, headers) | the build |

A board (`boards/<vendor>/<board>/`) names one chip with `select SOC_<CHIP>`.
Board-level facts, like which pins the console uses, live with the board.

## `<family>.toml`

```toml
[family]            # what every chip in the file shares
...
[chip.stm32f103c8]  # one table per chip
flash = "64K"
...
```

A file without a `[family]` table (RP2040, RP2350) holds stand-alone chips.
A chip takes a key from its own table first, then from `[family]`; a board's
`board.toml` comes before both (a board with more flash than its chip says
sets `flash` itself).

### Every chip

| key | meaning |
|---|---|
| `maker` | who makes it: groups boards in the picker (`soc/makers.toml`) |
| `core` | `komorebi` (the full kernel) or `lite` (the micro kernel) |
| `build` | `mcu` (arm-none-eabi-gcc, no SDK), `pico` (Pico SDK), `avr` (avr-gcc) |
| `flash`, `ram` | sizes: `"64K"`, `"1M"` |

### Programming (`mu flash`)

| key | meaning |
|---|---|
| `openocd` | the family's OpenOCD target script (`target/<this>.cfg`) |
| `probe_rs` | the chip's name in `probe-rs chip list`, when the rule (STM32F411RE, nRF52840_xxAA, ATSAMD21G18A) doesn't give it |
| `avrdude_part` | the part id for `avrdude -p`, when it isn't `m` + the number (m328p) |

### Bare-metal Cortex-M (`build = "mcu"`)

| key | meaning |
|---|---|
| `vendor` | `stm32`, `nrf` or `samd`: picks the flash driver and `soc/<vendor>` code |
| `cpu` | `-mcpu` (`cortex-m0`, `cortex-m4`, ...) |
| `sectors` | the erase map, `"4x16K,1x64K,3x128K"` |
| `boot` | the bootloader region's default size (`BOOT_SIZE=chip`) |
| `flash_base`, `ram_base` | when not 0x08000000 / 0x20000000 |
| `clock_hz` | the clock the bootloader runs on (reset default) |
| `vectors` | how an app's vector table takes effect: `vtor` (default), `remap` (Cortex-M0 STM32: copied to RAM, SRAM mapped at 0), `relay` (nRF51: the bootloader's table forwards) |
| `vtor_align`, `nvic_words` | VTOR alignment, NVIC registers to clear before a jump |
| `time` | `systick` (default) or `timer` |
| `mcuboot_hdr` | where a Zephyr image's vector table lands (its header size) |

STM32 families add their register map: `flash_driver`, `flash_regs`,
`sysmem` (the ROM loader), `rcc`, `rcc_csr`, `rmvf_bit`, `lsi_hz`, `gpio`,
`uarts`.

**nRF.** The bootloader sits at 0x0 where Nordic's MBR (and a SoftDevice)
would be: firmware built for the SoftDevice (nRF5 SDK, the Adafruit/Seeed
Arduino nRF52 cores) won't run. Zephyr (with its own BLE controller), nrfx
and FreeRTOS firmware will. `sectors` are 4 KB as the layout sees them (nRF51
pages are 1 KB; the driver walks them). `flash_lock` is how the region is
locked: `bprot`, `acl` or `mpu`.

**SAM D.** The bootloader sits at 0x0 where the UF2 / SAM-BA bootloader is:
flash it with an SWD probe after clearing the BOOTPROT fuse (OpenOCD:
`at91samd bootloader 0`). `sectors`: 4 KB on the D21 (256-byte rows inside),
8 KB erase blocks on the D51. `sercoms` lists each SERCOM's base, clock and
bus bit; `usb_irqs` the USB interrupts (`CONSOLE_USB`).

### megaAVR (`build = "avr"`)

`mcu` (`-mmcu`), `signature`, `page` (SPM page bytes), `eeprom`, `uart`, and
`boot_sizes`: the BOOTSZ fuse choices, smallest first. The build uses the
smallest one it fits in.

### RP2040 / RP2350 (`build = "pico"`)

`platform` is the Pico SDK's `PICO_PLATFORM`.

## Adding a chip

A chip in a family that's already here: a `[chip.<name>]` table in the
family's file and a `config SOC_<NAME>` entry (selecting the series) in
`Kconfig.soc`. No C. A new family of a known vendor: a new `<family>.toml`
and its `SOC_SERIES_<FAMILY>`. A new vendor: drivers too (`drivers/flash/`,
`soc/<vendor>/`).
