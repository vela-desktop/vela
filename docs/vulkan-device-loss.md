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

On the 0.3 branch Files and Settings render with Vulkan. With Qt 6.12.1, a Vulkan
window left alone while Qt replaces a broken Wayland connection keeps its
swapchain for the old display. After a compositor restart both apps then
crashed or never came back, while their OpenGL builds recovered.

[`recoverAfterReconnect()`](../common/src/windowrecovery.cpp) watches for
screen removal and for the compositor global going away on Qt's registry
queue. The latter covers Qt's placeholder screen when all monitors have gone.
Only a connection error starts recovery, so unplugging a monitor keeps the
window. It releases the background effects and calls `QWindow::destroy()` while
the old display still exists, which retires the swapchain through the normal
platform surface event. Once Qt has a working connection it binds the effects
again and shows the window. The process, its QML state and models survive.

The authentication prompt draws with Vulkan too and crashed the same way, but
it has nothing to recover: the agent it answers to ends with the compositor.
It removes `QT_WAYLAND_RECONNECT` from its own environment, so Qt exits as soon
as the connection breaks ([polkit agent](polkit-agent.md#43-queue-and-cancellation)).

A Qt file dialog drawn in process owns a second Vulkan surface. It is closed
through its normal path first, since restoring only its platform window leaves
a dialog that cannot be dismissed. Reopen it after the restart.

Some state is lost, as it was with OpenGL. A maximized window comes back
maximized but forgets its previous size. The Display page keeps its own
connection and needs Settings to be reopened. xdg-shell tells a client nothing
about being minimized, so a minimized window can reappear.

`Recovery` in [test_apps.py](../tests/functional/test_apps.py) kills only the
disposable supervised child, with and without outputs, maximized and under a
file dialog. It requires the same process, new buffers on the new connection
and a new frame after input. It does not reset the GPU. `PromptAcrossARestart`
and `AgentTests` in [test_polkit.py](../tests/functional/test_polkit.py) do the
same under an open prompt.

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
