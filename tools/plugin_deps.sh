#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# The desktop plugin's dependencies (plugin/deps.lock), fetched into the project: .local/plugin-deps/<name>
# (or $TXP_DEPS_DIR). Each git dependency is a shallow checkout of the pinned commit, checked after the fetch; each
# zip is checked by its sha256 before it is unpacked (into its own empty folder). Run again: what is there and right
# is kept, anything else is fetched again. No network access happens in the CMake build itself. Every download is
# tried up to 5 times (a dropped connection or a server error is not a failure of the pins; a wrong commit or sha256
# fails at once).
#   tools/plugin_deps.sh            everything (the libraries and the test tools)
#   tools/plugin_deps.sh --libs     the libraries only (clap, clap-wrapper, the VST3 SDK, the AudioUnit SDK)
#   tools/plugin_deps.sh --tools    the test tools only
# The test tools come in this system's build (a name@os line in deps.lock); TXP_DEPS_OS=macos, linux or windows
# picks another system's, into <name>-<os> beside this system's (tools/plugin_linux.sh, plugin_win.sh run them).
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LOCK="$ROOT/plugin/deps.lock"
DEPS=${TXP_DEPS_DIR:-"$ROOT/.local/plugin-deps"}
LIBS_ONLY=0
TOOLS_ONLY=0
[ "${1:-}" = "--libs" ] && LIBS_ONLY=1
[ "${1:-}" = "--tools" ] && TOOLS_ONLY=1
os_of() {
    case "$1" in
        Darwin|macos) echo macos ;;
        Linux|linux) echo linux ;;
        MINGW*|MSYS*|CYGWIN*|windows) echo windows ;;
        *) echo unknown ;;
    esac
}
HOST_OS=$(os_of "$(uname -s)")
OS=$(os_of "${TXP_DEPS_OS:-$(uname -s)}")
SUFFIX=""
[ "$OS" = "$HOST_OS" ] || SUFFIX="-$OS"
sha256() { if command -v shasum >/dev/null 2>&1; then shasum -a 256 "$1"; else sha256sum "$1"; fi | cut -d' ' -f1; }
mkdir -p "$DEPS"
again() {   # COMMAND...: up to 5 tries, 5, 10, 20, 40 s apart (network only: what it fetched is checked after)
    n=1; w=5
    until "$@"; do
        [ $n -lt 5 ] || { echo "FAIL after $n tries: $*"; return 1; }
        echo "retry $n: $* (in $w s)"; sleep $w; n=$((n + 1)); w=$((w * 2))
    done
}

git_dep() {   # name url commit
    d="$DEPS/$1"
    if [ -d "$d/.git" ] && [ "$(git -C "$d" rev-parse HEAD 2>/dev/null)" = "$3" ]; then
        echo "ok    $1 $3"; return 0
    fi
    rm -rf "$d"
    git init -q "$d"
    git -C "$d" remote add origin "$2"
    again git -C "$d" fetch -q --depth 1 origin "$3"
    git -C "$d" -c advice.detachedHead=false checkout -q FETCH_HEAD
    got=$(git -C "$d" rev-parse HEAD)
    [ "$got" = "$3" ] || { echo "FAIL $1: got $got, pinned $3"; exit 1; }
    if [ "$1" = vst3sdk ]; then   # (the four parts clap-wrapper builds; the commits the tag records)
        again git -C "$d" submodule update -q --init --depth 1 base pluginterfaces public.sdk cmake
    fi
    echo "ok    $1 $3 (fetched)"
}

arc_dep() {   # kind name url sha256 (a zip, unpacked as it is; a .tar.gz inside it unpacked too)
    d="$DEPS/$2"
    if [ -f "$d/.sha256" ] && [ "$(cat "$d/.sha256")" = "$4" ]; then echo "ok    $2 $4"; return 0; fi
    rm -rf "$d" "$DEPS/_dl/$2"
    mkdir -p "$DEPS/_dl/$2" "$d"
    again curl -sSLf --connect-timeout 30 --max-time 600 -o "$DEPS/_dl/$2/a.$1" "$3"
    got=$(sha256 "$DEPS/_dl/$2/a.$1")
    [ "$got" = "$4" ] || { echo "FAIL $2: sha256 $got, pinned $4"; exit 1; }
    if command -v unzip >/dev/null 2>&1; then (cd "$d" && unzip -q "$DEPS/_dl/$2/a.zip")
    else (cd "$d" && cmake -E tar xf "$DEPS/_dl/$2/a.zip"); fi   # (the Windows runner's Git bash has no unzip)
    for t in "$d"/*.tar.gz; do if [ -f "$t" ]; then (cd "$d" && tar -xzf "$t" && rm -f "$t"); fi; done
    if [ "$HOST_OS" = macos ]; then xattr -dr com.apple.quarantine "$d" 2>/dev/null || true; fi
    echo "$4" > "$d/.sha256"
    rm -rf "$DEPS/_dl/$2"
    echo "ok    $2 $4 (fetched)"
}

grep -v '^#' "$LOCK" | while read -r kind name url _ref pin _lic; do
    [ -n "${kind:-}" ] || continue
    case $name in *@*) [ "${name#*@}" = "$OS" ] || continue; name=${name%@*}$SUFFIX ;; esac
    case $kind in
    git) [ $TOOLS_ONLY = 1 ] || git_dep "$name" "$url" "$pin" ;;
    zip) [ $LIBS_ONLY = 1 ] || arc_dep zip "$name" "$url" "$pin" ;;
    esac
done
