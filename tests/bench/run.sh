#!/usr/bin/env bash
# Builds the layer bench from a source tree and runs it on this machine's GPU
# (on the headset: SteamVR may keep running, nothing installed is touched).
#   tests/bench/run.sh SRC_DIR BUILD_DIR OUT_DIR [framefx_bench run arguments...]
# Example:  tests/bench/run.sh . /tmp/fx-build /tmp/fx-out --dump --perf 300
#
# The bench gets private XDG directories (its own shared state, settings and
# logs) and a Vulkan loader that sees only the freshly built layer.
set -euo pipefail
SRC="$(cd "$1" && pwd)"
BUILD="$2"
OUT="$3"
shift 3

cmake -S "$SRC" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DFRAMEFX_BUILD_PANEL=OFF -DFRAMEFX_BUILD_TESTS=OFF -DFRAMEFX_BUILD_BENCH=ON \
  -DFETCHCONTENT_BASE_DIR="${FETCH_DIR:-$HOME/.cache/framefx-bench/deps}" >/dev/null
cmake --build "$BUILD" >/dev/null

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/run" "$tmp/data" "$tmp/layer" "$OUT"
cp "$BUILD/bench_layer/VkLayer_framefx.json" "$tmp/layer/"

export VK_IMPLICIT_LAYER_PATH="$tmp/layer"  # only this layer, not the installed FrameFX
export XDG_RUNTIME_DIR="$tmp/run" XDG_DATA_HOME="$tmp/data"
export FRAMEFX_FORCE=1
export TU_DEBUG="${TU_DEBUG-sysmem}"  # as vrcompositor runs on the Steam Frame
"$BUILD/framefx_bench" run --out "$OUT" --presets "$SRC/presets" "$@"
log="$tmp/data/framefx/logs/layer.log"
[ -f "$log" ] && grep -E "managing|mode|failed|error" "$log" | sed 's/^/[layer] /' || echo "[layer] no log: the layer did not load"
