#!/usr/bin/env bash
# Configure, build, test and package FrameFX.
#   native aarch64:  bash packaging/package.sh
#   cross from x86:  TOOLCHAIN=cmake/aarch64-linux-gnu.cmake bash packaging/package.sh
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="${BUILD_DIR:-$ROOT/build}"
OUT="${OUT_DIR:-$ROOT/dist}"
ARCH="aarch64"
[ -z "${TOOLCHAIN:-}" ] && ARCH="$(uname -m)"

args=(-S "$ROOT" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release)
[ -n "${TOOLCHAIN:-}" ] && args+=("-DCMAKE_TOOLCHAIN_FILE=$ROOT/$TOOLCHAIN")
cmake "${args[@]}"
cmake --build "$BUILD"
ctest --test-dir "$BUILD" --output-on-failure

rm -rf "$BUILD/pkg"
cmake --install "$BUILD" --prefix "$BUILD/pkg/framefx"
mkdir -p "$OUT"
archive="$OUT/framefx-$ARCH.tar.gz"
tar -czf "$archive" -C "$BUILD/pkg" framefx
echo "package: $archive"
