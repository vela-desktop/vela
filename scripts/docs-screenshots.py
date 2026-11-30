#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The screenshots of the README and docs/features.md (docs/screenshots/):
the real compositor, shell and apps on a headless Vela with neutral data
(recording_core.Desktop: the made-up user Alex, demo apps, private D-Bus and
PipeWire, English text), made-up files and pictures, made-up network, power
and Bluetooth services, and a stopped clock (VELA_STILL, and libfaketime for
the rest), so that two runs give the same pictures whatever the day and
whoever runs them. Needs libfaketime and dbus-python besides what the
recordings need.

  scripts/docs-screenshots.py [--build build] [shot ...]
  scripts/docs-screenshots.py --list

Without a shot, every one is made again. Each shot starts its own session.
docs/screenshots/expressive-clock.webp is not one of them: it is a montage
of two lock screens (docs/features.md).
"""

import argparse
import math
import os
from pathlib import Path
import random
import subprocess
import sys
import time

from PIL import Image, ImageChops, ImageDraw, ImageFilter

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import recording_core as core  # noqa: E402

OUT = ROOT / "docs" / "screenshots"
SIZE = "1920x1080@60"
# What the clock, the calendar and the lock screen show.
STILL = "2026-12-01T10:30:00"
WEBP_QUALITY = 88


# The wall clock of every program in the session, for what VELA_STILL
# doesn't stop (the lock screen, notification times): libfaketime, which
# leaves CLOCK_MONOTONIC alone, so frames and animations keep their pace.
FAKETIME = "/usr/lib/faketime/libfaketime.so.1"


class Still(core.Scene):
    name = "docs-screenshots"
    size = SIZE
    env = {"VELA_STILL": STILL, "LD_PRELOAD": FAKETIME, "FAKETIME_DONT_FAKE_MONOTONIC": "1",
           "FAKETIME": "@" + STILL.replace("T", " ")}


# ------------------------------------------------------------ the demo data --

# (name, sky top, sky bottom, sun, hills): small landscapes drawn here, so
# that no photo of anyone's is published.
PICTURES = (("Blue hour", (14, 30, 74), (88, 118, 186), (230, 236, 255), (20, 34, 66)),
            ("City lights", (10, 8, 40), (70, 30, 110), (255, 200, 120), (16, 12, 36)),
            ("Forest trail", (40, 110, 80), (180, 220, 160), (250, 250, 210), (18, 64, 40)),
            ("Lake at dawn", (60, 40, 110), (240, 150, 150), (255, 224, 180), (40, 30, 70)),
            ("Sunset over the hills", (60, 30, 90), (250, 140, 60), (255, 230, 150), (50, 24, 40)),
            ("Northern lights", (6, 18, 40), (20, 90, 90), (170, 255, 210), (8, 16, 26)))


def landscape(path, top, bottom, sun, hills, seed):
    """A sky, a sun and three ranges of hills, 1600 x 1000."""
    width, height = 1600, 1000
    rng = random.Random(seed)
    image = Image.new("RGB", (width, height))
    draw = ImageDraw.Draw(image)
    for y in range(height):
        t = y / (height - 1)
        draw.line([(0, y), (width, y)], fill=tuple(round(a + (b - a) * t) for a, b in zip(top, bottom)))
    cx, cy = rng.randint(500, 1100), rng.randint(330, 480)
    glow = Image.new("RGB", (width, height))
    ImageDraw.Draw(glow).ellipse([cx - 260, cy - 260, cx + 260, cy + 260], fill=tuple(c // 2 for c in sun))
    image = ImageChops.screen(image, glow.filter(ImageFilter.GaussianBlur(140)))
    draw = ImageDraw.Draw(image)
    draw.ellipse([cx - 70, cy - 70, cx + 70, cy + 70], fill=sun)
    for layer in range(3):
        shade = 0.55 + 0.22 * (2 - layer)
        color = tuple(min(255, round(c * shade + 18 * (2 - layer))) for c in hills)
        base = 560 + layer * 130
        phase, period = rng.uniform(0, math.tau), rng.uniform(380, 640)
        points = [(x, base + 60 * math.sin(x / period * math.tau + phase)
                   + 25 * math.sin(x / (period / 2.7) + phase * 2)) for x in range(0, width + 20, 20)]
        draw.polygon([(0, height), *points, (width, height)], fill=color)
    image.save(path, quality=90)


def demo_home(desktop):
    """Alex's folders, pictures and desktop: made up, the same on every PC."""
    home = desktop.private_home
    folders = {}
    for key, name in (("DOCUMENTS", "Documents"), ("DOWNLOAD", "Downloads"), ("MUSIC", "Music"),
                      ("PICTURES", "Pictures"), ("VIDEOS", "Videos")):
        folders[key] = home / name
        folders[key].mkdir(exist_ok=True)
    pictures = folders["PICTURES"]
    (pictures / "Screenshots").mkdir(exist_ok=True)
    (pictures / "Wallpapers").mkdir(exist_ok=True)
    for seed, (name, *colors) in enumerate(PICTURES):
        landscape(pictures / f"{name}.jpg", *colors, seed)
    (folders["DOCUMENTS"] / "Trip plan.md").write_text("# Trip plan\n\n- Book the train\n- Pack the camera\n")
    (folders["DOCUMENTS"] / "Budget.ods").write_bytes(b"")
    (folders["DOWNLOAD"] / "photos.zip").write_bytes(b"")
    # The desktop Desktop() set up, with a few icons.
    desktop_dir = Path(desktop.vela.directory) / "Desktop"
    (desktop_dir / "Projects").mkdir(exist_ok=True)
    (desktop_dir / "Notes.md").write_text("# Notes\n\nCall the bike shop.\n")
    landscape(desktop_dir / "Vacation photo.jpg", *PICTURES[3][1:], 11)
    with open(Path(desktop.vela.env["XDG_CONFIG_HOME"]) / "user-dirs.dirs", "w") as file:
        file.write(f'XDG_DESKTOP_DIR="{desktop_dir}"\n')
        for key, path in folders.items():
            file.write(f'XDG_{key}_DIR="{path}"\n')
    return pictures


