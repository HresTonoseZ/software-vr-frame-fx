#!/usr/bin/env bash
# Ставит «Регион Wi-Fi PL»: ярлык на рабочем столе и в меню (кнопка «+» в Steam Frame).
#   bash install.sh             установить
#   bash install.sh --uninstall удалить
set -e
SRC="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DIR="${XDG_DATA_HOME:-$HOME/.local/share}/wifi-region-pl"
MENU="${XDG_DATA_HOME:-$HOME/.local/share}/applications/wifi-region-pl.desktop"
DESK="$(xdg-user-dir DESKTOP 2>/dev/null || echo "$HOME/Desktop")/WiFi-Region-PL.desktop"

if [ "${1:-}" = "--uninstall" ]; then
  rm -rf "$DIR" "$MENU" "$DESK"
  echo "Удалено."
  exit 0
fi

mkdir -p "$DIR" "$(dirname "$MENU")"
install -m 755 "$SRC/wifi-region-pl.sh" "$DIR/"
install -m 755 "$SRC/install.sh" "$DIR/"
cat > "$MENU" <<EOF
[Desktop Entry]
Type=Application
Name=Регион Wi-Fi PL
Comment=Проверить и поставить регион Wi-Fi PL (6 ГГц для донгла)
Exec=$DIR/wifi-region-pl.sh
Icon=network-wireless
Terminal=true
Categories=Utility;Network;
EOF
chmod 644 "$MENU"
if [ -d "$(dirname "$DESK")" ]; then
  cp "$MENU" "$DESK"
  chmod 755 "$DESK"
fi
echo "Готово: ярлык «Регион Wi-Fi PL» на рабочем столе и в меню."
