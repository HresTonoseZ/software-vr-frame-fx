# FrameFX

Post-processing for the **whole Steam Frame image** (sharpening, colour, levels)
and a Steam-style settings window.

![FrameFX panel](docs/screenshot.png)

## Features

- Applies to everything you see: games, the Steam UI, panels, passthrough
- Sharpening up to 3×, debanding, dithering, exposure, contrast, saturation,
  vibrance, white balance, blue light filter, levels, lift/gamma/gain
- 12 built-in presets, plus your own: save, rename, overwrite, delete
- About 1 ms of GPU per frame, inside the compositor's own submit (no judder)
- No root; uninstall leaves nothing behind

## Install

1. Headset: **Settings → System → Developer Mode**, set a password, enable SSH.
2. PC: double-click **`Install.bat`** and enter the headset address (Enter = `frame.local`).
3. Restart SteamVR and open **FrameFX** from the **+** menu: it opens as a normal window (close and keyboard buttons on its bar).

Processing runs only while FrameFX runs. The close button on the window bar only
hides the window; **Close** on its dock icon quits FrameFX. When FrameFX is closed
or Processing is off, the layer sleeps: it leaves the compositor's images alone and
does no work at all.

To remove it, run **`Uninstall.bat`**: it deletes every file FrameFX created.

## How it works

An implicit Vulkan layer in `vrcompositor` hands the compositor shadow images and
appends one full-screen pass (debanding → CAS → 3D LUT → dithering) to the
compositor's own GPU submit. Colour controls are baked into the LUT on the CPU,
so they cost nothing on the GPU. The settings window (`framefx-panel`) talks to the layer
through shared memory.

## Safety

Kill switch: `bash ~/.local/share/framefx/install.sh --disable` (undo with `--enable`).
A crash guard switches the layer off after three failed SteamVR starts.

## Development

CI cross-compiles every push and publishes the package to the `builds` branch.
Local builds: `bash packaging/package.sh` (aarch64) or `packaging\build.ps1` (Docker).
`framefx-panel --snapshot out.png [page]` renders the panel without a headset.
