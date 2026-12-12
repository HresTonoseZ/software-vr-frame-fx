#!/usr/bin/env bash
# Live load of FrameFX on the headset: runs each state through the installed
# `framefx` command and measures what vrcompositor really uses on the GPU.
#   tests/bench/measure_live.sh LABEL [SECONDS] [STATE...]
# STATE is `off` or a preset id (default: off neutral ultra-sharp crisp night-light).
# Prints one CSV row per state: GPU busy % of vrcompositor (from its fdinfo),
# mean GPU clock, busy x clock (GPU cycles per second, the load figure that does
# not depend on the clock the governor picks), the layer's own pass time and
# the hottest GPU sensor, and the CPU: vrcompositor's own share (100 = one
# core) and the whole system's busy % over all cores. The headset must be on a head (or its proximity
# sensor covered) so the compositor renders. Changes the saved FrameFX
# settings: back them up first (~/.local/share/framefx/user/current.json).
set -euo pipefail
label="$1"
secs="${2:-20}"
shift $(( $# >= 2 ? 2 : 1 ))
states=("$@")
[ ${#states[@]} -eq 0 ] && states=(off neutral ultra-sharp crisp night-light)
fx="$HOME/.local/bin/framefx"

engine_ns() {
  local pid
  pid="$(pgrep -x vrcompositor | head -1)"
  cat /proc/"$pid"/fdinfo/* 2>/dev/null | awk '/^drm-engine-gpu:/ {s += $2} END {printf "%.0f\n", s}'
}
comp_cpu_ticks() {
  local pid
  pid="$(pgrep -x vrcompositor | head -1)"
  awk '{print $14 + $15}' /proc/"$pid"/stat
}
sys_cpu() {  # busy and total jiffies over all cores
  awk '/^cpu / {t = 0; for (i = 2; i <= NF; i++) t += $i; print t - $5 - $6, t}' /proc/stat
}
gpu_temp() {
  local t=0 z
  for z in /sys/class/thermal/thermal_zone*; do
    case "$(cat "$z/type")" in gpuss-*) t=$(( $(cat "$z/temp") > t ? $(cat "$z/temp") : t )) ;; esac
  done
  echo "$t"
}

echo "label,state,busy_pct,mhz,busy_x_mhz,layer_ms,gpu_temp_c,layer_status,comp_cpu_pct,sys_cpu_pct"
for st in "${states[@]}"; do
  if [ "$st" = off ]; then "$fx" disable >/dev/null; else "$fx" preset "$st" >/dev/null && "$fx" enable >/dev/null; fi
  sleep 6  # settle: the panel/service pushes the settings, the governor adapts
  a="$(engine_ns)"; ca="$(comp_cpu_ticks)"; sa="$(sys_cpu)"; t0="$(date +%s%N)"; f=0; n=0
  end=$(( $(date +%s) + secs ))
  while [ "$(date +%s)" -lt "$end" ]; do
    f=$(( f + $(cat /sys/class/devfreq/3d00000.gpu/cur_freq) / 1000000 )); n=$(( n + 1 ))
    sleep 0.5
  done
  b="$(engine_ns)"; cb="$(comp_cpu_ticks)"; sb="$(sys_cpu)"; t1="$(date +%s%N)"
  status="$("$fx" status)"
  python3 - "$label" "$st" "$a" "$b" "$t0" "$t1" "$f" "$n" "$(gpu_temp)" "$status" "$ca" "$cb" "$sa" "$sb" "$(getconf CLK_TCK)" <<'EOF'
import json, sys
label, st, a, b, t0, t1, f, n, temp, status, ca, cb, sa, sb, hz = sys.argv[1:]
busy = (int(b) - int(a)) / (int(t1) - int(t0)) * 100
mhz = int(f) / max(int(n), 1)
lay = json.loads(status).get("layer", {})
secs = (int(t1) - int(t0)) / 1e9
comp = (int(cb) - int(ca)) / int(hz) / secs * 100
sa_b, sa_t = map(int, sa.split()); sb_b, sb_t = map(int, sb.split())
syscpu = (sb_b - sa_b) / max(sb_t - sa_t, 1) * 100
print(f"{label},{st},{busy:.1f},{mhz:.0f},{busy * mhz / 100:.0f},{lay.get('gpu_ms', 0):.2f},{int(temp) / 1000:.1f},{lay.get('status')},{comp:.1f},{syscpu:.1f}")
EOF
done
