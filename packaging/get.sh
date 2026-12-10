#!/usr/bin/env bash
# One-line install on the Steam Frame (Desktop Mode, Konsole):
#   curl -fsSL https://raw.githubusercontent.com/HresTonoseZ/software-vr-post-processing/main/packaging/get.sh | bash
# Downloads the newest build from the `builds` branch and runs its installer.
set -euo pipefail
REPO="HresTonoseZ/software-vr-post-processing"
NAME="framefx"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
echo "Downloading the newest $NAME build..."
curl -fsSL "https://github.com/$REPO/raw/builds/$NAME-aarch64.tar.gz" -o "$tmp/pkg.tar.gz"
tar -xzf "$tmp/pkg.tar.gz" -C "$tmp"
bash "$tmp/$NAME/install.sh"
