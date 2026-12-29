# Touch and pen

How Vela takes input from touchscreens and pens, what reaches the apps and
how the desktop works without a mouse. [§11](#11-steps) tracks the work
from basic touch input to pen pressure and tablet mode.

> **Status** for Vela 0.3.0, checked on 27 December 2026.
> [#94](https://github.com/vela-desktop/vela/pull/94) includes steps 1 and 2.
> [#497](https://github.com/vela-desktop/vela/pull/497) added gestures,
> shell and Files interactions and the two Settings pages to that branch.
>
> **Remaining work** includes checking both steps on physical devices (§10),
> measuring latency and tuning the thresholds. Step 3 is still planned.
> See [§12](#12-open-questions) for open questions.

There is no reference machine with a touchscreen. Automated tests use
virtual devices (§10). The planned hardware checks use an Android tablet
as an external touchscreen, a 2-in-1 laptop and recordings of real devices
made with `libinput record` and replayed with `libinput replay`.

## 1. Goals

- **Touch works everywhere.** A tap does what a click does, in every app,
  Wayland or X11, and on everything Vela draws itself: the title bar, the
  borders, the shell.
- **Apps that understand touch get touch.** Scrolling, pinching and multi-finger
  input in a browser or an image viewer are the app's own, not a mouse
  imitation.
- **Nothing needs hover.** Every action that the mouse reaches by hovering has a
  touch path.
- **The system is a swipe away.** Notification Center, Task View and Start
  open from the edges of the screen, the one place a finger can reach from any
  app without covering it.
- **The pen is a pen** (step 3): pressure, tilt, eraser and buttons reach
  drawing apps.
- **No regression** for mouse and touchpad, and no cost on machines without a
  touchscreen.

## 2. Decisions taken

1. **Touch goes to the apps.** A surface whose client listens to `wl_touch`
   receives touch. A surface whose client doesn't receives an emulated pointer
   from Vela.
2. **X11 touch is always emulated.** Xwayland apps, Wine included, always
   receive the emulated pointer for touch, even though Xwayland itself listens
   to `wl_touch`: X11 touch support is uneven, and Wine games expect a mouse.
   The pen is different (step 3): Xwayland turns `tablet-v2` into XInput
   tablet devices attached to the core pointer, so X11 drawing apps get the
   pressure and the others still get ordinary pointer events (§6).
3. **Three steps** (§11):
   - **Step 1:** touch (native and emulated), the pen *as a mouse* (no
     pressure), Vela's title bar and borders by touch, press and hold, and
     two-finger scrolling (§5.1–§5.6).
   - **Step 2:** edge and multi-finger gestures, a shell that works without
     hover, and the settings pages (§5.7–§5.10).
   - **Step 3:** the pen as a pen, over `tablet-v2`, with pressure (§6), then
     tablet mode, where the shell adapts by itself (§7).
4. **Touch comes before the on-screen keyboard.** The keyboard has its own
   design ([#95](https://github.com/vela-desktop/vela/pull/95)) and does not
   hold up these steps: a laptop with a touchscreen still has its keyboard.
   What touch requires of it is in §8; the one piece that needs both, the
   keyboard showing by itself after a touch, lands with whichever comes second.
5. **Convertibles use the existing services.** The tablet-mode switch comes
   from libinput, the orientation from `iio-sensor-proxy`. Vela does not read
   sensors itself.
6. **One touchscreen per output, chosen simply.** A built-in device goes to the
   built-in panel; with one output every device goes to it; otherwise a device
   that is not built in goes to the output named in `vela.conf` (§5.2).
   Recognizing which external monitor a USB touchscreen belongs to is an open
   question (§12).
7. **The timings and the gestures are the user's.** Press and hold, double tap
   and how still a finger must be are set in Settings under Accessibility; what
   each edge and finger gesture does, in a Touchscreen page. The values in this
   document are defaults (§5.10).

## 3. Where Vela was before step 1

The starting point this document was written against; §11 says what each step
changes. Since step 1, `add_device` attaches touchscreens and pens to the seat,
which advertises touch while a touchscreen exists, and a finger gets a wider
resize band than the mouse (§5.5).

- **Touchscreens were ignored.** `add_device` in `compositor/src/input.c` handles
  keyboards and pointers; touch, tablet and switch devices fell into the
  `default` case. The seat never advertised `WL_SEAT_CAPABILITY_TOUCH`, so no
  app received touch and nothing happened when the screen was touched.
- **Touchpad gestures exist.** Three- and four-finger swipes open Task View,
  show the desktop, and switch app or virtual desktop (`vela_swipe_action`).
  The actions are reusable; only the recognition is touchpad-specific.
- **Vela draws the title bar and the borders** (`decoration.h`, `interact.h`):
  dragging, the buttons, double click and resizing are Vela's, not the app's.
  The resize band is 8 logical pixels outside the window (`BORDER_BAND`), sized
  for a mouse.
- **Snap layouts open on hover** over the Maximize button.
- **The shell is Qt Quick.** Qt listens to `wl_touch` and turns touches into
  mouse events for `MouseArea`, so most of the shell will respond to a tap as
  soon as the seat has touch. What depends on hover (tooltips, taskbar
  previews, hover states) will not.
- **The lock screen (`vela-lock`) has its own Wayland connection** and draws
  with QPainter. It handles touches directly (§5.9).
- **wlroots already applies rotation.** When an input device is mapped to an
  output (`wlr_cursor_map_input_to_output`), wlroots 0.20 applies the output's
  transform to touch and tablet coordinates (`apply_output_transform` in its
  `wlr_cursor.c`, in the touch and tablet handlers). Vela sets rotation on the
  `wlr_output` itself, so a mapped touchscreen follows the rotation with no
  calibration matrix. An unmapped device spans the whole layout and does not.
- **Tests inject input with `vela-input`** over the virtual pointer and
  keyboard protocols, enabled by `VELA_DEBUG_INPUT=1`. There is no standard
  protocol for virtual touch or pens. The command socket already has
  test-only commands (`test-output`), refused outside headless test sessions.

## 4. Invariants

Every change in §5–§7 follows from these.

1. **One sequence, one owner.** Who receives a touch sequence (an app over
   `wl_touch`, an app over the emulated pointer, or Vela) is decided at touch
   down and does not change. The only exceptions are Vela taking it back for a
   gesture, and an app asking to move or resize its window with the touch
   (§5.3), and only while the app can still be told, so that it never sees
   half a sequence as if it were complete. A `wl_touch` client gets
   `wl_touch.cancel`, which ends all of that client's touches at once
   (wlroots cancels per client, not per finger): taking back a gesture takes
   back every finger the client has. An app on the emulated pointer can only
   be taken back before its button goes down: `wl_pointer` has no cancel, and
   a release is a click or a drop.
2. **A touch lands on what is shown.** The same hit test as the pointer, in the
   output's coordinates as displayed: rotation, scale and position. A touch on
   a disabled or unplugged output goes nowhere; it is never spread across the
   layout, and a sequence never moves from one output to another.
3. **The pointer has one owner at a time.** Whatever presses first (a mouse
   button, a finger on the emulated pointer, the pen tip) owns the pointer
   until its release, and the others are ignored meanwhile, in both
   directions (§5.3). A real button and an emulated press never interleave.
4. **Locked means locked.** While the screen is locked, touch reaches only the
   lock surfaces, as the pointer does, and no gesture or press and hold runs.
   Locking ends what is in progress, as it already does for the mouse:
   `vela_lock_engage` clears the pointer focus and cancels a drag and drop,
   whether the pointer or a touch drives it (#127). Ending a sequence early
   always works the same way, here and in §5.2: native touches get
   `wl_touch.cancel`; an emulated pointer leaves the app's surface without a
   release, so nothing is clicked or dropped; pending holds, held-back edge
   touches and delayed presses are dropped; the rest of those sequences
   reaches nobody, not even the lock.
5. **Nothing in Vela is hover-only.** Every hover action in the compositor, the
   shell and Vela's apps has a touch path.
6. **No touchscreen, no per-device work.** Without touch or tablet devices
   the compositor has no listeners, timers or scene nodes for them. The shell
   and Settings watch seat capabilities for hotplug without polling.
7. **Test input stays in test sessions.** Touch and pen devices for tests are
   created by commands on the command socket (§10), refused like `test-output`
   unless the compositor runs on the headless backend with
   `VELA_TEST_COMMANDS=1`: never in a real session, not even with
   `VELA_DEBUG_INPUT`. Their input goes through the same routing as hardware,
   so it cannot get past the lock or the focus rules.

## 5. Touch, the pen as a mouse, gestures

Step 1 covers §5.1–§5.6, the cursor in §5.7, the lock in §5.9 and the
corresponding keys in §5.10. Step 2 adds gestures, the shell interactions
in §5.8 and the Settings pages.

### 5.1 Devices and the seat

`add_device` gains touch (`WLR_INPUT_DEVICE_TOUCH`) and tablet
(`WLR_INPUT_DEVICE_TABLET`) devices, attached to the cursor so their events
arrive through `wlr_cursor` with the transform applied. The seat advertises
`WL_SEAT_CAPABILITY_TOUCH` while at least one touch device exists. Tablets do
not change the capabilities until step 3: the pen is a pointer.

The first touchscreen also enables keyboard focus. Without a keyboard,
Vela gives wlroots a keyboard object with no keymap or keys so a client
that already has focus receives `wl_keyboard.enter` when it binds. Tapping
an app then sends the previous panel `wl_keyboard.leave`, which lets Qt
close Start, Quick Settings or Notification Center. A connected keyboard
takes over without a focus change. The seat keeps this capability across
unplug.

`touchscreen=no` in `vela.conf` disables input from touchscreens and pens
while keeping the devices detected (§5.10). A disabled or unmapped device
cannot wake an idle screen. A mapped device can wake its display, which
remains in the layout while asleep.

### 5.2 Which output a device belongs to

A touchscreen or pen is mapped to one output with
`wlr_cursor_map_input_to_output`, which also gives rotation (§3). The first
rule that applies wins:

1. A device that udev marks as built in maps to the enabled built-in panel, the output
   that `vela_is_internal_panel` recognizes by its connector (eDP, LVDS, DSI).
   The mark is `ID_INTEGRATION=internal`, which systemd sets for I²C, SPI and
   platform devices and for USB devices on a fixed port. The bus alone is not
   enough: many built-in touchscreens are USB.
2. With exactly one output enabled, any device maps to it, built in or not: a
   laptop with its lid closed and one monitor, or one external touch monitor.
3. A device that is not built in maps to the output named by
   `touchscreen-output=` in `vela.conf` (a connector name, such as `HDMI-A-1`),
   if that output is enabled.
4. Otherwise the device is left unmapped and its touches are ignored
   (invariant 2), with a line in the log naming the device and the setting.
   This includes a built-in device when the panel is disabled and more
   than one external monitor is enabled.

Without `libudev` CMake warns that the built-in mark is unavailable.
Physical devices then follow rules 2–4 as external devices. This keeps
single-output builds usable without guessing from the bus type.

The mapping is recomputed when outputs appear, disappear or are reconfigured,
and when `vela.conf` is reloaded. A device whose output changes, or goes away,
first ends the sequences it has in progress, as locking does (invariant 4): a
finger never carries on a drag on another output, or with a different scale or
rotation.

### 5.3 Native touch or emulated pointer

At touch down Vela hit-tests the point as it does for the pointer and decides
once, for the whole sequence (invariant 1):

| Under the finger | Goes to |
|---|---|
| Vela's title bar or a resize border | Vela (§5.5) |
| An X11 surface | the emulated pointer |
| A surface whose client listens to `wl_touch` (`wlr_surface_accepts_touch`) | `wl_touch`, through `wlr_seat_touch_notify_*` |
| Any other surface | the emulated pointer |

**Each touch device keeps its own state**: its fingers, the surface and client
each finger started on, the route chosen for it, and the gesture recognizer.
Gestures count the fingers of one device, never the seat's total, so two
touchscreens don't mix their fingers.

**Native touch.** Every finger is its own point, with the implicit grab that
`wlr_seat` keeps: a finger that leaves the surface keeps talking to it. A touch
down on a window activates it, like a click. If the window moves while the
finger is down (the mouse dragging it, a snap), the finger's coordinates follow
the surface where it is now; the finger is never moved to another surface.

**Emulated pointer.** The emulated sequence belongs to the device and lasts
from its first finger down until its last finger up or cancel. Only the first
finger drives the pointer: the cursor moves to the point, the left button goes
down, motion follows the finger, the button is released when that finger lifts
or is cancelled. Other fingers do not reach the app. Vela uses them for
two-finger taps and scrolling (§5.6) and multi-finger gestures
(§5.7), but only while the left button has not gone down yet (invariant 1).
Once it has, they are only tracked: each is forgotten at its own up or cancel,
none of them ever takes over the pointer, and if one is still down when the
first finger lifts, it stays ignored until it lifts too. The next sequence
starts with the device's next first finger. With `touch-hold=no` the press
still waits a moment (40 ms as a starting point), so that fingers put down
together are seen as two or three fingers, not as a click followed by a
gesture. Before sending a delayed button press or starting a scroll, Vela
checks the original surface, title button or border again. If it disappeared
or another window covered it, the touch cannot click or scroll that window.
A device cancel (palm rejection, §5.4) releases an ordinary button. An
active drag and drop is cancelled first so there is no drop.

**Who owns the pointer** (invariant 3). The mouse, the emulated pointer and the
pen as a mouse share one cursor on one seat. One place in the input code
decides every synthetic press, before `vela_interact_button`, so the mouse's
logic is not duplicated:

| The pointer is held by | New input | What happens |
|---|---|---|
| a mouse button | a touch that needs emulation, the pen tip | ignored until the button is released |
| a finger (emulated) | mouse motion or a mouse button | ignored: the finger's drag goes on |
| a finger (emulated) | the pen tip | ignored |
| a finger (emulated) | a touch on another touchscreen that needs emulation | ignored: its motion, presses, taps and two-finger scrolling (the owner is the sequence, not only "a finger") |
| the pen tip | a touch that needs emulation | ignored (libinput also mutes it, §5.4) |
| the pen tip | another tablet's pen | ignored: its motion, tip and buttons |
| nothing | mouse, pen or touch | routed normally |

Native touch is not on this table: it does not use the pointer.

**Drag and drop** started by touch is accepted: `wlr_seat` validates touch
serials, and the drag icon follows the finger, from the first moment and
whatever the mouse does meanwhile. A drag that a finger started
on a `wl_touch` app offers the drop only to apps that bound `wl_touch`
themselves: `wlr_seat` gives a touch point's focus to no other client. Every
toolkit binds it when the seat has touch (Qt, GTK, Chromium, Firefox and
Xwayland), so in practice this rules out only test clients. A drag from an
app on the emulated pointer is a pointer drag and reaches every app.
A window hidden before its drag request arrives keeps its original touch
until release but cannot start a drag. Cancelling an active drag ends the
offer and tells the source it can start another one. Ending only the seat
grab would leave some apps waiting for the first transfer to finish.

An accepted drop, by touch or mouse, gives its window the keyboard once the
drag ends, as a click there would: Enter after dropping a file into a chat
sends it, and does not open it again where it came from. A refused or
cancelled drag, and a drop on a panel or the desktop, leave the keyboard where
it was. A drag between two X11 apps stays inside Xwayland, where Vela cannot
see whether the drop was accepted: letting go of the mouse button over an X11
window is enough to give it the keyboard, by finger too, since X11 apps get the
emulated pointer. A menu there stands for the window it belongs to.

**Moving and resizing by an app's own title bar.** Apps that draw their own
bar (Firefox, Chromium and Electron apps, GTK) answer a finger on it with
`xdg_toplevel.move` or `.resize` and the touch down's serial. Vela accepts
the request when `wlr_seat` validates the serial for the only point on
`wl_touch`, from the window's own client on that window. The app then gets
`wl_touch.cancel` and the finger leaves `wl_touch`: it becomes the emulated
pointer's first finger, already pressed, for the rest of the sequence, and
drives the move or the resize exactly as a finger on Vela's bar does (§5.5),
snapping included. The app never sees a pointer press, so it sees no release
either. Other fingers of the device reach nobody until the last one lifts. A
request with a pointer serial goes through the mouse's checks as before.
An app can also ask for the window menu with the serial of its own live
touch on that window. Lifting the finger ends that permission.
Only Vela can do this part: holding a finger on such a bar, or on its
Maximize button, means whatever the app does with a long touch, and Vela's
window menu and snap layouts (§5.5) are not offered there.

### 5.4 The pen as a mouse

The pen drives the emulated pointer, never `tablet-v2` (that is step 3):

- in proximity, hovering: the cursor follows the pen and is shown;
- tip down: left button; the eraser end behaves like the tip;
- barrel button: right button; a second barrel button: middle button;
- pressure, tilt and distance are ignored.

A stroke interrupted by a lock, a mapping change or disabling touch stays
ignored through tip up or proximity out. While disabled Vela tracks the
pen's position without moving the pointer or waking the screen. A barrel
click after re-enabling uses that position. Changing the mapped output or
rotation requires fresh coordinates first.

**Palm rejection** is libinput's. It pairs a pen with a touchscreen: the one on
the same physical device if there is one, otherwise the first it finds. While
the pen is in proximity, libinput cancels the touches already down and ignores
new ones, on the whole screen or in an area around the pen, until shortly after
the pen leaves. wlroots passes the cancellation on as a touch cancel, which
Vela handles like any other. The 2-in-1 checks (§10) verify the pairing.

libinput's documentation speaks of device groups, but its code (1.32) pairs a
pen with an unrelated touchscreen when none shares its device. An external
drawing tablet can therefore mute the laptop's touchscreen while its pen is
near the tablet. libinput has no setting for this, and Vela does not work
around it.

### 5.5 Vela's title bar and borders

- **Tap** on a title bar button: the button, with its pressed state.
- **Drag** on the title: moves the window, with snapping to edges and corners
  as with the mouse. The drag starts past the touch tolerance (§5.10), larger
  than the mouse's threshold.
- **Double tap** on the title: maximize or restore, with its own time and a
  larger distance tolerance than double click (§5.10). On the window icon
  it closes the window. Both taps must be consecutive, so dismissing the
  window menu with a tap elsewhere breaks the pair.
- **Press and hold** on the title or the icon: the window menu.
- **Press and hold on Maximize:** the snap layouts, which the mouse gets by
  hovering.
- **Resizing:** touches use wider bands than the mouse: 16 logical pixels
  outside the window and 24 at the corners as a starting point. A fingertip
  covers far more than a cursor's hotspot, and the band outside the window
  takes nothing from the app.

### 5.6 Press and hold, and scrolling, for emulated apps

Apps on native touch handle press and hold and scrolling themselves (Qt and
GTK do). For apps on the emulated pointer, and on Vela's own surfaces, Vela
does it:

- **Press and hold = right click.** A finger held still for the hold time
  (500 ms by default, §5.10) grows a ring under it. The compositor clips the
  ring to the touched display.
  When the ring is complete nothing is sent yet: lifting the finger then sends
  a right click (press and release) at the point where it lifted, so the menu
  opens after the finger has left the screen and the lift cannot pick an item
  in it. Moving past the tolerance before the ring completes cancels the hold
  and continues as a left-button drag; moving after it completes changes
  nothing. The left press is delayed until the finger moves or the hold is
  decided, so the app sees either a left click, a drag, or a right click,
  never a mix. Taps in emulated apps therefore arrive at touch up. With
  `touch-hold=no` a finger that stays still gets its press once the wait of
  §5.3 is over (40 ms), finger still down; one lifted sooner is a tap decided
  at touch up. Neither sends the press at touch down itself. A tap decided at touch up
  sends the press and the release in separate `wl_pointer.frame` groups,
  16 ms apart as a starting point. A frame groups events, it is not a display
  frame: the gap is what lets games that read the button state at intervals
  see the click.
- **Two-finger tap = right click**, at once: a second finger put down before
  the first finger's press is decided, and both lifted before the hold time,
  counted from the first finger down, without moving past the tolerance.
  "Before" is told by the events' times, not by the press timer, which may
  run late; once the hold is complete, a second finger no longer makes a
  pair and the lift is still the hold's right click. The
  second finger is not timed against the first: a hand puts two fingers down
  tens of milliseconds apart, more than the wait of §5.3, and with press and
  hold on the app has seen nothing yet. With `touch-hold=no` the press is
  decided at the end of that wait, so there the fingers must come down within
  it. Press and hold stays too: it needs one hand and no coordination, and it
  is the gesture people find without being told.
- **Two fingers moving together = scrolling**, sent as continuous axis events,
  in the touchscreen's natural direction, where the pointer is. It goes on
  only while nothing else uses the pointer: the mouse moving or pressing, the
  pen, or another touchscreen's finger moving it ends the scroll, with its
  stop sent to what was scrolled before the pointer leaves it; those fingers
  then scroll nothing more.
- **No hold for games.** While the surface under the finger holds a pointer
  constraint (`pointer-constraints-v1`, locked or confined), which is almost
  always a game, the left button goes down at touch down: no hold, no wait, no
  delay. Other fingers are then ignored (§5.3), so two-finger taps, scrolling
  and multi-finger gestures don't apply there; edge swipes still do (§5.7).
- **No hold while locked.** The lock has no context menus: a tap arrives at
  once, and no ring shows which key of an on-screen keyboard is held.

The emulated press goes through these states, and only these:

| State | The app has seen | Leaves it when |
|---|---|---|
| **Pending** | nothing | the finger moves past the tolerance, the wait of §5.3 ends with `touch-hold=no`, or a pointer constraint holds: **Pressed**; the hold time passes: **Held**; touch up: **Tap**; a gesture, the lock, a mapping change or a cancel takes it back: **Cancelled** |
| **Held** | nothing (the ring is complete) | touch up: **Right click**; the lock, a mapping change or a cancel: **Cancelled** |
| **Pressed** | the left button down | touch up or an ordinary device cancel leads to **Released**. Locking, changing the mapping or cancelling a drag and drop leaves the surface without a release (invariant 4) |
| **Tap** | press, then release in another frame | done |
| **Right click** | a right click where the finger lifted | done |
| **Released** | the left button up | done |
| **Cancelled** | nothing | done |

**Timing checks for step 1.** On a 1280×800 headless output at 120 Hz
(Ryzen 9 9950X, Radeon RX 9070 XT, RADV), Qt's KDialog and GTK's Zenity
both responded to an 85 ms native touch. Firefox reported three touch
clicks on a local page for three contacts lasting 45, 90 and 135 ms.
With KDialog on Xwayland, twelve 65 ms taps produced one press and release
each, 16–17 ms apart by the Wayland event timestamps. A 470 ms contact
produced a left click and a 530 ms one a right click. With hold disabled,
the button went down about 40 ms into each of ten 150 ms contacts. WineMine
on Xwayland revealed a square with the 16 ms gap. These checks cover
software delivery. Measuring panel and digitizer latency still needs hardware.

### 5.7 Gestures

**Edge swipes.** Each edge has a configurable action (§5.10).

| From the edge | Opens by default |
|---|---|
| right | Notification Center |
| left | Task View |
| bottom | Start |
| top | nothing |

Besides opening a panel, an edge can open and close the on-screen keyboard
(§8), once it exists.

The edges belong to the mapped display after rotation, including an edge
shared with another display. A panel opens on the display where the gesture
began, even when the pointer or the active window is elsewhere. The same
gesture on another display moves the panel there. On the same display it
toggles the panel.

Within 16 logical pixels of the nearest enabled edge, the compositor holds
back the first contact for up to 200 ms. Moving 32 pixels inward claims it.
Moving along the edge, lifting, adding a second finger, filling the 64-sample
buffer or reaching the deadline returns the sequence to the original target.
Native apps receive the original event times and a frame after each replayed
sample so a flick keeps its speed. A short emulated tap keeps its 16 ms
button gap. A disabled edge adds no delay.

Cancellation, locking, remapping and loss of the original target discard
the buffered events. A system prompt, a modal panel or an ongoing grab can
also prevent a gesture. An app inhibiting keyboard shortcuts still leaves
the edges available.

Over a fullscreen app the first swipe shows a small tab at the edge. A
second swipe starting on that tab within two seconds opens the panel.
The tab is tied to the same fullscreen window, device and edge. A game or
video can stay in front after an accidental swipe. In Settings you can
also let the first swipe open the panel or give fullscreen apps the edges.

**Three and four fingers** on the screen do what they do on the touchpad: up
for Task View, down for the desktop, sideways for app or desktop switching.
They have their own settings, with the touchpad's choices and defaults, so the
touchscreen and the touchpad can differ.

Every finger must start on the shell, a window decoration or an app using
the emulated pointer. Once Vela recognizes the gesture it cancels the
shell's contacts. An emulated app has seen nothing yet (invariant 1).
An app on native `wl_touch` keeps every finger (§1), so a drawing app, a
map or a browser can use three or four fingers itself. Edge swipes still
work over those apps.

The compositor identifies its shell by the client process. A layer name
alone never makes a client eligible. A swipe can take over a waiting
two-finger pair until scrolling starts. A fourth finger arriving before the
gesture is claimed sets a new starting point. The fingers must travel
together, at least 8 logical pixels each in the dominant direction and
32 on average. Lifting the first finger finishes the gesture. As on the
touchpad, switching apps advances one step per 140 units and the vertical
and desktop actions need more than 90. For a touchscreen these are logical
pixels. A shortcut inhibitor prevents these multi-finger gestures.

`wl_touch.cancel` applies to a whole client. Taking over the shell's
contacts therefore ends its contacts on a second screen too. Native touches
in other clients continue. Vela uses separate state for the touchpad and
each touchscreen and permits one system swipe at a time.

**The cursor** (step 1) is hidden as soon as the screen or the pen tip is
touched, since it would sit where the finger already is, and shown again at
the first motion of a real mouse or touchpad, or when the pen comes into
proximity or moves while hovering. An app's own cursor image comes back with it,
also while a mouse button is held, when no new pointer enter makes the app
set it again. Native touch does not move the cursor; the emulated pointer
does.

### 5.8 The shell and Vela's apps without hover

Qt tells the shell which device generated an event. `TouchPress` observes
touch passively, leaving the button or list free to handle a click or take
over a flick. It measures the hold from the original down to the release,
including any time spent waiting at an edge. A hold opens the menu on
release so it cannot also choose an item.

- **Context menus.** Hold a taskbar button, recent file, desktop icon, Start
  item, Quick Settings tile, Task View card or file for its right-button menu.
  Holding a selected file preserves a multiple selection.
- **Taskbar.** Tap a group to show its previews, even when another app has
  focus. Tap again to hide them. Touch previews have a visible Close button.
  Touching the taskbar does not show tooltips.
- **Notifications.** A finger on the popup stack pauses expiry. Swipe a
  popup right by at least 30% of its width to dismiss it. A short drag or
  cancellation returns it to its place. Hold a card in Notification Center
  to dismiss it. A tap can open the notifying app without moving the mouse
  or first giving the popup the keyboard ([window activation](configuration.md#window-activation)).
- **Lists and panels.** Flick to scroll Start, Quick Settings, Notification
  Center, clipboard history, Settings and Files. In Files, tap to select,
  use Ctrl or Shift to extend a selection, and double tap to open. Tapping
  during a flick stops it. Two taps must be consecutive and on the same
  item, also on the desktop. Vela numbers contacts across the seat so a
  tap on the taskbar breaks a pair even if Files keeps focus. Activating
  an app also breaks a pair on a desktop icon.
  Dragging with a finger scrolls the lists in Files and Start. Use a
  mouse to drag files out or pin apps by dragging.
- **Snap layouts.** Hold the title bar's maximize button, then tap a zone.
  A tap outside closes the layouts.

Target sizes stay as they are until tablet mode (§7), which brings larger
targets and spacing.

### 5.9 The lock screen

`vela-lock` listens to `wl_touch`. Tapping the clock or password field opens
its [built-in keyboard](keyboard.md). A key activates on release. Dragging
away or cancelling the touch leaves the field unchanged. Lockers without
`wl_touch` receive an immediate pointer press (§5.3). Locking cancels any
contacts already down (invariant 4) and disables press and hold (§5.6).

### 5.10 Settings

Settings writes these keys in `vela.conf` and reloads them like other input
settings. The compositor, Settings and the Qt controls share the ranges
and defaults in `touch_config.h`.

The links and search results in Settings and Start follow the seat's touch
capability. Both apps use Qt's Wayland registry so the observer follows the
new seat when Qt reconnects after a compositor restart. A touchscreen turned
off with `touchscreen=no` is still detected, so it can be turned back on
with a mouse or keyboard. Disconnecting the last touchscreen hides the
links and leaves an open page showing “No touchscreen” until the device
returns. Direct links still work. A pen on its own does not reveal these
pages. Its settings remain available in `vela.conf`.

The output selector stores a connector name. If the chosen display is off
or disconnected the choice stays visible and takes effect again when it
returns. Leaving it unset on a multi-display system leaves external
touchscreens and pens unmapped.

**Accessibility › Touch**: how the touch is read, for people who need more
time or have less steady hands.

| Setting | `vela.conf` | Default |
|---|---|---|
| Press and hold for a right click | `touch-hold=yes` | on |
| Press and hold time | `touch-hold-time=500` | 500 ms (300–2000) |
| Double tap time | `touch-double-tap-time=500` | 500 ms (200–1500) |
| How far a finger may move and still tap or hold | `touch-tolerance=8` | 8 logical px (4–32). Two taps on a title bar, a file or a desktop icon can be up to twice that distance apart. |
| Show where the screen is touched | `touch-indicator=no` | off |

The tolerance also sets how far a drag must go before it starts (§5.5). The
indicator draws a circle under every finger, for presentations and for people
who want to see what the screen received. It is not drawn while the screen is
locked: over an on-screen keyboard it would show the password to whoever is
watching. Press and hold, and its ring, are off while locked too (§5.6).

**Touchscreen** (next to Mouse and Touchpad): which output, and what the
gestures do.

| Setting | `vela.conf` | Values | Default |
|---|---|---|---|
| Touchscreen and pen input | `touchscreen=yes` | yes, no | yes |
| Output for touchscreens and pens that are not built in | `touchscreen-output=` | a connector name, or empty | empty (§5.2) |
| Right edge | `touchscreen-edge-right=notifications` | `notifications`, `quick-settings`, `task-view`, `start`, `desktop`, `keyboard`, `no` | `notifications` |
| Left edge | `touchscreen-edge-left=task-view` | same | `task-view` |
| Bottom edge | `touchscreen-edge-bottom=start` | same | `start` |
| Top edge | `touchscreen-edge-top=no` | same | `no` |
| Over fullscreen apps | `touchscreen-edge-fullscreen=tab` | `tab`, `yes`, `no` | `tab` |
| Three-finger gestures | `touchscreen-three-fingers=app` | `app`, `desktop`, `no` | `app` |
| Four-finger gestures | `touchscreen-four-fingers=desktop` | `app`, `desktop`, `no` | `desktop` |

An unknown value is read as the default, as for the touchpad's gestures. The
`keyboard` action does nothing until the on-screen keyboard exists.

## 6. Step 3: the pen as a pen

Vela implements `tablet-v2` (`wlr_tablet_v2`). The decision of §5.3 extends to
the pen: a surface whose client binds `tablet-v2` for the seat
(`wlr_surface_accepts_tablet_v2`) receives the tool directly, with proximity,
tip, pressure, tilt, distance, rotation, the eraser as its own tool type, and
the buttons; any other surface keeps the emulated pointer of §5.4. Xwayland
binds `tablet-v2` too, so X11 apps get the pen (decision 2). That X11 apps
receive the pressure and tilt, not only the motion, is tested with an X11
client that reads them from XInput (§10). The tool's cursor is the one the app
sets for it.

A **Pen** page in Settings holds what to do with the buttons, which output the
pen belongs to, and the pressure. libinput has no pressure curve, only a range
(`libinput_tablet_tool_config_pressure_range_set`): where the pen starts to
register and where it saturates. Vela applies its own curve (soft, linear,
firm) to the normalized value before
`wlr_tablet_v2_tablet_tool_notify_pressure`. It leaves libinput's range at its
default unless the user moves where the pen starts or saturates: a custom
range puts the tip threshold at the new minimum and turns off libinput's
automatic pressure-offset detection, which worn pens rely on. The Pen page
says so next to that setting.

**A pen on the touchpad**, as some laptops have, is handled once a tester's
machine shows how it is exposed: a tablet device of its own, or the
touchpad's.

## 7. Step 3: tablet mode

When libinput's tablet-mode switch reports tablet mode, the shell adapts by
itself, without a setting: larger targets and spacing on the taskbar and in
the panels, and the on-screen keyboard shown for every text field (not only
those touched, §8). Rotation follows `iio-sensor-proxy` while in tablet mode,
with a rotation lock in Quick Settings; automatic rotations are not saved to
`outputs.conf`.

The devices are libinput's job: in tablet mode it suspends the built-in
keyboard and touchpad, not external ones, and resumes them when the mode ends.
It also reports the switch's state when the switch appears, so Vela starts in
the right mode, and the shell gets the current mode again when it restarts.
Without a tablet-mode switch there is no tablet mode.

## 8. What touch requires of the on-screen keyboard

The on-screen keyboard has its own design
([#95](https://github.com/vela-desktop/vela/pull/95)). Touch asks these of it:

- **It appears only for touch.** It opens by itself when a text field gets the
  focus from a touch or a pen, never from the mouse or the keyboard, so on a
  laptop with a keyboard it never gets in the way. The compositor knows which
  device made the last press on the seat.
- **It can be opened by hand**: from the taskbar's notification area (always,
  only with a touchscreen, or never), from a shortcut, and with the `keyboard`
  edge action (§5.10).
- **Tapping it changes nothing else.** A touch on the keyboard neither moves
  the focus nor closes the shell's panels or the app's menus.
- **The lock screen has its own keyboard.** In 0.3 `vela-lock` handles
  touch input locally (§5.9), independently of the desktop keyboard.
- **In tablet mode** it appears for every text field (§7).

The first requirement needs both pieces: it lands with whichever of touch and
the keyboard comes second, with its tests.

## 9. Not in scope

- Gestures configurable per app.
- Gestures drawn by the user (shapes, custom finger counts).
- Pads with buttons and rings (Wacom-style tablets) before step 3. They are
  ignored until then.

## 10. Tests

**Unit tests (GoogleTest).** The decisions are pure functions without
wlroots, so they run on CPU-only CI: the routing table of §5.3, the
pointer-owner table, the emulated press's states (§5.6), the device-to-output
rules of §5.2, the ranges and defaults of §5.10, edge recognition and
multi-finger gestures. A device's whole sequence is pure too
(`touch_sequence.c`): which finger drives the pointer,
pairs and ignored fingers, the tap's release after its gap, taking back,
adopting a finger from an app's own title bar, the pen's buttons. It reaches
wlroots only through a table of calls, which the unit tests replace with a
recorder, so each sequence of events is checked against what the seat would
receive, in order.

Qt tests cover taps and holds in the shell, tap selection and scrolling
in Files, both settings searches, hotplug of the selected output and
rollback on a rejected write. Tests with the compositor check edge replay
against the client's event times, the four panel shortcuts across two
displays, notification activation and every snap zone at 100%, 125% and
150%. The internal display edge is also tested in all four rotations.
The tests unplug a display with a panel open, cancel a drag in Task View
and restart a supervised compositor with the Touchscreen page open.

On the machine in §5.6, a headless output at 1920×1080 passed the same
native touch, pointer emulation, pen, edge and multi-finger checks at
100%, 125% and 150% with each of 60, 90, 120, 144, 165, 180, 240 and
360 Hz. These are simulated refresh rates. Physical scanout, latency
and VRR still need hardware checks.

**Functional tests.** Two test commands on the command socket, `test-touch`
and `test-pen`, refused outside headless test sessions (invariant 7), create
real `wlr_touch` and `wlr_tablet` devices inside the compositor. They go
through `add_device`, the mapping and `wlr_cursor` exactly like hardware,
rotation included:

```
test-touch add NAME [internal] | test-touch NAME remove
test-touch NAME down ID X Y [defer] | test-touch NAME move ID X Y [defer]
test-touch NAME up ID [defer] | test-touch NAME cancel
test-pen add NAME [internal] | test-pen NAME remove
test-pen NAME in X Y | test-pen NAME move X Y | test-pen NAME out
test-pen NAME down | test-pen NAME up | test-pen NAME button N pressed|released
test-pen NAME tool pen|eraser | test-pen NAME pressure P | test-pen NAME tilt X Y
test-pen NAME distance D | test-pen NAME rotation R
```

X and Y of `down`, `move` and `in` are in the device's own range, 0 to 1, as
hardware reports them; the compositor maps them to the output. `tilt X Y`
takes degrees, -90 to 90. NAME is letters, digits, `-` and `_`, and not `add`
itself (`test-touch add remove` would otherwise name a device `remove`). Each command replies once it has been
handled, so a test's events arrive in the order it sends them. A touch event
with `defer` leaves the hardware frame open until the next event without it.
This tests contacts that begin or end in the same frame. Test devices
have no udev device, so `add` says whether each is built in, and
`test-output add` accepts a unique name (`eDP-1`, through `wlr_output_set_name`)
for an output standing for the built-in panel. The backend reserves the
`HEADLESS-` prefix for unnamed outputs. Pressure, tilt, distance, rotation
and the tool type are ignored until step 3, but the commands carry them from
step 1, so that step 3 does not have to change them. A device lives until its
`remove` or the end of the session; removing one with fingers down is how the
tests unplug it.

`vela-pattern --log-touch` binds `wl_touch` and logs what it receives, next to
its `--log-pointer`; without it, a vela-pattern window does not listen to
touch and gets the emulated pointer. It logs `touch-ready` once the compositor
has its `wl_touch` (again after the capability comes back): the tests touch
only then, since the capability reaches the app on its own socket.
`--drag-icon` gives its drags a magenta icon. The scenarios:

- a tap and a drag reaching a touch-aware client as `wl_touch`, with several
  fingers;
- a client without `wl_touch` and an X11 window receiving the emulated pointer;
- a tap on an output rotated 0°, 90°, 180° and 270°, with a fractional scale,
  and with two outputs side by side, landing on the right spot;
- each rule of §5.2: a built-in touchscreen still mapped to `eDP-1` with a
  second output connected; one output and a device not built in mapped to it;
  two outputs and `touchscreen-output=` choosing one; two outputs without it
  and the device left unmapped;
- an output reconfigured, moved or turned off with a finger down: the sequence
  ended as locking ends it, nothing carried to another output;
- dragging the title bar, double tap, press and hold for the window menu,
  resizing from the wider band;
- an app with its own bar asking to move and to resize its window with a
  touch serial (`vela-pattern --move-on-touch`, `--resize-on-touch`): the
  window follows the finger, the app gets `wl_touch.cancel` and nothing more
  of the finger, not even a pointer button, a second finger meanwhile reaches
  nobody, and the next touch starts a new grab;
- the cursor hidden on touch and shown again on mouse motion, an app's own
  image too while a mouse button is held;
- a native finger's coordinates following its window when it moves, and a
  touchscreen removed and added again reaching the app;
- press and hold sending a right click only at touch up, a two-finger tap
  sending one at once (also with the second finger well after the first),
  and two-finger scrolling;
- on a surface holding a pointer constraint, the button going down at touch
  down;
- a cancel from the device (palm rejection) during a native and an emulated
  sequence;
- a tap on an emulated surface arriving as a press and a release in different
  frames;
- a second finger after the emulated button is down: ignored, no scrolling,
  still ignored after the first finger lifts, and the next first finger
  starting a new sequence; two fingers put down together with
  `touch-hold=no`: scrolling, no click;
- each row of the pointer's owner table (§5.3): a mouse button held while a
  touch lands, the mouse moving or clicking while a finger drags, the pen tip
  during a finger press and the reverse; the owner's drag goes on, and no
  press appears that nobody made; the mouse moving or pressing ending a
  two-finger scroll with its stop;
- a longer hold time and a larger tolerance from `vela.conf` taking effect
  after a reload, and `touch-hold=no`;
- the pen as a mouse: hover, tip, eraser, barrel buttons; its output changing
  with the tip down leaving no release;
- drag and drop by touch, including a second drag from the same app and
  the icon staying under the finger whatever the mouse does. Cancelling or
  unplugging over the target drops nothing. The keyboard works afterwards;
- nothing reaching the apps while locked; a tap on the lock screen showing the
  password;
- locking with a finger down on a native or emulated app, a grabbed popup
  or a native drag and drop. The client gets a cancellation or loses the
  pointer without a click or drop. Press and hold is off while locked.
  A finger or pen held across unlock leaves the desktop pointer free;
- with no touch device, compare an idle headless session with one still
  480×360 client on `main`, step 1 and step 2. Five alternating three-second
  samples per build at 1920×1080, 60 Hz with RelWithDebInfo on the hardware
  in §5.6 recorded zero additional main-thread scheduling slices and zero
  process CPU ticks in every sample;
- in step 2: each edge swipe opening its panel; an edge set to another action
  or to `no`; a held-back touch replayed to the app with its original
  timestamps; the three fullscreen choices; three- and four-finger gestures
  over the shell and over an emulated app, the shell's fingers cancelled; over
  a native app every finger reaching the app and no gesture; the touch
  indicator, and none while locked;
- in step 3: a `tablet-v2` client receiving pressure, tilt, distance,
  rotation and the eraser as its own tool, through Vela's pressure curve; an
  X11 client reading XInput receiving the pen's pressure and tilt, not only
  its motion.

Then what must not break:

| Scenario | Checked |
|---|---|
| The touchscreen removed during a drag | no sequence or button left stuck; a drag and drop it started is cancelled, not dropped |
| The output turned off during a touch | the touch is not moved to another output |
| The surface destroyed during a hold | the hold ends, nothing points at the old surface |
| `vela.conf` reloaded with fingers down | the sequences in progress finish with the old values, unless the device's output changed (§5.2) |
| The pen leaving proximity with the tip down | the button is released and the state cleared |
| The pen's output changing, or the tablet unplugged, with the tip down | left without a release, as a finger's (invariant 4): nothing is clicked or dropped |
| Two touchscreens at once | fingers, IDs and gestures stay per device |

**On real hardware.** Three sources, each for what the others cannot tell:

- **An Android tablet as an external touchscreen.** Weylus, over USB with
  `adb reverse`, mirrors one output through the screen-cast portal and
  creates uinput devices for the fingers (multitouch, up to five) and for the
  stylus (pressure and tilt). Its devices are not built in, so they map
  through rule 2 or 3 of §5.2. It checks steps 1 and 2 on real apps with real
  fingers, and step 3's pressure with a real stylus. Its latency makes it a
  poor judge of timings.
- **A Vela user with a 2-in-1 laptop.** A short checklist: that udev marks the
  touchscreen and pen as built in (`ID_INTEGRATION=internal`), that libinput
  pairs the pen with the touchscreen (its debug log says so), tablet mode and
  rotation, a pen on the touchpad if there is one, and the hold time,
  tolerance and band sizes tried by finger.
- **`libinput record`** of the tester's devices, replayed with
  `libinput replay` on another machine, to reproduce a problem without the
  hardware.

## 11. Steps

Each step is one pull request with its tests, one commit per group.

| Step | Content | Sections |
|---|---|---|
| **1** (#94) | The test commands and `vela-pattern --log-touch`. Touch and tablet devices, seat capability, mapping, native `wl_touch`, cursor hiding, pointer ownership and emulation (also X11), pen as a mouse, title bars, resizing, drag and drop and locking. Press and hold, two-finger taps and scrolling, input settings and measurements on real apps. | §5.1–§5.6, §5.7 (cursor), §5.9 |
| **2** | Edge swipes, multi-finger gestures where Vela owns the touch, the touch indicator, the shell and Vela's apps without hover, the Accessibility › Touch and Touchscreen pages | §5.7–§5.10 |
| **3** | `tablet-v2` (Xwayland included, with the XInput test), the pressure curve and range, the Pen page; then tablet mode (built-in keyboard and touchpad left to libinput) and automatic rotation | §6, §7 |

The on-screen keyboard (#95) follows its own plan; §8 says which requirement
needs both.

## 12. Open questions

- **External touch monitors.** A USB touchscreen has no reliable link to the
  connector it is drawn on, so step 1 asks for the connector in `vela.conf`
  when there is more than one output. Candidates for doing better: match the
  touch device's USB parent to the monitor's (some monitors share a USB hub),
  match the device's name to the model in the monitor's EDID, a per-device
  output choice in the Touchscreen page, a "touch the screen you mean"
  calibration.
- **The top edge's default.** It is `no` for now. In fullscreen apps it could
  show the window's title bar, as an action of its own.
- **The magnifier.** With the screen magnified, a touch should land on what is
  shown, and panning needs its own gesture.
- **Default values** (hold time, tolerance, edge zone width): the defaults of
  §5.10 are to be tried with the 2-in-1 tester. They stay in logical pixels,
  not millimeters: the default scale already comes from the panel's DPI, and
  an EDID can report no physical size at all.
