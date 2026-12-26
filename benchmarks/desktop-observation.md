# Reading the P3 desktop observations

The desktop track of the [benchmark suite](README.md#p3-native-desktop-observation)
uses `p3-desktop-observation-v8`. Its evidence describes visible changes on
the captured output. Keep these results separate from the neutral client's
presentation feedback. Neither method measures optical input latency.

## Capture and storage in v8

V8 moves PNG compression and file synchronization for desktop actions out
of the measured session. Calibration retains its own capture path. The
desktop actions keep the v7 scene, input sequence, detector and nominal
100 ms sleep. Deferring compression can change the actual sample spacing,
so compare blocks only within the same method. The `capture_staging` field
in the plan identifies the new sequence.

1. During each action, the unprivileged adapter sends a JSON record for
   each sample. It includes the capture interval, geometry, marker positions
   and tile values. The controller can act on the two baseline records
   immediately. The adapter holds up to twelve images in memory.
2. After the last sample, the adapter sends all twelve RGB888 frames in
   order through the same pipe, without row padding. The controller writes
   one preallocated, anonymous file per action on the pilot's filesystem.
   The desktop receives no file handle or path. Only one action needs an
   image buffer in the adapter. The kernel can still cache file pages or
   write them back while later actions run.
3. After the benchmark account's processes stop, the supervised worker
   calls `fdatasync` once per file. All files must synchronize before PNG
   encoding begins. The worker encodes one frame at a time, records its
   filename and SHA-256 digest, and closes each temporary file after its
   twelve PNGs are written. The archive retains one lossless PNG per sample,
   including repeated images. It contains no temporary RGB files.

For an output of width *W* and height *H* in physical pixels, allow
`12 × W × H × 3` bytes of raw storage per action. All actions in a session
coexist on disk. A 1920 × 1080 action uses about 71.2 MiB and a 3840 × 2160
action about 284.8 MiB. The limit of 8192 pixels per side and 16,777,216
pixels per frame bounds each batch at 576 MiB.

| Phase | Actions | Maximum temporary RGB storage |
| --- | ---: | ---: |
| Motion | 10 | 5.625 GiB |
| Responsiveness | 18 | 10.125 GiB |
| Slow applications | 24 | 13.5 GiB |

Before desktop launch, the worker checks free space for the session's raw
frames at the selected resolution plus 144 MiB for one batch of PNGs and
12 MiB for recovery. It rechecks space during staging and encoding. Allow
additional space for calibration, logs, earlier blocks and exported results.
The filesystem must support preallocation and the pipe-to-file transfer.

A changed geometry, a short or oversized stream, a missing or reordered
batch, a failed write or sync, or a PNG above 12 MiB invalidates the block.
When an action fails, the worker can still convert complete batches for
diagnosis after teardown. Interrupted teardown invalidates the observation
and releases the files. A crash can lose the temporary images. Resume
requires a fresh attempt at an incomplete block. The offline audit checks
the saved PNGs against the observations before accepting the metrics.

## Native scene readiness

Since P3 v7 the Qt client reports readiness after its first backing-store
flush. The flush does not prove that the window is visible. The Vela and
Plasma integration tests wait for the same marker in two consecutive
captures. The controller checks the captured pixels independently of the
client's event stream.

The client emits `native-desktop-scene-v3` on changes in focus, size, window
state or device pixel ratio. It combines changes in the same event-loop
turn into one snapshot. Earlier clients sampled every 50 ms. Replay uses
the method recorded in the plan and rejects mixed methods, even in a
partially completed campaign.

## What an action verifies

Each action retains 12 original PNGs, a monotonic interval for every capture
and a receipt for each input command. Vela uses ext-image-copy-capture and
Plasma uses KWin ScreenShot2. A missing capture, reversed clock, unverified
input, failed cleanup or changed backend fails the observation. The private
tests use fixture input and virtual outputs. They exercise the controller
and its evidence checks without qualifying physical input or a real monitor.
The private runner checks its compositor socket and records the active
resolution, scale and refresh from the adapter. Vela uses a virtual keyboard
and Plasma uses KWin fake input. The private CPU workload is limited to two
available cores. These differences preclude physical performance rankings.

| Phase | Checks |
| --- | --- |
| Responsiveness | One launcher open/close warm-up and five measured pairs. The controller searches for the installed scene and verifies its receipt, account and distinct visible marker. Show-desktop must hide and restore the original scene. Alt+Tab must show a change while Alt is held and transfer focus between two identified processes. Escape must close the window menu and restore focus. |
| Motion | An accepted system move and resize follow fixed pointer paths. At least three distinct geometries and at least 80 pixels of displacement are required. Meta and Escape must open and close the shell's launcher panel. Snap left/right and maximize must change the window. Restore starts from a captured maximized window. The workspace round trip must return to the original topology. |
| Slow applications | Each of four loads gets a fresh unloaded control and a loaded run of launcher open, launcher close and drag. All 24 sequences must be present in their fixed order. |

The first two images establish a pre-action baseline. The controller requests
a nominal 100 ms delay between captures. Capture work, scheduling and input
handling add time. Use the actual timestamps and `maximum_capture_gap_ms` to
judge resolution. The latter is the largest span from the beginning of a
capture to the end of its successor.

Launcher and switcher detection requires at least 12 changed samples on the
32 × 18 RGB grid. The smaller window menu requires four samples on both
opening and closing. A sample changes when the sum of absolute RGB differences
exceeds 30. A panel must stay open until Escape and return to the closed
baseline. Movement timing uses the identified window's position or size from
the button press. Background changes and pointer placement cannot establish
a window response. The restoration interval starts with the second command,
after the controller has observed the maximized window.

## Shell panel motion

The motion phase includes two standalone actions between the drag and
resize. `panel-open` presses Meta to open the default application launcher.
`panel-close` presses Escape. These actions have 12 captures each and use
the normal shell, shortcuts and effects. The scene must lose focus on open
and regain it on close. Its native source history must be continuous and
its visible identity marker must return to the same position. This exercise
does not enable taskbar auto-hide.

For each direction, `panel_transition.endpoint_tile_count` counts the grid
points that differ between the pre-input baseline and the final image.
Only those points contribute to the panel response and stability intervals.
This excludes background changes that leave no difference at the endpoints.
It cannot separate unrelated changes that persist at those same points.
`panel_transition.observations` records each complete post-input sample's
distance from both endpoints. `changed_tiles` retains whole-output counts.

`panel_transition.transient_indices` includes the first observed response
and stops immediately before the stable suffix. With fewer than two
intermediate samples, the status is `insufficient-temporal-resolution`.
The observed pause bound and repeat count are then null, even when opening
or closing is verified. For status `sampled`, two neighbouring intermediate
samples count as a repeat when at most eight endpoint grid points differ.
Every pair in a longer repeated sequence must meet that same tolerance.
The stable tail and the time before the initial response are excluded.

## Verifying the scene and workspaces

Since P3 v5, both the native detector and the offline reader use the same
geometry rules. A frame header identifies the window. A 16 × 16 corner
marker below and to the right of that header identifies its extent. The
five corner samples permit a deviation of 20 levels per RGB channel.
Another eligible corner makes the observation ambiguous. A square above
or left of the header cannot define the opposite corner of that window.
For narrow windows the reader also checks an 8-pixel bit stride if the
17-pixel candidate has an invalid footer or bit sequence. Run
`benchmark-desktop-analyze` with CTest to compare both implementations.

The native Vela motion block writes two entries to `.config/vela/desktop.conf`
before starting the disposable profile. The second is named
`Vela benchmark fixture`. The adapter only queries the workspace list,
including on older versions of Vela that expose positions instead of stable
IDs. In Vela 0.3 the `workspaces` reply includes positive, session-local
`ids` in the same order as `names`. They follow a workspace through renames
and moves. A new workspace gets a fresh ID even at a reused index. The
adapter records the distinction in `stable_ids`. The switch uses the
normal keyboard shortcuts. The profile, including this pair, disappears
with the block. The test never issues a workspace creation, rename or
deletion command to Vela.

When a private or disposable Plasma session has only one workspace,
the adapter creates a second one and verifies its ID twice. A failed
preparation tries to roll back the acknowledged addition by ID. The
controller may remove only the ID in `created_id`, and only after returning
to the original workspace and verifying the expected topology. Existing
pairs remain in place. If the second workspace was replaced, its name and
position alone cannot authorize removal. A cleanup error invalidates the
observation even if all captures succeeded. CTest's
`benchmark-desktop-workspace` covers both adapters on private test services.

For each shortcut, v5 through v8 check the first two captures before input and the
last two after it. The scene marker must be present on workspace one and
absent on workspace two. The native scene history must begin by the first
capture and continue across both actions. The marker must return to its
original position. A successful round trip can still have null timing
bounds if the coarse grid misses the change. Earlier methods keep their
original replay rules.

## Interpreting intervals

Suppose the input occurred in [110, 111] ms on the monotonic clock. The
last capture without a visible response began at 400 ms and the first one
showing a response ended at 510 ms. The response is bounded by
**[400 − 111, 510 − 110] = [289, 400] ms** at this sampling resolution. The
lower bound is zero if the first complete post-input capture already shows
the response. Captures spanning the input are excluded.

The `first_observed_response_lower_ms` and `first_observed_response_upper_ms`
fields carry those endpoints. The corresponding `first_observed_stable_state`
fields describe the earliest suffix of at least two observations after a
response that agrees with the final sample. The grid tolerance is eight
changed samples, capped below the response threshold. Window geometry must
match exactly. A missing stable suffix yields null bounds. These observations
cannot establish when an animation finished, when the UI became usable, or
what happened between samples.

`longest_observed_unchanged_interval_upper_ms` bounds elapsed time across
consecutive samples showing identical window geometry or a repeated panel
state under the tolerance above. A zero means there were no such adjacent
samples. It cannot prove uninterrupted motion. Neither this field nor the
capture gap counts missed refreshes. When panel sampling is insufficient,
v6 through v8 record separate `metric_gaps` entries for the pause and the repeat count.
Reports and comparisons expand the shared entry in older v4 and v5 archives.

## Reading the load pairs

The explicit and implicit producers request 150 ms of work, keep their
exposed color static and must show pending acquire synchronization at the
client flush. Read `gpu_duration_ms.p50` for achieved job time. The admission
range is 75–225 ms. The separate CPU and GPU contention cases must show
continued progress across the observation window. The GPU case requires
timestamp-based calibration. Device and account identities are checked
across the load records. Contention does not establish global saturation.

For each B3 control and load, v6 through v8 check the visual change on opening
and the return to baseline on closing. The scene must lose native
focus after the launcher shortcut and regain it after Escape. The same
scene stream must continue into the drag with the same window marker at
the start of the drag. These checks complement the sampled grid. Other
visible changes can still affect the timing bounds. Only the B2 panel
workload reports transient pause and repeat estimates.

For each load and action, `paired_effects` stores the control and loaded
response and stable-state intervals. For control [10, 130] ms and loaded
[70, 210] ms the loaded-minus-control bounds are **[70 − 130, 210 − 10] =
[−60, 200] ms**. Zero lies inside that interval, so this observation cannot
establish a slowdown. If either measurement is unavailable, the difference
is null. Compare independent blocks. The five launcher interactions in one
session share that session and do not provide five independent repetitions.

Historical v1–v7 archives retain their original timing, load calculations
and pixel detectors. V4 introduced the interval differences still used in v8.
Older v3 differences of upper bounds carry less information. The suite reader
can reopen complete P3 matrices from v4 through v7 with their original methods.
New runs and resume require the current method. Release comparisons require
matching methods on both sides.

## Reopening a private observation

The private integration runner saves the raw captures, JSON records,
producer streams, logs and fixture scope when `VELA_P3_EVIDENCE` names a
fresh destination. Its export excludes the temporary profile and installed
tool links. Recheck a saved case from the repository root with, for example,

```sh
python3 benchmarks/tests/desktop_integration.py --audit plasma responsiveness \
    benchmark-results/p3-responsiveness-plasma/evidence
```

Use the matching target (`vela` or `plasma`) and phase (`responsiveness`,
`motion` or `slow-apps`). This command runs offline. It verifies the recorded
method, inputs, source events, load evidence, image hashes and derived metrics.
Every PNG is hashed, even when another capture contains identical bytes.
The reader can reuse pixel evidence for matching hashes within one audit
with a fixed detector.

A successful `P3_AUDITED` record still has `physical_acceptance: false`.
Virtual display feedback, the guest GPU driver and host scheduling can affect
the timing. Compare runs with the same virtual hardware and method, and
report a failed or unsupported synchronization path as a coverage gap.
