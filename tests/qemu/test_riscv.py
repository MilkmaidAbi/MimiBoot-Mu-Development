#!/usr/bin/env python3
"""Slyvixen on QEMU riscv32 virt (Linux / WSL): the RISC-V port, the CFI flash
and 16550 drivers and the kernel, end to end.

The bootloader runs from flash bank 0; slots, boot log and config are on bank 1.
QEMU keeps what the guest programs in the bank's file, so each run of QEMU is a
power cycle that remembers the last one.

Needs riscv64-unknown-elf-gcc (with picolibc) and qemu-system-riscv32.
"""
from __future__ import annotations

import os
import queue
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import mbtool  # noqa: E402

CC = os.environ.get("RISCV_CC", "riscv64-unknown-elf-gcc")
QEMU = os.environ.get("RISCV_QEMU", "qemu-system-riscv32")
BANK = 32 << 20
P1_BASE = 0x22000000
SLOT = {"a": 0x100000, "b": 0x500000, "g": 0x900000, "c": 0xB00000}     # boards/qemu/riscv-virt/board.c


def run(cmd, **kw):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, **kw)
    if r.returncode:
        raise RuntimeError(f"{cmd[0]} failed:\n{r.stdout}{r.stderr}")
    return r.stdout


def build_loader(work: Path) -> Path:
    """the board's defconfig, built by MuConfigurator (a board-built board: its board.toml says how)"""
    o, cfg = work / "boot", work / "boot.config"
    run([sys.executable, ROOT / "mu", "-c", cfg, "defconfig", "riscv-virt"], cwd=work)
    run([sys.executable, ROOT / "mu", "-c", cfg, "build", "-o", o], cwd=work)
    return o / "slyvixen.bin"


def build_app(work: Path, name: str, slot: str, version="1.0.0", golden=False) -> Path:
    org = P1_BASE + SLOT[slot] + 0x1000
    ld = work / f"{name}.ld"
    ld.write_text(f"""MEMORY {{ FLASH (rx) : ORIGIN = 0x{org:08x}, LENGTH = 64K
         RAM (rwx) : ORIGIN = 0x80000000, LENGTH = 1M }}
SECTIONS {{ .text : {{ KEEP(*(.text.start)) *(.text*) *(.rodata*) *(.srodata*) }} > FLASH
  .uninit (NOLOAD) : {{ *(.uninitialized_data*) }} > RAM
  .bss (NOLOAD) : {{ *(.sbss*) *(.bss*) }} > RAM
  /DISCARD/ : {{ *(.riscv.attributes) *(.comment) }} }}
""")
    elf = work / f"{name}.elf"
    run([CC, "-march=rv32imac_zicsr", "-mabi=ilp32", "-Os", "-nostdlib", "-ffreestanding", f'-DNAME="{name}"',
         f"-I{ROOT / 'include'}", ROOT / "tests/qemu/rv_app.c", f"-T{ld}", "-Wl,--no-relax", "-o", elf])
    img = work / f"{name}.mimg"
    run([sys.executable, ROOT / "tools/mbtool.py", "pack", elf, "-o", img, "--target", "riscv-virt", "--arch", "riscv",
         "--name", name, "--version", version] + (["--golden"] if golden else []))
    return img


class Board:
    """the two flash banks of one emulated board"""

    def __init__(self, work: Path, loader: Path, tag: str):
        self.p0, self.p1 = work / f"{tag}-bank0.bin", work / f"{tag}-bank1.bin"
        b = bytearray(b"\xff" * BANK)
        code = loader.read_bytes()
        b[:len(code)] = code
        self.p0.write_bytes(b)
        self.p1.write_bytes(b"\xff" * BANK)

    def put(self, slot: str, img: Path):
        data = bytearray(self.p1.read_bytes())
        raw = img.read_bytes()
        data[SLOT[slot]:SLOT[slot] + len(raw)] = raw
        self.p1.write_bytes(data)

    def bank1(self) -> bytes:
        return self.p1.read_bytes()


