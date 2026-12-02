#!/usr/bin/env python3
"""mu, the command line, and the Kconfig tree behind it.

  python3 tests/test_mu.py            everything (builds a couple of boards: needs arm-none-eabi-gcc)
  python3 tests/test_mu.py --quick    no builds
"""
from __future__ import annotations

import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from mu import gen, kconf  # noqa: E402
from mu.model import Config, Db, parse_size  # noqa: E402

passed = failed = 0


def check(name, ok, detail=""):
    global passed, failed
    if ok:
        passed += 1
    else:
        failed += 1
        print(f"  FAIL {name}" + (("\n    " + str(detail)[-1200:].replace("\n", "\n    ")) if detail else ""))


def mu(*args, cwd, ok=True):
    r = subprocess.run([sys.executable, str(ROOT / "mu"), *map(str, args)], cwd=cwd, capture_output=True, text=True)
    if ok and r.returncode:
        check(f"mu {' '.join(map(str, args))}: exit 0", False, r.stdout + r.stderr)
    return r


def tree_checks(db: Db):
    check("the Kconfig tree parses without warnings", not db.warnings, db.warnings)
    k = db.kc.k
    for name, b in db.boards.items():
        t = db.target(name)
        cfg = Config(db, name)
        cfg._sync()
        y = {s for s in ("KERNEL_FULL", "KERNEL_MICRO", "BUILD_MCU", "BUILD_PICO", "BUILD_AVR", "BUILD_GENERIC") if k.syms[s].tri_value == 2}
        want = {{"komorebi": "KERNEL_FULL", "lite": "KERNEL_MICRO"}[t.core], "BUILD_" + t.build.upper()}
        check(f"{name}: Kconfig ({sorted(y)}) and its SoC data ({t.core}, {t.build}) agree", y == want)
        check(f"{name}: board module {t.dir} has a defconfig", (ROOT / t.dir / "defconfig").exists())
        check(f"{name}: board directory name is the board name", t.dir.endswith("/" + name))
    for o in db.options.values():
        check(f"{o.id} has help text", bool(o.help.strip()))
        check(f"{o.id}: its prompt is in its menu's file tree", o.menu in db.menu_defs)
    for p in db.presets.values():
        text = (ROOT / p.path).read_text()
        _, vals, notes = __import__("mu.model", fromlist=["parse_lines"]).parse_lines(db, text)
        check(f"preset {p.id} parses cleanly", not notes and vals, notes)
    # every Kconfig.board selects one SoC that exists
    for f in ROOT.glob("boards/*/*/Kconfig.board"):
        sel = re.findall(r"select (SOC_\w+)", f.read_text())
        check(f"{f.parent.name}: Kconfig.board selects one known SoC", len(sel) == 1 and sel[0] in db.chip_sym, sel)


# sources no Kbuild names yet, and why
KBUILD_EXEMPT = {
    "soc/raspberrypi/": "the Pico SDK targets in CMakeLists.txt add their platform files themselves",
}


def kbuild_checks():
    from mu import kbuild
    named = kbuild.every_file()
    for f, where in named.items():
        check(f"Kbuild names {f}, which exists", (ROOT / f).is_file(), where)
    for d in ("arch", "kernel", "crypto", "state", "proto", "console", "client", "drivers", "soc", "boards"):
        for p in sorted((ROOT / d).rglob("*")):
            if p.suffix not in (".c", ".S"):
                continue
            rel = p.relative_to(ROOT).as_posix()
            exempt = any(rel.startswith(k) for k in KBUILD_EXEMPT)
            check(f"{rel} is in a Kbuild file", rel in named or exempt)
    host = kbuild.sources("boot", {"KERNEL_FULL"})
    check("the host kernel: no arch, driver or SoC code", host and not any(
        f.startswith(("arch/", "drivers/", "soc/")) for f in host), host)
    try:
        kbuild.sources("nonsense", set())
        check("an unknown image is refused", False)
    except kbuild.KbuildError:
        check("an unknown image is refused", True)


