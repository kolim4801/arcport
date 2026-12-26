#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# oracle-metrics.sh — reduce a raw oracle/engine capture CSV to the aggregate
# timing metrics defined in docs/plan/parity.md, and compare two captures with
# tolerances (B-030).
#
# Why a second tool next to parity-compare: parity-compare (B-031) compares two
# traces per-row (logic columns exact, 'wall' columns within ms tolerance) and
# two PNGs per-pixel. That is the ENGINE-vs-ENGINE determinism + pixel path. The
# ORACLE-vs-ENGINE timing signal is instead aggregate rates — frame-time
# mean/p95, scroll px/s, anim fps — which are optical/derived and need rate
# tolerances parity-compare does not express. Both tools read the SAME schema
# (idx,event,value,wall_ms). parity-compare still owns the PNG checkpoint diff.
#
# No heavy deps: POSIX sh + awk + sort only.
set -eu

# Defaults mirror the "Oracle capture" tolerances in docs/plan/parity.md.
# Keep in sync with that table (single source of rationale).
TOL_MEAN_MS=1.0     # frame-time mean interval delta (ms)
TOL_P95_MS=17.0     # frame-time p95 interval delta (ms) ~ 1 capture frame
TOL_SCROLL_PCT=2.0  # scroll px/s measurement delta (%)
TOL_ANIM_PCT=5.0    # anim fps delta (%) ~ 1 frame over a short loop

usage() {
  cat <<EOF
Usage:
  $0 summarize CSV
        Print aggregate metrics for one capture (KEY=VALUE lines).
  $0 compare A.csv B.csv [--mean-ms N] [--p95-ms N] [--scroll-pct N] [--anim-pct N]
        Compare two captures (A=oracle, B=engine) against parity.md tolerances.
        Prints a per-metric table; exit 0 all pass, 1 a metric failed, 2 usage/IO.
  $0 adapt ENGINE.csv
        Refuses (exit 2) an engine logic --trace: its sim_ms is simulated time,
        not measured presentation. Use 'arcport --frames N --present-trace F',
        which already writes this schema from the real present loop.

Schema: summarize/compare CSVs must have header 'idx,event,value,wall_ms'.
Metric type is auto-detected from the event token (present|scroll|anim).
EOF
}

