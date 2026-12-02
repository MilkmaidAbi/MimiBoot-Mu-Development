"""mu: MuConfigurator, Slyvixen's configuration and build tool.

Configure (a .config in the current folder, or -c FILE / $SLY_CONFIG)
  mu boards [--json] [--vendor V] [--arch A] [--status S]   the boards
  mu defconfig BOARD [FRAGMENT|PRESET ...]   start a .config: the board's defconfig, then fragments
  mu menuconfig [--classic]                 the menu (--classic: kconfiglib's menuconfig)
  mu guiconfig                              kconfiglib's graphical editor (Tk)
  mu set ID=VALUE ...                       change options
  mu unset ID ...                           back to the default
  mu get [ID ...] [--json]                  what the build sees (also BOARD, SOC, ARCH, KERNEL, OUTPUT)
  mu show [--changed] [--json]              every option, by menu, and the problems
  mu preset [NAME]                          start over from a preset (configs/NAME.config)
  mu merge FRAGMENT ...                     apply Kconfig fragments to .config
  mu olddefconfig                           rewrite .config for this tree (reads MimiBoot-Mu files too)
  mu savedefconfig [-o FILE]                only what differs from the board's defaults
  mu diff [A [B]] [--json]                  two configs (one: A vs .config; none: defaults vs .config)
  mu explain ID                             one option: value, where it comes from, what it needs and feeds
  mu search WORDS                           options matching all the words
  mu check [--json]                         problems; exit status 1 if any is an error

Build
  mu build [-o DIR] [--json]                build (and config.json, sly_config.cmake/.mk/.env, build.d,
                                            compile_commands.json for other tools)
  mu matrix [--boards B,..] [--presets P,..] [-j N] [--json]   many boards x presets, in parallel
  mu space [-o DIR] [--no-build] [--json]   where the flash and RAM go, and what would free some
  mu layout [--json]                        the flash layout, without building
  mu run [--image F [--slot a]] [--seconds N]   the bootloader in QEMU (emulated boards); this terminal is its console
  mu flash [--tool T] [--dry-run] ...       onto a board: probe-rs / OpenOCD, avrdude (ISP), picotool
  mu export FORMAT [-o FILE]                the configuration as json / cmake / make / env / header
  mu sources [boot|stage0|client]           the files that image is built from (the Kbuild files)

Maintain
  mu toolchains | mu sizes | mu docs | mu site DIR

Exit status: 0 done, 1 failed (a build, a check, a value that isn't allowed), 2 bad usage.
Options are Kconfig symbols without the CONFIG_ prefix; `mu search` finds them.
"""
from __future__ import annotations

import argparse
import fnmatch
import json
import os
import sys
import tempfile
import time
from pathlib import Path

from . import gen, kconf, outputs
from . import build as mubuild
from .model import ROOT, Config, Db, parse_lines


class Fail(Exception):
    """a failure to report: `mu: <message>`, exit status 1"""


def _show(v, kind=None) -> str:
    if isinstance(v, bool):
        return "y" if v else "n"
    return "" if v is None else str(v)


def _emit_json(obj):
    print(json.dumps(obj, indent=2, default=str))


def config_path(a) -> Path:
    p = Path(a.config or os.environ.get("SLY_CONFIG") or ".config")
    if p.is_dir():                      # ~/.config, say: mu was run in the home folder
        raise Fail(f"{p} is a directory, not a config file: run mu in a project folder, or pass -c FILE")
    return p


def load(a, db: Db) -> Config:
    p = config_path(a)
    if not p.exists():
        raise Fail(f"no {p}: start one with `mu defconfig <board>` (`mu boards` lists them)")
    try:
        cfg = Config.load(db, p)
    except (KeyError, ValueError) as e:
        raise Fail(f"{p}: {e}")
    for n in cfg.notes:
        print(f"note: {p}: {n}", file=sys.stderr)
    return cfg


def report_problems(cfg: Config, stream=sys.stdout) -> int:
    errors = 0
    for lvl, m in cfg.problems():
        print(f"{lvl}: {m}", file=stream)
        errors += lvl == "error"
    return errors


# ---------------------------------------------------------------- fragments
def fragment_text(db: Db, ref: str) -> tuple[str, str]:
    """(name, text) of a fragment: a file, or a preset by name"""
    p = Path(ref)
    if p.is_file():
        return str(p), p.read_text(encoding="utf-8-sig")
    if ref in db.presets:
        return f"preset {ref}", (db.root / db.presets[ref].path).read_text(encoding="utf-8-sig")
    raise Fail(f"{ref}: no such file or preset (presets: {', '.join(db.presets)})")


