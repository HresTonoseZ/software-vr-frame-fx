#!/usr/bin/env bash
# Updates an app from its newest GitHub release. Shared by FrameFX and
# FrameAwake. Prints one JSON object on stdout.
#
#   update.sh --repo OWNER/NAME --current VERSION --asset NAME.tar.gz --dir NAME --mode check
#   update.sh ... --mode install [--stop PROCESS] [--restart EXE]
#
# `check` compares the newest release (vX.Y.Z) with the running version.
# `install` also downloads the release package and runs its install.sh;
# --stop closes the running window first (SIGTERM, so it shuts down cleanly)
# and --restart opens it again afterwards.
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
if ! curl -fsSL --max-time 30 -H "Accept: application/vnd.github+json" \
      "https://api.github.com/repos/$repo/releases/latest" -o "$tmp/release.json" 2>"$tmp/err"; then
  fail "Cannot reach GitHub releases of $repo: $(tail -n 1 "$tmp/err")"
fi
latest="$(sed -n 's/.*"tag_name"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$tmp/release.json" | head -n 1)"
[ -n "$latest" ] || fail "$repo has no releases yet"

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

curl -fsSL --max-time 300 "https://github.com/$repo/releases/download/$latest/$asset" -o "$tmp/pkg.tar.gz" \
  || fail "Cannot download $asset from release $latest"
tar -xzf "$tmp/pkg.tar.gz" -C "$tmp" || fail "Cannot unpack $asset"
[ -f "$tmp/$dir/install.sh" ] || fail "The package has no install.sh"
if [ -n "$stop" ]; then
  pkill -TERM -x "$stop" 2>/dev/null || true
  for _ in $(seq 1 50); do pgrep -x "$stop" >/dev/null || break; sleep 0.1; done
fi
if ! bash "$tmp/$dir/install.sh" >"$tmp/install.log" 2>&1; then
  fail "install.sh failed: $(tail -n 1 "$tmp/install.log")"
fi
if [ -n "$restart" ] && [ -x "$restart" ]; then
  setsid "$restart" >/dev/null 2>&1 < /dev/null &
fi
current="$latest"
out true false "$latest" ""
