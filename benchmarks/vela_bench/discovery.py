# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Read-only host discovery. Never execute a desktop entry or a target binary."""

import configparser
import gzip
import hashlib
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess

from . import BenchError, VERSION
from .targets import DESKTOPS

SESSION_FILES = {name: desktop.session_file for name, desktop in DESKTOPS.items()}
COMPONENTS = {name: desktop.components for name, desktop in DESKTOPS.items()}
TOOLS = ("systemctl", "systemd-run", "loginctl", "powerprofilesctl", "udevadm", "cc", "wayland-scanner")
TRUSTED_PATH = "/usr/local/bin:/usr/bin:/bin"
SYSTEM_PATH = "/usr/bin:/bin"

# A target upgrade must not, by itself, change the environment fingerprint.
# Keep display servers, graphics stacks and toolkit libraries in that fingerprint.
TARGET_PACKAGES = {name: desktop.packages for name, desktop in DESKTOPS.items()}
RUNTIME_PACKAGES = {
    "pacman": ("glibc", "linux", "systemd", "wlroots0.20", "qt6-base", "qt6-wayland", "qt6-declarative",
               "wayland", "libdrm", "mesa", "vulkan-icd-loader", "vulkan-radeon", "vulkan-intel", "nvidia-utils",
               "egl-wayland", "libinput", "libxkbcommon", "xorg-xwayland", "pipewire", "wireplumber"),
    "rpm": ("glibc", "kernel-core", "systemd", "wlroots", "qt6-qtbase", "qt6-qtbase-gui", "qt6-qtwayland",
            "qt6-qtdeclarative", "libwayland-client", "libwayland-server", "libdrm", "mesa-libEGL", "mesa-libgbm",
            "mesa-dri-drivers", "mesa-vulkan-drivers", "xorg-x11-drv-nvidia-libs", "vulkan-loader", "libinput", "libxkbcommon",
            "xorg-x11-server-Xwayland", "pipewire", "wireplumber"),
    "dpkg-query": ("libc6", "systemd", "libwlroots-0.20", "libqt6core6t64", "libqt6gui6", "libqt6gui6t64", "qt6-wayland",
                   "libqt6quick6", "libwayland-client0", "libwayland-server0", "libdrm2", "libegl-mesa0",
                   "libgbm1", "libgl1-mesa-dri", "mesa-vulkan-drivers", "nvidia-driver", "libvulkan1", "libinput10",
                   "libxkbcommon0", "xwayland", "pipewire", "wireplumber"),
}
QUERY_FLAGS = {
    "pacman": ["-Q"],
    "rpm": ["-q", "--qf", "%{NAME}\t%{VERSION}-%{RELEASE}\t%{ARCH}\t%{EPOCHNUM}\n"],
    "dpkg-query": ["-W", "-f=${db:Status-Status}\t${Package}\t${Version}\t${Architecture}\n"],
}


def read(path):
    try:
        return Path(path).read_text(encoding="utf-8").strip()
    except (OSError, UnicodeError):
        return None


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


def components(target, launcher):
    # The installed vela-session launcher uses absolute paths in its own
    # bindir. An unrelated /usr/local/bin installation must not shadow them.
    path = Path(launcher["path"])
    if target == "vela" and path.name == "vela-session":
        return {name: executable(str(path.with_name(name))) for name in COMPONENTS[target]}
    return {name: executable(name) for name in COMPONENTS[target]}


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
                             "components": components(target, identities[0]),
                             "adapter_qualified": False}
        except (OSError, RuntimeError, ValueError, KeyError, configparser.Error) as exc:
            rejected.append({"target": target, "reason": str(exc)})
    return found, rejected


def power_sources(sysroot):
    found = []
    for path in sorted((Path(sysroot) / "class/power_supply").glob("*")):
        kind, scope = read(path / "type"), read(path / "scope")
        eligible = kind == "Battery" and scope == "System"
        found.append({"name": path.name, "type": kind, "scope": scope, "status": read(path / "status"),
                      "whole_system_candidate": eligible,
                      "reason": "requires live discharge/counter validation" if eligible else "not a verified system battery"})
    return found


def package_manager(release):
    # Fedora may have dpkg-query installed for inspecting foreign packages.
    for distro in [release.get("ID"), *release.get("ID_LIKE", "").split()]:
        if distro in ("fedora", "rhel", "centos", "suse"):
            return "rpm"
        if distro in ("debian", "ubuntu"):
            return "dpkg-query"
        if distro in ("arch", "manjaro"):
            return "pacman"
    return next((name for name in QUERY_FLAGS if shutil.which(name, path=SYSTEM_PATH)), None)


