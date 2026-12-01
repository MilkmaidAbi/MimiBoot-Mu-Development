"""Where the flash and RAM go: `mu space`.

From a build's ELF (with debug info) every symbol is attributed to the
source file it came from (nm -S -l), and summed per directory of the tree:
kernel/, crypto/, drivers/ ... Then the board's flash as the layout divides
it, and what the biggest switches would save (tools/mu/feature-sizes.json).
"""
from __future__ import annotations

import json
import re
import subprocess
from pathlib import Path

from . import sizes as feature_sizes
from .model import Config, parse_size

FLASH_TYPES = set("TtRrDdVvWw")
RAM_TYPES = set("DdBbVv")
ELF_NAMES = ["mimiboot.elf", "mimiboot-lite.elf", "slyvixen.elf", "stage1-s1a.elf"]


def _nm(gcc: str) -> str:
    p = Path(gcc)
    cand = p.with_name(p.name.replace("gcc", "nm"))
    return str(cand) if cand.exists() or cand.with_suffix(".exe").exists() else p.name.replace("gcc", "nm")


def symbols(elf: Path, gcc: str, root: Path) -> list[dict]:
    """[{name, size, type, file}] from nm; file is relative to the tree when it's in it"""
    r = subprocess.run([_nm(gcc), "-S", "-l", "--size-sort", str(elf)], capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(r.stderr.strip() or "nm failed")
    out = []
    for line in r.stdout.splitlines():
        m = re.match(r"^([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+(\w)\s+(\S+)(?:\s+(.+?):\d+)?$", line.strip())
        if not m:
            continue
        f = (m.group(5) or "").replace("\\", "/")
        rp = root.as_posix() + "/"
        if f.startswith(rp):
            f = f[len(rp):]
        out.append({"name": m.group(4), "addr": int(m.group(1), 16), "size": int(m.group(2), 16), "type": m.group(3),
                    "file": f})
    return out


def group_of(f: str) -> str:
    if not f or f.startswith(("/", "./", "../")):         # not in the tree: libc, libgcc, the toolchain's
        return "(libc, libgcc, asm)"
    parts = f.split("/")
    if parts[0] in ("drivers", "soc", "arch", "third_party", "kernel") and len(parts) > 2:
        return "/".join(parts[:2]) + "/"
    return parts[0] + "/" if len(parts) > 1 else f


def report(cfg: Config, out: Path, info: dict) -> dict:
    from .build import arm_gcc, avr_gcc
    gcc = (info.get("recipe") or {}).get("cc_path") or (avr_gcc() if cfg.t.build == "avr" else arm_gcc())
    root = cfg.db.root
    elf = next((out / n for n in ELF_NAMES if (out / n).exists()), None)
    d = {"board": cfg.board, "flash_used": info.get("flash_used"), "flash_region": info.get("flash_region"),
         "ram_used": info.get("ram_used"), "ram_region": info.get("ram_region"), "stack": info.get("stack"),
         "groups": [], "files": [], "symbols": [], "savings": [], "regions": []}
    lay_doc = json.loads((out / "layout.json").read_text()) if (out / "layout.json").exists() else None
    if lay_doc:
        flash_lo, flash_hi = lay_doc["flash_base"], lay_doc["flash_base"] + lay_doc["flash_size"]
    else:                                       # AVR: flash from 0; a board-built board says where (flash_base)
        flash_lo = int(info.get("flash_base") or 0)
        flash_hi = flash_lo + parse_size(cfg.t.board.get("flash", cfg.t.get("flash") or "0"))
    ram_bytes = parse_size(cfg.t.get("ram") or "0") or (1 << 30)
    if elf and gcc:
        def real(s):
            """code and constants must sit in flash: linker-made symbols (_estack and the like)
            come out of nm as read-only data with a "size" up to the next symbol"""
            if s["type"] in "TtRr":
                return flash_lo <= s["addr"] < flash_hi
            if group_of(s["file"]).startswith("(") and s["size"] > 64 * 1024:   # a region marker (heap, stack)
                return False
            return s["type"] in "DdBbVv" and s["size"] <= ram_bytes
        syms = [s for s in symbols(elf, gcc, root) if real(s)]
        groups, files = {}, {}
        for s in syms:
            g = groups.setdefault(group_of(s["file"]), {"flash": 0, "ram": 0})
            if s["type"] in FLASH_TYPES:            # code, constants, and .data's initial values
                g["flash"] += s["size"]
                files[s["file"] or "?"] = files.get(s["file"] or "?", 0) + s["size"]
            if s["type"] in RAM_TYPES:
                g["ram"] += s["size"]
        d["groups"] = sorted(({"group": k, **v} for k, v in groups.items()), key=lambda g: -g["flash"])
        d["files"] = sorted(({"file": k, "flash": v} for k, v in files.items()), key=lambda f: -f["flash"])[:12]
        d["symbols"] = [{"name": s["name"], "size": s["size"], "file": s["file"]}
                        for s in sorted((s for s in syms if s["type"] in FLASH_TYPES), key=lambda s: -s["size"])[:10]]
    lay = out / "layout.json"
    if lay.exists():
        L = json.loads(lay.read_text())
        fb = L["flash_base"]
        regs = [("boot", L["boot"]["offset"], L["boot"]["size"], "the bootloader")]
        regs += [(f"log{i}", r["offset"], r["size"], "boot log") for i, r in enumerate(L["log"])]
        regs += [(f"cfg{i}", r["offset"], r["size"], "config file") for i, r in enumerate(L["cfg"])]
        regs += [(s["name"], s["offset"], s["size"], s["role"]) for s in L["slots"]]
        if (L.get("data") or {}).get("size"):
            regs.append(("data", L["data"]["offset"], L["data"]["size"], "the app's own (DATA_SIZE)"))
        d["regions"] = [{"name": n, "address": fb + o, "size": s, "role": r} for n, o, s, r in sorted(regs, key=lambda x: x[1])]
        d["flash_size"] = L["flash_size"]
    # what switching things off would save (measured on a reference board)
    ref = feature_sizes.load().get(cfg.t.build)
    if ref:
        for oid, e in ref.get("options", {}).items():
            o = cfg.db.options.get(oid)
            if not o or o.kind != "bool" or not cfg.applies(o) or not cfg.effective(oid):
                continue
            # value: what was measured (the reference default flipped), delta: its size minus the default's
            cost = -e["delta"] if not e["value"] else e["delta"]
            if cost > 64:
                d["savings"].append({"option": oid, "title": o.title, "bytes": cost, "measured_on": ref.get("board")})
        d["savings"].sort(key=lambda s: -s["bytes"])
    return d


def _kb(n) -> str:
    return f"{n / 1024:.1f} KB" if n >= 1024 else f"{n} B"


def bar(used: int, total: int, width: int = 32) -> str:
    if not total:
        return ""
    k = min(width, round(width * used / total))
    return "[" + "#" * k + "." * (width - k) + f"] {100 * used // total}%"


def text(d: dict) -> str:
    L = [f"{d['board']}"]
    if d.get("flash_used") and d.get("flash_region"):
        L.append(f"  bootloader  {_kb(d['flash_used']):>9} of {_kb(d['flash_region']):>9}  "
                 f"{bar(d['flash_used'], d['flash_region'])}   free {_kb(d['flash_region'] - d['flash_used'])}")
    if d.get("ram_used") is not None and d.get("ram_region"):
        used = d["ram_used"] + (d.get("stack") or 0)
        L.append(f"  RAM         {_kb(used):>9} of {_kb(d['ram_region']):>9}  {bar(used, d['ram_region'])}"
                 f"   ({_kb(d['ram_used'])} + {_kb(d.get('stack') or 0)} stack)")
    if d["groups"]:
        L += ["", "  by directory            flash       RAM   (sized symbols: tables and padding make up the rest)"]
        for g in d["groups"]:
            L.append(f"    {g['group']:<22} {_kb(g['flash']):>8}  {_kb(g['ram']):>8}")
        L += ["", "  biggest files"]
        for f in d["files"][:8]:
            L.append(f"    {_kb(f['flash']):>8}  {f['file']}")
        L += ["", "  biggest symbols"]
        for s in d["symbols"][:6]:
            L.append(f"    {_kb(s['size']):>8}  {s['name']}  ({s['file'] or '?'})")
    if d["regions"]:
        L += ["", f"  flash ({_kb(d.get('flash_size', 0))})"]
        for r in d["regions"]:
            L.append(f"    {r['name']:6} 0x{r['address']:08x} {_kb(r['size']):>9}  {r['role']}")
    if d["savings"]:
        L += ["", f"  biggest switches (cost measured on {d['savings'][0]['measured_on']})"]
        for s in d["savings"][:6]:
            L.append(f"    {s['option']:<18} ~{_kb(s['bytes']):>8}  {s['title']}")
    return "\n".join(L) + "\n"