def merge(db: Db, cfg: Config, name: str, text: str, quiet=False) -> Config:
    """apply one fragment: its board (if it names one), then its values; refusals are reported, not fatal"""
    board, vals, notes = parse_lines(db, text)
    if board and board != cfg.board:
        carried = {k: v for k, v in cfg.values.items()}
        cfg = Config(db, board)
        for k, v in carried.items():
            if k in cfg.values and cfg.locked(k) is None:
                try:
                    cfg.set(k, v)
                except (KeyError, ValueError):
                    pass
        if not quiet:
            print(f"{name}: board {board}")
    for n in notes:
        print(f"note: {name}: {n}", file=sys.stderr)
    for k, v in vals.items():
        if k not in cfg.values:
            print(f"note: {name}: {k} isn't an option for {cfg.board} (skipped)", file=sys.stderr)
            continue
        try:
            cfg.set(k, v)
        except (KeyError, ValueError) as e:
            print(f"note: {name}: {e} (skipped)", file=sys.stderr)
    return cfg


# ---------------------------------------------------------------- configure
def cmd_boards(a, db: Db):
    rows = []
    for name in db.boards:
        t = db.target(name)
        cfg_arch = "riscv" if "riscv" in t.chip_name else {"avr": "avr"}.get(t.build, "arm")
        row = {"name": name, "title": t.title, "soc": t.chip_name, "arch": cfg_arch,
               "kernel": {"komorebi": "full", "lite": "micro"}[t.core], "build": t.build, "status": t.status,
               "maker": t.maker, "category": t.category, "dir": t.dir}
        if a.vendor and a.vendor not in (t.dir.split("/")[1], t.maker, t.get("vendor") or ""):
            continue
        if (a.arch and row["arch"] != a.arch) or (a.status and t.status != a.status) or \
                (a.kernel and row["kernel"] != a.kernel):
            continue
        rows.append(row)
    if a.json:
        return _emit_json(rows)
    names = {r["name"] for r in rows}
    for maker, cats in db.tree().items():
        shown = {c: [n for n in b if n in names] for c, b in cats.items()}
        if not any(shown.values()):
            continue
        print(db.maker_title(maker))
        for cat, bs in shown.items():
            if bs:
                print(f"  {cat}")
                for name in bs:
                    t = db.target(name)
                    print(f"    {name:22} {t.status:9} {t.title}")
        print()
    print("status: hardware = ran on a board, emulator = booted in QEMU/simavr, built = compiles only")


def cmd_defconfig(a, db: Db):
    try:
        board = db.board_named(a.board)
    except KeyError as e:
        raise Fail(str(e).strip("'\""))
    cfg = Config(db, board)
    bdef = db.root / cfg.t.dir / "defconfig"
    if bdef.exists():
        cfg = merge(db, cfg, f"{cfg.t.dir}/defconfig", bdef.read_text(encoding="utf-8-sig"), quiet=True)
    for ref in a.fragments:
        if ref in db.presets and not Path(ref).is_file():
            cfg.apply_preset(ref)
            print(f"preset {ref}" + (f" (kept off to fit: {', '.join(cfg.preset_kept)})" if cfg.preset_kept else ""))
        else:
            cfg = merge(db, cfg, *fragment_text(db, ref))
    p = config_path(a)
    cfg.save(p)
    print(f"{p}: {cfg.board} ({cfg.t.title})")
    report_problems(cfg)


def cmd_preset(a, db: Db):
    if not a.preset:
        for p in db.presets.values():
            print(f"  {p.id:9} {p.title}\n            {p.help}")
        return
    cfg = load(a, db)
    try:
        done = cfg.apply_preset(a.preset)
    except KeyError as e:
        raise Fail(str(e).strip("'\""))
    cfg.save(config_path(a))
    print(f"{config_path(a)}: preset {a.preset} on {cfg.board} ({len(done)} options set, the rest at their defaults)")
    if cfg.preset_kept:
        print(f"kept off because this chip is too small for them: {', '.join(cfg.preset_kept)} (set them by hand to try)")
    report_problems(cfg)


def _resolve_id(db: Db, raw: str) -> str:
    k = raw.strip().upper().removeprefix("CONFIG_").removeprefix("MU_")
    if k in db.options:
        return k
    for o in db.options.values():                       # a choice's member names the choice
        for s in o.members.values():
            if s.name == k:
                return o.id
    return k


def cmd_set(a, db: Db):
    cfg = load(a, db)
    failed = []
    for kv in a.assignments:
        if "=" not in kv:
            raise Fail(f"expected ID=value, got {kv!r}")
        raw, v = kv.split("=", 1)
        k = _resolve_id(db, raw)
        o = db.options.get(k)
        if o and o.kind == "choice" and raw.strip().upper().removeprefix("CONFIG_") != k and v.strip().lower() == "y":
            v = raw.strip().upper().removeprefix("CONFIG_")      # LAYOUT_AB_GOLDEN=y
        try:
            cfg.set(k, v)
        except (KeyError, ValueError) as e:
            failed.append(str(e).strip("'\""))
            continue
        if not cfg.enabled(k):
            print(f"note: {k} has no effect until {', '.join(d for d in o.depends if not cfg.dep_ok(d))}")
    cfg.save(config_path(a))
    report_problems(cfg)
    if failed:
        raise Fail("; ".join(failed))


