#!/usr/bin/env bash
# Регион Wi-Fi → PL. Проверяет регион, при необходимости ставит PL
# (сразу и на каждую загрузку), проверяет ещё раз и пишет результат.
WANT="PL"
CONF=/etc/conf.d/wireless-regdom

green() { printf '\033[1;32m%s\033[0m\n' "$*"; }
red()   { printf '\033[1;31m%s\033[0m\n' "$*"; }
dim()   { printf '\033[2m%s\033[0m\n' "$*"; }

# Страна, которой реально пользуется Wi-Fi-чип (блок phy#, он self-managed).
current() {
  iw reg get 2>/dev/null | awk '/^phy#/ {p=1} p && /^country/ {print substr($2,1,2); exit}'
}
band6() {
  if iw list 2>/dev/null | grep -E ' 59[0-9]{2}\.0 MHz| 6[0-9]{3}\.0 MHz' | grep -vq disabled; then
    echo "включён"
  else
    echo "выключен"
  fi
}
finish() { echo; read -rp "Нажмите Enter, чтобы закрыть..." _; exit "$1"; }

echo "== Регион Wi-Fi =="
now="$(current)"
echo "Сейчас: ${now:-?}   ·   6 ГГц: $(band6)"

if [ "$now" = "$WANT" ]; then
  green "✓ Уже $WANT. Всё хорошо."
  finish 0
fi

echo
echo "Ставлю $WANT (нужен пароль шлема):"
if ! sudo bash -c "
  set -e
  [ -f '$CONF.orig' ] || cp '$CONF' '$CONF.orig'
  sed -i 's/^WIRELESS_REGDOM=/#&/' '$CONF'
  echo 'WIRELESS_REGDOM=\"$WANT\"' >> '$CONF'
  iw reg set $WANT
"; then
  red "✗ Не получилось (неверный пароль или нет прав)."
  finish 1
fi

sleep 2
now="$(current)"
echo "Теперь: ${now:-?}   ·   6 ГГц: $(band6)"
if [ "$now" = "$WANT" ]; then
  green "✓ Готово: регион $WANT. Можно подключать донгл."
  finish 0
fi

red "✗ Регион пока $now."
dim "Скорее всего, домашний роутер сообщает свою страну и перебивает настройку."
echo "PL уже записан на загрузку: перезагрузите шлем и запустите эту программу ещё раз."
finish 1
