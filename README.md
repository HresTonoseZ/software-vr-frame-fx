# FrameFX

[![Release](https://img.shields.io/github/v/release/HresTonoseZ/software-vr-frame-fx)](https://github.com/HresTonoseZ/software-vr-frame-fx/releases/latest)
[![Build](https://github.com/HresTonoseZ/software-vr-frame-fx/actions/workflows/build.yml/badge.svg)](https://github.com/HresTonoseZ/software-vr-frame-fx/actions/workflows/build.yml)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

Sharpness, colour and levels for the whole **Steam Frame** image.

![FrameFX](docs/home.png)

## About

FrameFX post-processes everything the Steam Frame shows: games, the Steam UI, panels and passthrough. With effects
on it costs 1.6–2.4 ms of GPU per frame at full clock; Neutral and Processing off cost nothing (a plain frame copy
with **Start with the headset**, see below).

- Sharpening up to 3×, debanding and dithering.
- Exposure, contrast, saturation, vibrance, white balance and a blue-light filter.
- Levels, and lift / gamma / gain.
- 24 built-in presets, among them 12 game looks with their own colour grade and sharpening; save, rename and
  delete your own.
- A Steam-style window with large controls and controller haptics. Open it from the **+** menu.
- **Start with the headset**: the window opens with your settings every time the headset starts.
- All settings are remembered between restarts.
- A JSON API, so other apps and scripts can control FrameFX.
- Update, roll back and uninstall from the window. No root, and uninstalling leaves nothing behind.

Developer: **HresTonoseZ**

## Install

**On the headset:** switch to Desktop Mode, open **Konsole** and run

```bash
curl -fsSL https://raw.githubusercontent.com/HresTonoseZ/software-vr-frame-fx/main/packaging/get.sh | bash
```

**From a PC:** on the headset enable **Settings → System → Developer Mode** and SSH. Download the
[source code](https://github.com/HresTonoseZ/software-vr-frame-fx/archive/refs/heads/main.zip), double-click
**`Install.bat`** and enter the headset address (Enter = `frame.local`).

Both install the [latest release](https://github.com/HresTonoseZ/software-vr-frame-fx/releases/latest).
After that, restart SteamVR and open **FrameFX** from the **+** menu.

- **Update:** About → Check for updates, or run `Install.bat` again. Your settings are kept.
- **Roll back:** About → Go back to the previous version (kept after each update).
- **Uninstall:** About → Uninstall, or run `Uninstall.bat` on the PC.

Every download is checked against the release's `.sha256`. An update puts the new version next to the old one and
switches over in one step, so a cut-off update leaves the old version working.

## Screenshots

| Sharpness and detail | Colour |
|---|---|
| ![Sharpness and detail](docs/sharpness.png) | ![Colour](docs/colour.png) |
| **Levels and tones** | **Developers** |
| ![Levels and tones](docs/levels.png) | ![Developers](docs/developers.png) |

## API

```bash
framefx status                       # state, layer and current settings
framefx enable | disable | toggle    # Processing on / off
framefx presets                      # list presets
framefx preset vivid                 # load one by id or name
framefx get                          # current settings
framefx set sharpen.strength 1.2     # change one (keys as in `framefx get`)
framefx reset                        # back to Neutral
framefx autostart on | off           # start with the headset
framefx update [--install]           # check releases for a newer version / install it
framefx rollback                     # go back to the version before the last update
```

The command is `~/.local/bin/framefx`. Every command prints one JSON object; add `--pretty` to indent it.
On an error it prints `{"ok":false,"error":"..."}` and exits with code 1. Bad usage exits with code 2.
An open window shows changes made through the API at once.

## How it works

FrameFX installs an implicit Vulkan layer in `vrcompositor`. The layer adds one pass to the compositor's own GPU
submit: debanding, then CAS sharpening, then a 3D LUT, then dithering. Colour controls are baked into the LUT on
the CPU. The window (`framefx-panel`) talks to the layer through shared memory.

The layer picks its set-up when SteamVR starts. With **Start with the headset** and Processing on, the compositor
draws into images of FrameFX's own and the pass writes the real ones: no copy, about 15% less GPU work for the whole
compositor. Otherwise the compositor draws into the real images and the pass copies the frame out first; then
Processing off costs nothing at all. Settings that change nothing (Neutral) skip the pass in both.

The colour maths runs in half precision (pixels within 1–3 levels of 255 of full precision, not visible), and
the black corners outside the lenses (about 30% of the frame, found by a small scan of the compositor's frame) are
copied as they are instead of processed.

Two switches on the **Sharpness and detail** page take load off the GPU at the cost of the picture at the lens
edges, where the lenses blur anyway: **Lighter lens edges** (no debanding or sharpening there, 5–17% less GPU time
for FrameFX) and **Lighter when hot** (the same, only while the GPU is above 75 °C). Both are off by default.
From the command line: `framefx lite-edges on|off`, `framefx lite-when-hot on|off`.

`tests/bench` runs the layer on the headset's GPU with a test picture: it compares every preset's image, pixel for
pixel, with the version before a change, and it reports the GPU time. `tests/bench/measure_live.sh` measures the
real compositor load.

Processing runs while the window is open. **Start with the headset** adds a systemd user service that is bound to
`steamvr.service`: it opens the window with your settings when the headset starts. Closing the window stops
processing until the next start; the layer
sleeps: it does no work at all.

**Kill switch:** `bash ~/.local/share/framefx/app/install.sh --disable`.
A crash guard also turns the layer off after three failed SteamVR starts.

## Files on the headset

| Path | What |
|---|---|
| `~/.local/share/framefx/app/` | the program; an update replaces it as a whole |
| `~/.local/share/framefx/app.previous/` | the version before the last update, for a rollback |
| `~/.local/share/framefx/user/` | settings |
| `~/.local/share/framefx/logs/` | the layer's log and crash guard |
| `~/.local/share/vulkan/implicit_layer.d/VkLayer_framefx.json` | registers the layer |
| `~/.local/share/applications/framefx.desktop` | the **+** menu entry |
| `~/Desktop/FrameFX.desktop` | desktop shortcut |
| `~/.local/bin/framefx` | the API command |
| `~/.config/systemd/user/framefx-autostart.service` | only with **Start with the headset** |

Names: **FrameFX** where you read it (window, menu, shortcut), `framefx` for files, commands and services.
No root: the read-only system partition is never touched. Uninstalling removes all of the above.

## Repository

| Path | What |
|---|---|
| `common/` | core: settings, presets, shared memory |
| `layer/`, `shaders/` | the Vulkan layer |
| `panel/` | the window, autostart and the API (`cli.cpp`) |
| `tools/` | `make_icon.py`: the icon, in one style with the other Frame apps' |
| `packaging/` | `get.sh`, `install.sh`, `uninstall.sh`, `update.sh`, `package.sh`, `deploy.ps1`, `build.ps1` |
| `presets/` | built-in presets |
| `tests/` | unit tests |
| `docs/` | screenshots |

CI builds and tests every push.

A version tag (`vX.Y.Z`, matching the version in the source) publishes a **release**. The installers and in-app
updates use the latest release.

Local builds:
- `bash packaging/package.sh` builds natively on aarch64.
- `packaging\build.ps1` builds with Docker.
- `packaging\deploy.ps1 -FromSource` builds this checkout on the headset, installs it and deletes the sources and
  the build (in `~/.cache`) afterwards, also when the build fails.

The scripts in `packaging/` are the same in FrameAwake, FrameFan, FrameFX and FrameHands apart from the app's names and
the part of `install.sh` marked as the app's own.

`framefx-panel --snapshot out.png [page]` renders the window without a display.

## The Frame apps

| App | What it does |
|---|---|
| [FrameAwake](https://github.com/HresTonoseZ/software-vr-frame-awake) | Keeps the headset awake when you take it off |
| [FrameFan](https://github.com/HresTonoseZ/software-vr-frame-fan) | Runs the fan your way, never below a safety floor |
| [FrameFX](https://github.com/HresTonoseZ/software-vr-frame-fx) | Sharpness, colour and levels for the whole image |
| [FrameHands](https://github.com/HresTonoseZ/software-vr-frame-hands) | Hand tracking with the headset's own cameras |

The same window, install, updates and JSON API in all four.

## License

[MIT](LICENSE) © HresTonoseZ. FrameFX is an independent project, not made or endorsed by Valve. Steam, SteamVR and
Steam Frame are trademarks of Valve Corporation.

Built with [Dear ImGui](https://github.com/ocornut/imgui) (MIT), [nlohmann/json](https://github.com/nlohmann/json)
(MIT), [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) (Apache-2.0) and the
[OpenVR](https://github.com/ValveSoftware/openvr) header (BSD-3-Clause); all are downloaded at build time.
