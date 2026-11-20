#!/usr/bin/env bash
# Configure, build, test and package FrameFX on an aarch64 Linux machine
# (CI runner, Docker/QEMU container, or the headset itself).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="${BUILD_DIR:-$ROOT/build}"
OUT="${OUT_DIR:-$ROOT/dist}"

cmake -S "$ROOT" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD"
ctest --test-dir "$BUILD" --output-on-failure

rm -rf "$BUILD/pkg"
cmake --install "$BUILD" --prefix "$BUILD/pkg/framefx"
mkdir -p "$OUT"
archive="$OUT/framefx-$(uname -m).tar.gz"
tar -czf "$archive" -C "$BUILD/pkg" framefx
echo "package: $archive"
