#!/usr/bin/env python3
"""The CMake integration (cmake/Slyvixen.cmake), end to end, on examples/cmake-app.

For Ninja and for Makefiles: configure and build the example (a bootloader and
an app in one CMake build), check that a rebuild with nothing changed leaves the
bootloader alone and that touching a kernel source rebuilds it (the depfile),
then boot the bootloader with the packed app in slot a in QEMU (netduinoplus2).

Needs cmake 3.20+, ninja, arm-none-eabi-gcc, qemu-system-arm. Linux / WSL.
"""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests" / "qemu"))
import test_qemu  # noqa: E402  (its QEMU helpers)

passed = failed = 0


def check(name, ok, detail=""):
    global passed, failed
    print(f"  [{'PASS' if ok else 'FAIL'}] {name}")
    if ok:
        passed += 1
    else:
        failed += 1
        if detail:
            print("    " + detail[-1500:].replace("\n", "\n    "))


def run(cmd, cwd=None):
    r = subprocess.run([str(c) for c in cmd], cwd=cwd, capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def one(generator: str, work: Path):
    print(f"{generator}:")
    b = work / generator.replace(" ", "-")
    rc, out = run(["cmake", "-S", ROOT / "examples/cmake-app", "-B", b, "-G", generator,
                   f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/arm-none-eabi.cmake'}",
                   f"-DARM_GCC_DIR={Path(test_qemu.GCC).parent}"])
    check("configure", rc == 0 and "slot a links at 0x" in out, out)
    if rc:
        return
    rc, out = run(["cmake", "--build", b])
    check("build: bootloader and app", rc == 0 and "Slyvixen bootloader boot" in out and (b / "hello.mimg").exists(), out)
    boot_dir = b / "boot"
    for f in ("mimiboot.bin", "build-info.json", "sly_config.cmake", "config.json", "build.d", "compile_commands.json"):
        check(f"boot/{f}", (boot_dir / f).exists())
    check("hello.mimg", (b / "hello.mimg").exists())
    rc, info = run([sys.executable, ROOT / "tools/mbtool.py", "info", b / "hello.mimg"])
    check("mbtool reads the packed app (version 1.2.3)", rc == 0 and "1.2.3" in info, info)
    cfg = json.loads((boot_dir / "config.json").read_text())
    check("the fragment and the preset reached the config",
          cfg["options"].get("BREAK_IN_MS") == 200 and cfg["options"].get("IMG_RAW") is True, json.dumps(cfg["options"]))

    rc, out = run(["cmake", "--build", b])
    check("nothing changed: the bootloader isn't rebuilt", rc == 0 and "Slyvixen bootloader" not in out, out)
    src = ROOT / "kernel/policy.c"
    st = src.stat()
    try:
        os.utime(src, (time.time() + 5, time.time() + 5))
        rc, out = run(["cmake", "--build", b])
        check("a kernel source changed: the bootloader is rebuilt (depfile)", rc == 0 and "Slyvixen bootloader" in out, out)
    finally:
        os.utime(src, (st.st_atime, st.st_mtime))

    # boot it: the bootloader at 0, the app at slot a
    lay = json.loads((boot_dir / "layout.json").read_text())
    slot = next(s for s in lay["slots"] if s["name"] == "a")
    flash = test_qemu.flash_image(b, "cmake", lay["flash_size"], boot_dir / "mimiboot.bin", slot["offset"],
                                  (b / "hello.mimg").read_bytes())
    out = test_qemu.boot("netduinoplus2", flash, seconds=4)
    check("QEMU: the bootloader starts the CMake-built app from slot a",
          "hello from a CMake-built app, data section ok, slot a" in out and "HELLO-DONE" in out, out)


def main():
    for tool in ("cmake", "ninja", "make"):
        if not shutil.which(tool):
            raise SystemExit(f"{tool} not found")
    if not test_qemu.GCC:
        raise SystemExit("arm-none-eabi-gcc not found")
    work = Path(tempfile.mkdtemp(prefix="sly-cmake-"))
    try:
        for g in ("Ninja", "Unix Makefiles"):
            one(g, work)
    finally:
        if not os.environ.get("SLY_KEEP"):
            shutil.rmtree(work, ignore_errors=True)
    print(f"\ncmake: {passed}/{passed + failed} passed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
