"""Slyvixen configuration model: options, boards, SoCs, .config files.

Where things come from:
  options, defaults, dependencies   the Kconfig tree (Kconfig files next to the code), via kconf.py
  chips and their families          soc/<vendor>/<series>/<family>.toml
  boards                            boards/<vendor>/<board>/ (Kconfig.board names the SoC, board.toml the wiring)
  presets                           configs/<name>.config (Kconfig fragments)

A Config holds one value per option that exists for its board, in the
configurator's words (bools, ints, strings, and a choice's value as text:
LAYOUT = "ab+golden"). Kconfig works out the rest: defaults for the board,
which options apply, which dependencies hold.

No UI here: the TUI (tui.py) and the CLI drive this.
"""
from __future__ import annotations

import os
import re
import tomllib
from dataclasses import dataclass, field
from pathlib import Path

from . import kconf

ROOT = kconf.ROOT
SIZE_RE = re.compile(r"^\s*(\d+)\s*([KM]?)\s*$", re.I)

# Options MuConfigurator itself consumes (paths, layout inputs, where to build):
# they never become C macros.
TOOL_ONLY = {"LAYOUT", "AUX_SLOTS", "KEYS", "REVOKE_KEYS", "ENC_KEY", "UNLOCK_KEYS", "BOOT_SIZE", "STAGE1_SIZE",
             "STAGE1_VERSION", "STAGE1_SECURITY", "S1_KEYS", "STAGE1_SIGN_KEY", "OUTPUT_DIR", "EXPORT_SOURCE",
             "DATA_SIZE"}

# The top-level menus: Kconfig menus have no ids or help text, so they live here
# (a menu not listed gets an id from its title and no help).
MENUS = {
    "Slots and updates": ("slots", "How many images the board holds and what happens when a new one arrives: A/B "
                          "pairs, a golden recovery image, trial boots that must be confirmed, rollback, the "
                          "crash-loop guard."),
    "Image formats": ("formats", "What a slot may contain: MimiBoot's own images, Zephyr / MCUboot images, plain "
                      "firmware binaries, images that run from RAM."),
    "Checks and security": ("security", "What the bootloader checks before it starts an image: the payload hash "
                            "(every boot, once, or never), Ed25519 signatures, the trusted keys."),
    "Console, menu and upload": ("console", "The text console on USB (RP) or a UART: boot menu, command line, "
                                 "diagnostic commands, image upload with mbtool, the boot config file."),
    "Handoff and OS hooks": ("os", "What the started image gets from the bootloader and how a running OS can talk "
                             "back: the handoff block, reboot requests, wiping the bootloader's RAM before the "
                             "handover."),
    "Board hardware": ("hw", "Console speed and whether the bootloader uses the board's LED and button."),
    "Bootloader region": ("layout", "How much flash the bootloader keeps for itself; the slots start after it. "
                          "`Show the flash map` on the home screen shows the result."),
    "AVR bootloader (Lite core)": ("lite", "The small AVR core: STK500 uploads (Arduino IDE / avrdude), an app "
                                   "check, app requests, trial boots, a flash-write service, staged updates."),
    "Build output": ("output", "Where `Build` puts the results, and whether to also export a self-contained "
                     "source tree you can build without MuConfigurator."),
}
PLATFORM_CORE = {"KERNEL_FULL": "komorebi", "KERNEL_MICRO": "lite"}
PLATFORM_BUILD = {"BUILD_MCU": "mcu", "BUILD_PICO": "pico", "BUILD_AVR": "avr", "BUILD_GENERIC": "generic"}
PLATFORM_VENDOR = {"SOC_STM32": "stm32", "SOC_NRF": "nrf", "SOC_SAMD": "samd"}


def read_enc_key(path) -> bytes:
    """An X25519 device key file: 64 hex digits (# comments allowed), or 32 raw bytes"""
    raw = Path(path).read_bytes()
    if len(raw) == 32:
        return raw
    try:
        text = "".join(line.split("#")[0] for line in raw.decode("ascii").splitlines()).strip()
        key = bytes.fromhex(text)
    except (UnicodeDecodeError, ValueError):
        raise ValueError(f"{path}: not 64 hex digits")
    if len(key) != 32:
        raise ValueError(f"{path}: an X25519 key is 32 bytes, this is {len(key)}")
    return key


def parse_size(v) -> int:
    """'64K' -> 65536, '1M' -> 1048576, 4096 -> 4096"""
    if isinstance(v, int):
        return v
    m = SIZE_RE.match(str(v))
    if not m:
        raise ValueError(f"not a size: {v!r}")
    n, unit = int(m.group(1)), m.group(2).upper()
    return n * {"": 1, "K": 1024, "M": 1 << 20}[unit]


def parse_version_text(s: str) -> int:
    """'1.2.3' -> SLY_VERSION(1, 2, 3) (major/minor 0..255, patch 0..65535)"""
    parts = s.strip().split(".")
    if len(parts) != 3 or not all(p.isdigit() for p in parts):
        raise ValueError(f"'{s}' is not x.y.z")
    a, b, c = (int(p) for p in parts)
    if a > 255 or b > 255 or c > 65535:
        raise ValueError(f"'{s}': major and minor go to 255, patch to 65535")
    return (a << 24) | (b << 16) | c


