"""mu run: the configured bootloader in QEMU, for the boards QEMU emulates.

A board says how in its board.toml [qemu] table:

    [qemu]
    machine = "netduinoplus2"           # qemu -M
    binary = "qemu-system-arm"          # default: by architecture
    args = ["-bios", "none"]            # anything more
    pflash = 2                          # parallel flash banks instead of -kernel (QEMU virt)
    bank_size = "32M"
    slots = { a = 0x100000 }            # where slots are when there is no layout.json (in the last bank)

Cortex-M boards boot a whole flash image (-kernel): the bootloader at its
offset, and an image (--image) at the start of a slot from layout.json.
Boards with parallel flash get one file per bank, kept in the build folder,
so what the bootloader writes (the boot log, uploads) is still there the
next run, as on a board. The console is this terminal (QEMU: Ctrl-A X quits).
"""
from __future__ import annotations

import json
import shutil
import subprocess
from pathlib import Path

from .model import Config, parse_size

DEFAULT_BINARY = {"arm": "qemu-system-arm", "riscv": "qemu-system-riscv32"}


class RunError(Exception):
    pass


def available(cfg: Config) -> bool:
    return bool(cfg.t.board.get("qemu"))


def _image_bytes(path: Path) -> bytes:
    if not path.is_file():
        raise RunError(f"{path}: no such image")
    data = path.read_bytes()
    if len(data) < 16:
        raise RunError(f"{path}: too short to be an image")
    return data


def prepare(cfg: Config, out: Path, image: Path | None, slot: str, fresh: bool) -> list[str]:
    """write the flash file(s) into `out`; return the QEMU command (without a time limit)"""
    from . import outputs
    q = cfg.t.board.get("qemu")
    if not q:
        emulated = ", ".join(sorted(n for n, b in cfg.db.boards.items() if b.get("qemu")))
        raise RunError(f"{cfg.board} has no QEMU machine (board.toml [qemu]); these do: {emulated}")
    binary = q.get("binary") or DEFAULT_BINARY.get(outputs.arch(cfg))
    if not binary or not shutil.which(binary):
        raise RunError(f"{binary or 'qemu'} not found: install QEMU ({binary})")
    cmd = [binary, "-M", q["machine"], "-nographic", "-serial", "mon:stdio", *q.get("args", [])]
    payload = _image_bytes(image) if image else None

    if q.get("pflash"):
        banks, size = int(q["pflash"]), parse_size(str(q.get("bank_size", "32M")).upper())
        files = [out / f"qemu-bank{i}.bin" for i in range(banks)]
        boot = next((out / n for n in ("slyvixen.bin", "mimiboot.bin") if (out / n).exists()), None)
        if not boot:
            raise RunError(f"no bootloader image in {out}: build first")
        for i, f in enumerate(files):
            # bank 0 is the bootloader's, rewritten every run; the others keep what was written
            # to them last time (the boot log, uploads) unless --fresh
            if i == 0 or fresh or not f.exists() or f.stat().st_size != size:
                data = bytearray(b"\xff" * size)
                if i == 0:
                    b = boot.read_bytes()
                    data[:len(b)] = b
                f.write_bytes(data)
        if payload is not None:
            offs = q.get("slots", {})
            if slot not in offs:
                raise RunError(f"no slot {slot!r} on {cfg.board} (slots: {', '.join(offs)})")
            data = bytearray(files[-1].read_bytes())
            data[offs[slot]:offs[slot] + len(payload)] = payload
            files[-1].write_bytes(data)
        for i, f in enumerate(files):
            cmd += ["-drive", f"if=pflash,unit={i},format=raw,file={f.as_posix()}"]
        return cmd

    # a whole flash image for -kernel
    lay_p = out / "layout.json"
    boot = out / "mimiboot.bin"
    if not lay_p.exists() or not boot.exists():
        raise RunError(f"no layout.json / mimiboot.bin in {out}: build first")
    lay = json.loads(lay_p.read_text())
    flash = bytearray(b"\xff" * lay["flash_size"])
    b = boot.read_bytes()
    flash[lay["boot"]["offset"]:lay["boot"]["offset"] + len(b)] = b
    if payload is not None:
        s = next((s for s in lay["slots"] if s["name"] == slot), None)
        if not s:
            raise RunError(f"no slot {slot!r} (slots: {', '.join(x['name'] for x in lay['slots'])})")
        if len(payload) > s["size"]:
            raise RunError(f"{image} is {len(payload)} bytes, slot {slot} holds {s['size']}")
        flash[s["offset"]:s["offset"] + len(payload)] = payload
    img = out / "qemu-flash.bin"
    img.write_bytes(flash)
    return cmd + ["-kernel", img.as_posix()]


def run(cmd: list[str], seconds: float | None) -> int:
    """interactive (the terminal is the console) or, with seconds, for that long and print what it said"""
    if seconds is None:
        return subprocess.call(cmd)
    try:
        r = subprocess.run(cmd, stdin=subprocess.DEVNULL, capture_output=True, timeout=seconds)
        out = r.stdout
    except subprocess.TimeoutExpired as e:
        out = e.stdout or b""
    print(out.decode(errors="replace"), end="")
    return 0