# --- summarize one CSV to KEY=VALUE on stdout -------------------------------
# Emits: metric, samples, span_ms, fps, mean_ms, p95_ms, pxs (scroll only).
summarize() {
  csv="$1"
  [ -r "$csv" ] || { echo "oracle-metrics: cannot read $csv" >&2; return 2; }

  hdr=$(head -n 1 "$csv")
  if [ "$hdr" != "idx,event,value,wall_ms" ]; then
    echo "oracle-metrics: bad header in $csv: '$hdr' (want 'idx,event,value,wall_ms')" >&2
    return 2
  fi

  # Pass 1: VALIDATE every row, then emit per-sample inter-frame intervals (ms)
  # to sort for the p95 and stash the scalar aggregates on a line prefixed 'AGG '.
  # A capture is REJECTED (awk exits 3 -> return 2) unless:
  #   * every field has the right type (idx/wall_ms non-negative int, value int,
  #     event is one of present|scroll|anim);
  #   * the event token is consistent across all rows (no mixed-metric capture);
  #   * wall_ms is STRICTLY increasing (a flat or decreasing timeline is invalid;
  #     we must not silently abs() a backwards step into a positive interval);
  #   * there are at least two samples (one interval) so mean/p95/fps are defined.
  # This stops a malformed or single-sample capture from comparing as PASS.
  # Fields: idx(1) event(2) value(3) wall_ms(4).
  # Scratch under a writable temp dir, not beside a possibly read-only CSV (CR #14).
  mscratch=$(mktemp "${TMPDIR:-/tmp}/oracle-metrics.XXXXXX") || { echo "oracle-metrics: mktemp failed" >&2; return 2; }
  if ! awk -F, '
      NR==1 { next }
      {
        if (NF != 4)                         { bad="row " (NR-1) ": expected 4 fields, got " NF; exit }
        if ($1 !~ /^[0-9]+$/)                { bad="row " (NR-1) ": idx not a non-negative integer: " $1; exit }
        if ($2 !~ /^(present|scroll|anim)$/) { bad="row " (NR-1) ": event must be present|scroll|anim, got: " $2; exit }
        if ($3 !~ /^-?[0-9]+$/)              { bad="row " (NR-1) ": value not an integer: " $3; exit }
        if ($4 !~ /^[0-9]+$/)                { bad="row " (NR-1) ": wall_ms not a non-negative integer: " $4; exit }
        if (ev == "")      ev = $2
        else if ($2 != ev) { bad="row " (NR-1) ": event " $2 " != " ev " (mixed events in one capture)"; exit }
        if (have) {
          if ($4 + 0 <= prevw + 0) { bad="row " (NR-1) ": wall_ms not strictly increasing (" $4 " <= " prevw ")"; exit }
          print ($4 - prevw)
        }
        if (first == "") { first = $4; fval = $3 }
        last = $4; lval = $3; n++
        prevw = $4; have = 1
      }
      END {
        if (bad != "") { print "oracle-metrics: bad capture: " bad > "/dev/stderr"; exit 3 }
        if (n + 0 < 2) { print "oracle-metrics: bad capture: need at least 2 samples, got " n + 0 > "/dev/stderr"; exit 3 }
        printf "AGG %s %d %d %d %d\n", ev, n, last - first, fval, lval
      }' "$csv" > "$mscratch"; then
    rm -f "$mscratch"
    return 2
  fi

  agg=$(grep '^AGG ' "$mscratch" || true)
  if [ -z "$agg" ]; then rm -f "$mscratch"; echo "oracle-metrics: no samples in $csv" >&2; return 2; fi
  # AGG <event> <n> <span_ms> <first_value> <last_value>
  ev=$(echo "$agg" | awk '{print $2}')
  n=$(echo "$agg" | awk '{print $3}')
  span=$(echo "$agg" | awk '{print $4}')
  fval=$(echo "$agg" | awk '{print $5}')
  lval=$(echo "$agg" | awk '{print $6}')

  # p95 + mean of the intervals (exclude the AGG line).
  stats=$(grep -v '^AGG ' "$mscratch" | sort -n | awk '
    { v[NR] = $1; sum += $1 }
    END {
      if (NR == 0) { print "0 0"; exit }
      mean = sum / NR
      p = int(0.95 * NR + 0.9999); if (p < 1) p = 1; if (p > NR) p = NR
      printf "%.4f %.4f\n", mean, v[p]
    }')
  mean_ms=$(echo "$stats" | awk '{print $1}')
  p95_ms=$(echo "$stats" | awk '{print $2}')
  rm -f "$mscratch"

  case "$ev" in
    scroll) metric=scroll ;;
    anim)   metric=anim ;;
    *)      metric=frame ;;
  esac

  fps=$(awk -v n="$n" -v span="$span" 'BEGIN{ printf "%.4f", (span>0)?1000.0*(n-1)/span:0 }')
  echo "metric=$metric"
  echo "samples=$n"
  echo "span_ms=$span"
  echo "fps=$fps"
  echo "mean_ms=$mean_ms"
  echo "p95_ms=$p95_ms"
  if [ "$metric" = "scroll" ]; then
    pxs=$(awk -v a="$fval" -v b="$lval" -v span="$span" 'BEGIN{ d=b-a; if(d<0)d=-d; printf "%.4f", (span>0)?1000.0*d/span:0 }')
    echo "pxs=$pxs"
  fi
}

# Read KEY=VALUE output of summarize into shell vars prefixed with $2.
# e.g. load_summary file A  ->  $A_metric $A_fps ...
get() { echo "$1" | awk -F= -v k="$2" '$1==k{print $2; found=1} END{if(!found)print ""}'; }

