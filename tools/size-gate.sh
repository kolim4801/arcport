#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# B-047 binary-size + dependency gate (R11, perf-budget.md / D-033).
#
# Checks a built arcport ELF against two release gates:
#   1. stripped size <= target (default 8 MiB, perf-budget.md "Binary" row);
#   2. dynamic NEEDED libraries are all on the D-033 allow-list (SDL2, zlib,
#      libc/libm and the standard glibc/loader split) — a forbidden dep such
#      as FFmpeg/libpng/Qt fails the gate.
# Exits nonzero on a regression so ci-local.sh (D-020) fails.
#
# Usage: size-gate.sh <binary> [tool-prefix]
#   <binary>      path to the arcport ELF (e.g. build-ci/arcport)
#   [tool-prefix] cross binutils prefix (e.g. aarch64-linux-gnu-) for strip;
#                 readelf/objdump read any arch, so the host copy is fine.
# Env: SIZE_TARGET_BYTES overrides the size target.
set -eu

bin=${1:?usage: size-gate.sh <binary> [tool-prefix]}
prefix=${2:-}
target=${SIZE_TARGET_BYTES:-8388608}
case $target in
  ''|*[!0-9]*)
    echo "size-gate: FAIL invalid SIZE_TARGET_BYTES '$target' (need a positive integer)" >&2
    exit 1 ;;
  *[1-9]*) ;;
  *)
    echo "size-gate: FAIL invalid SIZE_TARGET_BYTES '$target' (need a positive integer)" >&2
    exit 1 ;;
esac

if [ ! -f "$bin" ]; then
  echo "size-gate: binary not found: $bin" >&2
  exit 1
fi

# --- 1. stripped size --------------------------------------------------------
strip_cmd=
for c in "${prefix}strip" strip llvm-strip; do
  if command -v "$c" >/dev/null 2>&1; then strip_cmd=$c; break; fi
done

tmp=$(mktemp)
trap 'rm -f "$tmp"' EXIT
cp "$bin" "$tmp"
if [ -n "$strip_cmd" ]; then
  "$strip_cmd" --strip-all "$tmp" 2>/dev/null || "$strip_cmd" "$tmp"
  stripnote=""
else
  stripnote=" (WARNING: no strip tool; measured UNstripped)"
fi

size=$(wc -c < "$tmp" | tr -d ' ')
echo "size-gate: $bin stripped=${size} B (target ${target} B)${stripnote}"
over=0
if [ "$size" -gt "$target" ]; then
  echo "size-gate: FAIL size ${size} B exceeds target ${target} B" >&2
  over=1
fi

# --- 2. dependency allow-list ------------------------------------------------
# SIZE_GATE_READER=readelf|objdump forces one reader (used by the gate's own
# test); default: readelf, falling back to objdump.
want=${SIZE_GATE_READER:-}
rd=; kind=
if [ "$want" != objdump ]; then
  for c in "${prefix}readelf" readelf; do
    if command -v "$c" >/dev/null 2>&1; then rd=$c; kind=readelf; break; fi
  done
fi
if [ -z "$rd" ] && [ "$want" != readelf ]; then
  for c in "${prefix}objdump" objdump; do
    if command -v "$c" >/dev/null 2>&1; then rd=$c; kind=objdump; break; fi
  done
fi
if [ -z "$rd" ]; then
  echo "size-gate: no readelf/objdump; cannot check deps" >&2
  exit 1
fi

# Run the reader on its own so a failure is not hidden by a pipeline.
dyn=$(mktemp)
trap 'rm -f "$tmp" "$dyn"' EXIT
if [ "$kind" = readelf ]; then
  if ! "$rd" -d "$bin" > "$dyn" 2>/dev/null; then
    echo "size-gate: FAIL $rd -d could not read $bin" >&2
    exit 1
  fi
  # readelf: "0x... (NEEDED)  Shared library: [libfoo.so.1]"
  needed=$(sed -n 's/.*(NEEDED).*\[\(.*\)\].*/\1/p' "$dyn")
else
  if ! "$rd" -p "$bin" > "$dyn" 2>/dev/null; then
    echo "size-gate: FAIL $rd -p could not read $bin" >&2
    exit 1
  fi
  # objdump: "  NEEDED               libfoo.so.1"
  needed=$(awk '$1 == "NEEDED" { print $2 }' "$dyn")
fi
# A dynamic ELF that reports no NEEDED at all is suspicious only if it has a
# dynamic section; static binaries legitimately have none.

# Allow-list per D-033: SDL2, zlib, libc/libm, plus the standard glibc split
# (dl/pthread/rt), the dynamic loader, and libgcc_s. Anything else is forbidden.
allow='^(libc|libm|libdl|libpthread|librt|libz|libgcc_s|libSDL2(-2\.0)?|ld-linux[-a-z0-9_]*)\.so(\.[0-9]+)*$'

bad=0
echo "size-gate: NEEDED:"
if [ -z "$needed" ]; then
  echo "  (none)"
fi
for so in $needed; do
  if echo "$so" | grep -Eq "$allow"; then
    echo "  ok      $so"
  else
    echo "  FORBID  $so"
    bad=1
  fi
done

if [ "$bad" -ne 0 ]; then
  echo "size-gate: FAIL forbidden dependency (D-033 allow-list)" >&2
fi

if [ "$over" -ne 0 ] || [ "$bad" -ne 0 ]; then
  exit 1
fi
echo "size-gate: OK"