def query_database(manager, flags, packages):
    command = shutil.which(manager, path=SYSTEM_PATH)
    if not command:
        raise FileNotFoundError(manager)
    # Mixed installed/absent queries normally exit nonzero. Only recognize
    # exact package rows, never translated diagnostics, providers or aliases.
    return subprocess.run([command, *flags, *packages], capture_output=True, text=True, timeout=8,
                          env={"PATH": SYSTEM_PATH, "LC_ALL": "C"}, check=False).stdout.splitlines()


def package_inventory(release=None):
    """Query the local package database once, without launching a target."""
    manager = package_manager(platform.freedesktop_os_release() if release is None else release)
    if manager is None:
        return {"manager": None, "status": "unsupported"}
    packages = (*RUNTIME_PACKAGES[manager], *(name for group in TARGET_PACKAGES.values() for name in group))
    try:
        lines = query_database(manager, QUERY_FLAGS[manager], packages)
    except (OSError, subprocess.TimeoutExpired, UnicodeError) as exc:
        return {"manager": manager, "status": "unavailable", "reason": type(exc).__name__}
    observed = {}
    for line in lines:
        fields = line.split()
        if manager == "rpm" and len(fields) == 4 and fields[3].isdigit():
            name, version, arch, epoch = fields
            if epoch != "0":
                version = epoch + ":" + version
        elif manager == "dpkg-query" and len(fields) == 4 and fields[0] == "installed":
            _, name, version, arch = fields
        elif manager == "pacman" and len(fields) == 2:
            name, version = fields
            arch = None
        else:
            continue
        if name in packages and re.fullmatch(r"[a-zA-Z0-9+:.~_-]{1,160}", version):
            observed.setdefault(name, set()).add((version, arch))
    if not observed:
        return {"manager": manager, "status": "unavailable", "reason": "no installed package records"}
    # Keep every architecture and installed kernel instead of allowing the
    # last row of a multilib query to overwrite another version.
    versions, variants = {}, {}
    for name, rows in observed.items():
        unique = sorted({version for version, arch in rows})
        versions[name] = unique[0] if len(unique) == 1 else unique
        if len(rows) > 1:
            variants[name] = [{"version": v, "arch": arch} for v, arch in sorted(rows)]
    return {"manager": manager, "status": "observed", "versions": versions, "variants": variants,
            "missing": [name for name in packages if name not in observed]}


def package_subset(inventory, selected):
    if inventory["status"] != "observed":
        return inventory
    versions = {n: v for n, v in inventory["versions"].items() if n in selected}
    return {"manager": inventory["manager"], "status": "observed" if versions else "unavailable",
            "versions": versions,
            "variants": {n: v for n, v in inventory["variants"].items() if n in selected},
            "missing": [n for n in inventory["missing"] if n in selected]}


def runtime_inventory(environment):
    """Distinguish a query result from usable Qt, Wayland and graphics identities."""
    packages = environment.get("packages")
    if not isinstance(packages, dict) or packages.get("status") != "observed":
        return "unavailable"
    keys = {
        "pacman": (("qt6-base",), ("wayland",), ("mesa", "nvidia-utils", "vulkan-radeon", "vulkan-intel")),
        "rpm": (("qt6-qtbase", "qt6-qtbase-gui"), ("libwayland-client", "libwayland-server"),
                ("mesa-dri-drivers", "mesa-vulkan-drivers", "mesa-libEGL", "xorg-x11-drv-nvidia-libs")),
        "dpkg-query": (("libqt6core6t64", "libqt6gui6", "libqt6gui6t64"),
                       ("libwayland-client0", "libwayland-server0"),
                       ("libgl1-mesa-dri", "mesa-vulkan-drivers", "libegl-mesa0", "nvidia-driver")),
    }
    groups = keys.get(packages.get("manager"))
    versions = packages.get("versions")
    if not groups or not isinstance(versions, dict) or not any(
            versions.get(name) for name in RUNTIME_PACKAGES[packages["manager"]]):
        return "unavailable"
    return "observed" if all(any(versions.get(name) for name in group) for group in groups) else "partial"


def runtime_packages_observed(environment, *, historical=False):
    """Preserve the original acceptance predicate when verifying stored summaries."""
    if not historical:
        return runtime_inventory(environment) == "observed"
    packages = environment.get("packages")
    if not isinstance(packages, dict) or packages.get("status") != "observed":
        return False
    versions = packages.get("versions")
    names = RUNTIME_PACKAGES.get(packages.get("manager"), ())
    return isinstance(versions, dict) and any(versions.get(name) for name in names)


