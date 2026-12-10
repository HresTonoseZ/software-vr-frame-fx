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
- JSON API for other programs (`framefx ...`), update from GitHub and uninstall on the **About** page
- Drag to scroll, like Steam; the same look as FrameAwake
- No root; uninstall leaves nothing behind

## Install

**Simplest:** on the headset, in Desktop Mode, open **Konsole** and run

```bash
curl -fsSL https://raw.githubusercontent.com/HresTonoseZ/software-vr-post-processing/main/packaging/get.sh | bash
```

then restart SteamVR and open **FrameFX** from the **+** menu.

**From a PC:**

1. Headset: **Settings → System → Developer Mode**, set a password, enable SSH.
2. PC: double-click **`Install.bat`** and enter the headset address (Enter = `frame.local`).
3. Restart SteamVR and open **FrameFX** from the **+** menu: it opens as a normal window (close and keyboard buttons on its bar).

Processing runs only while FrameFX runs. Closing it (window bar or **Close** on its
dock icon) quits it. When FrameFX is closed or Processing is off, the layer sleeps:
it leaves the compositor's images alone and does no work at all.

To remove it: **About → Uninstall** in the window, or **`Uninstall.bat`** on the PC. Either deletes every file
FrameFX created.

**Update** from the headset: About → Check for updates. It reads the `builds` branch, so the headset needs read
access to this repository (a public repository, or git credentials on the headset).

## API

```bash
framefx status                       # state, layer and current settings
framefx enable | disable | toggle    # Processing on / off
framefx presets                      # built-in and saved presets
framefx preset vivid                 # load one by id or name
framefx get                          # current settings
framefx set sharpen.strength 1.2     # change one (keys as in `framefx get`)
framefx set tone.gain 1,1,1.1        # lift / gamma / gain take one or three values
framefx reset                        # back to Neutral
framefx update [--install]           # check GitHub for a newer build / install it
```

The command is `~/.local/bin/framefx`. Every command prints one JSON object (`--pretty` to indent); errors print
`{"ok":false,"error":"..."}` with exit code 1, bad usage exits 2. Commands change
`~/.local/share/framefx/user/current.json`; an open FrameFX window picks the change up at once. Processing runs
while the window is open.

## How it works

An implicit Vulkan layer in `vrcompositor` appends one in-place pass (copy, then
debanding → CAS → 3D LUT → dithering back into the swapchain image) to the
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
