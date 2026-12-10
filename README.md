# FrameFX

Sharpness, colour and levels for the **whole Steam Frame image**: games, the Steam UI and passthrough.

![FrameFX](docs/screenshot.png)

## Install

**From the headset:** in Desktop Mode open **Konsole** and run

```bash
curl -fsSL https://raw.githubusercontent.com/HresTonoseZ/software-vr-post-processing/main/packaging/get.sh | bash
```

**From a PC:** on the headset enable **Settings → System → Developer Mode** and SSH, then double-click
**`Install.bat`** and enter the headset address (Enter = `frame.local`).

Restart SteamVR and open **FrameFX** from the **+** menu.

## Use

- Pick a preset or move the sliders; save your own presets.
- Processing runs while the FrameFX window is open. Closing it puts the layer to sleep: no work, no GPU load.
- **About** shows the version, checks GitHub for updates and uninstalls (or run **`Uninstall.bat`** on the PC).
  Nothing is left behind.

## API

```bash
framefx status                       # state, layer and current settings
framefx enable | disable | toggle    # Processing on / off
framefx presets                      # list presets
framefx preset vivid                 # load one by id or name
framefx get                          # current settings
framefx set sharpen.strength 1.2     # change one (keys as in `framefx get`)
framefx reset                        # back to Neutral
framefx update [--install]           # check GitHub for a newer build / install it
```

Every command prints one JSON object (`--pretty` to indent). Errors: `{"ok":false,"error":"..."}`, exit code 1;
bad usage: exit code 2. An open window shows API changes at once.

## How it works

An implicit Vulkan layer in `vrcompositor` adds one pass to the compositor's own GPU submit (debanding → CAS
sharpening → 3D LUT → dithering), about 1 ms of GPU per frame. Colour controls are baked into the LUT on the CPU.
The window (`framefx-panel`) talks to the layer through shared memory.

Kill switch: `bash ~/.local/share/framefx/install.sh --disable`. A crash guard turns the layer off after three
failed SteamVR starts.

## Repository

| Path | What |
|---|---|
| `common/` | core: settings, presets, shared memory |
| `layer/`, `shaders/` | the Vulkan layer |
| `panel/` | the window and the API (`cli.cpp`) |
| `packaging/` | `get.sh`, `install.sh`, `uninstall.sh`, `update.sh`, `package.sh`, `deploy.ps1`, `build.ps1` |
| `presets/` | built-in presets |
| `tests/` | unit tests |

CI cross-compiles every push and publishes the package to the `builds` branch (used by the installers and updates).
Local builds: `bash packaging/package.sh` (aarch64) or `packaging\build.ps1` (Docker).
`framefx-panel --snapshot out.png [page]` renders the window without a display.

Developer: HresTonoseZ
