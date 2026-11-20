#!/usr/bin/env bash
# FrameFX stage-0 probe. Read-only: changes nothing on the headset.
# Answers the questions the layer design depends on:
#   * is vrcompositor a Vulkan app, and does it run in a container?
#   * which implicit layers can it see, and does it load ours?
#   * which DRM devices does it hold (direct display vs. swapchain)?
#   * is the OpenVR runtime library where the overlay expects it?

section() { printf '\n== %s\n' "$1"; }

section "system"
uname -srm
grep -E '^(NAME|VERSION_ID|BUILD_ID)=' /etc/os-release 2>/dev/null
ldd --version 2>/dev/null | head -1

pid="$(pgrep -x vrcompositor | head -1 || true)"
section "vrcompositor"
if [ -z "$pid" ]; then
  echo "не запущен: запустите SteamVR (наденьте шлем) и повторите"
else
  echo "pid $pid  exe $(readlink "/proc/$pid/exe")"
  echo "cmdline: $(tr '\0' ' ' < "/proc/$pid/cmdline")"
  if [ "$(stat -L -c %i "/proc/$pid/root" 2>/dev/null)" = "$(stat -L -c %i / 2>/dev/null)" ]; then
    echo "корневая ФС: та же, что у этой оболочки (не в контейнере)"
  else
    echo "корневая ФС: ДРУГАЯ (контейнер Steam Runtime?)"
  fi
  echo "-- переменные окружения"
  tr '\0' '\n' < "/proc/$pid/environ" 2>/dev/null |
    grep -E '^(VK_|XDG_RUNTIME_DIR|XDG_DATA_HOME|HOME|PRESSURE_VESSEL|STEAM_RUNTIME|FRAMEFX|ENABLE_|DISABLE_)' || echo "(нет интересных)"
  echo "-- загруженные графические библиотеки"
  grep -E 'vulkan|VkLayer|libGL|libEGL|freedreno|turnip|adreno|kgsl' "/proc/$pid/maps" 2>/dev/null |
    awk '{print $6}' | sort -u
  echo "-- DRM/GPU дескрипторы"
  ls -l "/proc/$pid/fd" 2>/dev/null | grep -E 'dri|drm|kgsl' | awk '{print $NF}' | sort | uniq -c
fi

section "implicit Vulkan layers"
for d in "${XDG_DATA_HOME:-$HOME/.local/share}/vulkan/implicit_layer.d" /etc/vulkan/implicit_layer.d \
         /usr/share/vulkan/implicit_layer.d; do
  [ -d "$d" ] && { echo "$d:"; ls -1 "$d" | sed 's/^/  /'; }
done

section "FrameFX"
log="${XDG_STATE_HOME:-$HOME/.local/state}/framefx/layer.log"
if [ -f "$log" ]; then tail -n 25 "$log"; else echo "журнала слоя нет (слой ещё не загружался)"; fi
ls -l "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/framefx" 2>/dev/null
[ -f "${XDG_STATE_HOME:-$HOME/.local/state}/framefx/crashguard" ] &&
  echo "crashguard: $(cat "${XDG_STATE_HOME:-$HOME/.local/state}/framefx/crashguard")"

section "OpenVR runtime library"
for f in /opt/steamvr/bin/linuxarm64/libopenvr_api.so \
         "$HOME/.local/share/Steam/steamapps/common/SteamVR/bin/linuxarm64/libopenvr_api.so"; do
  [ -f "$f" ] && echo "найдено: $f"
done

section "EGL / GLES / fonts"
ls -1 /usr/lib/libEGL.so.1 /usr/lib/libGLESv2.so.2 2>/dev/null
command -v fc-list >/dev/null && fc-list :lang=ru file 2>/dev/null | head -3
echo
echo "Пришлите вывод целиком, если что-то пошло не так."
