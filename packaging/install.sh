#!/usr/bin/env bash
# FrameFX installer for the Steam Frame. Run from the unpacked package:
#   bash install.sh                 install / update (settings are kept)
#   bash install.sh --uninstall     remove FrameFX completely, settings included
#   bash install.sh --uninstall --keep-settings
#   bash install.sh --disable       kill switch: layer stays passive (restart SteamVR)
#   bash install.sh --enable        remove the kill switch, reset the crash guard
#
# What FrameFX puts on the headset, and nothing else:
#   ~/.local/share/framefx/                          program, settings (user/), logs (logs/)
#   ~/.local/share/vulkan/implicit_layer.d/VkLayer_framefx.json
#   ~/.local/share/applications/framefx.desktop     launcher (Steam Frame "+" menu, app menu)
#   ~/.local/bin/framefx                             the API command (link to framefx-panel)
#   ~/Desktop/FrameFX.desktop                        desktop shortcut
#   $XDG_RUNTIME_DIR/framefx/                        shared state in RAM, gone after reboot
# No root, the read-only system partition is never touched.
set -euo pipefail

SRC="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
DATA="$DATA_HOME/framefx"
USER_DIR="$DATA/user"
LOGS="$DATA/logs"
LAYER_JSON="$DATA_HOME/vulkan/implicit_layer.d/VkLayer_framefx.json"
RUNTIME="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/framefx"
APP_LAUNCHER="$DATA_HOME/applications/framefx.desktop"
DESKTOP_DIR="$(xdg-user-dir DESKTOP 2>/dev/null || echo "$HOME/Desktop")"
DESKTOP_LAUNCHER="$DESKTOP_DIR/FrameFX.desktop"
CLI_LINK="$HOME/.local/bin/framefx"

# Leftovers of older versions, cleaned on install and uninstall: the SteamVR
# dashboard registration (until 0.4), settings outside the program folder
# (until 0.2), removed features.
OPENVR_CFG="$HOME/.config/openvr/config"
LEGACY_STEAM_LOG="$HOME/.local/share/Steam/logs/vrclient_framefx-overlay.txt"
LEGACY_CONF="${XDG_CONFIG_HOME:-$HOME/.config}/framefx"
LEGACY_STATE="${XDG_STATE_HOME:-$HOME/.local/state}/framefx"

# Removes FrameFX entries from SteamVR's config files (left by versions that
# registered a dashboard overlay). Only touches keys that point at FrameFX.
scrub_legacy_steamvr() {
  rm -f "$LEGACY_STEAM_LOG"
  command -v python3 >/dev/null 2>&1 || return 0
  python3 - "$OPENVR_CFG" "$DATA" <<'PY' || true
import json, os, sys
cfg, data = sys.argv[1], sys.argv[2]

def edit(name, fn):
    path = os.path.join(cfg, name)
    try:
        with open(path) as f:
            doc = json.load(f)
    except (OSError, ValueError):
        return
    if fn(doc):
        tmp = path + ".framefx-tmp"
        with open(tmp, "w") as f:
            json.dump(doc, f, indent=3)
            f.write("\n")
        os.replace(tmp, path)

def appconfig(doc):
    paths = doc.get("manifest_paths")
    if not isinstance(paths, list):
        return False
    keep = [p for p in paths if not (isinstance(p, str) and p.startswith(data + "/"))]
    doc["manifest_paths"] = keep
    return len(keep) != len(paths)

def vrsettings(doc):
    changed = doc.pop("framefx.overlay", None) is not None
    dash = doc.get("dashboard")
    if isinstance(dash, dict) and dash.get("lastAccessedExternalOverlayKey") == "framefx.dashboard":
        del dash["lastAccessedExternalOverlayKey"]
        changed = True
    return changed

edit("appconfig.json", appconfig)
edit("steamvr.vrsettings", vrsettings)
PY
}

# SIGTERM: the window closes cleanly and puts the layer to sleep.
stop_panel() {
  pkill -x framefx-panel 2>/dev/null || true
  pkill -x framefx-overlay 2>/dev/null || true
  for _ in $(seq 1 30); do pgrep -x framefx-panel >/dev/null || break; sleep 0.1; done
}

# App menu entry (listed under "+" in the Steam Frame dashboard) and a desktop shortcut.
write_launchers() {
  mkdir -p "$(dirname "$APP_LAUNCHER")"
  cat > "$APP_LAUNCHER" <<EOF
[Desktop Entry]
Type=Application
Name=FrameFX
GenericName=Image post-processing
Comment=Sharpness, levels and colour for the whole headset image
Exec=$DATA/framefx-panel
Icon=$DATA/icon.png
StartupWMClass=FrameFX
Terminal=false
Categories=Utility;Graphics;
StartupNotify=false
EOF
  chmod 644 "$APP_LAUNCHER"
  if [ -d "$DESKTOP_DIR" ]; then
    cp "$APP_LAUNCHER" "$DESKTOP_LAUNCHER"
    chmod 755 "$DESKTOP_LAUNCHER"  # KDE only runs executable desktop files
  fi
}

