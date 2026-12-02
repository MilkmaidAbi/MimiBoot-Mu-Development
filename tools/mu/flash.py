"""mu flash: put a build on a real board with the programmer at hand.

    bare-metal Cortex-M   probe-rs (any probe it finds), or OpenOCD (the board's
                          probe from board.toml `probe`, or --interface)
    AVR                   avrdude with an ISP programmer (--programmer usbasp ...);
                          fuses only with --fuses (a wrong fuse can lock a chip out)
    RP2040 / RP2350       picotool (the board in BOOTSEL mode, or running an app
                          that lets picotool reboot it)

What runs is printed first; --dry-run prints it and stops. Names are checked
against the tools: probe-rs's chip list (`probe-rs chip info`), OpenOCD's
interface/ and target/ scripts.
"""
from __future__ import annotations

import json
import shutil
import subprocess
from pathlib import Path

from .model import Config

PREFER = {"mcu": ["probe-rs", "openocd"], "avr": ["avrdude"], "pico": ["picotool"]}


class FlashError(Exception):
    pass


def probe_rs_chip(cfg: Config) -> str | None:
    """the chip as probe-rs names it (`probe-rs chip list`): an SoC `probe_rs` key, else the naming rule"""
    t = cfg.t
    if t.get("probe_rs"):
        return t.get("probe_rs")
    c, v = t.chip_name, t.get("vendor")
    if v == "stm32":
        return c.upper()                                    # STM32F411RE
    if v == "nrf":
        return "nRF" + c[3:] + "_xxAA"                     # nRF52840_xxAA
    if v == "samd":
        return "AT" + c.upper()                             # ATSAMD21G18A
    return {"rp2040": "RP2040"}.get(c)


def _info(out: Path) -> dict:
    p = out / "build-info.json"
    if not p.exists():
        raise FlashError(f"no build in {out}: drop --no-build, or mu build first")
    return json.loads(p.read_text())


def plan(cfg: Config, out: Path, tool: str | None = None, interface: str | None = None, probe: str | None = None,
         programmer: str | None = None, port: str | None = None, fuses: bool = False,
         image: Path | None = None, slot: str = "a") -> tuple[str, list[list[str]]]:
    """(tool, commands) that put the build in `out` (and an image in a slot) on the board"""
    kind = cfg.t.build
    if kind == "generic":
        raise FlashError(f"{cfg.board} is an emulated machine: `mu run` starts it in QEMU")
    tools = [tool] if tool else PREFER.get(kind, [])
    if not tools:
        raise FlashError(f"no programmer known for {kind} builds")
    found = next((t for t in tools if shutil.which(t)), None)
    if not found:
        raise FlashError(f"none of {', '.join(tools)} is installed" + ("" if tool else
                         " (or pick one with --tool)"))
    info = _info(out)
    files = info.get("files", [])

    if kind == "avr":
        if not programmer:
            raise FlashError("an AVR is programmed over ISP: --programmer usbasp (or avrisp, stk500v1 for "
                             "Arduino as ISP, ...) and --port if it needs one")
        mcu = cfg.t.get("mcu")
        # avrdude's part id (`avrdude -p ?`): atmega328p -> m328p
        part = cfg.t.get("avrdude_part") or ("m" + mcu.removeprefix("atmega") if mcu.startswith("atmega") else mcu)
        cmd = [found, "-c", programmer, "-p", part] + (["-P", port] if port else []) + \
              (["-b", "19200"] if programmer == "stk500v1" else [])
        cmd += ["-U", f"flash:w:{(out / 'mimiboot-lite.hex').as_posix()}:i"]
        if fuses:
            for name, val in (info.get("fuse") or {}).items():
                cmd += ["-U", f"{name}:w:0x{val:02X}:m"]
        return found, [cmd]

    if kind == "pico":
        uf2 = next((f for f in files if f.endswith(".uf2")), None)
        if not uf2:
            raise FlashError(f"no UF2 in {out}")
        return found, [[found, "load", "-x", "-f", (out / uf2).as_posix()]]

    # bare-metal Cortex-M: the bootloader (hex: it carries its addresses), then the image if any
    hexf = out / "mimiboot.hex"
    lay = json.loads((out / "layout.json").read_text()) if (out / "layout.json").exists() else None
    extra = None
    if image:
        if not image.is_file():
            raise FlashError(f"{image}: no such image")
        s = next((s for s in (lay or {}).get("slots", []) if s["name"] == slot), None)
        if not s:
            raise FlashError(f"no slot {slot!r} in this layout")
        extra = (image, s["address"])
    if found == "probe-rs":
        chip = probe_rs_chip(cfg)
        if not chip:
            raise FlashError(f"probe-rs: no chip name known for {cfg.t.chip_name} (set probe_rs in its SoC data)")
        base = [found, "download", "--chip", chip] + (["--probe", probe] if probe else [])
        cmds = [base + ["--binary-format", "hex", hexf.as_posix()]]
        if extra:
            cmds.append(base + ["--binary-format", "bin", "--base-address", f"0x{extra[1]:08x}", extra[0].as_posix()])
        cmds.append([found, "reset", "--chip", chip] + (["--probe", probe] if probe else []))
        return found, cmds
    # OpenOCD
    target = cfg.t.get("openocd")
    iface = interface or cfg.t.board.get("probe")
    if not target:
        raise FlashError(f"no OpenOCD target for {cfg.t.chip_name} (openocd in its SoC data)")
    if not iface:
        raise FlashError(f"{cfg.board} has no debug probe on board: say which one with --interface "
                         "(stlink, cmsis-dap, jlink)")
    cmd = [found, "-f", f"interface/{iface}.cfg"]
    if iface in ("jlink", "cmsis-dap"):
        cmd += ["-c", "transport select swd"]
    if probe:
        cmd += ["-c", f"adapter serial {probe}"]
    cmd += ["-f", f"target/{target}.cfg", "-c", f"program {{{hexf.as_posix()}}} verify"]
    if extra:
        cmd += ["-c", f"program {{{extra[0].as_posix()}}} 0x{extra[1]:08x} verify"]
    cmd += ["-c", "reset run", "-c", "shutdown"]
    return found, [cmd]


def check_names(cfg: Config) -> list[str]:
    """problems with the names the tools would be given (where the tools are here to ask)"""
    out = []
    if cfg.t.build != "mcu":
        return out
    if shutil.which("probe-rs"):
        chip = probe_rs_chip(cfg)
        r = subprocess.run(["probe-rs", "chip", "info", chip or "?"], capture_output=True, text=True)
        if r.returncode:
            out.append(f"probe-rs doesn't know the chip {chip!r}")
    if shutil.which("openocd"):
        iface = cfg.t.board.get("probe") or "cmsis-dap"
        cmd = ["openocd", "-f", f"interface/{iface}.cfg"] + (["-c", "transport select swd"] if iface != "stlink" else []) + \
              ["-f", f"target/{cfg.t.get('openocd')}.cfg", "-c", "shutdown"]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            out.append(f"OpenOCD can't read interface/{iface}.cfg + target/{cfg.t.get('openocd')}.cfg: "
                       f"{(r.stderr or r.stdout).strip().splitlines()[-1:]}")
    return out


def run(cmds: list[list[str]]) -> int:
    for c in cmds:
        rc = subprocess.call(c)
        if rc:
            return rc
    return 0
