# The Vela renderer

> **Status:** Accepted. **Checked:** 20 November 2026, `215337ef`.
>
> **Remaining:** S7, color (10 bit, HDR, `color-management-v1`); live blur behind the title bar, when there is a reason ([visual coherence §10](visual-coherence.md#10-later-when-there-is-a-reason)); and later the refresh-rate policy for VRR during animations (§11). The title bar's animated hover came with visual coherence PR 6; the blurred-background cache of S5 was rejected ([visual coherence §9](visual-coherence.md#9-rejected)).

> **Design history:** the stage log and risk register below preserve decisions
> made earlier in development. Descriptions such as “postponed” refer to the
> historical stage, not necessarily the current build. See the [README](../README.md),
> [hardware coverage](hardware.md) and [testing guide](testing.md) for current
> documented support and validation limits.

Design of Vela's own scene and renderer, native to Vulkan. It is the foundation
of milestone 2 (blur, rounded corners, shadows) and of everything that comes
after. This document came before the code: the decisions were made here, and
the code follows them.

The fundamental choices are approved (§2, also summarized in §13). Stages
**S0–S6 are done** (§11): Vela's scene and renderer are the only ones, apps
reach the screen bit for bit at every scale, each frame is drawn as late as
possible before the vblank, windows have rounded corners and shadows, the
shell's panels have acrylic blur, Qt/KDE apps have Vela's title bar, and an
app whose GPU is late never makes the screen wait (§7.3).

## 1. Goals

On any PC, Vela must be the most fluid and the sharpest desktop around. For the
renderer this means, in order of importance:

1. **Perfect sharpness at any scale.** At 100%, 125%, 150%, 175% and 200%, the
   text and lines of a well-written app must reach the screen **pixel for
   pixel**, with no resampling at all. No blur from scaling, no one-pixel line
   turning into two gray lines, no "shimmering" of windows while they move.
2. **Fluidity at any refresh rate.** 60, 75, 120, 144, 165, 180, 240 and 360 Hz,
   and VRR. Animations must take the same time on every monitor and use every
   frame the monitor offers. No constant tuned for one refresh rate.
3. **Minimal latency.** As little as possible from a mouse movement or a key
   press to the pixel on screen: draw as late as possible before the vblank,
   not as soon as the previous vblank arrives.
4. **Lightness.** Only what changes is drawn; with no changes, the GPU sleeps.
   Effects cost in proportion to how much of them is visible.
5. **Windows 11 effects and beyond:** live blur, rounded corners, shadows, all
   antialiased and sharp at every scale.

## 2. Decisions taken

| Decision | Choice | Consequence |
|---|---|---|
| Scene | **entirely our own**, not `wlr_scene` | what `wlr_scene` did (damage, feedback, scanout...) we do ourselves, and do better (§5) |
| Graphics API | **Vulkan only**, version **1.4** | prefer a GPU, allow Mesa Lavapipe on the CPU (§7.1) |
| Towards wlroots | our renderer also presents itself as a **`wlr_renderer`** | what wlroots draws by itself (hardware cursor, screencopy, output captures, uploading app buffers) uses our device and our shaders; no second renderer (§7.2) |
| Blur | **always live** | whatever is behind gets blurred on every frame in which it changes; it must be cheap by construction (§8) |
| Default scale | **chosen by Vela from the monitor's DPI**, in 25% steps | like Windows; the user can change it (§3.8) |
| X11 apps at fractional scale | **drawn 1:1 in the pixels of their output**, scaling themselves with Xft.dpi (October 2026; before, upscaled by the compositor) | games find the native resolution; an app that ignores Xft.dpi looks smaller (§3.9) |
| Battery | **no reduction of effects** | modern laptops handle everything; no automatic "power saving" mode (§8.3) |
| VRR | **postponed** at first, but the design must not rule it out; now per output, for games by default | §4.4 |
| Vela's title bar | **designed here**, drawn by the compositor | §9 |
| Title bar tint | **derived from the wallpaper**, like Mica | §9.4 |
| Title bar font | **KDE's**, for now | §9.5 |
| Icons | Prefer SVG for theme icons, drawn at the exact physical size | §9.6 |

wlroots remains the "plumbing": backends (DRM/KMS, session, libinput, nested,
headless), `wlr_output` (modes, atomic commits, VRR), the protocols (xdg-shell,
layer-shell, seat, dmabuf, syncobj, fractional scale, presentation, ...) and the
`wlr_buffer` abstraction. **Scene, drawing, frame timing and policy belong to
Vela.**

## 3. Coordinates and scale: the heart of sharpness

Most desktops get this wrong. Vela's rules:

### 3.1 Two spaces, a single conversion point

- **Logical space** (`double`): where windows, animations, layouts and input
  live. One logical unit = one pixel at 100% scale.
- **Physical space** (`int`): the real pixels of each output.
- The logical → physical conversion happens **in one place only**, per output,
  at drawing time. Never earlier, never twice.

### 3.2 Round the edges, not position and size

A logical rectangle `[x, x+w)` becomes physical as
`[round(x·s), round((x+w)·s))`. Rounding position and width separately produces
one-pixel gaps between side-by-side windows (snap!) or overlaps. With edges, two
rectangles adjacent in logical space always stay adjacent in physical space.
Halves round up on both sides of 0 (`floor(v + 0.5)`, not `lround`): a rectangle
moved by whole pixels moves by as many and keeps its size, also when it crosses
the output's left or top edge.

### 3.3 1:1 buffers, no resampling

- Each surface receives the exact preferred scale through `fractional-scale-v1`
  (in 120ths: 125% = 150/120, 150% = 180/120, 175% = 210/120, all exact) and,
  with `viewporter`, draws a buffer as large as its **physical** area.
- The renderer recognizes when a buffer maps 1:1 onto the physical pixels it
  falls on, and then copies it **without filtering** (nearest sampling, integer
  coordinates): the result is bit for bit the app's buffer.
- Only when the sizes don't match (old apps with integer scale, scale
  animations) is there resampling: Catmull-Rom bicubic for upscaling, and
  bilinear for downscaling (mipmaps deferred for future scale animations, see
  S2 below).

### 3.4 Positions snapped to physical pixels

**How it is done (S2).** An image whose buffer is as large as its physical
area (up to rounding) snaps to the nearest physical pixel and occupies exactly
the buffer's pixels: 1:1 copy, nearest sampling. Rounding the two edges
separately at 150% sometimes gave a box one pixel larger than the buffer, and
the whole window went through the filter. The rule is the same *whoever drew
the image*: an app's surface, or the compositor's own images (the title bar's
title, icon and glyphs, the pieces of a snapshot at scale 1). Applied to
surfaces only, the same text was sharp in an app and, at some window
positions, filtered in the bar ([visual coherence](visual-coherence.md) D1).

The **physical** position of each window (the origin of its main surface) is an
integer. Animations compute fractional logical positions and pass them to the
scene unrounded: on every frame the origin snaps to the nearest physical pixel,
once, in `scene/frame.c`. Rounding to logical units first would round twice: at
125% a movement would advance by 1 and 2 pixels alternately. No text
"trembling" by half a pixel during a movement. Only scale transforms (opening,
minimizing) resample, and only for their short duration.

### 3.5 Well-chosen logical sizes

**How it is done (S2).** Snap, maximize and fullscreen start from the area in
physical pixels (halves are split in pixels); the window's logical position is
the exact one, fractional if needed, and the integer size is chosen so that the
client's buffer (round(size × scale) in 120ths) covers exactly those pixels.
When that is impossible (at 150%, 2560 pixels would be 1706.67 units), the extra
pixel spills **off screen** if the area touches an edge with no other output next
to it; otherwise it stays one pixel inside, without overlapping anything else.

With fractional scales a window can have a logical size that does not become a
whole number of physical pixels. When the compositor **decides** a size
(maximized, snapped, fullscreen), it chooses it so that the physical edges fall
exactly on the edges of the area: start from physical pixels and go back to
logical, not the other way around. A half-screen snap on a 2560 px monitor at
125% is 1280 physical pixels per side, not "1024 logical and then we'll see".

Snapped halves and quarters share a single divider per axis of the usable
area. If the rounded midpoint cannot fit both buffers exactly, Vela gives
the first half one more pixel when that makes **both** sizes exact. At
175% on a 1920 px output, 549 and 548 logical units produce 961 and 959
pixels. This keeps both outer columns visible and the two windows adjacent.
If neither split fits, the original midpoint and the edge policy above
still apply.

### 3.6 Multiple outputs with different scales

- Each output has its own scale; a window straddling two outputs gets as its
  preferred scale that of the output showing the larger part of it, and is
  resampled with the quality filter on the others.
- The cursor has the right size on every output (cursor theme loaded for every
  scale in use).

When committing a new scale (0.3.0, #370), the first frame uses the pending
scale while wlroots still reports the old one. The [surface report](../compositor/src/scene/surface.c)
therefore caches the committed scale alongside coverage. On the next frame,
unchanged overlap and visibility alone cannot suppress a scale update.
Otherwise a stationary client can keep the previous buffer until the next
mode change. The [live scale tests](testing.md#sharpness-testing) exercise
both client notification and [icon placement](visual-coherence.md) inside Qt.

On the 0.3 branch Vela resizes fullscreen Wayland windows after the
entire display layout has settled. It compares the new dimensions with
the last size requested from the client. This lets a preview rollback
supersede a resize even while the old buffer is still visible.
When an output disappears, Vela moves the normal
frame along with a maximized, snapped or fullscreen window. It remembers
the normal position relative to the original output so Restore works on
the remaining display. It fits the saved size only on Restore, so a
temporary move to a smaller output preserves the original dimensions.
If the usable area shrinks, Restore fits the entire frame, including
Vela's title bar. On an unchanged layout it preserves a window that
straddles two monitors. A preview can give two different monitors the
same coordinates in succession, so rollback tracks the original output
by name. Keyboard Move and Size also remember where they started.
Escape uses that output's current origin or fits the frame on a remaining
output. Removing the display under a drag ends the drag. Moving the
display keeps the drag attached to the same point. The hotplug tests in
[`test_outputs.py`](../tests/functional/test_outputs.py) check actual frame
coordinates because a window outside the layout can still report the
output under the pointer.

On the 0.3 branch a floating window also needs a reachable top edge.
When a move ends, a window returns to its normal size or the layout
changes, Vela checks each output's usable area separately. The desktop's
bounding box can include gaps between monitors. Keeping the whole frame
inside one monitor would prevent intentional overhang and straddling.
Instead, Vela keeps at least 32 × 16 logical units of the title within
reach on one output, reduced for small windows and displays. It excludes
the icon and caption buttons where space permits. For client decorations
it uses the top of the visible frame, excluding shadow margins. The check
also runs when a title appears or a client confirms a different size.
The [interaction tests](../tests/functional/test_interaction.py) check
mouse and keyboard moves. The output tests remove the monitor carrying
just the title and check input over a fullscreen window after recovery.

A restore or resize can change the scene before the Wayland client
has drawn the requested size. Until the client commits that configure
or a later one, Vela uses the requested size to choose the output, save
the next restore frame and pick a resize corner. Reading the old tile's
size could put the window center on a neighboring display. After the
commit, the client's actual size takes precedence. If the client adds
its shadow margins back, Vela moves the surface origin to keep the
visible frame in place, including during a drag.

The saved frame keeps fractional positions and native X11 dimensions.
For example, at 125% both 402 and 403 physical pixels round to 322
logical units. A restore or cancelled resize must keep the original
pixel count. When the usable area shrinks, Vela fits the precise frame
before rounding. The [window tests](../tests/functional/test_windows.py)
pause a client between shortcuts and the
[X11 tests](../tests/functional/test_x11_native.py) check native pixels.

### 3.7 The shell

(S2: Qt 6 already uses `fractional-scale-v1` and the PassThrough rounding policy
by default; verified sharp at 125% nested in KDE.)

The Qt shell uses `fractional-scale-v1` and `viewporter` for layer-shell
surfaces too (Qt ≥ 6.5), with `QT_SCALE_FACTOR_ROUNDING_POLICY=PassThrough`. The
theme's measurements are logical; borders and thin lines must be drawn aligned
to physical pixels.

Vela's Qt Quick applications explicitly call
`vela::rendering::configureApplication()` (in `common/src/renderingpolicy.cpp`)
before constructing `QGuiApplication` or any Quick window. This is *not*
a side effect of importing/linking `Vela.Controls`. Shell, Settings, Files,
the polkit prompt and their Quick Test runners use the same policy.

There are two **independent** decisions: `configureTextRenderer()` selects
scalable `QtRendering`, while `configureGrayscaleAntialiasing()` requests
grayscale distance-field coverage for translucent surfaces. The latter is a
Qt process setting (`QSG_DISTANCEFIELD_ANTIALIASING=gray`): it avoids RGB
fringes without assuming a display's subpixel order or rotation, but respects
any explicitly supplied value. Vela's external process launch helper restores
the original environment, so this setting cannot leak into apps opened from
the taskbar, Files, Settings or notification links.

The same renderer and font metrics apply at rest and during motion. Do not switch
to `NativeTextRendering` when motion stops: that changes font metrics, and the
native renderer caches rasterized glyphs which snap and stretch when a parent
is scaled (for example, Start's app tiles on either mouse button press) or placed
at fractional coordinates while scrolling. This happens inside the Qt surface,
before the compositor copies its buffer, so compositor pixel snapping cannot
repair it. Qt documents this restriction for
[`Text.NativeRendering`](https://doc.qt.io/qt-6/qml-qtquick-text.html#renderType-prop).

The normal distance-field quality is retained: increasing it consumes more glyph
cache memory without addressing bitmap snapping or RGB fringes. **Exceptions
are per component**, using `Text.renderType` when a measured, documented case
requires it. A small stationary label could use `NativeRendering` only if
it never scrolls on fractional coordinates or inherits a scale transform.
Very large headings may use `CurveRendering` after a GPU benchmark; it is
not the default for desktop labels. Do not dynamically switch renderers
when motion starts or ends, and do not add a custom compositor text pipeline.
The pixel regression test is described in
[testing](testing.md#qt-quick-text-rendering).

`setTextRenderType()` is process-wide, so a library can undo this choice. KDE's
platform theme selects a Qt Quick Controls style of its own, which a generic
`import QtQuick.Controls` loads. That style's Kirigami plugin then calls
`setTextRenderType()` again: native text when the application's scale is a whole
number, which on Wayland includes outputs at 125% and 150%. One such import in the
shared `Dialog` left all of Files with native text. QML in Vela therefore imports
`QtQuick.Controls.Basic` or `QtQuick.Templates`. `QtQuick.Dialogs` uses the generic
import inside Qt, so only Settings has it: it selects the Basic style before loading
any QML. The `qml-controls` lane ([static checks](static-checks.md#lanes)) and
`DesktopStyle` in [`functional-apps`](../tests/functional/test_apps.py) keep it so.
Selecting Basic in every process instead would link Files to Qt Quick Controls
at startup only to guard against an import it doesn't need.

Qt Quick text configuration must stay inside the Vela process. C++ external
program launches use `vela::process::startDetached()` or an
`ExternalProcess` (both in `common/src/processlaunch.h`), not raw
`QProcess::startDetached()`. Links use `System.openUrl()` to reach the
same path. A user-supplied antialiasing override is retained in child processes.
The `vela-process` library owns private environment defaults and external launch
environments using Qt Core only (`common/src/processenvironment.cpp`). Rendering
registers its default with that library; launchers and non-UI models do not
depend on the Qt Quick rendering policy. Environment changes made after startup,
including activation tokens, are retained when launching a child.
Each managed or detached launch refreshes that environment, including when an
`ExternalProcess` instance is reused after a token change.
The `process-launch-environment` integration test verifies real children;
packaging tests prohibit UI launchers that bypass the wrapper. The RHI glyph
test requires Qt 6.6+; Vela's build already needs Qt 6.7 (its translations use
Qt 6.7's Linguist tools, [development](development.md#build)).

### 3.8 The default scale

Like Windows, Vela chooses the scale of each output by itself the first time it
sees it; the user can then change it (Settings, and `VELA_SCALE`).

- DPI = diagonal in pixels / diagonal in inches (physical size from the EDID).
- Scale = DPI / reference, rounded to the nearest 25%, between 100% and 300%.
  The reference is 96 DPI for external monitors and 105.6 (96 × 1.1) for
  internal laptop panels, which are looked at from closer up.
- Missing or absurd physical sizes (projectors, TVs, some adapters): 100%.

Results of the formula on typical screens (a starting point, to be tuned with
real monitors):

| Screen | DPI | Scale |
|---|---|---|
| 24" 1920×1080 | 92 | 100% |
| 27" 2560×1440 | 109 | 125% |
| 32" 2560×1440 | 92 | 100% |
| 34" 3440×1440 | 110 | 125% |
| 27" 3840×2160 | 163 | 175% |
| 32" 3840×2160 | 138 | 150% |
| 15.6" laptop 1920×1080 | 141 | 125% |
| 14" laptop 1920×1200 | 162 | 150% |
| 16" laptop 2560×1600 | 189 | 175% |
| 14" laptop 2880×1800 | 243 | 225% |

### 3.9 X11 apps

X11-only apps (Xwayland) don't know about fractional scaling. The first
decision was to let them draw at 1× in logical units and upscale them: right
size, slightly blurry. But Xwayland builds its RandR modes from the output's
logical size, adding only smaller ones: on a 2560×1440 monitor at 125% a game
could choose 2048×1152 at most, never the native resolution. Decision (October
2026): **the X11 root is in the outputs' pixels**, as with Plasma's "apply
scaling themselves".

- **Xwayland's own xdg-output** (`x11_root.c`): wlroots' one, with logical
  sizes, is hidden from Xwayland by the global filter, which sees one of ours
  instead; every other client is unchanged. Each output is as large as its
  pixels (after rotation): RandR offers 2560×1440, and the root is 2560×1440.
- **Placement in the root** (`x11_space.c`): each output's origin is its
  logical one, from the layout's top-left corner, multiplied by the largest
  pixel density. Outputs never overlap; next to one with a smaller scale there
  can be a gap, which nothing can be put in. With 1080p at 100% above 1440p at
  125% the root is 2560×2790, with the 1440p at (0, 1350).
- **Each X11 window is in pixels of its output** (normally the one holding the
  center of its frame, or of its rectangle in the root for menus): one X11 pixel is
  1/scale logical units. The surface has that *density* (`scene/surface.h`),
  which the drawing (§3.3: a fullscreen game is a 1:1 copy, and goes to direct
  scanout), hit testing, the implicit grab, pointer constraints and relative
  motion all apply. Maximized and snapped sizes are logical and become pixels.
  A window moved onto an output with another scale keeps its logical size.
  For fullscreen X11 windows, 0.3 uses the frame origin to select the output
  while the client is still resizing. It sends the exact RandR dimensions
  directly. Rounding through logical units could turn 2560 pixels at 150%
  into 2561 and shift the game left by one pixel. The next monitor can
  start at logical x = 1706. Vela selects the fullscreen output before
  converting surfaces to pixels. This preserves the last native column
  and prevents the adjacent game from drawing over it. Stacking and
  pointer input follow the same output boundary. The
  [native X11 tests](../tests/functional/test_x11_native.py) check RandR
  geometry. The [fullscreen tests](../tests/functional/test_fullscreen_stack.py)
  also check pixels and clicks on both axes.
- **Xft.dpi** = 96 × the largest scale, appended on a line of its own to the
  root's resources (`RESOURCE_MANAGER`) when the window manager starts, before
  Xwayland accepts other clients, and when that scale changes. A client that
  replaces the resources without Xft.dpi (xrdb -load) gets it back; one the
  user sets stays. Toolkits (Qt, GTK, Xft) scale by
  it; an app that ignores it looks smaller at scales above 100%. With mixed
  scales one value can't be right everywhere: on outputs with a smaller scale
  X11 apps look larger.

The X11 cursor is still the size of the logical one, upscaled like before.

### 3.10 How we prove it

Automated tests (headless session + `vela-screen-dump`) with a **test client** that
draws "nasty" patterns: alternating one-pixel lines, checkerboards, 1 px text.
At every supported scale the test compares the pixels on screen with the
client's buffer **bit for bit**, also after moving, snapping and maximizing it.
A single differing pixel fails the test.

### 3.11 The magnifier

The magnifier (Accessibility, Win+Plus) is not an effect applied to the
finished image: the output under the cursor builds the scene starting from
another point of the layout and at a larger scale (`vela_output_frame_set_magnifier`).
Each surface is therefore drawn from its own buffer at the magnified size, with
the bicubic filter of §3.3, and text stays more readable than when enlarging
pixels that were already drawn. Damage is found by comparing with the previous
frame (§6): moving the zone changes everything. The cursor goes where the point
it indicates is shown (`wlr_output_cursor_move`); the zone follows it when it
reaches the edges, and a change of magnification keeps the point under the
cursor still.

## 4. Time and frames: any refresh rate

### 4.1 One clock per output

Each output has its own frame cycle, independent from the others: a 60 Hz and a
240 Hz monitor connected together each work at their own pace.

### 4.2 Animations look to the future

Originally, animations used the moment the "frame" event arrived. The renderer
instead uses the **predicted presentation time** of the frame being drawn (last
real vblank + period, from the backend's presentation feedback). This way motion
is correct to the frame, even at 360 Hz, even with VRR, even when a frame arrives
late.

**Each output samples its own time; the wall clock retires**
([visual coherence](visual-coherence.md) §6.2). Every frame is "tick, then
flatten", synchronously: the tick writes the animated state at *that output's*
predicted presentation time into the shared scene, and the output reads it at
once. Outputs have different leads over the wall clock (frame budget plus
learned latency), so the state may go back from one output's frame to the
next: that is correct, each shows its own moment. What can't be undone
(destroying a closing window's snapshot, giving the outgoing desktop's windows
back to their layer, ending a window's open animation) happens only once the
wall clock has passed the animation's end: every frame still to come, on any
output, is presented after it. Until then the ticks keep writing the final
state. A single clock that never went back would make a fast output draw a
slower one's future and then repeat the same state: a stutter on the fastest
monitor.

**Frames without changes wait for their vblank.** While an animation runs,
every output is asked for frames, also those where nothing changes. Such a
frame delivers nothing; the next one is planned from the vblank it stood for,
not at once. A frame asked for while an output is drawing (the ticks ask every
output, that one too) is planned by that frame's vblank.

**Output latency is learned** (discovered in S0). Several vblanks can pass
between handing over a frame and its appearance: 1 or 2 in a window nested in
KWin, depending on how KWin is working; on some drivers or with some planes, on
hardware too. The `FrameClock` compares each presentation with the prediction:
if the last 8 measurements agree on an offset of N whole periods, it adds N to
the latency. Measured in S0: at 180 Hz nested in KWin, after learning, a mean
error of 1 µs.

### 4.3 Drawing late (late latching)

The renderer measures how much CPU+GPU time a frame needs (the recent maximum)
and starts drawing **that time plus a margin before the
vblank**, not right after the previous vblank. Input and animations sampled
later = lower latency. If the estimate is wrong and a vblank is missed, the
margin grows by itself.

**How it is done (S3).**

- **The cycle.** When the backend says "frame" (at the vblank after a
  submission, or immediately if the output was idle), `FrameClock::plan` chooses
  the vblank to draw for, the first one reachable by starting at least "cost +
  margin" before it, and a timer (`timerfd`, with the process timer slack at
  1 ns) wakes the compositor at that moment. Requests arriving in the meantime
  (app commits, input) end up in the same frame.
- **The cost** of a frame is measured from the moment it was supposed to start
  to the moment it was ready: commit done *and* GPU finished. The GPU's end is
  read with GPU timestamps (`vkCmdWriteTimestamp2`) brought onto
  `CLOCK_MONOTONIC` with `VK_KHR_calibrated_timestamps`. Without calibrated
  timestamps, the duration of the GPU work plus the commit is used. The cost
  used on hardware is the maximum in a ring of 64 measurements over the
  last second, retaining at least the last eight when available.
  On Lavapipe the commit includes the synchronous Vulkan work and the
  copy to the output buffer. Use the maximum of the last four deliveries.
  On headless outputs at 75 and 180 Hz, one slow restore on the first
  output could leave its next animation starting over 20 ms in the future.
  The faster output repeatedly sampled the initial position. A shorter
  history lets the prediction recover while still reacting immediately
  to a new slow frame.
- **The margin** starts at 1 ms. A frame that shows up late
  makes it grow immediately (+max(0.25 ms, period/10)); then it comes back down
  by 0.25 ms per second. The first second after startup or a mode change doesn't
  count (allocations and modesets make a few frames late, once). The budget
  (cost + margin) never exceeds "period − min(0.5 ms, period/4)": right after a
  vblank there is always time for the next one, so the refresh rate is never
  halved.
- **Later input on a steady output (0.3).** Vela selects the vblank with the
  full budget. After warmup, 64 consecutive on-time presentations with
  calibrated GPU completion times let it start drawing closer to that same
  vblank. For each frame it subtracts the measured cost from the original
  budget, so a later start does not count against the next frame twice.
  An early presentation also subtracts the time lost to the earlier vblank.
  The smallest spare time in the last 64 frames must cover 750 µs plus
  the reduction. The reduction grows by at most 10 µs per frame and is
  capped at 250 µs or 4% of a refresh period, whichever is smaller.
  A close call immediately limits it. A missed or discarded presentation,
  missing timing, a mode change or a gap in presentations requires fresh
  evidence. The first frame after idle keeps the full margin. Each output
  learns independently, without a new timer or extra GPU work. An explicit
  `VELA_LATCH_MARGIN` sets a minimum and disables the reduction.
- **Who is late.** If the frame arrives late and the margin can still grow, the
  delay is ours (margin). If the margin is already at its maximum, the delay
  belongs to the output and is learned as latency (§4.2). Once a higher latency
  is learned, the extra margin is reset.
- **Never a commit without a buffer.** With DRM a commit without a buffer
  blocks: it stops the compositor until that output's vblank. When there is only
  the cursor to move, a buffer is submitted anyway (with empty damage, drawing
  costs almost nothing). Frames are requested without
  `wlr_output_schedule_frame`, which would mark the output as needing a commit
  even when nothing changes on it. This came up in the first test from a TTY: a
  75 Hz monitor next to the 180 Hz one blocked for ~12 ms on every movement and
  dragged the 180 Hz below 60 fps.
- **Priority.** The main thread asks for realtime scheduling (`SCHED_RR` at
  priority 10, not inherited by the shell and apps; it needs `RLIMIT_RTPRIO` or
  `CAP_SYS_NICE`, and `VELA_REALTIME=0` turns it off). The GPU queue asks for
  high priority (`VK_KHR_global_priority`), which amdgpu only grants with
  `CAP_SYS_NICE` (as for `kwin_wayland`); without it, it stays normal.
- **The virtual vblank** of the headless backend simulates a real output: a
  frame appears at the first vblank at which it was ready (the GPU must have
  finished too); if it wasn't, the previous one stays and the vblank is missed.
- **The statistics** (`VELA_STATS=1`, every 2 s) report: cost, margin, average
  time **from drawing to light** (the latency the compositor adds to input and
  animations), prediction error, missed vblanks. `VELA_LATCH=0` turns late
  latching off for comparison.

Measurements (headless, vkcube, RX 9070 XT): from drawing to light 1.1–1.9 ms at
every refresh rate between 60 and 360 Hz, against a whole period without late
latching (2.78 ms at 360 Hz, 16.7 ms at 60 Hz).

With the adaptive margin in 0.3, the absolute 250 µs limit alone left
too little room at 360 Hz. In one headless trial a frame started 230 µs
later and finished 130 µs late. The 4% limit allows only 111 µs at 360 Hz.
With both limits, Vela scheduled drawing on average 214, 215 and 107 µs
later than the same plans with the full margin at 60, 180 and 360 Hz
respectively (ten windows and an animated client, RX 9070 XT, RADV 26.3.3).
In a separate 180 Hz test with 3,400 virtual key events concentrated
near the cutoff, randomizing the start time per frame increased the
share shown at the target vblank from 43.5% to 53.2% (equal weight per
input offset). Three frames missed with adaptation enabled and none
with it suppressed. Physical display timing still needs verification (§12).

**Nested in KWin** the margin adapts to the host. KWin at 180 Hz composites right
after the vblank, so the margin rises to its maximum and drawing happens as soon
as the frame callback arrives. Isolated frames (text typed into a window) now
have the same exact prediction as animations: an error of 0.001 ms, against up to
one period in S1.

### 4.4 VRR

With VRR there is no fixed vblank: the monitor refreshes when the frame arrives,
within its limits. Animations stay correct thanks to §4.2 (predicted
presentation time, not "a fixed period").

- **When**: the choice is in vela.conf ("variable-refresh"): `games`
  (default: only with a fullscreen app on that output, like KWin's "Automatic",
  because with some monitors the desktop flickers), `always` or `no`;
  `VELA_VRR=1/0` wins. Each output's frame cycle checks on every frame whether it
  should be on or off and puts it in that frame's commit (tested first: if the
  monitor doesn't accept it, this is remembered and not retried).
- **How**: with a game in direct scanout (§5.3) the frame is submitted as soon as
  the game commits, without planning late latching (§4.3) on a vblank that
  doesn't exist; otherwise the cycle stays the usual one, which with VRR on and
  regular frames behaves as at a fixed refresh rate.

### 4.4.1 Tearing

A fullscreen game can ask with `wp-tearing-control-v1` to show each frame as soon
as it is ready, even mid-screen. This is only granted in direct scanout (§5.3),
with DRM's asynchronous page flip (`tearing_page_flip`); if the driver doesn't
accept it, the frame goes with the vblank as usual. While it lasts, that output's
frame cycle doesn't plan late latching (§4.3): it draws (that is, submits the
game's buffer) as soon as the game commits. It is turned off in Settings
("tearing" in vela.conf) or with `VELA_TEARING=0`.

### 4.5 Frame callbacks and feedback

- `wl_surface.frame` is sent right after the frame commit, only to the
  surfaces visible on that output; a surface on two outputs follows the "main"
  output (the one with the larger part; on a tie, the faster one).
- `wp_presentation` receives the real presentation times.
- Hidden surfaces (covered, minimized, on another workspace) don't receive
  callbacks: apps stop drawing and consuming.
- Except X11 windows that no output paces: minimized, fully covered, on
  another workspace or flying back from the taskbar. Xwayland doesn't stop an
  X11 app when callbacks stop: it waits up to a second for each frame. A game
  that keeps running while hidden (a splash video, for example) stalled a
  second at a time, its music repeating. Such a window gets a callback 33 ms
  after each commit that asks for one (`xwayland.c`, through the scene's
  `unpaced` hook), so about 30 Hz while it draws and nothing while it doesn't.
  Partly covered windows keep following their output.
- Measured headless on an AMD RX 9070 XT (RADV, Mesa 26.3.2), Xwayland
  24.1.15 and wlroots 0.20.2, with `vela-x11-present` flipping (December
  2026). The wait per frame went from 1000 ms to 33 ms for a minimized window,
  a window fully covered by a fullscreen one, and a window on another
  workspace. Right after a restore it is 33 ms. A visible window stays at
  16 ms on a 60 Hz output.
- Cost. A hidden X11 window that draws nothing costs nothing: 0 voluntary
  context switches a second in the compositor. A fixed 30 Hz timer, tried
  first in PR #387, measured 30.2 a second for as long as any X11 window was
  minimized. A hidden app that keeps drawing now does so at up to 30 frames a
  second instead of 1, and the compositor wakes once per frame. This replaces
  the earlier note that covered windows were already paced by Xwayland at
  17 ms: measured, they waited 1000 ms like minimized ones.

## 5. The scene

### 5.1 What it contains

- **Windows** (xdg toplevels), **shell surfaces** (layers), **popups**.
- **Vela's nodes**: rectangles, snapshots (closing and minimizing animations),
  snap previews.
- Each node has a position relative to its parent, an opacity (multiplied by
  the ancestors') and visibility; no transform: a snapshot that scales resizes
  its pieces. The one exception is a tree's **stretch** (`struct vela_stretch`),
  while a window morphs into another frame: what lies in one rectangle is drawn
  in another, surfaces included, still live, with their blur and their frame
  callbacks. Only drawing changes: input, positions and captures of the window
  don't. A **tree** can have a shape: its children clipped to a **rounded
  rectangle**, with a shadow below. Background blur belongs to app surfaces
  (the protocol, §8.3).

### 5.2 Surfaces are read live

The scene **does not copy** an app's tree of surfaces and subsurfaces: at drawing
time it walks it directly from wlroots (`wlr_surface`, `wlr_subsurface`,
synchronized states already resolved by wlroots). Less duplicated state = fewer
bugs. The scene only keeps what is ours: position, effects, animations.

What is live is always ready: a commit whose buffer the app's GPU hasn't
finished drawing doesn't become the surface's current state until its fence is
signaled (§7.3). Reading the current state never means waiting for an app.

### 5.3 What `wlr_scene` did and we now do

| Task | How | Status |
|---|---|---|
| Buffer import | shm → our texture, re-uploaded only where the app drew (reusing wlroots' `wlr_client_buffer`); dmabuf → direct import (§7.3), kept while the buffer is in use | ✔ S1 |
| Damage | on every frame the flattened scene is compared with the previous frame (elements that appeared, disappeared, moved, changed, rose above others); surface content comes from commits, with the app's precise damage; buffer age with `wlr_damage_ring` | ✔ S1 |
| Occlusion | what is covered by opaque regions is not drawn and receives no frame callbacks | ✔ S1 |
| Frame callbacks, presentation | §4.5: only to visible surfaces, from the output showing the larger visible part | ✔ S1 |
| Output enter/leave | for each surface and subsurface, from the outputs it falls on; a surface hidden everywhere receives no leave (when it reappears nothing changes for the app) | ✔ S1 |
| Preferred scale | from the output showing the larger part (§3.6), integer and fractional | ✔ S1 |
| Captures | windows (`ext-image-capture`, Alt+Tab previews): the renderer draws only that window; outputs (screencopy, `ext-image-copy-capture`): through our `wlr_renderer` | ✔ S1 |
| Snapshots | locked buffers drawn as scene nodes | ✔ S1 |
| Cursor | hardware, through wlroots (with our renderer); drawn by us when there is no cursor plane | ✔ S1 |
| dmabuf feedback | per surface: the scanout tranche when the window is fullscreen (after 30 consecutive frames as a candidate, like `wlr_scene`), the default one again when it stops | ✔ S3 |
| Direct scanout | a single visible, opaque surface (format without alpha, or an opaque region covering everything) covering the output 1:1 with its transform, with no cursor drawn by us and no capture in progress → its buffer goes straight to the primary plane; with explicit sync the backend waits for the acquire point and signals the release when it stops showing it | ✔ S3 |
| YUV formats (video) | NV12 and similar, with conversion in the shader | S7 |

### 5.4 Region ownership

Starting with 0.3.0, Vela computes damage, opaque coverage, blur, upload
areas and capture updates in C17. `region.c` stores half-open rectangles in
horizontal bands. The rectangles never overlap, so a pixel under a
translucent surface is blended once. The Vulkan pass clips each quad directly
to those rectangles and joins identical adjacent bands after clipping.
Projection merges small groups pairwise to avoid reprocessing the entire
region for each transformed rectangle.

Occlusion needs the visible pixel count for each element. Subtracting the
area of each disjoint overlap with the opaque coverage gives that count
without building a temporary region, even when the element has many holes.
If coverage breaks, the compositor keeps the remaining elements visible
and retries the frame. A full redraw alone cannot recover a dropped element.

The two strips between the corner squares of a rounded window are opaque
where the content is opaque. Damage wholly inside either strip needs no
shadow. In buffer coordinates the compositor can also skip decorations
outside the damage bounds. Client surfaces still reach the render pass
so it can collect acquire waits even when clipping removes every pixel.

wlroots 0.20 exposes Pixman regions for surface state, buffer age, cursor
drawing, capture events and render callbacks. `region_wlr.c` converts those
at the interface, copying the coordinates into owned storage. Pixman remains
a build and runtime dependency there. The CPU-only cursor and capture-watch
fixtures use wlroots' software renderer. Desktop rendering always uses Vela's
Vulkan renderer. The [allocation policy](memory-allocation-policy.md)
describes the full redraw and lock guarantees when a region fails.

`compositor.region` checks the geometry against an independent pixel grid.
The frame-path and damage-fallback tests exercise fragmented clips, output
transforms, memory failures and recovery. Verify partial redraws against
whole frames on a GPU with the functional layer and output rotation tests.

## 6. The frame, step by step

For each output, when the time comes (§4.3):

1. **Time**: the predicted presentation time is computed; animations advance to
   that moment.
2. **Draw list**: the scene is flattened, from bottom to top, into a list of
   "quads" in that output's physical coordinates: texture or color, rounded
   clip, opacity, transform, filter (nearest if 1:1, quality otherwise),
   effects.
3. **Occlusion**: whatever is completely covered by opaque surfaces is discarded
   (opaque regions declared by clients + our own opaque nodes).
4. **Damage**: the region to redraw = damage accumulated over the age of the
   destination buffer, **enlarged** where blur requires it (§8.3).
5. **Direct scanout?** If possible (§5.3), no drawing: the client's buffer is
   presented.
6. **Drawing** in the damaged region, in a single command buffer: background →
   for each element: the background blur under it, if any, then the shadow,
   then the clipped content.
7. **Presentation**: atomic commit with the end-of-rendering fence; at the
   vblank, frame callbacks and presentation feedback.

The CPU scene comparison has a [standalone benchmark](scene-diff-benchmark.md)
for stable scenes, movement, reordered and replaced elements, and multiple
outputs. Its match flags are reused per output; only growth allocates memory.
The search still starts at the expected position and can be quadratic for
heavily changed lists. The benchmark measures that cost separately from the
GPU and frame presentation.

## 7. Vulkan

### 7.1 Minimum requirement

**Vulkan 1.4** (dynamic rendering and synchronization2 from 1.3, timeline
semaphores from 1.2 and push descriptors from 1.4) is required on every
device. Vela checks these features and a graphics queue. Hardware rendering
also needs the following extensions to exchange buffers with the kernel and
clients.

- `VK_EXT_image_drm_format_modifier`, `VK_EXT_external_memory_dma_buf`,
  `VK_KHR_external_memory_fd`, `VK_EXT_queue_family_foreign`
- `VK_KHR_external_semaphore_fd` (sync_file, for implicit and explicit sync)
- `VK_EXT_physical_device_drm` (to choose the GPU driving the output)
- optional: `VK_KHR_calibrated_timestamps` (when the GPU finishes a frame, for
  late latching §4.3; without it, only the duration is measured)

Examples include AMD GCN and later (RADV) and Intel Gen9/Skylake and later
(ANV) with Mesa ≥ 25.0, and NVIDIA with the proprietary driver ≥ 570 or NVK.

**CPU compatibility on main (0.3).** This supersedes the GPU-only requirement
for the experimental branch. Beta 0.2 still requires a GPU. A compatible GPU
always wins, even when the loader lists Mesa Lavapipe first. Hardware
selection requires a render node and at least one importable sRGB output
format and modifier that supports blending. Only if no GPU qualifies can
Vela select a CPU device with driver ID
`VK_DRIVER_ID_MESA_LLVMPIPE`. This lets a [VM without 3D acceleration](virtual-machines.md#without-3d-acceleration)
use the same Vulkan renderer, color conversions, live blur and shaders.
Explicit hardware allocator requests and `VELA_REQUIRE_GPU=1` disable the
fallback. Errors opening a selected device, checking the chosen allocator's
export requirements or creating its buffers retain their usual failure paths.
Vela never switches devices to recover from memory exhaustion or device loss.

Lavapipe accepts `wl_shm` clients. Vela omits DMA-BUF and explicit sync
globals and uses a writable wlroots allocator, such as DRM dumb buffers on
virtio-gpu. Each output or capture buffer has its own persistent, host-coherent
linear sRGB image. The queue writes to this private image. A host barrier and
a completed timeline point precede copying the damaged rows to the destination.
The first copy and the retry after a failed copy cover the whole buffer.
For asynchronous captures a source lock keeps the completed image alive while
the event loop copies bounded slices. Synchronous cursor and legacy capture
reads can also use this image while a texture upload is pending. Direct
client scanout is unavailable.

For window capture on Lavapipe, Vela advertises ARGB8888 first so
previews keep their alpha channel. It also offers XRGB8888 from the
same image. A PipeWire client may negotiate BGRx and the portal needs
the corresponding buffer format before it can start the stream.

On a GPU, Vela checks the first window buffer and uses wlroots to
negotiate capture formats on a temporary source. On resize, existing
sessions receive a single update once the new constraints are usable.
A failed request gets a stopped source and the next request can retry
at the same size.

At startup Vela's Qt Quick clients check Qt's existing Wayland registry.
When the private Vela surface discovery global is visible and Linux DMA-BUF
is absent, they default to `QSG_RHI_PREFER_SOFTWARE_RENDERER=1`. This lets
Qt choose a Vulkan device that can present even if it also sees a GPU
unusable on this display. The default stays private to the client. An
explicit value, including an empty one, takes precedence.

On the CPU Vela draws the interior of a rounded opaque window without
blending. Insetting each side by one third of the radius puts even the
diagonal inside the corner arc. One extra pixel protects the antialiased
edge, which still uses the rounded coverage shader. A reverse pass
culls draws hidden behind an opaque part of a later texture. Every blur
breaks this coverage calculation because it needs the scene below.
A fully transparent black upload can skip a blended draw and its masked blur.
The final blur upsample can also omit the outer margin, retaining one texel
for bilinear sampling. A margin that meets the output edge stays intact.
This keeps the earlier filter passes and the sample coordinates unchanged.
These checks use private texture data. When the linear target supports
transfer writes, Vela can copy a matching opaque, untransformed 1:1 XRGB8888
draw directly into it. The private upload sets the unused alpha byte to
opaque because an image copy bypasses texture swizzling. Other draws keep
using the normal graphics pipeline.

### 7.2 A device of our own

On hardware Vela creates its own `VkInstance`/`VkDevice` on the output's GPU
(`VK_EXT_physical_device_drm` compared with the backend's DRM device). We don't
use the wlroots renderer for drawing. To allocate output buffers we write our
own `wlr_allocator` (`wlr_allocator_init` is public): GBM buffers with an
explicit modifier accepted by the primary plane
(`wlr_output_get_primary_formats`).

On Venus and AMD DRM native context (`virtio_gpu` + RADV), the experimental
[VM path](virtual-machines.md) allocates output images and dedicated DMA-BUF
memory on our Vulkan device instead of GBM, then exports their actual
modifier/plane layout to wlroots. The renderer imports that resource through
its normal target cache. `VELA_ALLOCATOR` selects the allocator for controlled
comparisons; physical GPUs keep GBM by default.

**Our renderer also speaks wlroots' language** (chosen in S1). wlroots draws by
itself in a few places: it prepares the hardware cursor buffer, copies the
output for screencopy and `ext-image-copy-capture`, and uploads apps' `wl_shm`
buffers into textures on every commit (only the changed part, with the
`wlr_client_buffer` reuse logic). Instead of keeping a second renderer for this,
our renderer also implements the public `wlr_renderer` interface
(`wlr/render/interface.h`): textures, render passes and pixel reads are ours,
with the same device, the same shaders, the same blending in linear space and
the same synchronization. The code is in `compositor/src/render/`:

| File | What it does |
|---|---|
| `renderer.h` | the public API the rest of the compositor uses; `render.h` holds the structs the render files share |
| `vulkan.c` | device, importable formats (textures, render targets, wl_shm), dmabuf import |
| `linear.c` | private linear images and damage copies for writable output and capture buffers on Lavapipe |
| `renderer.c` | GPU submission with a timeline semaphore, deferred destruction (typed lists of retired images and used semaphores, freed when the timeline reaches their point), staging memory for uploads (uncached, in 8 MiB pieces within a 128 MiB budget) and for readbacks (cached: captures read it with the CPU), dmabuf render targets, pipelines; syncobj timeline for app releases and GPU timestamps (S3); the `wlr_renderer` |
| `texture.c` | textures from dmabuf (one import per buffer) and from memory (upload of changed areas only, deferred over frames when above the staging budget), the image-size limits of client buffers, pixel reads |
| `pass.c` | drawing: textured or solid-color quads, rectangle clipping, barriers, implicit and explicit sync, timing; the `wlr_render_pass`. Passes belong to the renderer: a finished one goes back on its free list (at most four) with its arrays, so a frame allocates nothing once they are large enough ([allocation policy](memory-allocation-policy.md#7-the-frame-path)) |
| `allocator.c`, `formats.c`, `pixel_buffer.c` | GBM output buffers, the pixel format table, CPU images as `wlr_buffer` |

**Hardware cursor on NVIDIA and other DRM drivers.** wlroots shares the
regular output allocator with cursor rendering and provides no allocation
purpose argument. Vela therefore never infers "cursor" from small LINEAR
buffers: primary output and window-capture allocations always use the
normal GBM SCANOUT/RENDERING path. Instead, each DRM output with exactly one
advertised cursor size (at most 256x256), ARGB8888 LINEAR cursor plane support,
and Vulkan ARGB8888 LINEAR rendering support gets a dedicated cursor
swapchain. Its allocator asks GBM for `GBM_BO_USE_CURSOR`, and for
`GBM_BO_USE_CURSOR | GBM_BO_USE_WRITE` only if that is refused. Vulkan draws
the cursor, never `gbm_bo_write()`, and Mesa serves `WRITE` with a dumb
buffer, which the render node the allocator opens can't create (`EACCES`):
asked first, it left the cursor in software on every Mesa GPU.
wlroots drops the cursor swapchain when an output is turned off, and a cursor
update while it is off makes a new one with the ordinary allocator; when the
output is on again, Vela replaces it with the dedicated one.
A cursor buffer Vulkan can't import moves on to the next flags too, like one
GBM refuses.

To see which cursor an output uses: the log has a line at every change
between `hardware` and `software` cursor, with the reason when Vela knows it
(its own software lock for the color filter or a capture, no cursor plane, no
hardware cursor buffer), and the allocator logs each attempt's reason, errno
included, when cursor buffers stop or start being available. The state
socket (and so Vela Report) gives each output's `cursor` (`hardware`,
`software`, `none`) and `cursorBuffers` (`dedicated`, `ordinary`, `none`).

Each cursor buffer is validated against the actual Vulkan DMA-BUF
color-attachment import *before* it reaches a wlroots render pass. If every
attempt is refused, wlroots falls back to software for that update; a later
cursor image update can retry the allocation: **future attempts are never
globally disabled**. The swapchain belongs to its output,
so unplugging a monitor releases it independently from other displays.
On drivers advertising multiple cursor sizes or unsupported formats, Vela
conservatively uses wlroots' original path rather than guessing a size.

A successful allocation/import is **not** proof that the DRM cursor plane
was used: verify the cursor plane on a real DRM/KMS NVIDIA session, then
test a monitor hotplug, scale change, a small LINEAR window capture, and
`VELA_DEBUG_LINEAR=1`. The GPU-free `compositor.cursor-policy` CTest covers
the allocation policy, `compositor.gbm-allocator` the attempts and the
cursor log with GBM and the Vulkan probe replaced, and
`compositor.cursor-plane` takes a fake DRM output with a cursor plane through
on, off, a cursor update while off and on again on the real wlroots with its
pixman renderer, and the cases that keep wlroots' own swapchain or the
software cursor. `compositor.cursor-allocator` (label `gpu`) draws into real
cursor buffers at 64, 128 and 256 px on the GPU's render node, then runs the
same output life with them. Where Vulkan can't draw into ARGB8888 LINEAR (the
NVIDIA proprietary driver on the GPU CI), it checks the fallback instead: the
allocator refuses every cursor buffer, and the output keeps wlroots' own
cursor. None can assert actual scanout.


An output's time (vblank grid, learned latency, late-latching cost and
margin, the plan of each frame, §4) is `compositor/src/frame_clock.c`.

The scene and the frame are in `compositor/src/scene/` (§5, §6).

### 7.3 Client buffers and synchronization

The hardware path supports the following mechanisms.

- dmabuf: imported with the client's modifier, cached per buffer; ownership
  transfer from the "foreign" queue on every use.
- Implicit sync: sync_file extracted from the dmabuf
  (`DMA_BUF_IOCTL_EXPORT_SYNC_FILE`) and waited on as a semaphore; at the end, a
  sync_file is put back into the dmabuf.
- Explicit sync (`linux-drm-syncobj-v1`, already in wlroots 0.20): wait and
  release points on the client's timelines.
- Towards the output: the end-of-rendering fence passed to the commit.

**How it is done (S3).** The renderer has its own syncobj timeline (from the
render node): each draw signals a point on it by importing the end-of-work
sync_file. For each app using `linux-drm-syncobj-v1` that a draw reads (output
or capture), that point becomes one of its release points
(`wlr_linux_drm_syncobj_v1_state_add_release_point`): wlroots releases the buffer
to the app when every output that read it has finished and the app has sent
another one. The wait is the acquire point exported as a sync_file, instead of
the dmabuf's implicit fence. The renderer declares `features.timeline`, so
wlroots (captures) can also ask for wait and end-of-work points. Towards the
output, implicit sync remains, and it is enough. `WLR_RENDER_NO_EXPLICIT_SYNC=1`
turns the protocol off. Tested with vkcube and mpv (Vulkan, Mesa 26): the apps
run without stalling, so the releases arrive.

**Venus release fences.** On Mesa Venus, exporting a binary semaphore
can stall the compositor thread under GPU contention
([#412](https://github.com/vela-desktop/vela/issues/412)). With sync_files
enabled and `VK_KHR_external_fence_fd` support for exporting `SYNC_FD`, the
renderer exports the submission fence instead. The caller still receives
a sync_file for the output and client releases. Input semaphores, the GPU
timeline and the wait for buffers to become ready are unchanged.

A successful [fence export](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetFenceFdKHR.html)
uses [copy transference](https://docs.vulkan.org/spec/latest/chapters/synchronization.html#synchronization-fences-importing)
and resets the fence payload. The renderer retains a duplicate descriptor
to check completion before reusing the handle. At most eight are retained.
If all slots are pending, the submission uses a binary semaphore. If
export fails after submission, the renderer waits on the original timeline
point before releasing buffers. Other drivers keep their existing paths.
If exporting a binary semaphore fails, its signal has not been consumed.
The binary signal and timeline signal in a batch can complete in either
order. A fence submitted behind the batch proves when the renderer can
discard that semaphore. If no such fence can be queued, the renderer holds
it until shutdown. It never signals it a second time.

**NVIDIA 580 compatibility.** The proprietary 580 branch defaults to CPU
synchronization (`VELA_SYNC_FILE=0` behavior). This disables Vulkan sync_file
semaphore imports/exports and the client explicit-sync protocol. Implicit
producer fences are still exported, waited on and closed; rendering completes
before handing buffers back. Already completed fences are closed without a
Vulkan import on every driver. CPU waits retry interrupted polls and failed
waits prevent submission.

This is a conservative mitigation for the Quadro P1000/580.178.04 report in
which the compositor exhausted descriptors, not a confirmed attribution of
the leak. NVIDIA users have reported [sync_file leaks with two EGL waits on
580.178.04](https://forums.developer.nvidia.com/t/linux-drivers-egl-bug-sync-file-fd-leaked-when-two-eglwaitsync-calls-are-issued-on-one-context/384832)
and [explicit-sync EGL leaks on 580](https://github.com/NVIDIA/egl-wayland/issues/196).
Those reproductions use EGL, while Vela uses Vulkan. The mitigation avoids the
driver's external semaphore path at the cost of CPU/GPU overlap; it still needs
verification on affected NVIDIA hardware. Mesa/NVK and other NVIDIA branches
keep the existing policy. `VELA_SYNC_FILE=1` opts back into GPU fence exchange
when supported; `VELA_SYNC_FILE=0` forces CPU synchronization on other GPUs for
comparison. Both paths have a sustained 1200-frame FD regression scenario.

Do not close an FD after a successful Vulkan semaphore import: [Vulkan transfers
ownership to the implementation](https://docs.vulkan.org/refpages/latest/refpages/source/vkImportSemaphoreFdKHR.html).
Only completed fences skipped before import and failed imports are closed by
Vela.

**Commits wait for their fences (after S6).** A frame must never wait for an
app's GPU: one late app would make the whole output miss vblanks, cursor and
animations included. So a commit with a buffer that isn't ready yet is held back
(`wlr_surface_lock_pending`) and applied when its fence is signaled; meanwhile
the surface keeps its previous, ready state, which is what every frame draws
(`scene/ready.c`). The fence is:

- with explicit sync, the acquire point of the commit being held. wlroots 0.20
  only exposes the current `linux-drm-syncobj-v1` state; the pending one is the
  same synced object's state for `surface->pending`, found in the surface's
  list of synced objects (private in wlroots: if it changes, the build stops
  there). wlroots itself only waits for the point to *materialize*; we wait for
  it to be *signaled*, with a `DRM_IOCTL_SYNCOBJ_EVENTFD` in the event loop;
- with implicit sync, the dmabuf's write fences (`DMA_BUF_IOCTL_EXPORT_SYNC_FILE`
  for reading, one per distinct plane fd), polled in the event loop;
- shm buffers are always ready.

**Reopening a window while the GPU is busy.** Qt can destroy an
`xdg_surface`, commit a null buffer and request a new role on the same
`wl_surface` in one flush. If a previous frame is waiting for the GPU,
the detach would sit behind it. wlroots can then reject the new role
because it sees the previous buffer, or apply the previous frame to the
new role and fail an assertion when the detach arrives.

Since 0.3 [Vela](../compositor/src/scene/ready.c) remembers the XDG
role while its resource exists. Once that resource is gone and the
surface is unmapped, an explicit detach releases Vela's waits in
commit order. The old frames have no view to sample them. This avoids
waiting for the GPU on the UI thread or destroying a swapchain on every
hide. It leaves live roles, layer surfaces and the children's own waits
alone. If another owner has a lock, for instance while wlroots waits
for submission of a timeline point, Vela preserves the queue. An
immediate reopen can still fail in that case. This change only covers
frames submitted before the detach. A client that commits a new buffer
after detaching it can still fail to reopen the window.

The [CPU test](../compositor/tests/ready_test.c) checks overlapping
locks and frames queued behind an earlier commit. The
[GPU test](../tests/functional/test_ready.py) reuses the surface,
checks that the previous fence is still pending when the new role
receives its configure and waits for more frames. On a Radeon RX 9070 XT
with RADV 26.3.3 and wlroots 0.20.3, both explicit and implicit sync
reproduced the disconnect on v0.2.1 and main at `649c6258`.
Both passed in six consecutive pairs with the fix.

**Shared-memory buffers: a budget for their copies (allocation policy,
step 7).** A shm buffer is copied into an image of ours through
host-visible staging, in pieces of whole rows of at most 8 MiB; all upload
staging together, in flight included, is at most 128 MiB. A copy that
doesn't fit when its buffer comes waits for the next frames: the texture
keeps the client's buffer locked and keeps drawing its previous image,
the pieces go into an image of their own, and at the last one the texture
switches to it in one step. Waiting copies are served oldest first, and a
new commit replaces the one its surface had waiting. A buffer larger than
the device can make an image of is refused before `vkCreateImage`, and
the surface keeps what it showed. Details and measurements:
[memory-allocation-policy.md](memory-allocation-policy.md#6-external-sizes).

Commits stay in order (wlroots applies cached states one after another), frame
callbacks leave with the commit that carried them, so the app is naturally paced
by its own GPU. `VELA_READY_WAIT=0` turns it off, for comparison. A limit: a
synchronized subsurface whose buffer is late reaches the screen after its
parent's commit, instead of together with it.

**Imports last only as long as the buffer is in use.** Holding commits was not
enough for implicit sync: RADV makes every `VkDeviceMemory`, imported dmabufs
included, resident in *all* of the device's submissions, and the amdgpu kernel
driver makes a submission wait for the write fences of every implicitly synced
buffer in it. A dmabuf kept imported in a cache while its app redraws it (it was
released, it isn't on screen) therefore blocked every frame until the app's GPU
finished. So a client dmabuf's import is freed as soon as wlroots stops using it
(when the GPU is done reading it) and redone if the app sends it again: 9 µs per
import (median; 40 µs at most), against whole frames lost.

The buffer lock also lasts until the imported Vulkan memory is actually freed,
including deferred retirement after GPU completion. Releasing the buffer as
soon as the texture is destroyed lets its producer attach a new write fence
while that import is still resident, stalling unrelated submissions again.
Vela 0.3 watches one completion sync_file in the Wayland event loop so
a client can receive its release even if there is no next frame. On Venus
the watch duplicates a covering submission fence. Without one it uses
the 1 ms timer, since exporting another binary semaphore may block the
compositor. Other drivers can reuse a cached submission sync_file or
queue an empty batch that waits for the timeline and exports a semaphore.
That batch has its own completion fence and does not advance the timeline.
A failed watch or an early notification falls back to the timer. The
timeline counter still decides when the image can be freed. If even the
timer cannot be armed, the renderer uses its bounded GPU wait.

Collection removes finished images from the shared list before releasing
buffer locks. Release callbacks can retire and collect further images.
Shutdown detaches each texture before releasing its pending upload and
preserves the locks of live references. If the device idle wait fails
without device loss, the compositor closes descriptors and releases host
state while leaving Vulkan resources to process exit.

Only shared-memory textures can be referenced by a pending upload. An
imported DMA-BUF can therefore retire at the last submitted timeline point
even when a separate upload has been recorded but has yet to be submitted.
Waiting for that upload could put the wait ahead of its own signal. If
image view creation fails, destroy the image and free its memory immediately.
No GPU work references it and the producer is free to reuse the buffer.

The regression in [#438](https://github.com/vela-desktop/vela/issues/438)
needs a continuously repainting SHM client alongside the slow producer.
On an RX 9070 XT with RADV 26.3.2 at 1920×1080 and 74.973 Hz, the physical
output on `04114e25` showed 899 intervals longer than 1.5 refresh periods
out of 1,797. In three matched headless runs on the same GPU, keeping the
lock through retirement reduced that count from 897 to zero and the median
of the three p95 frame intervals from 146.93 to 13.59 ms. Explicit sync
had zero long intervals in both builds. The headless comparison measures
GPU interference independently of physical scanout.

Measured (headless at 60 Hz, `tools/vela-slowgpu`: an app whose GPU work, on a
compute queue so as not to compete for the graphics one, ends ~150 ms after the
commit; the cursor moving for 1 s):

| | missed vblanks | frames |
|---|---|---|
| explicit sync, before | 47 | 8 |
| explicit sync, now | 0 | 59 |
| implicit sync, before | 47 | 9 |
| implicit sync, holding commits only | 36 | 19 |
| implicit sync, now | 0 | 58 |

`tests/functional/test_ready.py` repeats the measurement on every run, and also
checks that without the wait the output really does stall.

### 7.4 Shaders and pipelines

- GLSL compiled to SPIR-V **at build time** (`glslc`) and embedded in the
  executable. No shader compiler at runtime.
- Few, generic pipelines: textured quad (rounded clip, opacity, chosen filter),
  solid-color quad, analytic shadow, blur downsample/upsample, "acrylic"
  composition.
- No heavy libraries: Vulkan's C API, used from plain C.
  Our own memory allocation (few, long-lived resources; client buffers are
  external memory). VMA will be considered only if it is really needed.

### 7.5 Color

- Blending in **linear space** (`_SRGB` views or fp16 intermediates), not on sRGB
  values as almost every compositor does: correct gradients and transparency.
- 10-bit outputs where available.
- Later HDR and `color-management-v1` (already in wlroots 0.20): a linear
  pipeline from the start makes it an extension, not a rewrite.

### 7.6 Night light and color filters

Both are a 3x3 matrix in linear space (night light is a diagonal one: how much
red, green and blue remains at the chosen temperature).

- **Color filters** (grayscale, color-blindness corrections): applied while
  drawing. The matrix goes into each quad's constants (`QuadPush.filter`, bit 2
  of the flags) and is applied by the texture, rectangle and shadow shaders.
  Since it is linear, and blending is a linear combination in linear space
  (§7.5), applying it to every draw is equivalent to applying it to the finished
  image, with no extra pass. The blur reads a background that already has the
  filter: in the acrylic composition only the tint gets it. With a filter on
  there is no direct scanout, and the cursor is drawn by the renderer (so it
  gets the filter too).
- **Night light**: on real outputs in the **monitor's gamma**
  (`wlr_output_state_set_color_transform` with a 3x1D table: each encoded value
  goes back to linear light, takes the gain and is re-encoded), tried first with
  a test commit and then sent with the frame. This way it doesn't end up in
  screenshots or screen sharing, it also applies to the hardware cursor, and
  games keep direct scanout. Where there is no gamma (nested, headless) or the
  monitor doesn't accept it, it is multiplied into the drawing matrix like the
  filters. The opt-in `night-light-nvidia-fix=yes` setting bypasses gamma
  entirely and uses the Vulkan path, even on DRM outputs that accept a gamma
  LUT. When enabled while a LUT is already installed, its removal is committed
  atomically with the newly shader-tinted frame; a failed clear leaves the
  shader off until a safe retry. This is a diagnostic workaround for drivers
  that accept the LUT but display corrupted colors.
- The temperature is `night-light-temperature`, in kelvin (1700–6500; Settings
  shows it as such): the gains are those of a black body at that temperature
  relative to 6500 K.
- The transition (one second, like Windows) is an animation of §4.2: a new value
  on every frame, drawn by the **shader** even where the monitor takes the LUT,
  with the whole output redrawn; the LUT is committed once, when the fade ends
  (and removed once, when a fade starts from it). A new gamma on every frame
  stalled the whole display on amdgpu: each color change revalidates the planes
  and waits, inside the ioctl, for the flips in flight on every output, so for a
  second the cursor and every animation stuttered. `VELA_STATS=1` logs how long
  each gamma test and commit takes.

## 8. Effects

### 8.1 Rounded corners

Clipping with the distance from a rounded rectangle (SDF) computed in the
shader, in **physical pixels**, with antialiasing of exactly one physical pixel.
Sharp at every scale. It applies to the window's frame (not to shadow margins
drawn by the app).

How it is done: a scene tree can have a **shape** (`struct vela_shape`: rectangle,
radius, shadow); the elements of its children inherit the clip (popups don't:
`vela_node.unclipped`). The window computes its own on every frame
(`vela_view_update_shape`): radius 8, none when maximized, fullscreen or snapped,
nor for apps with their own shadow margins (GTK). Corners don't count as opaque;
with corners there is no direct scanout. Animation snapshots carry the shape
with them. At fractional scales, a floating window's clip, shadow and
title bar follow the snapped extent of its main 1:1 image. This keeps
the last row and column intact at every position while adjacent tiles
still round their shared edge together. The sharpness test checks the
client's full buffer outside the corner squares and checks the capture
dimensions against the configured output, so a truncated screenshot fails.

### 8.2 Shadows

The analytic shadow of a rounded rectangle (closed-form integral of a Gaussian,
Evan Wallace's technique): one quad, no texture, no blur. Two layers like
Windows 11 (a wide, soft shadow + a tight contact shadow), stronger for the
active window. Apps with their own decorations already draw their shadow: if the
xdg geometry indicates shadow margins, ours is not drawn.

How it is done: two elements per window (wide: sigma 14, offset 8 downwards;
contact: sigma 2), darker for the active one, under the content. The shader
doesn't draw under the window, and its clip excludes the interior (except the
corners): it costs a frame, not the whole area.

### 8.3 Live blur

- **What gets blurred**: the areas a client asks for with the standard
  `ext-background-effect-v1` protocol (the shell for the taskbar, Start menu,
  Alt+Tab, notifications; apps that support it); our server-side decorations
  only later (§9.4). Not "everything transparent": apps' shadow margins are
  transparent and must not be blurred.
- **Algorithm**: dual Kawase (a chain of downsamples and upsamples at half
  resolution) and a veil of noise to avoid banding. Its amplitude tracks one
  encoded sRGB step per channel on the 8-bit output. The radius is in logical
  units, so it is identical at every scale; above 240% it stops growing
  (`blur_strength()` clamps at 3: four Kawase levels show artifacts beyond),
  and the blur weakens a little.
- **Policy: blur for everyone, acrylic for Vela** (docs/visual-coherence.md
  §6.7). Every client asking for blur gets the blur and the dither (the
  dither is technical: no banding when the blur is written in 8 or 10 bits).
  The acrylic recipe, saturation 1.25 and the gray tint (`acrylic_tint`,
  Windows 11's dark or light gray at 55%, by the shell's mode; a theme's
  `blur-*` keys can change both), is only for Vela's surfaces: layer surfaces
  named `vela-…` (the shell's panels, the polkit prompt) and windows whose app
  id starts with `vela-` (Vela's apps, see-through under Window Glass).
  Keying a visual rule on the layer namespace is what other wlroots
  compositors do for blur; a client that picks a `vela-` name only
  changes its own look. The gray stays in the compositor rather than in the
  panels' fill: it must come before the dither, which only survives what is
  drawn after it (a fill blended on top can't be dithered).
- **Cost under control**:
  - only the **damaged** part behind each area is blurred, enlarged by the
    radius;
  - the blurred background is **not cached**: if nothing changed behind the
    taskbar (the normal case), nothing is redrawn at all, the blur included
    (a cache was planned for S5, then rejected:
    [visual coherence](visual-coherence.md) §9);
  - a change behind a blurred area damages the area itself as well (this is how
    the blur "follows" what moves behind it).
- Blurs on top of each other (the Start menu over the taskbar) compose in the
  right order because drawing goes from bottom to top.

How it is done: Vela implements the protocol itself (`scene/effects.c`;
wlroots doesn't have it). While drawing, upon reaching a panel with a region to
blur, the render pass is closed, what is already drawn underneath is read (the
output's buffer, also imported as a texture if the format allows it), four
dual Kawase downsamples and three upsamples run in 16-bit linear images that grow
when needed and are reused, then the acrylic recipe is composed and drawing
resumes. The shape comes from the panel's alpha: the shell asks for rectangles,
and rounded corners stay. Damage touching an area (with the radius) makes it
redraw entirely, radius included. Measured cost: 0.05–0.13 ms of GPU per frame
with the Start menu opening over the taskbar. The cache of the blurred
background (keeping it from one frame to the next if nothing changes behind) has
not been needed yet: at idle nothing is redrawn anyway. `blur_mix.frag` applies
the acrylic recipe when the draw's flags have bit 3, which `add_surface()` sets
from the layer surface's namespace or the window's app id; for other clients
`vela_pass_add_blur()` passes no tint and a saturation of 1.
- **Everything at full quality, even on battery**: no automatic reduction of
  effects. Savings come from not drawing what doesn't change, not from removing
  effects.

## 9. Vela's title bar

Originally Qt/KDE apps drew Qt's "fallback" title bar by themselves, because
Vela offered no server-side decorations. Vela's title bar is the first "own"
element bringing together everything the renderer can do: text, blur, corners,
shadows, animations.

**Second version (October 2026)**: for Wayland apps too, with `xdg-decoration`
(Vela offers the server-side bar to apps that don't ask for their own; Qt and KDE
accept it, GTK4 doesn't). The bar is part of the geometry for them too, and apps
get the part below. On the left, clicking the window icon (§9.6) opens
the window menu and double-clicking it closes the window. The background is the Mica
tint: the shell computes the bar's two colors (`mica <active> <inactive>`, §9.4)
from the desktop wallpaper's average color, made safe for text and mixed with
Windows 11's gray (more so when inactive), with the same formula Vela's apps use
for their content (`common/src/mica.h`), so bar and content meet without a seam.
The live blur behind the bar (§9.4, last point) is postponed: the solid tint is
already close to Mica, which on Windows doesn't show the windows behind it.

**First version (September 2026)**, only for X11 apps that leave the title bar
to the window manager (`compositor/src/decoration.*`): measurements of §9.3,
fixed colors of Windows 11's dark theme (no blur or tint yet), the title with
FreeType + HarfBuzz in KDE's font rasterized at the output's physical scale,
button symbols drawn as antialiased segments at physical size. The bar is part of
the window's geometry (32 units above the surface), so snap, maximize and
placement include it; the X11 app only gets the part below. Dragging from the
title starts after 4 units of movement (a double click doesn't restore a
maximized window). Missing at the time: invisible resize borders and the app
icon.

### 9.1 Who uses it

- The `xdg-decoration` protocol lets the compositor say "I'll draw it". Vela
  prefers that, except when the app explicitly asks to draw its own: Chromium
  and Brave with tabs in the title bar draw it anyway, and imposing ours gave
  duplicate buttons.
- Qt/KDE apps accept it: an immediate, visible gain.
- Firefox and Chromium let the user choose; GTK4/libadwaita apps always draw
  their own bar and can't be persuaded. For them the compositor's rounded
  corners and shadow still apply.

### 9.2 Who draws it: the compositor

Two ways:

- **The shell (Qt) draws the bars** as separate surfaces. QML is reused, but on
  every resize two processes must present in the same frame: if they fail to, the
  bar and the window "come apart" for a frame. That is exactly the kind of defect
  Vela must not have.
- **The compositor draws the bar** in the same frame and with the same geometry
  as the window. No synchronization between processes, text rasterized directly
  at the output's physical scale. It needs a small text engine in the
  compositor (FreeType + HarfBuzz + fontconfig, already present on every system:
  Qt uses them too).

**Proposal: the compositor.** The text engine would serve other compositor UI
too (an on-screen debug overlay, §10, was planned; the error screen draws its
message with FreeType directly).

### 9.3 What it looks like

- **Measurements** like Windows 11: a 32-logical-unit bar, 46×32 buttons,
  corners with radius 8, invisible 8-logical-unit resize borders outside the
  window. Only where they can be seen: a fullscreen game, a menu (another
  window's, the window's own, X11's) or a panel drawn above covers them.
- **Background**: a **tint derived from the desktop wallpaper** (like Mica on
  Windows), solid today; live blur behind it is for later: see §9.4.
- **Minimize/maximize/close buttons**: glyphs drawn as SDFs (lines), sharp at
  every scale. Their hover is WinUI's SubtleFillColorSecondary (white at 6.1% in
  dark mode, black at 3.7% in light mode: `Theme.subtleHover`, checked by
  `scripts/check-shared-values.py`) and fades in and out in `fast`, turning back
  from where it is; Close's hover is its red, with a white glyph faded in above
  the normal one. No pressed state: a button acts on the press
  (docs/visual-coherence.md §6.6).
- **Title**: text with grayscale antialiasing (no RGB subpixel: it doesn't get
  along with transparency and animations), rasterized at each physical scale
  and never enlarged, one image per title. Glyphs start on whole pixels, none
  of their ink is cut off within the bar (left of the buttons), and the image
  is drawn again only when the text, its color or the scale changes, or a new
  width cuts it at another glyph
  ([font rendering](font-rendering-improvements.md)).
  The font is **KDE's** (§9.5).
- **Window icon**: prefer SVG when drawing a theme icon (§9.6).
- **A single shape**: the bar and the app's content are clipped together as one
  rounded rectangle, with the shadow around the whole. When maximized or snapped,
  no corners on the sides touching the edges.
- **The app's menu bar** (§9.7), between the icon and the title.
- **Interactions**: drag to move (with snap), double click to maximize, right
  click for the window menu (§14.8); later, with the mouse on the "maximize"
  button, Windows 11's snap layouts.

### 9.4 The tint, from the desktop wallpaper

Like Mica on Windows, the bar "picks up" the colors of the wallpaper behind it,
so every window blends with the desktop without any settings:

- when the wallpaper changes, the compositor derives a tiny version of it (a grid
  of a few colors, for example 32×18, from its texture's mipmap chain: the
  wallpaper is a shell surface the compositor is already drawing);
- a bar's tint is that grid read at the bar's position: it updates while the
  window moves, at the cost of one value passed to the shader;
- the color is then **made safe for text**: reduced saturation and luminosity
  brought into the theme's band (dark or light), so that the contrast with the
  title stays at least 4.5:1 (the WCAG threshold);
- final result = live blur of what's behind, mixed with the tint, plus a veil of
  noise; when inactive, the tint weighs more and the bar "dims", as on Windows.

**Today** the tint is the wallpaper's average color, and the shell, which owns
the theme, computes the bar's colors itself: `mica #active #inactive` in the
apps' mode, with `micaFromTint()` (`common/src/mica.h`), the function Settings
and Files use for their content. The compositor draws what it receives; without
a shell the bar keeps Windows 11's grays. `theme <shell> <apps> <accent>` also
brings the accent, which the snap preview uses (a rectangle with radius 8
corners, no shadow). One formula, in the process that owns the theme
(docs/visual-coherence.md §6.6).

### 9.5 The font, from KDE

For now the title uses the font chosen in KDE, so bars are consistent with Qt
apps: `activeFont` in the `[WM]` section of `kdeglobals`, otherwise `font` in
`[General]`, otherwise KDE's default (Noto Sans 10 pt), found with fontconfig.
Sizes in points become logical pixels at 96 DPI (10 pt = 13.33 px) and then
physical pixels with the output's scale. The font is read once, when the first
title bar is drawn: a font changed in KDE applies from the next session.

### 9.6 Window icons

As of 0.3 (#446), the title bar and shell use the same order.

1. An explicit `xdg-toplevel-icon-v1` request overrides the default icon
   until reset. Try its exact theme name first, then its pixels. The last
   request before a surface commit takes effect with that commit.
2. Try the installed app icon, then the theme name matching the app ID.
   The desktop entry can match by ID, `StartupWMClass` or the Steam game ID
   in `Exec` (`common/steamgame.h`). Even without a shortcut, a window named
   `steam_app_<id>` can use the installed `steam_icon_<id>`.
3. On XWayland use `_NET_WM_ICON` if those lookups failed. This preserves
   high-resolution launcher artwork when a client supplies a small bitmap.
   Without a usable icon the shell shows its generic icon and the bar leaves
   the space to the title.

Vela converts the advertised Wayland shared-memory formats to premultiplied
ARGB8888, including RGB565, 10-bit channels and half floats. On XWayland,
each completed read updates the icon even if another change is already
queued. Unmapping the window cancels any outstanding result.

Window icons follow the foreign toplevel identifier. The shell can reconnect
and receive the current icons. A grouped button considers its visible windows
in order of most recent activation within each priority. The icons do not
change which windows belong together or which shortcut launches the app.
A replacement at the same size must still damage the icon. A serial on each
frozen buffer node distinguishes replacements even when both node and
texture addresses are reused between frames.

For sharpness at every scale, theme SVGs are drawn **from the vector**, at the exact
physical size: a 16-logical-unit icon is 20 pixels at 125% and 24 at 150%, drawn
directly at that size.

- The icon is looked up in the theme (freedesktop specification), always
  preferring the SVG version; PNGs are only used if the app has nothing else,
  choosing the largest and downscaling it with the quality filter.
- For drawing SVGs the proposal was **resvg**: it is the most faithful to the
  specification, has a C API, doesn't drag cairo and glib into the compositor and
  is in Arch's official repositories. The alternative, should it be missing in
  some distribution: lunasvg (C++, small) included in the source tree. **Today**
  the compositor uses librsvg, optional at build time. Without it the bar can
  still draw client-supplied pixels. resvg stays postponed (S6).
- Drawn icons are cached per (icon, physical size).

### 9.7 The app's menu bar

As of 0.3 (#198), an app's menu bar (File, Edit...) sits in the title bar, after
the icon and before the title, and the app doesn't draw its own: one row less in
every window. It is on by default, with a switch in Settings → Apps
(`windows/titleBarMenus`, [configuration](configuration.md)).

**Who can.** Apps that export their menu bar over D-Bus (`com.canonical.dbusmenu`),
as Qt and KDE apps do on Wayland and on X11. GTK, Electron and Java apps keep
their menus in the window.

**Who does what.** The compositor never talks to D-Bus and the shell never draws in
a window:

| | Compositor (`appmenu.c`, `decoration.c`) | Shell (`appmenus.cpp`, `dbusmenu.cpp`) |
|---|---|---|
| Which window has which menu | `org_kde_kwin_appmenu_manager` v2 from the app, or the shell's registrations; published on the `app-menus` topic | owns `com.canonical.AppMenu.Registrar` and passes on what apps register (`app-menu-register`) |
| The entries | draws them, answers hover and presses | reads them from the app and sends them (`app-menu`) |
| The menus | asks for one (`app-menu-open`) with the bar's place | opens it with the shell's menus (§14) and tells the app what was chosen |

The compositor holds the associations, so a restarted shell gets them back.

**Whose menu it is.** In this order: the surface the app names through the
protocol; the X11 window number it registers; for Qt 5 and older Qt 6 on Wayland,
which hide their menu bar but only register a number of their own, the process. A
client that binds the protocol is never guessed. The process counts only when there is
no doubt, as a command in the wrong document would be worse than no menu.
`match_process()` looks at all the main windows and menus of a process again at every
change:

- One window and one menu left: they go together. If the menu already had a window,
  which Qt destroys to hide it, only with a newer one, or with one created within ten
  seconds of the registration: an app's first window can be a splash screen.
- As many windows as menus, several at once: in order. Qt numbers a window and creates
  its surface together (checked in the sources of 5.15 and 6.5), so the lowest number
  goes to the oldest surface.
- A match lasts as long as its window, also while that is hidden, and no other window
  takes the menu. It isn't shown while in doubt: if the menu came when its window was
  already on screen and there is another window without one, or if the numbers and the
  windows are in opposite orders.

So an app of this kind can have windows without a menu bar, if it opens and hides
several, and one it opens at the same moment as it shows a hidden one can get the
other's. A dialog has none. Every association has a serial, and what the shell and
the compositor say about a menu carries it: a press on the entries of the menu a
window had before does nothing.

**Room.** Entries that don't fit go behind "…", which opens them as submenus. At
least 64 logical units of bar without entries always remain, to drag the window.
The title takes what is left.

**Interaction.** A press opens a menu, then the pointer or the Left and Right arrows
go along the bar. Right click on an entry is the window menu, as on the rest of the
bar. Alt and an underlined letter opens its menu, unless Vela or the user has a
shortcut on it, and also fullscreen, where there is no bar to click. The window
looks active while its menu is open. A chosen command reaches the app once its
window has the keyboard again, or after a second: Copy and Paste act on what has
the focus. It is dropped if the window has gone meanwhile, or if the menu it was
chosen from is no longer that window's. Locking the screen closes an open menu.

**Turning it off** counts from the next sign-in. Running apps have already given up
their menu bar, and a window they open without a registrar would have none at all, so
a restarted shell takes the registrar's name again if this session has had it
(`app-menu-registrar`). A session that starts with the switch off has no registrar,
and nothing an app does brings one. Turning it on counts for apps opened from then on.

**Limits.** An app that hides its own menu bar (Dolphin) shows it here. Icons sent
as pixels rather than by name aren't shown. A sandboxed app with an old Qt may
register through a proxy of another process: no menu. The registrar doesn't
implement `GetMenus`. If another program owns the registrar's name, Vela takes it
when it is free. A window without Vela's title bar (one that draws its own, or
fullscreen) has its menus from the keyboard alone. A menu opens on the press and a
command needs its own click: pressing, dragging to a command and releasing there
doesn't choose it.

Not done: an own menu for GTK (`org.gtk.Menus`, a second protocol for a few apps),
and entries shown only on hover, which would hide the title under them and make the
place to drag change.

Tested by `test_app_menus.py`, `shell-app-menus` and the `CommandParse.AppMenu*`
tests.

## 10. Measurements and tests

- **Timing**: `VELA_STATS=1` logs a summary for each active output every two
  seconds, including frame rate and missed vblanks. When timing samples are
  available, it also reports mean and maximum CPU time, GPU wait and GPU work.
  GPU timestamps bracket the drawing pass as a whole.
- **Validation**: `VELA_VULKAN_VALIDATION=1` enables the validation layers.
- **Image tests** (headless): reference scenes compared with expected images;
  for sharpness, bit-for-bit comparison (§3.10); for effects, a small tolerance.
- **Test matrix**: scales of 100/125/150/175/200%, simulated refresh rates of
  60/75/144/165/240/360 Hz, multiple outputs with different scales.
- **Virtual vblank**: wlroots' headless backend doesn't simulate a faithful
  output (a millisecond timer, 1000000/refresh truncated: at 144 Hz it gives
  166 fps; and it "presents" at the moment of the commit). For headless outputs
  Vela uses its own nanosecond virtual vblank (`timerfd` with absolute deadlines
  on an exact grid): that is what refresh rates, prediction and missed vblanks
  are tested on. `VELA_OUTPUT_SIZE=1920x1080@144`.

## 11. Stages

The previous compositor (with `wlr_scene`) remained working until the new scene
matched it; then `wlr_scene` went away. Each stage closes only with its tests.

| Stage | Content | Done when |
|---|---|---|
| **S0** Foundations ✔ | our own Vulkan device, GBM allocator, import of output buffers, implicit sync (sync_file), compiled shaders, test scene; per-output frame cycle with predicted presentation time and learned latency; virtual vblank for headless | done: 60–360 Hz simulated exactly (0 missed vblanks, error < 10 µs); nested in KWin at real 75 and 180 Hz, error ~1 µs after learning; validation layers (synchronization included): no messages |
| **S1** Parity ✔ | own scene with windows, layers, popups, subsurfaces; shm and dmabuf; damage; frame callbacks, presentation, enter/leave; snapshots, snap and captures moved to the new renderer; Vulkan 1.4; our renderer also as `wlr_renderer` | done: `wlr_scene` and the wlroots renderer removed. Tested headless and nested in KWin: Konsole (shm), the Qt Quick shell and Firefox (dmabuf), popups including subsurfaces, Start menu, dragging, snap with preview, minimize and restore, closing, Alt+Tab with previews, screencopy, two outputs (enter/leave), 150% scale. Validation layers (synchronization included): no messages. 0 CPU at idle; dragging a window at 144 Hz, 17–29 ms of CPU over 3.4 s, against 34–36 ms for `wlr_scene` |
| **S2** Sharpness ✔ | fractional scale, pixel snapping, quality filters, multiple outputs with different scales, per-scale cursor, default scale from DPI | done: `scripts/test-sharpness.sh` bit for bit at 100, 125, 150, 175, 200 and 225% (opened, snapped left and right, maximized, restored); mixed outputs at 150% + 100%, bit for bit on the 150% one. Before the fixes: up to 134 thousand differing pixels at 150% for a centered window. Catmull-Rom bicubic filter for upscaling; downscaling still bilinear (mipmaps to do with scale animations, S4) |
| **S3** Time and latency ✔ | late latching, direct scanout, explicit sync, dmabuf feedback | done: headless at 60, 75, 144, 165, 240 and 360 Hz with vkcube: 0 missed vblanks, prediction error 0, from drawing to light 1.1–1.9 ms (a whole period without late latching). Shell, Konsole and a window dragged at 360 Hz: a single late frame (wlroots allocating a new swapchain buffer), absorbed by the margin. Direct scanout with fullscreen mpv: headless (OpenGL, implicit sync, frame cost 0.02 ms) and nested in KWin (Vulkan, explicit sync, with scanout dmabuf feedback); captures during scanout work. Validation layers (synchronization included): no messages. 0 CPU at idle |
| **S4** Shape ✔ | rounded corners, shadows | done: SDF in physical pixels and a two-layer analytic shadow; `scripts/test-sharpness.sh` bit for bit at 100–225% outside the corners; validation layers: no messages |
| **S5** Blur ✔ | `ext-background-effect`, dual Kawase, acrylic for the shell | done: taskbar, Start menu, menus, Alt+Tab and notifications blurred; 0.05–0.13 ms of GPU per frame while the Start menu opens; nothing at idle; validation layers: no messages. The blurred-background cache was postponed, then rejected ([visual coherence](visual-coherence.md) §9) |
| **S6** Title bar ✔ | `xdg-decoration`, text engine with KDE's font, buttons, SVG icons, wallpaper tint, interactions | done: apps accepting xdg-decoration (Qt/KDE) have Vela's bar, with the app icon (SVG from KDE's theme with librsvg, at physical size) and the wallpaper's Mica tint; invisible resize borders. Postponed: live blur behind the bar (solid tint for now), animated hover (done since, [visual coherence](visual-coherence.md) §6.6), resvg instead of librsvg |
| **Ready commits** ✔ | commits wait for their fences; imports only while in use | done (§7.3): an app whose GPU ends 150 ms after the commit, explicit and implicit sync, headless at 60 Hz with the cursor moving: 0 missed vblanks (47 before). In the functional tests |
| **S7** Color | 10 bit, HDR, `color-management-v1` | |
| (later) VRR | refresh rate policy during animations | §4.4 |

## 12. Risks

- **The amount of work in S1**: redoing what `wlr_scene` gives for free is the
  longest part. Mitigation: parity verified with image tests against the current
  renderer, for as long as it exists.
- **wlroots changes its API at every minor version**: we use less of wlroots
  than before (no `wlr_scene`, no renderer), so less exposed surface.
- **Drivers**: dmabuf with modifiers and sync_file are well supported on
  AMD/Intel; NVIDIA must be tested early.
- ~~**Hardware cursor**: `wlr_output_cursor` uses the wlroots renderer to prepare
  the cursor plane's buffer.~~ Solved in S1: wlroots' renderer, as far as wlroots
  is concerned, is ours (§7.2).
- ~~**Prediction of isolated frames** (emerged in S1).~~ Solved in S3 by
  targeting a specific vblank even after idle (nested in KWin, an error of
  0.001 ms). Since 0.3 the first frame after idle keeps the full margin
  while steady outputs can start later for the same target (§4.3).
- **Late latching and scanout on real DRM** (S3): late latching tested from a
  TTY (RX 9070 XT, 2560×1440 at 180 Hz at 125% + 1920×1080 at 75 Hz): dragging a
  window, 0 missed vblanks, 0.03 ms of CPU per frame, 0.01–0.03 ms of GPU work.
  Still to verify: scanout accepted by the primary plane, dmabuf feedback making
  apps change modifiers, a minimum margin under 1 ms.
- ~~**Slow apps hold the compositor back**~~ (emerged in S3). Solved after S6
  (§7.3): commits wait for their fences, and imported buffers are released when
  no longer in use. The original analysis: a frame waits (on the
  GPU, or in the kernel with scanout) for apps to finish drawing the buffers it
  shows. A late app can therefore make the whole output miss a vblank, cursor and
  animations included. KWin and Mutter apply an app's commit only when its buffer
  is ready, and in the meantime show the previous one. For us this means keeping,
  for each surface, the last ready state (today surfaces are read live, §5.2),
  and, for explicit sync, knowing the acquire point of a commit still pending,
  which wlroots 0.20 doesn't expose. **Decided (S4):** postponed to a stage of
  its own after S6. wlroots 0.20 has a way to hold back a commit
  (`wlr_surface_lock_pending`), but it doesn't expose the acquire point of a
  pending commit with explicit sync, which is exactly what modern apps (Mesa,
  Firefox) use: doing it only for implicit sync would cover the wrong apps. In
  the tests from a TTY, no vblank was missed because of an app.
- **Shutting down when nested** (emerged in September 2026): about one time in
  ten, closing Vela nested in KDE with an X11 app open, the amdgpu driver crashed
  while freeing GPU memory in the renderer's destructor (internal state already
  corrupted; RADV and Mesa's GBM share it within the process). Cause not found;
  mitigated by not tearing down the renderer and device on a normal shutdown
  (the kernel reclaims everything). With `VELA_VULKAN_VALIDATION=1` everything is
  torn down, to find forgotten resources.
- **Output rotation**: elements and scene damage use upright output coordinates;
  texture orientation and rectangles use the inverse output transform when
  drawing into the buffer. Buffer-age history stays in swapchain-buffer
  coordinates and is invalidated on every transform change, including 90° ↔
  270°. GPU headless tests compare the coordinate pattern under all eight
  transforms; physical-monitor rotation still needs separate validation.
- **Text and icons in the compositor** (§9.2, §9.6): new dependencies
  (FreeType, HarfBuzz, fontconfig, resvg) and delicate code. The first three are
  on every system; resvg must be checked on other distributions.
- **Multi-GPU** (hybrid laptops, outputs connected to the secondary GPU): outside
  S0–S2, but the "per output GPU" device (§7.2) must not prevent it.

## 13. Resolved questions

- Default scale from DPI → §3.8
- X11 apps in the outputs' pixels, with Xft.dpi → §3.9
- VRR: postponed at first, now per output, for games by default → §4.4
- No reduction on battery → §8.3
- Title bar in this document → §9
- Tint derived from the wallpaper → §9.4
- KDE's font, for now → §9.5
- Window icons → §9.6
- Context menus copied from Windows 11, drawn by the shell → §14

New questions will come up while writing the code: they are added here.

## 14. Context menus

Windows 11's context menus were the starting point for the items, their order
and their groups, but they are a reference, not a rule: each menu is judged on
its own merits, alongside what KDE Plasma, GNOME, macOS and COSMIC do, and
departs from Windows wherever that makes it better. Where a Windows item makes no
sense on Linux, §14.11 lists the closest equivalent.

> **Status (September 2026):** done: the component (`Menus`, `ContextMenu`,
> `MenuPanel` in the shell), the jump list, the taskbar's empty space, the clock,
> the system tray, Win+X, the Start menu's menus (with the "Pinned" section,
> which didn't exist before), the window menu with keyboard Move and Size, the
> desktop, text fields, Run (Win+R) and Win+D; then the desktop icons (the
> Desktop folder) with the desktop and file menus, icon row included, and "Show
> more options" with KDE's service menus, and the Properties window (General,
> Permissions, Details). Settings items (Personalize, Display settings, taskbar
> and notification settings, System, Win+I) open the right page of the Settings
> app (`vela-settings --page …`). Files (`vela-files`) uses the same component
> (`MenuPanel.qml`) inside its window, with the file menus and the folder's
> empty-space menu. Items waiting for their feature are present but disabled:
> Shortcut, Add to Favorites, "Choose another app". Menus for things that don't
> exist yet are missing: the Start menu's Recommended section, the notifications'
> "…" menu. Removed for lack of an equivalent: "Run as administrator" (graphical
> apps running as root under Wayland normally don't start), "App settings",
> "Share".
>
> *(Several of these have since been done — Shortcut, Favorites, "Choose another
> app", Share; see the README.)*
>
> **November 2026:** Windows stopped being the rule. "Show more options" is gone
> (the entries apps add sit in the menu itself, §14.9), and so are Run (Win+R
> and its window), the Win+X entries that opened KDE tools often missing (Device
> manager, Disk management, Computer management) and the network icon's
> always-disabled "Troubleshoot network problems". Start shows one flat menu
> for every app (§14.7), the window menu gained the virtual desktops (§14.8),
> commands have monochrome icons (§14.2), and the user can hide entries
> (§14.12).

### 14.1 Who draws them: the shell

All menus are drawn by **the shell**, with a single Qt Quick component
(`VelaMenu`: menu, item, separator, submenu) used everywhere, so that every Vela
menu is identical to the others. The compositor doesn't draw menus: when a window
menu is needed (§14.8) it asks the shell. The system tray menu of the time
(`TrayMenu.qml`) was to move to this component.

The surface: for now **a fullscreen transparent window** in the overlay layer
(the one that had the system tray menu), on which menus and submenus are panels;
a click outside closes them. It works the same wherever the menu originates
(taskbar, Start, wallpaper, compositor) and on any output. An xdg popup with a
*grab* remains the alternative if needed (for example to avoid covering the
screen with the transparent window): to be reconsidered with blur (S5).

Two details that Wayland makes necessary:

- **The keyboard goes back to the panel.** The menu takes the keyboard; when it
  closes, the compositor gives it back to the shell surface that had it before
  (e.g. the Start menu), not to the active window.
- **The compositor knows about Shift.** When clicking the taskbar the keyboard
  belongs to another app, and the shell doesn't see modifiers: for Shift+right
  click it asks the compositor (`modifiers` on its socket, with a reply).

In Vela 0.3.0 the levels of a menu, their hover delay, the keyboard and
closing are one component, `shell/qml/MenuStack.qml`, which fills the item it
is in. The shell hosts it in `ContextMenu.qml`, the window above, which picks
the output and blurs the panels. Files puts it in its own window and compiles
it from `shell/qml` with `MenuPanel.qml`. Until then each had its own copy of
this logic, and a change to one had to be repeated in the other. The two hosts
stay apart because a client can't draw over other clients without a layer
surface, and Files' menus belong to its window.

An entry acts on **what the menu was opened on**. Its `action` keeps the paths,
the window or the tray icon it was made for and doesn't ask for the current
selection or row, which can change while the menu is open: a finished copy
selects the new file, and an app that quits leaves its tray row to the next
icon.

### 14.2 Appearance

Like Windows 11's menus (WinUI), in the dark theme:

- rounded corners (8), a thin border, a shadow; an acrylic background (blurred
  since S5) under the theme's `popup` color;
- each row: a 16×16 icon on the left (an empty column if no item in the group has
  an icon), text in KDE's font, the shortcut on the right in gray, an arrow `›`
  for submenus; check marks and bullets for choice items;
- highlight: a rounded rectangle (4) inset from the menu's edges; disabled items
  in gray;
- thin full-width separators between groups;
- in file menus (§14.9) a **row of icons** at the top or bottom (near the click
  point): Cut, Copy, Rename, Share, Delete;
- **icons**: commands have monochrome ones (the theme's `-symbolic` names where
  it has them), so that no command stands out by color; things keep their own
  colors: apps (Open with, jump lists, the tray), file types (New, Compress
  to) and the entries apps add;
- sharp at every scale like everything else (§3).

### 14.3 Behavior

- **Opening**: at the click point, with the top-left corner under the cursor; if
  there's no room it flips to the left or upwards. From the taskbar it rises
  upwards, above the button. With the Menu key or Shift+F10 it opens on the
  focused element.
- **Animation**: it enters with a fade and a short slide from the side it opens
  from, on the output's real frames (§4.2); it exits immediately.
- **Submenus**: they open on hover after a short delay (400 ms, like Windows), on
  click or with the right arrow; they stay open if the mouse goes there
  diagonally across other items.
- **Keyboard**: arrows, Home/End, Enter or Space to run, Esc closes one level,
  the left arrow goes back to the parent menu; the underlined letter (when opened
  from the keyboard) or the initial jumps to the item.
- **Mouse**: right-clicking an item runs it like a left click; a click outside
  closes the menu.
- **Touch**: a long press counts as a right click.

### 14.4 Taskbar: an app button (jump list)

App buttons share the taskbar with the clock, tray and status indicators. When
space runs out, Previous apps and Next apps scroll the app buttons within the
remaining space; Start and Task View stay fixed. The space is recalculated when
the output width, clock format, tray or indicators change. Scrolled buttons keep
their activation, middle click, jump lists, previews, volume wheel and drag
reordering. An app activated elsewhere is brought into view. Hidden apps minimize
towards the corresponding navigation button. The notification area keeps the
icons the user didn't put on the taskbar in a four-column drawer behind "^". The [taskbar design](taskbar.md)
describes the window filters, previews, shortcuts and drag targets.

The menu rising from the button, from top to bottom:

- **Pinned**: files pinned for that app (with the pin on hover to unpin them);
- **Recent**: the last files opened with that app (a pin to pin them; right click
  on a file: Open, Pin to this list / Unpin from this list, Remove from list);
- **Tasks**: the actions declared by the app (e.g. Firefox: "New window", "New
  private window");
- ---
- the app's name with its icon: opens another instance;
- "Pin to taskbar" / "Unpin from taskbar";
- "Close window", or "Close all windows" if there is more than one;
- "End task": closes the process without asking. In Windows 11 24H2 it must be
  enabled in settings; in Vela it is on by default (the user's choice), and it is
  turned off in Settings > Personalization > Taskbar (`endTask=false`), not in
  the Context menu page (§14.12).

Shift+right click on the button opens the window menu instead (§14.8).

### 14.5 Taskbar: empty space, clock, icons

- **Empty space**: "Task Manager", "Taskbar settings".
- **Date and time**: "Adjust date and time", "Notification settings".
- **System icons** (done with quick settings): volume → "Open volume mixer"
  (quick settings' sound page), "Sound settings"; network → "Network and
  Internet settings" (Windows' troubleshooters have no equivalent, and an entry
  that is always disabled isn't shown);
  battery → "Power and sleep settings" (to do together with the battery in the
  laptop taskbar).
- **App icons in the system tray**: the app decides the menu (dbusmenu, already
  done), drawn with `VelaMenu`.

### 14.6 Start button (Win+X)

Right click on the Start button or Win+X:

- "Installed apps", "Mobility Center" (laptops only), "Power Options", "Event
  Viewer", "System", "Network Connections"
- ---
- "Terminal", "Terminal (Admin)"
- ---
- "Task Manager", "Settings", "File Explorer", "Search"
- ---
- "Shut down or sign out" › "Sign out", "Sleep", "Shut down", "Restart"
- "Desktop"

Win+X followed by the underlined letter opens the item directly. Windows' Device
Manager, Disk Management and Computer Management are left out: on Linux they
only opened KDE tools that are often not installed, so they were usually
disabled. Run (Win+R) is gone too, window included: Start's search opens apps,
and a terminal runs commands.

### 14.7 Start menu

- **Any app** (pinned, all apps, search results), one flat menu: the jump list
  items (§14.4, recent files and tasks), then "Pin to Start" / "Unpin from
  Start", "Move to front" (pinned apps only), "Pin to taskbar" / "Unpin from
  taskbar", "Add to desktop", then "Open file location", "Uninstall". Windows
  hides some of these under "More" for all apps; one menu for the same app is
  simpler. On pinned app folders: "Rename", "Unpin from Start".
- **Recommended**: "Open file location", "Remove from list".
- **Search box** (and every text field in the shell): "Undo", "Cut", "Copy",
  "Paste", "Select all".

### 14.8 The window menu

Right click on the title bar (or on its icon), Alt+Space, or Shift+right click on
the taskbar button:

- "Restore", "Move", "Size", "Minimize", "Maximize"
- ---
- "Move to desktop" › (the other desktops, "New desktop"), "Show on all
  desktops": KDE and GNOME have them here, where people look for them; before,
  only Task View's window menu had them. Not from the taskbar button, which
  doesn't know the window's id.
- ---
- "Close" (Alt+F4)

Items that don't apply are disabled (e.g. "Restore" on a window that isn't
maximized). "Move" and "Size" work with the arrows and Enter, as in Windows.
Double-clicking the title bar icon closes the window.

The compositor asks for it: for Vela's title bar (§9), for Alt+Space, and for
apps with their own title bar that send `xdg_toplevel.show_window_menu`
(GTK/libadwaita do this on right click on their bar). The compositor passes the
window and the point to the shell (the shell's socket), and the shell draws the
menu; what it can't do by itself through foreign-toplevel (keyboard Move and
Size) it sends back to the compositor on the command socket.

### 14.9 Desktop

The icons are the files of the Desktop folder (`XDG_DESKTOP_DIR`) plus the Recycle
Bin, on the primary output (`DesktopModel` and `Wallpaper.qml`). Dragging them is
a real drag between apps (wl_data_device, handled by the compositor with its
icon): it can end in another app, on a folder, on the Recycle Bin or back on the
desktop, where the icons move. The compositor also keeps Wayland's **implicit
grab**: while a button is held, the pointer stays with the surface it was pressed
on, even on another output (without it, a selection rectangle leaving the output
never received the release).

Vela keeps both the press and the release of a title-bar click or a
compositor drag. Forwarding just the press to the seat left its button
count elevated and blocked the next border resize. Only the initiating
button ends a move or resize. When a client starts the operation, as
Qt does with `QWindow::startSystemMove()` or `startSystemResize()`, the
seat already owns the press. Vela matches the XDG request serial to a
held button and sends its release back to the client. XWayland supplies
no such serial, so Vela uses the first press if still held or another
held button if it has already been released. When two pointers hold
the same button, only the last release ends the drag. Releasing a button
held before keyboard Move or Size leaves the keyboard operation active. The
[interaction tests](../tests/functional/test_interaction.py) check both
release orders for extra buttons and the next click after a drag.

- **Background**: "View" › ("Large icons", "Medium icons", "Small icons", "Auto
  arrange icons", "Align icons to grid", "Show desktop icons"); "Sort by" ›
  ("Name", "Size", "Item type", "Date modified"); "Refresh"; "Undo …" (the last
  action, Ctrl+Z); "Paste" and "Paste shortcut" (when there is something to
  paste); "New" › ("Folder", "Shortcut", then the document types); "Display
  settings"; "Personalize"; "Open in Terminal"; then the entries apps add for
  the Desktop folder.
- **Icons (files and folders)**: a row of icons (Cut, Copy, Rename, Share,
  Delete), then "Open", "Open with" ›, "Pin to Start", "Add to Favorites",
  "Compress to" › ("ZIP file", "7z file", "TAR file"), "Copy as path", "Open in
  Terminal" (folders), "Create shortcut"; the entries apps add; "Properties",
  always last when shown.
- **The entries apps add** are KDE's *service menus* (`kio/servicemenus`), a
  group of their own before Properties; those with an `X-KDE-Submenu` stay in
  that submenu. Windows 11 puts them behind "Show more options", a second,
  "classic" menu: one click more and two menus to learn, which Vela no longer
  has. Shift+F10 and Shift+right click open the same menu as the Menu key.

Files uses the same file menu (milestone 3), with "Open in new tab", "Open in
new window", "Open file location" (shortcuts), "Pin to Quick access" and
"Extract all" (archives) of its own; the folder's empty space has View, Sort by,
Refresh, Undo, Paste, Paste shortcut, New, Open in Terminal, the entries apps
add, and Properties.

In Vela 0.3.0, **Copy as path** (Ctrl+Shift+C) in Files and on the desktop
formats the selection for pasting after a command in a POSIX shell. The old
format used double quotes, which still allow variable and command expansion,
and newlines between paths, which can start separate commands. The
[shared helper](../common/shellquote.h) now single-quotes each path, escapes
embedded apostrophes and separates arguments with spaces. The desktop skips
the virtual Trash icon.

The `files-copies` test passed the clipboard text through `/bin/sh` and
recovered each original path as one argument, including a path with a newline.
The `shell-desktop-clipboard` test confirmed that filtering out Trash preserves
selection order and duplicate paths.

### 14.10 Task View and notifications

With virtual desktops (milestone 3, done: `shell/qml/TaskView.qml`,
`compositor/src/workspace.c`):

- **A window preview**: "Snap left", "Snap right", "Move to" › (the desktops,
  "New desktop"), "Show this window on all desktops", "Show windows from this app
  on all desktops", "Close".
- **A desktop preview**: "Rename", "Choose background", "Move left", "Move
  right", "Close".

On 0.3 a window leaving the current desktop gives up its pointer constraint
and any Move or Size operation. Switching desktops dismisses Alt+Tab and
cancels snapshots of hidden windows so a restore animation cannot make a
window reappear on the wrong desktop. Pinning a window during the slide
moves it back to the interactive layer immediately. A window withdrawn
during that slide can reuse its tree on a later map, so Vela detaches it
from the outgoing layer when it leaves the animation. An implicit grab
can still deliver a release to a hidden client. A delayed request from
that client cannot move the hidden window or lock the pointer. The
[window tests](../tests/functional/test_windows.py) and
[X11 tests](../tests/functional/test_x11.py) check pixels and focus.

Notifications (the "…" menu of the popup and of the notification center): "Turn
off all notifications for <app>", "Go to notification settings".

### 14.11 From Windows to Linux

| Windows item | In Vela |
|---|---|
| Settings and its pages | Vela's Settings app (`vela-settings`), opened on the right page |
| Installed apps, Uninstall | Settings > Installed apps; uninstalling via Flatpak, Discover or the package manager |
| Mobility Center, Power Options | Settings > Power |
| Event Viewer | the systemd journal viewer |
| System | Settings > About |
| Network Connections | Settings > Network and Internet (NetworkManager) |
| Terminal / Terminal (Admin) | the default terminal / the same with a root shell requested through polkit |
| Run as administrator | only for apps that support it (polkit); graphical apps as root under Wayland normally don't start, so elsewhere the item isn't there |
| Task Manager | the system monitor (later Vela's own) |
| Pinned, Recent (jump list) | pinned files saved by Vela; recent files from `recently-used.xbel`, which records which app opened each file |
| Tasks (jump list) | the `[Desktop Action …]` actions in the app's `.desktop` file |
| Share | the sharing portal, once it exists; until then the item isn't there |
| Device Manager, Disk Management, Computer Management, Run | not there (§14.6) |
| Show more options | not there: KDE's service menus are in the menu itself (§14.9) |

### 14.12 Hiding entries

Settings > Personalization > Context menu turns entries off, for whoever
doesn't want to see them: one card per menu (the desktop, files and folders,
a folder's empty space in Files, an app's taskbar button, an app in Start, the
Start button), opened to a switch per entry, then "Added by apps" with every
service menu installed, and "Show all" to bring everything back. Text fields,
the window menu and the tray's menus aren't there: the first two are what is
left when everything else fails, and the tray's belong to each app.

- Each entry the user can hide has a **key** (`desktop.view`, `file.copy`,
  `taskbar.recent`, `winx.files`; `service/<file>/<action>` for service menus),
  the same in the desktop's and in Files' file menus. A group of the jump list
  (Pinned, Recent, Tasks) is one key, its title included.
- The keys turned off are `menus/hidden` in `vela-shell.conf`, which Settings
  writes; `Style.hiddenMenuEntries` (Vela.Controls' `Appearance`) rereads it
  when the file changes, so the shell and Files follow at once.
- `MenuPanel` shows `visibleEntries`, its entries without the hidden ones
  (`shell/qml/menufilter.js`): a submenu or icon row left empty goes, and so do
  separators and group titles left with nothing to separate or title. A menu
  left with nothing doesn't open, and an open one left with nothing closes
  (the last pinned file removed from a jump list whose other entries are
  hidden). When the entries change while a menu is open, its submenus close
  and the keyboard selection stays on its entry or goes.
- Opened from the keyboard (Menu key, Shift+F10), the icon row's buttons are
  ordinary rows, so the arrows and letters reach Cut, Copy, Rename, Share and
  Delete.
- A menu taller than the output (8 from its edges) scrolls, with the wheel,
  and with the keyboard keeping the current row in view.
- `scripts/check-menu-keys.py` (ctest `context-menu-keys`) fails when a menu
  gives a key Settings doesn't list, or the other way round.