def cmd_unset(a, db: Db):
    cfg = load(a, db)
    for raw in a.ids:
        k = _resolve_id(db, raw)
        o = db.options.get(k)
        if not o or k not in cfg.values:
            raise Fail(f"{k} is not an option for {cfg.board}")
        cfg.values[k] = cfg.default(o)
        print(f"{k} = {_show(cfg.values[k])} (default)")
    cfg.save(config_path(a))


SPECIAL = {"BOARD": lambda c: c.board, "SOC": lambda c: c.t.chip_name, "ARCH": outputs.arch,
           "KERNEL": lambda c: outputs.KERNEL_NAMES.get(c.t.core, c.t.core), "BUILD": lambda c: c.t.build,
           "OUTPUT": lambda c: str(c.output_dir()), "BOARD_DIR": lambda c: c.t.dir}


def cmd_get(a, db: Db):
    cfg = load(a, db)
    ids = [i.upper().removeprefix("CONFIG_") for i in a.ids] or [o.id for o in cfg.options()]
    res = {}
    for i in ids:
        if i in SPECIAL:
            res[i] = SPECIAL[i](cfg)
            continue
        k = _resolve_id(db, i)
        o = db.options.get(k)
        if o is None or not cfg.applies(o):
            raise Fail(f"{i} is not an option for {cfg.board}")
        res[k] = cfg.effective(k)
    if a.json:
        return _emit_json(res)
    if len(a.ids) == 1:
        print(_show(next(iter(res.values()))))
    else:
        for k, v in res.items():
            print(f"{k}={_show(v)}")


def cmd_show(a, db: Db):
    cfg = load(a, db)
    if a.json:
        return _emit_json(outputs.doc(cfg))
    print(f"board {cfg.board}: {cfg.t.title}  [{cfg.t.chip_name}, {outputs.arch(cfg)}, "
          f"{outputs.KERNEL_NAMES.get(cfg.t.core)} kernel, {cfg.t.build} build, {cfg.t.status}]")
    for mid, title in cfg.menus():
        rows = []
        for o in cfg.options(mid):
            if a.changed and cfg.values[o.id] == cfg.default(o):
                continue
            v = cfg.effective(o.id)
            shown = _show(v) if o.kind == "bool" else str(v)
            dim = "" if cfg.enabled(o.id) else f"   (off: needs {', '.join(d for d in o.depends if not cfg.dep_ok(d))})"
            mark = "*" if cfg.values[o.id] != cfg.default(o) else " "
            rows.append(f" {mark}{o.id:18} {shown:10} {o.title}{dim}")
        if rows:
            print(f"\n{title}")
            print("\n".join(rows))
    print("\n(* = not the default)")
    if cfg.problems():
        print()
        report_problems(cfg)


def cmd_olddefconfig(a, db: Db):
    cfg = load(a, db)
    cfg.save(config_path(a))
    print(f"{config_path(a)}: rewritten for this tree ({cfg.board}, {len(cfg.values)} options)")


def minimal(cfg: Config) -> str:
    """savedefconfig: the board, and only what differs from its defaults"""
    lines = [f"CONFIG_{cfg.db.boards[cfg.board]['symbol']}=y"]
    for o in cfg.options():
        v = cfg.values[o.id]
        if v == cfg.default(o):
            continue
        if o.kind == "bool":
            lines.append(f"CONFIG_{o.id}=y" if v else f"# CONFIG_{o.id} is not set")
        elif o.kind == "int":
            lines.append(f"CONFIG_{o.id}={v}")
        elif o.kind == "choice":
            lines.append(f"CONFIG_{o.members[v].name}=y")
        else:
            esc = str(v).replace("\\", "\\\\").replace('"', '\\"')
            lines.append(f'CONFIG_{o.id}="{esc}"')
    return "\n".join(lines) + "\n"


def cmd_savedefconfig(a, db: Db):
    cfg = load(a, db)
    text = minimal(cfg)
    if a.output == "-":
        sys.stdout.write(text)
        return
    Path(a.output).write_text(text, encoding="utf-8", newline="\n")
    print(f"{a.output}: {len(text.splitlines()) - 1} options differ from {cfg.board}'s defaults")


def cmd_merge(a, db: Db):
    cfg = load(a, db)
    for ref in a.fragments:
        cfg = merge(db, cfg, *fragment_text(db, ref))
    cfg.save(config_path(a))
    print(f"{config_path(a)}: {cfg.board}, {len(a.fragments)} fragment(s) applied")
    report_problems(cfg)


def _config_from(db: Db, ref: str) -> Config:
    """a config to compare: a .config file, or a board's defaults (a board name)"""
    p = Path(ref)
    if p.is_file():
        return Config.load(db, p)
    try:
        return Config(db, db.board_named(ref))
    except KeyError:
        raise Fail(f"{ref}: neither a config file nor a board")


