#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# oracle-synth.sh — deterministic synthetic capture, for --dry-run and the ctest.
#
# Emits a raw oracle-capture CSV (schema `idx,event,value,wall_ms`, see
# tools/oracle/README.md and docs/plan/parity.md) with NO game, NO X server and
# NO ffmpeg — a stand-in for a real capture so the whole pipeline (schema ->
# oracle-metrics -> parity-compare) is runnable and testable offline (B-030).
#
# The output models an ideal oracle: a perfect 60 Hz present cadence, an exact
# 1800 px/s scroll, or an exact 10 fps anim loop. Determinism matters: the ctest
# compares two synth runs and perturbs one by a known amount.
set -eu

usage() {
  cat <<EOF
Usage: $0 --metric MET [--duration-ms MS] [--grab-fps N] [--out FILE]
         [--scroll-pxs N] [--anim-fps N] [--anim-len N]
  --metric       frame | scroll | anim   (required)
  --duration-ms  scenario length           (default 10000)
  --grab-fps     synthetic present rate     (default 60)
  --out FILE     write here ('-' = stdout)  (default stdout)
  --scroll-pxs   scroll speed, px/s         (default 1800)
  --anim-fps     anim frames/s              (default 10)
  --anim-len     frames per loop            (default 8)
Writes a CSV with header 'idx,event,value,wall_ms'.
EOF
}

metric=""
duration_ms=10000
grab_fps=60
out="-"
scroll_pxs=1800
anim_fps=10
anim_len=8

while [ $# -gt 0 ]; do
  case "$1" in
    --metric) shift; metric="${1:?--metric needs a value}" ;;
    --duration-ms) shift; duration_ms="${1:?}" ;;
    --grab-fps) shift; grab_fps="${1:?}" ;;
    --out) shift; out="${1:?}" ;;
    --scroll-pxs) shift; scroll_pxs="${1:?}" ;;
    --anim-fps) shift; anim_fps="${1:?}" ;;
    --anim-len) shift; anim_len="${1:?}" ;;
    -h|--help) usage; exit 0 ;;
    *) echo "oracle-synth: unknown arg: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

case "$metric" in
  frame|scroll|anim) ;;
  *) echo "oracle-synth: --metric must be frame|scroll|anim" >&2; exit 2 ;;
esac

gen() {
  awk -v metric="$metric" -v dur="$duration_ms" -v fps="$grab_fps" \
      -v pxs="$scroll_pxs" -v afps="$anim_fps" -v alen="$anim_len" '
    function rnd(x){ return (x<0)? int(x-0.5) : int(x+0.5) }
    BEGIN {
      print "idx,event,value,wall_ms";
      if (metric == "anim") { rate = afps; ev = "anim"; }
      else                  { rate = fps;  ev = (metric=="scroll") ? "scroll" : "present"; }
      n = rnd(dur * rate / 1000.0);          # number of samples over the window
      for (i = 0; i < n; i++) {
        wall = rnd(i * 1000.0 / rate);        # integer ms since scenario start
        if (metric == "scroll")    value = rnd(i * pxs / rate);  # cumulative px
        else if (metric == "anim") value = i % alen;             # loop frame index
        else                       value = 0;
        printf "%d,%s,%d,%d\n", i, ev, value, wall;
      }
    }'
}

if [ "$out" = "-" ]; then
  gen
else
  gen > "$out"
fi
