# Running Vela in a virtual machine

For an end-to-end walkthrough starting with host packages and continuing
through virt-manager, Fedora 44 KDE and a full Vela login, see the
[setup guide](vm-fedora44-venus.md).

For hardware acceleration use **QEMU/KVM + virtio-gpu + Venus** with a
Vulkan 1.4 host driver. The host desktop can keep using the GPU. On `main`
(0.3) a guest [without 3D acceleration](#without-3d-acceleration) can also
run Vela with Mesa Lavapipe. This supersedes the earlier requirement for
accelerated graphics in every VM. Beta 0.2 still requires a GPU.

Nested and full DRM/KMS startup, shell, Files, Vulkan/X11 clients and output
capture have been verified on one Fedora 44 KDE guest (see
[validation](#verified-guest)). Other host/driver combinations and the full
GPU suites still need verification. CPU tests and compilation alone do not
demonstrate VM support.

## Without 3D acceleration

Use a virtio video device with 3D disabled and install a Vulkan 1.4 Mesa
Lavapipe driver **inside the guest**. The package is `vulkan-swrast` on
Arch and `mesa-vulkan-drivers` on Fedora and Ubuntu. Vela's usual CPU
instruction set requirement still applies. These are QEMU device and
resource options for an existing x86-64 KVM guest.

```text
-cpu host -smp 2 -m 6144 -vga none
-device virtio-gpu-pci,edid=on,xres=1920,yres=1080,blob=off
```

Check `vulkaninfo --summary` in the guest. The CPU device often appears as
`llvmpipe` and must report device API version 1.4 or newer. Leave
`VELA_ALLOCATOR` unset or set it to `auto`. Start Vela normally and look
for `Mesa Lavapipe, CPU, shared-memory clients` in the compositor log.
A compatible GPU takes priority when available. `VELA_REQUIRE_GPU=1` is
useful to check that acceleration works.

Vela still uses its Vulkan renderer and live blur. The desktop and apps
now share the virtual CPUs. Large animated areas cost more time and every
swapchain buffer needs an additional image. The backend must supply
writable XRGB8888 or ARGB8888 buffers. Clients need a shared-memory path.
DMA-BUF import, direct client scanout and the explicit sync protocol are
unavailable. See [renderer requirements](renderer.md#71-minimum-requirement).

The compatibility test used QEMU 11.2.0 on a Ryzen 9 9950X, two or four vCPUs,
6 GiB of RAM, Linux 7.4.0, virtio-gpu without VirGL or Venus and Mesa
26.3.3 Lavapipe (LLVM 23.1.7). It ran the release build on DRM/KMS at
1920×1080 at 60 Hz with a private session bus, Vela's shell, Files with
300 entries and Settings. Three cold starts on two vCPUs at 100%, 125%
and 150% scale passed Vulkan synchronization validation. All 15 guest
captures matched a screen dump from QEMU pixel for pixel. A separate
boot exercised an XWayland window, including maximize and restore.
With a virtio keyboard and tablet, Firefox on Wayland received input and
scrolled a local page at all three scales.

In a two-vCPU guest with 4 GiB of RAM, Files stayed open across changes
of orientation, scale and resolution. A switch to 3840×2160 at 200%
and back to 1920×1080 at 100% was part of this check. All 15 captures
matched the QEMU display after accounting for rotation and reflection.
The performance measurements below use the 6 GiB guest at 1920×1080.

With the same kernel and two vCPUs, the shell, Files, Settings, scrolling
and Start also worked with QEMU standard VGA and `bochs-display` at
1920×1080 and `qxl-vga` at 1024×768. All three sets of five captures
matched the QEMU display. The guest's `vmwgfx` driver rejected QEMU's
`vmware-svga` device at probe time (`Hardware has no pitchlock`). There
was no DRM display to use. This result is specific to the emulated device.

In a presentation timing test a shared-memory client animated its entire
1920×1080 XRGB buffer under a 1440×810 translucent panel. The client
requested live blur through the background effect protocol. At 60 Hz
the same workload without that blur gives a reference for the effect's cost.

| vCPUs | Panel | Presentation intervals | Frames/s | p95 | p99 |
|---:|---|---:|---:|---:|---:|
| 2 | Translucent | 2 × 180 | 60.00 | 16.67 ms | 16.67 ms |
| 2 | Translucent with live blur | 1,200 | 30.00 | 33.33 ms | 33.33 ms |
| 4 | Translucent | 2 × 180 | 60.00 | 16.67 ms | 16.67 ms |
| 4 | Translucent with live blur | 1,200 | 59.85 | 16.67 ms | 16.67 ms |

There were no discarded presentations. Over the longer runs, including
45 warm-up frames, the compositor averaged 1.00 of two vCPUs and 2.08 of
four. A smaller area changes the cost. With the same animation in a
1600×900 window and the same panel proportions, two vCPUs delivered
59.02 frames/s over 1,200 intervals with live blur.

In an instrumented build on two vCPUs, a probe sampled rendered pixels
and matched the changed buffer to its KMS presentation event. The clock
started at virtual input. The host viewer and physical display are excluded.
Dragging and scrolling in Files each used 72 actions per scale. Opening
Start can first change the focus of another window. For Start, the probe
also required the drawn menu to contain visible pixels.

| Scale | Drag p95 | Scroll p95 | First Start in a session | Reopen Start p95 |
|---|---:|---:|---:|---:|
| 100% | 21 ms | 41 ms | 172–193 ms | 92 ms |
| 125% | 28 ms | 51 ms | 157–201 ms | 105 ms |
| 150% | 28 ms | 51 ms | 166–184 ms | 114 ms |

Each scale had three fresh boots with an empty Mesa shader cache. In
each session, Super opened Start once and reopened it 39 times with
short pauses. The 100 ms target for the first visible menu frame was
exceeded on 2, 9 and 16 of 117 reopens respectively.

In a separate Arch guest with AVX2 and no AVX-512, two vCPUs and
Linux 7.3.11, the ScreenCast portal handled cancellation and streamed
both the 1920×1080 display and a 960×544 window over PipeWire. At all
three scales a test client verified 32 frames of a moving pattern
from each source. Full login and audio still need separate testing.

## Configure the virtual GPU

Use the [Mesa Venus setup guide](https://docs.mesa3d.org/drivers/venus.html#qemu)
for the host-driver, kernel and QEMU requirements. The important QEMU device
options are:

```text
-device virtio-gpu-gl,hostmem=4G,blob=true,venus=true
-vga none
-display sdl,gl=on
```

These are options to incorporate into the VM's configuration, not a complete
VM launch command. Mesa's example also uses a memfd memory backend. With
libvirt/virt-manager, check the resulting QEMU configuration: selecting Virtio
video and enabling 3D acceleration alone does not establish Venus support.
On libvirt 12.9 / QEMU 11.1, the tested setup uses shared memfd RAM, Virtio
video with `accel3d='yes'` and `blob='on'`, and an `egl-headless` display
paired with SPICE. Add Venus and host memory to the **existing** video device
using a stable user alias and
[QEMU property overrides](https://libvirt.org/drvqemu.html#overriding-properties-of-qemu-devices):

```xml
<!-- Add xmlns:qemu='http://libvirt.org/schemas/domain/qemu/1.0' to <domain>. -->
<memoryBacking>
  <source type='memfd'/>
  <access mode='shared'/>
</memoryBacking>
<!-- In <devices>, alongside the existing SPICE display: -->
<graphics type='egl-headless'>
  <gl rendernode='/dev/dri/renderD128'/>
</graphics>
<video>
  <model type='virtio' device='virtio-vga-gl' heads='1' primary='yes' blob='on'>
    <acceleration accel3d='yes'/>
  </model>
  <alias name='ua-venus-video'/>
</video>
<!-- Under <domain>, outside <devices>: -->
<qemu:override>
  <qemu:device alias='ua-venus-video'>
    <qemu:frontend>
      <qemu:property name='venus' type='bool' value='true'/>
      <qemu:property name='hostmem' type='unsigned' value='4294967296'/>
    </qemu:frontend>
  </qemu:device>
</qemu:override>
```

These are XML fragments to merge into the existing definition, preserving its
disk, network and PCI addresses. Choose the host's actual render node. Save a
copy of the original XML, validate the result with `virt-xml-validate`, and
fully shut down/start the guest to apply the video-device changes.
Expose the host CPU (`-cpu host` / libvirt `host-passthrough`); Vela's normal
packages require x86-64-v3. CPU host-passthrough does not pass through the GPU.

For a Fedora 44 KDE guest, install `mesa-vulkan-drivers` and `vulkan-tools`,
then run:

```sh
vulkaninfo --summary
```

For acceleration confirm a **Venus** device with **device API Vulkan 1.4**,
a render node and the [required DMA-BUF/DRM extensions](renderer.md#71-minimum-requirement).
The loader's instance version or a CPU device alone cannot confirm
acceleration. If Venus is absent, check the host and guest configuration.

## Build and first launch

Use the [Fedora build dependencies](development.md#distribution-dependencies)
and [source build instructions](development.md#build). For a local nested
test from the checkout:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build --parallel 4
VELA_REQUIRE_GPU=1 VELA_DEBUG_DMABUF=1 sh scripts/run-nested.sh
```

Vela detects `VK_DRIVER_ID_MESA_VENUS`, as well as `VK_DRIVER_ID_MESA_RADV` on
a `virtio_gpu` render node (AMD DRM native context), and selects the Vulkan
DMA-BUF export allocator automatically. The startup log should say:

```text
Output buffer allocator: Vulkan DMA-BUF export
```

Then test a full Vela session from the guest login manager after
[installing this source build](installation.md#other-distributions). A nested
window passing does not prove virtio KMS scanout works. Keep the full session
log (`~/.local/state/vela/vela.log`), the exact Vela commit, `vulkaninfo`, guest
kernel/Mesa versions, and host QEMU/virglrenderer/driver versions with results.

## Buffer allocation and the work recovered from PR 19

[PR 19](https://github.com/vela-desktop/vela/pull/19) diagnosed a Venus abort
while importing GBM DMA-BUFs (`invalid res_id` /
`vkGetMemoryResourcePropertiesMESA resulted in CS error`). It did not contain
a demonstrated fix. Its import validation, memory-type checks and error
cleanup were already present in current main. Its opt-in trace has been
adapted here: initial/frame/scanout output commits, GBM exports, Vulkan format
queries, imports and render-target views, with FD identity to correlate buffers.

The new allocator creates an image and dedicated exportable memory on Vela's
Vulkan device, exports its DMA-BUF, and reports the actual modifier, memory
plane offsets and strides to wlroots. The renderer imports the exported
resource through its existing target cache and uses its existing fences and
queue ownership transfers. This avoids relying on GBM's choice of backend for
compositor-owned buffers; it is a candidate workaround for the reported
resource mismatch, not proof of the original driver failure's root cause.

GBM remains the default on physical GPUs. `VELA_ALLOCATOR=gbm` selects the old
path for a controlled comparison; `VELA_ALLOCATOR=vulkan` exercises the new
path on a physical GPU; `VELA_ALLOCATOR=auto` restores detection. Invalid
values stop startup with a diagnostic. Vulkan allocation requires modifiers
that support **both export and import**. The dedicated GBM cursor optimization
is not installed with the Vulkan allocator, to avoid a separate GBM import.
Client DMA-BUF imports still use the normal renderer and need guest testing.

On the tested guest, compositor-owned Vulkan buffers import successfully,
but a VirGL/EGL shell buffer aborts in Venus's `vn_GetMemoryFdPropertiesKHR`
(`vn_call_vkGetMemoryResourcePropertiesMESA`). The shell's Qt Vulkan backend
avoided that abort. The guest test used OpenGL through **Zink on Venus**
for Files. Since 0.3 Files, Settings and the authentication dialog also require
Vulkan, so repeat the guest test with their new renderer. Other OpenGL clients still need Zink.
On AMD DRM native context (`virtio-gpu-gl` with `drm_native_context=on` and
Mesa `amdgpu-virtio`), Mesa 26.3.x `radeonsi` disables modifiers on
`virtio_gpu` (Mesa issue 16922, fixed on Mesa `main` by MR !46503), so GBM
modifier allocation and explicit-modifier EGL fail while RADV still advertises
modifiers.
Vela therefore defaults `MESA_LOADER_DRIVER_OVERRIDE=zink` for processes it
launches on Venus and on AMD DRM native context, preserving explicit overrides,
including empty values (for example `MESA_LOADER_DRIVER_OVERRIDE=radeonsi` or
an empty value once running a fixed Mesa). When `virtio_gpu` drives the
compositor while a separate GPU is used for offload, the session-wide Zink
default still applies to Mesa OpenGL clients unless overridden.
The full-session environment hook passes this selection to systemd --user,
including systemd-activated D-Bus services, and unsets it on exit. Direct
dbus-daemon activation does not receive the override: D-Bus cannot unset
variables, and leaving Zink there could break subsequent sessions on older
Mesa. The existing guard leaves another running graphical session alone.
Physical GPU driver selection is unchanged.
AMD DRM native context selection is based on reporter evidence (#481) and CPU
unit tests; it has not been verified locally on a native-context VM.

`VELA_DEBUG_DMABUF=1` enables the trace, and `VELA_VULKAN_VALIDATION=1` enables
validation layers when installed. An unmatched `before` without `after`
locates an aborting call; it does not establish its cause. Compare one change
at a time. `VELA_DEBUG_LINEAR=1` and `WLR_DRM_NO_MODIFIERS=1` are diagnostic
comparisons, not substitutes for Venus support.

## Verification

The GPU-free `compositor.vulkan-allocator` test injects errors at image
creation, memory allocation/binding, modifier query and FD export, including
device loss. It checks multi-plane layouts, FD duplication and closure,
buffer locks, unsupported export formats and invalid metadata. The
`compositor.vulkan-device-init` test covers device initialization failures,
allocator selection for Venus and physical drivers, and import/export feature
requirements, plus the Venus client-driver default and explicit overrides.
The CPU `scripts/tests/test_session_environment.py` tests activation propagation,
cleanup and the other-desktop guard.

The functional suite's `DmabufDiagnostics` tests render and capture an output
using the forced Vulkan allocator, and check that tracing stays opt-in:

```sh
ctest --test-dir build -R 'compositor.vulkan-(allocator|device-init)' --output-on-failure
VELA_BUILD="$PWD/build" python3 tests/functional/run.py test_session.DmabufDiagnostics
```

The GPU functional tests require hardware rendering. They skip if there is
no render node and must pass on GPU runners and in the accelerated guest.
The [Lavapipe integration test](testing.md) runs separately.
In the VM, also verify nested and full-session startup, shell and client
windows (including EGL and Vulkan clients), resizing, cursor movement,
screenshots, lock/unlock and logout. Record failures and untested cases.

## Verified guest

On 2026-11-14, the Fedora 44 KDE guest ran kernel `7.3.3-200.fc44.x86_64`,
Mesa/Venus `26.2.6`, Vulkan device API `1.4.334`, Qt `6.11.2`, and wlroots
`0.20.2`. The host used QEMU `11.1.3`, libvirt `12.9.0`, virglrenderer
`1.3.0`, kernel `7.3.3-1-cachyos`, and a Radeon RX 9070 XT / RADV `26.2.6`.
The VM used the shared GPU, without PCI GPU passthrough.

- Passed on `416bd23` (Fedora CI merge `d5b0ac1`, RPM
  `0.2.0-1.314.gd5b0ac1.fc44`): Venus discovery, nested startup with automatic
  Zink selection, Files, native Wayland `vkcube`, window activation,
  maximize/restore, 125% scale and Vela's output capture; clean nested shutdown.
- Passed: full login-manager session on `/dev/dri/card1` (`virtio_gpu`), with
  `Virtual-1` at 1280x800 / 74.994 Hz, Venus on `/dev/dri/renderD128`, and Zink
  inherited by the shell and imported into the systemd user environment.
  Files, X11 and native Vulkan windows render; a visible `vkcube` completed
  60 frames. Maximize/restore, 125% scale and native capture also passed in
  the DRM session, with scale restored afterwards.
- Reproduced: the default VirGL/EGL shell buffer crashes the compositor inside
  Venus; the Vulkan output allocator alone does not resolve client imports.
- Also passed: both `DmabufDiagnostics` GPU tests inside the Venus guest and
  on the physical host (the latter with Vulkan validation), plus the guest's
  `test_x11.X11.test_window_is_managed` smoke test (pixels, focus,
  maximize/restore and close).
- Pending: physical mode changes, lock/unlock, logout, other virtual/physical
  display configurations, and full GPU functional/sharpness coverage.

Observations remain outside the passing smoke cases. KDE's autostarted
`xwaylandvideobridge` displayed a black below-normal window; stopping
`app-org.kde.xwaylandvideobridge@autostart.service` removed it for this session.
Its autostart policy has not been changed by the Venus renderer work. One
Vulkan client opened concurrently with Files stopped advancing after being
covered and revealed. A fresh visible 60-frame run and a later controlled
cover/reveal 120-frame run completed; reproduction and attribution of the
first stall remain pending. Xwayland also reported window-property errors
during test-window closure; the compositor remained running. No Vulkan
device-loss event was observed.

This is a recorded configuration and smoke-test result, not a compatibility
guarantee for every virtio/Venus stack.
