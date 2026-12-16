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
  echo "not running: start SteamVR (put the headset on) and run again"
else
  echo "pid $pid  exe $(readlink "/proc/$pid/exe")"
  echo "cmdline: $(tr '\0' ' ' < "/proc/$pid/cmdline")"
  if [ "$(stat -L -c %i "/proc/$pid/root" 2>/dev/null)" = "$(stat -L -c %i / 2>/dev/null)" ]; then
    echo "root filesystem: same as this shell (not in a container)"
  else
    echo "root filesystem: DIFFERENT (Steam Runtime container?)"
  fi
  echo "-- environment"
  tr '\0' '\n' < "/proc/$pid/environ" 2>/dev/null |
    grep -E '^(VK_|XDG_RUNTIME_DIR|XDG_DATA_HOME|HOME|PRESSURE_VESSEL|STEAM_RUNTIME|FRAMEFX|ENABLE_|DISABLE_)' || echo "(nothing relevant)"
  echo "-- loaded graphics libraries"
  grep -E 'vulkan|VkLayer|libGL|libEGL|freedreno|turnip|adreno|kgsl' "/proc/$pid/maps" 2>/dev/null |
    awk '{print $6}' | sort -u
  echo "-- DRM/GPU file descriptors"
  for fd in "/proc/$pid/fd"/*; do readlink "$fd"; done 2>/dev/null | grep -E 'dri|drm|kgsl' | sort | uniq -c
fi

section "implicit Vulkan layers"
for d in "${XDG_DATA_HOME:-$HOME/.local/share}/vulkan/implicit_layer.d" /etc/vulkan/implicit_layer.d \
         /usr/share/vulkan/implicit_layer.d; do
  [ -d "$d" ] && { echo "$d:"; ls -1 "$d" | sed 's/^/  /'; }
done

section "FrameFX"
logs="${XDG_DATA_HOME:-$HOME/.local/share}/framefx/logs"
if [ -f "$logs/layer.log" ]; then tail -n 25 "$logs/layer.log"; else echo "no layer log (the layer has not loaded yet)"; fi
ls -l "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/framefx" 2>/dev/null
[ -f "$logs/crashguard" ] && echo "crashguard: $(cat "$logs/crashguard")"

section "OpenVR runtime library"
for f in /opt/steamvr/bin/linuxarm64/libopenvr_api.so \
         "$HOME/.local/share/Steam/steamapps/common/SteamVR/bin/linuxarm64/libopenvr_api.so"; do
  [ -f "$f" ] && echo "found: $f"
done

section "EGL / GLES / fonts"
ls -1 /usr/lib/libEGL.so.1 /usr/lib/libGLESv2.so.2 2>/dev/null
command -v fc-list >/dev/null && fc-list :lang=ru file 2>/dev/null | head -3
echo
echo "Share this whole output if something went wrong."
