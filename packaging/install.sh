#!/usr/bin/env bash
# FrameFX installer for the Steam Frame. Run from the unpacked package:
#   bash install.sh             install / update
#   bash install.sh --uninstall remove everything except your settings
#   bash install.sh --disable   kill switch: layer stays passive (restart SteamVR)
#   bash install.sh --enable    remove the kill switch and reset the crash guard
#
# Everything goes to your home directory; the read-only system partition is
# never touched and no root is needed.
set -euo pipefail

SRC="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
DATA="$DATA_HOME/framefx"
LAYER_DIR="$DATA_HOME/vulkan/implicit_layer.d"
CONF="${XDG_CONFIG_HOME:-$HOME/.config}/framefx"
STATE="${XDG_STATE_HOME:-$HOME/.local/state}/framefx"

register_overlay() {
  if "$DATA/framefx-overlay" --install "$DATA/framefx.vrmanifest"; then
    echo "Панель FrameFX зарегистрирована в SteamVR (автозапуск включён)."
  else
    echo "SteamVR сейчас не запущен, поэтому панель не зарегистрирована."
    echo "Запустите SteamVR и выполните: $DATA/framefx-overlay --install"
  fi
}

case "${1:-}" in
  --uninstall)
    if [ -x "$DATA/framefx-overlay" ]; then
      "$DATA/framefx-overlay" --uninstall "$DATA/framefx.vrmanifest" || echo "SteamVR не запущен: манифест не снят (не страшно)."
    fi
    pkill -x framefx-overlay 2>/dev/null || true
    rm -f "$LAYER_DIR/VkLayer_framefx.json"
    rm -rf "$DATA"
    echo "FrameFX удалён. Настройки остались в $CONF. Перезапустите SteamVR."
    exit 0
    ;;
  --disable)
    mkdir -p "$CONF"
    touch "$CONF/disable"
    echo "Слой выключен ($CONF/disable). Перезапустите SteamVR."
    exit 0
    ;;
  --enable)
    rm -f "$CONF/disable" "$STATE/crashguard"
    echo "Слой включён, защита от падений сброшена. Перезапустите SteamVR."
    exit 0
    ;;
  "") ;;
  *)
    echo "usage: $0 [--uninstall|--disable|--enable]" >&2
    exit 2
    ;;
esac

if [ "$(uname -m)" != "aarch64" ]; then
  echo "Внимание: это не aarch64 ($(uname -m)). Пакет собран для Steam Frame." >&2
fi
for f in framefx-overlay libVkLayer_framefx.so VkLayer_framefx.json.in framefx.vrmanifest icon.png; do
  [ -f "$SRC/$f" ] || { echo "В пакете нет $f" >&2; exit 1; }
done

pkill -x framefx-overlay 2>/dev/null || true
mkdir -p "$DATA/presets" "$LAYER_DIR" "$CONF/presets" "$CONF/luts" "$STATE"
install -m 755 "$SRC/framefx-overlay" "$DATA/"
install -m 644 "$SRC/libVkLayer_framefx.so" "$SRC/framefx.vrmanifest" "$SRC/icon.png" "$DATA/"
install -m 644 "$SRC"/presets/*.json "$DATA/presets/"
install -m 755 "$SRC/install.sh" "$SRC/probe.sh" "$DATA/"

# Custom shaders: keep the examples and docs with the install, and seed the
# user's shaders folder with them once (existing files are never overwritten).
mkdir -p "$DATA/shader-examples" "$CONF/shaders"
if compgen -G "$SRC/shader-examples/*.glsl" >/dev/null; then
  install -m 644 "$SRC"/shader-examples/*.glsl "$DATA/shader-examples/"
  if ! compgen -G "$CONF/shaders/*.glsl" >/dev/null; then
    cp -n "$SRC"/shader-examples/*.glsl "$CONF/shaders/"
  fi
fi
[ -f "$SRC/custom-shaders.md" ] && install -m 644 "$SRC/custom-shaders.md" "$DATA/"

# Absolute library path: a relative one is resolved against the manifest dir
# by some loaders and silently fails.
sed "s|@FRAMEFX_LAYER_LIBRARY@|$DATA/libVkLayer_framefx.so|" "$SRC/VkLayer_framefx.json.in" \
  > "$LAYER_DIR/VkLayer_framefx.json"

rm -f "$STATE/crashguard"

# A font with Cyrillic for the panel.
if [ ! -e "$DATA/fonts/ui.ttf" ] && command -v fc-match >/dev/null 2>&1; then
  font="$(fc-match -f '%{file}' 'sans:lang=ru' 2>/dev/null || true)"
  if [ -n "$font" ] && [ -f "$font" ]; then
    mkdir -p "$DATA/fonts"
    ln -sf "$font" "$DATA/fonts/ui.ttf"
  fi
fi

# Push saved settings (if any) into the shared state.
"$DATA/framefx-overlay" --apply || true
register_overlay

cat <<EOF

Готово. Установлено в $DATA
  слой:      $LAYER_DIR/VkLayer_framefx.json
  настройки: $CONF   (свои пресеты: $CONF/presets, LUT: $CONF/luts)
  шейдеры:   $CONF/shaders   (как писать: $DATA/custom-shaders.md)
  журнал:    $STATE/layer.log

Перезапустите SteamVR (или перезагрузите шлем), чтобы vrcompositor подхватил слой.
По умолчанию обработка выключена: включите её в панели FrameFX в дашборде.
Аварийно выключить: bash $DATA/install.sh --disable
EOF