def vela_metadata(descriptor):
    """Read the fixed build fields in the installed report/vela-report.in template.

    The reporter is a companion program, never executed or imported here.
    Its build is attributed to the session only after matching package files.
    """
    launcher = Path(descriptor["executables"][0]["path"])
    path = launcher.with_name("vela-report")
    try:
        if launcher.name != "vela-session" or path.is_symlink() or not path.is_file() or path.stat().st_size > 16384:
            return None
        data = path.read_bytes()
        match = re.search(r'build=\{"version":\s*"([0-9]+(?:\.[0-9]+)+)",\s*'
                          r'"source_commit":\s*"([0-9a-f]{7,40}|unknown)",\s*'
                          r'"dirty":\s*"(true|false)"\s*==\s*"true"\}\)\)\s*\Z', data.decode("utf-8"))
    except (OSError, UnicodeError):
        return None
    identity = {"path": str(path), "sha256": hashlib.sha256(data).hexdigest(),
                "version": None, "source_commit": None, "dirty": None}
    if not match:
        return identity
    version, revision, dirty = match.groups()
    return dict(identity, version=version, source_commit=revision if revision != "unknown" and revision.strip("0") else None,
                dirty=dirty == "true")


def vela_package_files(manager, package, version, database=Path("/var/lib")):
    """Local package file records used to detect a partial or overlaid install."""
    if manager == "rpm":
        fmt = "[%{=NAME}\t%{=VERSION}-%{=RELEASE}\t%{=FILEDIGESTALGO}\t%{FILENAMES}\t%{FILEDIGESTS}\n]"
        files = {}
        for line in query_database(manager, ["-q", "--qf", fmt], [package]):
            row = line.split("\t")
            if len(row) == 5 and row[:3] == [package, version.split(":")[-1], "8"] and row[4]:
                files[row[3]] = row[4]
        return files
    if manager == "pacman":
        files = {}
        with gzip.open(database / "pacman/local" / f"{package}-{version}" / "mtree", "rt") as stream:
            for line in stream:
                if line.startswith("./"):
                    path, _, fields = line.partition(" ")
                    digest = re.search(r"\bsha256digest=([0-9a-f]{64})\b", fields)
                    if digest:
                        files[path[1:]] = digest[1]
        return files
    with (database / "dpkg/info" / f"{package}.md5sums").open() as stream:
        return {"/" + name: checksum for checksum, name in (line.strip().split(None, 1) for line in stream)}


def vela_file_match(descriptor, metadata, manager, package, version):
    """Keep the session identity independent from its optional companion reporter."""
    if not all(descriptor["components"].values()):
        return "missing-components", "unverified"
    expected = {descriptor["session_file"]: descriptor["session_sha256"]}
    for item in [*descriptor["executables"], *descriptor["files"], *descriptor["components"].values()]:
        expected[item["path"]] = item["sha256"]

    def matches(path, digest):
        if not digest or path not in files:
            return False
        if manager == "dpkg-query":
            # dpkg provides only legacy MD5 for this local consistency
            # check. Archive identities always retain the actual SHA-256.
            with open(path, "rb") as stream:
                digest = hashlib.file_digest(stream, lambda: hashlib.md5(usedforsecurity=False)).hexdigest()
        return digest == files[path]

    try:
        files = vela_package_files(manager, package, version)
        if not files:
            return "manifest-unavailable", "unverified"
        if not all(matches(path, digest) for path, digest in expected.items()):
            return "file-mismatch", "unverified"
    except (OSError, EOFError, ValueError, subprocess.TimeoutExpired):
        return "manifest-unavailable", "unverified"
    if metadata is None:
        return "matched", "unavailable"
    try:
        if not matches(metadata["path"], metadata["sha256"]):
            return "matched", "metadata-file-mismatch"
    except OSError:
        return "matched", "unavailable"
    return "matched", "matched" if metadata["version"] else "unavailable"


def artifact_identity(target, descriptor, packages):
    """Distinguish package claims from build metadata tied to the measured files."""
    versions = packages.get("versions", {})
    package = next((name for name in TARGET_PACKAGES[target] if name in versions), None)
    if target == "vela" and len(versions) != 1:
        package = None
    artifact = {"package": package, "version": versions.get(package), "channel": None,
                "status": "package-only" if package else "unavailable", "metadata": None,
                "session_files": "unverified", "metadata_status": "unverified", "revision_source": None,
                "reported_version": None, "source_revision": None, "dirty": None, "build_flags": None}
    if target != "vela":
        return artifact
    metadata = artifact["metadata"] = vela_metadata(descriptor)
    version = artifact["version"]
    if not isinstance(version, str):
        if versions:
            artifact["status"] = "ambiguous-package"
        return artifact
    session_status, metadata_status = vela_file_match(descriptor, metadata, packages["manager"], package, version)
    artifact.update(status=session_status, session_files=session_status, metadata_status=metadata_status)
    if session_status != "matched":
        return artifact
    artifact["channel"] = "experimental" if package == "vela-git" else "beta"
    # Arch .rN.gSHA, Fedora -1.N.gSHA.fcNN, Ubuntu +gitSHA. Keep abbreviations
    # verbatim. Never resolve a short revision against another source tree.
    match = re.search(r"(?:\.g|\+git)([0-9a-f]{7,40})(?:[.-]|$)", version) if package == "vela-git" else None
    revision = match[1] if match and match[1].strip("0") else None
    if metadata_status == "metadata-file-mismatch":
        # A manually replaced reporter must neither erase verified package
        # identity nor supply a different source tree's build information.
        artifact["status"] = metadata_status
    elif metadata_status == "matched":
        reported = metadata["source_commit"]
        if revision and reported and not (reported.startswith(revision) or revision.startswith(reported)):
            artifact["status"] = "conflicting-metadata"
            return artifact
        revision = reported or revision
        artifact.update(reported_version=metadata["version"], dirty=metadata["dirty"])
    artifact["source_revision"] = revision
    if revision:
        artifact["revision_source"] = ("installed-report" if metadata_status == "matched" and metadata["source_commit"]
                                       else "package-version")
    return artifact


