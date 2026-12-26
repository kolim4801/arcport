#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# B-113: reproduce the VIM1S "Path C" cross-static build (2026-11-08 round,
# docs/perf/vim1s-20261108.md §1) as one repo tool. See docs/VIM1S-TESTING.md.
#
# What it does (all on the x86_64 host; nothing is written inside the repo):
#   1. fetch + sha256-verify the pinned SDL2 release tarball,
#   2. build a STATIC aarch64 SDL2 with ONLY dummy video/audio drivers
#      (no X11/Wayland/KMSDRM/Vulkan/ALSA/Pulse/PipeWire/JACK deps) into a
#      scratch install prefix,
#   3. cross-compile arcport (+ arcport-glinfo, coop-bench, perf-check) as a
#      Release build (-O3, -mcpu=cortex-a35) linked FULLY STATIC (-static) —
#      the board's Buildroot musl userland has no glibc loader, so static
#      linking is required (docs/VIM1S-TESTING.md §5 device reality),
#   4. strip the binaries (keeping .dbg copies) and run the B-047
#      binary-size + dependency gate on the stripped arcport ELF,
#   5. smoke-run the static ELF under qemu-aarch64 (dummy video, --frames).
#
# Scratch lives on real disk (default ${TMPDIR:-/tmp}; /tmp is a RAM tmpfs —
# never used). Re-runs reuse the SDL prefix and the arcport build dir;
# --fresh wipes the scratch dir for a clean-room rebuild.
set -eu

# Pinned upstream release (bump = edit both, keep the hash pinned: the tool
# must never build from an unpinned/moving source).
SDL_VERSION=2.32.10
SDL_SHA256=5f5993c530f084535c65a6879e9b26ad441169b3e25d789d83287040a9ca5165
SDL_URL="https://github.com/libsdl-org/SDL/releases/download/release-${SDL_VERSION}/SDL2-${SDL_VERSION}.tar.gz"

SCRATCH=${TMPDIR:-/tmp}/vim1s-cross
JOBS=$(nproc 2>/dev/null || echo 4)
SMOKE_FRAMES=120
FRESH=0

usage() {
  cat <<EOF
Usage: $0 [--scratch DIR] [--jobs N] [--fresh] [--smoke-frames N]

  Reproduces the VIM1S "Path C" cross-static round (B-113): pinned static
  dummy-driver SDL2 for aarch64 + fully static (-static, -mcpu=cortex-a35)
  arcport Release build, B-047 size gate, qemu-aarch64 smoke run.

  --scratch DIR    scratch dir for tarball/SDL/arcport build (default:
                   ${TMPDIR:-/tmp}/vim1s-cross; must be real disk, not /tmp)
  --jobs N         parallel build jobs (default: nproc)
  --fresh          wipe the scratch dir first (full SDL + arcport rebuild)
  --smoke-frames N qemu smoke frames (default: 120; 0 skips the smoke run)

Needs: aarch64-linux-gnu-gcc (+ cross glibc libc.a), zlib1g-dev:arm64
(arm64 libz.a), cmake, ninja, curl; qemu-aarch64 for the smoke run.
The tarball fetch tries direct, then \$HTTPS_PROXY, then a local WARP proxy
(\$VIM1S_PROXY, default http://127.0.0.1:40001) — github.com is IPv4-only.
EOF
}

while [ $# -gt 0 ]; do
  case "$1" in
    --scratch) shift; SCRATCH="${1:?--scratch needs a dir}" ;;
    --jobs) shift; JOBS="${1:?--jobs needs a number}" ;;
    --fresh) FRESH=1 ;;
    --smoke-frames) shift; SMOKE_FRAMES="${1:?--smoke-frames needs a number}" ;;
    -h|--help) usage; exit 0 ;;
    *) echo "unknown arg: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

