#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Every view scrolls the same distance a notch of the wheel
(docs/visual-coherence.md §6.13), in the QML of the shell, Settings, Files,
the polkit prompt, Vela.Controls and the toolkit examples:

1. Every Flickable, ListView, GridView, TableView and TreeView holds a
   WheelScroll. The default animation can lose notches mid-scroll.
2. No `pixelDelta`: on Wayland the wheel has one too, so it doesn't tell a
   touchpad from a mouse. WheelScroll knows which it was.
3. WheelScroll needs the actual Flickable. Don't wrap it in a ScrollView.

A reported line passes with a comment on it, or on the line above, saying why:
`// scroll: the wheel is the volume's here`. Any other report fails."""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path
from typing import NamedTuple

ROOT = Path(__file__).resolve().parents[1]
DIRECTORIES = ("shell/qml", "settings/qml", "explorer/qml", "polkit/prompt/qml", "common/controls",
               "common/bluetooth/qml", "toolkit/gallery", "toolkit/example")
VIEWS = ("Flickable", "ListView", "GridView", "TableView", "TreeView")
UNCOVERED = ("ScrollView",)
EXEMPT = re.compile(r"//\s*scroll:\s*\S")
OPENING = re.compile(r"([A-Z]\w*)\s*$")
STRING = re.compile(r'"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'|`(?:[^`\\]|\\.)*`')
COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.DOTALL)


class Report(NamedTuple):
    path: str
    line: int
    rule: str

    def __str__(self) -> str:
        return f"{self.path}:{self.line}: {self.rule}"


def blank(match: re.Match[str]) -> str:
    """The same length and lines, without what the text says."""
    return re.sub(r"[^\n]", " ", match[0])


def code_of(text: str) -> str:
    """The text without comments and strings, whichever starts first."""
    either = re.compile(f"{STRING.pattern}|{COMMENT.pattern}", re.DOTALL)
    return either.sub(blank, text)


def check_file(path: Path, relative: str) -> list[Report]:
    text = path.read_text(encoding="utf-8")
    lines = text.splitlines()
    code = code_of(text)
    reports = []

    def report(offset: int, rule: str) -> None:
        line = code.count("\n", 0, offset)
        if not (EXEMPT.search(lines[line]) or (line > 0 and EXEMPT.search(lines[line - 1]))):
            reports.append(Report(relative, line + 1, rule))

    # Every open brace: its object's type ("" for a function's or a
    # binding's), where the type is, and whether a WheelScroll is its child.
    stack: list[tuple[str, int, list[bool]]] = []
    for brace in re.finditer(r"[{}]", code):
        if brace[0] == "{":
            opening = OPENING.search(code, max(0, brace.start() - 200), brace.start())
            kind, start = (opening[1], opening.start(1)) if opening else ("", brace.start())
            if kind == "WheelScroll" and stack:
                stack[-1][2][0] = True
            if kind in UNCOVERED:
                report(start, f"{kind}: WheelScroll doesn't cover it")
            stack.append((kind, start, [False]))
        elif stack:
            kind, start, scrolls = stack.pop()
            if kind in VIEWS and not scrolls[0]:
                report(start, f"{kind} without a WheelScroll")
    for use in re.finditer(r"\bpixelDelta\b", code):
        report(use.start(), "pixelDelta, which a mouse's wheel has too")
    return sorted(reports, key=lambda r: r.line)


def check(root: Path = ROOT) -> list[Report]:
    reports = []
    for directory in DIRECTORIES:
        for path in sorted((root / directory).rglob("*.qml")):
            reports += check_file(path, str(path.relative_to(root)))
    return reports


def main(root: Path = ROOT) -> int:
    reports = check(root)
    for report in reports:
        print(report)
    print(f"QML scrolling: {len(reports) or 'nothing'} to report.")
    return 1 if reports else 0


if __name__ == "__main__":
    argparse.ArgumentParser(description=__doc__.split("\n\n")[0]).parse_args()
    sys.exit(main())