def model_checks(db: Db):
    c = Config(db, "nucleo-g031k8")
    check("small chip: trims are defaults", not c.values["SIGNATURES"] and c.trimmed("SIGNATURES"))
    c.set("SIGNATURES", "y")
    check("...and can be overridden", c.effective("SIGNATURES") is True)
    c = Config(db, "pico")
    check("RP2040: RAM_IMAGES is selected by the SoC", c.locked("RAM_IMAGES") is True)
    try:
        c.set("RAM_IMAGES", "n")
        check("RP2040: RAM_IMAGES can't be turned off", False)
    except ValueError as e:
        check("RP2040: the refusal names the SoC", "rp2040" in str(e), e)
    c = Config(db, "nucleo-f411re")
    for spelled in ("ab+golden", "AB_GOLDEN", "LAYOUT_AB_GOLDEN", "ab-golden"):
        c.set("LAYOUT", spelled)
        check(f"choice value spelled {spelled}", c.values["LAYOUT"] == "ab+golden")
    c = Config(db, "pro-mini-3v3")
    check("a board's own Kconfig.defconfig (BAUD 57600)", c.values["BAUD"] == 57600 and c.default(db.options["BAUD"]) == 57600)
    # DATA_SIZE: the end of flash kept for the app
    c = Config(db, "nucleo-f411re")
    base = gen.mcu_layout(c)
    c.set("DATA_SIZE", "128K")
    lay = gen.mcu_layout(c)
    check("DATA_SIZE: a data region at the end of flash", lay.data.size == 128 * 1024 and
          lay.data.offset + lay.data.size == lay.flash_size, lay.data)
    check("DATA_SIZE: no slot reaches into it", all(s.offset + s.size <= lay.data.offset for s in lay.slots))
    check("DATA_SIZE: the slots got smaller", sum(s.size for s in lay.slots) < sum(s.size for s in base.slots))
    hdr = gen.layout_init(lay)
    check("DATA_SIZE: the kernel's layout has it", f".data={{0x{lay.data.offset:x},0x{lay.data.size:x}}}" in hdr, hdr)
    check("DATA_SIZE: Zephyr gets a storage_partition", "storage_partition" in gen.zephyr_overlay(c, lay))
    check("no DATA_SIZE: no storage_partition", "storage_partition: partition" not in gen.zephyr_overlay(c, base))
    c.set("DATA_SIZE", "lots")
    check("DATA_SIZE: nonsense is an error", any(lvl == "error" and "DATA_SIZE" in m for lvl, m in c.problems()))
    c.set("DATA_SIZE", "5K")
    lay = gen.mcu_layout(c)
    check("DATA_SIZE: rounded up to whole sectors", lay.data.size >= 5 * 1024 and
          any("rounded up" in n for n in lay.notes), (lay.data, lay.notes))


