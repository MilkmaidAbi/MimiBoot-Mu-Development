#!/usr/bin/env python3
"""Kbuild: what gets compiled, said where the code is.

Every directory with sources has a Kbuild file naming them, per image, under
the Kconfig symbols that need them:

    boot-$(CONFIG_SOC_STM32)   += stm32-flash.c       the bootloader
    stage0-$(CONFIG_SOC_STM32) += stm32-flash.c       a two-stage build's stage 0
    client-$(CONFIG_SOC_STM32) += stm32-flash.c       the library apps link
    boot-y                     += always.c
    subdir-$(CONFIG_ARCH_AVR)  += avr                 descend (in this order)
    boot-$(CONFIG_CONSOLE_USB) += $(srctree)/third_party/tinyusb/src/tusb.c

The walk starts at the top-level Kbuild; files come out in the order they are
met, which is the link order. `\\` continues a line, `#` starts a comment.

The only input is the set of symbols that are y, so anything can ask without
kconfiglib: MuConfigurator, CMake, a Makefile, the host tests.

    python3 tools/mu/kbuild.py boot KERNEL_FULL ARCH_AVR ...   [--format list|cmake|make]
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LINE = re.compile(r"^([a-z0-9]+)-(y|\$\(CONFIG_(\w+)\))\s*\+=\s*(.*)$")
TARGETS = ("boot", "stage0", "client")


class KbuildError(Exception):
    pass


def _lines(path: Path):
    text = path.read_text(encoding="utf-8-sig").replace("\\\n", " ")
    for n, raw in enumerate(text.splitlines(), 1):
        line = raw.split("#", 1)[0].strip()
        if line:
            yield n, line


def sources(target: str, y: set[str], root: Path = ROOT) -> list[str]:
    """the files `target` is built from when the symbols in `y` (without CONFIG_) are y"""
    if target not in TARGETS:
        raise KbuildError(f"unknown image {target!r} (one of {', '.join(TARGETS)})")
    out: list[str] = []

    def walk(d: str):
        kb = root / d / "Kbuild"
        if not kb.exists():
            raise KbuildError(f"{d or '.'}/: no Kbuild file (a subdir-... line points here)")
        for n, line in _lines(kb):
            m = LINE.match(line)
            if not m:
                raise KbuildError(f"{kb.relative_to(root)}:{n}: can't read {line!r}")
            kind, cond, sym, items = m.group(1), m.group(2), m.group(3), m.group(4).split()
            if cond != "y" and sym not in y:
                continue
            if kind == "subdir":
                for sub in items:
                    walk(f"{d}/{sub.rstrip('/')}" if d else sub.rstrip("/"))
            elif kind == target:
                for f in items:
                    rel = f.replace("$(srctree)/", "", 1) if f.startswith("$(srctree)/") else (f"{d}/{f}" if d else f)
                    if not (root / rel).is_file():
                        raise KbuildError(f"{kb.relative_to(root)}:{n}: {rel} doesn't exist")
                    if rel not in out:
                        out.append(rel)
            elif kind not in TARGETS:
                raise KbuildError(f"{kb.relative_to(root)}:{n}: unknown list {kind}- "
                                  f"(subdir, {', '.join(TARGETS)})")
    walk("")
    return out


def every_file(root: Path = ROOT) -> dict[str, list[str]]:
    """{file: [Kbuild files naming it]} over the whole tree, whatever the symbols: for consistency checks"""
    named: dict[str, list[str]] = {}
    for kb in sorted(root.glob("**/Kbuild")):
        d = kb.parent.relative_to(root).as_posix()
        d = "" if d == "." else d
        for n, line in _lines(kb):
            m = LINE.match(line)
            if m and m.group(1) in TARGETS:
                for f in m.group(4).split():
                    rel = f.replace("$(srctree)/", "", 1) if f.startswith("$(srctree)/") else (f"{d}/{f}" if d else f)
                    named.setdefault(rel, []).append(f"{kb.relative_to(root).as_posix()}:{n}")
    return named


def symbols(cfg) -> set[str]:
    """what is y for a configuration: the board's platform symbols, bools that are on, chosen choice members"""
    cfg._sync()
    k = cfg.db.kc.k
    y = {n for n in cfg.db.kc.platform if n in k.syms and k.syms[n].tri_value == 2}
    for o in cfg.options():
        v = cfg.effective(o.id)
        if o.kind == "bool" and v:
            y.add(o.id)
        elif o.kind == "choice" and v in o.members:
            y.add(o.members[v].name)
    return y


def render(files: list[str], fmt: str, root: Path | None = None) -> str:
    paths = [(root / f).as_posix() if root else f for f in files]
    if fmt == "cmake":
        return ";".join(paths)
    if fmt == "make":
        return " ".join(paths)
    return "\n".join(paths) + "\n"


def main(argv=None) -> int:
    import argparse
    p = argparse.ArgumentParser(description="the files an image is built from, given the symbols that are y")
    p.add_argument("target", choices=TARGETS)
    p.add_argument("symbols", nargs="*", help="Kconfig symbols that are y (CONFIG_ optional)")
    p.add_argument("--format", choices=["list", "cmake", "make"], default="list")
    p.add_argument("--absolute", action="store_true", help="full paths (default: relative to the tree)")
    a = p.parse_args(argv)
    try:
        files = sources(a.target, {s.removeprefix("CONFIG_") for s in a.symbols})
    except KbuildError as e:
        print(f"kbuild: {e}", file=sys.stderr)
        return 1
    sys.stdout.write(render(files, a.format, ROOT if a.absolute else None))
    return 0


if __name__ == "__main__":
    sys.exit(main())