cmd_summarize() {
  [ $# -eq 1 ] || { usage >&2; exit 2; }
  summarize "$1"
}

# --- adapt: REFUSES engine logic traces (codex r2) --------------------------
# The engine's --trace (tick,sim_ms,event,value, src/core/trace.c) is timed on
# the deterministic logic clock, so it can never show a presentation stall.
# Engine presentation timing comes from `arcport --present-trace`, which writes
# measured monotonic present timestamps directly in this tool's schema.
cmd_adapt() {
  [ $# -ge 1 ] || { usage >&2; exit 2; }
  ecsv="$1"
  [ -r "$ecsv" ] || { echo "oracle-metrics: cannot read $ecsv" >&2; exit 2; }
  hdr=$(head -n 1 "$ecsv")
  if [ "$hdr" != "tick,sim_ms,event,value" ]; then
    echo "oracle-metrics: $ecsv is not an engine trace (header '$hdr', want 'tick,sim_ms,event,value')" >&2
    exit 2
  fi
  # The logic trace's sim_ms is the deterministic scripted clock (D-025), not a
  # presentation measurement: relabelling it as wall_ms would hide any render
  # stall. Refuse, and point at the measured source.
  echo "oracle-metrics: refusing to adapt $ecsv: its sim_ms is simulated logic time," >&2
  echo "  not measured presentation. Record the real present loop instead:" >&2
  echo "  arcport --frames N --present-trace FILE   (already in the oracle schema)" >&2
  exit 2
}

cmd_compare() {
  [ $# -ge 2 ] || { usage >&2; exit 2; }
  a="$1"; b="$2"; shift 2
  while [ $# -gt 0 ]; do
    case "$1" in
      --mean-ms) shift; TOL_MEAN_MS="${1:?}" ;;
      --p95-ms) shift; TOL_P95_MS="${1:?}" ;;
      --scroll-pct) shift; TOL_SCROLL_PCT="${1:?}" ;;
      --anim-pct) shift; TOL_ANIM_PCT="${1:?}" ;;
      *) echo "oracle-metrics: unknown compare arg: $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
  done

  sa=$(summarize "$a") || exit 2
  sb=$(summarize "$b") || exit 2
  ma=$(get "$sa" metric); mb=$(get "$sb" metric)
  if [ "$ma" != "$mb" ]; then
    echo "oracle-metrics: metric mismatch: $a is '$ma', $b is '$mb'" >&2
    exit 2
  fi

  printf '%-14s %-12s %-12s %-14s %s\n' metric oracle engine tolerance status
  printf -- '------------------------------------------------------------------\n'
  fail=0

  row_abs() { # name  va  vb  tol_ms
    r=$(awk -v a="$2" -v b="$3" -v t="$4" 'BEGIN{d=a-b; if(d<0)d=-d; print (d<=t)?"ok":"FAIL", d}')
    st=${r%% *}; d=${r#* }
    printf '%-14s %-12s %-12s |d|<=%-8s %s (|d|=%.3f)\n' "$1" "$2" "$3" "$4" "$st" "$d"
    [ "$st" = ok ] || fail=1
  }
  row_pct() { # name  va  vb  tol_pct
    # Deviation is relative to the ORACLE reference (va), codex r3. A zero
    # reference only matches a zero engine value.
    r=$(awk -v a="$2" -v b="$3" -v t="$4" 'BEGIN{
          d=a-b; if(d<0)d=-d;
          if (a==0) { print (d==0)?"ok":"FAIL", (d==0)?0:100; exit }
          base=(a<0)?-a:a; p=100.0*d/base;
          print (p<=t)?"ok":"FAIL", p }')
    st=${r%% *}; p=${r#* }
    printf '%-14s %-12s %-12s pct<=%-8s %s (%.3f%%)\n' "$1" "$2" "$3" "$4" "$st" "$p"
    [ "$st" = ok ] || fail=1
  }

  # Apply the frame-time (presentation-cadence) checks ONLY to presentation
  # samples. present + scroll samples arrive at the grab/present cadence, so the
  # ms mean/p95 interval checks (tuned for ~16.67 ms present intervals) are
  # meaningful. anim samples arrive at the animation's own, much lower cadence
  # (~100 ms at 10 fps); a 1 ms mean-interval check is nonsense for them, so anim
  # is compared only by its rate (anim fps within TOL_ANIM_PCT). See parity.md.
  case "$ma" in
    anim)
      row_pct anim_fps "$(get "$sa" fps)" "$(get "$sb" fps)" "$TOL_ANIM_PCT" ;;
    scroll)
      row_abs mean_ms "$(get "$sa" mean_ms)" "$(get "$sb" mean_ms)" "$TOL_MEAN_MS"
      row_abs p95_ms  "$(get "$sa" p95_ms)"  "$(get "$sb" p95_ms)"  "$TOL_P95_MS"
      row_pct scroll_pxs "$(get "$sa" pxs)" "$(get "$sb" pxs)" "$TOL_SCROLL_PCT" ;;
    *)  # present / frame cadence
      row_abs mean_ms "$(get "$sa" mean_ms)" "$(get "$sb" mean_ms)" "$TOL_MEAN_MS"
      row_abs p95_ms  "$(get "$sa" p95_ms)"  "$(get "$sb" p95_ms)"  "$TOL_P95_MS"
      row_pct fps        "$(get "$sa" fps)" "$(get "$sb" fps)" "$TOL_ANIM_PCT" ;;
  esac

  printf -- '------------------------------------------------------------------\n'
  if [ "$fail" -eq 0 ]; then echo "ORACLE TIMING: PASS"; else echo "ORACLE TIMING: FAIL"; fi
  exit "$fail"
}

[ $# -ge 1 ] || { usage >&2; exit 2; }
sub="$1"; shift
case "$sub" in
  summarize) cmd_summarize "$@" ;;
  compare)   cmd_compare "$@" ;;
  adapt)     cmd_adapt "$@" ;;
  -h|--help) usage ;;
  *) echo "oracle-metrics: unknown subcommand '$sub'" >&2; usage >&2; exit 2 ;;
esac
