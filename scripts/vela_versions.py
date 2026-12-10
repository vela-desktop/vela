# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Reads packaging/versions.conf, Vela's single source of version metadata.

The release scripts run with python3 -I, which leaves their own folder out
of sys.path: they add it before importing this module.
"""

from pathlib import Path
import re

FILE = Path(__file__).resolve().parents[1] / "packaging/versions.conf"
FORMATS = {
    "VELA_VERSION": r"[0-9]+\.[0-9]+\.[0-9]+",
    "VELA_LATEST_BETA": r"[0-9]+\.[0-9]+\.[0-9]+",
    "VELA_BETA_MAJOR": r"[0-9]+",
}


def parse(text):
    """The three keys of a versions.conf text, checked as CMake checks them."""
    values = {}
    for number, line in enumerate(text.splitlines(), 1):
        if re.fullmatch(r"[ \t]*(#.*)?", line):
            continue
        match = re.fullmatch(r"([A-Z_]+)=([^ \t]*)", line)
        if not match:
            raise ValueError(f"versions.conf:{number}: invalid line {line!r}")
        key, value = match.groups()
        if key not in FORMATS:
            raise ValueError(f"versions.conf:{number}: unknown key {key}")
        if key in values:
            raise ValueError(f"versions.conf:{number}: {key} is defined twice")
        if not re.fullmatch(FORMATS[key], value):
            raise ValueError(f"versions.conf:{number}: invalid {key}={value}")
        values[key] = value
    missing = sorted(set(FORMATS) - set(values))
    if missing:
        raise ValueError(f"versions.conf: missing {', '.join(missing)}")
    if values["VELA_LATEST_BETA"].split(".")[0] != values["VELA_BETA_MAJOR"]:
        raise ValueError(f"versions.conf: VELA_LATEST_BETA={values['VELA_LATEST_BETA']} "
                         f"is not in the {values['VELA_BETA_MAJOR']}.x Beta series")
    return values


def read(path=FILE):
    return parse(Path(path).read_text(encoding="utf-8"))


def beta_major(path=FILE):
    """The Beta series this checkout belongs to, as a string ("0")."""
    return read(path)["VELA_BETA_MAJOR"]
