#!/usr/bin/env bash
# One-line install on the Steam Frame (Desktop Mode, Konsole):
#   curl -fsSL https://raw.githubusercontent.com/HresTonoseZ/software-vr-frame-fx/main/packaging/get.sh | bash
# Downloads the package of the newest GitHub release, checks it against its
# .sha256 and runs its installer. The temporary folder is deleted afterwards.
# The same file in FrameAwake and FrameFX except for REPO and NAME.
set -euo pipefail
REPO="HresTonoseZ/software-vr-frame-fx"
NAME="framefx"
ASSET="$NAME-aarch64.tar.gz"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
echo "Downloading the newest $NAME release..."
curl -fsSL "https://github.com/$REPO/releases/latest/download/$ASSET" -o "$tmp/$ASSET"
curl -fsSL "https://github.com/$REPO/releases/latest/download/$ASSET.sha256" -o "$tmp/$ASSET.sha256"
( cd "$tmp" && sha256sum -c --quiet "$ASSET.sha256" ) || { echo "The download is damaged (checksum mismatch)." >&2; exit 1; }
mkdir "$tmp/pkg"
tar -xzf "$tmp/$ASSET" -C "$tmp/pkg"
bash "$tmp/pkg/$NAME/install.sh"