def parse_sectors(spec: str) -> list[tuple[int, int]]:
    """'4x16K,1x64K' -> [(offset, size), ...]"""
    out, off = [], 0
    for part in spec.split(","):
        count, size = part.lower().split("x")
        size = parse_size(size.upper())
        for _ in range(int(count)):
            out.append((off, size))
            off += size
    return out


def parse_pin(s: str) -> tuple[int, int]:
    """(port, pin): 'C13' / 'PC13' -> (2, 13) (STM32, AVR, SAMD); 'P1.11' -> (1, 11) (nRF)"""
    t = s.strip().upper()
    m = re.fullmatch(r"P(\d)\.(\d{1,2})", t)
    if m:
        port, pin = int(m.group(1)), int(m.group(2))
        if pin > 31:
            raise ValueError(f"nRF pins are P<port>.<0..31>, not {s!r}")
        return port, pin
    m = re.fullmatch(r"P?([A-K])(\d{1,2})", t)
    if not m:
        raise ValueError(f"pin must look like A9 / PC13 (or P0.06 on nRF), not {s!r}")
    return ord(m.group(1)) - ord("A"), int(m.group(2))


def _norm(v: str) -> str:
    return re.sub(r"[^a-z0-9]", "", str(v).lower())


@dataclass
class Option:
    id: str
    kind: str
    default: object
    title: str
    menu: str
    macro: str = ""
    cores: list = field(default_factory=lambda: ["komorebi", "lite"])
    builds: list | None = None
    vendors: list | None = None
    default_for: dict = field(default_factory=dict)
    depends: list = field(default_factory=list)
    range: list | None = None
    choices: list | None = None
    help: str = ""
    # Kconfig side
    item: object = None             # the kconfiglib Symbol or Choice
    platform: list = field(default_factory=list)       # terms that say whether it exists for a board
    dep_terms: list = field(default_factory=list)      # its dependencies, parallel to `depends`
    members: dict = field(default_factory=dict)        # choice: value text -> member Symbol


@dataclass
class Menu:
    id: str
    title: str
    help: str = ""


@dataclass
class Preset:
    id: str
    title: str
    help: str = ""
    cores: list = field(default_factory=lambda: ["komorebi", "lite"])
    values: dict = field(default_factory=dict)
    path: str = ""


STATUS_TEXT = {"hardware": "ran on a real board", "emulator": "booted in an emulator (QEMU / simavr)",
               "built": "compiles and fits; never run", "host": "logic host-tested only"}


@dataclass
class Target:
    """A board, merged with its chip and family."""
    name: str
    board: dict
    chip_name: str
    chip: dict
    family_name: str
    family: dict

    def get(self, key, default=None):
        for d in (self.board, self.chip, self.family):
            if key in d:
                return d[key]
        return default

    @property
    def maker(self) -> str:
        return self.get("maker", "other")

    @property
    def category(self) -> str:
        return self.board.get("category", "Other boards")

    @property
    def dir(self) -> str:
        """the board module, relative to the tree: boards/<vendor>/<board>"""
        return self.board.get("dir", "")

    def facts(self) -> list[tuple[str, str]]:
        """(label, text) rows describing the board, for the picker's details pane"""
        rows = [("chip", f"{self.chip_name} ({self.get('cpu') or self.get('mcu') or self.get('platform') or '?'})")]
        if self.get("flash"):
            ram = self.get("ram")
            rows.append(("memory", f"{self.board.get('flash', self.get('flash'))} flash" + (f", {ram} RAM" if ram else "")))
        core = {"komorebi": "full (slots, checks, console, OS hooks)", "lite": "Lite (small AVR core, STK500 uploads)"}
        rows.append(("core", core.get(self.core, self.core)))
        if self.build == "mcu":
            if self.get("vendor") == "samd":
                rows.append(("console", f"SERCOM{self.get('sercom')} UART, TX {self.get('tx')} RX {self.get('rx')}"))
            elif self.get("vendor") == "stm32":
                rows.append(("console", f"{self.get('uart', '').upper()}, TX {self.get('tx')} RX {self.get('rx')}"))
            else:
                rows.append(("console", f"UART, TX {self.get('tx')} RX {self.get('rx')}"))
        elif self.build == "pico":
            rows.append(("console", "USB (CDC serial)"))
        elif self.build == "generic":
            rows.append(("console", self.board.get("console", "(see the board's files)")))
        else:
            rows.append(("console", f"UART0 at {self.get('baud', 115200)} baud, {self.get('f_cpu', 16000000) // 1000000} MHz"))
        io = []
        if self.board.get("led"):
            io.append(f"LED {self.board['led']}")
        if self.board.get("button"):
            io.append(f"button {self.board['button']}")
        if io:
            rows.append(("pins", ", ".join(io)))
        rows.append(("tested", f"{self.status}: {STATUS_TEXT.get(self.status, '')}"))
        rows.append(("module", self.dir))
        return rows

    @property
    def core(self) -> str:
        return self.get("core")

    @property
    def build(self) -> str:
        return self.get("build")

    @property
    def title(self) -> str:
        return self.board.get("title", self.name)

    @property
    def status(self) -> str:
        return self.board.get("status", "built")


