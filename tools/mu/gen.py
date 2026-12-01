"""Render a Config into build inputs: the C config header, linker script,
layout description (json/txt), Zephyr devicetree overlay."""
from __future__ import annotations

import json
from pathlib import Path

from .layout import Layout, ROLE_AB, ROLE_GOLDEN, ROLE_STAGE1, plan, sector_groups
from .model import Config, parse_pin, parse_size

ROLE_NAMES = {ROLE_AB: "A/B", ROLE_GOLDEN: "golden", 3: "aux", ROLE_STAGE1: "stage 1"}
# what stage 0 is built without (two-stage builds): it reads MimiBoot images and nothing else
STAGE0_OFF = {"IMG_MCUBOOT": False, "IMG_RAW": False, "CONSOLE": False, "SHELL": False, "SHELL_DIAG": False,
              "RECV": False, "CFG_FILE": False, "CFG_SIGNED": False, "CONSOLE_AUTH": False, "GRUB": False,
              "CONTROL": False, "HANDOFF": False, "RAM_IMAGES": False, "SCRUB_RAM": False, "SMP": False,
              "CONSOLE_USB": False, "ENCRYPTED_IMAGES": False, "OS_HOOKS": False}
NATIVE_HDR = 0x1000
VECTOR_MODES = {"vtor": 0, "remap": 1, "relay": 2}


def read_keys_any(path: str) -> tuple[list[bytes], list[bytes], list[bytes]]:
    """(Ed25519, P-256, LMS keys): one public key per line, 64 hex digits (Ed25519),
    128 hex digits (P-256 X || Y, as mbtool keygen --type p256 writes), or an LMS key
    (112 / 96 hex digits, or 120 / 104 with the one-level HSS prefix 00000001)"""
    import sys
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    import sly_lms
    ed, p256, lms = [], [], []
    for line in Path(path).read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        k = bytes.fromhex(line.split()[0])
        if len(k) == 32:
            ed.append(k)
        elif len(k) == 64:
            p256.append(k)
        elif len(k) in (48, 52, 56, 60):
            try:
                lms.append(sly_lms.parse_public(k))
            except ValueError as ex:
                raise ValueError(f"{path}: {ex}")
        else:
            raise ValueError(f"{path}: each key is 64 (Ed25519), 128 (P-256) or 112 (LMS) hex digits")
    if not ed and not p256 and not lms:
        raise ValueError(f"{path}: no keys")
    return ed, p256, lms


def read_keys(path: str) -> list[bytes]:
    """Ed25519 keys only (console unlock, signed config)"""
    ed, _, _ = read_keys_any(path)
    if not ed:
        raise ValueError(f"{path}: no Ed25519 keys (console unlock and signed configs use Ed25519)")
    return ed


def lms_sig_max(cfg: Config) -> int:
    """the largest LMS signature any of the build's LMS keys makes (0: no LMS keys)"""
    import sys
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    import sly_lms
    n = 0
    for k in ("KEYS", "S1_KEYS"):
        if cfg.effective(k) and cfg.effective("LMS"):
            for pub in read_keys_any(cfg.effective(k))[2]:
                n = max(n, sly_lms.sig_len(int.from_bytes(pub[:4], "big"), int.from_bytes(pub[4:8], "big")))
    return n


def _lms_c(keys: list[bytes]) -> str:
    return "{" + ",".join(_c_bytes(k + bytes(56 - len(k))) for k in keys) + "}"


def _c_bytes(b: bytes) -> str:
    return "{" + ",".join(f"0x{x:02x}" for x in b) + "}"


def feature_macros(cfg: Config, overrides: dict | None = None) -> list[str]:
    out = []
    for o in cfg.options():
        if not o.macro:
            continue
        v = cfg.effective(o.id)
        if overrides and o.id in overrides and o.kind == "bool":
            v = overrides[o.id]
        if o.kind == "bool":
            out.append(f"#define {o.macro} {1 if v else 0}")
        elif o.kind == "int":
            out.append(f"#define {o.macro} {v}")
        elif o.kind == "choice":
            if all(c.isdigit() for c in o.choices):
                out.append(f"#define {o.macro} {v}")
            else:
                out.append(f"#define {o.macro} {o.choices.index(v)}")
                for i, c in enumerate(o.choices):
                    out.append(f"#define {o.macro}_{c.upper().replace('-', '_').replace('+', '_')} {i}")
    return out


