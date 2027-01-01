# Vulkan device-loss and fatal-render policy — beta 0.1

> **Status:** Implemented in #147, merged 30 October 2026. **Checked:** 17 November 2026, `d784004`.
>
> **Remaining:** a real GPU reset, not tested on the daily-use machine (see below).

## Failure classification

- `VK_ERROR_DEVICE_LOST` latches `vk->loss.lost` on the first error and
  records the originating operation. It is terminal, distinct from
  `VK_ERROR_OUT_OF_HOST_MEMORY`, `VK_ERROR_OUT_OF_DEVICE_MEMORY` and other
  recoverable errors.
- An unrecoverable render/synchronization failure (for example a failed GPU
  timeline wait after a successful queue submission) sets
  `vk->terminal_error`, **not** `vk->loss.lost`. The compositor must never
  signal a client-facing completion point when GPU completion is unknown.
- Both terminal states terminate the Wayland event loop and prevent additional
  GPU work, pool reuse, timeline polling and blocking waits.
- `VELA_EXIT_DEVICE_LOST = 79` is reserved for true device loss, including
  a `VK_ERROR_DEVICE_LOST` from `vkCreateDevice`, whose status survives the
  destruction of a partially initialized Vulkan context. Other terminal failures exit with
  code 1. The existing supervisor uses its bounded crash budget (three failures
  within one minute); a clean logout still exits with 0.
- In supervised sessions, terminal failures skip the compositor's systemd
  `stop` hook: the supervisor keeps the session and Wayland socket across a
  restart and invokes the stop hook if it finally ends the session. **Direct
  launches** have no supervisor, so their compositor always runs the stop hook
  when a real session was established.

## Screen wake and restart in 0.3

After idle blanking, each output gets up to five retries for a failed
modeset and a fresh series for the first scene frame. Both use delays of
100, 200, 400, 800 and 1600 ms. Input cannot shift a pending timer.
Damage can bring the scene back sooner without consuming the retries.
After exhaustion or a timer error, fresh input can start another series
after 1600 ms. If the modeset succeeded, only the scene needs a retry.
A successful blank or output configuration, or unplugging the monitor,
cancels recovery. A refused blank preserves it. A timer uses the current
lock state. On locked DRM outputs the first modeset must still carry an
opaque black buffer.

While a monitor is waking, a power source change recomputes the screen
deadline from the existing inactivity origin, even when the previous
timeout was Never. The delayed wake itself does not count as activity.