class Db:
    """everything there is to configure: the Kconfig tree, the SoCs, the boards, the presets"""

    def __init__(self, root: Path = ROOT):
        self.root = root
        self.kc = kconf.Tree(root)          # the Kconfig tree
        k = self.kc.k
        self.warnings = list(k.warnings)
        self._load_socs()
        self._load_boards()
        self._load_options()
        self._load_presets()
        self._active = None                 # (board, values) the Kconfig tree holds now
        self._check()
        for name, b in self.boards.items():  # the console speed a board suggests, for the picker
            if self.target(name).build == "avr":
                cfg = Config(self, name)
                b["baud"] = cfg.default(self.options["BAUD"])

    # ---- loading ----
    def _load_socs(self):
        self.families, self.chips = {}, {}
        self.chip_sym = {}                  # SOC_STM32F103C8 -> stm32f103c8
        for p in sorted((self.root / "soc").rglob("*.toml")):
            if p.name == "makers.toml":
                continue
            d = tomllib.loads(p.read_text(encoding="utf-8-sig"))
            fam = d.get("family")
            if fam is not None:
                if p.stem in self.families:
                    raise ValueError(f"family {p.stem} defined twice ({p})")
                self.families[p.stem] = fam
            for name, c in d.get("chip", {}).items():
                if name in self.chips:
                    raise ValueError(f"chip {name} defined twice ({p})")
                c = dict(c)
                if fam is not None:
                    c["family"] = p.stem
                c["file"] = str(p.relative_to(self.root).as_posix())
                self.chips[name] = c
                self.chip_sym["SOC_" + re.sub(r"[^A-Za-z0-9]", "_", name).upper()] = name
        self.makers = tomllib.loads((self.root / "soc/makers.toml").read_text(encoding="utf-8-sig")).get("maker", {})

    def _load_boards(self):
        self.boards, self.board_sym = {}, {}
        tree = self.kc
        for s in sorted(tree.board_choice.syms, key=lambda s: Path(s.nodes[0].filename).parent.name):
            node = s.nodes[0]
            d = Path(node.filename).parent
            d = d if d.is_absolute() else self.root / d
            name = d.name
            socs = [sel.name for sel, _ in s.selects if sel.name in self.chip_sym]
            if len(socs) != 1:
                raise ValueError(f"{node.filename}: a board selects exactly one SoC (SOC_x), this one {socs or 'none'}")
            toml = d / "board.toml"
            b = tomllib.loads(toml.read_text(encoding="utf-8-sig")) if toml.exists() else {}
            b.update(chip=self.chip_sym[socs[0]], title=node.prompt[0], dir=d.relative_to(self.root).as_posix(),
                     symbol=s.name)
            if name in self.boards:
                raise ValueError(f"board {name} defined twice ({self.boards[name]['dir']}, {b['dir']})")
            self.boards[name] = b
            self.board_sym[s.name] = name

    def _load_options(self):
        tree = self.kc
        self.menu_defs, self.options = {}, {}
        for mnode in tree.top_menus():
            title = mnode.prompt[0]
            mid, mhelp = MENUS.get(title, (re.sub(r"[^a-z0-9]+", "-", title.lower()).strip("-"), ""))
            self.menu_defs[mid] = Menu(mid, title, mhelp)
            for n in tree.walk(mnode):
                item = n.item
                if not n.prompt or item in (kconf.MENU, kconf.COMMENT):
                    continue
                if isinstance(item, kconf.Symbol) and (item.name in tree.member or item.choice):
                    continue                    # a choice's members belong to the choice
                o = self._option(item, n, mid)
                if o.id in self.options:
                    raise ValueError(f"option {o.id} has two prompts ({n.filename}:{n.linenr})")
                self.options[o.id] = o
        self.menus = [(m.id, m.title) for m in self.menu_defs.values()]

    def _option(self, item, node, mid) -> Option:
        tree = self.kc
        plat, user = tree.split(node.dep)
        names = {i.name for t in plat for i in kconf.expr_items(t) if isinstance(i, kconf.Symbol)}
        cores = [c for s, c in PLATFORM_CORE.items() if s in names] or ["komorebi", "lite"]
        builds = [b for s, b in PLATFORM_BUILD.items() if s in names] or None
        vendors = [v for s, v in PLATFORM_VENDOR.items() if s in names] or None
        o = Option(id=item.name, kind="", default=None, title=node.prompt[0], menu=mid,
                   macro="" if item.name in TOOL_ONLY else "CONFIG_" + item.name, cores=cores, builds=builds,
                   vendors=vendors, depends=[tree.render(t) for t in user], help=kconf.help_text(node),
                   item=item, platform=plat, dep_terms=user)
        if isinstance(item, kconf.Choice):
            o.kind = "choice"
            o.members = {s.nodes[0].prompt[0]: s for s in item.syms}
            o.choices = list(o.members)
            values = {s.name: v for v, s in o.members.items()}
            dfl = [(values[d.name], c) for d, c in node.defaults]
        else:
            o.kind = kconf.KIND[item.type]
            if item.ranges:
                lo, hi, _ = item.ranges[0]
                o.range = [int(lo.name, 0), int(hi.name, 0)]
            dfl = [(self._const(o.kind, v), c) for v, c in node.defaults]
        # the plain default, and the ones a build kind changes (for the docs)
        for v, c in dfl:
            plat_c, _ = tree.split(c)
            builds_c = {i.name for t in plat_c for i in kconf.expr_items(t)} & set(PLATFORM_BUILD)
            if builds_c - names:
                for b in builds_c - names:
                    o.default_for[PLATFORM_BUILD[b]] = v
            else:
                o.default = v
                break
        if o.default is None:
            o.default = {"bool": False, "int": 0, "string": "", "choice": o.choices[0] if o.choices else ""}[o.kind]
        return o

    @staticmethod
    def _const(kind, sym):
        if kind == "bool":
            return sym.tri_value == 2
        if kind == "int":
            return int(sym.name, 0)
        return sym.str_value if sym.is_constant else sym.name

    def _load_presets(self):
        self.presets = {}
        found = []
        for p in sorted((self.root / "configs").glob("*.config")):
            meta, body = {}, []
            for line in p.read_text(encoding="utf-8-sig").splitlines():
                m = re.match(r"#\s*(title|help|requires|order):\s?(.*)$", line)
                if m:
                    meta[m.group(1)] = (meta.get(m.group(1), "") + " " + m.group(2)).strip()
                else:
                    body.append(line)
            values = {}
            for k, v in parse_lines(self, "\n".join(body))[1].items():
                values[k] = Config.coerce(self.options[k], v)
            cores = [PLATFORM_CORE[s] for s in meta.get("requires", "").split() if s in PLATFORM_CORE]
            pr = Preset(p.stem, meta.get("title", p.stem), meta.get("help", ""), cores or ["komorebi", "lite"],
                        values, str(p.relative_to(self.root).as_posix()))
            found.append((int(meta.get("order", 100)), p.stem, pr))
        for _, _, pr in sorted(found):
            self.presets[pr.id] = pr

    def _check(self):
        for p in self.presets.values():
            for k, v in p.values.items():
                o = self.options.get(k)
                if not o:
                    raise ValueError(f"preset {p.id}: unknown option {k}")
                Config.coerce(o, v)
        for name, b in self.boards.items():
            if b["chip"] not in self.chips:
                raise ValueError(f"board {name}: unknown chip {b['chip']}")
            t = self.target(name)
            for key in ("core", "build"):
                if not t.get(key):
                    raise ValueError(f"board {name}: its SoC data ({self.chips[t.chip_name]['file']}) has no {key}")

    # ---- the Kconfig tree's state ----
    def sync(self, board: str, values: dict):
        """make the Kconfig tree hold this board and these values"""
        if self._active is not None and self._active[0] == board and self._active[1] == values:
            return
        k = self.kc.k
        k.unset_values()
        k.syms[self.boards[board]["symbol"]].set_value(2)
        for oid, v in values.items():
            o = self.options.get(oid)
            if o is None:
                continue
            if o.kind == "choice":
                m = o.members.get(v)
                if m is not None:
                    m.set_value(2)
            elif o.kind == "bool":
                o.item.set_value(2 if v else 0)
            else:
                o.item.set_value(str(v))
        self._active = (board, dict(values))

    # ---- lookups ----
    def maker_title(self, mid: str) -> str:
        return self.makers.get(mid, {}).get("title", mid)

    def tree(self) -> dict:
        """{maker id: {category: [board, ...]}}: makers in soc/makers.toml order, its categories in their order"""
        out = {m: {} for m in self.makers}
        for name in self.boards:
            t = self.target(name)
            out.setdefault(t.maker, {}).setdefault(t.category, []).append(name)

        def order(m, cats):
            pref = self.makers.get(m, {}).get("categories", [])
            return dict(sorted(cats.items(), key=lambda kv: pref.index(kv[0]) if kv[0] in pref else len(pref)))
        return {m: order(m, cats) for m, cats in out.items() if cats}

    def target(self, board: str) -> Target:
        if board not in self.boards:
            raise KeyError(f"unknown board {board!r} (mu boards)")
        b = self.boards[board]
        c = self.chips[b["chip"]]
        fam = c.get("family", "")
        return Target(board, b, b["chip"], c, fam, self.families.get(fam, {}))

    def board_named(self, text: str) -> str:
        """a board from its name or its Kconfig symbol (uno, BOARD_UNO, CONFIG_BOARD_UNO)"""
        s = text.strip().removeprefix("CONFIG_")
        if s in self.board_sym:
            return self.board_sym[s]
        if s in self.boards:
            return s
        low = {n.lower(): n for n in self.boards}
        if s.lower() in low:
            return low[s.lower()]
        raise KeyError(f"unknown board {text!r} (mu boards)")


