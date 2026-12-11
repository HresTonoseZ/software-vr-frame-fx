#!/usr/bin/env bash
# Updates an app from its newest GitHub release. The same file in FrameAwake,
# FrameFX and FrameHands. Prints one JSON object on stdout.
#
#   update.sh --repo OWNER/NAME --current VERSION --asset NAME.tar.gz --dir NAME --mode check
#   update.sh ... --mode install [--stop PROCESS] [--restart EXE]
#
# `check` compares the newest release (vX.Y.Z) with the running version.
# `install` downloads the release package and its .sha256, checks the package
# against it, and runs the package's install.sh. That puts the new version next
# to the old one and keeps the old one for a rollback; nothing is rebuilt on the
# headset. --stop closes the running window first (SIGTERM, so it shuts down
# cleanly) and --restart opens it again afterwards. The temporary folder is
# deleted in every case.
set -uo pipefail

repo="" current="" asset="" dir="" mode="check" stop="" restart=""
while [ $# -gt 0 ]; do
  case "$1" in
    --repo) repo="$2"; shift 2 ;;
    --current) current="$2"; shift 2 ;;
    --asset) asset="$2"; shift 2 ;;
    --dir) dir="$2"; shift 2 ;;
    --mode) mode="$2"; shift 2 ;;
    --stop) stop="$2"; shift 2 ;;
    --restart) restart="$2"; shift 2 ;;
    *) shift ;;
  esac
done

esc() { printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g' | tr -d '\n\r'; }
out() {  # ok available latest error
  printf '{"ok":%s,"current":"%s","latest":"%s","available":%s,"error":"%s"}\n' \
    "$1" "$(esc "$current")" "$(esc "$3")" "$2" "$(esc "$4")"
}
fail() { out false false "" "$1"; exit 1; }

[ -n "$repo" ] || fail "This build does not know its repository"
command -v curl >/dev/null || fail "curl is not installed"

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
# The newest release's tag, from where github.com/OWNER/NAME/releases/latest
# redirects (.../releases/tag/vX.Y.Z). Not the REST API: it allows only 60
# requests an hour for every device behind the same home address, and then
# fails with 403. The API is only the fallback.
latest=""
url="$(curl -fsSL --max-time 30 -o /dev/null -w '%{url_effective}' \
        "https://github.com/$repo/releases/latest" 2>"$tmp/err")"
rc=$?
case "$url" in */releases/tag/*) latest="${url##*/releases/tag/}" ;; esac
if [ -z "$latest" ] && [ $rc -eq 0 ]; then
  fail "$repo has no releases yet"
fi
if [ -z "$latest" ] && grep -q 'error: 404' "$tmp/err"; then
  fail "No releases to update from: $repo is private or has none (update with Install.bat)"
fi
if [ -z "$latest" ]; then
  if curl -fsSL --max-time 30 -H "Accept: application/vnd.github+json" \
        "https://api.github.com/repos/$repo/releases/latest" -o "$tmp/release.json" 2>>"$tmp/err"; then
    latest="$(sed -n 's/.*"tag_name"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$tmp/release.json" | head -n 1)"
  fi
  [ -n "$latest" ] || fail "Cannot reach GitHub releases of $repo: $(tail -n 1 "$tmp/err")"
fi

# Newer when the release version sorts after the running one.
cur="${current#v}" new="${latest#v}"
available=false
if [ "$cur" != "$new" ] && [ "$(printf '%s\n%s\n' "$cur" "$new" | sort -V | tail -n 1)" = "$new" ]; then
  available=true
fi

if [ "$mode" = "check" ]; then
  out true "$available" "$latest" ""
  exit 0
fi

base="https://github.com/$repo/releases/download/$latest"
curl -fsSL --max-time 300 "$base/$asset" -o "$tmp/$asset" || fail "Cannot download $asset from release $latest"
curl -fsSL --max-time 30 "$base/$asset.sha256" -o "$tmp/$asset.sha256" \
  || fail "Release $latest has no $asset.sha256 to check the download against"
( cd "$tmp" && sha256sum -c --status "$asset.sha256" ) || fail "The download of $asset is damaged (checksum mismatch)"
mkdir "$tmp/pkg"
tar -xzf "$tmp/$asset" -C "$tmp/pkg" || fail "Cannot unpack $asset"
[ -f "$tmp/pkg/$dir/install.sh" ] || fail "The package has no install.sh"
if [ -n "$stop" ]; then
  pkill -TERM -x "$stop" 2>/dev/null || true
  for _ in $(seq 1 50); do pgrep -x "$stop" >/dev/null || break; sleep 0.1; done
fi
if ! bash "$tmp/pkg/$dir/install.sh" >"$tmp/install.log" 2>&1; then
  fail "install.sh failed: $(tail -n 1 "$tmp/install.log")"
fi
# Open the window again, unless the app's autostart service (restarted by
# install.sh) is already running it: a second window would close the first.
if [ -n "$restart" ] && [ -x "$restart" ]; then
  for _ in $(seq 1 30); do [ -n "$stop" ] && pgrep -x "$stop" >/dev/null && break; sleep 0.1; done
  if [ -z "$stop" ] || ! pgrep -x "$stop" >/dev/null; then
    setsid "$restart" >/dev/null 2>&1 < /dev/null &
  fi
fi
current="$latest"
out true false "$latest" ""
