# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Read-only host discovery. Never execute a desktop entry or a target binary."""

import configparser
import hashlib
from pathlib import Path
import shutil

SESSION_FILES = {"vela": "vela.desktop", "plasma": "plasma.desktop"}
COMPONENTS = {"vela": ("vela-compositor", "vela-shell"), "plasma": ("kwin_wayland", "plasmashell")}
TRUSTED_PATH = "/usr/local/bin:/usr/bin:/bin"


def file_hash(path):
    try:
        with open(path, "rb") as stream:  # NOSONAR S8707: hashes local operator inputs/validated installation paths.
            return hashlib.file_digest(stream, "sha256").hexdigest()
    except OSError:
        return None


def executable(name):
    path = shutil.which(name, path=TRUSTED_PATH)
    if path is None:
        return None
    real = str(Path(path).resolve())
    return {"path": real, "sha256": file_hash(real)}


def _decode_desktop_string(value):
    """Decode Freedesktop Desktop Entry string escapes (\\s, \\n, \\t, \\r, \\\\)."""
    out, i, length = [], 0, len(value)
    escapes = {"s": " ", "n": "\n", "t": "\t", "r": "\r", "\\": "\\"}
    while i < length:
        if value[i] == "\\" and i + 1 < length and value[i + 1] in escapes:
            out.append(escapes[value[i + 1]])
            i += 2
        else:
            out.append(value[i])
            i += 1
    return "".join(out)


def _split_desktop_exec(raw):
    """Parse a Desktop Entry Exec value per the Freedesktop Desktop Entry Spec."""
    decoded = _decode_desktop_string(raw)
    argv, current, in_quotes = [], [], False
    i, length = 0, len(decoded)
    reserved = set('"`$\\')
    while i < length:
        ch = decoded[i]
        if in_quotes:
            if ch == '"':
                in_quotes = False
                i += 1
            elif ch == "\\" and i + 1 < length and decoded[i + 1] in reserved:
                current.append(decoded[i + 1])
                i += 2
            else:
                current.append(ch)
                i += 1
        elif ch in " \t":
            if current:
                argv.append("".join(current))
                current = []
            i += 1
        elif ch == '"':
            in_quotes = True
            i += 1
        else:
            current.append(ch)
            i += 1
    if in_quotes:
        raise ValueError("unterminated quote in Exec")
    if current:
        argv.append("".join(current))
    return argv


def sessions(directory=Path("/usr/share/wayland-sessions")):
    found, rejected = {}, []
    for target, filename in SESSION_FILES.items():
        path = Path(directory) / filename
        if not path.is_file():
            continue
        try:
            parser = configparser.ConfigParser(interpolation=None, strict=True)
            parser.optionxform = str
            parser.read_string(path.read_text(encoding="utf-8"))
            entry = parser["Desktop Entry"]
            # Display-manager session entries (including Plasma's) commonly
            # omit Type. An explicit incompatible type is still rejected.
            if entry.get("Type", "Application") != "Application" or entry.get("Hidden", "false").lower() == "true":
                raise ValueError("not a visible Application entry")
            argv = _split_desktop_exec(entry["Exec"])
            # No expansion, shell evaluation or execution here. Field codes
            # are deliberately unsupported until an adapter resolves them.
            if not argv or any("%" in x for x in argv):
                raise ValueError("unsupported Exec field codes")
            identities, files = [], []
            try_exec = entry.get("TryExec") or argv[0]
            for name in dict.fromkeys([argv[0], try_exec]):
                identity = executable(name)
                if identity is None:
                    raise ValueError(f"executable unavailable: {name}")
                identities.append(identity)
            resolved_argv = [identities[0]["path"]]
            seen_files = {}
            for item in argv[1:]:
                if item.startswith("/"):
                    argument = Path(item).resolve()
                    resolved = str(argument)
                    if resolved not in seen_files:
                        digest = file_hash(argument) if argument.is_file() else None
                        if digest is None:
                            raise ValueError(f"session file argument unavailable: {item}")
                        seen_files[resolved] = {"path": resolved, "sha256": digest}
                        files.append(seen_files[resolved])
                    resolved_argv.append(resolved)
                else:
                    resolved_argv.append(item)
            found[target] = {"session_file": str(path), "session_sha256": file_hash(path), "argv": resolved_argv,
                             "executables": identities, "files": files, "binary_source_revision": None,
                             "components": {name: executable(name) for name in COMPONENTS[target]},
                             "adapter_qualified": False}
        except (OSError, RuntimeError, ValueError, KeyError, configparser.Error) as exc:
            rejected.append({"target": target, "reason": str(exc)})
    return found, rejected