def cmd_diff(a, db: Db):
    if len(a.configs) > 2:
        raise Fail("diff takes at most two configs")
    if len(a.configs) == 2:
        x, y = (_config_from(db, r) for r in a.configs)
    else:
        y = load(a, db)
        x = _config_from(db, a.configs[0]) if a.configs else Config(db, y.board)
    rows = []
    if x.board != y.board:
        rows.append({"id": "BOARD", "a": x.board, "b": y.board})
    ids = list(dict.fromkeys([o.id for o in x.options()] + [o.id for o in y.options()]))
    for k in ids:
        va = x.effective(k) if k in x.values else None
        vb = y.effective(k) if k in y.values else None
        if va != vb:
            rows.append({"id": k, "a": va, "b": vb})
    if a.json:
        return _emit_json(rows)
    for r in rows:
        print(f"  {r['id']:18} {_show(r['a']) or '-':>12} -> {_show(r['b']) or '-'}")
    if not rows:
        print("  (the same)")


def cmd_explain(a, db: Db):
    k = _resolve_id(db, a.id)
    tree = db.kc
    cfg = load(a, db) if config_path(a).exists() else None
    o = db.options.get(k)
    if o is None:
        s = tree.k.syms.get(k)
        if s is None or not s.nodes:
            raise Fail(f"no option {k} (mu search)")
        locs = ", ".join(f"{_rel(n.filename)}:{n.linenr}" for n in s.nodes)
        print(f"{k}: a platform symbol (no prompt; the board decides it)   {locs}")
        if cfg:
            cfg._sync()
            print(f"  {cfg.board}: {s.str_value}")
        sel = kconf.kconfiglib.expr_str(s.rev_dep)
        if sel != "n":
            print(f"  selected by: {sel}")
        if s.selects:
            print("  selects: " + ", ".join(x.name for x, _ in s.selects))
        users = [x.id for x in db.options.values() if any(k in {i.name for i in kconf.expr_items(t)} for t in x.platform)]
        if users:
            print(f"  options that only exist with it: {', '.join(users)}")
        return
    item = o.item
    main_node = next((n for n in item.nodes if n.prompt), item.nodes[0])
    others = len(item.nodes) - 1
    print(f"{o.id} ({o.kind}) \"{o.title}\"")
    print(f"  defined   {_rel(main_node.filename)}:{main_node.linenr}" +
          (f"   (+ defaults in {others} board/SoC place{'s' if others > 1 else ''}, below)" if others else ""))
    print(f"  menu      {db.menu_defs[o.menu].title}")
    plat = " && ".join(kconf.kconfiglib.expr_str(t) for t in o.platform) or "every board"
    print(f"  exists    {plat}" + (f"   ({cfg.board}: {'yes' if cfg.applies(o) else 'no'})" if cfg else ""))
    if o.depends:
        for d in o.depends:
            state = ("  ok" if cfg.dep_ok(d) else "  NOT MET") if cfg and cfg.applies(o) else ""
            print(f"  needs     {d}{state}")
    print("  defaults  (the first whose board condition holds wins)")
    for n in item.nodes:
        for v, c in n.defaults:
            plat_c, _ = tree.split(c)
            cond = " && ".join(kconf.kconfiglib.expr_str(t) for t in plat_c) or "always"
            val = next((t for t, s in o.members.items() if s is v), None) if o.kind == "choice" else Db._const(o.kind, v)
            holds = cfg and cfg.applies(o) and all(kconf.expr_value(t) for t in plat_c)
            print(f"    {_show(val):12} if {cond:30} {_rel(n.filename)}:{n.linenr}" + ("   <- this board" if holds else ""))
    if cfg and cfg.applies(o):
        cfg._sync()
        lock = cfg.locked(o.id)
        print(f"  value     {_show(cfg.values[o.id])}" + ("" if cfg.values[o.id] != cfg.default(o) else " (the default)") +
              (f"   build sees {_show(cfg.effective(o.id))}" if cfg.effective(o.id) != cfg.values[o.id] else "") +
              ("   fixed by the SoC (select)" if lock is not None else "") +
              ("   (the chip suggests it off, to fit)" if cfg.trimmed(o.id) else ""))
    names = {o.id} | {s.name for s in o.members.values()}
    needed = [x.id for x in db.options.values()
              if x.id != o.id and any(names & {i.name for i in kconf.expr_items(t)} for t in x.dep_terms)]
    if needed:
        print(f"  needed by {', '.join(needed)}")
    print(f"  C macro   {o.macro or '(none: MuConfigurator reads it)'}")
    if o.help:
        print()
        for para in o.help.split("\n"):
            print("  " + para)


def _rel(path: str) -> str:
    p = Path(path)
    try:
        return (p if p.is_absolute() else ROOT / p).resolve().relative_to(ROOT.resolve()).as_posix()
    except ValueError:
        return path


