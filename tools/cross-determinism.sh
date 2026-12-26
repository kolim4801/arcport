#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Cross-arch determinism gate (B-041 arm64 leg, B-118, B-119, D-025/D-026).
#
# Mode trace (B-118): the scripted co-op demo `--trace` CSV must be
# byte-identical between the host x86_64 build and the aarch64 cross build.
# The trace is integer-only, fixed-format and pointer/float-free (B-041), so it
# is expected bit-identical; the real-board round (docs/perf/vim1s-*.md, scene
# hash x86_64 == A35) remains the hardware authority.
#
# Mode realmap (B-119): the B-105 real-map `--input-script` replay over the
# tests/synthetic_install.h fixture (dumped once by the synth_dump binary) must
# produce byte-identical `[stats]` lines (replay stats are runtime-free, the
# B-114 contract) AND byte-identical `--screenshot-internal` PNGs (the internal
# PNG writer is self-contained: stored-deflate blocks + own CRC/Adler, so no
# host-zlib drift). Covers realmap_ctl (click/drag/scroll), A* click-to-move,
# the wandering walk window, wall slides and the B-116 P2 overlay cross-arch.
#
# When no Lima arm64 VM is available (B-022), the arm64 binary runs under
# qemu-aarch64 (dynamic ci builds via the aarch64 sysroot, static deploy builds
# from tools/vim1s-cross-build.sh without it).
# Skips cleanly (exit 0) when qemu-aarch64, a binary or (realmap mode) the
# synth_dump fixture dumper is unavailable — never fails ci-local for a missing
# emulator. A real divergence FAILS exit 1 (D-026 broken).
set -eu
cd "$(dirname "$0")/.."

usage() {
  echo "usage: tools/cross-determinism.sh <x86-arcport> <arm64-arcport>" >&2
  echo "       [--mode trace|realmap] [--synth synth-dump-bin] [--qemu PATH] [--sysroot DIR] [--frames N]" >&2
  exit 2
}

X86=""
ARM=""
QEMU=""
SYSROOT_ARG=""
FRAMES=120
MODE=trace
SYNTH=""
while [ $# -gt 0 ]; do
  case "$1" in
    --mode)    [ $# -ge 2 ] || usage; MODE="$2"; shift 2 ;;
    --synth)   [ $# -ge 2 ] || usage; SYNTH="$2"; shift 2 ;;
    --qemu)    [ $# -ge 2 ] || usage; QEMU="$2"; shift 2 ;;
    --sysroot) [ $# -ge 2 ] || usage; SYSROOT_ARG="$2"; shift 2 ;;
    --frames)  [ $# -ge 2 ] || usage; FRAMES="$2"; shift 2 ;;
    -h|--help) usage ;;
    --*) usage ;;
    *) if [ -z "$X86" ]; then X86="$1"; elif [ -z "$ARM" ]; then ARM="$1"; else usage; fi; shift ;;
  esac
done
if [ -z "$X86" ] || [ -z "$ARM" ]; then usage; fi
case "$FRAMES" in ''|*[!0-9]*) usage ;; esac
[ "$FRAMES" -ge 1 ] || usage
case "$MODE" in trace|realmap) ;; *) usage ;; esac

[ -x "$X86" ] || { echo "skip: x86 binary not executable ($X86)"; exit 0; }
[ -x "$ARM" ] || { echo "skip: arm64 binary not executable ($ARM)"; exit 0; }

if [ -z "$QEMU" ]; then
  if command -v qemu-aarch64 >/dev/null 2>&1; then
    QEMU="qemu-aarch64"
  else
    echo "skip: qemu-aarch64 not installed (arm64 trace leg runs in the Lima arm64 VM, B-022)"
    exit 0
  fi
fi
command -v "$QEMU" >/dev/null 2>&1 || { echo "skip: qemu emulator not found: $QEMU"; exit 0; }

SCRATCH="$(mktemp -d "${TMPDIR:-/tmp}/arcport-cross-det.XXXXXX")" || { echo "skip: mktemp failed"; exit 0; }
trap 'rm -rf "$SCRATCH"' EXIT INT TERM

# The arm64 binary may be dynamically linked against the cross sysroot (ci
# preset) or fully static (deploy preset). Probe once; prefer the explicit
# --sysroot, then no loader override, then the default cross sysroot.
ARM_L=""
if [ -n "$SYSROOT_ARG" ]; then
  ARM_L="$SYSROOT_ARG"
elif "$QEMU" "$ARM" --version >/dev/null 2>&1; then
  ARM_L=""
elif [ -d /usr/aarch64-linux-gnu ] && "$QEMU" -L /usr/aarch64-linux-gnu "$ARM" --version >/dev/null 2>&1; then
  ARM_L="/usr/aarch64-linux-gnu"
else
  echo "skip: arm64 binary does not run under $QEMU (no working loader/sysroot)"
  exit 0
fi

run_arm() {
  if [ -n "$ARM_L" ]; then
    "$QEMU" -L "$ARM_L" "$ARM" "$@"
  else
    "$QEMU" "$ARM" "$@"
  fi
}

