# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""CPU-only integration test, independent of the real-GPU test runner."""

import json
import os
from pathlib import Path
import select
import subprocess
import sys

from harness import PrivateBus, Session, build_option, isolate_from_host, tool
from test_layers import BAR, shell


def driver():
    override = os.environ.get("VELA_TEST_LAVAPIPE_ICD")
    if override:
        return Path(override).resolve(strict=True)
    for root in ("/usr/share", "/etc", "/usr/local/share"):
        for manifest in sorted((Path(root) / "vulkan/icd.d").glob("lvp_icd*.json")):
            icd = json.loads(manifest.read_text())["ICD"]
            version = tuple(map(int, icd["api_version"].split(".")))
            if version >= (1, 4) and "i686" not in manifest.name:
                return manifest
    return None


def check(session):
    if "Mesa Lavapipe, CPU, shared-memory clients" not in session.log_text():
        raise AssertionError("Vela did not select Mesa Lavapipe")
    if build_option("VELA_BUILD_SHELL"):
        for override in (None, "", "0"):
            env = dict(session.client_env, QT_QPA_PLATFORM="wayland")
            if override is not None:
                env["QSG_RHI_PREFER_SOFTWARE_RENDERER"] = override
            subprocess.run([tool("vela-rendering-probe"), "lavapipe"], env=env, check=True, timeout=10)
    session.input("move", 0, 0)
    wallpaper = subprocess.Popen([tool("vela-panel"), "wallpaper", "--color", "123456"], env=session.client_env)
    session.clients.append(wallpaper)
    background = (0x12, 0x34, 0x56)
    session.wait_for(lambda _: session.pixels().at(100, 100) == background,
                     read_state=False, what="the solid SHM wallpaper")
    # Check every pixel, including alpha, with padded strides and two readers.
    subprocess.run([tool("vela-capture-probe"), "pixels", "2"], env=session.client_env, check=True, timeout=10)
    window = session.open_window(300, 240, glass=True)
    session.wait_still(window)
    session.wait_for(lambda _: session.pixels().at(400, 300) != background,
                     read_state=False, what="the translucent window")
    # Window previews need alpha. A portal client can negotiate BGRx for
    # the same window and needs the matching XRGB buffer to be advertised.
    for fmt in ("argb8888", "xrgb8888"):
        env = dict(session.client_env, VELA_SHARE_SHM_FORMAT=fmt)
        share = subprocess.Popen([tool("vela-share"), "ext-window", window], env=env,
                                 stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        session.clients.append(share)
        if not select.select([share.stdout], [], [], 10)[0] or share.stdout.readline() != b"sharing\n":
            raise AssertionError(f"Window capture did not complete with {fmt}")
        share.stdin.close()
        if share.wait(timeout=5):
            raise AssertionError(f"Window capture failed with {fmt}")
    subprocess.run([tool("vela-share"), "screencopy-once"], env=session.client_env, check=True, timeout=10)
    readback = session.state()["readback"]
    if readback["submitted"] or readback["failed"]:
        raise AssertionError(f"Unexpected GPU readback or failed capture: {readback}")
    session.close_window(window)
    session.wait_for(lambda _: session.pixels().at(400, 300) == background,
                     read_state=False, what="restored pixels after the window closed")
    if "Validation Error" in session.log_text():
        raise AssertionError("Vulkan validation reported an error")


def check_blur(env):
    # A colored rectangle alone cannot distinguish blur from plain opacity.
    # Require the sharp bands to become a gradient only under the taskbar.
    pictures = []
    for enabled in (False, True):
        with Session(size="801x601@60", env=env) as session:
            shell(session, blur=enabled)
            pictures.append(session.pixels())
    plain, blurred = pictures
    start = plain.height - BAR
    # Only green alternates between two values. Blue varies with y even
    # on the unblurred wallpaper.
    counts = [len({image.at(400, y)[1] for y in range(start, plain.height)}) for image in pictures]
    if counts[0] != 2 or counts[1] < 12 or plain.rows[:start - 40] != blurred.rows[:start - 40]:
        raise AssertionError(f"Unexpected wallpaper change with taskbar blur, color counts {counts}")


def main():
    manifest = driver()
    if not manifest:
        print("No Vulkan 1.4 Lavapipe ICD installed")
        return 77
    isolate_from_host()
    with PrivateBus() as bus:
        # Restrict the loader to the CPU driver. Vela must find it by itself,
        # without an allocator override, sync_file export or a render node.
        env = {"VK_DRIVER_FILES": str(manifest), "VELA_REQUIRE_GPU": "0",
               "DBUS_SESSION_BUS_ADDRESS": bus.address}
        with Session(size="801x601@60", env=env) as session:
            check(session)
        check_blur(env)
    return 0


if __name__ == "__main__":
    sys.exit(main())