The session log identifies the connector and wake attempt. Follow the
protected buffer acquisition and Vulkan submission when locked, the
modeset commit sequence, the first scene buffer and submit or direct
scanout, and the first successful presentation at or after the modeset.
Each distinct scene step or failure is logged once per wake. A successful
retry reports the total number of failed frames, including redraws
triggered by animations.
The black buffer itself can present before the scene is ready. These
messages do not certify lock coverage or identify the driver cause of
[#410](https://github.com/vela-desktop/vela/issues/410).

A terminal renderer error stops recovery on that device. The backend can
announce an output and render during startup. Entering `wl_display_run`
would reset an earlier termination request and strand the supervisor
waiting for the child. Check the renderer before dispatch and preserve
exit status 79 for device loss even if backend startup also fails.
The existing restart limit and lock state still apply.

`compositor.output-wake`, `compositor.output-recovery` and
`compositor.startup-failure` inject failures without a GPU.
`functional-session` checks the wake log and virtual presentation on two
headless outputs. Physical DisplayPort wake and the original driver
rejection still need [dedicated hardware](https://github.com/vela-desktop/vela/issues/494).

## Wayland connections at logout

On the 0.3 branch the supervisor and compositor share a listening socket.
After a crash or a terminal renderer failure it queues connections for the
next compositor. Disabling `QT_WAYLAND_RECONNECT` would lose this recovery.
At logout the same queue could leave Qt waiting for a replacement that
would never start. Qt 6.12.1 could then crash while recreating a surface
([#397](https://github.com/vela-desktop/vela/issues/397)).

For an orderly exit the compositor stops dispatching events, then calls
`shutdown(SHUT_RDWR)` on the shared listener before disconnecting clients.
The supervisor forwards a hangup as `SIGTERM` to take this same path. It
retains the display name and lock until cleanup. If teardown itself fails,
Linux reports `POLLHUP` on the supervisor's descriptor, so it avoids
restarting on an unusable socket. A client can still report a connection
error at logout.

The headless tests in `functional-session` check refusal before clients
disconnect, failure during cleanup and an actual Wayland request on a
connection queued across a crash. `functional-apps` checks that Settings
and Files exit without a signal with reconnection enabled.

## Qt Quick windows across a restart

In 0.3 Files and Settings select Vulkan for every session. With Qt 6.12.1,
resetting the Wayland connection could leave the render thread presenting to
a swapchain for the old display. This also reproduced on the preceding
Files and Settings builds when explicitly selecting Vulkan. A new surface
may even have the same handle. Keeping a Qt window object alive is useful
for its state, but it does not make the old swapchain reusable.

[Application](../common/src/windowrecovery.cpp) observes screen removal and
retirement of the compositor global on Qt's registry queue. The latter
covers Qt's placeholder screen when all monitors have gone. Only a
connection error starts recovery. On that signal the application drops
borrowed Wayland objects and calls `QWindow::destroy()` on its Qt Quick
windows while the old display still exists. This lets Qt Quick retire its
swapchain through the normal platform surface event. After Qt reconnects
and the display is healthy, Vela rebinds its effects and restores the
surviving visible roots with the active one last. An ordinary monitor
removal keeps the platform windows. A hidden window can remain a live
document, so discard the document only on an accepted close.

QtWayland 6.7 and 6.8 can release the surface during hide before
Qt Quick has retired its swapchain. On Mesa this could abort even a
normal close. On those versions [the rendering policy](../common/src/renderingpolicy.cpp)
sends the platform surface retirement event at the start of the hide.
It covers secondary Qt Quick windows as well as application roots.
A refused close keeps the surface. Qt 6.9 and newer use their normal
event order. The [window test](../common/tests/windows_test.cpp) checks
a fresh frame after hide and show, a refused close and reopening after
an accepted close. Run it under Vela through `test_apps.WindowEffects`.

A transient in-process Qt file dialog owns a second Vulkan surface.
Cancel it through its normal close path before destroying the parent.
Restoring only its platform window can leave an unresponsive dialog.
The Background page test reopens it after reconnect and dismisses it
with Escape. This check uses Qt's own dialog with portals disabled.

Settings ends shortcut recording and creates a new output management
client. It never replays a pending display preview. Each maximized or
fullscreen app window remembers its last normal size. A client shortcut
can change the Qt window state before the compositor sends the size for
the restored window. Vela 0.3 waits for Qt to deliver the compositor's
reply before applying the saved size once. A platform state event covers
the case where the dimensions stay the same. This keeps the default for
other clients and leaves subsequent manual resizes alone.

Window placement and compositor-only state can change. In particular
xdg-shell sends no minimized state to a client, so a minimized window
can reappear.

[Recovery](../tests/functional/test_apps.py) kills only the disposable
supervised child. It checks post-restart buffer attachments, new
swapchains where Qt logs them, effects, tab state, independent journal
windows and output management. It restores a window from the compositor
and uses F10 and F11 in a resized test client to check both client
requests. Repeat while animating, after unplugging all outputs and with
a second rapid restart. The 0.3 check used a Radeon
RX 9070 XT with RADV, virtual outputs from 60 to 360 Hz at 100%, 125% and
150%, and Qt 6.12.1. It exercised connection loss, without resetting
the GPU or testing physical hotplug.

The authentication prompt uses Vulkan too. Its agent exits with the
compositor. The prompt clears `QT_WAYLAND_RECONNECT` before starting Qt
so a disconnect ends the request. [The prompt and agent tests](../tests/functional/test_polkit.py)
check that a fresh request works after the supervisor restarts the
compositor. See [queue and cancellation](polkit-agent.md#43-queue-and-cancellation).

## Reopening a window on Mesa Venus

Hiding a Qt 6.12.1 window retires its Wayland role and commits a null
buffer. An immediate show can assign another role to the same surface.
On Fedora 45 with Mesa Venus 26.3.2 and wlroots 0.20.2 the Wayland trace
showed a presentation worker attaching the **previous** frame after the
null commit. The compositor then rejected the next role because the
surface still had a buffer. All ten unmodified runs disconnected. Forcing
scene graph release still reproduced the failure. Deferring native window
destruction until the next event loop turn missed immediate reopens.

Since 0.3 [Vela's Qt Quick clients](../common/src/renderingpolicy.cpp)
default to `VN_PERF=no_async_present` before creating the application.
This Mesa Venus option orders the present with the hide. It preserves
the Vulkan render loop, live panels and the normal graphics retention
period. It may make a Venus render thread wait longer in present.
Vela's external launch helpers drop the injected default. An explicit
driver setting, even an empty value, takes precedence and can restore
the original behavior. Other Vulkan drivers do not use this option.

In the same VM, 100 independent runs of
[`WindowTest::discovery`](../common/tests/windows_test.cpp) passed with
five immediate hide, resize and show cycles per run, followed by another
show after restoring the peer's blur. Each cycle requires a new swap.
Repeat on Qt or Mesa updates with the option explicitly cleared and
remove this workaround when both forms of reopening work without it.

## Resource and synchronization ownership

The renderer checks Vulkan results for queue submission, command buffer
allocation/reset/begin/end, timeline wait/query, semaphore creation/import/
export, DMA-BUF image import and staging allocation/bind/map. A failure while
ending a command buffer frees command-slot reservations and unsubmitted staging
claims, then takes the fatal-restart path: already recorded SHM uploads must
not be silently marked as rendered.

A device loss discovered while lazily creating a drawing or blur pipeline stops
command recording immediately; commands are **not submitted**. Staging uploads
must not record commands into a null command buffer.

For a healthy shutdown, wait for the device and discard pending command
recordings before freeing resources. For device loss, do not wait on the device
or recycle GPU resources using stale timeline values; spec-allowed Vulkan
destroy/free calls are used. For other terminal errors GPU completion may be
unknown while work is still in flight: skip manual Vulkan cleanup and let the
exiting process release resources instead.
Capture never copies unready pixels; asynchronous readbacks fail.

A failed kernel sync-file import may fall back to a CPU GPU-timeline wait.
When that wait fails, do not claim that the buffer has been released. Trigger
the terminal-error restart path instead. When a synchronization point can be
safely completed by waiting, signal it only **after** successful completion.
If a debug-sync CPU wait fails after exporting a sync-file descriptor, close
that descriptor and clear the caller's output (a failed submission transfers
no FD ownership). Failed semaphore imports after device loss destroy rather
than recycle the partially used semaphore.

## Testing and merge gates

- CPU-only device-loss policy: first failing operation is sticky; ordinary
  allocation errors are not classified as device loss.
- Production-entry-point fault injection: staging bind/map, semaphore
  creation, queue submission, timeline wait, non-device-loss wait error and
  failed command-buffer end. Assert no GPU work after a terminal state.
- Production-entry-point tests additionally cover Vulkan semaphore FD
  import/export, lazy pipeline creation and closure of an exported sync-file
  descriptor when a CPU wait fails in debug-sync mode.
- Hosted Build, Ubuntu 26.10, Fedora, sanitizer, coverage and static-analysis
  checks must pass on the candidate head; investigate SonarQube reliability
  findings rather than treating the aggregate rating as sufficient.
- Run AMD and NVIDIA full GPU-labeled suites at the **exact merge-candidate
  SHA**. Test a supervised locked-session compositor restart in a disposable
  environment; verify the secure lock marker and session environment survive
  until the supervisor decides to end the session.
- Never trigger a real GPU reset on the daily-use workstation. Real driver
  reset tests require disposable hardware and an explicit controlled plan.

## Scope

Beta 0.1 does **not** reconstruct the Vulkan logical device in-place. A future
design may consider it independently; session-level supervised restart is the
intended recovery boundary.