def _unquote(v: str) -> str:
    v = v.strip()
    if len(v) >= 2 and v[0] == v[-1] == '"':
        return re.sub(r'\\(.)', r"\1", v[1:-1])
    return v


def parse_lines(db: Db, text: str) -> tuple[str | None, dict, list[str]]:
    """(board, {option: value}, notes) from .config text. Kconfig syntax (CONFIG_X=..., `# CONFIG_X is not set`,
    a choice as its member: CONFIG_LAYOUT_AB=y) and MimiBoot-Mu's (MU_X=..., MU_BOARD="uno") are both read."""
    board, vals, notes = None, {}, []
    members = {}
    for o in db.options.values():
        for v, s in o.members.items():
            members[s.name] = (o.id, v)
    for raw in text.splitlines():
        line = raw.strip()
        m = re.fullmatch(r"# (CONFIG|MU)_(\w+) is not set", line)
        if m:
            k = m.group(2)
            if k in db.options and db.options[k].kind == "bool":
                vals[k] = False
            continue
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        k, v = k.strip(), v.strip()
        if k in ("MU_BOARD", "CONFIG_BOARD"):
            board = board or db.board_named(_unquote(v))
            continue
        name = k.removeprefix("CONFIG_") if k.startswith("CONFIG_") else k.removeprefix("MU_") if k.startswith("MU_") else None
        if name is None:
            notes.append(f"ignored: {line}")
            continue
        if name in db.board_sym:
            if v == "y":
                board = board or db.board_sym[name]
            continue
        if name in members:
            if v == "y":
                cid, val = members[name]
                vals[cid] = val
            continue
        if name in db.options:
            vals[name] = _unquote(v)
        elif name not in db.kc.platform:
            notes.append(f"unknown option {name} (ignored)")
    return board, vals, notes