def shell_conf(desktop, text):
    """vela-shell.conf replaced as QSettings does; the shell rereads it."""
    path = Path(desktop.vela.env["XDG_CONFIG_HOME"]) / "Vela" / "vela-shell.conf"
    path.with_suffix(".new").write_text(text)
    os.replace(path.with_suffix(".new"), path)
    time.sleep(1.5)


def notify(desktop, app, icon, summary, body):
    subprocess.run(["gdbus", "call", "--session", "--dest", "org.freedesktop.Notifications",
                    "--object-path", "/org/freedesktop/Notifications",
                    "--method", "org.freedesktop.Notifications.Notify",
                    app, "0", icon, summary, body, "[]", "{}", "5000"],
                   env=desktop.vela.client_env, check=True, capture_output=True, timeout=8)


# ------------------------------------------------------- made-up services --

# Quick settings shows a tile only for what the system has: on the private
# bus (session and system at once) these stand in for NetworkManager with a
# Wi-Fi network, power-profiles-daemon and Vela's Bluetooth service with a
# powered adapter, made up like the audio devices recording_core gives
# PipeWire. Only what the shell reads; it runs as its own process
# (--fake-services), with dbus-python.
def fake_services():
    import dbus
    import dbus.service
    from dbus.mainloop.glib import DBusGMainLoop
    from gi.repository import GLib

    DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()
    props_iface = "org.freedesktop.DBus.Properties"
    nm = "org.freedesktop.NetworkManager"
    active = "/org/freedesktop/NetworkManager/ActiveConnection/1"
    ap = "/org/freedesktop/NetworkManager/AccessPoint/1"
    ppd = "org.freedesktop.UPower.PowerProfiles"
    bt = "org.vela.Bluetooth"
    path = dbus.ObjectPath
    objects = {
        ("/org/freedesktop/NetworkManager", nm): {
            "State": dbus.UInt32(70), "WirelessEnabled": True, "WirelessHardwareEnabled": True,
            "PrimaryConnection": path(active)},
        (active, nm + ".Connection.Active"): {
            "Id": "Home", "Type": "802-11-wireless", "SpecificObject": path(ap)},
        (ap, nm + ".AccessPoint"): {"Strength": dbus.Byte(82), "Ssid": dbus.ByteArray(b"Home")},
        ("/org/freedesktop/UPower/PowerProfiles", ppd): {
            "ActiveProfile": "balanced",
            "Profiles": dbus.Array([dbus.Dictionary({"Profile": p, "Driver": "placeholder"}, signature="sv")
                                    for p in ("power-saver", "balanced", "performance")], signature="a{sv}")},
        ("/org/vela/Bluetooth", bt): {
            "Available": True, "PlatformBlocked": False, "Active": True, "Search": "", "StillVisible": False,
            "Adapter": dbus.Dictionary({"address": "00:00:5E:00:53:01", "name": "Bluetooth",
                                        "powered": True}, signature="sv"),
            "Adapters": dbus.Array([dbus.Dictionary({"address": "00:00:5E:00:53:01", "name": "Bluetooth",
                                                     "powered": True}, signature="sv")], signature="a{sv}")},
    }

    class Object(dbus.service.Object):
        def __init__(self, object_path):
            super().__init__(bus, object_path)
            self.object_path = object_path

        @dbus.service.method(props_iface, in_signature="ss", out_signature="v")
        def Get(self, interface, name):
            return objects[(self.object_path, interface)][name]

        @dbus.service.method(props_iface, in_signature="s", out_signature="a{sv}")
        def GetAll(self, interface):
            return objects.get((self.object_path, interface), {})

        @dbus.service.method(props_iface, in_signature="ssv")
        def Set(self, interface, name, value):
            objects[(self.object_path, interface)][name] = value

        @dbus.service.signal(props_iface, signature="sa{sv}as")
        def PropertiesChanged(self, interface, changed, invalidated):
            pass

    class Bluetooth(Object):
        @dbus.service.method(bt, out_signature="a{oa{sv}}")
        def Devices(self):
            return dbus.Dictionary({}, signature="oa{sv}")

        @dbus.service.method(bt, out_signature="a(toa{sv})")
        def Questions(self):
            return dbus.Array([], signature="(toa{sv})")

        @dbus.service.method(bt)
        def PresentQuestions(self):
            pass

    exported = {object_path: (Bluetooth if object_path == "/org/vela/Bluetooth" else Object)(object_path)
                for object_path, _ in objects}
    names = [dbus.service.BusName(name, bus) for name in (nm, ppd, bt)]

    def announce():
        # The shell read these before they existed: tell it they changed.
        for (object_path, interface), values in objects.items():
            if interface in (nm, ppd):
                exported[object_path].PropertiesChanged(interface, values, [])
        print("ready", flush=True)
        return False

    GLib.timeout_add(300, announce)
    GLib.MainLoop().run()
    del names # owned until here