# One B-105 replay case (B-119): run the same --input-script on the shared
# synthetic install with both arches, then require the runtime-free [stats]
# lines and the internal PNG to be byte-identical. Fails (exit 1) on the first
# divergence or on a run that produced no [stats] line at all.
replay_case() {
  tag="$1"; midx="$2"; nfr="$3"; script="$4"
  if ! "$X86" --data "$DATA" --map-index "$midx" --coop \
      --input-script "$script" --frames "$nfr" \
      --screenshot-internal "$SCRATCH/${tag}_x86.png" --stats \
      > "$SCRATCH/${tag}_x86.out" 2>&1; then
    echo "FAIL: realmap replay '$tag' x86_64 run failed:" >&2
    cat "$SCRATCH/${tag}_x86.out" >&2
    exit 1
  fi
  if ! run_arm --data "$DATA" --map-index "$midx" --coop \
      --input-script "$script" --frames "$nfr" \
      --screenshot-internal "$SCRATCH/${tag}_arm64.png" --stats \
      > "$SCRATCH/${tag}_arm64.out" 2>&1; then
    echo "FAIL: realmap replay '$tag' aarch64 run failed:" >&2
    cat "$SCRATCH/${tag}_arm64.out" >&2
    exit 1
  fi
  grep '^\[stats\]' "$SCRATCH/${tag}_x86.out" > "$SCRATCH/${tag}_x86.stats"
  grep '^\[stats\]' "$SCRATCH/${tag}_arm64.out" > "$SCRATCH/${tag}_arm64.stats"
  if [ ! -s "$SCRATCH/${tag}_x86.stats" ] || [ ! -s "$SCRATCH/${tag}_arm64.stats" ]; then
    echo "FAIL: realmap replay '$tag' produced no [stats] line" >&2
    exit 1
  fi
  if ! cmp -s "$SCRATCH/${tag}_x86.stats" "$SCRATCH/${tag}_arm64.stats"; then
    echo "FAIL: realmap replay '$tag' [stats] differ between x86_64 and aarch64 (D-026 broken)" >&2
    echo "x86_64:  $(cat "$SCRATCH/${tag}_x86.stats")" >&2
    echo "aarch64: $(cat "$SCRATCH/${tag}_arm64.stats")" >&2
    exit 1
  fi
  if ! cmp -s "$SCRATCH/${tag}_x86.png" "$SCRATCH/${tag}_arm64.png"; then
    echo "FAIL: realmap replay '$tag' screenshot PNG differs between x86_64 and aarch64" >&2
    echo "x86_64:  $(wc -c < "$SCRATCH/${tag}_x86.png") bytes, aarch64: $(wc -c < "$SCRATCH/${tag}_arm64.png") bytes" >&2
    exit 1
  fi
  echo "  $tag: [stats] + PNG byte-identical ($(wc -c < "$SCRATCH/${tag}_x86.png") B PNG)"
}

if [ "$MODE" = trace ]; then
  echo "== cross-arch determinism (B-041/B-118): --coop --trace, $FRAMES frames, x86_64 vs aarch64 ($QEMU) =="
  "$X86" --coop --trace "$SCRATCH/x86.csv" --frames "$FRAMES"
  run_arm --coop --trace "$SCRATCH/arm64.csv" --frames "$FRAMES"

  if cmp -s "$SCRATCH/x86.csv" "$SCRATCH/arm64.csv"; then
    LINES="$(wc -l < "$SCRATCH/x86.csv")"
    BYTES="$(wc -c < "$SCRATCH/x86.csv")"
    echo "cross-arch determinism: OK ($LINES trace lines / $BYTES bytes byte-identical x86_64 == aarch64)"
  else
    echo "FAIL: co-op trace differs between x86_64 and aarch64 (D-026 broken)" >&2
    echo "x86_64 lines: $(wc -l < "$SCRATCH/x86.csv"), aarch64 lines: $(wc -l < "$SCRATCH/arm64.csv")" >&2
    exit 1
  fi
  exit 0
fi

# --mode realmap (B-119): fixture from the shared ctest builder.
if [ -z "$SYNTH" ]; then
  echo "skip: --mode realmap needs the synth_dump fixture binary (--synth PATH)"
  exit 0
fi
if [ ! -x "$SYNTH" ]; then
  echo "skip: synth_dump binary not executable ($SYNTH)"
  exit 0
fi

DATA="$SCRATCH/synth"
if ! "$SYNTH" "$DATA" > "$SCRATCH/synth.out" 2>&1; then
  echo "FAIL: synthetic install fixture build failed" >&2
  cat "$SCRATCH/synth.out" >&2
  exit 1
fi

echo "== cross-arch determinism (B-119): --input-script real-map replay over the synthetic install, x86_64 vs aarch64 ($QEMU) =="

# Case 1 realmap_ctl: mouse move + key walk + click-to-move on the open map
# (clicks=1, walk-window follow, straight A* walk to the clicked tile).
cat > "$SCRATCH/ctl.script" <<'EOF'
0 mouse_move 480 300
16 key_down d
48 key_up d
64 mouse_down left 400 340
80 mouse_up left 400 340
EOF
replay_case ctl 0 12 "$SCRATCH/ctl.script"

# Case 2 A*/walkwin/wall-slide: map2 has a blocked-mask wall at x=34, y=28..36;
# the click targets the wall tile (blocked-step + ring clamp), the held key
# walks into the wall column (slide/blocked intents).
cat > "$SCRATCH/blocked.script" <<'EOF'
0 mouse_down left 400 340
10 mouse_up left 400 340
40 key_down d
400 key_up d
EOF
replay_case blocked 2 30 "$SCRATCH/blocked.script"

# Case 3 P2 overlay (B-114/B-116): right-stick aim + A confirm orders the
# companion; the final frame carries the aim reticle + target bracket, so the
# PNG itself is part of the replay contract.
cat > "$SCRATCH/p2pad.script" <<'EOF'
0 pad_axis 1 rx 32767
48 pad_axis 1 rx 0
64 pad_button 1 a 1
80 pad_button 1 a 0
EOF
replay_case p2pad 0 12 "$SCRATCH/p2pad.script"

echo "cross-arch determinism (realmap): OK (3 replays: [stats] + PNG byte-identical x86_64 == aarch64)"