def campaign_targets(verified, inventory):
    """Attach the discovered package evidence only to the same trusted files.

    The PAM handoff deliberately re-resolves the file descriptor alone.
    It must not depend on running package queries inside the reserved UID.
    """
    selected = {}
    for target, descriptor in verified.items():
        candidate = inventory["targets"].get(target)
        if not candidate:
            raise BenchError(f"Missing discovered session for {target}")
        files = {k: v for k, v in candidate.items() if k not in ("packages", "artifact")}
        files["binary_source_revision"] = None
        if files != descriptor:
            raise BenchError(f"Installed {target} session changed during discovery")
        selected[target] = candidate
    return selected


def discover(*, sysroot=Path("/sys"), procroot=Path("/proc"), session_dir=Path("/usr/share/wayland-sessions")):
    targets, rejected = sessions(session_dir)
    release = platform.freedesktop_os_release()
    packages = package_inventory(release)
    for target, descriptor in targets.items():
        descriptor["packages"] = package_subset(packages, TARGET_PACKAGES[target])
        artifact = descriptor["artifact"] = artifact_identity(target, descriptor, descriptor["packages"])
        descriptor["binary_source_revision"] = artifact["source_revision"]
    cpuinfo = read(Path(procroot) / "cpuinfo") or ""
    model = next((line.split(":", 1)[1].strip() for line in cpuinfo.splitlines() if line.startswith("model name")), None)
    gpu = []
    for path in sorted((Path(sysroot) / "class/drm").glob("card[0-9]*")):
        if not path.name[4:].isdigit():
            continue
        device = path / "device"
        gpu.append({"card": path.name, "vendor": read(device / "vendor"), "device": read(device / "device"),
                    "driver": (device / "driver").resolve().name if (device / "driver").exists() else None})
    connectors = []
    for path in sorted((Path(sysroot) / "class/drm").glob("card*-*")):
        if (path / "status").is_file():
            connectors.append({"name": path.name, "status": read(path / "status"), "edid_sha256": file_hash(path / "edid"),
                               "modes": (read(path / "modes") or "").splitlines()})
    # DRM sysfs modes do not establish the active mode, primary output, refresh
    # or scale. Those are intentionally unresolved before adapter launch.
    environment = {"kernel": platform.release(), "architecture": platform.machine(), "os": release,
                   "cpu": {"model": model, "logical_cpus": os.cpu_count()}, "gpu": gpu,
                   "connectors": connectors,
                   "packages": package_subset(packages, RUNTIME_PACKAGES.get(packages["manager"], ()))}
    module_dir = Path(__file__).parent
    suite_sources = {p.name: file_hash(p) for p in sorted(module_dir.glob("*.py"))}
    return {"environment": environment, "targets": targets, "rejected_sessions": rejected,
            "power_sources": power_sources(sysroot), "tools": {name: shutil.which(name) for name in TOOLS},
            "operator": {"session_type": os.environ.get("XDG_SESSION_TYPE"), "stdin_is_tty": os.isatty(0)},
            "display_verification": "pending real-session adapter", "suite": {"version": VERSION, "sources": suite_sources},
            "live_execution_available": False,
            "calibration_execution_available": True,
            "campaign_exercise_available": True,
            "neutral_client_measurements_available": ["responsiveness", "motion", "slow-apps"],
            "platform_measurements_available": ["scaling", "overhead"],
            "limitations": ["Discovery cannot establish physical acceptance, measurement coverage or session readiness.",
                            "Unavailable artifact revisions and build flags remain unknown.",
                            "No active display, brightness or power-profile changes are made by discovery.",
                            "Planning budgets are provisional; they are not measured durations."]}