uninstall() {
  local keep_settings="$1"
  [ -x "$DATA/framefx-panel" ] && "$DATA/framefx-panel" autostart off >/dev/null 2>&1 || true
  stop_panel
  rm -f "$LAYER_JSON" "$APP_LAUNCHER" "$DESKTOP_LAUNCHER"
  if [ -L "$CLI_LINK" ] && [ "$(readlink "$CLI_LINK")" = "$DATA/framefx-panel" ]; then rm -f "$CLI_LINK"; fi
  scrub_legacy_steamvr
  rm -rf "$RUNTIME" "$LEGACY_CONF" "$LEGACY_STATE"
  if [ "$keep_settings" = 1 ] && [ -d "$USER_DIR" ]; then
    find "$DATA" -mindepth 1 -maxdepth 1 ! -name user -exec rm -rf {} +
    echo "FrameFX removed. Settings kept in $USER_DIR."
  else
    rm -rf "$DATA"
    echo "FrameFX removed completely."
  fi
  echo "Restart SteamVR."
  command -v notify-send >/dev/null && notify-send -i dialog-information "FrameFX" "FrameFX removed. Restart SteamVR." 2>/dev/null || true
}

case "${1:-}" in
  --uninstall)
    uninstall "$([ "${2:-}" = "--keep-settings" ] && echo 1 || echo 0)"
    exit 0
    ;;
  --disable)
    mkdir -p "$USER_DIR"
    touch "$USER_DIR/disable"
    echo "Layer disabled. Restart SteamVR."
    exit 0
    ;;
  --enable)
    rm -f "$USER_DIR/disable" "$LOGS/crashguard"
    echo "Layer enabled, crash guard reset. Restart SteamVR."
    exit 0
    ;;
  "") ;;
  *)
    echo "usage: $0 [--uninstall [--keep-settings]|--disable|--enable]" >&2
    exit 2
    ;;
esac

if [ "$(uname -m)" != "aarch64" ]; then
  echo "Warning: this is not aarch64 ($(uname -m)). The package is built for the Steam Frame." >&2
fi
for f in framefx-panel libVkLayer_framefx.so VkLayer_framefx.json.in icon.png update.sh; do
  [ -f "$SRC/$f" ] || { echo "The package is missing $f" >&2; exit 1; }
done

stop_panel
mkdir -p "$DATA" "$USER_DIR/presets" "$LOGS" "$(dirname "$LAYER_JSON")"

# Clean up after older versions.
scrub_legacy_steamvr
rm -rf "$USER_DIR/shaders" "$USER_DIR/luts" "$LEGACY_STATE"
if [ -d "$LEGACY_CONF" ]; then
  cp -rn "$LEGACY_CONF"/. "$USER_DIR"/ 2>/dev/null || true
  rm -rf "$LEGACY_CONF"
fi

# Program files: replace everything except user/ and logs/.
find "$DATA" -mindepth 1 -maxdepth 1 ! -name user ! -name logs -exec rm -rf {} +
install -m 755 "$SRC/framefx-panel" "$SRC/install.sh" "$SRC/uninstall.sh" "$SRC/probe.sh" "$SRC/update.sh" "$DATA/"
install -m 644 "$SRC/libVkLayer_framefx.so" "$SRC/icon.png" "$DATA/"
mkdir -p "$DATA/presets"
install -m 644 "$SRC"/presets/*.json "$DATA/presets/"

# Absolute library path: a relative one is resolved differently by loaders.
sed "s|@FRAMEFX_LAYER_LIBRARY@|$DATA/libVkLayer_framefx.so|" "$SRC/VkLayer_framefx.json.in" > "$LAYER_JSON"
rm -f "$LOGS/crashguard"
write_launchers
mkdir -p "$(dirname "$CLI_LINK")"
ln -sfn "$DATA/framefx-panel" "$CLI_LINK"
"$DATA/framefx-panel" --apply >/dev/null 2>&1 || true
# "Start with the headset": rewrite the unit for this version and start it again
# (stop_panel above also stopped the service).
UNIT_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user"
if [ -e "$UNIT_DIR/steamvr.service.wants/framefx-autostart.service" ]; then
  "$DATA/framefx-panel" autostart on >/dev/null 2>&1 || true
fi

echo
echo "FrameFX installed: $DATA"
echo "Restart SteamVR, then open FrameFX from the + menu. API: $CLI_LINK help"
echo "Remove everything: bash $DATA/install.sh --uninstall (or About > Uninstall)"
