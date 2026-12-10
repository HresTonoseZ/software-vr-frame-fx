#!/usr/bin/env bash
# Updates an app from the `builds` branch of its GitHub repository.
# Shared by FrameFX and FrameAwake. Prints one JSON object on stdout.
#
#   update.sh --repo OWNER/NAME --current SHA --asset NAME.tar.gz --dir NAME --mode check
#   update.sh ... --mode install [--stop PROCESS] [--restart EXE]
#
# `check` compares the source commit of the newest build (COMMIT file on the
# builds branch) with the running build. `install` also unpacks the package and
# runs its install.sh; --stop closes the running window first (SIGTERM, so it
# shuts down cleanly) and --restart opens it again afterwards.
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
command -v git >/dev/null || fail "git is not installed"

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
if ! GIT_TERMINAL_PROMPT=0 timeout 60 git clone -q --depth 1 --branch builds \
      "https://github.com/$repo.git" "$tmp/builds" >/dev/null 2>"$tmp/err"; then
  if grep -qiE "could not read Username|Authentication|403|not found" "$tmp/err"; then
    fail "No access to github.com/$repo: the repository is private (sign in with git on the headset or make it public)"
  fi
  fail "Cannot reach GitHub: $(tail -n 1 "$tmp/err")"
fi
latest="$(tr -d ' \n\r' < "$tmp/builds/COMMIT" 2>/dev/null)"
[ -n "$latest" ] && [ -f "$tmp/builds/$asset" ] || fail "The builds branch has no $asset"

available=false
[ "$latest" != "$current" ] && available=true

if [ "$mode" = "check" ]; then
  out true "$available" "$latest" ""
  exit 0
fi

tar -xzf "$tmp/builds/$asset" -C "$tmp" || fail "Cannot unpack $asset"
[ -x "$tmp/$dir/install.sh" ] || [ -f "$tmp/$dir/install.sh" ] || fail "The package has no install.sh"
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