def cli_checks(work: Path, build: bool):
    w = work / "cli"
    w.mkdir()
    r = mu("defconfig", "nucleo-f411re", "hobby", cwd=w)
    check("defconfig with a preset", (w / ".config").exists() and "nucleo-f411re" in r.stdout, r.stdout)
    check("get: a bare value", mu("get", "BAUD", cwd=w).stdout.strip() == "115200")
    j = json.loads(mu("get", "--json", "BOARD", "ARCH", "SIGNATURES", cwd=w).stdout)
    check("get --json (hobby turns signatures off)", j == {"BOARD": "nucleo-f411re", "ARCH": "arm", "SIGNATURES": False}, j)
    r = mu("set", "TRIES=99", cwd=w, ok=False)
    check("set: out of range is exit 1", r.returncode == 1 and "outside" in r.stderr, r.stderr)
    r = mu("set", "NOT_AN_OPTION=1", cwd=w, ok=False)
    check("set: an unknown option is exit 1", r.returncode == 1, r.stderr)
    mu("set", "LAYOUT_AB_GOLDEN=y", "AB_TRIAL=y", "TRIES=5", cwd=w)
    check("set: a choice by its member", mu("get", "LAYOUT", cwd=w).stdout.strip() == "ab+golden")
    mu("savedefconfig", "-o", "small", cwd=w)
    small = (w / "small").read_text()
    check("savedefconfig: only the changes", "CONFIG_TRIES=5" in small and "CONFIG_BAUD" not in small, small)
    mu("-c", "again", "defconfig", "nucleo-f411re", "small", cwd=w)
    a = json.loads(mu("get", "--json", cwd=w).stdout)
    b = json.loads(mu("-c", "again", "get", "--json", cwd=w).stdout)
    check("savedefconfig + defconfig gives the same configuration back", a == b, set(a.items()) ^ set(b.items()))
    d = json.loads(mu("diff", "--json", "nucleo-f411re", cwd=w).stdout)
    check("diff against the board's defaults", {x["id"] for x in d} >= {"LAYOUT", "TRIES", "AB_TRIAL"}, d)
    (w / "uno.frag").write_text("CONFIG_BOARD_UNO=y\n# CONFIG_LED is not set\n")
    mu("-c", "other", "defconfig", "bluepill", cwd=w)
    mu("-c", "other", "merge", "uno.frag", cwd=w)
    check("merge: a fragment can change the board", mu("-c", "other", "get", "BOARD", "LED", cwd=w).stdout.split() ==
          ["BOARD=uno", "LED=n"])
    (w / "old").write_text('# MimiBoot-Mu\nMU_BOARD="bluepill"\nMU_LAYOUT="single"\n# MU_CONSOLE is not set\nMU_GONE=1\n')
    r = mu("-c", "old", "olddefconfig", cwd=w)
    check("olddefconfig reads a MimiBoot-Mu .config", "CONFIG_LAYOUT_SINGLE=y" in (w / "old").read_text() and
          "# CONFIG_CONSOLE is not set" in (w / "old").read_text())
    check("...and says what it dropped", "GONE" in r.stderr, r.stderr)
    mu("-c", "bad", "defconfig", "nucleo-f411re", cwd=w)
    mu("-c", "bad", "set", "REQUIRE_SIGNATURE=y", "SIGNATURES=y", cwd=w)
    r = mu("-c", "bad", "check", "--json", cwd=w, ok=False)
    check("check: errors are exit 1, with JSON", r.returncode == 1 and json.loads(r.stdout)["ok"] is False, r.stdout)
    check("check: a good config is exit 0", mu("check", cwd=w).returncode == 0)
    r = mu("explain", "SIGNATURES", cwd=w)
    check("explain: defaults with their files", "crypto/Kconfig" in r.stdout and "Kconfig.defconfig" in r.stdout, r.stdout)
    check("explain: a platform symbol", "selected by" in mu("explain", "SOC_STM32F411RE", cwd=w).stdout)
    hits = json.loads(mu("search", "--json", "watchdog", cwd=w).stdout)
    check("search", any(h["id"] == "TRIAL_WATCHDOG" for h in hits), hits)
    cm = mu("export", "cmake", cwd=w).stdout
    check("export cmake", "set(CONFIG_LAYOUT_AB_GOLDEN y)" in cm and "set(SLYVIXEN_SOC \"stm32f411re\")" in cm, cm[:400])
    mk = mu("export", "make", cwd=w).stdout
    check("export make: off is absent (auto.conf style)", "CONFIG_TRIES := 5" in mk and "CONFIG_SIGNATURES :=" not in mk)
    hd = mu("export", "header", cwd=w).stdout
    check("export header", "#define CONFIG_TRIES 5" in hd and "#define CONFIG_ARCH_ARM 1" in hd, hd[:300])
    js = json.loads(mu("export", "json", cwd=w).stdout)
    check("export json", js["options"]["TRIES"] == 5 and js["changed"]["TRIES"] == 5)
    lay = json.loads(mu("layout", "--json", cwd=w).stdout)
    check("layout --json", [s["name"] for s in lay["slots"]] == ["a", "b", "g"], lay["slots"])
    r = mu("boards", "--json", "--arch", "avr", cwd=w)
    check("boards --json --arch avr", {b["name"] for b in json.loads(r.stdout)} >= {"uno", "mega2560"})
    r = subprocess.run([sys.executable, str(ROOT / "mu"), "no-such-command"], cwd=w, capture_output=True, text=True)
    check("bad usage is exit 2", r.returncode == 2)
    if not build:
        return
    out = w / "out"
    r = mu("build", "-o", out, "--json", cwd=w)
    try:
        bj = json.loads(r.stdout)
    except ValueError:
        bj = {}
    check("build --json", bj.get("ok") is True and bj.get("sizes", {}).get("flash_used", 0) > 0, r.stdout[-500:])
    for f in ("config.json", "sly_config.cmake", "sly_config.mk", "sly_config.env", "build.d", "compile_commands.json"):
        check(f"build leaves {f}", (out / f).exists())
    dep = (out / "build.d").read_text()
    check("depfile: the kernel's sources and the .config", "kernel/policy.c" in dep and ".config" in dep)
    cc = json.loads((out / "compile_commands.json").read_text())
    check("compile_commands.json: every kernel source", any(e["file"].endswith("kernel/policy.c") for e in cc), len(cc))
    sp = json.loads(mu("space", "-o", out, "--no-build", "--json", cwd=w).stdout)
    groups = {g["group"] for g in sp["groups"]}
    check("space: flash by directory", {"kernel/", "crypto/"} <= groups and sum(g["flash"] for g in sp["groups"]) > 10000,
          sp["groups"])
    check("space: the flash regions", [r["name"] for r in sp["regions"]][:1] == ["boot"], sp["regions"])
    mu("-c", "data", "defconfig", "nucleo-f411re", cwd=w)
    mu("-c", "data", "set", "DATA_SIZE=128K", cwd=w)
    mu("-c", "data", "build", "-o", w / "data-out", cwd=w)
    cm = (w / "data-out/sly_config.cmake").read_text()
    check("DATA_SIZE in sly_config.cmake", "SLYVIXEN_DATA_SIZE 131072" in cm, cm[-600:])
    import shutil
    if shutil.which("qemu-system-arm"):
        mu("-c", "q.cfg", "defconfig", "netduinoplus2", cwd=w)
        r = mu("-c", "q.cfg", "run", "-o", w / "qout", "--seconds", "3", cwd=w)
        check("run: the bootloader comes up in QEMU", "nothing bootable" in r.stdout, r.stdout[-600:])
        r = mu("-c", "q.cfg", "run", "-o", w / "qout", "--image", "nope.mimg", "--no-build", cwd=w, ok=False)
        check("run: a missing image is an error, not a hang", r.returncode == 1, r.stderr)
    # mu flash: what it would run (no board attached here); names checked by the tools that are installed
    from mu import flash as muflash
    if shutil.which("openocd"):
        r = mu("-c", "f.cfg", "defconfig", "nucleo-f411re", cwd=w)
        r = mu("-c", "f.cfg", "flash", "--dry-run", "--tool", "openocd", "-o", w / "fout", cwd=w)
        check("flash: OpenOCD with the board's ST-LINK and the F4 target",
              "interface/stlink.cfg" in r.stdout and "target/stm32f4x.cfg" in r.stdout and "verify" in r.stdout, r.stdout)
        r = mu("-c", "f2.cfg", "defconfig", "bluepill", cwd=w)
        r = mu("-c", "f2.cfg", "flash", "--dry-run", "--tool", "openocd", "-o", w / "f2out", cwd=w, ok=False)
        check("flash: a board without a probe on it asks which one", r.returncode == 1 and "--interface" in r.stderr, r.stderr)
    db = Db()
    for b in ("nucleo-f411re", "nrf52840dk", "microbit", "arduino-zero", "feather-m4"):
        probs = muflash.check_names(Config(db, b))
        check(f"flash: {b}'s probe-rs chip and OpenOCD scripts exist (where installed)", not probs, probs)
    if shutil.which("avrdude"):
        mu("-c", "u.cfg", "defconfig", "uno", cwd=w)
        r = mu("-c", "u.cfg", "flash", "--dry-run", "-o", w / "uout", "--programmer", "usbasp", cwd=w)
        check("flash: avrdude with the part id, no fuses unless asked", "-p m328p" in r.stdout and "hfuse" not in r.stdout,
              r.stdout)
    r = mu("-c", "r.cfg", "defconfig", "riscv-virt", cwd=w)
    r = mu("-c", "r.cfg", "flash", "--dry-run", "--no-build", "-o", w / "nothing", cwd=w, ok=False)
    check("flash: an emulated machine points at mu run", r.returncode == 1 and "mu run" in r.stderr, r.stderr)
    r = mu("run", "-o", w / "x", cwd=w, ok=False)
    check("run: a board QEMU doesn't emulate is refused", r.returncode == 1 and "QEMU" in r.stderr, r.stderr)
    r = mu("matrix", "--boards", "uno,nucleo-f411re", "--presets", "defaults,minimal", "-j", "2", "--json",
           "-o", w / "matrix", cwd=w)
    mj = json.loads(r.stdout) if r.stdout.strip().startswith("{") else {}
    check("matrix: 2 boards x 2 presets", mj.get("ok") and len(mj.get("builds", [])) == 4, r.stdout[-800:])


def main():
    quick = "--quick" in sys.argv
    db = Db()
    tree_checks(db)
    kbuild_checks()
    model_checks(db)
    with tempfile.TemporaryDirectory() as td:
        cli_checks(Path(td), build=not quick)
    print(f"mu: {passed + failed} checks, {failed} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