def half_volume(desktop):
    """The speakers at 60%: a full slider reads as a bar without a track."""
    subprocess.run(["wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@", "0.6"], env=desktop.qt_env,
                   check=True, capture_output=True, timeout=5)
    time.sleep(0.5)


def start_fake_services(desktop):
    python = "/usr/bin/python3" if os.path.exists("/usr/bin/python3") else sys.executable
    env = dict(desktop.vela.client_env)
    process = subprocess.Popen([python, "-I", str(Path(__file__).resolve()), "--fake-services"], env=env,
                               stdout=subprocess.PIPE, stderr=desktop.vela.log, text=True)
    desktop.vela.clients.append(process)
    if process.stdout.readline().strip() != "ready":
        raise RuntimeError("the made-up network, power and Bluetooth services didn't start (dbus-python?)")
    time.sleep(1)


# ------------------------------------------------------------------ helpers --

def files(desktop, folder):
    window = desktop.open_app("explorer/vela-files", str(folder), user="Alex")
    if window is None:
        raise RuntimeError("build vela-files first")
    desktop.vela.wait_still(window)
    return window


def home(desktop):
    """Alex's home folder: Desktop, Documents, Downloads... as folders."""
    return files(desktop, desktop.private_home)


def settings(desktop, page):
    window = desktop.open_app("settings/vela-settings", "--page", page, user="Alex")
    if window is None:
        raise RuntimeError("build vela-settings first")
    desktop.vela.wait_still(window)
    return window