class Config:
    """Option values for one board. Values for options that don't apply to the
    board's kernel/build are never stored; unmet dependencies switch an option off."""

    def __init__(self, db: Db, board: str, values: dict | None = None):
        self.db, self.board = db, board
        self.t = db.target(board)
        self.values: dict[str, object] = {}
        self.preset_kept: list[str] = []        # what the last preset left off (too big for the chip)
        self.notes: list[str] = []              # from parse(): lines it didn't use
        for o in self.options():
            self.values[o.id] = self.default(o)
        for k, v in (values or {}).items():
            if k in self.values:
                self.set(k, v)

    def _sync(self):
        self.db.sync(self.board, self.values)

    # ---- which options exist for this board ----
    def applies(self, o: Option) -> bool:
        self._sync()
        return all(kconf.expr_value(t) for t in o.platform)

    def options(self, menu: str | None = None) -> list[Option]:
        return [o for o in self.db.options.values() if (menu is None or o.menu == menu) and self.applies(o)]

    def menus(self) -> list[tuple[str, str]]:
        return [(m, title) for m, title in self.db.menus if self.options(m)]

    def locked(self, oid: str):
        """the value the board's SoC fixes for this option (Kconfig `select`), or None"""
        o = self.db.options.get(oid)
        if o is None or o.kind != "bool":
            return None
        self._sync()
        return True if kconf.expr_value(o.item.rev_dep) else None

    def default(self, o: Option):
        """what the option is when nobody set it: the first Kconfig default whose board conditions hold
        (board and SoC Kconfig.defconfig files come first), whatever its dependencies say"""
        if self.locked(o.id) is not None:
            return self.locked(o.id)
        self._sync()
        tree = self.db.kc
        if o.kind == "choice":
            for d, c in o.item.defaults:
                if all(kconf.expr_value(t) for t in tree.split(c)[0]):
                    return next(v for v, s in o.members.items() if s is d)
            return o.choices[0]
        for v, c in o.item.defaults:
            if all(kconf.expr_value(t) for t in tree.split(c)[0]):
                return Db._const(o.kind, v)
        return {"bool": False, "int": 0, "string": ""}[o.kind]

    # ---- dependencies ----
    def dep_ok(self, dep: str) -> bool:
        """one of an option's `depends` entries, as text (LAYOUT!=single, SIGNATURES|LMS)"""
        for o in self.db.options.values():
            if dep in o.depends:
                self._sync()
                return bool(kconf.expr_value(o.dep_terms[o.depends.index(dep)]))
        raise KeyError(dep)

    def enabled(self, oid: str) -> bool:
        """selectable: applies to this board and every dependency holds"""
        o = self.db.options.get(oid)
        if not o or not self.applies(o):
            return False
        return all(kconf.expr_value(t) for t in o.dep_terms)

    def effective(self, oid: str):
        """what the build sees: an option whose dependencies fail is off (bool) / its default"""
        o = self.db.options[oid]
        if not self.applies(o):
            return None
        if not self.enabled(oid):
            return False if o.kind == "bool" else self.default(o)
        return self.values[oid]

    # ---- editing ----
    def set(self, oid: str, value):
        o = self.db.options.get(oid)
        if o is None or not self.applies(o):
            raise KeyError(f"{oid} is not an option for {self.board} ({self.t.core}/{self.t.build})")
        v = self.coerce(o, value)
        fixed = self.locked(oid)
        if fixed is not None and v != fixed:
            raise ValueError(f"{oid} is fixed to {'y' if fixed is True else fixed} on {self.board} "
                             f"({self.t.chip_name} selects it)")
        self.values[oid] = v

    def apply_preset(self, pid: str) -> list[str]:
        """every option back to its default, then the preset's values; returns what was set"""
        p = self.db.presets[pid]
        if self.t.core not in p.cores:
            raise KeyError(f"preset {pid} isn't for the {self.t.core} core")
        for o in self.options():
            self.values[o.id] = self.default(o)
        done, self.preset_kept = [], []
        for k, v in p.values.items():
            if k not in self.values or self.locked(k) is not None:
                continue
            if v is True or v == "y":
                if self.trimmed(k):
                    self.preset_kept.append(k)      # the chip turns it off to fit: a preset doesn't override that
                    continue
            self.set(k, v)
            done.append(k)
        return done

    def trimmed(self, oid: str) -> bool:
        """switched off by a board or SoC Kconfig.defconfig (small parts, to fit)"""
        o = self.db.options.get(oid)
        if o is None or o.kind != "bool":
            return False
        self._sync()
        for node in o.item.nodes:
            if not node.filename.endswith("Kconfig.defconfig"):
                continue
            for v, c in node.defaults:
                if v.tri_value == 0 and all(kconf.expr_value(t) for t in self.db.kc.split(c)[0]):
                    return True
        return False

    def presets(self) -> list[Preset]:
        return [p for p in self.db.presets.values() if self.t.core in p.cores]

    def output_dir(self) -> Path:
        """where `build` writes: OUTPUT_DIR/<board> (default ~/MimiBoot/<board>)"""
        raw = str(self.effective("OUTPUT_DIR") or "").strip().strip('"').strip("'").strip() or "~/MimiBoot"
        return Path(os.path.expandvars(os.path.expanduser(raw))) / self.board

    @staticmethod
    def coerce(o: Option, value):
        if o.kind == "bool":
            if isinstance(value, bool):
                return value
            s = str(value).strip().lower()
            if s in ("y", "yes", "1", "true", "on"):
                return True
            if s in ("n", "no", "0", "false", "off", ""):
                return False
            raise ValueError(f"{o.id}: expected y/n, got {value!r}")
        if o.kind == "int":
            v = int(str(value), 0)
            lo, hi = o.range or (-(1 << 31), 1 << 31)
            if not lo <= v <= hi:
                raise ValueError(f"{o.id}: {v} is outside {lo}..{hi}")
            return v
        if o.kind == "choice":
            v = str(value)
            if v in o.choices:
                return v
            # LAYOUT_AB_GOLDEN, ab_golden, AB+GOLDEN all mean ab+golden
            want = _norm(v.removeprefix("CONFIG_").removeprefix(o.id + "_") if v.upper().startswith(
                (o.id + "_", "CONFIG_" + o.id + "_")) else v)
            for c in o.choices:
                if _norm(c) == want:
                    return c
            raise ValueError(f"{o.id}: one of {', '.join(o.choices)}")
        s = str(value).strip()
        if len(s) >= 2 and s[0] == s[-1] and s[0] in "\"'":
            s = s[1:-1]                     # paths may be typed in quotes
        return s

    def toggle(self, oid: str):
        o = self.db.options[oid]
        if o.kind == "bool":
            self.values[oid] = not self.values[oid]
        elif o.kind == "choice":
            i = o.choices.index(self.values[oid])
            self.values[oid] = o.choices[(i + 1) % len(o.choices)]

    # ---- checks ----
    def problems(self) -> list[tuple[str, str]]:
        """[(level, message)]: 'error' stops a build, 'warn' doesn't"""
        out = []
        e = self.effective
        if self.t.core == "komorebi":
            if str(e("DATA_SIZE") or "0").strip() not in ("", "0"):
                try:
                    if parse_size(str(e("DATA_SIZE")).strip().upper()) >= parse_size(self.t.get("flash")):
                        out.append(("error", "DATA_SIZE is the whole flash: nothing is left for the bootloader and slots"))
                except ValueError:
                    out.append(("error", f"DATA_SIZE: a size like 64K or 1M (or 0), not {e('DATA_SIZE')!r}"))
            if not any(e(k) for k in ("IMG_NATIVE", "IMG_MCUBOOT", "IMG_RAW") if e(k) is not None):
                out.append(("error", "enable at least one image format"))
            if e("REQUIRE_SIGNATURE") and e("BOOT_VERIFY") != "every-boot":
                out.append(("error", "'Refuse unsigned images' needs the image hash on every boot (BOOT_VERIFY=every-boot)"))
            if e("REQUIRE_SIGNATURE") and not e("KEYS"):
                out.append(("error", "'Refuse unsigned images' needs a KEYS file"))
            if e("KEYS"):
                p = Path(str(e("KEYS")))
                if not p.is_absolute():
                    p = Path.cwd() / p
                if not p.exists():
                    out.append(("error", f"KEYS file not found: {p}"))
            if e("LMS"):
                out += self._lms_problems()
            if e("CFG_SIGNED") and not e("KEYS"):
                out.append(("error", "'Only use a signed boot config' needs KEYS"))
            if e("CONSOLE_AUTH") and not e("KEYS"):
                out.append(("error", "'Console commands need a signed unlock' needs KEYS (or UNLOCK_KEYS) to know who may unlock"))
            if e("CONSOLE_AUTH") and e("UNLOCK_KEYS"):
                p = Path(str(e("UNLOCK_KEYS")))
                if not (p if p.is_absolute() else Path.cwd() / p).exists():
                    out.append(("error", f"UNLOCK_KEYS file not found: {p}"))
            if e("CONSOLE_AUTH") and not e("UNLOCK_KEYS"):
                out.append(("warn", "console unlock uses the image signing keys: a separate UNLOCK_KEYS file keeps "
                                    "the image key off the bench"))
            if e("TWO_STAGE"):
                slots = {"single": 1, "ab": 2, "ab+golden": 3}.get(e("LAYOUT") or "ab", 2) + int(e("AUX_SLOTS") or 0)
                if slots + 2 > 6:
                    out.append(("error", "two-stage takes two slots for the stage-1 copies: at most 6 slots in all "
                                         "(fewer AUX_SLOTS)"))
                if not e("IMG_NATIVE"):
                    out.append(("error", "two-stage needs MimiBoot images (IMG_NATIVE): the stage-1 copies are ones"))
                if self.t.build == "mcu" and parse_size(self.t.get("flash")) < 192 * 1024:
                    out.append(("error", "two-stage needs about 100 KB for stage 0 and two stage-1 copies before any "
                                         "app slot: parts with 192 KB of flash or more"))
                if e("REQUIRE_SIGNATURE") and not e("S1_KEYS"):
                    out.append(("error", "two-stage with 'Refuse unsigned images' needs S1_KEYS (the keys stage 0 trusts)"))
                for k in ("S1_KEYS", "STAGE1_SIGN_KEY"):
                    if e(k):
                        p = Path(str(e(k)))
                        if not (p if p.is_absolute() else Path.cwd() / p).exists():
                            out.append(("error", f"{k} file not found: {p}"))
                if e("S1_KEYS") and not e("STAGE1_SIGN_KEY"):
                    out.append(("warn", "stage-1 images are built unsigned (no STAGE1_SIGN_KEY): sign them with "
                                        "mbtool sign --key before stage 0 will start them"))
                if e("S1_KEYS") and e("KEYS") and Path(str(e("S1_KEYS"))).resolve() == Path(str(e("KEYS"))).resolve():
                    out.append(("warn", "S1_KEYS is the KEYS file: an app signing key could then replace the bootloader"))
                try:
                    parse_version_text(str(e("STAGE1_VERSION")))
                except ValueError as ex:
                    out.append(("error", f"STAGE1_VERSION: {ex}"))
            if e("REVOKE_KEYS"):
                p = Path(str(e("REVOKE_KEYS")))
                if not (p if p.is_absolute() else Path.cwd() / p).exists():
                    out.append(("error", f"REVOKE_KEYS file not found: {p}"))
                if not (e("PROTECTED_FLOOR") or e("TWO_STAGE")):
                    out.append(("error", "key revocation is kept in the protected store: needs PROTECTED_FLOOR (nRF) "
                                         "or TWO_STAGE"))
                if not e("REQUIRE_SIGNATURE"):
                    out.append(("warn", "key revocation without 'Refuse unsigned images': an unsigned image boots anyway, "
                                        "so a revoked key protects nothing"))
                if e("KEYS") and Path(str(e("REVOKE_KEYS"))).resolve() == Path(str(e("KEYS"))).resolve():
                    out.append(("warn", "REVOKE_KEYS is the KEYS file: a leaked image key could then revoke the others"))
            if e("ENCRYPTED_IMAGES"):
                if not e("ENC_KEY"):
                    out.append(("error", "encrypted images need the board's decryption key: ENC_KEY "
                                         "(mbtool keygen --type x25519)"))
                else:
                    p = Path(str(e("ENC_KEY")))
                    p = p if p.is_absolute() else Path.cwd() / p
                    if not p.exists():
                        out.append(("error", f"ENC_KEY file not found: {e('ENC_KEY')}"))
                    else:
                        try:
                            read_enc_key(p)
                        except ValueError as ex:
                            out.append(("error", f"ENC_KEY: {ex}"))
                if e("SHELL_DIAG") and not e("CONSOLE_AUTH"):
                    out.append(("error", "encrypted images with the diagnostic commands open to anyone: 'md' would dump a "
                                         "decrypted image (and the key) to whoever has the UART. Turn on CONSOLE_AUTH or "
                                         "turn off SHELL_DIAG"))
                if self.t.get("cpu") == "cortex-m3" and not e("CONSOLE_AUTH"):
                    # UMULL/UMLAL stop early on small operands (Cortex-M3 TRM, instruction timing),
                    # and the field multiply's limbs sit right at that edge
                    out.append(("error", "on a Cortex-M3 the X25519 multiplies take longer or shorter depending on the "
                                         "numbers, so how long an upload's key check takes depends on the board's key: "
                                         "anyone who can send envelopes could measure it. Turn on CONSOLE_AUTH so only "
                                         "someone who unlocked the console can"))
                if not e("DEBUG_LOCK"):
                    out.append(("warn", "the decryption key sits in the bootloader's flash: lock the debug port "
                                        "(DEBUG_LOCK on nRF; read protection from 'mbtool provision' on other chips), "
                                        "or a probe reads it"))
            if e("LAYOUT") == "single" and e("AB_TRIAL"):
                out.append(("warn", "one slot + 'Updates must confirm': an app that never confirms stops booting after "
                                    f"{e('TRIES')} tries (nothing to roll back to)"))
            if e("AB_TRIAL") and (e("IMG_MCUBOOT") or e("IMG_RAW")):
                out.append(("warn", "'Updates must confirm' with Zephyr/raw images: firmware that doesn't call "
                                    "sly_client_confirm() is rolled back after " + str(e("TRIES")) + " boots"))
            if e("IMG_RAW") and e("REQUIRE_SIGNATURE"):
                out.append(("warn", "raw images carry no signature: with 'Refuse unsigned images' they never boot"))
            vendor = self.t.get("vendor")
            mh = self.t.get("mcuboot_hdr", 0x200)
            if self.t.build == "mcu" and e("IMG_MCUBOOT") and mh != 0x200:
                out.append(("warn", f"Zephyr images for this chip need imgtool --header-size 0x{mh:x} and "
                                    f"CONFIG_ROM_START_OFFSET=0x{mh:x} (its vector table needs {mh}-byte alignment)"))
            if vendor in ("stm32", "nrf") and e("TRIAL_WATCHDOG"):
                out.append(("warn", f"the {vendor.upper()} watchdog can't be stopped once started: trial-booted apps must "
                                    "refresh it for as long as they run"))
            if self.t.build == "pico" and e("IMG_RAW") is not None and e("IMG_RAW"):
                out.append(("error", "raw images are for bare Cortex-M MCUs"))
            if self.t.chip_name == "rp2040" and not e("RAM_IMAGES"):
                out.append(("error", "RP2040 can only start RAM images: keep 'RAM images' on"))
        if self.t.core == "lite":
            if e("SPM_API") and parse_size(self.t.get("flash")) > 128 * 1024:
                out.append(("error", "the flash service isn't supported on >128 KB AVRs yet (the call needs EIND)"))
            if not e("STK500") and e("VERIFY") == "none":
                out.append(("warn", "no upload and no check: the bootloader only starts the app (Optiboot without the boot)"))
        return out

    def _lms_problems(self) -> list[tuple[str, str]]:
        """LMS keys: a classical key next to them undoes the point; W8 stage-1 keys cost every boot"""
        from .gen import read_keys_any
        out, e = [], self.effective
        found = False
        for k in ("KEYS", "S1_KEYS"):
            path = e(k) if k == "KEYS" or e("TWO_STAGE") else None
            if not path:
                continue
            p = Path(str(path))
            p = p if p.is_absolute() else Path.cwd() / p
            if not p.exists():
                continue
            try:
                ed, p256, lms = read_keys_any(str(p))
            except ValueError as ex:
                out.append(("error", str(ex)))
                continue
            found = found or bool(lms)
            if lms and (ed or p256):
                out.append(("warn", f"{k} has LMS and classical (Ed25519/P-256) keys: an image signed by either boots, so "
                                    "a quantum computer could still forge one. Keep only the LMS keys to rely on LMS"))
            if k == "S1_KEYS" and any(pub[7] == 4 for pub in lms):
                out.append(("warn", "an S1_KEYS LMS key uses W8: stage 0 checks both stage-1 copies on every boot, "
                                    "~4400 SHA-256 blocks each (a W4 key: ~600)"))
        if not found:
            out.append(("warn", "LMS is on but no KEYS / S1_KEYS file has an LMS key (mbtool keygen --type lms)"))
        return out

    # ---- .config ----
    def dump(self) -> str:
        """the whole configuration, Kconfig syntax: what `mu savedefconfig` trims, what `load` reads"""
        lines = [f"# Slyvixen configuration for {self.board}: {self.t.title}",
                 "# (mu menuconfig / mu set edit it; every option is listed, at its default or not)",
                 f"CONFIG_{self.db.boards[self.board]['symbol']}=y"]
        for o in self.options():
            v = self.values[o.id]
            if o.kind == "bool":
                lines.append(f"CONFIG_{o.id}=y" if v else f"# CONFIG_{o.id} is not set")
            elif o.kind == "int":
                lines.append(f"CONFIG_{o.id}={v}")
            elif o.kind == "choice":
                for val, s in o.members.items():
                    lines.append(f"CONFIG_{s.name}=y" if val == v else f"# CONFIG_{s.name} is not set")
            else:
                esc = str(v).replace("\\", "\\\\").replace('"', '\\"')
                lines.append(f'CONFIG_{o.id}="{esc}"')
        return "\n".join(lines) + "\n"

    @classmethod
    def parse(cls, db: Db, text: str, board: str | None = None) -> "Config":
        b, vals, notes = parse_lines(db, text)
        b = board or b
        if not b:
            raise ValueError("no board in the config (CONFIG_BOARD_<NAME>=y; `mu boards` lists them)")
        cfg = cls(db, b)
        cfg.notes = notes
        for k, v in vals.items():
            if k not in cfg.values:
                cfg.notes.append(f"{k} isn't an option for {b} (ignored)")
            elif cfg.locked(k) is None:
                cfg.set(k, v)
        return cfg

    def save(self, path: Path):
        path.write_text(self.dump(), encoding="utf-8", newline="\n")

    @classmethod
    def load(cls, db: Db, path: Path) -> "Config":
        return cls.parse(db, path.read_text(encoding="utf-8-sig"))