case "$SCRATCH" in
  /tmp|/tmp/*)
    echo "refusing: --scratch '$SCRATCH' is under /tmp (RAM tmpfs; use real disk, e.g. ${TMPDIR:-/tmp})." >&2
    exit 2 ;;
esac
case "$JOBS" in ''|*[!0-9]*) echo "error: --jobs must be a positive integer." >&2; exit 2 ;; esac
case "$SMOKE_FRAMES" in ''|*[!0-9]*) echo "error: --smoke-frames must be a number." >&2; exit 2 ;; esac

REPO=$(cd "$(dirname "$0")/.." && pwd)
TOOLCHAIN="$REPO/cmake/toolchain-aarch64-linux-gnu.cmake"
DL="$SCRATCH/dl"
SRC="$SCRATCH/src/SDL2-$SDL_VERSION"
SDL_BUILD="$SCRATCH/build-sdl"
PREFIX="$SCRATCH/prefix"
BUILD="$SCRATCH/build-arcport"
TARBALL="$DL/SDL2-$SDL_VERSION.tar.gz"

fail() { echo "vim1s-cross-build: FAIL: $*" >&2; exit 1; }

# --- prerequisites ------------------------------------------------------------
for c in aarch64-linux-gnu-gcc cmake ninja curl sha256sum; do
  command -v "$c" >/dev/null 2>&1 || fail "missing tool: $c"
done
[ -f "$TOOLCHAIN" ] || fail "repo toolchain file not found: $TOOLCHAIN"
[ -f /usr/aarch64-linux-gnu/lib/libc.a ] || \
  fail "no cross glibc libc.a (install gcc-aarch64-linux-gnu)"
# The repo toolchain sets FIND_ROOT_PATH_{LIBRARY,INCLUDE} ONLY on
# /usr/aarch64-linux-gnu, which hides the Debian multiarch arm64 zlib in
# /usr/lib/aarch64-linux-gnu — pass it as explicit cache vars (the standard
# cross-compile workaround, and what the original Path C round did).
ZLIB_LIB=
for z in /usr/lib/aarch64-linux-gnu/libz.a /usr/aarch64-linux-gnu/lib/libz.a; do
  if [ -f "$z" ]; then ZLIB_LIB=$z; break; fi
done
ZLIB_INC=
for h in /usr/include/zlib.h /usr/aarch64-linux-gnu/include/zlib.h; do
  if [ -f "$h" ]; then ZLIB_INC=$(dirname "$h"); break; fi
done
if [ -z "$ZLIB_LIB" ] || [ -z "$ZLIB_INC" ]; then
  fail "no arm64 static zlib (install zlib1g-dev:arm64 with multiarch)"
fi
echo "zlib (arm64): lib=$ZLIB_LIB include=$ZLIB_INC"

if [ "$FRESH" -eq 1 ]; then
  echo "== --fresh: wiping $SCRATCH =="
  rm -rf "$SCRATCH"
fi
mkdir -p "$DL" "$SCRATCH/src"

# --- 1. fetch + verify the pinned SDL2 tarball --------------------------------
fetch_tarball() {
  if curl -fSL --retry 2 -o "$TARBALL.part" "$SDL_URL"; then
    :
  elif curl -fSL --retry 2 -o "$TARBALL.part" \
       -x "${VIM1S_PROXY:-http://127.0.0.1:40001}" "$SDL_URL"; then
    echo "(fetched via local WARP proxy: github.com is IPv4-only)"
  else
    rm -f "$TARBALL.part"
    fail "could not fetch $SDL_URL (set HTTPS_PROXY or VIM1S_PROXY)"
  fi
  mv "$TARBALL.part" "$TARBALL"
}
if [ ! -f "$TARBALL" ]; then
  echo "== fetching SDL2 $SDL_VERSION =="
  fetch_tarball
fi
echo "== verifying SDL2 $SDL_VERSION sha256 =="
got=$(sha256sum "$TARBALL" | cut -d' ' -f1)
[ "$got" = "$SDL_SHA256" ] || fail "sha256 mismatch for $TARBALL (got $got)"
echo "sha256 OK: $got"
[ -d "$SRC" ] || tar -xzf "$TARBALL" -C "$SCRATCH/src"
[ -f "$SRC/CMakeLists.txt" ] || fail "SDL2 source tree incomplete: $SRC"

# --- 2. static dummy-driver SDL2 for aarch64 -----------------------------------
# Exactly the Path C configuration (docs/perf/vim1s-20261108.md §1): video and
# audio stay ON so the dummy drivers register (headless --frames runs), every
# platform/backend that would drag in a shared dep is OFF.
if [ -f "$PREFIX/lib/libSDL2.a" ]; then
  echo "== reusing static SDL2 prefix: $PREFIX =="
else
  echo "== building static aarch64 SDL2 $SDL_VERSION (dummy video/audio only) =="
  cmake -S "$SRC" -B "$SDL_BUILD" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" \
    -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
    -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_STATIC_PIC=OFF -DSDL_TEST=OFF \
    -DSDL_LIBSAMPLERATE=OFF \
    -DSDL_VIDEO=ON -DSDL_X11=OFF -DSDL_WAYLAND=OFF -DSDL_KMSDRM=OFF \
    -DSDL_VULKAN=OFF -DSDL_OPENGL=OFF -DSDL_OPENGLES=OFF -DSDL_COCOA=OFF \
    -DSDL_AUDIO=ON -DSDL_ALSA=OFF -DSDL_PULSEAUDIO=OFF \
    -DSDL_PIPEWIRE=OFF -DSDL_JACK=OFF -DSDL_SNDIO=OFF -DSDL_NAS=OFF \
    -DSDL_RENDER=ON -DSDL_RENDER_D3D=OFF -DSDL_RENDER_METAL=OFF \
    -DSDL_HIDAPI=OFF -DSDL_DBUS=OFF -DSDL_IBUS=OFF -DSDL_UDEV=OFF \
    -DSDL_CLOCK_GETTIME=ON -DSDL_RPATH=ON
  cmake --build "$SDL_BUILD" -j "$JOBS"
  cmake --install "$SDL_BUILD"
  [ -f "$PREFIX/lib/libSDL2.a" ] || fail "SDL2 install produced no libSDL2.a"
fi

# --- 3. cross-static arcport build ---------------------------------------------
# Repo cross toolchain with the SDL prefix appended to CMAKE_FIND_ROOT_PATH
# (find_package(SDL2 CONFIG) must resolve in the scratch prefix, exactly like
# the ad-hoc toolchain-sdl.cmake of the original round).
cat > "$SCRATCH/toolchain-sdl.cmake" <<EOF
# Generated by tools/vim1s-cross-build.sh (B-113) — do not edit.
# Repo aarch64 toolchain + the static SDL2 prefix for find_package(SDL2).
include("$TOOLCHAIN")
list(APPEND CMAKE_FIND_ROOT_PATH "$PREFIX")
EOF

echo "== configuring arcport (Release, -mcpu=cortex-a35, -static) =="
cmake -S "$REPO" -B "$BUILD" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$SCRATCH/toolchain-sdl.cmake" \
  -DCMAKE_C_FLAGS="-mcpu=cortex-a35" \
  -DCMAKE_EXE_LINKER_FLAGS="-static" \
  -DARCPORT_WITH_SDL=ON \
  -DARCPORT_WERROR=ON \
  -DZLIB_LIBRARY="$ZLIB_LIB" -DZLIB_INCLUDE_DIR="$ZLIB_INC"
# Build only the deploy targets (like the original round): the aarch64 test
# binaries cannot run on the host anyway and are covered by the x86 ci gates.
cmake --build "$BUILD" -j "$JOBS" --target arcport arcport-glinfo coop-bench perf-check

# --- 4. strip (keep .dbg) + B-047 size/dep gate --------------------------------
for b in arcport arcport-glinfo coop-bench perf-check; do
  [ -f "$BUILD/$b" ] || fail "expected target missing: $BUILD/$b"
  cp "$BUILD/$b" "$BUILD/$b.dbg"
  aarch64-linux-gnu-strip --strip-unneeded "$BUILD/$b"
done
echo "== binaries (stripped; .dbg copies kept) =="
ls -l "$BUILD"/arcport "$BUILD"/arcport-glinfo "$BUILD"/coop-bench "$BUILD"/perf-check
file "$BUILD"/arcport || true
sh "$REPO/tools/size-gate.sh" "$BUILD/arcport" aarch64-linux-gnu-

# --- 5. qemu-aarch64 smoke run --------------------------------------------------
if [ "$SMOKE_FRAMES" -gt 0 ]; then
  if command -v qemu-aarch64 >/dev/null 2>&1; then
    echo "== qemu-aarch64 smoke run ($SMOKE_FRAMES frames, dummy video) =="
    qemu-aarch64 "$BUILD/arcport" --version
    qemu-aarch64 "$BUILD/arcport" --frames "$SMOKE_FRAMES" --stats-csv "$SCRATCH/smoke.csv"
    grep -Eq "^frames,${SMOKE_FRAMES}(\.[0-9]+)?," "$SCRATCH/smoke.csv" \
      || fail "smoke.csv does not report frames=$SMOKE_FRAMES"
    echo "smoke: OK ($SMOKE_FRAMES frames under qemu-aarch64)"
  else
    echo "skip: qemu-aarch64 not installed (smoke run)"
  fi
fi

echo
echo "vim1s-cross-build: OK"
echo "  binaries : $BUILD/{arcport,arcport-glinfo,coop-bench,perf-check}"
echo "  deploy   : scp -O $BUILD/arcport $BUILD/coop-bench $BUILD/perf-check \\"
echo "             vim1s:/root/arcport-deploy/   (board has no sftp; see docs/VIM1S-TESTING.md §1 Path C)"
