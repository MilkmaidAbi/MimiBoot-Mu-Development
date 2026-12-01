"""The Kconfig tree, read with kconfiglib, as MuConfigurator sees it.

Kconfig mixes two kinds of symbols, and the tools treat them differently:

  platform symbols  what the board decides: the board entries (BOARD_x), the
                    SoC symbols they select (SOC_x, SOC_SERIES_x) and what those
                    select (ARCH_x, KERNEL_x, BUILD_x). They have no prompt
                    (board entries aside) and nobody sets them by hand.
  options           everything with a prompt: what a user configures.

An option's dependency is split the same way. The top-level `&&` terms that
use only platform symbols say whether the option exists for the board at all
(`applies`); the rest are its real dependencies (`depends`), the ones the
configurator explains ("needs SHELL").
"""
from __future__ import annotations

import os
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "kconfig"))
import kconfiglib  # noqa: E402  (vendored in tools/kconfig, ISC licence)
from kconfiglib import AND, OR, NOT, BOOL, INT, HEX, STRING, MENU, COMMENT, Symbol, Choice, expr_items, \
    expr_value  # noqa: E402

KIND = {BOOL: "bool", INT: "int", HEX: "int", STRING: "string"}


def load(root: Path = ROOT) -> kconfiglib.Kconfig:
    """parse the tree; a UTF-8 BOM (Windows editors) is fine"""
    old = os.environ.get("srctree")
    os.environ["srctree"] = str(root)
    try:
        return kconfiglib.Kconfig(str(root / "Kconfig"), warn_to_stderr=False, encoding="utf-8-sig")
    finally:
        if old is None:
            os.environ.pop("srctree", None)
        else:
            os.environ["srctree"] = old


def conjuncts(e) -> list:
    """the top-level && terms of an expression"""
    if isinstance(e, tuple) and e[0] == AND:
        return conjuncts(e[1]) + conjuncts(e[2])
    return [e]


def help_text(node) -> str:
    """Kconfig help as the tools show it: one line per paragraph"""
    h = getattr(node, "help", None) or ""
    paras, cur = [], []
    for line in h.splitlines():
        if line.strip():
            cur.append(line.strip())
        elif cur:
            paras.append(" ".join(cur))
            cur = []
    if cur:
        paras.append(" ".join(cur))
    return "\n".join(paras)


class Tree:
    """one parsed Kconfig tree plus what the tools need to know about it"""

    def __init__(self, root: Path = ROOT):
        self.root = root
        self.k = load(root)
        self.board_choice = self.k.named_choices["BOARD_SELECT"]
        self.board_syms = {s.name for s in self.board_choice.syms}
        self.platform = {s.name for s in self.k.unique_defined_syms
                         if not any(n.prompt for n in s.nodes)} | self.board_syms
        self.platform |= {"y", "n", "m"}
        # choice members -> (choice name, value text): a member's prompt is its value
        self.member = {}
        for c in self.k.unique_choices:
            if c is self.board_choice:
                continue
            for s in c.syms:
                self.member[s.name] = (c.name, s.nodes[0].prompt[0])

    # ---- dependencies ----
    def is_platform(self, e) -> bool:
        return all((i.name in self.platform) if isinstance(i, Symbol) else False for i in expr_items(e))

    def split(self, e) -> tuple[list, list]:
        """(platform terms, user terms) of a dependency"""
        plat, user = [], []
        for c in conjuncts(e):
            if c is self.k.y:
                continue
            (plat if self.is_platform(c) else user).append(c)
        return plat, user

    def render(self, e) -> str:
        """a user dependency term in the configurator's words: SHELL, LAYOUT=ab+golden, LAYOUT!=single, A|B"""
        if isinstance(e, Symbol):
            if e.name in self.member:
                c, v = self.member[e.name]
                return f"{c}={v}"
            return e.name
        if isinstance(e, Choice):
            return e.name
        if e[0] == NOT:
            inner = e[1]
            if isinstance(inner, Symbol) and inner.name in self.member:
                c, v = self.member[inner.name]
                return f"{c}!={v}"
            return "!" + self.render(inner)
        if e[0] == OR:
            return self.render(e[1]) + "|" + self.render(e[2])
        if e[0] == AND:
            return self.render(e[1]) + "," + self.render(e[2])
        return kconfiglib.expr_str(e)

    # ---- the menu tree ----
    def top_menus(self):
        """the top-level `menu` nodes, in order"""
        n = self.k.top_node.list
        while n:
            if n.item == MENU:
                yield n
            n = n.next

    def walk(self, node):
        """every node below one, depth first"""
        n = node.list
        while n:
            yield n
            if n.list:
                yield from self.walk(n)
            n = n.next

    @staticmethod
    def eval(e) -> int:
        return expr_value(e)