def cmd_search(a, db: Db):
    words = [w.lower() for w in a.words]
    cfg = load(a, db) if config_path(a).exists() else None
    hits = []
    for o in db.options.values():
        hay = f"{o.id} {o.title} {o.help} {' '.join(o.choices or [])}".lower()
        if all(w in hay for w in words):
            hits.append(o)
    if a.json:
        return _emit_json([{"id": o.id, "title": o.title, "kind": o.kind, "menu": o.menu,
                            "applies": cfg.applies(o) if cfg else None} for o in hits])
    for o in hits:
        here = "" if not cfg else ("" if cfg.applies(o) else f"   (not on {cfg.board})")
        print(f"  {o.id:18} {o.title}{here}")
    if not hits:
        print("  nothing matches")


def cmd_check(a, db: Db):
    cfg = load(a, db)
    probs = cfg.problems()
    errors = sum(1 for lvl, _ in probs if lvl == "error")
    if a.json:
        _emit_json({"board": cfg.board, "ok": errors == 0,
                    "problems": [{"level": lvl, "message": m} for lvl, m in probs]})
    else:
        report_problems(cfg)
        print(f"{cfg.board}: {errors} error(s), {len(probs) - errors} warning(s)")
    if errors:
        raise SystemExit(1)


# ---------------------------------------------------------------- build
def cmd_build(a, db: Db):
    cfg = load(a, db)
    out = (Path(a.out) if a.out else cfg.output_dir()).resolve()
    t0 = time.time()
    try:
        info = mubuild.build(cfg, out, log=(lambda *x: None) if a.json else print, config_path=config_path(a))
    except mubuild.BuildError as e:
        if a.json:
            _emit_json({"ok": False, "board": cfg.board, "error": str(e)})
            raise SystemExit(1)
        raise Fail(f"build failed: {e}")
    if a.json:
        d = outputs.doc(cfg, out, info)
        d.update(ok=True, seconds=round(time.time() - t0, 1))
        return _emit_json(d)
    used, region = info.get("flash_used"), info.get("flash_region")
    print(f"built {cfg.board} -> {out}")
    if used and region:
        print(f"  flash {used} of {region} bytes ({100 * used // region}%)" +
              (f", RAM {info['ram_used']} + stack {info['stack']} of {info['ram_region']}" if "ram_used" in info else ""))
    for f in info.get("files", []):
        print("  ", f)
    for n in info.get("notes", []):
        print("note:", n)
    report_problems(cfg)


def _matrix_job(job):
    board, preset, sets, out = job
    t0 = time.time()
    db = Db()
    cfg = Config(db, board)
    row = {"board": board, "variant": preset, "ok": False}
    try:
        if preset != "defaults":
            cfg.apply_preset(preset)
        for kv in sets:
            k, v = kv.split("=", 1)
            cfg.set(_resolve_id(db, k), v)
        info = mubuild.build(cfg, Path(out), log=lambda *x: None)
        row.update(ok=True, flash_used=info.get("flash_used"), flash_region=info.get("flash_region"),
                   ram_used=info.get("ram_used"), out=out)
    except Exception as e:  # noqa: BLE001  (one failure must not stop the matrix)
        row["error"] = str(e).splitlines()[0][:300] if str(e) else type(e).__name__
    row["seconds"] = round(time.time() - t0, 1)
    return row


def cmd_matrix(a, db: Db):
    from concurrent.futures import ProcessPoolExecutor, as_completed
    pats = [p for p in (a.boards or "").split(",") if p]
    boards = [b for b in db.boards if (not pats or any(fnmatch.fnmatch(b, p) for p in pats))]
    if not a.include_pico and not pats:
        boards = [b for b in boards if db.target(b).build != "pico"]
    presets = [p for p in (a.presets or "defaults").split(",") if p]
    for p in presets:
        if p != "defaults" and p not in db.presets:
            raise Fail(f"no preset {p}")
    out = Path(a.out or "build/matrix").resolve()
    jobs = []
    for b in boards:
        cores = db.target(b).core
        for p in presets:
            if p == "defaults" or cores in db.presets[p].cores:
                jobs.append((b, p, a.set or [], str(out / b / p)))
    if not jobs:
        raise Fail("nothing to build")
    rows = []
    if not a.json:
        print(f"{len(jobs)} builds, {a.jobs} at a time -> {out}")
    with ProcessPoolExecutor(max_workers=max(1, a.jobs)) as ex:
        for f in as_completed([ex.submit(_matrix_job, j) for j in jobs]):
            r = f.result()
            rows.append(r)
            if not a.json:
                if r["ok"] and r.get("flash_region"):
                    pct = 100 * r["flash_used"] // r["flash_region"]
                    print(f"  ok    {r['board']:22} {r['variant']:9} {r['flash_used']:7} / {r['flash_region']:<7} {pct:3}%  {r['seconds']}s")
                elif r["ok"]:
                    print(f"  ok    {r['board']:22} {r['variant']:9} {r['seconds']}s")
                else:
                    print(f"  FAIL  {r['board']:22} {r['variant']:9} {r['error']}")
    rows.sort(key=lambda r: (r["board"], r["variant"]))
    failed = [r for r in rows if not r["ok"]]
    (out).mkdir(parents=True, exist_ok=True)
    (out / "matrix.json").write_text(json.dumps(rows, indent=1) + "\n")
    if a.json:
        _emit_json({"ok": not failed, "builds": rows})
    else:
        print(f"{len(rows) - len(failed)} built, {len(failed)} failed (summary: {out / 'matrix.json'})")
    if failed:
        raise SystemExit(1)