class Qemu:
    """one power-on: the console as a byte stream (what mbtool's upload code expects)"""

    def __init__(self, board: Board, seconds: float, keys: bytes | None = None):
        cmd = ["timeout", str(seconds), QEMU, "-M", "virt", "-bios", "none", "-display", "none", "-monitor", "none",
               "-serial", "stdio", "-drive", f"if=pflash,unit=0,format=raw,file={board.p0}",
               "-drive", f"if=pflash,unit=1,format=raw,file={board.p1}"]
        self.p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.q: queue.Queue = queue.Queue()
        self.log = b""

        def pump():
            while True:
                b = self.p.stdout.read1(4096)
                if not b:
                    break
                self.q.put(b)
        threading.Thread(target=pump, daemon=True).start()
        if keys:                                    # spam a key through the break-in window
            for _ in range(20):
                self.write(keys)
                time.sleep(0.03)

    def read(self, n):
        try:
            b = self.q.get(timeout=0.1)
        except queue.Empty:
            return b""
        self.log += b
        return b

    def write(self, b):
        try:
            self.p.stdin.write(b)
            self.p.stdin.flush()
        except OSError:
            pass

    def wait(self) -> str:
        self.p.wait(timeout=120)
        while self.read(4096):
            pass
        return mbtool.ANSI.sub("", self.log.decode(errors="replace"))

    def stop(self) -> str:
        self.p.kill()
        return self.wait()


def boot(board: Board, seconds=4.0) -> str:
    return Qemu(board, seconds).wait()


def main():
    for tool in (CC, QEMU):
        if not shutil.which(tool):
            raise SystemExit(f"{tool} not found")
    work = Path(tempfile.mkdtemp(prefix="sly-rv-"))
    passed = failed = 0

    def check(name, ok, out=""):
        nonlocal passed, failed
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}")
        if ok:
            passed += 1
        else:
            failed += 1
            print("    " + out[-800:].replace("\n", "\n    "))

    loader = build_loader(work)
    print(f"bootloader: {loader.stat().st_size} bytes")
    one = build_app(work, "one", "a", "1.0.0")
    two = build_app(work, "two", "b", "2.0.0")
    rescue = build_app(work, "rescue", "g", "1.0.0", golden=True)

    # nothing installed: the menu says so
    b = Board(work, loader, "empty")
    out = boot(b, 3)
    check("empty flash: the console says nothing is bootable", "nothing bootable" in out, out)

    # an image put in slot a boots in place, with a handoff naming its slot; the trial
    # attempt is written to the boot log on bank 1 (the CFI driver programs it)
    b = Board(work, loader, "boot")
    b.put("a", one)
    b.put("g", rescue)
    out = boot(b)
    check("slot a boots in place from bank 1", "rv app: one" in out, out)
    check("its handoff names slot a", "handoff slot a args []" in out, out)
    log = b.bank1()[:0x40000]
    check("the trial attempt reached the boot log on bank 1", log != b"\xff" * len(log))

    # never confirmed: after its trial boots (3) the board falls back to golden
    outs = [boot(b) for _ in range(3)]
    check("an unconfirmed update is rolled back to golden after its trials", "rv app: rescue" in outs[-1],
          "\n---\n".join(outs))

    # uploads: mbtool's own protocol code over the emulated console, into slot b
    # (an empty board opens its menu by itself: no break-in keys)
    b = Board(work, loader, "upload")
    q = Qemu(b, 60)
    try:
        mbtool.read_until(q, r"up/down \+ enter", 10)
        mbtool.to_shell(q)
        q.write(b"recv b\r")
        img, h, payload = mbtool.checked_image(str(two))
        mbtool.send_image(q, img, payload)
        ok = True
    except SystemExit as e:
        ok = False
        print(f"    mbtool: {e}")
    out = q.stop()
    check("an image uploaded with mbtool lands in slot b", ok and "MB DONE" in out, out)
    out = boot(b)
    check("after a power cycle the uploaded image boots from slot b", "rv app: two" in out and "handoff slot b" in out, out)

    print(f"\nriscv: {passed}/{passed + failed} passed")
    if not os.environ.get("SLY_KEEP"):
        shutil.rmtree(work, ignore_errors=True)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
