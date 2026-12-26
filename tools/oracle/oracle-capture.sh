#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# oracle-capture.sh — run the user's ORIGINAL game under Wine/Proton and record
# a parity capture: frame timestamps (CSV) + internal-res PNG checkpoints, in the
# schema tools/parity-compare + tools/oracle/oracle-metrics consume (B-030).
#
# Clean-room / legal (LEGAL §3, §6; CLAUDE.md spec role):
#   * The game path is supplied at runtime and lives OUTSIDE this repo. This
#     script only LAUNCHES it read-only; it never modifies the source install.
#   * Captures (CSV/PNG/video) are the user's own and MUST NOT be committed. The
#     script refuses an output dir inside the git work tree.
#   * No game bytes, screenshots of game art, or trademarks enter git.
#
# Dependencies (real capture): wine (or a Proton wrapper), ffmpeg (x11grab + png),
# xdotool, awk. An X server/Xvfb to host the window. Dry-run needs only sh+awk.
#
# Dry-run (--dry-run) produces a synthetic capture with NO game/X/ffmpeg, so the
# pipeline and schema are runnable and CI-testable offline. The first real run on
# the Lima x86 VM with Ziji's install is B-055.
set -eu

HERE=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
SYNTH="$HERE/oracle-synth.sh"
SCEN_DIR="$HERE/scenarios"

# --- defaults ---------------------------------------------------------------
scenario=""
game=""
outdir=""
dry_run=0
with_png=0
wineprefix="${WINEPREFIX:-}"
wine_bin="${ARCPORT_ORACLE_WINE:-wine}"
grab_fps=60
internal_w=960
internal_h=600
output_w=1920        # the oracle's on-screen (gamescope) size we grab, then downscale
output_h=1200
ts_method="x11grab-change"   # or: winedbg-fps (present log; confirm in B-055)
experimental_change=0         # --experimental-change-cadence (B-055)
engine=""                    # optional arcport, only for --dry-run PNG checkpoints

usage() {
  cat <<EOF
Usage: $0 --scenario NAME|FILE [--game PATH] --out DIR [options]

  --scenario   scenario name (menu-idle|scroll-test|anim-loop) or a .scn path
  --game PATH  the user's Arcanum.exe / launcher (outside this repo)   [real only]
  --out DIR    output dir for CSV/PNG (must be OUTSIDE the repo; never committed)
  --dry-run    synthesize a capture (no game/X/ffmpeg) — for tests + a schema demo
  --with-png   also emit checkpoint PNGs (dry-run uses --engine or ffmpeg lavfi)
  --engine P   arcport binary, used only to emit dry-run PNG checkpoints
  --prefix DIR WINEPREFIX for the oracle                              [real only]
  --wine BIN   wine/proton launcher (default: \$ARCPORT_ORACLE_WINE or 'wine')
  --grab-fps N x11grab capture rate (default 60; 120 halves quantization)
  --internal WxH  engine internal res the PNGs are downscaled to (default 960x600)
  --output   WxH  oracle on-screen res to grab (default 1920x1200)
  --ts-method M   frame-timestamp source: x11grab-change | winedbg-fps
                  (real mode: winedbg-fps, scroll and anim are unsupported
                  until B-055 and fail loudly; x11grab-change needs
                  --experimental-change-cadence, see README)
  -h|--help    this help

Writes: \$out/<scenario>.csv  (idx,event,value,wall_ms) and, with --with-png,
        \$out/<scenario>-<checkpoint>.png at the internal resolution.
EOF
}

die() { echo "oracle-capture: $*" >&2; exit 2; }

while [ $# -gt 0 ]; do
  case "$1" in
    --scenario) shift; scenario="${1:?--scenario needs a value}" ;;
    --game) shift; game="${1:?}" ;;
    --out) shift; outdir="${1:?}" ;;
    --dry-run) dry_run=1 ;;
    --with-png) with_png=1 ;;
    --engine) shift; engine="${1:?}" ;;
    --prefix) shift; wineprefix="${1:?}" ;;
    --wine) shift; wine_bin="${1:?}" ;;
    --grab-fps) shift; grab_fps="${1:?}" ;;
    --internal) shift; internal_w=${1%%x*}; internal_h=${1##*x} ;;
    --output) shift; output_w=${1%%x*}; output_h=${1##*x} ;;
    --ts-method) shift; ts_method="${1:?}" ;;
    --experimental-change-cadence) experimental_change=1 ;;
    -h|--help) usage; exit 0 ;;
    *) die "unknown arg: $1 (see --help)" ;;
  esac
  shift
done