def cmd_space(a, db: Db):
    from . import space
    cfg = load(a, db)
    out = (Path(a.out) if a.out else cfg.output_dir()).resolve()
    info_p = out / "build-info.json"
    if a.no_build:
        if not info_p.exists():
            raise Fail(f"no build in {out} (drop --no-build, or mu build first)")
        info = json.loads(info_p.read_text())
    else:
        try:
            info = mubuild.build(cfg, out, log=lambda *x: None, config_path=config_path(a))
        except mubuild.BuildError as e:
            raise Fail(f"build failed: {e}")
    d = space.report(cfg, out, info)
    if a.json:
        return _emit_json(d)
    sys.stdout.write(space.text(d))


def cmd_run(a, db: Db):
    from . import run as murun
    cfg = load(a, db)
    out = (Path(a.out) if a.out else cfg.output_dir()).resolve()
    if not murun.available(cfg):
        emulated = ", ".join(sorted(n for n, b in db.boards.items() if b.get("qemu")))
        raise Fail(f"{cfg.board} has no QEMU machine; boards QEMU emulates: {emulated}")
    if not a.no_build:
        try:
            mubuild.build(cfg, out, log=lambda *x: None, config_path=config_path(a))
        except mubuild.BuildError as e:
            raise Fail(f"build failed: {e}")
    try:
        cmd = murun.prepare(cfg, out, Path(a.image) if a.image else None, a.slot, a.fresh)
    except murun.RunError as e:
        raise Fail(str(e))
    if a.print_cmd:
        print(" ".join(cmd))
        return
    if a.seconds is None:
        print(f"{cfg.board} in QEMU ({cmd[0]} -M {cmd[2]}); the console is this terminal. Ctrl-A X quits.",
              file=sys.stderr)
    rc = murun.run(cmd, a.seconds)
    if rc:
        raise SystemExit(rc)


def cmd_flash(a, db: Db):
    from . import flash as muflash
    cfg = load(a, db)
    out = (Path(a.out) if a.out else cfg.output_dir()).resolve()
    if not a.no_build:
        try:
            mubuild.build(cfg, out, log=lambda *x: None, config_path=config_path(a))
        except mubuild.BuildError as e:
            raise Fail(f"build failed: {e}")
    try:
        tool, cmds = muflash.plan(cfg, out, a.tool, a.interface, a.probe, a.programmer, a.port, a.fuses,
                                  Path(a.image) if a.image else None, a.slot)
    except muflash.FlashError as e:
        raise Fail(str(e))
    for c in cmds:
        print("$ " + " ".join(f"'{x}'" if " " in x else x for x in c))
    if a.dry_run:
        return
    rc = muflash.run(cmds)
    if rc:
        raise Fail(f"{tool} failed (exit status {rc})")
    print(f"flashed {cfg.board} with {tool}")


def cmd_layout(a, db: Db):
    cfg = load(a, db)
    if cfg.t.build != "mcu":
        raise Fail("layouts are planned for bare-metal MCU boards; RP boards use fixed presets, AVR has one app area")
    from .layout import LayoutError
    cfg.store_one_unit = False
    try:
        lay = gen.mcu_layout(cfg)
    except LayoutError as e:
        raise Fail(f"flash layout: {e}")
    if a.out:                   # layout.json, layout.txt, app-slot-*.ld, the Zephyr overlay: before any build
        Path(a.out).mkdir(parents=True, exist_ok=True)
        gen.mcu_outputs(cfg, lay, Path(a.out))
    with tempfile.TemporaryDirectory() as td:
        gen.mcu_outputs(cfg, lay, Path(td))
        doc = json.loads((Path(td) / "layout.json").read_text())
        txt = (Path(td) / "layout.txt").read_text()
    if a.json:
        return _emit_json(doc)
    sys.stdout.write(txt)


def cmd_sources(a, db: Db):
    from . import kbuild
    cfg = load(a, db)
    try:
        files = kbuild.sources(a.image, kbuild.symbols(cfg))
    except kbuild.KbuildError as e:
        raise Fail(f"Kbuild: {e}")
    if a.json:
        return _emit_json(files)
    sys.stdout.write(kbuild.render(files, a.format, db.root if a.absolute else None))
    if a.format != "list":
        sys.stdout.write("\n")


