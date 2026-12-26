# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Descriptions of the desktops the suite knows, in planning order.

A desktop without an adapter can be discovered but never measured. Adapter
values only select between routes implemented elsewhere. Archived measurement
specifications stay literal in their own modules, so a change here cannot
rewrite the method of an existing result.
"""
from dataclasses import dataclass

from . import BenchError

EXT_IMAGE_COPY = "ext-image-copy-capture-v1"
KWIN_SCREENSHOT = "kwin-screenshot2-v1"
WLR_RANDR = "wlr-randr"
KSCREEN = "kscreen"


@dataclass(frozen=True)
class Adapter:
    current_desktop: str  # XDG_CURRENT_DESKTOP of the normal session
    private_components: tuple  # processes expected in private test sessions
    capture: str
    display: str
    idle: str
    # Fixed vela-bench-input commands for this desktop's default shortcuts.
    maximize: str
    restore: str
    window_menu: str
    workspace_out: str
    workspace_back: str
    # The suite adds and removes the second workspace itself. Otherwise the
    # pair must exist before login and workspace access is read-only.
    owns_workspace: bool
    workspace_id: str
    # Older releases report positions instead of stable workspace IDs.
    indexed_workspaces: bool = False


@dataclass(frozen=True)
class Desktop:
    title: str
    session_file: str
    components: tuple
    packages: tuple
    adapter: Adapter | None = None


DESKTOPS = {
    "vela": Desktop(
        title="Vela", session_file="vela.desktop",
        components=("vela-compositor", "vela-shell"), packages=("vela", "vela-git"),
        adapter=Adapter(
            current_desktop="Vela:KDE", private_components=("vela-compositor", "vela-shell"),
            capture=EXT_IMAGE_COPY, display=WLR_RANDR, idle="vela-caffeine",
            maximize="maximize", restore="restore", window_menu="window-menu",
            workspace_out="workspace-next", workspace_back="workspace-previous",
            owns_workspace=False, workspace_id=r"[1-9][0-9]*", indexed_workspaces=True)),
    "plasma": Desktop(
        title="Plasma", session_file="plasma.desktop",
        components=("kwin_wayland", "plasmashell"),
        packages=("plasma-workspace", "kwin", "kwin-wayland", "kwin-common", "kwin-libs"),
        adapter=Adapter(
            current_desktop="KDE", private_components=("kwin_wayland", "plasmashell", "kactivitymanagerd"),
            capture=KWIN_SCREENSHOT, display=KSCREEN, idle="freedesktop-screensaver",
            maximize="maximize-toggle", restore="maximize-toggle", window_menu="window-menu-plasma",
            workspace_out="workspace-second-plasma", workspace_back="workspace-first-plasma",
            owns_workspace=True, workspace_id=r"[0-9A-Za-z{}-]{1,64}")),
    "gnome": Desktop(
        title="GNOME", session_file="gnome.desktop",
        components=("gnome-shell",), packages=("gnome-shell", "mutter")),
}
TARGETS = tuple(DESKTOPS)
MEASURED = tuple(name for name, desktop in DESKTOPS.items() if desktop.adapter is not None)
MEASURED_TITLES = " and ".join(DESKTOPS[name].title for name in MEASURED)


def measured(target):
    """Return the adapter of a measurable desktop. Never substitute another one."""
    if target not in MEASURED:
        raise BenchError(f"No qualified measurement adapter for target: {target}")
    return DESKTOPS[target].adapter