def key_macros(cfg: Config) -> list[str]:
    out = []
    signing = cfg.effective("SIGNATURES") or cfg.effective("LMS")
    s1 = cfg.effective("S1_KEYS") if cfg.effective("TWO_STAGE") and signing else None
    if s1:
        keys, p256, lms = read_keys_any(s1)
        if keys and not cfg.effective("SIGNATURES"):
            raise ValueError(f"{s1} has Ed25519 keys: turn on SIGNATURES, or remove them")
        if keys:
            out += [f"#define SLY_S1_KEY_COUNT {len(keys)}",
                    "#define SLY_S1_KEYS {" + ",".join(_c_bytes(k) for k in keys) + "}"]
        if p256:
            if not cfg.effective("ECDSA"):
                raise ValueError(f"{s1} has P-256 keys: turn on ECDSA, or remove them")
            out += [f"#define SLY_S1_P256_KEY_COUNT {len(p256)}",
                    "#define SLY_S1_P256_KEYS {" + ",".join(_c_bytes(k) for k in p256) + "}"]
        if lms:
            if not cfg.effective("LMS"):
                raise ValueError(f"{s1} has LMS keys: turn on LMS, or remove them")
            out += [f"#define SLY_S1_LMS_KEY_COUNT {len(lms)}", "#define SLY_S1_LMS_KEYS " + _lms_c(lms)]
    ek = cfg.effective("ENC_KEY") if cfg.effective("ENCRYPTED_IMAGES") else None
    if ek:
        from mu.model import read_enc_key
        out += ["/* the board's X25519 decryption key: this header is as secret as the key file */",
                "#define SLY_ENC_KEY " + _c_bytes(read_enc_key(ek))]
    rk = cfg.effective("REVOKE_KEYS") if cfg.effective("SIGNATURES") else None
    if rk:
        rkeys = read_keys(rk)
        out += [f"#define SLY_REVOKE_KEY_COUNT {len(rkeys)}",
                "#define SLY_REVOKE_KEYS {" + ",".join(_c_bytes(k) for k in rkeys) + "}"]
    if lms_sig_max(cfg):
        out.append(f"#define SLY_LMS_SIG_MAX {lms_sig_max(cfg)}     /* upload buffer: the largest signature the keys make */")
    path = cfg.effective("KEYS")
    if not path or not signing:
        return out
    keys, p256, lms = read_keys_any(path)
    if lms:
        if not cfg.effective("LMS"):
            raise ValueError(f"{path} has LMS keys: turn on LMS, or remove them")
        out += [f"#define SLY_TRUSTED_LMS_KEY_COUNT {len(lms)}", "#define SLY_TRUSTED_LMS_KEYS " + _lms_c(lms)]
    if keys and not cfg.effective("SIGNATURES"):
        raise ValueError(f"{path} has Ed25519 keys: turn on SIGNATURES, or remove them")
    if keys:
        out += [f"#define SLY_TRUSTED_KEY_COUNT {len(keys)}",
                "#define SLY_TRUSTED_KEYS {" + ",".join(_c_bytes(k) for k in keys) + "}"]
    if p256:
        if not cfg.effective("ECDSA"):
            raise ValueError(f"{path} has P-256 keys: turn on ECDSA, or remove them")
        out += [f"#define SLY_TRUSTED_P256_KEY_COUNT {len(p256)}",
                "#define SLY_TRUSTED_P256_KEYS {" + ",".join(_c_bytes(k) for k in p256) + "}"]
    if cfg.effective("CONSOLE_AUTH"):
        ukeys = read_keys(cfg.effective("UNLOCK_KEYS")) if cfg.effective("UNLOCK_KEYS") else read_keys(path)
        out += [f"#define SLY_UNLOCK_KEY_COUNT {len(ukeys)}",
                "#define SLY_UNLOCK_KEYS {" + ",".join(_c_bytes(k) for k in ukeys) + "}"]
    return out


# ---------------------------------------------------------------------------
# bare-metal Cortex-M (build = "mcu"): STM32, nRF, SAMD
# ---------------------------------------------------------------------------
def flash_base(cfg: Config) -> int:
    return cfg.t.get("flash_base", 0x08000000)


def ram_base(cfg: Config) -> int:
    return cfg.t.get("ram_base", 0x20000000)


def mcuboot_hdr(cfg: Config) -> int:
    """MCUboot header size = where the vector table lands; must meet VTOR alignment"""
    return cfg.t.get("mcuboot_hdr", 0x200)


def vector_mode(cfg: Config) -> str:
    return cfg.t.get("vectors", "vtor")


def ram_reserved(cfg: Config) -> int:
    """bytes at the start of RAM that the bootloader needs kept free while an image runs"""
    mode = vector_mode(cfg)
    if mode == "remap":
        return cfg.t.get("m0_vectors", 48) * 4
    if mode == "relay":
        return 8
    return 0


STAGE0_GUESS = 20 * 1024     # layout previews before a build has measured stage 0 / stage 1
STAGE1_GUESS = 64 * 1024


