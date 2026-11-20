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
#   one entry in ~/.config/openvr/config/appconfig.json (SteamVR app registration)
#   ~/.local/share/applications/framefx.desktop     launcher (Steam Frame "+" menu, app menu)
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
OPENVR_CFG="$HOME/.config/openvr/config"
APP_LAUNCHER="$DATA_HOME/applications/framefx.desktop"
DESKTOP_DIR="$(xdg-user-dir DESKTOP 2>/dev/null || echo "$HOME/Desktop")"
DESKTOP_LAUNCHER="$DESKTOP_DIR/FrameFX.desktop"
STEAM_LOG="$HOME/.local/share/Steam/logs/vrclient_framefx-overlay.txt"
# Locations used by versions before 0.2 (migrated on update, removed on uninstall).
LEGACY_CONF="${XDG_CONFIG_HOME:-$HOME/.config}/framefx"
LEGACY_STATE="${XDG_STATE_HOME:-$HOME/.local/state}/framefx"

# Removes our entries from SteamVR's own config files. Works whether or not
# SteamVR is running; only touches keys that point at FrameFX.
scrub_steamvr_config() {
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

stop_overlay() { pkill -x framefx-overlay 2>/dev/null || true; }

# Launcher for the app menu (also listed under "+" in the Steam Frame dashboard)
# and a desktop shortcut. Starting it opens the FrameFX panel in the dashboard.
write_launchers() {
  mkdir -p "$(dirname "$APP_LAUNCHER")"
  cat > "$APP_LAUNCHER" <<EOF
[Desktop Entry]
Type=Application
Name=FrameFX
GenericName=Постобработка картинки
Comment=Резкость, уровни и цвет всей картинки в шлеме
Exec=$DATA/framefx-overlay
Icon=$DATA/icon.png
Terminal=false
Categories=Utility;Graphics;
StartupNotify=false
EOF
  chmod 644 "$APP_LAUNCHER"
  if [ -d "$DESKTOP_DIR" ]; then
    cp "$APP_LAUNCHER" "$DESKTOP_LAUNCHER"
    chmod 755 "$DESKTOP_LAUNCHER"  # KDE only runs executable desktop files
  fi
  command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$(dirname "$APP_LAUNCHER")" 2>/dev/null || true
}

remove_launchers() {
  rm -f "$APP_LAUNCHER" "$DESKTOP_LAUNCHER"
  command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$(dirname "$APP_LAUNCHER")" 2>/dev/null || true
}

uninstall() {
  local keep_settings="$1"
  if [ -x "$DATA/framefx-overlay" ]; then
    "$DATA/framefx-overlay" --uninstall "$DATA/framefx.vrmanifest" >/dev/null 2>&1 || true
  fi
  stop_overlay
  rm -f "$LAYER_JSON"
  remove_launchers
  scrub_steamvr_config
  rm -rf "$RUNTIME" "$LEGACY_CONF" "$LEGACY_STATE"
  rm -f "$STEAM_LOG"
  if [ "$keep_settings" = 1 ] && [ -d "$USER_DIR" ]; then
    find "$DATA" -mindepth 1 -maxdepth 1 ! -name user -exec rm -rf {} +
    echo "FrameFX удалён. Настройки оставлены в $USER_DIR."
  else
    rm -rf "$DATA"
    echo "FrameFX удалён полностью."
  fi
  echo "Перезапустите SteamVR."
}

case "${1:-}" in
  --uninstall)
    uninstall "$([ "${2:-}" = "--keep-settings" ] && echo 1 || echo 0)"
    exit 0
    ;;
  --disable)
    mkdir -p "$USER_DIR"
    touch "$USER_DIR/disable"
    echo "Слой выключен. Перезапустите SteamVR."
    exit 0
    ;;
  --enable)
    rm -f "$USER_DIR/disable" "$LOGS/crashguard"
    echo "Слой включён, защита от падений сброшена. Перезапустите SteamVR."
    exit 0
    ;;
  "") ;;
  *)
    echo "usage: $0 [--uninstall [--keep-settings]|--disable|--enable]" >&2
    exit 2
    ;;
esac

if [ "$(uname -m)" != "aarch64" ]; then
  echo "Внимание: это не aarch64 ($(uname -m)). Пакет собран для Steam Frame." >&2
fi
for f in framefx-overlay libVkLayer_framefx.so VkLayer_framefx.json.in framefx.vrmanifest icon.png; do
  [ -f "$SRC/$f" ] || { echo "В пакете нет $f" >&2; exit 1; }
done

stop_overlay
mkdir -p "$DATA" "$USER_DIR/presets" "$USER_DIR/luts" "$USER_DIR/shaders" "$LOGS" "$(dirname "$LAYER_JSON")"

# Migrate settings from the old layout once.
if [ -d "$LEGACY_CONF" ]; then
  cp -rn "$LEGACY_CONF"/. "$USER_DIR"/ 2>/dev/null || true
  rm -rf "$LEGACY_CONF"
fi
rm -rf "$LEGACY_STATE"

# Program files: replace everything except user/ and logs/.
find "$DATA" -mindepth 1 -maxdepth 1 ! -name user ! -name logs -exec rm -rf {} +
install -m 755 "$SRC/framefx-overlay" "$SRC/install.sh" "$SRC/probe.sh" "$DATA/"
install -m 644 "$SRC/libVkLayer_framefx.so" "$SRC/framefx.vrmanifest" "$SRC/icon.png" "$DATA/"
mkdir -p "$DATA/presets" "$DATA/shader-examples"
install -m 644 "$SRC"/presets/*.json "$DATA/presets/"
if compgen -G "$SRC/shader-examples/*.glsl" >/dev/null; then
  install -m 644 "$SRC"/shader-examples/*.glsl "$DATA/shader-examples/"
  # Seed the user's shader folder once; never overwrite their files.
  compgen -G "$USER_DIR/shaders/*.glsl" >/dev/null || cp -n "$SRC"/shader-examples/*.glsl "$USER_DIR/shaders/"
fi
[ -f "$SRC/custom-shaders.md" ] && install -m 644 "$SRC/custom-shaders.md" "$DATA/"

# Absolute library path: a relative one is resolved differently by loaders.
sed "s|@FRAMEFX_LAYER_LIBRARY@|$DATA/libVkLayer_framefx.so|" "$SRC/VkLayer_framefx.json.in" > "$LAYER_JSON"
rm -f "$LOGS/crashguard"
write_launchers

"$DATA/framefx-overlay" --apply >/dev/null 2>&1 || true
if "$DATA/framefx-overlay" --install "$DATA/framefx.vrmanifest"; then
  REGISTERED=1
else
  REGISTERED=0
fi

echo
echo "FrameFX установлен: $DATA"
[ "$REGISTERED" = 1 ] || echo "SteamVR не запущен: панель зарегистрируется при следующей установке или командой $DATA/framefx-overlay --install"
echo "Перезапустите SteamVR. Удалить всё: bash $DATA/install.sh --uninstall"