def drag_title(desktop, window, x, y):
    """Drags the window by its title bar until its top left is at x, y."""
    w = desktop.vela.state().window(window)
    sx, sy = w["x"] + w["w"] // 2, w["y"] + 14
    dx, dy = x - w["x"], y - w["y"]
    desktop.vela.input("move", sx, sy, "sleep", "300", "down", "sleep", "100", "move", sx + 8, sy + 4,
                       "sleep", "50", "move", sx + dx // 2, sy + dy // 2, "sleep", "50",
                       "move", sx + dx, sy + dy, "sleep", "100", "up", "sleep", "500")
    desktop.vela.wait_still(window)


def cascade(desktop, openers, x=160, y=36, step=(130, 92)):
    """Opens the windows from the back one to the front one, each moved down
    and right of the one before as soon as it opens (a later window would
    cover the title bar to drag), its own title bar in view."""
    windows = []
    for i, opener in enumerate(openers):
        windows.append(opener())
        drag_title(desktop, windows[-1], x + i * step[0], y + i * step[1])
    return windows


def center(desktop, window):
    """The window in the middle of the desktop above the taskbar: where a
    window opens depends on the windows before it."""
    state = desktop.vela.state()
    w, output = state.window(window), state.output
    taskbar = desktop.layer(state, "vela-taskbar")
    drag_title(desktop, window, (output["w"] - w["w"]) // 2,
               (output["h"] - (taskbar["h"] if taskbar else 0) - w["h"]) // 2)


def park_pointer(desktop):
    """The pointer out of the way: no hover anywhere."""
    output = desktop.vela.state().output
    desktop.vela.input("move", output["w"] - 2, output["h"] // 3, "sleep", "400")


def open_layer(desktop, send, key, namespace):
    send("key", key)
    desktop.vela.wait_for(lambda s: desktop.layer(s, namespace), timeout=10, what=f"{namespace} open")
    time.sleep(1.2) # its entrance over
    return desktop.layer(desktop.vela.state(), namespace)


def save(desktop, name, region=None, image=None):
    """The output (or a region of it, or a picture made of it) as name.webp."""
    if image is None:
        png = Path(desktop.vela.directory) / f"{name}.png"
        desktop.vela.screenshot(str(png), region=region)
        with Image.open(png) as shot:
            image = shot.convert("RGB")
    OUT.mkdir(parents=True, exist_ok=True)
    image.save(OUT / f"{name}.webp", quality=WEBP_QUALITY, method=6)
    print(f"docs/screenshots/{name}.webp {image.width}x{image.height}", flush=True)


def grab(desktop, region=None):
    png = Path(desktop.vela.directory) / "grab.png"
    desktop.vela.screenshot(str(png), region=region)
    with Image.open(png) as shot:
        return shot.convert("RGB")


def crop_around(desktop, layer, width, height, bottom=False):
    """A width x height region of the output centered on a layer or a
    window, kept inside; bottom: down to the bottom of the output, the
    taskbar included."""
    output = desktop.vela.state().output
    x = layer["x"] + layer["w"] // 2 - width // 2
    y = output["h"] - height if bottom else layer["y"] + layer["h"] // 2 - height // 2
    x = max(0, min(x, output["w"] - width))
    y = max(0, min(y, output["h"] - height))
    return (x, y, width, height)


# -------------------------------------------------------------------- shots --

def shot_files(desktop, pictures):
    center(desktop, files(desktop, pictures))
    park_pointer(desktop)
    save(desktop, "files")


def shot_light(desktop, pictures):
    """An app and the shell in light mode: Files and Quick Settings."""
    shell_conf(desktop, "[appearance]\nappTheme=light\nshellTheme=light\n")
    center(desktop, home(desktop))
    park_pointer(desktop)
    with desktop.vela.input_session() as send:
        open_layer(desktop, send, "super+a", "vela-quick-settings")
        save(desktop, "light")
        send("key", "Escape")


def shot_snap(desktop, pictures):
    left = files(desktop, pictures)
    right = settings(desktop, "colors")
    desktop.vela.command(f"window {left} snap 0 0 6 12")
    desktop.vela.wait_for(lambda s: s.window(left)["snap"] == [0, 0, 6, 12], what="Files snapped left")
    # Snap Assist offers Settings for the other half: Escape, then snap it too.
    time.sleep(0.8)
    desktop.vela.input("key", "Escape", "sleep", "300")
    desktop.vela.command(f"window {right} snap 6 0 12 12")
    desktop.vela.wait_for(lambda s: s.window(right)["snap"] == [6, 0, 12, 12], what="Settings snapped right")
    desktop.vela.wait_still(left)
    desktop.vela.wait_still(right)
    park_pointer(desktop)
    save(desktop, "snap")


def shot_task_view(desktop, pictures):
    # Not Settings' Home: it shows the computer's name.
    settings(desktop, "personalization")
    files(desktop, pictures.parent / "Documents")
    desktop.vela.command("workspace new")
    desktop.vela.wait_for(lambda s: s["workspaces"] >= 2, what="a second desktop")
    park_pointer(desktop)
    with desktop.vela.input_session() as send:
        open_layer(desktop, send, "super+Tab", "vela-task-view")
        save(desktop, "task-view")
        send("key", "Escape")


def shot_alt_tab(desktop, pictures):
    """Three windows in a cascade, so the ones behind the switcher read as
    windows and not as a stray edge."""
    cascade(desktop, (lambda: settings(desktop, "background"),
                      lambda: files(desktop, pictures.parent / "Documents"),
                      lambda: home(desktop)))
    park_pointer(desktop)
    with desktop.vela.input_session() as send:
        send("keydown", "alt", "key", "Tab", "sleep", "1500")
        save(desktop, "alt-tab")
        send("keyup", "alt")


def shot_start(desktop, pictures):
    park_pointer(desktop)
    with desktop.vela.input_session() as send:
        open_layer(desktop, send, "super", "vela-start-menu")
        save(desktop, "start")
        send("key", "Escape")


def shot_lock(desktop, pictures):
    desktop.vela.command("lock")
    desktop.vela.wait_for(lambda s: s["locked"], timeout=10, what="locked")
    time.sleep(3) # vela-lock's wallpaper and time drawn, its fade in over
    save(desktop, "lock")


def shot_context_menu(desktop, pictures):
    output = desktop.vela.state().output
    x, y = output["w"] // 2 - 200, output["h"] // 2 - 160
    # The menu opens with View under the pointer, which opens its submenu:
    # hovering Display settings closes it, then the pointer leaves the menu.
    desktop.vela.input("move", x, y, "sleep", "300", "click", "right", "sleep", "500",
                       "move", x - 40, y + 20, "sleep", "100", "move", x - 40, y + 164, "sleep", "100",
                       "move", x + 60, y + 164, "sleep", "600", "move", x - 40, y + 164, "sleep", "100",
                       "move", x - 40, y - 30, "sleep", "900")
    state = desktop.vela.state()
    menu = next((layer for layer in state["layers"] if layer["mapped"] and "menu" in layer["namespace"]), None)
    region = crop_around(desktop, menu, 800, 500) if menu else (x - 200, y - 120, 800, 500)
    save(desktop, "context-menu", region)


def shot_snap_layouts(desktop, pictures):
    """The pointer on the maximize button: the flyout below it, the window's
    top right corner around."""
    window = files(desktop, pictures)
    w = desktop.vela.state().window(window)
    # The title bar's buttons are 46 wide, from the right: close, maximize.
    x, y = w["x"] + w["w"] - 46 - 23, w["y"] + 15
    desktop.vela.input("move", x - 200, y + 80, "sleep", "300", "move", x, y, "sleep", "1500")
    save(desktop, "snap-layouts", (w["x"] + w["w"] + 140 - 800, w["y"] - 70, 800, 500))


def shot_panels(desktop, pictures):
    for app, icon, summary, body in (
            ("Files", "folder-download", "Download complete", "photos.zip was saved to Downloads"),
            ("Calendar", "x-office-calendar", "Design review in 15 minutes", "Meeting room 2 · with Sam and Priya"),
            ("Mail", "internet-mail", "Lunch on Friday?", "Priya: there's a new place near the station")):
        notify(desktop, app, icon, summary, body)
        time.sleep(0.4)
    time.sleep(7) # the popups gone, into the notification center
    park_pointer(desktop)
    # Each panel at the bottom right with the wallpaper around it, both
    # from the top of the taller one, side by side.
    shots = []
    with desktop.vela.input_session() as send:
        for key, namespace in (("super+a", "vela-quick-settings"), ("super+n", "vela-notification-center")):
            layer = open_layer(desktop, send, key, namespace)
            shots.append((layer, grab(desktop)))
            send("key", "Escape")
            desktop.vela.wait_for(lambda s, n=namespace: not desktop.layer(s, n), timeout=10, what=f"{namespace} closed")
            time.sleep(0.6)
    # Two pictures of the same corner: a light line between them, as in
    # expressive-clock.webp, rather than a seam in the wallpaper.
    top = max(0, min(layer["y"] for layer, _ in shots) - 24)
    pieces = [image.crop((max(0, layer["x"] - 24), top, image.width, image.height)) for layer, image in shots]
    line = 2
    sheet = Image.new("RGB", (sum(p.width for p in pieces) + line, pieces[0].height), (250, 250, 250))
    x = 0
    for piece in pieces:
        sheet.paste(piece, (x, 0))
        x += piece.width + line
    save(desktop, "panels", image=sheet)


# The pictures of what 0.2 adds: one size, two to a row in features.md.
NEW = (1200, 840)


def link_themes(desktop):
    """This checkout's themes and styles in the session's own
    ~/.config/vela/themes/, which wins over an installed Vela's (as
    theme-pictures.py does)."""
    themes = ROOT / "themes"
    target = Path(desktop.vela.env["XDG_CONFIG_HOME"]) / "vela" / "themes"
    target.mkdir(parents=True, exist_ok=True)
    for theme in themes.glob("*.conf"):
        (target / theme.name).symlink_to(theme)
    for surface in ("taskbar", "startmenu", "notifications"):
        (target / surface).symlink_to(themes / surface)


def shot_themes(desktop, pictures):
    link_themes(desktop)
    window = settings(desktop, "themes")
    center(desktop, window)
    park_pointer(desktop)
    save(desktop, "themes", crop_around(desktop, desktop.vela.state().window(window), *NEW))


def shot_keyboard(desktop, pictures):
    """Adding a layout: Settings draws it before it is added."""
    window = settings(desktop, "keyboard-layouts")
    center(desktop, window)
    w = desktop.vela.state().window(window)
    # "Add a keyboard" at the right of the first row, then the search; the
    # Italian group is the fourth result, and choosing it draws its layout.
    # The list scrolled down to it: the English and EurKEY groups before
    # it only match because they type Italian too.
    desktop.vela.input("move", w["x"] + w["w"] - 60, w["y"] + 188, "sleep", "300", "click", "left",
                       "sleep", "1500", "sleep", "250", "type", "Italian", "sleep", "1200",
                       "move", w["x"] + 350, w["y"] + 432, "sleep", "300", "click", "left", "sleep", "1500",
                       "move", w["x"] + 500, w["y"] + 320, "sleep", "300", "move", w["x"] + 502, w["y"] + 322,
                       "sleep", "300", "scroll", "6", "sleep", "1000")
    park_pointer(desktop)
    save(desktop, "keyboard", crop_around(desktop, w, *NEW))


def shot_start_search(desktop, pictures):
    """"doc": an app, an open window and a Settings page."""
    center(desktop, files(desktop, pictures.parent / "Documents"))
    park_pointer(desktop)
    with desktop.vela.input_session() as send:
        layer = open_layer(desktop, send, "super", "vela-start-menu")
        send("sleep", "250", "type", "doc", "sleep", "1500")
        save(desktop, "start-search", crop_around(desktop, layer, *NEW, bottom=True))
        send("key", "Escape")


def shot_expressive(desktop, pictures):
    link_themes(desktop)
    Path(desktop.vela.config_path()).write_text("theme=vela-expressive\n")
    desktop.vela.command("reload-config")
    time.sleep(2.5) # the shell reads it, the wallpaper's palette applied
    center(desktop, files(desktop, pictures))
    park_pointer(desktop)
    with desktop.vela.input_session() as send:
        layer = open_layer(desktop, send, "super+a", "vela-quick-settings")
        save(desktop, "expressive", crop_around(desktop, layer, *NEW, bottom=True))
        send("key", "Escape")


SHOTS = {"files": shot_files, "snap": shot_snap, "task-view": shot_task_view, "alt-tab": shot_alt_tab,
         "light": shot_light, "lock": shot_lock, "start": shot_start, "context-menu": shot_context_menu,
         "snap-layouts": shot_snap_layouts, "panels": shot_panels, "themes": shot_themes,
         "expressive": shot_expressive, "start-search": shot_start_search, "keyboard": shot_keyboard}


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--build", default=str(ROOT / "build"))
    parser.add_argument("--list", action="store_true", help="list the shots")
    parser.add_argument("--fake-services", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("shots", nargs="*", metavar="shot")
    args = parser.parse_args()
    if args.fake_services:
        fake_services()
        return 0
    if args.list:
        print("\n".join(SHOTS))
        return 0
    unknown = [shot for shot in args.shots if shot not in SHOTS]
    if unknown:
        parser.error(f"unknown shot: {', '.join(unknown)} (--list)")
    build = os.path.realpath(args.build)
    if os.path.commonpath([build, str(ROOT)]) != str(ROOT):
        parser.error(f"--build: not a directory of this checkout ({ROOT})")
    if not os.path.isfile(os.path.join(build, "compositor", "vela-compositor")):
        parser.error(f"--build: {build} has no compositor/vela-compositor; build Vela first")
    if not os.path.exists(FAKETIME):
        parser.error(f"{FAKETIME} is missing: install libfaketime")
    core.check_user_namespaces()
    for name in [shot for shot in SHOTS if shot in (args.shots or SHOTS)]:
        with core.Desktop(Path(build), Still()) as desktop:
            pictures = demo_home(desktop)
            start_fake_services(desktop)
            half_volume(desktop)
            SHOTS[name](desktop, pictures)
    return 0


if __name__ == "__main__":
    sys.exit(main())
