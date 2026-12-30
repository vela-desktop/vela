# Vela lock screen and wallpaper quality

## Lock screen in 0.3

Settings → Personalization → Lock screen previews the clock with the
locker's own painter. It follows the desktop picture by default. A separate
picture lets you keep the desktop private. If that file disappears, the lock
uses the bundled image. The [configuration guide](configuration.md#shell-settings)
describes the overrides. The user picture comes from AccountsService or
`~/.face.icon`, falling back to an initial.

The clock and password form measure the brightest and darkest pixels behind
the text after dimming. They can use dark text on a light picture or add
local shading over mixed detail. On short displays the avatar and name
yield space to the field, messages and [keyboard](keyboard.md). Only the
active display shows the form. It distinguishes a rejected password from
an unavailable authentication service. Both leave the session locked.

Wayland leaves the pointer image undefined when it enters a surface.
On each `wl_pointer.enter`, including when the lock appears under a
stationary mouse, the locker requests the default arrow with that event's
serial through `cursor-shape-v1`. The compositor handles the theme, scale
and [hiding the pointer during touch](touch.md). On compositors without
the protocol the locker keeps the previous behavior.

An output can accept typing while the compositor is still securing other
displays. Enter preserves the text until `ext_session_lock_v1.locked`
arrives. Press Enter again after that event to start authentication.
The locker reports success only after a Wayland roundtrip confirms delivery
of the unlock request. The lock tests cover delayed confirmation, refusal,
a competing `finished` event and failure of that roundtrip.

The battery indicator uses UPower's aggregate device and includes the time
remaining when UPower supplies an estimate while discharging. An absent
device or service leaves the corner empty. Optional clock controls send
the shell the same three playback commands as the media keys. They start
disabled because anyone at the display can use them. The locker never asks
for media metadata.

### Rendering and scheduling

- Commit an opaque frame without waiting for image decoding. Workers
  deliver the sharp picture first, then the blur. Matching physical
  dimensions and scale share one pair of images. A resize or unplug drops
  the old request once its last display lets go.
- Drive the clock-to-login transition from each surface's frame callbacks
  so one sleeping display cannot delay the others. The transition follows
  the session's motion preferences. Clock changes, inactivity and Caps Lock
  use one-shot timers. A logind resume signal realigns the clock.
- A password edit can repaint just the field and feedback once the current
  shared-memory buffer has a complete copy of the static scene. Each slot
  tracks its own revision. A stale slot, active animation or visible keyboard
  gets a full paint. The clipped paint and Wayland damage cover the same
  physical pixels, rounded outwards at fractional scales.

### Verification

The target for steady typing is under 1 ms per offscreen repaint at 4K
with matching pixels against a full repaint of the same scene. On a
Ryzen 9 9950X with the performance governor, GCC 16.2.1
(`-O3 -DNDEBUG -march=x86-64-v3`) and Qt 6.12.1, the median elapsed
microseconds per edit were as follows.

| Output | Scale | Full paint on `1a64e755` | Clipped paint in 0.3 |
|---|---:|---:|---:|
| 1920 × 1080 | 100% | 464 | 63 |
| 1920 × 1080 | 125% | 545 | 111 |
| 1920 × 1080 | 150% | 630 | 165 |
| 3840 × 2160 | 100% | 3417 | 62 |
| 3840 × 2160 | 125% | 3788 | 115 |
| 3840 × 2160 | 150% | 3935 | 166 |

Use the default look, DejaVu Sans, a dark gradient and two alternating
RGB32 images. Cycle the character count from zero to 16 and back twice
to warm up, then time the same 64 edits. Take the median of five process
means, alternating which build runs first. All 192 candidate comparisons
(32 edits at each size and scale) matched a full repaint. This measures
CPU painting alone. Startup, Wayland transfer, presentation and input
latency need separate measurements.

The headless compositor on a Radeon RX 9070 XT (RADV, Mesa 26.3.3) passed
typing, replacement and Escape at 1080p with virtual modes of 60 Hz at
100%, 120 and 240 Hz at 125%, and 144 and 360 Hz at 150%. See
[testing](testing.md) for coverage. Physical displays, VRR, touch hardware,
suspend and a real login still need manual verification.

## Historical blur work

The description below records the original blur change. The 0.3 design
above supersedes its guidance on picture selection, overlays, cache
ownership, input and scope. The blur filter still applies.

> **Status:** Implemented in #149, merged 28 October 2026. **Checked:** 17 November 2026, `d784004`.
>
> **Remaining:** visual validation of the blur on a real Wayland session (see "Manual visual validation before merge"). Physical Wayland scaling and wallpaper selection are separate possible improvements.

**Corrected observation:** the wallpaper appears sharp on the clock screen. The low-detail / overly enlarged appearance is confined to the **password-entry screen**, starting immediately on the transition to Login, not after typing characters.

## Root cause addressed

In `lock/main.cpp`, the Clock mode draws `screen.background`, while Login and Checking draw the cached `screen.backgroundBlurred`. The original `blurred()` downscaled the image five times (to **1/32 per dimension**, e.g. 2560x1440 → 80x45), then upscaled through all the intermediate sizes. It generated heavy deliberate defocus, but the extremely small intermediate image could give the wallpaper a coarse, low-resolution appearance. The implementation also applies a darker overlay in Login (alpha 110 versus 60 in Clock); that difference is unchanged. The drawing has since moved to `lock/drawing.h`, with the same overlay and the same blurred image.

The previously suspected clock-screen SVG antialiasing problem is **not implicated by the corrected reproduction**. Physical Wayland scaling and wallpaper selection remain separate possible improvements, not this fix's scope.

## Implementation

- `lock/wallpaperblur.h` supplies `vela::lock::blurWallpaper()`, called directly from the real lock drawing path.
- Downsample with two filtered half-size steps, stopping at **1/4 resolution** instead of 1/32.
- Apply **three pairs of separable horizontal and vertical box passes** (radius 6 at 1× scale, scaled proportionally and rounded for HiDPI); repeated box blurs approximate a smooth Gaussian defocus (approximately **26 logical pixels** of standard deviation at all normal Wayland scales). Clamped-edge sampling avoids wraparound/edge garbage. Processing is linear per pixel.
- Smoothly upscale **once**, to the original physical output dimensions, and keep the existing small deterministic ±2-channel-level dither to reduce banding.
- Keep the blurred image **cached per output physical size and scale120**, including scale changes with identical physical dimensions, with no blur work for password keypresses, redraws, or authentication-state changes. Preserve full-size sharp `screen.background` for Clock.
- Do not alter the darker login overlay, Wayland lock protocol, input, PAM, or security code.

This fixes the identified extreme-thumbnail reconstruction in the password-screen render path. **Visual improvement on actual hardware must still be confirmed**; blur strength is a UX judgment, not established by unit tests.

## Automated tests

`lock/tests/test_wallpaper_blur.cpp` uses the production header, and `lock/CMakeLists.txt` registers the non-GPU `lock-wallpaper-blur` CTest whenever `VELA_BUILD_TOOLS=ON` and the shell is built. It checks:

1. Original image data remains unchanged; output retains exact physical dimensions, opaque RGB32 format, and deterministic dither.
2. Uniform colors do not shift except for the documented ±2 dither, including tiny/odd-sized inputs.
3. A hard black/white edge becomes a smooth, non-blocky transition, including an explicit upper bound on positive steps.
4. Blur transition width measured in logical pixels stays consistent between 1×, 1.25×, 1.5×, 1.75× and 2×.
5. Gradients are smooth and high-frequency checkerboard texture is strongly attenuated (login blur still intentionally hides sharp details).
6. Null images are handled without crashes.

Run alongside the usual project CTest suite:

```sh
cmake --build build --target vela-lock-blur-tests
ctest --test-dir build --output-on-failure -R '^lock-wallpaper-blur$'
# Optional one-time blur timing on the current machine (1080p / 1440p / 4K):
build/lock/vela-lock-blur-tests --benchmark
```

Timing output is diagnostic only: no fragile fixed millisecond limit is enforced in CI.
The benchmark excludes wallpaper decoding and the initial SVG rendering.

## Manual visual validation before merge

- On a real Wayland session: lock, inspect the sharp clock wallpaper, press a key **without entering any password**, compare the deliberately blurred Login wallpaper, type, enter Checking, Escape/idle back to Clock. No sudden blockiness or additional degradation from typing.
- Compare representative detailed SVG, photography and smooth gradients; inspect transitions, coarse artifacts, bleeding, noise, banding and intentional blur strength.
- Check single/mixed-scale monitors at 1.0, 1.25, 1.5, 1.75 and 2.0; ensure the blurred cache and wl_shm buffer retain the correct **physical** dimensions with no extra compositor upscaling.
- Validate 1440p and 4K memory / one-time generation latency and ensure keystroke redraws do not regenerate blur.
- Verify unlock and PAM behavior unchanged.

## Out of scope

Wallpaper choice consistency with `QSettings`, shared wallpaper loaders, SVG antialiasing on the **clock** page, broader cache invalidation for live wallpaper changes, and compositor buffer-lifetime refactors are independent tasks. These should not block the narrow login-only blur improvement unless hardware testing uncovers a related regression.