def stage1_bytes(cfg: Config, measured: int | None = None) -> int:
    """the size of each stage-1 copy: STAGE1_SIZE, or (auto) the measured stage 1
    plus a quarter for later versions, plus the 4 KB header sector, in 4 KB steps"""
    if not cfg.effective("TWO_STAGE"):
        return 0
    s = str(cfg.effective("STAGE1_SIZE") or "auto").strip().lower()
    if s != "auto":
        return parse_size(s.upper())
    if measured is None:
        return STAGE1_GUESS
    return (NATIVE_HDR + measured * 5 // 4 + 4095) // 4096 * 4096


def mcu_layout(cfg: Config, boot_bytes: int | None = None, s1_bytes: int | None = None) -> Layout:
    t = cfg.t
    flash = parse_size(t.get("flash"))
    two = bool(cfg.effective("TWO_STAGE"))
    if boot_bytes is None:
        bs = str(cfg.effective("BOOT_SIZE") or "chip").strip().lower()
        if two and bs in ("chip", "auto"):
            boot_bytes = STAGE0_GUESS
        else:
            boot_bytes = parse_size(t.get("boot")) if bs in ("chip", "auto") else parse_size(bs.upper())
    if s1_bytes is None:
        s1_bytes = stage1_bytes(cfg)
    return plan(flash, t.get("sectors"), boot_bytes, cfg.effective("LAYOUT") or "ab",
                cfg.effective("AUX_SLOTS") or 0, bool(cfg.effective("CFG_FILE")), s1_bytes if two else 0,
                data_bytes(cfg))


def data_bytes(cfg: Config) -> int:
    """DATA_SIZE: flash kept at the end for the app's own data (0: none)"""
    v = str(cfg.effective("DATA_SIZE") or "0").strip()
    return parse_size(v.upper()) if v else 0


def mcu_ram(cfg: Config):
    t = cfg.t
    ram = parse_size(t.get("ram"))
    ram2 = t.get("ram2")
    r2 = None
    if ram2:
        base, size = ram2.split(":")
        r2 = (int(base, 0), parse_size(size))
    return ram, r2


def _pins(cfg: Config, parse=parse_pin) -> list[str]:
    """LED / button macros, for the ones the board has and the config lets the bootloader use"""
    t = cfg.t
    lines = []
    for kind, opt in (("led", "BOARD_LED"), ("button", "BOARD_BUTTON")):
        if cfg.effective(opt) is False:
            continue
        pin = t.board.get(kind)
        if pin:
            p = parse(pin)
            up = kind.upper()
            lines += [f"#define SLY_{up}_PORT {p[0]}", f"#define SLY_{up}_PIN {p[1]}",
                      f"#define SLY_{up}_ACTIVE_HIGH {1 if t.board.get(kind + '_active_high') else 0}"]
    return lines


def stm32_macros(cfg: Config) -> list[str]:
    t = cfg.t
    fam = t.family
    uart = fam["uarts"][t.get("uart")]
    gpio = fam["gpio"]
    tx, rx = parse_pin(t.get("tx")), parse_pin(t.get("rx"))
    lines = [
        f"#define SLY_STM32_FLASH_{fam['flash_driver']} 1",
        f"#define SLY_STM32_FLASH_REGS 0x{fam['flash_regs']:08x}u",
        f"#define SLY_STM32_BKER_BIT {fam.get('bker_bit', 0) if t.get('bank_pages') else 0}",
        f"#define SLY_STM32_BANK_PAGES {t.get('bank_pages', 0)}",
        f"#define SLY_RCC_BASE 0x{fam['rcc']:08x}u",
        f"#define SLY_RCC_CSR_OFF 0x{fam['rcc_csr']:x}u",
        f"#define SLY_RCC_RMVF_BIT {fam['rmvf_bit']}",
        f"#define SLY_CLOCK_L4_HSI16 {1 if fam.get('clock_l4_hsi16') else 0}",
        f"#define SLY_LSI_HZ {fam['lsi_hz']}u",
        f"#define SLY_GPIO_BASE 0x{gpio['base']:08x}u",
        f"#define SLY_GPIO_STRIDE 0x{gpio['stride']:x}u",
        f"#define SLY_GPIO_KIND {0 if gpio['kind'] == 'f1' else 1}",
        f"#define SLY_GPIO_RCC_OFF 0x{gpio['rcc_off']:x}u",
        f"#define SLY_GPIO_RCC_BIT0 {gpio['rcc_bit0']}",
        f"#define SLY_UART_BASE 0x{uart['base']:08x}u",
        f"#define SLY_UART_KIND {['legacy', 'modern', 'lpuart'].index(uart['kind'])}",
        f"#define SLY_UART_RCC_OFF 0x{uart['rcc_off']:x}u",
        f"#define SLY_UART_RCC_BIT {uart['rcc_bit']}",
        f"#define SLY_UART_TX_PORT {tx[0]}", f"#define SLY_UART_TX_PIN {tx[1]}",
        f"#define SLY_UART_RX_PORT {rx[0]}", f"#define SLY_UART_RX_PIN {rx[1]}",
        f"#define SLY_UART_AF {t.get('af', 0)}",
    ]
    if t.get("rx_af") is not None:
        lines.append(f"#define SLY_UART_RX_AF {t.get('rx_af')}")
    lines += _pins(cfg)
    sysmem = t.chip.get("sysmem", fam.get("sysmem"))
    if sysmem:
        lines.append(f"#define SLY_SYSMEM_ADDR 0x{sysmem:08x}u")
    if vector_mode(cfg) == "remap":
        lines.append(f"#define SLY_M0_VECTORS {t.get('m0_vectors', 48)}")
    return lines


# nRF: BAUDRATE register values from the product specifications (UART and UARTE differ)
NRF_BAUD_UART = {9600: 0x00275000, 19200: 0x004EA000, 38400: 0x009D5000, 57600: 0x00EBF000, 115200: 0x01D7E000,
                 230400: 0x03AFB000, 460800: 0x075F7000, 921600: 0x0EBED000, 1000000: 0x10000000}
NRF_BAUD_UARTE = {9600: 0x00275000, 19200: 0x004EA000, 38400: 0x009D0000, 57600: 0x00EB0000, 115200: 0x01D60000,
                  230400: 0x03B00000, 460800: 0x07400000, 921600: 0x0F000000, 1000000: 0x10000000}


def nrf_baud(baud: int, uarte: bool) -> int:
    table = NRF_BAUD_UARTE if uarte else NRF_BAUD_UART
    if baud in table:
        return table[baud]
    return (round(baud * (1 << 32) / 16_000_000) + 0x800) & ~0xFFF


def nrf_macros(cfg: Config) -> list[str]:
    t = cfg.t
    uarte = t.get("nrf_uart", "uart") == "uarte"
    tx, rx = parse_pin(t.get("tx")), parse_pin(t.get("rx"))
    baud = int(cfg.effective("BAUD") or 115200)
    lines = [
        f"#define SLY_NRF_SERIES {t.get('series')}",
        f"#define SLY_NRF_UARTE {1 if uarte else 0}",
        f"#define SLY_NRF_BAUD 0x{nrf_baud(baud, uarte):08x}u",
        f"#define SLY_NRF_PAGE {t.get('page')}u",
        f"#define SLY_NRF_APPROTECT {1 if t.get('approtect_sw') else 0}",
        f"#define SLY_NRF_LOCK_{str(t.get('flash_lock', 'bprot')).upper()} 1",
        f"#define SLY_UART_TX_PORT {tx[0]}", f"#define SLY_UART_TX_PIN {tx[1]}",
        f"#define SLY_UART_RX_PORT {rx[0]}", f"#define SLY_UART_RX_PIN {rx[1]}",
    ]
    return lines + _pins(cfg)


def samd_macros(cfg: Config) -> list[str]:
    t = cfg.t
    fam = t.family
    n = int(t.get("sercom"))
    s = fam["sercoms"][n]
    tx, rx = parse_pin(t.get("tx")), parse_pin(t.get("rx"))
    baud = int(cfg.effective("BAUD") or 115200)
    clock = fam["clock_hz"]
    reg = round(65536 * (1 - 16 * baud / clock))
    if not 0 < reg < 65536:
        raise ValueError(f"{baud} baud is out of range for a {clock // 1000000} MHz SERCOM clock")
    mux = "ABCDEFGHIJKLMN".index(str(t.get("mux")).upper())
    lines = [
        f"#define SLY_SAMD_SERIES {t.get('series')}",
        f"#define SLY_SAMD_ERASE {t.get('erase_unit')}u",
        f"#define SLY_SAMD_SERCOM 0x{s['base']:08x}u",
        f"#define SLY_SAMD_SERCOM_GCLK {s['gclk']}",
        f"#define SLY_SAMD_SERCOM_APB_OFF 0x{s['apb_off']:x}u",
        f"#define SLY_SAMD_SERCOM_APB_BIT {s['apb_bit']}",
        f"#define SLY_SAMD_BAUD {reg}u",
        f"#define SLY_SAMD_RXPO {t.get('rxpo')}", f"#define SLY_SAMD_TXPO {t.get('txpo')}",
        f"#define SLY_SAMD_MUX {mux}",
        f"#define SLY_UART_TX_PORT {tx[0]}", f"#define SLY_UART_TX_PIN {tx[1]}",
        f"#define SLY_UART_RX_PORT {rx[0]}", f"#define SLY_UART_RX_PIN {rx[1]}",
    ]
    if cfg.effective("CONSOLE_USB"):
        first, last = fam["usb_irqs"]
        lines += [f"#define SLY_USB_IRQ_FIRST {first}", f"#define SLY_USB_IRQ_LAST {last}"]
    return lines + _pins(cfg)


# the console over native USB (CONSOLE_USB, SAM D): TinyUSB 0.21.0 vendored, plus the glue
USB_SOURCES = ["third_party/tinyusb/src/tusb.c", "third_party/tinyusb/src/common/tusb_fifo.c",
               "third_party/tinyusb/src/device/usbd.c",
               "third_party/tinyusb/src/class/cdc/cdc_device.c",
               "third_party/tinyusb/src/portable/microchip/samd/dcd_samd.c", "drivers/usb/samd-cdc.c"]


def usb_includes(cfg: Config) -> list[str]:
    series = cfg.t.get("series")
    return ["-Ithird_party/tinyusb/src", "-Idrivers/usb/samd", "-Ithird_party/cmsis/Include",
            f"-Ithird_party/microchip/samd{series}/include"]


VENDOR_MACROS = {"stm32": stm32_macros, "nrf": nrf_macros, "samd": samd_macros}

# bytes per protected-floor entry: 16, or the chip's smallest write unit if it's bigger
FLOOR_ENTRY = {"stm32": 16, "nrf": 16, "samd": 16}


def floor_region(cfg: Config, lay: Layout) -> tuple[int, int] | None:
    """(offset, size) of the protected floor store: the last erase unit of the
    bootloader region, which the bootloader's code must leave free"""
    if not cfg.effective("PROTECTED_FLOOR") and not cfg.effective("TWO_STAGE"):
        return None
    off, size, unit = _floor(lay, getattr(cfg, "store_one_unit", False))
    return off, size


FLOOR_TWO_UNITS_MAX = 8 * 1024     # erase units up to this size: two of them, compacted (state/store.c)


def _floor(lay: Layout, one_unit: bool = False) -> tuple[int, int, int]:
    """(offset, size, unit): the last two erase units of the bootloader region when
    they are small and alike (a full one is compacted into the other), else the last
    one alone (unit 0: append-only; a big sector holds thousands of entries)"""
    end = lay.boot.offset + lay.boot.size
    last = next(((o, s) for o, s in lay.sectors if o + s == end), None)
    if last is None:
        raise ValueError("bootloader region doesn't end on a sector boundary")
    prev = next(((o, s) for o, s in lay.sectors if o + s == last[0]), None)
    if not one_unit and last[1] <= FLOOR_TWO_UNITS_MAX and prev and prev[1] == last[1] and prev[0] >= lay.boot.offset:
        return prev[0], 2 * last[1], last[1]
    return last[0], last[1], 0


def floor_unit(cfg: Config, lay: Layout) -> int:
    return _floor(lay, getattr(cfg, "store_one_unit", False))[2] if floor_region(cfg, lay) else 0


def code_room(cfg: Config, lay: Layout) -> int:
    """how much of the bootloader region its code may use"""
    fr = floor_region(cfg, lay)
    return lay.boot.size - (fr[1] if fr else 0)


def mcu_header(cfg: Config, lay: Layout, loader_ram: int, overrides: dict | None = None) -> str:
    t = cfg.t
    ram, r2 = mcu_ram(cfg)
    fb, rb = flash_base(cfg), ram_base(cfg)
    mode = vector_mode(cfg)
    lines = [
        "/* generated by muconfigurator.py - do not edit; edit .config and rebuild */",
        "#ifndef MIMIBOOT_CONFIG_H", "#define MIMIBOOT_CONFIG_H", "",
        "/* features */", *feature_macros(cfg, overrides), *key_macros(cfg), "",
        "/* board */",
        f'#define SLY_BOARD_NAME "{t.name}"',
        f'#define SLY_TARGET "{t.chip_name[:15]}"',
        f"#define SLY_VENDOR_{t.get('vendor').upper()} 1",
        f"#define SLY_FLASH_BASE 0x{fb:08x}u",
        f"#define SLY_FLASH_SIZE 0x{lay.flash_size:x}u",
        f"#define SLY_RAM_BASE 0x{rb:08x}u",
        f"#define SLY_RAM_SIZE 0x{ram:x}u",
        f"#define SLY_LOADER_RAM 0x{rb + ram - loader_ram:08x}u",
        f"#define SLY_LOADER_RAM_ASM 0x{rb + ram - loader_ram:08x}",
        f"#define SLY_RAM_END_ASM 0x{rb + ram:08x}",
        f"#define SLY_RAM_RESERVED {ram_reserved(cfg)}u",
        f"#define SLY_CLOCK_HZ {t.get('clock_hz')}u",
        f"#define SLY_TIME_SYSTICK {0 if t.get('time') == 'timer' else 1}",
        f"#define SLY_VECTORS {VECTOR_MODES[mode]}",
        f"#define SLY_NVIC_WORDS {t.get('nvic_words', 8)}",
        f"#define SLY_VTOR_ALIGN {t.get('vtor_align', 512)}u",
    ]
    if mode == "relay":
        lines += [f"#define SLY_RELAY_ADDR 0x{rb:08x}", f"#define SLY_IRQS {t.get('irqs', 32)}"]
    if r2:
        lines += [f"#define SLY_RAM2_BASE 0x{r2[0]:08x}u", f"#define SLY_RAM2_SIZE 0x{r2[1]:x}u"]
    groups = ",".join(f"{{0x{a:x},0x{s:x},{n}}}" for a, s, n in sector_groups(lay.sectors))
    lines.append(f"#define SLY_SECTOR_GROUPS {{{groups}}}")
    fr = floor_region(cfg, lay)
    if fr:
        entry = FLOOR_ENTRY[t.get("vendor")]
        if t.get("vendor") == "samd" and t.get("series") == 21:
            entry = 64                          # a SAM D21 page is written once per erase
        lines += [f"#define SLY_FLOOR_OFF 0x{fr[0]:x}u", f"#define SLY_FLOOR_SIZE 0x{fr[1]:x}u",
                  f"#define SLY_FLOOR_ENTRY {entry}u", f"#define SLY_FLOOR_UNIT 0x{floor_unit(cfg, lay):x}u"]
    lines += VENDOR_MACROS[t.get("vendor")](cfg)
    lines += ["", "/* flash layout (offsets from SLY_FLASH_BASE) */", layout_init(lay), "", "#endif", ""]
    return "\n".join(lines)


def layout_init(lay: Layout) -> str:
    def reg(r):
        return f"{{0x{r.offset:x},0x{r.size:x}}}" if r else "{0,0}"
    log = ",".join(reg(r) for r in lay.log)
    cfg = ",".join(reg(r) for r in lay.cfg) if lay.cfg else "{0,0},{0,0}"
    slots = ",".join(f'{{0x{s.offset:x},0x{s.size:x},{s.role},"{s.name}"}}' for s in lay.slots)
    return ("#define SLY_LAYOUT_INIT { \\\n"
            f"  .flash_size=0x{lay.flash_size:x}, .sector_size=4096, .page_size=256, \\\n"
            f"  .boot={reg(lay.boot)}, .log={{{log}}}, .cfg={{{cfg}}}, \\\n"
            f"  .n_slots={len(lay.slots)}, .slot={{{slots}}}, \\\n"
            f"  .data={{0x{lay.data.offset:x},0x{lay.data.size:x}}} }}")


def mcu_linker(cfg: Config, boot_size: int, ram: int, loader_ram: int, stack: int, origin: int = 0) -> str:
    """origin: flash offset the code is linked at (0; a stage-1 copy: its slot + 0x1000)"""
    fb, rb = flash_base(cfg), ram_base(cfg)
    return f"""/* generated by muconfigurator.py */
MEMORY {{
  FLASH (rx)  : ORIGIN = 0x{fb + origin:08x}, LENGTH = 0x{boot_size:x}
  RAM   (rwx) : ORIGIN = 0x{rb + ram - loader_ram:08x}, LENGTH = 0x{loader_ram:x}
}}
_estack = ORIGIN(RAM) + LENGTH(RAM);
_stack_size = 0x{stack:x};
ENTRY(Reset_Handler)
SECTIONS {{
  .isr_vector : {{ KEEP(*(.isr_vector)) }} > FLASH
  .text : {{ *(.text*) *(.rodata*) . = ALIGN(4); }} > FLASH
  .ARM.exidx : {{ *(.ARM.exidx*) }} > FLASH
  /* first in RAM: the same address in stage 0 and stage 1 of a two-stage build,
     so neither one's start-up zeroing wipes the other's fault note */
  .noinit (NOLOAD) : {{ *(.noinit*) . = ALIGN(4); _enoinit = .; }} > RAM
  _sidata = LOADADDR(.data);
  .data : {{ _sdata = .; *(.data*) . = ALIGN(4); _edata = .; }} > RAM AT > FLASH
  .bss (NOLOAD) : {{ _sbss = .; *(.bss*) *(COMMON) . = ALIGN(4); _ebss = .; }} > RAM
  end = _ebss; _end = end;
  /* the bootloader's image in flash, as mimiboot.bin holds it (BOOT_RECORD measures it) */
  _mb_image_start = ORIGIN(FLASH);
  _mb_image_end = LOADADDR(.data) + SIZEOF(.data);
  ASSERT(_ebss + _stack_size <= _estack, "MimiBoot: RAM too small for data + stack: turn features off")
}}
"""


def mcu_outputs(cfg: Config, lay: Layout, out: Path, loader_ram: int | None = None):
    """layout.json / layout.txt / zephyr overlay / app linker snippets / client recipe.
    loader_ram: how much RAM the bootloader takes (at the top of RAM)."""
    t = cfg.t
    fb, rb = flash_base(cfg), ram_base(cfg)
    mh = mcuboot_hdr(cfg)
    slots = []
    for s in lay.slots:
        base = fb + s.offset
        slots.append({"name": s.name, "role": ROLE_NAMES.get(s.role, "?"), "offset": s.offset, "size": s.size,
                      "address": base, "link_native": base + NATIVE_HDR, "link_mcuboot": base + mh,
                      "link_raw": base, "max_native": s.size - NATIVE_HDR})
    resv = ram_reserved(cfg)
    doc = {"board": t.name, "target": t.chip_name[:15], "flash_base": fb, "flash_size": lay.flash_size,
           "ram_base": rb, "ram_reserved": resv, "mcuboot_header": mh,
           "loader_ram": rb + mcu_ram(cfg)[0] - loader_ram if loader_ram else None,
           "boot": {"offset": lay.boot.offset, "size": lay.boot.size},
           "floor": ({"offset": floor_region(cfg, lay)[0], "size": floor_region(cfg, lay)[1]} if floor_region(cfg, lay) else None),
           "log": [{"offset": r.offset, "size": r.size} for r in lay.log],
           "cfg": [{"offset": r.offset, "size": r.size} for r in lay.cfg], "slots": slots,
           "data": {"offset": lay.data.offset, "size": lay.data.size, "address": fb + lay.data.offset} if lay.data.size else None,
           "notes": lay.notes}
    (out / "layout.json").write_text(json.dumps(doc, indent=2) + "\n")
    rows = [f"MimiBoot-Mu layout for {t.name} ({t.chip_name}, {lay.flash_size // 1024} KB flash at 0x{fb:08x})",
            "", f"  {'region':8} {'address':>12} {'size':>8}  role"]
    for r in sorted(lay.regions(), key=lambda r: r.offset):
        role = ROLE_NAMES.get(r.role, "") if r in lay.slots else "the app's own (DATA_SIZE)" if r is lay.data else ""
        rows.append(f"  {r.name:8} 0x{fb + r.offset:08x} {r.size // 1024:>6} K  {role}")
    fr = floor_region(cfg, lay)
    if fr:
        what = "rollback floors + stage-1 records" if cfg.effective("TWO_STAGE") else "rollback floors"
        how = "locked with it" if cfg.effective("BOOT_LOCK") else "not locked: BOOT_LOCK off or not on this chip"
        rows.append(f"  ({what}: 0x{fb + fr[0]:08x}, {fr[1] // 1024} K at the end of the boot region, {how})")
    if any(s.role == ROLE_STAGE1 for s in lay.slots):
        rows.append("  (two-stage: stage 0 is the boot region; s1a and s1b hold the bootloader's stage 1, never an app)")
    slots = [s for s in slots if s["role"] != ROLE_NAMES[ROLE_STAGE1]]        # apps link for the others only
    rows += ["", "Link your firmware for a slot at:",
             "  MimiBoot image (mbtool pack)   slot address + 0x1000   (vector table there)",
             f"  Zephyr / MCUboot image         slot address + 0x{mh:x}    "
             f"(imgtool --header-size 0x{mh:x}, CONFIG_ROM_START_OFFSET=0x{mh:x})",
             "  raw .bin (FreeRTOS, bare)      slot address            (needs IMG_RAW)", ""]
    for s in slots:
        rows.append(f"  slot {s['name']}: native 0x{s['link_native']:08x}  mcuboot 0x{s['link_mcuboot']:08x}  "
                    f"raw 0x{s['link_raw']:08x}  (max {s['max_native'] // 1024} KB native)")
    if resv:
        rows += ["", f"RAM: apps start at 0x{rb + resv:08x}; keep RAM[0x{rb:08x} : 0x{rb + resv:08x}] free "
                     f"({'vector table copy' if vector_mode(cfg) == 'remap' else 'vector relay word'}: this chip has no VTOR)"]
    ram_all, _ = mcu_ram(cfg)
    if loader_ram and loader_ram < ram_all and cfg.effective("HANDOFF"):
        rows += ["", f"Handoff: keep the app's sly_handoff buffer (SLY_HANDOFF_BUFFER) below 0x{rb + ram_all - loader_ram:08x}. "
                     "From there up is the bootloader's",
                 "RAM while it runs, so it writes no handoff there (the app's RAM is free to use it afterwards)."]
    rows += [""] + [f"note: {n}" for n in lay.notes]
    (out / "layout.txt").write_text("\n".join(rows) + "\n")
    # an app linker MEMORY snippet per slot (MimiBoot images)
    ram, _ = mcu_ram(cfg)
    for s in slots:
        (out / f"app-slot-{s['name']}.ld").write_text(
            f"/* MimiBoot-Mu: link a MimiBoot image for slot {s['name']} (mbtool pack --target {t.chip_name[:15]}) */\n"
            f"MEMORY {{\n  FLASH (rx)  : ORIGIN = 0x{s['link_native']:08x}, LENGTH = 0x{s['size'] - NATIVE_HDR:x}\n"
            f"  RAM   (rwx) : ORIGIN = 0x{rb + resv:08x}, LENGTH = 0x{ram - resv:x}\n}}\n")
    (out / "zephyr-partitions.overlay").write_text(zephyr_overlay(cfg, lay))
    (out / "client.txt").write_text(client_recipe(cfg, out))


VENDOR_FLASH = {"stm32": "drivers/flash/stm32-flash.c", "nrf": "drivers/flash/nrf-nvmc.c", "samd": "drivers/flash/samd-nvmctrl.c"}
CLIENT_CORE = ["crypto/hash.c", "crypto/ed25519.c", "kernel/image.c", "state/bootlog.c", "state/config.c",
               "kernel/control.c", "state/grub.c", "proto/recv.c", "crypto/enc.c", "crypto/lms.c", "kernel/formats.c", "state/store.c", "crypto/ecdsa.c", "kernel/platform.c", "client/sly_client.c", "client/sly_ctl.c",
               "arch/arm/cortex-m/platform.c"]
CHUNK = {"stm32": "8 bytes (L4/G0/G4 program 8 bytes once per erase)", "nrf": "4 bytes",
         "samd": "64 bytes on SAM D21 (a page is written once per erase), 16 on SAM D51 (ECC quad-words)"}


def client_sources(cfg: Config) -> list[str]:
    return CLIENT_CORE + [VENDOR_FLASH[cfg.t.get("vendor")]]


def client_recipe(cfg: Config, out: Path) -> str:
    from .model import ROOT
    hdr = (out / "mimiboot_config.h").resolve().as_posix()
    srcs = " \\\n    ".join((ROOT / s).as_posix() for s in client_sources(cfg))
    vendor = cfg.t.get("vendor")
    extra = " -fno-delete-null-pointer-checks" if flash_base(cfg) == 0 else ""
    lj = out / "layout.json"
    below = json.loads(lj.read_text()).get("loader_ram") if lj.exists() else None
    where = (f"\n                                               /* below 0x{below:08x}: from there up is the bootloader's"
             f"\n                                                  RAM, and it writes no handoff there */") if below else ""
    if vendor == "stm32":
        ran = ("On STM32 these ran on an F103RB (the F0/F1/F3 flash driver); the F2/F4/F7 and\n"
               "L4/G0/G4 drivers have not run on hardware yet (docs/HARDWARE-STATUS.md).")
    else:
        ran = f"None of the flash-writing calls has run on {vendor.upper()} hardware yet (docs/HARDWARE-STATUS.md)."
    return f"""MimiBoot-Mu app side for {cfg.t.name}: status, confirm, requests, A/B install, OTA.
Compile these with your app (same -mcpu as the app, any optimisation):

    {srcs}

with
    -DSLY_CM_CLIENT{extra} -DSLY_CONFIG_HEADER=\\"{hdr}\\" -I{ROOT.as_posix()} -I{(ROOT / 'include').as_posix()}

Use the same mimiboot_config.h as the bootloader on the board (it carries the layout).

    #include "client/sly_client.h"
    extern const sly_port_t sly_mcu_port;
    SLY_HANDOFF_BUFFER;                         /* optional; put .uninitialized_data* in a NOLOAD section */{where}
    sly_client_init(&sly_mcu_port);
    sly_client_set_handoff(&sly_handoff);        /* args, how we were booted */
    if (st.state == SLY_ST_TRIAL) sly_client_confirm();   /* after sly_client_status(&st) */
    sly_client_request(SLY_REQ_MENU, 0);         /* then reset: the bootloader opens its menu */

Flash writes stall the CPU while they run: fine for an app, keep interrupt
latency in mind. sly_client_install_write(): pass chunks that start on a
{CHUNK[vendor]} boundary; 256-byte-aligned chunks work on every chip.

{ran}
"""


def zephyr_overlay(cfg: Config, lay: Layout) -> str:
    mh = mcuboot_hdr(cfg)
    parts = [("boot_partition", "mimiboot", lay.boot.offset, lay.boot.size)]
    names = {0: "slot0_partition", 1: "slot1_partition", 2: "slot2_partition"}
    for i, s in enumerate(lay.slots):
        if s.role == ROLE_STAGE1:       # the bootloader's own copies: named, so nothing else lands there
            parts.append((f"mimiboot_{s.name}_partition", f"mimiboot-{s.name}", s.offset, s.size))
        else:
            parts.append((names.get(i, f"slot{i}_partition"), f"image-{i}", s.offset, s.size))
    if lay.data.size:                   # the label Zephyr's settings, NVS and littlefs look for
        parts.append(("storage_partition", "storage", lay.data.offset, lay.data.size))
    lo = min(r.offset for r in lay.log + lay.cfg) if lay.log else 0
    hi = max(r.offset + r.size for r in lay.log + lay.cfg) if lay.log else 0
    storage = (f" * storage_partition is the data area MuConfigurator kept (DATA_SIZE): Zephyr's\n"
               f" * settings, NVS and littlefs use it as it is.\n") if lay.data.size else \
              (" * This replaces the board's whole partition table: anything else in the board\n"
               " * file that points at a partition label not defined below (e.g. storage_partition)\n"
               " * has to go too (or set DATA_SIZE, which adds a storage_partition).\n")
    body = "".join(
        f"\t\t{lab}: partition@{off:x} {{\n\t\t\tlabel = \"{name}\";\n\t\t\treg = <0x{off:x} 0x{size:x}>;\n\t\t}};\n"
        for lab, name, off, size in parts)
    return f"""/*
 * MimiBoot-Mu flash partitions for a Zephyr app (generated by muconfigurator.py).
 * Build the app with CONFIG_BOOTLOADER_MCUBOOT=y and CONFIG_ROM_START_OFFSET=0x{mh:x}
 * so it links at slot0 + 0x{mh:x}:
 *   west build -b <board> -- -DDTC_OVERLAY_FILE=zephyr-partitions.overlay
 * then: imgtool sign --header-size 0x{mh:x} --pad-header --align 8 --version 1.0.0
 *         --slot-size 0x{lay.slots[0].size:x} [--key key-ed25519.pem] zephyr.bin app.signed.bin
 * MimiBoot's boot-state log and config live at 0x{lo:x}..0x{hi:x}: no partition here
 * covers them, so keep Zephyr's settings/storage out of that range.
{storage} */
/ {{
\tchosen {{
\t\tzephyr,code-partition = &slot0_partition;
\t}};
}};
&flash0 {{
\t/delete-node/ partitions;
\tpartitions {{
\t\tcompatible = "fixed-partitions";
\t\t#address-cells = <1>;
\t\t#size-cells = <1>;
{body}\t}};
}};
"""


# ---------------------------------------------------------------------------
# Pico SDK (RP2040 / RP2350): only the feature header; layouts are presets
# ---------------------------------------------------------------------------
def pico_header(cfg: Config) -> str:
    return "\n".join(["/* generated by muconfigurator.py - do not edit */", "#ifndef MIMIBOOT_CONFIG_H",
                      "#define MIMIBOOT_CONFIG_H", *feature_macros(cfg), "#endif", ""])


def pico_keys_header(cfg: Config) -> str | None:
    # only the port file includes this header, after include/sly/kernel.h has set the LMS buffer size
    # (the core's files never see it), so that one stays at its default here
    k = [m for m in key_macros(cfg) if not m.startswith("#define SLY_LMS_SIG_MAX")]
    return "\n".join(["/* generated by muconfigurator.py */", *k, ""]) if k else None


# ---------------------------------------------------------------------------
# AVR (Lite core)
# ---------------------------------------------------------------------------
def avr_header(cfg: Config, boot_size: int) -> str:
    t = cfg.t
    flash = parse_size(t.get("flash"))
    led = t.board.get("led")
    sig = t.get("signature")
    lines = ["/* generated by muconfigurator.py - do not edit */", "#ifndef MU_CONFIG_H", "#define MU_CONFIG_H",
             *feature_macros(cfg),
             f"#define MU_BOARD \"{t.name}\"",
             f"#define MU_FLASH_SIZE {flash}UL",
             f"#define SLY_MICRO_BOOT_SIZE {boot_size}UL",
             f"#define SLY_MICRO_BOOT_START {flash - boot_size}UL",
             f"#define SLY_MICRO_PAGE_SIZE {t.get('page')}",
             f"#define MU_EEPROM_SIZE {t.get('eeprom')}",
             f"#define SLY_MICRO_SIG0 0x{sig[0]:02x}", f"#define SLY_MICRO_SIG1 0x{sig[1]:02x}", f"#define SLY_MICRO_SIG2 0x{sig[2]:02x}",
             f"#define MU_UART {t.get('uart', 0)}"]
    if led:
        port, pin = parse_pin(led)
        lines += [f"#define SLY_MICRO_LED_PORT_{chr(ord('A') + port)} 1", f"#define SLY_MICRO_LED_BIT {pin}"]
    lines += ["#endif", ""]
    return "\n".join(lines)
