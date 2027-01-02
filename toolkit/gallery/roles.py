# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Print the Theme reference as Markdown using this checkout's gallery."""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[2]
THEME = ROOT / "common/controls/Theme.qml"
DECLARATION = re.compile(r'\s*readonly property (\w+) (\w+): (.+)')
LITERAL = re.compile(r'themed\("([\w-]+)"')
CLAMP = re.compile(r'Math.max\((\d+), Math.min\((\d+),')


def readers():
    found = {}
    for folder in ("common/controls", "shell/qml", "settings/qml", "explorer/qml",
                   "polkit/prompt/qml", "common/bluetooth/qml", "toolkit/example/qml", "toolkit/gallery/qml"):
        for path in sorted((ROOT / folder).rglob("*.qml")):
            for number, line in enumerate(path.read_text().splitlines(), 1):
                if not line.lstrip().startswith("//"):
                    for name in re.findall(r"\bTheme\.(\w+)\b", line):
                        link = f"{path.relative_to(ROOT)}#L{number}"
                        found.setdefault(name, f"[{path.name}]({link})")
    return found


def snapshot(gallery, expressive, light, shell):
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen", QT_QPA_PLATFORMTHEME="generic",
               VELA_TEST_THEME="expressive" if expressive else "", VELA_TEST_ANIMATION_EFFECTS="")
    args = [gallery, "--tokens"]
    if light:
        args.append("--light")
    if shell:
        args.append("--shell")
    values = json.loads(subprocess.check_output(args, env=env, timeout=15))
    if values["light"] != light or values["expressive"] != expressive or values["duration"] != 1:
        raise ValueError(f"Unexpected theme in {args} with expressive={expressive}")
    return values


def units(kind, name, binding):
    bounds = CLAMP.search(binding)
    if bounds:
        return f"{bounds[1]}–{bounds[2]} logical px"
    if kind == "int":
        if name in {"fast", "normal", "slow", "longDuration", "attentionPulseInterval"}:
            return "ms, base × policy" if name != "attentionPulseInterval" else "ms, fixed"
        if name.startswith("weight"):
            return "Qt font weight"
        if name == "iconRevision":
            return "icon generation"
        return "logical px, per look"
    if kind == "real":
        return "0.5–3×" if name == "duration" else "0–1"
    if kind == "string":
        if name == "colorSource":
            return "accent, wallpaper"
        if name.endswith("Variant"):
            return "default, expressive"
        return "image provider URL"
    if kind == "var":
        return {"scale": "ms", "shadow": "logical px, opacity 0–1",
                "decelerate": "Bézier points", "spatial": "Bézier points, ms",
                "spatialOvershoots": "overshoot ratios"}[name]
    return {"bool": "true, false", "color": "sRGB, alpha 0–255"}[kind]


def show(value):
    return value if isinstance(value, str) else json.dumps(value, separators=(",", ":"), ensure_ascii=False)


def reference(gallery, shell, check):
    samples = [snapshot(gallery, expressive, light, shell)
               for expressive in (False, True) for light in (False, True)]
    uses = readers()
    roles = set()
    rows = []
    for number, line in enumerate(THEME.read_text().splitlines(), 1):
        m = DECLARATION.fullmatch(line)
        if not m:
            continue
        kind, name, binding = m.groups()
        roles.add(name)
        key = LITERAL.search(binding)
        override = key[1] if key else "background" if name == "background" else "—"
        values = [sample[name] for sample in samples]
        for value in values:
            if value is None or (kind == "color" and not re.fullmatch(r"#[a-fA-F0-9]{8}", value)):
                raise ValueError(f"Unresolved {name} in the gallery")
            bounds = CLAMP.search(binding)
            if bounds and not int(bounds[1]) <= value <= int(bounds[2]):
                raise ValueError(f"Out of range {name}")
        example = uses.get(name, "See binding")
        cells = [f"[{name}](common/controls/Theme.qml#L{number})", kind, units(kind, name, binding),
                 override, *map(show, values), example]
        rows.append("| " + " | ".join(cells) + " |")
    for sample in samples:
        if set(sample) != roles:
            raise ValueError(f"Role inventory differs from the gallery: {set(sample) ^ roles}")
    if not check:
        print("# Theme roles for", "the shell" if shell else "applications")
        print("\nFollow a role name to its fallback binding. A dash means no direct package key.\n")
        print("| Role | Type | Unit or range | Key | Default dark | Default light | Expressive dark | Expressive light | Example |")
        print("|---|---|---|---|---|---|---|---|---|")
        print(*rows, sep="\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("gallery", type=Path)
    parser.add_argument("--shell", action="store_true")
    parser.add_argument("--check", action="store_true")
    options = parser.parse_args()
    reference(options.gallery.resolve(), options.shell, options.check)
