#!/bin/bash
# rb3-xenon web build: rb3-app compiled to wasm, deployed as release/ + debug/.
#
# Modelled on ../rb3's scripts/web/build.sh (the Wii decomp's web build), with
# one difference: rb3-xenon's release and debug differ ONLY at link time
# (RB3X_WEB_RELEASE in native/CMakeLists.txt: -g0 --profiling-funcs,
# -sASSERTIONS=0, -sSTACK_OVERFLOW_CHECK=0; both compile -O3), so both come out
# of ONE emcc build dir (native/build-web): the objects are compiled once and
# the script relinks with the flag flipped. Two build dirs would compile the
# ~900 TUs twice for nothing.
#
#   native/web/build/release/rb3-app.{js,wasm}{,.br,.gz}  served cached/immutable
#   native/web/build/debug/rb3-app.{js,wasm}{,.gz}        served no-store
#   native/web/build/{index.html,audio-worklet.js}
#
# The deploy dir is what a host would serve under a sub-path beside the Wii
# build (e.g. rb3's native/web/build/xenon/); the GAME DATA is not in it --
# /data/<mount>/... and /api/manifest come from a server with the disc (see
# native/web/server.py, loopback-only by design). Nothing here deploys anywhere.
#
# Usage:
#   scripts/web/build.sh              # release + debug (default)
#   scripts/web/build.sh --release    # release only
#   scripts/web/build.sh --debug      # debug only
#   scripts/web/build.sh --reconfigure
# Env: JOBS (default min(4, nproc)), NICE (default 19), MILO_ENGINE_PATH_OVERRIDE.
set -euo pipefail
NATIVE_DIR="$(cd "$(dirname "$0")/../../native" && pwd)"
REPO_ROOT="$(cd "$NATIVE_DIR/.." && pwd)"
DEPLOY_DIR="$NATIVE_DIR/web/build"
BDIR="$NATIVE_DIR/build-web"

BUILD_DEBUG=1
BUILD_RELEASE=1
FORCE_RECONFIGURE=0
while [ $# -gt 0 ]; do
    case "$1" in
        --release)     BUILD_DEBUG=0; BUILD_RELEASE=1 ;;
        --debug)       BUILD_DEBUG=1; BUILD_RELEASE=0 ;;
        --both|--all)  BUILD_DEBUG=1; BUILD_RELEASE=1 ;;
        --reconfigure) FORCE_RECONFIGURE=1 ;;
        -h|--help)     sed -n '2,27p' "$0"; exit 0 ;;
        *) echo "Unknown option: $1" >&2; exit 1 ;;
    esac
    shift
done

if ! command -v emcc >/dev/null 2>&1; then
    EMSDK_DIR="${EMSDK:-$HOME/emsdk}"
    if [ -f "$EMSDK_DIR/emsdk_env.sh" ]; then
        set +u
        # shellcheck disable=SC1091
        source "$EMSDK_DIR/emsdk_env.sh" >/dev/null 2>&1 || true
        set -u
    fi
fi
command -v emcc >/dev/null 2>&1 || { echo "ERROR: emcc not found (emsdk under \${EMSDK:-\$HOME/emsdk})" >&2; exit 1; }

MILO_ENGINE_PATH=""
for candidate in "${MILO_ENGINE_PATH_OVERRIDE:-/nonexistent}" "$REPO_ROOT/../milo-native-engine" \
                 "$(git -C "$REPO_ROOT" rev-parse --path-format=absolute --git-common-dir 2>/dev/null)/../../milo-native-engine"; do
    if [ -e "$candidate/.git" ]; then MILO_ENGINE_PATH="$(cd "$candidate" && pwd)"; break; fi
done
[ -n "$MILO_ENGINE_PATH" ] || { echo "ERROR: milo-native-engine not found (set MILO_ENGINE_PATH_OVERRIDE)" >&2; exit 1; }

NPROC="$(nproc 2>/dev/null || echo 4)"
JOBS="${JOBS:-$(( NPROC < 4 ? NPROC : 4 ))}"
NICE="${NICE:-19}"
export EMCC_CORES="$JOBS" BINARYEN_CORES="$JOBS"

build_one() {
    local mode="$1" flag ddir
    [ "$mode" = release ] && flag=ON || flag=OFF
    ddir="$DEPLOY_DIR/$mode"
    mkdir -p "$ddir"
    local cached
    cached="$(grep -E '^RB3X_WEB_RELEASE:BOOL=' "$BDIR/CMakeCache.txt" 2>/dev/null | cut -d= -f2 || true)"
    if [ ! -f "$BDIR/CMakeCache.txt" ] || [ "$FORCE_RECONFIGURE" = 1 ] || [ "$cached" != "$flag" ]; then
        echo "==> [$mode] configuring (RB3X_WEB_RELEASE=$flag)"
        emcmake cmake -S "$NATIVE_DIR" -B "$BDIR" -DCMAKE_BUILD_TYPE=Release \
            -DMILO_ENGINE_PATH="$MILO_ENGINE_PATH" -DRB3X_WEB_RELEASE="$flag" >/dev/null
        rm -f "$BDIR/rb3-app.wasm" "$BDIR/rb3-app.js" # relink with the flipped flags
    fi
    echo "==> [$mode] building rb3-app (-j$JOBS, nice $NICE)"
    nice -n "$NICE" cmake --build "$BDIR" -- -j"$JOBS" rb3-app
    cp "$BDIR/rb3-app.js" "$BDIR/rb3-app.wasm" "$ddir/"
    local f
    for f in rb3-app.wasm rb3-app.js; do
        if [ "$mode" = release ] && command -v brotli >/dev/null 2>&1; then
            nice -n "$NICE" brotli -q 11 -f -k -o "$ddir/$f.br" "$ddir/$f"
        fi
        nice -n "$NICE" gzip -9 -k -f "$ddir/$f"
    done
}

[ "$BUILD_RELEASE" = 1 ] && build_one release
[ "$BUILD_DEBUG" = 1 ] && build_one debug

cp "$NATIVE_DIR/web/index.html" "$NATIVE_DIR/web/guitar-webusb.js" "$DEPLOY_DIR/" # rb3x_pre.js is linked into rb3-app.js (--pre-js)
cp "$BDIR/audio-worklet.js" "$DEPLOY_DIR/"
echo
echo "Deployed to $DEPLOY_DIR"
( cd "$DEPLOY_DIR" && ls -l release/rb3-app.* debug/rb3-app.* 2>/dev/null | awk '{printf "  %-28s %s\n", $NF, $5}' )
echo
echo "  Serve (loopback only): python3 native/web/server.py --port 8463 --build native/web/build/release"
