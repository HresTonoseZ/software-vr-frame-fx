# FrameFX

Post-processing of the **entire final image** on the Steam Frame: sharpening,
levels, colour, LUTs, debanding. Everything you see in the headset is processed:
games, the Steam UI, panels, passthrough. Settings live in a panel in the
SteamVR dashboard.

> Status: working on the Steam Frame (SteamOS 0.5.9). Keep the kill switch handy.

## How it works

```
game / Steam UI ─► vrcompositor ── renders into FrameFX "shadow" images
                                    │ vkQueueSubmit (intercepted): our pass is appended
                                    ▼ to the same submit as the compositor's frame
              VkLayer_framefx: one full-screen pass ─► headset display
                                    ▲
         $XDG_RUNTIME_DIR/framefx/state (shared memory) ◄── framefx-overlay
```

| Part | What it does |
|---|---|
| `layer/` — **VkLayer_framefx** | Implicit Vulkan layer. Active only inside `vrcompositor`; in every other process it does nothing. Hands the compositor shadow images instead of the swapchain images and appends its pass to the same GPU submit as the compositor's frame, so frame timing is not disturbed. If a frame cannot be matched, the pass runs as a separate submit before present (fallback mode, shown in the panel and in `logs/layer.log`). |
| `shaders/framefx.frag` | Debanding → CAS sharpening (luma only, with a lens-centre mask) → 3D LUT → dithering. |
| `common/` | Shared-memory protocol, presets, colour pipeline. **All colour controls are baked on the CPU into a 33³ 3D LUT**, so on the GPU colour is one lookup per pixel no matter how many sliders you use. |
| `overlay/` — **framefx-overlay** | SteamVR dashboard panel (ImGui + EGL/GLES, styled after SteamOS). `libopenvr_api.so` is loaded from the installed SteamVR; no Valve binaries are bundled. |
| `presets/` | 7 presets and `schema.json`. |

Processing happens after lens distortion. Colour and levels do not care;
sharpening works on luma so the chromatic aberration correction is preserved.

## Building

**GitHub Actions (default).** Every push builds the package: CI cross-compiles
for aarch64 on a standard x86 runner (tests run under QEMU) and publishes it to
the `builds` branch and as the `framefx-aarch64` artifact.

**Docker on a PC** (QEMU emulation, slow): `.\packaging\build.ps1` →
`dist\framefx-aarch64.tar.gz`.

**On an aarch64 machine:** `bash packaging/package.sh`. Needs cmake, ninja,
glslangValidator and the EGL/GLES headers.

## Installing on the headset

1. On the headset: Settings → System → **Developer Mode**. Set a password and enable SSH.
2. On the PC, double-click **`Install.bat`**. It asks for the headset address
   (Enter = `frame.local`), downloads the latest build from the `builds` branch
   and installs it over a single SSH connection (without an SSH key the
   password is asked once). Remove with **`Uninstall.bat`**.
   Without the `.bat`: `.\packaging\deploy.ps1 [-FrameHost address] [-Uninstall] [-Probe]`;
   `-Probe` runs read-only diagnostics.
3. Restart SteamVR. The FrameFX panel is registered with SteamVR but **does not
   start by itself**: launch it from the **+** menu, the desktop shortcut, or
   `~/.local/share/framefx/framefx-overlay`. The layer works without the panel,
   using the last saved settings. Processing is off after a fresh install.

## What FrameFX leaves on the headset

Only this, without root and without touching the system partition:

| What | Where |
|---|---|
| Everything it owns: program, settings (`user/`), logs (`logs/`) | `~/.local/share/framefx/` |
| Layer manifest | `~/.local/share/vulkan/implicit_layer.d/VkLayer_framefx.json` |
| Panel registration | one line in `~/.config/openvr/config/appconfig.json` |
| Launcher (the Steam Frame **+** menu, app menu) | `~/.local/share/applications/framefx.desktop` |
| Desktop shortcut | `~/Desktop/FrameFX.desktop` |
| Shared state in RAM (gone after reboot) | `/run/user/1000/framefx/` |

The package is streamed over SSH straight into `/tmp` (RAM), unpacked there and
deleted right after installation.

**`Uninstall.bat` removes everything above**, including the settings, the
`appconfig.json` entry, the FrameFX key in `steamvr.vrsettings` and the SteamVR
log `vrclient_framefx-overlay.txt`. Checked on the headset: no FrameFX file is
left afterwards.

On the headset itself: `bash ~/.local/share/framefx/install.sh --uninstall`
(add `--keep-settings` to keep the settings).

## Safety

* **Kill switch:** `bash ~/.local/share/framefx/install.sh --disable`
  (creates `~/.local/share/framefx/user/disable`), then restart SteamVR.
  Undo with `--enable`. The environment variable `FRAMEFX_DISABLE=1` works too.
* **Crash guard:** if SteamVR fails to reach about 900 frames with FrameFX three
  starts in a row, the layer stays passive until `--enable`. This matters:
  after a series of SteamVR crashes `steamvr-health-check` may wipe `~/.local/share/Steam`.
* If setting up a swapchain fails for any reason, that swapchain is left untouched.

## Performance

One pass: one read and one write of the frame (about 75 MB per frame at 2×2160²).
Measured on the headset: **about 1.0 ms of GPU time per frame**; the panel shows
the live value. Disabled effects cost nothing. With processing switched off in
the panel the pass still copies the frame; use the kill switch to remove the
cost entirely.

## Debugging

| Variable | Purpose |
|---|---|
| `FRAMEFX_TARGETS=vrcompositor,vkcube` | Processes the layer activates in (e.g. test with `vkcube` on a Linux PC) |
| `FRAMEFX_FORCE=1` | Activate in every process |
| `FRAMEFX_EYES=1\|2` | Force the eye layout (otherwise guessed from the frame's aspect ratio) |
| `FRAMEFX_OPENVR_LIB=/path/libopenvr_api.so` | OpenVR runtime library for the panel |
| `FRAMEFX_OVERLAY_RAW=1` | Upload the panel with `SetOverlayRaw` instead of a GL texture |
| `FRAMEFX_MOUSE_FLIP=0` | If the panel cursor is upside down |

`framefx-overlay --snapshot out.png [page]` renders the panel to a PNG without SteamVR.

## Verified on the hardware

* `vrcompositor` runs on Vulkan (Turnip), outside any container, and loads
  implicit layers from `~/.local/share/vulkan/implicit_layer.d`.
* The final frame is one side-by-side swapchain, 4320×2160 `B8G8R8A8_SRGB`, 2 images.
* The pass runs in "injected" mode: no judder compared with FrameFX disabled.
* SteamVR accepts the panel's GL texture (via zink).