def cmd_export(a, db: Db):
    cfg = load(a, db)
    out = Path(a.build_dir) if a.build_dir else cfg.output_dir()
    out = out if out.is_dir() else None         # sizes, images and the layout: whatever is there
    if a.format == "json":
        text = json.dumps(outputs.doc(cfg, out), indent=2, default=str) + "\n"
    elif a.format == "cmake":
        text = outputs.cmake(cfg, out)
    elif a.format == "make":
        text = outputs.make(cfg, out)
    elif a.format == "env":
        text = outputs.env(cfg, out)
    else:
        text = "\n".join([f"/* Slyvixen configuration for {cfg.board} (mu export header) */",
                          *[f"#define CONFIG_{s} 1" for s in outputs.platform(cfg)], *gen.feature_macros(cfg)]) + "\n"
    if a.output and a.output != "-":
        Path(a.output).write_text(text, encoding="utf-8", newline="\n")
    else:
        sys.stdout.write(text)


# ---------------------------------------------------------------- menus and maintenance
def cmd_menuconfig(a, db: Db):
    if getattr(a, "classic", False):
        return _kconfiglib_ui(a, db, "menuconfig")
    from . import tui
    tui.run(db, config_path(a))


def cmd_guiconfig(a, db: Db):
    _kconfiglib_ui(a, db, "guiconfig")


def _kconfiglib_ui(a, db: Db, which: str):
    """kconfiglib's own menuconfig / guiconfig on our tree; the result is read back and saved our way"""
    import importlib
    p = config_path(a).resolve()
    if not p.exists():
        raise Fail(f"no {p}: mu defconfig <board> first")
    k = kconf.load(db.root)
    k.load_config(str(p))
    os.environ["KCONFIG_CONFIG"] = str(p)
    os.environ["srctree"] = str(db.root)
    importlib.import_module(which).menuconfig(k)
    cfg = Config.load(Db(db.root), p)
    cfg.save(p)


def cmd_toolchains(a, db: Db):
    found = mubuild.toolchains()
    if a.json:
        return _emit_json(found)
    for k, v in found.items():
        print(f"  {k:18} {v or '(not found)'}")


def cmd_sizes(a, db: Db):
    from . import sizes
    print("building each reference board once per option (a few minutes)...")
    sizes.measure_all(db)
    print(f"wrote {sizes.SIZES_FILE}")


def cmd_docs(a, db: Db):
    from . import docs
    print(f"wrote {docs.write(db)}")


def cmd_site(a, db: Db):
    from . import site
    for name in site.write(db, Path(a.dir)):
        print(f"wrote {Path(a.dir) / name}")