[ -n "$scenario" ] || die "missing --scenario"
[ -n "$outdir" ] || die "missing --out DIR"

# Resolve the scenario file.
if [ -f "$scenario" ]; then
  scn_file="$scenario"
else
  scn_file="$SCEN_DIR/$scenario.scn"
fi
[ -f "$scn_file" ] || die "no scenario file: $scenario"

# --- repo-containment guard (LEGAL §6: never commit captures) ---------------
# The guard must reject an --out (or --game) that *resolves* inside the repo even
# when the string doesn't look like it — via a `../` component or a symlink that
# points back into the work tree. We canonicalize through the longest existing
# ancestor (which resolves symlinks + `..` with `pwd -P`) and re-append any not-
# yet-created trailing components. Pure POSIX sh, no realpath dependency.
repo_root=$(CDPATH='' cd -- "$HERE/../.." && pwd -P)
abspath() { case "$1" in /*) printf '%s\n' "$1" ;; *) printf '%s/%s\n' "$(pwd)" "$1" ;; esac; }
canonicalize() {
  # Walk the absolute path one component at a time. While the path so far
  # exists it is resolved physically (`pwd -P`: symlinks + `..` as the OS and
  # mkdir -p will see them); past the first missing component `.`/`..` are
  # applied lexically, which is exactly what mkdir -p does for new dirs. A
  # missing component followed by `..` therefore cannot smuggle the path back
  # into the repo (codex r2 finding 1).
  _rest=$(abspath "$1"); _cur=""
  while [ -n "$_rest" ]; do
    case "$_rest" in
      */*) _c=${_rest%%/*}; _rest=${_rest#*/} ;;
      *)   _c=$_rest; _rest="" ;;
    esac
    case "$_c" in
      ''|.) continue ;;
      ..) _cur=${_cur%/*} ;;
      *)  _cur="$_cur/$_c" ;;
    esac
    if [ -d "${_cur:-/}" ]; then
      _cur=$(CDPATH='' cd -- "${_cur:-/}" 2>/dev/null && pwd -P) || return 1
      [ "$_cur" = "/" ] && _cur=""
    fi
  done
  printf '%s\n' "${_cur:-/}"
}
in_repo() { case "$1/" in "$repo_root"/*) return 0 ;; *) return 1 ;; esac; }
out_abs=$(canonicalize "$outdir") || die "cannot resolve --out path: $outdir"
in_repo "$out_abs" && die "refusing --out inside the repo ($out_abs); captures are never committed (LEGAL §6). Use an external/gitignored dir."
mkdir -p "$out_abs"

# --- parse scenario: settings (key=value) + actions (allow-listed verbs) ----
scn_name=""; scn_metric=""; scn_duration=""
# shellcheck disable=SC2162  # we want raw lines incl. backslashes preserved
while IFS= read -r line || [ -n "$line" ]; do
  case "$line" in
    ''|'#'*) continue ;;
    *=*)
      k=${line%%=*}; v=${line#*=}
      case "$k" in
        name) case "$v" in ''|.*|*[!A-Za-z0-9._-]*) die "scenario $scn_file: name must be a plain filename component [A-Za-z0-9._-], not starting with '.'" ;; esac
              scn_name=$v ;;
        metric) scn_metric=$v ;;
        duration_ms) scn_duration=$v ;;
        description) : ;;
        *) die "scenario $scn_file: unknown setting '$k'" ;;
      esac ;;
    *)
      # validate the action verb now; actions are replayed later (real mode).
      # shellcheck disable=SC2086  # intentional word-split of a trusted scenario line
      set -- $line
      case "$1" in
        checkpoint)
          case "${2:-}" in ''|.*|*[!A-Za-z0-9._-]*) die "scenario $scn_file: checkpoint name must be a plain filename component [A-Za-z0-9._-]" ;; esac ;;
        sleep|key|keydown|keyup|mousemove|mousedown|mouseup) : ;;
        *) die "scenario $scn_file: forbidden action verb '$1'" ;;
      esac ;;
  esac
done < "$scn_file"

[ -n "$scn_metric" ] || die "scenario $scn_file: missing metric="
[ -n "$scn_duration" ] || die "scenario $scn_file: missing duration_ms="
[ -n "$scn_name" ] || scn_name=$(basename "$scn_file" .scn)
case "$scn_name" in ''|.*|*[!A-Za-z0-9._-]*) die "scenario name '$scn_name' must be a plain filename component" ;; esac
case "$scn_metric" in frame|scroll|anim) ;; *) die "scenario metric must be frame|scroll|anim" ;; esac

raw_csv="$out_abs/$scn_name.csv"

# ===========================================================================
# DRY-RUN: synthesize, no game.
# ===========================================================================
if [ "$dry_run" -eq 1 ]; then
  echo "oracle-capture: DRY-RUN scenario=$scn_name metric=$scn_metric dur=${scn_duration}ms" >&2
  sh "$SYNTH" --metric "$scn_metric" --duration-ms "$scn_duration" \
     --grab-fps "$grab_fps" --out "$raw_csv"
  echo "wrote $raw_csv" >&2

  if [ "$with_png" -eq 1 ]; then
    # Deterministic stand-in PNGs at the internal resolution, no game art.
    i=0
    grep '^checkpoint ' "$scn_file" | awk '{print $2}' | while IFS= read -r cp; do
      png="$out_abs/$scn_name-$cp.png"
      if [ -n "$engine" ] && [ -x "$engine" ]; then
        "$engine" --screenshot-internal "$png" --frame "$i" >/dev/null
      elif command -v ffmpeg >/dev/null 2>&1; then
        ffmpeg -nostdin -loglevel error -f lavfi -i "color=c=black:s=${internal_w}x${internal_h}" \
               -frames:v 1 -y "$png"
      else
        echo "oracle-capture: --with-png needs --engine or ffmpeg; skipping $png" >&2
        continue
      fi
      echo "wrote $png" >&2
      i=$((i + 1))
    done
  fi
  unset i cp png
  echo "oracle-capture: dry-run OK" >&2
  exit 0
fi

# ===========================================================================
# REAL CAPTURE: launch the oracle under Wine/Proton. (First run = B-055.)
# This path needs the user's install + an X server and is NOT exercised by CI.
# ===========================================================================
# Fail LOUDLY on producers that cannot measure yet, instead of emitting zero
# values or a wrong cadence (CR #14 / codex r2). The estimators are future work
# under B-055 (first real capture against the user's install).
case "$scn_metric" in
  scroll|anim)
    die "unsupported until B-055: real '$scn_metric' capture needs an optical value estimator (scroll px displacement / anim frame index); none exists yet, so it would write value=0. Use --dry-run for the schema path." ;;
esac
case "$ts_method" in
  winedbg-fps)
    die "unsupported until B-055: --ts-method winedbg-fps (the +fps log format must be confirmed on the user's install)" ;;
  x11grab-change)
    [ "$experimental_change" -eq 1 ] || die "unsupported until B-055: x11grab-change measures CONTENT-change cadence (mpdecimate drops identical frames), so a static scene such as menu-idle under-reports presents. Pass --experimental-change-cadence only for scenes that change every presented frame." ;;
  *) die "unknown --ts-method: $ts_method" ;;
esac

# Checkpoint timing needs a sub-second wall clock. BSD/macOS date leaves %N
# literal, which would silently zero the fraction (codex r4): require digits.
case "$(date +%N)" in
  ''|*[!0-9]*) die "real capture needs GNU date (+%N sub-second clock); run on the Linux capture VM (parity.md 'Capture environments')" ;;
esac

[ -n "$game" ] || die "real capture needs --game PATH (the user's game, outside the repo)"
[ -e "$game" ] || die "game path does not exist: $game"
game_abs=$(canonicalize "$game") || die "cannot resolve --game path: $game"
in_repo "$game_abs" && die "the game must live OUTSIDE the repo (LEGAL §6); got $game_abs"

for dep in "$wine_bin" ffmpeg xdotool awk; do
  command -v "$dep" >/dev/null 2>&1 || die "missing dependency: $dep"
done
[ -n "${DISPLAY:-}" ] || die "no DISPLAY; start an X server (e.g. Xvfb :99 & export DISPLAY=:99)"

echo "oracle-capture: REAL scenario=$scn_name game=$game_abs out=$out_abs" >&2
echo "oracle-capture: NOTE first real run is B-055; value extraction (scroll px / anim idx) is refined there." >&2

video="$out_abs/$scn_name.capture.nut"   # lossless intermediate; never committed
log="$out_abs/$scn_name.wine.log"

# Launch the oracle read-only. We never write into the game dir.
[ -n "$wineprefix" ] && export WINEPREFIX="$wineprefix"
( cd "$(dirname "$game_abs")" && WINEDEBUG="${WINEDEBUG:-+fps}" "$wine_bin" "$game_abs" >"$log" 2>&1 ) &
game_pid=$!
cleanup() { kill "$game_pid" 2>/dev/null || true; if [ -n "${grab_pid:-}" ]; then kill "$grab_pid" 2>/dev/null || true; fi; }
trap cleanup EXIT INT TERM

# Give the window time to appear, then start the grab of the whole display.
sleep "${ORACLE_WINDOW_WAIT_S:-5}"   # test hook: 0 with stub tools
ffmpeg -nostdin -loglevel error -f x11grab -framerate "$grab_fps" -video_size "${output_w}x${output_h}" \
       -i "$DISPLAY" -c:v ffv1 -y "$video" &
grab_pid=$!
grab_start=$(date +%s.%N)

# Replay the scenario actions, timestamping checkpoints relative to grab_start.
: > "$out_abs/$scn_name.checkpoints"   # NAME<TAB>wall_ms, consumed below
while IFS= read -r line || [ -n "$line" ]; do
  case "$line" in ''|'#'*|*=*) continue ;; esac
  # shellcheck disable=SC2086
  set -- $line
  verb=$1; shift
  case "$verb" in
    sleep)     sleep "$(awk -v ms="$1" 'BEGIN{ printf "%.3f", ms/1000.0 }')" ;;
    key)       xdotool key "$1" ;;
    keydown)   xdotool keydown "$1" ;;
    keyup)     xdotool keyup "$1" ;;
    mousemove) xdotool mousemove "$1" "$2" ;;
    mousedown) xdotool mousedown "$1" ;;
    mouseup)   xdotool mouseup "$1" ;;
    checkpoint)
      now=$(date +%s.%N)
      wall_ms=$(awk -v a="$grab_start" -v b="$now" 'BEGIN{ printf "%d", (b-a)*1000 }')
      png="$out_abs/$scn_name-$1.png"
      # Grab one frame now and downscale to the engine's internal resolution.
      ffmpeg -nostdin -loglevel error -f x11grab -video_size "${output_w}x${output_h}" -i "$DISPLAY" \
             -frames:v 1 -vf "scale=${internal_w}:${internal_h}:flags=area" -y "$png"
      printf '%s\t%s\n' "$1" "$wall_ms" >> "$out_abs/$scn_name.checkpoints"
      echo "checkpoint $1 @ ${wall_ms}ms -> $png" >&2 ;;
  esac
done < "$scn_file"

# Stop recording + the game.
kill "$grab_pid" 2>/dev/null || true; wait "$grab_pid" 2>/dev/null || true; grab_pid=""
kill "$game_pid" 2>/dev/null || true; wait "$game_pid" 2>/dev/null || true
trap - EXIT INT TERM

# --- derive the frame-timestamp CSV from the recording ----------------------
# x11grab-change: mpdecimate drops duplicate frames; showinfo logs the pts of
# each retained (content-changed) frame. For scroll/anim every frame changes, so
# this is the present cadence; for a static menu use --ts-method winedbg-fps
# (parse the WINEDEBUG=+fps per-second counts) or a lightly-animated menu.
echo "oracle-capture: extracting frame timeline ($ts_method)..." >&2
# Decode to a log first so ffmpeg's own exit status is checked (a pipe would
# report only awk's), then validate the CSV before claiming success (codex r4).
case "$ts_method" in
  x11grab-change)
    ff_log="$out_abs/$scn_name.extract.log"
    ffmpeg -nostdin -loglevel info -i "$video" -vf "mpdecimate,showinfo" -f null - >"$ff_log" 2>&1 \
      || die "frame extraction failed (ffmpeg exit $?); see $ff_log"
    {
      echo "idx,event,value,wall_ms"
      awk -v ev="$scn_metric" '
          /showinfo/ && match($0, /pts_time:[0-9.]+/) {
            t = substr($0, RSTART+9, RLENGTH-9) + 0
            printf "%d,%s,%d,%d\n", i++, (ev=="scroll"?"scroll":(ev=="anim"?"anim":"present")), 0, t*1000
          }' "$ff_log"
    } > "$raw_csv" ;;
  winedbg-fps)
    # Unreachable: rejected above until B-055 confirms the +fps log format.
    die "unsupported until B-055: winedbg-fps" ;;
  *) die "unknown --ts-method: $ts_method" ;;
esac
sh "$HERE/oracle-metrics.sh" summarize "$raw_csv" >/dev/null \
  || die "extracted capture $raw_csv is invalid (header-only, <2 samples or non-increasing); not a successful capture"

echo "wrote $raw_csv" >&2
echo "oracle-capture: real capture done. Reminder: do NOT commit $out_abs (LEGAL §6)." >&2
echo "oracle-capture: summarize with: sh $HERE/oracle-metrics.sh summarize $raw_csv" >&2