# ---------------------------------------------------------------- the command line
def parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(prog="mu", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("-c", "--config", help="the config file (default: $SLY_CONFIG, else .config)")
    sub = p.add_subparsers(dest="cmd", metavar="COMMAND")

    def cmd(name, fn, help_, json_=False):
        s = sub.add_parser(name, help=help_, description=help_)
        s.set_defaults(fn=fn)
        if json_:
            s.add_argument("--json", action="store_true", help="machine-readable output")
        return s

    s = cmd("boards", cmd_boards, "list the boards", True)
    s.add_argument("--vendor", help="board vendor directory, chip maker or SoC vendor (arduino, st, nrf ...)")
    s.add_argument("--arch", choices=["arm", "avr", "riscv"])
    s.add_argument("--kernel", choices=["full", "micro"])
    s.add_argument("--status", choices=["hardware", "emulator", "built"])
    s = cmd("defconfig", cmd_defconfig, "start a .config for a board, then apply fragments or presets")
    s.add_argument("board")
    s.add_argument("fragments", nargs="*", metavar="FRAGMENT|PRESET")
    cmd("menuconfig", cmd_menuconfig, "the menu").add_argument("--classic", action="store_true",
                                                                help="kconfiglib's menuconfig instead")
    cmd("guiconfig", cmd_guiconfig, "kconfiglib's graphical editor (needs Tk)")
    cmd("set", cmd_set, "set options: ID=VALUE ...").add_argument("assignments", nargs="+")
    cmd("unset", cmd_unset, "put options back to their defaults").add_argument("ids", nargs="+")
    cmd("get", cmd_get, "print values the build sees", True).add_argument("ids", nargs="*")
    s = cmd("show", cmd_show, "every option and the problems", True)
    s.add_argument("--changed", action="store_true", help="only what isn't the default")
    cmd("preset", cmd_preset, "start over from a preset").add_argument("preset", nargs="?")
    cmd("merge", cmd_merge, "apply config fragments").add_argument("fragments", nargs="+")
    cmd("olddefconfig", cmd_olddefconfig, "rewrite .config for this tree")
    s = cmd("savedefconfig", cmd_savedefconfig, "write only what differs from the defaults")
    s.add_argument("-o", "--output", default="defconfig", help="file, or - for stdout (default: defconfig)")
    cmd("diff", cmd_diff, "compare configs (files or board names)", True).add_argument("configs", nargs="*")
    cmd("explain", cmd_explain, "everything about one option").add_argument("id")
    cmd("search", cmd_search, "find options", True).add_argument("words", nargs="+")
    cmd("check", cmd_check, "the configuration's problems; exit status 1 on errors", True)
    s = cmd("build", cmd_build, "build", True)
    s.add_argument("-o", "--out", help="output folder (default: OUTPUT_DIR/<board>)")
    s = cmd("matrix", cmd_matrix, "build many boards and presets in parallel", True)
    s.add_argument("--boards", help="names or globs, comma separated (default: every board but Pico SDK ones)")
    s.add_argument("--presets", help="defaults and/or preset names, comma separated (default: defaults)")
    s.add_argument("--set", action="append", metavar="ID=VALUE", help="on every build (repeatable)")
    s.add_argument("-j", "--jobs", type=int, default=2)
    s.add_argument("-o", "--out", help="output folder (default: build/matrix)")
    s.add_argument("--include-pico", action="store_true", help="Pico SDK boards too (minutes each)")
    s = cmd("space", cmd_space, "where the flash and RAM go", True)
    s.add_argument("-o", "--out", help="build folder (default: OUTPUT_DIR/<board>)")
    s.add_argument("--no-build", action="store_true", help="report on the build already in the folder")
    s = cmd("flash", cmd_flash, "put the build on a board: probe-rs or OpenOCD, avrdude, picotool")
    s.add_argument("--tool", choices=["probe-rs", "openocd", "avrdude", "picotool"], help="default: the first installed")
    s.add_argument("--interface", help="OpenOCD: the debug probe (stlink, cmsis-dap, jlink); default: the board's")
    s.add_argument("--probe", help="which probe, when several are attached (serial number)")
    s.add_argument("--programmer", help="AVR: the ISP programmer (usbasp, avrisp, stk500v1 = Arduino as ISP ...)")
    s.add_argument("--port", help="AVR: the programmer's serial port")
    s.add_argument("--fuses", action="store_true", help="AVR: also write the boot-section fuse the build needs")
    s.add_argument("--image", help="also put this image in a slot (mbtool pack output)")
    s.add_argument("--slot", default="a")
    s.add_argument("--dry-run", action="store_true", help="print what would run, run nothing")
    s.add_argument("--no-build", action="store_true", help="flash the build already in the folder")
    s.add_argument("-o", "--out", help="build folder (default: OUTPUT_DIR/<board>)")
    s = cmd("run", cmd_run, "the bootloader in QEMU (boards QEMU emulates); the console is this terminal")
    s.add_argument("--image", help="an image to put in a slot first (mbtool pack output)")
    s.add_argument("--slot", default="a", help="which slot (default a)")
    s.add_argument("--seconds", type=float, help="run this long and print what it said (scripts, tests)")
    s.add_argument("--fresh", action="store_true", help="blank flash: forget the boot log and uploads of earlier runs")
    s.add_argument("--no-build", action="store_true", help="use the build already in the folder")
    s.add_argument("-o", "--out", help="build folder (default: OUTPUT_DIR/<board>)")
    s.add_argument("--print-cmd", action="store_true", help="print the QEMU command instead of running it")
    s = cmd("layout", cmd_layout, "the flash layout, without building", True)
    s.add_argument("-o", "--out", help="also write layout.json, app-slot-*.ld and the Zephyr overlay there")
    s = cmd("sources", cmd_sources, "the files an image is built from (the Kbuild files, for this .config)", True)
    s.add_argument("image", nargs="?", default="boot", choices=["boot", "stage0", "client"])
    s.add_argument("--format", choices=["list", "cmake", "make"], default="list")
    s.add_argument("--absolute", action="store_true", help="full paths")
    s = cmd("export", cmd_export, "the configuration in another format")
    s.add_argument("format", choices=["json", "cmake", "make", "env", "header"])
    s.add_argument("-o", "--output", help="file (default: stdout)")
    s.add_argument("--build-dir", help="a build folder to take sizes and the layout from (default: OUTPUT_DIR/<board>)")
    cmd("toolchains", cmd_toolchains, "which compilers and SDKs were found", True)
    cmd("sizes", cmd_sizes, "re-measure what each option costs (minutes)")
    cmd("docs", cmd_docs, "regenerate docs/OPTIONS.md")
    cmd("site", cmd_site, "write the docs site's generated pages").add_argument("dir")
    return p


def main(argv=None) -> int:
    p = parser()
    a = p.parse_args(argv)
    if not getattr(a, "fn", None):
        a.fn = cmd_menuconfig
    try:
        db = Db()
        for w in db.warnings:
            print(f"warning: Kconfig: {w}", file=sys.stderr)
        a.fn(a, db)
    except Fail as e:
        print(f"mu: {e}", file=sys.stderr)
        return 1
    except (KeyError, ValueError) as e:
        print(f"mu: {str(e).strip(chr(39) + chr(34))}", file=sys.stderr)
        return 1
    except SystemExit as e:
        return int(e.code or 0) if isinstance(e.code, int) else 1
    except KeyboardInterrupt:
        return 130
    return 0
